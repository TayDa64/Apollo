"""Orchestration Continuity & Dead-Air Elimination Test Suite.

Verifies:
1. Pure-Python ``audit_midi_continuity`` detects multi-bar full-ensemble silence
   while preserving intentional call-and-response rests on individual lead tracks.
2. Exact regression for the Ethio-Jazz 6/8 vs 4/4 section-boundary dead-air bug
   (when ``ScorePlanV1`` omits ``time_signature`` and flows through
   ``score_plan_to_performance_score`` -> ``Arrangement`` -> ``MidiGenerator``).
3. Zero full-ensemble dead-air gaps (> 2.5 beats) across ``ethio_jazz``, ``rnb``,
   ``g_funk``, ``trap_soul``, ``lofi``, and ``boom_bap`` including ``intro``,
   ``verse``, ``chorus``, ``breakdown``, ``bridge``, and ``outro`` sections.
4. Tasteful musical-anchor protection when LLM ``activation`` rules silence all
   anchor tracks in a breakdown/bridge/outro, while preserving valid per-track mutes
   and Ethiopian *qenet* pitch purity.
5. ``Arranger.create_arrangement`` section tick alignment for non-4/4 meters (6/8, 12/8).
"""

from __future__ import annotations

from typing import Any, Dict, List, Optional

import mido
import pytest

from multimodal_gen.arranger import Arrangement, Arranger, SectionConfig, SectionType, SongSection
from multimodal_gen.ethiopian_sot import qenet_pitch_classes
from multimodal_gen.midi_generator import MidiGenerator
from multimodal_gen.prompt_parser import PromptParser
from multimodal_gen.score_plan_adapter import (
    build_arrangement_from_plan,
    score_plan_to_parsed_prompt,
    score_plan_to_performance_score,
)
from multimodal_gen.score_plan_binder import audit_midi_continuity, generate_score_plan_midi
from multimodal_gen.utils import bars_to_ticks


def _make_simple_midi(
    track_note_spans: List[List[tuple[float, float, int]]],
    *,
    time_signature: tuple[int, int] = (4, 4),
    tpb: int = 480,
) -> mido.MidiFile:
    mid = mido.MidiFile(ticks_per_beat=tpb)
    meta = mido.MidiTrack()
    meta.append(
        mido.MetaMessage(
            "time_signature",
            numerator=time_signature[0],
            denominator=time_signature[1],
            time=0,
        )
    )
    mid.tracks.append(meta)

    for idx, spans in enumerate(track_note_spans):
        tr = mido.MidiTrack()
        tr.name = f"Track {idx + 1}"
        events: List[tuple[int, int, str, int]] = []
        for s_beat, e_beat, pitch in spans:
            s_t = int(round(s_beat * tpb))
            e_t = max(s_t + 1, int(round(e_beat * tpb)))
            events.append((s_t, 1, "note_on", pitch))
            events.append((e_t, 0, "note_off", pitch))
        events.sort(key=lambda ev: (ev[0], ev[1]))
        prev_t = 0
        for tick, _ord, etype, pitch in events:
            delta = max(0, tick - prev_t)
            prev_t = tick
            if etype == "note_on":
                tr.append(mido.Message("note_on", channel=idx % 8, note=pitch, velocity=80, time=delta))
            else:
                tr.append(mido.Message("note_off", channel=idx % 8, note=pitch, velocity=0, time=delta))
        mid.tracks.append(tr)
    return mid


