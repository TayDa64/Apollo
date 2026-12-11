"""17-Genre Functional Diatonic & Modal Harmony Engine (Phase B.5 — Milestone 2).

Upgrades Apollo's harmonic generation over ``HarmonicBrain`` with:
- Functional Roman-numeral syntax (Tonic -> Predominant -> Dominant -> Resolution)
- Secondary dominants (V7/ii, V7/V, V7/vi), tritone substitutions (bII7),
  passing diminished chords, and modal interchange (bVImaj7, bVII7, iv7, IV7)
- Ethiopian "Five Against Twelve" modal harmony (Tizita, Bati, Ambassel, Anchihoye)
- Section-specific harmonic contrast (Intro vamp -> Verse -> Pre-Chorus climb ->
  Chorus lift -> Bridge departure -> Outro cadence) + bar-4/8 turnarounds
- Smooth voice-leading via ``HarmonicBrain.voice_lead_progression`` with
  genre-idiomatic voicing spreads (drop-2, rootless shell, open SATB, quartal, power)
"""

from __future__ import annotations

import random
from dataclasses import dataclass, field
from typing import Any, Dict, List, Optional, Sequence, Tuple

from .intelligence.harmonic_brain import HarmonicBrain, VoicedChord, VoicingConstraints
from .utils import normalize_genre

# Semitone pitch-class spelling tables
_SHARP_NAMES = ("C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B")
_FLAT_NAMES = ("C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B")
_FLAT_KEYS = frozenset({"F", "Bb", "Eb", "Ab", "Db", "Gb", "Dm", "Gm", "Cm", "Fm", "Bbm", "Ebm"})

_KEY_TO_PC: Dict[str, int] = {
    "C": 0, "B#": 0, "C#": 1, "Db": 1, "D": 2, "D#": 3, "Eb": 3,
    "E": 4, "Fb": 4, "F": 5, "E#": 5, "F#": 6, "Gb": 6, "G": 7,
    "G#": 8, "Ab": 8, "A": 9, "A#": 10, "Bb": 10, "B": 11, "Cb": 11,
}


@dataclass(frozen=True)
class HarmonicDegree:
    """Single chord slot specified relative to the key tonic (in semitones + quality)."""

    semitone_offset: int  # 0..11 relative to tonic
    quality: str  # e.g., "m9", "maj7", "7", "m7b5", "13", "sus4", ""
    function: str = "T"  # "T" | "PD" | "D" | "SD" (secondary dom) | "MI" (modal interchange) | "TR" (tritone sub)


@dataclass(frozen=True)
class GenreHarmonyProfile:
    """SOT harmonic grammar, section templates, and voicing rules for a genre."""

    genre: str
    voicing_style: str  # "close" | "open" | "drop2" | "shell" | "quartal" | "power"
    min_voices: int
    max_voices: int
    allow_secondary_dominants: bool
    allow_tritone_sub: bool
    allow_modal_interchange: bool
    # Each template is a 4-bar harmonic cycle; sections pick distinct cycles for musical progression
    verse_templates_minor: Tuple[Tuple[HarmonicDegree, ...], ...]
    chorus_templates_minor: Tuple[Tuple[HarmonicDegree, ...], ...]
    bridge_templates_minor: Tuple[Tuple[HarmonicDegree, ...], ...]
    verse_templates_major: Tuple[Tuple[HarmonicDegree, ...], ...]
    chorus_templates_major: Tuple[Tuple[HarmonicDegree, ...], ...]
    bridge_templates_major: Tuple[Tuple[HarmonicDegree, ...], ...]
    turnaround_minor: Tuple[HarmonicDegree, HarmonicDegree] = (
        HarmonicDegree(2, "m7b5", "PD"),
        HarmonicDegree(7, "7", "D"),
    )
    turnaround_major: Tuple[HarmonicDegree, HarmonicDegree] = (
        HarmonicDegree(2, "m7", "PD"),
        HarmonicDegree(7, "7", "D"),
    )
    qenet_mode: Optional[str] = None  # For Ethiopian genres
    scale_intervals: Tuple[int, ...] = ()  # Authoritative scale/qenet intervals from GenrePack v1
    # Slice 7: Full section-distinct harmonic cycles (backward-compatible defaults)
    intro_templates_minor: Tuple[Tuple[HarmonicDegree, ...], ...] = ()
    intro_templates_major: Tuple[Tuple[HarmonicDegree, ...], ...] = ()
    pre_chorus_templates_minor: Tuple[Tuple[HarmonicDegree, ...], ...] = ()
    pre_chorus_templates_major: Tuple[Tuple[HarmonicDegree, ...], ...] = ()
    solo_templates_minor: Tuple[Tuple[HarmonicDegree, ...], ...] = ()
    solo_templates_major: Tuple[Tuple[HarmonicDegree, ...], ...] = ()
    outro_templates_minor: Tuple[Tuple[HarmonicDegree, ...], ...] = ()
    outro_templates_major: Tuple[Tuple[HarmonicDegree, ...], ...] = ()


def _D(semi: int, qual: str, fn: str = "T") -> HarmonicDegree:
    return HarmonicDegree(semi % 12, qual, fn)


