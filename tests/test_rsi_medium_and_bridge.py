"""
Slice 5A Pillar B Tests:
1. Locked /grill-me RSI settings defaults, persistence & legacy tool migration
2. RSI daily USD & token budget cap enforcement (usage.py)
3. Frontier 3-tool ScorePlan bridge (author_score_plan, verify_score_plan_and_midi, regenerate_section)
4. Local zero-PII ProducerFeedbackV1 capture & query/aggregation (memory.py)
5. Human-gated GEPA Reflective GenrePack Evolution Engine (gepa_evolver.py)
6. AgentBridgeRegistry Tier-1 GenrePack injection, tool dispatch & 6 additive rsi/* JSON-RPC methods
"""

from __future__ import annotations

import io
import json
from pathlib import Path
from typing import Any, Dict, List

import mido
import yaml

from multimodal_gen.agent_bridge import AgentBridgeRegistry
from multimodal_gen.agent_runtime.byok_http import ByokHttpAdapter
from multimodal_gen.agent_runtime.contracts import AgencyMode
from multimodal_gen.agent_runtime.daw_tools import (
    DAW_TOOL_SPECS,
    SERVER_SCORE_PLAN_TOOLS,
    execute_author_score_plan,
    execute_regenerate_section,
    execute_server_tool,
    execute_verify_score_plan_and_midi,
    validate_daw_actions,
)
from multimodal_gen.agent_runtime.gepa_evolver import GepaGenrePackEvolver
from multimodal_gen.agent_runtime.memory import AgentMemoryStore, ProducerFeedbackStore
from multimodal_gen.agent_runtime.secrets import InMemorySecretStore
from multimodal_gen.agent_runtime.settings import (
    AgentSettingsStore,
    AgentUserSettings,
    ProviderInstanceConfig,
    RsiSettingsConfig,
)
from multimodal_gen.agent_runtime.usage import (
    AgentUsageTracker,
    can_spend_rsi_repair,
    record_rsi_repair_usage,
)


# =============================================================================
# 1. RSI Settings & Usage Budget Caps
# =============================================================================


def test_rsi_settings_locked_defaults_roundtrip_and_tool_migration(tmp_path: Path):
    settings_path = tmp_path / "agent_settings.json"
    store = AgentSettingsStore(storage_path=settings_path)
    s = store.get()

    # Verify locked /grill-me defaults via both nested `rsi` and direct properties
    assert s.rsi.rsi_fast_local_best_of_n == 2
    assert s.rsi.rsi_fast_local_max_repairs == 1
    assert s.rsi.rsi_fast_frontier_max_repairs == 1
    assert s.rsi.rsi_fast_frontier_hard_gate_only is True
    assert s.rsi.rsi_daily_usd_cap == 2.0
    assert s.rsi.rsi_daily_token_cap == 250_000
    assert s.rsi.rsi_medium_feedback_enabled is True
    assert s.rsi.rsi_frontier_distill_opt_in is False
    assert s.rsi.rsi_distill_provider_allowlist == {}

    assert s.rsi_fast_local_best_of_n == 2
    assert s.rsi_frontier_distill_opt_in is False

    # Update via nested dict and top-level keys, verify persistence
    updated = store.update({
        "rsi": {
            "rsi_daily_usd_cap": 3.5,
            "rsi_distill_provider_allowlist": {"gemini_api": True, "anthropic_api": False},
        },
        "rsi_fast_local_best_of_n": 3,
    })
    assert updated.rsi.rsi_daily_usd_cap == 3.5
    assert updated.rsi.rsi_fast_local_best_of_n == 3
    assert updated.rsi.rsi_distill_provider_allowlist == {"gemini_api": True, "anthropic_api": False}
    assert updated.rsi.rsi_frontier_distill_opt_in is False  # remains OFF unless explicitly opted in

    reloaded = AgentSettingsStore(storage_path=settings_path).get()
    assert reloaded.rsi.rsi_daily_usd_cap == 3.5
    assert reloaded.rsi.rsi_fast_local_best_of_n == 3
    assert reloaded.rsi.rsi_distill_provider_allowlist["gemini_api"] is True

    # Legacy settings auto-migrate the 3 Slice 5A tools
    legacy_path = tmp_path / "legacy_settings.json"
    legacy_path.write_text(
        json.dumps({
            "schema_version": 1,
            "tools": [
                {
                    "tool_id": "prompt_parser",
                    "name": "Parser",
                    "description": "Legacy",
                    "enabled": True,
                    "permission_policy": "allow",
                    "category": "analysis",
                    "builtin": True,
                }
            ],
        }),
        encoding="utf-8",
    )
    migrated = AgentSettingsStore(storage_path=legacy_path).get()
    tool_ids = {t.tool_id for t in migrated.tools}
    assert {"author_score_plan", "verify_score_plan_and_midi", "regenerate_section"}.issubset(tool_ids)

    # Confirm direct from_dict with top-level rsi_* keys works
    direct = AgentUserSettings.from_dict({"rsi_daily_token_cap": 100_000, "rsi_frontier_distill_opt_in": True})
    assert direct.rsi_daily_token_cap == 100_000
    assert direct.rsi_frontier_distill_opt_in is True


