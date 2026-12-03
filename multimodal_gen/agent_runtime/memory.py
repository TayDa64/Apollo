"""
History Threads, Persistent Memory, and Progressive Learning Store.

Addresses Future-Proof Consideration #1:
- Multi-thread history management with export/import snapshots for `.mmg` project files
- Structured persistent memory items (global & project-scoped) with confidence & decay
- Progressive learning from user turns, refinements, negative prompts, and explicit feedback
- Transparent inspection & forgetting (user always controls what Apollo remembers)
"""

from __future__ import annotations

from dataclasses import dataclass, field
import json
from pathlib import Path
import re
import threading
from typing import Any, Dict, List, Optional
import uuid

from .contracts import AGENT_RUNTIME_SCHEMA_VERSION, sanitize_metric_identifier, utc_now_iso
from .settings import resolve_agent_config_dir


@dataclass
class ThreadTurn:
    turn_id: str
    role: str  # "user" | "agent" | "system"
    text: str
    provider_id: str = ""
    suggested_prompt: str = ""
    timestamp_utc: str = field(default_factory=utc_now_iso)

    def to_dict(self) -> Dict[str, Any]:
        return {
            "turn_id": self.turn_id,
            "role": self.role,
            "text": self.text,
            "provider_id": self.provider_id,
            "suggested_prompt": self.suggested_prompt,
            "timestamp_utc": self.timestamp_utc,
        }

    @classmethod
    def from_dict(cls, data: Dict[str, Any]) -> "ThreadTurn":
        return cls(
            turn_id=str(data.get("turn_id", "") or f"turn_{uuid.uuid4().hex[:8]}"),
            role=str(data.get("role", "user")),
            text=str(data.get("text", "")),
            provider_id=str(data.get("provider_id", "")),
            suggested_prompt=str(data.get("suggested_prompt", "")),
            timestamp_utc=str(data.get("timestamp_utc", "") or utc_now_iso()),
        )


@dataclass
class ThreadRecord:
    thread_id: str
    title: str = "Session Thread"
    project_id: str = ""
    provider_id: str = "apollo_local"
    agency_mode: str = "one_click"
    created_at: str = field(default_factory=utc_now_iso)
    updated_at: str = field(default_factory=utc_now_iso)
    turns: List[ThreadTurn] = field(default_factory=list)
    summary: str = ""

    def to_dict(self) -> Dict[str, Any]:
        return {
            "thread_id": self.thread_id,
            "title": self.title,
            "project_id": self.project_id,
            "provider_id": self.provider_id,
            "agency_mode": self.agency_mode,
            "created_at": self.created_at,
            "updated_at": self.updated_at,
            "turns": [t.to_dict() for t in self.turns],
            "summary": self.summary,
        }

    @classmethod
    def from_dict(cls, data: Dict[str, Any]) -> "ThreadRecord":
        turns_raw = data.get("turns") or []
        return cls(
            thread_id=str(data.get("thread_id", "") or f"thread_{uuid.uuid4().hex[:8]}"),
            title=str(data.get("title", "Session Thread")),
            project_id=str(data.get("project_id", "")),
            provider_id=str(data.get("provider_id", "apollo_local")),
            agency_mode=str(data.get("agency_mode", "one_click")),
            created_at=str(data.get("created_at", "") or utc_now_iso()),
            updated_at=str(data.get("updated_at", "") or utc_now_iso()),
            turns=[ThreadTurn.from_dict(x) for x in turns_raw if isinstance(x, dict)],
            summary=str(data.get("summary", "")),
        )


@dataclass
class MemoryItem:
    """Single inspectable & forgettable unit of persistent/progressive learning."""

    memory_id: str
    scope: str  # "global" | "project"
    category: str  # "style_preference" | "instrument_affinity" | "avoid_pattern" | "tempo_habit" | "workflow_rule"
    key: str
    value: str
    confidence: float = 0.55
    evidence_count: int = 1
    source: str = "progressive_learning"  # "explicit_user" | "progressive_learning" | "feedback"
    project_id: str = ""
    updated_at: str = field(default_factory=utc_now_iso)

    def __post_init__(self) -> None:
        self.confidence = max(0.05, min(1.0, float(self.confidence)))
        self.evidence_count = max(1, int(self.evidence_count))

    def to_dict(self) -> Dict[str, Any]:
        return {
            "memory_id": self.memory_id,
            "scope": self.scope,
            "category": self.category,
            "key": self.key,
            "value": self.value,
            "confidence": round(self.confidence, 3),
            "evidence_count": self.evidence_count,
            "source": self.source,
            "project_id": self.project_id,
            "updated_at": self.updated_at,
        }

    @classmethod
    def from_dict(cls, data: Dict[str, Any]) -> "MemoryItem":
        return cls(
            memory_id=str(data.get("memory_id", "") or f"mem_{uuid.uuid4().hex[:8]}"),
            scope=str(data.get("scope", "global")),
            category=str(data.get("category", "workflow_rule")),
            key=str(data.get("key", "")).strip(),
            value=str(data.get("value", "")).strip(),
            confidence=float(data.get("confidence", 0.55) or 0.55),
            evidence_count=int(data.get("evidence_count", 1) or 1),
            source=str(data.get("source", "progressive_learning")),
            project_id=str(data.get("project_id", "")),
            updated_at=str(data.get("updated_at", "") or utc_now_iso()),
        )


_KNOWN_INSTRUMENT_CUES = (
    "krar", "masenqo", "washint", "kebero", "begena",
    "rhodes", "moog", "808", "upright bass", "synth bass",
    "trumpet", "saxophone", "strings", "piano", "pad", "organ",
)


