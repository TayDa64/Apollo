"""Pure-stdlib lifecycle manager for Apollo's local GPU ACE-Step Neural Stem Server.

Single source of truth for Apollo Desktop (JUCE), Copilot-Liku CLI, ACP agent tools,
and automated tests. Uses Python standard library ONLY (zero torch/numpy/pydantic deps).

Key safety & UX invariants:
- **Loopback-only guard**: only ever spawns/controls ``backend == "local_gpu_http"``
  bound to loopback (``127.0.0.1`` / ``localhost`` / ``::1``).
- **Reuse-first**: probes ``/health`` (0.8 s timeout) before spawning; never kills
  externally started servers on Apollo exit.
- **Port-conflict safe**: fails fast if another non-Apollo process owns the port.
- **Duplicate-free**: in-process ``threading.RLock`` + atomic cross-process lockfile
  at ``~/.apollo/_runtime/stem_server_<port>.lock`` with stale-PID pruning.
- **Console-free Windows spawn**: launches ``venv-stem-gpu`` Python directly with
  ``CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP`` and ``SW_HIDE``, teeing stdout
  to ``~/.apollo/_runtime/stem_server.log``.
- **User-extendable idle VRAM offload**: defaults to ``420`` seconds (7 minutes) and
  persists user overrides in ``~/.apollo/stem_server_prefs.json`` without modifying
  the frozen ``neural_stem_v1`` schema.
"""

from __future__ import annotations

import collections
import hashlib
import json
import os
import secrets
import signal
import socket
import subprocess
import tempfile
import threading
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path
from typing import Any, Callable, Deque, Dict, Mapping, Optional, Tuple, Union

from ..subprocess_utils import merge_no_window_flags, windows_no_window_kwargs


NEURAL_STEM_CONTRACT_VERSION = "neural_stem_v1"
DEFAULT_STEM_PORT = 8790
DEFAULT_STEM_HOST = "127.0.0.1"
DEFAULT_IDLE_OFFLOAD_SECONDS = 420  # 7 minutes default; user-extendable
DEFAULT_HEALTH_PROBE_TIMEOUT = 0.8
_LOOPBACK_HOSTS = frozenset({"127.0.0.1", "localhost", "::1"})


def compute_script_sha256(script_path: Union[str, Path]) -> str:
    """Return first 16 lowercase hex chars of SHA-256 of ``script_path`` (or '' if unreadable)."""
    try:
        data = Path(script_path).read_bytes()
    except OSError:
        return ""
    return hashlib.sha256(data).hexdigest()[:16]


def _evaluate_server_staleness(
    health: Optional[Dict[str, Any]],
    expected_script_sha256: str,
) -> Tuple[bool, str, str]:
    """Return ``(server_stale, role_adherence_version, script_sha256)`` from ``/health``."""
    if not isinstance(health, dict):
        return False, "", ""
    role_ver = str(health.get("role_adherence_version") or "").strip()
    reported_sha = str(health.get("script_sha256") or "").strip()
    stale = (not role_ver) or (bool(expected_script_sha256) and reported_sha != expected_script_sha256)
    return stale, role_ver, reported_sha


def _terminate_pid(pid: int) -> bool:
    """Terminate an external child PID safely (never terminates current process)."""
    if isinstance(pid, bool) or int(pid) <= 0:
        return False
    pid_int = int(pid)
    if pid_int == os.getpid():
        return False
    if os.name == "nt":
        try:
            import ctypes

            process_terminate = 0x0001
            kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)  # type: ignore[attr-defined]
            handle = kernel32.OpenProcess(process_terminate, False, pid_int)
            if not handle:
                return False
            try:
                return bool(kernel32.TerminateProcess(handle, 0))
            finally:
                kernel32.CloseHandle(handle)
        except Exception:
            return False
    try:
        os.kill(pid_int, signal.SIGTERM)
        return True
    except ProcessLookupError:
        return True
    except OSError:
        return False


def _terminate_pid_tree(pid: int) -> bool:
    """Terminate an external PID and its child process tree safely (never terminates self)."""
    if isinstance(pid, bool) or int(pid) <= 0:
        return False
    pid_int = int(pid)
    if pid_int == os.getpid():
        return False
    if os.name == "nt":
        try:
            res = subprocess.run(
                ["taskkill", "/PID", str(pid_int), "/T", "/F"],
                stdin=subprocess.DEVNULL,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
                timeout=3.0,
                check=False,
                **windows_no_window_kwargs(),
            )
            if res.returncode == 0 or not is_pid_alive(pid_int):
                return True
        except Exception:
            pass
    return _terminate_pid(pid_int)


def is_pid_alive(pid: int) -> bool:
    """Return True if process ``pid`` is alive (Win32 OpenProcess / POSIX kill(0))."""
    if isinstance(pid, bool) or int(pid) <= 0:
        return False
    pid_int = int(pid)
    if os.name == "nt":
        try:
            import ctypes

            process_query_limited = 0x1000
            still_active = 259
            kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)  # type: ignore[attr-defined]
            handle = kernel32.OpenProcess(process_query_limited, False, pid_int)
            if not handle:
                return ctypes.get_last_error() == 5  # type: ignore[attr-defined]
            try:
                exit_code = ctypes.c_ulong(0)
                if kernel32.GetExitCodeProcess(handle, ctypes.byref(exit_code)):
                    return int(exit_code.value) == still_active
                return False
            finally:
                kernel32.CloseHandle(handle)
        except Exception:
            return False
    try:
        os.kill(pid_int, 0)
        return True
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    except OSError:
        return False


def parse_loopback_endpoint(endpoint_url: str) -> Tuple[bool, str, int, str]:
    """Parse ``endpoint_url`` into ``(is_loopback, host, port, normalized_url)``.

    An empty ``endpoint_url`` defaults to ``http://127.0.0.1:8790``.
    """
    raw = str(endpoint_url or "").strip()
    if not raw:
        return True, DEFAULT_STEM_HOST, DEFAULT_STEM_PORT, f"http://{DEFAULT_STEM_HOST}:{DEFAULT_STEM_PORT}"

    candidate = raw if "://" in raw else f"http://{raw}"
    parsed = urllib.parse.urlparse(candidate)
    host = (parsed.hostname or "").strip().lower()
    if not host:
        return False, "", DEFAULT_STEM_PORT, raw
    try:
        port = int(parsed.port) if parsed.port is not None else DEFAULT_STEM_PORT
    except ValueError:
        return False, host, DEFAULT_STEM_PORT, raw
    is_loopback = host in _LOOPBACK_HOSTS
    scheme = parsed.scheme if parsed.scheme in ("http", "https") else "http"
    host_fmt = f"[{host}]" if ":" in host else host
    norm_url = f"{scheme}://{host_fmt}:{port}"
    return is_loopback, host, port, norm_url


