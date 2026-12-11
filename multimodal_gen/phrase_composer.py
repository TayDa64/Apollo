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
import re
from dataclasses import dataclass
from typing import Any, Dict, List, Optional, Sequence, Tuple

from .groove_clock import MasterGrooveClock
from .utils import GM_DRUM_CHANNEL, ScaleType, TICKS_PER_BEAT, get_scale_notes, normalize_genre

_KEY_TO_PC: Dict[str, int] = {
    "C": 0, "B#": 0, "C#": 1, "Db": 1, "D": 2, "D#": 3, "Eb": 3,
    "E": 4, "Fb": 4, "F": 5, "E#": 5, "F#": 6, "Gb": 6, "G": 7,
    "G#": 8, "Ab": 8, "A": 9, "A#": 10, "Bb": 10, "B": 11, "Cb": 11,
}


def _norm_hint(value: Optional[str]) -> str:
    return re.sub(r"[^a-z0-9]+", "_", str(value or "").strip().lower()).strip("_")


def _resolve_pack_spec(genre: str, runtime_spec: Optional[Dict[str, Any]]) -> Optional[Dict[str, Any]]:
    if runtime_spec is not None:
        return runtime_spec
    try:
        from .genre_pack_adapter import get_runtime_spec

        return get_runtime_spec(genre)
    except Exception:
        return None


def _is_rock_family(g: str, spec: Optional[Dict[str, Any]]) -> bool:
    try:
        from .genre_pack_adapter import is_rock_family_genre

        return is_rock_family_genre(g, spec)
    except Exception:
        return "rock" in g or g in ("grunge", "punk", "punk_rock")


