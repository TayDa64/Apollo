"""Tests for true bar-range / track-scoped sectional regeneration."""

from __future__ import annotations

import json
from pathlib import Path
from unittest.mock import MagicMock

import mido
import pytest

from multimodal_gen.server.config import OSCAddresses, SCHEMA_VERSION, ServerConfig
from multimodal_gen.server.osc_server import MusicGenOSCServer
from multimodal_gen.server.section_regenerator import (
    _extract_notes_and_controls,
    infer_song_context_from_midi,
    regenerate_section,
    splice_section_into_midi,
)
from multimodal_gen.server.worker import GenerationRequest
from multimodal_gen.utils import ScaleType


def _make_ethiopian_test_midi(path: Path, total_bars: int = 16, bpm: int = 90) -> Path:
    """Create a realistic 5-track Ethiopian MIDI file (Krar, Washint, Masenqo, Bass, Rhodes)."""
    tpb = 480
    ticks_per_bar = tpb * 4
    mf = mido.MidiFile(type=1, ticks_per_beat=tpb)

    meta = mido.MidiTrack()
    meta.append(mido.MetaMessage("track_name", name="Meta", time=0))
    meta.append(mido.MetaMessage("set_tempo", tempo=mido.bpm2tempo(bpm), time=0))
    meta.append(mido.MetaMessage("time_signature", numerator=4, denominator=4, time=0))
    meta.append(mido.MetaMessage("end_of_track", time=0))
    mf.tracks.append(meta)

    track_specs = [
        ("Lead: krar [plucked_rhythmic_motif]", 0, 110, 67),
        ("Lead: washint [airy_pentatonic_melody]", 1, 112, 74),
        ("Lead: masenqo [expressive_rhythmic_plucks]", 2, 111, 62),
        ("Bass: bass [warm_fingered_bassline]", 3, 33, 43),
        ("Keys: rhodes [chord_bed]", 4, 4, 55),
    ]

    for name, ch, prog, base_pitch in track_specs:
        tr = mido.MidiTrack()
        tr.append(mido.MetaMessage("track_name", name=name, time=0))
        tr.append(mido.Message("program_change", channel=ch, program=prog, time=0))
        prev_tick = 0
        for bar in range(total_bars):
            for beat in (0, 2):
                start = bar * ticks_per_bar + beat * tpb
                end = start + tpb
                pitch = base_pitch + (bar % 4)
                tr.append(mido.Message("note_on", channel=ch, note=pitch, velocity=88, time=start - prev_tick))
                tr.append(mido.Message("note_off", channel=ch, note=pitch, velocity=0, time=end - start))
                prev_tick = end
        tr.append(mido.MetaMessage("end_of_track", time=0))
        mf.tracks.append(tr)

    mf.save(str(path))
    return path


def test_infer_song_context_reads_generation_history_over_trap_soul_current(tmp_path: Path):
    midi_path = _make_ethiopian_test_midi(
        tmp_path / "ethiopian_90bpm_Gmixolydian_20261124_111012.mid"
    )
    metadata = {
        "version": "0.2.0",
        "current": {
            "prompt": "90 bpm",
            "parsed": {"bpm": 90, "key": "C", "scale": "minor", "genre": "trap_soul"},
            "outputs": {"midi": str(tmp_path / "trap_soul_90bpm_Cminor_20261124_210854.mid")},
        },
        "generation_history": [
            {
                "prompt": "ethiopian tezeta jazz groove with krar, washint flute, masenqo",
                "parsed": {"bpm": 90, "key": "G", "scale": "mixolydian", "genre": "ethiopian"},
                "outputs": {"midi": str(midi_path)},
            },
            {
                "prompt": "90 bpm",
                "parsed": {"bpm": 90, "key": "C", "scale": "minor", "genre": "trap_soul"},
                "outputs": {"midi": str(tmp_path / "trap_soul_90bpm_Cminor_20261124_210854.mid")},
            },
        ],
    }
    (tmp_path / "project_metadata.json").write_text(json.dumps(metadata), encoding="utf-8")

    ctx = infer_song_context_from_midi(midi_path)
    assert ctx["genre"] == "ethiopian"
    assert ctx["bpm"] == 90
    assert ctx["key"] == "G"
    assert ctx["mode"] == "mixolydian"
    assert "krar" in ctx["prompt"].lower()
    assert ctx["total_bars"] == 16


