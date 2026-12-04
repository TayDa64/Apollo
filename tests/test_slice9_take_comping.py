"""Slice 9 tests: Take Lanes Studio Comping Revamp backend hardening & per-take RSI feedback."""

from __future__ import annotations

import json
from pathlib import Path
from typing import Any, Dict, List
from unittest.mock import MagicMock

import pytest

from apollo_colab_kit.schemas.rsi_records import ProducerFeedbackV1
from multimodal_gen.agent_bridge import AgentBridgeRegistry
from multimodal_gen.server.config import ErrorCode, OSCAddresses, SCHEMA_VERSION, ServerConfig
from multimodal_gen.server.jsonrpc_server import JSONRPC_INVALID_PARAMS, MusicGenJSONRPCServer
from multimodal_gen.server.osc_server import MusicGenOSCServer
from multimodal_gen.server.worker import GenerationRequest, GenerationResult


def _create_test_osc_server() -> MusicGenOSCServer:
    server = MusicGenOSCServer(config=ServerConfig(verbose=False))
    server._send_message = MagicMock()
    return server


def _sent_payloads(server: MusicGenOSCServer, address: str) -> List[Dict[str, Any]]:
    payloads: List[Dict[str, Any]] = []
    for call in server._send_message.call_args_list:  # type: ignore[attr-defined]
        if not call.args or call.args[0] != address:
            continue
        payloads.append(json.loads(call.args[1]))
    return payloads


def _write_multi_family_take_midi(
    tmp_path: Path,
    *,
    include_comp: bool = True,
    prefixed_names: bool = False,
) -> Path:
    mido = pytest.importorskip("mido")
    midi_path = tmp_path / "slice9_studio_comp.mid"

    mid = mido.MidiFile(ticks_per_beat=480)

    def _track(name: str, note: int, channel: int) -> Any:
        track = mido.MidiTrack()
        track.append(mido.MetaMessage("track_name", name=name, time=0))
        track.append(mido.Message("program_change", program=0, channel=channel, time=0))
        track.append(mido.Message("note_on", note=note, velocity=100, time=0, channel=channel))
        track.append(mido.Message("note_off", note=note, velocity=0, time=480, channel=channel))
        return track

    meta = mido.MidiTrack()
    meta.append(mido.MetaMessage("track_name", name="Meta", time=0))
    meta.append(mido.MetaMessage("set_tempo", tempo=500000, time=0))
    mid.tracks.append(meta)

    mid.tracks.append(_track("Pad", 72, 4))

    drums_base = "Drums"
    bass_base = "Bass: synth_bass" if prefixed_names else "Bass"
    lead_base = "Lead: whine_lead" if prefixed_names else "Melody"
    chords_base = "Chords: electric_piano" if prefixed_names else "Chords"

    for idx, note in ((1, 36), (2, 38), (3, 42)):
        mid.tracks.append(_track(f"{drums_base}_Take_{idx}", note, 9))
    if include_comp:
        mid.tracks.append(_track(f"{drums_base}_Comp", 40, 9))

    for idx, note in ((1, 48), (2, 50), (3, 52)):
        mid.tracks.append(_track(f"{bass_base}_Take_{idx}", note, 1))

    for idx, note in ((1, 60), (2, 62), (3, 64)):
        mid.tracks.append(_track(f"{chords_base}_Take_{idx}", note, 2))

    for idx, note in ((1, 72), (2, 74), (3, 76)):
        mid.tracks.append(_track(f"{lead_base}_Take_{idx}", note, 3))

    mid.save(str(midi_path))
    return midi_path


def _cache_generation_context(
    server: MusicGenOSCServer,
    midi_path: Path,
    *,
    request_id: str = "slice9-gen",
) -> None:
    request = GenerationRequest(
        prompt="West coast g-funk studio session",
        request_id=request_id,
        genre="g_funk",
        output_dir=str(midi_path.parent),
    )
    result = GenerationResult(
        task_id=f"task-{request_id}",
        request_id=request_id,
        success=True,
        midi_path=str(midi_path),
        metadata={"genre": "g_funk"},
    )
    server._pending_generation_request = request
    server._on_generation_complete(result)
    server._send_message.reset_mock()  # type: ignore[attr-defined]


