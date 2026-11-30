"""3-Source Gerstgrasser Accumulation Exporter & CI Zero-Golden-Leakage Enforcer.

Implements Apollo's Slow-Loop Distillation Exporter (Blueprint §5.3 & §5.5):
- 100% pure Python (stdlib + Pydantic v2 + ``mido`` + ``PyYAML`` ONLY).
- Outputs ``RsiBundleManifestV1`` (``rsi_bundle_manifest.json``) + JSONL shards:
  * ``sft.jsonl``
  * ``dpo.jsonl``
  * ``kto.jsonl``
  * ``grpo_prompts.jsonl``
- Hard Gerstgrasser anti-collapse mix invariants (raising ``ManifestConstraintError``):
  * ``human_midi_ratio >= 0.30`` (permanent real-data floor, never evicted)
  * ``frontier_distill_ratio <= 0.50`` (requires ``G_hard == 1``, ``R_det >= 0.85``, novelty deduped)
  * ``studio_pref_ratio <= 0.20``
  * ``self_local_synthetic_ratio <= 0.10`` (hard cap)
  * ``max_synthetic_depth <= 1`` (generational lineage enforcement)
- CI-enforced Zero Golden Fixture Leakage against ``tests/fixtures/golden_prompts.json``:
  * (a) exact normalized text match,
  * (b) token-set Jaccard ``>= 0.60``, AND
  * (c) structural plan hash match.
"""

from __future__ import annotations

import hashlib
import json
import math
import re
from collections import Counter
from dataclasses import dataclass, field
from datetime import datetime, timezone
from pathlib import Path
from typing import Any, Dict, Iterable, List, Literal, Mapping, Optional, Sequence, Set, Tuple, Union

from .genre_packs import normalize_genre_key, resolve_genre_pack
from .midi_anchor import load_human_midi_anchor
from .prompt_sweep import normalize_prompt_text, token_jaccard_similarity
from .schemas.rsi_records import (
    RSI_MANIFEST_SCHEMA_VERSION,
    PreferenceRecordV1,
    ProducerFeedbackV1,
    RsiBundleManifestV1,
)
from .schemas.score_plan import ScorePlanV1
from .verifiers.midi_features import extract_plan_fingerprint, jaccard_similarity
from .verifiers.rewards import composite_grpo_reward

MIN_HUMAN_MIDI_RATIO = 0.30
MAX_FRONTIER_TEACHER_RATIO = 0.50
MAX_STUDIO_FEEDBACK_RATIO = 0.20
MAX_SELF_LOCAL_SYNTHETIC_RATIO = 0.10
MAX_SYNTHETIC_DEPTH = 1
MIN_FRONTIER_R_DET = 0.85
DEFAULT_GOLDEN_JACCARD_THRESHOLD = 0.60
DEFAULT_FRONTIER_NOVELTY_JACCARD_THRESHOLD = 0.85

LeakageReasonLiteral = Literal["exact_text", "token_jaccard", "structural_hash"]
StrictLeakageModeLiteral = Literal["filter", "raise"]

_PROMPT_BPM_RE = re.compile(r"\b(\d{2,3}(?:\.\d+)?)\s*bpm\b", re.IGNORECASE)
_PROMPT_KEY_MODE_RE = re.compile(
    r"\bin\s+([A-G][#b]?)\s+(major|minor|dorian|phrygian|lydian|mixolydian|locrian)\b",
    re.IGNORECASE,
)


class ManifestConstraintError(ValueError):
    """Raised whenever Gerstgrasser anti-collapse or strict golden-leakage invariants fail."""


@dataclass(frozen=True)
class LeakageMatch:
    """Single detected overlap between a candidate training record and a golden fixture."""

    record_id: str
    golden_id: str
    reason: LeakageReasonLiteral
    jaccard: float
    prompt_preview: str

    def to_dict(self) -> Dict[str, Any]:
        return {
            "record_id": self.record_id,
            "golden_id": self.golden_id,
            "reason": self.reason,
            "jaccard": round(float(self.jaccard), 6),
            "prompt_preview": self.prompt_preview,
        }


@dataclass(frozen=True)
class LeakageReport:
    """Result of checking a candidate record set against ``tests/fixtures/golden_prompts.json``."""

    checked_records: int
    golden_count: int
    golden_prompts_sha256: str
    overlap_count: int
    zero_leakage: bool
    matches: List[LeakageMatch] = field(default_factory=list)

    def to_dict(self) -> Dict[str, Any]:
        return {
            "checked_records": self.checked_records,
            "golden_count": self.golden_count,
            "golden_prompts_sha256": self.golden_prompts_sha256,
            "overlap_count": self.overlap_count,
            "zero_leakage": self.zero_leakage,
            "matches": [m.to_dict() for m in self.matches],
        }


def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def _sha256_text(text: str) -> str:
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def _find_default_golden_prompts_path() -> Path:
    here = Path(__file__).resolve()
    for candidate_root in (Path.cwd().resolve(), *here.parents):
        cand = candidate_root / "tests" / "fixtures" / "golden_prompts.json"
        if cand.is_file():
            return cand
    raise FileNotFoundError(
        "Could not locate tests/fixtures/golden_prompts.json; pass golden_prompts_path explicitly."
    )


