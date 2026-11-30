"""
Comprehensive Slice 1 tests for Apollo's modular Producer Agent Runtime:
1. Universal ACP stdio JSON-RPC 2.0 client (real subprocess streaming, tool calls,
   permission policies across Ask / 1-Click / Auto, cancellation, auth fallback)
2. History threads, persistent memory & progressive learning (EMA + explicit forget)
3. User settings for skills, knowledgebases, tools, ACP hosts & privacy invariants
4. Per-ACP-host token usage breakdown & strict telemetry opt-in guard (zero user data)
5. Modular extension registry (Slices 1-4 boundaries)
6. OSC server streaming & control handler integration
"""

from __future__ import annotations

import json
from pathlib import Path
import sys
import textwrap
import threading
import time
from typing import Any, Dict, List

import pytest

from multimodal_gen.agent_bridge import AgentBridgeRegistry
from multimodal_gen.agent_runtime import (
    AcpHostConfig,
    AgencyMode,
    AgentMemoryStore,
    AgentModuleManifest,
    AgentModuleRegistry,
    AgentSettingsStore,
    AgentUsageTracker,
    StreamChunkEvent,
    TelemetryPrivacyConfig,
    TokenUsageRecord,
)


def _write_mock_acp_script(tmp_path: Path, mode: str = "normal") -> Path:
    """Create a real Python ACP stdio JSON-RPC 2.0 mock server script."""
    script = tmp_path / f"mock_acp_{mode}.py"
    body = textwrap.dedent(f"""
        import json
        import sys
        import time

        MODE = {mode!r}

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
                send({{
                    "jsonrpc": "2.0",
                    "id": req_id,
                    "result": {{
                        "protocolVersion": 1,
                        "agentInfo": {{"name": "mock-frontier-v1", "version": "1.0.0"}},
                        "agentCapabilities": {{"loadSession": True}},
                        "authMethods": [{{"id": "oauth", "name": "Subscription Login"}}] if MODE == "auth_error" else [],
                    }},
                }})
            elif method == "session/new":
                if MODE == "auth_error":
                    send({{
                        "jsonrpc": "2.0",
                        "id": req_id,
                        "error": {{"code": -32001, "message": "Authentication required: please sign in"}},
                    }})
                else:
                    send({{
                        "jsonrpc": "2.0",
                        "id": req_id,
                        "result": {{"sessionId": "sess_test_001"}},
                    }})
            elif method == "session/prompt":
                if MODE == "slow":
                    send({{
                        "jsonrpc": "2.0",
                        "method": "session/update",
                        "params": {{
                            "sessionId": "sess_test_001",
                            "update": {{
                                "sessionUpdate": "agent_message_chunk",
                                "content": {{"type": "text", "text": "Starting slow response..."}},
                            }},
                        }},
                    }})
                    time.sleep(10.0)
                    send({{"jsonrpc": "2.0", "id": req_id, "result": {{"stopReason": "end_turn"}}}})
                    continue

                if MODE == "permission":
                    # Request permission from Apollo client
                    send({{
                        "jsonrpc": "2.0",
                        "id": 999,
                        "method": "session/request_permission",
                        "params": {{
                            "sessionId": "sess_test_001",
                            "toolCall": {{
                                "toolCallId": "perm_call_1",
                                "name": "daw_generate_audio",
                                "title": "Render new beat",
                                "kind": "execute",
                            }},
                            "options": [
                                {{"optionId": "allow_once", "kind": "allow_once", "name": "Allow"}},
                                {{"optionId": "reject_once", "kind": "reject_once", "name": "Deny"}},
                            ],
                        }},
                    }})
                    perm_line = sys.stdin.readline().strip()
                    perm_reply = json.loads(perm_line) if perm_line else {{}}
                    outcome = perm_reply.get("result", {{}}).get("outcome", {{}})
                    chosen = outcome.get("optionId", outcome.get("outcome", "unknown"))
                    send({{
                        "jsonrpc": "2.0",
                        "method": "session/update",
                        "params": {{
                            "sessionId": "sess_test_001",
                            "update": {{
                                "sessionUpdate": "agent_message_chunk",
                                "content": {{"type": "text", "text": f"Permission outcome: {{chosen}}"}},
                            }},
                        }},
                    }})
                    send({{
                        "jsonrpc": "2.0",
                        "id": req_id,
                        "result": {{
                            "stopReason": "end_turn",
                            "usage": {{"inputTokens": 42, "outputTokens": 18, "totalTokens": 60}},
                        }},
                    }})
                    continue

                # Normal streaming flow: thought + tool call + tool update + text chunks + usage
                send({{
                    "jsonrpc": "2.0",
                    "method": "session/update",
                    "params": {{
                        "sessionId": "sess_test_001",
                        "update": {{
                            "sessionUpdate": "agent_thought_chunk",
                            "content": {{"type": "text", "text": "Analyzing groove and harmony..."}},
                        }},
                    }},
                }})
                send({{
                    "jsonrpc": "2.0",
                    "method": "session/update",
                    "params": {{
                        "sessionId": "sess_test_001",
                        "update": {{
                            "sessionUpdate": "tool_call",
                            "toolCallId": "tc_1",
                            "title": "Inspect Genre DNA",
                            "name": "genre_dna_lookup",
                            "kind": "read",
                            "status": "running",
                        }},
                    }},
                }})
                send({{
                    "jsonrpc": "2.0",
                    "method": "session/update",
                    "params": {{
                        "sessionId": "sess_test_001",
                        "update": {{
                            "sessionUpdate": "tool_call_update",
                            "toolCallId": "tc_1",
                            "status": "completed",
                            "summary": "Tezeta pentatonic pocket verified",
                            "elapsedMs": 14,
                        }},
                    }},
                }})
                for chunk in ["Warm Ethiopian Tezeta groove ", "with krar and washint.\\n", "PROMPT: ethiopian tezeta jazz at 104 bpm with krar, washint flute, and upright bass"]:
                    send({{
                        "jsonrpc": "2.0",
                        "method": "session/update",
                        "params": {{
                            "sessionId": "sess_test_001",
                            "update": {{
                                "sessionUpdate": "agent_message_chunk",
                                "content": {{"type": "text", "text": chunk}},
                            }},
                        }},
                    }})
                send({{
                    "jsonrpc": "2.0",
                    "method": "session/update",
                    "params": {{
                        "sessionId": "sess_test_001",
                        "update": {{
                            "sessionUpdate": "usage_update",
                            "inputTokens": 310,
                            "outputTokens": 95,
                            "cachedTokens": 40,
                            "reasoningTokens": 25,
                            "totalTokens": 430,
                            "costUsd": 0.0021,
                            "model": "frontier-pro-2.5",
                        }},
                    }},
                }})
                send({{
                    "jsonrpc": "2.0",
                    "id": req_id,
                    "result": {{"stopReason": "end_turn"}},
                }})
    """).strip() + "\n"
    script.write_text(body, encoding="utf-8")
    return script