def _build_full_arc_plan(
    genre: str,
    *,
    bpm: float = 96.0,
    key: str = "C",
    mode: str = "minor",
    time_signature: Optional[List[int]] = None,
    tracks: Optional[List[Dict[str, Any]]] = None,
    cue_points: Optional[List[Dict[str, Any]]] = None,
) -> Dict[str, Any]:
    plan: Dict[str, Any] = {
        "schema_version": "score_plan_v1",
        "prompt": f"{genre} full arrangement continuity test in {key} {mode} at {int(bpm)} bpm",
        "bpm": bpm,
        "key": key,
        "mode": mode,
        "genre": genre,
        "mood": "soulful",
        "seed": 20261129,
        "duration_bars": 24,
        "sections": [
            {"name": "Intro", "type": "intro", "bars": 4, "energy": 0.42, "tension": 0.30},
            {"name": "Verse", "type": "verse", "bars": 4, "energy": 0.68, "tension": 0.55},
            {"name": "Chorus", "type": "chorus", "bars": 4, "energy": 0.88, "tension": 0.80},
            {"name": "Breakdown", "type": "breakdown", "bars": 4, "energy": 0.32, "tension": 0.25},
            {"name": "Bridge", "type": "bridge", "bars": 4, "energy": 0.62, "tension": 0.65},
            {"name": "Outro", "type": "outro", "bars": 4, "energy": 0.40, "tension": 0.25},
        ],
        "cue_points": cue_points
        if cue_points is not None
        else [
            {"bar": 8, "type": "fill", "intensity": 0.65},
            {"bar": 9, "type": "drop", "intensity": 0.85},
            {"bar": 13, "type": "breakdown", "intensity": 0.35},
            {"bar": 14, "type": "breakdown", "intensity": 0.35},
            {"bar": 20, "type": "build", "intensity": 0.70},
        ],
        "tracks": tracks
        or [
            {"role": "drums", "instrument": "drums", "density": 0.75},
            {"role": "bass", "instrument": "bass", "octave": 2, "density": 0.72},
            {"role": "keys", "instrument": "rhodes", "octave": 3, "density": 0.65},
            {"role": "lead", "instrument": "tenor_sax", "octave": 4, "density": 0.60},
        ],
    }
    if time_signature is not None:
        plan["time_signature"] = time_signature
    return plan


# =============================================================================
# 1. REUSABLE CONTINUITY VERIFIER UNIT TESTS
# =============================================================================


def test_audit_midi_continuity_flags_multibar_dead_air_and_empty_bars():
    # Track 1 and Track 2 both drop out completely from beat 4.0 to beat 12.0 (2 full 4/4 bars)
    mid = _make_simple_midi(
        [
            [(0.0, 3.8, 60), (12.0, 15.8, 60)],
            [(0.0, 4.0, 48), (12.0, 16.0, 48)],
        ],
        time_signature=(4, 4),
    )
    report = audit_midi_continuity(mid, max_allowed_gap_beats=2.5, expected_bars=4)
    assert report.passed is False
    assert report.max_silent_gap_beats == pytest.approx(8.0, abs=0.05)
    assert report.empty_bars == [2, 3]
    assert report.per_bar[0].active_tracks == 2
    assert report.per_bar[1].active_tracks == 0
    assert report.per_bar[2].active_tracks == 0
    assert report.per_bar[3].active_tracks == 2


def test_audit_midi_continuity_preserves_lead_rests_when_bed_stays_alive():
    # Lead plays bar 1 and bar 4 only (8-beat call-and-response rest),
    # while harmonic bed sustains continuously across all 4 bars.
    mid = _make_simple_midi(
        [
            [(0.0, 3.5, 72), (12.0, 15.5, 74)],  # Lead with 8.5-beat rest
            [(0.0, 3.85, 60), (4.0, 7.85, 62), (8.0, 11.85, 64), (12.0, 15.85, 60)],  # Continuous keys bed
        ],
        time_signature=(4, 4),
    )
    report = audit_midi_continuity(mid, max_allowed_gap_beats=2.5, expected_bars=4)
    assert report.passed is True
    assert report.empty_bars == []
    assert report.max_silent_gap_beats <= 0.25


# =============================================================================
# 2. EXACT ETHIO-JAZZ 6/8 vs 4/4 DEAD-AIR ROOT-CAUSE REGRESSIONS
# =============================================================================