def _extract_plan_mapping(obj: Any) -> Optional[Dict[str, Any]]:
    """Extract a ScorePlanV1 dict from a record, ScorePlanV1, or nested mapping."""
    if isinstance(obj, ScorePlanV1):
        return obj.to_schema_dict()
    if not isinstance(obj, Mapping):
        return None
    for key in ("score_plan", "chosen_plan", "kto_plan", "plan"):
        nested = obj.get(key)
        if isinstance(nested, ScorePlanV1):
            return nested.to_schema_dict()
        if isinstance(nested, Mapping):
            return dict(nested)
    if "sections" in obj and "tracks" in obj and "bpm" in obj:
        return dict(obj)
    return None


def _extract_all_plans_from_record(rec: Mapping[str, Any]) -> List[Dict[str, Any]]:
    plans: List[Dict[str, Any]] = []
    for key in ("score_plan", "chosen_plan", "rejected_plan", "kto_plan", "plan"):
        val = rec.get(key)
        if isinstance(val, ScorePlanV1):
            plans.append(val.to_schema_dict())
        elif isinstance(val, Mapping):
            plans.append(dict(val))
    if not plans and "sections" in rec and "tracks" in rec and "bpm" in rec:
        plans.append(dict(rec))
    return plans


def _extract_prompts_from_record(rec: Mapping[str, Any]) -> List[str]:
    prompts: List[str] = []
    for key in ("prompt", "user_prompt", "instruction"):
        val = rec.get(key)
        if isinstance(val, str) and val.strip():
            prompts.append(val.strip())
    for plan in _extract_all_plans_from_record(rec):
        p = plan.get("prompt")
        if isinstance(p, str) and p.strip():
            prompts.append(p.strip())
    # Deduplicate preserving order
    return list(dict.fromkeys(prompts))


def compute_structural_plan_hash(plan_or_record: Mapping[str, Any]) -> str:
    """Compute a deterministic SHA-256 structural hash of a ``ScorePlanV1`` (prompt-agnostic).

    Hashes canonical structural properties (genre, key, mode, BPM bucket,
    time_signature, section structure, chord progression, and track roles/instruments)
    so identical musical plans collide even when prompts are paraphrased.
    """
    plan = _extract_plan_mapping(plan_or_record)
    if plan is None:
        return ""
    tokens = sorted(extract_plan_fingerprint(plan))
    ts = plan.get("time_signature")
    if isinstance(ts, (list, tuple)) and len(ts) == 2:
        tokens.append(f"ts:{int(ts[0])}/{int(ts[1])}")
    dur_bars = plan.get("duration_bars")
    if isinstance(dur_bars, int) and not isinstance(dur_bars, bool):
        tokens.append(f"bars:{dur_bars}")
    payload = json.dumps(sorted(set(tokens)), separators=(",", ":"), ensure_ascii=True)
    return _sha256_text(payload)


def _compute_golden_signature_tuple_from_fixture(
    entry: Mapping[str, Any],
) -> Optional[Tuple[str, int, str, str, Tuple[str, ...]]]:
    """Derive a structural constraint tuple ``(genre, bpm, key, mode, req_insts)`` for rich golden entries."""
    genre = normalize_genre_key(str(entry.get("expected_genre") or ""))
    bpm_raw = entry.get("expected_bpm")
    key_raw = str(entry.get("expected_key") or "").strip().upper()
    mode_raw = str(entry.get("expected_scale") or "").strip().lower()
    req_insts_raw = entry.get("expected_instruments_include")

    # Also parse BPM/key/mode from prompt if explicit expected fields exist partially
    prompt_text = str(entry.get("prompt") or "")
    if bpm_raw is None:
        m_bpm = _PROMPT_BPM_RE.search(prompt_text)
        if m_bpm:
            bpm_raw = float(m_bpm.group(1))
    if not key_raw or not mode_raw:
        m_km = _PROMPT_KEY_MODE_RE.search(prompt_text)
        if m_km:
            key_raw = key_raw or m_km.group(1).strip().upper()
            mode_raw = mode_raw or m_km.group(2).strip().lower()

    if not (genre and bpm_raw is not None and key_raw and mode_raw and isinstance(req_insts_raw, list) and req_insts_raw):
        return None

    req_insts = tuple(sorted(str(x).strip().lower() for x in req_insts_raw if str(x).strip()))
    return (genre, int(round(float(bpm_raw))), key_raw, mode_raw, req_insts)


def _plan_matches_golden_signature(
    plan: Mapping[str, Any],
    sig: Tuple[str, int, str, str, Tuple[str, ...]],
) -> bool:
    g_genre, g_bpm, g_key, g_mode, g_req_insts = sig
    p_genre = normalize_genre_key(str(plan.get("genre") or ""))
    if p_genre != g_genre:
        return False
    p_bpm = plan.get("bpm")
    if not isinstance(p_bpm, (int, float)) or isinstance(p_bpm, bool):
        return False
    if int(round(float(p_bpm))) != g_bpm:
        return False
    p_key = str(plan.get("key") or "").strip().upper()
    p_mode = str(plan.get("mode") or "").strip().lower()
    if p_key != g_key or p_mode != g_mode:
        return False

    tracks = plan.get("tracks")
    if not isinstance(tracks, list):
        return False
    p_insts: Set[str] = set()
    for tr in tracks:
        if isinstance(tr, Mapping):
            inst = str(tr.get("instrument") or "").strip().lower()
            if inst:
                p_insts.add(inst)
    return all(req in p_insts for req in g_req_insts)


