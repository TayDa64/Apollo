"""Slice 19A Automated Gate Tests (G19A-1..3): Smart /analyze Routing, Unified JUCE Schema, Error Code 600.

Covers:
- G19A-1: Smart /analyze routing matrix (OSC _handle_analyze + JSON-RPC _handle_analyze_reference parity)
- G19A-2: Unified /analyze_result JUCE AnalyzeResult::fromJson schema parity + NumPy/NaN strict JSON sanitization
- G19A-3: Error Code 600 (OPTIONAL_DEPENDENCY_MISSING) fail-fast before download & non-WAV soundfile handling
"""

from __future__ import annotations

import json
import math
import struct
import wave
from pathlib import Path
from typing import Any, Dict, List
from unittest.mock import MagicMock

import numpy as np
import pytest

from multimodal_gen import file_analysis
from multimodal_gen import reference_analyzer as ref_mod
from multimodal_gen.reference_analyzer import (
    DrumAnalysis,
    GrooveAnalysis,
    GrooveFeel,
    ReferenceAnalysis,
    ReferenceAnalyzer,
    SpectralProfile,
)
from multimodal_gen.server.config import ErrorCode, OSCAddresses, SCHEMA_VERSION, ServerConfig
from multimodal_gen.server.jsonrpc_server import MusicGenJSONRPCServer
from multimodal_gen.server.osc_server import MusicGenOSCServer, _to_jsonable


CANONICAL_JUCE_ANALYSIS_KEYS = {
    "bpm",
    "bpm_confidence",
    "key",
    "mode",
    "key_confidence",
    "estimated_genre",
    "genre_confidence",
    "style_tags",
    "source_url",
}


@pytest.fixture(autouse=True)
def _isolate_file_analysis_cache(monkeypatch: pytest.MonkeyPatch) -> None:
    """Keep tests deterministic and independent of disk analysis cache."""
    monkeypatch.setattr(file_analysis, "load_cached_result", lambda *a, **kw: None)
    monkeypatch.setattr(file_analysis, "save_cached_result", lambda *a, **kw: None)


def _create_test_osc_server() -> MusicGenOSCServer:
    server = MusicGenOSCServer(config=ServerConfig(verbose=False))
    server._client = MagicMock()
    return server


def _sent_payloads(server: MusicGenOSCServer, address: str) -> List[Dict[str, Any]]:
    client: Any = server._client
    assert client is not None
    out: List[Dict[str, Any]] = []
    for call in client.send_message.call_args_list:
        addr, args = call[0]
        if addr == address:
            raw = args[0] if isinstance(args, tuple) and args else args
            assert isinstance(raw, str)
            # Validate strict RFC 8259 JSON (no bare NaN/Infinity tokens)
            parsed = json.loads(raw)
            json.dumps(parsed, allow_nan=False)
            out.append(parsed)
    return out


def _write_test_midi(path: Path, tempo_us: int = 500_000) -> Path:
    import mido

    mid = mido.MidiFile(ticks_per_beat=480)
    track = mido.MidiTrack()
    track.append(mido.MetaMessage("set_tempo", tempo=tempo_us, time=0))
    for note in (60, 64, 67, 72):
        track.append(mido.Message("note_on", note=note, velocity=90, time=0))
        track.append(mido.Message("note_off", note=note, velocity=0, time=240))
    mid.tracks.append(track)
    mid.save(str(path))
    return path


def _write_test_wav(path: Path, sr: int = 22050, duration_s: float = 0.2) -> Path:
    n_samples = int(sr * duration_s)
    samples = [
        int(16000 * math.sin(2.0 * math.pi * 440.0 * i / sr))
        for i in range(n_samples)
    ]
    with wave.open(str(path), "wb") as wf:
        wf.setnchannels(1)
        wf.setsampwidth(2)
        wf.setframerate(sr)
        wf.writeframes(struct.pack(f"<{n_samples}h", *samples))
    return path