def test_infer_song_context_falls_back_to_render_report_and_filename(tmp_path: Path):
    midi_path = _make_ethiopian_test_midi(
        tmp_path / "eskista_135bpm_Csharpminor_20261122_200935.mid",
        total_bars=12,
        bpm=135,
    )
    # Without project_metadata.json or render report, filename + MIDI still resolves accurately
    ctx = infer_song_context_from_midi(midi_path)
    assert ctx["genre"] == "eskista"
    assert ctx["bpm"] == 135
    assert ctx["key"] == "C#"
    assert ctx["mode"] == "minor"
    assert ctx["total_bars"] == 12

    # With render report on a non-canonical filename, render report still resolves genre
    generic_midi = _make_ethiopian_test_midi(tmp_path / "my_custom_song.mid", total_bars=8, bpm=104)
    (tmp_path / "my_custom_song_render_report.json").write_text(
        json.dumps(
            {
                "genre_normalized": "ethiopian",
                "prompt_meta": {"genre": "ethiopian", "bpm": 104, "key": "D"},
                "soundfont_path": "assets/soundfonts/FluidR3_GM.sf2",
            }
        ),
        encoding="utf-8",
    )
    ctx2 = infer_song_context_from_midi(generic_midi)
    assert ctx2["genre"] == "ethiopian"
    assert ctx2["bpm"] == 104
    assert ctx2["key"] == "D"


def test_splice_section_preserves_outer_bars_clamps_boundary_and_respects_track_filter(tmp_path: Path):
    src_path = _make_ethiopian_test_midi(tmp_path / "src.mid", total_bars=16, bpm=90)
    src_midi = mido.MidiFile(str(src_path))
    ticks_per_bar = 480 * 4

    # Add a long note on track 1 that starts at bar 7 beat 2 and crosses into bar 8 (start_bar=8)
    src_notes_t1, src_ctrls_t1 = _extract_notes_and_controls(src_midi.tracks[1])
    crossing_start = 7 * ticks_per_bar + 2 * 480
    crossing_end = 9 * ticks_per_bar
    from multimodal_gen.server.section_regenerator import _build_track_from_events

    src_midi.tracks[1] = _build_track_from_events(
        src_notes_t1 + [(crossing_start, crossing_end, 0, 72, 95)],
        src_ctrls_t1,
    )

    # Create a 4-bar candidate MIDI with distinct high pitches
    cand = mido.MidiFile(type=1, ticks_per_beat=480)
    cand_tr = mido.MidiTrack()
    cand_tr.append(mido.MetaMessage("track_name", name="Lead: krar", time=0))
    cand_tr.append(mido.Message("program_change", channel=0, program=110, time=0))
    cand_tr.append(mido.Message("note_on", channel=0, note=84, velocity=100, time=0))
    cand_tr.append(mido.Message("note_off", channel=0, note=84, velocity=0, time=480))
    cand_tr.append(mido.MetaMessage("end_of_track", time=0))
    cand.tracks.append(cand_tr)

    # Track-scoped splice: ONLY regenerate Krar in bars 8..12
    spliced = splice_section_into_midi(
        source_midi=src_midi,
        candidate_midi=cand,
        start_bar=8,
        end_bar=12,
        target_tracks=["Lead: krar [plucked_rhythmic_motif]"],
        key="G",
        scale_type=ScaleType.MIXOLYDIAN,
        seed=42,
    )

    assert len(spliced.tracks) == len(src_midi.tracks)

    # Non-target tracks (2, 3, 4, 5) must be 100% bit-for-bit identical
    for idx in (2, 3, 4, 5):
        orig_notes, _ = _extract_notes_and_controls(src_midi.tracks[idx])
        new_notes, _ = _extract_notes_and_controls(spliced.tracks[idx])
        assert new_notes == orig_notes

    # Target track (1): outer bars preserved, crossing note clamped at bar 8, new note injected at bar 8
    start_tick = 8 * ticks_per_bar
    end_tick = 12 * ticks_per_bar
    t1_notes, t1_ctrls = _extract_notes_and_controls(spliced.tracks[1])

    # Boundary-crossing note must be clamped at start_tick (no bleed into regenerated window)
    crossing = [n for n in t1_notes if n[0] == crossing_start and n[3] == 72]
    assert len(crossing) == 1
    assert crossing[0][1] == start_tick

    # New candidate note must appear at start_tick with pitch 84 on channel 0
    injected = [n for n in t1_notes if start_tick <= n[0] < end_tick]
    assert any(n[3] == 84 and n[2] == 0 for n in injected)

    # Bars 12..16 must remain identical to original
    orig_after = [n for n in src_notes_t1 if n[0] >= end_tick]
    new_after = [n for n in t1_notes if n[0] >= end_tick]
    assert new_after == orig_after

    # Track name and program_change must remain intact
    assert any(getattr(m, "type", "") == "program_change" and getattr(m, "program", -1) == 110 for _, m in t1_ctrls)


