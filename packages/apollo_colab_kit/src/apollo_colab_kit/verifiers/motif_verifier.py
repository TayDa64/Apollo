"""Pure-Python smart MIR guardrails for ``custom_motifs_v1``.

Preserves musical soul (short off-beat blues/chromatic passing tones stay
untouched) while auto-repairing ONLY hard violations:
1. Out-of-range shrieks or mud -> smooth octave folding into role canonical bounds.
2. Sustained downbeat minor-2nd (1 st) or tritone (6 st) clashes against active
   chord tones -> clean nudge to nearest chord/scale tone.
3. Wall-to-wall ``< 15%`` breathing rest ratio on melodic roles (``lead``, ``pad``)
   -> overlap pruning and tail trimming to guarantee ``>= 15%`` breathing rest.

Zero heavy dependencies: stdlib + Pydantic v2 + ``instrument_ranges`` only.
"""

from __future__ import annotations

import re
from typing import Any, Dict, List, Optional, Sequence, Tuple, Union

from ..schemas.custom_motifs import (
    CustomMotifsV1,
    MotifEventV1,
    TrackMotifV1,
    validate_custom_motifs,
)
from .instrument_ranges import get_range, note_name_to_midi


# Canonical pitch bounds enforced by the Slice 11 verifier
ROLE_PITCH_RANGES: Dict[str, Tuple[int, int]] = {
    "lead": (60, 86),
    "bass": (28, 55),
    "keys": (48, 79),
    "pad": (48, 76),
    "drums": (35, 81),
}

MIN_MELODIC_REST_RATIO: float = 0.15
MELODIC_REST_ROLES = frozenset({"lead", "pad"})

_ROOT_TO_PC: Dict[str, int] = {
    "C": 0, "B#": 0, "C#": 1, "Db": 1, "DB": 1,
    "D": 2, "D#": 3, "Eb": 3, "EB": 3,
    "E": 4, "Fb": 4, "FB": 4, "F": 5, "E#": 5,
    "F#": 6, "Gb": 6, "GB": 6, "G": 7,
    "G#": 8, "Ab": 8, "AB": 8, "A": 9,
    "A#": 10, "Bb": 10, "BB": 10, "B": 11, "Cb": 11, "CB": 11,
}

