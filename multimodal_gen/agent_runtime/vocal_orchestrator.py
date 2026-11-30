"""
Slice 5B Pillar B — Vocal Overdub Multi-Agent Orchestrator.

Provides:
1. ``VocalPocketConfig`` — tunable pocket-carving and headroom policy.
2. ``VocalTakeAnalysis`` & ``analyze_vocal_take()`` — lightweight WAV analysis
   (stdlib ``wave`` + ``numpy`` with pure-Python ``struct`` fallback) extracting
   per-bar RMS energy, active vocal bars vs. breath/rest gap bars, peak energy
   bars, autocorrelation vocal F0 -> MIDI center & register, and key/register
   headroom notes.
3. 4-Specialist Multi-Agent Orchestrator (``orchestrate_vocal_overdub()``):
   - ``RhythmGrooveSpecialist``: simplifies busy percussion fills during active
     vocal bars and places fills/turnarounds cleanly inside breath gaps.
   - ``HarmonyChordSpecialist``: aligns harmonic voicing register with the
     vocal pitch center, lifts chord fullness on peak chorus bars, and keeps
     verse comping warm and uncluttered.
   - ``VocalPocketSpecialist``: carves/ducks competing melodic lead notes inside
     active vocal bars and schedules call-and-response counter-melody motifs
     strictly inside breath gap bars.
   - ``MixHeadroomCritic``: audits vocal mid-range headroom (300 Hz - 3 kHz
     clutter & lead-vs-vocal collision score) and emits a validated undoable
     ``DawToolExecutor`` micro-batch (<= 16 actions), optional ``ScorePlanV1``
     patch, and ``section_regenerator`` bar/track targets.

Supports both:
- Reactive mode (``wav_path`` supplied): analyzes a recorded vocal audio take.
- Proactive ``vocal_ready`` mode (``wav_path`` omitted/None): carves verse and
  chorus pockets ahead of recording so a vocalist can overdub immediately.
"""

from __future__ import annotations

from dataclasses import dataclass, field
import math
from pathlib import Path
import struct
from typing import Any, Dict, List, Optional, Sequence, Tuple, Union
import wave

from .contracts import AgencyMode
from .daw_tools import MAX_DAW_ACTIONS_PER_TURN, validate_daw_actions
from .settings import AgentSettingsStore

try:
    import numpy as _np  # type: ignore[import-not-found]
    _HAS_NUMPY = True
except ImportError:  # pragma: no cover - graceful pure-Python fallback
    _np = None  # type: ignore[assignment]
    _HAS_NUMPY = False


_NOTE_NAMES = ("C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B")

_KEY_TO_PC: Dict[str, int] = {
    "c": 0,
    "b#": 0,
    "c#": 1,
    "db": 1,
    "d": 2,
    "d#": 3,
    "eb": 3,
    "e": 4,
    "fb": 4,
    "f": 5,
    "e#": 5,
    "f#": 6,
    "gb": 6,
    "g": 7,
    "g#": 8,
    "ab": 8,
    "a": 9,
    "a#": 10,
    "bb": 10,
    "b": 11,
    "cb": 11,
}

_MAJOR_INTERVALS = frozenset({0, 2, 4, 5, 7, 9, 11})
_MINOR_INTERVALS = frozenset({0, 2, 3, 5, 7, 8, 10})

_DRUM_TRACK_KEYWORDS = ("drum", "perc", "kebero", "kit", "hat", "hihat", "snare", "kick", "clap", "shaker", "conga")
_BASS_TRACK_KEYWORDS = ("bass", "808", "sub", "begena")
_HARMONY_TRACK_KEYWORDS = ("key", "rhodes", "piano", "chord", "organ", "pad", "ep", "clav", "electric piano", "synth pad")
_LEAD_TRACK_KEYWORDS = (
    "lead",
    "melody",
    "washint",
    "masenqo",
    "krar",
    "flute",
    "sax",
    "trumpet",
    "guitar",
    "pluck",
    "bell",
    "violin",
    "solo",
    "hook",
    "horn",
    "brass",
    "synth lead",
)
_VOCAL_TRACK_KEYWORDS = ("vocal", "vox", "voice", "singer", "mic", "overdub")


# =============================================================================
# Data Contracts
# =============================================================================


def _clamp_float(val: Any, lo: float, hi: float, default: float) -> float:
    if isinstance(val, bool) or val is None:
        return default
    try:
        f = float(val)
    except (TypeError, ValueError):
        return default
    if not math.isfinite(f):
        return default
    return max(lo, min(hi, f))


def _clamp_int(val: Any, lo: int, hi: int, default: int) -> int:
    if isinstance(val, bool) or val is None:
        return default
    try:
        f = float(val)
    except (TypeError, ValueError):
        return default
    if not math.isfinite(f):
        return default
    return max(lo, min(hi, int(round(f))))


def _to_bool(val: Any, default: bool) -> bool:
    if isinstance(val, bool):
        return val
    if isinstance(val, (int, float)) and math.isfinite(float(val)):
        return bool(val)
    if isinstance(val, str):
        low = val.strip().lower()
        if low in ("true", "yes", "on", "1", "enabled"):
            return True
        if low in ("false", "no", "off", "0", "disabled"):
            return False
    return default


@dataclass
class VocalPocketConfig:
    """Configuration governing vocal pocket carving, headroom, and gap call-response."""

    enabled: bool = True
    carve_lead_in_vocal_bars: bool = True
    lead_velocity_scale: float = 0.55
    mid_density_cap: float = 0.45
    call_response_in_gaps: bool = True
    vocal_register_midi: Tuple[int, int] = (55, 79)
    key_hint: Optional[str] = None
    target_headroom_db: float = -6.0

    def __post_init__(self) -> None:
        self.enabled = bool(self.enabled)
        self.carve_lead_in_vocal_bars = bool(self.carve_lead_in_vocal_bars)
        self.lead_velocity_scale = round(_clamp_float(self.lead_velocity_scale, 0.1, 1.0, 0.55), 3)
        self.mid_density_cap = round(_clamp_float(self.mid_density_cap, 0.05, 1.0, 0.45), 3)
        self.call_response_in_gaps = bool(self.call_response_in_gaps)
        lo = _clamp_int(self.vocal_register_midi[0], 24, 108, 55)
        hi = _clamp_int(self.vocal_register_midi[1], 24, 108, 79)
        if lo > hi:
            lo, hi = hi, lo
        self.vocal_register_midi = (lo, hi)
        self.key_hint = str(self.key_hint).strip() if self.key_hint else None
        self.target_headroom_db = round(_clamp_float(self.target_headroom_db, -18.0, -1.0, -6.0), 2)

    def to_dict(self) -> Dict[str, Any]:
        return {
            "enabled": self.enabled,
            "carve_lead_in_vocal_bars": self.carve_lead_in_vocal_bars,
            "lead_velocity_scale": self.lead_velocity_scale,
            "mid_density_cap": self.mid_density_cap,
            "call_response_in_gaps": self.call_response_in_gaps,
            "vocal_register_midi": [self.vocal_register_midi[0], self.vocal_register_midi[1]],
            "key_hint": self.key_hint,
            "target_headroom_db": self.target_headroom_db,
        }

    @classmethod
    def from_raw(cls, raw: Optional[Union["VocalPocketConfig", Dict[str, Any], bool]]) -> "VocalPocketConfig":
        if isinstance(raw, cls):
            return cls(**raw.__dict__)
        if isinstance(raw, bool):
            return cls(enabled=raw)
        if not isinstance(raw, dict):
            return cls()
        reg_raw = raw.get("vocal_register_midi")
        reg: Tuple[int, int] = (55, 79)
        if isinstance(reg_raw, (list, tuple)) and len(reg_raw) == 2:
            reg = (_clamp_int(reg_raw[0], 24, 108, 55), _clamp_int(reg_raw[1], 24, 108, 79))
        key_hint = raw.get("key_hint")
        return cls(
            enabled=_to_bool(raw.get("enabled"), True),
            carve_lead_in_vocal_bars=_to_bool(raw.get("carve_lead_in_vocal_bars"), True),
            lead_velocity_scale=_clamp_float(raw.get("lead_velocity_scale"), 0.1, 1.0, 0.55),
            mid_density_cap=_clamp_float(raw.get("mid_density_cap"), 0.05, 1.0, 0.45),
            call_response_in_gaps=_to_bool(raw.get("call_response_in_gaps"), True),
            vocal_register_midi=reg,
            key_hint=str(key_hint).strip() if key_hint else None,
            target_headroom_db=_clamp_float(raw.get("target_headroom_db"), -18.0, -1.0, -6.0),
        )


