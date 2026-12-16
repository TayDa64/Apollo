"""Slice 21C — Stale Stem Server Auto-Recycle, Conditioning Header Forwarding & Orchestral Brass Gates (G21C-1..3).

Verifies:
- **G21C-1**: Stale Apollo-managed lockfile-backed loopback server (missing ``role_adherence_version``
  or mismatched ``script_sha256``) auto-recycles cleanly when ``active_requests == 0`` (both via
  ``/v1/internal/shutdown`` and via real PID termination fallback when pre-21C lockfile lacks
  ``control_token``), updates lockfile with real ``/health["pid"]``, ``launcher_pid``,
  ``script_sha256``, and ``control_token``, defers recycle while ``active_requests > 0``, and
  preserves zero-spawn reuse for external (non-lockfile) servers (``G16-STEM-4``) while still
  reporting ``server_stale == True``. Also verifies ``jsonrpc_server._handle_stems_generate``
  triggers ``ensure_started()`` on loopback when ``server_stale`` is True.
- **G21C-2**: End-to-end ``jsonrpc_server._handle_stems_generate`` with
  ``conditioning_mode="drums_bass_only"`` forwards ``X-Apollo-Conditioning-Mode: drums_bass_only``
  while keeping the outbound JSON body strictly compliant with frozen ``NeuralStemRequestV1``
  (zero extra JSON keys), activating ``DRUMS_BASS_ONLY_STRENGTH_BANDS``, ``guidance_interval=1.0``,
  compensated ``infer_step`` (actual executed steps ``>= 26``, not ``20``), and ``htdemucs_6s``
  for ``brass``.
- **G21C-3**: Orchestral ``build_stem_caption("brass", ..., genre=...)`` front-loads warm
  orchestral French horns, trumpets, and trombones, omits ``"bright metallic"`` and
  ``"punchy soulful"``, keeps non-orchestral genres (``g_funk``) 100% intact (``G17-ROLE-2``),
  and ``ROLE_NEGATIVE_PROMPTS["brass"]`` / ``build_ace_step_negative_prompt("brass")`` includes
  ``bell``, ``tubular bells``, ``chimes``, ``gong``, and ``timpani``; plus ``/health`` exposes
  16-hex ``script_sha256``, ``role_adherence_version == "17C"``, and ``pid``, with zero heavy
  top-level imports.
"""

from __future__ import annotations

import ast
import base64
import http.server
import importlib.machinery
import importlib.util
import io
import json
import math
import os
import re
import socket
import struct
import subprocess
import sys
import threading
import time
import types
import wave
from pathlib import Path
from typing import Any, Callable, Dict, List, Optional, Tuple

import pytest

from apollo_colab_kit.schemas.neural_stem import NeuralStemRequestV1
from multimodal_gen.server.config import ServerConfig
from multimodal_gen.server.jsonrpc_server import MusicGenJSONRPCServer
from multimodal_gen.synthesizers.neural_stem import DEFAULT_RETURN_STEM_CEILING_LINEAR
from multimodal_gen.synthesizers.stem_server_manager import (
    LocalStemServerManager,
    compute_script_sha256,
)


REPO_ROOT = Path(__file__).resolve().parents[1]
COLAB_SCRIPT_PATH = REPO_ROOT / "notebooks" / "apollo_slice12_ace_step_colab.py"
MANAGER_MODULE_PATH = REPO_ROOT / "multimodal_gen" / "synthesizers" / "stem_server_manager.py"


def _load_colab_module(name: str = "apollo_slice12_ace_step_colab_s21c") -> Any:
    spec = importlib.util.spec_from_file_location(name, COLAB_SCRIPT_PATH)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def _free_ephemeral_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as sock:
        sock.bind(("127.0.0.1", 0))
        return int(sock.getsockname()[1])


def _make_sine_wav_bytes(
    *,
    duration_sec: float = 0.25,
    sample_rate: int = 44100,
    nchannels: int = 2,
    freq_hz: float = 440.0,
    amplitude: float = 0.35,
) -> bytes:
    nframes = max(1, int(round(duration_sec * sample_rate)))
    samples: List[int] = []
    for i in range(nframes):
        val = int(round(amplitude * 32767.0 * math.sin(2.0 * math.pi * freq_hz * i / sample_rate)))
        val = max(-32767, min(32767, val))
        for _ in range(nchannels):
            samples.append(val)
    pcm = struct.pack(f"<{len(samples)}h", *samples)
    buf = io.BytesIO()
    with wave.open(buf, "wb") as wf:
        wf.setnchannels(nchannels)
        wf.setsampwidth(2)
        wf.setframerate(sample_rate)
        wf.writeframes(pcm)
    return buf.getvalue()


def _write_mock_versioned_server_script(
    script_path: Path,
    *,
    include_role_version: bool,
    include_script_sha: bool,
    force_sha: Optional[str] = None,
    active_requests: int = 0,
    reject_shutdown: bool = False,
) -> None:
    """Write a pure-stdlib mock ACE-Step server script with configurable staleness telemetry."""
    script_path.write_text(
        f'''
import argparse
import hashlib
import http.server
import json
import os
import threading
import time
from pathlib import Path

INCLUDE_ROLE_VERSION = {include_role_version!r}
INCLUDE_SCRIPT_SHA = {include_script_sha!r}
FORCE_SHA = {force_sha!r}
INITIAL_ACTIVE_REQUESTS = {int(active_requests)!r}
REJECT_SHUTDOWN = {reject_shutdown!r}

SCRIPT_SHA256 = (
    FORCE_SHA
    if FORCE_SHA is not None
    else hashlib.sha256(Path(__file__).read_bytes()).hexdigest()[:16]
)


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--host", default="127.0.0.1")
    p.add_argument("--port", type=int, default=8790)
    p.add_argument("--control-token", default="")
    args, _ = p.parse_known_args()

    state = {{
        "warm": False,
        "state": "idle_cold",
        "active_requests": INITIAL_ACTIVE_REQUESTS,
        "started_at": time.time(),
    }}

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, fmt, *a):
            pass

        def _send(self, code, obj):
            raw = json.dumps(obj).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)

        def _health(self):
            payload = {{
                "schema_version": "neural_stem_v1",
                "status": "ok",
                "available": True,
                "model_id": "ace-step-v1",
                "license_id": "Apache-2.0",
                "device": "cuda:0 (Mock GPU)",
                "state": state["state"],
                "warm": state["warm"],
                "progress": 1.0 if state["warm"] else 0.0,
                "active_requests": state["active_requests"],
                "uptime_seconds": round(time.time() - state["started_at"], 1),
                "pid": os.getpid(),
            }}
            if INCLUDE_ROLE_VERSION:
                payload["role_adherence_version"] = "17C"
            if INCLUDE_SCRIPT_SHA:
                payload["script_sha256"] = SCRIPT_SHA256
            return payload

        def do_GET(self):
            if self.path == "/health":
                self._send(200, self._health())
                return
            self._send(404, {{"error": "not found"}})

        def do_POST(self):
            n = int(self.headers.get("Content-Length", "0"))
            raw = self.rfile.read(n) if n > 0 else b"{{}}"
            body = json.loads(raw.decode("utf-8") or "{{}}")
            tok = self.headers.get("X-Apollo-Control-Token", "")
            if self.path == "/v1/internal/set_active":
                state["active_requests"] = int(body.get("active_requests", 0))
                self._send(200, {{"ok": True, "active_requests": state["active_requests"]}})
                return
            if self.path.startswith("/v1/internal/") and args.control_token and tok != args.control_token:
                self._send(403, {{"error": "bad token"}})
                return
            if self.path == "/v1/internal/warmup":
                state["warm"] = True
                state["state"] = "ready"
                self._send(200, {{"ok": True, **self._health()}})
                return
            if self.path == "/v1/internal/shutdown":
                if REJECT_SHUTDOWN:
                    self._send(403, {{"error": "token mismatch"}})
                    return
                self._send(200, {{"ok": True, "shutting_down": True}})
                threading.Thread(target=self.server.shutdown, daemon=True).start()
                return
            self._send(404, {{"error": "not found"}})

    srv = http.server.ThreadingHTTPServer((args.host, args.port), Handler)
    try:
        srv.serve_forever()
    finally:
        srv.server_close()


if __name__ == "__main__":
    main()
'''.lstrip(),
        encoding="utf-8",
    )


def _wait_health(port: int, timeout: float = 8.0) -> Dict[str, Any]:
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        h = LocalStemServerManager._probe_health("127.0.0.1", port, timeout=0.5)
        if h is not None:
            return h
        time.sleep(0.1)
    raise AssertionError(f"Mock server on port {port} did not become healthy within {timeout}s")


# ---------------------------------------------------------------------------
# Gate G21C-1: Stale Apollo-Managed Auto-Recycle vs External Zero-Spawn Reuse
# ---------------------------------------------------------------------------


