"""
Slice 6 Pillar C: Strictly Opt-In Frontier Distillation Harvester (Local-Only, Zero-PII).

Implements Speed 3 (Slow Loop) Frontier Teacher harvesting guardrails from Apollo's RSI Blueprint (§5.3, §5.5, §7):
- Strictly opt-in **OFF by default** (``rsi_frontier_distill_opt_in == False``).
- Per-provider ToS allowlist enforcement (``rsi_distill_provider_allowlist.get(provider_id, False) is True``).
- Daily RSI USD & token budget cap enforcement via ``usage.py`` ``can_spend_rsi_repair(...)``.
- Deterministic verifier supremacy: requires ``diagnostic.hard_gate_passed is True`` AND
  ``diagnostic.composite_reward >= 0.85`` before accepting any teacher record.
- Zero-PII scrubbing: strips emails, Windows/POSIX/UNC file paths, URLs, and secret tokens
  before persisting locally to ``~/.apollo/rsi/frontier_harvest.jsonl``.
- Exact deduplication on ``(normalized_prompt, structural_plan_hash)`` with atomic persistence,
  emitting ``source="frontier_teacher"`` and ``synthetic_depth=1``.
"""

from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import re
import threading
from typing import Any, Dict, List, Optional, Union
import uuid

from .contracts import sanitize_metric_identifier, utc_now_iso
from .settings import (
    AgentSettingsStore,
    AgentUserSettings,
    RsiSettingsConfig,
    resolve_agent_config_dir,
)
from .usage import AgentUsageTracker, can_spend_rsi_repair, estimate_token_count


FRONTIER_HARVEST_SCHEMA_VERSION = "apollo_frontier_harvest_v1"
DEFAULT_MIN_HARVEST_REWARD = 0.85

_HARVEST_IO_LOCK = threading.RLock()

# Zero-PII scrubbing patterns
_EMAIL_RE = re.compile(r"\b[A-Za-z0-9._%+\-]+@[A-Za-z0-9.\-]+\.[A-Za-z]{2,}\b")
_WIN_PATH_RE = re.compile(r"(?:[A-Za-z]:\\|\\\\)[^\s\"'`,;()\[\]{}]+")
_WIN_SLASH_PATH_RE = re.compile(r"\b[A-Za-z]:/[^\s\"'`,;()\[\]{}]+")
_POSIX_PATH_RE = re.compile(
    r"(?:(?<=^)|(?<=[\s(\[\"'=:,]))(?:~/|/(?:Users|home|var|tmp|etc|opt|mnt|Volumes|private|root)/)[^\s\"'`,;()\[\]{}]+",
    re.IGNORECASE,
)
_URL_RE = re.compile(r"\bhttps?://[^\s\"'`,;()\[\]{}]+", re.IGNORECASE)
_SECRET_TOKEN_RE = re.compile(
    r"\b(?:sk-[A-Za-z0-9_\-]{8,}|AIza[A-Za-z0-9_\-]{12,}|gh[po]_[A-Za-z0-9]{12,}|xox[abp]-[A-Za-z0-9\-]{10,})\b",
    re.IGNORECASE,
)
_BEARER_RE = re.compile(r"\bBearer\s+[A-Za-z0-9._\-]{8,}\b", re.IGNORECASE)
_WHITESPACE_RE = re.compile(r"\s+")


def resolve_frontier_harvest_path(override_path: Optional[Union[Path, str]] = None) -> Path:
    """Resolve persistent local path for opt-in Frontier distillation harvest JSONL."""
    if override_path is not None:
        return Path(override_path).expanduser()
    env_path = os.getenv("APOLLO_FRONTIER_HARVEST_PATH", "").strip()
    if env_path:
        return Path(env_path).expanduser()
    return resolve_agent_config_dir() / "rsi" / "frontier_harvest.jsonl"