class AgentMemoryStore:
    """
    Thread-safe store for history threads, persistent memory items,
    and progressive learning updates.
    """

    MAX_TURNS_PER_THREAD = 120
    MAX_THREADS = 64
    MAX_MEMORY_ITEMS = 128

    def __init__(self, storage_path: Optional[Path] = None) -> None:
        self._lock = threading.RLock()
        self._path = Path(storage_path) if storage_path is not None else (resolve_agent_config_dir() / "agent_memory.json")
        self._threads: Dict[str, ThreadRecord] = {}
        self._memories: Dict[str, MemoryItem] = {}
        self.feedback_store = ProducerFeedbackStore(self._path.parent / "rsi" / "feedback.jsonl")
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
                for t_raw in raw.get("threads", []) or []:
                    if isinstance(t_raw, dict):
                        rec = ThreadRecord.from_dict(t_raw)
                        self._threads[rec.thread_id] = rec
                for m_raw in raw.get("memories", []) or []:
                    if isinstance(m_raw, dict):
                        item = MemoryItem.from_dict(m_raw)
                        if item.key and not (
                            item.source == "progressive_learning"
                            and item.key in ("genre_auto", "genre_none", "genre_unknown", "genre_default", "genre_general")
                        ):
                            self._memories[item.memory_id] = item
        except Exception:
            self._threads = {}
            self._memories = {}

    def _save_locked(self) -> None:
        self._path.parent.mkdir(parents=True, exist_ok=True)
        payload = {
            "schema_version": AGENT_RUNTIME_SCHEMA_VERSION,
            "updated_at": utc_now_iso(),
            "threads": [t.to_dict() for t in self._threads.values()],
            "memories": [m.to_dict() for m in self._memories.values()],
        }
        tmp = self._path.with_suffix(".json.tmp")
        tmp.write_text(json.dumps(payload, indent=2), encoding="utf-8")
        tmp.replace(self._path)

    # ------------------------------------------------------------------
    # History Threads
    # ------------------------------------------------------------------
    def record_turn(
        self,
        thread_id: str,
        user_text: str,
        agent_text: str,
        provider_id: str = "apollo_local",
        suggested_prompt: str = "",
        agency_mode: str = "one_click",
        project_id: str = "",
    ) -> ThreadRecord:
        tid = (thread_id or "default").strip() or "default"
        now = utc_now_iso()
        with self._lock:
            rec = self._threads.get(tid)
            if rec is None:
                title = (user_text.strip()[:44] + ("..." if len(user_text.strip()) > 44 else "")) or "Session Thread"
                rec = ThreadRecord(
                    thread_id=tid,
                    title=title,
                    project_id=project_id,
                    provider_id=provider_id,
                    agency_mode=agency_mode,
                    created_at=now,
                    updated_at=now,
                )
                self._threads[tid] = rec
                self._prune_threads_locked()

            rec.provider_id = provider_id or rec.provider_id
            rec.agency_mode = agency_mode or rec.agency_mode
            if project_id:
                rec.project_id = project_id
            if user_text.strip():
                rec.turns.append(ThreadTurn(
                    turn_id=f"u_{uuid.uuid4().hex[:8]}",
                    role="user",
                    text=user_text.strip()[:2000],
                    provider_id=provider_id,
                    timestamp_utc=now,
                ))
            if agent_text.strip():
                rec.turns.append(ThreadTurn(
                    turn_id=f"a_{uuid.uuid4().hex[:8]}",
                    role="agent",
                    text=agent_text.strip()[:3000],
                    provider_id=provider_id,
                    suggested_prompt=suggested_prompt[:1000],
                    timestamp_utc=now,
                ))
            if len(rec.turns) > self.MAX_TURNS_PER_THREAD:
                rec.turns = rec.turns[-self.MAX_TURNS_PER_THREAD:]
            rec.updated_at = now
            self._save_locked()
            return ThreadRecord.from_dict(rec.to_dict())

    def get_thread_history(self, thread_id: str, max_turns: int = 12) -> List[Dict[str, str]]:
        tid = (thread_id or "default").strip() or "default"
        with self._lock:
            rec = self._threads.get(tid)
            if rec is None:
                return []
            return [
                {"role": t.role, "text": t.text[:600]}
                for t in rec.turns[-max(1, max_turns):]
            ]

    def list_threads(self, project_id: str = "") -> List[Dict[str, Any]]:
        with self._lock:
            threads = list(self._threads.values())
            if project_id:
                threads = [t for t in threads if t.project_id in ("", project_id)]
            threads.sort(key=lambda t: t.updated_at, reverse=True)
            return [
                {
                    "thread_id": t.thread_id,
                    "title": t.title,
                    "project_id": t.project_id,
                    "provider_id": t.provider_id,
                    "agency_mode": t.agency_mode,
                    "turn_count": len(t.turns),
                    "updated_at": t.updated_at,
                }
                for t in threads
            ]

    def export_thread_snapshot(self, thread_id: str) -> Optional[Dict[str, Any]]:
        with self._lock:
            rec = self._threads.get(thread_id)
            return rec.to_dict() if rec is not None else None

    def import_thread_snapshot(self, snapshot: Dict[str, Any]) -> ThreadRecord:
        rec = ThreadRecord.from_dict(snapshot)
        with self._lock:
            self._threads[rec.thread_id] = rec
            self._prune_threads_locked()
            self._save_locked()
            return ThreadRecord.from_dict(rec.to_dict())

    def _prune_threads_locked(self) -> None:
        if len(self._threads) <= self.MAX_THREADS:
            return
        ordered = sorted(self._threads.values(), key=lambda t: t.updated_at, reverse=True)
        self._threads = {t.thread_id: t for t in ordered[:self.MAX_THREADS]}

    # ------------------------------------------------------------------
    # Persistent Memory & Progressive Learning
    # ------------------------------------------------------------------
    def remember(
        self,
        key: str,
        value: str,
        category: str = "workflow_rule",
        scope: str = "global",
        project_id: str = "",
        source: str = "explicit_user",
        confidence: Optional[float] = None,
    ) -> MemoryItem:
        """Upsert or reinforce a persistent memory item using bounded EMA confidence."""
        clean_key = key.strip().lower().replace(" ", "_")
        clean_val = value.strip()
        if not clean_key or not clean_val:
            raise ValueError("Memory key and value must be non-empty")

        now = utc_now_iso()
        with self._lock:
            existing = self._find_memory_locked(clean_key, category, scope, project_id)
            if existing is not None:
                if existing.value.lower() == clean_val.lower():
                    # Reinforce matching preference (progressive learning)
                    existing.evidence_count += 1
                    delta = 0.12 if source == "explicit_user" else 0.08
                    existing.confidence = min(1.0, existing.confidence + delta * (1.0 - existing.confidence))
                else:
                    # Value shifted: adapt smoothly
                    existing.value = clean_val
                    existing.evidence_count += 1
                    existing.confidence = 0.85 if source == "explicit_user" else max(0.50, existing.confidence * 0.85)
                if source == "explicit_user":
                    existing.source = "explicit_user"
                existing.updated_at = now
                self._save_locked()
                return MemoryItem.from_dict(existing.to_dict())

            init_conf = confidence if confidence is not None else (0.90 if source == "explicit_user" else 0.55)
            item = MemoryItem(
                memory_id=f"mem_{uuid.uuid4().hex[:8]}",
                scope=scope if scope in ("global", "project") else "global",
                category=category,
                key=clean_key,
                value=clean_val,
                confidence=init_conf,
                evidence_count=1,
                source=source,
                project_id=project_id if scope == "project" else "",
                updated_at=now,
            )
            self._memories[item.memory_id] = item
            self._prune_memories_locked()
            self._save_locked()
            return MemoryItem.from_dict(item.to_dict())

    def forget(self, memory_id: str = "", key: str = "") -> int:
        """Delete a specific memory by ID or key. Returns count removed."""
        with self._lock:
            before = len(self._memories)
            if memory_id:
                self._memories.pop(memory_id, None)
            elif key:
                norm = key.strip().lower().replace(" ", "_")
                self._memories = {
                    mid: m for mid, m in self._memories.items() if m.key != norm
                }
            removed = before - len(self._memories)
            if removed > 0:
                self._save_locked()
            return removed

    def clear_all_memories(self) -> int:
        with self._lock:
            count = len(self._memories)
            self._memories.clear()
            self._save_locked()
            return count

    def record_feedback(self, signal: Dict[str, Any]) -> Dict[str, Any]:
        """
        Process explicit or implicit user learning feedback:
        - action="remember": store explicit studio rule/preference
        - action="forget": remove memory by memory_id or key
        - action="clear": clear all memories
        - action="accept" | "reject": adjust confidence of memories applied or genre/style affinity
        """
        action = str(signal.get("action", "")).strip().lower()
        if action == "remember":
            item = self.remember(
                key=str(signal.get("key", "") or f"note_{uuid.uuid4().hex[:4]}"),
                value=str(signal.get("value", "")),
                category=str(signal.get("category", "workflow_rule")),
                scope=str(signal.get("scope", "global")),
                project_id=str(signal.get("project_id", "")),
                source="explicit_user",
            )
            return {"status": "ok", "action": "remember", "memory": item.to_dict()}

        if action == "forget":
            removed = self.forget(
                memory_id=str(signal.get("memory_id", "")),
                key=str(signal.get("key", "")),
            )
            return {"status": "ok", "action": "forget", "removed": removed}

        if action == "clear":
            removed = self.clear_all_memories()
            return {"status": "ok", "action": "clear", "removed": removed}

        if action in ("accept", "reject"):
            target_ids = signal.get("memory_ids") or []
            updated = 0
            with self._lock:
                for mid in target_ids:
                    item = self._memories.get(str(mid))
                    if item is None:
                        continue
                    if action == "accept":
                        item.confidence = min(1.0, item.confidence + 0.08)
                        item.evidence_count += 1
                    else:
                        item.confidence = max(0.05, item.confidence - 0.15)
                    item.updated_at = utc_now_iso()
                    updated += 1
                # Drop decayed low-confidence learned items (keep explicit user notes)
                self._memories = {
                    mid: m for mid, m in self._memories.items()
                    if m.source == "explicit_user" or m.confidence >= 0.20
                }
                if updated > 0:
                    self._save_locked()
            return {"status": "ok", "action": action, "updated": updated}

        return {"status": "ignored", "action": action}

    def observe_turn_for_learning(
        self,
        user_message: str,
        negative_prompt: str = "",
        matched_genre: str = "",
        bpm: int = 0,
        project_id: str = "",
    ) -> List[MemoryItem]:
        """
        Progressive learning observer: extracts durable production habits from
        user turns (genres, instruments, exclusions, explicit 'always/prefer' cues).
        """
        learned: List[MemoryItem] = []
        lower = user_message.lower().strip()

        # Explicit remember phrasing: "always use warm analog", "remember: I prefer..."
        explicit_match = re.search(
            r"\b(?:remember(?:\s+that)?|always\s+use|i\s+prefer)[\s:,]+([^\.\!\?]{4,100})",
            lower,
        )
        if explicit_match:
            phrase = explicit_match.group(1).strip(" ,;:")
            if phrase:
                slug = re.sub(r"[^a-z0-9]+", "_", phrase[:24]).strip("_") or uuid.uuid4().hex[:6]
                learned.append(self.remember(
                    key="user_preference_" + slug,
                    value=phrase,
                    category="workflow_rule",
                    scope="global",
                    source="explicit_user",
                ))

        # Genre affinity reinforcement (ignore non-genre UI sentinels like "auto")
        norm_genre = matched_genre.strip().lower().replace("-", "_").replace(" ", "_")
        if norm_genre and norm_genre not in ("auto", "auto_detect", "none", "unknown", "default", "general", "instrumental"):
            learned.append(self.remember(
                key=f"genre_{norm_genre}",
                value=f"Frequently produces {norm_genre.replace('_', ' ')}",
                category="style_preference",
                scope="global",
                source="progressive_learning",
                confidence=0.52,
            ))

        # Instrument affinity detection (word-boundary safe; ignore hardware MPC/drum pads)
        scrubbed_for_inst = re.sub(r"\b(?:mpc|drum|sample|16)\s+pads?\b|\bpad\s+(?:bank|mode|grid|chop)\b", " ", lower)
        for inst in _KNOWN_INSTRUMENT_CUES:
            if re.search(rf"\b{re.escape(inst)}s?\b", scrubbed_for_inst):
                learned.append(self.remember(
                    key=f"instrument_{inst.replace(' ', '_')}",
                    value=f"Likes using {inst}",
                    category="instrument_affinity",
                    scope="global",
                    source="progressive_learning",
                    confidence=0.52,
                ))

        # Negative prompt / avoid pattern detection
        if negative_prompt.strip():
            for token in [p.strip() for p in negative_prompt.split(",") if p.strip()][:3]:
                if len(token) >= 3:
                    avoid_slug = re.sub(r"[^a-z0-9]+", "_", token.lower()).strip("_")[:24] or uuid.uuid4().hex[:6]
                    learned.append(self.remember(
                        key=f"avoid_{avoid_slug}",
                        value=f"Avoids {token}",
                        category="avoid_pattern",
                        scope="project" if project_id else "global",
                        project_id=project_id,
                        source="progressive_learning",
                        confidence=0.58,
                    ))

        # Tempo habit (bucketed so we don't spam per-BPM entries)
        if 50 <= bpm <= 220:
            bucket = (bpm // 10) * 10
            learned.append(self.remember(
                key=f"tempo_band_{bucket}",
                value=f"Often works around {bucket}-{bucket + 9} BPM",
                category="tempo_habit",
                scope="global",
                source="progressive_learning",
                confidence=0.45,
            ))

        return learned

    def retrieve_relevant_memories(
        self,
        query: str = "",
        project_id: str = "",
        max_items: int = 6,
        min_confidence: float = 0.50,
    ) -> List[MemoryItem]:
        """Return top high-confidence memories relevant to the active turn."""
        q_tokens = set(re.findall(r"[a-z0-9_]+", (query or "").lower()))
        with self._lock:
            candidates: List[tuple[float, MemoryItem]] = []
            for item in self._memories.values():
                if item.scope == "project" and (not project_id or item.project_id != project_id):
                    continue
                if item.confidence < min_confidence and item.source != "explicit_user":
                    continue
                text_tokens = set(re.findall(r"[a-z0-9_]+", f"{item.key} {item.value}".lower()))
                overlap = len(q_tokens & text_tokens)
                score = item.confidence + (0.25 if item.source == "explicit_user" else 0.0) + (0.15 * min(overlap, 3))
                candidates.append((score, item))
            candidates.sort(key=lambda pair: (pair[0], pair[1].evidence_count), reverse=True)
            return [MemoryItem.from_dict(m.to_dict()) for _, m in candidates[:max_items]]

    def list_memories(self, project_id: str = "") -> List[Dict[str, Any]]:
        with self._lock:
            items = [
                m for m in self._memories.values()
                if not project_id or m.scope == "global" or m.project_id == project_id
            ]
            items.sort(key=lambda m: (m.source == "explicit_user", m.confidence, m.evidence_count), reverse=True)
            return [m.to_dict() for m in items]

    def snapshot_dict(self, project_id: str = "") -> Dict[str, Any]:
        return {
            "schema_version": AGENT_RUNTIME_SCHEMA_VERSION,
            "memories": self.list_memories(project_id=project_id),
            "threads": self.list_threads(project_id=project_id),
        }

    def _find_memory_locked(
        self, key: str, category: str, scope: str, project_id: str
    ) -> Optional[MemoryItem]:
        for item in self._memories.values():
            if item.key == key and item.category == category and item.scope == scope:
                if scope == "global" or item.project_id == project_id:
                    return item
        return None

    def _prune_memories_locked(self) -> None:
        if len(self._memories) <= self.MAX_MEMORY_ITEMS:
            return
        ordered = sorted(
            self._memories.values(),
            key=lambda m: (m.source == "explicit_user", m.confidence, m.evidence_count, m.updated_at),
            reverse=True,
        )
        self._memories = {m.memory_id: m for m in ordered[:self.MAX_MEMORY_ITEMS]}

    # ------------------------------------------------------------------
    # Slice 5A Local Zero-PII ProducerFeedbackV1 Forwarding
    # ------------------------------------------------------------------
    def record_producer_feedback(self, payload: Dict[str, Any]) -> Dict[str, Any]:
        """Validate & append a strictly zero-PII ``ProducerFeedbackV1`` record to ``rsi/feedback.jsonl``."""
        return self.feedback_store.record_producer_feedback(payload)

    def query_producer_feedback(
        self,
        *,
        genre_id: str = "",
        session_id: str = "",
        signal_type: str = "",
        section: str = "",
        track: str = "",
        has_opinion: bool = False,
        limit: int = 0,
    ) -> List[Dict[str, Any]]:
        """Query local ``ProducerFeedbackV1`` records filtered by genre, session, signal, or critique targets."""
        return self.feedback_store.query(
            genre_id=genre_id,
            session_id=session_id,
            signal_type=signal_type,
            section=section,
            track=track,
            has_opinion=has_opinion,
            limit=limit,
        )

    def aggregate_producer_feedback(self, genre_id: str = "") -> Dict[str, Any]:
        """Aggregate local ``ProducerFeedbackV1`` signals & edit deltas for GEPA reflection."""
        return self.feedback_store.aggregate(genre_id=genre_id)


# =============================================================================
# Slice 5A Local Zero-PII ProducerFeedbackV1 Store (~/.apollo/rsi/feedback.jsonl)
# =============================================================================

_PII_PATH_RE = re.compile(r"(?:[A-Za-z]:\\[^\s,;]+|/(?:Users|home|var|tmp|mnt|etc)/[^\s,;]+)")
_PII_URL_RE = re.compile(r"https?://\S+", re.IGNORECASE)
_PII_EMAIL_RE = re.compile(r"\b[A-Za-z0-9._%+\-]+@[A-Za-z0-9.\-]+\.[A-Za-z]{2,}\b")


def _scrub_zero_pii_note(raw: Any, max_len: int = 120) -> Optional[str]:
    text = str(raw or "").strip()
    if not text:
        return None
    text = _PII_URL_RE.sub("[redacted_url]", text)
    text = _PII_EMAIL_RE.sub("[redacted_email]", text)
    text = _PII_PATH_RE.sub("[redacted_path]", text)
    text = re.sub(r"\s+", " ", text).strip()
    return text[:max_len] if text else None


def _scrub_zero_pii_markdown(raw: Any, max_len: int = 2000) -> Optional[str]:
    """Sanitize accidental local paths, emails, and URLs while preserving musical Markdown."""
    if raw is None:
        return None
    text = str(raw).replace("\r\n", "\n").replace("\r", "\n").strip()
    if not text:
        return None
    text = _PII_URL_RE.sub("[redacted_url]", text)
    text = _PII_EMAIL_RE.sub("[redacted_email]", text)
    text = _PII_PATH_RE.sub("[redacted_path]", text)
    text = re.sub(r"\n{3,}", "\n\n", text).strip()
    return text[:max_len] if text else None


def _sanitize_critique_labels(
    raw: Any,
    *,
    max_items: int = 32,
    max_len: int = 64,
) -> List[str]:
    """Sanitize section/track highlight label lists with zero-PII scrubbing and deduplication."""
    items: List[Any]
    if isinstance(raw, (list, tuple)):
        items = list(raw)
    elif isinstance(raw, str) and raw.strip():
        items = [part for part in raw.split(",") if part.strip()]
    else:
        return []

    out: List[str] = []
    seen_lower: set[str] = set()
    for item in items:
        cleaned = _scrub_zero_pii_note(item, max_len=max_len)
        if not cleaned:
            continue
        low = cleaned.lower()
        if low in seen_lower:
            continue
        seen_lower.add(low)
        out.append(cleaned)
        if len(out) >= max_items:
            break
    return out


def _sanitize_highlighted_bar_ranges(raw: Any, *, max_items: int = 32) -> List[tuple[int, int]]:
    """Sanitize ``highlighted_bar_ranges`` into validated ``(start_bar, end_bar)`` pairs."""
    if not isinstance(raw, (list, tuple)):
        return []
    out: List[tuple[int, int]] = []
    seen: set[tuple[int, int]] = set()
    for pair in raw:
        if not isinstance(pair, (list, tuple)) or len(pair) != 2:
            continue
        a_raw, b_raw = pair[0], pair[1]
        if isinstance(a_raw, bool) or isinstance(b_raw, bool):
            continue
        try:
            a, b = int(a_raw), int(b_raw)
        except (TypeError, ValueError):
            continue
        if a < 0 or b < 0:
            continue
        if a > b:
            a, b = b, a
        key = (a, b)
        if key in seen:
            continue
        seen.add(key)
        out.append(key)
        if len(out) >= max_items:
            break
    return out


def _sanitize_hash_token(raw: Any) -> Optional[str]:
    text = str(raw or "").strip()
    if not text:
        return None
    cleaned = re.sub(r"[^A-Za-z0-9_\-:]+", "", text)[:64]
    return cleaned or None


def _normalize_genre_token(raw: Any) -> str:
    text = str(raw or "").strip().lower()
    if not text:
        return "unknown"
    text = re.sub(r"[^a-z0-9]+", "_", text)
    text = re.sub(r"_+", "_", text).strip("_")
    return text[:48] or "unknown"


def _build_reference_delta(ref_fp: Dict[str, Any]) -> Optional[Dict[str, Any]]:
    """Convert a numeric `/analyze` reference fingerprint into a zero-PII ``ProducerEditDeltaV1`` dict."""
    if not isinstance(ref_fp, dict) or not ref_fp:
        return None
    parts: List[str] = []
    bpm_raw = ref_fp.get("bpm")
    if isinstance(bpm_raw, (int, float)) and not isinstance(bpm_raw, bool) and 30 <= float(bpm_raw) <= 220:
        parts.append(f"ref_bpm={round(float(bpm_raw), 1)}")
    key_raw = str(ref_fp.get("key") or "").strip()
    if key_raw and re.match(r"^[A-Ga-g](#|b)?$", key_raw):
        parts.append(f"ref_key={key_raw}")
    mode_raw = str(ref_fp.get("mode") or ref_fp.get("scale") or "").strip().lower()
    if mode_raw and re.match(r"^[a-z0-9_]{2,24}$", mode_raw):
        parts.append(f"ref_mode={mode_raw}")
    for metric_k in ("warmth", "brightness", "swing", "energy", "sub_bass"):
        val = ref_fp.get(metric_k)
        if isinstance(val, (int, float)) and not isinstance(val, bool):
            parts.append(f"{metric_k}={round(float(val), 3)}")
    if not parts:
        return None
    delta: Dict[str, Any] = {
        "target_role": "reference",
        "notes": "; ".join(parts)[:120],
    }
    swing_delta = ref_fp.get("swing_delta")
    if isinstance(swing_delta, (int, float)) and not isinstance(swing_delta, bool):
        delta["swing_delta"] = max(-0.5, min(0.5, round(float(swing_delta), 4)))
    bpm_delta = ref_fp.get("bpm_delta")
    if isinstance(bpm_delta, (int, float)) and not isinstance(bpm_delta, bool):
        delta["bpm_delta"] = max(-100.0, min(100.0, round(float(bpm_delta), 2)))
    return delta


class ProducerFeedbackStore:
    """
    Thread-safe, local-only, strictly zero-PII JSONL store for ``ProducerFeedbackV1``
    records (default path: ``~/.apollo/rsi/feedback.jsonl``).

    Captures:
    - Binary keep/export (+1, dwell >= 60s) vs undo/regenerate (-1, dwell < 30s) outcomes
    - Multi-take ``(chosen_plan_hash, rejected_plan_hash)`` DPO pairs
    - ``ProducerEditDeltaV1`` structural manual edit diffs
    - Reference ``/analyze`` acoustic fingerprints (strictly numeric/musical, zero file paths)
    """

    def __init__(self, feedback_path: Optional[Path] = None) -> None:
        self._lock = threading.RLock()
        self._path = (
            Path(feedback_path)
            if feedback_path is not None
            else (resolve_agent_config_dir() / "rsi" / "feedback.jsonl")
        )

    @property
    def storage_path(self) -> Path:
        return self._path

    def record_producer_feedback(self, payload: Dict[str, Any]) -> Dict[str, Any]:
        """Validate, sanitize for zero-PII, and append a ``ProducerFeedbackV1`` line."""
        from apollo_colab_kit.schemas.rsi_records import ProducerEditDeltaV1, ProducerFeedbackV1

        if not isinstance(payload, dict):
            raise ValueError("Producer feedback payload must be a dict")

        raw_signal = str(payload.get("signal_type") or "").strip().lower()
        dwell_raw = payload.get("dwell_seconds")
        dwell_val: Optional[float] = None
        if isinstance(dwell_raw, (int, float)) and not isinstance(dwell_raw, bool) and float(dwell_raw) >= 0.0:
            dwell_val = round(float(dwell_raw), 3)

        # Sanitize additive Slice 7 Markdown critique & highlight targets (zero-PII)
        clean_opinion = _scrub_zero_pii_markdown(payload.get("opinion_markdown"))
        clean_sections = _sanitize_critique_labels(payload.get("highlighted_sections"))
        clean_bar_ranges = _sanitize_highlighted_bar_ranges(payload.get("highlighted_bar_ranges"))
        clean_tracks = _sanitize_critique_labels(payload.get("highlighted_tracks"))

        # Infer signal_type if omitted
        if not raw_signal:
            if payload.get("chosen_plan_hash") and payload.get("rejected_plan_hash"):
                raw_signal = "take_selected"
            elif payload.get("edit_deltas") or clean_opinion or clean_sections or clean_tracks or clean_bar_ranges:
                raw_signal = "kept" if payload.get("binary_label") == 1 else "manual_edit"
            elif payload.get("reference_fingerprint"):
                raw_signal = "reference_analysis"
            elif dwell_val is not None and dwell_val >= 60.0:
                raw_signal = "kept"
            elif dwell_val is not None and dwell_val < 30.0:
                raw_signal = "undone"
            else:
                raw_signal = "kept"

        # Determine binary_label (+1 kept/exported >= 60s; -1 undone/regenerated < 30s)
        raw_binary = payload.get("binary_label")
        binary_label: Optional[int] = None
        if raw_binary in (1, -1) and not isinstance(raw_binary, bool):
            binary_label = int(raw_binary)
        elif raw_signal in ("kept", "exported"):
            if dwell_val is None or dwell_val >= 60.0 or raw_signal == "exported":
                binary_label = 1
        elif raw_signal in ("undone", "regenerated"):
            if dwell_val is None or dwell_val < 30.0:
                binary_label = -1
        elif raw_signal == "take_selected" and payload.get("chosen_plan_hash"):
            binary_label = 1

        # Sanitize edit_deltas strictly into ProducerEditDeltaV1
        clean_deltas: List[ProducerEditDeltaV1] = []
        raw_deltas = payload.get("edit_deltas")
        if isinstance(raw_deltas, list):
            for entry in raw_deltas[:16]:
                if not isinstance(entry, dict):
                    continue
                d_kwargs: Dict[str, Any] = {}
                if entry.get("target_role"):
                    d_kwargs["target_role"] = sanitize_metric_identifier(entry["target_role"], default="track", max_len=32)
                if entry.get("octave_shift") is not None and not isinstance(entry["octave_shift"], bool):
                    d_kwargs["octave_shift"] = max(-4, min(4, int(entry["octave_shift"])))
                if entry.get("density_ratio") is not None and not isinstance(entry["density_ratio"], bool):
                    d_kwargs["density_ratio"] = max(0.0, min(4.0, round(float(entry["density_ratio"]), 4)))
                if entry.get("swing_delta") is not None and not isinstance(entry["swing_delta"], bool):
                    d_kwargs["swing_delta"] = max(-0.5, min(0.5, round(float(entry["swing_delta"]), 4)))
                if entry.get("bpm_delta") is not None and not isinstance(entry["bpm_delta"], bool):
                    d_kwargs["bpm_delta"] = max(-100.0, min(100.0, round(float(entry["bpm_delta"]), 2)))
                if entry.get("instrument_from"):
                    d_kwargs["instrument_from"] = sanitize_metric_identifier(entry["instrument_from"], default="inst", max_len=48)
                if entry.get("instrument_to"):
                    d_kwargs["instrument_to"] = sanitize_metric_identifier(entry["instrument_to"], default="inst", max_len=48)
                br = entry.get("bar_range")
                if isinstance(br, (list, tuple)) and len(br) == 2:
                    if not isinstance(br[0], bool) and not isinstance(br[1], bool):
                        a, b = int(br[0]), int(br[1])
                        if 1 <= a <= b:
                            d_kwargs["bar_range"] = (a, b)
                clean_note = _scrub_zero_pii_note(entry.get("notes"))
                if clean_note:
                    d_kwargs["notes"] = clean_note
                if d_kwargs:
                    clean_deltas.append(ProducerEditDeltaV1.model_validate(d_kwargs))

        # Convert optional reference_fingerprint safely into a zero-PII delta
        ref_fp = payload.get("reference_fingerprint")
        if isinstance(ref_fp, dict):
            ref_delta_dict = _build_reference_delta(ref_fp)
            if ref_delta_dict is not None:
                clean_deltas.append(ProducerEditDeltaV1.model_validate(ref_delta_dict))

        verifier_reward_raw = payload.get("verifier_reward")
        verifier_reward: Optional[float] = None
        if isinstance(verifier_reward_raw, (int, float)) and not isinstance(verifier_reward_raw, bool):
            verifier_reward = max(0.0, min(1.0, round(float(verifier_reward_raw), 6)))

        fb_id = sanitize_metric_identifier(
            payload.get("feedback_id") or f"fb_{uuid.uuid4().hex[:12]}",
            default=f"fb_{uuid.uuid4().hex[:12]}",
            max_len=64,
        )
        sess_id = sanitize_metric_identifier(
            payload.get("session_id") or "session_default",
            default="session_default",
            max_len=64,
        )
        genre_id = _normalize_genre_token(payload.get("genre_id") or "unknown")
        prov_tag = (
            sanitize_metric_identifier(payload.get("provider_tag"), default="apollo_local", max_len=64)
            if payload.get("provider_tag")
            else None
        )

        record_payload: Dict[str, Any] = {
            "schema_version": "apollo_feedback_v1",
            "feedback_id": fb_id,
            "session_id": sess_id,
            "timestamp_utc": str(payload.get("timestamp_utc") or "").strip() or utc_now_iso(),
            "genre_id": genre_id,
            "signal_type": raw_signal,
            "binary_label": binary_label,
            "plan_hash": _sanitize_hash_token(payload.get("plan_hash")),
            "chosen_plan_hash": _sanitize_hash_token(payload.get("chosen_plan_hash")),
            "rejected_plan_hash": _sanitize_hash_token(payload.get("rejected_plan_hash")),
            "dwell_seconds": dwell_val,
            "edit_deltas": [d.model_dump(mode="json", exclude_none=True) for d in clean_deltas],
            "verifier_reward": verifier_reward,
            "provider_tag": prov_tag,
            "opinion_markdown": clean_opinion,
            "highlighted_sections": clean_sections,
            "highlighted_bar_ranges": clean_bar_ranges,
            "highlighted_tracks": clean_tracks,
        }
        record = ProducerFeedbackV1.model_validate(record_payload)

        record_dict = record.to_schema_dict()
        line = json.dumps(record_dict, ensure_ascii=True, separators=(",", ":"))
        with self._lock:
            self._path.parent.mkdir(parents=True, exist_ok=True)
            with self._path.open("a", encoding="utf-8") as fh:
                fh.write(line + "\n")
        return record_dict

    def _read_all_locked(self) -> List[Dict[str, Any]]:
        if not self._path.exists():
            return []
        records: List[Dict[str, Any]] = []
        try:
            for raw_line in self._path.read_text(encoding="utf-8").splitlines():
                s = raw_line.strip()
                if not s:
                    continue
                try:
                    parsed = json.loads(s)
                    if isinstance(parsed, dict) and parsed.get("schema_version") == "apollo_feedback_v1":
                        records.append(parsed)
                except json.JSONDecodeError:
                    continue
        except OSError:
            return []
        return records

    def query(
        self,
        *,
        genre_id: str = "",
        session_id: str = "",
        signal_type: str = "",
        section: str = "",
        track: str = "",
        has_opinion: bool = False,
        limit: int = 0,
    ) -> List[Dict[str, Any]]:
        """Return matching ``ProducerFeedbackV1`` dicts (newest-last chronological order)."""
        norm_genre = _normalize_genre_token(genre_id) if genre_id.strip() else ""
        norm_sess = sanitize_metric_identifier(session_id, default="", max_len=64) if session_id.strip() else ""
        norm_sig = signal_type.strip().lower()
        norm_section = section.strip().lower()
        norm_track = track.strip().lower()
        with self._lock:
            rows = self._read_all_locked()
        out: List[Dict[str, Any]] = []
        for row in rows:
            if norm_genre and _normalize_genre_token(row.get("genre_id")) != norm_genre:
                continue
            if norm_sess and str(row.get("session_id") or "") != norm_sess:
                continue
            if norm_sig and str(row.get("signal_type") or "").lower() != norm_sig:
                continue
            if has_opinion and not str(row.get("opinion_markdown") or "").strip():
                continue
            if norm_section:
                row_secs = [str(s).strip().lower() for s in (row.get("highlighted_sections") or []) if str(s or "").strip()]
                if not any(norm_section == s or norm_section in s for s in row_secs):
                    continue
            if norm_track:
                row_trks = [str(t).strip().lower() for t in (row.get("highlighted_tracks") or []) if str(t or "").strip()]
                if not any(norm_track == t or norm_track in t for t in row_trks):
                    continue
            out.append(row)
        if limit > 0:
            return out[-limit:]
        return out

    def list_genres(self) -> List[str]:
        """Return sorted distinct genre IDs present in local feedback store."""
        with self._lock:
            rows = self._read_all_locked()
        return sorted({
            _normalize_genre_token(r.get("genre_id"))
            for r in rows
            if r.get("genre_id") and _normalize_genre_token(r.get("genre_id")) != "unknown"
        })

    def aggregate(self, genre_id: str = "") -> Dict[str, Any]:
        """Aggregate signal counts, session diversity, keep rate, DPO pairs, and edit deltas."""
        rows = self.query(genre_id=genre_id)
        sessions: set[str] = set()
        pos_count = 0
        neg_count = 0
        dpo_pairs = 0
        manual_edits = 0
        ref_count = 0
        rewards: List[float] = []

        swing_deltas: List[float] = []
        bpm_deltas: List[float] = []
        density_by_role: Dict[str, List[float]] = {}
        octave_by_role: Dict[str, List[int]] = {}
        instrument_swaps: Dict[str, int] = {}
        negative_notes: List[str] = []
        critique_count = 0
        highlighted_section_counts: Dict[str, int] = {}
        highlighted_track_counts: Dict[str, int] = {}
        opinion_excerpts: List[Dict[str, Any]] = []

        for row in rows:
            sid = str(row.get("session_id") or "")
            if sid:
                sessions.add(sid)
            lbl = row.get("binary_label")
            if lbl == 1:
                pos_count += 1
            elif lbl == -1:
                neg_count += 1
            sig = str(row.get("signal_type") or "")
            if sig == "take_selected" and row.get("chosen_plan_hash") and row.get("rejected_plan_hash"):
                dpo_pairs += 1
            elif sig == "manual_edit":
                manual_edits += 1
            elif sig == "reference_analysis":
                ref_count += 1
            rw = row.get("verifier_reward")
            if isinstance(rw, (int, float)) and not isinstance(rw, bool):
                rewards.append(float(rw))

            row_sections = [
                str(s).strip()
                for s in (row.get("highlighted_sections") or [])
                if str(s or "").strip()
            ]
            row_tracks = [
                str(t).strip()
                for t in (row.get("highlighted_tracks") or [])
                if str(t or "").strip()
            ]
            for sec in row_sections:
                highlighted_section_counts[sec] = highlighted_section_counts.get(sec, 0) + 1
            for trk in row_tracks:
                highlighted_track_counts[trk] = highlighted_track_counts.get(trk, 0) + 1

            raw_opinion = str(row.get("opinion_markdown") or "").strip()
            if raw_opinion:
                critique_count += 1
                one_line = re.sub(r"\s+", " ", raw_opinion).strip()
                opinion_excerpts.append({
                    "feedback_id": str(row.get("feedback_id") or ""),
                    "binary_label": lbl,
                    "highlighted_sections": row_sections,
                    "highlighted_tracks": row_tracks,
                    "opinion": one_line[:240],
                })
                if lbl == -1 or (lbl is None and sig in ("manual_edit", "undone", "regenerated")):
                    scope_parts: List[str] = []
                    if row_sections:
                        scope_parts.append(", ".join(row_sections[:3]))
                    if row_tracks:
                        scope_parts.append("tracks: " + ", ".join(row_tracks[:3]))
                    prefix = f"[{' | '.join(scope_parts)}] " if scope_parts else ""
                    negative_notes.append(f"{prefix}{one_line[:160]}")

            for delta in (row.get("edit_deltas") or []):
                if not isinstance(delta, dict):
                    continue
                role = str(delta.get("target_role") or "global").strip().lower()
                if isinstance(delta.get("swing_delta"), (int, float)):
                    swing_deltas.append(float(delta["swing_delta"]))
                if isinstance(delta.get("bpm_delta"), (int, float)):
                    bpm_deltas.append(float(delta["bpm_delta"]))
                if isinstance(delta.get("density_ratio"), (int, float)):
                    density_by_role.setdefault(role, []).append(float(delta["density_ratio"]))
                if isinstance(delta.get("octave_shift"), int):
                    octave_by_role.setdefault(role, []).append(int(delta["octave_shift"]))
                inst_from = str(delta.get("instrument_from") or "").strip()
                inst_to = str(delta.get("instrument_to") or "").strip()
                if inst_from and inst_to:
                    swap_key = f"{inst_from}->{inst_to}"
                    instrument_swaps[swap_key] = instrument_swaps.get(swap_key, 0) + 1
                note = str(delta.get("notes") or "").strip()
                if note and lbl == -1:
                    negative_notes.append(note)

        labeled_total = pos_count + neg_count
        keep_rate = round(pos_count / float(labeled_total), 4) if labeled_total > 0 else 0.5
        avg_reward = round(sum(rewards) / float(len(rewards)), 4) if rewards else 0.0

        return {
            "genre_id": _normalize_genre_token(genre_id) if genre_id.strip() else "all",
            "total_signals": len(rows),
            "distinct_sessions": len(sessions),
            "positive_count": pos_count,
            "negative_count": neg_count,
            "keep_rate": keep_rate,
            "avg_verifier_reward": avg_reward,
            "dpo_pair_count": dpo_pairs,
            "manual_edit_count": manual_edits,
            "reference_count": ref_count,
            "critique_count": critique_count,
            "highlighted_section_counts": highlighted_section_counts,
            "highlighted_track_counts": highlighted_track_counts,
            "opinion_excerpts": opinion_excerpts[-8:],
            "edit_delta_summary": {
                "mean_swing_delta": round(sum(swing_deltas) / len(swing_deltas), 4) if swing_deltas else 0.0,
                "swing_samples": len(swing_deltas),
                "mean_bpm_delta": round(sum(bpm_deltas) / len(bpm_deltas), 2) if bpm_deltas else 0.0,
                "bpm_samples": len(bpm_deltas),
                "mean_density_ratio_by_role": {
                    r: round(sum(vals) / len(vals), 4)
                    for r, vals in density_by_role.items()
                    if vals
                },
                "mean_octave_shift_by_role": {
                    r: round(sum(vals) / len(vals), 2)
                    for r, vals in octave_by_role.items()
                    if vals
                },
                "instrument_swaps": instrument_swaps,
            },
            "negative_notes": list(dict.fromkeys(negative_notes))[:8],
            "eligible_for_gepa": len(rows) >= 5 and len(sessions) >= 2,
        }
