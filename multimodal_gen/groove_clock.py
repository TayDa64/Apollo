"""Unified Master Groove Clock for all 17 Apollo genres (Phase B.5 — Milestone 1).

Eliminates cross-track swing-grid collisions (e.g., 8th-swung drums clashing
against 16th-swung bass/chords) by routing EVERY instrument through a single
authoritative per-song timing clock with empirical microtiming bounds
(Kilchenmann & Senn 2015; Datseris et al. 2019: pocket offsets clamped to
[-12 ms, +22 ms]).
"""

from __future__ import annotations

import random
from dataclasses import dataclass, field
from typing import Any, Dict, Literal, Optional, Tuple, cast

from .utils import TICKS_PER_BEAT, normalize_genre

SubdivisionGrid = Literal[
    "straight_16",
    "straight_8",
    "swing_8",
    "swing_16",
    "compound_6_8",
    "compound_12_8",
    "rubato_free",
]

# Empirical Goldilocks microtiming ceiling (ms) — avoids sloppy >30 ms flams
MIN_POCKET_MS = -12.0
MAX_POCKET_MS = 22.0


@dataclass(frozen=True)
class GenreGrooveSpec:
    """Source-of-Truth rhythmic grid and bounded microtiming profile for a genre."""

    genre: str
    subdivision_grid: SubdivisionGrid
    swing_ratio: float  # 0.50 = dead straight, 0.57 = MPC shuffle, 0.66 = triplet swing
    default_meter: Tuple[int, int] = (4, 4)
    role_pocket_ms: Dict[str, float] = field(default_factory=dict)
    limb_pocket_ms: Dict[str, float] = field(default_factory=dict)
    humanize_jitter_ms: float = 3.0
    step_timing_offsets_ticks: Tuple[int, ...] = ()
    groove_resolution: int = 16


