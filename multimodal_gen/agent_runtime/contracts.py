"""
Core versioned contracts for Apollo's modular Producer Agent runtime.

Designed for Slice 1 and forward-compatible expansion across Slices 2-4:
- Universal ACP stdio + local provider adapters
- Agency modes: Ask | 1-Click | Auto
- Live streaming chunks & collapsible tool activity pills
- Toggleable auto-attached session context snapshot
- Modular extension manifests (skills, knowledgebases, tools, rail tabs)
"""

from __future__ import annotations

from abc import ABC, abstractmethod
from dataclasses import dataclass, field
from datetime import datetime, timezone
from enum import Enum
from pathlib import Path
import re
from typing import Any, Callable, Dict, List, Optional
import uuid


AGENT_RUNTIME_SCHEMA_VERSION = 1


def sanitize_metric_identifier(raw: Any, default: str = "default", max_len: int = 80) -> str:
    """
    Sanitize provider/host/model identifiers stored in usage & telemetry ledgers.
    Guarantees local filesystem paths, drive letters, and OS usernames can NEVER
    leak into agent_usage.json or opt-in telemetry exports.
    """
    text = str(raw or "").strip()
    if not text:
        return default
    # Strip surrounding quotes
    if len(text) >= 2 and text[0] == text[-1] and text[0] in ("'", '"'):
        text = text[1:-1].strip()
    # Collapse filesystem paths (Windows C:\... or POSIX /Users/...) to safe basename
    if "\\" in text or "/" in text or re.match(r"^[A-Za-z]:", text):
        # Extract last non-empty path segment without extension
        segments = [s for s in re.split(r"[\\/]+", text) if s and not re.match(r"^[A-Za-z]:$", s)]
        text = Path(segments[-1]).stem if segments else default
    # Keep only safe identifier characters
    cleaned = re.sub(r"[^A-Za-z0-9._:@\-]+", "_", text).strip("_")
    return (cleaned or default)[:max_len]


def utc_now_iso() -> str:
    """Return an ISO-8601 UTC timestamp string."""
    return datetime.now(timezone.utc).isoformat()


class AgencyMode(str, Enum):
    """User-selectable autonomy mode in the Agent Rail header."""

    ASK = "ask"
    ONE_CLICK = "one_click"
    AUTO = "auto"

    @classmethod
    def parse(cls, raw: Any, default: "AgencyMode" = None) -> "AgencyMode":  # type: ignore[assignment]
        fallback = default or cls.ONE_CLICK
        if isinstance(raw, cls):
            return raw
        text = str(raw or "").strip().lower().replace("-", "_").replace(" ", "_")
        if text in ("ask", "confirm", "manual"):
            return cls.ASK
        if text in ("one_click", "1_click", "1click", "click", "default"):
            return cls.ONE_CLICK
        if text in ("auto", "autopilot", "autonomous"):
            return cls.AUTO
        return fallback