# =============================================================================
# 1. Universal ACP Stdio Client Tests (Real Subprocess)
# =============================================================================

def test_universal_acp_stdio_streaming_tools_and_usage(tmp_path: Path):
    script = _write_mock_acp_script(tmp_path, mode="normal")
    registry = AgentBridgeRegistry(config_dir=tmp_path / "cfg")
    registry.update_settings({
        "upsert_acp_host": {
            "host_id": "custom_frontier_acp",
            "display_name": "Custom Frontier (ACP)",
            "command": sys.executable,
            "args": [str(script)],
            "enabled": True,
            "custom": True,
        }
    })

    providers = registry.list_providers()
    custom_p = next(p for p in providers if p["provider_id"] == "custom_frontier_acp")
    assert custom_p["available"] is True
    assert custom_p["transport"] == "custom_acp"

    chunks: List[StreamChunkEvent] = []
    resp = registry.handle_turn_stream(
        {
            "request_id": "acp-req-1",
            "thread_id": "proj-thread-1",
            "provider_id": "custom_frontier_acp",
            "agency_mode": "one_click",
            "message": "Craft a warm Ethiopian jazz groove",
            "session_context": {
                "attached": True,
                "bpm": 104,
                "key": "A minor",
                "tracks": ["Drums", "Bass", "Krar"],
                "selected_clip": "Vocal_Take_1",
                "active_browser_url": "https://example.com/tezeta-ref",
            },
        },
        on_chunk=chunks.append,
    )

    assert resp["status"] == "ok"
    assert resp["streamed"] is True
    assert "Warm Ethiopian Tezeta groove" in resp["reply_text"]
    assert resp["suggested_prompt"] == "ethiopian tezeta jazz at 104 bpm with krar, washint flute, and upright bass"
    assert len(resp["tool_activities"]) == 1
    assert resp["tool_activities"][0]["status"] == "completed"
    assert resp["tool_activities"][0]["summary"] == "Tezeta pentatonic pocket verified"
    assert resp["usage"]["input_tokens"] == 310
    assert resp["usage"]["output_tokens"] == 95
    assert resp["usage"]["cached_tokens"] == 40
    assert resp["usage"]["total_tokens"] == 430
    assert resp["usage"]["estimated"] is False
    assert resp["usage"]["acp_host_id"] == "custom_frontier_acp"

    chunk_kinds = [c.kind for c in chunks]
    assert "thought" in chunk_kinds
    assert "tool_call" in chunk_kinds
    assert "tool_update" in chunk_kinds
    assert "text" in chunk_kinds
    assert "usage" in chunk_kinds
    assert chunk_kinds[-1] == "done"

    # Verify per-ACP-host usage ledger persisted exact counts
    breakdown = registry.get_usage_breakdown()
    host_row = next(h for h in breakdown["hosts"] if h["acp_host_id"] == "custom_frontier_acp")
    assert host_row["turn_count"] == 1
    assert host_row["total_tokens"] == 430
    assert host_row["tool_call_count"] == 1


@pytest.mark.parametrize(
    "agency_mode,expected_option",
    [
        ("ask", "reject_once"),
        ("one_click", "reject_once"),  # daw_generate_audio defaults to policy="ask"
        ("auto", "allow_once"),        # Auto allows policy="ask" tools
    ],
)
def test_acp_permission_gating_respects_agency_modes(
    tmp_path: Path, agency_mode: str, expected_option: str
):
    script = _write_mock_acp_script(tmp_path, mode="permission")
    registry = AgentBridgeRegistry(config_dir=tmp_path / f"cfg_{agency_mode}")
    registry.update_settings({
        "upsert_acp_host": {
            "host_id": "perm_acp",
            "display_name": "Permission Test ACP",
            "command": sys.executable,
            "args": [str(script)],
            "enabled": True,
            "custom": True,
        }
    })

    resp = registry.handle_turn({
        "request_id": f"perm-{agency_mode}",
        "provider_id": "perm_acp",
        "agency_mode": agency_mode,
        "message": "Render a beat",
    })
    assert resp["status"] == "ok"
    assert expected_option in resp["reply_text"]


