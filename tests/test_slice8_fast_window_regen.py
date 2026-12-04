"""Slice 8 Pillar C Tests: Fast Window-Spliced Sectional Audio Regeneration.

Verifies:
1. Self-contained padded MIDI window extraction (`_build_padded_window_midi`)
   injects active tempo, time signature, bank select (CC0/CC32), program_change,
   and control_change state at tick 0 and cleanly terminates notes at pad_end_tick.
2. End-to-end 64-bar (~2.5 min) MIDI + stereo source WAV regeneration on an 8-bar
   window (`start_bar=40, end_bar=48, target_tracks=["lead"]`) produces:
   - `results["regeneration"]["audio_render_mode"] == "windowed_splice"`
   - `out_wav_path` with matching sample rate, channels, and exact sample length
   - Bit-for-bit identical samples strictly outside `[start_sample - crossfade, end_sample + crossfade]`
   - Click-free crossfade boundaries (bounded max adjacent sample delta, zero NaN/Inf)
   - Compact sibling render report with `"audio_render_mode": "windowed_splice"`
   - Exact wall-clock timing logged on a real FluidSynth + SoundFont render when available.
3. Missing or unreadable `source_wav` gracefully falls back to `"full_fallback"`.
4. `GenerationWorker` skips slow full-song `run_post_render_audio_audit()` when
   `regeneration.audio_render_mode == "windowed_splice"`, while preserving full
   post-render audio auditing on full-song generations.
"""

from __future__ import annotations

import json
import logging
import time
from pathlib import Path
from typing import Any, Dict

import mido
import numpy as np
import pytest
import soundfile as sf

from multimodal_gen.audio_renderer import MidiTempoMap, find_soundfont, resolve_fluidsynth_executable
from multimodal_gen.server.section_regenerator import (
    _build_padded_window_midi,
    _extract_notes_and_controls,
    regenerate_section,
)
from multimodal_gen.server.worker import GenerationRequest, GenerationWorker, Task

logger = logging.getLogger(__name__)


def _has_real_fluidsynth_and_sf() -> bool:
    sf_path = find_soundfont()
    return bool(resolve_fluidsynth_executable() and sf_path and Path(sf_path).is_file())


