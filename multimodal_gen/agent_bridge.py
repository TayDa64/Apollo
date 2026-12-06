"""
Provider-Agnostic Producer Agent Bridge for Apollo (Slice 1 Foundation).

Facade & orchestration layer connecting Apollo's desktop Chat|Builder Agent Rail
to:
- Built-in `ApolloLocalAdapter` (PromptParser + Genre DNA KB + optional Gemma 4)
- Universal ACP (Agent Client Protocol) stdio client (`AcpStdioAdapter`) spawning
  any user-installed ACP-capable CLI agent (Gemini CLI, Claude Code ACP, Codex
  ACP, Copilot CLI, or custom ACP commands) using existing subscription logins
- Persistent multi-thread history & progressive learning (`AgentMemoryStore`)
- User settings for Skills, Knowledgebases, Tools, ACP Hosts & Telemetry Opt-Ins
- Privacy-first per-ACP-host token usage tracking (`AgentUsageTracker`)
- Modular extension registry (`AgentModuleRegistry`) for Slices 2-4+
"""

from __future__ import annotations

from datetime import datetime, timezone
import json
import os
from pathlib import Path
import re
import shutil
import socket
import tempfile
import threading
import time
import uuid
from typing import Any, Callable, Dict, List, Literal, Optional, Tuple
import urllib.error
import urllib.parse
import urllib.request

from .agent_runtime.acp_client import (
    AcpStdioSession,
    default_terminal_auth_method,
    is_login_terminal_active,
    launch_terminal_login,
    resolve_acp_command,
)
from .agent_runtime.byok_http import ByokHttpAdapter
from .agent_runtime.contracts import (
    AgencyMode,
    AgentActionCard,
    AgentProviderAdapter,
    AgentTurnRequest,
    AgentTurnResponse,
    ProviderInfo,
    StreamCallback,
    StreamChunkEvent,
    TokenUsageRecord,
    ToolActivityEvent,
    chunk_text_for_stream,
)
from .agent_runtime.daw_tools import (
    DAW_TOOL_SPECS,
    SERVER_BRIDGE_TOOLS,
    SERVER_SCORE_PLAN_TOOLS,
    build_daw_action_card,
    build_daw_tools_prompt_instructions,
    execute_server_tool,
    extract_and_strip_daw_actions,
    format_daw_state_for_prompt,
    infer_offline_daw_actions,
    is_song_generation_request,
    validate_daw_actions,
)
from .agent_runtime.frontier_harvester import harvest_frontier_generation
from .agent_runtime.gepa_evolver import GepaGenrePackEvolver
from .agent_runtime.memory import AgentMemoryStore
from .agent_runtime.model_registry import (
    CheckpointPromotionError,
    ModelCheckpointRegistry,
)
from .agent_runtime.modules import AgentModuleRegistry
from .agent_runtime.secrets import SecretStore, create_default_secret_store
from .agent_runtime.settings import (
    AcpHostConfig,
    AgentSettingsStore,
    ProviderInstanceConfig,
    build_model_storage_snapshot,
    default_provider_registry_entries,
    resolve_agent_config_dir,
)
from .agent_runtime.usage import AgentUsageTracker, estimate_token_count


_chunk_text_for_stream = chunk_text_for_stream


# Curated music-production orchestration cues for fast, deterministic offline advice
_GENRE_ORCHESTRATION_KB: Dict[str, Dict[str, Any]] = {
    "ethiopian": {
        "bpm": 106,
        "instruments": ["krar", "masenqo", "washint flute", "kebero percussion", "warm upright bass"],
        "notes": "Use Tezeta or Bati pentatonic phrasing with call-and-response between washint and krar over a 6/8 or syncopated kebero pocket.",
    },
    "eskista": {
        "bpm": 124,
        "instruments": ["kebero drums", "krar", "masenqo", "washint", "punchy sub bass"],
        "notes": "Drive shoulder-dance energy with sharp kebero accents and rhythmic krar ostinatos leaving space in the midrange.",
    },
    "g_funk": {
        "bpm": 92,
        "instruments": ["Moog sine lead", "talkbox/rhodes chords", "deep analog synth bass", "laid-back boom kick & crisp clap"],
        "notes": "Keep a swung 90-96 BPM pocket with portamento high synth lead gliding over warm electric piano voicings.",
    },
    "trap": {
        "bpm": 140,
        "instruments": ["808 glide sub", "crisp trap hi-hats", "dark bell/pluck", "atmospheric pad"],
        "notes": "Anchor half-time snares on beat 3 with sparse dark chords so the 808 glides carry harmonic weight.",
    },
    "lofi": {
        "bpm": 82,
        "instruments": ["warm Rhodes", "dusty jazz drums", "muted upright bass", "vinyl crackle pad"],
        "notes": "Favor maj7/min9 extended chords with gentle swing and low-pass warmth.",
    },
    "boom_bap": {
        "bpm": 90,
        "instruments": ["chopped soul keys", "punchy acoustic kick & snare", "jazz bassline", "horn stabs"],
        "notes": "Lean into dusty swung drum breaks and short rhythmic chord chops.",
    },
    "rnb": {
        "bpm": 96,
        "instruments": ["lush electric piano", "warm sub bass", "finger-snap groove", "velvet vocal pad"],
        "notes": "Build lush 9th/11th chord voicings with clean low-end separation and expressive space.",
    },
    "jazz_hop": {
        "bpm": 88,
        "instruments": ["Rhodes piano", "walking upright bass", "brushed kit", "mellow muted trumpet"],
        "notes": "Pair ii-V-I jazz turnarounds with a steady head-nod hip-hop groove.",
    },
}

_REFINE_VERBS = (
    "make it", "make the", "add ", "remove ", "drop ", "raise ", "lower ",
    "more ", "less ", "warmer", "darker", "brighter", "faster", "slower",
    "change ", "swap ", "replace ", "keep ", "without ", "no ", "switch ",
)

_QUESTION_STARTERS = (
    "what ", "what's ", "whats ", "how ", "why ", "which ", "who ", "where ", "when ",
    "suggest ", "recommend ", "can you ", "could you ", "would you ", "do you ", "is ", "are ",
    "help me ", "ideas for", "tips for", "explain ", "define ", "tell me ",
)

_EXPLANATION_STARTERS = (
    "how does ", "how do ", "what is ", "what are ", "what's ", "whats ",
    "why does ", "why is ", "why do ", "explain ", "can you explain",
    "tell me about ", "define ", "difference between ", "who are you",
    "what can you do",
)

_ORCHESTRATION_QUERY_TOKENS = (
    "instrument", "instruments", "chord", "chords", "progression",
    "groove", "vibe", "arrangement", "drum", "drums", "bass",
    "melody", "lead", "sound", "fit", "fits", "work well", "use for", "go with",
)

_GREETING_RE = re.compile(
    r"^\s*(?:hi|hello|hey|yo|sup|howdy|thanks|thank\s+you|thx|ok|okay|cool|nice|got\s+it|"
    r"awesome|great|sounds\s+(?:good|great|awesome|cool)|good\s+job|nice\s+job|"
    r"test(?:ing)?(?:\s+\d+)?|ping|help|"
    r"good\s+morning|good\s+afternoon|good\s+evening|bye|goodbye)"
    r"(?:\s+(?:so\s+much|a\s+lot|man|bro|buddy|apollo|there|again|for\s+the\s+help))?[!.?\s]*$",
    re.IGNORECASE,
)

_DATE_TIME_RE = re.compile(
    r"\b(?:what\s+day|what\s+date|today'?s\s+date|current\s+date|what\s+time|"
    r"current\s+time|day\s+of\s+the\s+week|what\s+year|what\s+month|is\s+it\s+today)\b",
    re.IGNORECASE,
)

_SESSION_INFO_RE = re.compile(
    r"\b(?:what(?:'s|s|\s+is|\s+are)?\s+(?:my|the|our|current)\s+"
    r"(?:bpm|tempo|key|scale|genre|tracks?|bars?|project|session|clip)|"
    r"what\s+(?:bpm|tempo|key|scale|genre)(?:\s+(?:am\s+i|is\s+this|are\s+we))?(?:[?\s]*$|\b)|"
    r"(?:my|current)\s+(?:bpm|tempo|key|scale|genre|tracks?|session|project)\s*[?]?$|"
    r"how\s+many\s+tracks|list\s+(?:my\s+)?tracks|"
    r"show\s+(?:my\s+)?(?:session|context|bpm|key|tracks))\b",
    re.IGNORECASE,
)

_CREATE_ACTION_RE = re.compile(
    r"\b(?:make|create|generate|build|compose|write|craft|render|produce|draft|cook\s+up|lay\s+down)\b"
    r".*\b(?:beat|track|song|groove|loop|melody|bassline|chord|progression|arrangement|piece|vibe|instrumental|pad|synth)\b",
    re.IGNORECASE,
)

_DEFAULT_LOCAL_LLM_URL = "http://127.0.0.1:8091/v1/chat/completions"

_PROMPT_LINE_RE = re.compile(
    r"(?im)^\s*(?:[-*>]\s*)?(?:`+PROMPT\s*:`+|(?:\*{1,2}|`+)?PROMPT(?:\*{1,2}|`+)?\s*:\s*(?:\*{1,2})?)\s*(.+?)\s*$"
)

_PROMPT_LINE_STRIP_RE = re.compile(
    r"(?im)^\s*(?:[-*>]\s*)?(?:`+PROMPT\s*:`+|(?:\*{1,2}|`+)?PROMPT(?:\*{1,2}|`+)?\s*:).*$"
)

_AUDIO_CONCEPT_ANSWERS: List[Tuple[Tuple[str, ...], str]] = [
    (
        ("sidechain",),
        "Sidechain compression uses an external key signal (usually the kick drum) to trigger gain reduction on another track (like bass or pads). Each time the kick hits, the compressor briefly ducks the bass, clearing low-end masking and creating a rhythmic pumping pocket. Start with a 3:1 to 6:1 ratio, fast attack (1-10 ms), and a release timed to the groove (around 40-120 ms or synced to an 8th/16th note).",
    ),
    (
        ("compression", "compressor"),
        "A compressor reduces dynamic range by attenuating audio that rises above your threshold according to the ratio. Attack controls how fast it grabs transients (slower lets punch through; faster tames peaks), release controls how quickly gain recovers, and makeup gain restores perceived loudness.",
    ),
    (
        ("eq", "equaliz", "high-pass", "high pass", "low-pass", "low pass"),
        "EQ shapes tonal balance and carves space between overlapping instruments. A good starting point is high-passing non-bass elements around 80-120 Hz so kick and sub stay clean, making subtle subtractive cuts in muddy 200-400 Hz buildup, and adding gentle air above 8-10 kHz where needed.",
    ),
    (
        ("lufs", "mastering", "headroom", "ceiling", "limiter"),
        "For clean mastering translation, leave roughly -6 dBFS of peak headroom on your mix bus before limiting. Streaming targets typically sit around -14 LUFS integrated (with -1.0 dBTP true-peak ceiling), while club/hip-hop masters often sit louder around -9 to -11 LUFS if the dynamics hold up.",
    ),
    (
        ("reverb", "delay"),
        "Use send/return buses for reverb and delay so your dry signal stays upfront. High-pass the reverb return around 150-250 Hz and low-pass around 6-8 kHz to prevent mud, and set pre-delay (15-40 ms) so vocal or lead transients stay crisp before the tail blooms.",
    ),
    (
        ("swing", "groove", "humaniz"),
        "Swing delays off-beat subdivisions (typically the second 8th or 16th note) to create a relaxed, head-nod bounce. Even subtle 54-60% swing paired with slight velocity variation and micro-timing offsets keeps programmed drums and keys feeling alive.",
    ),
]


def _normalize_chat_endpoint(raw_url: str) -> str:
    url = str(raw_url or "").strip().rstrip("/")
    if not url:
        return ""
    if url.endswith("/chat/completions"):
        return url
    if url.endswith("/v1"):
        return f"{url}/chat/completions"
    return f"{url}/v1/chat/completions"


def _is_tcp_endpoint_reachable(url: str, timeout: float = 0.25) -> bool:
    try:
        parsed = urllib.parse.urlparse(url)
        host = parsed.hostname
        if not host:
            return False
        port = parsed.port or (443 if parsed.scheme == "https" else 80)
        with socket.create_connection((host, port), timeout=max(0.05, timeout)):
            return True
    except OSError:
        return False


def _strip_think_blocks(text: str) -> str:
    cleaned = str(text or "")
    # Strip standard <think>...</think> reasoning tags
    cleaned = re.sub(r"<think>.*?</think>", "", cleaned, flags=re.DOTALL | re.IGNORECASE)
    # Strip Gemma 4 native thought/tool blocks (<|channel>thought...<channel|>, <|tool_call>...<tool_call|>)
    cleaned = re.sub(r"<\|channel>thought.*?<channel\|>", "", cleaned, flags=re.DOTALL | re.IGNORECASE)
    cleaned = re.sub(r"<\|tool_call>.*?<tool_call\|>", "", cleaned, flags=re.DOTALL | re.IGNORECASE)
    cleaned = re.sub(r"<\|tool_response>.*?<tool_response\|>", "", cleaned, flags=re.DOTALL | re.IGNORECASE)
    # Truncate at any remaining leaked Gemma 4 control tokens
    cleaned = re.split(r"<\|(?:turn|channel|tool_call|tool_response)>|<(?:turn|channel|tool_call|tool_response)\|>", cleaned, maxsplit=1)[0]
    cleaned = cleaned.replace('<|"|>', '"')
    return cleaned.strip()


def _extract_prompt_line(text: str) -> str:
    """Extract a `PROMPT:` line even if wrapped in markdown bold/backticks/bullets."""
    m = _PROMPT_LINE_RE.search(text or "")
    if not m:
        return ""
    val = m.group(1).strip()
    # Strip matching markdown/quote wrappers cleanly
    while len(val) >= 2 and (
        (val.startswith("**") and val.endswith("**"))
        or (val.startswith("`") and val.endswith("`"))
        or (val.startswith('"') and val.endswith('"'))
        or (val.startswith("'") and val.endswith("'"))
    ):
        if val.startswith("**") and val.endswith("**"):
            val = val[2:-2].strip()
        else:
            val = val[1:-1].strip()
    return val


def _strip_prompt_lines(text: str) -> str:
    """Remove any `PROMPT:` lines (plain or markdown-decorated) from reply prose."""
    return _PROMPT_LINE_STRIP_RE.sub("", text or "").strip()


def _build_action_cards(
    agency_mode: AgencyMode,
    suggested_prompt: str,
    suggested_negative_prompt: str,
    suggested_genre: str,
    suggested_bpm: int,
    suggested_bars: int,
    suggested_action: str,
) -> List[AgentActionCard]:
    """Construct mode-aware clickable/auto-executable action cards for the JUCE rail."""
    cards: List[AgentActionCard] = []
    requires_confirm = agency_mode == AgencyMode.ASK
    if suggested_prompt and suggested_action in ("generate", "regenerate"):
        label = "Confirm & Generate" if requires_confirm else "Generate This"
        cards.append(AgentActionCard(
            action_type=suggested_action,
            label=label,
            description=f"Render {suggested_bars or 8} bars"
                        + (f" at {suggested_bpm} BPM" if suggested_bpm else ""),
            params={
                "prompt": suggested_prompt,
                "negative_prompt": suggested_negative_prompt,
                "genre": suggested_genre,
                "bpm": suggested_bpm,
                "bars": suggested_bars,
            },
            requires_confirmation=requires_confirm,
            undoable=True,
        ))
    if suggested_bpm >= 40:
        cards.append(AgentActionCard(
            action_type="set_bpm",
            label=f"Set {suggested_bpm} BPM",
            description="Update project transport tempo (undoable)",
            params={"bpm": suggested_bpm},
            requires_confirmation=requires_confirm,
            undoable=True,
        ))
    return cards


