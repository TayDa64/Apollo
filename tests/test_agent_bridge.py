"""Unit tests for the provider-agnostic Apollo Producer Agent Bridge."""

from multimodal_gen.agent_bridge import (
    AgentBridgeRegistry,
    AgentProviderAdapter,
    AgentTurnRequest,
    AgentTurnResponse,
    ApolloLocalAdapter,
)


def test_registry_lists_local_and_pluggable_frontier_providers():
    registry = AgentBridgeRegistry()
    providers = registry.list_providers()
    ids = [p["provider_id"] for p in providers]

    assert "apollo_local" in ids
    assert "claude_sdk" in ids
    assert "openai_codex" in ids
    assert "gemini_cli" in ids

    local_entry = next(p for p in providers if p["provider_id"] == "apollo_local")
    assert local_entry["available"] is True
    assert local_entry["auth_mode"] == "local"


def test_apollo_local_fresh_prompt_extracts_genre_and_bpm():
    registry = AgentBridgeRegistry()
    resp = registry.handle_turn({
        "request_id": "req-1",
        "provider_id": "apollo_local",
        "message": "smooth g-funk beat at 94 bpm with talkbox",
        "bars": 16,
    })

    assert resp["request_id"] == "req-1"
    assert resp["status"] == "ok"
    assert resp["suggested_action"] == "generate"
    assert resp["suggested_genre"] == "g_funk"
    assert resp["suggested_bpm"] == 94
    assert resp["suggested_bars"] == 16
    assert "g-funk" in resp["suggested_prompt"].lower()


def test_apollo_local_refinement_merges_active_prompt_and_negative():
    registry = AgentBridgeRegistry()
    resp = registry.handle_turn({
        "request_id": "req-2",
        "provider_id": "apollo_local",
        "mode": "refine",
        "active_prompt": "ethiopian jazz groove with krar and upright bass, 104 BPM",
        "message": "make it warmer, add washint flute, 96 bpm without hi-hat rolls",
        "bpm": 104,
    })

    assert resp["status"] == "ok"
    assert resp["suggested_action"] == "generate"
    assert resp["suggested_bpm"] == 96
    assert "krar" in resp["suggested_prompt"].lower()
    assert "washint" in resp["suggested_prompt"].lower()
    assert "hi-hat rolls" in resp["suggested_negative_prompt"].lower()


def test_apollo_local_answers_orchestration_question_with_suggestion():
    registry = AgentBridgeRegistry()
    resp = registry.handle_turn({
        "request_id": "req-3",
        "provider_id": "apollo_local",
        "message": "What instruments fit Ethiopian Eskista?",
    })

    assert resp["status"] == "ok"
    assert resp["suggested_genre"] == "eskista"
    assert "kebero" in resp["reply_text"].lower()
    assert resp["suggested_prompt"]


def test_frontier_stub_returns_auth_required_with_local_draft():
    registry = AgentBridgeRegistry()
    resp = registry.handle_turn({
        "request_id": "req-4",
        "provider_id": "claude_sdk",
        "message": "dark trap beat 140 bpm",
    })

    assert resp["status"] == "auth_required"
    assert resp["provider_id"] == "claude_sdk"
    assert resp["suggested_prompt"]
    assert "claude" in resp["reply_text"].lower()


def test_custom_adapter_registration():
    class MockAdapter(AgentProviderAdapter):
        provider_id = "mock_pro"
        display_name = "Mock Pro"
        auth_mode = "subscription_sdk"

        def is_available(self) -> bool:
            return True

        def status_detail(self) -> str:
            return "Signed in"

        def run_turn(self, request: AgentTurnRequest) -> AgentTurnResponse:
            return AgentTurnResponse(
                request_id=request.request_id,
                provider_id=self.provider_id,
                provider_name=self.display_name,
                reply_text=f"Echo: {request.message}",
                suggested_prompt=request.message,
                suggested_action="generate",
            )

    registry = AgentBridgeRegistry()
    registry.register(MockAdapter())
    resp = registry.handle_turn({
        "request_id": "req-5",
        "provider_id": "mock_pro",
        "message": "ambient synth pad",
    })
    assert resp["provider_id"] == "mock_pro"
    assert resp["reply_text"] == "Echo: ambient synth pad"