def _atomic_write_json(path: Path, payload: Dict[str, Any]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    data = (json.dumps(payload, indent=2, ensure_ascii=True) + "\n").encode("utf-8")
    fd, tmp_name = tempfile.mkstemp(prefix=f".{path.name}.", suffix=".tmp", dir=str(path.parent))
    tmp_path = Path(tmp_name)
    try:
        with os.fdopen(fd, "wb") as handle:
            handle.write(data)
            handle.flush()
        os.replace(tmp_path, path)
    except Exception:
        try:
            if tmp_path.exists():
                tmp_path.unlink()
        except OSError:
            pass
        raise


def _has_checkpoint_files(checkpoint_dir: Path) -> bool:
    if not checkpoint_dir.is_dir():
        return False
    return (
        (checkpoint_dir / "config.json").is_file()
        or (checkpoint_dir / "ace_step_transformer").is_dir()
    )


class LocalStemServerManager:
    """Thread-safe lifecycle supervisor for Apollo's local ACE-Step GPU HTTP server."""

    def __init__(
        self,
        *,
        config_path: Optional[Union[str, Path]] = None,
        runtime_dir: Optional[Union[str, Path]] = None,
        prefs_path: Optional[Union[str, Path]] = None,
        venv_python: Optional[Union[str, Path]] = None,
        checkpoint_dir: Optional[Union[str, Path]] = None,
        server_script: Optional[Union[str, Path]] = None,
        default_idle_offload_seconds: int = DEFAULT_IDLE_OFFLOAD_SECONDS,
        popen_factory: Optional[Callable[..., Any]] = None,
    ) -> None:
        self._lock = threading.RLock()
        home_apollo = Path.home() / ".apollo"

        self._config_path = Path(config_path) if config_path is not None else (home_apollo / "stem_provider.json")
        self._runtime_dir = Path(runtime_dir) if runtime_dir is not None else (home_apollo / "_runtime")
        self._prefs_path = Path(prefs_path) if prefs_path is not None else (home_apollo / "stem_server_prefs.json")

        self._explicit_venv_python = Path(venv_python) if venv_python is not None else None
        self._explicit_checkpoint_dir = Path(checkpoint_dir) if checkpoint_dir is not None else None
        self._explicit_server_script = Path(server_script) if server_script is not None else None

        self._default_idle_offload_seconds = max(0, int(default_idle_offload_seconds))
        self._popen_factory = popen_factory

        self._proc: Optional[Any] = None
        self._proc_port: Optional[int] = None
        self._proc_host: str = DEFAULT_STEM_HOST
        self._control_token: str = ""
        self._spawned_script_sha256: str = ""
        self._lockfile_path: Optional[Path] = None
        self._log_ring: Deque[str] = collections.deque(maxlen=200)
        self._last_stage: Dict[str, Any] = {}
        self._last_error: str = ""
        self._log_thread: Optional[threading.Thread] = None

    # ------------------------------------------------------------------
    # Auto-detection & configuration helpers (pure stdlib)
    # ------------------------------------------------------------------

    def resolve_paths(self) -> Dict[str, Any]:
        """Auto-detect sidecar Python, ACE-Step checkpoint dir, and server script."""
        home_apollo = Path.home() / ".apollo"

        if self._explicit_venv_python is not None:
            venv_py = self._explicit_venv_python
        else:
            env_py = os.environ.get("APOLLO_STEM_VENV_PYTHON", "").strip()
            if env_py:
                venv_py = Path(env_py)
            elif os.name == "nt":
                venv_py = home_apollo / "venv-stem-gpu" / "Scripts" / "python.exe"
            else:
                venv_py = home_apollo / "venv-stem-gpu" / "bin" / "python"

        if self._explicit_checkpoint_dir is not None:
            ckpt_dir = self._explicit_checkpoint_dir
        else:
            env_ckpt = os.environ.get("ACE_STEP_CHECKPOINT_DIR", "").strip()
            ckpt_dir = Path(env_ckpt) if env_ckpt else (home_apollo / "models" / "ace-step-v1")

        if self._explicit_server_script is not None:
            script_path = self._explicit_server_script
        else:
            script_path = Path(__file__).resolve().parents[2] / "notebooks" / "apollo_slice12_ace_step_colab.py"

        venv_found = venv_py.is_file()
        ckpt_found = _has_checkpoint_files(ckpt_dir)
        script_found = script_path.is_file()
        return {
            "venv_python": venv_py,
            "checkpoint_dir": ckpt_dir,
            "server_script": script_path,
            "venv_python_found": venv_found,
            "checkpoint_dir_found": ckpt_found,
            "server_script_found": script_found,
            "local_install_detected": bool(venv_found and ckpt_found and script_found),
            "log_path": self._runtime_dir / "stem_server.log",
        }

    def _load_effective_config(self, config: Optional[Any] = None) -> Dict[str, str]:
        """Read ``backend``, ``endpoint_url``, ``api_key`` without heavy imports."""
        backend = "disabled"
        endpoint_url = ""
        api_key = ""

        if config is not None:
            if isinstance(config, Mapping):
                backend = str(config.get("backend") or "disabled").strip().lower()
                endpoint_url = str(config.get("endpoint_url") or "").strip()
                api_key = str(config.get("api_key") or "").strip()
            else:
                backend = str(getattr(config, "backend", "disabled") or "disabled").strip().lower()
                endpoint_url = str(getattr(config, "endpoint_url", "") or "").strip()
                api_key = str(getattr(config, "api_key", "") or "").strip()
            return {"backend": backend, "endpoint_url": endpoint_url, "api_key": api_key}

        if self._config_path.is_file():
            try:
                parsed = json.loads(self._config_path.read_text(encoding="utf-8"))
                if isinstance(parsed, dict):
                    backend = str(parsed.get("backend") or "disabled").strip().lower()
                    endpoint_url = str(parsed.get("endpoint_url") or "").strip()
                    api_key = str(parsed.get("api_key") or "").strip()
            except (OSError, ValueError):
                pass

        env_backend = os.environ.get("APOLLO_STEM_BACKEND", "").strip()
        if env_backend:
            backend = env_backend.lower()
        env_endpoint = os.environ.get("APOLLO_STEM_ENDPOINT", "").strip()
        if env_endpoint:
            endpoint_url = env_endpoint
        env_api_key = os.environ.get("APOLLO_STEM_API_KEY", "").strip()
        if env_api_key:
            api_key = env_api_key

        return {"backend": backend, "endpoint_url": endpoint_url, "api_key": api_key}

    def _load_saved_idle_offload_seconds(self) -> int:
        if self._prefs_path.is_file():
            try:
                data = json.loads(self._prefs_path.read_text(encoding="utf-8"))
                if isinstance(data, dict) and "idle_offload_seconds" in data:
                    val = data["idle_offload_seconds"]
                    if not isinstance(val, bool):
                        return max(0, int(val))
            except (OSError, ValueError, TypeError):
                pass
        return self._default_idle_offload_seconds

    def _save_idle_offload_seconds(self, seconds: int) -> None:
        val = max(0, int(seconds))
        existing: Dict[str, Any] = {}
        if self._prefs_path.is_file():
            try:
                parsed = json.loads(self._prefs_path.read_text(encoding="utf-8"))
                if isinstance(parsed, dict):
                    existing = parsed
            except (OSError, ValueError):
                existing = {}
        existing["idle_offload_seconds"] = val
        existing["updated_at"] = time.time()
        _atomic_write_json(self._prefs_path, existing)

    # ------------------------------------------------------------------
    # HTTP / TCP probes & control helpers
    # ------------------------------------------------------------------

    @staticmethod
    def _is_tcp_port_open(host: str, port: int, timeout: float = 0.25) -> bool:
        """Return True if any process is bound/listening on ``(host, port)``."""
        target_host = "127.0.0.1" if host == "localhost" else host
        family = socket.AF_INET6 if ":" in target_host else socket.AF_INET
        try:
            with socket.socket(family, socket.SOCK_STREAM) as probe_sock:
                if os.name == "nt" and hasattr(socket, "SO_EXCLUSIVEADDRUSE"):
                    probe_sock.setsockopt(socket.SOL_SOCKET, socket.SO_EXCLUSIVEADDRUSE, 1)  # type: ignore[attr-defined]
                probe_sock.bind((target_host, int(port)))
        except OSError:
            return True
        if os.name == "nt":
            # On Windows, SO_EXCLUSIVEADDRUSE bind succeeds iff no listener owns the port.
            return False
        try:
            with socket.create_connection((target_host, int(port)), timeout=timeout):
                return True
        except OSError:
            return False

    @staticmethod
    def _probe_health(
        host: str,
        port: int,
        *,
        api_key: str = "",
        timeout: float = DEFAULT_HEALTH_PROBE_TIMEOUT,
    ) -> Optional[Dict[str, Any]]:
        """Probe ``GET /health`` (0.8s timeout) and validate ``neural_stem_v1`` contract."""
        host_fmt = f"[{host}]" if ":" in host else host
        url = f"http://{host_fmt}:{int(port)}/health"
        headers = {
            "Accept": "application/json",
            "User-Agent": "Apollo-LocalStemServerManager/1.0",
        }
        if api_key:
            headers["Authorization"] = f"Bearer {api_key}"
        req = urllib.request.Request(url, method="GET", headers=headers)
        try:
            with urllib.request.urlopen(req, timeout=timeout) as resp:
                if getattr(resp, "status", 200) != 200:
                    return None
                raw = resp.read()
            parsed = json.loads(raw.decode("utf-8"))
            if isinstance(parsed, dict) and parsed.get("schema_version") == NEURAL_STEM_CONTRACT_VERSION:
                return parsed
            return None
        except (urllib.error.URLError, TimeoutError, OSError, ValueError):
            return None

    def _post_control(
        self,
        host: str,
        port: int,
        path: str,
        payload: Optional[Dict[str, Any]] = None,
        *,
        timeout: float = 3.0,
        control_token: Optional[str] = None,
    ) -> Tuple[bool, Optional[Dict[str, Any]], str]:
        host_fmt = f"[{host}]" if ":" in host else host
        url = f"http://{host_fmt}:{int(port)}{path}"
        body = json.dumps(payload if payload is not None else {}).encode("utf-8")
        headers = {
            "Content-Type": "application/json",
            "Accept": "application/json",
            "User-Agent": "Apollo-LocalStemServerManager/1.0",
        }
        token = self._control_token if control_token is None else str(control_token)
        if token:
            headers["X-Apollo-Control-Token"] = token
        req = urllib.request.Request(url, data=body, method="POST", headers=headers)
        try:
            with urllib.request.urlopen(req, timeout=timeout) as resp:
                raw = resp.read()
            parsed = json.loads(raw.decode("utf-8")) if raw else {}
            return True, (parsed if isinstance(parsed, dict) else {}), ""
        except urllib.error.HTTPError as exc:
            code = exc.code
            try:
                exc.close()
            except Exception:
                pass
            return False, None, f"Control request {path} failed with HTTP {code}."
        except (urllib.error.URLError, TimeoutError, OSError, ValueError) as exc:
            return False, None, f"Control request {path} failed: {exc}"

    # ------------------------------------------------------------------
    # Atomic cross-process lockfile management
    # ------------------------------------------------------------------

    def _lockfile_for_port(self, port: int) -> Path:
        return self._runtime_dir / f"stem_server_{int(port)}.lock"

    def _read_raw_lockfile(self, port: int) -> Optional[Dict[str, Any]]:
        """Read lockfile JSON for ``port`` without pruning (returns None if missing/invalid)."""
        lock_path = self._lockfile_for_port(port)
        if not lock_path.is_file():
            return None
        try:
            data = json.loads(lock_path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            return None
        if not isinstance(data, dict):
            return None
        if int(data.get("port") or 0) not in (0, int(port)):
            return None
        return data

    def _read_active_lockfile(
        self,
        port: int,
        health: Optional[Dict[str, Any]] = None,
    ) -> Optional[Dict[str, Any]]:
        """Return lockfile dict if ``port`` is backed by a live Apollo-managed lockfile."""
        lock_path = self._lockfile_for_port(port)
        if not lock_path.is_file():
            return None
        try:
            data = json.loads(lock_path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            return None
        if not isinstance(data, dict):
            return None
        if int(data.get("port") or 0) not in (0, int(port)):
            return None

        health_pid = int(health.get("pid") or 0) if isinstance(health, dict) else 0
        lock_pid = int(data.get("pid") or 0)
        launcher_pid = int(data.get("launcher_pid") or 0)

        if health_pid > 0 and (lock_pid == health_pid or launcher_pid == health_pid):
            return data
        if lock_pid > 0 and is_pid_alive(lock_pid):
            return data
        if launcher_pid > 0 and is_pid_alive(launcher_pid):
            return data

        # Prune dead lockfiles so externally started servers are never misclassified as Apollo-managed
        self._prune_stale_lockfile(lock_path)
        return None

    def _prune_stale_lockfile(self, lock_path: Path) -> bool:
        """Delete stale lockfile if its PIDs are dead. Returns True if lockfile is absent/pruned."""
        if not lock_path.exists():
            return True
        try:
            data = json.loads(lock_path.read_text(encoding="utf-8"))
            if not isinstance(data, dict):
                lock_path.unlink(missing_ok=True)
                return True
            child_pid = int(data.get("pid") or 0)
            owner_pid = int(data.get("managed_by_pid") or 0)
            started_at = float(data.get("started_at") or 0.0)
            age_seconds = max(0.0, time.time() - started_at) if started_at > 0.0 else 9999.0

            # Once the child GPU server PID is recorded, child liveness is authoritative:
            # if the child server is dead, the lock is stale even if Windows recycled owner_pid.
            if child_pid > 0:
                if is_pid_alive(child_pid):
                    return False
                lock_path.unlink(missing_ok=True)
                return True

            # Pre-spawn handshake (child_pid == 0): only valid while another live owner
            # is within a short spawn window (< 20s) so recycled/crashed PIDs never deadlock.
            if owner_pid > 0 and owner_pid != os.getpid() and age_seconds < 20.0 and is_pid_alive(owner_pid):
                return False
            lock_path.unlink(missing_ok=True)
            return True
        except (OSError, ValueError, TypeError):
            try:
                lock_path.unlink(missing_ok=True)
            except OSError:
                pass
            return True

    def _acquire_lockfile(self, port: int, log_path: Path) -> Tuple[bool, Path]:
        self._runtime_dir.mkdir(parents=True, exist_ok=True)
        lock_path = self._lockfile_for_port(port)
        self._prune_stale_lockfile(lock_path)
        payload = {
            "pid": 0,
            "launcher_pid": 0,
            "port": int(port),
            "managed_by_pid": os.getpid(),
            "started_at": time.time(),
            "log_path": str(log_path),
            "script_sha256": "",
            "control_token": "",
        }
        try:
            fd = os.open(str(lock_path), os.O_CREAT | os.O_EXCL | os.O_WRONLY)
            try:
                with os.fdopen(fd, "w", encoding="utf-8") as handle:
                    json.dump(payload, handle, indent=2, ensure_ascii=True)
                    handle.write("\n")
            except Exception:
                try:
                    lock_path.unlink(missing_ok=True)
                except OSError:
                    pass
                raise
            return True, lock_path
        except FileExistsError:
            return False, lock_path

    def _update_lockfile_pid(
        self,
        lock_path: Path,
        child_pid: int,
        port: int,
        log_path: Path,
        *,
        launcher_pid: Optional[int] = None,
        script_sha256: str = "",
        control_token: str = "",
    ) -> None:
        payload = {
            "pid": int(child_pid),
            "launcher_pid": int(launcher_pid if launcher_pid is not None else child_pid),
            "port": int(port),
            "managed_by_pid": os.getpid(),
            "started_at": time.time(),
            "log_path": str(log_path),
            "script_sha256": str(script_sha256 or ""),
            "control_token": str(control_token or ""),
        }
        try:
            _atomic_write_json(lock_path, payload)
        except OSError:
            pass

    def _release_lockfile(self, lock_path: Optional[Path] = None) -> None:
        target = lock_path or self._lockfile_path
        if target is None:
            return
        try:
            if target.is_file():
                try:
                    data = json.loads(target.read_text(encoding="utf-8"))
                    if isinstance(data, dict) and int(data.get("managed_by_pid") or 0) == os.getpid():
                        target.unlink(missing_ok=True)
                except (OSError, ValueError, TypeError):
                    target.unlink(missing_ok=True)
        except OSError:
            pass
        if target == self._lockfile_path:
            self._lockfile_path = None

    # ------------------------------------------------------------------
    # Process management helpers
    # ------------------------------------------------------------------

    def _is_managed_alive_locked(self) -> bool:
        if self._proc is None:
            return False
        return self._proc.poll() is None

    def _start_log_tee(self, proc: Any, log_path: Path) -> None:
        stdout = getattr(proc, "stdout", None)
        if stdout is None:
            return
        log_path.parent.mkdir(parents=True, exist_ok=True)

        def _reader() -> None:
            try:
                with open(log_path, "a", encoding="utf-8", errors="replace") as log_file:
                    for raw_line in iter(stdout.readline, b""):
                        if not raw_line:
                            break
                        if isinstance(raw_line, bytes):
                            line = raw_line.decode("utf-8", errors="replace").rstrip("\r\n")
                        else:
                            line = str(raw_line).rstrip("\r\n")
                        self._log_ring.append(line)
                        log_file.write(line + "\n")
                        log_file.flush()
                        if "[APOLLO_STEM_STAGE]" in line:
                            try:
                                idx = line.index("[APOLLO_STEM_STAGE]") + len("[APOLLO_STEM_STAGE]")
                                parsed = json.loads(line[idx:].strip())
                                if isinstance(parsed, dict):
                                    with self._lock:
                                        self._last_stage = parsed
                            except ValueError:
                                pass
            except Exception:
                pass

        t = threading.Thread(target=_reader, name="apollo-stem-log-tee", daemon=True)
        self._log_thread = t
        t.start()

    def _spawn_subprocess(self, cmd: list[str], log_path: Path) -> Any:
        if self._popen_factory is not None:
            return self._popen_factory(cmd, log_path)

        kwargs: Dict[str, Any] = {
            "stdin": subprocess.DEVNULL,
            "stdout": subprocess.PIPE,
            "stderr": subprocess.STDOUT,
            "close_fds": os.name != "nt",
        }
        if os.name == "nt":
            creationflags = merge_no_window_flags(
                getattr(subprocess, "CREATE_NEW_PROCESS_GROUP", 0)
            )
            kwargs["creationflags"] = creationflags
            si = subprocess.STARTUPINFO()
            si.dwFlags |= getattr(subprocess, "STARTF_USESHOWWINDOW", 0)
            si.wShowWindow = getattr(subprocess, "SW_HIDE", 0)
            kwargs["startupinfo"] = si
        return subprocess.Popen(cmd, **kwargs)

    # ------------------------------------------------------------------
    # Public Lifecycle API
    # ------------------------------------------------------------------

    def get_status(self, *, config: Optional[Any] = None) -> Dict[str, Any]:
        """Return non-blocking status telemetry for the local GPU stem server."""
        paths = self.resolve_paths()
        cfg = self._load_effective_config(config)
        backend = cfg["backend"]
        is_loopback, host, port, norm_url = parse_loopback_endpoint(cfg["endpoint_url"])
        saved_idle = self._load_saved_idle_offload_seconds()

        with self._lock:
            managed = self._is_managed_alive_locked()
            managed_pid = int(getattr(self._proc, "pid", 0)) if managed else 0
            if not managed and self._proc is not None:
                # Child/launcher stub exited; clear handle and prune lockfile only if child PID is dead
                self._proc = None
                self._proc_port = None
                if self._lockfile_path is not None and self._prune_stale_lockfile(self._lockfile_path):
                    self._lockfile_path = None
            last_stage = dict(self._last_stage)
            last_err = self._last_error

        health: Optional[Dict[str, Any]] = None
        probe_host = self._proc_host if managed else host
        probe_port = self._proc_port if (managed and self._proc_port) else port
        if is_loopback and (backend in ("local_gpu_http", "disabled") or managed):
            if self._is_tcp_port_open(probe_host, probe_port):
                health = self._probe_health(
                    probe_host,
                    probe_port,
                    api_key=cfg["api_key"],
                    timeout=DEFAULT_HEALTH_PROBE_TIMEOUT,
                )

        expected_sha = compute_script_sha256(paths["server_script"]) if paths["server_script_found"] else ""

        if health is not None:
            lock_data = self._read_active_lockfile(probe_port, health)
            server_stale, role_ver, reported_sha = _evaluate_server_staleness(health, expected_sha)
            is_managed = managed or (lock_data is not None)
            return {
                "ok": True,
                "state": str(health.get("state") or ("ready" if health.get("warm") else "idle_cold")),
                "progress": float(health.get("progress") or (1.0 if health.get("warm") else 0.0)),
                "detail": str(health.get("stage_detail") or health.get("reason") or ""),
                "available": bool(health.get("available")),
                "warm": bool(health.get("warm")),
                "managed_by_apollo": is_managed,
                "server_stale": server_stale,
                "role_adherence_version": role_ver,
                "script_sha256": reported_sha,
                "local_install_detected": paths["local_install_detected"],
                "venv_python_found": paths["venv_python_found"],
                "checkpoint_dir_found": paths["checkpoint_dir_found"],
                "endpoint_url": norm_url,
                "backend": backend,
                "is_loopback": is_loopback,
                "device": str(health.get("device") or ""),
                "vram_mb": float(health.get("vram_mb") or 0.0),
                "uptime_seconds": float(health.get("uptime_seconds") or 0.0),
                "idle_offload_seconds": int(health.get("idle_offload_seconds", saved_idle)),
                "idle_remaining_seconds": health.get("idle_remaining_seconds"),
                "log_path": str(paths["log_path"]),
                "pid": int(health.get("pid") or managed_pid or 0),
                "error": "",
            }

        if managed:
            stage_state = str(last_stage.get("state") or "starting")
            stage_progress = float(last_stage.get("progress") or 0.05)
            stage_detail = str(last_stage.get("detail") or f"Starting local ACE-Step GPU server ({host}:{port})...")
            return {
                "ok": True,
                "state": stage_state,
                "progress": stage_progress,
                "detail": stage_detail,
                "available": False,
                "warm": False,
                "managed_by_apollo": True,
                "server_stale": False,
                "role_adherence_version": "",
                "script_sha256": "",
                "local_install_detected": paths["local_install_detected"],
                "venv_python_found": paths["venv_python_found"],
                "checkpoint_dir_found": paths["checkpoint_dir_found"],
                "endpoint_url": norm_url,
                "backend": backend,
                "is_loopback": is_loopback,
                "device": "",
                "vram_mb": 0.0,
                "uptime_seconds": 0.0,
                "idle_offload_seconds": saved_idle,
                "idle_remaining_seconds": None,
                "log_path": str(paths["log_path"]),
                "pid": managed_pid,
                "error": "",
            }

        return {
            "ok": True,
            "state": "stopped",
            "progress": 0.0,
            "detail": (
                "Local GPU ACE-Step install detected; click Start GPU or generate a stem to launch."
                if paths["local_install_detected"]
                else "Local GPU ACE-Step server is stopped."
            ),
            "available": False,
            "warm": False,
            "managed_by_apollo": False,
            "server_stale": False,
            "role_adherence_version": "",
            "script_sha256": "",
            "local_install_detected": paths["local_install_detected"],
            "venv_python_found": paths["venv_python_found"],
            "checkpoint_dir_found": paths["checkpoint_dir_found"],
            "endpoint_url": norm_url,
            "backend": backend,
            "is_loopback": is_loopback,
            "device": "",
            "vram_mb": 0.0,
            "uptime_seconds": 0.0,
            "idle_offload_seconds": saved_idle,
            "idle_remaining_seconds": None,
            "log_path": str(paths["log_path"]),
            "pid": 0,
            "error": last_err,
        }

    def _wait_for_port_release(self, host: str, port: int, timeout_seconds: float = 5.0) -> bool:
        deadline = time.monotonic() + max(0.1, float(timeout_seconds))
        while time.monotonic() < deadline:
            if not self._is_tcp_port_open(host, port):
                return True
            time.sleep(0.1)
        return not self._is_tcp_port_open(host, port)

    def _recycle_stale_managed_server_locked(
        self,
        host: str,
        port: int,
        health: Dict[str, Any],
        lock_data: Optional[Dict[str, Any]],
    ) -> bool:
        """Gracefully shut down a stale Apollo-managed loopback server and wait for port release."""
        ctrl_token = self._control_token or str((lock_data or {}).get("control_token") or "").strip()
        shutdown_ok, _, _ = self._post_control(
            host, port, "/v1/internal/shutdown", {}, timeout=2.0, control_token=ctrl_token
        )

        port_released = self._wait_for_port_release(
            host, port, timeout_seconds=3.0 if shutdown_ok else 0.3
        )

        if not port_released:
            candidate_pids: list[int] = []
            for raw_pid in (
                health.get("pid"),
                (lock_data or {}).get("pid"),
                (lock_data or {}).get("launcher_pid"),
                getattr(self._proc, "pid", 0) if (self._proc is not None and self._proc_port == port) else 0,
            ):
                try:
                    pid_val = int(raw_pid or 0)
                except (TypeError, ValueError):
                    pid_val = 0
                if pid_val > 0 and pid_val != os.getpid() and pid_val not in candidate_pids:
                    candidate_pids.append(pid_val)

            for pid_val in candidate_pids:
                _terminate_pid_tree(pid_val)

            if self._proc is not None and self._proc_port == port:
                try:
                    if self._proc.poll() is None:
                        self._proc.terminate()
                    self._proc.wait(timeout=2.0)
                except Exception:
                    try:
                        self._proc.kill()
                        self._proc.wait(timeout=2.0)
                    except Exception:
                        pass

            port_released = self._wait_for_port_release(host, port, timeout_seconds=5.0)

        if self._proc is not None and self._proc_port == port:
            self._proc = None
            self._proc_port = None
            self._control_token = ""
            self._spawned_script_sha256 = ""

        lock_path = self._lockfile_for_port(port)
        try:
            lock_path.unlink(missing_ok=True)
        except OSError:
            pass
        if self._lockfile_path == lock_path:
            self._lockfile_path = None

        return port_released

    def ensure_started(
        self,
        *,
        preload: bool = True,
        wait_for_http_seconds: float = 15.0,
        wait_for_ready_seconds: float = 0.0,
        config: Optional[Any] = None,
    ) -> Dict[str, Any]:
        """Idempotently ensure the local loopback ACE-Step GPU server is running."""
        paths = self.resolve_paths()
        cfg = self._load_effective_config(config)
        backend = cfg["backend"]
        is_loopback, host, port, norm_url = parse_loopback_endpoint(cfg["endpoint_url"])
        expected_sha = compute_script_sha256(paths["server_script"]) if paths["server_script_found"] else ""

        # Strict loopback-only local_gpu_http guard
        if backend != "local_gpu_http" or not is_loopback:
            msg = (
                f"Auto-spawn refused: backend={backend!r}, endpoint={norm_url!r} "
                "(local GPU auto-start requires backend='local_gpu_http' on a loopback host)."
            )
            status = self.get_status(config=cfg)
            status["ok"] = False
            status["error"] = msg
            status["detail"] = msg
            return status

        with self._lock:
            # 1. Check if a listener already owns (host, port) -> reuse, recycle stale Apollo-managed, or fail fast
            port_occupied = self._is_tcp_port_open(host, port)
            if port_occupied:
                health = self._probe_health(
                    host,
                    port,
                    api_key=cfg["api_key"],
                    timeout=DEFAULT_HEALTH_PROBE_TIMEOUT,
                )
                if health is not None:
                    server_stale, _, _ = _evaluate_server_staleness(health, expected_sha)
                    active_requests = int(health.get("active_requests") or 0)
                    in_process_managed = self._is_managed_alive_locked() and self._proc_port == port
                    lock_data = self._read_active_lockfile(port, health)
                    is_apollo_managed = in_process_managed or (lock_data is not None)
                    already_spawned_same_script = (
                        in_process_managed
                        and bool(expected_sha)
                        and self._spawned_script_sha256 == expected_sha
                    )
                    can_respawn = bool(paths["venv_python_found"] and paths["server_script_found"])

                    if (
                        server_stale
                        and is_apollo_managed
                        and active_requests == 0
                        and not already_spawned_same_script
                        and can_respawn
                    ):
                        released = self._recycle_stale_managed_server_locked(host, port, health, lock_data)
                        if not released:
                            msg = f"Failed to recycle stale Apollo stem server on port {port} (port remained busy)."
                            self._last_error = msg
                            status = self.get_status(config=cfg)
                            status["ok"] = False
                            status["error"] = msg
                            status["detail"] = msg
                            return status
                    else:
                        if preload and not health.get("warm") and health.get("state") != "loading_weights":
                            ctrl_tok = self._control_token or str((lock_data or {}).get("control_token") or "")
                            self._post_control(
                                host, port, "/v1/internal/warmup", {}, timeout=2.0, control_token=ctrl_tok
                            )
                        if wait_for_ready_seconds > 0.0:
                            self._wait_until_ready(
                                host, port, cfg["api_key"], wait_for_ready_seconds, require_warm=preload
                            )
                        return self.get_status(config=cfg)
                else:
                    # Another non-Apollo process owns the port (not our starting child)
                    if not (self._is_managed_alive_locked() and self._proc_port == port):
                        msg = f"Port {port} is already in use by another process (not Apollo ACE-Step)."
                        self._last_error = msg
                        status = self.get_status(config=cfg)
                        status["ok"] = False
                        status["state"] = "error"
                        status["error"] = msg
                        status["detail"] = msg
                        return status

            # 2. If we already have a managed child starting up on this port, wait/reuse it
            if self._is_managed_alive_locked() and self._proc_port == port:
                if wait_for_http_seconds > 0.0:
                    self._wait_for_http(host, port, cfg["api_key"], wait_for_http_seconds)
                if wait_for_ready_seconds > 0.0:
                    self._wait_until_ready(host, port, cfg["api_key"], wait_for_ready_seconds, require_warm=preload)
                return self.get_status(config=cfg)

            # 4. Verify local runtime files exist
            if not paths["venv_python_found"]:
                msg = f"Local GPU sidecar Python not found at '{paths['venv_python']}'."
                self._last_error = msg
                status = self.get_status(config=cfg)
                status["ok"] = False
                status["state"] = "error"
                status["error"] = msg
                status["detail"] = msg
                return status

            if not paths["server_script_found"]:
                msg = f"ACE-Step server script not found at '{paths['server_script']}'."
                self._last_error = msg
                status = self.get_status(config=cfg)
                status["ok"] = False
                status["state"] = "error"
                status["error"] = msg
                status["detail"] = msg
                return status

            # 5. Atomic cross-process lockfile
            acquired, lock_path = self._acquire_lockfile(port, paths["log_path"])
            if not acquired:
                # Another Apollo instance is spawning on this port; wait briefly for its /health
                deadline = time.monotonic() + min(10.0, max(2.0, wait_for_http_seconds))
                while time.monotonic() < deadline:
                    h = self._probe_health(host, port, api_key=cfg["api_key"], timeout=DEFAULT_HEALTH_PROBE_TIMEOUT)
                    if h is not None:
                        return self.get_status(config=cfg)
                    if self._prune_stale_lockfile(lock_path):
                        acquired, lock_path = self._acquire_lockfile(port, paths["log_path"])
                        if acquired:
                            break
                    time.sleep(0.25)
                if not acquired:
                    msg = f"Another Apollo process holds the startup lock for port {port} ({lock_path})."
                    self._last_error = msg
                    status = self.get_status(config=cfg)
                    status["ok"] = False
                    status["state"] = "error"
                    status["error"] = msg
                    status["detail"] = msg
                    return status

            # 6. Spawn console-free GPU server subprocess
            idle_seconds = self._load_saved_idle_offload_seconds()
            control_token = secrets.token_urlsafe(24)
            cmd = [
                str(paths["venv_python"]),
                "-X",
                "utf8",
                "-u",
                str(paths["server_script"]),
                "--host",
                host,
                "--port",
                str(port),
                "--dtype",
                "auto",
                "--isolate-stem",
                "auto",
                "--cpu-offload",
                "--idle-offload-seconds",
                str(idle_seconds),
                "--parent-pid",
                str(os.getpid()),
                "--control-token",
                control_token,
            ]
            if paths["checkpoint_dir_found"]:
                cmd.extend(["--checkpoint-dir", str(paths["checkpoint_dir"])])
            if cfg["api_key"]:
                cmd.extend(["--api-key", cfg["api_key"]])

            try:
                self._last_stage = {
                    "state": "starting",
                    "progress": 0.05,
                    "detail": f"Launching local ACE-Step GPU server on {host}:{port}...",
                }
                self._last_error = ""
                proc = self._spawn_subprocess(cmd, paths["log_path"])
                launcher_pid = int(getattr(proc, "pid", 0))
                self._proc = proc
                self._proc_host = host
                self._proc_port = port
                self._control_token = control_token
                self._spawned_script_sha256 = expected_sha
                self._lockfile_path = lock_path
                self._update_lockfile_pid(
                    lock_path,
                    launcher_pid,
                    port,
                    paths["log_path"],
                    launcher_pid=launcher_pid,
                    script_sha256=expected_sha,
                    control_token=control_token,
                )
                self._start_log_tee(proc, paths["log_path"])
            except Exception as exc:
                self._release_lockfile(lock_path)
                msg = f"Failed to spawn local GPU stem server: {exc}"
                self._last_error = msg
                status = self.get_status(config=cfg)
                status["ok"] = False
                status["state"] = "error"
                status["error"] = msg
                status["detail"] = msg
                return status

            # Wait briefly for HTTP /health to come online so concurrent callers immediately reuse it
            if wait_for_http_seconds > 0.0:
                health_after_spawn = self._wait_for_http_health(host, port, cfg["api_key"], wait_for_http_seconds)
                if health_after_spawn is None:
                    if self._proc is not None and self._proc.poll() is not None:
                        rc = self._proc.poll()
                        tail = " | ".join(list(self._log_ring)[-4:])
                        msg = f"Local GPU stem server exited early (code {rc}). {tail}".strip()
                        self._proc = None
                        self._proc_port = None
                        self._spawned_script_sha256 = ""
                        self._release_lockfile()
                        self._last_error = msg
                        status = self.get_status(config=cfg)
                        status["ok"] = False
                        status["state"] = "error"
                        status["error"] = msg
                        status["detail"] = msg
                        return status
                else:
                    real_pid = int(health_after_spawn.get("pid") or launcher_pid)
                    reported_sha = str(health_after_spawn.get("script_sha256") or expected_sha)
                    self._update_lockfile_pid(
                        lock_path,
                        real_pid,
                        port,
                        paths["log_path"],
                        launcher_pid=launcher_pid,
                        script_sha256=reported_sha,
                        control_token=control_token,
                    )
                    if preload:
                        self._post_control(host, port, "/v1/internal/warmup", {}, timeout=2.0)

            if wait_for_ready_seconds > 0.0:
                self._wait_until_ready(host, port, cfg["api_key"], wait_for_ready_seconds, require_warm=preload)

            return self.get_status(config=cfg)

    def _wait_for_http_health(
        self,
        host: str,
        port: int,
        api_key: str,
        timeout_seconds: float,
    ) -> Optional[Dict[str, Any]]:
        deadline = time.monotonic() + max(0.1, float(timeout_seconds))
        while time.monotonic() < deadline:
            if self._is_tcp_port_open(host, port):
                health = self._probe_health(host, port, api_key=api_key, timeout=DEFAULT_HEALTH_PROBE_TIMEOUT)
                if health is not None:
                    return health
            if self._proc is not None and self._proc.poll() is not None:
                return None
            time.sleep(0.15)
        return None

    def _wait_for_http(self, host: str, port: int, api_key: str, timeout_seconds: float) -> bool:
        return self._wait_for_http_health(host, port, api_key, timeout_seconds) is not None

    def _wait_until_ready(
        self,
        host: str,
        port: int,
        api_key: str,
        timeout_seconds: float,
        *,
        require_warm: bool = False,
    ) -> Optional[Dict[str, Any]]:
        deadline = time.monotonic() + max(0.1, float(timeout_seconds))
        last_health: Optional[Dict[str, Any]] = None
        while time.monotonic() < deadline:
            health = self._probe_health(host, port, api_key=api_key, timeout=DEFAULT_HEALTH_PROBE_TIMEOUT)
            if health is not None:
                last_health = health
                state = str(health.get("state") or "")
                if state == "error":
                    return health
                if health.get("available"):
                    if not require_warm or bool(health.get("warm")) or state in ("ready", "idle_cold", "offloaded"):
                        if not (require_warm and state == "loading_weights"):
                            return health
            if self._proc is not None and self._proc.poll() is not None:
                return last_health
            time.sleep(0.25)
        return last_health

    def offload_vram(self, *, config: Optional[Any] = None) -> Dict[str, Any]:
        """Request immediate GPU VRAM offload while keeping the HTTP server alive."""
        cfg = self._load_effective_config(config)
        is_loopback, host, port, _ = parse_loopback_endpoint(cfg["endpoint_url"])
        if not is_loopback:
            status = self.get_status(config=cfg)
            status["ok"] = False
            status["error"] = "VRAM offload control is only supported on loopback endpoints."
            return status

        lock_data = self._read_active_lockfile(port)
        ctrl_token = self._control_token or str((lock_data or {}).get("control_token") or "").strip()
        ok, resp, err = self._post_control(
            host,
            port,
            "/v1/internal/offload",
            {},
            timeout=5.0,
            control_token=ctrl_token,
        )
        status = self.get_status(config=cfg)
        if not ok:
            status["ok"] = False
            status["error"] = err
        elif isinstance(resp, dict):
            status["offloaded"] = bool(resp.get("offloaded", True))
            if resp.get("busy"):
                status["busy"] = True
            if resp.get("ok") is False:
                status["ok"] = False
                msg = str(resp.get("detail") or resp.get("error") or "GPU server is currently busy.")
                status["error"] = msg
                status["detail"] = msg
        return status

    def set_idle_policy(
        self,
        *,
        idle_offload_seconds: Optional[int] = None,
        extend_seconds: Optional[int] = None,
        config: Optional[Any] = None,
    ) -> Dict[str, Any]:
        """Update idle VRAM offload policy (and persist default) and/or extend the active idle timer."""
        if idle_offload_seconds is not None:
            if isinstance(idle_offload_seconds, bool) or int(idle_offload_seconds) < 0:
                raise ValueError("idle_offload_seconds must be an integer >= 0")
            self._save_idle_offload_seconds(int(idle_offload_seconds))

        if extend_seconds is not None:
            if isinstance(extend_seconds, bool) or int(extend_seconds) < 0:
                raise ValueError("extend_seconds must be an integer >= 0")

        cfg = self._load_effective_config(config)
        is_loopback, host, port, _ = parse_loopback_endpoint(cfg["endpoint_url"])
        health = (
            self._probe_health(host, port, api_key=cfg["api_key"], timeout=DEFAULT_HEALTH_PROBE_TIMEOUT)
            if is_loopback
            else None
        )

        if health is not None and is_loopback:
            payload: Dict[str, Any] = {}
            if idle_offload_seconds is not None:
                payload["idle_offload_seconds"] = int(idle_offload_seconds)
            if extend_seconds is not None:
                payload["extend_seconds"] = int(extend_seconds)
            lock_data = self._read_active_lockfile(port, health)
            ctrl_token = self._control_token or str((lock_data or {}).get("control_token") or "").strip()
            ok, _, err = self._post_control(
                host,
                port,
                "/v1/internal/idle_policy",
                payload,
                timeout=3.0,
                control_token=ctrl_token,
            )
            status = self.get_status(config=cfg)
            if not ok:
                status["ok"] = False
                status["error"] = err
            return status

        return self.get_status(config=cfg)

    def extend_idle(self, seconds: int = 600, *, config: Optional[Any] = None) -> Dict[str, Any]:
        """Extend the current idle VRAM offload deadline by ``seconds`` (default +10 min)."""
        return self.set_idle_policy(extend_seconds=max(0, int(seconds)), config=config)

    def set_idle_offload_seconds(self, seconds: int, *, config: Optional[Any] = None) -> Dict[str, Any]:
        """Set & persist the idle VRAM offload timeout in seconds (``0`` disables offload)."""
        return self.set_idle_policy(idle_offload_seconds=max(0, int(seconds)), config=config)

    def stop_local(self, *, force: bool = False, config: Optional[Any] = None) -> Dict[str, Any]:
        """Stop the local GPU stem server. Refuses externally started servers unless ``force=True``."""
        cfg = self._load_effective_config(config)
        is_loopback, host, port, _ = parse_loopback_endpoint(cfg["endpoint_url"])

        with self._lock:
            managed_proc = self._is_managed_alive_locked()
            target_host = self._proc_host if (managed_proc and self._proc_host) else host
            target_port = self._proc_port if (managed_proc and self._proc_port) else port
            target_is_loopback = True if managed_proc else is_loopback

            # Probe health and active lockfile BEFORE tearing down self._proc so we capture
            # real child worker PID, Windows venv launcher_pid, and control_token.
            port_open = (
                self._is_tcp_port_open(target_host, target_port)
                if target_is_loopback
                else False
            )
            health = (
                self._probe_health(
                    target_host,
                    target_port,
                    api_key=cfg["api_key"],
                    timeout=1.0,
                )
                if port_open
                else None
            )
            active_lock = (
                self._read_active_lockfile(target_port, health)
                if target_is_loopback
                else None
            )
            raw_lock = (
                active_lock
                if active_lock is not None
                else (self._read_raw_lockfile(target_port) if (managed_proc and target_is_loopback) else None)
            )
            is_apollo_managed = managed_proc or (active_lock is not None)

            if is_apollo_managed:
                lock_info = active_lock or raw_lock or {}
                candidate_pids: list[int] = []
                for raw_pid in (
                    (health or {}).get("pid"),
                    lock_info.get("pid"),
                    lock_info.get("launcher_pid"),
                    getattr(self._proc, "pid", 0) if self._proc is not None else 0,
                ):
                    try:
                        pid_val = int(raw_pid or 0)
                    except (TypeError, ValueError):
                        pid_val = 0
                    if pid_val > 0 and pid_val != os.getpid() and pid_val not in candidate_pids:
                        candidate_pids.append(pid_val)

                ctrl_token = self._control_token or str(lock_info.get("control_token") or "").strip()
                shutdown_sent = False
                shutdown_ok = False
                if target_is_loopback and (port_open or health is not None):
                    shutdown_sent = True
                    shutdown_ok, _, _ = self._post_control(
                        target_host,
                        target_port,
                        "/v1/internal/shutdown",
                        {},
                        timeout=1.5,
                        control_token=ctrl_token,
                    )

                # Wait briefly for graceful exit + port release (2.5s if shutdown accepted)
                wait_budget = 2.5 if shutdown_ok else (0.3 if shutdown_sent else 0.0)
                if wait_budget > 0.0:
                    graceful_deadline = time.monotonic() + wait_budget
                    while time.monotonic() < graceful_deadline:
                        proc_done = (self._proc is None) or (self._proc.poll() is not None)
                        port_free = (not target_is_loopback) or (
                            not self._is_tcp_port_open(target_host, target_port)
                        )
                        pids_dead = not any(is_pid_alive(p) for p in candidate_pids)
                        if proc_done and port_free and pids_dead:
                            break
                        time.sleep(0.1)

                still_port_open = (
                    target_is_loopback and self._is_tcp_port_open(target_host, target_port)
                )
                still_alive_pids = [p for p in candidate_pids if is_pid_alive(p)]
                still_proc_alive = self._proc is not None and self._proc.poll() is None

                if still_port_open or still_alive_pids or still_proc_alive:
                    for pid_val in candidate_pids:
                        if still_port_open or is_pid_alive(pid_val):
                            _terminate_pid_tree(pid_val)
                    if self._proc is not None and self._proc.poll() is None:
                        try:
                            self._proc.terminate()
                            self._proc.wait(timeout=1.5)
                        except Exception:
                            try:
                                self._proc.kill()
                                self._proc.wait(timeout=1.5)
                            except Exception:
                                pass
                    elif self._proc is not None:
                        try:
                            self._proc.wait(timeout=0.5)
                        except Exception:
                            pass

                port_released = (
                    self._wait_for_port_release(target_host, target_port, timeout_seconds=5.0)
                    if target_is_loopback
                    else True
                )

                self._proc = None
                self._proc_port = None
                self._control_token = ""
                self._spawned_script_sha256 = ""

                lock_path = self._lockfile_for_port(target_port)
                try:
                    lock_path.unlink(missing_ok=True)
                except OSError:
                    pass
                if self._lockfile_path == lock_path:
                    self._lockfile_path = None
                elif self._lockfile_path is not None:
                    self._release_lockfile()

                if port_released:
                    self._last_error = ""
                    status = self.get_status(config=cfg)
                    status["stopped"] = True
                    return status

                msg = f"Port {target_port} remained busy after stop attempt."
                self._last_error = msg
                status = self.get_status(config=cfg)
                status["ok"] = False
                status["stopped"] = False
                status["error"] = msg
                status["detail"] = msg
                return status

            # Not managed by Apollo (and no live Apollo lockfile on this port)
            if self._proc is not None and self._proc.poll() is not None:
                self._proc = None
                self._proc_port = None
                self._release_lockfile()

        if health is None:
            status = self.get_status(config=cfg)
            status["stopped"] = True
            return status

        if not force:
            status = self.get_status(config=cfg)
            status["ok"] = False
            status["stopped"] = False
            status["error"] = (
                "Local GPU stem server was started externally (not managed by Apollo); "
                "pass force=True to request shutdown."
            )
            return status

        ok, _, err = self._post_control(host, port, "/v1/internal/shutdown", {}, timeout=3.0)
        port_released = (
            self._wait_for_port_release(host, port, timeout_seconds=5.0)
            if (ok and is_loopback)
            else (not self._is_tcp_port_open(host, port) if is_loopback else ok)
        )
        status = self.get_status(config=cfg)
        status["stopped"] = bool(port_released)
        if not ok:
            status["ok"] = False
            status["error"] = err
        elif not port_released:
            msg = f"Port {port} remained busy after stop attempt."
            status["ok"] = False
            status["error"] = msg
            status["detail"] = msg
        return status

    def shutdown_if_managed(self) -> None:
        """Cleanly terminate ONLY the Apollo-managed local GPU stem server (never external servers)."""
        with self._lock:
            has_live_proc = self._is_managed_alive_locked()
            has_live_owned_lock = False
            if not has_live_proc and self._lockfile_path is not None and self._proc_port is not None:
                raw_lock = self._read_raw_lockfile(self._proc_port)
                if raw_lock is not None and int(raw_lock.get("managed_by_pid") or 0) == os.getpid():
                    has_live_owned_lock = self._read_active_lockfile(self._proc_port) is not None
            if not has_live_proc and not has_live_owned_lock:
                self._proc = None
                self._proc_port = None
                self._release_lockfile()
                return
        try:
            self.stop_local(force=False)
        except Exception:
            with self._lock:
                if self._proc is not None:
                    try:
                        _terminate_pid_tree(int(getattr(self._proc, "pid", 0)))
                    except Exception:
                        pass
                    try:
                        self._proc.terminate()
                    except Exception:
                        pass
                    self._proc = None
                    self._proc_port = None
                self._release_lockfile()
