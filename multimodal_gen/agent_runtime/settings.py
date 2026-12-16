"""
User settings store for Apollo Producer Agent:
- Skills (reusable studio prompt/behavior modules, toggleable & user-extensible)
- Knowledgebases (built-in music KB + local folders/markdown/URL indices)
- Tools (per-tool enable + permission policy: allow | ask | deny)
- Universal ACP Hosts (Gemini CLI, Claude Code ACP, Codex ACP, Copilot CLI, custom)
- Privacy-First Telemetry Opt-Ins (default OFF, zero user content ever exported)
"""

from __future__ import annotations

from dataclasses import dataclass, field
import json
import os
from pathlib import Path
import shutil
import subprocess
import threading
from typing import Any, Dict, List, Optional, Tuple

from .contracts import AGENT_RUNTIME_SCHEMA_VERSION, AgencyMode
from .secrets import strip_secret_fields
from ..subprocess_utils import windows_no_window_kwargs


def resolve_agent_config_dir(override_dir: Optional[Path] = None) -> Path:
    """Resolve persistent storage directory for Apollo agent runtime data."""
    if override_dir is not None:
        return Path(override_dir)
    env_dir = os.getenv("APOLLO_AGENT_CONFIG_DIR", "").strip()
    if env_dir:
        return Path(env_dir)
    return Path.home() / ".apollo"


@dataclass
class SkillSetting:
    skill_id: str
    name: str
    description: str
    enabled: bool = True
    scope: str = "global"  # "global" | "project"
    prompt_instructions: str = ""
    tags: List[str] = field(default_factory=list)
    source_path: str = ""
    builtin: bool = False

    def to_dict(self) -> Dict[str, Any]:
        return {
            "skill_id": self.skill_id,
            "name": self.name,
            "description": self.description,
            "enabled": bool(self.enabled),
            "scope": self.scope,
            "prompt_instructions": self.prompt_instructions,
            "tags": list(self.tags),
            "source_path": self.source_path,
            "builtin": bool(self.builtin),
        }

    @classmethod
    def from_dict(cls, data: Dict[str, Any]) -> "SkillSetting":
        return cls(
            skill_id=str(data.get("skill_id", "")).strip(),
            name=str(data.get("name", "")).strip(),
            description=str(data.get("description", "")).strip(),
            enabled=bool(data.get("enabled", True)),
            scope=str(data.get("scope", "global")).strip() or "global",
            prompt_instructions=str(data.get("prompt_instructions", "")).strip(),
            tags=[str(t).strip() for t in (data.get("tags") or []) if str(t).strip()],
            source_path=str(data.get("source_path", "")).strip(),
            builtin=bool(data.get("builtin", False)),
        )


@dataclass
class KnowledgeBaseSetting:
    kb_id: str
    name: str
    description: str
    enabled: bool = True
    kind: str = "builtin"  # "builtin" | "local_folder" | "markdown_file" | "url_index"
    path_or_uri: str = ""
    tags: List[str] = field(default_factory=list)
    builtin: bool = False

    def to_dict(self) -> Dict[str, Any]:
        return {
            "kb_id": self.kb_id,
            "name": self.name,
            "description": self.description,
            "enabled": bool(self.enabled),
            "kind": self.kind,
            "path_or_uri": self.path_or_uri,
            "tags": list(self.tags),
            "builtin": bool(self.builtin),
        }

    @classmethod
    def from_dict(cls, data: Dict[str, Any]) -> "KnowledgeBaseSetting":
        return cls(
            kb_id=str(data.get("kb_id", "")).strip(),
            name=str(data.get("name", "")).strip(),
            description=str(data.get("description", "")).strip(),
            enabled=bool(data.get("enabled", True)),
            kind=str(data.get("kind", "builtin")).strip() or "builtin",
            path_or_uri=str(data.get("path_or_uri", "")).strip(),
            tags=[str(t).strip() for t in (data.get("tags") or []) if str(t).strip()],
            builtin=bool(data.get("builtin", False)),
        )


@dataclass
class ToolSetting:
    tool_id: str
    name: str
    description: str
    enabled: bool = True
    permission_policy: str = "allow"  # "allow" | "ask" | "deny"
    category: str = "daw"  # "daw" | "analysis" | "browser" | "filesystem" | "mcp"
    builtin: bool = False

    def __post_init__(self) -> None:
        if self.permission_policy not in ("allow", "ask", "deny"):
            self.permission_policy = "ask"

    def to_dict(self) -> Dict[str, Any]:
        return {
            "tool_id": self.tool_id,
            "name": self.name,
            "description": self.description,
            "enabled": bool(self.enabled),
            "permission_policy": self.permission_policy,
            "category": self.category,
            "builtin": bool(self.builtin),
        }

    @classmethod
    def from_dict(cls, data: Dict[str, Any]) -> "ToolSetting":
        return cls(
            tool_id=str(data.get("tool_id", "")).strip(),
            name=str(data.get("name", "")).strip(),
            description=str(data.get("description", "")).strip(),
            enabled=bool(data.get("enabled", True)),
            permission_policy=str(data.get("permission_policy", "ask")).strip().lower(),
            category=str(data.get("category", "daw")).strip() or "daw",
            builtin=bool(data.get("builtin", False)),
        )


def _clean_env_overrides(raw: Any) -> Dict[str, str]:
    if not isinstance(raw, dict):
        return {}
    out: Dict[str, str] = {}
    for k, v in raw.items():
        key = str(k or "").strip()
        if not key:
            continue
        # Never persist obvious raw API key env overrides in settings JSON
        low = key.lower()
        if any(tok in low for tok in ("api_key", "apikey", "secret", "token", "password")):
            continue
        out[key] = str(v if v is not None else "")
    return out


@dataclass
class AcpHostConfig:
    """Configuration for a universal ACP stdio CLI host."""

    host_id: str
    display_name: str
    command: str
    args: List[str] = field(default_factory=list)
    fallback_commands: List[str] = field(default_factory=list)
    env_overrides: Dict[str, str] = field(default_factory=dict)
    model_id: str = ""
    auth_hint: str = ""
    enabled: bool = True
    custom: bool = False
    timeout_seconds: float = 90.0
    init_timeout_seconds: float = 45.0

    def to_dict(self) -> Dict[str, Any]:
        return {
            "host_id": self.host_id,
            "display_name": self.display_name,
            "command": self.command,
            "args": list(self.args),
            "fallback_commands": list(self.fallback_commands),
            "env_overrides": dict(self.env_overrides),
            "model_id": self.model_id,
            "auth_hint": self.auth_hint,
            "enabled": bool(self.enabled),
            "custom": bool(self.custom),
            "timeout_seconds": float(self.timeout_seconds),
            "init_timeout_seconds": float(self.init_timeout_seconds),
        }

    @classmethod
    def from_dict(cls, data: Dict[str, Any]) -> "AcpHostConfig":
        clean = strip_secret_fields(dict(data))
        return cls(
            host_id=str(clean.get("host_id") or clean.get("provider_id") or "").strip(),
            display_name=str(clean.get("display_name", "")).strip(),
            command=str(clean.get("command", "")).strip(),
            args=[str(a) for a in (clean.get("args") or []) if str(a).strip()]
            if isinstance(clean.get("args"), list)
            else [],
            fallback_commands=[str(c).strip() for c in (clean.get("fallback_commands") or []) if str(c).strip()]
            if isinstance(clean.get("fallback_commands"), list)
            else [],
            env_overrides=_clean_env_overrides(clean.get("env_overrides")),
            model_id=str(clean.get("model_id", "")).strip(),
            auth_hint=str(clean.get("auth_hint", "")).strip(),
            enabled=bool(clean.get("enabled", True)),
            custom=bool(clean.get("custom", False)),
            timeout_seconds=max(5.0, float(clean.get("timeout_seconds", 90.0) or 90.0)),
            init_timeout_seconds=max(5.0, float(clean.get("init_timeout_seconds", 45.0) or 45.0)),
        )


@dataclass
class ProviderInstanceConfig:
    """
    t3code-style Driver -> Instance configuration for BYOK HTTP and ACP stdio providers.
    SECURITY INVARIANT: Never stores raw API keys (secrets live exclusively in OS CredMan).
    """

    provider_id: str
    display_name: str
    driver_kind: str = "byok_http"  # "apollo_local" | "byok_http" | "acp_stdio"
    provider_preset: str = ""  # "" | "gemini_api" | "anthropic_api" | "openai_api" | "openai_compatible"
    base_url: str = ""
    model_id: str = ""
    requires_api_key: bool = True
    api_key_env: str = ""
    command: str = ""
    args: List[str] = field(default_factory=list)
    fallback_commands: List[str] = field(default_factory=list)
    env_overrides: Dict[str, str] = field(default_factory=dict)
    auth_hint: str = ""
    enabled: bool = True
    custom: bool = False
    timeout_seconds: float = 90.0
    init_timeout_seconds: float = 45.0

    def __post_init__(self) -> None:
        if self.driver_kind not in ("apollo_local", "byok_http", "acp_stdio"):
            self.driver_kind = "byok_http"
        if self.driver_kind == "acp_stdio":
            self.requires_api_key = False
            self.provider_preset = ""
        elif self.driver_kind == "byok_http":
            if self.provider_preset not in ("gemini_api", "anthropic_api", "openai_api", "openai_compatible"):
                self.provider_preset = "openai_compatible"
        self.env_overrides = _clean_env_overrides(self.env_overrides)

    def to_dict(self) -> Dict[str, Any]:
        return {
            "provider_id": self.provider_id,
            "display_name": self.display_name,
            "driver_kind": self.driver_kind,
            "provider_preset": self.provider_preset,
            "base_url": self.base_url,
            "model_id": self.model_id,
            "requires_api_key": bool(self.requires_api_key),
            "api_key_env": self.api_key_env,
            "command": self.command,
            "args": list(self.args),
            "fallback_commands": list(self.fallback_commands),
            "env_overrides": dict(self.env_overrides),
            "auth_hint": self.auth_hint,
            "enabled": bool(self.enabled),
            "custom": bool(self.custom),
            "timeout_seconds": float(self.timeout_seconds),
            "init_timeout_seconds": float(self.init_timeout_seconds),
        }

    def to_acp_host_config(self) -> AcpHostConfig:
        return AcpHostConfig(
            host_id=self.provider_id,
            display_name=self.display_name,
            command=self.command,
            args=list(self.args),
            fallback_commands=list(self.fallback_commands),
            env_overrides=dict(self.env_overrides),
            model_id=self.model_id,
            auth_hint=self.auth_hint,
            enabled=bool(self.enabled),
            custom=bool(self.custom),
            timeout_seconds=float(self.timeout_seconds),
            init_timeout_seconds=float(self.init_timeout_seconds),
        )

    @classmethod
    def from_acp_host_config(cls, host: AcpHostConfig) -> "ProviderInstanceConfig":
        return cls(
            provider_id=host.host_id,
            display_name=host.display_name,
            driver_kind="acp_stdio",
            provider_preset="",
            base_url="",
            model_id=host.model_id,
            requires_api_key=False,
            api_key_env="",
            command=host.command,
            args=list(host.args),
            fallback_commands=list(host.fallback_commands),
            env_overrides=dict(host.env_overrides),
            auth_hint=host.auth_hint,
            enabled=bool(host.enabled),
            custom=bool(host.custom),
            timeout_seconds=float(host.timeout_seconds),
            init_timeout_seconds=float(host.init_timeout_seconds),
        )

    @classmethod
    def from_dict(cls, data: Dict[str, Any]) -> "ProviderInstanceConfig":
        clean = strip_secret_fields(dict(data))
        driver = str(clean.get("driver_kind", "")).strip().lower()
        if not driver:
            driver = "acp_stdio" if clean.get("command") else "byok_http"
        preset = str(clean.get("provider_preset", "")).strip().lower()
        default_req_key = (driver == "byok_http") and (preset != "openai_compatible")
        req_key = bool(clean.get("requires_api_key", default_req_key))
        return cls(
            provider_id=str(clean.get("provider_id") or clean.get("host_id") or "").strip(),
            display_name=str(clean.get("display_name", "")).strip(),
            driver_kind=driver,
            provider_preset=preset,
            base_url=str(clean.get("base_url", "")).strip(),
            model_id=str(clean.get("model_id") or clean.get("default_model") or "").strip(),
            requires_api_key=req_key,
            api_key_env=str(clean.get("api_key_env", "")).strip(),
            command=str(clean.get("command", "")).strip(),
            args=[str(a) for a in (clean.get("args") or []) if str(a).strip()]
            if isinstance(clean.get("args"), list)
            else [],
            fallback_commands=[str(c).strip() for c in (clean.get("fallback_commands") or []) if str(c).strip()]
            if isinstance(clean.get("fallback_commands"), list)
            else [],
            env_overrides=_clean_env_overrides(clean.get("env_overrides")),
            auth_hint=str(clean.get("auth_hint", "")).strip(),
            enabled=bool(clean.get("enabled", True)),
            custom=bool(clean.get("custom", False)),
            timeout_seconds=max(5.0, float(clean.get("timeout_seconds", 90.0) or 90.0)),
            init_timeout_seconds=max(5.0, float(clean.get("init_timeout_seconds", 45.0) or 45.0)),
        )


