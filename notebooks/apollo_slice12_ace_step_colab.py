#!/usr/bin/env python3
"""Apollo Slice 12/16A — Apache-2.0 ACE-Step Neural Stem Server (Colab Pro / Local NVIDIA GPU).

Exposes an HTTP server speaking Apollo's frozen ``neural_stem_v1`` contract:
  - ``GET  /``                      -> friendly offline studio status page (HTML or JSON)
  - ``GET  /favicon.ico``           -> 204 No Content
  - ``GET  /health``                -> truthful device, model, license & readiness probe
  - ``POST /v1/stems/generate``     -> bar-aligned, BPM-locked audio stem generation
  - ``POST /v1/internal/warmup``    -> loopback control: background weight load
  - ``POST /v1/internal/offload``   -> loopback control: immediate VRAM release
  - ``POST /v1/internal/idle_policy`` -> loopback control: extend/configure idle offload
  - ``POST /v1/internal/shutdown``  -> loopback control: graceful server exit

Commercial-safe weights:
  - ACE-Step v1 (``ACE-Step/ACE-Step-v1-3.5B``) is released under **Apache-2.0**.
"""

from __future__ import annotations

import argparse
import base64
import gc
import hashlib
import html
import inspect
import io
import json
import math
import os
import re
import secrets
import struct
import tempfile
import threading
import time
import wave
from pathlib import Path
from typing import Any, Callable, Dict, Iterable, Literal, Optional, Tuple


NEURAL_STEM_CONTRACT_VERSION = "neural_stem_v1"
ROLE_ADHERENCE_VERSION = "17C"
STEM_PURITY_VERSION = "24A"
DEFAULT_MODEL_ID = "ace-step-v1"
DEFAULT_CHECKPOINT_REPO = "ACE-Step/ACE-Step-v1-3.5B"
DEFAULT_LICENSE_ID = "Apache-2.0"
DEFAULT_IDLE_OFFLOAD_SECONDS = 420  # 7 minutes default; user-extendable live


def compute_script_sha256(script_path: Optional[Path] = None) -> str:
    """Return first 16 lowercase hex chars of SHA-256 of the server script (or '' if unreadable)."""
    target = script_path if script_path is not None else Path(__file__)
    try:
        data = target.read_bytes()
    except OSError:
        return ""
    return hashlib.sha256(data).hexdigest()[:16]


SCRIPT_SHA256: str = compute_script_sha256()

DEFAULT_NEGATIVE_PROMPT = (
    "drums, drum kit, kick drum, snare, hi-hat, percussion, "
    "bassline, sub bass, full band mix, rhythm section, crowd noise"
)

ROLE_STRENGTH_BANDS: Dict[str, Tuple[float, float]] = {
    "pad": (0.28, 0.35),
    "strings": (0.28, 0.35),
    "lead": (0.30, 0.40),
    "solo": (0.30, 0.40),
    "vocal_texture": (0.30, 0.40),
    "synth_lead": (0.30, 0.40),
    "woodwinds": (0.30, 0.38),
    "choir": (0.28, 0.36),
    "guitar": (0.38, 0.45),
    "brass": (0.38, 0.45),
    "keys": (0.30, 0.38),
    "drums": (0.34, 0.42),
    "bass": (0.34, 0.42),
    "percussion": (0.34, 0.42),
}

# Clean Drums+Bass-only conditioning bed (no Rhodes/Keys midband competition):
# slightly lower default anchor so rhythm-section transients do not leak into melodic timbre.
DRUMS_BASS_ONLY_STRENGTH_BANDS: Dict[str, Tuple[float, float]] = {
    "pad": (0.24, 0.32),
    "strings": (0.24, 0.32),
    "lead": (0.26, 0.34),
    "solo": (0.26, 0.34),
    "vocal_texture": (0.26, 0.34),
    "synth_lead": (0.26, 0.34),
    "woodwinds": (0.26, 0.34),
    "choir": (0.24, 0.32),
    "guitar": (0.30, 0.38),
    "brass": (0.30, 0.38),
    "keys": (0.28, 0.36),
    "drums": (0.36, 0.44),
    "bass": (0.36, 0.44),
    "percussion": (0.34, 0.42),
}

MELODIC_SOLO_ROLES = frozenset(
    {
        "brass",
        "strings",
        "synth_lead",
        "lead",
        "solo",
        "guitar",
        "woodwinds",
        "vocal_texture",
        "choir",
    }
)

DEMUCS_BLEED_STRIP_ROLES = frozenset({"brass", "strings", "woodwinds", "vocal_texture"})
PROMPT_ONLY_BLEED_STRIP_ROLES = frozenset(
    {
        "brass",
        "strings",
        "woodwinds",
        "vocal_texture",
        "choir",
        "guitar",
        "lead",
        "solo",
        "synth_lead",
        "pad",
    }
)
PURITY_RETRY_SCORE_THRESHOLD = 0.45

_STEM_PURITY_MOD_CACHE: Optional[Any] = None
_STEM_PURITY_MOD_LOADED = False


def _get_stem_purity_module() -> Optional[Any]:
    """Lazily load pure-stdlib ``multimodal_gen.synthesizers.stem_purity`` when inside repo.

    Returns ``None`` cleanly when this script is copied standalone to Google Colab
    without the Apollo repository (zero top-level heavy imports preserved).
    """
    global _STEM_PURITY_MOD_CACHE, _STEM_PURITY_MOD_LOADED
    if _STEM_PURITY_MOD_LOADED:
        return _STEM_PURITY_MOD_CACHE
    _STEM_PURITY_MOD_LOADED = True
    try:
        import importlib

        _STEM_PURITY_MOD_CACHE = importlib.import_module("multimodal_gen.synthesizers.stem_purity")
        return _STEM_PURITY_MOD_CACHE
    except Exception:
        pass
    try:
        repo_root = Path(__file__).resolve().parents[1]
        purity_file = repo_root / "multimodal_gen" / "synthesizers" / "stem_purity.py"
        if purity_file.is_file():
            import importlib.util
            import sys

            spec = importlib.util.spec_from_file_location("apollo_stem_purity_runtime", purity_file)
            if spec is not None and spec.loader is not None:
                mod = importlib.util.module_from_spec(spec)
                sys.modules[spec.name] = mod
                spec.loader.exec_module(mod)
                _STEM_PURITY_MOD_CACHE = mod
    except Exception:
        _STEM_PURITY_MOD_CACHE = None
    return _STEM_PURITY_MOD_CACHE

ROLE_TARGET_LUFS: Dict[str, float] = {
    "strings": -18.0,
    "pad": -18.0,
    "choir": -18.0,
    "lead": -16.0,
    "solo": -16.0,
    "synth_lead": -16.0,
    "brass": -16.0,
    "guitar": -16.0,
    "woodwinds": -16.0,
    "vocal_texture": -16.0,
    "keys": -16.0,
    "drums": -14.0,
    "bass": -15.0,
    "percussion": -16.0,
}

# Soft-knee safety ceiling: -2.0 dBFS (~0.7943), strictly below neural_stem.py's 0.841 cap.
CALIBRATION_PEAK_CEILING_DBFS = -2.0
CALIBRATION_PEAK_CEILING_LINEAR = 10.0 ** (CALIBRATION_PEAK_CEILING_DBFS / 20.0)
CALIBRATION_SOFT_KNEE_DBFS = -4.0
CALIBRATION_SOFT_KNEE_LINEAR = 10.0 ** (CALIBRATION_SOFT_KNEE_DBFS / 20.0)
CALIBRATION_MIN_GAIN_DB = -12.0
CALIBRATION_MAX_GAIN_DB = 24.0
CALIBRATION_ABS_GATE_LUFS = -50.0
CALIBRATION_REL_GATE_DB = -10.0
CALIBRATION_SILENCE_PEAK_LINEAR = 1e-4
CALIBRATION_SILENCE_LUFS = -55.0

# Slice 21.1: Non-silence & Demucs collapse guard thresholds (dBFS)
DEMUCS_AUDIBLE_ORIG_PEAK_DBFS = -45.0
DEMUCS_COLLAPSE_PEAK_DBFS = -50.0
DEMUCS_COLLAPSE_RMS_DBFS = -55.0
DEMUCS_COLLAPSE_MAX_RMS_DROP_DB = 18.0
STEM_A2A_SILENCE_PEAK_DBFS = -45.0
STEM_A2A_SILENCE_RMS_DBFS = -55.0
STEM_FINAL_SILENCE_PEAK_DBFS = -50.0
STEM_FINAL_SILENCE_RMS_DBFS = -55.0

# Front-loaded concrete acoustic/instrument timbral descriptors (Slice 17C).
# Concrete instrument nouns MUST appear first so UMT5 embeddings anchor on the
# target instrument rather than leaking piano/keys from the conditioning bed.
ROLE_PROMPTS: Dict[str, str] = {
    "brass": (
        "solo studio brass section, punchy trumpet and trombone riffs, "
        "crisp brass stabs and melodic phrasing, dry close-mic acoustic horn tone, "
        "solo brass only"
    ),
    "strings": (
        "solo orchestral string section, violin, viola, cello, "
        "lush bowed string swells, expressive legato bowing dynamics, "
        "acoustic chamber strings only, natural wood resonance"
    ),
    "synth_lead": (
        "solo analog synthesizer lead, monophonic sawtooth and square synth melody, "
        "expressive portamento glide, resonant filter sweep, solo synth lead only"
    ),
    "lead": (
        "solo melodic lead instrument, expressive front-of-mix lead melody, "
        "focused singing articulation, musical phrasing with rests, solo lead only"
    ),
    "solo": (
        "solo featured instrumental improvisation, virtuosic spotlight lead tone, "
        "expressive dynamic phrasing and articulation, solo instrument only"
    ),
    "guitar": (
        "solo electric and acoustic guitar, crisp pick and fret articulation, "
        "expressive guitar riffs and melodic phrasing, realistic amp tone, solo guitar only"
    ),
    "woodwinds": (
        "solo woodwind section, flute, clarinet, oboe, alto saxophone, "
        "organic airy reed and breath articulation, expressive woodwind phrasing, woodwinds only"
    ),
    "vocal_texture": (
        "solo ethereal wordless vocal texture, airy breathy voice harmonies, "
        "soulful vocal chops and sustained vocalise vowels, solo voice texture only"
    ),
    "choir": (
        "solo vocal choir ensemble, rich SATB choral harmonies, "
        "warm resonant choir swells, blended human voices, choir ensemble only"
    ),
    "drums": (
        "solo studio drum kit, punchy kick drum, crisp snare crack, "
        "tight hi-hats and overhead cymbals, locked pocket drum groove, drums only"
    ),
    "bass": (
        "solo electric and analog synth bassline, deep punchy low-end foundation, "
        "tight fingered and plucked bass groove, solo bass only"
    ),
    "percussion": (
        "solo hand percussion ensemble, congas, bongos, shakers, tambourine, rimshots, "
        "crisp rhythmic pocket percussion, percussion only"
    ),
    "keys": (
        "solo electric piano and acoustic keys, warm Rhodes, Wurlitzer, grand piano voicings, "
        "soulful harmonic chord comping, solo keyboard only"
    ),
    "pad": (
        "solo atmospheric synthesizer pad, evolving lush ambient harmonic texture, "
        "wide stereo warmth, slow smooth filter swell, solo pad only"
    ),
}

# Backward-compatible alias preserved for Slice 12/15/16A callers.
STEM_ROLE_STYLE_HINTS: Dict[str, str] = ROLE_PROMPTS

ORCHESTRAL_GENRES = frozenset(
    {
        "cinematic",
        "classical",
        "orchestral",
        "film_score",
        "symphony",
        "symphonic",
        "soundtrack",
    }
)

# Slice 22.2: Acoustic ensemble roles that receive explicit anti-synth / anti-piano
# anchoring across ALL genres (not just orchestral genres).
ACOUSTIC_ANTI_SYNTH_ROLES = frozenset({"brass", "strings", "woodwinds"})

# Slice 22.3C: Genres whose ACE-Step training distribution is natively compatible
# with solo acoustic brass / strings / woodwinds in prompt_only mode.
ACOUSTIC_STEM_NATIVE_GENRES = ORCHESTRAL_GENRES | frozenset(
    {
        "jazz",
        "big_band",
        "brass_band",
        "funk",
        "soul",
        "latin",
        "salsa",
        "afrobeat",
        "reggae",
        "ska",
        "ethiopian_jazz",
        "ethio_jazz",
        "swing",
        "bossa_nova",
        "mariachi",
        "folk",
        "chamber",
        "baroque",
        "acoustic",
        "gospel",
        "blues",
    }
)

ORCHESTRAL_ROLE_PROMPTS: Dict[str, str] = {
    "brass": (
        "acoustic orchestral French horn section and concert trombones, "
        "warm classical symphony brass chorale, sustained majestic horn harmonies, "
        "orchestral concert hall brass ensemble only"
    ),
}

_BRASS_COMPETING_INSTRUMENTS_RE = re.compile(
    r"\b(?:string\s+sections?|strings|violins?|violas?|cellos?|"
    r"flutes?|oboes?|clarinets?|bassoons?|woodwinds?|"
    r"choirs?|choral|harps?)\b",
    re.IGNORECASE,
)

ROLE_NEGATIVE_PROMPTS: Dict[str, str] = {
    "brass": (
        "piano, electric piano, rhodes, wurlitzer, keyboard, keys, organ, clavinet, synth keys, "
        "acoustic guitar, electric guitar, strings, violin, viola, cello, bowed strings, fiddle, "
        "choir, vocals, bell, tubular bells, chimes, gong, timpani, "
        + DEFAULT_NEGATIVE_PROMPT
    ),
    "strings": (
        "piano, electric piano, rhodes, keyboard, keys, organ, brass, trumpet, trombone, "
        "saxophone, guitar, vocals, "
        + DEFAULT_NEGATIVE_PROMPT
    ),
    "synth_lead": (
        "piano, electric piano, rhodes, acoustic piano, acoustic guitar, brass, choir, "
        + DEFAULT_NEGATIVE_PROMPT
    ),
    "lead": (
        "piano chords, electric piano, rhodes chords, rhythm guitar, choir, "
        + DEFAULT_NEGATIVE_PROMPT
    ),
    "solo": (
        "piano chords, electric piano, rhodes chords, rhythm guitar, choir, "
        + DEFAULT_NEGATIVE_PROMPT
    ),
    "guitar": (
        "piano, electric piano, rhodes, keyboard, brass, horns, strings, vocals, "
        + DEFAULT_NEGATIVE_PROMPT
    ),
    "woodwinds": (
        "piano, electric piano, rhodes, keyboard, brass, trumpet, trombone, electric guitar, "
        + DEFAULT_NEGATIVE_PROMPT
    ),
    "vocal_texture": (
        "piano, electric piano, rhodes, keyboard, brass, trumpet, guitar, "
        + DEFAULT_NEGATIVE_PROMPT
    ),
    "choir": (
        "piano, electric piano, rhodes, keyboard, brass, guitar, synth lead, "
        + DEFAULT_NEGATIVE_PROMPT
    ),
    "drums": (
        "piano, electric piano, keyboard, guitar, bassline, sub bass, strings, brass, "
        "vocals, melody, chords, full band mix, crowd noise"
    ),
    "bass": (
        "drums, drum kit, kick drum, snare, hi-hat, percussion, piano, keyboard, "
        "guitar, brass, strings, vocals, full band mix, crowd noise"
    ),
    "percussion": (
        "piano, keyboard, guitar, bassline, sub bass, strings, brass, vocals, "
        "melody, chords, full band mix, crowd noise"
    ),
    "keys": (
        "brass, trumpet, saxophone, vocals, choir, "
        + DEFAULT_NEGATIVE_PROMPT
    ),
    "pad": (
        "staccato piano, brass stabs, vocals, lead guitar, "
        + DEFAULT_NEGATIVE_PROMPT
    ),
}

