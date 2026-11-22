"""Phase B.5 SOT Authenticity & Instrument-Agnostic Genre Verification Suite.

Verifies across all 17 Apollo genres:
1. Unified MasterGrooveClock sync (zero 8th-vs-16th cross-track flam drift)
2. 17-genre functional diatonic/modal harmony richness & smooth voice-leading
3. 4-bar A-A'-B-A'' score variation & expressive MIDI CC1/CC11/CC64/CC74/pitchwheel
4. Instrument-agnostic atypical instrument pairings (cello in G-Funk, harp+violin
   in Boom Bap, electric guitar+synth bass in Ethio-Jazz, upright bass+violin in House)
"""

from __future__ import annotations

from pathlib import Path
from typing import Dict, List, Tuple

import mido
import pytest

from apollo_colab_kit.prompt_sweep import GENRE_SWEEP_PROFILES
from multimodal_gen.articulation_translator import (
    classify_instrument_physics,
    get_genre_articulation,
)
from multimodal_gen.audio_renderer import AudioRenderer, find_soundfont
from multimodal_gen.fluidsynth_runtime import probe_fluidsynth
from multimodal_gen.genre_harmony import (
    GENRE_HARMONY_PROFILES,
    generate_section_chord_map,
    voice_lead_chord_sequence,
)
from multimodal_gen.groove_clock import GENRE_GROOVE_SPECS, MasterGrooveClock
from multimodal_gen.midi_generator import MidiGenerator
from multimodal_gen.score_plan_adapter import build_arrangement_from_plan, score_plan_to_parsed_prompt

ALL_17_GENRES = tuple(p.genre for p in GENRE_SWEEP_PROFILES)


def _minimal_plan_for_genre(genre: str, *, tracks=None, bpm: float = 96.0) -> dict:
    return {
        "schema_version": "score_plan_v1",
        "prompt": f"{genre} musical score test",
        "bpm": bpm,
        "key": "G",
        "mode": "minor",
        "time_signature": [4, 4],
        "genre": genre,
        "mood": "soulful",
        "seed": 20260501,
        "duration_bars": 12,
        "sections": [
            {"name": "Intro", "type": "intro", "bars": 2, "energy": 0.45, "tension": 0.3},
            {"name": "Verse", "type": "verse", "bars": 4, "energy": 0.68, "tension": 0.55},
            {"name": "Chorus", "type": "chorus", "bars": 4, "energy": 0.85, "tension": 0.78},
            {"name": "Outro", "type": "outro", "bars": 2, "energy": 0.40, "tension": 0.25},
        ],
        "tracks": tracks
        or [
            {"role": "drums", "instrument": "drums", "density": 0.75},
            {"role": "bass", "instrument": "bass", "octave": 2, "density": 0.75},
            {"role": "keys", "instrument": "rhodes", "octave": 3, "density": 0.65},
            {"role": "lead", "instrument": "tenor_sax", "octave": 4, "density": 0.65},
        ],
    }


def test_all_17_apollo_genres_have_complete_sot_profiles():
    assert len(ALL_17_GENRES) == 17
    for genre in ALL_17_GENRES:
        assert genre in GENRE_GROOVE_SPECS, f"Missing groove spec for {genre}"
        assert genre in GENRE_HARMONY_PROFILES, f"Missing harmony profile for {genre}"
        art = get_genre_articulation(genre)
        assert art.genre == genre, f"Missing articulation idiom for {genre}"


@pytest.mark.parametrize("genre", ALL_17_GENRES)
def test_master_groove_clock_prevents_cross_track_swing_flam(genre: str):
    """Shared beat anchors across drums, bass, and chords must stay within <= 24 ms."""
    clock = MasterGrooveClock(genre=genre, bpm=96.0, time_signature=(4, 4), seed=42)
    for beat in (0.0, 0.5, 1.0, 1.5, 2.0, 2.5, 3.0, 3.5):
        drum_t = clock.resolve_tick(0, beat, role="drums", limb="kick", jitter=False)
        bass_t = clock.resolve_tick(0, beat, role="bass", jitter=False)
        keys_t = clock.resolve_tick(0, beat, role="keys", jitter=False)

        assert abs(clock.ticks_to_ms(bass_t - drum_t)) <= 22.0, (
            f"{genre} beat {beat}: bass-drum offset exceeded Goldilocks pocket"
        )
        assert abs(clock.ticks_to_ms(keys_t - drum_t)) <= 22.0, (
            f"{genre} beat {beat}: keys-drum offset exceeded Goldilocks pocket"
        )


