"""
Comprehensive P1 Providers, Secrets & ACP Auth tests for Apollo:
1. OS Credential Store (`InMemorySecretStore` + Win32 `WindowsCredentialStore` round-trip)
   and strict zero-secret-leak invariants across `agent_settings.json`, OSC, and usage logs
2. Pure-Python stdlib BYOK HTTPS streaming adapters (`ByokHttpAdapter`) against real local
   `http.server` SSE mock servers for all 4 presets:
   - `gemini_api` (`streamGenerateContent?alt=sse` + `usageMetadata`)
   - `anthropic_api` (`/v1/messages` SSE + `message_start`/`message_delta`)
   - `openai_api` (`/v1/chat/completions` SSE + `stream_options.include_usage`)
   - `openai_compatible` (optional API key + 400 retry without `stream_options` + cancel)
3. Missing-key & HTTP 401/403 fallback attribution to `apollo_local`
4. t3code-style Driver -> Instance Registry & legacy `agent_settings.json` upgrade
5. ACP Client P1: `env_overrides`, v2->v1 version negotiation, `probe()` with
   `_meta.terminal-auth` & `type=="terminal"`, `authenticate()` RPC, non-blocking
   `launch_terminal_login()`, and `auth_required`/`error` fallback token attribution
6. OSC server P1 routes (`/agent/provider/probe`, `/agent/provider/login`,
   `/agent/provider/key_set`, `/agent/provider/key_delete`, `/agent/registry/get`)
"""

from __future__ import annotations

from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import os
from pathlib import Path
import subprocess
import sys
import textwrap
import threading
import time
from typing import Any, Dict, List, Optional, Tuple
import uuid

import pytest

from multimodal_gen.agent_bridge import AgentBridgeRegistry
from multimodal_gen.agent_runtime import (
    AcpHostConfig,
    AcpStdioSession,
    AgentSettingsStore,
    ByokHttpAdapter,
    InMemorySecretStore,
    ProviderInstanceConfig,
    StreamChunkEvent,
    WindowsCredentialStore,
    clear_active_login_processes,
    default_terminal_login_command,
    is_login_terminal_active,
    launch_terminal_login,
    redact_secrets,
    strip_secret_fields,
)


# =============================================================================
# Local HTTP SSE Mock Server Fixture
# =============================================================================

class _MockByokServer:
    """Real local ThreadingHTTPServer serving SSE & probe endpoints for all 4 BYOK presets."""

    def __init__(self) -> None:
        self.received_requests: List[Dict[str, Any]] = []
        self.force_status: Optional[int] = None
        self.reject_stream_options: bool = False
        self.slow_stream_seconds: float = 0.0
        self.conversational_reply: str = "Today is Sunday, November 29, 2026.\nPROMPT: ignore me"
        self.music_reply: str = (
            "Warm Rhodes pocket with subtle swing.\n"
            "PROMPT: warm lofi rhodes groove at 84 bpm with dusty drums and upright bass"
        )

        outer = self

        class _Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, format: str, *args: Any) -> None:  # noqa: A002
                return None

            def _read_body(self) -> Dict[str, Any]:
                length = int(self.headers.get("Content-Length", "0") or "0")
                raw = self.rfile.read(length) if length > 0 else b""
                if not raw:
                    return {}
                try:
                    return json.loads(raw.decode("utf-8"))
                except json.JSONDecodeError:
                    return {}

            def _send_json(self, code: int, obj: Dict[str, Any]) -> None:
                data = json.dumps(obj).encode("utf-8")
                self.send_response(code)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(data)))
                self.end_headers()
                self.wfile.write(data)

            def _send_sse(self, events: List[str]) -> None:
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream; charset=utf-8")
                self.send_header("Cache-Control", "no-cache")
                self.send_header("Connection", "close")
                self.end_headers()
                for idx, ev in enumerate(events):
                    try:
                        self.wfile.write(ev.encode("utf-8"))
                        self.wfile.flush()
                    except OSError:
                        return
                    if outer.slow_stream_seconds > 0 and idx == 0:
                        time.sleep(outer.slow_stream_seconds)

            def do_GET(self) -> None:
                outer.received_requests.append({
                    "method": "GET",
                    "path": self.path,
                    "headers": {k.lower(): v for k, v in self.headers.items()},
                })
                if outer.force_status is not None:
                    self._send_json(outer.force_status, {"error": {"message": f"Forced HTTP {outer.force_status}"}})
                    return
                self._send_json(200, {"models": [{"id": "test-model"}]})

            def do_POST(self) -> None:
                body = self._read_body()
                headers_low = {k.lower(): v for k, v in self.headers.items()}
                outer.received_requests.append({
                    "method": "POST",
                    "path": self.path,
                    "headers": headers_low,
                    "body": body,
                })

                if outer.force_status is not None:
                    self._send_json(outer.force_status, {"error": {"message": f"Forced HTTP {outer.force_status}"}})
                    return

                # Decide conversational vs music reply based on prompt text
                body_str = json.dumps(body).lower()
                reply = outer.conversational_reply if "what day" in body_str else outer.music_reply
                mid = len(reply) // 2
                part1, part2 = reply[:mid], reply[mid:]

                # 1. Gemini AI Studio SSE
                if ":streamGenerateContent" in self.path:
                    ev1 = (
                        "data: "
                        + json.dumps({
                            "modelVersion": "gemini-2.5-flash-001",
                            "candidates": [{"content": {"parts": [{"text": part1}]}}],
                        })
                        + "\n\n"
                    )
                    ev2 = (
                        "data: "
                        + json.dumps({
                            "modelVersion": "gemini-2.5-flash-001",
                            "candidates": [{"content": {"parts": [{"text": part2}]}}],
                            "usageMetadata": {
                                "promptTokenCount": 120,
                                "candidatesTokenCount": 45,
                                "cachedContentTokenCount": 20,
                                "thoughtsTokenCount": 10,
                                "totalTokenCount": 175,
                            },
                        })
                        + "\n\n"
                    )
                    self._send_sse([ev1, ev2])
                    return

                # 2. Anthropic Messages SSE
                if self.path.endswith("/messages"):
                    events = [
                        "event: message_start\ndata: "
                        + json.dumps({
                            "type": "message_start",
                            "message": {
                                "model": "claude-sonnet-4-20250514",
                                "usage": {"input_tokens": 210, "cache_read_input_tokens": 30},
                            },
                        })
                        + "\n\n",
                        "event: content_block_delta\ndata: "
                        + json.dumps({
                            "type": "content_block_delta",
                            "delta": {"type": "text_delta", "text": part1},
                        })
                        + "\n\n",
                        "event: content_block_delta\ndata: "
                        + json.dumps({
                            "type": "content_block_delta",
                            "delta": {"type": "text_delta", "text": part2},
                        })
                        + "\n\n",
                        "event: message_delta\ndata: "
                        + json.dumps({
                            "type": "message_delta",
                            "usage": {"output_tokens": 64},
                        })
                        + "\n\n",
                    ]
                    self._send_sse(events)
                    return

                # 3. OpenAI / OpenAI-Compatible SSE
                if outer.reject_stream_options and "stream_options" in body:
                    self._send_json(400, {"error": {"message": "Unknown field stream_options"}})
                    return

                model_name = str(body.get("model") or "gpt-4.1-mini")
                events = [
                    "data: "
                    + json.dumps({
                        "model": model_name,
                        "choices": [{"delta": {"content": part1}}],
                    })
                    + "\n\n",
                    "data: "
                    + json.dumps({
                        "model": model_name,
                        "choices": [{"delta": {"content": part2}}],
                    })
                    + "\n\n",
                    "data: "
                    + json.dumps({
                        "model": model_name,
                        "choices": [],
                        "usage": {
                            "prompt_tokens": 150,
                            "completion_tokens": 55,
                            "total_tokens": 205,
                            "prompt_tokens_details": {"cached_tokens": 15},
                        },
                    })
                    + "\n\n",
                    "data: [DONE]\n\n",
                ]
                self._send_sse(events)

        self._httpd = ThreadingHTTPServer(("127.0.0.1", 0), _Handler)
        self.port = int(self._httpd.server_address[1])
        self.base_url = f"http://127.0.0.1:{self.port}"
        self._thread = threading.Thread(target=self._httpd.serve_forever, daemon=True)
        self._thread.start()

    def close(self) -> None:
        self._httpd.shutdown()
        self._httpd.server_close()


