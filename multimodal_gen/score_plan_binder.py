"""Full ScorePlanV1-to-Arrangement and Multi-Track SOT MIDI Binder (Phase B + B.5).

Wires Apollo's 5 decoupled genre-authenticity layers cleanly without touching
any protected monoliths or breaking the frozen ``ScorePlanV1`` JSON Schema:
1. ``MasterGrooveClock`` (groove_clock.py) — single unified groove clock across
   all 17 genres (eliminates cross-grid swing flams and duplicate percussion sync).
2. ``GenreHarmonyEngine`` (genre_harmony.py) — 17-genre functional diatonic &
   modal progressions (T-PD-D-T, secondary dominants, tritone subs, modal
   interchange, Ethiopian "five against twelve", bar-4/8 turnarounds) +
   smooth ``HarmonicBrain`` voice-leading.
3. ``PhraseComposer`` (phrase_composer.py) — 4-bar / 8-bar A-A'-B-A'' score
   architecture with deliberate rests, call-and-response leads, and 4-bar drum/bass
   evolution.
4. ``ArticulationTranslator`` (articulation_translator.py) — instrument-agnostic
   ``InstrumentPhysics x GenreRoleIdiom`` translation + MIDI CC1/CC11/CC64/CC74
   and pitchwheel expression for typical AND atypical instruments.
"""

from __future__ import annotations

import contextvars
import json
import math
import random
import re
from contextlib import contextmanager
from dataclasses import dataclass, field
from typing import Any, Dict, Iterator, List, Optional, Sequence, Tuple

from mido import Message, MetaMessage, MidiFile, MidiTrack

from .arranger import Arrangement, SectionType
from .articulation_translator import (
    MIDIControlEvent,
    build_expressive_midi_track,
    classify_instrument_physics,
    get_genre_articulation,
    translate_and_express,
)
from .ethiopian_sot import (
    compose_ethio_bass,
    compose_ethio_drums,
    compose_ethio_keys_bed,
    compose_ethio_krar,
    compose_ethio_lead,
    is_ethiopian_genre,
    qenet_pitch_classes,
    sanitize_ethiopian_chord_map,
    select_qenet,
)
from .genre_harmony import generate_section_chord_map, voice_lead_chord_sequence
from .groove_clock import MasterGrooveClock
from .groove_templates import GrooveTemplate
from .orchestral_stage import (
    apply_stage_ride,
    get_stage_profile,
    midi_pan_from_unit,
    normalize_stage_role,
    resolve_stage_profile_name,
)
from .phrase_composer import (
    PhraseNote,
    compose_bass_section,
    compose_drum_section,
    compose_harmony_section,
    compose_melody_section,
    compose_timpani_section,
)
from .prompt_parser import ParsedPrompt
from .tension_arc import TensionArc, TensionPoint
from .utils import (
    GM_DRUM_CHANNEL,
    GM_DRUM_NOTES,
    TICKS_PER_16TH,
    TICKS_PER_8TH,
    TICKS_PER_BEAT,
    bars_to_ticks,
    bpm_to_microseconds_per_beat,
    get_ticks_per_bar,
    normalize_genre,
)


# =============================================================================
# CHORD SYMBOL PARSER & VOICE LEADING (PUBLIC CONTRACT PRESERVED)
# =============================================================================

_ROOT_TO_PC: Dict[str, int] = {
    "C": 0, "B#": 0, "C#": 1, "Db": 1, "D": 2, "D#": 3, "Eb": 3,
    "E": 4, "Fb": 4, "F": 5, "E#": 5, "F#": 6, "Gb": 6, "G": 7,
    "G#": 8, "Ab": 8, "A": 9, "A#": 10, "Bb": 10, "B": 11, "Cb": 11,
}

_QUALITY_INTERVALS: Dict[str, Tuple[int, ...]] = {
    "": (0, 4, 7),
    "maj": (0, 4, 7),
    "M": (0, 4, 7),
    "m": (0, 3, 7),
    "min": (0, 3, 7),
    "-": (0, 3, 7),
    "7": (0, 4, 7, 10),
    "dom7": (0, 4, 7, 10),
    "maj7": (0, 4, 7, 11),
    "M7": (0, 4, 7, 11),
    "m7": (0, 3, 7, 10),
    "min7": (0, 3, 7, 10),
    "-7": (0, 3, 7, 10),
    "m9": (0, 3, 7, 10, 14),
    "min9": (0, 3, 7, 10, 14),
    "maj9": (0, 4, 7, 11, 14),
    "9": (0, 4, 7, 10, 14),
    "m11": (0, 3, 7, 10, 14),
    "11": (0, 4, 7, 10, 14),
    "13": (0, 4, 7, 10, 14),
    "dim": (0, 3, 6),
    "dim7": (0, 3, 6, 9),
    "m7b5": (0, 3, 6, 10),
    "aug": (0, 4, 8),
    "+": (0, 4, 8),
    "sus2": (0, 2, 7),
    "sus4": (0, 5, 7),
    "sus": (0, 5, 7),
    "6": (0, 4, 7, 9),
    "m6": (0, 3, 7, 9),
    "5": (0, 7),
    "add9": (0, 4, 7, 14),
    "madd9": (0, 3, 7, 14),
}

_CHORD_RE = re.compile(r"^([A-Ga-g])([#b]?)(.*?)(?:/([A-Ga-g][#b]?))?$")


@dataclass(frozen=True)
class ParsedChord:
    """Exact pitch-class representation of a chord symbol."""

    symbol: str
    root_pc: int
    intervals: Tuple[int, ...]
    bass_pc: int

    def pitch_classes(self) -> Tuple[int, ...]:
        return tuple((self.root_pc + iv) % 12 for iv in self.intervals)

    def third_and_fifth(self) -> Tuple[int, int]:
        third = 3 if 3 in self.intervals else (4 if 4 in self.intervals else (5 if 5 in self.intervals else 7))
        fifth = 6 if 6 in self.intervals else (8 if 8 in self.intervals else 7)
        return third, fifth


def parse_chord_symbol(symbol: str, fallback_key: str = "C", fallback_minor: bool = True) -> ParsedChord:
    """Parse a chord symbol like ``Gm7``, ``Cm9``, ``F7``, ``Bbmaj7/D`` accurately."""
    cleaned = str(symbol or "").strip()
    m = _CHORD_RE.match(cleaned)
    if not m:
        fb_root = _ROOT_TO_PC.get(fallback_key.strip()[:2], _ROOT_TO_PC.get(fallback_key.strip()[:1].upper(), 0))
        ivs = (0, 3, 7) if fallback_minor else (0, 4, 7)
        return ParsedChord(symbol=cleaned or fallback_key, root_pc=fb_root, intervals=ivs, bass_pc=fb_root)

    root_letter = m.group(1).upper()
    accidental = m.group(2) or ""
    root_name = root_letter + accidental
    root_pc = _ROOT_TO_PC.get(root_name, 0)

    qual_raw = (m.group(3) or "").strip()
    if qual_raw in _QUALITY_INTERVALS:
        ivs = _QUALITY_INTERVALS[qual_raw]
    else:
        ql = qual_raw.lower()
        if "m7b5" in ql or "ø" in ql:
            ivs = _QUALITY_INTERVALS["m7b5"]
        elif "dim" in ql:
            ivs = _QUALITY_INTERVALS["dim7" if "7" in ql else "dim"]
        elif "aug" in ql or "+" in ql:
            ivs = _QUALITY_INTERVALS["aug"]
        elif "sus2" in ql:
            ivs = _QUALITY_INTERVALS["sus2"]
        elif "sus" in ql:
            ivs = _QUALITY_INTERVALS["sus4"]
        elif "maj9" in ql:
            ivs = _QUALITY_INTERVALS["maj9"]
        elif "maj7" in ql:
            ivs = _QUALITY_INTERVALS["maj7"]
        elif ql.startswith("m") or ql.startswith("min") or ql.startswith("-"):
            if "9" in ql:
                ivs = _QUALITY_INTERVALS["m9"]
            elif "7" in ql:
                ivs = _QUALITY_INTERVALS["m7"]
            elif "6" in ql:
                ivs = _QUALITY_INTERVALS["m6"]
            else:
                ivs = _QUALITY_INTERVALS["m"]
        elif "9" in ql or "13" in ql:
            ivs = _QUALITY_INTERVALS["9"]
        elif "7" in ql:
            ivs = _QUALITY_INTERVALS["7"]
        elif "6" in ql:
            ivs = _QUALITY_INTERVALS["6"]
        else:
            ivs = _QUALITY_INTERVALS[""]

    slash = m.group(4)
    if slash:
        slash_name = slash[0].upper() + (slash[1:] if len(slash) > 1 else "")
        bass_pc = _ROOT_TO_PC.get(slash_name, root_pc)
    else:
        bass_pc = root_pc

    return ParsedChord(symbol=cleaned, root_pc=root_pc, intervals=ivs, bass_pc=bass_pc)


def voice_chord(
    chord: ParsedChord,
    *,
    octave: int = 3,
    max_voices: int = 4,
    prev_voicing: Optional[List[int]] = None,
    add_color_seventh: bool = False,
) -> List[int]:
    """Generate a smooth, voice-led MIDI voicing around *octave*."""
    base_root = max(36, min(68, (octave + 1) * 12 + chord.root_pc))
    intervals = list(chord.intervals)
    if add_color_seventh and len(intervals) == 3:
        is_minor = 3 in intervals
        intervals.append(10 if is_minor else 11)

    notes = [base_root + iv for iv in intervals[: max(1, max_voices)]]
    if prev_voicing:
        target_center = sum(prev_voicing) / float(len(prev_voicing))
        voiced: List[int] = []
        for idx, pitch in enumerate(notes):
            limit = 7 if idx == 0 else 6
            while pitch - target_center > limit:
                pitch -= 12
            while target_center - pitch > limit:
                pitch += 12
            voiced.append(max(40, min(84, pitch)))
        notes = sorted(set(voiced))
    else:
        notes = sorted(set(max(40, min(84, p)) for p in notes))
    return notes[: max(1, max_voices)]


# =============================================================================
# EXECUTION CONTEXT DATACLASSES
# =============================================================================

@dataclass
class TrackSpec:
    """Normalized ScorePlanV1 track binding spec."""

    index: int
    role: str
    instrument: str
    pattern_hint: Optional[str] = None
    octave: Optional[int] = None
    density: float = 0.65
    activation: Dict[str, bool] = field(default_factory=dict)
    gm_program: int = 0
    midi_channel: int = 0
    track_name: str = ""
    is_implicit_chord_bed: bool = False

    def is_active_in_section(self, section_name: str, section_type: str) -> bool:
        if not self.activation:
            return True
        for key in (section_name.strip().lower(), section_type.strip().lower()):
            if key in self.activation:
                return bool(self.activation[key])
        return True


@dataclass(frozen=True)
class CuePointSpec:
    """Normalized bar-indexed cue point."""

    bar: int
    tick: int
    cue_type: str
    intensity: float = 0.6


@dataclass
class ScorePlanExecutionContext:
    """Full ScorePlanV1 runtime context attached to an Arrangement."""

    genre: str
    key: str
    mode: str
    bpm: float
    time_signature: Tuple[int, int]
    seed: int
    total_bars: int
    section_names: List[str]
    chord_map_by_bar: Dict[int, ParsedChord]
    chord_map_by_tick: Dict[int, str]
    cue_points: List[CuePointSpec]
    track_specs: List[TrackSpec]
    tension_by_bar: List[float]
    avoid_instruments: List[str] = field(default_factory=list)
    avoid_drums: List[str] = field(default_factory=list)
    max_polyphony: Optional[int] = None
    qenet: Optional[str] = None
    genre_pack_spec: Optional[Dict[str, Any]] = None
    scale_intervals: Optional[Tuple[int, ...]] = None
    bass_kick_mode: Optional[str] = None
    is_duet_mode: bool = False
    archetype_id: Optional[str] = None
    mastering: Dict[str, Any] = field(default_factory=dict)
    orchestral_stage_preset: Optional[str] = None
    filter_cutoff_by_bar: List[float] = field(default_factory=list)

    def chord_for_bar(self, bar_1based: int) -> ParsedChord:
        if bar_1based in self.chord_map_by_bar:
            return self.chord_map_by_bar[bar_1based]
        for b in range(bar_1based - 1, 0, -1):
            if b in self.chord_map_by_bar:
                return self.chord_map_by_bar[b]
        return parse_chord_symbol(self.key, fallback_key=self.key, fallback_minor=(self.mode != "major"))

    def cues_at_bar(self, bar_1based: int) -> List[CuePointSpec]:
        return [c for c in self.cue_points if c.bar == bar_1based]

    def tension_at_bar(self, bar_1based: int) -> float:
        if not self.tension_by_bar:
            return 0.5
        idx = max(0, min(len(self.tension_by_bar) - 1, bar_1based - 1))
        return self.tension_by_bar[idx]


# =============================================================================
# INSTRUMENT / GM PROGRAM RESOLUTION (INCLUDES ATYPICAL ORCHESTRAL & FOLK)
# =============================================================================

_INSTRUMENT_GM_PROGRAMS: Dict[str, int] = {
    "piano": 0,
    "acoustic_piano": 0,
    "grand_piano": 0,
    "rhodes": 4,
    "electric_piano": 4,
    "epiano": 4,
    "wurlitzer": 5,
    "clavinet": 7,
    "celesta": 8,
    "glockenspiel": 9,
    "vibraphone": 11,
    "vibe": 11,
    "marimba": 12,
    "xylophone": 13,
    "tubular_bells": 14,
    "chimes": 14,
    "orchestral_chimes": 14,
    "organ": 16,
    "hammond": 16,
    "hammond_organ": 16,
    "nylon_guitar": 24,
    "acoustic_guitar": 25,
    "jazz_guitar": 26,
    "guitar": 27,
    "electric_guitar": 27,
    "clean_guitar": 27,
    "wah_guitar": 28,
    "wah_rhythm_guitar": 28,
    "funk_guitar": 28,
    "muted_guitar": 28,
    "overdrive_guitar": 29,
    "distortion_guitar": 30,
    "bass": 33,
    "electric_bass": 33,
    "finger_bass": 33,
    "upright_bass": 32,
    "acoustic_bass": 32,
    "contrabass": 32,
    "slap_bass": 36,
    "synth_bass": 38,
    "synth_bass_2": 39,
    "rubbery_bass": 39,
    "octave_bass": 39,
    "moog_bass": 38,
    "moog_sub": 38,
    "moog": 38,
    "sub_bass": 38,
    "808": 38,
    "log_drum": 38,
    "violin": 40,
    "viola": 41,
    "cello": 42,
    "double_bass": 43,
    "tremolo_strings": 44,
    "pizzicato_strings": 45,
    "harp": 46,
    "timpani": 47,
    "strings": 48,
    "string_ensemble": 48,
    "string_quartet": 48,
    "slow_strings": 49,
    "choir": 52,
    "trumpet": 56,
    "trombone": 57,
    "tuba": 58,
    "french_horn": 60,
    "brass": 61,
    "horns": 61,
    "brass_stabs": 61,
    "synth_brass": 61,
    "funk_brass": 61,
    "soprano_sax": 64,
    "alto_sax": 65,
    "sax": 66,
    "saxophone": 66,
    "tenor_sax": 66,
    "oboe": 68,
    "english_horn": 69,
    "cor_anglais": 69,
    "bassoon": 70,
    "clarinet": 71,
    "piccolo": 72,
    "flute": 73,
    "synth_flute": 73,
    "whistle": 73,
    "sine_whistle": 73,
    "smooth_whistle": 73,
    "whistle_lead": 73,
    "ocarina": 79,
    "synth_lead": 80,
    "synth": 80,
    "lead": 80,
    "whine_lead": 79,
    "clean_whine_lead": 79,
    "moog_whine": 79,
    "portamento_whine": 79,
    "saw_lead": 81,
    "moog_lead": 87,
    "pfunk_synth_lead": 87,
    "pfunk_lead": 87,
    "talkbox": 87,
    "talk_box": 87,
    "talkbox_lead": 87,
    "talkbox_synth": 87,
    "formant_lead": 87,
    "pad": 89,
    "warm_pad": 89,
    "synth_pad": 89,
    "sitar": 104,
    "banjo": 105,
    "krar": 110,
    "masenqo": 111,
    "washint": 112,
    "begena": 113,
}