def _extract_archetype_info(
    spec: Optional[Dict[str, Any]],
) -> Tuple[Dict[str, Any], Dict[str, Any], str]:
    """Extract ``(archetype_dict, drum_accents_dict, melody_motif_family)`` from a Tier-2 spec."""
    if not isinstance(spec, dict):
        return {}, {}, ""
    arch_raw = spec.get("archetype")
    arch_dict: Dict[str, Any] = dict(arch_raw) if isinstance(arch_raw, dict) else {}
    rhythm_raw = spec.get("rhythm")
    rhythm_dict: Dict[str, Any] = rhythm_raw if isinstance(rhythm_raw, dict) else {}
    roles_raw = spec.get("roles")
    roles_dict: Dict[str, Any] = roles_raw if isinstance(roles_raw, dict) else {}

    accents_raw = rhythm_dict.get("drum_accents")
    if not isinstance(accents_raw, dict) or not accents_raw:
        accents_raw = arch_dict.get("drum_accents")
    drum_accents: Dict[str, Any] = dict(accents_raw) if isinstance(accents_raw, dict) else {}

    motif_family = _norm_hint(
        str(roles_dict.get("melody_motif_family") or arch_dict.get("melody_motif_family") or "")
    )
    return arch_dict, drum_accents, motif_family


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
    pattern_hint: Optional[str] = None,
    runtime_spec: Optional[Dict[str, Any]] = None,
    section_type: str = "verse",
    section_occurrence: int = 0,
    is_duet_mode: bool = False,
    bar_tensions: Optional[Sequence[float]] = None,
) -> Tuple[List[PhraseNote], List[PhraseNote]]:
    """Compose a section-aware, 4-bar-evolving drum groove strictly locked to ``MasterGrooveClock``.

    Consults ``GenrePack v1`` Tier-2 runtime specs (timelines, backbeat, feel,
    subgenre skeletons), honors ``pattern_hint`` tokens across all genres, and
    shapes distinct textures across Intro, Verse, Pre-Chorus, Chorus, Bridge,
    Solo, and Outro with bar-end transition fills.

    Returns ``(kit_notes, kebero_notes)`` where ``kebero_notes`` is populated ONLY
    for Ethiopian genres (and kept synchronized on the exact same clock — never
    duplicated by an independent second strategy).
    """
    _ = is_duet_mode
    g = normalize_genre(genre)
    sec = str(section_type or "verse").strip().lower()
    occ = max(0, int(section_occurrence))
    spec = _resolve_pack_spec(genre, runtime_spec)
    hint = _norm_hint(pattern_hint)
    avoid = {str(d).strip().lower().replace("-", "_").replace(" ", "_") for d in avoid_drums}
    bd_set = set(breakdown_bars)
    tpb = clock.ticks_per_beat
    bar_ticks = clock.ticks_per_bar
    max_b = clock.beats_per_bar

    sec_energy_mult = {
        "intro": 0.78,
        "verse": 0.94 + min(0.06, occ * 0.04),
        "pre_chorus": 1.02,
        "buildup": 1.04,
        "chorus": 1.10 + (0.06 if occ >= 2 else 0.0),
        "drop": 1.12,
        "bridge": 0.86,
        "breakdown": 0.76,
        "solo": 1.08,
        "outro": 0.80,
    }.get(sec, 1.0)
    vel_scale = (0.76 + 0.28 * density) * (0.80 + 0.28 * max(0.25, energy)) * sec_energy_mult

    is_intro = sec == "intro"
    is_chorus_like = sec in ("chorus", "drop")
    is_pre = sec in ("pre_chorus", "buildup")
    is_bridge_like = sec in ("bridge", "breakdown")
    is_solo = sec in ("solo", "variation")
    is_outro = sec == "outro"

    rhythm_spec = (spec.get("rhythm") or {}) if spec else {}
    feel = str(rhythm_spec.get("feel") or "").strip().lower()
    half_time_snare = bool(rhythm_spec.get("half_time_snare", False))
    hihat_rolls = bool(rhythm_spec.get("hihat_rolls", False))
    hihat_density = str(rhythm_spec.get("hihat_density") or "8th").strip().lower()
    _arch_dict, drum_accents, _ = _extract_archetype_info(spec)

    drum_timelines: List[Tuple[str, List[Tuple[float, float]], bool]] = []
    if spec is not None:
        try:
            from .genre_pack_adapter import extract_role_timelines

            drum_timelines = extract_role_timelines(spec, "drums", beats_per_bar=max_b)
        except Exception:
            drum_timelines = []

    matched_timeline: Optional[Tuple[str, List[Tuple[float, float]], bool]] = None
    if hint and drum_timelines:
        for tl in drum_timelines:
            tl_tok = _norm_hint(tl[0])
            if tl_tok and (tl_tok == hint or tl_tok in hint or hint in tl_tok):
                matched_timeline = tl
                break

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
        if beat < 0.0 or beat >= max_b - 1e-4:
            return
        if "drums" in avoid or limb in avoid:
            return
        if (limb in ("hihat", "open_hat") or pitch in (42, 44, 46)) and (
            "hihat" in avoid or "hi_hat" in avoid or "hihats" in avoid or "hats" in avoid
        ):
            return
        if (limb == "open_hat" or pitch == 46) and "open_hihat" in avoid:
            return
        if (limb in ("snare", "ghost_snare") or pitch in (38, 40)) and ("snare" in avoid or "snare_drum" in avoid):
            return
        if (limb == "kick" or pitch in (35, 36)) and ("kick" in avoid or "bass_drum" in avoid):
            return
        if (limb == "clap" or pitch == 39) and "clap" in avoid:
            return
        if (limb == "tom" or pitch in (41, 43, 45, 47, 48, 50)) and ("tom" in avoid or "toms" in avoid):
            return
        if (limb == "crash" or pitch in (49, 55, 57)) and ("crash" in avoid or "cymbal" in avoid):
            return
        if (limb == "ride" or pitch in (51, 59)) and ("ride" in avoid or "cymbal" in avoid):
            return
        if limb == "cowbell" and ("cowbell" in avoid or "cowbell_808" in avoid):
            return
        if (limb == "rimshot" or pitch == 37) and ("rimshot" in avoid or "sidestick" in avoid or "rim" in avoid):
            return
        if limb.startswith("kebero") and "kebero" in avoid:
            return

        b_start = section_start_tick + bar_off * bar_ticks
        bar_t = (
            max(0.0, min(1.0, float(bar_tensions[min(bar_off, len(bar_tensions) - 1)])))
            if bar_tensions
            else energy
        )
        t_mult = 0.84 + 0.34 * bar_t
        st = clock.resolve_tick(b_start, beat, role="drums", limb=limb, jitter=True)
        v = max(24, min(124, int(vel * vel_scale * t_mult) + rng.randint(-4, 4)))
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

    rock_family = _is_rock_family(g, spec)
    known_legacy = frozenset(
        {
            "ambient",
            "funk",
            "g_funk",
            "boom_bap",
            "lofi",
            "ethio_jazz",
            "ethiopian_traditional",
            "eskista",
            "trap_soul",
            "house",
            "drill",
            "trap",
            "jazz",
            "rock",
            "rnb",
            "neo_soul",
            "cinematic",
            "classical",
            "pop",
        }
    )

    for b_off in range(bars):
        abs_bar = section_start_bar + b_off
        phase4 = b_off % 4  # 0=A, 1=A', 2=B, 3=Turnaround
        is_bd = abs_bar in bd_set

        # Explicit pattern_hint overrides (closes the dropped pattern_hint gap!)
        if hint and any(tok in hint for tok in ("kebero_6_8", "afro_bell", "compound_6_8")) or (
            g == "tezeta_6_8" or (feel == "compound_3_3" and g not in ("ethiopian_traditional", "eskista"))
        ):
            # Compound 6/8 Tezeta Ethio-Jazz: 3+3 kebero + Euclidean E(7,12,0) Afro-bell + warm brush kit
            if not is_bd:
                keb_hits = next(
                    (h for name, h, _ in drum_timelines if "kebero" in _norm_hint(name)),
                    [(0.0, 1.0), (0.75, 0.62), (1.25, 0.78), (1.5, 1.0), (2.25, 0.62), (2.75, 0.78)],
                )
                for kb_beat, w in keb_hits:
                    is_bass = w >= 0.90 or abs(kb_beat % 1.5) < 0.05
                    add_hit(
                        kebero,
                        b_off,
                        kb_beat,
                        63 if is_bass else 62,
                        int(92 * w),
                        "kebero_bass" if is_bass else "kebero_slap",
                    )
                bell_hits = next(
                    (h for name, h, _ in drum_timelines if "bell" in _norm_hint(name)),
                    [(0.0, 1.0), (0.5, 0.74), (1.0, 0.74), (1.5, 0.88), (2.0, 0.74), (2.5, 0.74)],
                )
                for b_beat, w in bell_hits:
                    add_hit(kit, b_off, b_beat, 51, int(68 * w), "ride")
                add_hit(kit, b_off, 0.0, 36, 84, "kick")
                if max_b >= 2.0:
                    add_hit(kit, b_off, round(max_b * 0.5, 2), 38, 78, "snare")
            else:
                add_hit(kit, b_off, 0.0, 51, 58, "ride")
            continue

        if hint and any(tok in hint for tok in ("amapiano", "afro_shaker", "soft_four_on_floor")) or (
            g == "amapiano" or feel == "afro_shaker"
        ):
            # Amapiano: soft 4-on-the-floor kick + 16th shaker groove + subtle rim/conga pocket
            if not is_bd:
                for kb in (0.0, 1.0, 2.0, 3.0):
                    add_hit(kit, b_off, kb, 36, 90 if kb in (0.0, 2.0) else 82, "kick")
                shaker_hits = next(
                    (h for name, h, _ in drum_timelines if "shaker" in _norm_hint(name)),
                    [(i * 0.25, 0.90 if i % 4 == 2 else 0.72) for i in range(16) if i not in (1, 5, 9, 13)],
                )
                for sb, w in shaker_hits:
                    add_hit(kit, b_off, sb, 70, int(74 * w), "shaker", dur_beats=0.15)
                if phase4 in (1, 3):
                    add_hit(kit, b_off, 1.75, 37, 62, "snare")
                    add_hit(kit, b_off, 3.5, 62, 64, "perc")
            else:
                for i in range(0, 16, 2):
                    add_hit(kit, b_off, i * 0.25, 70, 56, "shaker", dur_beats=0.15)
            continue

        if hint and any(tok in hint for tok in ("half_time_snare", "trap_hat_rolls", "dark_trap")) or (
            g == "dark_trap"
        ):
            # Dark Trap: strict half-time snare on beat 2.0 (beat 3), sparse sub kick, 16th + triplet hat rolls
            if not is_bd:
                kicks = [0.0, 1.75, 2.5] if phase4 % 2 == 0 else [0.0, 0.75, 2.75]
                for kb in kicks:
                    add_hit(kit, b_off, kb, 36, 110 if kb == 0.0 else 94, "kick")
                for step in range(8):
                    add_hit(kit, b_off, step * 0.5, 42, 74 if step % 2 == 0 else 56, "hihat")
                if phase4 in (1, 3) or "roll" in hint or hihat_rolls:
                    for rt in (2.5, 2.667, 2.833, 3.25, 3.5, 3.667, 3.833):
                        add_hit(kit, b_off, rt, 42, 68, "hihat", dur_beats=0.12)
            add_hit(kit, b_off, 2.0, 38, 106, "snare")
            add_hit(kit, b_off, 2.0, 39, 88, "clap")
            continue

        if hint and any(tok in hint for tok in ("four_on_floor", "four_on_the_floor")):
            if not is_bd:
                for kb in (0.0, 1.0, 2.0, 3.0):
                    add_hit(kit, b_off, kb, 36, 106, "kick")
                for ob in (0.5, 1.5, 2.5, 3.5):
                    add_hit(kit, b_off, ob, 46, 78, "open_hat", dur_beats=0.35)
            for cb in (1.0, 3.0):
                add_hit(kit, b_off, cb, 39, 92, "clap")
            continue

        if hint and any(tok in hint for tok in ("double_time", "driving_punk", "punk_kit")):
            if not is_bd:
                for kb in (0.0, 0.5, 1.5, 2.0, 2.5):
                    add_hit(kit, b_off, kb, 36, 108, "kick")
                for step in range(8):
                    add_hit(kit, b_off, step * 0.5, 46 if step % 4 == 0 else 42, 86, "hihat")
                if phase4 == 0:
                    add_hit(kit, b_off, 0.0, 49, 96, "crash", dur_beats=0.5)
            for sb in (1.0, 3.0):
                add_hit(kit, b_off, sb, 38, 112, "snare")
            continue

        if hint and any(tok in hint for tok in ("swing_ride", "brush_kit", "jazz_ride")):
            if not is_bd:
                for rb in (0.0, 1.0, 1.5, 2.0, 3.0, 3.5):
                    add_hit(kit, b_off, rb, 51, 74 if rb in (1.0, 3.0) else 62, "ride")
                add_hit(kit, b_off, 1.0, 44, 62, "hihat")
                add_hit(kit, b_off, 3.0, 44, 64, "hihat")
                add_hit(kit, b_off, 0.0, 36, 64, "kick")
            else:
                add_hit(kit, b_off, 0.0, 51, 58, "ride")
            continue

        if hint and any(tok in hint for tok in ("sparse", "minimal", "half_time")):
            if not is_bd:
                add_hit(kit, b_off, 0.0, 36, 94, "kick")
                if phase4 % 2 == 1:
                    add_hit(kit, b_off, 2.5, 36, 80, "kick")
                for step in range(4):
                    add_hit(kit, b_off, step * 1.0, 42, 62, "hihat")
            add_hit(kit, b_off, 2.0, 38, 92, "snare")
            continue

        if matched_timeline is not None and g not in known_legacy:
            _, tl_hits, _ = matched_timeline
            if not is_bd:
                for beat, w in tl_hits:
                    add_hit(kit, b_off, beat, 36 if w >= 0.90 else 42, int(98 * w), "kick" if w >= 0.90 else "hihat")
            for sb in (rhythm_spec.get("backbeat_beats") or [2.0, 4.0]):
                add_hit(kit, b_off, max(0.0, float(sb) - 1.0), 38, 96, "snare")
            continue

        if g in ("ambient",):
            # Ambient: ultra-sparse organic pulse only if drums explicitly requested
            if not is_bd and phase4 in (0, 2):
                add_hit(kit, b_off, 0.0, 36, 56, "kick")
            continue

        if g == "funk":
            # Authentic pure 1970s Funk: "On the One" kick, tight 16th-note pocket hats, ghost snares!
            if not is_bd:
                kicks = (
                    [0.0, 0.75, 2.25, 2.5]
                    if phase4 in (0, 2)
                    else [0.0, 1.5, 2.25, 2.75]
                )
                for kb in kicks:
                    add_hit(kit, b_off, kb, 36, 110 if kb == 0.0 else 90, "kick")
                # Tight 16th hi-hat pocket with accent on quarter & offbeat 8th + open-hat bark on bar 2/4
                for step in range(16):
                    hb = step * 0.25
                    is_open = (phase4 in (1, 3) and step == 14) or (is_chorus_like and step == 14)
                    hat_vel = 84 if step % 4 == 0 else (68 if step % 2 == 0 else 50)
                    add_hit(kit, b_off, hb, 46 if is_open else 42, hat_vel, "open_hat" if is_open else "hihat", dur_beats=0.22 if is_open else 0.14)
                # Ghost snare pocket on 16th offbeats (classic Clyde Stubblefield / Jabo Starks feel)
                for gb in (0.75, 1.75, 2.25, 3.75):
                    if phase4 % 2 == 0 and gb == 2.25:
                        continue
                    add_hit(kit, b_off, gb, 38, 46, "ghost_snare", dur_beats=0.14)
            for sb in (1.0, 3.0):
                add_hit(kit, b_off, sb, 38, 108, "snare")

        elif g == "g_funk":
            # Authentic 90s West Coast G-Funk groove (54-58% 16th swing, punchy kick/snare/clap
            # pocket, velocity-sculpted 16th hi-hats, tasteful 808 cowbell 56 & crisp rimshot 37).
            has_accent_spec = bool(drum_accents)
            want_cowbell = (
                bool(drum_accents.get("cowbell_808"))
                or bool(drum_accents.get("cowbell"))
                or ("cowbell" in hint)
                or (not has_accent_spec and not hint and sec in ("verse", "chorus", "pre_chorus"))
            )
            want_rimshot = bool(drum_accents.get("rimshot")) or ("rimshot" in hint)
            want_clap = (
                bool(drum_accents.get("clap_layer"))
                if "clap_layer" in drum_accents
                else (energy >= 0.50 or "clap" in hint)
            )
            hat_vel_mode = str(drum_accents.get("hihat_16th_velocity") or "").strip().lower()
            use_16th_hats = (
                hat_vel_mode in ("sculpted", "16th", "active")
                or "16th" in hint
                or "bounce" in hint
            )

            if not is_bd:
                if "clap_16th" in hint or "bounce" in hint:
                    kicks = [0.0, 0.75, 1.5, 2.5] if phase4 in (0, 2) else [0.0, 1.5, 2.25, 2.75]
                elif "rimshot" in hint:
                    kicks = [0.0, 1.75, 2.5] if phase4 in (0, 2) else [0.0, 2.5, 3.25]
                elif "cowbell_pocket" in hint:
                    kicks = [0.0, 1.5, 2.5, 2.75] if phase4 in (0, 2) else [0.0, 0.75, 1.5, 2.5]
                else:
                    kicks = [0.0, 1.5, 2.5] if phase4 in (0, 2) else [0.0, 1.5, 2.5, 3.5]
                for kb in kicks:
                    add_hit(kit, b_off, kb, 36, 108 if kb == 0.0 else 90, "kick")

                if use_16th_hats:
                    # Velocity-sculpted 16th hi-hats with bar-2/4 open-hat funk bark
                    for step in range(16):
                        hb = step * 0.25
                        if hat_vel_mode == "sculpted" and step in (5, 13) and phase4 % 2 == 0:
                            continue
                        is_open = (phase4 in (1, 3) and step == 14) or (is_chorus_like and step == 14)
                        h_vel = 84 if step % 4 == 0 else (68 if step % 2 == 0 else (50 if step % 4 == 3 else 44))
                        add_hit(
                            kit,
                            b_off,
                            hb,
                            46 if is_open else 42,
                            h_vel,
                            "open_hat" if is_open else "hihat",
                            dur_beats=0.22 if is_open else 0.14,
                        )
                else:
                    # Laid-back West Coast 8th hi-hats + subtle ghost 16ths on 0.75/2.75 so swing_16 grooves!
                    for step in range(8):
                        hb = step * 0.5
                        is_open = (phase4 == 3 and step == 7) or (phase4 == 1 and step == 3)
                        add_hit(
                            kit,
                            b_off,
                            hb,
                            46 if is_open else 42,
                            80 if step % 2 == 0 else 62,
                            "open_hat" if is_open else "hihat",
                        )
                    for ghost_b in (0.75, 2.75):
                        add_hit(kit, b_off, ghost_b, 42, 41, "hihat", dur_beats=0.12)

                # Tasteful GM 808 Cowbell (MIDI 56) syncopation (trimmed 54-68 vel — never piercing!)
                if want_cowbell and not is_intro and not is_outro:
                    if "rimshot" in hint:
                        cb_hits = [(0.75, 56), (2.75, 62)] if phase4 % 2 == 0 else [(0.75, 54), (2.25, 60), (3.5, 64)]
                    elif "cowbell_pocket" in hint:
                        cb_hits = [(0.5, 62), (1.5, 58), (2.75, 66)] if phase4 % 2 == 0 else [(0.5, 60), (2.0, 58), (3.25, 68)]
                    else:
                        cb_hits = [(0.75, 60), (1.5, 56), (2.75, 64)] if phase4 % 2 == 0 else [(0.75, 58), (2.5, 56), (3.5, 66)]
                    for cb_b, cb_v in cb_hits:
                        add_hit(kit, b_off, cb_b, 56, cb_v, "cowbell", dur_beats=0.20)

                # Crisp GM Rimshot / Side-Stick (MIDI 37) syncopated pocket (trimmed 54-66 vel)
                if want_rimshot and not is_outro:
                    rim_hits = [(0.75, 56), (2.25, 62)] if phase4 % 2 == 0 else [(1.75, 58), (3.5, 64)]
                    for rb, rv in rim_hits:
                        add_hit(kit, b_off, rb, 37, rv, "rimshot", dur_beats=0.18)

                # Subtle P-Funk tambourine accent on backbeats during high-energy chorus
                if energy >= 0.72 and "tambourine" not in avoid and not want_rimshot:
                    for tb in (1.0, 3.0):
                        add_hit(kit, b_off, tb, 54, 52, "hihat")

            # Snare + optional tight handclap layer on 2 & 4 (or rimshot layer on laid-back cruiser)
            for sb in (1.0, 3.0):
                add_hit(kit, b_off, sb, 38, 98, "snare")
                if not is_bd and want_clap:
                    add_hit(kit, b_off, sb, 39, 78, "clap")
                elif not is_bd and want_rimshot:
                    add_hit(kit, b_off, sb, 37, 64, "rimshot")
            if not is_bd and phase4 == 3:
                # Funky ghost snare pickup into bar 5
                add_hit(kit, b_off, 3.5, 38, 56, "ghost_snare")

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

        elif rock_family:
            # ALL 6 rock genres (rock, classic_rock, grunge, punk_rock, indie_rock, alternative_rock)
            # resolve to authentic live-kit rock skeletons — NEVER falling into pop!
            if not is_bd:
                if g == "punk_rock":
                    kicks = [0.0, 1.5, 2.0, 2.5] if phase4 % 2 == 0 else [0.0, 0.5, 1.5, 2.0, 2.5]
                    hat_pitch = 46 if energy >= 0.70 else 42
                elif g == "grunge":
                    kicks = [0.0, 0.75, 2.0, 2.5] if phase4 % 2 == 0 else [0.0, 0.75, 2.0, 2.75]
                    hat_pitch = 46 if energy >= 0.65 else 42
                elif g == "classic_rock":
                    kicks = [0.0, 1.75, 2.0, 2.5] if phase4 % 2 == 0 else [0.0, 2.0, 2.5, 3.5]
                    hat_pitch = 51 if energy >= 0.72 else 42
                elif g == "indie_rock":
                    kicks = [0.0, 1.0, 2.0, 2.5] if phase4 % 2 == 0 else [0.0, 1.5, 2.0, 2.5]
                    hat_pitch = 42 if energy < 0.80 else 51
                else:  # rock / alternative_rock / custom rock pack
                    kicks = [0.0, 2.0, 2.5] if phase4 % 2 == 0 else [0.0, 0.5, 2.0, 2.5]
                    hat_pitch = 42 if energy < 0.75 else 51
                for kb in kicks:
                    add_hit(kit, b_off, kb, 36, 108 if kb == 0.0 else 98, "kick")
                for step in range(8):
                    add_hit(kit, b_off, step * 0.5, hat_pitch, 82 if step % 2 == 0 else 66, "hihat")
                if phase4 == 0 and energy >= 0.72:
                    add_hit(kit, b_off, 0.0, 49, 96, "crash", dur_beats=0.5)
                if phase4 == 3 and g in ("grunge", "classic_rock", "punk_rock"):
                    add_hit(kit, b_off, 3.5, 45, 86, "tom")
                    add_hit(kit, b_off, 3.75, 43, 90, "tom")
            for sb in (1.0, 3.0):
                add_hit(kit, b_off, sb, 38, 108, "snare")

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

        elif g == "classical":
            # Classical orchestration NEVER falls through to a pop/rock drum kit!
            # Orchestral timpani is routed on a melodic GM 47 channel instead.
            pass

        elif g == "cinematic":
            if not is_bd and "drums" not in avoid:
                add_hit(kit, b_off, 0.0, 36, 92, "kick")
                if phase4 in (1, 3) and "tom" not in avoid and "toms" not in avoid:
                    add_hit(kit, b_off, 2.5, 41, 78, "tom")  # Low floor tom pulse
                    add_hit(kit, b_off, 3.5, 43, 82, "tom")

        elif spec is not None and g not in known_legacy:
            # Declarative GenrePack v1 fallback for any custom drop-in YAML pack!
            if not is_bd:
                if drum_timelines:
                    for tl_idx, (tl_name, tl_hits, _) in enumerate(drum_timelines):
                        tl_low = _norm_hint(tl_name)
                        for beat, w in tl_hits:
                            if "shaker" in tl_low:
                                add_hit(kit, b_off, beat, 70, int(74 * w), "shaker", dur_beats=0.15)
                            elif "hat" in tl_low or "bell" in tl_low:
                                add_hit(kit, b_off, beat, 42 if "hat" in tl_low else 51, int(76 * w), "hihat")
                            elif "snare" in tl_low:
                                add_hit(kit, b_off, beat, 38, int(100 * w), "snare")
                            else:
                                p = 36 if (tl_idx == 0 and w >= 0.85) else (38 if w >= 0.85 else 42)
                                lmb = "kick" if p == 36 else ("snare" if p == 38 else "hihat")
                                add_hit(kit, b_off, beat, p, int(100 * w), lmb)
                else:
                    kicks = [0.0, round(max_b * 0.5, 2)] if phase4 % 2 == 0 else [0.0, round(max_b * 0.375, 2), round(max_b * 0.625, 2)]
                    for kb in kicks:
                        add_hit(kit, b_off, kb, 36, 102 if kb == 0.0 else 86, "kick")
                    hat_steps = 16 if "16" in hihat_density else (4 if "sparse" in hihat_density else 8)
                    for s_i in range(hat_steps):
                        hb = round(s_i * (max_b / float(hat_steps)), 4)
                        add_hit(kit, b_off, hb, 42, 72 if s_i % 2 == 0 else 56, "hihat")
                if hihat_rolls and phase4 == 3 and max_b >= 4.0:
                    for rt in (3.25, 3.5, 3.667, 3.833):
                        add_hit(kit, b_off, rt, 42, 64, "hihat", dur_beats=0.12)
            raw_backbeats = rhythm_spec.get("backbeat_beats") or ([3.0] if half_time_snare else [2.0, 4.0])
            for bb in raw_backbeats:
                sb = max(0.0, float(bb) - 1.0)
                if sb < max_b:
                    add_hit(kit, b_off, sb, 38, 98, "snare")

        else:  # pop / default
            if not is_bd:
                for kb in ([0.0, 2.0, 2.5] if phase4 % 2 == 0 else [0.0, 1.5, 2.0]):
                    add_hit(kit, b_off, kb, 36, 100, "kick")
                for step in range(8):
                    add_hit(kit, b_off, step * 0.5, 42, 70 if step % 2 == 0 else 54, "hihat")
            for sb in (1.0, 3.0):
                add_hit(kit, b_off, sb, 38, 96, "snare")

    # Density & tension modulation across rhythmic kit tracks (measurable hit-count delta!)
    if g not in ("ambient", "cinematic", "classical", "ethiopian_traditional") and kit:
        if density < 0.42:
            # Thin busy offbeat hihats/ghost notes while keeping anchor kicks & backbeats
            thinned_kit: List[PhraseNote] = []
            for n in kit:
                if n.pitch in (42, 46, 70) and abs(n.beat_in_bar - round(n.beat_in_bar)) > 0.08:
                    continue
                if n.pitch == 38 and n.velocity < 62:
                    continue
                thinned_kit.append(n)
            if thinned_kit:
                kit = thinned_kit
        elif density > 0.78:
            # High density adds tasteful 16th/offbeat hat or ride pulse (respecting avoid_drums!)
            for b_off in range(bars):
                abs_bar = section_start_bar + b_off
                if abs_bar in bd_set:
                    continue
                bar_t = (
                    max(0.0, min(1.0, float(bar_tensions[min(b_off, len(bar_tensions) - 1)])))
                    if bar_tensions
                    else energy
                )
                if bar_t >= 0.45 and max_b >= 3.5:
                    for extra_b in (0.75, 1.75, 2.75, 3.75):
                        if g in ("ethio_jazz", "jazz"):
                            add_hit(kit, b_off, extra_b, 51, 52, "ride", dur_beats=0.18)
                        else:
                            add_hit(kit, b_off, extra_b, 42, 54, "hihat", dur_beats=0.14)

    # Section-aware drum texture shaping + bar-end transition fills across all rhythmic genres
    if g not in ("ambient", "cinematic", "classical", "ethiopian_traditional") and kit:
        is_dark_trap = g == "dark_trap" or (hint and "half_time_snare" in hint)
        solo_half = max(1, bars // 2)
        shaped_kit: List[PhraseNote] = []
        for n in kit:
            b_rel = n.bar_1based - section_start_bar
            if is_intro:
                # Stripped intro: hold snare back on opening bar & thin 16th/offbeat hats
                if b_rel == 0 and n.pitch in (38, 39) and not is_dark_trap:
                    continue
                if n.pitch in (42, 46) and abs((n.beat_in_bar * 4.0) % 2.0) > 0.05:
                    continue
                n.velocity = max(28, int(n.velocity * (0.82 + 0.14 * (b_rel / float(max(1, bars - 1))))))
                shaped_kit.append(n)
            elif is_bridge_like:
                # Half-time / stripped bridge texture: replace dense closed hats with spacious ride/quarter pulse
                if n.pitch == 42:
                    if abs(n.beat_in_bar - round(n.beat_in_bar)) > 0.08:
                        continue
                    if "ride" not in avoid and g not in ("trap", "dark_trap", "drill", "amapiano"):
                        n.pitch = 51
                elif n.pitch == 38 and not is_dark_trap and abs(n.beat_in_bar - 1.0) < 0.08:
                    # Shift to rimshot / half-time breath on beat 2
                    n.pitch = 37
                    n.velocity = max(36, int(n.velocity * 0.78))
                shaped_kit.append(n)
            elif is_solo and bars >= 2:
                if b_rel < solo_half:
                    # Spotlight Breakdown First Half: drop busy snares, claps, crashes, toms,
                    # cowbells, and dense hats -> keep ONLY minimal tight Kick + sparse quarter closed-hat!
                    if n.pitch == 36:
                        if abs(n.beat_in_bar) < 0.08 or abs(n.beat_in_bar - 2.0) < 0.08 or abs(n.beat_in_bar - 2.5) < 0.08:
                            n.velocity = max(48, int(n.velocity * 0.84))
                            shaped_kit.append(n)
                    elif n.pitch in (42, 51, 70):
                        # Thin to sparse quarter-note closed-hat pocket
                        if abs(n.beat_in_bar - round(n.beat_in_bar)) < 0.08:
                            n.pitch = 42 if n.pitch != 70 else 70
                            n.velocity = max(34, int(n.velocity * 0.72))
                            shaped_kit.append(n)
                    # All snares (38), claps (39), crashes (49), toms, open hats (46), cowbell (56) dropped!
                else:
                    # Spotlight Climax Second Half: full drum pocket slams back in with rising energy!
                    second_span = max(1, bars - solo_half - 1)
                    ramp = 0.96 + 0.16 * ((b_rel - solo_half) / float(second_span))
                    if n.pitch == 42 and "ride" not in avoid and g not in ("dark_trap", "trap", "amapiano", "g_funk"):
                        n.pitch = 51
                    reentry_tick = section_start_tick + solo_half * bar_ticks
                    if b_rel == solo_half and n.start_tick < reentry_tick:
                        n.start_tick = reentry_tick
                    n.velocity = max(32, min(124, int(n.velocity * ramp)))
                    shaped_kit.append(n)
            elif is_outro:
                taper = max(0.62, 1.0 - 0.34 * (b_rel / float(max(1, bars - 1))))
                if b_rel >= max(1, bars - 2) and n.pitch in (42, 46) and abs(n.beat_in_bar - round(n.beat_in_bar)) > 0.08:
                    continue
                n.velocity = max(24, int(n.velocity * taper))
                shaped_kit.append(n)
            else:
                # Verse / Pre-Chorus / Chorus texture refinement
                if is_chorus_like and n.pitch == 42 and "open_hihat" not in avoid and "hihat" not in avoid:
                    if g not in ("dark_trap", "trap", "amapiano", "funk", "g_funk") and abs((n.beat_in_bar % 1.0) - 0.5) < 0.08:
                        # Open-hat shimmer on chorus offbeats (brighter than tight Verse closed hat!)
                        n.pitch = 46 if not rock_family else 51
                shaped_kit.append(n)
        kit = shaped_kit

        # Spotlight Solo first-half minimal pocket: guarantee tight Kick on beat 1 + sparse rimshot
        # on beat 3 (and quarter closed hat if stripped) so groove stays alive under the soloist!
        if is_solo and bars >= 2:
            if kebero:
                kebero = [
                    kn for kn in kebero
                    if (kn.bar_1based - section_start_bar) >= solo_half or abs(kn.beat_in_bar) < 0.08
                ]
            for b_off in range(solo_half):
                if (section_start_bar + b_off) in bd_set:
                    continue
                bar_num = section_start_bar + b_off
                has_bar_kick = any(n.bar_1based == bar_num and n.pitch == 36 for n in kit)
                if not has_bar_kick:
                    add_hit(kit, b_off, 0.0, 36, 82, "kick")
                has_bar_hat = any(n.bar_1based == bar_num and n.pitch in (42, 70) for n in kit)
                if not has_bar_hat:
                    add_hit(kit, b_off, 0.0, 42, 54, "hihat")
                    if max_b >= 2.5:
                        add_hit(kit, b_off, 2.0, 42, 50, "hihat")
                # Crisp sparse rimshot pocket (MIDI 37) on beat 2.0 (or beat 1.0 in 3/4)
                if not is_dark_trap and max_b >= 2.5:
                    add_hit(kit, b_off, 2.0, 37, 62, "rimshot", dur_beats=0.18)

        # Bar-1 Chorus / Final-Chorus crash cymbal lift; for Solo, drop bar-1 crash and slam crash at half_bar!
        if is_chorus_like and "crash" not in avoid and not is_dark_trap:
            add_hit(kit, 0, 0.0, 49, 102, "crash", dur_beats=0.8)
            if kit and kit[-1].pitch == 49 and kit[-1].start_tick < section_start_tick:
                kit[-1].start_tick = section_start_tick
            if occ >= 2 and bars >= 8:
                add_hit(kit, 4, 0.0, 49, 108, "crash", dur_beats=0.8)
                b4_start = section_start_tick + 4 * bar_ticks
                if kit and kit[-1].pitch == 49 and kit[-1].start_tick < b4_start:
                    kit[-1].start_tick = b4_start
        elif is_solo and bars >= 2 and solo_half < bars and "crash" not in avoid and not is_dark_trap:
            b_reentry_start = section_start_tick + solo_half * bar_ticks
            add_hit(kit, solo_half, 0.0, 49, 104, "crash", dur_beats=0.8)
            if kit and kit[-1].pitch == 49 and kit[-1].start_tick < b_reentry_start:
                kit[-1].start_tick = b_reentry_start
        elif is_outro and "crash" not in avoid and not is_dark_trap:
            add_hit(kit, 0, 0.0, 49, 82, "crash", dur_beats=0.9)

        # Verse 2+ subtle pocket ghost accent for forward evolution
        if sec == "verse" and occ >= 1 and not is_dark_trap and max_b >= 3.5:
            for b_off in range(bars):
                if (section_start_bar + b_off) in bd_set:
                    continue
                if b_off % 2 == 1:
                    if rock_family:
                        add_hit(kit, b_off, 1.5, 36, 94, "kick")
                    else:
                        add_hit(kit, b_off, 3.5, 38, 52, "ghost_snare", dur_beats=0.14)

        # Pre-Chorus / Buildup ascending snare/tom build on final bar
        if is_pre and bars >= 2 and max_b >= 3.5:
            last_b = bars - 1
            if (section_start_bar + last_b) not in bd_set:
                build_beats = (2.0, 2.25, 2.5, 2.75, 3.0, 3.25, 3.5, 3.75)
                for idx_b, bb in enumerate(build_beats):
                    p_fill = (48 if idx_b < 3 else (45 if idx_b < 6 else 43)) if is_dark_trap else (38 if idx_b % 2 == 0 else 45)
                    add_hit(kit, last_b, bb, p_fill, 68 + idx_b * 6, "tom" if p_fill != 38 else "snare", dur_beats=0.18)

        # Bar-end transition drum fill on every section boundary (except Outro)
        elif not is_outro and bars >= 2 and max_b >= 3.5 and (section_start_bar + bars - 1) not in bd_set:
            last_b = bars - 1
            if is_dark_trap:
                # Keep dark_trap snare strictly on beat 2.0: use tom pickup only!
                for idx_f, (fb, fp) in enumerate(((3.25, 48), (3.5, 45), (3.75, 43))):
                    add_hit(kit, last_b, fb, fp, 78 + idx_f * 8, "tom", dur_beats=0.18)
            elif is_solo:
                # Intense climactic Solo -> Final Chorus drum fill!
                solo_fill = (
                    (2.5, 38),
                    (2.75, 38),
                    (3.0, 48),
                    (3.25, 45),
                    (3.5, 43),
                    (3.75, 38),
                )
                for idx_f, (fb, fp) in enumerate(solo_fill):
                    add_hit(
                        kit,
                        last_b,
                        fb,
                        fp,
                        82 + idx_f * 6,
                        "snare" if fp == 38 else "tom",
                        dur_beats=0.18,
                    )
            else:
                fill_seq = (
                    ((3.0, 48), (3.25, 45), (3.5, 43), (3.75, 38))
                    if is_chorus_like
                    else ((3.25, 38), (3.5, 45), (3.75, 43))
                )
                for idx_f, (fb, fp) in enumerate(fill_seq):
                    add_hit(
                        kit,
                        last_b,
                        fb,
                        fp,
                        76 + idx_f * 7,
                        "snare" if fp == 38 else "tom",
                        dur_beats=0.20,
                    )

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
    pattern_hint: Optional[str] = None,
    runtime_spec: Optional[Dict[str, Any]] = None,
    section_type: str = "verse",
    section_occurrence: int = 0,
    is_duet_mode: bool = False,
    bar_tensions: Optional[Sequence[float]] = None,
) -> List[PhraseNote]:
    """Compose a section-aware, 4-bar-evolving bassline locked strictly to ``MasterGrooveClock``.

    Honors ``GenrePack v1`` Tier-2 specs (``bass_kick_mode``, timelines, rock subgenres,
    Amapiano log-drum interweave, Dark Trap sub lock, pure Funk slap bass), ``pattern_hint``
    tokens, section-distinct groove textures, and bar-end turnaround pickups.
    """
    _ = is_duet_mode
    g = normalize_genre(genre)
    sec = str(section_type or "verse").strip().lower()
    occ = max(0, int(section_occurrence))
    spec = _resolve_pack_spec(genre, runtime_spec)
    hint = _norm_hint(pattern_hint)
    tpb = clock.ticks_per_beat
    bar_ticks = clock.ticks_per_bar
    max_b = clock.beats_per_bar
    bd_set = set(breakdown_bars)
    drop_set = set(drop_bars)
    sec_vel_delta = {
        "intro": -10,
        "verse": 0 if occ == 0 else 4,
        "pre_chorus": 4,
        "buildup": 6,
        "chorus": 9 + (4 if occ >= 2 else 0),
        "drop": 10,
        "bridge": -6,
        "breakdown": -10,
        "solo": 7,
        "outro": -10,
    }.get(sec, 0)
    base_vel = max(56, min(116, int(92 * (0.74 + 0.28 * max(0.3, energy))) + sec_vel_delta))
    notes: List[PhraseNote] = []

    roles_spec = (spec.get("roles") or {}) if spec else {}
    bass_kick_mode = str(roles_spec.get("bass_kick_mode") or "").strip().lower()
    rock_family = _is_rock_family(g, spec)

    bass_timelines: List[Tuple[str, List[Tuple[float, float]], bool]] = []
    if spec is not None:
        try:
            from .genre_pack_adapter import extract_role_timelines

            bass_timelines = extract_role_timelines(spec, "bass", beats_per_bar=max_b)
        except Exception:
            bass_timelines = []

    known_legacy = frozenset(
        {
            "funk",
            "g_funk",
            "boom_bap",
            "lofi",
            "rnb",
            "neo_soul",
            "ethio_jazz",
            "jazz",
            "trap_soul",
            "trap",
            "drill",
            "house",
            "ambient",
            "cinematic",
            "classical",
            "pop",
            "ethiopian_traditional",
            "eskista",
        }
    )

    is_orchestral_genre = g in ("cinematic", "classical", "orchestral", "film_score")

    for b_off in range(bars):
        abs_bar = section_start_bar + b_off
        phase4 = b_off % 4
        b_start = section_start_tick + b_off * bar_ticks
        bar_t = (
            max(0.0, min(1.0, float(bar_tensions[min(b_off, len(bar_tensions) - 1)])))
            if bar_tensions
            else energy
        )
        t_vel_delta = int(round((bar_t - 0.5) * (28 if is_orchestral_genre else 20))) if bar_tensions else 0

        root_pc, third_iv, fifth_iv = bar_roots_and_thirds[min(b_off, len(bar_roots_and_thirds) - 1)]
        next_pc = bar_roots_and_thirds[min(b_off + 1, len(bar_roots_and_thirds) - 1)][0]

        min_midi = 40 if g in ("ethio_jazz", "jazz", "ethiopian_traditional", "eskista", "tezeta_6_8") else 28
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
                PhraseNote(root_midi, st, int(min(2.0, max_b - 0.15) * tpb), int(base_vel * 0.72), channel, abs_bar, 0.0, True, True, True)
            )
            continue

        # Spotlight Breakdown-to-Climax Solo (ALL genres!): mute Bass during the first half
        # so the spotlight soloist + stripped drum pocket own the stage before Bass slams back in!
        solo_half = max(1, bars // 2)
        if sec in ("solo", "variation") and bars >= 2 and b_off < solo_half:
            continue

        boost = 10 if abs_bar in drop_set else 0
        flat7_midi = min(60, root_midi + 10)

        # Explicit G-Funk pocket bass pattern hints (checked BEFORE generic walking/bouncy hints!)
        if hint and any(tok in hint for tok in ("bouncy_moog", "moog_funk_bass")):
            # Chronic / Dogg Pound On-the-One Moog pocket: 3-4 anchored notes/bar, rests on 2 & 4,
            # <= 1 octave pop per 2 bars, and bass slides restricted strictly to bar-4 turnarounds!
            if phase4 == 0:
                cells = [
                    (0.0, 0.72, root_midi, 8, 0),
                    (1.5, 0.45, fifth_midi, -4, 0),
                    (2.5, 0.70, flat7_midi, -2, 0),
                ]
            elif phase4 == 1:
                cells = [
                    (0.0, 0.68, root_midi, 8, 0),
                    (1.5, 0.45, fifth_midi, -4, 0),
                    (2.5, 0.50, oct_midi, 0, 0),
                    (3.5, 0.40, approach, -2, 0),
                ]
            elif phase4 == 2:
                cells = [
                    (0.0, 0.75, root_midi, 8, 0),
                    (1.5, 0.48, third_midi, -4, 0),
                    (2.75, 0.62, fifth_midi, -2, 0),
                ]
            else:
                cells = [
                    (0.0, 0.68, root_midi, 8, 0),
                    (1.5, 0.45, fifth_midi, -4, 0),
                    (2.5, 0.45, flat7_midi, -2, 0),
                    (3.5, 0.42, max(min_midi, next_root - 1), 2, -2),
                ]

        elif hint and any(tok in hint for tok in ("rubbery_octave", "octave_bass")):
            # P-Funk Synth Bounce: slimmed 3-4 anchored notes/bar (<= 1 octave pop per 2 bars,
            # clean rests on beats 2 & 4, bar-4 turnaround slide only!)
            if phase4 == 0:
                cells = [
                    (0.0, 0.50, root_midi, 8, 0),
                    (0.75, 0.36, oct_midi, 2, 0),
                    (1.5, 0.42, fifth_midi, -4, 0),
                    (2.5, 0.55, flat7_midi, -2, 0),
                ]
            elif phase4 == 1:
                cells = [
                    (0.0, 0.55, root_midi, 8, 0),
                    (1.5, 0.42, third_midi, -2, 0),
                    (2.5, 0.55, fifth_midi, -2, 0),
                    (3.5, 0.38, approach, 0, 0),
                ]
            elif phase4 == 2:
                cells = [
                    (0.0, 0.50, root_midi, 8, 0),
                    (0.75, 0.36, oct_midi, 2, 0),
                    (1.5, 0.40, fifth_midi, -4, 0),
                    (2.5, 0.55, third_midi, -2, 0),
                ]
            else:
                cells = [
                    (0.0, 0.50, root_midi, 8, 0),
                    (1.5, 0.42, fifth_midi, -2, 0),
                    (2.5, 0.45, flat7_midi, 0, 0),
                    (3.5, 0.42, approach, 4, -2),
                ]

        elif hint and "walking_moog" in hint:
            # Smooth Whistle Cruiser: laid-back pocketed walking Moog bass (3-4 notes/bar, bar-4 slide only)
            if phase4 == 0:
                cells = [
                    (0.0, 0.90, root_midi, 4, 0),
                    (1.5, 0.65, third_midi, -4, 0),
                    (2.5, 0.85, fifth_midi, -2, 0),
                ]
            elif phase4 == 1:
                cells = [
                    (0.0, 0.92, root_midi, 4, 0),
                    (1.5, 0.65, fifth_midi, -4, 0),
                    (2.5, 0.70, flat7_midi, -2, 0),
                    (3.5, 0.40, approach, 0, 0),
                ]
            elif phase4 == 2:
                cells = [
                    (0.0, 1.15, root_midi, 4, 0),
                    (1.5, 0.65, third_midi, -4, 0),
                    (2.5, 0.80, fifth_midi, -2, 0),
                ]
            else:
                cells = [
                    (0.0, 0.90, root_midi, 4, 0),
                    (1.5, 0.65, fifth_midi, -4, 0),
                    (2.5, 0.60, flat7_midi, -2, 0),
                    (3.5, 0.45, approach, 2, -2),
                ]

        # Explicit pattern_hint & GenrePack bass_kick_mode / timeline routing
        elif (hint and any(tok in hint for tok in ("log_drum", "interweave", "amapiano"))) or (
            g == "amapiano" or bass_kick_mode == "interweave"
        ):
            # Amapiano log-drum interweave: syncopated offbeats weaving BETWEEN 4-on-floor kicks!
            tl_hits = bass_timelines[0][1] if bass_timelines else [
                (0.5, 0.78), (1.25, 0.78), (1.75, 1.0), (2.5, 0.78), (3.0, 0.78), (3.25, 0.78)
            ]
            pitch_cycle = [root_midi, fifth_midi, oct_midi, root_midi, fifth_midi, approach if phase4 == 3 else third_midi]
            cells = []
            for h_i, (h_beat, w) in enumerate(tl_hits):
                if h_beat >= max_b - 0.05:
                    continue
                # Add subtle bar-to-bar variation on bars 1 & 3
                if phase4 in (1, 3) and h_i == len(tl_hits) - 1 and h_beat + 0.25 < max_b:
                    cells.append((h_beat, 0.22, pitch_cycle[h_i % len(pitch_cycle)], int((w - 0.8) * 18), 0))
                    cells.append((round(h_beat + 0.25, 4), 0.25, approach, 2, 0))
                else:
                    cells.append((h_beat, 0.30, pitch_cycle[(h_i + phase4) % len(pitch_cycle)], int((w - 0.8) * 18), 0))

        elif hint and any(tok in hint for tok in ("walking", "walking_quarter")) or (
            bass_kick_mode == "walking" and g not in known_legacy
        ):
            if phase4 in (0, 2):
                cells = [(0.0, 0.92, root_midi, -4, 0), (1.0, 0.88, fifth_midi, -10, 0), (2.0, 0.92, third_midi, -8, 0), (3.0, 0.88, fifth_midi, -10, 0)]
            else:
                cells = [(0.0, 0.92, root_midi, -4, 0), (1.0, 0.88, third_midi, -10, 0), (2.0, 0.92, fifth_midi, -8, 0), (3.0, 0.88, approach, -6, 0)]

        elif hint and any(tok in hint for tok in ("gliding", "slide", "808_slide")):
            cells = [
                (0.0, 1.40, root_midi, 4, 0),
                (1.75, 0.50, fifth_midi, -4, 0),
                (2.5, 0.80, oct_midi, 0, -2),
                (3.5, 0.45, approach, -2, -2),
            ]

        elif hint and any(tok in hint for tok in ("pedal", "drone", "sustained", "clean_sustained")) or (
            bass_kick_mode == "drone" and g not in known_legacy
        ):
            cells = [(0.0, max(0.75, max_b - 0.15), root_midi, -4, 0)]

        elif hint and any(tok in hint for tok in ("picked_root_eighth", "eighth_drive", "driving_eighth", "punk_bass")):
            # Steady driving 8th-note picked rock/punk bassline
            step_pitches = (
                [root_midi, root_midi, root_midi, fifth_midi, root_midi, root_midi, fifth_midi, approach if phase4 == 3 else root_midi]
                if phase4 % 2 == 0
                else [root_midi, fifth_midi, root_midi, fifth_midi, root_midi, third_midi, fifth_midi, approach]
            )
            cells = [(i * 0.5, 0.42, step_pitches[i], 4 if i % 2 == 0 else -4, 0) for i in range(8) if i * 0.5 < max_b]

        elif (
            (is_orchestral_genre and hint and any(tok in hint for tok in ("ostinato", "driving", "spiccato", "cello", "motor", "staccato")))
            or (
                hint
                and any(tok in hint for tok in ("ostinato", "hypnotic"))
                and g not in ("tezeta_6_8", "ethio_jazz", "ethiopian_traditional", "eskista")
            )
        ):
            # 100% diatonic driving 8th-note / 16th-note orchestral cello/string ostinato
            # Uses strictly diatonic chord tones (root, third, fifth, oct) — ZERO chromatic Tezeta notes!
            if density < 0.35 and bar_t < 0.45:
                # Sparse low-density orchestral exposition pulse
                step_beats = [0.0, 1.0, 2.0, 3.0] if max_b >= 3.5 else [0.0, round(max_b * 0.5, 2)]
                ost_pitches = [root_midi, fifth_midi, third_midi, fifth_midi]
                cells = [
                    (sb, 0.85, ost_pitches[i % len(ost_pitches)], 2 if i == 0 else -4, 0)
                    for i, sb in enumerate(step_beats)
                    if sb < max_b - 1e-4
                ]
            else:
                n_eighths = max(4, int(round(max_b * 2)))
                if phase4 == 0:
                    p_seq = [root_midi, root_midi, fifth_midi, root_midi, third_midi, fifth_midi, root_midi, fifth_midi]
                elif phase4 == 1:
                    p_seq = [root_midi, fifth_midi, root_midi, third_midi, fifth_midi, root_midi, oct_midi, fifth_midi]
                elif phase4 == 2:
                    p_seq = [root_midi, root_midi, third_midi, fifth_midi, root_midi, fifth_midi, third_midi, fifth_midi]
                else:
                    p_seq = [root_midi, fifth_midi, oct_midi, fifth_midi, third_midi, fifth_midi, oct_midi, fifth_midi]

                cells = []
                use_16th_drive = (bar_t >= 0.72 or density >= 0.82 or sec in ("chorus", "drop")) and max_b >= 3.0
                for i in range(n_eighths):
                    sb = i * 0.5
                    if sb >= max_b - 1e-4:
                        break
                    p_main = p_seq[i % len(p_seq)]
                    v_acc = 8 if i == 0 else (4 if i % 2 == 0 else -3)
                    if use_16th_drive and i >= n_eighths // 2:
                        # Driving 16th-note spiccato cello climax motor on second half of bar
                        p_sub = fifth_midi if p_main == root_midi else root_midi
                        cells.append((sb, 0.22, p_main, v_acc + 3, 0))
                        if sb + 0.25 < max_b - 1e-4:
                            cells.append((sb + 0.25, 0.22, p_sub, v_acc - 2, 0))
                    else:
                        cells.append((sb, 0.42, p_main, v_acc, 0))

        elif hint and any(tok in hint for tok in ("ostinato", "hypnotic")) or g == "tezeta_6_8":
            if max_b <= 3.25:
                # 6/8 compound ostinato (3.0 quarter-note beats per bar)
                cells = [
                    (0.0, 0.70, root_midi, 4, 0),
                    (1.25, 0.45, fifth_midi, -4, 0),
                    (1.5, 0.65, root_midi, 2, 0),
                    (2.25, 0.55, third_midi if phase4 % 2 == 0 else fifth_midi, -4, 0),
                ]
            else:
                cells = [
                    (0.0, 0.85, root_midi, 4, 0),
                    (1.5, 0.55, fifth_midi, -4, 0),
                    (2.0, 0.80, root_midi, 0, 0),
                    (3.0, 0.70, third_midi if phase4 < 3 else fifth_midi, -4, 0),
                ]

        elif hint and any(tok in hint for tok in ("staccato", "pumping", "bouncy", "syncopated")):
            cells = [
                (0.0, 0.40, root_midi, 6, 0),
                (0.75, 0.35, oct_midi, -4, 0),
                (1.5, 0.40, fifth_midi, -2, 0),
                (2.5, 0.40, root_midi, 2, 0),
                (3.5, 0.35, approach if phase4 == 3 else fifth_midi, -4, 0),
            ]

        elif hint and any(tok in hint for tok in ("half_time", "sub_bounce")) or g == "dark_trap":
            # Dark Trap locked half-time 808 sub
            if phase4 in (0, 2):
                cells = [(0.0, 1.65, root_midi, 6, 0), (1.75, 0.60, root_midi, -2, 0), (2.5, 1.25, root_midi if phase4 == 0 else fifth_midi, 0, 0)]
            elif phase4 == 1:
                cells = [(0.0, 1.45, root_midi, 6, 0), (0.75, 0.50, root_midi, -4, 0), (2.75, 1.05, fifth_midi, 0, 0)]
            else:
                cells = [(0.0, 1.45, root_midi, 6, 0), (1.75, 0.55, oct_midi, -2, -2), (2.5, 0.85, max(min_midi, root_midi + 1), 2, 0), (3.5, 0.45, approach, -4, 0)]

        # 4-bar evolving rhythmic & melodic templates (beats are on canonical grid -> MasterGrooveClock swings uniformly!)
        elif g == "funk":
            # Larry Graham / Bootsy Collins pure Funk slap-and-pop locked "On the One"
            flat7_midi = min(60, root_midi + 10)
            if phase4 == 0:
                cells = [
                    (0.0, 0.35, root_midi, 10, 0),
                    (0.75, 0.25, oct_midi, 2, 0),
                    (1.5, 0.32, fifth_midi, -2, 0),
                    (2.25, 0.28, root_midi, 4, 0),
                    (2.5, 0.32, flat7_midi, 0, 0),
                    (3.25, 0.25, oct_midi, 2, 0),
                    (3.75, 0.22, root_midi, -4, 0),
                ]
            elif phase4 == 1:
                cells = [
                    (0.0, 0.35, root_midi, 10, 0),
                    (0.75, 0.25, root_midi, -4, 0),
                    (1.5, 0.30, third_midi, 0, 0),
                    (2.0, 0.28, fifth_midi, -2, 0),
                    (2.75, 0.25, oct_midi, 4, 0),
                    (3.5, 0.30, approach, 0, -1),
                ]
            elif phase4 == 2:
                cells = [
                    (0.0, 0.38, root_midi, 10, 0),
                    (0.5, 0.22, oct_midi, 0, 0),
                    (1.25, 0.25, root_midi, -4, 0),
                    (1.5, 0.32, fifth_midi, 0, 0),
                    (2.5, 0.32, flat7_midi, 2, 0),
                    (3.0, 0.28, oct_midi, 4, 0),
                    (3.5, 0.28, fifth_midi, -2, 0),
                ]
            else:
                cells = [
                    (0.0, 0.35, root_midi, 10, 0),
                    (0.75, 0.25, oct_midi, 2, 0),
                    (1.5, 0.30, fifth_midi, -2, 0),
                    (2.25, 0.25, flat7_midi, 0, 0),
                    (2.75, 0.25, oct_midi, 4, 0),
                    (3.25, 0.25, max(min_midi, next_root - 2), 0, 0),
                    (3.5, 0.35, approach, 4, -2),
                ]

        elif g == "g_funk":
            # Parliament / Funkadelic "On The One" Moog pocket: 3-4 anchored notes/bar,
            # <= 1 octave pop per 2 bars, rests on beats 2 & 4, and bar-4 turnaround slide only!
            flat7_midi = min(60, root_midi + 10)
            if phase4 == 0:
                cells = [
                    (0.0, 0.72, root_midi, 8, 0),
                    (1.5, 0.45, fifth_midi, -4, 0),
                    (2.5, 0.72, flat7_midi, -2, 0),
                ]
            elif phase4 == 1:
                cells = [
                    (0.0, 0.68, root_midi, 8, 0),
                    (1.5, 0.45, fifth_midi, -4, 0),
                    (2.5, 0.52, oct_midi, 0, 0),
                    (3.5, 0.42, approach, -2, 0),
                ]
            elif phase4 == 2:
                cells = [
                    (0.0, 0.75, root_midi, 8, 0),
                    (1.5, 0.48, third_midi, -4, 0),
                    (2.75, 0.62, fifth_midi, -2, 0),
                ]
            else:  # Bar 4 Funkadelic turnaround pickup into next phrase's "One"
                cells = [
                    (0.0, 0.68, root_midi, 8, 0),
                    (1.5, 0.45, fifth_midi, -4, 0),
                    (2.5, 0.48, flat7_midi, -2, 0),
                    (3.5, 0.45, max(min_midi, next_root - 1), 2, -2),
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

        elif g == "ambient":
            cells = [(0.0, max_b - 0.15, root_midi, -8, 0)]

        elif g in ("cinematic", "classical"):
            # Authentic diatonic orchestral cello/contrabass writing (NEVER falls through to pop bass!)
            if sec in ("intro", "outro") or (bar_t < 0.42 and density < 0.50):
                # Noble sustained pedal / half-note foundation
                cells = [(0.0, max(0.85, max_b - 0.15), root_midi, -6, 0)]
                if max_b >= 3.5 and phase4 in (1, 3):
                    cells = [
                        (0.0, 1.85, root_midi, -4, 0),
                        (2.0, 1.80, fifth_midi, -6, 0),
                    ]
            elif bar_t >= 0.70 or density >= 0.75 or sec in ("chorus", "drop", "buildup", "pre_chorus"):
                # Driving 8th-note diatonic orchestral bass/cello pulse
                n_eighths = max(4, int(round(max_b * 2)))
                p_seq = (
                    [root_midi, root_midi, fifth_midi, root_midi, third_midi, fifth_midi, root_midi, fifth_midi]
                    if phase4 % 2 == 0
                    else [root_midi, fifth_midi, third_midi, fifth_midi, oct_midi, fifth_midi, third_midi, fifth_midi]
                )
                cells = [
                    (i * 0.5, 0.42, p_seq[i % len(p_seq)], 6 if i == 0 else (2 if i % 2 == 0 else -4), 0)
                    for i in range(n_eighths)
                    if i * 0.5 < max_b - 1e-4
                ]
            else:
                # Active classical/cinematic quarter-note diatonic bass foundation
                q_seq = (
                    [root_midi, fifth_midi, third_midi, fifth_midi]
                    if phase4 % 2 == 0
                    else [root_midi, third_midi, fifth_midi, oct_midi]
                )
                cells = [
                    (float(i), 0.88, q_seq[i % len(q_seq)], 4 if i == 0 else -4, 0)
                    for i in range(int(max_b))
                    if float(i) < max_b - 1e-4
                ]

        elif rock_family:
            # Authentic driving rock bass for ALL 6 rock genres (NEVER pop fallback!)
            if g == "punk_rock":
                pitches = [root_midi, root_midi, root_midi, root_midi, fifth_midi, fifth_midi, root_midi, approach if phase4 == 3 else root_midi]
                cells = [(i * 0.5, 0.42, pitches[i], 6 if i % 2 == 0 else 0, 0) for i in range(8)]
            elif g == "grunge":
                cells = [
                    (0.0, 0.65, root_midi, 6, 0),
                    (0.75, 0.45, root_midi, 0, 0),
                    (1.5, 0.45, fifth_midi, -2, 0),
                    (2.0, 0.65, root_midi, 4, 0),
                    (2.5, 0.55, root_midi + 10 if phase4 % 2 == 1 else fifth_midi, -2, 0),
                    (3.5, 0.45, approach if phase4 == 3 else fifth_midi, 0, 0),
                ]
            else:  # classic_rock / indie_rock / alternative_rock / rock
                pitches = (
                    [root_midi, root_midi, fifth_midi, root_midi, root_midi, fifth_midi, root_midi, approach if phase4 == 3 else fifth_midi]
                    if phase4 % 2 == 0
                    else [root_midi, fifth_midi, root_midi, fifth_midi, root_midi, third_midi, fifth_midi, approach]
                )
                cells = [(i * 0.5, 0.44, pitches[i], 4 if i % 2 == 0 else -4, 0) for i in range(8)]

        elif bass_timelines and g not in known_legacy:
            tl_hits = bass_timelines[0][1]
            pitch_cycle = [root_midi, fifth_midi, root_midi, third_midi, oct_midi, approach]
            cells = [
                (beat, 0.45, pitch_cycle[(i + phase4) % len(pitch_cycle)], int((w - 0.8) * 16), 0)
                for i, (beat, w) in enumerate(tl_hits)
                if beat < max_b - 0.05
            ]

        else:  # pop, ethiopian_traditional, eskista
            if phase4 in (0, 2):
                cells = [(0.0, 0.90, root_midi, 0, 0), (min(max_b - 0.5, 1.5), 0.75, fifth_midi, -6, 0)]
                if max_b >= 3.5:
                    cells.append((2.5, 0.90, root_midi, -4, 0))
            else:
                cells = [(0.0, 0.85, root_midi, 0, 0), (min(max_b - 0.5, 1.5), 0.65, third_midi, -6, 0)]
                if max_b >= 3.5:
                    cells.extend([(2.5, 0.65, fifth_midi, -4, 0), (3.5, 0.45, approach, -4, 0)])

        # Section-aware bass groove evolution & bar-end turnaround pickups
        # Always honor Intro/Bridge/Outro stripping even when pattern_hint is set!
        is_interweave = g == "amapiano" or bass_kick_mode == "interweave"
        if not is_interweave and g not in ("ambient", "cinematic", "classical"):
            if sec == "intro":
                # Stripped intro: warm root-anchor foundation so Verse entrance hits hard
                cells = [(0.0, min(1.80, max_b * 0.45), root_midi, -4, 0)]
                if max_b >= 3.0 and phase4 in (1, 3):
                    cells.append((round(max_b * 0.5, 2), 0.90, fifth_midi, -8, 0))
            elif sec in ("bridge", "breakdown"):
                # Half-time spacious pocket contrasting Verse/Chorus
                cells = [(0.0, min(1.85, max_b * 0.48), root_midi, -2, 0)]
                if max_b >= 3.0:
                    cells.append((round(max_b * 0.5, 2), min(1.60, max_b * 0.42), fifth_midi if phase4 % 2 == 0 else third_midi, -6, 0))
            elif sec == "outro":
                if b_off >= max(1, bars - 2):
                    cells = [(0.0, max(1.0, max_b - 0.20), root_midi, -6 - (b_off - (bars - 2)) * 4, 0)]
            elif not hint:
                if sec in ("pre_chorus", "buildup"):
                    # Rising pedal-point tension building into Chorus!
                    if b_off == bars - 1 and max_b >= 3.5:
                        cells = [
                            (i * 0.5, 0.40, root_midi if i < 6 else (fifth_midi if i == 6 else approach), -2 + i * 2, 0)
                            for i in range(8)
                        ]
                    else:
                        cells = [
                            (0.0, 0.85, root_midi, 2, 0),
                            (1.0, 0.80, root_midi, 0, 0),
                            (2.0, 0.85, fifth_midi if phase4 % 2 == 1 else root_midi, 2, 0),
                            (3.0, 0.80, approach if phase4 == 3 else root_midi, 4, 0),
                        ]
                elif sec in ("chorus", "drop"):
                    # Chorus octave/fifth lift & fuller driving pocket (+ Final Chorus peak push)
                    if len(cells) < 5 and max_b >= 3.5:
                        cells = list(cells) + [(1.5, 0.40, oct_midi if occ >= 2 else fifth_midi, 2, 0)]
                    if occ >= 2 and max_b >= 3.5:
                        cells = [(b, d, oct_midi if (b == 2.5 and p == root_midi) else p, vd + 3, sl) for (b, d, p, vd, sl) in cells]
                elif sec in ("solo", "variation"):
                    # Active syncopated/walking drive under soloist
                    if len(cells) <= 3 and max_b >= 3.5:
                        cells = [
                            (0.0, 0.75, root_midi, 4, 0),
                            (1.0, 0.65, third_midi, -2, 0),
                            (2.0, 0.75, fifth_midi, 2, 0),
                            (3.0, 0.45, oct_midi, 0, 0),
                            (3.5, 0.40, approach, 2, -1),
                        ]
                elif sec == "verse" and occ >= 1 and max_b >= 3.5 and phase4 in (1, 3):
                    # Verse 2+ adds tasteful syncopated passing octave/fifth variation
                    if not any(abs(b - 3.5) < 0.08 for b, *_ in cells):
                        cells = list(cells) + [(3.5, 0.38, oct_midi if phase4 == 1 else approach, -2, -1)]

        # Spotlight Solo Second-Half Climax (runs regardless of pattern_hint across ALL genres!):
        # Bring Bass roaring back in with rising energy + intense final-bar pickup into Final Chorus!
        if sec in ("solo", "variation") and bars >= 2 and b_off >= solo_half and g not in ("ambient", "cinematic", "classical"):
            second_span = max(1, bars - solo_half - 1)
            solo_ramp = 4 + int(10 * ((b_off - solo_half) / float(second_span)))
            if len(cells) <= 3 and max_b >= 3.5:
                cells = [
                    (0.0, 0.75, root_midi, 4, 0),
                    (1.0, 0.65, third_midi, -2, 0),
                    (2.0, 0.75, fifth_midi, 2, 0),
                    (3.0, 0.45, oct_midi, 2, -2),
                    (3.5, 0.40, approach, 4, -1),
                ]
            cells = [(b, d, p, vd + solo_ramp, sl) for (b, d, p, vd, sl) in cells]
            if b_off == bars - 1 and max_b >= 3.5:
                cells = [c for c in cells if c[0] < 3.0]
                cells.extend(
                    [
                        (3.0, 0.24, fifth_midi, solo_ramp + 2, 0),
                        (3.25, 0.24, oct_midi, solo_ramp + 4, -2),
                        (3.5, 0.24, max(min_midi, next_root - 2), solo_ramp + 6, 0),
                        (3.75, 0.24, approach, solo_ramp + 8, -1),
                    ]
                )

        # Section-boundary bass turnaround pickup leading into next section's downbeat
        if (
            not is_interweave
            and sec != "outro"
            and g not in ("ambient", "cinematic", "classical")
            and bars >= 2
            and b_off == bars - 1
            and max_b >= 3.5
            and not any(abs(b - 3.5) < 0.08 or abs(b - 3.75) < 0.08 for b, *_ in cells)
        ):
            cells = list(cells) + [(3.5, 0.22, fifth_midi, 0, 0), (3.75, 0.22, approach, 4, -1)]

        # Active density & tension modulation on bass note density
        if g != "ambient" and cells:
            if density < 0.30 and len(cells) > 1:
                cells = cells[:1]
            elif density < 0.45 and len(cells) > 2:
                cells = cells[:2]
            elif (density > 0.80 or (bar_tensions and bar_t >= 0.82)) and len(cells) <= 4 and max_b >= 3.5 and not is_orchestral_genre:
                existing_beats = {round(c[0], 2) for c in cells}
                for cand_b, cand_p in ((1.0, fifth_midi), (2.0, root_midi), (3.0, fifth_midi)):
                    if cand_b not in existing_beats and cand_b < max_b - 0.1:
                        cells = sorted(list(cells) + [(cand_b, 0.40, cand_p, -2, 0)], key=lambda x: x[0])
                        break

        for c_i, (beat, dur_b, pitch, v_delta, slide) in enumerate(cells):
            if beat < 0.0 or beat >= max_b - 1e-4:
                continue
            st = clock.resolve_tick(b_start, beat, role="bass", jitter=True)
            if sec in ("solo", "variation") and bars >= 2 and b_off == solo_half and beat < 0.08 and st < b_start:
                st = b_start
            vel = max(44, min(124, base_vel + boost + v_delta + t_vel_delta + rng.randint(-3, 3)))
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
    pattern_hint: Optional[str] = None,
    runtime_spec: Optional[Dict[str, Any]] = None,
    section_type: str = "verse",
    section_occurrence: int = 0,
    is_duet_mode: bool = False,
    bar_tensions: Optional[Sequence[float]] = None,
) -> List[PhraseNote]:
    """Compose section-aware, 4-bar-evolving chord comping or ostinato locked to ``MasterGrooveClock``.

    Honors ``GenrePack v1`` Tier-2 specs (rock power-chord strumming for all 6 rock
    subgenres, pure Funk Clavinet/wah stabs, Amapiano lush drop-2 Rhodes, Dark Trap
    sparse dyads, Tezeta 6/8 modal organ), ``pattern_hint`` tokens, and section-distinct
    voicing/comping textures across Intro, Verse, Pre-Chorus, Chorus, Bridge, Solo, and Outro.
    """
    _ = is_duet_mode
    g = normalize_genre(genre)
    sec = str(section_type or "verse").strip().lower()
    occ = max(0, int(section_occurrence))
    spec = _resolve_pack_spec(genre, runtime_spec)
    hint = _norm_hint(pattern_hint)
    rock_family = _is_rock_family(g, spec)
    tpb = clock.ticks_per_beat
    bar_ticks = clock.ticks_per_bar
    max_b = clock.beats_per_bar
    bed_scale = 0.84 if is_implicit_bed else 1.0
    sec_vel_shift = {
        "intro": -11,
        "verse": -2 if occ == 0 else 2,
        "pre_chorus": 4,
        "buildup": 6,
        "chorus": 9 + (4 if occ >= 2 else 0),
        "drop": 10,
        "bridge": -4,
        "breakdown": -10,
        "solo": 5,
        "outro": -9,
    }.get(sec, 0)
    base_vel = max(42, min(110, int(78 * bed_scale * (0.76 + 0.28 * max(0.3, energy))) + sec_vel_shift))
    notes: List[PhraseNote] = []

    effective_skank = is_pfunk_skank or any(tok in hint for tok in ("pfunk_skank", "skank", "offbeat"))
    effective_wah = any(tok in hint for tok in ("wah_funk", "wah_guitar", "wah_rhythm"))
    effective_brass_stabs = (
        any(tok in hint for tok in ("brass_funk_stab", "brass_stab", "horn_stab"))
        or (g == "g_funk" and role == "pad")
    )
    effective_rhodes_pads = any(
        tok in hint for tok in ("rhodes_extended", "rhodes_m9", "wurlitzer_lush", "lush_extended")
    )
    effective_arpeggio = (
        is_ostinato_instrument
        or any(tok in hint for tok in ("arpeggio", "broken_chord", "broken", "plucked", "ostinato"))
    )
    solo_half = max(1, bars // 2)
    is_orchestral_genre = g in ("cinematic", "classical", "orchestral", "film_score")

    for b_off in range(bars):
        abs_bar = section_start_bar + b_off
        phase4 = b_off % 4
        b_start = section_start_tick + b_off * bar_ticks
        bar_t = (
            max(0.0, min(1.0, float(bar_tensions[min(b_off, len(bar_tensions) - 1)])))
            if bar_tensions
            else energy
        )
        t_vel_delta = int(round((bar_t - 0.5) * (30 if is_orchestral_genre else 22))) if bar_tensions else 0
        voicing = bar_voicings[min(b_off, len(bar_voicings) - 1)]
        if not voicing:
            continue

        # Spotlight Breakdown-to-Climax Solo (ALL genres & ALL pattern_hints!):
        # First half dramatically strips/mutes Keys/Harmony/Pads so the spotlight lead owns the stage!
        if sec in ("solo", "variation") and bars >= 2 and b_off < solo_half:
            if effective_skank or effective_wah or effective_brass_stabs or effective_arpeggio:
                continue
            if b_off == 0:
                whisper_voices = [voicing[0], voicing[-1]] if len(voicing) >= 2 else voicing[:1]
                st_w = clock.resolve_tick(b_start, 0.0, role=role, jitter=False)
                for v_idx, pitch in enumerate(whisper_voices):
                    notes.append(
                        PhraseNote(
                            pitch=pitch,
                            start_tick=st_w,
                            duration_ticks=max(120, int(min(1.5, max_b * 0.40) * tpb)),
                            velocity=max(36, min(48, 46 - v_idx * 3)),
                            channel=channel,
                            bar_1based=abs_bar,
                            beat_in_bar=0.0,
                            is_accent=False,
                            is_phrase_start=(v_idx == 0),
                            is_phrase_end=(v_idx == len(whisper_voices) - 1),
                            is_chord_change=(v_idx == 0),
                        )
                    )
            continue

        solo_climax_boost = (
            2 + int(8 * ((b_off - solo_half) / float(max(1, bars - solo_half - 1))))
            if (sec in ("solo", "variation") and bars >= 2 and b_off >= solo_half)
            else 0
        )

        if effective_skank:
            # Parliament / Funkadelic Clavinet offbeat skank with Intro/Verse/Bridge/Outro thinning
            if sec == "intro":
                if b_off < max(1, bars - 2):
                    continue
                skank_hits: List[Tuple[float, float, int]] = [(0.5, 0.28, -8), (2.5, 0.28, -6)]
            elif sec == "outro":
                if b_off >= max(1, bars - 2):
                    continue
                skank_hits = [(0.5, 0.28, -6), (2.5, 0.28, -8)]
            elif sec == "verse":
                # Sparse Verse pocket: 2-3 offbeat skanks/bar (never 5-6 crowded chops!)
                verse_skank = {
                    0: [(0.5, 0.28, -2), (2.5, 0.30, 0)],
                    1: [(1.5, 0.28, 0), (3.5, 0.30, 2)],
                    2: [(0.5, 0.28, -2), (2.5, 0.30, 0)],
                    3: [(0.5, 0.26, -2), (1.5, 0.28, 0), (3.5, 0.32, 4)],
                }
                skank_hits = verse_skank[phase4]
            elif sec in ("bridge", "breakdown"):
                skank_hits = [(0.5, 0.30, -4), (2.5, 0.30, -4)] if phase4 % 2 == 0 else [(1.5, 0.30, -4)]
            else:
                skank_map = {
                    0: [(0.5, 0.30, 0), (1.5, 0.28, -4), (2.5, 0.32, 2), (3.5, 0.28, -6)],
                    1: [(0.5, 0.28, -2), (1.5, 0.30, 2), (2.5, 0.28, -4), (3.5, 0.32, 4)],
                    2: [(0.5, 0.30, 0), (1.5, 0.28, -4), (2.5, 0.30, 2), (3.5, 0.28, -2)],
                    3: [(0.5, 0.28, -2), (1.5, 0.30, 0), (2.5, 0.32, 4), (3.5, 0.35, 6)],
                }
                skank_hits = skank_map[phase4]
            upper_voicing = voicing[-3:] if len(voicing) >= 3 else voicing
            for stab_i, (beat, dur_b, v_delta) in enumerate(skank_hits):
                if beat >= max_b - 1e-4:
                    continue
                st = clock.resolve_tick(b_start, beat, role="keys", jitter=True)
                for v_idx, pitch in enumerate(upper_voicing):
                    vel = max(
                        46,
                        min(116, int(base_vel * 0.92) + v_delta + solo_climax_boost - v_idx * 2 + rng.randint(-3, 3)),
                    )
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

        if effective_wah:
            # Funky Wah Rhythm Guitar chops (honors Intro/Verse/Bridge/Outro thinning!)
            if sec in ("intro", "outro"):
                continue
            if sec == "verse":
                verse_wah = {
                    0: [(0.75, 0.20, -2), (2.75, 0.22, 0)],
                    1: [(1.5, 0.22, 2), (3.5, 0.22, 0)],
                    2: [(0.75, 0.20, -2), (2.75, 0.22, 2)],
                    3: [(0.75, 0.20, -2), (1.5, 0.22, 2), (3.5, 0.24, 4)],
                }
                wah_hits = verse_wah[phase4]
            elif sec in ("bridge", "breakdown"):
                wah_hits = [(1.5, 0.22, -2), (3.5, 0.22, 0)]
            else:
                wah_map = {
                    0: [(0.0, 0.20, 4), (0.75, 0.18, -4), (1.5, 0.24, 6), (2.75, 0.22, 4), (3.5, 0.22, 2)],
                    1: [(0.5, 0.20, 2), (1.5, 0.26, 6), (2.5, 0.20, 0), (3.75, 0.24, 6)],
                    2: [(0.0, 0.20, 4), (0.75, 0.18, -4), (1.5, 0.24, 6), (2.5, 0.22, 2), (3.5, 0.24, 4)],
                    3: [(0.0, 0.20, 4), (1.5, 0.24, 6), (2.75, 0.22, 4), (3.5, 0.30, 8)],
                }
                wah_hits = wah_map[phase4]
            gtr_voicing = voicing[-3:] if len(voicing) >= 3 else voicing
            for stab_i, (beat, dur_b, v_delta) in enumerate(wah_hits):
                if beat >= max_b - 1e-4:
                    continue
                st = clock.resolve_tick(b_start, beat, role="keys", jitter=True)
                for v_idx, pitch in enumerate(gtr_voicing):
                    vel = max(44, min(116, base_vel + v_delta + solo_climax_boost - v_idx * 2 + rng.randint(-3, 3)))
                    notes.append(
                        PhraseNote(
                            pitch=min(82, pitch + 12) if pitch < 58 else pitch,
                            start_tick=st,
                            duration_ticks=max(65, int(dur_b * tpb)),
                            velocity=vel,
                            channel=channel,
                            bar_1based=abs_bar,
                            beat_in_bar=beat,
                            is_accent=(v_delta >= 6),
                            is_chord_change=(stab_i == 0 and v_idx == 0),
                        )
                    )
            continue

        if effective_brass_stabs:
            # Warm G-Funk / Dogg Pound Brass Section Stabs: synchronized 3-note chords on sparse
            # rhythmic punctuation beats (mid register MIDI 55..72, warm vel 62..72, zero lead clutter!)
            if sec in ("intro", "outro"):
                continue
            if sec == "verse" and phase4 != 3:
                continue
            if sec == "verse":
                brass_hits: List[Tuple[float, float, int]] = [(3.5, 0.35, 0)]
            elif sec in ("bridge", "breakdown"):
                brass_hits = [(0.0, 0.55, -2)] if phase4 in (0, 2) else []
            else:
                brass_map = {
                    0: [(0.0, 0.42, 4)],
                    1: [(2.5, 0.36, 0)],
                    2: [(0.0, 0.42, 4)],
                    3: [(3.5, 0.40, 6)],
                }
                brass_hits = brass_map[phase4]
            if not brass_hits:
                continue
            # Fold voicing into warm mid brass register MIDI 55..72 preserving >= 3 synchronized voices
            mid_brass: List[int] = []
            for p in voicing:
                mp = int(p)
                while mp < 55:
                    mp += 12
                while mp > 72:
                    mp -= 12
                if mp not in mid_brass:
                    mid_brass.append(mp)
            if len(mid_brass) < 3 and mid_brass:
                root_b = mid_brass[0]
                for iv in (3, 7, 10):
                    cand = root_b + iv
                    if cand > 72:
                        cand -= 12
                    if 55 <= cand <= 72 and cand not in mid_brass:
                        mid_brass.append(cand)
                    if len(mid_brass) >= 3:
                        break
            horn_voicing = sorted(mid_brass)[:3]
            for stab_i, (beat, dur_b, v_delta) in enumerate(brass_hits):
                if beat >= max_b - 1e-4:
                    continue
                st = clock.resolve_tick(b_start, beat, role="pad", jitter=True)
                for v_idx, pitch in enumerate(horn_voicing):
                    vel = max(62, min(72, 66 + v_delta - v_idx * 2 + rng.randint(-1, 1)))
                    notes.append(
                        PhraseNote(
                            pitch=pitch,
                            start_tick=st,
                            duration_ticks=max(80, int(dur_b * tpb)),
                            velocity=vel,
                            channel=channel,
                            bar_1based=abs_bar,
                            beat_in_bar=beat,
                            is_accent=(stab_i == 0),
                            is_chord_change=(stab_i == 0 and v_idx == 0),
                        )
                    )
            continue

        if effective_arpeggio:
            # Cyclical 4-bar evolving plucked/arpeggiated chord pattern (distinct from block chords!)
            if "arpeggio" in hint or "broken" in hint:
                arp_steps = [
                    (i * 0.5, 0.45) for i in range(int(max_b * 2))
                ] if phase4 % 2 == 0 else [
                    (0.0, 0.45), (0.5, 0.45), (1.0, 0.45), (1.5, 0.45), (2.0, 0.45), (2.5, 0.45), (3.0, 0.80)
                ]
            else:
                ostinato_patterns = {
                    0: [(0.0, 0.55), (1.0, 0.45), (1.5, 0.50), (2.5, 0.55), (3.0, 0.55)],
                    1: [(0.0, 0.55), (1.5, 0.50), (2.0, 0.45), (3.0, 0.65)],
                    2: [(0.0, 0.55), (1.0, 0.45), (1.5, 0.50), (2.5, 0.55), (3.5, 0.45)],
                    3: [(0.0, 0.65), (1.5, 0.60), (2.5, 0.90)],  # Breathing cadence on bar 4
                }
                arp_steps = ostinato_patterns[phase4]
            if density < 0.38 and len(arp_steps) > 3:
                arp_steps = arp_steps[::2]
            elif (density > 0.80 or (bar_tensions and bar_t >= 0.80)) and len(arp_steps) < 6 and max_b >= 3.5:
                arp_steps = [(i * 0.5, 0.44) for i in range(int(max_b * 2))]
            for step_i, (beat, dur_b) in enumerate(arp_steps):
                if beat >= max_b - 1e-4:
                    continue
                st = clock.resolve_tick(b_start, beat, role=role, jitter=True)
                p = voicing[(step_i + phase4) % len(voicing)]
                vel = max(40, min(118, base_vel + t_vel_delta + (6 if step_i == 0 else -6) + rng.randint(-4, 4)))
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
                        is_phrase_end=(step_i == len(arp_steps) - 1),
                        is_chord_change=(step_i == 0),
                    )
                )
            continue

        # Pattern-hint overrides for chord rhythm / articulation
        if effective_rhodes_pads:
            # Lush Rhodes / Wurlitzer m9/maj7/11 pads with sparse Intro/Outro breathing
            if sec == "intro":
                stabs = [(0.0, max(1.0, max_b - 0.25), -6)]
            elif sec == "outro":
                stabs = [(0.0, max(1.0, max_b - 0.20), -6 - b_off * 2)]
            else:
                rhodes_map = {
                    0: [(0.0, 2.20, 0), (2.5, 1.15, -6)],
                    1: [(0.0, 3.25, -2)],
                    2: [(0.0, 1.95, 0), (2.25, 1.30, -4)],
                    3: [(0.0, 1.65, 0), (2.0, 1.20, -4), (3.5, 0.45, -2)],
                }
                stabs = rhodes_map[phase4]
        elif hint and any(tok in hint for tok in ("stab", "chopped", "staccato")):
            stab_map = {
                0: [(0.0, 0.45, 2), (0.75, 0.40, -6), (1.5, 0.45, -2), (2.5, 0.45, 0)],
                1: [(0.0, 0.45, 2), (1.5, 0.40, -4), (2.25, 0.40, -6), (3.25, 0.45, -2)],
                2: [(0.0, 0.45, 2), (0.75, 0.40, -6), (1.5, 0.45, -2), (2.5, 0.45, 0), (3.5, 0.35, -4)],
                3: [(0.0, 0.45, 2), (1.0, 0.40, -4), (2.0, 0.45, 0), (3.0, 0.55, 2)],
            }
            stabs = stab_map[phase4]
        elif hint and any(tok in hint for tok in ("power_chord", "crunchy", "palm_mute", "chug")) or rock_family:
            # Authentic rock rhythm guitar strumming across ALL 6 rock genres (NEVER pop fallback!)
            if g == "punk_rock":
                stabs = [(i * 0.5, 0.42, 6 if i % 2 == 0 else -4) for i in range(8)]
            elif g == "grunge":
                stabs = (
                    [(0.0, 0.48, 8), (0.5, 0.85, 2), (1.5, 0.45, 0), (2.0, 0.48, 6), (2.5, 0.85, 0), (3.5, 0.42, -2)]
                    if phase4 % 2 == 0
                    else [(0.0, 0.85, 8), (1.0, 0.45, 2), (1.5, 0.45, 0), (2.0, 0.85, 6), (3.0, 0.45, 2), (3.5, 0.42, 4)]
                )
            elif g == "indie_rock":
                stabs = (
                    [(0.0, 0.45, 4), (0.5, 0.42, -4), (1.0, 0.45, 2), (1.5, 0.42, -6), (2.0, 0.45, 4), (2.5, 0.42, -4), (3.0, 0.85, 2)]
                    if phase4 % 2 == 0
                    else [(0.0, 0.70, 4), (1.0, 0.45, 0), (1.5, 0.45, -2), (2.0, 0.70, 4), (3.0, 0.45, 0), (3.5, 0.42, 2)]
                )
            else:  # classic_rock / alternative_rock / rock / custom rock pack
                stabs = (
                    [(0.0, 0.90, 6), (1.0, 0.45, 0), (1.5, 0.45, -2), (2.0, 0.90, 6), (3.0, 0.45, 0), (3.5, 0.42, 2)]
                    if phase4 % 2 == 0
                    else [(0.0, 0.48, 6), (0.5, 0.45, -2), (1.5, 0.45, 0), (2.0, 0.88, 6), (3.0, 0.85, 2)]
                )
        elif hint and any(tok in hint for tok in ("sustained", "wash", "swell", "pad", "drone", "lush", "amapiano")) or (
            g == "amapiano"
        ):
            if g == "amapiano":
                stabs = (
                    [(0.0, 3.25, -2), (3.5, 0.45, -8)]
                    if phase4 in (1, 3)
                    else [(0.0, max(0.75, max_b - 0.20), -2)]
                )
            else:
                stabs = [(0.0, max(0.75, max_b - 0.12), -4)]
        elif hint and any(tok in hint for tok in ("sparse", "dark_triad")) or g == "dark_trap":
            stabs = [(0.0, 1.85, -2)] if phase4 % 2 == 0 else [(0.0, 1.45, -2), (2.5, 0.95, -8)]
        elif g == "tezeta_6_8":
            stabs = [(0.0, min(1.40, max_b * 0.48), -2), (round(max_b * 0.5, 2), min(1.35, max_b * 0.45), -6)]
        elif hint and any(tok in hint for tok in ("comping", "rootless")):
            stab_map = {
                0: [(0.0, 1.20, 0), (2.5, 0.90, -6)],
                1: [(0.5, 0.85, -4), (2.0, 1.10, -2)],
                2: [(0.0, 1.10, 0), (1.5, 0.75, -6), (3.0, 0.80, -4)],
                3: [(0.0, 1.40, -2), (2.5, 1.05, -4)],
            }
            stabs = stab_map[phase4]
        elif role in ("pad", "strings") and g not in ("house", "g_funk", "boom_bap"):
            # Sustained orchestral / pad harmonic bed (ArticulationTranslator adds CC11 bow swells!)
            stabs = [(0.0, max_b - 0.12, -4)]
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
        elif g == "funk":
            # Tight 16th-note Clavinet / Wah-guitar syncopated funk chank stabs!
            stab_map = {
                0: [(0.0, 0.28, 4), (0.75, 0.22, -4), (1.5, 0.25, 2), (2.25, 0.22, -6), (2.5, 0.28, 4), (3.5, 0.25, 0)],
                1: [(0.5, 0.25, 0), (1.25, 0.22, -6), (1.5, 0.28, 4), (2.5, 0.25, 2), (3.25, 0.22, -4), (3.75, 0.24, 2)],
                2: [(0.0, 0.28, 4), (0.75, 0.22, -4), (1.5, 0.28, 2), (2.5, 0.28, 4), (3.0, 0.22, -6), (3.5, 0.26, 2)],
                3: [(0.0, 0.28, 4), (1.5, 0.25, 2), (2.25, 0.22, -4), (2.75, 0.25, 2), (3.5, 0.35, 6)],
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
            stabs = [(0.0, max_b - 0.15, 0)] if phase4 % 2 == 0 else [(0.0, min(1.85, max_b * 0.48), 0), (round(max_b * 0.5, 2), min(1.85, max_b * 0.45), -6)]

        # Section-aware harmony texture & voicing evolution across all sections
        sec_voicing = list(voicing)
        if not hint:
            if sec == "intro":
                # Sparse/open intro bed: sustained open voicing (leave space for Verse entry!)
                stabs = [(0.0, max(1.0, max_b - 0.25), -6)]
                if len(sec_voicing) > 3:
                    sec_voicing = [sec_voicing[0], sec_voicing[1], sec_voicing[-1]]
            elif sec == "verse":
                # Restrained pocket comping / palm-mute in Verse
                if rock_family:
                    stabs = [(b, min(d, 0.36), vd - 4) for (b, d, vd) in stabs]
                elif occ >= 1 and len(stabs) <= 2 and max_b >= 3.5:
                    # Verse 2+ adds rhythmic anticipation on beat 3.5
                    stabs = list(stabs) + [(3.5, 0.38, -4)]
            elif sec in ("pre_chorus", "buildup"):
                # Pre-Chorus builds rhythmic anticipation toward Chorus!
                if max_b >= 3.5:
                    stabs = (
                        [(0.0, 0.85, 0), (1.0, 0.80, 2), (2.0, 0.45, 4), (2.5, 0.45, 5), (3.0, 0.45, 7), (3.5, 0.45, 9)]
                        if b_off == bars - 1
                        else [(0.0, 0.95, 0), (1.5, 0.65, 2), (2.5, 0.65, 4), (3.5, 0.45, 6)]
                    )
            elif sec in ("chorus", "drop"):
                # Chorus opens into wide full strums & extended upper voicings!
                if sec_voicing and (sec_voicing[0] + 12) <= 84 and (sec_voicing[0] + 12) not in sec_voicing:
                    sec_voicing = sorted([*sec_voicing, sec_voicing[0] + 12])
                if rock_family:
                    # Wide open ringing chorus strums (longer & stronger than palm-muted Verse!)
                    stabs = [
                        (0.0, 0.92, 10), (1.0, 0.48, 4), (1.5, 0.48, 6),
                        (2.0, 0.92, 10), (3.0, 0.48, 6), (3.5, 0.48, 8),
                    ]
                elif len(stabs) <= 2 and max_b >= 3.5:
                    stabs = [(0.0, 0.95, 6), (1.0, 0.65, 2), (2.0, 0.95, 6), (3.0, 0.75, 4)]
                else:
                    stabs = [(b, min(max_b - b, d * 1.15), vd + 5) for (b, d, vd) in stabs]
            elif sec in ("bridge", "breakdown"):
                # Bridge shifts voicing register & sustain texture for dramatic contrast!
                if len(sec_voicing) >= 2:
                    lifted = min(84, sec_voicing[0] + 12)
                    sec_voicing = sorted(set([*sec_voicing[1:], lifted]))
                stabs = (
                    [(0.0, min(1.90, max_b * 0.48), -2), (round(max_b * 0.5, 2), min(1.80, max_b * 0.45), -4)]
                    if max_b >= 3.0
                    else [(0.0, max(0.75, max_b - 0.15), -2)]
                )
            elif sec in ("solo", "variation"):
                # Solo: driving rhythmic pocket in lower-mid register giving soloist headroom
                sec_voicing = [p - 12 if p > 72 else p for p in sec_voicing]
                if len(stabs) <= 2 and max_b >= 3.5:
                    stabs = [(0.0, 0.55, 4), (1.0, 0.45, 0), (1.5, 0.50, 2), (2.5, 0.55, 4), (3.5, 0.40, 2)]
            elif sec == "outro":
                # Outro resolves with warm sustained chords & velocity taper
                taper_vd = -4 - int(8 * (b_off / float(max(1, bars - 1))))
                stabs = [(0.0, max(1.0, max_b - 0.18), taper_vd)]

        if sec in ("solo", "variation") and bars >= 2 and b_off >= solo_half:
            # Second half of Spotlight Solo: bring full comping back in lower-mid register with rising climax!
            sec_voicing = [p - 12 if p > 72 else p for p in sec_voicing]
            if len(stabs) <= 2 and max_b >= 3.5:
                stabs = [(0.0, 0.55, 4), (1.0, 0.45, 0), (1.5, 0.50, 2), (2.5, 0.55, 4), (3.5, 0.40, 2)]
        elif effective_rhodes_pads and sec in ("chorus", "drop"):
            # Open Rhodes/Wurlitzer m9 pads wider in Chorus!
            if sec_voicing and (sec_voicing[0] + 12) <= 84 and (sec_voicing[0] + 12) not in sec_voicing:
                sec_voicing = sorted([*sec_voicing, sec_voicing[0] + 12])

        # Active tracks[].density & bar tension modulation on harmonic voicing width and rhythmic motion
        if density < 0.38:
            if len(sec_voicing) > 2:
                sec_voicing = [sec_voicing[0], sec_voicing[-1]]
            if len(stabs) > 1:
                stabs = [stabs[0]]
        elif density < 0.52:
            if len(sec_voicing) > 3:
                sec_voicing = [sec_voicing[0], sec_voicing[1], sec_voicing[-1]]
            if len(stabs) > 2:
                stabs = stabs[:2]
        elif density > 0.78 or (bar_tensions and bar_t >= 0.78):
            # High density / climax tension: enrich voicing with octave doubling & add rhythmic re-articulation
            if sec_voicing and (sec_voicing[0] + 12) <= 84 and (sec_voicing[0] + 12) not in sec_voicing:
                sec_voicing = sorted([*sec_voicing, sec_voicing[0] + 12])
            if len(stabs) == 1 and max_b >= 3.5:
                half_b = round(max_b * 0.5, 2)
                stabs = [
                    (0.0, max(0.85, half_b - 0.12), stabs[0][2] + 2),
                    (half_b, max(0.85, max_b - half_b - 0.12), stabs[0][2] + 4),
                ]
            elif len(stabs) == 2 and max_b >= 3.5 and (density >= 0.85 or (bar_tensions and bar_t >= 0.85)):
                if not any(abs(b - 3.0) < 0.1 for b, _, _ in stabs):
                    stabs = list(stabs) + [(3.0, 0.75, 4)]

        for stab_i, (beat, dur_b, v_delta) in enumerate(stabs):
            if beat >= max_b - 1e-4:
                continue
            st = clock.resolve_tick(b_start, beat, role=role, jitter=True)
            if sec in ("solo", "variation") and bars >= 2 and b_off == solo_half and beat < 0.08 and st < b_start:
                st = b_start
            for v_idx, pitch in enumerate(sec_voicing):
                vel = max(34, min(122, base_vel + v_delta + t_vel_delta + solo_climax_boost - v_idx * 2 + rng.randint(-3, 3)))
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
                        is_phrase_end=(stab_i == len(stabs) - 1 and v_idx == len(sec_voicing) - 1),
                        is_chord_change=(stab_i == 0 and v_idx == 0),
                    )
                )

    return notes


