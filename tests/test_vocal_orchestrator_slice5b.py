"""
Slice 5B Pillar B Tests:
1. Synthesized vocal WAV analysis (mono/stereo, 4/4 & 6/8, active vocal bars vs.
   breath gaps, peak chorus bars, autocorrelation F0 -> MIDI pitch center & register,
   plus pure-Python stdlib fallback).
2. 4-Specialist Vocal Overdub Orchestrator (RhythmGrooveSpecialist,
   HarmonyChordSpecialist, VocalPocketSpecialist, MixHeadroomCritic) in both
   reactive WAV mode and proactive vocal_ready mode (no WAV).
3. Additive Slice 5B DAW/server tools (`compose_genre_mix`, `orchestrate_vocal_overdub`)
   preserving 100% backward compatibility with all 19 prior tools.
4. SCHEMA_VERSION = 1 JSON-RPC round-trips in AgentBridgeRegistry:
   - `genre/compose_mix` (and `tools/compose_genre_mix`)
   - `vocal/orchestrate_overdub` (and `tools/orchestrate_vocal_overdub`)
   - `threads/save` & `threads/load` (atomic durable persistence across restarts)
"""

from __future__ import annotations

import math
from pathlib import Path
import struct
from typing import Any, Dict, List, Sequence, Tuple
import wave

import pytest

from multimodal_gen.agent_bridge import AgentBridgeRegistry
from multimodal_gen.agent_runtime import vocal_orchestrator as vo_mod
from multimodal_gen.agent_runtime.daw_tools import (
    DAW_TOOL_SPECS,
    MAX_DAW_ACTIONS_PER_TURN,
    SERVER_BRIDGE_TOOLS,
    SERVER_SCORE_PLAN_TOOLS,
    SERVER_SLICE5B_TOOLS,
    execute_server_tool,
    validate_daw_actions,
)
from multimodal_gen.agent_runtime.vocal_orchestrator import (
    VocalPocketConfig,
    analyze_vocal_take,
    orchestrate_vocal_overdub,
)