def test_g21c_1_stale_apollo_managed_recycles_and_external_reuses(tmp_path: Path) -> None:
    ckpt_dir = tmp_path / "ace-step-v1"
    ckpt_dir.mkdir(parents=True, exist_ok=True)
    (ckpt_dir / "config.json").write_text("{}", encoding="utf-8")

    # 1. Stale Apollo-managed lockfile server (missing role_adherence_version, active_requests=0)
    #    auto-recycles cleanly into updated script and updates lockfile fields.
    port1 = _free_ephemeral_port()
    stale_script = tmp_path / "stale_v16_server.py"
    fresh_script = tmp_path / "fresh_v21c_server.py"
    _write_mock_versioned_server_script(
        stale_script,
        include_role_version=False,
        include_script_sha=False,
        active_requests=0,
        reject_shutdown=False,
    )
    _write_mock_versioned_server_script(
        fresh_script,
        include_role_version=True,
        include_script_sha=True,
        active_requests=0,
        reject_shutdown=False,
    )
    expected_fresh_sha = compute_script_sha256(fresh_script)
    assert len(expected_fresh_sha) == 16

    runtime_dir1 = tmp_path / "_runtime1"
    runtime_dir1.mkdir(parents=True, exist_ok=True)
    cfg1 = tmp_path / "stem_provider_1.json"
    cfg1.write_text(
        json.dumps({"backend": "local_gpu_http", "endpoint_url": f"http://127.0.0.1:{port1}"}),
        encoding="utf-8",
    )

    old_ctrl_token = "old-session-ctrl-token-123"
    stale_proc = subprocess.Popen(
        [
            sys.executable,
            "-u",
            str(stale_script),
            "--host",
            "127.0.0.1",
            "--port",
            str(port1),
            "--control-token",
            old_ctrl_token,
        ],
        stdin=subprocess.DEVNULL,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    spawn_calls1: List[List[str]] = []
    real_popen = subprocess.Popen

    def _counting_popen1(cmd: List[str], _log_path: Path) -> Any:
        spawn_calls1.append(list(cmd))
        return real_popen(
            cmd,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
        )

    mgr1 = LocalStemServerManager(
        config_path=cfg1,
        runtime_dir=runtime_dir1,
        prefs_path=tmp_path / "prefs1.json",
        venv_python=sys.executable,
        checkpoint_dir=ckpt_dir,
        server_script=fresh_script,
        popen_factory=_counting_popen1,
    )
    try:
        old_health = _wait_health(port1)
        old_pid = int(old_health["pid"])
        assert old_pid > 0

        # Simulate lockfile left by previous Apollo session (on Windows venv, launcher_pid != worker pid!)
        lock1 = runtime_dir1 / f"stem_server_{port1}.lock"
        lock1.write_text(
            json.dumps(
                {
                    "pid": old_pid,
                    "launcher_pid": stale_proc.pid,
                    "port": port1,
                    "managed_by_pid": os.getpid(),
                    "started_at": time.time() - 3600.0,
                    "log_path": str(runtime_dir1 / "stem_server.log"),
                    "script_sha256": "",
                    "control_token": old_ctrl_token,
                }
            ),
            encoding="utf-8",
        )

        st_before = mgr1.get_status()
        assert st_before["available"] is True
        assert st_before["managed_by_apollo"] is True
        assert st_before["server_stale"] is True
        assert st_before["role_adherence_version"] == ""
        assert st_before["script_sha256"] == ""

        # ensure_started() must recycle stale server and respawn updated script
        st_after = mgr1.ensure_started(preload=True, wait_for_http_seconds=10.0)
        assert st_after["ok"] is True
        assert st_after["available"] is True
        assert st_after["managed_by_apollo"] is True
        assert st_after["server_stale"] is False
        assert st_after["role_adherence_version"] == "17C"
        assert st_after["script_sha256"] == expected_fresh_sha
        assert int(st_after["pid"]) != old_pid
        assert len(spawn_calls1) == 1
        assert stale_proc.wait(timeout=5.0) is not None

        # Verify updated lockfile persists real /health["pid"], launcher_pid, script_sha256, control_token
        lock_data = json.loads(lock1.read_text(encoding="utf-8"))
        assert int(lock_data["pid"]) == int(st_after["pid"])
        assert int(lock_data["launcher_pid"]) > 0
        assert lock_data["script_sha256"] == expected_fresh_sha
        assert isinstance(lock_data["control_token"], str) and len(lock_data["control_token"]) >= 16

        # Subsequent ensure_started() is idempotent (0 additional spawns)
        st_again = mgr1.ensure_started(preload=True, wait_for_http_seconds=5.0)
        assert st_again["server_stale"] is False
        assert len(spawn_calls1) == 1
    finally:
        mgr1.shutdown_if_managed()
        if stale_proc.poll() is None:
            stale_proc.kill()

    # 2. Pre-21C stale lockfile WITHOUT control_token (403 on shutdown) + active_requests guard:
    #    defers recycle while active_requests > 0, then terminates real PID & respawns when idle!
    port2 = _free_ephemeral_port()
    stale_busy_script = tmp_path / "stale_busy_server.py"
    _write_mock_versioned_server_script(
        stale_busy_script,
        include_role_version=True,
        include_script_sha=True,
        force_sha="00000000deadbeef",
        active_requests=1,
        reject_shutdown=True,
    )
    runtime_dir2 = tmp_path / "_runtime2"
    runtime_dir2.mkdir(parents=True, exist_ok=True)
    cfg2 = tmp_path / "stem_provider_2.json"
    cfg2.write_text(
        json.dumps({"backend": "local_gpu_http", "endpoint_url": f"http://127.0.0.1:{port2}"}),
        encoding="utf-8",
    )
    busy_proc = subprocess.Popen(
        [sys.executable, "-u", str(stale_busy_script), "--host", "127.0.0.1", "--port", str(port2)],
        stdin=subprocess.DEVNULL,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    spawn_calls2: List[List[str]] = []

    def _counting_popen2(cmd: List[str], _log_path: Path) -> Any:
        spawn_calls2.append(list(cmd))
        return real_popen(
            cmd,
            stdin=subprocess.DEVNULL,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
        )

    mgr2 = LocalStemServerManager(
        config_path=cfg2,
        runtime_dir=runtime_dir2,
        prefs_path=tmp_path / "prefs2.json",
        venv_python=sys.executable,
        checkpoint_dir=ckpt_dir,
        server_script=fresh_script,
        popen_factory=_counting_popen2,
    )
    try:
        busy_health = _wait_health(port2)
        busy_pid = int(busy_health["pid"])
        lock2 = runtime_dir2 / f"stem_server_{port2}.lock"
        # Pre-21C Windows lockfile shape (recorded venv launcher stub PID, no control_token, no script_sha256)
        lock2.write_text(
            json.dumps(
                {
                    "pid": busy_proc.pid,
                    "port": port2,
                    "managed_by_pid": os.getpid(),
                    "started_at": time.time() - 7200.0,
                }
            ),
            encoding="utf-8",
        )

        # While active_requests == 1, MUST NOT recycle
        st_busy = mgr2.ensure_started(preload=False, wait_for_http_seconds=5.0)
        assert st_busy["server_stale"] is True
        assert int(st_busy["pid"]) == busy_pid
        assert len(spawn_calls2) == 0

        # Clear active_requests -> now recycles via PID termination fallback (since shutdown returns 403)
        ok_set, _, _ = mgr2._post_control("127.0.0.1", port2, "/v1/internal/set_active", {"active_requests": 0})
        assert ok_set is True

        st_recycled = mgr2.ensure_started(preload=True, wait_for_http_seconds=10.0)
        assert st_recycled["ok"] is True
        assert st_recycled["server_stale"] is False
        assert st_recycled["script_sha256"] == expected_fresh_sha
        assert int(st_recycled["pid"]) != busy_pid
        assert len(spawn_calls2) == 1
        assert busy_proc.wait(timeout=5.0) is not None
    finally:
        mgr2.shutdown_if_managed()
        if busy_proc.poll() is None:
            busy_proc.kill()

    # 3. External (non-lockfile) server -> zero-spawn reuse (G16-STEM-4) while reporting server_stale=True!
    ext_port = _free_ephemeral_port()

    class _ExternalStaleHandler(http.server.BaseHTTPRequestHandler):
        def log_message(self, fmt: str, *a: Any) -> None:
            pass

        def do_GET(self) -> None:
            if self.path == "/health":
                payload = json.dumps(
                    {
                        "schema_version": "neural_stem_v1",
                        "status": "ok",
                        "available": True,
                        "model_id": "ace-step-v1",
                        "license_id": "Apache-2.0",
                        "device": "cuda:0 (External)",
                        "state": "ready",
                        "warm": True,
                        "active_requests": 0,
                        "pid": os.getpid(),
                    }
                ).encode("utf-8")
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(payload)))
                self.end_headers()
                self.wfile.write(payload)

    ext_srv = http.server.ThreadingHTTPServer(("127.0.0.1", ext_port), _ExternalStaleHandler)
    ext_thread = threading.Thread(target=ext_srv.serve_forever, daemon=True)
    ext_thread.start()
    try:
        ext_spawns: List[List[str]] = []
        cfg_ext = tmp_path / "stem_ext.json"
        cfg_ext.write_text(
            json.dumps({"backend": "local_gpu_http", "endpoint_url": f"http://127.0.0.1:{ext_port}"}),
            encoding="utf-8",
        )
        mgr_ext = LocalStemServerManager(
            config_path=cfg_ext,
            runtime_dir=tmp_path / "_runtime_ext",
            prefs_path=tmp_path / "prefs_ext.json",
            venv_python=sys.executable,
            checkpoint_dir=ckpt_dir,
            server_script=fresh_script,
            popen_factory=lambda cmd, lp: ext_spawns.append(list(cmd)),
        )
        st_ext = mgr_ext.get_status()
        assert st_ext["available"] is True
        assert st_ext["managed_by_apollo"] is False
        assert st_ext["server_stale"] is True

        res_ext = mgr_ext.ensure_started(preload=False)
        assert res_ext["ok"] is True
        assert res_ext["available"] is True
        assert res_ext["managed_by_apollo"] is False
        assert res_ext["server_stale"] is True
        assert len(ext_spawns) == 0
    finally:
        ext_srv.shutdown()
        ext_srv.server_close()

    # 4. jsonrpc_server._handle_stems_generate triggers ensure_started() when server_stale is True
    #    even when available is True!
    ensure_started_calls: List[Dict[str, Any]] = []

    class _FakeStaleManager:
        def get_status(self, *, config: Optional[Any] = None) -> Dict[str, Any]:
            return {
                "ok": True,
                "available": True,
                "is_loopback": True,
                "local_install_detected": True,
                "server_stale": True,
            }

        def ensure_started(self, **kwargs: Any) -> Dict[str, Any]:
            ensure_started_calls.append(dict(kwargs))
            return {"ok": True, "available": True, "server_stale": False}

        def shutdown_if_managed(self) -> None:
            pass

    cfg_rpc = tmp_path / "stem_rpc_stale.json"
    cfg_rpc.write_text(
        json.dumps({"backend": "local_gpu_http", "endpoint_url": "http://127.0.0.1:1"}),
        encoding="utf-8",
    )
    rpc_srv = MusicGenJSONRPCServer(
        config=ServerConfig(default_output_dir=str(tmp_path / "rpc_stems")),
        stem_config_path=cfg_rpc,
        stem_server_manager=_FakeStaleManager(),  # type: ignore[arg-type]
    )
    try:
        rpc_srv.dispatch(
            "stems/generate",
            {
                "role": "brass",
                "prompt": "warm orchestral horns",
                "bpm": 88.0,
                "start_bar": 1,
                "duration_bars": 2,
                "output_dir": str(tmp_path / "rpc_stems"),
            },
            req_id=21,
        )
        assert len(ensure_started_calls) == 1
        assert ensure_started_calls[0]["preload"] is True
    finally:
        rpc_srv.stop()