@dataclass
class TelemetryPrivacyConfig:
    """
    Privacy-first telemetry settings.
    - Local per-ACP-host breakdown is kept strictly on the user's machine.
    - External telemetry export is STRICTLY opt-in (default False).
    - Prompt/reply content, project names, and paths are NEVER included.
    """

    usage_tracking_local_enabled: bool = True
    external_telemetry_opt_in: bool = False
    include_model_names: bool = True
    include_prompt_content: bool = False  # Hard invariant: always forced False
    retention_days: int = 90

    def __post_init__(self) -> None:
        # Hard privacy invariant: never expose user prompts/content in telemetry.
        self.include_prompt_content = False
        self.retention_days = max(1, min(365, int(self.retention_days or 90)))

    def to_dict(self) -> Dict[str, Any]:
        return {
            "usage_tracking_local_enabled": bool(self.usage_tracking_local_enabled),
            "external_telemetry_opt_in": bool(self.external_telemetry_opt_in),
            "include_model_names": bool(self.include_model_names),
            "include_prompt_content": False,
            "retention_days": self.retention_days,
        }

    @classmethod
    def from_dict(cls, data: Optional[Dict[str, Any]]) -> "TelemetryPrivacyConfig":
        if not isinstance(data, dict):
            return cls()
        return cls(
            usage_tracking_local_enabled=bool(data.get("usage_tracking_local_enabled", True)),
            external_telemetry_opt_in=bool(data.get("external_telemetry_opt_in", False)),
            include_model_names=bool(data.get("include_model_names", True)),
            include_prompt_content=False,
            retention_days=int(data.get("retention_days", 90) or 90),
        )


_RSI_FIELD_NAMES: Tuple[str, ...] = (
    "rsi_fast_local_best_of_n",
    "rsi_fast_local_max_repairs",
    "rsi_fast_frontier_max_repairs",
    "rsi_fast_frontier_hard_gate_only",
    "rsi_daily_usd_cap",
    "rsi_daily_token_cap",
    "rsi_medium_feedback_enabled",
    "rsi_frontier_distill_opt_in",
    "rsi_distill_provider_allowlist",
)


@dataclass
class RsiSettingsConfig:
    """
    Slice 5A Recursive Self-Improvement (RSI) settings with locked /grill-me defaults.
    - Frontier distillation is STRICTLY opt-in OFF by default.
    - Daily USD & token budget caps bound paid Frontier auto-repairs.
    """

    rsi_fast_local_best_of_n: int = 2
    rsi_fast_local_max_repairs: int = 1
    rsi_fast_frontier_max_repairs: int = 1
    rsi_fast_frontier_hard_gate_only: bool = True
    rsi_daily_usd_cap: float = 2.0
    rsi_daily_token_cap: int = 250_000
    rsi_medium_feedback_enabled: bool = True
    rsi_frontier_distill_opt_in: bool = False
    rsi_distill_provider_allowlist: Dict[str, bool] = field(default_factory=dict)

    def __post_init__(self) -> None:
        self.rsi_fast_local_best_of_n = max(1, min(4, int(self.rsi_fast_local_best_of_n)))
        self.rsi_fast_local_max_repairs = max(0, min(3, int(self.rsi_fast_local_max_repairs)))
        self.rsi_fast_frontier_max_repairs = max(0, min(2, int(self.rsi_fast_frontier_max_repairs)))
        self.rsi_fast_frontier_hard_gate_only = bool(self.rsi_fast_frontier_hard_gate_only)
        try:
            usd_val = float(self.rsi_daily_usd_cap)
            if usd_val != usd_val or usd_val < 0.0:
                usd_val = 0.0
        except (TypeError, ValueError):
            usd_val = 2.0
        self.rsi_daily_usd_cap = round(min(1000.0, usd_val), 4)
        try:
            tok_val = int(self.rsi_daily_token_cap)
        except (TypeError, ValueError):
            tok_val = 250_000
        self.rsi_daily_token_cap = max(0, min(100_000_000, tok_val))
        self.rsi_medium_feedback_enabled = bool(self.rsi_medium_feedback_enabled)
        self.rsi_frontier_distill_opt_in = bool(self.rsi_frontier_distill_opt_in)
        clean_allow: Dict[str, bool] = {}
        if isinstance(self.rsi_distill_provider_allowlist, dict):
            for k, v in self.rsi_distill_provider_allowlist.items():
                key = str(k or "").strip()
                if key:
                    clean_allow[key] = bool(v)
        self.rsi_distill_provider_allowlist = clean_allow

    def to_dict(self) -> Dict[str, Any]:
        return {
            "rsi_fast_local_best_of_n": self.rsi_fast_local_best_of_n,
            "rsi_fast_local_max_repairs": self.rsi_fast_local_max_repairs,
            "rsi_fast_frontier_max_repairs": self.rsi_fast_frontier_max_repairs,
            "rsi_fast_frontier_hard_gate_only": bool(self.rsi_fast_frontier_hard_gate_only),
            "rsi_daily_usd_cap": float(self.rsi_daily_usd_cap),
            "rsi_daily_token_cap": int(self.rsi_daily_token_cap),
            "rsi_medium_feedback_enabled": bool(self.rsi_medium_feedback_enabled),
            "rsi_frontier_distill_opt_in": bool(self.rsi_frontier_distill_opt_in),
            "rsi_distill_provider_allowlist": dict(self.rsi_distill_provider_allowlist),
        }

    @classmethod
    def from_dict(cls, data: Optional[Dict[str, Any]]) -> "RsiSettingsConfig":
        if not isinstance(data, dict):
            return cls()
        clean = strip_secret_fields(dict(data))
        raw_allow = clean.get("rsi_distill_provider_allowlist")
        allow_map: Dict[str, bool] = {}
        if isinstance(raw_allow, dict):
            for k, v in raw_allow.items():
                key = str(k or "").strip()
                if key:
                    allow_map[key] = bool(v)
        return cls(
            rsi_fast_local_best_of_n=int(clean.get("rsi_fast_local_best_of_n", 2)),
            rsi_fast_local_max_repairs=int(clean.get("rsi_fast_local_max_repairs", 1)),
            rsi_fast_frontier_max_repairs=int(clean.get("rsi_fast_frontier_max_repairs", 1)),
            rsi_fast_frontier_hard_gate_only=bool(clean.get("rsi_fast_frontier_hard_gate_only", True)),
            rsi_daily_usd_cap=float(clean.get("rsi_daily_usd_cap", 2.0)),
            rsi_daily_token_cap=int(clean.get("rsi_daily_token_cap", 250_000)),
            rsi_medium_feedback_enabled=bool(clean.get("rsi_medium_feedback_enabled", True)),
            rsi_frontier_distill_opt_in=bool(clean.get("rsi_frontier_distill_opt_in", False)),
            rsi_distill_provider_allowlist=allow_map,
        )


VALID_MODEL_TIERS: Tuple[str, ...] = ("local_e4b", "local_26b", "remote_http")
DEFAULT_REMOTE_MODEL_ID = "gemma-4-26b-a4b"

VALID_PLAN_TIERS: Tuple[str, ...] = ("free", "pro", "studio")
DEFAULT_GATEWAY_PROVIDERS: Tuple[str, ...] = ("openai", "anthropic", "xai", "google")
MIN_SPONSOR_ROTATION_SECONDS: int = 30
MAX_SPONSOR_ROTATION_SECONDS: int = 300
MIN_SPONSOR_VIEW_MS: int = 1000
MAX_SPONSOR_VIEW_MS: int = 10000


def is_safe_https_url(url: str) -> bool:
    """Validate that a URL is strictly ASCII https:// with a valid host and no control/whitespace chars."""
    if not isinstance(url, str) or not url:
        return False
    for ch in url:
        code = ord(ch)
        if code <= 0x20 or code >= 0x7F:
            return False
    if not url.lower().startswith("https://"):
        return False
    rest = url[8:]
    if not rest:
        return False
    auth_end = len(rest)
    for idx, ch in enumerate(rest):
        if ch in "/?#":
            auth_end = idx
            break
    authority = rest[:auth_end]
    if not authority or "@" in authority or "\\" in authority:
        return False
    host = authority
    if ":" in authority:
        host, port_str = authority.split(":", 1)
        if not port_str or len(port_str) > 5 or not port_str.isdigit():
            return False
        port_val = int(port_str)
        if port_val <= 0 or port_val > 65535:
            return False
    if len(host) < 3 or host.startswith(".") or host.endswith(".") or ".." in host:
        return False
    has_dot = False
    for ch in host:
        if ch == ".":
            has_dot = True
            continue
        if not (ch.isalnum() or ch == "-"):
            return False
    return has_dot


