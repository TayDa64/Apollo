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