# Reusable SOT progression templates
_GFUNK_V_MIN = (
    (_D(0, "m7", "T"), _D(5, "m7", "PD"), _D(7, "m7", "D"), _D(5, "m7", "PD")),
    (_D(0, "m9", "T"), _D(5, "7", "MI"), _D(0, "m9", "T"), _D(7, "7", "D")),  # Dorian i9 - IV7 vamp
)
_GFUNK_C_MIN = (
    (_D(0, "m9", "T"), _D(8, "maj7", "MI"), _D(5, "m7", "PD"), _D(7, "7", "D")),
    (_D(0, "m7", "T"), _D(10, "7", "MI"), _D(8, "maj7", "MI"), _D(7, "7", "D")),
)
_GFUNK_B_MIN = (
    (_D(5, "m9", "PD"), _D(10, "7", "SD"), _D(3, "maj7", "T"), _D(7, "7", "D")),
)

_BOOMBAP_V_MIN = (
    (_D(0, "m9", "T"), _D(5, "m7", "PD"), _D(10, "7", "MI"), _D(3, "maj9", "T")),
    (_D(0, "m9", "T"), _D(8, "maj7", "MI"), _D(2, "m7b5", "PD"), _D(7, "7", "D")),
)
_BOOMBAP_C_MIN = (
    (_D(5, "m9", "PD"), _D(7, "7", "D"), _D(0, "m9", "T"), _D(9, "7", "SD")),  # V7/ii secondary dom
    (_D(8, "maj7", "MI"), _D(7, "7", "D"), _D(0, "m9", "T"), _D(5, "7", "MI")),
)
_BOOMBAP_B_MIN = (
    (_D(3, "maj9", "T"), _D(2, "m7b5", "PD"), _D(7, "7", "D"), _D(1, "7", "TR")),  # tritone sub bII7
)

_ETHIO_V_MIN = (
    # "Five against twelve": modal Tizita/Bati minor bed with floating 6/9 & sus colors
    (_D(0, "m7", "T"), _D(5, "m7", "PD"), _D(7, "sus4", "D"), _D(0, "m7", "T")),
    (_D(0, "m9", "T"), _D(8, "maj7", "MI"), _D(5, "m7", "PD"), _D(7, "7", "D")),
)
_ETHIO_C_MIN = (
    (_D(5, "m7", "PD"), _D(0, "m9", "T"), _D(8, "maj7", "MI"), _D(7, "7", "D")),
    (_D(0, "m7", "T"), _D(10, "7", "MI"), _D(8, "maj7", "MI"), _D(7, "sus4", "D")),
)
_ETHIO_B_MIN = (
    (_D(8, "maj7", "MI"), _D(5, "m7", "PD"), _D(2, "m7b5", "PD"), _D(7, "7", "D")),
)

_TRAPSOUL_V_MIN = (
    (_D(0, "m9", "T"), _D(8, "maj7", "MI"), _D(5, "m9", "PD"), _D(7, "m7", "D")),
    (_D(0, "m9", "T"), _D(10, "sus4", "MI"), _D(8, "maj9", "MI"), _D(7, "7", "D")),
)
_TRAPSOUL_C_MIN = (
    (_D(8, "maj9", "MI"), _D(10, "7", "MI"), _D(0, "m9", "T"), _D(5, "m9", "PD")),
    (_D(0, "m9", "T"), _D(3, "maj9", "T"), _D(8, "maj7", "MI"), _D(7, "7", "D")),
)
_TRAPSOUL_B_MIN = (
    (_D(5, "m9", "PD"), _D(3, "maj7", "T"), _D(2, "m7b5", "PD"), _D(7, "7", "D")),
)

_HOUSE_V_MIN = (
    (_D(0, "m9", "T"), _D(10, "m7", "MI"), _D(8, "maj7", "MI"), _D(7, "m7", "D")),
    (_D(0, "m9", "T"), _D(5, "m9", "PD"), _D(8, "maj9", "MI"), _D(10, "7", "MI")),
)
_HOUSE_C_MIN = (
    (_D(8, "maj9", "MI"), _D(10, "sus4", "MI"), _D(0, "m9", "T"), _D(5, "m9", "PD")),
    (_D(0, "m9", "T"), _D(3, "maj9", "T"), _D(5, "m9", "PD"), _D(7, "sus4", "D")),
)
_HOUSE_B_MIN = (
    (_D(5, "m9", "PD"), _D(8, "maj9", "MI"), _D(10, "9", "MI"), _D(7, "7", "D")),
)

_JAZZ_V_MIN = (
    (_D(0, "m9", "T"), _D(2, "m7b5", "PD"), _D(7, "7", "D"), _D(0, "m9", "T")),
    (_D(0, "m9", "T"), _D(5, "m9", "PD"), _D(10, "7", "SD"), _D(3, "maj9", "T")),
)
_JAZZ_C_MIN = (
    (_D(2, "m7b5", "PD"), _D(7, "7", "D"), _D(0, "m9", "T"), _D(9, "7", "SD")),
    (_D(5, "m9", "PD"), _D(10, "9", "SD"), _D(3, "maj9", "T"), _D(1, "7", "TR")),
)
_JAZZ_B_MIN = (
    (_D(3, "maj9", "T"), _D(9, "m7", "T"), _D(2, "m7", "PD"), _D(7, "13", "D")),
)

_JAZZ_V_MAJ = (
    (_D(2, "m9", "PD"), _D(7, "13", "D"), _D(0, "maj9", "T"), _D(9, "7", "SD")),
    (_D(0, "maj9", "T"), _D(9, "m9", "T"), _D(2, "m9", "PD"), _D(7, "13", "D")),
)
_JAZZ_C_MAJ = (
    (_D(5, "maj9", "PD"), _D(4, "m7", "T"), _D(2, "m9", "PD"), _D(1, "7", "TR")),
)
_JAZZ_B_MAJ = (
    (_D(5, "maj9", "PD"), _D(5, "m9", "MI"), _D(4, "m7", "T"), _D(9, "7", "SD")),
)

