"""Slice 22.2 — Fast Post-Render Audio Audit & Progress Clamping Gate (G22.2-C1).

Verifies:
1. ``GenerationWorker._execute_task`` clamps premature ``>= 0.99`` / ``"complete"``
   progress emitted by ``run_generation()`` to ``<= 0.94`` (``"Auditing & finalizing mix..."``),
   emits ``0.96`` right before ``run_post_render_audio_audit()``, emits ``0.98`` right
   before ``normalize_result_sections()``, and reserves ``1.0`` (``GenerationStep.COMPLETE``)
   strictly for the final report immediately preceding ``completion_callback(result)``.
2. ``OutputAnalyzer().analyze(..., fast_post_render=True, max_duration_seconds=35.0)``
   and ``run_post_render_audio_audit()`` analyze a 120-second stereo 44.1 kHz WAV in
   well under ``3.0s`` while measuring true full-file peak/clipping/RMS/LUFS/silence/
   stereo width, selecting the active musical body for bounded spectral/percussive
   analysis, failing pure silence, and preserving exact ``to_dict()`` schema parity
   with full uncapped ``OutputAnalyzer.analyze()``.
"""

from __future__ import annotations

import time
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

import numpy as np
import pytest
import soundfile as sf

from multimodal_gen.output_analyzer import OutputAnalyzer
from multimodal_gen.server.config import GenerationStep
from multimodal_gen.server.worker import (
    GenerationRequest,
    GenerationResult,
    GenerationWorker,
    Task,
    run_post_render_audio_audit,
)


def _write_synthetic_120s_stereo_wav(
    wav_path: Path,
    *,
    sr: int = 44100,
    duration_sec: float = 120.0,
    inject_tail_clip_at_sec: Optional[float] = 112.0,
) -> Path:
    """Write a realistic 120s stereo 44.1 kHz WAV with silent intro/outro and active body."""
    rng = np.random.default_rng(22201)
    n = int(round(sr * duration_sec))
    audio = np.zeros((n, 2), dtype=np.float32)

    # Active musical body from 15s to 105s (90s active, 15s silent intro & 15s silent outro)
    body_start = int(15.0 * sr)
    body_end = int(105.0 * sr)
    body_n = body_end - body_start
    t = np.arange(body_n, dtype=np.float32) / float(sr)

    # Stereo neo-soul chord bed (distinct L/R harmonics -> measurable stereo width)
    left = (
        0.16 * np.sin(2.0 * np.pi * 220.0 * t)
        + 0.10 * np.sin(2.0 * np.pi * 329.63 * t)
        + 0.08 * np.sin(2.0 * np.pi * 659.25 * t)
        + 0.04 * np.sin(2.0 * np.pi * 1318.5 * t)
    )
    right = (
        0.16 * np.sin(2.0 * np.pi * 220.5 * t + 0.6)
        + 0.10 * np.sin(2.0 * np.pi * 440.0 * t + 0.9)
        + 0.08 * np.sin(2.0 * np.pi * 880.0 * t + 1.2)
        + 0.04 * np.sin(2.0 * np.pi * 1760.0 * t)
    )

    # Add steady kick/snare/hat transients across the body (~96 BPM)
    beat_sec = 60.0 / 96.0
    kick_n = int(0.08 * sr)
    kt = np.arange(kick_n, dtype=np.float32) / float(sr)
    kick_wave = (0.35 * np.sin(2.0 * np.pi * (68.0 - 28.0 * kt / 0.08) * kt) * np.exp(-kt / 0.03)).astype(np.float32)

    snare_n = int(0.06 * sr)
    st = np.arange(snare_n, dtype=np.float32) / float(sr)
    snare_wave = (0.22 * rng.standard_normal(snare_n).astype(np.float32) * np.exp(-st / 0.02)).astype(np.float32)

    num_beats = int(90.0 / beat_sec)
    for b in range(num_beats):
        pos = int(b * beat_sec * sr)
        if b % 2 == 0 and pos + kick_n <= body_n:
            left[pos : pos + kick_n] += kick_wave
            right[pos : pos + kick_n] += kick_wave
        elif pos + snare_n <= body_n:
            left[pos : pos + snare_n] += snare_wave
            right[pos : pos + snare_n] += snare_wave * 0.9

    audio[body_start:body_end, 0] = np.clip(left, -0.85, 0.85)
    audio[body_start:body_end, 1] = np.clip(right, -0.85, 0.85)

    # Optional full-scale clip burst OUTSIDE the 35s active body (in the tail) to prove
    # full-file peak & clipping detection runs over 100% of the WAV, not just the 35s slice.
    if inject_tail_clip_at_sec is not None:
        clip_pos = int(inject_tail_clip_at_sec * sr)
        clip_len = 256
        if clip_pos + clip_len < n:
            audio[clip_pos : clip_pos + clip_len, 0] = 1.0

    sf.write(str(wav_path), audio, sr, subtype="PCM_16")
    return wav_path