# ---------------------------------------------------------------------------
# Gate G21C-2: End-to-End X-Apollo-Conditioning-Mode Header Forwarding
# ---------------------------------------------------------------------------


class _FakeTorchTensor:
    """Minimal 2D tensor stub for testing htdemucs_6s isolation in pure-stdlib .venv."""

    def __init__(self, rows: List[List[float]]) -> None:
        self._rows = [[float(x) for x in r] for r in rows]

    @property
    def shape(self) -> Tuple[int, int]:
        if not self._rows:
            return (0, 0)
        return (len(self._rows), len(self._rows[0]))

    @property
    def T(self) -> "_FakeTorchTensor":
        nr, nc = self.shape
        return _FakeTorchTensor([[self._rows[r][c] for r in range(nr)] for c in range(nc)])

    def detach(self) -> "_FakeTorchTensor":
        return self

    def cpu(self) -> "_FakeTorchTensor":
        return self

    def contiguous(self) -> "_FakeTorchTensor":
        return self

    def repeat(self, mult_r: int, mult_c: int) -> "_FakeTorchTensor":
        return _FakeTorchTensor([row * int(mult_c) for _ in range(int(mult_r)) for row in self._rows])

    def mean(self, dim: Optional[int] = None, keepdim: bool = False) -> "_FakeTorchTensor":
        if dim == 0:
            nr, nc = self.shape
            avg = [sum(self._rows[r][c] for r in range(nr)) / float(max(1, nr)) for c in range(nc)]
            return _FakeTorchTensor([avg])
        flat = [v for row in self._rows for v in row]
        return _FakeTorchTensor([[sum(flat) / float(max(1, len(flat)))]])

    def reshape(self, *dims: int) -> Any:
        flat = [v for row in self._rows for v in row]
        if len(dims) == 1 and dims[0] == -1:
            return _FakeFlatTensor(flat)
        if len(dims) == 2:
            r, c = dims[0], dims[1]
            return _FakeTorchTensor([flat[i * c : (i + 1) * c] for i in range(r)])
        raise ValueError(f"Unsupported reshape dims: {dims}")

    def item(self) -> float:
        return float(self._rows[0][0])

    def __mul__(self, other: Any) -> "_FakeTorchTensor":
        if isinstance(other, _FakeTorchTensor):
            return _FakeTorchTensor(
                [[a * b for a, b in zip(r1, r2)] for r1, r2 in zip(self._rows, other._rows)]
            )
        scale = float(other)
        return _FakeTorchTensor([[a * scale for a in row] for row in self._rows])

    def __sub__(self, other: "_FakeTorchTensor") -> "_FakeTorchTensor":
        return _FakeTorchTensor(
            [[a - b for a, b in zip(r1, r2)] for r1, r2 in zip(self._rows, other._rows)]
        )


class _FakeFlatTensor:
    def __init__(self, vals: List[float]) -> None:
        self._vals = vals

    def tolist(self) -> List[float]:
        return list(self._vals)