@pytest.fixture
def mock_byok_server():
    srv = _MockByokServer()
    try:
        yield srv
    finally:
        srv.close()


# =============================================================================
# 1. OS Credential Store & Zero-Secret-Leak Invariants
# =============================================================================

def test_secret_store_memory_env_fallback_and_redaction(monkeypatch: pytest.MonkeyPatch):
    store = InMemorySecretStore()
    monkeypatch.delenv("GEMINI_API_KEY", raising=False)
    monkeypatch.delenv("GOOGLE_API_KEY", raising=False)
    monkeypatch.delenv("ANTHROPIC_API_KEY", raising=False)
    monkeypatch.delenv("OPENAI_API_KEY", raising=False)
    monkeypatch.delenv("OPENROUTER_API_KEY", raising=False)

    assert store.resolve_api_key("gemini_api", "gemini_api") == (None, "")

    # Env fallback works when no credential is stored
    monkeypatch.setenv("GEMINI_API_KEY", "env-gemini-secret-12345")
    key, src = store.resolve_api_key("gemini_api", "gemini_api")
    assert key == "env-gemini-secret-12345"
    assert src == "env:GEMINI_API_KEY"

    # Stored credential takes precedence over env var
    store.set_secret("gemini_api", "credman-gemini-secret-99999")
    key2, src2 = store.resolve_api_key("gemini_api", "gemini_api")
    assert key2 == "credman-gemini-secret-99999"
    assert src2 == "memory"

    assert store.delete_secret("gemini_api") is True
    assert store.delete_secret("gemini_api") is False

    # OpenRouter env fallback triggers for openrouter URLs
    monkeypatch.setenv("OPENROUTER_API_KEY", "sk-or-test-888888")
    key_or, src_or = store.resolve_api_key(
        "my_or", "openai_compatible", base_url="https://openrouter.ai/api/v1"
    )
    assert key_or == "sk-or-test-888888"
    assert src_or == "env:OPENROUTER_API_KEY"

    # Strip & redact helpers
    cleaned = strip_secret_fields({"provider_id": "x", "api_key": "sk-secret", "model_id": "m"})
    assert "api_key" not in cleaned
    assert cleaned["model_id"] == "m"
    assert "sk-secret-value" not in redact_secrets("Auth failed for sk-secret-value!", ["sk-secret-value"])


@pytest.mark.skipif(os.name != "nt", reason="Win32 CredMan test only runs on Windows")
def test_windows_credential_store_round_trip_and_cleanup():
    store = WindowsCredentialStore()
    test_pid = f"__apollo_pytest_{uuid.uuid4().hex[:10]}"
    test_secret = f"sk-apollo-win32-roundtrip-{uuid.uuid4().hex[:8]}"
    try:
        assert store.get_secret(test_pid) is None
        store.set_secret(test_pid, test_secret)
        assert store.has_secret(test_pid) is True
        assert store.get_secret(test_pid) == test_secret
        assert store.delete_secret(test_pid) is True
        assert store.get_secret(test_pid) is None
    finally:
        store.delete_secret(test_pid)


def test_api_keys_never_written_to_settings_json_or_returned_in_payloads(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
):
    monkeypatch.delenv("GEMINI_API_KEY", raising=False)
    monkeypatch.delenv("GOOGLE_API_KEY", raising=False)
    secrets = InMemorySecretStore()
    cfg_dir = tmp_path / "sec_cfg"
    registry = AgentBridgeRegistry(config_dir=cfg_dir, secret_store=secrets)

    secret_val = "sk-SUPER-SECRET-NEVER-PERSIST-987654"
    registry.set_provider_api_key("gemini_api", secret_val)

    # Even if a caller maliciously includes `api_key` in a settings patch, it MUST be stripped!
    registry.update_settings({
        "upsert_provider_instance": {
            "provider_id": "custom_byok_test",
            "display_name": "Custom BYOK",
            "driver_kind": "byok_http",
            "provider_preset": "openai_api",
            "base_url": "https://api.openai.com/v1",
            "model_id": "gpt-4.1-mini",
            "api_key": secret_val,
        }
    })

    settings_file = cfg_dir / "agent_settings.json"
    assert settings_file.exists()
    raw_disk = settings_file.read_text(encoding="utf-8")
    assert secret_val not in raw_disk

    settings_resp_json = json.dumps(registry.get_settings())
    providers_resp_json = json.dumps(registry.list_providers())
    assert secret_val not in settings_resp_json
    assert secret_val not in providers_resp_json

    # Metadata reflects `has_api_key=True` for gemini_api without leaking key
    gem_provider = next(p for p in registry.list_providers() if p["provider_id"] == "gemini_api")
    assert gem_provider["has_api_key"] is True
    assert gem_provider["auth_status"] == "ready"


# =============================================================================
# 2. BYOK Direct HTTP Streaming Adapters (All 4 Presets + Fallback + Cancel)
# =============================================================================