_NEOSOUL_V_MAJ = (
    (_D(2, "m9", "PD"), _D(7, "13", "D"), _D(0, "maj9", "T"), _D(9, "7", "SD")),
    (_D(0, "maj9", "T"), _D(5, "m9", "MI"), _D(10, "9", "MI"), _D(0, "maj9", "T")),  # backdoor bVII9 -> Imaj9
)
_NEOSOUL_C_MAJ = (
    (_D(5, "maj9", "PD"), _D(4, "7", "SD"), _D(9, "m9", "T"), _D(2, "9", "SD")),
)

_POP_V_MAJ = (
    (_D(0, "", "T"), _D(7, "", "D"), _D(9, "m", "T"), _D(5, "", "PD")),
    (_D(9, "m", "T"), _D(5, "", "PD"), _D(0, "", "T"), _D(7, "", "D")),
)
_POP_C_MAJ = (
    (_D(5, "maj7", "PD"), _D(7, "", "D"), _D(9, "m7", "T"), _D(0, "", "T")),
)
_POP_V_MIN = (
    (_D(0, "m", "T"), _D(8, "", "MI"), _D(3, "", "T"), _D(10, "", "MI")),
)
_POP_C_MIN = (
    (_D(8, "maj7", "MI"), _D(10, "", "MI"), _D(0, "m7", "T"), _D(7, "m", "D")),
)

_ROCK_V_MIN = (
    (_D(0, "m", "T"), _D(10, "", "MI"), _D(8, "", "MI"), _D(10, "", "MI")),
    (_D(0, "m", "T"), _D(5, "m", "PD"), _D(8, "", "MI"), _D(7, "", "D")),
)
_ROCK_C_MIN = (
    (_D(8, "", "MI"), _D(10, "", "MI"), _D(0, "m", "T"), _D(5, "", "MI")),
)
_ROCK_V_MAJ = (
    (_D(0, "", "T"), _D(10, "", "MI"), _D(5, "", "PD"), _D(0, "", "T")),
)

_DARK_TRAP_MIN = (
    (_D(0, "m", "T"), _D(8, "maj7", "MI"), _D(0, "m", "T"), _D(7, "7", "D")),
    (_D(0, "m", "T"), _D(1, "maj7", "MI"), _D(8, "maj7", "MI"), _D(7, "7", "D")),  # Phrygian bII
)

_CINEMATIC_V_MIN = (
    (_D(0, "m", "T"), _D(8, "maj7", "MI"), _D(3, "", "T"), _D(10, "sus4", "MI")),
    (_D(0, "m", "T"), _D(4, "maj7", "MI"), _D(8, "maj7", "MI"), _D(7, "sus4", "D")),  # chromatic mediants
)
_CINEMATIC_C_MIN = (
    (_D(8, "maj7", "MI"), _D(10, "", "MI"), _D(0, "m9", "T"), _D(7, "7", "D")),
)

_AMBIENT_V_MIN = (
    (_D(0, "m9", "T"), _D(5, "sus2", "PD"), _D(8, "maj9", "MI"), _D(10, "sus2", "MI")),
)
_AMBIENT_V_MAJ = (
    (_D(0, "maj9", "T"), _D(2, "sus2", "PD"), _D(5, "maj9", "PD"), _D(7, "sus4", "D")),
)


def _mk_profile(
    genre: str,
    *,
    voicing_style: str = "drop2",
    min_voices: int = 3,
    max_voices: int = 4,
    sec_dom: bool = True,
    tritone: bool = False,
    modal: bool = True,
    v_min: Tuple[Tuple[HarmonicDegree, ...], ...] = _TRAPSOUL_V_MIN,
    c_min: Tuple[Tuple[HarmonicDegree, ...], ...] = _TRAPSOUL_C_MIN,
    b_min: Tuple[Tuple[HarmonicDegree, ...], ...] = _TRAPSOUL_B_MIN,
    v_maj: Tuple[Tuple[HarmonicDegree, ...], ...] = _JAZZ_V_MAJ,
    c_maj: Tuple[Tuple[HarmonicDegree, ...], ...] = _JAZZ_C_MAJ,
    b_maj: Tuple[Tuple[HarmonicDegree, ...], ...] = _JAZZ_B_MAJ,
    qenet: Optional[str] = None,
) -> GenreHarmonyProfile:
    return GenreHarmonyProfile(
        genre=genre,
        voicing_style=voicing_style,
        min_voices=min_voices,
        max_voices=max_voices,
        allow_secondary_dominants=sec_dom,
        allow_tritone_sub=tritone,
        allow_modal_interchange=modal,
        verse_templates_minor=v_min,
        chorus_templates_minor=c_min,
        bridge_templates_minor=b_min,
        verse_templates_major=v_maj,
        chorus_templates_major=c_maj,
        bridge_templates_major=b_maj,
        qenet_mode=qenet,
    )


