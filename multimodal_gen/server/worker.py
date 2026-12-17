"""
Background Worker Module

Handles non-blocking execution of music generation tasks.
Uses ThreadPoolExecutor for concurrent task management with
proper cancellation and progress reporting.
"""

from __future__ import annotations

from collections import OrderedDict
import gc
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
from typing import Any, Callable, Dict, List, Optional, Sequence, Tuple

from .config import GenerationStep, ErrorCode, SCHEMA_VERSION
from .neural_planner import ApolloNeuralPlanner, normalize_neural_planner_mode


# =============================================================================
# Gateway Memory Hygiene Helpers (Slice 22.4D)
# =============================================================================

DEFAULT_MAX_RETAINED_TASKS = 64
MAX_RETAINED_BASE64_CHARS = 4096
MAX_RETAINED_GENERIC_BLOB_CHARS = 65536

_BASE64_AUDIO_KEY_FRAGMENTS: Tuple[str, ...] = (
    "base64",
    "audio_bytes",
    "wav_bytes",
    "pcm_bytes",
    "raw_audio",
    "raw_wav",
)
_BASE64_SAMPLE_RE = re.compile(r"^[A-Za-z0-9+/=_\-\r\n]+$")


def _looks_like_large_base64_blob(
    key_hint: str,
    value: Any,
    *,
    max_base64_chars: int = MAX_RETAINED_BASE64_CHARS,
    max_generic_chars: int = MAX_RETAINED_GENERIC_BLOB_CHARS,
) -> Optional[str]:
    """Return a compact placeholder if *value* is a giant retained audio/base64 blob."""
    key_low = str(key_hint or "").strip().lower()
    is_blob_key = any(frag in key_low for frag in _BASE64_AUDIO_KEY_FRAGMENTS)

    if isinstance(value, (bytes, bytearray, memoryview)):
        raw_len = len(value)
        threshold = 256 if is_blob_key else max_base64_chars
        if raw_len > threshold:
            return f"<stripped_bytes:{raw_len}_bytes>"
        return None

    if not isinstance(value, str):
        return None

    text_len = len(value)
    if is_blob_key and text_len > max_base64_chars:
        return f"<stripped_base64:{text_len}_chars>"

    if text_len > max_base64_chars and value.startswith("data:audio/") and ";base64," in value[:64]:
        return f"<stripped_base64:{text_len}_chars>"

    if (
        text_len > max_generic_chars
        and " " not in value[:256]
        and _BASE64_SAMPLE_RE.match(value[:512]) is not None
        and _BASE64_SAMPLE_RE.match(value[-256:]) is not None
    ):
        return f"<stripped_base64:{text_len}_chars>"

    return None


def strip_large_base64_blobs(
    value: Any,
    *,
    max_base64_chars: int = MAX_RETAINED_BASE64_CHARS,
    max_generic_chars: int = MAX_RETAINED_GENERIC_BLOB_CHARS,
    _key_hint: str = "",
    _depth: int = 0,
) -> Any:
    """Recursively scrub giant base64/binary audio blobs from retained dicts/lists.

    Leaves normal metadata, prompts, paths, sections, takes, and score plans untouched.
    """
    placeholder = _looks_like_large_base64_blob(
        _key_hint,
        value,
        max_base64_chars=max_base64_chars,
        max_generic_chars=max_generic_chars,
    )
    if placeholder is not None:
        return placeholder

    if _depth >= 12:
        return value

    if isinstance(value, dict):
        changed = False
        sanitized: Dict[Any, Any] = {}
        for k, v in value.items():
            clean_v = strip_large_base64_blobs(
                v,
                max_base64_chars=max_base64_chars,
                max_generic_chars=max_generic_chars,
                _key_hint=str(k),
                _depth=_depth + 1,
            )
            if clean_v is not v:
                changed = True
            sanitized[k] = clean_v
        return sanitized if changed else value

    if isinstance(value, list):
        changed = False
        sanitized_list: List[Any] = []
        for item in value:
            clean_item = strip_large_base64_blobs(
                item,
                max_base64_chars=max_base64_chars,
                max_generic_chars=max_generic_chars,
                _key_hint=_key_hint,
                _depth=_depth + 1,
            )
            if clean_item is not item:
                changed = True
            sanitized_list.append(clean_item)
        return sanitized_list if changed else value

    if isinstance(value, tuple):
        changed = False
        sanitized_items: List[Any] = []
        for item in value:
            clean_item = strip_large_base64_blobs(
                item,
                max_base64_chars=max_base64_chars,
                max_generic_chars=max_generic_chars,
                _key_hint=_key_hint,
                _depth=_depth + 1,
            )
            if clean_item is not item:
                changed = True
            sanitized_items.append(clean_item)
        return tuple(sanitized_items) if changed else value

    return value


def _reclaim_job_memory(
    *,
    reason: str = "",
    release_prompt_parser_service: bool = False,
) -> int:
    """Reclaim transient memory after heavy generation, analysis, or stem jobs.

    Optionally clears the stale module-level ``prompt_parser._instrument_service``
    reference populated by ``main.run_generation()`` (which holds an
    ``ExpansionManager`` graph) and triggers a deterministic ``gc.collect()`` pass
    so transient numpy/audio/renderer/analyzer cycles are released promptly.
    Never raises.
    """
    _ = reason
    if release_prompt_parser_service:
        try:
            from ..prompt_parser import set_instrument_service

            set_instrument_service(None)
        except Exception:
            pass
    try:
        return int(gc.collect())
    except Exception:
        return 0


