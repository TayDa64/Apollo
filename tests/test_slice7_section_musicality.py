"""Slice 7 Pillar A Tests: Section-Aware Musicality Leap, Pure Funk Pack,
SEC_CONTRAST Verifier, Duration-Adaptive Forms, Solo/Duet, and ProducerFeedbackV1.
"""

from __future__ import annotations

from pathlib import Path
from typing import Any, Dict, List, Set, Tuple

import mido
import pytest
from pydantic import ValidationError

from apollo_colab_kit.genre_packs import (
    compile_tier0_local_brief,
    resolve_genre_pack,
)
from apollo_colab_kit.schemas.rsi_records import ProducerFeedbackV1
from apollo_colab_kit.verifiers import (
    compute_section_contrast,
    composite_grpo_reward,
    evaluate_with_diagnostics,
)
from multimodal_gen.arranger import Arranger, SectionType
from multimodal_gen.genre_harmony import generate_section_chord_map
from multimodal_gen.prompt_parser import ParsedPrompt, parse_prompt
from multimodal_gen.score_plan_adapter import build_arrangement_from_plan, score_plan_to_parsed_prompt
from multimodal_gen.score_plan_binder import audit_midi_continuity, generate_score_plan_midi


# =============================================================================
# HELPERS
# =============================================================================


def _extract_track_notes(track: mido.MidiTrack) -> List[Tuple[int, int, int]]:
    """Return list of (start_tick, pitch, velocity) for all note_on > 0."""
    cur = 0
    out: List[Tuple[int, int, int]] = []
    for msg in track:
        cur += int(msg.time)
        if msg.type == "note_on" and msg.velocity > 0:
            out.append((cur, int(msg.note), int(msg.velocity)))
    return out


def _notes_in_bar_range(
    events: List[Tuple[int, int, int]],
    start_bar_1based: int,
    end_bar_1based: int,
    ticks_per_bar: int = 1920,
) -> List[Tuple[int, int, int]]:
    lo = (start_bar_1based - 1) * ticks_per_bar
    hi = end_bar_1based * ticks_per_bar
    return [(t, p, v) for (t, p, v) in events if lo <= t < hi]


def _bar_pitch_contour(
    events: List[Tuple[int, int, int]],
    start_bar_1based: int,
    bars: int,
    ticks_per_bar: int = 1920,
) -> List[Tuple[int, ...]]:
    out: List[Tuple[int, ...]] = []
    for b in range(start_bar_1based, start_bar_1based + bars):
        bn = _notes_in_bar_range(events, b, b, ticks_per_bar)
        out.append(tuple(p for _, p, _ in bn))
    return out


def _build_full_section_plan(
    genre: str,
    *,
    bpm: float,
    key: str,
    mode: str,
    tracks: List[Dict[str, Any]],
    prompt: str | None = None,
    seed: int = 20260707,
) -> Dict[str, Any]:
    return {
        "schema_version": "score_plan_v1",
        "prompt": prompt or f"Full section-aware {genre} song at {int(bpm)} BPM in {key} {mode}",
        "bpm": bpm,
        "key": key,
        "mode": mode,
        "time_signature": [4, 4],
        "genre": genre,
        "seed": seed,
        "duration_bars": 36,
        "sections": [
            {"name": "Intro", "type": "intro", "bars": 4, "energy": 0.40, "tension": 0.30},
            {"name": "Verse 1", "type": "verse", "bars": 8, "energy": 0.62, "tension": 0.52},
            {"name": "Pre-Chorus", "type": "pre_chorus", "bars": 4, "energy": 0.76, "tension": 0.78},
            {"name": "Chorus 1", "type": "chorus", "bars": 8, "energy": 0.90, "tension": 0.86},
            {"name": "Bridge", "type": "bridge", "bars": 4, "energy": 0.58, "tension": 0.64},
            {"name": "Guitar Solo", "type": "bridge", "bars": 4, "energy": 0.88, "tension": 0.84},
            {"name": "Outro", "type": "outro", "bars": 4, "energy": 0.38, "tension": 0.28},
        ],
        "tension_curve": [0.30, 0.52, 0.78, 0.86, 0.64, 0.84, 0.28],
        "tracks": tracks,
    }


