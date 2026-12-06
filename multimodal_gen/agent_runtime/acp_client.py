"""
Universal ACP (Agent Client Protocol) Stdio JSON-RPC 2.0 Client.

Spawns any user-installed ACP-capable CLI agent (Gemini CLI, Claude Code ACP,
Codex ACP, Copilot CLI, or a custom ACP command) reusing the user's existing
subscription login over newline-delimited JSON-RPC 2.0 stdin/stdout:

Lifecycle:
  1. `initialize` (protocolVersion=1, clientInfo, clientCapabilities)
  2. `session/new` (cwd, mcpServers=[])
  3. `session/prompt` (sessionId, prompt=[{"type": "text", "text": ...}])
  4. Real-time `session/update` notifications:
     - `agent_message_chunk` -> StreamChunkEvent(kind="text")
     - `agent_thought_chunk` -> StreamChunkEvent(kind="thought")
     - `tool_call` / `tool_call_update` -> StreamChunkEvent(kind="tool_call"|"tool_update")
     - `usage` / `usage_update` -> TokenUsageRecord
  5. Agent-initiated `session/request_permission` -> governed by AgencyMode + user tool settings
  6. Cooperative `session/cancel` + bounded subprocess termination on cancel/timeout
"""

from __future__ import annotations

from dataclasses import dataclass, field
import json
import os
from pathlib import Path
import queue
import shlex
import shutil
import subprocess
import threading
import time
from typing import Any, Callable, Dict, List, Optional, Tuple

from .contracts import (
    AgencyMode,
    StreamCallback,
    StreamChunkEvent,
    TokenUsageRecord,
    ToolActivityEvent,
    normalize_auth_method,
    sanitize_metric_identifier,
)
from .settings import AcpHostConfig
from .usage import estimate_token_count


@dataclass
class AcpTurnOutcome:
    """Result of executing one prompt turn against a Universal ACP stdio host."""

    success: bool
    status: str  # "ok" | "auth_required" | "cancelled" | "error"
    reply_text: str = ""
    thought_text: str = ""
    stop_reason: str = ""
    error_message: str = ""
    model_id: str = ""
    tool_activities: List[ToolActivityEvent] = field(default_factory=list)
    usage: Optional[TokenUsageRecord] = None
    auth_methods: List[Dict[str, Any]] = field(default_factory=list)


PermissionEvaluator = Callable[[str, str], str]
# (tool_name, tool_kind) -> "allow" | "ask" | "deny"


def _unquote_token(tok: str) -> str:
    if len(tok) >= 2 and tok[0] == tok[-1] and tok[0] in ('"', "'"):
        return tok[1:-1]
    return tok


def _read_windows_user_path() -> str:
    """Safely read Windows HKCU\\Environment\\Path for newly-installed CLIs (e.g. `agy`)."""
    if os.name != "nt":
        return ""
    try:
        import winreg

        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Environment") as key:
            val, _ = winreg.QueryValueEx(key, "Path")
            if isinstance(val, str) and val.strip():
                return os.path.expandvars(val)
    except Exception:
        return ""
    return ""


def _agy_standard_install_candidates() -> List[Path]:
    """Return standard install paths for Google Antigravity CLI (`agy`)."""
    home = Path.home()
    local_app_data = os.environ.get("LOCALAPPDATA", "").strip()
    names = ("agy.exe", "agy.cmd", "agy.bat", "agy") if os.name == "nt" else ("agy",)
    dirs: List[Path] = [
        home / ".local" / "bin",
        home / ".antigravity" / "bin",
        home / ".gemini" / "antigravity" / "bin",
    ]
    if local_app_data:
        lad = Path(local_app_data)
        dirs.insert(0, lad / "agy" / "bin")
        dirs.insert(2, lad / "Programs" / "Antigravity")
        dirs.insert(3, lad / "antigravity" / "bin")

    out: List[Path] = []
    for d in dirs:
        for name in names:
            out.append(d / name)
    return out


def _resolve_executable_path(exe: str) -> Optional[str]:
    """
    Resolve an executable path via direct path, `shutil.which`, and — for `agy` —
    standard Antigravity install locations plus Windows User `HKCU\\Environment\\Path`.
    """
    unquoted = _unquote_token(str(exe or "").strip())
    if not unquoted:
        return None
    if os.path.exists(unquoted):
        return unquoted
    found = shutil.which(unquoted)
    if found:
        return found

    if Path(unquoted).stem.lower() == "agy":
        for candidate in _agy_standard_install_candidates():
            try:
                if candidate.is_file():
                    return str(candidate)
            except OSError:
                continue
        user_path = _read_windows_user_path()
        if user_path:
            found_reg = shutil.which(unquoted, path=user_path)
            if found_reg:
                return found_reg
    return None


def resolve_acp_command(host: AcpHostConfig) -> Optional[List[str]]:
    """
    Resolve an executable command vector for an ACP host config.
    Supports commands with inline args (e.g. "python -m my_acp_agent" or
    '"C:\\Program Files\\agent.exe" --acp') or explicit `command` + `args`,
    checking `shutil.which`, existing file paths, and Antigravity (`agy`) fallback locations.
    """
    candidates: List[Tuple[str, List[str]]] = []
    if host.command.strip():
        candidates.append((host.command.strip(), list(host.args)))
    for fb in host.fallback_commands:
        if fb.strip():
            candidates.append((fb.strip(), []))

    for raw_cmd, extra_args in candidates:
        unquoted_direct = _unquote_token(raw_cmd)
        # Handle direct path to executable/script first (including paths with spaces)
        if os.path.isabs(unquoted_direct) and os.path.exists(unquoted_direct):
            return [unquoted_direct, *extra_args]
        try:
            parts = [_unquote_token(p) for p in shlex.split(raw_cmd, posix=(os.name != "nt"))]
        except ValueError:
            parts = [_unquote_token(p) for p in raw_cmd.split()]
        parts = [p for p in parts if p]
        if not parts:
            continue
        exe = parts[0]
        rest = parts[1:] + extra_args
        found = _resolve_executable_path(exe)
        if found:
            return [found, *rest]
    return None


MAX_INIT_TIMEOUT_SECONDS = 25.0
MAX_SESSION_NEW_TIMEOUT_SECONDS = 20.0
MAX_PROMPT_TIMEOUT_SECONDS = 120.0

_ACTIVE_LOGIN_PROCS_LOCK = threading.Lock()
_ACTIVE_LOGIN_PROCS: Dict[str, Any] = {}


def is_login_terminal_active(provider_id: str) -> bool:
    """Return True if a sign-in terminal subprocess for *provider_id* is still running."""
    pid = str(provider_id or "").strip()
    if not pid:
        return False
    with _ACTIVE_LOGIN_PROCS_LOCK:
        proc = _ACTIVE_LOGIN_PROCS.get(pid)
        if proc is None:
            return False
        poll_fn = getattr(proc, "poll", None)
        if callable(poll_fn):
            try:
                if poll_fn() is None:
                    return True
            except Exception:
                pass
        _ACTIVE_LOGIN_PROCS.pop(pid, None)
        return False


def clear_active_login_processes() -> None:
    """Clear tracked login terminal handles (primarily for isolated unit tests)."""
    with _ACTIVE_LOGIN_PROCS_LOCK:
        _ACTIVE_LOGIN_PROCS.clear()


def _strip_extensions_none_flag(cmd: List[str]) -> Optional[List[str]]:
    """Remove `['-e', 'none']` or `['--extensions', 'none']` from *cmd*, or return None if absent."""
    out: List[str] = []
    removed = False
    i = 0
    while i < len(cmd):
        tok = cmd[i]
        if tok in ("-e", "--extensions") and i + 1 < len(cmd) and cmd[i + 1].lower() == "none":
            removed = True
            i += 2
            continue
        if tok.lower() in ("-e=none", "--extensions=none"):
            removed = True
            i += 1
            continue
        out.append(tok)
        i += 1
    return out if removed else None


def _alternate_acp_flag_commands(cmd: List[str]) -> List[List[str]]:
    """
    Build ordered fallback command vectors for older ACP CLIs:
      - If `-e none` is present, try dropping `-e none` first (keeping `--acp`),
        then swapping `--acp` <-> `--experimental-acp` (without `-e none`).
      - Otherwise swap `--experimental-acp` <-> `--acp`.
    """
    candidates: List[List[str]] = []
    seen: List[List[str]] = [list(cmd)]

    def _add(vec: Optional[List[str]]) -> None:
        if vec and vec not in seen:
            seen.append(vec)
            candidates.append(vec)

    stripped = _strip_extensions_none_flag(cmd)
    if stripped is not None:
        _add(stripped)
        if "--acp" in stripped:
            _add(["--experimental-acp" if tok == "--acp" else tok for tok in stripped])
        elif "--experimental-acp" in stripped:
            _add(["--acp" if tok == "--experimental-acp" else tok for tok in stripped])

    if "--experimental-acp" in cmd:
        _add(["--acp" if tok == "--experimental-acp" else tok for tok in cmd])
    elif "--acp" in cmd:
        _add(["--experimental-acp" if tok == "--acp" else tok for tok in cmd])

    return candidates