reclaim_job_memory = _reclaim_job_memory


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
    vocal_pocket: bool = False  # Optional proactive vocal-ready pocket carving (Slice 5B/6.5)
    genre_mix: Optional[Dict[str, Any]] = None  # Optional Role-Slot GenreMixRecipeV1 dict (Slice 5B/6.5)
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
            "vocal_pocket": self.vocal_pocket,
            "genre_mix": self.genre_mix,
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
    sections: List[Dict[str, Any]] = field(default_factory=list)
    regenerated_bars: Optional[List[int]] = None
    regenerated_tracks: List[str] = field(default_factory=list)
    changed_note_count: Optional[int] = None
    synth_macros: Optional[Dict[str, Any]] = None
    motif_diagnostics: Optional[Dict[str, Any]] = None
    
    def to_dict(self) -> Dict[str, Any]:
        """Convert to dictionary for OSC transmission."""
        meta_copy: Dict[str, Any] = dict(self.metadata) if isinstance(self.metadata, dict) else {}
        meta_genre = str(meta_copy.get("genre") or "")
        resolved_sections = (
            normalize_result_sections(self.sections, genre=meta_genre)
            if self.sections
            else normalize_result_sections(meta_copy.get("sections"), genre=meta_genre)
        )
        if resolved_sections or "sections" not in meta_copy:
            meta_copy["sections"] = resolved_sections

        payload: Dict[str, Any] = {
            "schema_version": SCHEMA_VERSION,
            "task_id": self.task_id,
            "request_id": self.request_id,
            "success": self.success,
            "midi_path": self.midi_path,
            "audio_path": self.audio_path,
            "stems_path": self.stems_path,
            "mpc_path": self.mpc_path,
            "metadata": meta_copy,
            "sections": resolved_sections,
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
        if isinstance(meta_copy.get("verifier_diagnostic"), dict):
            payload["verifier_diagnostic"] = meta_copy["verifier_diagnostic"]
        if isinstance(meta_copy.get("audio_audit"), dict):
            payload["audio_audit"] = meta_copy["audio_audit"]

        resolved_synth_macros = (
            self.synth_macros
            if isinstance(self.synth_macros, dict)
            else (meta_copy.get("synth_macros") if isinstance(meta_copy.get("synth_macros"), dict) else None)
        )
        if resolved_synth_macros is not None:
            meta_copy["synth_macros"] = resolved_synth_macros
            payload["synth_macros"] = resolved_synth_macros

        resolved_motif_diag = (
            self.motif_diagnostics
            if isinstance(self.motif_diagnostics, dict)
            else (
                meta_copy.get("motif_diagnostics")
                if isinstance(meta_copy.get("motif_diagnostics"), dict)
                else None
            )
        )
        if resolved_motif_diag is not None:
            meta_copy["motif_diagnostics"] = resolved_motif_diag
            payload["motif_diagnostics"] = resolved_motif_diag

        regen_bars = self.regenerated_bars
        regen_tracks = list(self.regenerated_tracks)
        changed_notes = self.changed_note_count
        regen_meta = meta_copy.get("regeneration")
        if isinstance(regen_meta, dict):
            if regen_bars is None and "start_bar" in regen_meta and "end_bar" in regen_meta:
                try:
                    sb0 = max(0, int(regen_meta["start_bar"]))
                    eb0 = max(sb0 + 1, int(regen_meta["end_bar"]))
                    regen_bars = [sb0 + 1, eb0]
                except (TypeError, ValueError):
                    regen_bars = None
            if not regen_tracks:
                raw_tr = regen_meta.get("regenerated_tracks") or regen_meta.get("tracks")
                if isinstance(raw_tr, list):
                    regen_tracks = [str(t) for t in raw_tr if str(t or "").strip()]
            if changed_notes is None and regen_meta.get("changed_note_count") is not None:
                try:
                    changed_notes = max(0, int(regen_meta["changed_note_count"]))
                except (TypeError, ValueError):
                    changed_notes = None
        if regen_bars is not None:
            payload["regenerated_bars"] = list(regen_bars)
            payload["regenerated_tracks"] = regen_tracks
            payload["changed_note_count"] = max(0, int(changed_notes)) if changed_notes is not None else 0
        elif changed_notes is not None:
            payload["changed_note_count"] = max(0, int(changed_notes))
        return payload


# Type alias for progress callback
ProgressCallback = Callable[[str, float, str], None]


_RAW_SECTION_TYPE_TOKENS = frozenset(
    {
        "intro",
        "verse",
        "pre_chorus",
        "pre-chorus",
        "pre chorus",
        "chorus",
        "drop",
        "bridge",
        "breakdown",
        "buildup",
        "solo",
        "outro",
        "variation",
    }
)

_SECTION_DISPLAY_BASE: Dict[str, str] = {
    "intro": "Intro",
    "verse": "Verse",
    "pre_chorus": "Pre-Chorus",
    "chorus": "Chorus",
    "drop": "Drop",
    "bridge": "Bridge",
    "breakdown": "Breakdown",
    "buildup": "Buildup",
    "solo": "Solo",
    "outro": "Outro",
    "variation": "Variation",
}


def _infer_section_type(raw_type: Any, raw_name: str) -> str:
    """Normalize a section type string while preserving Solo semantics from ScorePlanV1."""
    type_clean = re.sub(r"[\s\-]+", "_", str(raw_type or "").strip().lower()).strip("_")
    name_low = str(raw_name or "").strip().lower()
    if "solo" in name_low and type_clean in ("", "verse", "variation", "solo"):
        return "solo"
    if type_clean:
        return type_clean
    if "intro" in name_low:
        return "intro"
    if "pre" in name_low and "chorus" in name_low:
        return "pre_chorus"
    if "chorus" in name_low:
        return "chorus"
    if "drop" in name_low:
        return "drop"
    if "bridge" in name_low:
        return "bridge"
    if "breakdown" in name_low:
        return "breakdown"
    if "buildup" in name_low or "build_up" in name_low or "build up" in name_low:
        return "buildup"
    if "solo" in name_low:
        return "solo"
    if "outro" in name_low:
        return "outro"
    if "variation" in name_low:
        return "variation"
    return "verse"


def _inspect_midi_total_bars(midi_path: Optional[str]) -> int:
    """Return total bar count from a MIDI file on disk, or 0 if unavailable."""
    raw = str(midi_path or "").strip()
    if not raw:
        return 0
    try:
        path = Path(raw)
        if not path.is_file():
            return 0
        import math
        import mido

        mf = mido.MidiFile(str(path))
        tpb = int(mf.ticks_per_beat or 480)
        ts_num, ts_den = 4, 4
        found_ts = False
        max_tick = 0
        for track in mf.tracks:
            abs_tick = 0
            for msg in track:
                abs_tick += int(msg.time)
                if msg.type == "time_signature" and not found_ts:
                    ts_num = int(msg.numerator)
                    ts_den = int(msg.denominator)
                    found_ts = True
            if abs_tick > max_tick:
                max_tick = abs_tick
        ticks_per_bar = max(1, int(round(tpb * ts_num * (4.0 / max(1, ts_den)))))
        return max(1, int(math.ceil(max_tick / float(ticks_per_bar))))
    except Exception:
        return 0


def _build_fallback_studio_sections(total_bars: int, genre: str = "") -> List[Dict[str, Any]]:
    """Build canonical studio sections matching *total_bars* when upstream sections were absent."""
    tb = max(4, min(256, int(total_bars)))
    genre_low = str(genre or "").strip().lower().replace("-", "_").replace(" ", "_")
    drop_genres = {"trap", "dark_trap", "drill", "trap_soul", "house", "eskista"}
    use_drop = genre_low in drop_genres
    if tb >= 32:
        from .neural_planner import scale_score_plan_sections

        seed_sections: List[Dict[str, Any]] = [
            {"name": "Intro", "type": "intro", "bars": 4},
            {"name": "Verse 1", "type": "verse", "bars": 4},
            {"name": "Drop 1" if use_drop else "Chorus 1", "type": "drop" if use_drop else "chorus", "bars": 4},
            {"name": "Bridge", "type": "bridge", "bars": 4},
            {"name": "Outro", "type": "outro", "bars": 4},
        ]
        scaled, _ = scale_score_plan_sections(seed_sections, tb, phrase_unit_bars=4, genre=genre)
        return scaled

    if tb <= 8:
        half = max(1, tb // 2)
        return [
            {"name": "Verse 1", "type": "verse", "bars": half},
            {"name": "Chorus 1", "type": "chorus", "bars": max(1, tb - half)},
        ]
    if tb <= 16:
        intro_b = 4 if tb >= 12 else 2
        outro_b = 4 if tb >= 16 else 2
        rem = max(2, tb - intro_b - outro_b)
        v_b = rem // 2
        c_b = rem - v_b
        return [
            {"name": "Intro", "type": "intro", "bars": intro_b},
            {"name": "Verse 1", "type": "verse", "bars": v_b},
            {"name": "Chorus 1", "type": "chorus", "bars": c_b},
            {"name": "Outro", "type": "outro", "bars": outro_b},
        ]
    # 17..31 bars
    intro_b = 4
    outro_b = 4
    rem = max(4, tb - intro_b - outro_b)
    v_b = max(4, (rem // 2 // 4) * 4 or rem // 2)
    c_b = max(1, rem - v_b)
    return [
        {"name": "Intro", "type": "intro", "bars": intro_b},
        {"name": "Verse 1", "type": "verse", "bars": v_b},
        {"name": "Chorus 1", "type": "chorus", "bars": c_b},
        {"name": "Outro", "type": "outro", "bars": outro_b},
    ]


def normalize_result_sections(
    raw_sections: Any = None,
    *,
    score_plan: Optional[Dict[str, Any]] = None,
    total_bars: Optional[int] = None,
    midi_path: Optional[str] = None,
    genre: str = "",
) -> List[Dict[str, Any]]:
    """Normalize song sections into canonical 1-based inclusive ``[{name, type, start_bar, end_bar, bars}]``.

    Preserves exact ``ScorePlanV1`` section labels (including ``Bridge`` and ``Solo``) when a
    score plan drove generation, upgrades raw ``SectionType.value`` lists from ``Arrangement``
    into numbered human labels with exact 1-based ``start_bar``/``end_bar``, and falls back to
    studio narrative sections derived from ``total_bars`` / MIDI length if upstream omitted them.
    """
    source_entries: List[Dict[str, Any]] = []

    if isinstance(score_plan, dict) and isinstance(score_plan.get("sections"), list):
        plan_secs = [s for s in score_plan["sections"] if isinstance(s, dict)]
        if plan_secs:
            source_entries = plan_secs

    if not source_entries and isinstance(raw_sections, list):
        cleaned: List[Dict[str, Any]] = []
        for item in raw_sections:
            if isinstance(item, dict):
                nm = str(item.get("name") or "").strip().lower()
                if nm.startswith("regen_bars_"):
                    continue
                cleaned.append(item)
            elif isinstance(item, str) and item.strip():
                if item.strip().lower().startswith("regen_bars_"):
                    continue
                cleaned.append({"name": item.strip(), "bars": 4})
        if cleaned:
            source_entries = cleaned

    if not source_entries:
        eff_bars = int(total_bars) if (isinstance(total_bars, (int, float)) and not isinstance(total_bars, bool) and int(total_bars) > 0) else 0
        if eff_bars <= 0:
            eff_bars = _inspect_midi_total_bars(midi_path)
        if eff_bars > 0:
            source_entries = _build_fallback_studio_sections(eff_bars, genre=genre)

    if not source_entries:
        return []

    # First pass: determine normalized type for each entry and count totals per type
    inferred_types: List[str] = []
    type_totals: Dict[str, int] = {}
    for entry in source_entries:
        raw_name = str(entry.get("name") or entry.get("label") or "").strip()
        raw_type = entry.get("type") if entry.get("type") is not None else entry.get("section_type")
        sec_type = _infer_section_type(raw_type, raw_name)
        inferred_types.append(sec_type)
        type_totals[sec_type] = type_totals.get(sec_type, 0) + 1

    normalized: List[Dict[str, Any]] = []
    type_occ: Dict[str, int] = {}
    bar_cursor = 1

    for entry, sec_type in zip(source_entries, inferred_types):
        occ = type_occ.get(sec_type, 0) + 1
        type_occ[sec_type] = occ
        total_of_type = type_totals.get(sec_type, 1)

        raw_name = str(entry.get("name") or entry.get("label") or "").strip()
        name_low = raw_name.lower()
        needs_human_label = (
            not raw_name
            or name_low in _RAW_SECTION_TYPE_TOKENS
            or name_low == sec_type
        )
        if needs_human_label:
            base_label = _SECTION_DISPLAY_BASE.get(sec_type, sec_type.replace("_", " ").title())
            if sec_type in ("chorus", "drop"):
                if total_of_type >= 3 and occ == total_of_type:
                    display_name = f"Final {base_label}"
                else:
                    display_name = f"{base_label} {occ}"
            elif sec_type == "verse":
                display_name = f"{base_label} {occ}"
            elif sec_type in ("intro", "outro", "bridge", "breakdown", "pre_chorus", "buildup", "solo"):
                display_name = base_label if total_of_type == 1 else f"{base_label} {occ}"
            else:
                display_name = base_label if total_of_type == 1 else f"{base_label} {occ}"
        else:
            display_name = raw_name

        # Compute exact 1-based inclusive start_bar / end_bar / bars
        raw_sb = entry.get("start_bar")
        raw_eb = entry.get("end_bar")
        raw_bars = entry.get("bars")

        start_bar = bar_cursor
        bars = 0
        if isinstance(raw_bars, (int, float)) and not isinstance(raw_bars, bool) and int(raw_bars) > 0:
            bars = int(raw_bars)

        if (
            isinstance(raw_sb, (int, float))
            and not isinstance(raw_sb, bool)
            and isinstance(raw_eb, (int, float))
            and not isinstance(raw_eb, bool)
            and int(raw_sb) >= 1
            and int(raw_eb) >= int(raw_sb)
        ):
            sb_int = int(raw_sb)
            eb_int = int(raw_eb)
            span_int = eb_int - sb_int + 1
            if bars <= 0 or bars == span_int:
                start_bar = sb_int
                end_bar = eb_int
                bars = span_int
            else:
                start_bar = sb_int
                end_bar = start_bar + bars - 1
        else:
            if bars <= 0:
                bars = 4
            end_bar = start_bar + bars - 1

        bar_cursor = end_bar + 1
        normalized.append(
            {
                "name": display_name,
                "type": sec_type,
                "start_bar": start_bar,
                "end_bar": end_bar,
                "bars": bars,
            }
        )

    # Belt-and-suspenders: for song-form genres (rock/pop/jazz/funk/g_funk/rnb/soul/hip-hop)
    # on 64+ bar songs, promote an accidental "Breakdown" into a true "Bridge" when Bridge is absent.
    total_norm_bars = sum(int(s["bars"]) for s in normalized)
    if total_norm_bars >= 64 and genre:
        from .neural_planner import _genre_requires_bridge

        if _genre_requires_bridge(genre):
            has_bridge = any(
                s["type"] == "bridge" or "bridge" in str(s["name"]).lower()
                for s in normalized
            )
            if not has_bridge:
                for sec in normalized:
                    if sec["type"] == "breakdown" or "breakdown" in str(sec["name"]).lower():
                        sec["type"] = "bridge"
                        sec["name"] = "Bridge"
                        break

    return normalized


def _persist_normalized_sections_to_project_metadata(
    metadata_path: Any,
    midi_path: Any,
    sections: List[Dict[str, Any]],
) -> None:
    """Persist canonical normalized ``sections`` into ``project_metadata.json`` (best-effort)."""
    if not sections:
        return
    raw_meta = str(metadata_path or "").strip()
    if not raw_meta and midi_path:
        try:
            cand = Path(str(midi_path)).parent / "project_metadata.json"
            if cand.is_file():
                raw_meta = str(cand)
        except Exception:
            return
    if not raw_meta:
        return
    try:
        meta_file = Path(raw_meta)
        if not meta_file.is_file():
            return
        data = json.loads(meta_file.read_text(encoding="utf-8"))
        if not isinstance(data, dict):
            return
        target_name = Path(str(midi_path)).name.lower() if midi_path else ""

        def _patch_entry(entry: Any) -> None:
            if not isinstance(entry, dict):
                return
            entry["sections"] = sections
            outputs = entry.get("outputs")
            if isinstance(outputs, dict):
                outputs["sections"] = sections

        current = data.get("current")
        if isinstance(current, dict):
            cur_midi = str((current.get("outputs") or {}).get("midi") or "").strip()
            if not target_name or (cur_midi and Path(cur_midi).name.lower() == target_name):
                _patch_entry(current)

        history = data.get("generation_history")
        if isinstance(history, list) and history:
            for entry in reversed(history):
                if not isinstance(entry, dict):
                    continue
                hist_midi = str((entry.get("outputs") or {}).get("midi") or "").strip()
                if not target_name or (hist_midi and Path(hist_midi).name.lower() == target_name):
                    _patch_entry(entry)
                    break

        meta_file.write_text(json.dumps(data, indent=2), encoding="utf-8")
    except Exception:
        pass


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
    *,
    fast_post_render: bool = True,
    max_duration_seconds: Optional[float] = 35.0,
) -> Optional[Dict[str, Any]]:
    """Run Tier-B ``OutputAnalyzer`` GenrePack mix-target check on a rendered WAV.

    Returns a compact additive metadata dictionary suitable for ``SCHEMA_VERSION = 1``
    OSC/JSON-RPC payloads, or ``None`` if the audio file is absent or analysis
    is unavailable. Never raises so post-render auditing cannot break generation.
    """
    raw_path = str(audio_path or "").strip()
    if not raw_path:
        return None
    analyzer: Any = None
    report: Any = None
    mix_audit: Any = None
    try:
        audio_file = Path(raw_path)
        if not audio_file.exists() or not audio_file.is_file():
            return None
        from ..output_analyzer import OutputAnalyzer

        genre_arg = str(target_genre or "").strip() or "pop"
        analyzer = OutputAnalyzer()
        report = analyzer.analyze(
            str(audio_file),
            target_genre=genre_arg,
            fast_post_render=fast_post_render,
            max_duration_seconds=max_duration_seconds,
        )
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
            if report.spectral.peak_dbfs is not None:
                spec_compact["peak_dbfs"] = round(float(report.spectral.peak_dbfs), 2)
            if report.spectral.clipping_ratio is not None:
                spec_compact["clipping_ratio"] = round(float(report.spectral.clipping_ratio), 6)
            if report.spectral.stereo_width is not None:
                spec_compact["stereo_width"] = round(float(report.spectral.stereo_width), 4)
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
    finally:
        analyzer = None
        report = None
        mix_audit = None
        _reclaim_job_memory(reason="post_render_audio_audit")


# =============================================================================
# GenrePack v1 SSOT Catalog & Role-Slot Genre Mix / Vocal Pocket Helpers
# =============================================================================

_GENRE_COLOR_MAP: Dict[str, str] = {
    "auto": "#607D8B",
    "trap": "#FF1744",
    "dark_trap": "#B71C1C",
    "trap_soul": "#E91E63",
    "g_funk": "#9C27B0",
    "funk": "#FF9100",
    "west_coast": "#AB47BC",
    "rnb": "#673AB7",
    "neo_soul": "#7E57C2",
    "lofi": "#FF9800",
    "boom_bap": "#795548",
    "house": "#00BCD4",
    "drill": "#37474F",
    "afrobeats": "#26A69A",
    "amapiano": "#00ACC1",
    "ethiopian_traditional": "#4CAF50",
    "ethiopian": "#43A047",
    "ethio_jazz": "#2E7D32",
    "tezeta_6_8": "#66BB6A",
    "eskista": "#8BC34A",
    "jazz": "#FFB300",
    "pop": "#EC407A",
    "rock": "#FF7043",
    "classic_rock": "#FFA726",
    "alternative_rock": "#EF5350",
    "grunge": "#6D4C41",
    "punk_rock": "#FFCA28",
    "indie_rock": "#26A69A",
    "cinematic": "#5C6BC0",
    "classical": "#8D6E63",
    "ambient": "#4FC3F7",
}

_FAMILY_COLOR_FALLBACK: Dict[str, str] = {
    "hiphop": "#FF5252",
    "rnb_soul": "#7E57C2",
    "electronic": "#00BCD4",
    "afro_electronic": "#00ACC1",
    "ethiopian": "#4CAF50",
    "rock": "#FF7043",
    "jazz": "#FFB300",
    "pop": "#EC407A",
    "orchestral": "#5C6BC0",
}

_AUTO_GENRE_ENTRY: Dict[str, Any] = {
    "display_name": "Auto",
    "color": "#607D8B",
    "family": "auto",
    "bpm_range": [60, 180],
    "default_bpm": 100,
    "swing": 0.0,
    "hihat_density": "8th",
    "hihat_rolls": False,
    "half_time_snare": False,
    "meter": [4, 4],
    "aliases": [],
    "source": "builtin",
    "instruments": [],
    "forbidden": [],
}


def _dedupe_str_list(items: Sequence[Any], limit: Optional[int] = None) -> List[str]:
    out: List[str] = []
    seen: set[str] = set()
    for raw in items:
        s = str(raw or "").strip()
        if not s or s in seen:
            continue
        seen.add(s)
        out.append(s)
        if limit is not None and len(out) >= limit:
            break
    return out


def _format_legacy_genres_json_catalog() -> Dict[str, Any]:
    """Graceful fallback to legacy ``multimodal_gen/genres.json`` if GenrePack v1 is unavailable."""
    genres_map: Dict[str, Dict[str, Any]] = {"auto": dict(_AUTO_GENRE_ENTRY)}
    packs_list: List[Dict[str, Any]] = []
    legacy_path = Path(__file__).resolve().parent.parent / "genres.json"
    if legacy_path.is_file():
        try:
            raw = json.loads(legacy_path.read_text(encoding="utf-8"))
            raw_genres = raw.get("genres") if isinstance(raw, dict) else {}
            if isinstance(raw_genres, dict):
                for gid, gdata in raw_genres.items():
                    if not isinstance(gdata, dict):
                        continue
                    raw_tempo = gdata.get("tempo")
                    tempo: Dict[str, Any] = raw_tempo if isinstance(raw_tempo, dict) else {}
                    raw_drums = gdata.get("drums")
                    drums: Dict[str, Any] = raw_drums if isinstance(raw_drums, dict) else {}
                    raw_insts = gdata.get("instruments")
                    insts: Dict[str, Any] = raw_insts if isinstance(raw_insts, dict) else {}
                    bpm_range_raw = tempo.get("bpm_range", [80, 140])
                    bpm_range = (
                        [int(bpm_range_raw[0]), int(bpm_range_raw[1])]
                        if isinstance(bpm_range_raw, (list, tuple)) and len(bpm_range_raw) >= 2
                        else [80, 140]
                    )
                    default_bpm = int(tempo.get("default_bpm", 120))
                    swing = round(float(tempo.get("swing_amount", 0.0)), 4)
                    hihat_density = str(drums.get("hihat_density", "8th"))
                    hihat_rolls = bool(drums.get("hihat_rolls", False))
                    half_time = bool(drums.get("half_time_snare", False))
                    color = str(gdata.get("color_theme") or _GENRE_COLOR_MAP.get(gid, "#607D8B"))
                    inst_list = _dedupe_str_list(insts.get("default_set") or insts.get("mandatory") or [], limit=8)
                    forb_list = _dedupe_str_list(insts.get("forbidden") or [], limit=8)
                    entry: Dict[str, Any] = {
                        "display_name": str(gdata.get("display_name") or gid),
                        "color": color,
                        "family": "legacy",
                        "bpm_range": bpm_range,
                        "default_bpm": default_bpm,
                        "swing": swing,
                        "hihat_density": hihat_density,
                        "hihat_rolls": hihat_rolls,
                        "half_time_snare": half_time,
                        "meter": [4, 4],
                        "aliases": [],
                        "source": "legacy_genres_json",
                        "instruments": inst_list,
                        "forbidden": forb_list,
                    }
                    genres_map[gid] = entry
                    packs_list.append({"id": gid, "version": "1.0.0", **entry})
        except Exception:
            pass
    return {
        "schema_version": SCHEMA_VERSION,
        "status": "ok",
        "source": "legacy_genres_json",
        "count": len(packs_list),
        "packs": packs_list,
        "genres": genres_map,
    }


def build_genre_pack_catalog(
    *,
    include_abstract: bool = False,
    search_dirs: Optional[Sequence[str]] = None,
    include_user_dir: bool = True,
    refresh_cache: bool = True,
) -> Dict[str, Any]:
    """Build the canonical GenrePack v1 catalog for JSON-RPC ``genre/list_packs`` and OSC ``/genres``.

    Sources directly from ``apollo_colab_kit.genre_packs.list_genre_packs()`` (all 29+ built-in
    packs plus ``~/.apollo/genre_packs/`` drop-ins), falling back gracefully to legacy
    ``genres.json`` only if ``apollo_colab_kit`` is unavailable.
    """
    try:
        from apollo_colab_kit.genre_packs import (
            clear_genre_pack_cache,
            list_genre_packs,
        )

        if refresh_cache and search_dirs is None:
            clear_genre_pack_cache()

        packs = list_genre_packs(
            include_abstract=bool(include_abstract),
            search_dirs=list(search_dirs) if search_dirs is not None else None,
            include_user_dir=bool(include_user_dir),
        )
        if not packs:
            return _format_legacy_genres_json_catalog()

        packs_list: List[Dict[str, Any]] = []
        genres_map: Dict[str, Dict[str, Any]] = {"auto": dict(_AUTO_GENRE_ENTRY)}

        for pack in packs:
            pid = str(pack.id)
            family = str(pack.family or "")
            color = _GENRE_COLOR_MAP.get(pid) or _FAMILY_COLOR_FALLBACK.get(family, "#607D8B")
            bpm_lo = int(round(float(pack.rhythm.bpm_range[0])))
            bpm_hi = int(round(float(pack.rhythm.bpm_range[1])))
            default_bpm = int(round(float(pack.rhythm.default_bpm)))
            swing = round(float(pack.rhythm.default_swing), 4)
            hihat_density = str(pack.rhythm.hihat_density)
            hihat_rolls = bool(pack.rhythm.hihat_rolls)
            half_time_snare = bool(pack.rhythm.half_time_snare)
            meter = [int(pack.rhythm.default_meter[0]), int(pack.rhythm.default_meter[1])]
            aliases = [str(a) for a in (pack.aliases or [])]
            prov_source = str(getattr(pack.provenance, "source", "builtin") or "builtin")
            version = str(getattr(pack, "version", "1.0.0") or "1.0.0")
            instruments = _dedupe_str_list(
                list(pack.roles.mandatory_instruments or []) + list(pack.roles.recommended_instruments or []),
                limit=8,
            )
            forbidden = _dedupe_str_list(
                list(pack.roles.forbidden_instruments or []) + list(pack.roles.forbidden_drums or []),
                limit=8,
            )

            selector_entry: Dict[str, Any] = {
                "display_name": str(pack.display_name or pid),
                "color": color,
                "family": family,
                "bpm_range": [bpm_lo, bpm_hi],
                "default_bpm": default_bpm,
                "swing": swing,
                "hihat_density": hihat_density,
                "hihat_rolls": hihat_rolls,
                "half_time_snare": half_time_snare,
                "meter": meter,
                "aliases": aliases,
                "source": prov_source,
                "instruments": instruments,
                "forbidden": forbidden,
            }
            genres_map[pid] = selector_entry
            packs_list.append(
                {
                    "id": pid,
                    "version": version,
                    **selector_entry,
                }
            )

        return {
            "schema_version": SCHEMA_VERSION,
            "status": "ok",
            "source": "genre_pack_v1",
            "count": len(packs_list),
            "packs": packs_list,
            "genres": genres_map,
        }
    except Exception:
        return _format_legacy_genres_json_catalog()


def extract_request_genre_mix(request: GenerationRequest) -> Optional[Dict[str, Any]]:
    """Extract an optional ``GenreMixRecipeV1`` dictionary from ``request.genre_mix`` or ``request.options``."""
    options = request.options if isinstance(request.options, dict) else {}
    raw = request.genre_mix if request.genre_mix is not None else options.get("genre_mix")
    if isinstance(raw, str):
        text = raw.strip()
        if not text:
            return None
        try:
            raw = json.loads(text)
        except Exception:
            return None
    if isinstance(raw, dict) and raw:
        if raw.get("base_genre") or raw.get("slots"):
            return dict(raw)
    return None


def extract_request_vocal_pocket(request: GenerationRequest) -> Tuple[bool, Optional[Dict[str, Any]]]:
    """Return ``(enabled, raw_config_dict_or_none)`` from ``request.vocal_pocket`` and ``request.options``."""
    options = request.options if isinstance(request.options, dict) else {}
    raw_opt = options.get("vocal_pocket")

    if isinstance(raw_opt, dict):
        enabled_val = raw_opt.get("enabled")
        if enabled_val is None:
            enabled = True
        elif isinstance(enabled_val, str):
            enabled = enabled_val.strip().lower() in {"1", "true", "yes", "on"}
        else:
            enabled = bool(enabled_val)
        return (bool(enabled or request.vocal_pocket), dict(raw_opt))

    if request.vocal_pocket:
        return (True, None)

    if isinstance(raw_opt, bool):
        return (raw_opt, None)
    if isinstance(raw_opt, (int, float)):
        return (bool(raw_opt), None)
    if isinstance(raw_opt, str):
        return (raw_opt.strip().lower() in {"1", "true", "yes", "on"}, None)
    return (False, None)


def resolve_request_genre_mix(request: GenerationRequest) -> Optional[Dict[str, Any]]:
    """Resolve ``request.genre_mix`` via ``genre_pack_adapter.resolve_genre_or_mix()``.

    Returns a normalized resolution bundle containing the merged ``GenrePackV1``,
    compiled Tier-2 runtime spec, base genre, default BPM/meter, and mix preset,
    or ``None`` when no valid mix recipe is attached.
    """
    raw_mix = extract_request_genre_mix(request)
    if raw_mix is None:
        return None
    try:
        from .. import genre_pack_adapter

        mixed_pack = genre_pack_adapter.resolve_genre_or_mix(raw_mix)
        if mixed_pack is None:
            return None
        spec = genre_pack_adapter.get_runtime_spec(mixed_pack)
        mix_targets = (spec or {}).get("mix_targets") if isinstance(spec, dict) else None
        prod_preset = str((mix_targets or {}).get("production_preset") or "").strip() if isinstance(mix_targets, dict) else ""
        base_genre = str(raw_mix.get("base_genre") or getattr(mixed_pack, "extends", "") or mixed_pack.id).strip()
        default_meter = [
            int(mixed_pack.rhythm.default_meter[0]),
            int(mixed_pack.rhythm.default_meter[1]),
        ]
        return {
            "recipe": raw_mix,
            "pack": mixed_pack,
            "pack_id": str(mixed_pack.id),
            "display_name": str(mixed_pack.display_name),
            "base_genre": base_genre,
            "slots": dict(raw_mix.get("slots") or {}) if isinstance(raw_mix.get("slots"), dict) else {},
            "default_bpm": int(round(float(mixed_pack.rhythm.default_bpm))),
            "default_meter": default_meter,
            "production_preset": prod_preset,
            "runtime_spec": spec,
        }
    except Exception:
        return None


def apply_genre_mix_to_score_plan(
    score_plan: Dict[str, Any],
    resolved_mix: Dict[str, Any],
) -> Dict[str, Any]:
    """Bind resolved Role-Slot ``GenreMixRecipeV1`` attributes onto a ``ScorePlanV1`` dict cleanly."""
    patched: Dict[str, Any] = json.loads(json.dumps(score_plan))
    base_genre = str(resolved_mix.get("base_genre") or "").strip()
    if base_genre and (not patched.get("genre") or str(patched.get("genre")).strip().lower() == "auto"):
        patched["genre"] = base_genre

    default_meter = resolved_mix.get("default_meter")
    if (
        isinstance(default_meter, list)
        and len(default_meter) == 2
        and not patched.get("time_signature")
    ):
        patched["time_signature"] = [int(default_meter[0]), int(default_meter[1])]

    spec = resolved_mix.get("runtime_spec")
    if isinstance(spec, dict):
        roles = spec.get("roles") if isinstance(spec.get("roles"), dict) else {}
        forb_inst = list(roles.get("forbidden_instruments") or []) if isinstance(roles, dict) else []
        forb_drums = list(roles.get("forbidden_drums") or []) if isinstance(roles, dict) else []
        if forb_inst or forb_drums:
            constraints = dict(patched.get("constraints") or {}) if isinstance(patched.get("constraints"), dict) else {}
            if forb_inst:
                existing_ai = list(constraints.get("avoid_instruments") or [])
                constraints["avoid_instruments"] = _dedupe_str_list(existing_ai + forb_inst)
            if forb_drums:
                existing_ad = list(constraints.get("avoid_drums") or [])
                constraints["avoid_drums"] = _dedupe_str_list(existing_ad + forb_drums)
            patched["constraints"] = constraints

    prod_preset = str(resolved_mix.get("production_preset") or "").strip()
    if prod_preset:
        mastering = dict(patched.get("mastering") or {}) if isinstance(patched.get("mastering"), dict) else {}
        if not mastering.get("production_preset"):
            mastering["production_preset"] = prod_preset
        patched["mastering"] = mastering

    return patched


_VALID_SCORE_PLAN_TRACK_FIELDS = frozenset(
    {"role", "instrument", "pattern_hint", "octave", "density", "activation"}
)
_AUTO_GENRE_SENTINELS = frozenset(
    {"", "auto", "auto-detect", "auto_detect", "auto (from prompt)", "auto_from_prompt"}
)
_VALID_ORCHESTRAL_STAGE_PRESETS = frozenset({"chamber", "concert", "epic"})
_SCORE_PLAN_KEY_RE = re.compile(r"^[A-G](#|b)?$")


def reconcile_score_plan_overrides(
    score_plan: Dict[str, Any],
    *,
    genre_override: Optional[str] = None,
    bpm_override: Any = None,
    key_override: Optional[str] = None,
    orchestral_stage_preset: Optional[str] = None,
) -> Dict[str, Any]:
    """Reconcile request-level overrides non-destructively onto a ``ScorePlanV1`` copy.

    Applied in ``GenerationWorker._execute_task`` BEFORE ``main.run_generation`` builds
    ``score_plan_context`` so explicit UI/request overrides (``genre_override``,
    ``bpm_override``, ``key_override``, ``orchestral_stage_preset``) are never silently
    dropped by the ScorePlan path while keeping the frozen ``score_plan_v1`` schema
    (``additionalProperties: false``) 100% valid.
    """
    reconciled: Dict[str, Any] = json.loads(json.dumps(score_plan))

    if isinstance(genre_override, str):
        raw_genre = genre_override.strip()
        if raw_genre and raw_genre.lower() not in _AUTO_GENRE_SENTINELS:
            try:
                from ..utils import normalize_genre

                reconciled["genre"] = normalize_genre(raw_genre)
            except Exception:
                reconciled["genre"] = raw_genre.lower().replace("-", "_").replace(" ", "_")

    if bpm_override is not None and not isinstance(bpm_override, bool):
        try:
            bpm_f = float(bpm_override)
            if 30.0 <= bpm_f <= 240.0:
                clamped_bpm = max(30.0, min(220.0, bpm_f))
                reconciled["bpm"] = (
                    int(round(clamped_bpm))
                    if abs(clamped_bpm - round(clamped_bpm)) < 1e-6
                    else round(clamped_bpm, 2)
                )
        except (TypeError, ValueError):
            pass

    if isinstance(key_override, str):
        raw_key = key_override.strip()
        if raw_key:
            key_low = raw_key.lower()
            parsed_root = raw_key
            parsed_mode: Optional[str] = None
            if key_low.endswith(" minor"):
                parsed_root = raw_key[:-6].strip()
                parsed_mode = "minor"
            elif key_low.endswith(" major"):
                parsed_root = raw_key[:-6].strip()
                parsed_mode = "major"
            elif len(raw_key) >= 2 and raw_key.endswith("m"):
                parsed_root = raw_key[:-1].strip()
                parsed_mode = "minor"
            else:
                parsed_mode = "major"
            if parsed_root:
                norm_root = parsed_root[0].upper() + parsed_root[1:]
                if _SCORE_PLAN_KEY_RE.match(norm_root):
                    reconciled["key"] = norm_root
                    if parsed_mode is not None:
                        reconciled["mode"] = parsed_mode

    if isinstance(orchestral_stage_preset, str):
        preset_key = orchestral_stage_preset.strip().lower()
        if preset_key in _VALID_ORCHESTRAL_STAGE_PRESETS:
            raw_influences = reconciled.get("influences")
            influences: List[str] = [
                str(inf).strip()
                for inf in (raw_influences if isinstance(raw_influences, list) else [])
                if str(inf or "").strip()
                and not str(inf).strip().lower().startswith("orchestral_stage:")
            ]
            influences.append(f"orchestral_stage:{preset_key}")
            reconciled["influences"] = influences

    return reconciled


def _format_genre_label(raw_genre: str) -> str:
    cleaned = str(raw_genre or "").strip()
    if not cleaned:
        return ""
    return cleaned.replace("_", " ").replace("-", " ").strip()


def synthesize_prompt_if_blank(request: GenerationRequest) -> str:
    """Return ``request.prompt`` if non-blank, else synthesize a clean musical prompt.

    Belt-and-suspenders server guard (#5) so 1-click generation with an empty or
    whitespace prompt always succeeds using ``genre`` / ``genre_mix``, ``bpm``,
    ``key``/``mode``, ``duration_seconds``/``duration_bars``, and ``vocal_pocket``.
    """
    existing = str(request.prompt or "").strip()
    if existing:
        return request.prompt

    options = request.options if isinstance(request.options, dict) else {}
    resolved_mix = resolve_request_genre_mix(request)

    genre_token = str(request.genre or "").strip()
    if genre_token.lower() in _AUTO_GENRE_SENTINELS:
        genre_token = ""
    if not genre_token and resolved_mix is not None:
        genre_token = str(resolved_mix.get("base_genre") or "").strip()
    if not genre_token and request.reference_genre:
        ref_g = str(request.reference_genre).strip()
        if ref_g.lower() not in _AUTO_GENRE_SENTINELS:
            genre_token = ref_g

    genre_label = _format_genre_label(genre_token)
    parts: List[str] = []
    if genre_label:
        parts.append(f"{genre_label} instrumental")
    else:
        parts.append("modern instrumental groove")

    # Mention Role-Slot genre mix fusion when active
    if resolved_mix is not None:
        raw_slots = resolved_mix.get("slots")
        if isinstance(raw_slots, dict) and raw_slots:
            slot_bits = [
                f"{_format_genre_label(str(g))} {str(slot).strip()}"
                for slot, g in list(raw_slots.items())[:3]
                if str(g or "").strip() and str(g).strip().lower() != genre_token.lower()
            ]
            if slot_bits:
                parts.append("with " + " and ".join(slot_bits))

    # Effective BPM
    eff_bpm = 0
    for candidate_bpm in (
        options.get("bpm"),
        request.bpm,
        request.reference_bpm,
        resolved_mix.get("default_bpm") if resolved_mix is not None else None,
    ):
        if isinstance(candidate_bpm, (int, float)) and not isinstance(candidate_bpm, bool):
            b_int = int(round(float(candidate_bpm)))
            if 40 <= b_int <= 240:
                eff_bpm = b_int
                break
    if eff_bpm > 0:
        parts.append(f"at {eff_bpm} bpm")

    # Optional key / mode
    key_str = str(request.key or request.reference_key or "").strip()
    mode_str = str(request.mode or "").strip()
    if key_str:
        parts.append(f"in {key_str} {mode_str}".strip())

    # Duration hint (seconds preferred over bars)
    dur_sec: Optional[float] = None
    for raw_sec in (request.duration_seconds, options.get("duration_seconds")):
        if isinstance(raw_sec, (int, float)) and not isinstance(raw_sec, bool) and float(raw_sec) > 0:
            dur_sec = float(raw_sec)
            break
    if dur_sec is not None:
        rounded_sec = int(round(dur_sec))
        if rounded_sec >= 60 and rounded_sec % 60 == 0:
            mins = rounded_sec // 60
            parts.append(f"{mins} minute arrangement")
        else:
            parts.append(f"{rounded_sec} second arrangement")
    elif isinstance(request.duration_bars, int) and request.duration_bars > 0:
        parts.append(f"{request.duration_bars} bars")

    # Vocal pocket hint
    vp_enabled, _ = extract_request_vocal_pocket(request)
    if vp_enabled:
        parts.append("with vocal pocket headroom")

    return " ".join(parts).strip()


def _merge_vocal_pocket_track_updates(
    score_plan: Dict[str, Any],
    raw_patch: Dict[str, Any],
) -> Dict[str, Any]:
    """Safely merge ONLY valid ``ScorePlanV1`` track updates from a vocal pocket patch.

    Never copies partial-patch metadata keys (``modified_tracks``, ``vocal_pocket_bars``,
    ``call_response_gap_bars``, ``target_headroom_db``) onto the ``ScorePlanV1`` root and
    strictly validates the merged plan with ``ScorePlanV1.model_validate(...)``.
    """
    from apollo_colab_kit.schemas.score_plan import ScorePlanV1

    merged: Dict[str, Any] = json.loads(json.dumps(score_plan))
    existing_tracks = merged.get("tracks")
    patch_tracks = raw_patch.get("tracks")

    section_names: List[str] = [
        str(s.get("name") or s.get("type") or "")
        for s in (merged.get("sections") or [])
        if isinstance(s, dict) and str(s.get("name") or s.get("type") or "").strip()
    ]

    if isinstance(existing_tracks, list) and isinstance(patch_tracks, list) and patch_tracks:
        # Build lookup maps for safe matching when patch order or length differs
        def _apply_track_fields(dst: Dict[str, Any], src: Dict[str, Any]) -> None:
            for key in ("density", "pattern_hint", "octave", "activation"):
                if key not in src or src[key] is None:
                    continue
                if key == "density":
                    raw_d = src["density"]
                    if isinstance(raw_d, (int, float)) and not isinstance(raw_d, bool):
                        dst["density"] = round(max(0.0, min(1.0, float(raw_d))), 3)
                elif key == "pattern_hint":
                    hint = str(src["pattern_hint"]).strip()
                    if hint:
                        dst["pattern_hint"] = hint
                elif key == "octave":
                    raw_o = src["octave"]
                    if isinstance(raw_o, int) and not isinstance(raw_o, bool):
                        dst["octave"] = raw_o
                elif key == "activation" and isinstance(src["activation"], list):
                    valid_act = [
                        {"section": str(a["section"]), "active": bool(a["active"])}
                        for a in src["activation"]
                        if isinstance(a, dict) and "section" in a and "active" in a
                    ]
                    if valid_act:
                        dst["activation"] = valid_act

            # Convert optional non-schema `active_sections` helper into valid `activation` entries
            raw_active_secs = src.get("active_sections")
            if isinstance(raw_active_secs, list) and section_names:
                active_lower = {str(x).strip().lower() for x in raw_active_secs if str(x or "").strip()}
                dst["activation"] = [
                    {"section": s_name, "active": s_name.lower() in active_lower}
                    for s_name in section_names
                ]

            # Strip any accidental extra keys not allowed by frozen ScorePlanTrackV1
            for extra_k in list(dst.keys()):
                if extra_k not in _VALID_SCORE_PLAN_TRACK_FIELDS:
                    dst.pop(extra_k, None)

        same_length = len(existing_tracks) == len(patch_tracks)
        for idx, p_trk in enumerate(patch_tracks):
            if not isinstance(p_trk, dict):
                continue
            p_role = str(p_trk.get("role") or "").strip().lower()
            p_inst = str(p_trk.get("instrument") or "").strip().lower()

            target_trk: Optional[Dict[str, Any]] = None
            if same_length and isinstance(existing_tracks[idx], dict):
                cand = existing_tracks[idx]
                c_role = str(cand.get("role") or "").strip().lower()
                c_inst = str(cand.get("instrument") or "").strip().lower()
                if (not p_role or c_role == p_role) and (not p_inst or c_inst == p_inst):
                    target_trk = cand

            if target_trk is None:
                for cand in existing_tracks:
                    if not isinstance(cand, dict):
                        continue
                    c_role = str(cand.get("role") or "").strip().lower()
                    c_inst = str(cand.get("instrument") or "").strip().lower()
                    if p_role and p_inst and c_role == p_role and c_inst == p_inst:
                        target_trk = cand
                        break
            if target_trk is None and p_role:
                for cand in existing_tracks:
                    if not isinstance(cand, dict):
                        continue
                    if str(cand.get("role") or "").strip().lower() == p_role:
                        target_trk = cand
                        break

            if target_trk is not None:
                _apply_track_fields(target_trk, p_trk)

    validated = ScorePlanV1.model_validate(merged)
    return validated.to_schema_dict()


def apply_vocal_pocket_carving(
    request: GenerationRequest,
    *,
    score_plan: Optional[Dict[str, Any]] = None,
    genre_id: str = "",
    bpm: float = 120.0,
    time_signature: Tuple[int, int] = (4, 4),
    total_bars: Optional[int] = None,
) -> Tuple[Optional[Dict[str, Any]], Optional[Dict[str, Any]]]:
    """Apply proactive ``VocalPocketConfig`` space carving when ``vocal_pocket`` is enabled.

    Returns ``(validated_merged_score_plan_or_original, compact_vocal_pocket_metadata_or_none)``.
    Never replaces the full ``ScorePlanV1`` with a partial patch dict and never raises so
    vocal-pocket orchestration cannot break generation.
    """
    enabled, raw_cfg = extract_request_vocal_pocket(request)
    if not enabled:
        return score_plan, None

    try:
        from ..agent_runtime.vocal_orchestrator import (
            VocalPocketConfig,
            orchestrate_vocal_overdub,
        )

        cfg = VocalPocketConfig.from_raw(raw_cfg if raw_cfg is not None else True)
        if not cfg.enabled:
            return score_plan, None

        eff_genre = str(genre_id or request.genre or "pop").strip() or "pop"
        if eff_genre.lower() in ("auto", "auto-detect", "auto_detect"):
            eff_genre = "pop"
        eff_bpm = float(bpm) if bpm and float(bpm) > 0 else float(request.bpm or 120.0)
        if request.key and not cfg.key_hint:
            cfg.key_hint = f"{request.key} {request.mode}".strip()

        orch = orchestrate_vocal_overdub(
            wav_path=None,
            genre_id=eff_genre,
            bpm=eff_bpm,
            time_signature=time_signature,
            total_bars=total_bars,
            score_plan=score_plan,
            vocal_pocket=cfg,
        )

        raw_patch = orch.get("score_plan_patch")
        patch_dict: Optional[Dict[str, Any]] = raw_patch if isinstance(raw_patch, dict) else None

        patched_plan = score_plan
        if isinstance(score_plan, dict) and patch_dict is not None:
            patched_plan = _merge_vocal_pocket_track_updates(score_plan, patch_dict)

        raw_analysis = orch.get("vocal_analysis")
        analysis: Dict[str, Any] = raw_analysis if isinstance(raw_analysis, dict) else {}
        active_bars = list(analysis.get("active_vocal_bars") or [])
        gap_bars = list(analysis.get("breath_gap_bars") or [])

        modified_tracks = (
            list(patch_dict.get("modified_tracks") or [])
            if patch_dict is not None and isinstance(patch_dict.get("modified_tracks"), list)
            else []
        )
        vocal_pocket_bars = (
            list(patch_dict.get("vocal_pocket_bars") or [])
            if patch_dict is not None and isinstance(patch_dict.get("vocal_pocket_bars"), list)
            else active_bars
        )
        call_response_gap_bars = (
            list(patch_dict.get("call_response_gap_bars") or [])
            if patch_dict is not None and isinstance(patch_dict.get("call_response_gap_bars"), list)
            else gap_bars
        )
        target_headroom_db = (
            patch_dict.get("target_headroom_db")
            if patch_dict is not None and patch_dict.get("target_headroom_db") is not None
            else cfg.target_headroom_db
        )

        meta: Dict[str, Any] = {
            "enabled": True,
            "mode": str(orch.get("mode") or "vocal_ready"),
            "config": cfg.to_dict(),
            "headroom_score": orch.get("headroom_score"),
            "collision_score": orch.get("collision_score"),
            "active_vocal_bars": active_bars,
            "breath_gap_bars": gap_bars,
            "modified_tracks": modified_tracks,
            "vocal_pocket_bars": vocal_pocket_bars,
            "call_response_gap_bars": call_response_gap_bars,
            "target_headroom_db": target_headroom_db,
            "daw_actions": list(orch.get("daw_actions") or []),
            "summary": str(orch.get("summary") or ""),
        }
        return patched_plan, meta
    except Exception:
        return score_plan, None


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

    effective_prompt = synthesize_prompt_if_blank(request)

    # TASK 3: Determine BPM override - if user's prompt explicitly names a BPM (e.g. "96 bpm"),
    # respect it unless an explicit options["bpm"] override was set; otherwise fall back to request.bpm / reference_bpm.
    prompt_explicit_bpm = None
    if effective_prompt:
        import re as _re
        _bpm_match = _re.search(r"\b(\d{2,3})\s*bpm\b", str(effective_prompt), flags=_re.IGNORECASE)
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

    # Slice 6.5: Resolve optional Role-Slot GenreMixRecipeV1 cleanly into base genre / BPM / preset
    resolved_mix = resolve_request_genre_mix(request)
    if resolved_mix is not None:
        if genre_override is None and resolved_mix.get("base_genre"):
            genre_override = str(resolved_mix["base_genre"])
        if bpm_override is None and resolved_mix.get("default_bpm"):
            try:
                mix_bpm = int(resolved_mix["default_bpm"])
                if 40 <= mix_bpm <= 240:
                    bpm_override = mix_bpm
            except (TypeError, ValueError):
                pass
        if production_preset_opt is None and resolved_mix.get("production_preset"):
            production_preset_opt = str(resolved_mix["production_preset"])

    effective_duration_bars = resolve_effective_duration_bars(
        request,
        bpm_override=bpm_override,
        genre_override=genre_override,
        for_neural_planner=False,
    )

    kwargs = {
        "prompt": effective_prompt,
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
        frontier_planner_fn: Optional[Callable[..., Optional[Dict[str, Any]]]] = None,
        max_retained_tasks: int = DEFAULT_MAX_RETAINED_TASKS,
    ):
        """
        Initialize the generation worker.
        
        Args:
            max_workers: Maximum concurrent generations (default 1)
            progress_callback: Called with (step, percent, message)
            completion_callback: Called with GenerationResult on completion
            error_callback: Called with (error_code, message) on error
            neural_planner: Optional ApolloNeuralPlanner (auto-configured from env when omitted)
            frontier_planner_fn: Optional injectable hook overriding ``plan_score_with_provider``
            max_retained_tasks: Bounded cap on retained terminal task records in memory
        """
        self.max_workers = max_workers
        self.progress_callback = progress_callback
        self.completion_callback = completion_callback
        self.error_callback = error_callback
        self._neural_planner: Optional[ApolloNeuralPlanner] = neural_planner
        self._frontier_planner_fn: Optional[Callable[..., Optional[Dict[str, Any]]]] = frontier_planner_fn
        self._max_retained_tasks = max(1, int(max_retained_tasks))
        
        self._executor = ThreadPoolExecutor(
            max_workers=max_workers,
            thread_name_prefix="MusicGen-"
        )
        self._tasks: "OrderedDict[str, Task]" = OrderedDict()
        self._lock = threading.Lock()
        self._current_task_id: Optional[str] = None
        self._shutdown_requested = False

    def _prune_completed_tasks_locked(self) -> int:
        """Evict oldest terminal tasks above ``self._max_retained_tasks``.

        Caller must hold ``self._lock``. Never evicts ``PENDING``, ``RUNNING``,
        or the active ``_current_task_id`` entry.
        """
        terminal_ids = [
            tid
            for tid, task in self._tasks.items()
            if task.status in (TaskStatus.COMPLETED, TaskStatus.FAILED, TaskStatus.CANCELLED)
            and tid != self._current_task_id
        ]
        excess = len(terminal_ids) - self._max_retained_tasks
        if excess <= 0:
            return 0
        evicted = 0
        for tid in terminal_ids[:excess]:
            removed = self._tasks.pop(tid, None)
            if removed is not None:
                removed.future = None
                evicted += 1
        return evicted

    @staticmethod
    def _scrub_completed_task(task: Task) -> None:
        """Release ``Future`` references and strip giant base64 blobs on terminal tasks."""
        task.future = None
        req = task.request
        if req is not None:
            if isinstance(req.options, dict) and req.options:
                req.options = strip_large_base64_blobs(req.options)
            if isinstance(req.score_plan, dict) and req.score_plan:
                req.score_plan = strip_large_base64_blobs(req.score_plan)
        res = task.result
        if res is not None and isinstance(res.metadata, dict) and res.metadata:
            res.metadata = strip_large_base64_blobs(res.metadata)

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
        fallback_from_label: str = "",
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

        resolved_mix = resolve_request_genre_mix(task.request)
        effective_genre = task.request.genre or task.request.reference_genre
        if (not effective_genre or effective_genre.strip().lower() in ("auto", "auto-detect", "auto_detect")) and resolved_mix is not None:
            effective_genre = str(resolved_mix.get("base_genre") or "")

        effective_bpm = int(task.request.bpm or task.request.reference_bpm or 0)
        if effective_bpm <= 0 and resolved_mix is not None:
            effective_bpm = int(resolved_mix.get("default_bpm") or 0)

        planner = self._get_neural_planner()
        probe_info = planner.probe(mode_override=mode_override)
        gemma_loaded = bool(
            isinstance(probe_info, dict)
            and probe_info.get("ready")
            and str(probe_info.get("transport") or "") in ("local_llama_server", "local_gguf", "remote_http")
        )
        if not gemma_loaded:
            if fallback_from_label:
                progress_cb("planning", 0.04, f"{fallback_from_label} unavailable; falling back to Apollo Local...")
            else:
                progress_cb("planning", 0.03, "Planning score with Apollo Local...")

        def _truthful_local_progress(step: str, percent: float, message: str) -> None:
            msg_str = str(message or "")
            if not gemma_loaded and "apollo gemma 4" in msg_str.lower():
                msg_str = "Planning score with Apollo Local..."
            if fallback_from_label and msg_str.lower().startswith("planning score with "):
                target_desc = msg_str[len("Planning score with ") :]
                msg_str = f"{fallback_from_label} unavailable; falling back to {target_desc}"
            progress_cb(step, percent, msg_str)

        # Preserve Gemma 4's multi-section bar count unless user/prompt requested an explicit duration
        resolved_bars = resolve_effective_duration_bars(
            task.request,
            bpm_override=effective_bpm or None,
            genre_override=(effective_genre or None),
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
            prompt=synthesize_prompt_if_blank(task.request),
            genre=effective_genre,
            bpm=effective_bpm,
            key=task.request.key or task.request.reference_key,
            mode=task.request.mode,
            duration_bars=explicit_bars,
            duration_seconds=req_dur_sec,
            explicit_duration=explicit_flag,
            seed=seed,
            mode_override=mode_override,
            progress_callback=_truthful_local_progress,
        )
        return outcome.score_plan, outcome.diagnostics

    def _plan_with_frontier_provider(
        self,
        task: Task,
        *,
        planner_provider: str,
        planner_label: str = "",
        progress_cb: Optional[ProgressCallback] = None,
        resolved_mix: Optional[Dict[str, Any]],
        kwargs: Dict[str, Any],
    ) -> Optional[Dict[str, Any]]:
        """Invoke the configured Frontier ACP / BYOK one-shot planner safely."""
        try:
            import inspect

            frontier_fn = self._frontier_planner_fn
            if frontier_fn is None:
                from ..agent_bridge import plan_score_with_provider

                frontier_fn = plan_score_with_provider

            effective_genre = str(
                kwargs.get("genre_override")
                or (resolved_mix.get("base_genre") if resolved_mix is not None else "")
                or task.request.genre
                or task.request.reference_genre
                or ""
            ).strip()
            raw_bpm = kwargs.get("bpm_override") or task.request.bpm or task.request.reference_bpm or 0
            effective_bpm = int(raw_bpm) if int(raw_bpm or 0) > 0 else None
            effective_key = str(
                kwargs.get("key_override")
                or task.request.key
                or task.request.reference_key
                or ""
            ).strip()
            raw_bars = kwargs.get("duration_bars")
            effective_bars = int(raw_bars) if (raw_bars is not None and int(raw_bars) > 0) else None

            call_kwargs: Dict[str, Any] = {
                "genre": effective_genre,
                "bpm": effective_bpm,
                "key": effective_key,
                "duration_bars": effective_bars,
            }
            try:
                sig = inspect.signature(frontier_fn)
                has_var_kw = any(
                    p.kind == inspect.Parameter.VAR_KEYWORD for p in sig.parameters.values()
                )
                if has_var_kw or "progress_callback" in sig.parameters:
                    call_kwargs["progress_callback"] = progress_cb
                if has_var_kw or "provider_label" in sig.parameters:
                    call_kwargs["provider_label"] = planner_label
            except Exception:
                pass

            return frontier_fn(
                planner_provider,
                synthesize_prompt_if_blank(task.request),
                **call_kwargs,
            )
        except Exception:
            return None

    def _resolve_score_plan_for_task(
        self,
        task: Task,
        progress_cb: ProgressCallback,
        *,
        resolved_mix: Optional[Dict[str, Any]],
        kwargs: Dict[str, Any],
    ) -> Tuple[Optional[Dict[str, Any]], Dict[str, Any]]:
        """Route ScorePlanV1 planning to Frontier ACP/BYOK or Apollo Local with truthful progress."""
        req_options = task.request.options if isinstance(task.request.options, dict) else {}
        planner_provider = str(req_options.get("planner_provider") or "").strip().lower()
        planner_label = str(req_options.get("planner_provider_label") or "").strip()
        is_frontier_planner = (
            bool(planner_provider)
            and planner_provider not in ("apollo_local", "local", "default")
            and task.request.score_plan is None
            and not req_options.get("regeneration")
        )

        display_provider = planner_label or planner_provider
        if is_frontier_planner:
            progress_cb(
                "planning",
                0.03,
                f"Planning score with {display_provider}...",
            )
            frontier_res = self._plan_with_frontier_provider(
                task,
                planner_provider=planner_provider,
                planner_label=display_provider,
                progress_cb=progress_cb,
                resolved_mix=resolved_mix,
                kwargs=kwargs,
            )
            if isinstance(frontier_res, dict) and isinstance(frontier_res.get("score_plan"), dict):
                diag: Dict[str, Any] = {
                    "mode": "frontier_provider",
                    "attempted": True,
                    "used": True,
                    "fallback_used": False,
                    "transport": "frontier_bridge",
                    "provider": str(frontier_res.get("provider") or planner_provider),
                    "provider_label": display_provider,
                    "skip_reason": None,
                    "error_message": None,
                }
                if isinstance(frontier_res.get("custom_motifs"), dict):
                    diag["custom_motifs"] = frontier_res["custom_motifs"]
                if isinstance(frontier_res.get("synth_macros"), dict):
                    diag["synth_macros"] = frontier_res["synth_macros"]
                return frontier_res["score_plan"], diag

            progress_cb(
                "planning",
                0.04,
                f"{display_provider} unavailable; falling back to Apollo Local...",
            )

        resolved_plan, neural_diag = self._resolve_neural_score_plan(
            task,
            progress_cb,
            seed=kwargs.get("seed"),
            fallback_from_label=display_provider if is_frontier_planner else "",
        )
        if is_frontier_planner and isinstance(neural_diag, dict):
            neural_diag = dict(neural_diag)
            neural_diag["frontier_attempted"] = True
            neural_diag["frontier_provider"] = planner_provider
            neural_diag["frontier_provider_label"] = planner_label or planner_provider
            neural_diag["frontier_fallback"] = True
        return resolved_plan, neural_diag
    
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
            self._tasks.move_to_end(task_id)
            self._prune_completed_tasks_locked()
        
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
                    self._scrub_completed_task(task)
                    if task.id in self._tasks:
                        self._tasks.move_to_end(task.id)
                    self._prune_completed_tasks_locked()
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
        _reclaim_job_memory(
            reason="worker_shutdown",
            release_prompt_parser_service=True,
        )
    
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

        # Track heavy transient locals so ``finally`` can release them before GC.
        kwargs: Any = None
        resolved_mix: Any = None
        resolved_plan: Any = None
        neural_diag: Any = None
        carved_plan: Any = None
        vocal_pocket_meta: Any = None
        validated_custom_motifs: Any = None
        validated_synth_macros: Any = None
        motif_diagnostics: Any = None
        results: Any = None
        render_diagnostics: Any = None
        audio_audit: Any = None
        takes_data: Any = None
        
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
                norm_step = str(step or "").strip()
                try:
                    pct = float(percent)
                except (TypeError, ValueError):
                    pct = 0.0
                # Slice 22.2: Clamp premature >= 0.99 / "complete" progress from
                # run_generation() / regenerate_section() so the modal never stalls at
                # 99% while post-render audit and section finalization are still running.
                if pct >= 0.99 or norm_step.lower() == GenerationStep.COMPLETE:
                    self._report_progress(
                        "finalizing",
                        0.94,
                        "Auditing & finalizing mix...",
                    )
                    return
                self._report_progress(norm_step or step, pct, message)
            
            # Prepare arguments (Slice 7 #5: belt-and-suspenders empty-prompt synthesis)
            prompt_was_blank = not str(task.request.prompt or "").strip()
            if prompt_was_blank:
                task.request.prompt = synthesize_prompt_if_blank(task.request)

            output_dir = task.request.output_dir or str(
                Path(__file__).parent.parent.parent / "output"
            )

            kwargs = build_run_generation_kwargs(
                request=task.request,
                output_dir=output_dir,
                progress_callback=progress_with_cancel_check,
            )

            # Slice 6.5: Resolve optional Role-Slot GenreMixRecipeV1 via genre_pack_adapter
            resolved_mix = resolve_request_genre_mix(task.request)

            # Slice 12 / Phase C: Route Frontier ACP/BYOK or Apollo Local ScorePlanV1 planning
            resolved_plan, neural_diag = self._resolve_score_plan_for_task(
                task,
                progress_with_cancel_check,
                resolved_mix=resolved_mix,
                kwargs=kwargs,
            )

            if resolved_plan is not None:
                kwargs["score_plan"] = resolved_plan
                # Prevent legacy Ethiopian agent overlay from duplicating SOT binder tracks
                if "use_agents" not in kwargs:
                    kwargs["use_agents"] = False

            # Apply Role-Slot GenreMix binding onto active ScorePlan when present
            if resolved_mix is not None and isinstance(kwargs.get("score_plan"), dict):
                kwargs["score_plan"] = apply_genre_mix_to_score_plan(
                    kwargs["score_plan"],
                    resolved_mix,
                )

            # Slice 20B: Reconcile request-level overrides non-destructively onto active
            # ScorePlan BEFORE vocal pocket carving & run_generation build score_plan_context.
            if isinstance(kwargs.get("score_plan"), dict):
                kwargs["score_plan"] = reconcile_score_plan_overrides(
                    kwargs["score_plan"],
                    genre_override=kwargs.get("genre_override"),
                    bpm_override=kwargs.get("bpm_override"),
                    key_override=kwargs.get("key_override"),
                    orchestral_stage_preset=kwargs.get("orchestral_stage_preset"),
                )

            # Slice 6.5: Proactive VocalPocketConfig space carving when vocal_pocket is active
            eff_ts: Tuple[int, int] = (4, 4)
            if resolved_mix is not None and isinstance(resolved_mix.get("default_meter"), list) and len(resolved_mix["default_meter"]) == 2:
                eff_ts = (int(resolved_mix["default_meter"][0]), int(resolved_mix["default_meter"][1]))
            elif isinstance(kwargs.get("score_plan"), dict):
                raw_plan_ts = kwargs["score_plan"].get("time_signature")
                if isinstance(raw_plan_ts, (list, tuple)) and len(raw_plan_ts) == 2:
                    try:
                        eff_ts = (int(raw_plan_ts[0]), int(raw_plan_ts[1]))
                    except (TypeError, ValueError):
                        eff_ts = (4, 4)

            carved_plan, vocal_pocket_meta = apply_vocal_pocket_carving(
                task.request,
                score_plan=kwargs.get("score_plan") if isinstance(kwargs.get("score_plan"), dict) else None,
                genre_id=str(kwargs.get("genre_override") or task.request.genre or ""),
                bpm=float(kwargs.get("bpm_override") or task.request.bpm or 120.0),
                time_signature=eff_ts,
                total_bars=int(kwargs["duration_bars"]) if kwargs.get("duration_bars") else None,
            )
            if carved_plan is not None:
                kwargs["score_plan"] = carved_plan

            # Check for cancellation after neural planning
            if task.cancel_requested:
                raise InterruptedError("Generation cancelled by user")

            # Execute true bar-range / track-scoped sectional regeneration when a
            # source MIDI arrangement exists; otherwise fall back to full generation.
            req_options = task.request.options if isinstance(task.request.options, dict) else {}
            source_midi = str(req_options.get("source_midi") or "").strip()
            is_sectional_regen = bool(
                req_options.get("regeneration") and source_midi and Path(source_midi).is_file()
            )

            # Slice 11: Resolve & validate custom_motifs + synth_macros from Frontier ACP
            # (`request.options`) or Apollo Local (`neural_diag`), with prompt-aware macro fallback.
            validated_custom_motifs, validated_synth_macros, motif_diagnostics = self._resolve_coproducer_sidecars(
                task.request,
                score_plan=kwargs.get("score_plan") if isinstance(kwargs.get("score_plan"), dict) else None,
                neural_diag=neural_diag if isinstance(neural_diag, dict) else {},
                effective_genre=str(
                    kwargs.get("genre_override")
                    or (resolved_mix.get("base_genre") if resolved_mix is not None else "")
                    or task.request.genre
                    or ""
                ),
                is_sectional_regen=is_sectional_regen,
            )

            if is_sectional_regen:
                from .section_regenerator import regenerate_section

                start_bar = int(req_options.get("start_bar", 0) or 0)
                end_bar = int(req_options.get("end_bar", start_bar + max(1, int(task.request.duration_bars or 4))) or (start_bar + 4))
                target_tracks = req_options.get("target_tracks") or []
                critique_md = str(
                    req_options.get("critique_markdown")
                    or req_options.get("opinion_markdown")
                    or ""
                ).strip() or None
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
                    critique_markdown=critique_md,
                    options=req_options,
                )
            else:
                # Execute full generation wrapped in ContextVar custom-motif binding (zero monolith edits!)
                from contextlib import nullcontext

                motif_ctx: Any = nullcontext()
                try:
                    from .. import score_plan_binder as _spb

                    use_cm_fn = getattr(_spb, "use_custom_motifs", None)
                    if callable(use_cm_fn):
                        motif_ctx = use_cm_fn(validated_custom_motifs)
                except Exception:
                    motif_ctx = nullcontext()

                with motif_ctx:
                    results = run_generation(**kwargs)
            
            # Build result
            duration = time.time() - start_time
            render_diagnostics = extract_render_report_result_diagnostics(results)
            audit_target_genre = str(
                results.get("genre")
                or kwargs.get("genre_override")
                or (resolved_mix.get("base_genre") if resolved_mix is not None else "")
                or task.request.genre
                or ""
            )
            # Canonical 1-based inclusive sections populated directly from ScorePlanV1 / Arrangement
            regen_info = results.get("regeneration") if isinstance(results.get("regeneration"), dict) else None
            skip_audio_audit = bool(
                regen_info is not None
                and str(regen_info.get("audio_render_mode") or "").strip().lower() == "windowed_splice"
            )
            if task.cancel_requested:
                raise InterruptedError("Generation cancelled by user")
            self._report_progress(
                "auditing_audio",
                0.96,
                "Auditing rendered mix..." if not skip_audio_audit else "Finalizing rendered audio...",
            )
            audio_audit = (
                None
                if skip_audio_audit
                else run_post_render_audio_audit(
                    str(results.get("audio") or ""),
                    audit_target_genre,
                )
            )
            fallback_total_bars = (
                int(regen_info["total_bars"])
                if regen_info and isinstance(regen_info.get("total_bars"), (int, float)) and int(regen_info["total_bars"]) > 0
                else (
                    int(kwargs["duration_bars"])
                    if isinstance(kwargs.get("duration_bars"), (int, float)) and int(kwargs["duration_bars"]) > 0
                    else None
                )
            )
            self._report_progress(
                "finalizing",
                0.98,
                "Finalizing arrangement & metadata...",
            )
            normalized_sections = normalize_result_sections(
                results.get("sections"),
                score_plan=(
                    kwargs.get("score_plan")
                    if (not is_sectional_regen and isinstance(kwargs.get("score_plan"), dict))
                    else None
                ),
                total_bars=fallback_total_bars,
                midi_path=str(results.get("midi") or ""),
                genre=audit_target_genre,
            )
            results["sections"] = normalized_sections
            _persist_normalized_sections_to_project_metadata(
                results.get("project_metadata"),
                results.get("midi"),
                normalized_sections,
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
                "sections": normalized_sections,
                "orchestral_stage_preset": results.get("orchestral_stage_preset", ""),
                "orchestral_stage_preset_resolved": results.get("orchestral_stage_preset_resolved", ""),
                "neural_planner": neural_diag,
            }
            if regen_info is not None:
                result_metadata["regeneration"] = dict(regen_info)
            if isinstance(neural_diag, dict) and isinstance(neural_diag.get("verifier_diagnostic"), dict):
                result_metadata["verifier_diagnostic"] = neural_diag["verifier_diagnostic"]
            if audio_audit is not None:
                result_metadata["audio_audit"] = audio_audit
            if resolved_mix is not None:
                result_metadata["genre_mix"] = {
                    "pack_id": resolved_mix["pack_id"],
                    "display_name": resolved_mix["display_name"],
                    "base_genre": resolved_mix["base_genre"],
                    "slots": resolved_mix["slots"],
                    "default_bpm": resolved_mix["default_bpm"],
                    "default_meter": resolved_mix["default_meter"],
                }
            if vocal_pocket_meta is not None:
                result_metadata["vocal_pocket"] = vocal_pocket_meta
                result_metadata["vocal_pocket_metadata"] = {
                    "modified_tracks": list(vocal_pocket_meta.get("modified_tracks") or []),
                    "vocal_pocket_bars": list(vocal_pocket_meta.get("vocal_pocket_bars") or []),
                    "call_response_gap_bars": list(vocal_pocket_meta.get("call_response_gap_bars") or []),
                    "target_headroom_db": vocal_pocket_meta.get("target_headroom_db"),
                }
            if prompt_was_blank:
                result_metadata["synthesized_prompt"] = task.request.prompt
            if validated_synth_macros is not None:
                result_metadata["synth_macros"] = validated_synth_macros
            if motif_diagnostics is not None:
                result_metadata["motif_diagnostics"] = motif_diagnostics

            regenerated_bars: Optional[List[int]] = None
            regenerated_tracks: List[str] = []
            if isinstance(results.get("regenerated_bars"), list) and len(results["regenerated_bars"]) >= 2:
                regenerated_bars = [int(results["regenerated_bars"][0]), int(results["regenerated_bars"][1])]
            elif regen_info is not None and "start_bar" in regen_info and "end_bar" in regen_info:
                sb0 = max(0, int(regen_info["start_bar"]))
                eb0 = max(sb0 + 1, int(regen_info["end_bar"]))
                regenerated_bars = [sb0 + 1, eb0]
            if isinstance(results.get("regenerated_tracks"), list):
                regenerated_tracks = [str(t) for t in results["regenerated_tracks"] if str(t or "").strip()]
            elif regen_info is not None and isinstance(regen_info.get("tracks"), list):
                regenerated_tracks = [str(t) for t in regen_info["tracks"] if str(t or "").strip()]

            changed_note_count: Optional[int] = None
            raw_changed = results.get("changed_note_count")
            if raw_changed is None and regen_info is not None:
                raw_changed = regen_info.get("changed_note_count")
            if raw_changed is not None:
                try:
                    changed_note_count = max(0, int(raw_changed))
                except (TypeError, ValueError):
                    changed_note_count = None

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
                sections=normalized_sections,
                regenerated_bars=regenerated_bars,
                regenerated_tracks=regenerated_tracks,
                changed_note_count=changed_note_count,
                synth_macros=validated_synth_macros,
                motif_diagnostics=motif_diagnostics,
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
            # Drop large transient references before cyclic GC runs
            kwargs = None
            resolved_mix = None
            resolved_plan = None
            neural_diag = None
            carved_plan = None
            vocal_pocket_meta = None
            validated_custom_motifs = None
            validated_synth_macros = None
            motif_diagnostics = None
            results = None
            render_diagnostics = None
            audio_audit = None
            takes_data = None
            self._scrub_completed_task(task)
            with self._lock:
                if task.id in self._tasks:
                    self._tasks.move_to_end(task.id)
                self._prune_completed_tasks_locked()
            _reclaim_job_memory(
                reason="generation_task",
                release_prompt_parser_service=True,
            )
    
    def _resolve_coproducer_sidecars(
        self,
        request: GenerationRequest,
        *,
        score_plan: Optional[Dict[str, Any]],
        neural_diag: Dict[str, Any],
        effective_genre: str,
        is_sectional_regen: bool = False,
    ) -> Tuple[Optional[Dict[str, Any]], Optional[Dict[str, Any]], Optional[Dict[str, Any]]]:
        """Resolve & validate ``custom_motifs_v1`` and ``synth_macros_v1`` sidecars cleanly.

        Precedence:
        1. Explicit ``request.options["custom_motifs"]`` / ``request.options["synth_macros"]``
           (from Frontier ACP ``author_score_plan`` or caller overrides).
        2. Local planner output in ``neural_diag["custom_motifs"]`` / ``neural_diag["synth_macros"]``.
        3. Deterministic prompt-driven ``synthesize_prompt_driven_motifs`` fallback (for full
           generations with a non-empty prompt) when neither supplied valid ``custom_motifs``.
        4. Deterministic prompt-aware ``synthesize_default_synth_macros`` fallback (for full
           generations) when neither supplied valid ``synth_macros``.
        """
        options = request.options if isinstance(request.options, dict) else {}

        from ..agent_runtime.daw_tools import (
            sanitize_and_validate_custom_motifs,
            sanitize_and_validate_synth_macros,
        )
        from .neural_planner import (
            synthesize_default_synth_macros,
            synthesize_prompt_driven_motifs,
        )

        eff_key = str((score_plan or {}).get("key") or request.key or request.reference_key or "C")
        eff_mode = str((score_plan or {}).get("mode") or request.mode or "minor")
        eff_genre = str((score_plan or {}).get("genre") or effective_genre or request.genre or "")
        chord_symbols = [
            str(cm.get("chord"))
            for cm in ((score_plan or {}).get("chord_map") or [])
            if isinstance(cm, dict) and cm.get("chord")
        ]

        # 1. Custom Motifs (request.options wins over neural_diag, then prompt-driven Apollo Local fallback)
        validated_cm: Optional[Dict[str, Any]] = None
        motif_diag: Optional[Dict[str, Any]] = None
        cm_from_options = options.get("custom_motifs")
        cm_from_neural = neural_diag.get("custom_motifs") if isinstance(neural_diag, dict) else None
        raw_cm = cm_from_options if cm_from_options is not None else cm_from_neural
        if raw_cm is not None:
            validated_cm, motif_diag, cm_warns = sanitize_and_validate_custom_motifs(
                raw_cm,
                key=eff_key,
                mode=eff_mode,
                chord_symbols=chord_symbols,
                genre=eff_genre,
            )
            if motif_diag is None and isinstance(neural_diag.get("motif_diagnostics"), dict) and cm_from_options is None:
                motif_diag = dict(neural_diag["motif_diagnostics"])
            if cm_warns:
                motif_diag = dict(motif_diag) if isinstance(motif_diag, dict) else {}
                motif_diag["warnings"] = list(cm_warns)
        elif isinstance(neural_diag.get("motif_diagnostics"), dict):
            motif_diag = dict(neural_diag["motif_diagnostics"])

        prompt_clean = str(request.prompt or "").strip()
        if validated_cm is None and not is_sectional_regen and prompt_clean:
            try:
                raw_seed = (
                    options.get("seed")
                    if options.get("seed") is not None
                    else (
                        (score_plan or {}).get("seed")
                        if isinstance(score_plan, dict) and (score_plan or {}).get("seed") is not None
                        else (neural_diag.get("variation_seed") if isinstance(neural_diag, dict) else None)
                    )
                )
                eff_seed: Optional[int] = None
                if isinstance(raw_seed, int) and not isinstance(raw_seed, bool):
                    eff_seed = raw_seed
                elif isinstance(raw_seed, (float, str)):
                    try:
                        eff_seed = int(raw_seed)
                    except (TypeError, ValueError):
                        eff_seed = None

                synthesized_cm = synthesize_prompt_driven_motifs(
                    prompt=prompt_clean,
                    genre=eff_genre,
                    key=eff_key,
                    mode=eff_mode,
                    chord_symbols=chord_symbols,
                    seed=eff_seed,
                )
                validated_cm, synth_diag, synth_warns = sanitize_and_validate_custom_motifs(
                    synthesized_cm,
                    key=eff_key,
                    mode=eff_mode,
                    chord_symbols=chord_symbols,
                    genre=eff_genre,
                )
                if isinstance(synth_diag, dict):
                    motif_diag = dict(synth_diag)
                    motif_diag["source"] = "prompt_driven_local"
                if synth_warns:
                    motif_diag = dict(motif_diag) if isinstance(motif_diag, dict) else {}
                    motif_diag["warnings"] = list(synth_warns)
            except Exception:
                validated_cm = None

        # 2. Synth Macros (request.options wins over neural_diag, then deterministic prompt fallback)
        validated_sm: Optional[Dict[str, Any]] = None
        sm_from_options = options.get("synth_macros")
        sm_from_neural = neural_diag.get("synth_macros") if isinstance(neural_diag, dict) else None
        raw_sm = sm_from_options if sm_from_options is not None else sm_from_neural
        if raw_sm is not None:
            validated_sm, _sm_warns = sanitize_and_validate_synth_macros(raw_sm)

        if validated_sm is None and not is_sectional_regen:
            try:
                plan_tracks = (
                    score_plan.get("tracks")
                    if isinstance(score_plan, dict) and isinstance(score_plan.get("tracks"), list)
                    else None
                )
                validated_sm = synthesize_default_synth_macros(
                    prompt=request.prompt,
                    genre=eff_genre,
                    tracks=plan_tracks,
                )
            except Exception:
                validated_sm = None

        return validated_cm, validated_sm, motif_diag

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
        library: Any = None
        instruments_by_category: Any = None
        full_result: Any = None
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

            full_result = {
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
        finally:
            library = None
            instruments_by_category = None
            full_result = None
            _reclaim_job_memory(reason="instrument_scan")
    
    def shutdown(self):
        """Shutdown the scan worker."""
        self._executor.shutdown(wait=False)