def _make_mock_reference_analysis(
    source_url: str,
    *,
    with_numpy_and_nan: bool = False,
) -> ReferenceAnalysis:
    bpm_val: Any = np.float64(128.0) if with_numpy_and_nan else 128.0
    bpm_conf: Any = np.float32(0.91) if with_numpy_and_nan else 0.91
    key_conf: Any = np.float64(0.84) if with_numpy_and_nan else 0.84
    genre_conf: Any = np.float32(0.77) if with_numpy_and_nan else 0.77

    drums = DrumAnalysis(
        density=float(np.float32(0.65)) if not with_numpy_and_nan else np.float32(0.65),  # type: ignore[arg-type]
        kick_pattern=[0.0, 0.25, 0.5, 0.75],
        snare_pattern=[0.25, 0.75],
        hihat_density=0.8,
        has_rolls=bool(True),
        four_on_floor=bool(True),
        trap_hihats=np.bool_(False) if with_numpy_and_nan else False,  # type: ignore[arg-type]
        boom_bap_feel=False,
    )
    spectral = SpectralProfile(
        brightness=np.float32(0.62) if with_numpy_and_nan else 0.62,  # type: ignore[arg-type]
        warmth=0.55,
        sub_bass_presence=0.7,
        has_808=np.bool_(True) if with_numpy_and_nan else True,  # type: ignore[arg-type]
        lofi_character=0.15,
        clarity=0.8,
    )
    groove = GrooveAnalysis(
        swing_amount=0.12,
        groove_feel=GrooveFeel.LIGHT_SWING,
        pulse_strength=0.88,
        micro_timing_variance=0.05,
        downbeat_emphasis=0.92,
    )
    raw_features: Dict[str, Any] = {}
    if with_numpy_and_nan:
        raw_features = {
            "np_int": np.int64(42),
            "np_float": np.float32(3.5),
            "np_nan": np.float64(np.nan),
            "py_inf": float("inf"),
            "py_neg_inf": float("-inf"),
            "np_array": np.array([1.0, float("nan"), 3.0], dtype=np.float32),
            "np_bool": np.bool_(True),
        }

    return ReferenceAnalysis(
        source_url=source_url,
        title="Mock Reference Track",
        duration_seconds=30.0,
        bpm=bpm_val,
        bpm_confidence=bpm_conf,
        key="G",
        mode="minor",
        key_confidence=key_conf,
        drums=drums,
        spectral=spectral,
        groove=groove,
        estimated_genre="house",
        genre_confidence=genre_conf,
        style_tags=["groovy", "four-on-floor"],
        raw_features=raw_features,
    )


def _assert_unified_analyze_payload(
    payload: Dict[str, Any],
    *,
    expected_analyzer: str,
    expected_source_kind: str,
    expected_request_id: str,
) -> None:
    assert payload["request_id"] == expected_request_id
    assert payload["schema_version"] == SCHEMA_VERSION
    assert payload["success"] is True
    assert payload["analyzer"] == expected_analyzer
    assert payload["source_kind"] == expected_source_kind
    assert isinstance(payload["prompt_hints"], str)
    assert isinstance(payload["generation_params"], dict)
    assert isinstance(payload["warnings"], list)

    analysis = payload["analysis"]
    assert isinstance(analysis, dict)
    missing = CANONICAL_JUCE_ANALYSIS_KEYS - set(analysis.keys())
    assert not missing, f"Missing canonical JUCE analysis keys: {missing}"
    assert isinstance(analysis["bpm"], float) and math.isfinite(analysis["bpm"])
    assert isinstance(analysis["bpm_confidence"], float) and math.isfinite(analysis["bpm_confidence"])
    assert isinstance(analysis["key"], str)
    assert isinstance(analysis["mode"], str)
    assert isinstance(analysis["key_confidence"], float) and math.isfinite(analysis["key_confidence"])
    assert isinstance(analysis["estimated_genre"], str)
    assert isinstance(analysis["genre_confidence"], float) and math.isfinite(analysis["genre_confidence"])
    assert isinstance(analysis["style_tags"], list)
    assert isinstance(analysis["source_url"], str) and len(analysis["source_url"]) > 0


