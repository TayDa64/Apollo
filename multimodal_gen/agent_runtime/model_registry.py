"""
Slice 6 Pillar C: Local Versioned GGUF Checkpoint Registry & 25-Turn Auto-Rollback Watchdog.

Implements Speed 3 (Slow Loop) desktop safety guardrails from Apollo's RSI Blueprint (§5.3, §5.5):
- Atomic persistence at ``~/.apollo/models/checkpoints/registry.json`` (injectable path for tests).
- Immutable semver ``CheckpointEntry`` records with SHA-256 integrity verification.
- Mandatory ``PromotionVerdictV1`` (``approved == True``) gate before promoting any GGUF checkpoint.
- Preserves the prior active checkpoint as ``previous_stable`` for 1-click manual rollback.
- Rolling 25-turn local schema watchdog (``window_size = 25``, ``max_failure_rate = 0.02``):
  computes ``failure_rate = failures / max(len(window), window_size)`` so bad rollouts early-trip
  immediately once ``failures / 25 > 0.02`` instead of bleeding 24 additional failed turns,
  automatically reverting the active pointer to ``previous_stable`` and recording an audit event.
"""

from __future__ import annotations

from dataclasses import dataclass, field
import hashlib
import json
import os
from pathlib import Path
import re
import threading
from typing import Any, Dict, List, Literal, Optional, Union

from .contracts import AGENT_RUNTIME_SCHEMA_VERSION, utc_now_iso
from .settings import resolve_agent_config_dir


CHECKPOINT_REGISTRY_SCHEMA_VERSION = "apollo_model_registry_v1"
DEFAULT_WATCHDOG_WINDOW_SIZE = 25
DEFAULT_WATCHDOG_MAX_FAILURE_RATE = 0.02

CheckpointStatus = Literal["active", "previous", "archived", "rolled_back"]
_VALID_STATUSES = frozenset({"active", "previous", "archived", "rolled_back"})
_SEMVER_RE = re.compile(r"^\d+\.\d+\.\d+(?:[-+][A-Za-z0-9.\-]+)?$")
_SHA256_RE = re.compile(r"^[0-9a-fA-F]{64}$")


class CheckpointPromotionError(ValueError):
    """Raised when a GGUF checkpoint fails promotion verdict, file, or SHA-256 checks."""


def resolve_checkpoint_registry_path(override_path: Optional[Union[Path, str]] = None) -> Path:
    """Resolve persistent storage path for the versioned GGUF checkpoint registry."""
    if override_path is not None:
        return Path(override_path).expanduser()
    env_path = os.getenv("APOLLO_CHECKPOINT_REGISTRY_PATH", "").strip()
    if env_path:
        return Path(env_path).expanduser()
    return resolve_agent_config_dir() / "models" / "checkpoints" / "registry.json"


def compute_file_sha256(file_path: Union[Path, str]) -> str:
    """Compute lowercase hexadecimal SHA-256 digest of *file_path* via 64 KiB streaming reads."""
    p = Path(file_path).expanduser()
    if not p.is_file():
        raise FileNotFoundError(f"Checkpoint file not found: {p}")
    h = hashlib.sha256()
    with p.open("rb") as fh:
        for chunk in iter(lambda: fh.read(65536), b""):
            h.update(chunk)
    return h.hexdigest().lower()


