"""Slice 6.5 Pillar A: Live Transport Wiring & GenrePack v1 SSOT Tests.

Covers:
1. Real HTTP POST JSON-RPC 2.0 round-trips on an ephemeral localhost port (port=0)
   for ALL 16 Slice 5A/5B/6/6.5 methods (`rsi/*`, `genre/compose_mix`,
   `genre/list_packs`, `vocal/orchestrate_overdub`, `threads/save`, `threads/load`)
   verifying HTTP 200, zero `-32601` errors, and `SCHEMA_VERSION = 1`.
2. JSON-RPC & OSC `/generate` additive field unpacking (`duration_seconds`,
   `explicit_duration`, `vocal_pocket`, `genre_mix`), unclamped `duration_bars`
   up to 256, and protection of prompt duration from default 8-bar clobbering.
3. OSC `/complete` additive `verifier_diagnostic` and `audio_audit` surfacing
   while preserving all legacy `/complete` fields intact.
4. OSC `/genres` (`/genres_loaded`) & JSON-RPC `genre/list_packs` returning all
   29+ GenrePack v1 packs + live drop-in YAML pack discovery.
5. Worker `genre_mix` (`genre_pack_adapter.resolve_genre_or_mix`) and proactive
   `VocalPocketConfig` space carving execution.
"""

from __future__ import annotations

import json
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple
import urllib.request

import pytest

from multimodal_gen.agent_bridge import AgentBridgeRegistry
from multimodal_gen.server.config import OSCAddresses, SCHEMA_VERSION, ServerConfig
from multimodal_gen.server.jsonrpc_server import MusicGenJSONRPCServer
from multimodal_gen.server.osc_server import MusicGenOSCServer
from multimodal_gen.server.worker import (
    GenerationRequest,
    GenerationResult,
    GenerationWorker,
    Task,
    apply_genre_mix_to_score_plan,
    apply_vocal_pocket_carving,
    build_run_generation_kwargs,
    resolve_effective_duration_bars,
    resolve_request_genre_mix,
)


REQUIRED_29_SUBSET = (
    "amapiano",
    "tezeta_6_8",
    "dark_trap",
    "classic_rock",
    "grunge",
    "punk_rock",
    "indie_rock",
    "alternative_rock",
)

ALL_16_SLICE65_METHODS = (
    "rsi/record_feedback",
    "rsi/list_proposals",
    "rsi/generate_proposals",
    "rsi/approve_proposal",
    "rsi/reject_proposal",
    "rsi/rollback_pack",
    "rsi/model_status",
    "rsi/promote_checkpoint",
    "rsi/rollback_checkpoint",
    "rsi/set_distill_opt_in",
    "rsi/export_distill_bundle",
    "genre/compose_mix",
    "genre/list_packs",
    "vocal/orchestrate_overdub",
    "threads/save",
    "threads/load",
)


def _post_jsonrpc(
    port: int,
    method: str,
    params: Optional[Dict[str, Any]] = None,
    req_id: Any = 1,
) -> Tuple[int, Dict[str, Any]]:
    """Send a real HTTP POST JSON-RPC 2.0 request to 127.0.0.1:<port>."""
    payload = {
        "jsonrpc": "2.0",
        "method": method,
        "params": params if params is not None else {},
        "id": req_id,
    }
    raw = json.dumps(payload).encode("utf-8")
    req = urllib.request.Request(
        f"http://127.0.0.1:{port}",
        data=raw,
        headers={"Content-Type": "application/json"},
        method="POST",
    )
    with urllib.request.urlopen(req, timeout=10.0) as resp:
        status_code = int(resp.status)
        body = json.loads(resp.read().decode("utf-8"))
    return status_code, body


def _sample_dropin_yaml(pack_id: str = "tigrigna_club_test") -> str:
    return (
        "schema_version: genre_pack_v1\n"
        f"id: {pack_id}\n"
        "version: '1.0.0'\n"
        "display_name: Tigrigna Club Test\n"
        "extends: eskista\n"
        "family: ethiopian\n"
        "aliases:\n"
        "  - tigrigna_club\n"
        "  - guayla_club\n"
        "provenance:\n"
        "  source: community\n"
        "  status: promoted\n"
        "  author: test_user\n"
        "rhythm:\n"
        "  bpm_range: [122.0, 148.0]\n"
        "  default_bpm: 134.0\n"
        "  default_meter: [6, 8]\n"
        "  default_swing: 0.14\n"
        "  hihat_density: '8th'\n"
        "  hihat_rolls: false\n"
    )