# =============================================================================
# 4. 4/8-BAR A-A'-B-A'' MOTIF MELODY COMPOSER
# =============================================================================

def _scale_for_melody(
    genre: str,
    key: str,
    mode: str,
    octave: int,
    *,
    custom_scale_intervals: Optional[Sequence[int]] = None,
    runtime_spec: Optional[Dict[str, Any]] = None,
) -> List[int]:
    g = normalize_genre(genre)
    # G-Funk leads ALWAYS use minor pentatonic [0, 3, 5, 7, 10] in the warm singing
    # register MIDI 72..86 (C5..D6) — ZERO Dorian #6 tritone leaps and ZERO shrieking E6..A6!
    if g == "g_funk":
        k = str(key or "C").strip()
        tonic_pc = _KEY_TO_PC.get(k, _KEY_TO_PC.get(k[:1].upper(), 0))
        pent_pcs = {(tonic_pc + iv) % 12 for iv in (0, 3, 5, 7, 10)}
        gfunk_pool = [p for p in range(72, 87) if (p % 12) in pent_pcs]
        if gfunk_pool:
            return gfunk_pool

    low = (octave + 1) * 12
    high = low + 22

    intervals: Optional[Tuple[int, ...]] = None
    if custom_scale_intervals:
        intervals = tuple(int(x) % 12 for x in custom_scale_intervals)
    else:
        try:
            from .genre_pack_adapter import get_pack_scale_intervals

            intervals = get_pack_scale_intervals(genre, mode=mode, runtime_spec=runtime_spec)
        except Exception:
            intervals = None

    # Enforce authoritative ethiopian_sot QENET_INTERVALS for Ethiopian genres
    if intervals is None and g in ("ethio_jazz", "ethiopian_traditional", "tezeta_6_8"):
        from .ethiopian_sot import QENET_INTERVALS

        intervals = QENET_INTERVALS["tizita_major" if mode == "major" else "tizita_minor"]
    elif intervals is None and g == "eskista":
        from .ethiopian_sot import QENET_INTERVALS

        intervals = QENET_INTERVALS["bati_major" if mode == "major" else "bati_minor"]

    if intervals:
        k = str(key or "C").strip()
        tonic_pc = _KEY_TO_PC.get(k, _KEY_TO_PC.get(k[:1].upper(), 0))
        allowed_pcs = {(tonic_pc + iv) % 12 for iv in intervals}
        filtered = [p for p in range(low, high + 1) if (p % 12) in allowed_pcs]
        if filtered:
            return filtered

    if g == "g_funk":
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
    filtered = [p for p in pool if low <= p <= high]
    return filtered or [low, low + 3, low + 5, low + 7, low + 10, low + 12]


