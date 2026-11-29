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

import random
import re
from dataclasses import dataclass, field
from typing import Any, Dict, List, Optional, Sequence, Tuple

from mido import MetaMessage, MidiFile, MidiTrack

from .arranger import Arrangement, SectionType
from .articulation_translator import build_expressive_midi_track, translate_and_express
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
from .phrase_composer import (
    PhraseNote,
    compose_bass_section,
    compose_drum_section,
    compose_harmony_section,
    compose_melody_section,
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
    "vibraphone": 11,
    "vibe": 11,
    "marimba": 12,
    "organ": 16,
    "hammond": 16,
    "hammond_organ": 16,
    "nylon_guitar": 24,
    "acoustic_guitar": 25,
    "jazz_guitar": 26,
    "guitar": 27,
    "electric_guitar": 27,
    "clean_guitar": 27,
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
    "moog_bass": 38,
    "moog": 38,
    "sub_bass": 38,
    "808": 38,
    "violin": 40,
    "viola": 41,
    "cello": 42,
    "pizzicato_strings": 45,
    "harp": 46,
    "timpani": 47,
    "strings": 48,
    "string_ensemble": 48,
    "string_quartet": 48,
    "choir": 52,
    "trumpet": 56,
    "trombone": 57,
    "french_horn": 60,
    "brass": 61,
    "horns": 61,
    "soprano_sax": 64,
    "alto_sax": 65,
    "sax": 66,
    "saxophone": 66,
    "tenor_sax": 66,
    "oboe": 68,
    "clarinet": 71,
    "flute": 73,
    "whistle": 80,
    "synth_lead": 80,
    "synth": 80,
    "lead": 80,
    "whine_lead": 80,
    "clean_whine_lead": 80,
    "talkbox": 85,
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
    "cinematic": ("strings", 48),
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
    "g_funk", "boom_bap", "ethio_jazz", "trap_soul", "house",
    "trap", "drill", "hip_hop", "rnb", "neo_soul", "soul", "lofi", "eskista",
    "jazz", "rock", "pop", "ethiopian_traditional",
})


def _norm_token(value: str) -> str:
    return re.sub(r"[^a-z0-9]+", "_", str(value or "").strip().lower()).strip("_")