_KNOWN_MODES: Tuple[str, ...] = (
    "major pentatonic",
    "minor pentatonic",
    "harmonic minor",
    "melodic minor",
    "natural minor",
    "whole tone",
    "mixolydian",
    "phrygian",
    "aeolian",
    "locrian",
    "dorian",
    "lydian",
    "ionian",
    "pentatonic",
    "chromatic",
    "blues",
    "major",
    "minor",
)
_MODE_ALIASES: Dict[str, str] = {
    "maj": "major",
    "min": "minor",
    "m": "minor",
}
_SPACE_KEY_RE = re.compile(r"^([A-Ga-g][#b\u266f\u266d]?)\s+(.+)$")
_COMPACT_KEY_RE = re.compile(r"^([A-Ga-g][#b\u266f\u266d]?)(maj|min|m)$")
_PLAIN_KEY_RE = re.compile(r"^([A-Ga-g][#b\u266f\u266d]?)$")

_LOOPBACK_HOSTS = frozenset({"127.0.0.1", "::1", "localhost", "testclient"})


def _extract_mode_token(text: str) -> Optional[str]:
    low = " ".join(str(text or "").strip().lower().replace("_", " ").replace("-", " ").split())
    if not low:
        return None
    for known in _KNOWN_MODES:
        if re.search(rf"\b{re.escape(known)}\b", low):
            return known
    for token in low.split():
        if token in _MODE_ALIASES:
            return _MODE_ALIASES[token]
    return None


def normalize_key_and_mode(key: str, mode: str = "minor") -> Tuple[str, str]:
    """Split compound key strings like ``("G dorian", "minor") -> ("G", "dorian")``.

    Guarantees prompts never emit duplicated mode tokens such as ``"key of G dorian minor"``
    or ``"key of C minor minor"``.
    """
    raw_key = " ".join(str(key or "").strip().split())
    raw_mode = " ".join(str(mode or "").strip().split())

    if not raw_key:
        norm_mode = _extract_mode_token(raw_mode) or (raw_mode.lower() if raw_mode else "minor")
        return "C", norm_mode

    # Check explicit space-separated compound form first (e.g. "G dorian", "F# phrygian", "C minor")
    space_match = _SPACE_KEY_RE.match(raw_key)
    if space_match:
        root = space_match.group(1)
        root_norm = root[0].upper() + root[1:].replace("\u266f", "#").replace("\u266d", "b")
        remainder = space_match.group(2).strip()
        embedded_mode = _extract_mode_token(remainder)
        if embedded_mode:
            return root_norm, embedded_mode
        fallback_mode = _extract_mode_token(raw_mode) or remainder.lower() or "minor"
        return root_norm, fallback_mode

    # Check compact suffix form (e.g. "Am", "F#m", "Cmaj", "Gmin")
    compact_match = _COMPACT_KEY_RE.match(raw_key)
    if compact_match:
        root = compact_match.group(1)
        root_norm = root[0].upper() + root[1:].replace("\u266f", "#").replace("\u266d", "b")
        suffix = compact_match.group(2).lower()
        return root_norm, _MODE_ALIASES.get(suffix, "minor")

    # Plain root note (e.g. "G", "F#", "Bb")
    plain_match = _PLAIN_KEY_RE.match(raw_key)
    if plain_match:
        root = plain_match.group(1)
        root_norm = root[0].upper() + root[1:].replace("\u266f", "#").replace("\u266d", "b")
    else:
        root_norm = raw_key

    # Normalize mode and deduplicate repeated tokens (e.g. "minor minor" or "G dorian")
    norm_mode = _extract_mode_token(raw_mode)
    if not norm_mode:
        tokens = raw_mode.lower().split()
        deduped: list[str] = []
        for tok in tokens:
            if tok != root_norm.lower() and (not deduped or deduped[-1] != tok):
                deduped.append(tok)
        norm_mode = " ".join(deduped) if deduped else "minor"
    return root_norm, norm_mode


def build_ace_step_negative_prompt(role: str) -> str:
    """Return a role-tailored anti-bleed negative prompt for forks/models that accept it."""
    norm_role = str(role or "lead").strip().lower()
    return ROLE_NEGATIVE_PROMPTS.get(norm_role, DEFAULT_NEGATIVE_PROMPT)


def map_conditioning_strength(
    role: str,
    conditioning_mix_level: float = 0.7,
    conditioning_mode: Optional[str] = None,
) -> float:
    """Map user ``conditioning_mix_level`` [0..1] into role-calibrated ACE-Step strength [0.18..0.52].

    Default ``0.7`` (when ``conditioning_mode`` is omitted / ``"rhythm_bed"``) lands cleanly
    inside each role's Slice 15 sweet spot:
    - ``pad`` / ``strings`` -> ``0.28..0.35``
    - ``lead`` / ``solo`` / ``vocal_texture`` -> ``0.30..0.40``
    - ``guitar`` / ``brass`` -> ``0.38..0.45``

    When ``conditioning_mode == "drums_bass_only"``, uses ``DRUMS_BASS_ONLY_STRENGTH_BANDS``
    for clean pocket locking against a pure Drums+Bass bed with reduced timbre bleed.
    """
    norm_role = str(role or "").strip().lower()
    norm_mode = str(conditioning_mode or "").strip().lower()
    bands = (
        DRUMS_BASS_ONLY_STRENGTH_BANDS
        if norm_mode == "drums_bass_only"
        else ROLE_STRENGTH_BANDS
    )
    lo, hi = bands.get(norm_role, (0.30, 0.40))
    mid = 0.5 * (lo + hi)
    try:
        mix = float(conditioning_mix_level)
        if not math.isfinite(mix):
            mix = 0.7
    except (TypeError, ValueError):
        mix = 0.7
    mix = max(0.0, min(1.0, mix))
    mapped = mid + (mix - 0.7) * 0.35
    return round(max(0.18, min(0.52, mapped)), 4)


def compute_ace_step_a2a_params(
    *,
    role: str,
    base_infer_step: int = 27,
    guidance_scale: float = 7.5,
    audio2audio_enable: bool = False,
    conditioning_mix_level: float = 0.7,
    conditioning_mode: Optional[str] = None,
    effective_strength: Optional[float] = None,
    cfg_type: str = "apg",
    pipeline_params: Optional[Iterable[str]] = None,
) -> Dict[str, Any]:
    """Compute Slice 17C ACE-Step A2A diffusion parameters for reliable instrument adherence.

    Fixes three verified stock ACE-Step v1 A2A failure modes:
    1. Forces ``guidance_interval = 1.0`` during A2A so CFG steers instrument timbre from step 0.
    2. Compensates ``infer_step`` for A2A start-timestep truncation
       ``min(60, max(base_infer_step, round(base_infer_step / max(0.35, 1.0 - effective_strength))))``.
    3. Enforces an APG guidance floor during A2A (``>= 13.5`` for melodic/timbral solo roles,
       ``>= 12.0`` for general A2A) while preserving any higher caller-requested ``guidance_scale``.
    4. Gates ``negative_prompt`` strictly on ``"negative_prompt" in pipeline_params`` so stock
       ACE-Step v1 never raises ``TypeError``.
    """
    norm_role = str(role or "lead").strip().lower()
    base_steps = max(8, int(base_infer_step))
    try:
        req_guidance = float(guidance_scale)
        if not math.isfinite(req_guidance) or req_guidance < 0.0:
            req_guidance = 7.5
    except (TypeError, ValueError):
        req_guidance = 7.5

    sig_set = set(pipeline_params) if pipeline_params is not None else set()
    include_negative_prompt = "negative_prompt" in sig_set
    include_guidance_interval = (
        ("guidance_interval" in sig_set) if pipeline_params is not None else True
    )
    neg_prompt = build_ace_step_negative_prompt(norm_role)

    if audio2audio_enable:
        if effective_strength is not None:
            try:
                eff_strength = float(effective_strength)
                if not math.isfinite(eff_strength):
                    eff_strength = map_conditioning_strength(
                        norm_role, conditioning_mix_level, conditioning_mode=conditioning_mode
                    )
            except (TypeError, ValueError):
                eff_strength = map_conditioning_strength(
                    norm_role, conditioning_mix_level, conditioning_mode=conditioning_mode
                )
            eff_strength = round(max(0.0, min(0.95, eff_strength)), 4)
        else:
            eff_strength = map_conditioning_strength(
                norm_role, conditioning_mix_level, conditioning_mode=conditioning_mode
            )

        denom = max(0.35, 1.0 - eff_strength)
        effective_infer_step = min(60, max(base_steps, int(round(base_steps / denom))))
        guidance_interval = 1.0

        norm_cfg = str(cfg_type or "apg").strip().lower()
        if norm_cfg == "apg":
            apg_floor = 13.5 if norm_role in MELODIC_SOLO_ROLES else 12.0
            effective_guidance_scale = max(req_guidance, apg_floor)
        else:
            effective_guidance_scale = req_guidance
    else:
        eff_strength = None
        effective_infer_step = base_steps
        norm_cfg = str(cfg_type or "apg").strip().lower()
        if norm_role in MELODIC_SOLO_ROLES:
            guidance_interval = 0.65
            if norm_cfg == "apg":
                effective_guidance_scale = (
                    9.5 if req_guidance <= 9.5 else min(req_guidance, 10.5)
                )
            else:
                effective_guidance_scale = req_guidance
        else:
            guidance_interval = 0.5
            effective_guidance_scale = req_guidance

    return {
        "audio2audio_enable": bool(audio2audio_enable),
        "effective_infer_step": int(effective_infer_step),
        "effective_guidance_scale": round(float(effective_guidance_scale), 4),
        "guidance_interval": float(guidance_interval),
        "effective_ref_audio_strength": eff_strength,
        "negative_prompt": neg_prompt if include_negative_prompt else None,
        "include_negative_prompt": include_negative_prompt,
        "include_guidance_interval": include_guidance_interval,
        "role_adherence_version": ROLE_ADHERENCE_VERSION,
    }


_DEMUCS_KNOWN_CHECKPOINT_PREFIXES: Dict[str, Tuple[str, ...]] = {
    "htdemucs_6s": ("5c90dfd2", "htdemucs_6s"),
    "htdemucs": ("955717e8", "htdemucs"),
    "htdemucs_ft": ("f7e0c4bc", "d12395a8", "92cfc3b6", "04573f0d", "htdemucs_ft"),
    "mdx_extra": ("0d19c1c6", "7ecf8ec1", "c511e2ab", "7d865c68", "mdx_extra"),
    "mdx_extra_q": ("83fc094f", "464b36d7", "14fc6a69", "7fd6ef75", "mdx_extra_q"),
}
_DEMUCS_SEPARATOR_CACHE: Dict[Tuple[str, int], Any] = {}
_DEMUCS_SEPARATOR_LOCK = threading.Lock()


def _is_truthy_env(name: str, default: str = "0") -> bool:
    raw = os.environ.get(name, default)
    return str(raw or "").strip().lower() in ("1", "true", "yes", "on")


def _is_real_demucs_separator(separator_cls: Any) -> bool:
    mod_name = str(getattr(separator_cls, "__module__", "") or "")
    return mod_name == "demucs" or mod_name.startswith("demucs.")


def _demucs_checkpoint_dirs(torch_mod: Any = None) -> list[Path]:
    dirs: list[Path] = []
    seen: set[str] = set()

    def _add(p: Path) -> None:
        key = str(p)
        if key not in seen:
            seen.add(key)
            dirs.append(p)

    t_mod = torch_mod
    if t_mod is None:
        try:
            import torch as _torch  # type: ignore[import-not-found]

            t_mod = _torch
        except ImportError:
            t_mod = None

    if t_mod is not None:
        hub_mod = getattr(t_mod, "hub", None)
        get_dir_fn = getattr(hub_mod, "get_dir", None)
        if callable(get_dir_fn):
            try:
                hub_dir = get_dir_fn()
                if hub_dir:
                    _add(Path(str(hub_dir)) / "checkpoints")
            except Exception:
                pass

    torch_home = os.environ.get("TORCH_HOME", "").strip()
    if torch_home:
        _add(Path(torch_home) / "hub" / "checkpoints")

    try:
        _add(Path.home() / ".cache" / "torch" / "hub" / "checkpoints")
    except Exception:
        pass

    return dirs


def _is_demucs_model_cached(model_name: str, *, torch_mod: Any = None) -> bool:
    """Return True iff local torch-hub checkpoints contain weights for ``model_name``."""
    norm_model = str(model_name or "htdemucs_6s").strip().lower()
    if not norm_model:
        return False
    prefixes = _DEMUCS_KNOWN_CHECKPOINT_PREFIXES.get(norm_model, (norm_model,))
    valid_exts = {".th", ".pt", ".ckpt", ".safetensors"}
    for ckpt_dir in _demucs_checkpoint_dirs(torch_mod=torch_mod):
        try:
            if not ckpt_dir.is_dir():
                continue
            for entry in ckpt_dir.iterdir():
                if not entry.is_file() or entry.suffix.lower() not in valid_exts:
                    continue
                name_low = entry.name.lower()
                if any(name_low.startswith(pref) or pref in name_low for pref in prefixes):
                    try:
                        if entry.stat().st_size > 0:
                            return True
                    except OSError:
                        continue
        except OSError:
            continue
    return False


def _get_demucs_separator(demucs_api_mod: Any, torch_mod: Any, model_name: str) -> Optional[Any]:
    """Return a cached Demucs ``Separator`` or ``None`` (offline fast-fail) when uncached."""
    separator_cls = getattr(demucs_api_mod, "Separator", None)
    if separator_cls is None:
        return None
    norm_model = str(model_name or "htdemucs_6s").strip()
    if _is_real_demucs_separator(separator_cls):
        if not _is_demucs_model_cached(norm_model, torch_mod=torch_mod):
            allow_download = _is_truthy_env("APOLLO_DEMUCS_ALLOW_DOWNLOAD", "0")
            offline_forced = _is_truthy_env("HF_HUB_OFFLINE", "0")
            if (not allow_download) or offline_forced:
                return None

    cache_key = (norm_model, id(separator_cls))
    with _DEMUCS_SEPARATOR_LOCK:
        sep = _DEMUCS_SEPARATOR_CACHE.get(cache_key)
        if sep is not None:
            return sep
        sep = separator_cls(model=norm_model)
        _DEMUCS_SEPARATOR_CACHE[cache_key] = sep
        return sep


def _to_cpu_detached(tensor: Any) -> Any:
    """Safely detach and move a tensor-like object to CPU before arithmetic or PCM encoding."""
    if hasattr(tensor, "detach"):
        tensor = tensor.detach()
    if hasattr(tensor, "cpu"):
        tensor = tensor.cpu()
    return tensor


