"""
Apollo Modular Producer Agent Runtime (`multimodal_gen.agent_runtime`).

Slice 1 Foundation:
- `contracts`: Versioned dataclasses for turns, streaming chunks, tool pills, action cards, usage
- `settings`: Persistent user settings for Skills, Knowledgebases, Tools, ACP Hosts & Telemetry Opt-Ins
- `memory`: Multi-thread history, `.mmg` snapshots, persistent memory & progressive learning
- `usage`: Privacy-first per-ACP-host token usage breakdown & opt-in anonymized telemetry export
- `acp_client`: Universal ACP (Agent Client Protocol) stdio JSON-RPC 2.0 client
- `modules`: Modular extension registry for Slices 2-4 and future plugins
"""

from .contracts import (
    AGENT_RUNTIME_SCHEMA_VERSION,
    AgencyMode,
    AgentActionCard,
    AgentModuleManifest,
    AgentTurnRequest,
    AgentTurnResponse,
    ProviderInfo,
    SessionContextSnapshot,
    StreamCallback,
    StreamChunkEvent,
    TokenUsageRecord,
    ToolActivityEvent,
)
from .settings import (
    AcpHostConfig,
    AgentSettingsStore,
    AgentUserSettings,
    KnowledgeBaseSetting,
    SkillSetting,
    TelemetryPrivacyConfig,
    ToolSetting,
    resolve_agent_config_dir,
)
from .memory import AgentMemoryStore, MemoryItem, ThreadRecord, ThreadTurn
from .usage import AgentUsageTracker, HostUsageAggregate, estimate_token_count
from .acp_client import AcpStdioSession, AcpTurnOutcome, resolve_acp_command
from .modules import AgentModuleRegistry

__all__ = [
    "AGENT_RUNTIME_SCHEMA_VERSION",
    "AgencyMode",
    "AgentActionCard",
    "AgentModuleManifest",
    "AgentTurnRequest",
    "AgentTurnResponse",
    "ProviderInfo",
    "SessionContextSnapshot",
    "StreamCallback",
    "StreamChunkEvent",
    "TokenUsageRecord",
    "ToolActivityEvent",
    "AcpHostConfig",
    "AgentSettingsStore",
    "AgentUserSettings",
    "KnowledgeBaseSetting",
    "SkillSetting",
    "TelemetryPrivacyConfig",
    "ToolSetting",
    "resolve_agent_config_dir",
    "AgentMemoryStore",
    "MemoryItem",
    "ThreadRecord",
    "ThreadTurn",
    "AgentUsageTracker",
    "HostUsageAggregate",
    "estimate_token_count",
    "AcpStdioSession",
    "AcpTurnOutcome",
    "resolve_acp_command",
    "AgentModuleRegistry",
]
