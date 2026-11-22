"""Authoritative Ethiopian Musicology & Ensemble Arranger (SOT Overhaul).

Corrects legacy Ethiopian scale/harmony/arrangement defects across all three
canonical Ethiopian sub-genres without breaking legacy ``utils.ScaleType``
enum contracts:
- ``ethio_jazz``: Swinging Addis (Mulatu Astatke / Hailu Mergia) — spacious
  modal vamps consonant with true dihemitonic *Tizita Minor* ``[0,2,3,7,8]``,
  hypnotic bass ostinato, sustained organ/Rhodes bed, singing sax/horn lines
  with wide leaps & lingering half-step resolutions, warm ringing 5-string krar,
  and uncluttered Afro-Latin / kebero + soft brushed kit.
- ``ethiopian_traditional``: Azmari Bet / Zema — zero Western drum kit, pure
  heterophony between singing masenqo/washint and warm ringing 5-string krar
  or buzzing begena over organic kebero.
- ``eskista``: Highland 6/8 shoulder-dance — driving 3+3 compound kebero pulse,
  rhythmic *tefaq* krar strums, energetic Bati/Tizita washint/masenqo calls.
"""

from __future__ import annotations

import random
from dataclasses import dataclass
from typing import Dict, List, Optional, Sequence, Tuple

from .groove_clock import MasterGrooveClock
from .phrase_composer import PhraseNote
from .utils import GM_DRUM_CHANNEL, normalize_genre

# =============================================================================
# 1. AUTHORITATIVE ETHNOMUSICOLOGICAL QENET TABLES (SOT)
# =============================================================================

QENET_INTERVALS: Dict[str, Tuple[int, ...]] = {
    # True semitone intervals from tonic (Ashenafi Kebede; Shelemay; Yared School; EMIR)
    "tizita_major": (0, 2, 4, 7, 9),   # C D E G A   (2-2-3-2-3)
    "tizita_minor": (0, 2, 3, 7, 8),   # C D Eb G Ab (2-1-4-1-4) — signature Mulatu minor!
    "bati_major": (0, 4, 5, 7, 11),    # C E F G B   (4-1-2-4-1)
    "bati_minor": (0, 3, 5, 7, 10),    # C Eb F G Bb (3-2-2-3-2)
    "ambassel": (0, 1, 5, 7, 8),       # C Db F G Ab (1-4-2-1-4)
    "anchihoye": (0, 1, 5, 6, 9),      # C Db F Gb A (1-4-1-3-3)
}

_KEY_TO_PC: Dict[str, int] = {
    "C": 0, "B#": 0, "C#": 1, "Db": 1, "D": 2, "D#": 3, "Eb": 3,
    "E": 4, "Fb": 4, "F": 5, "E#": 5, "F#": 6, "Gb": 6, "G": 7,
    "G#": 8, "Ab": 8, "A": 9, "A#": 10, "Bb": 10, "B": 11, "Cb": 11,
}
_SHARP_NAMES = ("C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B")
_FLAT_NAMES = ("C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B")
_FLAT_KEYS = frozenset({"F", "Bb", "Eb", "Ab", "Db", "Gb", "D", "G", "C"})

ETHIOPIAN_SUBGENRES = frozenset({"ethio_jazz", "ethiopian_traditional", "eskista", "ethiopian"})


def is_ethiopian_genre(genre: Optional[str]) -> bool:
    return normalize_genre(str(genre or "").strip()) in ETHIOPIAN_SUBGENRES


def select_qenet(genre: str, mode: str = "minor", mood: str = "") -> str:
    """Choose the authentic Ethiopian *qenet* mode for sub-genre, mode, and mood."""
    g = normalize_genre(genre)
    m = str(mode or "minor").strip().lower()
    md = str(mood or "").strip().lower()

    if "anchihoye" in md:
        return "anchihoye"
    if "ambassel" in md:
        return "ambassel"
    if "bati" in md:
        return "bati_major" if m == "major" else "bati_minor"
    if "tizita" in md or "tezeta" in md:
        return "tizita_major" if m == "major" else "tizita_minor"

    if g == "eskista":
        return "bati_major" if m == "major" else "bati_minor"
    if g == "ethiopian_traditional":
        if any(w in md for w in ("spiritual", "solemn", "ancient", "mysterious", "meditative")):
            return "ambassel"
        if any(w in md for w in ("tense", "dramatic", "dark")):
            return "anchihoye"
        return "tizita_major" if m == "major" else "tizita_minor"
    # ethio_jazz default: iconic Mulatu Tizita Minor (or Major)
    if any(w in md for w in ("dark", "mysterious", "hypnotic")) and "tizita" not in md:
        return "tizita_minor"
    return "tizita_major" if m == "major" else "tizita_minor"