class ApolloLocalAdapter(AgentProviderAdapter):
    """Built-in local Apollo producer orchestrator (Gemma 4 via llama-server + offline fallback)."""

    provider_id = "apollo_local"
    display_name = "Apollo Local"
    auth_mode = "local"
    transport = "local"
    driver_kind = "apollo_local"
    provider_preset = ""
    acp_host_id = "apollo_local"
    command = "builtin"
    requires_api_key = False
    custom = False

    def __init__(
        self,
        endpoint_url: Optional[str] = None,
        urlopen_fn: Optional[Callable[..., Any]] = None,
        connect_timeout: float = 0.25,
        read_timeout: float = 15.0,
        settings_store: Optional[AgentSettingsStore] = None,
    ) -> None:
        self._endpoint_url = endpoint_url
        self._urlopen = urlopen_fn or urllib.request.urlopen
        self._connect_timeout = max(0.05, float(connect_timeout))
        self._read_timeout = max(1.0, float(read_timeout))
        self._settings = settings_store
        self.model_id = os.getenv("APOLLO_NEURAL_MODEL", "").strip() or "apollo_local_orchestrator"

    def is_available(self) -> bool:
        return True

    def auth_status(self) -> str:
        return "ready"

    def probe(self, timeout_seconds: float = 8.0) -> Dict[str, Any]:
        t0 = time.monotonic()
        ep = self._resolve_llm_endpoint(probe_loopback=True)
        model = os.getenv("APOLLO_NEURAL_MODEL", "").strip() or ("gemma-4-e4b-it" if ep else "apollo_local_orchestrator")
        return {
            "provider_id": self.provider_id,
            "driver_kind": "apollo_local",
            "available": True,
            "auth_status": "ready",
            "status_detail": self.status_detail(),
            "model_id": model,
            "auth_methods": [],
            "latency_ms": int((time.monotonic() - t0) * 1000),
        }

    def status_detail(self) -> str:
        if self._resolve_llm_endpoint(probe_loopback=False):
            return "Ready (Local Orchestrator + Gemma 4)"
        if os.getenv("APOLLO_NEURAL_MODEL"):
            return "Ready (Local Orchestrator + Gemma 4)"
        if not os.getenv("PYTEST_CURRENT_TEST") and _is_tcp_endpoint_reachable(_DEFAULT_LOCAL_LLM_URL, timeout=0.15):
            return "Ready (Local Orchestrator + Gemma 4)"
        return "Ready (Built-in Music Knowledge & Parser)"

    def run_turn(self, request: AgentTurnRequest) -> AgentTurnResponse:
        return self._execute_local(request, context_bundle=None)

    def run_turn_stream(
        self,
        request: AgentTurnRequest,
        on_chunk: Optional[StreamCallback] = None,
        context_bundle: Optional[Dict[str, Any]] = None,
    ) -> AgentTurnResponse:
        resp = self._execute_local(request, context_bundle=context_bundle)
        if on_chunk is not None:
            seq = 1
            for ev in resp.tool_activities:
                on_chunk(StreamChunkEvent(
                    request_id=request.request_id,
                    thread_id=request.thread_id,
                    provider_id=self.provider_id,
                    seq=seq,
                    kind="tool_call",
                    tool_activity=ev,
                    done=False,
                ))
                seq += 1
            for delta in _chunk_text_for_stream(resp.reply_text):
                on_chunk(StreamChunkEvent(
                    request_id=request.request_id,
                    thread_id=request.thread_id,
                    provider_id=self.provider_id,
                    seq=seq,
                    kind="text",
                    delta=delta,
                    done=False,
                ))
                seq += 1
            if resp.usage is not None:
                on_chunk(StreamChunkEvent(
                    request_id=request.request_id,
                    thread_id=request.thread_id,
                    provider_id=self.provider_id,
                    seq=seq,
                    kind="usage",
                    usage=resp.usage,
                    done=False,
                ))
                seq += 1
            on_chunk(StreamChunkEvent(
                request_id=request.request_id,
                thread_id=request.thread_id,
                provider_id=self.provider_id,
                seq=seq,
                kind="done",
                done=True,
            ))
            resp.streamed = True
        return resp

    def _resolve_llm_endpoint(self, *, probe_loopback: bool = True) -> Optional[str]:
        explicit = str(self._endpoint_url or "").strip()
        if explicit:
            return _normalize_chat_endpoint(explicit)

        env_ep = os.getenv("APOLLO_NEURAL_ENDPOINT", "").strip()
        if env_ep:
            return _normalize_chat_endpoint(env_ep)

        if not probe_loopback:
            return None

        # Avoid accidental live localhost probes during isolated pytest runs unless opted in
        if os.getenv("PYTEST_CURRENT_TEST") and os.getenv("APOLLO_LOCAL_LLM_AUTODETECT", "").strip() != "1":
            return None

        if _is_tcp_endpoint_reachable(_DEFAULT_LOCAL_LLM_URL, timeout=self._connect_timeout):
            return _DEFAULT_LOCAL_LLM_URL
        return None

    def _query_local_gemma4(
        self,
        endpoint: str,
        request: AgentTurnRequest,
        context_bundle: Optional[Dict[str, Any]],
        intent: str,
    ) -> Optional[Dict[str, Any]]:
        """Query local Gemma 4 / OpenAI-compatible chat endpoint with bounded timeout."""
        model_id = os.getenv("APOLLO_NEURAL_MODEL", "").strip() or "gemma-4-e4b-it"
        system_prompt = self._build_local_llm_system_prompt(request, context_bundle, intent)
        messages: List[Dict[str, str]] = [{"role": "system", "content": system_prompt}]

        for turn in (request.history or [])[-6:]:
            if not isinstance(turn, dict):
                continue
            role_raw = str(turn.get("role", "user")).strip().lower()
            text_raw = str(turn.get("text", "")).strip()
            if not text_raw:
                continue
            if role_raw in ("agent", "assistant"):
                messages.append({"role": "assistant", "content": text_raw[:500]})
            elif role_raw == "user":
                messages.append({"role": "user", "content": text_raw[:500]})

        messages.append({"role": "user", "content": request.message.strip()})

        body: Dict[str, Any] = {
            "model": model_id,
            "messages": messages,
            "temperature": 0.4,
            "max_tokens": 512,
            "stop": ["<|turn>", "<turn|>"],
            "chat_template_kwargs": {"enable_thinking": False},
        }
        headers = {"Content-Type": "application/json", "Accept": "application/json"}
        api_key = os.getenv("APOLLO_NEURAL_API_KEY", "").strip()
        if api_key:
            headers["Authorization"] = f"Bearer {api_key}"

        def _post(payload_dict: Dict[str, Any]) -> bytes:
            http_req = urllib.request.Request(
                endpoint,
                data=json.dumps(payload_dict).encode("utf-8"),
                headers=headers,
                method="POST",
            )
            with self._urlopen(http_req, timeout=self._read_timeout) as resp:
                return resp.read()

        t_llm = time.monotonic()
        try:
            try:
                raw_bytes = _post(body)
            except urllib.error.HTTPError as http_exc:
                # Some strict OpenAI-compatible servers reject unknown `chat_template_kwargs` with 400/422
                if http_exc.code in (400, 422) and "chat_template_kwargs" in body:
                    retry_body = {k: v for k, v in body.items() if k != "chat_template_kwargs"}
                    raw_bytes = _post(retry_body)
                else:
                    raise
            latency_ms = int((time.monotonic() - t_llm) * 1000)
            envelope = json.loads(raw_bytes.decode("utf-8"))
            choices = envelope.get("choices") or []
            if not choices or not isinstance(choices[0], dict):
                return None
            msg_obj = choices[0].get("message") or {}
            content = _strip_think_blocks(str(msg_obj.get("content") or ""))
            if not content:
                return None
            raw_usage = envelope.get("usage") if isinstance(envelope.get("usage"), dict) else {}
            return {
                "content": content,
                "model_id": str(envelope.get("model") or model_id),
                "usage": raw_usage,
                "latency_ms": latency_ms,
            }
        except (urllib.error.URLError, TimeoutError, OSError, ValueError, KeyError, json.JSONDecodeError):
            return None

    @staticmethod
    def _build_local_llm_system_prompt(
        request: AgentTurnRequest,
        context_bundle: Optional[Dict[str, Any]],
        intent: str,
    ) -> str:
        now_local = datetime.now().astimezone()
        tz_label = now_local.strftime("%Z").strip()
        date_str = now_local.strftime("%A, %B %d, %Y at %I:%M %p")
        if tz_label:
            date_str = f"{date_str} ({tz_label})"

        sections: List[str] = [
            "You are Apollo's built-in DAW Producer Agent (powered by local Gemma 4).",
            f"Current local date and time: {date_str}.",
            f"Agency mode: {request.agency_mode}. Respond concisely in plain English (no raw tool-call XML or special control tags; only use a fenced daw_actions JSON block when applying DAW edits or offline sandbox_exec scripts). Keep replies accurate and directly helpful.",
        ]

        if request.session_context.attached:
            ctx_block = request.session_context.format_prompt_block()
            if not ctx_block:
                fallback_parts: List[str] = []
                if request.bpm > 0:
                    fallback_parts.append(f"BPM={request.bpm}")
                if request.key:
                    fallback_parts.append(f"Key={request.key}")
                if request.genre:
                    fallback_parts.append(f"Genre={request.genre}")
                if request.bars > 0:
                    fallback_parts.append(f"Bars={request.bars}")
                if request.tracks:
                    fallback_parts.append("Tracks=" + ", ".join(request.tracks[:12]))
                if fallback_parts:
                    ctx_block = "[Session Context] " + " | ".join(fallback_parts)
            if ctx_block:
                sections.append(ctx_block)
            if request.session_context.daw_state:
                daw_block = format_daw_state_for_prompt(request.session_context.daw_state)
                if daw_block:
                    sections.append(daw_block)
        else:
            sections.append("[Session Context] Detached by user.")

        if request.active_prompt and intent in ("refine", "create"):
            sections.append(f"[Active Prompt] {request.active_prompt}")
        if request.negative_prompt and intent in ("refine", "create"):
            sections.append(f"[Exclude] {request.negative_prompt}")

        active_settings = (context_bundle or {}).get("settings_store")
        daw_instructions = build_daw_tools_prompt_instructions(
            enabled_tool_ids=request.enabled_tool_ids,
            settings_store=active_settings if isinstance(active_settings, AgentSettingsStore) else None,
        )
        if daw_instructions:
            sections.append(daw_instructions)

        if context_bundle:
            if context_bundle.get("genre_pack_brief") and intent in ("create", "refine", "orchestration_question"):
                sections.append("[Active GenrePack Tier-1 Brief]\n" + str(context_bundle["genre_pack_brief"]))
            if context_bundle.get("skill_prompt_block"):
                sections.append("[Enabled Skills]\n" + str(context_bundle["skill_prompt_block"]))
            if context_bundle.get("kb_prompt_block"):
                sections.append("[Enabled Knowledgebases]\n" + str(context_bundle["kb_prompt_block"]))
            if context_bundle.get("memory_prompt_block"):
                sections.append("[Learned Studio Memory]\n" + str(context_bundle["memory_prompt_block"]))

        if intent == "daw_edit":
            sections.append(
                "The user is requesting direct DAW edits (mixer, transport, FX, or MIDI). "
                "Confirm the edits concisely and append the matching fenced `daw_actions` JSON array. "
                "Do NOT output a `PROMPT:` line and do NOT suggest clicking 'Generate This'."
            )
        elif intent == "conversational":
            sections.append(
                "The user is asking a conversational, general, date/time, session-inspection, or music-theory question. "
                "Answer directly and concisely in plain text. When asked about BPM, key, genre, or tracks, always report the live values from [Session Context] above (they override earlier chat turns). "
                "Do NOT output a `PROMPT:` line and do NOT suggest clicking 'Generate This'."
            )
        else:
            sections.append(
                "The user wants music creation, arrangement orchestration, or prompt refinement. "
                "Give a concise producer response and include a single line starting with `PROMPT:` containing the ready-to-render prompt."
            )

        return "\n\n".join(sections)

    @staticmethod
    def _classify_intent(
        msg: str,
        lower: str,
        request: AgentTurnRequest,
        has_explicit_bpm: bool,
        kb_entry: Optional[Dict[str, Any]],
    ) -> str:
        """Classify a turn into 'daw_edit' | 'conversational' | 'orchestration_question' | 'refine' | 'create'."""
        if _GREETING_RE.match(lower):
            return "conversational"
        if _DATE_TIME_RE.search(lower):
            return "conversational"
        if _SESSION_INFO_RE.search(lower):
            return "conversational"
        if infer_offline_daw_actions(msg, request.session_context.daw_state) and not is_song_generation_request(msg):
            return "daw_edit"

        is_question = (
            msg.endswith("?")
            or any(lower.startswith(q) for q in _QUESTION_STARTERS)
            or any(lower.startswith(q) for q in _EXPLANATION_STARTERS)
        )
        if is_question:
            is_explainer = any(
                lower.startswith(e)
                for e in ("how does ", "how do ", "what is ", "what are ", "what's ", "whats ", "why does ", "why is ", "why do ", "explain ", "define ", "difference between ", "who are you")
            )
            if _CREATE_ACTION_RE.search(lower) and not is_explainer:
                if request.active_prompt and any(v in lower for v in _REFINE_VERBS):
                    return "refine"
                return "create"
            if (
                kb_entry is not None
                and any(tok in lower for tok in _ORCHESTRATION_QUERY_TOKENS)
                and not is_explainer
            ):
                return "orchestration_question"
            return "conversational"

        if any(lower.startswith(e) for e in ("explain ", "define ", "tell me about ", "tell me a joke", "who are you")):
            return "conversational"

        if bool(request.active_prompt) and (
            any(v in lower for v in _REFINE_VERBS)
            or has_explicit_bpm
            or request.mode == "refine"
        ):
            return "refine"

        return "create"

    @staticmethod
    def _build_offline_conversational_reply(msg: str, lower: str, request: AgentTurnRequest) -> str:
        """Deterministic, direct answer for general/session/theory questions when llama-server is offline."""
        if _GREETING_RE.match(lower):
            return "Hey! I'm Apollo's local Producer Agent. Ask me about your current session, mixing or theory questions, or describe a track you want to build."

        if _DATE_TIME_RE.search(lower):
            now_local = datetime.now().astimezone()
            tz_label = now_local.strftime("%Z").strip()
            formatted = now_local.strftime("%A, %B %d, %Y (%I:%M %p")
            formatted += f" {tz_label})" if tz_label else ")"
            return f"Today is {formatted}."

        if _SESSION_INFO_RE.search(lower):
            ctx = request.session_context
            if not ctx.attached:
                return (
                    "Session Context is currently detached (click the Context chip above the composer to attach it). "
                    + (f"Last known transport tempo: {request.bpm} BPM." if request.bpm > 0 else "Attach it so I can read your live BPM, key, and tracks.")
                )
            bpm = ctx.bpm or request.bpm
            ref_bpm = ctx.reference_bpm
            key = ctx.key or request.key
            genre = ctx.genre or request.genre
            bars = ctx.bars or request.bars
            tracks = ctx.tracks or request.tracks

            if ("bpm" in lower or "tempo" in lower) and "track" not in lower and "key" not in lower:
                if bpm > 0:
                    if ref_bpm >= 40 and ref_bpm != bpm:
                        return f"Your current session tempo is {bpm} BPM (generated/loaded at {ref_bpm} BPM)."
                    return f"Your current session tempo is {bpm} BPM."
                return "No active BPM is currently attached in your session context."

            if ("key" in lower or "scale" in lower) and "bpm" not in lower and "track" not in lower:
                if key:
                    return f"Your current session key is {key}."
                return "No musical key is currently set in your session context."

            if "track" in lower and "bpm" not in lower and "key" not in lower:
                if tracks:
                    return f"Your session has {len(tracks)} track(s): {', '.join(tracks)}."
                return "There are currently no named tracks in your attached session context."

            parts: List[str] = []
            if bpm > 0:
                parts.append(f"{bpm} BPM")
            if key:
                parts.append(f"key {key}")
            if genre:
                parts.append(f"genre {genre}")
            if bars > 0:
                parts.append(f"{bars} bars")
            if tracks:
                parts.append(f"{len(tracks)} tracks ({', '.join(tracks[:8])})")
            if parts:
                return "Your current session context: " + ", ".join(parts) + "."
            return "Your session context is attached, but no BPM, key, or tracks are populated yet."

        for keywords, explanation in _AUDIO_CONCEPT_ANSWERS:
            if any(k in lower for k in keywords):
                return explanation

        if "who are you" in lower or "what can you do" in lower:
            return (
                "I'm Apollo's built-in Producer Agent. I can inspect your live session context (BPM, key, tracks), "
                "answer music production and mixing questions, craft generation prompts, or refine your active arrangement."
            )

        return (
            "Local Gemma 4 (llama-server) is currently offline, so I'm running in lightweight offline mode. "
            "Start llama-server on port 8091 (or switch to an ACP CLI host) for open-ended chat, "
            "or ask me about your session BPM/key/tracks, mixing concepts, or a track idea to produce."
        )

    def _execute_local(
        self,
        request: AgentTurnRequest,
        context_bundle: Optional[Dict[str, Any]] = None,
        *,
        allow_llm: bool = True,
    ) -> AgentTurnResponse:
        t0 = time.monotonic()
        agency = AgencyMode.parse(request.agency_mode)
        msg = request.message.strip()
        if not msg:
            return AgentTurnResponse(
                request_id=request.request_id,
                thread_id=request.thread_id,
                provider_id=self.provider_id,
                provider_name=self.display_name,
                agency_mode=agency.value,
                reply_text="Tell me what vibe, genre, instruments, or arrangement tweaks you want, and I'll craft a ready-to-render prompt or refine your current track.",
                status="ok",
            )

        lower = msg.lower()
        tool_notes: List[str] = ["Tool: Apollo PromptParser + Genre DNA KB"]
        tool_activities: List[ToolActivityEvent] = []
        active_tool_ids = set(
            t["tool_id"] for t in (context_bundle or {}).get("tools", []) if isinstance(t, dict)
        ) if context_bundle else None
        active_kb_ids = set(
            k["kb_id"] for k in (context_bundle or {}).get("knowledgebases", []) if isinstance(k, dict)
        ) if context_bundle else None

        # Extract explicit BPM / bars / genre from the user's message first
        explicit_bpm = self._extract_bpm(lower, fallback=0)
        extracted_bpm = explicit_bpm or request.bpm
        extracted_bars = self._extract_bars(lower, fallback=request.bars)
        explicit_genre = self._match_genre(lower, fallback="")
        matched_genre = explicit_genre or request.genre

        kb_enabled = (active_kb_ids is None or "apollo_genre_dna_kb" in active_kb_ids)
        explicit_kb_entry = (
            _GENRE_ORCHESTRATION_KB.get(explicit_genre.lower().replace("-", "_").replace(" ", "_"))
            if (kb_enabled and explicit_genre)
            else None
        )

        intent = self._classify_intent(
            msg=msg,
            lower=lower,
            request=request,
            has_explicit_bpm=bool(explicit_bpm),
            kb_entry=explicit_kb_entry,
        )

        if request.session_context.attached:
            ctx_line = request.session_context.format_prompt_block()
            if ctx_line:
                tool_activities.append(ToolActivityEvent(
                    title="Attached Session Context",
                    name="session_context",
                    kind="read",
                    status="completed",
                    summary=ctx_line.replace("[Session Context] ", "")[:140],
                    elapsed_ms=0,
                ))

        applied_memories: List[str] = list((context_bundle or {}).get("memory_applied", []))
        if applied_memories:
            tool_activities.append(ToolActivityEvent(
                title="Progressive Studio Memory",
                name="progressive_memory",
                kind="memory",
                status="completed",
                summary="; ".join(applied_memories[:3])[:160],
                elapsed_ms=0,
            ))

        raw_settings_store = (context_bundle or {}).get("settings_store")
        active_settings: Optional[AgentSettingsStore] = (
            raw_settings_store if isinstance(raw_settings_store, AgentSettingsStore) else self._settings
        )

        # ------------------------------------------------------------------
        # Direct DAW studio edit path (Slice 2)
        # Never falsely emits 'Generate This' when user only asked for DAW edits.
        # ------------------------------------------------------------------
        if intent == "daw_edit":
            offline_raw_actions = infer_offline_daw_actions(msg, request.session_context.daw_state)
            llm_daw_result: Optional[Dict[str, Any]] = None
            if allow_llm:
                endpoint = self._resolve_llm_endpoint(probe_loopback=True)
                if endpoint:
                    llm_daw_result = self._query_local_gemma4(endpoint, request, context_bundle, intent="daw_edit")

            llm_clean_reply = ""
            raw_to_validate = offline_raw_actions
            model_used = "apollo_local_orchestrator"
            usage_estimated = True
            in_tok = estimate_token_count(msg)
            out_tok = 0
            total_tok = 0

            if llm_daw_result is not None:
                no_daw_txt, llm_raw_actions = extract_and_strip_daw_actions(llm_daw_result["content"])
                llm_clean_reply = _strip_prompt_lines(no_daw_txt)
                if llm_raw_actions:
                    raw_to_validate = llm_raw_actions
                model_used = str(llm_daw_result.get("model_id") or "gemma-4-e4b-it")
                llm_ms = int(llm_daw_result.get("latency_ms", 0))
                raw_usage = llm_daw_result.get("usage") or {}
                has_real_usage = bool(
                    raw_usage.get("prompt_tokens")
                    or raw_usage.get("completion_tokens")
                    or raw_usage.get("total_tokens")
                )
                if has_real_usage:
                    in_tok = int(raw_usage.get("prompt_tokens", 0))
                    out_tok = int(raw_usage.get("completion_tokens", 0))
                    total_tok = int(raw_usage.get("total_tokens", 0))
                    usage_estimated = False
                tool_notes = [f"Local Gemma 4 ({model_used}) DAW edit turn"]
                tool_activities.append(ToolActivityEvent(
                    title="Local Gemma 4",
                    name="local_gemma4_chat",
                    kind="analyze",
                    status="completed",
                    summary=f"{model_used} DAW edit reply ({llm_ms}ms)",
                    elapsed_ms=llm_ms,
                ))
            else:
                tool_notes = ["Apollo Local DAW Direct Tool Executor"]

            valid_actions, daw_activities = validate_daw_actions(
                raw_to_validate,
                settings_store=active_settings,
                agency_mode=agency,
                enabled_tool_ids=request.enabled_tool_ids,
            )
            tool_activities.extend(daw_activities)

            if valid_actions:
                summaries = "; ".join(str(a["summary"]) for a in valid_actions[:4])
                if len(valid_actions) > 4:
                    summaries += f" (+{len(valid_actions) - 4} more)"
                default_reply = (
                    f"Prepared {len(valid_actions)} DAW action"
                    + ("s" if len(valid_actions) != 1 else "")
                    + f": {summaries}."
                )
                reply = llm_clean_reply or default_reply
                daw_card = build_daw_action_card(valid_actions, agency, settings_store=active_settings)
                action_cards = [daw_card] if daw_card is not None else []
                suggested_action = "apply_daw_actions"
            else:
                denied_notes = [ev.summary for ev in daw_activities if ev.status in ("denied", "error")]
                reply = (
                    llm_clean_reply
                    or (
                        "DAW action was not applied: " + "; ".join(denied_notes[:3]) + "."
                        if denied_notes
                        else "No valid DAW actions could be prepared for that request."
                    )
                )
                action_cards = []
                suggested_action = "none"

            if usage_estimated:
                out_tok = estimate_token_count(reply)
            elapsed_ms = int((time.monotonic() - t0) * 1000)
            usage = TokenUsageRecord(
                provider_id=self.provider_id,
                acp_host_id="apollo_local",
                model_id=model_used,
                input_tokens=in_tok,
                output_tokens=out_tok,
                total_tokens=total_tok,
                latency_ms=elapsed_ms,
                estimated=usage_estimated,
            )
            return AgentTurnResponse(
                request_id=request.request_id,
                thread_id=request.thread_id,
                provider_id=self.provider_id,
                provider_name=self.display_name,
                agency_mode=agency.value,
                reply_text=reply,
                suggested_prompt="",
                suggested_negative_prompt="",
                suggested_action=suggested_action,
                suggested_genre="",
                suggested_bpm=0,
                suggested_bars=0,
                tool_notes=tool_notes,
                tool_activities=tool_activities,
                action_cards=action_cards,
                daw_actions=valid_actions,
                usage=usage,
                memory_applied=applied_memories,
                status="ok",
            )

        # ------------------------------------------------------------------
        # Conversational / general / session-inspection / theory path
        # Never emits Generate This / Set BPM action cards.
        # ------------------------------------------------------------------
        if intent == "conversational":
            llm_result: Optional[Dict[str, Any]] = None
            if allow_llm:
                endpoint = self._resolve_llm_endpoint(probe_loopback=True)
                if endpoint:
                    llm_result = self._query_local_gemma4(endpoint, request, context_bundle, intent="conversational")

            conv_daw_actions: List[Dict[str, Any]] = []
            conv_action_cards: List[AgentActionCard] = []
            conv_suggested_action = "none"

            if llm_result is not None:
                no_daw_txt, llm_raw_actions = extract_and_strip_daw_actions(llm_result["content"])
                # Strip any accidental PROMPT: line (plain or markdown-decorated) so conversational turns stay pure chat
                reply = _strip_prompt_lines(no_daw_txt)
                if not reply:
                    reply = self._build_offline_conversational_reply(msg, lower, request)
                model_used = str(llm_result.get("model_id") or "gemma-4-e4b-it")
                llm_ms = int(llm_result.get("latency_ms", 0))
                raw_usage = llm_result.get("usage") or {}
                has_real_usage = bool(
                    raw_usage.get("prompt_tokens")
                    or raw_usage.get("completion_tokens")
                    or raw_usage.get("total_tokens")
                )
                tool_notes = [f"Local Gemma 4 ({model_used}) conversational turn"]
                tool_activities.append(ToolActivityEvent(
                    title="Local Gemma 4",
                    name="local_gemma4_chat",
                    kind="analyze",
                    status="completed",
                    summary=f"{model_used} conversational reply ({llm_ms}ms)",
                    elapsed_ms=llm_ms,
                ))
                if llm_raw_actions:
                    conv_daw_actions, conv_daw_acts = validate_daw_actions(
                        llm_raw_actions,
                        settings_store=active_settings,
                        agency_mode=agency,
                        enabled_tool_ids=request.enabled_tool_ids,
                    )
                    tool_activities.extend(conv_daw_acts)
                    if conv_daw_actions:
                        conv_suggested_action = "apply_daw_actions"
                        daw_card = build_daw_action_card(conv_daw_actions, agency, settings_store=active_settings)
                        if daw_card is not None:
                            conv_action_cards.append(daw_card)
                elapsed_ms = int((time.monotonic() - t0) * 1000)
                usage = TokenUsageRecord(
                    provider_id=self.provider_id,
                    acp_host_id="apollo_local",
                    model_id=model_used,
                    input_tokens=int(raw_usage.get("prompt_tokens", 0)) if has_real_usage else estimate_token_count(msg),
                    output_tokens=int(raw_usage.get("completion_tokens", 0)) if has_real_usage else estimate_token_count(reply),
                    total_tokens=int(raw_usage.get("total_tokens", 0)) if has_real_usage else 0,
                    latency_ms=elapsed_ms,
                    estimated=not has_real_usage,
                )
            else:
                reply = self._build_offline_conversational_reply(msg, lower, request)
                tool_notes = ["Apollo Local conversational fallback (no action cards)"]
                elapsed_ms = int((time.monotonic() - t0) * 1000)
                usage = TokenUsageRecord(
                    provider_id=self.provider_id,
                    acp_host_id="apollo_local",
                    model_id="apollo_local_orchestrator",
                    input_tokens=estimate_token_count(msg),
                    output_tokens=estimate_token_count(reply),
                    latency_ms=elapsed_ms,
                    estimated=True,
                )

            return AgentTurnResponse(
                request_id=request.request_id,
                thread_id=request.thread_id,
                provider_id=self.provider_id,
                provider_name=self.display_name,
                agency_mode=agency.value,
                reply_text=reply,
                suggested_prompt="",
                suggested_negative_prompt="",
                suggested_action=conv_suggested_action,
                suggested_genre="",
                suggested_bpm=0,
                suggested_bars=0,
                tool_notes=tool_notes,
                tool_activities=tool_activities,
                action_cards=conv_action_cards,
                daw_actions=conv_daw_actions,
                usage=usage,
                memory_applied=applied_memories,
                status="ok",
            )

        # ------------------------------------------------------------------
        # Music creation, refinement, and genre orchestration path
        # ------------------------------------------------------------------
        if active_tool_ids is None or "prompt_parser" in active_tool_ids:
            t_parse = time.monotonic()
            parsed_summary = self._try_parse_prompt(msg)
            parse_ms = int((time.monotonic() - t_parse) * 1000)
            if parsed_summary:
                if not extracted_bpm and parsed_summary.get("bpm"):
                    extracted_bpm = int(parsed_summary["bpm"])
                parsed_genre = str(parsed_summary.get("genre") or "").strip()
                if not matched_genre and parsed_genre:
                    if parsed_genre.lower() != "trap_soul" or self._explicitly_mentions_trap_soul(lower):
                        matched_genre = parsed_genre
            tool_activities.append(ToolActivityEvent(
                title="Apollo Prompt Parser",
                name="prompt_parser",
                kind="analyze",
                status="completed",
                summary=f"genre={matched_genre or 'auto'}, bpm={extracted_bpm or 'auto'}, bars={extracted_bars}",
                elapsed_ms=parse_ms,
            ))

        is_refinement = (intent == "refine")

        # Handle exclusion phrasing ("no hi-hat rolls", "without brass")
        suggested_negative = request.negative_prompt
        neg_match = re.search(r"\b(?:without|exclude|no)\s+([a-z0-9\-\s]{3,36})", lower)
        if neg_match and is_refinement:
            neg_phrase = neg_match.group(1).strip(" .,!?")
            if neg_phrase and neg_phrase not in suggested_negative.lower():
                suggested_negative = (
                    f"{suggested_negative}, {neg_phrase}" if suggested_negative else neg_phrase
                )
                tool_notes.append(f"Negative prompt updated: {neg_phrase}")

        kb_entry = (
            _GENRE_ORCHESTRATION_KB.get(matched_genre.lower().replace("-", "_").replace(" ", "_"))
            if (kb_enabled and matched_genre)
            else None
        )
        if kb_entry is not None:
            tool_activities.append(ToolActivityEvent(
                title="Genre DNA KB Lookup",
                name="genre_dna_lookup",
                kind="read",
                status="completed",
                summary=f"Matched {matched_genre} (~{kb_entry['bpm']} BPM)",
                elapsed_ms=1,
            ))

        if intent == "orchestration_question" and kb_entry is not None:
            inst_list = ", ".join(kb_entry["instruments"])
            target_bpm = extracted_bpm or kb_entry["bpm"]
            deterministic_prompt = (
                f"{matched_genre.replace('_', ' ')} arrangement at {target_bpm} BPM "
                f"featuring {inst_list}, balanced stereo width and dynamic sections"
            )
            deterministic_reply = (
                f"For {matched_genre.replace('_', ' ')} (~{target_bpm} BPM), try pairing {inst_list}. "
                f"{kb_entry['notes']} Click 'Generate This' below to audition a draft right away."
            )
            final_bpm = extracted_bpm or kb_entry["bpm"]
        elif is_refinement:
            base = request.active_prompt.strip().rstrip(".")
            merged = f"{base}, {msg}"
            if extracted_bpm and f"{extracted_bpm} bpm" not in merged.lower():
                merged = re.sub(r"\b\d{2,3}\s*bpm\b", f"{extracted_bpm} BPM", merged, flags=re.IGNORECASE)
                if f"{extracted_bpm} bpm" not in merged.lower():
                    merged = f"{merged}, {extracted_bpm} BPM"
            tool_notes.append("Action: Merged refinement onto active prompt")
            deterministic_reply = (
                f"Refined your active prompt with: \"{msg}\"."
                + (f" Target tempo: {extracted_bpm} BPM." if extracted_bpm else "")
                + " Click 'Generate This' to render the updated version."
            )
            deterministic_prompt = merged
            final_bpm = extracted_bpm
        else:
            polished = msg
            if kb_entry and not any(inst.split()[0].lower() in lower for inst in kb_entry["instruments"]):
                polished = f"{msg} (with {', '.join(kb_entry['instruments'][:3])})"
            if extracted_bpm and "bpm" not in lower:
                polished = f"{polished}, {extracted_bpm} BPM"

            deterministic_reply = (
                f"Prepared production prompt"
                + (f" [{matched_genre.replace('_', ' ')}]" if matched_genre else "")
                + (f" at {extracted_bpm} BPM" if extracted_bpm else "")
                + f" ({extracted_bars} bars)."
                + (f" Tip: {kb_entry['notes']}" if kb_entry else " Ready to generate or refine further.")
            )
            deterministic_prompt = polished
            final_bpm = extracted_bpm

        # Optionally enhance music reply & prompt via local Gemma 4 when reachable
        reply = deterministic_reply
        suggested_prompt = deterministic_prompt
        model_used = "apollo_local_orchestrator"
        usage_estimated = True
        in_tok = estimate_token_count(msg + " " + request.active_prompt)
        out_tok = estimate_token_count(reply + " " + suggested_prompt)
        total_tok = 0
        llm_raw_daw_actions: List[Dict[str, Any]] = []
        llm_extracted_prompt = ""

        if allow_llm:
            endpoint = self._resolve_llm_endpoint(probe_loopback=True)
            if endpoint:
                llm_result = self._query_local_gemma4(endpoint, request, context_bundle, intent=intent)
                if llm_result is not None:
                    raw_content, llm_raw_daw_actions = extract_and_strip_daw_actions(llm_result["content"])
                    llm_extracted_prompt = _extract_prompt_line(raw_content)
                    if llm_extracted_prompt:
                        suggested_prompt = llm_extracted_prompt
                        if not explicit_bpm:
                            llm_bpm = self._extract_bpm(llm_extracted_prompt.lower(), fallback=0)
                            if llm_bpm >= 40:
                                final_bpm = llm_bpm
                    clean_reply = _strip_prompt_lines(raw_content)
                    reply = clean_reply or deterministic_reply
                    model_used = str(llm_result.get("model_id") or "gemma-4-e4b-it")
                    llm_ms = int(llm_result.get("latency_ms", 0))
                    raw_usage = llm_result.get("usage") or {}
                    has_real_usage = bool(
                        raw_usage.get("prompt_tokens")
                        or raw_usage.get("completion_tokens")
                        or raw_usage.get("total_tokens")
                    )
                    if has_real_usage:
                        in_tok = int(raw_usage.get("prompt_tokens", 0))
                        out_tok = int(raw_usage.get("completion_tokens", 0))
                        total_tok = int(raw_usage.get("total_tokens", 0))
                        usage_estimated = False
                    else:
                        out_tok = estimate_token_count(reply + " " + suggested_prompt)
                    tool_notes.append(f"Local Gemma 4 ({model_used})")
                    tool_activities.append(ToolActivityEvent(
                        title="Local Gemma 4",
                        name="local_gemma4_chat",
                        kind="analyze",
                        status="completed",
                        summary=f"{model_used} music turn ({llm_ms}ms)",
                        elapsed_ms=llm_ms,
                    ))

        raw_daw_for_turn = llm_raw_daw_actions or infer_offline_daw_actions(msg, request.session_context.daw_state)
        valid_daw_actions, daw_activities = validate_daw_actions(
            raw_daw_for_turn,
            settings_store=active_settings,
            agency_mode=agency,
            enabled_tool_ids=request.enabled_tool_ids,
        )
        tool_activities.extend(daw_activities)

        elapsed_ms = int((time.monotonic() - t0) * 1000)
        usage = TokenUsageRecord(
            provider_id=self.provider_id,
            acp_host_id="apollo_local",
            model_id=model_used,
            input_tokens=in_tok,
            output_tokens=out_tok,
            total_tokens=total_tok,
            latency_ms=elapsed_ms,
            estimated=usage_estimated,
        )

        daw_card = build_daw_action_card(valid_daw_actions, agency, settings_store=active_settings)
        if valid_daw_actions and not is_song_generation_request(msg) and not llm_extracted_prompt:
            # Pure DAW edit inferred by LLM (user did not ask to generate a brand-new song)
            return AgentTurnResponse(
                request_id=request.request_id,
                thread_id=request.thread_id,
                provider_id=self.provider_id,
                provider_name=self.display_name,
                agency_mode=agency.value,
                reply_text=reply,
                suggested_prompt="",
                suggested_negative_prompt="",
                suggested_action="apply_daw_actions",
                suggested_genre="",
                suggested_bpm=0,
                suggested_bars=0,
                tool_notes=tool_notes,
                tool_activities=tool_activities,
                action_cards=[daw_card] if daw_card is not None else [],
                daw_actions=valid_daw_actions,
                usage=usage,
                memory_applied=applied_memories,
                status="ok",
            )

        action_cards = _build_action_cards(
            agency_mode=agency,
            suggested_prompt=suggested_prompt,
            suggested_negative_prompt=suggested_negative,
            suggested_genre=matched_genre,
            suggested_bpm=final_bpm,
            suggested_bars=extracted_bars,
            suggested_action="generate",
        )
        if daw_card is not None:
            action_cards.insert(0, daw_card)

        return AgentTurnResponse(
            request_id=request.request_id,
            thread_id=request.thread_id,
            provider_id=self.provider_id,
            provider_name=self.display_name,
            agency_mode=agency.value,
            reply_text=reply,
            suggested_prompt=suggested_prompt,
            suggested_negative_prompt=suggested_negative,
            suggested_action="generate",
            suggested_genre=matched_genre,
            suggested_bpm=final_bpm,
            suggested_bars=extracted_bars,
            tool_notes=tool_notes,
            tool_activities=tool_activities,
            action_cards=action_cards,
            daw_actions=valid_daw_actions,
            usage=usage,
            memory_applied=applied_memories,
            status="ok",
        )

    @staticmethod
    def _extract_bpm(text_lower: str, fallback: int = 0) -> int:
        m = re.search(r"\b(\d{2,3})\s*bpm\b", text_lower)
        if m:
            val = int(m.group(1))
            if 40 <= val <= 240:
                return val
        if "faster" in text_lower and fallback > 0:
            return min(220, fallback + 10)
        if "slower" in text_lower and fallback > 0:
            return max(50, fallback - 10)
        return fallback

    @staticmethod
    def _extract_bars(text_lower: str, fallback: int = 8) -> int:
        m = re.search(r"\b(4|8|12|16|24|32)\s*bars?\b", text_lower)
        if m:
            return int(m.group(1))
        return fallback

    @staticmethod
    def _match_genre(text_lower: str, fallback: str = "") -> str:
        aliases = {
            "eskista": ("eskista",),
            "ethiopian": ("ethiopian", "tizita", "tezeta", "bati", "ethio"),
            "g_funk": ("g-funk", "g funk", "gfunk", "west coast"),
            "trap": ("trap", "808"),
            "lofi": ("lo-fi", "lofi", "chillhop"),
            "boom_bap": ("boom bap", "boombap"),
            "rnb": ("r&b", "rnb", "neo soul"),
            "jazz_hop": ("jazz hop", "jazzhop", "jazz"),
        }
        for genre_id, words in aliases.items():
            if any(w in text_lower for w in words):
                return genre_id
        return fallback

    @staticmethod
    def _explicitly_mentions_trap_soul(text_lower: str) -> bool:
        return any(
            tok in text_lower
            for tok in ("trap soul", "trap-soul", "trap_soul", "trapsoul", "bryson", "6lack", "sza")
        )

    @staticmethod
    def _try_parse_prompt(prompt: str) -> Dict[str, Any]:
        try:
            from multimodal_gen.prompt_parser import PromptParser

            parsed = PromptParser().parse(prompt)
            return {
                "bpm": getattr(parsed, "bpm", 0) or 0,
                "genre": getattr(parsed, "genre", "") or "",
                "key": getattr(parsed, "key", "") or "",
            }
        except Exception:
            return {}