# =============================================================================
# G19A-1: Smart /analyze Routing Matrix (OSC + JSON-RPC parity)
# =============================================================================


class TestG19A1SmartRoutingMatrix:
    """Gate G19A-1: End-to-end /analyze and JSON-RPC analyze_reference routing matrix."""

    @pytest.mark.parametrize("suffix", [".mid", ".midi"])
    def test_midi_routes_to_file_analysis_without_reference_analyzer(
        self,
        tmp_path: Path,
        monkeypatch: pytest.MonkeyPatch,
        suffix: str,
    ) -> None:
        midi_file = _write_test_midi(tmp_path / f"melody{suffix}", tempo_us=500_000)

        def _fail_if_called(*_a: Any, **_kw: Any) -> Any:
            raise AssertionError("ReferenceAnalyzer must not be called for MIDI files")

        monkeypatch.setattr(ReferenceAnalyzer, "analyze_file", _fail_if_called)

        server = _create_test_osc_server()
        server._handle_analyze(
            OSCAddresses.ANALYZE,
            json.dumps(
                {
                    "schema_version": SCHEMA_VERSION,
                    "request_id": f"req-midi-{suffix}",
                    "path": str(midi_file),
                }
            ),
        )

        assert _sent_payloads(server, OSCAddresses.ERROR) == []
        results = _sent_payloads(server, OSCAddresses.ANALYZE_RESULT)
        assert len(results) == 1
        _assert_unified_analyze_payload(
            results[0],
            expected_analyzer="file_analysis",
            expected_source_kind="file",
            expected_request_id=f"req-midi-{suffix}",
        )
        assert results[0]["analysis"]["bpm"] == pytest.approx(120.0)
        assert results[0]["analysis"]["bpm_estimate"] == pytest.approx(120.0)

    def test_local_wav_uses_reference_analyzer_when_librosa_available(
        self,
        tmp_path: Path,
        monkeypatch: pytest.MonkeyPatch,
    ) -> None:
        wav_file = _write_test_wav(tmp_path / "beat.wav")
        mock_analysis = _make_mock_reference_analysis(f"file://{wav_file.absolute()}")
        monkeypatch.setattr(ReferenceAnalyzer, "analyze_file", lambda self, p: mock_analysis)

        server = _create_test_osc_server()
        server._handle_analyze(
            OSCAddresses.ANALYZE,
            json.dumps(
                {
                    "schema_version": SCHEMA_VERSION,
                    "request_id": "req-wav-ref",
                    "path": str(wav_file),
                }
            ),
        )

        assert _sent_payloads(server, OSCAddresses.ERROR) == []
        results = _sent_payloads(server, OSCAddresses.ANALYZE_RESULT)
        assert len(results) == 1
        _assert_unified_analyze_payload(
            results[0],
            expected_analyzer="reference_analyzer",
            expected_source_kind="file",
            expected_request_id="req-wav-ref",
        )
        assert results[0]["analysis"]["bpm"] == pytest.approx(128.0)
        assert results[0]["analysis"]["estimated_genre"] == "house"

    def test_local_wav_falls_back_to_file_analysis_without_librosa(
        self,
        tmp_path: Path,
        monkeypatch: pytest.MonkeyPatch,
    ) -> None:
        wav_file = _write_test_wav(tmp_path / "fallback.wav")

        def _missing_librosa(self: ReferenceAnalyzer, path: str) -> ReferenceAnalysis:
            raise ImportError("librosa is required for reference analysis. Install with: pip install librosa")

        monkeypatch.setattr(ReferenceAnalyzer, "analyze_file", _missing_librosa)
        monkeypatch.setattr(file_analysis, "HAS_LIBROSA", False)

        server = _create_test_osc_server()
        server._handle_analyze(
            OSCAddresses.ANALYZE,
            json.dumps(
                {
                    "schema_version": SCHEMA_VERSION,
                    "request_id": "req-wav-fallback",
                    "path": str(wav_file),
                }
            ),
        )

        assert _sent_payloads(server, OSCAddresses.ERROR) == []
        results = _sent_payloads(server, OSCAddresses.ANALYZE_RESULT)
        assert len(results) == 1
        _assert_unified_analyze_payload(
            results[0],
            expected_analyzer="file_analysis",
            expected_source_kind="file",
            expected_request_id="req-wav-fallback",
        )
        assert any("librosa" in w.lower() for w in results[0]["warnings"])

    def test_url_routes_to_reference_analyzer(
        self,
        monkeypatch: pytest.MonkeyPatch,
    ) -> None:
        url = "https://www.youtube.com/watch?v=dQw4w9WgXcQ"
        mock_analysis = _make_mock_reference_analysis(url)
        monkeypatch.setattr(ReferenceAnalyzer, "analyze_url", lambda self, u: mock_analysis)

        server = _create_test_osc_server()
        server._handle_analyze(
            OSCAddresses.ANALYZE,
            json.dumps(
                {
                    "schema_version": SCHEMA_VERSION,
                    "request_id": "req-url-ok",
                    "url": url,
                }
            ),
        )

        assert _sent_payloads(server, OSCAddresses.ERROR) == []
        results = _sent_payloads(server, OSCAddresses.ANALYZE_RESULT)
        assert len(results) == 1
        _assert_unified_analyze_payload(
            results[0],
            expected_analyzer="reference_analyzer",
            expected_source_kind="url",
            expected_request_id="req-url-ok",
        )
        assert results[0]["analysis"]["source_url"] == url

    def test_missing_file_returns_500(self, tmp_path: Path) -> None:
        server = _create_test_osc_server()
        missing_path = tmp_path / "does_not_exist.wav"
        server._handle_analyze(
            OSCAddresses.ANALYZE,
            json.dumps(
                {
                    "schema_version": SCHEMA_VERSION,
                    "request_id": "req-missing-500",
                    "path": str(missing_path),
                }
            ),
        )

        errors = _sent_payloads(server, OSCAddresses.ERROR)
        assert len(errors) == 1
        assert errors[0]["code"] == ErrorCode.FILE_NOT_FOUND
        assert errors[0]["request_id"] == "req-missing-500"
        assert _sent_payloads(server, OSCAddresses.ANALYZE_RESULT) == []

    def test_missing_params_returns_102(self) -> None:
        server = _create_test_osc_server()
        server._handle_analyze(
            OSCAddresses.ANALYZE,
            json.dumps(
                {
                    "schema_version": SCHEMA_VERSION,
                    "request_id": "req-empty-102",
                    "path": "",
                    "url": "",
                }
            ),
        )

        errors = _sent_payloads(server, OSCAddresses.ERROR)
        assert len(errors) == 1
        assert errors[0]["code"] == ErrorCode.MISSING_PARAMETER
        assert errors[0]["request_id"] == "req-empty-102"

    def test_newer_schema_version_returns_103(self, tmp_path: Path) -> None:
        wav_file = _write_test_wav(tmp_path / "schema_test.wav")
        server = _create_test_osc_server()
        server._handle_analyze(
            OSCAddresses.ANALYZE,
            json.dumps(
                {
                    "schema_version": SCHEMA_VERSION + 1,
                    "request_id": "req-schema-103",
                    "path": str(wav_file),
                }
            ),
        )

        errors = _sent_payloads(server, OSCAddresses.ERROR)
        assert len(errors) == 1
        assert errors[0]["code"] == ErrorCode.SCHEMA_VERSION_MISMATCH
        assert errors[0]["request_id"] == "req-schema-103"

    def test_jsonrpc_analyze_reference_parity(
        self,
        tmp_path: Path,
        monkeypatch: pytest.MonkeyPatch,
    ) -> None:
        rpc_server = MusicGenJSONRPCServer(port=0)
        midi_file = _write_test_midi(tmp_path / "rpc_chord.mid", tempo_us=600_000)
        wav_file = _write_test_wav(tmp_path / "rpc_loop.wav")

        # 1. MIDI routes to file_analysis without librosa
        midi_resp = rpc_server._handle_analyze_reference(
            {"file_path": str(midi_file), "request_id": "rpc-midi-1"}
        )
        _assert_unified_analyze_payload(
            midi_resp,
            expected_analyzer="file_analysis",
            expected_source_kind="file",
            expected_request_id="rpc-midi-1",
        )
        assert midi_resp["bpm"] == pytest.approx(100.0)
        assert midi_resp["source"] == str(midi_file)

        # 2. Local WAV without librosa falls back to file_analysis with warning
        monkeypatch.setattr(
            ReferenceAnalyzer,
            "analyze_file",
            lambda self, p: (_ for _ in ()).throw(ImportError("librosa is required")),
        )
        monkeypatch.setattr(file_analysis, "HAS_LIBROSA", False)
        wav_resp = rpc_server._handle_analyze_reference(
            {"path": str(wav_file), "request_id": "rpc-wav-fb"}
        )
        _assert_unified_analyze_payload(
            wav_resp,
            expected_analyzer="file_analysis",
            expected_source_kind="file",
            expected_request_id="rpc-wav-fb",
        )
        assert any("librosa" in w.lower() for w in wav_resp["warnings"])

        # 3. Missing file -> structured 500 error
        missing_resp = rpc_server._handle_analyze_reference(
            {"path": str(tmp_path / "nope.wav"), "request_id": "rpc-missing"}
        )
        assert missing_resp["success"] is False
        assert missing_resp["code"] == ErrorCode.FILE_NOT_FOUND
        assert missing_resp["request_id"] == "rpc-missing"