def test_ethio_jazz_omitted_time_signature_via_performance_score_has_zero_dead_air():
    """Exact reproduction of user's Ethio-Jazz 104 BPM C Mixolydian dead-air bug.

    Previously ``score_plan_to_performance_score`` built ``score.sections`` using
    hardcoded 4/4 ticks (1920/bar) while ``ScorePlanExecutionContext`` used
    ``ethio_jazz``'s default 6/8 (1440/bar), leaving 4-beat and 8-beat synchronized
    dead-air gaps after every section!
    """
    plan = {
        "schema_version": "score_plan_v1",
        "prompt": "ethio jazz groove at 104 bpm in C mixolydian with krar, masenqo, bass, kebero",
        "bpm": 104.0,
        "key": "C",
        "mode": "mixolydian",
        "genre": "ethio_jazz",
        "sections": [
            {"name": "Intro", "type": "intro", "bars": 4, "energy": 0.50},
            {"name": "Verse", "type": "verse", "bars": 8, "energy": 0.70},
            {"name": "Chorus", "type": "chorus", "bars": 8, "energy": 0.85},
            {"name": "Outro", "type": "outro", "bars": 4, "energy": 0.45},
        ],
        "tracks": [
            {"role": "lead", "instrument": "krar", "pattern_hint": "plucked_raga_motif", "octave": 4, "density": 0.60},
            {"role": "lead", "instrument": "masenqo", "pattern_hint": "expressive_bowed_answers", "octave": 4, "density": 0.60},
            {"role": "bass", "instrument": "bass", "pattern_hint": "smooth_ethio_groove_bass", "octave": 2, "density": 0.65},
            {"role": "drums", "instrument": "kebero", "density": 0.70},
        ],
    }

    parsed = score_plan_to_parsed_prompt(plan)
    score = score_plan_to_performance_score(plan)
    assert parsed.time_signature == (6, 8)
    assert [(s.start_tick, s.end_tick) for s in score.sections] == [
        (0, bars_to_ticks(4, (6, 8))),
        (bars_to_ticks(4, (6, 8)), bars_to_ticks(12, (6, 8))),
        (bars_to_ticks(12, (6, 8)), bars_to_ticks(20, (6, 8))),
        (bars_to_ticks(20, (6, 8)), bars_to_ticks(24, (6, 8))),
    ]

    arrangement = Arrangement(
        sections=score.sections,
        total_bars=sum(s.bars for s in score.sections),
        total_ticks=score.sections[-1].end_tick,
        bpm=parsed.bpm,
        time_signature=parsed.time_signature,
        chord_map=score.chord_map,
    )
    mid = MidiGenerator().generate(arrangement, parsed)
    report = audit_midi_continuity(mid, max_allowed_gap_beats=2.5, expected_bars=24)

    assert report.time_signature == (6, 8)
    assert report.passed is True, (
        f"Ethio-Jazz dead air detected: max_gap={report.max_silent_gap_beats}b, "
        f"empty_bars={report.empty_bars}, gaps={report.silent_gaps}"
    )
    assert report.max_silent_gap_beats <= 2.5
    assert report.empty_bars == []