class TestSlice9TakeSelectionAndCompRender:
    """Tests for hardened /take/select and /take/render with batched selected_takes & .wav output."""

    def test_select_take_deduplicates_aliases_and_rejects_invalid_take_id(self) -> None:
        server = _create_test_osc_server()

        server._handle_select_take(
            OSCAddresses.SELECT_TAKE,
            json.dumps({"request_id": "sel-1", "track": "drums", "take_id": "take_001"}),
        )
        server._handle_select_take(
            OSCAddresses.SELECT_TAKE,
            json.dumps({"request_id": "sel-2", "track": "Drums", "take_id": "Take 3"}),
        )
        server._handle_select_take(
            OSCAddresses.SELECT_TAKE,
            json.dumps({"request_id": "sel-bad", "track": "Drums", "take_id": "not_a_take"}),
        )

        selected_msgs = _sent_payloads(server, OSCAddresses.TAKE_SELECTED)
        errors = _sent_payloads(server, OSCAddresses.ERROR)

        assert len(selected_msgs) == 2
        assert selected_msgs[1]["track"] == "Drums"
        assert selected_msgs[1]["take_id"] == "Take 3"
        assert selected_msgs[1]["success"] is True

        # No stale lowercase duplicate left behind in _selected_takes
        assert list(server._selected_takes.keys()) == ["Drums"]
        assert server._selected_takes["Drums"] == "Take 3"

        assert len(errors) == 1
        assert errors[0]["request_id"] == "sel-bad"
        assert errors[0]["code"] == ErrorCode.INVALID_MESSAGE

    def test_render_take_applies_batched_selected_takes_over_stale_state_and_comp(
        self,
        tmp_path: Path,
    ) -> None:
        mido = pytest.importorskip("mido")
        server = _create_test_osc_server()
        midi_path = _write_multi_family_take_midi(tmp_path, include_comp=True, prefixed_names=False)
        _cache_generation_context(server, midi_path)

        # Simulate stale / out-of-order prior /take/select packets
        server._handle_select_take(
            OSCAddresses.SELECT_TAKE,
            json.dumps({"request_id": "stale-1", "track": "drums", "take_id": "1"}),
        )
        server._handle_select_take(
            OSCAddresses.SELECT_TAKE,
            json.dumps({"request_id": "stale-2", "track": "Bass", "take_id": "1"}),
        )
        server._send_message.reset_mock()  # type: ignore[attr-defined]

        captured: Dict[str, Any] = {}

        class FakeRenderer:
            def render_midi_file(self, in_midi: str, out_wav: str, parsed: Any) -> bool:
                captured["track_names"] = [t.name for t in mido.MidiFile(in_midi).tracks]
                captured["output_path"] = out_wav
                Path(out_wav).write_bytes(b"RIFF\x24\x00\x00\x00WAVE")
                return True

        server._create_audio_renderer = MagicMock(return_value=FakeRenderer())

        # Batched "Pick Favorites" / "Export Master WAV" payload mixing exact names & roles
        server._handle_render_take(
            OSCAddresses.RENDER_TAKE,
            json.dumps(
                {
                    "request_id": "render-batch-1",
                    "use_comp": True,
                    "selected_takes": {
                        "Drums": "take_003",   # Must override both stale Take 1 and Drums_Comp
                        "808": "2",            # Role match -> Bass
                        "keys": "take_002",    # Role match -> Chords
                        "lead": "Take 3",      # Role match -> Melody
                    },
                    "output_path": str(tmp_path / "renders"),
                }
            ),
        )

        errors = _sent_payloads(server, OSCAddresses.ERROR)
        rendered = _sent_payloads(server, OSCAddresses.TAKE_RENDERED)

        assert errors == []
        assert len(rendered) == 1
        assert rendered[0]["request_id"] == "render-batch-1"
        assert rendered[0]["success"] is True
        assert Path(rendered[0]["output_path"]).is_file()
        assert Path(rendered[0]["output_path"]).parent == tmp_path / "renders"
        assert captured["track_names"] == [
            "Meta",
            "Pad",
            "Drums_Take_3",
            "Bass_Take_2",
            "Chords_Take_2",
            "Melody_Take_3",
        ]
        assert rendered[0]["selected_takes"] == {
            "Drums": "take_003",
            "Bass": "take_002",
            "Chords": "take_002",
            "Melody": "take_003",
        }

    def test_render_take_matches_normalized_family_names_and_colon_parts(
        self,
        tmp_path: Path,
    ) -> None:
        mido = pytest.importorskip("mido")
        server = _create_test_osc_server()
        midi_path = _write_multi_family_take_midi(tmp_path, include_comp=False, prefixed_names=True)
        _cache_generation_context(server, midi_path)

        captured: Dict[str, Any] = {}

        class FakeRenderer:
            def render_midi_file(self, in_midi: str, out_wav: str, parsed: Any) -> bool:
                captured["track_names"] = [t.name for t in mido.MidiFile(in_midi).tracks]
                Path(out_wav).write_bytes(b"RIFF\x24\x00\x00\x00WAVE")
                return True

        server._create_audio_renderer = MagicMock(return_value=FakeRenderer())

        server._handle_render_take(
            OSCAddresses.RENDER_TAKE,
            json.dumps(
                {
                    "request_id": "render-norm-1",
                    "use_comp": False,
                    "selected_takes": {
                        "Drums_Take_1": "2",           # Stripped _Take_N -> Drums
                        "bass_synth_bass": "take_003", # Normalized family -> Bass: synth_bass
                        "chords": "2",                 # Colon prefix -> Chords: electric_piano
                        "whine_lead": "3",             # Colon suffix -> Lead: whine_lead
                    },
                    "output_path": str(tmp_path / "norm_out"),
                }
            ),
        )

        assert _sent_payloads(server, OSCAddresses.ERROR) == []
        assert captured["track_names"] == [
            "Meta",
            "Pad",
            "Drums_Take_2",
            "Bass: synth_bass_Take_3",
            "Chords: electric_piano_Take_2",
            "Lead: whine_lead_Take_3",
        ]

    def test_render_take_explicit_wav_output_path_creates_parents_and_reports_exact_path(
        self,
        tmp_path: Path,
    ) -> None:
        mido = pytest.importorskip("mido")
        server = _create_test_osc_server()
        midi_path = _write_multi_family_take_midi(tmp_path, include_comp=False)
        _cache_generation_context(server, midi_path)

        target_wav = tmp_path / "exports" / "nested_masters" / "Final_Studio_Comp.wav"
        assert not target_wav.parent.exists()

        captured: Dict[str, Any] = {}

        class FakeRenderer:
            def render_midi_file(self, in_midi: str, out_wav: str, parsed: Any) -> bool:
                captured["track_names"] = [t.name for t in mido.MidiFile(in_midi).tracks]
                captured["out_wav"] = out_wav
                Path(out_wav).write_bytes(b"RIFF\x24\x00\x00\x00WAVE")
                return True

        server._create_audio_renderer = MagicMock(return_value=FakeRenderer())

        server._handle_render_take(
            OSCAddresses.RENDER_TAKE,
            json.dumps(
                {
                    "request_id": "render-exact-wav",
                    "use_comp": True,
                    "selected_takes": {
                        "Drums": "take_002",
                        "Bass": "take_003",
                    },
                    "output_path": str(target_wav),
                }
            ),
        )

        errors = _sent_payloads(server, OSCAddresses.ERROR)
        rendered = _sent_payloads(server, OSCAddresses.TAKE_RENDERED)

        assert errors == []
        assert len(rendered) == 1
        assert rendered[0]["request_id"] == "render-exact-wav"
        assert rendered[0]["output_path"] == str(target_wav)
        assert captured["out_wav"] == str(target_wav)
        assert target_wav.is_file()
        assert captured["track_names"] == [
            "Meta",
            "Pad",
            "Drums_Take_2",
            "Bass_Take_3",
            "Chords_Take_1",
            "Melody_Take_1",
        ]

    def test_render_take_rejects_invalid_selected_takes_payload(self, tmp_path: Path) -> None:
        server = _create_test_osc_server()
        midi_path = _write_multi_family_take_midi(tmp_path, include_comp=False)
        _cache_generation_context(server, midi_path)

        server._handle_render_take(
            OSCAddresses.RENDER_TAKE,
            json.dumps(
                {
                    "request_id": "render-bad-sel",
                    "use_comp": True,
                    "selected_takes": {"Drums": "bogus_take"},
                    "output_path": str(tmp_path / "bad.wav"),
                }
            ),
        )

        errors = _sent_payloads(server, OSCAddresses.ERROR)
        rendered = _sent_payloads(server, OSCAddresses.TAKE_RENDERED)

        assert len(errors) == 1
        assert errors[0]["request_id"] == "render-bad-sel"
        assert errors[0]["code"] == ErrorCode.INVALID_MESSAGE
        assert rendered == []