# =============================================================================
# G19A-2: Unified /analyze_result JUCE Schema Parity + NumPy/NaN Sanitization
# =============================================================================


class TestG19A2UnifiedSchemaAndSanitization:
    """Gate G19A-2: Unified JUCE AnalyzeResult::fromJson schema and NumPy/NaN sanitization."""

    def test_to_jsonable_sanitizes_numpy_and_non_finite_floats(self) -> None:
        raw = {
            "scalar_f32": np.float32(124.5),
            "scalar_f64": np.float64(98.25),
            "scalar_i64": np.int64(7),
            "scalar_bool": np.bool_(True),
            "np_nan": np.float64(np.nan),
            "np_inf": np.float32(np.inf),
            "py_nan": float("nan"),
            "py_neg_inf": float("-inf"),
            "arr": np.array([1.0, float("nan"), float("inf"), 4.0], dtype=np.float64),
            "enum_val": GrooveFeel.SHUFFLE,
            "path_val": Path("/tmp/sample.wav"),
        }
        clean = _to_jsonable(raw)
        encoded = json.dumps(clean, allow_nan=False)
        decoded = json.loads(encoded)

        assert type(decoded["scalar_f32"]) is float
        assert type(decoded["scalar_f64"]) is float
        assert decoded["scalar_i64"] == 7
        assert decoded["scalar_bool"] is True
        assert decoded["np_nan"] is None
        assert decoded["np_inf"] is None
        assert decoded["py_nan"] is None
        assert decoded["py_neg_inf"] is None
        assert decoded["arr"] == [1.0, None, None, 4.0]
        assert decoded["enum_val"] == "shuffle"
        assert isinstance(decoded["path_val"], str)

    def test_all_four_branches_emit_canonical_juce_schema_and_native_fields(
        self,
        tmp_path: Path,
        monkeypatch: pytest.MonkeyPatch,
    ) -> None:
        midi_file = _write_test_midi(tmp_path / "juce_parity.mid", tempo_us=500_000)
        wav_file = _write_test_wav(tmp_path / "juce_parity.wav")
        url = "https://youtube.com/watch?v=parity19a"

        # Branch 1: file_analysis MIDI
        server1 = _create_test_osc_server()
        server1._handle_analyze(
            OSCAddresses.ANALYZE,
            json.dumps({"schema_version": 1, "request_id": "b1", "path": str(midi_file)}),
        )
        res1 = _sent_payloads(server1, OSCAddresses.ANALYZE_RESULT)[0]
        _assert_unified_analyze_payload(
            res1,
            expected_analyzer="file_analysis",
            expected_source_kind="file",
            expected_request_id="b1",
        )
        # Native file_analysis keys preserved alongside JUCE canonical keys
        assert res1["analysis"]["bpm_estimate"] == pytest.approx(120.0)
        assert res1["analysis"]["bpm"] == pytest.approx(120.0)
        assert res1["analysis"]["key"] == res1["analysis"]["key_estimate"]
        assert res1["analysis"]["mode"] == res1["analysis"]["mode_estimate"]
        assert res1["analysis"]["file_type"] == "midi"
        assert res1["analysis"]["source_url"].startswith("file://")

        # Branch 2: file_analysis WAV fallback (no librosa)
        monkeypatch.setattr(
            ReferenceAnalyzer,
            "analyze_file",
            lambda self, p: (_ for _ in ()).throw(ImportError("librosa not installed")),
        )
        monkeypatch.setattr(file_analysis, "HAS_LIBROSA", False)
        server2 = _create_test_osc_server()
        server2._handle_analyze(
            OSCAddresses.ANALYZE,
            json.dumps({"schema_version": 1, "request_id": "b2", "path": str(wav_file)}),
        )
        res2 = _sent_payloads(server2, OSCAddresses.ANALYZE_RESULT)[0]
        _assert_unified_analyze_payload(
            res2,
            expected_analyzer="file_analysis",
            expected_source_kind="file",
            expected_request_id="b2",
        )
        assert "bpm_estimate" in res2["analysis"]
        assert "loudness_rms_db" in res2["analysis"]
        assert res2["analysis"]["source_url"].startswith("file://")

        # Branch 3: reference_analyzer local file with NumPy scalars + NaN/Inf
        np_file_analysis = _make_mock_reference_analysis(
            f"file://{wav_file.absolute()}", with_numpy_and_nan=True
        )
        monkeypatch.setattr(ReferenceAnalyzer, "analyze_file", lambda self, p: np_file_analysis)
        server3 = _create_test_osc_server()
        server3._handle_analyze(
            OSCAddresses.ANALYZE,
            json.dumps({"schema_version": 1, "request_id": "b3", "path": str(wav_file)}),
        )
        res3 = _sent_payloads(server3, OSCAddresses.ANALYZE_RESULT)[0]
        _assert_unified_analyze_payload(
            res3,
            expected_analyzer="reference_analyzer",
            expected_source_kind="file",
            expected_request_id="b3",
        )
        assert res3["analysis"]["raw_features"]["np_nan"] is None
        assert res3["analysis"]["raw_features"]["py_inf"] is None
        assert res3["analysis"]["raw_features"]["np_array"] == [1.0, None, 3.0]
        assert res3["generation_params"]["has_808"] is True

        # Branch 4: reference_analyzer URL with NaN canonical bpm -> coerced to 0.0
        np_url_analysis = _make_mock_reference_analysis(url, with_numpy_and_nan=True)
        np_url_analysis.bpm = np.float64(np.nan)  # type: ignore[assignment]
        monkeypatch.setattr(ReferenceAnalyzer, "analyze_url", lambda self, u: np_url_analysis)
        server4 = _create_test_osc_server()
        server4._handle_analyze(
            OSCAddresses.ANALYZE,
            json.dumps({"schema_version": 1, "request_id": "b4", "url": url}),
        )
        res4 = _sent_payloads(server4, OSCAddresses.ANALYZE_RESULT)[0]
        _assert_unified_analyze_payload(
            res4,
            expected_analyzer="reference_analyzer",
            expected_source_kind="url",
            expected_request_id="b4",
        )
        assert res4["analysis"]["bpm"] == 0.0
        assert res4["generation_params"]["bpm"] == 0.0


