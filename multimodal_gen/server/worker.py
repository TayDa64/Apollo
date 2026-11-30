"""
Background Worker Module

Handles non-blocking execution of music generation tasks.
Uses ThreadPoolExecutor for concurrent task management with
proper cancellation and progress reporting.
"""

from __future__ import annotations

import threading
import traceback
import uuid
import json
import re
from concurrent.futures import ThreadPoolExecutor, Future
from dataclasses import dataclass, field
from datetime import datetime
from enum import Enum
from pathlib import Path
from typing import Any, Callable, Dict, List, Optional

from .config import GenerationStep, ErrorCode, SCHEMA_VERSION
from .neural_planner import ApolloNeuralPlanner, normalize_neural_planner_mode


class TaskStatus(Enum):
    """Status of a generation task."""
    PENDING = "pending"
    RUNNING = "running"
    COMPLETED = "completed"
    FAILED = "failed"
    CANCELLED = "cancelled"


@dataclass
class GenerationRequest:
    """
    Encapsulates all parameters for a generation request.
    
    Attributes:
        request_id: Unique identifier for request/response correlation
        schema_version: Protocol version for compatibility checking
        prompt: Natural language music description
        genre: Genre ID override (e.g., "g_funk", "trap", "lofi")
        bpm: BPM override (0 = auto-detect from prompt)
        key: Key override (empty = auto-detect)
        output_dir: Directory for generated files
        instruments: List of instrument library paths
        soundfont: Path to soundfont file
        render_audio: Whether to render WAV
        export_stems: Whether to export stems
        export_mpc: Whether to export MPC project
        reference_url: Optional reference track URL
        reference_bpm: Pre-analyzed BPM from reference (from JUCE frontend)
        reference_key: Pre-analyzed key from reference (from JUCE frontend)
        reference_genre: Pre-analyzed genre from reference (from JUCE frontend)
        template: Optional template file path
        verbose: Enable verbose output
        num_takes: Number of takes to generate per track (1 = no takes)
        take_variation: Variation axis for takes ("rhythm", "pitch", "timing", etc.)
    """
    prompt: str
    request_id: str = ""  # UUID for request/response correlation
    schema_version: int = 1  # Protocol version
    genre: str = ""  # Genre ID from UI (e.g., "g_funk", "trap_soul")
    bpm: int = 0
    key: str = ""
    mode: str = ""  # "major" or "minor"
    duration_bars: int = 8
    duration_seconds: Optional[float] = None  # Optional explicit duration in seconds (Slice 5B)
    explicit_duration: bool = False  # True when user explicitly set duration_bars / duration_seconds
    output_dir: str = ""
    instruments: List[str] = field(default_factory=list)
    soundfont: str = ""
    render_audio: bool = True
    export_stems: bool = False
    export_mpc: bool = False
    reference_url: str = ""
    reference_bpm: int = 0      # Pre-analyzed BPM from JUCE frontend (0 = not provided)
    reference_key: str = ""     # Pre-analyzed key from JUCE frontend (empty = not provided)
    reference_genre: str = ""   # Pre-analyzed genre from JUCE frontend (empty = not provided)
    template: str = ""
    verbose: bool = False
    # Take generation
    num_takes: int = 1          # Number of takes per track (1 = no variations)
    take_variation: str = ""    # Variation axis: "rhythm", "pitch", "timing", "combined"
    options: Dict[str, Any] = field(default_factory=dict)  # Additional options
    score_plan: Optional[Dict[str, Any]] = None  # Optional score plan override
    
    def to_dict(self) -> Dict[str, Any]:
        """Convert to dictionary for logging/serialization."""
        return {
            "request_id": self.request_id,
            "schema_version": self.schema_version,
            "prompt": self.prompt,
            "genre": self.genre,
            "bpm": self.bpm,
            "key": self.key,
            "mode": self.mode,
            "duration_bars": self.duration_bars,
            "duration_seconds": self.duration_seconds,
            "explicit_duration": self.explicit_duration,
            "output_dir": self.output_dir,
            "instruments": self.instruments,
            "render_audio": self.render_audio,
            "export_stems": self.export_stems,
            "export_mpc": self.export_mpc,
            "reference_url": self.reference_url,
            "reference_bpm": self.reference_bpm,
            "reference_key": self.reference_key,
            "reference_genre": self.reference_genre,
            "num_takes": self.num_takes,
            "take_variation": self.take_variation,
            "score_plan": self.score_plan,
        }


@dataclass
class GenerationResult:
    """
    Result of a completed generation task.
    
    Attributes:
        task_id: Unique identifier for the task (internal)
        request_id: Unique identifier for request/response correlation (from client)
        success: Whether generation succeeded
        midi_path: Path to generated MIDI file
        audio_path: Path to rendered audio (if applicable)
        stems_path: Path to stems directory (if applicable)
        mpc_path: Path to MPC project (if applicable)
        metadata: Generation metadata (bpm, key, genre, etc.)
        error_code: Error code if failed
        error_message: Error description if failed
        duration: Time taken for generation (seconds)
        takes: List of generated take lanes (for multi-take generation)
    """
    task_id: str
    success: bool
    request_id: str = ""  # For request/response correlation
    midi_path: str = ""
    audio_path: str = ""
    stems_path: str = ""
    mpc_path: str = ""
    metadata: Dict[str, Any] = field(default_factory=dict)
    error_code: int = 0
    error_message: str = ""
    duration: float = 0.0
    samples_generated: int = 0
    instruments_used: List[Dict[str, Any]] = field(default_factory=list)
    instrument_patches: List[Dict[str, Any]] = field(default_factory=list)
    render_report_path: str = ""
    renderer_path: str = ""
    pipeline_stages: Dict[str, Any] = field(default_factory=dict)
    track_programs: List[Dict[str, Any]] = field(default_factory=list)
    takes: List[Dict[str, Any]] = field(default_factory=list)  # Take lanes from TakeGenerator
    
    def to_dict(self) -> Dict[str, Any]:
        """Convert to dictionary for OSC transmission."""
        return {
            "schema_version": SCHEMA_VERSION,
            "task_id": self.task_id,
            "request_id": self.request_id,
            "success": self.success,
            "midi_path": self.midi_path,
            "audio_path": self.audio_path,
            "stems_path": self.stems_path,
            "mpc_path": self.mpc_path,
            "metadata": self.metadata,
            "error_code": self.error_code,
            "error_message": self.error_message,
            "duration": self.duration,
            "samples_generated": self.samples_generated,
            "instruments_used": self.instruments_used,
            "instrument_patches": self.instrument_patches,
            "render_report_path": self.render_report_path,
            "renderer_path": self.renderer_path,
            "pipeline_stages": self.pipeline_stages,
            "track_programs": self.track_programs,
            "takes": self.takes,
        }