GENRE_HARMONY_PROFILES: Dict[str, GenreHarmonyProfile] = {
    "funk": _mk_profile("funk", voicing_style="shell", v_min=_GFUNK_V_MIN, c_min=_GFUNK_C_MIN, b_min=_GFUNK_B_MIN, v_maj=_NEOSOUL_V_MAJ, c_maj=_NEOSOUL_C_MAJ, tritone=False),
    "g_funk": _mk_profile("g_funk", voicing_style="shell", v_min=_GFUNK_V_MIN, c_min=_GFUNK_C_MIN, b_min=_GFUNK_B_MIN, tritone=True),
    "boom_bap": _mk_profile("boom_bap", voicing_style="drop2", v_min=_BOOMBAP_V_MIN, c_min=_BOOMBAP_C_MIN, b_min=_BOOMBAP_B_MIN, tritone=True),
    "ethio_jazz": _mk_profile("ethio_jazz", voicing_style="shell", v_min=_ETHIO_V_MIN, c_min=_ETHIO_C_MIN, b_min=_ETHIO_B_MIN, sec_dom=False, qenet="tizita"),
    "trap_soul": _mk_profile("trap_soul", voicing_style="open", v_min=_TRAPSOUL_V_MIN, c_min=_TRAPSOUL_C_MIN, b_min=_TRAPSOUL_B_MIN),
    "house": _mk_profile("house", voicing_style="close", v_min=_HOUSE_V_MIN, c_min=_HOUSE_C_MIN, b_min=_HOUSE_B_MIN),
    "trap": _mk_profile("trap", voicing_style="close", min_voices=3, max_voices=3, sec_dom=False, v_min=_DARK_TRAP_MIN, c_min=_DARK_TRAP_MIN, b_min=_TRAPSOUL_B_MIN),
    "drill": _mk_profile("drill", voicing_style="close", min_voices=3, max_voices=3, sec_dom=False, v_min=_DARK_TRAP_MIN, c_min=_DARK_TRAP_MIN, b_min=_TRAPSOUL_B_MIN),
    "lofi": _mk_profile("lofi", voicing_style="drop2", v_min=_BOOMBAP_V_MIN, c_min=_BOOMBAP_C_MIN, b_min=_BOOMBAP_B_MIN, v_maj=_NEOSOUL_V_MAJ, c_maj=_NEOSOUL_C_MAJ, tritone=True),
    "rnb": _mk_profile("rnb", voicing_style="drop2", v_min=_TRAPSOUL_V_MIN, c_min=_TRAPSOUL_C_MIN, b_min=_TRAPSOUL_B_MIN, v_maj=_NEOSOUL_V_MAJ, c_maj=_NEOSOUL_C_MAJ, tritone=True),
    "neo_soul": _mk_profile("neo_soul", voicing_style="drop2", max_voices=5, v_min=_JAZZ_V_MIN, c_min=_JAZZ_C_MIN, b_min=_JAZZ_B_MIN, v_maj=_NEOSOUL_V_MAJ, c_maj=_NEOSOUL_C_MAJ, tritone=True),
    "jazz": _mk_profile("jazz", voicing_style="drop2", v_min=_JAZZ_V_MIN, c_min=_JAZZ_C_MIN, b_min=_JAZZ_B_MIN, v_maj=_JAZZ_V_MAJ, c_maj=_JAZZ_C_MAJ, b_maj=_JAZZ_B_MAJ, tritone=True),
    "rock": _mk_profile("rock", voicing_style="close", min_voices=3, max_voices=3, sec_dom=False, v_min=_ROCK_V_MIN, c_min=_ROCK_C_MIN, b_min=_POP_C_MIN, v_maj=_ROCK_V_MAJ, c_maj=_POP_C_MAJ),
    "pop": _mk_profile("pop", voicing_style="close", min_voices=3, max_voices=4, v_min=_POP_V_MIN, c_min=_POP_C_MIN, b_min=_TRAPSOUL_B_MIN, v_maj=_POP_V_MAJ, c_maj=_POP_C_MAJ),
    "ambient": _mk_profile("ambient", voicing_style="open", min_voices=3, max_voices=4, sec_dom=False, v_min=_AMBIENT_V_MIN, c_min=_AMBIENT_V_MIN, b_min=_AMBIENT_V_MIN, v_maj=_AMBIENT_V_MAJ, c_maj=_AMBIENT_V_MAJ),
    "cinematic": _mk_profile("cinematic", voicing_style="open", min_voices=4, max_voices=4, v_min=_CINEMATIC_V_MIN, c_min=_CINEMATIC_C_MIN, b_min=_TRAPSOUL_B_MIN),
    "ethiopian_traditional": _mk_profile("ethiopian_traditional", voicing_style="shell", min_voices=2, max_voices=3, sec_dom=False, v_min=_ETHIO_V_MIN, c_min=_ETHIO_V_MIN, b_min=_ETHIO_B_MIN, qenet="tizita"),
    "eskista": _mk_profile("eskista", voicing_style="shell", min_voices=2, max_voices=3, sec_dom=False, v_min=_ETHIO_V_MIN, c_min=_ETHIO_C_MIN, b_min=_ETHIO_B_MIN, qenet="bati"),
}


_VOICING_STYLE_MAP: Dict[str, str] = {
    "close": "close",
    "open": "open",
    "drop2": "drop2",
    "rootless_shell": "shell",
    "shell": "shell",
    "quartal": "quartal",
    "power": "power",
    "dyad_sparse": "close",
    "modal_pad": "open",
}