@dataclass
class SessionContextSnapshot:
    """Toggleable auto-attached DAW & browser session context sent with a turn."""

    attached: bool = True
    bpm: int = 0
    reference_bpm: int = 0
    key: str = ""
    genre: str = ""
    bars: int = 8
    num_takes: int = 1
    tracks: List[str] = field(default_factory=list)
    selected_clip: str = ""
    active_browser_url: str = ""
    project_name: str = ""
    daw_state: Optional[Dict[str, Any]] = None

    @classmethod
    def from_dict(cls, data: Optional[Dict[str, Any]]) -> "SessionContextSnapshot":
        if not isinstance(data, dict):
            return cls()
        raw_daw = data.get("daw_state")
        daw_state: Optional[Dict[str, Any]] = dict(raw_daw) if isinstance(raw_daw, dict) else None
        raw_tracks = data.get("tracks") or []
        tracks = [str(t).strip() for t in raw_tracks if str(t).strip()][:32]
        if not tracks and daw_state is not None and isinstance(daw_state.get("tracks"), list):
            tracks = [
                str(t.get("name", "")).strip()
                for t in daw_state["tracks"]
                if isinstance(t, dict) and str(t.get("name", "")).strip()
            ][:32]
        bpm = int(data.get("bpm", 0) or 0)
        if bpm <= 0 and daw_state is not None and daw_state.get("bpm"):
            try:
                bpm = int(round(float(daw_state["bpm"])))
            except (TypeError, ValueError):
                bpm = 0
        key = str(data.get("key", "")).strip()
        if not key and daw_state is not None and daw_state.get("key"):
            key = str(daw_state["key"]).strip()
        genre = str(data.get("genre", "")).strip()
        if not genre and daw_state is not None and daw_state.get("genre"):
            genre = str(daw_state["genre"]).strip()
        if "bars" in data and data.get("bars"):
            bars = int(data.get("bars", 8) or 8)
        elif daw_state is not None and daw_state.get("bars"):
            try:
                bars = int(round(float(daw_state["bars"])))
            except (TypeError, ValueError):
                bars = 8
        else:
            bars = 8
        return cls(
            attached=bool(data.get("attached", True)),
            bpm=bpm,
            reference_bpm=int(data.get("reference_bpm", 0) or 0),
            key=key,
            genre=genre,
            bars=bars,
            num_takes=int(data.get("num_takes", 1) or 1),
            tracks=tracks,
            selected_clip=str(data.get("selected_clip", "")).strip(),
            active_browser_url=str(data.get("active_browser_url", "")).strip(),
            project_name=str(data.get("project_name", "")).strip(),
            daw_state=daw_state,
        )

    def to_dict(self) -> Dict[str, Any]:
        out: Dict[str, Any] = {
            "attached": self.attached,
            "bpm": self.bpm,
            "key": self.key,
            "genre": self.genre,
            "bars": self.bars,
            "num_takes": self.num_takes,
            "tracks": list(self.tracks),
            "selected_clip": self.selected_clip,
            "active_browser_url": self.active_browser_url,
            "project_name": self.project_name,
        }
        if self.reference_bpm >= 40:
            out["reference_bpm"] = self.reference_bpm
        if self.daw_state is not None:
            out["daw_state"] = dict(self.daw_state)
        return out

    def format_prompt_block(self) -> str:
        """Compact textual context summary for LLM/ACP prompt injection."""
        if not self.attached:
            return ""
        parts: List[str] = []
        if self.bpm > 0:
            if self.reference_bpm >= 40 and self.reference_bpm != self.bpm:
                parts.append(f"BPM={self.bpm} (generated at {self.reference_bpm})")
            else:
                parts.append(f"BPM={self.bpm}")
        if self.key:
            parts.append(f"Key={self.key}")
        if self.genre:
            parts.append(f"Genre={self.genre}")
        if self.bars > 0:
            parts.append(f"Bars={self.bars}")
        if self.tracks:
            parts.append("Tracks=" + ", ".join(self.tracks[:12]))
        if self.selected_clip:
            parts.append(f"SelectedClip={self.selected_clip}")
        if self.active_browser_url:
            parts.append(f"BrowserURL={self.active_browser_url}")
        if not parts:
            return ""
        return "[Session Context] " + " | ".join(parts)


