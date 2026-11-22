"""Full ScorePlanV1-to-Arrangement and Multi-Track MIDI Binder (Apollo Phase B).

Binds all ``ScorePlanV1`` fields cleanly without breaking the frozen v1 schema:
- Exact bar/tick synchronization (prevents bloated trailing silence)
- Exact chord symbol parser (root + quality + slash bass + smooth voice leading)
- Dedicated 1:1 MIDI track per ``plan.tracks`` entry (role, instrument,
  ``pattern_hint``, ``octave``, ``density``, ``activation``)
- Smart genre-authentic harmonic chord-bed fallback when ``chord_map`` is
  present without a ``keys``/``pad``/``strings`` track
- ``cue_points`` (``fill``, ``build``, ``drop``, ``breakdown``) at exact bars
- ``constraints`` (``avoid_instruments``, ``avoid_drums``, ``max_polyphony``)
- Genre-authentic rhythm, swing, and articulation across ``g_funk``,
  ``boom_bap``, ``ethio_jazz``, ``trap_soul``, ``house``, and general genres
"""

from __future__ import annotations

import random
import re
from dataclasses import dataclass, field
from typing import Any, Dict, List, Optional, Sequence, Tuple

import mido
from mido import Message, MetaMessage, MidiFile, MidiTrack

from .arranger import Arrangement, SectionType, SongSection
from .groove_templates import GrooveTemplate, get_groove_for_genre
from .prompt_parser import ParsedPrompt
from .strategies.registry import StrategyRegistry
from .tension_arc import TensionArc, TensionPoint
from .utils import (
    GM_DRUM_CHANNEL,
    GM_DRUM_NOTES,
    ScaleType,
    TICKS_PER_16TH,
    TICKS_PER_8TH,
    TICKS_PER_BEAT,
    bars_to_ticks,
    bpm_to_microseconds_per_beat,
    get_scale_notes,
    get_ticks_per_bar,
    normalize_genre,
)


# =============================================================================
# CHORD SYMBOL PARSER & VOICE LEADING
# =============================================================================

