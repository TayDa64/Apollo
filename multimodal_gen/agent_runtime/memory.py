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

from .contracts import AGENT_RUNTIME_SCHEMA_VERSION, utc_now_iso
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