def _load_golden_entries(
    golden_prompts_path: Optional[Union[str, Path]] = None,
) -> Tuple[Path, str, List[Dict[str, Any]]]:
    path = Path(golden_prompts_path) if golden_prompts_path is not None else _find_default_golden_prompts_path()
    if not path.is_file():
        raise FileNotFoundError(f"Golden prompts fixture not found: {path}")
    sha = _sha256_file(path)
    parsed = json.loads(path.read_text(encoding="utf-8"))
    if isinstance(parsed, dict) and isinstance(parsed.get("prompts"), list):
        raw_items = parsed["prompts"]
    elif isinstance(parsed, list):
        raw_items = parsed
    else:
        raise ValueError(f"Unsupported golden prompts format in {path}")

    entries: List[Dict[str, Any]] = []
    for idx, item in enumerate(raw_items):
        if isinstance(item, str):
            entries.append({"id": f"golden_{idx:03d}", "prompt": item})
        elif isinstance(item, dict) and item.get("prompt"):
            rec = dict(item)
            rec.setdefault("id", f"golden_{idx:03d}")
            entries.append(rec)
    return path, sha, entries


def check_golden_prompt_leakage(
    records: Sequence[Mapping[str, Any]],
    golden_prompts_path: Optional[Union[str, Path]] = None,
    *,
    jaccard_threshold: float = DEFAULT_GOLDEN_JACCARD_THRESHOLD,
    golden_structural_hashes: Optional[Iterable[str]] = None,
) -> LeakageReport:
    """Audit EVERY candidate record against ``tests/fixtures/golden_prompts.json``.

    Detects leakage via ALL three independent gates:
    1. Exact normalized text match (``reason="exact_text"``).
    2. Token-set Jaccard similarity ``>= jaccard_threshold`` (default ``0.60``, ``reason="token_jaccard"``).
    3. Structural plan hash match against golden plans, golden constraint signatures,
       or explicit ``golden_structural_hashes`` (``reason="structural_hash"``).
    """
    _path, golden_sha, golden_entries = _load_golden_entries(golden_prompts_path)

    golden_norm_map: Dict[str, str] = {}
    golden_texts: List[Tuple[str, str]] = []
    golden_plan_hashes: Dict[str, str] = {}
    golden_constraint_sigs: List[Tuple[str, Tuple[str, int, str, str, Tuple[str, ...]]]] = []

    for g in golden_entries:
        gid = str(g.get("id") or "golden")
        gprompt = str(g.get("prompt") or "")
        gnorm = normalize_prompt_text(gprompt)
        if gnorm:
            golden_norm_map[gnorm] = gid
            golden_texts.append((gid, gprompt))

        explicit_hash = g.get("structural_hash") or g.get("plan_hash")
        if isinstance(explicit_hash, str) and explicit_hash.strip():
            golden_plan_hashes[explicit_hash.strip().lower()] = gid

        if isinstance(g.get("score_plan"), Mapping):
            ph = compute_structural_plan_hash(g["score_plan"])
            if ph:
                golden_plan_hashes[ph] = gid

        sig = _compute_golden_signature_tuple_from_fixture(g)
        if sig is not None:
            golden_constraint_sigs.append((gid, sig))

    if golden_structural_hashes:
        for h in golden_structural_hashes:
            hs = str(h or "").strip().lower()
            if hs:
                golden_plan_hashes.setdefault(hs, "golden_structural_hash")

    matches: List[LeakageMatch] = []
    for idx, rec in enumerate(records):
        rec_id = str(rec.get("record_id") or rec.get("id") or f"record_{idx:05d}")
        prompts = _extract_prompts_from_record(rec)
        plans = _extract_all_plans_from_record(rec)
        matched_this_record = False

        # (a) Exact normalized text + (b) Token-set Jaccard >= threshold
        for p in prompts:
            norm_p = normalize_prompt_text(p)
            if norm_p and norm_p in golden_norm_map:
                matches.append(
                    LeakageMatch(
                        record_id=rec_id,
                        golden_id=golden_norm_map[norm_p],
                        reason="exact_text",
                        jaccard=1.0,
                        prompt_preview=p[:120],
                    )
                )
                matched_this_record = True
                break

            for gid, gprompt in golden_texts:
                sim = token_jaccard_similarity(p, gprompt)
                if sim >= float(jaccard_threshold):
                    matches.append(
                        LeakageMatch(
                            record_id=rec_id,
                            golden_id=gid,
                            reason="token_jaccard",
                            jaccard=sim,
                            prompt_preview=p[:120],
                        )
                    )
                    matched_this_record = True
                    break
            if matched_this_record:
                break

        if matched_this_record:
            continue

        # (c) Structural plan hash & golden constraint signature check
        candidate_hashes: List[str] = []
        raw_ph = rec.get("plan_hash") or rec.get("structural_hash")
        if isinstance(raw_ph, str) and raw_ph.strip():
            candidate_hashes.append(raw_ph.strip().lower())
        for plan in plans:
            ph = compute_structural_plan_hash(plan)
            if ph:
                candidate_hashes.append(ph)

        for ph in candidate_hashes:
            if ph in golden_plan_hashes:
                preview = prompts[0][:120] if prompts else f"plan_hash:{ph[:16]}"
                matches.append(
                    LeakageMatch(
                        record_id=rec_id,
                        golden_id=golden_plan_hashes[ph],
                        reason="structural_hash",
                        jaccard=0.0,
                        prompt_preview=preview,
                    )
                )
                matched_this_record = True
                break

        if matched_this_record:
            continue

        for plan in plans:
            for gid, sig in golden_constraint_sigs:
                if _plan_matches_golden_signature(plan, sig):
                    preview = prompts[0][:120] if prompts else f"structural_sig:{gid}"
                    matches.append(
                        LeakageMatch(
                            record_id=rec_id,
                            golden_id=gid,
                            reason="structural_hash",
                            jaccard=0.0,
                            prompt_preview=preview,
                        )
                    )
                    matched_this_record = True
                    break
            if matched_this_record:
                break

    return LeakageReport(
        checked_records=len(records),
        golden_count=len(golden_entries),
        golden_prompts_sha256=golden_sha,
        overlap_count=len(matches),
        zero_leakage=(len(matches) == 0),
        matches=matches,
    )