def _resolve_gm_program(role: str, instrument: str, pattern_hint: Optional[str], genre: str) -> int:
    inst_tok = _norm_token(instrument)
    hint_tok = _norm_token(pattern_hint or "")

    if role == "drums":
        return 0
    if "talkbox" in inst_tok or "talkbox" in hint_tok:
        return 85
    if "whine" in inst_tok or "whine" in hint_tok:
        return 80
    if inst_tok in _INSTRUMENT_GM_PROGRAMS:
        prog = _INSTRUMENT_GM_PROGRAMS[inst_tok]
        if role == "bass" and inst_tok == "bass":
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
        return 32 if genre in ("ethio_jazz", "jazz") else (38 if genre in ("g_funk", "house", "trap_soul", "trap", "drill") else 33)
    if role == "keys":
        return 4
    if role == "pad":
        return 89
    if role == "strings":
        return 48
    if role == "lead":
        return 66 if genre in ("ethio_jazz", "jazz") else 80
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
    from .score_plan_adapter import (
        build_sections_from_plan,
        extract_seed,
        resolve_score_plan_genre,
        validate_score_plan,
    )

    validate_score_plan(plan)

    time_sig = parsed.time_signature or (4, 4)
    sections = build_sections_from_plan(plan, time_signature=time_sig)
    if not sections:
        raise ValueError("ScorePlanV1 produced zero sections")

    total_bars = sum(s.bars for s in sections)
    total_ticks = sections[-1].end_tick
    ticks_per_bar = get_ticks_per_bar(time_sig)
    resolved_genre = resolve_score_plan_genre(plan, parsed_genre=parsed.genre)
    genre_key = normalize_genre(resolved_genre or "pop")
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

    # Parse any explicit chord_map, then enrich via 17-genre GenreHarmonyEngine when empty/static!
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

    section_descriptors = [(sec.section_type.value, sec.bars) for sec in sections]
    active_qenet: Optional[str] = None
    if is_ethiopian_genre(genre_key):
        mood_str = str(plan.get("mood") or "").strip()
        resolved_symbols_by_bar, active_qenet = sanitize_ethiopian_chord_map(
            genre=genre_key,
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
        )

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

    # Tension curve normalized to total_bars
    raw_tension = plan.get("tension_curve") or []
    tension_by_bar: List[float] = []
    if raw_tension:
        vals = [max(0.0, min(1.0, float(v))) for v in raw_tension]
        for b in range(total_bars):
            pos = int(round((b / max(1, total_bars - 1)) * (len(vals) - 1))) if total_bars > 1 else 0
            tension_by_bar.append(vals[max(0, min(len(vals) - 1, pos))])
    else:
        for sec in sections:
            t_val = float(getattr(sec.config, "energy_level", 0.5))
            tension_by_bar.extend([t_val] * sec.bars)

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

        if role != "drums" and _is_instrument_avoided(instrument, avoid_instruments):
            if role == "bass":
                instrument = "moog_bass" if genre_key in ("g_funk", "house") else "electric_bass"
            else:
                continue

        # Collapse duplicate drum tracks onto one single unified MasterGrooveClock drum track
        if role == "drums":
            if has_drums_track:
                continue
            has_drums_track = True

        if role in ("keys", "pad", "strings"):
            has_harmonic_track = True

        gm_prog = _resolve_gm_program(role, instrument, pattern_hint, genre_key)
        if role == "drums":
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
        bed_inst, bed_prog = _IMPLICIT_CHORD_INSTRUMENT_BY_GENRE.get(genre_key, ("rhodes", 4))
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
    # alongside Rhodes when no clavinet/guitar skank exists and clavinet isn't avoided.
    has_pfunk_comp = any(
        any(tok in _norm_token(s.instrument) for tok in ("clavinet", "guitar", "organ"))
        for s in track_specs
    )
    if (
        genre_key == "g_funk"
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
    if (
        not has_drums_track
        and genre_key in _RHYTHMIC_GENRES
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
    )

    arrangement = Arrangement(
        sections=sections,
        total_bars=total_bars,
        total_ticks=total_ticks,
        bpm=bpm,
        time_signature=time_sig,
        tension_arc=tension_arc,
        chord_map=chord_map_by_tick,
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


def _build_drum_tracks(
    spec: TrackSpec,
    arrangement: Arrangement,
    ctx: ScorePlanExecutionContext,
    clock: MasterGrooveClock,
    rng: random.Random,
) -> List[MidiTrack]:
    all_kit: List[PhraseNote] = []
    all_kebero: List[PhraseNote] = []
    bd_bars = [c.bar for c in ctx.cue_points if c.cue_type == "breakdown"]

    bar_cursor = 1
    ethio_mode = is_ethiopian_genre(ctx.genre)
    for sec_idx, section in enumerate(arrangement.sections):
        sec_name = ctx.section_names[sec_idx] if sec_idx < len(ctx.section_names) else section.section_type.value
        sec_type = section.section_type.value
        if spec.is_active_in_section(sec_name, sec_type):
            sec_energy = float(getattr(section.config, "energy_level", 0.7))
            if ethio_mode:
                kit_sec, keb_sec = compose_ethio_drums(
                    genre=ctx.genre,
                    clock=clock,
                    section_start_tick=section.start_tick,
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
                    section_start_tick=section.start_tick,
                    section_start_bar=bar_cursor,
                    bars=section.bars,
                    energy=sec_energy,
                    density=spec.density,
                    avoid_drums=ctx.avoid_drums,
                    breakdown_bars=bd_bars,
                    rng=rng,
                )
            all_kit.extend(kit_sec)
            all_kebero.extend(keb_sec)
        bar_cursor += section.bars

    # Inject bar-aligned cue points (fill, build, drop) on the exact same MasterGrooveClock!
    # Skip Western drum-kit fills for ethiopian_traditional (zero Western kit).
    if ctx.genre != "ethiopian_traditional":
        for cue in ctx.cue_points:
            bar_start = cue.tick
            if cue.cue_type == "fill":
                fill_pitches = [38, 48, 45, 43, 38, 45, 43, 38]
                for step_i, fp in enumerate(fill_pitches):
                    beat = 2.0 + step_i * 0.25
                    if beat >= clock.beats_per_bar:
                        break
                    st = clock.resolve_tick(bar_start, beat, role="drums", limb="snare", jitter=True)
                    v = max(48, min(122, int((62 + step_i * 6) * (0.65 + 0.45 * cue.intensity))))
                    all_kit.append(PhraseNote(fp, st, TICKS_PER_16TH, v, GM_DRUM_CHANNEL, cue.bar, beat))
            elif cue.cue_type == "build":
                for step_i in range(12):
                    beat = 1.0 + step_i * 0.25
                    if beat >= clock.beats_per_bar:
                        break
                    st = clock.resolve_tick(bar_start, beat, role="drums", limb="snare", jitter=True)
                    v = max(42, min(124, int((48 + step_i * 6) * (0.65 + 0.45 * cue.intensity))))
                    all_kit.append(PhraseNote(38, st, TICKS_PER_16TH, v, GM_DRUM_CHANNEL, cue.bar, beat))
            elif cue.cue_type == "drop":
                st = clock.resolve_tick(bar_start, 0.0, role="drums", limb="kick", jitter=False)
                crash_v = max(72, min(124, int(92 * (0.7 + 0.35 * cue.intensity))))
                kick_v = max(92, min(127, int(112 * (0.75 + 0.25 * cue.intensity))))
                all_kit.append(PhraseNote(GM_DRUM_NOTES.get("crash", 49), st, TICKS_PER_BEAT, crash_v, GM_DRUM_CHANNEL, cue.bar, 0.0))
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


def _build_bass_track(
    spec: TrackSpec,
    arrangement: Arrangement,
    ctx: ScorePlanExecutionContext,
    clock: MasterGrooveClock,
    rng: random.Random,
) -> MidiTrack:
    octave = max(1, min(3, spec.octave if spec.octave is not None else 2))
    bd_bars = [c.bar for c in ctx.cue_points if c.cue_type == "breakdown"]
    drop_bars = [c.bar for c in ctx.cue_points if c.cue_type == "drop"]
    raw_notes: List[PhraseNote] = []

    bar_cursor = 1
    ethio_mode = is_ethiopian_genre(ctx.genre)
    active_qenet = ctx.qenet or (select_qenet(ctx.genre, ctx.mode) if ethio_mode else None)
    for sec_idx, section in enumerate(arrangement.sections):
        sec_name = ctx.section_names[sec_idx] if sec_idx < len(ctx.section_names) else section.section_type.value
        sec_type = section.section_type.value
        if spec.is_active_in_section(sec_name, sec_type):
            if ethio_mode and active_qenet:
                bar_root_pcs = [ctx.chord_for_bar(bar_cursor + b_off).bass_pc for b_off in range(section.bars)]
                raw_notes.extend(
                    compose_ethio_bass(
                        genre=ctx.genre,
                        key=ctx.key,
                        qenet=active_qenet,
                        clock=clock,
                        section_start_tick=section.start_tick,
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
                        section_start_tick=section.start_tick,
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
                    )
                )
        bar_cursor += section.bars

    allowed_pcs = qenet_pitch_classes(ctx.key, active_qenet) if (ethio_mode and active_qenet) else None
    translated, cc_events = translate_and_express(
        raw_notes,
        role="bass",
        instrument=spec.instrument,
        gm_program=spec.gm_program,
        genre=ctx.genre,
        bpm=ctx.bpm,
        channel=spec.midi_channel,
        allowed_pitch_classes=allowed_pcs,
    )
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
) -> MidiTrack:
    octave = max(3, min(5, spec.octave if spec.octave is not None else 3))
    inst_tok = _norm_token(spec.instrument)
    hint_tok = _norm_token(spec.pattern_hint or "")
    is_pfunk_skank = "pfunk_skank" in hint_tok or (ctx.genre == "g_funk" and "clavinet" in inst_tok)
    is_ostinato = any(k in inst_tok for k in ("krar", "begena", "harp", "banjo", "sitar")) or (
        ctx.genre in ("ethio_jazz", "ethiopian_traditional", "eskista") and "guitar" in inst_tok
    )

    # Voice-lead the ENTIRE song's chord sequence continuously via HarmonicBrain!
    all_symbols = [ctx.chord_for_bar(b).symbol for b in range(1, ctx.total_bars + 1)]
    all_voicings = voice_lead_chord_sequence(
        all_symbols,
        key=ctx.key,
        genre=ctx.genre,
        octave=octave,
        max_polyphony=ctx.max_polyphony,
    )

    raw_notes: List[PhraseNote] = []
    bar_cursor = 1
    ethio_mode = is_ethiopian_genre(ctx.genre)
    active_qenet = ctx.qenet or (select_qenet(ctx.genre, ctx.mode) if ethio_mode else None)
    is_ethio_lyre = "krar" in inst_tok or "begena" in inst_tok

    for sec_idx, section in enumerate(arrangement.sections):
        sec_name = ctx.section_names[sec_idx] if sec_idx < len(ctx.section_names) else section.section_type.value
        sec_type = section.section_type.value
        if spec.is_active_in_section(sec_name, sec_type):
            sec_energy = float(getattr(section.config, "energy_level", 0.65))
            if ethio_mode and active_qenet and is_ethio_lyre:
                raw_notes.extend(
                    compose_ethio_krar(
                        genre=ctx.genre,
                        key=ctx.key,
                        qenet=active_qenet,
                        clock=clock,
                        section_start_tick=section.start_tick,
                        section_start_bar=bar_cursor,
                        bars=section.bars,
                        energy=sec_energy,
                        channel=spec.midi_channel,
                        rng=rng,
                    )
                )
            elif ethio_mode:
                sec_voicings = all_voicings[bar_cursor - 1 : bar_cursor - 1 + section.bars]
                raw_notes.extend(
                    compose_ethio_keys_bed(
                        clock=clock,
                        section_start_tick=section.start_tick,
                        section_start_bar=bar_cursor,
                        bars=section.bars,
                        bar_voicings=sec_voicings,
                        energy=sec_energy,
                        channel=spec.midi_channel,
                        rng=rng,
                    )
                )
            else:
                sec_voicings = all_voicings[bar_cursor - 1 : bar_cursor - 1 + section.bars]
                raw_notes.extend(
                    compose_harmony_section(
                        genre=ctx.genre,
                        role=spec.role,
                        clock=clock,
                        section_start_tick=section.start_tick,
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
                    )
                )
        bar_cursor += section.bars

    raw_notes = _enforce_max_polyphony(raw_notes, ctx.max_polyphony)
    allowed_pcs = qenet_pitch_classes(ctx.key, active_qenet) if (ethio_mode and active_qenet and is_ethio_lyre) else None
    translated, cc_events = translate_and_express(
        raw_notes,
        role=spec.role,
        instrument=spec.instrument,
        gm_program=spec.gm_program,
        genre=ctx.genre,
        bpm=ctx.bpm,
        channel=spec.midi_channel,
        allowed_pitch_classes=allowed_pcs,
    )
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
) -> MidiTrack:
    inst_tok = _norm_token(spec.instrument)
    hint_tok = _norm_token(spec.pattern_hint or "")
    is_whine = "whine" in inst_tok or "whine" in hint_tok
    default_oct = 5 if is_whine else 4
    octave = max(3, min(5, spec.octave if spec.octave is not None else default_oct))
    bd_bars = [c.bar for c in ctx.cue_points if c.cue_type == "breakdown"]

    raw_notes: List[PhraseNote] = []
    bar_cursor = 1
    ethio_mode = is_ethiopian_genre(ctx.genre)
    active_qenet = ctx.qenet or (select_qenet(ctx.genre, ctx.mode) if ethio_mode else None)
    is_ethio_lyre = "krar" in inst_tok or "begena" in inst_tok

    for sec_idx, section in enumerate(arrangement.sections):
        sec_name = ctx.section_names[sec_idx] if sec_idx < len(ctx.section_names) else section.section_type.value
        sec_type = section.section_type.value
        if spec.is_active_in_section(sec_name, sec_type):
            sec_energy = float(getattr(section.config, "energy_level", 0.65))
            if ethio_mode and active_qenet and is_ethio_lyre:
                raw_notes.extend(
                    compose_ethio_krar(
                        genre=ctx.genre,
                        key=ctx.key,
                        qenet=active_qenet,
                        clock=clock,
                        section_start_tick=section.start_tick,
                        section_start_bar=bar_cursor,
                        bars=section.bars,
                        energy=sec_energy,
                        channel=spec.midi_channel,
                        rng=rng,
                    )
                )
            elif ethio_mode and active_qenet:
                raw_notes.extend(
                    compose_ethio_lead(
                        genre=ctx.genre,
                        key=ctx.key,
                        qenet=active_qenet,
                        clock=clock,
                        section_start_tick=section.start_tick,
                        section_start_bar=bar_cursor,
                        bars=section.bars,
                        octave=octave,
                        energy=sec_energy,
                        section_type=sec_type,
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
                        section_start_tick=section.start_tick,
                        section_start_bar=bar_cursor,
                        bars=section.bars,
                        bar_chord_pcs=bar_pcs,
                        octave=octave,
                        energy=sec_energy,
                        density=spec.density,
                        channel=spec.midi_channel,
                        section_type=sec_type,
                        lead_slot_index=lead_slot_index,
                        total_lead_tracks=total_lead_tracks,
                        breakdown_bars=bd_bars,
                        rng=rng,
                    )
                )
        bar_cursor += section.bars

    allowed_pcs = qenet_pitch_classes(ctx.key, active_qenet) if (ethio_mode and active_qenet) else None
    translated, cc_events = translate_and_express(
        raw_notes,
        role="strings" if is_ethio_lyre else "lead",
        instrument=spec.instrument,
        gm_program=spec.gm_program,
        genre=ctx.genre,
        bpm=ctx.bpm,
        channel=spec.midi_channel,
        allowed_pitch_classes=allowed_pcs,
    )
    return build_expressive_midi_track(
        translated,
        cc_events,
        track_name=spec.track_name or f"Lead: {inst_tok}",
        channel=spec.midi_channel,
        program=spec.gm_program,
    )


