"""
Comprehensive Slice 2 tests for Apollo's DAW Direct Tool Executor:
1. All 15 Tier 1 + Safe Tier 2 actions & frozen wire shape
2. Numeric bounds clamping, NaN rejection, and 16-action cap
3. Destructive & unknown tool rejection (`delete_track`, `delete_audio_clip`, etc.)
4. `Setup -> Tools` registration, legacy `agent_settings.json` auto-migration,
   disable/deny policy enforcement, and `modules.py` `daw.tools_slice2` enablement
5. Compact `format_daw_state_for_prompt` (<600 chars) & `SessionContextSnapshot.daw_state`
6. `extract_and_strip_daw_actions` across fenced & inline variants (zero raw JSON leak)
7. Deterministic offline NLU command parsing (all 13+ studio edit forms & compound requests)
8. Agency-mode `apply_daw_actions` card labels (`ask` / `one_click` / `auto`)
9. End-to-end `AgentBridgeRegistry` turns across Apollo Local (offline + Gemma 4 mock),
   BYOK HTTP mock, and real ACP stdio subprocess mock
"""

from __future__ import annotations

import io
import json
from pathlib import Path
import sys
import textwrap
from typing import Any, Dict, List

import pytest

from multimodal_gen.agent_bridge import AgentBridgeRegistry, ApolloLocalAdapter
from multimodal_gen.agent_runtime import (
    AgencyMode,
    AgentModuleRegistry,
    AgentSettingsStore,
    ByokHttpAdapter,
    DAW_TOOL_SPECS,
    InMemorySecretStore,
    MAX_DAW_ACTIONS_PER_TURN,
    ProviderInstanceConfig,
    SessionContextSnapshot,
    build_daw_action_card,
    build_daw_tools_prompt_instructions,
    extract_and_strip_daw_actions,
    format_daw_state_for_prompt,
    infer_offline_daw_actions,
    validate_daw_actions,
)


SAMPLE_DAW_STATE: Dict[str, Any] = {
    "bpm": 104,
    "key": "C minor",
    "genre": "ethio_jazz",
    "bars": 8,
    "mastering_preset": "Clean",
    "tracks": [
        {
            "index": 0,
            "name": "Rhodes (Keys)",
            "track_type": "midi",
            "volume": 0.8,
            "volume_db": -1.9,
            "pan": 0.0,
            "stereo_width": 1.0,
            "mute": False,
            "solo": False,
            "midi_channel": 0,
            "note_count": 108,
        },
        {
            "index": 1,
            "name": "Upright Bass",
            "track_type": "midi",
            "volume": 0.75,
            "volume_db": -2.5,
            "pan": 0.0,
            "stereo_width": 0.5,
            "mute": False,
            "solo": False,
            "midi_channel": 1,
            "note_count": 64,
        },
        {
            "index": 2,
            "name": "Drums",
            "track_type": "midi",
            "volume": 0.9,
            "volume_db": -0.9,
            "pan": 0.0,
            "stereo_width": 1.0,
            "mute": False,
            "solo": False,
            "midi_channel": 9,
            "note_count": 180,
        },
        {
            "index": 3,
            "name": "Washint Lead",
            "track_type": "midi",
            "volume": 0.85,
            "volume_db": -1.4,
            "pan": 0.15,
            "stereo_width": 1.1,
            "mute": False,
            "solo": False,
            "midi_channel": 2,
            "note_count": 52,
        },
        {
            "index": 4,
            "name": "Warm Pad",
            "track_type": "midi",
            "volume": 0.65,
            "volume_db": -3.7,
            "pan": 0.0,
            "stereo_width": 1.2,
            "mute": False,
            "solo": False,
            "midi_channel": 3,
            "note_count": 24,
        },
    ],
    "fx_buses": [
        {
            "bus": "master",
            "units": [
                {"type": "reverb", "display_name": "Reverb", "enabled": True},
                {"type": "compressor", "display_name": "Compressor", "enabled": True},
            ],
        }
    ],
}


# =============================================================================
# 1. All 15 Tier 1 + Safe Tier 2 Actions & Clamping
# =============================================================================