def strip_pii_tokens(text: Any) -> str:
    """Remove emails, OS file paths, URLs, and secret/token strings from *text*."""
    s = str(text or "")
    if not s:
        return ""
    s = _SECRET_TOKEN_RE.sub("", s)
    s = _BEARER_RE.sub("", s)
    s = _EMAIL_RE.sub("", s)
    s = _URL_RE.sub("", s)
    s = _WIN_PATH_RE.sub("", s)
    s = _WIN_SLASH_PATH_RE.sub("", s)
    s = _POSIX_PATH_RE.sub("", s)
    s = _WHITESPACE_RE.sub(" ", s).strip()
    return s


def _scrub_plan_zero_pii(score_plan: Dict[str, Any]) -> Dict[str, Any]:
    """Return a deep-copied, zero-PII sanitized ScorePlanV1 dict."""
    def _clean(obj: Any) -> Any:
        if isinstance(obj, str):
            return strip_pii_tokens(obj)
        if isinstance(obj, list):
            return [_clean(item) for item in obj]
        if isinstance(obj, dict):
            out: Dict[str, Any] = {}
            for k, v in obj.items():
                key = str(k)
                # Drop request_id so transient session/user correlation IDs never persist
                if key == "request_id":
                    continue
                out[key] = _clean(v)
            return out
        return obj

    cleaned = _clean(score_plan)
    return cleaned if isinstance(cleaned, dict) else {}


def normalize_prompt_text(prompt: str) -> str:
    """Canonical lowercase whitespace-normalized prompt string for deduplication."""
    cleaned = strip_pii_tokens(prompt).lower()
    cleaned = re.sub(r"[^a-z0-9\s]", " ", cleaned)
    return _WHITESPACE_RE.sub(" ", cleaned).strip()


def compute_structural_plan_hash(score_plan: Dict[str, Any]) -> str:
    """Compute a deterministic SHA-256 structural hash of a ScorePlanV1 dict.

    Matches musical/structural identity (genre, bpm, key, mode, meter, sections,
    chord_map, tracks) while ignoring prompt prose or request metadata.
    """
    sections_norm: List[Dict[str, Any]] = []
    for sec in (score_plan.get("sections") or []):
        if isinstance(sec, dict):
            sections_norm.append({
                "type": str(sec.get("type") or "").strip().lower(),
                "bars": int(sec.get("bars") or 0),
            })

    chords_norm: List[Dict[str, Any]] = []
    for ch in (score_plan.get("chord_map") or []):
        if isinstance(ch, dict):
            chords_norm.append({
                "bar": int(ch.get("bar") or 0),
                "chord": str(ch.get("chord") or "").strip(),
            })

    tracks_norm: List[Dict[str, Any]] = []
    for tr in (score_plan.get("tracks") or []):
        if isinstance(tr, dict):
            tracks_norm.append({
                "role": str(tr.get("role") or "").strip().lower(),
                "instrument": str(tr.get("instrument") or "").strip().lower(),
                "pattern_hint": str(tr.get("pattern_hint") or "").strip().lower(),
            })

    time_sig = score_plan.get("time_signature")
    ts_norm = list(time_sig) if isinstance(time_sig, (list, tuple)) else [4, 4]
    bpm_raw = score_plan.get("bpm")
    bpm_norm = round(float(bpm_raw), 2) if isinstance(bpm_raw, (int, float)) and not isinstance(bpm_raw, bool) else 0.0

    canonical = {
        "genre": str(score_plan.get("genre") or "").strip().lower(),
        "bpm": bpm_norm,
        "key": str(score_plan.get("key") or "").strip(),
        "mode": str(score_plan.get("mode") or "").strip().lower(),
        "time_signature": ts_norm,
        "duration_bars": score_plan.get("duration_bars"),
        "sections": sections_norm,
        "chord_map": chords_norm,
        "tracks": tracks_norm,
    }
    blob = json.dumps(canonical, sort_keys=True, separators=(",", ":"), ensure_ascii=True)
    return hashlib.sha256(blob.encode("utf-8")).hexdigest()