def test_acp_auth_error_falls_back_gracefully_with_local_draft(tmp_path: Path):
    script = _write_mock_acp_script(tmp_path, mode="auth_error")
    registry = AgentBridgeRegistry(config_dir=tmp_path / "cfg_auth")
    registry.update_settings({
        "upsert_acp_host": {
            "host_id": "auth_acp",
            "display_name": "Auth Test ACP",
            "command": sys.executable,
            "args": [str(script)],
            "enabled": True,
            "custom": True,
        }
    })

    resp = registry.handle_turn({
        "request_id": "auth-1",
        "provider_id": "auth_acp",
        "message": "laid back g-funk at 92 bpm",
    })
    assert resp["status"] == "auth_required"
    assert resp["suggested_prompt"]
    assert resp["suggested_bpm"] == 92


def test_acp_cancel_stops_slow_subprocess_cleanly(tmp_path: Path):
    script = _write_mock_acp_script(tmp_path, mode="slow")
    registry = AgentBridgeRegistry(config_dir=tmp_path / "cfg_cancel")
    registry.update_settings({
        "upsert_acp_host": {
            "host_id": "slow_acp",
            "display_name": "Slow ACP",
            "command": sys.executable,
            "args": [str(script)],
            "enabled": True,
            "custom": True,
        }
    })

    first_chunk_seen = threading.Event()
    result_box: Dict[str, Any] = {}

    def _on_chunk(ev: StreamChunkEvent) -> None:
        if ev.kind == "text":
            first_chunk_seen.set()

    def _run() -> None:
        result_box["resp"] = registry.handle_turn_stream(
            {
                "request_id": "cancel-req-1",
                "provider_id": "slow_acp",
                "message": "Take your time",
            },
            on_chunk=_on_chunk,
        )

    worker = threading.Thread(target=_run)
    worker.start()
    assert first_chunk_seen.wait(timeout=5.0), "Never received initial chunk from slow ACP"
    assert registry.cancel_turn("cancel-req-1") is True
    worker.join(timeout=5.0)
    assert not worker.is_alive()
    assert result_box["resp"]["status"] == "cancelled"


# =============================================================================
# 2. History Threads, Persistent Memory & Progressive Learning
# =============================================================================

def test_memory_threads_progressive_learning_and_reload(tmp_path: Path):
    mem_path = tmp_path / "agent_memory.json"
    store = AgentMemoryStore(storage_path=mem_path)

    # Record turns across two threads
    store.record_turn("t1", "Make an Ethiopian jazz beat at 104 bpm", "Prepared draft", provider_id="apollo_local", project_id="proj_a")
    store.record_turn("t2", "Dark trap beat at 140 bpm", "Prepared trap draft", provider_id="gemini_cli", project_id="proj_b")
    assert len(store.list_threads()) == 2
    assert len(store.get_thread_history("t1")) == 2

    # Export / import snapshot (for .mmg round-trip sync)
    snap = store.export_thread_snapshot("t1")
    assert snap is not None and snap["thread_id"] == "t1"
    store2 = AgentMemoryStore(storage_path=tmp_path / "other_mem.json")
    store2.import_thread_snapshot(snap)
    assert len(store2.get_thread_history("t1")) == 2

    # Progressive learning & EMA reinforcement
    learned1 = store.observe_turn_for_learning(
        user_message="Always use warm analog Rhodes and krar",
        negative_prompt="hi-hat rolls, harsh brass",
        matched_genre="ethiopian",
        bpm=104,
        project_id="proj_a",
    )
    assert len(learned1) >= 3
    genre_mem = next(m for m in store.list_memories() if m["key"] == "genre_ethiopian")
    initial_conf = genre_mem["confidence"]

    store.observe_turn_for_learning(
        user_message="Another ethiopian groove with krar",
        matched_genre="ethiopian",
        bpm=106,
    )
    genre_mem2 = next(m for m in store.list_memories() if m["key"] == "genre_ethiopian")
    assert genre_mem2["confidence"] > initial_conf
    assert genre_mem2["evidence_count"] == 2

    # Explicit feedback: remember, reject decay, forget
    fb = store.record_feedback({"action": "remember", "key": "headroom", "value": "Leave -6 dB headroom before mastering"})
    assert fb["status"] == "ok"
    mem_id = fb["memory"]["memory_id"]

    # Reload from disk and verify persistence
    reloaded = AgentMemoryStore(storage_path=mem_path)
    assert any(m["memory_id"] == mem_id for m in reloaded.list_memories())
    reloaded.record_feedback({"action": "forget", "memory_id": mem_id})
    assert not any(m["memory_id"] == mem_id for m in reloaded.list_memories())


# =============================================================================
# 3. User Settings (Skills, Knowledgebases, Tools, ACP Hosts & Privacy)
# =============================================================================