def strip_bleed_with_demucs(
    wav_bytes: bytes,
    *,
    role: str,
    audio2audio_enabled: bool = True,
    enabled: bool = True,
    piano_attenuation_db: float = -18.0,
    status_out: Optional[Dict[str, Any]] = None,
    bleed_detected: bool = False,
) -> Tuple[bytes, bool]:
    """Optionally attenuate piano/rhythm bleed using lazy-imported Demucs (``htdemucs_6s``).

    Active when ``enabled=True`` and either:
    - ``audio2audio_enabled=True`` for ``DEMUCS_BLEED_STRIP_ROLES``
      (``brass``, ``strings``, ``woodwinds``, ``vocal_texture``), OR
    - ``bleed_detected=True`` (purity gate flagged multi-instrument bleed in
      ``prompt_only`` mode) for ``PROMPT_ONLY_BLEED_STRIP_ROLES``.

    Gracefully no-ops returning ``(wav_bytes, False)`` with zero error when
    Demucs is absent, uncached offline, or collapses an audible stem into silence.
    """
    if status_out is not None:
        status_out["demucs_rejected_silence"] = False

    if not enabled or (not audio2audio_enabled and not bleed_detected):
        return wav_bytes, False

    norm_role = str(role or "").strip().lower()
    allowed_roles = PROMPT_ONLY_BLEED_STRIP_ROLES if bleed_detected else DEMUCS_BLEED_STRIP_ROLES
    if norm_role not in allowed_roles:
        return wav_bytes, False

    try:
        import torch  # type: ignore[import-not-found]
        import demucs.api  # type: ignore[import-not-found]
    except ImportError:
        return wav_bytes, False

    try:
        separator = _get_demucs_separator(demucs.api, torch, "htdemucs_6s")
        if separator is None:
            return wav_bytes, False

        nchannels, sampwidth, sample_rate, nframes = _inspect_wav_header(wav_bytes)
        if nframes <= 0 or nchannels < 1 or sample_rate < 1:
            return wav_bytes, False
        with wave.open(io.BytesIO(wav_bytes), "rb") as reader:
            raw_frames = reader.readframes(nframes)
        floats = _decode_pcm_float(raw_frames, sampwidth, nframes * nchannels)
        wav_tensor = torch.tensor(floats, dtype=torch.float32).reshape(nframes, nchannels).T
        if wav_tensor.shape[0] == 1:
            wav_tensor = wav_tensor.repeat(2, 1)

        origin, separated = separator.separate_tensor(wav_tensor, sr=sample_rate)
        origin_cpu = _to_cpu_detached(origin if origin is not None else wav_tensor)
        separated_cpu = {k: _to_cpu_detached(v) for k, v in separated.items() if v is not None}

        if norm_role in ("vocal_texture", "choir") and "vocals" in separated_cpu:
            chosen = separated_cpu["vocals"]
        elif norm_role == "guitar" and "guitar" in separated_cpu:
            chosen = separated_cpu["guitar"]
        else:
            other = separated_cpu.get("other")
            drums = separated_cpu.get("drums")
            bass = separated_cpu.get("bass")
            piano = separated_cpu.get("piano")
            if other is None:
                return wav_bytes, False
            raw_rms = float(torch.sqrt(torch.mean(origin_cpu * origin_cpu)).item())
            other_rms = float(torch.sqrt(torch.mean(other * other)).item())
            # 18 dB drop safety guard: fall back to targeted bleed subtraction
            if raw_rms > 1e-6 and other_rms < raw_rms * (10.0 ** (-18.0 / 20.0)):
                chosen = origin_cpu
                if drums is not None:
                    chosen = chosen - drums
                if bass is not None:
                    chosen = chosen - bass
                if piano is not None:
                    atten_lin = max(0.0, min(1.0, 10.0 ** (float(piano_attenuation_db) / 20.0)))
                    chosen = chosen - piano * (1.0 - atten_lin)
            else:
                chosen = other

        chosen = _to_cpu_detached(chosen)
        if nchannels == 1 and chosen.shape[0] > 1:
            chosen = chosen.mean(dim=0, keepdim=True)
        chosen_list = chosen.T.contiguous().reshape(-1).tolist()
        if not chosen_list or not all(math.isfinite(float(x)) for x in chosen_list):
            if status_out is not None:
                status_out["demucs_rejected_silence"] = True
            return wav_bytes, False
        sep_sr_raw = getattr(separator, "samplerate", sample_rate)
        sep_sr = int(sep_sr_raw) if isinstance(sep_sr_raw, (int, float)) and int(sep_sr_raw) > 0 else sample_rate
        out_pcm = _encode_pcm_float(chosen_list, sampwidth)
        out_buf = io.BytesIO()
        with wave.open(out_buf, "wb") as writer:
            writer.setnchannels(nchannels)
            writer.setsampwidth(sampwidth)
            writer.setframerate(sep_sr)
            writer.writeframes(out_pcm)
        iso_wav = out_buf.getvalue()
        if _is_demucs_output_collapsed(wav_bytes, iso_wav):
            orig_peak, orig_rms = _measure_wav_peak_and_rms_dbfs(wav_bytes)
            iso_peak, iso_rms = _measure_wav_peak_and_rms_dbfs(iso_wav)
            print(
                f"[APOLLO_STEM_WARN] Demucs bleed-strip collapsed audible {norm_role} stem "
                f"(orig={orig_peak:.1f}/{orig_rms:.1f} dBFS -> iso={iso_peak:.1f}/{iso_rms:.1f} dBFS); "
                f"rejecting Demucs output.",
                flush=True,
            )
            if status_out is not None:
                status_out["demucs_rejected_silence"] = True
            return wav_bytes, False
        return iso_wav, True
    except Exception:
        return wav_bytes, False


def _resolve_dtype(dtype: str) -> str:
    """Resolve ``"auto"`` dtype to ``bfloat16`` (CUDA bf16) -> ``float16`` (CUDA) -> ``float32``."""
    raw = str(dtype or "auto").strip().lower()
    if raw in ("bfloat16", "float16", "float32"):
        return raw
    try:
        import torch  # type: ignore[import-not-found]

        if torch.cuda.is_available():
            bf16_fn = getattr(torch.cuda, "is_bf16_supported", None)
            if callable(bf16_fn) and bool(bf16_fn()):
                return "bfloat16"
            return "float16"
    except Exception:
        pass
    return "float32"


def _is_pid_alive(pid: int) -> bool:
    """Cross-platform check whether process ``pid`` is still running."""
    if pid <= 0:
        return False
    if os.name == "nt":
        try:
            import ctypes

            process_query_limited = 0x1000
            still_active = 259
            kernel32 = ctypes.windll.kernel32  # type: ignore[attr-defined]
            handle = kernel32.OpenProcess(process_query_limited, False, int(pid))
            if not handle:
                # ERROR_ACCESS_DENIED (5) means process exists but is protected
                return ctypes.GetLastError() == 5  # type: ignore[attr-defined]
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
        os.kill(int(pid), 0)
        return True
    except ProcessLookupError:
        return False
    except PermissionError:
        return True
    except OSError:
        return False


def _inspect_wav_header(wav_bytes: bytes) -> Tuple[int, int, int, int]:
    """Return ``(nchannels, sampwidth, sample_rate, nframes)`` from WAV bytes."""
    with wave.open(io.BytesIO(wav_bytes), "rb") as reader:
        return (
            reader.getnchannels(),
            reader.getsampwidth(),
            reader.getframerate(),
            reader.getnframes(),
        )


def _decode_pcm_float(raw_frames: bytes, sampwidth: int, sample_count: int) -> list[float]:
    if sampwidth == 2:
        vals = struct.unpack(f"<{sample_count}h", raw_frames[: sample_count * 2])
        return [v / 32768.0 for v in vals]
    if sampwidth == 4:
        vals = struct.unpack(f"<{sample_count}i", raw_frames[: sample_count * 4])
        return [v / 2147483648.0 for v in vals]
    if sampwidth == 3:
        mv = memoryview(raw_frames)
        return [
            int.from_bytes(mv[idx : idx + 3], byteorder="little", signed=True) / 8388608.0
            for idx in range(0, sample_count * 3, 3)
        ]
    if sampwidth == 1:
        return [(b - 128) / 128.0 for b in raw_frames[:sample_count]]
    raise ValueError(f"Unsupported WAV sample width: {sampwidth} bytes")


def _encode_pcm_float(samples: list[float], sampwidth: int) -> bytes:
    if sampwidth == 2:
        clamped = [max(-32767, min(32767, int(round(s * 32767.0)))) for s in samples]
        return struct.pack(f"<{len(clamped)}h", *clamped)
    if sampwidth == 4:
        max_i32 = 2147483647
        clamped = [max(-max_i32, min(max_i32, int(round(s * max_i32)))) for s in samples]
        return struct.pack(f"<{len(clamped)}i", *clamped)
    if sampwidth == 3:
        max_i24 = 8388607
        out = bytearray(len(samples) * 3)
        pos = 0
        for s in samples:
            val = max(-max_i24, min(max_i24, int(round(s * max_i24))))
            out[pos : pos + 3] = val.to_bytes(3, byteorder="little", signed=True)
            pos += 3
        return bytes(out)
    if sampwidth == 1:
        return bytes(max(0, min(255, int(round(s * 127.0)) + 128)) for s in samples)
    raise ValueError(f"Unsupported WAV sample width: {sampwidth} bytes")


def _measure_wav_peak_and_rms_dbfs(wav_bytes: bytes) -> Tuple[float, float]:
    """Measure ``(peak_dbfs, rms_dbfs)`` of PCM WAV bytes using pure stdlib.

    Returns ``(-120.0, -120.0)`` for empty, unreadable, or silent WAV payloads.
    """
    if not wav_bytes or len(wav_bytes) < 44:
        return -120.0, -120.0
    try:
        with wave.open(io.BytesIO(wav_bytes), "rb") as reader:
            nchannels = reader.getnchannels()
            sampwidth = reader.getsampwidth()
            nframes = reader.getnframes()
            if nchannels < 1 or sampwidth not in (1, 2, 3, 4) or nframes <= 0:
                return -120.0, -120.0
            raw_frames = reader.readframes(nframes)
    except (wave.Error, EOFError, OSError, ValueError):
        return -120.0, -120.0

    frame_size = nchannels * sampwidth
    actual_frames = len(raw_frames) // frame_size if frame_size > 0 else 0
    sample_count = actual_frames * nchannels
    if sample_count <= 0:
        return -120.0, -120.0

    try:
        samples = _decode_pcm_float(raw_frames, sampwidth, sample_count)
    except (ValueError, struct.error):
        return -120.0, -120.0

    if not samples:
        return -120.0, -120.0

    peak_lin = 0.0
    sum_sq = 0.0
    for s in samples:
        if not math.isfinite(s):
            continue
        ax = abs(s)
        if ax > peak_lin:
            peak_lin = ax
        sum_sq += s * s

    rms_lin = math.sqrt(sum_sq / float(len(samples)))
    peak_dbfs = -120.0 if peak_lin <= 1e-6 else max(-120.0, 20.0 * math.log10(peak_lin))
    rms_dbfs = -120.0 if rms_lin <= 1e-6 else max(-120.0, 20.0 * math.log10(rms_lin))
    return peak_dbfs, rms_dbfs


def _is_demucs_output_collapsed(orig_wav: bytes, iso_wav: bytes) -> bool:
    """Return True if Demucs collapsed an audible stem into silence or severe dropout."""
    orig_peak, orig_rms = _measure_wav_peak_and_rms_dbfs(orig_wav)
    iso_peak, iso_rms = _measure_wav_peak_and_rms_dbfs(iso_wav)
    if orig_peak >= DEMUCS_AUDIBLE_ORIG_PEAK_DBFS:
        if (
            iso_peak < DEMUCS_COLLAPSE_PEAK_DBFS
            or iso_rms < DEMUCS_COLLAPSE_RMS_DBFS
            or (orig_rms - iso_rms) > DEMUCS_COLLAPSE_MAX_RMS_DROP_DB
        ):
            return True
    return False


def _resolve_target_lufs(role: str, target_lufs_setting: Any) -> Optional[float]:
    """Resolve target LUFS from ``"auto"`` | ``"off"`` | numeric value."""
    if target_lufs_setting is None:
        return ROLE_TARGET_LUFS.get(str(role or "").strip().lower(), -16.0)
    if isinstance(target_lufs_setting, bool):
        return None if not target_lufs_setting else ROLE_TARGET_LUFS.get(str(role or "").strip().lower(), -16.0)
    text = str(target_lufs_setting).strip().lower()
    if text in ("off", "none", "false", "disabled"):
        return None
    if not text or text == "auto":
        return ROLE_TARGET_LUFS.get(str(role or "").strip().lower(), -16.0)
    try:
        parsed = float(text)
        if math.isfinite(parsed):
            return max(-40.0, min(-6.0, parsed))
    except ValueError:
        pass
    return ROLE_TARGET_LUFS.get(str(role or "").strip().lower(), -16.0)


def _measure_gated_loudness_stdlib(
    samples: list[float],
    *,
    nchannels: int,
    sample_rate: int,
) -> Tuple[float, float]:
    """Pure-stdlib 400 ms overlapping gated loudness (LUFS-aligned dBFS) and peak linear."""
    total_samples = len(samples)
    if total_samples == 0 or nchannels < 1 or sample_rate < 1:
        return -120.0, 0.0
    nframes = total_samples // nchannels
    if nframes <= 0:
        return -120.0, 0.0

    peak = max(abs(x) for x in samples)
    if peak < CALIBRATION_SILENCE_PEAK_LINEAR:
        return -120.0, peak

    # Frame-averaged squared amplitude: mean across channels per frame
    frame_sq: list[float] = [0.0] * nframes
    if nchannels == 1:
        for i in range(nframes):
            v = samples[i]
            frame_sq[i] = v * v
    else:
        inv_ch = 1.0 / float(nchannels)
        for i in range(nframes):
            base = i * nchannels
            acc = 0.0
            for ch in range(nchannels):
                v = samples[base + ch]
                acc += v * v
            frame_sq[i] = acc * inv_ch

    block_frames = max(1, int(round(0.400 * sample_rate)))
    hop_frames = max(1, int(round(0.100 * sample_rate)))

    block_energies: list[float] = []
    if nframes <= block_frames:
        block_energies.append(sum(frame_sq) / float(nframes))
    else:
        # Prefix sum for O(N) block averages
        prefix = [0.0] * (nframes + 1)
        running = 0.0
        for idx, val in enumerate(frame_sq):
            running += val
            prefix[idx + 1] = running
        pos = 0
        while pos + block_frames <= nframes:
            block_energies.append((prefix[pos + block_frames] - prefix[pos]) / float(block_frames))
            pos += hop_frames

    abs_thresh_lin = 10.0 ** (CALIBRATION_ABS_GATE_LUFS / 10.0)
    abs_passing = [e for e in block_energies if e > abs_thresh_lin]
    if not abs_passing:
        overall = sum(frame_sq) / float(nframes)
        overall_db = 10.0 * math.log10(max(overall, 1e-12))
        return overall_db, peak

    abs_mean = sum(abs_passing) / float(len(abs_passing))
    abs_db = 10.0 * math.log10(max(abs_mean, 1e-12))
    rel_thresh_lin = 10.0 ** ((abs_db + CALIBRATION_REL_GATE_DB) / 10.0)
    rel_passing = [e for e in abs_passing if e > rel_thresh_lin]
    final_mean = (sum(rel_passing) / float(len(rel_passing))) if rel_passing else abs_mean
    gated_lufs = 10.0 * math.log10(max(final_mean, 1e-12))
    return gated_lufs, peak