class AcpStdioAdapter(AgentProviderAdapter):
    """
    Universal ACP (Agent Client Protocol) stdio provider adapter.

    Spawns any configured ACP-capable CLI agent reusing the user's existing
    subscription login, streams live tokens & tool calls, tracks per-host token
    usage, and gracefully prepares a local Apollo draft if the CLI is missing
    or requires sign-in.
    """

    def __init__(
        self,
        host_config: AcpHostConfig,
        settings_store: Optional[AgentSettingsStore] = None,
    ) -> None:
        self._host = host_config
        self._settings = settings_store
        self.provider_id = host_config.host_id
        self.display_name = host_config.display_name
        self.auth_mode = "subscription_acp"
        self.transport = "custom_acp" if host_config.custom else "acp_stdio"
        self.driver_kind = "acp_stdio"
        self.provider_preset = ""
        self.acp_host_id = host_config.host_id
        self.command = " ".join([host_config.command, *host_config.args]).strip()
        self.requires_api_key = False
        self.custom = bool(host_config.custom)
        self._active_lock = threading.Lock()
        self._active_sessions: Dict[str, AcpStdioSession] = {}
        self._cached_auth_status: Optional[str] = None
        self._cached_auth_methods: List[Dict[str, Any]] = []
        self._cached_model_id: str = ""

    @property
    def host_config(self) -> AcpHostConfig:
        return self._host

    def is_available(self) -> bool:
        return self._host.enabled and (resolve_acp_command(self._host) is not None)

    def auth_status(self) -> str:
        if not self._host.enabled:
            return "disabled"
        if resolve_acp_command(self._host) is None:
            return "not_installed"
        if self._cached_auth_status in ("ready", "auth_required"):
            return self._cached_auth_status
        return "ready"

    def cached_auth_methods(self) -> List[Dict[str, Any]]:
        return list(self._cached_auth_methods)

    def status_detail(self) -> str:
        if not self._host.enabled:
            return "Disabled in Agent Settings"
        cmd = resolve_acp_command(self._host)
        if cmd:
            if self._cached_auth_status == "auth_required":
                return f"Sign in required ({Path(cmd[0]).name})"
            return f"ACP CLI ready ({Path(cmd[0]).name})"
        return f"Not installed - {self._host.auth_hint or self._host.command}"

    def info(self) -> ProviderInfo:
        self.model_id = self._cached_model_id
        return super().info()

    def probe(self, timeout_seconds: float = 15.0) -> Dict[str, Any]:
        session = AcpStdioSession(host=self._host)
        res = session.probe(timeout_seconds=timeout_seconds)
        if res.get("auth_status") in ("ready", "auth_required"):
            self._cached_auth_status = str(res["auth_status"])
        if isinstance(res.get("auth_methods"), list):
            self._cached_auth_methods = list(res["auth_methods"])
        if res.get("model_id"):
            self._cached_model_id = str(res["model_id"])
        return res

    def authenticate(self, method_id: str, timeout_seconds: float = 30.0) -> Dict[str, Any]:
        session = AcpStdioSession(host=self._host)
        res = session.authenticate(method_id=method_id, timeout_seconds=timeout_seconds)
        if res.get("status") == "authenticated":
            self._cached_auth_status = "ready"
        return res

    def launch_login(self, method_id: str = "") -> Dict[str, Any]:
        if is_login_terminal_active(self.provider_id):
            return {
                "provider_id": self.provider_id,
                "method_id": method_id or "terminal_login",
                "status": "launched_terminal",
                "message": f"Sign-in terminal is already open for {self.display_name}. Complete sign-in there, then click Test.",
            }

        methods = list(self._cached_auth_methods)
        if not methods and self.is_available():
            probe_res = self.probe(timeout_seconds=10.0)
            if isinstance(probe_res.get("auth_methods"), list):
                methods = list(probe_res["auth_methods"])

        chosen: Optional[Dict[str, Any]] = None
        if method_id:
            chosen = next((m for m in methods if str(m.get("id", "")) == method_id), None)
        if chosen is None and methods:
            chosen = methods[0]

        if chosen is not None:
            kind = str(chosen.get("kind", "agent")).lower()
            if kind == "api_key":
                return {
                    "provider_id": self.provider_id,
                    "method_id": str(chosen.get("id") or method_id or "api_key"),
                    "status": "needs_api_key",
                    "message": str(chosen.get("description") or self._host.auth_hint or "Configure an API key in Setup."),
                }
            if kind == "agent" and str(chosen.get("id", "")).strip():
                return self.authenticate(str(chosen["id"]), timeout_seconds=20.0)
            return launch_terminal_login(self._host, method=chosen)

        return launch_terminal_login(self._host, method=default_terminal_auth_method(self._host))

    def cancel_active(self, request_id: str) -> bool:
        with self._active_lock:
            sess = self._active_sessions.get(request_id)
        if sess is not None:
            sess.cancel()
            return True
        return False

    def run_turn(self, request: AgentTurnRequest) -> AgentTurnResponse:
        return self.run_turn_stream(request, on_chunk=None, context_bundle=None)

    def run_turn_stream(
        self,
        request: AgentTurnRequest,
        on_chunk: Optional[StreamCallback] = None,
        context_bundle: Optional[Dict[str, Any]] = None,
    ) -> AgentTurnResponse:
        agency = AgencyMode.parse(request.agency_mode)
        local_draft = ApolloLocalAdapter()._execute_local(
            request, context_bundle=context_bundle, allow_llm=False
        )

        if not self.is_available():
            fallback_reason = (
                "Provider disabled in Agent Settings"
                if not self._host.enabled
                else f"CLI '{self._host.command}' not installed"
            )
            return AgentTurnResponse(
                request_id=request.request_id,
                thread_id=request.thread_id,
                provider_id=self.provider_id,
                provider_name=self.display_name,
                actual_provider_id="apollo_local",
                actual_model_id="apollo_local_fallback",
                fallback_used=True,
                fallback_reason=fallback_reason,
                auth_methods=[default_terminal_auth_method(self._host)],
                agency_mode=agency.value,
                reply_text=(
                    f"{self.display_name} ACP host is not connected yet ({self._host.auth_hint}). "
                    f"Prepared a local Apollo draft in the meantime:\n\n{local_draft.reply_text}"
                ),
                suggested_prompt=local_draft.suggested_prompt,
                suggested_negative_prompt=local_draft.suggested_negative_prompt,
                suggested_action=local_draft.suggested_action,
                suggested_genre=local_draft.suggested_genre,
                suggested_bpm=local_draft.suggested_bpm,
                suggested_bars=local_draft.suggested_bars,
                tool_notes=[f"ACP Host: {self.display_name} (CLI not detected)", *local_draft.tool_notes],
                tool_activities=[
                    ToolActivityEvent(
                        title=f"ACP Probe: {self.display_name}",
                        name="acp_probe",
                        kind="tool",
                        status="error",
                        summary=f"CLI '{self._host.command}' not found; fell back to Apollo Local",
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
                status="auth_required",
            )

        composed_prompt = self._compose_acp_prompt(request, context_bundle)

        def _eval_perm(tool_name: str, tool_kind: str) -> str:
            if request.enabled_tool_ids is not None and tool_name not in request.enabled_tool_ids:
                return "deny"
            if self._settings is not None:
                return self._settings.is_tool_allowed(tool_name, agency, tool_kind=tool_kind)
            if agency == AgencyMode.AUTO:
                return "allow"
            if agency == AgencyMode.ONE_CLICK and tool_kind in ("read", "search", "analyze"):
                return "allow"
            return "ask"

        session = AcpStdioSession(host=self._host, permission_evaluator=_eval_perm)
        if request.request_id:
            with self._active_lock:
                self._active_sessions[request.request_id] = session

        is_oneshot_score_plan = (
            str(request.mode or "").strip().lower() == "plan"
            and request.enabled_tool_ids == ["author_score_plan"]
        )
        try:
            outcome = session.run_prompt(
                prompt_text=composed_prompt,
                request_id=request.request_id,
                thread_id=request.thread_id,
                agency_mode=agency,
                on_chunk=on_chunk,
                preferred_thought_level="low" if is_oneshot_score_plan else None,
            )
        finally:
            if request.request_id:
                with self._active_lock:
                    self._active_sessions.pop(request.request_id, None)

        if outcome.status == "cancelled":
            return AgentTurnResponse(
                request_id=request.request_id,
                thread_id=request.thread_id,
                provider_id=self.provider_id,
                provider_name=self.display_name,
                actual_provider_id=self.provider_id,
                actual_model_id=self._cached_model_id,
                fallback_used=False,
                fallback_reason="",
                agency_mode=agency.value,
                reply_text="Generation turn cancelled.",
                tool_activities=outcome.tool_activities,
                status="cancelled",
            )

        if not outcome.success:
            final_status = outcome.status if outcome.status in ("auth_required", "error") else "error"
            norm_methods = list(outcome.auth_methods)
            if final_status == "auth_required":
                self._cached_auth_status = "auth_required"
                if not norm_methods:
                    norm_methods = [default_terminal_auth_method(self._host)]
                self._cached_auth_methods = norm_methods

            fallback_reason = (outcome.error_message or f"ACP {final_status}")[:200]
            return AgentTurnResponse(
                request_id=request.request_id,
                thread_id=request.thread_id,
                provider_id=self.provider_id,
                provider_name=self.display_name,
                actual_provider_id="apollo_local",
                actual_model_id="apollo_local_fallback",
                fallback_used=True,
                fallback_reason=fallback_reason,
                auth_methods=norm_methods,
                agency_mode=agency.value,
                reply_text=(
                    f"{self.display_name} returned {outcome.status}: {outcome.error_message}\n\n"
                    f"Local Apollo draft ready below:\n{local_draft.reply_text}"
                ),
                suggested_prompt=local_draft.suggested_prompt,
                suggested_negative_prompt=local_draft.suggested_negative_prompt,
                suggested_action=local_draft.suggested_action,
                suggested_genre=local_draft.suggested_genre,
                suggested_bpm=local_draft.suggested_bpm,
                suggested_bars=local_draft.suggested_bars,
                tool_notes=[f"ACP Host fallback: {outcome.error_message[:120]}"],
                tool_activities=outcome.tool_activities + local_draft.tool_activities,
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
                status=final_status,
            )

        self._cached_auth_status = "ready"
        if outcome.model_id:
            self._cached_model_id = outcome.model_id

        raw_settings_store = (context_bundle or {}).get("settings_store")
        active_settings: Optional[AgentSettingsStore] = (
            raw_settings_store if isinstance(raw_settings_store, AgentSettingsStore) else self._settings
        )
        clean_reply, raw_daw_actions = extract_and_strip_daw_actions(outcome.reply_text)
        valid_daw_actions, daw_activities = validate_daw_actions(
            raw_daw_actions,
            settings_store=active_settings,
            agency_mode=agency,
            enabled_tool_ids=request.enabled_tool_ids,
        )
        daw_card = build_daw_action_card(valid_daw_actions, agency, settings_store=active_settings)
        extracted_prompt = self._extract_suggested_prompt(clean_reply)
        song_req = is_song_generation_request(request.message)

        if valid_daw_actions and not song_req and not extracted_prompt:
            final_suggested_prompt = ""
            final_suggested_negative = ""
            final_suggested_action = "apply_daw_actions"
            final_suggested_genre = ""
            final_suggested_bpm = 0
            final_suggested_bars = 0
            action_cards = [daw_card] if daw_card is not None else []
        elif raw_daw_actions and not valid_daw_actions and not song_req and not extracted_prompt:
            final_suggested_prompt = ""
            final_suggested_negative = ""
            final_suggested_action = "none"
            final_suggested_genre = ""
            final_suggested_bpm = 0
            final_suggested_bars = 0
            action_cards = []
        else:
            final_suggested_prompt = extracted_prompt or local_draft.suggested_prompt
            final_suggested_negative = local_draft.suggested_negative_prompt
            final_suggested_genre = local_draft.suggested_genre
            final_suggested_bpm = local_draft.suggested_bpm
            final_suggested_bars = local_draft.suggested_bars
            final_suggested_action = "generate" if final_suggested_prompt else "none"
            action_cards = _build_action_cards(
                agency_mode=agency,
                suggested_prompt=final_suggested_prompt,
                suggested_negative_prompt=final_suggested_negative,
                suggested_genre=final_suggested_genre,
                suggested_bpm=final_suggested_bpm,
                suggested_bars=final_suggested_bars,
                suggested_action=final_suggested_action,
            )
            if daw_card is not None:
                action_cards.insert(0, daw_card)

        default_daw_reply = (
            f"Prepared {len(valid_daw_actions)} DAW action"
            + ("s" if len(valid_daw_actions) != 1 else "")
            + "."
            if valid_daw_actions
            else local_draft.reply_text
        )

        return AgentTurnResponse(
            request_id=request.request_id,
            thread_id=request.thread_id,
            provider_id=self.provider_id,
            provider_name=self.display_name,
            actual_provider_id=self.provider_id,
            actual_model_id=outcome.model_id or (outcome.usage.model_id if outcome.usage else ""),
            fallback_used=False,
            fallback_reason="",
            agency_mode=agency.value,
            reply_text=clean_reply or default_daw_reply,
            suggested_prompt=final_suggested_prompt,
            suggested_negative_prompt=final_suggested_negative,
            suggested_action=final_suggested_action,
            suggested_genre=final_suggested_genre,
            suggested_bpm=final_suggested_bpm,
            suggested_bars=final_suggested_bars,
            tool_notes=[f"ACP Host: {self.display_name} ({outcome.model_id or self._host.command})"],
            tool_activities=list(outcome.tool_activities) + daw_activities,
            action_cards=action_cards,
            daw_actions=valid_daw_actions,
            usage=outcome.usage,
            memory_applied=local_draft.memory_applied,
            streamed=on_chunk is not None,
            status="ok",
        )

    @staticmethod
    def _compose_acp_prompt(
        request: AgentTurnRequest,
        context_bundle: Optional[Dict[str, Any]],
    ) -> str:
        sections: List[str] = [
            "You are the Apollo DAW Producer Agent helping craft music arrangements, prompts, and mix decisions.",
            f"Agency mode: {request.agency_mode}. Keep replies concise and actionable.",
        ]
        if request.session_context.attached:
            ctx = request.session_context.format_prompt_block()
            if ctx:
                sections.append(ctx)
            if request.session_context.daw_state:
                daw_block = format_daw_state_for_prompt(request.session_context.daw_state)
                if daw_block:
                    sections.append(daw_block)
        if request.active_prompt:
            sections.append(f"[Active Prompt] {request.active_prompt}")
        if request.negative_prompt:
            sections.append(f"[Exclude] {request.negative_prompt}")
        active_settings = (context_bundle or {}).get("settings_store")
        daw_instructions = build_daw_tools_prompt_instructions(
            enabled_tool_ids=request.enabled_tool_ids,
            settings_store=active_settings if isinstance(active_settings, AgentSettingsStore) else None,
        )
        if daw_instructions:
            sections.append(daw_instructions)
        if context_bundle:
            if context_bundle.get("genre_pack_brief") and (
                is_song_generation_request(request.message)
                or request.mode in ("plan", "refine")
                or bool(request.active_prompt)
            ):
                sections.append("[Active GenrePack Tier-1 Brief]\n" + str(context_bundle["genre_pack_brief"]))
            if context_bundle.get("ai_synth_catalog_prompt") and (
                is_song_generation_request(request.message)
                or request.mode in ("plan", "refine")
                or bool(request.active_prompt)
            ):
                sections.append("[Apollo Built-In Synth Catalog & Macros]\n" + str(context_bundle["ai_synth_catalog_prompt"]))
            if context_bundle.get("skill_prompt_block"):
                sections.append("[Enabled Skills]\n" + str(context_bundle["skill_prompt_block"]))
            if context_bundle.get("kb_prompt_block"):
                sections.append("[Enabled Knowledgebases]\n" + str(context_bundle["kb_prompt_block"]))
            if context_bundle.get("memory_prompt_block"):
                sections.append("[Learned Studio Memory]\n" + str(context_bundle["memory_prompt_block"]))
        if request.history:
            hist_lines = [f"{h.get('role', 'user')}: {h.get('text', '')}" for h in request.history[-6:]]
            sections.append("[Recent Thread]\n" + "\n".join(hist_lines))
        is_oneshot_score_plan = (
            str(request.mode or "").strip().lower() == "plan"
            and request.enabled_tool_ids == ["author_score_plan"]
        )
        if is_oneshot_score_plan:
            sections.append(
                "[One-Shot Score Plan Request]\n"
                + request.message
                + "\n\nCRITICAL: Do NOT call any tools, do NOT read files, and do NOT run shell commands. "
                "Respond immediately with ONLY a single compact fenced ```json block (no prose before or after)."
            )
        else:
            sections.append(
                "[User Request]\n" + request.message
                + "\n\nIf proposing a generation prompt, include a line starting with `PROMPT:`. "
                "If applying DAW mix/track/FX/MIDI edits or running an offline sandbox_exec script, append a fenced `daw_actions` JSON block."
            )
        return "\n\n".join(sections)

    @staticmethod
    def _extract_suggested_prompt(reply_text: str) -> str:
        return _extract_prompt_line(reply_text)


class FrontierSDKStubAdapter(AgentProviderAdapter):
    """
    Backward-compatible placeholder adapter retained for callers/tests referencing
    `FrontierSDKStubAdapter` directly.
    """

    def __init__(
        self,
        provider_id: str,
        display_name: str,
        cli_binary: str,
        env_var: str,
        auth_hint: str,
    ):
        self.provider_id = provider_id
        self.display_name = display_name
        self.auth_mode = "subscription_sdk"
        self.transport = "acp_stdio"
        self.acp_host_id = provider_id
        self.command = cli_binary
        self._cli_binary = cli_binary
        self._env_var = env_var
        self._auth_hint = auth_hint

    def is_available(self) -> bool:
        return bool(os.getenv(self._env_var) or shutil.which(self._cli_binary))

    def status_detail(self) -> str:
        if self.is_available():
            return f"CLI/Key detected - ACP/SDK adapter ready ({self._auth_hint})"
        return f"Not connected - {self._auth_hint}"

    def run_turn(self, request: AgentTurnRequest) -> AgentTurnResponse:
        local_fallback = ApolloLocalAdapter().run_turn(request)
        return AgentTurnResponse(
            request_id=request.request_id,
            thread_id=request.thread_id,
            provider_id=self.provider_id,
            provider_name=self.display_name,
            actual_provider_id="apollo_local",
            actual_model_id="apollo_local_fallback",
            fallback_used=True,
            fallback_reason="Pending sign-in",
            agency_mode=request.agency_mode,
            reply_text=(
                f"{self.display_name} subscription bridge is not signed in yet ({self._auth_hint}). "
                f"Prepared a local Apollo draft in the meantime:\n\n{local_fallback.reply_text}"
            ),
            suggested_prompt=local_fallback.suggested_prompt,
            suggested_negative_prompt=local_fallback.suggested_negative_prompt,
            suggested_action=local_fallback.suggested_action,
            suggested_genre=local_fallback.suggested_genre,
            suggested_bpm=local_fallback.suggested_bpm,
            suggested_bars=local_fallback.suggested_bars,
            tool_notes=[f"Provider: {self.display_name} (pending sign-in)", *local_fallback.tool_notes],
            tool_activities=local_fallback.tool_activities,
            action_cards=local_fallback.action_cards,
            daw_actions=local_fallback.daw_actions,
            status="auth_required",
        )


def _default_runtime_dir(config_dir: Optional[Path] = None) -> Path:
    if config_dir is not None:
        return Path(config_dir)
    if os.getenv("APOLLO_AGENT_CONFIG_DIR", "").strip():
        return resolve_agent_config_dir()
    if os.getenv("PYTEST_CURRENT_TEST"):
        # Keep unit tests strictly isolated from the user's real ~/.apollo files
        return Path(tempfile.mkdtemp(prefix="apollo_agent_test_"))
    return resolve_agent_config_dir()


class AgentBridgeRegistry:
    """
    Central coordinator managing:
    - Active & pluggable Producer Agent providers (Apollo Local + BYOK HTTP + Universal ACP hosts)
    - User settings (Skills, Knowledgebases, Tools, Provider Instances, ACP Hosts, Telemetry Opt-Ins)
    - OS Credential Store for BYOK API keys (never persisted in JSON settings)
    - Multi-thread history & progressive learning memory
    - Privacy-first per-provider token usage ledger
    - Modular extension registry
    """

    def __init__(
        self,
        config_dir: Optional[Path] = None,
        secret_store: Optional[SecretStore] = None,
    ) -> None:
        base_dir = _default_runtime_dir(config_dir)
        self.config_dir = base_dir
        self.threads_path = base_dir / "agent_threads.json"
        self.settings_store = AgentSettingsStore(base_dir / "agent_settings.json")
        self.memory_store = AgentMemoryStore(base_dir / "agent_memory.json")
        self.usage_tracker = AgentUsageTracker(base_dir / "agent_usage.json")
        self.gepa_evolver = GepaGenrePackEvolver(
            feedback_store=self.memory_store.feedback_store,
            proposals_dir=base_dir / "rsi" / "proposals",
            genre_packs_dir=base_dir / "genre_packs",
            history_dir=base_dir / "rsi" / "pack_history",
        )
        self.model_registry = ModelCheckpointRegistry(
            base_dir / "models" / "checkpoints" / "registry.json"
        )
        self.frontier_harvest_path = base_dir / "rsi" / "frontier_harvest.jsonl"
        self.midi_anchor_dir = base_dir / "midi_anchor"
        self.module_registry = AgentModuleRegistry()
        self.secret_store: SecretStore = secret_store or create_default_secret_store()

        self._lock = threading.RLock()
        self._adapters: Dict[str, AgentProviderAdapter] = {}
        self._custom_adapters: Dict[str, AgentProviderAdapter] = {}
        self._rebuild_adapters_from_settings()

    def _rebuild_adapters_from_settings(self) -> None:
        with self._lock:
            prev_adapters = dict(self._adapters)
            settings = self.settings_store.get()
            adapters: Dict[str, AgentProviderAdapter] = {}
            adapters["apollo_local"] = ApolloLocalAdapter(settings_store=self.settings_store)

            for inst in settings.provider_instances:
                if inst.driver_kind == "byok_http":
                    byok = ByokHttpAdapter(
                        inst,
                        secret_store=self.secret_store,
                        settings_store=self.settings_store,
                    )
                    prev = prev_adapters.get(inst.provider_id)
                    if isinstance(prev, ByokHttpAdapter):
                        byok._cached_auth_status = prev._cached_auth_status
                    adapters[inst.provider_id] = byok

            for host in settings.acp_hosts:
                acp = AcpStdioAdapter(host, settings_store=self.settings_store)
                prev = prev_adapters.get(host.host_id)
                if isinstance(prev, AcpStdioAdapter):
                    acp._cached_auth_status = prev._cached_auth_status
                    acp._cached_auth_methods = list(prev._cached_auth_methods)
                    acp._cached_model_id = prev._cached_model_id
                adapters[host.host_id] = acp

            for pid, custom in self._custom_adapters.items():
                adapters[pid] = custom
            self._adapters = adapters

    def register(self, adapter: AgentProviderAdapter) -> None:
        with self._lock:
            self._custom_adapters[adapter.provider_id] = adapter
            self._adapters[adapter.provider_id] = adapter

    def list_providers(self) -> List[Dict[str, Any]]:
        with self._lock:
            return [adapter.info().to_dict() for adapter in self._adapters.values()]

    def get(self, provider_id: str) -> AgentProviderAdapter:
        with self._lock:
            return self._adapters.get(provider_id) or self._adapters["apollo_local"]

    def cancel_turn(self, request_id: str) -> bool:
        if not request_id:
            return False
        with self._lock:
            adapters = list(self._adapters.values())
        for adapter in adapters:
            if adapter.cancel_active(request_id):
                return True
        return False

    # ------------------------------------------------------------------
    # P1 Provider Probe, Auth/Login, Secrets & Registry API
    # ------------------------------------------------------------------
    def probe_provider(self, provider_id: str, timeout_seconds: float = 15.0) -> Dict[str, Any]:
        pid = str(provider_id or "").strip()
        with self._lock:
            adapter = self._adapters.get(pid)
        if adapter is None:
            return {
                "provider_id": pid,
                "driver_kind": "unknown",
                "available": False,
                "auth_status": "error",
                "status_detail": f"Unknown provider '{pid}'.",
                "model_id": "",
                "auth_methods": [],
                "latency_ms": 0,
            }
        return adapter.probe(timeout_seconds=timeout_seconds)

    def login_provider(self, provider_id: str, method_id: str = "") -> Dict[str, Any]:
        pid = str(provider_id or "").strip()
        mid = str(method_id or "").strip()
        with self._lock:
            adapter = self._adapters.get(pid)
        if adapter is None:
            return {
                "provider_id": pid,
                "method_id": mid,
                "status": "error",
                "message": f"Unknown provider '{pid}'.",
            }
        if isinstance(adapter, AcpStdioAdapter):
            return adapter.launch_login(method_id=mid)
        if isinstance(adapter, ByokHttpAdapter):
            if adapter.has_api_key() or not adapter.requires_api_key:
                return {
                    "provider_id": pid,
                    "method_id": mid or "api_key",
                    "status": "authenticated",
                    "message": f"{adapter.display_name} API key is configured. Click Test to verify connectivity.",
                }
            return {
                "provider_id": pid,
                "method_id": mid or "api_key",
                "status": "needs_api_key",
                "message": adapter.config.auth_hint or f"Enter and save an API key for {adapter.display_name} in Setup.",
            }
        return {
            "provider_id": pid,
            "method_id": mid,
            "status": "authenticated",
            "message": f"{adapter.display_name} does not require sign-in.",
        }

    def set_provider_api_key(self, provider_id: str, api_key: str) -> Dict[str, Any]:
        pid = str(provider_id or "").strip()
        if not pid:
            raise ValueError("provider_id is required")
        cleaned_key = str(api_key or "").strip()
        if not cleaned_key:
            self.secret_store.delete_secret(pid)
            has_key = False
        else:
            self.secret_store.set_secret(pid, cleaned_key)
            has_key = True
        with self._lock:
            adapter = self._adapters.get(pid)
            if isinstance(adapter, ByokHttpAdapter):
                adapter._cached_auth_status = None
        return {"provider_id": pid, "has_api_key": has_key}

    def delete_provider_api_key(self, provider_id: str) -> Dict[str, Any]:
        pid = str(provider_id or "").strip()
        if not pid:
            raise ValueError("provider_id is required")
        self.secret_store.delete_secret(pid)
        with self._lock:
            adapter = self._adapters.get(pid)
            if isinstance(adapter, ByokHttpAdapter):
                adapter._cached_auth_status = None
            has_key = adapter.has_api_key() if adapter is not None else self.secret_store.has_secret(pid)
        return {"provider_id": pid, "has_api_key": has_key}

    def get_provider_registry(self) -> Dict[str, Any]:
        entries = default_provider_registry_entries()
        out: List[Dict[str, Any]] = []
        for entry in entries:
            item = dict(entry)
            if item.get("driver_kind") == "acp_stdio":
                probe_host = AcpHostConfig(
                    host_id=str(item.get("registry_id", "")),
                    display_name=str(item.get("display_name", "")),
                    command=str(item.get("command", "")),
                    args=list(item.get("args") or []),
                )
                item["installed"] = resolve_acp_command(probe_host) is not None
            else:
                item["installed"] = True
            out.append(item)
        return {"schema_version": 1, "entries": out}

    # ------------------------------------------------------------------
    # Settings, Usage & Memory API (for OSC / JSON-RPC / Desktop UI)
    # ------------------------------------------------------------------
    def get_settings(self) -> Dict[str, Any]:
        data = self.settings_store.to_dict()
        instances = data.get("provider_instances")
        if isinstance(instances, list):
            enriched: List[Dict[str, Any]] = []
            with self._lock:
                adapters = dict(self._adapters)
            for inst in instances:
                if not isinstance(inst, dict):
                    continue
                item = dict(inst)
                pid = str(item.get("provider_id", ""))
                adapter = adapters.get(pid)
                if adapter is not None:
                    info = adapter.info().to_dict()
                    item["has_api_key"] = info["has_api_key"]
                    item["auth_status"] = info["auth_status"]
                    item["available"] = info["available"]
                    item["status_detail"] = info["status_detail"]
                    item["auth_methods"] = info["auth_methods"]
                else:
                    item.setdefault("has_api_key", self.secret_store.has_secret(pid))
                    item.setdefault("auth_status", "disabled" if not item.get("enabled", True) else "ready")
                    item.setdefault("available", False)
                    item.setdefault("status_detail", "")
                    item.setdefault("auth_methods", [])
                enriched.append(item)
            data["provider_instances"] = enriched
        data["model_storage"] = build_model_storage_snapshot(self.settings_store.get().model_storage)
        return data

    def update_settings(self, patch: Dict[str, Any]) -> Dict[str, Any]:
        self.settings_store.update(patch)
        self._rebuild_adapters_from_settings()
        return self.get_settings()

    def get_usage_breakdown(self) -> Dict[str, Any]:
        privacy = self.settings_store.get().telemetry
        return self.usage_tracker.get_local_breakdown(privacy)

    def build_telemetry_export(self) -> Dict[str, Any]:
        privacy = self.settings_store.get().telemetry
        return self.usage_tracker.build_telemetry_export(privacy)

    def reset_usage(self, host_id: Optional[str] = None) -> Dict[str, Any]:
        return self.usage_tracker.reset(host_id=host_id)

    def get_memory_snapshot(self, project_id: str = "") -> Dict[str, Any]:
        return self.memory_store.snapshot_dict(project_id=project_id)

    def record_memory_feedback(self, signal: Dict[str, Any]) -> Dict[str, Any]:
        return self.memory_store.record_feedback(signal)

    def list_modules(self) -> Dict[str, Any]:
        return self.module_registry.summary()

    # ------------------------------------------------------------------
    # Slice 5A Server-Side ScorePlan Tool Dispatch & RSI JSON-RPC Methods
    # ------------------------------------------------------------------
    def dispatch_server_tool(
        self,
        tool_name: str,
        params: Dict[str, Any],
        *,
        agency_mode: AgencyMode | str = AgencyMode.ONE_CLICK,
        enabled_tool_ids: Optional[List[str]] = None,
        regenerator_fn: Optional[Callable[..., Dict[str, Any]]] = None,
    ) -> Dict[str, Any]:
        """Dispatch one of the 3 Slice 5A server tools (author/verify/regenerate_section)."""
        return execute_server_tool(
            tool_name=tool_name,
            params=params,
            settings_store=self.settings_store,
            agency_mode=agency_mode,
            enabled_tool_ids=enabled_tool_ids,
            regenerator_fn=regenerator_fn,
        )

    def record_rsi_feedback(self, params: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
        """Handle JSON-RPC ``rsi/record_feedback`` (SCHEMA_VERSION = 1, zero-PII)."""
        payload = dict(params) if isinstance(params, dict) else {}
        settings = self.settings_store.get()
        if not settings.rsi.rsi_medium_feedback_enabled:
            return {
                "schema_version": 1,
                "status": "disabled",
                "recorded": False,
                "reason": "rsi_medium_feedback_enabled is False",
            }
        try:
            rec = self.memory_store.record_producer_feedback(payload)
        except Exception as exc:
            return {
                "schema_version": 1,
                "status": "error",
                "recorded": False,
                "error": str(exc),
            }
        agg = self.memory_store.aggregate_producer_feedback(genre_id=str(rec.get("genre_id", "")))
        return {
            "schema_version": 1,
            "status": "ok",
            "recorded": True,
            "feedback_id": rec["feedback_id"],
            "genre_id": rec["genre_id"],
            "signal_type": rec["signal_type"],
            "binary_label": rec.get("binary_label"),
            "genre_signal_count": agg["total_signals"],
            "genre_session_count": agg["distinct_sessions"],
            "has_opinion_markdown": bool(rec.get("opinion_markdown")),
            "highlighted_sections": list(rec.get("highlighted_sections") or []),
            "highlighted_bar_ranges": list(rec.get("highlighted_bar_ranges") or []),
            "highlighted_tracks": list(rec.get("highlighted_tracks") or []),
        }

    def repair_rsi_highlighted(
        self,
        params: Optional[Dict[str, Any]] = None,
        *,
        regenerator_fn: Optional[Callable[..., Dict[str, Any]]] = None,
    ) -> Dict[str, Any]:
        """Handle JSON-RPC ``rsi/repair_highlighted`` (SCHEMA_VERSION = 1).

        1. Persists the producer's Markdown critique & highlighted targets to
           ``ProducerFeedbackV1`` (``~/.apollo/rsi/feedback.jsonl``).
        2. Runs targeted critique-guided repair via ``rsi_fast_loop.repair_highlighted_sections``
           scoped strictly to the highlighted sections / bar ranges / tracks.
        """
        from .agent_runtime.rsi_fast_loop import repair_highlighted_sections

        payload = dict(params) if isinstance(params, dict) else {}
        genre_id = str(payload.get("genre_id") or "").strip()
        if not genre_id and isinstance(payload.get("score_plan"), dict):
            genre_id = str(payload["score_plan"].get("genre") or "").strip()
        genre_id = genre_id or "pop"

        opinion_markdown = str(payload.get("opinion_markdown") or "")
        highlighted_sections = payload.get("highlighted_sections")
        highlighted_bar_ranges = payload.get("highlighted_bar_ranges")
        highlighted_tracks = payload.get("highlighted_tracks")
        session_id = str(payload.get("session_id") or "session_default").strip() or "session_default"
        provider_id = str(payload.get("provider_id") or "apollo_local").strip() or "apollo_local"

        # 1. Persist producer critique cleanly to ProducerFeedbackV1 when enabled
        feedback_id = ""
        settings = self.settings_store.get()
        if settings.rsi.rsi_medium_feedback_enabled:
            fb_payload: Dict[str, Any] = {
                "session_id": session_id,
                "genre_id": genre_id,
                "signal_type": str(payload.get("signal_type") or "manual_edit"),
                "provider_tag": provider_id,
                "opinion_markdown": opinion_markdown,
                "highlighted_sections": highlighted_sections if isinstance(highlighted_sections, list) else [],
                "highlighted_bar_ranges": highlighted_bar_ranges if isinstance(highlighted_bar_ranges, list) else [],
                "highlighted_tracks": highlighted_tracks if isinstance(highlighted_tracks, list) else [],
            }
            if payload.get("binary_label") in (-1, 1) and not isinstance(payload.get("binary_label"), bool):
                fb_payload["binary_label"] = int(payload["binary_label"])
            elif opinion_markdown.strip():
                fb_payload["binary_label"] = -1
            try:
                fb_rec = self.memory_store.record_producer_feedback(fb_payload)
                feedback_id = str(fb_rec.get("feedback_id") or "")
            except Exception:
                feedback_id = ""

        # 2. Run targeted critique-guided repair scoped strictly to highlighted sections/bars/tracks
        raw_score_plan = payload.get("score_plan")
        if isinstance(raw_score_plan, str):
            try:
                raw_score_plan = json.loads(raw_score_plan)
            except Exception:
                raw_score_plan = None
        score_plan_arg = raw_score_plan if isinstance(raw_score_plan, dict) else None

        midi_path_raw = str(payload.get("midi_path") or "").strip() or None
        agency = str(payload.get("agency_mode") or AgencyMode.ONE_CLICK.value)

        try:
            repair_res = repair_highlighted_sections(
                genre_id=genre_id,
                opinion_markdown=opinion_markdown,
                highlighted_sections=highlighted_sections if isinstance(highlighted_sections, list) else None,
                highlighted_bar_ranges=highlighted_bar_ranges if isinstance(highlighted_bar_ranges, list) else None,
                highlighted_tracks=highlighted_tracks if isinstance(highlighted_tracks, list) else None,
                score_plan=score_plan_arg,
                midi_path=midi_path_raw,
                settings_store=self.settings_store,
                agency_mode=agency,
            )
        except Exception as exc:
            return {
                "schema_version": 1,
                "status": "error",
                "repaired": False,
                "feedback_id": feedback_id,
                "genre_id": genre_id,
                "error": str(exc),
            }

        # Optional live section regeneration execution when explicitly requested with midi_path + output_dir
        regenerated_midi_path: Optional[str] = None
        output_dir = str(payload.get("output_dir") or "").strip()
        if (
            bool(payload.get("execute_section_regen", False))
            and midi_path_raw
            and output_dir
            and repair_res.get("regeneration_targets")
        ):
            first_target = repair_res["regeneration_targets"][0]
            regen_exec = self.dispatch_server_tool(
                "regenerate_section",
                {
                    "source_midi_path": midi_path_raw,
                    "start_bar": int(first_target["start_bar"]),
                    "end_bar": int(first_target["end_bar"]),
                    "output_dir": output_dir,
                    "target_tracks": list(first_target.get("target_tracks") or []),
                    "prompt": opinion_markdown or str((score_plan_arg or {}).get("prompt") or ""),
                    "genre": repair_res["genre_id"],
                    "render_audio": bool(payload.get("render_audio", False)),
                },
                agency_mode=agency,
                regenerator_fn=regenerator_fn,
            )
            if regen_exec.get("status") == "ok" and regen_exec.get("midi_path"):
                regenerated_midi_path = str(regen_exec["midi_path"])

        out: Dict[str, Any] = {
            "schema_version": 1,
            "status": "ok",
            "repaired": bool(repair_res.get("repaired")),
            "feedback_id": feedback_id,
            "genre_id": repair_res["genre_id"],
            "repaired_sections": list(repair_res.get("repaired_sections") or []),
            "repaired_bar_ranges": list(repair_res.get("repaired_bar_ranges") or []),
            "repaired_tracks": list(repair_res.get("repaired_tracks") or []),
            "applied_changes": list(repair_res.get("applied_changes") or []),
            "daw_actions": list(repair_res.get("daw_actions") or []),
            "regeneration_targets": list(repair_res.get("regeneration_targets") or []),
            "score_plan_patch": dict(repair_res.get("score_plan_patch") or {}),
            "score_plan": repair_res.get("score_plan"),
            "diagnostic": repair_res.get("diagnostic"),
            "summary": str(repair_res.get("summary") or ""),
        }
        if regenerated_midi_path:
            out["regenerated_midi_path"] = regenerated_midi_path
        return out

    def list_rsi_proposals(self, params: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
        """Handle JSON-RPC ``rsi/list_proposals`` (SCHEMA_VERSION = 1)."""
        payload = dict(params) if isinstance(params, dict) else {}
        genre_id = str(payload.get("genre_id") or "").strip()
        status = str(payload.get("status") or "pending").strip() or "pending"
        proposals = self.gepa_evolver.list_proposals(genre_id=genre_id, status=status)
        return {
            "schema_version": 1,
            "status": "ok",
            "count": len(proposals),
            "proposals": proposals,
        }

    def generate_rsi_proposals(self, params: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
        """Handle JSON-RPC ``rsi/generate_proposals`` (SCHEMA_VERSION = 1)."""
        payload = dict(params) if isinstance(params, dict) else {}
        genre_id = str(payload.get("genre_id") or "").strip()
        raw_min_sig = payload.get("min_signals")
        raw_min_sess = payload.get("min_sessions")
        min_signals = int(raw_min_sig) if isinstance(raw_min_sig, int) and not isinstance(raw_min_sig, bool) else None
        min_sessions = int(raw_min_sess) if isinstance(raw_min_sess, int) and not isinstance(raw_min_sess, bool) else None
        raw_diags = payload.get("diagnostics")
        diagnostics = [d for d in raw_diags if isinstance(d, dict)] if isinstance(raw_diags, list) else None
        proposals = self.gepa_evolver.generate_proposals(
            genre_id=genre_id,
            diagnostics=diagnostics,
            min_signals=min_signals,
            min_sessions=min_sessions,
        )
        return {
            "schema_version": 1,
            "status": "ok",
            "generated_count": len(proposals),
            "proposals": proposals,
        }

    def approve_rsi_proposal(self, params: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
        """Handle JSON-RPC ``rsi/approve_proposal`` (mandatory human promotion gate)."""
        payload = dict(params) if isinstance(params, dict) else {}
        proposal_id = str(payload.get("proposal_id") or "").strip()
        if not proposal_id:
            return {"schema_version": 1, "status": "error", "approved": False, "error": "proposal_id is required"}
        res = self.gepa_evolver.approve_proposal(proposal_id)
        return {"schema_version": 1, **res}

    def reject_rsi_proposal(self, params: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
        """Handle JSON-RPC ``rsi/reject_proposal`` (SCHEMA_VERSION = 1)."""
        payload = dict(params) if isinstance(params, dict) else {}
        proposal_id = str(payload.get("proposal_id") or "").strip()
        if not proposal_id:
            return {"schema_version": 1, "status": "error", "rejected": False, "error": "proposal_id is required"}
        reason = str(payload.get("reason") or "").strip()
        res = self.gepa_evolver.reject_proposal(proposal_id, reason=reason)
        return {"schema_version": 1, **res}

    def rollback_genre_pack(self, params: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
        """Handle JSON-RPC ``rsi/rollback_pack`` (SCHEMA_VERSION = 1)."""
        payload = dict(params) if isinstance(params, dict) else {}
        genre_id = str(payload.get("genre_id") or "").strip()
        if not genre_id:
            return {"schema_version": 1, "status": "error", "rolled_back": False, "error": "genre_id is required"}
        target_version = str(payload.get("target_version") or "").strip()
        res = self.gepa_evolver.rollback_genre_pack(genre_id, target_version=target_version)
        return {"schema_version": 1, **res}

    # ------------------------------------------------------------------
    # Slice 5B Genre Mix, Vocal Overdub Orchestration & Durable Threads
    # ------------------------------------------------------------------
    def compose_genre_mix(self, params: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
        """Handle JSON-RPC ``genre/compose_mix`` (SCHEMA_VERSION = 1)."""
        payload = dict(params) if isinstance(params, dict) else {}
        res = self.dispatch_server_tool(
            "compose_genre_mix",
            payload,
            agency_mode=str(payload.get("agency_mode") or AgencyMode.ONE_CLICK.value),
        )
        return {"schema_version": 1, **res}

    def orchestrate_vocal_overdub(self, params: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
        """Handle JSON-RPC ``vocal/orchestrate_overdub`` (SCHEMA_VERSION = 1)."""
        payload = dict(params) if isinstance(params, dict) else {}
        res = self.dispatch_server_tool(
            "orchestrate_vocal_overdub",
            payload,
            agency_mode=str(payload.get("agency_mode") or AgencyMode.ONE_CLICK.value),
        )
        return {"schema_version": 1, **res}

    def _resolve_threads_path(self, params: Optional[Dict[str, Any]] = None) -> Path:
        raw_override = str((params or {}).get("storage_path") or "").strip()
        if raw_override:
            return Path(raw_override).expanduser()
        return self.threads_path

    def save_threads(self, params: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
        """Handle JSON-RPC ``threads/save`` with atomic temp-file rename (SCHEMA_VERSION = 1)."""
        payload = dict(params) if isinstance(params, dict) else {}
        raw_threads = payload.get("threads")
        if not isinstance(raw_threads, list):
            return {
                "schema_version": 1,
                "status": "error",
                "saved": False,
                "error": "threads must be a list of thread objects",
            }

        clean_threads = [dict(t) for t in raw_threads if isinstance(t, dict)]
        active_thread_id = str(payload.get("active_thread_id") or "").strip()
        if not active_thread_id and clean_threads:
            active_thread_id = str(clean_threads[0].get("thread_id") or "").strip()
        updated_at = datetime.now(timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ")
        target_path = self._resolve_threads_path(payload)

        doc: Dict[str, Any] = {
            "schema_version": 1,
            "active_thread_id": active_thread_id,
            "updated_at": updated_at,
            "threads": clean_threads,
        }

        try:
            with self._lock:
                target_path.parent.mkdir(parents=True, exist_ok=True)
                tmp_path = target_path.with_name(f".{target_path.name}.{os.getpid()}.{threading.get_ident()}.tmp")
                tmp_path.write_text(json.dumps(doc, indent=2, ensure_ascii=False), encoding="utf-8")
                os.replace(str(tmp_path), str(target_path))
        except Exception as exc:
            return {
                "schema_version": 1,
                "status": "error",
                "saved": False,
                "storage_path": str(target_path),
                "error": str(exc),
            }

        return {
            "schema_version": 1,
            "status": "ok",
            "saved": True,
            "thread_count": len(clean_threads),
            "active_thread_id": active_thread_id,
            "storage_path": str(target_path),
            "updated_at": updated_at,
        }

    def load_threads(self, params: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
        """Handle JSON-RPC ``threads/load`` from durable local JSON backup (SCHEMA_VERSION = 1)."""
        payload = dict(params) if isinstance(params, dict) else {}
        target_path = self._resolve_threads_path(payload)
        if not target_path.exists() or not target_path.is_file():
            return {
                "schema_version": 1,
                "status": "ok",
                "exists": False,
                "thread_count": 0,
                "active_thread_id": "",
                "threads": [],
                "storage_path": str(target_path),
                "updated_at": "",
            }

        try:
            with self._lock:
                raw_text = target_path.read_text(encoding="utf-8")
            parsed = json.loads(raw_text)
            if not isinstance(parsed, dict):
                raise ValueError("agent_threads.json root must be a JSON object")
            raw_threads = parsed.get("threads")
            threads = [dict(t) for t in raw_threads if isinstance(t, dict)] if isinstance(raw_threads, list) else []
            active_thread_id = str(parsed.get("active_thread_id") or "").strip()
            updated_at = str(parsed.get("updated_at") or "").strip()
        except Exception as exc:
            return {
                "schema_version": 1,
                "status": "error",
                "exists": True,
                "thread_count": 0,
                "active_thread_id": "",
                "threads": [],
                "storage_path": str(target_path),
                "updated_at": "",
                "error": str(exc),
            }

        return {
            "schema_version": 1,
            "status": "ok",
            "exists": True,
            "thread_count": len(threads),
            "active_thread_id": active_thread_id,
            "threads": threads,
            "storage_path": str(target_path),
            "updated_at": updated_at,
        }

    # ------------------------------------------------------------------
    # Slice 6 Model Checkpoint Registry & Frontier Distillation JSON-RPC
    # ------------------------------------------------------------------
    def _resolve_model_registry(self, params: Optional[Dict[str, Any]] = None) -> ModelCheckpointRegistry:
        raw_override = str((params or {}).get("registry_path") or "").strip()
        if raw_override:
            return ModelCheckpointRegistry(registry_path=raw_override)
        return self.model_registry

    def get_rsi_model_status(self, params: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
        """Handle JSON-RPC ``rsi/model_status`` (SCHEMA_VERSION = 1)."""
        payload = dict(params) if isinstance(params, dict) else {}
        reg = self._resolve_model_registry(payload)
        status = reg.get_registry_status()
        return {
            "schema_version": 1,
            "status": "ok",
            **status,
        }

    def promote_rsi_checkpoint(self, params: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
        """Handle JSON-RPC ``rsi/promote_checkpoint`` requiring passing PromotionVerdictV1."""
        payload = dict(params) if isinstance(params, dict) else {}
        raw_verdict = payload.get("verdict")
        if raw_verdict is None:
            return {
                "schema_version": 1,
                "status": "error",
                "promoted": False,
                "error": "verdict (PromotionVerdictV1) is required",
            }
        try:
            from apollo_colab_kit.eval_gate import validate_promotion_verdict

            validated_verdict = validate_promotion_verdict(raw_verdict)
        except Exception as exc:
            return {
                "schema_version": 1,
                "status": "error",
                "promoted": False,
                "error": f"Invalid PromotionVerdictV1: {exc}",
            }

        version = str(
            payload.get("version") or getattr(validated_verdict, "candidate_version", "") or ""
        ).strip()
        gguf_path = str(payload.get("gguf_path") or "").strip()
        if not version:
            return {
                "schema_version": 1,
                "status": "error",
                "promoted": False,
                "error": "version (semver) is required",
            }
        if not gguf_path:
            return {
                "schema_version": 1,
                "status": "error",
                "promoted": False,
                "error": "gguf_path is required",
            }

        base_model = str(payload.get("base_model") or "gemma4").strip() or "gemma4"
        expected_sha256 = payload.get("expected_sha256")
        exp_sha = str(expected_sha256).strip() if expected_sha256 else None
        reg = self._resolve_model_registry(payload)
        try:
            res = reg.promote_checkpoint(
                version=version,
                gguf_path=gguf_path,
                verdict=validated_verdict,
                base_model=base_model,
                expected_sha256=exp_sha,
            )
            return {
                "schema_version": 1,
                "status": "ok",
                **res,
            }
        except (CheckpointPromotionError, ValueError, OSError) as exc:
            return {
                "schema_version": 1,
                "status": "error",
                "promoted": False,
                "error": str(exc),
            }

    def rollback_rsi_checkpoint(self, params: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
        """Handle JSON-RPC ``rsi/rollback_checkpoint`` (1-click manual rollback)."""
        payload = dict(params) if isinstance(params, dict) else {}
        reason = str(payload.get("reason") or "manual").strip() or "manual"
        reg = self._resolve_model_registry(payload)
        res = reg.rollback_checkpoint(reason=reason)
        return {
            "schema_version": 1,
            "status": "ok" if res.get("rolled_back") else "error",
            **res,
        }

    def set_rsi_distill_opt_in(self, params: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
        """Handle JSON-RPC ``rsi/set_distill_opt_in`` updating opt-in and provider allowlist."""
        payload = dict(params) if isinstance(params, dict) else {}
        rsi_patch: Dict[str, Any] = {}

        if "rsi_frontier_distill_opt_in" in payload or "opt_in" in payload:
            raw_opt = (
                payload["rsi_frontier_distill_opt_in"]
                if "rsi_frontier_distill_opt_in" in payload
                else payload["opt_in"]
            )
            if not isinstance(raw_opt, bool):
                return {
                    "schema_version": 1,
                    "status": "error",
                    "updated": False,
                    "error": "rsi_frontier_distill_opt_in must be a boolean",
                }
            rsi_patch["rsi_frontier_distill_opt_in"] = raw_opt

        raw_allow = (
            payload.get("rsi_distill_provider_allowlist")
            if "rsi_distill_provider_allowlist" in payload
            else payload.get("provider_allowlist")
        )
        if raw_allow is not None:
            if not isinstance(raw_allow, dict):
                return {
                    "schema_version": 1,
                    "status": "error",
                    "updated": False,
                    "error": "rsi_distill_provider_allowlist must be a dict[str, bool]",
                }
            merge_mode = bool(payload.get("merge_allowlist", False))
            base_allow = (
                dict(self.settings_store.get().rsi.rsi_distill_provider_allowlist)
                if merge_mode
                else {}
            )
            for k, v in raw_allow.items():
                key = str(k or "").strip()
                if key:
                    base_allow[key] = bool(v)
            rsi_patch["rsi_distill_provider_allowlist"] = base_allow

        if not rsi_patch:
            cur = self.settings_store.get().rsi
            return {
                "schema_version": 1,
                "status": "ok",
                "updated": False,
                "rsi_frontier_distill_opt_in": cur.rsi_frontier_distill_opt_in,
                "rsi_distill_provider_allowlist": dict(cur.rsi_distill_provider_allowlist),
                "rsi": cur.to_dict(),
            }

        updated = self.settings_store.update({"rsi": rsi_patch})
        return {
            "schema_version": 1,
            "status": "ok",
            "updated": True,
            "rsi_frontier_distill_opt_in": updated.rsi.rsi_frontier_distill_opt_in,
            "rsi_distill_provider_allowlist": dict(updated.rsi.rsi_distill_provider_allowlist),
            "rsi": updated.rsi.to_dict(),
        }

    def export_rsi_distill_bundle(self, params: Optional[Dict[str, Any]] = None) -> Dict[str, Any]:
        """Handle JSON-RPC ``rsi/export_distill_bundle`` delegating to ``apollo_colab_kit``."""
        payload = dict(params) if isinstance(params, dict) else {}
        settings = self.settings_store.get()

        ts_tag = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
        output_dir = str(
            payload.get("output_dir") or (self.config_dir / "rsi" / "bundles" / f"bundle_{ts_tag}")
        ).strip()

        human_anchor_dir: Optional[str] = None
        if payload.get("human_anchor_dir"):
            human_anchor_dir = str(payload["human_anchor_dir"]).strip()
        elif self.midi_anchor_dir.is_dir():
            human_anchor_dir = str(self.midi_anchor_dir)

        frontier_harvest_path: Optional[str] = None
        if payload.get("frontier_harvest_path"):
            frontier_harvest_path = str(payload["frontier_harvest_path"]).strip()
        elif settings.rsi.rsi_frontier_distill_opt_in and self.frontier_harvest_path.is_file():
            frontier_harvest_path = str(self.frontier_harvest_path)

        studio_feedback_path: Optional[str] = None
        if payload.get("studio_feedback_path"):
            studio_feedback_path = str(payload["studio_feedback_path"]).strip()
        elif self.memory_store.feedback_store.storage_path.is_file():
            studio_feedback_path = str(self.memory_store.feedback_store.storage_path)

        base_ckpt = payload.get("base_checkpoint_id")
        if not base_ckpt:
            base_ckpt = self.model_registry.get_registry_status().get("active_version")

        try:
            from apollo_colab_kit.distill_export import (
                ManifestConstraintError,
                export_rsi_distill_bundle as _export_bundle,
            )

            raw_leak_mode = str(payload.get("strict_leakage_mode") or "filter").strip().lower()
            if raw_leak_mode not in ("filter", "raise"):
                return {
                    "schema_version": 1,
                    "status": "error",
                    "exported": False,
                    "error": f"strict_leakage_mode must be 'filter' or 'raise', got {raw_leak_mode!r}",
                }
            leak_mode: Literal["filter", "raise"] = "raise" if raw_leak_mode == "raise" else "filter"

            result = _export_bundle(
                output_dir=output_dir,
                human_midi_records=payload.get("human_midi_records"),
                frontier_teacher_records=payload.get("frontier_teacher_records"),
                studio_feedback_records=payload.get("studio_feedback_records"),
                self_local_records=payload.get("self_local_records"),
                preference_records=payload.get("preference_records"),
                human_anchor_dir=human_anchor_dir,
                frontier_harvest_path=frontier_harvest_path,
                studio_feedback_path=studio_feedback_path,
                golden_prompts_path=payload.get("golden_prompts_path"),
                strict_leakage_mode=leak_mode,
                jaccard_threshold=float(payload.get("jaccard_threshold", 0.60)),
                min_frontier_reward=float(payload.get("min_frontier_reward", 0.85)),
                frontier_novelty_threshold=float(payload.get("frontier_novelty_threshold", 0.85)),
                bundle_id=payload.get("bundle_id"),
                base_checkpoint_id=base_ckpt,
                parent_bundle_id=payload.get("parent_bundle_id"),
                golden_structural_hashes=payload.get("golden_structural_hashes"),
            )
        except ManifestConstraintError as exc:
            return {
                "schema_version": 1,
                "status": "error",
                "exported": False,
                "error_type": "ManifestConstraintError",
                "error": str(exc),
            }
        except Exception as exc:
            return {
                "schema_version": 1,
                "status": "error",
                "exported": False,
                "error": str(exc),
            }

        manifest_obj = result.get("manifest")
        manifest_dict = result.get("manifest_dict")
        if manifest_dict is None and manifest_obj is not None and hasattr(manifest_obj, "to_schema_dict"):
            manifest_dict = manifest_obj.to_schema_dict()
        leakage_rep = result.get("leakage_report")
        if leakage_rep is not None and hasattr(leakage_rep, "to_dict"):
            leakage_rep = leakage_rep.to_dict()

        return {
            "schema_version": 1,
            "status": "ok",
            "exported": True,
            "bundle_id": result.get("bundle_id"),
            "output_dir": str(result.get("output_dir") or output_dir),
            "manifest": manifest_dict,
            "manifest_path": str(result.get("manifest_path") or ""),
            "zero_golden_leakage_verified": bool(result.get("zero_golden_leakage_verified")),
            "golden_prompts_sha256": result.get("golden_prompts_sha256"),
            "shard_paths": {
                str(k): str(v) for k, v in (result.get("shard_paths") or {}).items()
            },
            "counts": dict(result.get("counts") or {}),
            "ratios": dict(result.get("ratios") or {}),
            "leakage_report": leakage_rep,
        }

    def handle_jsonrpc(
        self,
        method: str,
        params: Optional[Dict[str, Any]] = None,
        *,
        regenerator_fn: Optional[Callable[..., Dict[str, Any]]] = None,
    ) -> Dict[str, Any]:
        """
        Dispatch additive Slice 5A/5B/6 JSON-RPC methods (strictly ``SCHEMA_VERSION = 1``):
        - ``rsi/record_feedback``
        - ``rsi/list_proposals``
        - ``rsi/generate_proposals``
        - ``rsi/approve_proposal``
        - ``rsi/reject_proposal``
        - ``rsi/rollback_pack``
        - ``rsi/model_status``
        - ``rsi/promote_checkpoint``
        - ``rsi/rollback_checkpoint``
        - ``rsi/set_distill_opt_in``
        - ``rsi/export_distill_bundle``
        - ``genre/compose_mix`` | ``vocal/orchestrate_overdub``
        - ``threads/save`` | ``threads/load``
        - ``tools/author_score_plan`` | ``tools/verify_score_plan_and_midi`` | ``tools/regenerate_section``
          | ``tools/compose_genre_mix`` | ``tools/orchestrate_vocal_overdub``
        """
        m = str(method or "").strip()
        p = dict(params) if isinstance(params, dict) else {}
        if m == "rsi/record_feedback":
            return self.record_rsi_feedback(p)
        if m == "rsi/repair_highlighted":
            return self.repair_rsi_highlighted(p, regenerator_fn=regenerator_fn)
        if m == "rsi/list_proposals":
            return self.list_rsi_proposals(p)
        if m == "rsi/generate_proposals":
            return self.generate_rsi_proposals(p)
        if m == "rsi/approve_proposal":
            return self.approve_rsi_proposal(p)
        if m == "rsi/reject_proposal":
            return self.reject_rsi_proposal(p)
        if m == "rsi/rollback_pack":
            return self.rollback_genre_pack(p)
        if m == "rsi/model_status":
            return self.get_rsi_model_status(p)
        if m == "rsi/promote_checkpoint":
            return self.promote_rsi_checkpoint(p)
        if m == "rsi/rollback_checkpoint":
            return self.rollback_rsi_checkpoint(p)
        if m == "rsi/set_distill_opt_in":
            return self.set_rsi_distill_opt_in(p)
        if m == "rsi/export_distill_bundle":
            return self.export_rsi_distill_bundle(p)
        if m == "genre/compose_mix":
            return self.compose_genre_mix(p)
        if m == "vocal/orchestrate_overdub":
            return self.orchestrate_vocal_overdub(p)
        if m == "threads/save":
            return self.save_threads(p)
        if m == "threads/load":
            return self.load_threads(p)
        if m in (
            "tools/author_score_plan",
            "tools/verify_score_plan_and_midi",
            "tools/regenerate_section",
            "tools/compose_genre_mix",
            "tools/orchestrate_vocal_overdub",
        ):
            tname = m.split("/", 1)[1]
            res = self.dispatch_server_tool(
                tname,
                p,
                agency_mode=str(p.get("agency_mode") or AgencyMode.ONE_CLICK.value),
                regenerator_fn=regenerator_fn,
            )
            return {"schema_version": 1, **res}
        return {
            "schema_version": 1,
            "status": "error",
            "error": f"Unknown JSON-RPC method: {m}",
        }

    # ------------------------------------------------------------------
    # Turn Execution (Synchronous & Streaming)
    # ------------------------------------------------------------------
    def handle_turn(self, payload: Dict[str, Any]) -> Dict[str, Any]:
        return self.handle_turn_stream(payload, on_chunk=None)

    def handle_turn_stream(
        self,
        payload: Dict[str, Any],
        on_chunk: Optional[StreamCallback] = None,
    ) -> Dict[str, Any]:
        req = AgentTurnRequest.from_dict(payload)
        settings = self.settings_store.get()

        # Merge stored thread history if client did not inline history
        if not req.history and req.thread_id:
            req.history = self.memory_store.get_thread_history(req.thread_id, max_turns=10)

        # Resolve active skills, knowledgebases, tools, and progressive memories
        context_bundle = self.settings_store.resolve_active_context_bundle(
            enabled_skill_ids=req.enabled_skill_ids,
            enabled_kb_ids=req.enabled_kb_ids,
            enabled_tool_ids=req.enabled_tool_ids,
        )
        context_bundle["settings_store"] = self.settings_store

        applied_memories: List[str] = []
        if settings.progressive_learning_enabled:
            relevant = self.memory_store.retrieve_relevant_memories(
                query=f"{req.message} {req.genre} {req.active_prompt}",
                project_id=req.project_id,
                max_items=5,
            )
            if relevant:
                applied_memories = [f"{m.value} ({int(m.confidence * 100)}%)" for m in relevant]
                context_bundle["memory_applied"] = applied_memories
                context_bundle["memory_prompt_block"] = "\n".join(f"- {m.value}" for m in relevant)

        adapter = self.get(req.provider_id)

        # Inject Tier-1 GenrePack brief & built-in synth catalog summary when Frontier ACP/BYOK plans songs
        if getattr(adapter, "driver_kind", "apollo_local") in ("acp_stdio", "byok_http"):
            detected_genre: Optional[str] = None
            try:
                from .genre_pack_adapter import compile_frontier_brief, detect_genre_from_prompt

                detected_genre = detect_genre_from_prompt(
                    f"{req.message} {req.active_prompt}".strip(),
                    genre_hint=req.genre or None,
                )
                if detected_genre:
                    t1_brief = compile_frontier_brief(detected_genre)
                    if t1_brief:
                        context_bundle["genre_pack_id"] = detected_genre
                        context_bundle["genre_pack_brief"] = t1_brief
            except Exception:
                pass
            try:
                from .instrument_catalog import APOLLO_SYNTH_MACRO_KEYS, get_all_built_in_synth_presets

                presets_list = get_all_built_in_synth_presets()
                preset_ids = ", ".join(p.id for p in presets_list)
                macro_keys = ", ".join(APOLLO_SYNTH_MACRO_KEYS)
                context_bundle["ai_synth_catalog_prompt"] = (
                    f"Built-in synth presets: {preset_ids}\n"
                    f"Normalized 0..1 macros: {macro_keys}"
                )
            except Exception:
                pass

        if on_chunk is not None and req.stream:
            resp = adapter.run_turn_stream(req, on_chunk=on_chunk, context_bundle=context_bundle)
        else:
            resp = adapter.run_turn_stream(req, on_chunk=None, context_bundle=context_bundle)

        if applied_memories and not resp.memory_applied:
            resp.memory_applied = applied_memories

        # Auto-dispatch `policy == "auto"` Slice 5A/5B/11 server tools emitted in daw_actions
        server_tool_results: List[Dict[str, Any]] = []
        latest_score_plan: Optional[Dict[str, Any]] = None
        latest_custom_motifs: Optional[Dict[str, Any]] = None
        latest_synth_macros: Optional[Dict[str, Any]] = None
        latest_motif_diagnostics: Optional[Dict[str, Any]] = None
        latest_verifier_diag: Optional[Dict[str, Any]] = None
        authored_score_plan_ok = False
        verified_score_plan_ok = False
        agency = AgencyMode.parse(req.agency_mode)
        for act in list(resp.daw_actions):
            tname = str(act.get("tool_name") or "").strip().lower()
            if tname not in SERVER_BRIDGE_TOOLS:
                continue
            spec = DAW_TOOL_SPECS.get(tname)
            if spec is None:
                continue
            # Auto-execute policy="auto" tools (or any tool in AgencyMode.AUTO)
            if spec.policy == "auto" or agency == AgencyMode.AUTO:
                tool_params = dict(act.get("params") or {})
                if (
                    tname == "verify_score_plan_and_midi"
                    and "score_plan" not in tool_params
                    and latest_score_plan is not None
                ):
                    tool_params["score_plan"] = latest_score_plan
                t_res = self.dispatch_server_tool(
                    tname,
                    tool_params,
                    agency_mode=agency,
                    enabled_tool_ids=req.enabled_tool_ids,
                )
                server_tool_results.append(t_res)
                if t_res.get("score_plan"):
                    latest_score_plan = t_res["score_plan"]
                    if tname == "author_score_plan" and t_res.get("status") == "ok":
                        authored_score_plan_ok = True
                if tname == "author_score_plan" and t_res.get("status") == "ok":
                    if isinstance(t_res.get("custom_motifs"), dict):
                        latest_custom_motifs = t_res["custom_motifs"]
                    if isinstance(t_res.get("synth_macros"), dict):
                        latest_synth_macros = t_res["synth_macros"]
                    if isinstance(t_res.get("motif_diagnostics"), dict):
                        latest_motif_diagnostics = t_res["motif_diagnostics"]
                if t_res.get("verifier_diagnostic"):
                    latest_verifier_diag = t_res["verifier_diagnostic"]
                    if tname == "verify_score_plan_and_midi" and t_res.get("status") == "ok":
                        verified_score_plan_ok = True
                        if latest_score_plan is None and isinstance(tool_params.get("score_plan"), dict):
                            latest_score_plan = dict(tool_params["score_plan"])
                resp.tool_activities.append(ToolActivityEvent(
                    title=f"Server Tool: {tname}",
                    name=tname,
                    kind="analyze" if tname == "verify_score_plan_and_midi" else "tool",
                    status="completed" if t_res.get("status") == "ok" else "error",
                    summary=(
                        f"genre={t_res.get('genre_id', '')}, hard_gate={t_res.get('hard_gate_passed', '')}"
                        if tname == "verify_score_plan_and_midi"
                        else f"status={t_res.get('status')}"
                    ),
                ))

        # Slice 11: Forward validated custom_motifs & synth_macros into generation action cards & options
        gen_sidecar_options: Dict[str, Any] = {}
        if latest_custom_motifs is not None:
            gen_sidecar_options["custom_motifs"] = latest_custom_motifs
        if latest_synth_macros is not None:
            gen_sidecar_options["synth_macros"] = latest_synth_macros
        if latest_score_plan is not None or gen_sidecar_options:
            for card in resp.action_cards:
                if card.action_type in ("generate", "regenerate"):
                    if latest_score_plan is not None and "score_plan" not in card.params:
                        card.params["score_plan"] = latest_score_plan
                    if gen_sidecar_options:
                        existing_opts = (
                            dict(card.params["options"])
                            if isinstance(card.params.get("options"), dict)
                            else {}
                        )
                        existing_opts.update(gen_sidecar_options)
                        card.params["options"] = existing_opts

        # Slice 6: Strictly opt-in Frontier teacher distillation harvest
        # (guaranteed no-op whenever rsi_frontier_distill_opt_in is False)
        frontier_harvest_result: Optional[Dict[str, Any]] = None
        is_frontier_turn = (
            getattr(adapter, "driver_kind", "apollo_local") in ("acp_stdio", "byok_http")
            and not resp.fallback_used
        )
        if (
            settings.rsi.rsi_frontier_distill_opt_in
            and is_frontier_turn
            and authored_score_plan_ok
            and verified_score_plan_ok
            and latest_score_plan is not None
            and latest_verifier_diag is not None
        ):
            harvest_provider = resp.actual_provider_id or resp.provider_id or req.provider_id
            harvest_prompt = str(latest_score_plan.get("prompt") or req.message or "").strip()
            frontier_harvest_result = harvest_frontier_generation(
                provider_id=harvest_provider,
                prompt=harvest_prompt,
                score_plan=latest_score_plan,
                diagnostic=latest_verifier_diag,
                settings=settings.rsi,
                usage_tracker=self.usage_tracker,
                harvest_path=self.frontier_harvest_path,
                estimated_usd=(resp.usage.estimated_cost_usd if resp.usage else 0.0),
                estimated_tokens=(resp.usage.total_tokens if resp.usage and resp.usage.total_tokens > 0 else None),
            )

        # Persist thread turn & observe progressive learning signals
        if req.message:
            self.memory_store.record_turn(
                thread_id=req.thread_id,
                user_text=req.message,
                agent_text=resp.reply_text,
                provider_id=resp.provider_id,
                suggested_prompt=resp.suggested_prompt,
                agency_mode=resp.agency_mode,
                project_id=req.project_id,
            )
            if settings.progressive_learning_enabled and resp.status in ("ok", "auth_required"):
                self.memory_store.observe_turn_for_learning(
                    user_message=req.message,
                    negative_prompt=resp.suggested_negative_prompt or req.negative_prompt,
                    matched_genre=resp.suggested_genre or req.genre,
                    bpm=resp.suggested_bpm or req.bpm,
                    project_id=req.project_id,
                )

        # Record strictly numeric per-ACP-host usage (respecting local tracking setting)
        if resp.usage is not None:
            self.usage_tracker.record_turn_usage(
                record=resp.usage,
                privacy=settings.telemetry,
                streamed=resp.streamed,
                tool_call_count=len(resp.tool_activities),
                is_error=(resp.status == "error"),
            )

        out_dict = resp.to_dict()
        if server_tool_results:
            out_dict["server_tool_results"] = server_tool_results
        if latest_score_plan is not None:
            out_dict["score_plan"] = latest_score_plan
        if latest_custom_motifs is not None:
            out_dict["custom_motifs"] = latest_custom_motifs
        if latest_synth_macros is not None:
            out_dict["synth_macros"] = latest_synth_macros
        if latest_motif_diagnostics is not None:
            out_dict["motif_diagnostics"] = latest_motif_diagnostics
        if gen_sidecar_options:
            out_dict["generation_options"] = dict(gen_sidecar_options)
        if latest_verifier_diag is not None:
            out_dict["verifier_diagnostic"] = latest_verifier_diag
        if frontier_harvest_result is not None:
            out_dict["frontier_harvest"] = frontier_harvest_result
        return out_dict


_DEFAULT_REGISTRY: Optional[AgentBridgeRegistry] = None


_PLANNER_PROVIDER_ALIASES: Dict[str, Tuple[str, ...]] = {
    "antigravity_acp": ("antigravity_cli", "antigravity_acp", "antigravity"),
    "antigravity": ("antigravity_cli", "antigravity_acp"),
    "antigravity_cli": ("antigravity_cli", "antigravity_acp"),
    "claude": ("claude_sdk", "anthropic_api"),
    "claude_acp": ("claude_sdk", "anthropic_api"),
    "gemini": ("gemini_cli", "gemini_api"),
    "gemini_acp": ("gemini_cli", "gemini_api"),
    "openai": ("openai_api", "openai_codex"),
    "codex": ("openai_codex",),
    "codex_acp": ("openai_codex",),
    "copilot": ("copilot_cli",),
}

_LOCAL_PLANNER_IDS = frozenset({"", "apollo_local", "local", "default", "apollo"})


def _resolve_frontier_adapter(
    registry: AgentBridgeRegistry,
    provider_id: str,
) -> Optional[AgentProviderAdapter]:
    """Resolve a non-local Frontier ACP/BYOK adapter by ID, alias, or display name."""
    raw = str(provider_id or "").strip()
    low = raw.lower()
    if low in _LOCAL_PLANNER_IDS:
        return None

    with registry._lock:
        adapters = dict(registry._adapters)

    # 1. Exact ID match
    candidate = adapters.get(raw)
    if candidate is None:
        # 2. Case-insensitive ID match
        for pid, ad in adapters.items():
            if pid.lower() == low:
                candidate = ad
                break

    # 3. Alias table match (preferring first available & ready candidate)
    if candidate is None and low in _PLANNER_PROVIDER_ALIASES:
        fallback_match: Optional[AgentProviderAdapter] = None
        for alias_id in _PLANNER_PROVIDER_ALIASES[low]:
            ad = adapters.get(alias_id)
            if ad is None:
                continue
            if fallback_match is None:
                fallback_match = ad
            if ad.is_available() and ad.auth_status() == "ready":
                candidate = ad
                break
        if candidate is None:
            candidate = fallback_match

    # 4. Display-name match (e.g. "Antigravity CLI (ACP)")
    if candidate is None:
        for ad in adapters.values():
            if str(getattr(ad, "display_name", "") or "").strip().lower() == low:
                candidate = ad
                break

    if candidate is None:
        return None
    if getattr(candidate, "driver_kind", "apollo_local") == "apollo_local":
        return None
    return candidate


_VALID_SECTION_TYPES = frozenset(
    {"intro", "verse", "pre_chorus", "chorus", "drop", "bridge", "breakdown", "outro"}
)
_SECTION_TYPE_ALIASES: Dict[str, str] = {
    "hook": "chorus",
    "refrain": "chorus",
    "solo": "bridge",
    "interlude": "bridge",
    "variation": "verse",
    "buildup": "pre_chorus",
    "build_up": "pre_chorus",
    "build": "pre_chorus",
    "prechorus": "pre_chorus",
    "coda": "outro",
    "ending": "outro",
}
_VALID_TRACK_ROLES = frozenset({"drums", "bass", "keys", "lead", "strings", "fx", "pad"})
_TRACK_ROLE_ALIASES: Dict[str, str] = {
    "drum": "drums",
    "percussion": "drums",
    "kit": "drums",
    "rhythm": "drums",
    "sub": "bass",
    "sub_bass": "bass",
    "808": "bass",
    "piano": "keys",
    "ep": "keys",
    "electric_piano": "keys",
    "rhodes": "keys",
    "organ": "keys",
    "chords": "keys",
    "guitar": "keys",
    "wah_guitar": "keys",
    "melody": "lead",
    "synth": "lead",
    "synth_lead": "lead",
    "brass": "lead",
    "horns": "lead",
    "vocal": "lead",
    "talkbox": "lead",
    "arp": "lead",
    "atmos": "pad",
    "atmosphere": "pad",
    "texture": "pad",
    "sfx": "fx",
    "riser": "fx",
}
_VALID_SCALE_MODES = frozenset(
    {"major", "minor", "dorian", "phrygian", "lydian", "mixolydian", "locrian"}
)
_VALID_MOTIF_ROLES = frozenset({"lead", "bass", "keys", "pad", "drums"})
_VALID_ARTICULATIONS = frozenset({"normal", "legato", "glide", "staccato", "accent"})
_ARTICULATION_ALIASES: Dict[str, str] = {
    "ghost": "staccato",
    "muted": "staccato",
    "palm_mute": "staccato",
    "short": "staccato",
    "slide": "glide",
    "portamento": "glide",
    "bend": "glide",
    "sustain": "legato",
    "sustained": "legato",
    "marcato": "accent",
    "punch": "accent",
}


def _sanitize_frontier_score_plan(
    raw_sp: Dict[str, Any],
    *,
    fallback_prompt: str = "",
    fallback_genre: str = "",
    fallback_bpm: Optional[int] = None,
    fallback_key: str = "",
) -> Dict[str, Any]:
    """Coerce benign Frontier LLM JSON quirks into strict frozen ``ScorePlanV1`` fields."""
    out: Dict[str, Any] = {"schema_version": "score_plan_v1"}
    prompt_val = str(raw_sp.get("prompt") or fallback_prompt or "music track").strip()
    out["prompt"] = prompt_val or "music track"

    # BPM
    bpm_raw = raw_sp.get("bpm", raw_sp.get("tempo", fallback_bpm or 120.0))
    try:
        bpm_f = float(bpm_raw) if not isinstance(bpm_raw, bool) else 120.0
    except (TypeError, ValueError):
        bpm_f = float(fallback_bpm or 120.0)
    out["bpm"] = max(30.0, min(220.0, bpm_f))

    # Key & mode (handle combined forms like "Gm", "F# minor", "C Dorian")
    raw_key = str(raw_sp.get("key") or fallback_key or "C").strip()
    raw_mode = str(raw_sp.get("mode") or "").strip().lower()
    m_key = re.match(r"^([A-Ga-g])([#b]?)(.*)$", raw_key)
    if m_key:
        note_letter = m_key.group(1).upper()
        accidental = m_key.group(2)
        tail = m_key.group(3).strip().lower()
        out["key"] = f"{note_letter}{accidental}"
        if not raw_mode and tail:
            if tail in ("m", "min", "minor"):
                raw_mode = "minor"
            elif tail in ("maj", "major"):
                raw_mode = "major"
            elif tail in _VALID_SCALE_MODES:
                raw_mode = tail
    else:
        out["key"] = "C"

    if raw_mode not in _VALID_SCALE_MODES:
        if "min" in raw_mode:
            raw_mode = "minor"
        elif "maj" in raw_mode:
            raw_mode = "major"
        else:
            raw_mode = "minor"
    out["mode"] = raw_mode

    # Optional scalar metadata
    ts_raw = raw_sp.get("time_signature")
    if isinstance(ts_raw, (list, tuple)) and len(ts_raw) == 2:
        try:
            ts0, ts1 = int(ts_raw[0]), int(ts_raw[1])
            if ts0 >= 1 and ts1 >= 1:
                out["time_signature"] = [ts0, ts1]
        except (TypeError, ValueError):
            pass
    elif isinstance(ts_raw, str) and "/" in ts_raw:
        parts = ts_raw.split("/", 1)
        try:
            ts0, ts1 = int(parts[0].strip()), int(parts[1].strip())
            if ts0 >= 1 and ts1 >= 1:
                out["time_signature"] = [ts0, ts1]
        except (TypeError, ValueError):
            pass

    genre_val = str(raw_sp.get("genre") or fallback_genre or "").strip()
    if genre_val:
        out["genre"] = genre_val
    if raw_sp.get("mood"):
        out["mood"] = str(raw_sp["mood"]).strip()
    if isinstance(raw_sp.get("duration_bars"), int) and not isinstance(raw_sp.get("duration_bars"), bool):
        if raw_sp["duration_bars"] >= 1:
            out["duration_bars"] = int(raw_sp["duration_bars"])

    # Sections (strictly name, type, bars, optional energy/tension)
    clean_sections: List[Dict[str, Any]] = []
    for idx, sec in enumerate(raw_sp.get("sections") or []):
        if not isinstance(sec, dict):
            continue
        sec_type_raw = re.sub(r"[\s\-]+", "_", str(sec.get("type") or "").strip().lower()).strip("_")
        sec_type = sec_type_raw if sec_type_raw in _VALID_SECTION_TYPES else _SECTION_TYPE_ALIASES.get(sec_type_raw, "verse")
        sec_name = str(sec.get("name") or f"{sec_type.replace('_', ' ').title()} {idx + 1}").strip()
        try:
            bars_i = int(sec.get("bars", 4))
        except (TypeError, ValueError):
            bars_i = 4
        entry: Dict[str, Any] = {"name": sec_name, "type": sec_type, "bars": max(1, bars_i)}
        for uf in ("energy", "tension"):
            val = sec.get(uf)
            if val is not None and not isinstance(val, bool):
                try:
                    entry[uf] = max(0.0, min(1.0, float(val)))
                except (TypeError, ValueError):
                    pass
        clean_sections.append(entry)
    if clean_sections:
        out["sections"] = clean_sections

    # Chord map (strictly bar, chord — strip extra keys like beats/duration)
    clean_chords: List[Dict[str, Any]] = []
    for cm in raw_sp.get("chord_map") or []:
        if not isinstance(cm, dict):
            continue
        chord_s = str(cm.get("chord") or "").strip()
        if not chord_s:
            continue
        try:
            bar_i = max(1, int(cm.get("bar", 1)))
        except (TypeError, ValueError):
            bar_i = 1
        clean_chords.append({"bar": bar_i, "chord": chord_s})
    if clean_chords:
        out["chord_map"] = clean_chords

    # Tracks (strictly role, instrument, optional pattern_hint/octave/density/activation)
    clean_tracks: List[Dict[str, Any]] = []
    for tr in raw_sp.get("tracks") or []:
        if not isinstance(tr, dict):
            continue
        role_raw = re.sub(r"[\s\-]+", "_", str(tr.get("role") or "").strip().lower()).strip("_")
        role_val = role_raw if role_raw in _VALID_TRACK_ROLES else _TRACK_ROLE_ALIASES.get(role_raw, "keys")
        inst_val = str(tr.get("instrument") or role_val).strip() or role_val
        t_entry: Dict[str, Any] = {"role": role_val, "instrument": inst_val}
        if tr.get("pattern_hint"):
            t_entry["pattern_hint"] = str(tr["pattern_hint"]).strip()
        if tr.get("octave") is not None and not isinstance(tr.get("octave"), bool):
            try:
                t_entry["octave"] = int(tr["octave"])
            except (TypeError, ValueError):
                pass
        if tr.get("density") is not None and not isinstance(tr.get("density"), bool):
            try:
                t_entry["density"] = max(0.0, min(1.0, float(tr["density"])))
            except (TypeError, ValueError):
                pass
        clean_tracks.append(t_entry)
    if clean_tracks:
        out["tracks"] = clean_tracks

    return out


def _sanitize_frontier_custom_motifs(raw_cm: Any) -> Optional[Dict[str, Any]]:
    """Coerce benign Frontier motif quirks (e.g. ``guitar`` role, ``ghost`` articulation, ``pitch`` alias)."""
    if not isinstance(raw_cm, dict):
        return None
    raw_motifs = raw_cm.get("motifs")
    if not isinstance(raw_motifs, list):
        return None
    clean_motifs: List[Dict[str, Any]] = []
    for m in raw_motifs:
        if not isinstance(m, dict):
            continue
        role_raw = re.sub(r"[\s\-]+", "_", str(m.get("role") or "").strip().lower()).strip("_")
        if role_raw in _VALID_MOTIF_ROLES:
            role_val = role_raw
        else:
            mapped = _TRACK_ROLE_ALIASES.get(role_raw, "")
            if mapped not in _VALID_MOTIF_ROLES:
                continue
            role_val = mapped
        try:
            bars_i = max(1, min(8, int(m.get("bars", 2))))
        except (TypeError, ValueError):
            bars_i = 2
        raw_events = m.get("events") if isinstance(m.get("events"), list) else m.get("notes")
        if not isinstance(raw_events, list) or not raw_events:
            continue
        clean_events: List[Dict[str, Any]] = []
        for ev in raw_events[:64]:
            if not isinstance(ev, dict):
                continue
            try:
                beat_f = max(0.0, float(ev.get("beat", 0.0)))
                dur_f = max(0.0625, min(16.0, float(ev.get("duration", 0.5))))
                vel_i = max(1, min(127, int(ev.get("velocity", 88))))
            except (TypeError, ValueError):
                continue
            ev_out: Dict[str, Any] = {"beat": beat_f, "duration": dur_f, "velocity": vel_i}
            midi_raw = ev.get("midi_note", ev.get("pitch"))
            deg_raw = ev.get("scale_degree")
            if midi_raw is not None and not isinstance(midi_raw, bool):
                try:
                    ev_out["midi_note"] = max(0, min(127, int(midi_raw)))
                except (TypeError, ValueError):
                    pass
            if deg_raw is not None and not isinstance(deg_raw, bool):
                try:
                    ev_out["scale_degree"] = max(-14, min(21, int(deg_raw)))
                except (TypeError, ValueError):
                    pass
            if "midi_note" not in ev_out and "scale_degree" not in ev_out:
                continue
            art_raw = str(ev.get("articulation") or "normal").strip().lower()
            ev_out["articulation"] = (
                art_raw if art_raw in _VALID_ARTICULATIONS else _ARTICULATION_ALIASES.get(art_raw, "normal")
            )
            clean_events.append(ev_out)
        if not clean_events:
            continue
        clean_motifs.append(
            {
                "role": role_val,
                "bars": bars_i,
                "events": clean_events,
                "source": "ai",
                "rationale": str(m.get("rationale") or m.get("name") or "")[:120],
            }
        )
    if not clean_motifs:
        return None
    return {"schema_version": "custom_motifs_v1", "motifs": clean_motifs}


def _extract_json_score_plan_fallback(
    reply_text: str,
    *,
    registry: AgentBridgeRegistry,
    fallback_prompt: str = "",
    fallback_genre: str = "",
    fallback_bpm: Optional[int] = None,
    fallback_key: str = "",
) -> Tuple[Optional[Dict[str, Any]], Optional[Dict[str, Any]], Optional[Dict[str, Any]]]:
    """Extract & validate a raw JSON ScorePlan payload from reply text if no daw_actions ran."""
    text = str(reply_text or "").strip()
    if not text:
        return None, None, None
    candidates: List[str] = []
    for m in re.finditer(r"```(?:json|daw_actions)?\s*(.*?)\s*```", text, flags=re.DOTALL | re.IGNORECASE):
        body = m.group(1).strip()
        if body:
            candidates.append(body)
    if not candidates:
        first_brace = text.find("{")
        last_brace = text.rfind("}")
        if first_brace >= 0 and last_brace > first_brace:
            candidates.append(text[first_brace : last_brace + 1])

    for raw_json in candidates:
        try:
            obj = json.loads(raw_json)
        except Exception:
            continue
        if isinstance(obj, list) and obj and isinstance(obj[0], dict):
            obj = obj[0]
        if not isinstance(obj, dict):
            continue
        # Unwrap {"tool_name": "author_score_plan", "params": {...}} if emitted in a json fence
        if isinstance(obj.get("params"), dict) and (
            str(obj.get("tool_name") or obj.get("tool") or "").strip().lower() == "author_score_plan"
        ):
            obj = obj["params"]
        sp_candidate: Optional[Dict[str, Any]] = None
        cm_candidate: Optional[Any] = None
        sm_candidate: Optional[Any] = None
        if isinstance(obj.get("score_plan"), dict):
            sp_candidate = obj["score_plan"]
            cm_candidate = obj.get("custom_motifs")
            sm_candidate = obj.get("synth_macros")
        elif "sections" in obj and ("tracks" in obj or "chord_map" in obj):
            sp_candidate = obj
            cm_candidate = obj.get("custom_motifs")
            sm_candidate = obj.get("synth_macros")
        if sp_candidate is None:
            continue
        sanitized_sp = _sanitize_frontier_score_plan(
            sp_candidate,
            fallback_prompt=fallback_prompt,
            fallback_genre=fallback_genre,
            fallback_bpm=fallback_bpm,
            fallback_key=fallback_key,
        )
        params: Dict[str, Any] = {"score_plan": sanitized_sp}
        if cm_candidate is not None:
            sanitized_cm = _sanitize_frontier_custom_motifs(cm_candidate)
            if sanitized_cm is not None:
                params["custom_motifs"] = sanitized_cm
        if sm_candidate is not None:
            params["synth_macros"] = sm_candidate
        res = registry.dispatch_server_tool("author_score_plan", params, agency_mode=AgencyMode.AUTO)
        if res.get("status") == "ok" and isinstance(res.get("score_plan"), dict):
            return (
                res["score_plan"],
                res.get("custom_motifs") if isinstance(res.get("custom_motifs"), dict) else None,
                res.get("synth_macros") if isinstance(res.get("synth_macros"), dict) else None,
            )
    return None, None, None


def plan_score_with_provider(
    provider_id: str,
    prompt: str,
    *,
    genre: str = "",
    bpm: Optional[int] = None,
    key: str = "",
    duration_bars: Optional[int] = None,
    timeout_sec: float = 90.0,
    registry: Optional[AgentBridgeRegistry] = None,
    progress_callback: Optional[Callable[[str, float, str], None]] = None,
    provider_label: str = "",
) -> Optional[Dict[str, Any]]:
    """Run a one-shot Frontier ACP / BYOK ScorePlanV1 authoring turn with strict timeout.

    Returns ``{"score_plan": ..., "custom_motifs": ..., "synth_macros": ..., "provider": provider_id}``
    when the selected Frontier provider is authenticated, reachable, and produces a valid
    ``ScorePlanV1``; otherwise returns ``None`` cleanly without ever raising or crashing
    generation.
    """
    try:
        pid = str(provider_id or "").strip()
        if pid.lower() in _LOCAL_PLANNER_IDS:
            return None

        reg = registry if registry is not None else get_agent_bridge()
        adapter = _resolve_frontier_adapter(reg, pid)
        if adapter is None:
            return None
        if not adapter.is_available():
            return None
        if str(adapter.auth_status() or "").strip().lower() != "ready":
            return None

        req_id = f"plan_{uuid.uuid4().hex[:10]}"
        display_name = str(provider_label or getattr(adapter, "display_name", "") or pid).strip()
        constraints: List[str] = []
        if str(genre or "").strip():
            constraints.append(f"genre={str(genre).strip()}")
        if bpm is not None and int(bpm) > 0:
            constraints.append(f"bpm={int(bpm)}")
        if str(key or "").strip():
            constraints.append(f"key={str(key).strip()}")
        if duration_bars is not None and int(duration_bars) > 0:
            constraints.append(f"duration_bars={int(duration_bars)}")
        constraint_line = (
            f" Constraints: {', '.join(constraints)}." if constraints else ""
        )

        planning_message = (
            f"Compose a compact, musically expressive ScorePlanV1 for: \"{str(prompt or '').strip()}\".{constraint_line}\n"
            "Output ONLY a single compact fenced ```json block (minified or short, no prose, no tool calls) with:\n"
            "- \"score_plan\": {\"schema_version\":\"score_plan_v1\",\"prompt\":...,\"genre\":...,\"bpm\":number,"
            "\"key\":\"C|D|...|Bb|F#\",\"mode\":\"major|minor|dorian|phrygian|lydian|mixolydian|locrian\","
            "\"time_signature\":[4,4],"
            "\"sections\":[{\"name\":...,\"type\":\"intro|verse|pre_chorus|chorus|drop|bridge|breakdown|outro\",\"bars\":int,\"energy\":0..1}],"
            "\"chord_map\":[{\"bar\":int,\"chord\":str}] (4 to 8 key chord changes only),"
            "\"tracks\":[{\"role\":\"drums|bass|keys|lead|strings|fx|pad\",\"instrument\":str,\"density\":0..1}]}\n"
            "- \"custom_motifs\" (optional, max 2 motifs for lead & bass, 6-10 events each): "
            "{\"schema_version\":\"custom_motifs_v1\",\"motifs\":[{\"role\":\"lead|bass|keys|pad|drums\",\"bars\":2,"
            "\"events\":[{\"beat\":float,\"duration\":float,\"velocity\":1..127,\"midi_note\":0..127,"
            "\"articulation\":\"normal|legato|glide|staccato|accent\"}]}]}"
        )

        payload: Dict[str, Any] = {
            "request_id": req_id,
            "thread_id": f"oneshot_plan_{req_id}",
            "provider_id": adapter.provider_id,
            "agency_mode": AgencyMode.AUTO.value,
            "mode": "plan",
            "stream": progress_callback is not None,
            "message": planning_message,
            "active_prompt": str(prompt or "").strip(),
            "genre": str(genre or "").strip(),
            "bpm": int(bpm) if (bpm is not None and int(bpm) > 0) else 0,
            "key": str(key or "").strip(),
            "bars": int(duration_bars) if (duration_bars is not None and int(duration_bars) > 0) else 8,
            "enabled_tool_ids": ["author_score_plan"],
        }

        stream_state = {"thought_ticks": 0, "text_started": False}

        def _on_stream_chunk(chunk: StreamChunkEvent) -> None:
            if progress_callback is None:
                return
            try:
                if chunk.kind == "thought":
                    stream_state["thought_ticks"] += 1
                    pct = min(0.08, 0.04 + 0.01 * min(4, stream_state["thought_ticks"]))
                    progress_callback("planning", pct, f"{display_name} composing arrangement & motifs...")
                elif chunk.kind == "text" and not stream_state["text_started"]:
                    stream_state["text_started"] = True
                    progress_callback("planning", 0.10, f"{display_name} writing score plan & custom motifs...")
            except Exception:
                pass

        result_box: Dict[str, Any] = {}
        done_event = threading.Event()

        def _run_turn() -> None:
            try:
                if progress_callback is not None and hasattr(reg, "handle_turn_stream"):
                    result_box["out"] = reg.handle_turn_stream(payload, on_chunk=_on_stream_chunk)
                else:
                    result_box["out"] = reg.handle_turn(payload)
            except Exception as exc:
                result_box["error"] = exc
            finally:
                done_event.set()

        worker_thread = threading.Thread(
            target=_run_turn,
            name=f"FrontierPlan-{adapter.provider_id}",
            daemon=True,
        )
        worker_thread.start()

        effective_timeout = max(0.1, float(timeout_sec))
        if not done_event.wait(timeout=effective_timeout):
            try:
                reg.cancel_turn(req_id)
            except Exception:
                pass
            return None

        if "error" in result_box:
            return None

        out = result_box.get("out")
        if not isinstance(out, dict):
            return None
        if out.get("fallback_used") or str(out.get("status") or "").lower() != "ok":
            return None

        score_plan = out.get("score_plan") if isinstance(out.get("score_plan"), dict) else None
        custom_motifs = out.get("custom_motifs") if isinstance(out.get("custom_motifs"), dict) else None
        synth_macros = out.get("synth_macros") if isinstance(out.get("synth_macros"), dict) else None

        if score_plan is None:
            score_plan, cm_fb, sm_fb = _extract_json_score_plan_fallback(
                str(out.get("reply_text") or ""),
                registry=reg,
                fallback_prompt=str(prompt or "").strip(),
                fallback_genre=str(genre or "").strip(),
                fallback_bpm=bpm,
                fallback_key=str(key or "").strip(),
            )
            if custom_motifs is None:
                custom_motifs = cm_fb
            if synth_macros is None:
                synth_macros = sm_fb

        if score_plan is None:
            return None

        return {
            "score_plan": score_plan,
            "custom_motifs": custom_motifs,
            "synth_macros": synth_macros,
            "provider": pid,
            "actual_provider_id": str(out.get("actual_provider_id") or adapter.provider_id),
            "provider_name": str(out.get("provider_name") or getattr(adapter, "display_name", pid)),
        }
    except Exception:
        return None


def get_agent_bridge() -> AgentBridgeRegistry:
    """Return the singleton provider-agnostic AgentBridgeRegistry."""
    global _DEFAULT_REGISTRY
    if _DEFAULT_REGISTRY is None:
        _DEFAULT_REGISTRY = AgentBridgeRegistry()
    return _DEFAULT_REGISTRY