# =============================================================================
# RECORD NORMALIZATION & LINEAGE / QUALITY CHECKS
# =============================================================================


def _read_jsonl_records(path: Optional[Union[str, Path]]) -> List[Dict[str, Any]]:
    if path is None:
        return []
    p = Path(path)
    if not p.is_file():
        return []
    rows: List[Dict[str, Any]] = []
    for line in p.read_text(encoding="utf-8").splitlines():
        stripped = line.strip()
        if not stripped:
            continue
        parsed = json.loads(stripped)
        if isinstance(parsed, dict):
            rows.append(parsed)
    return rows


def _to_plain_dict(item: Union[PreferenceRecordV1, ProducerFeedbackV1, Mapping[str, Any]]) -> Dict[str, Any]:
    if isinstance(item, (PreferenceRecordV1, ProducerFeedbackV1)):
        return item.to_schema_dict()
    return dict(item)


def _validate_synthetic_depth(
    rec: Mapping[str, Any],
    *,
    source_bucket: str,
    idx: int,
) -> int:
    default_depth = 0 if source_bucket == "human_midi" else 1
    raw_depth = rec.get("synthetic_depth", default_depth)
    if isinstance(raw_depth, bool) or not isinstance(raw_depth, int):
        raise ManifestConstraintError(
            f"Record {rec.get('record_id', idx)} in '{source_bucket}' has invalid synthetic_depth={raw_depth!r}"
        )
    if raw_depth < 0 or raw_depth > MAX_SYNTHETIC_DEPTH:
        raise ManifestConstraintError(
            f"Generational lineage violation: record '{rec.get('record_id', idx)}' has "
            f"synthetic_depth={raw_depth} > max_synthetic_depth={MAX_SYNTHETIC_DEPTH}"
        )
    if source_bucket == "human_midi" and raw_depth != 0:
        raise ManifestConstraintError(
            f"Human MIDI anchor record '{rec.get('record_id', idx)}' must have synthetic_depth=0, got {raw_depth}"
        )
    return raw_depth


def _extract_frontier_quality(rec: Mapping[str, Any]) -> Tuple[bool, float]:
    """Extract ``(hard_gate_passed, r_det)`` for a Frontier teacher distillation record."""
    diag = rec.get("verifier_diagnostic") or rec.get("diagnostic")
    hard_pass: Optional[bool] = None
    r_det: Optional[float] = None

    if "hard_gate_passed" in rec:
        hard_pass = bool(rec["hard_gate_passed"])
    elif isinstance(diag, Mapping) and "hard_gate_passed" in diag:
        hard_pass = bool(diag["hard_gate_passed"])

    for key in ("r_det", "composite_reward", "reward", "total_reward"):
        val = rec.get(key)
        if isinstance(val, (int, float)) and not isinstance(val, bool):
            r_det = float(val)
            break
    if r_det is None and isinstance(diag, Mapping):
        val = diag.get("composite_reward")
        if isinstance(val, (int, float)) and not isinstance(val, bool):
            r_det = float(val)
    if r_det is None and isinstance(rec.get("verifier_scores"), Mapping):
        val = rec["verifier_scores"].get("total_reward")
        if isinstance(val, (int, float)) and not isinstance(val, bool):
            r_det = float(val)

    if hard_pass is None or r_det is None:
        plan = _extract_plan_mapping(rec)
        if plan is not None:
            breakdown = composite_grpo_reward(plan)
            if hard_pass is None:
                hard_pass = bool(breakdown.hard_gate_passed)
            if r_det is None:
                r_det = float(breakdown.total_reward)

    return bool(hard_pass), float(r_det if r_det is not None else 0.0)


def _record_fingerprint(rec: Mapping[str, Any]) -> Set[str]:
    plan = _extract_plan_mapping(rec)
    if plan is not None:
        fp = extract_plan_fingerprint(plan)
        if fp:
            return fp
    prompts = _extract_prompts_from_record(rec)
    if prompts:
        return set(normalize_prompt_text(prompts[0]).split())
    return set()


def _record_genre(rec: Mapping[str, Any]) -> str:
    raw = rec.get("genre") or rec.get("genre_id")
    if not raw:
        plan = _extract_plan_mapping(rec)
        if plan is not None:
            raw = plan.get("genre")
    norm = normalize_genre_key(str(raw or ""))
    return norm or "unknown"


def _write_jsonl(path: Path, rows: Sequence[Mapping[str, Any]]) -> str:
    path.parent.mkdir(parents=True, exist_ok=True)
    lines = [json.dumps(row, ensure_ascii=False, separators=(",", ":")) for row in rows]
    content = ("\n".join(lines) + "\n") if lines else ""
    path.write_text(content, encoding="utf-8")
    return str(path)


