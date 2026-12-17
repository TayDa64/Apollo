"""Slice 22.4D — Apollo Backend Gateway RAM Hygiene Audit & Trim Gate (G22.4-D1).

Verifies:
1. Post-job memory reclamation (``_reclaim_job_memory``) executes cleanly in ``finally:``
   blocks after full generation, sectional regeneration, post-render audio audit,
   instrument scans, neural stem generation/conditioning, reference analysis,
   output analysis, producer orchestration, and heavy AgentBridge tools — on BOTH
   success and exception/cancellation paths.
2. Stale module-level ``prompt_parser._instrument_service`` is cleared after worker
   tasks and cyclic references are collected deterministically without raising.
3. ``GenerationWorker._tasks``, ``MusicGenJSONRPCServer._results``, and
   ``MusicGenJSONRPCServer._progress`` stay strictly bounded, clear completed
   ``Future`` handles, preserve active/in-flight tasks, and strip giant base64
   audio blobs from retained in-memory records.
4. Zero regressions on existing JSON-RPC / HTTP / worker contracts.
"""

from __future__ import annotations

import base64
import gc
import io
import json
import math
import os
import struct
import subprocess
import sys
import urllib.request
import wave
import weakref
from pathlib import Path
from typing import Any, Dict, List, Optional

import pytest

from multimodal_gen import prompt_parser as prompt_parser_mod
from multimodal_gen.reference_analyzer import ReferenceAnalysis, ReferenceAnalyzer
from multimodal_gen.server import jsonrpc_server as jsonrpc_mod
from multimodal_gen.server import worker as worker_mod
from multimodal_gen.server.config import ErrorCode, SCHEMA_VERSION, ServerConfig
from multimodal_gen.server.jsonrpc_server import MusicGenJSONRPCServer
from multimodal_gen.server.worker import (
    GenerationRequest,
    GenerationResult,
    GenerationWorker,
    InstrumentScanWorker,
    Task,
    TaskStatus,
    _reclaim_job_memory,
    strip_large_base64_blobs,
)
from multimodal_gen.synthesizers.neural_stem import (
    NeuralStemProvider,
    StemProviderConfig,
)


# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------