def test_apollo_local_conversational_questions_offline_emit_no_action_cards():
    registry = AgentBridgeRegistry()

    # 1. Date/time question even when active_prompt & mode='refine' are present (real DAW state after generation)
    resp_day = registry.handle_turn({
        "request_id": "conv-day",
        "provider_id": "apollo_local",
        "mode": "refine",
        "active_prompt": "smooth g-funk beat at 92 bpm",
        "bpm": 92,
        "genre": "g_funk",
        "message": "what day is it today?",
    })
    assert resp_day["status"] == "ok"
    assert resp_day["suggested_action"] == "none"
    assert resp_day["suggested_prompt"] == ""
    assert resp_day["suggested_bpm"] == 0
    assert resp_day["suggested_genre"] == ""
    assert resp_day["action_cards"] == []
    assert "today is" in resp_day["reply_text"].lower()

    # 2. Live session inspection question
    resp_bpm = registry.handle_turn({
        "request_id": "conv-bpm",
        "provider_id": "apollo_local",
        "mode": "refine",
        "active_prompt": "warm rhodes chords",
        "message": "what is my BPM?",
        "session_context": {
            "attached": True,
            "bpm": 87,
            "key": "C",
            "tracks": ["Drums", "Bass", "Rhodes", "Lead"],
        },
    })
    assert resp_bpm["status"] == "ok"
    assert resp_bpm["suggested_action"] == "none"
    assert resp_bpm["suggested_prompt"] == ""
    assert resp_bpm["suggested_bpm"] == 0
    assert resp_bpm["suggested_genre"] == ""
    assert resp_bpm["action_cards"] == []
    assert "87" in resp_bpm["reply_text"]

    # 3. Audio/mixing theory question
    resp_sc = registry.handle_turn({
        "request_id": "conv-sc",
        "provider_id": "apollo_local",
        "message": "how does sidechain compression work?",
    })
    assert resp_sc["status"] == "ok"
    assert resp_sc["suggested_action"] == "none"
    assert resp_sc["suggested_prompt"] == ""
    assert resp_sc["suggested_bpm"] == 0
    assert resp_sc["suggested_genre"] == ""
    assert resp_sc["action_cards"] == []
    assert "sidechain" in resp_sc["reply_text"].lower()


