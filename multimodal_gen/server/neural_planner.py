"""Local Apollo Neural Planner (Gemma 4 GGUF / HTTP) for Desktop & Server Workers.

Provides a thread-safe, lazy-managed neural score-planning layer for
``GenerationWorker`` with automatic fallback to deterministic planning whenever
offline, disabled, or unavailable.

Design guarantees:
- Reuses a single managed local ``llama-server`` process across requests instead
  of cold-booting per generation, and terminates it cleanly on ``shutdown()``
  (plus ``atexit`` safety hook).
- Communicates strictly over Apollo's frozen ``neural_io_v1`` contract
  (``RemoteOpenAICompatibleNeuralAdapter`` / ``LocalGGUFNeuralAdapter``).
- Never blocks or crashes generation if the model/server is absent or errors:
  returns ``(None, diagnostics)`` so ``worker.py`` seamlessly falls back to the
  deterministic pipeline.
"""

from __future__ import annotations

import atexit
import copy
import hashlib
import json
import math
import os
import random
import re
import subprocess
import threading
import time
import urllib.request
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Callable, Dict, List, Optional, Sequence, Tuple, Union

from ..agent_runtime.rsi_fast_loop import (
    RsiFastLoopConfig,
    RsiFastLoopEngine,
)
from ..agent_runtime.settings import (
    AgentSettingsStore,
    ModelStorageConfig,
    discover_local_models,
)
from ..prompt_parser import PromptParser, compute_bars_for_duration
from ..synthesizers.neural_runtime import (
    NeuralBackendConfig,
    NeuralGenerationRequest,
    NeuralGenerationResponse,
    NeuralRuntimeProtocol,
    ScorePlanV1,
    create_neural_runtime,
)
from ..utils import normalize_genre

_REPO_ROOT = Path(__file__).resolve().parents[2]
_DEFAULT_MODEL_PATH = _REPO_ROOT / "models" / "gemma-4-E4B-it.Q4_K_M.gguf"
_DEFAULT_SERVER_BIN = _REPO_ROOT / "tools" / "llama-cpp" / (
    "llama-server.exe" if os.name == "nt" else "llama-server"
)

_VALID_MODES = frozenset({"auto", "on", "off", "local_gguf", "remote_http"})
_AUTO_GENRE_TOKENS = frozenset({"", "auto", "auto-detect", "auto_detect", "auto (from prompt)", "auto_from_prompt"})
_VALID_SCALE_MODES = frozenset({"major", "minor", "dorian", "phrygian", "lydian", "mixolydian", "locrian"})

_MANAGED_SERVERS_LOCK = threading.Lock()
_MANAGED_SERVERS: List["LocalLlamaServerManager"] = []


def _cleanup_all_managed_servers() -> None:
    with _MANAGED_SERVERS_LOCK:
        managers = list(_MANAGED_SERVERS)
    for mgr in managers:
        try:
            mgr.stop()
        except Exception:
            pass


atexit.register(_cleanup_all_managed_servers)


def normalize_neural_planner_mode(value: Any, default: str = "auto") -> str:
    """Normalize user/env neural planner toggle values into canonical modes."""
    if value is None:
        return default
    if isinstance(value, bool):
        return "on" if value else "off"
    text = str(value).strip().lower().replace("-", "_").replace(" ", "_")
    if not text:
        return default
    if text in {"1", "true", "yes", "enable", "enabled", "on", "gemma4", "gemma_4", "neural"}:
        return "on"
    if text in {"0", "false", "no", "disable", "disabled", "off", "deterministic", "none"}:
        return "off"
    if text in {"auto", "default"}:
        return "auto"
    if text in {"local", "gguf", "local_gguf", "llama_server"}:
        return "local_gguf"
    if text in {"remote", "http", "remote_http"}:
        return "remote_http"
    return default


def _load_default_model_storage() -> ModelStorageConfig:
    """Load persisted model_storage settings safely without polluting isolated pytest runs."""
    if os.getenv("PYTEST_CURRENT_TEST") and not os.getenv("APOLLO_AGENT_CONFIG_DIR", "").strip():
        return ModelStorageConfig()
    try:
        return AgentSettingsStore().get().model_storage
    except Exception:
        return ModelStorageConfig()


def _infer_model_id_from_path(model_path: str) -> str:
    name_low = Path(str(model_path or "")).name.lower()
    if "26b" in name_low:
        return "apollo-gemma-4-26b-a4b"
    return "apollo-gemma-4-e4b-q4km"


def _resolve_model_storage_routing(
    base_mode: str,
    *,
    model_storage: Optional[ModelStorageConfig] = None,
    repo_models_dir: Optional[Path] = None,
) -> Tuple[str, str, Optional[str], str]:
    """Resolve (mode, model_path, endpoint_url, model_id) honoring env overrides first, then model_storage."""
    env_model = (os.getenv("APOLLO_NEURAL_MODEL") or "").strip()
    env_endpoint = (os.getenv("APOLLO_NEURAL_ENDPOINT") or "").strip()
    env_model_id = (os.getenv("APOLLO_NEURAL_MODEL_ID") or "").strip()

    if env_endpoint:
        return (
            base_mode,
            env_model or str(_DEFAULT_MODEL_PATH),
            env_endpoint,
            env_model_id or "apollo-gemma-4-e4b-q4km",
        )

    if env_model:
        return (
            base_mode,
            env_model,
            None,
            env_model_id or _infer_model_id_from_path(env_model),
        )

    storage = model_storage if model_storage is not None else _load_default_model_storage()
    active_tier = storage.active_tier

    if active_tier == "remote_http":
        remote_ep = storage.remote_endpoint.strip() or None
        remote_mid = env_model_id or storage.remote_model_id.strip() or "gemma-4-26b-a4b"
        effective_mode = base_mode if (base_mode == "off" or remote_ep) else "remote_http"
        return (effective_mode, str(_DEFAULT_MODEL_PATH), remote_ep, remote_mid)

    discovered = discover_local_models(storage, repo_models_dir=repo_models_dir)
    matched = next((m for m in discovered if m.get("tier") == active_tier), None)
    if matched is not None:
        matched_path = str(matched["path"])
        model_id = env_model_id or (
            "apollo-gemma-4-26b-a4b" if active_tier == "local_26b" else "apollo-gemma-4-e4b-q4km"
        )
        return (base_mode, matched_path, None, model_id)

    if active_tier == "local_26b":
        fallback_26b = str(Path(storage.effective_models_dir()) / "gemma-4-26B-A4B-it.Q4_K_M.gguf")
        return (base_mode, fallback_26b, None, env_model_id or "apollo-gemma-4-26b-a4b")

    return (base_mode, str(_DEFAULT_MODEL_PATH), None, env_model_id or "apollo-gemma-4-e4b-q4km")


@dataclass
class NeuralPlannerConfig:
    """Configuration for the Apollo local/remote neural planner."""

    mode: str = "auto"  # "auto" | "on" | "off" | "local_gguf" | "remote_http"
    model_path: str = str(_DEFAULT_MODEL_PATH)
    model_id: str = "apollo-gemma-4-e4b-q4km"
    llama_server_bin: str = str(_DEFAULT_SERVER_BIN)
    llama_host: str = "127.0.0.1"
    llama_port: int = 8091
    endpoint_url: Optional[str] = None
    api_key_env: Optional[str] = None
    context_size: int = 4096
    gpu_layers: int = 99
    max_tokens: int = 2048
    temperature: float = 0.0
    retry_temperature: float = 0.15
    boot_timeout_seconds: float = 90.0
    request_timeout_seconds: float = 120.0
    log_dir: Optional[str] = None
    rsi_fast_loop_enabled: bool = True
    rsi_best_of_n: Optional[int] = None
    rsi_max_repairs: Optional[int] = None

    @classmethod
    def from_env(
        cls,
        *,
        model_storage: Optional[ModelStorageConfig] = None,
        repo_models_dir: Optional[Path] = None,
    ) -> "NeuralPlannerConfig":
        """Build planner configuration from env vars, falling back to persisted model_storage."""
        base_mode = normalize_neural_planner_mode(os.getenv("APOLLO_NEURAL_PLANNER", "auto"), default="auto")
        mode, model_path, endpoint, model_id = _resolve_model_storage_routing(
            base_mode,
            model_storage=model_storage,
            repo_models_dir=repo_models_dir,
        )
        server_bin = os.getenv("APOLLO_LLAMA_SERVER_BIN") or str(_DEFAULT_SERVER_BIN)
        api_key_env = (os.getenv("APOLLO_NEURAL_API_KEY_ENV") or "").strip() or None
        try:
            port = int(os.getenv("APOLLO_LLAMA_PORT", "8091"))
        except Exception:
            port = 8091
        try:
            req_timeout = float(os.getenv("APOLLO_NEURAL_TIMEOUT_S", "120"))
        except Exception:
            req_timeout = 120.0

        return cls(
            mode=mode,
            model_path=model_path,
            model_id=model_id,
            llama_server_bin=server_bin,
            llama_port=port,
            endpoint_url=endpoint,
            api_key_env=api_key_env,
            request_timeout_seconds=req_timeout,
        )


@dataclass
class NeuralPlanOutcome:
    """Result of attempting neural ScorePlanV1 generation."""

    score_plan: Optional[Dict[str, Any]]
    diagnostics: Dict[str, Any] = field(default_factory=dict)


class LocalLlamaServerManager:
    """Thread-safe lazy lifecycle manager for local ``llama-server`` subprocess."""

    def __init__(self, config: NeuralPlannerConfig) -> None:
        self.config = config
        self._lock = threading.Lock()
        self._proc: Optional[subprocess.Popen[Any]] = None
        self._log_handle: Any = None
        self._base_url = f"http://{config.llama_host}:{config.llama_port}"
        with _MANAGED_SERVERS_LOCK:
            _MANAGED_SERVERS.append(self)

    @property
    def base_url(self) -> str:
        return self._base_url

    @property
    def chat_endpoint(self) -> str:
        return f"{self._base_url}/v1/chat/completions"

    def is_healthy(self, timeout_s: float = 1.5) -> bool:
        """Check whether the local llama-server ``/health`` endpoint reports ok."""
        try:
            with urllib.request.urlopen(f"{self._base_url}/health", timeout=timeout_s) as resp:
                if resp.status == 200:
                    body = json.loads(resp.read().decode("utf-8"))
                    return str(body.get("status", "")).lower() == "ok"
        except Exception:
            return False
        return False

    def ensure_running(self) -> Tuple[bool, Optional[str]]:
        """Ensure ``llama-server`` is running and healthy; boot lazily if needed."""
        with self._lock:
            # Reuse already-running server (either managed by us or externally launched on this port)
            if self.is_healthy(timeout_s=1.0):
                return True, None

            # Clean up dead handle if previous process exited
            if self._proc is not None and self._proc.poll() is not None:
                self._stop_locked()

            model_file = Path(self.config.model_path)
            server_bin = Path(self.config.llama_server_bin)
            if not model_file.is_file():
                return False, f"model_not_found: {model_file}"
            if not server_bin.is_file():
                return False, f"llama_server_not_found: {server_bin}"

            log_root = Path(self.config.log_dir) if self.config.log_dir else (_REPO_ROOT / "output" / "_runtime")
            try:
                log_root.mkdir(parents=True, exist_ok=True)
                log_path = log_root / "apollo_llama_server.log"
                self._log_handle = log_path.open("w", encoding="utf-8")
            except Exception:
                self._log_handle = subprocess.DEVNULL

            cmd = [
                str(server_bin),
                "-m",
                str(model_file),
                "--host",
                str(self.config.llama_host),
                "--port",
                str(self.config.llama_port),
                "-c",
                str(self.config.context_size),
                "-ngl",
                str(self.config.gpu_layers),
                "--reasoning-budget",
                "0",
            ]

            creationflags = getattr(subprocess, "CREATE_NO_WINDOW", 0) if os.name == "nt" else 0
            try:
                self._proc = subprocess.Popen(
                    cmd,
                    stdout=self._log_handle,
                    stderr=subprocess.STDOUT,
                    creationflags=creationflags,
                )
            except Exception as exc:
                self._close_log_locked()
                return False, f"llama_server_spawn_failed: {type(exc).__name__}: {exc}"

            deadline = time.perf_counter() + float(self.config.boot_timeout_seconds)
            while time.perf_counter() < deadline:
                if self._proc.poll() is not None:
                    code = self._proc.returncode
                    self._stop_locked()
                    return False, f"llama_server_exited_early (code={code})"
                if self.is_healthy(timeout_s=1.5):
                    return True, None
                time.sleep(0.4)

            self._stop_locked()
            return False, f"llama_server_health_timeout ({self.config.boot_timeout_seconds:.0f}s)"

    def stop(self) -> None:
        with self._lock:
            self._stop_locked()

    def _close_log_locked(self) -> None:
        if self._log_handle not in (None, subprocess.DEVNULL):
            try:
                self._log_handle.close()
            except Exception:
                pass
        self._log_handle = None

    def _stop_locked(self) -> None:
        proc = self._proc
        self._proc = None
        if proc is not None:
            try:
                if proc.poll() is None:
                    proc.terminate()
                    try:
                        proc.wait(timeout=5.0)
                    except subprocess.TimeoutExpired:
                        proc.kill()
                        proc.wait(timeout=2.0)
            except Exception:
                pass
        self._close_log_locked()


def _parse_key_and_mode_override(raw_key: str, raw_mode: str) -> Tuple[Optional[str], Optional[str]]:
    """Parse desktop UI key/mode strings into frozen ScorePlanV1 key + mode."""
    k = str(raw_key or "").strip()
    m = str(raw_mode or "").strip().lower()
    if k:
        low = k.lower()
        if low.endswith(" minor"):
            k = k[:-6].strip()
            m = m or "minor"
        elif low.endswith(" major"):
            k = k[:-6].strip()
            m = m or "major"
        elif len(k) >= 2 and k[-1] == "m" and k[-2] not in ("#", "b") or (len(k) == 3 and k[-1] == "m"):
            k = k[:-1].strip()
            m = m or "minor"
        if len(k) >= 1:
            k = k[0].upper() + k[1:]
        if not (len(k) in (1, 2) and k[0] in "ABCDEFG" and (len(k) == 1 or k[1] in ("#", "b"))):
            k = ""
    mode_clean = m if m in _VALID_SCALE_MODES else None
    return (k or None), mode_clean


_GENERIC_SECTION_NAME_RE_WORDS = frozenset({"section", "part", "block", "untitled"})

_DEFAULT_TYPE_LABELS: Dict[str, str] = {
    "intro": "Intro",
    "verse": "Verse",
    "pre_chorus": "Pre-Chorus",
    "chorus": "Chorus",
    "drop": "Drop",
    "bridge": "Bridge",
    "breakdown": "Breakdown",
    "outro": "Outro",
}


def _is_generic_section_name(name: Any) -> bool:
    """Return True if a section label is empty or a generic placeholder like 'Section 2'."""
    clean = str(name or "").strip().lower()
    if not clean:
        return True
    parts = clean.split()
    if parts[0] in _GENERIC_SECTION_NAME_RE_WORDS:
        if len(parts) == 1:
            return True
        if len(parts) == 2 and parts[1].isdigit():
            return True
    return False


def _sanitize_section_names(
    sections: List[Dict[str, Any]],
) -> Tuple[List[Dict[str, Any]], Dict[str, str]]:
    """Replace generic 'Section' labels with proper musical section names."""
    clone_map: Dict[str, str] = {}
    type_counts: Dict[str, int] = {}
    used: set[str] = set()

    for sec in sections:
        orig_name = str(sec.get("name", "")).strip()
        sec_type = str(sec.get("type", "verse") or "verse").strip().lower()
        if sec_type not in _DEFAULT_TYPE_LABELS:
            sec_type = "verse"
            sec["type"] = sec_type

        if _is_generic_section_name(orig_name) or orig_name in used:
            base = _DEFAULT_TYPE_LABELS[sec_type]
            type_counts[sec_type] = type_counts.get(sec_type, 0) + 1
            count = type_counts[sec_type]
            if sec_type in ("intro", "outro", "bridge", "breakdown") and count == 1 and base not in used:
                candidate = base
            else:
                candidate = f"{base} {count}"
            while candidate in used:
                count += 1
                candidate = f"{base} {count}"
            type_counts[sec_type] = count
            sec["name"] = candidate
            used.add(candidate)
            if orig_name:
                clone_map[candidate] = orig_name
        else:
            used.add(orig_name)
            type_counts[sec_type] = type_counts.get(sec_type, 0) + 1

    return sections, clone_map


_BREAKDOWN_STYLE_GENRES = frozenset(
    {
        "trap",
        "dark_trap",
        "drill",
        "trap_soul",
        "house",
        "techno",
        "edm",
        "dubstep",
        "dnb",
        "ambient",
        "cinematic",
        "eskista",
    }
)

_SONG_FORM_BRIDGE_GENRES = frozenset(
    {
        "rock",
        "classic_rock",
        "alternative_rock",
        "grunge",
        "punk_rock",
        "indie_rock",
        "pop",
        "dance_pop",
        "electropop",
        "jazz",
        "funk",
        "g_funk",
        "west_coast",
        "rnb",
        "neo_soul",
        "soul",
        "boom_bap",
        "hip_hop",
        "hiphop",
        "lofi",
        "lo_fi",
        "afrobeats",
        "reggae",
        "blues",
        "country",
    }
)


def _genre_requires_bridge(genre: Any) -> bool:
    """Return True when a genre uses song-form 'Bridge' (not electronic 'Breakdown') on 64+ bar songs."""
    g = str(genre or "").strip().lower().replace("-", "_").replace(" ", "_")
    if not g or g in _AUTO_GENRE_TOKENS or g in _BREAKDOWN_STYLE_GENRES:
        return False
    if g in _SONG_FORM_BRIDGE_GENRES:
        return True
    return any(tok in g for tok in ("rock", "pop", "jazz", "funk", "soul", "rnb", "hip_hop", "hiphop", "boom_bap"))


def _needs_studio_restructure(
    sections: List[Dict[str, Any]],
    target_bars: int,
    *,
    genre: str = "",
) -> bool:
    """Detect degenerate tiled 4-bar section lists, generic 'Section' labels, repeated Bridges,
    or 64+ bar songs missing a Bridge (or Breakdown for electronic genres) or Solo."""
    if not sections:
        return False
    if any(_is_generic_section_name(s.get("name")) for s in sections):
        return True
    if target_bars >= 32:
        bridge_count = sum(
            1
            for s in sections
            if str(s.get("type", "")).lower() == "bridge"
            or "bridge" in str(s.get("name", "")).lower()
        )
        if bridge_count > 1:
            return True
    if target_bars >= 64:
        has_real_bridge = any(
            str(s.get("type", "")).lower() == "bridge"
            or "bridge" in str(s.get("name", "")).lower()
            for s in sections
        )
        if _genre_requires_bridge(genre):
            if not has_real_bridge:
                return True
        else:
            has_breakdown = any(
                str(s.get("type", "")).lower() == "breakdown"
                or "breakdown" in str(s.get("name", "")).lower()
                for s in sections
            )
            if not (has_real_bridge or has_breakdown):
                return True
        has_solo = any(
            str(s.get("type", "")).lower() == "solo"
            or "solo" in str(s.get("name", "")).lower()
            for s in sections
        )
        if not has_solo:
            return True
    if target_bars >= 48:
        vc_bars = [
            int(s.get("bars", 4))
            for s in sections
            if str(s.get("type", "")).lower() in ("verse", "chorus", "drop")
            and "solo" not in str(s.get("name", "")).lower()
        ]
        if vc_bars and (sum(vc_bars) / float(len(vc_bars))) < 8.0:
            return True
    return False