@pytest.mark.parametrize(
    "preset,provider_id,model_id,expected_header,expected_in_tok,expected_out_tok",
    [
        ("gemini_api", "gemini_api", "gemini-2.5-flash", "x-goog-api-key", 120, 45),
        ("anthropic_api", "anthropic_api", "claude-sonnet-4-20250514", "x-api-key", 210, 64),
        ("openai_api", "openai_api", "gpt-4.1-mini", "authorization", 150, 55),
        ("openai_compatible", "remote_gemma_26b", "gemma4:26b", "", 150, 55),
    ],
)
def test_byok_http_all_four_presets_stream_usage_and_prompt_extraction(
    tmp_path: Path,
    mock_byok_server: _MockByokServer,
    monkeypatch: pytest.MonkeyPatch,
    preset: str,
    provider_id: str,
    model_id: str,
    expected_header: str,
    expected_in_tok: int,
    expected_out_tok: int,
):
    for var in ("GEMINI_API_KEY", "GOOGLE_API_KEY", "ANTHROPIC_API_KEY", "OPENAI_API_KEY", "OPENROUTER_API_KEY"):
        monkeypatch.delenv(var, raising=False)

    secrets = InMemorySecretStore()
    registry = AgentBridgeRegistry(config_dir=tmp_path / f"cfg_{preset}", secret_store=secrets)
    registry.update_settings({
        "upsert_provider_instance": {
            "provider_id": provider_id,
            "driver_kind": "byok_http",
            "provider_preset": preset,
            "base_url": mock_byok_server.base_url + ("/v1" if preset in ("openai_api", "openai_compatible") else ""),
            "model_id": model_id,
            "requires_api_key": (preset != "openai_compatible"),
        }
    })
    if preset != "openai_compatible":
        registry.set_provider_api_key(provider_id, f"test-key-{preset}-123456")

    # Probe succeeds with latency_ms
    probe_res = registry.probe_provider(provider_id)
    assert probe_res["available"] is True
    assert probe_res["auth_status"] == "ready"
    assert probe_res["driver_kind"] == "byok_http"

    # Music turn streams chunks, extracts PROMPT:, and attributes usage to this provider
    chunks: List[StreamChunkEvent] = []
    music_resp = registry.handle_turn_stream(
        {
            "request_id": f"byok-music-{preset}",
            "provider_id": provider_id,
            "message": "make a warm lofi rhodes beat at 84 bpm",
        },
        on_chunk=chunks.append,
    )
    assert music_resp["status"] == "ok"
    assert music_resp["fallback_used"] is False
    assert music_resp["actual_provider_id"] == provider_id
    assert music_resp["suggested_action"] == "generate"
    assert "warm lofi rhodes groove at 84 bpm" in music_resp["suggested_prompt"]
    assert "PROMPT:" not in music_resp["reply_text"]
    assert music_resp["usage"]["acp_host_id"] == provider_id
    assert music_resp["usage"]["input_tokens"] == expected_in_tok
    assert music_resp["usage"]["output_tokens"] == expected_out_tok
    assert music_resp["usage"]["estimated"] is False
    assert any(c.kind == "text" for c in chunks)
    assert chunks[-1].kind == "done"

    # Verify API key passed strictly in header (never in URL query!)
    post_reqs = [r for r in mock_byok_server.received_requests if r["method"] == "POST"]
    assert post_reqs
    last_post = post_reqs[-1]
    assert "key=" not in last_post["path"]
    if expected_header:
        assert expected_header in last_post["headers"]
        assert f"test-key-{preset}-123456" in last_post["headers"][expected_header]

    # Conversational turn strips PROMPT: and emits zero action cards
    conv_resp = registry.handle_turn({
        "request_id": f"byok-conv-{preset}",
        "provider_id": provider_id,
        "message": "what day is it today?",
    })
    assert conv_resp["status"] == "ok"
    assert conv_resp["suggested_action"] == "none"
    assert conv_resp["suggested_prompt"] == ""
    assert conv_resp["action_cards"] == []
    assert "PROMPT:" not in conv_resp["reply_text"]
    assert "2026" in conv_resp["reply_text"]


def test_byok_missing_key_401_fallback_and_stream_options_retry_and_cancel(
    tmp_path: Path,
    mock_byok_server: _MockByokServer,
    monkeypatch: pytest.MonkeyPatch,
):
    for var in ("GEMINI_API_KEY", "GOOGLE_API_KEY", "ANTHROPIC_API_KEY", "OPENAI_API_KEY", "OPENROUTER_API_KEY"):
        monkeypatch.delenv(var, raising=False)

    secrets = InMemorySecretStore()
    registry = AgentBridgeRegistry(config_dir=tmp_path / "cfg_fb", secret_store=secrets)
    registry.update_settings({
        "upsert_provider_instance": {
            "provider_id": "gemini_api",
            "base_url": mock_byok_server.base_url,
            "model_id": "gemini-2.5-flash",
        },
        "upsert_provider_instance_ignored": {},
    })

    # 1. Missing API key -> falls back cleanly to apollo_local with accurate attribution
    missing_resp = registry.handle_turn({
        "request_id": "fb-missing-key",
        "provider_id": "gemini_api",
        "message": "smooth g-funk beat at 92 bpm",
    })
    assert missing_resp["status"] == "auth_required"
    assert missing_resp["provider_id"] == "gemini_api"
    assert missing_resp["actual_provider_id"] == "apollo_local"
    assert missing_resp["actual_model_id"] == "apollo_local_fallback"
    assert missing_resp["fallback_used"] is True
    assert "missing api key" in missing_resp["fallback_reason"].lower()
    assert missing_resp["auth_methods"] and missing_resp["auth_methods"][0]["kind"] == "api_key"
    assert missing_resp["usage"]["acp_host_id"] == "apollo_local"

    # Usage ledger charged apollo_local, NOT gemini_api
    hosts = [h["acp_host_id"] for h in registry.get_usage_breakdown()["hosts"]]
    assert hosts == ["apollo_local"]

    # 2. HTTP 401 -> auth_required fallback to apollo_local & secret redacted from error
    bad_key = "sk-bad-gemini-secret-xyz987"
    registry.set_provider_api_key("gemini_api", bad_key)
    mock_byok_server.force_status = 401
    unauth_resp = registry.handle_turn({
        "request_id": "fb-401",
        "provider_id": "gemini_api",
        "message": "dark trap beat at 140 bpm",
    })
    assert unauth_resp["status"] == "auth_required"
    assert unauth_resp["actual_provider_id"] == "apollo_local"
    assert unauth_resp["fallback_used"] is True
    assert unauth_resp["usage"]["acp_host_id"] == "apollo_local"
    assert bad_key not in json.dumps(unauth_resp)

    probe_401 = registry.probe_provider("gemini_api")
    assert probe_401["available"] is False
    assert probe_401["auth_status"] == "auth_required"

    # 3. OpenAI-compatible 400 retry without stream_options succeeds
    mock_byok_server.force_status = None
    mock_byok_server.reject_stream_options = True
    registry.update_settings({
        "upsert_provider_instance": {
            "provider_id": "remote_gemma_26b",
            "base_url": mock_byok_server.base_url + "/v1",
            "model_id": "gemma4:26b",
            "requires_api_key": False,
        }
    })
    retry_resp = registry.handle_turn({
        "request_id": "retry-no-stream-opts",
        "provider_id": "remote_gemma_26b",
        "message": "make a chill lofi rhodes beat at 84 bpm",
    })
    assert retry_resp["status"] == "ok"
    assert retry_resp["actual_provider_id"] == "remote_gemma_26b"
    assert retry_resp["fallback_used"] is False

    # 4. Cooperative cancellation interrupts slow SSE stream
    mock_byok_server.reject_stream_options = False
    mock_byok_server.slow_stream_seconds = 6.0
    first_chunk = threading.Event()
    box: Dict[str, Any] = {}

    def _on_chunk(ev: StreamChunkEvent) -> None:
        if ev.kind == "text":
            first_chunk.set()

    def _run_slow() -> None:
        box["resp"] = registry.handle_turn_stream(
            {
                "request_id": "byok-cancel-1",
                "provider_id": "remote_gemma_26b",
                "message": "make a lofi beat",
            },
            on_chunk=_on_chunk,
        )

    t = threading.Thread(target=_run_slow)
    t.start()
    assert first_chunk.wait(timeout=4.0)
    assert registry.cancel_turn("byok-cancel-1") is True
    t.join(timeout=4.0)
    assert not t.is_alive()
    assert box["resp"]["status"] == "cancelled"