@dataclass
class ToolActivityEvent:
    """Represents a collapsible tool-activity pill entry inside a chat card."""

    tool_call_id: str = ""
    title: str = ""
    name: str = ""
    kind: str = "tool"  # "read" | "analyze" | "daw" | "search" | "tool" | "memory"
    status: str = "completed"  # "pending" | "running" | "completed" | "error" | "denied"
    summary: str = ""
    elapsed_ms: int = 0

    def __post_init__(self) -> None:
        if not self.tool_call_id:
            self.tool_call_id = f"tool_{uuid.uuid4().hex[:8]}"
        if not self.title:
            self.title = self.name or "Tool"

    def to_dict(self) -> Dict[str, Any]:
        return {
            "tool_call_id": self.tool_call_id,
            "title": self.title,
            "name": self.name,
            "kind": self.kind,
            "status": self.status,
            "summary": self.summary,
            "elapsed_ms": int(self.elapsed_ms),
        }

    @classmethod
    def from_dict(cls, data: Dict[str, Any]) -> "ToolActivityEvent":
        return cls(
            tool_call_id=str(data.get("tool_call_id", "")),
            title=str(data.get("title", "")),
            name=str(data.get("name", "")),
            kind=str(data.get("kind", "tool")),
            status=str(data.get("status", "completed")),
            summary=str(data.get("summary", "")),
            elapsed_ms=int(data.get("elapsed_ms", 0) or 0),
        )


@dataclass
class AgentActionCard:
    """Clickable or auto-executable DAW action surfaced in a chat card."""

    action_id: str = ""
    action_type: str = "generate"  # "generate" | "regenerate" | "apply_prompt" | "set_bpm" | "set_genre" | "analyze"
    label: str = "Generate This"
    description: str = ""
    params: Dict[str, Any] = field(default_factory=dict)
    requires_confirmation: bool = False
    undoable: bool = True

    def __post_init__(self) -> None:
        if not self.action_id:
            self.action_id = f"act_{uuid.uuid4().hex[:8]}"

    def to_dict(self) -> Dict[str, Any]:
        return {
            "action_id": self.action_id,
            "action_type": self.action_type,
            "label": self.label,
            "description": self.description,
            "params": dict(self.params),
            "requires_confirmation": bool(self.requires_confirmation),
            "undoable": bool(self.undoable),
        }

    @classmethod
    def from_dict(cls, data: Dict[str, Any]) -> "AgentActionCard":
        params = data.get("params")
        return cls(
            action_id=str(data.get("action_id", "")),
            action_type=str(data.get("action_type", "generate")),
            label=str(data.get("label", "Run Action")),
            description=str(data.get("description", "")),
            params=dict(params) if isinstance(params, dict) else {},
            requires_confirmation=bool(data.get("requires_confirmation", False)),
            undoable=bool(data.get("undoable", True)),
        )


@dataclass
class TokenUsageRecord:
    """
    Strictly numeric per-turn token accounting record.
    Contains ZERO user content, ZERO prompt text, ZERO paths, ZERO PII.
    """

    provider_id: str = "apollo_local"
    acp_host_id: str = "apollo_local"
    model_id: str = ""
    input_tokens: int = 0
    output_tokens: int = 0
    cached_tokens: int = 0
    reasoning_tokens: int = 0
    total_tokens: int = 0
    estimated_cost_usd: float = 0.0
    latency_ms: int = 0
    estimated: bool = False
    timestamp_utc: str = field(default_factory=utc_now_iso)

    def __post_init__(self) -> None:
        self.provider_id = sanitize_metric_identifier(self.provider_id, default="apollo_local", max_len=64)
        self.acp_host_id = sanitize_metric_identifier(self.acp_host_id or self.provider_id, default=self.provider_id, max_len=64)
        if self.model_id:
            self.model_id = sanitize_metric_identifier(self.model_id, default="default", max_len=80)
        self.input_tokens = max(0, int(self.input_tokens or 0))
        self.output_tokens = max(0, int(self.output_tokens or 0))
        self.cached_tokens = max(0, int(self.cached_tokens or 0))
        self.reasoning_tokens = max(0, int(self.reasoning_tokens or 0))
        computed_total = self.input_tokens + self.output_tokens + self.reasoning_tokens
        raw_total = max(0, int(self.total_tokens or 0))
        self.total_tokens = max(raw_total, computed_total)
        self.latency_ms = max(0, int(self.latency_ms or 0))
        self.estimated_cost_usd = max(0.0, float(self.estimated_cost_usd or 0.0))

    def to_dict(self) -> Dict[str, Any]:
        return {
            "provider_id": self.provider_id,
            "acp_host_id": self.acp_host_id,
            "model_id": self.model_id,
            "input_tokens": self.input_tokens,
            "output_tokens": self.output_tokens,
            "cached_tokens": self.cached_tokens,
            "reasoning_tokens": self.reasoning_tokens,
            "total_tokens": self.total_tokens,
            "estimated_cost_usd": round(self.estimated_cost_usd, 6),
            "latency_ms": self.latency_ms,
            "estimated": self.estimated,
            "timestamp_utc": self.timestamp_utc,
        }

    @classmethod
    def from_dict(cls, data: Optional[Dict[str, Any]]) -> "TokenUsageRecord":
        if not isinstance(data, dict):
            return cls()
        return cls(
            provider_id=str(data.get("provider_id", "apollo_local")),
            acp_host_id=str(data.get("acp_host_id", data.get("provider_id", "apollo_local"))),
            model_id=str(data.get("model_id", "")),
            input_tokens=int(data.get("input_tokens", 0) or 0),
            output_tokens=int(data.get("output_tokens", 0) or 0),
            cached_tokens=int(data.get("cached_tokens", 0) or 0),
            reasoning_tokens=int(data.get("reasoning_tokens", 0) or 0),
            total_tokens=int(data.get("total_tokens", 0) or 0),
            estimated_cost_usd=float(data.get("estimated_cost_usd", 0.0) or 0.0),
            latency_ms=int(data.get("latency_ms", 0) or 0),
            estimated=bool(data.get("estimated", False)),
            timestamp_utc=str(data.get("timestamp_utc", "") or utc_now_iso()),
        )