# Type alias for progress callback
ProgressCallback = Callable[[str, float, str], None]


_LEADING_SOURCE_PREFIX_RE = re.compile(r"^(?:rnb|inst)[\-_\s]+", re.IGNORECASE)


def instrument_display_name(name: Any) -> str:
    """Return a UI label with only leading source-pack prefixes removed.

    The original instrument name remains authoritative for identity, matching,
    filenames, paths, caches, and audio loading.  This helper is deliberately
    conservative: it strips repeated leading ``RnB``/``Inst`` prefixes only
    when they are followed by a separator, and leaves musical category words
    such as Guitar/Pad/Bass intact.
    """
    display_name = "" if name is None else str(name)
    previous = None
    while display_name and display_name != previous:
        previous = display_name
        display_name = _LEADING_SOURCE_PREFIX_RE.sub("", display_name, count=1)
    return display_name


def extract_render_report_result_diagnostics(results: Dict[str, Any]) -> Dict[str, Any]:
    """Extract compact completion diagnostics from a render report path.

    The render report is authoritative for renderer/source/mastering facts, but
    clients may not be able to read the sidecar file.  This keeps the completion
    payload additive and small while gracefully falling back to empty values if
    the report is absent, missing, or unreadable.
    """
    empty = {"renderer_path": "", "pipeline_stages": {}, "track_programs": []}
    if not isinstance(results, dict):
        return empty

    report_path = results.get("render_report")
    if not report_path:
        return empty

    try:
        report_file = Path(str(report_path))
        if not report_file.exists() or not report_file.is_file():
            return empty
        report = json.loads(report_file.read_text(encoding="utf-8"))
    except Exception:
        return empty

    if not isinstance(report, dict):
        return empty

    diagnostics: Dict[str, Any] = {
        "renderer_path": str(report.get("renderer_path") or ""),
        "pipeline_stages": report.get("pipeline_stages") if isinstance(report.get("pipeline_stages"), dict) else {},
        "track_programs": [],
    }

    statuses = report.get("track_realization_statuses")
    if isinstance(statuses, list):
        compact_statuses: List[Dict[str, Any]] = []
        keep_fields = (
            "track_name",
            "renderer_path",
            "source_quality",
            "gm_program_names",
            "effective_programs",
            "patch_family",
        )
        for status in statuses:
            if not isinstance(status, dict):
                continue
            compact = {
                key: status.get(key)
                for key in keep_fields
                if status.get(key) not in (None, "", [])
            }
            if compact:
                compact_statuses.append(compact)
        diagnostics["track_programs"] = compact_statuses

    return diagnostics


def run_post_render_audio_audit(
    audio_path: str,
    target_genre: str = "",
) -> Optional[Dict[str, Any]]:
    """Run Tier-B ``OutputAnalyzer`` GenrePack mix-target check on a rendered WAV.

    Returns a compact additive metadata dictionary suitable for ``SCHEMA_VERSION = 1``
    OSC/JSON-RPC payloads, or ``None`` if the audio file is absent or analysis
    is unavailable. Never raises so post-render auditing cannot break generation.
    """
    raw_path = str(audio_path or "").strip()
    if not raw_path:
        return None
    try:
        audio_file = Path(raw_path)
        if not audio_file.exists() or not audio_file.is_file():
            return None
        from ..output_analyzer import OutputAnalyzer

        genre_arg = str(target_genre or "").strip() or "pop"
        report = OutputAnalyzer().analyze(str(audio_file), target_genre=genre_arg)
        if report.analysis_error:
            return {
                "passed": bool(report.passed),
                "target_genre": report.target_genre,
                "analysis_error": report.analysis_error,
            }

        mix_audit = report.genre_pack_mix_audit if isinstance(report.genre_pack_mix_audit, dict) else None
        compact: Dict[str, Any] = {
            "passed": bool(report.passed),
            "target_genre": report.target_genre,
            "genre_match_score": round(float(report.genre_match_score), 4),
            "issue_count": len(report.issues),
            "correction_count": len(report.corrections),
        }
        if mix_audit is not None:
            compact["genre_pack_id"] = mix_audit.get("genre_pack_id")
            compact["mix_audit_passed"] = bool(mix_audit.get("passed", False))
            compact["mix_audit_score"] = round(float(mix_audit.get("score", 0.0)), 4)
            if mix_audit.get("production_preset"):
                compact["production_preset"] = mix_audit.get("production_preset")
        if report.spectral is not None:
            spec_compact: Dict[str, Any] = {
                "centroid_hz": round(float(report.spectral.centroid_hz), 1),
                "sub_bass_energy_ratio": round(float(report.spectral.sub_bass_energy_ratio), 4),
                "dynamic_range_db": round(float(report.spectral.dynamic_range_db), 1),
            }
            if report.spectral.integrated_lufs is not None:
                spec_compact["integrated_lufs"] = round(float(report.spectral.integrated_lufs), 2)
            if report.spectral.silence_ratio is not None:
                spec_compact["silence_ratio"] = round(float(report.spectral.silence_ratio), 4)
            compact["spectral"] = spec_compact

        combined_issues: List[Dict[str, Any]] = [
            {
                "severity": i.severity,
                "category": i.category,
                "metric_name": i.metric_name,
                "message": i.message,
            }
            for i in report.issues[:6]
        ]
        if mix_audit is not None:
            seen_msgs = {item["message"] for item in combined_issues}
            for mi in mix_audit.get("issues") or []:
                if len(combined_issues) >= 6:
                    break
                if isinstance(mi, dict) and mi.get("message") not in seen_msgs:
                    combined_issues.append(
                        {
                            "severity": mi.get("severity", "warning"),
                            "category": mi.get("category", "mix"),
                            "metric_name": mi.get("metric_name", ""),
                            "message": mi.get("message", ""),
                        }
                    )
                    seen_msgs.add(str(mi.get("message", "")))
        if combined_issues:
            compact["issues"] = combined_issues
        return compact
    except Exception:
        return None


