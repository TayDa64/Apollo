"""Multi-Bar Musical Score & Motif Phrase Composer (Phase B.5 — Milestone 3).

Replaces repetitive 1-bar loops with genuine 4-bar / 8-bar score architecture:
- Unified MasterGrooveClock timing for EVERY instrument (drums, bass, chords, leads)
- 4-bar A -> A' -> B -> A'' motif phrasing with antecedent/consequent cadences
- Deliberate negative space (25-45% breathing rests) & bar-4/8 turnarounds
- Single unified drum/percussion groove generator per genre (eliminating dual-track
  kebero clashes and 8th-vs-16th swing splits)
"""

from __future__ import annotations

import random
from dataclasses import dataclass
from typing import Dict, List, Optional, Sequence, Tuple

from .groove_clock import MasterGrooveClock
from .utils import GM_DRUM_CHANNEL, ScaleType, TICKS_PER_BEAT, get_scale_notes, normalize_genre


@dataclass
class PhraseNote:
    """Instrument-agnostic musical event before physical articulation translation."""

    pitch: int
    start_tick: int
    duration_ticks: int
    velocity: int
    channel: int
    bar_1based: int = 1
    beat_in_bar: float = 0.0
    is_accent: bool = False
    is_phrase_start: bool = False
    is_phrase_end: bool = False
    is_chord_change: bool = False
    slide_from_semitones: int = 0  # Optional pitch-bend slide approach (-2..+2)


# =============================================================================
# 1. UNIFIED 4-BAR DRUM GROOVE ENGINE (SINGLE CLOCK, ALL 17 GENRES)
# =============================================================================

