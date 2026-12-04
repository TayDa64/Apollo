"""Pure-Python + mido symbolic MIR & critic feature extraction.

Implements deterministic, zero-heavy-dependency MIR metrics (stdlib + ``mido``
only) used by the Apollo Slice 4 verifier suite and RLVR reward functions:

- ``score_triangular_band``: smooth triangular band scorer ``s(x; a, mu, b)``
- ``compute_scale_consistency`` (SC): exact pack scale / qenet interval adherence
- ``compute_pitch_class_entropy`` (PCE): Shannon entropy over 1-bar & 4-bar windows
- ``compute_groove_pattern_similarity`` (GPS): pairwise bar onset similarity + exemplar match
- ``compute_syncopation_index`` (SYNC): meter-aware Longuet-Higgins & Lee / Witek index
  supporting 4/4 (16-step), 6/8 (12-step compound), 3/4 (12-step), and 12/8 (24-step) trees
- ``compute_empty_bar_ratio`` (EB): global & per-track dead-air ratio
- ``compute_polyphony_rate`` (POLY): duration-weighted simultaneous voices (chords vs lead)
- ``compute_repetition_penalty`` (P_rep): 4-bar copy-paste repeat penalty
- ``compute_batch_novelty_penalty`` (P_dup): Jaccard batch novelty penalty

Preserves full backward compatibility with ``CriticFeatures``,
``extract_critic_features_from_midi``, ``extract_note_events_from_midi``, and
``extract_note_tuples_from_midi``.
"""

from __future__ import annotations

import math
from collections import Counter, defaultdict
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Dict, Iterable, List, Mapping, Optional, Sequence, Set, Tuple, Union


# =============================================================================
# NOTE & SCALE HELPERS
# =============================================================================

NOTE_NAME_TO_PC: Dict[str, int] = {
    "C": 0,
    "B#": 0,
    "C#": 1,
    "DB": 1,
    "D": 2,
    "D#": 3,
    "EB": 3,
    "E": 4,
    "FB": 4,
    "E#": 5,
    "F": 5,
    "F#": 6,
    "GB": 6,
    "G": 7,
    "G#": 8,
    "AB": 8,
    "A": 9,
    "A#": 10,
    "BB": 10,
    "B": 11,
    "CB": 11,
}

# Canonical LHL (1984) / Witek (2014) metric weight trees
_METRIC_WEIGHT_TREES: Dict[Tuple[int, int], Tuple[int, ...]] = {
    # 4/4: 16 sixteenth-note positions
    (4, 4): (0, -4, -3, -4, -2, -4, -3, -4, -1, -4, -3, -4, -2, -4, -3, -4),
    # 6/8: 12 sixteenth-note positions (compound 3+3 duple)
    (6, 8): (0, -3, -2, -3, -2, -3, -1, -3, -2, -3, -2, -3),
    # 3/4: 12 sixteenth-note positions (simple triple)
    (3, 4): (0, -3, -2, -3, -1, -3, -2, -3, -1, -3, -2, -3),
    # 2/4: 8 sixteenth-note positions (simple duple)
    (2, 4): (0, -3, -2, -3, -1, -3, -2, -3),
    # 12/8: 24 sixteenth-note positions (compound quadruple)
    (12, 8): (
        0, -4, -3, -4, -3, -4,
        -2, -4, -3, -4, -3, -4,
        -1, -4, -3, -4, -3, -4,
        -2, -4, -3, -4, -3, -4,
    ),
}

_CHORD_ROLE_TOKENS = (
    "chord", "keys", "key", "piano", "rhodes", "organ", "pad", "epiano",
    "guitar", "clav", "harp", "strings", "harmony", "comp",
)
_LEAD_ROLE_TOKENS = (
    "lead", "melody", "melodic", "sax", "trumpet", "flute", "synth_lead",
    "whine", "vocal", "krar", "masinko", "washint", "solo", "brass",
)
_BASS_ROLE_TOKENS = ("bass", "808", "sub", "log_drum", "logdrum")

_PREFIX_ROLE_MAP: Dict[str, str] = {
    "drums": "drums",
    "drum": "drums",
    "percussion": "drums",
    "perc": "drums",
    "bass": "bass",
    "sub": "bass",
    "keys": "keys",
    "key": "keys",
    "chords": "keys",
    "chord": "keys",
    "harmony": "keys",
    "piano": "keys",
    "guitar": "keys",
    "brass": "keys",
    "pad": "pad",
    "strings": "strings",
    "string": "strings",
    "lead": "lead",
    "melody": "lead",
    "solo": "lead",
    "fx": "fx",
}


def classify_track_role(track_name: str, channel: int = 0) -> Optional[str]:
    """Classify a MIDI track role strictly from its ``'Role: ...'`` track-name prefix.

    Returns ``'drums'`` on GM percussion channel 9, or one of
    ``'drums' | 'bass' | 'keys' | 'lead' | 'pad' | 'strings' | 'fx'`` when
    *track_name* starts with a recognized ``'<Role>:'`` prefix. Returns ``None``
    for unnamed or unprefixed tracks so legacy fixtures keep exact fallback behavior.
    """
    if int(channel) == 9:
        return "drums"
    raw = str(track_name or "").strip()
    if ":" not in raw:
        return None
    prefix = raw.split(":", 1)[0].strip().lower()
    return _PREFIX_ROLE_MAP.get(prefix)


def note_name_to_pitch_class(key: Union[int, str]) -> int:
    """Convert a key name (e.g. ``'A'``, ``'F#'``, ``'Bb'``) or int into pitch class ``0..11``."""
    if isinstance(key, int) and not isinstance(key, bool):
        return key % 12
    cleaned = str(key or "C").strip()
    if not cleaned:
        return 0
    if len(cleaned) >= 2 and cleaned[1] in ("#", "b", "B"):
        token = cleaned[:2].upper()
    else:
        token = cleaned[:1].upper()
    return NOTE_NAME_TO_PC.get(token, 0)


def score_triangular_band(x: float, a: float, mu: float, b: float) -> float:
    """Smooth triangular band scorer ``s(x; a, mu, b)`` bounded in ``[0.0, 1.0]``.

    - Returns ``1.0`` at ``x == mu``.
    - Linearly rises from ``0.0`` at ``a`` to ``1.0`` at ``mu`` for ``a <= x < mu``.
    - Linearly decays from ``1.0`` at ``mu`` to ``0.0`` at ``b`` for ``mu < x <= b``.
    - Returns ``0.0`` outside ``[a, b]`` or for non-finite inputs.
    """
    if not (math.isfinite(x) and math.isfinite(a) and math.isfinite(mu) and math.isfinite(b)):
        return 0.0
    if x == mu:
        return 1.0
    if a <= x < mu:
        denom = mu - a
        if denom <= 0.0:
            return 0.0
        return max(0.0, min(1.0, 1.0 - abs(x - mu) / denom))
    if mu < x <= b:
        denom = b - mu
        if denom <= 0.0:
            return 0.0
        return max(0.0, min(1.0, 1.0 - abs(x - mu) / denom))
    return 0.0


def _ticks_per_bar(ticks_per_beat: int, time_signature: Tuple[int, int]) -> int:
    num, den = time_signature
    beats_per_bar = float(num) * (4.0 / float(max(den, 1)))
    tpb = int(round(max(ticks_per_beat, 1) * beats_per_bar))
    return max(tpb, 1)


def _steps_per_bar(time_signature: Tuple[int, int]) -> int:
    if time_signature in _METRIC_WEIGHT_TREES:
        return len(_METRIC_WEIGHT_TREES[time_signature])
    num, den = time_signature
    steps = int(round(float(num) * (16.0 / float(max(den, 1)))))
    return max(steps, 4)