def _write_repeated_loop_midi(path: Path, bars: int = 16) -> Path:
    """Create a synthetic MIDI where the exact same 4-bar loop is copied across every section."""
    tpb = 480
    tpbar = 1920
    mid = mido.MidiFile(ticks_per_beat=tpb)

    def _encode(track: mido.MidiTrack, notes: List[Tuple[int, int, int, int, int]]) -> None:
        evs: List[Tuple[int, int, int, int, int]] = []
        for s, d, p, v, ch in notes:
            evs.append((s, 1, p, v, ch))
            evs.append((s + max(1, d), 0, p, 0, ch))
        evs.sort(key=lambda e: (e[0], e[1]))
        prev = 0
        for tick, is_on, p, v, ch in evs:
            dt = max(0, tick - prev)
            track.append(
                mido.Message("note_on" if is_on else "note_off", channel=ch, note=p, velocity=v if is_on else 0, time=dt)
            )
            prev = tick

    chords_tr = mido.MidiTrack()
    chords_tr.append(mido.MetaMessage("track_name", name="Keys: rhodes", time=0))
    ch_notes: List[Tuple[int, int, int, int, int]] = []
    # Exact identical 4-bar loop repeated verbatim across all bars
    loop_voicings = [[57, 60, 64, 67], [62, 65, 69, 72], [57, 60, 64, 67], [64, 67, 71, 74]]
    for b in range(bars):
        voicing = loop_voicings[b % 4]
        for p in voicing:
            ch_notes.append((b * tpbar, tpbar - 120, p, 82, 0))
    _encode(chords_tr, ch_notes)
    mid.tracks.append(chords_tr)

    lead_tr = mido.MidiTrack()
    lead_tr.append(mido.MetaMessage("track_name", name="Lead: synth_lead", time=0))
    lead_notes: List[Tuple[int, int, int, int, int]] = []
    loop_mel = [69, 72, 76, 72]
    for b in range(bars):
        for step, p in enumerate(loop_mel):
            lead_notes.append((b * tpbar + step * 480, 360, p, 84, 1))
    _encode(lead_tr, lead_notes)
    mid.tracks.append(lead_tr)

    bass_tr = mido.MidiTrack()
    bass_tr.append(mido.MetaMessage("track_name", name="Bass: synth_bass", time=0))
    bass_notes: List[Tuple[int, int, int, int, int]] = []
    for b in range(bars):
        bass_notes.append((b * tpbar, 900, 45, 96, 2))
        bass_notes.append((b * tpbar + 960, 900, 45, 92, 2))
    _encode(bass_tr, bass_notes)
    mid.tracks.append(bass_tr)

    drum_tr = mido.MidiTrack()
    drum_tr.append(mido.MetaMessage("track_name", name="Drums: drums", time=0))
    drum_notes: List[Tuple[int, int, int, int, int]] = []
    for b in range(bars):
        drum_notes.append((b * tpbar, 120, 36, 104, 9))
        drum_notes.append((b * tpbar + 480, 120, 38, 96, 9))
        drum_notes.append((b * tpbar + 960, 120, 36, 100, 9))
        drum_notes.append((b * tpbar + 1440, 120, 38, 96, 9))
        for s in range(8):
            drum_notes.append((b * tpbar + s * 240, 100, 42, 72, 9))
    _encode(drum_tr, drum_notes)
    mid.tracks.append(drum_tr)

    mid.save(str(path))
    return path


# =============================================================================
# 1. PURE FUNK PACK, G-FUNK DISPLAY NAME & ENRICHED FLAGSHIP SECTION CYCLES
# =============================================================================


def test_funk_pack_g_funk_display_name_and_enriched_section_cycles():
    funk = resolve_genre_pack("funk", include_user_dir=False, strict=True)
    assert funk is not None
    assert funk.id == "funk"
    assert funk.display_name == "Funk"
    assert funk.rhythm.bpm_range == (104.0, 120.0)
    assert funk.rhythm.subdivision_grid == "16th"
    assert "slap_bass" in funk.roles.mandatory_instruments
    assert "clavinet" in funk.roles.mandatory_instruments
    t0 = compile_tier0_local_brief(funk)
    assert "[GENRE: funk" in t0
    assert 350 <= len(t0) <= 950

    gfunk = resolve_genre_pack("g_funk", include_user_dir=False, strict=True)
    assert gfunk is not None
    assert gfunk.display_name == "G-Funk (West Coast)"

    # All flagship packs define rich section_cycles across all 7 section archetypes
    flagship_ids = (
        "funk",
        "g_funk",
        "classic_rock",
        "rock",
        "ethio_jazz",
        "tezeta_6_8",
        "amapiano",
        "trap",
        "dark_trap",
        "trap_soul",
        "rnb",
        "neo_soul",
        "pop",
        "jazz",
        "boom_bap",
        "house",
    )
    required_sections = {"intro", "verse", "pre_chorus", "chorus", "bridge", "solo", "outro"}
    for gid in flagship_ids:
        pack = resolve_genre_pack(gid, include_user_dir=False, strict=True)
        assert pack is not None
        cycles = pack.harmony.grammar.section_cycles
        assert required_sections.issubset(set(cycles.keys())), (
            f"{gid} missing section_cycles: {required_sections - set(cycles.keys())}"
        )