def _build_studio_blueprint(
    target: int,
    *,
    use_drop: bool,
    use_breakdown: bool,
) -> Tuple[List[Tuple[str, str, str, int, int, float, float]], List[int]]:
    """Return studio song-form slots ``(role, type, name, base_bars, max_bars, energy, tension)``
    and ordered expansion indices for 32..256 bar arrangements.

    Guarantees extended 8-16 bar Verse/Chorus sections (up to 28 bars for 160-256 bar epics),
    at most ONE Bridge/Breakdown, at most ONE Solo (using ``type="verse", name="Solo"`` so
    frozen ``ScorePlanV1`` stays valid while ``score_plan_binder`` applies full Solo semantics),
    and ZERO generic ``Section`` labels.
    """
    climax_type = "drop" if use_drop else "chorus"
    climax_word = "Drop" if use_drop else "Chorus"
    bridge_type = "breakdown" if use_breakdown else "bridge"
    bridge_name = "Breakdown" if use_breakdown else "Bridge"

    if target < 40:
        # 32..39 bars: tight studio A/B form
        slots = [
            ("intro", "intro", "Intro", 4, 8, 0.35, 0.30),
            ("verse", "verse", "Verse 1", 8, 12, 0.62, 0.50),
            ("chorus", climax_type, f"{climax_word} 1", 8, 12, 0.86, 0.82),
            ("verse", "verse", "Verse 2", 8, 12, 0.68, 0.58),
            ("outro", "outro", "Outro", 4, 8, 0.32, 0.25),
        ]
        grow_order = [2, 1, 3, 0, 4]
        return slots, grow_order

    if target < 60:
        # 40..59 bars (~1-2 min): Intro -> V1 -> C1 -> V2 -> C2 -> Outro
        slots = [
            ("intro", "intro", "Intro", 4, 8, 0.35, 0.30),
            ("verse", "verse", "Verse 1", 8, 12, 0.62, 0.50),
            ("chorus", climax_type, f"{climax_word} 1", 8, 12, 0.86, 0.82),
            ("verse", "verse", "Verse 2", 8, 12, 0.68, 0.58),
            ("chorus", climax_type, f"{climax_word} 2", 8, 12, 0.92, 0.88),
            ("outro", "outro", "Outro", 4, 8, 0.32, 0.25),
        ]
        grow_order = [1, 3, 2, 4, 0, 5]
        return slots, grow_order

    if target < 64:
        # 60..63 bars (~2 min): adds Pre-Chorus, single Bridge, and Final Chorus
        slots = [
            ("intro", "intro", "Intro", 4, 8, 0.35, 0.30),
            ("verse", "verse", "Verse 1", 8, 16, 0.62, 0.50),
            ("pre_chorus", "pre_chorus", "Pre-Chorus", 4, 8, 0.76, 0.72),
            ("chorus", climax_type, f"{climax_word} 1", 8, 16, 0.86, 0.82),
            ("verse", "verse", "Verse 2", 8, 16, 0.68, 0.58),
            ("chorus", climax_type, f"{climax_word} 2", 8, 16, 0.90, 0.86),
            ("bridge", bridge_type, bridge_name, 8, 8, 0.58, 0.76),
            ("chorus", climax_type, f"Final {climax_word}", 8, 16, 0.96, 0.92),
            ("outro", "outro", "Outro", 4, 8, 0.32, 0.25),
        ]
        grow_order = [1, 4, 3, 7, 5, 2, 0, 8]
        return slots, grow_order

    if target < 80:
        # 64..79 bars (~2-2.5 min): full narrative form with Pre-Chorus, Bridge, Solo, and Final Chorus.
        # Base = 64 bars: 4 + 8 + 4 + 8 + 8 + 8 + 4 + 8 + 8 + 4 = 64
        slots = [
            ("intro", "intro", "Intro", 4, 8, 0.35, 0.30),
            ("verse", "verse", "Verse 1", 8, 12, 0.62, 0.50),
            ("pre_chorus", "pre_chorus", "Pre-Chorus", 4, 8, 0.76, 0.72),
            ("chorus", climax_type, f"{climax_word} 1", 8, 12, 0.86, 0.82),
            ("verse", "verse", "Verse 2", 8, 12, 0.68, 0.58),
            ("chorus", climax_type, f"{climax_word} 2", 8, 12, 0.90, 0.86),
            ("bridge", bridge_type, bridge_name, 4, 8, 0.58, 0.76),
            ("solo", "verse", "Solo", 8, 12, 0.88, 0.88),
            ("chorus", climax_type, f"Final {climax_word}", 8, 12, 0.96, 0.92),
            ("outro", "outro", "Outro", 4, 8, 0.32, 0.25),
        ]
        grow_order = [6, 1, 4, 3, 5, 8, 2, 7, 0, 9]
        return slots, grow_order

    if target < 128:
        # 80..127 bars (~2.5-4 min): full studio narrative form with Pre-Chorus, single Bridge,
        # single Solo, and Final Chorus.
        # Base = 80 bars: 4 + 12 + 4 + 8 + 12 + 8 + 8 + 8 + 12 + 4 = 80
        # At 92 bars:     4 + 12 + 8 + 12 + 12 + 12 + 8 + 8 + 12 + 4 = 92
        # At 104 bars:    4 + 16 + 8 + 12 + 16 + 12 + 8 + 8 + 16 + 4 = 104
        # At 120 bars:    8 + 16 + 8 + 16 + 16 + 12 + 8 + 12 + 16 + 8 = 120
        slots = [
            ("intro", "intro", "Intro", 4, 8, 0.35, 0.30),
            ("verse", "verse", "Verse 1", 12, 16, 0.62, 0.50),
            ("pre_chorus", "pre_chorus", "Pre-Chorus", 4, 8, 0.76, 0.72),
            ("chorus", climax_type, f"{climax_word} 1", 8, 16, 0.86, 0.82),
            ("verse", "verse", "Verse 2", 12, 16, 0.68, 0.58),
            ("chorus", climax_type, f"{climax_word} 2", 8, 16, 0.90, 0.86),
            ("bridge", bridge_type, bridge_name, 8, 8, 0.58, 0.76),
            ("solo", "verse", "Solo", 8, 12, 0.88, 0.88),
            ("chorus", climax_type, f"Final {climax_word}", 12, 16, 0.96, 0.92),
            ("outro", "outro", "Outro", 4, 8, 0.32, 0.25),
        ]
        grow_order = [3, 5, 2, 1, 4, 8, 7, 0, 9, 3, 5]
        return slots, grow_order

    # 128..256 bars (~4-8 min): extended studio epic with Verse 3 & Pre-Chorus 2,
    # still strictly ONE Bridge and ONE Solo. Base = 128, max = 260.
    slots = [
        ("intro", "intro", "Intro", 8, 12, 0.35, 0.30),
        ("verse", "verse", "Verse 1", 16, 28, 0.62, 0.50),
        ("pre_chorus", "pre_chorus", "Pre-Chorus 1", 4, 12, 0.74, 0.70),
        ("chorus", climax_type, f"{climax_word} 1", 12, 28, 0.86, 0.82),
        ("verse", "verse", "Verse 2", 16, 28, 0.68, 0.58),
        ("pre_chorus", "pre_chorus", "Pre-Chorus 2", 4, 12, 0.78, 0.75),
        ("chorus", climax_type, f"{climax_word} 2", 12, 28, 0.90, 0.86),
        ("bridge", bridge_type, bridge_name, 8, 16, 0.58, 0.76),
        ("solo", "verse", "Solo", 12, 24, 0.88, 0.88),
        ("verse", "verse", "Verse 3", 12, 24, 0.72, 0.64),
        ("chorus", climax_type, f"Final {climax_word}", 16, 28, 0.96, 0.92),
        ("outro", "outro", "Outro", 8, 12, 0.32, 0.25),
    ]
    grow_order = [3, 6, 9, 2, 5, 10, 8, 1, 4, 7, 0, 11]
    return slots, grow_order


def _expand_chord_map_for_sections(
    *,
    sections: List[Dict[str, Any]],
    genre: str,
    key: str,
    mode: str,
    mood: str = "",
    seed: int = 20260401,
    runtime_spec: Optional[Dict[str, Any]] = None,
) -> List[Dict[str, Any]]:
    """Synthesize a full-song bar-indexed chord_map with A -> A' -> B -> B' evolution
    across extended 12-16+ bar sections while respecting genre packs and Ethiopian qenet."""
    from ..ethiopian_sot import sanitize_ethiopian_chord_map
    from ..genre_harmony import generate_section_chord_map
    from ..genre_pack_adapter import get_runtime_spec, is_ethiopian_pack

    genre_key = normalize_genre(genre or "pop")
    pack_spec = runtime_spec if runtime_spec is not None else get_runtime_spec(genre_key)
    section_descriptors: List[Tuple[str, int]] = []
    for sec in sections:
        st = str(sec.get("type", "verse") or "verse").strip().lower()
        nm = str(sec.get("name", "") or "").strip().lower()
        eff_type = "solo" if "solo" in nm and st in ("verse", "bridge", "variation", "solo") else st
        section_descriptors.append((eff_type, max(1, int(sec.get("bars", 4)))))

    if is_ethiopian_pack(genre_key, pack_spec):
        pack_qenet = (pack_spec.get("harmony") or {}).get("qenet_mode") if pack_spec else None
        eff_mood = mood or (str(pack_qenet) if pack_qenet else "")
        resolved, _ = sanitize_ethiopian_chord_map(
            genre="ethio_jazz" if genre_key == "tezeta_6_8" else genre_key,
            key=key,
            mode=mode,
            mood=eff_mood,
            sections=section_descriptors,
            existing_chord_map=None,
        )
        return [{"bar": b, "chord": sym} for b, sym in sorted(resolved.items())]

    resolved = generate_section_chord_map(
        genre=genre_key,
        key=key,
        mode=mode,
        sections=section_descriptors,
        existing_chord_map=None,
        seed=seed,
        runtime_spec=pack_spec,
    )

    # Evolve extended 12+ bar sections across A (0..3) -> A' (4..7) -> B (8..11) -> B' (end turnaround)
    # using strictly in-song diatonic chords so 12-16 bar sections never feel like copied 4-bar tiles.
    bar_cursor = 1
    for sec_idx, (eff_type, n_bars) in enumerate(section_descriptors):
        if eff_type in ("verse", "chorus", "drop", "solo") and n_bars >= 12:
            a_phrase = [resolved[bar_cursor + i] for i in range(4) if (bar_cursor + i) in resolved]
            turn_0 = resolved.get(bar_cursor + n_bars - 2)
            turn_1 = resolved.get(bar_cursor + n_bars - 1)
            if len(a_phrase) == 4 and len(set(a_phrase)) >= 2:
                # A' (bars 4..7): lift bar 7 (end of 8-bar sentence) toward dominant/subdominant
                if (bar_cursor + 7) in resolved:
                    lift_chord = turn_1 if (turn_1 and turn_1 != a_phrase[3]) else (
                        a_phrase[2] if a_phrase[2] != a_phrase[3] else a_phrase[1]
                    )
                    resolved[bar_cursor + 7] = lift_chord

                # B (bars 8..11, before final 2-bar turnaround): rotate harmonic entry for fresh lift
                b_cycle = [a_phrase[2], a_phrase[1], a_phrase[0], a_phrase[3]]
                if b_cycle[:2] == a_phrase[:2]:
                    b_cycle = [a_phrase[1], a_phrase[2], a_phrase[3], a_phrase[0]]
                b_end = min(n_bars - 2, 12)
                for off in range(8, b_end):
                    resolved[bar_cursor + off] = b_cycle[(off - 8) % len(b_cycle)]

                # For 16+ bar sections, also vary bars 12..n_bars-3 before the final turnaround
                if n_bars >= 16:
                    alt_cycle = [a_phrase[0], a_phrase[2], a_phrase[1], turn_0 or a_phrase[3]]
                    for off in range(12, n_bars - 2):
                        resolved[bar_cursor + off] = alt_cycle[(off - 12) % len(alt_cycle)]

                # Preserve the 2-bar functional cadence turnaround into the next section
                if turn_0 and (bar_cursor + n_bars - 2) in resolved:
                    resolved[bar_cursor + n_bars - 2] = turn_0
                if turn_1 and (bar_cursor + n_bars - 1) in resolved:
                    resolved[bar_cursor + n_bars - 1] = turn_1
        bar_cursor += n_bars

    return [{"bar": b, "chord": sym} for b, sym in sorted(resolved.items())]


def scale_score_plan_sections(
    sections: List[Dict[str, Any]],
    target_bars: int,
    *,
    phrase_unit_bars: int = 4,
    genre: str = "",
) -> Tuple[List[Dict[str, Any]], Dict[str, str]]:
    """Scale a ScorePlanV1 section list cleanly up to 256 bars on 4-bar phrase units.

    For 32..256 bar targets, builds a studio-grade song form with extended 8-16 bar
    Verse/Chorus sections, Pre-Chorus, at most ONE Bridge, at most ONE Solo
    (``type="verse", name="Solo"``), Final Chorus, and Outro, with zero generic
    ``"Section"`` labels.

    Returns ``(scaled_sections, clone_source_map)`` where ``clone_source_map`` maps
    newly created or renamed section labels back to an appropriate original section
    name so track activation flags remain consistent across full-length songs.
    """
    if not sections:
        return [], {}

    target = max(4, min(256, int(target_bars)))
    unit = max(1, int(phrase_unit_bars))
    work = [copy.deepcopy(s) for s in sections if isinstance(s, dict)]
    if not work:
        return [], {}

    cur_total = sum(max(1, int(s.get("bars", 4))) for s in work)
    needs_restructure = _needs_studio_restructure(work, target, genre=genre)
    if cur_total == target and not needs_restructure:
        return work, {}

    # Studio-grade extended song form for 32..256 bar targets (when expanding or fixing degenerate tiling)
    if target >= 32 and (target > cur_total or needs_restructure):
        orig_types = [str(s.get("type", "")).strip().lower() for s in work]
        requires_bridge = _genre_requires_bridge(genre)
        use_drop = (not requires_bridge) and ("drop" in orig_types) and ("chorus" not in orig_types)
        use_breakdown = (not requires_bridge) and ("breakdown" in orig_types) and ("bridge" not in orig_types)

        def _find_orig(preferred_types: Tuple[str, ...], *, name_hint: str = "", prefer_last: bool = False) -> Dict[str, Any]:
            if name_hint:
                for sec in work:
                    if name_hint in str(sec.get("name", "")).lower():
                        return sec
            candidates = [sec for sec in work if str(sec.get("type", "")).strip().lower() in preferred_types]
            if candidates:
                return candidates[-1] if prefer_last else candidates[0]
            return work[-1] if prefer_last else work[0]

        non_edge = [
            sec for sec in work
            if str(sec.get("type", "")).strip().lower() not in ("intro", "outro")
        ]
        fallback_body = non_edge[0] if non_edge else work[0]
        intro_orig = _find_orig(("intro",))
        verse_orig = _find_orig(("verse",)) if any(t == "verse" for t in orig_types) else fallback_body
        pre_orig = _find_orig(("pre_chorus",)) if any(t == "pre_chorus" for t in orig_types) else verse_orig
        chorus_orig = _find_orig(("chorus", "drop")) if any(t in ("chorus", "drop") for t in orig_types) else (
            non_edge[-1] if non_edge else work[-1]
        )
        bridge_orig = _find_orig(("bridge", "breakdown")) if any(t in ("bridge", "breakdown") for t in orig_types) else verse_orig
        solo_orig = _find_orig(("chorus", "drop", "verse"), name_hint="solo")
        outro_orig = (
            _find_orig(("outro",), prefer_last=True)
            if any(t == "outro" for t in orig_types)
            else intro_orig
        )

        role_to_orig: Dict[str, Dict[str, Any]] = {
            "intro": intro_orig,
            "verse": verse_orig,
            "pre_chorus": pre_orig,
            "chorus": chorus_orig,
            "bridge": bridge_orig,
            "solo": solo_orig,
            "outro": outro_orig,
        }

        slots, grow_order = _build_studio_blueprint(
            target,
            use_drop=use_drop,
            use_breakdown=use_breakdown,
        )

        bars_list = [base_b for _, _, _, base_b, _, _, _ in slots]
        max_list = [max_b for _, _, _, _, max_b, _, _ in slots]

        snap_unit = unit if (target % unit == 0 and target >= unit) else 1
        step = snap_unit if snap_unit > 1 else 1

        diff = target - sum(bars_list)
        guard = 0
        while diff >= step and guard < 256:
            grew = False
            for idx in grow_order:
                if diff < step:
                    break
                if bars_list[idx] + step <= max_list[idx]:
                    bars_list[idx] += step
                    diff -= step
                    grew = True
            guard += 1
            if not grew:
                # Relax caps gently if caller passed an unusual phrase_unit_bars
                for idx in grow_order:
                    if diff < step:
                        break
                    bars_list[idx] += step
                    diff -= step
                    grew = True
                if not grew:
                    break

        if diff > 0:
            # Non-phrase-aligned remainder (e.g. target not divisible by 4)
            target_idx = grow_order[0] if grow_order else len(bars_list) - 1
            bars_list[target_idx] += diff
            diff = 0
        elif diff < 0:
            # Should not happen since tier thresholds >= base_sum, but guard defensively
            while diff < 0:
                shrunk = False
                for idx in reversed(grow_order):
                    if bars_list[idx] - step >= step:
                        bars_list[idx] -= step
                        diff += step
                        shrunk = True
                        if diff >= 0:
                            break
                if not shrunk:
                    break

        clone_source_map: Dict[str, str] = {}
        assembled: List[Dict[str, Any]] = []
        for (role, sec_type, name, _base_b, _max_b, energy, tension), sec_bars in zip(slots, bars_list):
            src = role_to_orig.get(role, verse_orig)
            orig_name = str(src.get("name", "")).strip()
            assembled.append(
                {
                    "name": name,
                    "type": sec_type,
                    "bars": int(sec_bars),
                    "energy": round(float(energy), 3),
                    "tension": round(float(tension), 3),
                }
            )
            if orig_name and orig_name != name:
                clone_source_map[name] = orig_name

        return assembled, clone_source_map

    # Short expansion (< 32 bars) or shrinking case: sanitize names & preserve concise form
    work, clone_source_map = _sanitize_section_names(work)

    if target > cur_total:
        snap_unit = unit if (target % unit == 0 and target >= unit) else 1
        if snap_unit > 1:
            for sec in work:
                sec["bars"] = max(snap_unit, int(round(int(sec.get("bars", snap_unit)) / snap_unit)) * snap_unit)

        diff = target - sum(int(s.get("bars", 4)) for s in work)
        priority_indices = [
            i for i, s in enumerate(work)
            if str(s.get("type", "")).lower() in ("chorus", "drop", "verse")
        ] or list(range(len(work)))
        secondary_indices = [
            i for i, s in enumerate(work)
            if str(s.get("type", "")).lower() in ("bridge", "breakdown", "pre_chorus")
        ]
        ordered_indices = priority_indices + secondary_indices + [
            i for i in range(len(work)) if i not in priority_indices and i not in secondary_indices
        ]

        step = snap_unit if snap_unit > 1 else 1
        guard = 0
        while diff != 0 and guard < 256:
            guard += 1
            if diff >= step:
                idx = ordered_indices[(guard - 1) % len(ordered_indices)]
                work[idx]["bars"] = int(work[idx]["bars"]) + step
                diff -= step
            elif diff <= -step:
                shrunk = False
                for idx in ordered_indices:
                    if int(work[idx]["bars"]) - step >= step:
                        work[idx]["bars"] = int(work[idx]["bars"]) - step
                        diff += step
                        shrunk = True
                        break
                if not shrunk:
                    break
            else:
                idx = priority_indices[0]
                work[idx]["bars"] = max(1, int(work[idx]["bars"]) + diff)
                diff = 0

        return work, clone_source_map

    # Shrinking case (target < cur_total)
    scale = target / float(cur_total)
    snap_unit = unit if (target % unit == 0 and target >= unit * len(work)) else 1
    scaled_bars: List[int] = []
    for sec in work:
        raw_b = int(sec.get("bars", 4)) * scale
        if snap_unit > 1:
            b = max(snap_unit, int(round(raw_b / snap_unit)) * snap_unit)
        else:
            b = max(1, int(round(raw_b)))
        scaled_bars.append(b)

    diff = target - sum(scaled_bars)
    if diff != 0:
        max_idx = max(range(len(scaled_bars)), key=lambda i: scaled_bars[i])
        scaled_bars[max_idx] = max(1, scaled_bars[max_idx] + diff)
        while sum(scaled_bars) > target:
            i_max = max(range(len(scaled_bars)), key=lambda i: scaled_bars[i])
            if scaled_bars[i_max] <= 1:
                break
            scaled_bars[i_max] -= 1
        while sum(scaled_bars) < target:
            i_max = max(range(len(scaled_bars)), key=lambda i: scaled_bars[i])
            scaled_bars[i_max] += 1

    for sec, b in zip(work, scaled_bars):
        sec["bars"] = b
    return work, clone_source_map