def _legacy_harmony_profile_lookup(key: str) -> GenreHarmonyProfile:
    if key in GENRE_HARMONY_PROFILES:
        return GENRE_HARMONY_PROFILES[key]
    if "funk" in key and "g_funk" not in key and "gfunk" not in key:
        return GENRE_HARMONY_PROFILES["funk"]
    if "ethio" in key and "trad" in key:
        return GENRE_HARMONY_PROFILES["ethiopian_traditional"]
    if "ethio" in key or "tezeta" in key or "tizita" in key:
        return GENRE_HARMONY_PROFILES["ethio_jazz"]
    if "eskista" in key:
        return GENRE_HARMONY_PROFILES["eskista"]
    if "rock" in key or "grunge" in key or "punk" in key:
        return GENRE_HARMONY_PROFILES["rock"]
    if "classical" in key or "orchestr" in key:
        return GENRE_HARMONY_PROFILES["cinematic"]
    return GENRE_HARMONY_PROFILES["pop"]


def _parse_pack_cycles(
    raw_cycles: Sequence[Sequence[str]],
) -> Tuple[Tuple[HarmonicDegree, ...], ...]:
    from .genre_pack_adapter import parse_roman_numeral_symbol

    parsed_cycles: List[Tuple[HarmonicDegree, ...]] = []
    for cycle in raw_cycles:
        degs: List[HarmonicDegree] = []
        for tok in cycle:
            res = parse_roman_numeral_symbol(tok)
            if res is not None:
                semi, qual, fn = res
                degs.append(HarmonicDegree(semi, qual, fn))
        if degs:
            parsed_cycles.append(tuple(degs))
    return tuple(parsed_cycles)


def _is_major_cycle(cycle: Tuple[HarmonicDegree, ...]) -> bool:
    for deg in cycle:
        if deg.semitone_offset == 0:
            return not deg.quality.startswith("m") and not deg.quality.startswith("dim")
    # Infer major vs minor for non-tonic progressions (e.g. Pre-Chorus IV-V-vi-V vs bVI-bVII-iv-V)
    has_minor_markers = any(
        deg.semitone_offset in (3, 8)
        or (deg.semitone_offset == 5 and deg.quality.startswith("m"))
        or (deg.semitone_offset == 2 and deg.quality == "m7b5")
        for deg in cycle
    )
    if has_minor_markers:
        return False
    has_major_markers = any(
        (deg.semitone_offset == 9 and deg.quality.startswith("m"))
        or (deg.semitone_offset == 4 and deg.quality.startswith("m"))
        or (deg.semitone_offset == 5 and not deg.quality.startswith("m"))
        or (deg.semitone_offset == 2 and deg.quality.startswith("m"))
        for deg in cycle
    )
    return has_major_markers


def _harmony_profile_from_runtime_spec(
    runtime_spec: Dict[str, Any],
    fallback: GenreHarmonyProfile,
) -> GenreHarmonyProfile:
    from .genre_pack_adapter import get_pack_scale_intervals, parse_roman_numeral_symbol

    harmony = runtime_spec.get("harmony") or {}
    voicing = harmony.get("voicing") or {}
    raw_style = str(voicing.get("style") or fallback.voicing_style).strip().lower()
    voicing_style = _VOICING_STYLE_MAP.get(raw_style, fallback.voicing_style)

    voices_range = voicing.get("voices_range")
    if isinstance(voices_range, (list, tuple)) and len(voices_range) == 2:
        min_voices = max(1, int(voices_range[0]))
        max_voices = max(min_voices, int(voices_range[1]))
    else:
        min_voices = fallback.min_voices
        max_voices = fallback.max_voices

    allow_sec_dom = bool(voicing.get("allow_secondary_dominants", fallback.allow_secondary_dominants))
    allow_tritone = bool(voicing.get("allow_tritone_sub", fallback.allow_tritone_sub))
    allow_modal = bool(voicing.get("allow_modal_interchange", fallback.allow_modal_interchange))

    cycles = harmony.get("section_cycles") or {}
    prim_mode = str(harmony.get("score_plan_mode_fallback") or "minor").strip().lower()
    pack_prefers_major = prim_mode in ("major", "lydian", "mixolydian")

    def _split_section(
        sec_key: str,
        fb_min: Tuple[Tuple[HarmonicDegree, ...], ...],
        fb_maj: Tuple[Tuple[HarmonicDegree, ...], ...],
    ) -> Tuple[Tuple[Tuple[HarmonicDegree, ...], ...], Tuple[Tuple[HarmonicDegree, ...], ...]]:
        parsed = _parse_pack_cycles(cycles.get(sec_key) or [])
        if not parsed:
            return fb_min, fb_maj
        maj_c = tuple(c for c in parsed if _is_major_cycle(c))
        min_c = tuple(c for c in parsed if not _is_major_cycle(c))
        if not min_c and not pack_prefers_major:
            min_c = parsed
        if not maj_c and pack_prefers_major:
            maj_c = parsed
        return (min_c or fb_min), (maj_c or fb_maj)

    v_min, v_maj = _split_section("verse", fallback.verse_templates_minor, fallback.verse_templates_major)
    c_min, c_maj = _split_section("chorus", fallback.chorus_templates_minor, fallback.chorus_templates_major)
    b_min, b_maj = _split_section("bridge", fallback.bridge_templates_minor, fallback.bridge_templates_major)
    i_min, i_maj = _split_section("intro", fallback.intro_templates_minor, fallback.intro_templates_major)
    pc_min, pc_maj = _split_section("pre_chorus", fallback.pre_chorus_templates_minor, fallback.pre_chorus_templates_major)
    s_min, s_maj = _split_section("solo", fallback.solo_templates_minor, fallback.solo_templates_major)
    o_min, o_maj = _split_section("outro", fallback.outro_templates_minor, fallback.outro_templates_major)

    turn_min = fallback.turnaround_minor
    turn_maj = fallback.turnaround_major
    raw_turns = harmony.get("cadence_turnarounds") or []
    for raw_t in raw_turns:
        parsed_t = [parse_roman_numeral_symbol(tok) for tok in raw_t]
        degs = [HarmonicDegree(r[0], r[1], r[2]) for r in parsed_t if r is not None]
        if len(degs) >= 2:
            pair = (degs[-3], degs[-2]) if (len(degs) >= 3 and degs[-1].semitone_offset == 0) else (degs[0], degs[1])
            if pack_prefers_major:
                turn_maj = pair
            else:
                turn_min = pair
            break

    qenet_mode = harmony.get("qenet_mode") or fallback.qenet_mode
    scale_ivs = get_pack_scale_intervals(
        str(runtime_spec.get("id") or fallback.genre),
        runtime_spec=runtime_spec,
    ) or ()
    if qenet_mode:
        from .ethiopian_sot import QENET_INTERVALS

        if str(qenet_mode).lower() in QENET_INTERVALS:
            scale_ivs = QENET_INTERVALS[str(qenet_mode).lower()]

    return GenreHarmonyProfile(
        genre=str(runtime_spec.get("id") or fallback.genre),
        voicing_style=voicing_style,
        min_voices=min_voices,
        max_voices=max_voices,
        allow_secondary_dominants=allow_sec_dom,
        allow_tritone_sub=allow_tritone,
        allow_modal_interchange=allow_modal,
        verse_templates_minor=v_min,
        chorus_templates_minor=c_min,
        bridge_templates_minor=b_min,
        verse_templates_major=v_maj,
        chorus_templates_major=c_maj,
        bridge_templates_major=b_maj,
        turnaround_minor=turn_min,
        turnaround_major=turn_maj,
        qenet_mode=str(qenet_mode) if qenet_mode else None,
        scale_intervals=tuple(scale_ivs),
        intro_templates_minor=i_min,
        intro_templates_major=i_maj,
        pre_chorus_templates_minor=pc_min,
        pre_chorus_templates_major=pc_maj,
        solo_templates_minor=s_min,
        solo_templates_major=s_maj,
        outro_templates_minor=o_min,
        outro_templates_major=o_maj,
    )