def _calibrate_stem_loudness_pcm(
    wav_bytes: bytes,
    role: str,
    target_lufs_setting: str = "auto",
) -> bytes:
    """Calibrate stem WAV loudness in float32 before final PCM conform.

    - 400 ms gated loudness with ``-50 LUFS`` absolute gate and ``-10 dB`` relative gate.
    - Silence guard: ``peak < 1e-4`` or ``gated_lufs < -55.0`` -> ``0 dB`` (no noise boost).
    - Role targets: ``strings``/``pad`` -> ``-18.0 LUFS``; others -> ``-16.0 LUFS``.
    - Gain clamped to ``[-12.0, +24.0] dB`` with smooth monotonic ``tanh`` soft-knee
      above ``-4.0 dBFS`` asymptotic to ``-2.0 dBFS`` (``0.7943``, strictly ``< 0.841``).
    - Lazy ``numpy`` fast-path with pure-stdlib fallback (zero top-level heavy imports).
    """
    target_lufs = _resolve_target_lufs(role, target_lufs_setting)
    if target_lufs is None:
        return wav_bytes

    try:
        with wave.open(io.BytesIO(wav_bytes), "rb") as reader:
            nchannels = reader.getnchannels()
            sampwidth = reader.getsampwidth()
            sample_rate = reader.getframerate()
            nframes = reader.getnframes()
            raw_frames = reader.readframes(nframes)
    except (wave.Error, EOFError, OSError):
        return wav_bytes

    frame_size = nchannels * sampwidth
    actual_frames = len(raw_frames) // frame_size if frame_size > 0 else 0
    if actual_frames <= 0 or sample_rate < 1:
        return wav_bytes
    raw_frames = raw_frames[: actual_frames * frame_size]

    knee = CALIBRATION_SOFT_KNEE_LINEAR
    ceiling = CALIBRATION_PEAK_CEILING_LINEAR
    headroom_span = max(1e-6, ceiling - knee)

    # Fast vectorized numpy path when installed
    try:
        import numpy as np  # type: ignore[import-not-found]

        if sampwidth == 2:
            arr = np.frombuffer(raw_frames, dtype="<i2").astype(np.float32) / 32768.0
        elif sampwidth == 4:
            arr = np.frombuffer(raw_frames, dtype="<i4").astype(np.float32) / 2147483648.0
        else:
            arr = np.asarray(
                _decode_pcm_float(raw_frames, sampwidth, actual_frames * nchannels),
                dtype=np.float32,
            )

        mat = arr.reshape(actual_frames, nchannels)
        peak = float(np.max(np.abs(mat)))
        if not math.isfinite(peak) or peak < CALIBRATION_SILENCE_PEAK_LINEAR:
            return wav_bytes

        frame_sq = np.mean(mat * mat, axis=1, dtype=np.float64)
        block_frames = max(1, int(round(0.400 * sample_rate)))
        hop_frames = max(1, int(round(0.100 * sample_rate)))

        if actual_frames <= block_frames:
            block_energies = np.array([float(np.mean(frame_sq))], dtype=np.float64)
        else:
            csum = np.empty(actual_frames + 1, dtype=np.float64)
            csum[0] = 0.0
            np.cumsum(frame_sq, out=csum[1:])
            starts = np.arange(0, actual_frames - block_frames + 1, hop_frames, dtype=np.int64)
            block_energies = (csum[starts + block_frames] - csum[starts]) / float(block_frames)

        abs_thresh_lin = 10.0 ** (CALIBRATION_ABS_GATE_LUFS / 10.0)
        abs_passing = block_energies[block_energies > abs_thresh_lin]
        if abs_passing.size == 0:
            overall_db = 10.0 * math.log10(max(float(np.mean(frame_sq)), 1e-12))
            if overall_db < CALIBRATION_SILENCE_LUFS:
                return wav_bytes
            gated_lufs = overall_db
        else:
            abs_mean = float(np.mean(abs_passing))
            abs_db = 10.0 * math.log10(max(abs_mean, 1e-12))
            rel_thresh_lin = 10.0 ** ((abs_db + CALIBRATION_REL_GATE_DB) / 10.0)
            rel_passing = abs_passing[abs_passing > rel_thresh_lin]
            final_mean = float(np.mean(rel_passing)) if rel_passing.size > 0 else abs_mean
            gated_lufs = 10.0 * math.log10(max(final_mean, 1e-12))

        if not math.isfinite(gated_lufs) or gated_lufs < CALIBRATION_SILENCE_LUFS:
            return wav_bytes

        gain_db = max(CALIBRATION_MIN_GAIN_DB, min(CALIBRATION_MAX_GAIN_DB, target_lufs - gated_lufs))
        peak_db = 20.0 * math.log10(max(peak, 1e-12))
        peak_headroom_to_ceiling = CALIBRATION_PEAK_CEILING_DBFS - peak_db
        if gain_db > 0.0:
            gain_db = min(gain_db, peak_headroom_to_ceiling + 4.0)

        gain_lin = float(10.0 ** (gain_db / 20.0))
        work = mat.astype(np.float64) * gain_lin
        abs_w = np.abs(work)
        over_mask = abs_w > knee
        if np.any(over_mask):
            excess = (abs_w[over_mask] - knee) / headroom_span
            shaped = knee + headroom_span * np.tanh(excess)
            work[over_mask] = np.sign(work[over_mask]) * shaped

        # Safety clamp strictly within ceiling
        np.clip(work, -ceiling, ceiling, out=work)
        if sampwidth == 2:
            out_pcm = np.clip(np.rint(work.reshape(-1) * 32767.0), -32767, 32767).astype("<i2").tobytes()
        elif sampwidth == 4:
            out_pcm = np.clip(np.rint(work.reshape(-1) * 2147483647.0), -2147483647, 2147483647).astype("<i4").tobytes()
        else:
            out_pcm = _encode_pcm_float(work.reshape(-1).tolist(), sampwidth)

        out_buf = io.BytesIO()
        with wave.open(out_buf, "wb") as writer:
            writer.setnchannels(nchannels)
            writer.setsampwidth(sampwidth)
            writer.setframerate(sample_rate)
            writer.writeframes(out_pcm)
        return out_buf.getvalue()
    except ImportError:
        pass

    # Pure-stdlib fallback (zero heavy dependencies)
    samples = _decode_pcm_float(raw_frames, sampwidth, actual_frames * nchannels)
    gated_lufs, peak = _measure_gated_loudness_stdlib(
        samples,
        nchannels=nchannels,
        sample_rate=sample_rate,
    )
    if (
        not math.isfinite(peak)
        or peak < CALIBRATION_SILENCE_PEAK_LINEAR
        or not math.isfinite(gated_lufs)
        or gated_lufs < CALIBRATION_SILENCE_LUFS
    ):
        return wav_bytes

    gain_db = max(CALIBRATION_MIN_GAIN_DB, min(CALIBRATION_MAX_GAIN_DB, target_lufs - gated_lufs))
    peak_db = 20.0 * math.log10(max(peak, 1e-12))
    peak_headroom_to_ceiling = CALIBRATION_PEAK_CEILING_DBFS - peak_db
    if gain_db > 0.0:
        gain_db = min(gain_db, peak_headroom_to_ceiling + 4.0)
    gain_lin = 10.0 ** (gain_db / 20.0)

    out_samples: list[float] = []
    for s in samples:
        x = s * gain_lin
        ax = abs(x)
        if ax > knee:
            shaped = knee + headroom_span * math.tanh((ax - knee) / headroom_span)
            x = shaped if x >= 0.0 else -shaped
        if x > ceiling:
            x = ceiling
        elif x < -ceiling:
            x = -ceiling
        out_samples.append(x)

    out_pcm = _encode_pcm_float(out_samples, sampwidth)
    out_buf = io.BytesIO()
    with wave.open(out_buf, "wb") as writer:
        writer.setnchannels(nchannels)
        writer.setsampwidth(sampwidth)
        writer.setframerate(sample_rate)
        writer.writeframes(out_pcm)
    return out_buf.getvalue()


def _conform_wav_rate_and_duration(
    wav_bytes: bytes,
    *,
    target_sample_rate: int,
    target_duration_seconds: float,
) -> Tuple[bytes, int, float]:
    """Ensure WAV matches ``target_sample_rate`` and ``target_duration_seconds``.

    Uses lazy optional ``scipy.signal.resample_poly`` / ``torchaudio.functional.resample``
    for rate conversion when installed, with a pure-stdlib linear interpolation fallback.
    """
    with wave.open(io.BytesIO(wav_bytes), "rb") as reader:
        nchannels = reader.getnchannels()
        sampwidth = reader.getsampwidth()
        actual_sr = reader.getframerate()
        nframes = reader.getnframes()
        raw_frames = reader.readframes(nframes)

    frame_size = nchannels * sampwidth
    actual_frames = len(raw_frames) // frame_size
    if actual_frames <= 0:
        return wav_bytes, actual_sr, 0.0

    raw_frames = raw_frames[: actual_frames * frame_size]
    target_sr = int(target_sample_rate) if int(target_sample_rate) >= 8000 else actual_sr
    target_frames = (
        max(1, int(round(float(target_duration_seconds) * target_sr)))
        if math.isfinite(float(target_duration_seconds)) and float(target_duration_seconds) > 0.0
        else actual_frames
    )

    if actual_sr == target_sr and actual_frames == target_frames:
        return wav_bytes, actual_sr, actual_frames / float(actual_sr)

    if actual_sr != target_sr:
        resampled_frames = _resample_pcm_frames(
            raw_frames,
            nchannels=nchannels,
            sampwidth=sampwidth,
            src_sr=actual_sr,
            dst_sr=target_sr,
        )
        raw_frames = resampled_frames
        actual_frames = len(raw_frames) // frame_size
        actual_sr = target_sr

    if actual_frames > target_frames:
        raw_frames = raw_frames[: target_frames * frame_size]
        actual_frames = target_frames
    elif actual_frames < target_frames:
        missing = target_frames - actual_frames
        pad_byte = b"\x80" if sampwidth == 1 else b"\x00"
        raw_frames = raw_frames + (pad_byte * (missing * frame_size))
        actual_frames = target_frames

    out_buf = io.BytesIO()
    with wave.open(out_buf, "wb") as writer:
        writer.setnchannels(nchannels)
        writer.setsampwidth(sampwidth)
        writer.setframerate(actual_sr)
        writer.writeframes(raw_frames)

    return out_buf.getvalue(), actual_sr, actual_frames / float(actual_sr)


def _resample_pcm_frames(
    raw_frames: bytes,
    *,
    nchannels: int,
    sampwidth: int,
    src_sr: int,
    dst_sr: int,
) -> bytes:
    """Resample interleaved PCM frames from ``src_sr`` to ``dst_sr``."""
    frame_size = nchannels * sampwidth
    src_frames = len(raw_frames) // frame_size
    if src_frames <= 1 or src_sr == dst_sr:
        return raw_frames

    dst_frames = max(1, int(round(src_frames * float(dst_sr) / float(src_sr))))
    floats = _decode_pcm_float(raw_frames, sampwidth, src_frames * nchannels)

    # Prefer polyphase sinc resampling when scipy + numpy are installed in GPU runtime.
    try:
        import numpy as np  # type: ignore[import-not-found]
        from scipy.signal import resample_poly  # type: ignore[import-not-found]

        arr = np.asarray(floats, dtype=np.float32).reshape(src_frames, nchannels)
        gcd = math.gcd(int(src_sr), int(dst_sr))
        up = int(dst_sr) // gcd
        down = int(src_sr) // gcd
        out_arr = resample_poly(arr, up, down, axis=0)
        return _encode_pcm_float(out_arr.reshape(-1).tolist(), sampwidth)
    except Exception:
        pass

    # Pure-stdlib linear interpolation fallback (zero heavy dependencies).
    ratio = float(src_sr) / float(dst_sr)
    out_floats = [0.0] * (dst_frames * nchannels)
    last_src = src_frames - 1
    for out_i in range(dst_frames):
        src_pos = out_i * ratio
        idx0 = int(src_pos)
        if idx0 >= last_src:
            base0 = last_src * nchannels
            out_base = out_i * nchannels
            for ch in range(nchannels):
                out_floats[out_base + ch] = floats[base0 + ch]
        else:
            frac = src_pos - idx0
            one_minus = 1.0 - frac
            base0 = idx0 * nchannels
            base1 = (idx0 + 1) * nchannels
            out_base = out_i * nchannels
            for ch in range(nchannels):
                out_floats[out_base + ch] = (
                    floats[base0 + ch] * one_minus + floats[base1 + ch] * frac
                )
    return _encode_pcm_float(out_floats, sampwidth)


def _strip_competing_instruments_for_role(prompt: str, role: str) -> str:
    """Remove competing instrument nouns from inherited song context across all 14 stem roles."""
    text = str(prompt or "").strip()
    if not text:
        return text
    purity_mod = _get_stem_purity_module()
    if purity_mod is not None and hasattr(purity_mod, "strip_competing_instruments_for_role"):
        return str(purity_mod.strip_competing_instruments_for_role(text, role))
    # Standalone Colab fallback when repository module is absent
    if role != "brass":
        return text
    cleaned = _BRASS_COMPETING_INSTRUMENTS_RE.sub("", text)
    if cleaned == text:
        return text
    cleaned = re.sub(r"\s*,\s*(?:,\s*)+", ", ", cleaned)
    cleaned = re.sub(r"\b(with|featuring)\s*,\s*(?:and\b)?", r"\1 ", cleaned, flags=re.IGNORECASE)
    cleaned = re.sub(r"\b(with|featuring)\s+and\b", r"\1", cleaned, flags=re.IGNORECASE)
    cleaned = re.sub(r",\s*and\s*(?=$|,)", "", cleaned, flags=re.IGNORECASE)
    cleaned = re.sub(r"\band\s*(?=$|,)", "", cleaned, flags=re.IGNORECASE)
    cleaned = re.sub(r"\b(with|featuring)\s*$", "", cleaned, flags=re.IGNORECASE)
    cleaned = re.sub(r"^\s*(?:,|and\b)\s*", "", cleaned, flags=re.IGNORECASE)
    cleaned = re.sub(r"\s*,\s*", ", ", cleaned)
    cleaned = re.sub(r"\s{2,}", " ", cleaned).strip(" ,")
    return cleaned


def build_stem_caption(
    role: str,
    prompt: str = "",
    *,
    genre: str = "",
    bpm: float = 120.0,
    key: str = "C",
    mode: str = "minor",
    conditioning_mode: str = "",
) -> str:
    """Compose a front-loaded, instrument-anchored ACE-Step caption with deduplicated key/mode."""
    norm_role = str(role or "lead").strip().lower()
    user_prompt = _strip_competing_instruments_for_role(str(prompt or "").strip(), norm_role)
    genre_clean = str(genre or "").strip()
    norm_cond_mode = str(conditioning_mode or "").strip().lower()
    try:
        bpm_val = float(bpm)
        if not math.isfinite(bpm_val) or bpm_val <= 0.0:
            bpm_val = 120.0
    except (TypeError, ValueError):
        bpm_val = 120.0

    norm_key, norm_mode = normalize_key_and_mode(key, mode)
    genre_key = re.sub(r"[\s\-]+", "_", genre_clean.lower()).strip("_")
    if genre_key in ORCHESTRAL_GENRES and norm_role in ORCHESTRAL_ROLE_PROMPTS:
        role_prompt = ORCHESTRAL_ROLE_PROMPTS[norm_role]
    else:
        role_prompt = ROLE_PROMPTS.get(norm_role, f"solo {norm_role} instrument stem only")

    suppress_genre_style = (
        norm_cond_mode == "prompt_only"
        and norm_role in ACOUSTIC_ANTI_SYNTH_ROLES
        and genre_key not in ACOUSTIC_STEM_NATIVE_GENRES
    )

    parts = [
        role_prompt,
        user_prompt,
    ]
    if genre_clean and not suppress_genre_style:
        parts.append(f"{genre_clean} style")
    parts.append(f"{bpm_val:.1f} BPM")
    if genre_key in ORCHESTRAL_GENRES and norm_role == "brass":
        parts.append(
            "slow majestic orchestral tempo, sustained half-note brass phrasing, "
            "acoustic instruments only, no synthesizer, no piano"
        )
    elif norm_role in ACOUSTIC_ANTI_SYNTH_ROLES:
        parts.append("acoustic instruments only, no synthesizer, no piano")
    parts.append(f"key of {norm_key} {norm_mode}")
    parts.append("isolated single-instrument studio stem, tempo locked")
    return ", ".join(p for p in parts if p)


def build_ace_step_caption(
    payload: Dict[str, Any],
    *,
    conditioning_mode: Optional[str] = None,
) -> str:
    """Compose a musical, BPM/key-locked ACE-Step conditioning prompt from ``neural_stem_v1``."""
    effective_cond_mode = str(
        conditioning_mode
        if conditioning_mode is not None
        else payload.get("conditioning_mode") or ""
    ).strip()
    return build_stem_caption(
        role=str(payload.get("role", "lead")).strip(),
        prompt=str(payload.get("prompt", "")).strip(),
        genre=str(payload.get("genre", "")).strip(),
        bpm=float(payload.get("bpm", 120.0)),
        key=str(payload.get("key", "C")).strip(),
        mode=str(payload.get("mode", "minor")).strip(),
        conditioning_mode=effective_cond_mode,
    )


