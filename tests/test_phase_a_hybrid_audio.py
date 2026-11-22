"""Phase A unit tests: InstrumentPatchV1 DSP voices, hybrid stem routing & tail guards."""

from __future__ import annotations

import mido
import numpy as np
import pytest

from multimodal_gen.audio_renderer import AudioRenderer, MidiTempoMap, render_midi_with_fluidsynth
from multimodal_gen.hybrid_stem_renderer import (
    classify_midi_tracks,
    compute_musical_end_tick,
    render_hybrid_stems,
)
from multimodal_gen.instrument_patch import get_instrument_patch, validate_instrument_patch
from multimodal_gen.patch_voice_synth import (
    synthesize_clean_808_tone,
    synthesize_moog_bass_tone,
    synthesize_patch_note,
    synthesize_rhodes_tone,
    synthesize_sax_tone,
    synthesize_talkbox_tone,
    synthesize_warm_pad_tone,
    synthesize_whine_lead_tone,
)


def test_new_phase_a_instrument_patches_validate_against_v1_contract():
    for family in ("talkbox", "whine_lead", "moog_bass", "rhodes", "sax", "sub_808"):
        patch = get_instrument_patch(family, genre="g_funk")
        assert patch is not None, f"Missing patch for {family}"
        validated = validate_instrument_patch(patch)
        assert validated.patch_id == patch.patch_id
        assert patch.synthesis_voice is not None

    # Pattern hint routing
    whine = get_instrument_patch("synth lead", genre="g_funk", pattern_hint="clean_whine_lead")
    assert whine is not None and whine.patch_profile.family == "whine_lead"
    moog = get_instrument_patch("bass", genre="g_funk", pattern_hint="funky_syncopated_bass")
    assert moog is not None and moog.patch_profile.family == "moog_bass"


def test_patch_voice_synth_voices_are_finite_warm_and_band_limited():
    sr = 44100
    samples = [
        ("rhodes", synthesize_rhodes_tone(261.63, 0.45, 0.8, sr)),
        ("moog_bass", synthesize_moog_bass_tone(98.0, 0.45, 0.85, sr, prev_freq=87.3)),
        ("talkbox", synthesize_talkbox_tone(392.0, 0.5, 0.8, sr, prev_freq=349.2)),
        ("whine_lead", synthesize_whine_lead_tone(783.99, 0.5, 0.78, sr, prev_freq=698.46)),
        ("sax", synthesize_sax_tone(440.0, 0.45, 0.76, sr)),
        ("pad", synthesize_warm_pad_tone(220.0, 0.6, 0.7, sr)),
        ("sub_808", synthesize_clean_808_tone(55.0, 0.5, 0.85, sr)),
        ("generic", synthesize_patch_note("talkbox", 392.0, 0.4, 0.75, sr, genre="g_funk")),
    ]
    for name, wav in samples:
        assert wav.size > 1000, f"{name} produced empty buffer"
        assert np.all(np.isfinite(wav)), f"{name} contains non-finite values"
        peak = float(np.max(np.abs(wav)))
        assert 0.05 < peak <= 1.0, f"{name} unexpected peak {peak}"
        # Verify spectral centroid stays well below harsh >5kHz threshold
        spec = np.abs(np.fft.rfft(wav.astype(np.float64)))
        freqs = np.fft.rfftfreq(wav.size, 1.0 / sr)
        centroid = float(np.sum(freqs * spec) / max(1e-9, float(np.sum(spec))))
        assert centroid < 3200.0, f"{name} too harsh: centroid={centroid:.1f}Hz"


