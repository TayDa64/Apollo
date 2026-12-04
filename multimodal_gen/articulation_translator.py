"""Instrument-Agnostic Articulation Translator & Expressive MIDI CC Engine (Phase B.5 — Milestone 3).

Decouples physical instrument mechanics from genre role idioms so ANY instrument
(typical OR atypical — e.g., cello playing G-Funk bass, harp playing Boom Bap
chords, electric guitar playing Ethio-Jazz krar ostinatos, violin playing House)
performs idiomatically with authentic MIDI expression (CC1, CC11, CC64, CC74,
pitch-bend slides, strumming, bow gaps, grace-note turns, and velocity contours).
"""

from __future__ import annotations

import math
import re
from dataclasses import dataclass, field
from typing import Dict, List, Literal, Optional, Sequence, Tuple

from mido import Message, MidiTrack

from .phrase_composer import PhraseNote
from .utils import GM_DRUM_CHANNEL, TICKS_PER_BEAT, normalize_genre

EnvelopeClass = Literal[
    "bowed_string",
    "plucked_string",
    "struck_keys",
    "sustained_keys",
    "wind_reed",
    "analog_synth",
]


@dataclass(frozen=True)
class InstrumentPhysics:
    """Physical playability envelope of an instrument family."""

    envelope_class: EnvelopeClass
    min_midi: int
    max_midi: int
    max_polyphony: int
    supports_sustain_pedal: bool = False
    supports_pitch_bend: bool = False
    default_strum_ms: float = 0.0
    needs_bow_or_breath_cc11: bool = False
    needs_delayed_vibrato_cc1: bool = False


@dataclass(frozen=True)
class GenreArticulationIdiom:
    """Genre-specific articulation rules applied regardless of chosen instrument."""

    genre: str
    chord_gate_ratio: float = 0.85
    bass_gate_ratio: float = 0.85
    lead_gate_ratio: float = 0.92
    choke_chords: bool = False  # Boom-bap / funk sample-chop abrupt cutoff
    ornament_style: str = "none"  # "qenet_grace" | "blues_slide" | "jazz_grace" | "none"
    use_sustain_pedal: bool = True
    cc74_base: int = 86
    vibrato_depth: int = 44


@dataclass
class MIDIControlEvent:
    """Expressive MIDI CC or pitchwheel event."""

    tick: int
    channel: int
    kind: Literal["cc", "pitchwheel"]
    control: int = 11
    value: int = 100


_INSTRUMENT_PHYSICS_TABLE: Dict[str, InstrumentPhysics] = {
    "bowed_string": InstrumentPhysics(
        envelope_class="bowed_string",
        min_midi=36,
        max_midi=88,
        max_polyphony=4,
        supports_sustain_pedal=False,
        supports_pitch_bend=True,
        default_strum_ms=0.0,
        needs_bow_or_breath_cc11=True,
        needs_delayed_vibrato_cc1=True,
    ),
    "plucked_string": InstrumentPhysics(
        envelope_class="plucked_string",
        min_midi=40,
        max_midi=84,
        max_polyphony=6,
        supports_sustain_pedal=True,
        supports_pitch_bend=True,
        default_strum_ms=28.0,
        needs_bow_or_breath_cc11=False,
        needs_delayed_vibrato_cc1=False,
    ),
    "struck_keys": InstrumentPhysics(
        envelope_class="struck_keys",
        min_midi=33,
        max_midi=96,
        max_polyphony=8,
        supports_sustain_pedal=True,
        supports_pitch_bend=False,
        default_strum_ms=12.0,
        needs_bow_or_breath_cc11=False,
        needs_delayed_vibrato_cc1=False,
    ),
    "sustained_keys": InstrumentPhysics(
        envelope_class="sustained_keys",
        min_midi=36,
        max_midi=88,
        max_polyphony=6,
        supports_sustain_pedal=True,
        supports_pitch_bend=False,
        default_strum_ms=6.0,
        needs_bow_or_breath_cc11=True,
        needs_delayed_vibrato_cc1=False,
    ),
    "wind_reed": InstrumentPhysics(
        envelope_class="wind_reed",
        min_midi=46,
        max_midi=88,
        max_polyphony=1,
        supports_sustain_pedal=False,
        supports_pitch_bend=True,
        default_strum_ms=0.0,
        needs_bow_or_breath_cc11=True,
        needs_delayed_vibrato_cc1=True,
    ),
    "analog_synth": InstrumentPhysics(
        envelope_class="analog_synth",
        min_midi=28,
        max_midi=96,
        max_polyphony=4,
        supports_sustain_pedal=False,
        supports_pitch_bend=True,
        default_strum_ms=0.0,
        needs_bow_or_breath_cc11=True,
        needs_delayed_vibrato_cc1=True,
    ),
}