_IMPLICIT_CHORD_INSTRUMENT_BY_GENRE: Dict[str, Tuple[str, int]] = {
    "funk": ("clavinet", 7),
    "g_funk": ("rhodes", 4),
    "boom_bap": ("rhodes", 4),
    "ethio_jazz": ("rhodes", 4),
    "trap_soul": ("rhodes", 4),
    "house": ("rhodes", 4),
    "jazz": ("piano", 0),
    "neo_soul": ("rhodes", 4),
    "rnb": ("rhodes", 4),
    "lofi": ("rhodes", 4),
    "rock": ("electric_guitar", 29),
    "classic_rock": ("electric_guitar", 29),
    "grunge": ("distortion_guitar", 30),
    "punk_rock": ("distortion_guitar", 30),
    "indie_rock": ("electric_guitar", 27),
    "alternative_rock": ("electric_guitar", 29),
    "dark_trap": ("piano", 0),
    "amapiano": ("rhodes", 4),
    "tezeta_6_8": ("organ", 16),
    "cinematic": ("strings", 48),
    "classical": ("strings", 48),
    "ambient": ("warm_pad", 89),
    "pop": ("piano", 0),
    "soul": ("rhodes", 4),
    "instrumental": ("piano", 0),
    "trap": ("rhodes", 4),
    "drill": ("piano", 0),
    "ethiopian_traditional": ("krar", 110),
    "eskista": ("krar", 110),
}

_RHYTHMIC_GENRES = frozenset({
    "funk", "g_funk", "boom_bap", "ethio_jazz", "trap_soul", "house",
    "trap", "dark_trap", "drill", "hip_hop", "rnb", "neo_soul", "soul", "lofi", "eskista",
    "jazz", "rock", "classic_rock", "grunge", "punk_rock", "indie_rock", "alternative_rock",
    "pop", "ethiopian_traditional", "tezeta_6_8", "amapiano", "afrobeats", "west_coast",
})


def _norm_token(value: str) -> str:
    return re.sub(r"[^a-z0-9]+", "_", str(value or "").strip().lower()).strip("_")


def _is_orchestral_genre(genre: str) -> bool:
    return normalize_genre(str(genre or "").strip()) in ("cinematic", "classical", "orchestral", "film_score")


def _is_timpani_instrument(instrument: str) -> bool:
    tok = _norm_token(instrument)
    return "timpani" in tok or "kettledrum" in tok


def _effective_section_type(sec_type: str, sec_name: str = "") -> str:
    """Resolve effective musical section type, recognizing Solo sections named in frozen ScorePlanV1."""
    st = str(sec_type or "verse").strip().lower()
    nm = str(sec_name or "").strip().lower()
    if "solo" in nm and st in ("bridge", "variation", "verse", "solo"):
        return "solo"
    return st


def _resolve_gm_program(role: str, instrument: str, pattern_hint: Optional[str], genre: str) -> int:
    inst_tok = _norm_token(instrument)
    hint_tok = _norm_token(pattern_hint or "")

    # Melodic GM 47 Timpani ALWAYS overrides drum-kit program 0 (even when role == "drums" or "percussion")
    if _is_timpani_instrument(instrument):
        return 47
    if role == "drums":
        return 0
    if inst_tok in ("contrabass", "double_bass"):
        return 43 if _is_orchestral_genre(genre) else 32
    if "english_horn" in inst_tok or "cor_anglais" in inst_tok:
        return 69
    if "bassoon" in inst_tok:
        return 70
    if "tuba" in inst_tok:
        return 58
    if "piccolo" in inst_tok:
        return 72
    if (
        "talkbox" in inst_tok
        or "talk_box" in inst_tok
        or "talkbox" in hint_tok
        or "talk_box" in hint_tok
        or "formant" in inst_tok
        or "moog_lead" in inst_tok
        or "pfunk_synth_lead" in inst_tok
        or "pfunk_lead" in inst_tok
        or "moog_lead" in hint_tok
        or "pfunk_synth" in hint_tok
        or "pfunk_lead" in hint_tok
    ):
        return 87
    if "whistle" in inst_tok or "whistle" in hint_tok:
        return 73
    if "flute" in inst_tok or "flute" in hint_tok:
        return 73
    if "whine" in inst_tok or "whine" in hint_tok:
        return 79
    if "wah" in inst_tok or "wah_funk" in hint_tok:
        return 28
    if "brass_stab" in inst_tok or "brass_funk" in hint_tok or "synth_brass" in inst_tok:
        return 61
    if role == "bass" and ("rubbery" in hint_tok or "octave_bass" in hint_tok):
        return 39
    if inst_tok in _INSTRUMENT_GM_PROGRAMS:
        prog = _INSTRUMENT_GM_PROGRAMS[inst_tok]
        if role == "bass" and inst_tok == "bass":
            if genre == "funk":
                return 36
            if _is_orchestral_genre(genre):
                return 43
            if genre in ("ethio_jazz", "jazz", "ethiopian_traditional"):
                return 32
            if genre in ("g_funk", "house", "trap_soul", "trap", "drill"):
                return 38
            return 33
        return prog
    for key, prog in _INSTRUMENT_GM_PROGRAMS.items():
        if key in inst_tok:
            return prog
    if role == "bass":
        if genre == "funk":
            return 36
        if _is_orchestral_genre(genre):
            return 43
        return 32 if genre in ("ethio_jazz", "jazz") else (38 if genre in ("g_funk", "house", "trap_soul", "trap", "drill") else 33)
    if role == "keys":
        return 4
    if role == "pad":
        return 89
    if role == "strings":
        return 48
    if role == "lead":
        if genre in ("ethio_jazz", "jazz"):
            return 66
        if genre == "g_funk":
            return 79
        return 80
    return 0


def _is_instrument_avoided(instrument: str, avoid_tokens: Sequence[str]) -> bool:
    inst_tok = _norm_token(instrument)
    if not inst_tok:
        return False
    for av in avoid_tokens:
        av_tok = _norm_token(av)
        if not av_tok:
            continue
        if inst_tok == av_tok or av_tok in inst_tok or (av_tok.startswith("808") and "808" in inst_tok):
            return True
    return False


# =============================================================================
# ARRANGEMENT BUILDER
# =============================================================================

def build_arrangement_from_plan(
    plan: Dict[str, Any],
    parsed: ParsedPrompt,
) -> Arrangement:
    """Build a fully bound ``Arrangement`` with SOT harmony, groove context & track specs."""
    from .genre_pack_adapter import (
        get_pack_scale_intervals,
        get_runtime_spec,
        is_ethiopian_pack,
    )
    from .score_plan_adapter import (
        build_sections_from_plan,
        extract_mastering_overrides,
        extract_seed,
        resolve_score_plan_genre,
        validate_score_plan,
    )

    validate_score_plan(plan)

    resolved_genre = resolve_score_plan_genre(plan, parsed_genre=parsed.genre)
    genre_key = normalize_genre(resolved_genre or "pop")

    # Recover optional archetype ID tagged via frozen ScorePlanV1 ``influences`` (``"archetype:<id>"``)
    archetype_id: Optional[str] = None
    for inf in plan.get("influences") or []:
        inf_str = str(inf or "").strip()
        if inf_str.lower().startswith("archetype:"):
            cand_id = inf_str.split(":", 1)[1].strip()
            if cand_id:
                archetype_id = cand_id
                break

    pack_spec = (
        get_runtime_spec(resolved_genre, archetype=archetype_id)
        or get_runtime_spec(genre_key, archetype=archetype_id)
        or get_runtime_spec(resolved_genre)
        or get_runtime_spec(genre_key)
    )
    if pack_spec is not None:
        pack_id = str(pack_spec.get("id") or "").strip()
        if pack_id and genre_key not in (
            "ethio_jazz", "ethiopian_traditional", "eskista", "ethiopian",
            "g_funk", "boom_bap", "trap_soul", "house", "trap", "drill",
            "lofi", "rnb", "neo_soul", "soul", "instrumental", "classical", "hip_hop",
            "jazz", "rock", "pop", "ambient", "cinematic",
        ):
            genre_key = pack_id

    if plan.get("time_signature"):
        ts_raw = plan["time_signature"]
        time_sig = (int(ts_raw[0]), int(ts_raw[1]))
    elif parsed.time_signature and parsed.time_signature != (4, 4):
        time_sig = parsed.time_signature
    elif pack_spec is not None and (pack_spec.get("rhythm") or {}).get("default_meter"):
        dm = pack_spec["rhythm"]["default_meter"]
        time_sig = (int(dm[0]), int(dm[1]))
    else:
        time_sig = parsed.time_signature or (4, 4)

    sections = build_sections_from_plan(plan, time_signature=time_sig)
    if not sections:
        raise ValueError("ScorePlanV1 produced zero sections")

    total_bars = sum(s.bars for s in sections)
    total_ticks = sections[-1].end_tick
    ticks_per_bar = get_ticks_per_bar(time_sig)
    key = str(plan.get("key") or parsed.key or "C").strip()
    mode = str(plan.get("mode") or "minor").strip().lower()
    bpm = float(plan.get("bpm") or parsed.bpm or 120.0)
    seed = extract_seed(plan)
    if seed is None:
        seed = 20260401

    raw_sections = list(plan.get("sections") or [])
    section_names = [
        str(raw_sections[i].get("name") or sections[i].section_type.value)
        if i < len(raw_sections)
        else sections[i].section_type.value
        for i in range(len(sections))
    ]

    # Parse any explicit chord_map, then enrich via GenrePack v1 / GenreHarmonyEngine when empty/static!
    raw_chords_by_bar: Dict[int, str] = {}
    for entry in plan.get("chord_map") or []:
        if not isinstance(entry, dict):
            continue
        try:
            bar = max(1, int(entry.get("bar", 1)))
            sym = str(entry.get("chord", "")).strip()
            if sym:
                raw_chords_by_bar[bar] = sym
        except Exception:
            continue

    section_descriptors = [
        (_effective_section_type(sec.section_type.value, section_names[i] if i < len(section_names) else ""), sec.bars)
        for i, sec in enumerate(sections)
    ]
    active_qenet: Optional[str] = None
    ethio_pack = is_ethiopian_pack(genre_key, pack_spec)
    if ethio_pack:
        mood_str = str(plan.get("mood") or "").strip()
        pack_qenet = (pack_spec.get("harmony") or {}).get("qenet_mode") if pack_spec else None
        if pack_qenet and not mood_str:
            mood_str = str(pack_qenet)
        resolved_symbols_by_bar, active_qenet = sanitize_ethiopian_chord_map(
            genre="ethio_jazz" if genre_key == "tezeta_6_8" else genre_key,
            key=key,
            mode=mode,
            mood=mood_str,
            sections=section_descriptors,
            existing_chord_map=raw_chords_by_bar,
        )
    else:
        resolved_symbols_by_bar = generate_section_chord_map(
            genre=genre_key,
            key=key,
            mode=mode,
            sections=section_descriptors,
            existing_chord_map=raw_chords_by_bar,
            seed=seed,
            runtime_spec=pack_spec,
        )

    scale_intervals = get_pack_scale_intervals(genre_key, mode=mode, runtime_spec=pack_spec)
    bass_kick_mode = str((pack_spec.get("roles") or {}).get("bass_kick_mode") or "") if pack_spec else None

    chord_map_by_bar: Dict[int, ParsedChord] = {}
    chord_map_by_tick: Dict[int, str] = {}
    for bar_num, sym in sorted(resolved_symbols_by_bar.items()):
        chord_map_by_bar[bar_num] = parse_chord_symbol(sym, fallback_key=key, fallback_minor=(mode != "major"))
        chord_map_by_tick[bars_to_ticks(bar_num - 1, time_sig)] = sym

    # Cue points
    cue_points: List[CuePointSpec] = []
    for item in plan.get("cue_points") or []:
        if not isinstance(item, dict):
            continue
        try:
            bar = max(1, min(total_bars, int(item.get("bar", 1))))
            ctype = str(item.get("type", "")).strip().lower()
            if ctype not in ("fill", "build", "drop", "breakdown"):
                continue
            intensity = max(0.0, min(1.0, float(item.get("intensity", 0.6))))
            tick = (bar - 1) * ticks_per_bar
            cue_points.append(CuePointSpec(bar=bar, tick=tick, cue_type=ctype, intensity=intensity))
        except Exception:
            continue
    cue_points.sort(key=lambda c: (c.bar, c.cue_type))

    # Tension curve normalized to total_bars (honors plan.tension_curve AND sections[].tension!)
    raw_tension = plan.get("tension_curve") or []
    tension_by_bar: List[float] = []
    if raw_tension:
        vals = [max(0.0, min(1.0, float(v))) for v in raw_tension]
        for b in range(total_bars):
            if total_bars > 1 and len(vals) > 1:
                pos_f = (b / float(total_bars - 1)) * (len(vals) - 1)
                lo = int(math.floor(pos_f))
                hi = min(len(vals) - 1, lo + 1)
                frac = pos_f - lo
                t_interp = vals[lo] * (1.0 - frac) + vals[hi] * frac
                tension_by_bar.append(max(0.0, min(1.0, t_interp)))
            else:
                tension_by_bar.append(vals[0])
    else:
        for i, sec in enumerate(sections):
            raw_sec = raw_sections[i] if i < len(raw_sections) and isinstance(raw_sections[i], dict) else {}
            if raw_sec.get("tension") is not None:
                t_val = max(0.0, min(1.0, float(raw_sec["tension"])))
            else:
                t_val = max(0.0, min(1.0, float(getattr(sec.config, "energy_level", 0.5))))
            tension_by_bar.extend([t_val] * sec.bars)

    filter_cutoff_by_bar: List[float] = []
    for sec in sections:
        fc_val = max(0.15, min(1.0, float(getattr(sec.config, "filter_cutoff", 0.5))))
        filter_cutoff_by_bar.extend([fc_val] * sec.bars)

    mastering_overrides = extract_mastering_overrides(plan)
    if not mastering_overrides:
        parsed_mastering = getattr(parsed, "mastering_overrides", None) or getattr(parsed, "_apollo_mastering", None)
        if isinstance(parsed_mastering, dict):
            mastering_overrides = dict(parsed_mastering)

    orchestral_stage_preset: Optional[str] = None
    explicit_stage = str(getattr(parsed, "orchestral_stage_preset", "") or "").strip().lower()
    if explicit_stage in ("chamber", "concert", "epic"):
        orchestral_stage_preset = explicit_stage
    else:
        for inf in plan.get("influences") or []:
            inf_str = str(inf or "").strip()
            low_inf = inf_str.lower()
            if low_inf.startswith("orchestral_stage:") or low_inf.startswith("stage:"):
                cand_stage = inf_str.split(":", 1)[1].strip().lower()
                if cand_stage in ("chamber", "concert", "epic"):
                    orchestral_stage_preset = cand_stage
                    break

    tension_points = [
        TensionPoint(
            position=i / float(max(1, len(tension_by_bar) - 1)) if len(tension_by_bar) > 1 else 0.0,
            tension=v,
        )
        for i, v in enumerate(tension_by_bar)
    ]
    tension_arc = TensionArc(points=tension_points) if tension_points else None

    # Constraints
    constraints = plan.get("constraints") or {}
    avoid_instruments = [str(x) for x in (constraints.get("avoid_instruments") or [])]
    avoid_drums = [str(x) for x in (constraints.get("avoid_drums") or [])]
    max_polyphony_raw = constraints.get("max_polyphony")
    max_polyphony = int(max_polyphony_raw) if max_polyphony_raw is not None else None

    # Multi-track 1:1 TrackSpec allocation
    available_channels = [0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 11, 12, 13, 14, 15]
    ch_cursor = 0
    track_specs: List[TrackSpec] = []
    has_harmonic_track = False
    has_drums_track = False

    for idx, trk in enumerate(plan.get("tracks") or []):
        if not isinstance(trk, dict):
            continue
        role = str(trk.get("role", "")).strip().lower()
        instrument = str(trk.get("instrument", "")).strip()
        pattern_hint = str(trk.get("pattern_hint")).strip() if trk.get("pattern_hint") else None
        octave = int(trk["octave"]) if trk.get("octave") is not None else None
        density = max(0.05, min(1.0, float(trk.get("density", 0.65))))

        activation: Dict[str, bool] = {}
        for act in trk.get("activation") or []:
            if isinstance(act, dict) and act.get("section"):
                activation[str(act["section"]).strip().lower()] = bool(act.get("active", True))

        is_timpani = _is_timpani_instrument(instrument)

        if role != "drums" and not is_timpani and _is_instrument_avoided(instrument, avoid_instruments):
            if role == "bass":
                instrument = "moog_bass" if genre_key in ("g_funk", "house") else "electric_bass"
            else:
                continue

        # Collapse duplicate Western drum-kit tracks onto one unified MasterGrooveClock track,
        # but NEVER route orchestral Timpani (GM 47) onto Ch 9 rock drum kit!
        if role == "drums" and not is_timpani:
            if has_drums_track:
                continue
            has_drums_track = True

        if role in ("keys", "pad", "strings"):
            has_harmonic_track = True

        gm_prog = _resolve_gm_program(role, instrument, pattern_hint, genre_key)
        if role == "drums" and not is_timpani:
            ch = GM_DRUM_CHANNEL
        else:
            ch = available_channels[ch_cursor % len(available_channels)]
            ch_cursor += 1

        inst_clean = _norm_token(instrument) or role
        hint_suffix = f" [{_norm_token(pattern_hint)}]" if pattern_hint else ""
        track_name = f"{role.capitalize()}: {inst_clean}{hint_suffix}"

        track_specs.append(
            TrackSpec(
                index=idx,
                role=role,
                instrument=instrument,
                pattern_hint=pattern_hint,
                octave=octave,
                density=density,
                activation=activation,
                gm_program=gm_prog,
                midi_channel=ch,
                track_name=track_name,
                is_implicit_chord_bed=False,
            )
        )

    # Smart chord-bed fallback when chord_map exists without keys/pad/strings
    if chord_map_by_bar and not has_harmonic_track:
        if genre_key in _IMPLICIT_CHORD_INSTRUMENT_BY_GENRE:
            bed_inst, bed_prog = _IMPLICIT_CHORD_INSTRUMENT_BY_GENRE[genre_key]
        elif pack_spec is not None and (pack_spec.get("roles") or {}).get("default_instruments_by_role", {}).get("keys"):
            bed_inst = str(pack_spec["roles"]["default_instruments_by_role"]["keys"])
            bed_prog = _resolve_gm_program("keys", bed_inst, None, genre_key)
        else:
            bed_inst, bed_prog = ("rhodes", 4)
        if _is_instrument_avoided(bed_inst, avoid_instruments):
            bed_inst, bed_prog = ("piano", 0)
        ch = available_channels[ch_cursor % len(available_channels)]
        ch_cursor += 1
        track_specs.append(
            TrackSpec(
                index=len(track_specs),
                role="keys",
                instrument=bed_inst,
                pattern_hint="chord_bed",
                octave=3,
                density=0.50,
                activation={},
                gm_program=bed_prog,
                midi_channel=ch,
                track_name=f"Keys: {bed_inst} [chord_bed]",
                is_implicit_chord_bed=True,
            )
        )

    # G-Funk P-Funk / Funkadelic enrichment: add a tight Clavinet funk skank layer
    # alongside Rhodes when no clavinet/guitar skank exists, no explicit archetype palette
    # is active, and clavinet isn't avoided.
    has_pfunk_comp = any(
        any(tok in _norm_token(s.instrument) for tok in ("clavinet", "guitar", "organ", "wurlitzer", "brass"))
        for s in track_specs
    )
    if (
        genre_key == "g_funk"
        and archetype_id is None
        and not has_pfunk_comp
        and not _is_instrument_avoided("clavinet", avoid_instruments)
    ):
        ch = available_channels[ch_cursor % len(available_channels)]
        ch_cursor += 1
        track_specs.append(
            TrackSpec(
                index=len(track_specs),
                role="keys",
                instrument="clavinet",
                pattern_hint="pfunk_skank",
                octave=4,
                density=0.60,
                activation={"intro": False, "outro": False},
                gm_program=7,
                midi_channel=ch,
                track_name="Keys: clavinet [pfunk_skank]",
                is_implicit_chord_bed=True,
            )
        )

    # Smart rhythm-bed fallback when a rhythmic genre plan omits drums and drums aren't excluded
    drums_excluded = "drums" in {_norm_token(d) for d in avoid_drums} or "drums" in {
        _norm_token(a) for a in avoid_instruments
    }
    pack_requires_drums = (
        bool((pack_spec.get("roles") or {}).get("requires_drums", True))
        if pack_spec is not None
        else (genre_key in _RHYTHMIC_GENRES)
    )
    if (
        not has_drums_track
        and pack_requires_drums
        and getattr(parsed, "allow_default_drums", True)
        and not drums_excluded
    ):
        track_specs.insert(
            0,
            TrackSpec(
                index=len(track_specs),
                role="drums",
                instrument="drums",
                pattern_hint=None,
                octave=None,
                density=0.72,
                activation={},
                gm_program=0,
                midi_channel=GM_DRUM_CHANNEL,
                track_name="Drums: drums [genre_default]",
                is_implicit_chord_bed=False,
            ),
        )

    non_lyre_leads = [
        s for s in track_specs
        if s.role == "lead" and not (is_ethiopian_genre(genre_key) and any(k in _norm_token(s.instrument) for k in ("krar", "begena")))
    ]
    # Only engage pop 2-bar duet trading when >= 2 non-lyre leads exist in a non-orchestral genre;
    # orchestral leads (e.g. french_horn + flute) weave genuine symphonic theme + countermelody!
    is_duet_mode = (len(non_lyre_leads) >= 2) and not _is_orchestral_genre(genre_key)

    ctx = ScorePlanExecutionContext(
        genre=genre_key,
        key=key,
        mode=mode,
        bpm=bpm,
        time_signature=time_sig,
        seed=seed,
        total_bars=total_bars,
        section_names=section_names,
        chord_map_by_bar=chord_map_by_bar,
        chord_map_by_tick=chord_map_by_tick,
        cue_points=cue_points,
        track_specs=track_specs,
        tension_by_bar=tension_by_bar,
        avoid_instruments=avoid_instruments,
        avoid_drums=avoid_drums,
        max_polyphony=max_polyphony,
        qenet=active_qenet,
        genre_pack_spec=pack_spec,
        scale_intervals=scale_intervals,
        bass_kick_mode=bass_kick_mode or None,
        is_duet_mode=is_duet_mode,
        archetype_id=archetype_id,
        mastering=mastering_overrides,
        orchestral_stage_preset=orchestral_stage_preset,
        filter_cutoff_by_bar=filter_cutoff_by_bar,
    )

    arrangement = Arrangement(
        sections=sections,
        total_bars=total_bars,
        total_ticks=total_ticks,
        bpm=bpm,
        time_signature=time_sig,
        tension_arc=tension_arc,
        chord_map=chord_map_by_tick,
        is_duet_mode=is_duet_mode,
    )
    setattr(arrangement, "score_plan_context", ctx)
    setattr(parsed, "_apollo_hybrid_stems", True)
    parsed.target_bars = total_bars
    parsed.excluded_instruments = list(dict.fromkeys([*(parsed.excluded_instruments or []), *avoid_instruments]))
    parsed.excluded_drums = list(dict.fromkeys([*(parsed.excluded_drums or []), *avoid_drums]))
    return arrangement