class TestSlice9RsiTakePreferenceJsonRpc:
    """Tests for JSON-RPC ``rsi/record_take_preference`` zero-PII local RSI persistence."""

    def _create_rpc_server(self, tmp_path: Path) -> tuple[MusicGenJSONRPCServer, AgentBridgeRegistry]:
        bridge = AgentBridgeRegistry(config_dir=tmp_path)
        rpc = MusicGenJSONRPCServer(agent_bridge=bridge)
        return rpc, bridge

    def test_record_take_preference_like_dislike_clear_persists_valid_zero_pii_records(
        self,
        tmp_path: Path,
    ) -> None:
        rpc, bridge = self._create_rpc_server(tmp_path)
        sensitive_prompt = (
            "Smooth G-Funk for user@example.com from C:\\Users\\secret\\track.wav "
            "and https://private.example.org/ref"
        )

        # 1. Like (string label)
        res_like = rpc.dispatch(
            "rsi/record_take_preference",
            {
                "track": "Lead: whine_lead",
                "take_id": "take_002",
                "rating": "Like",
                "variation_type": "melody",
                "seed": 1507035041,
                "genre": "g_funk",
                "bpm": 92,
                "prompt": sensitive_prompt,
            },
            req_id=1,
        )
        assert "result" in res_like
        r1 = res_like["result"]
        assert r1["ok"] is True
        assert r1["schema_version"] == SCHEMA_VERSION
        assert r1["recorded"] is True
        assert r1["rating"] == "like"
        assert r1["rating_value"] == 1
        assert r1["signal_type"] == "take_selected"
        assert r1["binary_label"] == 1
        assert r1["chosen_plan_hash"] == r1["plan_hash"]
        assert r1["rejected_plan_hash"] is None
        assert r1["variation_type"] == "melody"
        assert r1["seed"] == 1507035041
        assert r1["bpm"] == 92.0
        assert r1["genre_id"] == "g_funk"

        # 2. Dislike (numeric -1)
        res_dislike = rpc.dispatch(
            "rsi/record_take_preference",
            {
                "track": "Drums",
                "take_id": "take_003",
                "rating": -1,
                "variation_type": "rhythm",
                "seed": 424242,
                "genre": "g_funk",
                "bpm": 92.5,
                "prompt": sensitive_prompt,
            },
            req_id=2,
        )
        assert "result" in res_dislike
        r2 = res_dislike["result"]
        assert r2["ok"] is True
        assert r2["recorded"] is True
        assert r2["rating"] == "dislike"
        assert r2["rating_value"] == -1
        assert r2["signal_type"] == "take_selected"
        assert r2["binary_label"] == -1
        assert r2["rejected_plan_hash"] == r2["plan_hash"]
        assert r2["chosen_plan_hash"] is None

        # 3. Clear (string "clear")
        res_clear = rpc.dispatch(
            "rsi/record_take_preference",
            {
                "track": "Lead: whine_lead",
                "take_id": "take_002",
                "rating": "clear",
                "variation_type": "melody",
                "seed": 1507035041,
                "genre": "g_funk",
                "bpm": 92,
            },
            req_id=3,
        )
        assert "result" in res_clear
        r3 = res_clear["result"]
        assert r3["ok"] is True
        assert r3["recorded"] is True
        assert r3["rating"] == "clear"
        assert r3["rating_value"] == 0
        assert r3["signal_type"] == "take_selected"
        assert r3["binary_label"] is None
        assert r3["chosen_plan_hash"] is None
        assert r3["rejected_plan_hash"] is None
        assert r3["genre_signal_count"] == 3

        # Inspect persisted JSONL directly: strict ProducerFeedbackV1 + zero PII
        feedback_path = bridge.memory_store.feedback_store.storage_path
        assert feedback_path.is_file()
        raw_text = feedback_path.read_text(encoding="utf-8")
        assert "user@example.com" not in raw_text
        assert "C:\\Users\\secret" not in raw_text
        assert "https://private.example.org" not in raw_text
        assert "Smooth G-Funk" not in raw_text

        lines = [line for line in raw_text.splitlines() if line.strip()]
        assert len(lines) == 3

        parsed_records = [ProducerFeedbackV1.model_validate(json.loads(line)) for line in lines]
        assert parsed_records[0].binary_label == 1
        assert parsed_records[0].chosen_plan_hash is not None
        assert parsed_records[0].rejected_plan_hash is None
        assert parsed_records[0].highlighted_tracks == ["Lead: whine_lead"]

        assert parsed_records[1].binary_label == -1
        assert parsed_records[1].rejected_plan_hash is not None
        assert parsed_records[1].chosen_plan_hash is None
        assert parsed_records[1].highlighted_tracks == ["Drums"]

        assert parsed_records[2].binary_label is None
        assert parsed_records[2].chosen_plan_hash is None
        assert parsed_records[2].rejected_plan_hash is None
        assert parsed_records[2].edit_deltas[0].notes is not None
        assert "take_pref=clear" in parsed_records[2].edit_deltas[0].notes

    def test_record_take_preference_validates_required_params_and_rating(
        self,
        tmp_path: Path,
    ) -> None:
        rpc, _ = self._create_rpc_server(tmp_path)

        missing_track = rpc.dispatch(
            "rsi/record_take_preference",
            {"take_id": "1", "rating": "like"},
            req_id=10,
        )
        assert missing_track["error"]["code"] == JSONRPC_INVALID_PARAMS

        missing_take = rpc.dispatch(
            "rsi/record_take_preference",
            {"track": "Drums", "rating": "like"},
            req_id=11,
        )
        assert missing_take["error"]["code"] == JSONRPC_INVALID_PARAMS

        bad_rating = rpc.dispatch(
            "rsi/record_take_preference",
            {"track": "Drums", "take_id": "1", "rating": "meh"},
            req_id=12,
        )
        assert bad_rating["error"]["code"] == JSONRPC_INVALID_PARAMS

        bool_rating = rpc.dispatch(
            "rsi/record_take_preference",
            {"track": "Drums", "take_id": "1", "rating": True},
            req_id=13,
        )
        assert bool_rating["error"]["code"] == JSONRPC_INVALID_PARAMS

    def test_record_take_preference_respects_rsi_disabled_setting(self, tmp_path: Path) -> None:
        rpc, bridge = self._create_rpc_server(tmp_path)
        bridge.update_settings({"rsi": {"rsi_medium_feedback_enabled": False}})

        res = rpc.dispatch(
            "rsi/record_take_preference",
            {"track": "Bass", "take_id": "take_002", "rating": "like", "genre": "trap"},
            req_id=20,
        )
        assert "result" in res
        assert res["result"]["ok"] is True
        assert res["result"]["status"] == "disabled"
        assert res["result"]["recorded"] is False
        assert not bridge.memory_store.feedback_store.storage_path.exists()