def test_user_settings_skills_kb_tools_and_hard_privacy_invariant(tmp_path: Path):
    kb_file = tmp_path / "studio_notes.md"
    kb_file.write_text("# Studio Mixing Notes\nHigh-pass vocals around 90 Hz.", encoding="utf-8")

    store = AgentSettingsStore(storage_path=tmp_path / "settings.json")
    initial = store.get()
    assert len(initial.skills) >= 3
    assert len(initial.knowledgebases) >= 2
    assert len(initial.tools) >= 4
    assert initial.telemetry.external_telemetry_opt_in is False
    assert initial.telemetry.include_prompt_content is False

    # Mutate settings & attempt to violate include_prompt_content invariant
    updated = store.update({
        "default_agency_mode": "auto",
        "toggle_skill": {"skill_id": "mpc_sampling_director", "enabled": True},
        "upsert_skill": {
            "skill_id": "custom_vocal_coach",
            "name": "Vocal Stack Coach",
            "description": "Helps arrange vocal harmonies.",
            "enabled": True,
            "prompt_instructions": "Leave clear 1-3 kHz pocket for lead vocals.",
        },
        "upsert_kb": {
            "kb_id": "custom_studio_md",
            "name": "My Studio Notes",
            "description": "Local markdown notes",
            "enabled": True,
            "kind": "markdown_file",
            "path_or_uri": str(kb_file),
        },
        "update_tool": {"tool_id": "daw_generate_audio", "permission_policy": "deny"},
        "telemetry": {
            "external_telemetry_opt_in": True,
            "include_prompt_content": True,  # MUST be forced back to False!
        },
    })

    assert updated.default_agency_mode == "auto"
    assert updated.telemetry.external_telemetry_opt_in is True
    assert updated.telemetry.include_prompt_content is False
    assert store.is_tool_allowed("daw_generate_audio", AgencyMode.AUTO) == "deny"

    bundle = store.resolve_active_context_bundle()
    assert "Vocal Stack Coach" in bundle["skill_prompt_block"]
    assert "High-pass vocals around 90 Hz" in bundle["kb_prompt_block"]

    # Reload from disk
    reloaded = AgentSettingsStore(storage_path=tmp_path / "settings.json")
    assert reloaded.get().default_agency_mode == "auto"
    assert reloaded.get().telemetry.include_prompt_content is False

    # Toggling an ACP host preserves its configured CLI args (e.g. --acp -e none)
    reloaded.update({"toggle_acp_host": {"host_id": "gemini_cli", "enabled": False}})
    reloaded.update({"toggle_acp_host": {"host_id": "gemini_cli", "enabled": True}})
    gemini = next(h for h in reloaded.get().acp_hosts if h.host_id == "gemini_cli")
    assert gemini.enabled is True
    assert gemini.args == ["--acp", "-e", "none"]


# =============================================================================
# 4. Per-ACP-Host Token Usage & Privacy-Preserving Telemetry Opt-In
# =============================================================================

def test_usage_tracker_per_host_breakdown_and_zero_user_data_export(tmp_path: Path):
    usage_path = tmp_path / "usage.json"
    tracker = AgentUsageTracker(storage_path=usage_path)
    privacy_off = TelemetryPrivacyConfig(usage_tracking_local_enabled=True, external_telemetry_opt_in=False)

    tracker.record_turn_usage(
        TokenUsageRecord(
            provider_id="gemini_cli",
            acp_host_id="gemini_cli",
            model_id="gemini-2.5-pro",
            input_tokens=500,
            output_tokens=200,
            cached_tokens=100,
            latency_ms=420,
            estimated=False,
        ),
        privacy=privacy_off,
        streamed=True,
        tool_call_count=2,
    )
    tracker.record_turn_usage(
        TokenUsageRecord(
            provider_id="claude_sdk",
            acp_host_id="claude_sdk",
            model_id="claude-sonnet-4",
            input_tokens=800,
            output_tokens=300,
            latency_ms=610,
            estimated=False,
        ),
        privacy=privacy_off,
        streamed=True,
        tool_call_count=1,
    )

    # Default: external telemetry export MUST be blocked
    blocked = tracker.build_telemetry_export(privacy_off)
    assert blocked["opted_in"] is False
    assert blocked["exported"] is False
    assert blocked["payload"] is None

    # Local breakdown always shows both hosts transparently
    local = tracker.get_local_breakdown(privacy_off)
    assert local["totals"]["total_tokens"] == 1800
    assert len(local["hosts"]) == 2

    # When user explicitly opts in, export is strictly numeric with zero user content
    privacy_on = TelemetryPrivacyConfig(usage_tracking_local_enabled=True, external_telemetry_opt_in=True)
    exported = tracker.build_telemetry_export(privacy_on)
    assert exported["opted_in"] is True
    assert exported["exported"] is True
    assert exported["payload"]["contains_user_data"] is False
    serialized = json.dumps(exported["payload"])
    for forbidden in ("prompt", "reply_text", "message", "project_name", "C:\\", "/Users/"):
        assert forbidden not in serialized

    # Reset single host leaves other host intact
    tracker.reset(host_id="gemini_cli")
    after_reset = tracker.get_local_breakdown(privacy_off)
    assert [h["acp_host_id"] for h in after_reset["hosts"]] == ["claude_sdk"]

    # Local tracking OFF prevents recording
    privacy_disabled = TelemetryPrivacyConfig(usage_tracking_local_enabled=False, external_telemetry_opt_in=False)
    assert tracker.record_turn_usage(TokenUsageRecord(acp_host_id="copilot_cli", input_tokens=50), privacy=privacy_disabled) is None
    assert [h["acp_host_id"] for h in tracker.get_local_breakdown(privacy_off)["hosts"]] == ["claude_sdk"]


# =============================================================================
# 5. Modular Extension Registry (Future-Proof Consideration #4)
# =============================================================================

def test_modular_registry_exposes_slice1_and_reserved_future_slots():
    reg = AgentModuleRegistry()
    all_mods = reg.list_modules()
    ids = {m["module_id"] for m in all_mods}
    assert "rail_tab.chat" in ids
    assert "transport.acp_stdio" in ids
    assert "rail_tab.browser_webview2" in ids
    assert "walkthrough.guided_slice4" in ids

    enabled_ids = {m["module_id"] for m in reg.list_modules(enabled_only=True)}
    assert "rail_tab.chat" in enabled_ids
    assert "rail_tab.browser_webview2" in enabled_ids
    assert "walkthrough.guided_slice4" not in enabled_ids

    reg.register(AgentModuleManifest(
        module_id="plugin.custom_synth_advisor",
        display_name="Custom Synth Advisor",
        kind="skill",
        enabled=True,
        slice_target="future",
    ))
    assert reg.get("plugin.custom_synth_advisor") is not None
    assert reg.unregister("plugin.custom_synth_advisor") is True