def _build_section_motif_bars(
    *,
    sec: str,
    genre: str,
    hint: str,
    rock_family: bool,
    max_b: float,
    song_rng: random.Random,
    occ: int,
    motif_family: str = "",
    is_duet: bool = False,
) -> List[List[Tuple[float, float, int]]]:
    """Generate a seeded, section-distinct 4-bar melodic phrase (zero identical 2-bar zig-zag loops).

    Each bar is a list of ``(beat_in_bar, duration_beats, scale_degree_delta)`` tuples.
    """
    is_compound = max_b <= 3.25
    eff_motif = _norm_hint(motif_family) or _norm_hint(hint)

    # Authentic 90s West Coast G-Funk breathing-space lead motifs (45-62% full-bar rest across
    # the song, zero vocalized 5-note clusters, distinct non-vocal contours per archetype!).
    # Note: in explicit 2-lead Duets (is_duet=True), voices already alternate 2-bar rests via
    # duet trading, so skip single-lead full-bar blanking to avoid double-muting duet partners.
    if (
        not is_duet
        and (
            genre == "g_funk"
            or any(
                tok in eff_motif
                for tok in (
                    "brass_whine",
                    "pfunk_synth_lead",
                    "talkbox",
                    "smooth_sine_whistle",
                    "smooth_whistle",
                    "portamento_whine",
                    "whine_lead",
                )
            )
        )
        and not is_compound
    ):
        is_dogg = any(tok in eff_motif for tok in ("brass_whine", "brass_whine_call_response"))
        is_pfunk = any(tok in eff_motif for tok in ("pfunk_synth_lead", "synth_bounce", "moog_lead", "talkbox"))
        is_whistle = any(tok in eff_motif for tok in ("smooth_sine_whistle", "smooth_whistle", "whistle"))
        peak = 2 if (sec in ("chorus", "drop") and occ >= 2) else (1 if sec in ("chorus", "drop") else 0)

        if sec == "intro":
            # Silent bars 1-3 + single sparse bar-4 teaser sigh!
            teaser = [(1.5, 1.45, 2)] if not is_dogg else [(1.5, 0.45, 0), (2.25, 1.25, 2)]
            return [[], [], [], teaser]

        if sec in ("pre_chorus", "buildup"):
            # 2-bar rising call & breath (bars 1 & 3 active, bars 2 & 4 full-bar rest!)
            if is_dogg:
                return [
                    [(0.0, 0.45, 0), (0.75, 0.45, 1), (1.75, 1.25, 2)],
                    [],
                    [(0.0, 0.45, 1), (0.75, 0.45, 2), (1.75, 1.40, 3)],
                    [],
                ]
            if is_pfunk:
                return [
                    [(0.5, 0.85, 0), (1.75, 1.15, 2)],
                    [],
                    [(0.5, 0.85, 1), (1.75, 1.35, 3)],
                    [],
                ]
            if is_whistle:
                return [
                    [(0.5, 1.35, 1), (2.25, 1.15, 2)],
                    [],
                    [(0.5, 1.35, 2), (2.25, 1.25, 3)],
                    [],
                ]
            return [
                [(0.5, 1.40, 0), (2.25, 1.20, 2)],
                [],
                [(0.5, 1.35, 1), (2.25, 1.35, 3)],
                [],
            ]

        if sec in ("chorus", "drop"):
            # Definitive 4-bar G-Funk Chorus: Call -> Full Bar Rest -> Answer -> Full Bar Rest!
            # Compact pentatonic deltas (0..3) keep every phrase singing inside MIDI 77..84!
            c_lift = 1 if occ >= 2 else 0
            if is_dogg:
                return [
                    [(0.0, 0.45, 0 + c_lift), (0.75, 0.40, 2 + c_lift), (1.75, 1.45, 3 + c_lift)],
                    [],
                    [(0.0, 0.45, 1 + c_lift), (0.75, 0.45, 3 + c_lift), (1.75, 1.50, 2 + c_lift)],
                    [],
                ]
            if is_pfunk:
                # Non-vocal syncopated analog synth bounce (2-3 crisp gliding notes, zero vocal clusters!)
                return [
                    [(0.5, 0.85, 0 + c_lift), (1.75, 0.70, 2 + c_lift), (2.75, 0.90, 1 + c_lift)],
                    [],
                    [(0.5, 0.80, 1 + c_lift), (1.75, 0.75, 3 + c_lift), (2.75, 0.95, 2 + c_lift)],
                    [],
                ]
            if is_whistle:
                return [
                    [(0.5, 1.30, 1 + c_lift), (2.25, 1.35, 2 + c_lift)],
                    [],
                    [(0.5, 1.10, 2 + c_lift), (2.0, 0.85, 3 + c_lift), (3.0, 0.85, 1 + c_lift)],
                    [],
                ]
            # Chronic Moog Whine: soaring long-portamento high whine with full-bar breathing space
            return [
                [(0.0, 1.50, 1 + c_lift), (2.0, 1.45, 3 + c_lift)],
                [],
                [(0.5, 1.35, 2 + c_lift), (2.25, 1.45, 1 + c_lift)],
                [],
            ]

        if sec in ("bridge", "breakdown"):
            # Arching lyrical sigh with full-bar rests on bars 2 & 4
            if is_dogg:
                return [
                    [(0.5, 0.45, 2), (1.25, 1.55, 3)],
                    [],
                    [(0.5, 0.45, 3), (1.25, 1.60, 1)],
                    [],
                ]
            if is_pfunk:
                return [
                    [(0.5, 0.95, 2), (2.0, 1.25, 0)],
                    [],
                    [(0.5, 0.95, 3), (2.0, 1.35, 1)],
                    [],
                ]
            if is_whistle:
                return [
                    [(0.5, 1.55, 2), (2.5, 1.15, 1)],
                    [],
                    [(0.5, 1.50, 3), (2.5, 1.15, 2)],
                    [],
                ]
            return [
                [(0.0, 1.70, 2), (2.25, 1.35, 0)],
                [],
                [(0.0, 1.70, 3), (2.25, 1.35, 1)],
                [],
            ]

        if sec in ("solo", "variation"):
            # Dedicated G-Funk Spotlight Solo (expressive gliding 2-3 notes/bar in Half 1 ->
            # compose_melody_section lifts + enriches to 3-4 soaring notes/bar in Half 2, capped <= 86!)
            if is_pfunk:
                return [
                    [(0.0, 0.90, 0), (1.5, 0.80, 2), (2.75, 0.95, 3)],
                    [(0.5, 1.10, 2), (2.0, 1.35, 1)],
                    [(0.0, 0.85, 1), (1.25, 0.85, 3), (2.5, 1.15, 4)],
                    [(0.5, 1.00, 2), (2.0, 1.45, 0)],
                ]
            if is_whistle:
                return [
                    [(0.5, 1.25, 0), (2.25, 1.30, 3)],
                    [(0.0, 1.15, 2), (1.75, 1.50, 1)],
                    [(0.5, 1.15, 1), (2.0, 1.40, 4)],
                    [(0.0, 1.10, 3), (1.75, 1.55, 1)],
                ]
            return [
                [(0.0, 1.25, 0), (1.75, 1.45, 3)],
                [(0.5, 1.15, 2), (2.0, 1.40, 1)],
                [(0.0, 1.15, 1), (1.5, 0.95, 3), (2.75, 1.05, 4)],
                [(0.5, 1.10, 2), (2.0, 1.50, 0)],
            ]

        if sec == "outro":
            # 1 farewell sigh in bar 1, then spacious silence
            sigh = [(0.5, 2.20, 2)] if not is_dogg else [(0.5, 0.45, 2), (1.25, 1.75, 0)]
            return [sigh, [], [], []]

        # Verse: ultra-spacious pocket (Verse 1 = bar 4 & bar 8 only [75% rest];
        # Verse 2+ = bars 2, 4, 8 [62.5% rest] gated cleanly in compose_melody_section!)
        if is_dogg:
            v_bar2 = [(0.5, 0.40, 1), (1.25, 1.25, 3)]
            v_bar4 = [(0.0, 0.40, 0), (0.75, 0.40, 2), (1.5, 1.30, 1)]
        elif is_pfunk:
            v_bar2 = [(0.5, 0.85, 1), (1.75, 1.00, 2)]
            v_bar4 = [(0.5, 0.85, 0), (1.75, 1.15, 2)]
        elif is_whistle:
            v_bar2 = [(1.0, 1.35, 1), (2.5, 1.00, 2)]
            v_bar4 = [(1.0, 1.50, 2), (2.75, 0.95, 0)]
        else:
            v_bar2 = [(0.5, 1.40, 1), (2.25, 1.10, 2)]
            v_bar4 = [(0.5, 1.45, 0), (2.25, 1.20, 2)]
        if occ >= 1:
            return [[], v_bar2, [], v_bar4]
        return [[], [], [], v_bar4]

    # Explicit pattern_hint overrides stay visibly responsive while still varying by section
    if hint and any(tok in hint for tok in ("arp", "plucky", "staccato", "bell", "spiccato")):
        shift = 2 if sec in ("chorus", "drop") else (1 if sec == "bridge" else 0)
        b0 = [(0.0, 0.35, 0 + shift), (0.5, 0.35, 2 + shift), (1.0, 0.35, 4 + shift), (1.5, 0.35, 2 + shift), (2.0, 0.35, 3 + shift), (2.5, 0.35, 1 + shift), (3.0, 0.45, 0 + shift)]
        b1 = [(0.0, 0.35, 1 + shift), (0.5, 0.35, 3 + shift), (1.0, 0.35, 2 + shift), (1.5, 0.35, 4 + shift), (2.0, 0.65, 2 + shift)]
        b2 = [(0.0, 0.35, 2 + shift), (0.5, 0.35, 4 + shift), (1.0, 0.35, 5 + shift), (1.5, 0.35, 3 + shift), (2.0, 0.35, 4 + shift), (2.5, 0.35, 2 + shift), (3.0, 0.50, 1 + shift)]
        b3 = [(0.0, 0.35, 3 + shift), (0.5, 0.35, 2 + shift), (1.0, 0.35, 1 + shift), (1.5, 0.85, 0 + shift)]
        return [b0, b1, b2, b3]

    if hint and any(tok in hint for tok in ("sparse", "minimal", "call_response")):
        shift = 2 if sec in ("chorus", "drop") else 0
        return [
            [(0.5, 1.15, 0 + shift), (2.0, 1.10, 2 + shift)],
            [(1.0, 1.40, 1 + shift)],
            [(0.5, 1.10, 2 + shift), (2.25, 1.05, 3 + shift)],
            [(0.5, 1.50, 0 + shift)],
        ]

    # Seeded variant index (0..2) so every song gets a fresh melodic identity
    v_idx = song_rng.randrange(3)

    # Dedicated Symphonic / Orchestral Theme & Countermelody Bank (cinematic / classical)
    if genre in ("cinematic", "classical") and not is_compound:
        is_counter = any(tok in hint for tok in ("counter", "countermelody", "descant", "woodwind", "flute", "oboe"))
        if is_counter:
            # Lyrical orchestral countermelody weaving in complementary rhythmic spaces
            if sec == "intro":
                return [
                    [(1.5, 1.40, 2), (3.0, 0.90, 3)],
                    [(0.5, 1.50, 4), (2.5, 1.20, 2)],
                    [(1.0, 1.35, 3), (2.5, 1.25, 5)],
                    [(0.0, 2.40, 4)],
                ]
            if sec in ("pre_chorus", "buildup"):
                return [
                    [(0.5, 0.90, 2), (1.5, 0.90, 3), (2.5, 1.20, 4)],
                    [(0.5, 0.85, 3), (1.5, 0.90, 4), (2.5, 1.25, 5)],
                    [(0.0, 0.85, 4), (1.0, 0.85, 5), (2.0, 0.85, 6), (3.0, 0.90, 5)],
                    [(0.0, 0.85, 5), (1.0, 0.90, 6), (2.0, 1.85, 7)],
                ]
            if sec in ("chorus", "drop"):
                peak = 1 if occ >= 2 else 0
                return [
                    [(0.5, 0.95, 4 + peak), (1.5, 0.90, 5 + peak), (2.5, 1.35, 7 + peak)],
                    [(0.0, 1.35, 6 + peak), (1.5, 0.90, 5 + peak), (2.5, 1.30, 4 + peak)],
                    [(0.5, 0.90, 5 + peak), (1.5, 0.95, 7 + peak), (2.5, 1.35, 6 + peak)],
                    [(0.0, 1.45, 5 + peak), (2.0, 1.85, 4 + peak)],
                ]
            if sec == "outro":
                return [
                    [(1.0, 1.40, 4), (2.5, 1.30, 3)],
                    [(0.5, 2.20, 2)],
                    [(1.0, 1.50, 1), (2.5, 1.35, 2)],
                    [(0.0, 2.80, 0)],
                ]
            # Verse / Exposition / Bridge countermelody
            return [
                [(1.0, 0.90, 2), (2.0, 0.90, 3), (3.0, 0.90, 4)],
                [(0.5, 1.40, 3), (2.5, 1.25, 2)],
                [(1.0, 0.90, 4), (2.0, 0.90, 5), (3.0, 0.90, 3)],
                [(0.0, 1.65, 2), (2.0, 1.50, 0)],
            ]

        # Primary Symphonic Theme (noble horn / soaring strings / classical lead)
        if sec == "intro":
            return [
                [(0.0, 1.85, 0), (2.0, 1.80, 4)],
                [(0.0, 2.50, 3), (3.0, 0.85, 2)],
                [(0.0, 1.85, 1), (2.0, 1.80, 2)],
                [(0.0, 3.20, 0)],
            ]
        if sec in ("pre_chorus", "buildup"):
            return [
                [(0.0, 1.35, 0), (1.5, 0.50, 2), (2.0, 1.75, 4)],
                [(0.0, 1.35, 3), (1.5, 0.50, 4), (2.0, 1.75, 5)],
                [(0.0, 0.90, 4), (1.0, 0.90, 5), (2.0, 0.90, 6), (3.0, 0.90, 5)],
                [(0.0, 1.35, 6), (1.5, 0.50, 5), (2.0, 1.85, 7)],
            ]
        if sec in ("chorus", "drop"):
            peak = 1 if occ >= 2 else 0
            climax_bank = [
                [
                    [(0.0, 1.40, 4 + peak), (1.5, 0.50, 5 + peak), (2.0, 1.80, 7 + peak)],
                    [(0.0, 1.40, 6 + peak), (1.5, 0.50, 5 + peak), (2.0, 1.80, 4 + peak)],
                    [(0.0, 0.95, 5 + peak), (1.0, 0.95, 7 + peak), (2.0, 0.95, 6 + peak), (3.0, 0.90, 4 + peak)],
                    [(0.0, 1.85, 5 + peak), (2.0, 1.90, 4 + peak)],
                ],
                [
                    [(0.0, 1.85, 0 + peak), (2.0, 0.95, 4 + peak), (3.0, 0.90, 5 + peak)],
                    [(0.0, 2.40, 7 + peak), (2.5, 1.35, 6 + peak)],
                    [(0.0, 1.40, 5 + peak), (1.5, 0.50, 4 + peak), (2.0, 1.80, 3 + peak)],
                    [(0.0, 1.85, 2 + peak), (2.0, 1.90, 0 + peak)],
                ],
                [
                    [(0.0, 1.40, 2 + peak), (1.5, 0.50, 4 + peak), (2.0, 1.85, 6 + peak)],
                    [(0.0, 1.40, 7 + peak), (1.5, 0.50, 6 + peak), (2.0, 1.80, 4 + peak)],
                    [(0.0, 0.95, 5 + peak), (1.0, 0.95, 4 + peak), (2.0, 1.85, 3 + peak)],
                    [(0.0, 1.85, 2 + peak), (2.0, 1.90, 0 + peak)],
                ],
            ]
            return climax_bank[v_idx]
        if sec in ("bridge", "breakdown"):
            return [
                [(0.0, 1.85, 3), (2.0, 1.80, 2)],
                [(0.0, 2.50, 1), (3.0, 0.85, 2)],
                [(0.0, 1.85, 4), (2.0, 1.80, 3)],
                [(0.0, 3.00, 2)],
            ]
        if sec == "outro":
            return [
                [(0.0, 1.85, 4), (2.0, 1.80, 2)],
                [(0.0, 2.80, 1)],
                [(0.0, 1.85, 2), (2.0, 1.80, 1)],
                [(0.0, 3.40, 0)],
            ]
        # Symphonic Verse / Exposition / Solo theme
        orch_verse_bank = [
            [
                [(0.0, 1.40, 0), (1.5, 0.50, 2), (2.0, 1.80, 4)],
                [(0.0, 1.40, 3), (1.5, 0.50, 2), (2.0, 1.75, 1)],
                [(0.0, 0.95, 2), (1.0, 0.95, 4), (2.0, 0.95, 5), (3.0, 0.90, 4)],
                [(0.0, 1.85, 2), (2.0, 1.80, 0)],
            ],
            [
                [(0.0, 1.85, 0), (2.0, 0.95, 3), (3.0, 0.90, 4)],
                [(0.0, 2.35, 5), (2.5, 1.30, 4)],
                [(0.0, 1.40, 3), (1.5, 0.50, 2), (2.0, 1.80, 1)],
                [(0.0, 3.10, 0)],
            ],
            [
                [(0.0, 0.95, 0), (1.0, 0.95, 1), (2.0, 1.85, 4)],
                [(0.0, 1.40, 3), (1.5, 0.50, 4), (2.0, 1.75, 2)],
                [(0.0, 0.95, 1), (1.0, 0.95, 3), (2.0, 1.85, 5)],
                [(0.0, 1.85, 4), (2.0, 1.80, 0)],
            ],
        ]
        return [list(b) for b in orch_verse_bank[v_idx]]

    if is_compound:
        # 6/8 compound meter (3.0 quarter-note beats per bar)
        if sec == "intro":
            return [
                [(0.0, 0.90, 0), (1.5, 1.10, 2)],
                [(0.5, 1.20, 1)],
                [(0.0, 0.85, 0), (1.5, 1.05, 3)],
                [(0.0, 1.35, 0)],
            ]
        if sec in ("pre_chorus", "buildup"):
            return [
                [(0.0, 0.65, 0), (1.0, 0.60, 1), (1.5, 0.90, 2)],
                [(0.0, 0.65, 1), (1.0, 0.60, 2), (1.5, 0.95, 3)],
                [(0.0, 0.55, 2), (0.75, 0.55, 3), (1.5, 0.95, 4)],
                [(0.0, 0.65, 3), (1.0, 0.55, 4), (1.75, 0.95, 5)],
            ]
        if sec in ("chorus", "drop"):
            peak = 1 if occ >= 2 else 0
            return [
                [(0.0, 0.85, 2 + peak), (1.0, 0.50, 3 + peak), (1.5, 1.10, 4 + peak)],
                [(0.0, 0.60, 3 + peak), (0.75, 0.55, 2 + peak), (1.5, 1.05, 1 + peak)],
                [(0.0, 0.75, 3 + peak), (1.0, 0.55, 5 + peak), (1.5, 1.05, 4 + peak)],
                [(0.0, 0.70, 2 + peak), (1.0, 1.35, 0 + peak)],
            ]
        if sec in ("bridge", "breakdown"):
            return [
                [(0.5, 1.05, 4), (1.75, 0.95, 2)],
                [(0.0, 1.25, 3), (1.5, 0.95, 1)],
                [(0.5, 0.95, 5), (1.5, 1.10, 3)],
                [(0.0, 1.45, 2)],
            ]
        if sec in ("solo", "variation"):
            return [
                [(0.0, 0.45, 0), (0.5, 0.40, 2), (1.0, 0.45, 4), (1.5, 0.65, 3), (2.25, 0.50, 5)],
                [(0.0, 0.50, 4), (0.75, 0.45, 2), (1.5, 0.45, 3), (2.0, 0.70, 1)],
                [(0.0, 0.40, 2), (0.5, 0.40, 4), (1.0, 0.40, 5), (1.5, 0.60, 6), (2.25, 0.55, 4)],
                [(0.0, 0.55, 3), (0.75, 0.45, 2), (1.5, 1.05, 0)],
            ]
        if sec == "outro":
            return [
                [(0.0, 1.00, 2), (1.5, 1.05, 1)],
                [(0.0, 1.50, 0)],
                [(0.5, 0.95, 1), (1.75, 0.90, 0)],
                [(0.0, 1.80, 0)],
            ]
        # Verse (6/8)
        return [
            [(0.0, 0.75, 0), (1.0, 0.50, 1), (1.5, 0.95, 2)],
            [(0.5, 0.70, 1), (1.5, 1.05, 0)],
            [(0.0, 0.65, 1), (0.75, 0.50, 2), (1.5, 0.90, 3)],
            [(0.0, 0.70, 1), (1.0, 1.15, 0)],
        ]

    # 4/4 (and 3/4 / 12/8) rich section-distinct 4-bar phrase bank
    if sec == "intro":
        # Sparse teasing hook fragment with wide breathing space
        intro_bank = [
            [
                [(0.5, 1.10, 0), (2.0, 1.25, 2)],
                [(1.5, 1.10, 1)],
                [(0.5, 0.95, 0), (2.0, 1.15, 3)],
                [(0.0, 1.40, 1)],
            ],
            [
                [(0.0, 1.20, 2), (2.5, 0.95, 1)],
                [(0.5, 1.45, 0)],
                [(0.0, 1.10, 2), (1.5, 0.85, 3)],
                [(0.5, 1.35, 0)],
            ],
            [
                [(1.0, 1.05, 0), (2.5, 1.10, 1)],
                [(0.5, 1.30, 2)],
                [(1.0, 0.95, 1), (2.5, 1.15, 3)],
                [(0.0, 1.45, 0)],
            ],
        ]
        return intro_bank[v_idx]

    if sec in ("pre_chorus", "buildup"):
        # Rising tension staircase climbing steadily toward dominant / upper climax!
        pre_bank = [
            [
                [(0.0, 0.85, 0), (1.0, 0.75, 1), (2.0, 1.05, 2)],
                [(0.0, 0.80, 1), (1.0, 0.75, 2), (2.0, 1.10, 3)],
                [(0.0, 0.60, 2), (0.75, 0.55, 3), (1.5, 0.75, 4), (2.5, 0.95, 4)],
                [(0.0, 0.50, 3), (0.75, 0.50, 4), (1.5, 0.60, 5), (2.5, 1.20, 5)],
            ],
            [
                [(0.5, 0.80, 1), (1.5, 0.75, 2), (2.5, 1.00, 2)],
                [(0.5, 0.80, 2), (1.5, 0.75, 3), (2.5, 1.05, 3)],
                [(0.0, 0.65, 3), (1.0, 0.65, 4), (2.0, 0.70, 4), (3.0, 0.75, 5)],
                [(0.0, 0.55, 4), (1.0, 0.55, 5), (2.0, 1.50, 6)],
            ],
            [
                [(0.0, 0.90, 0), (1.5, 0.80, 2), (2.5, 0.90, 1)],
                [(0.0, 0.85, 2), (1.5, 0.80, 3), (2.5, 0.95, 3)],
                [(0.0, 0.65, 3), (1.0, 0.60, 4), (2.0, 0.65, 5), (3.0, 0.75, 4)],
                [(0.0, 0.50, 4), (0.75, 0.50, 5), (1.5, 1.85, 6)],
            ],
        ]
        return pre_bank[v_idx]

    if sec in ("chorus", "drop"):
        # High-register memorable anthem hook + rhythmic lift! Final Chorus (occ >= 2) lifts peak even higher!
        peak = 2 if occ >= 2 else 0
        if genre == "funk":
            chorus_bank = [
                [
                    [(0.0, 0.45, 2 + peak), (0.75, 0.35, 4 + peak), (1.5, 0.55, 3 + peak), (2.5, 0.85, 5 + peak)],
                    [(0.0, 0.40, 4 + peak), (0.75, 0.35, 2 + peak), (1.5, 0.95, 3 + peak), (3.25, 0.45, 4 + peak)],
                    [(0.0, 0.45, 5 + peak), (0.75, 0.35, 6 + peak), (1.5, 0.60, 4 + peak), (2.5, 0.90, 5 + peak)],
                    [(0.0, 0.45, 3 + peak), (0.75, 0.40, 2 + peak), (1.5, 1.35, 0 + peak)],
                ],
                [
                    [(0.5, 0.40, 4 + peak), (1.25, 0.35, 5 + peak), (2.0, 0.70, 4 + peak), (3.0, 0.60, 2 + peak)],
                    [(0.0, 0.45, 3 + peak), (0.75, 0.40, 4 + peak), (1.5, 1.15, 2 + peak)],
                    [(0.5, 0.40, 5 + peak), (1.25, 0.35, 6 + peak), (2.0, 0.75, 5 + peak), (3.0, 0.65, 4 + peak)],
                    [(0.0, 0.45, 4 + peak), (1.0, 0.45, 2 + peak), (2.0, 1.30, 0 + peak)],
                ],
                [
                    [(0.0, 0.38, 3 + peak), (0.5, 0.35, 5 + peak), (1.5, 0.70, 4 + peak), (2.5, 0.80, 5 + peak)],
                    [(0.25, 0.40, 4 + peak), (1.0, 0.45, 2 + peak), (2.0, 1.10, 3 + peak)],
                    [(0.0, 0.42, 5 + peak), (0.75, 0.38, 6 + peak), (1.5, 0.70, 5 + peak), (2.5, 0.85, 4 + peak)],
                    [(0.5, 0.45, 2 + peak), (1.5, 1.40, 0 + peak)],
                ],
            ]
        elif rock_family:
            chorus_bank = [
                [
                    [(0.0, 0.85, 4 + peak), (1.0, 0.45, 3 + peak), (1.5, 0.95, 4 + peak), (2.5, 1.15, 5 + peak)],
                    [(0.0, 0.75, 4 + peak), (1.0, 0.55, 2 + peak), (2.0, 1.25, 3 + peak)],
                    [(0.0, 0.85, 5 + peak), (1.0, 0.45, 6 + peak), (1.5, 0.95, 5 + peak), (2.5, 1.10, 4 + peak)],
                    [(0.0, 0.65, 3 + peak), (1.0, 0.55, 2 + peak), (2.0, 1.50, 0 + peak)],
                ],
                [
                    [(0.0, 0.55, 2 + peak), (0.75, 0.55, 4 + peak), (1.5, 1.15, 5 + peak), (3.0, 0.75, 4 + peak)],
                    [(0.0, 0.90, 3 + peak), (1.5, 0.65, 2 + peak), (2.5, 1.15, 4 + peak)],
                    [(0.0, 0.55, 4 + peak), (0.75, 0.55, 5 + peak), (1.5, 1.20, 6 + peak), (3.0, 0.75, 5 + peak)],
                    [(0.0, 0.75, 4 + peak), (1.0, 0.65, 2 + peak), (2.0, 1.55, 0 + peak)],
                ],
                [
                    [(0.0, 1.00, 5 + peak), (1.5, 0.55, 4 + peak), (2.25, 0.60, 3 + peak), (3.0, 0.80, 4 + peak)],
                    [(0.0, 1.25, 2 + peak), (2.0, 0.70, 3 + peak), (3.0, 0.80, 4 + peak)],
                    [(0.0, 1.00, 6 + peak), (1.5, 0.55, 5 + peak), (2.25, 0.60, 4 + peak), (3.0, 0.80, 3 + peak)],
                    [(0.0, 1.55, 2 + peak), (2.0, 1.45, 0 + peak)],
                ],
            ]
        else:
            chorus_bank = [
                [
                    [(0.0, 0.90, 4 + peak), (1.0, 0.55, 5 + peak), (1.75, 0.95, 4 + peak), (3.0, 0.80, 2 + peak)],
                    [(0.0, 1.15, 3 + peak), (1.5, 0.70, 4 + peak), (2.5, 1.10, 2 + peak)],
                    [(0.0, 0.90, 5 + peak), (1.0, 0.55, 6 + peak), (1.75, 0.95, 5 + peak), (3.0, 0.80, 4 + peak)],
                    [(0.0, 0.85, 3 + peak), (1.25, 0.65, 2 + peak), (2.25, 1.45, 0 + peak)],
                ],
                [
                    [(0.5, 0.85, 3 + peak), (1.5, 0.65, 5 + peak), (2.5, 1.15, 4 + peak)],
                    [(0.0, 0.75, 4 + peak), (1.0, 0.70, 3 + peak), (2.0, 1.25, 2 + peak)],
                    [(0.5, 0.85, 4 + peak), (1.5, 0.65, 6 + peak), (2.5, 1.20, 5 + peak)],
                    [(0.0, 0.80, 4 + peak), (1.0, 0.70, 2 + peak), (2.0, 1.50, 0 + peak)],
                ],
                [
                    [(0.0, 1.15, 5 + peak), (1.5, 0.60, 4 + peak), (2.5, 1.05, 3 + peak)],
                    [(0.5, 0.80, 4 + peak), (1.5, 1.35, 2 + peak)],
                    [(0.0, 1.15, 6 + peak), (1.5, 0.60, 5 + peak), (2.5, 1.10, 4 + peak)],
                    [(0.0, 0.75, 3 + peak), (1.0, 1.65, 0 + peak)],
                ],
            ]
        return chorus_bank[v_idx]

    if sec in ("bridge", "breakdown"):
        # Fresh melodic/harmonic contour departure: arching / descending long-tone lyricism!
        bridge_bank = [
            [
                [(0.5, 1.35, 5), (2.25, 1.25, 3)],
                [(0.0, 1.45, 4), (2.0, 1.10, 1)],
                [(0.5, 1.20, 6), (2.0, 0.85, 4), (3.0, 0.80, 3)],
                [(0.0, 1.85, 2)],
            ],
            [
                [(0.0, 1.50, 4), (2.0, 0.90, 5), (3.0, 0.85, 3)],
                [(0.5, 1.40, 2), (2.5, 1.10, 1)],
                [(0.0, 1.35, 5), (1.75, 0.90, 3), (3.0, 0.85, 2)],
                [(0.5, 1.90, 3)],
            ],
            [
                [(1.0, 1.20, 5), (2.5, 1.25, 4)],
                [(0.0, 1.30, 3), (1.75, 1.35, 1)],
                [(1.0, 1.15, 4), (2.5, 1.20, 6)],
                [(0.0, 1.75, 4)],
            ],
        ]
        return bridge_bank[v_idx]

    if sec in ("solo", "variation"):
        # Virtuosic wide-leap + syncopated expressive solo phrases!
        solo_bank = [
            [
                [(0.0, 0.45, 0), (0.5, 0.35, 2), (1.0, 0.45, 4), (1.5, 0.75, 6), (2.5, 0.40, 5), (3.0, 0.40, 4), (3.5, 0.40, 3)],
                [(0.0, 0.85, 5), (1.0, 0.35, 3), (1.5, 0.40, 4), (2.0, 0.40, 2), (2.5, 0.95, 1)],
                [(0.0, 0.35, 2), (0.5, 0.35, 4), (1.0, 0.35, 5), (1.5, 0.45, 7), (2.25, 0.65, 6), (3.0, 0.40, 5), (3.5, 0.40, 4)],
                [(0.0, 0.55, 6), (0.75, 0.45, 4), (1.5, 0.45, 2), (2.25, 1.35, 0)],
            ],
            [
                [(0.25, 0.40, 2), (0.75, 0.45, 5), (1.5, 0.65, 4), (2.25, 0.35, 3), (2.75, 0.45, 5), (3.5, 0.40, 6)],
                [(0.0, 0.95, 7), (1.25, 0.40, 5), (1.75, 0.45, 4), (2.5, 0.90, 2)],
                [(0.0, 0.40, 1), (0.5, 0.35, 3), (1.0, 0.35, 5), (1.5, 0.75, 6), (2.5, 0.40, 7), (3.0, 0.40, 5), (3.5, 0.40, 4)],
                [(0.0, 0.65, 5), (1.0, 0.45, 3), (1.75, 0.45, 2), (2.5, 1.25, 0)],
            ],
            [
                [(0.0, 0.55, 4), (0.75, 0.35, 6), (1.25, 0.35, 5), (1.75, 0.70, 3), (2.75, 0.45, 4), (3.25, 0.55, 5)],
                [(0.0, 0.40, 6), (0.5, 0.40, 4), (1.0, 0.50, 2), (1.75, 1.05, 3)],
                [(0.0, 0.35, 3), (0.5, 0.35, 5), (1.0, 0.35, 6), (1.5, 0.80, 7), (2.5, 0.45, 6), (3.25, 0.55, 4)],
                [(0.0, 0.50, 3), (0.75, 0.45, 1), (1.5, 1.55, 0)],
            ],
        ]
        return solo_bank[v_idx]

    if sec == "outro":
        # Resolving motif fade descending warmly to tonic with spacious negative space
        return [
            [(0.0, 1.10, 3), (1.5, 0.95, 2), (2.75, 0.95, 1)],
            [(0.0, 1.75, 0)],
            [(0.5, 1.10, 2), (2.0, 1.15, 1)],
            [(0.0, 2.20, 0)],
        ]

    # Verse: conversational lower-mid storytelling motif + breathing rests (V2 adds ornamental variation!)
    if genre == "funk":
        verse_bank = [
            [
                [(0.0, 0.45, 0), (0.75, 0.35, 1), (1.5, 0.50, 2), (2.5, 0.55, 1)],
                [(0.5, 0.40, 0), (1.5, 0.85, 0)],
                [(0.0, 0.45, 1), (0.75, 0.35, 2), (1.5, 0.55, 3), (2.5, 0.45, 2), (3.25, 0.40, 1)],
                [(0.0, 0.95, 0)],
            ],
            [
                [(0.5, 0.40, 0), (1.25, 0.35, 2), (2.0, 0.55, 1), (3.0, 0.45, 0)],
                [(0.5, 0.45, 1), (1.5, 0.90, 0)],
                [(0.5, 0.40, 2), (1.25, 0.35, 3), (2.0, 0.60, 2), (3.0, 0.50, 1)],
                [(0.5, 1.05, 0)],
            ],
            [
                [(0.0, 0.40, 0), (0.75, 0.40, 2), (1.75, 0.55, 1), (2.75, 0.50, 0)],
                [(0.5, 0.95, 1)],
                [(0.0, 0.40, 1), (0.75, 0.40, 3), (1.75, 0.55, 2), (2.75, 0.45, 1)],
                [(0.0, 1.10, 0)],
            ],
        ]
    elif genre == "g_funk":
        verse_bank = [
            [
                [(0.0, 0.95, 0), (1.25, 0.55, 1), (2.0, 0.85, 2)],
                [(0.5, 0.70, 1), (1.5, 1.05, 0)],
                [(0.0, 0.80, 1), (1.0, 0.55, 2), (1.75, 0.95, 3), (3.0, 0.60, 2)],
                [(0.5, 1.25, 0)],
            ],
            [
                [(0.5, 0.85, 1), (1.5, 0.65, 2), (2.5, 0.90, 1)],
                [(0.0, 1.20, 0)],
                [(0.5, 0.80, 2), (1.5, 0.65, 3), (2.5, 0.85, 2)],
                [(0.0, 0.65, 1), (1.0, 1.20, 0)],
            ],
            [
                [(0.0, 0.85, 0), (1.0, 0.65, 2), (2.0, 0.90, 1)],
                [(0.5, 0.70, 2), (1.5, 1.10, 0)],
                [(0.0, 0.85, 1), (1.25, 0.60, 3), (2.25, 0.90, 2)],
                [(0.5, 1.30, 0)],
            ],
        ]
    elif genre in ("ethio_jazz", "ethiopian_traditional", "eskista", "tezeta_6_8"):
        verse_bank = [
            [
                [(0.0, 0.85, 0), (1.0, 0.70, 2), (2.0, 1.05, 3)],
                [(0.0, 1.50, 2)],  # Half-step sigh + 2-beat breath rest!
                [(0.5, 0.75, 3), (1.5, 0.80, 2), (2.5, 0.70, 1)],
                [(0.0, 1.65, 0)],
            ],
            [
                [(0.5, 0.85, 0), (1.5, 0.75, 3), (2.5, 0.95, 2)],
                [(0.0, 1.40, 1)],
                [(0.5, 0.80, 2), (1.5, 0.85, 4), (2.75, 0.75, 3)],
                [(0.0, 1.60, 0)],
            ],
            [
                [(0.0, 0.95, 0), (1.25, 0.70, 1), (2.25, 1.05, 3)],
                [(0.5, 1.35, 2)],
                [(0.0, 0.80, 3), (1.0, 0.75, 1), (2.0, 0.95, 2)],
                [(0.0, 1.60, 0)],
            ],
        ]
    else:
        verse_bank = [
            [
                [(0.0, 0.70, 0), (0.75, 0.55, 1), (1.5, 0.85, 2), (2.5, 0.65, 1)],
                [(0.5, 0.70, 1), (1.5, 1.05, 0)],
                [(0.0, 0.65, 1), (0.75, 0.55, 2), (1.5, 0.85, 3), (2.5, 0.75, 2)],
                [(0.0, 0.65, 1), (1.0, 1.25, 0)],
            ],
            [
                [(0.5, 0.75, 0), (1.5, 0.65, 2), (2.5, 0.85, 1)],
                [(0.0, 0.60, 0), (1.0, 1.15, 1)],
                [(0.5, 0.70, 1), (1.5, 0.65, 3), (2.5, 0.80, 2), (3.5, 0.40, 1)],
                [(0.0, 1.35, 0)],
            ],
            [
                [(0.0, 0.80, 1), (1.0, 0.55, 0), (1.75, 0.80, 2), (2.75, 0.65, 1)],
                [(0.5, 1.15, 0)],
                [(0.0, 0.75, 2), (1.0, 0.55, 1), (1.75, 0.85, 3), (2.75, 0.65, 2)],
                [(0.5, 1.25, 0)],
            ],
        ]

    bars4 = [list(b) for b in verse_bank[v_idx]]
    if occ >= 1:
        # Verse 2+: add ornamental passing turn & syncopated pickup so V2 evolves beyond V1!
        if len(bars4[0]) < 5:
            bars4[0].append((3.5, 0.38, bars4[0][-1][2] + 1))
        if len(bars4[2]) >= 2:
            b2_last = bars4[2][-1]
            bars4[2] = [(b, d, dl + (1 if idx == 1 else 0)) for idx, (b, d, dl) in enumerate(bars4[2])]
            if b2_last[0] < 3.25:
                bars4[2].append((3.5, 0.35, max(0, b2_last[2] - 1)))
    return bars4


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
    pattern_hint: Optional[str] = None,
    runtime_spec: Optional[Dict[str, Any]] = None,
    custom_scale_intervals: Optional[Sequence[int]] = None,
    section_occurrence: int = 0,
    is_duet_mode: bool = False,
    song_seed: Optional[int] = None,
    bar_tensions: Optional[Sequence[float]] = None,
    is_countermelody: bool = False,
) -> List[PhraseNote]:
    """Compose a seeded, section-distinct 4/8-bar melody with Duet call-and-response or orchestral countermelody."""
    g = normalize_genre(genre)
    sec = str(section_type or "verse").strip().lower()
    occ = max(0, int(section_occurrence))
    spec = _resolve_pack_spec(genre, runtime_spec)
    hint = _norm_hint(pattern_hint)
    _arch_dict, _drum_accents, motif_family = _extract_archetype_info(spec)
    rock_family = _is_rock_family(g, spec)
    is_orchestral_genre = g in ("cinematic", "classical", "orchestral", "film_score")
    tpb = clock.ticks_per_beat
    bar_ticks = clock.ticks_per_bar
    max_b = clock.beats_per_bar
    bd_set = set(breakdown_bars)
    scale_pool = _scale_for_melody(
        genre,
        key,
        mode,
        octave,
        custom_scale_intervals=custom_scale_intervals,
        runtime_spec=spec,
    )

    sec_vel_shift = {
        "intro": -12,
        "verse": -2 if occ == 0 else 2,
        "pre_chorus": 4,
        "buildup": 6,
        "chorus": 10 + (5 if occ >= 2 else 0),
        "drop": 11,
        "bridge": 1,
        "breakdown": -8,
        "solo": 9,
        "outro": -10,
    }.get(sec, 0)
    base_vel = max(50, min(116, int(82 * (0.74 + 0.30 * max(0.3, energy))) + sec_vel_shift))

    is_chorus = sec in ("chorus", "drop")
    # Orchestral pieces weave theme + countermelody simultaneously instead of pop 2-bar duet trading!
    use_orch_countermelody = is_orchestral_genre and (is_countermelody or (total_lead_tracks >= 2 and lead_slot_index >= 1))
    is_duet_active = (is_duet_mode or total_lead_tracks >= 2) and not is_orchestral_genre
    is_voice_b = is_duet_active and (lead_slot_index % 2 == 1)

    want_slide = (
        g in ("g_funk", "ethio_jazz", "ethiopian_traditional", "tezeta_6_8")
        or rock_family
        or sec in ("solo", "variation")
        or any(
            tok in f"{hint} {motif_family}"
            for tok in ("whine", "portamento", "talkbox", "whistle", "bend", "legato", "wide_leap", "riff")
        )
    )

    # Song-stable seeded RNG so Chorus 1 -> Chorus 2 -> Final Chorus recall & elevate the same song hook
    effective_song_seed = int(song_seed) if song_seed is not None else rng.randint(1, 2**30)
    sec_salt = {
        "intro": 11,
        "verse": 23,
        "pre_chorus": 37,
        "buildup": 41,
        "chorus": 53,
        "drop": 59,
        "bridge": 71,
        "breakdown": 79,
        "solo": 97,
        "variation": 101,
        "outro": 113,
    }.get(sec, 23)
    song_rng = random.Random(effective_song_seed ^ (sec_salt * 2654435761))

    eff_hint = f"{hint} countermelody".strip() if use_orch_countermelody else hint
    phrase_bars = _build_section_motif_bars(
        sec=sec,
        genre=g,
        hint=eff_hint,
        rock_family=rock_family,
        max_b=max_b,
        song_rng=song_rng,
        occ=occ,
        motif_family=motif_family,
        is_duet=is_duet_active,
    )

    # Distinct register anchor per section so Chorus soars well above Verse, Bridge contrasts, Solo spans wide!
    if g == "g_funk":
        # Enforce strict warm singing range: MIDI 72..84 (non-solo), <= 86 (Solo climax)
        max_gfunk_midi = 86 if sec in ("solo", "variation") else 84
        gfunk_pool = [p for p in scale_pool if 72 <= p <= max_gfunk_midi]
        if gfunk_pool:
            scale_pool = gfunk_pool
        pool_len = len(scale_pool)
        gfunk_anchor_map = {
            "intro": 0,
            "verse": 0,
            "pre_chorus": 1,
            "buildup": 1,
            "chorus": 2,
            "drop": 2,
            "bridge": 1,
            "breakdown": 1,
            "solo": 1,
            "variation": 1,
            "outro": 0,
        }
        base_anchor = gfunk_anchor_map.get(sec, 0)
        duet_register_offset = 1 if (is_voice_b and not is_chorus) else 0
        anchor_idx = min(max(0, pool_len - 3), max(0, base_anchor + duet_register_offset))
    else:
        pool_len = len(scale_pool)
        sec_anchor_map = {
            "intro": 1,
            "verse": 1,
            "pre_chorus": 2,
            "buildup": 2,
            "chorus": 4 + (1 if occ >= 2 else 0),
            "drop": 4,
            "bridge": 3,
            "breakdown": 2,
            "solo": 3,
            "variation": 3,
            "outro": 1,
        }
        base_anchor = sec_anchor_map.get(sec, 1)
        # In Duet non-chorus trading, give Voice B a distinct complementary register offset (+1 step)
        duet_register_offset = 1 if (is_voice_b and not is_chorus) else 0
        anchor_idx = min(max(0, pool_len - 5), max(0, base_anchor + duet_register_offset))

    notes: List[PhraseNote] = []
    solo_half = max(1, bars // 2)
    prev_lead_pitch: Optional[int] = None
    prev_lead_end_tick: int = -1

    for b_off in range(bars):
        abs_bar = section_start_bar + b_off
        if abs_bar in bd_set:
            continue

        # Duet trading: Voice A & Voice B alternate 2-bar call-and-response in Verses/Bridge/Solo,
        # and harmonize TOGETHER in Chorus / Final Chorus / Pre-Chorus!
        if is_duet_active and not is_chorus and sec not in ("pre_chorus", "buildup"):
            pair_idx = (b_off // 2) % 2  # 0 = bars 1-2 (Voice A), 1 = bars 3-4 (Voice B)
            if pair_idx != (lead_slot_index % 2):
                continue

        # G-Funk Verse 2+ breathing: bars 2, 4, 8 active (skip bar 6 = b_off 5 for 62.5% rest!)
        if g == "g_funk" and not is_duet_active and sec == "verse" and occ >= 1 and b_off == 5:
            continue

        # G-Funk Outro: farewell sigh ONLY on bar 0, silence on bars 1+
        if g == "g_funk" and not is_duet_active and sec == "outro" and b_off >= 1:
            continue

        phase4 = b_off % 4
        b_start = section_start_tick + b_off * bar_ticks
        chord_pcs = set(bar_chord_pcs[min(b_off, len(bar_chord_pcs) - 1)])
        chord_tones = [p for p in scale_pool if (p % 12) in chord_pcs] or scale_pool

        cells = list(phrase_bars[phase4])
        if not cells:
            continue

        # Spotlight Solo climbs into soaring climax in second half (+2 scale steps + dynamic velocity lift)!
        is_solo_sec = sec in ("solo", "variation")
        if is_solo_sec and bars >= 2:
            second_half_lift = 2 if b_off >= solo_half else 0
            solo_vel_lift = 6 if b_off < solo_half else (10 + int(6 * ((b_off - solo_half) / float(max(1, bars - solo_half - 1)))))
            # Dedicated G-Funk Spotlight Solo Half 2 enrichment: 3-4 soaring high notes/bar!
            if g == "g_funk" and b_off >= solo_half and len(cells) < 3 and max_b >= 3.5:
                last_b, last_d, last_delta = cells[-1]
                cells[-1] = (last_b, min(last_d, 0.90), last_delta)
                cells.append((3.0, 0.85, last_delta + 1))
        else:
            second_half_lift = 1 if (b_off >= 4 and sec in ("verse", "chorus", "pre_chorus")) else 0
            solo_vel_lift = 0

        # Outro gentle taper across bars
        outro_vel_drop = int(12 * (b_off / float(max(1, bars - 1)))) if sec == "outro" else 0
        bar_t = (
            max(0.0, min(1.0, float(bar_tensions[min(b_off, len(bar_tensions) - 1)])))
            if bar_tensions
            else energy
        )
        t_vel_delta = int(round((bar_t - 0.5) * (32 if is_orchestral_genre else 22))) if bar_tensions else 0
        t_reg_lift = (2 if bar_t >= 0.82 else (1 if bar_t >= 0.68 else 0)) if (bar_tensions and g != "g_funk") else 0

        if density < 0.35 and len(cells) > 1 and not is_solo_sec:
            cells = cells[:1]
        elif density < 0.48 and len(cells) > 2 and not is_solo_sec:
            cells = cells[:2]
        elif (density > 0.78 or (bar_tensions and bar_t >= 0.82)) and len(cells) < 5 and g != "g_funk" and max_b >= 3.5:
            # High density / climax tension adds a tasteful diatonic passing/ornamental note in open gaps
            last_b, last_d, last_delta = cells[-1]
            if last_b + 0.5 < max_b - 0.25 and last_d >= 1.1:
                cells[-1] = (last_b, round(last_d * 0.55, 2), last_delta)
                cells.append((round(last_b + last_d * 0.55, 2), round(last_d * 0.45, 2), last_delta + 1))

        bar_had_glide = False
        for c_i, (beat, dur_b, delta) in enumerate(cells):
            if beat >= max_b - 1e-4:
                continue

            # Duet Chorus/Pre-Chorus harmony: Voice B sings a lush diatonic 3rd below (or above if low) Voice A!
            if is_voice_b and (is_chorus or sec in ("pre_chorus", "buildup")):
                raw_idx = anchor_idx + second_half_lift + t_reg_lift + delta
                harm_idx = raw_idx - 2 if raw_idx >= 2 else min(pool_len - 1, raw_idx + 2)
                target_idx = max(0, min(pool_len - 1, harm_idx))
                pitch = scale_pool[target_idx]
            else:
                target_idx = max(0, min(pool_len - 1, anchor_idx + second_half_lift + t_reg_lift + delta))
                candidate = scale_pool[target_idx]
                # Snap phrase entry & cadential endings to nearest chord tone (within 4 semitones so register lift holds!)
                if c_i == 0 or (phase4 in (1, 3) and c_i == len(cells) - 1):
                    near_ct = min(chord_tones, key=lambda p: abs(p - candidate))
                    pitch = near_ct if abs(near_ct - candidate) <= 4 else candidate
                else:
                    pitch = candidate

            # Belt-and-suspenders G-Funk guard: zero consecutive tritone leaps (abs(dp) == 6) & strict register cap
            if g == "g_funk":
                max_cap = 86 if is_solo_sec else 84
                if pitch > max_cap or pitch < 72:
                    in_rng = [p for p in scale_pool if 72 <= p <= max_cap]
                    if in_rng:
                        pitch = min(in_rng, key=lambda p: abs(p - pitch))
                if prev_lead_pitch is not None and abs(pitch - prev_lead_pitch) % 12 == 6:
                    safe_cands = [
                        p for p in scale_pool
                        if 72 <= p <= max_cap and abs(p - prev_lead_pitch) % 12 != 6
                    ]
                    if safe_cands:
                        pitch = min(safe_cands, key=lambda p: abs(p - pitch))

            st = clock.resolve_tick(b_start, beat, role="lead", jitter=True)
            arch = 6 if (c_i == len(cells) // 2) else (-4 if c_i == len(cells) - 1 else 2)
            duet_vel_adj = -5 if (is_voice_b and is_chorus) else 0
            if g == "g_funk":
                # Floating silky G-Funk lead dynamics: 64..78 (Solo climax <= 82 — never piercing 97!)
                gfunk_sec_vel = {
                    "intro": 66,
                    "verse": 69 if occ == 0 else 71,
                    "pre_chorus": 72,
                    "buildup": 73,
                    "chorus": 75 + (2 if occ >= 2 else 0),
                    "drop": 76,
                    "bridge": 71,
                    "breakdown": 68,
                    "solo": 73 if b_off < solo_half else 79,
                    "variation": 74,
                    "outro": 66,
                }.get(sec, 71)
                gfunk_arch = 2 if (c_i == len(cells) // 2) else (-2 if c_i == len(cells) - 1 else 0)
                gfunk_max = 82 if (is_solo_sec or (is_chorus and occ >= 2)) else 78
                vel = max(64, min(gfunk_max, gfunk_sec_vel + gfunk_arch + duet_vel_adj + rng.randint(-2, 2)))
            else:
                vel = max(44, min(126, base_vel + arch + solo_vel_lift + duet_vel_adj + t_vel_delta - outro_vel_drop + rng.randint(-3, 3)))
            dur_ticks = max(95, int(dur_b * tpb))

            # Clean & minimal G-Funk portamento glides (at most 1 genuine legato glide per active bar!)
            if g == "g_funk" and want_slide:
                slide = 0
                if not bar_had_glide and dur_b >= 0.75:
                    if (
                        prev_lead_pitch is not None
                        and 1 <= abs(prev_lead_pitch - pitch) <= 5
                        and (st - prev_lead_end_tick) <= int(1.5 * tpb)
                    ):
                        slide = max(-2, min(2, prev_lead_pitch - pitch))
                        bar_had_glide = True
                    elif c_i == 0 and (is_chorus or is_solo_sec):
                        slide = -2
                        bar_had_glide = True
            else:
                slide = -2 if (want_slide and ((c_i == 0 and phase4 in (0, 2)) or (is_solo_sec and c_i in (0, 2)))) else 0

            prev_lead_pitch = pitch
            prev_lead_end_tick = st + dur_ticks

            notes.append(
                PhraseNote(
                    pitch=pitch,
                    start_tick=st,
                    duration_ticks=dur_ticks,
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


# =============================================================================
# 5. MELODIC ORCHESTRAL TIMPANI (GM 47) & CRESCENDO ROLL COMPOSER
# =============================================================================

def compose_timpani_section(
    *,
    key: str,
    clock: MasterGrooveClock,
    section_start_tick: int,
    section_start_bar: int,
    bars: int,
    bar_root_pcs: Sequence[int],
    energy: float,
    density: float,
    channel: int,
    section_type: str,
    cue_types_by_bar: Optional[Dict[int, List[Tuple[str, float]]]] = None,
    bar_tensions: Optional[Sequence[float]] = None,
    rng: Optional[random.Random] = None,
) -> List[PhraseNote]:
    """Compose tuned orchestral Timpani (GM Program 47) on a melodic channel.

    Uses ``instrument_ranges.get_timpani_pitches(key)`` + per-bar chord roots
    clamped into the authentic concert timpani register (D2..C4, MIDI 38..60),
    generating authoritative orchestral punctuations, dramatic crescendo rolls
    on ``build`` cues, thunderous tonic impacts on ``drop`` cues, and crisp
    cadential figures on ``fill`` cues.
    """
    from .instrument_ranges import get_timpani_pitches

    r = rng or random.Random(47)
    sec = str(section_type or "verse").strip().lower()
    tpb = clock.ticks_per_beat
    bar_ticks = clock.ticks_per_bar
    max_b = clock.beats_per_bar
    cues_map = cue_types_by_bar or {}

    tuned_pitches = get_timpani_pitches(key)  # sorted MIDI pitches in [38, 60]
    tonic_pitch = tuned_pitches[0]
    dom_pitch = tuned_pitches[-1] if len(tuned_pitches) >= 2 else min(60, tonic_pitch + 7)

    def _nearest_timpani_pitch(pc: int) -> int:
        # Prefer exact chord root pitch inside [38, 60]; else nearest tuned kettle
        for octave_base in (36, 48):
            cand = octave_base + (pc % 12)
            if 38 <= cand <= 60:
                return cand
        return min(tuned_pitches, key=lambda p: abs((p % 12) - (pc % 12)))

    notes: List[PhraseNote] = []
    for b_off in range(bars):
        abs_bar = section_start_bar + b_off
        phase4 = b_off % 4
        b_start = section_start_tick + b_off * bar_ticks
        bar_t = (
            max(0.0, min(1.0, float(bar_tensions[min(b_off, len(bar_tensions) - 1)])))
            if bar_tensions
            else energy
        )
        root_pc = bar_root_pcs[min(b_off, len(bar_root_pcs) - 1)] if bar_root_pcs else (tonic_pitch % 12)
        bar_tonic = _nearest_timpani_pitch(root_pc)
        bar_dom = _nearest_timpani_pitch((root_pc + 7) % 12)
        if bar_dom == bar_tonic:
            bar_dom = dom_pitch

        bar_cues = cues_map.get(abs_bar, [])
        cue_kinds = {ck for ck, _ in bar_cues}

        if "breakdown" in cue_kinds:
            # Hushed single soft roll or low tonic pulse
            st = clock.resolve_tick(b_start, 0.0, role="pad", jitter=False)
            notes.append(
                PhraseNote(bar_tonic, st, max(120, int(0.85 * tpb)), max(42, min(68, int(52 + bar_t * 16))), channel, abs_bar, 0.0, True)
            )
            continue

        base_vel = max(46, min(122, int(round(58 + bar_t * 46 + (energy - 0.5) * 18))))

        if "build" in cue_kinds:
            intensity = max((ci for ck, ci in bar_cues if ck == "build"), default=0.75)
            # Authentic orchestral timpani crescendo roll (16th-note tremolo rising into next downbeat!)
            n_steps = max(8, int(round(max_b * 4)))
            roll_start = 0 if (bar_t >= 0.65 or intensity >= 0.70) else n_steps // 2
            span = max(1, n_steps - roll_start - 1)
            for s_i in range(roll_start, n_steps):
                beat = s_i * 0.25
                if beat >= max_b - 1e-4:
                    break
                frac = (s_i - roll_start) / float(span)
                roll_pitch = bar_dom if s_i >= n_steps - 4 else bar_tonic
                v = max(44, min(125, int(round((46 + frac * 72) * (0.78 + 0.28 * intensity)))))
                st = clock.resolve_tick(b_start, beat, role="bass", jitter=False)
                notes.append(
                    PhraseNote(roll_pitch, st, max(55, int(0.22 * tpb)), v, channel, abs_bar, beat, is_accent=(s_i == n_steps - 1))
                )
            continue

        if "drop" in cue_kinds:
            intensity = max((ci for ck, ci in bar_cues if ck == "drop"), default=0.85)
            st0 = clock.resolve_tick(b_start, 0.0, role="bass", jitter=False)
            impact_v = max(96, min(127, int(round(108 + 18 * intensity))))
            notes.append(PhraseNote(bar_tonic, st0, max(180, int(0.85 * tpb)), impact_v, channel, abs_bar, 0.0, True, True, False, True))
            if max_b >= 2.5:
                st2 = clock.resolve_tick(b_start, 2.0, role="bass", jitter=False)
                notes.append(PhraseNote(bar_dom, st2, max(140, int(0.55 * tpb)), max(78, impact_v - 14), channel, abs_bar, 2.0))
            if max_b >= 3.75:
                st35 = clock.resolve_tick(b_start, 3.5, role="bass", jitter=False)
                notes.append(PhraseNote(bar_dom, st35, max(110, int(0.40 * tpb)), max(74, impact_v - 18), channel, abs_bar, 3.5))
            continue

        if "fill" in cue_kinds:
            intensity = max((ci for ck, ci in bar_cues if ck == "fill"), default=0.70)
            fill_hits = [(0.0, bar_tonic, 0.75, 4), (2.0, bar_dom, 0.45, 2), (2.5, bar_tonic, 0.40, 4), (3.0, bar_dom, 0.30, 8), (3.5, bar_dom, 0.25, 12)]
            for beat, pitch, dur_b, vd in fill_hits:
                if beat >= max_b - 1e-4:
                    break
                st = clock.resolve_tick(b_start, beat, role="bass", jitter=False)
                v = max(52, min(124, int(round((base_vel + vd) * (0.80 + 0.25 * intensity)))))
                notes.append(PhraseNote(pitch, st, max(80, int(dur_b * tpb)), v, channel, abs_bar, beat, is_accent=(beat == 0.0)))
            continue

        # Standard section-aware & tension-aware orchestral timpani punctuation
        hits: List[Tuple[float, int, float, int]] = []
        if sec in ("intro", "outro"):
            if phase4 in (0, 2) or bar_t >= 0.45:
                hits = [(0.0, bar_tonic, 0.90, -8)]
        elif sec in ("buildup", "pre_chorus"):
            if b_off == bars - 1 and max_b >= 3.0:
                # Bar-end orchestral crescendo roll into climax!
                for s_i in range(8):
                    beat = 2.0 + s_i * 0.25
                    if beat < max_b - 1e-4:
                        hits.append((beat, bar_dom, 0.22, -6 + s_i * 4))
                hits.insert(0, (0.0, bar_tonic, 0.85, 2))
            else:
                hits = [(0.0, bar_tonic, 0.80, 0), (2.0, bar_dom, 0.65, -4)]
                if density >= 0.60 and max_b >= 3.75:
                    hits.append((3.5, bar_dom, 0.38, 2))
        elif sec in ("chorus", "drop") or bar_t >= 0.72:
            # Bold heroic orchestral timpani accents
            if phase4 % 2 == 0:
                hits = [(0.0, bar_tonic, 0.75, 10), (1.5, bar_dom, 0.42, 0), (2.0, bar_tonic, 0.65, 6), (3.5, bar_dom, 0.38, 4)]
            else:
                hits = [(0.0, bar_tonic, 0.75, 10), (2.0, bar_dom, 0.60, 4), (3.0, bar_tonic, 0.45, 6), (3.5, bar_dom, 0.35, 8)]
            if phase4 == 3 and max_b >= 3.75 and (bar_t >= 0.75 or density >= 0.70):
                # Short 16th-note cadential roll on beat 4
                hits = [h for h in hits if h[0] < 3.0] + [
                    (3.0, bar_dom, 0.22, 2),
                    (3.25, bar_dom, 0.22, 6),
                    (3.5, bar_dom, 0.22, 10),
                    (3.75, bar_dom, 0.22, 14),
                ]
        else:
            # Verse / Exposition / Bridge: tasteful orchestral punctuation
            if density < 0.40:
                hits = [(0.0, bar_tonic, 0.85, -4)] if phase4 % 2 == 0 else []
            else:
                hits = [(0.0, bar_tonic, 0.80, 0)]
                if phase4 in (1, 3) and max_b >= 3.0:
                    hits.append((2.0, bar_dom, 0.65, -4))
                if phase4 == 3 and density >= 0.65 and max_b >= 3.75:
                    hits.append((3.5, bar_dom, 0.38, 2))

        for h_i, (beat, pitch, dur_b, vd) in enumerate(hits):
            if beat < 0.0 or beat >= max_b - 1e-4:
                continue
            st = clock.resolve_tick(b_start, beat, role="bass", jitter=False)
            v = max(40, min(125, base_vel + vd + r.randint(-2, 2)))
            notes.append(
                PhraseNote(
                    pitch=pitch,
                    start_tick=st,
                    duration_ticks=max(55, int(dur_b * tpb)),
                    velocity=v,
                    channel=channel,
                    bar_1based=abs_bar,
                    beat_in_bar=beat,
                    is_accent=(h_i == 0),
                    is_chord_change=(h_i == 0),
                )
            )

    return notes


__all__ = [
    "PhraseNote",
    "compose_drum_section",
    "compose_bass_section",
    "compose_harmony_section",
    "compose_melody_section",
    "compose_timpani_section",
]