def _metric_weights_for_meter(time_signature: Tuple[int, int]) -> Tuple[int, ...]:
    if time_signature in _METRIC_WEIGHT_TREES:
        return _METRIC_WEIGHT_TREES[time_signature]
    q = _steps_per_bar(time_signature)
    weights: List[int] = []
    for step in range(q):
        if step == 0:
            weights.append(0)
        elif q % 2 == 0 and step == q // 2:
            weights.append(-1)
        elif step % 4 == 0:
            weights.append(-2)
        elif step % 2 == 0:
            weights.append(-3)
        else:
            weights.append(-4)
    return tuple(weights)


def _normalize_note_tuples(
    notes: Sequence[Any],
    *,
    exclude_drums: bool = True,
) -> List[Tuple[int, int, int, int]]:
    """Coerce 4-tuples, 6-tuples (note events), or dicts into ``(start, dur, pitch, vel)``."""
    out: List[Tuple[int, int, int, int]] = []
    for item in notes:
        if isinstance(item, (tuple, list)):
            if len(item) >= 6:
                start, dur, pitch, vel, ch = (
                    int(item[0]),
                    int(item[1]),
                    int(item[2]),
                    int(item[3]),
                    int(item[4]),
                )
                if exclude_drums and ch == 9:
                    continue
                if vel > 0:
                    out.append((start, max(0, dur), pitch, vel))
            elif len(item) >= 4:
                start, dur, pitch, vel = int(item[0]), int(item[1]), int(item[2]), int(item[3])
                if vel > 0:
                    out.append((start, max(0, dur), pitch, vel))
            elif len(item) >= 3:
                out.append((int(item[0]), int(item[1]), int(item[2]), 80))
        elif isinstance(item, Mapping):
            ch = int(item.get("channel", 0))
            if exclude_drums and ch == 9:
                continue
            vel = int(item.get("velocity", 80))
            if vel > 0:
                start = int(item.get("start_tick", item.get("tick", 0)))
                dur = max(0, int(item.get("duration", item.get("duration_ticks", 240))))
                pitch = int(item.get("pitch", item.get("note", 60)))
                out.append((start, dur, pitch, vel))
    return out


# =============================================================================
# DATA STRUCTURES
# =============================================================================


@dataclass
class CriticFeatures:
    voicings: List[List[int]]
    bass_notes: List[Dict[str, int]]
    kick_ticks: List[int]
    tension_curve: List[float]
    note_density_per_beat: List[float]
    ticks_per_beat: int


@dataclass
class MidiMirFeatures:
    """Comprehensive deterministic pure-Python MIR metrics for a MIDI file."""

    scale_consistency: float
    pce_1bar: float
    pce_4bar: float
    pce_global: float
    groove_pattern_similarity: float
    syncopation_index: float
    empty_bar_ratio: float
    per_track_empty_bar_ratio: Dict[str, float]
    polyphony_chords: float
    polyphony_lead: float
    polyphony_overall: float
    repetition_penalty: float
    ngram_4bar_repeat_rate: float
    total_bars: int
    ticks_per_beat: int
    time_signature: Tuple[int, int]
    critic_features: CriticFeatures
    fingerprint: Set[str] = field(default_factory=set)
    section_contrast: Optional[float] = None
    breathing_metrics: Dict[str, float] = field(default_factory=dict)


# =============================================================================
# MIDI FILE PARSING (mido + stdlib only)
# =============================================================================


def _iter_note_events(
    midi_source: Union[str, Path, Any],
) -> Tuple[int, List[Tuple[int, int, int, int, int, str]]]:
    """Return ``(ticks_per_beat, notes)`` where notes are
    ``(start_tick, duration_ticks, pitch, velocity, channel, track_name)``.

    Accepts a filesystem path OR an already-loaded ``mido.MidiFile``.
    """
    import mido

    midi = midi_source if isinstance(midi_source, mido.MidiFile) else mido.MidiFile(str(midi_source))
    ticks_per_beat = int(getattr(midi, "ticks_per_beat", 480) or 480)

    notes: List[Tuple[int, int, int, int, int, str]] = []

    for track in midi.tracks:
        abs_tick = 0
        track_name = getattr(track, "name", "") or ""
        active: Dict[Tuple[int, int], Tuple[int, int]] = {}

        for msg in track:
            abs_tick += int(getattr(msg, "time", 0) or 0)

            if not hasattr(msg, "type"):
                continue

            if msg.type == "track_name" and not track_name:
                track_name = str(getattr(msg, "name", "") or "")
            elif msg.type == "note_on" and int(getattr(msg, "velocity", 0) or 0) > 0:
                ch = int(getattr(msg, "channel", 0) or 0)
                pitch = int(getattr(msg, "note", 0) or 0)
                vel = int(getattr(msg, "velocity", 0) or 0)
                active[(ch, pitch)] = (abs_tick, vel)
            elif msg.type in ("note_off", "note_on"):
                if msg.type == "note_on" and int(getattr(msg, "velocity", 0) or 0) != 0:
                    continue
                ch = int(getattr(msg, "channel", 0) or 0)
                pitch = int(getattr(msg, "note", 0) or 0)
                key = (ch, pitch)
                if key in active:
                    start_tick, vel = active.pop(key)
                    duration = max(0, abs_tick - start_tick)
                    notes.append((start_tick, duration, pitch, vel, ch, track_name))

        for (ch, pitch), (start_tick, vel) in list(active.items()):
            duration = max(0, abs_tick - start_tick)
            notes.append((start_tick, duration, int(pitch), int(vel), int(ch), track_name))

    return ticks_per_beat, notes


def extract_note_events_from_midi(
    midi_path: Union[str, Path, Any],
) -> Tuple[int, List[Tuple[int, int, int, int, int, str]]]:
    """Public helper returning ``(ticks_per_beat, note_events)`` from a MIDI file or ``mido.MidiFile``."""
    return _iter_note_events(midi_path)


def extract_note_tuples_from_midi(
    midi_path: Union[str, Path, Any],
) -> Tuple[int, List[Tuple[int, int, int, int]], List[Tuple[int, int, int, int]]]:
    """Return ``(ticks_per_beat, melodic_notes, drum_notes)`` as 4-tuples for ``QualityValidator``."""
    ticks_per_beat, events = _iter_note_events(midi_path)
    melodic: List[Tuple[int, int, int, int]] = []
    drums: List[Tuple[int, int, int, int]] = []
    for start_tick, duration, pitch, velocity, channel, _track in events:
        tup = (int(start_tick), int(duration), int(pitch), int(velocity))
        if channel == 9:
            drums.append(tup)
        else:
            melodic.append(tup)
    return ticks_per_beat, melodic, drums


