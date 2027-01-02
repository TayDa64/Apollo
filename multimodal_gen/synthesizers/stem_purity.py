"""Pure-Python single-instrument neural stem purity analyzer, prompt scrubber & DSP bleed cleanup.

Zero heavy dependencies: stdlib only (``dataclasses``, ``io``, ``math``, ``re``,
``struct``, ``wave``, ``typing``) so this module runs identically in Apollo
Desktop's embeddable Python 3.13, CI, and standalone Colab/local GPU runtimes
without requiring ``numpy``, ``scipy``, ``torch``, ``librosa``, or ``demucs``.

Capabilities:
1. ``strip_competing_instruments_for_role(prompt, role)``:
   Generalizes competing-instrument scrubbing across all 14 Apollo stem roles
   while preserving mood, genre, tempo, articulation, and target-role nouns.
2. ``analyze_stem_purity(wav_bytes, role)``:
   Deterministic, fast O(N) spectral & envelope bleed analyzer measuring:
   - Sub-bass rumble / kick-bass bleed below each role's acoustic floor
   - High-band cymbal/hi-hat bleed above ``bass`` fundamental/harmonics
   - Percussive drum-transient spikes inside sustained melodic roles
   - DC bias & near-silence collapse detection
   Produces a composite ``purity_score`` in ``[0.0, 1.0]`` plus actionable
   ``bleed_flags``, ``needs_bleed_strip``, and ``needs_spectral_cleanup``.
3. ``clean_stem_bleed_wav_bytes(wav_bytes, role)``:
   Zero-VRAM, zero-copy-on-clean role-aware DSP cleanup (DC blocker, 24 dB/oct
   Butterworth sub-bass HPF / bass LPF, stereo-linked transient bleed tamer)
   protected by strict non-collapse and purity-monotonicity guards.
"""

from __future__ import annotations

import io
import math
import re
import struct
import wave
from dataclasses import dataclass
from typing import Any, Dict, List, Optional, Tuple


STEM_PURITY_VERSION = "24A"

_SQRT2_INV = 0.7071067811865476
_TWO_PI = 2.0 * math.pi

# Safety thresholds aligned with apollo_slice12_ace_step_colab.py
CLEANUP_COLLAPSE_PEAK_DBFS = -50.0
CLEANUP_COLLAPSE_RMS_DBFS = -55.0
CLEANUP_MAX_RMS_DROP_DB = 12.0
DC_OFFSET_FLAG_THRESHOLD = 0.005
NEAR_SILENT_PEAK_DBFS = -50.0

# Max seconds analyzed across up to 3 evenly spaced windows (start/mid/end)
# so purity scoring stays fast (~15-40ms pure-Python) even on 60s stems.
_MAX_ANALYSIS_SECONDS = 4.5


# =============================================================================
# 1. Generalized 14-Role Competing-Instrument Prompt Scrubber
# =============================================================================

_INSTRUMENT_FAMILY_PATTERNS: Dict[str, str] = {
    "drums_perc": (
        r"drum\s+kits?|drums?|kick\s+drums?|kicks?|snare\s+drums?|snares?|"
        r"hi-?hats?|cymbals?|claps?|percussion|congas?|bongos?|timbales?|"
        r"shakers?|tambourines?|timpani|808\s+drums?|breakbeats?"
    ),
    "bass": (
        r"basslines?|sub[\s-]+bass|808\s+bass|808s?|electric\s+bass|"
        r"upright\s+bass|acoustic\s+bass|synth\s+bass|bass\s+guitars?|contrabass"
    ),
    "keys": (
        r"grand\s+pianos?|acoustic\s+pianos?|electric\s+pianos?|pianos?|"
        r"rhodes|wurlitzers?|keyboards?|organs?|hammond|clavinets?|harpsichords?"
    ),
    "strings": (
        r"string\s+sections?|string\s+ensembles?|bowed\s+strings?|strings|"
        r"violins?|violas?|cellos?|fiddles?|harps?"
    ),
    "brass": (
        r"brass\s+sections?|brass|trumpets?|trombones?|french\s+horns?|"
        r"tubas?|flugelhorns?|horns?|saxophones?|saxes?"
    ),
    "woodwinds": (
        r"woodwinds?|flutes?|oboes?|clarinets?|bassoons?|piccolos?|recorders?|washint"
    ),
    "guitar": (
        r"acoustic\s+guitars?|electric\s+guitars?|rhythm\s+guitars?|lead\s+guitars?|guitars?"
    ),
    "vocals": (
        r"backing\s+vocals?|choirs?|choral|vocals?|singers?|vocalists?"
    ),
    "synths": (
        r"synth\s+leads?|synth\s+pads?|synthesizers?|synths?|arpeggiators?"
    ),
}

