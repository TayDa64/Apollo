"""Ethiopian Genres SOT Overhaul Verification Suite.

Verifies all three Ethiopian sub-genres (``ethio_jazz``, ``ethiopian_traditional``,
and ``eskista``) end-to-end:
1. Authoritative ethnomusicological *qenet* interval tables (all 6 modes)
2. Qenet-consonant modal harmony sanitization (eliminating clashing chords like D#dim)
3. 100% *qenet* pitch purity on krar, bass, and melodic lead tracks (including ornaments)
4. Distinct sub-genre ensemble rules (e.g., zero Western drum kit in ethiopian_traditional)
5. Warm, naturally ringing nylon/gut krar (>= 1.15s) and goatskin kebero synthesis
6. End-to-end OutputAnalyzer audio quality gate across all 3 sub-genres
"""

from __future__ import annotations

from pathlib import Path
from typing import Any, Dict, List

import numpy as np
import pytest

from multimodal_gen.audio_renderer import AudioRenderer, find_soundfont
from multimodal_gen.ethiopian_sot import (
    QENET_INTERVALS,
    qenet_pitch_classes,
    sanitize_ethiopian_chord_map,
    select_qenet,
)
from multimodal_gen.fluidsynth_runtime import probe_fluidsynth
from multimodal_gen.midi_generator import MidiGenerator
from multimodal_gen.patch_voice_synth import synthesize_warm_kebero_hit, synthesize_warm_krar_tone
from multimodal_gen.score_plan_adapter import build_arrangement_from_plan, score_plan_to_parsed_prompt
from multimodal_gen.score_plan_binder import parse_chord_symbol


def _fluidsynth_ready() -> bool:
    _, available, _ = probe_fluidsynth()
    return bool(available and find_soundfont())


def _spectral_centroid_hz(audio: np.ndarray, sr: int = 44100) -> float:
    spec = np.abs(np.fft.rfft(audio.astype(np.float64)))
    freqs = np.fft.rfftfreq(audio.size, 1.0 / sr)
    return float(np.sum(freqs * spec) / max(1e-9, float(np.sum(spec))))


def _build_ethio_plan(genre: str) -> Dict[str, Any]:
    if genre == "ethiopian_traditional":
        return {
            "schema_version": "score_plan_v1",
            "prompt": "Traditional Azmari Bet tizita minor song with krar, washint, and kebero",
            "bpm": 88.0,
            "key": "A",
            "mode": "minor",
            "time_signature": [4, 4],
            "genre": "ethiopian_traditional",
            "mood": "nostalgic tizita",
            "seed": 20260601,
            "duration_bars": 12,
            "sections": [
                {"name": "Intro", "type": "intro", "bars": 4, "energy": 0.45, "tension": 0.3},
                {"name": "Verse", "type": "verse", "bars": 4, "energy": 0.65, "tension": 0.55},
                {"name": "Chorus", "type": "chorus", "bars": 4, "energy": 0.78, "tension": 0.72},
            ],
            "tracks": [
                {"role": "drums", "instrument": "kebero", "density": 0.65},
                {"role": "strings", "instrument": "krar", "octave": 4, "density": 0.6},
                {"role": "lead", "instrument": "washint", "octave": 4, "density": 0.6},
            ],
        }
    if genre == "eskista":
        return {
            "schema_version": "score_plan_v1",
            "prompt": "Energetic highland eskista shoulder dance in Bati minor with kebero, krar, and washint",
            "bpm": 124.0,
            "key": "D",
            "mode": "minor",
            "time_signature": [6, 8],
            "genre": "eskista",
            "mood": "joyful dance",
            "seed": 20260602,
            "duration_bars": 12,
            "sections": [
                {"name": "Intro", "type": "intro", "bars": 4, "energy": 0.65, "tension": 0.4},
                {"name": "Verse", "type": "verse", "bars": 4, "energy": 0.80, "tension": 0.65},
                {"name": "Chorus", "type": "chorus", "bars": 4, "energy": 0.92, "tension": 0.85},
            ],
            "tracks": [
                {"role": "drums", "instrument": "kebero", "density": 0.85},
                {"role": "bass", "instrument": "upright_bass", "octave": 2, "density": 0.7},
                {"role": "strings", "instrument": "krar", "octave": 4, "density": 0.75},
                {"role": "lead", "instrument": "washint", "octave": 4, "density": 0.75},
            ],
        }
    # ethio_jazz — deliberately includes Gemma 4's previously clashing Am -> D#dim -> G -> C chord_map!
    return {
        "schema_version": "score_plan_v1",
        "prompt": "Hypnotic 1970s Addis Ababa ethio-jazz in A Tizita Minor with Rhodes, upright bass, krar, kebero, and tenor sax",
        "bpm": 102.0,
        "key": "A",
        "mode": "minor",
        "time_signature": [4, 4],
        "genre": "ethio_jazz",
        "mood": "hypnotic tizita",
        "seed": 20260603,
        "duration_bars": 12,
        "sections": [
            {"name": "Intro", "type": "intro", "bars": 4, "energy": 0.50, "tension": 0.35},
            {"name": "Verse", "type": "verse", "bars": 4, "energy": 0.72, "tension": 0.60},
            {"name": "Chorus", "type": "chorus", "bars": 4, "energy": 0.84, "tension": 0.78},
        ],
        "chord_map": [
            {"bar": 1, "chord": "Am"},
            {"bar": 2, "chord": "D#dim"},
            {"bar": 3, "chord": "G"},
            {"bar": 4, "chord": "C"},
            {"bar": 5, "chord": "Am"},
            {"bar": 6, "chord": "D#dim"},
            {"bar": 7, "chord": "G"},
            {"bar": 8, "chord": "C"},
        ],
        "tracks": [
            {"role": "drums", "instrument": "kebero", "density": 0.7},
            {"role": "bass", "instrument": "upright_bass", "octave": 2, "density": 0.65},
            {"role": "keys", "instrument": "rhodes", "octave": 3, "density": 0.6},
            {"role": "lead", "instrument": "krar", "pattern_hint": "plucked_rhythmic_motif", "octave": 4, "density": 0.6},
            {"role": "lead", "instrument": "tenor_sax", "octave": 4, "density": 0.65},
        ],
    }


