"""
Pure-Python stdlib BYOK Direct HTTPS Streaming Provider Adapters (`ByokHttpAdapter`).

Supports all 4 presets with zero third-party dependencies:
- `gemini_api`: Google AI Studio (`streamGenerateContent?alt=sse` + `usageMetadata`)
- `anthropic_api`: Anthropic Messages API (`/v1/messages` SSE + `message_start`/`message_delta` usage)
- `openai_api`: OpenAI Chat Completions (`/v1/chat/completions` SSE + `stream_options.include_usage`)
- `openai_compatible`: OpenRouter / Ollama / Remote Gemma 4 26B / custom `base_url` (optional API key)

Security & attribution guarantees:
- API keys are retrieved on demand from `SecretStore` (OS Credential Manager / env fallback)
  and passed strictly via HTTP headers (never in URL query strings, settings JSON, or logs).
- Any missing-key, HTTP 401/403, or transport failure falls back cleanly to `ApolloLocalAdapter`
  with `actual_provider_id="apollo_local"`, `actual_model_id="apollo_local_fallback"`,
  `fallback_used=True`, and fallback usage attributed to `apollo_local`.
"""

from __future__ import annotations

from dataclasses import dataclass, field
import json
import threading
import time
from typing import Any, Callable, Dict, List, Optional, Tuple
import urllib.error
import urllib.parse
import urllib.request

from .contracts import (
    AgencyMode,
    AgentProviderAdapter,
    AgentTurnRequest,
    AgentTurnResponse,
    StreamCallback,
    StreamChunkEvent,
    TokenUsageRecord,
    ToolActivityEvent,
    normalize_auth_method,
    sanitize_metric_identifier,
)
from .daw_tools import (
    build_daw_action_card,
    extract_and_strip_daw_actions,
    is_song_generation_request,
    validate_daw_actions,
)
from .secrets import SecretStore, redact_secrets
from .settings import AgentSettingsStore, ProviderInstanceConfig
from .usage import estimate_token_count


_DEFAULT_BASE_URLS: Dict[str, str] = {
    "gemini_api": "https://generativelanguage.googleapis.com",
    "anthropic_api": "https://api.anthropic.com",
    "openai_api": "https://api.openai.com/v1",
    "openai_compatible": "http://127.0.0.1:11434/v1",
}

_DEFAULT_MODELS: Dict[str, str] = {
    "gemini_api": "gemini-2.5-flash",
    "anthropic_api": "claude-sonnet-4-20250514",
    "openai_api": "gpt-4.1-mini",
    "openai_compatible": "gemma4:26b",
}


def _normalize_openai_chat_endpoint(base_url: str) -> str:
    url = str(base_url or "").strip().rstrip("/")
    if not url:
        url = _DEFAULT_BASE_URLS["openai_compatible"]
    if url.endswith("/chat/completions"):
        return url
    if url.endswith("/v1") or "/v1/" in url:
        return f"{url}/chat/completions"
    return f"{url}/v1/chat/completions"


def _normalize_openai_models_endpoint(base_url: str) -> str:
    url = str(base_url or "").strip().rstrip("/")
    if not url:
        url = _DEFAULT_BASE_URLS["openai_compatible"]
    if url.endswith("/chat/completions"):
        return url[: -len("/chat/completions")] + "/models"
    if url.endswith("/models"):
        return url
    if url.endswith("/v1"):
        return f"{url}/models"
    return f"{url}/v1/models"


def _normalize_anthropic_messages_endpoint(base_url: str) -> str:
    url = str(base_url or "").strip().rstrip("/")
    if not url:
        url = _DEFAULT_BASE_URLS["anthropic_api"]
    if url.endswith("/messages"):
        return url
    if url.endswith("/v1"):
        return f"{url}/messages"
    return f"{url}/v1/messages"


def _normalize_anthropic_models_endpoint(base_url: str) -> str:
    url = str(base_url or "").strip().rstrip("/")
    if not url:
        url = _DEFAULT_BASE_URLS["anthropic_api"]
    if url.endswith("/messages"):
        return url[: -len("/messages")] + "/models"
    if url.endswith("/v1"):
        return f"{url}/models"
    return f"{url}/v1/models"


def _normalize_gemini_stream_endpoint(base_url: str, model_id: str) -> str:
    url = str(base_url or "").strip().rstrip("/")
    if not url:
        url = _DEFAULT_BASE_URLS["gemini_api"]
    if ":streamGenerateContent" in url:
        return url if "alt=sse" in url else (f"{url}&alt=sse" if "?" in url else f"{url}?alt=sse")
    model_clean = str(model_id or _DEFAULT_MODELS["gemini_api"]).strip()
    if model_clean.startswith("models/"):
        model_clean = model_clean[len("models/"):]
    quoted_model = urllib.parse.quote(model_clean, safe="._-:")
    if url.endswith("/v1beta") or url.endswith("/v1"):
        return f"{url}/models/{quoted_model}:streamGenerateContent?alt=sse"
    return f"{url}/v1beta/models/{quoted_model}:streamGenerateContent?alt=sse"