@dataclass
class EntitlementConfig:
    """
    Slice 22.1 3-tier commercial entitlement configuration (`entitlement_v1` compatible).
    Local + ACP + BYOK remain supported on every tier.
    """

    plan_tier: str = "free"  # "free" | "pro" | "studio"
    sponsors_enabled: bool = True  # Forced False on "pro" and "studio"
    credits_balance_microusd: int = 0
    monthly_grant_microusd: int = 0
    gateway_providers: List[str] = field(default_factory=lambda: list(DEFAULT_GATEWAY_PROVIDERS))
    allow_byok_override: bool = True

    def __post_init__(self) -> None:
        tier = str(self.plan_tier or "free").strip().lower()
        self.plan_tier = tier if tier in VALID_PLAN_TIERS else "free"
        if self.plan_tier in ("pro", "studio"):
            self.sponsors_enabled = False
        else:
            self.sponsors_enabled = bool(self.sponsors_enabled)
        try:
            bal = int(self.credits_balance_microusd or 0)
        except (TypeError, ValueError):
            bal = 0
        self.credits_balance_microusd = max(0, bal)
        try:
            grant = int(self.monthly_grant_microusd or 0)
        except (TypeError, ValueError):
            grant = 0
        self.monthly_grant_microusd = max(0, grant)

        cleaned_providers: List[str] = []
        if isinstance(self.gateway_providers, (list, tuple)):
            for item in self.gateway_providers:
                tok = str(item or "").strip().lower()
                if tok and tok not in cleaned_providers:
                    cleaned_providers.append(tok)
        self.gateway_providers = cleaned_providers if cleaned_providers else list(DEFAULT_GATEWAY_PROVIDERS)
        self.allow_byok_override = bool(self.allow_byok_override)

    def should_show_sponsors(self) -> bool:
        return self.plan_tier == "free" and bool(self.sponsors_enabled)

    def to_dict(self) -> Dict[str, Any]:
        return {
            "plan_tier": self.plan_tier,
            "sponsors_enabled": bool(self.sponsors_enabled),
            "credits_balance_microusd": int(self.credits_balance_microusd),
            "monthly_grant_microusd": int(self.monthly_grant_microusd),
            "gateway_providers": list(self.gateway_providers),
            "allow_byok_override": bool(self.allow_byok_override),
        }

    @classmethod
    def from_dict(cls, data: Optional[Dict[str, Any]]) -> "EntitlementConfig":
        if not isinstance(data, dict):
            return cls()
        clean = strip_secret_fields(dict(data))
        raw_providers = clean.get("gateway_providers")
        providers = (
            [str(p).strip().lower() for p in raw_providers if str(p or "").strip()]
            if isinstance(raw_providers, list)
            else list(DEFAULT_GATEWAY_PROVIDERS)
        )
        return cls(
            plan_tier=str(clean.get("plan_tier", "free") or "free").strip().lower(),
            sponsors_enabled=bool(clean.get("sponsors_enabled", True)),
            credits_balance_microusd=int(clean.get("credits_balance_microusd", 0) or 0),
            monthly_grant_microusd=int(clean.get("monthly_grant_microusd", 0) or 0),
            gateway_providers=providers,
            allow_byok_override=bool(clean.get("allow_byok_override", True)),
        )


@dataclass
class SponsorFeedConfig:
    """
    Slice 22.1 generation-wait sponsor feed settings (`sponsor_feed_v1`).
    Enforces IAB MRC >= 1000 ms viewability floor, >= 30 s rotation floor,
    strictly HTTPS feed URLs, and native-card default (WebView creatives OFF by default).
    """

    feed_url: str = ""
    rotation_seconds_floor: int = MIN_SPONSOR_ROTATION_SECONDS
    min_view_ms: int = MIN_SPONSOR_VIEW_MS
    allow_webview_creatives: bool = False

    def __post_init__(self) -> None:
        raw_url = str(self.feed_url or "").strip()
        self.feed_url = raw_url if is_safe_https_url(raw_url) else ""
        try:
            rot = int(self.rotation_seconds_floor)
        except (TypeError, ValueError):
            rot = MIN_SPONSOR_ROTATION_SECONDS
        self.rotation_seconds_floor = max(
            MIN_SPONSOR_ROTATION_SECONDS, min(MAX_SPONSOR_ROTATION_SECONDS, rot)
        )
        try:
            view_ms = int(self.min_view_ms)
        except (TypeError, ValueError):
            view_ms = MIN_SPONSOR_VIEW_MS
        self.min_view_ms = max(MIN_SPONSOR_VIEW_MS, min(MAX_SPONSOR_VIEW_MS, view_ms))
        self.allow_webview_creatives = bool(self.allow_webview_creatives)

    def to_dict(self) -> Dict[str, Any]:
        return {
            "feed_url": self.feed_url,
            "rotation_seconds_floor": int(self.rotation_seconds_floor),
            "min_view_ms": int(self.min_view_ms),
            "allow_webview_creatives": bool(self.allow_webview_creatives),
        }

    @classmethod
    def from_dict(cls, data: Optional[Dict[str, Any]]) -> "SponsorFeedConfig":
        if not isinstance(data, dict):
            return cls()
        clean = strip_secret_fields(dict(data))
        return cls(
            feed_url=str(clean.get("feed_url", "") or "").strip(),
            rotation_seconds_floor=int(
                clean.get("rotation_seconds_floor", MIN_SPONSOR_ROTATION_SECONDS)
                or MIN_SPONSOR_ROTATION_SECONDS
            ),
            min_view_ms=int(clean.get("min_view_ms", MIN_SPONSOR_VIEW_MS) or MIN_SPONSOR_VIEW_MS),
            allow_webview_creatives=bool(clean.get("allow_webview_creatives", False)),
        )

_VRAM_CACHE_LOCK = threading.Lock()
_VRAM_CACHE_MB: Optional[int] = None


def resolve_repo_models_dir() -> Path:
    """Return the repository-local ``models/`` directory."""
    return Path(__file__).resolve().parents[2] / "models"


def resolve_default_models_dir(override_dir: Optional[Path] = None) -> Path:
    """Resolve the default external directory for large Apollo GGUF model weights."""
    if override_dir is not None:
        return Path(override_dir).expanduser()
    env_dir = os.getenv("APOLLO_MODELS_DIR", "").strip()
    if env_dir:
        return Path(env_dir).expanduser()
    return resolve_agent_config_dir() / "models"


def classify_gguf_tier(filename: str) -> str:
    """Classify a discovered GGUF weight file into an Apollo model tier."""
    low = str(filename or "").strip().lower()
    if "26b" in low:
        return "local_26b"
    if "e4b" in low or "4b" in low:
        return "local_e4b"
    return "custom"


def probe_gpu_vram_mb(*, force_refresh: bool = False) -> int:
    """Safely probe total GPU VRAM in MB via nvidia-smi (cached, never raises)."""
    global _VRAM_CACHE_MB
    with _VRAM_CACHE_LOCK:
        if _VRAM_CACHE_MB is not None and not force_refresh:
            return _VRAM_CACHE_MB

    detected = 0
    try:
        nvidia_smi = shutil.which("nvidia-smi")
        if nvidia_smi:
            proc = subprocess.run(
                [nvidia_smi, "--query-gpu=memory.total", "--format=csv,noheader,nounits"],
                capture_output=True,
                text=True,
                timeout=2.0,
                **windows_no_window_kwargs(),
            )
            if proc.returncode == 0 and proc.stdout:
                vals: List[int] = []
                for line in proc.stdout.splitlines():
                    token = line.strip().split(",")[0].strip()
                    if not token:
                        continue
                    try:
                        val = int(float(token))
                        if val > 0:
                            vals.append(val)
                    except ValueError:
                        continue
                if vals:
                    detected = max(vals)
    except Exception:
        detected = 0

    with _VRAM_CACHE_LOCK:
        _VRAM_CACHE_MB = detected
    return detected


@dataclass
class ModelStorageConfig:
    """Persistent configuration for external GGUF model storage & neural tier routing."""

    models_dir: str = ""
    active_tier: str = "local_e4b"  # "local_e4b" | "local_26b" | "remote_http"
    remote_endpoint: str = ""
    remote_model_id: str = DEFAULT_REMOTE_MODEL_ID

    def __post_init__(self) -> None:
        self.models_dir = str(self.models_dir or "").strip()
        tier = str(self.active_tier or "local_e4b").strip().lower()
        self.active_tier = tier if tier in VALID_MODEL_TIERS else "local_e4b"
        self.remote_endpoint = str(self.remote_endpoint or "").strip()
        self.remote_model_id = str(self.remote_model_id or "").strip() or DEFAULT_REMOTE_MODEL_ID

    def effective_models_dir(self) -> str:
        """Resolve effective models directory honoring APOLLO_MODELS_DIR and persisted path."""
        configured = self.models_dir
        env_dir = os.getenv("APOLLO_MODELS_DIR", "").strip()
        default_fallback = resolve_agent_config_dir() / "models"
        if configured:
            if env_dir:
                try:
                    if Path(configured).expanduser().resolve() == default_fallback.resolve():
                        return str(Path(env_dir).expanduser())
                except OSError:
                    pass
            return str(Path(configured).expanduser())
        if env_dir:
            return str(Path(env_dir).expanduser())
        return str(default_fallback)

    def to_dict(self) -> Dict[str, Any]:
        return {
            "models_dir": self.models_dir,
            "active_tier": self.active_tier,
            "remote_endpoint": self.remote_endpoint,
            "remote_model_id": self.remote_model_id,
        }

    @classmethod
    def from_dict(cls, data: Optional[Dict[str, Any]]) -> "ModelStorageConfig":
        if not isinstance(data, dict):
            return cls()
        clean = strip_secret_fields(dict(data))
        return cls(
            models_dir=str(clean.get("models_dir", "") or "").strip(),
            active_tier=str(clean.get("active_tier", "local_e4b") or "local_e4b").strip().lower(),
            remote_endpoint=str(clean.get("remote_endpoint", "") or "").strip(),
            remote_model_id=str(clean.get("remote_model_id", DEFAULT_REMOTE_MODEL_ID) or DEFAULT_REMOTE_MODEL_ID).strip(),
        )


def _canonical_path_key(path: Path) -> str:
    try:
        resolved = str(path.resolve())
    except OSError:
        resolved = str(path)
    return resolved.lower() if os.name == "nt" else resolved