GENRE_GROOVE_SPECS: Dict[str, GenreGrooveSpec] = {
    "g_funk": GenreGrooveSpec(
        genre="g_funk",
        subdivision_grid="swing_16",
        swing_ratio=0.56,
        default_meter=(4, 4),
        role_pocket_ms={"drums": 0.0, "bass": 6.0, "keys": 8.0, "lead": 12.0, "strings": 10.0, "pad": 10.0},
        limb_pocket_ms={
            "kick": 0.0,
            "snare": 10.0,
            "clap": 8.0,
            "hihat": 4.0,
            "open_hat": 4.0,
            "ride": 5.0,
            "rimshot": 11.0,
            "ghost_snare": 13.0,
            "cowbell": 5.0,
        },
        humanize_jitter_ms=3.5,
    ),
    "boom_bap": GenreGrooveSpec(
        genre="boom_bap",
        subdivision_grid="swing_16",
        swing_ratio=0.585,
        default_meter=(4, 4),
        role_pocket_ms={"drums": 0.0, "bass": 5.0, "keys": 8.0, "lead": 10.0, "strings": 8.0, "pad": 10.0},
        limb_pocket_ms={"kick": 0.0, "snare": 14.0, "clap": 12.0, "hihat": 4.0, "ghost_snare": 16.0},
        humanize_jitter_ms=4.5,
    ),
    "ethio_jazz": GenreGrooveSpec(
        genre="ethio_jazz",
        subdivision_grid="swing_8",
        swing_ratio=0.64,
        default_meter=(4, 4),
        role_pocket_ms={"drums": 0.0, "bass": -3.0, "keys": 6.0, "lead": 10.0, "strings": 5.0, "pad": 8.0},
        limb_pocket_ms={"kick": 0.0, "snare": 8.0, "ride": 4.0, "kebero_bass": 0.0, "kebero_slap": 6.0},
        humanize_jitter_ms=4.5,
    ),
    "trap_soul": GenreGrooveSpec(
        genre="trap_soul",
        subdivision_grid="straight_16",
        swing_ratio=0.52,
        default_meter=(4, 4),
        role_pocket_ms={"drums": 0.0, "bass": 0.0, "keys": 8.0, "lead": 10.0, "strings": 10.0, "pad": 12.0},
        limb_pocket_ms={"kick": 0.0, "snare": 6.0, "clap": 5.0, "hihat": 2.0},
        humanize_jitter_ms=3.0,
    ),
    "house": GenreGrooveSpec(
        genre="house",
        subdivision_grid="swing_16",
        swing_ratio=0.555,
        default_meter=(4, 4),
        role_pocket_ms={"drums": 0.0, "bass": 2.0, "keys": 4.0, "lead": 4.0, "strings": 4.0, "pad": 6.0},
        limb_pocket_ms={"kick": 0.0, "snare": 0.0, "clap": 2.0, "hihat": 3.0, "open_hat": 3.0},
        humanize_jitter_ms=1.5,
    ),
    "trap": GenreGrooveSpec(
        genre="trap",
        subdivision_grid="straight_16",
        swing_ratio=0.505,
        default_meter=(4, 4),
        role_pocket_ms={"drums": 0.0, "bass": 0.0, "keys": 4.0, "lead": 6.0, "strings": 6.0, "pad": 8.0},
        limb_pocket_ms={"kick": 0.0, "snare": 4.0, "clap": 3.0, "hihat": 1.0},
        humanize_jitter_ms=2.0,
    ),
    "drill": GenreGrooveSpec(
        genre="drill",
        subdivision_grid="straight_16",
        swing_ratio=0.50,
        default_meter=(4, 4),
        role_pocket_ms={"drums": 0.0, "bass": 0.0, "keys": 3.0, "lead": 5.0, "strings": 5.0, "pad": 6.0},
        limb_pocket_ms={"kick": 0.0, "snare": 3.0, "hihat": 1.0},
        humanize_jitter_ms=1.8,
    ),
    "lofi": GenreGrooveSpec(
        genre="lofi",
        subdivision_grid="swing_16",
        swing_ratio=0.60,
        default_meter=(4, 4),
        role_pocket_ms={"drums": 0.0, "bass": 8.0, "keys": 12.0, "lead": 14.0, "strings": 12.0, "pad": 14.0},
        limb_pocket_ms={"kick": 0.0, "snare": 16.0, "hihat": 6.0},
        humanize_jitter_ms=5.5,
    ),
    "rnb": GenreGrooveSpec(
        genre="rnb",
        subdivision_grid="swing_16",
        swing_ratio=0.555,
        default_meter=(4, 4),
        role_pocket_ms={"drums": 0.0, "bass": 5.0, "keys": 7.0, "lead": 10.0, "strings": 9.0, "pad": 10.0},
        limb_pocket_ms={"kick": 0.0, "snare": 8.0, "clap": 6.0, "hihat": 3.0},
        humanize_jitter_ms=3.5,
    ),
    "neo_soul": GenreGrooveSpec(
        genre="neo_soul",
        subdivision_grid="swing_16",
        swing_ratio=0.61,
        default_meter=(4, 4),
        role_pocket_ms={"drums": 0.0, "bass": 8.0, "keys": 12.0, "lead": 14.0, "strings": 10.0, "pad": 12.0},
        limb_pocket_ms={"kick": -2.0, "snare": 18.0, "hihat": 6.0},
        humanize_jitter_ms=5.0,
    ),
    "jazz": GenreGrooveSpec(
        genre="jazz",
        subdivision_grid="swing_8",
        swing_ratio=0.65,
        default_meter=(4, 4),
        role_pocket_ms={"drums": 0.0, "bass": -4.0, "keys": 8.0, "lead": 10.0, "strings": 6.0, "pad": 8.0},
        limb_pocket_ms={"kick": 0.0, "snare": 6.0, "ride": 0.0, "hihat": 2.0},
        humanize_jitter_ms=5.0,
    ),
    "rock": GenreGrooveSpec(
        genre="rock",
        subdivision_grid="straight_8",
        swing_ratio=0.51,
        default_meter=(4, 4),
        role_pocket_ms={"drums": 0.0, "bass": -2.0, "keys": 0.0, "lead": 3.0, "strings": 2.0, "pad": 4.0},
        limb_pocket_ms={"kick": 0.0, "snare": -3.0, "hihat": 0.0},
        humanize_jitter_ms=3.0,
    ),
    "pop": GenreGrooveSpec(
        genre="pop",
        subdivision_grid="straight_16",
        swing_ratio=0.515,
        default_meter=(4, 4),
        role_pocket_ms={"drums": 0.0, "bass": 0.0, "keys": 2.0, "lead": 4.0, "strings": 4.0, "pad": 5.0},
        limb_pocket_ms={"kick": 0.0, "snare": 2.0, "clap": 2.0, "hihat": 1.0},
        humanize_jitter_ms=2.0,
    ),
    "ambient": GenreGrooveSpec(
        genre="ambient",
        subdivision_grid="rubato_free",
        swing_ratio=0.50,
        default_meter=(4, 4),
        role_pocket_ms={"drums": 0.0, "bass": 6.0, "keys": 12.0, "lead": 14.0, "strings": 16.0, "pad": 18.0},
        limb_pocket_ms={"kick": 0.0, "snare": 8.0},
        humanize_jitter_ms=8.0,
    ),
    "cinematic": GenreGrooveSpec(
        genre="cinematic",
        subdivision_grid="straight_8",
        swing_ratio=0.50,
        default_meter=(4, 4),
        role_pocket_ms={"drums": 0.0, "bass": 2.0, "keys": 6.0, "lead": 10.0, "strings": 12.0, "pad": 14.0},
        limb_pocket_ms={"kick": 0.0, "snare": 4.0, "timpani": 0.0},
        humanize_jitter_ms=5.0,
    ),
    "ethiopian_traditional": GenreGrooveSpec(
        genre="ethiopian_traditional",
        subdivision_grid="compound_6_8",
        swing_ratio=0.65,
        default_meter=(6, 8),
        role_pocket_ms={"drums": 0.0, "bass": 0.0, "keys": 4.0, "lead": 8.0, "strings": 5.0, "pad": 8.0},
        limb_pocket_ms={"kebero_bass": 0.0, "kebero_slap": 5.0, "kick": 0.0, "snare": 5.0},
        humanize_jitter_ms=4.5,
    ),
    "eskista": GenreGrooveSpec(
        genre="eskista",
        subdivision_grid="compound_6_8",
        swing_ratio=0.64,
        default_meter=(6, 8),
        role_pocket_ms={"drums": 0.0, "bass": 0.0, "keys": 4.0, "lead": 7.0, "strings": 4.0, "pad": 6.0},
        limb_pocket_ms={"kebero_bass": 0.0, "kebero_slap": 4.0, "kick": 0.0, "snare": 4.0},
        humanize_jitter_ms=3.5,
    ),
}