@dataclass
class StreamChunkEvent:
    """Real-time chunk emitted over /agent/stream during a turn."""

    request_id: str
    provider_id: str
    seq: int
    kind: str  # "text" | "thought" | "tool_call" | "tool_update" | "usage" | "done" | "error"
    thread_id: str = "default"
    delta: str = ""
    tool_activity: Optional[ToolActivityEvent] = None
    usage: Optional[TokenUsageRecord] = None
    done: bool = False

    def to_dict(self) -> Dict[str, Any]:
        payload: Dict[str, Any] = {
            "schema_version": AGENT_RUNTIME_SCHEMA_VERSION,
            "request_id": self.request_id,
            "thread_id": self.thread_id,
            "provider_id": self.provider_id,
            "seq": self.seq,
            "kind": self.kind,
            "delta": self.delta,
            "done": self.done,
        }
        if self.tool_activity is not None:
            payload["tool_activity"] = self.tool_activity.to_dict()
        if self.usage is not None:
            payload["usage"] = self.usage.to_dict()
        return payload


StreamCallback = Callable[[StreamChunkEvent], None]


@dataclass
class AgentModuleManifest:
    """
    Modular build extension descriptor for future slices (DAW tools,
    embedded WebView2 Browser, Guided Walkthroughs, user plugins).
    """

    module_id: str
    display_name: str
    version: str = "1.0.0"
    kind: str = "tool"  # "provider" | "skill" | "knowledgebase" | "tool" | "rail_tab" | "walkthrough"
    enabled: bool = True
    capabilities: List[str] = field(default_factory=list)
    description: str = ""
    slice_target: str = "slice_1"

    def to_dict(self) -> Dict[str, Any]:
        return {
            "module_id": self.module_id,
            "display_name": self.display_name,
            "version": self.version,
            "kind": self.kind,
            "enabled": self.enabled,
            "capabilities": list(self.capabilities),
            "description": self.description,
            "slice_target": self.slice_target,
        }