def _extract_verdict_info(verdict: Any) -> Dict[str, Any]:
    """Normalize a PromotionVerdictV1 instance or verdict dict into a structured summary."""
    if verdict is None:
        raise CheckpointPromotionError("Promotion verdict is required and cannot be None.")

    if hasattr(verdict, "model_dump"):
        raw = verdict.model_dump(mode="json")
    elif isinstance(verdict, dict):
        raw = dict(verdict)
    else:
        raw = {
            "approved": getattr(verdict, "approved", False),
            "candidate_version": getattr(verdict, "candidate_version", ""),
            "candidate_sha256": getattr(verdict, "candidate_sha256", ""),
            "baseline_version": getattr(verdict, "baseline_version", ""),
            "blocking_reasons": list(getattr(verdict, "blocking_reasons", []) or []),
            "summary_metrics": dict(getattr(verdict, "summary_metrics", {}) or {}),
            "recommended_action": getattr(verdict, "recommended_action", ""),
        }

    approved_raw = raw.get("approved")
    approved = approved_raw is True
    blocking_reasons = [str(r) for r in (raw.get("blocking_reasons") or []) if str(r).strip()]
    cand_sha = str(raw.get("candidate_sha256") or "").strip().lower()
    summary_metrics = raw.get("summary_metrics")
    clean_metrics: Dict[str, float] = {}
    if isinstance(summary_metrics, dict):
        for k, v in summary_metrics.items():
            if isinstance(v, (int, float)) and not isinstance(v, bool):
                clean_metrics[str(k)] = round(float(v), 6)

    gates_raw = raw.get("gates")
    gates_passed: Dict[str, bool] = {}
    if isinstance(gates_raw, dict):
        for gk, gv in gates_raw.items():
            if isinstance(gv, dict) and "passed" in gv:
                gates_passed[str(gk)] = bool(gv["passed"])
            elif isinstance(gv, bool):
                gates_passed[str(gk)] = gv

    return {
        "approved": approved,
        "candidate_version": str(raw.get("candidate_version") or "").strip(),
        "candidate_sha256": cand_sha,
        "baseline_version": str(raw.get("baseline_version") or "").strip(),
        "recommended_action": str(raw.get("recommended_action") or ("promote" if approved else "reject")).strip(),
        "blocking_reasons": blocking_reasons,
        "summary_metrics": clean_metrics,
        "gates_passed": gates_passed,
    }


@dataclass
class CheckpointEntry:
    """Single immutable versioned GGUF checkpoint record."""

    version: str
    gguf_path: str
    sha256: str
    base_model: str = "gemma4"
    promoted_utc: str = field(default_factory=utc_now_iso)
    verdict_approved: bool = True
    verdict_summary: Dict[str, Any] = field(default_factory=dict)
    status: str = "active"

    def __post_init__(self) -> None:
        self.version = str(self.version or "").strip()
        if not _SEMVER_RE.match(self.version):
            raise ValueError(f"Checkpoint version must be valid semver (e.g. '1.0.0'), got '{self.version}'")
        self.gguf_path = str(self.gguf_path or "").strip()
        self.sha256 = str(self.sha256 or "").strip().lower()
        self.base_model = str(self.base_model or "gemma4").strip() or "gemma4"
        self.promoted_utc = str(self.promoted_utc or "").strip() or utc_now_iso()
        self.verdict_approved = bool(self.verdict_approved)
        if not isinstance(self.verdict_summary, dict):
            self.verdict_summary = {"note": str(self.verdict_summary)}
        st = str(self.status or "archived").strip().lower()
        self.status = st if st in _VALID_STATUSES else "archived"

    def to_dict(self) -> Dict[str, Any]:
        return {
            "version": self.version,
            "gguf_path": self.gguf_path,
            "sha256": self.sha256,
            "base_model": self.base_model,
            "promoted_utc": self.promoted_utc,
            "verdict_approved": bool(self.verdict_approved),
            "verdict_summary": dict(self.verdict_summary),
            "status": self.status,
        }

    @classmethod
    def from_dict(cls, data: Dict[str, Any]) -> "CheckpointEntry":
        raw_summary = data.get("verdict_summary")
        summary_dict: Dict[str, Any] = (
            dict(raw_summary)
            if isinstance(raw_summary, dict)
            else ({"note": str(raw_summary)} if raw_summary is not None else {})
        )
        return cls(
            version=str(data.get("version", "")).strip(),
            gguf_path=str(data.get("gguf_path", "")).strip(),
            sha256=str(data.get("sha256", "")).strip().lower(),
            base_model=str(data.get("base_model", "gemma4")).strip() or "gemma4",
            promoted_utc=str(data.get("promoted_utc", "")).strip() or utc_now_iso(),
            verdict_approved=bool(data.get("verdict_approved", False)),
            verdict_summary=summary_dict,
            status=str(data.get("status", "archived")).strip().lower(),
        )