DEFAULT_GROOVE_SPEC = GENRE_GROOVE_SPECS["pop"]


_VALID_GRIDS = frozenset(
    {
        "straight_16",
        "straight_8",
        "swing_8",
        "swing_16",
        "compound_6_8",
        "compound_12_8",
        "rubato_free",
    }
)


def _legacy_groove_spec_lookup(key: str) -> GenreGrooveSpec:
    if key in GENRE_GROOVE_SPECS:
        return GENRE_GROOVE_SPECS[key]
    if "ethio" in key and "trad" in key:
        return GENRE_GROOVE_SPECS["ethiopian_traditional"]
    if "ethio" in key or "tezeta" in key or "tizita" in key:
        return GENRE_GROOVE_SPECS["ethio_jazz"]
    if "eskista" in key:
        return GENRE_GROOVE_SPECS["eskista"]
    if "rock" in key or "grunge" in key or "punk" in key:
        return GENRE_GROOVE_SPECS["rock"]
    if "classical" in key or "orchestr" in key:
        return GENRE_GROOVE_SPECS["cinematic"]
    return DEFAULT_GROOVE_SPEC


def _groove_spec_from_runtime_spec(
    runtime_spec: Dict[str, Any],
    fallback: GenreGrooveSpec,
) -> GenreGrooveSpec:
    rhythm = runtime_spec.get("rhythm") or {}
    raw_grid = str(rhythm.get("groove_clock_grid") or fallback.subdivision_grid)
    grid: SubdivisionGrid = (
        cast(SubdivisionGrid, raw_grid)
        if raw_grid in _VALID_GRIDS
        else fallback.subdivision_grid
    )

    swing_ratio = float(rhythm.get("swing_ratio", fallback.swing_ratio))
    swing_ratio = max(0.50, min(0.68, swing_ratio))

    meter_raw = rhythm.get("default_meter")
    if isinstance(meter_raw, (list, tuple)) and len(meter_raw) == 2:
        default_meter = (max(1, int(meter_raw[0])), max(1, int(meter_raw[1])))
    else:
        default_meter = fallback.default_meter

    gt = rhythm.get("groove_template") or {}
    role_pocket = dict(fallback.role_pocket_ms)
    for k, v in (gt.get("role_pocket_ms") or {}).items():
        role_pocket[str(k)] = float(v)
    limb_pocket = dict(fallback.limb_pocket_ms)
    for k, v in (gt.get("limb_pocket_ms") or {}).items():
        limb_pocket[str(k)] = float(v)

    humanize_ms = float(gt.get("humanize_timing_ms", fallback.humanize_jitter_ms))
    offsets_raw = gt.get("timing_offsets_ticks") or ()
    step_offsets = tuple(int(x) for x in offsets_raw)
    resolution = max(1, int(gt.get("resolution", 16)))

    return GenreGrooveSpec(
        genre=str(runtime_spec.get("id") or fallback.genre),
        subdivision_grid=grid,
        swing_ratio=swing_ratio,
        default_meter=default_meter,
        role_pocket_ms=role_pocket,
        limb_pocket_ms=limb_pocket,
        humanize_jitter_ms=max(0.0, humanize_ms),
        step_timing_offsets_ticks=step_offsets,
        groove_resolution=resolution,
    )