@dataclass
class VocalTakeAnalysis:
    """Bar-aligned vocal energy, breath-gap, pitch-center, and register summary.

    Bar indices (``active_vocal_bars``, ``breath_gap_bars``, ``peak_energy_bars``)
    are 0-based (``0 .. total_bars - 1``) so they index ``bar_rms_envelope`` and
    align directly with ``section_regenerator`` ``[start_bar, end_bar)`` windows.
    """

    wav_path: Optional[str]
    duration_seconds: float
    sample_rate: int
    bpm: float
    time_signature: Tuple[int, int]
    total_bars: int
    active_vocal_bars: List[int] = field(default_factory=list)
    breath_gap_bars: List[int] = field(default_factory=list)
    bar_rms_envelope: List[float] = field(default_factory=list)
    peak_energy_bars: List[int] = field(default_factory=list)
    estimated_f0_hz: Optional[float] = None
    estimated_midi_center: Optional[int] = None
    estimated_register: str = "unknown"
    key_compatibility_notes: List[str] = field(default_factory=list)

    def to_dict(self) -> Dict[str, Any]:
        return {
            "wav_path": self.wav_path,
            "duration_seconds": round(float(self.duration_seconds), 4),
            "sample_rate": int(self.sample_rate),
            "bpm": round(float(self.bpm), 2),
            "time_signature": [int(self.time_signature[0]), int(self.time_signature[1])],
            "total_bars": int(self.total_bars),
            "active_vocal_bars": list(self.active_vocal_bars),
            "breath_gap_bars": list(self.breath_gap_bars),
            "bar_rms_envelope": [round(float(x), 6) for x in self.bar_rms_envelope],
            "peak_energy_bars": list(self.peak_energy_bars),
            "estimated_f0_hz": round(float(self.estimated_f0_hz), 2) if self.estimated_f0_hz is not None else None,
            "estimated_midi_center": int(self.estimated_midi_center) if self.estimated_midi_center is not None else None,
            "estimated_register": str(self.estimated_register),
            "key_compatibility_notes": list(self.key_compatibility_notes),
        }


@dataclass
class SpecialistPassResult:
    """Structured output of one specialist pass in the 4-agent vocal orchestrator."""

    agent: str
    role_id: str
    status: str
    rationale: str
    actions: List[Dict[str, Any]] = field(default_factory=list)
    daw_actions: List[Dict[str, Any]] = field(default_factory=list)
    metrics: Dict[str, Any] = field(default_factory=dict)

    def to_dict(self) -> Dict[str, Any]:
        return {
            "agent": self.agent,
            "role_id": self.role_id,
            "status": self.status,
            "rationale": self.rationale,
            "actions": list(self.actions),
            "daw_actions": list(self.daw_actions),
            "metrics": dict(self.metrics),
        }


# =============================================================================
# Audio Reading & Lightweight Vocal DSP
# =============================================================================