# For each target role, which competing families must be scrubbed from inherited song prompts.
_ROLE_COMPETING_FAMILIES: Dict[str, Tuple[str, ...]] = {
    "brass": ("drums_perc", "bass", "keys", "strings", "woodwinds", "guitar", "vocals", "synths"),
    "strings": ("drums_perc", "bass", "keys", "brass", "woodwinds", "guitar", "vocals", "synths"),
    "woodwinds": ("drums_perc", "bass", "keys", "brass", "strings", "guitar", "vocals", "synths"),
    "guitar": ("drums_perc", "bass", "keys", "brass", "strings", "woodwinds", "vocals", "synths"),
    "keys": ("drums_perc", "bass", "brass", "strings", "woodwinds", "guitar", "vocals"),
    "pad": ("drums_perc", "bass", "brass", "guitar", "vocals"),
    "synth_lead": ("drums_perc", "bass", "keys", "brass", "strings", "woodwinds", "guitar", "vocals"),
    "lead": ("drums_perc", "bass", "keys", "vocals"),
    "solo": ("drums_perc", "bass", "keys", "vocals"),
    "vocal_texture": ("drums_perc", "bass", "keys", "brass", "strings", "woodwinds", "guitar", "synths"),
    "choir": ("drums_perc", "bass", "keys", "brass", "guitar", "synths"),
    "bass": ("drums_perc", "keys", "brass", "strings", "woodwinds", "guitar", "vocals"),
    "drums": ("bass", "keys", "brass", "strings", "woodwinds", "guitar", "vocals", "synths"),
    "percussion": ("bass", "keys", "brass", "strings", "woodwinds", "guitar", "vocals", "synths"),
}


def _compile_role_regexes() -> Dict[str, re.Pattern[str]]:
    compiled: Dict[str, re.Pattern[str]] = {}
    for role, families in _ROLE_COMPETING_FAMILIES.items():
        combined = "|".join(_INSTRUMENT_FAMILY_PATTERNS[fam] for fam in families)
        compiled[role] = re.compile(rf"\b(?:{combined})\b", re.IGNORECASE)
    return compiled


_ROLE_COMPETING_REGEXES: Dict[str, re.Pattern[str]] = _compile_role_regexes()


def strip_competing_instruments_for_role(prompt: str, role: str) -> str:
    """Remove competing instrument nouns from inherited song prompts for any stem role.

    Preserves all target-role nouns, tempo/mood/genre adjectives, and phrasing
    descriptors while scrubbing stray ensemble instruments (e.g. drums, piano,
    808 bass, strings, brass) that otherwise bias diffusion models toward
    generating full-band mixes instead of an isolated solo stem.
    """
    text = str(prompt or "").strip()
    if not text:
        return text
    norm_role = str(role or "").strip().lower()
    pattern = _ROLE_COMPETING_REGEXES.get(norm_role)
    if pattern is None:
        return text

    cleaned = pattern.sub("", text)
    if cleaned == text:
        return text

    cleaned = re.sub(r"\s*,\s*(?:,\s*)+", ", ", cleaned)
    cleaned = re.sub(r"\b(with|featuring|over|under|plus)\s*,\s*(?:and\b)?", r"\1 ", cleaned, flags=re.IGNORECASE)
    cleaned = re.sub(r"\b(with|featuring|over|under|plus)\s+and\b", r"\1", cleaned, flags=re.IGNORECASE)
    cleaned = re.sub(r",\s*and\s*(?=$|,)", "", cleaned, flags=re.IGNORECASE)
    cleaned = re.sub(r"\band\s*(?=$|,)", "", cleaned, flags=re.IGNORECASE)
    cleaned = re.sub(r"\b(with|featuring|over|under|plus)\s*$", "", cleaned, flags=re.IGNORECASE)
    cleaned = re.sub(r"^\s*(?:,|and\b|with\b|over\b)\s*", "", cleaned, flags=re.IGNORECASE)
    cleaned = re.sub(r"\s*,\s*", ", ", cleaned)
    cleaned = re.sub(r"\s{2,}", " ", cleaned).strip(" ,")
    return cleaned


# =============================================================================
# 2. Role Spectral Profiles & Pure-Stdlib Purity Analyzer
# =============================================================================


@dataclass(frozen=True)
class RolePurityProfile:
    """Expected acoustic boundaries & bleed detection thresholds for one stem role."""

    role: str
    hpf_hz: float
    sub_measure_hz: float
    sub_max_ratio: Optional[float]
    lpf_hz: Optional[float] = None
    high_measure_hz: Optional[float] = None
    high_max_ratio: Optional[float] = None
    transient_max_ratio: Optional[float] = None
    allow_prompt_only_demucs: bool = True