def test_producer_feedback_v1_additive_critique_fields_backward_compatible():
    # Legacy minimal payload still validates
    legacy = ProducerFeedbackV1(
        feedback_id="fb_legacy",
        session_id="sess_1",
        timestamp_utc="2026-12-01T12:00:00Z",
        genre_id="funk",
        signal_type="kept",
    )
    assert legacy.opinion_markdown is None
    assert legacy.highlighted_sections == []
    assert legacy.highlighted_bar_ranges == []
    assert legacy.highlighted_tracks == []

    # Rich critique payload validates cleanly
    rich = ProducerFeedbackV1(
        feedback_id="fb_critique",
        session_id="sess_1",
        timestamp_utc="2026-12-01T12:05:00Z",
        genre_id="classic_rock",
        signal_type="manual_edit",
        opinion_markdown="## Critique\nChorus lift works well; tighten Bridge pocket.",
        highlighted_sections=["Chorus 1", "Bridge"],
        highlighted_bar_ranges=[(13, 20), (21, 24)],
        highlighted_tracks=["Lead: overdrive_guitar", "Drums: drums"],
    )
    assert rich.highlighted_bar_ranges == [(13, 20), (21, 24)]
    assert "Chorus 1" in rich.highlighted_sections

    # extra="forbid" stays strictly intact
    with pytest.raises(ValidationError):
        ProducerFeedbackV1.model_validate(
            {
                "feedback_id": "fb_bad",
                "session_id": "sess_1",
                "timestamp_utc": "2026-12-01T12:00:00Z",
                "genre_id": "funk",
                "signal_type": "kept",
                "unknown_extra_field": True,
            }
        )


# =============================================================================
# 2. SEC_CONTRAST VERIFIER & REWARDS.PY WIRING
# =============================================================================


def test_sec_contrast_scores_section_aware_midi_higher_than_repeated_loop(tmp_path: Path):
    # 1. Repeated-loop MIDI across 16 bars (Intro 1-4, Verse 5-8, Chorus 9-12, Bridge 13-16)
    loop_path = _write_repeated_loop_midi(tmp_path / "copied_loop.mid", bars=16)
    ranges_16 = [("intro", 1, 4), ("verse", 5, 8), ("chorus", 9, 12), ("bridge", 13, 16)]
    loop_contrast = compute_section_contrast(loop_path, ranges_16)
    assert loop_contrast <= 0.05, f"Identical copied loop should score near 0, got {loop_contrast}"

    # 2. Section-aware MIDI generated via ScorePlanBinder across distinct sections
    plan = {
        "schema_version": "score_plan_v1",
        "prompt": "Cruising g_funk track at 92 BPM in A minor",
        "bpm": 92.0,
        "key": "A",
        "mode": "minor",
        "time_signature": [4, 4],
        "genre": "g_funk",
        "seed": 20260709,
        "duration_bars": 16,
        "sections": [
            {"name": "Intro", "type": "intro", "bars": 4, "energy": 0.38, "tension": 0.28},
            {"name": "Verse 1", "type": "verse", "bars": 4, "energy": 0.62, "tension": 0.52},
            {"name": "Chorus 1", "type": "chorus", "bars": 4, "energy": 0.90, "tension": 0.88},
            {"name": "Bridge", "type": "bridge", "bars": 4, "energy": 0.56, "tension": 0.66},
        ],
        "chord_map": [
            {"bar": 1, "chord": "Am7"},
            {"bar": 3, "chord": "D7"},
            {"bar": 5, "chord": "Am7"},
            {"bar": 7, "chord": "G7"},
            {"bar": 9, "chord": "Fmaj7"},
            {"bar": 11, "chord": "E7"},
            {"bar": 13, "chord": "Dm9"},
            {"bar": 15, "chord": "E7"},
        ],
        "tension_curve": [0.28, 0.52, 0.88, 0.66],
        "tracks": [
            {"role": "drums", "instrument": "kick"},
            {"role": "drums", "instrument": "snare"},
            {"role": "bass", "instrument": "synth_bass", "octave": 2},
            {"role": "keys", "instrument": "rhodes", "octave": 3},
            {"role": "lead", "instrument": "whine_lead", "octave": 4},
        ],
    }
    parsed = score_plan_to_parsed_prompt(plan)
    arr = build_arrangement_from_plan(plan, parsed)
    mid = generate_score_plan_midi(arr, parsed)
    evolving_path = tmp_path / "evolving_gfunk.mid"
    mid.save(str(evolving_path))

    evolving_contrast = compute_section_contrast(evolving_path, ranges_16)
    assert evolving_contrast >= 0.35, f"Section-evolving MIDI SEC_CONTRAST too low: {evolving_contrast}"
    assert evolving_contrast > loop_contrast + 0.30

    # 3. Wired into rewards.py: copied loop is measurably penalized & flagged while evolving track scores higher
    score_loop, diags_loop = evaluate_with_diagnostics(plan, midi_path=loop_path)
    score_evolve, diags_evolve = evaluate_with_diagnostics(plan, midi_path=evolving_path)

    assert "SEC_CONTRAST" in diags_loop[0].raw_metrics
    assert "SEC_CONTRAST" in diags_evolve[0].raw_metrics
    assert diags_evolve[0].raw_metrics["SEC_CONTRAST"] > diags_loop[0].raw_metrics["SEC_CONTRAST"] + 0.30
    assert any(f.gate_id == "low_section_contrast" for f in diags_loop[0].faults)
    assert diags_loop[0].penalties.get("P_sec_contrast", 0.0) > 0.15
    assert diags_evolve[0].penalties.get("P_sec_contrast", 0.0) == 0.0
    assert score_evolve > score_loop