def test_validate_all_15_supported_daw_tools_and_wire_shape(tmp_path: Path):
    assert len(DAW_TOOL_SPECS) == 24  # 15 Slice 2 DAW tools + Slice 3.5 sandbox_exec + 3 Slice 5A tools + 2 Slice 5B tools + 3 Hybrid Instrument tools
    store = AgentSettingsStore(storage_path=tmp_path / "settings.json")

    raw_actions = [
        {"tool_name": "set_bpm", "params": {"bpm": 108}},
        {"tool_name": "set_key", "params": {"key": "A minor"}},
        {"tool_name": "set_genre", "params": {"genre": "ethio_jazz"}},
        {"tool_name": "set_bars", "params": {"bars": 16}},
        {"tool_name": "set_mastering_preset", "params": {"preset": "Warm"}},
        {"tool_name": "set_track_volume", "params": {"track": "Bass", "delta_db": -2.5}},
        {"tool_name": "set_track_pan", "params": {"track": "Rhodes", "pan": -0.35}},
        {"tool_name": "set_track_stereo_width", "params": {"track": "Pad", "width": 1.4}},
        {"tool_name": "set_track_mute", "params": {"track": 0, "muted": True}},
        {"tool_name": "set_track_solo", "params": {"track": "Drums", "solo": True}},
        {"tool_name": "set_fx_enabled", "params": {"bus": "master", "fx": "reverb", "enabled": False}},
        {"tool_name": "set_fx_param", "params": {"bus": "master", "fx": "reverb", "param": "wet", "value": 0.35}},
        {"tool_name": "transpose_track_notes", "params": {"track": "Lead", "semitones": 2}},
        {"tool_name": "scale_track_velocity", "params": {"track": "Drums", "factor": 0.85}},
        {"tool_name": "quantize_track_notes", "params": {"track": "Rhodes", "grid_beats": 0.25, "strength": 0.8}},
    ]

    valid, activities = validate_daw_actions(raw_actions, store, AgencyMode.ONE_CLICK, None)
    assert len(valid) == 15
    assert len(activities) == 15
    assert all(ev.kind == "daw" and ev.status == "completed" for ev in activities)

    # Verify exact frozen wire fields on every validated action
    for idx, act in enumerate(valid, start=1):
        assert act["action_id"] == f"daw_{idx}"
        assert set(act.keys()) == {"action_id", "tool_name", "category", "target", "summary", "params"}
        assert isinstance(act["summary"], str) and act["summary"]

    by_name = {a["tool_name"]: a for a in valid}
    assert by_name["set_bpm"]["category"] == "transport"
    assert by_name["set_track_volume"]["category"] == "mixer"
    assert by_name["set_track_volume"]["params"] == {"track": "Bass", "delta_db": -2.5}
    assert by_name["set_track_mute"]["params"] == {"track": 0, "muted": True}
    assert by_name["set_fx_enabled"]["category"] == "fx"
    assert by_name["set_fx_param"]["params"] == {"bus": "master", "fx": "reverb", "param": "wet", "value": 0.35}
    assert by_name["transpose_track_notes"]["category"] == "midi"
    assert by_name["quantize_track_notes"]["params"] == {"track": "Rhodes", "grid_beats": 0.25, "strength": 0.8}

    # Verify alternate volume & velocity modes (`volume_db`, `volume`, `delta`)
    alt_valid, _ = validate_daw_actions(
        [
            {"tool_name": "set_track_volume", "params": {"track": "Bass", "volume_db": -6.0}},
            {"tool_name": "set_track_volume", "params": {"track": "Kick", "volume": 0.9}},
            {"tool_name": "scale_track_velocity", "params": {"track": "Drums", "delta": -12}},
        ],
        store,
        AgencyMode.ONE_CLICK,
        None,
    )
    assert alt_valid[0]["params"] == {"track": "Bass", "volume_db": -6.0}
    assert alt_valid[1]["params"] == {"track": "Kick", "volume": 0.9}
    assert alt_valid[2]["params"] == {"track": "Drums", "delta": -12}