def extract_critic_features_from_midi(
    midi_path: Union[str, Path, Any],
    *,
    time_signature: Tuple[int, int] = (4, 4),
    tension_curve: Optional[List[float]] = None,
) -> CriticFeatures:
    """Extract deterministic critic inputs from a MIDI file."""
    ticks_per_beat, notes = _iter_note_events(midi_path)

    kick_ticks = sorted(
        int(t)
        for (t, _dur, pitch, vel, ch, _name) in notes
        if ch == 9 and pitch in (35, 36) and vel > 0
    )

    bass_notes = [
        {"tick": int(t), "pitch": int(pitch)}
        for (t, _dur, pitch, vel, ch, _name) in notes
        if ch != 9 and vel > 0 and int(pitch) < 60
    ]

    # Windowed per-track chord-role voicing bucketing (keys/pad/strings via "Role:" prefix)
    # with anchored window max(1, tpb // 24) (20 ticks at 480 tpb). Falls back to exact-tick
    # grouping across all tracks when no track declares a chord-role prefix (unnamed fixtures).
    chord_track_notes: Dict[Tuple[int, str], List[Tuple[int, int]]] = defaultdict(list)
    for (t, _dur, pitch, vel, ch, name) in notes:
        if ch == 9 or vel <= 0:
            continue
        role = classify_track_role(name, ch)
        if role not in ("keys", "pad", "strings"):
            continue
        p = int(pitch)
        if 48 <= p <= 96:
            chord_track_notes[(int(ch), name)].append((int(t), p))

    if chord_track_notes:
        window = max(1, int(ticks_per_beat) // 24)
        timed_voicings: List[Tuple[int, List[int]]] = []
        for _track_key, t_notes in chord_track_notes.items():
            t_notes.sort(key=lambda pair: (pair[0], pair[1]))
            anchor_tick: Optional[int] = None
            cluster: List[int] = []
            for onset, p in t_notes:
                if anchor_tick is None:
                    anchor_tick = onset
                    cluster = [p]
                elif (onset - anchor_tick) <= window:
                    cluster.append(p)
                else:
                    if len(cluster) >= 2:
                        timed_voicings.append((anchor_tick, sorted(cluster)))
                    anchor_tick = onset
                    cluster = [p]
            if anchor_tick is not None and len(cluster) >= 2:
                timed_voicings.append((anchor_tick, sorted(cluster)))
        timed_voicings.sort(key=lambda pair: pair[0])
        voicings = [v for _t, v in timed_voicings]
    else:
        tick_groups: Dict[int, List[int]] = defaultdict(list)
        for (t, _dur, pitch, vel, ch, _name) in notes:
            if ch == 9 or vel <= 0:
                continue
            p = int(pitch)
            if 48 <= p <= 96:
                tick_groups[int(t)].append(p)

        voicings = [
            sorted(v)
            for t, v in sorted(tick_groups.items(), key=lambda kv: kv[0])
            if len(v) >= 2
        ]

    tpbar = _ticks_per_bar(ticks_per_beat, time_signature)

    max_tick = 0
    for (t, dur, _pitch, _vel, _ch, _name) in notes:
        max_tick = max(max_tick, int(t) + int(dur))
    total_bars = max(1, (max_tick // tpbar) + 1)

    bar_counts = [0] * total_bars
    for (t, _dur, _pitch, vel, ch, _name) in notes:
        if ch == 9 or vel <= 0:
            continue
        bar = int(t) // tpbar
        if 0 <= bar < total_bars:
            bar_counts[bar] += 1

    note_density_per_beat = [float(c) for c in bar_counts]

    if tension_curve is None:
        if total_bars == 1:
            resolved_curve = [0.5]
        else:
            resolved_curve = [
                round(0.2 + (0.7 * (i / float(total_bars - 1))), 4) for i in range(total_bars)
            ]
    else:
        resolved_curve = list(tension_curve)

    return CriticFeatures(
        voicings=voicings,
        bass_notes=bass_notes,
        kick_ticks=kick_ticks,
        tension_curve=resolved_curve,
        note_density_per_beat=note_density_per_beat,
        ticks_per_beat=ticks_per_beat,
    )


# =============================================================================
# DETERMINISTIC PURE-PYTHON MIR METRICS
# =============================================================================


def compute_scale_consistency(
    notes: Sequence[Any],
    root: Union[int, str],
    scale_intervals: Sequence[int],
) -> float:
    """Compute Scale Consistency ``SC`` using exact scale/qenet pitch-class intervals.

    ``SC = (1 / |N_mel|) * sum(I[(p_n - root) % 12 in scale_intervals])``
    """
    allowed = {int(iv) % 12 for iv in scale_intervals}
    if not allowed:
        return 0.0
    root_pc = note_name_to_pitch_class(root)

    pitches: List[int] = []
    for item in notes:
        if isinstance(item, int) and not isinstance(item, bool):
            pitches.append(item)
        elif isinstance(item, (tuple, list)):
            if len(item) >= 6:
                if int(item[4]) == 9 or int(item[3]) <= 0:
                    continue
                pitches.append(int(item[2]))
            elif len(item) >= 3:
                if len(item) >= 4 and int(item[3]) <= 0:
                    continue
                pitches.append(int(item[2]))
        elif isinstance(item, Mapping):
            if int(item.get("channel", 0)) == 9:
                continue
            if "pitch" in item:
                pitches.append(int(item["pitch"]))

    if not pitches:
        return 0.0

    in_scale = sum(1 for p in pitches if ((p - root_pc) % 12) in allowed)
    return round(in_scale / float(len(pitches)), 6)


def _shannon_entropy_bits(pitch_classes: Sequence[int]) -> float:
    if not pitch_classes:
        return 0.0
    counts = Counter(pc % 12 for pc in pitch_classes)
    total = float(len(pitch_classes))
    entropy = 0.0
    for count in counts.values():
        p = count / total
        if p > 0.0:
            entropy -= p * math.log2(p)
    return entropy


def compute_pitch_class_entropy(
    notes: Sequence[Any],
    *,
    ticks_per_beat: int = 480,
    time_signature: Tuple[int, int] = (4, 4),
    window_bars: int = 4,
) -> float:
    """Compute mean Pitch-Class Entropy ``PCE`` (bits) across ``window_bars``-bar windows."""
    tuples = _normalize_note_tuples(notes, exclude_drums=True)
    if not tuples:
        return 0.0
    if window_bars <= 0:
        return round(_shannon_entropy_bits([p % 12 for _, _, p, _ in tuples]), 6)

    tpbar = _ticks_per_bar(ticks_per_beat, time_signature)
    window_ticks = tpbar * window_bars
    buckets: Dict[int, List[int]] = defaultdict(list)
    for start, _dur, pitch, _vel in tuples:
        win_idx = max(0, start) // window_ticks
        buckets[win_idx].append(pitch % 12)

    if not buckets:
        return 0.0
    entropies = [_shannon_entropy_bits(pcs) for pcs in buckets.values() if pcs]
    return round(sum(entropies) / float(len(entropies)), 6) if entropies else 0.0


def compute_pitch_class_entropy_windows(
    notes: Sequence[Any],
    *,
    ticks_per_beat: int = 480,
    time_signature: Tuple[int, int] = (4, 4),
) -> Dict[str, float]:
    """Return 1-bar, 4-bar, and global Pitch-Class Entropy (bits)."""
    return {
        "pce_1bar": compute_pitch_class_entropy(
            notes, ticks_per_beat=ticks_per_beat, time_signature=time_signature, window_bars=1
        ),
        "pce_4bar": compute_pitch_class_entropy(
            notes, ticks_per_beat=ticks_per_beat, time_signature=time_signature, window_bars=4
        ),
        "pce_global": compute_pitch_class_entropy(
            notes, ticks_per_beat=ticks_per_beat, time_signature=time_signature, window_bars=0
        ),
    }


def _parse_step_grid(step_grid: Union[str, Sequence[int]], target_steps: int) -> List[int]:
    if isinstance(step_grid, str):
        raw = [1 if ch in ("x", "X", "o", "O", "1") else 0 for ch in step_grid if not ch.isspace()]
    else:
        raw = [1 if int(v) > 0 else 0 for v in step_grid]
    if not raw:
        return [0] * target_steps
    if len(raw) == target_steps:
        return raw
    # Resample nearest-neighbor cleanly to target_steps
    return [raw[int((i * len(raw)) // target_steps)] for i in range(target_steps)]


def _bar_onset_vectors(
    notes: Sequence[Any],
    *,
    ticks_per_beat: int = 480,
    time_signature: Tuple[int, int] = (4, 4),
    total_bars: Optional[int] = None,
    exclude_drums: bool = False,
) -> Tuple[int, List[List[int]]]:
    """Quantize note onsets into binary ``Q``-step per-bar onset vectors."""
    tuples = _normalize_note_tuples(notes, exclude_drums=exclude_drums)
    q = _steps_per_bar(time_signature)
    if not tuples:
        return q, []

    tpbar = _ticks_per_bar(ticks_per_beat, time_signature)
    step_ticks = float(tpbar) / float(q)

    max_start = max(t for t, _, _, _ in tuples)
    inferred_bars = max(1, (max_start // tpbar) + 1)
    n_bars = max(inferred_bars, int(total_bars or 0))
    vectors: List[List[int]] = [[0] * q for _ in range(n_bars)]

    for start, _dur, _pitch, _vel in tuples:
        if start < 0:
            continue
        bar = start // tpbar
        offset = start - bar * tpbar
        step = int(round(offset / step_ticks))
        if step >= q:
            bar += 1
            step = 0
        if 0 <= bar < n_bars:
            vectors[bar][step] = 1
        elif bar == n_bars and total_bars is None:
            vectors.append([0] * q)
            n_bars += 1
            vectors[bar][step] = 1

    return q, vectors


def compute_groove_pattern_similarity(
    notes: Sequence[Any],
    *,
    ticks_per_beat: int = 480,
    time_signature: Tuple[int, int] = (4, 4),
    total_bars: Optional[int] = None,
    exemplar_grid: Optional[Union[str, Sequence[int]]] = None,
    exemplar_weight: float = 0.5,
    exclude_drums: bool = False,
) -> float:
    """Compute Groove Pattern Similarity ``GPS`` in ``[0.0, 1.0]``.

    ``GPS = 1 - (1 / C(B, 2)) * sum_{i < j} (||g_i XOR g_j||_1 / Q)``
    Optionally blends with Hamming similarity against a genre ``exemplar_grid``.
    Returns ``0.0`` on empty or single-active-bar degenerate input (unless exemplar given).
    """
    q, vectors = _bar_onset_vectors(
        notes,
        ticks_per_beat=ticks_per_beat,
        time_signature=time_signature,
        total_bars=total_bars,
        exclude_drums=exclude_drums,
    )
    if not vectors:
        return 0.0

    active_vectors = [v for v in vectors if any(v)]
    if not active_vectors:
        return 0.0

    # Pairwise self-similarity across all bars (including empty bars, so empty bars hurt GPS)
    b_count = len(vectors)
    pairwise_gps: Optional[float] = None
    if len(active_vectors) >= 2 and b_count >= 2:
        total_diff = 0.0
        pairs = 0
        for i in range(b_count):
            vi = vectors[i]
            for j in range(i + 1, b_count):
                vj = vectors[j]
                xor_sum = sum(1 for a, b in zip(vi, vj) if a != b)
                total_diff += xor_sum / float(q)
                pairs += 1
        pairwise_gps = max(0.0, min(1.0, 1.0 - (total_diff / float(pairs)))) if pairs > 0 else 0.0

    if exemplar_grid is not None:
        ex_vec = _parse_step_grid(exemplar_grid, q)
        ex_sims = [
            1.0 - (sum(1 for a, b in zip(v, ex_vec) if a != b) / float(q))
            for v in active_vectors
        ]
        ex_sim = sum(ex_sims) / float(len(ex_sims))
        if pairwise_gps is None:
            return round(max(0.0, min(1.0, ex_sim)), 6)
        w = max(0.0, min(1.0, float(exemplar_weight)))
        return round(max(0.0, min(1.0, (1.0 - w) * pairwise_gps + w * ex_sim)), 6)

    if pairwise_gps is None:
        return 0.0
    return round(pairwise_gps, 6)


def _bar_lhl_syncopation(onset_vec: Sequence[int], weights: Sequence[int]) -> float:
    """Compute normalized Longuet-Higgins & Lee / Witek syncopation for one bar."""
    q = len(onset_vec)
    if q == 0 or len(weights) != q:
        return 0.0

    onsets = [idx for idx, val in enumerate(onset_vec) if val]
    if not onsets:
        return 0.0

    # Maximum theoretical syncopation for this tree (onsets exclusively at weakest odd steps)
    min_w = min(weights)
    max_sync = sum((w - min_w) for w in weights if w > min_w)
    if max_sync <= 0:
        return 0.0

    sync_sum = 0.0
    num_onsets = len(onsets)
    for k, pos in enumerate(onsets):
        next_pos = onsets[(k + 1) % num_onsets]
        # Collect silent steps strictly between pos and next_pos (wrapping mod q)
        dist = (next_pos - pos) % q
        if dist == 0:
            dist = q
        best_deficit = 0
        w_onset = weights[pos]
        for offset in range(1, dist):
            rest_step = (pos + offset) % q
            deficit = weights[rest_step] - w_onset
            if deficit > best_deficit:
                best_deficit = deficit
        sync_sum += float(best_deficit)

    return max(0.0, min(1.0, sync_sum / float(max_sync)))


def compute_syncopation_index(
    notes: Sequence[Any],
    *,
    ticks_per_beat: int = 480,
    time_signature: Tuple[int, int] = (4, 4),
    total_bars: Optional[int] = None,
    exclude_drums: bool = False,
) -> float:
    """Compute meter-aware Longuet-Higgins & Lee / Witek Syncopation Index ``SYNC``.

    Uses exact 16-step metric weight tree for ``4/4`` and 12-step compound 3+3 tree
    for ``6/8`` (plus ``3/4``, ``2/4``, ``12/8``). Returns normalized mean in ``[0.0, 1.0]``.
    """
    _q, vectors = _bar_onset_vectors(
        notes,
        ticks_per_beat=ticks_per_beat,
        time_signature=time_signature,
        total_bars=total_bars,
        exclude_drums=exclude_drums,
    )
    if not vectors:
        return 0.0

    weights = _metric_weights_for_meter(time_signature)
    bar_scores = [_bar_lhl_syncopation(vec, weights) for vec in vectors]
    return round(sum(bar_scores) / float(len(bar_scores)), 6)


def compute_empty_bar_ratio(
    notes: Sequence[Any],
    *,
    ticks_per_beat: int = 480,
    time_signature: Tuple[int, int] = (4, 4),
    total_bars: Optional[int] = None,
    exclude_bars: Optional[Iterable[int]] = None,
    exclude_drums: bool = False,
) -> float:
    """Compute Empty-Bar / Dead-Air Ratio ``EB`` in ``[0.0, 1.0]``.

    A bar is non-empty if any note interval ``[start, start + max(dur, 1))`` overlaps it.
    Bars listed in ``exclude_bars`` (0-indexed, e.g. breakdown sections) are excluded.
    """
    tuples = _normalize_note_tuples(notes, exclude_drums=exclude_drums)
    if not tuples:
        return 1.0

    tpbar = _ticks_per_bar(ticks_per_beat, time_signature)
    max_end = max(start + max(dur, 1) for start, dur, _, _ in tuples)
    inferred_bars = max(1, (max_end - 1) // tpbar + 1)
    n_bars = max(inferred_bars, int(total_bars or 0))
    excluded = {int(b) for b in (exclude_bars or ())}

    active_bars = [False] * n_bars
    for start, dur, _pitch, _vel in tuples:
        if start < 0:
            continue
        end_tick = start + max(dur, 1)
        first_bar = start // tpbar
        last_bar = (end_tick - 1) // tpbar
        for b in range(max(0, first_bar), min(n_bars, last_bar + 1)):
            active_bars[b] = True

    evaluated = [b for b in range(n_bars) if b not in excluded]
    if not evaluated:
        return 0.0
    empty_count = sum(1 for b in evaluated if not active_bars[b])
    return round(empty_count / float(len(evaluated)), 6)


def compute_per_track_empty_bar_ratio(
    note_events: Sequence[Tuple[int, int, int, int, int, str]],
    *,
    ticks_per_beat: int = 480,
    time_signature: Tuple[int, int] = (4, 4),
    total_bars: Optional[int] = None,
    exclude_bars: Optional[Iterable[int]] = None,
) -> Dict[str, float]:
    """Compute Empty-Bar Ratio per track name/channel from 6-tuple note events."""
    if not note_events:
        return {}
    tpbar = _ticks_per_bar(ticks_per_beat, time_signature)
    max_end = max(int(t) + max(int(d), 1) for t, d, _, _, _, _ in note_events)
    n_bars = max(max(1, (max_end - 1) // tpbar + 1), int(total_bars or 0))

    by_track: Dict[str, List[Tuple[int, int, int, int]]] = defaultdict(list)
    for start, dur, pitch, vel, ch, track_name in note_events:
        if vel <= 0:
            continue
        label = track_name.strip() or ("drums" if ch == 9 else f"ch_{ch}")
        by_track[label].append((int(start), max(0, int(dur)), int(pitch), int(vel)))

    return {
        label: compute_empty_bar_ratio(
            t_notes,
            ticks_per_beat=ticks_per_beat,
            time_signature=time_signature,
            total_bars=n_bars,
            exclude_bars=exclude_bars,
            exclude_drums=False,
        )
        for label, t_notes in by_track.items()
    }


def compute_polyphony_rate(
    notes: Sequence[Any],
    *,
    exclude_drums: bool = True,
) -> float:
    """Compute duration-weighted mean simultaneous voices per active timestep (``POLY``).

    Returns ``0.0`` when no notes are present.
    """
    tuples = _normalize_note_tuples(notes, exclude_drums=exclude_drums)
    if not tuples:
        return 0.0

    # Sweep-line over [start, start + dur) intervals
    events: List[Tuple[int, int]] = []
    for start, dur, _pitch, _vel in tuples:
        if dur > 0:
            events.append((start, 1))
            events.append((start + dur, -1))

    if not events:
        # Zero-duration fallback: group by exact start tick
        by_tick: Dict[int, int] = Counter(start for start, _, _, _ in tuples)
        return round(sum(by_tick.values()) / float(len(by_tick)), 6) if by_tick else 0.0

    events.sort(key=lambda pair: (pair[0], pair[1]))
    active = 0
    weighted_sum = 0.0
    active_ticks = 0
    prev_tick = events[0][0]

    for tick, delta in events:
        dt = tick - prev_tick
        if dt > 0 and active > 0:
            weighted_sum += float(active * dt)
            active_ticks += dt
        active += delta
        prev_tick = tick

    if active_ticks <= 0:
        return 0.0
    return round(weighted_sum / float(active_ticks), 6)


def compute_role_polyphony_rates(
    note_events: Sequence[Tuple[int, int, int, int, int, str]],
) -> Dict[str, float]:
    """Compute separate ``POLY`` rates for chord tracks, lead tracks, and overall melodic."""
    chord_notes: List[Tuple[int, int, int, int]] = []
    lead_notes: List[Tuple[int, int, int, int]] = []
    melodic_notes: List[Tuple[int, int, int, int]] = []

    by_track: Dict[str, List[Tuple[int, int, int, int]]] = defaultdict(list)
    for start, dur, pitch, vel, ch, track_name in note_events:
        if ch == 9 or vel <= 0:
            continue
        tup = (int(start), max(0, int(dur)), int(pitch), int(vel))
        melodic_notes.append(tup)
        label = track_name.strip().lower() or f"ch_{ch}"
        by_track[label].append(tup)

    for label, t_notes in by_track.items():
        if any(tok in label for tok in _CHORD_ROLE_TOKENS):
            chord_notes.extend(t_notes)
        elif any(tok in label for tok in _LEAD_ROLE_TOKENS):
            lead_notes.extend(t_notes)
        elif any(tok in label for tok in _BASS_ROLE_TOKENS):
            continue
        else:
            # Heuristic fallback by track polyphony & pitch register
            rate = compute_polyphony_rate(t_notes, exclude_drums=False)
            if rate >= 1.75:
                chord_notes.extend(t_notes)
            else:
                lead_notes.extend(t_notes)

    return {
        "chords": compute_polyphony_rate(chord_notes, exclude_drums=False),
        "lead": compute_polyphony_rate(lead_notes, exclude_drums=False),
        "overall": compute_polyphony_rate(melodic_notes, exclude_drums=False),
    }


def compute_4bar_repeat_rate(
    notes: Sequence[Any],
    *,
    ticks_per_beat: int = 480,
    time_signature: Tuple[int, int] = (4, 4),
    total_bars: Optional[int] = None,
) -> float:
    """Compute 4-bar n-gram repeat rate in ``[0.0, 1.0]`` for MIDI notes."""
    tuples = _normalize_note_tuples(notes, exclude_drums=True)
    if not tuples:
        return 0.0

    tpbar = _ticks_per_bar(ticks_per_beat, time_signature)
    q = _steps_per_bar(time_signature)
    step_ticks = float(tpbar) / float(q)

    max_start = max(t for t, _, _, _ in tuples)
    n_bars = max(max(1, (max_start // tpbar) + 1), int(total_bars or 0))
    if n_bars < 5:
        return 0.0

    bar_sigs: List[Tuple[Tuple[int, int], ...]] = []
    bar_buckets: Dict[int, Set[Tuple[int, int]]] = defaultdict(set)
    for start, _dur, pitch, _vel in tuples:
        if start < 0:
            continue
        bar = start // tpbar
        step = int(round((start - bar * tpbar) / step_ticks)) % q
        if 0 <= bar < n_bars:
            bar_buckets[bar].add((step, pitch % 12))

    for b in range(n_bars):
        bar_sigs.append(tuple(sorted(bar_buckets.get(b, set()))))

    # Sliding 4-bar n-gram repeat rate
    sliding = [tuple(bar_sigs[i : i + 4]) for i in range(n_bars - 3)]
    sliding_rate = 1.0 - (len(set(sliding)) / float(len(sliding))) if sliding else 0.0

    # Non-overlapping 4-bar block repeat rate (catches 8/12/16-bar exact 4-bar loop copy-paste)
    n_blocks = n_bars // 4
    block_rate = 0.0
    if n_blocks >= 2:
        blocks = [tuple(bar_sigs[i * 4 : (i + 1) * 4]) for i in range(n_blocks)]
        block_rate = 1.0 - (len(set(blocks)) / float(len(blocks)))

    return round(max(0.0, min(1.0, max(sliding_rate, block_rate))), 6)


def compute_plan_4bar_repeat_rate(plan: Mapping[str, Any]) -> float:
    """Compute 4-bar chord/section repeat rate for a ``ScorePlanV1`` dictionary."""
    chord_map = plan.get("chord_map")
    if not isinstance(chord_map, list) or len(chord_map) < 4:
        return 0.0

    bars_to_chord: Dict[int, str] = {}
    max_bar = 0
    for entry in chord_map:
        if isinstance(entry, Mapping):
            bar = int(entry.get("bar", 0) or 0)
            chord = str(entry.get("chord", "")).strip()
            if bar >= 1 and chord:
                bars_to_chord[bar] = chord
                max_bar = max(max_bar, bar)

    if max_bar < 8:
        return 0.0

    # Fill carried chords bar-by-bar
    bar_chords: List[str] = []
    current = ""
    for b in range(1, max_bar + 1):
        if b in bars_to_chord:
            current = bars_to_chord[b]
        bar_chords.append(current)

    n_blocks = len(bar_chords) // 4
    if n_blocks < 2:
        return 0.0
    blocks = [tuple(bar_chords[i * 4 : (i + 1) * 4]) for i in range(n_blocks)]
    return round(max(0.0, min(1.0, 1.0 - (len(set(blocks)) / float(len(blocks))))), 6)


def compute_repetition_penalty(
    repeat_rate: float,
    *,
    tau_genre: float = 0.50,
) -> float:
    """Anti-Repetition penalty ``P_rep = max(0, ngram_4bar_repeat(y) - tau_genre)``."""
    if not math.isfinite(repeat_rate):
        return 0.0
    return round(max(0.0, float(repeat_rate) - float(tau_genre)), 6)


def extract_plan_fingerprint(plan: Mapping[str, Any]) -> Set[str]:
    """Build deterministic structural feature set ``phi(y)`` for a ``ScorePlanV1`` dict."""
    tokens: Set[str] = set()
    genre = str(plan.get("genre") or "").strip().lower()
    key = str(plan.get("key") or "").strip().upper()
    mode = str(plan.get("mode") or "").strip().lower()
    bpm = plan.get("bpm")
    if genre:
        tokens.add(f"genre:{genre}")
    if key:
        tokens.add(f"key:{key}")
    if mode:
        tokens.add(f"mode:{mode}")
    if isinstance(bpm, (int, float)) and not isinstance(bpm, bool):
        tokens.add(f"bpm_bucket:{int(round(float(bpm) / 4.0) * 4)}")

    sections = plan.get("sections")
    if isinstance(sections, list):
        for idx, sec in enumerate(sections):
            if isinstance(sec, Mapping):
                stype = str(sec.get("type") or "").strip().lower()
                bars = int(sec.get("bars") or 0)
                tokens.add(f"sec:{idx}:{stype}:{bars}")

    chord_map = plan.get("chord_map")
    if isinstance(chord_map, list):
        chords = [
            str(e.get("chord") or "").strip()
            for e in chord_map
            if isinstance(e, Mapping) and e.get("chord")
        ]
        for idx, ch in enumerate(chords):
            tokens.add(f"ch:{idx}:{ch}")
        for i in range(len(chords) - 1):
            tokens.add(f"ch2:{chords[i]}->{chords[i + 1]}")

    tracks = plan.get("tracks")
    if isinstance(tracks, list):
        for tr in tracks:
            if isinstance(tr, Mapping):
                role = str(tr.get("role") or "").strip().lower()
                inst = str(tr.get("instrument") or "").strip().lower()
                hint = str(tr.get("pattern_hint") or "").strip().lower()
                tokens.add(f"tr:{role}:{inst}:{hint}")

    return tokens


def extract_midi_fingerprint(
    notes: Sequence[Any],
    *,
    ticks_per_beat: int = 480,
    time_signature: Tuple[int, int] = (4, 4),
) -> Set[str]:
    """Build deterministic rhythmic + pitch-class feature set ``phi(y)`` from MIDI notes."""
    tuples = _normalize_note_tuples(notes, exclude_drums=True)
    if not tuples:
        return set()
    tpbar = _ticks_per_bar(ticks_per_beat, time_signature)
    q = _steps_per_bar(time_signature)
    step_ticks = float(tpbar) / float(q)

    tokens: Set[str] = set()
    sorted_notes = sorted(tuples, key=lambda n: (n[0], n[2]))
    for start, _dur, pitch, _vel in sorted_notes:
        bar = max(0, start) // tpbar
        step = int(round((start - bar * tpbar) / step_ticks)) % q
        tokens.add(f"n:{bar % 4}:{step}:{pitch % 12}")

    for i in range(len(sorted_notes) - 1):
        dp = sorted_notes[i + 1][2] - sorted_notes[i][2]
        dp = max(-12, min(12, dp))
        tokens.add(f"iv:{sorted_notes[i][2] % 12}:{dp}")

    return tokens


def jaccard_similarity(a: Set[str], b: Set[str]) -> float:
    """Compute Jaccard similarity ``|a & b| / |a | b|`` in ``[0.0, 1.0]``."""
    if not a and not b:
        return 0.0
    union = len(a | b)
    if union == 0:
        return 0.0
    return len(a & b) / float(union)


def compute_batch_novelty_penalty(
    fingerprint: Set[str],
    batch_fingerprints: Sequence[Set[str]],
    *,
    threshold: float = 0.85,
) -> float:
    """Batch Novelty Penalty ``P_dup = max(0, max_{b in B} Jaccard(phi(y), phi(b)) - 0.85)``."""
    if not fingerprint or not batch_fingerprints:
        return 0.0
    max_j = max(jaccard_similarity(fingerprint, other) for other in batch_fingerprints)
    return round(max(0.0, max_j - float(threshold)), 6)


def _normalize_section_bar_ranges(
    section_bar_ranges: Sequence[Any],
) -> List[Tuple[Optional[str], int, int]]:
    """Normalize section bar ranges into 0-based half-open ``(label, start_bar0, end_bar0)``."""
    raw: List[Tuple[Optional[str], int, int]] = []
    cursor_1based = 1
    for item in section_bar_ranges:
        label: Optional[str] = None
        if isinstance(item, Mapping):
            label = str(item.get("type") or item.get("name") or "").strip().lower() or None
            if "start_bar" in item and "end_bar" in item:
                a = int(item["start_bar"])
                b = int(item["end_bar"])
            elif "bars" in item:
                nb = max(1, int(item["bars"]))
                a = cursor_1based
                b = cursor_1based + nb - 1
                cursor_1based = b + 1
            else:
                continue
            raw.append((label, a, b))
        elif isinstance(item, (tuple, list)):
            if len(item) >= 3 and isinstance(item[0], str):
                label = item[0].strip().lower() or None
                raw.append((label, int(item[1]), int(item[2])))
            elif len(item) >= 2:
                raw.append((None, int(item[0]), int(item[1])))

    if not raw:
        return []

    min_start = min(a for _, a, _ in raw)
    is_half_open = len(raw) >= 2 and any(raw[i][2] == raw[i + 1][1] for i in range(len(raw) - 1))
    out: List[Tuple[Optional[str], int, int]] = []
    for label, a, b in raw:
        if min_start == 0:
            s0 = max(0, a)
            e0 = max(s0 + 1, b if is_half_open else (b + 1))
        else:
            s0 = max(0, a - 1)
            e0 = max(s0 + 1, (b - 1) if is_half_open else b)
        out.append((label, s0, e0))
    return out


def compute_section_contrast(
    mid: Union[str, Path, Any],
    section_bar_ranges: Sequence[Any],
    *,
    time_signature: Optional[Tuple[int, int]] = None,
    ticks_per_beat: int = 480,
) -> float:
    """Compute pure-Python Section Contrast ``SEC_CONTRAST`` in ``[0.0, 1.0]``.

    Measures inter-section contrast across distinct musical sections (e.g. Verse vs
    Chorus vs Bridge) along three orthogonal axes:
    1. **Pitch register & distribution** (mean melodic/upper-voice register shift +
       12-bin pitch-class histogram total-variation distance).
    2. **Rhythmic onset profile** (normalized L1 difference between per-bar ``Q``-step
       melodic and drum onset probability vectors).
    3. **Note density & dynamics** (relative notes-per-bar difference + mean velocity delta).

    Copied/identical loops across sections score near ``0.0``; genuinely evolving
    multi-section arrangements score high (typically ``0.45..0.90``).
    """
    normalized_ranges = _normalize_section_bar_ranges(section_bar_ranges)
    if len(normalized_ranges) < 2:
        return 0.0

    eff_ts = time_signature
    if isinstance(mid, (list, tuple)):
        tpb = max(1, int(ticks_per_beat))
        events: List[Tuple[int, int, int, int, int, str]] = []
        for item in mid:
            if isinstance(item, (tuple, list)) and len(item) >= 6:
                events.append((int(item[0]), int(item[1]), int(item[2]), int(item[3]), int(item[4]), str(item[5])))
            elif isinstance(item, (tuple, list)) and len(item) >= 4:
                events.append((int(item[0]), int(item[1]), int(item[2]), int(item[3]), 0, ""))
        if eff_ts is None:
            eff_ts = (4, 4)
    else:
        import mido

        midi_obj = mid if isinstance(mid, mido.MidiFile) else mido.MidiFile(str(mid))
        if eff_ts is None:
            eff_ts = (4, 4)
            for tr in midi_obj.tracks:
                found_ts = False
                for msg in tr:
                    if getattr(msg, "is_meta", False) and getattr(msg, "type", "") == "time_signature":
                        eff_ts = (
                            max(1, int(getattr(msg, "numerator", 4))),
                            max(1, int(getattr(msg, "denominator", 4))),
                        )
                        found_ts = True
                        break
                if found_ts:
                    break
        tpb, events = _iter_note_events(midi_obj)

    if not events:
        return 0.0

    tpbar = _ticks_per_bar(tpb, eff_ts)
    q = _steps_per_bar(eff_ts)
    step_ticks = float(tpbar) / float(q)

    @dataclass
    class _SectionStats:
        label: Optional[str]
        bars: int
        total_notes: int
        mel_count: int
        drum_count: int
        mean_pitch: float
        upper_mean_pitch: float
        pc_hist: List[float]
        mel_onset_vec: List[float]
        drum_onset_vec: List[float]
        density_per_bar: float
        mean_vel: float

    sec_stats: List[_SectionStats] = []
    for label, s0, e0 in normalized_ranges:
        n_bars = max(1, e0 - s0)
        start_tick = s0 * tpbar
        end_tick = e0 * tpbar

        mel_pitches: List[int] = []
        upper_pitches: List[int] = []
        vels: List[int] = []
        pc_counts = [0] * 12
        mel_bar_steps: Dict[int, Set[int]] = defaultdict(set)
        drum_bar_steps: Dict[int, Set[int]] = defaultdict(set)
        mel_count = 0
        drum_count = 0

        for st, _dur, pitch, vel, ch, _name in events:
            if vel <= 0 or st < start_tick or st >= end_tick:
                continue
            bar_rel = (st - start_tick) // tpbar
            if bar_rel < 0 or bar_rel >= n_bars:
                continue
            step = int(round(((st - start_tick) - bar_rel * tpbar) / step_ticks)) % q
            vels.append(vel)
            if ch == 9:
                drum_count += 1
                drum_bar_steps[bar_rel].add(step)
            else:
                mel_count += 1
                mel_pitches.append(pitch)
                if pitch >= 56:
                    upper_pitches.append(pitch)
                pc_counts[pitch % 12] += 1
                mel_bar_steps[bar_rel].add(step)

        total_notes = mel_count + drum_count
        if total_notes == 0:
            continue

        mean_pitch = sum(mel_pitches) / float(len(mel_pitches)) if mel_pitches else 0.0
        upper_mean = (
            sum(upper_pitches) / float(len(upper_pitches))
            if upper_pitches
            else mean_pitch
        )
        pc_total = float(sum(pc_counts))
        pc_hist = [c / pc_total for c in pc_counts] if pc_total > 0.0 else [0.0] * 12

        mel_vec = [0.0] * q
        for steps in mel_bar_steps.values():
            for st_idx in steps:
                mel_vec[st_idx] += 1.0 / float(n_bars)

        drum_vec = [0.0] * q
        for steps in drum_bar_steps.values():
            for st_idx in steps:
                drum_vec[st_idx] += 1.0 / float(n_bars)

        sec_stats.append(
            _SectionStats(
                label=label,
                bars=n_bars,
                total_notes=total_notes,
                mel_count=mel_count,
                drum_count=drum_count,
                mean_pitch=mean_pitch,
                upper_mean_pitch=upper_mean,
                pc_hist=pc_hist,
                mel_onset_vec=mel_vec,
                drum_onset_vec=drum_vec,
                density_per_bar=total_notes / float(n_bars),
                mean_vel=sum(vels) / float(len(vels)),
            )
        )

    if len(sec_stats) < 2:
        return 0.0

    pair_indices: List[Tuple[int, int]] = []
    has_distinct_labels = len({s.label for s in sec_stats if s.label}) >= 2
    for i in range(len(sec_stats)):
        for j in range(i + 1, len(sec_stats)):
            if has_distinct_labels and sec_stats[i].label == sec_stats[j].label:
                continue
            pair_indices.append((i, j))

    if not pair_indices:
        pair_indices = [
            (i, j) for i in range(len(sec_stats)) for j in range(i + 1, len(sec_stats))
        ]

    pair_scores: List[float] = []
    for i, j in pair_indices:
        si = sec_stats[i]
        sj = sec_stats[j]

        if si.mel_count > 0 and sj.mel_count > 0:
            reg_all = abs(si.mean_pitch - sj.mean_pitch) / 6.0
            reg_upper = abs(si.upper_mean_pitch - sj.upper_mean_pitch) / 6.0
            reg_contrast = min(1.0, max(reg_all, reg_upper))
            pc_tvd = 0.5 * sum(abs(a - b) for a, b in zip(si.pc_hist, sj.pc_hist))
            pitch_contrast = min(1.0, 0.55 * reg_contrast + 0.85 * pc_tvd)
        elif (si.mel_count > 0) != (sj.mel_count > 0):
            pitch_contrast = 1.0
        else:
            pitch_contrast = 0.0

        mel_rhythm_diff = (
            sum(abs(a - b) for a, b in zip(si.mel_onset_vec, sj.mel_onset_vec)) / float(q)
        )
        drum_rhythm_diff = (
            sum(abs(a - b) for a, b in zip(si.drum_onset_vec, sj.drum_onset_vec)) / float(q)
        )
        if si.drum_count > 0 or sj.drum_count > 0:
            raw_rhythm = 0.55 * mel_rhythm_diff + 0.45 * drum_rhythm_diff
        else:
            raw_rhythm = mel_rhythm_diff
        rhythm_contrast = min(1.0, raw_rhythm * 2.5)

        max_dens = max(si.density_per_bar, sj.density_per_bar, 1.0)
        dens_diff = abs(si.density_per_bar - sj.density_per_bar) / max_dens
        vel_diff = min(1.0, abs(si.mean_vel - sj.mean_vel) / 24.0)
        density_contrast = min(1.0, 0.70 * dens_diff + 0.30 * vel_diff)

        pair_score = 0.44 * pitch_contrast + 0.34 * rhythm_contrast + 0.22 * density_contrast
        pair_scores.append(max(0.0, min(1.0, pair_score)))

    if not pair_scores:
        return 0.0
    return round(max(0.0, min(1.0, sum(pair_scores) / float(len(pair_scores)))), 6)


def compute_breathing_space_metrics(
    note_events: Sequence[Tuple[int, int, int, int, int, str]],
    *,
    ticks_per_beat: int = 480,
    time_signature: Tuple[int, int] = (4, 4),
    total_bars: Optional[int] = None,
) -> Dict[str, float]:
    """Compute pure-Python breathing-space & texture metrics from 6-tuple MIDI events.

    Metrics emitted (omitted when the required role is not present in *note_events*):
    - ``LEAD_TRACKS``: count of distinct ``Lead:`` tracks with >= 1 note.
    - ``LEAD_REST``: fraction of song bars with zero lead activity (``0.0..1.0``).
    - ``LEAD_OVERLAP``: fraction of active lead ticks with >= 2 simultaneous lead notes.
    - ``INTRO_BAR1_LAYERS``: count of distinct tracks active in bar 1 (bar index 0).
    - ``BASS_LEAP``: mean octave leaps (``|dp| >= 11`` st) per song bar across bass tracks.
    - ``LEAD_SYLLABLE``: mean lead note onsets per active lead bar.
    - ``LEAD_TRITONE_RATE``: fraction of consecutive lead intervals equal to 6 semitones.
    - ``LEAD_HARSH_HIGH_RATE``: fraction of lead notes strictly above MIDI 86 (D6).
    """
    if not note_events:
        return {}

    tpbar = _ticks_per_bar(ticks_per_beat, time_signature)
    max_end = max(int(t) + max(int(d), 1) for t, d, _, v, _, _ in note_events if v > 0)
    inferred_bars = max(1, (max_end - 1) // tpbar + 1)
    n_bars = max(inferred_bars, int(total_bars or 0))

    lead_tracks: Set[Tuple[int, str]] = set()
    lead_notes: List[Tuple[int, int, int]] = []
    lead_by_track: Dict[Tuple[int, str], List[Tuple[int, int]]] = defaultdict(list)
    bass_by_track: Dict[Tuple[int, str], List[Tuple[int, int]]] = defaultdict(list)
    bar1_tracks: Set[Tuple[int, str]] = set()

    for start, dur, pitch, vel, ch, name in note_events:
        if vel <= 0:
            continue
        st = int(start)
        du = max(1, int(dur))
        p = int(pitch)
        tkey = (int(ch), name.strip() or ("drums" if ch == 9 else f"ch_{ch}"))

        if st < tpbar and (st + du) > 0:
            bar1_tracks.add(tkey)

        role = classify_track_role(name, ch)
        if role == "lead":
            lead_tracks.add(tkey)
            lead_notes.append((st, du, p))
            lead_by_track[tkey].append((st, p))
        elif role == "bass":
            bass_by_track[tkey].append((st, p))

    metrics: Dict[str, float] = {
        "INTRO_BAR1_LAYERS": float(len(bar1_tracks)),
    }

    if lead_tracks and lead_notes:
        metrics["LEAD_TRACKS"] = float(len(lead_tracks))

        active_lead_bars: Set[int] = set()
        onset_lead_bars: Set[int] = set()
        sweep: List[Tuple[int, int]] = []
        for st, du, _p in lead_notes:
            if st < 0:
                continue
            b0 = st // tpbar
            b1 = (st + du - 1) // tpbar
            if 0 <= b0 < n_bars:
                onset_lead_bars.add(b0)
            for b in range(max(0, b0), min(n_bars, b1 + 1)):
                active_lead_bars.add(b)
            sweep.append((st, 1))
            sweep.append((st + du, -1))

        rest_bars = max(0, n_bars - len(active_lead_bars))
        metrics["LEAD_REST"] = round(rest_bars / float(max(1, n_bars)), 6)

        if onset_lead_bars:
            metrics["LEAD_SYLLABLE"] = round(
                len(lead_notes) / float(len(onset_lead_bars)), 6
            )

        # Sweep-line simultaneous lead overlap fraction
        sweep.sort(key=lambda pair: (pair[0], pair[1]))
        active = 0
        active_ticks = 0
        overlap_ticks = 0
        prev_t = sweep[0][0]
        for tick, delta in sweep:
            dt = tick - prev_t
            if dt > 0 and active > 0:
                active_ticks += dt
                if active >= 2:
                    overlap_ticks += dt
            active += delta
            prev_t = tick
        metrics["LEAD_OVERLAP"] = (
            round(overlap_ticks / float(active_ticks), 6) if active_ticks > 0 else 0.0
        )

        # Consecutive tritone leap rate (|dp| == 6 semitones) computed per lead track
        total_lead_intervals = 0
        tritone_intervals = 0
        for _tkey, lnotes in lead_by_track.items():
            lnotes.sort(key=lambda pair: (pair[0], pair[1]))
            for i in range(1, len(lnotes)):
                total_lead_intervals += 1
                if abs(lnotes[i][1] - lnotes[i - 1][1]) == 6:
                    tritone_intervals += 1
        metrics["LEAD_TRITONE_RATE"] = (
            round(tritone_intervals / float(total_lead_intervals), 6)
            if total_lead_intervals > 0
            else 0.0
        )

        # Harsh high register rate: fraction of lead notes strictly above MIDI 86 (D6)
        harsh_high_count = sum(1 for _st, _du, p in lead_notes if p > 86)
        metrics["LEAD_HARSH_HIGH_RATE"] = round(
            harsh_high_count / float(len(lead_notes)), 6
        )

    if bass_by_track:
        leap_count = 0
        for _tkey, bnotes in bass_by_track.items():
            bnotes.sort(key=lambda pair: (pair[0], pair[1]))
            for i in range(1, len(bnotes)):
                if abs(bnotes[i][1] - bnotes[i - 1][1]) >= 11:
                    leap_count += 1
        metrics["BASS_LEAP"] = round(leap_count / float(max(1, n_bars)), 6)

    return metrics


# =============================================================================
# UNIFIED MIDI MIR EXTRACTOR
# =============================================================================


def extract_mir_features_from_midi(
    midi_path: Union[str, Path, Any],
    *,
    root: Union[int, str] = "C",
    scale_intervals: Sequence[int] = (0, 2, 4, 5, 7, 9, 11),
    time_signature: Tuple[int, int] = (4, 4),
    tension_curve: Optional[List[float]] = None,
    total_bars: Optional[int] = None,
    exclude_bars: Optional[Iterable[int]] = None,
    exemplar_grid: Optional[Union[str, Sequence[int]]] = None,
    tau_genre: float = 0.50,
    section_bar_ranges: Optional[Sequence[Any]] = None,
) -> MidiMirFeatures:
    """Extract all Slice 4 pure-Python MIR & critic features in a single pass."""
    ticks_per_beat, events = _iter_note_events(midi_path)
    melodic = [(t, d, p, v) for (t, d, p, v, ch, _name) in events if ch != 9 and v > 0]
    drums = [(t, d, p, v) for (t, d, p, v, ch, _name) in events if ch == 9 and v > 0]
    all_notes = [(t, d, p, v) for (t, d, p, v, _ch, _name) in events if v > 0]

    critic_features = extract_critic_features_from_midi(
        midi_path,
        time_signature=time_signature,
        tension_curve=tension_curve,
    )

    tpbar = _ticks_per_bar(ticks_per_beat, time_signature)
    if all_notes:
        max_end = max(t + max(d, 1) for t, d, _, _ in all_notes)
        inferred_bars = max(1, (max_end - 1) // tpbar + 1)
    else:
        inferred_bars = 1
    n_bars = max(inferred_bars, int(total_bars or 0))

    sc = compute_scale_consistency(melodic, root, scale_intervals)
    pce = compute_pitch_class_entropy_windows(
        melodic, ticks_per_beat=ticks_per_beat, time_signature=time_signature
    )
    rhythm_source = drums if drums else melodic
    gps = compute_groove_pattern_similarity(
        rhythm_source,
        ticks_per_beat=ticks_per_beat,
        time_signature=time_signature,
        total_bars=n_bars,
        exemplar_grid=exemplar_grid,
        exclude_drums=False,
    )
    sync = compute_syncopation_index(
        rhythm_source,
        ticks_per_beat=ticks_per_beat,
        time_signature=time_signature,
        total_bars=n_bars,
        exclude_drums=False,
    )
    eb_global = compute_empty_bar_ratio(
        all_notes,
        ticks_per_beat=ticks_per_beat,
        time_signature=time_signature,
        total_bars=n_bars,
        exclude_bars=exclude_bars,
        exclude_drums=False,
    )
    eb_per_track = compute_per_track_empty_bar_ratio(
        events,
        ticks_per_beat=ticks_per_beat,
        time_signature=time_signature,
        total_bars=n_bars,
        exclude_bars=exclude_bars,
    )
    poly = compute_role_polyphony_rates(events)
    repeat_rate = compute_4bar_repeat_rate(
        melodic,
        ticks_per_beat=ticks_per_beat,
        time_signature=time_signature,
        total_bars=n_bars,
    )
    p_rep = compute_repetition_penalty(repeat_rate, tau_genre=tau_genre)
    fp = extract_midi_fingerprint(
        melodic, ticks_per_beat=ticks_per_beat, time_signature=time_signature
    )
    sec_contrast: Optional[float] = None
    if section_bar_ranges and len(section_bar_ranges) >= 2:
        sec_contrast = compute_section_contrast(
            events,
            section_bar_ranges,
            time_signature=time_signature,
            ticks_per_beat=ticks_per_beat,
        )

    breathing = compute_breathing_space_metrics(
        events,
        ticks_per_beat=ticks_per_beat,
        time_signature=time_signature,
        total_bars=n_bars,
    )

    return MidiMirFeatures(
        scale_consistency=sc,
        pce_1bar=pce["pce_1bar"],
        pce_4bar=pce["pce_4bar"],
        pce_global=pce["pce_global"],
        groove_pattern_similarity=gps,
        syncopation_index=sync,
        empty_bar_ratio=eb_global,
        per_track_empty_bar_ratio=eb_per_track,
        polyphony_chords=poly["chords"],
        polyphony_lead=poly["lead"],
        polyphony_overall=poly["overall"],
        repetition_penalty=p_rep,
        ngram_4bar_repeat_rate=repeat_rate,
        total_bars=n_bars,
        ticks_per_beat=ticks_per_beat,
        time_signature=time_signature,
        critic_features=critic_features,
        fingerprint=fp,
        section_contrast=sec_contrast,
        breathing_metrics=breathing,
    )