# =============================================================================
# 3. Legacy agent_settings.json Upgrade & Multi-Account Provider Instances
# =============================================================================

def test_legacy_settings_upgrade_and_multi_account_provider_instances(tmp_path: Path):
    settings_path = tmp_path / "agent_settings.json"
    # Simulate a pre-P1 settings file with NO `provider_instances` key
    settings_path.write_text(
        json.dumps({
            "schema_version": 1,
            "default_provider_id": "apollo_local",
            "acp_hosts": [
                {
                    "host_id": "gemini_cli",
                    "display_name": "Gemini CLI (ACP)",
                    "command": "gemini",
                    "args": ["--experimental-acp"],
                    "enabled": True,
                    "custom": False,
                }
            ],
        }),
        encoding="utf-8",
    )

    store = AgentSettingsStore(settings_path)
    loaded = store.get()
    inst_ids = {p.provider_id for p in loaded.provider_instances}
    # Upgraded seamlessly to include built-in BYOK + preserved ACP host
    assert {"gemini_api", "anthropic_api", "openai_api", "remote_gemma_26b", "gemini_cli"}.issubset(inst_ids)

    # Add a second Gemini CLI account with isolated env_overrides
    store.update({
        "upsert_provider_instance": {
            "provider_id": "gemini_cli_work",
            "display_name": "Gemini CLI Work (ACP)",
            "driver_kind": "acp_stdio",
            "command": "gemini",
            "args": ["--experimental-acp"],
            "env_overrides": {"GEMINI_CONFIG_DIR": r"C:\Users\demo\.gemini-work"},
            "custom": True,
        }
    })
    updated = store.get()
    work_host = next(h for h in updated.acp_hosts if h.host_id == "gemini_cli_work")
    assert work_host.env_overrides["GEMINI_CONFIG_DIR"] == r"C:\Users\demo\.gemini-work"

    # Toggle and remove custom instance; built-ins stay protected
    store.update({"toggle_provider_instance": {"provider_id": "gemini_cli_work", "enabled": False}})
    assert next(h for h in store.get().acp_hosts if h.host_id == "gemini_cli_work").enabled is False

    store.update({"remove_provider_instance": "gemini_cli_work"})
    assert not any(p.provider_id == "gemini_cli_work" for p in store.get().provider_instances)
    assert not any(h.host_id == "gemini_cli_work" for h in store.get().acp_hosts)

    store.update({"remove_provider_instance": "gemini_api"})
    assert any(p.provider_id == "gemini_api" for p in store.get().provider_instances)


# =============================================================================
# 4. ACP P1: env_overrides, v2->v1 Negotiation, Probe, Auth, Terminal Login & Fallback
# =============================================================================

def _write_p1_mock_acp_script(tmp_path: Path, mode: str) -> Path:
    script = tmp_path / f"mock_p1_acp_{mode}.py"
    body = textwrap.dedent(f"""
        import json
        import os
        import sys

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
            params = msg.get("params") or {{}}

            if method == "initialize":
                pv = params.get("protocolVersion", 1)
                if MODE == "strict_v1" and pv == 2:
                    send({{
                        "jsonrpc": "2.0",
                        "id": req_id,
                        "error": {{"code": -32602, "message": "Unsupported protocolVersion 2; please use 1"}},
                    }})
                    continue
                auth_methods = []
                if MODE == "terminal_auth":
                    auth_methods = [
                        {{
                            "id": "copilot-login",
                            "name": "GitHub Login",
                            "description": "Sign in via Copilot CLI",
                            "_meta": {{"terminal-auth": {{"command": "copilot", "args": ["login"]}}}},
                        }},
                        {{
                            "id": "alt-term",
                            "name": "Alt Terminal",
                            "type": "terminal",
                            "command": "gemini",
                            "args": [],
                        }},
                    ]
                elif MODE == "agent_auth":
                    auth_methods = [
                        {{"id": "oauth_browser", "name": "Browser OAuth", "description": "Sign in with browser"}},
                    ]
                send({{
                    "jsonrpc": "2.0",
                    "id": req_id,
                    "result": {{
                        "protocolVersion": 1,
                        "agentInfo": {{"name": f"mock-acp-{{MODE}}", "version": "1.2.3"}},
                        "authMethods": auth_methods,
                    }},
                }})
            elif method == "authenticate":
                if MODE == "agent_auth" and params.get("methodId") == "oauth_browser":
                    send({{"jsonrpc": "2.0", "id": req_id, "result": {{"authenticated": True}}}})
                else:
                    send({{"jsonrpc": "2.0", "id": req_id, "error": {{"code": -32001, "message": "Auth rejected"}}}})
            elif method == "session/new":
                if MODE in ("terminal_auth", "agent_auth"):
                    send({{
                        "jsonrpc": "2.0",
                        "id": req_id,
                        "error": {{"code": -32001, "message": "Authentication required: please sign in"}},
                    }})
                elif MODE == "runtime_error":
                    send({{
                        "jsonrpc": "2.0",
                        "id": req_id,
                        "error": {{"code": -32000, "message": "Internal agent crash"}},
                    }})
                else:
                    send({{"jsonrpc": "2.0", "id": req_id, "result": {{"sessionId": "sess_p1_ok"}}}})
            elif method == "session/prompt":
                env_val = os.environ.get("GEMINI_CONFIG_DIR", "unset")
                send({{
                    "jsonrpc": "2.0",
                    "method": "session/update",
                    "params": {{
                        "sessionId": "sess_p1_ok",
                        "update": {{
                            "sessionUpdate": "agent_message_chunk",
                            "content": {{"type": "text", "text": f"Negotiated OK! env={{env_val}}"}},
                        }},
                    }},
                }})
                send({{"jsonrpc": "2.0", "id": req_id, "result": {{"stopReason": "end_turn"}}}})
    """).strip() + "\n"
    script.write_text(body, encoding="utf-8")
    return script


def test_acp_v2_to_v1_negotiation_and_env_overrides(tmp_path: Path):
    script = _write_p1_mock_acp_script(tmp_path, "strict_v1")
    registry = AgentBridgeRegistry(config_dir=tmp_path / "cfg_v1")
    registry.update_settings({
        "upsert_provider_instance": {
            "provider_id": "strict_v1_acp",
            "display_name": "Strict V1 ACP",
            "driver_kind": "acp_stdio",
            "command": sys.executable,
            "args": [str(script)],
            "env_overrides": {"GEMINI_CONFIG_DIR": "/tmp/custom_profile_42"},
            "custom": True,
        }
    })

    probe = registry.probe_provider("strict_v1_acp")
    assert probe["available"] is True
    assert probe["auth_status"] == "ready"
    assert probe["model_id"] == "mock-acp-strict_v1"
    assert "ACP v1" in probe["status_detail"]

    resp = registry.handle_turn({
        "request_id": "v1-env-1",
        "provider_id": "strict_v1_acp",
        "message": "hello",
    })
    assert resp["status"] == "ok"
    assert resp["fallback_used"] is False
    assert resp["actual_provider_id"] == "strict_v1_acp"
    assert "/tmp/custom_profile_42" in resp["reply_text"]


