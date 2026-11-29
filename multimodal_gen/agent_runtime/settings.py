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
import threading
from typing import Any, Dict, List, Optional

from .contracts import AGENT_RUNTIME_SCHEMA_VERSION, AgencyMode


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


@dataclass
class AcpHostConfig:
    """Configuration for a universal ACP stdio CLI host."""

    host_id: str
    display_name: str
    command: str
    args: List[str] = field(default_factory=list)
    fallback_commands: List[str] = field(default_factory=list)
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
            "auth_hint": self.auth_hint,
            "enabled": bool(self.enabled),
            "custom": bool(self.custom),
            "timeout_seconds": float(self.timeout_seconds),
            "init_timeout_seconds": float(self.init_timeout_seconds),
        }

    @classmethod
    def from_dict(cls, data: Dict[str, Any]) -> "AcpHostConfig":
        return cls(
            host_id=str(data.get("host_id", "")).strip(),
            display_name=str(data.get("display_name", "")).strip(),
            command=str(data.get("command", "")).strip(),
            args=[str(a) for a in (data.get("args") or []) if str(a).strip()],
            fallback_commands=[str(c).strip() for c in (data.get("fallback_commands") or []) if str(c).strip()],
            auth_hint=str(data.get("auth_hint", "")).strip(),
            enabled=bool(data.get("enabled", True)),
            custom=bool(data.get("custom", False)),
            timeout_seconds=max(5.0, float(data.get("timeout_seconds", 90.0) or 90.0)),
            init_timeout_seconds=max(5.0, float(data.get("init_timeout_seconds", 45.0) or 45.0)),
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
            host_id="gemini_cli",
            display_name="Gemini CLI (ACP)",
            command="gemini",
            args=["--experimental-acp"],
            fallback_commands=[],
            auth_hint="Sign in with Gemini CLI (`gemini --experimental-acp`)",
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
    telemetry: TelemetryPrivacyConfig = field(default_factory=TelemetryPrivacyConfig)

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
            "telemetry": self.telemetry.to_dict(),
        }

    @classmethod
    def from_dict(cls, data: Optional[Dict[str, Any]]) -> "AgentUserSettings":
        if not isinstance(data, dict):
            return cls()
        skills_raw = data.get("skills")
        kbs_raw = data.get("knowledgebases")
        tools_raw = data.get("tools")
        hosts_raw = data.get("acp_hosts")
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
            acp_hosts=[AcpHostConfig.from_dict(x) for x in hosts_raw if isinstance(x, dict) and x.get("host_id")]
            if isinstance(hosts_raw, list) and hosts_raw
            else default_acp_hosts(),
            telemetry=TelemetryPrivacyConfig.from_dict(data.get("telemetry")),
        )


class AgentSettingsStore:
    """Thread-safe JSON persistence for skills, knowledgebases, tools, ACP hosts, and privacy settings."""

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
                return AgentUserSettings.from_dict(raw)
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
                self._merge_list(
                    self._settings.acp_hosts,
                    [AcpHostConfig.from_dict(x) for x in patch["acp_hosts"] if isinstance(x, dict) and x.get("host_id")],
                    key_attr="host_id",
                )
            if isinstance(patch.get("telemetry"), dict):
                current_t = self._settings.telemetry.to_dict()
                current_t.update(patch["telemetry"])
                self._settings.telemetry = TelemetryPrivacyConfig.from_dict(current_t)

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
            if isinstance(patch.get("toggle_acp_host"), dict):
                hid = str(patch["toggle_acp_host"].get("host_id", "")).strip()
                for h in self._settings.acp_hosts:
                    if h.host_id == hid:
                        h.enabled = bool(patch["toggle_acp_host"].get("enabled", h.enabled))
            if isinstance(patch.get("upsert_acp_host"), dict) and patch["upsert_acp_host"].get("host_id"):
                incoming = patch["upsert_acp_host"]
                hid = str(incoming.get("host_id", "")).strip()
                existing = next((h for h in self._settings.acp_hosts if h.host_id == hid), None)
                if existing is not None:
                    merged = existing.to_dict()
                    merged.update(incoming)
                    self._merge_list(self._settings.acp_hosts, [AcpHostConfig.from_dict(merged)], "host_id")
                else:
                    self._merge_list(self._settings.acp_hosts, [AcpHostConfig.from_dict(incoming)], "host_id")
            if isinstance(patch.get("remove_acp_host"), str):
                rem = patch["remove_acp_host"].strip()
                self._settings.acp_hosts = [h for h in self._settings.acp_hosts if not (h.host_id == rem and h.custom)]

            self._save_locked()
            return AgentUserSettings.from_dict(self._settings.to_dict())

    def reset_defaults(self) -> AgentUserSettings:
        with self._lock:
            self._settings = AgentUserSettings()
            self._save_locked()
            return self.get()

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
