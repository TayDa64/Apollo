"""
Modular Extension Registry for Apollo Producer Agent (Future-Proof Consideration #4).

Provides clean registration & discovery boundaries so Slices 2-4 and future
extensions (DAW Tool Executors, Embedded WebView2 Browser Tab, Guided
Walkthroughs, Custom Skills/KB/MCP plugins) plug into Apollo without editing
core orchestration monoliths.
"""

from __future__ import annotations

import threading
from typing import Any, Dict, List, Optional

from .contracts import AGENT_RUNTIME_SCHEMA_VERSION, AgentModuleManifest


class AgentModuleRegistry:
    """Thread-safe registry of modular Apollo Agent capabilities & future extension slots."""

    def __init__(self) -> None:
        self._lock = threading.RLock()
        self._modules: Dict[str, AgentModuleManifest] = {}
        self._register_core_manifests()

    def _register_core_manifests(self) -> None:
        core_manifests = [
            AgentModuleManifest(
                module_id="rail_tab.chat",
                display_name="Producer Chat Rail",
                version="1.0.0",
                kind="rail_tab",
                enabled=True,
                capabilities=["streaming", "tool_pills", "action_cards", "mmg_threads"],
                description="Native JUCE conversational Producer Agent thread with live token streaming.",
                slice_target="slice_1",
            ),
            AgentModuleManifest(
                module_id="rail_tab.builder",
                display_name="Studio Prompt Builder",
                version="1.0.0",
                kind="rail_tab",
                enabled=True,
                capabilities=["structured_prompt", "quick_tags", "negative_prompt"],
                description="Structured prompt form with quick-tag studio chips.",
                slice_target="slice_1",
            ),
            AgentModuleManifest(
                module_id="transport.acp_stdio",
                display_name="Universal ACP Stdio Client",
                version="1.0.0",
                kind="provider",
                enabled=True,
                capabilities=["jsonrpc_2_0", "streaming", "tool_permissions", "usage_metrics"],
                description="Spawns any user-installed ACP-capable CLI agent using existing subscription logins.",
                slice_target="slice_1",
            ),
            AgentModuleManifest(
                module_id="storage.memory_progressive",
                display_name="Threads & Progressive Learning Memory",
                version="1.0.0",
                kind="knowledgebase",
                enabled=True,
                capabilities=["multi_thread", "mmg_sync", "ema_learning", "explicit_forget"],
                description="Persistent history threads and inspectable progressive learning store.",
                slice_target="slice_1",
            ),
            AgentModuleManifest(
                module_id="telemetry.per_host_usage",
                display_name="Per-ACP-Host Token Usage & Opt-In Privacy",
                version="1.0.0",
                kind="tool",
                enabled=True,
                capabilities=["per_host_breakdown", "zero_pii", "opt_in_export"],
                description="Strictly numeric per-ACP-host token accounting with opt-in external telemetry guard.",
                slice_target="slice_1",
            ),
            AgentModuleManifest(
                module_id="daw.tools_slice2",
                display_name="DAW Direct Tool Executor",
                version="1.0.0",
                kind="tool",
                enabled=True,
                capabilities=[
                    "transport_control",
                    "mixer_control",
                    "fx_control",
                    "midi_edits",
                    "undoable_transactions",
                ],
                description="Direct undoable DAW tool execution for transport, mixer, FX, and safe MIDI edits.",
                slice_target="slice_2",
            ),
            AgentModuleManifest(
                module_id="rail_tab.browser_webview2",
                display_name="Internal Browser Tab (Lazy Edge WebView2)",
                version="1.0.0",
                kind="rail_tab",
                enabled=True,
                capabilities=[
                    "lazy_webview2",
                    "pop_out_dock",
                    "active_url_context",
                    "local_docs_origin",
                    "daw_bridges",
                ],
                description="Lazy Edge WebView2 Studio Browser with local offline Docs origin, pop-out dock, and DAW bridges.",
                slice_target="slice_3",
            ),
            AgentModuleManifest(
                module_id="sandbox.unkernel_wasm",
                display_name="Wasm Linux Sandbox Host (unkernel)",
                version="1.0.0",
                kind="sandbox",
                enabled=True,
                capabilities=[
                    "coop_coep_origin",
                    "shared_array_buffer",
                    "wasm_linux_ready",
                    "postmessage_bridge",
                    "range_206_server",
                    "offline_sandbox_exec",
                    "midi_wav_handoff",
                ],
                description="Live isolated COOP/COEP unkernel Wasm Linux sandbox with HTTP Range 206 server, 1-click Alpine installer, offline sandbox_exec, and MIDI/WAV handoff bridges.",
                slice_target="slice_3_5",
            ),
            AgentModuleManifest(
                module_id="walkthrough.guided_slice4",
                display_name="Guided Walkthrough Engine",
                version="0.1.0",
                kind="walkthrough",
                enabled=False,
                capabilities=["interactive_steps", "spotlight_coach", "project_templates"],
                description="Reserved modular boundary for Slice 4 interactive guided walkthroughs.",
                slice_target="slice_4",
            ),
        ]
        for m in core_manifests:
            self._modules[m.module_id] = m

    def register(self, manifest: AgentModuleManifest) -> None:
        with self._lock:
            self._modules[manifest.module_id] = manifest

    def unregister(self, module_id: str) -> bool:
        with self._lock:
            return self._modules.pop(module_id, None) is not None

    def get(self, module_id: str) -> Optional[AgentModuleManifest]:
        with self._lock:
            return self._modules.get(module_id)

    def list_modules(self, kind: Optional[str] = None, enabled_only: bool = False) -> List[Dict[str, Any]]:
        with self._lock:
            items = list(self._modules.values())
            if kind:
                items = [m for m in items if m.kind == kind]
            if enabled_only:
                items = [m for m in items if m.enabled]
            return [m.to_dict() for m in items]

    def summary(self) -> Dict[str, Any]:
        return {
            "schema_version": AGENT_RUNTIME_SCHEMA_VERSION,
            "modules": self.list_modules(),
        }