def resolve_effective_duration_bars(
    request: GenerationRequest,
    *,
    bpm_override: Optional[int] = None,
    genre_override: Optional[str] = None,
    for_neural_planner: bool = False,
) -> Optional[int]:
    """Resolve effective bar count honoring prompt duration & explicit overrides (Finding #2).

    Precedence:
    1. Explicit ``request.duration_seconds`` (or ``options["duration_seconds"]``) -> BPM/meter bar math.
    2. Explicit ``explicit_duration`` / ``options["duration_override_explicit"]`` with valid ``duration_bars``.
    3. Explicit prompt duration or bar count (``ParsedPrompt.has_explicit_duration``) — NEVER clobbered
       by the default UI widget ``duration_bars=8`` when ``explicit_duration`` is False.
    4. Non-auto ``duration_bars`` (``> 0``) when prompt has no explicit duration; for neural planning,
       a default untouched ``8`` returns ``None`` so the neural planner preserves its multi-section length.
    """
    from ..prompt_parser import PromptParser, compute_bars_for_duration, extract_time_signature
    from ..utils import GENRE_DEFAULTS, normalize_genre

    options = request.options if isinstance(request.options, dict) else {}

    def _to_bool(v: Any) -> bool:
        if isinstance(v, bool):
            return v
        if isinstance(v, (int, float)):
            return bool(v)
        if isinstance(v, str):
            return v.strip().lower() in {"1", "true", "yes", "on"}
        return False

    def _to_float(v: Any) -> Optional[float]:
        if v is None or isinstance(v, bool):
            return None
        try:
            f = float(v)
            return f if f > 0 else None
        except (TypeError, ValueError):
            return None

    def _to_bars(v: Any) -> Optional[int]:
        if v is None or isinstance(v, bool):
            return None
        if isinstance(v, str) and v.strip().lower() in {"", "auto", "none", "prompt"}:
            return None
        try:
            b = int(v)
            return b if b > 0 else None
        except (TypeError, ValueError):
            return None

    parsed = PromptParser().parse(request.prompt) if request.prompt else None

    # Resolve effective BPM for bar math
    eff_bpm = float(bpm_override) if (bpm_override and int(bpm_override) > 0) else 0.0
    if eff_bpm <= 0.0 and request.bpm and int(request.bpm) > 0:
        eff_bpm = float(request.bpm)
    if eff_bpm <= 0.0 and request.reference_bpm and int(request.reference_bpm) > 0:
        eff_bpm = float(request.reference_bpm)
    if eff_bpm <= 0.0 and parsed is not None:
        eff_bpm = float(parsed.bpm)
    if eff_bpm <= 0.0:
        eff_bpm = 120.0

    # Resolve effective time signature
    eff_time_sig = (4, 4)
    raw_ts = options.get("time_signature")
    if isinstance(raw_ts, (list, tuple)) and len(raw_ts) == 2:
        try:
            ts_n, ts_d = int(raw_ts[0]), int(raw_ts[1])
            if ts_n > 0 and ts_d > 0:
                eff_time_sig = (ts_n, ts_d)
        except (TypeError, ValueError):
            eff_time_sig = (4, 4)
    else:
        prompt_ts = extract_time_signature(request.prompt) if request.prompt else None
        if prompt_ts is not None:
            eff_time_sig = prompt_ts
        elif genre_override:
            g_norm = normalize_genre(genre_override)
            eff_time_sig = GENRE_DEFAULTS.get(g_norm, {}).get(
                "time_signature",
                parsed.time_signature if parsed is not None else (4, 4),
            )
        elif parsed is not None and parsed.time_signature:
            eff_time_sig = parsed.time_signature

    # Extract duration_seconds & explicit override flag from top-level or options
    req_duration_sec = _to_float(request.duration_seconds)
    if req_duration_sec is None:
        req_duration_sec = _to_float(options.get("duration_seconds"))

    explicit_override = (
        bool(request.explicit_duration)
        or _to_bool(options.get("explicit_duration"))
        or _to_bool(options.get("duration_override_explicit"))
    )

    if "duration_bars" in options:
        req_bars = _to_bars(options.get("duration_bars"))
    elif "bars" in options:
        req_bars = _to_bars(options.get("bars"))
    else:
        req_bars = _to_bars(request.duration_bars)

    # 1. Explicit duration_seconds takes top precedence
    if req_duration_sec is not None:
        return compute_bars_for_duration(
            req_duration_sec,
            eff_bpm,
            eff_time_sig,
            phrase_unit_bars=4,
            min_bars=4,
            max_bars=256,
        )

    # 2. Explicit user bar-count override
    if explicit_override and req_bars is not None:
        return max(4, min(256, req_bars))

    # 3. Explicit prompt duration or explicit bar count (NEVER clobbered by default 8 bars!)
    if parsed is not None and parsed.has_explicit_duration:
        if parsed.duration_source == "prompt_duration" and parsed.target_duration_seconds:
            return compute_bars_for_duration(
                float(parsed.target_duration_seconds),
                eff_bpm,
                eff_time_sig,
                phrase_unit_bars=4,
                min_bars=4,
                max_bars=256,
            )
        if parsed.target_bars and int(parsed.target_bars) > 0:
            return max(4, min(256, int(parsed.target_bars)))

    # 4. Fallback when prompt has no explicit duration
    if req_bars is None:
        return None
    if for_neural_planner:
        if ("duration_bars" in options or "bars" in options) or req_bars != 8:
            return max(4, min(256, req_bars))
        return None
    return req_bars