_GENRE_ARTICULATIONS: Dict[str, GenreArticulationIdiom] = {
    "g_funk": GenreArticulationIdiom("g_funk", chord_gate_ratio=0.72, bass_gate_ratio=0.80, lead_gate_ratio=0.88, ornament_style="blues_slide", use_sustain_pedal=False, cc74_base=82, vibrato_depth=34),
    "boom_bap": GenreArticulationIdiom("boom_bap", chord_gate_ratio=0.62, bass_gate_ratio=0.82, lead_gate_ratio=0.86, choke_chords=True, ornament_style="jazz_grace", use_sustain_pedal=False, cc74_base=74, vibrato_depth=36),
    "ethio_jazz": GenreArticulationIdiom("ethio_jazz", chord_gate_ratio=0.78, bass_gate_ratio=0.86, lead_gate_ratio=0.90, ornament_style="qenet_grace", use_sustain_pedal=True, cc74_base=80, vibrato_depth=48),
    "trap_soul": GenreArticulationIdiom("trap_soul", chord_gate_ratio=0.94, bass_gate_ratio=0.92, lead_gate_ratio=0.90, ornament_style="blues_slide", use_sustain_pedal=True, cc74_base=78, vibrato_depth=40),
    "house": GenreArticulationIdiom("house", chord_gate_ratio=0.56, bass_gate_ratio=0.74, lead_gate_ratio=0.82, choke_chords=True, ornament_style="none", use_sustain_pedal=False, cc74_base=96, vibrato_depth=30),
    "trap": GenreArticulationIdiom("trap", chord_gate_ratio=0.82, bass_gate_ratio=0.92, lead_gate_ratio=0.85, ornament_style="none", use_sustain_pedal=True, cc74_base=86, vibrato_depth=28),
    "drill": GenreArticulationIdiom("drill", chord_gate_ratio=0.78, bass_gate_ratio=0.90, lead_gate_ratio=0.84, ornament_style="blues_slide", use_sustain_pedal=True, cc74_base=82, vibrato_depth=24),
    "lofi": GenreArticulationIdiom("lofi", chord_gate_ratio=0.88, bass_gate_ratio=0.85, lead_gate_ratio=0.90, ornament_style="jazz_grace", use_sustain_pedal=True, cc74_base=68, vibrato_depth=42),
    "rnb": GenreArticulationIdiom("rnb", chord_gate_ratio=0.92, bass_gate_ratio=0.88, lead_gate_ratio=0.92, ornament_style="blues_slide", use_sustain_pedal=True, cc74_base=82, vibrato_depth=44),
    "neo_soul": GenreArticulationIdiom("neo_soul", chord_gate_ratio=0.90, bass_gate_ratio=0.86, lead_gate_ratio=0.92, ornament_style="jazz_grace", use_sustain_pedal=True, cc74_base=78, vibrato_depth=46),
    "jazz": GenreArticulationIdiom("jazz", chord_gate_ratio=0.74, bass_gate_ratio=0.90, lead_gate_ratio=0.88, ornament_style="jazz_grace", use_sustain_pedal=True, cc74_base=80, vibrato_depth=48),
    "rock": GenreArticulationIdiom("rock", chord_gate_ratio=0.80, bass_gate_ratio=0.86, lead_gate_ratio=0.90, ornament_style="blues_slide", use_sustain_pedal=False, cc74_base=94, vibrato_depth=40),
    "pop": GenreArticulationIdiom("pop", chord_gate_ratio=0.84, bass_gate_ratio=0.84, lead_gate_ratio=0.88, ornament_style="none", use_sustain_pedal=True, cc74_base=92, vibrato_depth=36),
    "ambient": GenreArticulationIdiom("ambient", chord_gate_ratio=0.98, bass_gate_ratio=0.96, lead_gate_ratio=0.96, ornament_style="none", use_sustain_pedal=True, cc74_base=70, vibrato_depth=34),
    "cinematic": GenreArticulationIdiom("cinematic", chord_gate_ratio=0.95, bass_gate_ratio=0.94, lead_gate_ratio=0.94, ornament_style="none", use_sustain_pedal=True, cc74_base=84, vibrato_depth=52),
    "ethiopian_traditional": GenreArticulationIdiom("ethiopian_traditional", chord_gate_ratio=0.72, bass_gate_ratio=0.82, lead_gate_ratio=0.90, ornament_style="qenet_grace", use_sustain_pedal=False, cc74_base=78, vibrato_depth=50),
    "eskista": GenreArticulationIdiom("eskista", chord_gate_ratio=0.64, bass_gate_ratio=0.78, lead_gate_ratio=0.86, choke_chords=True, ornament_style="qenet_grace", use_sustain_pedal=False, cc74_base=84, vibrato_depth=46),
}