def generate_score_plan_midi(
    arrangement: Arrangement,
    parsed: ParsedPrompt,
    groove_template: Optional[GrooveTemplate] = None,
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
    )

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
    mid.tracks.append(meta)

    # Don't let an Ethiopian krar/begena tagged role="lead" consume a melodic horn call/response slot
    def _is_lyre_spec(s: TrackSpec) -> bool:
        tok = _norm_token(s.instrument)
        return is_ethiopian_genre(ctx.genre) and ("krar" in tok or "begena" in tok)

    lead_specs = [s for s in ctx.track_specs if s.role == "lead" and not _is_lyre_spec(s)]
    lead_counter = 0

    for spec in ctx.track_specs:
        if spec.role == "drums":
            for d_trk in _build_drum_tracks(spec, arrangement, ctx, clock, rng):
                mid.tracks.append(d_trk)
        elif spec.role == "bass":
            mid.tracks.append(_build_bass_track(spec, arrangement, ctx, clock, rng))
        elif spec.role in ("keys", "pad", "strings"):
            mid.tracks.append(_build_harmonic_track(spec, arrangement, ctx, clock, rng))
        elif spec.role == "lead":
            is_lyre = _is_lyre_spec(spec)
            mid.tracks.append(
                _build_lead_track(
                    spec,
                    arrangement,
                    ctx,
                    clock,
                    rng,
                    lead_slot_index=0 if is_lyre else lead_counter,
                    total_lead_tracks=1 if is_lyre else max(1, len(lead_specs)),
                )
            )
            if not is_lyre:
                lead_counter += 1
        elif spec.role == "fx":
            fx_notes: List[PhraseNote] = []
            for cue in ctx.cue_points:
                if cue.cue_type == "drop":
                    st = clock.resolve_tick(cue.tick, 0.0, role="drums", jitter=False)
                    fx_notes.append(PhraseNote(49, st, TICKS_PER_BEAT, int(84 * cue.intensity), GM_DRUM_CHANNEL, cue.bar, 0.0))
            if fx_notes:
                mid.tracks.append(
                    build_expressive_midi_track(
                        fx_notes, [], track_name=spec.track_name or "FX", channel=GM_DRUM_CHANNEL, program=None
                    )
                )

    return mid


__all__ = [
    "ParsedChord",
    "TrackSpec",
    "CuePointSpec",
    "ScorePlanExecutionContext",
    "parse_chord_symbol",
    "voice_chord",
    "build_arrangement_from_plan",
    "generate_score_plan_midi",
]