def test_rsi_usage_daily_usd_and_token_caps_and_zero_pii(tmp_path: Path):
    usage_path = tmp_path / "agent_usage.json"
    tracker = AgentUsageTracker(storage_path=usage_path)
    cfg = RsiSettingsConfig(rsi_daily_usd_cap=1.0, rsi_daily_token_cap=10_000)

    # Local provider with $0 spend is always unmetered
    ok_local, reason_local = can_spend_rsi_repair("apollo_local", 0.0, 50_000, tracker=tracker, rsi_settings=cfg)
    assert ok_local is True
    assert "local" in reason_local

    # Frontier provider within cap
    ok1, reason1 = can_spend_rsi_repair("gemini_api", 0.40, 4_000, tracker=tracker, rsi_settings=cfg)
    assert ok1 is True
    assert reason1 == "within_daily_budget"

    rec = record_rsi_repair_usage("gemini_api", 0.40, 4_000, tracker=tracker)
    assert rec["daily_usd"] == 0.4
    assert rec["daily_tokens"] == 4_000
    assert rec["daily_repairs"] == 1

    # Exceeding USD cap blocks repair
    ok_usd, reason_usd = tracker.can_spend_rsi_repair("anthropic_api", 0.75, 1_000, rsi_settings=cfg)
    assert ok_usd is False
    assert "daily_usd_cap_exceeded" in reason_usd

    # Exceeding token cap blocks repair
    ok_tok, reason_tok = tracker.can_spend_rsi_repair("anthropic_api", 0.10, 7_000, rsi_settings=cfg)
    assert ok_tok is False
    assert "daily_token_cap_exceeded" in reason_tok

    # Persistence reload retains exact numeric counters without any PII
    reloaded = AgentUsageTracker(storage_path=usage_path)
    daily = reloaded.get_rsi_daily_usage()
    assert daily["usd"] == 0.4
    assert daily["tokens"] == 4_000
    assert daily["repairs"] == 1
    assert daily["providers"]["gemini_api"]["repairs"] == 1


# =============================================================================
# 2. Frontier 3-Tool ScorePlan Bridge (daw_tools.py)
# =============================================================================