def test_authoritative_qenet_interval_tables():
    """Verify all 6 Ethiopian *qenet* modes match ethnomusicological intervals."""
    assert QENET_INTERVALS["tizita_major"] == (0, 2, 4, 7, 9)
    assert QENET_INTERVALS["tizita_minor"] == (0, 2, 3, 7, 8)
    assert QENET_INTERVALS["bati_major"] == (0, 4, 5, 7, 11)
    assert QENET_INTERVALS["bati_minor"] == (0, 3, 5, 7, 10)
    assert QENET_INTERVALS["ambassel"] == (0, 1, 5, 7, 8)
    assert QENET_INTERVALS["anchihoye"] == (0, 1, 5, 6, 9)
    # Every qenet is strictly pentatonic (5 unique pitch classes)
    for name, ivs in QENET_INTERVALS.items():
        assert len(set(ivs)) == 5, f"{name} is not 5-note pentatonic: {ivs}"


def test_sanitize_ethiopian_chord_map_eliminates_clashing_llm_chords():
    """Clashing LLM chords like D#dim and G against A Tizita Minor must be replaced."""
    clashing = {1: "Am", 2: "D#dim", 3: "G", 4: "C"}
    sanitized, qenet = sanitize_ethiopian_chord_map(
        genre="ethio_jazz",
        key="A",
        mode="minor",
        mood="hypnotic tizita",
        sections=[("verse", 4)],
        existing_chord_map=clashing,
    )
    assert qenet == "tizita_minor"
    assert sanitized[1] == "Am"  # Consonant tonic minor preserved
    assert sanitized[2] != "D#dim", f"Clashing D#dim was not replaced: {sanitized}"
    assert sanitized[3] != "G", f"Out-of-qenet G major was not replaced: {sanitized}"

    # Verify every sanitized chord stays consonant against A Tizita Minor (A, B, C, E, F)
    q_pcs = set(qenet_pitch_classes("A", "tizita_minor"))
    assert q_pcs == {9, 11, 0, 4, 5}
    for bar, sym in sanitized.items():
        parsed = parse_chord_symbol(sym, fallback_key="A", fallback_minor=True)
        outside = [pc for pc in parsed.pitch_classes() if pc not in q_pcs]
        assert len(outside) <= 1, f"Bar {bar} chord {sym} still has too many outside tones: {outside}"