def test_validate_clamps_bounds_rejects_nan_and_caps_at_16(tmp_path: Path):
    store = AgentSettingsStore(storage_path=tmp_path / "settings.json")

    clamped, _ = validate_daw_actions(
        [
            {"tool_name": "set_bpm", "params": {"bpm": 999}},
            {"tool_name": "set_bpm", "params": {"bpm": 10}},
            {"tool_name": "set_bars", "params": {"bars": 128}},
            {"tool_name": "set_bars", "params": {"bars": 1}},
            {"tool_name": "set_track_volume", "params": {"track": "Bass", "volume_db": -120}},
            {"tool_name": "set_track_volume", "params": {"track": "Bass", "delta_db": 50}},
            {"tool_name": "set_track_volume", "params": {"track": "Bass", "volume": 5.0}},
            {"tool_name": "set_track_pan", "params": {"track": "Keys", "pan": -3.5}},
            {"tool_name": "set_track_stereo_width", "params": {"track": "Pad", "width": 9.0}},
            {"tool_name": "transpose_track_notes", "params": {"track": "Lead", "semitones": 48}},
            {"tool_name": "scale_track_velocity", "params": {"track": "Drums", "factor": 0.01}},
            {"tool_name": "scale_track_velocity", "params": {"track": "Drums", "delta": 200}},
            {"tool_name": "quantize_track_notes", "params": {"track": "Rhodes", "grid_beats": 0.001, "strength": 5.0}},
            {"tool_name": "set_track_pan", "params": {"track": "Keys", "pan": float("nan")}},
        ],
        store,
        AgencyMode.ONE_CLICK,
        None,
    )
    # NaN action rejected -> 13 valid clamped actions
    assert len(clamped) == 13
    assert clamped[0]["params"]["bpm"] == 240
    assert clamped[1]["params"]["bpm"] == 40
    assert clamped[2]["params"]["bars"] == 32
    assert clamped[3]["params"]["bars"] == 4
    assert clamped[4]["params"]["volume_db"] == -60.0
    assert clamped[5]["params"]["delta_db"] == 12.0
    assert clamped[6]["params"]["volume"] == 1.5
    assert clamped[7]["params"]["pan"] == -1.0
    assert clamped[8]["params"]["width"] == 2.0
    assert clamped[9]["params"]["semitones"] == 24
    assert clamped[10]["params"]["factor"] == 0.1
    assert clamped[11]["params"]["delta"] == 64
    assert clamped[12]["params"]["grid_beats"] == 0.0625
    assert clamped[12]["params"]["strength"] == 1.0

    # Cap at MAX_DAW_ACTIONS_PER_TURN (16)
    twenty = [{"tool_name": "set_bpm", "params": {"bpm": 100 + i}} for i in range(20)]
    capped, cap_events = validate_daw_actions(twenty, store, AgencyMode.ONE_CLICK, None)
    assert len(capped) == MAX_DAW_ACTIONS_PER_TURN == 16
    assert any(ev.name == "daw_batch_limit" for ev in cap_events)


def test_validate_rejects_destructive_and_unknown_tools(tmp_path: Path):
    store = AgentSettingsStore(storage_path=tmp_path / "settings.json")
    raw = [
        {"tool_name": "delete_track", "params": {"track": "Bass"}},
        {"tool_name": "delete_audio_clip", "params": {"clip": "Vocal_1"}},
        {"tool_name": "clear_project", "params": {}},
        {"tool_name": "format_hard_drive", "params": {}},
        {"tool_name": "set_track_mute", "params": {"track": "Bass", "muted": True}},
    ]
    valid, activities = validate_daw_actions(raw, store, AgencyMode.AUTO, None)
    assert len(valid) == 1
    assert valid[0]["tool_name"] == "set_track_mute"
    denied = [ev for ev in activities if ev.status == "denied"]
    errors = [ev for ev in activities if ev.status == "error"]
    assert len(denied) == 3
    assert len(errors) == 1


# =============================================================================
# 2. Setup -> Tools Settings, Legacy Migration, Policies & Module Manifest
# =============================================================================