class AceStepRuntime:
    """Lazy wrapper around Apache-2.0 ``ACEStepPipeline`` with lifecycle telemetry & idle VRAM offload."""

    def __init__(
        self,
        *,
        model_id: str = DEFAULT_MODEL_ID,
        checkpoint_dir: str = "",
        dtype: str = "auto",
        cpu_offload: bool = False,
        infer_steps: int = 27,
        isolate_stem: str = "auto",
        idle_offload_seconds: int = DEFAULT_IDLE_OFFLOAD_SECONDS,
        target_lufs: str = "auto",
        purity_retry_enabled: bool = True,
    ) -> None:
        self.model_id = model_id or DEFAULT_MODEL_ID
        self.checkpoint_dir = checkpoint_dir
        self.dtype = _resolve_dtype(dtype)
        self.cpu_offload = bool(cpu_offload)
        self.infer_steps = max(8, int(infer_steps))
        self.isolate_stem = isolate_stem if isolate_stem in ("auto", "demucs", "off") else "auto"
        self.target_lufs = str(target_lufs or "auto").strip() or "auto"
        self.purity_retry_enabled = bool(purity_retry_enabled)
        self.license_id = DEFAULT_LICENSE_ID

        self._state_lock = threading.RLock()
        self._pipeline_lock = threading.RLock()
        self._stop_event = threading.Event()
        self._warmup_thread: Optional[threading.Thread] = None
        self._idle_thread: Optional[threading.Thread] = None
        self._watchdog_thread: Optional[threading.Thread] = None

        self._pipeline: Any = None
        self._load_error: str = ""
        self._device: str = self._detect_device()

        now_mono = time.monotonic()
        self.state: str = "idle_cold"
        self.progress: float = 0.0
        self.stage_detail: str = "Waiting for warmup or first stem request."
        self.vram_allocated_mb: float = 0.0
        self.active_requests: int = 0
        self.last_activity_ts: float = now_mono
        self.started_at: float = time.time()
        self.idle_offload_seconds: int = max(0, int(idle_offload_seconds))
        self._idle_deadline_ts: float = (
            now_mono + float(self.idle_offload_seconds) if self.idle_offload_seconds > 0 else 0.0
        )
        self.requests_served: int = 0
        self.last_generation_metadata: Dict[str, Any] = {}
        self._last_demucs_rejected_silence: bool = False

    def _emit_stage(self, state: str, progress: float, detail: str) -> None:
        with self._state_lock:
            self.state = state
            self.progress = round(max(0.0, min(1.0, float(progress))), 3)
            self.stage_detail = detail
        try:
            marker = json.dumps(
                {"state": state, "progress": self.progress, "detail": detail},
                ensure_ascii=True,
            )
            print(f"[APOLLO_STEM_STAGE] {marker}", flush=True)
        except Exception:
            pass

    def _detect_device(self) -> str:
        try:
            import torch  # type: ignore[import-not-found]

            if torch.cuda.is_available():
                name = torch.cuda.get_device_name(0)
                return f"cuda:0 ({name})"
            if hasattr(torch.backends, "mps") and torch.backends.mps.is_available():
                return "mps"
            return "cpu"
        except Exception:
            return "unavailable"

    def _query_vram_mb(self) -> float:
        try:
            import torch  # type: ignore[import-not-found]

            if torch.cuda.is_available():
                return round(float(torch.cuda.memory_allocated(0)) / (1024.0 * 1024.0), 1)
        except Exception:
            pass
        return 0.0

    def _check_packages(self) -> Optional[str]:
        import importlib.util

        if importlib.util.find_spec("torch") is None:
            return "PyTorch is not installed. Install torch with CUDA support."
        if importlib.util.find_spec("acestep") is None:
            return (
                "ACE-Step package is not installed. Run: "
                "pip install git+https://github.com/ace-step/ACE-Step.git"
            )
        return None

    def _has_demucs(self) -> bool:
        try:
            import importlib.util

            return importlib.util.find_spec("demucs") is not None
        except Exception:
            return False

    def _refresh_idle_deadline_locked(self, now_mono: Optional[float] = None) -> None:
        now = time.monotonic() if now_mono is None else now_mono
        self.last_activity_ts = now
        if self.idle_offload_seconds > 0:
            next_deadline = now + float(self.idle_offload_seconds)
            if next_deadline > self._idle_deadline_ts:
                self._idle_deadline_ts = next_deadline
        else:
            self._idle_deadline_ts = 0.0

    def set_idle_policy(
        self,
        *,
        idle_offload_seconds: Optional[int] = None,
        extend_seconds: Optional[int] = None,
    ) -> Dict[str, Any]:
        """Update idle VRAM offload timeout and/or extend the active idle countdown live."""
        now = time.monotonic()
        with self._state_lock:
            if idle_offload_seconds is not None:
                val = max(0, int(idle_offload_seconds))
                self.idle_offload_seconds = val
                self._idle_deadline_ts = (now + float(val)) if val > 0 else 0.0
            if extend_seconds is not None:
                ext = int(extend_seconds)
                if ext > 0 and self.idle_offload_seconds > 0:
                    base = max(now, self._idle_deadline_ts)
                    self._idle_deadline_ts = base + float(ext)
            return self.health_dict()

    def load(self) -> None:
        """Load the ACE-Step pipeline into GPU/CPU memory."""
        with self._pipeline_lock:
            if self._pipeline is not None:
                with self._state_lock:
                    self.state = "ready"
                    self.progress = 1.0
                    self.stage_detail = "ACE-Step pipeline loaded and ready."
                    self.vram_allocated_mb = self._query_vram_mb()
                    self._refresh_idle_deadline_locked()
                return

            self._emit_stage("loading_weights", 0.15, "Verifying PyTorch & CUDA runtime...")
            missing = self._check_packages()
            if missing:
                with self._state_lock:
                    self._load_error = missing
                    self.state = "error"
                    self.progress = 0.0
                    self.stage_detail = missing
                return
            try:
                # torchaudio >= 2.10 defaults load/save to torchcodec; wrap with a
                # zero-dependency soundfile fallback when torchcodec is absent.
                try:
                    import importlib.util as _imp_util

                    if _imp_util.find_spec("torchcodec") is None:
                        import soundfile as _sf  # type: ignore[import-not-found]
                        import torch as _torch  # type: ignore[import-not-found]
                        import torchaudio as _ta  # type: ignore[import-not-found]

                        def _sf_load(uri: Any, *args: Any, **kwargs: Any) -> Any:
                            data, sr = _sf.read(str(uri), dtype="float32", always_2d=True)
                            return _torch.from_numpy(data.T.copy()), int(sr)

                        def _sf_save(uri: Any, src: Any, sample_rate: int, *args: Any, **kwargs: Any) -> None:
                            arr = src.detach().cpu().float().numpy()
                            if arr.ndim == 2:
                                arr = arr.T
                            _sf.write(str(uri), arr, int(sample_rate))

                        _ta.load = _sf_load  # type: ignore[assignment]
                        _ta.save = _sf_save  # type: ignore[assignment]
                except Exception:
                    pass

                self._emit_stage("loading_weights", 0.35, "Initializing ACE-Step pipeline...")
                from acestep.pipeline_ace_step import ACEStepPipeline  # type: ignore[import-not-found]

                pipeline = ACEStepPipeline(
                    checkpoint_dir=self.checkpoint_dir or None,
                    dtype=self.dtype,
                    torch_compile=False,
                    cpu_offload=self.cpu_offload,
                )
                self._emit_stage(
                    "loading_weights",
                    0.55,
                    "Loading ACE-Step 3.5B checkpoints from disk (8.3 GB)...",
                )
                if hasattr(pipeline, "load_checkpoint"):
                    pipeline.load_checkpoint(self.checkpoint_dir or None)

                self._emit_stage("loading_weights", 0.92, "Finalizing checkpoint & vocoder...")
                with self._state_lock:
                    self._pipeline = pipeline
                    self._load_error = ""
                    self.vram_allocated_mb = self._query_vram_mb()
                    self._idle_deadline_ts = (
                        time.monotonic() + float(self.idle_offload_seconds)
                        if self.idle_offload_seconds > 0
                        else 0.0
                    )
                    self.last_activity_ts = time.monotonic()
                self._emit_stage("ready", 1.0, "ACE-Step pipeline loaded and ready.")
            except Exception as exc:
                with self._state_lock:
                    self._pipeline = None
                    self._load_error = f"Failed to initialize ACEStepPipeline: {exc}"
                    self.state = "error"
                    self.progress = 0.0
                    self.stage_detail = self._load_error

    def start_warmup_async(self) -> Dict[str, Any]:
        """Trigger ``load()`` asynchronously in a daemon thread if not already warm/loading."""
        with self._state_lock:
            if self._pipeline is not None:
                return self.health_dict()
            if self._warmup_thread is not None and self._warmup_thread.is_alive():
                return self.health_dict()
            self.state = "loading_weights"
            self.progress = 0.1
            self.stage_detail = "Starting background weight warmup..."
            t = threading.Thread(target=self.load, name="apollo-acestep-warmup", daemon=True)
            self._warmup_thread = t
            t.start()
            return self.health_dict()

    def offload(self, *, reason: str = "manual", blocking: bool = True) -> bool:
        """Release pipeline weights and free GPU VRAM + CPU RAM while keeping HTTP server alive."""
        acquired = self._pipeline_lock.acquire(blocking=blocking)
        if not acquired:
            return False
        try:
            with self._state_lock:
                if self.active_requests > 0:
                    return False
                old_pipe = self._pipeline
                self._pipeline = None

            if old_pipe is not None:
                # Break cyclic/heavy submodule references before dropping the pipeline
                # so PyTorch/diffusers CPU tensors and allocator pages can be reclaimed.
                for attr in (
                    "ace_step_transformer",
                    "music_dcae",
                    "text_encoder",
                    "text_encoder_model",
                    "text_tokenizer",
                    "vocoder",
                ):
                    if hasattr(old_pipe, attr):
                        try:
                            setattr(old_pipe, attr, None)
                        except Exception:
                            pass
                del old_pipe
                gc.collect()
                gc.collect()
                try:
                    import torch  # type: ignore[import-not-found]

                    if torch.cuda.is_available():
                        torch.cuda.empty_cache()
                        ipc_collect = getattr(torch.cuda, "ipc_collect", None)
                        if callable(ipc_collect):
                            ipc_collect()
                except Exception:
                    pass
                if os.name == "nt":
                    try:
                        import ctypes

                        kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)  # type: ignore[attr-defined]
                        get_cur = kernel32.GetCurrentProcess
                        get_cur.restype = ctypes.c_void_p
                        set_ws = kernel32.SetProcessWorkingSetSize
                        set_ws.argtypes = [ctypes.c_void_p, ctypes.c_size_t, ctypes.c_size_t]
                        set_ws.restype = ctypes.c_int
                        set_ws(get_cur(), ctypes.c_size_t(-1), ctypes.c_size_t(-1))
                    except Exception:
                        pass

            with self._state_lock:
                self.state = "offloaded"
                self.progress = 0.0
                self.vram_allocated_mb = 0.0
                self._idle_deadline_ts = 0.0
                self.stage_detail = f"VRAM offloaded ({reason}); weights reload automatically on next request."
            return True
        finally:
            self._pipeline_lock.release()

    def maybe_idle_offload(self) -> bool:
        """Check idle deadline and offload weights if expired with zero active requests."""
        now = time.monotonic()
        with self._state_lock:
            if self.idle_offload_seconds <= 0:
                return False
            if self._pipeline is None or self.active_requests > 0:
                return False
            if self._idle_deadline_ts <= 0.0:
                self._idle_deadline_ts = self.last_activity_ts + float(self.idle_offload_seconds)
            if now < self._idle_deadline_ts:
                return False
        return self.offload(reason="idle_timeout", blocking=False)

    def start_idle_offload_thread(self, poll_interval: float = 15.0) -> threading.Thread:
        """Start daemon loop that checks idle VRAM offload every ``poll_interval`` seconds."""
        interval = max(0.05, float(poll_interval))

        def _loop() -> None:
            while not self._stop_event.wait(interval):
                try:
                    self.maybe_idle_offload()
                except Exception:
                    pass

        thread = threading.Thread(target=_loop, name="apollo-acestep-idle-offload", daemon=True)
        self._idle_thread = thread
        thread.start()
        return thread

    def start_parent_watchdog(
        self,
        parent_pid: int,
        on_orphan: Callable[[], None],
        poll_interval: float = 5.0,
    ) -> Optional[threading.Thread]:
        """Watch ``parent_pid`` every ``poll_interval`` seconds; exit cleanly if parent dies."""
        if int(parent_pid) <= 0:
            return None
        interval = max(0.2, float(poll_interval))

        def _watch() -> None:
            while not self._stop_event.wait(interval):
                if not _is_pid_alive(int(parent_pid)):
                    # Wait briefly for any in-flight stem generation to finish cleanly
                    deadline = time.monotonic() + 60.0
                    while time.monotonic() < deadline:
                        with self._state_lock:
                            if self.active_requests <= 0:
                                break
                        time.sleep(0.2)
                    try:
                        on_orphan()
                    except Exception:
                        pass
                    return

        thread = threading.Thread(target=_watch, name="apollo-acestep-parent-watchdog", daemon=True)
        self._watchdog_thread = thread
        thread.start()
        return thread

    def stop_background_threads(self) -> None:
        self._stop_event.set()

    def _compute_idle_remaining_locked(self) -> Optional[float]:
        if self.idle_offload_seconds <= 0 or self._pipeline is None:
            return None
        now = time.monotonic()
        if self.active_requests > 0:
            return round(float(self.idle_offload_seconds), 1)
        if self._idle_deadline_ts <= 0.0:
            return round(max(0.0, float(self.idle_offload_seconds) - (now - self.last_activity_ts)), 1)
        return round(max(0.0, self._idle_deadline_ts - now), 1)

    def _base_telemetry_locked(self) -> Dict[str, Any]:
        warm = self._pipeline is not None
        effective_state = self.state
        if warm and effective_state in ("starting", "idle_cold", "offloaded"):
            effective_state = "ready"
        vram_mb = self._query_vram_mb() if warm else 0.0
        self.vram_allocated_mb = vram_mb
        return {
            "state": effective_state,
            "warm": warm,
            "progress": 1.0 if (warm and effective_state == "ready") else round(self.progress, 3),
            "stage_detail": self.stage_detail,
            "vram_mb": vram_mb,
            "uptime_seconds": round(max(0.0, time.time() - self.started_at), 1),
            "idle_offload_seconds": int(self.idle_offload_seconds),
            "idle_remaining_seconds": self._compute_idle_remaining_locked(),
            "isolate_stem": self.isolate_stem,
            "dtype": self.dtype,
            "cpu_offload": bool(self.cpu_offload),
            "target_lufs": self.target_lufs,
            "requests_served": int(self.requests_served),
            "active_requests": int(self.active_requests),
            "role_adherence_version": ROLE_ADHERENCE_VERSION,
            "stem_purity_version": STEM_PURITY_VERSION,
            "script_sha256": SCRIPT_SHA256,
            "pid": os.getpid(),
        }

    def health_dict(self) -> Dict[str, Any]:
        missing = self._check_packages()
        with self._state_lock:
            telemetry = self._base_telemetry_locked()
            if missing:
                telemetry["state"] = "error"
                telemetry["warm"] = False
                return {
                    "schema_version": NEURAL_STEM_CONTRACT_VERSION,
                    "status": "unavailable",
                    "available": False,
                    "model_id": self.model_id,
                    "license_id": self.license_id,
                    "device": self._device,
                    "reason": missing,
                    **telemetry,
                }
            if self._load_error:
                telemetry["state"] = "error"
                telemetry["warm"] = False
                return {
                    "schema_version": NEURAL_STEM_CONTRACT_VERSION,
                    "status": "unavailable",
                    "available": False,
                    "model_id": self.model_id,
                    "license_id": self.license_id,
                    "device": self._device,
                    "reason": self._load_error,
                    **telemetry,
                }
            if telemetry["state"] == "offloaded":
                reason = "ACE-Step weights offloaded to free VRAM; will reload automatically on next request."
            elif telemetry["state"] == "loading_weights":
                reason = self.stage_detail or "Loading ACE-Step weights onto GPU..."
            elif telemetry["warm"]:
                reason = "ACE-Step pipeline loaded and ready."
            else:
                reason = "ACE-Step packages verified; pipeline will initialize on first request."
            return {
                "schema_version": NEURAL_STEM_CONTRACT_VERSION,
                "status": "ok",
                "available": True,
                "model_id": self.model_id,
                "license_id": self.license_id,
                "device": self._device,
                "reason": reason,
                **telemetry,
            }

    def _pipeline_call_params(self) -> set[str]:
        if self._pipeline is None:
            return set()
        try:
            return set(inspect.signature(self._pipeline.__call__).parameters.keys())
        except (TypeError, ValueError, AttributeError):
            return set()

    def _maybe_isolate_stem(
        self,
        wav_bytes: bytes,
        role: str,
        *,
        audio2audio_enabled: bool = False,
        bleed_detected: bool = False,
    ) -> Tuple[bytes, bool]:
        """Optionally isolate the target stem with lazy-imported Demucs on GPU.

        Always falls back cleanly to ``wav_bytes`` if ``demucs`` is unavailable,
        ``self.isolate_stem == "off"``, ``self.isolate_stem == "auto"`` on a clean
        ``prompt_only`` stem (``audio2audio_enabled=False`` and ``bleed_detected=False``),
        or when Demucs collapses an audible stem into silence. Runs
        ``strip_bleed_with_demucs`` (``htdemucs_6s``) during A2A for melodic roles
        AND conditionally during ``prompt_only`` whenever the purity analyzer flags
        multi-instrument bleed.
        """
        self._last_demucs_rejected_silence = False
        if self.isolate_stem == "off":
            return wav_bytes, False
        if self.isolate_stem == "auto" and not audio2audio_enabled and not bleed_detected:
            return wav_bytes, False

        norm_role = str(role or "lead").strip().lower()
        should_bleed_strip = (
            (audio2audio_enabled and norm_role in DEMUCS_BLEED_STRIP_ROLES)
            or (bleed_detected and norm_role in PROMPT_ONLY_BLEED_STRIP_ROLES)
        )
        if should_bleed_strip:
            strip_status: Dict[str, Any] = {}
            stripped_wav, applied = strip_bleed_with_demucs(
                wav_bytes,
                role=norm_role,
                audio2audio_enabled=audio2audio_enabled,
                enabled=True,
                status_out=strip_status,
                bleed_detected=bleed_detected,
            )
            if strip_status.get("demucs_rejected_silence"):
                self._last_demucs_rejected_silence = True
                return wav_bytes, False
            if applied or self.isolate_stem == "auto":
                return stripped_wav, applied

        try:
            import torch  # type: ignore[import-not-found]
            import demucs.api  # type: ignore[import-not-found]
        except ImportError:
            return wav_bytes, False

        model_name = "htdemucs_6s" if norm_role in ("guitar", "brass", "strings", "woodwinds") else "htdemucs"
        separator = _get_demucs_separator(demucs.api, torch, model_name)
        if separator is None:
            return wav_bytes, False
        try:
            nchannels, sampwidth, sample_rate, nframes = _inspect_wav_header(wav_bytes)
            with wave.open(io.BytesIO(wav_bytes), "rb") as reader:
                raw_frames = reader.readframes(nframes)
            floats = _decode_pcm_float(raw_frames, sampwidth, nframes * nchannels)
            wav_tensor = torch.tensor(floats, dtype=torch.float32).reshape(nframes, nchannels).T
            if wav_tensor.shape[0] == 1:
                wav_tensor = wav_tensor.repeat(2, 1)

            origin, separated = separator.separate_tensor(wav_tensor, sr=sample_rate)
            origin_cpu = _to_cpu_detached(origin if origin is not None else wav_tensor)
            separated_cpu = {k: _to_cpu_detached(v) for k, v in separated.items() if v is not None}

            if norm_role == "vocal_texture" and "vocals" in separated_cpu:
                chosen = separated_cpu["vocals"]
            elif norm_role == "guitar" and "guitar" in separated_cpu:
                chosen = separated_cpu["guitar"]
            else:
                other = separated_cpu.get("other")
                drums = separated_cpu.get("drums")
                bass = separated_cpu.get("bass")
                if other is None:
                    return wav_bytes, False
                raw_rms = float(torch.sqrt(torch.mean(origin_cpu * origin_cpu)).item())
                other_rms = float(torch.sqrt(torch.mean(other * other)).item())
                # 18 dB drop threshold: 10 ** (-18 / 20) ~= 0.12589
                if (
                    raw_rms > 1e-6
                    and other_rms < raw_rms * (10.0 ** (-18.0 / 20.0))
                    and drums is not None
                    and bass is not None
                ):
                    chosen = origin_cpu - drums - bass
                else:
                    chosen = other

            chosen = _to_cpu_detached(chosen)
            if nchannels == 1 and chosen.shape[0] > 1:
                chosen = chosen.mean(dim=0, keepdim=True)
            chosen_list = chosen.T.contiguous().reshape(-1).tolist()
            if not chosen_list or not all(math.isfinite(float(x)) for x in chosen_list):
                self._last_demucs_rejected_silence = True
                return wav_bytes, False
            sep_sr_raw = getattr(separator, "samplerate", sample_rate)
            sep_sr = int(sep_sr_raw) if isinstance(sep_sr_raw, (int, float)) and int(sep_sr_raw) > 0 else sample_rate
            out_pcm = _encode_pcm_float(chosen_list, sampwidth)
            out_buf = io.BytesIO()
            with wave.open(out_buf, "wb") as writer:
                writer.setnchannels(nchannels)
                writer.setsampwidth(sampwidth)
                writer.setframerate(sep_sr)
                writer.writeframes(out_pcm)
            iso_wav = out_buf.getvalue()
            if _is_demucs_output_collapsed(wav_bytes, iso_wav):
                orig_peak, orig_rms = _measure_wav_peak_and_rms_dbfs(wav_bytes)
                iso_peak, iso_rms = _measure_wav_peak_and_rms_dbfs(iso_wav)
                print(
                    f"[APOLLO_STEM_WARN] Demucs stem isolation collapsed audible {norm_role} stem "
                    f"(orig={orig_peak:.1f}/{orig_rms:.1f} dBFS -> iso={iso_peak:.1f}/{iso_rms:.1f} dBFS); "
                    f"rejecting Demucs output.",
                    flush=True,
                )
                self._last_demucs_rejected_silence = True
                return wav_bytes, False
            return iso_wav, True
        except Exception:
            if self.isolate_stem == "demucs":
                raise
            return wav_bytes, False

    def generate_wav_with_metadata(self, payload: Dict[str, Any]) -> Tuple[bytes, Dict[str, Any]]:
        """Run ACE-Step inference and return ``(conformed_wav_bytes, telemetry_metadata)``."""
        role = str(payload.get("role", "lead")).strip().lower()
        with self._pipeline_lock:
            with self._state_lock:
                self.active_requests += 1
                self.last_activity_ts = time.monotonic()
            try:
                if self._pipeline is None:
                    self.load()
                if self._pipeline is None:
                    raise RuntimeError(self._load_error or "ACE-Step pipeline is not available.")

                with self._state_lock:
                    self.state = "generating"
                    self.progress = 1.0
                    self.stage_detail = f"Generating {role} stem..."

                norm_key, norm_mode = normalize_key_and_mode(
                    str(payload.get("key", "C")),
                    str(payload.get("mode", "minor")),
                )
                cond_b64 = payload.get("conditioning_audio_base64")
                cond_mode_raw = payload.get("conditioning_mode")
                cond_mode = str(cond_mode_raw).strip().lower() if cond_mode_raw else None
                audio2audio_enabled = isinstance(cond_b64, str) and bool(cond_b64.strip())
                caption_cond_mode = cond_mode or ("" if audio2audio_enabled else "prompt_only")
                caption = build_ace_step_caption(payload, conditioning_mode=caption_cond_mode)
                duration_seconds = float(payload.get("duration_seconds", 16.0))
                target_sample_rate = int(payload.get("sample_rate", 44100))
                guidance_scale = float(payload.get("guidance_scale", 7.5))
                seed_raw = payload.get("seed")
                seed_val: Optional[int] = None
                if seed_raw is not None and not isinstance(seed_raw, bool):
                    try:
                        parsed_seed = int(seed_raw)
                        if parsed_seed > 0:
                            seed_val = parsed_seed
                    except (TypeError, ValueError):
                        seed_val = None
                seed = seed_val if seed_val is not None else (secrets.randbelow(0x7FFFFFFF) + 1)

                mix_level = float(payload.get("conditioning_mix_level", 0.7))
                sig_params = self._pipeline_call_params()

                with tempfile.TemporaryDirectory(prefix="apollo_acestep_") as tmp_dir:
                    out_wav = Path(tmp_dir) / "generated_stem.wav"
                    cond_wav_path: Optional[str] = None
                    if audio2audio_enabled and isinstance(cond_b64, str):
                        cond_file = Path(tmp_dir) / "conditioning_bed.wav"
                        cond_file.write_bytes(base64.b64decode(cond_b64))
                        cond_wav_path = str(cond_file)

                    a2a = compute_ace_step_a2a_params(
                        role=role,
                        base_infer_step=self.infer_steps,
                        guidance_scale=guidance_scale,
                        audio2audio_enable=audio2audio_enabled,
                        conditioning_mix_level=mix_level,
                        conditioning_mode=cond_mode,
                        cfg_type="apg",
                        pipeline_params=sig_params,
                    )

                    kwargs: Dict[str, Any] = {
                        "audio_duration": duration_seconds,
                        "prompt": caption,
                        "lyrics": "[instrumental]",
                        "infer_step": a2a["effective_infer_step"],
                        "guidance_scale": a2a["effective_guidance_scale"],
                        "manual_seeds": [seed],
                        "save_path": str(out_wav),
                    }
                    if a2a["include_negative_prompt"] and a2a["negative_prompt"]:
                        kwargs["negative_prompt"] = a2a["negative_prompt"]
                    if "cfg_type" in sig_params:
                        kwargs["cfg_type"] = "apg"
                    if "use_erg_tag" in sig_params:
                        kwargs["use_erg_tag"] = True
                    if a2a["include_guidance_interval"] and "guidance_interval" in sig_params:
                        kwargs["guidance_interval"] = a2a["guidance_interval"]

                    if cond_wav_path is not None:
                        # Audio-to-audio rhythmic & harmonic conditioning against Apollo's bed WAV.
                        strength = float(a2a["effective_ref_audio_strength"])
                        if "audio2audio_enable" in sig_params:
                            kwargs["audio2audio_enable"] = True
                            if "task" in sig_params:
                                kwargs["task"] = "text2music"
                        else:
                            kwargs["task"] = "audio2audio"
                        kwargs["ref_audio_input"] = cond_wav_path
                        kwargs["ref_audio_strength"] = strength

                    result = self._pipeline(**kwargs)

                    raw_wav: Optional[bytes] = None
                    if out_wav.is_file() and out_wav.stat().st_size >= 44:
                        raw_wav = out_wav.read_bytes()
                    elif isinstance(result, (list, tuple)) and result:
                        candidate = Path(str(result[0]))
                        if candidate.is_file():
                            raw_wav = candidate.read_bytes()

                    if raw_wav is None:
                        raise RuntimeError("ACE-Step pipeline completed without producing a WAV file.")

                    raw_peak_dbfs, raw_rms_dbfs = _measure_wav_peak_and_rms_dbfs(raw_wav)
                    silence_fallback_triggered = False

                    if audio2audio_enabled and (
                        raw_peak_dbfs < STEM_A2A_SILENCE_PEAK_DBFS
                        or raw_rms_dbfs < STEM_A2A_SILENCE_RMS_DBFS
                    ):
                        req_guidance = (
                            guidance_scale
                            if (math.isfinite(guidance_scale) and guidance_scale >= 0.0)
                            else 7.5
                        )
                        fallback_guidance = min(10.0, req_guidance)
                        a2a = compute_ace_step_a2a_params(
                            role=role,
                            base_infer_step=self.infer_steps,
                            guidance_scale=fallback_guidance,
                            audio2audio_enable=False,
                            conditioning_mix_level=0.0,
                            conditioning_mode=None,
                            cfg_type="apg",
                            pipeline_params=sig_params,
                        )
                        print(
                            f"[APOLLO_STEM_WARN] A2A stem collapsed to silence "
                            f"(role={role}, raw_peak={raw_peak_dbfs:.1f} dBFS, raw_rms={raw_rms_dbfs:.1f} dBFS); "
                            f"retrying once without A2A "
                            f"(guidance_scale={a2a['effective_guidance_scale']:.2f}, "
                            f"guidance_interval={a2a['guidance_interval']:.2f}).",
                            flush=True,
                        )
                        retry_caption = build_ace_step_caption(
                            payload, conditioning_mode="prompt_only"
                        )
                        retry_wav = Path(tmp_dir) / "generated_stem_retry.wav"
                        retry_kwargs: Dict[str, Any] = {
                            "audio_duration": duration_seconds,
                            "prompt": retry_caption,
                            "lyrics": "[instrumental]",
                            "infer_step": a2a["effective_infer_step"],
                            "guidance_scale": a2a["effective_guidance_scale"],
                            "manual_seeds": [seed],
                            "save_path": str(retry_wav),
                        }
                        if a2a["include_negative_prompt"] and a2a["negative_prompt"]:
                            retry_kwargs["negative_prompt"] = a2a["negative_prompt"]
                        if "cfg_type" in sig_params:
                            retry_kwargs["cfg_type"] = "apg"
                        if "use_erg_tag" in sig_params:
                            retry_kwargs["use_erg_tag"] = True
                        if "audio2audio_enable" in sig_params:
                            retry_kwargs["audio2audio_enable"] = False
                        if "task" in sig_params:
                            retry_kwargs["task"] = "text2music"
                        if a2a["include_guidance_interval"] and "guidance_interval" in sig_params:
                            retry_kwargs["guidance_interval"] = a2a["guidance_interval"]

                        retry_result = self._pipeline(**retry_kwargs)
                        retry_raw_wav: Optional[bytes] = None
                        if retry_wav.is_file() and retry_wav.stat().st_size >= 44:
                            retry_raw_wav = retry_wav.read_bytes()
                        elif isinstance(retry_result, (list, tuple)) and retry_result:
                            retry_candidate = Path(str(retry_result[0]))
                            if retry_candidate.is_file():
                                retry_raw_wav = retry_candidate.read_bytes()

                        if retry_raw_wav is None:
                            raise RuntimeError(
                                "ACE-Step fallback retry completed without producing a WAV file."
                            )

                        raw_wav = retry_raw_wav
                        raw_peak_dbfs, raw_rms_dbfs = _measure_wav_peak_and_rms_dbfs(raw_wav)
                        audio2audio_enabled = False
                        silence_fallback_triggered = True

                    purity_mod = _get_stem_purity_module()
                    raw_purity = (
                        purity_mod.analyze_stem_purity(raw_wav, role)
                        if purity_mod is not None
                        else None
                    )
                    bleed_detected = bool(raw_purity is not None and raw_purity.needs_bleed_strip)

                    isolated_wav, demucs_applied = self._maybe_isolate_stem(
                        raw_wav,
                        role,
                        audio2audio_enabled=audio2audio_enabled,
                        bleed_detected=bleed_detected,
                    )
                    demucs_rejected_silence = bool(self._last_demucs_rejected_silence)

                    # Zero-VRAM role-aware spectral cleanup (zero-copy pass-through on clean stems)
                    spectral_cleanup_actions: list[str] = []
                    post_clean_purity = raw_purity
                    if purity_mod is not None:
                        cleaned_wav, _, post_clean_purity, spectral_cleanup_actions = (
                            purity_mod.clean_stem_bleed_wav_bytes(isolated_wav, role)
                        )
                    else:
                        cleaned_wav = isolated_wav

                    # Optional 1-shot clean-seed purity retry ONLY if stem remains severely
                    # contaminated after Demucs + spectral cleanup (0 extra GPU work on clean stems).
                    purity_retry_triggered = False
                    severe_remaining_bleed = bool(
                        self.purity_retry_enabled
                        and not silence_fallback_triggered
                        and purity_mod is not None
                        and post_clean_purity is not None
                        and post_clean_purity.purity_score < PURITY_RETRY_SCORE_THRESHOLD
                        and any(
                            flag in ("sub_bass_bleed", "percussive_drum_bleed", "high_band_bleed")
                            for flag in post_clean_purity.bleed_flags
                        )
                    )
                    if severe_remaining_bleed and purity_mod is not None and post_clean_purity is not None:
                        retry_seed = ((int(seed) + 104729) & 0x7FFFFFFF) or 1
                        retry_a2a = compute_ace_step_a2a_params(
                            role=role,
                            base_infer_step=self.infer_steps,
                            guidance_scale=min(10.5, float(a2a["effective_guidance_scale"])),
                            audio2audio_enable=False,
                            conditioning_mix_level=0.0,
                            conditioning_mode="prompt_only",
                            cfg_type="apg",
                            pipeline_params=sig_params,
                        )
                        retry_caption = build_ace_step_caption(
                            payload, conditioning_mode="prompt_only"
                        )
                        purity_retry_wav = Path(tmp_dir) / "generated_stem_purity_retry.wav"
                        purity_retry_kwargs: Dict[str, Any] = {
                            "audio_duration": duration_seconds,
                            "prompt": retry_caption,
                            "lyrics": "[instrumental]",
                            "infer_step": retry_a2a["effective_infer_step"],
                            "guidance_scale": retry_a2a["effective_guidance_scale"],
                            "manual_seeds": [retry_seed],
                            "save_path": str(purity_retry_wav),
                        }
                        if retry_a2a["include_negative_prompt"] and retry_a2a["negative_prompt"]:
                            purity_retry_kwargs["negative_prompt"] = (
                                "full band mix, accompaniment, background instruments, "
                                + str(retry_a2a["negative_prompt"])
                            )
                        if "cfg_type" in sig_params:
                            purity_retry_kwargs["cfg_type"] = "apg"
                        if "use_erg_tag" in sig_params:
                            purity_retry_kwargs["use_erg_tag"] = True
                        if "audio2audio_enable" in sig_params:
                            purity_retry_kwargs["audio2audio_enable"] = False
                        if "task" in sig_params:
                            purity_retry_kwargs["task"] = "text2music"
                        if retry_a2a["include_guidance_interval"] and "guidance_interval" in sig_params:
                            purity_retry_kwargs["guidance_interval"] = retry_a2a["guidance_interval"]

                        try:
                            p_result = self._pipeline(**purity_retry_kwargs)
                            cand_wav: Optional[bytes] = None
                            if purity_retry_wav.is_file() and purity_retry_wav.stat().st_size >= 44:
                                cand_wav = purity_retry_wav.read_bytes()
                            elif isinstance(p_result, (list, tuple)) and p_result:
                                cand_path = Path(str(p_result[0]))
                                if cand_path.is_file():
                                    cand_wav = cand_path.read_bytes()
                            if cand_wav is not None:
                                cand_peak, cand_rms = _measure_wav_peak_and_rms_dbfs(cand_wav)
                                if (
                                    cand_peak >= STEM_FINAL_SILENCE_PEAK_DBFS
                                    and cand_rms >= STEM_FINAL_SILENCE_RMS_DBFS
                                ):
                                    cand_raw_purity = purity_mod.analyze_stem_purity(cand_wav, role)
                                    cand_iso, cand_demucs = self._maybe_isolate_stem(
                                        cand_wav,
                                        role,
                                        audio2audio_enabled=False,
                                        bleed_detected=bool(cand_raw_purity.needs_bleed_strip),
                                    )
                                    cand_clean, _, cand_post_purity, cand_actions = (
                                        purity_mod.clean_stem_bleed_wav_bytes(cand_iso, role)
                                    )
                                    if cand_post_purity.purity_score > post_clean_purity.purity_score + 0.02:
                                        cleaned_wav = cand_clean
                                        post_clean_purity = cand_post_purity
                                        spectral_cleanup_actions = cand_actions
                                        demucs_applied = bool(cand_demucs)
                                        seed = retry_seed
                                        purity_retry_triggered = True
                        except Exception:
                            pass

                    calibrated_wav = _calibrate_stem_loudness_pcm(
                        cleaned_wav,
                        role,
                        target_lufs_setting=self.target_lufs,
                    )
                    conformed_wav, _, _ = _conform_wav_rate_and_duration(
                        calibrated_wav,
                        target_sample_rate=target_sample_rate,
                        target_duration_seconds=duration_seconds,
                    )
                    final_peak_dbfs, final_rms_dbfs = _measure_wav_peak_and_rms_dbfs(conformed_wav)
                    if (
                        final_peak_dbfs < STEM_FINAL_SILENCE_PEAK_DBFS
                        or final_rms_dbfs < STEM_FINAL_SILENCE_RMS_DBFS
                    ):
                        raise RuntimeError(
                            f"Generated stem audio was silent "
                            f"(peak={final_peak_dbfs:.1f} dBFS, rms={final_rms_dbfs:.1f} dBFS)"
                        )
                    final_purity = (
                        purity_mod.analyze_stem_purity(conformed_wav, role)
                        if purity_mod is not None
                        else None
                    )
                    metadata: Dict[str, Any] = {
                        "seed": int(seed),
                        "effective_infer_step": int(a2a["effective_infer_step"]),
                        "effective_guidance_scale": float(a2a["effective_guidance_scale"]),
                        "guidance_interval": float(a2a["guidance_interval"]),
                        "effective_ref_audio_strength": a2a["effective_ref_audio_strength"],
                        "normalized_key": norm_key,
                        "normalized_mode": norm_mode,
                        "conditioning_mode": cond_mode,
                        "audio2audio_enable": bool(audio2audio_enabled),
                        "negative_prompt_supported": bool(a2a["include_negative_prompt"]),
                        "demucs_bleed_stripped": bool(demucs_applied),
                        "demucs_rejected_silence": bool(demucs_rejected_silence),
                        "silence_fallback_triggered": bool(silence_fallback_triggered),
                        "raw_peak_dbfs": round(float(raw_peak_dbfs), 2),
                        "final_peak_dbfs": round(float(final_peak_dbfs), 2),
                        "final_rms_dbfs": round(float(final_rms_dbfs), 2),
                        "role_adherence_version": ROLE_ADHERENCE_VERSION,
                        "stem_purity_version": STEM_PURITY_VERSION,
                        "purity_score_raw": round(float(raw_purity.purity_score), 4) if raw_purity is not None else 1.0,
                        "purity_score_final": round(float(final_purity.purity_score), 4) if final_purity is not None else 1.0,
                        "purity_bleed_flags_raw": list(raw_purity.bleed_flags) if raw_purity is not None else [],
                        "purity_bleed_flags_final": list(final_purity.bleed_flags) if final_purity is not None else [],
                        "spectral_cleanup_applied": bool(spectral_cleanup_actions),
                        "spectral_cleanup_actions": list(spectral_cleanup_actions),
                        "purity_retry_triggered": bool(purity_retry_triggered),
                    }
                    with self._state_lock:
                        self.requests_served += 1
                        self.last_generation_metadata = dict(metadata)
                    return conformed_wav, metadata
            finally:
                with self._state_lock:
                    self.active_requests = max(0, self.active_requests - 1)
                    self._refresh_idle_deadline_locked()
                    if self._pipeline is not None:
                        self.state = "ready"
                        self.progress = 1.0
                        self.stage_detail = "ACE-Step pipeline loaded and ready."
                        self.vram_allocated_mb = self._query_vram_mb()
                    elif self._load_error:
                        self.state = "error"
                    else:
                        self.state = "idle_cold"

    def generate_wav_bytes(self, payload: Dict[str, Any]) -> bytes:
        """Run ACE-Step inference, calibrate stem loudness, and return verified PCM WAV bytes."""
        wav_bytes, _ = self.generate_wav_with_metadata(payload)
        return wav_bytes


