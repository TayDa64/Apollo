"""Slice 8 Round-2 Pillar 3 tests: G-Funk timbre, non-vocal analog DSP, legato & mix headroom."""

from __future__ import annotations

import mido
import numpy as np

from multimodal_gen.audio_renderer import AudioRenderer, MidiTempoMap, render_midi_with_fluidsynth
from multimodal_gen.auto_gain_staging import LUFSMeter
from multimodal_gen.hybrid_stem_renderer import (
    GENRE_HYBRID_PROFILES,
    TrackRoute,
    _render_track_patch_voice,
    classify_midi_tracks,
    render_hybrid_stems,
)
from multimodal_gen.instrument_patch import get_instrument_patch, validate_instrument_patch
from multimodal_gen.patch_voice_synth import (
    _freq_trajectory,
    synthesize_moog_bass_tone,
    synthesize_pfunk_lead_tone,
    synthesize_talkbox_tone,
    synthesize_whine_lead_tone,
)
from multimodal_gen.preset_system import PresetManager
from multimodal_gen.score_plan_adapter import build_arrangement_from_plan, score_plan_to_parsed_prompt
from multimodal_gen.score_plan_binder import _resolve_gm_program, generate_score_plan_midi
from multimodal_gen.true_peak_limiter import linear_to_db, measure_true_peak


SR = 44100


def test_gfunk_lead_gm_bindings_never_use_gm85_or_gm78() -> None:
    """Verify G-Funk leads bind to GM 87 / GM 73 / GM 79 and brass_stabs to GM 61 (NEVER GM 85/78/80)."""
    for inst in ("moog_lead", "pfunk_synth_lead", "pfunk_lead", "talkbox_lead", "talk_box", "talkbox"):
        prog = _resolve_gm_program("lead", inst, None, "g_funk")
        assert prog == 87, f"Expected GM 87 (Bass & Lead) for {inst}, got {prog}"
        assert prog not in (85, 78)

    for inst in ("sine_whistle", "smooth_whistle", "whistle_lead", "whistle"):
        prog = _resolve_gm_program("lead", inst, None, "g_funk")
        assert prog == 73, f"Expected GM 73 (Flute) for {inst}, got {prog}"
        assert prog not in (85, 78)

    assert _resolve_gm_program("lead", "whine_lead", None, "g_funk") == 79
    assert _resolve_gm_program("pad", "brass_stabs", "brass_funk_stabs", "g_funk") == 61

    # Confirm 4 distinct G-Funk archetype GM palettes remain disjoint
    palettes = [
        {_resolve_gm_program("keys", "rhodes", None, "g_funk"), _resolve_gm_program("bass", "moog_bass", None, "g_funk"), _resolve_gm_program("lead", "whine_lead", None, "g_funk")},
        {_resolve_gm_program("keys", "clavinet", None, "g_funk"), _resolve_gm_program("keys", "wah_guitar", None, "g_funk"), _resolve_gm_program("bass", "rubbery_bass", None, "g_funk"), _resolve_gm_program("lead", "moog_lead", None, "g_funk")},
        {_resolve_gm_program("keys", "wurlitzer", None, "g_funk"), _resolve_gm_program("bass", "moog_bass", None, "g_funk"), _resolve_gm_program("lead", "sine_whistle", None, "g_funk")},
        {_resolve_gm_program("keys", "clavinet", None, "g_funk"), _resolve_gm_program("bass", "moog_bass", None, "g_funk"), _resolve_gm_program("pad", "brass_stabs", "brass_funk_stabs", "g_funk"), _resolve_gm_program("lead", "whine_lead", None, "g_funk")},
    ]
    assert palettes == [{4, 38, 79}, {7, 28, 39, 87}, {5, 38, 73}, {7, 38, 61, 79}]

    # InstrumentPatch registry matches GM 87 and validates cleanly against frozen v1
    for name in ("talkbox", "pfunk_lead", "moog_lead", "pfunk_synth_lead"):
        patch = get_instrument_patch(name, genre="g_funk")
        assert patch is not None, f"Missing InstrumentPatch for {name}"
        assert patch.fallback.gm_program == 87
        validate_instrument_patch(patch)

    # Ensure moog_lead hint never misroutes to moog_bass
    lead_via_hint = get_instrument_patch("synth", genre="g_funk", pattern_hint="moog_lead")
    assert lead_via_hint is not None
    assert lead_via_hint.patch_profile.family == "pfunk_lead"
    assert lead_via_hint.fallback.gm_program == 87