def compose_drum_section(
    *,
    genre: str,
    clock: MasterGrooveClock,
    section_start_tick: int,
    section_start_bar: int,
    bars: int,
    energy: float,
    density: float,
    avoid_drums: Sequence[str],
    breakdown_bars: Sequence[int],
    rng: random.Random,
) -> Tuple[List[PhraseNote], List[PhraseNote]]:
    """Compose a 4-bar-evolving drum groove strictly locked to ``MasterGrooveClock``.

    Returns ``(kit_notes, kebero_notes)`` where ``kebero_notes`` is populated ONLY
    for Ethiopian genres (and kept synchronized on the exact same clock — never
    duplicated by an independent second strategy).
    """
    g = normalize_genre(genre)
    avoid = {str(d).strip().lower().replace("-", "_").replace(" ", "_") for d in avoid_drums}
    bd_set = set(breakdown_bars)
    tpb = clock.ticks_per_beat
    bar_ticks = clock.ticks_per_bar
    vel_scale = (0.76 + 0.28 * density) * (0.80 + 0.28 * max(0.25, energy))

    kit: List[PhraseNote] = []
    kebero: List[PhraseNote] = []

    def add_hit(
        dest: List[PhraseNote],
        bar_off: int,
        beat: float,
        pitch: int,
        vel: int,
        limb: str,
        dur_beats: float = 0.25,
    ) -> None:
        if limb in avoid:
            return
        if limb == "hihat" and ("hihat" in avoid or "hihats" in avoid):
            return
        if limb == "open_hat" and ("hihat" in avoid or "open_hihat" in avoid):
            return
        if limb == "snare" and ("snare" in avoid or "snare_drum" in avoid):
            return
        if limb == "kick" and "kick" in avoid:
            return
        if limb == "clap" and "clap" in avoid:
            return
        if limb.startswith("kebero") and "kebero" in avoid:
            return

        b_start = section_start_tick + bar_off * bar_ticks
        st = clock.resolve_tick(b_start, beat, role="drums", limb=limb, jitter=True)
        v = max(24, min(124, int(vel * vel_scale) + rng.randint(-4, 4)))
        dest.append(
            PhraseNote(
                pitch=pitch,
                start_tick=st,
                duration_ticks=max(60, int(dur_beats * tpb)),
                velocity=v,
                channel=GM_DRUM_CHANNEL,
                bar_1based=section_start_bar + bar_off,
                beat_in_bar=beat,
                is_accent=(beat in (0.0, 1.0, 2.0, 3.0)),
            )
        )

    for b_off in range(bars):
        abs_bar = section_start_bar + b_off
        phase4 = b_off % 4  # 0=A, 1=A', 2=B, 3=Turnaround
        is_bd = abs_bar in bd_set

        if g in ("ambient",):
            # Ambient: ultra-sparse organic pulse only if drums explicitly requested
            if not is_bd and phase4 in (0, 2):
                add_hit(kit, b_off, 0.0, 36, 56, "kick")
            continue

        if g == "g_funk":
            # Laid-back West Coast 8th-note bounce + P-Funk pocket (locked to MasterGrooveClock swing_8)
            if not is_bd:
                kicks = [0.0, 1.5, 2.5] if phase4 in (0, 2) else [0.0, 1.5, 2.5, 3.5]
                for kb in kicks:
                    add_hit(kit, b_off, kb, 36, 104 if kb == 0.0 else 86, "kick")
                # Crisp audible 8th hi-hats with bar-2 & bar-4 open-hat funk lift
                for step in range(8):
                    hb = step * 0.5
                    is_open = (phase4 == 3 and step == 7) or (phase4 == 1 and step == 3)
                    add_hit(kit, b_off, hb, 46 if is_open else 42, 82 if step % 2 == 0 else 66, "hihat")
                # Subtle P-Funk tambourine/shaker accent on backbeats during high-energy chorus
                if energy >= 0.72 and "tambourine" not in avoid:
                    for tb in (1.0, 3.0):
                        add_hit(kit, b_off, tb, 54, 54, "hihat")
            # Snare + tight clap layer on 2 & 4
            for sb in (1.0, 3.0):
                add_hit(kit, b_off, sb, 38, 96, "snare")
                if not is_bd and energy >= 0.50:
                    add_hit(kit, b_off, sb, 39, 78, "clap")
            if not is_bd and phase4 == 3:
                # Funky ghost snare pickup into bar 5
                add_hit(kit, b_off, 3.5, 38, 60, "snare")

        elif g == "boom_bap" or g == "lofi":
            # Classic dusty MPC 16th pocket with ghost snares and 4-bar kick evolution
            if not is_bd:
                kick_map = {
                    0: [0.0, 2.5],
                    1: [0.0, 1.75, 2.5],
                    2: [0.0, 2.25, 2.75],
                    3: [0.0, 1.75, 2.5, 3.75],
                }
                for kb in kick_map[phase4]:
                    add_hit(kit, b_off, kb, 36, 104 if kb == 0.0 else 84, "kick")
                for step in range(8):
                    hb = step * 0.5
                    is_open = (phase4 == 3 and step == 7)
                    add_hit(kit, b_off, hb, 46 if is_open else 42, 72 if step % 2 == 0 else 54, "hihat")
            for sb in (1.0, 3.0):
                add_hit(kit, b_off, sb, 38, 100, "snare")
            if not is_bd and phase4 in (1, 3):
                add_hit(kit, b_off, 1.75, 38, 48, "ghost_snare")
                add_hit(kit, b_off, 3.5, 38, 52, "ghost_snare")

        elif g in ("ethio_jazz", "ethiopian_traditional", "eskista"):
            # SINGLE unified clock for jazz kit + kebero (ZERO double-stacked clashing beats!)
            if not is_bd:
                if g == "ethio_jazz":
                    # Warm Mulatu-style swinging jazz kit + gentle synced kebero accents
                    kicks = [0.0, 2.5] if phase4 in (0, 2) else [0.0, 1.5, 2.5]
                    for kb in kicks:
                        add_hit(kit, b_off, kb, 36, 86 if kb == 0.0 else 72, "kick")
                    for sb in (1.0, 3.0):
                        add_hit(kit, b_off, sb, 38, 82, "snare")
                    for rb in (0.0, 1.0, 1.5, 2.0, 3.0, 3.5):
                        add_hit(kit, b_off, rb, 51, 70 if rb in (0.0, 1.0, 2.0, 3.0) else 56, "ride")
                    add_hit(kebero, b_off, 0.0, 63, 72, "kebero_bass")
                    if phase4 in (1, 3):
                        add_hit(kebero, b_off, 2.5, 62, 68, "kebero_slap")
                else:
                    # Ethiopian traditional / Eskista: energetic kebero + light kit support
                    max_b = clock.beats_per_bar
                    add_hit(kebero, b_off, 0.0, 63, 96, "kebero_bass")
                    add_hit(kebero, b_off, min(max_b - 0.5, 1.5), 62, 86, "kebero_slap")
                    if max_b >= 3.0:
                        add_hit(kebero, b_off, 2.0, 63, 88, "kebero_bass")
                        add_hit(kebero, b_off, min(max_b - 0.25, 2.5), 62, 90, "kebero_slap")
                    add_hit(kit, b_off, 0.0, 36, 74, "kick")
                    add_hit(kit, b_off, min(max_b - 0.5, 1.5), 38, 70, "snare")
            else:
                add_hit(kit, b_off, 1.0, 37, 64, "snare")  # Rimshot in breakdown

        elif g == "trap_soul":
            # Half-time modern R&B/Trap-Soul pocket (snare on beat 2.0 / 3rd beat in 86 BPM = 1.0 & 3.0 or beat 2)
            if not is_bd:
                kicks = [0.0, 1.75, 2.5] if phase4 in (0, 2) else [0.0, 0.75, 2.5]
                for kb in kicks:
                    add_hit(kit, b_off, kb, 36, 98 if kb == 0.0 else 84, "kick")
                # Controlled 8th hats with subtle 16th flourish on bar 4
                for step in range(8):
                    add_hit(kit, b_off, step * 0.5, 42, 68 if step % 2 == 0 else 50, "hihat")
                if phase4 == 3:
                    add_hit(kit, b_off, 3.25, 42, 58, "hihat")
                    add_hit(kit, b_off, 3.75, 42, 62, "hihat")
            # Crisp snare + soft clap on beats 1.0 & 3.0 (at 86 BPM feels like classic slow R&B backbeat)
            for sb in (1.0, 3.0):
                add_hit(kit, b_off, sb, 38, 92, "snare")
                if not is_bd:
                    add_hit(kit, b_off, sb, 39, 72, "clap")

        elif g == "house":
            # Four-on-the-floor kick anchored dead at 0 ms + crisp offbeat open hat + swung 16th shaker/hat
            if not is_bd:
                for kb in (0.0, 1.0, 2.0, 3.0):
                    add_hit(kit, b_off, kb, 36, 108, "kick")
                for ob in (0.5, 1.5, 2.5, 3.5):
                    add_hit(kit, b_off, ob, 46, 78, "open_hat", dur_beats=0.35)
                # Subtle 16th closed hat shuffle on bars 2 & 4
                if phase4 in (1, 3):
                    for hb in (0.75, 1.75, 2.75, 3.75):
                        add_hit(kit, b_off, hb, 42, 54, "hihat")
            for cb in (1.0, 3.0):
                add_hit(kit, b_off, cb, 39, 94, "clap")
                if energy >= 0.7:
                    add_hit(kit, b_off, cb, 38, 74, "snare")

        elif g == "drill":
            # Authentic UK Drill: 3-3-2 tresillo hi-hat + snare on beats 2.0 and 3.5
            if not is_bd:
                for kb in ([0.0, 2.75] if phase4 % 2 == 0 else [0.0, 1.5, 2.75]):
                    add_hit(kit, b_off, kb, 36, 106, "kick")
                for hb in (0.0, 0.75, 1.5, 2.0, 2.75, 3.5):
                    add_hit(kit, b_off, hb, 42, 76 if hb in (0.0, 2.0) else 62, "hihat")
            add_hit(kit, b_off, 2.0, 38, 102, "snare")
            if not is_bd:
                add_hit(kit, b_off, 3.5, 38, 92, "snare")

        elif g == "trap":
            if not is_bd:
                for kb in ([0.0, 1.75, 2.5] if phase4 % 2 == 0 else [0.0, 0.75, 2.75]):
                    add_hit(kit, b_off, kb, 36, 106, "kick")
                for step in range(8):
                    add_hit(kit, b_off, step * 0.5, 42, 72 if step % 2 == 0 else 56, "hihat")
                if phase4 == 3:
                    for rt in (3.0, 3.167, 3.333, 3.5, 3.75):
                        add_hit(kit, b_off, rt, 42, 66, "hihat", dur_beats=0.12)
            add_hit(kit, b_off, 2.0, 38, 100, "snare")
            add_hit(kit, b_off, 2.0, 39, 86, "clap")

        elif g == "jazz":
            # Authentic swing ride + feather kick + conversational comping snare
            if not is_bd:
                for rb in (0.0, 1.0, 1.5, 2.0, 3.0, 3.5):
                    add_hit(kit, b_off, rb, 51, 74 if rb in (1.0, 3.0) else 62, "ride")
                add_hit(kit, b_off, 1.0, 44, 62, "hihat")  # Hi-hat pedal chick on 2 & 4
                add_hit(kit, b_off, 3.0, 44, 64, "hihat")
                add_hit(kit, b_off, 0.0, 36, 64, "kick")
                if phase4 in (1, 3):
                    add_hit(kit, b_off, 2.5, 38, 66, "snare")
                    add_hit(kit, b_off, 3.5, 36, 68, "kick")
            else:
                add_hit(kit, b_off, 0.0, 51, 60, "ride")

        elif g == "rock":
            if not is_bd:
                for kb in ([0.0, 2.0, 2.5] if phase4 % 2 == 0 else [0.0, 0.5, 2.0, 2.5]):
                    add_hit(kit, b_off, kb, 36, 104, "kick")
                for step in range(8):
                    add_hit(kit, b_off, step * 0.5, 42 if energy < 0.75 else 51, 80 if step % 2 == 0 else 64, "hihat")
            for sb in (1.0, 3.0):
                add_hit(kit, b_off, sb, 38, 106, "snare")

        elif g in ("rnb", "neo_soul"):
            if not is_bd:
                kicks = [0.0, 1.75, 2.5] if phase4 in (0, 2) else [0.0, 2.25, 2.75]
                for kb in kicks:
                    add_hit(kit, b_off, kb, 36, 94 if kb == 0.0 else 78, "kick")
                for step in range(8):
                    add_hit(kit, b_off, step * 0.5, 42, 66 if step % 2 == 0 else 48, "hihat")
            for sb in (1.0, 3.0):
                add_hit(kit, b_off, sb, 38, 92, "snare")
            if not is_bd and phase4 in (1, 3):
                add_hit(kit, b_off, 1.75, 38, 46, "snare")

        elif g == "cinematic":
            if not is_bd:
                add_hit(kit, b_off, 0.0, 36, 92, "kick")
                if phase4 in (1, 3):
                    add_hit(kit, b_off, 2.5, 41, 78, "kick")  # Low floor tom pulse
                    add_hit(kit, b_off, 3.5, 43, 82, "kick")

        else:  # pop / default
            if not is_bd:
                for kb in ([0.0, 2.0, 2.5] if phase4 % 2 == 0 else [0.0, 1.5, 2.0]):
                    add_hit(kit, b_off, kb, 36, 100, "kick")
                for step in range(8):
                    add_hit(kit, b_off, step * 0.5, 42, 70 if step % 2 == 0 else 54, "hihat")
            for sb in (1.0, 3.0):
                add_hit(kit, b_off, sb, 38, 96, "snare")

    return kit, kebero