_ROOT_TO_PC: Dict[str, int] = {
    "C": 0,
    "B#": 0,
    "C#": 1,
    "Db": 1,
    "D": 2,
    "D#": 3,
    "Eb": 3,
    "E": 4,
    "Fb": 4,
    "F": 5,
    "E#": 5,
    "F#": 6,
    "Gb": 6,
    "G": 7,
    "G#": 8,
    "Ab": 8,
    "A": 9,
    "A#": 10,
    "Bb": 10,
    "B": 11,
    "Cb": 11,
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
        elif "9" in ql:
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
        # Enrich basic triads with a tasteful 7th for soul/jazz/g_funk warmth
        is_minor = 3 in intervals
        intervals.append(10 if is_minor else 11)

    notes = [base_root + iv for iv in intervals[: max(1, max_voices)]]

    # Smooth voice leading: invert upper voices toward the center of the previous voicing
    if prev_voicing:
        target_center = sum(prev_voicing) / float(len(prev_voicing))
        voiced: List[int] = []
        for idx, pitch in enumerate(notes):
            if idx == 0:
                # Keep root near target range without big octave jumps
                while pitch - target_center > 7:
                    pitch -= 12
                while target_center - pitch > 7:
                    pitch += 12
            else:
                while pitch - target_center > 6:
                    pitch -= 12
                while target_center - pitch > 6:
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
    role: str  # drums, bass, keys, lead, strings, fx, pad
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

    bar: int  # 1-based bar number
    tick: int
    cue_type: str  # fill, build, drop, breakdown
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

    def chord_for_bar(self, bar_1based: int) -> ParsedChord:
        """Return the active chord at 1-based *bar_1based* (carrying forward prior bar)."""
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
# INSTRUMENT / GM PROGRAM RESOLUTION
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
    "organ": 16,
    "hammond": 16,
    "hammond_organ": 16,
    "guitar": 27,
    "electric_guitar": 27,
    "acoustic_guitar": 25,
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
    "strings": 48,
    "string_ensemble": 48,
    "violin": 40,
    "cello": 42,
    "choir": 52,
    "trumpet": 56,
    "trombone": 57,
    "brass": 61,
    "horns": 61,
    "sax": 66,
    "saxophone": 66,
    "tenor_sax": 66,
    "alto_sax": 65,
    "flute": 73,
    "synth_lead": 80,
    "synth": 80,
    "lead": 80,
    "whine_lead": 80,
    "clean_whine_lead": 80,
    "talkbox": 85,
    "pad": 89,
    "warm_pad": 89,
    "synth_pad": 89,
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
}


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
            if genre == "ethio_jazz" or genre == "jazz":
                return 32  # Acoustic upright bass
            if genre == "g_funk" or genre == "house":
                return 38  # Synth / Moog bass
            if genre == "trap_soul" or genre == "trap":
                return 38  # Sub/808 bass
            return 33  # Electric finger bass (boom_bap, etc.)
        return prog
    # Substring checks
    for key, prog in _INSTRUMENT_GM_PROGRAMS.items():
        if key in inst_tok:
            return prog
    if role == "bass":
        return 32 if genre in ("ethio_jazz", "jazz") else (38 if genre in ("g_funk", "house", "trap_soul") else 33)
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
    """Build a fully bound ``Arrangement`` from a validated ``ScorePlanV1`` dict.

    Guarantees:
    - ``total_bars`` and ``total_ticks`` match ``plan.sections`` exactly
    - ``chord_map`` and ``tension_arc`` are populated directly from ``plan``
    - ``arrangement.score_plan_context`` carries full tracks/cues/constraints
    - ``parsed._apollo_hybrid_stems = True`` enables per-track hybrid rendering
    """
    from .score_plan_adapter import build_sections_from_plan, extract_seed, validate_score_plan

    validate_score_plan(plan)

    time_sig = parsed.time_signature or (4, 4)
    sections = build_sections_from_plan(plan, time_signature=time_sig)
    if not sections:
        raise ValueError("ScorePlanV1 produced zero sections")

    total_bars = sum(s.bars for s in sections)
    total_ticks = sections[-1].end_tick
    ticks_per_bar = get_ticks_per_bar(time_sig)
    genre_key = normalize_genre(str(plan.get("genre") or parsed.genre or "pop"))
    key = str(plan.get("key") or parsed.key or "C").strip()
    mode = str(plan.get("mode") or "minor").strip().lower()
    bpm = float(plan.get("bpm") or parsed.bpm or 120.0)
    seed = extract_seed(plan)
    if seed is None:
        seed = 20260401

    # Section names parallel to sections list
    raw_sections = list(plan.get("sections") or [])
    section_names = [
        str(raw_sections[i].get("name") or sections[i].section_type.value)
        if i < len(raw_sections)
        else sections[i].section_type.value
        for i in range(len(sections))
    ]

    # Exact chord map (both bar-indexed ParsedChord and tick-indexed symbol)
    chord_map_by_bar: Dict[int, ParsedChord] = {}
    chord_map_by_tick: Dict[int, str] = {}
    for entry in plan.get("chord_map") or []:
        if not isinstance(entry, dict):
            continue
        try:
            bar = max(1, int(entry.get("bar", 1)))
            sym = str(entry.get("chord", "")).strip()
            if not sym:
                continue
            parsed_ch = parse_chord_symbol(sym, fallback_key=key, fallback_minor=(mode != "major"))
            chord_map_by_bar[bar] = parsed_ch
            chord_map_by_tick[bars_to_ticks(bar - 1, time_sig)] = sym
        except Exception:
            continue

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

        # Respect avoid_instruments: remap bass away from avoided 808 or skip non-essential avoided track
        if role != "drums" and _is_instrument_avoided(instrument, avoid_instruments):
            if role == "bass":
                instrument = "moog_bass" if genre_key in ("g_funk", "house") else "electric_bass"
            else:
                continue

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
        role_title = role.capitalize()
        track_name = f"{role_title}: {inst_clean}{hint_suffix}"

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

    # Smart chord-bed fallback: when chord_map is present without keys/pad/strings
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

    # Smart rhythm-bed fallback: when a rhythmic beat genre plan omits a drums track
    # and default drums are allowed (not excluded), add a genre-authentic drum kit track.
    _RHYTHMIC_GENRES = {
        "g_funk", "boom_bap", "ethio_jazz", "trap_soul", "house",
        "trap", "drill", "hip_hop", "rnb", "neo_soul", "lofi", "eskista",
    }
    has_drums_track = any(s.role == "drums" for s in track_specs)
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

    # Ethio-jazz: if an acoustic drum track is present and kebero isn't avoided, ensure
    # brass/sax & piano/rhodes are represented when requested and kebero stays clean.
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
# MULTI-TRACK SCORE PLAN MIDI GENERATOR
# =============================================================================

@dataclass
class _MidiNote:
    pitch: int
    start_tick: int
    duration_ticks: int
    velocity: int
    channel: int


def _swing_offset(tick_in_bar: int, swing_amount: float) -> int:
    if swing_amount <= 0.0:
        return 0
    step_16 = tick_in_bar // TICKS_PER_16TH
    if step_16 % 2 == 1:
        return int(round(TICKS_PER_16TH * min(0.32, swing_amount) * 0.55))
    return 0


def _genre_swing(genre: str) -> float:
    return {
        "g_funk": 0.15,
        "boom_bap": 0.20,
        "ethio_jazz": 0.12,
        "trap_soul": 0.06,
        "house": 0.05,
        "jazz": 0.18,
    }.get(genre, 0.08)


def _enforce_max_polyphony(notes: List[_MidiNote], max_poly: Optional[int]) -> List[_MidiNote]:
    if max_poly is None or max_poly <= 0 or len(notes) <= max_poly:
        return notes
    by_tick: Dict[int, List[_MidiNote]] = {}
    for n in notes:
        by_tick.setdefault(n.start_tick, []).append(n)
    kept: List[_MidiNote] = []
    for tick in sorted(by_tick.keys()):
        group = sorted(by_tick[tick], key=lambda x: (-x.velocity, x.pitch))
        kept.extend(group[:max_poly])
    return kept