def _sample_score_plan() -> Dict[str, Any]:
    return {
        "schema_version": "score_plan_v1",
        "prompt": "Warm soulful ethio jazz vocal backing",
        "bpm": 104.0,
        "key": "A",
        "mode": "minor",
        "time_signature": [6, 8],
        "genre": "ethio_jazz",
        "duration_bars": 8,
        "sections": [
            {"name": "verse_1", "type": "verse", "bars": 4, "energy": 0.55, "tension": 0.45},
            {"name": "chorus_1", "type": "chorus", "bars": 4, "energy": 0.88, "tension": 0.82},
        ],
        "tracks": [
            {"role": "drums", "instrument": "kebero", "density": 0.72},
            {"role": "bass", "instrument": "upright_bass", "density": 0.55},
            {"role": "keys", "instrument": "rhodes", "octave": 4, "density": 0.65},
            {"role": "lead", "instrument": "washint", "octave": 5, "density": 0.85},
        ],
    }


# =============================================================================
# 1. LIVE HTTP POST JSON-RPC 2.0 SERVER — ALL 16 SLICE 5A/5B/6/6.5 METHODS
# =============================================================================


def test_live_http_jsonrpc_all_16_methods_return_200_schema_v1(tmp_path: Path) -> None:
    bridge = AgentBridgeRegistry(config_dir=tmp_path / "apollo_cfg")
    server = MusicGenJSONRPCServer(
        config=ServerConfig(verbose=False),
        host="127.0.0.1",
        port=0,
        agent_bridge=bridge,
    )
    server.start_async()
    assert server.port > 0

    try:
        threads_file = str(tmp_path / "apollo_cfg" / "agent_threads.json")
        method_params: Dict[str, Dict[str, Any]] = {
            "rsi/record_feedback": {
                "schema_version": 1,
                "session_id": "sess-live-1",
                "genre_id": "g_funk",
                "signal_type": "kept",
                "binary_label": 1,
            },
            "rsi/list_proposals": {"schema_version": 1, "genre_id": "g_funk"},
            "rsi/generate_proposals": {"schema_version": 1, "genre_id": "g_funk", "min_signals": 99},
            "rsi/approve_proposal": {"schema_version": 1, "proposal_id": "nonexistent-prop"},
            "rsi/reject_proposal": {"schema_version": 1, "proposal_id": "nonexistent-prop", "reason": "test"},
            "rsi/rollback_pack": {"schema_version": 1, "genre_id": "g_funk"},
            "rsi/model_status": {"schema_version": 1},
            "rsi/promote_checkpoint": {"schema_version": 1, "version": "1.0.1", "gguf_path": ""},
            "rsi/rollback_checkpoint": {"schema_version": 1, "reason": "test_smoke"},
            "rsi/set_distill_opt_in": {
                "schema_version": 1,
                "rsi_frontier_distill_opt_in": False,
                "rsi_distill_provider_allowlist": {"claude_acp": False},
            },
            "rsi/export_distill_bundle": {
                "schema_version": 1,
                "output_dir": str(tmp_path / "distill_bundle"),
            },
            "genre/compose_mix": {
                "schema_version": 1,
                "base_genre": "ethio_jazz",
                "slots": {"rhythm": "trap", "bass": "g_funk"},
                "display_name": "Ethio Trap Funk",
            },
            "genre/list_packs": {"schema_version": 1},
            "vocal/orchestrate_overdub": {
                "schema_version": 1,
                "genre_id": "rnb",
                "bpm": 96.0,
                "total_bars": 16,
                "vocal_pocket": True,
            },
            "threads/save": {
                "schema_version": 1,
                "storage_path": threads_file,
                "active_thread_id": "t-live-1",
                "threads": [
                    {
                        "thread_id": "t-live-1",
                        "title": "Live HTTP Test Thread",
                        "messages": [{"role": "user", "text": "Make a 3 min amapiano track"}],
                    }
                ],
            },
            "threads/load": {
                "schema_version": 1,
                "storage_path": threads_file,
            },
        }

        responses: Dict[str, Dict[str, Any]] = {}
        for idx, method in enumerate(ALL_16_SLICE65_METHODS, start=1):
            http_status, body = _post_jsonrpc(server.port, method, method_params[method], req_id=idx)
            assert http_status == 200, f"{method} returned HTTP {http_status}"
            assert "error" not in body, f"{method} returned JSON-RPC error: {body.get('error')}"
            assert body.get("jsonrpc") == "2.0"
            assert body.get("id") == idx
            result = body.get("result")
            assert isinstance(result, dict), f"{method} result not dict: {result}"
            assert result.get("schema_version") == SCHEMA_VERSION, f"{method} missing schema_version=1: {result}"
            responses[method] = result

        # Verify key functional round-trips over live HTTP
        assert responses["rsi/record_feedback"]["status"] == "ok"
        assert responses["rsi/list_proposals"]["status"] == "ok"
        assert responses["rsi/model_status"]["status"] == "ok"
        assert responses["rsi/set_distill_opt_in"]["status"] == "ok"
        assert responses["rsi/set_distill_opt_in"]["rsi_frontier_distill_opt_in"] is False

        assert responses["genre/compose_mix"]["status"] == "ok"
        assert responses["genre/compose_mix"]["base_genre"] == "ethio_jazz"
        assert responses["genre/compose_mix"]["slots"]["rhythm"] == "trap"

        assert responses["vocal/orchestrate_overdub"]["status"] == "ok"
        assert responses["vocal/orchestrate_overdub"]["mode"] == "vocal_ready"
        assert len(responses["vocal/orchestrate_overdub"]["specialists"]) == 4

        assert responses["threads/save"]["saved"] is True
        assert responses["threads/load"]["exists"] is True
        assert responses["threads/load"]["active_thread_id"] == "t-live-1"
        assert responses["threads/load"]["thread_count"] == 1

        packs_res = responses["genre/list_packs"]
        assert packs_res["status"] == "ok"
        assert packs_res["source"] == "genre_pack_v1"
        assert packs_res["count"] >= 29
        pack_ids = {p["id"] for p in packs_res["packs"]}
        for required_id in REQUIRED_29_SUBSET:
            assert required_id in pack_ids, f"Missing required GenrePack v1 id: {required_id}"
        sample_pack = next(p for p in packs_res["packs"] if p["id"] == "tezeta_6_8")
        for key in (
            "id",
            "display_name",
            "family",
            "bpm_range",
            "default_bpm",
            "swing",
            "hihat_density",
            "meter",
            "aliases",
            "source",
        ):
            assert key in sample_pack, f"Pack missing required field: {key}"
        assert sample_pack["meter"] == [6, 8]
    finally:
        server.stop()