def test_apollo_local_gemma4_http_wiring_conversational_and_music():
    import io
    import json
    import urllib.error

    captured_payloads = []

    class _FakeResp:
        def __init__(self, body: dict):
            self._buf = io.BytesIO(json.dumps(body).encode("utf-8"))

        def read(self) -> bytes:
            return self._buf.read()

        def __enter__(self):
            return self

        def __exit__(self, *args):
            return False

    def _fake_urlopen(req, timeout=15.0):
        payload = json.loads(req.data.decode("utf-8"))
        captured_payloads.append(payload)
        user_msg = payload["messages"][-1]["content"].lower()
        if "what day" in user_msg:
            # Even if model accidentally appends a PROMPT line, conversational guardrail strips it
            content = "Today is Sunday, November 29, 2026.\nPROMPT: ignore me"
        else:
            content = (
                "Try a breezy West Coast groove with Moog bass and Rhodes chords.\n"
                "PROMPT: laid back west coast g-funk beat at 92 bpm with moog bass and warm rhodes"
            )
        return _FakeResp({
            "model": "gemma-4-e4b-it-q4",
            "choices": [{"message": {"role": "assistant", "content": content}}],
            "usage": {"prompt_tokens": 110, "completion_tokens": 42, "total_tokens": 152},
        })

    adapter = ApolloLocalAdapter(
        endpoint_url="http://127.0.0.1:8091",
        urlopen_fn=_fake_urlopen,
    )
    registry = AgentBridgeRegistry()
    registry.register(adapter)

    # Conversational turn via local Gemma 4
    conv_resp = registry.handle_turn({
        "request_id": "llm-conv-1",
        "provider_id": "apollo_local",
        "message": "what day is it today?",
        "session_context": {
            "attached": True,
            "bpm": 92,
            "key": "G minor",
            "tracks": ["Drums", "Moog Bass", "Rhodes"],
        },
    })
    assert conv_resp["status"] == "ok"
    assert "2026" in conv_resp["reply_text"]
    assert "PROMPT:" not in conv_resp["reply_text"]
    assert conv_resp["suggested_action"] == "none"
    assert conv_resp["suggested_prompt"] == ""
    assert conv_resp["suggested_bpm"] == 0
    assert conv_resp["suggested_genre"] == ""
    assert conv_resp["action_cards"] == []
    assert conv_resp["usage"]["model_id"] == "gemma-4-e4b-it-q4"
    assert conv_resp["usage"]["estimated"] is False

    # Verify system prompt injected date/time, Session Context, and enabled Skills/KB
    sys_prompt = captured_payloads[0]["messages"][0]["content"]
    assert "Current local date and time:" in sys_prompt
    assert "BPM=92" in sys_prompt
    assert "Key=G minor" in sys_prompt
    assert "Moog Bass" in sys_prompt
    assert "[Enabled Skills]" in sys_prompt
    assert "[Enabled Knowledgebases]" in sys_prompt

    # Music creation turn via local Gemma 4
    music_resp = registry.handle_turn({
        "request_id": "llm-music-1",
        "provider_id": "apollo_local",
        "message": "make a laid back west coast g-funk beat at 92 bpm",
    })
    assert music_resp["status"] == "ok"
    assert music_resp["suggested_action"] == "generate"
    assert music_resp["suggested_prompt"] == "laid back west coast g-funk beat at 92 bpm with moog bass and warm rhodes"
    assert music_resp["suggested_bpm"] == 92
    assert any(c["action_type"] == "generate" for c in music_resp["action_cards"])
    assert any(c["action_type"] == "set_bpm" for c in music_resp["action_cards"])

    # Graceful offline fallback when Gemma 4 endpoint errors out
    def _failing_urlopen(req, timeout=15.0):
        raise urllib.error.URLError("Connection refused")

    offline_adapter = ApolloLocalAdapter(
        endpoint_url="http://127.0.0.1:8091/v1/chat/completions",
        urlopen_fn=_failing_urlopen,
    )
    registry.register(offline_adapter)
    fallback_resp = registry.handle_turn({
        "request_id": "llm-offline-1",
        "provider_id": "apollo_local",
        "message": "what day is it today?",
    })
    assert fallback_resp["status"] == "ok"
    assert fallback_resp["suggested_action"] == "none"
    assert fallback_resp["action_cards"] == []
    assert "today is" in fallback_resp["reply_text"].lower()