def _write_notes_to_track(
    notes: List[_MidiNote],
    *,
    track_name: str,
    channel: int,
    program: Optional[int],
) -> MidiTrack:
    track = MidiTrack()
    track.name = track_name
    if program is not None and channel != GM_DRUM_CHANNEL:
        track.append(Message("program_change", program=max(0, min(127, int(program))), channel=channel, time=0))

    events: List[Tuple[int, int, Message]] = []
    for n in notes:
        st = max(0, int(n.start_tick))
        dur = max(20, int(n.duration_ticks))
        pitch = max(0, min(127, int(n.pitch)))
        vel = max(1, min(127, int(n.velocity)))
        events.append((st, 1, Message("note_on", note=pitch, velocity=vel, channel=channel, time=0)))
        events.append((st + dur, 0, Message("note_off", note=pitch, velocity=0, channel=channel, time=0)))

    # Sort note_off (priority 0) before note_on (priority 1) at same tick to prevent stuck notes
    events.sort(key=lambda item: (item[0], item[1]))
    prev_tick = 0
    for ev_tick, _, msg in events:
        delta = max(0, ev_tick - prev_tick)
        track.append(msg.copy(time=delta))
        prev_tick = ev_tick

    return track


def _build_drum_track(
    spec: TrackSpec,
    arrangement: Arrangement,
    parsed: ParsedPrompt,
    ctx: ScorePlanExecutionContext,
    rng: random.Random,
) -> List[MidiTrack]:
    """Generate genre-authentic drums honoring section energy, density, activation, and cues."""
    strategy = StrategyRegistry.get_or_default(ctx.genre or "default")
    ticks_per_bar = get_ticks_per_bar(ctx.time_signature)
    avoid_drums = {_norm_token(d) for d in ctx.avoid_drums}

    # Build a safe drum-enabled copy of parsed for strategy generation
    kit_notes: List[_MidiNote] = []
    kebero_notes: List[_MidiNote] = []
    swing = _genre_swing(ctx.genre)

    bar_cursor = 1
    for sec_idx, section in enumerate(arrangement.sections):
        sec_name = ctx.section_names[sec_idx] if sec_idx < len(ctx.section_names) else section.section_type.value
        sec_type = section.section_type.value
        if not spec.is_active_in_section(sec_name, sec_type):
            bar_cursor += section.bars
            continue

        sec_energy = max(0.25, float(getattr(section.config, "energy_level", 0.7)))
        sec_tension = ctx.tension_at_bar(bar_cursor)
        vel_scale = (0.72 + 0.35 * spec.density) * (0.78 + 0.30 * sec_energy)

        # For ethio_jazz use a single clean jazz-kit + sparse kebero pocket (avoids double-stacking
        # hits on top of EthioJazzStrategy which inflates onset density above 4.8/s).
        if ctx.genre == "ethio_jazz":
            for b_off in range(section.bars):
                abs_bar = bar_cursor + b_off
                if any(c.cue_type == "breakdown" for c in ctx.cues_at_bar(abs_bar)):
                    continue
                b_start = section.start_tick + b_off * ticks_per_bar
                if "kick" not in avoid_drums:
                    kit_notes.append(_MidiNote(36, b_start, TICKS_PER_8TH, int(86 * vel_scale), GM_DRUM_CHANNEL))
                    kit_notes.append(
                        _MidiNote(36, b_start + 2 * TICKS_PER_BEAT + TICKS_PER_8TH, TICKS_PER_8TH, int(74 * vel_scale), GM_DRUM_CHANNEL)
                    )
                if "snare" not in avoid_drums:
                    kit_notes.append(_MidiNote(38, b_start + TICKS_PER_BEAT, TICKS_PER_8TH, int(80 * vel_scale), GM_DRUM_CHANNEL))
                    kit_notes.append(_MidiNote(38, b_start + 3 * TICKS_PER_BEAT, TICKS_PER_8TH, int(84 * vel_scale), GM_DRUM_CHANNEL))
                if "ride" not in avoid_drums:
                    for beat in range(4):
                        kit_notes.append(_MidiNote(51, b_start + beat * TICKS_PER_BEAT, TICKS_PER_8TH, int(68 * vel_scale), GM_DRUM_CHANNEL))
                if "kebero" not in avoid_drums:
                    kebero_notes.append(_MidiNote(63, b_start, TICKS_PER_8TH, int(74 * vel_scale), GM_DRUM_CHANNEL))
                    kebero_notes.append(_MidiNote(62, b_start + int(2.5 * TICKS_PER_BEAT), TICKS_PER_16TH, int(74 * vel_scale), GM_DRUM_CHANNEL))
            bar_cursor += section.bars
            continue

        # Generate base pattern from genre strategy
        strat_events = strategy.generate_drums(section, parsed, tension=sec_tension)
        for ev in strat_events:
            pitch = int(ev.pitch)
            # Filter avoided drums
            if "hihat" in avoid_drums and pitch in (42, 44, 46):
                continue
            if "clap" in avoid_drums and pitch == 39:
                continue
            if "snare" in avoid_drums and pitch in (38, 40):
                continue
            if "kick" in avoid_drums and pitch in (35, 36):
                continue

            bar_num = 1 + (int(ev.start_tick) // ticks_per_bar)
            bar_cues = ctx.cues_at_bar(bar_num)
            is_breakdown = any(c.cue_type == "breakdown" for c in bar_cues)
            if is_breakdown and pitch in (35, 36, 42, 46):
                # Strip kick/hihat during breakdown bar for audible arrangement contrast
                continue

            vel = max(22, min(125, int(ev.velocity * vel_scale)))
            kit_notes.append(
                _MidiNote(
                    pitch=pitch,
                    start_tick=int(ev.start_tick),
                    duration_ticks=max(60, int(ev.duration_ticks)),
                    velocity=vel,
                    channel=GM_DRUM_CHANNEL,
                )
            )

        bar_cursor += section.bars

    # Inject cue points (fill, build, drop) across all bars
    for cue in ctx.cue_points:
        bar_start = cue.tick
        if cue.cue_type == "fill":
            # Musical 16th-note snare/tom pickup fill on beats 3 & 4 of cue bar
            fill_pitches = [38, 48, 45, 43, 38, 45, 43, 38]
            for step_i, fp in enumerate(fill_pitches):
                t = bar_start + 2 * TICKS_PER_BEAT + step_i * TICKS_PER_16TH
                v = max(48, min(122, int((62 + step_i * 6) * (0.65 + 0.45 * cue.intensity))))
                kit_notes.append(_MidiNote(fp, t, TICKS_PER_16TH, v, GM_DRUM_CHANNEL))
        elif cue.cue_type == "build":
            # Rising 8th -> 16th snare build across the bar
            for step_i in range(12):
                t = bar_start + TICKS_PER_BEAT + step_i * TICKS_PER_16TH
                v = max(42, min(124, int((48 + step_i * 6) * (0.65 + 0.45 * cue.intensity))))
                kit_notes.append(_MidiNote(38, t, TICKS_PER_16TH, v, GM_DRUM_CHANNEL))
        elif cue.cue_type == "drop":
            # Crash + accented kick on beat 1 of drop bar
            crash_v = max(72, min(124, int(92 * (0.7 + 0.35 * cue.intensity))))
            kick_v = max(92, min(127, int(112 * (0.75 + 0.25 * cue.intensity))))
            kit_notes.append(_MidiNote(GM_DRUM_NOTES.get("crash", 49), bar_start, TICKS_PER_BEAT, crash_v, GM_DRUM_CHANNEL))
            kit_notes.append(_MidiNote(36, bar_start, TICKS_PER_8TH, kick_v, GM_DRUM_CHANNEL))

    # Deduplicate overlapping identical drum hits within 15 ticks
    dedup_kit: List[_MidiNote] = []
    seen_kit: Dict[Tuple[int, int], _MidiNote] = {}
    for n in sorted(kit_notes, key=lambda x: (x.start_tick, -x.velocity)):
        key = (n.start_tick // 20, n.pitch)
        if key not in seen_kit:
            seen_kit[key] = n
            dedup_kit.append(n)

    out_tracks: List[MidiTrack] = [
        _write_notes_to_track(
            dedup_kit,
            track_name=spec.track_name or "Drums: kit",
            channel=GM_DRUM_CHANNEL,
            program=None,
        )
    ]
    if kebero_notes:
        out_tracks.append(
            _write_notes_to_track(
                kebero_notes,
                track_name="Percussion: kebero",
                channel=GM_DRUM_CHANNEL,
                program=None,
            )
        )
    return out_tracks


def _build_bass_track(
    spec: TrackSpec,
    arrangement: Arrangement,
    ctx: ScorePlanExecutionContext,
    rng: random.Random,
) -> MidiTrack:
    """Generate chord-map-locked, genre-authentic bass honoring octave, density & pattern_hint."""
    ticks_per_bar = get_ticks_per_bar(ctx.time_signature)
    octave = spec.octave if spec.octave is not None else 2
    octave = max(1, min(3, octave))
    swing = _genre_swing(ctx.genre)
    hint = _norm_token(spec.pattern_hint or "")

    notes: List[_MidiNote] = []
    bar_cursor = 1

    for sec_idx, section in enumerate(arrangement.sections):
        sec_name = ctx.section_names[sec_idx] if sec_idx < len(ctx.section_names) else section.section_type.value
        sec_type = section.section_type.value
        if not spec.is_active_in_section(sec_name, sec_type):
            bar_cursor += section.bars
            continue

        sec_energy = max(0.30, float(getattr(section.config, "energy_level", 0.7)))
        base_vel = max(62, min(116, int(92 * (0.72 + 0.30 * sec_energy))))

        for b_off in range(section.bars):
            abs_bar = bar_cursor + b_off
            b_start = section.start_tick + b_off * ticks_per_bar
            cues = ctx.cues_at_bar(abs_bar)
            is_breakdown = any(c.cue_type == "breakdown" for c in cues)
            is_drop = any(c.cue_type == "drop" for c in cues)

            chord = ctx.chord_for_bar(abs_bar)
            next_chord = ctx.chord_for_bar(min(ctx.total_bars, abs_bar + 1))

            root_midi = max(28, min(52, (octave + 1) * 12 + chord.bass_pc))
            fifth_midi = root_midi + 7
            oct_midi = min(56, root_midi + 12)
            next_root = max(28, min(52, (octave + 1) * 12 + next_chord.bass_pc))
            approach = next_root - 2 if next_root > root_midi else next_root + 2

            if is_breakdown:
                # Sparse sustained root on beat 1 only during breakdown
                notes.append(_MidiNote(root_midi, b_start, TICKS_PER_BEAT * 2, int(base_vel * 0.75), spec.midi_channel))
                continue

            drop_boost = 10 if is_drop else 0

            if ctx.genre == "g_funk" or "funky" in hint or "moog" in hint:
                # West Coast G-Funk bouncy syncopated Moog bassline
                pattern = [
                    (0, int(TICKS_PER_BEAT * 0.75), root_midi, base_vel + drop_boost),
                    (int(TICKS_PER_BEAT * 0.75), TICKS_PER_16TH * 2, root_midi, base_vel - 10),
                    (int(TICKS_PER_BEAT * 1.5), TICKS_PER_8TH, fifth_midi, base_vel - 4),
                    (int(TICKS_PER_BEAT * 2.25), int(TICKS_PER_BEAT * 0.65), oct_midi, base_vel - 6),
                    (int(TICKS_PER_BEAT * 3.0), TICKS_PER_8TH, fifth_midi, base_vel - 8),
                    (int(TICKS_PER_BEAT * 3.5), TICKS_PER_8TH, approach, base_vel - 5),
                ]
                for rel_t, dur, pitch, vel in pattern:
                    if spec.density < 0.45 and rel_t in (int(TICKS_PER_BEAT * 0.75), int(TICKS_PER_BEAT * 3.0)):
                        continue
                    t = b_start + rel_t + _swing_offset(rel_t, swing)
                    notes.append(_MidiNote(pitch, t, dur, max(45, min(124, vel)), spec.midi_channel))
            elif ctx.genre == "boom_bap":
                # Deep dusty boom-bap pocket bass
                pattern = [
                    (0, int(TICKS_PER_BEAT * 1.25), root_midi, base_vel + drop_boost),
                    (int(TICKS_PER_BEAT * 1.75), TICKS_PER_8TH, fifth_midi, base_vel - 10),
                    (int(TICKS_PER_BEAT * 2.5), int(TICKS_PER_BEAT * 0.85), root_midi, base_vel - 4),
                    (int(TICKS_PER_BEAT * 3.5), TICKS_PER_8TH, approach, base_vel - 8),
                ]
                for rel_t, dur, pitch, vel in pattern:
                    t = b_start + rel_t + _swing_offset(rel_t, swing)
                    notes.append(_MidiNote(pitch, t, dur, max(45, min(122, vel)), spec.midi_channel))
            elif ctx.genre == "ethio_jazz":
                # Walking / syncopated upright bass (controlled sub register: octave 2, >= E2)
                ur = max(40, root_midi)  # E2+ keeps sub_bass_energy_ratio <= 0.16
                u5 = ur + 7
                u_app = max(40, approach)
                pattern = [
                    (0, int(TICKS_PER_BEAT * 0.9), ur, int(base_vel * 0.88)),
                    (TICKS_PER_BEAT, int(TICKS_PER_BEAT * 0.85), u5, int(base_vel * 0.78)),
                    (2 * TICKS_PER_BEAT, int(TICKS_PER_BEAT * 0.9), ur + (3 if (3 in chord.intervals) else 4), int(base_vel * 0.82)),
                    (3 * TICKS_PER_BEAT, int(TICKS_PER_BEAT * 0.85), u_app, int(base_vel * 0.80)),
                ]
                for rel_t, dur, pitch, vel in pattern:
                    t = b_start + rel_t + _swing_offset(rel_t, swing)
                    notes.append(_MidiNote(pitch, t, dur, max(45, min(110, vel)), spec.midi_channel))
            elif ctx.genre == "trap_soul":
                # Warm sustained 808 / sub bass locked to chord roots
                pattern = [
                    (0, int(TICKS_PER_BEAT * 1.75), root_midi, base_vel + drop_boost),
                    (int(TICKS_PER_BEAT * 2.5), int(TICKS_PER_BEAT * 1.0), fifth_midi if b_off % 2 == 1 else root_midi, base_vel - 6),
                    (int(TICKS_PER_BEAT * 3.5), TICKS_PER_8TH, approach, base_vel - 10),
                ]
                for rel_t, dur, pitch, vel in pattern:
                    notes.append(_MidiNote(pitch, b_start + rel_t, dur, max(50, min(122, vel)), spec.midi_channel))
            elif ctx.genre == "house":
                # Pumping syncopated house bassline
                pattern = [
                    (0, TICKS_PER_8TH, root_midi, base_vel + drop_boost),
                    (int(TICKS_PER_BEAT * 0.75), TICKS_PER_8TH, root_midi, base_vel - 6),
                    (int(TICKS_PER_BEAT * 1.5), TICKS_PER_8TH, fifth_midi, base_vel - 4),
                    (int(TICKS_PER_BEAT * 2.25), TICKS_PER_8TH, oct_midi, base_vel - 8),
                    (int(TICKS_PER_BEAT * 2.75), TICKS_PER_8TH, root_midi, base_vel - 6),
                    (int(TICKS_PER_BEAT * 3.5), TICKS_PER_8TH, approach, base_vel - 4),
                ]
                for rel_t, dur, pitch, vel in pattern:
                    notes.append(_MidiNote(pitch, b_start + rel_t, dur, max(50, min(124, vel)), spec.midi_channel))
            else:
                notes.append(_MidiNote(root_midi, b_start, TICKS_PER_BEAT * 2, base_vel, spec.midi_channel))
                notes.append(_MidiNote(fifth_midi, b_start + 2 * TICKS_PER_BEAT, TICKS_PER_BEAT * 2, base_vel - 6, spec.midi_channel))

        bar_cursor += section.bars

    return _write_notes_to_track(
        notes,
        track_name=spec.track_name or "Bass",
        channel=spec.midi_channel,
        program=spec.gm_program,
    )


def _build_harmonic_track(
    spec: TrackSpec,
    arrangement: Arrangement,
    ctx: ScorePlanExecutionContext,
    rng: random.Random,
) -> MidiTrack:
    """Generate voice-led chords or arpeggiated krar accompaniment from exact chord_map."""
    ticks_per_bar = get_ticks_per_bar(ctx.time_signature)
    octave = spec.octave if spec.octave is not None else 3
    octave = max(3, min(5, octave))
    swing = _genre_swing(ctx.genre)
    max_voices = min(4, ctx.max_polyphony) if ctx.max_polyphony else 4
    add_7th = ctx.genre in ("g_funk", "boom_bap", "ethio_jazz", "trap_soul", "neo_soul", "jazz")
    is_krar = "krar" in _norm_token(spec.instrument)

    notes: List[_MidiNote] = []
    prev_voicing: Optional[List[int]] = None
    bar_cursor = 1

    for sec_idx, section in enumerate(arrangement.sections):
        sec_name = ctx.section_names[sec_idx] if sec_idx < len(ctx.section_names) else section.section_type.value
        sec_type = section.section_type.value
        if not spec.is_active_in_section(sec_name, sec_type):
            bar_cursor += section.bars
            continue

        sec_energy = max(0.30, float(getattr(section.config, "energy_level", 0.65)))
        bed_scale = 0.82 if spec.is_implicit_chord_bed else 1.0
        base_vel = max(46, min(104, int(78 * bed_scale * (0.75 + 0.30 * sec_energy))))

        for b_off in range(section.bars):
            abs_bar = bar_cursor + b_off
            b_start = section.start_tick + b_off * ticks_per_bar
            chord = ctx.chord_for_bar(abs_bar)
            voicing = voice_chord(
                chord,
                octave=octave,
                max_voices=max_voices,
                prev_voicing=prev_voicing,
                add_color_seventh=add_7th,
            )
            prev_voicing = voicing

            if is_krar:
                # Syncopated pentatonic krar motif (4-5 plucks/bar so onset density stays organic)
                krar_steps = (0, 2, 3, 5, 6)
                for k_i, step in enumerate(krar_steps):
                    rel_t = step * TICKS_PER_8TH + _swing_offset(step * TICKS_PER_8TH, swing)
                    p = voicing[k_i % len(voicing)]
                    vel = max(44, min(104, base_vel + (8 if k_i % 2 == 0 else -8)))
                    notes.append(_MidiNote(p, b_start + rel_t, int(TICKS_PER_8TH * 1.1), vel, spec.midi_channel))
                continue

            if spec.role == "pad" or spec.role == "strings":
                stabs = [(0, ticks_per_bar - TICKS_PER_16TH, base_vel - 6)]
            elif ctx.genre == "g_funk":
                stabs = [
                    (0, int(TICKS_PER_BEAT * 1.5), base_vel),
                    (int(TICKS_PER_BEAT * 2.5), int(TICKS_PER_BEAT * 1.1), base_vel - 8),
                ]
            elif ctx.genre == "boom_bap":
                stabs = [
                    (0, int(TICKS_PER_BEAT * 1.25), base_vel),
                    (int(TICKS_PER_BEAT * 1.75), int(TICKS_PER_BEAT * 0.75), base_vel - 10),
                    (int(TICKS_PER_BEAT * 2.75), int(TICKS_PER_BEAT * 0.9), base_vel - 6),
                ]
            elif ctx.genre == "ethio_jazz":
                stabs = [
                    (0, int(TICKS_PER_BEAT * 1.2), base_vel),
                    (int(TICKS_PER_BEAT * 1.5), int(TICKS_PER_BEAT * 0.8), base_vel - 8),
                    (int(TICKS_PER_BEAT * 2.5), int(TICKS_PER_BEAT * 1.2), base_vel - 4),
                ]
            elif ctx.genre == "trap_soul":
                stabs = [
                    (0, int(TICKS_PER_BEAT * 2.75), base_vel),
                    (int(TICKS_PER_BEAT * 3.0), int(TICKS_PER_BEAT * 0.9), base_vel - 10),
                ]
            elif ctx.genre == "house":
                stabs = [
                    (0, int(TICKS_PER_BEAT * 0.6), base_vel),
                    (int(TICKS_PER_BEAT * 0.75), int(TICKS_PER_BEAT * 0.5), base_vel - 6),
                    (int(TICKS_PER_BEAT * 1.5), int(TICKS_PER_BEAT * 0.6), base_vel - 4),
                    (int(TICKS_PER_BEAT * 2.5), int(TICKS_PER_BEAT * 0.6), base_vel - 4),
                    (int(TICKS_PER_BEAT * 3.25), int(TICKS_PER_BEAT * 0.5), base_vel - 8),
                ]
            else:
                stabs = [(0, ticks_per_bar - TICKS_PER_8TH, base_vel)]

            for rel_t, dur, vel in stabs:
                swung = b_start + rel_t + _swing_offset(rel_t, swing)
                for voice_idx, pitch in enumerate(voicing):
                    # Subtle 8-tick strum/roll on Rhodes/piano for natural feel
                    strum = voice_idx * 8 if spec.role == "keys" else 0
                    v = max(36, min(115, vel - voice_idx * 2 + rng.randint(-3, 3)))
                    notes.append(_MidiNote(pitch, swung + strum, dur, v, spec.midi_channel))

        bar_cursor += section.bars

    notes = _enforce_max_polyphony(notes, ctx.max_polyphony)
    return _write_notes_to_track(
        notes,
        track_name=spec.track_name or "Keys: chords",
        channel=spec.midi_channel,
        program=spec.gm_program,
    )


def _scale_type_for_ctx(ctx: ScorePlanExecutionContext) -> ScaleType:
    if ctx.genre == "ethio_jazz":
        return ScaleType.TIZITA_MINOR if ctx.mode != "major" else ScaleType.TIZITA_MAJOR
    return {
        "major": ScaleType.MAJOR,
        "minor": ScaleType.MINOR,
        "dorian": ScaleType.DORIAN,
        "phrygian": ScaleType.PHRYGIAN,
        "lydian": ScaleType.LYDIAN,
        "mixolydian": ScaleType.MIXOLYDIAN,
        "locrian": ScaleType.LOCRIAN,
    }.get(ctx.mode, ScaleType.MINOR)


def _build_lead_track(
    spec: TrackSpec,
    arrangement: Arrangement,
    ctx: ScorePlanExecutionContext,
    rng: random.Random,
    *,
    lead_slot_index: int = 0,
    total_lead_tracks: int = 1,
) -> MidiTrack:
    """Generate expressive chord-tone-aware lead phrases honoring octave, hint & call/response."""
    ticks_per_bar = get_ticks_per_bar(ctx.time_signature)
    inst_tok = _norm_token(spec.instrument)
    hint_tok = _norm_token(spec.pattern_hint or "")
    is_whine = "whine" in inst_tok or "whine" in hint_tok
    is_talkbox = "talkbox" in inst_tok or "talkbox" in hint_tok
    is_portamento = is_whine or is_talkbox or "portamento" in hint_tok

    default_oct = 5 if is_whine else 4
    octave = spec.octave if spec.octave is not None else default_oct
    # Keep high whine leads sweet (<= octave 5, ~C5-G5) so spectral centroid stays natural
    octave = max(3, min(5, octave))

    scale_type = _scale_type_for_ctx(ctx)
    scale_pool = get_scale_notes(ctx.key, scale_type, octave=octave, num_octaves=2)
    # Clamp pool to musical tessitura
    low_bound = (octave + 1) * 12
    high_bound = low_bound + (14 if is_whine else 16)
    scale_pool = [p for p in scale_pool if low_bound <= p <= high_bound] or [low_bound, low_bound + 3, low_bound + 5, low_bound + 7, low_bound + 10]

    swing = _genre_swing(ctx.genre)
    notes: List[_MidiNote] = []
    bar_cursor = 1

    for sec_idx, section in enumerate(arrangement.sections):
        sec_name = ctx.section_names[sec_idx] if sec_idx < len(ctx.section_names) else section.section_type.value
        sec_type = section.section_type.value
        if not spec.is_active_in_section(sec_name, sec_type):
            bar_cursor += section.bars
            continue

        sec_energy = float(getattr(section.config, "energy_level", 0.6))
        is_chorus_or_drop = section.section_type in (SectionType.CHORUS, SectionType.DROP)
        is_sparse_section = section.section_type in (SectionType.INTRO, SectionType.OUTRO, SectionType.BREAKDOWN)

        base_vel = max(56, min(112, int(82 * (0.72 + 0.34 * sec_energy))))

        for b_off in range(section.bars):
            abs_bar = bar_cursor + b_off
            b_start = section.start_tick + b_off * ticks_per_bar
            if any(c.cue_type == "breakdown" for c in ctx.cues_at_bar(abs_bar)):
                continue

            # Call-and-response staggering when multiple leads exist (e.g., talkbox + whine lead)
            if total_lead_tracks >= 2 and not is_chorus_or_drop:
                if (b_off % 2) != (lead_slot_index % 2):
                    continue
            if is_sparse_section and (b_off % 2 == 1):
                continue

            chord = ctx.chord_for_bar(abs_bar)
            chord_pcs = set(chord.pitch_classes())
            chord_tones = [p for p in scale_pool if (p % 12) in chord_pcs] or scale_pool

            # Construct a smooth 3-to-5 note melodic contour targeting chord tones
            if is_whine:
                # Classic G-Funk slow lyrical whine: 3 sustained legato notes with portamento overlap
                slots = [
                    (0, int(TICKS_PER_BEAT * 1.45)),
                    (int(TICKS_PER_BEAT * 1.5), int(TICKS_PER_BEAT * 1.1)),
                    (int(TICKS_PER_BEAT * 2.75), int(TICKS_PER_BEAT * 1.15)),
                ]
            elif is_talkbox:
                # Funky talkbox vocal-like phrase
                slots = [
                    (0, int(TICKS_PER_BEAT * 0.8)),
                    (int(TICKS_PER_BEAT * 0.75), int(TICKS_PER_BEAT * 0.75)),
                    (int(TICKS_PER_BEAT * 1.75), int(TICKS_PER_BEAT * 0.9)),
                    (int(TICKS_PER_BEAT * 2.75), int(TICKS_PER_BEAT * 1.0)),
                ]
            elif ctx.genre == "ethio_jazz":
                # Expressive Qenet sax / washint phrase with breathing space
                slots = [
                    (0, int(TICKS_PER_BEAT * 0.85)),
                    (int(TICKS_PER_BEAT * 1.0), int(TICKS_PER_BEAT * 0.65)),
                    (int(TICKS_PER_BEAT * 1.75), int(TICKS_PER_BEAT * 0.9)),
                    (int(TICKS_PER_BEAT * 2.75), int(TICKS_PER_BEAT * 1.0)),
                ]
            else:
                slots = [
                    (0, int(TICKS_PER_BEAT * 0.9)),
                    (int(TICKS_PER_BEAT * 1.25), int(TICKS_PER_BEAT * 0.75)),
                    (int(TICKS_PER_BEAT * 2.25), int(TICKS_PER_BEAT * 0.85)),
                    (int(TICKS_PER_BEAT * 3.25), int(TICKS_PER_BEAT * 0.65)),
                ]

            if spec.density < 0.45 and len(slots) > 2:
                slots = slots[:2]

            # Stepwise contour starting and ending on chord tones
            cur_pitch = chord_tones[min(len(chord_tones) - 1, (b_off + lead_slot_index) % len(chord_tones))]
            for slot_i, (rel_t, dur) in enumerate(slots):
                if slot_i == 0 or slot_i == len(slots) - 1:
                    pitch = min(chord_tones, key=lambda p: abs(p - cur_pitch))
                else:
                    idx_in_scale = min(range(len(scale_pool)), key=lambda i: abs(scale_pool[i] - cur_pitch))
                    step = rng.choice([-2, -1, 1, 2])
                    pitch = scale_pool[max(0, min(len(scale_pool) - 1, idx_in_scale + step))]
                cur_pitch = pitch

                t = b_start + rel_t + _swing_offset(rel_t, swing)
                # Slight overlap (+30 ticks) on portamento leads triggers glide in patch_voice_synth
                eff_dur = dur + (30 if is_portamento else 0)
                vel = max(50, min(115, base_vel + (6 if slot_i == 0 else -4) + rng.randint(-4, 4)))
                notes.append(_MidiNote(pitch, t, eff_dur, vel, spec.midi_channel))

        bar_cursor += section.bars

    return _write_notes_to_track(
        notes,
        track_name=spec.track_name or f"Lead: {inst_tok}",
        channel=spec.midi_channel,
        program=spec.gm_program,
    )


def generate_score_plan_midi(
    arrangement: Arrangement,
    parsed: ParsedPrompt,
    groove_template: Optional[GrooveTemplate] = None,
) -> MidiFile:
    """Generate a full multi-track MIDI file strictly honoring ``arrangement.score_plan_context``."""
    ctx: ScorePlanExecutionContext = getattr(arrangement, "score_plan_context")
    rng = random.Random(ctx.seed)
    if groove_template is None:
        groove_template = get_groove_for_genre(ctx.genre)

    mid = MidiFile(ticks_per_beat=TICKS_PER_BEAT)

    # Track 0: Meta (exact tempo, time sig, key sig)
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

    lead_specs = [s for s in ctx.track_specs if s.role == "lead"]
    lead_counter = 0

    for spec in ctx.track_specs:
        if spec.role == "drums":
            for d_trk in _build_drum_track(spec, arrangement, parsed, ctx, rng):
                mid.tracks.append(d_trk)
        elif spec.role == "bass":
            mid.tracks.append(_build_bass_track(spec, arrangement, ctx, rng))
        elif spec.role in ("keys", "pad", "strings"):
            mid.tracks.append(_build_harmonic_track(spec, arrangement, ctx, rng))
        elif spec.role == "lead":
            mid.tracks.append(
                _build_lead_track(
                    spec,
                    arrangement,
                    ctx,
                    rng,
                    lead_slot_index=lead_counter,
                    total_lead_tracks=len(lead_specs),
                )
            )
            lead_counter += 1
        elif spec.role == "fx":
            # Optional subtle riser/crash at build/drop cues
            fx_notes: List[_MidiNote] = []
            for cue in ctx.cue_points:
                if cue.cue_type == "drop":
                    fx_notes.append(_MidiNote(49, cue.tick, TICKS_PER_BEAT, int(84 * cue.intensity), GM_DRUM_CHANNEL))
            if fx_notes:
                mid.tracks.append(
                    _write_notes_to_track(
                        fx_notes,
                        track_name=spec.track_name or "FX",
                        channel=GM_DRUM_CHANNEL,
                        program=None,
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