def classify_instrument_physics(instrument_name: str, gm_program: int = 0) -> InstrumentPhysics:
    """Resolve physical instrument capabilities from instrument name or GM program."""
    tok = re.sub(r"[^a-z0-9]+", "_", str(instrument_name or "").strip().lower()).strip("_")

    # Name checks first (handles atypical orchestral/folk instruments cleanly)
    if any(k in tok for k in ("violin", "viola", "cello", "contrabass", "string", "masenqo", "fiddle")):
        phys = _INSTRUMENT_PHYSICS_TABLE["bowed_string"]
        if "cello" in tok:
            return InstrumentPhysics("bowed_string", 36, 72, 2, False, True, 0.0, True, True)
        if "violin" in tok or "fiddle" in tok:
            return InstrumentPhysics("bowed_string", 55, 93, 2, False, True, 0.0, True, True)
        if "contrabass" in tok:
            return InstrumentPhysics("bowed_string", 28, 55, 1, False, True, 0.0, True, False)
        return phys

    if any(k in tok for k in ("guitar", "harp", "krar", "begena", "banjo", "mandolin", "sitar", "oud", "upright", "electric_bass", "finger_bass", "slap_bass")):
        if "bass" in tok:
            return InstrumentPhysics("plucked_string", 28, 58, 1, False, True, 0.0, False, False)
        if "harp" in tok:
            return InstrumentPhysics("plucked_string", 40, 92, 6, True, False, 42.0, False, False)
        return _INSTRUMENT_PHYSICS_TABLE["plucked_string"]

    if any(k in tok for k in ("piano", "rhodes", "epiano", "wurlitzer", "clavinet", "marimba", "vibe", "celesta", "keys")):
        return _INSTRUMENT_PHYSICS_TABLE["struck_keys"]

    if any(k in tok for k in ("organ", "hammond", "pad", "choir", "voice")):
        return _INSTRUMENT_PHYSICS_TABLE["sustained_keys"]

    if any(k in tok for k in ("sine_whistle", "smooth_whistle", "whistle_lead", "whine", "moog_lead", "pfunk_synth_lead", "talkbox", "moog", "808", "synth", "lead")):
        return _INSTRUMENT_PHYSICS_TABLE["analog_synth"]

    # Ensemble brass sections / horn stabs are polyphonic (max_polyphony=4), whereas solo trumpet/sax stay monophonic!
    if any(k in tok for k in ("brass_stabs", "brass_section", "funk_brass", "horns", "brass")) or gm_program in (61, 62, 63):
        return InstrumentPhysics("sustained_keys", 46, 84, 4, False, False, 0.0, False, False)

    if any(k in tok for k in ("sax", "trumpet", "trombone", "horn", "flute", "washint", "clarinet", "oboe", "bassoon", "whistle")):
        return _INSTRUMENT_PHYSICS_TABLE["wind_reed"]

    # Fallback by GM program range
    if 40 <= gm_program <= 51:
        return _INSTRUMENT_PHYSICS_TABLE["bowed_string"]
    if 24 <= gm_program <= 37 or gm_program == 46 or gm_program in (110, 113):
        return _INSTRUMENT_PHYSICS_TABLE["plucked_string"]
    if 0 <= gm_program <= 15:
        return _INSTRUMENT_PHYSICS_TABLE["struck_keys"]
    if 16 <= gm_program <= 23 or 52 <= gm_program <= 55 or 88 <= gm_program <= 95:
        return _INSTRUMENT_PHYSICS_TABLE["sustained_keys"]
    if 56 <= gm_program <= 79 or gm_program == 112:
        return _INSTRUMENT_PHYSICS_TABLE["wind_reed"]
    return _INSTRUMENT_PHYSICS_TABLE["analog_synth"]