# =============================================================================
# G19A-3: Error Code 600 (OPTIONAL_DEPENDENCY_MISSING) Fail-Fast
# =============================================================================


class TestG19A3ErrorCode600FailFast:
    """Gate G19A-3: Fail-fast Error Code 600 for yt-dlp, librosa, soundfile, and mido."""

    def test_missing_yt_dlp_on_url_fails_fast_with_code_600(
        self,
        monkeypatch: pytest.MonkeyPatch,
    ) -> None:
        download_spy = MagicMock(side_effect=AssertionError("_download_audio must not be called"))
        monkeypatch.setattr(ReferenceAnalyzer, "_download_audio", download_spy)
        monkeypatch.setattr(
            ref_mod,
            "_get_yt_dlp",
            lambda: (_ for _ in ()).throw(
                ModuleNotFoundError("No module named 'yt_dlp'", name="yt_dlp")
            ),
        )
        monkeypatch.setattr(ref_mod, "_get_librosa", lambda: MagicMock())

        server = _create_test_osc_server()
        server._handle_analyze(
            OSCAddresses.ANALYZE,
            json.dumps(
                {
                    "schema_version": SCHEMA_VERSION,
                    "request_id": "req-no-ytdlp",
                    "url": "https://www.youtube.com/watch?v=test123",
                }
            ),
        )

        download_spy.assert_not_called()
        errors = _sent_payloads(server, OSCAddresses.ERROR)
        assert len(errors) == 1
        err = errors[0]
        assert err["code"] == ErrorCode.OPTIONAL_DEPENDENCY_MISSING == 600
        assert err["recoverable"] is True
        assert err["request_id"] == "req-no-ytdlp"
        assert "pip install yt-dlp" in err["message"]

    def test_missing_librosa_on_url_fails_fast_before_download(
        self,
        monkeypatch: pytest.MonkeyPatch,
    ) -> None:
        download_spy = MagicMock(side_effect=AssertionError("_download_audio must not be called"))
        monkeypatch.setattr(ReferenceAnalyzer, "_download_audio", download_spy)
        monkeypatch.setattr(ref_mod, "_get_yt_dlp", lambda: MagicMock())
        monkeypatch.setattr(
            ref_mod,
            "_get_librosa",
            lambda: (_ for _ in ()).throw(
                ImportError("librosa is required for reference analysis. Install with: pip install librosa")
            ),
        )

        # OSC path
        server = _create_test_osc_server()
        server._handle_analyze(
            OSCAddresses.ANALYZE,
            json.dumps(
                {
                    "schema_version": SCHEMA_VERSION,
                    "request_id": "req-no-librosa-url",
                    "url": "https://www.youtube.com/watch?v=neverdownload",
                }
            ),
        )

        download_spy.assert_not_called()
        errors = _sent_payloads(server, OSCAddresses.ERROR)
        assert len(errors) == 1
        err = errors[0]
        assert err["code"] == ErrorCode.OPTIONAL_DEPENDENCY_MISSING == 600
        assert err["recoverable"] is True
        assert err["request_id"] == "req-no-librosa-url"
        assert "pip install librosa" in err["message"]

        # JSON-RPC parity check (must also fail fast without calling _download_audio)
        rpc_server = MusicGenJSONRPCServer(port=0)
        rpc_resp = rpc_server._handle_analyze_reference(
            {"url": "https://www.youtube.com/watch?v=neverdownload", "request_id": "rpc-no-librosa"}
        )
        download_spy.assert_not_called()
        assert rpc_resp["success"] is False
        assert rpc_resp["code"] == 600
        assert rpc_resp["recoverable"] is True
        assert rpc_resp["request_id"] == "rpc-no-librosa"
        assert "pip install librosa" in rpc_resp["message"]

    def test_missing_soundfile_on_non_wav_raises_import_error_and_emits_code_600(
        self,
        tmp_path: Path,
        monkeypatch: pytest.MonkeyPatch,
    ) -> None:
        mp3_file = tmp_path / "reference.mp3"
        mp3_file.write_bytes(b"ID3\x03\x00\x00\x00\x00\x00\x00dummy")

        monkeypatch.setattr(file_analysis, "HAS_SOUNDFILE", False)
        monkeypatch.setattr(
            ref_mod,
            "_get_librosa",
            lambda: (_ for _ in ()).throw(ImportError("librosa is not installed")),
        )

        # Direct unit check: file_analysis._read_audio raises ImportError (not RuntimeError)
        with pytest.raises(ImportError, match="pip install soundfile"):
            file_analysis._read_audio(mp3_file)

        # OSC end-to-end check
        server = _create_test_osc_server()
        server._handle_analyze(
            OSCAddresses.ANALYZE,
            json.dumps(
                {
                    "schema_version": SCHEMA_VERSION,
                    "request_id": "req-no-soundfile",
                    "path": str(mp3_file),
                }
            ),
        )

        errors = _sent_payloads(server, OSCAddresses.ERROR)
        assert len(errors) == 1
        err = errors[0]
        assert err["code"] == ErrorCode.OPTIONAL_DEPENDENCY_MISSING == 600
        assert err["recoverable"] is True
        assert err["request_id"] == "req-no-soundfile"
        assert "pip install soundfile" in err["message"]
        assert _sent_payloads(server, OSCAddresses.ANALYZE_RESULT) == []

        # JSON-RPC parity check
        rpc_server = MusicGenJSONRPCServer(port=0)
        rpc_resp = rpc_server._handle_analyze_reference(
            {"path": str(mp3_file), "request_id": "rpc-no-soundfile"}
        )
        assert rpc_resp["success"] is False
        assert rpc_resp["code"] == 600
        assert rpc_resp["recoverable"] is True
        assert rpc_resp["request_id"] == "rpc-no-soundfile"
        assert "pip install soundfile" in rpc_resp["message"]

    def test_missing_mido_import_error_emits_code_600(
        self,
        tmp_path: Path,
        monkeypatch: pytest.MonkeyPatch,
    ) -> None:
        midi_file = tmp_path / "song.mid"
        midi_file.write_bytes(b"MThd\x00\x00\x00\x06\x00\x01\x00\x01\x01\xe0")

        monkeypatch.setattr(
            file_analysis,
            "analyze_path",
            lambda *a, **kw: (_ for _ in ()).throw(
                ModuleNotFoundError("No module named 'mido'", name="mido")
            ),
        )

        server = _create_test_osc_server()
        server._handle_analyze(
            OSCAddresses.ANALYZE,
            json.dumps(
                {
                    "schema_version": SCHEMA_VERSION,
                    "request_id": "req-no-mido",
                    "path": str(midi_file),
                }
            ),
        )

        errors = _sent_payloads(server, OSCAddresses.ERROR)
        assert len(errors) == 1
        err = errors[0]
        assert err["code"] == ErrorCode.OPTIONAL_DEPENDENCY_MISSING == 600
        assert err["recoverable"] is True
        assert err["request_id"] == "req-no-mido"
        assert "pip install mido" in err["message"]