def test_three_additive_score_plan_tools_author_verify_and_regenerate(tmp_path: Path):
    assert SERVER_SCORE_PLAN_TOOLS == {"author_score_plan", "verify_score_plan_and_midi", "regenerate_section"}
    assert DAW_TOOL_SPECS["author_score_plan"].policy == "auto"
    assert DAW_TOOL_SPECS["verify_score_plan_and_midi"].policy == "auto"
    assert DAW_TOOL_SPECS["regenerate_section"].policy == "one_click"

    # 1. author_score_plan conditioned on Tier-1 GenrePack brief (tezeta_6_8 6/8 Ethio-Jazz)
    authored = execute_author_score_plan({
        "prompt": "Warm soulful tezeta 6/8 ethio jazz piece with kebero, upright bass, organ and saxophone",
        "genre": "tezeta_6_8",
        "duration_bars": 16,
    })
    assert authored["status"] == "ok"
    assert authored["genre_id"] == "tezeta_6_8"
    assert authored["genre_pack_resolved"] is True
    assert "[GENRE: tezeta_6_8" in authored["tier1_brief"]
    plan = authored["score_plan"]
    assert plan["schema_version"] == "score_plan_v1"
    assert plan["time_signature"] == [6, 8]
    assert plan["mode"] == "minor"  # score_plan_mode_fallback for tizita_minor
    assert plan["duration_bars"] == 16
    assert sum(s["bars"] for s in plan["sections"]) == 16

    # 2. verify_score_plan_and_midi passes hard gates on authored plan
    verified = execute_verify_score_plan_and_midi({"score_plan": plan, "genre": "tezeta_6_8"})
    assert verified["status"] == "ok"
    assert verified["hard_gate_passed"] is True
    assert verified["composite_reward"] >= 0.70
    diag = verified["verifier_diagnostic"]
    assert diag["schema_version"] == "apollo_diag_v1"
    assert diag["genre_id"] == "tezeta_6_8"
    assert diag["hard_gate_passed"] is True

    # Verify catches degenerate / forbidden-instrument plan with faults
    bad_plan = {
        "schema_version": "score_plan_v1",
        "prompt": "broken tezeta",
        "bpm": 104,
        "key": "A",
        "mode": "minor",
        "genre": "tezeta_6_8",
        "duration_bars": 4,
        "sections": [{"name": "only", "type": "verse", "bars": 4}],
        "tracks": [{"role": "bass", "instrument": "808_distorted"}],
    }
    bad_ver = execute_verify_score_plan_and_midi({"score_plan": bad_plan, "genre": "tezeta_6_8"})
    assert bad_ver["status"] == "ok"
    assert bad_ver["hard_gate_passed"] is False
    assert bad_ver["composite_reward"] <= 0.25
    assert len(bad_ver["verifier_diagnostic"]["faults"]) >= 1

    # 3. regenerate_section delegates cleanly to section_regenerator callback
    dummy_mid = tmp_path / "song.mid"
    mf = mido.MidiFile(ticks_per_beat=480)
    tr = mido.MidiTrack()
    tr.append(mido.Message("note_on", note=60, velocity=90, time=0))
    tr.append(mido.Message("note_off", note=60, velocity=0, time=480))
    mf.tracks.append(tr)
    mf.save(str(dummy_mid))

    captured: Dict[str, Any] = {}

    def _mock_regen(**kwargs: Any) -> Dict[str, Any]:
        captured.update(kwargs)
        return {"midi": str(tmp_path / "song_regen.mid"), "regeneration": {"start_bar": kwargs["start_bar"], "end_bar": kwargs["end_bar"]}}

    regen_res = execute_regenerate_section(
        {
            "source_midi_path": str(dummy_mid),
            "start_bar": 4,
            "end_bar": 8,
            "output_dir": str(tmp_path),
            "target_tracks": ["drums", "bass"],
            "genre": "tezeta_6_8",
            "render_audio": False,
        },
        regenerator_fn=_mock_regen,
    )
    assert regen_res["status"] == "ok"
    assert regen_res["policy"] == "one_click"
    assert captured["start_bar"] == 4
    assert captured["end_bar"] == 8
    assert captured["target_tracks"] == ["drums", "bass"]

    # Permission policy enforcement via execute_server_tool & validate_daw_actions
    store = AgentSettingsStore(storage_path=tmp_path / "settings.json")
    store.update({"update_tool": {"tool_id": "regenerate_section", "permission_policy": "deny"}})
    denied = execute_server_tool(
        "regenerate_section",
        {"source_midi_path": str(dummy_mid), "start_bar": 0, "end_bar": 4},
        settings_store=store,
        agency_mode=AgencyMode.ONE_CLICK,
        regenerator_fn=_mock_regen,
    )
    assert denied["status"] == "denied"

    valid_acts, _ = validate_daw_actions(
        [
            {"tool_name": "author_score_plan", "params": {"prompt": "amapiano groove", "genre": "amapiano"}},
            {"tool_name": "regenerate_section", "params": {"start_bar": 0, "end_bar": 4}},
        ],
        settings_store=store,
        agency_mode=AgencyMode.ONE_CLICK,
    )
    assert len(valid_acts) == 1
    assert valid_acts[0]["tool_name"] == "author_score_plan"