# ---------------------------------------------------------------------------
# Gate G22.2-C1 (Part A): Worker Progress Clamping & Monotonic Post-Render Steps
# ---------------------------------------------------------------------------


def test_g22_2_c1_worker_clamps_premature_complete_and_orders_post_render_steps(
    monkeypatch: pytest.MonkeyPatch,
    tmp_path: Path,
) -> None:
    import main as main_mod
    import multimodal_gen.server.worker as worker_mod

    wav_path = tmp_path / "render.wav"
    sr = 44100
    t = np.arange(sr * 2, dtype=np.float32) / sr
    tone = np.stack(
        [0.25 * np.sin(2.0 * np.pi * 440.0 * t), 0.25 * np.sin(2.0 * np.pi * 660.0 * t)],
        axis=1,
    ).astype(np.float32)
    sf.write(str(wav_path), tone, sr)

    timeline: List[Tuple[str, Any]] = []
    progress_events: List[Tuple[str, float, str]] = []
    completed_results: List[GenerationResult] = []

    def _on_progress(step: str, pct: float, msg: str) -> None:
        progress_events.append((step, float(pct), msg))
        timeline.append(("progress", (step, float(pct), msg)))

    def _on_complete(res: GenerationResult) -> None:
        completed_results.append(res)
        timeline.append(("completion_callback", res.task_id))

    real_audit = worker_mod.run_post_render_audio_audit
    real_norm = worker_mod.normalize_result_sections

    def _spy_audit(audio_path: str, target_genre: str = "") -> Optional[Dict[str, Any]]:
        timeline.append(("run_post_render_audio_audit", audio_path))
        return real_audit(audio_path, target_genre)

    def _spy_norm(*args: Any, **kwargs: Any) -> List[Dict[str, Any]]:
        timeline.append(("normalize_result_sections", None))
        return real_norm(*args, **kwargs)

    def _fake_run_generation(**kwargs: Any) -> Dict[str, Any]:
        cb = kwargs.get("progress_callback")
        assert callable(cb)
        cb("rendering_audio", 0.75, "Rendering audio...")
        # Premature >= 0.99 and 1.0/"complete" callbacks (mirroring main.py:2465)
        cb("rendering_audio", 0.995, "Almost done...")
        cb("complete", 1.0, "Generation complete!")
        return {
            "midi": str(tmp_path / "out.mid"),
            "audio": str(wav_path),
            "bpm": 92,
            "key": "G",
            "genre": "neo_soul",
            "sections": [],
            "samples": [],
        }

    monkeypatch.setattr(main_mod, "run_generation", _fake_run_generation)
    monkeypatch.setattr(worker_mod, "run_post_render_audio_audit", _spy_audit)
    monkeypatch.setattr(worker_mod, "normalize_result_sections", _spy_norm)

    worker = GenerationWorker(
        max_workers=1,
        progress_callback=_on_progress,
        completion_callback=_on_complete,
    )
    try:
        req = GenerationRequest(
            request_id="req-g22-2-c1",
            prompt="warm neo soul groove",
            genre="neo_soul",
            bpm=92,
            key="G",
            mode="minor",
            duration_bars=8,
            output_dir=str(tmp_path),
            render_audio=True,
            options={"neural_planner": "off"},
        )
        task = Task(id="t-g22-2-c1", request=req, request_id=req.request_id)
        res = worker._execute_task(task)
        assert res.success is True
        assert len(completed_results) == 1
        assert "audio_audit" in res.metadata
    finally:
        worker.shutdown(wait=False)

    audit_idx = next(i for i, (kind, _) in enumerate(timeline) if kind == "run_post_render_audio_audit")
    norm_idx = next(i for i, (kind, _) in enumerate(timeline) if kind == "normalize_result_sections")
    cb_idx = next(i for i, (kind, _) in enumerate(timeline) if kind == "completion_callback")

    # 1. Every progress event BEFORE run_post_render_audio_audit must be <= 0.96,
    #    and every event from run_generation() itself (before the 0.96 audit marker)
    #    must be clamped to <= 0.94 with zero premature "complete" step!
    pre_audit_progress = [payload for kind, payload in timeline[:audit_idx] if kind == "progress"]
    assert pre_audit_progress, "Expected progress events before post-render audit"
    # Last event immediately before audit is the worker's 0.96 marker
    assert pre_audit_progress[-1][1] == pytest.approx(0.96)

    from_run_gen = pre_audit_progress[:-1]
    assert any(
        pct == pytest.approx(0.94) and "Auditing & finalizing mix" in msg
        for _, pct, msg in from_run_gen
    ), f"Expected clamped 0.94 finalizing message, got: {from_run_gen}"
    for step, pct, _ in from_run_gen:
        assert pct <= 0.94, f"Premature progress {pct} escaped clamping before audit: {from_run_gen}"
        assert step.lower() != GenerationStep.COMPLETE, (
            f"Premature 'complete' step escaped clamping before audit: {from_run_gen}"
        )

    # 2. 0.98 is emitted between run_post_render_audio_audit and normalize_result_sections
    between_audit_and_norm = [
        payload for kind, payload in timeline[audit_idx + 1 : norm_idx] if kind == "progress"
    ]
    assert any(pct == pytest.approx(0.98) for _, pct, _ in between_audit_and_norm), (
        f"Expected 0.98 progress before normalize_result_sections, got: {between_audit_and_norm}"
    )

    # 3. 1.0 / "complete" is emitted ONLY once, strictly AFTER normalize_result_sections
    #    and immediately BEFORE completion_callback(result)
    complete_events = [
        (idx, payload)
        for idx, (kind, payload) in enumerate(timeline)
        if kind == "progress" and (payload[1] >= 0.99 or payload[0].lower() == GenerationStep.COMPLETE)
    ]
    assert len(complete_events) == 1, f"Expected exactly 1 final 1.0/complete event, got: {complete_events}"
    comp_idx, (comp_step, comp_pct, _) = complete_events[0]
    assert comp_step == GenerationStep.COMPLETE
    assert comp_pct == pytest.approx(1.0)
    assert norm_idx < comp_idx < cb_idx