def test_settings_registers_and_migrates_slice2_daw_tools_and_enforces_policies(tmp_path: Path):
    settings_path = tmp_path / "agent_settings.json"
    # Write a legacy Slice 1 settings file WITHOUT the 4 Slice 2 DAW tools
    legacy = {
        "schema_version": 1,
        "default_provider_id": "apollo_local",
        "tools": [
            {
                "tool_id": "prompt_parser",
                "name": "Apollo Prompt Parser",
                "description": "Legacy parser",
                "enabled": True,
                "permission_policy": "allow",
                "category": "analysis",
                "builtin": True,
            },
            {
                "tool_id": "daw_generate_audio",
                "name": "DAW Track Generation",
                "description": "Legacy gen",
                "enabled": True,
                "permission_policy": "ask",
                "category": "daw",
                "builtin": True,
            },
        ],
    }
    settings_path.write_text(json.dumps(legacy), encoding="utf-8")

    store = AgentSettingsStore(storage_path=settings_path)
    loaded_ids = {t.tool_id for t in store.get().tools}
    for tid in ("daw_transport_control", "daw_mixer_control", "daw_fx_control", "daw_midi_edit"):
        assert tid in loaded_ids

    # Persisted atomically back to disk so Setup -> Tools sees them
    persisted = json.loads(settings_path.read_text(encoding="utf-8"))
    persisted_ids = {t["tool_id"] for t in persisted["tools"]}
    for tid in ("daw_transport_control", "daw_mixer_control", "daw_fx_control", "daw_midi_edit"):
        assert tid in persisted_ids

    # Disable mixer control & set midi edit to deny
    store.update({"update_tool": {"tool_id": "daw_mixer_control", "enabled": False}})
    store.update({"update_tool": {"tool_id": "daw_midi_edit", "permission_policy": "deny"}})

    raw = [
        {"tool_name": "set_bpm", "params": {"bpm": 110}},
        {"tool_name": "set_track_mute", "params": {"track": "Bass", "muted": True}},
        {"tool_name": "transpose_track_notes", "params": {"track": "Lead", "semitones": 2}},
        {"tool_name": "set_fx_enabled", "params": {"bus": "master", "fx": "reverb", "enabled": False}},
    ]
    valid, activities = validate_daw_actions(raw, store, AgencyMode.AUTO, None)
    assert [a["tool_name"] for a in valid] == ["set_bpm", "set_fx_enabled"]
    assert len([e for e in activities if e.status == "denied"]) == 2

    # Turn-level enabled_tool_ids filter also blocks excluded tools
    valid2, acts2 = validate_daw_actions(
        [{"tool_name": "set_bpm", "params": {"bpm": 110}}],
        store,
        AgencyMode.ONE_CLICK,
        enabled_tool_ids=["daw_fx_control"],
    )
    assert valid2 == []
    assert acts2[0].status == "denied"

    # Module registry enables daw.tools_slice2 at version 1.0.0
    mod = AgentModuleRegistry().get("daw.tools_slice2")
    assert mod is not None
    assert mod.enabled is True
    assert mod.version == "1.0.0"


# =============================================================================
# 3. DAW State Prompt Formatting & SessionContextSnapshot Round-Trip
# =============================================================================

def test_daw_state_snapshot_and_compact_prompt_summary():
    snap = SessionContextSnapshot.from_dict({"attached": True, "daw_state": SAMPLE_DAW_STATE})
    assert snap.bpm == 104
    assert snap.key == "C minor"
    assert snap.genre == "ethio_jazz"
    assert snap.bars == 8
    assert "Rhodes (Keys)" in snap.tracks
    assert snap.to_dict()["daw_state"]["mastering_preset"] == "Clean"

    summary = format_daw_state_for_prompt(SAMPLE_DAW_STATE)
    assert "[DAW State]" in summary
    assert "104 BPM" in summary
    assert "Rhodes (Keys)" in summary
    assert "Reverb:on" in summary
    assert len(summary) <= 600

    # Stress-test 24 tracks -> stays strictly under 600 chars
    huge_state = {
        **SAMPLE_DAW_STATE,
        "tracks": [
            {"index": i, "name": f"Long Instrument Track Name {i}", "volume_db": -2.5, "note_count": 90}
            for i in range(24)
        ],
    }
    huge_summary = format_daw_state_for_prompt(huge_state)
    assert len(huge_summary) <= 600
    assert "more" in huge_summary

    instr = build_daw_tools_prompt_instructions()
    assert "daw_actions" in instr
    assert "set_track_volume" in instr
    assert "quantize_track_notes" in instr


# =============================================================================
# 4. Extraction & Prose Stripping (Zero Raw JSON Leakage)
# =============================================================================

def test_extract_and_strip_daw_actions_all_formats():
    # Fenced ```daw_actions block
    text1 = (
        "Lowering the bass and muting Rhodes for clarity.\n\n"
        "```daw_actions\n"
        '[{"tool_name": "set_track_volume", "params": {"track": "Bass", "delta_db": -2.5}},'
        ' {"tool_name": "set_track_mute", "params": {"track": "Rhodes", "muted": true}}]\n'
        "```"
    )
    clean1, acts1 = extract_and_strip_daw_actions(text1)
    assert clean1 == "Lowering the bass and muting Rhodes for clarity."
    assert len(acts1) == 2
    assert "set_track_volume" not in clean1
    assert "```" not in clean1

    # Inline DAW_ACTIONS: [...]
    text2 = 'Updated tempo to 108 BPM.\nDAW_ACTIONS: [{"tool_name": "set_bpm", "params": {"bpm": 108}}]'
    clean2, acts2 = extract_and_strip_daw_actions(text2)
    assert clean2 == "Updated tempo to 108 BPM."
    assert acts2 == [{"tool_name": "set_bpm", "params": {"bpm": 108}}]

    # Markdown **DAW_ACTIONS:** + ```json fence
    text3 = (
        "Bypassing master reverb.\n\n"
        "**DAW_ACTIONS:**\n"
        "```json\n"
        '[{"tool_name": "set_fx_enabled", "params": {"bus": "master", "fx": "reverb", "enabled": false}}]\n'
        "```"
    )
    clean3, acts3 = extract_and_strip_daw_actions(text3)
    assert clean3 == "Bypassing master reverb."
    assert len(acts3) == 1 and acts3[0]["tool_name"] == "set_fx_enabled"

    # Malformed fenced block still stripped so raw JSON never leaks into chat cards
    text4 = "Working on it.\n```daw_actions\n[not valid json\n```"
    clean4, acts4 = extract_and_strip_daw_actions(text4)
    assert clean4 == "Working on it."
    assert acts4 == []


