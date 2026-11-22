"""Phase B unit tests: Full ScorePlanV1-to-Arrangement and Multi-Track MIDI binding."""

from __future__ import annotations

import json
from pathlib import Path

from multimodal_gen.midi_generator import MidiGenerator
from multimodal_gen.score_plan_adapter import build_arrangement_from_plan, score_plan_to_parsed_prompt
from multimodal_gen.score_plan_binder import parse_chord_symbol, voice_chord

FIXTURE_PATH = Path(__file__).parent / "fixtures" / "golden_score_plans_5genres.json"


def _load_fixtures():
    return json.loads(FIXTURE_PATH.read_text(encoding="utf-8"))


def test_parse_chord_symbol_preserves_exact_root_quality_and_slash_bass():
    gm7 = parse_chord_symbol("Gm7")
    assert gm7.root_pc == 7
    assert gm7.intervals == (0, 3, 7, 10)
    assert gm7.bass_pc == 7

    dbmaj7 = parse_chord_symbol("Dbmaj7")
    assert dbmaj7.root_pc == 1
    assert dbmaj7.intervals == (0, 4, 7, 11)

    slash = parse_chord_symbol("C/G")
    assert slash.root_pc == 0
    assert slash.bass_pc == 7

    voicing = voice_chord(gm7, octave=3, max_voices=4)
    assert len(voicing) == 4
    assert all((p % 12) in gm7.pitch_classes() for p in voicing)


def test_gfunk_score_plan_binds_exact_length_chord_bed_and_dual_leads():
    plan = _load_fixtures()["g_funk"]
    parsed = score_plan_to_parsed_prompt(plan)
    arr = build_arrangement_from_plan(plan, parsed)

    assert arr.total_bars == 12
    assert arr.total_ticks == arr.sections[-1].end_tick
    assert len(arr.chord_map) == 12

    mid = MidiGenerator().generate(arr, parsed)
    track_names = [t.name for t in mid.tracks]

    # Must emit Meta + Drums + Bass + BOTH leads + implicit Rhodes chord bed
    assert any("talkbox" in n.lower() for n in track_names), f"Missing talkbox track: {track_names}"
    assert any("whine" in n.lower() for n in track_names), f"Missing whine lead track: {track_names}"
    assert any("chord_bed" in n.lower() for n in track_names), f"Missing implicit chord_bed: {track_names}"
    assert any("bass" in n.lower() for n in track_names), f"Missing bass track: {track_names}"

    # Verify MIDI duration matches 12 bars @ 92 BPM (~31.3s), NOT 180s+
    assert 28.0 <= mid.length <= 36.0

    # Verify leads actually have rich phrases (not just 8 notes)
    lead_note_counts = [
        sum(1 for m in t if m.type == "note_on" and m.velocity > 0)
        for t in mid.tracks
        if t.name.lower().startswith("lead:")
    ]
    assert len(lead_note_counts) == 2
    assert all(c >= 12 for c in lead_note_counts), f"Sparse leads: {lead_note_counts}"


def test_activation_constraints_and_cue_points_are_enforced():
    plan = _load_fixtures()["boom_bap"]
    # Disable keys in Intro and drop max_polyphony to 2
    plan["tracks"][2]["activation"] = [
        {"section": "Intro", "active": False},
        {"section": "Verse", "active": True},
    ]
    plan["constraints"]["max_polyphony"] = 2
    plan["constraints"]["avoid_drums"] = ["hihat"]

    parsed = score_plan_to_parsed_prompt(plan)
    arr = build_arrangement_from_plan(plan, parsed)
    mid = MidiGenerator().generate(arr, parsed)

    keys_track = next(t for t in mid.tracks if t.name.lower().startswith("keys:"))
    drum_track = next(t for t in mid.tracks if t.name.lower().startswith("drums:"))

    # Check Intro (first 2 bars = 3840 ticks) has zero keys notes
    intro_end = arr.sections[0].end_tick
    cur = 0
    per_tick_counts = {}
    for msg in keys_track:
        cur += msg.time
        if msg.type == "note_on" and msg.velocity > 0:
            assert cur >= intro_end, f"Keys played during inactive Intro at tick {cur}"
            # Group within 25 ticks (accounting for tiny strum)
            bucket = cur // 30
            per_tick_counts[bucket] = per_tick_counts.get(bucket, 0) + 1

    # max_polyphony=2 enforced
    assert per_tick_counts
    assert max(per_tick_counts.values()) <= 2

    # avoid_drums=["hihat"] enforced (no MIDI 42/44/46)
    drum_pitches = {m.note for m in drum_track if m.type == "note_on" and m.velocity > 0}
    assert not (drum_pitches & {42, 44, 46})
    # Drop cue point at bar 7 emitted a crash cymbal (MIDI 49)
    assert 49 in drum_pitches


def test_avoid_instruments_prevents_808_leakage_in_bass():
    plan = _load_fixtures()["trap_soul"]
    plan["constraints"]["avoid_instruments"] = ["808", "808_distorted"]
    parsed = score_plan_to_parsed_prompt(plan)
    arr = build_arrangement_from_plan(plan, parsed)
    ctx = getattr(arr, "score_plan_context")
    bass_spec = next(s for s in ctx.track_specs if s.role == "bass")
    assert "808" not in bass_spec.instrument.lower()
