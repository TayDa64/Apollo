"""
JSON-RPC 2.0 Server Module

HTTP-based JSON-RPC server for Electron CLI ↔ Python communication.
Bridges the copilot-Liku-cli frontend to the music generation engine
using the standard JSON-RPC 2.0 protocol over HTTP POST.

Transport:
    HTTP POST on localhost (default port 8765).
    Uses only stdlib modules (http.server, json) — no external deps.

Quick Start:
    ```python
    from multimodal_gen.server import run_jsonrpc_server
    run_jsonrpc_server(port=8765, verbose=True)
    ```

Or standalone:
    ```bash
    python -m multimodal_gen.server --jsonrpc --port 8765
    ```
"""

from __future__ import annotations

from collections import OrderedDict
import hashlib
import json
import logging
import re
import signal
import socket
import sys
import threading
import time
import uuid
import dataclasses
from enum import Enum
from http.server import ThreadingHTTPServer, BaseHTTPRequestHandler
from pathlib import Path
from typing import Any, Callable, Dict, List, Optional, Tuple, cast

from .config import (
    ServerConfig,
    ErrorCode,
    SCHEMA_VERSION,
)
from .worker import (
    GenerationWorker,
    GenerationRequest,
    GenerationResult,
    TaskStatus,
    _reclaim_job_memory,
    build_genre_pack_catalog,
    strip_large_base64_blobs,
)

logger = logging.getLogger(__name__)

# Bounded in-memory cache defaults (Slice 22.4D)
DEFAULT_MAX_RETAINED_RESULTS = 64
DEFAULT_MAX_RETAINED_PROGRESS = 128
_TERMINAL_PROGRESS_STEPS = frozenset({"complete", "completed", "failed", "cancelled", "error"})
_HEAVY_AGENT_BRIDGE_METHODS = frozenset(
    {
        "tools/regenerate_section",
        "tools/orchestrate_vocal_overdub",
        "vocal/orchestrate_overdub",
        "rsi/export_distill_bundle",
    }
)

# ---------------------------------------------------------------------------
# JSON-RPC 2.0 error codes (spec-defined)
# ---------------------------------------------------------------------------

JSONRPC_PARSE_ERROR = -32700
JSONRPC_INVALID_REQUEST = -32600
JSONRPC_METHOD_NOT_FOUND = -32601
JSONRPC_INVALID_PARAMS = -32602
JSONRPC_INTERNAL_ERROR = -32603


# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------

def _jsonrpc_response(result: Any, req_id: Any) -> Dict[str, Any]:
    """Build a successful JSON-RPC 2.0 response envelope."""
    return {"jsonrpc": "2.0", "result": result, "id": req_id}


def _jsonrpc_error(
    code: int,
    message: str,
    req_id: Any = None,
    data: Any = None,
) -> Dict[str, Any]:
    """Build a JSON-RPC 2.0 error response envelope."""
    err: Dict[str, Any] = {"code": code, "message": message}
    if data is not None:
        err["data"] = data
    return {"jsonrpc": "2.0", "error": err, "id": req_id}


# ---------------------------------------------------------------------------
# HTTP Request Handler
# ---------------------------------------------------------------------------

class _JSONRPCRequestHandler(BaseHTTPRequestHandler):
    """Thin HTTP handler that delegates POST bodies to the RPC dispatcher."""

    # Silence default stderr logging from BaseHTTPRequestHandler
    def log_message(self, format: str, *args: Any) -> None:  # noqa: A002
        if getattr(self.server, "verbose", False):
            logger.debug(format, *args)

    # -- CORS preflight (Electron may send OPTIONS) -------------------------
    def do_OPTIONS(self) -> None:  # noqa: N802
        self.send_response(200)
        self._set_cors_headers()
        self.end_headers()

    # -- Main entry: POST ---------------------------------------------------
    def do_POST(self) -> None:  # noqa: N802
        content_length = int(self.headers.get("Content-Length", 0))
        if content_length == 0:
            self._write_json(_jsonrpc_error(
                JSONRPC_PARSE_ERROR,
                "Empty request body",
            ))
            return

        raw = self.rfile.read(content_length)

        try:
            body = json.loads(raw)
        except (json.JSONDecodeError, UnicodeDecodeError) as exc:
            self._write_json(_jsonrpc_error(
                JSONRPC_PARSE_ERROR,
                f"Parse error: {exc}",
            ))
            return
        finally:
            # Release raw HTTP body bytes immediately before RPC execution so
            # large payloads (e.g. stems/generate conditioning WAV base64) are
            # not duplicated in memory for the full request duration.
            raw = b""

        # Batch requests (array) are not supported — keep it simple.
        if not isinstance(body, dict):
            self._write_json(_jsonrpc_error(
                JSONRPC_INVALID_REQUEST,
                "Batch requests are not supported; send a single object.",
            ))
            return

        # Validate minimal JSON-RPC envelope
        if body.get("jsonrpc") != "2.0" or "method" not in body:
            self._write_json(_jsonrpc_error(
                JSONRPC_INVALID_REQUEST,
                "Missing 'jsonrpc': '2.0' or 'method' field.",
                req_id=body.get("id"),
            ))
            return

        method = body["method"]
        params = body.get("params", {})
        req_id = body.get("id")  # None → notification (no response expected)
        body = None  # Drop outer envelope dict before dispatch

        # Dispatch
        rpc_server: MusicGenJSONRPCServer = self.server.rpc_server  # type: ignore[attr-defined]
        try:
            response = rpc_server.dispatch(method, params, req_id)
        finally:
            params = None

        # JSON-RPC notifications (id is absent) get no response
        if req_id is None:
            self.send_response(204)
            self.end_headers()
            return

        self._write_json(response)

    # -- Health-check GET for browsers / monitoring -------------------------
    def do_GET(self) -> None:  # noqa: N802
        self._write_json({
            "jsonrpc": "2.0",
            "info": "MUSE JSON-RPC 2.0 server",
            "version": SCHEMA_VERSION,
            "hint": "Send a POST with a JSON-RPC 2.0 payload.",
        })

    # -- Helpers ------------------------------------------------------------
    def _write_json(self, obj: Dict[str, Any]) -> None:
        payload = json.dumps(obj, ensure_ascii=False, default=str).encode("utf-8")
        self.send_response(200)
        self._set_cors_headers()
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)

    def _set_cors_headers(self) -> None:
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Access-Control-Allow-Methods", "POST, GET, OPTIONS")
        self.send_header("Access-Control-Allow-Headers", "Content-Type")


class _ExclusiveThreadingHTTPServer(ThreadingHTTPServer):
    """ThreadingHTTPServer that prevents Windows SO_REUSEADDR port shadowing.

    On Windows, Python's ``HTTPServer`` sets ``allow_reuse_address = True``
    (``SO_REUSEADDR``), allowing a second process to bind the same ``host:port``
    while Windows silently routes traffic to the older stale listener.
    Disabling ``allow_reuse_address`` and setting ``SO_EXCLUSIVEADDRUSE`` on
    ``win32`` ensures port conflicts fail fast with ``OSError``.
    """

    allow_reuse_address = sys.platform != "win32"

    def server_bind(self) -> None:
        if sys.platform == "win32" and hasattr(socket, "SO_EXCLUSIVEADDRUSE"):
            self.socket.setsockopt(
                socket.SOL_SOCKET,
                socket.SO_EXCLUSIVEADDRUSE,
                1,
            )
        super().server_bind()


# ---------------------------------------------------------------------------
# Main JSON-RPC Server
# ---------------------------------------------------------------------------