def discover_local_models(
    config: Optional[ModelStorageConfig] = None,
    *,
    repo_models_dir: Optional[Path] = None,
) -> List[Dict[str, Any]]:
    """Scan configured models_dir, APOLLO_MODELS_DIR, and repo models/ for GGUF files (deduplicated)."""
    cfg = config or ModelStorageConfig()
    search_dirs: List[Path] = [Path(cfg.effective_models_dir())]
    env_dir = os.getenv("APOLLO_MODELS_DIR", "").strip()
    if env_dir:
        search_dirs.append(Path(env_dir).expanduser())
    search_dirs.append(repo_models_dir if repo_models_dir is not None else resolve_repo_models_dir())

    seen_dirs: set[str] = set()
    seen_paths: set[str] = set()
    seen_filenames: set[str] = set()
    discovered: List[Dict[str, Any]] = []

    for directory in search_dirs:
        dir_key = _canonical_path_key(directory)
        if dir_key in seen_dirs:
            continue
        seen_dirs.add(dir_key)
        try:
            if not directory.exists() or not directory.is_dir():
                continue
            entries = sorted(
                (p for p in directory.iterdir() if p.is_file() and p.suffix.lower() == ".gguf"),
                key=lambda p: p.name.lower(),
            )
        except OSError:
            continue

        for entry in entries:
            path_key = _canonical_path_key(entry)
            fname_key = entry.name.lower()
            if path_key in seen_paths or fname_key in seen_filenames:
                continue
            try:
                size_bytes = entry.stat().st_size
                resolved_str = str(entry.resolve())
            except OSError:
                continue
            seen_paths.add(path_key)
            seen_filenames.add(fname_key)
            discovered.append(
                {
                    "filename": entry.name,
                    "path": resolved_str,
                    "size_mb": round(size_bytes / (1024.0 * 1024.0), 1),
                    "tier": classify_gguf_tier(entry.name),
                    "active": False,
                    "_size_bytes": size_bytes,
                }
            )

    # Mark active GGUF model (explicit env override first, else active_tier match)
    env_model = (os.getenv("APOLLO_NEURAL_MODEL") or "").strip()
    active_marked = False
    if env_model:
        env_key = _canonical_path_key(Path(env_model).expanduser())
        for item in discovered:
            if _canonical_path_key(Path(item["path"])) == env_key:
                item["active"] = True
                active_marked = True
                break

    if not active_marked and cfg.active_tier in ("local_e4b", "local_26b"):
        for item in discovered:
            if item["tier"] == cfg.active_tier:
                item["active"] = True
                break

    return discovered


def build_model_storage_snapshot(
    config: Optional[ModelStorageConfig] = None,
    *,
    repo_models_dir: Optional[Path] = None,
    vram_hint_mb: Optional[int] = None,
) -> Dict[str, Any]:
    """Build the frozen `/agent/settings_response` `model_storage` wire payload."""
    cfg = config or ModelStorageConfig()
    raw_models = discover_local_models(cfg, repo_models_dir=repo_models_dir)
    total_bytes = sum(int(m.get("_size_bytes", 0)) for m in raw_models)
    discovered_models: List[Dict[str, Any]] = [
        {
            "filename": str(m["filename"]),
            "path": str(m["path"]),
            "size_mb": float(m["size_mb"]),
            "tier": str(m["tier"]),
            "active": bool(m["active"]),
        }
        for m in raw_models
    ]

    has_e4b = any(m["tier"] == "local_e4b" for m in discovered_models)
    has_26b = any(m["tier"] == "local_26b" for m in discovered_models)
    has_remote = bool(cfg.remote_endpoint.strip())

    tiers: List[Dict[str, Any]] = [
        {
            "tier_id": "local_e4b",
            "label": "Local Standard (Gemma 4 E4B, ~5 GB / 8-12 GB VRAM)",
            "available": has_e4b,
        },
        {
            "tier_id": "local_26b",
            "label": "Local Pro (Gemma 4 26B-A4B MoE, ~17 GB / 24 GB+ VRAM)",
            "available": has_26b,
        },
        {
            "tier_id": "remote_http",
            "label": "Remote HTTP 26B (0 GB local disk)",
            "available": has_remote,
        },
    ]

    vram_mb = int(vram_hint_mb) if vram_hint_mb is not None else probe_gpu_vram_mb()
    return {
        "models_dir": cfg.effective_models_dir(),
        "active_tier": cfg.active_tier,
        "remote_endpoint": cfg.remote_endpoint,
        "remote_model_id": cfg.remote_model_id,
        "total_local_models_mb": round(total_bytes / (1024.0 * 1024.0), 1),
        "discovered_models": discovered_models,
        "tiers": tiers,
        "vram_hint_mb": max(0, vram_mb),
    }


def default_skills() -> List[SkillSetting]:
    return [
        SkillSetting(
            skill_id="arrangement_architect",
            name="Arrangement Architect",
            description="Structures intro/verse/chorus tension arcs, section contrasts, and clear instrument separation.",
            enabled=True,
            scope="global",
            prompt_instructions="Favor clear section contrast, octave separation between chord bed and lead, and cohesive tension arcs.",
            tags=["arrangement", "structure"],
            builtin=True,
        ),
        SkillSetting(
            skill_id="mix_translation_coach",
            name="Mix & Low-End Coach",
            description="Keeps sub/kick mono below 120 Hz and guards headroom for clean mastering translation.",
            enabled=True,
            scope="global",
            prompt_instructions="Ensure tight kick-to-bass phase pocket, clean midrange space, and balanced stereo width.",
            tags=["mixing", "mastering"],
            builtin=True,
        ),
        SkillSetting(
            skill_id="ethiopian_modes_specialist",
            name="Ethiopian Qenet Specialist",
            description="Authentic Tezeta, Bati, Ambassel, and Anchihoye phrasing with krar, masenqo, washint, and kebero.",
            enabled=True,
            scope="global",
            prompt_instructions="Respect authentic Ethiopian pentatonic qenet intervals and call-and-response interplay when Ethiopian styles are requested.",
            tags=["ethiopian", "world"],
            builtin=True,
        ),
        SkillSetting(
            skill_id="mpc_sampling_director",
            name="MPC Chop & Groove Director",
            description="Guides 16-pad sample chopping, boom-bap swing pockets, and layered drum-break resampling.",
            enabled=False,
            scope="global",
            prompt_instructions="Design swung drum pockets and chop-friendly phrasing tailored to MPC 16-pad workflows.",
            tags=["mpc", "sampling"],
            builtin=True,
        ),
    ]


def default_knowledgebases() -> List[KnowledgeBaseSetting]:
    return [
        KnowledgeBaseSetting(
            kb_id="apollo_genre_dna_kb",
            name="Apollo Genre DNA Library",
            description="Built-in genre templates, BPM ranges, signature instrument palettes, and orchestration rules.",
            enabled=True,
            kind="builtin",
            path_or_uri="builtin://genre_dna",
            tags=["genres", "instrumentation"],
            builtin=True,
        ),
        KnowledgeBaseSetting(
            kb_id="apollo_mixing_masterclass_kb",
            name="Apollo Mix & Mastering Guide",
            description="Internal tonal balance, gain-staging, and arrangement heuristics from Apollo masterclass docs.",
            enabled=True,
            kind="builtin",
            path_or_uri="builtin://masterclass_guide",
            tags=["mixing", "tonal_balance"],
            builtin=True,
        ),
    ]


def default_tools() -> List[ToolSetting]:
    return [
        ToolSetting(
            tool_id="prompt_parser",
            name="Apollo Prompt Parser",
            description="Extracts BPM, key, genre, and instrument intent from natural-language prompts.",
            enabled=True,
            permission_policy="allow",
            category="analysis",
            builtin=True,
        ),
        ToolSetting(
            tool_id="genre_dna_lookup",
            name="Genre DNA Lookup",
            description="Queries authentic instrumentation and arrangement cues from Apollo's Genre DNA library.",
            enabled=True,
            permission_policy="allow",
            category="analysis",
            builtin=True,
        ),
        ToolSetting(
            tool_id="daw_generate_audio",
            name="DAW Track Generation",
            description="Triggers MIDI + audio rendering or sectional regeneration in Apollo.",
            enabled=True,
            permission_policy="ask",
            category="daw",
            builtin=True,
        ),
        ToolSetting(
            tool_id="daw_transport_controls",
            name="DAW Parameter Controls",
            description="Applies BPM, key, bars, and genre updates directly to the active Apollo project.",
            enabled=True,
            permission_policy="allow",
            category="daw",
            builtin=True,
        ),
        ToolSetting(
            tool_id="daw_transport_control",
            name="DAW Transport & Global Controls",
            description="Sets project BPM, musical key, genre, bar count, and mastering preset.",
            enabled=True,
            permission_policy="allow",
            category="daw",
            builtin=True,
        ),
        ToolSetting(
            tool_id="daw_mixer_control",
            name="DAW Mixer Controls",
            description="Adjusts track volume, pan, stereo width, mute, and solo states.",
            enabled=True,
            permission_policy="allow",
            category="daw",
            builtin=True,
        ),
        ToolSetting(
            tool_id="daw_fx_control",
            name="DAW FX & Bus Controls",
            description="Enables, bypasses, and adjusts parameters on master and track FX units.",
            enabled=True,
            permission_policy="allow",
            category="daw",
            builtin=True,
        ),
        ToolSetting(
            tool_id="daw_midi_edit",
            name="DAW MIDI Note Editing",
            description="Performs undoable MIDI note edits: transpose, velocity scaling, and quantization.",
            enabled=True,
            permission_policy="allow",
            category="daw",
            builtin=True,
        ),
        ToolSetting(
            tool_id="reference_analyzer",
            name="Reference Audio Analyzer",
            description="Analyzes dropped audio files or reference URLs for tempo, key, and style hints.",
            enabled=True,
            permission_policy="allow",
            category="analysis",
            builtin=True,
        ),
        ToolSetting(
            tool_id="internal_browser_context",
            name="Internal Browser Context (Slice 3 Slot)",
            description="Reads active internal Browser tab URL/reference metadata when attached.",
            enabled=False,
            permission_policy="ask",
            category="browser",
            builtin=True,
        ),
        ToolSetting(
            tool_id="sandbox_exec",
            name="Wasm Linux Sandbox Exec (unkernel)",
            description="Runs offline scripts (net=0) inside Apollo's isolated in-browser Wasm Linux sandbox.",
            enabled=True,
            permission_policy="ask",
            category="sandbox",
            builtin=True,
        ),
        ToolSetting(
            tool_id="author_score_plan",
            name="Author ScorePlan V1",
            description="Builds and validates a strict ScorePlanV1 conditioned by the active Tier-1 GenrePack brief.",
            enabled=True,
            permission_policy="allow",
            category="score_plan",
            builtin=True,
        ),
        ToolSetting(
            tool_id="verify_score_plan_and_midi",
            name="Verify ScorePlan & MIDI",
            description="Runs deterministic MIR & symbolic verifiers returning VerifierDiagnosticV1 faults and scores.",
            enabled=True,
            permission_policy="allow",
            category="score_plan",
            builtin=True,
        ),
        ToolSetting(
            tool_id="regenerate_section",
            name="Regenerate Bar/Track Section",
            description="Performs bar- and track-scoped surgical regeneration via Apollo's section regenerator.",
            enabled=True,
            permission_policy="allow",
            category="score_plan",
            builtin=True,
        ),
    ]