def test_g21c_2_end_to_end_conditioning_mode_header_and_htdemucs_6s(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    assert DEFAULT_RETURN_STEM_CEILING_LINEAR == pytest.approx(0.841)

    mod = _load_colab_module("apollo_slice12_ace_step_colab_g21c2")

    # Install lightweight torch + demucs.api stub to verify htdemucs_6s runs for brass
    demucs_calls: List[Dict[str, Any]] = []
    torch_mod = types.ModuleType("torch")
    torch_mod.__spec__ = importlib.machinery.ModuleSpec("torch", loader=None)
    torch_mod.float32 = "float32"  # type: ignore[attr-defined]
    torch_mod.tensor = lambda data, dtype=None: _FakeTorchTensor([list(data)])  # type: ignore[attr-defined]
    torch_mod.mean = lambda t: t.mean()  # type: ignore[attr-defined]
    torch_mod.sqrt = lambda t: _FakeTorchTensor([[math.sqrt(max(0.0, t.item()))]])  # type: ignore[attr-defined]

    class _StubSeparator:
        def __init__(self, model: str = "htdemucs_6s") -> None:
            self.model = model
            self.samplerate = 44100

        def separate_tensor(
            self,
            wav_tensor: _FakeTorchTensor,
            sr: Optional[int] = None,
        ) -> Tuple[_FakeTorchTensor, Dict[str, _FakeTorchTensor]]:
            demucs_calls.append({"model": self.model, "sr": int(sr or 44100)})
            return wav_tensor, {
                "other": wav_tensor * 0.9,
                "drums": wav_tensor * 0.05,
                "bass": wav_tensor * 0.05,
                "piano": wav_tensor * 0.05,
                "vocals": wav_tensor * 0.01,
                "guitar": wav_tensor * 0.01,
            }

    demucs_mod = types.ModuleType("demucs")
    demucs_mod.__spec__ = importlib.machinery.ModuleSpec("demucs", loader=None)
    demucs_api_mod = types.ModuleType("demucs.api")
    demucs_api_mod.__spec__ = importlib.machinery.ModuleSpec("demucs.api", loader=None)
    demucs_api_mod.Separator = _StubSeparator  # type: ignore[attr-defined]
    demucs_mod.api = demucs_api_mod  # type: ignore[attr-defined]
    monkeypatch.setitem(sys.modules, "torch", torch_mod)
    monkeypatch.setitem(sys.modules, "demucs", demucs_mod)
    monkeypatch.setitem(sys.modules, "demucs.api", demucs_api_mod)

    # Stock ACE-Step v1 pipeline stub (HAS guidance_interval, NO negative_prompt)
    pipeline_calls: List[Dict[str, Any]] = []

    class _StockPipelineStub:
        def __call__(
            self,
            *,
            audio_duration: float,
            prompt: str,
            lyrics: str,
            infer_step: int,
            guidance_scale: float,
            manual_seeds: List[int],
            save_path: str,
            task: str = "text2music",
            audio2audio_enable: bool = False,
            ref_audio_input: Optional[str] = None,
            ref_audio_strength: float = 0.5,
            guidance_interval: float = 0.5,
            cfg_type: str = "apg",
            use_erg_tag: bool = True,
        ) -> List[str]:
            pipeline_calls.append(
                {
                    "prompt": prompt,
                    "infer_step": infer_step,
                    "guidance_scale": guidance_scale,
                    "audio2audio_enable": audio2audio_enable,
                    "ref_audio_strength": ref_audio_strength,
                    "guidance_interval": guidance_interval,
                }
            )
            Path(save_path).write_bytes(
                _make_sine_wav_bytes(duration_sec=audio_duration, sample_rate=44100, nchannels=2, amplitude=0.35)
            )
            return [save_path]

    runtime = mod.AceStepRuntime(infer_steps=27, isolate_stem="auto", target_lufs="off")
    runtime._pipeline = _StockPipelineStub()
    monkeypatch.setattr(runtime, "_check_packages", lambda: None)

    # Install lightweight FastAPI shim if fastapi is absent so we exercise create_app() route directly too!
    if importlib.util.find_spec("fastapi") is None:
        class _FakeApp:
            def __init__(self, **kwargs: Any) -> None:
                self.routes: Dict[Tuple[str, str], Callable[..., Any]] = {}

            def get(self, path: str) -> Callable[[Callable[..., Any]], Callable[..., Any]]:
                def _d(fn: Callable[..., Any]) -> Callable[..., Any]:
                    self.routes[("GET", path)] = fn
                    return fn
                return _d

            def post(self, path: str) -> Callable[[Callable[..., Any]], Callable[..., Any]]:
                def _d(fn: Callable[..., Any]) -> Callable[..., Any]:
                    self.routes[("POST", path)] = fn
                    return fn
                return _d

        fa_mod = types.ModuleType("fastapi")
        fa_mod.Body = lambda default=...: default  # type: ignore[attr-defined]
        fa_mod.FastAPI = _FakeApp  # type: ignore[attr-defined]
        fa_mod.Header = lambda default=None, alias=None: default  # type: ignore[attr-defined]
        fa_mod.HTTPException = RuntimeError  # type: ignore[attr-defined]
        fa_mod.Request = object  # type: ignore[attr-defined]
        fa_mod.Response = object  # type: ignore[attr-defined]
        resp_mod = types.ModuleType("fastapi.responses")
        resp_mod.HTMLResponse = object  # type: ignore[attr-defined]
        resp_mod.JSONResponse = object  # type: ignore[attr-defined]
        monkeypatch.setitem(sys.modules, "fastapi", fa_mod)
        monkeypatch.setitem(sys.modules, "fastapi.responses", resp_mod)

    app = mod.create_app(runtime)
    captured_http: List[Dict[str, Any]] = []

    port = _free_ephemeral_port()

    class _BridgeHandler(http.server.BaseHTTPRequestHandler):
        def log_message(self, fmt: str, *a: Any) -> None:
            pass

        def _send(self, code: int, obj: Dict[str, Any]) -> None:
            raw = json.dumps(obj).encode("utf-8")
            self.send_response(code)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(raw)))
            self.end_headers()
            self.wfile.write(raw)

        def do_GET(self) -> None:
            if self.path == "/health":
                self._send(200, runtime.health_dict())
                return
            self._send(404, {"error": "not found"})

        def do_POST(self) -> None:
            length = int(self.headers.get("Content-Length", "0"))
            raw = self.rfile.read(length) if length > 0 else b"{}"
            body = json.loads(raw.decode("utf-8"))
            hdr_mode = self.headers.get("X-Apollo-Conditioning-Mode")
            captured_http.append(
                {
                    "path": self.path,
                    "body": dict(body),
                    "x_apollo_conditioning_mode": hdr_mode,
                }
            )
            if hasattr(app, "routes"):
                result = app.routes[("POST", self.path)](
                    raw_body=body,
                    authorization=self.headers.get("Authorization"),
                    x_apollo_conditioning_mode=hdr_mode,
                )
            else:
                from fastapi.testclient import TestClient  # type: ignore[import-not-found]

                client = TestClient(app)
                hdrs: Dict[str, str] = {}
                if hdr_mode:
                    hdrs["X-Apollo-Conditioning-Mode"] = hdr_mode
                result = client.post(self.path, json=body, headers=hdrs).json()
            self._send(200, result)

    http_srv = http.server.ThreadingHTTPServer(("127.0.0.1", port), _BridgeHandler)
    http_thread = threading.Thread(target=http_srv.serve_forever, daemon=True)
    http_thread.start()

    # Prepare a real bar-aligned conditioning WAV file on disk
    cond_wav_path = tmp_path / "rhythm_bed.wav"
    cond_wav_path.write_bytes(
        _make_sine_wav_bytes(duration_sec=0.5, sample_rate=44100, nchannels=2, amplitude=0.3)
    )

    cfg_path = tmp_path / "stem_provider.json"
    cfg_path.write_text(
        json.dumps(
            {
                "backend": "local_gpu_http",
                "endpoint_url": f"http://127.0.0.1:{port}",
                "model_id": "ace-step-v1",
                "license_id": "Apache-2.0",
            }
        ),
        encoding="utf-8",
    )

    # No-op manager pointing at our in-process bridge server (non-stale)
    class _ReadyManager:
        def get_status(self, *, config: Optional[Any] = None) -> Dict[str, Any]:
            return {
                "ok": True,
                "available": True,
                "is_loopback": True,
                "local_install_detected": False,
                "server_stale": False,
            }

        def ensure_started(self, **kwargs: Any) -> Dict[str, Any]:
            return {"ok": True, "available": True, "server_stale": False}

        def shutdown_if_managed(self) -> None:
            pass

    rpc = MusicGenJSONRPCServer(
        config=ServerConfig(default_output_dir=str(tmp_path / "stems")),
        stem_config_path=cfg_path,
        stem_server_manager=_ReadyManager(),  # type: ignore[arg-type]
    )
    try:
        rpc_resp = rpc.dispatch(
            "stems/generate",
            {
                "request_id": "g21c2-brass-e2e",
                "role": "brass",
                "prompt": "warm symphonic horn fanfare",
                "genre": "cinematic",
                "bpm": 120.0,
                "key": "D",
                "mode": "minor",
                "start_bar": 1,
                "duration_bars": 1,
                "duration_seconds": 0.25,
                "conditioning_audio_path": str(cond_wav_path),
                "conditioning_prewindowed": True,
                "conditioning_mix_level": 0.7,
                "conditioning_mode": "drums_bass_only",
                "guidance_scale": 7.5,
                "output_dir": str(tmp_path / "stems"),
            },
            req_id=42,
        )["result"]

        assert rpc_resp["ok"] is True
        assert rpc_resp["status"] == "ok"
        assert Path(rpc_resp["audio_path"]).is_file()

        # 1. Frozen neural_stem_v1 JSON body has NO extra conditioning_mode key & validates strictly!
        assert len(captured_http) == 1
        sent_body = captured_http[0]["body"]
        assert "conditioning_mode" not in sent_body
        validated = NeuralStemRequestV1.model_validate(sent_body)
        assert validated.schema_version == "neural_stem_v1"
        assert captured_http[0]["x_apollo_conditioning_mode"] == "drums_bass_only"

        # 2. AceStepRuntime received drums_bass_only via X-Apollo-Conditioning-Mode header fallback!
        assert len(pipeline_calls) == 1
        pcall = pipeline_calls[0]
        expected_db_strength = mod.map_conditioning_strength(
            "brass", 0.7, conditioning_mode="drums_bass_only"
        )
        default_rb_strength = mod.map_conditioning_strength("brass", 0.7, conditioning_mode=None)
        assert expected_db_strength == pytest.approx(0.34)
        assert expected_db_strength < default_rb_strength
        assert pcall["ref_audio_strength"] == pytest.approx(expected_db_strength)

        # 3. guidance_interval=1.0 (CFG active from step 0..N) & compensated infer_step >= 26 actual steps
        assert pcall["audio2audio_enable"] is True
        assert pcall["guidance_interval"] == pytest.approx(1.0)
        assert pcall["guidance_scale"] >= 13.5
        actual_executed_steps = int((1.0 - pcall["ref_audio_strength"]) * pcall["infer_step"])
        assert actual_executed_steps >= 26, f"Expected >= 26 actual steps, got {actual_executed_steps}"
        assert runtime.last_generation_metadata["conditioning_mode"] == "drums_bass_only"
        assert runtime.last_generation_metadata["guidance_interval"] == pytest.approx(1.0)
        assert runtime.last_generation_metadata["demucs_bleed_stripped"] is True

        # 4. Demucs bleed stripping used htdemucs_6s for brass!
        assert len(demucs_calls) == 1
        assert demucs_calls[0]["model"] == "htdemucs_6s"

        # 5. Orchestral brass prompt reached the diffusion pipeline without "bright metallic"
        assert "acoustic orchestral french horn section" in pcall["prompt"].lower()
        assert "french horn" in pcall["prompt"].lower()
        assert "bright metallic" not in pcall["prompt"].lower()
    finally:
        rpc.stop()
        http_srv.shutdown()
        http_srv.server_close()


# ---------------------------------------------------------------------------
# Gate G21C-3: Orchestral Brass Caption, Anti-Bell Negative Prompt & /health Telemetry
# ---------------------------------------------------------------------------


@pytest.mark.parametrize(
    "genre",
    ["cinematic", "classical", "orchestral", "film_score", "symphony"],
)
def test_g21c_3_orchestral_brass_caption_omits_metallic_and_front_loads_horns(genre: str) -> None:
    mod = _load_colab_module("apollo_slice12_ace_step_colab_g21c3")

    cap = mod.build_stem_caption(
        "brass",
        "soaring heroic theme",
        genre=genre,
        bpm=88.0,
        key="D",
        mode="minor",
    )
    low = cap.lower()

    expected_prefix = (
        "acoustic orchestral french horn section and concert trombones, "
        "warm classical symphony brass chorale, sustained majestic horn harmonies, "
        "orchestral concert hall brass ensemble only"
    )
    assert low.startswith(expected_prefix)
    assert "bright metallic" not in low
    assert "metallic" not in low
    assert "punchy soulful" not in low
    assert "stabs" not in low

    # Concrete orchestral brass instruments appear before genre style, BPM, and key
    genre_idx = low.index(f"{genre.lower()} style")
    bpm_idx = low.index("88.0 bpm")
    for token in ("french horn", "trombones", "brass"):
        assert low.index(token) < genre_idx < bpm_idx
    assert "key of d minor" in low


def test_g21c_3_gfunk_non_regression_anti_bell_negatives_health_and_zero_heavy_imports() -> None:
    mod = _load_colab_module("apollo_slice12_ace_step_colab_g21c3_extra")

    # 1. Non-orchestral genre (g_funk) uses dry studio brass phrasing (Slice 22.1) & keeps G17-ROLE-2 front-loading
    gfunk_cap = mod.build_stem_caption(
        "brass",
        "punchy west coast horn stabs",
        genre="g_funk",
        bpm=90.0,
        key="G dorian",
        mode="minor",
    )
    assert gfunk_cap.lower().startswith("solo studio brass section, punchy trumpet and trombone riffs")
    assert "solo brass only" in gfunk_cap.lower()

    # 2. Brass negative prompt explicitly excludes bell/timpani pitched percussion
    brass_neg = mod.build_ace_step_negative_prompt("brass").lower()
    assert brass_neg == mod.ROLE_NEGATIVE_PROMPTS["brass"].lower()
    for excluded in ("bell", "tubular bells", "chimes", "gong", "timpani", "piano", "rhodes", "drums"):
        assert excluded in brass_neg, f"Missing '{excluded}' in brass negative prompt: {brass_neg}"

    # 3. /health exposes script_sha256 (16 hex chars), role_adherence_version == "17C", and pid
    expected_sha = compute_script_sha256(COLAB_SCRIPT_PATH)
    assert re.fullmatch(r"[0-9a-f]{16}", expected_sha) is not None
    assert mod.SCRIPT_SHA256 == expected_sha
    assert mod.compute_script_sha256(COLAB_SCRIPT_PATH) == expected_sha

    rt = mod.AceStepRuntime(isolate_stem="off")
    health = rt.health_dict()
    assert health["script_sha256"] == expected_sha
    assert health["role_adherence_version"] == "17C"
    assert int(health["pid"]) == os.getpid()

    # 4. Zero top-level heavy imports preserved in server script and pure-stdlib manager
    forbidden_colab = {
        "torch",
        "torchaudio",
        "numpy",
        "scipy",
        "librosa",
        "soundfile",
        "demucs",
        "fastapi",
        "uvicorn",
        "acestep",
    }
    for node in ast.parse(COLAB_SCRIPT_PATH.read_text(encoding="utf-8")).body:
        if isinstance(node, ast.Import):
            for alias in node.names:
                assert alias.name.split(".")[0] not in forbidden_colab
        elif isinstance(node, ast.ImportFrom) and node.module:
            assert node.module.split(".")[0] not in forbidden_colab

    forbidden_mgr = forbidden_colab | {"pydantic", "apollo_colab_kit", "multimodal_gen", "mido", "yaml"}
    for node in ast.parse(MANAGER_MODULE_PATH.read_text(encoding="utf-8")).body:
        if isinstance(node, ast.Import):
            for alias in node.names:
                assert alias.name.split(".")[0] not in forbidden_mgr
        elif isinstance(node, ast.ImportFrom) and node.module:
            assert node.module.split(".")[0] not in forbidden_mgr