def test_regenerate_section_end_to_end_ethiopian_preserves_genre_and_full_length(tmp_path: Path):
    src_path = _make_ethiopian_test_midi(
        tmp_path / "ethiopian_90bpm_Gmixolydian_20261124_111012.mid",
        total_bars=16,
        bpm=90,
    )
    metadata = {
        "version": "0.2.0",
        "current": {
            "prompt": "ethiopian tezeta jazz groove with krar, washint flute, masenqo, and warm upright bass at 90 bpm",
            "parsed": {"bpm": 90, "key": "G", "scale": "mixolydian", "genre": "ethiopian"},
            "outputs": {"midi": str(src_path)},
        },
        "generation_history": [
            {
                "prompt": "ethiopian tezeta jazz groove with krar, washint flute, masenqo, and warm upright bass at 90 bpm",
                "parsed": {"bpm": 90, "key": "G", "scale": "mixolydian", "genre": "ethiopian"},
                "outputs": {"midi": str(src_path)},
            }
        ],
    }
    (tmp_path / "project_metadata.json").write_text(json.dumps(metadata), encoding="utf-8")

    # Intentionally pass blank prompt / auto genre / blank key & mode (the exact failure case!)
    results = regenerate_section(
        source_midi_path=src_path,
        start_bar=8,
        end_bar=12,
        output_dir=tmp_path,
        target_tracks=[],
        prompt="",
        genre="auto",
        bpm=0,
        key="",
        mode="",
        seed=12345,
        render_audio=False,
    )

    assert results["genre"] == "ethiopian"
    assert results["bpm"] == 90
    assert results["key"] == "G"
    out_midi_path = Path(results["midi"])
    assert out_midi_path.exists()
    assert "ethiopian" in out_midi_path.name.lower()
    assert "trap_soul" not in out_midi_path.name.lower()

    orig_midi = mido.MidiFile(str(src_path))
    new_midi = mido.MidiFile(str(out_midi_path))
    assert len(new_midi.tracks) == len(orig_midi.tracks)

    # Verify full 16-bar song structure preserved (not collapsed to 4 bars!)
    ticks_per_bar = 480 * 4
    start_tick = 8 * ticks_per_bar
    end_tick = 12 * ticks_per_bar
    for track_idx in range(1, len(orig_midi.tracks)):
        orig_notes, _ = _extract_notes_and_controls(orig_midi.tracks[track_idx])
        new_notes, _ = _extract_notes_and_controls(new_midi.tracks[track_idx])
        assert [n for n in new_notes if n[0] < start_tick] == [n for n in orig_notes if n[0] < start_tick]
        assert [n for n in new_notes if n[0] >= end_tick] == [n for n in orig_notes if n[0] >= end_tick]
        assert any(start_tick <= n[0] < end_tick for n in new_notes)