# =============================================================================
# 2. 4-BAR EVOLVING BASS PHRASE COMPOSER
# =============================================================================

def compose_bass_section(
    *,
    genre: str,
    clock: MasterGrooveClock,
    section_start_tick: int,
    section_start_bar: int,
    bars: int,
    bar_roots_and_thirds: Sequence[Tuple[int, int, int]],  # [(root_pc, third_iv, fifth_iv), ...]
    octave: int,
    energy: float,
    density: float,
    channel: int,
    breakdown_bars: Sequence[int],
    drop_bars: Sequence[int],
    rng: random.Random,
) -> List[PhraseNote]:
    """Compose a 4-bar-evolving bassline locked strictly to ``MasterGrooveClock``."""
    g = normalize_genre(genre)
    tpb = clock.ticks_per_beat
    bar_ticks = clock.ticks_per_bar
    bd_set = set(breakdown_bars)
    drop_set = set(drop_bars)
    base_vel = max(62, min(114, int(92 * (0.74 + 0.28 * max(0.3, energy)))))
    notes: List[PhraseNote] = []

    for b_off in range(bars):
        abs_bar = section_start_bar + b_off
        phase4 = b_off % 4
        b_start = section_start_tick + b_off * bar_ticks

        root_pc, third_iv, fifth_iv = bar_roots_and_thirds[min(b_off, len(bar_roots_and_thirds) - 1)]
        next_pc = bar_roots_and_thirds[min(b_off + 1, len(bar_roots_and_thirds) - 1)][0]

        min_midi = 40 if g in ("ethio_jazz", "jazz", "ethiopian_traditional", "eskista") else 28
        root_midi = max(min_midi, min(52, (octave + 1) * 12 + root_pc))
        third_midi = root_midi + third_iv
        fifth_midi = root_midi + fifth_iv
        oct_midi = min(60, root_midi + 12)
        next_root = max(min_midi, min(52, (octave + 1) * 12 + next_pc))
        # Chromatic or scalar leading-tone approach into next bar's root
        approach = next_root - 1 if next_root > root_midi else next_root + 1

        if abs_bar in bd_set:
            st = clock.resolve_tick(b_start, 0.0, role="bass", jitter=True)
            notes.append(
                PhraseNote(root_midi, st, int(2.0 * tpb), int(base_vel * 0.72), channel, abs_bar, 0.0, True, True, True)
            )
            continue

        boost = 10 if abs_bar in drop_set else 0

        # 4-bar evolving rhythmic & melodic templates (beats are on canonical grid -> MasterGrooveClock swings uniformly!)
        if g == "g_funk":
            # Parliament / Funkadelic "On The One" Moog groove: heavy beat-1 anchor,
            # octave slap-pop, Dorian b7 bounce, and chromatic walk-up enclosures!
            flat7_midi = root_midi + 10
            if phase4 == 0:
                cells = [
                    (0.0, 0.70, root_midi, 8, 0),
                    (0.5, 0.35, oct_midi, -2, 0),
                    (1.5, 0.45, fifth_midi, -4, 0),
                    (2.5, 0.75, flat7_midi, -2, 0),
                    (3.5, 0.40, root_midi, -6, 0),
                ]
            elif phase4 == 1:
                cells = [
                    (0.0, 0.65, root_midi, 8, 0),
                    (1.0, 0.38, third_midi, -6, 0),
                    (1.5, 0.45, fifth_midi, -4, 0),
                    (2.5, 0.55, oct_midi, -2, 0),
                    (3.0, 0.40, flat7_midi, -6, 0),
                    (3.5, 0.45, approach, -2, -1),
                ]
            elif phase4 == 2:
                cells = [
                    (0.0, 0.75, root_midi, 8, 0),
                    (0.5, 0.35, root_midi, -8, 0),
                    (1.5, 0.50, third_midi, -4, 0),
                    (2.5, 0.60, fifth_midi, -2, 0),
                    (3.0, 0.45, oct_midi, -4, 0),
                ]
            else:  # Bar 4 Funkadelic chromatic enclosure walk-up into next phrase's "One"
                cells = [
                    (0.0, 0.65, root_midi, 8, 0),
                    (1.5, 0.45, fifth_midi, -4, 0),
                    (2.0, 0.40, flat7_midi, -4, 0),
                    (2.5, 0.45, oct_midi, -2, 0),
                    (3.0, 0.40, max(min_midi, next_root - 2), -4, 0),
                    (3.5, 0.45, max(min_midi, next_root - 1), 0, -2),
                ]

        elif g in ("boom_bap", "lofi", "rnb", "neo_soul"):
            if phase4 in (0, 2):
                cells = [(0.0, 1.35, root_midi, 0, 0), (2.5, 0.90, fifth_midi if phase4 == 2 else root_midi, -6, 0)]
            elif phase4 == 1:
                cells = [(0.0, 1.15, root_midi, 0, 0), (1.75, 0.45, fifth_midi, -10, 0), (2.5, 0.85, root_midi, -4, 0), (3.5, 0.45, approach, -8, 0)]
            else:
                cells = [(0.0, 1.0, root_midi, 0, 0), (1.75, 0.45, third_midi, -8, 0), (2.5, 0.55, fifth_midi, -6, 0), (3.5, 0.45, approach, -4, -1)]

        elif g in ("ethio_jazz", "jazz"):
            # Walking / syncopated upright bass with chromatic turnaround on bar 4
            if phase4 in (0, 2):
                cells = [(0.0, 0.92, root_midi, -6, 0), (1.0, 0.88, fifth_midi, -12, 0), (2.0, 0.92, third_midi, -10, 0), (3.0, 0.88, fifth_midi, -12, 0)]
            elif phase4 == 1:
                cells = [(0.0, 0.92, root_midi, -6, 0), (1.0, 0.88, third_midi, -12, 0), (2.0, 0.92, fifth_midi, -10, 0), (3.0, 0.88, approach, -8, 0)]
            else:
                cells = [(0.0, 0.90, root_midi, -6, 0), (1.0, 0.85, fifth_midi, -12, 0), (2.0, 0.85, oct_midi - 2, -10, 0), (3.0, 0.85, approach, -6, 0)]

        elif g in ("trap_soul", "trap", "drill"):
            slide_dir = -2 if (g == "drill" and phase4 == 3) else 0
            if phase4 in (0, 2):
                cells = [(0.0, 1.75, root_midi, 0, 0), (2.5, 1.25, root_midi if phase4 == 0 else fifth_midi, -6, 0)]
            elif phase4 == 1:
                cells = [(0.0, 1.45, root_midi, 0, 0), (1.75, 0.55, fifth_midi, -10, 0), (2.5, 1.15, root_midi, -4, 0)]
            else:
                cells = [(0.0, 1.45, root_midi, 0, 0), (2.5, 0.75, oct_midi if g == "drill" else fifth_midi, -4, slide_dir), (3.5, 0.45, approach, -6, 0)]

        elif g == "house":
            if phase4 in (0, 2):
                cells = [(0.0, 0.45, root_midi, 0, 0), (0.75, 0.45, root_midi, -6, 0), (1.5, 0.45, fifth_midi, -4, 0), (2.5, 0.45, oct_midi, -6, 0), (3.5, 0.45, fifth_midi, -4, 0)]
            else:
                cells = [(0.0, 0.45, root_midi, 0, 0), (0.75, 0.45, root_midi, -6, 0), (1.5, 0.45, third_midi, -4, 0), (2.25, 0.45, fifth_midi, -6, 0), (3.0, 0.45, oct_midi, -4, 0), (3.5, 0.45, approach, -2, 0)]

        elif g in ("ambient", "cinematic"):
            cells = [(0.0, clock.beats_per_bar - 0.15, root_midi, -8, 0)]

        else:  # rock, pop, ethiopian_traditional, eskista
            max_b = clock.beats_per_bar
            if phase4 in (0, 2):
                cells = [(0.0, 0.90, root_midi, 0, 0), (min(max_b - 0.5, 1.5), 0.75, fifth_midi, -6, 0)]
                if max_b >= 3.5:
                    cells.append((2.5, 0.90, root_midi, -4, 0))
            else:
                cells = [(0.0, 0.85, root_midi, 0, 0), (min(max_b - 0.5, 1.5), 0.65, third_midi, -6, 0)]
                if max_b >= 3.5:
                    cells.extend([(2.5, 0.65, fifth_midi, -4, 0), (3.5, 0.45, approach, -4, 0)])

        for c_i, (beat, dur_b, pitch, v_delta, slide) in enumerate(cells):
            if density < 0.45 and c_i > 0 and c_i == len(cells) - 1 and phase4 != 3:
                continue
            st = clock.resolve_tick(b_start, beat, role="bass", jitter=True)
            vel = max(44, min(122, base_vel + boost + v_delta + rng.randint(-3, 3)))
            notes.append(
                PhraseNote(
                    pitch=pitch,
                    start_tick=st,
                    duration_ticks=max(80, int(dur_b * tpb)),
                    velocity=vel,
                    channel=channel,
                    bar_1based=abs_bar,
                    beat_in_bar=beat,
                    is_accent=(c_i == 0),
                    is_phrase_start=(phase4 == 0 and c_i == 0),
                    is_phrase_end=(phase4 == 3 and c_i == len(cells) - 1),
                    is_chord_change=(c_i == 0),
                    slide_from_semitones=slide,
                )
            )

    return notes


