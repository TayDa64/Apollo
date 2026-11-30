"""
Privacy-First Per-ACP-Host Token Usage Tracker & Telemetry Opt-In Exporter.

Addresses Future-Proof Consideration #3:
- Granular per-ACP-host & per-model token usage breakdown (input, output, cached,
  reasoning, total tokens, turn counts, tool calls, avg latency, estimated cost)
- Strictly numeric / non-PII storage schema — NEVER stores prompts, replies,
  file paths, project names, URLs, or user identifiers
- Strict opt-in guard for any external telemetry export (default OFF)
"""

from __future__ import annotations

from dataclasses import dataclass, field
from datetime import datetime, timedelta, timezone
import json
import math
from pathlib import Path
import threading
from typing import Any, Dict, List, Optional, Tuple

from .contracts import (
    AGENT_RUNTIME_SCHEMA_VERSION,
    TokenUsageRecord,
    sanitize_metric_identifier,
    utc_now_iso,
)
from .settings import RsiSettingsConfig, TelemetryPrivacyConfig, resolve_agent_config_dir


# Strict allowlist of keys permitted in usage persistence and telemetry exports
_SAFE_HOST_METRIC_KEYS = frozenset({
    "acp_host_id",
    "provider_id",
    "turn_count",
    "streamed_turn_count",
    "tool_call_count",
    "error_count",
    "input_tokens",
    "output_tokens",
    "cached_tokens",
    "reasoning_tokens",
    "total_tokens",
    "estimated_cost_usd",
    "total_latency_ms",
    "avg_latency_ms",
    "estimated_turns",
    "models",
    "daily",
    "last_used_utc",
})


@dataclass
class HostUsageAggregate:
    acp_host_id: str
    provider_id: str = ""
    turn_count: int = 0
    streamed_turn_count: int = 0
    tool_call_count: int = 0
    error_count: int = 0
    input_tokens: int = 0
    output_tokens: int = 0
    cached_tokens: int = 0
    reasoning_tokens: int = 0
    total_tokens: int = 0
    estimated_cost_usd: float = 0.0
    total_latency_ms: int = 0
    estimated_turns: int = 0
    models: Dict[str, Dict[str, int]] = field(default_factory=dict)
    daily: Dict[str, Dict[str, int]] = field(default_factory=dict)
    last_used_utc: str = ""

    def __post_init__(self) -> None:
        if not self.provider_id:
            self.provider_id = self.acp_host_id

    @property
    def avg_latency_ms(self) -> int:
        if self.turn_count <= 0:
            return 0
        return int(round(self.total_latency_ms / self.turn_count))

    def to_dict(self, include_models: bool = True) -> Dict[str, Any]:
        out: Dict[str, Any] = {
            "acp_host_id": self.acp_host_id,
            "provider_id": self.provider_id,
            "turn_count": self.turn_count,
            "streamed_turn_count": self.streamed_turn_count,
            "tool_call_count": self.tool_call_count,
            "error_count": self.error_count,
            "input_tokens": self.input_tokens,
            "output_tokens": self.output_tokens,
            "cached_tokens": self.cached_tokens,
            "reasoning_tokens": self.reasoning_tokens,
            "total_tokens": self.total_tokens,
            "estimated_cost_usd": round(self.estimated_cost_usd, 6),
            "avg_latency_ms": self.avg_latency_ms,
            "estimated_turns": self.estimated_turns,
            "daily": dict(self.daily),
            "last_used_utc": self.last_used_utc,
        }
        if include_models:
            out["models"] = {k: dict(v) for k, v in self.models.items()}
        return out

    @classmethod
    def from_dict(cls, data: Dict[str, Any]) -> "HostUsageAggregate":
        models_clean: Dict[str, Dict[str, int]] = {}
        raw_models = data.get("models")
        if isinstance(raw_models, dict):
            for m_name, m_stats in raw_models.items():
                if isinstance(m_stats, dict):
                    safe_m = sanitize_metric_identifier(m_name, default="default", max_len=80)
                    models_clean[safe_m] = {
                        "turns": int(m_stats.get("turns", 0) or 0),
                        "input_tokens": int(m_stats.get("input_tokens", 0) or 0),
                        "output_tokens": int(m_stats.get("output_tokens", 0) or 0),
                        "total_tokens": int(m_stats.get("total_tokens", 0) or 0),
                    }
        daily_clean: Dict[str, Dict[str, int]] = {}
        raw_daily = data.get("daily")
        if isinstance(raw_daily, dict):
            for day_key, d_stats in raw_daily.items():
                if isinstance(d_stats, dict) and len(str(day_key)) == 10:
                    daily_clean[str(day_key)] = {
                        "turns": int(d_stats.get("turns", 0) or 0),
                        "total_tokens": int(d_stats.get("total_tokens", 0) or 0),
                    }
        turn_count = max(0, int(data.get("turn_count", 0) or 0))
        total_latency = max(0, int(data.get("total_latency_ms", 0) or 0))
        if total_latency == 0 and turn_count > 0 and data.get("avg_latency_ms"):
            total_latency = int(data.get("avg_latency_ms", 0)) * turn_count
        safe_host = sanitize_metric_identifier(data.get("acp_host_id", "apollo_local"), default="apollo_local", max_len=64)
        safe_prov = sanitize_metric_identifier(data.get("provider_id", safe_host), default=safe_host, max_len=64)
        return cls(
            acp_host_id=safe_host,
            provider_id=safe_prov,
            turn_count=turn_count,
            streamed_turn_count=max(0, int(data.get("streamed_turn_count", 0) or 0)),
            tool_call_count=max(0, int(data.get("tool_call_count", 0) or 0)),
            error_count=max(0, int(data.get("error_count", 0) or 0)),
            input_tokens=max(0, int(data.get("input_tokens", 0) or 0)),
            output_tokens=max(0, int(data.get("output_tokens", 0) or 0)),
            cached_tokens=max(0, int(data.get("cached_tokens", 0) or 0)),
            reasoning_tokens=max(0, int(data.get("reasoning_tokens", 0) or 0)),
            total_tokens=max(0, int(data.get("total_tokens", 0) or 0)),
            estimated_cost_usd=max(0.0, float(data.get("estimated_cost_usd", 0.0) or 0.0)),
            total_latency_ms=total_latency,
            estimated_turns=max(0, int(data.get("estimated_turns", 0) or 0)),
            models=models_clean,
            daily=daily_clean,
            last_used_utc=str(data.get("last_used_utc", ""))[:40],
        )