def get_genre_articulation(genre: Optional[str]) -> GenreArticulationIdiom:
    key = normalize_genre(str(genre or "").strip())
    if key in _GENRE_ARTICULATIONS:
        return _GENRE_ARTICULATIONS[key]
    if "ethio" in key and "trad" in key:
        return _GENRE_ARTICULATIONS["ethiopian_traditional"]
    if "ethio" in key:
        return _GENRE_ARTICULATIONS["ethio_jazz"]
    if "eskista" in key:
        return _GENRE_ARTICULATIONS["eskista"]
    return _GENRE_ARTICULATIONS["pop"]


def _clamp_pitch_by_octave(pitch: int, low: int, high: int) -> int:
    p = int(pitch)
    while p < low and p + 12 <= high:
        p += 12
    while p > high and p - 12 >= low:
        p -= 12
    return max(low, min(high, p))


def translate_and_express(
    notes: Sequence[PhraseNote],
    *,
    role: str,
    instrument: str,
    gm_program: int,
    genre: str,
    bpm: float,
    channel: int,
    ticks_per_beat: int = TICKS_PER_BEAT,
    allowed_pitch_classes: Optional[Sequence[int]] = None,
) -> Tuple[List[PhraseNote], List[MIDIControlEvent]]:
    """Translate abstract ``PhraseNote``s into physically idiomatic notes + MIDI CC curves.

    Handles both canonical and atypical instruments:
    - Clamps pitches cleanly into the instrument's playable octave register
    - Adapts polyphony (e.g., monophonic wind playing a chord role picks top voice/arpeggio)
    - Applies genre-idiomatic gate shaping (e.g., *spiccato* short gates when a bowed string
      plays Boom Bap/G-Funk/House; choked sample cuts; lush sustain for Trap Soul/Ambient)
    - Adds realistic chord strumming (plucked strings/harp/keys)
    - Injects idiomatic grace-note ornaments (*qenet* turns, jazz/blues graces)
    - Generates smooth ``CC11`` expression swells/bow-gaps, delayed ``CC1`` vibrato ramps,
      chord-synced ``CC64`` sustain pedal lifts, ``CC74`` brightness, and ``pitchwheel`` slides
    """
    if not notes or channel == GM_DRUM_CHANNEL:
        return list(notes), []

    physics = classify_instrument_physics(instrument, gm_program)
    idiom = get_genre_articulation(genre)
    g_norm = normalize_genre(genre)
    inst_tok = re.sub(r"[^a-z0-9]+", "_", str(instrument or "").strip().lower()).strip("_")
    ms_per_tick = 60000.0 / (max(30.0, float(bpm)) * float(ticks_per_beat))

    def ms_to_ticks(ms: float) -> int:
        return max(1, int(round(ms / max(0.01, ms_per_tick))))

    # Group simultaneous onset notes to handle chord strumming & polyphony adaptation
    by_onset: Dict[int, List[PhraseNote]] = {}
    for n in notes:
        by_onset.setdefault(n.start_tick, []).append(n)

    translated: List[PhraseNote] = []
    cc_events: List[MIDIControlEvent] = []

    # Initial brightness (CC74), GM RPN 0,0 = 2-semitone pitch-bend range, and neutral pitchwheel
    cc_events.append(MIDIControlEvent(0, channel, "cc", 74, idiom.cc74_base))
    if physics.supports_pitch_bend:
        cc_events.append(MIDIControlEvent(0, channel, "cc", 101, 0))
        cc_events.append(MIDIControlEvent(0, channel, "cc", 100, 0))
        cc_events.append(MIDIControlEvent(0, channel, "cc", 6, 2))
        cc_events.append(MIDIControlEvent(0, channel, "cc", 38, 0))
        cc_events.append(MIDIControlEvent(0, channel, "pitchwheel", 0, 0))
    if role == "bass":
        # Never swell or vibrato bass: lock punchy CC11=110 and CC1=0!
        cc_events.append(MIDIControlEvent(0, channel, "cc", 11, 110))
        cc_events.append(MIDIControlEvent(0, channel, "cc", 1, 0))
    else:
        if physics.needs_bow_or_breath_cc11:
            cc_events.append(MIDIControlEvent(0, channel, "cc", 11, 104 if role == "lead" else 96))
        if physics.needs_delayed_vibrato_cc1:
            cc_events.append(MIDIControlEvent(0, channel, "cc", 1, 0))

    # Gate ratio adapts when an atypical bowed string plays a rhythmic/choked genre!
    if role == "bass":
        gate_ratio = idiom.bass_gate_ratio
        if physics.envelope_class == "bowed_string" and idiom.choke_chords:
            gate_ratio = min(gate_ratio, 0.58)  # Crisp cello spiccato bounce!
    elif role == "lead":
        gate_ratio = idiom.lead_gate_ratio
    else:
        gate_ratio = idiom.chord_gate_ratio
        if physics.envelope_class == "bowed_string" and idiom.choke_chords:
            gate_ratio = min(gate_ratio, 0.52)  # Short spiccato string stabs for Boom Bap/House!

    sorted_onsets = sorted(by_onset.keys())
    pedal_active = bool(physics.supports_sustain_pedal and idiom.use_sustain_pedal and role in ("keys", "pad", "strings"))

    for onset_idx, onset_tick in enumerate(sorted_onsets):
        chord_group = sorted(by_onset[onset_tick], key=lambda x: x.pitch)

        # Adapt polyphony for monophonic / limited-polyphony instruments playing chord roles
        if len(chord_group) > physics.max_polyphony:
            if physics.max_polyphony == 1:
                # Monophonic wind/reed on a chord role -> expressive chord-tone arpeggio or top melody voice
                picked = chord_group[onset_idx % len(chord_group)]
                chord_group = [picked]
            else:
                # Keep root + upper color tones within polyphony cap
                chord_group = [chord_group[0]] + chord_group[-(physics.max_polyphony - 1) :]

        # Chord-synced CC64 half-pedaling (clean lift right before chord change so harmonies never smear!)
        if pedal_active and any(n.is_chord_change for n in chord_group):
            lift_tick = max(0, onset_tick - ms_to_ticks(22.0))
            if onset_idx > 0:
                cc_events.append(MIDIControlEvent(lift_tick, channel, "cc", 64, 0))
            cc_events.append(MIDIControlEvent(onset_tick + ms_to_ticks(15.0), channel, "cc", 64, 118))

        # Strum spread for multi-note chords on plucked strings, harp, or keys
        # Zero strum on Clavinet and G-Funk keys so tight pocket chords & VLC stay crisp!
        if "clavinet" in inst_tok or (g_norm == "g_funk" and role in ("keys", "pad")):
            strum_ticks = 0
        else:
            strum_ticks = (
                ms_to_ticks(physics.default_strum_ms)
                if (len(chord_group) >= 2 and physics.default_strum_ms > 0)
                else 0
            )
            if physics.envelope_class == "plucked_string" and genre in ("trap_soul", "neo_soul", "lofi", "ambient"):
                strum_ticks = ms_to_ticks(45.0)  # Lush rolled harp/guitar spread

        next_onset_tick = sorted_onsets[onset_idx + 1] if onset_idx + 1 < len(sorted_onsets) else None

        for v_i, n in enumerate(chord_group):
            clamped_pitch = _clamp_pitch_by_octave(n.pitch, physics.min_midi, physics.max_midi)
            st = onset_tick + v_i * strum_ticks
            dur = max(60, int(n.duration_ticks * gate_ratio))

            # Bow-change micro-gap on consecutive bowed-string notes so FluidSynth strings don't sound like flat organs
            if physics.envelope_class == "bowed_string" and next_onset_tick is not None:
                bow_gap = ms_to_ticks(22.0)
                max_dur = max(60, next_onset_tick - st - bow_gap)
                if dur > max_dur:
                    dur = max_dur

            # Optional idiomatic grace note (qenet crushed ornament or jazz grace) on phrase starts
            if (
                role == "lead"
                and v_i == 0
                and n.is_phrase_start
                and idiom.ornament_style in ("qenet_grace", "jazz_grace")
                and st >= ms_to_ticks(45.0)
            ):
                grace_ticks = ms_to_ticks(32.0)
                if allowed_pitch_classes:
                    allowed_set = {pc % 12 for pc in allowed_pitch_classes}
                    grace_pitch = next(
                        (
                            p
                            for p in range(clamped_pitch - 1, max(physics.min_midi - 1, clamped_pitch - 6), -1)
                            if p >= physics.min_midi and (p % 12) in allowed_set
                        ),
                        clamped_pitch,
                    )
                else:
                    grace_pitch = max(physics.min_midi, clamped_pitch - (2 if idiom.ornament_style == "qenet_grace" else 1))
                if grace_pitch != clamped_pitch:
                    translated.append(
                        PhraseNote(
                            pitch=grace_pitch,
                            start_tick=st - grace_ticks,
                            duration_ticks=grace_ticks,
                            velocity=max(40, int(n.velocity * 0.72)),
                            channel=channel,
                            bar_1based=n.bar_1based,
                            beat_in_bar=n.beat_in_bar,
                        )
                    )

            translated.append(
                PhraseNote(
                    pitch=clamped_pitch,
                    start_tick=st,
                    duration_ticks=dur,
                    velocity=n.velocity,
                    channel=channel,
                    bar_1based=n.bar_1based,
                    beat_in_bar=n.beat_in_bar,
                    is_accent=n.is_accent,
                    is_phrase_start=n.is_phrase_start,
                    is_phrase_end=n.is_phrase_end,
                    is_chord_change=n.is_chord_change,
                )
            )

            # Expressive CC11 bow/breath swell + delayed CC1 vibrato (NEVER on role="bass"!)
            if v_i == 0 and role != "bass":
                if physics.needs_bow_or_breath_cc11:
                    if role == "lead":
                        # Reset CC11=104 at EVERY lead note onset so short notes never get stuck at tail 78!
                        cc_events.append(MIDIControlEvent(st, channel, "cc", 11, 104))
                        if dur >= int(0.75 * ticks_per_beat):
                            cc_events.append(MIDIControlEvent(st + int(dur * 0.45), channel, "cc", 11, 112))
                            cc_events.append(MIDIControlEvent(st + int(dur * 0.90), channel, "cc", 11, 96))
                    elif dur >= int(0.5 * ticks_per_beat):
                        swell_start = 74 if physics.envelope_class == "bowed_string" else 82
                        swell_peak = min(122, int(92 + (n.velocity / 127.0) * 28))
                        swell_end = 78
                        cc_events.append(MIDIControlEvent(st, channel, "cc", 11, swell_start))
                        cc_events.append(MIDIControlEvent(st + int(dur * 0.45), channel, "cc", 11, swell_peak))
                        cc_events.append(MIDIControlEvent(st + int(dur * 0.90), channel, "cc", 11, swell_end))

                if physics.needs_delayed_vibrato_cc1:
                    min_vib_dur = int(1.25 * ticks_per_beat) if (g_norm == "g_funk" and role == "lead") else int(0.85 * ticks_per_beat)
                    if dur >= min_vib_dur:
                        delay_ms = 200.0 if (g_norm == "g_funk" and role == "lead") else 175.0
                        vib_depth = 34 if (g_norm == "g_funk" and role == "lead") else idiom.vibrato_depth
                        vib_delay = min(int(dur * 0.45), ms_to_ticks(delay_ms))
                        cc_events.append(MIDIControlEvent(st, channel, "cc", 1, 0))
                        cc_events.append(MIDIControlEvent(st + vib_delay, channel, "cc", 1, vib_depth))
                        cc_events.append(MIDIControlEvent(st + dur, channel, "cc", 1, 0))

            # Pitch-bend glide approach (true GM 4096 units/st; smooth 9-point 155-185ms glides on G-Funk lead!)
            allow_pb_here = physics.supports_pitch_bend and not (
                physics.envelope_class == "wind_reed" and genre in ("ethio_jazz", "jazz")
            )
            if v_i == 0 and allow_pb_here and n.slide_from_semitones != 0:
                bend_start = max(-8192, min(8191, int(n.slide_from_semitones * 4096)))
                if g_norm == "g_funk" and role == "lead":
                    slide_len = min(int(dur * 0.50), ms_to_ticks(170.0))
                    n_steps = 8  # 9 control points (0..8) smooth cosine portamento glide
                    for step_i in range(n_steps + 1):
                        t_pt = st + int(round((slide_len * step_i) / float(n_steps)))
                        if step_i == n_steps:
                            pw_val = 0
                        else:
                            frac = 0.5 * (1.0 + math.cos(math.pi * step_i / float(n_steps)))
                            pw_val = max(-8192, min(8191, int(round(bend_start * frac))))
                        cc_events.append(MIDIControlEvent(t_pt, channel, "pitchwheel", 0, pw_val))
                else:
                    slide_len = min(int(dur * 0.35), ms_to_ticks(75.0))
                    cc_events.append(MIDIControlEvent(st, channel, "pitchwheel", 0, bend_start))
                    cc_events.append(MIDIControlEvent(st + slide_len // 2, channel, "pitchwheel", 0, bend_start // 2))
                    cc_events.append(MIDIControlEvent(st + slide_len, channel, "pitchwheel", 0, 0))

    # Release sustain pedal cleanly at track end
    if pedal_active and translated:
        end_tick = max(n.start_tick + n.duration_ticks for n in translated) + 20
        cc_events.append(MIDIControlEvent(end_tick, channel, "cc", 64, 0))

    return translated, cc_events


def build_expressive_midi_track(
    notes: Sequence[PhraseNote],
    cc_events: Sequence[MIDIControlEvent],
    *,
    track_name: str,
    channel: int,
    program: Optional[int],
) -> MidiTrack:
    """Serialize translated ``PhraseNote``s and ``MIDIControlEvent``s into a clean ``MidiTrack``."""
    track = MidiTrack()
    track.name = track_name
    if program is not None and channel != GM_DRUM_CHANNEL:
        track.append(Message("program_change", program=max(0, min(127, int(program))), channel=channel, time=0))

    # Priority order at identical tick: note_off (0) -> cc/pitchwheel (1) -> note_on (2)
    events: List[Tuple[int, int, Message]] = []
    for ev in cc_events:
        t = max(0, int(ev.tick))
        if ev.kind == "cc":
            msg = Message(
                "control_change",
                control=max(0, min(127, int(ev.control))),
                value=max(0, min(127, int(ev.value))),
                channel=channel,
                time=0,
            )
        else:
            msg = Message(
                "pitchwheel",
                pitch=max(-8192, min(8191, int(ev.value))),
                channel=channel,
                time=0,
            )
        events.append((t, 1, msg))

    for n in notes:
        st = max(0, int(n.start_tick))
        dur = max(25, int(n.duration_ticks))
        pitch = max(0, min(127, int(n.pitch)))
        vel = max(1, min(127, int(n.velocity)))
        events.append((st, 2, Message("note_on", note=pitch, velocity=vel, channel=channel, time=0)))
        events.append((st + dur, 0, Message("note_off", note=pitch, velocity=0, channel=channel, time=0)))

    events.sort(key=lambda item: (item[0], item[1]))
    prev_tick = 0
    for ev_tick, _, msg in events:
        track.append(msg.copy(time=max(0, ev_tick - prev_tick)))
        prev_tick = ev_tick

    return track


__all__ = [
    "EnvelopeClass",
    "InstrumentPhysics",
    "GenreArticulationIdiom",
    "MIDIControlEvent",
    "classify_instrument_physics",
    "get_genre_articulation",
    "translate_and_express",
    "build_expressive_midi_track",
]
