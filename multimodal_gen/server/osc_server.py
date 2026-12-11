"""
OSC Server Module

Main OSC server implementation for JUCE ↔ Python communication.
Handles incoming OSC messages and dispatches responses.
"""

from __future__ import annotations

import json
import logging
from logging.handlers import RotatingFileHandler
import math
import re
import signal
import sys
import tempfile
import threading
import time
import uuid
from pathlib import Path
from typing import Any, Callable, Dict, List, Optional, Set, Tuple
import dataclasses
from enum import Enum

try:
    import numpy as _np
except ImportError:
    _np = None

try:
    from pythonosc import dispatcher, osc_server, udp_client
    from pythonosc.osc_message_builder import OscMessageBuilder
    OSC_AVAILABLE = True
except ImportError:
    OSC_AVAILABLE = False

from .config import (
    ServerConfig,
    OSCAddresses,
    GenerationStep,
    ErrorCode,
    DEFAULT_CONFIG,
    SCHEMA_VERSION,
)
from .worker import (
    GenerationWorker,
    GenerationRequest,
    GenerationResult,
    InstrumentScanWorker,
    build_genre_pack_catalog,
    normalize_result_sections,
    synthesize_prompt_if_blank,
)
from ..agent_runtime.browser_host import BrowserHostServer

# Try to import expansion manager
try:
    from ..expansion_manager import ExpansionManager, create_expansion_manager
    EXPANSION_AVAILABLE = True
except ImportError:
    ExpansionManager = None
    create_expansion_manager = None
    EXPANSION_AVAILABLE = False


_TAKE_TRACK_RE = re.compile(r"^(?P<original>.+)_Take_(?P<take>\d+)$")
_COMP_TRACK_RE = re.compile(r"^(?P<original>.+)_Comp$")
_TAKE_ID_RE = re.compile(r"^take(?:[\s_-]+)?(?P<take>\d+)$", re.IGNORECASE)
_TAKE_PAREN_SUFFIX_RE = re.compile(r"\s*\(\s*take\s+\d+\s*\)$", re.IGNORECASE)

_TRACK_ROLE_ALIASES: Dict[str, str] = {
    "drums": "drums",
    "drum": "drums",
    "drum_kit": "drums",
    "kit": "drums",
    "perc": "drums",
    "percussion": "drums",
    "beat": "drums",
    "rhythm": "drums",
    "bass": "bass",
    "808": "bass",
    "sub": "bass",
    "sub_bass": "bass",
    "synth_bass": "bass",
    "electric_bass": "bass",
    "upright_bass": "bass",
    "bassline": "bass",
    "chords": "chords",
    "chord": "chords",
    "keys": "chords",
    "key": "chords",
    "piano": "chords",
    "epiano": "chords",
    "electric_piano": "chords",
    "rhodes": "chords",
    "wurlitzer": "chords",
    "harmony": "chords",
    "clav": "chords",
    "clavinet": "chords",
    "guitar": "chords",
    "lead": "lead",
    "melody": "lead",
    "solo": "lead",
    "synth_lead": "lead",
    "whine": "lead",
    "whine_lead": "lead",
    "flute": "lead",
    "sax": "lead",
    "saxophone": "lead",
    "trumpet": "lead",
    "pad": "pad",
    "pads": "pad",
    "atmosphere": "pad",
    "atmo": "pad",
    "organ": "pad",
    "choir": "pad",
    "brass": "pad",
    "brass_stabs": "pad",
    "texture": "pad",
    "synth_pad": "pad",
    "strings": "strings",
    "string": "strings",
    "violin": "strings",
    "cello": "strings",
    "krar": "strings",
    "masinko": "strings",
    "harp": "strings",
    "orchestra": "strings",
    "vocal": "vocal",
    "vocals": "vocal",
    "vox": "vocal",
    "voice": "vocal",
}


def _to_jsonable(obj: Any) -> Any:
    """Recursively convert dataclasses, Enums, Paths, and NumPy values to strict JSON primitives.

    Non-finite floats (NaN, +Inf, -Inf) are sanitized to None so strict JSON serialization
    (``allow_nan=False``) never fails.
    """
    if obj is None or isinstance(obj, str):
        return obj
    if _np is not None:
        if isinstance(obj, _np.generic):
            return _to_jsonable(obj.item())
        if isinstance(obj, _np.ndarray):
            return [_to_jsonable(v) for v in obj.tolist()]
    if isinstance(obj, bool):
        return obj
    if isinstance(obj, int):
        return int(obj)
    if isinstance(obj, float):
        return None if (math.isnan(obj) or math.isinf(obj)) else float(obj)
    if isinstance(obj, Path):
        return str(obj)
    if isinstance(obj, Enum):
        return _to_jsonable(obj.value)
    if dataclasses.is_dataclass(obj) and not isinstance(obj, type):
        return {f.name: _to_jsonable(getattr(obj, f.name)) for f in dataclasses.fields(obj)}
    if isinstance(obj, dict):
        return {str(k): _to_jsonable(v) for k, v in obj.items()}
    if isinstance(obj, (list, tuple)):
        return [_to_jsonable(v) for v in obj]
    return obj


def _finite_float(val: Any, default: float = 0.0) -> float:
    """Coerce a numeric value (including NumPy scalars) to a finite Python float."""
    if val is None or isinstance(val, bool):
        return default
    if _np is not None and isinstance(val, _np.generic):
        val = val.item()
        if isinstance(val, bool):
            return default
    try:
        f = float(val)
        return default if (math.isnan(f) or math.isinf(f)) else f
    except (TypeError, ValueError):
        return default


def _detect_missing_optional_dependency(exc: BaseException) -> Tuple[str, str]:
    """Identify a known optional analysis dependency and its ``pip install`` hint."""
    mod_name = str(getattr(exc, "name", "") or "").strip().lower()
    err_text = str(exc).lower()

    known: Tuple[Tuple[Tuple[str, ...], str, str], ...] = (
        (("soundfile",), "soundfile", "pip install soundfile"),
        (("yt-dlp", "yt_dlp", "ytdlp"), "yt-dlp", "pip install yt-dlp"),
        (("librosa",), "librosa", "pip install librosa"),
        (("mido",), "mido", "pip install mido"),
    )
    for tokens, dep, cmd in known:
        if mod_name and any(tok == mod_name or mod_name.startswith(f"{tok}.") for tok in tokens):
            return dep, cmd
    for tokens, dep, cmd in known:
        if any(tok in err_text for tok in tokens):
            return dep, cmd
    if mod_name:
        pkg = mod_name.split(".")[0].replace("_", "-")
        return pkg, f"pip install {pkg}"
    return "optional dependency", str(exc)


def _build_analyze_result_payload(
    *,
    request_id: str,
    schema_version: int,
    source_kind: str,
    analyzer: str,
    raw_analysis: Any,
    source_ref: str,
    prompt_hints: str,
    generation_params: Optional[Dict[str, Any]] = None,
    warnings: Optional[List[str]] = None,
) -> Dict[str, Any]:
    """Build a unified, strict-JSON `/analyze_result` payload for all analyzer branches.

    Preserves all native `file_analysis` / `reference_analyzer` fields while guaranteeing
    every canonical JUCE `AnalyzeResult::fromJson` key (`bpm`, `bpm_confidence`, `key`,
    `mode`, `key_confidence`, `estimated_genre`, `genre_confidence`, `style_tags`,
    `source_url`) and top-level routing metadata (`analyzer`, `source_kind`,
    `prompt_hints`, `generation_params`, `warnings`).
    """
    sanitized = _to_jsonable(raw_analysis)
    analysis_dict: Dict[str, Any] = dict(sanitized) if isinstance(sanitized, dict) else {}
    raw_extra = analysis_dict.get("extra")
    extra: Dict[str, Any] = raw_extra if isinstance(raw_extra, dict) else {}

    bpm = _finite_float(
        analysis_dict.get("bpm")
        if analysis_dict.get("bpm") is not None
        else analysis_dict.get("bpm_estimate"),
        0.0,
    )
    bpm_confidence = _finite_float(analysis_dict.get("bpm_confidence"), 0.0)
    key = str(analysis_dict.get("key") or analysis_dict.get("key_estimate") or "")
    mode = str(analysis_dict.get("mode") or analysis_dict.get("mode_estimate") or "")
    key_confidence = _finite_float(
        analysis_dict.get("key_confidence")
        if analysis_dict.get("key_confidence") is not None
        else extra.get("key_confidence"),
        0.0,
    )
    estimated_genre = str(
        analysis_dict.get("estimated_genre") or analysis_dict.get("detected_genre") or ""
    )
    genre_confidence = _finite_float(
        analysis_dict.get("genre_confidence")
        if analysis_dict.get("genre_confidence") is not None
        else extra.get("genre_confidence"),
        0.0,
    )

    raw_tags = analysis_dict.get("style_tags")
    if raw_tags is None:
        raw_tags = extra.get("style_tags")
    style_tags: List[str] = (
        [str(tag) for tag in raw_tags if tag is not None and str(tag)]
        if isinstance(raw_tags, (list, tuple))
        else []
    )

    existing_source_url = str(analysis_dict.get("source_url") or "").strip()
    if existing_source_url:
        resolved_source_url = existing_source_url
    elif source_kind == "file" and source_ref:
        resolved_source_url = (
            source_ref
            if source_ref.startswith("file://")
            else f"file://{Path(source_ref).absolute()}"
        )
    else:
        resolved_source_url = source_ref

    analysis_dict["bpm"] = bpm
    analysis_dict["bpm_confidence"] = bpm_confidence
    analysis_dict["key"] = key
    analysis_dict["mode"] = mode
    analysis_dict["key_confidence"] = key_confidence
    analysis_dict["estimated_genre"] = estimated_genre
    analysis_dict["genre_confidence"] = genre_confidence
    analysis_dict["style_tags"] = style_tags
    analysis_dict["source_url"] = resolved_source_url

    gen_params: Dict[str, Any]
    if generation_params is not None:
        gp_sanitized = _to_jsonable(generation_params)
        gen_params = dict(gp_sanitized) if isinstance(gp_sanitized, dict) else {}
    else:
        gen_params = {}
    gen_params["bpm"] = _finite_float(gen_params.get("bpm"), bpm)
    gen_params.setdefault("key", key)
    gen_params.setdefault("mode", mode)
    if estimated_genre and not gen_params.get("genre"):
        gen_params["genre"] = estimated_genre

    resolved_warnings: List[str] = [
        str(w) for w in (warnings or []) if w is not None and str(w)
    ]

    return {
        "request_id": request_id,
        "schema_version": schema_version,
        "success": True,
        "source_kind": source_kind,
        "analyzer": analyzer,
        "analysis": analysis_dict,
        "prompt_hints": str(prompt_hints or ""),
        "generation_params": gen_params,
        "warnings": resolved_warnings,
    }