# =============================================================================
# 5. Deterministic Offline Natural-Language Studio Command Parser
# =============================================================================

@pytest.mark.parametrize(
    "command,expected_tool,expected_subset",
    [
        ("mute bass", "set_track_mute", {"track": "Upright Bass", "muted": True}),
        ("unmute drums", "set_track_mute", {"track": "Drums", "muted": False}),
        ("solo rhodes", "set_track_solo", {"track": "Rhodes (Keys)", "solo": True}),
        ("lower bass by 3 dB", "set_track_volume", {"track": "Upright Bass", "delta_db": -3.0}),
        ("turn up kick +2 dB", "set_track_volume", {"track": "Kick", "delta_db": 2.0}),
        ("pan keys left", "set_track_pan", {"track": "Rhodes (Keys)", "pan": -0.5}),
        ("set stereo width on pad to 140%", "set_track_stereo_width", {"track": "Warm Pad", "width": 1.4}),
        ("transpose lead up 2 semitones", "transpose_track_notes", {"track": "Washint Lead", "semitones": 2}),
        ("quantize rhodes to 1/16", "quantize_track_notes", {"track": "Rhodes (Keys)", "grid_beats": 0.25, "strength": 1.0}),
        ("set velocity on drums to 85%", "scale_track_velocity", {"track": "Drums", "factor": 0.85}),
        ("bypass reverb on master", "set_fx_enabled", {"bus": "master", "fx": "reverb", "enabled": False}),
        ("set bpm to 108", "set_bpm", {"bpm": 108}),
        ("change key to D minor", "set_key", {"key": "D minor"}),
        ("set genre to lofi", "set_genre", {"genre": "lofi"}),
        ("set bars to 16", "set_bars", {"bars": 16}),
        ("set mastering preset to Warm", "set_mastering_preset", {"preset": "Warm"}),
        ("set reverb wet on master to 0.35", "set_fx_param", {"bus": "master", "fx": "reverb", "param": "wet", "value": 0.35}),
    ],
)
def test_offline_daw_command_parser_single_commands(
    command: str, expected_tool: str, expected_subset: Dict[str, Any]
):
    actions = infer_offline_daw_actions(command, SAMPLE_DAW_STATE)
    assert len(actions) == 1, f"Expected 1 action for {command!r}, got {actions!r}"
    assert actions[0]["tool_name"] == expected_tool
    for k, v in expected_subset.items():
        assert actions[0]["params"][k] == v


def test_offline_daw_command_parser_compound_and_non_edit_guards():
    compound = infer_offline_daw_actions(
        "mute bass and transpose lead +2 semitones", SAMPLE_DAW_STATE
    )
    assert len(compound) == 2
    assert compound[0]["tool_name"] == "set_track_mute"
    assert compound[0]["params"] == {"track": "Upright Bass", "muted": True}
    assert compound[1]["tool_name"] == "transpose_track_notes"
    assert compound[1]["params"] == {"track": "Washint Lead", "semitones": 2}

    # Conversational / song-generation prompts must NOT falsely parse as DAW commands
    assert infer_offline_daw_actions("what is my bpm?", SAMPLE_DAW_STATE) == []
    assert infer_offline_daw_actions("smooth g-funk beat at 94 bpm with talkbox", SAMPLE_DAW_STATE) == []
    assert infer_offline_daw_actions("make it warmer, add washint flute, 96 bpm without hi-hat rolls", SAMPLE_DAW_STATE) == []


# =============================================================================
# 6. Action Card Mode Labels (`ask` / `one_click` / `auto`)
# =============================================================================