def _make_64bar_song_midi(path: Path, total_bars: int = 64, bpm: int = 102) -> Path:
    """Create a realistic 64-bar (~2.5 min @ 102 BPM) multi-track MIDI file."""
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
        ("Drums: kit", 9, None, 36, 100, 64),
        ("Bass: electric_bass", 1, 33, 40, 96, 64),
        ("Keys: rhodes", 2, 4, 52, 86, 56),
        ("Lead: synth_lead", 3, 81, 64, 92, 72),
    ]

    for name, ch, prog, base_pitch, cc7_vol, cc10_pan in track_specs:
        tr = mido.MidiTrack()
        tr.append(mido.MetaMessage("track_name", name=name, time=0))
        if prog is not None:
            tr.append(mido.Message("control_change", channel=ch, control=0, value=0, time=0))
            tr.append(mido.Message("control_change", channel=ch, control=32, value=0, time=0))
            tr.append(mido.Message("program_change", channel=ch, program=prog, time=0))
        tr.append(mido.Message("control_change", channel=ch, control=7, value=cc7_vol, time=0))
        tr.append(mido.Message("control_change", channel=ch, control=10, value=cc10_pan, time=0))

        prev_tick = 0
        for bar in range(total_bars):
            for beat in range(4):
                s = bar * ticks_per_bar + beat * tpb
                e = s + (tpb // 2 if ch == 9 else int(tpb * 0.85))
                if ch == 9:
                    pitch = 36 if beat in (0, 2) else 38
                else:
                    pitch = base_pitch + ((bar + beat) % 5) * 2
                vel = 92 if beat == 0 else 80
                tr.append(mido.Message("note_on", channel=ch, note=pitch, velocity=vel, time=s - prev_tick))
                tr.append(mido.Message("note_off", channel=ch, note=pitch, velocity=0, time=e - s))
                prev_tick = e
        tr.append(mido.MetaMessage("end_of_track", time=0))
        mf.tracks.append(tr)

    mf.save(str(path))
    return path


def _make_synthetic_stereo_wav(
    wav_path: Path,
    midi_path: Path,
    sample_rate: int = 44100,
    subtype: str = "PCM_16",
) -> Tuple_WavInfo:
    """Synthesize a smooth musical stereo source WAV matching exact MIDI duration."""
    mf = mido.MidiFile(str(midi_path))
    tempo_map = MidiTempoMap.from_midi_file(mf)
    ticks_per_bar = int(mf.ticks_per_beat) * 4
    max_tick = max(sum(int(m.time) for m in tr) for tr in mf.tracks)
    total_bars = max(1, (max_tick + ticks_per_bar - 1) // ticks_per_bar)
    total_samples = int(tempo_map.tick_to_sample(total_bars * ticks_per_bar, sample_rate))

    t = np.arange(total_samples, dtype=np.float64) / float(sample_rate)
    # Smooth low-distortion stereo bed (220 Hz + 330 Hz L, 220 Hz + 440 Hz R) at ~-16 dBFS RMS
    left = 0.14 * np.sin(2.0 * np.pi * 220.0 * t) + 0.08 * np.sin(2.0 * np.pi * 330.0 * t)
    right = 0.14 * np.sin(2.0 * np.pi * 220.0 * t + 0.25) + 0.08 * np.sin(2.0 * np.pi * 440.0 * t)
    stereo = np.stack([left, right], axis=1)
    sf.write(str(wav_path), stereo, sample_rate, subtype=subtype)
    return (total_samples, sample_rate, total_bars)


Tuple_WavInfo = tuple[int, int, int]


# =============================================================================
# 1. PADDED WINDOW MIDI STATE INJECTION & TERMINATION
# =============================================================================


def test_build_padded_window_midi_injects_active_state_and_terminates_notes(tmp_path: Path) -> None:
    midi_path = _make_64bar_song_midi(tmp_path / "rock_102bpm_Eminor.mid", total_bars=64, bpm=102)
    src_midi = mido.MidiFile(str(midi_path))

    # Inject a program change & CC7 update at bar 20 (well before pad_start_bar=39)
    ticks_per_bar = 480 * 4
    bar20_tick = 20 * ticks_per_bar
    lead_notes, lead_ctrls = _extract_notes_and_controls(src_midi.tracks[4])
    lead_ctrls.append((bar20_tick, mido.Message("program_change", channel=3, program=87, time=0)))
    lead_ctrls.append((bar20_tick, mido.Message("control_change", channel=3, control=7, value=110, time=0)))
    lead_ctrls.append((bar20_tick, mido.Message("control_change", channel=3, control=64, value=127, time=0)))
    # Also add a sustained note crossing pad_end_bar=49 to verify clean termination
    lead_notes.append((48 * ticks_per_bar, 52 * ticks_per_bar, 3, 76, 95))

    from multimodal_gen.server.section_regenerator import _build_track_from_events

    src_midi.tracks[4] = _build_track_from_events(lead_notes, lead_ctrls)

    win_midi, pad_s, pad_e, pad_s_tick, pad_e_tick = _build_padded_window_midi(
        spliced_midi=src_midi,
        start_bar=40,
        end_bar=48,
        total_song_bars=64,
    )

    assert pad_s == 39
    assert pad_e == 49
    window_ticks = pad_e_tick - pad_s_tick
    assert window_ticks == 10 * ticks_per_bar

    # Meta track has set_tempo (102 BPM) and time_signature (4/4) at tick 0
    meta_at_0 = []
    abs_t = 0
    for msg in win_midi.tracks[0]:
        abs_t += int(msg.time)
        if abs_t == 0 and msg.type in ("set_tempo", "time_signature"):
            meta_at_0.append(msg)
    assert any(m.type == "set_tempo" and m.tempo == mido.bpm2tempo(102) for m in meta_at_0)
    assert any(m.type == "time_signature" and m.numerator == 4 and m.denominator == 4 for m in meta_at_0)

    # Lead track (index 4) has active program=87 and CC7=110 at tick 0 (before any notes)
    lead_win = win_midi.tracks[4]
    tick0_msgs = []
    abs_t = 0
    for msg in lead_win:
        abs_t += int(msg.time)
        if abs_t == 0:
            tick0_msgs.append(msg)
    assert any(m.type == "program_change" and m.channel == 3 and m.program == 87 for m in tick0_msgs)
    assert any(m.type == "control_change" and m.channel == 3 and m.control == 7 and m.value == 110 for m in tick0_msgs)

    # Bank select (CC0/CC32) precedes program_change at tick 0
    bank_indices = [i for i, m in enumerate(tick0_msgs) if m.type == "control_change" and m.control in (0, 32)]
    prog_indices = [i for i, m in enumerate(tick0_msgs) if m.type == "program_change"]
    assert bank_indices and prog_indices and max(bank_indices) < min(prog_indices)

    # All shifted notes stay strictly within [0, window_ticks] and crossing note is clamped at window_ticks
    shifted_notes, shifted_ctrls = _extract_notes_and_controls(lead_win)
    assert len(shifted_notes) > 0
    assert all(0 <= s < e <= window_ticks for s, e, _ch, _p, _v in shifted_notes)
    clamped_long = [n for n in shifted_notes if n[3] == 76 and n[0] == 9 * ticks_per_bar]
    assert len(clamped_long) == 1 and clamped_long[0][1] == window_ticks

    # Sustain pedal CC64=0 release injected at window_ticks
    assert any(
        tick == window_ticks and getattr(m, "type", "") == "control_change" and getattr(m, "control", -1) == 64 and getattr(m, "value", -1) == 0
        for tick, m in shifted_ctrls
    )


# =============================================================================
# 2. 64-BAR WINDOWED SPLICE: BIT-EXACT OUTER SAMPLES, CLICK-FREE BOUNDARIES, TIMING
# =============================================================================


def _verify_64bar_windowed_splice_invariants(
    *,
    src_midi_path: Path,
    src_wav_path: Path,
    results: Dict[str, Any],
    start_bar: int,
    end_bar: int,
) -> None:
    regen = results["regeneration"]
    assert regen["audio_render_mode"] == "windowed_splice"
    assert isinstance(regen["audio_render_seconds"], float)
    assert regen["audio_render_seconds"] >= 0.0

    out_wav_path = Path(results["audio"])
    assert out_wav_path.exists() and out_wav_path.is_file()

    # Compact sibling render report recorded audio_render_mode == "windowed_splice"
    report_path = Path(results["render_report"])
    assert report_path.exists()
    report_data = json.loads(report_path.read_text(encoding="utf-8"))
    assert report_data["audio_render_mode"] == "windowed_splice"

    src_audio, src_sr = sf.read(str(src_wav_path), dtype="float64", always_2d=True)
    out_audio, out_sr = sf.read(str(out_wav_path), dtype="float64", always_2d=True)

    # 1. Exact sample rate, channel count, and total length match source_wav
    assert out_sr == src_sr
    assert out_audio.shape == src_audio.shape
    assert bool(np.isfinite(out_audio).all()), "Output WAV contains NaN or Inf!"

    # Compute exact sample boundaries
    spliced_midi = mido.MidiFile(str(results["midi"]))
    tempo_map = MidiTempoMap.from_midi_file(spliced_midi)
    ticks_per_bar = int(spliced_midi.ticks_per_beat) * 4
    start_sample = int(tempo_map.tick_to_sample(start_bar * ticks_per_bar, src_sr))
    end_sample = int(tempo_map.tick_to_sample(end_bar * ticks_per_bar, src_sr))
    xfade = int(regen["splice_window"]["crossfade_samples"])
    assert xfade == int(round(0.035 * src_sr))

    # 2. Samples strictly outside [start_sample - crossfade, end_sample + crossfade] are BIT-FOR-BIT IDENTICAL
    left_untouched_end = max(0, start_sample - xfade)
    right_untouched_start = min(src_audio.shape[0], end_sample + xfade)
    assert left_untouched_end > 0
    assert right_untouched_start < src_audio.shape[0]

    assert np.array_equal(out_audio[:left_untouched_end], src_audio[:left_untouched_end]), (
        f"Left untouched region modified! max_diff={float(np.max(np.abs(out_audio[:left_untouched_end] - src_audio[:left_untouched_end])))}"
    )
    assert np.array_equal(out_audio[right_untouched_start:], src_audio[right_untouched_start:]), (
        f"Right untouched region modified! max_diff={float(np.max(np.abs(out_audio[right_untouched_start:] - src_audio[right_untouched_start:])))}"
    )

    # Verify the target window WAS actually replaced (not silently left untouched)
    core_diff = float(np.max(np.abs(out_audio[start_sample:end_sample] - src_audio[start_sample:end_sample])))
    assert core_diff > 1e-3, "Regenerated audio window was not spliced into output WAV!"

    # 3. Splice boundaries are click-free: check max adjacent sample delta at BOTH crossfade seams
    # Measure baseline natural waveform delta inside source_wav & replaced core, and check seams
    seam_margin = 32
    left_entry = out_audio[max(0, left_untouched_end - seam_margin) : left_untouched_end + seam_margin]
    left_exit = out_audio[max(0, start_sample - seam_margin) : start_sample + seam_margin]
    right_entry = out_audio[max(0, end_sample - seam_margin) : end_sample + seam_margin]
    right_exit = out_audio[max(0, right_untouched_start - seam_margin) : min(out_audio.shape[0], right_untouched_start + seam_margin)]

    left_xfade_band = out_audio[max(0, left_untouched_end - 4) : start_sample + 4]
    right_xfade_band = out_audio[max(0, end_sample - 4) : min(out_audio.shape[0], right_untouched_start + 4)]

    for label, seg in (
        ("left_entry", left_entry),
        ("left_exit", left_exit),
        ("right_entry", right_entry),
        ("right_exit", right_exit),
        ("left_xfade_band", left_xfade_band),
        ("right_xfade_band", right_xfade_band),
    ):
        max_delta = float(np.max(np.abs(np.diff(seg, axis=0))))
        assert max_delta < 0.35, f"Click/discontinuity detected at {label}: max_adjacent_delta={max_delta:.4f}"


def test_64bar_windowed_splice_real_fluidsynth_and_timing(tmp_path: Path, capsys: pytest.CaptureFixture[str]) -> None:
    """Real FluidSynth 8-bar windowed splice on a 64-bar (~2.5 min) song."""
    if not _has_real_fluidsynth_and_sf():
        pytest.skip("FluidSynth executable or SoundFont not available in this environment")

    src_midi = _make_64bar_song_midi(
        tmp_path / "pop_102bpm_Eminor_20261203_120000.mid",
        total_bars=64,
        bpm=102,
    )
    src_wav = src_midi.with_suffix(".wav")
    total_samples, sr, total_bars = _make_synthetic_stereo_wav(src_wav, src_midi, sample_rate=44100)
    assert total_bars == 64
    assert total_samples / sr > 140.0  # ~150.6 seconds (~2.5 minutes)

    t0 = time.perf_counter()
    results = regenerate_section(
        source_midi_path=src_midi,
        start_bar=40,
        end_bar=48,
        output_dir=tmp_path,
        target_tracks=["lead"],
        prompt="energetic pop synth lead hook in E minor at 102 bpm",
        genre="pop",
        bpm=102,
        key="E",
        mode="minor",
        seed=8080,
        render_audio=True,
    )
    wall_seconds = time.perf_counter() - t0

    _verify_64bar_windowed_splice_invariants(
        src_midi_path=src_midi,
        src_wav_path=src_wav,
        results=results,
        start_bar=40,
        end_bar=48,
    )

    render_sec = results["regeneration"]["audio_render_seconds"]
    msg = (
        f"[Slice 8 Benchmark] 64-bar (~{total_samples / sr:.1f}s) song -> "
        f"8-bar windowed splice (bars 41-48, lead): "
        f"audio_render_seconds={render_sec:.3f}s, total_regen_wall_seconds={wall_seconds:.3f}s"
    )
    logger.info(msg)
    print(msg)

    # Sanity bound: windowed splice should be dramatically faster than full ~90s song render
    assert render_sec < 15.0, f"Windowed splice unexpectedly slow: {render_sec:.3f}s"


def test_64bar_windowed_splice_deterministic_mocked_fluidsynth(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    """Deterministic windowed splice verification independent of FluidSynth installation."""
    src_midi = _make_64bar_song_midi(
        tmp_path / "pop_102bpm_Eminor_mock.mid",
        total_bars=64,
        bpm=102,
    )
    src_wav = src_midi.with_suffix(".wav")
    _make_synthetic_stereo_wav(src_wav, src_midi, sample_rate=44100)

    # Create a dummy soundfont file so soundfont existence check passes cleanly
    dummy_sf = tmp_path / "dummy.sf2"
    dummy_sf.write_bytes(b"RIFFdummySF2")

    captured_window_bars: list[int] = []

    def _fake_render_fluidsynth(
        midi_path: str,
        output_path: str,
        soundfont_path: str | None = None,
        sample_rate: int = 44100,
        fluidsynth_executable: str | None = None,
    ) -> bool:
        wm = mido.MidiFile(midi_path)
        tm = MidiTempoMap.from_midi_file(wm)
        tpb_bar = int(wm.ticks_per_beat) * 4
        max_tick = max(sum(int(m.time) for m in tr) for tr in wm.tracks)
        bars = max(1, (max_tick + tpb_bar - 1) // tpb_bar)
        captured_window_bars.append(bars)
        n_samples = int(tm.tick_to_sample(max_tick, sample_rate)) + sample_rate  # +1s tail
        t = np.arange(n_samples, dtype=np.float64) / float(sample_rate)
        # Distinct smooth harmonic tone (330/495 Hz) so splice differs clearly from 220/330/440 Hz source
        sig_l = 0.09 * np.sin(2.0 * np.pi * 330.0 * t) + 0.05 * np.sin(2.0 * np.pi * 495.0 * t)
        sig_r = 0.09 * np.sin(2.0 * np.pi * 330.0 * t + 0.4) + 0.05 * np.sin(2.0 * np.pi * 660.0 * t)
        sf.write(output_path, np.stack([sig_l, sig_r], axis=1), sample_rate, subtype="PCM_16")
        return True

    import multimodal_gen.audio_renderer as ar_mod

    monkeypatch.setattr(ar_mod, "render_midi_with_fluidsynth", _fake_render_fluidsynth)

    results = regenerate_section(
        source_midi_path=src_midi,
        start_bar=40,
        end_bar=48,
        output_dir=tmp_path,
        target_tracks=["lead"],
        prompt="pop synth lead in E minor at 102 bpm",
        genre="pop",
        bpm=102,
        key="E",
        mode="minor",
        seed=4242,
        soundfont_path=str(dummy_sf),
        render_audio=True,
    )

    # Confirm FluidSynth ONLY rendered the 10-bar padded window (bars 39..49), NOT all 64 bars!
    assert captured_window_bars == [10]

    _verify_64bar_windowed_splice_invariants(
        src_midi_path=src_midi,
        src_wav_path=src_wav,
        results=results,
        start_bar=40,
        end_bar=48,
    )

    # Edge cases: start_bar=0 (song start) and end_bar=64 (song end)
    res_start = regenerate_section(
        source_midi_path=src_midi,
        start_bar=0,
        end_bar=4,
        output_dir=tmp_path,
        target_tracks=["lead"],
        genre="pop",
        bpm=102,
        key="E",
        mode="minor",
        seed=4243,
        soundfont_path=str(dummy_sf),
        render_audio=True,
    )
    assert res_start["regeneration"]["audio_render_mode"] == "windowed_splice"
    assert res_start["regeneration"]["splice_window"]["pad_start_bar"] == 0
    assert res_start["regeneration"]["splice_window"]["pad_end_bar"] == 5
    start_out, start_sr = sf.read(res_start["audio"], dtype="float64", always_2d=True)
    orig_wav, orig_sr = sf.read(str(src_wav), dtype="float64", always_2d=True)
    assert start_sr == orig_sr and start_out.shape == orig_wav.shape
    assert bool(np.isfinite(start_out).all())

    res_end = regenerate_section(
        source_midi_path=src_midi,
        start_bar=60,
        end_bar=64,
        output_dir=tmp_path,
        target_tracks=["lead"],
        genre="pop",
        bpm=102,
        key="E",
        mode="minor",
        seed=4244,
        soundfont_path=str(dummy_sf),
        render_audio=True,
    )
    assert res_end["regeneration"]["audio_render_mode"] == "windowed_splice"
    assert res_end["regeneration"]["splice_window"]["pad_start_bar"] == 59
    assert res_end["regeneration"]["splice_window"]["pad_end_bar"] == 64
    end_out, end_sr = sf.read(res_end["audio"], dtype="float64", always_2d=True)
    assert end_sr == orig_sr and end_out.shape == orig_wav.shape
    assert bool(np.isfinite(end_out).all())


# =============================================================================
# 3. GRACEFUL AUTOMATIC FALLBACK WHEN SOURCE WAV IS MISSING / UNREADABLE
# =============================================================================


def test_missing_source_wav_gracefully_falls_back_to_full_render(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    """Missing sibling source_wav triggers clean full_fallback without crashing."""
    src_midi = _make_64bar_song_midi(
        tmp_path / "pop_120bpm_Cminor_no_wav.mid",
        total_bars=8,
        bpm=120,
    )
    assert not src_midi.with_suffix(".wav").exists()

    fallback_called = {"count": 0}

    import multimodal_gen.audio_renderer as ar_mod

    orig_render = ar_mod.AudioRenderer.render_midi_file

    def _spy_render(self: Any, midi_path: str, output_path: str, parsed: Any = None) -> bool:
        fallback_called["count"] += 1
        # Write a quick valid stereo WAV so we verify end-to-end fallback wiring without slow render
        sr = 44100
        t = np.arange(sr, dtype=np.float64) / float(sr)
        wav = np.stack([0.1 * np.sin(2.0 * np.pi * 220.0 * t)] * 2, axis=1)
        sf.write(output_path, wav, sr, subtype="PCM_16")
        return True

    monkeypatch.setattr(ar_mod.AudioRenderer, "render_midi_file", _spy_render)
    _ = orig_render

    results = regenerate_section(
        source_midi_path=src_midi,
        start_bar=2,
        end_bar=4,
        output_dir=tmp_path,
        target_tracks=["lead"],
        genre="pop",
        bpm=120,
        key="C",
        mode="minor",
        seed=101,
        render_audio=True,
    )

    assert fallback_called["count"] == 1
    assert results["regeneration"]["audio_render_mode"] == "full_fallback"
    assert isinstance(results["regeneration"]["audio_render_seconds"], float)
    assert Path(results["audio"]).exists()


def test_corrupt_source_wav_gracefully_falls_back_to_full_render(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    """Corrupt/unreadable source_wav falls back cleanly to full_fallback without crashing."""
    src_midi = _make_64bar_song_midi(
        tmp_path / "pop_120bpm_Cminor_corrupt_wav.mid",
        total_bars=8,
        bpm=120,
    )
    corrupt_wav = src_midi.with_suffix(".wav")
    corrupt_wav.write_bytes(b"NOT_A_VALID_WAV_HEADER_0000")

    import multimodal_gen.audio_renderer as ar_mod

    def _spy_render(self: Any, midi_path: str, output_path: str, parsed: Any = None) -> bool:
        sr = 44100
        wav = np.zeros((sr, 2), dtype=np.float32)
        sf.write(output_path, wav, sr, subtype="PCM_16")
        return True

    monkeypatch.setattr(ar_mod.AudioRenderer, "render_midi_file", _spy_render)

    results = regenerate_section(
        source_midi_path=src_midi,
        start_bar=2,
        end_bar=4,
        output_dir=tmp_path,
        target_tracks=["lead"],
        genre="pop",
        bpm=120,
        key="C",
        mode="minor",
        seed=202,
        render_audio=True,
    )

    assert results["regeneration"]["audio_render_mode"] == "full_fallback"
    assert Path(results["audio"]).exists()


# =============================================================================
# 4. WORKER.PY SKIPS SLOW FULL-SONG AUDIO AUDIT ON WINDOWED SPLICE ONLY
# =============================================================================


def test_worker_skips_post_render_audio_audit_on_windowed_splice_and_keeps_it_on_full_gen(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    import multimodal_gen.server.section_regenerator as regen_mod
    import multimodal_gen.server.worker as worker_mod

    src_midi = _make_64bar_song_midi(tmp_path / "worker_test.mid", total_bars=16, bpm=110)
    out_wav = tmp_path / "out.wav"
    sf.write(str(out_wav), np.zeros((4410, 2), dtype=np.float32), 44100)

    audit_calls: list[tuple[str, str]] = []

    def _spy_audit(audio_path: str, target_genre: str = "") -> Dict[str, Any]:
        audit_calls.append((audio_path, target_genre))
        return {"passed": True, "target_genre": target_genre, "genre_match_score": 0.9}

    monkeypatch.setattr(worker_mod, "run_post_render_audio_audit", _spy_audit)

    # Case A: Regeneration completing with audio_render_mode == "windowed_splice" -> MUST skip audit
    def _fake_regen_windowed(**kwargs: Any) -> Dict[str, Any]:
        return {
            "midi": str(src_midi),
            "audio": str(out_wav),
            "bpm": 110,
            "key": "E",
            "genre": "pop",
            "sections": [],
            "samples": [],
            "regeneration": {
                "source_midi": str(src_midi),
                "start_bar": 4,
                "end_bar": 8,
                "total_bars": 16,
                "tracks": ["lead"],
                "changed_note_count": 12,
                "audio_render_mode": "windowed_splice",
                "audio_render_seconds": 0.45,
            },
        }

    monkeypatch.setattr(regen_mod, "regenerate_section", _fake_regen_windowed)

    worker = GenerationWorker(max_workers=1)
    try:
        regen_req = GenerationRequest(
            request_id="req-fast-splice",
            prompt="pop lead repair",
            genre="pop",
            bpm=110,
            key="E",
            mode="minor",
            duration_bars=4,
            output_dir=str(tmp_path),
            render_audio=True,
            options={
                "regeneration": True,
                "start_bar": 4,
                "end_bar": 8,
                "target_tracks": ["lead"],
                "source_midi": str(src_midi),
            },
        )
        regen_task = Task(id="t-fast-splice", request=regen_req, request_id=regen_req.request_id)
        regen_res = worker._execute_task(regen_task)
        assert regen_res.success is True
        assert regen_res.metadata["regeneration"]["audio_render_mode"] == "windowed_splice"
        assert "audio_audit" not in regen_res.metadata
        assert len(audit_calls) == 0, "run_post_render_audio_audit MUST be skipped for windowed_splice!"

        # Case B: Full-song generation -> MUST still invoke run_post_render_audio_audit
        import main as main_mod

        def _fake_run_generation(**kwargs: Any) -> Dict[str, Any]:
            return {
                "midi": str(src_midi),
                "audio": str(out_wav),
                "bpm": 110,
                "key": "E",
                "genre": "pop",
                "sections": [],
                "samples": [],
            }

        monkeypatch.setattr(main_mod, "run_generation", _fake_run_generation)

        full_req = GenerationRequest(
            request_id="req-full-gen",
            prompt="upbeat pop song in E minor at 110 bpm",
            genre="pop",
            bpm=110,
            key="E",
            mode="minor",
            duration_bars=16,
            output_dir=str(tmp_path),
            render_audio=True,
            options={"neural_planner": "off"},
        )
        full_task = Task(id="t-full-gen", request=full_req, request_id=full_req.request_id)
        full_res = worker._execute_task(full_task)
        assert full_res.success is True
        assert len(audit_calls) == 1, "run_post_render_audio_audit MUST still run on full-song generations!"
        assert full_res.metadata.get("audio_audit", {}).get("passed") is True
    finally:
        worker.shutdown(wait=False)