def build_run_generation_kwargs(
    request: GenerationRequest,
    output_dir: str,
    progress_callback: ProgressCallback,
) -> Dict[str, Any]:
    """Build kwargs for main.run_generation from a GenerationRequest.

    Keeps server/protocol option mapping isolated and unit-testable.
    
    Note: If reference_bpm and reference_key are provided (from JUCE pre-analysis),
    they are used as bpm_override and key_override respectively. This allows
    main.run_generation() to skip the expensive YouTube re-download and use
    the pre-analyzed values directly.
    """

    options = request.options if isinstance(request.options, dict) else {}

    def _opt(key: str, default: Any = None) -> Any:
        return options.get(key, default)

    def _as_int(v: Any) -> Optional[int]:
        try:
            if v is None:
                return None
            return int(v)
        except Exception:
            return None

    def _as_float(v: Any) -> Optional[float]:
        try:
            if v is None:
                return None
            return float(v)
        except Exception:
            return None

    def _as_str(v: Any) -> Optional[str]:
        try:
            if v is None:
                return None
            return str(v)
        except Exception:
            return None

    def _as_bool(v: Any) -> Optional[bool]:
        if v is None:
            return None
        if isinstance(v, bool):
            return v
        if isinstance(v, (int, float)):
            return bool(v)
        if isinstance(v, str):
            lowered = v.strip().lower()
            if lowered in {"1", "true", "yes", "on"}:
                return True
            if lowered in {"0", "false", "no", "off"}:
                return False
        return None

    def _key_with_mode_suffix(key: Any, mode: Any = "") -> Optional[str]:
        """Return the compact key string expected by ``main.run_generation``.

        ``run_generation`` receives a single key override where minor keys are
        represented with an ``m`` suffix (for example, ``Em``).  Frontend
        transports, however, can send the root key and mode as separate fields
        (``key=E``, ``mode=minor``).  Preserve already-compact keys while
        honoring the explicit mode when it is present.
        """
        key_text = _as_str(key)
        if not key_text:
            return None

        key_text = key_text.strip()
        if not key_text:
            return None

        lowered_key = key_text.lower()
        if lowered_key.endswith(" minor"):
            return f"{key_text[:-6].strip()}m"
        if lowered_key.endswith(" major"):
            return key_text[:-6].strip()

        mode_text = (_as_str(mode) or "").strip().lower()
        if mode_text in {"minor", "min", "m"}:
            return key_text if key_text.lower().endswith("m") else f"{key_text}m"
        if mode_text in {"major", "maj"}:
            return key_text[:-1] if key_text.lower().endswith("m") else key_text
        return key_text

    seed_opt = _as_int(_opt("seed"))
    if seed_opt is None and request.score_plan:
        try:
            from ..score_plan_adapter import extract_seed
            seed_opt = extract_seed(request.score_plan)
        except Exception:
            seed_opt = None
    # Ensure unique seed if not provided - critical for take variation between requests
    if seed_opt is None:
        import time
        seed_opt = int(time.time() * 1000) % (2**31)
    
    preset_opt = _as_str(_opt("preset"))
    style_preset_opt = _as_str(_opt("style_preset"))
    production_preset_opt = _as_str(_opt("production_preset"))
    tension_arc_shape_opt = _as_str(_opt("tension_arc_shape"))
    tension_intensity_opt = _as_float(_opt("tension_intensity"))
    motif_mode_opt = _as_str(_opt("motif_mode"))
    num_motifs_opt = _as_int(_opt("num_motifs"))
    orchestral_stage_preset_opt = _as_str(_opt("orchestral_stage_preset"))
    if orchestral_stage_preset_opt:
        orchestral_stage_preset_opt = orchestral_stage_preset_opt.strip().lower()
        if orchestral_stage_preset_opt not in {"chamber", "concert", "epic"}:
            orchestral_stage_preset_opt = None
    use_agents_opt = _as_bool(_opt("use_agents")) if "use_agents" in options else None

    # TASK 3: Determine BPM override - if user's prompt explicitly names a BPM (e.g. "96 bpm"),
    # respect it unless an explicit options["bpm"] override was set; otherwise fall back to request.bpm / reference_bpm.
    prompt_explicit_bpm = None
    if request.prompt:
        import re as _re
        _bpm_match = _re.search(r"\b(\d{2,3})\s*bpm\b", str(request.prompt), flags=_re.IGNORECASE)
        if _bpm_match:
            _candidate_bpm = int(_bpm_match.group(1))
            if 40 <= _candidate_bpm <= 240:
                prompt_explicit_bpm = _candidate_bpm

    explicit_bpm_opt = _as_int(_opt("bpm"))
    bpm_override = None
    if explicit_bpm_opt and 40 <= explicit_bpm_opt <= 240:
        bpm_override = explicit_bpm_opt
    elif prompt_explicit_bpm is not None:
        bpm_override = prompt_explicit_bpm
    elif request.bpm and request.bpm > 0:
        bpm_override = request.bpm
    elif request.reference_bpm and request.reference_bpm > 0:
        # Use pre-analyzed BPM from JUCE frontend (avoids re-downloading YouTube)
        bpm_override = request.reference_bpm
    
    # TASK 3: Determine key override - prefer explicit request.key, then pre-analyzed reference_key
    key_override = None
    if request.key:
        key_override = _key_with_mode_suffix(request.key, request.mode)
    elif request.reference_key:
        # Use pre-analyzed key from JUCE frontend (avoids re-downloading YouTube)
        key_override = _key_with_mode_suffix(request.reference_key)
    
    # TASK 3: Determine genre override - prefer explicit request.genre, then pre-analyzed reference_genre
    # Treat "auto" from JUCE as no override so prompt parsing can infer the genre.
    genre_override = None
    if request.genre:
        genre_candidate = str(request.genre).strip()
        if genre_candidate and genre_candidate.lower() not in ("auto", "auto-detect", "auto_detect", "auto (from prompt)", "auto_from_prompt"):
            genre_override = genre_candidate
    if genre_override is None and request.reference_genre:
        # Use pre-analyzed genre from JUCE frontend
        genre_override = request.reference_genre

    effective_duration_bars = resolve_effective_duration_bars(
        request,
        bpm_override=bpm_override,
        genre_override=genre_override,
        for_neural_planner=False,
    )

    kwargs = {
        "prompt": request.prompt,
        "output_dir": output_dir,
        "genre_override": genre_override,
        "bpm_override": bpm_override,
        "key_override": key_override,
        "reference_url": request.reference_url if request.reference_url else None,
        "export_mpc": request.export_mpc,
        "export_stems": request.export_stems,
        "soundfont_path": request.soundfont if request.soundfont else None,
        "template_path": request.template if request.template else None,
        "instruments_paths": request.instruments if request.instruments else None,
        "verbose": request.verbose,
        "progress_callback": progress_callback,
        "seed": seed_opt,
        "takes": request.num_takes if request.num_takes and request.num_takes > 1 else 0,
        "preset": preset_opt,
        "style_preset": style_preset_opt,
        "production_preset": production_preset_opt,
        "duration_bars": effective_duration_bars,
        "tension_arc_shape": tension_arc_shape_opt,
        "tension_intensity": tension_intensity_opt,
        "motif_mode": motif_mode_opt,
        "num_motifs": num_motifs_opt,
        "orchestral_stage_preset": orchestral_stage_preset_opt,
        "score_plan": request.score_plan,
    }

    if "use_agents" in options:
        kwargs["use_agents"] = use_agents_opt

    return kwargs