def _alternate_acp_flag_command(cmd: List[str]) -> Optional[List[str]]:
    """Return the first fallback command vector for version-tolerant ACP retries, or None."""
    alts = _alternate_acp_flag_commands(cmd)
    return alts[0] if alts else None


def _extract_actionable_stderr(stderr_lines: List[str]) -> str:
    """
    Extract the most informative diagnostic line from captured stderr, ignoring
    trailing braces or boilerplate (`}`, `{`, `data: undefined`).
    """
    if not stderr_lines:
        return ""
    meaningful = [
        line.strip()
        for line in stderr_lines
        if line and line.strip() and line.strip() not in ("{", "}", "[", "]", "},", "data: undefined")
    ]
    if not meaningful:
        return ""
    high_signal_tokens = (
        "google_cloud_project",
        "resource has been exhausted",
        "no longer supported",
        "mcp error",
        "rate limit",
        "quota",
        "unauthorized",
        "authentication",
        "not authenticated",
        "timed out",
        "timeout",
        "unknown argument",
        "unknown option",
        "unrecognized",
        "error_already_exists",
        "econnreset",
        "message:",
        "error:",
        "failed",
    )
    for line in reversed(meaningful):
        low = line.lower()
        if any(tok in low for tok in high_signal_tokens):
            return line[:220]
    return meaningful[-1][:220]


def _is_antigravity_host(host: AcpHostConfig) -> bool:
    hid = str(host.host_id or "").lower()
    raw_cmd = str(host.command or "").strip()
    stem = Path(_unquote_token(raw_cmd.split()[0])).stem.lower() if raw_cmd else ""
    return "antigravity" in hid or stem == "agy" or "antigravity" in stem


def _augment_acp_error_diagnostic(
    host: AcpHostConfig,
    err_obj: Any,
    err_msg: str,
    stderr_lines: List[str],
) -> str:
    """Append actionable Antigravity CLI hints for Windows -32603 / dangling junctions / ECONNRESET."""
    code = err_obj.get("code") if isinstance(err_obj, dict) else None
    combined = " ".join([err_msg, *stderr_lines]).lower()
    is_agy_issue = (
        code == -32603
        or "error_already_exists" in combined
        or "econnreset" in combined
    )
    if is_agy_issue and (_is_antigravity_host(host) or "antigravity" in combined or "error_already_exists" in combined):
        hint = "Hint: check ~/.gemini/antigravity-cli/skills for dangling junctions or re-run 'agy acp --login'"
        if hint.lower() not in err_msg.lower():
            return f"{err_msg} ({hint})"
    return err_msg


def _extract_option_values(raw_options: Any) -> List[str]:
    values: List[str] = []
    if not isinstance(raw_options, list):
        return values
    for item in raw_options:
        if isinstance(item, str) and item.strip():
            values.append(item.strip())
        elif isinstance(item, dict):
            # Support flat options (`{"value": ...}` / `{"id": ...}`) and grouped options (`{"options": [...]}`)
            if isinstance(item.get("options"), list):
                values.extend(_extract_option_values(item["options"]))
                continue
            val = str(item.get("value") or item.get("id") or "").strip()
            if val:
                values.append(val)
    return values


def _extract_session_metadata(sess_result: Dict[str, Any]) -> Dict[str, Any]:
    """
    Parse `session/new` result for model discovery (`model` / `currentModelId` / `configOptions`)
    and advertised mode/model `configOptions` or `modes`.
    """
    info: Dict[str, Any] = {
        "model_id": "",
        "model_config_id": "",
        "model_options": [],
        "mode_source": "",  # "config_option" | "modes"
        "mode_config_id": "",
        "current_mode": "",
        "mode_options": [],
        "thought_level_config_id": "",
        "current_thought_level": "",
        "thought_level_options": [],
    }
    if not isinstance(sess_result, dict):
        return info

    # Direct model fields
    if isinstance(sess_result.get("model"), str) and sess_result["model"].strip():
        info["model_id"] = sess_result["model"].strip()
    elif isinstance(sess_result.get("currentModelId"), str) and sess_result["currentModelId"].strip():
        info["model_id"] = sess_result["currentModelId"].strip()
    elif isinstance(sess_result.get("models"), dict):
        cur_m = str(sess_result["models"].get("currentModelId") or "").strip()
        if cur_m:
            info["model_id"] = cur_m

    # ACP `configOptions` (preferred by `agy acp` for model & mode selection)
    raw_cfg = sess_result.get("configOptions")
    if isinstance(raw_cfg, list):
        for opt in raw_cfg:
            if not isinstance(opt, dict):
                continue
            cid = str(opt.get("id") or "").strip()
            cat = str(opt.get("category") or "").strip().lower()
            cur_val = str(opt.get("currentValue") or "").strip()
            vals = _extract_option_values(opt.get("options"))
            if cid == "model" or cat == "model":
                if cur_val:
                    info["model_id"] = cur_val
                info["model_config_id"] = cid or "model"
                info["model_options"] = vals
            elif cid == "mode" or cat == "mode":
                info["mode_source"] = "config_option"
                info["mode_config_id"] = cid or "mode"
                info["current_mode"] = cur_val
                info["mode_options"] = vals
            elif cid in ("thought_level", "reasoning_effort") or cat in ("thought_level", "reasoning_effort"):
                info["thought_level_config_id"] = cid or "thought_level"
                info["current_thought_level"] = cur_val
                info["thought_level_options"] = vals

    # Legacy/standard `modes` block (used only if mode wasn't already exposed in configOptions)
    if not info["mode_source"]:
        raw_modes = sess_result.get("modes")
        if isinstance(raw_modes, dict):
            avail = _extract_option_values(raw_modes.get("availableModes"))
            if avail:
                info["mode_source"] = "modes"
                info["current_mode"] = str(raw_modes.get("currentModeId") or "").strip()
                info["mode_options"] = avail
        elif isinstance(raw_modes, list):
            avail = _extract_option_values(raw_modes)
            if avail:
                info["mode_source"] = "modes"
                info["mode_options"] = avail

    return info


def _choose_safe_acp_mode(agency_mode: AgencyMode, advertised_modes: List[str]) -> Optional[str]:
    """
    Map Apollo `AgencyMode` to an `agy acp`-safe mode ONLY if explicitly advertised by the server.
    NEVER returns `"yolo"` (rejected by `agy acp`).
    """
    if not advertised_modes:
        return None
    advertised_set = {m.strip() for m in advertised_modes if m.strip() and m.strip().lower() != "yolo"}
    if not advertised_set:
        return None
    if agency_mode == AgencyMode.ASK:
        preferred = ("plan", "default")
    elif agency_mode == AgencyMode.AUTO:
        preferred = ("accept-edits", "default")
    else:
        preferred = ("default",)
    for candidate in preferred:
        if candidate in advertised_set:
            return candidate
    return None


def _build_subprocess_env(host: AcpHostConfig) -> Optional[Dict[str, str]]:
    """Build subprocess environment overlaying per-instance `env_overrides` if present."""
    overrides = getattr(host, "env_overrides", None)
    if not isinstance(overrides, dict) or not overrides:
        return None
    env = os.environ.copy()
    for k, v in overrides.items():
        key = str(k or "").strip()
        if key:
            env[key] = str(v if v is not None else "")
    return env


def default_terminal_login_command(host: AcpHostConfig) -> Tuple[str, List[str]]:
    """Return the conventional interactive terminal login `(command, args)` for known ACP CLIs."""
    hid = str(host.host_id or "").lower()
    raw_cmd = str(host.command or "").strip()
    try:
        parts = [_unquote_token(p) for p in shlex.split(raw_cmd, posix=(os.name != "nt"))]
    except ValueError:
        parts = raw_cmd.split()
    exe_stem = Path(parts[0]).stem.lower() if parts else ""

    if "copilot" in exe_stem or "copilot" in hid:
        return "copilot", ["login"]
    if exe_stem == "agy" or "antigravity" in exe_stem or "antigravity" in hid:
        return "agy", ["acp", "--login"]
    if "gemini" in exe_stem or "gemini" in hid:
        # Skip global MCP extensions (e.g. slow/broken genkit) so login never stalls
        return "gemini", ["-e", "none"]
    if "codex" in exe_stem or "codex" in hid:
        return "codex", ["login"]
    if "claude" in exe_stem or "claude" in hid:
        return "claude", ["auth", "login"]
    if parts:
        return parts[0], []
    return raw_cmd, []