def test_binder_self_heals_mismatched_external_section_start_ticks():
    """Even if an external caller constructs an Arrangement with 4/4 section ticks
    alongside a 6/8 ScorePlanExecutionContext, ``generate_score_plan_midi`` locks
    section placement to ``MasterGrooveClock.ticks_per_bar`` with zero dead air.
    """
    plan = _build_full_arc_plan("ethio_jazz", bpm=104.0, key="A", mode="minor", time_signature=[6, 8])
    parsed = score_plan_to_parsed_prompt(plan)
    bound = build_arrangement_from_plan(plan, parsed)
    ctx = getattr(bound, "score_plan_context")

    # Deliberately corrupt section start_tick/end_tick to 4/4 spacing (1920 ticks/bar)
    stale_sections: List[SongSection] = []
    cur = 0
    for sec in bound.sections:
        ticks_4_4 = bars_to_ticks(sec.bars, (4, 4))
        stale_sections.append(
            SongSection(
                section_type=sec.section_type,
                start_tick=cur,
                end_tick=cur + ticks_4_4,
                bars=sec.bars,
                config=SectionConfig(**sec.config.__dict__),
            )
        )
        cur += ticks_4_4

    corrupted = Arrangement(
        sections=stale_sections,
        total_bars=bound.total_bars,
        total_ticks=cur,
        bpm=bound.bpm,
        time_signature=(6, 8),
        chord_map=bound.chord_map,
    )
    setattr(corrupted, "score_plan_context", ctx)

    mid = generate_score_plan_midi(corrupted, parsed)
    report = audit_midi_continuity(mid, max_allowed_gap_beats=2.5, expected_bars=bound.total_bars)
    assert report.passed is True, f"Stale section ticks caused dead air: {report.silent_gaps}"
    assert report.max_silent_gap_beats <= 2.5
    assert report.empty_bars == []


@pytest.mark.parametrize(
    "genre,prompt_text,expected_ts",
    [
        ("ethiopian_traditional", "traditional ethiopian azmari song with krar, washint and kebero at 88 bpm", (12, 8)),
        ("eskista", "energetic eskista shoulder dance with kebero, krar and washint at 112 bpm", (6, 8)),
    ],
)
def test_non_4_4_ethiopian_subgenres_without_explicit_ts_have_zero_dead_air(
    genre: str,
    prompt_text: str,
    expected_ts: tuple[int, int],
):
    plan = _build_full_arc_plan(
        genre,
        bpm=112.0 if genre == "eskista" else 88.0,
        key="A",
        mode="minor",
        time_signature=None,
        tracks=[
            {"role": "drums", "instrument": "kebero", "density": 0.72},
            {"role": "strings", "instrument": "krar", "octave": 4, "density": 0.65},
            {"role": "lead", "instrument": "washint", "octave": 4, "density": 0.62},
        ],
    )
    plan["prompt"] = prompt_text
    parsed = score_plan_to_parsed_prompt(plan)
    score = score_plan_to_performance_score(plan)
    assert parsed.time_signature == expected_ts

    arr = Arrangement(
        sections=score.sections,
        total_bars=sum(s.bars for s in score.sections),
        total_ticks=score.sections[-1].end_tick,
        bpm=parsed.bpm,
        time_signature=parsed.time_signature,
        chord_map=score.chord_map,
    )
    mid = MidiGenerator().generate(arr, parsed)
    report = audit_midi_continuity(mid, max_allowed_gap_beats=2.5, expected_bars=24)
    assert report.passed is True, f"{genre} dead air: {report.silent_gaps}"
    assert report.max_silent_gap_beats <= 2.5
    assert report.empty_bars == []


# =============================================================================
# 3. SIX-GENRE FULL-ARC CONTINUITY VERIFICATION (BREAKDOWN/BRIDGE/OUTRO)
# =============================================================================