@pytest.mark.parametrize(
    "mode,expected_label,expected_confirm",
    [
        (AgencyMode.ASK, "Confirm & Apply 2 DAW Actions", True),
        (AgencyMode.ONE_CLICK, "Apply 2 DAW Actions", False),
        (AgencyMode.AUTO, "Auto-Apply 2 DAW Actions", False),
    ],
)
def test_daw_action_card_labels_across_agency_modes(
    mode: AgencyMode, expected_label: str, expected_confirm: bool
):
    actions = [
        {"action_id": "daw_1", "tool_name": "set_track_mute", "summary": "Mute Bass", "params": {"track": "Bass", "muted": True}},
        {"action_id": "daw_2", "tool_name": "set_bpm", "summary": "Set BPM to 108", "params": {"bpm": 108}},
    ]
    card = build_daw_action_card(actions, mode)
    assert card is not None
    assert card.action_type == "apply_daw_actions"
    assert card.label == expected_label
    assert card.undoable is True
    assert card.requires_confirmation is expected_confirm
    assert card.params == {"count": 2}


# =============================================================================
# 7. End-to-End AgentBridgeRegistry Turns (Apollo Local, BYOK Mock, ACP Mock)
# =============================================================================

def test_e2e_apollo_local_offline_and_gemma4_daw_edits(tmp_path: Path):
    registry = AgentBridgeRegistry(config_dir=tmp_path / "cfg_local")

    # 1. Offline compound edit -> suggested_action="apply_daw_actions", NO Generate This card!
    resp = registry.handle_turn({
        "request_id": "local-daw-1",
        "provider_id": "apollo_local",
        "agency_mode": "one_click",
        "message": "mute bass and transpose lead +2 semitones",
        "session_context": {"attached": True, "daw_state": SAMPLE_DAW_STATE},
    })
    assert resp["status"] == "ok"
    assert resp["suggested_action"] == "apply_daw_actions"
    assert resp["suggested_prompt"] == ""
    assert len(resp["daw_actions"]) == 2
    assert resp["daw_actions"][0]["tool_name"] == "set_track_mute"
    assert resp["daw_actions"][1]["tool_name"] == "transpose_track_notes"
    assert len(resp["action_cards"]) == 1
    assert resp["action_cards"][0]["action_type"] == "apply_daw_actions"
    assert resp["action_cards"][0]["label"] == "Apply 2 DAW Actions"
    assert resp["action_cards"][0]["undoable"] is True
    assert resp["action_cards"][0]["params"] == {"count": 2}

    # 2. Ask mode emits Confirm & Apply
    resp_ask = registry.handle_turn({
        "request_id": "local-daw-ask",
        "provider_id": "apollo_local",
        "agency_mode": "ask",
        "message": "mute the bass",
        "session_context": {"attached": True, "daw_state": SAMPLE_DAW_STATE},
    })
    assert resp_ask["suggested_action"] == "apply_daw_actions"
    assert resp_ask["action_cards"][0]["label"] == "Confirm & Apply 1 DAW Action"
    assert resp_ask["action_cards"][0]["requires_confirmation"] is True

    # 3. Disable mixer control in Setup -> Tools blocks mute bass
    registry.update_settings({"update_tool": {"tool_id": "daw_mixer_control", "enabled": False}})
    resp_blocked = registry.handle_turn({
        "request_id": "local-daw-blocked",
        "provider_id": "apollo_local",
        "message": "mute bass",
        "session_context": {"attached": True, "daw_state": SAMPLE_DAW_STATE},
    })
    assert resp_blocked["daw_actions"] == []
    assert resp_blocked["suggested_action"] == "none"
    assert any(ev["status"] == "denied" for ev in resp_blocked["tool_activities"])

    # Re-enable mixer & test mock local Gemma 4 HTTP emitting ```daw_actions```
    registry.update_settings({"update_tool": {"tool_id": "daw_mixer_control", "enabled": True}})
    captured_sys: List[str] = []

    class _FakeResp:
        def __init__(self, body: dict):
            self._buf = io.BytesIO(json.dumps(body).encode("utf-8"))

        def read(self) -> bytes:
            return self._buf.read()

        def __enter__(self):
            return self

        def __exit__(self, *args):
            return False

    def _fake_gemma(req: Any, timeout: float = 15.0) -> Any:
        payload = json.loads(req.data.decode("utf-8"))
        captured_sys.append(payload["messages"][0]["content"])
        content = (
            "Pulled the bass down 2.5 dB for cleaner low-end headroom.\n\n"
            "```daw_actions\n"
            '[{"tool_name": "set_track_volume", "params": {"track": "Upright Bass", "delta_db": -2.5}, "summary": "Lower Upright Bass by -2.5 dB"},'
            ' {"tool_name": "delete_track", "params": {"track": "Drums"}}]\n'
            "```"
        )
        return _FakeResp({
            "model": "gemma-4-e4b-it",
            "choices": [{"message": {"role": "assistant", "content": content}}],
            "usage": {"prompt_tokens": 120, "completion_tokens": 45, "total_tokens": 165},
        })

    registry.register(
        ApolloLocalAdapter(
            endpoint_url="http://127.0.0.1:8091",
            urlopen_fn=_fake_gemma,
            settings_store=registry.settings_store,
        )
    )
    resp_llm = registry.handle_turn({
        "request_id": "gemma-daw-1",
        "provider_id": "apollo_local",
        "agency_mode": "auto",
        "message": "lower bass by 2.5 dB",
        "session_context": {"attached": True, "daw_state": SAMPLE_DAW_STATE},
    })
    assert "[DAW State]" in captured_sys[0]
    assert "[DAW Direct Tools]" in captured_sys[0]
    assert "```" not in resp_llm["reply_text"]
    assert "delete_track" not in resp_llm["reply_text"]
    assert len(resp_llm["daw_actions"]) == 1
    assert resp_llm["daw_actions"][0]["tool_name"] == "set_track_volume"
    assert resp_llm["suggested_action"] == "apply_daw_actions"
    assert resp_llm["action_cards"][0]["label"] == "Auto-Apply 1 DAW Action"
    assert any(ev["status"] == "denied" and ev["name"] == "delete_track" for ev in resp_llm["tool_activities"])