def _compute_genre_entropy(genre_counts: Mapping[str, int]) -> float:
    total = sum(genre_counts.values())
    if total <= 0:
        return 0.0
    entropy = 0.0
    for cnt in genre_counts.values():
        p = cnt / float(total)
        if p > 0.0:
            entropy -= p * math.log2(p)
    return round(entropy, 6)


def _resolve_genre_pack_versions(genres: Iterable[str]) -> Dict[str, str]:
    versions: Dict[str, str] = {}
    for g in sorted(set(genres)):
        if not g or g == "unknown":
            continue
        try:
            pack = resolve_genre_pack(g)
            if pack is not None:
                versions[pack.id] = pack.version
        except Exception:
            continue
    return versions


def _build_sft_row(rec: Mapping[str, Any], *, source: str, depth: int) -> Optional[Dict[str, Any]]:
    plan = _extract_plan_mapping(rec)
    if plan is None:
        return None
    validated = ScorePlanV1.model_validate(plan)
    plan_dict = validated.to_schema_dict()
    prompt = str(rec.get("prompt") or plan_dict.get("prompt") or "").strip()
    if not prompt:
        return None
    return {
        "record_id": str(rec.get("record_id") or f"sft_{_sha256_text(prompt)[:10]}"),
        "source": source,
        "synthetic_depth": depth,
        "genre": _record_genre(rec),
        "prompt": prompt,
        "score_plan": plan_dict,
        "plan_hash": compute_structural_plan_hash(plan_dict),
    }


def _extract_preference_row(
    rec: Mapping[str, Any],
    *,
    default_source: str,
    depth: int,
) -> Tuple[Optional[Dict[str, Any]], Optional[Dict[str, Any]]]:
    """Return ``(dpo_row, kto_row)`` if *rec* carries pairwise DPO or binary KTO signal."""
    objective = str(rec.get("objective") or "").strip().lower()
    prompt = str(rec.get("prompt") or "").strip()
    genre = _record_genre(rec)
    rec_id = str(rec.get("record_id") or rec.get("feedback_id") or f"pref_{_sha256_text(json.dumps(rec, sort_keys=True, default=str))[:10]}")

    # Pairwise DPO
    if objective == "dpo" or (rec.get("chosen_plan") is not None and rec.get("rejected_plan") is not None):
        chosen = rec.get("chosen_plan")
        rejected = rec.get("rejected_plan")
        if isinstance(chosen, ScorePlanV1):
            chosen = chosen.to_schema_dict()
        if isinstance(rejected, ScorePlanV1):
            rejected = rejected.to_schema_dict()
        if isinstance(chosen, Mapping) and isinstance(rejected, Mapping):
            eff_prompt = prompt or str(chosen.get("prompt") or "Studio preference pair")
            pref_source = rec.get("source")
            if pref_source not in ("multi_take", "frontier_vs_local", "studio_binary", "verifier_pair"):
                pref_source = "frontier_vs_local" if default_source == "frontier_teacher" else "multi_take"
            pref = PreferenceRecordV1(
                record_id=rec_id,
                objective="dpo",
                prompt=eff_prompt,
                genre_id=genre,
                source=pref_source,
                provider=str(rec["provider"]) if rec.get("provider") else None,
                chosen_plan=dict(chosen),
                rejected_plan=dict(rejected),
                chosen_reward=rec.get("chosen_reward"),
                rejected_reward=rec.get("rejected_reward"),
                reward_margin=rec.get("reward_margin"),
                synthetic_depth=depth,
            )
            return pref.to_schema_dict(), None

    # Unpaired binary KTO
    kto_label: Optional[bool] = None
    if isinstance(rec.get("kto_label"), bool):
        kto_label = rec["kto_label"]
    elif rec.get("binary_label") in (1, -1):
        kto_label = rec["binary_label"] == 1
    elif rec.get("signal_type") in ("kept", "exported"):
        kto_label = True
    elif rec.get("signal_type") in ("undone", "regenerated"):
        kto_label = False

    if objective == "kto" or kto_label is not None:
        plan = rec.get("kto_plan") or _extract_plan_mapping(rec)
        if isinstance(plan, ScorePlanV1):
            plan = plan.to_schema_dict()
        if isinstance(plan, Mapping) and kto_label is not None:
            eff_prompt = prompt or str(plan.get("prompt") or "Studio binary feedback")
            pref = PreferenceRecordV1(
                record_id=rec_id,
                objective="kto",
                prompt=eff_prompt,
                genre_id=genre,
                source="studio_binary",
                provider=str(rec["provider"]) if rec.get("provider") else None,
                kto_plan=dict(plan),
                kto_label=kto_label,
                chosen_reward=rec.get("verifier_reward") or rec.get("r_det"),
                synthetic_depth=depth,
            )
            return None, pref.to_schema_dict()

    return None, None