def test_pad_brass_stabs_emits_synchronized_chords_gm61_and_routes_as_chords() -> None:
    """Pad: brass_stabs must bind to GM 61, emit synchronized multi-note chords, and classify as role='chords'."""
    plan = {
        "schema_version": "score_plan_v1",
        "prompt": "90s west coast Dogg Pound pocket G-Funk at 94 BPM in A dorian",
        "bpm": 94.0,
        "key": "A",
        "mode": "dorian",
        "time_signature": [4, 4],
        "genre": "g_funk",
        "seed": 20260804,
        "duration_bars": 8,
        "sections": [
            {"name": "Chorus 1", "type": "chorus", "bars": 8, "energy": 0.88, "tension": 0.80},
        ],
        "tension_curve": [0.70, 0.76, 0.80, 0.84, 0.82, 0.86, 0.88, 0.78],
        "tracks": [
            {"role": "drums", "instrument": "g_funk_kit", "density": 0.78},
            {"role": "bass", "instrument": "moog_bass", "octave": 2, "density": 0.72},
            {"role": "keys", "instrument": "clavinet", "octave": 4, "density": 0.65},
            {"role": "pad", "instrument": "brass_stabs", "pattern_hint": "brass_funk_stabs", "octave": 3, "density": 0.55},
            {"role": "lead", "instrument": "whine_lead", "octave": 5, "density": 0.60},
        ],
    }
    parsed = score_plan_to_parsed_prompt(plan)
    arr = build_arrangement_from_plan(plan, parsed)
    mid = generate_score_plan_midi(arr, parsed)

    brass_tr = next(t for t in mid.tracks if "brass_stabs" in t.name.lower())
    progs = [m.program for m in brass_tr if m.type == "program_change"]
    assert progs == [61], f"Expected GM 61 (Brass Section) on Pad: brass_stabs, got {progs}"

    # Verify synchronized multi-note chords (>= 2 simultaneous notes at exact same onset tick)
    tick = 0
    onsets: dict[int, list[int]] = {}
    for msg in brass_tr:
        tick += msg.time
        if msg.type == "note_on" and msg.velocity > 0:
            onsets.setdefault(tick, []).append(msg.note)
    assert onsets, "Pad: brass_stabs emitted zero notes"
    max_simultaneous = max(len(pitches) for pitches in onsets.values())
    assert max_simultaneous >= 2, f"Pad: brass_stabs collapsed to monophonic notes: {onsets}"

    # Verify hybrid_stem_renderer classifies Pad: brass_stabs as role='chords' (NEVER 'lead')
    routes = classify_midi_tracks(mid, genre="g_funk", fluidsynth_available=True)
    brass_route = next(r for r in routes if "brass_stabs" in r.track_name.lower())
    assert brass_route.role == "chords", f"Pad: brass_stabs misclassified as role={brass_route.role!r}"
    assert brass_route.backend == "fluidsynth"

    lead_route = next(r for r in routes if "whine_lead" in r.track_name.lower())
    assert lead_route.role == "lead"
    assert lead_route.programs == (79,)
    assert lead_route.backend == "patch_voice"
    assert lead_route.patch_family == "whine_lead"


