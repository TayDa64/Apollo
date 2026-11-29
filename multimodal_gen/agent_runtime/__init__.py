"""
Apollo Modular Producer Agent Runtime (`multimodal_gen.agent_runtime`).

Slice 1 + P1 Providers, Secrets & ACP Auth Foundation:
- `contracts`: Versioned dataclasses for turns, streaming chunks, tool pills, action cards, usage
- `secrets`: Zero-dep OS Credential Manager (Win32 CredMan) + injectable in-memory store
- `byok_http`: Pure-Python stdlib HTTPS streaming adapters (Gemini, Anthropic, OpenAI, OpenAI-compatible)
- `settings`: Persistent user settings for Skills, Knowledgebases, Tools, Provider Instances & Privacy
- `memory`: Multi-thread history, `.mmg` snapshots, persistent memory & progressive learning
- `usage`: Privacy-first per-provider token usage breakdown & opt-in anonymized telemetry export
- `acp_client`: Universal ACP (Agent Client Protocol) stdio JSON-RPC 2.0 client (v2->v1, probe, auth, login)
- `modules`: Modular extension registry for Slices 2-4 and future plugins
"""

from .contracts import (
    AGENT_RUNTIME_SCHEMA_VERSION,
    AgencyMode,
    AgentActionCard,
    AgentModuleManifest,
    AgentProviderAdapter,
    AgentTurnRequest,
    AgentTurnResponse,
    ProviderInfo,
    SessionContextSnapshot,
    StreamCallback,
    StreamChunkEvent,
    TokenUsageRecord,
    ToolActivityEvent,
    chunk_text_for_stream,
    normalize_auth_method,
)
from .secrets import (
    InMemorySecretStore,
    SecretStore,
    WindowsCredentialStore,
    create_default_secret_store,
    credential_target_name,
    redact_secrets,
    strip_secret_fields,
)
from .settings import (
    AcpHostConfig,
    AgentSettingsStore,
    AgentUserSettings,
    KnowledgeBaseSetting,
    ProviderInstanceConfig,
    SkillSetting,
    TelemetryPrivacyConfig,
    ToolSetting,
    default_byok_providers,
    default_provider_instances,
    default_provider_registry_entries,
    resolve_agent_config_dir,
)
from .byok_http import ByokHttpAdapter
from .memory import AgentMemoryStore, MemoryItem, ThreadRecord, ThreadTurn
from .usage import AgentUsageTracker, HostUsageAggregate, estimate_token_count
from .acp_client import (
    AcpStdioSession,
    AcpTurnOutcome,
    clear_active_login_processes,
    default_terminal_auth_method,
    default_terminal_login_command,
    is_login_terminal_active,
    launch_terminal_login,
    normalize_acp_auth_methods,
    resolve_acp_command,
)
from .modules import AgentModuleRegistry
from .daw_tools import (
    DAW_TOOL_SPECS,
    DESTRUCTIVE_DAW_TOOLS,
    MAX_DAW_ACTIONS_PER_TURN,
    DawToolSpec,
    build_daw_action_card,
    build_daw_tools_prompt_instructions,
    extract_and_strip_daw_actions,
    format_daw_state_for_prompt,
    infer_offline_daw_actions,
    is_song_generation_request,
    validate_daw_actions,
)

__all__ = [
    "AGENT_RUNTIME_SCHEMA_VERSION",
    "AgencyMode",
    "AgentActionCard",
    "AgentModuleManifest",
    "AgentProviderAdapter",
    "AgentTurnRequest",
    "AgentTurnResponse",
    "ProviderInfo",
    "SessionContextSnapshot",
    "StreamCallback",
    "StreamChunkEvent",
    "TokenUsageRecord",
    "ToolActivityEvent",
    "chunk_text_for_stream",
    "normalize_auth_method",
    "SecretStore",
    "InMemorySecretStore",
    "WindowsCredentialStore",
    "create_default_secret_store",
    "credential_target_name",
    "redact_secrets",
    "strip_secret_fields",
    "AcpHostConfig",
    "AgentSettingsStore",
    "AgentUserSettings",
    "KnowledgeBaseSetting",
    "ProviderInstanceConfig",
    "SkillSetting",
    "TelemetryPrivacyConfig",
    "ToolSetting",
    "default_byok_providers",
    "default_provider_instances",
    "default_provider_registry_entries",
    "resolve_agent_config_dir",
    "ByokHttpAdapter",
    "AgentMemoryStore",
    "MemoryItem",
    "ThreadRecord",
    "ThreadTurn",
    "AgentUsageTracker",
    "HostUsageAggregate",
    "estimate_token_count",
    "AcpStdioSession",
    "AcpTurnOutcome",
    "clear_active_login_processes",
    "default_terminal_auth_method",
    "default_terminal_login_command",
    "is_login_terminal_active",
    "launch_terminal_login",
    "normalize_acp_auth_methods",
    "resolve_acp_command",
    "AgentModuleRegistry",
    "DAW_TOOL_SPECS",
    "DESTRUCTIVE_DAW_TOOLS",
    "MAX_DAW_ACTIONS_PER_TURN",
    "DawToolSpec",
    "build_daw_action_card",
    "build_daw_tools_prompt_instructions",
    "extract_and_strip_daw_actions",
    "format_daw_state_for_prompt",
    "infer_offline_daw_actions",
    "is_song_generation_request",
    "validate_daw_actions",
]