def test_hybrid_routing_splits_gm_and_custom_tracks_cleanly():
    mid = mido.MidiFile(ticks_per_beat=480)
    meta = mido.MidiTrack()
    meta.append(mido.MetaMessage("set_tempo", tempo=652174, time=0))
    mid.tracks.append(meta)

    drums = mido.MidiTrack()
    drums.name = "Drums: kit"
    drums.append(mido.Message("note_on", note=36, velocity=100, channel=9, time=0))
    drums.append(mido.Message("note_off", note=36, velocity=0, channel=9, time=240))
    mid.tracks.append(drums)

    rhodes = mido.MidiTrack()
    rhodes.name = "Keys: rhodes [chord_bed]"
    rhodes.append(mido.Message("program_change", program=4, channel=0, time=0))
    rhodes.append(mido.Message("note_on", note=62, velocity=80, channel=0, time=0))
    rhodes.append(mido.Message("note_off", note=62, velocity=0, channel=0, time=960))
    mid.tracks.append(rhodes)

    talkbox = mido.MidiTrack()
    talkbox.name = "Lead: talkbox [smooth_portamento_lead]"
    talkbox.append(mido.Message("program_change", program=85, channel=1, time=0))
    talkbox.append(mido.Message("note_on", note=67, velocity=90, channel=1, time=0))
    talkbox.append(mido.Message("note_off", note=67, velocity=0, channel=1, time=960))
    mid.tracks.append(talkbox)

    krar = mido.MidiTrack()
    krar.name = "Strings: krar"
    krar.append(mido.Message("program_change", program=110, channel=2, time=0))
    krar.append(mido.Message("note_on", note=69, velocity=85, channel=2, time=0))
    krar.append(mido.Message("note_off", note=69, velocity=0, channel=2, time=480))
    mid.tracks.append(krar)

    routes = classify_midi_tracks(mid, genre="g_funk", fluidsynth_available=True, avoid_instruments=["808_distorted"])
    by_name = {r.track_name: r for r in routes}
    assert by_name["Drums: kit"].backend == "fluidsynth"
    assert by_name["Keys: rhodes [chord_bed]"].backend == "fluidsynth"
    assert by_name["Lead: talkbox [smooth_portamento_lead]"].backend == "patch_voice"
    assert by_name["Lead: talkbox [smooth_portamento_lead]"].patch_family == "talkbox"
    assert by_name["Strings: krar"].backend == "procedural"


def test_musical_end_tick_ignores_bloated_meta_tail(tmp_path):
    mid = mido.MidiFile(ticks_per_beat=480)
    meta = mido.MidiTrack()
    meta.append(mido.MetaMessage("set_tempo", tempo=500000, time=0))
    # Bloated 100-bar empty meta end_of_track
    meta.append(mido.MetaMessage("end_of_track", time=480 * 4 * 100))
    mid.tracks.append(meta)

    tr = mido.MidiTrack()
    tr.name = "Keys: rhodes"
    tr.append(mido.Message("program_change", program=4, channel=0, time=0))
    tr.append(mido.Message("note_on", note=60, velocity=90, channel=0, time=0))
    tr.append(mido.Message("note_off", note=60, velocity=0, channel=0, time=480 * 4))
    mid.tracks.append(tr)

    assert compute_musical_end_tick(mid) == 480 * 4

    mid_path = tmp_path / "bloated.mid"
    mid.save(str(mid_path))

    renderer = AudioRenderer(use_fluidsynth=False, genre="g_funk", tail_seconds=0.6)
    mix, diags, label = render_hybrid_stems(
        str(mid_path),
        sample_rate=44100,
        tail_seconds=0.6,
        genre="g_funk",
        soundfont_path=None,
        fluidsynth_executable=None,
        fluidsynth_available=False,
        render_fs_fn=render_midi_with_fluidsynth,
        render_procedural_track_fn=renderer._render_track_procedural,
        tempo_map_cls=MidiTempoMap,
    )
    assert mix is not None
    assert label == "procedural"
    assert len(diags) == 1
    # 1 bar at 120 BPM = 2.0s + 0.6s tail = 2.6s (NOT 200s!)
    dur_s = mix.shape[0] / 44100.0
    assert 2.0 <= dur_s <= 4.0