# =============================================================================
# 3. Local Zero-PII ProducerFeedbackV1 Capture (memory.py)
# =============================================================================


def test_producer_feedback_store_signals_dpo_edit_deltas_and_zero_pii(tmp_path: Path):
    fb_path = tmp_path / "rsi" / "feedback.jsonl"
    store = ProducerFeedbackStore(feedback_path=fb_path)

    # 1. Kept (>60s) -> +1
    r1 = store.record_producer_feedback({
        "session_id": "sess_alpha",
        "genre_id": "tezeta_6_8",
        "signal_type": "kept",
        "dwell_seconds": 95.0,
        "plan_hash": "abc12345",
        "verifier_reward": 0.88,
        "provider_tag": "apollo_local",
    })
    assert r1["binary_label"] == 1
    assert r1["schema_version"] == "apollo_feedback_v1"

    # 2. Undone (<30s) -> -1 with PII-bearing note scrubbed
    r2 = store.record_producer_feedback({
        "session_id": "sess_alpha",
        "genre_id": "tezeta_6_8",
        "signal_type": "undone",
        "dwell_seconds": 12.5,
        "plan_hash": "def67890",
        "edit_deltas": [
            {
                "target_role": "bass",
                "octave_shift": -1,
                "density_ratio": 0.75,
                "swing_delta": 0.05,
                "instrument_from": "synth_bass",
                "instrument_to": "upright_bass",
                "bar_range": [1, 8],
                "notes": "See C:\\Users\\SecretUser\\project.mmg and user@example.com https://private.local/a",
            }
        ],
    })
    assert r2["binary_label"] == -1
    raw_disk = fb_path.read_text(encoding="utf-8")
    assert "SecretUser" not in raw_disk
    assert "user@example.com" not in raw_disk
    assert "https://private.local" not in raw_disk
    assert "[redacted_path]" in raw_disk
    assert "[redacted_email]" in raw_disk
    assert "[redacted_url]" in raw_disk

    # 3. Multi-take DPO pair
    r3 = store.record_producer_feedback({
        "session_id": "sess_beta",
        "genre_id": "tezeta_6_8",
        "signal_type": "take_selected",
        "chosen_plan_hash": "take_win_01",
        "rejected_plan_hash": "take_lose_02",
        "verifier_reward": 0.91,
    })
    assert r3["chosen_plan_hash"] == "take_win_01"
    assert r3["rejected_plan_hash"] == "take_lose_02"

    # 4. Reference /analyze fingerprint (numeric only, zero path)
    r4 = store.record_producer_feedback({
        "session_id": "sess_beta",
        "genre_id": "tezeta_6_8",
        "signal_type": "reference_analysis",
        "reference_fingerprint": {"bpm": 106, "key": "A", "mode": "minor", "warmth": 0.78, "swing_delta": 0.04},
    })
    assert r4["signal_type"] == "reference_analysis"
    assert r4["edit_deltas"][0]["target_role"] == "reference"

    # Query & Aggregation
    by_sess = store.query(genre_id="tezeta_6_8", session_id="sess_beta")
    assert len(by_sess) == 2

    agg = store.aggregate(genre_id="tezeta_6_8")
    assert agg["total_signals"] == 4
    assert agg["distinct_sessions"] == 2
    assert agg["dpo_pair_count"] == 1
    assert agg["reference_count"] == 1
    assert agg["eligible_for_gepa"] is False  # needs >= 5 signals across >= 2 sessions

    # AgentMemoryStore wrapper uses the same feedback_store cleanly
    mem = AgentMemoryStore(storage_path=tmp_path / "agent_memory.json")
    mem.record_producer_feedback({
        "session_id": "sess_m1",
        "genre_id": "amapiano",
        "signal_type": "exported",
    })
    assert len(mem.query_producer_feedback(genre_id="amapiano")) == 1


# =============================================================================
# 4. Human-Gated GEPA Reflective GenrePack Evolution Engine (gepa_evolver.py)
# =============================================================================