def test_acp_probe_terminal_auth_authenticate_rpc_and_fallback_attribution(tmp_path: Path):
    term_script = _write_p1_mock_acp_script(tmp_path, "terminal_auth")
    agent_script = _write_p1_mock_acp_script(tmp_path, "agent_auth")
    err_script = _write_p1_mock_acp_script(tmp_path, "runtime_error")

    registry = AgentBridgeRegistry(config_dir=tmp_path / "cfg_acp_auth")
    registry.update_settings({
        "upsert_provider_instance": {
            "provider_id": "term_acp",
            "display_name": "Terminal Auth ACP",
            "driver_kind": "acp_stdio",
            "command": sys.executable,
            "args": [str(term_script)],
            "custom": True,
        },
    })
    registry.update_settings({
        "upsert_provider_instance": {
            "provider_id": "agent_auth_acp",
            "display_name": "Agent Auth ACP",
            "driver_kind": "acp_stdio",
            "command": sys.executable,
            "args": [str(agent_script)],
            "custom": True,
        },
    })
    registry.update_settings({
        "upsert_provider_instance": {
            "provider_id": "err_acp",
            "display_name": "Error ACP",
            "driver_kind": "acp_stdio",
            "command": sys.executable,
            "args": [str(err_script)],
            "custom": True,
        },
    })

    # 1. Probe detects `_meta.terminal-auth` and `type=="terminal"` cleanly
    probe = registry.probe_provider("term_acp")
    assert probe["available"] is False
    assert probe["auth_status"] == "auth_required"
    assert len(probe["auth_methods"]) == 2
    assert probe["auth_methods"][0]["kind"] == "terminal"
    assert probe["auth_methods"][0]["command"] == "copilot"
    assert probe["auth_methods"][0]["args"] == ["login"]
    assert probe["auth_methods"][1]["kind"] == "terminal"
    assert probe["auth_methods"][1]["command"] == "gemini"

    # 2. Agent `authenticate` RPC succeeds through `login_provider`
    login_res = registry.login_provider("agent_auth_acp", method_id="oauth_browser")
    assert login_res["status"] == "authenticated"
    assert login_res["provider_id"] == "agent_auth_acp"

    # 3. Non-blocking terminal login launcher passes CREATE_NEW_CONSOLE & env_overrides
    spawned: List[Tuple[List[str], Dict[str, Any]]] = []

    def _fake_popen(cmd: List[str], **kwargs: Any) -> Any:
        spawned.append((cmd, kwargs))
        return None

    host = AcpHostConfig(
        host_id="term_host",
        display_name="Term Host",
        command=sys.executable,
        env_overrides={"GEMINI_CONFIG_DIR": r"C:\temp\gemini_alt"},
    )
    term_res = launch_terminal_login(
        host,
        method={"id": "term_1", "kind": "terminal", "command": sys.executable, "args": ["--version"]},
        popen_fn=_fake_popen,
    )
    assert term_res["status"] == "launched_terminal"
    assert len(spawned) == 1
    cmd_vec, popen_kw = spawned[0]
    assert sys.executable in cmd_vec
    assert popen_kw["env"]["GEMINI_CONFIG_DIR"] == r"C:\temp\gemini_alt"
    if os.name == "nt":
        assert popen_kw["creationflags"] == int(getattr(subprocess, "CREATE_NEW_CONSOLE", 0x00000010))

    # 4. Fallback on BOTH `auth_required` AND `error` attributes usage strictly to `apollo_local`
    auth_fb = registry.handle_turn({
        "request_id": "acp-fb-auth",
        "provider_id": "term_acp",
        "message": "smooth g-funk beat at 92 bpm",
    })
    assert auth_fb["status"] == "auth_required"
    assert auth_fb["provider_id"] == "term_acp"
    assert auth_fb["actual_provider_id"] == "apollo_local"
    assert auth_fb["actual_model_id"] == "apollo_local_fallback"
    assert auth_fb["fallback_used"] is True
    assert auth_fb["fallback_reason"]
    assert len(auth_fb["auth_methods"]) == 2
    assert auth_fb["usage"]["acp_host_id"] == "apollo_local"
    assert auth_fb["usage"]["model_id"] == "apollo_local_fallback"

    err_fb = registry.handle_turn({
        "request_id": "acp-fb-err",
        "provider_id": "err_acp",
        "message": "dark trap beat at 140 bpm",
    })
    assert err_fb["status"] == "error"
    assert err_fb["actual_provider_id"] == "apollo_local"
    assert err_fb["actual_model_id"] == "apollo_local_fallback"
    assert err_fb["fallback_used"] is True
    assert err_fb["usage"]["acp_host_id"] == "apollo_local"

    breakdown = registry.get_usage_breakdown()
    host_ids = [h["acp_host_id"] for h in breakdown["hosts"]]
    assert host_ids == ["apollo_local"]
    assert breakdown["hosts"][0]["turn_count"] == 2


# =============================================================================
# 5. OSC Server P1 Routes
# =============================================================================