def _extract_note_on_pitches(track: Any) -> List[int]:
    return [
        int(msg.note)
        for msg in track
        if getattr(msg, "type", "") == "note_on" and getattr(msg, "velocity", 0) > 0
    ]


def _read_wav_float32(wav_path: Path) -> Any:
    import wave

    import numpy as np

    with wave.open(str(wav_path), "rb") as wf:
        channels = wf.getnchannels()
        sampwidth = wf.getsampwidth()
        frames = wf.readframes(wf.getnframes())

    if sampwidth == 2:
        data = np.frombuffer(frames, dtype=np.int16).astype(np.float32) / 32768.0
    elif sampwidth == 3:
        raw = np.frombuffer(frames, dtype=np.uint8).reshape(-1, 3)
        signed = (
            raw[:, 0].astype(np.int32)
            | (raw[:, 1].astype(np.int32) << 8)
            | (raw[:, 2].astype(np.int32) << 16)
        )
        signed = np.where(signed >= 0x800000, signed - 0x1000000, signed)
        data = signed.astype(np.float32) / float(0x800000)
    else:
        data = np.frombuffer(frames, dtype=np.int32).astype(np.float32) / 2147483648.0

    if channels > 1:
        data = data.reshape(-1, channels)
    return data


class TestSlice91ActiveTakeRenderMidi:
    """Slice 9.1 E2E tests for active-take-only MIDI filtering and AudioRenderer parity."""

    def test_single_take_midi_returns_none_with_zero_regression(self, tmp_path: Path) -> None:
        mido = pytest.importorskip("mido")
        from multimodal_gen.take_generator import build_active_take_render_midi

        midi_path = tmp_path / "single_take.mid"
        mid = mido.MidiFile(ticks_per_beat=480)

        meta = mido.MidiTrack()
        meta.append(mido.MetaMessage("track_name", name="Meta", time=0))
        meta.append(mido.MetaMessage("set_tempo", tempo=500000, time=0))
        mid.tracks.append(meta)

        for name, note, ch in (
            ("Drums", 36, 9),
            ("Bass", 48, 1),
            ("Chords", 60, 2),
            ("Melody", 72, 3),
            ("Pad", 64, 4),
        ):
            track = mido.MidiTrack()
            track.append(mido.MetaMessage("track_name", name=name, time=0))
            track.append(mido.Message("note_on", note=note, velocity=100, time=0, channel=ch))
            track.append(mido.Message("note_off", note=note, velocity=0, time=480, channel=ch))
            mid.tracks.append(track)

        mid.save(str(midi_path))

        assert build_active_take_render_midi(midi_path, prefer_comp=False) is None
        assert build_active_take_render_midi(midi_path, prefer_comp=True) is None
        assert list(tmp_path.glob("*.mid")) == [midi_path]

    def test_three_take_five_instruments_filters_to_take1_clean_names_only(
        self,
        tmp_path: Path,
    ) -> None:
        mido = pytest.importorskip("mido")
        from multimodal_gen.take_generator import build_active_take_render_midi

        midi_path = tmp_path / "three_take_5inst.mid"
        mid = mido.MidiFile(ticks_per_beat=480)

        meta = mido.MidiTrack()
        meta.append(mido.MetaMessage("track_name", name="Meta", time=0))
        meta.append(mido.MetaMessage("set_tempo", tempo=500000, time=0))
        mid.tracks.append(meta)

        instruments = [
            ("Drums", 9),
            ("Bass", 1),
            ("Chords", 2),
            ("Melody", 3),
            ("Pad", 4),
        ]
        # Distinct pitch markers per take: Take 1 = C4 (60), Take 2 = F#4 (66), Take 3 = B4 (71)
        take_pitches = ((1, 60), (2, 66), (3, 71))

        for inst_name, ch in instruments:
            for take_num, pitch in take_pitches:
                track = mido.MidiTrack()
                track.append(mido.MetaMessage("track_name", name=f"{inst_name}_Take_{take_num}", time=0))
                track.append(mido.Message("program_change", program=0, channel=ch, time=0))
                track.append(mido.Message("note_on", note=pitch, velocity=100, time=0, channel=ch))
                track.append(mido.Message("note_off", note=pitch, velocity=0, time=480, channel=ch))
                mid.tracks.append(track)

        mid.save(str(midi_path))
        assert len(mido.MidiFile(str(midi_path)).tracks) == 16  # Meta + 15 take tracks

        filtered_path = build_active_take_render_midi(midi_path, prefer_comp=False)
        assert filtered_path is not None
        try:
            assert filtered_path.is_file()
            assert filtered_path != midi_path
            assert filtered_path.parent == midi_path.parent

            # Source MIDI on disk must remain untouched with all 15 take tracks for JUCE comping
            source_mid = mido.MidiFile(str(midi_path))
            assert len(source_mid.tracks) == 16

            filtered_mid = mido.MidiFile(str(filtered_path))
            assert filtered_mid.ticks_per_beat == 480
            assert len(filtered_mid.tracks) == 6  # Meta + 5 active instrument tracks

            track_names = [t.name for t in filtered_mid.tracks]
            assert track_names == ["Meta", "Drums", "Bass", "Chords", "Melody", "Pad"]
            assert all("_Take_" not in name and "_Comp" not in name for name in track_names)

            all_pitches: List[int] = []
            for inst_track in filtered_mid.tracks[1:]:
                pitches = _extract_note_on_pitches(inst_track)
                assert pitches == [60]
                all_pitches.extend(pitches)

            assert all_pitches == [60, 60, 60, 60, 60]
            assert 66 not in all_pitches
            assert 71 not in all_pitches
        finally:
            filtered_path.unlink(missing_ok=True)

    def test_prefer_comp_selects_comp_tracks_cleanly_without_take_leakage(
        self,
        tmp_path: Path,
    ) -> None:
        mido = pytest.importorskip("mido")
        from multimodal_gen.take_generator import build_active_take_render_midi

        midi_path = tmp_path / "comp_session.mid"
        mid = mido.MidiFile(ticks_per_beat=480)

        meta = mido.MidiTrack()
        meta.append(mido.MetaMessage("track_name", name="Meta", time=0))
        meta.append(mido.MetaMessage("set_tempo", tempo=500000, time=0))
        mid.tracks.append(meta)

        def _make_track(name: str, pitch: int, ch: int) -> Any:
            t = mido.MidiTrack()
            t.append(mido.MetaMessage("track_name", name=name, time=0))
            t.append(mido.Message("note_on", note=pitch, velocity=100, time=0, channel=ch))
            t.append(mido.Message("note_off", note=pitch, velocity=0, time=480, channel=ch))
            return t

        mid.tracks.append(_make_track("FX", 55, 5))
        for base, ch in (("Drums", 9), ("Bass", 1), ("Lead: whine_lead", 3)):
            for idx, pitch in ((1, 60), (2, 66), (3, 71)):
                mid.tracks.append(_make_track(f"{base}_Take_{idx}", pitch, ch))

        # Mirror main.py Step 3.6: *_Comp tracks appended at end of file; Bass has no Comp -> Take 1 fallback
        mid.tracks.append(_make_track("Drums_Comp", 64, 9))
        mid.tracks.append(_make_track("Lead: whine_lead_Comp", 64, 3))
        mid.save(str(midi_path))

        comp_filtered = build_active_take_render_midi(midi_path, prefer_comp=True)
        assert comp_filtered is not None
        try:
            comp_mid = mido.MidiFile(str(comp_filtered))
            names = [t.name for t in comp_mid.tracks]
            assert names == ["Meta", "FX", "Drums", "Bass", "Lead: whine_lead"]
            assert all("_Take_" not in n and "_Comp" not in n for n in names)

            pitches_by_track = {t.name: _extract_note_on_pitches(t) for t in comp_mid.tracks[1:]}
            assert pitches_by_track == {
                "FX": [55],
                "Drums": [64],              # Selected Drums_Comp
                "Bass": [60],               # Fallback to Bass_Take_1
                "Lead: whine_lead": [64],   # Selected Lead: whine_lead_Comp
            }
        finally:
            comp_filtered.unlink(missing_ok=True)

        # With prefer_comp=False, *_Comp must NOT leak and Take 1 must be chosen for all families
        take1_filtered = build_active_take_render_midi(midi_path, prefer_comp=False)
        assert take1_filtered is not None
        try:
            take1_mid = mido.MidiFile(str(take1_filtered))
            pitches_by_track = {t.name: _extract_note_on_pitches(t) for t in take1_mid.tracks[1:]}
            assert pitches_by_track == {
                "FX": [55],
                "Drums": [60],
                "Bass": [60],
                "Lead: whine_lead": [60],
            }
        finally:
            take1_filtered.unlink(missing_ok=True)

    def test_lowest_take_fallback_when_take1_missing_and_case_insensitive(
        self,
        tmp_path: Path,
    ) -> None:
        mido = pytest.importorskip("mido")
        from multimodal_gen.take_generator import build_active_take_render_midi

        midi_path = tmp_path / "missing_take1.mid"
        mid = mido.MidiFile(ticks_per_beat=480)
        meta = mido.MidiTrack()
        meta.append(mido.MetaMessage("track_name", name="Meta", time=0))
        mid.tracks.append(meta)

        for name, pitch in (("Melody_take_3", 71), ("Melody_TAKE_2", 66)):
            t = mido.MidiTrack()
            t.append(mido.MetaMessage("track_name", name=name, time=0))
            t.append(mido.Message("note_on", note=pitch, velocity=96, time=0, channel=0))
            t.append(mido.Message("note_off", note=pitch, velocity=0, time=480, channel=0))
            mid.tracks.append(t)

        mid.save(str(midi_path))

        filtered = build_active_take_render_midi(midi_path)
        assert filtered is not None
        try:
            out_mid = mido.MidiFile(str(filtered))
            assert [t.name for t in out_mid.tracks] == ["Meta", "Melody"]
            assert _extract_note_on_pitches(out_mid.tracks[1]) == [66]
        finally:
            filtered.unlink(missing_ok=True)

    def test_real_audio_renderer_filtered_3take_matches_clean_1take_audio_and_rms(
        self,
        tmp_path: Path,
    ) -> None:
        mido = pytest.importorskip("mido")
        np = pytest.importorskip("numpy")
        from multimodal_gen.audio_renderer import AudioRenderer
        from multimodal_gen.take_generator import build_active_take_render_midi

        def _make_meta() -> Any:
            meta = mido.MidiTrack()
            meta.append(mido.MetaMessage("track_name", name="Meta", time=0))
            meta.append(mido.MetaMessage("set_tempo", tempo=500000, time=0))
            return meta

        def _make_inst_track(
            name: str,
            channel: int,
            program: int,
            notes: List[tuple[int, int, int, int]],
        ) -> Any:
            track = mido.MidiTrack()
            track.append(mido.MetaMessage("track_name", name=name, time=0))
            if channel != 9:
                track.append(mido.Message("program_change", program=program, channel=channel, time=0))
            events: List[tuple[int, str, int, int]] = []
            for start, dur, pitch, vel in notes:
                events.append((start, "on", pitch, vel))
                events.append((start + dur, "off", pitch, 0))
            events.sort(key=lambda e: (e[0], e[1] == "on"))
            cur = 0
            for tick, etype, pitch, vel in events:
                delta = tick - cur
                msg_type = "note_on" if etype == "on" else "note_off"
                track.append(mido.Message(msg_type, note=pitch, velocity=vel, channel=channel, time=delta))
                cur = tick
            track.append(mido.MetaMessage("end_of_track", time=0))
            return track

        # 5 instruments with clean Take 1 musical phrases vs clashing Take 2 (F#4) & Take 3 (B4) phrases
        instrument_specs = [
            ("Drums", 9, 0, [(0, 120, 36, 110), (480, 120, 38, 100)], [(240, 120, 36, 115), (720, 120, 38, 110)], [(120, 120, 36, 120), (600, 120, 38, 115)]),
            ("Bass", 1, 33, [(0, 480, 48, 100), (480, 480, 48, 95)], [(240, 480, 54, 110), (720, 480, 54, 110)], [(120, 480, 59, 115), (600, 480, 59, 115)]),
            ("Chords", 2, 4, [(0, 960, 60, 90)], [(240, 720, 66, 105)], [(120, 840, 71, 110)]),
            ("Melody", 3, 80, [(0, 480, 60, 95), (480, 480, 64, 95)], [(240, 480, 66, 110), (720, 480, 66, 110)], [(120, 480, 71, 115), (600, 480, 71, 115)]),
            ("Pad", 4, 89, [(0, 960, 60, 80)], [(0, 960, 66, 100)], [(0, 960, 71, 105)]),
        ]

        # 1. Clean 1-take MIDI
        clean_1take_midi = tmp_path / "clean_1take.mid"
        mid_1 = mido.MidiFile(ticks_per_beat=480)
        mid_1.tracks.append(_make_meta())
        for name, ch, prog, take1_notes, _, _ in instrument_specs:
            mid_1.tracks.append(_make_inst_track(name, ch, prog, take1_notes))
        mid_1.save(str(clean_1take_midi))

        # 2. Multi-take 3-take MIDI (15 take tracks + Meta)
        three_take_midi = tmp_path / "three_take.mid"
        mid_3 = mido.MidiFile(ticks_per_beat=480)
        mid_3.tracks.append(_make_meta())
        for name, ch, prog, take1_notes, take2_notes, take3_notes in instrument_specs:
            mid_3.tracks.append(_make_inst_track(f"{name}_Take_1", ch, prog, take1_notes))
            mid_3.tracks.append(_make_inst_track(f"{name}_Take_2", ch, prog, take2_notes))
            mid_3.tracks.append(_make_inst_track(f"{name}_Take_3", ch, prog, take3_notes))
        mid_3.save(str(three_take_midi))

        filtered_midi = build_active_take_render_midi(three_take_midi, prefer_comp=False)
        assert filtered_midi is not None

        wav_1take = tmp_path / "render_1take.wav"
        wav_3take_filtered = tmp_path / "render_3take_filtered.wav"
        wav_3take_unfiltered = tmp_path / "render_3take_unfiltered.wav"

        try:
            def _render_deterministic(src_midi: Path, dst_wav: Path) -> bool:
                np.random.seed(2026)
                renderer = AudioRenderer(
                    use_fluidsynth=False,
                    use_bwf=False,
                    tail_seconds=0.1,
                    genre="g_funk",
                )
                return renderer.render_midi_file(str(src_midi), str(dst_wav), parsed=None)

            assert _render_deterministic(clean_1take_midi, wav_1take) is True
            assert _render_deterministic(filtered_midi, wav_3take_filtered) is True
            assert _render_deterministic(three_take_midi, wav_3take_unfiltered) is True

            audio_1take = _read_wav_float32(wav_1take)
            audio_filtered = _read_wav_float32(wav_3take_filtered)
            audio_unfiltered = _read_wav_float32(wav_3take_unfiltered)

            rms_1take = float(np.sqrt(np.mean(audio_1take ** 2)))
            rms_filtered = float(np.sqrt(np.mean(audio_filtered ** 2)))
            rms_unfiltered = float(np.sqrt(np.mean(audio_unfiltered ** 2)))

            assert rms_1take > 1e-3, "Rendered 1-take audio should not be silent"
            assert audio_filtered.shape == audio_1take.shape
            assert abs(rms_filtered - rms_1take) < 1e-6, (
                f"Filtered 3-take RMS ({rms_filtered}) must match 1-take RMS ({rms_1take})"
            )
            assert np.allclose(audio_filtered, audio_1take, atol=1e-6), (
                "Filtered 3-take rendered waveform must match clean 1-take rendered waveform"
            )

            # Prove that WITHOUT filtering, rendering the 3-take MIDI layers all takes (different waveform)
            min_len = min(len(audio_1take), len(audio_unfiltered))
            diff_unfiltered = float(np.mean(np.abs(audio_unfiltered[:min_len] - audio_1take[:min_len])))
            assert rms_unfiltered > 1e-3
            assert diff_unfiltered > 1e-3, (
                "Unfiltered 3-take MIDI should audibly diverge from 1-take due to multi-take layering"
            )
        finally:
            filtered_midi.unlink(missing_ok=True)

    def test_take_and_comp_to_midi_track_preserve_program_change_and_expression(
        self,
        tmp_path: Path,
    ) -> None:
        mido = pytest.importorskip("mido")
        from multimodal_gen.take_generator import (
            CompResult,
            NoteVariation,
            TakeLane,
            build_active_take_render_midi,
            comp_to_midi_track,
            take_to_midi_track,
        )

        # Build a realistic source track with GM program 38 (Synth Bass 1), CC1/CC5/CC65, and pitchwheel
        source = mido.MidiTrack()
        source.append(mido.MetaMessage("track_name", name="Bass: moog_bass", time=0))
        source.append(mido.Message("control_change", control=0, value=0, channel=1, time=0))
        source.append(mido.Message("program_change", program=38, channel=1, time=0))
        source.append(mido.Message("control_change", control=65, value=127, channel=1, time=0))
        source.append(mido.Message("control_change", control=5, value=48, channel=1, time=0))
        source.append(mido.Message("note_on", note=43, velocity=100, channel=1, time=0))
        source.append(mido.Message("pitchwheel", pitch=1024, channel=1, time=120))
        source.append(mido.Message("note_off", note=43, velocity=0, channel=1, time=360))
        source.append(mido.MetaMessage("end_of_track", time=0))

        take = TakeLane(
            take_id=0,
            seed=42,
            variation_type="combined",
            notes=[
                NoteVariation(pitch=43, start_tick=0, duration_ticks=480, velocity=102, channel=1),
                NoteVariation(pitch=48, start_tick=480, duration_ticks=480, velocity=98, channel=1),
            ],
            midi_track_name="Bass: moog_bass_Take_1",
            original_track_name="Bass: moog_bass",
        )
        take_track = take_to_midi_track(take, source_track=source)

        prog_msgs = [m for m in take_track if m.type == "program_change"]
        cc_msgs = [m for m in take_track if m.type == "control_change"]
        pw_msgs = [m for m in take_track if m.type == "pitchwheel"]
        assert len(prog_msgs) == 1 and prog_msgs[0].program == 38 and prog_msgs[0].channel == 1
        assert {(m.control, m.value) for m in cc_msgs} == {(0, 0), (65, 127), (5, 48)}
        assert len(pw_msgs) == 1 and pw_msgs[0].pitch == 1024

        # program_change MUST precede the first note_on so synth never plays GM Program 0 (Grand Piano)
        first_prog_idx = next(i for i, m in enumerate(take_track) if m.type == "program_change")
        first_note_idx = next(i for i, m in enumerate(take_track) if m.type == "note_on")
        assert first_prog_idx < first_note_idx

        # CompResult must also preserve program_change & expression
        comp_res = CompResult(
            sections=[],
            comp_notes=list(take.notes),
            source_takes=[take],
            midi_track_name="Bass: moog_bass_Comp",
            original_track_name="Bass: moog_bass",
        )
        comp_track = comp_to_midi_track(comp_res, source_track=source)
        comp_progs = [m for m in comp_track if m.type == "program_change"]
        assert len(comp_progs) == 1 and comp_progs[0].program == 38

        # Round-trip through build_active_take_render_midi keeps program 38 intact
        midi_path = tmp_path / "prog_preserve.mid"
        mid = mido.MidiFile(ticks_per_beat=480)
        meta = mido.MidiTrack()
        meta.append(mido.MetaMessage("track_name", name="Meta", time=0))
        mid.tracks.append(meta)
        mid.tracks.append(take_track)
        mid.save(str(midi_path))

        filtered = build_active_take_render_midi(midi_path)
        assert filtered is not None
        try:
            out_mid = mido.MidiFile(str(filtered))
            out_progs = [m for m in out_mid.tracks[1] if m.type == "program_change"]
            assert len(out_progs) == 1 and out_progs[0].program == 38
        finally:
            filtered.unlink(missing_ok=True)