@dataclass
class AgentTurnRequest:
    """Normalized request for a single producer-agent conversation turn."""

    request_id: str = ""
    thread_id: str = "default"
    project_id: str = ""
    message: str = ""
    provider_id: str = "apollo_local"
    mode: str = "chat"  # "chat" | "refine" | "plan"
    agency_mode: str = AgencyMode.ONE_CLICK.value  # "ask" | "one_click" | "auto"
    active_prompt: str = ""
    negative_prompt: str = ""
    genre: str = ""
    bpm: int = 0
    key: str = ""
    bars: int = 8
    num_takes: int = 1
    tracks: List[str] = field(default_factory=list)
    history: List[Dict[str, str]] = field(default_factory=list)
    session_context: SessionContextSnapshot = field(default_factory=SessionContextSnapshot)
    stream: bool = True
    enabled_skill_ids: Optional[List[str]] = None
    enabled_kb_ids: Optional[List[str]] = None
    enabled_tool_ids: Optional[List[str]] = None

    @classmethod
    def from_dict(cls, data: Dict[str, Any]) -> "AgentTurnRequest":
        raw_tracks = data.get("tracks") or []
        tracks = [str(t) for t in raw_tracks if str(t).strip()]
        raw_history = data.get("history") or []
        history: List[Dict[str, str]] = []
        for item in raw_history[-16:]:
            if isinstance(item, dict):
                history.append({
                    "role": str(item.get("role", "user")),
                    "text": str(item.get("text", ""))[:600],
                })

        raw_ctx = data.get("session_context")
        if isinstance(raw_ctx, dict):
            session_ctx = SessionContextSnapshot.from_dict(raw_ctx)
        else:
            session_ctx = SessionContextSnapshot(
                attached=bool(data.get("attach_context", True)),
                bpm=int(data.get("bpm", 0) or 0),
                key=str(data.get("key", "")).strip(),
                genre=str(data.get("genre", "")).strip(),
                bars=int(data.get("bars", 8) or 8),
                num_takes=int(data.get("num_takes", 1) or 1),
                tracks=tracks,
                selected_clip=str(data.get("selected_clip", "")).strip(),
                active_browser_url=str(data.get("active_browser_url", "")).strip(),
                daw_state=dict(data["daw_state"]) if isinstance(data.get("daw_state"), dict) else None,
            )

        # Backfill top-level fields from attached session_context when omitted
        bpm = int(data.get("bpm", 0) or 0)
        if bpm <= 0 and session_ctx.attached and session_ctx.bpm > 0:
            bpm = session_ctx.bpm
        genre = str(data.get("genre", "")).strip()
        if not genre and session_ctx.attached and session_ctx.genre:
            genre = session_ctx.genre
        key = str(data.get("key", "")).strip()
        if not key and session_ctx.attached and session_ctx.key:
            key = session_ctx.key
        bars = int(data.get("bars", 0) or 0)
        if bars <= 0:
            bars = session_ctx.bars if (session_ctx.attached and session_ctx.bars > 0) else 8
        if not tracks and session_ctx.attached and session_ctx.tracks:
            tracks = list(session_ctx.tracks)

        def _opt_str_list(val: Any) -> Optional[List[str]]:
            if val is None:
                return None
            if isinstance(val, list):
                return [str(v).strip() for v in val if str(v).strip()]
            return None

        return cls(
            request_id=str(data.get("request_id", "")),
            thread_id=str(data.get("thread_id", "default")).strip() or "default",
            project_id=str(data.get("project_id", "")).strip(),
            message=str(data.get("message", "")).strip(),
            provider_id=str(data.get("provider_id", "apollo_local")).strip() or "apollo_local",
            mode=str(data.get("mode", "chat")).strip() or "chat",
            agency_mode=AgencyMode.parse(data.get("agency_mode", AgencyMode.ONE_CLICK)).value,
            active_prompt=str(data.get("active_prompt", "")).strip(),
            negative_prompt=str(data.get("negative_prompt", "")).strip(),
            genre=genre,
            bpm=bpm,
            key=key,
            bars=bars,
            num_takes=int(data.get("num_takes", 1) or 1),
            tracks=tracks,
            history=history,
            session_context=session_ctx,
            stream=bool(data.get("stream", True)),
            enabled_skill_ids=_opt_str_list(data.get("enabled_skill_ids")),
            enabled_kb_ids=_opt_str_list(data.get("enabled_kb_ids")),
            enabled_tool_ids=_opt_str_list(data.get("enabled_tool_ids")),
        )