# =============================================================================
# MULTI-TRACK SCORE PLAN MIDI GENERATOR (UNIFIED CLOCK + SOT LAYERS)
# =============================================================================

def _enforce_max_polyphony(notes: List[PhraseNote], max_poly: Optional[int]) -> List[PhraseNote]:
    if max_poly is None or max_poly <= 0 or len(notes) <= max_poly:
        return notes
    by_tick: Dict[int, List[PhraseNote]] = {}
    for n in notes:
        by_tick.setdefault(n.start_tick, []).append(n)
    kept: List[PhraseNote] = []
    for tick in sorted(by_tick.keys()):
        group = sorted(by_tick[tick], key=lambda x: (-x.velocity, x.pitch))
        kept.extend(group[:max_poly])
    return kept


def _resolve_section_anchor_fallbacks(
    arrangement: Arrangement,
    ctx: ScorePlanExecutionContext,
) -> Dict[int, int]:
    """Ensure every section keeps at least one musical anchor (preventing all-silent sections).

    Returns a mapping ``sec_idx -> track_spec.index`` ONLY for sections where
    ``activation`` overrides would otherwise leave zero continuous anchor tracks
    (``keys``/``pad``/``strings``/``bass``, or ``drums`` in rhythmic genres).
    Valid per-track mutes are 100% preserved whenever another anchor track is active.
    """
    fallbacks: Dict[int, int] = {}
    if not ctx.track_specs:
        return fallbacks

    # Priority order for a subtle breakdown/continuity anchor
    preferred_anchor: Optional[TrackSpec] = (
        next((s for s in ctx.track_specs if s.is_implicit_chord_bed), None)
        or next((s for s in ctx.track_specs if s.role in ("pad", "strings", "keys")), None)
        or next((s for s in ctx.track_specs if s.role == "bass"), None)
        or next((s for s in ctx.track_specs if s.role == "drums"), None)
    )
    if preferred_anchor is None:
        return fallbacks

    rhythmic_drums_anchor = ctx.genre not in ("ambient", "cinematic")
    for sec_idx, section in enumerate(arrangement.sections):
        sec_name = ctx.section_names[sec_idx] if sec_idx < len(ctx.section_names) else section.section_type.value
        sec_type = section.section_type.value
        active_specs = [s for s in ctx.track_specs if s.is_active_in_section(sec_name, sec_type)]
        has_anchor = any(
            s.role in ("keys", "pad", "strings", "bass") or (s.role == "drums" and rhythmic_drums_anchor)
            for s in active_specs
        )
        if not has_anchor:
            fallbacks[sec_idx] = preferred_anchor.index
    return fallbacks


def _compose_soft_harmonic_anchor(
    *,
    clock: MasterGrooveClock,
    section_start_tick: int,
    section_start_bar: int,
    bars: int,
    bar_voicings: Sequence[List[int]],
    channel: int,
    rng: random.Random,
    allowed_pcs: Optional[Sequence[int]] = None,
) -> List[PhraseNote]:
    """Compose a low-energy sustained chord bed to keep breakdowns/transitions alive."""
    tpb = clock.ticks_per_beat
    bar_ticks = clock.ticks_per_bar
    dur_ticks = max(180, int(max(0.75, clock.beats_per_bar - 0.15) * tpb))
    allowed_set = set(allowed_pcs) if allowed_pcs else None
    notes: List[PhraseNote] = []

    for b_off in range(bars):
        abs_bar = section_start_bar + b_off
        b_start = section_start_tick + b_off * bar_ticks
        voicing = list(bar_voicings[min(b_off, len(bar_voicings) - 1)]) if bar_voicings else []
        if allowed_set is not None and voicing:
            q_voiced = [p for p in voicing if (p % 12) in allowed_set]
            if not q_voiced:
                q_voiced = [min((p for p in range(48, 72) if (p % 12) in allowed_set), default=voicing[0])]
            voicing = q_voiced
        if not voicing:
            continue
        st = clock.resolve_tick(b_start, 0.0, role="pad", jitter=False)
        for v_i, pitch in enumerate(voicing):
            vel = max(38, min(64, 52 - v_i * 2 + rng.randint(-2, 2)))
            notes.append(
                PhraseNote(
                    pitch=pitch,
                    start_tick=st,
                    duration_ticks=dur_ticks,
                    velocity=vel,
                    channel=channel,
                    bar_1based=abs_bar,
                    beat_in_bar=0.0,
                    is_accent=(v_i == 0),
                    is_chord_change=(v_i == 0),
                )
            )
    return notes


def _compose_soft_bass_anchor(
    *,
    clock: MasterGrooveClock,
    section_start_tick: int,
    section_start_bar: int,
    bars: int,
    bar_root_pcs: Sequence[int],
    octave: int,
    channel: int,
    rng: random.Random,
) -> List[PhraseNote]:
    """Compose a gentle sustained root pulse when bass is the sole available section anchor."""
    tpb = clock.ticks_per_beat
    bar_ticks = clock.ticks_per_bar
    dur_ticks = max(240, int(max(0.75, clock.beats_per_bar - 0.25) * tpb))
    notes: List[PhraseNote] = []
    for b_off in range(bars):
        abs_bar = section_start_bar + b_off
        b_start = section_start_tick + b_off * bar_ticks
        root_pc = bar_root_pcs[min(b_off, len(bar_root_pcs) - 1)] if bar_root_pcs else 0
        pitch = max(36, min(55, (octave + 1) * 12 + root_pc))
        st = clock.resolve_tick(b_start, 0.0, role="bass", jitter=False)
        vel = max(48, min(68, 58 + rng.randint(-2, 2)))
        notes.append(
            PhraseNote(
                pitch=pitch,
                start_tick=st,
                duration_ticks=dur_ticks,
                velocity=vel,
                channel=channel,
                bar_1based=abs_bar,
                beat_in_bar=0.0,
                is_accent=True,
                is_chord_change=True,
            )
        )
    return notes


def _compose_soft_drum_anchor(
    *,
    genre: str,
    clock: MasterGrooveClock,
    section_start_tick: int,
    section_start_bar: int,
    bars: int,
    avoid_drums: Sequence[str],
    rng: random.Random,
) -> Tuple[List[PhraseNote], List[PhraseNote]]:
    """Compose a soft minimal pulse when drums are the sole available section anchor."""
    avoid = {_norm_token(d) for d in avoid_drums}
    tpb = clock.ticks_per_beat
    bar_ticks = clock.ticks_per_bar
    ethio_mode = is_ethiopian_genre(genre)
    kit: List[PhraseNote] = []
    kebero: List[PhraseNote] = []
    pulse_beats = [0.0, round(clock.beats_per_bar * 0.5, 2)]

    for b_off in range(bars):
        abs_bar = section_start_bar + b_off
        b_start = section_start_tick + b_off * bar_ticks
        for beat in pulse_beats:
            if beat >= clock.beats_per_bar:
                continue
            if ethio_mode and "kebero" not in avoid:
                st = clock.resolve_tick(b_start, beat, role="drums", limb="kebero_bass", jitter=False)
                kebero.append(
                    PhraseNote(
                        pitch=63 if beat == 0.0 else 62,
                        start_tick=st,
                        duration_ticks=max(80, int(0.30 * tpb)),
                        velocity=max(42, min(60, 52 + rng.randint(-2, 2))),
                        channel=GM_DRUM_CHANNEL,
                        bar_1based=abs_bar,
                        beat_in_bar=beat,
                        is_accent=(beat == 0.0),
                    )
                )
            else:
                pitch = 51 if "ride" not in avoid else (37 if "snare" not in avoid else 36)
                limb = "ride" if pitch == 51 else ("snare" if pitch == 37 else "kick")
                st = clock.resolve_tick(b_start, beat, role="drums", limb=limb, jitter=False)
                kit.append(
                    PhraseNote(
                        pitch=pitch,
                        start_tick=st,
                        duration_ticks=max(80, int(0.30 * tpb)),
                        velocity=max(38, min(58, 48 + rng.randint(-2, 2))),
                        channel=GM_DRUM_CHANNEL,
                        bar_1based=abs_bar,
                        beat_in_bar=beat,
                        is_accent=(beat == 0.0),
                    )
                )
    return kit, kebero


# =============================================================================
# SLICE 11: CUSTOM MOTIFS SIDECAR CONTEXTVAR & SECTION-AWARE REALIZATION
# =============================================================================

_ACTIVE_CUSTOM_MOTIFS: contextvars.ContextVar[Optional[Dict[str, Any]]] = contextvars.ContextVar(
    "apollo_active_custom_motifs",
    default=None,
)

_MOTIF_ROLE_BOUNDS: Dict[str, Tuple[int, int]] = {
    "lead": (60, 86),
    "bass": (28, 55),
    "keys": (48, 79),
    "pad": (48, 76),
    "drums": (35, 81),
}