class ModelCheckpointRegistry:
    """
    Thread-safe local versioned GGUF checkpoint registry with atomic persistence
    and a rolling 25-turn local schema auto-rollback watchdog.
    """

    def __init__(
        self,
        registry_path: Optional[Union[Path, str]] = None,
        *,
        window_size: int = DEFAULT_WATCHDOG_WINDOW_SIZE,
        max_failure_rate: float = DEFAULT_WATCHDOG_MAX_FAILURE_RATE,
    ) -> None:
        self._lock = threading.RLock()
        self._path = resolve_checkpoint_registry_path(registry_path)
        self._window_size = max(1, int(window_size))
        self._max_failure_rate = max(0.0, min(1.0, float(max_failure_rate)))

        self._active_version: Optional[str] = None
        self._previous_stable_version: Optional[str] = None
        self._checkpoints: Dict[str, CheckpointEntry] = {}
        self._turn_window: List[Dict[str, Any]] = []
        self._rollback_history: List[Dict[str, Any]] = []
        self._load_locked()

    @property
    def registry_path(self) -> Path:
        return self._path

    @property
    def window_size(self) -> int:
        return self._window_size

    @property
    def max_failure_rate(self) -> float:
        return self._max_failure_rate

    def _load_locked(self) -> None:
        if not self._path.is_file():
            return
        try:
            raw = json.loads(self._path.read_text(encoding="utf-8"))
        except (OSError, json.JSONDecodeError):
            return
        if not isinstance(raw, dict):
            return

        loaded: Dict[str, CheckpointEntry] = {}
        raw_entries = raw.get("checkpoints")
        if isinstance(raw_entries, dict):
            for ver, item in raw_entries.items():
                if isinstance(item, dict):
                    try:
                        entry = CheckpointEntry.from_dict(item)
                        loaded[entry.version] = entry
                    except ValueError:
                        continue
        elif isinstance(raw_entries, list):
            for item in raw_entries:
                if isinstance(item, dict):
                    try:
                        entry = CheckpointEntry.from_dict(item)
                        loaded[entry.version] = entry
                    except ValueError:
                        continue

        self._checkpoints = loaded
        active_ver = str(raw.get("active_version") or "").strip() or None
        prev_ver = str(raw.get("previous_stable_version") or "").strip() or None
        self._active_version = active_ver if active_ver in self._checkpoints else None
        self._previous_stable_version = prev_ver if prev_ver in self._checkpoints else None

        raw_window = raw.get("turn_window")
        if isinstance(raw_window, list):
            clean_win: List[Dict[str, Any]] = []
            for item in raw_window[-self._window_size:]:
                if isinstance(item, dict) and "schema_valid" in item:
                    clean_win.append({
                        "schema_valid": bool(item["schema_valid"]),
                        "turn_id": str(item.get("turn_id") or ""),
                        "timestamp_utc": str(item.get("timestamp_utc") or ""),
                    })
            self._turn_window = clean_win

        raw_hist = raw.get("rollback_history")
        if isinstance(raw_hist, list):
            self._rollback_history = [dict(h) for h in raw_hist if isinstance(h, dict)][-100:]

    def _save_locked(self) -> None:
        self._path.parent.mkdir(parents=True, exist_ok=True)
        payload: Dict[str, Any] = {
            "schema_version": CHECKPOINT_REGISTRY_SCHEMA_VERSION,
            "protocol_schema_version": AGENT_RUNTIME_SCHEMA_VERSION,
            "updated_utc": utc_now_iso(),
            "active_version": self._active_version,
            "previous_stable_version": self._previous_stable_version,
            "window_size": self._window_size,
            "max_failure_rate": self._max_failure_rate,
            "checkpoints": {ver: entry.to_dict() for ver, entry in self._checkpoints.items()},
            "turn_window": list(self._turn_window[-self._window_size:]),
            "rollback_history": list(self._rollback_history[-100:]),
        }
        tmp_path = self._path.with_name(
            f".{self._path.name}.{os.getpid()}.{threading.get_ident()}.tmp"
        )
        tmp_path.write_text(json.dumps(payload, indent=2, ensure_ascii=True), encoding="utf-8")
        os.replace(str(tmp_path), str(self._path))

    def _compute_rolling_failure_rate_locked(self) -> tuple[int, int, float]:
        """Return ``(failures, window_count, rolling_failure_rate)``.

        Uses ``denominator = max(len(window), window_size)`` (25 by default) so:
        - At full window (25 turns): ``failures / 25 > 0.02`` triggers on >= 1 failure.
        - Before 25 turns: early-trips immediately once ``failures / 25 > 0.02``
          so a broken GGUF rollout cannot bleed 24 additional failed turns.
        """
        window_count = len(self._turn_window)
        failures = sum(1 for item in self._turn_window if not item.get("schema_valid", True))
        denominator = max(window_count, self._window_size)
        rate = failures / float(denominator) if denominator > 0 else 0.0
        return (failures, window_count, rate)

    def promote_checkpoint(
        self,
        version: str,
        gguf_path: Union[Path, str],
        verdict: Any,
        *,
        base_model: str = "gemma4",
        expected_sha256: Optional[str] = None,
    ) -> Dict[str, Any]:
        """Promote a verified GGUF checkpoint atomically.

        Requires:
        - ``verdict.approved is True`` (supports ``PromotionVerdictV1`` or ``dict``)
        - Valid semver ``version``
        - ``gguf_path`` exists as a file on disk
        - Computed SHA-256 matches ``expected_sha256`` (and ``verdict.candidate_sha256`` if valid hex)
        """
        ver_str = str(version or "").strip()
        if not _SEMVER_RE.match(ver_str):
            raise CheckpointPromotionError(
                f"Invalid semver checkpoint version '{ver_str}' (expected e.g. '1.0.0')."
            )

        verdict_info = _extract_verdict_info(verdict)
        if not verdict_info["approved"]:
            reasons = verdict_info["blocking_reasons"] or ["verdict.approved is not True"]
            raise CheckpointPromotionError(
                f"Checkpoint promotion blocked: verdict not approved ({'; '.join(reasons)})."
            )

        resolved_path = Path(gguf_path).expanduser().resolve()
        if not resolved_path.is_file():
            raise CheckpointPromotionError(f"Checkpoint GGUF file does not exist: {resolved_path}")

        actual_sha = compute_file_sha256(resolved_path)

        exp_sha = str(expected_sha256 or "").strip().lower()
        verdict_sha = str(verdict_info.get("candidate_sha256") or "").strip().lower()
        if exp_sha:
            if not _SHA256_RE.match(exp_sha):
                raise CheckpointPromotionError(
                    f"expected_sha256 must be a 64-character hex string, got '{expected_sha256}'."
                )
            if actual_sha != exp_sha:
                raise CheckpointPromotionError(
                    f"SHA-256 mismatch for '{resolved_path.name}': expected {exp_sha}, got {actual_sha}."
                )
        if verdict_sha and _SHA256_RE.match(verdict_sha) and actual_sha != verdict_sha:
            raise CheckpointPromotionError(
                f"SHA-256 mismatch against promotion verdict: verdict={verdict_sha}, actual={actual_sha}."
            )

        with self._lock:
            self._load_locked()
            existing = self._checkpoints.get(ver_str)
            if existing is not None and existing.sha256 != actual_sha:
                raise CheckpointPromotionError(
                    f"Version '{ver_str}' is already registered with a different SHA-256 "
                    f"({existing.sha256[:12]}...); bump semver for a new checkpoint."
                )

            prior_active_ver = self._active_version
            # Archive any older previous_stable when rotating a distinct active checkpoint
            if (
                prior_active_ver is not None
                and prior_active_ver != ver_str
                and prior_active_ver in self._checkpoints
            ):
                if (
                    self._previous_stable_version
                    and self._previous_stable_version != prior_active_ver
                    and self._previous_stable_version in self._checkpoints
                ):
                    prev_entry = self._checkpoints[self._previous_stable_version]
                    if prev_entry.status == "previous":
                        prev_entry.status = "archived"

                self._checkpoints[prior_active_ver].status = "previous"
                self._previous_stable_version = prior_active_ver

            promoted_utc = utc_now_iso()
            entry = CheckpointEntry(
                version=ver_str,
                gguf_path=str(resolved_path),
                sha256=actual_sha,
                base_model=base_model,
                promoted_utc=promoted_utc,
                verdict_approved=True,
                verdict_summary=verdict_info,
                status="active",
            )
            self._checkpoints[ver_str] = entry
            self._active_version = ver_str
            # Fresh rollout starts with a clean 25-turn watchdog window
            self._turn_window = []
            self._save_locked()

            return {
                "promoted": True,
                "version": entry.version,
                "gguf_path": entry.gguf_path,
                "sha256": entry.sha256,
                "base_model": entry.base_model,
                "promoted_utc": entry.promoted_utc,
                "previous_stable_version": self._previous_stable_version,
                "checkpoint": entry.to_dict(),
            }

    def _perform_rollback_locked(
        self,
        *,
        reason: str,
        trigger: str,
        failure_rate: Optional[float] = None,
    ) -> Dict[str, Any]:
        old_active_ver = self._active_version
        target_ver = self._previous_stable_version
        if not target_ver or target_ver not in self._checkpoints:
            return {
                "rolled_back": False,
                "from_version": old_active_ver,
                "restored_version": None,
                "active_gguf_path": (
                    self._checkpoints[old_active_ver].gguf_path
                    if old_active_ver and old_active_ver in self._checkpoints
                    else None
                ),
                "reason": "no_previous_stable_checkpoint",
            }

        target_entry = self._checkpoints[target_ver]
        if old_active_ver and old_active_ver in self._checkpoints and old_active_ver != target_ver:
            self._checkpoints[old_active_ver].status = "rolled_back"

        target_entry.status = "active"
        self._active_version = target_ver

        # Find next fallback archived checkpoint if available
        remaining_archived = [
            e
            for v, e in self._checkpoints.items()
            if v not in (target_ver, old_active_ver) and e.status == "archived"
        ]
        remaining_archived.sort(key=lambda e: e.promoted_utc, reverse=True)
        if remaining_archived:
            next_prev = remaining_archived[0]
            next_prev.status = "previous"
            self._previous_stable_version = next_prev.version
        else:
            self._previous_stable_version = None

        self._turn_window = []
        ts = utc_now_iso()
        audit_event: Dict[str, Any] = {
            "timestamp_utc": ts,
            "trigger": trigger,
            "reason": str(reason or "manual").strip() or "manual",
            "from_version": old_active_ver,
            "to_version": target_ver,
            "restored_gguf_path": target_entry.gguf_path,
        }
        if failure_rate is not None:
            audit_event["failure_rate"] = round(float(failure_rate), 6)
        self._rollback_history.append(audit_event)
        self._save_locked()

        return {
            "rolled_back": True,
            "from_version": old_active_ver,
            "restored_version": target_ver,
            "active_gguf_path": target_entry.gguf_path,
            "reason": audit_event["reason"],
            "trigger": trigger,
            "timestamp_utc": ts,
            "audit_event": audit_event,
        }

    def rollback_checkpoint(self, reason: str = "manual") -> Dict[str, Any]:
        """Atomically restore ``previous_stable`` as the active checkpoint and log an audit event."""
        with self._lock:
            self._load_locked()
            return self._perform_rollback_locked(reason=reason, trigger="manual")

    def record_local_turn_outcome(
        self,
        schema_valid: bool,
        *,
        turn_id: Optional[str] = None,
    ) -> Dict[str, Any]:
        """Record a local ``neural_io_v1`` turn schema outcome and run the 25-turn watchdog.

        Whenever ``failures / max(len(window), 25) > 0.02`` (i.e. > 2% failure rate over
        the 25-turn rolling budget, early-tripping immediately once failures/25 > 0.02),
        automatically rolls back the active pointer to ``previous_stable`` if available.
        """
        with self._lock:
            self._load_locked()
            self._turn_window.append({
                "schema_valid": bool(schema_valid),
                "turn_id": str(turn_id or "").strip(),
                "timestamp_utc": utc_now_iso(),
            })
            if len(self._turn_window) > self._window_size:
                self._turn_window = self._turn_window[-self._window_size:]

            failures, window_count, failure_rate = self._compute_rolling_failure_rate_locked()
            threshold_exceeded = failure_rate > (self._max_failure_rate + 1e-12)

            if threshold_exceeded and self._active_version and self._previous_stable_version:
                reason = (
                    f"auto_rollback_schema_failure_rate_exceeded: "
                    f"{failures}/{max(window_count, self._window_size)} "
                    f"({failure_rate:.4f} > {self._max_failure_rate:.4f})"
                )
                rb = self._perform_rollback_locked(
                    reason=reason,
                    trigger="auto_watchdog",
                    failure_rate=failure_rate,
                )
                return {
                    "schema_valid": bool(schema_valid),
                    "window_size": self._window_size,
                    "turns_recorded": window_count,
                    "failures": failures,
                    "failure_rate": round(failure_rate, 6),
                    "max_failure_rate": self._max_failure_rate,
                    "threshold_exceeded": True,
                    "auto_rolled_back": bool(rb.get("rolled_back")),
                    "from_version": rb.get("from_version"),
                    "restored_version": rb.get("restored_version"),
                    "active_gguf_path": rb.get("active_gguf_path"),
                    "reason": reason,
                }

            self._save_locked()
            return {
                "schema_valid": bool(schema_valid),
                "window_size": self._window_size,
                "turns_recorded": window_count,
                "failures": failures,
                "failure_rate": round(failure_rate, 6),
                "max_failure_rate": self._max_failure_rate,
                "threshold_exceeded": threshold_exceeded,
                "auto_rolled_back": False,
                "active_version": self._active_version,
                "restored_version": None,
                "reason": (
                    "threshold_exceeded_no_previous_stable"
                    if threshold_exceeded
                    else "within_threshold"
                ),
            }

    def get_active_checkpoint_path(self) -> Optional[str]:
        """Return the active checkpoint GGUF path if registered and present on disk."""
        with self._lock:
            self._load_locked()
            if not self._active_version:
                return None
            entry = self._checkpoints.get(self._active_version)
            if entry is None or not entry.gguf_path:
                return None
            p = Path(entry.gguf_path).expanduser()
            if not p.is_file():
                return None
            return str(p)

    def get_registry_status(self) -> Dict[str, Any]:
        """Return full inspectable status of active/previous checkpoints, watchdog, and rollbacks."""
        with self._lock:
            self._load_locked()
            failures, window_count, failure_rate = self._compute_rolling_failure_rate_locked()
            active_entry = (
                self._checkpoints.get(self._active_version)
                if self._active_version
                else None
            )
            prev_entry = (
                self._checkpoints.get(self._previous_stable_version)
                if self._previous_stable_version
                else None
            )
            return {
                "schema_version": 1,
                "registry_schema_version": CHECKPOINT_REGISTRY_SCHEMA_VERSION,
                "registry_path": str(self._path),
                "active_version": self._active_version,
                "active_checkpoint": active_entry.to_dict() if active_entry is not None else None,
                "active_gguf_path": self.get_active_checkpoint_path(),
                "previous_stable_version": self._previous_stable_version,
                "previous_stable_checkpoint": prev_entry.to_dict() if prev_entry is not None else None,
                "checkpoint_count": len(self._checkpoints),
                "checkpoints": [
                    entry.to_dict()
                    for entry in sorted(
                        self._checkpoints.values(),
                        key=lambda e: e.promoted_utc,
                        reverse=True,
                    )
                ],
                "rolling_failure_rate": round(failure_rate, 6),
                "watchdog": {
                    "window_size": self._window_size,
                    "max_failure_rate": self._max_failure_rate,
                    "turns_recorded": window_count,
                    "failures_in_window": failures,
                    "rolling_failure_rate": round(failure_rate, 6),
                },
                "rollback_history": list(self._rollback_history),
            }