ROLE_PURITY_PROFILES: Dict[str, RolePurityProfile] = {
    "brass": RolePurityProfile(
        role="brass",
        hpf_hz=105.0,
        sub_measure_hz=90.0,
        sub_max_ratio=0.07,
        transient_max_ratio=None,  # Brass stabs naturally have brisk attacks
        allow_prompt_only_demucs=True,
    ),
    "strings": RolePurityProfile(
        role="strings",
        hpf_hz=90.0,
        sub_measure_hz=78.0,
        sub_max_ratio=0.06,
        transient_max_ratio=0.09,
        allow_prompt_only_demucs=True,
    ),
    "woodwinds": RolePurityProfile(
        role="woodwinds",
        hpf_hz=120.0,
        sub_measure_hz=100.0,
        sub_max_ratio=0.06,
        transient_max_ratio=0.12,
        allow_prompt_only_demucs=True,
    ),
    "vocal_texture": RolePurityProfile(
        role="vocal_texture",
        hpf_hz=110.0,
        sub_measure_hz=95.0,
        sub_max_ratio=0.06,
        transient_max_ratio=0.10,
        allow_prompt_only_demucs=True,
    ),
    "choir": RolePurityProfile(
        role="choir",
        hpf_hz=105.0,
        sub_measure_hz=90.0,
        sub_max_ratio=0.06,
        transient_max_ratio=0.08,
        allow_prompt_only_demucs=True,
    ),
    "pad": RolePurityProfile(
        role="pad",
        hpf_hz=75.0,
        sub_measure_hz=65.0,
        sub_max_ratio=0.08,
        transient_max_ratio=0.07,
        allow_prompt_only_demucs=True,
    ),
    "guitar": RolePurityProfile(
        role="guitar",
        hpf_hz=80.0,
        sub_measure_hz=68.0,
        sub_max_ratio=0.07,
        transient_max_ratio=None,
        allow_prompt_only_demucs=True,
    ),
    "lead": RolePurityProfile(
        role="lead",
        hpf_hz=95.0,
        sub_measure_hz=80.0,
        sub_max_ratio=0.07,
        transient_max_ratio=None,
        allow_prompt_only_demucs=True,
    ),
    "solo": RolePurityProfile(
        role="solo",
        hpf_hz=95.0,
        sub_measure_hz=80.0,
        sub_max_ratio=0.07,
        transient_max_ratio=None,
        allow_prompt_only_demucs=True,
    ),
    "synth_lead": RolePurityProfile(
        role="synth_lead",
        hpf_hz=95.0,
        sub_measure_hz=80.0,
        sub_max_ratio=0.07,
        transient_max_ratio=None,
        allow_prompt_only_demucs=True,
    ),
    "keys": RolePurityProfile(
        role="keys",
        hpf_hz=52.0,
        sub_measure_hz=45.0,
        sub_max_ratio=0.11,
        transient_max_ratio=None,
        allow_prompt_only_demucs=False,
    ),
    "bass": RolePurityProfile(
        role="bass",
        hpf_hz=28.0,
        sub_measure_hz=24.0,
        sub_max_ratio=None,
        lpf_hz=3200.0,
        high_measure_hz=3800.0,
        high_max_ratio=0.12,
        transient_max_ratio=None,
        allow_prompt_only_demucs=False,
    ),
    "drums": RolePurityProfile(
        role="drums",
        hpf_hz=28.0,
        sub_measure_hz=24.0,
        sub_max_ratio=None,
        allow_prompt_only_demucs=False,
    ),
    "percussion": RolePurityProfile(
        role="percussion",
        hpf_hz=28.0,
        sub_measure_hz=24.0,
        sub_max_ratio=None,
        allow_prompt_only_demucs=False,
    ),
}

_DEFAULT_PROFILE = RolePurityProfile(
    role="lead",
    hpf_hz=90.0,
    sub_measure_hz=78.0,
    sub_max_ratio=0.07,
    transient_max_ratio=None,
    allow_prompt_only_demucs=True,
)


def get_role_purity_profile(role: str) -> RolePurityProfile:
    return ROLE_PURITY_PROFILES.get(str(role or "").strip().lower(), _DEFAULT_PROFILE)


@dataclass(frozen=True)
class StemPurityReport:
    """Deterministic acoustic purity diagnostics for a single generated stem WAV."""

    role: str
    purity_score: float
    bleed_flags: Tuple[str, ...]
    sub_bass_ratio: float
    high_band_ratio: float
    percussive_transient_ratio: float
    dc_offset: float
    peak_dbfs: float
    rms_dbfs: float
    needs_bleed_strip: bool
    needs_spectral_cleanup: bool
    purity_version: str = STEM_PURITY_VERSION

    def to_dict(self) -> Dict[str, Any]:
        return {
            "purity_version": self.purity_version,
            "role": self.role,
            "purity_score": round(float(self.purity_score), 4),
            "bleed_flags": list(self.bleed_flags),
            "sub_bass_ratio": round(float(self.sub_bass_ratio), 4),
            "high_band_ratio": round(float(self.high_band_ratio), 4),
            "percussive_transient_ratio": round(float(self.percussive_transient_ratio), 4),
            "dc_offset": round(float(self.dc_offset), 5),
            "peak_dbfs": round(float(self.peak_dbfs), 2),
            "rms_dbfs": round(float(self.rms_dbfs), 2),
            "needs_bleed_strip": bool(self.needs_bleed_strip),
            "needs_spectral_cleanup": bool(self.needs_spectral_cleanup),
        }