def _prefers_json(accept_header: Optional[str]) -> bool:
    if not accept_header:
        return False
    low = accept_header.lower()
    if "application/json" not in low:
        return False
    if "text/html" not in low:
        return True
    # Compare position as simple tie-breaker when both are listed
    return low.find("application/json") < low.find("text/html")


def _safe_checkpoint_label(checkpoint_dir: str) -> str:
    raw = str(checkpoint_dir or "").strip()
    if not raw:
        return "HuggingFace Cache (ACE-Step-v1-3.5B)"
    name = Path(raw).name
    return name or "local-checkpoint"


def _render_status_html(
    health: Dict[str, Any],
    *,
    auth_required: bool,
    checkpoint_label: str,
    demucs_installed: bool,
) -> str:
    state = str(health.get("state") or "idle_cold")
    available = bool(health.get("available"))
    warm = bool(health.get("warm"))
    progress_pct = int(round(float(health.get("progress") or 0.0) * 100.0))
    vram_mb = float(health.get("vram_mb") or 0.0)
    uptime_s = float(health.get("uptime_seconds") or 0.0)
    idle_sec = int(health.get("idle_offload_seconds") or 0)
    idle_rem = health.get("idle_remaining_seconds")

    if not available:
        pill_text = "UNAVAILABLE"
        pill_bg = "#3b1d24"
        pill_fg = "#ff7b72"
    elif state == "loading_weights":
        pill_text = f"LOADING WEIGHTS ({progress_pct}%)"
        pill_bg = "#2b2416"
        pill_fg = "#e3b341"
    elif state == "generating":
        pill_text = "GENERATING STEM"
        pill_bg = "#132c33"
        pill_fg = "#58a6ff"
    elif state == "offloaded":
        pill_text = "OFFLOADED - 0 MB VRAM"
        pill_bg = "#1f2430"
        pill_fg = "#a5b4fc"
    elif warm:
        pill_text = "READY - WARM"
        pill_bg = "#122c29"
        pill_fg = "#2ec4b6"
    else:
        pill_text = "READY - COLD"
        pill_bg = "#192531"
        pill_fg = "#79c0ff"

    auto_refresh = (
        '<meta http-equiv="refresh" content="3">'
        if state in ("starting", "loading_weights")
        else ""
    )
    auth_badge = (
        '<span class="badge badge-warn">Bearer Auth: Enabled on /health &amp; /v1/stems/generate</span>'
        if auth_required
        else '<span class="badge">Loopback / Open Auth</span>'
    )
    if idle_sec <= 0:
        idle_text = "Disabled (Keep Loaded)"
    elif idle_rem is not None:
        idle_text = f"{idle_sec}s policy ({idle_rem:.0f}s remaining)"
    else:
        idle_text = f"{idle_sec}s policy"

    esc = html.escape
    device_html = esc(str(health.get("device") or "unknown"))
    model_html = esc(str(health.get("model_id") or DEFAULT_MODEL_ID))
    license_html = esc(str(health.get("license_id") or DEFAULT_LICENSE_ID))
    reason_html = esc(str(health.get("reason") or ""))
    stage_html = esc(str(health.get("stage_detail") or ""))
    dtype_html = esc(str(health.get("dtype") or "auto"))
    cpu_offload_html = "Enabled" if health.get("cpu_offload") else "Disabled"
    isolate_html = esc(
        f"{health.get('isolate_stem', 'auto')} (demucs: {'installed' if demucs_installed else 'absent'})"
    )
    lufs_html = esc(str(health.get("target_lufs") or "auto"))
    ckpt_html = esc(checkpoint_label)
    reqs_html = esc(str(health.get("requests_served", 0)))
    contract_html = esc(str(health.get("schema_version") or NEURAL_STEM_CONTRACT_VERSION))

    return f"""<!DOCTYPE html>
<html lang="en">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
{auto_refresh}
<title>Apollo ACE-Step Neural Stem Server</title>
<style>
  :root {{
    color-scheme: dark;
    --bg: #0d1117;
    --card: #141922;
    --border: #242c3a;
    --text: #e6edf3;
    --muted: #8b949e;
    --accent: #2ec4b6;
  }}
  * {{ box-sizing: border-box; }}
  body {{
    margin: 0;
    padding: 28px 20px;
    background: var(--bg);
    color: var(--text);
    font-family: -apple-system, BlinkMacSystemFont, "Segoe UI", Roboto, sans-serif;
    line-height: 1.45;
  }}
  .wrap {{ max-width: 880px; margin: 0 auto; }}
  .header {{
    display: flex; flex-wrap: wrap; justify-content: space-between; align-items: center;
    gap: 12px; margin-bottom: 18px;
  }}
  h1 {{ margin: 0; font-size: 21px; font-weight: 600; letter-spacing: 0.2px; }}
  .sub {{ color: var(--muted); font-size: 13px; margin-top: 4px; }}
  .pill {{
    display: inline-block; padding: 6px 12px; border-radius: 999px;
    font-size: 12px; font-weight: 700; letter-spacing: 0.5px;
    background: {pill_bg}; color: {pill_fg}; border: 1px solid {pill_fg}55;
  }}
  .badges {{ display: flex; flex-wrap: wrap; gap: 8px; margin-bottom: 16px; }}
  .badge {{
    font-size: 12px; padding: 4px 10px; border-radius: 6px;
    background: #1a212e; color: #c9d1d9; border: 1px solid var(--border);
  }}
  .badge-warn {{ color: #e3b341; border-color: #e3b34155; }}
  .grid {{
    display: grid; grid-template-columns: repeat(auto-fit, minmax(230px, 1fr));
    gap: 12px; margin-bottom: 16px;
  }}
  .card {{
    background: var(--card); border: 1px solid var(--border);
    border-radius: 10px; padding: 14px 16px;
  }}
  .k {{ font-size: 11px; text-transform: uppercase; letter-spacing: 0.7px; color: var(--muted); }}
  .v {{ font-size: 14px; font-weight: 600; margin-top: 4px; word-break: break-word; }}
  .links {{ display: flex; flex-wrap: wrap; gap: 10px; margin-top: 14px; }}
  a.btn {{
    display: inline-block; text-decoration: none; font-size: 13px; font-weight: 600;
    color: var(--bg); background: var(--accent); padding: 7px 14px; border-radius: 7px;
  }}
  a.btn-sec {{
    background: #1c2432; color: var(--text); border: 1px solid var(--border);
  }}
</style>
</head>
<body>
<div class="wrap">
  <div class="header">
    <div>
      <h1>Apollo ACE-Step Neural Stem Server</h1>
      <div class="sub">{reason_html}</div>
    </div>
    <span class="pill">{esc(pill_text)}</span>
  </div>
  <div class="badges">
    <span class="badge">Contract: {contract_html}</span>
    <span class="badge">License: {license_html}</span>
    {auth_badge}
  </div>
  <div class="grid">
    <div class="card"><div class="k">Compute Device</div><div class="v">{device_html}</div></div>
    <div class="card"><div class="k">Model / Checkpoint</div><div class="v">{model_html} ({ckpt_html})</div></div>
    <div class="card"><div class="k">Precision &amp; CPU Offload</div><div class="v">{dtype_html} | {cpu_offload_html}</div></div>
    <div class="card"><div class="k">VRAM Allocated</div><div class="v">{vram_mb:.1f} MB</div></div>
    <div class="card"><div class="k">Idle VRAM Offload</div><div class="v">{esc(idle_text)}</div></div>
    <div class="card"><div class="k">Stem Isolation / Target LUFS</div><div class="v">{isolate_html} | {lufs_html}</div></div>
    <div class="card"><div class="k">Uptime &amp; Requests</div><div class="v">{uptime_s:.0f}s | {reqs_html} served</div></div>
    <div class="card"><div class="k">Stage Detail</div><div class="v">{stage_html}</div></div>
  </div>
  <div class="links">
    <a class="btn" href="/health">Health JSON (/health)</a>
    <a class="btn btn-sec" href="/docs">OpenAPI Docs (/docs)</a>
    <a class="btn btn-sec" href="/openapi.json">Schema (/openapi.json)</a>
  </div>
</div>
</body>
</html>
"""