_MOTIF_MODE_SCALES: Dict[str, Tuple[int, ...]] = {
    "major": (0, 2, 4, 5, 7, 9, 11),
    "ionian": (0, 2, 4, 5, 7, 9, 11),
    "minor": (0, 2, 3, 5, 7, 8, 10),
    "aeolian": (0, 2, 3, 5, 7, 8, 10),
    "natural_minor": (0, 2, 3, 5, 7, 8, 10),
    "dorian": (0, 2, 3, 5, 7, 9, 10),
    "phrygian": (0, 1, 3, 5, 7, 8, 10),
    "lydian": (0, 2, 4, 6, 7, 9, 11),
    "mixolydian": (0, 2, 4, 5, 7, 9, 10),
    "locrian": (0, 1, 3, 5, 6, 8, 10),
    "harmonic_minor": (0, 2, 3, 5, 7, 8, 11),
    "melodic_minor": (0, 2, 3, 5, 7, 9, 11),
    "pentatonic_minor": (0, 3, 5, 7, 10),
    "pentatonic_major": (0, 2, 4, 7, 9),
    "blues": (0, 3, 5, 6, 7, 10),
}


def _coerce_custom_motifs_payload(motifs: Optional[Any]) -> Optional[Dict[str, Any]]:
    if motifs is None:
        return None
    if isinstance(motifs, dict):
        return dict(motifs)
    to_schema = getattr(motifs, "to_schema_dict", None)
    if callable(to_schema):
        res = to_schema()
        if isinstance(res, dict):
            return res
    model_dump = getattr(motifs, "model_dump", None)
    if callable(model_dump):
        res = model_dump(mode="json", exclude_none=True)
        if isinstance(res, dict):
            return res
    return None


def set_active_custom_motifs(
    motifs: Optional[Dict[str, Any]],
) -> contextvars.Token[Optional[Dict[str, Any]]]:
    """Bind an active ``custom_motifs_v1`` payload to the current execution context."""
    return _ACTIVE_CUSTOM_MOTIFS.set(_coerce_custom_motifs_payload(motifs))


def get_active_custom_motifs() -> Optional[Dict[str, Any]]:
    """Return the active ``custom_motifs_v1`` payload for the current execution context."""
    return _ACTIVE_CUSTOM_MOTIFS.get()


@contextmanager
def use_custom_motifs(motifs: Optional[Dict[str, Any]]) -> Iterator[Optional[Dict[str, Any]]]:
    """Context manager scoping a ``custom_motifs_v1`` sidecar payload without touching monoliths."""
    normalized = _coerce_custom_motifs_payload(motifs)
    token = _ACTIVE_CUSTOM_MOTIFS.set(normalized)
    try:
        yield normalized
    finally:
        _ACTIVE_CUSTOM_MOTIFS.reset(token)


def _prepare_verified_motifs_by_role(
    raw_motifs: Optional[Dict[str, Any]],
    ctx: ScorePlanExecutionContext,
) -> Tuple[Dict[str, Any], Optional[Dict[str, Any]]]:
    """Validate and smart-repair custom motifs against the ScorePlan's harmony & key."""
    coerced = _coerce_custom_motifs_payload(raw_motifs)
    if not coerced:
        return {}, None

    try:
        from apollo_colab_kit.verifiers.motif_verifier import verify_and_repair_motifs

        chord_symbols = [ctx.chord_for_bar(b).symbol for b in range(1, ctx.total_bars + 1)]
        repaired, report = verify_and_repair_motifs(
            coerced,
            key=ctx.key,
            mode=ctx.mode,
            chord_symbols=chord_symbols,
            genre=ctx.genre,
        )
        by_role: Dict[str, Any] = {}
        for track_motif in repaired.motifs:
            if track_motif.events and track_motif.source != "fallback":
                by_role[track_motif.role] = track_motif
        return by_role, report
    except Exception:
        return {}, None


def _motif_fold_to_bounds(pitch: int, low: int, high: int) -> int:
    p = int(pitch)
    while p < low:
        p += 12
    while p > high:
        p -= 12
    return max(low, min(high, p))


def _motif_scale_intervals(ctx: ScorePlanExecutionContext) -> Tuple[int, ...]:
    if ctx.scale_intervals:
        return tuple(int(iv) % 12 for iv in ctx.scale_intervals)
    norm_mode = _norm_token(ctx.mode or "minor")
    if norm_mode in _MOTIF_MODE_SCALES:
        return _MOTIF_MODE_SCALES[norm_mode]
    if "maj" in norm_mode:
        return _MOTIF_MODE_SCALES["major"]
    return _MOTIF_MODE_SCALES["minor"]


def _motif_has_hard_clash(pitch_pc: int, chord_pcs: Sequence[int]) -> bool:
    chord_set = {c % 12 for c in chord_pcs}
    if (pitch_pc % 12) in chord_set:
        return False
    for c_pc in chord_set:
        dist = min((pitch_pc - c_pc) % 12, (c_pc - pitch_pc) % 12)
        if dist in (1, 6):
            return True
    return False


def _motif_resolve_pitch_for_bar(
    ev: Any,
    *,
    role: str,
    spec: TrackSpec,
    ctx: ScorePlanExecutionContext,
    active_chord: ParsedChord,
    scale_ivs: Tuple[int, ...],
    beat_in_bar: float,
    duration_beats: float,
) -> int:
    low, high = _MOTIF_ROLE_BOUNDS.get(role, (48, 79))
    midi_note = getattr(ev, "midi_note", None)
    scale_degree = getattr(ev, "scale_degree", None)
    octave_offset = int(getattr(ev, "octave_offset", 0) or 0)

    if role == "drums":
        if midi_note is not None:
            return max(35, min(81, int(midi_note)))
        return max(35, min(81, 36 + int(scale_degree or 0)))

    tonic_pc = _ROOT_TO_PC.get(ctx.key.strip(), _ROOT_TO_PC.get(ctx.key.strip()[:1].upper(), 0))

    if midi_note is not None:
        pitch = _motif_fold_to_bounds(int(midi_note) + octave_offset * 12, low, high)
    else:
        deg = int(scale_degree or 0)
        n_scale = max(1, len(scale_ivs))
        oct_shift, deg_idx = divmod(deg, n_scale)
        if role == "bass":
            base_oct = max(1, min(3, spec.octave if spec.octave is not None else 2))
            if deg == 0:
                raw_pitch = (base_oct + 1 + octave_offset) * 12 + active_chord.bass_pc
            else:
                raw_pitch = (base_oct + 1 + oct_shift + octave_offset) * 12 + active_chord.root_pc + scale_ivs[deg_idx]
        else:
            if role == "lead":
                default_oct = 5 if tonic_pc <= 5 else 4
                base_oct = max(3, min(5, spec.octave if spec.octave is not None else default_oct))
            else:
                base_oct = max(3, min(5, spec.octave if spec.octave is not None else 4))
            raw_pitch = (base_oct + 1 + oct_shift + octave_offset) * 12 + tonic_pc + scale_ivs[deg_idx]
        pitch = _motif_fold_to_bounds(raw_pitch, low, high)

    # Guard against sustained strong-beat minor-2nd/tritone clashes against active bar chord
    is_strong = abs(beat_in_bar - round(beat_in_bar)) < 1e-6
    chord_pcs = active_chord.pitch_classes()
    if is_strong and duration_beats > 0.5 + 1e-9 and _motif_has_hard_clash(pitch % 12, chord_pcs):
        chord_set = {c % 12 for c in chord_pcs}
        candidates = [p for p in range(low, high + 1) if (p % 12) in chord_set]
        if candidates:
            pitch = min(candidates, key=lambda p: (abs(p - pitch), p))

    return pitch


def _motif_apply_register_lift(
    pitch: int,
    *,
    role: str,
    target_lift: int,
    scale_pcs: Sequence[int],
) -> int:
    """Lift pitch upward into higher register while staying safely inside role bounds."""
    if role == "drums" or target_lift <= 0:
        return pitch
    low, high = _MOTIF_ROLE_BOUNDS.get(role, (48, 79))
    for delta in (target_lift, 7, 5, 4, 3, 2):
        if delta > target_lift:
            continue
        cand = pitch + delta
        if low <= cand <= high:
            # Prefer a scale-consistent pitch near cand if target_lift != 12
            if delta == 12 or not scale_pcs or (cand % 12) in scale_pcs:
                return cand
            scale_near = [p for p in range(max(pitch + 1, cand - 2), min(high, cand + 2) + 1) if (p % 12) in scale_pcs]
            if scale_near:
                return min(scale_near, key=lambda p: abs(p - cand))
            return cand
    return min(high, max(low, pitch))


def _select_section_motif_events(
    sorted_events: Sequence[Any],
    *,
    eff_sec_type: str,
    cycle_beats: float,
) -> List[Any]:
    """Select motif events with section-aware density & call-and-response phrasing."""
    n = len(sorted_events)
    if n <= 1:
        return list(sorted_events)

    if eff_sec_type in ("chorus", "drop", "solo", "bridge", "variation"):
        return list(sorted_events)

    if eff_sec_type == "verse":
        # Call-and-response thinning: keep opening call phrase + extra breathing rest space
        half_cut = cycle_beats * 0.52
        call_events = [e for e in sorted_events if float(e.beat) < half_cut]
        if 1 <= len(call_events) < n:
            if len(call_events) <= int(math.ceil(n * 0.72)):
                return call_events
            # Trim weakest non-first event so Verse clearly breathes below Chorus
            trimmed = list(call_events)
            while len(trimmed) > max(1, int(math.floor(n * 0.65))):
                drop_i = min(range(1, len(trimmed)), key=lambda i: (trimmed[i].velocity, -trimmed[i].beat))
                trimmed.pop(drop_i)
            return trimmed
        # Fallback when all motif events sit in one half: keep alternating events
        alt = [e for idx, e in enumerate(sorted_events) if idx % 2 == 0]
        return alt if len(alt) < n else list(sorted_events[:-1])

    if eff_sec_type in ("intro", "outro", "breakdown"):
        # Sparse thematic foreshadowing / resolution (~35-50% of events)
        target = max(1, min(n - 1, int(math.ceil(n * 0.45))))
        strong = [e for e in sorted_events if abs(float(e.beat) - round(float(e.beat))) < 1e-6]
        picked: List[Any] = strong[:target]
        if len(picked) < target:
            for e in sorted_events:
                if e not in picked:
                    picked.append(e)
                if len(picked) >= target:
                    break
        picked.sort(key=lambda e: float(e.beat))
        return picked

    if eff_sec_type in ("pre_chorus", "buildup"):
        target = max(1, min(n, int(math.ceil(n * 0.80))))
        return list(sorted_events[:target])

    return list(sorted_events)