def normalize_auth_method(
    raw: Dict[str, Any],
    default_command: str = "",
    default_args: Optional[List[str]] = None,
) -> Dict[str, Any]:
    """
    Normalize an ACP/BYOK auth method descriptor into the frozen wire shape:
    `{"id": str, "name": str, "description": str, "kind": "agent"|"terminal"|"api_key", "command": str, "args": [str]}`.
    """
    method_id = str(raw.get("id") or raw.get("methodId") or "default").strip() or "default"
    name = str(raw.get("name") or raw.get("title") or method_id).strip()
    description = str(raw.get("description") or "").strip()

    raw_meta = raw.get("_meta")
    if not isinstance(raw_meta, dict):
        raw_meta = raw.get("meta")
    meta: Dict[str, Any] = raw_meta if isinstance(raw_meta, dict) else {}
    term_meta = (
        meta.get("terminal-auth")
        or meta.get("terminalAuth")
        or raw.get("terminal-auth")
        or raw.get("terminalAuth")
        or raw.get("terminal_auth")
    )
    raw_kind = str(raw.get("kind") or raw.get("type") or "").strip().lower()

    if isinstance(term_meta, dict) or raw_kind in ("terminal", "terminal-auth", "terminal_auth"):
        kind = "terminal"
        cmd = str(
            (term_meta.get("command") if isinstance(term_meta, dict) else "")
            or raw.get("command")
            or default_command
            or ""
        ).strip()
        raw_args = (
            term_meta.get("args")
            if isinstance(term_meta, dict) and isinstance(term_meta.get("args"), list)
            else raw.get("args")
        )
        if isinstance(raw_args, list):
            args = [str(a) for a in raw_args if str(a).strip()]
        else:
            args = list(default_args or [])
    elif raw_kind in ("api_key", "apikey", "env_var") or "api_key" in method_id.lower() or "api-key" in method_id.lower():
        kind = "api_key"
        cmd = ""
        args = []
    else:
        kind = "agent"
        cmd = ""
        args = []

    return {
        "id": method_id,
        "name": name,
        "description": description,
        "kind": kind,
        "command": cmd,
        "args": args,
    }


def chunk_text_for_stream(text: str, max_chunk_chars: int = 96) -> List[str]:
    """Split text on natural word boundaries into compact UDP-safe stream deltas."""
    if not text:
        return []
    words = text.split(" ")
    chunks: List[str] = []
    buf: List[str] = []
    buf_len = 0
    for idx, word in enumerate(words):
        sep = " " if idx < len(words) - 1 else ""
        piece = word + sep
        if buf and buf_len + len(piece) > max_chunk_chars:
            chunks.append("".join(buf))
            buf = [piece]
            buf_len = len(piece)
        else:
            buf.append(piece)
            buf_len += len(piece)
    if buf:
        chunks.append("".join(buf))
    return chunks