# ---------------------------------------------------------------------------
# Gate G21.2-C1 / G21.3-C2: Acoustic Orchestral Brass Timbre & Competing Strip
# ---------------------------------------------------------------------------


def test_g21_2_c1_orchestral_brass_prompt_timbre_and_competing_instrument_strip() -> None:
    mod = _load_colab_module("apollo_slice12_ace_step_colab_g21_2_c1")

    brass_prompt = mod.ORCHESTRAL_ROLE_PROMPTS["brass"].lower()

    # Zero wind/string/synth/metallic bias tokens
    for forbidden_bias in (
        "metallic",
        "crisp",
        "synth",
        "keyboard",
        "breath",
        "legato",
        "smooth",
        "flute",
        "violin",
        "strings",
    ):
        assert forbidden_bias not in brass_prompt, (
            f"Forbidden bias token '{forbidden_bias}' must not appear in ORCHESTRAL_ROLE_PROMPTS['brass']: "
            f"{brass_prompt}"
        )

    # Pure acoustic orchestral French horn / trombone anchors within first 25 words
    for required_anchor in ("acoustic", "orchestral", "french horn", "trombone", "brass"):
        assert required_anchor in brass_prompt, (
            f"Missing brass anchor '{required_anchor}' in ORCHESTRAL_ROLE_PROMPTS['brass']: {brass_prompt}"
        )
    assert len(brass_prompt.split()) <= 25

    # Song context containing competing orchestral instruments must NOT bleed into brass caption
    cap = mod.build_stem_caption(
        "brass",
        "epic cinematic orchestra with violins, flute, cello, choir, strings, woodwinds, and heroic brass fanfare",
        genre="cinematic",
        bpm=88.0,
        key="D",
        mode="minor",
    )
    cap_low = cap.lower()
    assert cap_low.startswith(brass_prompt)
    for competing in ("violin", "flute", "cello", "choir", "strings", "woodwind"):
        assert competing not in cap_low, f"Competing instrument '{competing}' leaked into brass caption: {cap}"
    assert "heroic brass fanfare" in cap_low


# ---------------------------------------------------------------------------
# Gate G21.2-C2 / G21.3-C2: prompt_only Acoustic Sweet Spot & Tempo Anchor
# ---------------------------------------------------------------------------