# =============================================================================
# Pure-Stdlib PCM & Butterworth Biquad Helpers
# =============================================================================


def _decode_pcm_slice(frames: bytes, sampwidth: int, sample_count: int) -> List[float]:
    if sampwidth == 2:
        vals = struct.unpack(f"<{sample_count}h", frames[: sample_count * 2])
        inv = 1.0 / 32768.0
        return [v * inv for v in vals]
    if sampwidth == 4:
        vals = struct.unpack(f"<{sample_count}i", frames[: sample_count * 4])
        inv = 1.0 / 2147483648.0
        return [v * inv for v in vals]
    if sampwidth == 3:
        mv = memoryview(frames)
        inv = 1.0 / 8388608.0
        return [
            int.from_bytes(mv[idx : idx + 3], byteorder="little", signed=True) * inv
            for idx in range(0, sample_count * 3, 3)
        ]
    inv = 1.0 / 128.0
    return [(b - 128) * inv for b in frames[:sample_count]]


def _read_wav_pcm(wav_bytes: bytes) -> Optional[Tuple[int, int, int, int, List[float]]]:
    """Decode full PCM WAV bytes to interleaved float samples in ``[-1, 1]``."""
    if not isinstance(wav_bytes, (bytes, bytearray)) or len(wav_bytes) < 44:
        return None
    raw = bytes(wav_bytes)
    if raw[:4] != b"RIFF" or raw[8:12] != b"WAVE":
        return None
    try:
        with wave.open(io.BytesIO(raw), "rb") as reader:
            nchannels = reader.getnchannels()
            sampwidth = reader.getsampwidth()
            sample_rate = reader.getframerate()
            nframes = reader.getnframes()
            if nchannels < 1 or sampwidth not in (1, 2, 3, 4) or sample_rate < 8000 or nframes <= 0:
                return None
            frames = reader.readframes(nframes)
    except (wave.Error, EOFError, OSError):
        return None

    frame_bytes = nchannels * sampwidth
    actual_frames = len(frames) // frame_bytes
    if actual_frames <= 0:
        return None
    floats = _decode_pcm_slice(frames, sampwidth, actual_frames * nchannels)
    return nchannels, sampwidth, sample_rate, actual_frames, floats