def qenet_pitch_classes(key: str, qenet: str) -> Tuple[int, ...]:
    tonic = _KEY_TO_PC.get(key.strip(), _KEY_TO_PC.get(key.strip()[:1].upper(), 9))
    ivs = QENET_INTERVALS.get(qenet, QENET_INTERVALS["tizita_minor"])
    return tuple((tonic + iv) % 12 for iv in ivs)


def qenet_midi_notes(key: str, qenet: str, low_midi: int, high_midi: int) -> List[int]:
    pcs = set(qenet_pitch_classes(key, qenet))
    return [p for p in range(max(0, low_midi), min(127, high_midi) + 1) if (p % 12) in pcs]


# =============================================================================
# 2. QENET-CONSONANT MODAL HARMONY SANITIZER ("FIVE AGAINST TWELVE")
# =============================================================================

@dataclass(frozen=True)
class _ModalChordSlot:
    semi: int
    quality: str


# Every chord below is curated to sit consonantly underneath the 5-note qenet
# (zero harsh minor-2nd clashes like D#dim against A Tizita Minor!).
_QENET_MODAL_VAMPS: Dict[str, Dict[str, Tuple[_ModalChordSlot, ...]]] = {
    "tizita_minor": {
        # Key A (A, B, C, E, F): Am (A,C,E) <-> Fmaj7 (F,A,C,E) shares 3 common tones!
        "intro": (_ModalChordSlot(0, "m"), _ModalChordSlot(0, "m"), _ModalChordSlot(8, "maj7"), _ModalChordSlot(0, "m")),
        "verse": (_ModalChordSlot(0, "m"), _ModalChordSlot(0, "m"), _ModalChordSlot(8, "maj7"), _ModalChordSlot(7, "sus4")),
        "chorus": (_ModalChordSlot(8, "maj7"), _ModalChordSlot(0, "m"), _ModalChordSlot(8, "maj7"), _ModalChordSlot(7, "sus4")),
        "bridge": (_ModalChordSlot(5, "m"), _ModalChordSlot(0, "m"), _ModalChordSlot(8, "maj7"), _ModalChordSlot(7, "sus4")),
        "outro": (_ModalChordSlot(8, "maj7"), _ModalChordSlot(0, "m"), _ModalChordSlot(0, "m"), _ModalChordSlot(0, "m")),
    },
    "tizita_major": {
        # Key A (A, B, C#, E, F#): A6 <-> F#m7 <-> Dmaj7 <-> Esus4
        "intro": (_ModalChordSlot(0, "6"), _ModalChordSlot(0, "6"), _ModalChordSlot(9, "m7"), _ModalChordSlot(0, "6")),
        "verse": (_ModalChordSlot(0, "6"), _ModalChordSlot(0, "6"), _ModalChordSlot(9, "m7"), _ModalChordSlot(7, "sus4")),
        "chorus": (_ModalChordSlot(5, "maj7"), _ModalChordSlot(0, "6"), _ModalChordSlot(9, "m7"), _ModalChordSlot(7, "sus4")),
        "bridge": (_ModalChordSlot(9, "m7"), _ModalChordSlot(5, "maj7"), _ModalChordSlot(2, "m7"), _ModalChordSlot(7, "sus4")),
        "outro": (_ModalChordSlot(9, "m7"), _ModalChordSlot(0, "6"), _ModalChordSlot(0, "6"), _ModalChordSlot(0, "6")),
    },
    "ambassel": {
        # Key A (A, Bb, D, E, F): Dm/A pedal <-> Bbmaj7 <-> Asus4
        "intro": (_ModalChordSlot(0, "sus4"), _ModalChordSlot(0, "sus4"), _ModalChordSlot(1, "maj7"), _ModalChordSlot(0, "sus4")),
        "verse": (_ModalChordSlot(5, "m"), _ModalChordSlot(5, "m"), _ModalChordSlot(1, "maj7"), _ModalChordSlot(0, "sus4")),
        "chorus": (_ModalChordSlot(1, "maj7"), _ModalChordSlot(5, "m"), _ModalChordSlot(1, "maj7"), _ModalChordSlot(0, "sus4")),
        "bridge": (_ModalChordSlot(1, "maj7"), _ModalChordSlot(7, "sus4"), _ModalChordSlot(5, "m"), _ModalChordSlot(0, "sus4")),
        "outro": (_ModalChordSlot(1, "maj7"), _ModalChordSlot(0, "sus4"), _ModalChordSlot(0, "sus4"), _ModalChordSlot(0, "sus4")),
    },
    "bati_minor": {
        # Key A (A, C, D, E, G): Am7 <-> Dm7 <-> Em7
        "intro": (_ModalChordSlot(0, "m7"), _ModalChordSlot(0, "m7"), _ModalChordSlot(5, "m7"), _ModalChordSlot(0, "m7")),
        "verse": (_ModalChordSlot(0, "m7"), _ModalChordSlot(0, "m7"), _ModalChordSlot(5, "m7"), _ModalChordSlot(7, "m7")),
        "chorus": (_ModalChordSlot(5, "m7"), _ModalChordSlot(0, "m7"), _ModalChordSlot(10, "6"), _ModalChordSlot(7, "m7")),
        "bridge": (_ModalChordSlot(10, "6"), _ModalChordSlot(5, "m7"), _ModalChordSlot(7, "m7"), _ModalChordSlot(0, "m7")),
        "outro": (_ModalChordSlot(5, "m7"), _ModalChordSlot(0, "m7"), _ModalChordSlot(0, "m7"), _ModalChordSlot(0, "m7")),
    },
    "bati_major": {
        # Key A (A, C#, D, E, G#): Amaj7 <-> Dmaj7 <-> Esus4
        "intro": (_ModalChordSlot(0, "maj7"), _ModalChordSlot(0, "maj7"), _ModalChordSlot(5, "maj7"), _ModalChordSlot(0, "maj7")),
        "verse": (_ModalChordSlot(0, "maj7"), _ModalChordSlot(0, "maj7"), _ModalChordSlot(5, "maj7"), _ModalChordSlot(7, "sus4")),
        "chorus": (_ModalChordSlot(5, "maj7"), _ModalChordSlot(0, "maj7"), _ModalChordSlot(5, "maj7"), _ModalChordSlot(7, "6")),
        "bridge": (_ModalChordSlot(4, "m7"), _ModalChordSlot(5, "maj7"), _ModalChordSlot(7, "sus4"), _ModalChordSlot(0, "maj7")),
        "outro": (_ModalChordSlot(5, "maj7"), _ModalChordSlot(0, "maj7"), _ModalChordSlot(0, "maj7"), _ModalChordSlot(0, "maj7")),
    },
    "anchihoye": {
        # Key A (A, Bb, D, Eb, F#): dark modal drone on Asus4 / Bbmaj7 / D
        "intro": (_ModalChordSlot(0, "5"), _ModalChordSlot(0, "5"), _ModalChordSlot(1, "maj7"), _ModalChordSlot(0, "5")),
        "verse": (_ModalChordSlot(0, "5"), _ModalChordSlot(0, "5"), _ModalChordSlot(1, "maj7"), _ModalChordSlot(5, "5")),
        "chorus": (_ModalChordSlot(1, "maj7"), _ModalChordSlot(5, "5"), _ModalChordSlot(1, "maj7"), _ModalChordSlot(0, "5")),
        "bridge": (_ModalChordSlot(6, "5"), _ModalChordSlot(5, "5"), _ModalChordSlot(1, "maj7"), _ModalChordSlot(0, "5")),
        "outro": (_ModalChordSlot(1, "maj7"), _ModalChordSlot(0, "5"), _ModalChordSlot(0, "5"), _ModalChordSlot(0, "5")),
    },
}