def default_acp_hosts() -> List[AcpHostConfig]:
    """
    Universal ACP stdio host presets reusing user's existing CLI subscription logins.
    Provider IDs keep backward compatibility with existing Apollo desktop IDs.
    """
    return [
        AcpHostConfig(
            host_id="claude_sdk",
            display_name="Claude Code (ACP)",
            command="claude-code-acp",
            args=[],
            fallback_commands=[],
            auth_hint="Install/sign in with Claude Code ACP (e.g. npx @zed-industries/claude-code-acp)",
            enabled=True,
            custom=False,
        ),
        AcpHostConfig(
            host_id="openai_codex",
            display_name="Codex (ACP)",
            command="codex-acp",
            args=[],
            fallback_commands=[],
            auth_hint="Install/sign in with Codex ACP adapter using your ChatGPT/Codex login",
            enabled=True,
            custom=False,
        ),
        AcpHostConfig(
            host_id="antigravity_cli",
            display_name="Antigravity CLI (ACP)",
            command="agy",
            args=["acp"],
            fallback_commands=[],
            auth_hint="Install: irm https://antigravity.google/cli/install.ps1 | iex, then click Sign In (agy acp --login)",
            enabled=True,
            custom=False,
        ),
        AcpHostConfig(
            host_id="gemini_cli",
            display_name="Gemini CLI (ACP)",
            command="gemini",
            args=["--acp", "-e", "none"],
            fallback_commands=[],
            auth_hint="Sign in with Gemini CLI (`gemini -e none`)",
            enabled=True,
            custom=False,
        ),
        AcpHostConfig(
            host_id="copilot_cli",
            display_name="Copilot CLI (ACP)",
            command="copilot",
            args=["--acp"],
            fallback_commands=[],
            auth_hint="Sign in with GitHub Copilot CLI (`copilot --acp`)",
            enabled=True,
            custom=False,
        ),
    ]


def default_byok_providers() -> List[ProviderInstanceConfig]:
    """
    Built-in BYOK Direct HTTP provider instances (zero third-party deps).
    API keys are stored exclusively in OS Credential Manager (or env vars).
    """
    return [
        ProviderInstanceConfig(
            provider_id="gemini_api",
            display_name="Gemini AI Studio (BYOK)",
            driver_kind="byok_http",
            provider_preset="gemini_api",
            base_url="https://generativelanguage.googleapis.com",
            model_id="gemini-2.5-flash",
            requires_api_key=True,
            api_key_env="GEMINI_API_KEY",
            auth_hint="Save a Google AI Studio API key (free tier available) or set GEMINI_API_KEY",
            enabled=True,
            custom=False,
        ),
        ProviderInstanceConfig(
            provider_id="anthropic_api",
            display_name="Anthropic Claude (BYOK)",
            driver_kind="byok_http",
            provider_preset="anthropic_api",
            base_url="https://api.anthropic.com",
            model_id="claude-sonnet-4-20250514",
            requires_api_key=True,
            api_key_env="ANTHROPIC_API_KEY",
            auth_hint="Save an Anthropic API key or set ANTHROPIC_API_KEY",
            enabled=True,
            custom=False,
        ),
        ProviderInstanceConfig(
            provider_id="openai_api",
            display_name="OpenAI (BYOK)",
            driver_kind="byok_http",
            provider_preset="openai_api",
            base_url="https://api.openai.com/v1",
            model_id="gpt-4.1-mini",
            requires_api_key=True,
            api_key_env="OPENAI_API_KEY",
            auth_hint="Save an OpenAI API key or set OPENAI_API_KEY",
            enabled=True,
            custom=False,
        ),
        ProviderInstanceConfig(
            provider_id="remote_gemma_26b",
            display_name="Remote Gemma 4 / OpenAI-Compatible",
            driver_kind="byok_http",
            provider_preset="openai_compatible",
            base_url="http://127.0.0.1:11434/v1",
            model_id="gemma4:26b",
            requires_api_key=False,
            api_key_env="",
            auth_hint="Set Base URL to Ollama, vLLM, llama-server, or OpenRouter (API key optional for local endpoints)",
            enabled=True,
            custom=False,
        ),
    ]


def default_provider_instances() -> List[ProviderInstanceConfig]:
    """Combined default BYOK HTTP + ACP stdio provider instances."""
    return [
        *default_byok_providers(),
        *[ProviderInstanceConfig.from_acp_host_config(h) for h in default_acp_hosts()],
    ]


def default_provider_registry_entries() -> List[Dict[str, Any]]:
    """
    Zed-style ACP CLI Registry + curated BYOK HTTP preset templates returned
    by `/agent/registry/get` -> `/agent/registry_response`.
    """
    return [
        {
            "registry_id": "antigravity_cli",
            "display_name": "Antigravity CLI (ACP)",
            "driver_kind": "acp_stdio",
            "provider_preset": "",
            "command": "agy",
            "args": ["acp"],
            "base_url": "",
            "default_model": "gemini-2.5-pro",
            "auth_hint": "Install: irm https://antigravity.google/cli/install.ps1 | iex, then click Sign In (agy acp --login)",
            "description": "Google Antigravity CLI over Agent Client Protocol (official successor to Gemini CLI).",
            "installed": False,
        },
        {
            "registry_id": "gemini_cli",
            "display_name": "Gemini CLI (ACP)",
            "driver_kind": "acp_stdio",
            "provider_preset": "",
            "command": "gemini",
            "args": ["--acp", "-e", "none"],
            "base_url": "",
            "default_model": "gemini-2.5-pro",
            "auth_hint": "Run `gemini -e none` to sign in with Google",
            "description": "Google Gemini CLI over Agent Client Protocol (reuses your Google login).",
            "installed": False,
        },
        {
            "registry_id": "claude_code_acp",
            "display_name": "Claude Code (ACP)",
            "driver_kind": "acp_stdio",
            "provider_preset": "",
            "command": "claude-code-acp",
            "args": [],
            "base_url": "",
            "default_model": "claude-sonnet-4",
            "auth_hint": "Install `npx @zed-industries/claude-code-acp` and run `claude auth login`",
            "description": "Anthropic Claude Code CLI over Agent Client Protocol.",
            "installed": False,
        },
        {
            "registry_id": "codex_acp",
            "display_name": "OpenAI Codex (ACP)",
            "driver_kind": "acp_stdio",
            "provider_preset": "",
            "command": "codex-acp",
            "args": [],
            "base_url": "",
            "default_model": "codex",
            "auth_hint": "Run `codex login` with your ChatGPT/Codex subscription",
            "description": "OpenAI Codex CLI adapter over Agent Client Protocol.",
            "installed": False,
        },
        {
            "registry_id": "copilot_cli",
            "display_name": "GitHub Copilot CLI (ACP)",
            "driver_kind": "acp_stdio",
            "provider_preset": "",
            "command": "copilot",
            "args": ["--acp"],
            "base_url": "",
            "default_model": "copilot",
            "auth_hint": "Run `copilot login` with your GitHub account",
            "description": "GitHub Copilot CLI over Agent Client Protocol.",
            "installed": False,
        },
        {
            "registry_id": "opencode_acp",
            "display_name": "OpenCode (ACP)",
            "driver_kind": "acp_stdio",
            "provider_preset": "",
            "command": "opencode",
            "args": ["acp"],
            "base_url": "",
            "default_model": "",
            "auth_hint": "Install OpenCode CLI (`opencode acp`)",
            "description": "OpenCode multi-provider CLI agent over Agent Client Protocol.",
            "installed": False,
        },
        {
            "registry_id": "goose_acp",
            "display_name": "Goose (ACP)",
            "driver_kind": "acp_stdio",
            "provider_preset": "",
            "command": "goose",
            "args": ["acp"],
            "base_url": "",
            "default_model": "",
            "auth_hint": "Install Block Goose CLI (`goose acp`)",
            "description": "Block Goose CLI agent over Agent Client Protocol.",
            "installed": False,
        },
        {
            "registry_id": "gemini_api",
            "display_name": "Gemini AI Studio (BYOK)",
            "driver_kind": "byok_http",
            "provider_preset": "gemini_api",
            "command": "",
            "args": [],
            "base_url": "https://generativelanguage.googleapis.com",
            "default_model": "gemini-2.5-flash",
            "auth_hint": "Requires Google AI Studio API key (free tier available)",
            "description": "Direct HTTPS streaming to Google Gemini AI Studio.",
            "installed": True,
        },
        {
            "registry_id": "anthropic_api",
            "display_name": "Anthropic Claude (BYOK)",
            "driver_kind": "byok_http",
            "provider_preset": "anthropic_api",
            "command": "",
            "args": [],
            "base_url": "https://api.anthropic.com",
            "default_model": "claude-sonnet-4-20250514",
            "auth_hint": "Requires Anthropic API key",
            "description": "Direct HTTPS streaming to Anthropic Messages API.",
            "installed": True,
        },
        {
            "registry_id": "openai_api",
            "display_name": "OpenAI (BYOK)",
            "driver_kind": "byok_http",
            "provider_preset": "openai_api",
            "command": "",
            "args": [],
            "base_url": "https://api.openai.com/v1",
            "default_model": "gpt-4.1-mini",
            "auth_hint": "Requires OpenAI API key",
            "description": "Direct HTTPS streaming to OpenAI Chat Completions API.",
            "installed": True,
        },
        {
            "registry_id": "openrouter_api",
            "display_name": "OpenRouter (BYOK)",
            "driver_kind": "byok_http",
            "provider_preset": "openai_compatible",
            "command": "",
            "args": [],
            "base_url": "https://openrouter.ai/api/v1",
            "default_model": "google/gemma-4-26b-a4b-it",
            "auth_hint": "Requires OpenRouter API key (or OPENROUTER_API_KEY)",
            "description": "OpenRouter unified OpenAI-compatible gateway for frontier and open models.",
            "installed": True,
        },
        {
            "registry_id": "ollama_local",
            "display_name": "Ollama Local (OpenAI-Compatible)",
            "driver_kind": "byok_http",
            "provider_preset": "openai_compatible",
            "command": "",
            "args": [],
            "base_url": "http://127.0.0.1:11434/v1",
            "default_model": "gemma4:26b",
            "auth_hint": "No API key required for local Ollama",
            "description": "Local Ollama OpenAI-compatible server for Gemma 4, Qwen, Llama, and Mistral.",
            "installed": True,
        },
    ]


def _is_gemini_cli_command(command: str, host_or_provider_id: str = "") -> bool:
    cmd = str(command or "").strip()
    if cmd:
        first_tok = cmd.split()[0].strip("\"'")
        stem = Path(first_tok).stem.lower()
        if stem == "gemini":
            return True
    return str(host_or_provider_id or "").strip().lower() == "gemini_cli"


def _migrate_legacy_gemini_args(
    acp_hosts: List[AcpHostConfig],
    provider_instances: List[ProviderInstanceConfig],
) -> bool:
    """
    Auto-migrate legacy Gemini CLI `["--experimental-acp"]` saved settings to
    `["--acp", "-e", "none"]` (Gemini CLI 0.71+ native ACP + skip slow extensions).
    Returns True if any entry was migrated.
    """
    changed = False
    for host in acp_hosts:
        if _is_gemini_cli_command(host.command, host.host_id) and host.args == ["--experimental-acp"]:
            host.args = ["--acp", "-e", "none"]
            if "--experimental-acp" in host.auth_hint:
                host.auth_hint = "Sign in with Gemini CLI (`gemini -e none`)"
            changed = True
    for inst in provider_instances:
        if (
            inst.driver_kind == "acp_stdio"
            and _is_gemini_cli_command(inst.command, inst.provider_id)
            and inst.args == ["--experimental-acp"]
        ):
            inst.args = ["--acp", "-e", "none"]
            if "--experimental-acp" in inst.auth_hint:
                inst.auth_hint = "Sign in with Gemini CLI (`gemini -e none`)"
            changed = True
    return changed