def _extract_rsi_settings(settings: Any) -> RsiSettingsConfig:
    """Resolve ``RsiSettingsConfig`` from store, user settings, config, dict, or None."""
    if settings is None:
        return RsiSettingsConfig()
    if isinstance(settings, RsiSettingsConfig):
        return settings
    if isinstance(settings, AgentSettingsStore):
        return settings.get().rsi
    if isinstance(settings, AgentUserSettings):
        return settings.rsi
    if hasattr(settings, "rsi") and isinstance(getattr(settings, "rsi"), RsiSettingsConfig):
        return getattr(settings, "rsi")
    if isinstance(settings, dict):
        if isinstance(settings.get("rsi"), dict):
            return RsiSettingsConfig.from_dict(settings["rsi"])
        return RsiSettingsConfig.from_dict(settings)
    # Duck-typed settings object exposing rsi_frontier_distill_opt_in / allowlist
    return RsiSettingsConfig(
        rsi_frontier_distill_opt_in=bool(getattr(settings, "rsi_frontier_distill_opt_in", False)),
        rsi_distill_provider_allowlist=dict(getattr(settings, "rsi_distill_provider_allowlist", {}) or {}),
        rsi_daily_usd_cap=float(getattr(settings, "rsi_daily_usd_cap", 2.0)),
        rsi_daily_token_cap=int(getattr(settings, "rsi_daily_token_cap", 250_000)),
    )


def _extract_score_plan_dict(score_plan: Any) -> Dict[str, Any]:
    if hasattr(score_plan, "to_schema_dict"):
        return dict(score_plan.to_schema_dict())
    if hasattr(score_plan, "model_dump"):
        return dict(score_plan.model_dump(mode="json", exclude_none=True))
    if isinstance(score_plan, dict):
        return dict(score_plan)
    return {}


def _extract_diagnostic_fields(diagnostic: Any) -> Dict[str, Any]:
    if diagnostic is None:
        return {"hard_gate_passed": False, "composite_reward": 0.0, "genre_id": ""}
    if hasattr(diagnostic, "model_dump"):
        raw = diagnostic.model_dump(mode="json")
    elif isinstance(diagnostic, dict):
        raw = dict(diagnostic)
    else:
        raw = {
            "hard_gate_passed": getattr(diagnostic, "hard_gate_passed", False),
            "composite_reward": getattr(diagnostic, "composite_reward", 0.0),
            "genre_id": getattr(diagnostic, "genre_id", ""),
        }
    reward_raw = raw.get("composite_reward")
    if reward_raw is None:
        reward_raw = raw.get("r_det", 0.0)
    reward = (
        float(reward_raw)
        if isinstance(reward_raw, (int, float)) and not isinstance(reward_raw, bool)
        else 0.0
    )
    return {
        "hard_gate_passed": raw.get("hard_gate_passed") is True,
        "composite_reward": max(0.0, min(1.0, reward)),
        "genre_id": str(raw.get("genre_id") or "").strip().lower(),
    }


def _read_existing_records_locked(path: Path) -> List[Dict[str, Any]]:
    if not path.is_file():
        return []
    out: List[Dict[str, Any]] = []
    try:
        for raw_line in path.read_text(encoding="utf-8").splitlines():
            s = raw_line.strip()
            if not s:
                continue
            try:
                obj = json.loads(s)
                if isinstance(obj, dict):
                    out.append(obj)
            except json.JSONDecodeError:
                continue
    except OSError:
        return []
    return out