def test_e2e_byok_http_mock_daw_actions(tmp_path: Path):
    secrets = InMemorySecretStore()
    secrets.set_secret("openai_api", "sk-test-12345")
    registry = AgentBridgeRegistry(config_dir=tmp_path / "cfg_byok", secret_store=secrets)

    captured_requests: List[Dict[str, Any]] = []

    class _FakeSseResp:
        def __init__(self, lines: List[str]):
            self._lines = [ln.encode("utf-8") for ln in lines]
            self.headers = {"Content-Type": "text/event-stream"}

        def __iter__(self):
            return iter(self._lines)

        def __enter__(self):
            return self

        def __exit__(self, *args):
            return False

        def close(self):
            pass

    def _fake_urlopen(req: Any, timeout: float = 90.0) -> Any:
        body = json.loads(req.data.decode("utf-8"))
        captured_requests.append(body)
        chunks = [
            "Bypassing master reverb and quantizing Rhodes to 1/16.\n\n",
            "```daw_actions\n",
            '[{"tool_name": "set_fx_enabled", "params": {"bus": "master", "fx": "reverb", "enabled": false}}, ',
            '{"tool_name": "quantize_track_notes", "params": {"track": "Rhodes (Keys)", "grid_beats": 0.25, "strength": 0.9}}]\n',
            "```",
        ]
        sse_lines: List[str] = []
        for ch in chunks:
            sse_lines.append(f'data: {json.dumps({"model": "gpt-4.1-mini", "choices": [{"delta": {"content": ch}}]})}\n')
            sse_lines.append("\n")
        sse_lines.append(
            f'data: {json.dumps({"model": "gpt-4.1-mini", "choices": [], "usage": {"prompt_tokens": 90, "completion_tokens": 50, "total_tokens": 140}})}\n'
        )
        sse_lines.append("\n")
        sse_lines.append("data: [DONE]\n\n")
        return _FakeSseResp(sse_lines)

    cfg = ProviderInstanceConfig(
        provider_id="openai_api",
        display_name="OpenAI (BYOK)",
        driver_kind="byok_http",
        provider_preset="openai_api",
        base_url="https://api.openai.com/v1",
        model_id="gpt-4.1-mini",
        requires_api_key=True,
    )
    registry.register(
        ByokHttpAdapter(cfg, secret_store=secrets, urlopen_fn=_fake_urlopen, settings_store=registry.settings_store)
    )

    resp = registry.handle_turn({
        "request_id": "byok-daw-1",
        "provider_id": "openai_api",
        "agency_mode": "one_click",
        "message": "bypass reverb on master and quantize rhodes to 1/16",
        "session_context": {"attached": True, "daw_state": SAMPLE_DAW_STATE},
    })
    assert resp["status"] == "ok"
    assert resp["actual_provider_id"] == "openai_api"
    assert "[DAW State]" in captured_requests[0]["messages"][0]["content"]
    assert "[DAW Direct Tools]" in captured_requests[0]["messages"][0]["content"]
    assert "```" not in resp["reply_text"]
    assert "set_fx_enabled" not in resp["reply_text"]
    assert resp["suggested_action"] == "apply_daw_actions"
    assert resp["suggested_prompt"] == ""
    assert len(resp["daw_actions"]) == 2
    assert resp["daw_actions"][0]["tool_name"] == "set_fx_enabled"
    assert resp["daw_actions"][1]["tool_name"] == "quantize_track_notes"
    assert len(resp["action_cards"]) == 1
    assert resp["action_cards"][0]["action_type"] == "apply_daw_actions"
    assert resp["action_cards"][0]["label"] == "Apply 2 DAW Actions"