def default_terminal_auth_method(host: AcpHostConfig) -> Dict[str, Any]:
    """Construct a fallback normalized terminal-auth method descriptor for an ACP host."""
    cmd, args = default_terminal_login_command(host)
    display_cmd = " ".join([cmd, *args]).strip()
    return normalize_auth_method({
        "id": "terminal_login",
        "name": f"Sign in via Terminal ({display_cmd})" if display_cmd else "Sign in via Terminal",
        "description": host.auth_hint or f"Run `{display_cmd}` in a terminal window to sign in.",
        "kind": "terminal",
        "command": cmd,
        "args": args,
    })


def normalize_acp_auth_methods(
    raw_methods: List[Any],
    host: Optional[AcpHostConfig] = None,
) -> List[Dict[str, Any]]:
    """Normalize raw ACP `initialize.authMethods` into frozen wire dicts."""
    default_cmd, default_args = default_terminal_login_command(host) if host is not None else ("", [])
    out: List[Dict[str, Any]] = []
    for item in raw_methods:
        if not isinstance(item, dict):
            continue
        out.append(normalize_auth_method(item, default_command=default_cmd, default_args=default_args))
    return out


def launch_terminal_login(
    host: AcpHostConfig,
    method: Optional[Dict[str, Any]] = None,
    popen_fn: Optional[Callable[..., Any]] = None,
) -> Dict[str, Any]:
    """
    Spawn a visible, non-blocking terminal window to complete interactive CLI sign-in
    (`copilot login`, `gemini -e none`, `codex login`, `claude auth login`, or `_meta.terminal-auth`).
    Deduplicates active login consoles per `host_id` and never blocks the OSC server loop.
    """
    method_id = str((method or {}).get("id") or "terminal_login").strip() or "terminal_login"

    # Guard against accidental duplicate sign-in consoles for the same provider
    if is_login_terminal_active(host.host_id):
        return {
            "provider_id": host.host_id,
            "method_id": method_id,
            "status": "launched_terminal",
            "message": f"Sign-in terminal is already open for {host.display_name}. Complete sign-in there, then click Test.",
        }

    cmd_name = str((method or {}).get("command") or "").strip()
    raw_args = (method or {}).get("args")
    args = [str(a) for a in raw_args if str(a).strip()] if isinstance(raw_args, list) else []

    if not cmd_name:
        cmd_name, args = default_terminal_login_command(host)
    elif Path(_unquote_token(cmd_name)).stem.lower() == "gemini" and "-e" not in args and "--extensions" not in args:
        args = ["-e", "none", *args]

    resolved_exe: Optional[str] = None
    if cmd_name:
        resolved_exe = _resolve_executable_path(cmd_name)

    if not resolved_exe:
        return {
            "provider_id": host.host_id,
            "method_id": method_id,
            "status": "error",
            "message": f"CLI '{cmd_name or host.command}' not found on PATH. {host.auth_hint}".strip(),
        }

    env = _build_subprocess_env(host)
    spawn = popen_fn or subprocess.Popen

    try:
        if os.name == "nt":
            creationflags = int(getattr(subprocess, "CREATE_NEW_CONSOLE", 0x00000010))
            if resolved_exe.lower().endswith((".cmd", ".bat")):
                launch_vec = ["cmd.exe", "/k", resolved_exe, *args]
            else:
                launch_vec = [resolved_exe, *args]
            proc = spawn(
                launch_vec,
                env=env,
                creationflags=creationflags,
            )
        else:
            proc = spawn([resolved_exe, *args], env=env)
    except OSError as exc:
        return {
            "provider_id": host.host_id,
            "method_id": method_id,
            "status": "error",
            "message": f"Failed to launch terminal login for {host.display_name}: {exc}",
        }

    if proc is not None:
        with _ACTIVE_LOGIN_PROCS_LOCK:
            _ACTIVE_LOGIN_PROCS[host.host_id] = proc

    pretty_cmd = " ".join([Path(resolved_exe).name, *args]).strip()
    return {
        "provider_id": host.host_id,
        "method_id": method_id,
        "status": "launched_terminal",
        "message": f"Opened terminal window for {host.display_name} login (`{pretty_cmd}`). Complete sign-in there, then click Test.",
    }


def _looks_like_version_error(err_obj: Any, err_msg: str) -> bool:
    code = err_obj.get("code") if isinstance(err_obj, dict) else None
    low = str(err_msg or "").lower()
    if any(k in low for k in ("protocolversion", "protocol version", "unsupported version", "version 2", "version mismatch")):
        return True
    if code == -32602 and "version" in low:
        return True
    return False


def _looks_like_unknown_arg_error(
    stderr_lines: List[str],
    error_message: str = "",
    stdout_lines: Optional[List[str]] = None,
) -> bool:
    """Detect CLI unknown/unrecognized flag errors for version-tolerant ACP fallback."""
    combined = " ".join([*stderr_lines, *(stdout_lines or []), error_message]).lower()
    if not combined.strip():
        return False
    return any(
        needle in combined
        for needle in (
            "unknown argument",
            "unknown option",
            "unrecognized",
            "invalid option",
            "unexpected argument",
            "flag provided but not defined",
            "not a valid option",
            "is not recognized",
        )
    )