def harvest_frontier_generation(
    provider_id: str,
    prompt: str,
    score_plan: Any,
    diagnostic: Any,
    *,
    settings: Any = None,
    usage_tracker: Optional[AgentUsageTracker] = None,
    harvest_path: Optional[Union[Path, str]] = None,
    estimated_usd: float = 0.0,
    estimated_tokens: Optional[int] = None,
    min_reward: float = DEFAULT_MIN_HARVEST_REWARD,
) -> Dict[str, Any]:
    """Harvest a verified Frontier teacher ScorePlan locally when strictly opted in.

    Enforcement order (all gates must pass):
    1. ``settings.rsi_frontier_distill_opt_in`` MUST be ``True`` (default ``False``).
    2. ``settings.rsi_distill_provider_allowlist.get(provider_id, False)`` MUST be ``True``.
    3. Daily RSI budget check via ``usage.can_spend_rsi_repair(...)`` MUST pass.
    4. ``diagnostic.hard_gate_passed`` MUST be ``True`` AND ``diagnostic.composite_reward >= 0.85``.
    5. Zero-PII scrubbing + deduplication by ``(normalized_prompt, structural_plan_hash)``
       before atomic JSONL persistence (``source="frontier_teacher"``, ``synthetic_depth=1``).
    """
    rsi_cfg = _extract_rsi_settings(settings)

    # Gate 1: Strict opt-in OFF by default
    if not rsi_cfg.rsi_frontier_distill_opt_in:
        return {
            "harvested": False,
            "reason": "opt_in_disabled",
        }

    # Gate 2: Explicit per-provider ToS allowlist
    raw_pid = str(provider_id or "").strip()
    safe_pid = sanitize_metric_identifier(raw_pid, default="", max_len=64)
    allowlist = rsi_cfg.rsi_distill_provider_allowlist or {}
    allowed_provider = (allowlist.get(raw_pid) is True) or (
        bool(safe_pid) and allowlist.get(safe_pid) is True
    )
    if not raw_pid or not allowed_provider:
        return {
            "harvested": False,
            "reason": "provider_not_allowlisted",
            "provider_id": raw_pid,
        }

    # Gate 3: Daily USD & token budget check via usage.py
    est_tokens = (
        max(0, int(estimated_tokens))
        if estimated_tokens is not None and not isinstance(estimated_tokens, bool)
        else max(1, estimate_token_count(str(prompt or "")))
    )
    est_usd = (
        max(0.0, float(estimated_usd))
        if isinstance(estimated_usd, (int, float)) and not isinstance(estimated_usd, bool)
        else 0.0
    )
    budget_ok, budget_reason = can_spend_rsi_repair(
        provider_id=raw_pid,
        estimated_usd=est_usd,
        estimated_tokens=est_tokens,
        tracker=usage_tracker,
        rsi_settings=rsi_cfg,
    )
    if not budget_ok:
        return {
            "harvested": False,
            "reason": f"daily_budget_exceeded: {budget_reason}",
            "provider_id": safe_pid or raw_pid,
        }
    # Also enforce already-exhausted daily USD cap even when estimated_usd == 0.0
    if usage_tracker is not None and safe_pid not in ("apollo_local", "local"):
        daily = usage_tracker.get_rsi_daily_usage()
        used_usd = float(daily.get("usd", 0.0))
        if rsi_cfg.rsi_daily_usd_cap <= 0.0 or (used_usd >= rsi_cfg.rsi_daily_usd_cap and used_usd > 0.0):
            return {
                "harvested": False,
                "reason": (
                    f"daily_budget_exceeded: daily_usd_cap_reached "
                    f"(used={used_usd:.4f}, cap={rsi_cfg.rsi_daily_usd_cap:.4f})"
                ),
                "provider_id": safe_pid or raw_pid,
            }

    # Gate 4: Deterministic verifier supremacy (G_hard == 1 AND R_det >= 0.85)
    diag = _extract_diagnostic_fields(diagnostic)
    if not diag["hard_gate_passed"]:
        return {
            "harvested": False,
            "reason": "hard_gate_failed",
            "composite_reward": round(diag["composite_reward"], 6),
        }

    reward_floor = float(min_reward)
    if diag["composite_reward"] + 1e-9 < reward_floor:
        return {
            "harvested": False,
            "reason": "reward_below_threshold",
            "composite_reward": round(diag["composite_reward"], 6),
            "min_reward": reward_floor,
        }

    plan_dict = _extract_score_plan_dict(score_plan)
    if not plan_dict:
        return {
            "harvested": False,
            "reason": "invalid_score_plan",
        }

    # Gate 5: Zero-PII scrubbing & deduplication
    clean_prompt = strip_pii_tokens(prompt)
    clean_plan = _scrub_plan_zero_pii(plan_dict)
    if clean_prompt:
        clean_plan["prompt"] = clean_prompt
    elif clean_plan.get("prompt"):
        clean_prompt = str(clean_plan["prompt"])
    else:
        return {
            "harvested": False,
            "reason": "empty_prompt_after_pii_scrub",
        }

    norm_prompt = normalize_prompt_text(clean_prompt)
    plan_hash = compute_structural_plan_hash(clean_plan)
    dedup_key = hashlib.sha256(f"{norm_prompt}|{plan_hash}".encode("utf-8")).hexdigest()

    genre_id = (
        diag["genre_id"]
        or str(clean_plan.get("genre") or "").strip().lower()
        or "unknown"
    )
    target_path = resolve_frontier_harvest_path(harvest_path)

    record: Dict[str, Any] = {
        "schema_version": FRONTIER_HARVEST_SCHEMA_VERSION,
        "record_id": f"fh_{uuid.uuid4().hex[:12]}",
        "harvested_utc": utc_now_iso(),
        "source": "frontier_teacher",
        "synthetic_depth": 1,
        "provider_id": safe_pid or raw_pid,
        "genre_id": genre_id,
        "prompt": clean_prompt,
        "score_plan": clean_plan,
        "hard_gate_passed": True,
        "composite_reward": round(diag["composite_reward"], 6),
        "r_det": round(diag["composite_reward"], 6),
        "plan_hash": plan_hash,
        "dedup_key": dedup_key,
    }

    with _HARVEST_IO_LOCK:
        existing = _read_existing_records_locked(target_path)
        for row in existing:
            if row.get("dedup_key") == dedup_key:
                return {
                    "harvested": False,
                    "reason": "duplicate_record",
                    "dedup_key": dedup_key,
                    "plan_hash": plan_hash,
                    "harvest_path": str(target_path),
                }

        target_path.parent.mkdir(parents=True, exist_ok=True)
        lines = [
            json.dumps(r, ensure_ascii=True, separators=(",", ":"))
            for r in existing
        ]
        lines.append(json.dumps(record, ensure_ascii=True, separators=(",", ":")))
        tmp_path = target_path.with_name(
            f".{target_path.name}.{os.getpid()}.{threading.get_ident()}.tmp"
        )
        tmp_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
        os.replace(str(tmp_path), str(target_path))

    return {
        "harvested": True,
        "reason": "harvested",
        "record_id": record["record_id"],
        "provider_id": record["provider_id"],
        "genre_id": record["genre_id"],
        "composite_reward": record["composite_reward"],
        "plan_hash": plan_hash,
        "dedup_key": dedup_key,
        "harvest_path": str(target_path),
        "record": record,
    }