def test_is_duet_mode_guarded_when_single_lead_track() -> None:
    """Single non-lyre lead track must NEVER flip is_duet_mode=True even with 'call and response' prompt."""
    single_lead_plan = {
        "schema_version": "score_plan_v1",
        "prompt": "90s west coast G-Funk with call and response synth lead duet vibe at 92 BPM in G dorian",
        "bpm": 92.0,
        "key": "G",
        "mode": "dorian",
        "time_signature": [4, 4],
        "genre": "g_funk",
        "seed": 20260802,
        "duration_bars": 8,
        "sections": [
            {"name": "Verse 1", "type": "verse", "bars": 4, "energy": 0.65, "tension": 0.50},
            {"name": "Chorus 1", "type": "chorus", "bars": 4, "energy": 0.85, "tension": 0.80},
        ],
        "tension_curve": [0.45, 0.50, 0.55, 0.62, 0.78, 0.84, 0.82, 0.72],
        "tracks": [
            {"role": "drums", "instrument": "g_funk_kit", "density": 0.75},
            {"role": "bass", "instrument": "moog_bass", "octave": 2, "density": 0.70},
            {"role": "keys", "instrument": "rhodes", "octave": 3, "density": 0.60},
            {"role": "lead", "instrument": "whine_lead", "octave": 5, "density": 0.60},
        ],
    }
    parsed = score_plan_to_parsed_prompt(single_lead_plan)
    arr = build_arrangement_from_plan(single_lead_plan, parsed)
    assert arr.is_duet_mode is False
    assert getattr(arr, "score_plan_context").is_duet_mode is False

    # Adding a second non-lyre lead track enables duet mode properly
    dual_lead_plan = dict(single_lead_plan)
    dual_lead_plan["tracks"] = [
        *single_lead_plan["tracks"],
        {"role": "lead", "instrument": "moog_lead", "octave": 4, "density": 0.55},
    ]
    parsed_dual = score_plan_to_parsed_prompt(dual_lead_plan)
    arr_dual = build_arrangement_from_plan(dual_lead_plan, parsed_dual)
    assert arr_dual.is_duet_mode is True


def test_post_note_off_release_tail_and_tamed_vibrato() -> None:
    """Verify notes hold sustain up to note_off, decay smoothly after note_off, and gate vibrato cleanly."""
    dur_s = 0.35
    note_off_n = int(round(dur_s * SR))

    for name, wav in [
        ("pfunk_lead", synthesize_pfunk_lead_tone(392.0, dur_s, 0.82, SR)),
        ("talkbox_alias", synthesize_talkbox_tone(392.0, dur_s, 0.82, SR)),
        ("whine_lead", synthesize_whine_lead_tone(783.99, dur_s, 0.80, SR)),
        ("moog_bass", synthesize_moog_bass_tone(98.0, dur_s, 0.85, SR)),
    ]:
        # Buffer must include post-note_off release tail (~95-180 ms)
        tail_samples = wav.size - note_off_n
        assert tail_samples >= int(0.08 * SR), f"{name} missing post-note_off release tail: {tail_samples} samples"
        assert tail_samples <= int(0.19 * SR), f"{name} release tail exceeded 0.18s cap: {tail_samples} samples"

        # RMS right before note_off (0.25s..0.34s) stays strong relative to mid-sustain (0.12s..0.22s)
        mid_rms = float(np.sqrt(np.mean(wav[int(0.12 * SR) : int(0.22 * SR)] ** 2)))
        pre_off_rms = float(np.sqrt(np.mean(wav[int(0.25 * SR) : int(0.34 * SR)] ** 2)))
        end_tail_rms = float(np.sqrt(np.mean(wav[-int(0.02 * SR) :] ** 2)))
        assert pre_off_rms >= 0.55 * mid_rms, (
            f"{name} decayed prematurely before note_off: pre_off={pre_off_rms:.4f}, mid={mid_rms:.4f}"
        )
        assert end_tail_rms < 0.25 * pre_off_rms, (
            f"{name} failed to decay over post-note_off tail: end={end_tail_rms:.4f}, pre_off={pre_off_rms:.4f}"
        )

    # Short notes (< 0.50s) without CC1 have ZERO vibrato; long notes (>= 0.50s) have restrained <= 0.007 vibrato
    short_freqs = _freq_trajectory(
        440.0, int(0.35 * SR), SR, vibrato_hz=5.3, vibrato_depth=0.0065, note_duration_s=0.35
    )
    assert np.allclose(short_freqs, 440.0, atol=1e-6)

    long_freqs = _freq_trajectory(
        440.0, int(0.90 * SR), SR, vibrato_hz=5.3, vibrato_depth=0.0065, note_duration_s=0.90
    )
    # First 180ms delay stays flat
    assert np.allclose(long_freqs[: int(0.175 * SR)], 440.0, atol=1e-4)
    # After delay + ramp, vibrato engages softly within +/- 0.7% (~12 cents)
    max_dev_ratio = float(np.max(np.abs(long_freqs - 440.0))) / 440.0
    assert 0.0050 <= max_dev_ratio <= 0.0075

    # Explicit CC1=0 suppresses vibrato even on long notes
    zero_cc1_freqs = _freq_trajectory(
        440.0, int(0.90 * SR), SR, vibrato_hz=5.3, vibrato_depth=0.0065, note_duration_s=0.90, mod_wheel=0.0
    )
    assert np.allclose(zero_cc1_freqs, 440.0, atol=1e-6)


