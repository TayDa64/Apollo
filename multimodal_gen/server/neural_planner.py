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
import json
import os
import subprocess
import threading
import time
import urllib.request
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Callable, Dict, List, Optional, Tuple

from ..agent_runtime.settings import (
    AgentSettingsStore,
    ModelStorageConfig,
    discover_local_models,
)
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


def apply_request_overrides_to_plan(
    plan: Dict[str, Any],
    *,
    genre: str = "",
    bpm: int = 0,
    key: str = "",
    mode: str = "",
    duration_bars: int = 0,
    seed: Optional[int] = None,
) -> Dict[str, Any]:
    """Overlay explicit user UI overrides onto a validated ScorePlanV1 dict.

    Returns a freshly validated ``ScorePlanV1`` schema dict so explicit user
    controls in JUCE (BPM, key, mode, genre, seed) are always honored.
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

    if seed is not None:
        updated["seed"] = int(seed)

    # Only override duration_bars if explicitly requested and valid
    if duration_bars and int(duration_bars) >= 4:
        target_bars = int(duration_bars)
        sections = list(updated.get("sections") or [])
        cur_total = sum(int(s.get("bars", 0)) for s in sections if isinstance(s, dict))
        if sections and cur_total > 0 and cur_total != target_bars:
            scale = target_bars / float(cur_total)
            scaled_bars = [max(1, int(round(int(s.get("bars", 4)) * scale))) for s in sections]
            diff = target_bars - sum(scaled_bars)
            # Absorb rounding delta into the largest section so total_bars matches exactly
            if diff != 0:
                max_idx = max(range(len(scaled_bars)), key=lambda i: scaled_bars[i])
                scaled_bars[max_idx] = max(1, scaled_bars[max_idx] + diff)
            for sec, b in zip(sections, scaled_bars):
                sec["bars"] = b
            updated["sections"] = sections
            updated["duration_bars"] = sum(scaled_bars)

    validated = ScorePlanV1.model_validate(updated)
    return validated.to_schema_dict()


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
    ) -> None:
        self.config = config or NeuralPlannerConfig.from_env(
            model_storage=model_storage,
            repo_models_dir=repo_models_dir,
        )
        self._runtime_factory = runtime_factory or create_neural_runtime
        self._server_manager = server_manager or LocalLlamaServerManager(self.config)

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
        seed: Optional[int] = None,
        mode_override: Optional[str] = None,
        progress_callback: Optional[Callable[[str, float, str], None]] = None,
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

        # Build concise prompt hint incorporating explicit UI genre/BPM/key when set
        prompt_parts = [prompt.strip()]
        genre_clean = str(genre or "").strip()
        if genre_clean.lower() not in _AUTO_GENRE_TOKENS:
            prompt_parts.append(f"genre: {normalize_genre(genre_clean)}")
        if bpm and 30 <= int(bpm) <= 220:
            prompt_parts.append(f"bpm: {int(bpm)}")
        parsed_key, parsed_mode = _parse_key_and_mode_override(key, mode)
        if parsed_key:
            prompt_parts.append(f"key: {parsed_key} {parsed_mode or ''}".strip())
        enriched_prompt = " | ".join(p for p in prompt_parts if p)

        req_payload = NeuralGenerationRequest(
            request_id=request_id or "apollo-desktop",
            prompt=enriched_prompt,
            genre_hint=normalize_genre(genre_clean) if genre_clean.lower() not in _AUTO_GENRE_TOKENS else None,
            bpm_hint=float(bpm) if (bpm and 30 <= int(bpm) <= 220) else None,
            key_hint=parsed_key,
            mode_hint=parsed_mode,  # type: ignore[arg-type]
            duration_bars=int(duration_bars) if (duration_bars and int(duration_bars) >= 4) else None,
            seed=int(seed) if seed is not None else None,
            requested_outputs=("score_plan",),
        )

        resp = self._invoke_with_retry(
            transport="remote_http" if transport in ("remote_http", "local_llama_server") else "local_gguf",
            endpoint_url=endpoint_url,
            request=req_payload,
        )

        latency_ms = round(float(resp.latency_ms or 0.0), 1)
        if not resp.success or resp.score_plan is None:
            return NeuralPlanOutcome(
                score_plan=None,
                diagnostics={
                    "mode": effective_mode,
                    "attempted": True,
                    "used": False,
                    "fallback_used": True,
                    "transport": transport,
                    "model_id": resp.model_id or self.config.model_id,
                    "skip_reason": resp.skip_reason or "neural_plan_failed",
                    "error_message": resp.error_message,
                    "latency_ms": latency_ms,
                },
            )

        try:
            plan_dict = resp.score_plan.to_schema_dict()
            # Preserve the original clean user prompt while applying explicit UI overrides
            plan_dict["prompt"] = prompt.strip() or plan_dict.get("prompt", "music track")
            plan_dict = apply_request_overrides_to_plan(
                plan_dict,
                genre=genre,
                bpm=bpm,
                key=key,
                mode=mode,
                duration_bars=duration_bars,
                seed=seed,
            )
        except Exception as exc:
            return NeuralPlanOutcome(
                score_plan=None,
                diagnostics={
                    "mode": effective_mode,
                    "attempted": True,
                    "used": False,
                    "fallback_used": True,
                    "transport": transport,
                    "model_id": resp.model_id or self.config.model_id,
                    "skip_reason": "override_validation_failed",
                    "error_message": f"{type(exc).__name__}: {exc}",
                    "latency_ms": latency_ms,
                },
            )

        return NeuralPlanOutcome(
            score_plan=plan_dict,
            diagnostics={
                "mode": effective_mode,
                "attempted": True,
                "used": True,
                "fallback_used": False,
                "transport": transport,
                "model_id": resp.model_id or self.config.model_id,
                "skip_reason": None,
                "error_message": None,
                "latency_ms": latency_ms,
                "usage": dict(resp.usage or {}),
            },
        )

    def _invoke_with_retry(
        self,
        *,
        transport: str,
        endpoint_url: Optional[str],
        request: NeuralGenerationRequest,
    ) -> NeuralGenerationResponse:
        primary_cfg = NeuralBackendConfig(
            backend_name="apollo_gemma4_desktop",
            transport=transport,  # type: ignore[arg-type]
            enabled=True,
            model_id=self.config.model_id,
            model_path=self.config.model_path if transport == "local_gguf" else None,
            endpoint_url=endpoint_url if transport == "remote_http" else None,
            api_key_env=self.config.api_key_env,
            temperature=self.config.temperature,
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
    "apply_request_overrides_to_plan",
]