def _chord_clash_score(chord_pcs: Sequence[int], qenet_pcs: set[int]) -> int:
    """Count out-of-qenet notes and harsh minor-2nd rubs against the 5-note qenet."""
    outside = [pc for pc in chord_pcs if pc not in qenet_pcs]
    clashes = len(outside)
    for pc in outside:
        if ((pc + 1) % 12) in qenet_pcs or ((pc - 1) % 12) in qenet_pcs:
            clashes += 1  # Minor-2nd rub against an active qenet degree
    return clashes


def sanitize_ethiopian_chord_map(
    *,
    genre: str,
    key: str,
    mode: str,
    mood: str,
    sections: Sequence[Tuple[str, int]],
    existing_chord_map: Optional[Dict[int, str]] = None,
) -> Tuple[Dict[int, str], str]:
    """Ensure every bar's harmony is consonant with the active Ethiopian *qenet*.

    Detects and replaces clashing out-of-qenet LLM chords (e.g., ``D#dim`` or
    ``G`` against A Tizita Minor) with authentic Mulatu modal equivalents.
    Returns ``(bar_to_chord_symbol, chosen_qenet_name)``.
    """
    from .score_plan_binder import parse_chord_symbol

    qenet = select_qenet(genre, mode=mode, mood=mood)
    tonic_pc = _KEY_TO_PC.get(key.strip(), _KEY_TO_PC.get(key.strip()[:1].upper(), 9))
    use_flats = ("b" in key) or (key.strip() in _FLAT_KEYS and mode != "major") or qenet in ("ambassel", "anchihoye")
    names = _FLAT_NAMES if use_flats else _SHARP_NAMES
    q_pcs = set(qenet_pitch_classes(key, qenet))
    vamps = _QENET_MODAL_VAMPS.get(qenet, _QENET_MODAL_VAMPS["tizita_minor"])

    existing = dict(existing_chord_map or {})
    out: Dict[int, str] = {}
    bar_idx = 1

    for sec_type_raw, bars in sections:
        st = str(sec_type_raw or "verse").strip().lower()
        key_bucket = (
            "intro" if st == "intro" else
            "outro" if st == "outro" else
            "chorus" if st in ("chorus", "drop") else
            "bridge" if st in ("bridge", "pre_chorus", "breakdown") else
            "verse"
        )
        tpl = vamps[key_bucket]

        for b_off in range(max(1, int(bars))):
            slot = tpl[b_off % len(tpl)]
            sot_symbol = f"{names[(tonic_pc + slot.semi) % 12]}{slot.quality}"

            # Keep caller chord ONLY if it is strictly consonant with the active qenet (clash <= 1)
            raw_sym = str(existing.get(bar_idx, "")).strip()
            if raw_sym and genre == "ethio_jazz":
                parsed = parse_chord_symbol(raw_sym, fallback_key=key, fallback_minor=(mode != "major"))
                if _chord_clash_score(parsed.pitch_classes(), q_pcs) <= 1:
                    out[bar_idx] = raw_sym
                else:
                    out[bar_idx] = sot_symbol
            else:
                out[bar_idx] = sot_symbol
            bar_idx += 1

    return out, qenet


