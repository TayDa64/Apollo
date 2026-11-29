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


def resolve_acp_command(host: AcpHostConfig) -> Optional[List[str]]:
    """
    Resolve an executable command vector for an ACP host config.
    Supports commands with inline args (e.g. "python -m my_acp_agent" or
    '"C:\\Program Files\\agent.exe" --acp') or explicit `command` + `args`,
    checking `shutil.which` or an existing file path.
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
        if os.path.exists(exe):
            return [exe, *rest]
        found = shutil.which(exe)
        if found:
            return [found, *rest]
    return None


def _alternate_acp_flag_command(cmd: List[str]) -> Optional[List[str]]:
    """Return a command vector with `--experimental-acp` <-> `--acp` swapped, or None."""
    if "--experimental-acp" in cmd:
        return ["--acp" if tok == "--experimental-acp" else tok for tok in cmd]
    if "--acp" in cmd:
        return ["--experimental-acp" if tok == "--acp" else tok for tok in cmd]
    return None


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
        )

        # Version-tolerant CLI flag fallback (e.g., Gemini CLI `--experimental-acp` <-> `--acp`)
        if (
            not outcome.success
            and outcome.status == "error"
            and not self._cancelled.is_set()
            and not self._session_id
            and _looks_like_unknown_arg_error(
                self._stderr_lines,
                outcome.error_message,
                self._non_json_stdout_lines,
            )
        ):
            alt_cmd = _alternate_acp_flag_command(cmd)
            if alt_cmd is not None and time.monotonic() < deadline - 1.0:
                outcome = self._run_prompt_once(
                    cmd=alt_cmd,
                    prompt_text=prompt_text,
                    request_id=request_id,
                    thread_id=thread_id,
                    agency_mode=agency_mode,
                    on_chunk=on_chunk,
                    t0=time.monotonic(),
                    deadline=deadline,
                )

        return outcome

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
    ) -> AcpTurnOutcome:
        """Execute a single ACP stdio subprocess attempt for *cmd*."""
        self._stdout_queue = queue.Queue()
        self._stderr_lines = []
        self._non_json_stdout_lines = []
        self._session_id = ""
        self._next_id = 1
        init_timeout = max(5.0, float(getattr(self._host, "init_timeout_seconds", 45.0) or 45.0))

        try:
            creationflags = 0
            if os.name == "nt" and hasattr(subprocess, "CREATE_NO_WINDOW"):
                creationflags = int(getattr(subprocess, "CREATE_NO_WINDOW"))
            self._proc = subprocess.Popen(
                cmd,
                stdin=subprocess.PIPE,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                cwd=self._cwd,
                text=True,
                encoding="utf-8",
                errors="replace",
                bufsize=1,
                creationflags=creationflags,
            )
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
            # 1. initialize
            init_id = self._next_req_id()
            try:
                self._send_json({
                    "jsonrpc": "2.0",
                    "id": init_id,
                    "method": "initialize",
                    "params": {
                        "protocolVersion": 1,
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
                _drain_stderr_briefly()
                return self._abort_outcome(
                    "cancelled" if self._cancelled.is_set() else "error",
                    f"ACP process exited during initialize: {exc}",
                )

            init_resp = self._wait_for_response(
                target_id=init_id,
                deadline=min(deadline, time.monotonic() + init_timeout),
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
                _drain_stderr_briefly()
                return self._abort_outcome("cancelled" if self._cancelled.is_set() else "error",
                                           "Timed out or cancelled during ACP initialize handshake.")
            if "error" in init_resp:
                err_msg = self._extract_error_message(init_resp["error"])
                status = "auth_required" if self._looks_like_auth_error(err_msg) else "error"
                return AcpTurnOutcome(success=False, status=status, error_message=err_msg)

            init_result = init_resp.get("result") or {}
            if isinstance(init_result, dict):
                raw_auth = init_result.get("authMethods") or []
                if isinstance(raw_auth, list):
                    auth_methods = [m for m in raw_auth if isinstance(m, dict)]
                agent_info = init_result.get("agentInfo")
                if isinstance(agent_info, dict) and agent_info.get("name"):
                    model_id = str(agent_info.get("name"))

            # 2. session/new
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
                deadline=min(deadline, time.monotonic() + init_timeout),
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
                err_msg = self._extract_error_message(sess_resp["error"])
                status = "auth_required" if self._looks_like_auth_error(err_msg) or bool(auth_methods) else "error"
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

            # 3. session/prompt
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
        stderr_hint = f" ({self._stderr_lines[-1]})" if self._stderr_lines else ""
        return AcpTurnOutcome(
            success=False,
            status=status,
            error_message=f"{reason}{stderr_hint}",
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
        return any(k in low for k in ("auth", "login", "sign in", "unauthorized", "credential", "api key", "token"))