def get_genre_groove_spec(
    genre: Optional[str],
    *,
    runtime_spec: Optional[Dict[str, Any]] = None,
) -> GenreGrooveSpec:
    """Resolve the canonical SOT GrooveSpec, consulting GenrePack v1 first before legacy tables."""
    key = normalize_genre(str(genre or "").strip())
    fallback = _legacy_groove_spec_lookup(key)

    pack_spec = runtime_spec
    if pack_spec is None and genre:
        try:
            from .genre_pack_adapter import get_runtime_spec

            pack_spec = get_runtime_spec(genre)
        except Exception:
            pack_spec = None

    if pack_spec is not None:
        return _groove_spec_from_runtime_spec(pack_spec, fallback)

    return fallback


class MasterGrooveClock:
    """Single authoritative per-song rhythmic clock shared across every MIDI track.

    Every note's beat position is mapped through the exact same subdivision swing
    law, plus a bounded role/limb microtiming pocket (clamped to [-12, +22] ms)
    and optional deterministic human jitter.
    """

    def __init__(
        self,
        *,
        genre: str,
        bpm: float,
        time_signature: Tuple[int, int] = (4, 4),
        ticks_per_beat: int = TICKS_PER_BEAT,
        seed: int = 20260401,
        runtime_spec: Optional[Dict[str, Any]] = None,
    ) -> None:
        self.spec = get_genre_groove_spec(genre, runtime_spec=runtime_spec)
        self.bpm = max(30.0, float(bpm))
        self.time_signature = time_signature
        self.ticks_per_beat = int(ticks_per_beat)
        self._rng = random.Random(int(seed) ^ 0x517CC1B7)

        # Compute bar ticks accurately for 4/4, 3/4, 6/8, 12/8, etc.
        num, den = self.time_signature
        self.beats_per_bar = float(num) * (4.0 / float(max(1, den)))
        self.ticks_per_bar = int(round(self.beats_per_bar * self.ticks_per_beat))

        # Tempo-adaptive jazz/ethio_jazz swing: straighter at very fast BPM (>150)
        base_ratio = self.spec.swing_ratio
        if self.spec.subdivision_grid == "swing_8" and self.bpm > 140.0:
            excess = min(1.0, (self.bpm - 140.0) / 60.0)
            base_ratio = base_ratio - 0.08 * excess
        self.effective_swing_ratio = max(0.50, min(0.68, base_ratio))

    def ms_to_ticks(self, ms: float) -> int:
        beats_per_sec = self.bpm / 60.0
        return int(round((ms / 1000.0) * beats_per_sec * self.ticks_per_beat))

    def ticks_to_ms(self, ticks: int) -> float:
        beats_per_sec = self.bpm / 60.0
        return (float(ticks) / float(self.ticks_per_beat)) * (1000.0 / beats_per_sec)

    def _swing_beat_offset(self, beat_in_bar: float) -> float:
        """Compute deterministic swing shift (in beats) on the single master grid."""
        grid = self.spec.subdivision_grid
        ratio = self.effective_swing_ratio
        if ratio <= 0.501 or grid in ("straight_8", "straight_16", "rubato_free"):
            return 0.0

        if grid in ("swing_8", "compound_6_8", "compound_12_8"):
            # Swing operates strictly on 8th-note offbeats (beat fractional part near 0.5).
            # Quarter-note downbeats (0.0) remain anchored so all instruments lock on 1-2-3-4.
            frac = beat_in_bar - int(beat_in_bar)
            if abs(frac - 0.5) < 0.06:
                return ratio - 0.5  # e.g. 0.585 -> +0.085 beats, 0.65 -> +0.15 beats
            # Interpolate 16th subdivisions cleanly inside the swung 8th pair
            if abs(frac - 0.25) < 0.06:
                return (ratio - 0.5) * 0.5
            if abs(frac - 0.75) < 0.06:
                return (ratio - 0.5) * 0.5
            return 0.0

        if grid == "swing_16":
            # Swing operates strictly on odd 16th subdivisions (0.25 and 0.75 inside each beat).
            # Both downbeats (0.0) AND 8th-note upbeats (0.5) stay locked so 8ths never flam!
            half_frac = (beat_in_bar * 2.0) - int(beat_in_bar * 2.0)
            if abs(half_frac - 0.5) < 0.08:
                return (ratio - 0.5) * 0.5  # Half of beat = 8th-note pair subdivided by ratio
            return 0.0

        return 0.0

    def resolve_tick(
        self,
        bar_start_tick: int,
        beat_in_bar: float,
        *,
        role: str = "keys",
        limb: Optional[str] = None,
        jitter: bool = True,
    ) -> int:
        """Map a canonical ``(bar_start_tick, beat_in_bar)`` to its groove-locked MIDI tick."""
        swung_beat = float(beat_in_bar) + self._swing_beat_offset(float(beat_in_bar))
        base_tick = bar_start_tick + int(round(swung_beat * self.ticks_per_beat))

        if limb and limb in self.spec.limb_pocket_ms:
            pocket_ms = self.spec.limb_pocket_ms[limb]
        else:
            pocket_ms = self.spec.role_pocket_ms.get(role, 0.0)

        step_offset_ms = 0.0
        if self.spec.step_timing_offsets_ticks:
            res = max(1, int(self.spec.groove_resolution))
            step_idx = int(round((float(beat_in_bar) / max(0.25, self.beats_per_bar)) * res)) % len(
                self.spec.step_timing_offsets_ticks
            )
            step_offset_ms = self.ticks_to_ms(self.spec.step_timing_offsets_ticks[step_idx])

        jitter_ms = 0.0
        if jitter and self.spec.humanize_jitter_ms > 0.0:
            jitter_ms = self._rng.gauss(0.0, self.spec.humanize_jitter_ms * 0.45)
            jitter_ms = max(-self.spec.humanize_jitter_ms, min(self.spec.humanize_jitter_ms, jitter_ms))

        total_ms = max(MIN_POCKET_MS, min(MAX_POCKET_MS, pocket_ms + step_offset_ms + jitter_ms))
        return max(0, base_tick + self.ms_to_ticks(total_ms))

    def groove_tick_in_bar(
        self,
        bar_start_tick: int,
        rel_tick: int,
        *,
        role: str = "keys",
        limb: Optional[str] = None,
        jitter: bool = True,
    ) -> int:
        """Convenience adapter accepting a tick offset within a bar."""
        beat_in_bar = float(rel_tick) / float(self.ticks_per_beat)
        return self.resolve_tick(bar_start_tick, beat_in_bar, role=role, limb=limb, jitter=jitter)


__all__ = [
    "SubdivisionGrid",
    "MIN_POCKET_MS",
    "MAX_POCKET_MS",
    "GenreGrooveSpec",
    "GENRE_GROOVE_SPECS",
    "get_genre_groove_spec",
    "MasterGrooveClock",
]