# ---------------------------------------------------------------------------
# Gate G22.2-C1 (Part B): Fast Post-Render OutputAnalyzer on 120s Stereo WAV
# ---------------------------------------------------------------------------


def test_g22_2_c1_fast_post_render_120s_wav_under_3s_with_full_schema_and_metrics(
    tmp_path: Path,
) -> None:
    wav_120s = _write_synthetic_120s_stereo_wav(
        tmp_path / "song_120s.wav",
        sr=44100,
        duration_sec=120.0,
        inject_tail_clip_at_sec=112.0,
    )

    analyzer = OutputAnalyzer(sr=44100)
    t0 = time.perf_counter()
    fast_report = analyzer.analyze(
        str(wav_120s),
        target_genre="neo_soul",
        fast_post_render=True,
        max_duration_seconds=35.0,
    )
    fast_elapsed = time.perf_counter() - t0

    assert fast_elapsed < 3.0, f"Fast post-render audit on 120s WAV took {fast_elapsed:.3f}s (must be < 3.0s)"
    assert fast_report.analysis_error == ""
    assert fast_report.spectral is not None
    assert fast_report.drums is not None
    assert fast_report.piano is not None
    assert fast_report.genre_pack_mix_audit is not None
    assert 0.0 <= fast_report.genre_match_score <= 1.0

    # Active-body spectral features must reflect the musical body (not the 15s silent intro)
    spec = fast_report.spectral
    assert spec.centroid_hz > 150.0
    assert spec.rolloff_hz > spec.centroid_hz
    assert spec.bandwidth_hz > 0.0
    assert 0.0 <= spec.flatness <= 1.0
    assert 0.0 <= spec.sub_bass_energy_ratio <= 1.0
    assert len(spec.mfcc_mean) == 13
    assert len(spec.spectral_contrast) == 7
    assert spec.rms_mean > 0.0
    assert spec.rms_max >= spec.rms_mean
    assert spec.dynamic_range_db >= 0.0
    assert spec.integrated_lufs is not None and -45.0 < spec.integrated_lufs < -1.0
    # 30s of silence out of 120s -> ~0.25 full-file silence ratio (proves full-file RMS scan)
    assert spec.silence_ratio is not None and 0.18 <= spec.silence_ratio <= 0.35

    # Full-file peak/clipping & stereo width (clip burst was injected at t=112s outside the 35s body!)
    assert spec.peak_dbfs is not None and spec.peak_dbfs > -0.2
    assert spec.clipping_ratio is not None and spec.clipping_ratio > 0.0
    assert spec.stereo_width is not None and spec.stereo_width > 0.05

    # Schema & key parity between fast_post_render=True and default full mode
    short_wav = tmp_path / "song_3s.wav"
    sr = 44100
    t3 = np.arange(sr * 3, dtype=np.float32) / sr
    s3 = np.stack(
        [0.3 * np.sin(2.0 * np.pi * 440.0 * t3), 0.3 * np.sin(2.0 * np.pi * 660.0 * t3)],
        axis=1,
    ).astype(np.float32)
    sf.write(str(short_wav), s3, sr)

    full_report = analyzer.analyze(str(short_wav), target_genre="neo_soul")
    fast_short = analyzer.analyze(
        str(short_wav),
        target_genre="neo_soul",
        fast_post_render=True,
        max_duration_seconds=35.0,
    )
    full_dict = full_report.to_dict()
    fast_dict = fast_short.to_dict()

    for required_top in ("audio_path", "target_genre", "genre_match_score", "passed", "spectral", "drums", "piano", "genre_pack_mix_audit"):
        assert required_top in fast_dict, f"Missing top-level key '{required_top}' in fast report"
        assert required_top in full_dict, f"Missing top-level key '{required_top}' in full report"
    assert set(fast_dict["spectral"].keys()) == set(full_dict["spectral"].keys())
    assert set(fast_dict["drums"].keys()) == set(full_dict["drums"].keys())
    assert set(fast_dict["piano"].keys()) == set(full_dict["piano"].keys())

    # Worker helper run_post_render_audio_audit() also runs in < 3.0s on 120s WAV & exposes metrics
    t1 = time.perf_counter()
    worker_audit = run_post_render_audio_audit(str(wav_120s), "neo_soul")
    worker_elapsed = time.perf_counter() - t1
    assert worker_elapsed < 3.0, f"run_post_render_audio_audit on 120s WAV took {worker_elapsed:.3f}s"
    assert worker_audit is not None
    assert worker_audit["target_genre"] == "neo_soul"
    assert worker_audit["genre_pack_id"] == "neo_soul"
    assert "spectral" in worker_audit
    for key in (
        "centroid_hz",
        "sub_bass_energy_ratio",
        "dynamic_range_db",
        "integrated_lufs",
        "silence_ratio",
        "peak_dbfs",
        "clipping_ratio",
        "stereo_width",
    ):
        assert key in worker_audit["spectral"], f"Missing spectral key '{key}' in worker audit"


def test_g22_2_c1_fast_post_render_flags_pure_silence_120s_wav(tmp_path: Path) -> None:
    silent_wav = tmp_path / "silent_120s.wav"
    sr = 44100
    sf.write(str(silent_wav), np.zeros((sr * 120, 2), dtype=np.float32), sr, subtype="PCM_16")

    t0 = time.perf_counter()
    report = OutputAnalyzer(sr=sr).analyze(
        str(silent_wav),
        target_genre="g_funk",
        fast_post_render=True,
        max_duration_seconds=35.0,
    )
    elapsed = time.perf_counter() - t0

    assert elapsed < 3.0
    assert report.passed is False
    assert report.spectral is not None
    assert report.spectral.silence_ratio is not None and report.spectral.silence_ratio >= 0.99
    assert report.spectral.peak_dbfs is not None and report.spectral.peak_dbfs <= -100.0
    assert report.spectral.stereo_width == pytest.approx(0.0)
    assert any(i.category == "silence" for i in report.issues)