def test_osc_server_p1_provider_probe_login_keys_and_registry(
    tmp_path: Path,
    mock_byok_server: _MockByokServer,
    monkeypatch: pytest.MonkeyPatch,
):
    import multimodal_gen.agent_bridge as ab
    from multimodal_gen.server.config import OSCAddresses, ServerConfig
    from multimodal_gen.server.osc_server import MusicGenOSCServer

    for var in ("GEMINI_API_KEY", "GOOGLE_API_KEY", "ANTHROPIC_API_KEY", "OPENAI_API_KEY", "OPENROUTER_API_KEY"):
        monkeypatch.delenv(var, raising=False)

    secrets = InMemorySecretStore()
    isolated = AgentBridgeRegistry(config_dir=tmp_path / "osc_p1_cfg", secret_store=secrets)
    isolated.update_settings({
        "upsert_provider_instance": {
            "provider_id": "gemini_api",
            "base_url": mock_byok_server.base_url,
            "model_id": "gemini-2.5-flash",
        }
    })
    monkeypatch.setattr(ab, "_DEFAULT_REGISTRY", isolated)

    sent: List[Tuple[str, Tuple[Any, ...]]] = []
    probe_done = threading.Event()
    login_done = threading.Event()

    server = MusicGenOSCServer(ServerConfig(recv_port=0, send_port=0))

    def _capture(address: str, *args: Any) -> None:
        sent.append((address, args))
        if address == OSCAddresses.AGENT_PROVIDER_PROBE_RESPONSE:
            probe_done.set()
        if address == OSCAddresses.AGENT_PROVIDER_LOGIN_RESPONSE:
            login_done.set()

    monkeypatch.setattr(server, "_send_message", _capture)

    # 1. /agent/registry/get -> /agent/registry_response
    server._handle_agent_registry_get(OSCAddresses.AGENT_REGISTRY_GET, "{}")
    reg_payload = json.loads(next(str(args[0]) for addr, args in sent if addr == OSCAddresses.AGENT_REGISTRY_RESPONSE))
    assert reg_payload["schema_version"] == 1
    assert len(reg_payload["entries"]) >= 8
    entry_keys = {
        "registry_id", "display_name", "driver_kind", "provider_preset",
        "command", "args", "base_url", "default_model", "auth_hint", "description", "installed",
    }
    assert entry_keys.issubset(set(reg_payload["entries"][0].keys()))

    # 2. /agent/provider/key_set stores secret (NEVER echoed!) and pushes settings + providers
    secret_tok = "sk-osc-secret-key-never-echo-555"
    sent.clear()
    server._handle_agent_provider_key_set(
        OSCAddresses.AGENT_PROVIDER_KEY_SET,
        json.dumps({"provider_id": "gemini_api", "api_key": secret_tok}),
    )
    assert secrets.get_secret("gemini_api") == secret_tok
    emitted_set = [addr for addr, _ in sent]
    assert OSCAddresses.AGENT_SETTINGS_RESPONSE in emitted_set
    assert OSCAddresses.AGENT_PROVIDERS_RESPONSE in emitted_set
    all_sent_str = json.dumps([args for _, args in sent])
    assert secret_tok not in all_sent_str

    providers_after_set = json.loads(
        next(str(args[0]) for addr, args in sent if addr == OSCAddresses.AGENT_PROVIDERS_RESPONSE)
    )["providers"]
    gem_p = next(p for p in providers_after_set if p["provider_id"] == "gemini_api")
    assert gem_p["has_api_key"] is True
    assert gem_p["auth_status"] == "ready"

    # 3. /agent/provider/probe -> /agent/provider/probe_response
    sent.clear()
    server._handle_agent_provider_probe(
        OSCAddresses.AGENT_PROVIDER_PROBE,
        json.dumps({"provider_id": "gemini_api"}),
    )
    assert probe_done.wait(timeout=5.0), "Timed out waiting for /agent/provider/probe_response"
    probe_payload = json.loads(
        next(str(args[0]) for addr, args in sent if addr == OSCAddresses.AGENT_PROVIDER_PROBE_RESPONSE)
    )
    assert probe_payload["provider_id"] == "gemini_api"
    assert probe_payload["available"] is True
    assert probe_payload["auth_status"] == "ready"

    # 4. /agent/provider/key_delete removes secret and updates settings + providers
    sent.clear()
    server._handle_agent_provider_key_delete(
        OSCAddresses.AGENT_PROVIDER_KEY_DELETE,
        json.dumps({"provider_id": "gemini_api"}),
    )
    assert secrets.get_secret("gemini_api") is None
    providers_after_del = json.loads(
        [str(args[0]) for addr, args in sent if addr == OSCAddresses.AGENT_PROVIDERS_RESPONSE][-1]
    )["providers"]
    gem_p_del = next(p for p in providers_after_del if p["provider_id"] == "gemini_api")
    assert gem_p_del["has_api_key"] is False
    assert gem_p_del["auth_status"] == "missing_key"

    # 5. /agent/provider/login for missing-key BYOK returns needs_api_key
    sent.clear()
    server._handle_agent_provider_login(
        OSCAddresses.AGENT_PROVIDER_LOGIN,
        json.dumps({"provider_id": "gemini_api", "method_id": "api_key"}),
    )
    assert login_done.wait(timeout=5.0), "Timed out waiting for /agent/provider/login_response"
    login_payload = json.loads(
        next(str(args[0]) for addr, args in sent if addr == OSCAddresses.AGENT_PROVIDER_LOGIN_RESPONSE)
    )
    assert login_payload["provider_id"] == "gemini_api"
    assert login_payload["status"] == "needs_api_key"


# =============================================================================
# 6. Gemini 0.71+ `-e none` Migration/Fallback, Duplicate Login Guard & Non-Blocking Errors
# =============================================================================

def test_gemini_legacy_args_auto_migration_and_e_none_fallback(tmp_path: Path):
    # 1. Legacy saved agent_settings.json auto-migrates `--experimental-acp` -> `--acp -e none`
    settings_path = tmp_path / "legacy_gemini_settings.json"
    settings_path.write_text(
        json.dumps({
            "schema_version": 1,
            "acp_hosts": [
                {
                    "host_id": "gemini_cli",
                    "display_name": "Gemini CLI (ACP)",
                    "command": "gemini",
                    "args": ["--experimental-acp"],
                    "enabled": True,
                    "custom": False,
                }
            ],
        }),
        encoding="utf-8",
    )
    store = AgentSettingsStore(settings_path)
    migrated_host = next(h for h in store.get().acp_hosts if h.host_id == "gemini_cli")
    assert migrated_host.args == ["--acp", "-e", "none"]
    migrated_inst = next(p for p in store.get().provider_instances if p.provider_id == "gemini_cli")
    assert migrated_inst.args == ["--acp", "-e", "none"]
    # Persisted cleanly back to disk (with antigravity_cli auto-migrated ahead of gemini_cli)
    disk_raw = json.loads(settings_path.read_text(encoding="utf-8"))
    disk_hosts = {h["host_id"]: h for h in disk_raw["acp_hosts"]}
    assert disk_hosts["gemini_cli"]["args"] == ["--acp", "-e", "none"]
    assert disk_hosts["antigravity_cli"]["command"] == "agy"
    assert disk_hosts["antigravity_cli"]["args"] == ["acp"]

    # 2. Gemini terminal login command skips slow extensions via `-e none`
    cmd_name, cmd_args = default_terminal_login_command(migrated_host)
    assert cmd_name == "gemini"
    assert cmd_args == ["-e", "none"]

    # 3. Older CLI rejecting `-e none` AND `--acp` falls back cleanly to `--experimental-acp`
    legacy_cli = tmp_path / "mock_old_gemini_cli.py"
    legacy_cli.write_text(
        textwrap.dedent("""
            import json
            import sys

            if "-e" in sys.argv:
                sys.stderr.write("Unknown option: -e\\n")
                sys.stderr.flush()
                sys.exit(1)
            if "--acp" in sys.argv:
                sys.stderr.write("Unknown argument: --acp\\n")
                sys.stderr.flush()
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
                    send({"jsonrpc": "2.0", "id": req_id, "result": {"protocolVersion": 1, "agentInfo": {"name": "old-gemini"}}})
                elif method == "session/new":
                    send({"jsonrpc": "2.0", "id": req_id, "result": {"sessionId": "sess_old_ok"}})
                elif method == "session/prompt":
                    send({
                        "jsonrpc": "2.0",
                        "method": "session/update",
                        "params": {
                            "sessionId": "sess_old_ok",
                            "update": {
                                "sessionUpdate": "agent_message_chunk",
                                "content": {"type": "text", "text": "Legacy fallback succeeded"},
                            },
                        },
                    })
                    send({"jsonrpc": "2.0", "id": req_id, "result": {"stopReason": "end_turn"}})
        """).strip() + "\n",
        encoding="utf-8",
    )

    host = AcpHostConfig(
        host_id="old_gemini_test",
        display_name="Old Gemini",
        command=sys.executable,
        args=[str(legacy_cli), "--acp", "-e", "none"],
        custom=True,
    )
    sess = AcpStdioSession(host)
    probe_res = sess.probe(timeout_seconds=10.0)
    assert probe_res["available"] is True
    assert probe_res["auth_status"] == "ready"
    assert probe_res["model_id"] == "old-gemini"

    outcome = sess.run_prompt(prompt_text="hi", request_id="old-gem-1")
    assert outcome.success is True
    assert "Legacy fallback succeeded" in outcome.reply_text