def _make_sine_wav_bytes(
    duration_sec: float = 0.25,
    sample_rate: int = 22050,
    freq_hz: float = 440.0,
) -> bytes:
    nframes = max(1, int(round(duration_sec * sample_rate)))
    samples = [
        int(round(0.4 * 32767.0 * math.sin(2.0 * math.pi * freq_hz * i / sample_rate)))
        for i in range(nframes)
    ]
    buf = io.BytesIO()
    with wave.open(buf, "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(sample_rate)
        wf.writeframes(struct.pack(f"<{nframes}h", *samples))
    return buf.getvalue()


def _write_wav(path: Path, duration_sec: float = 0.25, sample_rate: int = 22050) -> Path:
    path.write_bytes(_make_sine_wav_bytes(duration_sec=duration_sec, sample_rate=sample_rate))
    return path


class _CyclicNode:
    """Helper class for testing cyclic garbage collection."""

    def __init__(self) -> None:
        self.partner: Optional["_CyclicNode"] = None


# ---------------------------------------------------------------------------
# 1. Reclamation helper & base64 scrubber unit invariants
# ---------------------------------------------------------------------------


def test_g224_d1_reclaim_helper_collects_cycles_and_never_raises(
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    a = _CyclicNode()
    b = _CyclicNode()
    a.partner = b
    b.partner = a
    ref_a = weakref.ref(a)
    del a, b

    # Seed module-level instrument service to prove release_prompt_parser_service clears it
    sentinel_service = object()
    prompt_parser_mod.set_instrument_service(sentinel_service)
    assert prompt_parser_mod._instrument_service is sentinel_service

    collected = _reclaim_job_memory(
        reason="g224_d1_unit",
        release_prompt_parser_service=True,
    )
    assert isinstance(collected, int)
    assert collected >= 0
    assert ref_a() is None
    assert prompt_parser_mod._instrument_service is None

    # Defensive: never raises even if gc.collect or set_instrument_service errors
    monkeypatch.setattr(gc, "collect", lambda *_a, **_kw: (_ for _ in ()).throw(RuntimeError("gc boom")))
    monkeypatch.setattr(
        prompt_parser_mod,
        "set_instrument_service",
        lambda *_a, **_kw: (_ for _ in ()).throw(RuntimeError("service boom")),
    )
    assert _reclaim_job_memory(reason="error_safe", release_prompt_parser_service=True) == 0


def test_g224_d1_strip_large_base64_blobs_preserves_normal_fields() -> None:
    giant_b64 = base64.b64encode(b"\x52\x49\x46\x46" + (b"\x01\x02\x03\x04" * 4000)).decode("ascii")
    giant_data_uri = "data:audio/wav;base64," + giant_b64
    giant_generic_b64 = "A" * 70_000
    normal_prompt = "Warm neo-soul groove at 92 BPM with Rhodes chords and acoustic drums"

    payload: Dict[str, Any] = {
        "prompt": normal_prompt,
        "bpm": 92,
        "audio_path": "C:/dev/apollo/output/song.wav",
        "conditioning_audio_base64": giant_b64,
        "nested": {
            "audio_wav_base64": giant_b64,
            "inline_uri": giant_data_uri,
            "generic_blob": giant_generic_b64,
            "small_text": "hello world",
            "raw_wav": b"\x00" * 1024,
        },
        "sections": [
            {"name": "Intro", "type": "intro", "start_bar": 1, "end_bar": 4, "bars": 4},
        ],
    }

    cleaned = strip_large_base64_blobs(payload)
    assert cleaned["prompt"] == normal_prompt
    assert cleaned["bpm"] == 92
    assert cleaned["audio_path"] == "C:/dev/apollo/output/song.wav"
    assert cleaned["sections"] == payload["sections"]
    assert cleaned["conditioning_audio_base64"].startswith("<stripped_base64:")
    assert cleaned["nested"]["audio_wav_base64"].startswith("<stripped_base64:")
    assert cleaned["nested"]["inline_uri"].startswith("<stripped_base64:")
    assert cleaned["nested"]["generic_blob"].startswith("<stripped_base64:")
    assert cleaned["nested"]["raw_wav"].startswith("<stripped_bytes:")
    assert cleaned["nested"]["small_text"] == "hello world"
    # Original input dict was not mutated in place
    assert payload["conditioning_audio_base64"] == giant_b64


# ---------------------------------------------------------------------------
# 2. GenerationWorker & InstrumentScanWorker memory hygiene
# ---------------------------------------------------------------------------


def test_g224_d1_worker_reclaims_memory_on_success_exception_and_cancel(
    monkeypatch: pytest.MonkeyPatch,
    tmp_path: Path,
) -> None:
    import main as main_mod

    reclaim_calls: List[Dict[str, Any]] = []
    real_reclaim = worker_mod._reclaim_job_memory

    def _spy_reclaim(*, reason: str = "", release_prompt_parser_service: bool = False) -> int:
        reclaim_calls.append(
            {
                "reason": reason,
                "release_prompt_parser_service": release_prompt_parser_service,
            }
        )
        return real_reclaim(
            reason=reason,
            release_prompt_parser_service=release_prompt_parser_service,
        )

    monkeypatch.setattr(worker_mod, "_reclaim_job_memory", _spy_reclaim)

    wav_file = _write_wav(tmp_path / "rendered.wav")
    call_mode = {"mode": "ok"}

    def _fake_run_generation(**kwargs: Any) -> Dict[str, Any]:
        # Simulate main.run_generation() leaking a module-level instrument service
        prompt_parser_mod.set_instrument_service(object())
        if call_mode["mode"] == "error":
            raise RuntimeError("synthetic render boom")
        if call_mode["mode"] == "cancel":
            raise InterruptedError("cancelled")
        return {
            "midi": str(tmp_path / "song.mid"),
            "audio": str(wav_file),
            "bpm": 96,
            "key": "C",
            "genre": "lofi",
            "sections": [{"name": "Verse 1", "type": "verse", "bars": 4}],
            "samples": [],
        }

    monkeypatch.setattr(main_mod, "run_generation", _fake_run_generation)
    monkeypatch.setattr(worker_mod, "run_post_render_audio_audit", lambda *_a, **_kw: {"passed": True})

    worker = GenerationWorker(max_workers=1)
    try:
        # Case A: Success path
        req_ok = GenerationRequest(
            request_id="req-ok",
            prompt="lofi beat",
            genre="lofi",
            output_dir=str(tmp_path),
            options={"neural_planner": "off"},
        )
        task_ok = Task(id="t-ok", request=req_ok, request_id="req-ok")
        task_ok.future = worker._executor.submit(lambda: None)
        task_ok.future.result(timeout=5.0)
        res_ok = worker._execute_task(task_ok)
        assert res_ok.success is True
        assert task_ok.future is None
        assert prompt_parser_mod._instrument_service is None
        assert any(
            c["reason"] == "generation_task" and c["release_prompt_parser_service"] is True
            for c in reclaim_calls
        )

        # Case B: Exception path
        reclaim_calls.clear()
        call_mode["mode"] = "error"
        req_err = GenerationRequest(
            request_id="req-err",
            prompt="lofi beat",
            genre="lofi",
            output_dir=str(tmp_path),
            options={"neural_planner": "off"},
        )
        task_err = Task(id="t-err", request=req_err, request_id="req-err")
        res_err = worker._execute_task(task_err)
        assert res_err.success is False
        assert res_err.error_code == ErrorCode.GENERATION_FAILED
        assert task_err.future is None
        assert prompt_parser_mod._instrument_service is None
        assert any(
            c["reason"] == "generation_task" and c["release_prompt_parser_service"] is True
            for c in reclaim_calls
        )

        # Case C: Cancellation path
        reclaim_calls.clear()
        call_mode["mode"] = "cancel"
        req_cancel = GenerationRequest(
            request_id="req-cancel",
            prompt="lofi beat",
            genre="lofi",
            output_dir=str(tmp_path),
            options={"neural_planner": "off"},
        )
        task_cancel = Task(id="t-cancel", request=req_cancel, request_id="req-cancel")
        res_cancel = worker._execute_task(task_cancel)
        assert res_cancel.success is False
        assert res_cancel.error_code == ErrorCode.GENERATION_CANCELLED
        assert task_cancel.future is None
        assert prompt_parser_mod._instrument_service is None
        assert any(
            c["reason"] == "generation_task" and c["release_prompt_parser_service"] is True
            for c in reclaim_calls
        )
    finally:
        worker.shutdown(wait=False)


def test_g224_d1_worker_bounded_task_retention_and_base64_scrub(
    monkeypatch: pytest.MonkeyPatch,
    tmp_path: Path,
) -> None:
    import main as main_mod

    giant_b64 = base64.b64encode(b"RIFF" + (b"\x11\x22\x33\x44" * 3000)).decode("ascii")

    def _fake_run_generation(**_kwargs: Any) -> Dict[str, Any]:
        return {
            "midi": str(tmp_path / "track.mid"),
            "audio": "",
            "bpm": 90,
            "key": "G",
            "genre": "g_funk",
            "sections": [{"name": "Verse 1", "type": "verse", "bars": 4}],
            "samples": [],
        }

    monkeypatch.setattr(main_mod, "run_generation", _fake_run_generation)

    worker = GenerationWorker(max_workers=1, max_retained_tasks=4)
    try:
        # Insert an active PENDING task that must NEVER be evicted by completed task pruning
        pending_task = Task(
            id="t-pending-keep",
            request=GenerationRequest(prompt="active pending"),
            request_id="req-pending",
            status=TaskStatus.PENDING,
        )
        with worker._lock:
            worker._tasks[pending_task.id] = pending_task

        task_ids: List[str] = []
        for idx in range(10):
            tid = f"t-done-{idx:02d}"
            req = GenerationRequest(
                request_id=f"req-{idx:02d}",
                prompt=f"smooth g-funk #{idx}",
                genre="g_funk",
                output_dir=str(tmp_path),
                options={
                    "neural_planner": "off",
                    "conditioning_audio_base64": giant_b64,
                },
            )
            task = Task(id=tid, request=req, request_id=req.request_id)
            with worker._lock:
                worker._tasks[tid] = task
            res = worker._execute_task(task)
            assert res.success is True
            task_ids.append(tid)

        # Active PENDING task + at most 4 retained terminal tasks
        with worker._lock:
            retained_ids = list(worker._tasks.keys())
            terminal_ids = [
                tid
                for tid, t in worker._tasks.items()
                if t.status in (TaskStatus.COMPLETED, TaskStatus.FAILED, TaskStatus.CANCELLED)
            ]

        assert "t-pending-keep" in retained_ids
        assert len(terminal_ids) == 4
        assert terminal_ids == task_ids[-4:]

        # Oldest completed tasks were evicted
        for evicted_id in task_ids[:6]:
            assert worker.get_status(evicted_id) is None
            assert worker.get_result(evicted_id) is None

        # Retained completed tasks have giant base64 blobs scrubbed and future cleared
        for kept_id in task_ids[-4:]:
            kept_task = worker._tasks[kept_id]
            assert kept_task.future is None
            assert kept_task.request.options["conditioning_audio_base64"].startswith("<stripped_base64:")
            assert len(kept_task.request.options["conditioning_audio_base64"]) < 64
            assert kept_task.result is not None
            assert kept_task.result.metadata["bpm"] == 90
    finally:
        worker.shutdown(wait=False)


def test_g224_d1_instrument_scan_worker_reclaims_memory(
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    import multimodal_gen as mmg_mod

    reasons: List[str] = []
    real_reclaim = worker_mod._reclaim_job_memory

    def _spy_reclaim(*, reason: str = "", release_prompt_parser_service: bool = False) -> int:
        reasons.append(reason)
        return real_reclaim(
            reason=reason,
            release_prompt_parser_service=release_prompt_parser_service,
        )

    monkeypatch.setattr(worker_mod, "_reclaim_job_memory", _spy_reclaim)

    class _FakeLib:
        instruments: List[Any] = []
        by_category: Dict[Any, List[Any]] = {}

        def list_categories(self) -> Dict[str, int]:
            return {}

        def get_source_summary(self) -> Dict[str, int]:
            return {}

    monkeypatch.setattr(mmg_mod, "load_multiple_libraries", lambda *_a, **_kw: _FakeLib())

    completed: List[Dict[str, Any]] = []
    errors: List[tuple[int, str]] = []
    scanner = InstrumentScanWorker(
        completion_callback=completed.append,
        error_callback=lambda code, msg: errors.append((code, msg)),
    )
    try:
        scanner._execute_scan("scan-ok", ["dummy"], cache_dir=None)
        assert len(completed) == 1
        assert "instrument_scan" in reasons

        reasons.clear()
        monkeypatch.setattr(
            mmg_mod,
            "load_multiple_libraries",
            lambda *_a, **_kw: (_ for _ in ()).throw(RuntimeError("scan fail")),
        )
        scanner._execute_scan("scan-err", ["dummy"], cache_dir=None)
        assert len(errors) == 1
        assert "instrument_scan" in reasons
    finally:
        scanner.shutdown()


# ---------------------------------------------------------------------------
# 3. MusicGenJSONRPCServer bounded caches, blob scrubbing & heavy handler GC
# ---------------------------------------------------------------------------


def test_g224_d1_jsonrpc_results_and_progress_bounded_and_scrubbed() -> None:
    srv = MusicGenJSONRPCServer(
        config=ServerConfig(verbose=False),
        port=0,
        max_retained_results=5,
        max_retained_progress=6,
    )
    try:
        giant_b64 = base64.b64encode(b"RIFF" + (b"\xaa\xbb\xcc\xdd" * 3000)).decode("ascii")

        # Keep one active in-flight task that must survive progress pruning
        srv._worker._current_task_id = "task-active-now"
        srv._store_progress(
            "task-active-now",
            {"request_id": "req-active", "step": "rendering_audio", "percent": 0.5, "message": "Rendering"},
        )

        for idx in range(15):
            tid = f"task-{idx:02d}"
            srv._store_progress(
                tid,
                {
                    "request_id": f"req-{idx:02d}",
                    "step": "queued",
                    "percent": 0.0,
                    "message": "Queued",
                    "conditioning_audio_base64": giant_b64,
                },
            )
            res = GenerationResult(
                task_id=tid,
                request_id=f"req-{idx:02d}",
                success=True,
                midi_path=f"/tmp/song_{idx}.mid",
                audio_path=f"/tmp/song_{idx}.wav",
                metadata={
                    "bpm": 100 + idx,
                    "genre": "neo_soul",
                    "audio_wav_base64": giant_b64,
                },
            )
            srv._on_complete(res)

        assert len(srv._results) == 5
        assert list(srv._results.keys()) == [f"task-{i:02d}" for i in range(10, 15)]

        # Active task preserved + total progress bounded to cap (6)
        assert "task-active-now" in srv._progress
        assert len(srv._progress) <= 6

        # Retained result & progress entries must NEVER hold raw giant base64 blobs
        for tid, stored in srv._results.items():
            assert stored["schema_version"] == SCHEMA_VERSION
            assert stored["task_id"] == tid
            assert stored["success"] is True
            assert stored["metadata"]["audio_wav_base64"].startswith("<stripped_base64:")
            assert len(stored["metadata"]["audio_wav_base64"]) < 64
            assert giant_b64[:64] not in json.dumps(stored)
    finally:
        srv._worker._current_task_id = None
        srv.stop()


def test_g224_d1_jsonrpc_reclaims_memory_on_stems_analyze_and_bridge_handlers(
    monkeypatch: pytest.MonkeyPatch,
    tmp_path: Path,
) -> None:
    reasons: List[str] = []
    real_reclaim = jsonrpc_mod._reclaim_job_memory

    def _spy_reclaim(*, reason: str = "", release_prompt_parser_service: bool = False) -> int:
        reasons.append(reason)
        return real_reclaim(
            reason=reason,
            release_prompt_parser_service=release_prompt_parser_service,
        )

    monkeypatch.setattr(jsonrpc_mod, "_reclaim_job_memory", _spy_reclaim)

    # 1. stems/generate — success path with conditioning WAV + exception path
    wav_bytes = _make_sine_wav_bytes(duration_sec=0.4, sample_rate=22050)
    cond_bed_path = _write_wav(tmp_path / "bed.wav", duration_sec=2.0, sample_rate=22050)

    should_fail = {"flag": False}

    def _stem_cb(_req: Any) -> bytes:
        if should_fail["flag"]:
            raise RuntimeError("stem backend crashed")
        return wav_bytes

    cb_provider = NeuralStemProvider(
        StemProviderConfig(backend="callback", model_id="test-stem-v1"),
        callback=_stem_cb,
    )

    class _FakeBridge:
        def handle_jsonrpc(self, method: str, params: Dict[str, Any]) -> Dict[str, Any]:
            return {"status": "ok", "method": method, "echo": params.get("tag", "")}

    srv = MusicGenJSONRPCServer(
        config=ServerConfig(verbose=False, default_output_dir=str(tmp_path)),
        port=0,
        neural_stem_provider=cb_provider,
        agent_bridge=_FakeBridge(),
    )
    try:
        # 1a. stems/generate success
        reasons.clear()
        stem_res = srv._handle_stems_generate(
            {
                "role": "lead",
                "prompt": "warm muted trumpet solo",
                "bpm": 120,
                "start_bar": 1,
                "duration_bars": 1,
                "conditioning_audio_path": str(cond_bed_path),
                "output_dir": str(tmp_path / "stems"),
            }
        )
        assert stem_res["ok"] is True
        assert Path(stem_res["audio_path"]).is_file()
        assert "stems_generate" in reasons

        # Temp conditioning bed slices must be cleaned up
        bed_temp_dir = (tmp_path / "stems").parent / "_runtime" / "stem_beds"
        if bed_temp_dir.exists():
            assert list(bed_temp_dir.glob("_cond_*.wav")) == []

        # 1b. stems/generate exception path (invalid schema / forced crash)
        reasons.clear()
        with pytest.raises(TypeError):
            srv._handle_stems_generate({"role": "invalid_role_xyz", "prompt": "bad"})
        assert "stems_generate" in reasons

        reasons.clear()
        should_fail["flag"] = True
        err_stem_res = srv._handle_stems_generate(
            {
                "role": "lead",
                "prompt": "failing stem",
                "bpm": 120,
                "start_bar": 1,
                "duration_bars": 1,
                "conditioning_audio_path": str(cond_bed_path),
                "output_dir": str(tmp_path / "stems"),
            }
        )
        assert err_stem_res["ok"] is False
        assert "stems_generate" in reasons
        if bed_temp_dir.exists():
            assert list(bed_temp_dir.glob("_cond_*.wav")) == []

        # 2. analyze_reference — success + exception path
        reasons.clear()
        monkeypatch.setattr(
            ReferenceAnalyzer,
            "analyze_file",
            lambda self, path: ReferenceAnalysis(
                source_url=str(path),
                title="Test Ref",
                bpm=110.0,
                key="D",
                mode="minor",
                estimated_genre="lofi",
            ),
        )
        ref_res = srv._handle_analyze_reference({"file_path": str(cond_bed_path), "request_id": "ref-1"})
        assert ref_res["success"] is True
        assert ref_res["bpm"] == pytest.approx(110.0)
        assert "analyze_reference" in reasons

        reasons.clear()
        monkeypatch.setattr(
            ReferenceAnalyzer,
            "analyze_file",
            lambda self, path: (_ for _ in ()).throw(RuntimeError("ref analyze boom")),
        )
        with pytest.raises(RuntimeError, match="ref analyze boom"):
            srv._handle_analyze_reference({"file_path": str(cond_bed_path), "request_id": "ref-2"})
        assert "analyze_reference" in reasons

        # 3. analyze_output — success + exception path
        from multimodal_gen import output_analyzer as oa_mod

        class _FakeReport:
            def to_dict(self) -> Dict[str, Any]:
                return {"passed": True, "genre_match_score": 0.9, "target_genre": "lofi"}

        reasons.clear()
        monkeypatch.setattr(oa_mod.OutputAnalyzer, "analyze", lambda self, path, target_genre="pop": _FakeReport())
        out_res = srv._handle_analyze_output({"audio_path": str(cond_bed_path), "genre": "lofi"})
        assert out_res["passed"] is True
        assert "analyze_output" in reasons

        reasons.clear()
        monkeypatch.setattr(
            oa_mod.OutputAnalyzer,
            "analyze",
            lambda self, path, target_genre="pop": (_ for _ in ()).throw(RuntimeError("audit crash")),
        )
        with pytest.raises(RuntimeError, match="audit crash"):
            srv._handle_analyze_output({"audio_path": str(cond_bed_path), "genre": "lofi"})
        assert "analyze_output" in reasons

        # 4. Heavy AgentBridge methods trigger reclamation
        reasons.clear()
        bridge_res = srv.dispatch("tools/regenerate_section", {"tag": "sec"}, req_id=7)
        assert bridge_res["result"]["status"] == "ok"
        assert "agent_bridge:tools/regenerate_section" in reasons
    finally:
        srv.stop()


def test_g224_d1_live_http_jsonrpc_post_contract_and_large_stem_payload(tmp_path: Path) -> None:
    wav_bytes = _make_sine_wav_bytes(duration_sec=0.3, sample_rate=22050)
    cond_b64 = base64.b64encode(wav_bytes).decode("ascii")

    provider = NeuralStemProvider(
        StemProviderConfig(backend="callback", model_id="http-contract-v1"),
        callback=lambda _req: wav_bytes,
    )
    srv = MusicGenJSONRPCServer(
        config=ServerConfig(verbose=False, default_output_dir=str(tmp_path)),
        host="127.0.0.1",
        port=0,
        neural_stem_provider=provider,
    )
    srv.start_async()
    try:
        url = f"http://127.0.0.1:{srv.port}/"

        def _post(method: str, params: Dict[str, Any], req_id: int) -> Dict[str, Any]:
            body = json.dumps(
                {"jsonrpc": "2.0", "method": method, "params": params, "id": req_id}
            ).encode("utf-8")
            req = urllib.request.Request(
                url,
                data=body,
                headers={"Content-Type": "application/json"},
                method="POST",
            )
            with urllib.request.urlopen(req, timeout=10.0) as resp:
                assert resp.status == 200
                return json.loads(resp.read().decode("utf-8"))

        ping_resp = _post("ping", {}, 1)
        assert ping_resp["result"]["status"] == "ok"
        assert ping_resp["result"]["version"] == SCHEMA_VERSION

        stem_resp = _post(
            "stems/generate",
            {
                "role": "guitar",
                "prompt": "warm neo-soul clean electric guitar chords",
                "bpm": 96,
                "start_bar": 1,
                "duration_bars": 2,
                "conditioning_audio_base64": cond_b64,
                "output_dir": str(tmp_path / "http_stems"),
            },
            2,
        )
        assert "result" in stem_resp, f"Unexpected JSON-RPC error response: {stem_resp}"
        assert stem_resp["result"]["ok"] is True
        assert Path(stem_resp["result"]["audio_path"]).is_file()
        # No base64 conditioning payload leaked into server caches
        assert srv._results == {}
        assert srv._progress == {}
    finally:
        srv.stop()


def test_g224_d1_post_render_audit_and_sectional_regen_reclaim_memory(
    monkeypatch: pytest.MonkeyPatch,
    tmp_path: Path,
) -> None:
    from multimodal_gen import output_analyzer as oa_mod
    from multimodal_gen.server import section_regenerator as regen_mod

    reasons: List[str] = []
    real_reclaim = worker_mod._reclaim_job_memory

    def _spy_reclaim(*, reason: str = "", release_prompt_parser_service: bool = False) -> int:
        reasons.append(reason)
        return real_reclaim(
            reason=reason,
            release_prompt_parser_service=release_prompt_parser_service,
        )

    monkeypatch.setattr(worker_mod, "_reclaim_job_memory", _spy_reclaim)

    # 1. Standalone run_post_render_audio_audit reclaims memory even on exception
    wav_file = _write_wav(tmp_path / "audit_target.wav")
    monkeypatch.setattr(
        oa_mod.OutputAnalyzer,
        "analyze",
        lambda self, path, **_kw: (_ for _ in ()).throw(RuntimeError("boom")),
    )
    assert worker_mod.run_post_render_audio_audit(str(wav_file), "lofi") is None
    assert "post_render_audio_audit" in reasons

    # 2. Sectional regeneration task in GenerationWorker reclaims memory
    source_mid = tmp_path / "source.mid"
    source_mid.write_bytes(b"MThd\x00\x00\x00\x06\x00\x01\x00\x01\x01\xe0MTrk\x00\x00\x00\x04\x00\xff\x2f\x00")

    def _fake_regen(**_kwargs: Any) -> Dict[str, Any]:
        return {
            "midi": str(source_mid),
            "audio": "",
            "bpm": 92,
            "key": "G",
            "genre": "g_funk",
            "sections": [{"name": "Verse 1", "type": "verse", "bars": 4}],
            "regeneration": {
                "start_bar": 0,
                "end_bar": 4,
                "tracks": ["lead"],
                "changed_note_count": 6,
                "audio_render_mode": "windowed_splice",
            },
        }

    monkeypatch.setattr(regen_mod, "regenerate_section", _fake_regen)
    reasons.clear()
    worker = GenerationWorker(max_workers=1)
    try:
        req = GenerationRequest(
            request_id="req-regen",
            prompt="more melodic lead",
            genre="g_funk",
            duration_bars=4,
            output_dir=str(tmp_path),
            render_audio=False,
            options={
                "regeneration": True,
                "source_midi": str(source_mid),
                "start_bar": 0,
                "end_bar": 4,
                "target_tracks": ["lead"],
            },
        )
        task = Task(id="t-regen", request=req, request_id="req-regen")
        res = worker._execute_task(task)
        assert res.success is True
        assert res.changed_note_count == 6
        assert "generation_task" in reasons
    finally:
        worker.shutdown(wait=False)


def test_g224_d1_openblas_boot_commit_bounded_on_import() -> None:
    """Verify multimodal_gen sets OpenBLAS/OMP thread bounds before NumPy/SciPy load."""
    repo_root = Path(__file__).resolve().parents[1]
    env = dict(os.environ)
    env.pop("OPENBLAS_NUM_THREADS", None)
    env.pop("OMP_NUM_THREADS", None)

    probe_code = """
import json
import os
import multimodal_gen

private_mb = None
if os.name == "nt":
    import ctypes
    from ctypes import wintypes

    class PROCESS_MEMORY_COUNTERS_EX(ctypes.Structure):
        _fields_ = [
            ("cb", wintypes.DWORD),
            ("PageFaultCount", wintypes.DWORD),
            ("PeakWorkingSetSize", ctypes.c_size_t),
            ("WorkingSetSize", ctypes.c_size_t),
            ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
            ("QuotaPagedPoolUsage", ctypes.c_size_t),
            ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
            ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
            ("PagefileUsage", ctypes.c_size_t),
            ("PeakPagefileUsage", ctypes.c_size_t),
            ("PrivateUsage", ctypes.c_size_t),
        ]

    kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
    kernel32.GetCurrentProcess.restype = wintypes.HANDLE
    kernel32.K32GetProcessMemoryInfo.argtypes = [
        wintypes.HANDLE,
        ctypes.c_void_p,
        wintypes.DWORD,
    ]
    kernel32.K32GetProcessMemoryInfo.restype = wintypes.BOOL

    counters = PROCESS_MEMORY_COUNTERS_EX()
    counters.cb = ctypes.sizeof(PROCESS_MEMORY_COUNTERS_EX)
    ok = kernel32.K32GetProcessMemoryInfo(
        kernel32.GetCurrentProcess(),
        ctypes.byref(counters),
        counters.cb,
    )
    if not ok:
        raise OSError(ctypes.get_last_error(), "K32GetProcessMemoryInfo failed")
    private_mb = counters.PrivateUsage / (1024.0 * 1024.0)

print(
    json.dumps(
        {
            "openblas": os.environ.get("OPENBLAS_NUM_THREADS"),
            "omp": os.environ.get("OMP_NUM_THREADS"),
            "private_mb": private_mb,
        }
    )
)
"""

    proc = subprocess.run(
        [sys.executable, "-X", "utf8", "-c", probe_code],
        cwd=str(repo_root),
        env=env,
        capture_output=True,
        text=True,
        timeout=60,
        check=False,
    )
    assert proc.returncode == 0, (
        f"Subprocess failed (rc={proc.returncode}):\nSTDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}"
    )

    lines = [line.strip() for line in proc.stdout.splitlines() if line.strip()]
    assert lines, f"Expected JSON line on stdout, got stderr={proc.stderr!r}"
    payload = json.loads(lines[-1])
    assert payload["openblas"] == "1"
    assert payload["omp"] == "1"

    if os.name == "nt":
        private_mb = payload["private_mb"]
        assert isinstance(private_mb, (int, float))
        assert 0.0 < float(private_mb) < 500.0, (
            f"Expected bounded Windows PrivateUsage < 500 MB after OpenBLAS cap, got {private_mb:.1f} MB"
        )