def load_frontier_harvest_records(
    harvest_path: Optional[Union[Path, str]] = None,
) -> List[Dict[str, Any]]:
    """Load all persisted Frontier teacher harvest records from local JSONL."""
    target_path = resolve_frontier_harvest_path(harvest_path)
    with _HARVEST_IO_LOCK:
        return _read_existing_records_locked(target_path)


def get_harvest_stats(
    harvest_path: Optional[Union[Path, str]] = None,
) -> Dict[str, Any]:
    """Return strictly non-PII summary statistics for the local Frontier harvest store."""
    target_path = resolve_frontier_harvest_path(harvest_path)
    records = load_frontier_harvest_records(target_path)
    by_provider: Dict[str, int] = {}
    by_genre: Dict[str, int] = {}
    for rec in records:
        pid = str(rec.get("provider_id") or "unknown")
        gid = str(rec.get("genre_id") or "unknown")
        by_provider[pid] = by_provider.get(pid, 0) + 1
        by_genre[gid] = by_genre.get(gid, 0) + 1
    return {
        "harvest_path": str(target_path),
        "total_records": len(records),
        "by_provider": by_provider,
        "by_genre": by_genre,
    }


__all__ = [
    "FRONTIER_HARVEST_SCHEMA_VERSION",
    "DEFAULT_MIN_HARVEST_REWARD",
    "resolve_frontier_harvest_path",
    "strip_pii_tokens",
    "normalize_prompt_text",
    "compute_structural_plan_hash",
    "harvest_frontier_generation",
    "load_frontier_harvest_records",
    "get_harvest_stats",
]