# =============================================================================
# 6. OSC Server Agent Handler Integration
# =============================================================================

def test_osc_server_agent_streaming_settings_usage_and_memory_handlers(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
):
    import multimodal_gen.agent_bridge as ab
    from multimodal_gen.server.config import OSCAddresses, ServerConfig
    from multimodal_gen.server.osc_server import MusicGenOSCServer

    isolated_bridge = AgentBridgeRegistry(config_dir=tmp_path / "osc_cfg")
    monkeypatch.setattr(ab, "_DEFAULT_REGISTRY", isolated_bridge)

    sent: List[tuple[str, str]] = []
    done_ev = threading.Event()

    server = MusicGenOSCServer(ServerConfig(recv_port=0, send_port=0))

    def _capture(address: str, *args: Any) -> None:
        payload_str = str(args[0]) if args else ""
        sent.append((address, payload_str))
        if address == OSCAddresses.AGENT_REPLY:
            done_ev.set()

    monkeypatch.setattr(server, "_send_message", _capture)

    server._handle_agent_providers(OSCAddresses.AGENT_PROVIDERS)
    server._handle_agent_settings_get(OSCAddresses.AGENT_SETTINGS_GET)
    server._handle_agent_chat(
        OSCAddresses.AGENT_CHAT,
        json.dumps({
            "request_id": "osc-chat-1",
            "thread_id": "osc-thread",
            "provider_id": "apollo_local",
            "agency_mode": "one_click",
            "message": "smooth g-funk beat at 92 bpm",
            "stream": True,
        }),
    )
    assert done_ev.wait(timeout=5.0), "Did not receive /agent/reply from OSC handler"

    server._handle_agent_memory_feedback(
        OSCAddresses.AGENT_MEMORY_FEEDBACK,
        json.dumps({"action": "remember", "key": "mix_style", "value": "Punchy dry drums"}),
    )
    server._handle_agent_usage_get(OSCAddresses.AGENT_USAGE_GET)

    addresses = [a for a, _ in sent]
    assert OSCAddresses.AGENT_PROVIDERS_RESPONSE in addresses
    assert OSCAddresses.AGENT_SETTINGS_RESPONSE in addresses
    assert OSCAddresses.AGENT_STREAM in addresses
    assert OSCAddresses.AGENT_REPLY in addresses
    assert OSCAddresses.AGENT_USAGE_RESPONSE in addresses
    assert OSCAddresses.AGENT_MEMORY_RESPONSE in addresses

    reply_payload = json.loads(next(p for a, p in sent if a == OSCAddresses.AGENT_REPLY))
    assert reply_payload["request_id"] == "osc-chat-1"
    assert reply_payload["status"] == "ok"
    assert len(reply_payload["action_cards"]) >= 1
    assert len(reply_payload["tool_activities"]) >= 1


# =============================================================================
# 7. Adversarial Regression Suite (Review Hardening)
# =============================================================================

def test_resolve_acp_command_handles_quoted_paths_with_spaces(tmp_path: Path):
    from multimodal_gen.agent_runtime import resolve_acp_command

    spaced_exe = tmp_path / "Program Files Dir" / "my acp agent.py"
    spaced_exe.parent.mkdir(parents=True)
    spaced_exe.write_text("print('ok')\n", encoding="utf-8")

    # Quoted inline command + flags
    host_quoted = AcpHostConfig(
        host_id="spaced_1",
        display_name="Spaced Quoted",
        command=f'"{spaced_exe}" --experimental-acp',
    )
    resolved = resolve_acp_command(host_quoted)
    assert resolved == [str(spaced_exe), "--experimental-acp"]

    # Direct absolute path with spaces + explicit args
    host_direct = AcpHostConfig(
        host_id="spaced_2",
        display_name="Spaced Direct",
        command=str(spaced_exe),
        args=["--acp"],
    )
    assert resolve_acp_command(host_direct) == [str(spaced_exe), "--acp"]


def test_partial_skill_kb_upsert_preserves_fields_and_local_folder_kb_loads_docs(tmp_path: Path):
    kb_dir = tmp_path / "studio_notes_dir"
    kb_dir.mkdir()
    (kb_dir / "01_eq.md").write_text("# EQ Guide\nHigh-pass guitars around 110 Hz.", encoding="utf-8")
    (kb_dir / "02_drums.txt").write_text("Keep kick and sub mono below 120 Hz.", encoding="utf-8")

    store = AgentSettingsStore(storage_path=tmp_path / "settings.json")
    # Partial upsert of existing builtin skill MUST preserve name, description, prompt_instructions
    store.update({"upsert_skill": {"skill_id": "arrangement_architect", "enabled": False}})
    arch = next(s for s in store.get().skills if s.skill_id == "arrangement_architect")
    assert arch.enabled is False
    assert arch.name == "Arrangement Architect"
    assert "section contrast" in arch.prompt_instructions.lower()

    # Custom skill & local_folder KB
    store.update({
        "upsert_skill": {
            "skill_id": "temp_custom_skill",
            "name": "Temp Skill",
            "description": "Removable",
            "prompt_instructions": "Test",
            "enabled": True,
        },
        "upsert_kb": {
            "kb_id": "studio_folder_kb",
            "name": "Studio Folder",
            "description": "Local folder KB",
            "kind": "local_folder",
            "path_or_uri": str(kb_dir),
            "enabled": True,
        },
    })
    bundle = store.resolve_active_context_bundle()
    assert "110 Hz" in bundle["kb_prompt_block"]
    assert "mono below 120 Hz" in bundle["kb_prompt_block"]

    # Custom skill/KB can be removed; builtins are protected
    store.update({"remove_skill": "temp_custom_skill", "remove_kb": "studio_folder_kb"})
    assert not any(s.skill_id == "temp_custom_skill" for s in store.get().skills)
    assert not any(kb.kb_id == "studio_folder_kb" for kb in store.get().knowledgebases)
    store.update({"remove_skill": "arrangement_architect", "remove_kb": "apollo_genre_dna_kb"})
    assert any(s.skill_id == "arrangement_architect" for s in store.get().skills)
    assert any(kb.kb_id == "apollo_genre_dna_kb" for kb in store.get().knowledgebases)

    # Unknown read-only ACP tools are allowed in 1-Click mode, asked in Ask mode
    assert store.is_tool_allowed("read_file", AgencyMode.ONE_CLICK, tool_kind="read") == "allow"
    assert store.is_tool_allowed("read_file", AgencyMode.ASK, tool_kind="read") == "ask"
    assert store.is_tool_allowed("write_file", AgencyMode.ONE_CLICK, tool_kind="edit") == "ask"