@dataclass
class AgentTurnResponse:
    """Structured reply returned to the desktop Agent Rail (additive on SCHEMA_VERSION=1)."""

    request_id: str
    provider_id: str
    provider_name: str
    reply_text: str
    suggested_prompt: str = ""
    suggested_negative_prompt: str = ""
    suggested_action: str = "none"  # "none" | "generate" | "regenerate" | "analyze" | "apply_daw_actions"
    suggested_genre: str = ""
    suggested_bpm: int = 0
    suggested_bars: int = 0
    tool_notes: List[str] = field(default_factory=list)
    status: str = "ok"  # "ok" | "auth_required" | "cancelled" | "error"
    thread_id: str = "default"
    agency_mode: str = AgencyMode.ONE_CLICK.value
    action_cards: List[AgentActionCard] = field(default_factory=list)
    daw_actions: List[Dict[str, Any]] = field(default_factory=list)
    tool_activities: List[ToolActivityEvent] = field(default_factory=list)
    usage: Optional[TokenUsageRecord] = None
    memory_applied: List[str] = field(default_factory=list)
    streamed: bool = False
    actual_provider_id: str = ""
    actual_model_id: str = ""
    fallback_used: bool = False
    fallback_reason: str = ""
    auth_methods: List[Dict[str, Any]] = field(default_factory=list)

    def __post_init__(self) -> None:
        if not self.actual_provider_id:
            self.actual_provider_id = self.provider_id
        if not self.actual_model_id and self.usage is not None and self.usage.model_id:
            self.actual_model_id = self.usage.model_id

    def to_dict(self) -> Dict[str, Any]:
        return {
            "schema_version": AGENT_RUNTIME_SCHEMA_VERSION,
            "request_id": self.request_id,
            "thread_id": self.thread_id,
            "provider_id": self.provider_id,
            "provider_name": self.provider_name,
            "actual_provider_id": self.actual_provider_id or self.provider_id,
            "actual_model_id": self.actual_model_id or (self.usage.model_id if self.usage is not None else ""),
            "fallback_used": bool(self.fallback_used),
            "fallback_reason": self.fallback_reason,
            "auth_methods": [normalize_auth_method(m) for m in self.auth_methods if isinstance(m, dict)],
            "agency_mode": self.agency_mode,
            "reply_text": self.reply_text,
            "suggested_prompt": self.suggested_prompt,
            "suggested_negative_prompt": self.suggested_negative_prompt,
            "suggested_action": self.suggested_action,
            "suggested_genre": self.suggested_genre,
            "suggested_bpm": self.suggested_bpm,
            "suggested_bars": self.suggested_bars,
            "tool_notes": list(self.tool_notes),
            "tool_activities": [t.to_dict() for t in self.tool_activities],
            "action_cards": [c.to_dict() for c in self.action_cards],
            "daw_actions": [dict(a) for a in self.daw_actions if isinstance(a, dict)],
            "usage": self.usage.to_dict() if self.usage is not None else None,
            "memory_applied": list(self.memory_applied),
            "streamed": self.streamed,
            "status": self.status,
        }


@dataclass
class ProviderInfo:
    """Metadata describing an installed or pluggable Agent provider adapter."""

    provider_id: str
    display_name: str
    auth_mode: str  # "local" | "subscription_acp" | "subscription_sdk" | "api_key"
    available: bool
    status_detail: str
    transport: str = "local"  # "local" | "byok_http" | "acp_stdio" | "custom_acp"
    acp_host_id: str = ""
    command: str = ""
    supports_streaming: bool = True
    capabilities: List[str] = field(default_factory=list)
    driver_kind: str = "apollo_local"  # "apollo_local" | "byok_http" | "acp_stdio"
    provider_preset: str = ""  # "" | "gemini_api" | "anthropic_api" | "openai_api" | "openai_compatible"
    auth_status: str = "ready"  # "ready" | "auth_required" | "missing_key" | "not_installed" | "disabled"
    requires_api_key: bool = False
    has_api_key: bool = False
    base_url: str = ""
    model_id: str = ""
    custom: bool = False
    auth_methods: List[Dict[str, Any]] = field(default_factory=list)

    def to_dict(self) -> Dict[str, Any]:
        return {
            "provider_id": self.provider_id,
            "display_name": self.display_name,
            "auth_mode": self.auth_mode,
            "available": self.available,
            "status_detail": self.status_detail,
            "transport": self.transport,
            "acp_host_id": self.acp_host_id or self.provider_id,
            "command": self.command,
            "supports_streaming": self.supports_streaming,
            "capabilities": list(self.capabilities),
            "driver_kind": self.driver_kind,
            "provider_preset": self.provider_preset,
            "auth_status": self.auth_status,
            "requires_api_key": bool(self.requires_api_key),
            "has_api_key": bool(self.has_api_key),
            "base_url": self.base_url,
            "model_id": self.model_id,
            "custom": bool(self.custom),
            "auth_methods": [normalize_auth_method(m) for m in self.auth_methods if isinstance(m, dict)],
        }