# =============================================================================
# 2. JSON-RPC DURATION UNCLAMP (256 BARS) & ADDITIVE REQUEST FIELDS
# =============================================================================


def test_jsonrpc_build_generation_request_unclamped_256_and_additive_fields() -> None:
    server = MusicGenJSONRPCServer(config=ServerConfig(verbose=False), host="127.0.0.1", port=0)

    # Unclamped >64 bars up to 256
    req_256 = server._build_generation_request(
        {
            "prompt": "epic progressive house journey",
            "duration_bars": 256,
            "explicit_duration": True,
            "vocal_pocket": True,
            "genre_mix": {
                "base_genre": "house",
                "slots": {"bass": "amapiano"},
            },
        }
    )
    assert req_256.duration_bars == 256
    assert req_256.explicit_duration is True
    assert req_256.vocal_pocket is True
    assert req_256.genre_mix == {"base_genre": "house", "slots": {"bass": "amapiano"}}
    assert req_256.options["vocal_pocket"] is True
    assert req_256.options["genre_mix"]["base_genre"] == "house"

    # Untouched default 8 bars MUST NOT clobber prompt duration or duration_seconds
    req_prompt_3min = server._build_generation_request(
        {
            "prompt": "3 minutes dark trap at 120 BPM",
        }
    )
    assert req_prompt_3min.duration_bars == 8
    assert req_prompt_3min.explicit_duration is False
    assert resolve_effective_duration_bars(req_prompt_3min) == 92

    req_sec = server._build_generation_request(
        {
            "prompt": "smooth neo soul groove at 120 BPM",
            "duration_bars": 8,
            "duration_seconds": 180.0,
        }
    )
    assert req_sec.duration_seconds == pytest.approx(180.0)
    assert resolve_effective_duration_bars(req_sec) == 92


# =============================================================================
# 3. OSC /generate ADDITIVE FIELDS & /complete VERIFIER + AUDIO AUDIT PAYLOAD
# =============================================================================