def _seed_corroborating_signals(fb_store: ProducerFeedbackStore, genre_id: str = "tezeta_6_8") -> None:
    signals = [
        ("sess_1", "kept", 80.0, [{"target_role": "bass", "density_ratio": 0.80, "swing_delta": 0.04}]),
        ("sess_1", "manual_edit", None, [{"target_role": "bass", "density_ratio": 0.78, "swing_delta": 0.05, "instrument_from": "synth_bass", "instrument_to": "upright_bass"}]),
        ("sess_2", "kept", 110.0, [{"target_role": "drums", "swing_delta": 0.04}]),
        ("sess_2", "manual_edit", None, [{"target_role": "bass", "density_ratio": 0.82, "instrument_from": "synth_bass", "instrument_to": "upright_bass"}]),
        ("sess_2", "exported", 150.0, [{"target_role": "drums", "swing_delta": 0.05}]),
    ]
    for idx, (sid, stype, dwell, deltas) in enumerate(signals):
        fb_store.record_producer_feedback({
            "session_id": sid,
            "genre_id": genre_id,
            "signal_type": stype,
            "dwell_seconds": dwell,
            "plan_hash": f"plan_{idx}",
            "verifier_reward": 0.82,
            "edit_deltas": deltas,
        })


def test_gepa_evolver_threshold_human_gate_approve_reject_and_rollback(tmp_path: Path):
    fb_store = ProducerFeedbackStore(feedback_path=tmp_path / "rsi" / "feedback.jsonl")
    proposals_dir = tmp_path / "rsi" / "proposals"
    packs_dir = tmp_path / "genre_packs"
    history_dir = tmp_path / "rsi" / "pack_history"

    evolver = GepaGenrePackEvolver(
        feedback_store=fb_store,
        proposals_dir=proposals_dir,
        genre_packs_dir=packs_dir,
        history_dir=history_dir,
        min_signals=5,
        min_sessions=2,
    )

    # Below threshold: 5 signals in ONLY 1 session -> must NOT trigger
    for i in range(5):
        fb_store.record_producer_feedback({
            "session_id": "only_one_session",
            "genre_id": "amapiano",
            "signal_type": "kept",
            "dwell_seconds": 75.0,
        })
    assert evolver.generate_proposals(genre_id="amapiano") == []

    # Meet threshold: 5 signals across 2 distinct sessions for tezeta_6_8
    _seed_corroborating_signals(fb_store, "tezeta_6_8")
    diag_traces = [
        {
            "genre_id": "tezeta_6_8",
            "raw_metrics": {"SYNC": 0.50, "PCE": 2.3},
            "faults": [{"gate_id": "bass_density", "message": "Bass slightly dense in verse"}],
        }
    ]
    cards = evolver.generate_proposals(genre_id="tezeta_6_8", diagnostics=diag_traces)
    assert len(cards) == 1
    card = cards[0]
    assert card["genre_id"] == "tezeta_6_8"
    assert card["status"] == "pending"
    assert card["requires_human_approval"] is True
    assert card["signal_count"] == 5
    assert card["session_count"] == 2
    assert len(card["diff_lines"]) >= 1
    assert card["pareto_scores"]["pareto_dominates"] is True
    assert card["pareto_scores"]["zero_regression"] is True

    # Inspectable JSON persisted on disk
    prop_file = proposals_dir / f"{card['proposal_id']}.json"
    assert prop_file.exists()

    # CRITICAL HUMAN GATE CHECK: zero files written to genre_packs_dir before approval!
    assert not packs_dir.exists() or list(packs_dir.glob("*.yaml")) == []

    # Test Reject path on a second generated proposal
    cards_2 = evolver.generate_proposals(genre_id="tezeta_6_8")
    assert len(cards_2) == 1
    rej_id = cards_2[0]["proposal_id"]
    rej_res = evolver.reject_proposal(rej_id, reason="Not needed yet")
    assert rej_res["rejected"] is True
    assert not packs_dir.exists() or list(packs_dir.glob("*.yaml")) == []

    # Approve first proposal -> promotes immutable semver drop-in YAML + backup history
    app_res = evolver.approve_proposal(card["proposal_id"])
    assert app_res["approved"] is True
    assert app_res["promoted_version"] == card["proposed_version"]
    active_yaml = Path(app_res["pack_path"])
    backup_yaml = Path(app_res["backup_path"])
    assert active_yaml.exists()
    assert backup_yaml.exists()

    promoted_doc = yaml.safe_load(active_yaml.read_text(encoding="utf-8"))
    assert promoted_doc["version"] == card["proposed_version"]
    assert promoted_doc["provenance"]["status"] == "promoted"

    # Rollback cleanly restores prior version
    rb_res = evolver.rollback_genre_pack("tezeta_6_8")
    assert rb_res["rolled_back"] is True
    assert rb_res["restored_version"] == card["base_version"]
    restored_doc = yaml.safe_load(active_yaml.read_text(encoding="utf-8"))
    assert restored_doc["version"] == card["base_version"]