def export_rsi_distill_bundle(
    output_dir: Union[str, Path],
    *,
    human_midi_records: Optional[Sequence[Mapping[str, Any]]] = None,
    frontier_teacher_records: Optional[Sequence[Mapping[str, Any]]] = None,
    studio_feedback_records: Optional[Sequence[Mapping[str, Any]]] = None,
    self_local_records: Optional[Sequence[Mapping[str, Any]]] = None,
    preference_records: Optional[Sequence[Union[PreferenceRecordV1, Mapping[str, Any]]]] = None,
    human_anchor_dir: Optional[Union[str, Path]] = None,
    frontier_harvest_path: Optional[Union[str, Path]] = None,
    studio_feedback_path: Optional[Union[str, Path]] = None,
    golden_prompts_path: Optional[Union[str, Path]] = None,
    strict_leakage_mode: StrictLeakageModeLiteral = "filter",
    jaccard_threshold: float = DEFAULT_GOLDEN_JACCARD_THRESHOLD,
    min_frontier_reward: float = MIN_FRONTIER_R_DET,
    frontier_novelty_threshold: float = DEFAULT_FRONTIER_NOVELTY_JACCARD_THRESHOLD,
    bundle_id: Optional[str] = None,
    base_checkpoint_id: Optional[str] = None,
    parent_bundle_id: Optional[str] = None,
    golden_structural_hashes: Optional[Iterable[str]] = None,
) -> Dict[str, Any]:
    """Export a 3-Source Gerstgrasser RSI distillation bundle with zero golden leakage.

    Writes ``sft.jsonl``, ``dpo.jsonl``, ``kto.jsonl``, ``grpo_prompts.jsonl``,
    and ``rsi_bundle_manifest.json`` (validated ``RsiBundleManifestV1``) into
    ``output_dir``. Raises ``ManifestConstraintError`` on any anti-collapse
    invariant violation (or on golden leakage when ``strict_leakage_mode="raise"``).
    """
    if strict_leakage_mode not in ("filter", "raise"):
        raise ValueError(f"strict_leakage_mode must be 'filter' or 'raise', got {strict_leakage_mode!r}")

    out_dir = Path(output_dir)

    # 1. Gather 3 sources (+ optional bounded self_local_synthetic backfill)
    raw_human: List[Dict[str, Any]] = [dict(r) for r in (human_midi_records or ())]
    if human_anchor_dir is not None:
        raw_human.extend(load_human_midi_anchor(human_anchor_dir))

    raw_frontier: List[Dict[str, Any]] = [dict(r) for r in (frontier_teacher_records or ())]
    raw_frontier.extend(_read_jsonl_records(frontier_harvest_path))

    raw_studio: List[Dict[str, Any]] = [_to_plain_dict(r) for r in (studio_feedback_records or ())]
    raw_studio.extend(_read_jsonl_records(studio_feedback_path))

    raw_self: List[Dict[str, Any]] = [dict(r) for r in (self_local_records or ())]
    raw_prefs: List[Dict[str, Any]] = [_to_plain_dict(r) for r in (preference_records or ())]

    # 2. Enforce generational lineage (max_synthetic_depth <= 1) across ALL inputs
    max_depth = 0
    for bucket_name, rows in (
        ("human_midi", raw_human),
        ("frontier_teacher", raw_frontier),
        ("studio_feedback", raw_studio),
        ("self_local_synthetic", raw_self),
        ("preference", raw_prefs),
    ):
        for idx, row in enumerate(rows):
            depth = _validate_synthetic_depth(row, source_bucket=bucket_name, idx=idx)
            row["synthetic_depth"] = depth
            if depth > max_depth:
                max_depth = depth

    # 3. Filter Frontier teacher records: G_hard == 1, R_det >= min_frontier_reward, novelty deduped
    frontier_qualified: List[Dict[str, Any]] = []
    frontier_fps: List[Set[str]] = []
    frontier_filtered_quality = 0
    frontier_filtered_novelty = 0

    for row in raw_frontier:
        hard_ok, r_det = _extract_frontier_quality(row)
        if not hard_ok or r_det < float(min_frontier_reward):
            frontier_filtered_quality += 1
            continue
        fp = _record_fingerprint(row)
        is_dup = False
        if fp:
            for prev_fp in frontier_fps:
                if jaccard_similarity(fp, prev_fp) >= float(frontier_novelty_threshold):
                    is_dup = True
                    break
        if is_dup:
            frontier_filtered_novelty += 1
            continue
        frontier_qualified.append(row)
        frontier_fps.append(fp)

    # 4. Tag every candidate with a unique internal export key for exact leakage filtering
    tagged_buckets: Dict[str, List[Tuple[str, Dict[str, Any]]]] = {
        "human_midi": [],
        "frontier_teacher": [],
        "studio_feedback": [],
        "self_local_synthetic": [],
        "preference": [],
    }
    all_for_leakage: List[Dict[str, Any]] = []
    for bucket_name, rows in (
        ("human_midi", raw_human),
        ("frontier_teacher", frontier_qualified),
        ("studio_feedback", raw_studio),
        ("self_local_synthetic", raw_self),
        ("preference", raw_prefs),
    ):
        for i, row in enumerate(rows):
            tag_id = f"{bucket_name}__{i:06d}__{row.get('record_id', row.get('feedback_id', i))}"
            probe = dict(row)
            probe["record_id"] = tag_id
            tagged_buckets[bucket_name].append((tag_id, row))
            all_for_leakage.append(probe)

    leakage_report = check_golden_prompt_leakage(
        all_for_leakage,
        golden_prompts_path=golden_prompts_path,
        jaccard_threshold=jaccard_threshold,
        golden_structural_hashes=golden_structural_hashes,
    )

    if leakage_report.overlap_count > 0 and strict_leakage_mode == "raise":
        sample_ids = [f"{m.record_id}->{m.golden_id}({m.reason})" for m in leakage_report.matches[:5]]
        raise ManifestConstraintError(
            f"Golden fixture leakage detected ({leakage_report.overlap_count} overlapping records): "
            + ", ".join(sample_ids)
        )

    leaking_ids = {m.record_id for m in leakage_report.matches}
    kept_human = [r for tid, r in tagged_buckets["human_midi"] if tid not in leaking_ids]
    kept_frontier = [r for tid, r in tagged_buckets["frontier_teacher"] if tid not in leaking_ids]
    kept_studio = [r for tid, r in tagged_buckets["studio_feedback"] if tid not in leaking_ids]
    kept_self = [r for tid, r in tagged_buckets["self_local_synthetic"] if tid not in leaking_ids]
    kept_prefs = [r for tid, r in tagged_buckets["preference"] if tid not in leaking_ids]

    # 5. Enforce HARD Gerstgrasser anti-collapse mix invariants
    n_human = len(kept_human)
    n_frontier = len(kept_frontier)
    n_studio = len(kept_studio)
    n_self = len(kept_self)
    total_records = n_human + n_frontier + n_studio + n_self

    if total_records < 1:
        raise ManifestConstraintError(
            "Cannot export empty RSI distillation bundle: 0 valid non-leaking records remain."
        )

    human_ratio = n_human / float(total_records)
    frontier_ratio = n_frontier / float(total_records)
    studio_ratio = n_studio / float(total_records)
    self_ratio = n_self / float(total_records)

    violations: List[str] = []
    if human_ratio < MIN_HUMAN_MIDI_RATIO - 1e-9:
        violations.append(
            f"human_midi_ratio={human_ratio:.4f} < {MIN_HUMAN_MIDI_RATIO:.2f} floor "
            f"({n_human}/{total_records})"
        )
    if frontier_ratio > MAX_FRONTIER_TEACHER_RATIO + 1e-9:
        violations.append(
            f"frontier_distill_ratio={frontier_ratio:.4f} > {MAX_FRONTIER_TEACHER_RATIO:.2f} cap "
            f"({n_frontier}/{total_records})"
        )
    if studio_ratio > MAX_STUDIO_FEEDBACK_RATIO + 1e-9:
        violations.append(
            f"studio_pref_ratio={studio_ratio:.4f} > {MAX_STUDIO_FEEDBACK_RATIO:.2f} cap "
            f"({n_studio}/{total_records})"
        )
    if self_ratio > MAX_SELF_LOCAL_SYNTHETIC_RATIO + 1e-9:
        violations.append(
            f"self_local_synthetic_ratio={self_ratio:.4f} > {MAX_SELF_LOCAL_SYNTHETIC_RATIO:.2f} cap "
            f"({n_self}/{total_records})"
        )
    if max_depth > MAX_SYNTHETIC_DEPTH:
        violations.append(
            f"max_synthetic_depth={max_depth} > {MAX_SYNTHETIC_DEPTH}"
        )

    if violations:
        raise ManifestConstraintError(
            "Gerstgrasser accumulation mix invariants violated: " + "; ".join(violations)
        )

    # 6. Build SFT, DPO, KTO, and GRPO prompt shards
    sft_rows: List[Dict[str, Any]] = []
    dpo_rows: List[Dict[str, Any]] = []
    kto_rows: List[Dict[str, Any]] = []
    grpo_rows: List[Dict[str, Any]] = []
    seen_grpo_norms: Set[str] = set()
    genre_counts: Counter[str] = Counter()

    for source_name, rows in (
        ("human_midi", kept_human),
        ("frontier_teacher", kept_frontier),
        ("studio_feedback", kept_studio),
        ("self_local_synthetic", kept_self),
    ):
        for row in rows:
            depth = int(row.get("synthetic_depth", 0 if source_name == "human_midi" else 1))
            genre = _record_genre(row)
            genre_counts[genre] += 1

            # Route preference signals if present
            dpo_row, kto_row = _extract_preference_row(
                row, default_source=source_name, depth=depth
            )
            if dpo_row is not None:
                dpo_rows.append(dpo_row)
            if kto_row is not None:
                kto_rows.append(kto_row)

            # Route positive/valid ScorePlanV1 records to SFT
            is_negative_studio = (
                source_name == "studio_feedback"
                and (
                    row.get("kto_label") is False
                    or row.get("binary_label") == -1
                    or row.get("signal_type") in ("undone", "regenerated")
                )
            )
            if not is_negative_studio:
                try:
                    sft_row = _build_sft_row(row, source=source_name, depth=depth)
                except Exception:
                    sft_row = None
                if sft_row is not None:
                    sft_rows.append(sft_row)

            # Route prompt to GRPO rollout prompt shard (deduped)
            prompts = _extract_prompts_from_record(row)
            if prompts:
                p_text = prompts[0]
                p_norm = normalize_prompt_text(p_text)
                if p_norm and p_norm not in seen_grpo_norms:
                    seen_grpo_norms.add(p_norm)
                    plan = _extract_plan_mapping(row)
                    grpo_rows.append(
                        {
                            "record_id": str(row.get("record_id") or f"grpo_{len(grpo_rows):05d}"),
                            "prompt": p_text,
                            "genre": genre,
                            "source": source_name,
                            "synthetic_depth": depth,
                            "target_bpm": plan.get("bpm") if plan else None,
                            "target_key": plan.get("key") if plan else None,
                            "target_mode": plan.get("mode") if plan else None,
                            "time_signature": plan.get("time_signature") if plan else None,
                            "duration_bars": plan.get("duration_bars") if plan else None,
                        }
                    )

    for pref_row in kept_prefs:
        depth = int(pref_row.get("synthetic_depth", 1))
        dpo_row, kto_row = _extract_preference_row(
            pref_row, default_source="studio_feedback", depth=depth
        )
        if dpo_row is not None:
            dpo_rows.append(dpo_row)
        if kto_row is not None:
            kto_rows.append(kto_row)

    # 7. Paranoid post-build zero-leakage verification across ALL exported shards
    final_exported_records: List[Mapping[str, Any]] = [
        *sft_rows,
        *dpo_rows,
        *kto_rows,
        *grpo_rows,
    ]
    final_leakage = check_golden_prompt_leakage(
        final_exported_records,
        golden_prompts_path=golden_prompts_path,
        jaccard_threshold=jaccard_threshold,
        golden_structural_hashes=golden_structural_hashes,
    )
    if final_leakage.overlap_count != 0:
        raise ManifestConstraintError(
            f"Post-export golden leakage assertion failed: overlap_count={final_leakage.overlap_count}"
        )

    # 8. Construct & validate RsiBundleManifestV1
    created_utc = datetime.now(timezone.utc).isoformat().replace("+00:00", "Z")
    eff_bundle_id = bundle_id or f"rsi_bundle_{datetime.now(timezone.utc).strftime('%Y%m%dT%H%M%SZ')}"

    # Round ratios cleanly while guaranteeing strict bounds & sum == 1.0
    r_human = round(human_ratio, 6)
    r_frontier = round(frontier_ratio, 6)
    r_studio = round(studio_ratio, 6)
    r_self = round(self_ratio, 6)

    manifest = RsiBundleManifestV1(
        schema_version=RSI_MANIFEST_SCHEMA_VERSION,
        bundle_id=eff_bundle_id,
        created_utc=created_utc,
        total_records=total_records,
        human_midi_ratio=r_human,
        frontier_distill_ratio=r_frontier,
        studio_pref_ratio=r_studio,
        self_local_synthetic_ratio=r_self,
        max_synthetic_depth=max_depth,
        golden_prompts_sha256=final_leakage.golden_prompts_sha256,
        golden_leakage_checked=True,
        golden_overlap_count=0,
        genre_counts=dict(sorted(genre_counts.items())),
        genre_entropy_bits=_compute_genre_entropy(genre_counts),
        genre_pack_versions=_resolve_genre_pack_versions(genre_counts.keys()),
        base_checkpoint_id=base_checkpoint_id,
        parent_bundle_id=parent_bundle_id,
    )

    # 9. Write JSONL shards + manifest JSON
    out_dir.mkdir(parents=True, exist_ok=True)
    sft_path = _write_jsonl(out_dir / "sft.jsonl", sft_rows)
    dpo_path = _write_jsonl(out_dir / "dpo.jsonl", dpo_rows)
    kto_path = _write_jsonl(out_dir / "kto.jsonl", kto_rows)
    grpo_path = _write_jsonl(out_dir / "grpo_prompts.jsonl", grpo_rows)

    manifest_dict = manifest.to_schema_dict()
    manifest_path = out_dir / "rsi_bundle_manifest.json"
    manifest_path.write_text(json.dumps(manifest_dict, indent=2) + "\n", encoding="utf-8")

    return {
        "bundle_id": eff_bundle_id,
        "output_dir": str(out_dir),
        "manifest": manifest,
        "manifest_dict": manifest_dict,
        "manifest_path": str(manifest_path),
        "zero_golden_leakage_verified": True,
        "golden_prompts_sha256": manifest.golden_prompts_sha256,
        "shard_paths": {
            "sft": sft_path,
            "dpo": dpo_path,
            "kto": kto_path,
            "grpo_prompts": grpo_path,
        },
        "counts": {
            "total_records": total_records,
            "human_midi": n_human,
            "frontier_teacher": n_frontier,
            "studio_feedback": n_studio,
            "self_local_synthetic": n_self,
            "sft": len(sft_rows),
            "dpo": len(dpo_rows),
            "kto": len(kto_rows),
            "grpo_prompts": len(grpo_rows),
            "frontier_filtered_quality": frontier_filtered_quality,
            "frontier_filtered_novelty": frontier_filtered_novelty,
            "leakage_filtered": leakage_report.overlap_count,
        },
        "ratios": {
            "human_midi_ratio": r_human,
            "frontier_distill_ratio": r_frontier,
            "studio_pref_ratio": r_studio,
            "self_local_synthetic_ratio": r_self,
        },
        "leakage_report": leakage_report.to_dict(),
    }


__all__ = [
    "MIN_HUMAN_MIDI_RATIO",
    "MAX_FRONTIER_TEACHER_RATIO",
    "MAX_STUDIO_FEEDBACK_RATIO",
    "MAX_SELF_LOCAL_SYNTHETIC_RATIO",
    "MAX_SYNTHETIC_DEPTH",
    "MIN_FRONTIER_R_DET",
    "DEFAULT_GOLDEN_JACCARD_THRESHOLD",
    "DEFAULT_FRONTIER_NOVELTY_JACCARD_THRESHOLD",
    "LeakageReasonLiteral",
    "StrictLeakageModeLiteral",
    "ManifestConstraintError",
    "LeakageMatch",
    "LeakageReport",
    "compute_structural_plan_hash",
    "check_golden_prompt_leakage",
    "export_rsi_distill_bundle",
]