def test_osc_handle_regenerate_source_midi_beats_stale_trap_soul_session(tmp_path: Path):
    src_path = _make_ethiopian_test_midi(
        tmp_path / "ethiopian_90bpm_Gmixolydian_20261124_111012.mid",
        total_bars=16,
        bpm=90,
    )

    server = MusicGenOSCServer(config=ServerConfig(verbose=False))
    server._client = MagicMock()
    fake_worker = MagicMock()
    fake_worker.is_busy.return_value = False
    fake_worker.submit.return_value = "task-eth-regen"
    server._gen_worker = fake_worker

    # Simulate stale trap_soul session request from earlier in the app session
    server._last_generation_request = GenerationRequest(
        request_id="old-trap",
        prompt="dark trap soul 808s",
        genre="trap_soul",
        bpm=87,
        key="C",
        mode="minor",
    )

    server._handle_regenerate(
        OSCAddresses.REGENERATE,
        json.dumps(
            {
                "schema_version": SCHEMA_VERSION,
                "request_id": "regen-eth-1",
                "start_bar": 8,
                "end_bar": 12,
                "tracks": [],
                "prompt": "",
                "options": {
                    "bpm": 0,
                    "key": "",
                    "mode": "",
                    "genre": "auto",
                    "source_midi": str(src_path),
                },
            }
        ),
    )

    assert fake_worker.submit.called
    submitted: GenerationRequest = fake_worker.submit.call_args[0][0]
    assert submitted.genre == "ethiopian"
    assert submitted.bpm == 90
    assert submitted.key == "G"
    assert submitted.mode == "mixolydian"
    assert submitted.options["source_midi"] == str(src_path)
    assert "trap_soul" not in submitted.genre.lower()


def test_splice_section_handles_different_tpb_and_end_bar_past_song_end(tmp_path: Path):
    src_path = _make_ethiopian_test_midi(tmp_path / "src_8bar.mid", total_bars=8, bpm=100)
    src_midi = mido.MidiFile(str(src_path))
    assert src_midi.ticks_per_beat == 480

    # Candidate uses 960 ticks_per_beat (2x source TPB)
    cand = mido.MidiFile(type=1, ticks_per_beat=960)
    tr = mido.MidiTrack()
    tr.append(mido.MetaMessage("track_name", name="Bass: bass", time=0))
    tr.append(mido.Message("program_change", channel=3, program=33, time=0))
    tr.append(mido.Message("note_on", channel=3, note=48, velocity=100, time=0))
    tr.append(mido.Message("note_off", channel=3, note=48, velocity=0, time=960))  # 1 beat at 960 tpb -> 480 ticks in src
    tr.append(mido.MetaMessage("end_of_track", time=0))
    cand.tracks.append(tr)

    # Splice bars 6..10 (extending 2 bars past original 8-bar end)
    spliced = splice_section_into_midi(
        source_midi=src_midi,
        candidate_midi=cand,
        start_bar=6,
        end_bar=10,
        target_tracks=["bass"],
        key="G",
        scale_type=ScaleType.MIXOLYDIAN,
        seed=7,
    )

    bass_notes, _ = _extract_notes_and_controls(spliced.tracks[4])
    start_tick = 6 * 480 * 4
    injected = [n for n in bass_notes if n[0] >= start_tick]
    assert len(injected) == 1
    assert injected[0][0] == start_tick
    assert injected[0][1] == start_tick + 480  # Correctly rescaled from 960 -> 480 ticks!
    assert injected[0][3] == 48