# =============================================================================
# 3. 4-BAR EVOLVING HARMONY / COMPING COMPOSER
# =============================================================================

def compose_harmony_section(
    *,
    genre: str,
    role: str,
    clock: MasterGrooveClock,
    section_start_tick: int,
    section_start_bar: int,
    bars: int,
    bar_voicings: Sequence[List[int]],
    energy: float,
    density: float,
    channel: int,
    is_implicit_bed: bool,
    is_ostinato_instrument: bool,
    rng: random.Random,
    is_pfunk_skank: bool = False,
) -> List[PhraseNote]:
    """Compose 4-bar-evolving chord comping or ostinato locked to ``MasterGrooveClock``."""
    g = normalize_genre(genre)
    tpb = clock.ticks_per_beat
    bar_ticks = clock.ticks_per_bar
    bed_scale = 0.84 if is_implicit_bed else 1.0
    base_vel = max(46, min(106, int(78 * bed_scale * (0.76 + 0.28 * max(0.3, energy)))))
    notes: List[PhraseNote] = []

    for b_off in range(bars):
        abs_bar = section_start_bar + b_off
        phase4 = b_off % 4
        b_start = section_start_tick + b_off * bar_ticks
        voicing = bar_voicings[min(b_off, len(bar_voicings) - 1)]
        if not voicing:
            continue

        if is_pfunk_skank:
            # Parliament / Funkadelic Clavinet offbeat skank (syncopated 8th-swing funk stabs!)
            skank_map = {
                0: [(0.5, 0.30, 0), (1.5, 0.28, -4), (2.5, 0.32, 2), (3.5, 0.28, -6)],
                1: [(0.5, 0.28, -2), (1.5, 0.30, 2), (2.0, 0.24, -8), (3.5, 0.32, 4)],
                2: [(0.5, 0.30, 0), (1.5, 0.28, -4), (2.5, 0.30, 2), (3.0, 0.24, -8), (3.5, 0.28, -2)],
                3: [(0.5, 0.28, -2), (1.5, 0.30, 0), (2.5, 0.32, 4), (3.5, 0.35, 6)],
            }
            upper_voicing = voicing[-3:] if len(voicing) >= 3 else voicing
            for stab_i, (beat, dur_b, v_delta) in enumerate(skank_map[phase4]):
                st = clock.resolve_tick(b_start, beat, role="keys", jitter=True)
                for v_idx, pitch in enumerate(upper_voicing):
                    vel = max(46, min(112, int(base_vel * 0.92) + v_delta - v_idx * 2 + rng.randint(-3, 3)))
                    notes.append(
                        PhraseNote(
                            pitch=min(84, pitch + 12) if pitch < 60 else pitch,
                            start_tick=st,
                            duration_ticks=max(70, int(dur_b * tpb)),
                            velocity=vel,
                            channel=channel,
                            bar_1based=abs_bar,
                            beat_in_bar=beat,
                            is_accent=(stab_i == 2),
                            is_chord_change=(stab_i == 0 and v_idx == 0),
                        )
                    )
            continue

        if is_ostinato_instrument:
            # Cyclical 4-bar evolving krar / harp / plucked ostinato (with breathing rests on bar 4)
            ostinato_patterns = {
                0: [(0.0, 0.55), (1.0, 0.45), (1.5, 0.50), (2.5, 0.55), (3.0, 0.55)],
                1: [(0.0, 0.55), (1.5, 0.50), (2.0, 0.45), (3.0, 0.65)],
                2: [(0.0, 0.55), (1.0, 0.45), (1.5, 0.50), (2.5, 0.55), (3.5, 0.45)],
                3: [(0.0, 0.65), (1.5, 0.60), (2.5, 0.90)],  # Breathing cadence on bar 4
            }
            for step_i, (beat, dur_b) in enumerate(ostinato_patterns[phase4]):
                if beat >= clock.beats_per_bar:
                    continue
                st = clock.resolve_tick(b_start, beat, role=role, jitter=True)
                p = voicing[(step_i + phase4) % len(voicing)]
                vel = max(42, min(104, base_vel + (6 if step_i == 0 else -6) + rng.randint(-4, 4)))
                notes.append(
                    PhraseNote(
                        pitch=p,
                        start_tick=st,
                        duration_ticks=max(80, int(dur_b * tpb)),
                        velocity=vel,
                        channel=channel,
                        bar_1based=abs_bar,
                        beat_in_bar=beat,
                        is_accent=(step_i == 0),
                        is_phrase_start=(step_i == 0),
                        is_phrase_end=(step_i == len(ostinato_patterns[phase4]) - 1),
                        is_chord_change=(step_i == 0),
                    )
                )
            continue

        if role in ("pad", "strings") and g not in ("house", "g_funk", "boom_bap"):
            # Sustained orchestral / pad harmonic bed (ArticulationTranslator adds CC11 bow swells!)
            stabs = [(0.0, clock.beats_per_bar - 0.12, -4)]
        elif g == "g_funk":
            stab_map = {
                0: [(0.0, 1.35, 0), (2.5, 0.95, -6)],
                1: [(0.0, 1.25, 0), (1.5, 0.60, -10), (2.5, 0.95, -6)],
                2: [(0.0, 1.45, 0), (2.5, 0.85, -4)],
                3: [(0.0, 1.20, 0), (2.0, 0.85, -6), (3.5, 0.45, -4)],  # Anticipation into bar 5
            }
            stabs = stab_map[phase4]
        elif g in ("boom_bap", "lofi"):
            # Sample-chop rhythmic phrasing with intentional bar-2/4 syncopated breathing
            stab_map = {
                0: [(0.0, 1.15, 0), (2.5, 0.85, -8)],
                1: [(0.0, 0.95, 0), (1.75, 0.55, -10), (2.75, 0.75, -6)],
                2: [(0.0, 1.25, 0), (2.5, 0.80, -6)],
                3: [(0.0, 0.95, 0), (2.0, 0.85, -8), (3.5, 0.45, -4)],
            }
            stabs = stab_map[phase4]
        elif g in ("ethio_jazz", "jazz"):
            # Conversational jazz comping (never robotic 1-bar repetition!)
            stab_map = {
                0: [(0.0, 1.25, 0), (2.5, 0.95, -8)],
                1: [(0.5, 0.85, -6), (2.0, 1.15, -4)],
                2: [(0.0, 1.15, 0), (1.5, 0.75, -8), (3.0, 0.85, -6)],
                3: [(0.0, 1.45, -2), (2.5, 1.10, -4)],
            }
            stabs = stab_map[phase4]
        elif g in ("trap_soul", "rnb", "neo_soul"):
            stab_map = {
                0: [(0.0, 2.75, 0), (3.0, 0.90, -10)],
                1: [(0.0, 3.60, -2)],
                2: [(0.0, 2.25, 0), (2.5, 1.25, -8)],
                3: [(0.0, 1.85, 0), (2.0, 1.80, -4)],
            }
            stabs = stab_map[phase4]
        elif g == "house":
            stab_map = {
                0: [(0.0, 0.50, 0), (0.75, 0.45, -6), (1.5, 0.55, -4), (2.5, 0.55, -4)],
                1: [(0.0, 0.50, 0), (1.5, 0.50, -6), (2.25, 0.45, -8), (3.25, 0.50, -4)],
                2: [(0.0, 0.50, 0), (0.75, 0.45, -6), (1.5, 0.55, -4), (2.5, 0.55, -4), (3.5, 0.40, -6)],
                3: [(0.0, 0.50, 0), (1.0, 0.50, -4), (2.0, 0.50, -4), (3.0, 0.75, 0)],
            }
            stabs = stab_map[phase4]
        else:
            stabs = [(0.0, clock.beats_per_bar - 0.15, 0)] if phase4 % 2 == 0 else [(0.0, 1.85, 0), (2.0, 1.85, -6)]

        for stab_i, (beat, dur_b, v_delta) in enumerate(stabs):
            if beat >= clock.beats_per_bar:
                continue
            st = clock.resolve_tick(b_start, beat, role=role, jitter=True)
            for v_idx, pitch in enumerate(voicing):
                vel = max(36, min(114, base_vel + v_delta - v_idx * 2 + rng.randint(-3, 3)))
                notes.append(
                    PhraseNote(
                        pitch=pitch,
                        start_tick=st,
                        duration_ticks=max(90, int(dur_b * tpb)),
                        velocity=vel,
                        channel=channel,
                        bar_1based=abs_bar,
                        beat_in_bar=beat,
                        is_accent=(stab_i == 0),
                        is_phrase_start=(stab_i == 0 and v_idx == 0),
                        is_phrase_end=(stab_i == len(stabs) - 1 and v_idx == len(voicing) - 1),
                        is_chord_change=(stab_i == 0 and v_idx == 0),
                    )
                )

    return notes