def _read_analysis_windows_mono(
    wav_bytes: bytes,
) -> Optional[Tuple[int, List[float], float, float, float]]:
    """Read up to 3 representative windows (<= 4.5s total) without decoding full long stems.

    Returns ``(sample_rate, mono_samples, peak_lin, rms_lin, dc_offset)``.
    """
    if not isinstance(wav_bytes, (bytes, bytearray)) or len(wav_bytes) < 44:
        return None
    raw = bytes(wav_bytes)
    if raw[:4] != b"RIFF" or raw[8:12] != b"WAVE":
        return None
    try:
        with wave.open(io.BytesIO(raw), "rb") as reader:
            nchannels = reader.getnchannels()
            sampwidth = reader.getsampwidth()
            sample_rate = reader.getframerate()
            nframes = reader.getnframes()
            if nchannels < 1 or sampwidth not in (1, 2, 3, 4) or sample_rate < 8000 or nframes <= 0:
                return None

            max_frames = max(1, int(round(_MAX_ANALYSIS_SECONDS * sample_rate)))
            if nframes <= max_frames:
                ranges = [(0, nframes)]
            else:
                win = max(1, max_frames // 3)
                mid = max(0, (nframes - win) // 2)
                end = max(0, nframes - win)
                ranges = [(0, win), (mid, mid + win), (end, end + win)]

            frame_bytes = nchannels * sampwidth
            chunks: List[bytes] = []
            for start, stop in ranges:
                reader.setpos(start)
                chunk = reader.readframes(stop - start)
                if chunk:
                    chunks.append(chunk)
    except (wave.Error, EOFError, OSError):
        return None

    joined = b"".join(chunks)
    actual_frames = len(joined) // frame_bytes
    if actual_frames <= 0:
        return None

    floats = _decode_pcm_slice(joined, sampwidth, actual_frames * nchannels)
    peak_lin = 0.0
    sum_sq = 0.0
    sum_val = 0.0
    for x in floats:
        ax = -x if x < 0.0 else x
        if ax > peak_lin:
            peak_lin = ax
        sum_sq += x * x
        sum_val += x

    total_samples = len(floats)
    rms_lin = math.sqrt(sum_sq / float(max(1, total_samples)))
    dc_offset = abs(sum_val / float(max(1, total_samples)))

    if nchannels == 1:
        mono = floats
    elif nchannels == 2:
        mono = [0.5 * (floats[idx] + floats[idx + 1]) for idx in range(0, total_samples, 2)]
    else:
        inv_ch = 1.0 / float(nchannels)
        mono = [
            sum(floats[fi * nchannels : (fi + 1) * nchannels]) * inv_ch
            for fi in range(actual_frames)
        ]

    return sample_rate, mono, peak_lin, rms_lin, dc_offset


def _write_wav_pcm(
    floats: List[float],
    *,
    nchannels: int,
    sampwidth: int,
    sample_rate: int,
) -> bytes:
    if sampwidth == 2:
        clamped = [max(-32767, min(32767, int(round(s * 32767.0)))) for s in floats]
        pcm = struct.pack(f"<{len(clamped)}h", *clamped)
    elif sampwidth == 4:
        max_i32 = 2147483647
        clamped = [max(-max_i32, min(max_i32, int(round(s * max_i32)))) for s in floats]
        pcm = struct.pack(f"<{len(clamped)}i", *clamped)
    elif sampwidth == 3:
        max_i24 = 8388607
        out = bytearray(len(floats) * 3)
        pos = 0
        for s in floats:
            val = max(-max_i24, min(max_i24, int(round(s * max_i24))))
            out[pos : pos + 3] = val.to_bytes(3, byteorder="little", signed=True)
            pos += 3
        pcm = bytes(out)
    else:
        pcm = bytes(max(0, min(255, int(round(s * 127.0)) + 128)) for s in floats)

    buf = io.BytesIO()
    with wave.open(buf, "wb") as writer:
        writer.setnchannels(nchannels)
        writer.setsampwidth(sampwidth)
        writer.setframerate(sample_rate)
        writer.writeframes(pcm)
    return buf.getvalue()


def _biquad_butterworth_coeffs(
    kind: str,
    cutoff_hz: float,
    sample_rate: int,
    q: float = _SQRT2_INV,
) -> Tuple[float, float, float, float, float]:
    """Return Direct Form II Transposed ``(b0, b1, b2, a1, a2)`` coefficients."""
    sr = max(8000.0, float(sample_rate))
    fc = max(15.0, min(sr * 0.44, float(cutoff_hz)))
    w0 = _TWO_PI * fc / sr
    cos_w0 = math.cos(w0)
    sin_w0 = math.sin(w0)
    alpha = sin_w0 / (2.0 * max(0.35, float(q)))
    inv_a0 = 1.0 / (1.0 + alpha)

    if kind == "hpf":
        half_one_plus = 0.5 * (1.0 + cos_w0)
        b0 = half_one_plus * inv_a0
        b1 = -(1.0 + cos_w0) * inv_a0
        b2 = half_one_plus * inv_a0
    else:  # lpf
        half_one_minus = 0.5 * (1.0 - cos_w0)
        b0 = half_one_minus * inv_a0
        b1 = (1.0 - cos_w0) * inv_a0
        b2 = half_one_minus * inv_a0

    a1 = (-2.0 * cos_w0) * inv_a0
    a2 = (1.0 - alpha) * inv_a0
    return b0, b1, b2, a1, a2


def _biquad_filter_mono(
    samples: List[float],
    coeffs: Tuple[float, float, float, float, float],
) -> List[float]:
    b0, b1, b2, a1, a2 = coeffs
    z1 = 0.0
    z2 = 0.0
    out = [0.0] * len(samples)
    for i, x in enumerate(samples):
        y = b0 * x + z1
        z1 = b1 * x - a1 * y + z2
        z2 = b2 * x - a2 * y
        out[i] = y
    return out


def _biquad_energy_mono(
    samples: List[float],
    coeffs: Tuple[float, float, float, float, float],
    *,
    warmup_frames: int = 0,
) -> float:
    """Measure sum-of-squares after one 2nd-order Butterworth stage without allocating."""
    b0, b1, b2, a1, a2 = coeffs
    z1 = 0.0
    z2 = 0.0
    sq = 0.0
    for i, x in enumerate(samples):
        y = b0 * x + z1
        z1 = b1 * x - a1 * y + z2
        z2 = b2 * x - a2 * y
        if i >= warmup_frames:
            sq += y * y
    return sq


def _compute_percussive_transient_ratio(mono: List[float], sample_rate: int) -> float:
    """Measure fraction of energy residing in sharp ~12 ms percussive drum-like spikes.

    Smooth swells and steady tones yield ~0.0; isolated kick/snare/hi-hat hits
    superimposed on a sustained melodic bed yield ~0.20..0.75.
    """
    frame_len = max(64, int(round(0.012 * sample_rate)))  # 12 ms frames
    n_frames = len(mono) // frame_len
    if n_frames < 7:
        return 0.0

    frame_rms: List[float] = [0.0] * n_frames
    inv_len = 1.0 / float(frame_len)
    for fi in range(n_frames):
        base = fi * frame_len
        sq = 0.0
        for s in mono[base : base + frame_len]:
            sq += s * s
        frame_rms[fi] = math.sqrt(sq * inv_len)

    mean_rms = sum(frame_rms) / float(n_frames)
    if mean_rms <= 1e-6:
        return 0.0

    # Compare each frame to its local 11-frame (~132 ms) median envelope
    half_win = 5
    spike_energy = 0.0
    total_energy = 0.0
    floor_rms = mean_rms * 0.12

    for fi in range(n_frames):
        r = frame_rms[fi]
        e = r * r
        total_energy += e
        if r < floor_rms:
            continue
        lo = max(0, fi - half_win)
        hi = min(n_frames, fi + half_win + 1)
        window = sorted(frame_rms[lo:hi])
        local_med = window[len(window) // 2]
        # True drum hits jump sharply above both the local sustained bed and a quiet-onset guard.
        # By Parseval's additivity (E_total = E_bed + E_drum), excess transient energy is r^2 - local_med^2.
        threshold = max(local_med * 2.10, mean_rms * 0.55)
        if r > threshold:
            spike_energy += max(0.0, e - local_med * local_med)

    if total_energy <= 1e-12:
        return 0.0
    return max(0.0, min(1.0, spike_energy / total_energy))


def analyze_stem_purity(wav_bytes: bytes, role: str) -> StemPurityReport:
    """Analyze single-instrument solo-stem purity using pure stdlib DSP."""
    norm_role = str(role or "lead").strip().lower()
    profile = get_role_purity_profile(norm_role)

    windowed = _read_analysis_windows_mono(wav_bytes)
    if windowed is None:
        return StemPurityReport(
            role=norm_role,
            purity_score=0.0,
            bleed_flags=("invalid_wav",),
            sub_bass_ratio=0.0,
            high_band_ratio=0.0,
            percussive_transient_ratio=0.0,
            dc_offset=0.0,
            peak_dbfs=-120.0,
            rms_dbfs=-120.0,
            needs_bleed_strip=False,
            needs_spectral_cleanup=False,
        )

    sample_rate, mono, peak_lin, rms_lin, dc_offset = windowed

    peak_dbfs = -120.0 if peak_lin <= 1e-6 else max(-120.0, 20.0 * math.log10(peak_lin))
    rms_dbfs = -120.0 if rms_lin <= 1e-6 else max(-120.0, 20.0 * math.log10(rms_lin))

    if peak_dbfs < NEAR_SILENT_PEAK_DBFS or not mono:
        return StemPurityReport(
            role=norm_role,
            purity_score=0.0,
            bleed_flags=("near_silent",),
            sub_bass_ratio=0.0,
            high_band_ratio=0.0,
            percussive_transient_ratio=0.0,
            dc_offset=dc_offset,
            peak_dbfs=peak_dbfs,
            rms_dbfs=rms_dbfs,
            needs_bleed_strip=False,
            needs_spectral_cleanup=False,
        )

    # Remove mean from mono analysis slice so DC bias does not masquerade as sub-bass
    mean_mono = sum(mono) / float(len(mono))
    centered = [x - mean_mono for x in mono] if abs(mean_mono) > 1e-7 else mono
    warmup = min(len(centered) // 10, int(round(0.025 * sample_rate)))
    total_sq = sum(x * x for x in centered[warmup:])
    if total_sq <= 1e-12:
        total_sq = 1e-12

    # 1. Sub-bass energy ratio (4th-order Butterworth LPF at profile.sub_measure_hz)
    sub_ratio = 0.0
    if profile.sub_max_ratio is not None:
        lpf_c = _biquad_butterworth_coeffs("lpf", profile.sub_measure_hz, sample_rate)
        stage1 = _biquad_filter_mono(centered, lpf_c)
        sub_sq = _biquad_energy_mono(stage1, lpf_c, warmup_frames=warmup)
        sub_ratio = max(0.0, min(1.0, sub_sq / total_sq))

    # 2. High-band energy ratio (for bass hi-hat/snare bleed above profile.high_measure_hz)
    high_ratio = 0.0
    if profile.high_measure_hz is not None and profile.high_max_ratio is not None:
        hpf_c = _biquad_butterworth_coeffs("hpf", profile.high_measure_hz, sample_rate)
        stage1_hi = _biquad_filter_mono(centered, hpf_c)
        high_sq = _biquad_energy_mono(stage1_hi, hpf_c, warmup_frames=warmup)
        high_ratio = max(0.0, min(1.0, high_sq / total_sq))

    # 3. Percussive drum-transient ratio (for sustained melodic roles)
    transient_ratio = 0.0
    if profile.transient_max_ratio is not None:
        transient_ratio = _compute_percussive_transient_ratio(centered, sample_rate)

    flags: List[str] = []
    penalty = 0.0

    if dc_offset > DC_OFFSET_FLAG_THRESHOLD:
        flags.append("dc_offset")
        penalty += min(0.15, (dc_offset - DC_OFFSET_FLAG_THRESHOLD) * 3.0)

    if profile.sub_max_ratio is not None and sub_ratio > profile.sub_max_ratio:
        flags.append("sub_bass_bleed")
        excess = (sub_ratio - profile.sub_max_ratio) / max(0.05, 1.0 - profile.sub_max_ratio)
        penalty += min(0.55, 0.14 + excess * 0.85)

    if profile.high_max_ratio is not None and high_ratio > profile.high_max_ratio:
        flags.append("high_band_bleed")
        excess = (high_ratio - profile.high_max_ratio) / max(0.05, 1.0 - profile.high_max_ratio)
        penalty += min(0.45, 0.12 + excess * 0.75)

    if profile.transient_max_ratio is not None and transient_ratio > profile.transient_max_ratio:
        flags.append("percussive_drum_bleed")
        excess = (transient_ratio - profile.transient_max_ratio) / max(0.05, 1.0 - profile.transient_max_ratio)
        penalty += min(0.50, 0.16 + excess * 0.80)

    purity_score = max(0.0, min(1.0, 1.0 - penalty))
    needs_spectral_cleanup = bool(flags)
    # Trigger heavier Demucs isolation in prompt_only mode ONLY when significant multi-instrument bleed exists
    severe_bleed = (
        ("sub_bass_bleed" in flags and sub_ratio >= (profile.sub_max_ratio or 0.07) * 2.2)
        or ("percussive_drum_bleed" in flags and transient_ratio >= (profile.transient_max_ratio or 0.22) * 1.45)
        or purity_score < 0.72
    )
    needs_bleed_strip = bool(profile.allow_prompt_only_demucs and severe_bleed)

    return StemPurityReport(
        role=norm_role,
        purity_score=purity_score,
        bleed_flags=tuple(flags),
        sub_bass_ratio=sub_ratio,
        high_band_ratio=high_ratio,
        percussive_transient_ratio=transient_ratio,
        dc_offset=dc_offset,
        peak_dbfs=peak_dbfs,
        rms_dbfs=rms_dbfs,
        needs_bleed_strip=needs_bleed_strip,
        needs_spectral_cleanup=needs_spectral_cleanup,
    )


# =============================================================================
# 3. Zero-VRAM Role-Aware Spectral Cleanup (Zero-Copy on Clean Stems)
# =============================================================================


def _apply_biquad_cascade_interleaved(
    floats: List[float],
    *,
    nchannels: int,
    nframes: int,
    coeffs: Tuple[float, float, float, float, float],
    stages: int = 2,
) -> List[float]:
    """Apply ``stages`` cascaded 2nd-order Butterworth stages per channel in place on a copy."""
    b0, b1, b2, a1, a2 = coeffs
    buf = list(floats)
    for _ in range(stages):
        for ch in range(nchannels):
            z1 = 0.0
            z2 = 0.0
            for idx in range(ch, nframes * nchannels, nchannels):
                x = buf[idx]
                y = b0 * x + z1
                z1 = b1 * x - a1 * y + z2
                z2 = b2 * x - a2 * y
                buf[idx] = y
    return buf


def _apply_transient_bleed_tamer(
    floats: List[float],
    *,
    nchannels: int,
    nframes: int,
    sample_rate: int,
) -> List[float]:
    """Gently tame sharp drum-like transient pokes in sustained melodic stems (stereo-linked)."""
    fast_alpha = 1.0 - math.exp(-1.0 / max(1.0, 0.008 * sample_rate))   # 8 ms
    slow_alpha = 1.0 - math.exp(-1.0 / max(1.0, 0.140 * sample_rate))   # 140 ms
    atk_alpha = 1.0 - math.exp(-1.0 / max(1.0, 0.004 * sample_rate))    # 4 ms gain attack
    rel_alpha = 1.0 - math.exp(-1.0 / max(1.0, 0.035 * sample_rate))    # 35 ms gain release

    env_fast = 0.0
    env_slow = 0.0
    gain = 1.0
    out = list(floats)

    for frame_i in range(nframes):
        base = frame_i * nchannels
        peak = 0.0
        for ch in range(nchannels):
            ax = abs(out[base + ch])
            if ax > peak:
                peak = ax

        env_fast += (peak - env_fast) * fast_alpha
        env_slow += (peak - env_slow) * slow_alpha

        ratio_floor = max(env_slow, 0.015)
        if env_fast > 2.0 * ratio_floor:
            target_gain = max(0.32, (2.0 * ratio_floor / env_fast) ** 0.85)
        else:
            target_gain = 1.0

        alpha = atk_alpha if target_gain < gain else rel_alpha
        gain += (target_gain - gain) * alpha

        if gain < 0.9995:
            for ch in range(nchannels):
                out[base + ch] *= gain

    return out


def clean_stem_bleed_wav_bytes(
    wav_bytes: bytes,
    role: str,
    *,
    report_before: Optional[StemPurityReport] = None,
) -> Tuple[bytes, StemPurityReport, StemPurityReport, List[str]]:
    """Run targeted, zero-VRAM role-aware spectral cleanup ONLY when bleed flags are present.

    Returns ``(final_wav_bytes, report_before, report_after, actions_applied)``.
    Clean stems incur ZERO DSP modification and return the exact input ``wav_bytes``.
    Includes strict non-collapse and purity-monotonicity safety guards.
    """
    before = report_before if report_before is not None else analyze_stem_purity(wav_bytes, role)
    if not before.needs_spectral_cleanup:
        return wav_bytes, before, before, []

    decoded = _read_wav_pcm(wav_bytes)
    if decoded is None:
        return wav_bytes, before, before, []

    nchannels, sampwidth, sample_rate, nframes, floats = decoded
    profile = get_role_purity_profile(before.role)
    working = list(floats)
    actions: List[str] = []

    if "dc_offset" in before.bleed_flags:
        for ch in range(nchannels):
            ch_sum = 0.0
            for idx in range(ch, nframes * nchannels, nchannels):
                ch_sum += working[idx]
            mean_ch = ch_sum / float(max(1, nframes))
            if abs(mean_ch) > 1e-6:
                for idx in range(ch, nframes * nchannels, nchannels):
                    working[idx] -= mean_ch
        actions.append("dc_block")

    if "sub_bass_bleed" in before.bleed_flags and profile.sub_max_ratio is not None:
        hpf_c = _biquad_butterworth_coeffs("hpf", profile.hpf_hz, sample_rate)
        working = _apply_biquad_cascade_interleaved(
            working,
            nchannels=nchannels,
            nframes=nframes,
            coeffs=hpf_c,
            stages=2,
        )
        actions.append(f"sub_bass_hpf_{int(round(profile.hpf_hz))}hz")

    if "high_band_bleed" in before.bleed_flags and profile.lpf_hz is not None:
        lpf_c = _biquad_butterworth_coeffs("lpf", profile.lpf_hz, sample_rate)
        working = _apply_biquad_cascade_interleaved(
            working,
            nchannels=nchannels,
            nframes=nframes,
            coeffs=lpf_c,
            stages=2,
        )
        actions.append(f"high_band_lpf_{int(round(profile.lpf_hz))}hz")

    if "percussive_drum_bleed" in before.bleed_flags and profile.transient_max_ratio is not None:
        working = _apply_transient_bleed_tamer(
            working,
            nchannels=nchannels,
            nframes=nframes,
            sample_rate=sample_rate,
        )
        actions.append("transient_bleed_tamer")

    if not actions:
        return wav_bytes, before, before, []

    # Soft ceiling guard against filter overshoot clipping (> 0.995)
    peak = max((abs(x) for x in working if math.isfinite(x)), default=0.0)
    if peak > 0.995:
        scale = 0.99 / peak
        working = [x * scale if math.isfinite(x) else 0.0 for x in working]

    cleaned_wav = _write_wav_pcm(
        working,
        nchannels=nchannels,
        sampwidth=sampwidth,
        sample_rate=sample_rate,
    )
    after = analyze_stem_purity(cleaned_wav, before.role)

    # Strict non-collapse + monotonicity guard: never ship degraded or collapsed audio
    collapsed = (
        after.peak_dbfs < CLEANUP_COLLAPSE_PEAK_DBFS
        or after.rms_dbfs < CLEANUP_COLLAPSE_RMS_DBFS
        or (before.rms_dbfs - after.rms_dbfs) > CLEANUP_MAX_RMS_DROP_DB
    )
    if collapsed or after.purity_score + 1e-4 < before.purity_score:
        return wav_bytes, before, before, []

    return cleaned_wav, before, after, actions


__all__ = [
    "STEM_PURITY_VERSION",
    "RolePurityProfile",
    "ROLE_PURITY_PROFILES",
    "StemPurityReport",
    "get_role_purity_profile",
    "strip_competing_instruments_for_role",
    "analyze_stem_purity",
    "clean_stem_bleed_wav_bytes",
]