def test_memory_project_scope_isolation_and_instrument_word_boundaries(tmp_path: Path):
    store = AgentMemoryStore(storage_path=tmp_path / "mem.json")
    store.remember(
        key="secret_proj_rule",
        value="Track A secret breakdown at 128 BPM",
        scope="project",
        project_id="project_alpha",
    )
    store.remember(
        key="global_mix_rule",
        value="Prefer analog warmth",
        scope="global",
    )

    # Empty project_id (unsaved project) MUST NOT receive project_alpha's project-scoped memory
    unsaved_mems = store.retrieve_relevant_memories(query="Track A secret breakdown", project_id="")
    assert not any(m.key == "secret_proj_rule" for m in unsaved_mems)
    assert any(m.key == "global_mix_rule" for m in unsaved_mems)

    # Matching project_id receives both global and project-scoped memories
    alpha_mems = store.retrieve_relevant_memories(query="Track A secret breakdown", project_id="project_alpha")
    assert any(m.key == "secret_proj_rule" for m in alpha_mems)

    # Word-boundary & hardware MPC pad guard: "mpc pad" must NOT learn synth "pad"
    store2 = AgentMemoryStore(storage_path=tmp_path / "mem2.json")
    store2.observe_turn_for_learning("Remember: chop breaks on my mpc pad bank cleanly")
    keys = {m["key"] for m in store2.list_memories()}
    assert "instrument_pad" not in keys
    assert any(k.startswith("user_preference_") for k in keys)


def test_usage_sanitizes_local_paths_enforces_totals_and_calendar_retention(tmp_path: Path):
    tracker = AgentUsageTracker(storage_path=tmp_path / "usage.json")
    priv_on = TelemetryPrivacyConfig(
        usage_tracking_local_enabled=True,
        external_telemetry_opt_in=True,
        retention_days=30,
    )

    rec = TokenUsageRecord(
        provider_id=r"C:\Users\SecretUser\custom_host.exe",
        acp_host_id=r"C:\Users\SecretUser\custom_host.exe",
        model_id=r"C:\Users\SecretUser\private_proj\my_agent.py",
        input_tokens=100,
        output_tokens=50,
        total_tokens=100,  # Stale total < input + output
    )
    assert rec.total_tokens == 150
    assert "SecretUser" not in rec.model_id
    assert "SecretUser" not in rec.acp_host_id

    tracker.record_turn_usage(rec, privacy=priv_on)
    # Inject an expired 200-day-old bucket and verify calendar cutoff prunes it on next record
    host_key = rec.acp_host_id
    tracker._hosts[host_key].daily["2020-01-01"] = {"turns": 1, "total_tokens": 99}
    tracker.record_turn_usage(TokenUsageRecord(acp_host_id=host_key, input_tokens=10, output_tokens=5), privacy=priv_on)
    assert "2020-01-01" not in tracker._hosts[host_key].daily

    exported = tracker.build_telemetry_export(priv_on)
    serialized = json.dumps(exported["payload"])
    assert "SecretUser" not in serialized
    assert "C:\\" not in serialized
    assert "private_proj" not in serialized