def get_genre_harmony_profile(
    genre: Optional[str],
    *,
    runtime_spec: Optional[Dict[str, Any]] = None,
) -> GenreHarmonyProfile:
    """Resolve SOT harmony profile, consulting GenrePack v1 first before legacy dicts."""
    key = normalize_genre(str(genre or "").strip())
    fallback = _legacy_harmony_profile_lookup(key)

    pack_spec = runtime_spec
    if pack_spec is None and genre:
        try:
            from .genre_pack_adapter import get_runtime_spec

            pack_spec = get_runtime_spec(genre)
        except Exception:
            pack_spec = None

    if pack_spec is not None:
        return _harmony_profile_from_runtime_spec(pack_spec, fallback)

    return fallback


def get_genre_scale_intervals(
    genre: Optional[str],
    mode: Optional[str] = None,
    *,
    runtime_spec: Optional[Dict[str, Any]] = None,
) -> Tuple[int, ...]:
    """Return authoritative scale/qenet semitone intervals for *genre* (matching ``ethiopian_sot``)."""
    try:
        from .genre_pack_adapter import get_pack_scale_intervals

        ivs = get_pack_scale_intervals(genre, mode=mode, runtime_spec=runtime_spec)
        if ivs:
            return ivs
    except Exception:
        pass

    profile = get_genre_harmony_profile(genre, runtime_spec=runtime_spec)
    if profile.qenet_mode:
        from .ethiopian_sot import QENET_INTERVALS

        if profile.qenet_mode.lower() in QENET_INTERVALS:
            return QENET_INTERVALS[profile.qenet_mode.lower()]
    if profile.scale_intervals:
        return profile.scale_intervals

    mode_map: Dict[str, Tuple[int, ...]] = {
        "major": (0, 2, 4, 5, 7, 9, 11),
        "minor": (0, 2, 3, 5, 7, 8, 10),
        "dorian": (0, 2, 3, 5, 7, 9, 10),
        "phrygian": (0, 1, 3, 5, 7, 8, 10),
        "lydian": (0, 2, 4, 6, 7, 9, 11),
        "mixolydian": (0, 2, 4, 5, 7, 9, 10),
        "locrian": (0, 1, 3, 5, 6, 8, 10),
    }
    return mode_map.get(str(mode or "minor").strip().lower(), (0, 2, 3, 5, 7, 8, 10))


def _degree_to_symbol(deg: HarmonicDegree, tonic_pc: int, use_flats: bool) -> str:
    pc = (tonic_pc + deg.semitone_offset) % 12
    names = _FLAT_NAMES if use_flats else _SHARP_NAMES
    return f"{names[pc]}{deg.quality}"