@dataclass
class Task:
    """
    Internal representation of a queued/running task.
    """
    id: str
    request: GenerationRequest
    request_id: str = ""  # Client-provided request_id for correlation
    status: TaskStatus = TaskStatus.PENDING
    future: Optional[Future] = None
    created_at: datetime = field(default_factory=datetime.now)
    started_at: Optional[datetime] = None
    completed_at: Optional[datetime] = None
    result: Optional[GenerationResult] = None
    cancel_requested: bool = False


class GenerationWorker:
    """
    Background worker for non-blocking music generation.
    
    Manages a thread pool for executing generation tasks,
    with support for cancellation, progress reporting, and
    task queuing.
    
    Example:
        ```python
        def on_progress(step, percent, message):
            print(f"{step}: {percent*100:.0f}% - {message}")
        
        def on_complete(result):
            print(f"Done! MIDI at: {result.midi_path}")
        
        worker = GenerationWorker(
            progress_callback=on_progress,
            completion_callback=on_complete,
        )
        
        request = GenerationRequest(prompt="G-Funk beat")
        task_id = worker.submit(request)
        
        # Later: cancel if needed
        worker.cancel(task_id)
        ```
    """
    
    def __init__(
        self,
        max_workers: int = 1,
        progress_callback: Optional[ProgressCallback] = None,
        completion_callback: Optional[Callable[[GenerationResult], None]] = None,
        error_callback: Optional[Callable[[int, str], None]] = None,
        neural_planner: Optional[ApolloNeuralPlanner] = None,
    ):
        """
        Initialize the generation worker.
        
        Args:
            max_workers: Maximum concurrent generations (default 1)
            progress_callback: Called with (step, percent, message)
            completion_callback: Called with GenerationResult on completion
            error_callback: Called with (error_code, message) on error
            neural_planner: Optional ApolloNeuralPlanner (auto-configured from env when omitted)
        """
        self.max_workers = max_workers
        self.progress_callback = progress_callback
        self.completion_callback = completion_callback
        self.error_callback = error_callback
        self._neural_planner: Optional[ApolloNeuralPlanner] = neural_planner
        
        self._executor = ThreadPoolExecutor(
            max_workers=max_workers,
            thread_name_prefix="MusicGen-"
        )
        self._tasks: Dict[str, Task] = {}
        self._lock = threading.Lock()
        self._current_task_id: Optional[str] = None
        self._shutdown_requested = False

    def _get_neural_planner(self) -> ApolloNeuralPlanner:
        with self._lock:
            if self._neural_planner is None:
                self._neural_planner = ApolloNeuralPlanner()
            return self._neural_planner

    def get_neural_planner_status(self) -> Dict[str, Any]:
        """Return honest availability status of the Apollo neural planner."""
        return self._get_neural_planner().probe()

    def _resolve_neural_score_plan(
        self,
        task: Task,
        progress_cb: ProgressCallback,
        seed: Optional[int] = None,
    ) -> tuple[Optional[Dict[str, Any]], Dict[str, Any]]:
        """Optionally plan a strict ``ScorePlanV1`` via Apollo Gemma 4 with graceful fallback."""
        if task.request.score_plan is not None:
            return task.request.score_plan, {
                "mode": "caller_supplied",
                "attempted": False,
                "used": False,
                "fallback_used": False,
                "transport": "caller_score_plan",
                "skip_reason": None,
                "error_message": None,
            }

        options = task.request.options if isinstance(task.request.options, dict) else {}
        if options.get("regeneration"):
            return None, {
                "mode": "off",
                "attempted": False,
                "used": False,
                "fallback_used": False,
                "transport": "disabled",
                "skip_reason": "regeneration_request",
                "error_message": None,
            }

        raw_mode = options.get("neural_planner")
        if raw_mode is None and "use_neural_planner" in options:
            raw_mode = options.get("use_neural_planner")
        mode_override = normalize_neural_planner_mode(raw_mode) if raw_mode is not None else None

        planner = self._get_neural_planner()
        # Preserve Gemma 4's multi-section bar count unless user/prompt requested an explicit duration
        resolved_bars = resolve_effective_duration_bars(
            task.request,
            bpm_override=int(task.request.bpm or task.request.reference_bpm or 0) or None,
            genre_override=(task.request.genre or task.request.reference_genre or None),
            for_neural_planner=True,
        )
        explicit_bars = int(resolved_bars) if (resolved_bars is not None and resolved_bars >= 4) else 0

        req_dur_sec = task.request.duration_seconds
        if req_dur_sec is None and options.get("duration_seconds") is not None:
            try:
                req_dur_sec = float(options.get("duration_seconds"))  # type: ignore[arg-type]
            except (TypeError, ValueError):
                req_dur_sec = None

        explicit_flag = bool(
            task.request.explicit_duration
            or options.get("explicit_duration")
            or options.get("duration_override_explicit")
        )

        outcome = planner.plan_score(
            request_id=task.request_id or task.id,
            prompt=task.request.prompt,
            genre=task.request.genre or task.request.reference_genre,
            bpm=int(task.request.bpm or task.request.reference_bpm or 0),
            key=task.request.key or task.request.reference_key,
            mode=task.request.mode,
            duration_bars=explicit_bars,
            duration_seconds=req_dur_sec,
            explicit_duration=explicit_flag,
            seed=seed,
            mode_override=mode_override,
            progress_callback=progress_cb,
        )
        return outcome.score_plan, outcome.diagnostics
    
    def submit(self, request: GenerationRequest) -> str:
        """
        Submit a generation request for background execution.
        
        Args:
            request: GenerationRequest with all parameters
            
        Returns:
            task_id: Unique identifier for tracking the task
            
        Raises:
            RuntimeError: If worker is shutting down
        """
        if self._shutdown_requested:
            raise RuntimeError("Worker is shutting down")
        
        task_id = str(uuid.uuid4())[:8]
        
        task = Task(
            id=task_id,
            request=request,
            request_id=request.request_id,  # Copy client's request_id for correlation
        )
        
        with self._lock:
            self._tasks[task_id] = task
        
        # Submit to thread pool
        future = self._executor.submit(self._execute_task, task)
        task.future = future
        
        return task_id
    
    def cancel(self, task_id: Optional[str] = None) -> bool:
        """
        Request cancellation of a task.
        
        Args:
            task_id: Task to cancel, or None for current task
            
        Returns:
            True if cancellation was requested, False if task not found
        """
        target_id = task_id or self._current_task_id
        
        if not target_id:
            return False
        
        with self._lock:
            task = self._tasks.get(target_id)
            if not task:
                return False
            
            task.cancel_requested = True
            
            # Try to cancel if not started
            if task.future and task.status == TaskStatus.PENDING:
                cancelled = task.future.cancel()
                if cancelled:
                    task.status = TaskStatus.CANCELLED
                    task.result = self._create_cancelled_result(
                        task.id,
                        task.request_id,
                        0.0,
                    )
                    task.completed_at = datetime.now()
                    return True
        
        return True
    
    def get_status(self, task_id: str) -> Optional[TaskStatus]:
        """Get the status of a task."""
        with self._lock:
            task = self._tasks.get(task_id)
            return task.status if task else None

    def get_result(self, task_id: str) -> Optional[GenerationResult]:
        """Get the final result of a task if available."""
        with self._lock:
            task = self._tasks.get(task_id)
            return task.result if task else None
    
    def is_busy(self) -> bool:
        """Check if worker is currently processing a task."""
        return self._current_task_id is not None
    
    def get_current_task_id(self) -> Optional[str]:
        """Get the ID of the currently running task."""
        return self._current_task_id
    
    def shutdown(self, wait: bool = True, timeout: float = 30.0):
        """
        Shutdown the worker gracefully.
        
        Args:
            wait: Wait for pending tasks to complete
            timeout: Maximum time to wait (seconds)
        """
        self._shutdown_requested = True
        
        # Cancel all pending tasks
        with self._lock:
            for task in self._tasks.values():
                if task.status in (TaskStatus.PENDING, TaskStatus.RUNNING):
                    task.cancel_requested = True
        
        self._executor.shutdown(wait=wait, cancel_futures=not wait)
        if self._neural_planner is not None:
            try:
                self._neural_planner.shutdown()
            except Exception:
                pass
    
    def _execute_task(self, task: Task) -> GenerationResult:
        """
        Execute a generation task (runs in thread pool).
        
        This is the main execution method that:
        1. Sets up progress reporting
        2. Calls the main generation function
        3. Handles errors and cancellation
        4. Reports results
        """
        import time
        start_time = time.time()
        
        task.status = TaskStatus.RUNNING
        task.started_at = datetime.now()
        self._current_task_id = task.id
        
        try:
            # Report initialization
            self._report_progress(
                GenerationStep.INITIALIZING,
                GenerationStep.PROGRESS_MAP[GenerationStep.INITIALIZING],
                "Starting generation..."
            )
            
            # Check for early cancellation
            if task.cancel_requested:
                result = self._create_cancelled_result(
                    task.id,
                    task.request_id,
                    time.time() - start_time,
                )
                task.status = TaskStatus.CANCELLED
                task.result = result
                return result
            
            # Import here to avoid circular imports
            from main import run_generation
            
            # Create progress callback that checks for cancellation
            def progress_with_cancel_check(step: str, percent: float, message: str):
                if task.cancel_requested:
                    raise InterruptedError("Generation cancelled by user")
                self._report_progress(step, percent, message)
            
            # Prepare arguments
            output_dir = task.request.output_dir or str(
                Path(__file__).parent.parent.parent / "output"
            )

            kwargs = build_run_generation_kwargs(
                request=task.request,
                output_dir=output_dir,
                progress_callback=progress_with_cancel_check,
            )

            # Phase C: Optionally plan ScorePlanV1 via local/remote Apollo Gemma 4
            # with automatic deterministic fallback if offline, disabled, or errored.
            resolved_plan, neural_diag = self._resolve_neural_score_plan(
                task,
                progress_with_cancel_check,
                seed=kwargs.get("seed"),
            )
            if resolved_plan is not None:
                kwargs["score_plan"] = resolved_plan
                # Prevent legacy Ethiopian agent overlay from duplicating SOT binder tracks
                if "use_agents" not in kwargs:
                    kwargs["use_agents"] = False

            # Check for cancellation after neural planning
            if task.cancel_requested:
                raise InterruptedError("Generation cancelled by user")

            # Execute true bar-range / track-scoped sectional regeneration when a
            # source MIDI arrangement exists; otherwise fall back to full generation.
            req_options = task.request.options if isinstance(task.request.options, dict) else {}
            source_midi = str(req_options.get("source_midi") or "").strip()
            if req_options.get("regeneration") and source_midi and Path(source_midi).is_file():
                from .section_regenerator import regenerate_section

                start_bar = int(req_options.get("start_bar", 0) or 0)
                end_bar = int(req_options.get("end_bar", start_bar + max(1, int(task.request.duration_bars or 4))) or (start_bar + 4))
                target_tracks = req_options.get("target_tracks") or []
                results = regenerate_section(
                    source_midi_path=source_midi,
                    start_bar=start_bar,
                    end_bar=end_bar,
                    output_dir=output_dir,
                    target_tracks=list(target_tracks) if isinstance(target_tracks, (list, tuple)) else [],
                    prompt=task.request.prompt,
                    genre=task.request.genre,
                    bpm=int(task.request.bpm or 0),
                    key=task.request.key,
                    mode=task.request.mode,
                    seed=kwargs.get("seed"),
                    soundfont_path=task.request.soundfont,
                    render_audio=bool(task.request.render_audio),
                    progress_callback=progress_with_cancel_check,
                )
            else:
                # Execute full generation
                results = run_generation(**kwargs)
            
            # Build result
            duration = time.time() - start_time
            render_diagnostics = extract_render_report_result_diagnostics(results)
            audio_audit = run_post_render_audio_audit(
                str(results.get("audio") or ""),
                str(results.get("genre") or task.request.genre or ""),
            )
            
            # Build takes list from the results dictionary for TakeLanePanel
            # Format: {track_name: [{take_id, midi_track_name, variation_type, seed, ...}, ...]}
            takes_data = []
            takes_dict = results.get("takes", {})
            if isinstance(takes_dict, dict):
                for track_name, take_list in takes_dict.items():
                    for take_info in take_list:
                        if isinstance(take_info, dict):
                            # Rich format with full take info
                            takes_data.append({
                                "track": track_name,
                                **take_info  # Include all take metadata
                            })
                        else:
                            # Legacy format (just track name string)
                            takes_data.append({
                                "take_id": "1",
                                "track": track_name,
                                "midi_track_name": str(take_info),
                                "variation_type": "timing",
                                "seed": 0,
                            })
            
            result_metadata: Dict[str, Any] = {
                "bpm": results.get("bpm"),
                "key": results.get("key"),
                "genre": results.get("genre"),
                "sections": results.get("sections", []),
                "orchestral_stage_preset": results.get("orchestral_stage_preset", ""),
                "orchestral_stage_preset_resolved": results.get("orchestral_stage_preset_resolved", ""),
                "neural_planner": neural_diag,
            }
            if isinstance(neural_diag, dict) and isinstance(neural_diag.get("verifier_diagnostic"), dict):
                result_metadata["verifier_diagnostic"] = neural_diag["verifier_diagnostic"]
            if audio_audit is not None:
                result_metadata["audio_audit"] = audio_audit

            result = GenerationResult(
                task_id=task.id,
                request_id=task.request_id,  # Include client's request_id for correlation
                success=True,
                midi_path=results.get("midi", ""),
                audio_path=results.get("audio", ""),
                stems_path=results.get("stems", ""),
                mpc_path=results.get("mpc", ""),
                metadata=result_metadata,
                samples_generated=len(results.get("samples", [])),
                instruments_used=results.get("instruments_used", []),
                instrument_patches=results.get("instrument_patches", []),
                render_report_path=results.get("render_report", ""),
                renderer_path=render_diagnostics["renderer_path"],
                pipeline_stages=render_diagnostics["pipeline_stages"],
                track_programs=render_diagnostics["track_programs"],
                duration=duration,
                takes=takes_data,
            )
            
            task.status = TaskStatus.COMPLETED
            task.result = result
            
            # Report completion
            self._report_progress(
                GenerationStep.COMPLETE,
                1.0,
                f"Generation complete in {duration:.1f}s"
            )
            
            if self.completion_callback:
                self.completion_callback(result)
            
            return result
            
        except InterruptedError:
            # Cancelled
            duration = time.time() - start_time
            result = self._create_cancelled_result(task.id, task.request_id, duration)
            task.status = TaskStatus.CANCELLED
            task.result = result
            
            if self.error_callback:
                self.error_callback(
                    ErrorCode.GENERATION_CANCELLED,
                    "Generation cancelled by user"
                )
            
            return result
            
        except Exception as e:
            # Error
            duration = time.time() - start_time
            error_msg = str(e)
            
            result = GenerationResult(
                task_id=task.id,
                request_id=task.request_id,  # Include client's request_id for correlation
                success=False,
                error_code=ErrorCode.GENERATION_FAILED,
                error_message=error_msg,
                duration=duration,
            )
            
            task.status = TaskStatus.FAILED
            task.result = result
            
            if self.error_callback:
                self.error_callback(ErrorCode.GENERATION_FAILED, error_msg)
            
            # Log full traceback
            traceback.print_exc()
            
            return result
            
        finally:
            task.completed_at = datetime.now()
            self._current_task_id = None
    
    def _report_progress(self, step: str, percent: float, message: str):
        """Report progress through callback if available."""
        if self.progress_callback:
            try:
                self.progress_callback(step, percent, message)
            except Exception:
                pass  # Don't let callback errors affect generation
    
    def _create_cancelled_result(self, task_id: str, request_id: str, duration: float) -> GenerationResult:
        """Create a result for a cancelled task."""
        return GenerationResult(
            task_id=task_id,
            request_id=request_id,  # Include client's request_id for correlation
            success=False,
            error_code=ErrorCode.GENERATION_CANCELLED,
            error_message="Generation cancelled by user",
            duration=duration,
        )