def test_apollo_local_gemma4_sanitizes_control_tokens_markdown_prompt_and_400_retry():
    import io
    import json
    import urllib.error

    seen_bodies = []

    class _FakeResp:
        def __init__(self, body: dict):
            self._buf = io.BytesIO(json.dumps(body).encode("utf-8"))

        def read(self) -> bytes:
            return self._buf.read()

        def __enter__(self):
            return self

        def __exit__(self, *args):
            return False

    def _urlopen_gemma_quirks(req, timeout=15.0):
        payload = json.loads(req.data.decode("utf-8"))
        seen_bodies.append(payload)
        user_msg = payload["messages"][-1]["content"].lower()
        if "strict_server" in user_msg and "chat_template_kwargs" in payload:
            raise urllib.error.HTTPError(
                req.full_url, 400, "Bad Request", hdrs=None, fp=io.BytesIO(b"unknown field")  # type: ignore[arg-type]
            )
        if "strict_server" in user_msg:
            content = "Strict server OK!\n**PROMPT:** warm soul Rhodes groove at 105 BPM"
        elif "what bpm" in user_msg:
            content = "<|channel>thought\nchecking context<channel|>Your session is at 87 BPM (was 90).\n**PROMPT:** ignore me<|turn>user\nhi"
        else:
            content = (
                "<|tool_call>call:set_bpm{bpm:102}<tool_call|>"
                "Warm Rhodes pocket in C major.\n"
                "**PROMPT:** `warm C major soul groove at 102 BPM with Rhodes and Moog bass`\n"
                "<|turn>model\nextra"
            )
        return _FakeResp({
            "model": "gemma-4-e4b-it",
            "choices": [{"message": {"role": "assistant", "content": content}}],
        })

    adapter = ApolloLocalAdapter(endpoint_url="http://127.0.0.1:8091", urlopen_fn=_urlopen_gemma_quirks)
    registry = AgentBridgeRegistry()
    registry.register(adapter)

    # 1. Sends enable_thinking=False and stop tokens; strips Gemma 4 thought/turn tokens & markdown PROMPT
    conv = registry.handle_turn({
        "request_id": "g4-conv",
        "provider_id": "apollo_local",
        "message": "what bpm?",
        "session_context": {"attached": True, "bpm": 87, "reference_bpm": 90, "key": "C"},
    })
    assert seen_bodies[0]["chat_template_kwargs"] == {"enable_thinking": False}
    assert "<|turn>" in seen_bodies[0]["stop"]
    assert "BPM=87 (generated at 90)" in seen_bodies[0]["messages"][0]["content"]
    assert conv["suggested_action"] == "none"
    assert conv["action_cards"] == []
    assert "<|channel>" not in conv["reply_text"]
    assert "<|turn>" not in conv["reply_text"]
    assert "PROMPT:" not in conv["reply_text"]
    assert "87 BPM" in conv["reply_text"]

    # 2. Music turn strips <|tool_call> tags, extracts markdown **PROMPT:** `...`, and refreshes BPM to 102
    music = registry.handle_turn({
        "request_id": "g4-music",
        "provider_id": "apollo_local",
        "message": "make a chill piano loop",
    })
    assert music["suggested_action"] == "generate"
    assert music["suggested_genre"] != "trap_soul"
    assert music["suggested_prompt"] == "warm C major soul groove at 102 BPM with Rhodes and Moog bass"
    assert music["suggested_bpm"] == 102
    assert "<|tool_call>" not in music["reply_text"]
    assert "**PROMPT:**" not in music["reply_text"]

    # 3. Strict server returning HTTP 400 on chat_template_kwargs retries once without it and succeeds
    strict = registry.handle_turn({
        "request_id": "g4-strict",
        "provider_id": "apollo_local",
        "message": "make a strict_server groove",
    })
    assert strict["suggested_prompt"] == "warm soul Rhodes groove at 105 BPM"
    assert strict["suggested_bpm"] == 105
    assert "Strict server OK!" in strict["reply_text"]


def test_apollo_local_offline_greetings_terse_session_info_and_no_trap_soul_leak():
    registry = AgentBridgeRegistry()

    for casual in ("thank you so much!", "sounds awesome", "test", "testing 123"):
        r = registry.handle_turn({"provider_id": "apollo_local", "message": casual})
        assert r["suggested_action"] == "none", f"Expected conversational for {casual!r}"
        assert r["suggested_prompt"] == ""
        assert r["action_cards"] == []

    bpm_q = registry.handle_turn({
        "provider_id": "apollo_local",
        "message": "what bpm?",
        "session_context": {"attached": True, "bpm": 87, "reference_bpm": 90, "key": "C"},
    })
    assert bpm_q["suggested_action"] == "none"
    assert "87 BPM" in bpm_q["reply_text"]
    assert "90 BPM" in bpm_q["reply_text"]

    piano = registry.handle_turn({
        "provider_id": "apollo_local",
        "message": "make a chill piano loop",
    })
    assert piano["suggested_action"] == "generate"
    assert piano["suggested_genre"] != "trap_soul"