def test_e2e_acp_stdio_mock_daw_actions(tmp_path: Path):
    prompt_dump = tmp_path / "acp_prompt_received.txt"
    script = tmp_path / "mock_acp_daw.py"
    script.write_text(
        textwrap.dedent(f"""
            import json
            import sys
            from pathlib import Path

            DUMP_PATH = Path({str(prompt_dump)!r})

            def send(obj):
                sys.stdout.write(json.dumps(obj) + "\\n")
                sys.stdout.flush()

            for raw in sys.stdin:
                raw = raw.strip()
                if not raw:
                    continue
                msg = json.loads(raw)
                method = msg.get("method", "")
                req_id = msg.get("id")
                if method == "initialize":
                    send({{"jsonrpc": "2.0", "id": req_id, "result": {{"protocolVersion": 1, "agentInfo": {{"name": "mock-acp-daw", "version": "1.0"}}}}}})
                elif method == "session/new":
                    send({{"jsonrpc": "2.0", "id": req_id, "result": {{"sessionId": "s_daw_1"}}}})
                elif method == "session/prompt":
                    prompt_items = msg.get("params", {{}}).get("prompt", [])
                    prompt_txt = "\\n".join(p.get("text", "") for p in prompt_items if isinstance(p, dict))
                    DUMP_PATH.write_text(prompt_txt, encoding="utf-8")
                    reply = (
                        "Widened Warm Pad to 140% and set BPM to 108.\\n"
                        'DAW_ACTIONS: [{{"tool_name": "set_track_stereo_width", "params": {{"track": "Warm Pad", "width": 1.4}}}}, '
                        '{{"tool_name": "set_bpm", "params": {{"bpm": 108}}}}]'
                    )
                    send({{
                        "jsonrpc": "2.0",
                        "method": "session/update",
                        "params": {{
                            "sessionId": "s_daw_1",
                            "update": {{
                                "sessionUpdate": "agent_message_chunk",
                                "content": {{"type": "text", "text": reply}},
                            }},
                        }},
                    }})
                    send({{"jsonrpc": "2.0", "id": req_id, "result": {{"stopReason": "end_turn"}}}})
        """).strip() + "\n",
        encoding="utf-8",
    )

    registry = AgentBridgeRegistry(config_dir=tmp_path / "cfg_acp")
    registry.update_settings({
        "upsert_acp_host": {
            "host_id": "mock_daw_acp",
            "display_name": "Mock DAW ACP",
            "command": sys.executable,
            "args": [str(script)],
            "enabled": True,
            "custom": True,
        }
    })

    resp = registry.handle_turn({
        "request_id": "acp-daw-1",
        "provider_id": "mock_daw_acp",
        "agency_mode": "ask",
        "message": "widen pad to 140% and set bpm to 108",
        "session_context": {"attached": True, "daw_state": SAMPLE_DAW_STATE},
    })

    assert resp["status"] == "ok"
    assert resp["actual_provider_id"] == "mock_daw_acp"
    assert "DAW_ACTIONS" not in resp["reply_text"]
    assert "Widened Warm Pad" in resp["reply_text"]
    assert resp["suggested_action"] == "apply_daw_actions"
    assert resp["suggested_prompt"] == ""
    assert len(resp["daw_actions"]) == 2
    assert resp["daw_actions"][0]["tool_name"] == "set_track_stereo_width"
    assert resp["daw_actions"][1]["tool_name"] == "set_bpm"
    assert len(resp["action_cards"]) == 1
    assert resp["action_cards"][0]["action_type"] == "apply_daw_actions"
    assert resp["action_cards"][0]["label"] == "Confirm & Apply 2 DAW Actions"
    assert resp["action_cards"][0]["requires_confirmation"] is True

    received_prompt = prompt_dump.read_text(encoding="utf-8")
    assert "[DAW State]" in received_prompt
    assert "[DAW Direct Tools]" in received_prompt