# =============================================================================
# 5. AgentBridgeRegistry Frontier Tier-1 Injection, Tool Dispatch & 6 JSON-RPC Methods
# =============================================================================


class _FakeSseResponse:
    def __init__(self, lines: List[str]) -> None:
        self._stream = io.BytesIO("".join(lines).encode("utf-8"))

    def __iter__(self):
        return iter(self._stream)

    def read(self, n: int = -1) -> bytes:
        return self._stream.read(n)

    def close(self) -> None:
        self._stream.close()

    def __enter__(self) -> "_FakeSseResponse":
        return self

    def __exit__(self, *args: Any) -> bool:
        self.close()
        return False


def test_agent_bridge_tier1_brief_injection_and_auto_tool_dispatch(tmp_path: Path):
    secrets = InMemorySecretStore()
    secrets.set_secret("openai_api", "sk-test-12345")
    bridge = AgentBridgeRegistry(config_dir=tmp_path, secret_store=secrets)

    captured_requests: List[Dict[str, Any]] = []

    def _fake_urlopen(req: Any, timeout: float = 15.0) -> _FakeSseResponse:
        body = json.loads(req.data.decode("utf-8"))
        captured_requests.append(body)
        # Frontier model returns a song reply + fenced daw_actions invoking author_score_plan & verify_score_plan_and_midi
        plan_payload = execute_author_score_plan({
            "prompt": "Make an authentic amapiano groove at 114 BPM",
            "genre": "amapiano",
            "duration_bars": 16,
        })["score_plan"]
        daw_block = json.dumps([
            {"tool_name": "author_score_plan", "params": {"score_plan": plan_payload, "genre": "amapiano"}},
            {"tool_name": "verify_score_plan_and_midi", "params": {"score_plan": plan_payload, "genre": "amapiano"}},
        ])
        reply_text = (
            "Here is a lush Amapiano arrangement with log drum and Rhodes.\n"
            "PROMPT: Lush amapiano track at 114 BPM with log drum, shaker, and Rhodes 9th chords\n"
            f"```daw_actions\n{daw_block}\n```"
        )
        sse = [
            f"data: {json.dumps({'choices': [{'delta': {'content': reply_text}}], 'model': 'gpt-4.1-mini'})}\n\n",
            f"data: {json.dumps({'choices': [], 'usage': {'prompt_tokens': 120, 'completion_tokens': 80, 'total_tokens': 200}})}\n\n",
            "data: [DONE]\n\n",
        ]
        return _FakeSseResponse(sse)

    byok = ByokHttpAdapter(
        ProviderInstanceConfig(
            provider_id="openai_api",
            display_name="OpenAI (BYOK)",
            driver_kind="byok_http",
            provider_preset="openai_api",
            base_url="https://api.openai.com/v1",
            model_id="gpt-4.1-mini",
            requires_api_key=True,
        ),
        secret_store=secrets,
        urlopen_fn=_fake_urlopen,
        settings_store=bridge.settings_store,
    )
    bridge.register(byok)

    turn_res = bridge.handle_turn({
        "request_id": "req_tier1_1",
        "provider_id": "openai_api",
        "message": "Compose a soulful amapiano beat at 114 BPM with log drum and Rhodes",
        "genre": "amapiano",
        "agency_mode": "one_click",
        "stream": False,
    })

    # Verify Tier-1 GenrePack brief was injected into the Frontier system prompt
    assert len(captured_requests) == 1
    sys_msg = captured_requests[0]["messages"][0]["content"]
    assert "[Active GenrePack Tier-1 Brief]" in sys_msg
    assert "[GENRE: amapiano" in sys_msg
    assert "VERIFIER SOFT BANDS:" in sys_msg

    # Verify policy="auto" tools were auto-dispatched server-side and exposed on response
    assert "score_plan" in turn_res
    assert turn_res["score_plan"]["genre"] == "amapiano"
    assert "verifier_diagnostic" in turn_res
    assert turn_res["verifier_diagnostic"]["hard_gate_passed"] is True
    assert turn_res["verifier_diagnostic"]["schema_version"] == "apollo_diag_v1"
    assert len(turn_res.get("server_tool_results") or []) == 2