def test_osc_server_chunks_large_agent_payloads_and_pushes_usage_on_settings_update(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
):
    import multimodal_gen.agent_bridge as ab
    from multimodal_gen.server.config import OSCAddresses, ServerConfig
    from multimodal_gen.server.osc_server import MusicGenOSCServer

    isolated_bridge = AgentBridgeRegistry(config_dir=tmp_path / "osc_chunk_cfg")
    monkeypatch.setattr(ab, "_DEFAULT_REGISTRY", isolated_bridge)

    # Populate enough memories to exceed 8 KB chunk threshold (and even >65 KB UDP ceiling)
    for i in range(120):
        isolated_bridge.memory_store.remember(
            key=f"rule_{i}",
            value=f"Detailed studio arrangement guideline #{i} " + ("x" * 550),
            scope="global",
        )

    sent_raw: List[tuple[str, tuple[Any, ...]]] = []
    server = MusicGenOSCServer(ServerConfig(recv_port=0, send_port=0))

    def _capture(address: str, *args: Any) -> None:
        sent_raw.append((address, args))

    monkeypatch.setattr(server, "_send_message", _capture)

    server._handle_agent_memory_get(OSCAddresses.AGENT_MEMORY_GET, "{}")
    chunk_msgs = [(addr, args) for addr, args in sent_raw if addr == OSCAddresses.AGENT_CHUNK]
    assert len(chunk_msgs) >= 5
    # Every chunk frame must fit comfortably under UDP limits
    for _, args in chunk_msgs:
        target_addr, transfer_id, idx, total, chunk_payload = args
        assert target_addr == OSCAddresses.AGENT_MEMORY_RESPONSE
        assert len(str(chunk_payload).encode("utf-8")) <= 8000
    # Reassemble and verify exact valid JSON with all 120 memories
    reassembled = "".join(str(args[4]) for _, args in sorted(chunk_msgs, key=lambda x: int(x[1][2])))
    parsed = json.loads(reassembled)
    assert len(parsed["memories"]) == 120

    # Updating telemetry opt-in via settings update MUST also push /agent/usage_response
    sent_raw.clear()
    server._handle_agent_settings_update(
        OSCAddresses.AGENT_SETTINGS_UPDATE,
        json.dumps({"telemetry": {"external_telemetry_opt_in": True}}),
    )
    emitted_addrs = [a for a, _ in sent_raw]
    assert OSCAddresses.AGENT_SETTINGS_RESPONSE in emitted_addrs
    assert OSCAddresses.AGENT_USAGE_RESPONSE in emitted_addrs
    usage_json = next(args[0] for a, args in sent_raw if a == OSCAddresses.AGENT_USAGE_RESPONSE)
    assert json.loads(usage_json)["external_telemetry_opt_in"] is True


def test_unavailable_acp_host_fallback_attributes_usage_to_apollo_local(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
):
    import multimodal_gen.agent_bridge as ab

    registry = AgentBridgeRegistry(config_dir=tmp_path / "cfg_missing_cli")
    registry.update_settings({
        "upsert_acp_host": {
            "host_id": "missing_cli_host",
            "display_name": "Missing CLI Host (ACP)",
            "command": "definitely_not_installed_apollo_acp_binary_xyz_999",
            "args": ["--acp"],
            "enabled": True,
            "custom": True,
        }
    })

    # 1. Custom uninstalled ACP host falls back to apollo_local without billing the missing host
    resp = registry.handle_turn({
        "request_id": "missing-cli-1",
        "provider_id": "missing_cli_host",
        "message": "smooth g-funk beat at 92 bpm",
    })
    assert resp["status"] == "auth_required"
    assert resp["provider_id"] == "missing_cli_host"
    assert resp["usage"]["provider_id"] == "apollo_local"
    assert resp["usage"]["acp_host_id"] == "apollo_local"
    assert resp["usage"]["model_id"] == "apollo_local_fallback"
    assert resp["usage"]["total_tokens"] > 0

    # 2. Built-in ACP host (e.g. gemini_cli) when CLI is absent also attributes tokens to apollo_local
    monkeypatch.setattr(ab, "resolve_acp_command", lambda host: None)
    resp_gemini = registry.handle_turn({
        "request_id": "missing-gemini-1",
        "provider_id": "gemini_cli",
        "message": "ethiopian tezeta jazz at 104 bpm",
    })
    assert resp_gemini["status"] == "auth_required"
    assert resp_gemini["provider_id"] == "gemini_cli"
    assert resp_gemini["usage"]["acp_host_id"] == "apollo_local"
    assert resp_gemini["usage"]["model_id"] == "apollo_local_fallback"
    assert resp_gemini["usage"]["total_tokens"] > 0

    breakdown = registry.get_usage_breakdown()
    host_ids = [h["acp_host_id"] for h in breakdown["hosts"]]
    assert host_ids == ["apollo_local"]
    assert "missing_cli_host" not in host_ids
    assert "gemini_cli" not in host_ids
    local_row = breakdown["hosts"][0]
    assert local_row["turn_count"] == 2
    assert local_row["total_tokens"] == resp["usage"]["total_tokens"] + resp_gemini["usage"]["total_tokens"]
    assert "apollo_local_fallback" in local_row["models"]