def apply_request_overrides_to_plan(
    plan: Dict[str, Any],
    *,
    genre: str = "",
    bpm: int = 0,
    key: str = "",
    mode: str = "",
    duration_bars: int = 0,
    duration_seconds: Optional[float] = None,
    time_signature: Optional[Tuple[int, int]] = None,
    seed: Optional[int] = None,
) -> Dict[str, Any]:
    """Overlay explicit user UI overrides onto a validated ScorePlanV1 dict.

    Returns a freshly validated ``ScorePlanV1`` schema dict so explicit user
    controls in JUCE (BPM, key, mode, genre, seed, duration) are always honored.
    """
    updated = copy.deepcopy(plan)

    genre_clean = str(genre or "").strip()
    if genre_clean.lower() not in _AUTO_GENRE_TOKENS:
        updated["genre"] = normalize_genre(genre_clean)

    if bpm and 30 <= int(bpm) <= 220:
        updated["bpm"] = float(bpm)

    parsed_key, parsed_mode = _parse_key_and_mode_override(key, mode)
    if parsed_key:
        updated["key"] = parsed_key
    if parsed_mode:
        updated["mode"] = parsed_mode

    if time_signature is not None and len(time_signature) == 2:
        updated["time_signature"] = [int(time_signature[0]), int(time_signature[1])]

    if seed is not None:
        updated["seed"] = int(seed)

    effective_target_bars = 0
    if duration_bars and int(duration_bars) >= 4:
        effective_target_bars = min(256, int(duration_bars))
    elif duration_seconds is not None and float(duration_seconds) > 0:
        eff_bpm = float(updated.get("bpm") or 120.0)
        raw_ts = updated.get("time_signature")
        eff_ts = (int(raw_ts[0]), int(raw_ts[1])) if isinstance(raw_ts, (list, tuple)) and len(raw_ts) == 2 else (4, 4)
        effective_target_bars = compute_bars_for_duration(
            float(duration_seconds),
            eff_bpm,
            eff_ts,
            phrase_unit_bars=4,
            min_bars=4,
            max_bars=256,
        )

    # Scale sections cleanly up to 256 bars on 4-bar phrase units (also restructure 64+ bar
    # plans that omit Bridge/Solo or use generic 'Section' labels even when target_bars was not overridden).
    eff_genre = str(updated.get("genre") or genre or "").strip()
    existing_sections = [s for s in (updated.get("sections") or []) if isinstance(s, dict)]
    existing_total = sum(int(s.get("bars", 0)) for s in existing_sections)
    if effective_target_bars < 4 and existing_total >= 64 and _needs_studio_restructure(existing_sections, existing_total, genre=eff_genre):
        effective_target_bars = min(256, existing_total)

    if effective_target_bars >= 4:
        sections = existing_sections
        cur_total = existing_total
        should_scale = (
            bool(sections)
            and cur_total > 0
            and (cur_total != effective_target_bars or _needs_studio_restructure(sections, effective_target_bars, genre=eff_genre))
        )
        if should_scale:
            orig_type_by_name = {
                str(s.get("name", "")): str(s.get("type", "")).strip().lower()
                for s in sections
                if s.get("name")
            }
            scaled_sections, clone_map = scale_score_plan_sections(
                sections,
                effective_target_bars,
                phrase_unit_bars=4,
                genre=eff_genre,
            )
            updated["sections"] = scaled_sections
            new_total = sum(int(s["bars"]) for s in scaled_sections)
            updated["duration_bars"] = new_total

            # Rebuild track activation entries cleanly for every scaled section so no track goes silent
            if isinstance(updated.get("tracks"), list):
                for tr in updated["tracks"]:
                    if not isinstance(tr, dict):
                        continue
                    activations = tr.get("activation")
                    if not isinstance(activations, list) or not activations:
                        continue
                    act_by_name: Dict[str, bool] = {}
                    act_by_type: Dict[str, bool] = {}
                    for a in activations:
                        if not isinstance(a, dict) or not a.get("section"):
                            continue
                        sname = str(a["section"])
                        is_act = bool(a.get("active", True))
                        act_by_name[sname] = is_act
                        stype = orig_type_by_name.get(sname)
                        if stype and stype not in act_by_type:
                            act_by_type[stype] = is_act

                    rebuilt_acts: List[Dict[str, Any]] = []
                    for sec in scaled_sections:
                        sname = str(sec["name"])
                        stype = str(sec.get("type", "")).strip().lower()
                        if sname in act_by_name:
                            is_active = act_by_name[sname]
                        elif sname in clone_map and clone_map[sname] in act_by_name:
                            is_active = act_by_name[clone_map[sname]]
                        elif stype in act_by_type:
                            is_active = act_by_type[stype]
                        else:
                            is_active = True
                        rebuilt_acts.append({"section": sname, "active": is_active})
                    tr["activation"] = rebuilt_acts

            # Keep tension_curve smoothly aligned with the scaled studio song arc
            if isinstance(updated.get("tension_curve"), list) and updated["tension_curve"]:
                if len(updated["tension_curve"]) == cur_total and cur_total != len(sections):
                    bar_curve: List[float] = []
                    for s in scaled_sections:
                        t_val = round(float(s.get("tension", 0.6)), 3)
                        bar_curve.extend([t_val] * int(s["bars"]))
                    updated["tension_curve"] = bar_curve
                else:
                    updated["tension_curve"] = [
                        round(float(s.get("tension", 0.6)), 3) for s in scaled_sections
                    ]

            # Prune cue_points past new_total
            if isinstance(updated.get("cue_points"), list):
                updated["cue_points"] = [
                    cp for cp in updated["cue_points"]
                    if isinstance(cp, dict) and 1 <= int(cp.get("bar", 1)) <= new_total
                ]

            # Expand or prune chord_map so extended 12-16 bar sections evolve across A -> A' -> B -> B'
            raw_existing_chords = updated.get("chord_map")
            existing_chords: List[Any] = raw_existing_chords if isinstance(raw_existing_chords, list) else []
            max_existing_bar = max(
                (int(cm.get("bar", 0)) for cm in existing_chords if isinstance(cm, dict)),
                default=0,
            )
            if new_total > cur_total or max_existing_bar < max(4, new_total // 2):
                try:
                    raw_seed = updated.get("seed")
                    eff_seed = int(raw_seed) if isinstance(raw_seed, (int, float)) and not isinstance(raw_seed, bool) else 20260401
                    updated["chord_map"] = _expand_chord_map_for_sections(
                        sections=scaled_sections,
                        genre=str(updated.get("genre") or "pop"),
                        key=str(updated.get("key") or "C"),
                        mode=str(updated.get("mode") or "minor"),
                        mood=str(updated.get("mood") or ""),
                        seed=eff_seed,
                    )
                except Exception:
                    kept_chords = [
                        cm for cm in existing_chords
                        if isinstance(cm, dict) and 1 <= int(cm.get("bar", 1)) <= new_total
                    ]
                    if kept_chords:
                        updated["chord_map"] = kept_chords
            elif existing_chords:
                kept_chords = [
                    cm for cm in existing_chords
                    if isinstance(cm, dict) and 1 <= int(cm.get("bar", 1)) <= new_total
                ]
                if kept_chords:
                    updated["chord_map"] = kept_chords

    validated = ScorePlanV1.model_validate(updated)
    return validated.to_schema_dict()


_PROMPT_BPM_RE = re.compile(r"\b(\d{2,3})\s*bpm\b", re.IGNORECASE)
_PROMPT_KEY_MODE_RE = re.compile(
    r"(?:\bin\s+)?\b([A-G](?:#|b)?)\s+(major|minor|dorian|mixolydian|phrygian|lydian|locrian)\b",
    re.IGNORECASE,
)
_PROMPT_KEY_SHORT_MINOR_RE = re.compile(r"\bin\s+([A-G](?:#|b)?)m\b")
_PROMPT_KEY_ONLY_RE = re.compile(r"\bin\s+([A-G](?:#|b)?)\b")

_PROMPT_INSTRUMENT_OVERRIDES: Tuple[Tuple[str, str, str, Optional[str]], ...] = (
    # (prompt_phrase, role, canonical_instrument, optional_pattern_hint)
    ("clavinet", "keys", "clavinet", "pfunk_skank"),
    ("wurlitzer", "keys", "wurlitzer", "rhodes_extended_pads"),
    ("rhodes", "keys", "rhodes", "rhodes_extended_pads"),
    ("electric piano", "keys", "rhodes", "rhodes_extended_pads"),
    ("wah guitar", "keys", "wah_guitar", "wah_funk_guitar"),
    ("wah rhythm", "keys", "wah_guitar", "wah_funk_guitar"),
    ("brass stabs", "pad", "brass_stabs", "brass_funk_stabs"),
    ("brass", "pad", "brass_stabs", "brass_funk_stabs"),
    ("horns", "pad", "brass_stabs", "brass_funk_stabs"),
    ("hammond", "keys", "organ", None),
    ("organ", "keys", "organ", None),
    ("piano", "keys", "piano", None),
    ("moog lead", "lead", "moog_lead", "pfunk_synth_lead"),
    ("talkbox", "lead", "moog_lead", "pfunk_synth_lead"),
    ("talk box", "lead", "moog_lead", "pfunk_synth_lead"),
    ("sine whistle", "lead", "sine_whistle", "smooth_whistle_lead"),
    ("whistle", "lead", "sine_whistle", "smooth_whistle_lead"),
    ("flute", "lead", "flute", "smooth_whistle_lead"),
    ("whine", "lead", "whine_lead", "portamento_whine_lead"),
    ("saxophone", "lead", "tenor_sax", None),
    ("sax", "lead", "tenor_sax", None),
    ("trumpet", "lead", "trumpet", None),
    ("slap bass", "bass", "slap_bass", None),
    ("moog bass", "bass", "moog_bass", "bouncy_moog_funk_bass"),
    ("moog sub", "bass", "moog_bass", "bouncy_moog_funk_bass"),
    ("upright bass", "bass", "upright_bass", None),
    ("synth bass", "bass", "synth_bass", None),
)


def _normalize_archetype_mode(raw_scale: str) -> Optional[str]:
    tok = re.sub(r"[^a-z0-9]+", "_", str(raw_scale or "").strip().lower()).strip("_")
    if not tok:
        return None
    if tok in _VALID_SCALE_MODES:
        return tok
    if "dorian" in tok:
        return "dorian"
    if "mixolydian" in tok:
        return "mixolydian"
    if "phrygian" in tok:
        return "phrygian"
    if "lydian" in tok:
        return "lydian"
    if "locrian" in tok:
        return "locrian"
    if "major" in tok:
        return "major"
    if "minor" in tok:
        return "minor"
    return None


def _extract_explicit_prompt_overrides(prompt: str) -> Dict[str, Any]:
    """Detect explicit BPM, key, mode, and instrument overrides written in a user's prompt."""
    text = str(prompt or "").strip()
    out: Dict[str, Any] = {
        "bpm": None,
        "key": None,
        "mode": None,
        "role_instruments": {},
    }
    if not text:
        return out

    m_bpm = _PROMPT_BPM_RE.search(text)
    if m_bpm:
        cand_bpm = int(m_bpm.group(1))
        if 30 <= cand_bpm <= 220:
            out["bpm"] = float(cand_bpm)

    m_km = _PROMPT_KEY_MODE_RE.search(text)
    if m_km:
        k_clean, m_clean = _parse_key_and_mode_override(m_km.group(1), m_km.group(2))
        out["key"] = k_clean
        out["mode"] = m_clean
    else:
        m_sm = _PROMPT_KEY_SHORT_MINOR_RE.search(text)
        if m_sm:
            k_clean, _ = _parse_key_and_mode_override(m_sm.group(1), "minor")
            out["key"] = k_clean
            out["mode"] = "minor"
        else:
            m_k = _PROMPT_KEY_ONLY_RE.search(text)
            if m_k:
                k_clean, _ = _parse_key_and_mode_override(m_k.group(1), "")
                out["key"] = k_clean

    low = f" {re.sub(r'[^a-z0-9#]+', ' ', text.lower()).strip()} "
    role_map: Dict[str, Tuple[str, Optional[str]]] = {}
    for phrase, role, inst, hint in _PROMPT_INSTRUMENT_OVERRIDES:
        if f" {phrase} " in low and role not in role_map:
            role_map[role] = (inst, hint)
    out["role_instruments"] = role_map
    return out


def apply_archetype_to_plan(
    plan: Dict[str, Any],
    archetype: Optional[Any],
    *,
    prompt: str = "",
    explicit_bpm: int = 0,
    explicit_key: str = "",
    explicit_mode: str = "",
    explicit_seed: Optional[int] = None,
    variation_seed: Optional[int] = None,
) -> Dict[str, Any]:
    """Overlay a selected ``GenreArchetypeV1`` onto a validated ``ScorePlanV1`` dict.

    Applies the archetype's key, mode, BPM feel, role instruments, and ``pattern_hint``s
    while ALWAYS letting explicit user UI/prompt overrides (BPM, key, mode, instruments, seed) win.
    """
    if archetype is None:
        return plan

    updated = copy.deepcopy(plan)
    prompt_ovr = _extract_explicit_prompt_overrides(prompt)
    ui_key, ui_mode = _parse_key_and_mode_override(explicit_key, explicit_mode)

    orig_key = str(updated.get("key") or "C")
    orig_mode = str(updated.get("mode") or "minor")

    # 1. BPM: explicit UI > explicit prompt > archetype default_bpm
    if explicit_bpm and 30 <= int(explicit_bpm) <= 220:
        updated["bpm"] = float(explicit_bpm)
    elif prompt_ovr["bpm"] is not None:
        updated["bpm"] = float(prompt_ovr["bpm"])
    else:
        arch_bpm = getattr(archetype, "default_bpm", None)
        if isinstance(arch_bpm, (int, float)) and not isinstance(arch_bpm, bool) and 30 <= float(arch_bpm) <= 220:
            updated["bpm"] = float(arch_bpm)

    # 2. Key & Mode: explicit UI > explicit prompt > archetype preferred_keys / primary_scale
    resolved_key = ui_key or prompt_ovr.get("key")
    if resolved_key:
        updated["key"] = resolved_key
    else:
        pref_keys = list(getattr(archetype, "preferred_keys", None) or [])
        for raw_k in pref_keys:
            pk, _ = _parse_key_and_mode_override(str(raw_k), "")
            if pk:
                updated["key"] = pk
                break

    resolved_mode = ui_mode or prompt_ovr.get("mode")
    if resolved_mode:
        updated["mode"] = resolved_mode
    else:
        arch_mode = _normalize_archetype_mode(str(getattr(archetype, "primary_scale", "") or ""))
        if arch_mode:
            updated["mode"] = arch_mode

    # 3. Seed: explicit seed > fresh variation_seed
    if explicit_seed is not None:
        updated["seed"] = int(explicit_seed)
    elif variation_seed is not None:
        updated["seed"] = int(variation_seed)

    # 4. Record archetype tag cleanly inside frozen ScorePlanV1 ``influences``
    arch_id = str(getattr(archetype, "id", "") or "").strip()
    if arch_id:
        existing_infs = [
            str(x)
            for x in (updated.get("influences") or [])
            if str(x or "").strip() and not str(x).strip().lower().startswith("archetype:")
        ]
        existing_infs.append(f"archetype:{arch_id}")
        updated["influences"] = existing_infs

    # 5. Apply archetype role_instruments + pattern_hints while letting explicit prompt instruments win
    arch_insts: Dict[str, str] = dict(getattr(archetype, "role_instruments", None) or {})
    arch_hints: Dict[str, str] = dict(getattr(archetype, "pattern_hints", None) or {})
    prompt_role_insts: Dict[str, Tuple[str, Optional[str]]] = dict(prompt_ovr.get("role_instruments") or {})

    tracks: List[Dict[str, Any]] = [
        tr for tr in (updated.get("tracks") or []) if isinstance(tr, dict)
    ]

    def _find_track_by_role(target_role: str) -> Optional[Dict[str, Any]]:
        for tr in tracks:
            if str(tr.get("role", "")).strip().lower() == target_role:
                return tr
        return None

    def _default_octave_for(role_name: str, inst_name: str, hint_name: Optional[str]) -> Optional[int]:
        if role_name == "drums":
            return None
        if role_name == "bass":
            return 2
        tok = f"{inst_name} {hint_name or ''}".lower()
        if role_name == "lead":
            if any(k in tok for k in ("whine", "whistle", "flute")):
                return 5
            return 4
        if role_name in ("keys", "pad", "strings"):
            if any(k in tok for k in ("clavinet", "wah", "brass")):
                return 4
            return 3
        return None

    for core_role in ("drums", "bass", "keys", "lead"):
        prompt_choice = prompt_role_insts.get(core_role)
        if prompt_choice is not None:
            target_inst, target_hint = prompt_choice
            if target_hint is None:
                target_hint = arch_hints.get(core_role)
        else:
            target_inst = arch_insts.get(core_role)
            target_hint = arch_hints.get(core_role)

        if not target_inst and not target_hint:
            continue

        existing_tr = _find_track_by_role(core_role)
        if existing_tr is not None:
            if target_inst:
                existing_tr["instrument"] = str(target_inst)
            if target_hint:
                existing_tr["pattern_hint"] = str(target_hint)
            eff_oct = _default_octave_for(core_role, str(existing_tr.get("instrument") or ""), target_hint)
            if eff_oct is not None and core_role == "lead":
                existing_tr["octave"] = eff_oct
        elif target_inst:
            new_tr: Dict[str, Any] = {
                "role": core_role,
                "instrument": str(target_inst),
                "density": 0.76 if core_role in ("drums", "bass") else 0.68,
            }
            if target_hint:
                new_tr["pattern_hint"] = str(target_hint)
            eff_oct = _default_octave_for(core_role, str(target_inst), target_hint)
            if eff_oct is not None:
                new_tr["octave"] = eff_oct
            tracks.append(new_tr)

    # 5b. Deduplicate extra role="lead" tracks down to archetype.max_lead_tracks (default 1)
    # unless the user's prompt explicitly asks for a duet / two leads!
    prompt_low = str(prompt or updated.get("prompt") or "").lower()
    wants_duet = any(
        kw in prompt_low
        for kw in ("duet", "two leads", "2 leads", "trading solos", "two voices")
    )
    max_leads_raw = getattr(archetype, "max_lead_tracks", 1)
    max_leads = max(1, int(max_leads_raw)) if isinstance(max_leads_raw, int) and not isinstance(max_leads_raw, bool) else 1
    if not wants_duet:
        deduped_tracks: List[Dict[str, Any]] = []
        lead_seen = 0
        for tr in tracks:
            if str(tr.get("role", "")).strip().lower() == "lead":
                if lead_seen >= max_leads:
                    continue
                lead_seen += 1
            deduped_tracks.append(tr)
        tracks = deduped_tracks

    # Secondary archetype palette layers (e.g. ``guitar: wah_guitar``, ``brass: brass_stabs``)
    # mapped strictly onto frozen ScorePlanV1 roles (``keys`` / ``pad`` / ``strings``)
    _SECONDARY_ROLE_MAP = {
        "guitar": "keys",
        "brass": "pad",
        "pad": "pad",
        "strings": "strings",
    }
    track_source_role: Dict[int, str] = {}
    for extra_role, schema_role in _SECONDARY_ROLE_MAP.items():
        if extra_role not in arch_insts and extra_role not in prompt_role_insts:
            continue
        if extra_role in prompt_role_insts:
            extra_inst, extra_hint = prompt_role_insts[extra_role]
        else:
            extra_inst = arch_insts.get(extra_role)
            extra_hint = arch_hints.get(extra_role)
        if not extra_inst:
            continue
        inst_norm = re.sub(r"[^a-z0-9]+", "_", str(extra_inst).lower()).strip("_")
        existing_extra = next(
            (
                tr
                for tr in tracks
                if re.sub(r"[^a-z0-9]+", "_", str(tr.get("instrument", "")).lower()).strip("_") == inst_norm
            ),
            None,
        )
        if existing_extra is not None:
            track_source_role[id(existing_extra)] = extra_role
            continue
        extra_tr: Dict[str, Any] = {
            "role": schema_role,
            "instrument": str(extra_inst),
            "octave": _default_octave_for(schema_role, str(extra_inst), extra_hint) or 4,
            "density": 0.64,
        }
        if extra_hint:
            extra_tr["pattern_hint"] = str(extra_hint)
        tracks.append(extra_tr)
        track_source_role[id(extra_tr)] = extra_role

    # 5c. Apply declarative archetype section_activation cleanly across all sections!
    sections_list = [s for s in (updated.get("sections") or []) if isinstance(s, dict)]
    arch_sec_act_raw = getattr(archetype, "section_activation", None)
    arch_sec_act: Dict[str, List[str]] = (
        {str(k).strip().lower(): [str(v).strip().lower() for v in vals] for k, vals in arch_sec_act_raw.items() if isinstance(vals, (list, tuple))}
        if isinstance(arch_sec_act_raw, dict)
        else {}
    )
    if arch_sec_act and sections_list:
        for tr in tracks:
            tr_role = str(tr.get("role", "")).strip().lower()
            tr_inst = re.sub(r"[^a-z0-9]+", "_", str(tr.get("instrument", "")).lower()).strip("_")
            src_role = track_source_role.get(id(tr), "")
            if not src_role and tr_inst in ("wah_guitar", "wah_rhythm_guitar", "funk_guitar"):
                src_role = "guitar"
            elif not src_role and tr_inst in ("brass_stabs", "synth_brass", "funk_brass"):
                src_role = "brass"
            active_tokens: Optional[List[str]] = None
            for cand_key in (src_role, tr_inst, tr_role):
                if cand_key and cand_key in arch_sec_act:
                    active_tokens = arch_sec_act[cand_key]
                    break
            if active_tokens is None:
                continue
            active_set = set(active_tokens)
            acts: List[Dict[str, Any]] = []
            for sec in sections_list:
                s_name = str(sec.get("name") or "")
                s_type = str(sec.get("type") or "verse").strip().lower()
                eff_type = (
                    "solo"
                    if ("solo" in s_name.lower() and s_type in ("verse", "bridge", "variation", "solo"))
                    else s_type
                )
                is_act = (
                    eff_type in active_set
                    or s_type in active_set
                    or s_name.strip().lower() in active_set
                )
                acts.append({"section": s_name, "active": is_act})
            tr["activation"] = acts

    updated["tracks"] = tracks

    # 6. Refresh chord_map cleanly when key/mode changed or archetype defines custom section_cycles
    key_or_mode_changed = (
        str(updated.get("key") or "") != orig_key or str(updated.get("mode") or "") != orig_mode
    )
    arch_cycles = getattr(archetype, "section_cycles", None) or {}
    if sections_list and (key_or_mode_changed or arch_cycles):
        try:
            from ..genre_pack_adapter import get_runtime_spec

            eff_genre = str(updated.get("genre") or getattr(archetype, "genre_id", "") or "pop")
            arch_spec = get_runtime_spec(eff_genre, archetype=archetype)
            raw_seed = updated.get("seed")
            eff_seed = (
                int(raw_seed)
                if isinstance(raw_seed, (int, float)) and not isinstance(raw_seed, bool)
                else 20260401
            )
            updated["chord_map"] = _expand_chord_map_for_sections(
                sections=sections_list,
                genre=eff_genre,
                key=str(updated.get("key") or "C"),
                mode=str(updated.get("mode") or "minor"),
                mood=str(updated.get("mood") or ""),
                seed=eff_seed,
                runtime_spec=arch_spec,
            )
        except Exception:
            pass

    validated = ScorePlanV1.model_validate(updated)
    return validated.to_schema_dict()


def _fallback_dynamic_tension_curve(sections: List[Dict[str, Any]], *, min_std: float = 0.08) -> List[float]:
    """Local fallback synthesizing a bar-indexed tension curve with ``std >= min_std``."""
    base_by_type = {
        "intro": 0.28,
        "verse": 0.50,
        "pre_chorus": 0.74,
        "chorus": 0.88,
        "drop": 0.92,
        "bridge": 0.62,
        "breakdown": 0.40,
        "outro": 0.26,
    }
    curve: List[float] = []
    for sec in sections:
        bars = max(1, int(sec.get("bars", 4)))
        s_type = str(sec.get("type") or "verse").strip().lower()
        s_name = str(sec.get("name") or "").strip().lower()
        raw_t = sec.get("tension")
        base_t = (
            float(raw_t)
            if isinstance(raw_t, (int, float)) and not isinstance(raw_t, bool)
            else base_by_type.get(s_type, 0.55)
        )
        if "solo" in s_name:
            base_t = max(base_t, 0.82)
        for b_i in range(bars):
            frac = b_i / float(max(1, bars - 1)) if bars > 1 else 0.0
            delta = 0.08 * (frac - 0.5) if s_type not in ("outro",) else -0.10 * frac
            curve.append(round(max(0.10, min(0.98, base_t + delta)), 3))
    if not curve:
        return [0.30, 0.55, 0.85, 0.35]
    mean_v = sum(curve) / float(len(curve))
    std_v = math.sqrt(sum((x - mean_v) ** 2 for x in curve) / float(len(curve)))
    if std_v < min_std and len(curve) >= 2:
        n = len(curve)
        curve = [
            round(max(0.10, min(0.98, 0.30 + 0.60 * math.sin(math.pi * i / float(max(1, n - 1))))), 3)
            for i in range(n)
        ]
    return curve


def ensure_plan_hygiene(plan: Dict[str, Any], *, min_tension_std: float = 0.08) -> Dict[str, Any]:
    """Ensure a ScorePlanV1 dict has aligned ``duration_bars`` and a dynamic ``tension_curve``.

    Guarantees ``len(tension_curve) == duration_bars`` and ``std(tension_curve) >= min_tension_std``
    before entering the RSI fast-loop verifier so valid archetype plans never fail on missing or
    flat tension curves.
    """
    updated = copy.deepcopy(plan)
    sections = [s for s in (updated.get("sections") or []) if isinstance(s, dict)]
    if not sections:
        return ScorePlanV1.model_validate(updated).to_schema_dict()

    total_bars = sum(max(1, int(s.get("bars", 4))) for s in sections)
    updated["duration_bars"] = total_bars

    raw_tc = updated.get("tension_curve")
    needs_tc = True
    if isinstance(raw_tc, list) and len(raw_tc) == total_bars and len(raw_tc) >= 2:
        try:
            vals = [float(v) for v in raw_tc]
            mean_v = sum(vals) / float(len(vals))
            std_v = math.sqrt(sum((x - mean_v) ** 2 for x in vals) / float(len(vals)))
            if std_v >= min_tension_std:
                needs_tc = False
        except Exception:
            needs_tc = True

    if needs_tc:
        try:
            from ..agent_runtime import rsi_fast_loop as _rfl

            builder = getattr(_rfl, "build_dynamic_tension_curve", None) or getattr(
                _rfl, "_build_dynamic_tension_curve", None
            )
            if callable(builder):
                built = builder(sections, min_std=min_tension_std)
                if isinstance(built, list) and len(built) == total_bars:
                    updated["tension_curve"] = [round(max(0.0, min(1.0, float(v))), 3) for v in built]
                else:
                    updated["tension_curve"] = _fallback_dynamic_tension_curve(sections, min_std=min_tension_std)
            else:
                updated["tension_curve"] = _fallback_dynamic_tension_curve(sections, min_std=min_tension_std)
        except Exception:
            updated["tension_curve"] = _fallback_dynamic_tension_curve(sections, min_std=min_tension_std)

    return ScorePlanV1.model_validate(updated).to_schema_dict()


def _plan_fingerprint(plan: Dict[str, Any]) -> str:
    return hashlib.sha256(json.dumps(plan, sort_keys=True, separators=(",", ":")).encode("utf-8")).hexdigest()


# =============================================================================
# Slice 11 AI Co-Producer Sidecar Helpers (System Prompt, Parser & Macro Fallback)
# =============================================================================

_JSON_FENCE_EXTRACT_RE = re.compile(r"```(?:json)?\s*(\{.*\})\s*```", re.DOTALL)


def _get_builtin_ai_catalog_summary(genre: str = "") -> Dict[str, Any]:
    """Return an AI catalog summary guaranteed to include all 24 built-in Analog + Studio presets."""
    from ..instrument_catalog import InstrumentCatalog

    cat = InstrumentCatalog(auto_load=False)
    cat.seed_apollo_studio_presets(save=False)
    return cat.get_ai_catalog_summary(genre=genre, max_per_family=8)


def build_coproducer_system_prompt(
    genre: str = "",
    *,
    catalog_summary: Optional[Dict[str, Any]] = None,
) -> str:
    """Build the extended local neural planner system prompt for ScorePlanV1 + optional sidecars.

    Allows local GGUF / remote HTTP planners to emit either a bare ``score_plan_v1`` object
    OR an envelope ``{"score_plan": ..., "custom_motifs": ..., "synth_macros": ...}`` referencing
    built-in ``analog:*`` / ``studio:*`` presets and normalized 8-macro overrides.
    """
    summary = catalog_summary if isinstance(catalog_summary, dict) else _get_builtin_ai_catalog_summary(genre=genre)
    preset_lines: List[str] = []
    raw_families = summary.get("families")
    families: Dict[str, Any] = raw_families if isinstance(raw_families, dict) else {}
    for fam_name, entries in families.items():
        if not isinstance(entries, list):
            continue
        ids = [
            str(e.get("id"))
            for e in entries
            if isinstance(e, dict)
            and str(e.get("id") or "").startswith(("analog:", "studio:"))
        ]
        if ids:
            preset_lines.append(f"  {fam_name}: {', '.join(ids)}")
    catalog_block = "\n".join(preset_lines) if preset_lines else "  (use analog:* or studio:* built-in presets)"

    return (
        "You are Apollo's AI Co-Producer symbolic music planner. Return ONLY valid JSON — either a strict "
        "`score_plan_v1` object OR an envelope `{score_plan, custom_motifs?, synth_macros?}`.\n"
        "1. `score_plan` (required): strict `schema_version='score_plan_v1'` with prompt, bpm (30..220), "
        "key (A-G with optional #/b), mode, genre, sections, tracks. NEVER place `custom_motifs` or "
        "`synth_macros` inside `score_plan` itself.\n"
        "2. `custom_motifs` (optional `schema_version='custom_motifs_v1'`): compact 2-4 bar musical phrases "
        "for Lead/Bass/Keys/Pad (`motifs: [{role, bars: 1..8, events: [{beat, duration, velocity?, "
        "scale_degree? | midi_note?, octave_offset?, articulation?: normal|legato|glide|staccato|accent}]}]`).\n"
        "3. `synth_macros` (optional `schema_version='synth_macros_v1'`): per-track built-in synth preset "
        "and 8 normalized 0..1 macros (`tone, resonance, drive, attack, release, glide, breath, space`) in "
        "`tracks: [{track_ref: {index?, role?, name?}, preset: 'analog:*|studio:*', macros: {...}, source: 'ai', rationale?}]`.\n"
        f"Available built-in Apollo Synth presets:\n{catalog_block}\n"
        "Do not emit prose outside JSON."
    )


def parse_neural_coproducer_payload(
    raw_payload: Union[str, Dict[str, Any]],
    *,
    key: str = "C",
    mode: str = "minor",
    genre: str = "",
) -> Dict[str, Any]:
    """Parse local/remote neural planner output into frozen ``ScorePlanV1`` + optional sidecars.

    Cleanly supports:
    - Wrapped envelope: ``{"score_plan": {...}, "custom_motifs": {...}, "synth_macros": {...}}``
    - Flat payload with sidecar keys alongside ``score_plan_v1`` fields (strips sidecar keys
      BEFORE validating ``ScorePlanV1`` so frozen schema validation never breaks!).

    Invalid ``custom_motifs`` or ``synth_macros`` are dropped/sanitized gracefully with
    diagnostic warnings without ever failing ``ScorePlanV1`` validation.
    """
    from ..agent_runtime.daw_tools import (
        sanitize_and_validate_custom_motifs,
        sanitize_and_validate_synth_macros,
    )

    payload: Dict[str, Any]
    if isinstance(raw_payload, str):
        text = raw_payload.strip()
        fenced = _JSON_FENCE_EXTRACT_RE.search(text)
        if fenced:
            text = fenced.group(1).strip()
        decoded = json.loads(text)
        if not isinstance(decoded, dict):
            raise ValueError(f"Expected JSON object from neural planner, got {type(decoded).__name__}")
        payload = decoded
    elif isinstance(raw_payload, dict):
        payload = dict(raw_payload)
    else:
        raise ValueError(f"Unsupported neural planner payload type: {type(raw_payload).__name__}")

    raw_custom_motifs = payload.get("custom_motifs")
    raw_synth_macros = payload.get("synth_macros")

    if isinstance(payload.get("score_plan"), dict):
        plan_candidate = copy.deepcopy(payload["score_plan"])
        # Guard against nested sidecar keys accidentally placed inside score_plan
        if raw_custom_motifs is None and "custom_motifs" in plan_candidate:
            raw_custom_motifs = plan_candidate.get("custom_motifs")
        if raw_synth_macros is None and "synth_macros" in plan_candidate:
            raw_synth_macros = plan_candidate.get("synth_macros")
        plan_candidate.pop("custom_motifs", None)
        plan_candidate.pop("synth_macros", None)
    else:
        plan_candidate = copy.deepcopy(payload)
        plan_candidate.pop("custom_motifs", None)
        plan_candidate.pop("synth_macros", None)

    validated_plan = ScorePlanV1.model_validate(plan_candidate).to_schema_dict()
    plan_hash = _plan_fingerprint(validated_plan)

    eff_key = str(validated_plan.get("key") or key or "C")
    eff_mode = str(validated_plan.get("mode") or mode or "minor")
    eff_genre = str(validated_plan.get("genre") or genre or "")
    chord_symbols = [
        str(cm.get("chord"))
        for cm in (validated_plan.get("chord_map") or [])
        if isinstance(cm, dict) and cm.get("chord")
    ]

    warnings: List[str] = []
    validated_cm: Optional[Dict[str, Any]] = None
    motif_diag: Optional[Dict[str, Any]] = None
    if raw_custom_motifs is not None:
        validated_cm, motif_diag, cm_warns = sanitize_and_validate_custom_motifs(
            raw_custom_motifs,
            key=eff_key,
            mode=eff_mode,
            chord_symbols=chord_symbols,
            genre=eff_genre,
            plan_hash=plan_hash,
        )
        warnings.extend(cm_warns)

    validated_sm: Optional[Dict[str, Any]] = None
    if raw_synth_macros is not None:
        validated_sm, sm_warns = sanitize_and_validate_synth_macros(
            raw_synth_macros,
            plan_hash=plan_hash,
        )
        warnings.extend(sm_warns)

    return {
        "score_plan": validated_plan,
        "custom_motifs": validated_cm,
        "synth_macros": validated_sm,
        "motif_diagnostics": motif_diag,
        "warnings": warnings,
    }


def _clamp_unit_macro(val: float) -> float:
    clamped = max(0.0, min(1.0, float(val)))
    quantized = round(clamped, 2)
    return 0.0 if quantized == 0.0 else quantized


def _select_builtin_preset_for_track(
    role: str,
    instrument: str,
    prompt_low: str,
    genre_low: str,
) -> str:
    """Deterministically choose one of the 24 built-in ``analog:*`` / ``studio:*`` presets."""
    r = role.strip().lower()
    inst = instrument.strip().lower()
    combined = f"{inst} {prompt_low} {genre_low}"

    if r == "drums" or any(k in inst for k in ("drum", "kit", "perc", "kebero")):
        if any(k in combined for k in ("acoustic", "boom_bap", "boom bap", "rock", "jazz", "lofi", "lo-fi", "funk", "ethio")):
            if "808" not in inst and "trap" not in genre_low:
                return "studio:gm_acoustic_drum_kit"
        return "studio:gm_808_drum_kit"

    if r == "bass" or any(k in inst for k in ("bass", "808", "sub")):
        if "808" in inst or "808" in prompt_low or genre_low in ("trap", "dark_trap", "drill", "trap_soul"):
            return "studio:808_sub_glide"
        if "upright" in inst or "upright" in prompt_low or "acoustic" in inst or genre_low in ("jazz", "ethio_jazz"):
            return "studio:upright_acoustic_bass"
        if "moog" in inst or "moog" in prompt_low or genre_low in ("g_funk", "west_coast"):
            return "analog:moog_sub_bass"
        if any(k in combined for k in ("funk", "funky", "slap", "fm", "punchy", "house", "bright")):
            return "studio:fm_solid_bass"
        return "analog:moog_sub_bass"

    if r == "lead" or any(k in inst for k in ("lead", "whine", "talkbox", "flute", "washint", "whistle", "sax", "solo")):
        if "talkbox" in inst or "talkbox" in prompt_low or "talk box" in prompt_low:
            return "analog:talkbox_lead"
        if "whine" in inst or "whine" in prompt_low or "g-funk" in prompt_low or "g_funk" in genre_low or "west_coast" in genre_low:
            return "analog:gfunk_whine_lead"
        if any(k in inst for k in ("flute", "washint", "whistle")) or any(k in prompt_low for k in ("flute", "washint")) or genre_low in ("ethiopian", "ethio_jazz", "ethiopian_traditional", "eskista"):
            return "studio:airy_flute_washint"
        return "analog:classic_saw_lead"

    if r == "pad" or any(k in inst for k in ("pad", "choir", "vocal", "brass", "horn", "atmos")):
        if "brass" in inst or "horn" in inst or "brass" in prompt_low:
            if any(k in combined for k in ("synth", "poly", "g_funk", "g-funk", "funk")):
                return "analog:poly_synth_brass"
            return "studio:section_brass_horns"
        if "choir" in inst or "vocal" in inst or "choir" in prompt_low:
            return "studio:vocal_choir_pad"
        return "analog:warm_analog_pad"

    if r == "strings" or any(k in inst for k in ("string", "violin", "cello", "harp", "orch")):
        if "harp" in inst or "harp" in prompt_low:
            return "studio:concert_harp"
        if "krar" in inst or "krar" in prompt_low:
            return "studio:ethiopian_krar"
        return "studio:warm_string_ensemble"

    if r == "brass":
        if any(k in combined for k in ("synth", "poly", "g_funk", "g-funk", "funk")):
            return "analog:poly_synth_brass"
        return "studio:section_brass_horns"

    if r == "guitar" or any(k in inst for k in ("guitar", "krar")):
        if "krar" in inst or "krar" in prompt_low or genre_low in ("ethiopian", "ethio_jazz", "ethiopian_traditional", "eskista"):
            return "studio:ethiopian_krar"
        return "studio:acoustic_guitar"

    # Keys / chords default family
    if "rhodes" in inst or "rhodes" in prompt_low or "electric piano" in prompt_low or "epiano" in inst:
        return "studio:rhodes_mk1"
    if "wurli" in inst or "wurli" in prompt_low:
        return "studio:wurlitzer_200a"
    if "clav" in inst or "clav" in prompt_low:
        return "studio:clavinet_d6"
    if "bell" in inst or "bell" in prompt_low or "dx" in inst:
        return "studio:crystal_dx_bell"
    if "guitar" in inst:
        return "studio:acoustic_guitar"
    if "krar" in inst:
        return "studio:ethiopian_krar"
    if genre_low in ("lofi", "lo_fi"):
        return "analog:lofi_warm_keys"
    return "studio:rhodes_mk1"


def synthesize_default_synth_macros(
    prompt: str,
    genre: str = "",
    tracks: Optional[Sequence[Dict[str, Any]]] = None,
    *,
    plan_hash: Optional[str] = None,
) -> Dict[str, Any]:
    """Deterministic prompt-aware ``synth_macros_v1`` fallback synthesizer.

    Maps prompt timbre cues (*dusty, warm, dark, bright, silky, punchy, wide,
    spacious, wet, dry, glide, portamento, vibrato, gritty, smooth*) and genre/role
    context to bounded 0..1 macro settings and built-in ``analog:*`` / ``studio:*``
    presets, validated strictly via ``validate_synth_macros``.
    """
    from apollo_colab_kit.schemas.synth_macros import validate_synth_macros

    prompt_text = str(prompt or "").strip()
    prompt_low = prompt_text.lower()
    genre_low = normalize_genre(genre or "") if genre else ""
    cue_text = f"{prompt_low} {genre_low}"

    # Infer default track specs if caller omitted tracks
    track_list: List[Dict[str, Any]] = [dict(t) for t in (tracks or []) if isinstance(t, dict)]
    if not track_list:
        if any(k in prompt_low for k in ("rhodes", "wurlitzer", "wurli", "clavinet", "piano", "keys")):
            inst = (
                "rhodes"
                if "rhodes" in prompt_low
                else ("wurlitzer" if "wurli" in prompt_low else ("clavinet" if "clav" in prompt_low else "keys"))
            )
            track_list.append({"role": "keys", "instrument": inst, "name": inst.title()})
        if any(k in prompt_low for k in ("bass", "808", "sub", "moog bass")):
            inst = "808_bass" if "808" in prompt_low else ("moog_bass" if "moog" in prompt_low else "bass")
            track_list.append({"role": "bass", "instrument": inst, "name": "Bass"})
        if any(k in prompt_low for k in ("lead", "whine", "talkbox", "flute", "washint", "portamento", "glide")):
            inst = "whine_lead" if ("whine" in prompt_low or "g-funk" in prompt_low or "g_funk" in genre_low) else "synth_lead"
            track_list.append({"role": "lead", "instrument": inst, "name": "Lead"})
        if any(k in prompt_low for k in ("pad", "choir", "strings", "ambient", "atmos")):
            track_list.append({"role": "pad", "instrument": "warm_pad", "name": "Pad"})
        if not track_list:
            track_list = [
                {"role": "drums", "instrument": "drum_kit", "name": "Drums"},
                {"role": "bass", "instrument": "bass", "name": "Bass"},
                {"role": "keys", "instrument": "rhodes", "name": "Keys"},
                {"role": "lead", "instrument": "synth_lead", "name": "Lead"},
            ]

    # Role-specific neutral starting macros (clean studio headroom; high drive reserved for gritty/distorted cues)
    role_baselines: Dict[str, Dict[str, float]] = {
        "drums": {"tone": 0.55, "resonance": 0.22, "drive": 0.16, "attack": 0.08, "release": 0.32, "glide": 0.0, "breath": 0.10, "space": 0.18},
        "bass": {"tone": 0.45, "resonance": 0.26, "drive": 0.18, "attack": 0.12, "release": 0.36, "glide": 0.12, "breath": 0.12, "space": 0.14},
        "keys": {"tone": 0.52, "resonance": 0.22, "drive": 0.10, "attack": 0.16, "release": 0.48, "glide": 0.04, "breath": 0.24, "space": 0.32},
        "lead": {"tone": 0.54, "resonance": 0.28, "drive": 0.12, "attack": 0.14, "release": 0.44, "glide": 0.22, "breath": 0.30, "space": 0.30},
        "pad": {"tone": 0.46, "resonance": 0.24, "drive": 0.08, "attack": 0.48, "release": 0.68, "glide": 0.10, "breath": 0.38, "space": 0.52},
        "strings": {"tone": 0.50, "resonance": 0.22, "drive": 0.08, "attack": 0.42, "release": 0.62, "glide": 0.08, "breath": 0.40, "space": 0.48},
        "brass": {"tone": 0.58, "resonance": 0.30, "drive": 0.16, "attack": 0.20, "release": 0.38, "glide": 0.06, "breath": 0.34, "space": 0.28},
        "guitar": {"tone": 0.54, "resonance": 0.24, "drive": 0.10, "attack": 0.10, "release": 0.44, "glide": 0.05, "breath": 0.22, "space": 0.28},
    }

    # Timbre cue checks (deterministic keyword matching)
    has_dusty = any(k in cue_text for k in ("dusty", "lofi", "lo-fi", "lo_fi", "vintage", "tape", "vinyl", "analog"))
    has_warm = any(k in cue_text for k in ("warm", "mellow", "cozy", "late-night", "late night", "midnight", "chill"))
    has_dark = any(k in cue_text for k in ("dark", "moody", "brooding", "deep", "shadow", "sinister"))
    has_bright = any(k in cue_text for k in ("bright", "crisp", "sparkl", "glossy", "shiny", "sharp", "airy", "crystal"))
    has_silky = any(k in cue_text for k in ("silky", "smooth", "velvet", "creamy", "lush"))
    has_punchy = any(k in cue_text for k in ("punchy", "snappy", "funky", "funk", "tight", "slap", "biting"))
    has_gritty = any(k in cue_text for k in ("gritty", "dirty", "distort", "overdrive", "fuzz", "crunchy", "aggressive", "saturat", "raw"))
    has_wide = any(k in cue_text for k in ("wide", "spacious", "ethereal", "ambient", "atmospher", "dreamy", "cinematic"))
    has_wet = any(k in cue_text for k in ("wet", "drench", "cavern", "reverb", "washed"))
    has_dry = any(k in cue_text for k in ("dry", "intimate", "upfront", "close", "dead"))
    has_glide = any(k in cue_text for k in ("glide", "portamento", "slide", "whine", "whining", "g-funk", "g_funk", "west_coast", "west coast"))
    has_vibrato = any(k in cue_text for k in ("vibrato", "expressive", "breathy", "singing", "soulful", "silky"))

    matched_cues: List[str] = []
    if has_dusty:
        matched_cues.append("dusty")
    if has_warm:
        matched_cues.append("warm")
    if has_dark:
        matched_cues.append("dark")
    if has_bright:
        matched_cues.append("bright")
    if has_silky:
        matched_cues.append("silky")
    if has_punchy:
        matched_cues.append("punchy")
    if has_gritty:
        matched_cues.append("gritty")
    if has_wide:
        matched_cues.append("spacious")
    if has_wet:
        matched_cues.append("wet")
    if has_dry:
        matched_cues.append("dry")
    if has_glide:
        matched_cues.append("glide")
    if has_vibrato:
        matched_cues.append("vibrato")

    out_tracks: List[Dict[str, Any]] = []
    for idx, tr in enumerate(track_list):
        role = str(tr.get("role") or "keys").strip().lower()
        inst = str(tr.get("instrument") or role).strip()
        name = str(tr.get("name") or inst or role).strip() or role
        if role == "fx":
            continue

        preset = _select_builtin_preset_for_track(role, inst, prompt_low, genre_low)
        m = dict(role_baselines.get(role, role_baselines["keys"]))

        is_melodic_lead = role in ("lead", "pad", "strings")
        is_bass_or_lead = role in ("lead", "bass")
        is_percussive = role == "drums"

        if has_dusty:
            m["tone"] -= 0.12
            m["drive"] += 0.06
            m["breath"] += 0.10 if not is_percussive else 0.04
            m["space"] += 0.10
        if has_warm:
            m["tone"] -= 0.10
            m["resonance"] -= 0.04
            m["drive"] += 0.04
            m["release"] += 0.10
            m["space"] += 0.12
        if has_dark:
            m["tone"] -= 0.22
            m["resonance"] += 0.06
            m["space"] += 0.12
        if has_bright:
            m["tone"] += 0.24
            m["resonance"] += 0.08
            m["breath"] += 0.06
        if has_silky:
            m["tone"] -= 0.03
            m["attack"] += 0.04 if not is_percussive else 0.0
            m["release"] += 0.12
            m["breath"] += 0.16 if not is_percussive else 0.02
            if is_melodic_lead:
                m["glide"] += 0.10
        if has_punchy:
            m["attack"] -= 0.10
            m["drive"] += 0.08
            m["resonance"] += 0.14
            m["release"] -= 0.10
            m["space"] -= 0.08
        if has_gritty:
            m["drive"] += 0.35
            m["resonance"] += 0.08
        if has_wide:
            m["space"] += 0.28
            m["release"] += 0.16
            if role in ("pad", "strings", "keys"):
                m["attack"] += 0.06
        if has_wet:
            m["space"] += 0.32
            m["release"] += 0.14
        if has_dry:
            m["space"] -= 0.26
            m["release"] -= 0.10
        if has_glide and is_bass_or_lead:
            m["glide"] += 0.44 if role == "lead" else 0.30
        if has_vibrato and not is_percussive:
            m["breath"] += 0.26 if role == "lead" else 0.16

        # Strict clean-drive staging: keep warm/dusty/funk tracks musical and fuzz-free
        # unless explicit distortion keywords (`has_gritty`) were requested.
        if has_gritty:
            m["drive"] = min(m["drive"], 0.75)
        elif role in ("keys", "pad", "strings", "lead", "guitar"):
            m["drive"] = min(m["drive"], 0.24)
        else:
            m["drive"] = min(m["drive"], 0.28)

        # Bound macros musically (keep drums glide at 0.0)
        if is_percussive:
            m["glide"] = 0.0
        bounded_macros = {k: _clamp_unit_macro(v) for k, v in m.items()}

        cue_summary = ", ".join(matched_cues[:4]) if matched_cues else (genre_low or "balanced studio")
        rationale = f"Auto-shaped {role} ({cue_summary}) via {preset}"[:120]

        out_tracks.append(
            {
                "track_ref": {
                    "index": idx,
                    "role": role,
                    "name": name,
                },
                "preset": preset,
                "macros": bounded_macros,
                "source": "ai",
                "confidence": 0.68,
                "rationale": rationale,
            }
        )

    payload: Dict[str, Any] = {
        "schema_version": "synth_macros_v1",
        "tracks": out_tracks,
    }
    if plan_hash:
        payload["plan_hash"] = plan_hash

    return validate_synth_macros(payload).to_schema_dict()


_MOTIF_KEY_TO_PC: Dict[str, int] = {
    "C": 0, "B#": 0, "C#": 1, "Db": 1, "DB": 1,
    "D": 2, "D#": 3, "Eb": 3, "EB": 3,
    "E": 4, "Fb": 4, "FB": 4, "F": 5, "E#": 5,
    "F#": 6, "Gb": 6, "GB": 6, "G": 7,
    "G#": 8, "Ab": 8, "AB": 8, "A": 9,
    "A#": 10, "Bb": 10, "BB": 10, "B": 11, "Cb": 11, "CB": 11,
}


def _motif_tonic_pc(key: str) -> int:
    cleaned = str(key or "C").strip()
    if cleaned in _MOTIF_KEY_TO_PC:
        return _MOTIF_KEY_TO_PC[cleaned]
    if len(cleaned) >= 2 and cleaned[:2] in _MOTIF_KEY_TO_PC:
        return _MOTIF_KEY_TO_PC[cleaned[:2]]
    upper = cleaned.upper()
    if upper in _MOTIF_KEY_TO_PC:
        return _MOTIF_KEY_TO_PC[upper]
    if upper and upper[0] in _MOTIF_KEY_TO_PC:
        return _MOTIF_KEY_TO_PC[upper[0]]
    return 0


def _compute_dict_events_rest_ratio(events: Sequence[Dict[str, Any]], total_beats: float) -> float:
    if total_beats <= 0.0:
        return 1.0
    intervals: List[Tuple[float, float]] = []
    for ev in events:
        b = float(ev["beat"])
        d = float(ev["duration"])
        s = max(0.0, min(total_beats, b))
        e = max(s, min(total_beats, b + d))
        if e > s + 1e-6:
            intervals.append((s, e))
    if not intervals:
        return 1.0
    intervals.sort(key=lambda iv: (iv[0], iv[1]))
    merged: List[List[float]] = [[intervals[0][0], intervals[0][1]]]
    for s, e in intervals[1:]:
        if s <= merged[-1][1] + 1e-6:
            if e > merged[-1][1]:
                merged[-1][1] = e
        else:
            merged.append([s, e])
    covered = sum(e - s for s, e in merged)
    return max(0.0, 1.0 - (covered / total_beats))


def _shape_lead_events_rest_window(
    events: List[Dict[str, Any]],
    total_beats: float,
    *,
    min_rest: float,
    max_rest: float,
) -> List[Dict[str, Any]]:
    """Trim or gently elongate non-overlapping durations so lead rest ratio sits inside [min_rest, max_rest]."""
    if not events or total_beats <= 0.0:
        return events
    shaped = [dict(ev) for ev in sorted(events, key=lambda e: float(e["beat"]))]

    # First ensure non-overlapping clean phrasing
    for idx, ev in enumerate(shaped):
        b = float(ev["beat"])
        nxt_b = float(shaped[idx + 1]["beat"]) if idx + 1 < len(shaped) else total_beats
        max_dur = max(0.25, min(total_beats - b, nxt_b - b))
        ev["duration"] = round(max(0.25, min(float(ev["duration"]), max_dur)), 4)

    rest = _compute_dict_events_rest_ratio(shaped, total_beats)
    if rest < min_rest:
        cur_cov = max(0.01, 1.0 - rest)
        target_cov = max(0.30, 1.0 - min(max_rest - 0.02, min_rest + 0.04))
        scale = min(0.95, target_cov / cur_cov)
        for ev in shaped:
            ev["duration"] = round(max(0.25, float(ev["duration"]) * scale), 4)
    elif rest > max_rest:
        cur_cov = max(0.01, 1.0 - rest)
        target_cov = min(0.75, 1.0 - max(min_rest + 0.02, max_rest - 0.04))
        scale = max(1.05, target_cov / cur_cov)
        for idx, ev in enumerate(shaped):
            b = float(ev["beat"])
            nxt_b = float(shaped[idx + 1]["beat"]) if idx + 1 < len(shaped) else total_beats
            # Leave at least a 0.25-beat breath before next note unless already close
            room = max(float(ev["duration"]), min(total_beats - b, nxt_b - b - 0.25))
            new_dur = min(room, float(ev["duration"]) * scale, 2.5)
            ev["duration"] = round(max(0.25, new_dur), 4)

    return shaped


def synthesize_prompt_driven_motifs(
    prompt: str,
    genre: str,
    key: str = "C",
    mode: str = "minor",
    chord_symbols: Sequence[str] = (),
    seed: Optional[int] = None,
    plan_hash: str = "",
) -> Dict[str, Any]:
    """Deterministic prompt-driven ``custom_motifs_v1`` composer for Apollo Local.

    Deterministically seeded from ``(prompt.strip().lower(), genre, key, mode, seed)``
    so distinct prompts compose audibly & structurally distinct 2-bar / 4-bar motifs
    for ``lead``, ``bass``, and ``keys`` while responding musically to timbre, groove,
    articulation, and mood keywords. Guaranteed schema-valid, in-range, clash-free,
    and breathing-safe via ``sanitize_and_validate_custom_motifs``.
    """
    from ..agent_runtime.daw_tools import sanitize_and_validate_custom_motifs
    from apollo_colab_kit.schemas.custom_motifs import validate_custom_motifs

    prompt_raw = str(prompt or "").strip()
    prompt_norm = re.sub(r"\s+", " ", prompt_raw.lower())
    genre_norm = normalize_genre(genre or "") if genre else ""
    eff_key = str(key or "C").strip() or "C"
    eff_mode = str(mode or "minor").strip().lower() or "minor"
    seed_token = "" if seed is None else str(int(seed))

    seed_material = f"{prompt_norm}|{genre_norm}|{eff_key}|{eff_mode}|{seed_token}"
    digest = hashlib.sha256(seed_material.encode("utf-8")).digest()
    rng = random.Random(int.from_bytes(digest[:8], "big"))

    # Prompt-driven musical style cues (strictly from prompt so distinct prompts
    # in the same genre produce unmistakably distinct compositional identities)
    has_silky_glide = any(
        k in prompt_norm
        for k in ("silky", "portamento", "glide", "whine", "whining", "slide", "singing", "legato", "smooth", "velvet", "soaring")
    )
    has_chill_sparse = any(
        k in prompt_norm
        for k in ("late-night", "late night", "midnight", "chill", "dusty", "mellow", "sparse", "laid-back", "laid back", "dreamy", "lofi", "lo-fi", "warm", "ambient", "slow", "relaxed")
    )
    has_bouncy_funk = any(
        k in prompt_norm
        for k in ("bouncy", "groovy", "funky", "upbeat", "energetic", "party", "anthem", "dance", "punchy", "slap", "bright", "hyped", "driving", "club", "fast")
    )
    has_dark_moody = any(
        k in prompt_norm
        for k in ("dark", "moody", "cinematic", "brooding", "sinister", "tense", "haunting", "noir", "shadow", "melancholy", "dramatic", "ominous", "sad")
    )

    tonic_pc = _motif_tonic_pc(eff_key)
    lead_base_oct = 5 if tonic_pc <= 5 else 4
    lead_tonic_midi = (lead_base_oct + 1) * 12 + tonic_pc

    # Choose 2-bar or 4-bar phrase span based on style & prompt hash
    if has_silky_glide or has_dark_moody:
        lead_bars = 4 if (len(chord_symbols) >= 4 or rng.random() < 0.72) else 2
    elif has_chill_sparse:
        lead_bars = 4 if rng.random() < 0.60 else 2
    elif has_bouncy_funk:
        lead_bars = 2 if rng.random() < 0.65 else 4
    else:
        lead_bars = 4 if rng.random() < 0.50 else 2

    bass_bars = 2 if (has_bouncy_funk and rng.random() < 0.75) else (4 if (lead_bars == 4 and rng.random() < 0.55) else 2)
    keys_bars = lead_bars if rng.random() < 0.65 else 2

    def _clamp_vel(v: int, lo: int, hi: int) -> int:
        return max(lo, min(hi, int(v)))

    # -------------------------------------------------------------------------
    # 1. LEAD MOTIF
    # -------------------------------------------------------------------------
    lead_total_beats = float(lead_bars) * 4.0
    lead_events: List[Dict[str, Any]] = []
    lead_tags: List[str] = []

    if has_silky_glide:
        lead_tags.append("silky-glide")
    if has_chill_sparse:
        lead_tags.append("late-night-spacious")
    if has_bouncy_funk:
        lead_tags.append("bouncy-hook")
    if has_dark_moody:
        lead_tags.append("dark-tension")
    if not lead_tags:
        lead_tags.append(genre_norm or "balanced-melodic")

    if has_dark_moody and not has_bouncy_funk:
        # Descending minor-6th (5 -> 0) and short off-beat b2 tension passing tones + dramatic rests
        v_lo, v_hi = (68, 86) if has_chill_sparse else (74, 94)
        dark_rhythms_2 = [
            [(0.0, 1.25, "legato"), (2.5, 0.5, "glide" if has_silky_glide else "legato"), (3.0, 1.0, "normal"), (5.5, 0.5, "legato"), (6.0, 1.25, "normal")],
            [(0.5, 1.0, "legato"), (2.0, 1.25, "normal"), (4.5, 0.5, "glide" if has_silky_glide else "legato"), (5.0, 1.25, "legato")],
            [(0.0, 1.5, "normal"), (3.5, 0.5, "legato"), (4.0, 1.0, "accent"), (6.5, 0.5, "legato"), (7.0, 0.75, "normal")],
        ]
        dark_contours = [
            [5, "b2", 0, 2, 0],
            [5, 4, "b2", 0, 2],
            [7, 5, "b2", 0, 4],
            [4, 5, 2, "b2", 0],
        ]
        base_rhythm = list(rng.choice(dark_rhythms_2))
        contour = list(rng.choice(dark_contours))
        # Tile with variation into 4 bars when lead_bars == 4
        slots = list(base_rhythm)
        if lead_bars == 4:
            shift = rng.choice([0.0, 0.5])
            for idx_s, (bt, dur, art) in enumerate(base_rhythm):
                nb = round(bt + 8.0 + (shift if idx_s == 0 and bt == 0.0 else 0.0), 4)
                if nb + dur <= lead_total_beats - 0.5:
                    slots.append((nb, dur, art))

        for i, (bt, dur, art) in enumerate(slots):
            tok = contour[i % len(contour)]
            vel = _clamp_vel(rng.randint(v_lo, v_hi) + (6 if bt % 4.0 == 0.0 else 0), v_lo, v_hi)
            if tok == "b2" and abs(bt - round(bt)) > 1e-6 and dur <= 0.5:
                lead_events.append(
                    {
                        "beat": round(bt, 4),
                        "duration": round(dur, 4),
                        "velocity": _clamp_vel(vel - 6, v_lo, v_hi),
                        "midi_note": max(60, min(86, lead_tonic_midi + 1)),
                        "octave_offset": 0,
                        "articulation": art,
                    }
                )
            else:
                deg = 5 if tok == "b2" else int(tok)
                oct_off = 1 if (has_silky_glide and deg <= 2 and tonic_pc >= 5) else 0
                lead_events.append(
                    {
                        "beat": round(bt, 4),
                        "duration": round(dur, 4),
                        "velocity": vel,
                        "scale_degree": deg,
                        "octave_offset": oct_off,
                        "articulation": "glide" if (has_silky_glide and i % 2 == 1) else art,
                    }
                )
        lead_events = _shape_lead_events_rest_window(lead_events, lead_total_beats, min_rest=0.45, max_rest=0.60)

    elif has_silky_glide:
        # Expressive high-register lyrical legato/glide whine phrases with >=30% rest (40-55% if chill/late-night)
        v_lo, v_hi = (68, 86) if has_chill_sparse else (80, 96)
        silky_rhythms_2 = [
            [(0.0, 1.25, "glide"), (1.5, 0.75, "legato"), (2.5, 1.0, "glide"), (5.0, 1.25, "legato")],
            [(0.5, 1.0, "glide"), (2.0, 1.25, "legato"), (4.5, 1.0, "glide"), (6.0, 1.0, "legato")],
            [(0.0, 1.0, "legato"), (1.5, 1.25, "glide"), (4.0, 1.0, "glide"), (5.5, 1.0, "legato")],
            [(0.25, 1.0, "glide"), (1.75, 1.0, "legato"), (4.0, 1.25, "glide"), (6.0, 0.75, "legato")],
            [(0.0, 1.5, "glide"), (2.0, 0.75, "legato"), (4.5, 1.25, "glide"), (6.25, 0.75, "normal")],
        ]
        silky_contours = [
            [0, 6, 7, 4, 2, 0],
            [4, 6, 8, 7, 4, 2],
            [2, 4, 6, 7, 6, 4],
            [0, 4, 6, 8, 7, 6],
            [6, 7, 8, 6, 4, 2],
            [4, 7, 6, 4, 2, 0],
        ]
        base_rhythm = list(rng.choice(silky_rhythms_2))
        contour = list(rng.choice(silky_contours))
        rot = rng.randrange(len(contour))
        contour = contour[rot:] + contour[:rot]

        slots = list(base_rhythm)
        if lead_bars == 4:
            second_half = list(rng.choice(silky_rhythms_2))
            for bt, dur, art in second_half:
                nb = round(bt + 8.0, 4)
                if nb + dur <= lead_total_beats - 0.5:
                    slots.append((nb, dur, art))

        for i, (bt, dur, art) in enumerate(slots):
            deg = int(contour[i % len(contour)])
            # Lift low/mid scale degrees into singing whine register cleanly inside [60..86]
            if deg in (0, 1, 2) and (tonic_pc >= 5 or deg == 0):
                oct_off = 1
            else:
                oct_off = 0
            # Keep glide prominent on expressive transitions
            eff_art = "glide" if (art == "glide" or i % 2 == 0) else "legato"
            vel = _clamp_vel(rng.randint(v_lo, v_hi), v_lo, v_hi)
            lead_events.append(
                {
                    "beat": round(bt, 4),
                    "duration": round(dur, 4),
                    "velocity": vel,
                    "scale_degree": deg,
                    "octave_offset": oct_off,
                    "articulation": eff_art,
                }
            )
        min_r, max_r = (0.40, 0.54) if has_chill_sparse else (0.34, 0.48)
        lead_events = _shape_lead_events_rest_window(lead_events, lead_total_beats, min_rest=min_r, max_rest=max_r)

    elif has_bouncy_funk:
        # Punchy, syncopated 8th/16th accented funk/party hook
        v_lo, v_hi = (88, 108)
        bouncy_rhythms_2 = [
            [(0.0, 0.5, "accent"), (0.75, 0.25, "staccato"), (1.5, 0.5, "accent"), (2.25, 0.5, "staccato"), (4.0, 0.5, "accent"), (4.75, 0.5, "normal"), (5.5, 0.5, "staccato"), (6.5, 0.75, "accent")],
            [(0.0, 0.5, "accent"), (1.0, 0.25, "staccato"), (1.5, 0.5, "accent"), (2.5, 0.5, "normal"), (3.25, 0.25, "staccato"), (4.0, 0.75, "accent"), (5.25, 0.5, "staccato"), (6.0, 0.5, "accent")],
            [(0.25, 0.5, "accent"), (1.0, 0.5, "staccato"), (1.75, 0.5, "accent"), (2.75, 0.5, "normal"), (4.0, 0.5, "accent"), (4.75, 0.25, "staccato"), (5.5, 0.5, "accent"), (6.25, 0.75, "normal")],
            [(0.0, 0.75, "accent"), (1.25, 0.25, "staccato"), (1.75, 0.5, "accent"), (2.5, 0.5, "staccato"), (4.5, 0.5, "accent"), (5.25, 0.5, "staccato"), (6.0, 0.75, "accent")],
        ]
        bouncy_contours = [
            [0, 2, 4, 7, 6, 4, 2, 0],
            [4, 4, 6, 7, 4, 2, 4, 0],
            [0, 4, 2, 4, 6, 7, 6, 4],
            [2, 4, 7, 6, 4, 2, 0, 4],
            [7, 6, 4, 2, 4, 6, 4, 0],
        ]
        base_rhythm = list(rng.choice(bouncy_rhythms_2))
        contour = list(rng.choice(bouncy_contours))
        rot = rng.randrange(len(contour))
        contour = contour[rot:] + contour[:rot]

        slots = list(base_rhythm)
        if lead_bars == 4:
            alt_rhythm = list(rng.choice(bouncy_rhythms_2))
            for bt, dur, art in alt_rhythm:
                nb = round(bt + 8.0, 4)
                if nb + dur <= lead_total_beats - 0.25:
                    slots.append((nb, dur, art))

        for i, (bt, dur, art) in enumerate(slots):
            deg = int(contour[i % len(contour)])
            vel = _clamp_vel(rng.randint(96, v_hi) if art == "accent" else rng.randint(v_lo, 98), v_lo, v_hi)
            lead_events.append(
                {
                    "beat": round(bt, 4),
                    "duration": round(dur, 4),
                    "velocity": vel,
                    "scale_degree": deg,
                    "octave_offset": 0,
                    "articulation": art,
                }
            )
        lead_events = _shape_lead_events_rest_window(lead_events, lead_total_beats, min_rest=0.30, max_rest=0.45)

    elif has_chill_sparse:
        # Laid-back spacious syncopated motif (40-55% breathing rest), soft velocities (68-86), soulful m7/9 leaps
        v_lo, v_hi = (68, 86)
        chill_rhythms_2 = [
            [(0.5, 1.0, "legato"), (2.0, 0.75, "normal"), (4.5, 1.0, "legato"), (6.0, 1.0, "normal")],
            [(0.0, 1.0, "normal"), (2.5, 0.75, "legato"), (4.0, 1.25, "legato"), (6.25, 0.75, "normal")],
            [(0.5, 1.25, "legato"), (2.5, 0.75, "normal"), (5.0, 1.0, "legato"), (6.5, 0.75, "normal")],
            [(0.0, 0.75, "normal"), (1.5, 1.0, "legato"), (4.5, 1.25, "legato"), (6.5, 0.75, "normal")],
        ]
        chill_contours = [
            [0, 6, 4, 2, 8, 6],
            [2, 8, 6, 4, 0, 2],
            [4, 6, 8, 7, 4, 2],
            [0, 4, 6, 8, 6, 4],
        ]
        base_rhythm = list(rng.choice(chill_rhythms_2))
        contour = list(rng.choice(chill_contours))
        rot = rng.randrange(len(contour))
        contour = contour[rot:] + contour[:rot]

        slots = list(base_rhythm)
        if lead_bars == 4:
            alt_rhythm = list(rng.choice(chill_rhythms_2))
            for bt, dur, art in alt_rhythm:
                nb = round(bt + 8.0, 4)
                if nb + dur <= lead_total_beats - 0.5:
                    slots.append((nb, dur, art))

        for i, (bt, dur, art) in enumerate(slots):
            deg = int(contour[i % len(contour)])
            vel = _clamp_vel(rng.randint(v_lo, v_hi), v_lo, v_hi)
            lead_events.append(
                {
                    "beat": round(bt, 4),
                    "duration": round(dur, 4),
                    "velocity": vel,
                    "scale_degree": deg,
                    "octave_offset": 0,
                    "articulation": art,
                }
            )
        lead_events = _shape_lead_events_rest_window(lead_events, lead_total_beats, min_rest=0.42, max_rest=0.54)

    else:
        # Balanced, prompt-seeded musical lead phrase
        v_lo, v_hi = (80, 96)
        neutral_rhythms_2 = [
            [(0.0, 0.75, "normal"), (1.0, 0.75, "legato"), (2.5, 1.0, "normal"), (4.0, 0.75, "accent"), (5.5, 1.0, "legato")],
            [(0.5, 0.75, "normal"), (1.5, 0.75, "normal"), (3.0, 0.75, "accent"), (4.5, 1.0, "legato"), (6.0, 0.75, "normal")],
            [(0.0, 1.0, "accent"), (1.5, 0.5, "staccato"), (2.5, 1.0, "legato"), (4.5, 0.75, "normal"), (5.75, 1.0, "normal")],
            [(0.0, 0.5, "normal"), (1.0, 1.0, "legato"), (2.75, 0.75, "normal"), (4.0, 1.0, "accent"), (5.5, 0.75, "normal")],
        ]
        neutral_contours = [
            [0, 2, 4, 6, 4, 2],
            [4, 2, 0, 2, 4, 7],
            [2, 4, 6, 4, 2, 0],
            [0, 4, 3, 2, 4, 0],
        ]
        base_rhythm = list(rng.choice(neutral_rhythms_2))
        contour = list(rng.choice(neutral_contours))
        rot = rng.randrange(len(contour))
        contour = contour[rot:] + contour[:rot]

        slots = list(base_rhythm)
        if lead_bars == 4:
            alt_rhythm = list(rng.choice(neutral_rhythms_2))
            for bt, dur, art in alt_rhythm:
                nb = round(bt + 8.0, 4)
                if nb + dur <= lead_total_beats - 0.5:
                    slots.append((nb, dur, art))

        for i, (bt, dur, art) in enumerate(slots):
            deg = int(contour[i % len(contour)])
            vel = _clamp_vel(rng.randint(v_lo, v_hi), v_lo, v_hi)
            lead_events.append(
                {
                    "beat": round(bt, 4),
                    "duration": round(dur, 4),
                    "velocity": vel,
                    "scale_degree": deg,
                    "octave_offset": 0,
                    "articulation": art,
                }
            )
        lead_events = _shape_lead_events_rest_window(lead_events, lead_total_beats, min_rest=0.35, max_rest=0.50)

    # -------------------------------------------------------------------------
    # 2. BASS MOTIF (scale_degree=0 locks cleanly to active chord root)
    # -------------------------------------------------------------------------
    bass_total_beats = float(bass_bars) * 4.0
    bass_events: List[Dict[str, Any]] = []

    if has_bouncy_funk:
        bass_patterns_2 = [
            [(0.0, 0.5, 0, 0, "accent"), (0.75, 0.25, 0, 1, "staccato"), (1.5, 0.5, 4, 0, "staccato"), (2.25, 0.5, 6, 0, "accent"), (3.5, 0.25, 4, 0, "staccato"), (4.0, 0.5, 0, 0, "accent"), (4.75, 0.25, 7, 0, "staccato"), (5.5, 0.5, 2, 0, "normal"), (6.5, 0.5, 6, 0, "accent"), (7.25, 0.25, 4, 0, "staccato")],
            [(0.0, 0.5, 0, 0, "accent"), (1.0, 0.25, 4, 0, "staccato"), (1.5, 0.5, 0, 1, "accent"), (2.5, 0.5, 6, 0, "staccato"), (3.25, 0.5, 4, 0, "normal"), (4.0, 0.5, 0, 0, "accent"), (5.0, 0.25, 2, 0, "staccato"), (5.5, 0.5, 4, 0, "accent"), (6.75, 0.5, 6, 0, "staccato")],
            [(0.0, 0.75, 0, 0, "accent"), (1.25, 0.25, 6, 0, "staccato"), (1.75, 0.5, 4, 0, "accent"), (2.75, 0.5, 0, 1, "staccato"), (4.0, 0.5, 0, 0, "accent"), (4.75, 0.25, 4, 0, "staccato"), (5.5, 0.5, 6, 0, "accent"), (6.5, 0.5, 4, 0, "normal"), (7.5, 0.25, 2, 0, "staccato")],
        ]
        bv_lo, bv_hi = (90, 112)
    elif has_dark_moody:
        bass_patterns_2 = [
            [(0.0, 1.5, 0, 0, "legato"), (2.5, 1.0, 5, 0, "normal"), (4.0, 1.5, 0, 0, "legato"), (6.5, 1.0, 4, 0, "normal")],
            [(0.0, 1.75, 0, 0, "legato"), (3.0, 0.75, 2, 0, "normal"), (4.0, 1.5, 0, 0, "legato"), (6.0, 1.25, 5, 0, "legato")],
            [(0.0, 1.5, 0, 0, "accent"), (2.0, 1.0, 4, 0, "legato"), (4.5, 1.5, 0, 0, "legato"), (6.75, 0.75, 5, 0, "normal")],
        ]
        bv_lo, bv_hi = (78, 96)
    elif has_chill_sparse or has_silky_glide:
        slide_art = "glide" if has_silky_glide else "legato"
        bass_patterns_2 = [
            [(0.0, 1.25, 0, 0, "legato"), (2.5, 0.75, 4, 0, slide_art), (3.5, 0.5, 6, 0, "normal"), (4.0, 1.25, 0, 0, "legato"), (6.25, 0.75, 4, 0, slide_art)],
            [(0.0, 1.0, 0, 0, "legato"), (1.5, 0.75, 6, 0, slide_art), (4.0, 1.25, 0, 0, "legato"), (5.75, 0.75, 2, 0, "normal"), (6.75, 0.75, 4, 0, slide_art)],
            [(0.0, 1.5, 0, 0, "legato"), (2.75, 0.75, 4, 0, slide_art), (4.0, 1.0, 0, 0, "normal"), (6.0, 1.0, 6, 0, slide_art)],
        ]
        bv_lo, bv_hi = (72, 88)
    else:
        bass_patterns_2 = [
            [(0.0, 0.75, 0, 0, "accent"), (1.5, 0.5, 4, 0, "normal"), (2.5, 0.75, 2, 0, "normal"), (4.0, 1.0, 0, 0, "legato"), (6.0, 0.75, 6, 0, "normal")],
            [(0.0, 1.0, 0, 0, "accent"), (2.0, 0.5, 4, 0, "staccato"), (3.0, 0.75, 6, 0, "normal"), (4.0, 0.75, 0, 0, "accent"), (5.5, 0.75, 4, 0, "normal")],
            [(0.0, 0.75, 0, 0, "accent"), (1.75, 0.5, 2, 0, "normal"), (2.75, 0.75, 4, 0, "normal"), (4.0, 1.0, 0, 0, "normal"), (6.5, 0.5, 6, 0, "staccato")],
        ]
        bv_lo, bv_hi = (82, 100)

    b_base = list(rng.choice(bass_patterns_2))
    b_slots = list(b_base)
    if bass_bars == 4:
        b_second = list(rng.choice(bass_patterns_2))
        for bt, dur, deg, oct_o, art in b_second:
            nb = round(bt + 8.0, 4)
            if nb + dur <= bass_total_beats:
                b_slots.append((nb, dur, deg, oct_o, art))

    for bt, dur, deg, oct_o, art in b_slots:
        if bt >= bass_total_beats - 1e-6:
            continue
        clamped_d = round(min(dur, bass_total_beats - bt), 4)
        vel = _clamp_vel(rng.randint(bv_lo, bv_hi) + (5 if deg == 0 and bt % 4.0 == 0.0 else 0), bv_lo, bv_hi)
        bass_events.append(
            {
                "beat": round(bt, 4),
                "duration": max(0.25, clamped_d),
                "velocity": vel,
                "scale_degree": int(deg),
                "octave_offset": int(oct_o),
                "articulation": art,
            }
        )

    # -------------------------------------------------------------------------
    # 3. KEYS MOTIF (harmonic comping voicings)
    # -------------------------------------------------------------------------
    keys_total_beats = float(keys_bars) * 4.0
    keys_events: List[Dict[str, Any]] = []

    if has_bouncy_funk:
        keys_patterns_2 = [
            [(0.0, 0.5, (0, 2, 6), "accent"), (0.75, 0.25, (2, 4), "staccato"), (1.5, 0.5, (0, 4, 6), "staccato"), (2.5, 0.5, (2, 4, 6), "accent"), (4.0, 0.5, (0, 2, 4), "accent"), (5.5, 0.25, (2, 6), "staccato"), (6.25, 0.5, (0, 4, 6), "accent")],
            [(0.0, 0.5, (0, 2, 4), "accent"), (1.25, 0.25, (2, 6), "staccato"), (2.0, 0.5, (0, 4, 6), "staccato"), (3.25, 0.25, (2, 4), "staccato"), (4.0, 0.5, (0, 2, 6), "accent"), (5.25, 0.5, (2, 4, 6), "staccato"), (6.5, 0.5, (0, 4), "accent")],
            [(0.5, 0.5, (0, 2, 6), "staccato"), (1.5, 0.5, (2, 4, 6), "accent"), (2.75, 0.25, (0, 4), "staccato"), (4.5, 0.5, (0, 2, 4), "accent"), (5.5, 0.5, (2, 4, 6), "staccato"), (6.75, 0.5, (0, 4, 6), "accent")],
        ]
        kv_lo, kv_hi = (82, 100)
    elif has_dark_moody:
        keys_patterns_2 = [
            [(0.0, 1.75, (0, 2, 5), "legato"), (4.0, 1.5, (0, 4, 5), "legato"), (6.5, 1.0, (2, 5), "normal")],
            [(0.0, 2.0, (0, 2, 4), "legato"), (3.5, 0.5, (2, 5), "normal"), (4.0, 1.75, (0, 2, 5), "legato")],
        ]
        kv_lo, kv_hi = (66, 84)
    elif has_chill_sparse or has_silky_glide:
        keys_patterns_2 = [
            [(0.0, 1.5, (0, 2, 6), "legato"), (2.5, 1.0, (2, 4, 6), "normal"), (4.0, 1.5, (0, 4, 6), "legato"), (6.5, 1.0, (2, 6, 8), "normal")],
            [(0.0, 1.25, (0, 2, 4), "legato"), (2.0, 1.25, (2, 4, 6), "legato"), (4.5, 1.25, (0, 2, 6), "legato"), (6.5, 1.0, (2, 4, 8), "normal")],
            [(0.5, 1.25, (0, 2, 6), "legato"), (2.5, 1.0, (0, 4, 6), "normal"), (4.0, 1.5, (2, 4, 6), "legato"), (6.25, 1.0, (0, 2, 8), "normal")],
        ]
        kv_lo, kv_hi = (66, 82)
    else:
        keys_patterns_2 = [
            [(0.0, 1.0, (0, 2, 4), "normal"), (2.0, 0.75, (2, 4, 6), "normal"), (4.0, 1.0, (0, 2, 6), "normal"), (6.0, 0.75, (0, 4, 6), "normal")],
            [(0.0, 0.75, (0, 2, 6), "accent"), (1.5, 0.75, (2, 4), "normal"), (4.0, 1.0, (0, 2, 4), "legato"), (5.5, 0.75, (2, 4, 6), "normal")],
        ]
        kv_lo, kv_hi = (74, 90)

    k_base = list(rng.choice(keys_patterns_2))
    k_slots = list(k_base)
    if keys_bars == 4:
        k_second = list(rng.choice(keys_patterns_2))
        for bt, dur, degs, art in k_second:
            nb = round(bt + 8.0, 4)
            if nb + dur <= keys_total_beats:
                k_slots.append((nb, dur, degs, art))

    for bt, dur, degs, art in k_slots:
        if bt >= keys_total_beats - 1e-6:
            continue
        clamped_d = round(min(dur, keys_total_beats - bt), 4)
        base_vel = rng.randint(kv_lo, kv_hi)
        for v_idx, deg in enumerate(degs):
            if len(keys_events) >= 60:
                break
            vel = _clamp_vel(base_vel - v_idx * 3, kv_lo, kv_hi)
            keys_events.append(
                {
                    "beat": round(bt, 4),
                    "duration": max(0.25, clamped_d),
                    "velocity": vel,
                    "scale_degree": int(deg),
                    "octave_offset": 0,
                    "articulation": art,
                }
            )

    tag_summary = ", ".join(lead_tags[:3])
    raw_payload: Dict[str, Any] = {
        "schema_version": "custom_motifs_v1",
        "motifs": [
            {
                "role": "lead",
                "bars": lead_bars,
                "source": "ai",
                "rationale": f"Prompt-driven lead ({tag_summary}) in {eff_key} {eff_mode}"[:120],
                "events": lead_events[:64],
            },
            {
                "role": "bass",
                "bars": bass_bars,
                "source": "ai",
                "rationale": f"Prompt-driven bass ({tag_summary}) pocket"[:120],
                "events": bass_events[:64],
            },
            {
                "role": "keys",
                "bars": keys_bars,
                "source": "ai",
                "rationale": f"Prompt-driven keys ({tag_summary}) comping"[:120],
                "events": keys_events[:64],
            },
        ],
    }
    if plan_hash:
        raw_payload["plan_hash"] = plan_hash

    validated_cm, _diag, _warns = sanitize_and_validate_custom_motifs(
        raw_payload,
        key=eff_key,
        mode=eff_mode,
        chord_symbols=chord_symbols,
        genre=genre_norm,
        plan_hash=plan_hash or None,
    )
    if validated_cm is not None:
        return validated_cm
    return validate_custom_motifs(raw_payload).to_schema_dict()


class ApolloNeuralPlanner:
    """Coordinates Apollo Gemma 4 local/remote ScorePlanV1 planning for ``GenerationWorker``."""

    def __init__(
        self,
        config: Optional[NeuralPlannerConfig] = None,
        *,
        runtime_factory: Optional[Callable[[NeuralBackendConfig], NeuralRuntimeProtocol]] = None,
        server_manager: Optional[LocalLlamaServerManager] = None,
        model_storage: Optional[ModelStorageConfig] = None,
        repo_models_dir: Optional[Path] = None,
        rsi_config: Optional[RsiFastLoopConfig] = None,
    ) -> None:
        self.config = config or NeuralPlannerConfig.from_env(
            model_storage=model_storage,
            repo_models_dir=repo_models_dir,
        )
        self._runtime_factory = runtime_factory or create_neural_runtime
        self._server_manager = server_manager or LocalLlamaServerManager(self.config)
        self._rsi_config = rsi_config or RsiFastLoopConfig()
        self._archetype_lock = threading.Lock()
        self._recent_archetypes: Dict[str, List[str]] = {}
        self._variation_counter: int = 0

    def get_recent_archetypes(self, genre_id: str) -> List[str]:
        """Return a snapshot of recently used archetype IDs for *genre_id*."""
        key = normalize_genre(genre_id)
        with self._archetype_lock:
            return list(self._recent_archetypes.get(key, []))

    def reset_archetype_history(self, genre_id: Optional[str] = None) -> None:
        """Reset per-genre archetype rotation ring buffer (for one genre or all)."""
        with self._archetype_lock:
            if genre_id is None:
                self._recent_archetypes.clear()
            else:
                self._recent_archetypes.pop(normalize_genre(genre_id), None)

    def _next_variation_seed(self, genre_id: str) -> int:
        with self._archetype_lock:
            self._variation_counter += 1
            counter = self._variation_counter
        salt = sum((idx + 1) * ord(ch) for idx, ch in enumerate(genre_id))
        raw = (int(time.time() * 1000) + counter * 7919 + salt * 31) & 0x7FFFFFFF
        return raw if raw > 0 else counter

    def _resolve_canonical_genre_id(
        self,
        genre: str,
        prompt: str,
        parsed_prompt: Optional[Any],
    ) -> Optional[str]:
        from ..genre_pack_adapter import detect_genre_from_prompt, resolve_pack

        genre_clean = str(genre or "").strip()
        if genre_clean.lower() not in _AUTO_GENRE_TOKENS:
            pack = resolve_pack(genre_clean)
            if pack is not None:
                return str(pack.id)
            return normalize_genre(genre_clean)

        detected = detect_genre_from_prompt(prompt)
        if detected:
            return str(detected)

        if parsed_prompt is not None and getattr(parsed_prompt, "genre", None):
            pg = str(parsed_prompt.genre).strip()
            if pg and pg.lower() not in _AUTO_GENRE_TOKENS:
                pack = resolve_pack(pg)
                if pack is not None:
                    return str(pack.id)
                return normalize_genre(pg)
        return None

    def _select_and_record_archetype(
        self,
        genre_id: Optional[str],
        *,
        seed: int,
        prompt: str,
    ) -> Optional[Any]:
        if not genre_id:
            return None
        from ..genre_pack_adapter import list_runtime_archetypes, select_runtime_archetype

        all_archs = list_runtime_archetypes(genre_id)
        if not all_archs:
            return None
        total = len(all_archs)

        with self._archetype_lock:
            recent = list(self._recent_archetypes.get(genre_id, []))
            if total > 1 and len(recent) >= total:
                # Start a fresh cycle while preventing back-to-back repeat of the last archetype
                recent = recent[-1:]
            selected = select_runtime_archetype(
                genre_id,
                seed=seed,
                prompt=prompt,
                recent_archetype_ids=recent,
            )
            if selected is not None:
                sel_id = str(getattr(selected, "id", "") or "").strip()
                if sel_id:
                    updated_recent = [rid for rid in recent if rid != sel_id]
                    updated_recent.append(sel_id)
                    self._recent_archetypes[genre_id] = updated_recent[-max(1, total) :]
            return selected

    def apply_model_storage(
        self,
        model_storage: Any,
        *,
        repo_models_dir: Optional[Path] = None,
    ) -> Dict[str, Any]:
        """Re-resolve active GGUF path / remote endpoint from updated model_storage settings."""
        storage_cfg = (
            model_storage
            if isinstance(model_storage, ModelStorageConfig)
            else ModelStorageConfig.from_dict(model_storage if isinstance(model_storage, dict) else None)
        )
        base_mode = (
            "off"
            if self.config.mode == "off"
            else normalize_neural_planner_mode(os.getenv("APOLLO_NEURAL_PLANNER", "auto"), default="auto")
        )
        new_mode, new_model_path, new_endpoint, new_model_id = _resolve_model_storage_routing(
            base_mode,
            model_storage=storage_cfg,
            repo_models_dir=repo_models_dir,
        )
        changed = (
            new_model_path != self.config.model_path
            or new_endpoint != self.config.endpoint_url
        )
        if changed:
            self._server_manager.stop()
        self.config.mode = new_mode
        self.config.model_path = new_model_path
        self.config.endpoint_url = new_endpoint
        self.config.model_id = new_model_id
        self._server_manager.config = self.config
        return self.probe()

    def probe(self, mode_override: Optional[str] = None) -> Dict[str, Any]:
        """Report honest availability & chosen transport without starting subprocesses."""
        mode = normalize_neural_planner_mode(mode_override, default=self.config.mode)
        endpoint = (self.config.endpoint_url or "").strip() or None
        model_exists = Path(self.config.model_path).is_file()
        server_exists = Path(self.config.llama_server_bin).is_file()

        if mode == "off":
            return {
                "mode": mode,
                "ready": False,
                "transport": "disabled",
                "model_id": self.config.model_id,
                "model_exists": model_exists,
                "llama_server_exists": server_exists,
                "endpoint_url": endpoint,
                "reason": "disabled_by_config",
            }

        if endpoint and mode in ("auto", "on", "remote_http"):
            return {
                "mode": mode,
                "ready": True,
                "transport": "remote_http",
                "model_id": self.config.model_id,
                "model_exists": model_exists,
                "llama_server_exists": server_exists,
                "endpoint_url": endpoint,
                "reason": None,
            }

        if model_exists and server_exists and mode in ("auto", "on", "local_gguf"):
            return {
                "mode": mode,
                "ready": True,
                "transport": "local_llama_server",
                "model_id": self.config.model_id,
                "model_exists": True,
                "llama_server_exists": True,
                "endpoint_url": self._server_manager.chat_endpoint,
                "reason": None,
            }

        if model_exists and mode in ("auto", "on", "local_gguf"):
            # Fallback to in-process llama-cpp-python if installed
            gguf_cfg = NeuralBackendConfig(
                backend_name="apollo_local_gguf",
                transport="local_gguf",
                enabled=True,
                model_id=self.config.model_id,
                model_path=self.config.model_path,
                temperature=self.config.temperature,
                max_tokens=self.config.max_tokens,
            )
            status = self._runtime_factory(gguf_cfg).probe()
            if status.details.get("can_generate_plan"):
                return {
                    "mode": mode,
                    "ready": True,
                    "transport": "local_gguf",
                    "model_id": self.config.model_id,
                    "model_exists": True,
                    "llama_server_exists": False,
                    "endpoint_url": None,
                    "reason": None,
                }

        reason = "missing_endpoint_url" if mode == "remote_http" else (
            "model_not_found" if not model_exists else "llama_server_not_found"
        )
        return {
            "mode": mode,
            "ready": False,
            "transport": "disabled",
            "model_id": self.config.model_id,
            "model_exists": model_exists,
            "llama_server_exists": server_exists,
            "endpoint_url": endpoint,
            "reason": reason,
        }

    def plan_score(
        self,
        *,
        request_id: str,
        prompt: str,
        genre: str = "",
        bpm: int = 0,
        key: str = "",
        mode: str = "",
        duration_bars: int = 0,
        duration_seconds: Optional[float] = None,
        explicit_duration: bool = False,
        seed: Optional[int] = None,
        mode_override: Optional[str] = None,
        progress_callback: Optional[Callable[[str, float, str], None]] = None,
        fast_loop: Optional[bool] = None,
        best_of_n: Optional[int] = None,
        max_repairs: Optional[int] = None,
    ) -> NeuralPlanOutcome:
        """Generate a validated ``ScorePlanV1`` dict or cleanly fall back to ``None``."""
        probe = self.probe(mode_override=mode_override)
        effective_mode = probe["mode"]

        if not probe["ready"]:
            return NeuralPlanOutcome(
                score_plan=None,
                diagnostics={
                    "mode": effective_mode,
                    "attempted": False,
                    "used": False,
                    "fallback_used": effective_mode != "off",
                    "transport": probe["transport"],
                    "model_id": self.config.model_id,
                    "skip_reason": probe["reason"] or "unavailable",
                    "error_message": None,
                    "latency_ms": 0.0,
                },
            )

        transport = probe["transport"]
        endpoint_url = probe["endpoint_url"]

        if progress_callback:
            try:
                progress_callback("planning", 0.03, f"Planning score with Apollo Gemma 4 ({transport})...")
            except Exception:
                pass

        # Lazily boot managed llama-server if using local_llama_server transport
        if transport == "local_llama_server":
            ok, boot_err = self._server_manager.ensure_running()
            if not ok:
                return NeuralPlanOutcome(
                    score_plan=None,
                    diagnostics={
                        "mode": effective_mode,
                        "attempted": True,
                        "used": False,
                        "fallback_used": True,
                        "transport": transport,
                        "model_id": self.config.model_id,
                        "skip_reason": "llama_server_boot_failed",
                        "error_message": boot_err,
                        "latency_ms": 0.0,
                    },
                )
            endpoint_url = self._server_manager.chat_endpoint

        # Resolve effective target bars honoring prompt duration & explicit overrides (Finding #2)
        parsed_prompt = PromptParser().parse(prompt) if prompt else None
        eff_bpm = (
            float(bpm)
            if (bpm and 30 <= int(bpm) <= 220)
            else (float(parsed_prompt.bpm) if parsed_prompt is not None else 120.0)
        )
        eff_time_sig = (
            parsed_prompt.time_signature
            if parsed_prompt is not None and parsed_prompt.time_signature
            else (4, 4)
        )

        resolved_duration_bars = 0
        if duration_seconds is not None and float(duration_seconds) > 0:
            resolved_duration_bars = compute_bars_for_duration(
                float(duration_seconds),
                eff_bpm,
                eff_time_sig,
                phrase_unit_bars=4,
                min_bars=4,
                max_bars=256,
            )
        elif explicit_duration and duration_bars and int(duration_bars) >= 4:
            resolved_duration_bars = min(256, int(duration_bars))
        elif parsed_prompt is not None and parsed_prompt.has_explicit_duration:
            if parsed_prompt.duration_source == "prompt_duration" and parsed_prompt.target_duration_seconds:
                resolved_duration_bars = compute_bars_for_duration(
                    float(parsed_prompt.target_duration_seconds),
                    eff_bpm,
                    eff_time_sig,
                    phrase_unit_bars=4,
                    min_bars=4,
                    max_bars=256,
                )
            elif parsed_prompt.target_bars and int(parsed_prompt.target_bars) >= 4:
                resolved_duration_bars = min(256, int(parsed_prompt.target_bars))
        elif duration_bars and int(duration_bars) >= 4:
            resolved_duration_bars = min(256, int(duration_bars))

        # Resolve canonical genre, fresh variation seed (when seed omitted), and rotating archetype!
        genre_clean = str(genre or "").strip()
        canonical_genre_id = self._resolve_canonical_genre_id(genre_clean, prompt, parsed_prompt)
        variation_seed = (
            int(seed)
            if seed is not None
            else self._next_variation_seed(canonical_genre_id or "auto")
        )
        selected_archetype = self._select_and_record_archetype(
            canonical_genre_id,
            seed=variation_seed,
            prompt=prompt,
        )

        # Build concise prompt hint incorporating explicit UI genre/BPM/key/duration + archetype
        prompt_parts = [prompt.strip()]
        if genre_clean.lower() not in _AUTO_GENRE_TOKENS:
            prompt_parts.append(f"genre: {canonical_genre_id or normalize_genre(genre_clean)}")
        if bpm and 30 <= int(bpm) <= 220:
            prompt_parts.append(f"bpm: {int(bpm)}")
        parsed_key, parsed_mode = _parse_key_and_mode_override(key, mode)
        if parsed_key:
            prompt_parts.append(f"key: {parsed_key} {parsed_mode or ''}".strip())
        if resolved_duration_bars >= 4:
            prompt_parts.append(f"duration_bars: {resolved_duration_bars}")
        if selected_archetype is not None:
            arch_id_str = str(getattr(selected_archetype, "id", "") or "").strip()
            arch_name_str = str(getattr(selected_archetype, "name", "") or "").strip()
            arch_inst_map = getattr(selected_archetype, "role_instruments", None) or {}
            inst_summary = ", ".join(f"{r}={i}" for r, i in arch_inst_map.items())
            prompt_parts.append(f"archetype: {arch_id_str} ({arch_name_str})")
            if inst_summary:
                prompt_parts.append(f"palette: {inst_summary}")
        enriched_prompt = " | ".join(p for p in prompt_parts if p) or "instrumental groove"

        req_payload = NeuralGenerationRequest(
            request_id=request_id or "apollo-desktop",
            prompt=enriched_prompt,
            genre_hint=(
                (canonical_genre_id or normalize_genre(genre_clean))
                if genre_clean.lower() not in _AUTO_GENRE_TOKENS
                else canonical_genre_id
            ),
            bpm_hint=float(bpm) if (bpm and 30 <= int(bpm) <= 220) else None,
            key_hint=parsed_key,
            mode_hint=parsed_mode,  # type: ignore[arg-type]
            duration_bars=resolved_duration_bars if resolved_duration_bars >= 4 else None,
            seed=variation_seed,
            requested_outputs=("score_plan",),
        )

        use_fast_loop = (
            self.config.rsi_fast_loop_enabled if fast_loop is None else bool(fast_loop)
        )
        is_local_transport = transport in ("local_llama_server", "local_gguf")
        if best_of_n is not None:
            n_candidates = max(1, min(3, int(best_of_n)))
        elif self.config.rsi_best_of_n is not None:
            n_candidates = max(1, min(3, int(self.config.rsi_best_of_n)))
        elif use_fast_loop and is_local_transport:
            n_candidates = self._rsi_config.local_best_of_n
        else:
            n_candidates = 1

        effective_transport = (
            "remote_http" if transport in ("remote_http", "local_llama_server") else "local_gguf"
        )
        candidate_plans: List[Dict[str, Any]] = []
        candidate_sidecars: List[Dict[str, Any]] = []
        last_resp: Optional[NeuralGenerationResponse] = None
        total_latency_ms = 0.0
        merged_usage: Dict[str, Any] = {}
        override_err: Optional[str] = None

        for cand_idx in range(n_candidates):
            cand_req = req_payload
            cand_temp: Optional[float] = None
            if cand_idx > 0:
                cand_seed = variation_seed + cand_idx
                cand_req = req_payload.model_copy(
                    update={
                        "request_id": f"{req_payload.request_id}-cand{cand_idx}",
                        "seed": cand_seed,
                    }
                )
                cand_temp = max(float(self.config.retry_temperature), 0.15)

            resp = self._invoke_with_retry(
                transport=effective_transport,
                endpoint_url=endpoint_url,
                request=cand_req,
                temperature_override=cand_temp,
            )
            last_resp = resp
            total_latency_ms += float(resp.latency_ms or 0.0)
            for uk, uv in (resp.usage or {}).items():
                if isinstance(uv, (int, float)) and not isinstance(uv, bool):
                    merged_usage[uk] = merged_usage.get(uk, 0) + uv
                else:
                    merged_usage[uk] = uv

            if not resp.success or resp.score_plan is None:
                # Stop sampling extra candidates on transport/connection failure
                if cand_idx == 0 and resp.skip_reason != "contract_validation_failed":
                    break
                continue

            try:
                plan_dict = resp.score_plan.to_schema_dict()
                # Preserve the original clean user prompt while applying canonical P1 -> P2 -> P3 pipeline
                plan_dict["prompt"] = prompt.strip() or plan_dict.get("prompt", "music track")
                # P1: apply explicit user/UI request overrides
                plan_dict = apply_request_overrides_to_plan(
                    plan_dict,
                    genre=canonical_genre_id or genre,
                    bpm=bpm,
                    key=key,
                    mode=mode,
                    duration_bars=resolved_duration_bars,
                    time_signature=eff_time_sig if eff_time_sig != (4, 4) else None,
                    seed=seed,
                )
                # P2: apply rotating archetype palette, single-lead dedup & section activations
                if selected_archetype is not None:
                    plan_dict = apply_archetype_to_plan(
                        plan_dict,
                        selected_archetype,
                        prompt=prompt,
                        explicit_bpm=bpm,
                        explicit_key=key,
                        explicit_mode=mode,
                        explicit_seed=seed,
                        variation_seed=variation_seed,
                    )
                elif seed is None and plan_dict.get("seed") is None:
                    plan_dict["seed"] = variation_seed
                # P3: ensure plan hygiene (aligned duration_bars & dynamic tension_curve std >= 0.08)
                plan_dict = ensure_plan_hygiene(plan_dict)
                candidate_plans.append(plan_dict)
                # Capture optional sidecar custom_motifs / synth_macros from response details without polluting ScorePlanV1
                resp_details = resp.details if isinstance(resp.details, dict) else {}
                cand_cm = resp_details.get("custom_motifs")
                cand_sm = resp_details.get("synth_macros")
                raw_sidecar_src = resp_details.get("raw_payload") or resp_details.get("raw_text")
                if raw_sidecar_src is not None and (cand_cm is None or cand_sm is None):
                    try:
                        parsed_sc = parse_neural_coproducer_payload(
                            raw_sidecar_src,
                            key=str(plan_dict.get("key") or "C"),
                            mode=str(plan_dict.get("mode") or "minor"),
                            genre=str(plan_dict.get("genre") or canonical_genre_id or ""),
                        )
                        if cand_cm is None:
                            cand_cm = parsed_sc.get("custom_motifs")
                        if cand_sm is None:
                            cand_sm = parsed_sc.get("synth_macros")
                    except Exception:
                        pass
                candidate_sidecars.append(
                    {
                        "custom_motifs": cand_cm,
                        "synth_macros": cand_sm,
                    }
                )
            except Exception as exc:
                override_err = f"{type(exc).__name__}: {exc}"

        latency_ms = round(total_latency_ms, 1)
        if not candidate_plans:
            if override_err is not None:
                return NeuralPlanOutcome(
                    score_plan=None,
                    diagnostics={
                        "mode": effective_mode,
                        "attempted": True,
                        "used": False,
                        "fallback_used": True,
                        "transport": transport,
                        "model_id": (last_resp.model_id if last_resp else None) or self.config.model_id,
                        "skip_reason": "override_validation_failed",
                        "error_message": override_err,
                        "latency_ms": latency_ms,
                    },
                )
            return NeuralPlanOutcome(
                score_plan=None,
                diagnostics={
                    "mode": effective_mode,
                    "attempted": True,
                    "used": False,
                    "fallback_used": True,
                    "transport": transport,
                    "model_id": (last_resp.model_id if last_resp else None) or self.config.model_id,
                    "skip_reason": (last_resp.skip_reason if last_resp else None) or "neural_plan_failed",
                    "error_message": last_resp.error_message if last_resp else None,
                    "latency_ms": latency_ms,
                },
            )

        selected_plan = candidate_plans[0]
        verifier_diag_dict: Optional[Dict[str, Any]] = None
        rsi_meta: Optional[Dict[str, Any]] = None

        if use_fast_loop:
            try:
                from ..genre_pack_adapter import resolve_pack

                resolved_pack = resolve_pack(canonical_genre_id or str(selected_plan.get("genre") or ""))
                eff_max_repairs = (
                    int(max_repairs)
                    if max_repairs is not None
                    else (
                        int(self.config.rsi_max_repairs)
                        if self.config.rsi_max_repairs is not None
                        else self._rsi_config.local_max_repairs
                    )
                )
                locked_overrides: Dict[str, Any] = {}
                if genre_clean.lower() not in _AUTO_GENRE_TOKENS:
                    locked_overrides["genre"] = canonical_genre_id or normalize_genre(genre_clean)
                if bpm and 30 <= int(bpm) <= 220:
                    locked_overrides["bpm"] = float(bpm)
                elif selected_archetype is not None and selected_plan.get("bpm") is not None:
                    locked_overrides["bpm"] = float(selected_plan["bpm"])
                if parsed_key:
                    locked_overrides["key"] = parsed_key
                elif selected_archetype is not None and selected_plan.get("key"):
                    locked_overrides["key"] = str(selected_plan["key"])
                if parsed_mode:
                    locked_overrides["mode"] = parsed_mode
                elif selected_archetype is not None and selected_plan.get("mode"):
                    locked_overrides["mode"] = str(selected_plan["mode"])

                loop_cfg = RsiFastLoopConfig(
                    local_best_of_n=max(1, min(3, len(candidate_plans))),
                    local_max_repairs=max(0, min(2, eff_max_repairs)),
                    frontier_max_repairs=self._rsi_config.frontier_max_repairs,
                    frontier_hard_gate_only=self._rsi_config.frontier_hard_gate_only,
                    daily_usd_cap=self._rsi_config.daily_usd_cap,
                    daily_token_cap=self._rsi_config.daily_token_cap,
                )
                loop_engine = RsiFastLoopEngine(loop_cfg)
                # P4: run_plan_loop with resolved genre_pack + archetype (P5: ZERO post-loop re-apply!)
                run_kwargs: Dict[str, Any] = {
                    "provider_kind": "local",
                    "provider_id": "apollo_local",
                    "locked_overrides": locked_overrides,
                    "plan_id": req_payload.request_id,
                    "genre_pack": resolved_pack,
                }
                if selected_archetype is not None:
                    run_kwargs["archetype"] = selected_archetype
                try:
                    fast_res = loop_engine.run_plan_loop(candidate_plans, **run_kwargs)
                except TypeError:
                    run_kwargs.pop("archetype", None)
                    fast_res = loop_engine.run_plan_loop(candidate_plans, **run_kwargs)

                selected_plan = fast_res.score_plan
                evaluated_fp = _plan_fingerprint(selected_plan)
                final_diag = fast_res.diagnostic

                # P6: guarantee verifier_diag_dict always matches the exact returned plan fingerprint!
                hygiened_plan = ensure_plan_hygiene(selected_plan)
                if _plan_fingerprint(hygiened_plan) != evaluated_fp:
                    selected_plan = hygiened_plan
                    eval_kwargs: Dict[str, Any] = {
                        "genre_pack": resolved_pack,
                        "plan_id": req_payload.request_id,
                    }
                    if selected_archetype is not None:
                        eval_kwargs["archetype"] = selected_archetype
                    try:
                        _, final_diag, _ = loop_engine.evaluate_candidate(selected_plan, **eval_kwargs)
                    except TypeError:
                        eval_kwargs.pop("archetype", None)
                        _, final_diag, _ = loop_engine.evaluate_candidate(selected_plan, **eval_kwargs)

                verifier_diag_dict = final_diag.to_schema_dict()
                rsi_meta = fast_res.to_compact_dict()
            except Exception as exc:
                rsi_meta = {
                    "provider_kind": "local",
                    "repair_status": f"fast_loop_error:{type(exc).__name__}",
                    "error_message": str(exc),
                }

        # Slice 11: Validate optional sidecar custom_motifs & synth_macros cleanly into diagnostics
        # (NEVER polluting frozen selected_plan dict!)
        selected_sidecars = candidate_sidecars[0] if candidate_sidecars else {}
        if rsi_meta is not None and isinstance(rsi_meta.get("selected_candidate_index"), int):
            sel_i = rsi_meta["selected_candidate_index"]
            if 0 <= sel_i < len(candidate_sidecars):
                selected_sidecars = candidate_sidecars[sel_i]

        final_plan_hash = _plan_fingerprint(selected_plan)
        final_key = str(selected_plan.get("key") or "C")
        final_mode = str(selected_plan.get("mode") or "minor")
        final_genre = str(selected_plan.get("genre") or canonical_genre_id or genre or "")
        final_chords = [
            str(cm.get("chord"))
            for cm in (selected_plan.get("chord_map") or [])
            if isinstance(cm, dict) and cm.get("chord")
        ]

        coproducer_warnings: List[str] = []
        validated_custom_motifs: Optional[Dict[str, Any]] = None
        motif_diagnostics: Optional[Dict[str, Any]] = None
        validated_synth_macros: Optional[Dict[str, Any]] = None
        try:
            from ..agent_runtime.daw_tools import (
                sanitize_and_validate_custom_motifs,
                sanitize_and_validate_synth_macros,
            )

            raw_cm = selected_sidecars.get("custom_motifs")
            if raw_cm is not None:
                validated_custom_motifs, motif_diagnostics, cm_warns = sanitize_and_validate_custom_motifs(
                    raw_cm,
                    key=final_key,
                    mode=final_mode,
                    chord_symbols=final_chords,
                    genre=final_genre,
                    plan_hash=final_plan_hash,
                )
                coproducer_warnings.extend(cm_warns)

            raw_sm = selected_sidecars.get("synth_macros")
            if raw_sm is not None:
                validated_synth_macros, sm_warns = sanitize_and_validate_synth_macros(
                    raw_sm,
                    plan_hash=final_plan_hash,
                )
                coproducer_warnings.extend(sm_warns)
        except Exception as sc_exc:
            coproducer_warnings.append(f"sidecar validation skipped ({sc_exc})")

        # Deterministic prompt-driven custom motifs whenever local model omitted or dropped custom_motifs
        eff_prompt_for_motifs = str(prompt or selected_plan.get("prompt") or "").strip()
        if validated_custom_motifs is None and eff_prompt_for_motifs:
            try:
                synthesized_cm = synthesize_prompt_driven_motifs(
                    prompt=eff_prompt_for_motifs,
                    genre=final_genre,
                    key=final_key,
                    mode=final_mode,
                    chord_symbols=final_chords,
                    seed=variation_seed,
                    plan_hash=final_plan_hash,
                )
                validated_custom_motifs, motif_diagnostics, cm_fb_warns = sanitize_and_validate_custom_motifs(
                    synthesized_cm,
                    key=final_key,
                    mode=final_mode,
                    chord_symbols=final_chords,
                    genre=final_genre,
                    plan_hash=final_plan_hash,
                )
                coproducer_warnings.extend(cm_fb_warns)
            except Exception as cm_fb_exc:
                coproducer_warnings.append(f"prompt-driven custom_motifs fallback skipped ({cm_fb_exc})")

        # Deterministic prompt-aware fallback whenever local model omitted or dropped synth_macros
        if validated_synth_macros is None:
            try:
                validated_synth_macros = synthesize_default_synth_macros(
                    prompt=prompt or str(selected_plan.get("prompt") or ""),
                    genre=final_genre,
                    tracks=selected_plan.get("tracks"),
                    plan_hash=final_plan_hash,
                )
            except Exception as fb_exc:
                coproducer_warnings.append(f"default synth_macros fallback skipped ({fb_exc})")

        diag_out: Dict[str, Any] = {
            "mode": effective_mode,
            "attempted": True,
            "used": True,
            "fallback_used": False,
            "transport": transport,
            "model_id": (last_resp.model_id if last_resp else None) or self.config.model_id,
            "skip_reason": None,
            "error_message": None,
            "latency_ms": latency_ms,
            "usage": merged_usage,
            "variation_seed": variation_seed,
        }
        if selected_archetype is not None:
            diag_out["archetype_id"] = str(getattr(selected_archetype, "id", "") or "")
            diag_out["archetype_name"] = str(getattr(selected_archetype, "name", "") or "")
        if verifier_diag_dict is not None:
            diag_out["verifier_diagnostic"] = verifier_diag_dict
        if rsi_meta is not None:
            diag_out["rsi_fast_loop"] = rsi_meta
        if validated_custom_motifs is not None:
            diag_out["custom_motifs"] = validated_custom_motifs
        if motif_diagnostics is not None:
            diag_out["motif_diagnostics"] = motif_diagnostics
        if validated_synth_macros is not None:
            diag_out["synth_macros"] = validated_synth_macros
        if coproducer_warnings:
            diag_out["coproducer_warnings"] = coproducer_warnings

        return NeuralPlanOutcome(
            score_plan=selected_plan,
            diagnostics=diag_out,
        )

    def _invoke_with_retry(
        self,
        *,
        transport: str,
        endpoint_url: Optional[str],
        request: NeuralGenerationRequest,
        temperature_override: Optional[float] = None,
    ) -> NeuralGenerationResponse:
        primary_cfg = NeuralBackendConfig(
            backend_name="apollo_gemma4_desktop",
            transport=transport,  # type: ignore[arg-type]
            enabled=True,
            model_id=self.config.model_id,
            model_path=self.config.model_path if transport == "local_gguf" else None,
            endpoint_url=endpoint_url if transport == "remote_http" else None,
            api_key_env=self.config.api_key_env,
            temperature=(
                float(temperature_override)
                if temperature_override is not None
                else self.config.temperature
            ),
            max_tokens=self.config.max_tokens,
            timeout_seconds=self.config.request_timeout_seconds,
        )
        runtime = self._runtime_factory(primary_cfg)
        resp = runtime.generate_plan(request)
        if resp.success and resp.score_plan is not None:
            return resp
        # Retry once with slight temperature jitter only on schema/validation failure (not connection errors)
        if resp.skip_reason == "contract_validation_failed":
            retry_cfg = primary_cfg.model_copy(update={"temperature": self.config.retry_temperature})
            retry_req = request.model_copy(update={"request_id": f"{request.request_id}-retry"})
            return self._runtime_factory(retry_cfg).generate_plan(retry_req)
        return resp

    def shutdown(self) -> None:
        """Stop any managed local ``llama-server`` subprocess."""
        self._server_manager.stop()


__all__ = [
    "NeuralPlannerConfig",
    "NeuralPlanOutcome",
    "LocalLlamaServerManager",
    "ApolloNeuralPlanner",
    "normalize_neural_planner_mode",
    "scale_score_plan_sections",
    "apply_request_overrides_to_plan",
    "apply_archetype_to_plan",
    "ensure_plan_hygiene",
    "build_coproducer_system_prompt",
    "parse_neural_coproducer_payload",
    "synthesize_default_synth_macros",
    "synthesize_prompt_driven_motifs",
]