def test_agent_bridge_all_six_rsi_jsonrpc_methods_end_to_end(tmp_path: Path):
    bridge = AgentBridgeRegistry(config_dir=tmp_path)

    # 1. rsi/record_feedback (5 corroborating signals across 2 sessions)
    for idx, sid in enumerate(["s1", "s1", "s2", "s2", "s2"]):
        res = bridge.handle_jsonrpc(
            "rsi/record_feedback",
            {
                "schema_version": 1,
                "session_id": sid,
                "genre_id": "tezeta_6_8",
                "signal_type": "kept" if idx % 2 == 0 else "manual_edit",
                "dwell_seconds": 90.0 if idx % 2 == 0 else None,
                "edit_deltas": [{"target_role": "bass", "density_ratio": 0.80, "swing_delta": 0.04}],
            },
        )
        assert res["schema_version"] == 1
        assert res["status"] == "ok"
        assert res["recorded"] is True
    assert res["genre_signal_count"] == 5
    assert res["genre_session_count"] == 2

    # 2. rsi/generate_proposals
    gen = bridge.handle_jsonrpc("rsi/generate_proposals", {"schema_version": 1, "genre_id": "tezeta_6_8"})
    assert gen["schema_version"] == 1
    assert gen["status"] == "ok"
    assert gen["generated_count"] == 1
    prop_id = gen["proposals"][0]["proposal_id"]

    # 3. rsi/list_proposals
    listed = bridge.handle_jsonrpc("rsi/list_proposals", {"schema_version": 1, "genre_id": "tezeta_6_8", "status": "pending"})
    assert listed["schema_version"] == 1
    assert listed["count"] == 1
    assert listed["proposals"][0]["proposal_id"] == prop_id

    # 4. rsi/approve_proposal
    approved = bridge.handle_jsonrpc("rsi/approve_proposal", {"schema_version": 1, "proposal_id": prop_id})
    assert approved["schema_version"] == 1
    assert approved["status"] == "ok"
    assert approved["approved"] is True
    assert Path(approved["pack_path"]).exists()

    # 5. rsi/rollback_pack
    rb = bridge.handle_jsonrpc("rsi/rollback_pack", {"schema_version": 1, "genre_id": "tezeta_6_8"})
    assert rb["schema_version"] == 1
    assert rb["status"] == "ok"
    assert rb["rolled_back"] is True

    # 6. rsi/reject_proposal (generate one more and reject it)
    gen2 = bridge.handle_jsonrpc("rsi/generate_proposals", {"schema_version": 1, "genre_id": "tezeta_6_8"})
    prop2_id = gen2["proposals"][0]["proposal_id"]
    rej = bridge.handle_jsonrpc("rsi/reject_proposal", {"schema_version": 1, "proposal_id": prop2_id, "reason": "Keep current feel"})
    assert rej["schema_version"] == 1
    assert rej["status"] == "ok"
    assert rej["rejected"] is True

    # Respect rsi_medium_feedback_enabled = False
    bridge.update_settings({"rsi_medium_feedback_enabled": False})
    disabled_res = bridge.handle_jsonrpc(
        "rsi/record_feedback",
        {"schema_version": 1, "session_id": "s3", "genre_id": "tezeta_6_8", "signal_type": "kept"},
    )
    assert disabled_res["schema_version"] == 1
    assert disabled_res["status"] == "disabled"
    assert disabled_res["recorded"] is False