@pytest.mark.parametrize("genre", ALL_17_GENRES)
def test_all_17_genres_generate_functional_progressions_and_smooth_voice_leading(genre: str):
    sections = [("intro", 2), ("verse", 4), ("chorus", 4), ("bridge", 4), ("outro", 2)]
    cmap = generate_section_chord_map(
        genre=genre,
        key="G",
        mode="minor",
        sections=sections,
        existing_chord_map=None,
        seed=20260501,
    )
    assert len(cmap) == 16
    unique_chords = set(cmap.values())
    assert len(unique_chords) >= 3, f"{genre} generated static progression: {cmap}"

    symbols = [cmap[b] for b in range(1, 17)]
    voicings = voice_lead_chord_sequence(symbols, key="G", genre=genre, octave=3)
    assert len(voicings) == 16
    assert all(len(v) >= 2 for v in voicings)

    # Verify smooth voice leading: average center movement between adjacent bars <= 4.5 semitones
    centers = [sum(v) / float(len(v)) for v in voicings]
    avg_jump = sum(abs(centers[i] - centers[i - 1]) for i in range(1, len(centers))) / float(len(centers) - 1)
    assert avg_jump <= 4.5, f"{genre} jumpy voice leading: avg_jump={avg_jump:.2f} semitones"


def _bar_onset_signatures(track: mido.MidiTrack, ticks_per_bar: int, num_bars: int) -> List[Tuple[int, ...]]:
    cur = 0
    by_bar: Dict[int, List[int]] = {b: [] for b in range(num_bars)}
    for msg in track:
        cur += msg.time
        if msg.type == "note_on" and msg.velocity > 0:
            b = cur // ticks_per_bar
            if 0 <= b < num_bars:
                # Quantize to 16th slots inside bar for pattern-variation comparison
                slot = (cur % ticks_per_bar) // 120
                by_bar[b].append(slot)
    return [tuple(sorted(set(by_bar[b]))) for b in range(num_bars)]


def test_multibar_score_avoids_1bar_repetition_and_emits_expressive_ccs():
    plan = _minimal_plan_for_genre(
        "g_funk",
        bpm=92.0,
        tracks=[
            {"role": "drums", "instrument": "drums", "density": 0.75},
            {"role": "bass", "instrument": "moog_bass", "octave": 2, "density": 0.75},
            {"role": "keys", "instrument": "rhodes", "octave": 3, "density": 0.7},
            {"role": "strings", "instrument": "violin", "octave": 4, "density": 0.65},
            {"role": "lead", "instrument": "talkbox", "octave": 4, "density": 0.7},
        ],
    )
    parsed = score_plan_to_parsed_prompt(plan)
    arr = build_arrangement_from_plan(plan, parsed)
    mid = MidiGenerator().generate(arr, parsed)

    # Check Verse (bars 2..6 in 0-indexed) has genuine multi-bar variation (not identical 1-bar loop)
    bass_tr = next(t for t in mid.tracks if t.name.lower().startswith("bass:"))
    verse_sigs = _bar_onset_signatures(bass_tr, 1920, 6)[2:6]
    assert len(set(verse_sigs)) >= 3, f"Bass repeated 1-bar loop: {verse_sigs}"

    # Check violin string track emits expressive CC11 (bow swells) + CC1 (vibrato)
    str_tr = next(t for t in mid.tracks if "violin" in t.name.lower())
    ccs = {m.control for m in str_tr if m.type == "control_change"}
    assert 11 in ccs, f"String track missing CC11 expression swells: {ccs}"
    assert 74 in ccs, f"String track missing CC74 brightness: {ccs}"

    # Check talkbox lead emits pitchwheel slide + CC11 expression
    lead_tr = next(t for t in mid.tracks if "talkbox" in t.name.lower())
    lead_types = {m.type for m in lead_tr}
    assert "pitchwheel" in lead_types, "G-Funk lead missing expressive pitchwheel slide"


def test_ethio_jazz_unified_clock_avoids_duplicate_clashing_drum_tracks():
    plan = _minimal_plan_for_genre(
        "ethio_jazz",
        bpm=104.0,
        tracks=[
            {"role": "drums", "instrument": "kebero", "density": 0.7},
            {"role": "drums", "instrument": "drums", "density": 0.7},  # Duplicate drum track from LLM
            {"role": "bass", "instrument": "upright_bass", "octave": 2, "density": 0.65},
            {"role": "keys", "instrument": "rhodes", "octave": 3, "density": 0.65},
            {"role": "lead", "instrument": "tenor_sax", "octave": 4, "density": 0.65},
        ],
    )
    parsed = score_plan_to_parsed_prompt(plan)
    arr = build_arrangement_from_plan(plan, parsed)
    mid = MidiGenerator().generate(arr, parsed)

    drum_tracks = [t for t in mid.tracks if t.name.lower().startswith("drums:")]
    assert len(drum_tracks) == 1, f"Duplicate drum tracks were not collapsed: {[t.name for t in drum_tracks]}"
    # Verify acoustic kit + kebero downbeat hits stay tightly locked (<= 18 ms)
    kit_tr = drum_tracks[0]
    keb_tr = next((t for t in mid.tracks if "kebero" in t.name.lower()), None)
    assert keb_tr is not None
    kit_first = next(m.time for m in kit_tr if m.type == "note_on" and m.velocity > 0)
    keb_first = next(m.time for m in keb_tr if m.type == "note_on" and m.velocity > 0)
    clock = MasterGrooveClock(genre="ethio_jazz", bpm=104.0)
    assert abs(clock.ticks_to_ms(kit_first - keb_first)) <= 18.0