def _ensure_builtin_antigravity_host(
    acp_hosts: List[AcpHostConfig],
    provider_instances: List[ProviderInstanceConfig],
) -> bool:
    """
    Auto-migrate existing saved settings to include built-in `antigravity_cli`
    right ahead of `gemini_cli` if absent, preserving all existing user entries.
    """
    has_host = any(h.host_id == "antigravity_cli" for h in acp_hosts)
    has_inst = any(p.provider_id == "antigravity_cli" for p in provider_instances)
    if has_host and has_inst:
        return False

    builtin_host = next(h for h in default_acp_hosts() if h.host_id == "antigravity_cli")
    if not has_host:
        gem_idx = next((i for i, h in enumerate(acp_hosts) if h.host_id == "gemini_cli"), None)
        if gem_idx is not None:
            acp_hosts.insert(gem_idx, builtin_host)
        else:
            acp_hosts.append(builtin_host)
    if not has_inst:
        mirrored = ProviderInstanceConfig.from_acp_host_config(builtin_host)
        gem_inst_idx = next((i for i, p in enumerate(provider_instances) if p.provider_id == "gemini_cli"), None)
        if gem_inst_idx is not None:
            provider_instances.insert(gem_inst_idx, mirrored)
        else:
            provider_instances.append(mirrored)
    return True


_SLICE2_DAW_TOOL_IDS: Tuple[str, ...] = (
    "daw_transport_control",
    "daw_mixer_control",
    "daw_fx_control",
    "daw_midi_edit",
    "sandbox_exec",
    "author_score_plan",
    "verify_score_plan_and_midi",
    "regenerate_section",
)


def _ensure_builtin_daw_tools(tools: List[ToolSetting]) -> bool:
    """
    Auto-migrate existing saved settings to register the built-in Slice 2 DAW
    control tools and Slice 3.5 `sandbox_exec` tool in Setup -> Tools if absent,
    preserving all existing tool policies.
    """
    existing_ids = {t.tool_id for t in tools}
    missing_ids = [tid for tid in _SLICE2_DAW_TOOL_IDS if tid not in existing_ids]
    if not missing_ids:
        return False
    defaults_by_id = {t.tool_id: t for t in default_tools()}
    for tid in missing_ids:
        if tid in defaults_by_id:
            tools.append(defaults_by_id[tid])
    return True


def _sync_instances_and_acp_hosts(
    acp_hosts: List[AcpHostConfig],
    provider_instances: List[ProviderInstanceConfig],
) -> None:
    """Keep `acp_hosts` and `acp_stdio` entries in `provider_instances` synchronized."""
    _migrate_legacy_gemini_args(acp_hosts, provider_instances)
    _ensure_builtin_antigravity_host(acp_hosts, provider_instances)
    inst_by_id = {p.provider_id: idx for idx, p in enumerate(provider_instances)}
    for host in acp_hosts:
        mirrored = ProviderInstanceConfig.from_acp_host_config(host)
        if host.host_id in inst_by_id:
            provider_instances[inst_by_id[host.host_id]] = mirrored
        else:
            inst_by_id[host.host_id] = len(provider_instances)
            provider_instances.append(mirrored)

    host_by_id = {h.host_id: idx for idx, h in enumerate(acp_hosts)}
    for inst in provider_instances:
        if inst.driver_kind == "acp_stdio" and inst.provider_id not in host_by_id:
            host_by_id[inst.provider_id] = len(acp_hosts)
            acp_hosts.append(inst.to_acp_host_config())


@dataclass
class AgentUserSettings:
    """Complete persistent user settings document."""

    schema_version: int = AGENT_RUNTIME_SCHEMA_VERSION
    default_provider_id: str = "apollo_local"
    default_agency_mode: str = AgencyMode.ONE_CLICK.value
    attach_session_context_by_default: bool = True
    progressive_learning_enabled: bool = True
    skills: List[SkillSetting] = field(default_factory=default_skills)
    knowledgebases: List[KnowledgeBaseSetting] = field(default_factory=default_knowledgebases)
    tools: List[ToolSetting] = field(default_factory=default_tools)
    acp_hosts: List[AcpHostConfig] = field(default_factory=default_acp_hosts)
    provider_instances: List[ProviderInstanceConfig] = field(default_factory=default_provider_instances)
    telemetry: TelemetryPrivacyConfig = field(default_factory=TelemetryPrivacyConfig)
    model_storage: ModelStorageConfig = field(default_factory=ModelStorageConfig)
    rsi: RsiSettingsConfig = field(default_factory=RsiSettingsConfig)
    entitlement: EntitlementConfig = field(default_factory=EntitlementConfig)
    sponsor_feed: SponsorFeedConfig = field(default_factory=SponsorFeedConfig)

    def __post_init__(self) -> None:
        _sync_instances_and_acp_hosts(self.acp_hosts, self.provider_instances)
        _ensure_builtin_daw_tools(self.tools)

    @property
    def rsi_fast_local_best_of_n(self) -> int:
        return self.rsi.rsi_fast_local_best_of_n

    @rsi_fast_local_best_of_n.setter
    def rsi_fast_local_best_of_n(self, value: int) -> None:
        self.rsi.rsi_fast_local_best_of_n = max(1, min(4, int(value)))

    @property
    def rsi_fast_local_max_repairs(self) -> int:
        return self.rsi.rsi_fast_local_max_repairs

    @rsi_fast_local_max_repairs.setter
    def rsi_fast_local_max_repairs(self, value: int) -> None:
        self.rsi.rsi_fast_local_max_repairs = max(0, min(3, int(value)))

    @property
    def rsi_fast_frontier_max_repairs(self) -> int:
        return self.rsi.rsi_fast_frontier_max_repairs

    @rsi_fast_frontier_max_repairs.setter
    def rsi_fast_frontier_max_repairs(self, value: int) -> None:
        self.rsi.rsi_fast_frontier_max_repairs = max(0, min(2, int(value)))

    @property
    def rsi_fast_frontier_hard_gate_only(self) -> bool:
        return self.rsi.rsi_fast_frontier_hard_gate_only

    @rsi_fast_frontier_hard_gate_only.setter
    def rsi_fast_frontier_hard_gate_only(self, value: bool) -> None:
        self.rsi.rsi_fast_frontier_hard_gate_only = bool(value)

    @property
    def rsi_daily_usd_cap(self) -> float:
        return self.rsi.rsi_daily_usd_cap

    @rsi_daily_usd_cap.setter
    def rsi_daily_usd_cap(self, value: float) -> None:
        self.rsi.rsi_daily_usd_cap = round(max(0.0, min(1000.0, float(value))), 4)

    @property
    def rsi_daily_token_cap(self) -> int:
        return self.rsi.rsi_daily_token_cap

    @rsi_daily_token_cap.setter
    def rsi_daily_token_cap(self, value: int) -> None:
        self.rsi.rsi_daily_token_cap = max(0, min(100_000_000, int(value)))

    @property
    def rsi_medium_feedback_enabled(self) -> bool:
        return self.rsi.rsi_medium_feedback_enabled

    @rsi_medium_feedback_enabled.setter
    def rsi_medium_feedback_enabled(self, value: bool) -> None:
        self.rsi.rsi_medium_feedback_enabled = bool(value)

    @property
    def rsi_frontier_distill_opt_in(self) -> bool:
        return self.rsi.rsi_frontier_distill_opt_in

    @rsi_frontier_distill_opt_in.setter
    def rsi_frontier_distill_opt_in(self, value: bool) -> None:
        self.rsi.rsi_frontier_distill_opt_in = bool(value)

    @property
    def rsi_distill_provider_allowlist(self) -> Dict[str, bool]:
        return self.rsi.rsi_distill_provider_allowlist

    @rsi_distill_provider_allowlist.setter
    def rsi_distill_provider_allowlist(self, value: Dict[str, bool]) -> None:
        self.rsi.rsi_distill_provider_allowlist = {
            str(k).strip(): bool(v) for k, v in (value or {}).items() if str(k).strip()
        }

    def to_dict(self) -> Dict[str, Any]:
        return {
            "schema_version": self.schema_version,
            "default_provider_id": self.default_provider_id,
            "default_agency_mode": self.default_agency_mode,
            "attach_session_context_by_default": bool(self.attach_session_context_by_default),
            "progressive_learning_enabled": bool(self.progressive_learning_enabled),
            "skills": [s.to_dict() for s in self.skills],
            "knowledgebases": [kb.to_dict() for kb in self.knowledgebases],
            "tools": [t.to_dict() for t in self.tools],
            "acp_hosts": [h.to_dict() for h in self.acp_hosts],
            "provider_instances": [p.to_dict() for p in self.provider_instances],
            "telemetry": self.telemetry.to_dict(),
            "model_storage": self.model_storage.to_dict(),
            "rsi": self.rsi.to_dict(),
            "entitlement": self.entitlement.to_dict(),
            "sponsor_feed": self.sponsor_feed.to_dict(),
        }

    @classmethod
    def from_dict(cls, data: Optional[Dict[str, Any]]) -> "AgentUserSettings":
        if not isinstance(data, dict):
            return cls()
        skills_raw = data.get("skills")
        kbs_raw = data.get("knowledgebases")
        tools_raw = data.get("tools")
        hosts_raw = data.get("acp_hosts")
        instances_raw = data.get("provider_instances")

        acp_hosts = (
            [AcpHostConfig.from_dict(x) for x in hosts_raw if isinstance(x, dict) and (x.get("host_id") or x.get("provider_id"))]
            if isinstance(hosts_raw, list) and hosts_raw
            else default_acp_hosts()
        )
        if isinstance(instances_raw, list) and instances_raw:
            provider_instances = [
                ProviderInstanceConfig.from_dict(x)
                for x in instances_raw
                if isinstance(x, dict) and (x.get("provider_id") or x.get("host_id"))
            ]
        else:
            # Backward-compatible upgrade for pre-P1 agent_settings.json files
            provider_instances = [
                *default_byok_providers(),
                *[ProviderInstanceConfig.from_acp_host_config(h) for h in acp_hosts],
            ]

        rsi_merged: Dict[str, Any] = {}
        if isinstance(data.get("rsi"), dict):
            rsi_merged.update(data["rsi"])
        for fname in _RSI_FIELD_NAMES:
            if fname in data:
                rsi_merged[fname] = data[fname]

        return cls(
            schema_version=int(data.get("schema_version", AGENT_RUNTIME_SCHEMA_VERSION) or AGENT_RUNTIME_SCHEMA_VERSION),
            default_provider_id=str(data.get("default_provider_id", "apollo_local")).strip() or "apollo_local",
            default_agency_mode=AgencyMode.parse(data.get("default_agency_mode", AgencyMode.ONE_CLICK)).value,
            attach_session_context_by_default=bool(data.get("attach_session_context_by_default", True)),
            progressive_learning_enabled=bool(data.get("progressive_learning_enabled", True)),
            skills=[SkillSetting.from_dict(x) for x in skills_raw if isinstance(x, dict) and x.get("skill_id")]
            if isinstance(skills_raw, list) and skills_raw
            else default_skills(),
            knowledgebases=[KnowledgeBaseSetting.from_dict(x) for x in kbs_raw if isinstance(x, dict) and x.get("kb_id")]
            if isinstance(kbs_raw, list) and kbs_raw
            else default_knowledgebases(),
            tools=[ToolSetting.from_dict(x) for x in tools_raw if isinstance(x, dict) and x.get("tool_id")]
            if isinstance(tools_raw, list) and tools_raw
            else default_tools(),
            acp_hosts=acp_hosts,
            provider_instances=provider_instances,
            telemetry=TelemetryPrivacyConfig.from_dict(data.get("telemetry")),
            model_storage=ModelStorageConfig.from_dict(data.get("model_storage")),
            rsi=RsiSettingsConfig.from_dict(rsi_merged),
            entitlement=EntitlementConfig.from_dict(data.get("entitlement")),
            sponsor_feed=SponsorFeedConfig.from_dict(data.get("sponsor_feed")),
        )