# =============================================================================
# Module-Level Convenience Functions (Injectable registry_path for Tests)
# =============================================================================


def promote_checkpoint(
    version: str,
    gguf_path: Union[Path, str],
    verdict: Any,
    *,
    base_model: str = "gemma4",
    expected_sha256: Optional[str] = None,
    registry_path: Optional[Union[Path, str]] = None,
) -> Dict[str, Any]:
    """Promote a verified GGUF checkpoint into the local versioned registry."""
    registry = ModelCheckpointRegistry(registry_path=registry_path)
    return registry.promote_checkpoint(
        version=version,
        gguf_path=gguf_path,
        verdict=verdict,
        base_model=base_model,
        expected_sha256=expected_sha256,
    )


def rollback_checkpoint(
    reason: str = "manual",
    *,
    registry_path: Optional[Union[Path, str]] = None,
) -> Dict[str, Any]:
    """Roll back the active GGUF checkpoint pointer to ``previous_stable``."""
    registry = ModelCheckpointRegistry(registry_path=registry_path)
    return registry.rollback_checkpoint(reason=reason)


def record_local_turn_outcome(
    schema_valid: bool,
    *,
    turn_id: Optional[str] = None,
    registry_path: Optional[Union[Path, str]] = None,
) -> Dict[str, Any]:
    """Record a local ``neural_io_v1`` turn outcome into the rolling 25-turn watchdog."""
    registry = ModelCheckpointRegistry(registry_path=registry_path)
    return registry.record_local_turn_outcome(schema_valid=schema_valid, turn_id=turn_id)