def test_generation_worker_routes_regeneration_with_source_midi_to_section_regenerator(tmp_path: Path):
    from multimodal_gen.server.worker import GenerationWorker

    src_path = _make_ethiopian_test_midi(
        tmp_path / "ethiopian_90bpm_Gmixolydian_20261124_111012.mid",
        total_bars=12,
        bpm=90,
    )

    completed = []
    worker = GenerationWorker(max_workers=1, completion_callback=completed.append)
    try:
        req = GenerationRequest(
            request_id="worker-regen-eth",
            prompt="",
            genre="auto",
            bpm=0,
            key="",
            mode="",
            duration_bars=4,
            output_dir=str(tmp_path),
            render_audio=False,
            options={
                "regeneration": True,
                "start_bar": 4,
                "end_bar": 8,
                "target_tracks": [],
                "source_midi": str(src_path),
                "seed": 999,
            },
        )
        task_id = worker.submit(req)
        future = worker._tasks[task_id].future
        assert future is not None
        result = future.result(timeout=30)

        assert result.success is True
        assert result.metadata["genre"] == "ethiopian"
        assert result.metadata["bpm"] == 90
        assert result.metadata["key"] == "G"
        assert Path(result.midi_path).exists()
        assert "ethiopian" in Path(result.midi_path).name.lower()
        assert "trap_soul" not in Path(result.midi_path).name.lower()
    finally:
        worker.shutdown(wait=True)


def test_track_matches_filter_handles_juce_prettified_display_names(tmp_path: Path):
    """Focused tracks in JUCE send prettified names like 'Krar (Lead)' or 'Rhodes (Keys)'."""
    from multimodal_gen.server.section_regenerator import _extract_track_profile, _track_matches_filter

    src_path = _make_ethiopian_test_midi(tmp_path / "ethiopian_90bpm_Gmixolydian_20261124_111012.mid")
    mf = mido.MidiFile(str(src_path))

    expectations = {
        "Krar (Lead)": [1],
        "Washint (Lead)": [2],
        "Masenqo (Lead)": [3],
        "Bass": [4],
        "Rhodes (Keys)": [5],
    }
    for display_name, expected_indices in expectations.items():
        matched_indices = [
            idx
            for idx, tr in enumerate(mf.tracks)
            if _extract_track_profile(tr)["note_count"] > 0
            and _track_matches_filter(_extract_track_profile(tr), [display_name])
        ]
        assert matched_indices == expected_indices, (
            f"Expected {display_name!r} -> {expected_indices}, got {matched_indices}"
        )


def test_append_agent_performances_handles_list_values_and_late_entries():
    """OfflineConductor.conduct_performance() returns Dict[str, List[NoteEvent]] with late-entering agents."""
    from types import SimpleNamespace

    from multimodal_gen.server.section_regenerator import _append_agent_performances

    mf = mido.MidiFile(type=1, ticks_per_beat=480)
    bar_ticks = 480 * 4
    max_ticks = 4 * bar_ticks  # 4-bar section (7680 ticks)

    performances = {
        "Krar": [
            SimpleNamespace(pitch=67, start_tick=0, duration_ticks=240, velocity=85, channel=0),
            SimpleNamespace(pitch=69, start_tick=480, duration_ticks=240, velocity=82, channel=0),
        ],
        # Late-entering Washint (starts at bar 32 in full-song score)
        "Washint": [
            SimpleNamespace(pitch=74, start_tick=32 * bar_ticks, duration_ticks=480, velocity=78, channel=0),
            SimpleNamespace(pitch=76, start_tick=32 * bar_ticks + 960, duration_ticks=480, velocity=80, channel=0),
        ],
        # Late-entering Kebero drums (channel 9, starts at bar 4)
        "Kebero": [
            SimpleNamespace(pitch=50, start_tick=4 * bar_ticks, duration_ticks=180, velocity=95, channel=9),
            SimpleNamespace(pitch=45, start_tick=4 * bar_ticks + 480, duration_ticks=180, velocity=88, channel=9),
        ],
    }

    _append_agent_performances(mf, performances, max_ticks=max_ticks, ticks_per_bar=bar_ticks)
    names = [tr.name for tr in mf.tracks]
    assert names == ["Krar", "Washint", "Kebero"]

    # Every appended track must have notes normalized within [0, max_ticks)
    for tr in mf.tracks:
        notes, _ = _extract_notes_and_controls(tr)
        assert len(notes) == 2
        assert all(0 <= s < max_ticks and e <= max_ticks for s, e, _ch, _p, _v in notes)