def test_g21_2_c2_prompt_only_melodic_guidance_interval_and_apg_floor(
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    mod = _load_colab_module("apollo_slice12_ace_step_colab_g21_2_c2")

    # 1. prompt_only brass with APG uses acoustic sweet spot: guidance_interval == 0.65 & 9.0..10.5
    p_default = mod.compute_ace_step_a2a_params(
        role="brass",
        base_infer_step=27,
        guidance_scale=7.5,
        audio2audio_enable=False,
        cfg_type="apg",
    )
    assert p_default["guidance_interval"] == pytest.approx(0.65)
    assert p_default["effective_guidance_scale"] == pytest.approx(9.5)
    assert 9.0 <= p_default["effective_guidance_scale"] <= 10.5
    assert p_default["effective_infer_step"] == 27
    assert p_default["effective_ref_audio_strength"] is None

    p_only = mod.compute_ace_step_a2a_params(
        role="brass",
        base_infer_step=27,
        guidance_scale=10.0,
        audio2audio_enable=False,
        cfg_type="apg",
    )
    assert p_only["guidance_interval"] == pytest.approx(0.65)
    assert p_only["effective_guidance_scale"] == pytest.approx(10.0)
    assert 9.0 <= p_only["effective_guidance_scale"] <= 10.5

    # High requested guidance_scale clamps at 10.5 in prompt_only (never over-drives to 13.0+)
    p_high = mod.compute_ace_step_a2a_params(
        role="brass",
        guidance_scale=15.5,
        audio2audio_enable=False,
        cfg_type="apg",
    )
    assert p_high["effective_guidance_scale"] == pytest.approx(10.5)
    assert p_high["guidance_interval"] == pytest.approx(0.65)

    p_non_apg = mod.compute_ace_step_a2a_params(
        role="brass",
        guidance_scale=10.0,
        audio2audio_enable=False,
        cfg_type="cfg",
    )
    assert p_non_apg["effective_guidance_scale"] == pytest.approx(10.0)
    assert p_non_apg["guidance_interval"] == pytest.approx(0.65)

    # 2. A2A brass keeps Slice 17C invariants untouched (guidance_interval == 1.0, APG floor >= 13.5)
    a2a_brass = mod.compute_ace_step_a2a_params(
        role="brass",
        base_infer_step=27,
        guidance_scale=10.0,
        audio2audio_enable=True,
        effective_strength=0.415,
        cfg_type="apg",
    )
    assert a2a_brass["guidance_interval"] == pytest.approx(1.0)
    assert a2a_brass["effective_guidance_scale"] >= 13.5

    # 3. End-to-end prompt_only generation forwards guidance_interval=0.65 & 9.0<=guidance_scale<=10.5
    seen_calls: List[Dict[str, Any]] = []

    class _PromptOnlyPipelineStub:
        def __call__(
            self,
            *,
            audio_duration: float,
            prompt: str,
            lyrics: str,
            infer_step: int,
            guidance_scale: float,
            manual_seeds: List[int],
            save_path: str,
            task: str = "text2music",
            audio2audio_enable: bool = False,
            ref_audio_input: Optional[str] = None,
            ref_audio_strength: float = 0.5,
            guidance_interval: float = 0.5,
            cfg_type: str = "apg",
            use_erg_tag: bool = True,
        ) -> List[str]:
            seen_calls.append(
                {
                    "prompt": prompt,
                    "guidance_scale": guidance_scale,
                    "guidance_interval": guidance_interval,
                    "audio2audio_enable": audio2audio_enable,
                }
            )
            Path(save_path).write_bytes(
                _make_sine_wav_bytes(duration_sec=audio_duration, sample_rate=44100, nchannels=2, amplitude=0.35)
            )
            return [save_path]

    rt = mod.AceStepRuntime(infer_steps=27, isolate_stem="auto", target_lufs="off")
    rt._pipeline = _PromptOnlyPipelineStub()
    monkeypatch.setattr(rt, "_check_packages", lambda: None)

    _, meta = rt.generate_wav_with_metadata(
        {
            "role": "brass",
            "prompt": "heroic fanfare",
            "genre": "cinematic",
            "bpm": 88.0,
            "key": "D",
            "mode": "minor",
            "duration_seconds": 0.25,
            "sample_rate": 44100,
            "guidance_scale": 10.0,
        }
    )
    assert len(seen_calls) == 1
    assert seen_calls[0]["audio2audio_enable"] is False
    assert seen_calls[0]["guidance_interval"] == pytest.approx(0.65)
    assert 9.0 <= seen_calls[0]["guidance_scale"] <= 10.5
    assert meta["guidance_interval"] == pytest.approx(0.65)
    assert 9.0 <= meta["effective_guidance_scale"] <= 10.5


# ---------------------------------------------------------------------------
# Gate G21.3-C1: Windows CREATE_NO_WINDOW Helper & Static Subprocess Audit
# ---------------------------------------------------------------------------


def test_g21_3_c1_windows_no_window_helper_and_static_subprocess_audit(
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    import multimodal_gen.subprocess_utils as subprocess_utils

    helper_path = REPO_ROOT / "multimodal_gen" / "subprocess_utils.py"
    assert helper_path.is_file()

    # 1. Helper module is pure stdlib (subprocess + sys + typing only)
    helper_tree = ast.parse(helper_path.read_text(encoding="utf-8"))
    for node in helper_tree.body:
        if isinstance(node, ast.Import):
            for alias in node.names:
                assert alias.name in {"subprocess", "sys", "typing"}
        elif isinstance(node, ast.ImportFrom):
            assert node.module in {"__future__", "typing"}

    # 2. Functional unit tests on simulated win32 and non-Windows platforms
    fake_no_window = int(getattr(subprocess, "CREATE_NO_WINDOW", 0x08000000))
    monkeypatch.setattr(subprocess_utils.sys, "platform", "win32")
    monkeypatch.setattr(subprocess_utils.subprocess, "CREATE_NO_WINDOW", fake_no_window, raising=False)
    assert subprocess_utils.windows_no_window_kwargs() == {"creationflags": fake_no_window}
    assert subprocess_utils.merge_no_window_flags() == fake_no_window
    existing_group_flag = 0x00000200
    assert subprocess_utils.merge_no_window_flags(existing_group_flag) == (
        existing_group_flag | fake_no_window
    )

    monkeypatch.setattr(subprocess_utils.sys, "platform", "linux")
    assert subprocess_utils.windows_no_window_kwargs() == {}
    assert subprocess_utils.merge_no_window_flags() == 0
    assert subprocess_utils.merge_no_window_flags(existing_group_flag) == existing_group_flag

    # 3. Static AST audit across all 7 Python modules that spawn subprocesses
    audited_modules = [
        REPO_ROOT / "multimodal_gen" / "audio_renderer.py",
        REPO_ROOT / "multimodal_gen" / "synthesizers" / "fluidsynth_synth.py",
        REPO_ROOT / "multimodal_gen" / "fluidsynth_runtime.py",
        REPO_ROOT / "multimodal_gen" / "agent_runtime" / "acp_client.py",
        REPO_ROOT / "multimodal_gen" / "agent_runtime" / "settings.py",
        REPO_ROOT / "multimodal_gen" / "server" / "neural_planner.py",
        REPO_ROOT / "multimodal_gen" / "synthesizers" / "stem_server_manager.py",
    ]

    def _is_subprocess_call(call_node: ast.Call) -> bool:
        return (
            isinstance(call_node.func, ast.Attribute)
            and isinstance(call_node.func.value, ast.Name)
            and call_node.func.value.id == "subprocess"
            and call_node.func.attr in {"run", "Popen"}
        )

    def _call_uses_no_window_helper(call_node: ast.Call, fn_node: ast.AST) -> bool:
        # Case A: **windows_no_window_kwargs() unpacked directly in call
        for kw in call_node.keywords:
            if (
                kw.arg is None
                and isinstance(kw.value, ast.Call)
                and isinstance(kw.value.func, ast.Name)
                and kw.value.func.id == "windows_no_window_kwargs"
            ):
                return True
            if kw.arg == "creationflags":
                if (
                    isinstance(kw.value, ast.Call)
                    and isinstance(kw.value.func, ast.Name)
                    and kw.value.func.id == "merge_no_window_flags"
                ):
                    return True
                # Local variable assigned from merge_no_window_flags(...) in same function
                if isinstance(kw.value, ast.Name):
                    var_name = kw.value.id
                    for sub in ast.walk(fn_node):
                        if (
                            isinstance(sub, ast.Assign)
                            and any(isinstance(t, ast.Name) and t.id == var_name for t in sub.targets)
                            and isinstance(sub.value, ast.Call)
                            and isinstance(sub.value.func, ast.Name)
                            and sub.value.func.id == "merge_no_window_flags"
                        ):
                            return True
            # Case C: **kwargs dict where enclosing function calls merge_no_window_flags
            if kw.arg is None and isinstance(kw.value, ast.Name):
                for sub in ast.walk(fn_node):
                    if (
                        isinstance(sub, ast.Call)
                        and isinstance(sub.func, ast.Name)
                        and sub.func.id == "merge_no_window_flags"
                    ):
                        return True
        return False

    for mod_path in audited_modules:
        assert mod_path.is_file(), f"Expected module not found: {mod_path}"
        tree = ast.parse(mod_path.read_text(encoding="utf-8"))
        imports_helper = any(
            isinstance(node, ast.ImportFrom)
            and node.module is not None
            and node.module.endswith("subprocess_utils")
            for node in tree.body
        )
        assert imports_helper, f"{mod_path.name} must import from subprocess_utils"

        checked_calls = 0
        for node in ast.walk(tree):
            if isinstance(node, (ast.FunctionDef, ast.AsyncFunctionDef)):
                for sub in ast.walk(node):
                    if isinstance(sub, ast.Call) and _is_subprocess_call(sub):
                        checked_calls += 1
                        assert _call_uses_no_window_helper(sub, node), (
                            f"{mod_path.name}:{sub.lineno} subprocess.{sub.func.attr} "  # type: ignore[attr-defined]
                            f"must apply CREATE_NO_WINDOW via subprocess_utils"
                        )
        assert checked_calls >= 1, f"Expected at least 1 subprocess.run/Popen call in {mod_path.name}"


# ---------------------------------------------------------------------------
# Gate G21.3-C2: Acoustic Orchestral Brass Sweet Spot & Tempo-Anchored Caption
# ---------------------------------------------------------------------------


def test_g21_3_c2_acoustic_orchestral_brass_sweet_spot_and_tempo_anchor() -> None:
    assert DEFAULT_RETURN_STEM_CEILING_LINEAR == pytest.approx(0.841)
    mod = _load_colab_module("apollo_slice12_ace_step_colab_g21_3_c2")

    # 1. Pure acoustic orchestral French horn / trombone prompt with zero metallic/synth/wind bias
    brass_prompt = mod.ORCHESTRAL_ROLE_PROMPTS["brass"].lower()
    for required in ("acoustic", "orchestral", "french horn", "trombone", "brass"):
        assert required in brass_prompt
    for forbidden in ("metallic", "crisp", "synth", "keyboard", "breath", "legato", "smooth", "flute", "violin", "strings"):
        assert forbidden not in brass_prompt

    # 2. prompt_only brass sweet spot: guidance_interval == 0.65, APG clamped in [9.0, 10.5] (default 9.5)
    expected_map = {
        7.5: 9.5,
        9.0: 9.5,
        9.5: 9.5,
        10.0: 10.0,
        10.5: 10.5,
        13.0: 10.5,
        16.0: 10.5,
    }
    for req_g, expected_g in expected_map.items():
        res = mod.compute_ace_step_a2a_params(
            role="brass",
            base_infer_step=27,
            guidance_scale=req_g,
            audio2audio_enable=False,
            cfg_type="apg",
        )
        assert res["guidance_interval"] == pytest.approx(0.65)
        assert 9.0 <= res["effective_guidance_scale"] <= 10.5
        assert res["effective_guidance_scale"] == pytest.approx(expected_g)

    # A2A invariants remain 100% untouched
    a2a_brass = mod.compute_ace_step_a2a_params(
        role="brass",
        base_infer_step=27,
        guidance_scale=7.5,
        audio2audio_enable=True,
        effective_strength=0.415,
        cfg_type="apg",
    )
    assert a2a_brass["guidance_interval"] == pytest.approx(1.0)
    assert a2a_brass["effective_guidance_scale"] >= 13.5

    a2a_pad = mod.compute_ace_step_a2a_params(
        role="pad",
        base_infer_step=27,
        guidance_scale=7.5,
        audio2audio_enable=True,
        effective_strength=0.315,
        cfg_type="apg",
    )
    assert a2a_pad["guidance_interval"] == pytest.approx(1.0)
    assert a2a_pad["effective_guidance_scale"] >= 12.0

    # 3. build_stem_caption emits tempo-anchored orchestral phrasing & "no synthesizer" right after BPM
    cap = mod.build_stem_caption(
        "brass",
        "soaring heroic theme",
        genre="cinematic",
        bpm=88.0,
        key="D",
        mode="minor",
    )
    low = cap.lower()
    bpm_idx = low.index("88.0 bpm")
    key_idx = low.index("key of d minor")
    anchor_slice = low[bpm_idx:key_idx]
    assert "slow majestic orchestral tempo" in anchor_slice
    assert "sustained half-note brass phrasing" in anchor_slice
    assert "acoustic instruments only" in anchor_slice
    assert "no synthesizer" in anchor_slice

    # Non-orchestral genre does NOT receive the orchestral tempo anchor,
    # but Slice 22.2 extends the acoustic anti-synth/anti-piano anchor across all genres.
    gfunk_cap = mod.build_stem_caption(
        "brass",
        "punchy west coast horn stabs",
        genre="g_funk",
        bpm=90.0,
        key="G dorian",
        mode="minor",
    ).lower()
    assert "slow majestic orchestral tempo" not in gfunk_cap
    assert "sustained half-note brass phrasing" not in gfunk_cap
    assert "acoustic instruments only, no synthesizer, no piano" in gfunk_cap


# ---------------------------------------------------------------------------
# Gate G22.1-C1: Random Seed Generation When Omitted/Zero & Explicit Seed Determinism
# ---------------------------------------------------------------------------


def test_g22_1_c1_random_seed_when_omitted_and_explicit_seed_determinism(
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    mod = _load_colab_module("apollo_slice12_ace_step_colab_g22_1_c1")
    seen_seeds: List[List[int]] = []

    class _SeedCapturePipelineStub:
        def __call__(
            self,
            *,
            audio_duration: float,
            prompt: str,
            lyrics: str,
            infer_step: int,
            guidance_scale: float,
            manual_seeds: List[int],
            save_path: str,
            task: str = "text2music",
            audio2audio_enable: bool = False,
            ref_audio_input: Optional[str] = None,
            ref_audio_strength: float = 0.5,
            guidance_interval: float = 0.5,
            cfg_type: str = "apg",
            use_erg_tag: bool = True,
        ) -> List[str]:
            seen_seeds.append(list(manual_seeds))
            Path(save_path).write_bytes(
                _make_sine_wav_bytes(duration_sec=audio_duration, sample_rate=44100, nchannels=2, amplitude=0.35)
            )
            return [save_path]

    rt = mod.AceStepRuntime(infer_steps=27, isolate_stem="off", target_lufs="off")
    rt._pipeline = _SeedCapturePipelineStub()
    monkeypatch.setattr(rt, "_check_packages", lambda: None)

    base_payload: Dict[str, Any] = {
        "role": "brass",
        "prompt": "syncopated jazz trumpet riff",
        "genre": "jazz",
        "bpm": 110.0,
        "key": "F",
        "mode": "minor",
        "duration_seconds": 0.25,
        "sample_rate": 44100,
    }

    # 1. Two calls with seed=None produce distinct fresh 31-bit positive seeds & expose metadata["seed"]
    _, meta_none_1 = rt.generate_wav_with_metadata(dict(base_payload))
    _, meta_none_2 = rt.generate_wav_with_metadata({**base_payload, "seed": None})
    seed_none_1 = meta_none_1["seed"]
    seed_none_2 = meta_none_2["seed"]
    assert isinstance(seed_none_1, int) and 1 <= seed_none_1 <= 0x7FFFFFFF
    assert isinstance(seed_none_2, int) and 1 <= seed_none_2 <= 0x7FFFFFFF
    assert seed_none_1 != seed_none_2
    assert seen_seeds[0] == [seed_none_1]
    assert seen_seeds[1] == [seed_none_2]

    # 2. Two calls with seed=0 also generate distinct fresh 31-bit positive seeds
    _, meta_zero_1 = rt.generate_wav_with_metadata({**base_payload, "seed": 0})
    _, meta_zero_2 = rt.generate_wav_with_metadata({**base_payload, "seed": 0})
    seed_zero_1 = meta_zero_1["seed"]
    seed_zero_2 = meta_zero_2["seed"]
    assert isinstance(seed_zero_1, int) and 1 <= seed_zero_1 <= 0x7FFFFFFF
    assert isinstance(seed_zero_2, int) and 1 <= seed_zero_2 <= 0x7FFFFFFF
    assert seed_zero_1 != seed_zero_2
    assert seen_seeds[2] == [seed_zero_1]
    assert seen_seeds[3] == [seed_zero_2]

    # 3. Explicit positive seed=424242 remains 100% deterministic across repeated calls
    _, meta_det_1 = rt.generate_wav_with_metadata({**base_payload, "seed": 424242})
    _, meta_det_2 = rt.generate_wav_with_metadata({**base_payload, "seed": 424242})
    assert meta_det_1["seed"] == 424242
    assert meta_det_2["seed"] == 424242
    assert seen_seeds[4] == [424242]
    assert seen_seeds[5] == [424242]


# ---------------------------------------------------------------------------
# Gate G22.1-C2: Dry Studio Brass Role Prompt & Demucs Offline Fast-Fail / Reuse
# ---------------------------------------------------------------------------


def test_g22_1_c2_dry_brass_prompt_and_demucs_offline_fast_fail(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    mod = _load_colab_module("apollo_slice12_ace_step_colab_g22_1_c2")

    # 1. Dry studio ROLE_PROMPTS["brass"]: zero pad/swell/breath tokens, strong brass anchors
    brass_role = mod.ROLE_PROMPTS["brass"].lower()
    for forbidden in ("swells", "swell", "breath", "breathing", "ambient wash", "warm pad"):
        assert forbidden not in brass_role, f"Forbidden token '{forbidden}' in ROLE_PROMPTS['brass']: {brass_role}"
    for anchor in ("trumpet", "trombone", "brass", "dry", "solo brass only"):
        assert anchor in brass_role, f"Missing anchor '{anchor}' in ROLE_PROMPTS['brass']: {brass_role}"

    # Slice 21.3 ORCHESTRAL_ROLE_PROMPTS["brass"] remains intact
    orch_brass = mod.ORCHESTRAL_ROLE_PROMPTS["brass"].lower()
    assert "french horn" in orch_brass and "trombone" in orch_brass

    # 2. Demucs offline fast-fail when htdemucs_6s weights are uncached and APOLLO_DEMUCS_ALLOW_DOWNLOAD=0
    empty_hub = tmp_path / "torch_hub_empty"
    empty_home = tmp_path / "home_empty"
    empty_hub.mkdir(parents=True, exist_ok=True)
    empty_home.mkdir(parents=True, exist_ok=True)

    monkeypatch.setenv("APOLLO_DEMUCS_ALLOW_DOWNLOAD", "0")
    monkeypatch.delenv("HF_HUB_OFFLINE", raising=False)
    monkeypatch.setenv("TORCH_HOME", str(tmp_path / "torch_home_empty"))
    monkeypatch.setattr(Path, "home", classmethod(lambda cls: empty_home))

    hub_mod = types.ModuleType("torch.hub")
    hub_mod.get_dir = lambda: str(empty_hub)  # type: ignore[attr-defined]

    torch_mod = types.ModuleType("torch")
    torch_mod.__spec__ = importlib.machinery.ModuleSpec("torch", loader=None)
    torch_mod.hub = hub_mod  # type: ignore[attr-defined]
    torch_mod.float32 = "float32"  # type: ignore[attr-defined]
    torch_mod.tensor = lambda data, dtype=None: _FakeTorchTensor([list(data)])  # type: ignore[attr-defined]
    torch_mod.mean = lambda t: t.mean()  # type: ignore[attr-defined]
    torch_mod.sqrt = lambda t: _FakeTorchTensor([[math.sqrt(max(0.0, t.item()))]])  # type: ignore[attr-defined]

    init_calls: List[str] = []
    sep_calls: List[str] = []

    class _RealLikeSeparator:
        __module__ = "demucs.api"

        def __init__(self, model: str = "htdemucs_6s") -> None:
            init_calls.append(model)
            self.model = model
            self.samplerate = 44100

        def separate_tensor(
            self,
            wav_tensor: _FakeTorchTensor,
            sr: Optional[int] = None,
        ) -> Tuple[_FakeTorchTensor, Dict[str, _FakeTorchTensor]]:
            sep_calls.append(self.model)
            return wav_tensor, {
                "other": wav_tensor * 0.9,
                "drums": wav_tensor * 0.05,
                "bass": wav_tensor * 0.05,
                "piano": wav_tensor * 0.05,
                "vocals": wav_tensor * 0.01,
                "guitar": wav_tensor * 0.01,
            }

    demucs_mod = types.ModuleType("demucs")
    demucs_mod.__spec__ = importlib.machinery.ModuleSpec("demucs", loader=None)
    demucs_api_mod = types.ModuleType("demucs.api")
    demucs_api_mod.__spec__ = importlib.machinery.ModuleSpec("demucs.api", loader=None)
    demucs_api_mod.Separator = _RealLikeSeparator  # type: ignore[attr-defined]
    demucs_mod.api = demucs_api_mod  # type: ignore[attr-defined]

    monkeypatch.setitem(sys.modules, "torch", torch_mod)
    monkeypatch.setitem(sys.modules, "torch.hub", hub_mod)
    monkeypatch.setitem(sys.modules, "demucs", demucs_mod)
    monkeypatch.setitem(sys.modules, "demucs.api", demucs_api_mod)

    assert mod._is_demucs_model_cached("htdemucs_6s", torch_mod=torch_mod) is False

    in_wav = _make_sine_wav_bytes(duration_sec=0.25, sample_rate=44100, nchannels=2, amplitude=0.35)

    t0 = time.monotonic()
    out_wav, applied = mod.strip_bleed_with_demucs(
        in_wav,
        role="brass",
        audio2audio_enabled=True,
        enabled=True,
    )
    elapsed_ms = (time.monotonic() - t0) * 1000.0
    assert applied is False
    assert out_wav == in_wav
    assert init_calls == []
    assert elapsed_ms < 50.0, f"Offline fast-fail took {elapsed_ms:.1f}ms (expected < 50ms)"

    # AceStepRuntime._maybe_isolate_stem also fast-fails cleanly without constructing Separator
    rt = mod.AceStepRuntime(isolate_stem="demucs", target_lufs="off")
    iso_wav, iso_applied = rt._maybe_isolate_stem(in_wav, role="brass", audio2audio_enabled=False)
    assert iso_applied is False
    assert iso_wav == in_wav
    assert init_calls == []

    # 3. Once htdemucs_6s checkpoint exists locally, cache check passes & Separator is reused across calls
    ckpt_dir = empty_hub / "checkpoints"
    ckpt_dir.mkdir(parents=True, exist_ok=True)
    (ckpt_dir / "5c90dfd2-34c22ccb.th").write_bytes(b"cached-weights")
    assert mod._is_demucs_model_cached("htdemucs_6s", torch_mod=torch_mod) is True

    out_cached_1, ok_1 = mod.strip_bleed_with_demucs(
        in_wav,
        role="brass",
        audio2audio_enabled=True,
        enabled=True,
    )
    out_cached_2, ok_2 = mod.strip_bleed_with_demucs(
        in_wav,
        role="brass",
        audio2audio_enabled=True,
        enabled=True,
    )
    assert ok_1 is True and ok_2 is True
    assert out_cached_1 and out_cached_2
    assert len(init_calls) == 1, f"Expected Separator reuse (1 init), got {len(init_calls)}"
    assert len(sep_calls) == 2


# ---------------------------------------------------------------------------
# Gate G22.2-C2: Anti-Synth Acoustic Caption Across All Genres
# ---------------------------------------------------------------------------


@pytest.mark.parametrize("role", ["brass", "strings", "woodwinds"])
@pytest.mark.parametrize("genre", ["neo_soul", "g_funk", "jazz", "rnb", "pop", ""])
def test_g22_2_c2_anti_synth_acoustic_caption_non_orchestral_genres(
    role: str,
    genre: str,
) -> None:
    mod = _load_colab_module("apollo_slice12_ace_step_colab_g22_2_c2")

    cap = mod.build_stem_caption(
        role=role,
        prompt="expressive studio phrase",
        genre=genre,
        bpm=94.0,
        key="E",
        mode="minor",
    )
    low = cap.lower()

    bpm_idx = low.index("94.0 bpm")
    key_idx = low.index("key of e minor")
    anchor_slice = low[bpm_idx:key_idx]
    assert "acoustic instruments only, no synthesizer, no piano" in anchor_slice
    assert "slow majestic orchestral tempo" not in low
    assert "sustained half-note brass phrasing" not in low


def test_g22_2_c2_orchestral_tempo_preserved_and_non_acoustic_roles_untouched() -> None:
    mod = _load_colab_module("apollo_slice12_ace_step_colab_g22_2_c2_extra")

    # Orchestral brass preserves majestic orchestral tempo phrasing AND anti-synth/anti-piano
    orch_brass = mod.build_stem_caption(
        role="brass",
        prompt="soaring heroic theme",
        genre="cinematic",
        bpm=88.0,
        key="D",
        mode="minor",
    ).lower()
    assert "slow majestic orchestral tempo, sustained half-note brass phrasing" in orch_brass
    assert "acoustic instruments only, no synthesizer, no piano" in orch_brass

    # Orchestral strings & woodwinds also receive anti-synth/anti-piano without brass-specific phrasing
    for role in ("strings", "woodwinds"):
        orch_cap = mod.build_stem_caption(
            role=role,
            prompt="lush lyrical motif",
            genre="classical",
            bpm=84.0,
            key="C",
            mode="major",
        ).lower()
        assert "acoustic instruments only, no synthesizer, no piano" in orch_cap
        assert "sustained half-note brass phrasing" not in orch_cap

    # Electronic / keyboard / rhythm roles must NOT be constrained by anti-synth / anti-piano anchor
    for non_acoustic_role in ("synth_lead", "pad", "keys", "drums", "bass", "lead", "solo"):
        cap = mod.build_stem_caption(
            role=non_acoustic_role,
            prompt="groove line",
            genre="neo_soul",
            bpm=92.0,
            key="F",
            mode="minor",
        ).lower()
        assert "acoustic instruments only, no synthesizer, no piano" not in cap


# ---------------------------------------------------------------------------
# Gate G22.3-C1: Eliminate Prompt-Only Acoustic Genre-Tag Bleed
# ---------------------------------------------------------------------------


@pytest.mark.parametrize("role", ["brass", "strings", "woodwinds"])
@pytest.mark.parametrize("genre", ["lofi_hip_hop", "neo_soul", "rnb", "trap", "hip_hop", "edm"])
def test_g22_3_c1_prompt_only_acoustic_roles_suppress_conflicting_genre_style(
    role: str,
    genre: str,
) -> None:
    mod = _load_colab_module("apollo_slice12_ace_step_colab_g22_3_c1_conflicting")

    cap = mod.build_stem_caption(
        role=role,
        prompt="expressive horn melody",
        genre=genre,
        bpm=86.0,
        key="D",
        mode="minor",
        conditioning_mode="prompt_only",
    )
    low = cap.lower()

    assert f"{genre.lower()} style" not in low, f"Conflicting genre leaked into prompt_only {role}: {cap}"
    assert low.startswith(mod.ROLE_PROMPTS[role].lower())
    assert "86.0 bpm" in low
    assert "key of d minor" in low
    assert "acoustic instruments only, no synthesizer, no piano" in low
    assert "isolated single-instrument studio stem, tempo locked" in low


@pytest.mark.parametrize("genre", ["cinematic", "orchestral", "jazz", "funk"])
def test_g22_3_c1_prompt_only_brass_preserves_native_genre_style(genre: str) -> None:
    mod = _load_colab_module("apollo_slice12_ace_step_colab_g22_3_c1_native")

    cap = mod.build_stem_caption(
        role="brass",
        prompt="soaring horn line",
        genre=genre,
        bpm=92.0,
        key="F",
        mode="minor",
        conditioning_mode="prompt_only",
    )
    low = cap.lower()

    assert f"{genre.lower()} style" in low, f"Native genre unexpectedly stripped: {cap}"
    assert "92.0 bpm" in low
    assert "key of f minor" in low
    assert "acoustic instruments only, no synthesizer, no piano" in low
    assert "isolated single-instrument studio stem, tempo locked" in low


def test_g22_3_c1_conditioned_modes_payload_forwarding_runtime_and_brass_negatives(
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    mod = _load_colab_module("apollo_slice12_ace_step_colab_g22_3_c1_runtime")

    # 1. Conditioned modes (rhythm_bed, drums_bass_only) and omitted conditioning_mode keep genre style
    for cond_mode in ("", "rhythm_bed", "drums_bass_only"):
        for role in ("brass", "strings", "woodwinds"):
            cap = mod.build_stem_caption(
                role=role,
                prompt="warm studio phrase",
                genre="lofi_hip_hop",
                bpm=84.0,
                key="C",
                mode="minor",
                conditioning_mode=cond_mode,
            ).lower()
            assert "lofi_hip_hop style" in cap, (
                f"Expected backward-compatible genre style for role={role}, conditioning_mode={cond_mode!r}: {cap}"
            )
            assert "acoustic instruments only, no synthesizer, no piano" in cap

    # Default call without conditioning_mode kwarg preserves backward compatibility
    default_cap = mod.build_stem_caption(
        "brass",
        "punchy horn stabs",
        genre="lofi_hip_hop",
        bpm=84.0,
        key="C",
        mode="minor",
    ).lower()
    assert "lofi_hip_hop style" in default_cap

    # Non-acoustic roles still keep conflicting genres even in prompt_only mode
    for non_acoustic_role in ("synth_lead", "pad", "keys", "drums", "bass"):
        non_ac_cap = mod.build_stem_caption(
            role=non_acoustic_role,
            prompt="chill groove",
            genre="lofi_hip_hop",
            bpm=84.0,
            key="C",
            mode="minor",
            conditioning_mode="prompt_only",
        ).lower()
        assert "lofi_hip_hop style" in non_ac_cap

    # 2. build_ace_step_caption honors payload["conditioning_mode"] == "prompt_only"
    base_payload: Dict[str, Any] = {
        "role": "brass",
        "prompt": "bold brass riff",
        "genre": "lofi_hip_hop",
        "bpm": 85.0,
        "key": "Eb",
        "mode": "minor",
        "duration_seconds": 0.25,
        "sample_rate": 44100,
    }
    cap_payload_prompt_only = mod.build_ace_step_caption(
        {**base_payload, "conditioning_mode": "prompt_only"}
    ).lower()
    assert "lofi_hip_hop style" not in cap_payload_prompt_only
    assert "85.0 bpm" in cap_payload_prompt_only
    assert "key of eb minor" in cap_payload_prompt_only
    assert "acoustic instruments only, no synthesizer, no piano" in cap_payload_prompt_only

    # Explicit keyword override takes precedence over payload
    cap_kw_override = mod.build_ace_step_caption(
        base_payload, conditioning_mode="prompt_only"
    ).lower()
    assert "lofi_hip_hop style" not in cap_kw_override

    # 3. AceStepRuntime.generate_wav_with_metadata strips conflicting genre when conditioning audio
    #    is absent/None even if conditioning_mode is omitted, and preserves it for valid rhythm_bed A2A
    seen_calls: List[Dict[str, Any]] = []

    class _CaptionCapturePipelineStub:
        def __call__(
            self,
            *,
            audio_duration: float,
            prompt: str,
            lyrics: str,
            infer_step: int,
            guidance_scale: float,
            manual_seeds: List[int],
            save_path: str,
            task: str = "text2music",
            audio2audio_enable: bool = False,
            ref_audio_input: Optional[str] = None,
            ref_audio_strength: float = 0.5,
            guidance_interval: float = 0.5,
            cfg_type: str = "apg",
            use_erg_tag: bool = True,
        ) -> List[str]:
            seen_calls.append(
                {
                    "prompt": prompt,
                    "audio2audio_enable": audio2audio_enable,
                }
            )
            Path(save_path).write_bytes(
                _make_sine_wav_bytes(
                    duration_sec=audio_duration,
                    sample_rate=44100,
                    nchannels=2,
                    amplitude=0.35,
                )
            )
            return [save_path]

    rt = mod.AceStepRuntime(infer_steps=27, isolate_stem="off", target_lufs="off")
    rt._pipeline = _CaptionCapturePipelineStub()
    monkeypatch.setattr(rt, "_check_packages", lambda: None)

    # 3a. No conditioning_audio_base64 & omitted conditioning_mode -> inferred prompt_only strips lofi_hip_hop
    _, meta_absent = rt.generate_wav_with_metadata(dict(base_payload))
    assert meta_absent["audio2audio_enable"] is False
    prompt_absent = seen_calls[-1]["prompt"].lower()
    assert "lofi_hip_hop style" not in prompt_absent
    assert "acoustic instruments only, no synthesizer, no piano" in prompt_absent
    assert "85.0 bpm" in prompt_absent
    assert "key of eb minor" in prompt_absent

    # 3b. Explicit conditioning_audio_base64=None & omitted conditioning_mode -> still strips lofi_hip_hop
    _, meta_none = rt.generate_wav_with_metadata(
        {**base_payload, "conditioning_audio_base64": None}
    )
    assert meta_none["audio2audio_enable"] is False
    assert "lofi_hip_hop style" not in seen_calls[-1]["prompt"].lower()

    # 3c. Valid conditioning WAV base64 with rhythm_bed -> A2A preserves lofi_hip_hop style
    cond_wav = _make_sine_wav_bytes(duration_sec=0.25, sample_rate=44100, nchannels=2, amplitude=0.3)
    cond_b64 = base64.b64encode(cond_wav).decode("ascii")
    _, meta_a2a = rt.generate_wav_with_metadata(
        {
            **base_payload,
            "conditioning_audio_base64": cond_b64,
            "conditioning_mode": "rhythm_bed",
        }
    )
    assert meta_a2a["audio2audio_enable"] is True
    assert "lofi_hip_hop style" in seen_calls[-1]["prompt"].lower()

    # 4. ROLE_NEGATIVE_PROMPTS["brass"] includes bowed-string exclusions while keeping prior terms
    brass_neg = mod.ROLE_NEGATIVE_PROMPTS["brass"].lower()
    for term in (
        "violin",
        "viola",
        "cello",
        "bowed strings",
        "fiddle",
        "piano",
        "rhodes",
        "bell",
        "timpani",
        "drums",
    ):
        assert term in brass_neg, f"Expected '{term}' in ROLE_NEGATIVE_PROMPTS['brass']: {brass_neg}"
    assert brass_neg == mod.build_ace_step_negative_prompt("brass").lower()