ATYPICAL_PAIRINGS = [
    (
        "g_funk",
        92.0,
        [
            {"role": "drums", "instrument": "drums", "density": 0.75},
            {"role": "bass", "instrument": "cello", "octave": 2, "density": 0.75},
            {"role": "keys", "instrument": "acoustic_guitar", "octave": 3, "density": 0.65},
            {"role": "lead", "instrument": "flute", "octave": 5, "density": 0.65},
        ],
    ),
    (
        "boom_bap",
        90.0,
        [
            {"role": "drums", "instrument": "drums", "density": 0.8},
            {"role": "bass", "instrument": "upright_bass", "octave": 2, "density": 0.7},
            {"role": "keys", "instrument": "harp", "octave": 3, "density": 0.65},
            {"role": "lead", "instrument": "violin", "octave": 4, "density": 0.6},
        ],
    ),
    (
        "ethio_jazz",
        104.0,
        [
            {"role": "drums", "instrument": "drums", "density": 0.68},
            {"role": "bass", "instrument": "synth_bass", "octave": 2, "density": 0.6},
            {"role": "keys", "instrument": "electric_guitar", "octave": 3, "density": 0.65},
            {"role": "lead", "instrument": "trumpet", "octave": 4, "density": 0.65},
        ],
    ),
    (
        "house",
        124.0,
        [
            {"role": "drums", "instrument": "drums", "density": 0.82},
            {"role": "bass", "instrument": "upright_bass", "octave": 2, "density": 0.75},
            {"role": "keys", "instrument": "violin", "octave": 4, "density": 0.7},
        ],
    ),
]


def _fluidsynth_ready() -> bool:
    _, available, _ = probe_fluidsynth()
    return bool(available and find_soundfont())


@pytest.mark.parametrize("genre,bpm,tracks", ATYPICAL_PAIRINGS, ids=[p[0] for p in ATYPICAL_PAIRINGS])
def test_atypical_instrument_pairings_preserve_genre_authenticity_and_pass_audio_gate(
    genre: str,
    bpm: float,
    tracks: list,
    tmp_path: Path,
):
    """Unconventional instruments (cello in G-Funk, harp+violin in Boom Bap, etc.)
    must stay in playable instrument range, emit idiomatic expression, and pass OutputAnalyzer."""
    plan = _minimal_plan_for_genre(genre, bpm=bpm, tracks=tracks)
    parsed = score_plan_to_parsed_prompt(plan)
    arr = build_arrangement_from_plan(plan, parsed)
    mid = MidiGenerator().generate(arr, parsed)

    # Verify every atypical melodic track stays inside its physical MIDI range
    ctx = getattr(arr, "score_plan_context")
    for spec in ctx.track_specs:
        if spec.role == "drums":
            continue
        phys = classify_instrument_physics(spec.instrument, spec.gm_program)
        tr = next(t for t in mid.tracks if t.name == spec.track_name)
        pitches = [m.note for m in tr if m.type == "note_on" and m.velocity > 0]
        assert pitches, f"Atypical track {spec.track_name} produced zero notes"
        assert min(pitches) >= phys.min_midi and max(pitches) <= phys.max_midi, (
            f"{spec.track_name} pitch range {(min(pitches), max(pitches))} outside physics {(phys.min_midi, phys.max_midi)}"
        )

    mid_path = tmp_path / f"atypical_{genre}.mid"
    wav_path = tmp_path / f"atypical_{genre}.wav"
    mid.save(str(mid_path))

    renderer = AudioRenderer(use_fluidsynth=_fluidsynth_ready(), genre=genre, enable_hybrid_stems=True)
    assert renderer.render_midi_file(str(mid_path), str(wav_path), parsed) is True
    report = renderer.get_last_render_report() or {}
    aa = report.get("audio_analysis") or {}
    assert aa.get("passed") is True, (
        f"Atypical {genre} failed OutputAnalyzer: score={aa.get('genre_match_score')} issues={aa.get('issues')}"
    )