@pytest.mark.parametrize(
    "genre,bpm,key,mode,ts",
    [
        ("ethio_jazz", 104.0, "A", "minor", None),
        ("ethio_jazz", 104.0, "A", "minor", [4, 4]),
        ("rnb", 84.0, "Eb", "minor", [4, 4]),
        ("g_funk", 92.0, "G", "minor", [4, 4]),
        ("trap_soul", 86.0, "F", "minor", [4, 4]),
        ("lofi", 78.0, "D", "minor", [4, 4]),
        ("boom_bap", 90.0, "D", "minor", [4, 4]),
    ],
    ids=[
        "ethio_jazz_6_8",
        "ethio_jazz_4_4",
        "rnb",
        "g_funk",
        "trap_soul",
        "lofi",
        "boom_bap",
    ],
)
def test_six_genres_have_zero_dead_air_across_breakdown_bridge_and_outro(
    genre: str,
    bpm: float,
    key: str,
    mode: str,
    ts: Optional[List[int]],
):
    plan = _build_full_arc_plan(genre, bpm=bpm, key=key, mode=mode, time_signature=ts)
    parsed = score_plan_to_parsed_prompt(plan)
    score = score_plan_to_performance_score(plan)
    arr = Arrangement(
        sections=score.sections,
        total_bars=sum(s.bars for s in score.sections),
        total_ticks=score.sections[-1].end_tick,
        bpm=parsed.bpm,
        time_signature=parsed.time_signature,
        chord_map=score.chord_map,
    )
    mid = MidiGenerator().generate(arr, parsed)
    report = audit_midi_continuity(mid, max_allowed_gap_beats=2.5, expected_bars=24)

    assert report.passed is True, (
        f"{genre} failed continuity check: max_gap={report.max_silent_gap_beats}b, "
        f"empty_bars={report.empty_bars}, gaps={report.silent_gaps}"
    )
    assert report.max_silent_gap_beats <= 2.5
    assert report.empty_bars == []
    assert all(b.active_tracks >= 1 and b.coverage_ratio > 0.25 for b in report.per_bar)


# =============================================================================
# 4. ALL-MUTE BREAKDOWN ANCHOR & VALID PER-TRACK MUTE PRESERVATION
# =============================================================================


def test_all_tracks_muted_in_breakdown_and_outro_keeps_soft_harmonic_anchor():
    """If an LLM disables every track in breakdown/outro, keep a tasteful soft
    harmonic bed alive rather than dropping to multi-bar digital silence."""
    mute_bd_outro = [
        {"section": "Breakdown", "active": False},
        {"section": "Outro", "active": False},
    ]
    plan = _build_full_arc_plan(
        "rnb",
        bpm=84.0,
        key="F",
        mode="minor",
        time_signature=[4, 4],
        tracks=[
            {"role": "drums", "instrument": "drums", "density": 0.75, "activation": mute_bd_outro},
            {"role": "bass", "instrument": "electric_bass", "octave": 2, "density": 0.72, "activation": mute_bd_outro},
            {"role": "keys", "instrument": "rhodes", "octave": 3, "density": 0.68, "activation": mute_bd_outro},
            {"role": "lead", "instrument": "tenor_sax", "octave": 4, "density": 0.60, "activation": mute_bd_outro},
        ],
    )
    parsed = score_plan_to_parsed_prompt(plan)
    arr = build_arrangement_from_plan(plan, parsed)
    mid = MidiGenerator().generate(arr, parsed)
    report = audit_midi_continuity(mid, max_allowed_gap_beats=2.5, expected_bars=24)

    assert report.passed is True, f"All-mute breakdown created dead air: {report.silent_gaps}"
    assert report.max_silent_gap_beats <= 2.5
    assert report.empty_bars == []

    # Verify breakdown stays low-energy/sparse (only the soft harmonic anchor sounds;
    # the final bar may catch a few milliseconds of negative humanize jitter from Bridge beat 1)
    breakdown_bars = report.per_bar[12:16]
    assert all(b.active_tracks == 1 for b in breakdown_bars[:-1]), f"Expected 1 soft anchor in breakdown: {breakdown_bars}"
    assert breakdown_bars[-1].active_tracks <= 2