# =============================================================================
# 3. DURATION-ADAPTIVE NARRATIVE FORMS (16 vs 40 vs 80 BARS) + SOLO & DUET
# =============================================================================


def test_duration_adaptive_narrative_forms_16_vs_40_vs_80_bars():
    # 16 bars (< 32 bars): tight focused A/B groove
    p16 = ParsedPrompt(genre="funk", bpm=112.0, time_signature=(4, 4), target_bars=16)
    a16 = Arranger().create_arrangement(p16)
    assert a16.total_bars == 16
    t16 = [s.section_type for s in a16.sections]
    assert SectionType.VERSE in t16 and SectionType.CHORUS in t16
    assert SectionType.SOLO not in t16

    # 40 bars (32-56 bars): Intro -> Verse 1 -> Chorus 1 -> Verse 2 -> Chorus 2 -> Outro
    p40 = ParsedPrompt(genre="classic_rock", bpm=110.0, time_signature=(4, 4), target_bars=40)
    a40 = Arranger().create_arrangement(p40)
    assert a40.total_bars == 40
    t40 = [s.section_type for s in a40.sections]
    assert t40 == [
        SectionType.INTRO,
        SectionType.VERSE,
        SectionType.CHORUS,
        SectionType.VERSE,
        SectionType.CHORUS,
        SectionType.OUTRO,
    ]
    labels40 = [s.label for s in a40.sections]
    assert labels40 == ["Intro", "Verse 1", "Chorus 1", "Verse 2", "Chorus 2", "Outro"]

    # 80 bars (64+ bars): proactively expands into Pre-Chorus, Bridge, Solo, and Final Chorus -> Outro!
    p80 = ParsedPrompt(genre="classic_rock", bpm=112.0, time_signature=(4, 4), target_bars=80)
    a80 = Arranger().create_arrangement(p80)
    assert a80.total_bars == 80
    t80 = [s.section_type for s in a80.sections]
    assert SectionType.PRE_CHORUS in t80
    assert SectionType.BRIDGE in t80
    assert SectionType.SOLO in t80
    assert t80[0] == SectionType.INTRO
    assert t80[-2] == SectionType.CHORUS
    assert t80[-1] == SectionType.OUTRO
    assert any("Solo" in s.label for s in a80.sections)
    assert any(s.label == "Final Chorus" for s in a80.sections)
    assert all(s.bars % 4 == 0 and s.bars >= 4 for s in a80.sections)

    # Duet mode detected from prompt keywords or multi-lead full song
    p_duet = parse_prompt("3 minute funk duet with sax and guitar call and response at 112 BPM")
    a_duet = Arranger().create_arrangement(p_duet)
    assert a_duet.is_duet_mode is True
    assert any(s.is_duet_section for s in a_duet.sections)


# =============================================================================
# 4. FULL 4-TRACK SECTION EVOLUTION ACROSS CLASSIC ROCK, FUNK, ETHIO-JAZZ, G-FUNK
# =============================================================================