def _synthesize_vocal_wav(
    wav_path: Path,
    *,
    bar_specs: Sequence[Tuple[float, float]],
    bpm: float = 120.0,
    time_signature: Tuple[int, int] = (4, 4),
    sample_rate: int = 22050,
    channels: int = 1,
) -> Path:
    """Write a realistic synthetic harmonic vocal WAV.

    Each entry in ``bar_specs`` is ``(f0_hz, amplitude)`` for one bar;
    ``amplitude == 0.0`` produces a clean breath/rest gap bar.
    """
    beats_per_bar = float(time_signature[0]) * (4.0 / float(time_signature[1]))
    seconds_per_bar = beats_per_bar * (60.0 / float(bpm))
    samples_per_bar = int(round(seconds_per_bar * sample_rate))

    pcm_samples: List[int] = []
    for f0_hz, amp in bar_specs:
        for i in range(samples_per_bar):
            if amp <= 0.0 or f0_hz <= 0.0:
                val = 0.0
            else:
                t = float(i) / float(sample_rate)
                # Smooth fade-in/out at bar edges + fundamental + 2nd & 3rd vocal harmonics
                env = 1.0
                edge = min(200, samples_per_bar // 10)
                if i < edge:
                    env = float(i) / float(max(1, edge))
                elif i > samples_per_bar - edge:
                    env = float(samples_per_bar - i) / float(max(1, edge))
                sig = (
                    0.65 * math.sin(2.0 * math.pi * f0_hz * t)
                    + 0.25 * math.sin(2.0 * math.pi * 2.0 * f0_hz * t)
                    + 0.10 * math.sin(2.0 * math.pi * 3.0 * f0_hz * t)
                )
                val = max(-0.98, min(0.98, amp * env * sig))
            sample_i16 = int(round(val * 32767.0))
            for _ in range(channels):
                pcm_samples.append(sample_i16)

    with wave.open(str(wav_path), "wb") as wf:
        wf.setnchannels(channels)
        wf.setsampwidth(2)
        wf.setframerate(sample_rate)
        wf.writeframes(struct.pack(f"<{len(pcm_samples)}h", *pcm_samples))
    return wav_path


SAMPLE_DAW_STATE: Dict[str, Any] = {
    "bpm": 120,
    "key": "A minor",
    "genre": "ethio_jazz",
    "bars": 8,
    "tracks": [
        {"index": 0, "name": "Drums", "midi_channel": 9, "volume_db": -1.0, "note_count": 160},
        {"index": 1, "name": "Upright Bass", "midi_channel": 1, "volume_db": -2.0, "note_count": 64},
        {"index": 2, "name": "Rhodes (Keys)", "midi_channel": 0, "volume_db": -2.2, "note_count": 96},
        {"index": 3, "name": "Warm Pad", "midi_channel": 3, "volume_db": -4.0, "note_count": 32},
        {"index": 4, "name": "Washint Lead", "midi_channel": 2, "volume_db": -1.5, "note_count": 72},
    ],
}

SAMPLE_SCORE_PLAN: Dict[str, Any] = {
    "schema_version": "score_plan_v1",
    "prompt": "Warm soulful ethio jazz vocal backing",
    "bpm": 120.0,
    "key": "A",
    "mode": "minor",
    "time_signature": [4, 4],
    "genre": "ethio_jazz",
    "duration_bars": 8,
    "sections": [
        {"name": "verse_1", "type": "verse", "bars": 4, "energy": 0.55, "tension": 0.45},
        {"name": "chorus_1", "type": "chorus", "bars": 4, "energy": 0.88, "tension": 0.85},
    ],
    "tracks": [
        {"role": "drums", "instrument": "kebero", "density": 0.72},
        {"role": "bass", "instrument": "upright_bass", "density": 0.55},
        {"role": "keys", "instrument": "rhodes", "octave": 4, "density": 0.65},
        {"role": "lead", "instrument": "washint", "octave": 5, "density": 0.82},
    ],
}


# =============================================================================
# 1. Vocal WAV Analysis (Mono, Stereo, 6/8 Meter, Pure-Python Fallback)
# =============================================================================


def test_analyze_vocal_take_active_bars_breath_gaps_and_f0(tmp_path: Path):
    # 8-bar vocal take at 120 BPM (4/4):
    # Bars 0,1 = softer verse singing (440 Hz A4)
    # Bar 2 = breath gap (silence)
    # Bar 3 = verse singing (440 Hz A4)
    # Bars 4,5 = louder chorus peak singing (440 Hz A4)
    # Bar 6 = breath gap (silence)
    # Bar 7 = chorus peak singing (440 Hz A4)
    wav_file = _synthesize_vocal_wav(
        tmp_path / "vocal_a4_8bars.wav",
        bar_specs=[
            (440.0, 0.30),
            (440.0, 0.32),
            (0.0, 0.0),
            (440.0, 0.30),
            (440.0, 0.72),
            (440.0, 0.75),
            (0.0, 0.0),
            (440.0, 0.74),
        ],
        bpm=120.0,
        time_signature=(4, 4),
        channels=2,
    )

    analysis = analyze_vocal_take(str(wav_file), bpm=120.0, time_signature=(4, 4), key_hint="A minor")
    assert analysis.total_bars == 8
    assert analysis.sample_rate == 22050
    assert analysis.bpm == 120.0
    assert analysis.time_signature == (4, 4)
    assert len(analysis.bar_rms_envelope) == 8
    assert analysis.active_vocal_bars == [0, 1, 3, 4, 5, 7]
    assert analysis.breath_gap_bars == [2, 6]
    assert analysis.peak_energy_bars == [4, 5, 7]
    assert analysis.estimated_f0_hz is not None
    assert abs(analysis.estimated_f0_hz - 440.0) <= 6.0
    assert analysis.estimated_midi_center == 69
    assert analysis.estimated_register == "alto"
    assert any("A4" in note and "compatible" in note.lower() for note in analysis.key_compatibility_notes)


def test_analyze_vocal_take_6_8_tenor_and_pure_python_fallback(tmp_path: Path, monkeypatch: pytest.MonkeyPatch):
    # 4 bars in 6/8 at 104 BPM, tenor C4 (261.63 Hz -> MIDI 60), bar 1 & 3 silent
    wav_file = _synthesize_vocal_wav(
        tmp_path / "vocal_c4_6_8.wav",
        bar_specs=[
            (261.63, 0.55),
            (0.0, 0.0),
            (261.63, 0.60),
            (0.0, 0.0),
        ],
        bpm=104.0,
        time_signature=(6, 8),
        channels=1,
    )

    # Exercise the pure-Python struct fallback path explicitly
    monkeypatch.setattr(vo_mod, "_HAS_NUMPY", False)
    analysis = analyze_vocal_take(str(wav_file), bpm=104.0, time_signature=(6, 8), key_hint="C major")
    assert analysis.total_bars == 4
    assert analysis.time_signature == (6, 8)
    assert analysis.active_vocal_bars == [0, 2]
    assert analysis.breath_gap_bars == [1, 3]
    assert analysis.estimated_midi_center in (59, 60, 61)
    assert analysis.estimated_register == "tenor"


# =============================================================================
# 2. 4-Specialist Vocal Orchestrator (Reactive Audio & Proactive vocal_ready)
# =============================================================================


def test_orchestrate_vocal_overdub_reactive_four_specialists_and_gap_exclusivity(tmp_path: Path):
    wav_file = _synthesize_vocal_wav(
        tmp_path / "reactive_take.wav",
        bar_specs=[
            (440.0, 0.30),
            (440.0, 0.30),
            (0.0, 0.0),
            (440.0, 0.32),
            (440.0, 0.72),
            (440.0, 0.74),
            (0.0, 0.0),
            (440.0, 0.70),
        ],
        bpm=120.0,
        time_signature=(4, 4),
    )

    cfg = VocalPocketConfig(
        enabled=True,
        carve_lead_in_vocal_bars=True,
        lead_velocity_scale=0.52,
        mid_density_cap=0.40,
        call_response_in_gaps=True,
        vocal_register_midi=(55, 79),
        key_hint="A minor",
        target_headroom_db=-6.0,
    )

    res = orchestrate_vocal_overdub(
        wav_path=str(wav_file),
        genre_id="ethio_jazz",
        bpm=120.0,
        time_signature=(4, 4),
        score_plan=SAMPLE_SCORE_PLAN,
        daw_state=SAMPLE_DAW_STATE,
        vocal_pocket=cfg,
    )

    assert res["status"] == "ok"
    assert res["mode"] == "reactive_audio"
    analysis = res["vocal_analysis"]
    active_set = set(analysis["active_vocal_bars"])
    gap_set = set(analysis["breath_gap_bars"])
    assert active_set == {0, 1, 3, 4, 5, 7}
    assert gap_set == {2, 6}

    # Verify all 4 specialists ran cleanly with traceable rationale
    specialists = res["specialists"]
    assert [s["agent"] for s in specialists] == [
        "RhythmGrooveSpecialist",
        "HarmonyChordSpecialist",
        "VocalPocketSpecialist",
        "MixHeadroomCritic",
    ]
    for sp in specialists:
        assert sp["status"] == "completed"
        assert isinstance(sp["rationale"], str) and len(sp["rationale"]) >= 20

    # Verify VocalPocketSpecialist carved leads in active bars & placed counter-melodies ONLY in breath gaps
    pocket_sp = specialists[2]
    carve_actions = [a for a in pocket_sp["actions"] if a.get("directive") == "carve_lead_pocket"]
    call_resp_actions = [a for a in pocket_sp["actions"] if a.get("directive") == "call_response_counter_melody"]
    assert len(carve_actions) >= 1
    assert len(call_resp_actions) == len(gap_set)
    for motif in call_resp_actions:
        assert motif["bar"] in gap_set
        assert motif["bar"] not in active_set

    # Verify MixHeadroomCritic reduced collision & emitted valid undoable DAW micro-batch <= 16
    critic_sp = specialists[3]
    assert critic_sp["metrics"]["collision_score"] < critic_sp["metrics"]["pre_carve_collision_score"]
    assert 0.5 <= res["headroom_score"] <= 1.0
    daw_actions = res["daw_actions"]
    assert 1 <= len(daw_actions) <= MAX_DAW_ACTIONS_PER_TURN
    for act in daw_actions:
        assert set(act.keys()) == {"action_id", "tool_name", "category", "target", "summary", "params"}
        assert act["tool_name"] in DAW_TOOL_SPECS
    # Ensure competing Washint Lead was carved in DAW actions
    lead_vel_actions = [
        a for a in daw_actions
        if a["tool_name"] == "scale_track_velocity" and "washint" in str(a["params"].get("track", "")).lower()
    ]
    assert len(lead_vel_actions) == 1
    assert lead_vel_actions[0]["params"]["factor"] == 0.52

    # Verify ScorePlan patch capped lead track density <= mid_density_cap
    sp_patch = res["score_plan_patch"]
    assert sp_patch is not None
    lead_patched = [t for t in sp_patch["tracks"] if t.get("role") == "lead"]
    assert len(lead_patched) == 1
    assert lead_patched[0]["density"] <= 0.40

    # Verify section_regenerator targets present and valid
    targets = res["section_regenerator_targets"]
    assert len(targets) >= 2
    for t in targets:
        assert t["start_bar"] < t["end_bar"]
        assert t["target_tracks"]


def test_orchestrate_vocal_overdub_proactive_vocal_ready_mode():
    res = orchestrate_vocal_overdub(
        wav_path=None,
        genre_id="rnb",
        bpm=96.0,
        time_signature=(4, 4),
        total_bars=16,
        daw_state=SAMPLE_DAW_STATE,
        vocal_pocket={"enabled": True, "lead_velocity_scale": 0.55, "call_response_in_gaps": True},
    )

    assert res["status"] == "ok"
    assert res["mode"] == "vocal_ready"
    analysis = res["vocal_analysis"]
    assert analysis["wav_path"] is None
    assert analysis["total_bars"] == 16
    assert len(analysis["active_vocal_bars"]) >= 6
    assert len(analysis["breath_gap_bars"]) >= 4
    assert set(analysis["active_vocal_bars"]).isdisjoint(set(analysis["breath_gap_bars"]))
    assert len(res["specialists"]) == 4
    assert len(res["daw_actions"]) >= 1
    assert res["headroom_score"] > 0.5

    # Disabled vocal pocket skips carving cleanly without emitting destructive edits
    disabled_res = orchestrate_vocal_overdub(
        wav_path=None,
        genre_id="rnb",
        bpm=96.0,
        total_bars=16,
        vocal_pocket=False,
    )
    assert disabled_res["status"] == "ok"
    assert disabled_res["vocal_pocket"]["enabled"] is False
    assert disabled_res["daw_actions"] == []


# =============================================================================
# 3. Additive DAW Tools & AgentBridgeRegistry JSON-RPC Round-Trips
# =============================================================================


def test_slice5b_server_tools_registration_and_validation():
    assert SERVER_SCORE_PLAN_TOOLS == {"author_score_plan", "verify_score_plan_and_midi", "regenerate_section"}
    assert SERVER_SLICE5B_TOOLS == {"compose_genre_mix", "orchestrate_vocal_overdub"}
    assert SERVER_BRIDGE_TOOLS == SERVER_SCORE_PLAN_TOOLS | SERVER_SLICE5B_TOOLS
    assert DAW_TOOL_SPECS["compose_genre_mix"].policy == "auto"
    assert DAW_TOOL_SPECS["orchestrate_vocal_overdub"].policy == "one_click"

    valid, _acts = validate_daw_actions([
        {
            "tool_name": "compose_genre_mix",
            "params": {
                "base_genre": "ethio_jazz",
                "slots": {"rhythm": "trap", "bass": "g_funk"},
                "blend_weights": {"ethio_jazz": 0.65, "g_funk": 0.35},
                "display_name": "Ethio Trap Funk",
            },
        },
        {
            "tool_name": "orchestrate_vocal_overdub",
            "params": {
                "genre_id": "rnb",
                "bpm": 96,
                "total_bars": 16,
                "vocal_pocket": True,
            },
        },
    ])
    assert len(valid) == 2
    assert valid[0]["tool_name"] == "compose_genre_mix"
    assert valid[1]["tool_name"] == "orchestrate_vocal_overdub"


def test_jsonrpc_genre_compose_mix_vocal_overdub_and_threads_roundtrip(tmp_path: Path):
    cfg_dir = tmp_path / "apollo_cfg"
    registry = AgentBridgeRegistry(config_dir=cfg_dir)

    # 1. genre/compose_mix JSON-RPC round-trip
    mix_res = registry.handle_jsonrpc(
        "genre/compose_mix",
        {
            "base_genre": "ethio_jazz",
            "slots": {"rhythm": "trap", "bass": "g_funk"},
            "blend_weights": {"ethio_jazz": 0.6, "g_funk": 0.4},
            "display_name": "Ethio Trap Funk",
        },
    )
    assert mix_res["schema_version"] == 1
    assert mix_res["status"] == "ok", f"compose_genre_mix failed: {mix_res}"
    assert mix_res["tool_name"] == "compose_genre_mix"
    assert mix_res["policy"] == "auto"
    assert mix_res["base_genre"] == "ethio_jazz"
    assert mix_res["slots"]["rhythm"] == "trap"
    assert mix_res["slots"]["bass"] == "g_funk"
    assert isinstance(mix_res["merged_pack"], dict)
    assert mix_res["merged_pack"]["display_name"]
    assert isinstance(mix_res["tier1_brief"], str) and len(mix_res["tier1_brief"]) > 20

    # Also works via tools/compose_genre_mix alias
    mix_alias = registry.handle_jsonrpc("tools/compose_genre_mix", {"base_genre": "g_funk"})
    assert mix_alias["schema_version"] == 1
    assert mix_alias["status"] == "ok"

    # 2. vocal/orchestrate_overdub JSON-RPC round-trip (proactive & reactive WAV)
    proactive_rpc = registry.handle_jsonrpc(
        "vocal/orchestrate_overdub",
        {
            "genre_id": "g_funk",
            "bpm": 92.0,
            "time_signature": [4, 4],
            "total_bars": 16,
            "vocal_pocket": True,
        },
    )
    assert proactive_rpc["schema_version"] == 1
    assert proactive_rpc["status"] == "ok"
    assert proactive_rpc["mode"] == "vocal_ready"
    assert len(proactive_rpc["specialists"]) == 4
    assert len(proactive_rpc["daw_actions"]) >= 1

    wav_file = _synthesize_vocal_wav(
        tmp_path / "rpc_vocal.wav",
        bar_specs=[(392.0, 0.45), (0.0, 0.0), (392.0, 0.68), (0.0, 0.0)],
        bpm=120.0,
    )
    reactive_rpc = registry.handle_jsonrpc(
        "vocal/orchestrate_overdub",
        {
            "wav_path": str(wav_file),
            "genre_id": "pop",
            "bpm": 120.0,
            "time_signature": [4, 4],
            "score_plan": SAMPLE_SCORE_PLAN,
            "daw_state": SAMPLE_DAW_STATE,
            "vocal_pocket": {"enabled": True, "lead_velocity_scale": 0.55},
        },
    )
    assert reactive_rpc["schema_version"] == 1
    assert reactive_rpc["status"] == "ok"
    assert reactive_rpc["mode"] == "reactive_audio"
    assert reactive_rpc["vocal_analysis"]["active_vocal_bars"] == [0, 2]
    assert reactive_rpc["vocal_analysis"]["breath_gap_bars"] == [1, 3]
    assert reactive_rpc["vocal_analysis"]["estimated_midi_center"] == 67  # G4 (~392 Hz)

    # Also verify direct execute_server_tool dispatch
    direct_res = execute_server_tool(
        "orchestrate_vocal_overdub",
        {"genre_id": "lofi", "bpm": 82.0, "total_bars": 8, "vocal_pocket": True},
        settings_store=registry.settings_store,
    )
    assert direct_res["status"] == "ok"
    assert direct_res["mode"] == "vocal_ready"

    # 3. threads/save & threads/load durable atomic persistence round-trip
    empty_load = registry.handle_jsonrpc("threads/load", {})
    assert empty_load["schema_version"] == 1
    assert empty_load["status"] == "ok"
    assert empty_load["exists"] is False
    assert empty_load["threads"] == []

    threads_payload = {
        "active_thread_id": "thread_2",
        "threads": [
            {
                "thread_id": "thread_1",
                "title": "Ethio Jazz Intro",
                "messages": [
                    {"role": "user", "text": "Build a 3 min ethio jazz groove"},
                    {"role": "assistant", "text": "Prepared a 104 BPM 6/8 Ethio-Jazz arrangement."},
                ],
            },
            {
                "thread_id": "thread_2",
                "title": "Vocal Overdub Session",
                "messages": [
                    {"role": "user", "text": "Carve vocal pocket for chorus"},
                    {"role": "assistant", "text": "Ducked Washint Lead and widened Rhodes."},
                ],
            },
        ],
    }
    save_res = registry.handle_jsonrpc("threads/save", threads_payload)
    assert save_res["schema_version"] == 1
    assert save_res["status"] == "ok"
    assert save_res["saved"] is True
    assert save_res["thread_count"] == 2
    assert save_res["active_thread_id"] == "thread_2"
    saved_file = Path(save_res["storage_path"])
    assert saved_file.exists()
    assert saved_file.name == "agent_threads.json"
    # Verify atomic rename left zero stray .tmp files behind
    assert list(saved_file.parent.glob("*.tmp")) == []

    # Instantiate a fresh AgentBridgeRegistry pointing at the same config_dir -> exact recovery!
    fresh_registry = AgentBridgeRegistry(config_dir=cfg_dir)
    loaded = fresh_registry.handle_jsonrpc("threads/load", {})
    assert loaded["schema_version"] == 1
    assert loaded["status"] == "ok"
    assert loaded["exists"] is True
    assert loaded["thread_count"] == 2
    assert loaded["active_thread_id"] == "thread_2"
    assert len(loaded["threads"]) == 2
    assert loaded["threads"][0]["title"] == "Ethio Jazz Intro"
    assert loaded["threads"][1]["messages"][0]["text"] == "Carve vocal pocket for chorus"
