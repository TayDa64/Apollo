"""Dual 5-Genre Audio Quality Gate (Hybrid FluidSynth+Patch AND Procedural-only).

Verifies that golden ScorePlanV1 fixtures across g_funk, boom_bap, ethio_jazz,
trap_soul, and house generate authentic multi-track MIDI and pass OutputAnalyzer's
spectral, flatness, harmonic, and drum-presence targets in BOTH:
1. Procedural-only offline mode (use_fluidsynth=False) — always executed.
2. Hybrid FluidSynth + InstrumentPatchV1 mode (use_fluidsynth=True) — executed
   whenever FluidSynth + SoundFont are provisioned locally.
"""

from __future__ import annotations

import json
from pathlib import Path

import pytest

from multimodal_gen.audio_renderer import AudioRenderer, find_soundfont
from multimodal_gen.fluidsynth_runtime import probe_fluidsynth
from multimodal_gen.midi_generator import MidiGenerator
from multimodal_gen.score_plan_adapter import build_arrangement_from_plan, score_plan_to_parsed_prompt

FIXTURE_PATH = Path(__file__).parent / "fixtures" / "golden_score_plans_5genres.json"
GENRES = ("g_funk", "boom_bap", "ethio_jazz", "trap_soul", "house")


def _load_plan(genre: str) -> dict:
    plans = json.loads(FIXTURE_PATH.read_text(encoding="utf-8"))
    return plans[genre]


def _fluidsynth_ready() -> bool:
    _, available, _ = probe_fluidsynth()
    return bool(available and find_soundfont())


@pytest.mark.parametrize("genre", GENRES)
def test_5genre_procedural_only_passes_output_analyzer(genre: str, tmp_path: Path):
    plan = _load_plan(genre)
    parsed = score_plan_to_parsed_prompt(plan)
    arrangement = build_arrangement_from_plan(plan, parsed)

    midi = MidiGenerator().generate(arrangement, parsed)
    midi_path = tmp_path / f"{genre}_proc.mid"
    wav_path = tmp_path / f"{genre}_proc.wav"
    midi.save(str(midi_path))

    renderer = AudioRenderer(use_fluidsynth=False, genre=genre, enable_hybrid_stems=True)
    ok = renderer.render_midi_file(str(midi_path), str(wav_path), parsed)
    assert ok is True
    assert wav_path.is_file()

    report = renderer.get_last_render_report()
    assert report is not None
    assert report["renderer_path"] == "procedural"
    analysis = report.get("audio_analysis") or {}
    assert analysis.get("passed") is True, (
        f"{genre} (procedural) failed OutputAnalyzer: score={analysis.get('genre_match_score')} "
        f"issues={analysis.get('issues')}"
    )


@pytest.mark.skipif(not _fluidsynth_ready(), reason="FluidSynth + SoundFont not provisioned in this environment")
@pytest.mark.parametrize("genre", GENRES)
def test_5genre_hybrid_fluidsynth_passes_output_analyzer(genre: str, tmp_path: Path):
    plan = _load_plan(genre)
    parsed = score_plan_to_parsed_prompt(plan)
    arrangement = build_arrangement_from_plan(plan, parsed)

    midi = MidiGenerator().generate(arrangement, parsed)
    midi_path = tmp_path / f"{genre}_hybrid.mid"
    wav_path = tmp_path / f"{genre}_hybrid.wav"
    midi.save(str(midi_path))

    renderer = AudioRenderer(use_fluidsynth=True, genre=genre, enable_hybrid_stems=True)
    ok = renderer.render_midi_file(str(midi_path), str(wav_path), parsed)
    assert ok is True
    assert wav_path.is_file()

    report = renderer.get_last_render_report()
    assert report is not None
    assert report["renderer_path"] in ("hybrid", "fluidsynth")
    assert report["fluidsynth"]["success"] is True
    analysis = report.get("audio_analysis") or {}
    assert analysis.get("passed") is True, (
        f"{genre} (hybrid) failed OutputAnalyzer: score={analysis.get('genre_match_score')} "
        f"issues={analysis.get('issues')}"
    )