class MusicGenJSONRPCServer:
    """
    JSON-RPC 2.0 server for the Multimodal AI Music Generator.

    Handles HTTP POST requests containing JSON-RPC calls from the
    Electron-based copilot-Liku-cli frontend.  Reuses the same
    ``GenerationWorker`` as the OSC server for actual music generation.

    Example:
        ```python
        server = MusicGenJSONRPCServer(port=8765)
        server.start()  # Blocking — runs until shutdown
        ```

    Or non-blocking:
        ```python
        server = MusicGenJSONRPCServer()
        server.start_async()
        # ... do other work ...
        server.stop()
        ```
    """

    def __init__(
        self,
        config: Optional[ServerConfig] = None,
        host: str = "127.0.0.1",
        port: int = 8765,
        worker: Optional[GenerationWorker] = None,
        agent_bridge: Optional[Any] = None,
        instrument_catalog: Optional[Any] = None,
        neural_stem_provider: Optional[Any] = None,
        stem_config_path: Optional[Any] = None,
        stem_server_manager: Optional[Any] = None,
        max_retained_results: int = DEFAULT_MAX_RETAINED_RESULTS,
        max_retained_progress: int = DEFAULT_MAX_RETAINED_PROGRESS,
    ) -> None:
        self.config = config or ServerConfig()
        self.host = host
        self.port = port
        self.verbose = self.config.verbose

        # HTTP server (created in start / start_async)
        self._httpd: Optional[ThreadingHTTPServer] = None
        self._server_thread: Optional[threading.Thread] = None

        # Worker
        self._worker = worker or GenerationWorker(
            max_workers=self.config.max_workers,
            progress_callback=self._on_progress,
            completion_callback=self._on_complete,
            error_callback=self._on_error,
        )

        # Agent bridge (optional injected override; defaults to get_agent_bridge() singleton)
        self._agent_bridge: Any = agent_bridge
        self._agent_bridge_lock = threading.Lock()

        # Last session graph (returned by session_state)
        self._session_graph: Any = None
        self._session_lock = threading.Lock()

        # Bounded task result cache (task_id → GenerationResult dict)
        self._max_retained_results = max(1, int(max_retained_results))
        self._results: "OrderedDict[str, Dict[str, Any]]" = OrderedDict()
        self._results_lock = threading.Lock()
        # Bounded progress cache (task_id → progress dict)
        self._max_retained_progress = max(1, int(max_retained_progress))
        self._progress: "OrderedDict[str, Dict[str, Any]]" = OrderedDict()
        self._progress_lock = threading.Lock()

        # Uptime tracking
        self._start_time: Optional[float] = None

        # Shutdown flag
        self._running = threading.Event()

        # Lazy-initialised MIDI bridge (None until first use)
        self._midi_bridge: Any = None
        self._midi_bridge_lock = threading.Lock()

        # Lazy-initialised embedding service + index (Sprint 4)
        self._embedding_service: Any = None
        self._embedding_index: Any = None
        self._embedding_lock = threading.Lock()

        # Lazy-initialised preference tracker (Sprint 4 — C14)
        self._preference_tracker: Any = None
        self._preference_lock = threading.Lock()

        # Lazy-initialised unified instrument catalog (Slice 10A — catalog.v1)
        self._instrument_catalog: Any = instrument_catalog
        self._catalog_lock = threading.Lock()

        # Neural stem provider override & optional config path (Slice 12/16A — neural_stem_v1)
        self._neural_stem_provider: Any = neural_stem_provider
        self._stem_config_path: Any = stem_config_path
        self._stem_lock = threading.Lock()
        if stem_server_manager is not None:
            self._stem_server_manager: Any = stem_server_manager
        else:
            from ..synthesizers.stem_server_manager import LocalStemServerManager

            self._stem_server_manager = LocalStemServerManager(
                config_path=self._stem_config_path,
            )

        # Method dispatch table
        self._methods: Dict[str, Callable[..., Any]] = {
            "generate": self._handle_generate,
            "generate_sync": self._handle_generate_sync,
            "produce_sync": self._handle_produce_sync,
            "get_status": self._handle_get_status,
            "cancel": self._handle_cancel,
            "analyze_reference": self._handle_analyze_reference,
            "run_critics": self._handle_run_critics,
            "run_critics_midi": self._handle_run_critics_midi,
            "genre_dna_lookup": self._handle_genre_dna_lookup,
            "genre_blend": self._handle_genre_blend,
            "genre/list_packs": self._handle_genre_list_packs,
            "session_state": self._handle_session_state,
            "midi_bridge_status": self._handle_midi_bridge_status,
            "midi_bridge_play": self._handle_midi_bridge_play,
            "ping": self._handle_ping,
            "shutdown": self._handle_shutdown,
            "search_assets": self._handle_search_assets,
            "build_index": self._handle_build_index,
            "get_preferences": self._handle_get_preferences,
            "record_preference": self._handle_record_preference,
            "analyze_output": self._handle_analyze_output,
            "rsi/record_take_preference": self._handle_rsi_record_take_preference,
            "catalog/summary": self._handle_catalog_summary,
            "catalog/import": self._handle_catalog_import,
            "catalog/search": self._handle_catalog_search,
            "catalog/retag": self._handle_catalog_retag,
            "catalog/resolve_role": self._handle_catalog_resolve_role,
            "catalog/register_vst3": self._handle_catalog_register_vst3,
            "stems/probe": self._handle_stems_probe,
            "stems/configure": self._handle_stems_configure,
            "stems/generate": self._handle_stems_generate,
            "stems/server_status": self._handle_stems_server_status,
            "stems/start_local": self._handle_stems_start_local,
            "stems/stop_local": self._handle_stems_stop_local,
            "stems/offload_vram": self._handle_stems_offload_vram,
            "stems/set_idle_policy": self._handle_stems_set_idle_policy,
        }

        # Slice 5A/5B/6/7 additive JSON-RPC methods forwarded to AgentBridgeRegistry.handle_jsonrpc
        for bridge_method in (
            "rsi/record_feedback",
            "rsi/repair_highlighted",
            "rsi/list_proposals",
            "rsi/generate_proposals",
            "rsi/approve_proposal",
            "rsi/reject_proposal",
            "rsi/rollback_pack",
            "rsi/model_status",
            "rsi/promote_checkpoint",
            "rsi/rollback_checkpoint",
            "rsi/set_distill_opt_in",
            "rsi/export_distill_bundle",
            "genre/compose_mix",
            "vocal/orchestrate_overdub",
            "threads/save",
            "threads/load",
            "tools/author_score_plan",
            "tools/verify_score_plan_and_midi",
            "tools/regenerate_section",
            "tools/compose_genre_mix",
            "tools/orchestrate_vocal_overdub",
        ):
            self._methods[bridge_method] = self._make_agent_bridge_handler(bridge_method)

        logger.info(
            "MusicGenJSONRPCServer initialised (host=%s, port=%d)",
            self.host,
            self.port,
        )

    # ------------------------------------------------------------------
    # Lifecycle
    # ------------------------------------------------------------------

    def start(self) -> None:
        """Start the server **blocking** the calling thread.

        Runs until ``stop()`` is called or a SIGINT/SIGTERM is received.
        """
        self._create_httpd()
        self._start_time = time.time()
        self._running.set()

        # Graceful signal handling
        original_sigint = None
        original_sigterm = None
        if threading.current_thread() is threading.main_thread():
            original_sigint = signal.getsignal(signal.SIGINT)
            original_sigterm = signal.getsignal(signal.SIGTERM)

            def _signal_handler(sig: int, frame: Any) -> None:
                logger.info("Signal %d received — shutting down", sig)
                self.stop()

            signal.signal(signal.SIGINT, _signal_handler)
            signal.signal(signal.SIGTERM, _signal_handler)

        logger.info(
            "JSON-RPC server listening on http://%s:%d",
            self.host,
            self.port,
        )
        # ASCII-only output: avoids Windows console encoding crashes when embedded in GUI launches.
        print(f"MUSE JSON-RPC server listening on http://{self.host}:{self.port}")

        try:
            self._httpd.serve_forever()  # type: ignore[union-attr]
        finally:
            if original_sigint is not None:
                signal.signal(signal.SIGINT, original_sigint)
            if original_sigterm is not None:
                signal.signal(signal.SIGTERM, original_sigterm)

    def start_async(self) -> None:
        """Start the server in a background daemon thread."""
        self._create_httpd()
        self._start_time = time.time()
        self._running.set()

        self._server_thread = threading.Thread(
            target=self._httpd.serve_forever,  # type: ignore[union-attr]
            name="JSONRPC-Server",
            daemon=True,
        )
        self._server_thread.start()

        logger.info(
            "JSON-RPC server started (async) on http://%s:%d",
            self.host,
            self.port,
        )

    def stop(self) -> None:
        """Gracefully stop the server, worker, and any Apollo-managed local GPU stem server."""
        try:
            if self._stem_server_manager is not None:
                self._stem_server_manager.shutdown_if_managed()
        except Exception:
            pass

        if not self._running.is_set():
            return
        self._running.clear()

        logger.info("Shutting down JSON-RPC server …")

        # Shut down worker first
        try:
            self._worker.shutdown(wait=False, timeout=5.0)
        except Exception:
            pass

        # Shut down HTTP server
        if self._httpd is not None:
            self._httpd.shutdown()
            self._httpd.server_close()
            self._httpd = None

        if self._server_thread is not None:
            self._server_thread.join(timeout=5.0)
            self._server_thread = None

        _reclaim_job_memory(reason="jsonrpc_stop")
        logger.info("JSON-RPC server stopped.")

    def _store_result(self, task_id: str, result_dict: Dict[str, Any]) -> Dict[str, Any]:
        """Store a sanitized completed task result in the bounded LRU cache."""
        clean_result = strip_large_base64_blobs(result_dict)
        if not isinstance(clean_result, dict):
            clean_result = dict(result_dict)
        with self._results_lock:
            self._results[task_id] = clean_result
            self._results.move_to_end(task_id)
            while len(self._results) > self._max_retained_results:
                self._results.popitem(last=False)
        return clean_result

    def _store_progress_locked(self, task_id: str, progress_dict: Dict[str, Any]) -> None:
        """Store a sanitized progress snapshot and evict oldest non-active entries above cap.

        Caller must hold ``self._progress_lock``. Never evicts the currently
        executing worker task or ``PENDING``/``RUNNING`` tasks so dual-protocol
        gateway callback routing remains intact.
        """
        clean_progress = strip_large_base64_blobs(progress_dict)
        if not isinstance(clean_progress, dict):
            clean_progress = dict(progress_dict)
        self._progress[task_id] = clean_progress
        self._progress.move_to_end(task_id)

        if len(self._progress) <= self._max_retained_progress:
            return

        current_tid = getattr(self._worker, "_current_task_id", None)
        # Pass 1: evict oldest clearly terminal entries first
        for cand_tid in list(self._progress.keys()):
            if len(self._progress) <= self._max_retained_progress:
                return
            if cand_tid == task_id or cand_tid == current_tid:
                continue
            entry = self._progress.get(cand_tid)
            step_val = str(entry.get("step", "") if isinstance(entry, dict) else "").strip().lower()
            if step_val in _TERMINAL_PROGRESS_STEPS:
                self._progress.pop(cand_tid, None)

        # Pass 2: if still over cap, evict oldest entries that are not active in worker
        for cand_tid in list(self._progress.keys()):
            if len(self._progress) <= self._max_retained_progress:
                return
            if cand_tid == task_id or cand_tid == current_tid:
                continue
            try:
                st = self._worker.get_status(cand_tid)
            except Exception:
                st = None
            if st not in (TaskStatus.PENDING, TaskStatus.RUNNING):
                self._progress.pop(cand_tid, None)

    def _store_progress(self, task_id: str, progress_dict: Dict[str, Any]) -> None:
        """Thread-safe bounded write into ``self._progress``."""
        with self._progress_lock:
            self._store_progress_locked(task_id, progress_dict)

    # ------------------------------------------------------------------
    # Dispatch
    # ------------------------------------------------------------------

    def dispatch(
        self,
        method: str,
        params: Any,
        req_id: Any,
    ) -> Dict[str, Any]:
        """Route a JSON-RPC method call to the appropriate handler.

        Args:
            method: RPC method name.
            params: Parameters (dict or list).
            req_id: Client-provided request id.

        Returns:
            JSON-RPC response dict (result or error envelope).
        """
        handler = self._methods.get(method)
        if handler is None:
            return _jsonrpc_error(
                JSONRPC_METHOD_NOT_FOUND,
                f"Method '{method}' not found.",
                req_id=req_id,
            )

        try:
            # Normalise params to a dict for keyword dispatch
            if params is None:
                params = {}
            if isinstance(params, list):
                # Positional → not supported; require named params
                return _jsonrpc_error(
                    JSONRPC_INVALID_PARAMS,
                    "Positional parameters are not supported; use named params.",
                    req_id=req_id,
                )

            result = handler(params)
            return _jsonrpc_response(result, req_id)

        except TypeError as exc:
            return _jsonrpc_error(
                JSONRPC_INVALID_PARAMS,
                f"Invalid params: {exc}",
                req_id=req_id,
            )
        except Exception as exc:
            logger.exception("Internal error in method '%s'", method)
            return _jsonrpc_error(
                JSONRPC_INTERNAL_ERROR,
                f"Internal error: {exc}",
                req_id=req_id,
            )

    # ------------------------------------------------------------------
    # RPC method handlers
    # ------------------------------------------------------------------

    def _handle_generate(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Start asynchronous music generation.

        Returns immediately with ``task_id`` and ``request_id``.
        """
        request = self._build_generation_request(params)
        task_id = self._worker.submit(request)
        self._store_progress(
            task_id,
            {
                "request_id": request.request_id,
                "step": "queued",
                "percent": 0.0,
                "message": "Queued",
            },
        )
        return {"task_id": task_id, "request_id": request.request_id}

    def _handle_generate_sync(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Synchronous generation — blocks until the task completes.

        Returns the full ``GenerationResult.to_dict()`` payload.
        """
        request = self._build_generation_request(params)
        task_id = self._worker.submit(request)
        self._store_progress(
            task_id,
            {
                "request_id": request.request_id,
                "step": "queued",
                "percent": 0.0,
                "message": "Queued",
            },
        )

        # Poll until the task finishes (with a generous timeout)
        timeout = self.config.generation_timeout
        deadline = time.time() + timeout
        while time.time() < deadline:
            status = self._worker.get_status(task_id)
            if status in (
                TaskStatus.COMPLETED,
                TaskStatus.FAILED,
                TaskStatus.CANCELLED,
            ):
                break
            time.sleep(0.25)
        else:
            return {
                "task_id": task_id,
                "request_id": request.request_id,
                "success": False,
                "error_code": ErrorCode.GENERATION_TIMEOUT,
                "error_message": f"Generation timed out after {timeout}s",
            }

        with self._results_lock:
            result_dict = self._results.get(task_id)

        if result_dict is not None:
            return result_dict

        worker_result = self._worker.get_result(task_id)
        if worker_result is not None:
            result_from_worker = self._store_result(task_id, worker_result.to_dict())
            return result_from_worker

        status = self._worker.get_status(task_id)
        progress_snapshot: Dict[str, Any] = {}
        with self._progress_lock:
            if task_id in self._progress:
                progress_snapshot = dict(self._progress.get(task_id, {}))

        # Fallback — shouldn't normally reach here
        return {
            "task_id": task_id,
            "request_id": request.request_id,
            "success": False,
            "error_code": ErrorCode.UNKNOWN,
            "error_message": "Result not available",
            "status": status.value if status is not None else None,
            "progress": progress_snapshot,
        }

    def _handle_get_status(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Return current status (and result if complete) for a task."""
        task_id = params.get("task_id")
        if not task_id:
            raise TypeError("Missing required param: task_id")

        status = self._worker.get_status(task_id)
        if status is None:
            return {"task_id": task_id, "found": False}

        progress_snapshot: Dict[str, Any] = {}
        with self._progress_lock:
            if task_id in self._progress:
                progress_snapshot = dict(self._progress.get(task_id, {}))

        resp: Dict[str, Any] = {
            "task_id": task_id,
            "found": True,
            "status": status.value,
        }
        if progress_snapshot:
            resp["progress"] = progress_snapshot

        if status in (
            TaskStatus.COMPLETED,
            TaskStatus.FAILED,
            TaskStatus.CANCELLED,
        ):
            with self._results_lock:
                result_dict = self._results.get(task_id)
            if result_dict is None:
                worker_result = self._worker.get_result(task_id)
                if worker_result is not None:
                    result_dict = self._store_result(task_id, worker_result.to_dict())
            if result_dict is not None:
                resp["result"] = result_dict

        return resp

    def _handle_cancel(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Cancel a running or pending generation task."""
        task_id = params.get("task_id")
        if not task_id:
            raise TypeError("Missing required param: task_id")

        cancelled = self._worker.cancel(task_id)
        return {"task_id": task_id, "cancelled": cancelled}

    def _handle_run_critics(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Run quality-gate critics on pre-extracted arrays or a MIDI file.

        Params:
            midi_path: Optional path to a MIDI file to evaluate when pre-extracted
                       arrays are not supplied.
            voicings / bass_notes / kick_ticks / tension_curve / note_density_per_beat:
                       Optional pre-extracted critic inputs.

        Returns:
            CriticReport as a dict with metrics and overall verdict.
        """
        # Lazy import to keep startup fast
        from ..intelligence.critics import run_all_critics, CriticReport  # noqa: F811

        midi_path = params.get("midi_path")
        voicings = params.get("voicings")
        bass_notes = params.get("bass_notes")
        kick_ticks = params.get("kick_ticks")
        tolerance_ticks = int(params.get("tolerance_ticks", 60))
        tension_curve = params.get("tension_curve")
        note_density_per_beat = params.get("note_density_per_beat")

        has_inline_inputs = any(
            v is not None
            for v in (voicings, bass_notes, kick_ticks, tension_curve, note_density_per_beat)
        )
        if not midi_path and not has_inline_inputs:
            raise TypeError("Missing required param: midi_path (or inline critic feature arrays)")

        if midi_path and not has_inline_inputs:
            from pathlib import Path as _Path
            if _Path(str(midi_path)).is_file():
                return self._handle_run_critics_midi(params)

        report: CriticReport = run_all_critics(
            voicings=voicings,
            bass_notes=bass_notes,
            kick_ticks=kick_ticks,
            tolerance_ticks=tolerance_ticks,
            tension_curve=tension_curve,
            note_density_per_beat=note_density_per_beat,
        )

        return {
            "overall_passed": report.overall_passed,
            "summary": report.summary,
            "metrics": [
                {
                    "name": m.name,
                    "value": m.value,
                    "threshold": m.threshold,
                    "passed": m.passed,
                    "details": m.details,
                }
                for m in report.metrics
            ],
        }

    def _handle_analyze_reference(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Analyze a reference URL/file and return a JSON-safe music profile.

        Mirrors OSC `/analyze` smart routing so JSON-RPC and OSC behave identically:
        - Local MIDI (`.mid`/`.midi`) -> lightweight `file_analysis` (no `librosa` needed)
        - Local audio -> `reference_analyzer`, falling back to `file_analysis` with warning
          when `librosa` is unavailable
        - URL (`http://` / `https://`) -> `reference_analyzer` (fail-fast Error Code 600
          when `yt-dlp` or `librosa` is missing)

        Params:
            url (str): Optional URL (YouTube/audio URL).
            file_path (str): Optional local audio/MIDI path.
            path (str): Optional alias for file_path.
            request_id (str): Optional correlation ID echoed in responses/errors.
            verbose (bool): Optional analyzer verbosity.
            include_genre_in_hints (bool): Include estimated genre in prompt hints.

        Returns:
            Dict combining unified `/analyze_result` fields (`analyzer`, `source_kind`,
            `analysis`, `prompt_hints`, `generation_params`, `warnings`) with compact
            top-level convenience fields (`source`, `title`, `bpm`, `key`, `mode`,
            `estimated_genre`, `style_tags`, `raw`).
        """
        from .osc_server import (
            _build_analyze_result_payload,
            _detect_missing_optional_dependency,
        )

        raw_url = params.get("url")
        raw_path = params.get("path") or params.get("file_path")

        source_url = raw_url.strip() if isinstance(raw_url, str) else ""
        source_path = raw_path.strip() if isinstance(raw_path, str) else ""

        if not source_url and not source_path:
            raise TypeError("Missing required param: url or file_path")

        if source_path and not source_url and source_path.startswith(("http://", "https://")):
            source_url = source_path
            source_path = ""

        request_id = str(params.get("request_id") or "")
        verbose = bool(params.get("verbose", False))
        include_genre_in_hints = bool(params.get("include_genre_in_hints", False))

        def _format_rpc_result(unified: Dict[str, Any], source_val: str) -> Dict[str, Any]:
            analysis_norm = unified["analysis"]
            default_title = Path(source_val).stem if unified["source_kind"] == "file" else ""
            return {
                **unified,
                "source": source_val,
                "title": str(analysis_norm.get("title") or default_title),
                "bpm": analysis_norm["bpm"],
                "key": analysis_norm["key"],
                "mode": analysis_norm["mode"],
                "estimated_genre": analysis_norm["estimated_genre"],
                "style_tags": analysis_norm["style_tags"],
                "raw": analysis_norm,
            }

        def _dep_error_payload(exc: ImportError, *, is_url: bool) -> Dict[str, Any]:
            dep_name, install_cmd = _detect_missing_optional_dependency(exc)
            prefix = "URL analysis" if is_url else "Analysis"
            msg = (
                f"{prefix} requires {dep_name}. Install with: {install_cmd}"
                if install_cmd.startswith("pip install ")
                else f"{prefix} requires {dep_name}: {install_cmd}"
            )
            return {
                "request_id": request_id,
                "schema_version": SCHEMA_VERSION,
                "success": False,
                "code": ErrorCode.OPTIONAL_DEPENDENCY_MISSING,
                "error_code": ErrorCode.OPTIONAL_DEPENDENCY_MISSING,
                "message": msg,
                "error_message": msg,
                "recoverable": True,
            }

        analyzer: Any = None
        analysis: Any = None
        fa_result: Any = None
        unified: Any = None
        try:
            if source_path:
                path = Path(source_path)
                if not path.exists():
                    msg = f"File not found: {source_path}"
                    return {
                        "request_id": request_id,
                        "schema_version": SCHEMA_VERSION,
                        "success": False,
                        "code": ErrorCode.FILE_NOT_FOUND,
                        "error_code": ErrorCode.FILE_NOT_FOUND,
                        "message": msg,
                        "error_message": msg,
                        "recoverable": True,
                    }

                is_midi = path.suffix.lower() in (".mid", ".midi")
                if is_midi:
                    from ..file_analysis import analyze_path as fa_analyze_path

                    fa_result = fa_analyze_path(str(path), request_id=request_id)
                    unified = _build_analyze_result_payload(
                        request_id=request_id,
                        schema_version=SCHEMA_VERSION,
                        source_kind="file",
                        analyzer="file_analysis",
                        raw_analysis=fa_result.to_dict(),
                        source_ref=str(path),
                        prompt_hints=fa_result.prompt_suggestion,
                        generation_params={
                            "bpm": fa_result.bpm_estimate,
                            "key": fa_result.key_estimate,
                            "mode": fa_result.mode_estimate,
                        },
                        warnings=list(fa_result.warnings),
                    )
                    return _format_rpc_result(unified, source_path)

                try:
                    from ..reference_analyzer import ReferenceAnalyzer

                    analyzer = ReferenceAnalyzer(verbose=verbose)
                    analysis = analyzer.analyze_file(str(path))
                except ImportError:
                    from ..file_analysis import analyze_path as fa_analyze_path

                    fa_result = fa_analyze_path(str(path), request_id=request_id)
                    fallback_warnings = list(fa_result.warnings)
                    if not any(
                        "librosa" in w.lower() or "lightweight" in w.lower()
                        for w in fallback_warnings
                    ):
                        fallback_warnings.append(
                            "librosa not available; fell back to lightweight file_analysis"
                        )
                    unified = _build_analyze_result_payload(
                        request_id=request_id,
                        schema_version=SCHEMA_VERSION,
                        source_kind="file",
                        analyzer="file_analysis",
                        raw_analysis=fa_result.to_dict(),
                        source_ref=str(path),
                        prompt_hints=fa_result.prompt_suggestion,
                        generation_params={
                            "bpm": fa_result.bpm_estimate,
                            "key": fa_result.key_estimate,
                            "mode": fa_result.mode_estimate,
                        },
                        warnings=fallback_warnings,
                    )
                    return _format_rpc_result(unified, source_path)

                unified = _build_analyze_result_payload(
                    request_id=request_id,
                    schema_version=SCHEMA_VERSION,
                    source_kind="file",
                    analyzer="reference_analyzer",
                    raw_analysis=analysis,
                    source_ref=str(path),
                    prompt_hints=analysis.to_prompt_hints(include_genre=include_genre_in_hints),
                    generation_params=analysis.to_generation_params(),
                    warnings=[],
                )
                return _format_rpc_result(unified, source_path)

            # URL analysis
            from ..reference_analyzer import ReferenceAnalyzer

            analyzer = ReferenceAnalyzer(verbose=verbose)
            analysis = analyzer.analyze_url(source_url)
            unified = _build_analyze_result_payload(
                request_id=request_id,
                schema_version=SCHEMA_VERSION,
                source_kind="url",
                analyzer="reference_analyzer",
                raw_analysis=analysis,
                source_ref=source_url,
                prompt_hints=analysis.to_prompt_hints(include_genre=include_genre_in_hints),
                generation_params=analysis.to_generation_params(),
                warnings=[],
            )
            return _format_rpc_result(unified, source_url)
        except ImportError as exc:
            return _dep_error_payload(exc, is_url=bool(source_url and not source_path))
        finally:
            analyzer = None
            analysis = None
            fa_result = None
            unified = None
            _reclaim_job_memory(reason="analyze_reference")

    def _handle_run_critics_midi(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Extract critic features from a MIDI file and run all critics.

        This is the preferred entrypoint for clients because it is self-contained
        (no need to pre-extract voicings / kick ticks / tension curves).

        Params:
            midi_path: Path to the MIDI file to evaluate.
            time_signature: Optional [numerator, denominator] (default [4,4]).
            tension_curve: Optional list[float] (0..1). If omitted, a ramp is synthesized.
        """
        from ..intelligence.critics import run_all_critics  # noqa: F811
        from ..intelligence.midi_critic_features import extract_critic_features_from_midi

        midi_path = params.get("midi_path")
        if not midi_path:
            raise TypeError("Missing required param: midi_path")

        ts = params.get("time_signature") or [4, 4]
        try:
            time_signature = (int(ts[0]), int(ts[1]))
        except Exception:
            time_signature = (4, 4)

        tension_curve = params.get("tension_curve")
        if tension_curve is not None and not isinstance(tension_curve, list):
            tension_curve = None

        feats = extract_critic_features_from_midi(
            midi_path=str(midi_path),
            time_signature=time_signature,
            tension_curve=tension_curve,
        )

        report = run_all_critics(
            voicings=feats.voicings,
            bass_notes=feats.bass_notes,
            kick_ticks=feats.kick_ticks,
            tolerance_ticks=int(params.get("tolerance_ticks", 60)),
            tension_curve=feats.tension_curve,
            note_density_per_beat=feats.note_density_per_beat,
        )

        return {
            "overall_passed": report.overall_passed,
            "summary": report.summary,
            "features": {
                "ticks_per_beat": feats.ticks_per_beat,
                "voicings_count": len(feats.voicings),
                "bass_notes_count": len(feats.bass_notes),
                "kick_ticks_count": len(feats.kick_ticks),
                "tension_points": len(feats.tension_curve),
                "density_points": len(feats.note_density_per_beat),
            },
            "metrics": [
                {
                    "name": m.name,
                    "value": m.value,
                    "threshold": m.threshold,
                    "passed": m.passed,
                    "details": m.details,
                }
                for m in report.metrics
            ],
        }

    def _handle_produce_sync(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Agentic producer loop (no-LLM): plan -> generate -> analyze -> pick best.

        Params:
            prompt (str): Required.
            attempts (int): Number of candidates to try (default 2).
            duration_bars (int): Desired length (default 16).
            genre (str): Optional hint.
            options (dict): Forwarded into generation (per-attempt seed will override).

        Returns:
            { best: {result, critics, audio_analysis, score_plan}, attempts: [...] }
        """
        prompt = params.get("prompt")
        if not prompt:
            raise TypeError("Missing required param: prompt")

        attempts = int(params.get("attempts", 2))
        attempts = max(1, min(attempts, 5))

        duration_bars = int(params.get("duration_bars", params.get("bars", 16)))
        duration_bars = max(1, min(duration_bars, 256))

        genre_hint = params.get("genre")
        raw_base_options = params.get("options")
        base_options: Dict[str, Any] = dict(raw_base_options) if isinstance(raw_base_options, dict) else {}
        for additive_key in ("duration_seconds", "explicit_duration", "vocal_pocket", "genre_mix"):
            if additive_key in params and additive_key not in base_options:
                base_options[additive_key] = params[additive_key]

        from ..intelligence.auto_producer import auto_score_plan_v1

        runs: List[Dict[str, Any]] = []
        status_updates: List[Dict[str, Any]] = []
        best: Optional[Dict[str, Any]] = None
        best_score = -1e9

        status_updates.append({
            "step": "producer_start",
            "percent": 0.02,
            "message": "Producer orchestration started",
            "timestamp": time.time(),
        })

        # Stable base seed for this request, then offset for each attempt.
        base_seed = int(params.get("seed", int(time.time() * 1000) % (2**31)))

        try:
            for i in range(attempts):
                seed = (base_seed + (i * 9973)) % (2**31)
                attempt_num = i + 1
                status_updates.append({
                    "step": f"attempt_{attempt_num}_start",
                    "percent": 0.1 + (0.7 * (i / max(1, attempts))),
                    "message": f"Attempt {attempt_num}/{attempts} started",
                    "timestamp": time.time(),
                })

                score_plan = params.get("score_plan")
                if isinstance(score_plan, str):
                    try:
                        score_plan = json.loads(score_plan)
                    except Exception:
                        score_plan = None
                if not isinstance(score_plan, dict):
                    score_plan = auto_score_plan_v1(
                        str(prompt),
                        seed=seed,
                        duration_bars=duration_bars,
                        genre_hint=str(genre_hint) if genre_hint else None,
                    )
                else:
                    # Ensure seed is present so downstream is reproducible.
                    score_plan = dict(score_plan)
                    score_plan.setdefault("seed", seed)

                # Generate
                status_updates.append({
                    "step": f"attempt_{attempt_num}_generate",
                    "percent": 0.2 + (0.6 * (i / max(1, attempts))),
                    "message": f"Running generation for attempt {attempt_num}",
                    "timestamp": time.time(),
                })
                gen = self._handle_generate_sync(
                    {
                        "prompt": str(prompt),
                        "score_plan": score_plan,
                        "duration_bars": duration_bars,
                        "options": {**base_options, "seed": seed},
                    }
                )

                critics = None
                audio_analysis = None
                score = 0.0

                if gen and gen.get("success") and gen.get("midi_path"):
                    status_updates.append({
                        "step": f"attempt_{attempt_num}_critics",
                        "percent": 0.55 + (0.3 * (i / max(1, attempts))),
                        "message": f"Running critics for attempt {attempt_num}",
                        "timestamp": time.time(),
                    })
                    try:
                        critics = self._handle_run_critics_midi({"midi_path": gen["midi_path"]})
                    except Exception:
                        critics = None

                    if gen.get("audio_path"):
                        status_updates.append({
                            "step": f"attempt_{attempt_num}_output_analysis",
                            "percent": 0.7 + (0.2 * (i / max(1, attempts))),
                            "message": f"Analyzing rendered output for attempt {attempt_num}",
                            "timestamp": time.time(),
                        })
                        try:
                            analysis_genre = str(score_plan.get("genre") or genre_hint or "ambient")
                            audio_analysis = self._handle_analyze_output(
                                {"audio_path": gen["audio_path"], "genre": analysis_genre}
                            )
                        except Exception:
                            audio_analysis = None

                    # Score: critics gate + genre match score when available
                    if critics and critics.get("overall_passed"):
                        score += 100.0
                    if audio_analysis and isinstance(audio_analysis, dict):
                        try:
                            score += float(audio_analysis.get("genre_match_score", 0.0)) * 10.0
                        except Exception:
                            pass

                run = {
                    "attempt": i + 1,
                    "seed": seed,
                    "score": score,
                    "score_plan": score_plan,
                    "result": gen,
                    "critics": critics,
                    "audio_analysis": audio_analysis,
                }
                runs.append(run)

                if score > best_score:
                    best_score = score
                    best = run

            status_updates.append({
                "step": "producer_complete",
                "percent": 1.0,
                "message": "Producer orchestration completed",
                "timestamp": time.time(),
            })

            return {"best": best, "attempts": runs, "status_updates": status_updates}
        finally:
            _reclaim_job_memory(reason="produce_sync")

    def _handle_genre_dna_lookup(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Look up the 10-dimensional DNA vector for a genre.

        Params:
            genre: Genre identifier (e.g. ``"trap_soul"``).

        Returns:
            Dict with ``genre``, ``vector`` (10 floats), and dimension names.
        """
        from ..intelligence.genre_dna import get_genre_dna

        genre = params.get("genre")
        if not genre:
            raise TypeError("Missing required param: genre")

        vec = get_genre_dna(genre)
        if vec is None:
            return {"genre": genre, "found": False, "vector": None}

        return {
            "genre": genre,
            "found": True,
            "vector": vec.to_list(),
            "dimensions": [
                "rhythmic_density",
                "swing",
                "harmonic_complexity",
                "syncopation",
                "bass_drum_coupling",
                "repetition_variation",
                "register_spread",
                "timbral_brightness",
                "dynamic_range",
                "tension_resolution",
            ],
        }

    def _handle_genre_blend(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Blend multiple genre DNA vectors with weights.

        Params:
            genres: List of ``{"genre": str, "weight": float}`` objects.

        Returns:
            Blended vector, sources, description, and suggested tempo.
        """
        from ..intelligence.genre_dna import blend_genres

        genres_list = params.get("genres")
        if not genres_list or not isinstance(genres_list, list):
            raise TypeError("Missing or invalid param: genres (expected list)")

        sources: list[tuple[str, float]] = [
            (item["genre"], float(item.get("weight", 1.0)))
            for item in genres_list
            if isinstance(item, dict) and "genre" in item
        ]

        if not sources:
            raise TypeError("No valid genre entries in 'genres' list")

        fusion = blend_genres(sources)

        return {
            "vector": fusion.vector.to_list(),
            "sources": fusion.sources,
            "description": fusion.description,
            "suggested_tempo": fusion.suggested_tempo,
            "dimensions": [
                "rhythmic_density",
                "swing",
                "harmonic_complexity",
                "syncopation",
                "bass_drum_coupling",
                "repetition_variation",
                "register_spread",
                "timbral_brightness",
                "dynamic_range",
                "tension_resolution",
            ],
        }

    def _handle_session_state(self, _params: Dict[str, Any]) -> Any:
        """Return the last generated SessionGraph as a dict, or null."""
        with self._session_lock:
            if self._session_graph is None:
                return None
            try:
                return self._session_graph.to_dict()
            except Exception:
                return None

    def _handle_ping(self, _params: Dict[str, Any]) -> Dict[str, Any]:
        """Health check / keep-alive."""
        uptime = time.time() - self._start_time if self._start_time else 0.0
        return {
            "status": "ok",
            "version": SCHEMA_VERSION,
            "uptime": round(uptime, 2),
            "worker_busy": self._worker.is_busy(),
        }

    def _handle_midi_bridge_status(self, _params: Dict[str, Any]) -> Dict[str, Any]:
        """Return the current state of the MIDI bridge.

        Lazy-initialises the bridge on first call.
        """
        bridge = self._get_midi_bridge()
        if bridge is None:
            return {
                "connected": False,
                "error": "MIDI bridge unavailable (missing python-rtmidi or mido)",
            }
        return bridge.get_status()

    def _handle_midi_bridge_play(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Start non-blocking MIDI playback through the bridge.

        Params:
            midi_path: Path to the ``.mid`` file to play.
            tempo_override: Optional BPM override (float).
        """
        bridge = self._get_midi_bridge()
        if bridge is None:
            return {
                "playing": False,
                "error": "MIDI bridge unavailable (missing python-rtmidi or mido)",
            }

        midi_path = params.get("midi_path")
        if not midi_path:
            raise TypeError("Missing required param: midi_path")

        tempo_override = params.get("tempo_override")
        if tempo_override is not None:
            tempo_override = float(tempo_override)

        # Ensure the port is open (auto-detect)
        if not bridge.is_connected():
            opened = bridge.open_port()
            if not opened:
                return {
                    "playing": False,
                    "error": (
                        "Could not open a MIDI port.  "
                        "Install loopMIDI and create a virtual port."
                    ),
                }

        bridge.play_file(midi_path, tempo_override=tempo_override)
        return {"playing": True, "midi_path": midi_path}

    def _get_midi_bridge(self) -> Any:
        """Lazy-init and return the MidiBridge singleton (or None)."""
        with self._midi_bridge_lock:
            if self._midi_bridge is not None:
                return self._midi_bridge
            try:
                from ..intelligence.midi_bridge import create_midi_bridge

                self._midi_bridge = create_midi_bridge()
                return self._midi_bridge
            except ImportError as exc:
                logger.warning("MIDI bridge not available: %s", exc)
                return None

    # -- Embedding / search handlers (Sprint 4) ---------------------------

    def _handle_search_assets(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Semantic search over the asset embedding index.

        Params:
            query (str): Natural-language search string **(required)**.
            top_k (int): Maximum results (default 10).
            type_filter (list[str]): Restrict to asset types.
            genre (str): Boost results matching this genre.

        Returns:
            ``{results: [{id, name, asset_type, similarity, description, metadata}], count}``
        """
        query = params.get("query")
        if not query:
            raise TypeError("Missing required param: query")

        from ..intelligence.embeddings import (
            EmbeddingService,
            VectorIndex,
            search_assets,
            build_embedding_index,
            _BUILTIN_DESCRIPTIONS,
        )

        svc, idx = self._get_embedding_singletons()

        top_k = int(params.get("top_k", 10))
        type_filter = params.get("type_filter")
        genre = params.get("genre")

        results = search_assets(
            query=query,
            index=idx,
            embedding_service=svc,
            top_k=top_k,
            type_filter=type_filter,
            genre=genre,
        )

        return {
            "results": [
                {
                    "id": r.id,
                    "name": r.name,
                    "asset_type": r.asset_type,
                    "similarity": r.similarity,
                    "description": r.description,
                    "metadata": r.metadata,
                }
                for r in results
            ],
            "count": len(results),
        }

    def _handle_build_index(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Build or rebuild the asset embedding index.

        Params:
            descriptions (list[dict]): Optional list of asset descriptions.
                Each dict must have ``id``, ``type``, ``name``, ``description``
                and optionally ``metadata``.  If omitted the built-in catalog
                (~30 entries) is used.

        Returns:
            ``{count: int, builtin: bool}``
        """
        from ..intelligence.embeddings import (
            build_embedding_index,
            _BUILTIN_DESCRIPTIONS,
        )

        descriptions = params.get("descriptions")
        use_builtin = descriptions is None
        if use_builtin:
            descriptions = _BUILTIN_DESCRIPTIONS

        svc, _ = self._get_embedding_singletons()
        old_index: Any = None
        try:
            new_index = build_embedding_index(descriptions, svc)

            # Replace the cached index
            with self._embedding_lock:
                old_index = self._embedding_index
                self._embedding_index = new_index

            return {"count": new_index.size, "builtin": use_builtin}
        finally:
            old_index = None
            _reclaim_job_memory(reason="build_index")

    def _get_embedding_singletons(
        self,
    ) -> tuple:
        """Lazy-init EmbeddingService + VectorIndex singletons."""
        with self._embedding_lock:
            if self._embedding_service is None:
                from ..intelligence.embeddings import (
                    EmbeddingService,
                    VectorIndex,
                    build_embedding_index,
                    _BUILTIN_DESCRIPTIONS,
                )

                self._embedding_service = EmbeddingService()
                self._embedding_index = build_embedding_index(
                    _BUILTIN_DESCRIPTIONS, self._embedding_service
                )
            return self._embedding_service, self._embedding_index

    # -- Preference handlers (Sprint 4 — C14) ---------------------------

    def _handle_get_preferences(self, _params: Dict[str, Any]) -> Dict[str, Any]:
        """Return current user preferences.

        Returns:
            Full ``UserPreferences`` dict.
        """
        tracker = self._get_preference_tracker()
        return tracker.preferences.to_dict()

    def _handle_record_preference(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Record a preference signal.

        Params:
            signal_type (str): "accept", "reject", "modify", etc.
            domain (str): "harmony", "rhythm", "sound", etc.
            dimension (str): Key from PreferenceDimensions.
            direction (str): "increase", "decrease", "neutral".
            confidence (float): 0.0–1.0.

        Returns:
            ``{ok: true, signal_count, confidence}``
        """
        from ..intelligence.preferences import PreferenceSignal
        from datetime import datetime, timezone

        signal = PreferenceSignal(
            timestamp=datetime.now(timezone.utc).isoformat(),
            signal_type=str(params.get("signal_type", "accept")),
            domain=str(params.get("domain", "harmony")),
            dimension=str(params.get("dimension", "harmonic_complexity")),
            direction=str(params.get("direction", "neutral")),
            confidence=float(params.get("confidence", 0.5)),
            context=params.get("context", {}),
        )
        tracker = self._get_preference_tracker()
        tracker.record_signal(signal)
        tracker.save()
        return {
            "ok": True,
            "signal_count": tracker.preferences.signal_count,
            "confidence": round(tracker.preferences.confidence, 4),
        }

    def _get_preference_tracker(self):
        """Lazy-init PreferenceTracker singleton."""
        with self._preference_lock:
            if self._preference_tracker is None:
                from ..intelligence.preferences import PreferenceTracker

                self._preference_tracker = PreferenceTracker()
            return self._preference_tracker

    def _handle_analyze_output(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Analyze a rendered WAV against genre expectations.

        Params:
            audio_path (str): Path to the rendered WAV file.
            genre (str): Target genre (default: "pop").

        Returns:
            OutputAnalysisReport as dict with genre_match_score,
            issues, corrections, spectral features, etc.
        """
        from ..output_analyzer import OutputAnalyzer

        audio_path = params.get("audio_path")
        if not audio_path or not isinstance(audio_path, str):
            raise TypeError("Missing or invalid param: audio_path (str)")

        import os
        if not os.path.isfile(audio_path):
            raise FileNotFoundError(f"Audio file not found: {audio_path}")

        genre = str(params.get("genre", "pop"))
        analyzer: Any = None
        report: Any = None
        try:
            analyzer = OutputAnalyzer()
            report = analyzer.analyze(audio_path, target_genre=genre)
            return report.to_dict()
        finally:
            analyzer = None
            report = None
            _reclaim_job_memory(reason="analyze_output")

    def _handle_shutdown(self, _params: Dict[str, Any]) -> Dict[str, Any]:
        """Initiate graceful shutdown (returns before fully stopped)."""
        # Close MIDI bridge if it was initialised
        with self._midi_bridge_lock:
            if self._midi_bridge is not None:
                try:
                    self._midi_bridge.close_port()
                except Exception:
                    pass
                self._midi_bridge = None

        threading.Thread(
            target=self.stop,
            name="JSONRPC-Shutdown",
            daemon=True,
        ).start()
        return {"status": "shutting_down"}

    # -- Slice 5A/5B/6/6.5 AgentBridge & GenrePack v1 handlers -------------

    def _get_agent_bridge(self) -> Any:
        """Return injected or singleton ``AgentBridgeRegistry``."""
        with self._agent_bridge_lock:
            if self._agent_bridge is None:
                from ..agent_bridge import get_agent_bridge

                self._agent_bridge = get_agent_bridge()
            return self._agent_bridge

    def _make_agent_bridge_handler(
        self,
        method_name: str,
    ) -> Callable[[Dict[str, Any]], Dict[str, Any]]:
        """Build a forwarding handler delegating to ``get_agent_bridge().handle_jsonrpc``."""

        def _forward(params: Dict[str, Any]) -> Dict[str, Any]:
            bridge = self._get_agent_bridge()
            try:
                res = bridge.handle_jsonrpc(method_name, params)
                if isinstance(res, dict):
                    out = dict(res)
                    out.setdefault("schema_version", SCHEMA_VERSION)
                    return out
                return {"schema_version": SCHEMA_VERSION, "status": "ok", "result": res}
            finally:
                if method_name in _HEAVY_AGENT_BRIDGE_METHODS:
                    _reclaim_job_memory(reason=f"agent_bridge:{method_name}")

        return _forward

    def _handle_genre_list_packs(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Return all registered GenrePack v1 packs (29+ built-in + ``~/.apollo/genre_packs/``).

        Params (all optional):
            include_abstract (bool): Include abstract mixin packs (default False).
            include_user_dir (bool): Include ``~/.apollo/genre_packs/`` drop-ins (default True).
            search_dirs (list[str]): Optional custom search directories.
            refresh (bool): Clear GenrePack cache before listing (default True).
        """
        include_abstract = bool(params.get("include_abstract", False))
        include_user_dir = bool(params.get("include_user_dir", True))
        refresh = bool(params.get("refresh", True))
        raw_search_dirs = params.get("search_dirs")
        search_dirs: Optional[List[str]] = None
        if isinstance(raw_search_dirs, list) and raw_search_dirs:
            search_dirs = [str(d) for d in raw_search_dirs if str(d or "").strip()]
        return build_genre_pack_catalog(
            include_abstract=include_abstract,
            search_dirs=search_dirs,
            include_user_dir=include_user_dir,
            refresh_cache=refresh,
        )

    @staticmethod
    def _parse_take_rating(raw_rating: Any) -> Tuple[str, int]:
        """Normalize per-take rating values into ``(label, numeric_value)``.

        Accepted inputs:
            - Like: ``"like"``, ``"liked"``, ``"favorite"``, ``"up"``, ``"1"``, ``"+1"``, ``1`` -> ``("like", 1)``
            - Dislike: ``"dislike"``, ``"disliked"``, ``"reject"``, ``"down"``, ``"-1"``, ``-1`` -> ``("dislike", -1)``
            - Clear: ``"clear"``, ``"cleared"``, ``"none"``, ``"neutral"``, ``"0"``, ``0`` -> ``("clear", 0)``
        """
        if raw_rating is None or isinstance(raw_rating, bool):
            raise TypeError("Missing or invalid param: rating (expected 'like', 'dislike', 'clear', or 1/-1/0)")
        if isinstance(raw_rating, (int, float)):
            iv = int(raw_rating)
            if float(raw_rating) == float(iv):
                if iv == 1:
                    return ("like", 1)
                if iv == -1:
                    return ("dislike", -1)
                if iv == 0:
                    return ("clear", 0)
            raise TypeError(f"Invalid numeric rating: {raw_rating!r} (expected 1, -1, or 0)")
        text = str(raw_rating).strip().lower()
        if text in {"like", "liked", "favorite", "favourite", "up", "1", "+1"}:
            return ("like", 1)
        if text in {"dislike", "disliked", "reject", "rejected", "down", "-1"}:
            return ("dislike", -1)
        if text in {"clear", "cleared", "none", "neutral", "0"}:
            return ("clear", 0)
        raise TypeError(f"Invalid rating: {raw_rating!r} (expected 'like', 'dislike', or 'clear')")

    def _handle_rsi_record_take_preference(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Record a per-take Like / Dislike / Clear rating into local zero-PII RSI storage.

        Reuses ``ProducerFeedbackStore`` / ``ProducerFeedbackV1`` (``~/.apollo/rsi/feedback.jsonl``)
        without modifying any frozen v1 schemas.

        Params:
            track (str): Track name or role (required).
            take_id (str | int): Take identifier, e.g. ``"take_002"`` or ``"2"`` (required).
            rating (str | int): ``"like"``/``1``, ``"dislike"``/``-1``, or ``"clear"``/``0`` (required).
            variation_type (str): Optional take variation axis (e.g. ``"rhythm"``, ``"combined"``).
            seed (int | str): Optional numeric take seed.
            genre (str): Optional genre identifier (also accepts ``genre_id``).
            bpm (float | int): Optional tempo in BPM.
            prompt (str): Optional prompt text (strictly SHA-256 hashed; never stored raw).
            session_id (str): Optional session identifier.
            provider_tag (str): Optional provider tag (defaults to ``"apollo_studio_takes"``).

        Returns:
            ``{"ok": True, "schema_version": 1, "recorded": bool, ...}``
        """
        raw_track = params.get("track")
        track_clean = str(raw_track or "").strip()
        if not track_clean:
            raise TypeError("Missing required param: track")

        raw_take_id = params.get("take_id")
        if raw_take_id is None or isinstance(raw_take_id, bool) or not str(raw_take_id).strip():
            raise TypeError("Missing required param: take_id")
        take_id_clean = str(raw_take_id).strip()

        rating_label, rating_value = self._parse_take_rating(params.get("rating"))

        variation_raw = str(params.get("variation_type") or "").strip()
        variation_clean = re.sub(r"[^A-Za-z0-9_\- ]+", "", variation_raw).strip()[:32]

        seed_val: Optional[int] = None
        raw_seed = params.get("seed")
        if raw_seed is not None and not isinstance(raw_seed, bool) and str(raw_seed).strip() != "":
            try:
                seed_val = int(raw_seed)
            except (TypeError, ValueError):
                seed_val = None

        bpm_val: Optional[float] = None
        raw_bpm = params.get("bpm")
        if raw_bpm is not None and not isinstance(raw_bpm, bool) and str(raw_bpm).strip() != "":
            try:
                parsed_bpm = float(raw_bpm)
                if 20.0 <= parsed_bpm <= 300.0:
                    bpm_val = round(parsed_bpm, 2)
            except (TypeError, ValueError):
                bpm_val = None

        genre_raw = str(params.get("genre") or params.get("genre_id") or "").strip()
        genre_clean = genre_raw or "unknown"

        prompt_raw = str(params.get("prompt") or "").strip()
        prompt_hash = (
            hashlib.sha256(prompt_raw.encode("utf-8")).hexdigest()[:12]
            if prompt_raw
            else ""
        )

        session_id = str(params.get("session_id") or "session_default").strip() or "session_default"
        provider_tag = str(params.get("provider_tag") or params.get("provider_id") or "apollo_studio_takes").strip()

        # Respect user's local RSI opt-out setting if AgentBridge settings are available
        bridge = self._get_agent_bridge()
        settings_store = getattr(bridge, "settings_store", None)
        if settings_store is not None:
            try:
                settings = settings_store.get()
                if not getattr(getattr(settings, "rsi", None), "rsi_medium_feedback_enabled", True):
                    return {
                        "ok": True,
                        "schema_version": SCHEMA_VERSION,
                        "status": "disabled",
                        "recorded": False,
                        "reason": "rsi_medium_feedback_enabled is False",
                        "track": track_clean,
                        "take_id": take_id_clean,
                        "rating": rating_label,
                        "rating_value": rating_value,
                    }
            except Exception:
                pass

        # Build deterministic zero-PII take fingerprint token (no raw prompt or paths)
        fingerprint_material = "|".join([
            track_clean.lower(),
            take_id_clean.lower(),
            variation_clean.lower(),
            str(seed_val) if seed_val is not None else "",
            genre_clean.lower(),
            str(bpm_val) if bpm_val is not None else "",
            prompt_hash,
        ])
        take_hash = f"take_{hashlib.sha256(fingerprint_material.encode('utf-8')).hexdigest()[:16]}"

        # Build compact zero-PII edit delta note (strictly <= 120 chars, zero raw PII)
        safe_take_token = re.sub(r"[^A-Za-z0-9_\-]+", "_", take_id_clean).strip("_")[:24] or "take"
        note_parts = [f"take_pref={rating_label}", f"take_id={safe_take_token}"]
        if variation_clean:
            note_parts.append(f"var={re.sub(r'[^a-z0-9_]+', '_', variation_clean.lower()).strip('_')}")
        if seed_val is not None:
            note_parts.append(f"seed={seed_val}")
        if bpm_val is not None:
            note_parts.append(f"bpm={bpm_val}")
        if prompt_hash:
            note_parts.append(f"p={prompt_hash}")
        note_str = "; ".join(note_parts)[:120]

        role_token = re.sub(r"[^a-z0-9_]+", "_", track_clean.lower()).strip("_")[:32] or "track"

        fb_payload: Dict[str, Any] = {
            "session_id": session_id,
            "genre_id": genre_clean,
            "signal_type": "take_selected",
            "plan_hash": take_hash,
            "provider_tag": provider_tag,
            "highlighted_tracks": [track_clean],
            "edit_deltas": [
                {
                    "target_role": role_token,
                    "notes": note_str,
                }
            ],
        }
        if rating_value == 1:
            fb_payload["binary_label"] = 1
            fb_payload["chosen_plan_hash"] = take_hash
        elif rating_value == -1:
            fb_payload["binary_label"] = -1
            fb_payload["rejected_plan_hash"] = take_hash
        # For rating_value == 0 ("clear"), leave binary_label/chosen/rejected unset (neutral)

        memory_store = getattr(bridge, "memory_store", None)
        if memory_store is not None and hasattr(memory_store, "record_producer_feedback"):
            rec = memory_store.record_producer_feedback(fb_payload)
            agg = (
                memory_store.aggregate_producer_feedback(genre_id=str(rec.get("genre_id", "")))
                if hasattr(memory_store, "aggregate_producer_feedback")
                else {"total_signals": 1}
            )
        else:
            from ..agent_runtime.memory import ProducerFeedbackStore

            store = ProducerFeedbackStore()
            rec = store.record_producer_feedback(fb_payload)
            agg = store.aggregate(genre_id=str(rec.get("genre_id", "")))

        return {
            "ok": True,
            "schema_version": SCHEMA_VERSION,
            "status": "ok",
            "recorded": True,
            "feedback_id": rec["feedback_id"],
            "genre_id": rec["genre_id"],
            "track": track_clean,
            "take_id": take_id_clean,
            "rating": rating_label,
            "rating_value": rating_value,
            "signal_type": rec["signal_type"],
            "binary_label": rec.get("binary_label"),
            "plan_hash": rec.get("plan_hash"),
            "chosen_plan_hash": rec.get("chosen_plan_hash"),
            "rejected_plan_hash": rec.get("rejected_plan_hash"),
            "variation_type": variation_clean,
            "seed": seed_val,
            "bpm": bpm_val,
            "genre_signal_count": int(agg.get("total_signals", 1)),
        }

    # -- Unified Instrument Catalog handlers (Slice 10A — catalog.v1) -----

    def _get_instrument_catalog(self) -> Any:
        """Lazy-init and return the shared ``InstrumentCatalog`` instance."""
        with self._catalog_lock:
            if self._instrument_catalog is None:
                from ..instrument_catalog import InstrumentCatalog

                self._instrument_catalog = InstrumentCatalog(auto_load=True)
            return self._instrument_catalog

    def _handle_catalog_summary(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Return a compact family-grouped catalog summary for AI Planner / UI.

        Params:
            genre (str): Optional genre hint to prioritize matching instruments.
            max_per_family (int): Max items returned per family (default 6).
            refresh (bool): If true, run ``refresh_if_changed()`` before summarizing.
        """
        catalog = self._get_instrument_catalog()
        if self._parse_bool(params.get("refresh"), False):
            catalog.refresh_if_changed()
        genre = str(params.get("genre", "") or "")
        raw_max = params.get("max_per_family", 6)
        try:
            max_per_family = max(1, int(raw_max))
        except (TypeError, ValueError):
            max_per_family = 6
        summary = catalog.get_ai_catalog_summary(
            genre=genre,
            max_per_family=max_per_family,
        )
        return {"ok": True, **summary}

    def _handle_catalog_import(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Import a pack folder/file into ``catalog.v1`` (Zero-Copy or Copy-Into-Library).

        Params:
            path (str): Required path to pack folder or instrument file.
            copy_into_library (bool): Copy into Apollo library before indexing (default False).
            library_root (str): Optional custom library root directory.
        """
        raw_path = params.get("path")
        if not raw_path or not isinstance(raw_path, str):
            raise TypeError("Missing required param: path")

        copy_into_library = self._parse_bool(params.get("copy_into_library"), False)
        library_root = params.get("library_root")
        catalog = self._get_instrument_catalog()
        result = catalog.import_source(
            raw_path,
            copy_into_library=copy_into_library,
            library_root=str(library_root) if library_root else None,
        )
        return {"ok": True, **result}

    def _handle_catalog_search(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Search catalog items by text query, family, role, or source type.

        Params:
            query (str): Optional search query.
            family (str): Optional canonical family filter (or ``"Analog"`` / ``"VST3"``).
            role (str): Optional canonical role filter.
            source_type (str): Optional source type filter (e.g. ``"vst3"``, ``"apollo_analog"``).
            favorites_only (bool): Optional favorites-only flag.
            limit (int): Maximum results (default 100).
        """
        catalog = self._get_instrument_catalog()
        query = str(params.get("query", "") or "")
        family = str(params.get("family", "") or "")
        role = str(params.get("role", "") or "")
        source_type = str(params.get("source_type", "") or "")
        favorites_only = self._parse_bool(params.get("favorites_only"), False)
        raw_limit = params.get("limit", 100)
        try:
            limit = max(1, int(raw_limit))
        except (TypeError, ValueError):
            limit = 100

        items = catalog.search(
            query=query,
            family=family,
            role=role,
            source_type=source_type,
            favorites_only=favorites_only,
            limit=limit,
        )
        return {
            "ok": True,
            "count": len(items),
            "items": [it.to_dict() for it in items],
        }

    def _handle_catalog_retag(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Persist user overrides for an instrument across future rescans.

        Params:
            instrument_id (str): Required catalog item ID.
            family (str): Optional canonical family override.
            canonical_role (str): Optional canonical role override.
            display_name (str): Optional display name override.
            tags (list[str]): Optional tags list override.
            favorite (bool): Optional favorite flag.
            pinned_role (str): Optional role pin (Priority 1 routing).
        """
        instrument_id = params.get("instrument_id") or params.get("id")
        if not instrument_id or not isinstance(instrument_id, str):
            raise TypeError("Missing required param: instrument_id")

        family = params.get("family")
        canonical_role = params.get("canonical_role")
        display_name = params.get("display_name")
        tags = params.get("tags")
        if tags is not None and not isinstance(tags, list):
            raise TypeError("Invalid param: tags must be a list of strings")
        favorite = (
            self._parse_bool(params.get("favorite"))
            if "favorite" in params and params.get("favorite") is not None
            else None
        )
        pinned_role = (
            str(params.get("pinned_role") or "")
            if "pinned_role" in params and params.get("pinned_role") is not None
            else None
        )

        catalog = self._get_instrument_catalog()
        item = catalog.retag(
            instrument_id,
            family=str(family) if family is not None else None,
            canonical_role=str(canonical_role) if canonical_role is not None else None,
            display_name=str(display_name) if display_name is not None else None,
            tags=[str(t) for t in tags] if tags is not None else None,
            favorite=favorite,
            pinned_role=pinned_role,
        )
        return {
            "ok": True,
            "item": item.to_dict(),
            "override": catalog.user_overrides.get(instrument_id, {}),
        }

    def _handle_catalog_resolve_role(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Resolve the default instrument for a track role using priority routing.

        Params:
            role (str): Required canonical role or family name.
            genre (str): Optional genre context.
            track_name (str): Optional track name context.
        """
        role = params.get("role")
        if not role or not isinstance(role, str):
            raise TypeError("Missing required param: role")

        genre = str(params.get("genre", "") or "")
        track_name = str(params.get("track_name", "") or "")
        catalog = self._get_instrument_catalog()
        resolved = catalog.resolve_default_for_role(
            role=role,
            genre=genre,
            track_name=track_name,
        )
        return {
            "ok": True,
            "role": role,
            "genre": genre,
            "track_name": track_name,
            "resolved": resolved.to_dict() if resolved is not None else None,
            "fallback": "gm_sf2" if resolved is None else None,
        }

    def _handle_catalog_register_vst3(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Register/sync scanned VST3 instrument plugins into ``catalog.v1``.

        Params:
            plugins (list[dict]): Required list of scanned VST3 plugin descriptors,
                each with ``{id, display_name, manufacturer, category, file_or_identifier}``.
        """
        plugins = params.get("plugins")
        if not isinstance(plugins, list):
            raise TypeError(
                "Missing or invalid required param: plugins (must be a list of plugin dicts)"
            )
        for idx, entry in enumerate(plugins):
            if not isinstance(entry, dict):
                raise TypeError(
                    f"Invalid param: plugins[{idx}] must be an object/dict"
                )

        catalog = self._get_instrument_catalog()
        vst3_count = catalog.upsert_vst3_plugins(plugins)
        catalog.save()
        vst3_items = [it.to_dict() for it in catalog.get_vst3_instruments()]
        return {
            "ok": True,
            "vst3_count": vst3_count,
            "total_items": len(catalog.items),
            "items": vst3_items,
        }

    # -- Neural Stem Provider handlers (Slice 12 — neural_stem_v1) --------

    def _get_neural_stem_provider(self) -> Any:
        """Return injected test provider or construct ``NeuralStemProvider`` from saved config."""
        with self._stem_lock:
            if self._neural_stem_provider is not None:
                return self._neural_stem_provider
        from ..synthesizers.neural_stem import NeuralStemProvider

        return NeuralStemProvider.from_saved_config(config_path=self._stem_config_path)

    def _handle_stems_probe(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Probe the active audio-native neural stem backend (``stems/probe``)."""
        _ = params
        provider = self._get_neural_stem_provider()
        probe = provider.probe()
        probe_dict = (
            probe.to_schema_dict()
            if hasattr(probe, "to_schema_dict")
            else dict(probe)
        )
        return {"ok": True, **probe_dict}

    def _handle_stems_configure(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Persist neural stem backend configuration (``stems/configure``).

        Never returns raw ``api_key``; preserves existing ``api_key`` when
        omitted or empty unless ``clear_api_key=True``.
        """
        from apollo_colab_kit.schemas.neural_stem import STEM_BACKENDS, StemBackendLiteral
        from ..synthesizers.neural_stem import (
            NeuralStemProvider,
            StemProviderConfig,
            load_stem_provider_config,
            save_stem_provider_config,
        )

        raw_backend = params.get("backend")
        if not isinstance(raw_backend, str) or not raw_backend.strip():
            raise TypeError("Missing required param: backend")
        backend_clean = raw_backend.strip().lower()
        if backend_clean not in STEM_BACKENDS:
            raise TypeError(
                f"Invalid param: backend={backend_clean!r} (expected one of {list(STEM_BACKENDS)})"
            )

        existing = load_stem_provider_config(
            config_path=self._stem_config_path,
            apply_env_overrides=False,
        )

        clear_api_key = self._parse_bool(params.get("clear_api_key"), False)
        raw_api_key = params.get("api_key")
        if clear_api_key:
            effective_api_key = ""
        elif isinstance(raw_api_key, str) and raw_api_key.strip():
            effective_api_key = raw_api_key.strip()
        else:
            effective_api_key = existing.api_key

        if "endpoint_url" in params and params.get("endpoint_url") is not None:
            endpoint_url = str(params.get("endpoint_url")).strip()
        else:
            endpoint_url = existing.endpoint_url

        raw_model_id = params.get("model_id")
        if isinstance(raw_model_id, str) and raw_model_id.strip():
            model_id = raw_model_id.strip()
        else:
            model_id = existing.model_id

        raw_license_id = params.get("license_id")
        if isinstance(raw_license_id, str) and raw_license_id.strip():
            license_id = raw_license_id.strip()
        else:
            license_id = existing.license_id if existing.backend == backend_clean else ""

        new_cfg = StemProviderConfig(
            backend=cast(StemBackendLiteral, backend_clean),
            endpoint_url=endpoint_url,
            api_key=effective_api_key,
            model_id=model_id,
            license_id=license_id,
            timeout_seconds=existing.timeout_seconds,
            probe_timeout_seconds=existing.probe_timeout_seconds,
        )
        save_stem_provider_config(new_cfg, config_path=self._stem_config_path)

        probe = NeuralStemProvider(new_cfg).probe()
        probe_dict = (
            probe.to_schema_dict()
            if hasattr(probe, "to_schema_dict")
            else dict(probe)
        )
        redacted_cfg = new_cfg.to_redacted_dict()
        redacted_cfg.pop("api_key", None)
        return {
            "ok": True,
            "probe": probe_dict,
            "config": redacted_cfg,
        }

    def _handle_stems_generate(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Validate ``NeuralStemRequestV1``, prepare conditioning WAV if present, and generate stem."""
        from pydantic import ValidationError
        from apollo_colab_kit.schemas.neural_stem import NeuralStemRequestV1
        from ..synthesizers.neural_stem import (
            extract_conditioning_bed_wav,
            prepare_prewindowed_conditioning_wav,
        )

        if not params.get("role"):
            raise TypeError("Missing required param: role")
        if not params.get("prompt"):
            raise TypeError("Missing required param: prompt")

        # Handler-only flags (never passed into frozen NeuralStemRequestV1 schema)
        conditioning_prewindowed = self._parse_bool(
            params.get("conditioning_prewindowed"), False
        )
        raw_conditioning_mode = params.get("conditioning_mode")
        conditioning_mode: Optional[str] = (
            str(raw_conditioning_mode).strip()
            if raw_conditioning_mode is not None and str(raw_conditioning_mode).strip()
            else None
        )

        req_payload: Any = {
            "request_id": str(params.get("request_id") or f"stem_{uuid.uuid4().hex[:10]}"),
            "role": str(params["role"]).strip().lower(),
            "prompt": str(params["prompt"]).strip(),
        }
        optional_fields = (
            "genre",
            "bpm",
            "key",
            "mode",
            "start_bar",
            "duration_bars",
            "duration_seconds",
            "conditioning_audio_path",
            "conditioning_audio_base64",
            "conditioning_mix_level",
            "seed",
            "sample_rate",
            "guidance_scale",
        )
        for field_name in optional_fields:
            val = params.get(field_name)
            if val is None:
                continue
            if field_name in ("genre", "key", "mode", "conditioning_audio_path", "conditioning_audio_base64"):
                text_val = str(val).strip()
                if text_val or field_name == "genre":
                    req_payload[field_name] = text_val
            else:
                req_payload[field_name] = val

        temp_cond_path: Optional[Path] = None
        stem_req: Any = None
        updated_payload: Any = None
        provider: Any = None
        resp: Any = None

        try:
            try:
                stem_req = NeuralStemRequestV1.model_validate(req_payload)
            except ValidationError as exc:
                raise TypeError(f"Invalid NeuralStemRequestV1: {exc}") from exc
            # Drop raw dict copy (which may carry multi-MB conditioning_audio_base64)
            req_payload = None

            raw_out_dir = str(params.get("output_dir") or self.config.default_output_dir or "").strip()
            if raw_out_dir:
                out_dir = Path(raw_out_dir)
            else:
                out_dir = Path(__file__).resolve().parents[2] / "output" / "neural_stems"
            out_dir.mkdir(parents=True, exist_ok=True)

            # Keep temp conditioning slices strictly out of out_dir (RecentFilesPanel skips _runtime/)
            bed_temp_dir = out_dir.parent / "_runtime" / "stem_beds"

            if (
                stem_req.conditioning_audio_path
                and not stem_req.conditioning_audio_base64
                and Path(stem_req.conditioning_audio_path).is_file()
            ):
                cond_slice_path = (
                    bed_temp_dir
                    / f"_cond_{stem_req.request_id}_bar{stem_req.start_bar}.wav"
                )
                if conditioning_prewindowed:
                    cond_path_to_use, created_temp = prepare_prewindowed_conditioning_wav(
                        source_wav_path=stem_req.conditioning_audio_path,
                        duration_bars=stem_req.duration_bars,
                        bpm=stem_req.bpm,
                        temp_output_path=cond_slice_path,
                    )
                    if created_temp:
                        temp_cond_path = cond_path_to_use
                        updated_payload = stem_req.model_dump(mode="python")
                        updated_payload["conditioning_audio_path"] = str(cond_path_to_use)
                        stem_req = NeuralStemRequestV1.model_validate(updated_payload)
                        updated_payload = None
                else:
                    sliced = extract_conditioning_bed_wav(
                        source_wav_path=stem_req.conditioning_audio_path,
                        start_bar=stem_req.start_bar,
                        duration_bars=stem_req.duration_bars,
                        bpm=stem_req.bpm,
                        output_wav_path=cond_slice_path,
                    )
                    if sliced is not None:
                        temp_cond_path = sliced
                        updated_payload = stem_req.model_dump(mode="python")
                        updated_payload["conditioning_audio_path"] = str(sliced)
                        stem_req = NeuralStemRequestV1.model_validate(updated_payload)
                        updated_payload = None

            provider = self._get_neural_stem_provider()
            provider_cfg = getattr(provider, "config", None)
            if (
                provider_cfg is not None
                and getattr(provider_cfg, "backend", "") == "local_gpu_http"
                and self._stem_server_manager is not None
            ):
                srv_status = self._stem_server_manager.get_status(config=provider_cfg)
                if (
                    srv_status.get("is_loopback")
                    and (not srv_status.get("available") or bool(srv_status.get("server_stale")))
                    and srv_status.get("local_install_detected")
                ):
                    self._stem_server_manager.ensure_started(
                        preload=True,
                        wait_for_http_seconds=15.0,
                        wait_for_ready_seconds=90.0,
                        config=provider_cfg,
                    )
            if conditioning_mode is not None:
                resp = provider.generate_stem(
                    stem_req,
                    output_dir=out_dir,
                    conditioning_mode=conditioning_mode,
                )
            else:
                resp = provider.generate_stem(stem_req, output_dir=out_dir)

            resp_dict = (
                resp.to_schema_dict()
                if hasattr(resp, "to_schema_dict")
                else dict(resp)
            )
            is_ok = (getattr(resp, "status", None) or resp_dict.get("status")) == "ok"
            result_payload: Dict[str, Any] = {"ok": bool(is_ok), **resp_dict}
            last_purity = getattr(provider, "last_purity_report", None)
            if is_ok and last_purity is not None and hasattr(last_purity, "to_dict"):
                purity_info = dict(last_purity.to_dict())
                purity_info["cleanup_actions"] = list(
                    getattr(provider, "last_purity_cleanup_actions", []) or []
                )
                result_payload["purity"] = purity_info
            return result_payload
        finally:
            if temp_cond_path is not None:
                try:
                    if temp_cond_path.exists():
                        temp_cond_path.unlink()
                except OSError:
                    pass
            req_payload = None
            stem_req = None
            updated_payload = None
            provider = None
            resp = None
            _reclaim_job_memory(reason="stems_generate")

    # -- Local GPU Stem Server Lifecycle handlers (Slice 16A) -------------

    def _handle_stems_server_status(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Return non-blocking status of the local GPU ACE-Step stem server."""
        _ = params
        return dict(self._stem_server_manager.get_status())

    def _handle_stems_start_local(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Idempotently start the local loopback ACE-Step GPU server."""
        preload = self._parse_bool(params.get("preload"), True)
        raw_http_wait = params.get("wait_for_http_seconds", 15.0)
        raw_ready_wait = params.get("wait_for_ready_seconds", 0.0)
        try:
            wait_http = max(0.0, float(raw_http_wait)) if not isinstance(raw_http_wait, bool) else 15.0
            wait_ready = max(0.0, float(raw_ready_wait)) if not isinstance(raw_ready_wait, bool) else 0.0
        except (TypeError, ValueError) as exc:
            raise TypeError(f"Invalid wait timeout parameter: {exc}") from exc
        return dict(
            self._stem_server_manager.ensure_started(
                preload=preload,
                wait_for_http_seconds=wait_http,
                wait_for_ready_seconds=wait_ready,
            )
        )

    def _handle_stems_stop_local(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Stop the local GPU stem server (refuses external servers unless force=True)."""
        force = self._parse_bool(params.get("force"), False)
        return dict(self._stem_server_manager.stop_local(force=force))

    def _handle_stems_offload_vram(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Request immediate GPU VRAM offload while keeping the HTTP server alive."""
        _ = params
        return dict(self._stem_server_manager.offload_vram())

    def _handle_stems_set_idle_policy(self, params: Dict[str, Any]) -> Dict[str, Any]:
        """Update idle VRAM offload timeout and/or extend the active idle countdown live."""
        raw_idle = params.get("idle_offload_seconds")
        raw_extend = params.get("extend_seconds")

        idle_val: Optional[int] = None
        if raw_idle is not None:
            if isinstance(raw_idle, bool):
                raise TypeError("idle_offload_seconds must be an integer >= 0")
            try:
                idle_val = int(raw_idle)
            except (TypeError, ValueError) as exc:
                raise TypeError(f"Invalid idle_offload_seconds: {raw_idle!r}") from exc
            if idle_val < 0:
                raise TypeError("idle_offload_seconds must be >= 0")

        extend_val: Optional[int] = None
        if raw_extend is not None:
            if isinstance(raw_extend, bool):
                raise TypeError("extend_seconds must be an integer >= 0")
            try:
                extend_val = int(raw_extend)
            except (TypeError, ValueError) as exc:
                raise TypeError(f"Invalid extend_seconds: {raw_extend!r}") from exc
            if extend_val < 0:
                raise TypeError("extend_seconds must be >= 0")

        return dict(
            self._stem_server_manager.set_idle_policy(
                idle_offload_seconds=idle_val,
                extend_seconds=extend_val,
            )
        )

    # ------------------------------------------------------------------
    # Internal helpers
    # ------------------------------------------------------------------

    @staticmethod
    def _parse_bool(value: Any, default: bool = False) -> bool:
        if value is None:
            return default
        if isinstance(value, bool):
            return value
        if isinstance(value, (int, float)):
            return bool(value)
        if isinstance(value, str):
            low = value.strip().lower()
            if low in {"1", "true", "yes", "on"}:
                return True
            if low in {"0", "false", "no", "off"}:
                return False
        return default

    @staticmethod
    def _parse_positive_float(value: Any) -> Optional[float]:
        if value is None or isinstance(value, bool):
            return None
        try:
            f = float(value)
            return f if f > 0.0 else None
        except (TypeError, ValueError):
            return None

    @staticmethod
    def _parse_genre_mix(value: Any) -> Optional[Dict[str, Any]]:
        if value is None:
            return None
        if isinstance(value, str):
            text = value.strip()
            if not text:
                return None
            try:
                value = json.loads(text)
            except Exception:
                return None
        if isinstance(value, dict) and (value.get("base_genre") or value.get("slots")):
            return dict(value)
        return None

    def _build_generation_request(
        self,
        params: Dict[str, Any],
    ) -> GenerationRequest:
        """Construct a ``GenerationRequest`` from JSON-RPC params."""
        prompt = params.get("prompt")
        if not prompt:
            raise TypeError("Missing required param: prompt")

        score_plan = params.get("score_plan")
        if isinstance(score_plan, str):
            try:
                score_plan = json.loads(score_plan)
            except Exception:
                score_plan = None
        if score_plan is not None and not isinstance(score_plan, dict):
            score_plan = None

        raw_options = params.get("options", {})
        options: Dict[str, Any] = dict(raw_options) if isinstance(raw_options, dict) else {}
        for k in ("neural_planner", "use_neural_planner", "planner_provider", "planner_provider_label"):
            if k in params and (k not in options or options.get(k) in (None, "")):
                options[k] = params.get(k)

        # Unclamped bar parsing up to 256 (0 = Auto/Prompt; default 8 when omitted)
        raw_bars = params.get(
            "duration_bars",
            params.get("bars", options.get("duration_bars", options.get("bars", 8))),
        )
        if isinstance(raw_bars, str) and raw_bars.strip().lower() in {"", "auto", "none", "prompt"}:
            duration_bars = 0
        else:
            try:
                duration_bars = int(raw_bars)
            except (TypeError, ValueError):
                duration_bars = 8
        if duration_bars > 0:
            duration_bars = max(1, min(duration_bars, 256))
        else:
            duration_bars = 0

        # Additive Slice 5B/6.5 duration_seconds, explicit_duration, vocal_pocket, genre_mix
        duration_seconds = self._parse_positive_float(params.get("duration_seconds"))
        if duration_seconds is None:
            duration_seconds = self._parse_positive_float(options.get("duration_seconds"))
        if duration_seconds is not None and "duration_seconds" not in options:
            options["duration_seconds"] = duration_seconds

        explicit_duration = (
            self._parse_bool(params.get("explicit_duration"), False)
            or self._parse_bool(options.get("explicit_duration"), False)
            or self._parse_bool(options.get("duration_override_explicit"), False)
        )
        if explicit_duration and "explicit_duration" not in options:
            options["explicit_duration"] = True

        raw_vocal_pocket = params.get("vocal_pocket", options.get("vocal_pocket"))
        if isinstance(raw_vocal_pocket, dict):
            vocal_pocket = self._parse_bool(raw_vocal_pocket.get("enabled"), True)
            if "vocal_pocket" not in options:
                options["vocal_pocket"] = dict(raw_vocal_pocket)
        else:
            vocal_pocket = self._parse_bool(raw_vocal_pocket, False)
            if vocal_pocket and "vocal_pocket" not in options:
                options["vocal_pocket"] = True

        genre_mix = self._parse_genre_mix(params.get("genre_mix"))
        if genre_mix is None:
            genre_mix = self._parse_genre_mix(options.get("genre_mix"))
        if genre_mix is not None and "genre_mix" not in options:
            options["genre_mix"] = dict(genre_mix)

        return GenerationRequest(
            prompt=prompt,
            request_id=params.get("request_id", str(uuid.uuid4())[:8]),
            schema_version=int(params.get("schema_version", SCHEMA_VERSION)),
            genre=params.get("genre", ""),
            bpm=int(params.get("bpm", 0)),
            key=params.get("key", ""),
            mode=params.get("mode", ""),
            duration_bars=duration_bars,
            duration_seconds=duration_seconds,
            explicit_duration=explicit_duration,
            vocal_pocket=vocal_pocket,
            genre_mix=genre_mix,
            output_dir=params.get("output_dir", self.config.default_output_dir or ""),
            instruments=params.get("instruments", list(self.config.instrument_paths)),
            soundfont=params.get("soundfont", self.config.default_soundfont or ""),
            render_audio=params.get("render_audio", self.config.auto_render_audio),
            export_stems=params.get("export_stems", self.config.auto_export_stems),
            export_mpc=params.get("export_mpc", self.config.auto_export_mpc),
            reference_url=params.get("reference_url", ""),
            reference_bpm=int(params.get("reference_bpm", 0) or 0),
            reference_key=params.get("reference_key", ""),
            reference_genre=params.get("reference_genre", ""),
            template=params.get("template", ""),
            verbose=bool(params.get("verbose", self.config.verbose)),
            num_takes=int(params.get("num_takes", 1)),
            take_variation=params.get("take_variation", ""),
            options=options,
            score_plan=score_plan,
        )

    def _create_httpd(self) -> None:
        """Create and configure the underlying ThreadingHTTPServer."""
        self._httpd = _ExclusiveThreadingHTTPServer(
            (self.host, self.port),
            _JSONRPCRequestHandler,
        )
        self.port = int(self._httpd.server_address[1])
        self._httpd.daemon_threads = True
        # Attach a back-reference so the handler can reach the dispatcher
        self._httpd.rpc_server = self  # type: ignore[attr-defined]
        self._httpd.verbose = self.verbose  # type: ignore[attr-defined]

    # -- Worker callbacks --------------------------------------------------

    def _on_progress(self, step: str, percent: float, message: str) -> None:
        """Called by GenerationWorker on progress updates."""
        try:
            task_id = getattr(self._worker, "_current_task_id", None)
            if task_id:
                with self._progress_lock:
                    prev = self._progress.get(task_id, {})
                    self._store_progress_locked(
                        task_id,
                        {
                            "step": step,
                            "percent": percent,
                            "message": message,
                            "request_id": prev.get("request_id", ""),
                        },
                    )
        except Exception:
            pass  # Keep progress best-effort
        if self.verbose:
            logger.debug("Progress: %s %.0f%% — %s", step, percent * 100, message)

    def _on_complete(self, result: GenerationResult) -> None:
        """Called by GenerationWorker when a task finishes."""
        result_dict = result.to_dict()
        self._store_result(result.task_id, result_dict)
        self._store_progress(
            result.task_id,
            {
                "request_id": result.request_id,
                "step": "complete",
                "percent": 1.0,
                "message": "Generation complete",
            },
        )

        # Try to capture the session graph from the last generation
        self._try_capture_session_graph(result)

        logger.info(
            "Task %s completed (success=%s, duration=%.1fs)",
            result.task_id,
            result.success,
            result.duration,
        )

    def _on_error(self, error_code: int, message: str) -> None:
        """Called by GenerationWorker on non-result errors."""
        logger.error("Worker error %d: %s", error_code, message)

    def _try_capture_session_graph(self, result: GenerationResult) -> None:
        """Attempt to load the SessionGraph from the generation output.

        The session manifest is written alongside the MIDI file by
        ``main.run_generation()``.
        """
        if not result.success or not result.midi_path:
            return

        try:
            from pathlib import Path as _Path

            midi_p = _Path(result.midi_path)
            manifest = midi_p.parent / "session_manifest.json"
            if manifest.exists():
                # Lazy import
                from ..session_graph import SessionGraph

                data = json.loads(manifest.read_text(encoding="utf-8"))
                with self._session_lock:
                    self._session_graph = SessionGraph.from_dict(data)
                logger.debug("Captured SessionGraph from %s", manifest)
        except Exception as exc:
            logger.debug("Could not capture SessionGraph: %s", exc)


# ---------------------------------------------------------------------------
# Convenience entry point
# ---------------------------------------------------------------------------

def run_jsonrpc_server(
    host: str = "127.0.0.1",
    port: int = 8765,
    verbose: bool = False,
) -> None:
    """Start the JSON-RPC server (blocking).

    Args:
        host: Bind address (default ``127.0.0.1``).
        port: TCP port (default ``8765``).
        verbose: Enable debug logging.
    """
    if verbose:
        logging.basicConfig(
            level=logging.DEBUG,
            format="%(asctime)s [%(name)s] %(levelname)s: %(message)s",
        )
    else:
        logging.basicConfig(
            level=logging.INFO,
            format="%(asctime)s [%(name)s] %(levelname)s: %(message)s",
        )

    config = ServerConfig(verbose=verbose)
    server = MusicGenJSONRPCServer(config=config, host=host, port=port)
    server.start()


# ---------------------------------------------------------------------------
# Standalone entry
# ---------------------------------------------------------------------------

if __name__ == "__main__":
    import argparse

    parser = argparse.ArgumentParser(
        description="MUSE AI Music Generator — JSON-RPC 2.0 Server",
    )
    parser.add_argument(
        "--host",
        default="127.0.0.1",
        help="Bind address (default: 127.0.0.1)",
    )
    parser.add_argument(
        "--port", "-p",
        type=int,
        default=8765,
        help="TCP port (default: 8765)",
    )
    parser.add_argument(
        "--verbose", "-v",
        action="store_true",
        help="Enable debug logging",
    )
    args = parser.parse_args()

    run_jsonrpc_server(host=args.host, port=args.port, verbose=args.verbose)