class AgentSettingsStore:
    """Thread-safe JSON persistence for skills, knowledgebases, tools, providers, ACP hosts, and privacy settings."""

    def __init__(self, storage_path: Optional[Path] = None) -> None:
        self._lock = threading.RLock()
        self._path = Path(storage_path) if storage_path is not None else (resolve_agent_config_dir() / "agent_settings.json")
        self._settings = self._load()

    @property
    def storage_path(self) -> Path:
        return self._path

    def _load(self) -> AgentUserSettings:
        if self._path.exists():
            try:
                raw = json.loads(self._path.read_text(encoding="utf-8"))
                loaded = AgentUserSettings.from_dict(raw)
                # Persist legacy Gemini `--experimental-acp` -> `--acp -e none` & missing `antigravity_cli` migrations atomically
                if isinstance(raw, dict):
                    raw_hosts = raw.get("acp_hosts")
                    had_legacy_gemini = isinstance(raw_hosts, list) and any(
                        isinstance(h, dict)
                        and _is_gemini_cli_command(str(h.get("command", "")), str(h.get("host_id", "")))
                        and h.get("args") == ["--experimental-acp"]
                        for h in raw_hosts
                    )
                    missing_antigravity = isinstance(raw_hosts, list) and not any(
                        isinstance(h, dict) and str(h.get("host_id", "")).strip() == "antigravity_cli"
                        for h in raw_hosts
                    )
                    raw_tools = raw.get("tools")
                    existing_raw_tool_ids = (
                        {
                            str(t.get("tool_id", "")).strip()
                            for t in raw_tools
                            if isinstance(t, dict) and str(t.get("tool_id", "")).strip()
                        }
                        if isinstance(raw_tools, list)
                        else set()
                    )
                    missing_daw_tools = isinstance(raw_tools, list) and any(
                        tid not in existing_raw_tool_ids for tid in _SLICE2_DAW_TOOL_IDS
                    )
                    if had_legacy_gemini or missing_antigravity or missing_daw_tools:
                        self._settings = loaded
                        try:
                            self._save_locked()
                        except Exception:
                            pass
                return loaded
            except Exception:
                return AgentUserSettings()
        return AgentUserSettings()

    def _save_locked(self) -> None:
        self._path.parent.mkdir(parents=True, exist_ok=True)
        tmp = self._path.with_suffix(".json.tmp")
        tmp.write_text(json.dumps(self._settings.to_dict(), indent=2), encoding="utf-8")
        tmp.replace(self._path)

    def get(self) -> AgentUserSettings:
        with self._lock:
            return AgentUserSettings.from_dict(self._settings.to_dict())

    def to_dict(self) -> Dict[str, Any]:
        with self._lock:
            return self._settings.to_dict()

    def update(self, patch: Dict[str, Any]) -> AgentUserSettings:
        """Apply a partial or full settings update and persist atomically."""
        if not isinstance(patch, dict):
            return self.get()
        with self._lock:
            if "default_provider_id" in patch and str(patch["default_provider_id"]).strip():
                self._settings.default_provider_id = str(patch["default_provider_id"]).strip()
            if "default_agency_mode" in patch:
                self._settings.default_agency_mode = AgencyMode.parse(patch["default_agency_mode"]).value
            if "attach_session_context_by_default" in patch:
                self._settings.attach_session_context_by_default = bool(patch["attach_session_context_by_default"])
            if "progressive_learning_enabled" in patch:
                self._settings.progressive_learning_enabled = bool(patch["progressive_learning_enabled"])

            if isinstance(patch.get("skills"), list):
                self._merge_list(
                    self._settings.skills,
                    [SkillSetting.from_dict(x) for x in patch["skills"] if isinstance(x, dict) and x.get("skill_id")],
                    key_attr="skill_id",
                )
            if isinstance(patch.get("knowledgebases"), list):
                self._merge_list(
                    self._settings.knowledgebases,
                    [KnowledgeBaseSetting.from_dict(x) for x in patch["knowledgebases"] if isinstance(x, dict) and x.get("kb_id")],
                    key_attr="kb_id",
                )
            if isinstance(patch.get("tools"), list):
                self._merge_list(
                    self._settings.tools,
                    [ToolSetting.from_dict(x) for x in patch["tools"] if isinstance(x, dict) and x.get("tool_id")],
                    key_attr="tool_id",
                )
            if isinstance(patch.get("acp_hosts"), list):
                incoming_hosts = [
                    AcpHostConfig.from_dict(x)
                    for x in patch["acp_hosts"]
                    if isinstance(x, dict) and (x.get("host_id") or x.get("provider_id"))
                ]
                self._merge_list(self._settings.acp_hosts, incoming_hosts, key_attr="host_id")
                self._merge_list(
                    self._settings.provider_instances,
                    [ProviderInstanceConfig.from_acp_host_config(h) for h in incoming_hosts],
                    key_attr="provider_id",
                )
            if isinstance(patch.get("provider_instances"), list):
                incoming_insts = [
                    ProviderInstanceConfig.from_dict(x)
                    for x in patch["provider_instances"]
                    if isinstance(x, dict) and (x.get("provider_id") or x.get("host_id"))
                ]
                self._merge_list(self._settings.provider_instances, incoming_insts, key_attr="provider_id")
                acp_from_insts = [p.to_acp_host_config() for p in incoming_insts if p.driver_kind == "acp_stdio"]
                if acp_from_insts:
                    self._merge_list(self._settings.acp_hosts, acp_from_insts, key_attr="host_id")
            if isinstance(patch.get("telemetry"), dict):
                current_t = self._settings.telemetry.to_dict()
                current_t.update(patch["telemetry"])
                self._settings.telemetry = TelemetryPrivacyConfig.from_dict(current_t)

            if isinstance(patch.get("model_storage"), dict):
                current_ms = self._settings.model_storage.to_dict()
                current_ms.update(strip_secret_fields(dict(patch["model_storage"])))
                self._settings.model_storage = ModelStorageConfig.from_dict(current_ms)
            if isinstance(patch.get("update_model_storage"), dict):
                current_ms = self._settings.model_storage.to_dict()
                current_ms.update(strip_secret_fields(dict(patch["update_model_storage"])))
                self._settings.model_storage = ModelStorageConfig.from_dict(current_ms)

            # Slice 5A RSI settings updates (nested `rsi` dict or top-level `rsi_*` keys)
            rsi_patch_present = isinstance(patch.get("rsi"), dict) or any(
                fname in patch for fname in _RSI_FIELD_NAMES
            )
            if rsi_patch_present:
                current_rsi = self._settings.rsi.to_dict()
                if isinstance(patch.get("rsi"), dict):
                    current_rsi.update(strip_secret_fields(dict(patch["rsi"])))
                for fname in _RSI_FIELD_NAMES:
                    if fname in patch:
                        current_rsi[fname] = patch[fname]
                self._settings.rsi = RsiSettingsConfig.from_dict(current_rsi)

            # Slice 22.1 Entitlement & Sponsor Feed settings updates
            for ent_key in ("entitlement", "update_entitlement"):
                if isinstance(patch.get(ent_key), dict):
                    incoming_ent = strip_secret_fields(dict(patch[ent_key]))
                    prev_tier = self._settings.entitlement.plan_tier
                    current_ent = self._settings.entitlement.to_dict()
                    current_ent.update(incoming_ent)
                    next_tier = str(current_ent.get("plan_tier", prev_tier) or "free").strip().lower()
                    if next_tier == "free" and prev_tier != "free" and "sponsors_enabled" not in incoming_ent:
                        current_ent["sponsors_enabled"] = True
                    self._settings.entitlement = EntitlementConfig.from_dict(current_ent)

            for sf_key in ("sponsor_feed", "update_sponsor_feed"):
                if isinstance(patch.get(sf_key), dict):
                    incoming_sf = strip_secret_fields(dict(patch[sf_key]))
                    current_sf = self._settings.sponsor_feed.to_dict()
                    if "feed_url" in incoming_sf:
                        raw_url = str(incoming_sf["feed_url"] or "").strip()
                        if raw_url == "" or is_safe_https_url(raw_url):
                            current_sf["feed_url"] = raw_url
                        incoming_sf = {k: v for k, v in incoming_sf.items() if k != "feed_url"}
                    current_sf.update(incoming_sf)
                    self._settings.sponsor_feed = SponsorFeedConfig.from_dict(current_sf)

            # Support convenient targeted mutations
            if isinstance(patch.get("toggle_skill"), dict):
                sid = str(patch["toggle_skill"].get("skill_id", "")).strip()
                for s in self._settings.skills:
                    if s.skill_id == sid:
                        s.enabled = bool(patch["toggle_skill"].get("enabled", s.enabled))
            if isinstance(patch.get("toggle_kb"), dict):
                kid = str(patch["toggle_kb"].get("kb_id", "")).strip()
                for kb in self._settings.knowledgebases:
                    if kb.kb_id == kid:
                        kb.enabled = bool(patch["toggle_kb"].get("enabled", kb.enabled))
            if isinstance(patch.get("update_tool"), dict):
                tid = str(patch["update_tool"].get("tool_id", "")).strip()
                for t in self._settings.tools:
                    if t.tool_id == tid:
                        if "enabled" in patch["update_tool"]:
                            t.enabled = bool(patch["update_tool"]["enabled"])
                        if "permission_policy" in patch["update_tool"]:
                            pol = str(patch["update_tool"]["permission_policy"]).strip().lower()
                            if pol in ("allow", "ask", "deny"):
                                t.permission_policy = pol
            if isinstance(patch.get("upsert_skill"), dict) and patch["upsert_skill"].get("skill_id"):
                incoming = patch["upsert_skill"]
                sid = str(incoming.get("skill_id", "")).strip()
                existing_s = next((s for s in self._settings.skills if s.skill_id == sid), None)
                if existing_s is not None:
                    merged_s = existing_s.to_dict()
                    merged_s.update(incoming)
                    self._merge_list(self._settings.skills, [SkillSetting.from_dict(merged_s)], "skill_id")
                else:
                    self._merge_list(self._settings.skills, [SkillSetting.from_dict(incoming)], "skill_id")
            if isinstance(patch.get("remove_skill"), str):
                rem_s = patch["remove_skill"].strip()
                self._settings.skills = [s for s in self._settings.skills if not (s.skill_id == rem_s and not s.builtin)]
            if isinstance(patch.get("upsert_kb"), dict) and patch["upsert_kb"].get("kb_id"):
                incoming = patch["upsert_kb"]
                kid = str(incoming.get("kb_id", "")).strip()
                existing_kb = next((kb for kb in self._settings.knowledgebases if kb.kb_id == kid), None)
                if existing_kb is not None:
                    merged_kb = existing_kb.to_dict()
                    merged_kb.update(incoming)
                    self._merge_list(self._settings.knowledgebases, [KnowledgeBaseSetting.from_dict(merged_kb)], "kb_id")
                else:
                    self._merge_list(self._settings.knowledgebases, [KnowledgeBaseSetting.from_dict(incoming)], "kb_id")
            if isinstance(patch.get("remove_kb"), str):
                rem_kb = patch["remove_kb"].strip()
                self._settings.knowledgebases = [kb for kb in self._settings.knowledgebases if not (kb.kb_id == rem_kb and not kb.builtin)]

            # Legacy ACP host targeted mutations (synced to provider_instances)
            if isinstance(patch.get("toggle_acp_host"), dict):
                hid = str(patch["toggle_acp_host"].get("host_id", "")).strip()
                for h in self._settings.acp_hosts:
                    if h.host_id == hid:
                        h.enabled = bool(patch["toggle_acp_host"].get("enabled", h.enabled))
                        for p in self._settings.provider_instances:
                            if p.provider_id == hid:
                                p.enabled = h.enabled
            if isinstance(patch.get("upsert_acp_host"), dict) and patch["upsert_acp_host"].get("host_id"):
                incoming = strip_secret_fields(dict(patch["upsert_acp_host"]))
                hid = str(incoming.get("host_id", "")).strip()
                existing = next((h for h in self._settings.acp_hosts if h.host_id == hid), None)
                if existing is not None:
                    merged = existing.to_dict()
                    merged.update(incoming)
                    host_obj = AcpHostConfig.from_dict(merged)
                else:
                    host_obj = AcpHostConfig.from_dict(incoming)
                self._merge_list(self._settings.acp_hosts, [host_obj], "host_id")
                self._merge_list(
                    self._settings.provider_instances,
                    [ProviderInstanceConfig.from_acp_host_config(host_obj)],
                    "provider_id",
                )
            if isinstance(patch.get("remove_acp_host"), str):
                rem = patch["remove_acp_host"].strip()
                removed_any = any(h.host_id == rem and h.custom for h in self._settings.acp_hosts)
                self._settings.acp_hosts = [h for h in self._settings.acp_hosts if not (h.host_id == rem and h.custom)]
                if removed_any:
                    self._settings.provider_instances = [
                        p for p in self._settings.provider_instances
                        if not (p.provider_id == rem and p.custom)
                    ]

            # P1 Driver -> Instance targeted mutations (BYOK HTTP + multi-account ACP)
            if isinstance(patch.get("toggle_provider_instance"), dict):
                pid = str(patch["toggle_provider_instance"].get("provider_id", "")).strip()
                for p in self._settings.provider_instances:
                    if p.provider_id == pid:
                        p.enabled = bool(patch["toggle_provider_instance"].get("enabled", p.enabled))
                        if p.driver_kind == "acp_stdio":
                            for h in self._settings.acp_hosts:
                                if h.host_id == pid:
                                    h.enabled = p.enabled
            if isinstance(patch.get("upsert_provider_instance"), dict):
                raw_inst = strip_secret_fields(dict(patch["upsert_provider_instance"]))
                pid = str(raw_inst.get("provider_id") or raw_inst.get("host_id") or "").strip()
                if pid:
                    raw_inst["provider_id"] = pid
                    existing_p = next((p for p in self._settings.provider_instances if p.provider_id == pid), None)
                    if existing_p is not None:
                        merged_p = existing_p.to_dict()
                        merged_p.update(raw_inst)
                        inst_obj = ProviderInstanceConfig.from_dict(merged_p)
                    else:
                        if "custom" not in raw_inst:
                            raw_inst["custom"] = True
                        inst_obj = ProviderInstanceConfig.from_dict(raw_inst)
                    self._merge_list(self._settings.provider_instances, [inst_obj], "provider_id")
                    if inst_obj.driver_kind == "acp_stdio":
                        self._merge_list(self._settings.acp_hosts, [inst_obj.to_acp_host_config()], "host_id")
            if "remove_provider_instance" in patch:
                raw_rem = patch["remove_provider_instance"]
                rem_pid = (
                    str(raw_rem.get("provider_id", "")).strip()
                    if isinstance(raw_rem, dict)
                    else str(raw_rem or "").strip()
                )
                if rem_pid:
                    self._settings.provider_instances = [
                        p for p in self._settings.provider_instances
                        if not (p.provider_id == rem_pid and p.custom)
                    ]
                    self._settings.acp_hosts = [
                        h for h in self._settings.acp_hosts
                        if not (h.host_id == rem_pid and h.custom)
                    ]

            _sync_instances_and_acp_hosts(self._settings.acp_hosts, self._settings.provider_instances)
            self._save_locked()
            return AgentUserSettings.from_dict(self._settings.to_dict())

    def reset_defaults(self) -> AgentUserSettings:
        with self._lock:
            self._settings = AgentUserSettings()
            self._save_locked()
            return self.get()

    def get_entitlement(self) -> EntitlementConfig:
        with self._lock:
            return EntitlementConfig.from_dict(self._settings.entitlement.to_dict())

    def set_plan_tier(self, plan_tier: str) -> EntitlementConfig:
        updated = self.update({"entitlement": {"plan_tier": str(plan_tier or "free").strip().lower()}})
        return updated.entitlement

    def update_entitlement(self, patch: Dict[str, Any]) -> EntitlementConfig:
        updated = self.update({"entitlement": dict(patch or {})})
        return updated.entitlement

    def get_sponsor_feed(self) -> SponsorFeedConfig:
        with self._lock:
            return SponsorFeedConfig.from_dict(self._settings.sponsor_feed.to_dict())

    def set_sponsor_feed_url(self, feed_url: str) -> SponsorFeedConfig:
        updated = self.update({"sponsor_feed": {"feed_url": str(feed_url or "").strip()}})
        return updated.sponsor_feed

    def update_sponsor_feed(self, patch: Dict[str, Any]) -> SponsorFeedConfig:
        updated = self.update({"sponsor_feed": dict(patch or {})})
        return updated.sponsor_feed

    def is_tool_allowed(self, tool_id: str, agency_mode: AgencyMode, tool_kind: str = "") -> str:
        """
        Evaluate effective permission for a tool under current settings + agency mode.
        Returns one of: "allow" | "ask" | "deny".
        """
        norm_kind = (tool_kind or "").strip().lower()
        with self._lock:
            tool = next((t for t in self._settings.tools if t.tool_id == tool_id), None)
            if tool is None:
                if agency_mode == AgencyMode.AUTO:
                    return "allow"
                if agency_mode == AgencyMode.ONE_CLICK and norm_kind in ("read", "search", "analyze"):
                    return "allow"
                return "ask"
            if not tool.enabled or tool.permission_policy == "deny":
                return "deny"
            if agency_mode == AgencyMode.ASK:
                return "ask"
            if agency_mode == AgencyMode.AUTO:
                return "allow" if tool.permission_policy in ("allow", "ask") else "deny"
            return tool.permission_policy

    def resolve_active_context_bundle(
        self,
        enabled_skill_ids: Optional[List[str]] = None,
        enabled_kb_ids: Optional[List[str]] = None,
        enabled_tool_ids: Optional[List[str]] = None,
    ) -> Dict[str, Any]:
        """Return active skills, KBs, and tools for prompt assembly & tool gating."""
        with self._lock:
            skill_filter = set(enabled_skill_ids) if enabled_skill_ids is not None else None
            kb_filter = set(enabled_kb_ids) if enabled_kb_ids is not None else None
            tool_filter = set(enabled_tool_ids) if enabled_tool_ids is not None else None

            active_skills = [
                s for s in self._settings.skills
                if s.enabled and (skill_filter is None or s.skill_id in skill_filter)
            ]
            active_kbs = [
                kb for kb in self._settings.knowledgebases
                if kb.enabled and (kb_filter is None or kb.kb_id in kb_filter)
            ]
            active_tools = [
                t for t in self._settings.tools
                if t.enabled and t.permission_policy != "deny"
                and (tool_filter is None or t.tool_id in tool_filter)
            ]

            instructions = [
                f"- {s.name}: {s.prompt_instructions}"
                for s in active_skills
                if s.prompt_instructions
            ]
            kb_notes: List[str] = []
            for kb in active_kbs:
                note = f"- {kb.name} ({kb.kind})"
                if kb.kind == "markdown_file" and kb.path_or_uri:
                    p = Path(kb.path_or_uri)
                    if p.exists() and p.is_file():
                        try:
                            snippet = p.read_text(encoding="utf-8", errors="ignore")[:500].strip()
                            if snippet:
                                note += f": {snippet}"
                        except Exception:
                            pass
                elif kb.kind == "local_folder" and kb.path_or_uri:
                    d = Path(kb.path_or_uri)
                    if d.exists() and d.is_dir():
                        try:
                            doc_files = sorted(
                                [f for f in d.iterdir() if f.is_file() and f.suffix.lower() in (".md", ".txt")],
                                key=lambda f: f.name.lower(),
                            )[:3]
                            parts: List[str] = []
                            remaining = 800
                            for f in doc_files:
                                if remaining <= 0:
                                    break
                                raw_txt = f.read_text(encoding="utf-8", errors="ignore")[:remaining].strip()
                                if raw_txt:
                                    parts.append(f"[{f.name}] {raw_txt}")
                                    remaining -= len(raw_txt)
                            if parts:
                                note += ": " + " | ".join(parts)
                        except Exception:
                            pass
                kb_notes.append(note)

            return {
                "skills": [s.to_dict() for s in active_skills],
                "knowledgebases": [kb.to_dict() for kb in active_kbs],
                "tools": [t.to_dict() for t in active_tools],
                "skill_prompt_block": ("\n".join(instructions)) if instructions else "",
                "kb_prompt_block": ("\n".join(kb_notes)) if kb_notes else "",
            }

    @staticmethod
    def _merge_list(existing: List[Any], incoming: List[Any], key_attr: str) -> None:
        index = {getattr(item, key_attr): i for i, item in enumerate(existing)}
        for item in incoming:
            k = getattr(item, key_attr)
            if not k:
                continue
            if k in index:
                existing[index[k]] = item
            else:
                index[k] = len(existing)
                existing.append(item)