@pytest.mark.parametrize(
    ("genre", "bpm", "key", "mode", "tracks"),
    [
        (
            "classic_rock",
            108.0,
            "A",
            "mixolydian",
            [
                {"role": "drums", "instrument": "drums", "density": 0.80},
                {"role": "bass", "instrument": "bass", "octave": 2, "density": 0.80},
                {"role": "keys", "instrument": "electric_guitar", "octave": 3, "density": 0.78},
                {"role": "lead", "instrument": "overdrive_guitar", "octave": 4, "density": 0.75},
            ],
        ),
        (
            "funk",
            112.0,
            "E",
            "dorian",
            [
                {"role": "drums", "instrument": "drums", "density": 0.82},
                {"role": "bass", "instrument": "slap_bass", "octave": 2, "density": 0.80},
                {"role": "keys", "instrument": "clavinet", "octave": 4, "density": 0.78},
                {"role": "lead", "instrument": "brass", "octave": 4, "density": 0.72},
            ],
        ),
        (
            "ethio_jazz",
            104.0,
            "A",
            "minor",
            [
                {"role": "drums", "instrument": "kebero", "density": 0.72},
                {"role": "bass", "instrument": "upright_bass", "octave": 2, "density": 0.68},
                {"role": "keys", "instrument": "organ", "octave": 3, "density": 0.65},
                {"role": "lead", "instrument": "tenor_sax", "octave": 4, "density": 0.72},
            ],
        ),
        (
            "g_funk",
            92.0,
            "G",
            "dorian",
            [
                {"role": "drums", "instrument": "drums", "density": 0.76},
                {"role": "bass", "instrument": "moog_bass", "octave": 2, "density": 0.75},
                {"role": "keys", "instrument": "rhodes", "octave": 3, "density": 0.68},
                {"role": "lead", "instrument": "whine_lead", "octave": 4, "density": 0.70},
            ],
        ),
    ],
)
def test_four_flagship_genres_produce_distinct_sections_zero_zigzag_loops(
    genre: str,
    bpm: float,
    key: str,
    mode: str,
    tracks: List[Dict[str, Any]],
):
    plan = _build_full_section_plan(genre, bpm=bpm, key=key, mode=mode, tracks=tracks)
    parsed = score_plan_to_parsed_prompt(plan)
    arr = build_arrangement_from_plan(plan, parsed)
    ctx = getattr(arr, "score_plan_context")
    mid = generate_score_plan_midi(arr, parsed)

    # Zero dead air across full 36-bar arrangement
    cont = audit_midi_continuity(mid, expected_bars=36, time_signature=(4, 4))
    assert cont.passed is True, f"{genre} continuity failed: empty={cont.empty_bars}, max_gap={cont.max_silent_gap_beats}"

    # 1. Distinct Verse (bars 5-12) vs Chorus (bars 17-24) vs Bridge (bars 25-28) chord progressions
    verse_chords = [ctx.chord_for_bar(b).symbol for b in range(5, 9)]
    chorus_chords = [ctx.chord_for_bar(b).symbol for b in range(17, 21)]
    bridge_chords = [ctx.chord_for_bar(b).symbol for b in range(25, 29)]
    assert verse_chords != chorus_chords, f"{genre}: Verse {verse_chords} == Chorus {chorus_chords}"
    assert bridge_chords != verse_chords, f"{genre}: Bridge {bridge_chords} == Verse {verse_chords}"
    assert bridge_chords != chorus_chords, f"{genre}: Bridge {bridge_chords} == Chorus {chorus_chords}"

    # Also verify direct generate_section_chord_map resolves all 7 sections cleanly
    direct_map = generate_section_chord_map(
        genre=genre,
        key=key,
        mode=mode,
        sections=[("intro", 4), ("verse", 4), ("pre_chorus", 4), ("chorus", 4), ("bridge", 4), ("solo", 4), ("outro", 4)],
        seed=42,
    )
    assert len(direct_map) == 28
    assert [direct_map[b] for b in range(5, 9)] != [direct_map[b] for b in range(13, 17)]

    # 2. Lead melody: Chorus sits measurably higher than Verse, Bridge has distinct contour,
    #    and ZERO identical 2-bar zig-zag loops across Verse/Chorus/Bridge!
    lead_tr = next(t for t in mid.tracks if t.name.lower().startswith("lead:"))
    lead_evs = _extract_track_notes(lead_tr)
    verse_lead = _notes_in_bar_range(lead_evs, 5, 12)
    chorus_lead = _notes_in_bar_range(lead_evs, 17, 24)
    bridge_lead = _notes_in_bar_range(lead_evs, 25, 28)
    solo_lead = _notes_in_bar_range(lead_evs, 29, 32)
    assert verse_lead and chorus_lead and bridge_lead and solo_lead

    mean_v_pitch = sum(p for _, p, _ in verse_lead) / float(len(verse_lead))
    mean_c_pitch = sum(p for _, p, _ in chorus_lead) / float(len(chorus_lead))
    assert mean_c_pitch > mean_v_pitch + 2.0, (
        f"{genre}: Chorus mean pitch ({mean_c_pitch:.1f}) did not lift above Verse ({mean_v_pitch:.1f})"
    )

    # First 2 bars vs next 2 bars inside Verse and across Verse vs Chorus vs Bridge must NOT be identical copies!
    v_contour = _bar_pitch_contour(lead_evs, 5, 4)
    c_contour = _bar_pitch_contour(lead_evs, 17, 4)
    b_contour = _bar_pitch_contour(lead_evs, 25, 4)
    assert v_contour[:2] != v_contour[2:4], f"{genre}: Verse repeated identical 2-bar loop {v_contour}"
    assert v_contour != c_contour
    assert b_contour != v_contour
    assert b_contour != c_contour

    # 3. Harmony & Drum texture evolution: Chorus denser/brighter than Intro, bar-1 crash in Chorus!
    keys_tr = next(t for t in mid.tracks if t.name.lower().startswith("keys:"))
    keys_evs = _extract_track_notes(keys_tr)
    intro_keys = _notes_in_bar_range(keys_evs, 1, 4)
    chorus_keys = _notes_in_bar_range(keys_evs, 17, 24)
    assert intro_keys and chorus_keys
    assert (len(chorus_keys) / 8.0) > (len(intro_keys) / 4.0), (
        f"{genre}: Chorus keys density did not open up over sparse Intro"
    )

    drum_tr = next(t for t in mid.tracks if t.name.lower().startswith("drums:"))
    drum_evs = _extract_track_notes(drum_tr)
    chorus_bar1_drums = _notes_in_bar_range(drum_evs, 17, 17)
    assert any(p == 49 for _, p, _ in chorus_bar1_drums), f"{genre}: Chorus bar 1 missing crash cymbal (49)"

    # 4. SEC_CONTRAST scores high across all sections
    sec_ranges = [
        ("intro", 1, 4),
        ("verse", 5, 12),
        ("pre_chorus", 13, 16),
        ("chorus", 17, 24),
        ("bridge", 25, 28),
        ("solo", 29, 32),
        ("outro", 33, 36),
    ]
    sec_contrast = compute_section_contrast(mid, sec_ranges)
    assert sec_contrast >= 0.35, f"{genre}: SEC_CONTRAST too low ({sec_contrast})"