def test_solo_resting_lead_in_breakdown_receives_harmonic_bed_and_preserves_ethio_qenet_purity():
    """When drums/bass/keys are muted in a breakdown leaving only a resting lead,
    a soft anchor bridges the breakdown AND stays 100% qenet-pure for ethio_jazz."""
    mute_bd = [{"section": "Breakdown", "active": False}]
    plan = _build_full_arc_plan(
        "ethio_jazz",
        bpm=102.0,
        key="A",
        mode="minor",
        time_signature=[4, 4],
        tracks=[
            {"role": "drums", "instrument": "kebero", "density": 0.70, "activation": mute_bd},
            {"role": "bass", "instrument": "upright_bass", "octave": 2, "density": 0.65, "activation": mute_bd},
            {"role": "strings", "instrument": "krar", "octave": 4, "density": 0.60, "activation": mute_bd},
            {"role": "lead", "instrument": "tenor_sax", "octave": 4, "density": 0.65},
        ],
    )
    parsed = score_plan_to_parsed_prompt(plan)
    arr = build_arrangement_from_plan(plan, parsed)
    ctx = getattr(arr, "score_plan_context")
    mid = MidiGenerator().generate(arr, parsed)
    report = audit_midi_continuity(mid, max_allowed_gap_beats=2.5, expected_bars=24)

    assert report.passed is True, f"Solo-lead breakdown dead air: {report.silent_gaps}"
    assert report.max_silent_gap_beats <= 2.5
    assert report.empty_bars == []

    # Check 100% qenet purity on krar + tenor_sax + any continuity_anchor track
    q_pcs = set(qenet_pitch_classes("A", ctx.qenet))
    for tr in mid.tracks:
        nl = (tr.name or "").lower()
        if any(tok in nl for tok in ("krar", "tenor_sax", "continuity_anchor")):
            pitches = [m.note for m in tr if m.type == "note_on" and m.velocity > 0]
            assert pitches
            illegal = [p for p in pitches if (p % 12) not in q_pcs]
            assert not illegal, f"Track {tr.name} leaked non-qenet pitches {illegal}"


def test_partial_track_mute_is_preserved_when_other_anchor_tracks_are_active():
    """Disabling keys in Intro while drums + bass stay active must keep keys silent in Intro."""
    plan = _build_full_arc_plan(
        "boom_bap",
        bpm=90.0,
        key="D",
        mode="minor",
        time_signature=[4, 4],
        tracks=[
            {"role": "drums", "instrument": "drums", "density": 0.80},
            {"role": "bass", "instrument": "electric_bass", "octave": 2, "density": 0.72},
            {
                "role": "keys",
                "instrument": "rhodes",
                "octave": 3,
                "density": 0.65,
                "activation": [{"section": "Intro", "active": False}],
            },
        ],
    )
    parsed = score_plan_to_parsed_prompt(plan)
    arr = build_arrangement_from_plan(plan, parsed)
    mid = MidiGenerator().generate(arr, parsed)

    keys_tr = next(t for t in mid.tracks if t.name.lower().startswith("keys:"))
    intro_end_tick = arr.sections[0].end_tick
    cur = 0
    for msg in keys_tr:
        cur += msg.time
        if msg.type == "note_on" and msg.velocity > 0:
            assert cur >= intro_end_tick, f"Keys played during muted Intro at tick {cur}"

    report = audit_midi_continuity(mid, max_allowed_gap_beats=2.5, expected_bars=24)
    assert report.passed is True
    assert report.max_silent_gap_beats <= 2.5


# =============================================================================
# 5. ARRANGER NON-4/4 SECTION TICK ALIGNMENT
# =============================================================================


@pytest.mark.parametrize(
    "prompt,expected_ts",
    [
        ("ethio jazz groove with sax and krar at 104 bpm in A minor", (6, 8)),
        ("traditional ethiopian azmari song with krar and kebero at 88 bpm", (12, 8)),
    ],
)
def test_arranger_uses_parsed_time_signature_for_section_ticks(prompt: str, expected_ts: tuple[int, int]):
    parsed = PromptParser().parse(prompt)
    parsed.target_bars = 16
    assert parsed.time_signature == expected_ts

    arr = Arranger().create_arrangement(parsed)
    expected_tick = 0
    for sec in arr.sections:
        sec_ticks = bars_to_ticks(sec.bars, expected_ts)
        assert sec.start_tick == expected_tick
        assert sec.end_tick == expected_tick + sec_ticks
        expected_tick += sec_ticks
    assert arr.total_ticks == expected_tick