# =============================================================================
# 4. 4/8-BAR A-A'-B-A'' MOTIF MELODY COMPOSER
# =============================================================================

def _scale_for_melody(genre: str, key: str, mode: str, octave: int) -> List[int]:
    g = normalize_genre(genre)
    if g in ("ethio_jazz", "ethiopian_traditional"):
        st = ScaleType.TIZITA_MINOR if mode != "major" else ScaleType.TIZITA_MAJOR
    elif g == "eskista":
        st = ScaleType.BATI_MINOR if mode != "major" else ScaleType.BATI_MAJOR
    elif g == "g_funk":
        st = ScaleType.DORIAN if mode == "dorian" else ScaleType.MINOR
    else:
        st = {
            "major": ScaleType.MAJOR,
            "minor": ScaleType.MINOR,
            "dorian": ScaleType.DORIAN,
            "phrygian": ScaleType.PHRYGIAN,
            "lydian": ScaleType.LYDIAN,
            "mixolydian": ScaleType.MIXOLYDIAN,
            "locrian": ScaleType.LOCRIAN,
        }.get(mode, ScaleType.MINOR)
    pool = get_scale_notes(key, st, octave=octave, num_octaves=2)
    low = (octave + 1) * 12
    high = low + 15
    filtered = [p for p in pool if low <= p <= high]
    return filtered or [low, low + 3, low + 5, low + 7, low + 10, low + 12]