def midi_to_note_name(midi: int) -> str:
    m = max(0, min(127, int(midi)))
    octave = (m // 12) - 1
    return f"{_NOTE_NAMES[m % 12]}{octave}"


def classify_vocal_register(midi_center: Optional[int]) -> str:
    if midi_center is None:
        return "unknown"
    m = int(midi_center)
    if m <= 51:
        return "bass"
    if m <= 58:
        return "baritone"
    if m <= 64:
        return "tenor"
    if m <= 71:
        return "alto"
    return "soprano"


def _parse_key_hint(key_hint: Optional[str]) -> Optional[Tuple[int, str, str]]:
    """Parse e.g. 'A minor', 'C# major', 'Bb', 'F#m' -> (pitch_class, mode, display)."""
    if not key_hint:
        return None
    raw = str(key_hint).strip()
    if not raw:
        return None
    parts = raw.split()
    root_tok = parts[0]
    mode = "major"
    if len(parts) >= 2:
        m_low = parts[1].strip().lower()
        if m_low.startswith("min") or m_low in ("m", "dorian", "phrygian", "aeolian", "tizita_minor"):
            mode = "minor"
    elif len(root_tok) >= 2 and root_tok.endswith("m") and root_tok.lower() not in _KEY_TO_PC:
        mode = "minor"
        root_tok = root_tok[:-1]
    pc = _KEY_TO_PC.get(root_tok.lower())
    if pc is None:
        return None
    return (pc, mode, f"{_NOTE_NAMES[pc]} {mode}")


def _build_key_compatibility_notes(
    estimated_midi_center: Optional[int],
    estimated_register: str,
    key_hint: Optional[str],
    vocal_register_midi: Tuple[int, int] = (55, 79),
) -> List[str]:
    notes: List[str] = []
    if estimated_midi_center is None:
        notes.append("No voiced pitch center detected; apply general midrange pocket (MIDI 55-79).")
        return notes

    note_lbl = midi_to_note_name(estimated_midi_center)
    notes.append(f"Estimated vocal pitch center: {note_lbl} (MIDI {estimated_midi_center}, {estimated_register} register).")

    lo, hi = vocal_register_midi
    if lo <= estimated_midi_center <= hi:
        notes.append(
            f"Vocal center sits squarely inside the active melodic pocket (MIDI {lo}-{hi}); "
            "carve competing lead/midrange voices during sung bars."
        )
    elif estimated_midi_center < lo:
        notes.append(
            f"Low vocal register ({note_lbl}) below default pocket floor (MIDI {lo}); "
            "keep upper-bass and lower-mid keys sparse around 180-500 Hz."
        )
    else:
        notes.append(
            f"High vocal register ({note_lbl}) above default pocket ceiling (MIDI {hi}); "
            "keep bright synth leads and high bells ducked in sung bars."
        )

    parsed_key = _parse_key_hint(key_hint)
    if parsed_key is not None:
        tonic_pc, mode, display_key = parsed_key
        rel_pc = (estimated_midi_center % 12 - tonic_pc) % 12
        scale_set = _MINOR_INTERVALS if mode == "minor" else _MAJOR_INTERVALS
        if rel_pc in scale_set:
            notes.append(f"Pitch center {note_lbl} is diatonically compatible with {display_key}.")
        else:
            notes.append(
                f"Pitch center {note_lbl} sits outside standard {display_key} diatonic tones; "
                "verify vocal tuning or consider transposing accompaniment to match."
            )
    return notes


def _read_wav_mono_float(wav_path: str) -> Tuple[Any, int]:
    """Read PCM WAV (8/16/24/32-bit, mono or multi-channel) into mono float samples in [-1, 1]."""
    path = Path(wav_path)
    if not path.exists() or not path.is_file():
        raise FileNotFoundError(f"Vocal WAV file not found: {wav_path}")

    with wave.open(str(path), "rb") as wf:
        n_channels = wf.getnchannels()
        sampwidth = wf.getsampwidth()
        sample_rate = wf.getframerate()
        n_frames = wf.getnframes()
        raw_bytes = wf.readframes(n_frames)

    if sample_rate <= 0 or n_channels <= 0:
        raise ValueError(f"Invalid WAV header parameters: rate={sample_rate}, channels={n_channels}")

    if n_frames == 0 or not raw_bytes:
        empty: Any = _np.zeros(0, dtype=_np.float64) if (_HAS_NUMPY and _np is not None) else []
        return empty, int(sample_rate)

    if _HAS_NUMPY and _np is not None:
        if sampwidth == 1:
            arr = _np.frombuffer(raw_bytes, dtype=_np.uint8).astype(_np.float64)
            arr = (arr - 128.0) / 128.0
        elif sampwidth == 2:
            arr = _np.frombuffer(raw_bytes, dtype="<i2").astype(_np.float64) / 32768.0
        elif sampwidth == 3:
            raw_u8 = _np.frombuffer(raw_bytes, dtype=_np.uint8)
            usable = (len(raw_u8) // 3) * 3
            triplets = raw_u8[:usable].reshape(-1, 3).astype(_np.int32)
            signed = triplets[:, 0] | (triplets[:, 1] << 8) | (triplets[:, 2] << 16)
            signed = _np.where(signed >= 0x800000, signed - 0x1000000, signed)
            arr = signed.astype(_np.float64) / 8388608.0
        elif sampwidth == 4:
            arr = _np.frombuffer(raw_bytes, dtype="<i4").astype(_np.float64) / 2147483648.0
        else:
            raise ValueError(f"Unsupported WAV sample width: {sampwidth} bytes")

        usable_samples = (len(arr) // n_channels) * n_channels
        arr = arr[:usable_samples]
        if n_channels > 1:
            mono = arr.reshape(-1, n_channels).mean(axis=1)
        else:
            mono = arr
        return mono, int(sample_rate)

    # Pure-Python stdlib struct fallback
    total_samples = len(raw_bytes) // sampwidth
    floats: List[float] = []
    if sampwidth == 1:
        floats = [(b - 128.0) / 128.0 for b in raw_bytes]
    elif sampwidth == 2:
        unpacked = struct.unpack(f"<{total_samples}h", raw_bytes[: total_samples * 2])
        floats = [s / 32768.0 for s in unpacked]
    elif sampwidth == 3:
        for i in range(0, total_samples * 3, 3):
            val = raw_bytes[i] | (raw_bytes[i + 1] << 8) | (raw_bytes[i + 2] << 16)
            if val >= 0x800000:
                val -= 0x1000000
            floats.append(val / 8388608.0)
    elif sampwidth == 4:
        unpacked4 = struct.unpack(f"<{total_samples}i", raw_bytes[: total_samples * 4])
        floats = [s / 2147483648.0 for s in unpacked4]
    else:
        raise ValueError(f"Unsupported WAV sample width: {sampwidth} bytes")

    if n_channels > 1:
        mono_list: List[float] = []
        n_mono = len(floats) // n_channels
        inv_ch = 1.0 / float(n_channels)
        for i in range(n_mono):
            base = i * n_channels
            mono_list.append(sum(floats[base : base + n_channels]) * inv_ch)
        return mono_list, int(sample_rate)
    return floats, int(sample_rate)


def _compute_rms(segment: Any) -> float:
    n = len(segment)
    if n == 0:
        return 0.0
    if _HAS_NUMPY and _np is not None and isinstance(segment, _np.ndarray):
        return float(_np.sqrt(_np.mean(segment * segment)))
    acc = sum(float(x) * float(x) for x in segment)
    return math.sqrt(acc / float(n))


def _estimate_frame_f0_autocorr(
    frame: Any,
    sample_rate: int,
    f_min: float = 75.0,
    f_max: float = 1050.0,
) -> Optional[float]:
    """Estimate fundamental frequency (Hz) on a single voiced frame via windowed autocorrelation."""
    n = len(frame)
    if n < 64:
        return None
    lag_min = max(2, int(sample_rate / f_max))
    lag_max = min(n // 2 - 1, int(sample_rate / f_min))
    if lag_max <= lag_min + 2:
        return None

    if _HAS_NUMPY and _np is not None and isinstance(frame, _np.ndarray):
        x = frame - float(_np.mean(frame))
        energy = float(_np.dot(x, x))
        if energy <= 1e-10:
            return None
        win = _np.hanning(n)
        xw = x * win
        nfft = 1
        while nfft < 2 * n:
            nfft <<= 1
        spec = _np.fft.rfft(xw, n=nfft)
        acf = _np.fft.irfft(spec * _np.conj(spec), n=nfft)[: lag_max + 2]
        r0 = float(acf[0])
        if r0 <= 1e-12:
            return None
        norm_acf = acf / r0
        # Find local maxima inside [lag_min, lag_max]
        peaks: List[Tuple[int, float]] = []
        for lag in range(lag_min, lag_max + 1):
            v = float(norm_acf[lag])
            if v > float(norm_acf[lag - 1]) and v >= float(norm_acf[lag + 1]):
                peaks.append((lag, v))
        if not peaks:
            return None
        best_val = max(p[1] for p in peaks)
        if best_val < 0.35:
            return None
        # Choose smallest lag (highest fundamental, avoiding octave-down subharmonics)
        chosen_lag = next(lag for lag, val in peaks if val >= 0.85 * best_val)
        # Parabolic interpolation for sub-sample precision
        y_m = float(norm_acf[chosen_lag - 1])
        y_0 = float(norm_acf[chosen_lag])
        y_p = float(norm_acf[chosen_lag + 1])
        denom = (y_m - 2.0 * y_0 + y_p)
        offset = 0.5 * (y_m - y_p) / denom if abs(denom) > 1e-12 else 0.0
        refined_lag = max(float(lag_min), float(chosen_lag) + max(-0.5, min(0.5, offset)))
        return float(sample_rate) / refined_lag

    # Pure-Python fallback
    mean_v = sum(frame) / float(n)
    xw_list = [
        (float(frame[i]) - mean_v) * (0.5 - 0.5 * math.cos(2.0 * math.pi * i / float(max(1, n - 1))))
        for i in range(n)
    ]
    r0_py = sum(v * v for v in xw_list)
    if r0_py <= 1e-12:
        return None
    acf_py: Dict[int, float] = {}
    for lag in range(lag_min - 1, lag_max + 2):
        s = 0.0
        limit = n - lag
        for i in range(limit):
            s += xw_list[i] * xw_list[i + lag]
        acf_py[lag] = s / r0_py

    peaks_py: List[Tuple[int, float]] = []
    for lag in range(lag_min, lag_max + 1):
        v = acf_py[lag]
        if v > acf_py[lag - 1] and v >= acf_py[lag + 1]:
            peaks_py.append((lag, v))
    if not peaks_py:
        return None
    best_val_py = max(p[1] for p in peaks_py)
    if best_val_py < 0.35:
        return None
    chosen_lag_py = next(lag for lag, val in peaks_py if val >= 0.85 * best_val_py)
    y_m = acf_py[chosen_lag_py - 1]
    y_0 = acf_py[chosen_lag_py]
    y_p = acf_py[chosen_lag_py + 1]
    denom = (y_m - 2.0 * y_0 + y_p)
    offset = 0.5 * (y_m - y_p) / denom if abs(denom) > 1e-12 else 0.0
    refined_lag = max(float(lag_min), float(chosen_lag_py) + max(-0.5, min(0.5, offset)))
    return float(sample_rate) / refined_lag


def analyze_vocal_take(
    wav_path: str,
    bpm: float = 120.0,
    time_signature: Tuple[int, int] = (4, 4),
    *,
    key_hint: Optional[str] = None,
    vocal_register_midi: Tuple[int, int] = (55, 79),
) -> VocalTakeAnalysis:
    """Analyze a recorded vocal PCM WAV into bar-aligned energy, gaps, and pitch center."""
    eff_bpm = _clamp_float(bpm, 30.0, 260.0, 120.0)
    ts_num = max(1, min(32, int(time_signature[0]))) if len(time_signature) >= 1 else 4
    ts_den = max(1, min(32, int(time_signature[1]))) if len(time_signature) >= 2 else 4
    eff_ts = (ts_num, ts_den)

    samples, sample_rate = _read_wav_mono_float(wav_path)
    n_samples = len(samples)
    duration_seconds = float(n_samples) / float(sample_rate) if sample_rate > 0 else 0.0

    beats_per_bar = float(ts_num) * (4.0 / float(ts_den))
    seconds_per_bar = beats_per_bar * (60.0 / eff_bpm)

    raw_bars = duration_seconds / max(1e-6, seconds_per_bar)
    whole_bars = int(raw_bars)
    total_bars = max(1, whole_bars + (1 if (raw_bars - whole_bars) > 0.15 else 0))

    bar_rms_envelope: List[float] = []
    for b in range(total_bars):
        start_idx = int(round(b * seconds_per_bar * sample_rate))
        end_idx = min(n_samples, int(round((b + 1) * seconds_per_bar * sample_rate)))
        if start_idx >= n_samples or end_idx <= start_idx:
            bar_rms_envelope.append(0.0)
        else:
            bar_rms_envelope.append(round(_compute_rms(samples[start_idx:end_idx]), 6))

    max_rms = max(bar_rms_envelope) if bar_rms_envelope else 0.0
    abs_floor = 0.012
    rel_thresh = max(abs_floor, max_rms * 0.18)

    active_vocal_bars: List[int] = []
    breath_gap_bars: List[int] = []
    if max_rms < abs_floor:
        breath_gap_bars = list(range(total_bars))
    else:
        for b, rms in enumerate(bar_rms_envelope):
            if rms >= rel_thresh:
                active_vocal_bars.append(b)
            else:
                breath_gap_bars.append(b)

    peak_thresh = max(rel_thresh, max_rms * 0.78)
    peak_energy_bars = [b for b in active_vocal_bars if bar_rms_envelope[b] >= peak_thresh]

    # Estimate median vocal F0 across sampled voiced frames in active bars
    f0_estimates: List[float] = []
    if active_vocal_bars and n_samples > 0:
        frame_len = max(256, min(4096, int(round(sample_rate * 0.040))))
        hop = max(128, frame_len // 2)
        voiced_floor = max(abs_floor, max_rms * 0.15)

        candidate_starts: List[int] = []
        for b in active_vocal_bars:
            b_start = int(round(b * seconds_per_bar * sample_rate))
            b_end = min(n_samples, int(round((b + 1) * seconds_per_bar * sample_rate)))
            pos = b_start
            while pos + frame_len <= b_end:
                candidate_starts.append(pos)
                pos += hop

        # Bound to at most 96 evenly spaced frames for fast deterministic execution
        max_frames = 96
        if len(candidate_starts) > max_frames:
            step = float(len(candidate_starts)) / float(max_frames)
            candidate_starts = [candidate_starts[int(i * step)] for i in range(max_frames)]

        for pos in candidate_starts:
            seg = samples[pos : pos + frame_len]
            if _compute_rms(seg) < voiced_floor:
                continue
            f0 = _estimate_frame_f0_autocorr(seg, sample_rate)
            if f0 is not None and 75.0 <= f0 <= 1050.0:
                f0_estimates.append(f0)

    estimated_f0_hz: Optional[float] = None
    estimated_midi_center: Optional[int] = None
    if f0_estimates:
        f0_estimates.sort()
        mid_i = len(f0_estimates) // 2
        if len(f0_estimates) % 2 == 1:
            median_f0 = f0_estimates[mid_i]
        else:
            median_f0 = 0.5 * (f0_estimates[mid_i - 1] + f0_estimates[mid_i])
        estimated_f0_hz = round(median_f0, 2)
        midi_val = int(round(69.0 + 12.0 * math.log2(median_f0 / 440.0)))
        estimated_midi_center = max(24, min(108, midi_val))

    estimated_register = classify_vocal_register(estimated_midi_center)
    compat_notes = _build_key_compatibility_notes(
        estimated_midi_center=estimated_midi_center,
        estimated_register=estimated_register,
        key_hint=key_hint,
        vocal_register_midi=vocal_register_midi,
    )

    return VocalTakeAnalysis(
        wav_path=str(wav_path),
        duration_seconds=round(duration_seconds, 4),
        sample_rate=sample_rate,
        bpm=eff_bpm,
        time_signature=eff_ts,
        total_bars=total_bars,
        active_vocal_bars=active_vocal_bars,
        breath_gap_bars=breath_gap_bars,
        bar_rms_envelope=bar_rms_envelope,
        peak_energy_bars=peak_energy_bars,
        estimated_f0_hz=estimated_f0_hz,
        estimated_midi_center=estimated_midi_center,
        estimated_register=estimated_register,
        key_compatibility_notes=compat_notes,
    )


def build_proactive_vocal_analysis(
    *,
    bpm: float = 120.0,
    time_signature: Tuple[int, int] = (4, 4),
    total_bars: Optional[int] = None,
    score_plan: Optional[Dict[str, Any]] = None,
    config: Optional[VocalPocketConfig] = None,
) -> VocalTakeAnalysis:
    """Construct a proactive ``vocal_ready`` bar map when no WAV take exists yet."""
    cfg = config or VocalPocketConfig()
    eff_bpm = _clamp_float(
        bpm if bpm > 0 else (score_plan.get("bpm") if isinstance(score_plan, dict) else 120.0),
        30.0,
        260.0,
        120.0,
    )
    ts = time_signature
    if isinstance(score_plan, dict) and isinstance(score_plan.get("time_signature"), (list, tuple)):
        raw_ts = score_plan["time_signature"]
        if len(raw_ts) == 2:
            ts = (_clamp_int(raw_ts[0], 1, 32, 4), _clamp_int(raw_ts[1], 1, 32, 4))

    beats_per_bar = float(ts[0]) * (4.0 / float(ts[1]))
    seconds_per_bar = beats_per_bar * (60.0 / eff_bpm)

    active_vocal_bars: List[int] = []
    breath_gap_bars: List[int] = []
    peak_energy_bars: List[int] = []
    bar_rms: List[float] = []

    raw_sections = score_plan.get("sections") if isinstance(score_plan, dict) else None
    if isinstance(raw_sections, list) and raw_sections:
        cursor = 0
        for sec in raw_sections:
            if not isinstance(sec, dict):
                continue
            s_type = str(sec.get("type") or "verse").strip().lower()
            s_bars = max(1, _clamp_int(sec.get("bars"), 1, 64, 4))
            for local_i in range(s_bars):
                b = cursor + local_i
                if s_type in ("intro", "outro", "breakdown", "instrumental", "solo"):
                    breath_gap_bars.append(b)
                    bar_rms.append(0.0)
                elif s_type in ("chorus", "hook", "drop"):
                    # Leave last bar of 4+ bar chorus phrases as a breath turnaround
                    if s_bars >= 4 and (local_i + 1) % 4 == 0:
                        breath_gap_bars.append(b)
                        bar_rms.append(0.04)
                    else:
                        active_vocal_bars.append(b)
                        peak_energy_bars.append(b)
                        bar_rms.append(0.42)
                else:
                    # Verse / pre-chorus / bridge: leave 4th bar of each 4-bar phrase as breath gap
                    if s_bars >= 4 and (local_i + 1) % 4 == 0:
                        breath_gap_bars.append(b)
                        bar_rms.append(0.03)
                    else:
                        active_vocal_bars.append(b)
                        bar_rms.append(0.26)
            cursor += s_bars
        eff_total_bars = max(1, cursor)
    else:
        eff_total_bars = _clamp_int(
            total_bars if total_bars is not None else (score_plan.get("duration_bars") if isinstance(score_plan, dict) else 16),
            4,
            256,
            16,
        )
        intro_len = 2 if eff_total_bars >= 12 else (1 if eff_total_bars >= 8 else 0)
        outro_len = 2 if eff_total_bars >= 12 else (1 if eff_total_bars >= 8 else 0)
        body_end = max(intro_len + 2, eff_total_bars - outro_len)
        chorus_start = intro_len + max(2, (body_end - intro_len) // 2)

        for b in range(eff_total_bars):
            if b < intro_len or b >= body_end:
                breath_gap_bars.append(b)
                bar_rms.append(0.0)
            elif (b - intro_len + 1) % 4 == 0:
                breath_gap_bars.append(b)
                bar_rms.append(0.03)
            elif b >= chorus_start:
                active_vocal_bars.append(b)
                peak_energy_bars.append(b)
                bar_rms.append(0.42)
            else:
                active_vocal_bars.append(b)
                bar_rms.append(0.26)

    midi_center = (cfg.vocal_register_midi[0] + cfg.vocal_register_midi[1]) // 2
    f0_hz = round(440.0 * (2.0 ** ((midi_center - 69.0) / 12.0)), 2)
    register = classify_vocal_register(midi_center)
    key_hint = cfg.key_hint or (str(score_plan.get("key") or "").strip() if isinstance(score_plan, dict) else None)
    compat_notes = [
        "Proactive vocal-ready pocket mode (no recorded vocal WAV supplied yet); "
        "carved verse & chorus vocal lanes with breath turnarounds every 4th bar.",
        *_build_key_compatibility_notes(
            estimated_midi_center=midi_center,
            estimated_register=register,
            key_hint=key_hint,
            vocal_register_midi=cfg.vocal_register_midi,
        ),
    ]

    return VocalTakeAnalysis(
        wav_path=None,
        duration_seconds=round(eff_total_bars * seconds_per_bar, 4),
        sample_rate=44100,
        bpm=eff_bpm,
        time_signature=ts,
        total_bars=eff_total_bars,
        active_vocal_bars=active_vocal_bars,
        breath_gap_bars=breath_gap_bars,
        bar_rms_envelope=bar_rms,
        peak_energy_bars=peak_energy_bars,
        estimated_f0_hz=f0_hz,
        estimated_midi_center=midi_center,
        estimated_register=register,
        key_compatibility_notes=compat_notes,
    )


# =============================================================================
# Bar-Range & Track-Matching Utilities
# =============================================================================


def _contiguous_bar_ranges(bars: Sequence[int]) -> List[Tuple[int, int]]:
    """Collapse sorted 0-based bar indices into half-open ``(start_bar, end_bar)`` windows."""
    unique = sorted(set(int(b) for b in bars if int(b) >= 0))
    if not unique:
        return []
    ranges: List[Tuple[int, int]] = []
    start = unique[0]
    prev = unique[0]
    for b in unique[1:]:
        if b == prev + 1:
            prev = b
        else:
            ranges.append((start, prev + 1))
            start = b
            prev = b
    ranges.append((start, prev + 1))
    return ranges


def _classify_session_tracks(
    daw_state: Optional[Dict[str, Any]],
    score_plan: Optional[Dict[str, Any]],
) -> Dict[str, List[str]]:
    """Discover drum, bass, harmony/keys, and lead/melody track names from DAW state or ScorePlan."""
    buckets: Dict[str, List[str]] = {
        "drums": [],
        "bass": [],
        "harmony": [],
        "lead": [],
    }
    seen: set[str] = set()

    def _add(bucket: str, name: str) -> None:
        clean = str(name or "").strip()
        if not clean:
            return
        key = clean.lower()
        if key in seen:
            return
        seen.add(key)
        buckets[bucket].append(clean)

    raw_daw_tracks = daw_state.get("tracks") if isinstance(daw_state, dict) else None
    if isinstance(raw_daw_tracks, list):
        for trk in raw_daw_tracks:
            if not isinstance(trk, dict):
                continue
            name = str(trk.get("name") or "").strip()
            low = name.lower()
            if not name or any(v in low for v in _VOCAL_TRACK_KEYWORDS):
                continue
            ch = trk.get("midi_channel")
            if ch == 9 or any(k in low for k in _DRUM_TRACK_KEYWORDS):
                _add("drums", name)
            elif any(k in low for k in _BASS_TRACK_KEYWORDS):
                _add("bass", name)
            elif any(k in low for k in _LEAD_TRACK_KEYWORDS):
                _add("lead", name)
            elif any(k in low for k in _HARMONY_TRACK_KEYWORDS):
                _add("harmony", name)
            else:
                _add("lead", name)

    daw_populated = {b for b, names in buckets.items() if names}

    raw_plan_tracks = score_plan.get("tracks") if isinstance(score_plan, dict) else None
    if isinstance(raw_plan_tracks, list):
        for trk in raw_plan_tracks:
            if not isinstance(trk, dict):
                continue
            role = str(trk.get("role") or "").strip().lower()
            inst = str(trk.get("instrument") or "").strip()
            label = inst or role.title()
            if not label:
                continue
            if role == "drums" and "drums" not in daw_populated:
                _add("drums", label)
            elif role == "bass" and "bass" not in daw_populated:
                _add("bass", label)
            elif role in ("keys", "pad", "chords") and "harmony" not in daw_populated:
                _add("harmony", label)
            elif role in ("lead", "melody", "strings") and "lead" not in daw_populated:
                _add("lead", label)

    # Provide canonical studio defaults when neither daw_state nor score_plan supplied names
    if not buckets["drums"]:
        buckets["drums"].append("Drums")
    if not buckets["harmony"]:
        buckets["harmony"].append("Keys")
    if not buckets["lead"]:
        buckets["lead"].append("Lead")
    return buckets


# =============================================================================
# 4-Specialist Multi-Agent Vocal Orchestrator
# =============================================================================


@dataclass
class _OrchestrationContext:
    analysis: VocalTakeAnalysis
    config: VocalPocketConfig
    genre_id: str
    mode: str  # "reactive_audio" | "vocal_ready"
    tracks: Dict[str, List[str]]
    score_plan: Optional[Dict[str, Any]]
    daw_state: Optional[Dict[str, Any]]


class RhythmGrooveSpecialist:
    """Specialist 1: Simplifies percussion during active vocal bars & places fills in breath gaps."""

    agent_name = "RhythmGrooveSpecialist"
    role_id = "rhythm_groove"

    def execute(self, ctx: _OrchestrationContext) -> SpecialistPassResult:
        active_ranges = _contiguous_bar_ranges(ctx.analysis.active_vocal_bars)
        gap_ranges = _contiguous_bar_ranges(ctx.analysis.breath_gap_bars)
        drum_tracks = ctx.tracks.get("drums", ["Drums"])

        actions: List[Dict[str, Any]] = []
        daw_actions: List[Dict[str, Any]] = []

        if not ctx.config.enabled:
            return SpecialistPassResult(
                agent=self.agent_name,
                role_id=self.role_id,
                status="skipped",
                rationale="VocalPocketConfig.enabled is False; groove rhythm left untouched.",
                actions=[],
                daw_actions=[],
                metrics={"active_bar_count": len(ctx.analysis.active_vocal_bars), "fill_gap_count": len(gap_ranges)},
            )

        for start_b, end_b in active_ranges:
            actions.append({
                "directive": "simplify_percussion_fills",
                "target_role": "drums",
                "target_tracks": list(drum_tracks),
                "start_bar": start_b,
                "end_bar": end_b,
                "max_fill_density": round(min(0.45, ctx.config.mid_density_cap), 3),
                "note": "Keep kick/snare pocket steady; suppress busy percussion fills under lead vocal.",
            })

        for start_b, end_b in gap_ranges:
            actions.append({
                "directive": "schedule_breath_gap_fill",
                "target_role": "drums",
                "target_tracks": list(drum_tracks),
                "start_bar": start_b,
                "end_bar": end_b,
                "fill_intensity": 0.78 if any(b in ctx.analysis.peak_energy_bars for b in range(end_b, end_b + 2)) else 0.58,
                "note": "Place tasteful drum turnaround/fill strictly inside vocal breath gap.",
            })

        # Gentle percussion pullback when vocal occupies a significant portion of the arrangement
        active_ratio = len(ctx.analysis.active_vocal_bars) / float(max(1, ctx.analysis.total_bars))
        if active_ratio >= 0.35 and drum_tracks:
            primary_drums = drum_tracks[0]
            vel_factor = round(max(0.75, min(0.92, 0.96 - 0.14 * active_ratio)), 3)
            daw_actions.append({
                "tool_name": "scale_track_velocity",
                "params": {"track": primary_drums, "factor": vel_factor},
                "summary": f"Tighten {primary_drums} velocity to {int(round(vel_factor * 100))}% for vocal pocket clarity",
            })

        rationale = (
            f"Simplified busy drum/percussion fills across {len(ctx.analysis.active_vocal_bars)} active vocal bar(s) "
            f"and scheduled {len(gap_ranges)} turnaround fill window(s) strictly in breath-gap bars "
            f"{ctx.analysis.breath_gap_bars[:8]}."
        )
        return SpecialistPassResult(
            agent=self.agent_name,
            role_id=self.role_id,
            status="completed",
            rationale=rationale,
            actions=actions,
            daw_actions=daw_actions,
            metrics={
                "active_vocal_ratio": round(active_ratio, 3),
                "simplified_windows": len(active_ranges),
                "fill_gap_windows": len(gap_ranges),
            },
        )


class HarmonyChordSpecialist:
    """Specialist 2: Aligns chord voicing register with vocal pitch center & lifts chorus hooks."""

    agent_name = "HarmonyChordSpecialist"
    role_id = "harmony_chord"

    def execute(self, ctx: _OrchestrationContext) -> SpecialistPassResult:
        harmony_tracks = ctx.tracks.get("harmony", ["Keys"])
        midi_center = ctx.analysis.estimated_midi_center
        register = ctx.analysis.estimated_register
        peak_bars = list(ctx.analysis.peak_energy_bars)
        verse_active_bars = [b for b in ctx.analysis.active_vocal_bars if b not in set(peak_bars)]

        actions: List[Dict[str, Any]] = []
        daw_actions: List[Dict[str, Any]] = []

        if not ctx.config.enabled:
            return SpecialistPassResult(
                agent=self.agent_name,
                role_id=self.role_id,
                status="skipped",
                rationale="VocalPocketConfig.enabled is False; harmonic voicings left untouched.",
                actions=[],
                daw_actions=[],
                metrics={"estimated_midi_center": midi_center, "estimated_register": register},
            )

        # Recommend voicing register away from exact vocal center to avoid harmonic masking
        recommended_keys_octave = 3 if (midi_center is not None and midi_center >= 62) else 4
        if verse_active_bars:
            for start_b, end_b in _contiguous_bar_ranges(verse_active_bars):
                actions.append({
                    "directive": "warm_sparse_verse_comping",
                    "target_role": "keys",
                    "target_tracks": list(harmony_tracks),
                    "start_bar": start_b,
                    "end_bar": end_b,
                    "recommended_octave": recommended_keys_octave,
                    "density_cap": round(min(0.55, ctx.config.mid_density_cap + 0.08), 3),
                    "note": "Keep verse chord comping warm, sustained, and below the vocal formant band.",
                })

        if peak_bars:
            for start_b, end_b in _contiguous_bar_ranges(peak_bars):
                actions.append({
                    "directive": "lift_chorus_hook_voicing",
                    "target_role": "keys",
                    "target_tracks": list(harmony_tracks),
                    "start_bar": start_b,
                    "end_bar": end_b,
                    "voicing_fullness": "extended_wide",
                    "recommended_octave": recommended_keys_octave,
                    "note": "Lift chord voicing fullness on peak vocal hook bars while panning out of mono center.",
                })

        # Stereo separation + gentle level trim so center channel remains open for lead vocal
        if harmony_tracks:
            primary_keys = harmony_tracks[0]
            daw_actions.append({
                "tool_name": "set_track_stereo_width",
                "params": {"track": primary_keys, "width": 1.3},
                "summary": f"Widen {primary_keys} stereo image to 130% to open mono vocal center",
            })
            daw_actions.append({
                "tool_name": "set_track_volume",
                "params": {"track": primary_keys, "delta_db": -1.5},
                "summary": f"Tuck {primary_keys} by -1.5 dB for warm vocal support",
            })
            if len(harmony_tracks) >= 2:
                secondary_harm = harmony_tracks[1]
                daw_actions.append({
                    "tool_name": "set_track_pan",
                    "params": {"track": secondary_harm, "pan": -0.25},
                    "summary": f"Pan {secondary_harm} slightly left (-25%) around center vocal",
                })

        center_desc = (
            f"{midi_to_note_name(midi_center)} (MIDI {midi_center}, {register})"
            if midi_center is not None
            else "unknown register"
        )
        rationale = (
            f"Anchored chord support around vocal pitch center {center_desc} "
            f"(recommended comping octave {recommended_keys_octave}), keeping {len(verse_active_bars)} verse bar(s) "
            f"uncluttered and lifting voicing fullness across {len(peak_bars)} peak chorus bar(s)."
        )
        return SpecialistPassResult(
            agent=self.agent_name,
            role_id=self.role_id,
            status="completed",
            rationale=rationale,
            actions=actions,
            daw_actions=daw_actions,
            metrics={
                "estimated_midi_center": midi_center,
                "estimated_register": register,
                "recommended_keys_octave": recommended_keys_octave,
                "peak_chorus_bars": len(peak_bars),
                "verse_comp_bars": len(verse_active_bars),
            },
        )


class VocalPocketSpecialist:
    """Specialist 3: Carves competing melodic leads in vocal bars & adds gap call-response motifs."""

    agent_name = "VocalPocketSpecialist"
    role_id = "vocal_pocket"

    def execute(self, ctx: _OrchestrationContext) -> SpecialistPassResult:
        lead_tracks = ctx.tracks.get("lead", ["Lead"])
        active_bars = list(ctx.analysis.active_vocal_bars)
        gap_bars = list(ctx.analysis.breath_gap_bars)
        active_set = set(active_bars)
        safe_gap_bars = [b for b in gap_bars if b not in active_set]

        actions: List[Dict[str, Any]] = []
        daw_actions: List[Dict[str, Any]] = []

        if not ctx.config.enabled:
            return SpecialistPassResult(
                agent=self.agent_name,
                role_id=self.role_id,
                status="skipped",
                rationale="VocalPocketConfig.enabled is False; lead pocket carving skipped.",
                actions=[],
                daw_actions=[],
                metrics={"carved_bars": 0, "call_response_bars": 0},
            )

        # 1. Carve / duck competing melodic lead notes strictly inside active vocal bars
        if ctx.config.carve_lead_in_vocal_bars and active_bars:
            for start_b, end_b in _contiguous_bar_ranges(active_bars):
                actions.append({
                    "directive": "carve_lead_pocket",
                    "target_role": "lead",
                    "target_tracks": list(lead_tracks),
                    "start_bar": start_b,
                    "end_bar": end_b,
                    "lead_velocity_scale": ctx.config.lead_velocity_scale,
                    "mid_density_cap": ctx.config.mid_density_cap,
                    "protected_midi_range": [
                        ctx.config.vocal_register_midi[0],
                        ctx.config.vocal_register_midi[1],
                    ],
                    "note": "Duck/carve competing melodic lead phrases colliding with active singing.",
                })

            # Convert lead_velocity_scale -> gentle dB attenuation alongside MIDI velocity scaling
            duck_db = round(max(-9.0, min(-1.5, 20.0 * math.log10(max(0.2, ctx.config.lead_velocity_scale)))), 2)
            for idx_l, lead_name in enumerate(lead_tracks[:2]):
                daw_actions.append({
                    "tool_name": "scale_track_velocity",
                    "params": {"track": lead_name, "factor": ctx.config.lead_velocity_scale},
                    "summary": f"Carve {lead_name} velocity to {int(round(ctx.config.lead_velocity_scale * 100))}% for vocal pocket",
                })
                daw_actions.append({
                    "tool_name": "set_track_volume",
                    "params": {"track": lead_name, "delta_db": duck_db},
                    "summary": f"Duck {lead_name} by {duck_db:g} dB during vocal pocket",
                })
                pan_pos = 0.30 if idx_l % 2 == 0 else -0.30
                daw_actions.append({
                    "tool_name": "set_track_pan",
                    "params": {"track": lead_name, "pan": pan_pos},
                    "summary": f"Pan {lead_name} off-center ({int(round(pan_pos * 100)):+d}%) away from lead vocal",
                })

        # 2. Schedule call-and-response counter-melody motifs strictly inside breath_gap_bars
        call_response_motifs: List[Dict[str, Any]] = []
        if ctx.config.call_response_in_gaps and safe_gap_bars:
            reg_lo, reg_hi = ctx.config.vocal_register_midi
            anchor_midi = ctx.analysis.estimated_midi_center or ((reg_lo + reg_hi) // 2)
            motif_lo = max(48, min(90, anchor_midi + 2))
            motif_hi = max(motif_lo + 4, min(96, anchor_midi + 9))
            for gap_bar in safe_gap_bars:
                motif = {
                    "directive": "call_response_counter_melody",
                    "target_role": "lead",
                    "target_tracks": list(lead_tracks),
                    "bar": gap_bar,
                    "start_bar": gap_bar,
                    "end_bar": gap_bar + 1,
                    "motif_type": "call_response_answer",
                    "target_midi_range": [motif_lo, motif_hi],
                    "velocity_scale": 0.88,
                    "note": "Short counter-melody answer placed strictly inside vocal breath gap.",
                }
                actions.append(motif)
                call_response_motifs.append(motif)

        rationale = (
            f"Carved competing melodic lead density (cap={ctx.config.mid_density_cap}, "
            f"vel_scale={ctx.config.lead_velocity_scale}) across {len(active_bars)} active vocal bar(s) "
            f"and scheduled {len(call_response_motifs)} call-and-response motif(s) strictly in breath-gap bars "
            f"{safe_gap_bars[:8]}."
        )
        return SpecialistPassResult(
            agent=self.agent_name,
            role_id=self.role_id,
            status="completed",
            rationale=rationale,
            actions=actions,
            daw_actions=daw_actions,
            metrics={
                "carved_bars": len(active_bars) if ctx.config.carve_lead_in_vocal_bars else 0,
                "call_response_bars": len(call_response_motifs),
                "lead_tracks_carved": list(lead_tracks[:2]),
            },
        )


class MixHeadroomCritic:
    """Specialist 4: Verifies 300 Hz - 3 kHz vocal headroom, collision score & safe DAW micro-batch."""

    agent_name = "MixHeadroomCritic"
    role_id = "mix_headroom_critic"

    def execute(
        self,
        ctx: _OrchestrationContext,
        prior_passes: Sequence[SpecialistPassResult],
        *,
        settings_store: Optional[AgentSettingsStore] = None,
        agency_mode: Union[AgencyMode, str] = AgencyMode.ONE_CLICK,
        enabled_tool_ids: Optional[Sequence[str]] = None,
    ) -> Tuple[
        SpecialistPassResult,
        float,
        float,
        List[Dict[str, Any]],
        Optional[Dict[str, Any]],
        List[Dict[str, Any]],
    ]:
        lead_tracks = ctx.tracks.get("lead", [])
        harmony_tracks = ctx.tracks.get("harmony", [])
        midrange_track_count = len(lead_tracks) + len(harmony_tracks)

        # Estimate pre-carve 300 Hz - 3 kHz mid-range clutter & lead-vs-vocal collision (0..1)
        active_ratio = len(ctx.analysis.active_vocal_bars) / float(max(1, ctx.analysis.total_bars))
        plan_lead_density = 0.65
        if isinstance(ctx.score_plan, dict) and isinstance(ctx.score_plan.get("tracks"), list):
            lead_densities = [
                float(t["density"])
                for t in ctx.score_plan["tracks"]
                if isinstance(t, dict)
                and str(t.get("role") or "").lower() in ("lead", "melody", "strings")
                and isinstance(t.get("density"), (int, float))
            ]
            if lead_densities:
                plan_lead_density = sum(lead_densities) / float(len(lead_densities))

        pre_collision = min(
            1.0,
            max(
                0.05,
                0.20
                + 0.35 * min(1.0, midrange_track_count / 3.0)
                + 0.30 * plan_lead_density
                + 0.15 * active_ratio,
            ),
        )

        # Collect candidate DAW actions across specialists (deduplicated by (tool_name, track/bus))
        raw_candidates: List[Dict[str, Any]] = []
        seen_keys: set[Tuple[str, str]] = set()
        for sp in prior_passes:
            for act in sp.daw_actions:
                tname = str(act.get("tool_name") or "").strip().lower()
                raw_p = act.get("params")
                params: Dict[str, Any] = raw_p if isinstance(raw_p, dict) else {}
                target_k = str(params.get("track") or params.get("bus") or "")
                dedup_k = (tname, target_k.lower())
                if dedup_k in seen_keys:
                    continue
                seen_keys.add(dedup_k)
                raw_candidates.append(act)

        # Add gentle master reverb headroom control if vocal takes up >= 40% of bars and pocket is enabled
        if ctx.config.enabled and active_ratio >= 0.40 and len(raw_candidates) < MAX_DAW_ACTIONS_PER_TURN:
            raw_candidates.append({
                "tool_name": "set_fx_param",
                "params": {"bus": "master", "fx": "reverb", "param": "wet", "value": 0.22},
                "summary": "Keep master reverb wet at 22% to preserve upfront vocal intelligibility",
            })

        # Strictly validate & cap at <= 16 undoable actions via DawToolExecutor validator
        valid_daw_actions, _activities = validate_daw_actions(
            raw_candidates[:MAX_DAW_ACTIONS_PER_TURN],
            settings_store=settings_store,
            agency_mode=agency_mode,
            enabled_tool_ids=enabled_tool_ids,
        )

        # Compute post-carve collision & vocal headroom score (0..1)
        if ctx.config.enabled and ctx.config.carve_lead_in_vocal_bars:
            carve_factor = (1.0 - ctx.config.lead_velocity_scale) * 0.65 + (1.0 - ctx.config.mid_density_cap) * 0.35
            post_collision = max(0.05, round(pre_collision * (1.0 - 0.65 * carve_factor), 3))
        else:
            post_collision = round(pre_collision, 3)

        headroom_margin_bonus = 0.08 if ctx.config.target_headroom_db <= -6.0 else 0.03
        action_coverage_bonus = 0.07 if valid_daw_actions else 0.0
        headroom_score = round(max(0.0, min(1.0, 1.0 - post_collision + headroom_margin_bonus + action_coverage_bonus)), 3)

        # Build optional ScorePlanV1 patch (non-mutating copy)
        score_plan_patch: Optional[Dict[str, Any]] = None
        if isinstance(ctx.score_plan, dict):
            patched_tracks: List[Dict[str, Any]] = []
            modified_track_names: List[str] = []
            for trk in (ctx.score_plan.get("tracks") or []):
                if not isinstance(trk, dict):
                    continue
                copy_t = dict(trk)
                role = str(copy_t.get("role") or "").strip().lower()
                if ctx.config.enabled and ctx.config.carve_lead_in_vocal_bars and role in ("lead", "melody", "strings"):
                    old_d = float(copy_t.get("density", 0.65)) if isinstance(copy_t.get("density"), (int, float)) else 0.65
                    new_d = round(min(old_d, ctx.config.mid_density_cap), 3)
                    copy_t["density"] = new_d
                    copy_t["pattern_hint"] = str(copy_t.get("pattern_hint") or "vocal_pocket_call_response")
                    modified_track_names.append(str(copy_t.get("instrument") or role))
                elif ctx.config.enabled and role in ("keys", "pad"):
                    old_d = float(copy_t.get("density", 0.55)) if isinstance(copy_t.get("density"), (int, float)) else 0.55
                    copy_t["density"] = round(min(old_d, min(0.60, ctx.config.mid_density_cap + 0.12)), 3)
                    if ctx.analysis.estimated_midi_center is not None and ctx.analysis.estimated_midi_center >= 62:
                        copy_t["octave"] = min(int(copy_t.get("octave", 4)), 3)
                patched_tracks.append(copy_t)

            score_plan_patch = {
                "tracks": patched_tracks,
                "modified_tracks": modified_track_names,
                "vocal_pocket_bars": list(ctx.analysis.active_vocal_bars),
                "call_response_gap_bars": list(ctx.analysis.breath_gap_bars),
                "target_headroom_db": ctx.config.target_headroom_db,
            }

        # Build structured section_regenerator targets (bar- & track-scoped)
        regen_targets: List[Dict[str, Any]] = []
        if ctx.config.enabled:
            if ctx.config.carve_lead_in_vocal_bars and lead_tracks:
                for start_b, end_b in _contiguous_bar_ranges(ctx.analysis.active_vocal_bars)[:4]:
                    regen_targets.append({
                        "start_bar": start_b,
                        "end_bar": end_b,
                        "target_tracks": list(lead_tracks[:2]),
                        "reason": "carve_lead_for_active_vocal_pocket",
                    })
            if ctx.config.call_response_in_gaps and lead_tracks:
                for start_b, end_b in _contiguous_bar_ranges(ctx.analysis.breath_gap_bars)[:4]:
                    regen_targets.append({
                        "start_bar": start_b,
                        "end_bar": end_b,
                        "target_tracks": list(lead_tracks[:2]),
                        "reason": "insert_breath_gap_call_response",
                    })

        critic_actions = [
            {
                "directive": "verify_midrange_headroom_300hz_3khz",
                "target_headroom_db": ctx.config.target_headroom_db,
                "pre_carve_collision_score": round(pre_collision, 3),
                "post_carve_collision_score": post_collision,
                "headroom_score": headroom_score,
                "validated_daw_action_count": len(valid_daw_actions),
                "section_regenerator_target_count": len(regen_targets),
            }
        ]

        rationale = (
            f"Audited 300Hz-3kHz midrange clutter across {midrange_track_count} melodic/harmonic track(s): "
            f"reduced lead-vs-vocal collision from {pre_collision:.2f} -> {post_collision:.2f} "
            f"(headroom_score={headroom_score:.2f}, target={ctx.config.target_headroom_db:g} dB) "
            f"with {len(valid_daw_actions)} validated undoable DAW action(s)."
        )
        critic_pass = SpecialistPassResult(
            agent=self.agent_name,
            role_id=self.role_id,
            status="completed",
            rationale=rationale,
            actions=critic_actions,
            daw_actions=valid_daw_actions,
            metrics={
                "midrange_track_count": midrange_track_count,
                "pre_carve_collision_score": round(pre_collision, 3),
                "collision_score": post_collision,
                "headroom_score": headroom_score,
                "target_headroom_db": ctx.config.target_headroom_db,
                "validated_daw_actions": len(valid_daw_actions),
            },
        )
        return (
            critic_pass,
            headroom_score,
            post_collision,
            valid_daw_actions,
            score_plan_patch,
            regen_targets,
        )


def orchestrate_vocal_overdub(
    wav_path: Optional[str] = None,
    *,
    genre_id: str = "pop",
    bpm: float = 120.0,
    time_signature: Tuple[int, int] = (4, 4),
    total_bars: Optional[int] = None,
    score_plan: Optional[Dict[str, Any]] = None,
    daw_state: Optional[Dict[str, Any]] = None,
    vocal_pocket: Optional[Union[VocalPocketConfig, Dict[str, Any], bool]] = None,
    settings_store: Optional[AgentSettingsStore] = None,
    agency_mode: Union[AgencyMode, str] = AgencyMode.ONE_CLICK,
    enabled_tool_ids: Optional[Sequence[str]] = None,
) -> Dict[str, Any]:
    """Run the 4-specialist vocal overdub orchestration pipeline.

    - If ``wav_path`` is provided (non-empty), runs reactive WAV take analysis.
    - If ``wav_path`` is None/empty, runs proactive ``vocal_ready`` pocket carving.
    """
    cfg = VocalPocketConfig.from_raw(vocal_pocket)
    if not cfg.key_hint and isinstance(score_plan, dict) and score_plan.get("key"):
        key_s = str(score_plan.get("key") or "").strip()
        mode_s = str(score_plan.get("mode") or "").strip()
        cfg.key_hint = f"{key_s} {mode_s}".strip() if key_s else None

    eff_bpm = _clamp_float(
        bpm if bpm > 0 else (score_plan.get("bpm") if isinstance(score_plan, dict) else 120.0),
        30.0,
        260.0,
        120.0,
    )
    eff_ts = (
        _clamp_int(time_signature[0], 1, 32, 4) if len(time_signature) >= 1 else 4,
        _clamp_int(time_signature[1], 1, 32, 4) if len(time_signature) >= 2 else 4,
    )

    cleaned_wav = str(wav_path or "").strip()
    if cleaned_wav:
        mode = "reactive_audio"
        analysis = analyze_vocal_take(
            cleaned_wav,
            bpm=eff_bpm,
            time_signature=eff_ts,
            key_hint=cfg.key_hint,
            vocal_register_midi=cfg.vocal_register_midi,
        )
    else:
        mode = "vocal_ready"
        analysis = build_proactive_vocal_analysis(
            bpm=eff_bpm,
            time_signature=eff_ts,
            total_bars=total_bars,
            score_plan=score_plan,
            config=cfg,
        )

    eff_genre = str(genre_id or (score_plan.get("genre") if isinstance(score_plan, dict) else "") or "pop").strip()
    tracks = _classify_session_tracks(daw_state, score_plan)
    ctx = _OrchestrationContext(
        analysis=analysis,
        config=cfg,
        genre_id=eff_genre,
        mode=mode,
        tracks=tracks,
        score_plan=score_plan if isinstance(score_plan, dict) else None,
        daw_state=daw_state if isinstance(daw_state, dict) else None,
    )

    rhythm_res = RhythmGrooveSpecialist().execute(ctx)
    harmony_res = HarmonyChordSpecialist().execute(ctx)
    pocket_res = VocalPocketSpecialist().execute(ctx)
    (
        critic_res,
        headroom_score,
        collision_score,
        valid_daw_actions,
        score_plan_patch,
        regen_targets,
    ) = MixHeadroomCritic().execute(
        ctx,
        (rhythm_res, harmony_res, pocket_res),
        settings_store=settings_store,
        agency_mode=agency_mode,
        enabled_tool_ids=enabled_tool_ids,
    )

    specialists = [
        rhythm_res.to_dict(),
        harmony_res.to_dict(),
        pocket_res.to_dict(),
        critic_res.to_dict(),
    ]

    summary = (
        f"Vocal overdub orchestration ({mode}, {eff_genre}, {analysis.total_bars} bars): "
        f"{len(analysis.active_vocal_bars)} active vocal bar(s), {len(analysis.breath_gap_bars)} breath gap(s), "
        f"register={analysis.estimated_register}, headroom_score={headroom_score:.2f}, "
        f"{len(valid_daw_actions)} undoable DAW action(s)."
    )

    return {
        "status": "ok",
        "mode": mode,
        "genre_id": eff_genre,
        "vocal_analysis": analysis.to_dict(),
        "vocal_pocket": cfg.to_dict(),
        "specialists": specialists,
        "headroom_score": headroom_score,
        "collision_score": collision_score,
        "daw_actions": valid_daw_actions,
        "score_plan_patch": score_plan_patch,
        "section_regenerator_targets": regen_targets,
        "summary": summary,
    }