def _compose_custom_motif_section(
    *,
    motif: Any,
    role: str,
    spec: TrackSpec,
    ctx: ScorePlanExecutionContext,
    clock: MasterGrooveClock,
    section_start_tick: int,
    section_start_bar: int,
    bars: int,
    eff_sec_type: str,
    sec_name: str,
    section_occurrence: int,
    is_final_chorus: bool,
    energy: float,
    rng: random.Random,
    allowed_pcs: Optional[Sequence[int]] = None,
) -> Tuple[List[PhraseNote], List[MIDIControlEvent]]:
    """Realize a verified ``TrackMotifV1`` across a section with musical development & articulations."""
    tpb = clock.ticks_per_beat
    beats_per_bar = clock.beats_per_bar
    motif_bars = max(1, int(getattr(motif, "bars", 2) or 2))
    cycle_beats = float(motif_bars) * beats_per_bar
    sorted_events = sorted(list(getattr(motif, "events", []) or []), key=lambda e: (float(e.beat), -int(e.velocity)))
    if not sorted_events:
        return [], []

    selected = _select_section_motif_events(
        sorted_events,
        eff_sec_type=eff_sec_type,
        cycle_beats=cycle_beats,
    )
    if not selected:
        return [], []

    scale_ivs = _motif_scale_intervals(ctx)
    tonic_pc = _ROOT_TO_PC.get(ctx.key.strip(), _ROOT_TO_PC.get(ctx.key.strip()[:1].upper(), 0))
    scale_pcs = tuple((tonic_pc + iv) % 12 for iv in scale_ivs)
    allowed_set = {pc % 12 for pc in allowed_pcs} if allowed_pcs else None

    # Pre-compute expected translate_and_express gate ratio so legato/staccato durations stay exact
    idiom = get_genre_articulation(ctx.genre)
    physics = classify_instrument_physics(spec.instrument, spec.gm_program)
    if role == "bass":
        expected_gate = idiom.bass_gate_ratio
        if physics.envelope_class == "bowed_string" and idiom.choke_chords:
            expected_gate = min(expected_gate, 0.58)
    elif role == "lead":
        expected_gate = idiom.lead_gate_ratio
    elif role == "drums":
        expected_gate = 1.0
    else:
        expected_gate = idiom.chord_gate_ratio
        if physics.envelope_class == "bowed_string" and idiom.choke_chords:
            expected_gate = min(expected_gate, 0.52)
    expected_gate = max(0.35, float(expected_gate))

    ms_per_tick = 60000.0 / (max(30.0, float(ctx.bpm)) * float(tpb))
    sec_total_beats = float(bars) * beats_per_bar
    channel = GM_DRUM_CHANNEL if role == "drums" else spec.midi_channel
    low, high = _MOTIF_ROLE_BOUNDS.get(role, (48, 79))

    # Section dynamics & register policy
    vel_mult = 1.0
    vel_add = 0
    register_lift = 0
    if eff_sec_type in ("chorus", "drop"):
        vel_mult = 1.04
        if is_final_chorus:
            vel_add = 10
            if role == "lead":
                register_lift = 12
    elif eff_sec_type == "verse":
        vel_mult = 0.86
    elif eff_sec_type == "solo":
        vel_mult = 1.06
        vel_add = 6
        register_lift = 12 if role != "bass" else 5
    elif eff_sec_type in ("bridge", "variation"):
        vel_mult = 0.96
        register_lift = 5
    elif eff_sec_type in ("intro", "outro"):
        vel_mult = 0.78
    elif eff_sec_type == "breakdown":
        vel_mult = 0.74
    elif eff_sec_type in ("pre_chorus", "buildup"):
        vel_mult = 0.94

    # Tile selected motif events across section bars
    staged: List[Tuple[float, float, int, int, str, int, float]] = []
    # tuple: (abs_beat_in_sec, dur_beats, pitch, velocity, articulation, abs_bar, beat_in_bar)
    num_cycles = int(math.ceil(float(bars) / float(motif_bars)))

    for cyc in range(num_cycles):
        cyc_start_beat = float(cyc * motif_bars) * beats_per_bar
        for ev_idx, ev in enumerate(selected):
            rel_beat = float(ev.beat)
            if rel_beat >= cycle_beats - 1e-6:
                continue

            # Subtle rhythmic contrast in Bridge / Solo on alternate interior events
            if eff_sec_type in ("bridge", "solo", "variation") and ev_idx % 2 == 1 and role != "drums":
                cand_rel = rel_beat + 0.25
                bar_end_rel = (math.floor(rel_beat / beats_per_bar) + 1.0) * beats_per_bar
                if cand_rel < bar_end_rel - 0.125 and cand_rel < cycle_beats - 0.125:
                    rel_beat = cand_rel

            abs_beat_in_sec = cyc_start_beat + rel_beat
            if abs_beat_in_sec >= sec_total_beats - 1e-6:
                continue

            dur_beats = min(float(ev.duration), max(0.125, sec_total_beats - abs_beat_in_sec))
            bar_offset = int(abs_beat_in_sec // beats_per_bar)
            abs_bar = section_start_bar + bar_offset
            beat_in_bar = abs_beat_in_sec - float(bar_offset) * beats_per_bar
            active_chord = ctx.chord_for_bar(abs_bar)

            pitch = _motif_resolve_pitch_for_bar(
                ev,
                role=role,
                spec=spec,
                ctx=ctx,
                active_chord=active_chord,
                scale_ivs=scale_ivs,
                beat_in_bar=beat_in_bar,
                duration_beats=dur_beats,
            )

            # Apply section-aware register lift (Solo / Bridge / Final Chorus safe octave lift)
            if register_lift > 0 and role != "drums":
                if is_final_chorus and eff_sec_type in ("chorus", "drop"):
                    if pitch + 12 <= high:
                        pitch = pitch + 12
                else:
                    pitch = _motif_apply_register_lift(
                        pitch,
                        role=role,
                        target_lift=register_lift,
                        scale_pcs=scale_pcs,
                    )

            # Respect Ethiopian qenet pitch classes if active
            if allowed_set is not None and role != "drums" and (pitch % 12) not in allowed_set:
                q_cands = [p for p in range(low, high + 1) if (p % 12) in allowed_set]
                if q_cands:
                    pitch = min(q_cands, key=lambda p: abs(p - pitch))

            # Pre-chorus / buildup crescendo ramp across section
            ramp = 1.0
            if eff_sec_type in ("pre_chorus", "buildup") and bars > 1:
                ramp = 0.90 + 0.16 * (float(bar_offset) / float(max(1, bars - 1)))

            art = str(getattr(ev, "articulation", "normal") or "normal")
            base_vel = int(round(int(ev.velocity) * vel_mult * ramp * (0.90 + 0.15 * max(0.25, energy)))) + vel_add
            if art == "accent":
                base_vel += 15
            vel = max(1, min(127, base_vel + rng.randint(-2, 2)))

            staged.append((abs_beat_in_sec, dur_beats, pitch, vel, art, abs_bar, beat_in_bar))

    if not staged:
        return [], []

    # Outro resolution: lengthen final note gently toward chord root
    if eff_sec_type == "outro" and role != "drums":
        last = staged[-1]
        outro_chord = ctx.chord_for_bar(last[5])
        root_cands = [p for p in range(low, high + 1) if (p % 12) == outro_chord.root_pc]
        resolved_pitch = min(root_cands, key=lambda p: abs(p - last[2])) if root_cands else last[2]
        resolved_dur = min(max(last[1], 1.5), max(0.25, sec_total_beats - last[0]))
        staged[-1] = (last[0], resolved_dur, resolved_pitch, max(40, last[3] - 4), "legato", last[5], last[6])

    notes: List[PhraseNote] = []
    cc_events: List[MIDIControlEvent] = []
    portamento_on = False
    prev_pitch: Optional[int] = None

    for idx, (abs_beat_in_sec, dur_beats, pitch, vel, art, abs_bar, beat_in_bar) in enumerate(staged):
        bar_offset = abs_bar - section_start_bar
        bar_start_tick = section_start_tick + bar_offset * clock.ticks_per_bar
        st = clock.resolve_tick(
            bar_start_tick,
            beat_in_bar,
            role="drums" if role == "drums" else role,
            jitter=False,
        )
        raw_dur_ticks = max(60, int(round(dur_beats * tpb)))

        next_start_tick: Optional[int] = None
        if idx + 1 < len(staged):
            nxt = staged[idx + 1]
            nxt_bar_off = nxt[5] - section_start_bar
            nxt_bar_start = section_start_tick + nxt_bar_off * clock.ticks_per_bar
            next_start_tick = clock.resolve_tick(
                nxt_bar_start,
                nxt[6],
                role="drums" if role == "drums" else role,
                jitter=False,
            )

        # Articulation shaping
        if art == "legato":
            target_dur = raw_dur_ticks
            if next_start_tick is not None and next_start_tick > st + 40:
                target_dur = max(target_dur, next_start_tick - st)
            dur_ticks = max(60, int(round(target_dur / expected_gate)))
        elif art == "staccato":
            dur_ticks = max(45, int(round(raw_dur_ticks * 0.55)))
        elif art == "glide":
            dur_ticks = max(60, int(round(raw_dur_ticks * 1.0 / expected_gate)))
        else:
            dur_ticks = raw_dur_ticks

        is_accent = art == "accent" or (abs(beat_in_bar) < 1e-6)
        notes.append(
            PhraseNote(
                pitch=pitch,
                start_tick=st,
                duration_ticks=dur_ticks,
                velocity=vel,
                channel=channel,
                bar_1based=abs_bar,
                beat_in_bar=beat_in_bar,
                is_accent=is_accent,
                is_phrase_start=(idx == 0),
                is_phrase_end=(idx == len(staged) - 1),
                is_chord_change=(abs(beat_in_bar) < 1e-6),
                slide_from_semitones=0,
            )
        )

        # Glide articulation -> CC65=127 (Portamento On), CC5=44 (Portamento Time), smooth pitchwheel approach
        if role != "drums":
            if art == "glide":
                cc_events.append(MIDIControlEvent(max(0, st - 8), channel, "cc", 65, 127))
                cc_events.append(MIDIControlEvent(max(0, st - 6), channel, "cc", 5, 44))
                portamento_on = True

                # Smooth cosine pitchwheel approach (GM +/- 2 semitones = +/- 8192)
                if prev_pitch is not None and prev_pitch != pitch:
                    semi_delta = max(-2, min(2, prev_pitch - pitch))
                else:
                    semi_delta = -2
                bend_start = max(-8192, min(8191, int(semi_delta * 4096)))
                slide_ms = 140.0
                slide_ticks = min(max(30, int(raw_dur_ticks * 0.45)), max(30, int(round(slide_ms / max(0.01, ms_per_tick)))))
                n_steps = 6
                for step_i in range(n_steps + 1):
                    t_pt = st + int(round((slide_ticks * step_i) / float(n_steps)))
                    if step_i == n_steps:
                        pw_val = 0
                    else:
                        frac = 0.5 * (1.0 + math.cos(math.pi * step_i / float(n_steps)))
                        pw_val = max(-8192, min(8191, int(round(bend_start * frac))))
                    cc_events.append(MIDIControlEvent(t_pt, channel, "pitchwheel", 0, pw_val))
            elif portamento_on:
                cc_events.append(MIDIControlEvent(max(0, st - 4), channel, "cc", 65, 0))
                portamento_on = False

        prev_pitch = pitch

    if portamento_on and notes and role != "drums":
        last_n = notes[-1]
        cc_events.append(MIDIControlEvent(last_n.start_tick + int(last_n.duration_ticks * expected_gate), channel, "cc", 65, 0))

    return notes, cc_events


def _build_drum_tracks(
    spec: TrackSpec,
    arrangement: Arrangement,
    ctx: ScorePlanExecutionContext,
    clock: MasterGrooveClock,
    rng: random.Random,
    *,
    anchor_fallbacks: Optional[Dict[int, int]] = None,
    custom_motif: Optional[Any] = None,
) -> List[MidiTrack]:
    all_kit: List[PhraseNote] = []
    all_kebero: List[PhraseNote] = []
    bd_bars = [c.bar for c in ctx.cue_points if c.cue_type == "breakdown"]
    fallbacks = anchor_fallbacks or {}

    bar_cursor = 1
    ethio_mode = is_ethiopian_genre(ctx.genre)
    use_ethio_sot_drums = ethio_mode and not spec.pattern_hint and ctx.genre in ("ethiopian_traditional", "eskista")
    sec_occ_counts: Dict[str, int] = {}
    for sec_idx, section in enumerate(arrangement.sections):
        sec_name = ctx.section_names[sec_idx] if sec_idx < len(ctx.section_names) else section.section_type.value
        sec_type = section.section_type.value
        eff_sec_type = _effective_section_type(sec_type, sec_name)
        occ = sec_occ_counts.get(eff_sec_type, 0)
        sec_occ_counts[eff_sec_type] = occ + 1
        sec_start_tick = (bar_cursor - 1) * clock.ticks_per_bar
        if spec.is_active_in_section(sec_name, sec_type):
            sec_energy = float(getattr(section.config, "energy_level", 0.7))
            if custom_motif is not None:
                is_final_ch = eff_sec_type in ("chorus", "drop") and ("final" in sec_name.lower() or occ >= 2)
                kit_sec, _ = _compose_custom_motif_section(
                    motif=custom_motif,
                    role="drums",
                    spec=spec,
                    ctx=ctx,
                    clock=clock,
                    section_start_tick=sec_start_tick,
                    section_start_bar=bar_cursor,
                    bars=section.bars,
                    eff_sec_type=eff_sec_type,
                    sec_name=sec_name,
                    section_occurrence=occ,
                    is_final_chorus=is_final_ch,
                    energy=sec_energy,
                    rng=rng,
                )
                keb_sec = []
            elif use_ethio_sot_drums:
                kit_sec, keb_sec = compose_ethio_drums(
                    genre=ctx.genre,
                    clock=clock,
                    section_start_tick=sec_start_tick,
                    section_start_bar=bar_cursor,
                    bars=section.bars,
                    energy=sec_energy,
                    density=spec.density,
                    avoid_drums=ctx.avoid_drums,
                    breakdown_bars=bd_bars,
                    rng=rng,
                )
            else:
                kit_sec, keb_sec = compose_drum_section(
                    genre=ctx.genre,
                    clock=clock,
                    section_start_tick=sec_start_tick,
                    section_start_bar=bar_cursor,
                    bars=section.bars,
                    energy=sec_energy,
                    density=spec.density,
                    avoid_drums=ctx.avoid_drums,
                    breakdown_bars=bd_bars,
                    rng=rng,
                    pattern_hint=spec.pattern_hint,
                    runtime_spec=ctx.genre_pack_spec,
                    section_type=eff_sec_type,
                    section_occurrence=occ,
                    is_duet_mode=ctx.is_duet_mode,
                    bar_tensions=[ctx.tension_at_bar(bar_cursor + b) for b in range(section.bars)],
                )
            all_kit.extend(kit_sec)
            all_kebero.extend(keb_sec)
        elif fallbacks.get(sec_idx) == spec.index:
            kit_sec, keb_sec = _compose_soft_drum_anchor(
                genre=ctx.genre,
                clock=clock,
                section_start_tick=sec_start_tick,
                section_start_bar=bar_cursor,
                bars=section.bars,
                avoid_drums=ctx.avoid_drums,
                rng=rng,
            )
            all_kit.extend(kit_sec)
            all_kebero.extend(keb_sec)
        bar_cursor += section.bars

    # Inject bar-aligned cue points (fill, build, drop) on the exact same MasterGrooveClock!
    # Strictly enforce ctx.avoid_drums AND never inject Western rock kit fills/snares/kicks/toms
    # in orchestral genres (orchestral cues use melodic GM 47 timpani swells & CC11 rides!).
    avoid_set = {_norm_token(d) for d in ctx.avoid_drums}
    is_orchestral = _is_orchestral_genre(ctx.genre)

    def _drum_pitch_allowed(pitch: int) -> bool:
        if "drums" in avoid_set:
            return False
        if pitch in (35, 36):
            return not (is_orchestral or "kick" in avoid_set or "bass_drum" in avoid_set)
        if pitch in (38, 40):
            return not (is_orchestral or "snare" in avoid_set or "snare_drum" in avoid_set)
        if pitch in (37, 39):
            return not (is_orchestral or "snare" in avoid_set or "clap" in avoid_set or "rim" in avoid_set or "rimshot" in avoid_set)
        if pitch in (42, 44, 46):
            return not (is_orchestral or "hihat" in avoid_set or "hi_hat" in avoid_set or "hats" in avoid_set or "open_hihat" in avoid_set or "hihat_roll" in avoid_set)
        if pitch in (41, 43, 45, 47, 48, 50):
            return not (is_orchestral or "tom" in avoid_set or "toms" in avoid_set)
        if pitch in (49, 55, 57):
            return not ("crash" in avoid_set or "cymbal" in avoid_set)
        if pitch in (51, 59):
            return not ("ride" in avoid_set or "cymbal" in avoid_set)
        return True

    if ctx.genre != "ethiopian_traditional" and "drums" not in avoid_set:
        for cue in ctx.cue_points:
            bar_start = (cue.bar - 1) * clock.ticks_per_bar
            if cue.cue_type == "fill":
                fill_pitches = [38, 48, 45, 43, 38, 45, 43, 38]
                for step_i, fp in enumerate(fill_pitches):
                    if not _drum_pitch_allowed(fp):
                        continue
                    beat = 2.0 + step_i * 0.25
                    if beat >= clock.beats_per_bar:
                        break
                    st = clock.resolve_tick(bar_start, beat, role="drums", limb="snare", jitter=True)
                    v = max(48, min(122, int((62 + step_i * 6) * (0.65 + 0.45 * cue.intensity))))
                    all_kit.append(PhraseNote(fp, st, TICKS_PER_16TH, v, GM_DRUM_CHANNEL, cue.bar, beat))
            elif cue.cue_type == "build":
                if is_orchestral:
                    # Orchestral suspended cymbal swell on build (never rock snare roll!)
                    cym = GM_DRUM_NOTES.get("crash", 49)
                    if _drum_pitch_allowed(cym):
                        st = clock.resolve_tick(bar_start, max(0.0, clock.beats_per_bar - 1.0), role="drums", limb="crash", jitter=False)
                        v = max(56, min(114, int(86 * (0.65 + 0.40 * cue.intensity))))
                        all_kit.append(PhraseNote(cym, st, TICKS_PER_BEAT, v, GM_DRUM_CHANNEL, cue.bar, max(0.0, clock.beats_per_bar - 1.0)))
                else:
                    for step_i in range(12):
                        if not _drum_pitch_allowed(38):
                            break
                        beat = 1.0 + step_i * 0.25
                        if beat >= clock.beats_per_bar:
                            break
                        st = clock.resolve_tick(bar_start, beat, role="drums", limb="snare", jitter=True)
                        v = max(42, min(124, int((48 + step_i * 6) * (0.65 + 0.45 * cue.intensity))))
                        all_kit.append(PhraseNote(38, st, TICKS_PER_16TH, v, GM_DRUM_CHANNEL, cue.bar, beat))
            elif cue.cue_type == "drop":
                st = clock.resolve_tick(bar_start, 0.0, role="drums", limb="kick", jitter=False)
                crash_pitch = GM_DRUM_NOTES.get("crash", 49)
                if _drum_pitch_allowed(crash_pitch):
                    crash_v = max(72, min(124, int(92 * (0.7 + 0.35 * cue.intensity))))
                    all_kit.append(PhraseNote(crash_pitch, st, TICKS_PER_BEAT, crash_v, GM_DRUM_CHANNEL, cue.bar, 0.0))
                if _drum_pitch_allowed(36):
                    kick_v = max(92, min(127, int(112 * (0.75 + 0.25 * cue.intensity))))
                    all_kit.append(PhraseNote(36, st, TICKS_PER_8TH, kick_v, GM_DRUM_CHANNEL, cue.bar, 0.0))

    # Deduplicate overlapping identical drum hits within 15 ticks
    dedup_kit: List[PhraseNote] = []
    seen_kit: Dict[Tuple[int, int], PhraseNote] = {}
    for n in sorted(all_kit, key=lambda x: (x.start_tick, -x.velocity)):
        k = (n.start_tick // 20, n.pitch)
        if k not in seen_kit:
            seen_kit[k] = n
            dedup_kit.append(n)

    # Always name the main kit clearly (if Gemma 4 named the drum track 'kebero' in ethio_jazz,
    # keep the acoustic jazz kit track distinct from the procedural kebero percussion stem).
    kit_name = spec.track_name or "Drums: kit"
    if ctx.genre == "ethio_jazz" and "kebero" in kit_name.lower():
        kit_name = "Drums: jazz_kit"

    tracks: List[MidiTrack] = []
    if dedup_kit or not all_kebero:
        tracks.append(
            build_expressive_midi_track(dedup_kit, [], track_name=kit_name, channel=GM_DRUM_CHANNEL, program=None)
        )
    if all_kebero:
        tracks.append(
            build_expressive_midi_track(
                all_kebero, [], track_name="Percussion: kebero", channel=GM_DRUM_CHANNEL, program=None
            )
        )
    return tracks


def _track_filter_cutoff(ctx: ScorePlanExecutionContext) -> Optional[float]:
    if ctx.mastering.get("brightness_target") is not None:
        try:
            return max(0.0, min(1.0, float(ctx.mastering["brightness_target"])))
        except (TypeError, ValueError):
            pass
    if ctx.filter_cutoff_by_bar:
        return sum(ctx.filter_cutoff_by_bar) / float(len(ctx.filter_cutoff_by_bar))
    return None


def _build_timpani_track(
    spec: TrackSpec,
    arrangement: Arrangement,
    ctx: ScorePlanExecutionContext,
    clock: MasterGrooveClock,
    rng: random.Random,
) -> MidiTrack:
    """Build a tuned melodic GM 47 Timpani track (NEVER Ch 9 rock drum kit)."""
    cues_by_bar: Dict[int, List[Tuple[str, float]]] = {}
    for cue in ctx.cue_points:
        cues_by_bar.setdefault(cue.bar, []).append((cue.cue_type, cue.intensity))

    raw_notes: List[PhraseNote] = []
    bar_cursor = 1
    for sec_idx, section in enumerate(arrangement.sections):
        sec_name = ctx.section_names[sec_idx] if sec_idx < len(ctx.section_names) else section.section_type.value
        sec_type = section.section_type.value
        eff_sec_type = _effective_section_type(sec_type, sec_name)
        sec_start_tick = (bar_cursor - 1) * clock.ticks_per_bar
        if spec.is_active_in_section(sec_name, sec_type):
            sec_energy = float(getattr(section.config, "energy_level", 0.7))
            bar_root_pcs = [ctx.chord_for_bar(bar_cursor + b_off).bass_pc for b_off in range(section.bars)]
            bar_tensions = [ctx.tension_at_bar(bar_cursor + b_off) for b_off in range(section.bars)]
            raw_notes.extend(
                compose_timpani_section(
                    key=ctx.key,
                    clock=clock,
                    section_start_tick=sec_start_tick,
                    section_start_bar=bar_cursor,
                    bars=section.bars,
                    bar_root_pcs=bar_root_pcs,
                    energy=sec_energy,
                    density=spec.density,
                    channel=spec.midi_channel,
                    section_type=eff_sec_type,
                    cue_types_by_bar=cues_by_bar,
                    bar_tensions=bar_tensions,
                    rng=rng,
                )
            )
        bar_cursor += section.bars

    translated, cc_events = translate_and_express(
        raw_notes,
        role="percussion",
        instrument="timpani",
        gm_program=47,
        genre=ctx.genre,
        bpm=ctx.bpm,
        channel=spec.midi_channel,
        tension_by_bar=ctx.tension_by_bar,
        filter_cutoff=_track_filter_cutoff(ctx),
    )
    return build_expressive_midi_track(
        translated,
        cc_events,
        track_name=spec.track_name or "Percussion: timpani",
        channel=spec.midi_channel,
        program=47,
    )


def _build_bass_track(
    spec: TrackSpec,
    arrangement: Arrangement,
    ctx: ScorePlanExecutionContext,
    clock: MasterGrooveClock,
    rng: random.Random,
    *,
    anchor_fallbacks: Optional[Dict[int, int]] = None,
    custom_motif: Optional[Any] = None,
) -> MidiTrack:
    octave = max(1, min(3, spec.octave if spec.octave is not None else 2))
    bd_bars = [c.bar for c in ctx.cue_points if c.cue_type == "breakdown"]
    drop_bars = [c.bar for c in ctx.cue_points if c.cue_type == "drop"]
    fallbacks = anchor_fallbacks or {}
    raw_notes: List[PhraseNote] = []
    motif_cc_events: List[MIDIControlEvent] = []

    bar_cursor = 1
    ethio_mode = is_ethiopian_genre(ctx.genre) or bool(ctx.qenet)
    active_qenet = ctx.qenet or (select_qenet(ctx.genre, ctx.mode) if ethio_mode else None)
    use_ethio_sot_bass = is_ethiopian_genre(ctx.genre) and bool(active_qenet) and not spec.pattern_hint and ctx.genre in ("ethiopian_traditional", "eskista")
    sec_occ_counts: Dict[str, int] = {}
    for sec_idx, section in enumerate(arrangement.sections):
        sec_name = ctx.section_names[sec_idx] if sec_idx < len(ctx.section_names) else section.section_type.value
        sec_type = section.section_type.value
        eff_sec_type = _effective_section_type(sec_type, sec_name)
        occ = sec_occ_counts.get(eff_sec_type, 0)
        sec_occ_counts[eff_sec_type] = occ + 1
        sec_start_tick = (bar_cursor - 1) * clock.ticks_per_bar
        if spec.is_active_in_section(sec_name, sec_type):
            if custom_motif is not None:
                is_final_ch = eff_sec_type in ("chorus", "drop") and ("final" in sec_name.lower() or occ >= 2)
                m_notes, m_ccs = _compose_custom_motif_section(
                    motif=custom_motif,
                    role="bass",
                    spec=spec,
                    ctx=ctx,
                    clock=clock,
                    section_start_tick=sec_start_tick,
                    section_start_bar=bar_cursor,
                    bars=section.bars,
                    eff_sec_type=eff_sec_type,
                    sec_name=sec_name,
                    section_occurrence=occ,
                    is_final_chorus=is_final_ch,
                    energy=float(getattr(section.config, "energy_level", 0.7)),
                    rng=rng,
                )
                raw_notes.extend(m_notes)
                motif_cc_events.extend(m_ccs)
            elif use_ethio_sot_bass and active_qenet:
                bar_root_pcs = [ctx.chord_for_bar(bar_cursor + b_off).bass_pc for b_off in range(section.bars)]
                raw_notes.extend(
                    compose_ethio_bass(
                        genre=ctx.genre,
                        key=ctx.key,
                        qenet=active_qenet,
                        clock=clock,
                        section_start_tick=sec_start_tick,
                        section_start_bar=bar_cursor,
                        bars=section.bars,
                        bar_root_pcs=bar_root_pcs,
                        energy=float(getattr(section.config, "energy_level", 0.7)),
                        channel=spec.midi_channel,
                        breakdown_bars=bd_bars,
                        rng=rng,
                    )
                )
            else:
                bar_triads = []
                for b_off in range(section.bars):
                    ch = ctx.chord_for_bar(bar_cursor + b_off)
                    t_iv, f_iv = ch.third_and_fifth()
                    bar_triads.append((ch.bass_pc, t_iv, f_iv))
                raw_notes.extend(
                    compose_bass_section(
                        genre=ctx.genre,
                        clock=clock,
                        section_start_tick=sec_start_tick,
                        section_start_bar=bar_cursor,
                        bars=section.bars,
                        bar_roots_and_thirds=bar_triads,
                        octave=octave,
                        energy=float(getattr(section.config, "energy_level", 0.7)),
                        density=spec.density,
                        channel=spec.midi_channel,
                        breakdown_bars=bd_bars,
                        drop_bars=drop_bars,
                        rng=rng,
                        pattern_hint=spec.pattern_hint,
                        runtime_spec=ctx.genre_pack_spec,
                        section_type=eff_sec_type,
                        section_occurrence=occ,
                        is_duet_mode=ctx.is_duet_mode,
                        bar_tensions=[ctx.tension_at_bar(bar_cursor + b) for b in range(section.bars)],
                    )
                )
        elif fallbacks.get(sec_idx) == spec.index:
            bar_root_pcs = [ctx.chord_for_bar(bar_cursor + b_off).bass_pc for b_off in range(section.bars)]
            raw_notes.extend(
                _compose_soft_bass_anchor(
                    clock=clock,
                    section_start_tick=sec_start_tick,
                    section_start_bar=bar_cursor,
                    bars=section.bars,
                    bar_root_pcs=bar_root_pcs,
                    octave=octave,
                    channel=spec.midi_channel,
                    rng=rng,
                )
            )
        bar_cursor += section.bars

    allowed_pcs = qenet_pitch_classes(ctx.key, active_qenet) if (ethio_mode and active_qenet) else None
    if allowed_pcs:
        allowed_set = set(allowed_pcs)
        for n in raw_notes:
            if (n.pitch % 12) not in allowed_set:
                candidates = [p for p in range(max(28, n.pitch - 6), min(64, n.pitch + 7)) if (p % 12) in allowed_set]
                if candidates:
                    n.pitch = min(candidates, key=lambda p: abs(p - n.pitch))
    translated, cc_events = translate_and_express(
        raw_notes,
        role="bass",
        instrument=spec.instrument,
        gm_program=spec.gm_program,
        genre=ctx.genre,
        bpm=ctx.bpm,
        channel=spec.midi_channel,
        allowed_pitch_classes=allowed_pcs,
        tension_by_bar=ctx.tension_by_bar,
        filter_cutoff=_track_filter_cutoff(ctx),
    )
    if motif_cc_events:
        cc_events.extend(motif_cc_events)
    return build_expressive_midi_track(
        translated,
        cc_events,
        track_name=spec.track_name or "Bass",
        channel=spec.midi_channel,
        program=spec.gm_program,
    )


def _build_harmonic_track(
    spec: TrackSpec,
    arrangement: Arrangement,
    ctx: ScorePlanExecutionContext,
    clock: MasterGrooveClock,
    rng: random.Random,
    *,
    anchor_fallbacks: Optional[Dict[int, int]] = None,
    custom_motif: Optional[Any] = None,
) -> MidiTrack:
    octave = max(3, min(5, spec.octave if spec.octave is not None else 3))
    inst_tok = _norm_token(spec.instrument)
    hint_tok = _norm_token(spec.pattern_hint or "")
    is_pfunk_skank = "pfunk_skank" in hint_tok or (ctx.genre == "g_funk" and "clavinet" in inst_tok)
    is_ostinato = any(k in inst_tok for k in ("krar", "begena", "harp", "banjo", "sitar")) or (
        ctx.genre in ("ethio_jazz", "ethiopian_traditional", "eskista") and "guitar" in inst_tok
    )
    fallbacks = anchor_fallbacks or {}

    # Voice-lead the ENTIRE song's chord sequence continuously via HarmonicBrain / GenrePack v1!
    all_symbols = [ctx.chord_for_bar(b).symbol for b in range(1, ctx.total_bars + 1)]
    all_voicings = voice_lead_chord_sequence(
        all_symbols,
        key=ctx.key,
        genre=ctx.genre,
        octave=octave,
        max_polyphony=ctx.max_polyphony,
        runtime_spec=ctx.genre_pack_spec,
    )

    raw_notes: List[PhraseNote] = []
    motif_cc_events: List[MIDIControlEvent] = []
    bar_cursor = 1
    ethio_mode = is_ethiopian_genre(ctx.genre) or bool(ctx.qenet)
    active_qenet = ctx.qenet or (select_qenet(ctx.genre, ctx.mode) if ethio_mode else None)
    is_ethio_lyre = "krar" in inst_tok or "begena" in inst_tok
    allowed_pcs = qenet_pitch_classes(ctx.key, active_qenet) if (ethio_mode and active_qenet and is_ethio_lyre) else None
    use_ethio_keys_bed = is_ethiopian_genre(ctx.genre) and not spec.pattern_hint and ctx.genre in ("ethiopian_traditional", "eskista")
    sec_occ_counts: Dict[str, int] = {}

    for sec_idx, section in enumerate(arrangement.sections):
        sec_name = ctx.section_names[sec_idx] if sec_idx < len(ctx.section_names) else section.section_type.value
        sec_type = section.section_type.value
        eff_sec_type = _effective_section_type(sec_type, sec_name)
        occ = sec_occ_counts.get(eff_sec_type, 0)
        sec_occ_counts[eff_sec_type] = occ + 1
        sec_start_tick = (bar_cursor - 1) * clock.ticks_per_bar
        sec_voicings = all_voicings[bar_cursor - 1 : bar_cursor - 1 + section.bars]
        if spec.is_active_in_section(sec_name, sec_type):
            sec_energy = float(getattr(section.config, "energy_level", 0.65))
            if custom_motif is not None:
                is_final_ch = eff_sec_type in ("chorus", "drop") and ("final" in sec_name.lower() or occ >= 2)
                m_notes, m_ccs = _compose_custom_motif_section(
                    motif=custom_motif,
                    role=spec.role if spec.role in ("keys", "pad") else "keys",
                    spec=spec,
                    ctx=ctx,
                    clock=clock,
                    section_start_tick=sec_start_tick,
                    section_start_bar=bar_cursor,
                    bars=section.bars,
                    eff_sec_type=eff_sec_type,
                    sec_name=sec_name,
                    section_occurrence=occ,
                    is_final_chorus=is_final_ch,
                    energy=sec_energy,
                    rng=rng,
                    allowed_pcs=allowed_pcs,
                )
                raw_notes.extend(m_notes)
                motif_cc_events.extend(m_ccs)
            elif ethio_mode and active_qenet and is_ethio_lyre:
                raw_notes.extend(
                    compose_ethio_krar(
                        genre=ctx.genre,
                        key=ctx.key,
                        qenet=active_qenet,
                        clock=clock,
                        section_start_tick=sec_start_tick,
                        section_start_bar=bar_cursor,
                        bars=section.bars,
                        energy=sec_energy,
                        channel=spec.midi_channel,
                        rng=rng,
                    )
                )
            elif use_ethio_keys_bed:
                raw_notes.extend(
                    compose_ethio_keys_bed(
                        clock=clock,
                        section_start_tick=sec_start_tick,
                        section_start_bar=bar_cursor,
                        bars=section.bars,
                        bar_voicings=sec_voicings,
                        energy=sec_energy,
                        channel=spec.midi_channel,
                        rng=rng,
                    )
                )
            else:
                eff_hint = spec.pattern_hint
                if not eff_hint and spec.role == "pad" and ("brass" in inst_tok or "horn" in inst_tok):
                    eff_hint = "brass_funk_stabs"
                raw_notes.extend(
                    compose_harmony_section(
                        genre=ctx.genre,
                        role=spec.role,
                        clock=clock,
                        section_start_tick=sec_start_tick,
                        section_start_bar=bar_cursor,
                        bars=section.bars,
                        bar_voicings=sec_voicings,
                        energy=sec_energy,
                        density=spec.density,
                        channel=spec.midi_channel,
                        is_implicit_bed=spec.is_implicit_chord_bed,
                        is_ostinato_instrument=is_ostinato,
                        rng=rng,
                        is_pfunk_skank=is_pfunk_skank,
                        pattern_hint=eff_hint,
                        runtime_spec=ctx.genre_pack_spec,
                        section_type=eff_sec_type,
                        section_occurrence=occ,
                        is_duet_mode=ctx.is_duet_mode,
                        bar_tensions=[ctx.tension_at_bar(bar_cursor + b) for b in range(section.bars)],
                    )
                )
        elif fallbacks.get(sec_idx) == spec.index:
            raw_notes.extend(
                _compose_soft_harmonic_anchor(
                    clock=clock,
                    section_start_tick=sec_start_tick,
                    section_start_bar=bar_cursor,
                    bars=section.bars,
                    bar_voicings=sec_voicings,
                    channel=spec.midi_channel,
                    rng=rng,
                    allowed_pcs=allowed_pcs,
                )
            )
        bar_cursor += section.bars

    raw_notes = _enforce_max_polyphony(raw_notes, ctx.max_polyphony)
    # Polyphonic ensemble brass/horn pad stabs (e.g. "Pad: brass_stabs", GM 61) are multi-note
    # chord sections, not monophonic solo wind leads: prevent wind_reed max_polyphony=1 collapse
    # during expression translation while preserving the true GM program (61) on the MIDI track.
    is_poly_brass_pad = (
        spec.role in ("pad", "keys", "strings")
        and ("brass" in inst_tok or "horn" in inst_tok or "brass_funk" in hint_tok)
    )
    expr_instrument = "pad" if is_poly_brass_pad else spec.instrument
    expr_gm_program = 89 if is_poly_brass_pad else spec.gm_program
    translated, cc_events = translate_and_express(
        raw_notes,
        role=spec.role,
        instrument=expr_instrument,
        gm_program=expr_gm_program,
        genre=ctx.genre,
        bpm=ctx.bpm,
        channel=spec.midi_channel,
        allowed_pitch_classes=allowed_pcs,
        tension_by_bar=ctx.tension_by_bar,
        filter_cutoff=_track_filter_cutoff(ctx),
    )
    if motif_cc_events:
        cc_events.extend(motif_cc_events)
    return build_expressive_midi_track(
        translated,
        cc_events,
        track_name=spec.track_name or "Keys: chords",
        channel=spec.midi_channel,
        program=spec.gm_program,
    )


def _build_lead_track(
    spec: TrackSpec,
    arrangement: Arrangement,
    ctx: ScorePlanExecutionContext,
    clock: MasterGrooveClock,
    rng: random.Random,
    *,
    lead_slot_index: int = 0,
    total_lead_tracks: int = 1,
    custom_motif: Optional[Any] = None,
) -> MidiTrack:
    inst_tok = _norm_token(spec.instrument)
    hint_tok = _norm_token(spec.pattern_hint or "")
    is_high_lead = any(tok in inst_tok or tok in hint_tok for tok in ("whine", "whistle", "flute"))
    default_oct = 5 if is_high_lead else 4
    octave = max(3, min(5, spec.octave if spec.octave is not None else default_oct))
    bd_bars = [c.bar for c in ctx.cue_points if c.cue_type == "breakdown"]

    raw_notes: List[PhraseNote] = []
    motif_cc_events: List[MIDIControlEvent] = []
    bar_cursor = 1
    ethio_mode = is_ethiopian_genre(ctx.genre) or bool(ctx.qenet)
    active_qenet = ctx.qenet or (select_qenet(ctx.genre, ctx.mode) if ethio_mode else None)
    is_ethio_lyre = "krar" in inst_tok or "begena" in inst_tok
    use_ethio_sot_lead = (
        is_ethiopian_genre(ctx.genre)
        and bool(active_qenet)
        and not spec.pattern_hint
        and ctx.genre in ("ethiopian_traditional", "eskista")
    )
    lead_scale_ivs = ctx.scale_intervals
    if ethio_mode and active_qenet:
        from .ethiopian_sot import QENET_INTERVALS

        if active_qenet in QENET_INTERVALS:
            lead_scale_ivs = QENET_INTERVALS[active_qenet]

    allowed_pcs_for_lead: Optional[Tuple[int, ...]] = None
    if ethio_mode and active_qenet:
        allowed_pcs_for_lead = qenet_pitch_classes(ctx.key, active_qenet)
    elif ctx.scale_intervals and len(ctx.scale_intervals) < 7:
        tonic_pc = _ROOT_TO_PC.get(ctx.key.strip(), _ROOT_TO_PC.get(ctx.key.strip()[:1].upper(), 0))
        allowed_pcs_for_lead = tuple((tonic_pc + iv) % 12 for iv in ctx.scale_intervals)

    sec_occ_counts: Dict[str, int] = {}
    for sec_idx, section in enumerate(arrangement.sections):
        sec_name = ctx.section_names[sec_idx] if sec_idx < len(ctx.section_names) else section.section_type.value
        sec_type = section.section_type.value
        eff_sec_type = _effective_section_type(sec_type, sec_name)
        occ = sec_occ_counts.get(eff_sec_type, 0)
        sec_occ_counts[eff_sec_type] = occ + 1
        sec_start_tick = (bar_cursor - 1) * clock.ticks_per_bar
        if spec.is_active_in_section(sec_name, sec_type):
            sec_energy = float(getattr(section.config, "energy_level", 0.65))
            if custom_motif is not None and not is_ethio_lyre:
                is_final_ch = eff_sec_type in ("chorus", "drop") and ("final" in sec_name.lower() or occ >= 2)
                m_notes, m_ccs = _compose_custom_motif_section(
                    motif=custom_motif,
                    role="lead",
                    spec=spec,
                    ctx=ctx,
                    clock=clock,
                    section_start_tick=sec_start_tick,
                    section_start_bar=bar_cursor,
                    bars=section.bars,
                    eff_sec_type=eff_sec_type,
                    sec_name=sec_name,
                    section_occurrence=occ,
                    is_final_chorus=is_final_ch,
                    energy=sec_energy,
                    rng=rng,
                    allowed_pcs=allowed_pcs_for_lead,
                )
                raw_notes.extend(m_notes)
                motif_cc_events.extend(m_ccs)
            elif ethio_mode and active_qenet and is_ethio_lyre:
                raw_notes.extend(
                    compose_ethio_krar(
                        genre=ctx.genre,
                        key=ctx.key,
                        qenet=active_qenet,
                        clock=clock,
                        section_start_tick=sec_start_tick,
                        section_start_bar=bar_cursor,
                        bars=section.bars,
                        energy=sec_energy,
                        channel=spec.midi_channel,
                        rng=rng,
                    )
                )
            elif use_ethio_sot_lead and active_qenet:
                raw_notes.extend(
                    compose_ethio_lead(
                        genre=ctx.genre,
                        key=ctx.key,
                        qenet=active_qenet,
                        clock=clock,
                        section_start_tick=sec_start_tick,
                        section_start_bar=bar_cursor,
                        bars=section.bars,
                        octave=octave,
                        energy=sec_energy,
                        section_type=eff_sec_type,
                        channel=spec.midi_channel,
                        breakdown_bars=bd_bars,
                        rng=rng,
                        lead_slot_index=lead_slot_index,
                        total_lead_tracks=total_lead_tracks,
                    )
                )
            else:
                bar_pcs = [ctx.chord_for_bar(bar_cursor + b_off).pitch_classes() for b_off in range(section.bars)]
                raw_notes.extend(
                    compose_melody_section(
                        genre=ctx.genre,
                        key=ctx.key,
                        mode=ctx.mode,
                        clock=clock,
                        section_start_tick=sec_start_tick,
                        section_start_bar=bar_cursor,
                        bars=section.bars,
                        bar_chord_pcs=bar_pcs,
                        octave=octave,
                        energy=sec_energy,
                        density=spec.density,
                        channel=spec.midi_channel,
                        section_type=eff_sec_type,
                        lead_slot_index=lead_slot_index,
                        total_lead_tracks=total_lead_tracks,
                        breakdown_bars=bd_bars,
                        rng=rng,
                        pattern_hint=spec.pattern_hint,
                        runtime_spec=ctx.genre_pack_spec,
                        custom_scale_intervals=lead_scale_ivs,
                        section_occurrence=occ,
                        is_duet_mode=ctx.is_duet_mode,
                        song_seed=ctx.seed,
                        bar_tensions=[ctx.tension_at_bar(bar_cursor + b) for b in range(section.bars)],
                        is_countermelody=(_is_orchestral_genre(ctx.genre) and lead_slot_index >= 1),
                    )
                )
        bar_cursor += section.bars

    allowed_pcs = allowed_pcs_for_lead
    translated, cc_events = translate_and_express(
        raw_notes,
        role="strings" if is_ethio_lyre else "lead",
        instrument=spec.instrument,
        gm_program=spec.gm_program,
        genre=ctx.genre,
        bpm=ctx.bpm,
        channel=spec.midi_channel,
        allowed_pitch_classes=allowed_pcs,
        tension_by_bar=ctx.tension_by_bar,
        filter_cutoff=_track_filter_cutoff(ctx),
    )
    if motif_cc_events:
        cc_events.extend(motif_cc_events)
    return build_expressive_midi_track(
        translated,
        cc_events,
        track_name=spec.track_name or f"Lead: {inst_tok}",
        channel=spec.midi_channel,
        program=spec.gm_program,
    )


# =============================================================================
# REUSABLE MIDI CONTINUITY & DEAD-AIR VERIFIER
# =============================================================================

@dataclass(frozen=True)
class SilentGap:
    """Full-ensemble silent span measured in quarter-note beats."""

    start_beat: float
    end_beat: float
    duration_beats: float
    start_bar: int
    end_bar: int


@dataclass(frozen=True)
class BarContinuityMetrics:
    """Per-bar active ensemble note coverage metrics."""

    bar: int
    start_beat: float
    end_beat: float
    active_tracks: int
    note_onsets: int
    covered_beats: float
    coverage_ratio: float


@dataclass(frozen=True)
class MidiContinuityReport:
    """Full-ensemble continuity & dead-air audit report for any ``mido.MidiFile``."""

    ticks_per_beat: int
    time_signature: Tuple[int, int]
    beats_per_bar: float
    total_bars: int
    total_beats: float
    musical_tracks: int
    per_bar: List[BarContinuityMetrics]
    silent_gaps: List[SilentGap]
    max_silent_gap_beats: float
    empty_bars: List[int]
    passed: bool


def _merge_intervals(intervals: Sequence[Tuple[float, float]]) -> List[Tuple[float, float]]:
    if not intervals:
        return []
    ordered = sorted(intervals, key=lambda iv: (iv[0], iv[1]))
    merged: List[List[float]] = [[ordered[0][0], ordered[0][1]]]
    for s, e in ordered[1:]:
        if s <= merged[-1][1] + 1e-6:
            if e > merged[-1][1]:
                merged[-1][1] = e
        else:
            merged.append([s, e])
    return [(s, e) for s, e in merged]


def audit_midi_continuity(
    mid: MidiFile,
    *,
    max_allowed_gap_beats: float = 2.5,
    expected_bars: Optional[int] = None,
    time_signature: Optional[Tuple[int, int]] = None,
) -> MidiContinuityReport:
    """Audit per-bar active note coverage and full-ensemble dead-air gaps in a MIDI file.

    Measures the union of sounding note intervals across all musical tracks so that
    intentional call-and-response rests on individual lead instruments are preserved
    while unintended full-ensemble silence (> ``max_allowed_gap_beats``) is flagged.
    """
    tpb = int(mid.ticks_per_beat or TICKS_PER_BEAT)
    resolved_ts: Tuple[int, int] = time_signature or (4, 4)
    if time_signature is None:
        for tr in mid.tracks:
            found_ts = False
            for msg in tr:
                if getattr(msg, "is_meta", False) and getattr(msg, "type", "") == "time_signature":
                    num = max(1, int(getattr(msg, "numerator", 4)))
                    den = max(1, int(getattr(msg, "denominator", 4)))
                    resolved_ts = (num, den)
                    found_ts = True
                    break
            if found_ts:
                break

    beats_per_bar = float(resolved_ts[0]) * (4.0 / float(max(1, resolved_ts[1])))
    track_intervals: List[List[Tuple[float, float]]] = []
    all_intervals: List[Tuple[float, float]] = []
    last_note_end_beat = 0.0

    for tr in mid.tracks:
        cur_tick = 0
        active: Dict[Tuple[int, int], int] = {}
        ivs: List[Tuple[float, float]] = []
        for msg in tr:
            cur_tick += int(getattr(msg, "time", 0))
            if getattr(msg, "is_meta", False):
                continue
            mtype = getattr(msg, "type", "")
            if mtype == "note_on" and int(getattr(msg, "velocity", 0)) > 0:
                key = (int(getattr(msg, "channel", 0)), int(getattr(msg, "note", 0)))
                prev_start = active.pop(key, None)
                if prev_start is not None:
                    end_t = max(prev_start + 1, cur_tick)
                    ivs.append((prev_start / float(tpb), end_t / float(tpb)))
                active[key] = cur_tick
            elif mtype == "note_off" or (mtype == "note_on" and int(getattr(msg, "velocity", 0)) == 0):
                key = (int(getattr(msg, "channel", 0)), int(getattr(msg, "note", 0)))
                start_t = active.pop(key, None)
                if start_t is not None:
                    end_t = max(start_t + 1, cur_tick)
                    ivs.append((start_t / float(tpb), end_t / float(tpb)))
        # Close any dangling notes cleanly at track end
        for start_t in active.values():
            end_t = max(start_t + 1, cur_tick)
            ivs.append((start_t / float(tpb), end_t / float(tpb)))
        if ivs:
            track_intervals.append(ivs)
            all_intervals.extend(ivs)
            tr_end = max(e for _, e in ivs)
            if tr_end > last_note_end_beat:
                last_note_end_beat = tr_end

    if expected_bars is not None:
        total_bars = max(1, int(expected_bars))
        total_beats = total_bars * beats_per_bar
    elif last_note_end_beat > 0.0:
        total_bars = max(1, int(math.ceil((last_note_end_beat - 1e-6) / beats_per_bar)))
        total_beats = last_note_end_beat
    else:
        total_bars = 1
        total_beats = beats_per_bar

    merged = _merge_intervals(all_intervals)
    raw_gaps: List[Tuple[float, float]] = []
    if not merged:
        raw_gaps.append((0.0, total_beats))
    else:
        if merged[0][0] > 1e-4:
            raw_gaps.append((0.0, merged[0][0]))
        for (_, prev_end), (next_start, _) in zip(merged, merged[1:]):
            if next_start - prev_end > 1e-4:
                raw_gaps.append((prev_end, next_start))
        if expected_bars is not None and total_beats - merged[-1][1] > 1e-4:
            raw_gaps.append((merged[-1][1], total_beats))

    silent_gaps: List[SilentGap] = []
    max_gap = 0.0
    for g_start, g_end in raw_gaps:
        dur = max(0.0, g_end - g_start)
        if dur > max_gap:
            max_gap = dur
        if dur >= 0.25:
            s_bar = max(1, min(total_bars, int(g_start // beats_per_bar) + 1))
            e_bar = max(1, min(total_bars, int(max(0.0, g_end - 1e-6) // beats_per_bar) + 1))
            silent_gaps.append(
                SilentGap(
                    start_beat=round(g_start, 4),
                    end_beat=round(g_end, 4),
                    duration_beats=round(dur, 4),
                    start_bar=s_bar,
                    end_bar=e_bar,
                )
            )

    per_bar: List[BarContinuityMetrics] = []
    empty_bars: List[int] = []
    for b_idx in range(total_bars):
        b0 = b_idx * beats_per_bar
        b1 = (b_idx + 1) * beats_per_bar
        bar_num = b_idx + 1
        active_tr = 0
        onsets = 0
        for ivs in track_intervals:
            tr_sounding = False
            for s, e in ivs:
                if b0 <= s < b1:
                    onsets += 1
                if e > b0 + 1e-6 and s < b1 - 1e-6:
                    tr_sounding = True
            if tr_sounding:
                active_tr += 1

        covered = 0.0
        for s, e in merged:
            if e <= b0:
                continue
            if s >= b1:
                break
            covered += max(0.0, min(b1, e) - max(b0, s))
        ratio = min(1.0, covered / max(1e-6, beats_per_bar))
        if covered <= 1e-4:
            empty_bars.append(bar_num)
        per_bar.append(
            BarContinuityMetrics(
                bar=bar_num,
                start_beat=round(b0, 4),
                end_beat=round(b1, 4),
                active_tracks=active_tr,
                note_onsets=onsets,
                covered_beats=round(covered, 4),
                coverage_ratio=round(ratio, 4),
            )
        )

    passed = (
        len(track_intervals) > 0
        and max_gap <= float(max_allowed_gap_beats)
        and len(empty_bars) == 0
    )
    return MidiContinuityReport(
        ticks_per_beat=tpb,
        time_signature=resolved_ts,
        beats_per_bar=beats_per_bar,
        total_bars=total_bars,
        total_beats=round(total_beats, 4),
        musical_tracks=len(track_intervals),
        per_bar=per_bar,
        silent_gaps=silent_gaps,
        max_silent_gap_beats=round(max_gap, 4),
        empty_bars=empty_bars,
        passed=passed,
    )


def _ensure_ensemble_continuity(
    mid: MidiFile,
    ctx: ScorePlanExecutionContext,
    clock: MasterGrooveClock,
    *,
    max_gap_beats: float = 2.0,
) -> MidiFile:
    """Post-composition dead-air guard: bridge any unintended full-ensemble silent gap.

    Only engages when ``audit_midi_continuity`` detects a full-ensemble gap exceeding
    ``max_gap_beats`` or an completely silent bar. Never touches active sections or
    individual lead call-and-response rests while the rhythm/harmonic bed is playing.
    """
    report = audit_midi_continuity(
        mid,
        max_allowed_gap_beats=max_gap_beats,
        expected_bars=ctx.total_bars,
        time_signature=ctx.time_signature,
    )
    if report.passed:
        return mid

    gaps_to_fill: List[Tuple[float, float]] = [
        (g.start_beat, g.end_beat)
        for g in report.silent_gaps
        if g.duration_beats > max_gap_beats
    ]
    for bar_num in report.empty_bars:
        b0 = (bar_num - 1) * clock.beats_per_bar
        b1 = bar_num * clock.beats_per_bar
        if not any(s <= b0 + 1e-4 and e >= b1 - 1e-4 for s, e in gaps_to_fill):
            gaps_to_fill.append((b0, b1))

    if not gaps_to_fill:
        return mid

    merged_gaps = _merge_intervals(gaps_to_fill)
    all_symbols = [ctx.chord_for_bar(b).symbol for b in range(1, ctx.total_bars + 1)]
    all_voicings = voice_lead_chord_sequence(
        all_symbols,
        key=ctx.key,
        genre=ctx.genre,
        octave=3,
        max_polyphony=ctx.max_polyphony,
    )

    ethio_mode = is_ethiopian_genre(ctx.genre)
    active_qenet = ctx.qenet or (select_qenet(ctx.genre, ctx.mode) if ethio_mode else None)
    allowed_pcs = qenet_pitch_classes(ctx.key, active_qenet) if (ethio_mode and active_qenet) else None
    allowed_set = set(allowed_pcs) if allowed_pcs else None

    used_channels = {s.midi_channel for s in ctx.track_specs} | {GM_DRUM_CHANNEL}
    free_channel = next((ch for ch in range(16) if ch not in used_channels), 15)

    bed_inst, bed_prog = _IMPLICIT_CHORD_INSTRUMENT_BY_GENRE.get(ctx.genre, ("rhodes", 4))
    if _is_instrument_avoided(bed_inst, ctx.avoid_instruments):
        bed_inst, bed_prog = ("warm_pad", 89)
        if _is_instrument_avoided(bed_inst, ctx.avoid_instruments):
            bed_inst, bed_prog = ("piano", 0)

    tpb = clock.ticks_per_beat
    anchor_notes: List[PhraseNote] = []

    for g_start, g_end in merged_gaps:
        start_bar = max(1, int(g_start // clock.beats_per_bar) + 1)
        end_bar = min(ctx.total_bars, int(max(0.0, g_end - 1e-6) // clock.beats_per_bar) + 1)
        for bar_num in range(start_bar, end_bar + 1):
            b0 = (bar_num - 1) * clock.beats_per_bar
            b1 = bar_num * clock.beats_per_bar
            seg_s = max(g_start, b0)
            seg_e = min(g_end, b1)
            dur_b = seg_e - seg_s
            if dur_b < 0.25:
                continue
            voicing = list(all_voicings[min(bar_num - 1, len(all_voicings) - 1)])
            if allowed_set is not None:
                voicing = [p for p in voicing if (p % 12) in allowed_set]
                if not voicing:
                    voicing = [min((p for p in range(48, 72) if (p % 12) in allowed_set), default=60)]
            if ctx.max_polyphony is not None and ctx.max_polyphony > 0:
                voicing = voicing[: ctx.max_polyphony]
            if not voicing:
                continue

            beat_in_bar = max(0.0, seg_s - b0)
            start_tick = int(round(seg_s * tpb))
            dur_ticks = max(180, int(round(max(0.35, dur_b - 0.12) * tpb)))
            for v_i, pitch in enumerate(voicing):
                anchor_notes.append(
                    PhraseNote(
                        pitch=pitch,
                        start_tick=start_tick,
                        duration_ticks=dur_ticks,
                        velocity=max(40, min(60, 52 - v_i * 2)),
                        channel=free_channel,
                        bar_1based=bar_num,
                        beat_in_bar=beat_in_bar,
                        is_accent=(v_i == 0),
                        is_chord_change=(v_i == 0),
                    )
                )

    if not anchor_notes:
        return mid

    anchor_notes = _enforce_max_polyphony(anchor_notes, ctx.max_polyphony)
    translated, cc_events = translate_and_express(
        anchor_notes,
        role="pad",
        instrument=bed_inst,
        gm_program=bed_prog,
        genre=ctx.genre,
        bpm=ctx.bpm,
        channel=free_channel,
        allowed_pitch_classes=allowed_pcs,
    )
    mid.tracks.append(
        build_expressive_midi_track(
            translated,
            cc_events,
            track_name=f"Keys: {bed_inst} [continuity_anchor]",
            channel=free_channel,
            program=bed_prog,
        )
    )
    return mid


def _resolve_orchestral_stage_role(spec: TrackSpec) -> str:
    """Map a TrackSpec to its canonical orchestral_stage role for stereo seating."""
    inst = _norm_token(spec.instrument)
    role = _norm_token(spec.role)
    if any(k in inst for k in ("violin", "viola", "cello", "contrabass", "double_bass", "string", "pizzicato", "tremolo", "slow_strings")):
        return "strings"
    if "harp" in inst:
        return "harp"
    if any(k in inst for k in ("french_horn", "horn", "brass", "trumpet", "trombone", "tuba")):
        return "brass"
    if any(k in inst for k in ("choir", "voice", "vocal")):
        return "choir"
    if any(k in inst for k in ("timpani", "kettledrum", "tubular_bells", "chimes", "glockenspiel")):
        return "timpani"
    if any(k in inst for k in ("flute", "piccolo", "oboe", "english_horn", "cor_anglais", "clarinet", "bassoon", "woodwind")):
        return "woodwinds"
    if role == "strings":
        return "strings"
    return normalize_stage_role(inst or role)


def _apply_orchestral_stage_to_track(
    track: MidiTrack,
    *,
    channel: int,
    stage_role: str,
    profile_name: str,
    arrangement: Arrangement,
    ctx: ScorePlanExecutionContext,
) -> None:
    """Inject ``orchestral_stage:<profile>:<role>`` meta, CC10 seating, and section CC7/CC11 rides."""
    if channel == GM_DRUM_CHANNEL:
        return
    profile = get_stage_profile(profile_name)
    slot = profile.get_slot(stage_role)
    pan_cc10 = midi_pan_from_unit(slot.pan)

    # Convert existing track to absolute-tick list
    existing_events: List[Tuple[int, int, Any]] = []
    abs_tick = 0
    for idx, msg in enumerate(track):
        abs_tick += int(getattr(msg, "time", 0))
        existing_events.append((abs_tick, idx, msg))

    regular_events = [
        (t, idx, msg)
        for t, idx, msg in existing_events
        if not (getattr(msg, "is_meta", False) and getattr(msg, "type", "") == "end_of_track")
    ]
    eot_events = [
        (t, idx, msg)
        for t, idx, msg in existing_events
        if getattr(msg, "is_meta", False) and getattr(msg, "type", "") == "end_of_track"
    ]

    # Header stage metadata & CC10 stereo seating at tick 0 (ordered before note_on!)
    stage_events: List[Tuple[int, int, Any]] = [
        (0, -50, MetaMessage("text", text=f"orchestral_stage:{profile_name}:{stage_role}", time=0)),
        (0, -49, Message("control_change", channel=channel, control=7, value=slot.cc7_volume, time=0)),
        (0, -48, Message("control_change", channel=channel, control=10, value=pan_cc10, time=0)),
    ]

    # Section-level CC7/CC11 dynamic rides blended with bar tension
    bar_cursor = 1
    for section in arrangement.sections:
        sec_type_str = section.section_type.value if hasattr(section.section_type, "value") else str(section.section_type)
        ride = profile.get_ride(sec_type_str)
        base_cc7, base_cc11 = apply_stage_ride(slot, ride)
        sec_tensions = [ctx.tension_at_bar(bar_cursor + b) for b in range(max(1, section.bars))]
        avg_t = sum(sec_tensions) / float(len(sec_tensions))
        cc7 = max(48, min(126, int(round(base_cc7 + (avg_t - 0.5) * 16))))
        cc11 = max(54, min(126, int(round(base_cc11 + (avg_t - 0.5) * 32))))
        tick = max(0, int(section.start_tick))
        stage_events.append((tick, -40, Message("control_change", channel=channel, control=7, value=cc7, time=0)))
        stage_events.append((tick, -39, Message("control_change", channel=channel, control=11, value=cc11, time=0)))
        bar_cursor += section.bars

    # Keep track_name and program_change at the very front of tick 0
    def _sort_key(item: Tuple[int, int, Any]) -> Tuple[int, int, int]:
        t, order_idx, msg = item
        mtype = getattr(msg, "type", "")
        if t == 0:
            if mtype == "track_name":
                return (0, 0, order_idx)
            if mtype == "program_change":
                return (0, 1, order_idx)
            if mtype == "text":
                return (0, 2, order_idx)
            if mtype == "control_change":
                return (0, 3, order_idx)
            return (0, 4, order_idx)
        if mtype == "note_off":
            return (t, 0, order_idx)
        if mtype in ("control_change", "pitchwheel", "text"):
            return (t, 1, order_idx)
        return (t, 2, order_idx)

    merged = regular_events + stage_events
    merged.sort(key=_sort_key)

    track.clear()
    prev_tick = 0
    for t, _, msg in merged:
        track.append(msg.copy(time=max(0, int(t) - prev_tick)))
        prev_tick = int(t)

    eot_tick = max([t for t, _, _ in merged], default=0)
    if eot_events:
        eot_tick = max(eot_tick, max(t for t, _, _ in eot_events))
    track.append(MetaMessage("end_of_track", time=max(0, eot_tick - prev_tick)))


def generate_score_plan_midi(
    arrangement: Arrangement,
    parsed: ParsedPrompt,
    groove_template: Optional[GrooveTemplate] = None,
    custom_motifs: Optional[Dict[str, Any]] = None,
) -> MidiFile:
    """Generate a cohesive multi-track MIDI score governed by one ``MasterGrooveClock``."""
    _ = groove_template
    ctx: ScorePlanExecutionContext = getattr(arrangement, "score_plan_context")
    rng = random.Random(ctx.seed)
    clock = MasterGrooveClock(
        genre=ctx.genre,
        bpm=ctx.bpm,
        time_signature=ctx.time_signature,
        ticks_per_beat=TICKS_PER_BEAT,
        seed=ctx.seed,
        runtime_spec=ctx.genre_pack_spec,
    )

    effective_motifs = custom_motifs if custom_motifs is not None else get_active_custom_motifs()
    motifs_by_role, motif_report = _prepare_verified_motifs_by_role(effective_motifs, ctx)
    if motif_report is not None:
        setattr(arrangement, "custom_motif_report", motif_report)

    mid = MidiFile(ticks_per_beat=TICKS_PER_BEAT)
    meta = MidiTrack()
    meta.name = "Meta"
    meta.append(MetaMessage("set_tempo", tempo=bpm_to_microseconds_per_beat(ctx.bpm), time=0))
    meta.append(
        MetaMessage(
            "time_signature",
            numerator=ctx.time_signature[0],
            denominator=ctx.time_signature[1],
            time=0,
        )
    )

    # Emit apollo_mastering:<json> SMF text meta so hybrid_stem_renderer honors ScorePlanV1.mastering
    mastering_payload: Dict[str, Any] = {}
    raw_mastering = dict(ctx.mastering or {})
    parsed_mastering = getattr(parsed, "mastering_overrides", None) or getattr(parsed, "_apollo_mastering", None)
    if isinstance(parsed_mastering, dict):
        for k, v in parsed_mastering.items():
            if k not in raw_mastering and v is not None:
                raw_mastering[k] = v
    for m_key in (
        "target_lufs",
        "master_ceiling_db",
        "stem_headroom_db",
        "brightness_target",
        "warmth_target",
        "production_preset",
    ):
        if raw_mastering.get(m_key) is not None:
            mastering_payload[m_key] = raw_mastering[m_key]
    if mastering_payload:
        meta.append(
            MetaMessage(
                "text",
                text=f"apollo_mastering:{json.dumps(mastering_payload, sort_keys=True, separators=(',', ':'))}",
                time=0,
            )
        )
    mid.tracks.append(meta)

    is_orchestral = _is_orchestral_genre(ctx.genre) or _is_orchestral_genre(getattr(parsed, "genre", ""))
    stage_profile_name = "concert"
    if is_orchestral:
        explicit_preset = str(
            getattr(parsed, "orchestral_stage_preset", "") or ctx.orchestral_stage_preset or ""
        ).strip().lower()
        if explicit_preset in ("chamber", "concert", "epic"):
            stage_profile_name = explicit_preset
        else:
            stage_profile_name = resolve_stage_profile_name(
                genre=ctx.genre,
                prompt=getattr(parsed, "raw_prompt", "") or "",
                instruments=[s.instrument for s in ctx.track_specs],
            )

    def _finalize_track(trk: MidiTrack, spec: TrackSpec) -> MidiTrack:
        if is_orchestral and spec.midi_channel != GM_DRUM_CHANNEL:
            stage_role = _resolve_orchestral_stage_role(spec)
            _apply_orchestral_stage_to_track(
                trk,
                channel=spec.midi_channel,
                stage_role=stage_role,
                profile_name=stage_profile_name,
                arrangement=arrangement,
                ctx=ctx,
            )
        return trk

    anchor_fallbacks = _resolve_section_anchor_fallbacks(arrangement, ctx)

    # Don't let an Ethiopian krar/begena tagged role="lead" consume a melodic horn call/response slot
    def _is_lyre_spec(s: TrackSpec) -> bool:
        tok = _norm_token(s.instrument)
        return is_ethiopian_genre(ctx.genre) and ("krar" in tok or "begena" in tok)

    lead_specs = [s for s in ctx.track_specs if s.role == "lead" and not _is_lyre_spec(s)]
    lead_counter = 0
    avoid_set = {_norm_token(d) for d in ctx.avoid_drums}

    for spec in ctx.track_specs:
        if _is_timpani_instrument(spec.instrument):
            mid.tracks.append(
                _finalize_track(_build_timpani_track(spec, arrangement, ctx, clock, rng), spec)
            )
        elif spec.role == "drums":
            for d_trk in _build_drum_tracks(
                spec,
                arrangement,
                ctx,
                clock,
                rng,
                anchor_fallbacks=anchor_fallbacks,
                custom_motif=motifs_by_role.get("drums"),
            ):
                mid.tracks.append(d_trk)
        elif spec.role == "bass":
            mid.tracks.append(
                _finalize_track(
                    _build_bass_track(
                        spec,
                        arrangement,
                        ctx,
                        clock,
                        rng,
                        anchor_fallbacks=anchor_fallbacks,
                        custom_motif=motifs_by_role.get("bass"),
                    ),
                    spec,
                )
            )
        elif spec.role in ("keys", "pad", "strings"):
            role_motif = motifs_by_role.get(spec.role) if spec.role in ("keys", "pad") else None
            if role_motif is not None and spec.is_implicit_chord_bed:
                has_explicit_same_role = any(
                    (not s.is_implicit_chord_bed) and s.role == spec.role for s in ctx.track_specs
                )
                if has_explicit_same_role:
                    role_motif = None
            mid.tracks.append(
                _finalize_track(
                    _build_harmonic_track(
                        spec,
                        arrangement,
                        ctx,
                        clock,
                        rng,
                        anchor_fallbacks=anchor_fallbacks,
                        custom_motif=role_motif,
                    ),
                    spec,
                )
            )
        elif spec.role == "lead":
            is_lyre = _is_lyre_spec(spec)
            mid.tracks.append(
                _finalize_track(
                    _build_lead_track(
                        spec,
                        arrangement,
                        ctx,
                        clock,
                        rng,
                        lead_slot_index=0 if is_lyre else lead_counter,
                        total_lead_tracks=1 if is_lyre else max(1, len(lead_specs)),
                        custom_motif=None if is_lyre else motifs_by_role.get("lead"),
                    ),
                    spec,
                )
            )
            if not is_lyre:
                lead_counter += 1
        elif spec.role == "fx":
            fx_notes: List[PhraseNote] = []
            if "drums" not in avoid_set and "crash" not in avoid_set and "cymbal" not in avoid_set:
                for cue in ctx.cue_points:
                    if cue.cue_type == "drop":
                        bar_start = (cue.bar - 1) * clock.ticks_per_bar
                        st = clock.resolve_tick(bar_start, 0.0, role="drums", jitter=False)
                        fx_notes.append(PhraseNote(49, st, TICKS_PER_BEAT, int(84 * cue.intensity), GM_DRUM_CHANNEL, cue.bar, 0.0))
            if fx_notes:
                mid.tracks.append(
                    build_expressive_midi_track(
                        fx_notes, [], track_name=spec.track_name or "FX", channel=GM_DRUM_CHANNEL, program=None
                    )
                )

    return _ensure_ensemble_continuity(mid, ctx, clock, max_gap_beats=2.0)


__all__ = [
    "ParsedChord",
    "TrackSpec",
    "CuePointSpec",
    "ScorePlanExecutionContext",
    "SilentGap",
    "BarContinuityMetrics",
    "MidiContinuityReport",
    "parse_chord_symbol",
    "voice_chord",
    "build_arrangement_from_plan",
    "audit_midi_continuity",
    "set_active_custom_motifs",
    "get_active_custom_motifs",
    "use_custom_motifs",
    "generate_score_plan_midi",
]