def get_active_checkpoint_path(
    *,
    registry_path: Optional[Union[Path, str]] = None,
) -> Optional[str]:
    """Return the active GGUF checkpoint path from the local registry if present on disk."""
    resolved = resolve_checkpoint_registry_path(registry_path)
    if not resolved.is_file():
        return None
    registry = ModelCheckpointRegistry(registry_path=resolved)
    return registry.get_active_checkpoint_path()


def get_registry_status(
    *,
    registry_path: Optional[Union[Path, str]] = None,
) -> Dict[str, Any]:
    """Return full status snapshot of the local versioned GGUF checkpoint registry."""
    registry = ModelCheckpointRegistry(registry_path=registry_path)
    return registry.get_registry_status()


__all__ = [
    "CHECKPOINT_REGISTRY_SCHEMA_VERSION",
    "DEFAULT_WATCHDOG_WINDOW_SIZE",
    "DEFAULT_WATCHDOG_MAX_FAILURE_RATE",
    "CheckpointPromotionError",
    "CheckpointEntry",
    "ModelCheckpointRegistry",
    "resolve_checkpoint_registry_path",
    "compute_file_sha256",
    "promote_checkpoint",
    "rollback_checkpoint",
    "record_local_turn_outcome",
    "get_active_checkpoint_path",
    "get_registry_status",
]
