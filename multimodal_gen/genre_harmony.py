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
from typing import Dict, List, Optional, Sequence, Tuple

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


def get_genre_harmony_profile(genre: Optional[str]) -> GenreHarmonyProfile:
    key = normalize_genre(str(genre or "").strip())
    if key in GENRE_HARMONY_PROFILES:
        return GENRE_HARMONY_PROFILES[key]
    if "ethio" in key and "trad" in key:
        return GENRE_HARMONY_PROFILES["ethiopian_traditional"]
    if "ethio" in key:
        return GENRE_HARMONY_PROFILES["ethio_jazz"]
    if "eskista" in key:
        return GENRE_HARMONY_PROFILES["eskista"]
    if "rock" in key:
        return GENRE_HARMONY_PROFILES["rock"]
    if "classical" in key or "orchestr" in key:
        return GENRE_HARMONY_PROFILES["cinematic"]
    return GENRE_HARMONY_PROFILES["pop"]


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
) -> Dict[int, str]:
    """Produce a bar-indexed (1-based) functional chord progression across all sections.

    - Preserves explicit multi-chord user/model ``existing_chord_map`` entries when
      they cover the song with genuine harmonic movement (>= 2 distinct chords).
    - Automatically synthesizes rich, section-contrasted diatonic/modal progressions
      (with secondary dominants, modal interchange, and bar-4/8 turnarounds) when
      ``existing_chord_map`` is empty, partial, or collapses to a single static chord.
    """
    profile = get_genre_harmony_profile(genre)
    rng = random.Random(int(seed) ^ 0x9E3779B9)

    key_clean = key.strip()
    tonic_pc = _KEY_TO_PC.get(key_clean, _KEY_TO_PC.get(key_clean[:1].upper(), 0))
    is_major = mode.strip().lower() in ("major", "lydian", "mixolydian")
    use_flats = (key_clean in _FLAT_KEYS) or (f"{key_clean}m" in _FLAT_KEYS and not is_major) or ("b" in key_clean)

    total_bars = sum(max(1, int(bars)) for _, bars in sections)
    existing = dict(existing_chord_map or {})
    unique_existing = {str(v).strip() for v in existing.values() if str(v).strip()}

    # If the caller/model already gave a rich chord map covering >= half the bars, preserve it
    # and fill any unmapped trailing bars seamlessly.
    if len(unique_existing) >= 2 and len(existing) >= max(4, total_bars // 2):
        filled: Dict[int, str] = {}
        last_sym = next(iter(existing.values()))
        for b in range(1, total_bars + 1):
            if b in existing and str(existing[b]).strip():
                last_sym = str(existing[b]).strip()
            filled[b] = last_sym
        return filled

    v_pool = profile.verse_templates_major if is_major else profile.verse_templates_minor
    c_pool = profile.chorus_templates_major if is_major else profile.chorus_templates_minor
    b_pool = profile.bridge_templates_major if is_major else profile.bridge_templates_minor
    turnaround = profile.turnaround_major if is_major else profile.turnaround_minor

    verse_tpl: List[HarmonicDegree] = list(rng.choice(v_pool))
    chorus_tpl: List[HarmonicDegree] = list(rng.choice(c_pool))
    bridge_tpl: List[HarmonicDegree] = list(rng.choice(b_pool))

    out: Dict[int, str] = {}
    bar_idx = 1
    for sec_type_raw, bars in sections:
        sec_type = str(sec_type_raw or "verse").strip().lower()
        n_bars = max(1, int(bars))

        tpl: List[HarmonicDegree]
        if sec_type in ("intro", "outro"):
            # Tonic anchor + gentle 2-chord harmonic breathing
            tpl = [verse_tpl[0], verse_tpl[1] if len(verse_tpl) > 1 else verse_tpl[0]]
        elif sec_type in ("chorus", "drop"):
            tpl = chorus_tpl
        elif sec_type in ("bridge", "pre_chorus", "breakdown"):
            tpl = bridge_tpl
        else:
            tpl = verse_tpl

        for b_off in range(n_bars):
            deg = tpl[b_off % len(tpl)]
            # Apply functional turnaround on the final 2 bars of an 4/8+ bar section (except outro)
            if sec_type != "outro" and n_bars >= 4 and b_off == n_bars - 2 and profile.allow_secondary_dominants:
                deg = turnaround[0]
            elif sec_type != "outro" and n_bars >= 4 and b_off == n_bars - 1:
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
) -> List[List[int]]:
    """Voice-lead a sequence of chord symbols smoothly via ``HarmonicBrain``."""
    profile = get_genre_harmony_profile(genre)
    max_v = min(profile.max_voices, max_polyphony) if max_polyphony else profile.max_voices
    min_v = min(profile.min_voices, max_v)
    low_midi = max(45, (octave + 1) * 12 - 3)
    high_midi = min(84, low_midi + 22)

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
    "generate_section_chord_map",
    "voice_lead_chord_sequence",
]