class MusicGenOSCServer:
    """
    OSC Server for the Multimodal AI Music Generator.
    
    Handles bidirectional communication with JUCE client:
    - Receives generation requests
    - Sends progress updates
    - Sends completion/error notifications
    
    Example:
        ```python
        server = MusicGenOSCServer(config=ServerConfig(verbose=True))
        server.start()  # Blocking - runs until shutdown
        ```
    
    Or with custom callbacks:
        ```python
        server = MusicGenOSCServer()
        server.on_generation_start = lambda req: print(f"Starting: {req.prompt}")
        server.start_async()  # Non-blocking
        
        # Later
        server.stop()
        ```
    """
    
    def __init__(self, config: Optional[ServerConfig] = None, worker: Optional[GenerationWorker] = None):
        """
        Initialize the OSC server.
        
        Args:
            config: Server configuration (uses DEFAULT_CONFIG if None)
        """
        if not OSC_AVAILABLE:
            raise ImportError(
                "python-osc is required for server mode. "
                "Install with: pip install python-osc"
            )
        
        self.config = config or DEFAULT_CONFIG
        
        # OSC components
        self._dispatcher = dispatcher.Dispatcher()
        self._server: Optional[osc_server.ThreadingOSCUDPServer] = None
        self._client: Optional[udp_client.SimpleUDPClient] = None
        
        # Workers
        self._gen_worker: Optional[GenerationWorker] = worker
        self._instrument_worker: Optional[InstrumentScanWorker] = None
        
        # Expansion Manager
        # ExpansionManager is an optional dependency in some environments; keep annotation permissive
        self._expansion_manager: Optional[Any] = None
        if EXPANSION_AVAILABLE and create_expansion_manager is not None:
            # Use factory function to auto-discover expansions in standard locations
            # This finds ../expansions automatically
            self._expansion_manager = create_expansion_manager(auto_scan=True)
        
        # State
        self._running = False
        self._server_thread: Optional[threading.Thread] = None
        self._lock = threading.Lock()
        self._log_lock = threading.Lock()
        self._file_log_handler: Optional[RotatingFileHandler] = None
        self._file_log_path: Optional[Path] = None
        self._current_request_id: Optional[str] = None  # Track current request for correlation
        self._current_fx_chain: Dict[str, Any] = {}     # FX chain configuration for render parity
        # Phase 5.2: persisted control overrides (merged into /generate + /regenerate)
        self._control_overrides: Dict[str, Any] = {}
        self._selected_takes: Dict[str, str] = {}
        self._comp_regions: Dict[str, Any] = {}
        self._pending_generation_request: Optional[GenerationRequest] = None
        self._last_generation_request: Optional[GenerationRequest] = None
        self._last_render_context: Optional[Dict[str, Any]] = None
        self._owned_task_ids: Set[str] = set()
        self._browser_host: Optional[BrowserHostServer] = None
        self._browser_host_lock = threading.Lock()
        
        # Callbacks for external integration (optional)
        self.on_generation_start: Optional[Callable[..., Any]] = None
        self.on_generation_complete: Optional[Callable[..., Any]] = None
        self.on_error: Optional[Callable[..., Any]] = None
        
        # Setup message handlers
        self._setup_handlers()
    
    def _setup_handlers(self):
        """Register OSC message handlers with dispatcher."""
        self._dispatcher.map(OSCAddresses.GENERATE, self._handle_generate)
        self._dispatcher.map(OSCAddresses.CANCEL, self._handle_cancel)
        self._dispatcher.map(OSCAddresses.ANALYZE, self._handle_analyze)
        self._dispatcher.map(OSCAddresses.REGENERATE, self._handle_regenerate)
        self._dispatcher.map(OSCAddresses.FX_CHAIN, self._handle_fx_chain)
        self._dispatcher.map(OSCAddresses.CONTROLS_SET, self._handle_controls_set)
        self._dispatcher.map(OSCAddresses.CONTROLS_CLEAR, self._handle_controls_clear)
        self._dispatcher.map(OSCAddresses.GET_INSTRUMENTS, self._handle_get_instruments)
        self._dispatcher.map("/genres", self._handle_genres)
        self._dispatcher.map(OSCAddresses.PING, self._handle_ping)
        self._dispatcher.map(OSCAddresses.SHUTDOWN, self._handle_shutdown)
        
        # Take management handlers
        self._dispatcher.map(OSCAddresses.SELECT_TAKE, self._handle_select_take)
        self._dispatcher.map(OSCAddresses.COMP_TAKES, self._handle_comp_takes)
        self._dispatcher.map(OSCAddresses.RENDER_TAKE, self._handle_render_take)
        
        # Expansion handlers
        self._dispatcher.map(OSCAddresses.EXPANSION_LIST, self._handle_expansion_list)
        self._dispatcher.map(OSCAddresses.EXPANSION_INSTRUMENTS, self._handle_expansion_instruments)
        self._dispatcher.map(OSCAddresses.EXPANSION_RESOLVE, self._handle_expansion_resolve)
        self._dispatcher.map(OSCAddresses.EXPANSION_IMPORT, self._handle_expansion_import)
        self._dispatcher.map(OSCAddresses.EXPANSION_SCAN, self._handle_expansion_scan)
        self._dispatcher.map(OSCAddresses.EXPANSION_ENABLE, self._handle_expansion_enable)

        # Producer Agent Bridge handlers
        self._dispatcher.map(OSCAddresses.AGENT_CHAT, self._handle_agent_chat)
        self._dispatcher.map(OSCAddresses.AGENT_CANCEL, self._handle_agent_cancel)
        self._dispatcher.map(OSCAddresses.AGENT_PROVIDERS, self._handle_agent_providers)
        self._dispatcher.map(OSCAddresses.AGENT_SETTINGS_GET, self._handle_agent_settings_get)
        self._dispatcher.map(OSCAddresses.AGENT_SETTINGS_UPDATE, self._handle_agent_settings_update)
        self._dispatcher.map(OSCAddresses.AGENT_USAGE_GET, self._handle_agent_usage_get)
        self._dispatcher.map(OSCAddresses.AGENT_USAGE_RESET, self._handle_agent_usage_reset)
        self._dispatcher.map(OSCAddresses.AGENT_MEMORY_GET, self._handle_agent_memory_get)
        self._dispatcher.map(OSCAddresses.AGENT_MEMORY_FEEDBACK, self._handle_agent_memory_feedback)
        self._dispatcher.map(OSCAddresses.AGENT_PROVIDER_PROBE, self._handle_agent_provider_probe)
        self._dispatcher.map(OSCAddresses.AGENT_PROVIDER_LOGIN, self._handle_agent_provider_login)
        self._dispatcher.map(OSCAddresses.AGENT_PROVIDER_KEY_SET, self._handle_agent_provider_key_set)
        self._dispatcher.map(OSCAddresses.AGENT_PROVIDER_KEY_DELETE, self._handle_agent_provider_key_delete)
        self._dispatcher.map(OSCAddresses.AGENT_REGISTRY_GET, self._handle_agent_registry_get)
        self._dispatcher.map(OSCAddresses.AGENT_BROWSER_INFO, self._handle_agent_browser_info)
        
        # Default handler for unknown messages
        self._dispatcher.set_default_handler(self._handle_unknown)
    
    def start(self, handle_signals: bool = True):
        """
        Start the server (blocking).
        
        This will block the current thread until shutdown is requested.
        Use start_async() for non-blocking operation.
        
        Args:
            handle_signals: Whether to setup signal handlers (disable for embedded use)
        """
        self._initialize()
        
        self._log(f"🎵 Music Generation OSC Server")
        self._log(f"   Listening on {self.config.host}:{self.config.recv_port}")
        self._log(f"   Sending to {self.config.host}:{self.config.send_port}")
        self._log(f"   Press Ctrl+C to stop")
        self._log("")
        
        # Setup signal handlers for graceful shutdown (only if requested)
        # Note: In VS Code terminals, signal handling can be problematic
        if handle_signals:
            try:
                signal.signal(signal.SIGINT, self._signal_handler)
                signal.signal(signal.SIGTERM, self._signal_handler)
            except (ValueError, OSError):
                # Signal handling not available in this context
                pass
        
        self._running = True
        assert self._server is not None
        
        try:
            self._server.serve_forever()
        except KeyboardInterrupt:
            self._log("\nReceived keyboard interrupt")
        except Exception as e:
            self._log(f"Server error: {e}")
        
        # Only stop if we're still marked as running (wasn't already stopped)
        if self._running:
            self.stop()
    
    def start_async(self) -> threading.Thread:
        """
        Start the server in a background thread.
        
        Returns:
            Thread object running the server
        """
        self._initialize()
        assert self._server is not None
        
        self._running = True
        self._server_thread = threading.Thread(
            target=self._server.serve_forever,
            name="OSCServer",
            daemon=True
        )
        self._server_thread.start()
        
        self._log(f"🎵 OSC Server started on {self.config.host}:{self.config.recv_port}")
        
        return self._server_thread
    
    def stop(self):
        """Stop the server gracefully."""
        if not self._running:
            self._stop_browser_host()
            return
        
        self._log("Shutting down server...")
        self._running = False
        
        # Shutdown isolated local Docs & COOP/COEP Sandbox HTTP host
        self._stop_browser_host()
        
        # Shutdown workers
        if self._gen_worker:
            self._gen_worker.shutdown(wait=True, timeout=10.0)
        
        if self._instrument_worker:
            self._instrument_worker.shutdown()
        
        # Shutdown OSC server
        if self._server:
            self._server.shutdown()
        
        self._log("Server stopped.")
        self.close_log_handler()
    
    def is_running(self) -> bool:
        """Check if server is running."""
        return self._running
    
    def _ensure_browser_host(self) -> BrowserHostServer:
        """Lazily create and start the isolated Docs & COOP/COEP Sandbox HTTP origins."""
        with self._browser_host_lock:
            if self._browser_host is None:
                self._browser_host = BrowserHostServer(
                    host="127.0.0.1",
                    docs_port=self.config.browser_docs_port,
                    sandbox_port=self.config.browser_sandbox_port,
                    sandbox_dir=self.config.browser_sandbox_dir,
                )
            self._browser_host.ensure_started()
            return self._browser_host

    def _stop_browser_host(self) -> None:
        """Stop the isolated Docs & COOP/COEP Sandbox HTTP origins cleanly."""
        with self._browser_host_lock:
            host = self._browser_host
            self._browser_host = None
        if host is not None:
            try:
                host.stop()
            except Exception as e:
                self._log(f"⚠️ Browser host stop error: {e}")

    def _initialize(self):
        """Initialize server components."""
        # Create OSC server
        self._server = osc_server.ThreadingOSCUDPServer(
            (self.config.host, self.config.recv_port),
            self._dispatcher
        )
        
        # Create OSC client for sending messages
        self._client = udp_client.SimpleUDPClient(
            self.config.host,
            self.config.send_port
        )
        
        # Create workers
        if self._gen_worker is None:
            self._gen_worker = GenerationWorker(
                max_workers=self.config.max_workers,
                progress_callback=self._on_progress,
                completion_callback=self._on_generation_complete,
                error_callback=self._on_error,
            )
        
        self._instrument_worker = InstrumentScanWorker(
            completion_callback=self._on_instruments_loaded,
            error_callback=self._on_error,
            progress_callback=self._on_progress,
        )

        # Start isolated local Docs & COOP/COEP Sandbox HTTP origins
        try:
            browser_host = self._ensure_browser_host()
            self._log(f"   Docs origin: {browser_host.docs_url}")
            self._log(f"   Sandbox origin (COOP/COEP): {browser_host.sandbox_url}")
        except Exception as e:
            self._log(f"⚠️ Failed to start BrowserHostServer: {e}")
    
    # =========================================================================
    # OSC Message Handlers
    # =========================================================================

    def _validate_schema_version(self, raw_version: Any, request_id: str = "") -> bool:
        """Validate client schema_version against server SCHEMA_VERSION.

        - Client == Server: proceed normally.
        - Client < Server: emit non-blocking schema_version_warning status and proceed.
        - Client > Server: reject with ErrorCode.SCHEMA_VERSION_MISMATCH (103).
        """
        try:
            schema_version = int(raw_version)
        except (TypeError, ValueError):
            schema_version = SCHEMA_VERSION

        if schema_version == SCHEMA_VERSION:
            return True

        self._log(f"   ⚠️ Schema version mismatch: client={schema_version}, server={SCHEMA_VERSION}")
        if schema_version > SCHEMA_VERSION:
            self._send_error(
                ErrorCode.SCHEMA_VERSION_MISMATCH,
                f"Client schema version {schema_version} is newer than server version {SCHEMA_VERSION}. Please update the server.",
                request_id=request_id,
            )
            return False

        self._send_status(
            "schema_version_warning",
            {
                "client_version": schema_version,
                "server_version": SCHEMA_VERSION,
                "message": (
                    f"Client uses schema v{schema_version}, server uses v{SCHEMA_VERSION}. "
                    "Proceeding with best-effort compatibility."
                ),
            },
            request_id=request_id,
        )
        return True
    
    def _handle_generate(self, address: str, *args):
        """
        Handle /generate message.
        
        Expected args (JSON string):
            {
                "request_id": "uuid",  // For request/response correlation
                "schema_version": 1,   // Protocol version
                "prompt": "G-Funk beat with smooth synths",
                "bpm": 0,           // 0 = auto
                "key": "",          // Empty = auto
                "output_dir": "",   // Empty = default
                "instruments": [],  // List of paths
                "render_audio": true,
                "export_stems": false,
                "export_mpc": false
            }
        """
        self._log(f"📥 Received: {address}")
        
        # Parse request_id early for error correlation
        request_id = ""
        try:
            if args:
                data = json.loads(args[0]) if isinstance(args[0], str) else {}
                request_id = data.get("request_id", "")
                self._current_request_id = request_id
        except:
            pass
        
        # Check if already busy
        if self._gen_worker and self._gen_worker.is_busy():
            self._send_error(
                ErrorCode.SERVER_BUSY,
                "Server is busy with another generation",
                request_id=request_id
            )
            return
        
        try:
            # Parse JSON argument
            if not args:
                self._send_error(ErrorCode.MISSING_PARAMETER, "No parameters provided", request_id=request_id)
                return
            
            data = json.loads(args[0]) if isinstance(args[0], str) else {}
            
            # Extract and validate request_id
            request_id = data.get("request_id", "")
            if not request_id:
                # Protocol hardening: Require request_id
                self._log("   ⚠️  Missing request_id in generate request. Generating temporary ID.")
                request_id = str(uuid.uuid4())
            
            schema_version = int(data.get("schema_version", SCHEMA_VERSION))
            if not self._validate_schema_version(schema_version, request_id=request_id):
                return
            
            # Phase 5.2: accept optional controls in "options" and/or top-level
            raw_options = data.get("options", {})
            options: Dict[str, Any] = dict(raw_options) if isinstance(raw_options, dict) else {}

            # Validate prompt (allow blank 1-click prompt when musical context is supplied)
            prompt = str(data.get("prompt", "") or "").strip()
            has_musical_context = any(
                bool(data.get(k)) or bool(options.get(k))
                for k in (
                    "genre",
                    "genre_mix",
                    "bpm",
                    "key",
                    "duration_seconds",
                    "duration_bars",
                    "bars",
                    "reference_url",
                    "reference_genre",
                    "score_plan",
                    "vocal_pocket",
                )
            )
            if not prompt and not has_musical_context:
                self._send_error(ErrorCode.INVALID_PROMPT, "Prompt is required", request_id=request_id)
                return

            score_plan = data.get("score_plan")
            if isinstance(score_plan, str):
                try:
                    score_plan = json.loads(score_plan)
                except Exception:
                    score_plan = None
            if score_plan is not None and not isinstance(score_plan, dict):
                score_plan = None

            # Top-level convenience fields (mirrors CLI args/pipeline fields)
            for k in (
                "tension_arc_shape",
                "tension_intensity",
                "motif_mode",
                "num_motifs",
                "preset",
                "style_preset",
                "production_preset",
                "orchestral_stage_preset",
                "neural_planner",
                "use_neural_planner",
                "planner_provider",
                "planner_provider_label",
                "seed",
                "custom_motifs",
                "synth_macros",
            ):
                if k in data and (k not in options or options.get(k) in (None, "")):
                    val_k = data.get(k)
                    if k in ("custom_motifs", "synth_macros") and isinstance(val_k, str):
                        try:
                            val_k = json.loads(val_k)
                        except Exception:
                            pass
                    options[k] = val_k

            for pk in ("planner_provider", "planner_provider_label"):
                if pk in options and options[pk] is not None:
                    cleaned_pk = str(options[pk]).strip()
                    if cleaned_pk:
                        options[pk] = cleaned_pk
                    else:
                        options.pop(pk, None)

            # Merge persisted overrides with per-request options (per-request wins)
            if self._control_overrides:
                options = {**self._control_overrides, **options}

            if score_plan and ("seed" not in options or options.get("seed") is None):
                try:
                    if "seed" in score_plan:
                        options["seed"] = score_plan["seed"]
                except Exception:
                    pass

            # Ensure unique seed if not provided - critical for take variation between requests
            if "seed" not in options or options.get("seed") is None:
                options["seed"] = int(time.time() * 1000) % (2**31)

            def _to_bool(val: Any, default: bool = False) -> bool:
                if val is None:
                    return default
                if isinstance(val, bool):
                    return val
                if isinstance(val, (int, float)):
                    return bool(val)
                if isinstance(val, str):
                    low = val.strip().lower()
                    if low in {"1", "true", "yes", "on"}:
                        return True
                    if low in {"0", "false", "no", "off"}:
                        return False
                return default

            def _to_pos_float(val: Any) -> Optional[float]:
                if val is None or isinstance(val, bool):
                    return None
                try:
                    f = float(val)
                    return f if f > 0.0 else None
                except (TypeError, ValueError):
                    return None

            # duration_bars can be either top-level or inside options (0 = auto, unclamped up to 256).
            # Backward-compat: JUCE currently sends "bars".
            raw_duration_bars = data.get(
                "duration_bars",
                data.get("bars", options.get("duration_bars", options.get("bars", 8))),
            )
            if isinstance(raw_duration_bars, str) and raw_duration_bars.strip().lower() in {"", "auto", "none", "prompt"}:
                duration_bars = 0
            else:
                try:
                    duration_bars = int(raw_duration_bars)
                except Exception:
                    duration_bars = 8
            if duration_bars > 0:
                duration_bars = max(1, min(duration_bars, 256))
            else:
                duration_bars = 0

            # Slice 5B/6.5 additive fields (top-level or inside options)
            duration_seconds = _to_pos_float(data.get("duration_seconds"))
            if duration_seconds is None:
                duration_seconds = _to_pos_float(options.get("duration_seconds"))
            if duration_seconds is not None and "duration_seconds" not in options:
                options["duration_seconds"] = duration_seconds

            explicit_duration = (
                _to_bool(data.get("explicit_duration"), False)
                or _to_bool(options.get("explicit_duration"), False)
                or _to_bool(options.get("duration_override_explicit"), False)
            )
            if explicit_duration and "explicit_duration" not in options:
                options["explicit_duration"] = True

            raw_vocal_pocket = data.get("vocal_pocket", options.get("vocal_pocket"))
            if isinstance(raw_vocal_pocket, dict):
                vocal_pocket = _to_bool(raw_vocal_pocket.get("enabled"), True)
                if "vocal_pocket" not in options:
                    options["vocal_pocket"] = dict(raw_vocal_pocket)
            else:
                vocal_pocket = _to_bool(raw_vocal_pocket, False)
                if vocal_pocket and "vocal_pocket" not in options:
                    options["vocal_pocket"] = True

            raw_genre_mix = data.get("genre_mix")
            if raw_genre_mix is None:
                raw_genre_mix = options.get("genre_mix")
            if isinstance(raw_genre_mix, str):
                text_mix = raw_genre_mix.strip()
                if text_mix:
                    try:
                        raw_genre_mix = json.loads(text_mix)
                    except Exception:
                        raw_genre_mix = None
                else:
                    raw_genre_mix = None
            genre_mix: Optional[Dict[str, Any]] = (
                dict(raw_genre_mix)
                if isinstance(raw_genre_mix, dict) and (raw_genre_mix.get("base_genre") or raw_genre_mix.get("slots"))
                else None
            )
            if genre_mix is not None and "genre_mix" not in options:
                options["genre_mix"] = dict(genre_mix)

            # Take generation (optional)
            num_takes = data.get("num_takes", options.get("num_takes", 1))
            take_variation = data.get("take_variation", options.get("take_variation", ""))
            try:
                num_takes = int(num_takes)
            except Exception:
                num_takes = 1
            try:
                take_variation = str(take_variation) if take_variation is not None else ""
            except Exception:
                take_variation = ""
            
            # Parse pre-analyzed reference values from JUCE frontend
            # These allow skipping expensive YouTube re-download when JUCE has already analyzed
            reference_bpm = 0
            reference_key = ""
            reference_genre = ""
            try:
                reference_bpm = int(data.get("reference_bpm", 0))
            except (ValueError, TypeError):
                reference_bpm = 0
            reference_key = data.get("reference_key", "")
            reference_genre = data.get("reference_genre", "")
            
            # Build request with request_id
            request = GenerationRequest(
                prompt=prompt,
                request_id=request_id,
                schema_version=schema_version,
                genre=data.get("genre", ""),  # Genre ID from JUCE GenreSelector
                bpm=int(data.get("bpm", 0)),
                key=data.get("key", ""),
                mode=data.get("mode", ""),
                duration_bars=duration_bars,
                duration_seconds=duration_seconds,
                explicit_duration=explicit_duration,
                vocal_pocket=vocal_pocket,
                genre_mix=genre_mix,
                output_dir=data.get("output_dir", self.config.default_output_dir or ""),
                instruments=data.get("instruments", self.config.instrument_paths),
                soundfont=data.get("soundfont", self.config.default_soundfont or ""),
                render_audio=data.get("render_audio", self.config.auto_render_audio),
                export_stems=data.get("export_stems", self.config.auto_export_stems),
                export_mpc=data.get("export_mpc", self.config.auto_export_mpc),
                reference_url=data.get("reference_url", ""),
                reference_bpm=reference_bpm,
                reference_key=reference_key,
                reference_genre=reference_genre,
                verbose=data.get("verbose", self.config.verbose),
                num_takes=num_takes,
                take_variation=take_variation,
                options=options,
                score_plan=score_plan,
            )
            if not request.prompt.strip():
                request.prompt = synthesize_prompt_if_blank(request)
            
            self._log(f"   Request ID: {request_id}" if request_id else "   Request ID: (none)")
            self._log(f"   Genre: {request.genre}" if request.genre else "   Genre: (auto-detect)")
            self._log(f"   Prompt: \"{request.prompt[:50]}...\"" if len(request.prompt) > 50 else f"   Prompt: \"{request.prompt}\"")
            
            # Optional callback
            if self.on_generation_start:
                self.on_generation_start(request)

            if self._gen_worker is None:
                self._send_error(
                    ErrorCode.WORKER_CRASHED,
                    "Generation worker is not initialized",
                    request_id=request_id,
                )
                return
            
            # Submit to worker
            task_id = self._gen_worker.submit(request)
            with self._lock:
                self._owned_task_ids.add(task_id)
            self._pending_generation_request = request
            self._last_generation_request = request
            self._log(f"   Task ID: {task_id}")
            
            # Send acknowledgment with request_id
            self._send_status("generation_started", {"task_id": task_id}, request_id=request_id)
            
        except json.JSONDecodeError as e:
            self._send_error(ErrorCode.INVALID_MESSAGE, f"Invalid JSON: {e}")
        except Exception as e:
            self._send_error(ErrorCode.UNKNOWN, str(e))
    
    def _handle_cancel(self, address: str, *args):
        """Handle /cancel message with request_id correlation."""
        self._log(f"📥 Received: {address}")
        
        task_id = args[0] if args else None
        
        # Capture request_id before cancellation clears it
        request_id = self._current_request_id or ""
        
        if self._gen_worker:
            cancelled = self._gen_worker.cancel(task_id)
            if cancelled:
                self._log("   Generation cancelled")
                # Include request_id in cancel status for correlation
                self._send_status("cancelled", {
                    "task_id": task_id,
                    "request_id": request_id,
                })
                # Clear current request after sending status
                self._current_request_id = None
            else:
                self._send_error(
                    ErrorCode.UNKNOWN,
                    "No active generation to cancel",
                    request_id=request_id
                )
    
    def _handle_analyze(self, address: str, *args):
        """Handle /analyze message for analyzing existing files."""
        self._log(f"📥 Received: {address}")

        # Parse request_id early for error correlation
        request_id = ""
        try:
            if args:
                data = json.loads(args[0]) if isinstance(args[0], str) else {}
                request_id = data.get("request_id", "")
        except Exception:
            data = {}

        try:
            if not args:
                self._send_error(ErrorCode.MISSING_PARAMETER, "No parameters provided", request_id=request_id)
                return

            data = json.loads(args[0]) if isinstance(args[0], str) else {}

            request_id = data.get("request_id", "")
            schema_version = int(data.get("schema_version", SCHEMA_VERSION))
            if not self._validate_schema_version(schema_version, request_id=request_id):
                return

            source_url = (data.get("url") or "").strip()
            source_path = (data.get("path") or data.get("file_path") or "").strip()
            verbose = bool(data.get("verbose", self.config.verbose))

            if not source_url and not source_path:
                self._send_error(
                    ErrorCode.MISSING_PARAMETER,
                    "Analyze requires either 'url' or 'path'",
                    request_id=request_id,
                )
                return

            if source_path:
                path = Path(source_path)
                if not path.exists():
                    self._send_error(
                        ErrorCode.FILE_NOT_FOUND,
                        f"File not found: {source_path}",
                        request_id=request_id,
                    )
                    return

                is_midi = path.suffix.lower() in (".mid", ".midi")

                if is_midi:
                    # MIDI files: use file_analysis (no librosa needed)
                    from ..file_analysis import analyze_path as fa_analyze_path
                    fa_result = fa_analyze_path(
                        str(path), request_id=request_id,
                        progress=lambda step, pct, msg: self._on_progress(
                            step, pct, msg
                        ) if verbose else None,
                    )
                    response = _build_analyze_result_payload(
                        request_id=request_id,
                        schema_version=schema_version,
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
                    self._send_message(OSCAddresses.ANALYZE_RESULT, json.dumps(response, allow_nan=False))
                    return

                # Local audio file: try reference_analyzer first, fall back to file_analysis
                try:
                    from ..reference_analyzer import ReferenceAnalyzer
                    analyzer = ReferenceAnalyzer(verbose=verbose)
                    analysis = analyzer.analyze_file(str(path))
                    source_kind = "file"
                    source_ref = str(path)
                except ImportError:
                    # librosa not available — fall back to lightweight file_analysis
                    self._log("   ℹ️ librosa not available, using lightweight file analysis")
                    from ..file_analysis import analyze_path as fa_analyze_path
                    fa_result = fa_analyze_path(
                        str(path), request_id=request_id,
                        progress=lambda step, pct, msg: self._on_progress(
                            step, pct, msg
                        ) if verbose else None,
                    )
                    fallback_warnings = list(fa_result.warnings)
                    if not any(
                        "librosa" in w.lower() or "lightweight" in w.lower()
                        for w in fallback_warnings
                    ):
                        fallback_warnings.append(
                            "librosa not available; fell back to lightweight file_analysis"
                        )
                    response = _build_analyze_result_payload(
                        request_id=request_id,
                        schema_version=schema_version,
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
                    self._send_message(OSCAddresses.ANALYZE_RESULT, json.dumps(response, allow_nan=False))
                    return
            else:
                # URL analysis: requires reference_analyzer (librosa + yt-dlp)
                try:
                    from ..reference_analyzer import ReferenceAnalyzer
                    analyzer = ReferenceAnalyzer(verbose=verbose)
                    analysis = analyzer.analyze_url(source_url)
                    source_kind = "url"
                    source_ref = source_url
                except ImportError as e:
                    dep_name, install_cmd = _detect_missing_optional_dependency(e)
                    msg = (
                        f"URL analysis requires {dep_name}. Install with: {install_cmd}"
                        if install_cmd.startswith("pip install ")
                        else f"URL analysis requires {dep_name}: {install_cmd}"
                    )
                    self._send_error(
                        ErrorCode.OPTIONAL_DEPENDENCY_MISSING,
                        msg,
                        request_id=request_id,
                    )
                    return

            response = _build_analyze_result_payload(
                request_id=request_id,
                schema_version=schema_version,
                source_kind=source_kind,
                analyzer="reference_analyzer",
                raw_analysis=analysis,
                source_ref=source_ref,
                prompt_hints=analysis.to_prompt_hints(include_genre=False),
                generation_params=analysis.to_generation_params(),
                warnings=[],
            )

            self._send_message(OSCAddresses.ANALYZE_RESULT, json.dumps(response, allow_nan=False))

        except json.JSONDecodeError as e:
            self._send_error(ErrorCode.INVALID_MESSAGE, f"Invalid JSON: {e}", request_id=request_id)
        except ImportError as e:
            dep_name, install_cmd = _detect_missing_optional_dependency(e)
            msg = (
                f"Analysis requires {dep_name}. Install with: {install_cmd}"
                if install_cmd.startswith("pip install ")
                else f"Analysis requires {dep_name}: {install_cmd}"
            )
            self._send_error(
                ErrorCode.OPTIONAL_DEPENDENCY_MISSING,
                msg,
                request_id=request_id,
            )
        except Exception as e:
            self._send_error(ErrorCode.ANALYZE_FAILED, f"Analysis error: {e}", request_id=request_id)
    
    def _parse_regenerate_tracks(
        self,
        data: Dict[str, Any],
        options: Dict[str, Any],
    ) -> List[str]:
        """Extract normalized target track list from top-level or options keys."""
        raw_tracks = (
            data.get("tracks")
            if data.get("tracks") not in (None, "")
            else data.get("target_tracks")
        )
        if raw_tracks in (None, ""):
            raw_tracks = options.get("target_tracks")
        if raw_tracks in (None, ""):
            raw_tracks = options.get("tracks")
        if isinstance(raw_tracks, str):
            return [t.strip() for t in raw_tracks.split(",") if t.strip()]
        if isinstance(raw_tracks, (list, tuple)):
            return [str(t).strip() for t in raw_tracks if str(t or "").strip()]
        return []

    def _build_regeneration_request(
        self,
        *,
        data: Dict[str, Any],
        options: Dict[str, Any],
        request_id: str,
        schema_version: int,
        start_bar: int,
        end_bar: int,
        tracks: List[str],
        seed_strategy: str,
        prompt_override: str,
        critique_markdown: str,
    ) -> GenerationRequest:
        """Build a context-preserving GenerationRequest for /regenerate."""
        from ..prompt_parser import PromptParser

        def _normalize_genre(value: Any) -> str:
            text = str(value).strip() if value is not None else ""
            if text.lower() in (
                "",
                "auto",
                "auto-detect",
                "auto_detect",
                "auto (from prompt)",
                "auto_from_prompt",
            ):
                return ""
            return text

        def _positive_bpm(value: Any) -> int:
            try:
                bpm_val = int(round(float(value)))
                return bpm_val if bpm_val > 0 else 0
            except (TypeError, ValueError):
                return 0

        cached_context = self._last_render_context or {}
        last_req: Optional[GenerationRequest] = (
            self._last_generation_request or cached_context.get("request")
        )
        last_res = cached_context.get("result")
        last_meta: Dict[str, Any] = (
            getattr(last_res, "metadata", None) if last_res is not None else None
        ) or {}

        explicit_source_midi = str(
            data.get("source_midi") or options.get("source_midi") or ""
        ).strip()
        fallback_source_midi = (
            str(getattr(last_res, "midi_path", "") or "").strip()
            if last_res is not None
            else ""
        )
        source_midi_path = explicit_source_midi or fallback_source_midi
        source_ctx: Dict[str, Any] = {}
        if source_midi_path and Path(source_midi_path).is_file():
            try:
                from .section_regenerator import infer_song_context_from_midi

                source_ctx = infer_song_context_from_midi(source_midi_path)
            except Exception:
                source_ctx = {}

        explicit_prompt = str(prompt_override or options.get("prompt") or "").strip()
        source_prompt = str(source_ctx.get("prompt") or "").strip()
        last_prompt = (
            str(last_req.prompt).strip()
            if last_req is not None and last_req.prompt
            else ""
        )
        base_song_prompt = source_prompt or last_prompt
        prompt_text = explicit_prompt or base_song_prompt
        has_new_prompt_override = bool(
            explicit_prompt and explicit_prompt.lower() != base_song_prompt.lower()
        )

        explicit_bpm = _positive_bpm(data.get("bpm")) or _positive_bpm(options.get("bpm"))
        explicit_genre = _normalize_genre(data.get("genre")) or _normalize_genre(options.get("genre"))
        explicit_key = str(data.get("key") or options.get("key") or "").strip()
        explicit_mode = str(data.get("mode") or options.get("mode") or "").strip()

        source_genre = _normalize_genre(source_ctx.get("genre"))
        source_bpm = _positive_bpm(source_ctx.get("bpm"))
        source_key = str(source_ctx.get("key") or "").strip()
        source_mode = str(source_ctx.get("mode") or "").strip()

        prior_genre = (
            (_normalize_genre(last_req.genre) if last_req is not None else "")
            or _normalize_genre(last_meta.get("genre"))
        )
        prior_bpm = (
            (_positive_bpm(last_req.bpm) if last_req is not None else 0)
            or _positive_bpm(last_meta.get("bpm"))
        )
        prior_key = (
            (str(last_req.key or "").strip() if last_req is not None else "")
            or str(last_meta.get("key") or "").strip()
        )
        prior_mode = (
            (str(last_req.mode or "").strip() if last_req is not None else "")
            or str(last_meta.get("mode") or "").strip()
        )

        parser = PromptParser()
        parsed = parser.parse(prompt_text) if prompt_text else None
        parsed_mode = (
            parsed.scale_type.name.lower()
            if parsed is not None and getattr(parsed, "scale_type", None) is not None
            else ""
        )
        parsed_genre = (
            _normalize_genre(getattr(parsed, "genre", ""))
            if parsed is not None
            else ""
        )
        explicit_prompt_bpm = 0
        explicit_prompt_genre = ""
        if has_new_prompt_override and parsed is not None:
            try:
                main_part, _ = parser._extract_negative_prompt(explicit_prompt)
                explicit_prompt_bpm = _positive_bpm(parser._extract_bpm(main_part.lower().strip()))
            except Exception:
                explicit_prompt_bpm = 0
            if parsed_genre and (
                parsed_genre != "trap_soul" or "trap" in explicit_prompt.lower()
            ):
                explicit_prompt_genre = parsed_genre

        resolved_genre = (
            explicit_genre
            or explicit_prompt_genre
            or source_genre
            or prior_genre
            or parsed_genre
        )
        resolved_bpm = (
            explicit_bpm
            or explicit_prompt_bpm
            or source_bpm
            or prior_bpm
            or (_positive_bpm(getattr(parsed, "bpm", 0)) if parsed is not None else 0)
        )
        resolved_key = (
            explicit_key
            or source_key
            or prior_key
            or (str(getattr(parsed, "key", "") or "").strip() if parsed is not None else "")
        )
        resolved_mode = (
            explicit_mode
            or source_mode
            or prior_mode
            or parsed_mode
        )

        if not prompt_text:
            prompt_parts: List[str] = []
            if resolved_genre:
                prompt_parts.append(resolved_genre.replace("_", " "))
            if resolved_bpm > 0:
                prompt_parts.append(f"{resolved_bpm} bpm")
            if resolved_key:
                prompt_parts.append(f"in {resolved_key} {resolved_mode}".strip())
            prompt_text = " ".join(prompt_parts).strip() or "regenerate section"

        regen_options: Dict[str, Any] = {
            **options,
            "regeneration": True,
            "start_bar": start_bar,
            "end_bar": end_bar,
            "target_tracks": tracks,
            "seed_strategy": seed_strategy,
        }
        if critique_markdown:
            regen_options["critique_markdown"] = critique_markdown
        prior_sections = (
            getattr(last_res, "sections", None)
            if last_res is not None
            else None
        ) or last_meta.get("sections")
        if isinstance(prior_sections, list) and prior_sections and "source_sections" not in regen_options:
            regen_options["source_sections"] = list(prior_sections)
        if source_midi_path:
            regen_options["source_midi"] = source_midi_path
        if seed_strategy == "new" and (
            "seed" not in regen_options or regen_options.get("seed") is None
        ):
            regen_options["seed"] = int(time.time() * 1000) % (2**31)

        self._log(
            f"   Resolved regen context: genre={resolved_genre or 'auto'}, "
            f"bpm={resolved_bpm}, key={resolved_key} {resolved_mode}, "
            f"source_midi={Path(source_midi_path).name if source_midi_path else 'none'}"
        )

        output_dir = str(
            data.get("output_dir")
            or options.get("output_dir")
            or (last_req.output_dir if last_req is not None else "")
            or self.config.default_output_dir
            or ""
        )
        instruments = (
            data.get("instruments")
            or options.get("instruments")
            or (last_req.instruments if last_req is not None and last_req.instruments else self.config.instrument_paths)
        )
        soundfont = str(
            data.get("soundfont")
            or options.get("soundfont")
            or (last_req.soundfont if last_req is not None else "")
            or self.config.default_soundfont
            or ""
        )
        render_audio = bool(
            data.get(
                "render_audio",
                options.get("render_audio", self.config.auto_render_audio),
            )
        )

        return GenerationRequest(
            request_id=request_id,
            schema_version=schema_version,
            prompt=prompt_text,
            bpm=resolved_bpm,
            key=resolved_key,
            mode=resolved_mode,
            duration_bars=end_bar - start_bar,
            genre=resolved_genre,
            output_dir=output_dir,
            instruments=list(instruments) if isinstance(instruments, (list, tuple)) else [],
            soundfont=soundfont,
            render_audio=render_audio,
            options=regen_options,
        )

    def _handle_regenerate(self, address: str, *args):
        """
        Handle /regenerate message for sectional regeneration.
        
        Regenerates a specific bar range of the current project.
        
        Expected args (JSON string):
            {
                "schema_version": 1,
                "request_id": "uuid",
                "start_bar": 4,      // 0-indexed bar to start regeneration
                "end_bar": 8,        // 0-indexed bar to end (exclusive)
                "tracks": ["drums", "bass"],  // Optional: which tracks to regenerate
                "seed_strategy": "new",  // "new" for fresh seed, "derived" to vary existing
                "prompt": "optional override prompt for this section",
                "options": {}
            }
        """
        self._log(f"📥 Received: {address}")
        
        request_id = ""
        try:
            if not args:
                self._send_error(ErrorCode.MISSING_PARAMETER, "No parameters provided")
                return
            
            data = json.loads(args[0]) if isinstance(args[0], str) else {}
            
            request_id = data.get("request_id", str(uuid.uuid4()))
            schema_version = int(data.get("schema_version", SCHEMA_VERSION))
            if not self._validate_schema_version(schema_version, request_id=request_id):
                return
            
            start_bar = int(data.get("start_bar", 0))
            end_bar = int(data.get("end_bar", start_bar + 4))
            raw_options = data.get("options", {})
            options: Dict[str, Any] = dict(raw_options) if isinstance(raw_options, dict) else {}
            tracks = self._parse_regenerate_tracks(data, options)

            seed_strategy = str(data.get("seed_strategy", "new") or "new")
            prompt_override = str(data.get("prompt", "") or "")
            critique_markdown = str(
                options.get("critique_markdown")
                or data.get("critique_markdown")
                or options.get("opinion_markdown")
                or data.get("opinion_markdown")
                or ""
            ).strip()

            # Merge persisted overrides (Phase 5.2) with per-request options (per-request wins)
            if self._control_overrides:
                options = {**self._control_overrides, **options}
            
            # Validate bar range
            if start_bar < 0 or end_bar <= start_bar:
                self._send_error(
                    ErrorCode.INVALID_MESSAGE,
                    f"Invalid bar range: {start_bar}-{end_bar}",
                    request_id=request_id
                )
                return
            
            self._log(f"   Regenerating bars {start_bar}-{end_bar}, tracks={tracks or 'all'}")
            
            # Check if worker is busy
            if self._gen_worker and self._gen_worker.is_busy():
                self._send_error(
                    ErrorCode.GENERATION_FAILED,
                    "Generation worker is busy. Cancel current generation first.",
                    request_id=request_id
                )
                return

            regen_request = self._build_regeneration_request(
                data=data,
                options=options,
                request_id=request_id,
                schema_version=schema_version,
                start_bar=start_bar,
                end_bar=end_bar,
                tracks=tracks,
                seed_strategy=seed_strategy,
                prompt_override=prompt_override,
                critique_markdown=critique_markdown,
            )

            if self._gen_worker is None:
                self._send_error(
                    ErrorCode.WORKER_CRASHED,
                    "Generation worker is not initialized",
                    request_id=request_id,
                )
                return

            self._current_request_id = request_id

            # Submit to worker first so task_id can be included in status acknowledgment
            task_id = self._gen_worker.submit(regen_request)
            with self._lock:
                self._owned_task_ids.add(task_id)
            self._pending_generation_request = regen_request
            self._last_generation_request = regen_request

            # Send status update & immediate progress naming exact bars & tracks
            tracks_label = ", ".join(tracks) if tracks else "all tracks"
            self._send_status("regeneration_started", {
                "task_id": task_id,
                "start_bar": start_bar,
                "end_bar": end_bar,
                "tracks": tracks,
                "has_critique": bool(critique_markdown),
            }, request_id=request_id)
            self._on_progress(
                GenerationStep.INITIALIZING,
                0.05,
                f"Regenerating bars {start_bar + 1}-{end_bar} [{tracks_label}]...",
            )
            
        except json.JSONDecodeError as e:
            self._send_error(ErrorCode.INVALID_MESSAGE, f"Invalid JSON: {e}", request_id=request_id)
        except Exception as e:
            self._log(f"⚠️  Regenerate error: {e}")
            self._send_error(ErrorCode.UNKNOWN, str(e), request_id=request_id)
    
    def _handle_fx_chain(self, address: str, *args):
        """
        Handle /fx_chain message for FX chain configuration.
        
        Stores the FX chain configuration to be applied during generation/rendering.
        
        Expected args (JSON string):
            {
                "schema_version": 1,
                "fx_chain": {
                    "master": [{"type": "eq", "enabled": true, "params": {...}}, ...],
                    "drums": [...],
                    "bass": [...],
                    "melodic": [...]
                }
            }
        """
        self._log(f"📥 Received: {address}")
        
        try:
            if not args:
                self._log("   ⚠️  No FX chain data provided")
                return
            
            data = json.loads(args[0]) if isinstance(args[0], str) else {}
            schema_version = int(data.get("schema_version", SCHEMA_VERSION))
            fx_chain = data.get("fx_chain", {})
            
            if not self._validate_schema_version(schema_version):
                return
            
            # Store FX chain configuration for use during generation
            self._current_fx_chain = fx_chain
            
            # Log summary
            chain_summary = []
            for track, effects in fx_chain.items():
                if effects:
                    chain_summary.append(f"{track}({len(effects)} fx)")
            
            self._log(f"   🎛️  FX chain stored: {', '.join(chain_summary) or 'empty'}")
            
            # Send acknowledgment
            self._send_status("fx_chain_received", {
                "tracks": list(fx_chain.keys()),
                "total_effects": sum(len(v) for v in fx_chain.values())
            })
            
        except json.JSONDecodeError as e:
            self._log(f"   ⚠️  Invalid FX chain JSON: {e}")
        except Exception as e:
            self._log(f"   ⚠️  FX chain error: {e}")

    def _handle_controls_set(self, address: str, *args):
        """Handle /controls/set to persistently store generation overrides.

        Expected args (JSON string):
            {
              "schema_version": 1,
              "request_id": "uuid",
              "overrides": {
                 "tension_arc_shape": "linear_build",
                 "tension_intensity": 0.8,
                 "motif_mode": "on",          // auto|on|off
                 "num_motifs": 2,
                 "preset": "legendary",
                 "style_preset": "g_funk_90s",
                 "production_preset": "wide_modern",
                 "duration_bars": 8,
                 "seed": 123,
                 "num_takes": 1,
                 "take_variation": "timing"
              }
            }
        """
        self._log(f"📥 Received: {address}")

        request_id = ""
        try:
            if not args:
                self._send_error(ErrorCode.MISSING_PARAMETER, "No parameters provided")
                return

            data = json.loads(args[0]) if isinstance(args[0], str) else {}

            request_id = data.get("request_id", str(uuid.uuid4()))
            schema_version = int(data.get("schema_version", SCHEMA_VERSION))
            if not self._validate_schema_version(schema_version, request_id=request_id):
                return

            raw_overrides = data.get("overrides", {})
            overrides = raw_overrides if isinstance(raw_overrides, dict) else {}

            allowed_keys = {
                "tension_arc_shape",
                "tension_intensity",
                "motif_mode",
                "num_motifs",
                "preset",
                "style_preset",
                "production_preset",
                "orchestral_stage_preset",
                "neural_planner",
                "use_neural_planner",
                "duration_bars",
                "seed",
                "num_takes",
                "take_variation",
            }

            updated: Dict[str, Any] = {}
            for k, v in overrides.items():
                if k in allowed_keys:
                    self._control_overrides[k] = v
                    updated[k] = v

            self._send_status(
                "controls_updated",
                {"request_id": request_id, "updated": updated, "overrides": self._control_overrides},
                request_id=request_id,
            )

        except json.JSONDecodeError as e:
            self._send_error(ErrorCode.INVALID_MESSAGE, f"Invalid JSON: {e}", request_id=request_id)
        except Exception as e:
            self._send_error(ErrorCode.UNKNOWN, str(e), request_id=request_id)

    def _handle_controls_clear(self, address: str, *args):
        """Handle /controls/clear to remove persisted overrides.

        Expected args (JSON string):
            {
              "schema_version": 1,
              "request_id": "uuid",
              "keys": ["tension_intensity", "motif_mode"]  // optional
            }
        If keys are omitted/empty, clears all overrides.
        """
        self._log(f"📥 Received: {address}")

        request_id = ""
        try:
            if not args:
                self._send_error(ErrorCode.MISSING_PARAMETER, "No parameters provided")
                return

            data = json.loads(args[0]) if isinstance(args[0], str) else {}

            request_id = data.get("request_id", str(uuid.uuid4()))
            schema_version = int(data.get("schema_version", SCHEMA_VERSION))
            if not self._validate_schema_version(schema_version, request_id=request_id):
                return

            keys = data.get("keys")
            cleared: List[str] = []
            if keys and isinstance(keys, list):
                for k in keys:
                    ks = str(k)
                    if ks in self._control_overrides:
                        self._control_overrides.pop(ks, None)
                        cleared.append(ks)
            else:
                cleared = list(self._control_overrides.keys())
                self._control_overrides.clear()

            self._send_status(
                "controls_cleared",
                {"request_id": request_id, "cleared": cleared, "overrides": self._control_overrides},
                request_id=request_id,
            )

        except json.JSONDecodeError as e:
            self._send_error(ErrorCode.INVALID_MESSAGE, f"Invalid JSON: {e}", request_id=request_id)
        except Exception as e:
            self._send_error(ErrorCode.UNKNOWN, str(e), request_id=request_id)
    
    def _handle_genres(self, address: str, *args):
        """Handle /genres request returning GenrePack v1 SSOT catalog for JUCE GenreSelector.

        Sources all 29+ built-in GenrePack v1 packs plus ``~/.apollo/genre_packs/`` drop-ins
        (via ``apollo_colab_kit.genre_packs.list_genre_packs()``), formatted in the exact JSON
        schema consumed by JUCE ``GenreSelector::loadFromJSON()`` (with graceful fallback to
        legacy ``genres.json``).
        """
        self._log(f"📥 Received: {address}")
        request_id = ""
        try:
            data: Dict[str, Any] = {}
            if args and isinstance(args[0], str) and args[0].strip():
                parsed = json.loads(args[0])
                if isinstance(parsed, dict):
                    data = parsed
            request_id = str(data.get("request_id") or "")
            if "schema_version" in data:
                if not self._validate_schema_version(data.get("schema_version"), request_id=request_id):
                    return

            include_user_dir = bool(data.get("include_user_dir", True))
            refresh = bool(data.get("refresh", True))
            raw_search_dirs = data.get("search_dirs")
            search_dirs: Optional[List[str]] = None
            if isinstance(raw_search_dirs, list) and raw_search_dirs:
                search_dirs = [str(d) for d in raw_search_dirs if str(d or "").strip()]

            catalog = build_genre_pack_catalog(
                include_abstract=False,
                search_dirs=search_dirs,
                include_user_dir=include_user_dir,
                refresh_cache=refresh,
            )
            payload: Dict[str, Any] = {
                "schema_version": SCHEMA_VERSION,
                "request_id": request_id,
                "source": catalog["source"],
                "count": catalog["count"],
                "genres": catalog["genres"],
            }
            self._send_message("/genres_loaded", json.dumps(payload, separators=(",", ":")))
            self._log(f"   Sent {catalog['count']} genre packs ({catalog['source']}) on /genres_loaded")
        except json.JSONDecodeError as e:
            self._send_error(ErrorCode.INVALID_MESSAGE, f"Invalid JSON: {e}", request_id=request_id)
        except Exception as e:
            self._send_error(ErrorCode.UNKNOWN, str(e), request_id=request_id)

    def _handle_get_instruments(self, address: str, *args):
        """
        Handle /instruments message.
        
        Expected args (JSON string):
            {
                "paths": ["path/to/kit1", "path/to/kit2"],
                "cache_dir": "optional/cache/dir"
            }
        """
        self._log(f"📥 Received: {address}")
        
        try:
            data = json.loads(args[0]) if args else {}
            paths = data.get("paths", [])
            default_cache_dir = str(Path(self.config.default_output_dir or "output"))
            cache_dir = str(data.get("cache_dir") or default_cache_dir)
            
            # If no paths provided, use default configured paths
            if not paths:
                paths = self.config.instrument_paths
                
            if not paths:
                self._send_error(
                    ErrorCode.MISSING_PARAMETER,
                    "No instrument paths provided and no defaults configured"
                )
                return
            
            if self._instrument_worker is None:
                self._send_error(
                    ErrorCode.WORKER_CRASHED,
                    "Instrument scan worker is not initialized",
                )
                return
            
            self._log(f"   Scanning {len(paths)} directories...")
            
            scan_id = self._instrument_worker.scan(paths, cache_dir)
            self._send_status("scan_started", {"scan_id": scan_id})
            
        except json.JSONDecodeError as e:
            self._send_error(ErrorCode.INVALID_MESSAGE, f"Invalid JSON: {e}")
        except Exception as e:
            self._send_error(ErrorCode.UNKNOWN, str(e))
    
    def _handle_ping(self, address: str, *args):
        """Handle /ping message for health check."""
        self._send_message(OSCAddresses.PONG, json.dumps({
            "status": "ok",
            "busy": self._gen_worker.is_busy() if self._gen_worker else False,
            "timestamp": time.time(),
            "schema_version": SCHEMA_VERSION,
        }))
    
    def _handle_shutdown(self, address: str, *args):
        """
        Handle /shutdown message for graceful shutdown.
        
        Expected args (JSON string):
            {
                "request_id": "uuid"  // For acknowledgment correlation
            }
        """
        self._log(f"📥 Received: {address}")
        
        # Parse request_id from shutdown request
        request_id = ""
        try:
            if args:
                data = json.loads(args[0]) if isinstance(args[0], str) else {}
                request_id = data.get("request_id", "")
        except:
            pass
        
        # Send acknowledgment with request_id
        self._send_status("shutdown_acknowledged", {
            "request_id": request_id,
            "timestamp": time.time(),
        })
        
        # Schedule shutdown on main thread (allow time for ack to be sent)
        def delayed_shutdown():
            time.sleep(0.5)  # Give 500ms for acknowledgment to be sent
            self.stop()
        
        threading.Thread(target=delayed_shutdown, daemon=True).start()
    
    def _handle_unknown(self, address: str, *args):
        """Handle unknown OSC messages."""
        self._log(f"⚠️  Unknown message: {address} {args}")
    
    # =========================================================================
    # Expansion Handlers
    # =========================================================================
    
    def _handle_expansion_list(self, address: str, *args):
        """Handle /expansion/list - return list of loaded expansions."""
        self._log(f"📥 Received: {address}")
        
        if not self._expansion_manager:
            self._send_error(ErrorCode.UNKNOWN, "Expansion manager not available")
            return
        
        try:
            expansions = self._expansion_manager.list_expansions()
            categories = self._expansion_manager.get_categories()
            
            response = {
                "schema_version": SCHEMA_VERSION,
                "expansions": expansions,
                "categories": categories,
            }
            
            self._send_message(OSCAddresses.EXPANSION_LIST_RESPONSE, json.dumps(response))
            self._log(f"   Sent {len(expansions)} expansions")
            
        except Exception as e:
            self._send_error(ErrorCode.UNKNOWN, f"Failed to list expansions: {e}")
    
    def _handle_expansion_instruments(self, address: str, *args):
        """
        Handle /expansion/instruments - list instruments in an expansion.
        
        Expected args (JSON string):
            {
                "expansion_id": "funk_o_rama"
            }
        """
        self._log(f"📥 Received: {address}")
        
        if not self._expansion_manager:
            self._send_error(ErrorCode.UNKNOWN, "Expansion manager not available")
            return
        
        try:
            data = json.loads(args[0]) if args else {}
            expansion_id = data.get("expansion_id", "")
            
            instruments = self._expansion_manager.list_instruments(expansion_id=expansion_id)

            payload = json.dumps(instruments)

            # Large expansions can exceed UDP datagram limits (WinError 10040). If needed,
            # send as a sequence of chunk messages that the client reassembles.
            max_chunk_chars = 8000
            if len(payload) <= max_chunk_chars:
                self._send_message(OSCAddresses.EXPANSION_INSTRUMENTS_RESPONSE, payload)
                self._log(f"   Sent {len(instruments)} instruments for {expansion_id}")
            else:
                total = (len(payload) + max_chunk_chars - 1) // max_chunk_chars
                for idx in range(total):
                    chunk = payload[idx * max_chunk_chars : (idx + 1) * max_chunk_chars]
                    self._send_message(OSCAddresses.EXPANSION_INSTRUMENTS_CHUNK, expansion_id, idx, total, chunk)
                self._log(f"   Sent {len(instruments)} instruments for {expansion_id} in {total} chunks")
            
        except json.JSONDecodeError as e:
            self._send_error(ErrorCode.INVALID_MESSAGE, f"Invalid JSON: {e}")
        except Exception as e:
            self._send_error(ErrorCode.UNKNOWN, f"Failed to list instruments: {e}")
    
    def _handle_expansion_resolve(self, address: str, *args):
        """
        Handle /expansion/resolve - resolve instrument with intelligent matching.
        
        Expected args (JSON string):
            {
                "instrument": "krar",
                "genre": "eskista"
            }
        """
        self._log(f"📥 Received: {address}")
        
        if not self._expansion_manager:
            self._send_error(ErrorCode.UNKNOWN, "Expansion manager not available")
            return
        
        try:
            data = json.loads(args[0]) if args else {}
            instrument = data.get("instrument", "")
            genre = data.get("genre", "")
            
            if not instrument:
                self._send_error(ErrorCode.MISSING_PARAMETER, "Instrument name required")
                return
            
            result = self._expansion_manager.resolve_instrument(instrument, genre)
            
            self._send_message(OSCAddresses.EXPANSION_RESOLVE_RESPONSE, json.dumps(result.to_dict()))
            self._log(f"   Resolved '{instrument}' -> '{result.name}' ({result.match_type.value})")
            
        except json.JSONDecodeError as e:
            self._send_error(ErrorCode.INVALID_MESSAGE, f"Invalid JSON: {e}")
        except Exception as e:
            self._send_error(ErrorCode.UNKNOWN, f"Failed to resolve instrument: {e}")
    
    def _handle_expansion_import(self, address: str, *args):
        """
        Handle /expansion/import - import a new expansion pack.
        
        Expected args (JSON string):
            {
                "path": "/path/to/expansion"
            }
        """
        self._log(f"📥 Received: {address}")
        
        if not self._expansion_manager:
            self._send_error(ErrorCode.UNKNOWN, "Expansion manager not available")
            return
        
        try:
            data = json.loads(args[0]) if args else {}
            path = data.get("path", "")
            
            if not path:
                self._send_error(ErrorCode.MISSING_PARAMETER, "Expansion path required")
                return
            
            success = self._expansion_manager.add_expansion(path)
            
            if success:
                self._send_status("expansion_imported", {"path": path})
                self._log(f"   Imported expansion from: {path}")
            else:
                self._send_error(ErrorCode.UNKNOWN, f"Failed to import expansion from: {path}")
            
        except json.JSONDecodeError as e:
            self._send_error(ErrorCode.INVALID_MESSAGE, f"Invalid JSON: {e}")
        except Exception as e:
            self._send_error(ErrorCode.UNKNOWN, f"Failed to import expansion: {e}")
    
    def _handle_expansion_scan(self, address: str, *args):
        """
        Handle /expansion/scan - scan directory for expansions.
        
        Expected args (JSON string):
            {
                "directory": "/path/to/expansions"
            }
        """
        self._log(f"📥 Received: {address}")
        
        if not self._expansion_manager:
            self._send_error(ErrorCode.UNKNOWN, "Expansion manager not available")
            return
        
        try:
            data = json.loads(args[0]) if args else {}
            directory = data.get("directory", "")
            
            if not directory:
                self._send_error(ErrorCode.MISSING_PARAMETER, "Directory path required")
                return
            
            count = self._expansion_manager.scan_expansions(directory)
            
            self._send_status("expansion_scan_complete", {
                "directory": directory,
                "count": count,
            })
            self._log(f"   Scanned {directory}: found {count} expansions")
            
        except json.JSONDecodeError as e:
            self._send_error(ErrorCode.INVALID_MESSAGE, f"Invalid JSON: {e}")
        except Exception as e:
            self._send_error(ErrorCode.UNKNOWN, f"Failed to scan expansions: {e}")
    
    def _handle_expansion_enable(self, address: str, *args):
        """
        Handle /expansion/enable - enable or disable an expansion.
        
        Expected args (JSON string):
            {
                "expansion_id": "funk_o_rama",
                "enabled": true
            }
        """
        self._log(f"📥 Received: {address}")
        
        if not self._expansion_manager:
            self._send_error(ErrorCode.UNKNOWN, "Expansion manager not available")
            return
        
        try:
            data = json.loads(args[0]) if args else {}
            expansion_id = data.get("expansion_id", "")
            enabled = data.get("enabled", True)
            
            if not expansion_id:
                self._send_error(ErrorCode.MISSING_PARAMETER, "Expansion ID required")
                return
            
            self._expansion_manager.enable_expansion(expansion_id, enabled)
            
            self._send_status("expansion_enable_changed", {
                "expansion_id": expansion_id,
                "enabled": enabled,
            })
            self._log(f"   Expansion '{expansion_id}' enabled={enabled}")
            
        except json.JSONDecodeError as e:
            self._send_error(ErrorCode.INVALID_MESSAGE, f"Invalid JSON: {e}")
        except Exception as e:
            self._send_error(ErrorCode.UNKNOWN, f"Failed to change expansion state: {e}")
    
    # =========================================================================
    # Take Management Handlers
    # =========================================================================
    
    def _handle_select_take(self, address: str, *args):
        """
        Handle /take/select - select a specific take for a track.
        
        Expected args (JSON string):
            {
                "request_id": "uuid",
                "track": "drums",
                "take_id": "take_001"
            }
        """
        self._log(f"📥 Received: {address}")
        request_id = ""
        
        try:
            data = json.loads(args[0]) if args else {}
            if not isinstance(data, dict):
                self._send_error(ErrorCode.INVALID_MESSAGE, "Payload must be a JSON object")
                return
            request_id = str(data.get("request_id", "") or "")
            track = str(data.get("track", "") or "").strip()
            raw_take_id = data.get("take_id")
            take_id = "" if raw_take_id is None else str(raw_take_id).strip()
            
            if not track or not take_id:
                self._send_error(ErrorCode.MISSING_PARAMETER, 
                                 "track and take_id required", 
                                 request_id=request_id)
                return

            normalized_take = self._normalize_take_id(raw_take_id)
            if normalized_take is None:
                self._send_error(
                    ErrorCode.INVALID_MESSAGE,
                    f"Invalid take_id '{take_id}'",
                    request_id=request_id,
                )
                return
            
            # Store selected take (deduplicating normalized aliases cleanly)
            with self._lock:
                self._store_selected_take_locked(track, take_id)
            
            self._send_message(OSCAddresses.TAKE_SELECTED, json.dumps({
                "schema_version": SCHEMA_VERSION,
                "request_id": request_id,
                "track": track,
                "take_id": take_id,
                "success": True
            }))
            
            self._log(f"   🎬 Selected take '{take_id}' for track '{track}'")
            
        except json.JSONDecodeError as e:
            self._send_error(ErrorCode.INVALID_MESSAGE, f"Invalid JSON: {e}", request_id=request_id)
        except Exception as e:
            self._send_error(ErrorCode.UNKNOWN, str(e), request_id=request_id)
    
    def _handle_comp_takes(self, address: str, *args):
        """
        Handle /take/comp - composite takes across bar regions.
        
        Expected args (JSON string):
            {
                "request_id": "uuid",
                "track": "drums",
                "regions": [
                    {"start_bar": 0, "end_bar": 4, "take_id": "take_001"},
                    {"start_bar": 4, "end_bar": 8, "take_id": "take_002"}
                ]
            }
        """
        self._log(f"📥 Received: {address}")
        
        try:
            data = json.loads(args[0]) if args else {}
            request_id = data.get("request_id", "")
            track = data.get("track", "")
            regions = data.get("regions", [])
            
            if not track:
                self._send_error(ErrorCode.MISSING_PARAMETER, 
                                 "track required", 
                                 request_id=request_id)
                return
            
            if not regions:
                self._send_error(ErrorCode.MISSING_PARAMETER, 
                                 "regions array required", 
                                 request_id=request_id)
                return
            
            # Validate regions
            for region in regions:
                if "start_bar" not in region or "end_bar" not in region or "take_id" not in region:
                    self._send_error(ErrorCode.INVALID_MESSAGE, 
                                     "Each region requires start_bar, end_bar, take_id",
                                     request_id=request_id)
                    return
            
            # Store comp regions for the track
            self._comp_regions[track] = regions
            
            self._send_status("comp_regions_set", {
                "request_id": request_id,
                "track": track,
                "region_count": len(regions),
            })
            
            self._log(f"   🎬 Set {len(regions)} comp regions for track '{track}'")
            
        except json.JSONDecodeError as e:
            self._send_error(ErrorCode.INVALID_MESSAGE, f"Invalid JSON: {e}")
        except Exception as e:
            self._send_error(ErrorCode.UNKNOWN, str(e))

    @staticmethod
    def _normalize_take_id(take_id: Any) -> Optional[int]:
        """Normalize frontend take IDs like ``1``, ``take_001``, or ``Take 2`` to an integer."""
        if isinstance(take_id, bool):
            return None
        text = "" if take_id is None else str(take_id).strip()
        if not text:
            return None
        if text.isdigit():
            value = int(text)
            return value if value > 0 else None
        match = _TAKE_ID_RE.fullmatch(text)
        if not match:
            return None
        value = int(match.group("take"))
        return value if value > 0 else None

    @staticmethod
    def _get_track_name(track: Any) -> str:
        """Return a normalized MIDI track name."""
        try:
            return str(getattr(track, "name", "") or "").strip()
        except Exception:
            return ""

    @staticmethod
    def _parse_take_track_name(track_name: str) -> Optional[Dict[str, Any]]:
        """Parse generated take/comp track names from the cached project MIDI."""
        name = str(track_name or "").strip()
        if not name:
            return None

        take_match = _TAKE_TRACK_RE.fullmatch(name)
        if take_match:
            return {
                "original": take_match.group("original"),
                "kind": "take",
                "take_number": int(take_match.group("take")),
            }

        comp_match = _COMP_TRACK_RE.fullmatch(name)
        if comp_match:
            return {
                "original": comp_match.group("original"),
                "kind": "comp",
                "take_number": None,
            }

        return None

    @classmethod
    def _strip_take_suffix(cls, track_name: str) -> str:
        """Strip trailing ``_Take_N``, ``_Comp``, or ``(Take N)`` suffixes from a track label."""
        text = str(track_name or "").strip()
        if not text:
            return ""
        parsed = cls._parse_take_track_name(text)
        if parsed is not None:
            text = str(parsed["original"]).strip()
        text = _TAKE_PAREN_SUFFIX_RE.sub("", text).strip()
        return text

    @classmethod
    def _normalize_family_token(cls, name: str) -> str:
        """Normalize a track/family name for resilient matching across separators and casing."""
        base = cls._strip_take_suffix(name).casefold()
        if not base:
            return ""
        token = re.sub(r"[^a-z0-9]+", "_", base)
        return re.sub(r"_+", "_", token).strip("_")

    @classmethod
    def _split_colon_parts(cls, name: str) -> tuple[str, str]:
        """Return normalized ``(prefix, suffix)`` for ``Role: instrument`` track names."""
        base = cls._strip_take_suffix(name)
        if ":" not in base:
            return ("", "")
        prefix_raw, suffix_raw = base.split(":", 1)
        return (
            cls._normalize_family_token(prefix_raw),
            cls._normalize_family_token(suffix_raw),
        )

    @classmethod
    def _infer_track_role(cls, name: str) -> Optional[str]:
        """Infer a canonical musical role (drums, bass, chords, lead, pad, strings, vocal)."""
        base = cls._strip_take_suffix(name)
        if not base:
            return None

        prefix, suffix = cls._split_colon_parts(base)
        if prefix:
            if prefix in _TRACK_ROLE_ALIASES:
                return _TRACK_ROLE_ALIASES[prefix]
            for part in prefix.split("_"):
                if part in _TRACK_ROLE_ALIASES:
                    return _TRACK_ROLE_ALIASES[part]

        norm = cls._normalize_family_token(base)
        if norm in _TRACK_ROLE_ALIASES:
            return _TRACK_ROLE_ALIASES[norm]

        for part in norm.split("_"):
            if part in _TRACK_ROLE_ALIASES:
                return _TRACK_ROLE_ALIASES[part]

        if suffix:
            if suffix in _TRACK_ROLE_ALIASES:
                return _TRACK_ROLE_ALIASES[suffix]
            for part in suffix.split("_"):
                if part in _TRACK_ROLE_ALIASES:
                    return _TRACK_ROLE_ALIASES[part]

        return None

    @staticmethod
    def _resolve_mapping_key(mapping: Dict[str, Any], key: str) -> Optional[str]:
        """Resolve a mapping key case-insensitively while preserving canonical casing."""
        text = str(key or "").strip()
        if not text:
            return None
        if text in mapping:
            return text

        lowered = text.casefold()
        for existing_key in mapping.keys():
            if str(existing_key).strip().casefold() == lowered:
                return existing_key

        return None

    @classmethod
    def _resolve_take_family_for_key(cls, families: Dict[str, Any], key: str) -> Optional[str]:
        """Resolve a track name, normalized family name, colon part, or role to a MIDI take family."""
        text = str(key or "").strip()
        if not text or not families:
            return None

        # Tier 1 & 2: Exact or case-insensitive match
        direct = cls._resolve_mapping_key(families, text)
        if direct is not None:
            return direct

        # Tier 3: Normalized family token match (handles _Take_N, _Comp, separators)
        query_norm = cls._normalize_family_token(text)
        if query_norm:
            for family_name in families.keys():
                if cls._normalize_family_token(family_name) == query_norm:
                    return family_name

        # Tier 4: Colon prefix / suffix match (e.g. "lead" or "whine_lead" -> "Lead: whine_lead")
        if query_norm:
            prefix_matches: List[str] = []
            suffix_matches: List[str] = []
            for family_name in families.keys():
                prefix, suffix = cls._split_colon_parts(family_name)
                if prefix and prefix == query_norm:
                    prefix_matches.append(family_name)
                elif suffix and suffix == query_norm:
                    suffix_matches.append(family_name)
            if len(prefix_matches) == 1:
                return prefix_matches[0]
            if len(suffix_matches) == 1:
                return suffix_matches[0]
            if prefix_matches:
                return prefix_matches[0]
            if suffix_matches:
                return suffix_matches[0]

        # Tier 5: Canonical musical role match (e.g. "lead" -> "Melody", "808" -> "Bass")
        query_role = cls._infer_track_role(text)
        if query_role:
            role_matches = [
                family_name
                for family_name in families.keys()
                if cls._infer_track_role(family_name) == query_role
            ]
            if len(role_matches) == 1:
                return role_matches[0]
            if role_matches:
                return role_matches[0]

        return None

    @classmethod
    def _resolve_selected_takes_for_families(
        cls,
        families: Dict[str, Any],
        selections: Dict[str, Any],
    ) -> Dict[str, tuple[str, Any]]:
        """Map each MIDI take family to its best-matching ``(source_key, take_id)`` selection.

        Uses specificity tiers (exact -> case-insensitive -> normalized family name ->
        colon prefix/suffix -> canonical role) and claims specifically-matched keys so
        sibling tracks sharing a role never cross-contaminate.
        """
        resolved: Dict[str, tuple[str, Any]] = {}
        if not families or not selections:
            return resolved

        claimed_keys: Set[str] = set()
        family_names = list(families.keys())

        # Pass 1: Exact, case-insensitive, and normalized family token matches
        for family_name in family_names:
            matched_key = cls._resolve_mapping_key(selections, family_name)
            if matched_key is None:
                fam_norm = cls._normalize_family_token(family_name)
                if fam_norm:
                    for sel_key in selections.keys():
                        if cls._normalize_family_token(str(sel_key)) == fam_norm:
                            matched_key = sel_key
                            break
            if matched_key is not None:
                resolved[family_name] = (matched_key, selections[matched_key])
                claimed_keys.add(matched_key)

        # Pass 2: Colon prefix / suffix matches from unclaimed selection keys
        for family_name in family_names:
            if family_name in resolved:
                continue
            prefix, suffix = cls._split_colon_parts(family_name)
            if not prefix and not suffix:
                continue
            matched_key = None
            for sel_key in selections.keys():
                if sel_key in claimed_keys:
                    continue
                sel_norm = cls._normalize_family_token(str(sel_key))
                if not sel_norm:
                    continue
                if suffix and sel_norm == suffix:
                    matched_key = sel_key
                    break
                if prefix and sel_norm == prefix:
                    matched_key = sel_key
                    break
            if matched_key is not None:
                resolved[family_name] = (matched_key, selections[matched_key])
                claimed_keys.add(matched_key)

        # Pass 3: Canonical role matches from unclaimed selection keys
        for family_name in family_names:
            if family_name in resolved:
                continue
            fam_role = cls._infer_track_role(family_name)
            if not fam_role:
                continue
            for sel_key in selections.keys():
                if sel_key in claimed_keys:
                    continue
                if cls._infer_track_role(str(sel_key)) == fam_role:
                    resolved[family_name] = (sel_key, selections[sel_key])
                    claimed_keys.add(sel_key)
                    break

        return resolved

    def _store_selected_take_locked(self, track: str, take_id: str) -> None:
        """Store a take selection while removing stale duplicate normalized keys."""
        norm = self._normalize_family_token(track)
        if norm:
            stale_keys = [
                existing
                for existing in list(self._selected_takes.keys())
                if existing != track and self._normalize_family_token(existing) == norm
            ]
            for stale_key in stale_keys:
                self._selected_takes.pop(stale_key, None)
        self._selected_takes[track] = take_id

    @staticmethod
    def _clone_midi_track(track: Any):
        """Deep-copy a MIDI track for temporary arrangement rendering."""
        import mido

        cloned = mido.MidiTrack()
        for msg in track:
            cloned.append(msg.copy())
        return cloned

    def _has_comp_regions_for_track(self, track_name: str) -> bool:
        """Return True when frontend-only comp regions exist for a track."""
        return self._resolve_mapping_key(self._comp_regions, track_name) is not None

    def _selected_take_number_for_track(
        self,
        track_name: str,
        *,
        resolved_stored_selections: Optional[Dict[str, tuple[str, Any]]] = None,
    ) -> Optional[int]:
        """Resolve a stored frontend selection to a concrete take number."""
        selected_value: Any = None
        if resolved_stored_selections is not None:
            matched = resolved_stored_selections.get(track_name)
            if matched is None:
                return None
            selected_value = matched[1]
        else:
            with self._lock:
                selected_key = self._resolve_mapping_key(self._selected_takes, track_name)
                if selected_key is None:
                    return None
                selected_value = self._selected_takes.get(selected_key)

        normalized_take = self._normalize_take_id(selected_value)
        if normalized_take is None:
            raise ValueError(
                f"Selected take '{selected_value}' for track '{track_name}' is invalid"
            )
        return normalized_take

    def _collect_take_families(self, midi_file: Any) -> Dict[str, Dict[str, Any]]:
        """Collect generated take families and optional comp tracks from a MIDI file."""
        families: Dict[str, Dict[str, Any]] = {}

        for track in midi_file.tracks:
            family_info = self._parse_take_track_name(self._get_track_name(track))
            if family_info is None:
                continue

            original_name = family_info["original"]
            family = families.setdefault(original_name, {"takes": {}, "comp": None})

            if family_info["kind"] == "comp":
                family["comp"] = track
            else:
                family["takes"][family_info["take_number"]] = track

        return families

    def _select_family_track(
        self,
        original_name: str,
        family: Dict[str, Any],
        *,
        use_comp: bool,
        requested_take_number: Optional[int] = None,
        explicit_track_requested: bool = False,
        resolved_stored_selections: Optional[Dict[str, tuple[str, Any]]] = None,
    ):
        """Choose the concrete MIDI track to render for one take family."""
        takes = family.get("takes", {})
        comp_track = family.get("comp")

        if requested_take_number is not None:
            requested_track = takes.get(requested_take_number)
            if requested_track is None:
                raise ValueError(
                    f"Requested take '{requested_take_number}' not found for track '{original_name}'"
                )
            return requested_track

        if explicit_track_requested and use_comp:
            if comp_track is not None:
                return comp_track
            if self._has_comp_regions_for_track(original_name):
                raise ValueError(
                    f"Track '{original_name}' has comp regions but no renderable comp track"
                )
            raise ValueError(f"Comp track not found for track '{original_name}'")

        if use_comp and comp_track is not None:
            return comp_track

        selected_take_number = self._selected_take_number_for_track(
            original_name,
            resolved_stored_selections=resolved_stored_selections,
        )
        if selected_take_number is not None:
            selected_track = takes.get(selected_take_number)
            if selected_track is None:
                raise ValueError(
                    f"Requested take '{selected_take_number}' not found for track '{original_name}'"
                )
            return selected_track

        default_track = takes.get(1)
        if default_track is None:
            raise ValueError(f"Take_1 not found for track '{original_name}'")

        return default_track

    def _build_take_render_midi(self, midi_file: Any, selected_tracks: Dict[str, Any]):
        """Build a temporary whole-project MIDI using the chosen take per family."""
        import mido

        rendered_mid = mido.MidiFile(ticks_per_beat=midi_file.ticks_per_beat)
        emitted_families = set()

        for track in midi_file.tracks:
            family_info = self._parse_take_track_name(self._get_track_name(track))
            if family_info is None:
                rendered_mid.tracks.append(self._clone_midi_track(track))
                continue

            original_name = family_info["original"]
            if original_name in emitted_families:
                continue

            chosen_track = selected_tracks.get(original_name)
            if chosen_track is None:
                continue

            rendered_mid.tracks.append(self._clone_midi_track(chosen_track))
            emitted_families.add(original_name)

        return rendered_mid

    @staticmethod
    def _safe_filename_fragment(value: str, default: str) -> str:
        """Create a filesystem-friendly filename fragment."""
        cleaned = re.sub(r"[^A-Za-z0-9._-]+", "_", str(value or "").strip())
        cleaned = cleaned.strip("._-")
        return cleaned or default

    def _build_render_filename(self, midi_path: Path, track: str, take_id: str, use_comp: bool) -> str:
        """Build a truthful output filename for rendered take requests."""
        project_name = self._safe_filename_fragment(midi_path.stem, "project")
        filename_parts = [project_name]

        if track:
            filename_parts.append(self._safe_filename_fragment(track, "track"))

        normalized_take = self._normalize_take_id(take_id)
        if normalized_take is not None:
            filename_parts.append(f"take_{normalized_take:03d}")
        elif track and use_comp:
            filename_parts.append("comp")
        elif use_comp:
            filename_parts.append("selected_comp")
        else:
            filename_parts.append("selected_takes")

        return "_".join(filename_parts) + ".wav"

    def _resolve_render_output_path(
        self,
        requested_output_path: str,
        midi_path: Path,
        cached_request: Optional[GenerationRequest],
        *,
        track: str,
        take_id: str,
        use_comp: bool,
    ) -> Path:
        """Resolve the caller's output_path into a concrete WAV file path."""
        default_parent = midi_path.parent
        if cached_request and cached_request.output_dir:
            default_parent = Path(cached_request.output_dir)

        filename = self._build_render_filename(midi_path, track, take_id, use_comp)
        requested_text = str(requested_output_path or "").strip()

        if not requested_text:
            default_parent.mkdir(parents=True, exist_ok=True)
            return default_parent / filename

        requested_path = Path(requested_text)
        if requested_path.suffix.lower() == ".wav":
            requested_path.parent.mkdir(parents=True, exist_ok=True)
            return requested_path

        requested_path.mkdir(parents=True, exist_ok=True)
        return requested_path / filename

    def _create_audio_renderer(
        self,
        cached_request: Optional[GenerationRequest],
        cached_result: GenerationResult,
    ):
        """Create a renderer for truthful whole-project take rendering."""
        from ..audio_renderer import AudioRenderer

        metadata = cached_result.metadata if isinstance(cached_result.metadata, dict) else {}
        genre = metadata.get("genre")
        if cached_request and cached_request.genre:
            genre = cached_request.genre

        soundfont_path = self.config.default_soundfont or None
        if cached_request and cached_request.soundfont:
            soundfont_path = cached_request.soundfont

        return AudioRenderer(
            soundfont_path=soundfont_path,
            expansion_manager=self._expansion_manager,  # type: ignore[arg-type]
            genre=str(genre) if genre else "trap_soul",
            ai_metadata={
                "source_task_id": cached_result.task_id,
                "source_request_id": cached_result.request_id,
                "source_midi_path": cached_result.midi_path,
            },
        )
    
    def _handle_render_take(self, address: str, *args):
        """
        Handle /take/render - render a truthful whole-project arrangement to audio.
        
        Expected args (JSON string):
            {
                "request_id": "uuid",
                "track": "drums",         # Optional: override one take family
                "take_id": "take_001",    # Optional explicit take override
                "use_comp": false,        # Prefer actual *_Comp tracks when available
                "selected_takes": {       # Optional batched mix-and-match overrides
                    "Drums": "take_002",
                    "bass": "2"
                },
                "output_path": "path/to/output.wav/or/directory"
            }

        The current live JUCE request shape (trackless use_comp=true with an output
        directory or explicit .wav file path, plus optional selected_takes map) is
        accepted and renders the exact user-chosen whole-project arrangement.
        """
        self._log(f"📥 Received: {address}")
        request_id = ""
        
        try:
            data = json.loads(args[0]) if args else {}
            if not isinstance(data, dict):
                self._send_error(ErrorCode.INVALID_MESSAGE, "Payload must be a JSON object")
                return
            request_id = str(data.get("request_id", "") or "")
            track = str(data.get("track", "") or "").strip()
            raw_take_id = data.get("take_id")
            take_id = "" if raw_take_id is None else str(raw_take_id).strip()
            use_comp = bool(data.get("use_comp", False))
            output_path = str(data.get("output_path", "") or "").strip()

            raw_selected_takes = data.get("selected_takes")
            if isinstance(raw_selected_takes, str):
                stripped_sel = raw_selected_takes.strip()
                raw_selected_takes = json.loads(stripped_sel) if stripped_sel else None

            validated_selected_takes: Dict[str, str] = {}
            if raw_selected_takes is not None:
                if not isinstance(raw_selected_takes, dict):
                    self._send_error(
                        ErrorCode.INVALID_MESSAGE,
                        "selected_takes must be a JSON object mapping track to take_id",
                        request_id=request_id,
                    )
                    return
                for raw_sel_track, raw_sel_take in raw_selected_takes.items():
                    sel_track = str(raw_sel_track or "").strip()
                    sel_take_str = "" if raw_sel_take is None else str(raw_sel_take).strip()
                    if not sel_track or not sel_take_str:
                        continue
                    if self._normalize_take_id(raw_sel_take) is None:
                        self._send_error(
                            ErrorCode.INVALID_MESSAGE,
                            f"Invalid take_id '{sel_take_str}' in selected_takes for track '{sel_track}'",
                            request_id=request_id,
                        )
                        return
                    validated_selected_takes[sel_track] = sel_take_str

            requested_take_number = None
            if take_id:
                requested_take_number = self._normalize_take_id(raw_take_id)
                if requested_take_number is None:
                    self._send_error(
                        ErrorCode.INVALID_MESSAGE,
                        f"Invalid take_id '{take_id}'",
                        request_id=request_id,
                    )
                    return
                if not track:
                    self._send_error(
                        ErrorCode.MISSING_PARAMETER,
                        "track required when take_id is provided",
                        request_id=request_id,
                    )
                    return

            if track and not take_id and not use_comp:
                self._send_error(
                    ErrorCode.MISSING_PARAMETER,
                    "take_id required when rendering a specific track without use_comp",
                    request_id=request_id,
                )
                return

            cached_context = self._last_render_context or {}
            cached_result = cached_context.get("result")
            cached_request = cached_context.get("request")

            if not cached_result or not cached_result.success or not cached_result.midi_path:
                self._send_error(
                    ErrorCode.GENERATION_FAILED,
                    "No prior successful generation with cached MIDI is available to render",
                    request_id=request_id,
                )
                return

            midi_path = Path(cached_result.midi_path)
            if not midi_path.exists():
                self._send_error(
                    ErrorCode.FILE_NOT_FOUND,
                    f"Cached MIDI file not found: {midi_path}",
                    request_id=request_id,
                )
                return

            try:
                import mido
            except ImportError as e:
                self._send_error(
                    ErrorCode.OPTIONAL_DEPENDENCY_MISSING,
                    f"MIDI take rendering requires mido: {e}",
                    request_id=request_id,
                )
                return

            try:
                midi_file = mido.MidiFile(str(midi_path))
            except Exception as e:
                self._send_error(
                    ErrorCode.GENERATION_FAILED,
                    f"Failed to load cached MIDI: {e}",
                    request_id=request_id,
                )
                return

            families = self._collect_take_families(midi_file)
            if not any(family.get("takes") for family in families.values()):
                self._send_error(
                    ErrorCode.GENERATION_FAILED,
                    "No take tracks available in cached MIDI",
                    request_id=request_id,
                )
                return

            # Apply optional batched selected_takes overrides BEFORE choosing tracks
            batch_take_overrides: Dict[str, int] = {}
            if validated_selected_takes:
                matched_batch = self._resolve_selected_takes_for_families(
                    families,
                    validated_selected_takes,
                )
                matched_source_keys: Set[str] = set()
                with self._lock:
                    # Remove any stale alias keys in _selected_takes that previously mapped
                    # to families now explicitly overridden by this render call.
                    existing_by_family = self._resolve_selected_takes_for_families(
                        families,
                        self._selected_takes,
                    )
                    for canonical_family, (source_key, sel_take_str) in matched_batch.items():
                        matched_source_keys.add(source_key)
                        prev = existing_by_family.get(canonical_family)
                        if prev is not None and prev[0] != canonical_family:
                            self._selected_takes.pop(prev[0], None)
                        self._store_selected_take_locked(canonical_family, str(sel_take_str))
                        norm_num = self._normalize_take_id(sel_take_str)
                        if norm_num is not None:
                            batch_take_overrides[canonical_family] = norm_num
                    for raw_sel_track, sel_take_str in validated_selected_takes.items():
                        if raw_sel_track not in matched_source_keys:
                            self._store_selected_take_locked(raw_sel_track, sel_take_str)

            with self._lock:
                stored_snapshot = dict(self._selected_takes)
            resolved_stored_selections = self._resolve_selected_takes_for_families(
                families,
                stored_snapshot,
            )

            resolved_track = self._resolve_take_family_for_key(families, track) if track else None
            if track and resolved_track is None:
                self._send_error(
                    ErrorCode.INVALID_MESSAGE,
                    f"Requested track '{track}' not found",
                    request_id=request_id,
                )
                return

            try:
                selected_tracks: Dict[str, Any] = {}
                rendered_selection_summary: Dict[str, str] = {}
                for original_name, family in families.items():
                    explicit_override = bool(resolved_track) and original_name == resolved_track
                    family_requested_take = (
                        requested_take_number
                        if explicit_override
                        else batch_take_overrides.get(original_name)
                    )
                    chosen_track = self._select_family_track(
                        original_name,
                        family,
                        use_comp=use_comp,
                        requested_take_number=family_requested_take,
                        explicit_track_requested=explicit_override,
                        resolved_stored_selections=resolved_stored_selections,
                    )
                    selected_tracks[original_name] = chosen_track
                    chosen_info = self._parse_take_track_name(self._get_track_name(chosen_track))
                    if chosen_info is not None:
                        if chosen_info["kind"] == "comp":
                            rendered_selection_summary[original_name] = "comp"
                        else:
                            rendered_selection_summary[original_name] = f"take_{int(chosen_info['take_number']):03d}"
            except ValueError as e:
                self._send_error(ErrorCode.INVALID_MESSAGE, str(e), request_id=request_id)
                return

            try:
                output_wav_path = self._resolve_render_output_path(
                    output_path,
                    midi_path,
                    cached_request,
                    track=resolved_track or track,
                    take_id=take_id,
                    use_comp=use_comp,
                )
            except OSError as e:
                self._send_error(
                    ErrorCode.OUTPUT_DIR_NOT_WRITABLE,
                    f"Could not prepare output path: {e}",
                    request_id=request_id,
                )
                return

            try:
                if output_wav_path.exists():
                    if output_wav_path.is_dir():
                        raise IsADirectoryError(f"Output path is a directory: {output_wav_path}")
                    output_wav_path.unlink()
            except OSError as e:
                self._send_error(
                    ErrorCode.FILE_WRITE_FAILED,
                    f"Could not prepare output file: {e}",
                    request_id=request_id,
                )
                return

            try:
                with tempfile.TemporaryDirectory(prefix="muse_take_render_") as temp_dir:
                    temp_midi_path = Path(temp_dir) / f"{midi_path.stem}_take_render.mid"
                    render_midi = self._build_take_render_midi(midi_file, selected_tracks)
                    render_midi.save(str(temp_midi_path))

                    renderer = self._create_audio_renderer(cached_request, cached_result)
                    render_success = renderer.render_midi_file(
                        str(temp_midi_path),
                        str(output_wav_path),
                        None,
                    )
            except ImportError as e:
                self._send_error(
                    ErrorCode.OPTIONAL_DEPENDENCY_MISSING,
                    f"Audio rendering dependencies are missing: {e}",
                    request_id=request_id,
                )
                return
            except Exception as e:
                self._send_error(
                    ErrorCode.AUDIO_RENDER_FAILED,
                    f"Render failed: {e}",
                    request_id=request_id,
                )
                return

            if not render_success or not output_wav_path.exists():
                self._send_error(
                    ErrorCode.AUDIO_RENDER_FAILED,
                    f"Renderer failed to produce output WAV: {output_wav_path}",
                    request_id=request_id,
                )
                return

            self._send_message(OSCAddresses.TAKE_RENDERED, json.dumps({
                "schema_version": SCHEMA_VERSION,
                "request_id": request_id,
                "track": resolved_track or track,
                "take_id": take_id if take_id else ("comp" if track and use_comp else ""),
                "output_path": str(output_wav_path),
                "selected_takes": rendered_selection_summary,
                "success": True
            }))
            
            self._log(f"   🎬 Rendered take arrangement to '{output_wav_path}'")
            
        except json.JSONDecodeError as e:
            self._send_error(ErrorCode.INVALID_MESSAGE, f"Invalid JSON: {e}", request_id=request_id)
        except Exception as e:
            self._send_error(ErrorCode.UNKNOWN, str(e), request_id=request_id)
    
    # =========================================================================
    # Worker Callbacks
    # =========================================================================
    
    def _on_progress(self, step: str, percent: float, message: str):
        """Called by worker to report progress."""
        self._send_message(OSCAddresses.PROGRESS, json.dumps({
            "schema_version": SCHEMA_VERSION,
            "request_id": self._current_request_id or "",
            "step": step,
            "percent": percent,
            "message": message,
        }))
        
        if self.config.verbose:
            bar_width = 20
            filled = int(bar_width * percent)
            bar = "█" * filled + "░" * (bar_width - filled)
            self._log(f"   [{bar}] {percent*100:5.1f}% - {message}", end="\r")
            if percent >= 1.0:
                print()  # New line after completion

    def _on_generation_complete(self, result: GenerationResult):
        """Called by worker when generation completes."""
        payload = result.to_dict()
        if not isinstance(payload.get("sections"), list):
            payload["sections"] = normalize_result_sections(
                result.sections or (result.metadata.get("sections") if isinstance(result.metadata, dict) else None),
                midi_path=result.midi_path,
                genre=str((result.metadata or {}).get("genre") or "") if isinstance(result.metadata, dict) else "",
            )
        if isinstance(result.metadata, dict):
            if "verifier_diagnostic" not in payload and isinstance(result.metadata.get("verifier_diagnostic"), dict):
                payload["verifier_diagnostic"] = result.metadata["verifier_diagnostic"]
            if "audio_audit" not in payload and isinstance(result.metadata.get("audio_audit"), dict):
                payload["audio_audit"] = result.metadata["audio_audit"]
            if "synth_macros" not in payload and isinstance(result.metadata.get("synth_macros"), dict):
                payload["synth_macros"] = result.metadata["synth_macros"]
            if "motif_diagnostics" not in payload and isinstance(result.metadata.get("motif_diagnostics"), dict):
                payload["motif_diagnostics"] = result.metadata["motif_diagnostics"]
        if "synth_macros" not in payload and isinstance(result.synth_macros, dict):
            payload["synth_macros"] = result.synth_macros
        if "motif_diagnostics" not in payload and isinstance(result.motif_diagnostics, dict):
            payload["motif_diagnostics"] = result.motif_diagnostics
        self._send_message(OSCAddresses.COMPLETE, json.dumps(payload))

        pending_request = self._pending_generation_request
        if result.success and result.midi_path:
            self._last_render_context = {
                "result": dataclasses.replace(result),
                "request": dataclasses.replace(pending_request) if pending_request else None,
            }
            with self._lock:
                self._selected_takes.clear()
                self._comp_regions.clear()
        self._pending_generation_request = None
        
        # Clear current request_id after completion
        self._current_request_id = None
        
        self._log(f"✅ Generation complete: {result.task_id}")
        if result.request_id:
            self._log(f"   Request ID: {result.request_id}")
            self._log(f"   Audio: {Path(result.audio_path).name}")
        
        if self.on_generation_complete:
            self.on_generation_complete(result)
    
    def _on_instruments_loaded(self, result: Dict[str, Any]):
        """Called when instrument scanning completes."""
        self._send_message(OSCAddresses.INSTRUMENTS_LOADED, json.dumps(result))
        
        self._log(f"🎸 Instruments loaded: {result.get('count', 0)} total")
        if self.config.verbose:
            for source, count in result.get("sources", {}).items():
                self._log(f"   {Path(source).name}: {count}")
    
    def _on_error(self, error_code: int, message: str):
        """Called by worker on error."""
        if error_code in (
            ErrorCode.GENERATION_FAILED,
            ErrorCode.GENERATION_TIMEOUT,
            ErrorCode.GENERATION_CANCELLED,
        ):
            self._pending_generation_request = None

        self._send_error(error_code, message)
        
        if self.on_error:
            self.on_error(error_code, message)
    
    # =========================================================================
    # OSC Message Sending
    # =========================================================================
    
    def _send_message(self, address: str, *args):
        """Send an OSC message to the client."""
        if self._client:
            try:
                self._client.send_message(address, args)
            except Exception as e:
                self._log(f"⚠️  Failed to send message: {e}")
    
    def _send_error(self, code: int, message: str, request_id: str = ""):
        """Send an error message to the client with request_id correlation."""
        self._log(f"❌ Error [{code}]: {message}")
        
        # Use provided request_id or fall back to current request
        req_id = request_id or self._current_request_id or ""
        
        self._send_message(OSCAddresses.ERROR, json.dumps({
            "schema_version": SCHEMA_VERSION,
            "request_id": req_id,
            "code": code,
            "message": message,
            "recoverable": code not in (
                ErrorCode.SHUTDOWN_IN_PROGRESS,
                ErrorCode.WORKER_CRASHED,
            ),
        }))
    
    def _send_status(self, status: str, data: Dict[str, Any], request_id: str = ""):
        """Send a status update to the client."""
        payload: Dict[str, Any] = {
            "schema_version": SCHEMA_VERSION,
            "status": status,
            **data,
        }
        if request_id and "request_id" not in payload:
            payload["request_id"] = request_id
        self._send_message(OSCAddresses.STATUS, json.dumps(payload))

    # =========================================================================
    # Intelligence Push Notifications (Sprint 4)
    # =========================================================================

    def notify_genre_dna(self, genre: str, vector: Dict[str, float]):
        """Push genre DNA computation result to JUCE display."""
        self._send_message(OSCAddresses.INTEL_GENRE_DNA, json.dumps({
            "genre": genre,
            "vector": vector,
        }))
        self._log(f"🧬 Genre DNA pushed: {genre}")

    def notify_preference_update(self, dimension: str, old_value: float, new_value: float):
        """Push preference dimension update to JUCE display."""
        self._send_message(OSCAddresses.INTEL_PREFERENCE_UPDATE, json.dumps({
            "dimension": dimension,
            "old_value": round(old_value, 4),
            "new_value": round(new_value, 4),
        }))
        self._log(f"📊 Preference pushed: {dimension} {old_value:.2f}->{new_value:.2f}")

    def notify_search_result(self, query: str, results: list):
        """Push embedding search results to JUCE display."""
        summary = [{"name": r.get("name", ""), "score": round(r.get("similarity", 0), 3)}
                   for r in results[:5]]
        self._send_message(OSCAddresses.INTEL_SEARCH_RESULT, json.dumps({
            "query": query,
            "count": len(results),
            "top": summary,
        }))
        self._log(f"🔍 Search pushed: '{query}' -> {len(results)} results")

    def notify_session_compressed(self, level: str, token_budget: int):
        """Push session compression event to JUCE display."""
        self._send_message(OSCAddresses.INTEL_SESSION_COMPRESSED, json.dumps({
            "level": level,
            "token_budget": token_budget,
        }))
        self._log(f"📦 Compression pushed: L{level} (budget={token_budget})")

    def notify_fusion_result(self, name: str, sources: list, distance_class: str):
        """Push genre fusion result to JUCE display."""
        self._send_message(OSCAddresses.INTEL_FUSION_RESULT, json.dumps({
            "name": name,
            "sources": sources,
            "distance": distance_class,
        }))
        self._log(f"🎛️ Fusion pushed: {name} ({distance_class})")

    def notify_exploration(self, suggestion: Dict[str, Any]):
        """Push exploration suggestion to JUCE display."""
        self._send_message(OSCAddresses.INTEL_EXPLORATION, json.dumps(suggestion))
        self._log(f"🎲 Exploration pushed: {suggestion.get('dimension', '?')}")

    # =========================================================================
    # Producer Agent Bridge Handlers
    # =========================================================================

    def _send_agent_json(
        self,
        address: str,
        payload_obj: Any,
        max_chunk_bytes: int = 6000,
        direct_threshold_bytes: Optional[int] = None,
    ) -> None:
        """
        Send a Producer Agent JSON payload safely over UDP.
        Payloads <= direct_threshold_bytes (default 16 KB, well below JUCE's 65,535-byte
        OSCReceiver buffer) are sent directly to `address` (100% backward compatible).
        Larger payloads are split cleanly into UTF-8-safe `<= max_chunk_bytes` (6 KB)
        `/agent/chunk` frames with gentle pacing so Windows' 64 KB UDP socket receive
        buffer never drops burst packets or hits WinError 10040.
        """
        payload_str = (
            payload_obj
            if isinstance(payload_obj, str)
            else json.dumps(payload_obj, separators=(",", ":"))
        )
        direct_limit = (
            int(direct_threshold_bytes)
            if direct_threshold_bytes is not None
            else (16000 if max_chunk_bytes == 6000 else max_chunk_bytes)
        )
        if len(payload_str.encode("utf-8")) <= direct_limit:
            self._send_message(address, payload_str)
            return

        # Split on character boundaries keeping each chunk <= max_chunk_bytes UTF-8 bytes
        chunks: List[str] = []
        buf: List[str] = []
        buf_bytes = 0
        for ch in payload_str:
            ch_bytes = len(ch.encode("utf-8"))
            if buf and buf_bytes + ch_bytes > max_chunk_bytes:
                chunks.append("".join(buf))
                buf = [ch]
                buf_bytes = ch_bytes
            else:
                buf.append(ch)
                buf_bytes += ch_bytes
        if buf:
            chunks.append("".join(buf))

        transfer_id = uuid.uuid4().hex[:12]
        total = len(chunks)
        for idx, chunk in enumerate(chunks):
            self._send_message(OSCAddresses.AGENT_CHUNK, address, transfer_id, idx, total, chunk)
            if total > 1 and idx + 1 < total:
                time.sleep(0.001)

    def _handle_agent_providers(self, address: str, *args):
        """Return available and pluggable Producer Agent provider adapters."""
        try:
            from ..agent_bridge import get_agent_bridge

            bridge = get_agent_bridge()
            providers = bridge.list_providers()
            modules = bridge.list_modules().get("modules", [])
            self._send_agent_json(
                OSCAddresses.AGENT_PROVIDERS_RESPONSE,
                {"providers": providers, "modules": modules},
            )
        except Exception as e:
            self._send_agent_json(
                OSCAddresses.AGENT_PROVIDERS_RESPONSE,
                {"providers": [], "error": str(e)},
            )

    def _handle_agent_cancel(self, address: str, *args):
        """Cancel an in-flight streaming Producer Agent turn."""
        raw_payload = args[0] if args else "{}"
        try:
            payload = json.loads(raw_payload) if isinstance(raw_payload, str) else {}
        except Exception:
            payload = {}
        request_id = str(payload.get("request_id", ""))
        try:
            from ..agent_bridge import get_agent_bridge

            cancelled = get_agent_bridge().cancel_turn(request_id)
            self._send_message(
                OSCAddresses.STATUS,
                json.dumps({
                    "schema_version": SCHEMA_VERSION,
                    "status": "agent_cancelled" if cancelled else "agent_cancel_ignored",
                    "request_id": request_id,
                }),
            )
        except Exception as e:
            self._log(f"⚠️ Agent cancel error: {e}")

    def _handle_agent_settings_get(self, address: str, *args):
        """Return persistent user settings (skills, knowledgebases, tools, ACP hosts, privacy)."""
        try:
            from ..agent_bridge import get_agent_bridge

            settings_dict = get_agent_bridge().get_settings()
            self._send_agent_json(OSCAddresses.AGENT_SETTINGS_RESPONSE, settings_dict)
        except Exception as e:
            self._send_agent_json(OSCAddresses.AGENT_SETTINGS_RESPONSE, {"error": str(e)})

    def _handle_agent_settings_update(self, address: str, *args):
        """Update persistent user settings and push refreshed provider & usage views."""
        raw_payload = args[0] if args else "{}"
        try:
            patch = json.loads(raw_payload) if isinstance(raw_payload, str) else {}
        except Exception:
            patch = {}
        try:
            from ..agent_bridge import get_agent_bridge

            bridge = get_agent_bridge()
            updated = bridge.update_settings(patch)
            if isinstance(patch, dict) and ("update_model_storage" in patch or "model_storage" in patch):
                if self._gen_worker is not None:
                    planner = getattr(self._gen_worker, "_neural_planner", None)
                    if planner is not None and hasattr(planner, "apply_model_storage"):
                        planner.apply_model_storage(bridge.settings_store.get().model_storage)
            self._send_agent_json(OSCAddresses.AGENT_SETTINGS_RESPONSE, updated)
            self._send_agent_json(
                OSCAddresses.AGENT_PROVIDERS_RESPONSE,
                {"providers": bridge.list_providers(), "modules": bridge.list_modules().get("modules", [])},
            )
            self._send_agent_json(
                OSCAddresses.AGENT_USAGE_RESPONSE,
                bridge.get_usage_breakdown(),
            )
        except Exception as e:
            self._send_agent_json(OSCAddresses.AGENT_SETTINGS_RESPONSE, {"error": str(e)})

    def _handle_agent_usage_get(self, address: str, *args):
        """Return privacy-first per-ACP-host token usage breakdown."""
        try:
            from ..agent_bridge import get_agent_bridge

            usage_dict = get_agent_bridge().get_usage_breakdown()
            self._send_agent_json(OSCAddresses.AGENT_USAGE_RESPONSE, usage_dict)
        except Exception as e:
            self._send_agent_json(OSCAddresses.AGENT_USAGE_RESPONSE, {"error": str(e)})

    def _handle_agent_usage_reset(self, address: str, *args):
        """Reset local usage stats (all or single ACP host) and emit updated snapshot."""
        raw_payload = args[0] if args else "{}"
        try:
            payload = json.loads(raw_payload) if isinstance(raw_payload, str) else {}
        except Exception:
            payload = {}
        host_id = str(payload.get("host_id", "")).strip() or None
        try:
            from ..agent_bridge import get_agent_bridge

            bridge = get_agent_bridge()
            bridge.reset_usage(host_id=host_id)
            self._send_agent_json(
                OSCAddresses.AGENT_USAGE_RESPONSE,
                bridge.get_usage_breakdown(),
            )
        except Exception as e:
            self._send_agent_json(OSCAddresses.AGENT_USAGE_RESPONSE, {"error": str(e)})

    def _handle_agent_memory_get(self, address: str, *args):
        """Return persistent progressive memory items and thread summaries."""
        raw_payload = args[0] if args else "{}"
        try:
            payload = json.loads(raw_payload) if isinstance(raw_payload, str) else {}
        except Exception:
            payload = {}
        project_id = str(payload.get("project_id", "")).strip()
        try:
            from ..agent_bridge import get_agent_bridge

            snap = get_agent_bridge().get_memory_snapshot(project_id=project_id)
            self._send_agent_json(OSCAddresses.AGENT_MEMORY_RESPONSE, snap)
        except Exception as e:
            self._send_agent_json(OSCAddresses.AGENT_MEMORY_RESPONSE, {"error": str(e)})

    def _handle_agent_memory_feedback(self, address: str, *args):
        """Record remember/forget/accept/reject feedback and return refreshed memory snapshot."""
        raw_payload = args[0] if args else "{}"
        try:
            payload = json.loads(raw_payload) if isinstance(raw_payload, str) else {}
        except Exception:
            payload = {}
        try:
            from ..agent_bridge import get_agent_bridge

            bridge = get_agent_bridge()
            result = bridge.record_memory_feedback(payload)
            snap = bridge.get_memory_snapshot(project_id=str(payload.get("project_id", "")).strip())
            snap["feedback_result"] = result
            self._send_agent_json(OSCAddresses.AGENT_MEMORY_RESPONSE, snap)
        except Exception as e:
            self._send_agent_json(OSCAddresses.AGENT_MEMORY_RESPONSE, {"error": str(e)})

    def _handle_agent_chat(self, address: str, *args):
        """Handle a conversational turn on the provider-agnostic Producer Agent Bridge with live streaming."""
        raw_payload = args[0] if args else "{}"
        try:
            payload = json.loads(raw_payload) if isinstance(raw_payload, str) else {}
        except Exception:
            payload = {"message": str(raw_payload)}

        def _on_stream_chunk(chunk_event: Any) -> None:
            try:
                self._send_agent_json(OSCAddresses.AGENT_STREAM, chunk_event.to_dict())
            except Exception:
                pass

        def _worker():
            try:
                from ..agent_bridge import get_agent_bridge

                bridge = get_agent_bridge()
                stream_enabled = bool(payload.get("stream", True))
                reply = bridge.handle_turn_stream(
                    payload,
                    on_chunk=_on_stream_chunk if stream_enabled else None,
                )
                self._send_agent_json(OSCAddresses.AGENT_REPLY, reply)
                # Push updated usage metrics asynchronously so UI stays fresh
                self._send_agent_json(
                    OSCAddresses.AGENT_USAGE_RESPONSE,
                    bridge.get_usage_breakdown(),
                )
            except Exception as e:
                fallback = {
                    "request_id": str(payload.get("request_id", "")),
                    "thread_id": str(payload.get("thread_id", "default")),
                    "provider_id": str(payload.get("provider_id", "apollo_local")),
                    "provider_name": "Apollo Local",
                    "actual_provider_id": "apollo_local",
                    "actual_model_id": "",
                    "fallback_used": False,
                    "fallback_reason": str(e),
                    "auth_methods": [],
                    "reply_text": f"Agent bridge error: {e}",
                    "suggested_prompt": str(payload.get("message", "")),
                    "suggested_action": "none",
                    "status": "error",
                }
                self._send_agent_json(OSCAddresses.AGENT_REPLY, fallback)

        threading.Thread(target=_worker, name="AgentBridgeTurn", daemon=True).start()

    def _handle_agent_provider_probe(self, address: str, *args):
        """Probe a single BYOK or ACP provider asynchronously and return normalized diagnostics."""
        raw_payload = args[0] if args else "{}"
        try:
            payload = json.loads(raw_payload) if isinstance(raw_payload, str) else {}
        except Exception:
            payload = {}
        provider_id = str(payload.get("provider_id", "")).strip()

        def _worker():
            try:
                from ..agent_bridge import get_agent_bridge

                bridge = get_agent_bridge()
                result = bridge.probe_provider(provider_id)
                self._send_agent_json(
                    OSCAddresses.AGENT_PROVIDERS_RESPONSE,
                    {"providers": bridge.list_providers(), "modules": bridge.list_modules().get("modules", [])},
                )
                self._send_agent_json(OSCAddresses.AGENT_PROVIDER_PROBE_RESPONSE, result)
            except Exception as e:
                self._send_agent_json(
                    OSCAddresses.AGENT_PROVIDER_PROBE_RESPONSE,
                    {
                        "provider_id": provider_id,
                        "driver_kind": "unknown",
                        "available": False,
                        "auth_status": "error",
                        "status_detail": str(e),
                        "model_id": "",
                        "auth_methods": [],
                        "latency_ms": 0,
                    },
                )

        threading.Thread(target=_worker, name="AgentProviderProbe", daemon=True).start()

    def _handle_agent_provider_login(self, address: str, *args):
        """Run ACP authenticate RPC or launch a non-blocking terminal login window."""
        raw_payload = args[0] if args else "{}"
        try:
            payload = json.loads(raw_payload) if isinstance(raw_payload, str) else {}
        except Exception:
            payload = {}
        provider_id = str(payload.get("provider_id", "")).strip()
        method_id = str(payload.get("method_id", "")).strip()

        def _worker():
            try:
                from ..agent_bridge import get_agent_bridge

                bridge = get_agent_bridge()
                result = bridge.login_provider(provider_id, method_id=method_id)
                self._send_agent_json(OSCAddresses.AGENT_PROVIDER_LOGIN_RESPONSE, result)
                if result.get("status") == "authenticated":
                    self._send_agent_json(OSCAddresses.AGENT_SETTINGS_RESPONSE, bridge.get_settings())
                    self._send_agent_json(
                        OSCAddresses.AGENT_PROVIDERS_RESPONSE,
                        {"providers": bridge.list_providers(), "modules": bridge.list_modules().get("modules", [])},
                    )
            except Exception as e:
                self._send_agent_json(
                    OSCAddresses.AGENT_PROVIDER_LOGIN_RESPONSE,
                    {
                        "provider_id": provider_id,
                        "method_id": method_id,
                        "status": "error",
                        "message": str(e),
                    },
                )

        threading.Thread(target=_worker, name="AgentProviderLogin", daemon=True).start()

    def _handle_agent_provider_key_set(self, address: str, *args):
        """Store a BYOK API key securely in OS Credential Manager (never persisted in JSON or echoed)."""
        raw_payload = args[0] if args else "{}"
        try:
            payload = json.loads(raw_payload) if isinstance(raw_payload, str) else {}
        except Exception:
            payload = {}
        provider_id = str(payload.get("provider_id", "")).strip()
        api_key = str(payload.get("api_key", "")).strip()
        try:
            from ..agent_bridge import get_agent_bridge

            bridge = get_agent_bridge()
            bridge.set_provider_api_key(provider_id, api_key)
            self._send_agent_json(OSCAddresses.AGENT_SETTINGS_RESPONSE, bridge.get_settings())
            self._send_agent_json(
                OSCAddresses.AGENT_PROVIDERS_RESPONSE,
                {"providers": bridge.list_providers(), "modules": bridge.list_modules().get("modules", [])},
            )
        except Exception as e:
            self._send_agent_json(OSCAddresses.AGENT_SETTINGS_RESPONSE, {"error": str(e)})

    def _handle_agent_provider_key_delete(self, address: str, *args):
        """Delete a BYOK API key from OS Credential Manager and refresh settings & providers."""
        raw_payload = args[0] if args else "{}"
        try:
            payload = json.loads(raw_payload) if isinstance(raw_payload, str) else {}
        except Exception:
            payload = {}
        provider_id = str(payload.get("provider_id", "")).strip()
        try:
            from ..agent_bridge import get_agent_bridge

            bridge = get_agent_bridge()
            bridge.delete_provider_api_key(provider_id)
            self._send_agent_json(OSCAddresses.AGENT_SETTINGS_RESPONSE, bridge.get_settings())
            self._send_agent_json(
                OSCAddresses.AGENT_PROVIDERS_RESPONSE,
                {"providers": bridge.list_providers(), "modules": bridge.list_modules().get("modules", [])},
            )
        except Exception as e:
            self._send_agent_json(OSCAddresses.AGENT_SETTINGS_RESPONSE, {"error": str(e)})

    def _handle_agent_registry_get(self, address: str, *args):
        """Return the Zed-style ACP CLI & BYOK provider registry catalog."""
        try:
            from ..agent_bridge import get_agent_bridge

            bridge = get_agent_bridge()
            self._send_agent_json(OSCAddresses.AGENT_REGISTRY_RESPONSE, bridge.get_provider_registry())
        except Exception as e:
            self._send_agent_json(
                OSCAddresses.AGENT_REGISTRY_RESPONSE,
                {"schema_version": 1, "entries": [], "error": str(e)},
            )

    def _handle_agent_browser_info(self, address: str, *args):
        """Return local Studio Docs & isolated COOP/COEP Sandbox origin info."""
        try:
            browser_host = self._ensure_browser_host()
            info = browser_host.get_browser_info()
            self._send_agent_json(OSCAddresses.AGENT_BROWSER_INFO_RESPONSE, info)
        except Exception as e:
            self._send_agent_json(
                OSCAddresses.AGENT_BROWSER_INFO_RESPONSE,
                {
                    "schema_version": SCHEMA_VERSION,
                    "docs_url": "",
                    "sandbox_url": "",
                    "sandbox_origin": "",
                    "sandbox_dir": "",
                    "unkernel_installed": False,
                    "coop_coep_enabled": False,
                    "bookmarks": [],
                    "error": str(e),
                },
            )
    
    # =========================================================================
    # Utilities
    # =========================================================================
    
    def _ensure_file_log_handler_locked(self) -> Optional[RotatingFileHandler]:
        """Lazily open a bounded UTF-8 RotatingFileHandler for ``self.config.log_file``."""
        raw_log_file = str(self.config.log_file or "").strip()
        if not raw_log_file:
            if self._file_log_handler is not None:
                try:
                    self._file_log_handler.close()
                except Exception:
                    pass
                self._file_log_handler = None
                self._file_log_path = None
            return None

        target_path = Path(raw_log_file)
        if self._file_log_handler is not None and self._file_log_path == target_path:
            return self._file_log_handler

        if self._file_log_handler is not None:
            try:
                self._file_log_handler.close()
            except Exception:
                pass
            self._file_log_handler = None
            self._file_log_path = None

        target_path.parent.mkdir(parents=True, exist_ok=True)
        max_bytes = max(64, int(getattr(self.config, "log_max_bytes", 5 * 1024 * 1024) or (5 * 1024 * 1024)))
        backup_count = max(0, int(getattr(self.config, "log_backup_count", 3)))
        handler = RotatingFileHandler(
            str(target_path),
            mode="a",
            maxBytes=max_bytes,
            backupCount=backup_count,
            encoding="utf-8",
            delay=False,
        )
        handler.terminator = ""
        handler.setFormatter(logging.Formatter("%(message)s"))
        self._file_log_handler = handler
        self._file_log_path = target_path
        return handler

    def close_log_handler(self) -> None:
        """Flush and close the active rotating file log handler, if any."""
        with self._log_lock:
            handler = self._file_log_handler
            self._file_log_handler = None
            self._file_log_path = None
            if handler is not None:
                try:
                    handler.flush()
                    handler.close()
                except Exception:
                    pass

    def _log(self, message: str, end: str = "\n"):
        """Log a message if verbose mode is enabled or it's important."""
        # Always log important messages (errors, status changes)
        important = any(c in message for c in ("✅", "❌", "⚠️", "🎵", "📥"))
        
        if self.config.verbose or important:
            print(message, end=end, flush=True)

        # Always write to a bounded rotating log file if configured (helps when embedded in a GUI app).
        if self.config.log_file:
            try:
                text = f"{message}{end if end != '' else ''}"
                with self._log_lock:
                    handler = self._ensure_file_log_handler_locked()
                    if handler is not None:
                        record = logging.LogRecord(
                            name="apollo.osc_server",
                            level=logging.INFO,
                            pathname=__file__,
                            lineno=0,
                            msg=text,
                            args=(),
                            exc_info=None,
                        )
                        handler.emit(record)
            except Exception:
                pass
    
    def _signal_handler(self, signum, frame):
        """Handle shutdown signals."""
        # Only handle if we're actually running
        if not self._running:
            return
        
        signal_name = signal.Signals(signum).name if hasattr(signal, 'Signals') else str(signum)
        self._log(f"\n📛 Received signal: {signal_name}")
        self.stop()
        sys.exit(0)


def run_server(
    recv_port: int = 9000,
    send_port: int = 9001,
    host: str = "127.0.0.1",
    verbose: bool = False,
    **kwargs
):
    """
    Convenience function to start the OSC server.
    
    Args:
        recv_port: Port to receive messages (default 9000)
        send_port: Port to send messages (default 9001)
        host: Host address (default localhost)
        verbose: Enable verbose logging
        **kwargs: Additional config options
    
    Example:
        ```python
        from multimodal_gen.server import run_server
        run_server(verbose=True)  # Blocking
        ```
    """
    config = ServerConfig(
        recv_port=recv_port,
        send_port=send_port,
        host=host,
        verbose=verbose,
        **kwargs
    )
    
    server = MusicGenOSCServer(config)
    server.start()