def test_inspect_midi_timing_keeps_initial_120bpm_before_later_tempo_change():
    from multimodal_gen.server.section_regenerator import _inspect_midi_timing

    mf = mido.MidiFile(type=1, ticks_per_beat=480)
    meta = mido.MidiTrack()
    meta.append(mido.MetaMessage("set_tempo", tempo=500000, time=0))  # 120 BPM
    meta.append(mido.MetaMessage("time_signature", numerator=4, denominator=4, time=0))
    meta.append(mido.MetaMessage("set_tempo", tempo=mido.bpm2tempo(72), time=480 * 4))  # later ritardando
    meta.append(mido.MetaMessage("time_signature", numerator=3, denominator=4, time=0))
    meta.append(mido.MetaMessage("end_of_track", time=0))
    mf.tracks.append(meta)

    timing = _inspect_midi_timing(mf)
    assert timing["bpm"] == 120
    assert timing["time_signature"] == (4, 4)


def test_regenerate_section_chaining_same_second_dedup_and_non_ethiopian_genre(tmp_path: Path):
    """Chained regenerations and non-Ethiopian genres (e.g. G-Funk) preserve identity & dedup filenames."""
    src_path = _make_ethiopian_test_midi(
        tmp_path / "g_funk_94bpm_Dminor_20261123_215153.mid",
        total_bars=16,
        bpm=94,
    )

    # First regeneration (bars 4..8, focused on Rhodes via JUCE display name)
    res1 = regenerate_section(
        source_midi_path=src_path,
        start_bar=4,
        end_bar=8,
        output_dir=tmp_path,
        target_tracks=["Rhodes (Keys)"],
        prompt="",
        genre="auto",
        bpm=0,
        key="",
        mode="",
        seed=101,
        render_audio=False,
    )
    assert res1["genre"] == "g_funk"
    assert res1["bpm"] == 94
    assert res1["key"] == "D"
    out1 = Path(res1["midi"])
    assert out1.exists()
    assert "g_funk" in out1.name.lower()
    assert "trap_soul" not in out1.name.lower()

    # Verify ONLY Rhodes (track 5) changed in bars 4..8; Krar/Washint/Masenqo/Bass untouched
    orig_mf = mido.MidiFile(str(src_path))
    mf1 = mido.MidiFile(str(out1))
    for idx in (1, 2, 3, 4):
        assert _extract_notes_and_controls(mf1.tracks[idx])[0] == _extract_notes_and_controls(orig_mf.tracks[idx])[0]
    rhodes_orig = _extract_notes_and_controls(orig_mf.tracks[5])[0]
    rhodes_new = _extract_notes_and_controls(mf1.tracks[5])[0]
    assert rhodes_new != rhodes_orig

    # Second regeneration immediately on out1 (same-second dedup + clamped negative start_bar)
    res2 = regenerate_section(
        source_midi_path=out1,
        start_bar=-2,
        end_bar=4,
        output_dir=tmp_path,
        target_tracks=[],
        prompt="",
        genre="auto",
        bpm=0,
        key="",
        mode="",
        seed=202,
        render_audio=False,
    )
    out2 = Path(res2["midi"])
    assert out2.exists()
    assert out2 != out1
    assert res2["genre"] == "g_funk"
    assert res2["regeneration"]["start_bar"] == 0
    assert res2["regeneration"]["end_bar"] == 4