class InstrumentScanWorker:
    """
    Lightweight worker for scanning instrument directories.
    
    Separated from GenerationWorker to allow instrument scanning
    while a generation is in progress.
    """
    
    def __init__(
        self,
        completion_callback: Optional[Callable[[Dict[str, Any]], None]] = None,
        error_callback: Optional[Callable[[int, str], None]] = None,
        progress_callback: Optional[Callable[[str, float, str], None]] = None,
    ):
        self.completion_callback = completion_callback
        self.error_callback = error_callback
        self.progress_callback = progress_callback
        self._executor = ThreadPoolExecutor(max_workers=1, thread_name_prefix="InstrumentScan-")
    
    def scan(self, paths: List[str], cache_dir: Optional[str] = None) -> str:
        """
        Start scanning instrument directories.
        
        Args:
            paths: List of directories to scan
            cache_dir: Directory for cache files
            
        Returns:
            scan_id: Unique identifier for the scan operation
        """
        scan_id = str(uuid.uuid4())[:8]
        self._executor.submit(self._execute_scan, scan_id, paths, cache_dir)
        return scan_id
    
    def _execute_scan(self, scan_id: str, paths: List[str], cache_dir: Optional[str]):
        """Execute instrument scan in background thread."""
        try:
            from multimodal_gen import load_multiple_libraries

            def _progress(p: float, msg: str):
                if self.progress_callback:
                    try:
                        self.progress_callback("discovering_instruments", float(p), msg)
                    except Exception:
                        pass

            if self.progress_callback:
                _progress(0.0, "Starting instrument scan")
            
            library = load_multiple_libraries(
                paths,
                cache_dir=cache_dir or "",
                auto_load_audio=False,
                verbose=True,
                progress_callback=_progress,
            )

            if self.progress_callback:
                _progress(1.0, f"Scan complete: {len(library.instruments)} instruments")
            
            # Serialize instruments by category
            instruments_by_category = {}
            for category, instruments in library.by_category.items():
                if not instruments:
                    continue
                    
                cat_name = category.value if hasattr(category, 'value') else str(category)
                instruments_list = []
                
                for inst in instruments:
                    inst_data = {
                        "id": str(uuid.uuid4()),
                        "name": inst.name,
                        "display_name": instrument_display_name(inst.name),
                        "filename": Path(inst.path).name,
                        "path": inst.path,
                        "absolute_path": inst.path,
                        "category": cat_name,
                        "subcategory": "", 
                        "tags": [],
                        "key": "",
                        "bpm": 0,
                        "duration_ms": 0,
                        "file_size_bytes": 0,
                        "favorite": False,
                        "play_count": 0
                    }
                    
                    if inst.profile:
                        inst_data.update({
                            "duration_ms": inst.profile.duration_sec * 1000.0,
                            "bpm": 0, 
                            "key": "", 
                        })
                        
                        if inst.profile.midi_note > 0:
                             # Convert midi note to note name if needed
                             pass
                             
                    instruments_list.append(inst_data)
                
                instruments_by_category[cat_name] = instruments_list

            full_result: Dict[str, Any] = {
                "schema_version": SCHEMA_VERSION,
                "scan_id": scan_id,
                "success": True,
                "count": len(library.instruments),
                "categories": library.list_categories(),
                "sources": library.get_source_summary(),
                "instruments": instruments_by_category,
            }

            # OSC messages have practical size limits; send a small summary payload and
            # write the full manifest to disk for the client to load.
            manifest_path = ""
            try:
                if cache_dir:
                    cache_dir_path = Path(cache_dir)
                    cache_dir_path.mkdir(parents=True, exist_ok=True)
                    manifest_file = cache_dir_path / f"instrument_scan_{scan_id}.json"
                    manifest_file.write_text(
                        json.dumps(full_result, ensure_ascii=False),
                        encoding="utf-8",
                    )
                    manifest_path = str(manifest_file)
            except Exception:
                manifest_path = ""

            summary: Dict[str, Any] = {
                "schema_version": SCHEMA_VERSION,
                "scan_id": scan_id,
                "success": True,
                "count": len(library.instruments),
                "categories": library.list_categories(),
                "sources": library.get_source_summary(),
            }
            if manifest_path:
                summary["manifest_path"] = manifest_path

            if self.completion_callback:
                self.completion_callback(summary)
                
        except Exception as e:
            if self.error_callback:
                self.error_callback(
                    ErrorCode.INSTRUMENT_ANALYSIS_FAILED,
                    str(e)
                )
    
    def shutdown(self):
        """Shutdown the scan worker."""
        self._executor.shutdown(wait=False)