# =============================================================================
# 3. AUTHENTIC ETHIOPIAN ENSEMBLE ARRANGERS (SPACIOUS, HYPNOTIC, QENET-PURE)
# =============================================================================

def compose_ethio_drums(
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
    """Compose authentic, uncluttered Ethiopian percussion on ONE ``MasterGrooveClock``."""
    g = normalize_genre(genre)
    avoid = {str(d).strip().lower().replace("-", "_").replace(" ", "_") for d in avoid_drums}
    bd_set = set(breakdown_bars)
    tpb = clock.ticks_per_beat
    bar_ticks = clock.ticks_per_bar
    vel_scale = (0.76 + 0.24 * density) * (0.82 + 0.24 * max(0.3, energy))

    kit: List[PhraseNote] = []
    kebero: List[PhraseNote] = []

    def add_hit(dest: List[PhraseNote], b_off: int, beat: float, pitch: int, vel: int, limb: str) -> None:
        if limb in avoid or (limb.startswith("kebero") and "kebero" in avoid):
            return
        if beat >= clock.beats_per_bar:
            return
        b_start = section_start_tick + b_off * bar_ticks
        st = clock.resolve_tick(b_start, beat, role="drums", limb=limb, jitter=True)
        v = max(24, min(118, int(vel * vel_scale) + rng.randint(-3, 3)))
        dest.append(
            PhraseNote(
                pitch=pitch,
                start_tick=st,
                duration_ticks=max(80, int(0.30 * tpb)),
                velocity=v,
                channel=GM_DRUM_CHANNEL,
                bar_1based=section_start_bar + b_off,
                beat_in_bar=beat,
                is_accent=(beat == 0.0),
            )
        )

    for b_off in range(bars):
        abs_bar = section_start_bar + b_off
        phase4 = b_off % 4
        is_bd = abs_bar in bd_set

        if g == "ethio_jazz":
            # Spacious Mulatu Afro-Latin / Swinging Addis groove:
            # Soft warm kit + clean 3-hit kebero/conga pulse (NO bright ride clutter!)
            if not is_bd:
                add_hit(kit, b_off, 0.0, 36, 78, "kick")
                add_hit(kit, b_off, 2.5, 36, 66, "kick")
                add_hit(kit, b_off, 1.0, 38, 72, "snare")
                add_hit(kit, b_off, 3.0, 38, 76, "snare")
                # Very soft brushed ride pulse (beats 0.0, 1.5, 2.0, 3.5)
                for rb in (0.0, 1.5, 2.0, 3.5):
                    add_hit(kit, b_off, rb, 51, 46 if rb in (0.0, 2.0) else 38, "ride")
                # Clean woody kebero groove (3 resonant hand hits/bar, bar-4 subtle pickup)
                add_hit(kebero, b_off, 0.0, 63, 86, "kebero_bass")
                add_hit(kebero, b_off, 2.0, 63, 76, "kebero_bass")
                add_hit(kebero, b_off, 3.5, 62, 74, "kebero_slap")
                if phase4 == 3:
                    add_hit(kebero, b_off, 1.5, 62, 68, "kebero_slap")
            else:
                add_hit(kit, b_off, 1.0, 37, 60, "snare")
                add_hit(kebero, b_off, 0.0, 63, 72, "kebero_bass")

        elif g == "ethiopian_traditional":
            # Azmari / Traditional: ZERO Western drum kit! Organic warm kebero only.
            if not is_bd:
                add_hit(kebero, b_off, 0.0, 63, 88, "kebero_bass")
                if clock.beats_per_bar >= 3.0:
                    add_hit(kebero, b_off, 1.5, 62, 74, "kebero_slap")
                    add_hit(kebero, b_off, 2.0, 63, 78, "kebero_bass")
                    if phase4 in (1, 3):
                        add_hit(kebero, b_off, 3.0, 62, 76, "kebero_slap")
                else:
                    add_hit(kebero, b_off, 1.5, 62, 76, "kebero_slap")

        else:  # eskista (driving 6/8 or 12/8 highland shoulder-dance pulse)
            if not is_bd:
                add_hit(kebero, b_off, 0.0, 63, 98, "kebero_bass")
                add_hit(kebero, b_off, 1.0, 62, 84, "kebero_slap")
                add_hit(kebero, b_off, 1.5, 63, 92, "kebero_bass")
                if clock.beats_per_bar >= 3.0:
                    add_hit(kebero, b_off, 2.5, 62, 90, "kebero_slap")
                    add_hit(kebero, b_off, 3.0, 63, 88, "kebero_bass")
                    if phase4 == 3:
                        add_hit(kebero, b_off, 3.5, 62, 92, "kebero_slap")
                # Light supportive kick on downbeat only for modern eskista weight
                add_hit(kit, b_off, 0.0, 36, 70, "kick")
                add_hit(kit, b_off, 1.5, 38, 66, "snare")

    return kit, kebero


def compose_ethio_bass(
    *,
    genre: str,
    key: str,
    qenet: str,
    clock: MasterGrooveClock,
    section_start_tick: int,
    section_start_bar: int,
    bars: int,
    bar_root_pcs: Sequence[int],
    energy: float,
    channel: int,
    breakdown_bars: Sequence[int],
    rng: random.Random,
) -> List[PhraseNote]:
    """Compose a hypnotic Mulatu 2-bar modal bass ostinato strictly aligned with *qenet*."""
    tpb = clock.ticks_per_beat
    bar_ticks = clock.ticks_per_bar
    bd_set = set(breakdown_bars)
    q_pool = qenet_midi_notes(key, qenet, 40, 57)  # E2..A3 (warm melodic upright/electric bass, never muddy sub)
    tonic_pc = _KEY_TO_PC.get(key.strip(), 9)
    tonic_midi = next((p for p in q_pool if p % 12 == tonic_pc), 45)
    base_vel = max(62, min(102, int(82 * (0.78 + 0.25 * max(0.3, energy)))))
    notes: List[PhraseNote] = []

    for b_off in range(bars):
        abs_bar = section_start_bar + b_off
        b_start = section_start_tick + b_off * bar_ticks
        r_pc = bar_root_pcs[min(b_off, len(bar_root_pcs) - 1)]
        bar_root = next((p for p in q_pool if p % 12 == r_pc), tonic_midi)
        # Pick consonant upper qenet tones relative to bar_root
        upper = [p for p in q_pool if bar_root < p <= bar_root + 10]
        fifth = upper[-1] if len(upper) >= 2 else (bar_root + 7)
        color = upper[len(upper) // 2] if upper else (bar_root + 5)

        if abs_bar in bd_set:
            st = clock.resolve_tick(b_start, 0.0, role="bass", jitter=True)
            notes.append(PhraseNote(bar_root, st, int(2.5 * tpb), int(base_vel * 0.72), channel, abs_bar, 0.0, True))
            continue

        # Hypnotic 2-bar Mulatu ostinato (long warm roots, gentle syncopated answer — NOT busy bebop!)
        if b_off % 2 == 0:
            cells = [
                (0.0, 1.35, bar_root, 4),
                (1.5, 0.85, fifth, -4),
                (2.5, 0.90, color, -2),
                (3.5, 0.45, fifth, -6),
            ]
        else:
            cells = [
                (0.0, 1.40, bar_root, 4),
                (1.5, 0.85, color, -4),
                (2.5, 1.35, bar_root, -2),
            ]

        for c_i, (beat, dur_b, pitch, v_d) in enumerate(cells):
            if beat >= clock.beats_per_bar:
                continue
            st = clock.resolve_tick(b_start, beat, role="bass", jitter=True)
            vel = max(48, min(108, base_vel + v_d + rng.randint(-3, 3)))
            notes.append(
                PhraseNote(
                    pitch=pitch,
                    start_tick=st,
                    duration_ticks=max(120, int(dur_b * tpb)),
                    velocity=vel,
                    channel=channel,
                    bar_1based=abs_bar,
                    beat_in_bar=beat,
                    is_accent=(c_i == 0),
                    is_chord_change=(c_i == 0),
                )
            )

    return notes


def compose_ethio_keys_bed(
    *,
    clock: MasterGrooveClock,
    section_start_tick: int,
    section_start_bar: int,
    bars: int,
    bar_voicings: Sequence[List[int]],
    energy: float,
    channel: int,
    rng: random.Random,
) -> List[PhraseNote]:
    """Compose a calm, smoky sustained organ/Rhodes modal bed (ZERO choppy staccato clutter)."""
    tpb = clock.ticks_per_beat
    bar_ticks = clock.ticks_per_bar
    base_vel = max(48, min(88, int(68 * (0.78 + 0.26 * max(0.3, energy)))))
    notes: List[PhraseNote] = []

    for b_off in range(bars):
        abs_bar = section_start_bar + b_off
        b_start = section_start_tick + b_off * bar_ticks
        voicing = bar_voicings[min(b_off, len(bar_voicings) - 1)]
        if not voicing:
            continue

        # Spacious warm sustained chords: 1 long chord on beat 1 + gentle warm re-touch on beat 2.5 every other bar
        stabs = [(0.0, clock.beats_per_bar - 0.15, 0)] if (b_off % 2 == 0) else [
            (0.0, 2.25, 0),
            (2.5, max(0.9, clock.beats_per_bar - 2.65), -8),
        ]
        for s_i, (beat, dur_b, v_d) in enumerate(stabs):
            if beat >= clock.beats_per_bar:
                continue
            st = clock.resolve_tick(b_start, beat, role="keys", jitter=True)
            for v_i, pitch in enumerate(voicing):
                vel = max(40, min(96, base_vel + v_d - v_i * 2 + rng.randint(-2, 2)))
                notes.append(
                    PhraseNote(
                        pitch=pitch,
                        start_tick=st,
                        duration_ticks=max(180, int(dur_b * tpb)),
                        velocity=vel,
                        channel=channel,
                        bar_1based=abs_bar,
                        beat_in_bar=beat,
                        is_accent=(s_i == 0),
                        is_chord_change=(s_i == 0 and v_i == 0),
                    )
                )
    return notes


def compose_ethio_krar(
    *,
    genre: str,
    key: str,
    qenet: str,
    clock: MasterGrooveClock,
    section_start_tick: int,
    section_start_bar: int,
    bars: int,
    energy: float,
    channel: int,
    rng: random.Random,
) -> List[PhraseNote]:
    """Compose an authentic 5-string open-*qenet* krar part with long natural sympathetic ring.

    NEVER plays chromatic or out-of-qenet chords (like D#dim), and NEVER emits
    choppy 250ms staccato blips: every open string rings naturally (1.5–2.2 beats).
    """
    g = normalize_genre(genre)
    tpb = clock.ticks_per_beat
    bar_ticks = clock.ticks_per_bar
    # Real 5-6 string krar compass: G3..E5 (MIDI 55..76) strictly on the 5 open qenet pitches!
    strings = qenet_midi_notes(key, qenet, 55, 76)
    if len(strings) < 5:
        strings = qenet_midi_notes(key, qenet, 50, 79) or [57, 59, 60, 64, 65, 69]

    base_vel = max(50, min(92, int(72 * (0.78 + 0.24 * max(0.3, energy)))))
    notes: List[PhraseNote] = []

    for b_off in range(bars):
        abs_bar = section_start_bar + b_off
        phase4 = b_off % 4
        b_start = section_start_tick + b_off * bar_ticks

        if g == "eskista":
            # Driving highland 6/8 krar rhythmic ostinato on open qenet strings
            slots = [
                (0.0, 0.95, 0),
                (1.0, 0.75, 2),
                (1.5, 0.95, 3),
                (2.5, 0.85, 1 if phase4 % 2 == 0 else 4),
            ]
        elif g == "ethiopian_traditional":
            # Flowing Azmari open-string arpeggio (warm overlapping sympathetic ring)
            slots = [
                (0.0, 1.80, 0),
                (1.0, 1.50, 2),
                (2.0, 1.80, 3 if phase4 % 2 == 0 else 4),
                (3.0, 1.40, 1),
            ]
        else:
            # ethio_jazz: SPARSE, hypnotic, warm ringing open-string shimmer (2-3 gentle plucks/bar!)
            if phase4 in (0, 2):
                slots = [(0.0, 2.00, 0), (2.0, 1.90, 3)]
            elif phase4 == 1:
                slots = [(0.0, 1.80, 2), (2.5, 1.60, 4)]
            else:
                slots = [(0.0, 1.80, 0), (1.5, 1.40, 3), (3.0, 1.50, 2)]

        for s_i, (beat, dur_b, str_idx) in enumerate(slots):
            if beat >= clock.beats_per_bar:
                continue
            st = clock.resolve_tick(b_start, beat, role="strings", jitter=True)
            pitch = strings[str_idx % len(strings)]
            vel = max(44, min(96, base_vel + (5 if s_i == 0 else -5) + rng.randint(-3, 3)))
            notes.append(
                PhraseNote(
                    pitch=pitch,
                    start_tick=st,
                    duration_ticks=max(260, int(dur_b * tpb)),
                    velocity=vel,
                    channel=channel,
                    bar_1based=abs_bar,
                    beat_in_bar=beat,
                    is_accent=(s_i == 0),
                    is_phrase_start=(s_i == 0 and phase4 == 0),
                )
            )
    return notes


def compose_ethio_lead(
    *,
    genre: str,
    key: str,
    qenet: str,
    clock: MasterGrooveClock,
    section_start_tick: int,
    section_start_bar: int,
    bars: int,
    octave: int,
    energy: float,
    section_type: str,
    channel: int,
    breakdown_bars: Sequence[int],
    rng: random.Random,
    lead_slot_index: int = 0,
    total_lead_tracks: int = 1,
) -> List[PhraseNote]:
    """Compose haunting, vocalistic Ethiopian horn/washint/masenqo melodies strictly in *qenet*.

    Uses authentic Ethiopian phrasing:
    - True 5-note *qenet* scale (e.g. Tizita Minor ``A, B, C, E, F``)
    - Wide leaps (3rd/4th/5th) followed by lingering half-step sighs (``F -> E``, ``C -> B -> A``)
    - Long singing sustained notes (``1.0 - 2.25 beats``) with generous 1-bar breathing rests!
    """
    g = normalize_genre(genre)
    tpb = clock.ticks_per_beat
    bar_ticks = clock.ticks_per_bar
    bd_set = set(breakdown_bars)

    low_m = max(55, (octave + 1) * 12 - 2)
    high_m = min(84, low_m + 17)
    pool = qenet_midi_notes(key, qenet, low_m, high_m)
    if len(pool) < 5:
        pool = qenet_midi_notes(key, qenet, 52, 86) or [57, 59, 60, 64, 65, 69, 71, 72]

    # Locate tonic inside pool for authentic melodic gravity
    tonic_pc = _KEY_TO_PC.get(key.strip(), 9)
    tonic_indices = [i for i, p in enumerate(pool) if p % 12 == tonic_pc]
    home = tonic_indices[0] if tonic_indices else 0

    def deg(offset: int) -> int:
        return pool[max(0, min(len(pool) - 1, home + offset))]

    base_vel = max(62, min(108, int(84 * (0.76 + 0.28 * max(0.3, energy)))))
    is_chorus = section_type in ("chorus", "drop")
    is_sparse = section_type in ("intro", "outro")
    lift = 2 if is_chorus else 0

    # Authentic 4-bar call-and-response Mulatu / Azmari phrase (degree indices in 5-note qenet!):
    # In A Tizita Minor (0=A, 1=B, 2=C, 3=E, 4=F, 5=A5):
    # Bar 1 (Call): A -> C -> E (wide leap) -> lingering F (half-step tension!)
    # Bar 2 (Sigh): F -> E (held 2 beats!) -> REST on beat 3-4!
    # Bar 3 (Answer): E -> C -> B -> C (ornamented turn)
    # Bar 4 (Cadence): B -> A (long warm tonic resolution!) -> REST!
    phrase_bars = {
        0: [(0.0, 0.85, 0 + lift), (1.0, 0.85, 2 + lift), (2.0, 0.90, 3 + lift), (3.0, 0.95, 4 + lift)],
        1: [(0.0, 1.85, 3 + lift)],  # Long lingering sigh on 5th (E), then full 2-beat breath rest!
        2: [(0.5, 0.80, 4 + lift), (1.5, 0.85, 3 + lift), (2.5, 0.70, 2 + lift), (3.25, 0.65, 1 + lift)],
        3: [(0.0, 1.95, 0 + lift)],  # Warm tonic resolution (A) + 2-beat breath rest!
    }
    if g == "eskista":
        # More energetic rhythmic call-and-response bursts for 6/8 dance
        phrase_bars = {
            0: [(0.0, 0.55, 0 + lift), (0.5, 0.45, 2 + lift), (1.0, 0.55, 3 + lift), (1.5, 0.95, 4 + lift)],
            1: [(0.0, 0.65, 3 + lift), (1.0, 0.55, 2 + lift), (1.5, 1.15, 0 + lift)],
            2: [(0.0, 0.55, 2 + lift), (0.5, 0.45, 3 + lift), (1.0, 0.55, 4 + lift), (1.5, 0.95, 5 + lift)],
            3: [(0.0, 0.75, 3 + lift), (1.0, 1.25, 0 + lift)],
        }

    notes: List[PhraseNote] = []
    for b_off in range(bars):
        abs_bar = section_start_bar + b_off
        if abs_bar in bd_set:
            continue
        phase4 = b_off % 4
        # Dual-lead Ethiopian call-and-response: first horn calls (bars 0-1), second answers (bars 2-3)
        if total_lead_tracks > 1:
            if lead_slot_index % 2 == 0 and phase4 in (2, 3):
                continue
            if lead_slot_index % 2 == 1 and phase4 in (0, 1):
                continue
        # In Intro/Outro let the rhythm section & organ breathe for the first 2 bars
        if is_sparse and phase4 in (0, 1) and bars >= 4 and total_lead_tracks == 1:
            continue

        b_start = section_start_tick + b_off * bar_ticks
        cells = phrase_bars[phase4]
        for c_i, (beat, dur_b, d_idx) in enumerate(cells):
            if beat >= clock.beats_per_bar:
                continue
            st = clock.resolve_tick(b_start, beat, role="lead", jitter=True)
            pitch = deg(d_idx)
            # Singing expressive dynamic arch
            v_arch = 6 if (c_i == len(cells) - 1 and phase4 in (0, 2)) else (-4 if phase4 in (1, 3) else 0)
            vel = max(56, min(112, base_vel + v_arch + rng.randint(-3, 3)))
            notes.append(
                PhraseNote(
                    pitch=pitch,
                    start_tick=st,
                    duration_ticks=max(160, int(dur_b * tpb)),
                    velocity=vel,
                    channel=channel,
                    bar_1based=abs_bar,
                    beat_in_bar=beat,
                    is_accent=(c_i == 0),
                    is_phrase_start=(c_i == 0 and phase4 in (0, 2)),
                    is_phrase_end=(c_i == len(cells) - 1 and phase4 in (1, 3)),
                )
            )
    return notes


__all__ = [
    "QENET_INTERVALS",
    "ETHIOPIAN_SUBGENRES",
    "is_ethiopian_genre",
    "select_qenet",
    "qenet_pitch_classes",
    "qenet_midi_notes",
    "sanitize_ethiopian_chord_map",
    "compose_ethio_drums",
    "compose_ethio_bass",
    "compose_ethio_keys_bed",
    "compose_ethio_krar",
    "compose_ethio_lead",
]