# =============================================================================
# 5. DUET MODE: VOICE A & B ALTERNATE IN VERSE/BRIDGE & HARMONIZE IN CHORUS
# =============================================================================


def test_duet_mode_voices_alternate_in_verse_and_harmonize_in_chorus():
    plan = {
        "schema_version": "score_plan_v1",
        "prompt": "Funk soul duet with sax and guitar trading call and response in verses and harmonizing in chorus at 112 BPM in E dorian",
        "bpm": 112.0,
        "key": "E",
        "mode": "dorian",
        "time_signature": [4, 4],
        "genre": "funk",
        "seed": 20260711,
        "duration_bars": 24,
        "sections": [
            {"name": "Verse 1", "type": "verse", "bars": 8, "energy": 0.65, "tension": 0.55},
            {"name": "Chorus 1", "type": "chorus", "bars": 8, "energy": 0.90, "tension": 0.85},
            {"name": "Bridge", "type": "bridge", "bars": 8, "energy": 0.62, "tension": 0.68},
        ],
        "tension_curve": [0.55, 0.85, 0.68],
        "tracks": [
            {"role": "drums", "instrument": "drums", "density": 0.80},
            {"role": "bass", "instrument": "slap_bass", "octave": 2, "density": 0.80},
            {"role": "keys", "instrument": "clavinet", "octave": 4, "density": 0.72},
            {"role": "lead", "instrument": "sax", "octave": 4, "density": 0.75},
            {"role": "lead", "instrument": "guitar", "octave": 4, "density": 0.75},
        ],
    }

    parsed = score_plan_to_parsed_prompt(plan)
    arr = build_arrangement_from_plan(plan, parsed)
    assert arr.is_duet_mode is True
    mid = generate_score_plan_midi(arr, parsed)

    lead_tracks = [t for t in mid.tracks if t.name.lower().startswith("lead:")]
    assert len(lead_tracks) == 2
    voice_a = _extract_track_notes(lead_tracks[0])
    voice_b = _extract_track_notes(lead_tracks[1])

    def _active_bars(evs: List[Tuple[int, int, int]], start_bar: int, end_bar: int) -> Set[int]:
        return {
            (t // 1920) + 1
            for t, _, _ in _notes_in_bar_range(evs, start_bar, end_bar)
        }

    # In Verse (bars 1-8): Voice A plays bars 1-2 & 5-6; Voice B answers bars 3-4 & 7-8 (ZERO overlap!)
    va_verse = _active_bars(voice_a, 1, 8)
    vb_verse = _active_bars(voice_b, 1, 8)
    assert va_verse and vb_verse
    assert va_verse.isdisjoint(vb_verse), f"Duet voices overlapped in Verse: A={va_verse}, B={vb_verse}"

    # In Bridge (bars 17-24): Voice A and Voice B also trade cleanly without overlapping!
    va_bridge = _active_bars(voice_a, 17, 24)
    vb_bridge = _active_bars(voice_b, 17, 24)
    assert va_bridge and vb_bridge
    assert va_bridge.isdisjoint(vb_bridge), f"Duet voices overlapped in Bridge: A={va_bridge}, B={vb_bridge}"

    # In Chorus (bars 9-16): BOTH Voice A and Voice B sing TOGETHER in diatonic harmony!
    va_chorus_bars = _active_bars(voice_a, 9, 16)
    vb_chorus_bars = _active_bars(voice_b, 9, 16)
    overlap_chorus = va_chorus_bars & vb_chorus_bars
    assert len(overlap_chorus) >= 6, f"Duet voices did not harmonize together in Chorus: A={va_chorus_bars}, B={vb_chorus_bars}"

    # Harmony verification: Voice B pitches are distinct from Voice A (diatonic 3rd harmony, NOT unison!)
    va_c_pitches = [p for _, p, _ in _notes_in_bar_range(voice_a, 9, 16)]
    vb_c_pitches = [p for _, p, _ in _notes_in_bar_range(voice_b, 9, 16)]
    assert va_c_pitches != vb_c_pitches
    unison_ratio = sum(1 for a, b in zip(va_c_pitches, vb_c_pitches) if a == b) / float(max(1, min(len(va_c_pitches), len(vb_c_pitches))))
    assert unison_ratio < 0.35, f"Duet Chorus Voice B collapsed into unison with Voice A ({unison_ratio:.2%})"


# =============================================================================
# 6. ROUND-2 POLISH: STUDIO-GRADE SCOREPLANV1 SCALING (NO 4-BAR MINI-TILING)
# =============================================================================


@pytest.mark.parametrize("target_bars", [80, 92])
def test_scale_20_bar_score_plan_to_80_and_92_bars_builds_real_studio_form(target_bars: int):
    from multimodal_gen.server.neural_planner import (
        apply_request_overrides_to_plan,
        scale_score_plan_sections,
    )
    from multimodal_gen.synthesizers.neural_runtime import ScorePlanV1

    # Reproduces the exact 20-bar 4-bar-block input with a generic "Section" label
    short_plan: Dict[str, Any] = {
        "schema_version": "score_plan_v1",
        "prompt": "3 minute classic rock anthem at 120 BPM in A mixolydian",
        "bpm": 120.0,
        "key": "A",
        "mode": "mixolydian",
        "genre": "classic_rock",
        "seed": 20260777,
        "duration_bars": 20,
        "sections": [
            {"name": "Intro", "type": "intro", "bars": 4, "energy": 0.35, "tension": 0.30},
            {"name": "Verse", "type": "verse", "bars": 4, "energy": 0.60, "tension": 0.50},
            {"name": "Chorus", "type": "chorus", "bars": 4, "energy": 0.85, "tension": 0.80},
            {"name": "Bridge", "type": "bridge", "bars": 4, "energy": 0.65, "tension": 0.72},
            {"name": "Section", "type": "outro", "bars": 4, "energy": 0.30, "tension": 0.25},
        ],
        "chord_map": [
            {"bar": 1, "chord": "A"},
            {"bar": 5, "chord": "G"},
            {"bar": 9, "chord": "D"},
            {"bar": 13, "chord": "F#m"},
            {"bar": 17, "chord": "A"},
        ],
        "tension_curve": [0.30, 0.50, 0.80, 0.72, 0.25],
        "tracks": [
            {
                "role": "drums",
                "instrument": "drums",
                "activation": [
                    {"section": "Intro", "active": True},
                    {"section": "Verse", "active": True},
                    {"section": "Chorus", "active": True},
                    {"section": "Bridge", "active": True},
                    {"section": "Section", "active": True},
                ],
            },
            {
                "role": "bass",
                "instrument": "bass",
                "activation": [
                    {"section": "Intro", "active": False},
                    {"section": "Verse", "active": True},
                    {"section": "Chorus", "active": True},
                    {"section": "Bridge", "active": True},
                    {"section": "Section", "active": False},
                ],
            },
            {"role": "keys", "instrument": "electric_guitar", "octave": 3},
            {"role": "lead", "instrument": "overdrive_guitar", "octave": 4},
        ],
    }

    # Direct scale_score_plan_sections check
    scaled_secs, clone_map = scale_score_plan_sections(short_plan["sections"], target_bars)
    assert sum(int(s["bars"]) for s in scaled_secs) == target_bars
    assert all(int(s["bars"]) % 4 == 0 and int(s["bars"]) >= 4 for s in scaled_secs)
    assert not any("section" in str(s["name"]).lower() for s in scaled_secs)
    assert clone_map  # new studio section names mapped cleanly back to originals

    # Full apply_request_overrides_to_plan + strict frozen ScorePlanV1 validation
    scaled_plan = apply_request_overrides_to_plan(short_plan, duration_bars=target_bars)
    validated = ScorePlanV1.model_validate(scaled_plan)

    assert validated.duration_bars == target_bars
    assert sum(sec.bars for sec in validated.sections) == target_bars
    assert all(sec.bars % 4 == 0 and sec.bars >= 4 for sec in validated.sections)

    names = [sec.name for sec in validated.sections]
    # ZERO generic "Section" labels
    assert not any("section" in n.lower() for n in names), f"Generic Section label leaked: {names}"

    # AT MOST ONE Bridge (both by type and by name)
    bridges = [s for s in validated.sections if s.type == "bridge" or "bridge" in s.name.lower()]
    assert len(bridges) == 1, f"Expected exactly 1 Bridge, got: {[b.name for b in bridges]}"

    # AT MOST ONE Solo (valid ScorePlanV1 type="verse" with name="Solo")
    solos = [s for s in validated.sections if "solo" in s.name.lower()]
    assert len(solos) == 1 and 8 <= solos[0].bars <= 12

    # Extended 8-16 bar Verse & Chorus sections (NEVER 4-bar mini-blocks!)
    verses = [s for s in validated.sections if s.type == "verse" and "solo" not in s.name.lower()]
    choruses = [s for s in validated.sections if s.type == "chorus"]
    assert len(verses) >= 2 and len(choruses) >= 3
    assert all(8 <= s.bars <= 16 for s in verses), f"Verses not 8-16 bars: {[(s.name, s.bars) for s in verses]}"
    assert all(8 <= s.bars <= 16 for s in choruses), f"Choruses not 8-16 bars: {[(s.name, s.bars) for s in choruses]}"
    assert any(s.type == "pre_chorus" and 4 <= s.bars <= 8 for s in validated.sections)
    assert validated.sections[0].type == "intro" and 4 <= validated.sections[0].bars <= 8
    assert validated.sections[-1].type == "outro" and 4 <= validated.sections[-1].bars <= 8

    # Track activations mapped cleanly to EVERY new section name with no orphaned names
    bass_track = next(t for t in validated.tracks if t.role == "bass")
    assert bass_track.activation is not None
    act_map = {a.section: a.active for a in bass_track.activation}
    assert set(act_map.keys()) == set(names)
    assert act_map["Intro"] is False
    assert act_map["Outro"] is False
    assert act_map["Verse 1"] is True
    assert act_map["Chorus 1"] is True
    assert act_map["Final Chorus"] is True

    # Tension curve aligned cleanly with studio sections
    assert validated.tension_curve is not None
    assert len(validated.tension_curve) == len(validated.sections)

    # Chord map spans the entire song with real A -> A' -> B -> B' evolution inside 12-bar sections
    assert validated.chord_map is not None
    chords_by_bar = {c.bar: c.chord for c in validated.chord_map}
    assert len(chords_by_bar) == target_bars
    # Verse 1 starts at bar 5 (after 4-bar Intro) and is 12 bars -> A (5..8) != B' (13..16)
    v1_start = validated.sections[0].bars + 1
    v1_a = [chords_by_bar[v1_start + i] for i in range(4)]
    v1_b = [chords_by_bar[v1_start + 8 + i] for i in range(4)]
    assert v1_a != v1_b, f"12-bar Verse 1 repeated identical 4-bar chord tile: A={v1_a}, B={v1_b}"

    # Idempotency: re-applying overrides at the same duration_bars leaves the clean studio form intact
    rescaled = apply_request_overrides_to_plan(scaled_plan, duration_bars=target_bars)
    assert rescaled["sections"] == scaled_plan["sections"]
    assert rescaled["duration_bars"] == target_bars