def test_hybrid_classification_routes_whistle_and_moog_leads_to_patch_voice() -> None:
    """sine_whistle/smooth_whistle/whistle_lead and moog_lead/pfunk_synth_lead route to patch_voice."""
    mid = mido.MidiFile(ticks_per_beat=480)
    meta = mido.MidiTrack()
    meta.append(mido.MetaMessage("set_tempo", tempo=652174, time=0))
    mid.tracks.append(meta)

    for idx, (tname, prog) in enumerate(
        [
            ("Lead: sine_whistle", 73),
            ("Lead: smooth_whistle", 73),
            ("Lead: whistle_lead", 73),
            ("Lead: moog_lead", 87),
            ("Lead: pfunk_synth_lead", 87),
        ]
    ):
        tr = mido.MidiTrack()
        tr.name = tname
        tr.append(mido.Message("program_change", program=prog, channel=idx, time=0))
        tr.append(mido.Message("note_on", note=74, velocity=88, channel=idx, time=0))
        tr.append(mido.Message("note_off", note=74, velocity=0, channel=idx, time=480))
        mid.tracks.append(tr)

    routes = classify_midi_tracks(mid, genre="g_funk", fluidsynth_available=True)
    by_name = {r.track_name: r for r in routes}
    assert by_name["Lead: sine_whistle"].backend == "patch_voice"
    assert by_name["Lead: sine_whistle"].patch_family == "whine_lead"
    assert by_name["Lead: smooth_whistle"].patch_family == "whine_lead"
    assert by_name["Lead: whistle_lead"].patch_family == "whine_lead"
    assert by_name["Lead: moog_lead"].backend == "patch_voice"
    assert by_name["Lead: moog_lead"].patch_family == "pfunk_lead"
    assert by_name["Lead: pfunk_synth_lead"].patch_family == "pfunk_lead"


def test_monophonic_legato_crossfade_and_continuous_pitchwheel() -> None:
    """Overlapping mono lead notes voice-steal without doubling, and continuous pitchwheel bends pitch."""
    mid = mido.MidiFile(ticks_per_beat=480)
    meta = mido.MidiTrack()
    meta.append(mido.MetaMessage("set_tempo", tempo=500000, time=0))  # 120 BPM (0.5s/beat)
    mid.tracks.append(meta)

    # Track 1: two overlapping whine_lead notes (note 2 starts 0.25s into 0.75s note 1)
    tr_mono = mido.MidiTrack()
    tr_mono.name = "Lead: whine_lead"
    tr_mono.append(mido.Message("note_on", note=74, velocity=96, channel=0, time=0))
    tr_mono.append(mido.Message("note_on", note=76, velocity=96, channel=0, time=240))
    tr_mono.append(mido.Message("note_off", note=74, velocity=0, channel=0, time=480))
    tr_mono.append(mido.Message("note_off", note=76, velocity=0, channel=0, time=240))
    mid.tracks.append(tr_mono)

    tempo_map = MidiTempoMap.from_midi_file(mid)
    total_samples = int(2.0 * SR)
    route_mono = TrackRoute(
        track_index=1,
        track_name="Lead: whine_lead",
        role="lead",
        backend="patch_voice",
        patch_family="whine_lead",
        programs=(80,),
        note_count=2,
    )
    rendered_mono = _render_track_patch_voice(
        tr_mono, tempo_map, route=route_mono, total_samples=total_samples, sample_rate=SR, genre="g_funk"
    )
    single_note = synthesize_whine_lead_tone(440.0 * (2.0 ** ((74 - 69) / 12.0)), 0.75, 96 / 127.0, SR)
    single_peak = float(np.max(np.abs(single_note)))
    # Overlap region (0.25s..0.75s): after 15ms crossfade, amplitude must stay single-voice (no 2x doubling!)
    overlap_steady = rendered_mono[int(0.30 * SR) : int(0.70 * SR)]
    assert float(np.max(np.abs(overlap_steady))) <= single_peak * 1.12

    # Track 2: single sustained note with upward +2st continuous pitchwheel trajectory
    def _render_with_bend(with_bend: bool) -> np.ndarray:
        tr = mido.MidiTrack()
        tr.name = "Lead: moog_lead"
        tr.append(mido.Message("note_on", note=69, velocity=95, channel=0, time=0))  # A4 = 440 Hz
        if with_bend:
            # Ramp pitchwheel smoothly from 0 -> +8191 (+2st -> B4 = 493.88 Hz) over beats 0.25..0.75
            steps = 8
            for step in range(steps):
                dt = 120 if step == 0 else 30
                val = int(round(8191 * (step + 1) / steps))
                tr.append(mido.Message("pitchwheel", pitch=val, channel=0, time=dt))
            tr.append(mido.Message("note_off", note=69, velocity=0, channel=0, time=600))
        else:
            tr.append(mido.Message("note_off", note=69, velocity=0, channel=0, time=930))
        rt = TrackRoute(
            track_index=1,
            track_name="Lead: moog_lead",
            role="lead",
            backend="patch_voice",
            patch_family="pfunk_lead",
            programs=(87,),
            note_count=1,
        )
        return _render_track_patch_voice(
            tr, tempo_map, route=rt, total_samples=int(1.6 * SR), sample_rate=SR, genre="g_funk"
        )

    dry = _render_with_bend(False)
    bent = _render_with_bend(True)

    # Measure dominant spectral peak in the second half (0.50s..0.90s): dry ~440 Hz, bent ~494 Hz
    seg_slice = slice(int(0.50 * SR), int(0.90 * SR))
    freqs_fft = np.fft.rfftfreq(seg_slice.stop - seg_slice.start, 1.0 / SR)
    dry_f0 = float(freqs_fft[int(np.argmax(np.abs(np.fft.rfft(dry[seg_slice]))))])
    bent_f0 = float(freqs_fft[int(np.argmax(np.abs(np.fft.rfft(bent[seg_slice]))))])
    assert 425.0 <= dry_f0 <= 455.0
    assert 475.0 <= bent_f0 <= 515.0
    assert bent_f0 - dry_f0 >= 40.0


