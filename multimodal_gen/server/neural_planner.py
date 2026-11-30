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


def scale_score_plan_sections(
    sections: List[Dict[str, Any]],
    target_bars: int,
    *,
    phrase_unit_bars: int = 4,
) -> Tuple[List[Dict[str, Any]], Dict[str, str]]:
    """Scale a ScorePlanV1 section list cleanly up to 256 bars on 4-bar phrase units.

    Returns ``(scaled_sections, clone_source_map)`` where ``clone_source_map`` maps
    any newly added repeated section name to the original section name it cloned
    so track activation flags remain consistent across full-length songs.
    """
    if not sections:
        return [], {}

    target = max(4, min(256, int(target_bars)))
    unit = max(1, int(phrase_unit_bars))
    work = [copy.deepcopy(s) for s in sections if isinstance(s, dict)]
    if not work:
        return [], {}

    cur_total = sum(max(1, int(s.get("bars", 4))) for s in work)
    if cur_total == target:
        return work, {}

    clone_source_map: Dict[str, str] = {}
    used_names: Dict[str, int] = {}

    def _register_name(name: str) -> str:
        clean = str(name or "Section").strip() or "Section"
        if clean not in used_names:
            used_names[clean] = 1
            return clean
        idx = used_names[clean] + 1
        while f"{clean} {idx}" in used_names:
            idx += 1
        used_names[clean] = idx
        new_name = f"{clean} {idx}"
        used_names[new_name] = 1
        return new_name

    for sec in work:
        _register_name(str(sec.get("name", "Section")))

    # Separate leading intro & trailing outro when expanding for multi-minute songs
    has_intro = len(work) > 1 and str(work[0].get("type", "")).lower() == "intro"
    has_outro = len(work) > 1 and str(work[-1].get("type", "")).lower() == "outro"

    intro_sec = work[0] if has_intro else None
    outro_sec = work[-1] if has_outro else None
    body_secs = work[1 if has_intro else 0 : (-1 if has_outro else len(work))]
    if not body_secs:
        body_secs = list(work)
        intro_sec = None
        outro_sec = None

    if target > cur_total:
        if intro_sec is not None:
            intro_sec["bars"] = 8 if target >= 64 else max(unit, int(intro_sec.get("bars", 4)))
        if outro_sec is not None:
            outro_sec["bars"] = 8 if target >= 64 else max(unit, int(outro_sec.get("bars", 4)))

        # Build reusable body cycle templates (verse / pre_chorus / chorus / drop / bridge)
        def _find_by_types(types: Tuple[str, ...]) -> Optional[Dict[str, Any]]:
            for sec in body_secs:
                if str(sec.get("type", "")).lower() in types:
                    return sec
            return None

        verse_tmpl = _find_by_types(("verse",)) or body_secs[0]
        pre_tmpl = _find_by_types(("pre_chorus",))
        climax_tmpl = _find_by_types(("chorus", "drop")) or body_secs[-1]
        bridge_tmpl = _find_by_types(("bridge", "breakdown"))

        def _clone_sec(src: Dict[str, Any], bars: int, override_type: Optional[str] = None) -> Dict[str, Any]:
            orig_name = str(src.get("name", "Section"))
            cloned = copy.deepcopy(src)
            if override_type is not None:
                cloned["type"] = override_type
                base_label = override_type.replace("_", " ").title()
            else:
                base_label = orig_name
            new_name = _register_name(base_label)
            cloned["name"] = new_name
            cloned["bars"] = max(unit, bars)
            clone_source_map[new_name] = orig_name
            return cloned

        def _assembled_bars() -> int:
            total = sum(int(s.get("bars", 4)) for s in body_secs)
            if intro_sec is not None:
                total += int(intro_sec.get("bars", 4))
            if outro_sec is not None:
                total += int(outro_sec.get("bars", 4))
            return total

        # Expand form cleanly with additional song cycles before stretching individual sections
        has_bridge_already = any(str(s.get("type", "")).lower() in ("bridge", "breakdown") for s in body_secs)
        max_sections = 24
        cycle_idx = 0
        while _assembled_bars() + 16 <= target and (len(body_secs) + (1 if intro_sec else 0) + (1 if outro_sec else 0)) < max_sections - 2:
            if not has_bridge_already and _assembled_bars() >= target // 2:
                bridge_src = bridge_tmpl or verse_tmpl
                body_secs.append(_clone_sec(bridge_src, 8, override_type="bridge" if bridge_tmpl is None else None))
                body_secs.append(_clone_sec(climax_tmpl, 8))
                has_bridge_already = True
            else:
                body_secs.append(_clone_sec(verse_tmpl, 8))
                if pre_tmpl is not None and _assembled_bars() + 12 <= target:
                    body_secs.append(_clone_sec(pre_tmpl, 4))
                if _assembled_bars() + 8 <= target:
                    body_secs.append(_clone_sec(climax_tmpl, 8))
            cycle_idx += 1
            if cycle_idx > 12:
                break

        assembled: List[Dict[str, Any]] = []
        if intro_sec is not None:
            assembled.append(intro_sec)
        assembled.extend(body_secs)
        if outro_sec is not None:
            assembled.append(outro_sec)

        # Snap all sections to phrase_unit_bars and distribute remaining bars evenly across body sections
        snap_unit = unit if (target % unit == 0 and target >= unit) else 1
        if snap_unit > 1:
            for sec in assembled:
                sec["bars"] = max(snap_unit, int(round(int(sec.get("bars", snap_unit)) / snap_unit)) * snap_unit)

        diff = target - sum(int(s.get("bars", 4)) for s in assembled)
        priority_indices = [
            i for i, s in enumerate(assembled)
            if str(s.get("type", "")).lower() in ("chorus", "drop", "verse")
        ] or list(range(len(assembled)))
        secondary_indices = [
            i for i, s in enumerate(assembled)
            if str(s.get("type", "")).lower() in ("bridge", "breakdown", "pre_chorus")
        ]
        ordered_indices = priority_indices + secondary_indices + [
            i for i in range(len(assembled)) if i not in priority_indices and i not in secondary_indices
        ]

        step = snap_unit if snap_unit > 1 else 1
        guard = 0
        while diff != 0 and guard < 512:
            guard += 1
            if diff >= step:
                idx = ordered_indices[(guard - 1) % len(ordered_indices)]
                assembled[idx]["bars"] = int(assembled[idx]["bars"]) + step
                diff -= step
            elif diff <= -step:
                shrunk = False
                for idx in ordered_indices:
                    if int(assembled[idx]["bars"]) - step >= step:
                        assembled[idx]["bars"] = int(assembled[idx]["bars"]) - step
                        diff += step
                        shrunk = True
                        break
                if not shrunk:
                    break
            else:
                idx = priority_indices[0]
                assembled[idx]["bars"] = max(1, int(assembled[idx]["bars"]) + diff)
                diff = 0

        return assembled, clone_source_map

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
        # If still over target because max_idx bottomed out, trim across sections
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

    # Scale sections cleanly up to 256 bars on 4-bar phrase units
    if effective_target_bars >= 4:
        sections = list(updated.get("sections") or [])
        cur_total = sum(int(s.get("bars", 0)) for s in sections if isinstance(s, dict))
        if sections and cur_total > 0 and cur_total != effective_target_bars:
            scaled_sections, clone_map = scale_score_plan_sections(
                sections,
                effective_target_bars,
                phrase_unit_bars=4,
            )
            updated["sections"] = scaled_sections
            updated["duration_bars"] = sum(int(s["bars"]) for s in scaled_sections)

            # Propagate track activation entries to cloned sections so no track goes silent
            if clone_map and isinstance(updated.get("tracks"), list):
                for tr in updated["tracks"]:
                    if not isinstance(tr, dict):
                        continue
                    activations = tr.get("activation")
                    if not isinstance(activations, list) or not activations:
                        continue
                    act_by_name = {
                        str(a.get("section", "")): bool(a.get("active", True))
                        for a in activations
                        if isinstance(a, dict) and a.get("section")
                    }
                    for new_name, orig_name in clone_map.items():
                        if new_name not in act_by_name:
                            activations.append(
                                {"section": new_name, "active": act_by_name.get(orig_name, True)}
                            )

            # Keep tension_curve aligned with section count if it originally matched sections
            if isinstance(updated.get("tension_curve"), list) and len(updated["tension_curve"]) == len(sections):
                new_curve: List[float] = []
                for s in scaled_sections:
                    t_val = s.get("tension")
                    new_curve.append(float(t_val) if t_val is not None else 0.6)
                updated["tension_curve"] = new_curve

            # Prune cue_points / chord_map entries past new total_bars when shrinking
            new_total = int(updated["duration_bars"])
            if isinstance(updated.get("cue_points"), list):
                updated["cue_points"] = [
                    cp for cp in updated["cue_points"]
                    if isinstance(cp, dict) and 1 <= int(cp.get("bar", 1)) <= new_total
                ]
            if isinstance(updated.get("chord_map"), list):
                kept_chords = [
                    cm for cm in updated["chord_map"]
                    if isinstance(cm, dict) and 1 <= int(cm.get("bar", 1)) <= new_total
                ]
                if kept_chords:
                    updated["chord_map"] = kept_chords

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
        rsi_config: Optional[RsiFastLoopConfig] = None,
    ) -> None:
        self.config = config or NeuralPlannerConfig.from_env(
            model_storage=model_storage,
            repo_models_dir=repo_models_dir,
        )
        self._runtime_factory = runtime_factory or create_neural_runtime
        self._server_manager = server_manager or LocalLlamaServerManager(self.config)
        self._rsi_config = rsi_config or RsiFastLoopConfig()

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

        # Build concise prompt hint incorporating explicit UI genre/BPM/key/duration when set
        prompt_parts = [prompt.strip()]
        genre_clean = str(genre or "").strip()
        if genre_clean.lower() not in _AUTO_GENRE_TOKENS:
            prompt_parts.append(f"genre: {normalize_genre(genre_clean)}")
        if bpm and 30 <= int(bpm) <= 220:
            prompt_parts.append(f"bpm: {int(bpm)}")
        parsed_key, parsed_mode = _parse_key_and_mode_override(key, mode)
        if parsed_key:
            prompt_parts.append(f"key: {parsed_key} {parsed_mode or ''}".strip())
        if resolved_duration_bars >= 4:
            prompt_parts.append(f"duration_bars: {resolved_duration_bars}")
        enriched_prompt = " | ".join(p for p in prompt_parts if p)

        req_payload = NeuralGenerationRequest(
            request_id=request_id or "apollo-desktop",
            prompt=enriched_prompt,
            genre_hint=normalize_genre(genre_clean) if genre_clean.lower() not in _AUTO_GENRE_TOKENS else None,
            bpm_hint=float(bpm) if (bpm and 30 <= int(bpm) <= 220) else None,
            key_hint=parsed_key,
            mode_hint=parsed_mode,  # type: ignore[arg-type]
            duration_bars=resolved_duration_bars if resolved_duration_bars >= 4 else None,
            seed=int(seed) if seed is not None else None,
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
        last_resp: Optional[NeuralGenerationResponse] = None
        total_latency_ms = 0.0
        merged_usage: Dict[str, Any] = {}
        override_err: Optional[str] = None

        for cand_idx in range(n_candidates):
            cand_req = req_payload
            cand_temp: Optional[float] = None
            if cand_idx > 0:
                cand_seed = (int(seed) + cand_idx) if seed is not None else None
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
                # Preserve the original clean user prompt while applying explicit UI overrides
                plan_dict["prompt"] = prompt.strip() or plan_dict.get("prompt", "music track")
                plan_dict = apply_request_overrides_to_plan(
                    plan_dict,
                    genre=genre,
                    bpm=bpm,
                    key=key,
                    mode=mode,
                    duration_bars=resolved_duration_bars,
                    time_signature=eff_time_sig if eff_time_sig != (4, 4) else None,
                    seed=seed,
                )
                candidate_plans.append(plan_dict)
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
                    locked_overrides["genre"] = normalize_genre(genre_clean)
                if bpm and 30 <= int(bpm) <= 220:
                    locked_overrides["bpm"] = float(bpm)
                if parsed_key:
                    locked_overrides["key"] = parsed_key
                if parsed_mode:
                    locked_overrides["mode"] = parsed_mode

                loop_cfg = RsiFastLoopConfig(
                    local_best_of_n=max(1, min(3, len(candidate_plans))),
                    local_max_repairs=max(0, min(2, eff_max_repairs)),
                    frontier_max_repairs=self._rsi_config.frontier_max_repairs,
                    frontier_hard_gate_only=self._rsi_config.frontier_hard_gate_only,
                    daily_usd_cap=self._rsi_config.daily_usd_cap,
                    daily_token_cap=self._rsi_config.daily_token_cap,
                )
                fast_res = RsiFastLoopEngine(loop_cfg).run_plan_loop(
                    candidate_plans,
                    provider_kind="local",
                    provider_id="apollo_local",
                    locked_overrides=locked_overrides,
                    plan_id=req_payload.request_id,
                )
                selected_plan = fast_res.score_plan
                if resolved_duration_bars >= 4:
                    selected_plan = apply_request_overrides_to_plan(
                        selected_plan,
                        genre=genre,
                        bpm=bpm,
                        key=key,
                        mode=mode,
                        duration_bars=resolved_duration_bars,
                        time_signature=eff_time_sig if eff_time_sig != (4, 4) else None,
                        seed=seed,
                    )
                verifier_diag_dict = fast_res.diagnostic.to_schema_dict()
                rsi_meta = fast_res.to_compact_dict()
            except Exception as exc:
                rsi_meta = {
                    "provider_kind": "local",
                    "repair_status": f"fast_loop_error:{type(exc).__name__}",
                    "error_message": str(exc),
                }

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
        }
        if verifier_diag_dict is not None:
            diag_out["verifier_diagnostic"] = verifier_diag_dict
        if rsi_meta is not None:
            diag_out["rsi_fast_loop"] = rsi_meta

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
]