class AgentProviderAdapter(ABC):
    """Base contract for pluggable Producer Agent providers."""

    provider_id: str = ""
    display_name: str = ""
    auth_mode: str = "local"
    transport: str = "local"
    driver_kind: str = "apollo_local"
    provider_preset: str = ""
    acp_host_id: str = ""
    command: str = ""
    base_url: str = ""
    model_id: str = ""
    requires_api_key: bool = False
    custom: bool = False

    @abstractmethod
    def is_available(self) -> bool:
        """Return True if this provider is authenticated/ready to handle turns."""

    @abstractmethod
    def status_detail(self) -> str:
        """Short human-readable status shown in the Provider selector."""

    @abstractmethod
    def run_turn(self, request: AgentTurnRequest) -> AgentTurnResponse:
        """Process one user turn and return a structured response."""

    def has_api_key(self) -> bool:
        return False

    def auth_status(self) -> str:
        return "ready" if self.is_available() else "auth_required"

    def cached_auth_methods(self) -> List[Dict[str, Any]]:
        return []

    def probe(self, timeout_seconds: float = 15.0) -> Dict[str, Any]:
        """Default lightweight availability probe for custom or local adapters."""
        avail = self.is_available()
        return {
            "provider_id": self.provider_id,
            "driver_kind": self.driver_kind,
            "available": avail,
            "auth_status": self.auth_status(),
            "status_detail": self.status_detail(),
            "model_id": self.model_id,
            "auth_methods": self.cached_auth_methods(),
            "latency_ms": 0,
        }

    def run_turn_stream(
        self,
        request: AgentTurnRequest,
        on_chunk: Optional[StreamCallback] = None,
        context_bundle: Optional[Dict[str, Any]] = None,
    ) -> AgentTurnResponse:
        """
        Process one turn with optional live streaming callbacks.
        Adapters without native streaming fall back to `run_turn()` + chunked emission.
        """
        resp = self.run_turn(request)
        if on_chunk is not None and resp.reply_text:
            seq = 1
            for tool_ev in resp.tool_activities:
                on_chunk(StreamChunkEvent(
                    request_id=request.request_id,
                    thread_id=request.thread_id,
                    provider_id=self.provider_id,
                    seq=seq,
                    kind="tool_call",
                    tool_activity=tool_ev,
                    done=False,
                ))
                seq += 1
            for piece in chunk_text_for_stream(resp.reply_text):
                on_chunk(StreamChunkEvent(
                    request_id=request.request_id,
                    thread_id=request.thread_id,
                    provider_id=self.provider_id,
                    seq=seq,
                    kind="text",
                    delta=piece,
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

    def cancel_active(self, request_id: str) -> bool:
        """Optional hook to cancel an in-flight streaming turn."""
        return False

    def info(self) -> ProviderInfo:
        return ProviderInfo(
            provider_id=self.provider_id,
            display_name=self.display_name,
            auth_mode=self.auth_mode,
            available=self.is_available(),
            status_detail=self.status_detail(),
            transport=self.transport,
            acp_host_id=self.acp_host_id or self.provider_id,
            command=self.command,
            supports_streaming=True,
            capabilities=["chat", "refine", "streaming", "tool_pills", "action_cards"],
            driver_kind=self.driver_kind,
            provider_preset=self.provider_preset,
            auth_status=self.auth_status(),
            requires_api_key=self.requires_api_key,
            has_api_key=self.has_api_key(),
            base_url=self.base_url,
            model_id=self.model_id,
            custom=self.custom,
            auth_methods=self.cached_auth_methods(),
        )