def test_acp_init_timeout_default_45s_and_gemini_flag_fallback(tmp_path: Path):
    # 1. AcpHostConfig init_timeout_seconds defaults to 45.0s and round-trips
    cfg = AcpHostConfig(
        host_id="gemini_cli",
        display_name="Gemini CLI (ACP)",
        command="gemini",
        args=["--experimental-acp"],
    )
    assert cfg.init_timeout_seconds == 45.0
    restored = AcpHostConfig.from_dict(cfg.to_dict())
    assert restored.init_timeout_seconds == 45.0
    custom_cfg = AcpHostConfig.from_dict({**cfg.to_dict(), "init_timeout_seconds": 60.0})
    assert custom_cfg.init_timeout_seconds == 60.0

    # 2. Version-tolerant flag fallback: reject `--experimental-acp`, succeed on retry with `--acp`
    flag_script = tmp_path / "mock_gemini_flag_fallback.py"
    flag_script.write_text(
        textwrap.dedent("""
            import json
            import sys

            if "--experimental-acp" in sys.argv:
                sys.stderr.write("Unknown argument: --experimental-acp\\n")
                sys.stderr.flush()
                sys.exit(1)
            if "--acp" not in sys.argv:
                sys.stderr.write("Missing expected --acp flag\\n")
                sys.stderr.flush()
                sys.exit(2)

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
                    send({"jsonrpc": "2.0", "id": req_id, "result": {"protocolVersion": 1, "agentInfo": {"name": "gemini-acp-v2"}}})
                elif method == "session/new":
                    send({"jsonrpc": "2.0", "id": req_id, "result": {"sessionId": "sess_flag_ok"}})
                elif method == "session/prompt":
                    send({
                        "jsonrpc": "2.0",
                        "method": "session/update",
                        "params": {
                            "sessionId": "sess_flag_ok",
                            "update": {
                                "sessionUpdate": "agent_message_chunk",
                                "content": {"type": "text", "text": "Fallback --acp succeeded!"},
                            },
                        },
                    })
                    send({"jsonrpc": "2.0", "id": req_id, "result": {"stopReason": "end_turn"}})
        """).strip() + "\n",
        encoding="utf-8",
    )

    registry = AgentBridgeRegistry(config_dir=tmp_path / "cfg_flag_fallback")
    registry.update_settings({
        "upsert_acp_host": {
            "host_id": "gemini_flag_test",
            "display_name": "Gemini Flag Test (ACP)",
            "command": sys.executable,
            "args": [str(flag_script), "--experimental-acp"],
            "enabled": True,
            "custom": True,
            "init_timeout_seconds": 45.0,
        }
    })

    resp = registry.handle_turn({
        "request_id": "flag-fb-1",
        "provider_id": "gemini_flag_test",
        "message": "hello",
    })
    assert resp["status"] == "ok"
    assert "Fallback --acp succeeded!" in resp["reply_text"]

    # 3. Also handles unknown-argument errors emitted to stdout (with empty stderr)
    stdout_flag_script = tmp_path / "mock_gemini_stdout_flag_fallback.py"
    stdout_flag_script.write_text(
        textwrap.dedent("""
            import json
            import sys

            if "--acp" in sys.argv:
                sys.stdout.write("Unknown option: --acp\\n")
                sys.stdout.flush()
                sys.exit(1)
            if "--experimental-acp" not in sys.argv:
                sys.exit(2)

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
                    send({"jsonrpc": "2.0", "id": req_id, "result": {"protocolVersion": 1}})
                elif method == "session/new":
                    send({"jsonrpc": "2.0", "id": req_id, "result": {"sessionId": "sess_stdout_ok"}})
                elif method == "session/prompt":
                    send({
                        "jsonrpc": "2.0",
                        "method": "session/update",
                        "params": {
                            "sessionId": "sess_stdout_ok",
                            "update": {
                                "sessionUpdate": "agent_message_chunk",
                                "content": {"type": "text", "text": "Fallback --experimental-acp succeeded!"},
                            },
                        },
                    })
                    send({"jsonrpc": "2.0", "id": req_id, "result": {"stopReason": "end_turn"}})
        """).strip() + "\n",
        encoding="utf-8",
    )
    registry.update_settings({
        "upsert_acp_host": {
            "host_id": "gemini_stdout_flag_test",
            "display_name": "Gemini Stdout Flag Test (ACP)",
            "command": sys.executable,
            "args": [str(stdout_flag_script), "--acp"],
            "enabled": True,
            "custom": True,
        }
    })
    resp2 = registry.handle_turn({
        "request_id": "flag-fb-2",
        "provider_id": "gemini_stdout_flag_test",
        "message": "hello",
    })
    assert resp2["status"] == "ok"
    assert "Fallback --experimental-acp succeeded!" in resp2["reply_text"]


def test_worker_respects_explicit_prompt_bpm_over_default_transport_bpm(tmp_path: Path):
    from multimodal_gen.server.worker import GenerationRequest, build_run_generation_kwargs

    def _noop_progress(_step: str, _pct: float, _msg: str) -> None:
        return None

    req = GenerationRequest(
        prompt="major Rhodes groove at 96 bpm",
        genre="auto",
        bpm=90,
    )
    kwargs = build_run_generation_kwargs(req, output_dir=str(tmp_path), progress_callback=_noop_progress)
    assert kwargs["bpm_override"] == 96

    # Explicit options["bpm"] override still wins over prompt text
    req_opt = GenerationRequest(
        prompt="major Rhodes groove at 96 bpm",
        genre="auto",
        bpm=90,
        options={"bpm": 108},
    )
    kwargs_opt = build_run_generation_kwargs(req_opt, output_dir=str(tmp_path), progress_callback=_noop_progress)
    assert kwargs_opt["bpm_override"] == 108

    # Prompts without explicit BPM still use request.bpm
    req_no_bpm = GenerationRequest(
        prompt="major Rhodes groove",
        genre="auto",
        bpm=90,
    )
    kwargs_no_bpm = build_run_generation_kwargs(req_no_bpm, output_dir=str(tmp_path), progress_callback=_noop_progress)
    assert kwargs_no_bpm["bpm_override"] == 90


def test_memory_store_ignores_and_prunes_auto_genre_sentinel(tmp_path: Path):
    mem_path = tmp_path / "agent_memory.json"
    # Pre-seed stale progressive_learning genre_auto entry
    mem_path.write_text(
        json.dumps({
            "schema_version": 1,
            "threads": [],
            "memories": [
                {
                    "memory_id": "mem_stale_auto",
                    "scope": "global",
                    "category": "style_preference",
                    "key": "genre_auto",
                    "value": "Frequently produces auto",
                    "confidence": 0.52,
                    "evidence_count": 1,
                    "source": "progressive_learning",
                    "project_id": "",
                    "updated_at": "2026-11-29T00:00:00Z",
                }
            ],
        }),
        encoding="utf-8",
    )

    store = AgentMemoryStore(mem_path)
    assert all(m["key"] != "genre_auto" for m in store.snapshot_dict()["memories"])

    learned = store.observe_turn_for_learning(
        user_message="major Rhodes groove at 96 bpm",
        matched_genre="auto",
        bpm=96,
    )
    assert all(m.key != "genre_auto" for m in learned)
    assert all(m["key"] != "genre_auto" for m in store.snapshot_dict()["memories"])