def create_app(
    runtime: AceStepRuntime,
    *,
    expected_api_key: str = "",
    control_token: str = "",
    shutdown_callback: Optional[Callable[[], None]] = None,
) -> Any:
    """Create the FastAPI application speaking ``neural_stem_v1`` + Slice 16A lifecycle endpoints."""
    from fastapi import Body, FastAPI, Header, HTTPException, Request, Response  # type: ignore[import-not-found]
    from fastapi.responses import HTMLResponse, JSONResponse  # type: ignore[import-not-found]
    from pydantic import BaseModel, ConfigDict, Field, ValidationError

    class StemGenerateBody(BaseModel):
        model_config = ConfigDict(extra="forbid")

        schema_version: Literal["neural_stem_v1"] = NEURAL_STEM_CONTRACT_VERSION
        request_id: str = Field(default="", max_length=128)
        role: Literal[
            "lead",
            "strings",
            "pad",
            "brass",
            "vocal_texture",
            "guitar",
            "solo",
            "synth_lead",
            "woodwinds",
            "choir",
            "drums",
            "bass",
            "percussion",
            "keys",
        ]
        prompt: str = Field(..., min_length=1, max_length=2000)
        genre: str = Field(default="", max_length=128)
        bpm: float = Field(default=120.0, ge=30.0, le=240.0)
        key: str = Field(default="C", min_length=1, max_length=32)
        mode: str = Field(default="minor", min_length=1, max_length=32)
        start_bar: int = Field(default=1, ge=1)
        duration_bars: int = Field(default=8, ge=1, le=128)
        duration_seconds: float = Field(default=16.0, gt=0.0, le=600.0)
        conditioning_audio_path: Optional[str] = None
        conditioning_audio_base64: Optional[str] = None
        conditioning_mix_level: float = Field(default=0.7, ge=0.0, le=1.0)
        conditioning_mode: Optional[str] = Field(default=None, max_length=64)
        seed: Optional[int] = None
        sample_rate: int = Field(default=44100, ge=8000, le=192000)
        guidance_scale: float = Field(default=7.5, ge=0.0, le=30.0)

    class IdlePolicyBody(BaseModel):
        model_config = ConfigDict(extra="forbid")

        idle_offload_seconds: Optional[int] = Field(default=None, ge=0, le=86400)
        extend_seconds: Optional[int] = Field(default=None, ge=0, le=86400)

    _ns: Dict[str, Any] = {"Optional": Optional, "Literal": Literal}
    StemGenerateBody.model_rebuild(_types_namespace=_ns)
    IdlePolicyBody.model_rebuild(_types_namespace=_ns)

    def _check_auth(authorization: Optional[str]) -> None:
        if not expected_api_key:
            return
        token = ""
        if authorization and authorization.lower().startswith("bearer "):
            token = authorization[7:].strip()
        if not token or not secrets.compare_digest(token, expected_api_key):
            raise HTTPException(status_code=401, detail="Invalid or missing Bearer API key.")

    def _check_control_auth(
        request: Request,
        x_apollo_control_token: Optional[str],
    ) -> None:
        client_host = str(request.client.host if request.client else "").strip().lower()
        if client_host not in _LOOPBACK_HOSTS:
            raise HTTPException(status_code=403, detail="Control endpoint is loopback-only.")
        if control_token:
            provided = str(x_apollo_control_token or "").strip()
            if not provided or not secrets.compare_digest(provided, control_token):
                raise HTTPException(status_code=403, detail="Invalid or missing X-Apollo-Control-Token.")

    def _resolve_route_annotations(fn: Callable[..., Any]) -> Callable[..., Any]:
        """Resolve local FastAPI types on nested handlers before route registration.

        ``from __future__ import annotations`` stringifies annotations on closures
        inside ``create_app()``. Because ``fastapi`` is intentionally imported lazily
        (zero heavy top-level imports), module globals lack ``Request``/``Response``,
        which otherwise causes FastAPI to treat ``request`` as a required query
        parameter (HTTP 422) and fail OpenAPI generation on ``-> Response``.
        """
        local_types: Dict[str, Any] = {
            "Request": Request,
            "Response": Response,
        }
        ann = getattr(fn, "__annotations__", None)
        if isinstance(ann, dict):
            for key, val in list(ann.items()):
                if isinstance(val, str) and val in local_types:
                    ann[key] = local_types[val]
        return fn

    app = FastAPI(
        title="Apollo Slice 12 — ACE-Step Neural Stem Server",
        version="1.1.0",
        description="Apache-2.0 ACE-Step server speaking Apollo neural_stem_v1.",
    )

    @app.get("/")
    @_resolve_route_annotations
    def root_status(
        accept: Optional[str] = Header(default=""),
    ) -> Any:
        health_info = runtime.health_dict()
        ckpt_label = _safe_checkpoint_label(runtime.checkpoint_dir)
        if _prefers_json(accept):
            safe_payload = {
                "service": "Apollo ACE-Step Neural Stem Server",
                **health_info,
                "auth_required": bool(expected_api_key),
                "checkpoint_label": ckpt_label,
                "endpoints": {
                    "health": "/health",
                    "generate": "/v1/stems/generate",
                    "docs": "/docs",
                    "openapi": "/openapi.json",
                },
            }
            return JSONResponse(status_code=200, content=safe_payload, headers={"Cache-Control": "no-store"})

        body_html = _render_status_html(
            health_info,
            auth_required=bool(expected_api_key),
            checkpoint_label=ckpt_label,
            demucs_installed=runtime._has_demucs(),
        )
        return HTMLResponse(
            status_code=200,
            content=body_html,
            headers={"Cache-Control": "no-store"},
        )

    @app.get("/favicon.ico")
    @_resolve_route_annotations
    def favicon() -> Any:
        return Response(status_code=204)

    @app.get("/health")
    def health(authorization: Optional[str] = Header(default=None)) -> Dict[str, Any]:
        _check_auth(authorization)
        return runtime.health_dict()

    @app.post("/v1/internal/warmup")
    @_resolve_route_annotations
    def internal_warmup(
        request: Request,
        x_apollo_control_token: Optional[str] = Header(default=None, alias="X-Apollo-Control-Token"),
    ) -> Dict[str, Any]:
        _check_control_auth(request, x_apollo_control_token)
        info = runtime.start_warmup_async()
        return {"ok": True, **info}

    @app.post("/v1/internal/offload")
    @_resolve_route_annotations
    def internal_offload(
        request: Request,
        x_apollo_control_token: Optional[str] = Header(default=None, alias="X-Apollo-Control-Token"),
    ) -> Dict[str, Any]:
        _check_control_auth(request, x_apollo_control_token)
        offloaded = runtime.offload(reason="manual", blocking=False)
        health_info = runtime.health_dict()
        if not offloaded:
            return {
                **health_info,
                "ok": False,
                "offloaded": False,
                "busy": True,
                "detail": "GPU server is currently busy (loading weights or generating); wait or click Stop.",
            }
        return {**health_info, "ok": True, "offloaded": True}

    @app.post("/v1/internal/idle_policy")
    @_resolve_route_annotations
    def internal_idle_policy(
        request: Request,
        raw_body: Optional[Dict[str, Any]] = Body(default=None),
        x_apollo_control_token: Optional[str] = Header(default=None, alias="X-Apollo-Control-Token"),
    ) -> Dict[str, Any]:
        _check_control_auth(request, x_apollo_control_token)
        try:
            policy = IdlePolicyBody.model_validate(raw_body or {})
        except ValidationError as exc:
            raise HTTPException(status_code=422, detail=exc.errors()) from exc
        info = runtime.set_idle_policy(
            idle_offload_seconds=policy.idle_offload_seconds,
            extend_seconds=policy.extend_seconds,
        )
        return {"ok": True, **info}

    @app.post("/v1/internal/shutdown")
    @_resolve_route_annotations
    def internal_shutdown(
        request: Request,
        x_apollo_control_token: Optional[str] = Header(default=None, alias="X-Apollo-Control-Token"),
    ) -> Dict[str, Any]:
        _check_control_auth(request, x_apollo_control_token)
        runtime.stop_background_threads()
        if shutdown_callback is not None:
            cb = shutdown_callback

            def _trigger() -> None:
                time.sleep(0.15)
                try:
                    cb()
                except Exception:
                    pass

            threading.Thread(target=_trigger, name="apollo-acestep-shutdown", daemon=True).start()
        return {"ok": True, "shutting_down": True}

    @app.post("/v1/generate-stem")
    @app.post("/v1/stems/generate")
    def generate_stem(
        raw_body: Dict[str, Any] = Body(...),
        authorization: Optional[str] = Header(default=None),
        x_apollo_conditioning_mode: Optional[str] = Header(
            default=None, alias="X-Apollo-Conditioning-Mode"
        ),
    ) -> Dict[str, Any]:
        _check_auth(authorization)
        try:
            body = StemGenerateBody.model_validate(raw_body)
        except ValidationError as exc:
            raise HTTPException(status_code=422, detail=exc.errors()) from exc
        t0 = time.perf_counter()
        health_info = runtime.health_dict()
        if not health_info.get("available"):
            return {
                "schema_version": NEURAL_STEM_CONTRACT_VERSION,
                "request_id": body.request_id,
                "status": "unavailable",
                "role": body.role,
                "bpm": body.bpm,
                "start_bar": body.start_bar,
                "model_id": runtime.model_id,
                "license_id": runtime.license_id,
                "latency_ms": round((time.perf_counter() - t0) * 1000.0, 2),
                "error_message": str(health_info.get("reason") or "ACE-Step runtime unavailable."),
            }

        try:
            payload_dict = body.model_dump(mode="python")
            if payload_dict.get("conditioning_mode") is None and x_apollo_conditioning_mode:
                cleaned_mode = str(x_apollo_conditioning_mode).strip()
                if cleaned_mode:
                    payload_dict["conditioning_mode"] = cleaned_mode
            wav_bytes, gen_metadata = runtime.generate_wav_with_metadata(payload_dict)
            try:
                _, _, actual_sr, actual_frames = _inspect_wav_header(wav_bytes)
                actual_duration = round(actual_frames / float(actual_sr), 4) if actual_sr > 0 else body.duration_seconds
            except (wave.Error, EOFError, OSError):
                actual_sr = body.sample_rate
                actual_duration = body.duration_seconds
            return {
                "schema_version": NEURAL_STEM_CONTRACT_VERSION,
                "request_id": body.request_id,
                "status": "ok",
                "role": body.role,
                "audio_wav_base64": base64.b64encode(wav_bytes).decode("ascii"),
                "sample_rate": actual_sr,
                "duration_seconds": actual_duration,
                "bpm": body.bpm,
                "start_bar": body.start_bar,
                "model_id": runtime.model_id,
                "license_id": runtime.license_id,
                "latency_ms": round((time.perf_counter() - t0) * 1000.0, 2),
                "error_message": "",
                "metadata": gen_metadata,
            }
        except Exception as exc:
            return {
                "schema_version": NEURAL_STEM_CONTRACT_VERSION,
                "request_id": body.request_id,
                "status": "error",
                "role": body.role,
                "bpm": body.bpm,
                "start_bar": body.start_bar,
                "model_id": runtime.model_id,
                "license_id": runtime.license_id,
                "latency_ms": round((time.perf_counter() - t0) * 1000.0, 2),
                "error_message": str(exc),
            }

    return app