@pytest.mark.parametrize("genre", ("ethio_jazz", "ethiopian_traditional", "eskista"))
def test_ethiopian_subgenres_enforce_100_percent_qenet_purity_and_ensemble_rules(genre: str):
    plan = _build_ethio_plan(genre)
    parsed = score_plan_to_parsed_prompt(plan)
    arr = build_arrangement_from_plan(plan, parsed)
    ctx = getattr(arr, "score_plan_context")
    assert ctx.qenet == select_qenet(genre, mode=plan["mode"], mood=plan["mood"])

    mid = MidiGenerator().generate(arr, parsed)
    q_pcs = set(qenet_pitch_classes(plan["key"], ctx.qenet))

    # Check 100% qenet pitch purity on krar, lead (tenor_sax / washint), and bass
    checked_tracks = 0
    for tr in mid.tracks:
        name_low = (tr.name or "").lower()
        if any(tok in name_low for tok in ("krar", "tenor_sax", "washint", "masenqo", "bass")):
            pitches = [m.note for m in tr if m.type == "note_on" and m.velocity > 0]
            assert pitches, f"{genre} track {tr.name} emitted zero notes"
            illegal = [p for p in pitches if (p % 12) not in q_pcs]
            assert not illegal, f"{genre} track {tr.name} leaked non-qenet pitches {illegal} (qenet={ctx.qenet})"
            checked_tracks += 1
    assert checked_tracks >= 2

    # ethiopian_traditional must have ZERO Western drum kit track (only Percussion: kebero)
    if genre == "ethiopian_traditional":
        drum_kit_tracks = [t for t in mid.tracks if (t.name or "").lower().startswith("drums:")]
        assert not drum_kit_tracks, f"ethiopian_traditional leaked Western drum kit: {[t.name for t in drum_kit_tracks]}"
        assert any("kebero" in (t.name or "").lower() for t in mid.tracks)


def test_warm_krar_and_kebero_synthesis_timbre_and_natural_ring():
    sr = 44100
    # Even for a short 0.25s MIDI note, warm krar must ring naturally >= 1.15s with warm centroid
    krar = synthesize_warm_krar_tone(440.0, 0.25, 0.75, sr)
    assert krar.size >= int(1.15 * sr)
    assert np.all(np.isfinite(krar))
    krar_centroid = _spectral_centroid_hz(krar, sr)
    assert krar_centroid < 1500.0, f"Warm krar too bright/harsh: {krar_centroid:.1f} Hz"

    for pitch in (63, 62):
        hit = synthesize_warm_kebero_hit(pitch, 0.85, sr)
        assert hit.size >= int(0.20 * sr)
        assert np.all(np.isfinite(hit))
        hit_centroid = _spectral_centroid_hz(hit, sr)
        assert hit_centroid < 1500.0, f"Warm kebero pitch={pitch} too bright: {hit_centroid:.1f} Hz"


@pytest.mark.parametrize("genre", ("ethio_jazz", "ethiopian_traditional", "eskista"))
@pytest.mark.parametrize("use_fs", (False, True), ids=("procedural", "hybrid"))
def test_all_three_ethiopian_subgenres_pass_output_analyzer(genre: str, use_fs: bool, tmp_path: Path):
    if use_fs and not _fluidsynth_ready():
        pytest.skip("FluidSynth + SoundFont not provisioned in this environment")

    plan = _build_ethio_plan(genre)
    parsed = score_plan_to_parsed_prompt(plan)
    arr = build_arrangement_from_plan(plan, parsed)
    mid = MidiGenerator().generate(arr, parsed)

    mid_path = tmp_path / f"{genre}_{'fs' if use_fs else 'proc'}.mid"
    wav_path = tmp_path / f"{genre}_{'fs' if use_fs else 'proc'}.wav"
    mid.save(str(mid_path))

    renderer = AudioRenderer(use_fluidsynth=use_fs, genre=genre, enable_hybrid_stems=True)
    assert renderer.render_midi_file(str(mid_path), str(wav_path), parsed) is True
    report = renderer.get_last_render_report() or {}
    aa = report.get("audio_analysis") or {}
    assert aa.get("passed") is True, (
        f"{genre} ({'hybrid' if use_fs else 'proc'}) failed OutputAnalyzer: "
        f"score={aa.get('genre_match_score')} issues={aa.get('issues')} spectral={aa.get('spectral')}"
    )

    # Verify krar routed to warm patch_voice and kebero routed to warm kebero synthesis
    diags: List[Dict[str, Any]] = report.get("hybrid_track_backends") or []
    krar_diags = [d for d in diags if "krar" in str(d.get("track", "")).lower()]
    assert krar_diags and krar_diags[0].get("patch_family") == "krar_warm"
    keb_diags = [d for d in diags if "kebero" in str(d.get("track", "")).lower()]
    assert keb_diags and keb_diags[0].get("patch_family") == "kebero_warm"

    # ethio_jazz must stay warm (NOT harsh bright pluck/cymbal spike)
    if genre == "ethio_jazz":
        centroid = float((aa.get("spectral") or {}).get("centroid_hz", 0.0))
        assert 850.0 <= centroid <= 2200.0, f"ethio_jazz centroid out of warm vintage range: {centroid:.1f} Hz"