class AcpStdioSession:
    """Single-turn or reusable ACP stdio JSON-RPC 2.0 session controller."""

    def __init__(
        self,
        host: AcpHostConfig,
        cwd: Optional[str] = None,
        permission_evaluator: Optional[PermissionEvaluator] = None,
    ) -> None:
        self._host = host
        self._cwd = cwd or os.getcwd()
        self._permission_evaluator = permission_evaluator
        self._proc: Optional[subprocess.Popen[str]] = None
        self._stdout_queue: "queue.Queue[Optional[str]]" = queue.Queue()
        self._stderr_lines: List[str] = []
        self._non_json_stdout_lines: List[str] = []
        self._next_id = 1
        self._session_id: str = ""
        self._cancelled = threading.Event()
        self._lock = threading.Lock()
        self._stdin_lock = threading.Lock()
        self._seq = 0

    def cancel(self) -> None:
        """Cooperatively cancel an in-flight ACP turn and terminate process if needed."""
        self._cancelled.set()
        with self._lock:
            proc = self._proc
            sid = self._session_id
        if proc is not None and proc.poll() is None:
            if sid:
                try:
                    self._send_json({
                        "jsonrpc": "2.0",
                        "method": "session/cancel",
                        "params": {"sessionId": sid},
                    })
                except Exception:
                    pass
            try:
                proc.terminate()
            except Exception:
                pass

    def run_prompt(
        self,
        prompt_text: str,
        request_id: str,
        thread_id: str = "default",
        agency_mode: AgencyMode = AgencyMode.ONE_CLICK,
        on_chunk: Optional[StreamCallback] = None,
        timeout_seconds: Optional[float] = None,
        preferred_thought_level: Optional[str] = None,
    ) -> AcpTurnOutcome:
        """Spawn ACP process, perform handshake, stream prompt turn, and clean up."""
        cmd = resolve_acp_command(self._host)
        if not cmd:
            return AcpTurnOutcome(
                success=False,
                status="auth_required",
                error_message=f"ACP CLI '{self._host.command}' not found on PATH. {self._host.auth_hint}",
            )

        t0 = time.monotonic()
        timeout = float(timeout_seconds or self._host.timeout_seconds or 90.0)
        deadline = t0 + timeout

        outcome = self._run_prompt_once(
            cmd=cmd,
            prompt_text=prompt_text,
            request_id=request_id,
            thread_id=thread_id,
            agency_mode=agency_mode,
            on_chunk=on_chunk,
            t0=t0,
            deadline=deadline,
            preferred_thought_level=preferred_thought_level,
        )

        # Version-tolerant CLI flag fallback (e.g., Gemini CLI `--acp -e none` -> `--acp` -> `--experimental-acp`)
        for alt_cmd in _alternate_acp_flag_commands(cmd):
            if (
                outcome.success
                or outcome.status != "error"
                or self._cancelled.is_set()
                or self._session_id
                or not _looks_like_unknown_arg_error(
                    self._stderr_lines,
                    outcome.error_message,
                    self._non_json_stdout_lines,
                )
                or time.monotonic() >= deadline - 1.0
            ):
                break
            outcome = self._run_prompt_once(
                cmd=alt_cmd,
                prompt_text=prompt_text,
                request_id=request_id,
                thread_id=thread_id,
                agency_mode=agency_mode,
                on_chunk=on_chunk,
                t0=time.monotonic(),
                deadline=deadline,
                preferred_thought_level=preferred_thought_level,
            )

        return outcome

    def probe(self, timeout_seconds: float = 15.0) -> Dict[str, Any]:
        """
        Probe this ACP CLI host:
          1. Resolve CLI binary on PATH
          2. Run `initialize` (with v2 -> v1 negotiation & `--experimental-acp` <-> `--acp` fallback)
          3. Extract `agentInfo` and normalized `auth_methods`
          4. Test `session/new` to confirm authenticated `"ready"` vs `"auth_required"`
        """
        t0 = time.monotonic()
        if not self._host.enabled:
            return {
                "provider_id": self._host.host_id,
                "driver_kind": "acp_stdio",
                "available": False,
                "auth_status": "disabled",
                "status_detail": "Disabled in Agent Settings",
                "model_id": "",
                "auth_methods": [],
                "latency_ms": 0,
            }

        cmd = resolve_acp_command(self._host)
        if not cmd:
            return {
                "provider_id": self._host.host_id,
                "driver_kind": "acp_stdio",
                "available": False,
                "auth_status": "not_installed",
                "status_detail": f"Not installed - {self._host.auth_hint or self._host.command}",
                "model_id": "",
                "auth_methods": [],
                "latency_ms": int((time.monotonic() - t0) * 1000),
            }

        deadline = t0 + max(5.0, min(float(timeout_seconds), MAX_INIT_TIMEOUT_SECONDS))
        res = self._probe_once(cmd, t0=t0, deadline=deadline)
        for alt_cmd in _alternate_acp_flag_commands(cmd):
            if (
                res["auth_status"] != "error"
                or not _looks_like_unknown_arg_error(
                    self._stderr_lines,
                    res.get("status_detail", ""),
                    self._non_json_stdout_lines,
                )
                or time.monotonic() >= deadline - 1.0
            ):
                break
            res = self._probe_once(alt_cmd, t0=time.monotonic(), deadline=deadline)
        return res

    def _probe_once(self, cmd: List[str], t0: float, deadline: float) -> Dict[str, Any]:
        self._stdout_queue = queue.Queue()
        self._stderr_lines = []
        self._non_json_stdout_lines = []
        self._session_id = ""
        self._next_id = 1

        try:
            self._spawn_process(cmd)
        except OSError as exc:
            return {
                "provider_id": self._host.host_id,
                "driver_kind": "acp_stdio",
                "available": False,
                "auth_status": "error",
                "status_detail": f"Unable to launch '{self._host.display_name}': {exc}",
                "model_id": "",
                "auth_methods": [default_terminal_auth_method(self._host)],
                "latency_ms": int((time.monotonic() - t0) * 1000),
            }

        reader_out = threading.Thread(target=self._read_stdout_loop, daemon=True)
        reader_err = threading.Thread(target=self._read_stderr_loop, daemon=True)
        reader_out.start()
        reader_err.start()

        reply_parts: List[str] = []
        thought_parts: List[str] = []
        tool_map: Dict[str, ToolActivityEvent] = {}
        tool_order: List[str] = []
        usage_accum: Dict[str, Any] = {}

        def _drain_stderr() -> None:
            proc = self._proc
            if proc is not None and proc.poll() is None:
                try:
                    proc.wait(timeout=0.2)
                except Exception:
                    pass
            reader_err.join(timeout=0.4)

        try:
            init_resp, negotiated_ver, agent_name, auth_methods, init_err = self._initialize_handshake(
                deadline=deadline,
                request_id="probe",
                thread_id="probe",
                agency_mode=AgencyMode.ASK,
                on_chunk=None,
                reply_parts=reply_parts,
                thought_parts=thought_parts,
                tool_map=tool_map,
                tool_order=tool_order,
                usage_accum=usage_accum,
                drain_stderr=_drain_stderr,
            )
            if init_resp is None or init_err is not None:
                msg = init_err or "Timed out during ACP initialize handshake."
                stderr_hint = _extract_actionable_stderr(self._stderr_lines)
                if stderr_hint and stderr_hint not in msg:
                    msg = f"{msg} ({stderr_hint})"
                is_auth = self._looks_like_auth_error(msg) and not self._looks_like_non_auth_runtime_error(msg)
                return {
                    "provider_id": self._host.host_id,
                    "driver_kind": "acp_stdio",
                    "available": False,
                    "auth_status": "auth_required" if is_auth else "error",
                    "status_detail": msg[:220],
                    "model_id": agent_name,
                    "auth_methods": auth_methods or ([default_terminal_auth_method(self._host)] if is_auth else []),
                    "latency_ms": int((time.monotonic() - t0) * 1000),
                }

            # Verify session readiness via session/new
            sess_req = self._next_req_id()
            try:
                self._send_json({
                    "jsonrpc": "2.0",
                    "id": sess_req,
                    "method": "session/new",
                    "params": {"cwd": self._cwd, "mcpServers": []},
                })
            except (OSError, RuntimeError) as exc:
                _drain_stderr()
                return {
                    "provider_id": self._host.host_id,
                    "driver_kind": "acp_stdio",
                    "available": False,
                    "auth_status": "error",
                    "status_detail": f"ACP process exited during session/new: {exc}",
                    "model_id": agent_name,
                    "auth_methods": auth_methods,
                    "latency_ms": int((time.monotonic() - t0) * 1000),
                }

            sess_resp = self._wait_for_response(
                target_id=sess_req,
                deadline=min(deadline, time.monotonic() + MAX_SESSION_NEW_TIMEOUT_SECONDS),
                request_id="probe",
                thread_id="probe",
                agency_mode=AgencyMode.ASK,
                on_chunk=None,
                reply_parts=reply_parts,
                thought_parts=thought_parts,
                tool_map=tool_map,
                tool_order=tool_order,
                usage_accum=usage_accum,
            )
            latency_ms = int((time.monotonic() - t0) * 1000)
            if sess_resp is None:
                _drain_stderr()
                stderr_hint = _extract_actionable_stderr(self._stderr_lines)
                hint = f" ({stderr_hint})" if stderr_hint else ""
                return {
                    "provider_id": self._host.host_id,
                    "driver_kind": "acp_stdio",
                    "available": False,
                    "auth_status": "error",
                    "status_detail": f"Timed out during ACP session/new{hint}",
                    "model_id": agent_name,
                    "auth_methods": auth_methods,
                    "latency_ms": latency_ms,
                }
            if "error" in sess_resp:
                err_obj = sess_resp["error"]
                err_msg = _augment_acp_error_diagnostic(
                    self._host,
                    err_obj,
                    self._extract_error_message(err_obj),
                    self._stderr_lines,
                )
                is_runtime_err = self._looks_like_non_auth_runtime_error(err_msg) or (
                    isinstance(err_obj, dict) and err_obj.get("code") == -32603
                )
                is_auth = (self._looks_like_auth_error(err_msg) or bool(auth_methods)) and not is_runtime_err
                return {
                    "provider_id": self._host.host_id,
                    "driver_kind": "acp_stdio",
                    "available": False,
                    "auth_status": "auth_required" if is_auth else "error",
                    "status_detail": err_msg[:260],
                    "model_id": agent_name,
                    "auth_methods": auth_methods or ([default_terminal_auth_method(self._host)] if is_auth else []),
                    "latency_ms": latency_ms,
                }

            sess_result = sess_resp.get("result") or {}
            sess_meta = _extract_session_metadata(sess_result) if isinstance(sess_result, dict) else {}
            discovered_model = str(sess_meta.get("model_id") or agent_name)
            return {
                "provider_id": self._host.host_id,
                "driver_kind": "acp_stdio",
                "available": True,
                "auth_status": "ready",
                "status_detail": f"Connected ({discovered_model or Path(cmd[0]).name}, ACP v{negotiated_ver})",
                "model_id": discovered_model,
                "auth_methods": auth_methods,
                "latency_ms": latency_ms,
            }
        finally:
            self._cleanup_process()

    def authenticate(self, method_id: str, timeout_seconds: float = 30.0) -> Dict[str, Any]:
        """Run the ACP `authenticate` JSON-RPC method for agent-driven auth methods."""
        cmd = resolve_acp_command(self._host)
        if not cmd:
            return {
                "provider_id": self._host.host_id,
                "method_id": method_id,
                "status": "error",
                "message": f"CLI '{self._host.command}' not found on PATH. {self._host.auth_hint}".strip(),
            }

        deadline = time.monotonic() + max(5.0, min(float(timeout_seconds), MAX_INIT_TIMEOUT_SECONDS))
        res = self._authenticate_once(cmd, method_id=method_id, deadline=deadline)
        for alt_cmd in _alternate_acp_flag_commands(cmd):
            if (
                res["status"] != "error"
                or not _looks_like_unknown_arg_error(
                    self._stderr_lines,
                    res.get("message", ""),
                    self._non_json_stdout_lines,
                )
                or time.monotonic() >= deadline - 1.0
            ):
                break
            res = self._authenticate_once(alt_cmd, method_id=method_id, deadline=deadline)
        return res

    def _authenticate_once(self, cmd: List[str], method_id: str, deadline: float) -> Dict[str, Any]:
        self._stdout_queue = queue.Queue()
        self._stderr_lines = []
        self._non_json_stdout_lines = []
        self._session_id = ""
        self._next_id = 1

        try:
            self._spawn_process(cmd)
        except OSError as exc:
            return {
                "provider_id": self._host.host_id,
                "method_id": method_id,
                "status": "error",
                "message": f"Unable to launch '{self._host.display_name}': {exc}",
            }

        reader_out = threading.Thread(target=self._read_stdout_loop, daemon=True)
        reader_err = threading.Thread(target=self._read_stderr_loop, daemon=True)
        reader_out.start()
        reader_err.start()

        reply_parts: List[str] = []
        thought_parts: List[str] = []
        tool_map: Dict[str, ToolActivityEvent] = {}
        tool_order: List[str] = []
        usage_accum: Dict[str, Any] = {}

        def _drain_stderr() -> None:
            proc = self._proc
            if proc is not None and proc.poll() is None:
                try:
                    proc.wait(timeout=0.2)
                except Exception:
                    pass
            reader_err.join(timeout=0.4)

        try:
            init_resp, _, _, _, init_err = self._initialize_handshake(
                deadline=deadline,
                request_id="auth",
                thread_id="auth",
                agency_mode=AgencyMode.ASK,
                on_chunk=None,
                reply_parts=reply_parts,
                thought_parts=thought_parts,
                tool_map=tool_map,
                tool_order=tool_order,
                usage_accum=usage_accum,
                drain_stderr=_drain_stderr,
            )
            if init_resp is None or init_err is not None:
                return {
                    "provider_id": self._host.host_id,
                    "method_id": method_id,
                    "status": "error",
                    "message": init_err or "ACP initialize failed before authenticate.",
                }

            auth_id = self._next_req_id()
            try:
                self._send_json({
                    "jsonrpc": "2.0",
                    "id": auth_id,
                    "method": "authenticate",
                    "params": {"methodId": method_id},
                })
            except (OSError, RuntimeError) as exc:
                _drain_stderr()
                return {
                    "provider_id": self._host.host_id,
                    "method_id": method_id,
                    "status": "error",
                    "message": f"ACP process exited during authenticate: {exc}",
                }

            auth_resp = self._wait_for_response(
                target_id=auth_id,
                deadline=deadline,
                request_id="auth",
                thread_id="auth",
                agency_mode=AgencyMode.ASK,
                on_chunk=None,
                reply_parts=reply_parts,
                thought_parts=thought_parts,
                tool_map=tool_map,
                tool_order=tool_order,
                usage_accum=usage_accum,
            )
            if auth_resp is None:
                _drain_stderr()
                return {
                    "provider_id": self._host.host_id,
                    "method_id": method_id,
                    "status": "error",
                    "message": "Timed out waiting for ACP authenticate response.",
                }
            if "error" in auth_resp:
                err_msg = self._extract_error_message(auth_resp["error"])
                return {
                    "provider_id": self._host.host_id,
                    "method_id": method_id,
                    "status": "error",
                    "message": err_msg[:220],
                }
            return {
                "provider_id": self._host.host_id,
                "method_id": method_id,
                "status": "authenticated",
                "message": f"Authenticated {self._host.display_name} via '{method_id}'.",
            }
        finally:
            self._cleanup_process()

    def _spawn_process(self, cmd: List[str]) -> None:
        creationflags = 0
        if os.name == "nt" and hasattr(subprocess, "CREATE_NO_WINDOW"):
            creationflags = int(getattr(subprocess, "CREATE_NO_WINDOW"))
        proc_env = _build_subprocess_env(self._host)
        self._proc = subprocess.Popen(
            cmd,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            cwd=self._cwd,
            env=proc_env,
            text=True,
            encoding="utf-8",
            errors="replace",
            bufsize=1,
            creationflags=creationflags,
        )

    def _initialize_handshake(
        self,
        deadline: float,
        request_id: str,
        thread_id: str,
        agency_mode: AgencyMode,
        on_chunk: Optional[StreamCallback],
        reply_parts: List[str],
        thought_parts: List[str],
        tool_map: Dict[str, ToolActivityEvent],
        tool_order: List[str],
        usage_accum: Dict[str, Any],
        drain_stderr: Callable[[], None],
    ) -> Tuple[Optional[Dict[str, Any]], int, str, List[Dict[str, Any]], Optional[str]]:
        """
        Perform ACP `initialize` with v2 -> v1 version negotiation.
        Returns `(init_resp_or_None, negotiated_version, agent_name, normalized_auth_methods, error_message_or_None)`.
        """
        for proto_ver in (2, 1):
            init_id = self._next_req_id()
            try:
                self._send_json({
                    "jsonrpc": "2.0",
                    "id": init_id,
                    "method": "initialize",
                    "params": {
                        "protocolVersion": proto_ver,
                        "clientCapabilities": {
                            "fs": {"readTextFile": False, "writeTextFile": False},
                            "terminal": False,
                        },
                        "clientInfo": {
                            "name": "apollo",
                            "title": "Apollo Workstation",
                            "version": "2.0.0",
                        },
                    },
                })
            except (OSError, RuntimeError) as exc:
                drain_stderr()
                return None, proto_ver, "", [], f"ACP process exited during initialize: {exc}"

            init_resp = self._wait_for_response(
                target_id=init_id,
                deadline=deadline,
                request_id=request_id,
                thread_id=thread_id,
                agency_mode=agency_mode,
                on_chunk=on_chunk,
                reply_parts=reply_parts,
                thought_parts=thought_parts,
                tool_map=tool_map,
                tool_order=tool_order,
                usage_accum=usage_accum,
            )
            if init_resp is None:
                drain_stderr()
                return None, proto_ver, "", [], "Timed out or cancelled during ACP initialize handshake."

            if "error" in init_resp:
                err_obj = init_resp["error"]
                err_msg = self._extract_error_message(err_obj)
                if proto_ver == 2 and _looks_like_version_error(err_obj, err_msg):
                    # Negotiate cleanly down to ACP v1 on strict v1 servers
                    continue
                return init_resp, proto_ver, "", [], err_msg

            init_result = init_resp.get("result") or {}
            negotiated_ver = proto_ver
            agent_name = ""
            auth_methods: List[Dict[str, Any]] = []
            if isinstance(init_result, dict):
                try:
                    negotiated_ver = int(init_result.get("protocolVersion", proto_ver) or proto_ver)
                except (TypeError, ValueError):
                    negotiated_ver = proto_ver
                raw_auth = init_result.get("authMethods") or []
                if isinstance(raw_auth, list):
                    auth_methods = normalize_acp_auth_methods(raw_auth, host=self._host)
                agent_info = init_result.get("agentInfo")
                if isinstance(agent_info, dict) and agent_info.get("name"):
                    agent_name = str(agent_info.get("name"))
            return init_resp, negotiated_ver, agent_name, auth_methods, None

        return None, 1, "", [], "ACP initialize version negotiation failed."

    def _run_prompt_once(
        self,
        cmd: List[str],
        prompt_text: str,
        request_id: str,
        thread_id: str,
        agency_mode: AgencyMode,
        on_chunk: Optional[StreamCallback],
        t0: float,
        deadline: float,
        preferred_thought_level: Optional[str] = None,
    ) -> AcpTurnOutcome:
        """Execute a single ACP stdio subprocess attempt for *cmd*."""
        self._stdout_queue = queue.Queue()
        self._stderr_lines = []
        self._non_json_stdout_lines = []
        self._session_id = ""
        self._next_id = 1
        init_timeout = max(5.0, float(getattr(self._host, "init_timeout_seconds", 45.0) or 45.0))

        try:
            self._spawn_process(cmd)
        except OSError as exc:
            return AcpTurnOutcome(
                success=False,
                status="auth_required",
                error_message=f"Unable to launch ACP host '{self._host.display_name}': {exc}",
            )

        reader_out = threading.Thread(target=self._read_stdout_loop, daemon=True)
        reader_err = threading.Thread(target=self._read_stderr_loop, daemon=True)
        reader_out.start()
        reader_err.start()

        reply_parts: List[str] = []
        thought_parts: List[str] = []
        tool_map: Dict[str, ToolActivityEvent] = {}
        tool_order: List[str] = []
        usage_accum: Dict[str, Any] = {}
        model_id = ""
        auth_methods: List[Dict[str, Any]] = []

        def _drain_stderr_briefly() -> None:
            proc = self._proc
            if proc is not None and proc.poll() is None:
                try:
                    proc.wait(timeout=0.25)
                except Exception:
                    pass
            reader_err.join(timeout=0.5)

        try:
            # 1. initialize (ACP v2 -> v1 version negotiation, strictly bounded <= 25s)
            init_resp, _negotiated_ver, agent_name, auth_methods, init_err = self._initialize_handshake(
                deadline=min(deadline, time.monotonic() + min(init_timeout, MAX_INIT_TIMEOUT_SECONDS)),
                request_id=request_id,
                thread_id=thread_id,
                agency_mode=agency_mode,
                on_chunk=on_chunk,
                reply_parts=reply_parts,
                thought_parts=thought_parts,
                tool_map=tool_map,
                tool_order=tool_order,
                usage_accum=usage_accum,
                drain_stderr=_drain_stderr_briefly,
            )
            if init_resp is None:
                return self._abort_outcome(
                    "cancelled" if self._cancelled.is_set() else "error",
                    init_err or "Timed out or cancelled during ACP initialize handshake.",
                )
            if init_err is not None:
                is_auth = self._looks_like_auth_error(init_err) and not self._looks_like_non_auth_runtime_error(init_err)
                status = "auth_required" if is_auth else "error"
                return AcpTurnOutcome(
                    success=False,
                    status=status,
                    error_message=init_err,
                    auth_methods=auth_methods,
                )
            if agent_name:
                model_id = agent_name

            # 2. session/new (strictly bounded <= 20s)
            sess_id_req = self._next_req_id()
            try:
                self._send_json({
                    "jsonrpc": "2.0",
                    "id": sess_id_req,
                    "method": "session/new",
                    "params": {
                        "cwd": self._cwd,
                        "mcpServers": [],
                    },
                })
            except (OSError, RuntimeError) as exc:
                _drain_stderr_briefly()
                return self._abort_outcome(
                    "cancelled" if self._cancelled.is_set() else "error",
                    f"ACP process exited during session/new: {exc}",
                )
            sess_resp = self._wait_for_response(
                target_id=sess_id_req,
                deadline=min(deadline, time.monotonic() + min(init_timeout, MAX_SESSION_NEW_TIMEOUT_SECONDS)),
                request_id=request_id,
                thread_id=thread_id,
                agency_mode=agency_mode,
                on_chunk=on_chunk,
                reply_parts=reply_parts,
                thought_parts=thought_parts,
                tool_map=tool_map,
                tool_order=tool_order,
                usage_accum=usage_accum,
            )
            if sess_resp is None:
                _drain_stderr_briefly()
                return self._abort_outcome("cancelled" if self._cancelled.is_set() else "error",
                                           "Timed out or cancelled during ACP session/new.")
            if "error" in sess_resp:
                err_obj = sess_resp["error"]
                err_msg = _augment_acp_error_diagnostic(
                    self._host,
                    err_obj,
                    self._extract_error_message(err_obj),
                    self._stderr_lines,
                )
                is_runtime_err = self._looks_like_non_auth_runtime_error(err_msg) or (
                    isinstance(err_obj, dict) and err_obj.get("code") == -32603
                )
                is_auth = (self._looks_like_auth_error(err_msg) or bool(auth_methods)) and not is_runtime_err
                status = "auth_required" if is_auth else "error"
                return AcpTurnOutcome(
                    success=False,
                    status=status,
                    error_message=err_msg,
                    auth_methods=auth_methods,
                )

            sess_result = sess_resp.get("result") or {}
            self._session_id = str(sess_result.get("sessionId", "")) if isinstance(sess_result, dict) else ""
            if not self._session_id:
                return AcpTurnOutcome(
                    success=False,
                    status="error",
                    error_message="ACP agent did not return a sessionId from session/new.",
                )

            # Parse `session/new` model & mode metadata and apply safe advertised options
            # (NEVER send unsupported `"yolo"` mode or legacy `session/set_model`)
            if isinstance(sess_result, dict):
                sess_meta = _extract_session_metadata(sess_result)
                if sess_meta.get("model_id"):
                    model_id = str(sess_meta["model_id"])

                target_mode = _choose_safe_acp_mode(agency_mode, list(sess_meta.get("mode_options") or []))
                current_mode = str(sess_meta.get("current_mode") or "")
                if target_mode and target_mode != current_mode and time.monotonic() < deadline - 2.0:
                    cfg_req_id = self._next_req_id()
                    try:
                        if sess_meta.get("mode_source") == "config_option":
                            self._send_json({
                                "jsonrpc": "2.0",
                                "id": cfg_req_id,
                                "method": "session/set_config_option",
                                "params": {
                                    "sessionId": self._session_id,
                                    "configId": str(sess_meta.get("mode_config_id") or "mode"),
                                    "value": target_mode,
                                },
                            })
                        elif sess_meta.get("mode_source") == "modes":
                            self._send_json({
                                "jsonrpc": "2.0",
                                "id": cfg_req_id,
                                "method": "session/set_mode",
                                "params": {
                                    "sessionId": self._session_id,
                                    "modeId": target_mode,
                                },
                            })
                        self._wait_for_response(
                            target_id=cfg_req_id,
                            deadline=min(deadline, time.monotonic() + 5.0),
                            request_id=request_id,
                            thread_id=thread_id,
                            agency_mode=agency_mode,
                            on_chunk=on_chunk,
                            reply_parts=reply_parts,
                            thought_parts=thought_parts,
                            tool_map=tool_map,
                            tool_order=tool_order,
                            usage_accum=usage_accum,
                        )
                    except (OSError, RuntimeError):
                        pass

                desired_model = str(getattr(self._host, "model_id", "") or "").strip()
                advertised_models = list(sess_meta.get("model_options") or [])
                if (
                    desired_model
                    and advertised_models
                    and desired_model in advertised_models
                    and desired_model != model_id
                    and time.monotonic() < deadline - 2.0
                ):
                    model_req_id = self._next_req_id()
                    try:
                        self._send_json({
                            "jsonrpc": "2.0",
                            "id": model_req_id,
                            "method": "session/set_config_option",
                            "params": {
                                "sessionId": self._session_id,
                                "configId": str(sess_meta.get("model_config_id") or "model"),
                                "value": desired_model,
                            },
                        })
                        m_resp = self._wait_for_response(
                            target_id=model_req_id,
                            deadline=min(deadline, time.monotonic() + 5.0),
                            request_id=request_id,
                            thread_id=thread_id,
                            agency_mode=agency_mode,
                            on_chunk=on_chunk,
                            reply_parts=reply_parts,
                            thought_parts=thought_parts,
                            tool_map=tool_map,
                            tool_order=tool_order,
                            usage_accum=usage_accum,
                        )
                        if m_resp is not None and "error" not in m_resp:
                            model_id = desired_model
                    except (OSError, RuntimeError):
                        pass

                desired_thought = str(preferred_thought_level or "").strip().lower()
                advertised_thoughts = [
                    str(v).strip() for v in (sess_meta.get("thought_level_options") or []) if str(v).strip()
                ]
                current_thought = str(sess_meta.get("current_thought_level") or "").strip().lower()
                thought_cfg_id = str(sess_meta.get("thought_level_config_id") or "").strip()
                if (
                    desired_thought
                    and thought_cfg_id
                    and desired_thought in [v.lower() for v in advertised_thoughts]
                    and desired_thought != current_thought
                    and time.monotonic() < deadline - 2.0
                ):
                    matched_thought = next(
                        (v for v in advertised_thoughts if v.lower() == desired_thought),
                        desired_thought,
                    )
                    thought_req_id = self._next_req_id()
                    try:
                        self._send_json({
                            "jsonrpc": "2.0",
                            "id": thought_req_id,
                            "method": "session/set_config_option",
                            "params": {
                                "sessionId": self._session_id,
                                "configId": thought_cfg_id,
                                "value": matched_thought,
                            },
                        })
                        self._wait_for_response(
                            target_id=thought_req_id,
                            deadline=min(deadline, time.monotonic() + 5.0),
                            request_id=request_id,
                            thread_id=thread_id,
                            agency_mode=agency_mode,
                            on_chunk=on_chunk,
                            reply_parts=reply_parts,
                            thought_parts=thought_parts,
                            tool_map=tool_map,
                            tool_order=tool_order,
                            usage_accum=usage_accum,
                        )
                    except (OSError, RuntimeError):
                        pass

            # 3. session/prompt (bounded by MAX_PROMPT_TIMEOUT_SECONDS = 120s)
            prompt_id = self._next_req_id()
            self._send_json({
                "jsonrpc": "2.0",
                "id": prompt_id,
                "method": "session/prompt",
                "params": {
                    "sessionId": self._session_id,
                    "prompt": [{"type": "text", "text": prompt_text}],
                },
            })

            prompt_resp = self._wait_for_response(
                target_id=prompt_id,
                deadline=min(deadline, time.monotonic() + MAX_PROMPT_TIMEOUT_SECONDS),
                request_id=request_id,
                thread_id=thread_id,
                agency_mode=agency_mode,
                on_chunk=on_chunk,
                reply_parts=reply_parts,
                thought_parts=thought_parts,
                tool_map=tool_map,
                tool_order=tool_order,
                usage_accum=usage_accum,
            )
            if prompt_resp is None:
                return self._abort_outcome("cancelled" if self._cancelled.is_set() else "error",
                                           "Cancelled or timed out waiting for ACP session/prompt.")

            if "error" in prompt_resp:
                err_msg = self._extract_error_message(prompt_resp["error"])
                status = "auth_required" if self._looks_like_auth_error(err_msg) else "error"
                return AcpTurnOutcome(
                    success=False,
                    status=status,
                    reply_text="".join(reply_parts).strip(),
                    error_message=err_msg,
                    tool_activities=[tool_map[k] for k in tool_order],
                    auth_methods=auth_methods,
                )

            result_obj = prompt_resp.get("result") or {}
            stop_reason = ""
            if isinstance(result_obj, dict):
                stop_reason = str(result_obj.get("stopReason", result_obj.get("stop_reason", "end_turn")))
                if stop_reason.lower() in ("cancelled", "canceled") or self._cancelled.is_set():
                    return AcpTurnOutcome(
                        success=False,
                        status="cancelled",
                        reply_text="".join(reply_parts).strip(),
                        stop_reason=stop_reason or "cancelled",
                        tool_activities=[tool_map[k] for k in tool_order],
                    )
                if isinstance(result_obj.get("usage"), dict):
                    self._merge_usage(usage_accum, result_obj["usage"])
                if isinstance(result_obj.get("meta"), dict) and isinstance(result_obj["meta"].get("usage"), dict):
                    self._merge_usage(usage_accum, result_obj["meta"]["usage"])
                if result_obj.get("model"):
                    model_id = str(result_obj["model"])
                # Some agents also return direct text in result if no stream chunks were sent
                if not reply_parts and isinstance(result_obj.get("text"), str) and result_obj["text"].strip():
                    reply_parts.append(result_obj["text"])

            full_reply = "".join(reply_parts).strip()
            elapsed_ms = int((time.monotonic() - t0) * 1000)

            has_real_usage = bool(
                usage_accum.get("input_tokens")
                or usage_accum.get("output_tokens")
                or usage_accum.get("total_tokens")
            )
            fallback_model = sanitize_metric_identifier(Path(self._host.command).name, default=self._host.host_id)
            usage_rec = TokenUsageRecord(
                provider_id=self._host.host_id,
                acp_host_id=self._host.host_id,
                model_id=sanitize_metric_identifier(usage_accum.get("model_id") or model_id, default=fallback_model),
                input_tokens=int(usage_accum.get("input_tokens", 0)) if has_real_usage else estimate_token_count(prompt_text),
                output_tokens=int(usage_accum.get("output_tokens", 0)) if has_real_usage else estimate_token_count(full_reply),
                cached_tokens=int(usage_accum.get("cached_tokens", 0)),
                reasoning_tokens=int(usage_accum.get("reasoning_tokens", 0)),
                total_tokens=int(usage_accum.get("total_tokens", 0)),
                estimated_cost_usd=float(usage_accum.get("estimated_cost_usd", 0.0)),
                latency_ms=elapsed_ms,
                estimated=not has_real_usage,
            )

            if on_chunk is not None:
                on_chunk(StreamChunkEvent(
                    request_id=request_id,
                    thread_id=thread_id,
                    provider_id=self._host.host_id,
                    seq=self._next_seq(),
                    kind="usage",
                    usage=usage_rec,
                    done=False,
                ))
                on_chunk(StreamChunkEvent(
                    request_id=request_id,
                    thread_id=thread_id,
                    provider_id=self._host.host_id,
                    seq=self._next_seq(),
                    kind="done",
                    done=True,
                ))

            return AcpTurnOutcome(
                success=True,
                status="ok",
                reply_text=full_reply,
                thought_text="".join(thought_parts).strip(),
                stop_reason=stop_reason,
                model_id=usage_rec.model_id,
                tool_activities=[tool_map[k] for k in tool_order],
                usage=usage_rec,
                auth_methods=auth_methods,
            )

        finally:
            self._cleanup_process()

    # ------------------------------------------------------------------
    # Internal JSON-RPC transport helpers
    # ------------------------------------------------------------------
    def _next_req_id(self) -> int:
        val = self._next_id
        self._next_id += 1
        return val

    def _next_seq(self) -> int:
        self._seq += 1
        return self._seq

    def _send_json(self, obj: Dict[str, Any]) -> None:
        line = json.dumps(obj, ensure_ascii=False) + "\n"
        with self._stdin_lock:
            with self._lock:
                proc = self._proc
            if proc is None or proc.stdin is None or proc.stdin.closed:
                raise RuntimeError("ACP process stdin unavailable")
            proc.stdin.write(line)
            proc.stdin.flush()

    def _read_stdout_loop(self) -> None:
        proc = self._proc
        if proc is None or proc.stdout is None:
            self._stdout_queue.put(None)
            return
        try:
            for line in proc.stdout:
                self._stdout_queue.put(line)
        except Exception:
            pass
        finally:
            self._stdout_queue.put(None)

    def _read_stderr_loop(self) -> None:
        proc = self._proc
        if proc is None or proc.stderr is None:
            return
        try:
            for line in proc.stderr:
                if len(self._stderr_lines) < 40:
                    self._stderr_lines.append(line.strip())
        except Exception:
            pass

    def _wait_for_response(
        self,
        target_id: int,
        deadline: float,
        request_id: str,
        thread_id: str,
        agency_mode: AgencyMode,
        on_chunk: Optional[StreamCallback],
        reply_parts: List[str],
        thought_parts: List[str],
        tool_map: Dict[str, ToolActivityEvent],
        tool_order: List[str],
        usage_accum: Dict[str, Any],
    ) -> Optional[Dict[str, Any]]:
        while True:
            if self._cancelled.is_set():
                return None
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                return None
            try:
                raw_line = self._stdout_queue.get(timeout=min(0.2, remaining))
            except queue.Empty:
                # Exit immediately if the ACP subprocess died even if a grandchild holds stdout
                with self._lock:
                    proc = self._proc
                if proc is not None and proc.poll() is not None:
                    try:
                        raw_line = self._stdout_queue.get_nowait()
                    except queue.Empty:
                        return None
                else:
                    continue

            if raw_line is None:
                return None

            line = raw_line.strip()
            if not line:
                continue
            if not line.startswith("{"):
                if len(self._non_json_stdout_lines) < 20:
                    self._non_json_stdout_lines.append(line)
                continue

            try:
                msg = json.loads(line)
            except json.JSONDecodeError:
                continue
            if not isinstance(msg, dict):
                continue

            # Matching response for our request ID
            if "id" in msg and msg["id"] == target_id and ("result" in msg or "error" in msg):
                return msg

            # Agent-initiated JSON-RPC request (e.g. session/request_permission)
            if "id" in msg and "method" in msg:
                self._handle_agent_request(msg, agency_mode, tool_map, tool_order, request_id, thread_id, on_chunk)
                continue

            # Agent notification (e.g. session/update)
            if "method" in msg and "id" not in msg:
                self._handle_notification(
                    msg,
                    request_id=request_id,
                    thread_id=thread_id,
                    on_chunk=on_chunk,
                    reply_parts=reply_parts,
                    thought_parts=thought_parts,
                    tool_map=tool_map,
                    tool_order=tool_order,
                    usage_accum=usage_accum,
                )

    def _handle_notification(
        self,
        msg: Dict[str, Any],
        request_id: str,
        thread_id: str,
        on_chunk: Optional[StreamCallback],
        reply_parts: List[str],
        thought_parts: List[str],
        tool_map: Dict[str, ToolActivityEvent],
        tool_order: List[str],
        usage_accum: Dict[str, Any],
    ) -> None:
        method = str(msg.get("method", ""))
        if method != "session/update":
            return
        params = msg.get("params")
        if not isinstance(params, dict):
            return
        update = params.get("update")
        if not isinstance(update, dict):
            return

        kind = str(update.get("sessionUpdate") or update.get("type") or "").strip()

        if kind == "agent_message_chunk":
            delta = self._extract_text_delta(update)
            if delta:
                reply_parts.append(delta)
                if on_chunk is not None:
                    on_chunk(StreamChunkEvent(
                        request_id=request_id,
                        thread_id=thread_id,
                        provider_id=self._host.host_id,
                        seq=self._next_seq(),
                        kind="text",
                        delta=delta,
                        done=False,
                    ))
            return

        if kind == "agent_thought_chunk":
            delta = self._extract_text_delta(update)
            if delta:
                thought_parts.append(delta)
                if on_chunk is not None:
                    on_chunk(StreamChunkEvent(
                        request_id=request_id,
                        thread_id=thread_id,
                        provider_id=self._host.host_id,
                        seq=self._next_seq(),
                        kind="thought",
                        delta=delta,
                        done=False,
                    ))
            return

        if kind in ("tool_call", "tool_call_update"):
            call_id = str(update.get("toolCallId") or update.get("id") or f"call_{len(tool_order) + 1}")
            existing = tool_map.get(call_id)
            if existing is None:
                ev = ToolActivityEvent(
                    tool_call_id=call_id,
                    title=str(update.get("title") or update.get("name") or "Tool Call"),
                    name=str(update.get("name") or update.get("title") or "tool"),
                    kind=str(update.get("kind") or "tool"),
                    status=str(update.get("status") or ("running" if kind == "tool_call" else "completed")),
                    summary=str(update.get("summary") or update.get("output") or "")[:240],
                    elapsed_ms=int(update.get("elapsedMs", update.get("elapsed_ms", 0)) or 0),
                )
                tool_map[call_id] = ev
                tool_order.append(call_id)
            else:
                if update.get("title"):
                    existing.title = str(update["title"])
                if update.get("status"):
                    existing.status = str(update["status"])
                if update.get("summary") or update.get("output"):
                    existing.summary = str(update.get("summary") or update.get("output"))[:240]
                if update.get("elapsedMs") or update.get("elapsed_ms"):
                    existing.elapsed_ms = int(update.get("elapsedMs", update.get("elapsed_ms", existing.elapsed_ms)) or 0)
                ev = existing

            if on_chunk is not None:
                on_chunk(StreamChunkEvent(
                    request_id=request_id,
                    thread_id=thread_id,
                    provider_id=self._host.host_id,
                    seq=self._next_seq(),
                    kind="tool_call" if kind == "tool_call" else "tool_update",
                    tool_activity=ev,
                    done=False,
                ))
            return

        if kind in ("usage", "usage_update"):
            self._merge_usage(usage_accum, update)

    def _handle_agent_request(
        self,
        msg: Dict[str, Any],
        agency_mode: AgencyMode,
        tool_map: Dict[str, ToolActivityEvent],
        tool_order: List[str],
        request_id: str,
        thread_id: str,
        on_chunk: Optional[StreamCallback],
    ) -> None:
        req_id = msg.get("id")
        method = str(msg.get("method", ""))
        raw_params = msg.get("params")
        params: Dict[str, Any] = raw_params if isinstance(raw_params, dict) else {}

        if method == "session/request_permission":
            raw_tool_call = params.get("toolCall")
            tool_call: Dict[str, Any] = raw_tool_call if isinstance(raw_tool_call, dict) else {}
            tool_name = str(tool_call.get("name") or tool_call.get("title") or "tool")
            tool_kind = str(tool_call.get("kind") or "tool")
            raw_options = params.get("options")
            options: List[Any] = raw_options if isinstance(raw_options, list) else []

            decision = "ask"
            if self._permission_evaluator is not None:
                decision = self._permission_evaluator(tool_name, tool_kind)
            elif agency_mode == AgencyMode.AUTO:
                decision = "allow"
            elif agency_mode == AgencyMode.ONE_CLICK and tool_kind in ("read", "search", "analyze"):
                decision = "allow"
            else:
                decision = "deny"

            allow_opt_id = None
            reject_opt_id = None
            for opt in options:
                if not isinstance(opt, dict):
                    continue
                opt_kind = str(opt.get("kind", "")).lower()
                opt_id = str(opt.get("optionId", opt.get("id", "")))
                if not opt_id:
                    continue
                if "allow" in opt_kind and allow_opt_id is None:
                    allow_opt_id = opt_id
                if ("reject" in opt_kind or "deny" in opt_kind) and reject_opt_id is None:
                    reject_opt_id = opt_id

            if decision == "allow":
                outcome: Dict[str, Any] = {
                    "outcome": "selected",
                    "optionId": allow_opt_id or "allow_once",
                }
            else:
                outcome = (
                    {"outcome": "selected", "optionId": reject_opt_id}
                    if reject_opt_id
                    else {"outcome": "cancelled"}
                )

            call_id = str(tool_call.get("toolCallId") or f"perm_{len(tool_order) + 1}")
            ev = ToolActivityEvent(
                tool_call_id=call_id,
                title=f"Permission: {tool_name}",
                name=tool_name,
                kind=tool_kind,
                status="completed" if decision == "allow" else "denied",
                summary=f"Policy={decision} (agency={agency_mode.value})",
            )
            tool_map[call_id] = ev
            if call_id not in tool_order:
                tool_order.append(call_id)
            if on_chunk is not None:
                on_chunk(StreamChunkEvent(
                    request_id=request_id,
                    thread_id=thread_id,
                    provider_id=self._host.host_id,
                    seq=self._next_seq(),
                    kind="tool_update",
                    tool_activity=ev,
                    done=False,
                ))

            try:
                self._send_json({"jsonrpc": "2.0", "id": req_id, "result": {"outcome": outcome}})
            except Exception:
                pass
            return

        # Unsupported client-side method: return JSON-RPC Method Not Found cleanly
        try:
            self._send_json({
                "jsonrpc": "2.0",
                "id": req_id,
                "error": {"code": -32601, "message": f"Method not supported by Apollo ACP client: {method}"},
            })
        except Exception:
            pass

    def _cleanup_process(self) -> None:
        with self._stdin_lock:
            with self._lock:
                proc = self._proc
                self._proc = None
            if proc is None:
                return
            try:
                if proc.stdin is not None and not proc.stdin.closed:
                    proc.stdin.close()
            except Exception:
                pass
        if proc.poll() is None:
            try:
                proc.terminate()
                proc.wait(timeout=1.5)
            except Exception:
                try:
                    if os.name == "nt":
                        creationflags = int(getattr(subprocess, "CREATE_NO_WINDOW", 0))
                        subprocess.run(
                            ["taskkill", "/F", "/T", "/PID", str(proc.pid)],
                            stdout=subprocess.DEVNULL,
                            stderr=subprocess.DEVNULL,
                            timeout=3.0,
                            creationflags=creationflags,
                            check=False,
                        )
                    else:
                        proc.kill()
                except Exception:
                    try:
                        proc.kill()
                    except Exception:
                        pass
        try:
            if proc.stdout is not None:
                proc.stdout.close()
            if proc.stderr is not None:
                proc.stderr.close()
        except Exception:
            pass

    def _abort_outcome(self, status: str, reason: str) -> AcpTurnOutcome:
        stderr_hint = _extract_actionable_stderr(self._stderr_lines)
        hint = f" ({stderr_hint})" if (stderr_hint and stderr_hint not in reason) else ""
        full_msg = _augment_acp_error_diagnostic(self._host, None, f"{reason}{hint}", self._stderr_lines)
        eff_status = status
        if status == "error" and self._looks_like_auth_error(full_msg) and not self._looks_like_non_auth_runtime_error(full_msg):
            eff_status = "auth_required"
        return AcpTurnOutcome(
            success=False,
            status=eff_status,
            error_message=full_msg,
        )

    @staticmethod
    def _extract_text_delta(update: Dict[str, Any]) -> str:
        content = update.get("content")
        if isinstance(content, dict) and isinstance(content.get("text"), str):
            return content["text"]
        if isinstance(content, list):
            parts = [str(c.get("text", "")) for c in content if isinstance(c, dict) and c.get("type") == "text"]
            return "".join(parts)
        if isinstance(update.get("text"), str):
            return update["text"]
        if isinstance(update.get("delta"), str):
            return update["delta"]
        return ""

    @staticmethod
    def _merge_usage(target: Dict[str, Any], src: Dict[str, Any]) -> None:
        nested = src.get("usage")
        data = nested if isinstance(nested, dict) else src
        key_map = {
            "input_tokens": ("input_tokens", "inputTokens", "prompt_tokens", "promptTokens"),
            "output_tokens": ("output_tokens", "outputTokens", "completion_tokens", "completionTokens"),
            "cached_tokens": ("cached_tokens", "cachedTokens", "cache_read_input_tokens"),
            "reasoning_tokens": ("reasoning_tokens", "reasoningTokens", "thought_tokens"),
            "total_tokens": ("total_tokens", "totalTokens"),
        }
        for dst_k, aliases in key_map.items():
            for alias in aliases:
                if alias in data and data[alias] is not None:
                    try:
                        target[dst_k] = int(data[alias])
                    except (TypeError, ValueError):
                        pass
                    break
        for cost_k in ("estimated_cost_usd", "cost_usd", "costUsd"):
            if cost_k in data and data[cost_k] is not None:
                try:
                    target["estimated_cost_usd"] = float(data[cost_k])
                except (TypeError, ValueError):
                    pass
                break
        if data.get("model") or data.get("modelId"):
            target["model_id"] = str(data.get("model") or data.get("modelId"))

    @staticmethod
    def _extract_error_message(err: Any) -> str:
        if isinstance(err, dict):
            return str(err.get("message") or err.get("error") or json.dumps(err))
        return str(err)

    @staticmethod
    def _looks_like_auth_error(message: str) -> bool:
        low = message.lower()
        return any(
            k in low
            for k in (
                "auth",
                "login",
                "sign in",
                "logged in",
                "unauthorized",
                "credential",
                "api key",
                "token",
                "oauth",
                "google_cloud_project",
                "no longer supported",
            )
        )

    @staticmethod
    def _looks_like_non_auth_runtime_error(message: str) -> bool:
        low = message.lower()
        return any(
            k in low
            for k in (
                "resource has been exhausted",
                "rate limit",
                "too many requests",
                "quota exceeded",
                "mcp error",
                "timed out",
                "internal agent crash",
                "error_already_exists",
                "econnreset",
                "dangling junctions",
            )
        )