def parse_args(argv: Optional[list[str]] = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Run Apollo's Apache-2.0 ACE-Step neural_stem_v1 HTTP server (Colab / Local GPU)."
    )
    parser.add_argument("--host", default="127.0.0.1", help="Bind address (use 0.0.0.0 on Colab).")
    parser.add_argument("--port", type=int, default=8790, help="HTTP port (default: 8790).")
    parser.add_argument("--model-id", default=DEFAULT_MODEL_ID, help="Reported model_id.")
    parser.add_argument(
        "--checkpoint-dir",
        default=os.environ.get("ACE_STEP_CHECKPOINT_DIR", ""),
        help="Optional local directory for ACE-Step weights (downloads HuggingFace Apache-2.0 weights if empty).",
    )
    parser.add_argument(
        "--dtype",
        default="auto",
        choices=("auto", "bfloat16", "float16", "float32"),
        help="Inference precision: auto (bfloat16 on bf16 CUDA, float16 on CUDA, else float32), bfloat16, float16, or float32.",
    )
    parser.add_argument(
        "--infer-steps",
        type=int,
        default=27,
        help="Diffusion steps (27 is fast & crisp on T4/L4/RTX).",
    )
    parser.add_argument(
        "--cpu-offload",
        action="store_true",
        help="Enable CPU offload for 8 GB GPUs.",
    )
    parser.add_argument(
        "--preload",
        action="store_true",
        help="Load ACE-Step checkpoint eagerly at startup instead of on first request.",
    )
    parser.add_argument(
        "--api-key",
        default=os.environ.get("APOLLO_STEM_SERVER_API_KEY", ""),
        help="Optional Bearer token required on /health and /v1/stems/generate.",
    )
    parser.add_argument(
        "--isolate-stem",
        default="auto",
        choices=("auto", "demucs", "off"),
        help="Post-isolation mode for bleed removal: auto (use demucs if installed), demucs, or off.",
    )
    parser.add_argument(
        "--idle-offload-seconds",
        type=int,
        default=DEFAULT_IDLE_OFFLOAD_SECONDS,
        help="Auto-offload GPU weights after N idle seconds (default: 420 = 7 min; 0 disables).",
    )
    parser.add_argument(
        "--parent-pid",
        type=int,
        default=0,
        help="Optional parent PID; server exits cleanly if parent process disappears.",
    )
    parser.add_argument(
        "--control-token",
        default=os.environ.get("APOLLO_STEM_CONTROL_TOKEN", ""),
        help="Optional X-Apollo-Control-Token required for /v1/internal/* loopback control endpoints.",
    )
    parser.add_argument(
        "--target-lufs",
        default="auto",
        help="Server-side stem loudness calibration target: auto (-18 strings/pad, -16 leads), off, or numeric LUFS.",
    )
    return parser.parse_args(argv)


def _make_uvicorn_shutdown_callback(
    runtime: AceStepRuntime,
    server_holder: Dict[str, Any],
    *,
    force_exit_seconds: float = 0.6,
    exit_fn: Callable[[int], Any] = os._exit,
) -> Callable[[], None]:
    """Request graceful uvicorn shutdown with a bounded hard-exit safety timer.

    When a background ``load_checkpoint`` thread is mid-read, uvicorn graceful
    teardown can stall waiting for worker threads. Firing ``os._exit(0)`` after
    ``force_exit_seconds`` guarantees Stop always exits cleanly within <1s and
    releases 100% of RAM/VRAM.
    """

    def _request_shutdown() -> None:
        runtime.stop_background_threads()
        srv = server_holder.get("server")
        if srv is not None:
            srv.should_exit = True
        if force_exit_seconds > 0.0 and server_holder.get("force_exit_timer") is None:
            timer = threading.Timer(force_exit_seconds, exit_fn, args=(0,))
            timer.name = "apollo-acestep-force-exit"
            timer.daemon = True
            server_holder["force_exit_timer"] = timer
            timer.start()

    return _request_shutdown


def main(argv: Optional[list[str]] = None) -> int:
    args = parse_args(argv)
    try:
        import uvicorn  # type: ignore[import-not-found]
    except ImportError:
        print("Missing uvicorn/fastapi. Install with: pip install fastapi uvicorn pydantic")
        return 1

    runtime = AceStepRuntime(
        model_id=args.model_id,
        checkpoint_dir=args.checkpoint_dir,
        dtype=args.dtype,
        cpu_offload=bool(args.cpu_offload),
        infer_steps=args.infer_steps,
        isolate_stem=args.isolate_stem,
        idle_offload_seconds=max(0, int(args.idle_offload_seconds)),
        target_lufs=str(args.target_lufs or "auto"),
    )
    if args.preload:
        runtime.load()

    server_holder: Dict[str, Any] = {}
    _request_shutdown = _make_uvicorn_shutdown_callback(
        runtime,
        server_holder,
        force_exit_seconds=0.6,
    )

    app = create_app(
        runtime,
        expected_api_key=str(args.api_key or "").strip(),
        control_token=str(args.control_token or "").strip(),
        shutdown_callback=_request_shutdown,
    )
    config = uvicorn.Config(app, host=args.host, port=int(args.port), log_level="info")
    server = uvicorn.Server(config)
    server_holder["server"] = server

    runtime.start_idle_offload_thread(poll_interval=15.0)
    if int(args.parent_pid) > 0:
        runtime.start_parent_watchdog(int(args.parent_pid), on_orphan=_request_shutdown, poll_interval=5.0)

    try:
        server.run()
    finally:
        timer = server_holder.get("force_exit_timer")
        if timer is not None:
            timer.cancel()
        runtime.stop_background_threads()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