def estimate_token_count(text: str) -> int:
    """Fast, offline token approximation (~4 chars/token) used ONLY when host omits exact counts."""
    clean = (text or "").strip()
    if not clean:
        return 0
    return max(1, (len(clean) + 3) // 4)


class AgentUsageTracker:
    """
    Thread-safe local usage ledger broken down per ACP host.
    Guarantees zero user content retention and strict external telemetry opt-in.
    """

    def __init__(self, storage_path: Optional[Path] = None) -> None:
        self._lock = threading.RLock()
        self._path = Path(storage_path) if storage_path is not None else (resolve_agent_config_dir() / "agent_usage.json")
        self._hosts: Dict[str, HostUsageAggregate] = {}
        self._rsi_daily: Dict[str, Dict[str, Any]] = {}
        self._load()

    @property
    def storage_path(self) -> Path:
        return self._path

    def _load(self) -> None:
        if not self._path.exists():
            return
        try:
            raw = json.loads(self._path.read_text(encoding="utf-8"))
            if isinstance(raw, dict):
                hosts_raw = raw.get("hosts")
                if isinstance(hosts_raw, dict):
                    for hid, hdata in hosts_raw.items():
                        if isinstance(hdata, dict):
                            agg = HostUsageAggregate.from_dict(hdata)
                            self._hosts[hid] = agg
                rsi_raw = raw.get("rsi_daily")
                if isinstance(rsi_raw, dict):
                    cleaned_rsi: Dict[str, Dict[str, Any]] = {}
                    for day_key, d_val in rsi_raw.items():
                        if isinstance(d_val, dict) and len(str(day_key)) == 10:
                            provs_clean: Dict[str, Dict[str, Any]] = {}
                            raw_provs = d_val.get("providers")
                            if isinstance(raw_provs, dict):
                                for pid, pdata in raw_provs.items():
                                    if isinstance(pdata, dict):
                                        safe_p = sanitize_metric_identifier(pid, default="unknown", max_len=64)
                                        provs_clean[safe_p] = {
                                            "usd": max(0.0, float(pdata.get("usd", 0.0) or 0.0)),
                                            "tokens": max(0, int(pdata.get("tokens", 0) or 0)),
                                            "repairs": max(0, int(pdata.get("repairs", 0) or 0)),
                                        }
                            cleaned_rsi[str(day_key)] = {
                                "usd": max(0.0, float(d_val.get("usd", 0.0) or 0.0)),
                                "tokens": max(0, int(d_val.get("tokens", 0) or 0)),
                                "repairs": max(0, int(d_val.get("repairs", 0) or 0)),
                                "providers": provs_clean,
                            }
                    self._rsi_daily = cleaned_rsi
        except Exception:
            self._hosts = {}
            self._rsi_daily = {}

    def _save_locked(self) -> None:
        self._path.parent.mkdir(parents=True, exist_ok=True)
        payload = {
            "schema_version": AGENT_RUNTIME_SCHEMA_VERSION,
            "privacy_guarantee": "strictly_numeric_no_user_content",
            "updated_at": utc_now_iso(),
            "hosts": {
                hid: {
                    **agg.to_dict(include_models=True),
                    "total_latency_ms": agg.total_latency_ms,
                }
                for hid, agg in self._hosts.items()
            },
            "rsi_daily": {
                day_key: {
                    "usd": round(float(entry.get("usd", 0.0)), 6),
                    "tokens": int(entry.get("tokens", 0)),
                    "repairs": int(entry.get("repairs", 0)),
                    "providers": {
                        pid: {
                            "usd": round(float(pdata.get("usd", 0.0)), 6),
                            "tokens": int(pdata.get("tokens", 0)),
                            "repairs": int(pdata.get("repairs", 0)),
                        }
                        for pid, pdata in (entry.get("providers") or {}).items()
                    },
                }
                for day_key, entry in self._rsi_daily.items()
            },
        }
        tmp = self._path.with_suffix(".json.tmp")
        tmp.write_text(json.dumps(payload, indent=2), encoding="utf-8")
        tmp.replace(self._path)

    def record_turn_usage(
        self,
        record: TokenUsageRecord,
        privacy: TelemetryPrivacyConfig,
        streamed: bool = False,
        tool_call_count: int = 0,
        is_error: bool = False,
    ) -> Optional[HostUsageAggregate]:
        """Record strictly numeric usage counters if local tracking is enabled."""
        if not privacy.usage_tracking_local_enabled:
            return None

        host_id = sanitize_metric_identifier(record.acp_host_id or record.provider_id, default="apollo_local", max_len=64)
        prov_id = sanitize_metric_identifier(record.provider_id or host_id, default=host_id, max_len=64)
        now_utc = datetime.now(timezone.utc)
        day_key = now_utc.strftime("%Y-%m-%d")

        with self._lock:
            agg = self._hosts.get(host_id)
            if agg is None:
                agg = HostUsageAggregate(acp_host_id=host_id, provider_id=prov_id)
                self._hosts[host_id] = agg

            agg.turn_count += 1
            if streamed:
                agg.streamed_turn_count += 1
            agg.tool_call_count += max(0, int(tool_call_count))
            if is_error:
                agg.error_count += 1
            agg.input_tokens += record.input_tokens
            agg.output_tokens += record.output_tokens
            agg.cached_tokens += record.cached_tokens
            agg.reasoning_tokens += record.reasoning_tokens
            agg.total_tokens += record.total_tokens
            agg.estimated_cost_usd += record.estimated_cost_usd
            agg.total_latency_ms += record.latency_ms
            if record.estimated:
                agg.estimated_turns += 1
            agg.last_used_utc = record.timestamp_utc

            model_key = sanitize_metric_identifier(record.model_id, default="default", max_len=80)
            if privacy.include_model_names:
                m_bucket = agg.models.setdefault(
                    model_key,
                    {"turns": 0, "input_tokens": 0, "output_tokens": 0, "total_tokens": 0},
                )
                m_bucket["turns"] += 1
                m_bucket["input_tokens"] += record.input_tokens
                m_bucket["output_tokens"] += record.output_tokens
                m_bucket["total_tokens"] += record.total_tokens

            d_bucket = agg.daily.setdefault(day_key, {"turns": 0, "total_tokens": 0})
            d_bucket["turns"] += 1
            d_bucket["total_tokens"] += record.total_tokens

            # Enforce retention_days by both calendar date cutoff and bucket count
            cutoff_day = (now_utc - timedelta(days=privacy.retention_days)).strftime("%Y-%m-%d")
            for existing_day in list(agg.daily.keys()):
                if existing_day < cutoff_day:
                    agg.daily.pop(existing_day, None)
            if len(agg.daily) > privacy.retention_days:
                for old_day in sorted(agg.daily.keys())[:-privacy.retention_days]:
                    agg.daily.pop(old_day, None)

            self._save_locked()
            return HostUsageAggregate.from_dict(agg.to_dict(include_models=True))

    def get_local_breakdown(self, privacy: TelemetryPrivacyConfig) -> Dict[str, Any]:
        """Return transparent per-ACP-host usage breakdown for the local UI."""
        with self._lock:
            hosts_list: List[Dict[str, Any]] = []
            totals = {
                "turn_count": 0,
                "input_tokens": 0,
                "output_tokens": 0,
                "cached_tokens": 0,
                "reasoning_tokens": 0,
                "total_tokens": 0,
                "tool_call_count": 0,
                "estimated_cost_usd": 0.0,
            }
            for agg in sorted(self._hosts.values(), key=lambda a: a.total_tokens, reverse=True):
                hosts_list.append(agg.to_dict(include_models=privacy.include_model_names))
                totals["turn_count"] += agg.turn_count
                totals["input_tokens"] += agg.input_tokens
                totals["output_tokens"] += agg.output_tokens
                totals["cached_tokens"] += agg.cached_tokens
                totals["reasoning_tokens"] += agg.reasoning_tokens
                totals["total_tokens"] += agg.total_tokens
                totals["tool_call_count"] += agg.tool_call_count
                totals["estimated_cost_usd"] = round(
                    totals["estimated_cost_usd"] + agg.estimated_cost_usd, 6
                )
            return {
                "schema_version": AGENT_RUNTIME_SCHEMA_VERSION,
                "local_tracking_enabled": bool(privacy.usage_tracking_local_enabled),
                "external_telemetry_opt_in": bool(privacy.external_telemetry_opt_in),
                "privacy_guarantee": "No prompts, replies, file paths, project names, or user identifiers are ever stored or exported.",
                "totals": totals,
                "hosts": hosts_list,
            }

    def build_telemetry_export(self, privacy: TelemetryPrivacyConfig) -> Dict[str, Any]:
        """
        Build an anonymized, strictly numeric telemetry bundle ONLY when the user
        explicitly opted in (`external_telemetry_opt_in == True`).
        Never includes prompt text, replies, paths, project names, or PII.
        """
        if not privacy.external_telemetry_opt_in:
            return {
                "opted_in": False,
                "exported": False,
                "payload": None,
                "reason": "External telemetry is disabled (opt-in required).",
            }

        with self._lock:
            sanitized_hosts: List[Dict[str, Any]] = []
            for agg in self._hosts.values():
                raw = agg.to_dict(include_models=privacy.include_model_names)
                safe: Dict[str, Any] = {k: v for k, v in raw.items() if k in _SAFE_HOST_METRIC_KEYS}
                safe["acp_host_id"] = sanitize_metric_identifier(safe.get("acp_host_id"), default="custom_acp", max_len=64)
                safe["provider_id"] = sanitize_metric_identifier(safe.get("provider_id"), default=safe["acp_host_id"], max_len=64)
                if "models" in safe and isinstance(safe["models"], dict):
                    safe["models"] = {
                        sanitize_metric_identifier(mk, default="default", max_len=80): dict(mv)
                        for mk, mv in safe["models"].items()
                        if isinstance(mv, dict)
                    }
                sanitized_hosts.append(safe)

            return {
                "opted_in": True,
                "exported": True,
                "payload": {
                    "schema_version": AGENT_RUNTIME_SCHEMA_VERSION,
                    "generated_at_utc": utc_now_iso(),
                    "contains_user_data": False,
                    "hosts": sanitized_hosts,
                },
            }

    def reset(self, host_id: Optional[str] = None) -> Dict[str, Any]:
        """Clear usage stats globally or for a single ACP host."""
        with self._lock:
            if host_id:
                existed = self._hosts.pop(host_id.strip(), None) is not None
                self._save_locked()
                return {"status": "ok", "scope": host_id, "cleared": existed}
            count = len(self._hosts)
            self._hosts.clear()
            self._rsi_daily.clear()
            self._save_locked()
            return {"status": "ok", "scope": "all", "cleared_hosts": count}

    # ------------------------------------------------------------------
    # Slice 5A RSI Repair Daily Budget Caps (Zero-PII, Strictly Numeric)
    # ------------------------------------------------------------------
    @staticmethod
    def _today_utc_key() -> str:
        return datetime.now(timezone.utc).strftime("%Y-%m-%d")

    def get_rsi_daily_usage(self, date_utc: Optional[str] = None) -> Dict[str, Any]:
        """Return strictly numeric RSI repair spend totals for the requested UTC day."""
        day_key = (date_utc or "").strip() or self._today_utc_key()
        with self._lock:
            entry = self._rsi_daily.get(day_key) or {}
            providers = {
                pid: dict(pdata)
                for pid, pdata in (entry.get("providers") or {}).items()
                if isinstance(pdata, dict)
            }
            return {
                "date_utc": day_key,
                "usd": round(float(entry.get("usd", 0.0)), 6),
                "tokens": int(entry.get("tokens", 0)),
                "repairs": int(entry.get("repairs", 0)),
                "providers": providers,
            }

    def can_spend_rsi_repair(
        self,
        provider_id: str,
        estimated_usd: float,
        estimated_tokens: int,
        *,
        rsi_settings: Optional[RsiSettingsConfig] = None,
        daily_usd_cap: Optional[float] = None,
        daily_token_cap: Optional[int] = None,
    ) -> Tuple[bool, str]:
        """
        Check whether a Fast-Loop RSI repair call fits within today's daily USD and token caps.

        Returns ``(allowed: bool, reason: str)``.
        Local unmetered execution (``apollo_local`` with ``estimated_usd <= 0``) is always allowed.
        """
        safe_prov = sanitize_metric_identifier(provider_id, default="apollo_local", max_len=64)
        est_usd = float(estimated_usd) if (not isinstance(estimated_usd, bool) and math.isfinite(float(estimated_usd))) else 0.0
        est_tok = int(estimated_tokens) if not isinstance(estimated_tokens, bool) else 0
        est_usd = max(0.0, est_usd)
        est_tok = max(0, est_tok)

        if safe_prov in ("apollo_local", "local") and est_usd <= 0.0:
            return (True, "local_provider_unmetered")

        cfg = rsi_settings or RsiSettingsConfig()
        usd_cap = float(daily_usd_cap) if daily_usd_cap is not None else float(cfg.rsi_daily_usd_cap)
        tok_cap = int(daily_token_cap) if daily_token_cap is not None else int(cfg.rsi_daily_token_cap)
        usd_cap = max(0.0, usd_cap)
        tok_cap = max(0, tok_cap)

        day_key = self._today_utc_key()
        with self._lock:
            entry = self._rsi_daily.get(day_key) or {}
            used_usd = float(entry.get("usd", 0.0))
            used_tokens = int(entry.get("tokens", 0))

        if (used_usd + est_usd) > (usd_cap + 1e-9):
            return (
                False,
                f"daily_usd_cap_exceeded: used={used_usd:.4f} + est={est_usd:.4f} > cap={usd_cap:.4f}",
            )
        if (used_tokens + est_tok) > tok_cap:
            return (
                False,
                f"daily_token_cap_exceeded: used={used_tokens} + est={est_tok} > cap={tok_cap}",
            )
        return (True, "within_daily_budget")

    def record_rsi_repair_usage(
        self,
        provider_id: str,
        usd: float,
        tokens: int,
    ) -> Dict[str, Any]:
        """Record strictly numeric RSI repair spend against today's UTC budget ledger."""
        safe_prov = sanitize_metric_identifier(provider_id, default="apollo_local", max_len=64)
        spend_usd = float(usd) if (not isinstance(usd, bool) and math.isfinite(float(usd))) else 0.0
        spend_tok = int(tokens) if not isinstance(tokens, bool) else 0
        spend_usd = max(0.0, spend_usd)
        spend_tok = max(0, spend_tok)

        now_utc = datetime.now(timezone.utc)
        day_key = now_utc.strftime("%Y-%m-%d")

        with self._lock:
            bucket = self._rsi_daily.setdefault(
                day_key,
                {"usd": 0.0, "tokens": 0, "repairs": 0, "providers": {}},
            )
            bucket["usd"] = round(float(bucket.get("usd", 0.0)) + spend_usd, 6)
            bucket["tokens"] = int(bucket.get("tokens", 0)) + spend_tok
            bucket["repairs"] = int(bucket.get("repairs", 0)) + 1

            provs = bucket.setdefault("providers", {})
            p_bucket = provs.setdefault(safe_prov, {"usd": 0.0, "tokens": 0, "repairs": 0})
            p_bucket["usd"] = round(float(p_bucket.get("usd", 0.0)) + spend_usd, 6)
            p_bucket["tokens"] = int(p_bucket.get("tokens", 0)) + spend_tok
            p_bucket["repairs"] = int(p_bucket.get("repairs", 0)) + 1

            # Retain up to 90 UTC days of RSI spend buckets
            cutoff_day = (now_utc - timedelta(days=90)).strftime("%Y-%m-%d")
            for existing_day in list(self._rsi_daily.keys()):
                if existing_day < cutoff_day:
                    self._rsi_daily.pop(existing_day, None)

            self._save_locked()
            return {
                "date_utc": day_key,
                "provider_id": safe_prov,
                "daily_usd": bucket["usd"],
                "daily_tokens": bucket["tokens"],
                "daily_repairs": bucket["repairs"],
            }


_DEFAULT_RSI_USAGE_TRACKER_LOCK = threading.Lock()
_DEFAULT_RSI_USAGE_TRACKER: Optional[AgentUsageTracker] = None


def _get_default_rsi_tracker() -> AgentUsageTracker:
    global _DEFAULT_RSI_USAGE_TRACKER
    with _DEFAULT_RSI_USAGE_TRACKER_LOCK:
        if _DEFAULT_RSI_USAGE_TRACKER is None:
            _DEFAULT_RSI_USAGE_TRACKER = AgentUsageTracker()
        return _DEFAULT_RSI_USAGE_TRACKER


def can_spend_rsi_repair(
    provider_id: str,
    estimated_usd: float,
    estimated_tokens: int,
    *,
    tracker: Optional[AgentUsageTracker] = None,
    rsi_settings: Optional[RsiSettingsConfig] = None,
    daily_usd_cap: Optional[float] = None,
    daily_token_cap: Optional[int] = None,
) -> Tuple[bool, str]:
    """Module-level helper delegating to ``AgentUsageTracker.can_spend_rsi_repair``."""
    active = tracker if tracker is not None else _get_default_rsi_tracker()
    return active.can_spend_rsi_repair(
        provider_id=provider_id,
        estimated_usd=estimated_usd,
        estimated_tokens=estimated_tokens,
        rsi_settings=rsi_settings,
        daily_usd_cap=daily_usd_cap,
        daily_token_cap=daily_token_cap,
    )


def record_rsi_repair_usage(
    provider_id: str,
    usd: float,
    tokens: int,
    *,
    tracker: Optional[AgentUsageTracker] = None,
) -> Dict[str, Any]:
    """Module-level helper delegating to ``AgentUsageTracker.record_rsi_repair_usage``."""
    active = tracker if tracker is not None else _get_default_rsi_tracker()
    return active.record_rsi_repair_usage(provider_id=provider_id, usd=usd, tokens=tokens)