def test_g_funk_90s_preset_registered_and_populates_values() -> None:
    """PresetManager resolves g_funk_90s cleanly so production_preset.preset_values is non-empty."""
    mgr = PresetManager()
    cfg = mgr.get_preset("g_funk_90s")
    assert cfg is not None
    assert cfg.name == "g_funk_90s"
    applied = mgr.apply_preset("g_funk_90s")
    preset_values = {k: pv.value for k, pv in applied.items()}
    assert preset_values, "g_funk_90s produced empty preset_values"
    assert "swing_amount" in preset_values
    assert 0.08 <= float(preset_values["swing_amount"]) <= 0.20
    assert "velocity_range" in preset_values


def test_gfunk_hybrid_profile_and_stereo_loudness_headroom(tmp_path) -> None:
    """Verify balanced G-Funk profile and stereo hybrid render landing in [-13.5, -9.5] LUFS & <= -0.9 dBTP."""
    prof = GENRE_HYBRID_PROFILES["g_funk"]
    assert prof.drums_weight == 1.22
    assert prof.bass_weight == 0.80
    assert prof.chords_weight == 0.48
    assert prof.lead_weight == 0.58
    assert prof.drum_highpass_hz == 50.0
    assert prof.bass_lowpass_hz == 380.0
    assert prof.bass_sub_boost_db == 1.5
    assert prof.chords_highpass_hz == 200.0
    assert prof.chords_lowpass_hz == 2800.0
    assert prof.lead_highpass_hz == 260.0
    assert prof.lead_lowpass_hz == 3600.0
    assert prof.master_lowpass_hz == 9400.0
    assert prof.reverb_wet == 0.12
    assert prof.reverb_decay_s == 0.60
    assert prof.sidechain_depth == 0.16

    # Build a 4-bar 92 BPM G-Funk MIDI with drums, Moog bass, Rhodes chords, and whine_lead
    mid = mido.MidiFile(ticks_per_beat=480)
    meta = mido.MidiTrack()
    meta.append(mido.MetaMessage("set_tempo", tempo=652174, time=0))  # ~92 BPM
    mid.tracks.append(meta)

    drums = mido.MidiTrack()
    drums.name = "Drums: g_funk_kit"
    events_d = []
    for bar in range(4):
        b0 = bar * 1920
        for kick_off in (0, 720, 960):
            events_d.append((b0 + kick_off, "note_on", 36, 112))
            events_d.append((b0 + kick_off + 120, "note_off", 36, 0))
        for sn_off in (480, 1440):
            events_d.append((b0 + sn_off, "note_on", 38, 108))
            events_d.append((b0 + sn_off + 120, "note_off", 38, 0))
        for hh in range(0, 1920, 240):
            events_d.append((b0 + hh, "note_on", 42, 72))
            events_d.append((b0 + hh + 90, "note_off", 42, 0))
    events_d.sort(key=lambda x: x[0])
    last_t = 0
    for t_tick, typ, note, vel in events_d:
        drums.append(mido.Message(typ, note=note, velocity=vel, channel=9, time=t_tick - last_t))
        last_t = t_tick
    mid.tracks.append(drums)

    bass = mido.MidiTrack()
    bass.name = "Bass: moog_bass"
    bass.append(mido.Message("program_change", program=38, channel=0, time=0))
    for bar in range(4):
        root = 43 if bar % 2 == 0 else 48
        for idx, (dur, pitch) in enumerate([(720, root), (240, root + 12), (480, root + 7), (480, root)]):
            bass.append(mido.Message("note_on", note=pitch, velocity=100, channel=0, time=0))
            bass.append(mido.Message("note_off", note=pitch, velocity=0, channel=0, time=dur))
    mid.tracks.append(bass)

    chords = mido.MidiTrack()
    chords.name = "Keys: rhodes"
    chords.append(mido.Message("program_change", program=4, channel=1, time=0))
    for bar in range(4):
        voicing = [55, 58, 62, 65] if bar % 2 == 0 else [60, 64, 67, 70]
        for i, p in enumerate(voicing):
            chords.append(mido.Message("note_on", note=p, velocity=76, channel=1, time=0))
        for i, p in enumerate(voicing):
            chords.append(mido.Message("note_off", note=p, velocity=0, channel=1, time=1680 if i == 0 else 0))
        # Short rest before next bar
        chords.append(mido.Message("note_on", note=voicing[0], velocity=0, channel=1, time=240))
    mid.tracks.append(chords)

    lead = mido.MidiTrack()
    lead.name = "Lead: whine_lead"
    lead.append(mido.Message("program_change", program=80, channel=2, time=0))
    lead_phrase = [(0, 86, 840), (840, 89, 840), (1920, 91, 960), (2880, 86, 720)]
    cur_t = 0
    for st, pitch, dur in lead_phrase:
        lead.append(mido.Message("note_on", note=pitch, velocity=90, channel=2, time=max(0, st - cur_t)))
        lead.append(mido.Message("note_off", note=pitch, velocity=0, channel=2, time=dur))
        cur_t = st + dur
    mid.tracks.append(lead)

    mid_path = tmp_path / "gfunk_r2_headroom.mid"
    mid.save(str(mid_path))

    renderer = AudioRenderer(use_fluidsynth=False, genre="g_funk", tail_seconds=0.8)
    mix, diags, _label = render_hybrid_stems(
        str(mid_path),
        sample_rate=SR,
        tail_seconds=0.8,
        genre="g_funk",
        soundfont_path=None,
        fluidsynth_executable=None,
        fluidsynth_available=False,
        render_fs_fn=render_midi_with_fluidsynth,
        render_procedural_track_fn=renderer._render_track_procedural,
        tempo_map_cls=MidiTempoMap,
    )
    assert mix is not None
    assert mix.ndim == 2 and mix.shape[1] == 2
    assert np.all(np.isfinite(mix))
    assert len(diags) == 4

    integrated_lufs = LUFSMeter(SR).measure_integrated(mix)
    true_peak_dbtp = linear_to_db(measure_true_peak(mix, oversampling=4))
    assert -13.5 <= integrated_lufs <= -9.5, (
        f"G-Funk hybrid render integrated loudness {integrated_lufs:.2f} LUFS outside [-13.5, -9.5] LUFS"
    )
    assert true_peak_dbtp <= -0.9, (
        f"G-Funk hybrid render true peak {true_peak_dbtp:.2f} dBTP exceeded -0.9 dBTP ceiling"
    )