class _CapturingWorker:
    def __init__(self) -> None:
        self.submitted: List[GenerationRequest] = []

    def is_busy(self) -> bool:
        return False

    def submit(self, request: GenerationRequest) -> str:
        self.submitted.append(request)
        return f"task-{len(self.submitted)}"

    def shutdown(self, wait: bool = True, timeout: float = 10.0) -> None:
        return None


class _CapturingOSCClient:
    def __init__(self) -> None:
        self.messages: List[Tuple[str, Tuple[Any, ...]]] = []

    def send_message(self, address: str, args: Tuple[Any, ...]) -> None:
        self.messages.append((address, args))


def test_osc_generate_unpacks_additive_fields_and_preserves_prompt_duration() -> None:
    worker = _CapturingWorker()
    client = _CapturingOSCClient()
    server = MusicGenOSCServer(config=ServerConfig(verbose=False), worker=worker)  # type: ignore[arg-type]
    server._client = client  # type: ignore[assignment]

    # Case A: Top-level additive fields with bars=128 (must NOT clamp at 64)
    mix_recipe = {
        "schema_version": "genre_mix_v1",
        "base_genre": "ethio_jazz",
        "slots": {"rhythm": "trap", "bass": "g_funk"},
        "display_name": "Ethio Trap Funk",
    }
    server._handle_generate(
        OSCAddresses.GENERATE,
        json.dumps(
            {
                "schema_version": SCHEMA_VERSION,
                "request_id": "req-osc-1",
                "prompt": "ethio jazz trap fusion groove",
                "bars": 128,
                "duration_seconds": 180.0,
                "explicit_duration": True,
                "vocal_pocket": True,
                "genre_mix": json.dumps(mix_recipe),
            }
        ),
    )
    assert len(worker.submitted) == 1
    req1 = worker.submitted[0]
    assert req1.duration_bars == 128
    assert req1.duration_seconds == pytest.approx(180.0)
    assert req1.explicit_duration is True
    assert req1.vocal_pocket is True
    assert req1.genre_mix == mix_recipe
    assert req1.options["duration_seconds"] == pytest.approx(180.0)
    assert req1.options["explicit_duration"] is True
    assert req1.options["vocal_pocket"] is True
    assert req1.options["genre_mix"] == mix_recipe

    # Case B: Default JUCE bars=8 with prompt stating "3 minute ethio jazz in 6/8 at 104 BPM"
    # MUST NOT clobber prompt duration!
    server._handle_generate(
        OSCAddresses.GENERATE,
        json.dumps(
            {
                "schema_version": SCHEMA_VERSION,
                "request_id": "req-osc-2",
                "prompt": "3 minute ethio jazz in 6/8 at 104 BPM",
                "bars": 8,
                "options": {
                    "vocal_pocket": {"enabled": True, "lead_velocity_scale": 0.52},
                    "genre_mix": mix_recipe,
                },
            }
        ),
    )
    assert len(worker.submitted) == 2
    req2 = worker.submitted[1]
    assert req2.explicit_duration is False
    assert req2.vocal_pocket is True
    assert req2.genre_mix == mix_recipe
    kwargs2 = build_run_generation_kwargs(req2, output_dir="output", progress_callback=lambda *_: None)
    assert kwargs2["duration_bars"] == 104