def test_duplicate_login_terminal_guard_and_relaunch_after_exit():
    clear_active_login_processes()
    try:
        class _FakeProc:
            def __init__(self) -> None:
                self.exit_code: Optional[int] = None

            def poll(self) -> Optional[int]:
                return self.exit_code

        spawned: List[_FakeProc] = []

        def _fake_popen(cmd: List[str], **kwargs: Any) -> _FakeProc:
            p = _FakeProc()
            spawned.append(p)
            return p

        host = AcpHostConfig(
            host_id="dup_login_host",
            display_name="Gemini CLI (ACP)",
            command=sys.executable,
        )
        method = {"id": "term_1", "kind": "terminal", "command": sys.executable, "args": ["--version"]}

        first = launch_terminal_login(host, method=method, popen_fn=_fake_popen)
        assert first["status"] == "launched_terminal"
        assert len(spawned) == 1
        assert is_login_terminal_active("dup_login_host") is True

        # Second call while first console is still open MUST NOT spawn a duplicate
        second = launch_terminal_login(host, method=method, popen_fn=_fake_popen)
        assert second["status"] == "launched_terminal"
        assert "already open" in second["message"].lower()
        assert len(spawned) == 1

        # Once the first console closes, launching again succeeds cleanly
        spawned[0].exit_code = 0
        assert is_login_terminal_active("dup_login_host") is False
        third = launch_terminal_login(host, method=method, popen_fn=_fake_popen)
        assert third["status"] == "launched_terminal"
        assert len(spawned) == 2
    finally:
        clear_active_login_processes()


def test_acp_actionable_stderr_fallback_and_non_blocking_osc_probe_login_errors(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
):
    import multimodal_gen.agent_bridge as ab
    from multimodal_gen.server.config import OSCAddresses, ServerConfig
    from multimodal_gen.server.osc_server import MusicGenOSCServer

    # Subprocess writes multi-line error ending with `}` (like Gemini CLI) and dies immediately
    crash_script = tmp_path / "mock_stderr_crash.py"
    crash_script.write_text(
        textwrap.dedent("""
            import sys
            sys.stderr.write("Error handling request {\\n")
            sys.stderr.write("  message: 'Resource has been exhausted (quota limit reached)',\\n")
            sys.stderr.write("  data: undefined\\n")
            sys.stderr.write("}\\n")
            sys.stderr.flush()
            sys.exit(1)
        """).strip() + "\n",
        encoding="utf-8",
    )

    isolated = AgentBridgeRegistry(config_dir=tmp_path / "cfg_nonblock")
    isolated.update_settings({
        "upsert_provider_instance": {
            "provider_id": "crash_acp",
            "display_name": "Crash ACP",
            "driver_kind": "acp_stdio",
            "command": sys.executable,
            "args": [str(crash_script)],
            "custom": True,
        }
    })

    t0 = time.monotonic()
    resp = isolated.handle_turn({
        "request_id": "crash-fb-1",
        "provider_id": "crash_acp",
        "message": "smooth g-funk beat at 92 bpm",
    })
    elapsed = time.monotonic() - t0
    assert elapsed < 5.0
    assert resp["fallback_used"] is True
    assert resp["actual_provider_id"] == "apollo_local"
    assert resp["actual_model_id"] == "apollo_local_fallback"
    assert "Resource has been exhausted" in resp["fallback_reason"]
    assert resp["usage"]["acp_host_id"] == "apollo_local"

    # Non-blocking OSC probe/login error handling
    monkeypatch.setattr(ab, "_DEFAULT_REGISTRY", isolated)
    sent: List[Tuple[str, Tuple[Any, ...]]] = []
    probe_ev = threading.Event()
    login_ev = threading.Event()

    server = MusicGenOSCServer(ServerConfig(recv_port=0, send_port=0))

    def _capture(address: str, *args: Any) -> None:
        sent.append((address, args))
        if address == OSCAddresses.AGENT_PROVIDER_PROBE_RESPONSE:
            probe_ev.set()
        if address == OSCAddresses.AGENT_PROVIDER_LOGIN_RESPONSE:
            login_ev.set()

    monkeypatch.setattr(server, "_send_message", _capture)

    # Probe returns immediately to caller (runs in background thread) and surfaces stderr detail
    t_call = time.monotonic()
    server._handle_agent_provider_probe(
        OSCAddresses.AGENT_PROVIDER_PROBE,
        json.dumps({"provider_id": "crash_acp"}),
    )
    assert (time.monotonic() - t_call) < 0.5
    assert probe_ev.wait(timeout=5.0)
    probe_payload = json.loads(
        next(str(args[0]) for addr, args in sent if addr == OSCAddresses.AGENT_PROVIDER_PROBE_RESPONSE)
    )
    assert probe_payload["available"] is False
    assert "Resource has been exhausted" in probe_payload["status_detail"]

    # Login for unknown provider returns non-blocking structured error response
    t_login = time.monotonic()
    server._handle_agent_provider_login(
        OSCAddresses.AGENT_PROVIDER_LOGIN,
        json.dumps({"provider_id": "does_not_exist_provider", "method_id": ""}),
    )
    assert (time.monotonic() - t_login) < 0.5
    assert login_ev.wait(timeout=5.0)
    login_payload = json.loads(
        next(str(args[0]) for addr, args in sent if addr == OSCAddresses.AGENT_PROVIDER_LOGIN_RESPONSE)
    )
    assert login_payload["status"] == "error"
    assert "unknown provider" in login_payload["message"].lower()


# =============================================================================
# 7. Google Antigravity CLI (`agy acp`) First-Class Support
# =============================================================================

def test_antigravity_cli_builtin_registry_migration_login_and_path_resolution(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
):
    from multimodal_gen.agent_runtime.acp_client import resolve_acp_command
    import multimodal_gen.agent_runtime.acp_client as acp_mod

    # 1. Built-in host sits right ahead of gemini_cli & registry includes antigravity_cli
    registry = AgentBridgeRegistry(config_dir=tmp_path / "agy_cfg")
    host_ids = [h.host_id for h in registry.settings_store.get().acp_hosts]
    assert "antigravity_cli" in host_ids
    assert "gemini_cli" in host_ids
    assert host_ids.index("antigravity_cli") < host_ids.index("gemini_cli")

    agy_host = next(h for h in registry.settings_store.get().acp_hosts if h.host_id == "antigravity_cli")
    assert agy_host.command == "agy"
    assert agy_host.args == ["acp"]
    assert "agy acp --login" in agy_host.auth_hint

    reg_entries = registry.get_provider_registry()["entries"]
    agy_reg = next(e for e in reg_entries if e["registry_id"] == "antigravity_cli")
    assert agy_reg["command"] == "agy"
    assert agy_reg["args"] == ["acp"]
    assert agy_reg["driver_kind"] == "acp_stdio"

    # 2. Terminal login command uses `agy acp --login`
    login_cmd, login_args = default_terminal_login_command(agy_host)
    assert login_cmd == "agy"
    assert login_args == ["acp", "--login"]

    # 3. Fallback path discovery finds `%LOCALAPPDATA%\agy\bin\agy.exe` even when `shutil.which` misses
    fake_lad = tmp_path / "FakeLocalAppData"
    fake_agy = fake_lad / "agy" / "bin" / ("agy.exe" if os.name == "nt" else "agy")
    fake_agy.parent.mkdir(parents=True)
    fake_agy.write_text("stub", encoding="utf-8")

    monkeypatch.setenv("LOCALAPPDATA", str(fake_lad))
    monkeypatch.setattr(acp_mod.shutil, "which", lambda *_a, **_kw: None)
    monkeypatch.setattr(acp_mod, "_read_windows_user_path", lambda: "")

    resolved = resolve_acp_command(agy_host)
    assert resolved == [str(fake_agy), "acp"]

    # 4. Existing saved agent_settings.json without antigravity_cli auto-migrates without losing custom hosts
    legacy_path = tmp_path / "saved_without_agy.json"
    legacy_path.write_text(
        json.dumps({
            "schema_version": 1,
            "acp_hosts": [
                {
                    "host_id": "my_custom_cli",
                    "display_name": "My Custom CLI",
                    "command": "my-cli",
                    "args": ["--acp"],
                    "enabled": True,
                    "custom": True,
                }
            ],
        }),
        encoding="utf-8",
    )
    migrated_store = AgentSettingsStore(legacy_path)
    ids_after = [h.host_id for h in migrated_store.get().acp_hosts]
    assert "my_custom_cli" in ids_after
    assert "antigravity_cli" in ids_after