def generate_section_chord_map(
    *,
    genre: str,
    key: str,
    mode: str,
    sections: Sequence[Tuple[str, int]],  # [(section_type_str, bars), ...]
    existing_chord_map: Optional[Dict[int, str]] = None,
    seed: int = 20260401,
    runtime_spec: Optional[Dict[str, Any]] = None,
) -> Dict[int, str]:
    """Produce a bar-indexed (1-based) functional chord progression across all sections.

    - Preserves explicit multi-chord user/model ``existing_chord_map`` entries when
      they cover the song with genuine harmonic movement (>= 2 distinct chords).
    - Automatically synthesizes rich, section-contrasted diatonic/modal progressions
      (with secondary dominants, modal interchange, and bar-4/8 turnarounds) when
      ``existing_chord_map`` is empty, partial, or collapses to a single static chord.
    """
    profile = get_genre_harmony_profile(genre, runtime_spec=runtime_spec)
    rng = random.Random(int(seed) ^ 0x9E3779B9)

    key_clean = key.strip()
    tonic_pc = _KEY_TO_PC.get(key_clean, _KEY_TO_PC.get(key_clean[:1].upper(), 0))
    is_major = mode.strip().lower() in ("major", "lydian", "mixolydian")
    use_flats = (key_clean in _FLAT_KEYS) or (f"{key_clean}m" in _FLAT_KEYS and not is_major) or ("b" in key_clean)

    total_bars = sum(max(1, int(bars)) for _, bars in sections)
    clean_existing: Dict[int, str] = {}
    for b_raw, sym_raw in (existing_chord_map or {}).items():
        sym_clean = str(sym_raw).strip()
        if sym_clean:
            try:
                clean_existing[max(1, int(b_raw))] = sym_clean
            except (TypeError, ValueError):
                continue
    unique_existing = set(clean_existing.values())

    # Preserve explicit user/plan chord maps whenever >= 2 distinct bar-anchored
    # chords exist (including sparse anchors like bars 1/5/9/13 in a 16-bar piece)
    # by holding each anchor chord until the next anchor bar.
    if len(unique_existing) >= 2 and len(clean_existing) >= 2:
        sorted_bars = sorted(clean_existing.keys())
        filled: Dict[int, str] = {}
        last_sym = clean_existing[sorted_bars[0]]
        for b in range(1, total_bars + 1):
            if b in clean_existing:
                last_sym = clean_existing[b]
            filled[b] = last_sym
        return filled

    v_pool = profile.verse_templates_major if is_major else profile.verse_templates_minor
    c_pool = profile.chorus_templates_major if is_major else profile.chorus_templates_minor
    b_pool = profile.bridge_templates_major if is_major else profile.bridge_templates_minor
    i_pool = profile.intro_templates_major if is_major else profile.intro_templates_minor
    pc_pool = profile.pre_chorus_templates_major if is_major else profile.pre_chorus_templates_minor
    s_pool = profile.solo_templates_major if is_major else profile.solo_templates_minor
    o_pool = profile.outro_templates_major if is_major else profile.outro_templates_minor
    turnaround = profile.turnaround_major if is_major else profile.turnaround_minor

    def _pick_distinct(
        pool: Sequence[Tuple[HarmonicDegree, ...]],
        avoid: Sequence[Tuple[HarmonicDegree, ...]],
        default_cycle: Sequence[HarmonicDegree],
    ) -> List[HarmonicDegree]:
        avoid_set = {tuple(a) for a in avoid if a}
        if pool:
            distinct = [c for c in pool if tuple(c) not in avoid_set]
            chosen = rng.choice(distinct) if distinct else rng.choice(pool)
            return list(chosen)
        return list(default_cycle)

    verse_tpl: List[HarmonicDegree] = list(rng.choice(v_pool))
    chorus_tpl: List[HarmonicDegree] = _pick_distinct(c_pool, [tuple(verse_tpl)], verse_tpl)
    if tuple(chorus_tpl) == tuple(verse_tpl) and len(chorus_tpl) >= 2:
        # Rotate/lift chorus harmony so Chorus NEVER clones Verse verbatim
        chorus_tpl = [chorus_tpl[-1], *chorus_tpl[:-1]]

    bridge_tpl: List[HarmonicDegree] = _pick_distinct(
        b_pool, [tuple(verse_tpl), tuple(chorus_tpl)], chorus_tpl
    )
    if tuple(bridge_tpl) in (tuple(verse_tpl), tuple(chorus_tpl)):
        bridge_tpl = (
            [_D(9, "m7", "T"), _D(5, "maj7", "PD"), _D(2, "m7", "PD"), _D(7, "7", "D")]
            if is_major
            else [_D(5, "m7", "PD"), _D(8, "maj7", "MI"), _D(3, "maj7", "T"), _D(7, "7", "D")]
        )

    default_intro = [verse_tpl[0], verse_tpl[0], verse_tpl[1] if len(verse_tpl) > 1 else verse_tpl[0], verse_tpl[0]]
    default_pre_chorus = (
        [_D(5, "", "PD"), _D(7, "", "D"), _D(9, "m", "T"), _D(7, "7", "D")]
        if is_major
        else [_D(8, "maj7", "MI"), _D(5, "m7", "PD"), _D(10, "7", "MI"), _D(7, "7", "D")]
    )
    default_solo = (
        [_D(0, "", "T"), _D(10, "", "MI"), _D(5, "", "PD"), _D(7, "7", "D")]
        if is_major
        else [_D(0, "m7", "T"), _D(5, "7", "MI"), _D(10, "7", "MI"), _D(7, "7", "D")]
    )
    default_outro = (
        [_D(5, "", "PD"), _D(7, "", "D"), verse_tpl[0], verse_tpl[0]]
        if is_major
        else [_D(8, "maj7", "MI"), _D(7, "7", "D"), verse_tpl[0], verse_tpl[0]]
    )

    intro_tpl = _pick_distinct(i_pool, [], default_intro)
    pre_chorus_tpl = _pick_distinct(
        pc_pool, [tuple(verse_tpl), tuple(chorus_tpl), tuple(bridge_tpl)], default_pre_chorus
    )
    solo_tpl = _pick_distinct(
        s_pool, [tuple(bridge_tpl)], default_solo
    )
    outro_tpl = _pick_distinct(o_pool, [], default_outro)

    out: Dict[int, str] = {}
    bar_idx = 1
    for sec_type_raw, bars in sections:
        sec_type = str(sec_type_raw or "verse").strip().lower()
        n_bars = max(1, int(bars))

        tpl: List[HarmonicDegree]
        if sec_type == "intro":
            tpl = intro_tpl
        elif sec_type == "outro":
            tpl = outro_tpl
        elif sec_type in ("chorus", "drop"):
            tpl = chorus_tpl
        elif sec_type in ("pre_chorus", "buildup"):
            tpl = pre_chorus_tpl
        elif sec_type in ("bridge", "breakdown"):
            tpl = bridge_tpl
        elif sec_type in ("solo", "variation"):
            tpl = solo_tpl
        else:
            tpl = verse_tpl

        for b_off in range(n_bars):
            deg = tpl[b_off % len(tpl)]
            # Apply functional turnaround on 8+ bar section endings without clobbering 4-bar pack cycles
            if sec_type not in ("intro", "outro") and n_bars >= 8 and b_off == n_bars - 2 and profile.allow_secondary_dominants:
                deg = turnaround[0]
            elif sec_type not in ("intro", "outro") and n_bars >= 8 and b_off == n_bars - 1:
                if profile.allow_tritone_sub and sec_type in ("bridge", "pre_chorus") and rng.random() < 0.45:
                    deg = _D(1, "7", "TR")  # bII7 tritone sub into next section's tonic
                else:
                    deg = turnaround[1]
            elif sec_type == "outro" and b_off == n_bars - 1:
                # Resolve home on final bar of outro
                deg = verse_tpl[0]

            out[bar_idx] = _degree_to_symbol(deg, tonic_pc, use_flats)
            bar_idx += 1

    return out