def test_osc_complete_includes_verifier_diagnostic_and_audio_audit_preserving_legacy_fields() -> None:
    client = _CapturingOSCClient()
    server = MusicGenOSCServer(config=ServerConfig(verbose=False))
    server._client = client  # type: ignore[assignment]

    verifier_diag = {
        "schema_version": "apollo_diag_v1",
        "genre_id": "amapiano",
        "genre_pack_resolved": True,
        "hard_gate_passed": True,
        "composite_reward": 0.91,
        "hard_gates": {"meter_ok": True},
        "faults": [],
        "repair_hints": [],
    }
    audio_audit = {
        "passed": True,
        "target_genre": "amapiano",
        "genre_match_score": 0.88,
        "issue_count": 0,
        "correction_count": 0,
        "genre_pack_id": "amapiano",
        "mix_audit_passed": True,
        "mix_audit_score": 0.90,
    }
    result = GenerationResult(
        task_id="task-99",
        request_id="req-99",
        success=True,
        midi_path="output/amapiano.mid",
        audio_path="output/amapiano.wav",
        stems_path="output/stems",
        mpc_path="",
        metadata={
            "bpm": 114,
            "key": "C minor",
            "genre": "amapiano",
            "sections": [],
            "verifier_diagnostic": verifier_diag,
            "audio_audit": audio_audit,
        },
        duration=2.4,
        samples_generated=4,
    )

    server._on_generation_complete(result)

    complete_msgs = [args for addr, args in client.messages if addr == OSCAddresses.COMPLETE]
    assert len(complete_msgs) == 1
    payload = json.loads(complete_msgs[0][0])

    # All existing /complete fields remain 100% intact
    assert payload["schema_version"] == SCHEMA_VERSION
    assert payload["task_id"] == "task-99"
    assert payload["request_id"] == "req-99"
    assert payload["success"] is True
    assert payload["midi_path"] == "output/amapiano.mid"
    assert payload["audio_path"] == "output/amapiano.wav"
    assert payload["stems_path"] == "output/stems"
    assert payload["duration"] == pytest.approx(2.4)
    assert payload["samples_generated"] == 4
    assert payload["metadata"]["genre"] == "amapiano"

    # Additive top-level diagnostics surfaced cleanly for JUCE GenerationResult::fromJson
    assert payload["verifier_diagnostic"] == verifier_diag
    assert payload["audio_audit"] == audio_audit
    assert payload["metadata"]["verifier_diagnostic"] == verifier_diag
    assert payload["metadata"]["audio_audit"] == audio_audit


# =============================================================================
# 4. OSC /genres & JSON-RPC genre/list_packs — 29+ PACKS + TEMP DROP-IN YAML
# =============================================================================