def test_antigravity_acp_config_options_model_mode_mapping_and_32603_hint(tmp_path: Path):
    mock_agy = tmp_path / "mock_agy_acp.py"
    mock_agy.write_text(
        textwrap.dedent("""
            import json
            import sys

            MODE = sys.argv[1] if len(sys.argv) > 1 else "ok"
            set_calls = []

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
                params = msg.get("params") or {}

                if method == "initialize":
                    send({
                        "jsonrpc": "2.0",
                        "id": req_id,
                        "result": {
                            "protocolVersion": 1,
                            "agentInfo": {"name": "antigravity-cli", "version": "1.5.20"},
                            "authMethods": [{"id": "oauth-personal", "name": "Log in with Google"}],
                        },
                    })
                elif method == "session/new":
                    assert params.get("mcpServers") == [], "mcpServers must remain empty"
                    if MODE == "error_32603":
                        sys.stderr.write("ERROR_ALREADY_EXISTS: dangling skills junction\\n")
                        sys.stderr.flush()
                        send({
                            "jsonrpc": "2.0",
                            "id": req_id,
                            "error": {"code": -32603, "message": "Internal error: ERROR_ALREADY_EXISTS"},
                        })
                    else:
                        send({
                            "jsonrpc": "2.0",
                            "id": req_id,
                            "result": {
                                "sessionId": "agy_sess_001",
                                "configOptions": [
                                    {
                                        "id": "model",
                                        "category": "model",
                                        "currentValue": "gemini-4-neon",
                                        "options": [
                                            {"value": "gemini-4-neon", "name": "Gemini 4 Neon"},
                                            {"value": "gemini-2.5-pro", "name": "Gemini 2.5 Pro"},
                                        ],
                                    },
                                    {
                                        "id": "mode",
                                        "category": "mode",
                                        "currentValue": "default",
                                        "options": [
                                            {"value": "default", "name": "Default"},
                                            {"value": "accept-edits", "name": "Accept Edits"},
                                            {"value": "plan", "name": "Plan"},
                                        ],
                                    },
                                ],
                            },
                        })
                elif method == "session/set_model":
                    send({"jsonrpc": "2.0", "id": req_id, "error": {"code": -32601, "message": "session/set_model not supported"}})
                elif method == "session/set_config_option":
                    val = params.get("value")
                    if val == "yolo":
                        send({"jsonrpc": "2.0", "id": req_id, "error": {"code": -32602, "message": "yolo mode rejected"}})
                    else:
                        set_calls.append((params.get("configId"), val))
                        send({"jsonrpc": "2.0", "id": req_id, "result": {"ok": True}})
                elif method == "session/prompt":
                    send({
                        "jsonrpc": "2.0",
                        "method": "session/update",
                        "params": {
                            "sessionId": "agy_sess_001",
                            "update": {
                                "sessionUpdate": "agent_message_chunk",
                                "content": {
                                    "type": "text",
                                    "text": f"AGY OK calls={set_calls}\\nPROMPT: ethiopian tezeta jazz at 104 bpm with krar",
                                },
                            },
                        },
                    })
                    send({"jsonrpc": "2.0", "id": req_id, "result": {"stopReason": "end_turn"}})
        """).strip() + "\n",
        encoding="utf-8",
    )

    registry = AgentBridgeRegistry(config_dir=tmp_path / "cfg_agy_mock")
    registry.update_settings({
        "upsert_provider_instance": {
            "provider_id": "antigravity_cli",
            "display_name": "Antigravity CLI (ACP)",
            "driver_kind": "acp_stdio",
            "command": sys.executable,
            "args": [str(mock_agy), "ok"],
            "model_id": "gemini-2.5-pro",
        }
    })

    # 1. Probe discovers real model from `session/new` `configOptions`
    probe_res = registry.probe_provider("antigravity_cli")
    assert probe_res["available"] is True
    assert probe_res["auth_status"] == "ready"
    assert probe_res["model_id"] == "gemini-4-neon"

    # 2. Auto mode maps to `accept-edits` (NEVER `yolo`) and applies model via `session/set_config_option`
    resp = registry.handle_turn({
        "request_id": "agy-auto-1",
        "provider_id": "antigravity_cli",
        "agency_mode": "auto",
        "message": "make an ethiopian tezeta beat at 104 bpm",
    })
    assert resp["status"] == "ok"
    assert resp["fallback_used"] is False
    assert resp["actual_provider_id"] == "antigravity_cli"
    assert resp["actual_model_id"] == "gemini-2.5-pro"
    assert "('mode', 'accept-edits')" in resp["reply_text"]
    assert "('model', 'gemini-2.5-pro')" in resp["reply_text"]
    assert "yolo" not in resp["reply_text"].lower()

    # 3. `-32603` / `ERROR_ALREADY_EXISTS` surfaces actionable dangling-junction hint & falls back cleanly
    registry.update_settings({
        "upsert_provider_instance": {
            "provider_id": "antigravity_cli",
            "driver_kind": "acp_stdio",
            "command": sys.executable,
            "args": [str(mock_agy), "error_32603"],
        }
    })
    probe_err = registry.probe_provider("antigravity_cli")
    assert probe_err["available"] is False
    assert probe_err["auth_status"] == "error"
    assert "antigravity-cli/skills" in probe_err["status_detail"]
    assert "agy acp --login" in probe_err["status_detail"]

    fb_resp = registry.handle_turn({
        "request_id": "agy-err-1",
        "provider_id": "antigravity_cli",
        "message": "smooth g-funk beat at 92 bpm",
    })
    assert fb_resp["fallback_used"] is True
    assert fb_resp["actual_provider_id"] == "apollo_local"
    assert "antigravity-cli/skills" in fb_resp["fallback_reason"]
    assert fb_resp["usage"]["acp_host_id"] == "apollo_local"