def voice_lead_chord_sequence(
    chord_symbols: Sequence[str],
    *,
    key: str,
    genre: str,
    octave: int = 3,
    max_polyphony: Optional[int] = None,
    runtime_spec: Optional[Dict[str, Any]] = None,
) -> List[List[int]]:
    """Voice-lead a sequence of chord symbols smoothly via ``HarmonicBrain``."""
    profile = get_genre_harmony_profile(genre, runtime_spec=runtime_spec)
    max_v = min(profile.max_voices, max_polyphony) if max_polyphony else profile.max_voices
    min_v = min(profile.min_voices, max_v)
    low_midi = max(45, (octave + 1) * 12 - 3)
    high_midi = min(84, low_midi + 22)

    # Power-chord voicing fast-path (rock/punk/grunge): clean root + fifth (+ optional octave)
    if profile.voicing_style == "power" or all(str(s).strip().endswith("5") for s in chord_symbols if s):
        from .score_plan_binder import parse_chord_symbol

        power_out: List[List[int]] = []
        base_oct = max(3, octave)
        for sym in chord_symbols:
            ch = parse_chord_symbol(sym, fallback_key=key)
            root = max(40, min(64, (base_oct + 1) * 12 + ch.root_pc))
            notes = [root, min(76, root + 7)]
            if max_v >= 3:
                notes.append(min(84, root + 12))
            power_out.append(notes[: max(1, max_v)])
        return power_out

    style_map = {
        "drop2": "drop2",
        "open": "open",
        "close": "close",
        "shell": "close",
        "quartal": "open",
        "power": "close",
    }
    constraints = VoicingConstraints(
        min_pitch=low_midi,
        max_pitch=high_midi,
        max_voice_movement=7,
        prefer_common_tones=True,
        avoid_parallel_fifths=True,
        voicing_style=style_map.get(profile.voicing_style, "close"),
    )

    brain = HarmonicBrain()
    try:
        voiced: List[VoicedChord] = brain.voice_lead_progression(
            list(chord_symbols),
            key=key,
            constraints=constraints,
        )
        result: List[List[int]] = []
        for vc in voiced:
            pitches = sorted(set(max(40, min(84, int(p))) for p in vc.midi_notes))
            if len(pitches) < min_v and pitches:
                # Gently add an octave doubling to meet pack voicing density (e.g. 4-5v drop2)
                doubled = pitches[0] + 12
                if doubled <= 84 and doubled not in pitches:
                    pitches = sorted([*pitches, doubled])
            result.append(pitches[: max(1, max_v)])
        if len(result) == len(chord_symbols) and all(result):
            return result
    except Exception:
        pass

    # Fallback: minimal-distance voice leading using score_plan_binder.parse_chord_symbol
    from .score_plan_binder import parse_chord_symbol, voice_chord

    fallback: List[List[int]] = []
    prev: Optional[List[int]] = None
    for sym in chord_symbols:
        ch = parse_chord_symbol(sym, fallback_key=key)
        v = voice_chord(ch, octave=octave, max_voices=max(1, max_v), prev_voicing=prev)
        fallback.append(v)
        prev = v
    return fallback


__all__ = [
    "HarmonicDegree",
    "GenreHarmonyProfile",
    "GENRE_HARMONY_PROFILES",
    "get_genre_harmony_profile",
    "get_genre_scale_intervals",
    "generate_section_chord_map",
    "voice_lead_chord_sequence",
]