def test_osc_genres_and_jsonrpc_list_packs_include_29_plus_temp_dropin_yaml(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    import apollo_colab_kit.genre_packs as gp_mod

    user_dropin_dir = tmp_path / "user_genre_packs"
    user_dropin_dir.mkdir(parents=True, exist_ok=True)
    dropin_id = "tigrigna_club_test"
    (user_dropin_dir / f"{dropin_id}.yaml").write_text(_sample_dropin_yaml(dropin_id), encoding="utf-8")

    monkeypatch.setattr(gp_mod, "USER_GENRE_PACKS_DIR", user_dropin_dir)
    gp_mod.clear_genre_pack_cache()

    # 1. Verify OSC /genres -> /genres_loaded
    client = _CapturingOSCClient()
    osc_srv = MusicGenOSCServer(config=ServerConfig(verbose=False))
    osc_srv._client = client  # type: ignore[assignment]
    osc_srv._handle_genres("/genres", json.dumps({"schema_version": SCHEMA_VERSION, "request_id": "g-req-1"}))

    genre_msgs = [args for addr, args in client.messages if addr == "/genres_loaded"]
    assert len(genre_msgs) == 1
    osc_payload = json.loads(genre_msgs[0][0])

    assert osc_payload["schema_version"] == SCHEMA_VERSION
    assert osc_payload["request_id"] == "g-req-1"
    assert osc_payload["source"] == "genre_pack_v1"
    assert osc_payload["count"] >= 30  # 29 built-in + 1 temp drop-in YAML
    genres_map = osc_payload["genres"]
    assert "auto" in genres_map
    for gid in (*REQUIRED_29_SUBSET, dropin_id):
        assert gid in genres_map, f"OSC /genres_loaded missing {gid}"
        entry = genres_map[gid]
        # Exact GenreSelector::loadFromJSON() schema keys
        assert isinstance(entry["display_name"], str) and entry["display_name"]
        assert isinstance(entry["color"], str) and entry["color"].startswith("#")
        assert isinstance(entry["bpm_range"], list) and len(entry["bpm_range"]) == 2
        assert isinstance(entry["default_bpm"], int)
        assert isinstance(entry["swing"], (int, float))
        assert isinstance(entry["hihat_rolls"], bool)
        assert isinstance(entry["instruments"], list)
        assert isinstance(entry["forbidden"], list)
    assert genres_map[dropin_id]["source"] == "community"
    assert genres_map[dropin_id]["meter"] == [6, 8]

    # 2. Verify live HTTP JSON-RPC genre/list_packs picks up the same 29+ packs & drop-in YAML
    rpc_srv = MusicGenJSONRPCServer(config=ServerConfig(verbose=False), host="127.0.0.1", port=0)
    rpc_srv.start_async()
    try:
        status, body = _post_jsonrpc(rpc_srv.port, "genre/list_packs", {"schema_version": 1}, req_id=42)
        assert status == 200
        assert "error" not in body
        res = body["result"]
        assert res["schema_version"] == SCHEMA_VERSION
        assert res["status"] == "ok"
        assert res["count"] >= 30
        by_id = {p["id"]: p for p in res["packs"]}
        for gid in (*REQUIRED_29_SUBSET, dropin_id):
            assert gid in by_id, f"JSON-RPC genre/list_packs missing {gid}"
        assert by_id[dropin_id]["display_name"] == "Tigrigna Club Test"
        assert by_id[dropin_id]["source"] == "community"
        assert by_id[dropin_id]["meter"] == [6, 8]
        assert "tigrigna_club" in by_id[dropin_id]["aliases"]
    finally:
        rpc_srv.stop()
        gp_mod.clear_genre_pack_cache()


# =============================================================================
# 5. WORKER genre_mix & vocal_pocket EXECUTION
# =============================================================================


def test_worker_genre_mix_and_vocal_pocket_execution(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    mix_recipe = {
        "schema_version": "genre_mix_v1",
        "base_genre": "ethio_jazz",
        "slots": {
            "rhythm": "trap",
            "harmony": "ethio_jazz",
            "bass": "g_funk",
        },
        "display_name": "Ethio Trap Funk",
    }
    req = GenerationRequest(
        prompt="Warm soulful ethio jazz vocal backing",
        request_id="req-mix-vp",
        genre="auto",
        duration_bars=8,
        vocal_pocket=True,
        genre_mix=mix_recipe,
        output_dir=str(tmp_path),
        score_plan=_sample_score_plan(),
    )

    # 1. Direct helper checks
    resolved_mix = resolve_request_genre_mix(req)
    assert resolved_mix is not None
    assert resolved_mix["base_genre"] == "ethio_jazz"
    assert resolved_mix["runtime_spec"] is not None
    assert resolved_mix["runtime_spec"]["rhythm"]["half_time_snare"] is True

    kwargs = build_run_generation_kwargs(req, output_dir=str(tmp_path), progress_callback=lambda *_: None)
    assert kwargs["genre_override"] == "ethio_jazz"
    assert kwargs["bpm_override"] == resolved_mix["default_bpm"]

    mixed_plan = apply_genre_mix_to_score_plan(_sample_score_plan(), resolved_mix)
    carved_plan, vp_meta = apply_vocal_pocket_carving(
        req,
        score_plan=mixed_plan,
        genre_id="ethio_jazz",
        bpm=104.0,
        time_signature=(6, 8),
        total_bars=8,
    )
    assert carved_plan is not None
    assert vp_meta is not None
    assert vp_meta["enabled"] is True
    assert vp_meta["mode"] == "vocal_ready"
    lead_tracks = [t for t in carved_plan["tracks"] if t.get("role") == "lead"]
    assert len(lead_tracks) == 1
    assert lead_tracks[0]["density"] <= 0.45

    # 2. Full GenerationWorker._execute_task wiring check (mocking main.run_generation)
    captured_kwargs: Dict[str, Any] = {}

    def _fake_run_generation(**kw: Any) -> Dict[str, Any]:
        captured_kwargs.update(kw)
        return {
            "midi": str(tmp_path / "out.mid"),
            "audio": "",
            "bpm": kw.get("bpm_override") or 104,
            "key": "A minor",
            "genre": kw.get("genre_override") or "ethio_jazz",
            "sections": [],
            "samples": [],
        }

    import main as main_mod

    monkeypatch.setattr(main_mod, "run_generation", _fake_run_generation)

    worker = GenerationWorker(max_workers=1)
    try:
        task = Task(id="t-mix-vp", request=req, request_id=req.request_id)
        result = worker._execute_task(task)
        assert result.success is True
        assert captured_kwargs["genre_override"] == "ethio_jazz"
        assert isinstance(captured_kwargs["score_plan"], dict)
        lead_after = [t for t in captured_kwargs["score_plan"]["tracks"] if t.get("role") == "lead"]
        assert lead_after[0]["density"] <= 0.45
        assert result.metadata["genre_mix"]["base_genre"] == "ethio_jazz"
        assert result.metadata["vocal_pocket"]["enabled"] is True
        assert result.metadata["vocal_pocket"]["mode"] == "vocal_ready"
    finally:
        worker.shutdown(wait=False)