_MODE_SCALES: Dict[str, Tuple[int, ...]] = {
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
    "minor_pentatonic": (0, 3, 5, 7, 10),
    "pentatonic_major": (0, 2, 4, 7, 9),
    "major_pentatonic": (0, 2, 4, 7, 9),
    "blues": (0, 3, 5, 6, 7, 10),
    "tizita": (0, 2, 4, 7, 9),
    "tizita_major": (0, 2, 4, 7, 9),
    "tizita_minor": (0, 2, 3, 7, 8),
    "bati": (0, 4, 5, 7, 11),
    "bati_major": (0, 4, 5, 7, 11),
    "bati_minor": (0, 3, 5, 7, 10),
    "ambassel": (0, 1, 5, 7, 8),
    "anchihoye": (0, 1, 5, 6, 9),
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


def _key_to_pc(key: str) -> int:
    cleaned = str(key or "C").strip()
    if cleaned in _ROOT_TO_PC:
        return _ROOT_TO_PC[cleaned]
    if len(cleaned) >= 2 and cleaned[:2] in _ROOT_TO_PC:
        return _ROOT_TO_PC[cleaned[:2]]
    upper = cleaned.upper()
    if upper in _ROOT_TO_PC:
        return _ROOT_TO_PC[upper]
    if upper and upper[0] in _ROOT_TO_PC:
        return _ROOT_TO_PC[upper[0]]
    return 0


def _scale_intervals_for_mode(mode: str) -> Tuple[int, ...]:
    norm = re.sub(r"[^a-z0-9]+", "_", str(mode or "minor").strip().lower()).strip("_")
    if norm in _MODE_SCALES:
        return _MODE_SCALES[norm]
    if "maj" in norm:
        return _MODE_SCALES["major"]
    return _MODE_SCALES["minor"]


def _parse_chord_pitch_classes(symbol: str, *, key: str, mode: str) -> Tuple[int, ...]:
    cleaned = str(symbol or "").strip()
    m = _CHORD_RE.match(cleaned)
    if not m:
        root_pc = _key_to_pc(key)
        is_minor = "maj" not in str(mode or "minor").strip().lower()
        ivs = (0, 3, 7) if is_minor else (0, 4, 7)
        return tuple((root_pc + iv) % 12 for iv in ivs)

    root_name = m.group(1).upper() + (m.group(2) or "")
    root_pc = _ROOT_TO_PC.get(root_name, _key_to_pc(key))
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

    pcs = tuple(dict.fromkeys((root_pc + iv) % 12 for iv in ivs))
    return pcs


def _role_bounds(role: str) -> Tuple[int, int]:
    if role in ROLE_PITCH_RANGES:
        return ROLE_PITCH_RANGES[role]
    r = get_range(role)
    return (r.low, r.high)


def _base_tonic_midi_for_role(role: str, key: str) -> int:
    pc = _key_to_pc(key)
    if role == "bass":
        return note_name_to_midi(key, 2)
    if role in ("keys", "pad"):
        return note_name_to_midi(key, 4)
    if role == "lead":
        # Center lead tonic near MIDI 66..77 inside canonical [60..86]
        octv = 5 if pc <= 5 else 4
        return note_name_to_midi(key, octv)
    return note_name_to_midi(key, 4)


def resolve_motif_event_pitch(
    ev: MotifEventV1,
    *,
    role: str,
    key: str = "C",
    mode: str = "minor",
    scale_intervals: Optional[Sequence[int]] = None,
) -> int:
    """Resolve a ``MotifEventV1`` (``midi_note`` or ``scale_degree``) to a raw MIDI pitch."""
    if ev.midi_note is not None:
        return int(ev.midi_note) + int(ev.octave_offset) * 12

    deg = int(ev.scale_degree or 0)
    if role == "drums":
        return max(35, min(81, 36 + deg))

    ivs = tuple(scale_intervals) if scale_intervals else _scale_intervals_for_mode(mode)
    if not ivs:
        ivs = _MODE_SCALES["minor"]
    oct_shift, deg_idx = divmod(deg, len(ivs))
    base_tonic = _base_tonic_midi_for_role(role, key)
    return base_tonic + (oct_shift + int(ev.octave_offset)) * 12 + int(ivs[deg_idx])


def _fold_pitch_to_bounds(pitch: int, low: int, high: int) -> int:
    p = int(pitch)
    while p < low:
        p += 12
    while p > high:
        p -= 12
    return max(low, min(high, p))


def _is_strong_beat(beat: float) -> bool:
    return abs(beat - round(beat)) < 1e-6


def _is_offbeat_passing_slot(beat: float, duration: float) -> bool:
    return (not _is_strong_beat(beat)) and duration <= 0.5 + 1e-9


def _has_hard_harmonic_clash(note_pc: int, chord_pcs: Sequence[int]) -> bool:
    if not chord_pcs:
        return False
    chord_set = {c % 12 for c in chord_pcs}
    if (note_pc % 12) in chord_set:
        return False
    for c_pc in chord_set:
        dist = min((note_pc - c_pc) % 12, (c_pc - note_pc) % 12)
        if dist in (1, 6):
            return True
    return False


def _nearest_consonant_pitch(
    pitch: int,
    *,
    low: int,
    high: int,
    chord_pcs: Sequence[int],
    scale_pcs: Sequence[int],
) -> int:
    chord_set = {c % 12 for c in chord_pcs}
    scale_set = {s % 12 for s in scale_pcs}

    chord_candidates = [p for p in range(low, high + 1) if (p % 12) in chord_set]
    if chord_candidates:
        return min(chord_candidates, key=lambda p: (abs(p - pitch), p))

    scale_candidates = [
        p
        for p in range(low, high + 1)
        if (p % 12) in scale_set and not _has_hard_harmonic_clash(p % 12, chord_pcs)
    ]
    if scale_candidates:
        return min(scale_candidates, key=lambda p: (abs(p - pitch), p))

    return max(low, min(high, pitch))


def _rebuild_event_with_pitch(
    ev: MotifEventV1,
    new_pitch: int,
    *,
    role: str,
    key: str,
    mode: str,
    scale_intervals: Sequence[int],
) -> MotifEventV1:
    clamped = max(0, min(127, int(new_pitch)))
    if ev.midi_note is not None:
        return MotifEventV1(
            beat=ev.beat,
            duration=ev.duration,
            velocity=ev.velocity,
            midi_note=clamped,
            scale_degree=ev.scale_degree,
            octave_offset=0,
            articulation=ev.articulation,
        )

    # Event originally used scale_degree only: preserve scale_degree when cleanly representable
    base_tonic = _base_tonic_midi_for_role(role, key)
    rel = clamped - base_tonic
    oct_delta, pc_offset = divmod(rel, 12)
    if pc_offset in scale_intervals:
        deg_idx = list(scale_intervals).index(pc_offset)
        cand_degree = oct_delta * len(scale_intervals) + deg_idx
        if -14 <= cand_degree <= 21:
            return MotifEventV1(
                beat=ev.beat,
                duration=ev.duration,
                velocity=ev.velocity,
                midi_note=None,
                scale_degree=cand_degree,
                octave_offset=0,
                articulation=ev.articulation,
            )

    # Non-scale chord tone (or extreme octave): pin directly with midi_note
    return MotifEventV1(
        beat=ev.beat,
        duration=ev.duration,
        velocity=ev.velocity,
        midi_note=clamped,
        scale_degree=None,
        octave_offset=0,
        articulation=ev.articulation,
    )


def _compute_rest_ratio(events: Sequence[MotifEventV1], total_beats: float) -> float:
    if total_beats <= 0.0:
        return 1.0
    intervals: List[Tuple[float, float]] = []
    for ev in events:
        s = max(0.0, min(total_beats, float(ev.beat)))
        e = max(s, min(total_beats, float(ev.beat) + float(ev.duration)))
        if e > s + 1e-6:
            intervals.append((s, e))
    if not intervals:
        return 1.0
    intervals.sort(key=lambda iv: (iv[0], iv[1]))
    merged: List[List[float]] = [[intervals[0][0], intervals[0][1]]]
    for s, e in intervals[1:]:
        if s <= merged[-1][1] + 1e-6:
            if e > merged[-1][1]:
                merged[-1][1] = e
        else:
            merged.append([s, e])
    covered = sum(e - s for s, e in merged)
    return max(0.0, 1.0 - (covered / total_beats))


def _repair_breathing_space(
    events: List[MotifEventV1],
    total_beats: float,
    min_rest_ratio: float = MIN_MELODIC_REST_RATIO,
) -> Tuple[List[MotifEventV1], int]:
    """Ensure melodic roles (``lead``, ``pad``) have at least ``min_rest_ratio`` breathing rest."""
    if not events or _compute_rest_ratio(events, total_beats) >= min_rest_ratio - 1e-9:
        return events, 0

    working = list(events)
    repaired_count = 0

    # Pass 1: Prune lowest-velocity overlapping filler events
    while len(working) > 1 and _compute_rest_ratio(working, total_beats) < min_rest_ratio:
        overlap_candidates: List[Tuple[int, int]] = []
        for idx, ev in enumerate(working):
            s_i = ev.beat
            e_i = min(total_beats, ev.beat + ev.duration)
            dur_i = max(1e-6, e_i - s_i)
            for j, other in enumerate(working):
                if j == idx:
                    continue
                s_j = other.beat
                e_j = min(total_beats, other.beat + other.duration)
                ov = min(e_i, e_j) - max(s_i, s_j)
                if ov >= 0.35 * dur_i and other.velocity >= ev.velocity:
                    overlap_candidates.append((ev.velocity, idx))
                    break
        if not overlap_candidates:
            break
        overlap_candidates.sort(key=lambda item: (item[0], -item[1]))
        drop_idx = overlap_candidates[0][1]
        working.pop(drop_idx)
        repaired_count += 1

    if _compute_rest_ratio(working, total_beats) >= min_rest_ratio - 1e-9:
        return working, repaired_count

    # Pass 2: Trim tail durations cleanly to create breathing gaps between notes
    working.sort(key=lambda e: (e.beat, -e.velocity))
    coverage = 1.0 - _compute_rest_ratio(working, total_beats)
    target_coverage = max(0.50, 1.0 - min_rest_ratio - 0.04)  # Aim ~19% rest for safe margin
    scale = min(0.80, target_coverage / max(0.01, coverage))

    trimmed: List[MotifEventV1] = []
    for idx, ev in enumerate(working):
        next_beat = total_beats
        for nxt in working[idx + 1 :]:
            if nxt.beat > ev.beat + 1e-6:
                next_beat = nxt.beat
                break
        max_slot = max(0.125, next_beat - ev.beat)
        new_dur = round(max(0.125, min(ev.duration * scale, max_slot * scale)), 4)
        if new_dur < ev.duration - 1e-6:
            repaired_count += 1
            trimmed.append(
                MotifEventV1(
                    beat=ev.beat,
                    duration=new_dur,
                    velocity=ev.velocity,
                    midi_note=ev.midi_note,
                    scale_degree=ev.scale_degree,
                    octave_offset=ev.octave_offset,
                    articulation=ev.articulation,
                )
            )
        else:
            trimmed.append(ev)
    working = trimmed

    # Pass 3: Fallback pruning of lowest-velocity events if still wall-to-wall
    while len(working) > 1 and _compute_rest_ratio(working, total_beats) < min_rest_ratio:
        drop_idx = min(range(len(working)), key=lambda i: (working[i].velocity, -working[i].beat))
        working.pop(drop_idx)
        repaired_count += 1

    # Single giant sustained note covering >85% of the motif window
    if len(working) == 1 and _compute_rest_ratio(working, total_beats) < min_rest_ratio:
        ev = working[0]
        capped_dur = round(max(0.25, (1.0 - min_rest_ratio - 0.03) * total_beats), 4)
        working[0] = MotifEventV1(
            beat=ev.beat,
            duration=min(ev.duration, capped_dur),
            velocity=ev.velocity,
            midi_note=ev.midi_note,
            scale_degree=ev.scale_degree,
            octave_offset=ev.octave_offset,
            articulation=ev.articulation,
        )
        repaired_count += 1

    return working, repaired_count


def verify_and_repair_motifs(
    motifs: Union[CustomMotifsV1, Dict[str, Any]],
    *,
    key: str = "C",
    mode: str = "minor",
    chord_symbols: Sequence[str] = (),
    genre: str = "",
) -> Tuple[CustomMotifsV1, Dict[str, Any]]:
    """Validate and smart-repair ``custom_motifs_v1`` while preserving musical passing tones.

    Returns ``(repaired_motifs, report)`` where ``report`` includes:
    - ``accepted_roles``: roles with >= 1 valid event after smart repair
    - ``fallback_roles``: roles dropped to procedural fallback (0 valid events)
    - ``repaired_events_count``: count of events modified/pruned for hard violations
    - ``preserved_passing_tones_count``: count of short off-beat chromatic/blues passing
      tones intentionally preserved untouched
    """
    _ = genre
    model = validate_custom_motifs(motifs)
    tonic_pc = _key_to_pc(key)
    scale_ivs = _scale_intervals_for_mode(mode)
    scale_pcs = tuple((tonic_pc + iv) % 12 for iv in scale_ivs)

    parsed_chords: List[Tuple[int, ...]] = [
        _parse_chord_pitch_classes(sym, key=key, mode=mode)
        for sym in chord_symbols
        if str(sym or "").strip()
    ]
    default_chord_pcs = _parse_chord_pitch_classes("", key=key, mode=mode)

    accepted_roles: List[str] = []
    fallback_roles: List[str] = []
    repaired_events_count = 0
    preserved_passing_tones_count = 0
    repairs_log: List[str] = []
    rest_ratios: Dict[str, float] = {}
    repaired_track_motifs: List[TrackMotifV1] = []

    for track_motif in model.motifs:
        role = track_motif.role
        total_beats = float(track_motif.bars) * 4.0
        low, high = _role_bounds(role)

        if not track_motif.events:
            fallback_roles.append(role)
            repairs_log.append(f"{role}: 0 events -> fallback")
            continue

        cleaned_events: List[MotifEventV1] = []

        for ev in track_motif.events:
            if ev.beat >= total_beats - 1e-6:
                repaired_events_count += 1
                repairs_log.append(f"{role}@{ev.beat}: out of {track_motif.bars}-bar window -> dropped")
                continue

            cur_ev = ev
            event_repaired = False

            # Clamp duration cleanly if it overflows motif span
            if cur_ev.beat + cur_ev.duration > total_beats + 1e-6:
                clamped_dur = round(max(0.0625, total_beats - cur_ev.beat), 4)
                cur_ev = MotifEventV1(
                    beat=cur_ev.beat,
                    duration=clamped_dur,
                    velocity=cur_ev.velocity,
                    midi_note=cur_ev.midi_note,
                    scale_degree=cur_ev.scale_degree,
                    octave_offset=cur_ev.octave_offset,
                    articulation=cur_ev.articulation,
                )
                event_repaired = True

            if role == "drums":
                cleaned_events.append(cur_ev)
                if event_repaired:
                    repaired_events_count += 1
                continue

            pitch = resolve_motif_event_pitch(
                cur_ev,
                role=role,
                key=key,
                mode=mode,
                scale_intervals=scale_ivs,
            )

            # 1) Hard violation: out-of-range shriek or mud -> smooth octave fold
            if pitch < low or pitch > high:
                folded = _fold_pitch_to_bounds(pitch, low, high)
                repairs_log.append(f"{role}@{cur_ev.beat}: pitch {pitch} folded to {folded} [{low}..{high}]")
                pitch = folded
                cur_ev = _rebuild_event_with_pitch(
                    cur_ev,
                    pitch,
                    role=role,
                    key=key,
                    mode=mode,
                    scale_intervals=scale_ivs,
                )
                event_repaired = True

            # Active chord for this event's bar
            bar_idx = int(cur_ev.beat // 4.0)
            active_chord_pcs = (
                parsed_chords[bar_idx % len(parsed_chords)]
                if parsed_chords
                else default_chord_pcs
            )
            note_pc = pitch % 12

            # Preserve musical soul: short off-beat chromatic/blues passing tones stay untouched!
            if _is_offbeat_passing_slot(cur_ev.beat, cur_ev.duration):
                if note_pc not in scale_pcs or _has_hard_harmonic_clash(note_pc, active_chord_pcs):
                    preserved_passing_tones_count += 1
            elif _is_strong_beat(cur_ev.beat) and cur_ev.duration > 0.5 + 1e-9:
                # 2) Hard violation: sustained downbeat minor-2nd or tritone clash
                if _has_hard_harmonic_clash(note_pc, active_chord_pcs):
                    nudged = _nearest_consonant_pitch(
                        pitch,
                        low=low,
                        high=high,
                        chord_pcs=active_chord_pcs,
                        scale_pcs=scale_pcs,
                    )
                    if nudged != pitch:
                        repairs_log.append(
                            f"{role}@{cur_ev.beat}: sustained clash {pitch} nudged to {nudged}"
                        )
                        pitch = nudged
                        cur_ev = _rebuild_event_with_pitch(
                            cur_ev,
                            pitch,
                            role=role,
                            key=key,
                            mode=mode,
                            scale_intervals=scale_ivs,
                        )
                        event_repaired = True

            if event_repaired:
                repaired_events_count += 1
            cleaned_events.append(cur_ev)

        if not cleaned_events:
            fallback_roles.append(role)
            repairs_log.append(f"{role}: 0 valid events -> fallback")
            continue

        # 3) Hard violation: wall-to-wall < 15% breathing rest ratio on melodic roles (lead, pad)
        if role in MELODIC_REST_ROLES:
            before_rest = _compute_rest_ratio(cleaned_events, total_beats)
            if before_rest < MIN_MELODIC_REST_RATIO - 1e-9:
                cleaned_events, rest_repairs = _repair_breathing_space(
                    cleaned_events,
                    total_beats,
                    min_rest_ratio=MIN_MELODIC_REST_RATIO,
                )
                repaired_events_count += rest_repairs
                after_rest = _compute_rest_ratio(cleaned_events, total_beats)
                repairs_log.append(
                    f"{role}: breathing rest {before_rest:.2%} -> {after_rest:.2%}"
                )
        rest_ratios[role] = round(_compute_rest_ratio(cleaned_events, total_beats), 4)

        repaired_track_motifs.append(
            TrackMotifV1(
                role=role,
                bars=track_motif.bars,
                events=cleaned_events,
                source=track_motif.source,
                rationale=track_motif.rationale,
            )
        )
        accepted_roles.append(role)

    repaired_model = CustomMotifsV1(
        schema_version=model.schema_version,
        plan_hash=model.plan_hash,
        motifs=repaired_track_motifs,
    )
    report: Dict[str, Any] = {
        "accepted_roles": accepted_roles,
        "fallback_roles": fallback_roles,
        "repaired_events_count": repaired_events_count,
        "preserved_passing_tones_count": preserved_passing_tones_count,
        "rest_ratios": rest_ratios,
        "repairs": repairs_log,
    }
    return repaired_model, report


__all__ = [
    "ROLE_PITCH_RANGES",
    "MIN_MELODIC_REST_RATIO",
    "MELODIC_REST_ROLES",
    "resolve_motif_event_pitch",
    "verify_and_repair_motifs",
]