def _normalize_gemini_probe_endpoint(base_url: str) -> str:
    url = str(base_url or "").strip().rstrip("/")
    if not url:
        url = _DEFAULT_BASE_URLS["gemini_api"]
    if url.endswith("/v1beta") or url.endswith("/v1"):
        return f"{url}/models?pageSize=1"
    return f"{url}/v1beta/models?pageSize=1"


@dataclass
class _ActiveHttpRequest:
    cancel_event: threading.Event = field(default_factory=threading.Event)
    response: Any = None


@dataclass
class _ByokStreamResult:
    success: bool
    status: str  # "ok" | "auth_required" | "cancelled" | "error"
    reply_text: str = ""
    model_id: str = ""
    input_tokens: int = 0
    output_tokens: int = 0
    cached_tokens: int = 0
    reasoning_tokens: int = 0
    total_tokens: int = 0
    has_real_usage: bool = False
    error_message: str = ""
    latency_ms: int = 0


class ByokHttpAdapter(AgentProviderAdapter):
    """Direct HTTPS streaming provider adapter backed by OS Credential Manager."""

    def __init__(
        self,
        config: ProviderInstanceConfig,
        secret_store: SecretStore,
        urlopen_fn: Optional[Callable[..., Any]] = None,
        settings_store: Optional[AgentSettingsStore] = None,
    ) -> None:
        self._config = config
        self._secrets = secret_store
        self._urlopen = urlopen_fn or urllib.request.urlopen
        self._settings = settings_store

        self.provider_id = config.provider_id
        self.display_name = config.display_name
        self.auth_mode = "api_key"
        self.transport = "byok_http"
        self.driver_kind = "byok_http"
        self.provider_preset = config.provider_preset or "openai_compatible"
        self.acp_host_id = config.provider_id
        self.command = ""
        self.base_url = config.base_url or _DEFAULT_BASE_URLS.get(self.provider_preset, "")
        self.model_id = config.model_id or _DEFAULT_MODELS.get(self.provider_preset, "")
        self.requires_api_key = bool(config.requires_api_key)
        self.custom = bool(config.custom)

        self._active_lock = threading.Lock()
        self._active_requests: Dict[str, _ActiveHttpRequest] = {}
        self._cached_auth_status: Optional[str] = None

    @property
    def config(self) -> ProviderInstanceConfig:
        return self._config

    def _resolve_key(self) -> Tuple[Optional[str], str]:
        return self._secrets.resolve_api_key(
            provider_id=self.provider_id,
            provider_preset=self.provider_preset,
            api_key_env=self._config.api_key_env,
            base_url=self.base_url,
        )

    def has_api_key(self) -> bool:
        key, _ = self._resolve_key()
        return bool(key)

    def auth_status(self) -> str:
        if not self._config.enabled:
            return "disabled"
        if self.requires_api_key and not self.has_api_key():
            return "missing_key"
        if self._cached_auth_status == "auth_required":
            return "auth_required"
        return "ready"

    def is_available(self) -> bool:
        if not self._config.enabled:
            return False
        if self.requires_api_key and not self.has_api_key():
            return False
        return True

    def status_detail(self) -> str:
        if not self._config.enabled:
            return "Disabled in Agent Settings"
        key, src = self._resolve_key()
        if self.requires_api_key and not key:
            return f"Missing API key - {self._config.auth_hint or 'Add key in Setup'}"
        if self._cached_auth_status == "auth_required":
            return "API key rejected (401/403) - update key in Setup"
        if key:
            src_label = "Credential Manager" if src in ("windows_credman", "memory") else src
            return f"Ready ({self.model_id or self.provider_preset}, key via {src_label})"
        return f"Ready ({self.model_id or self.provider_preset}, no API key required)"

    def cached_auth_methods(self) -> List[Dict[str, Any]]:
        if not self.requires_api_key and not self.has_api_key():
            return []
        return [
            normalize_auth_method({
                "id": "api_key",
                "name": f"{self.display_name} API Key",
                "description": self._config.auth_hint or "Store API key securely in OS Credential Manager",
                "kind": "api_key",
                "command": "",
                "args": [],
            })
        ]

    def cancel_active(self, request_id: str) -> bool:
        if not request_id:
            return False
        with self._active_lock:
            active = self._active_requests.get(request_id)
        if active is None:
            return False
        active.cancel_event.set()
        resp = active.response
        if resp is not None:
            try:
                resp.close()
            except Exception:
                pass
        return True

    def probe(self, timeout_seconds: float = 8.0) -> Dict[str, Any]:
        """Lightweight connectivity + auth verification against the configured HTTP endpoint."""
        t0 = time.monotonic()
        auth_methods = self.cached_auth_methods()
        if not self._config.enabled:
            return {
                "provider_id": self.provider_id,
                "driver_kind": "byok_http",
                "available": False,
                "auth_status": "disabled",
                "status_detail": "Disabled in Agent Settings",
                "model_id": self.model_id,
                "auth_methods": auth_methods,
                "latency_ms": 0,
            }

        api_key, _ = self._resolve_key()
        if self.requires_api_key and not api_key:
            return {
                "provider_id": self.provider_id,
                "driver_kind": "byok_http",
                "available": False,
                "auth_status": "missing_key",
                "status_detail": self._config.auth_hint or "API key is not configured.",
                "model_id": self.model_id,
                "auth_methods": auth_methods,
                "latency_ms": 0,
            }

        url, headers = self._build_probe_request(api_key)
        req = urllib.request.Request(url, headers=headers, method="GET")
        try:
            with self._urlopen(req, timeout=max(1.0, float(timeout_seconds))) as resp:
                _ = resp.read(4096)
            latency_ms = int((time.monotonic() - t0) * 1000)
            self._cached_auth_status = "ready"
            return {
                "provider_id": self.provider_id,
                "driver_kind": "byok_http",
                "available": True,
                "auth_status": "ready",
                "status_detail": f"Connected ({self.model_id or self.provider_preset}, {latency_ms}ms)",
                "model_id": self.model_id,
                "auth_methods": auth_methods,
                "latency_ms": latency_ms,
            }
        except urllib.error.HTTPError as exc:
            latency_ms = int((time.monotonic() - t0) * 1000)
            detail = self._safe_http_error_detail(exc, api_key)
            if exc.code in (401, 403):
                self._cached_auth_status = "auth_required"
                return {
                    "provider_id": self.provider_id,
                    "driver_kind": "byok_http",
                    "available": False,
                    "auth_status": "auth_required",
                    "status_detail": f"Authentication failed (HTTP {exc.code}): {detail}",
                    "model_id": self.model_id,
                    "auth_methods": auth_methods,
                    "latency_ms": latency_ms,
                }
            return {
                "provider_id": self.provider_id,
                "driver_kind": "byok_http",
                "available": False,
                "auth_status": "error",
                "status_detail": f"HTTP {exc.code}: {detail}",
                "model_id": self.model_id,
                "auth_methods": auth_methods,
                "latency_ms": latency_ms,
            }
        except (urllib.error.URLError, TimeoutError, OSError, ValueError) as exc:
            latency_ms = int((time.monotonic() - t0) * 1000)
            reason = redact_secrets(str(exc), [api_key or ""])
            return {
                "provider_id": self.provider_id,
                "driver_kind": "byok_http",
                "available": False,
                "auth_status": "error",
                "status_detail": f"Endpoint unreachable: {reason[:160]}",
                "model_id": self.model_id,
                "auth_methods": auth_methods,
                "latency_ms": latency_ms,
            }

    def run_turn(self, request: AgentTurnRequest) -> AgentTurnResponse:
        return self.run_turn_stream(request, on_chunk=None, context_bundle=None)

    def run_turn_stream(
        self,
        request: AgentTurnRequest,
        on_chunk: Optional[StreamCallback] = None,
        context_bundle: Optional[Dict[str, Any]] = None,
    ) -> AgentTurnResponse:
        # Lazy import avoids circular dependency with agent_bridge
        from ..agent_bridge import (
            ApolloLocalAdapter,
            _GENRE_ORCHESTRATION_KB,
            _build_action_cards,
            _extract_prompt_line,
            _strip_prompt_lines,
            _strip_think_blocks,
        )

        agency = AgencyMode.parse(request.agency_mode)
        local_adapter = ApolloLocalAdapter()
        local_draft = local_adapter._execute_local(
            request, context_bundle=context_bundle, allow_llm=False
        )

        if not self._config.enabled:
            return self._build_fallback_response(
                request=request,
                agency=agency,
                local_draft=local_draft,
                status="auth_required",
                fallback_reason="Provider disabled in Agent Settings",
                intro=f"{self.display_name} is currently disabled in Agent Settings.",
            )

        api_key, _ = self._resolve_key()
        if self.requires_api_key and not api_key:
            return self._build_fallback_response(
                request=request,
                agency=agency,
                local_draft=local_draft,
                status="auth_required",
                fallback_reason="Missing API key",
                intro=(
                    f"{self.display_name} needs an API key ({self._config.auth_hint}). "
                    f"Prepared a local Apollo draft in the meantime:"
                ),
            )

        msg = request.message.strip()
        lower = msg.lower()
        explicit_bpm = ApolloLocalAdapter._extract_bpm(lower, fallback=0)
        explicit_genre = ApolloLocalAdapter._match_genre(lower, fallback="")
        explicit_kb_entry = (
            _GENRE_ORCHESTRATION_KB.get(explicit_genre.lower().replace("-", "_").replace(" ", "_"))
            if explicit_genre
            else None
        )
        intent = ApolloLocalAdapter._classify_intent(
            msg=msg,
            lower=lower,
            request=request,
            has_explicit_bpm=bool(explicit_bpm),
            kb_entry=explicit_kb_entry,
        )

        system_prompt = ApolloLocalAdapter._build_local_llm_system_prompt(
            request, context_bundle, intent=intent
        ).replace(
            "Apollo's built-in DAW Producer Agent (powered by local Gemma 4)",
            f"Apollo's DAW Producer Agent (powered by {self.display_name})",
        )
        history_msgs = self._build_history_messages(request)

        active = _ActiveHttpRequest()
        if request.request_id:
            with self._active_lock:
                self._active_requests[request.request_id] = active

        try:
            stream_res = self._execute_http_stream(
                request=request,
                system_prompt=system_prompt,
                history_msgs=history_msgs,
                api_key=api_key,
                on_chunk=on_chunk,
                active=active,
            )
        finally:
            if request.request_id:
                with self._active_lock:
                    self._active_requests.pop(request.request_id, None)

        if stream_res.status == "cancelled":
            return AgentTurnResponse(
                request_id=request.request_id,
                thread_id=request.thread_id,
                provider_id=self.provider_id,
                provider_name=self.display_name,
                actual_provider_id=self.provider_id,
                actual_model_id=self.model_id,
                fallback_used=False,
                fallback_reason="",
                agency_mode=agency.value,
                reply_text="Generation turn cancelled.",
                status="cancelled",
            )

        if not stream_res.success:
            if stream_res.status == "auth_required":
                self._cached_auth_status = "auth_required"
            return self._build_fallback_response(
                request=request,
                agency=agency,
                local_draft=local_draft,
                status=stream_res.status if stream_res.status in ("auth_required", "error") else "error",
                fallback_reason=stream_res.error_message[:200] or f"HTTP {stream_res.status}",
                intro=(
                    f"{self.display_name} returned {stream_res.status}: {stream_res.error_message}\n\n"
                    f"Local Apollo draft ready below:"
                ),
            )

        self._cached_auth_status = "ready"
        raw_reply = _strip_think_blocks(stream_res.reply_text)
        clean_no_daw, raw_daw_actions = extract_and_strip_daw_actions(raw_reply)
        raw_settings_store = (context_bundle or {}).get("settings_store")
        active_settings: Optional[AgentSettingsStore] = (
            raw_settings_store if isinstance(raw_settings_store, AgentSettingsStore) else self._settings
        )
        valid_daw_actions, daw_activities = validate_daw_actions(
            raw_daw_actions,
            settings_store=active_settings,
            agency_mode=agency,
            enabled_tool_ids=request.enabled_tool_ids,
        )
        daw_card = build_daw_action_card(valid_daw_actions, agency, settings_store=active_settings)
        resolved_model = sanitize_metric_identifier(
            stream_res.model_id or self.model_id or self.provider_preset,
            default=self.provider_id,
        )
        extracted_prompt = _extract_prompt_line(clean_no_daw)
        song_req = is_song_generation_request(msg)

        if valid_daw_actions and not song_req and not extracted_prompt:
            default_daw_reply = (
                f"Prepared {len(valid_daw_actions)} DAW action"
                + ("s" if len(valid_daw_actions) != 1 else "")
                + "."
            )
            reply_text = _strip_prompt_lines(clean_no_daw) or default_daw_reply
            suggested_prompt = ""
            suggested_action = "apply_daw_actions"
            suggested_genre = ""
            suggested_bpm = 0
            suggested_bars = 0
            action_cards = [daw_card] if daw_card is not None else []
        elif intent == "daw_edit" or (raw_daw_actions and not valid_daw_actions and not song_req and not extracted_prompt):
            reply_text = _strip_prompt_lines(clean_no_daw) or local_draft.reply_text
            suggested_prompt = ""
            suggested_action = "none"
            suggested_genre = ""
            suggested_bpm = 0
            suggested_bars = 0
            action_cards = []
        elif intent == "conversational":
            reply_text = _strip_prompt_lines(clean_no_daw) or local_draft.reply_text
            suggested_prompt = ""
            suggested_action = "none"
            suggested_genre = ""
            suggested_bpm = 0
            suggested_bars = 0
            action_cards = []
        else:
            suggested_prompt = extracted_prompt or local_draft.suggested_prompt
            reply_text = _strip_prompt_lines(clean_no_daw) or local_draft.reply_text
            suggested_bpm = local_draft.suggested_bpm
            if extracted_prompt and not explicit_bpm:
                llm_bpm = ApolloLocalAdapter._extract_bpm(extracted_prompt.lower(), fallback=0)
                if llm_bpm >= 40:
                    suggested_bpm = llm_bpm
            suggested_genre = local_draft.suggested_genre
            suggested_bars = local_draft.suggested_bars
            suggested_action = "generate" if suggested_prompt else "none"
            action_cards = _build_action_cards(
                agency_mode=agency,
                suggested_prompt=suggested_prompt,
                suggested_negative_prompt=local_draft.suggested_negative_prompt,
                suggested_genre=suggested_genre,
                suggested_bpm=suggested_bpm,
                suggested_bars=suggested_bars,
                suggested_action=suggested_action,
            )
            if daw_card is not None:
                action_cards.insert(0, daw_card)

        usage = TokenUsageRecord(
            provider_id=self.provider_id,
            acp_host_id=self.provider_id,
            model_id=resolved_model,
            input_tokens=stream_res.input_tokens if stream_res.has_real_usage else estimate_token_count(system_prompt + " " + msg),
            output_tokens=stream_res.output_tokens if stream_res.has_real_usage else estimate_token_count(raw_reply),
            cached_tokens=stream_res.cached_tokens,
            reasoning_tokens=stream_res.reasoning_tokens,
            total_tokens=stream_res.total_tokens if stream_res.has_real_usage else 0,
            latency_ms=stream_res.latency_ms,
            estimated=not stream_res.has_real_usage,
        )

        if on_chunk is not None:
            on_chunk(StreamChunkEvent(
                request_id=request.request_id,
                thread_id=request.thread_id,
                provider_id=self.provider_id,
                seq=99998,
                kind="usage",
                usage=usage,
                done=False,
            ))
            on_chunk(StreamChunkEvent(
                request_id=request.request_id,
                thread_id=request.thread_id,
                provider_id=self.provider_id,
                seq=99999,
                kind="done",
                done=True,
            ))

        tool_activities = [
            ToolActivityEvent(
                title=f"BYOK HTTPS: {self.display_name}",
                name=f"byok_{self.provider_preset}",
                kind="analyze",
                status="completed",
                summary=f"{resolved_model} ({stream_res.latency_ms}ms)",
                elapsed_ms=stream_res.latency_ms,
            ),
            *daw_activities,
        ]

        return AgentTurnResponse(
            request_id=request.request_id,
            thread_id=request.thread_id,
            provider_id=self.provider_id,
            provider_name=self.display_name,
            actual_provider_id=self.provider_id,
            actual_model_id=resolved_model,
            fallback_used=False,
            fallback_reason="",
            agency_mode=agency.value,
            reply_text=reply_text,
            suggested_prompt=suggested_prompt,
            suggested_negative_prompt=local_draft.suggested_negative_prompt if suggested_action in ("generate", "regenerate") else "",
            suggested_action=suggested_action,
            suggested_genre=suggested_genre,
            suggested_bpm=suggested_bpm,
            suggested_bars=suggested_bars,
            tool_notes=[f"BYOK HTTP: {self.display_name} ({resolved_model})"],
            tool_activities=tool_activities,
            action_cards=action_cards,
            daw_actions=valid_daw_actions,
            usage=usage,
            memory_applied=local_draft.memory_applied,
            streamed=on_chunk is not None,
            status="ok",
        )

    # ------------------------------------------------------------------
    # Fallback helper
    # ------------------------------------------------------------------
    def _build_fallback_response(
        self,
        request: AgentTurnRequest,
        agency: AgencyMode,
        local_draft: AgentTurnResponse,
        status: str,
        fallback_reason: str,
        intro: str,
    ) -> AgentTurnResponse:
        return AgentTurnResponse(
            request_id=request.request_id,
            thread_id=request.thread_id,
            provider_id=self.provider_id,
            provider_name=self.display_name,
            actual_provider_id="apollo_local",
            actual_model_id="apollo_local_fallback",
            fallback_used=True,
            fallback_reason=fallback_reason,
            auth_methods=self.cached_auth_methods(),
            agency_mode=agency.value,
            reply_text=f"{intro}\n\n{local_draft.reply_text}",
            suggested_prompt=local_draft.suggested_prompt,
            suggested_negative_prompt=local_draft.suggested_negative_prompt,
            suggested_action=local_draft.suggested_action,
            suggested_genre=local_draft.suggested_genre,
            suggested_bpm=local_draft.suggested_bpm,
            suggested_bars=local_draft.suggested_bars,
            tool_notes=[f"BYOK Fallback ({self.display_name}): {fallback_reason[:120]}", *local_draft.tool_notes],
            tool_activities=[
                ToolActivityEvent(
                    title=f"BYOK Auth/Fallback: {self.display_name}",
                    name="byok_fallback",
                    kind="tool",
                    status="error",
                    summary=f"{fallback_reason[:140]}; handled by Apollo Local",
                ),
                *local_draft.tool_activities,
            ],
            action_cards=local_draft.action_cards,
            daw_actions=local_draft.daw_actions,
            usage=TokenUsageRecord(
                provider_id="apollo_local",
                acp_host_id="apollo_local",
                model_id="apollo_local_fallback",
                input_tokens=local_draft.usage.input_tokens if local_draft.usage else 0,
                output_tokens=local_draft.usage.output_tokens if local_draft.usage else 0,
                latency_ms=local_draft.usage.latency_ms if local_draft.usage else 0,
                estimated=True,
            ),
            memory_applied=local_draft.memory_applied,
            status=status,
        )

    # ------------------------------------------------------------------
    # Preset request builders & SSE parsers
    # ------------------------------------------------------------------
    def _build_probe_request(self, api_key: Optional[str]) -> Tuple[str, Dict[str, str]]:
        headers: Dict[str, str] = {"Accept": "application/json"}
        if self.provider_preset == "gemini_api":
            if api_key:
                headers["x-goog-api-key"] = api_key
            return _normalize_gemini_probe_endpoint(self.base_url), headers
        if self.provider_preset == "anthropic_api":
            headers["anthropic-version"] = "2023-06-01"
            if api_key:
                headers["x-api-key"] = api_key
            return _normalize_anthropic_models_endpoint(self.base_url), headers
        if api_key:
            headers["Authorization"] = f"Bearer {api_key}"
        return _normalize_openai_models_endpoint(self.base_url), headers

    @staticmethod
    def _build_history_messages(request: AgentTurnRequest) -> List[Dict[str, str]]:
        out: List[Dict[str, str]] = []
        for turn in (request.history or [])[-8:]:
            if not isinstance(turn, dict):
                continue
            role_raw = str(turn.get("role", "user")).strip().lower()
            text_raw = str(turn.get("text", "")).strip()
            if not text_raw:
                continue
            if role_raw in ("agent", "assistant"):
                out.append({"role": "assistant", "content": text_raw[:800]})
            elif role_raw == "user":
                out.append({"role": "user", "content": text_raw[:800]})
        out.append({"role": "user", "content": request.message.strip()})
        return out

    def _build_stream_request(
        self,
        system_prompt: str,
        history_msgs: List[Dict[str, str]],
        api_key: Optional[str],
        include_stream_options: bool = True,
    ) -> Tuple[str, Dict[str, str], Dict[str, Any]]:
        model_id = self.model_id or _DEFAULT_MODELS.get(self.provider_preset, "gpt-4.1-mini")

        if self.provider_preset == "gemini_api":
            url = _normalize_gemini_stream_endpoint(self.base_url, model_id)
            headers = {
                "Content-Type": "application/json",
                "Accept": "text/event-stream",
            }
            if api_key:
                headers["x-goog-api-key"] = api_key
            contents = [
                {
                    "role": "model" if m["role"] == "assistant" else "user",
                    "parts": [{"text": m["content"]}],
                }
                for m in history_msgs
            ]
            body: Dict[str, Any] = {
                "systemInstruction": {"parts": [{"text": system_prompt}]},
                "contents": contents,
                "generationConfig": {"temperature": 0.4, "maxOutputTokens": 1024},
            }
            return url, headers, body

        if self.provider_preset == "anthropic_api":
            url = _normalize_anthropic_messages_endpoint(self.base_url)
            headers = {
                "Content-Type": "application/json",
                "Accept": "text/event-stream",
                "anthropic-version": "2023-06-01",
            }
            if api_key:
                headers["x-api-key"] = api_key
            body = {
                "model": model_id,
                "max_tokens": 1024,
                "system": system_prompt,
                "messages": history_msgs,
                "stream": True,
            }
            return url, headers, body

        # openai_api & openai_compatible
        url = _normalize_openai_chat_endpoint(self.base_url)
        headers = {
            "Content-Type": "application/json",
            "Accept": "text/event-stream",
        }
        if api_key:
            headers["Authorization"] = f"Bearer {api_key}"
        body = {
            "model": model_id,
            "messages": [{"role": "system", "content": system_prompt}, *history_msgs],
            "temperature": 0.4,
            "max_tokens": 1024,
            "stream": True,
        }
        if include_stream_options:
            body["stream_options"] = {"include_usage": True}
        return url, headers, body

    def _execute_http_stream(
        self,
        request: AgentTurnRequest,
        system_prompt: str,
        history_msgs: List[Dict[str, str]],
        api_key: Optional[str],
        on_chunk: Optional[StreamCallback],
        active: _ActiveHttpRequest,
    ) -> _ByokStreamResult:
        t0 = time.monotonic()
        timeout = max(5.0, float(self._config.timeout_seconds or 90.0))

        def _open(include_stream_options: bool) -> Any:
            url, headers, body = self._build_stream_request(
                system_prompt=system_prompt,
                history_msgs=history_msgs,
                api_key=api_key,
                include_stream_options=include_stream_options,
            )
            http_req = urllib.request.Request(
                url,
                data=json.dumps(body).encode("utf-8"),
                headers=headers,
                method="POST",
            )
            return self._urlopen(http_req, timeout=timeout)

        try:
            try:
                resp = _open(include_stream_options=True)
            except urllib.error.HTTPError as http_exc:
                # Some OpenAI-compatible servers reject `stream_options` with 400/422
                if (
                    self.provider_preset in ("openai_api", "openai_compatible")
                    and http_exc.code in (400, 422)
                ):
                    resp = _open(include_stream_options=False)
                else:
                    raise
        except urllib.error.HTTPError as exc:
            latency_ms = int((time.monotonic() - t0) * 1000)
            detail = self._safe_http_error_detail(exc, api_key)
            status = "auth_required" if exc.code in (401, 403) else "error"
            return _ByokStreamResult(
                success=False,
                status=status,
                error_message=f"HTTP {exc.code}: {detail}",
                latency_ms=latency_ms,
            )
        except (urllib.error.URLError, TimeoutError, OSError, ValueError) as exc:
            latency_ms = int((time.monotonic() - t0) * 1000)
            if active.cancel_event.is_set():
                return _ByokStreamResult(success=False, status="cancelled", latency_ms=latency_ms)
            reason = redact_secrets(str(exc), [api_key or ""])
            return _ByokStreamResult(
                success=False,
                status="error",
                error_message=f"Connection error: {reason[:200]}",
                latency_ms=latency_ms,
            )

        active.response = resp
        reply_parts: List[str] = []
        state: Dict[str, Any] = {
            "model_id": self.model_id,
            "input_tokens": 0,
            "output_tokens": 0,
            "cached_tokens": 0,
            "reasoning_tokens": 0,
            "total_tokens": 0,
            "has_real_usage": False,
            "seq": 0,
            "sse_error": "",
        }

        def _emit_text(delta: str) -> None:
            if not delta:
                return
            reply_parts.append(delta)
            if on_chunk is not None:
                state["seq"] += 1
                on_chunk(StreamChunkEvent(
                    request_id=request.request_id,
                    thread_id=request.thread_id,
                    provider_id=self.provider_id,
                    seq=int(state["seq"]),
                    kind="text",
                    delta=delta,
                    done=False,
                ))

        try:
            with resp:
                content_type = ""
                if hasattr(resp, "headers") and resp.headers is not None:
                    content_type = str(resp.headers.get("Content-Type", "")).lower()

                if "application/json" in content_type and "text/event-stream" not in content_type:
                    raw_body = resp.read().decode("utf-8", errors="replace")
                    self._consume_non_stream_json(raw_body, state, _emit_text)
                else:
                    event_name = ""
                    data_lines: List[str] = []
                    for raw_line in resp:
                        if active.cancel_event.is_set():
                            return _ByokStreamResult(
                                success=False,
                                status="cancelled",
                                reply_text="".join(reply_parts),
                                latency_ms=int((time.monotonic() - t0) * 1000),
                            )
                        line = (
                            raw_line.decode("utf-8", errors="replace")
                            if isinstance(raw_line, (bytes, bytearray))
                            else str(raw_line)
                        ).rstrip("\r\n")

                        if not line:
                            if data_lines:
                                payload_str = "\n".join(data_lines).strip()
                                data_lines.clear()
                                if payload_str == "[DONE]":
                                    break
                                self._consume_sse_payload(event_name, payload_str, state, _emit_text)
                                event_name = ""
                            continue

                        if line.startswith(":"):
                            continue
                        if line.startswith("event:"):
                            event_name = line[len("event:"):].strip()
                            continue
                        if line.startswith("data:"):
                            data_lines.append(line[len("data:"):].lstrip())
                            continue
                        # Fallback: raw JSON line without `data:` prefix
                        if line.startswith("{"):
                            self._consume_sse_payload(event_name, line, state, _emit_text)

                    if data_lines and not active.cancel_event.is_set():
                        payload_str = "\n".join(data_lines).strip()
                        if payload_str and payload_str != "[DONE]":
                            self._consume_sse_payload(event_name, payload_str, state, _emit_text)
        except Exception as exc:
            latency_ms = int((time.monotonic() - t0) * 1000)
            if active.cancel_event.is_set():
                return _ByokStreamResult(success=False, status="cancelled", latency_ms=latency_ms)
            reason = redact_secrets(str(exc), [api_key or ""])
            return _ByokStreamResult(
                success=False,
                status="error",
                error_message=f"Stream read error: {reason[:200]}",
                latency_ms=latency_ms,
            )

        latency_ms = int((time.monotonic() - t0) * 1000)
        if active.cancel_event.is_set():
            return _ByokStreamResult(success=False, status="cancelled", latency_ms=latency_ms)
        if state["sse_error"]:
            err_msg = redact_secrets(str(state["sse_error"]), [api_key or ""])
            low_err = err_msg.lower()
            is_auth = any(k in low_err for k in ("authentication", "unauthorized", "invalid api key", "api_key_invalid", "permission"))
            return _ByokStreamResult(
                success=False,
                status="auth_required" if is_auth else "error",
                error_message=err_msg[:200],
                latency_ms=latency_ms,
            )

        full_text = "".join(reply_parts).strip()
        if not full_text:
            return _ByokStreamResult(
                success=False,
                status="error",
                error_message="Provider returned an empty response.",
                latency_ms=latency_ms,
            )

        return _ByokStreamResult(
            success=True,
            status="ok",
            reply_text=full_text,
            model_id=str(state["model_id"] or self.model_id),
            input_tokens=int(state["input_tokens"]),
            output_tokens=int(state["output_tokens"]),
            cached_tokens=int(state["cached_tokens"]),
            reasoning_tokens=int(state["reasoning_tokens"]),
            total_tokens=int(state["total_tokens"]),
            has_real_usage=bool(state["has_real_usage"]),
            latency_ms=latency_ms,
        )

    def _consume_sse_payload(
        self,
        event_name: str,
        payload_str: str,
        state: Dict[str, Any],
        emit_text: Callable[[str], None],
    ) -> None:
        try:
            obj = json.loads(payload_str)
        except json.JSONDecodeError:
            return
        if not isinstance(obj, dict):
            return

        if "error" in obj and obj["error"]:
            err = obj["error"]
            state["sse_error"] = (
                str(err.get("message") or err) if isinstance(err, dict) else str(err)
            )
            return

        if self.provider_preset == "gemini_api":
            if obj.get("modelVersion"):
                state["model_id"] = str(obj["modelVersion"])
            candidates = obj.get("candidates")
            if isinstance(candidates, list) and candidates and isinstance(candidates[0], dict):
                content = candidates[0].get("content")
                if isinstance(content, dict) and isinstance(content.get("parts"), list):
                    for part in content["parts"]:
                        if isinstance(part, dict) and isinstance(part.get("text"), str) and not part.get("thought"):
                            emit_text(part["text"])
            usage_meta = obj.get("usageMetadata")
            if isinstance(usage_meta, dict):
                in_tok = int(usage_meta.get("promptTokenCount", 0) or 0)
                out_tok = int(usage_meta.get("candidatesTokenCount", 0) or 0)
                cached = int(usage_meta.get("cachedContentTokenCount", 0) or 0)
                thoughts = int(usage_meta.get("thoughtsTokenCount", 0) or 0)
                total = int(usage_meta.get("totalTokenCount", 0) or 0)
                if in_tok or out_tok or total:
                    state["input_tokens"] = in_tok
                    state["output_tokens"] = out_tok
                    state["cached_tokens"] = cached
                    state["reasoning_tokens"] = thoughts
                    state["total_tokens"] = total
                    state["has_real_usage"] = True
            return

        if self.provider_preset == "anthropic_api":
            ev_type = str(obj.get("type") or event_name or "")
            if ev_type == "message_start":
                msg_obj = obj.get("message")
                if isinstance(msg_obj, dict):
                    if msg_obj.get("model"):
                        state["model_id"] = str(msg_obj["model"])
                    u = msg_obj.get("usage")
                    if isinstance(u, dict):
                        if u.get("input_tokens") is not None:
                            state["input_tokens"] = int(u.get("input_tokens") or 0)
                            state["has_real_usage"] = True
                        if u.get("cache_read_input_tokens") is not None:
                            state["cached_tokens"] = int(u.get("cache_read_input_tokens") or 0)
            elif ev_type == "content_block_delta":
                delta = obj.get("delta")
                if isinstance(delta, dict) and delta.get("type") == "text_delta" and isinstance(delta.get("text"), str):
                    emit_text(delta["text"])
            elif ev_type == "message_delta":
                u = obj.get("usage")
                if isinstance(u, dict):
                    if u.get("output_tokens") is not None:
                        state["output_tokens"] = int(u.get("output_tokens") or 0)
                        state["has_real_usage"] = True
                    if u.get("input_tokens") is not None:
                        state["input_tokens"] = max(int(state["input_tokens"]), int(u.get("input_tokens") or 0))
                        state["has_real_usage"] = True
            elif ev_type == "error":
                err = obj.get("error")
                state["sse_error"] = str(err.get("message") if isinstance(err, dict) else err)
            return

        # openai_api / openai_compatible
        if obj.get("model"):
            state["model_id"] = str(obj["model"])
        choices = obj.get("choices")
        if isinstance(choices, list) and choices and isinstance(choices[0], dict):
            delta = choices[0].get("delta")
            if isinstance(delta, dict) and isinstance(delta.get("content"), str):
                emit_text(delta["content"])
            elif isinstance(choices[0].get("message"), dict):
                content_val = choices[0]["message"].get("content")
                if isinstance(content_val, str):
                    emit_text(content_val)
        usage = obj.get("usage")
        if isinstance(usage, dict):
            in_tok = int(usage.get("prompt_tokens", usage.get("input_tokens", 0)) or 0)
            out_tok = int(usage.get("completion_tokens", usage.get("output_tokens", 0)) or 0)
            total = int(usage.get("total_tokens", 0) or 0)
            raw_p_det = usage.get("prompt_tokens_details")
            raw_c_det = usage.get("completion_tokens_details")
            p_det: Dict[str, Any] = raw_p_det if isinstance(raw_p_det, dict) else {}
            c_det: Dict[str, Any] = raw_c_det if isinstance(raw_c_det, dict) else {}
            cached = int(p_det.get("cached_tokens", usage.get("cached_tokens", 0)) or 0)
            reasoning = int(c_det.get("reasoning_tokens", usage.get("reasoning_tokens", 0)) or 0)
            if in_tok or out_tok or total:
                state["input_tokens"] = in_tok
                state["output_tokens"] = out_tok
                state["cached_tokens"] = cached
                state["reasoning_tokens"] = reasoning
                state["total_tokens"] = total
                state["has_real_usage"] = True

    def _consume_non_stream_json(
        self,
        raw_body: str,
        state: Dict[str, Any],
        emit_text: Callable[[str], None],
    ) -> None:
        try:
            parsed = json.loads(raw_body)
        except json.JSONDecodeError:
            return
        if isinstance(parsed, list):
            for item in parsed:
                if isinstance(item, dict):
                    self._consume_sse_payload("", json.dumps(item), state, emit_text)
        elif isinstance(parsed, dict):
            if self.provider_preset == "anthropic_api" and isinstance(parsed.get("content"), list):
                if parsed.get("model"):
                    state["model_id"] = str(parsed["model"])
                for block in parsed["content"]:
                    if isinstance(block, dict) and block.get("type") == "text" and isinstance(block.get("text"), str):
                        emit_text(block["text"])
                u = parsed.get("usage")
                if isinstance(u, dict):
                    state["input_tokens"] = int(u.get("input_tokens", 0) or 0)
                    state["output_tokens"] = int(u.get("output_tokens", 0) or 0)
                    state["cached_tokens"] = int(u.get("cache_read_input_tokens", 0) or 0)
                    state["has_real_usage"] = True
            else:
                self._consume_sse_payload("", raw_body, state, emit_text)

    @staticmethod
    def _safe_http_error_detail(exc: urllib.error.HTTPError, api_key: Optional[str]) -> str:
        detail = str(exc.reason or "")
        try:
            raw = exc.read(512)
            if raw:
                body_text = raw.decode("utf-8", errors="replace").strip()
                try:
                    parsed = json.loads(body_text)
                    if isinstance(parsed, dict):
                        err = parsed.get("error")
                        if isinstance(err, dict) and err.get("message"):
                            detail = str(err["message"])
                        elif isinstance(err, str):
                            detail = err
                except json.JSONDecodeError:
                    detail = body_text[:160]
        except Exception:
            pass
        return redact_secrets(detail[:180], [api_key or ""])