def compose_melody_section(
    *,
    genre: str,
    key: str,
    mode: str,
    clock: MasterGrooveClock,
    section_start_tick: int,
    section_start_bar: int,
    bars: int,
    bar_chord_pcs: Sequence[Tuple[int, ...]],
    octave: int,
    energy: float,
    density: float,
    channel: int,
    section_type: str,
    lead_slot_index: int,
    total_lead_tracks: int,
    breakdown_bars: Sequence[int],
    rng: random.Random,
) -> List[PhraseNote]:
    """Compose a cohesive 4-bar A -> A' -> B -> A'' melodic phrase with rests & cadence."""
    g = normalize_genre(genre)
    tpb = clock.ticks_per_beat
    bar_ticks = clock.ticks_per_bar
    bd_set = set(breakdown_bars)
    scale_pool = _scale_for_melody(g, key, mode, octave)
    base_vel = max(56, min(112, int(82 * (0.74 + 0.30 * max(0.3, energy)))))

    is_chorus = section_type in ("chorus", "drop")
    is_sparse = section_type in ("intro", "outro", "breakdown")

    # Build a 2-bar seed motif A as (beat_in_bar, duration_beats, scale_degree_delta)
    # Deliberately leaves 25-45% negative space (rests) so phrases breathe naturally!
    if g == "g_funk":
        # Classic West Coast / P-Funk singing portamento hook (calls in bar 1, funky bend answer in bar 2)
        motif_bar1 = [(0.0, 1.05, 0), (1.0, 0.55, 2), (1.5, 0.95, 3), (2.5, 1.15, 2)]
        motif_bar2 = [(0.5, 0.75, 1), (1.5, 0.85, 2), (2.5, 1.10, 0)]
    elif g in ("ethio_jazz", "ethiopian_traditional", "eskista"):
        # Expressive Mulatu Qenet horn/washint phrasing (singing 5-note Tizita/Bati arc + breath rest)
        motif_bar1 = [(0.0, 0.80, 0), (1.0, 0.50, 2), (1.5, 0.95, 3), (2.5, 1.05, 2)]
        motif_bar2 = [(0.0, 0.65, 1), (1.0, 0.85, 2), (2.0, 1.20, 0)]  # Beat 3-4 breath space!
    elif g in ("trap_soul", "rnb", "neo_soul", "lofi"):
        motif_bar1 = [(0.5, 0.95, 0), (1.75, 0.85, 1), (3.0, 0.80, -1)]
        motif_bar2 = [(0.0, 1.45, 0)]  # Generous negative space
    elif g == "house":
        motif_bar1 = [(0.0, 0.60, 0), (0.75, 0.55, 2), (1.5, 0.75, 1), (2.5, 0.70, 0)]
        motif_bar2 = [(0.75, 0.60, 1), (1.5, 0.85, 2), (2.5, 0.65, 0)]
    else:
        motif_bar1 = [(0.0, 0.90, 0), (1.0, 0.70, 1), (2.0, 1.10, 2)]
        motif_bar2 = [(0.5, 0.80, 1), (1.5, 1.20, 0)]

    # Anchor pitch index in scale_pool (shifted slightly for chorus lift or 2nd lead)
    anchor_idx = min(len(scale_pool) - 1, max(1, (2 if is_chorus else 1) + (lead_slot_index % 2)))
    notes: List[PhraseNote] = []

    for b_off in range(bars):
        abs_bar = section_start_bar + b_off
        if abs_bar in bd_set:
            continue

        # 2-bar call-and-response alternation when multiple lead tracks exist
        pair_idx = (b_off // 2) % 2  # 0 = bars 1-2, 1 = bars 3-4
        if total_lead_tracks >= 2 and not is_chorus:
            if pair_idx != (lead_slot_index % 2):
                continue
        if is_sparse and (b_off % 2 == 1):
            continue

        phase4 = b_off % 4  # 0,1 = A (antecedent); 2,3 = A'/B (consequent + cadence)
        b_start = section_start_tick + b_off * bar_ticks
        chord_pcs = set(bar_chord_pcs[min(b_off, len(bar_chord_pcs) - 1)])
        chord_tones = [p for p in scale_pool if (p % 12) in chord_pcs] or scale_pool

        if phase4 == 0:
            cells = motif_bar1
            lift = 0
        elif phase4 == 1:
            cells = motif_bar2
            lift = 0
        elif phase4 == 2:
            # B / A' variation: gentle melodic lift (+1 scale step) and slight rhythmic shift
            cells = [(b, d, delta + 1) for b, d, delta in motif_bar1]
            lift = 1
        else:
            # Consequent cadence bar: resolve gracefully onto a chord tone
            cells = motif_bar2
            lift = 0

        if density < 0.45 and len(cells) > 2:
            cells = cells[:2]

        for c_i, (beat, dur_b, delta) in enumerate(cells):
            if beat >= clock.beats_per_bar:
                continue
            target_idx = max(0, min(len(scale_pool) - 1, anchor_idx + lift + delta))
            candidate = scale_pool[target_idx]

            # Snap phrase entry & cadential endings to nearest chord tone for harmonic coherence
            if c_i == 0 or (phase4 in (1, 3) and c_i == len(cells) - 1):
                pitch = min(chord_tones, key=lambda p: abs(p - candidate))
            else:
                pitch = candidate

            st = clock.resolve_tick(b_start, beat, role="lead", jitter=True)
            # Phrase velocity arch: gentle rise to middle, taper on resolution
            arch = 6 if (c_i == len(cells) // 2) else (-4 if c_i == len(cells) - 1 else 2)
            vel = max(50, min(115, base_vel + arch + rng.randint(-3, 3)))
            slide = -2 if (g in ("g_funk", "ethio_jazz", "ethiopian_traditional") and c_i == 0 and phase4 in (0, 2)) else 0

            notes.append(
                PhraseNote(
                    pitch=pitch,
                    start_tick=st,
                    duration_ticks=max(100, int(dur_b * tpb)),
                    velocity=vel,
                    channel=channel,
                    bar_1based=abs_bar,
                    beat_in_bar=beat,
                    is_accent=(c_i == 0),
                    is_phrase_start=(c_i == 0),
                    is_phrase_end=(c_i == len(cells) - 1),
                    slide_from_semitones=slide,
                )
            )

    return notes


__all__ = [
    "PhraseNote",
    "compose_drum_section",
    "compose_bass_section",
    "compose_harmony_section",
    "compose_melody_section",
]
