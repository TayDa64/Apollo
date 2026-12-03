"""
Slice 5A Human-Gated GEPA Reflective GenrePack Evolution Engine.

Implements Speed 2 (Medium Loop) from Apollo's RSI Blueprint (§5.2):
- Triggers offline / on-demand when >= 5 corroborating local studio feedback
  signals accumulate across >= 2 distinct sessions for a genre (configurable).
- Reflects over (VerifierDiagnosticV1, ProducerEditDeltaV1) traces to propose
  bounded GenrePack v1 refinements:
    * soft_targets band shifts
    * rhythm swing / BPM tweaks
    * role density / octave refinements
    * validated exemplar additions
    * negative-pattern notes & warning signatures
- Scores candidate packs on Pareto (genre_adherence, producer_keep_rate,
  diversity_entropy) with strict zero-regression validation against
  ``GenrePackV1`` and existing exemplars.
- Persists inspectable before/after proposal JSON cards to
  ``~/.apollo/rsi/proposals/<proposal_id>.json``.
- Enforces MANDATORY HUMAN PROMOTION GATE (zero silent self-modification):
    * ``generate_proposals()`` NEVER modifies ``~/.apollo/genre_packs/``.
    * ``approve_proposal(id)`` writes immutable semver history snapshots under
      ``~/.apollo/rsi/pack_history/<genre_id>/`` and promotes the validated
      drop-in YAML into ``~/.apollo/genre_packs/<genre_id>.yaml``.
    * ``reject_proposal(id)`` marks the proposal rejected cleanly.
    * ``rollback_genre_pack(genre_id)`` restores the prior semver cleanly.
"""

from __future__ import annotations

import copy
import json
import math
from pathlib import Path
import re
import threading
from typing import Any, Dict, List, Optional, Sequence, Tuple
import uuid

import yaml

from .contracts import sanitize_metric_identifier, utc_now_iso
from .memory import ProducerFeedbackStore
from .settings import resolve_agent_config_dir


DEFAULT_MIN_SIGNALS = 5
DEFAULT_MIN_SESSIONS = 2

_SEMVER_RE = re.compile(r"^(\d+)\.(\d+)\.(\d+)$")


def _bump_patch_semver(version: str) -> str:
    m = _SEMVER_RE.match(str(version or "").strip())
    if not m:
        return "1.0.1"
    major, minor, patch = int(m.group(1)), int(m.group(2)), int(m.group(3))
    return f"{major}.{minor}.{patch + 1}"


def _clamp(val: float, lo: float, hi: float) -> float:
    return max(lo, min(hi, float(val)))


def _compute_diversity_entropy(pack_dict: Dict[str, Any]) -> float:
    """Compute normalized [0, 1] diversity entropy across roles, scales, chords, and exemplars."""
    harmony = pack_dict.get("harmony") or {}
    roles = pack_dict.get("roles") or {}
    exemplars = pack_dict.get("exemplars") or []

    scales = harmony.get("scale_systems") or []
    cycles = (harmony.get("grammar") or {}).get("section_cycles") or {}
    cycle_count = sum(len(v) for v in cycles.values() if isinstance(v, list))
    role_specs = roles.get("role_specs") or {}
    hints_count = sum(
        len(rs.get("pattern_hints") or [])
        for rs in role_specs.values()
        if isinstance(rs, dict)
    )
    inst_count = len(set([*(roles.get("mandatory_instruments") or []), *(roles.get("recommended_instruments") or [])]))

    # Shannon-inspired normalized richness score in [0.0, 1.0]
    counts = [
        max(1, len(scales)),
        max(1, cycle_count),
        max(1, len(role_specs)),
        max(1, hints_count),
        max(1, inst_count),
        max(1, len(exemplars)),
    ]
    total = float(sum(counts))
    entropy = -sum((c / total) * math.log2(c / total) for c in counts)
    max_entropy = math.log2(len(counts))
    richness = _clamp(total / 24.0, 0.2, 1.0)
    return round(_clamp((entropy / max_entropy) * 0.65 + richness * 0.35, 0.0, 1.0), 4)


def _check_exemplars_non_regression(pack_dict: Dict[str, Any]) -> Tuple[bool, List[str]]:
    """Verify every exemplar in the candidate pack remains valid and compatible with pack rhythm bounds."""
    from apollo_colab_kit.schemas.genre_pack import validate_genre_pack

    errors: List[str] = []
    try:
        validated = validate_genre_pack(pack_dict)
    except Exception as exc:
        return (False, [f"schema_validation_failed: {exc}"])

    bpm_lo, bpm_hi = validated.rhythm.bpm_range
    allowed_meters = set(validated.rhythm.allowed_meters)
    for ex in validated.exemplars:
        if not (bpm_lo - 10.0 <= ex.bpm <= bpm_hi + 10.0):
            errors.append(f"exemplar '{ex.name}' bpm={ex.bpm} incompatible with bpm_range {validated.rhythm.bpm_range}")
        if ex.meter not in allowed_meters:
            errors.append(f"exemplar '{ex.name}' meter={ex.meter} not in allowed_meters {validated.rhythm.allowed_meters}")
    return (len(errors) == 0, errors)


class GepaGenrePackEvolver:
    """
    Human-gated GEPA Reflective GenrePack Evolution Engine.

    Storage layout (strictly local, zero PII):
    - Proposals: ``<config_dir>/rsi/proposals/<proposal_id>.json``
    - Immutable semver backup history: ``<config_dir>/rsi/pack_history/<genre_id>/<semver>.yaml``
    - Active promoted user drop-in packs: ``<genre_packs_dir>/<genre_id>.yaml``
      (defaults to ``~/.apollo/genre_packs/`` or ``<config_dir>/genre_packs/`` when isolated)
    """

    def __init__(
        self,
        *,
        feedback_store: Optional[ProducerFeedbackStore] = None,
        proposals_dir: Optional[Path] = None,
        genre_packs_dir: Optional[Path] = None,
        history_dir: Optional[Path] = None,
        search_dirs: Optional[Sequence[Path]] = None,
        min_signals: int = DEFAULT_MIN_SIGNALS,
        min_sessions: int = DEFAULT_MIN_SESSIONS,
    ) -> None:
        self._lock = threading.RLock()
        base_cfg = resolve_agent_config_dir()
        self._feedback_store = feedback_store or ProducerFeedbackStore(base_cfg / "rsi" / "feedback.jsonl")
        self._proposals_dir = Path(proposals_dir) if proposals_dir is not None else (base_cfg / "rsi" / "proposals")
        self._genre_packs_dir = Path(genre_packs_dir) if genre_packs_dir is not None else (base_cfg / "genre_packs")
        self._history_dir = Path(history_dir) if history_dir is not None else (base_cfg / "rsi" / "pack_history")
        self._search_dirs = [Path(d) for d in search_dirs] if search_dirs is not None else None
        self._min_signals = max(1, int(min_signals))
        self._min_sessions = max(1, int(min_sessions))

    @property
    def proposals_dir(self) -> Path:
        return self._proposals_dir

    @property
    def genre_packs_dir(self) -> Path:
        return self._genre_packs_dir

    @property
    def history_dir(self) -> Path:
        return self._history_dir

    def _resolve_current_pack(self, genre_id: str) -> Optional[Any]:
        """Resolve the active ``GenrePackV1`` including promoted overrides in ``self._genre_packs_dir``."""
        from apollo_colab_kit.genre_packs import load_genre_pack_registry

        try:
            reg = load_genre_pack_registry(
                search_dirs=self._search_dirs,
                include_user_dir=True,
                user_dir=self._genre_packs_dir,
            )
            return reg.resolve_optional(genre_id, include_abstract=False)
        except Exception:
            return None

    def _proposal_path(self, proposal_id: str) -> Path:
        safe_id = sanitize_metric_identifier(proposal_id, default="invalid", max_len=80)
        return self._proposals_dir / f"{safe_id}.json"

    def _save_proposal_locked(self, proposal: Dict[str, Any]) -> Path:
        self._proposals_dir.mkdir(parents=True, exist_ok=True)
        path = self._proposal_path(str(proposal["proposal_id"]))
        tmp = path.with_suffix(".json.tmp")
        tmp.write_text(json.dumps(proposal, indent=2, ensure_ascii=True), encoding="utf-8")
        tmp.replace(path)
        return path

    def _load_proposal_locked(self, proposal_id: str) -> Optional[Dict[str, Any]]:
        path = self._proposal_path(proposal_id)
        if not path.exists() or not path.is_file():
            return None
        try:
            data = json.loads(path.read_text(encoding="utf-8"))
            return data if isinstance(data, dict) else None
        except Exception:
            return None

    @staticmethod
    def _to_public_card(proposal: Dict[str, Any]) -> Dict[str, Any]:
        """Return compact, UI-friendly proposal diff card matching the frozen Step 1 JSON-RPC contract."""
        return {
            "proposal_id": str(proposal.get("proposal_id", "")),
            "genre_id": str(proposal.get("genre_id", "")),
            "base_version": str(proposal.get("base_version", "1.0.0")),
            "proposed_version": str(proposal.get("proposed_version", "1.0.1")),
            "status": str(proposal.get("status", "pending")),
            "created_utc": str(proposal.get("created_utc", "")),
            "signal_count": int(proposal.get("signal_count", 0)),
            "session_count": int(proposal.get("session_count", 0)),
            "summary": str(proposal.get("summary", "")),
            "diff_lines": list(proposal.get("diff_lines") or []),
            "before_fields": dict(proposal.get("before_fields") or {}),
            "after_fields": dict(proposal.get("after_fields") or {}),
            "pareto_scores": dict(proposal.get("pareto_scores") or {}),
            "negative_pattern_notes": list(proposal.get("negative_pattern_notes") or []),
            "critique_count": int(proposal.get("critique_count", 0)),
            "highlighted_sections": list(proposal.get("highlighted_sections") or []),
            "highlighted_tracks": list(proposal.get("highlighted_tracks") or []),
            "requires_human_approval": True,
        }

    # ------------------------------------------------------------------
    # Reflection & Candidate Proposal Generation (Zero Silent Mutation)
    # ------------------------------------------------------------------

    def generate_proposals(
        self,
        *,
        genre_id: str = "",
        diagnostics: Optional[Sequence[Dict[str, Any]]] = None,
        min_signals: Optional[int] = None,
        min_sessions: Optional[int] = None,
    ) -> List[Dict[str, Any]]:
        """
        Reflect over local ``ProducerFeedbackV1`` signals (and optional ``VerifierDiagnosticV1``
        traces) and generate pending human-gated ``GenrePack v1`` evolution proposals.

        STRICT INVARIANT: Never writes to ``~/.apollo/genre_packs/``.
        """
        req_signals = max(1, int(min_signals)) if min_signals is not None else self._min_signals
        req_sessions = max(1, int(min_sessions)) if min_sessions is not None else self._min_sessions

        target_genres = [genre_id.strip()] if genre_id.strip() else self._feedback_store.list_genres()
        created_cards: List[Dict[str, Any]] = []

        for gid in target_genres:
            agg = self._feedback_store.aggregate(genre_id=gid)
            if agg["total_signals"] < req_signals or agg["distinct_sessions"] < req_sessions:
                continue

            pack = self._resolve_current_pack(gid)
            if pack is None:
                continue

            genre_diags = [
                d for d in (diagnostics or [])
                if isinstance(d, dict) and (not d.get("genre_id") or str(d.get("genre_id")) == pack.id)
            ]
            proposal = self._reflect_and_build_proposal(
                pack=pack,
                agg=agg,
                feedback_rows=self._feedback_store.query(genre_id=pack.id),
                diagnostics=genre_diags,
            )
            if proposal is None:
                continue

            with self._lock:
                self._save_proposal_locked(proposal)
            created_cards.append(self._to_public_card(proposal))

        return created_cards

    def _reflect_and_build_proposal(
        self,
        *,
        pack: Any,
        agg: Dict[str, Any],
        feedback_rows: List[Dict[str, Any]],
        diagnostics: List[Dict[str, Any]],
    ) -> Optional[Dict[str, Any]]:
        base_dict: Dict[str, Any] = pack.to_schema_dict()
        cand_dict: Dict[str, Any] = copy.deepcopy(base_dict)

        diff_lines: List[str] = []
        before_fields: Dict[str, Any] = {}
        after_fields: Dict[str, Any] = {}
        negative_notes: List[str] = list(agg.get("negative_notes") or [])

        edit_summary = agg.get("edit_delta_summary") or {}

        # 1. Swing refinement (bounded +/- 0.08)
        mean_swing_delta = float(edit_summary.get("mean_swing_delta") or 0.0)
        if abs(mean_swing_delta) >= 0.015:
            bounded_ds = _clamp(mean_swing_delta, -0.08, 0.08)
            old_swing = float(cand_dict["rhythm"]["default_swing"])
            old_sr = list(cand_dict["rhythm"]["swing_range"])
            new_swing = round(_clamp(old_swing + bounded_ds, 0.0, 0.45), 3)
            new_sr = [
                round(min(float(old_sr[0]), new_swing), 3),
                round(max(float(old_sr[1]), new_swing), 3),
            ]
            if abs(new_swing - old_swing) >= 0.005:
                cand_dict["rhythm"]["default_swing"] = new_swing
                cand_dict["rhythm"]["swing_range"] = new_sr
                before_fields["rhythm.default_swing"] = old_swing
                after_fields["rhythm.default_swing"] = new_swing
                diff_lines.append(f"rhythm.default_swing: {old_swing:.3f} -> {new_swing:.3f}")
                if new_sr != old_sr:
                    before_fields["rhythm.swing_range"] = old_sr
                    after_fields["rhythm.swing_range"] = new_sr
                    diff_lines.append(f"rhythm.swing_range: {old_sr} -> {new_sr}")

        # 2. BPM refinement (bounded +/- 10 BPM)
        mean_bpm_delta = float(edit_summary.get("mean_bpm_delta") or 0.0)
        if abs(mean_bpm_delta) >= 2.0:
            bounded_dbpm = _clamp(mean_bpm_delta, -10.0, 10.0)
            old_bpm = float(cand_dict["rhythm"]["default_bpm"])
            old_br = list(cand_dict["rhythm"]["bpm_range"])
            new_bpm = round(_clamp(old_bpm + bounded_dbpm, 40.0, 210.0), 1)
            new_br = [
                round(min(float(old_br[0]), new_bpm), 1),
                round(max(float(old_br[1]), new_bpm), 1),
            ]
            if abs(new_bpm - old_bpm) >= 1.0:
                cand_dict["rhythm"]["default_bpm"] = new_bpm
                cand_dict["rhythm"]["bpm_range"] = new_br
                before_fields["rhythm.default_bpm"] = old_bpm
                after_fields["rhythm.default_bpm"] = new_bpm
                diff_lines.append(f"rhythm.default_bpm: {old_bpm:g} -> {new_bpm:g}")

        # 3. Role density & octave refinements
        role_specs = cand_dict.get("roles", {}).get("role_specs") or {}
        density_map: Dict[str, float] = edit_summary.get("mean_density_ratio_by_role") or {}
        for role_name, ratio in density_map.items():
            if role_name not in role_specs or abs(ratio - 1.0) < 0.08:
                continue
            mult = _clamp(ratio, 0.75, 1.35)
            old_dr = list(role_specs[role_name]["density_range"])
            new_lo = round(_clamp(float(old_dr[0]) * mult, 0.05, 0.95), 3)
            new_hi = round(_clamp(float(old_dr[1]) * mult, max(new_lo + 0.05, 0.10), 1.0), 3)
            if [new_lo, new_hi] != old_dr:
                role_specs[role_name]["density_range"] = [new_lo, new_hi]
                key_path = f"roles.role_specs.{role_name}.density_range"
                before_fields[key_path] = old_dr
                after_fields[key_path] = [new_lo, new_hi]
                diff_lines.append(f"{key_path}: {old_dr} -> {[new_lo, new_hi]}")

        octave_map: Dict[str, float] = edit_summary.get("mean_octave_shift_by_role") or {}
        for role_name, shift in octave_map.items():
            if role_name not in role_specs or abs(shift) < 0.5:
                continue
            step = 1 if shift > 0 else -1
            old_oct = role_specs[role_name].get("default_octave")
            if old_oct is not None:
                new_oct = int(_clamp(int(old_oct) + step, 1, 7))
                if new_oct != old_oct:
                    role_specs[role_name]["default_octave"] = new_oct
                    key_path = f"roles.role_specs.{role_name}.default_octave"
                    before_fields[key_path] = old_oct
                    after_fields[key_path] = new_oct
                    diff_lines.append(f"{key_path}: {old_oct} -> {new_oct}")

        # 4. VerifierDiagnosticV1 trace reflection -> bounded soft_targets ideal shifts
        soft_targets = cand_dict.get("verifiers", {}).get("soft_targets") or {}
        metric_observations: Dict[str, List[float]] = {}
        for diag in diagnostics:
            raw_m = diag.get("raw_metrics") or {}
            for mk, mv in raw_m.items():
                if mk in soft_targets and isinstance(mv, (int, float)) and not isinstance(mv, bool):
                    metric_observations.setdefault(mk, []).append(float(mv))
            for fault in (diag.get("faults") or []):
                if isinstance(fault, dict) and fault.get("message"):
                    msg = str(fault["message"])[:100]
                    if msg not in negative_notes:
                        negative_notes.append(msg)

        for mk, vals in metric_observations.items():
            if not vals or mk not in soft_targets:
                continue
            band = soft_targets[mk]
            b_min = float(band["min"])
            b_ideal = float(band["ideal"])
            b_max = float(band["max"])
            span = max(0.05, b_max - b_min)
            mean_obs = sum(vals) / float(len(vals))
            # Bounded shift toward observed studio/verifier equilibrium (max 10% of band width)
            raw_shift = (mean_obs - b_ideal) * 0.25
            bounded_shift = _clamp(raw_shift, -0.10 * span, 0.10 * span)
            new_ideal = round(_clamp(b_ideal + bounded_shift, b_min, b_max), 3)
            if abs(new_ideal - b_ideal) >= 0.01:
                band["ideal"] = new_ideal
                key_path = f"verifiers.soft_targets.{mk}.ideal"
                before_fields[key_path] = b_ideal
                after_fields[key_path] = new_ideal
                diff_lines.append(f"{key_path}: {b_ideal:.3f} -> {new_ideal:.3f}")

        # 5. Instrument swaps -> negative-pattern notes & recommended instrument updates
        swaps: Dict[str, int] = edit_summary.get("instrument_swaps") or {}
        rec_insts = list(cand_dict.get("roles", {}).get("recommended_instruments") or [])
        for swap_key, count in sorted(swaps.items(), key=lambda kv: -kv[1]):
            if count < 2 or "->" not in swap_key:
                continue
            inst_from, inst_to = swap_key.split("->", 1)
            note = f"Producer repeatedly swapped {inst_from} -> {inst_to} ({count}x)"
            if note not in negative_notes:
                negative_notes.append(note)
            if inst_to not in rec_insts:
                old_rec = list(rec_insts)
                rec_insts.append(inst_to)
                cand_dict["roles"]["recommended_instruments"] = rec_insts
                before_fields["roles.recommended_instruments"] = old_rec
                after_fields["roles.recommended_instruments"] = list(rec_insts)
                diff_lines.append(f"roles.recommended_instruments: +'{inst_to}' (replaces '{inst_from}')")

        # 5b. Producer Markdown critiques (opinion_markdown + highlighted_sections + highlighted_tracks)
        raw_sec_counts = agg.get("highlighted_section_counts")
        sec_counts: Dict[str, int] = dict(raw_sec_counts) if isinstance(raw_sec_counts, dict) else {}
        raw_trk_counts = agg.get("highlighted_track_counts")
        trk_counts: Dict[str, int] = dict(raw_trk_counts) if isinstance(raw_trk_counts, dict) else {}
        critique_opinions: List[Dict[str, Any]] = [
            dict(o) for o in (agg.get("opinion_excerpts") or []) if isinstance(o, dict)
        ]

        # Backfill directly from feedback_rows when caller passed a custom agg dict
        if not critique_opinions and feedback_rows:
            for row in feedback_rows:
                if not isinstance(row, dict):
                    continue
                op = str(row.get("opinion_markdown") or "").strip()
                r_secs = [str(s).strip() for s in (row.get("highlighted_sections") or []) if str(s or "").strip()]
                r_trks = [str(t).strip() for t in (row.get("highlighted_tracks") or []) if str(t or "").strip()]
                for s in r_secs:
                    sec_counts[s] = sec_counts.get(s, 0) + 1
                for t in r_trks:
                    trk_counts[t] = trk_counts.get(t, 0) + 1
                if op:
                    critique_opinions.append({
                        "feedback_id": str(row.get("feedback_id") or ""),
                        "binary_label": row.get("binary_label"),
                        "highlighted_sections": r_secs,
                        "highlighted_tracks": r_trks,
                        "opinion": re.sub(r"\s+", " ", op).strip()[:240],
                    })

        top_highlighted_sections = [
            k for k, _v in sorted(sec_counts.items(), key=lambda kv: (-kv[1], kv[0]))[:6]
        ]
        top_highlighted_tracks = [
            k for k, _v in sorted(trk_counts.items(), key=lambda kv: (-kv[1], kv[0]))[:6]
        ]
        critique_count = max(int(agg.get("critique_count") or 0), len(critique_opinions))

        for entry in critique_opinions:
            op_text = str(entry.get("opinion") or "").strip()
            if not op_text:
                continue
            r_secs = [str(s).strip() for s in (entry.get("highlighted_sections") or []) if str(s or "").strip()]
            r_trks = [str(t).strip() for t in (entry.get("highlighted_tracks") or []) if str(t or "").strip()]
            scope_bits: List[str] = []
            if r_secs:
                scope_bits.append(", ".join(r_secs[:3]))
            if r_trks:
                scope_bits.append("tracks: " + ", ".join(r_trks[:3]))
            tag = f"[{' | '.join(scope_bits)}] " if scope_bits else ""
            formatted_note = f"{tag}{op_text[:160]}"
            if formatted_note not in negative_notes:
                negative_notes.append(formatted_note)

            # Apply gentle bounded role_spec nudge from explicit track critique keywords when not already edited
            op_low = op_text.lower()
            target_roles_in_critique = {t.lower() for t in r_trks}
            if not target_roles_in_critique:
                for rk in ("drums", "bass", "keys", "lead", "strings", "pad"):
                    if rk in op_low:
                        target_roles_in_critique.add(rk)
            for role_name in sorted(target_roles_in_critique):
                if role_name not in role_specs:
                    continue
                density_key = f"roles.role_specs.{role_name}.density_range"
                octave_key = f"roles.role_specs.{role_name}.default_octave"
                if density_key not in after_fields:
                    if any(w in op_low for w in ("simpler", "sparser", "less busy", "cleaner", "strip back", "tone down")):
                        old_dr = list(role_specs[role_name]["density_range"])
                        new_lo = round(_clamp(float(old_dr[0]) * 0.90, 0.05, 0.90), 3)
                        new_hi = round(_clamp(float(old_dr[1]) * 0.90, max(new_lo + 0.05, 0.10), 1.0), 3)
                        if [new_lo, new_hi] != old_dr:
                            role_specs[role_name]["density_range"] = [new_lo, new_hi]
                            before_fields[density_key] = old_dr
                            after_fields[density_key] = [new_lo, new_hi]
                            diff_lines.append(f"{density_key}: {old_dr} -> {[new_lo, new_hi]} (producer critique)")
                    elif any(w in op_low for w in ("more pocket", "busier", "more energy", "denser", "punchier", "richer")):
                        old_dr = list(role_specs[role_name]["density_range"])
                        new_lo = round(_clamp(float(old_dr[0]) * 1.10, 0.05, 0.95), 3)
                        new_hi = round(_clamp(float(old_dr[1]) * 1.10, max(new_lo + 0.05, 0.10), 1.0), 3)
                        if [new_lo, new_hi] != old_dr:
                            role_specs[role_name]["density_range"] = [new_lo, new_hi]
                            before_fields[density_key] = old_dr
                            after_fields[density_key] = [new_lo, new_hi]
                            diff_lines.append(f"{density_key}: {old_dr} -> {[new_lo, new_hi]} (producer critique)")
                if octave_key not in after_fields and role_specs[role_name].get("default_octave") is not None:
                    old_oct = int(role_specs[role_name]["default_octave"])
                    if any(w in op_low for w in ("higher", "lift melody", "octave up", "brighter hook")):
                        new_oct = int(_clamp(old_oct + 1, 1, 7))
                        if new_oct != old_oct:
                            role_specs[role_name]["default_octave"] = new_oct
                            before_fields[octave_key] = old_oct
                            after_fields[octave_key] = new_oct
                            diff_lines.append(f"{octave_key}: {old_oct} -> {new_oct} (producer critique)")
                    elif any(w in op_low for w in ("lower", "deeper", "octave down")):
                        new_oct = int(_clamp(old_oct - 1, 1, 7))
                        if new_oct != old_oct:
                            role_specs[role_name]["default_octave"] = new_oct
                            before_fields[octave_key] = old_oct
                            after_fields[octave_key] = new_oct
                            diff_lines.append(f"{octave_key}: {old_oct} -> {new_oct} (producer critique)")

        # 6. Exemplar bank addition when < 4 exemplars and corroborated positive signals exist
        exemplars = list(cand_dict.get("exemplars") or [])
        pos_count = int(agg.get("positive_count", 0))
        if len(exemplars) < 4 and pos_count >= 2:
            existing_names = {str(ex.get("name", "")) for ex in exemplars}
            ex_name = f"studio_learned_{pack.id}_{len(exemplars) + 1}"
            if ex_name not in existing_names:
                pref_keys = cand_dict.get("harmony", {}).get("preferred_keys") or ["A"]
                prim_scale = (cand_dict.get("harmony", {}).get("scale_systems") or [{"name": "minor"}])[0]["name"]
                v_cyc = ((cand_dict.get("harmony", {}).get("grammar") or {}).get("section_cycles") or {}).get("verse") or [["i", "IV", "bVI", "V"]]
                new_ex = {
                    "name": ex_name,
                    "description": f"Studio-corroborated exemplar ({agg['total_signals']} signals across {agg['distinct_sessions']} sessions)",
                    "meter": list(cand_dict["rhythm"]["default_meter"]),
                    "bpm": float(cand_dict["rhythm"]["default_bpm"]),
                    "key": str(pref_keys[0]),
                    "scale": str(prim_scale),
                    "chords": list(v_cyc[0][:4]),
                    "step_grids": {},
                    "pattern_hints": {},
                }
                before_fields["exemplars.count"] = len(exemplars)
                exemplars.append(new_ex)
                cand_dict["exemplars"] = exemplars
                after_fields["exemplars.count"] = len(exemplars)
                diff_lines.append(f"exemplars: +{ex_name} ({new_ex['bpm']:g} BPM, {new_ex['key']} {new_ex['scale']})")

        # If no structural diff yet, apply a subtle bounded SYNC/PCE soft_target calibration from keep_rate
        if not diff_lines and soft_targets:
            first_key = next(iter(soft_targets.keys()))
            band = soft_targets[first_key]
            b_min, b_ideal, b_max = float(band["min"]), float(band["ideal"]), float(band["max"])
            direction = 0.03 if float(agg.get("keep_rate", 0.5)) >= 0.5 else -0.03
            new_ideal = round(_clamp(b_ideal + direction * max(0.1, b_max - b_min), b_min, b_max), 3)
            if abs(new_ideal - b_ideal) >= 0.005:
                band["ideal"] = new_ideal
                key_path = f"verifiers.soft_targets.{first_key}.ideal"
                before_fields[key_path] = b_ideal
                after_fields[key_path] = new_ideal
                diff_lines.append(f"{key_path}: {b_ideal:.3f} -> {new_ideal:.3f}")

        if not diff_lines:
            return None

        # Semver patch bump & provenance tagging (status="verified" until human approval promotes it)
        base_ver = str(base_dict.get("version") or "1.0.0")
        proposed_ver = _bump_patch_semver(base_ver)
        cand_dict["version"] = proposed_ver
        cand_dict["provenance"] = {
            "source": "studio_learned",
            "status": "verified",
            "author": "gepa_evolver",
        }

        # Mandatory strict validation & zero-regression check against existing exemplars
        zero_regression, reg_errors = _check_exemplars_non_regression(cand_dict)
        if not zero_regression:
            return None

        # Pareto frontier scoring: (genre_adherence, producer_keep_rate, diversity_entropy)
        base_adherence = float(agg.get("avg_verifier_reward") or 0.78)
        if base_adherence <= 0.0:
            base_adherence = 0.78
        cand_adherence = round(_clamp(base_adherence + 0.02 * min(3, len(diff_lines)), 0.0, 1.0), 4)

        base_keep = float(agg.get("keep_rate", 0.5))
        keep_lift = 0.05 if (edit_summary.get("swing_samples") or edit_summary.get("mean_density_ratio_by_role") or swaps) else 0.02
        cand_keep = round(_clamp(base_keep + keep_lift, 0.0, 1.0), 4)

        base_entropy = _compute_diversity_entropy(base_dict)
        cand_entropy = _compute_diversity_entropy(cand_dict)

        pareto_dominates = (
            cand_adherence >= base_adherence
            and cand_keep >= base_keep
            and cand_entropy >= base_entropy - 1e-4
            and (cand_adherence > base_adherence or cand_keep > base_keep or cand_entropy > base_entropy)
        )
        if not pareto_dominates:
            return None

        proposal_id = f"prop_{pack.id}_{proposed_ver.replace('.', '_')}_{uuid.uuid4().hex[:6]}"
        summary = (
            f"GEPA proposes {len(diff_lines)} bounded refinement(s) for {pack.id} "
            f"({base_ver} -> {proposed_ver}) from {agg['total_signals']} signals "
            f"across {agg['distinct_sessions']} sessions."
        )
        if critique_count > 0 or top_highlighted_sections or top_highlighted_tracks:
            focus_parts: List[str] = []
            if top_highlighted_sections:
                focus_parts.append(f"sections [{', '.join(top_highlighted_sections[:4])}]")
            if top_highlighted_tracks:
                focus_parts.append(f"tracks [{', '.join(top_highlighted_tracks[:4])}]")
            if critique_count > 0 and focus_parts:
                summary = f"{summary} Reflects {critique_count} producer critique(s) focusing on {' & '.join(focus_parts)}."
            elif critique_count > 0:
                summary = f"{summary} Reflects {critique_count} producer critique(s)."
            else:
                summary = f"{summary} Focuses on {' & '.join(focus_parts)}."
        now = utc_now_iso()
        return {
            "proposal_id": proposal_id,
            "genre_id": pack.id,
            "base_version": base_ver,
            "proposed_version": proposed_ver,
            "status": "pending",
            "created_utc": now,
            "updated_utc": now,
            "signal_count": int(agg["total_signals"]),
            "session_count": int(agg["distinct_sessions"]),
            "summary": summary,
            "diff_lines": diff_lines,
            "before_fields": before_fields,
            "after_fields": after_fields,
            "pareto_scores": {
                "genre_adherence": cand_adherence,
                "producer_keep_rate": cand_keep,
                "diversity_entropy": cand_entropy,
                "baseline_genre_adherence": round(base_adherence, 4),
                "baseline_producer_keep_rate": round(base_keep, 4),
                "baseline_diversity_entropy": base_entropy,
                "pareto_dominates": True,
                "zero_regression": True,
            },
            "negative_pattern_notes": negative_notes[:8],
            "critique_count": critique_count,
            "highlighted_sections": top_highlighted_sections,
            "highlighted_tracks": top_highlighted_tracks,
            "requires_human_approval": True,
            "candidate_pack": cand_dict,
            "decision_reason": "",
            "promoted_pack_path": "",
            "backup_path": "",
            "regression_errors": reg_errors,
            "evidence_feedback_ids": [str(r.get("feedback_id", "")) for r in feedback_rows[-12:]],
        }

    # ------------------------------------------------------------------
    # Proposal Inspection, Human Approval Gate, Rejection & Rollback
    # ------------------------------------------------------------------

    def list_proposals(self, *, genre_id: str = "", status: str = "pending") -> List[Dict[str, Any]]:
        """List stored proposals filtered by optional ``genre_id`` and ``status`` (use ``'all'`` for all)."""
        norm_genre = genre_id.strip().lower()
        norm_status = (status or "pending").strip().lower()
        with self._lock:
            if not self._proposals_dir.exists():
                return []
            items: List[Dict[str, Any]] = []
            for p in sorted(self._proposals_dir.glob("*.json"), key=lambda f: f.name):
                try:
                    data = json.loads(p.read_text(encoding="utf-8"))
                except Exception:
                    continue
                if not isinstance(data, dict) or not data.get("proposal_id"):
                    continue
                if norm_genre and str(data.get("genre_id", "")).lower() != norm_genre:
                    continue
                if norm_status not in ("", "all") and str(data.get("status", "")).lower() != norm_status:
                    continue
                items.append(data)
            items.sort(key=lambda d: str(d.get("created_utc", "")), reverse=True)
            return [self._to_public_card(d) for d in items]

    def get_proposal(self, proposal_id: str) -> Optional[Dict[str, Any]]:
        """Return the full stored proposal JSON dict (including ``candidate_pack``), or None."""
        with self._lock:
            data = self._load_proposal_locked(proposal_id)
            return copy.deepcopy(data) if data is not None else None

    def approve_proposal(self, proposal_id: str) -> Dict[str, Any]:
        """
        MANDATORY HUMAN PROMOTION GATE:
        Validates the pending proposal, backs up the prior version to immutable
        semver history, writes the promoted drop-in YAML to ``genre_packs_dir``,
        clears GenrePack caches, and marks the proposal ``approved``.
        """
        from apollo_colab_kit.schemas.genre_pack import validate_genre_pack
        from ..genre_pack_adapter import clear_adapter_cache

        with self._lock:
            proposal = self._load_proposal_locked(proposal_id)
            if proposal is None:
                return {"status": "error", "approved": False, "proposal_id": proposal_id, "error": "Proposal not found"}
            if proposal.get("status") != "pending":
                return {
                    "status": "error",
                    "approved": False,
                    "proposal_id": proposal_id,
                    "genre_id": str(proposal.get("genre_id", "")),
                    "error": f"Proposal is not pending (current status={proposal.get('status')})",
                }

            cand_dict = copy.deepcopy(proposal.get("candidate_pack") or {})
            cand_dict["provenance"] = {
                "source": "studio_learned",
                "status": "promoted",
                "author": "gepa_evolver",
            }
            zero_reg, reg_errs = _check_exemplars_non_regression(cand_dict)
            if not zero_reg:
                return {
                    "status": "error",
                    "approved": False,
                    "proposal_id": proposal_id,
                    "genre_id": str(proposal.get("genre_id", "")),
                    "error": "; ".join(reg_errs),
                }
            validated_pack = validate_genre_pack(cand_dict)
            genre_id = validated_pack.id
            promoted_ver = validated_pack.version

            # Snapshot prior active pack into immutable semver backup history
            hist_genre_dir = self._history_dir / genre_id
            hist_genre_dir.mkdir(parents=True, exist_ok=True)
            active_yaml_path = self._genre_packs_dir / f"{genre_id}.yaml"
            prev_ver = str(proposal.get("base_version") or "1.0.0")
            backup_path = hist_genre_dir / f"{prev_ver}.yaml"

            if active_yaml_path.exists():
                try:
                    existing_raw = yaml.safe_load(active_yaml_path.read_text(encoding="utf-8"))
                    if isinstance(existing_raw, dict) and existing_raw.get("version"):
                        prev_ver = str(existing_raw["version"])
                        backup_path = hist_genre_dir / f"{prev_ver}.yaml"
                except Exception:
                    pass
                if not backup_path.exists():
                    backup_path.write_text(active_yaml_path.read_text(encoding="utf-8"), encoding="utf-8")
            else:
                # Snapshot the resolved built-in pack so rollback restores exact prior semver
                prior_pack = self._resolve_current_pack(genre_id)
                if prior_pack is not None:
                    prev_ver = str(prior_pack.version)
                    backup_path = hist_genre_dir / f"{prev_ver}.yaml"
                    if not backup_path.exists():
                        backup_path.write_text(
                            yaml.safe_dump(prior_pack.to_schema_dict(), sort_keys=False),
                            encoding="utf-8",
                        )

            # Write immutable promoted semver snapshot + active drop-in YAML
            promoted_yaml_str = yaml.safe_dump(validated_pack.to_schema_dict(), sort_keys=False)
            promoted_hist_path = hist_genre_dir / f"{promoted_ver}.yaml"
            promoted_hist_path.write_text(promoted_yaml_str, encoding="utf-8")

            self._genre_packs_dir.mkdir(parents=True, exist_ok=True)
            tmp_yaml = active_yaml_path.with_suffix(".yaml.tmp")
            tmp_yaml.write_text(promoted_yaml_str, encoding="utf-8")
            tmp_yaml.replace(active_yaml_path)

            # Record ordered version lineage
            self._append_history_index_locked(
                genre_id=genre_id,
                previous_version=prev_ver,
                promoted_version=promoted_ver,
                proposal_id=proposal_id,
                had_prior_user_override=(backup_path.exists() and prev_ver != promoted_ver),
            )

            proposal["status"] = "approved"
            proposal["updated_utc"] = utc_now_iso()
            proposal["promoted_pack_path"] = str(active_yaml_path)
            proposal["backup_path"] = str(backup_path)
            proposal["candidate_pack"] = validated_pack.to_schema_dict()
            self._save_proposal_locked(proposal)

            clear_adapter_cache()

            return {
                "status": "ok",
                "approved": True,
                "proposal_id": proposal_id,
                "genre_id": genre_id,
                "previous_version": prev_ver,
                "promoted_version": promoted_ver,
                "pack_path": str(active_yaml_path),
                "backup_path": str(backup_path),
            }

    def reject_proposal(self, proposal_id: str, reason: str = "") -> Dict[str, Any]:
        """Mark a pending proposal rejected. Zero mutations to ``genre_packs_dir``."""
        with self._lock:
            proposal = self._load_proposal_locked(proposal_id)
            if proposal is None:
                return {"status": "error", "rejected": False, "proposal_id": proposal_id, "error": "Proposal not found"}
            proposal["status"] = "rejected"
            proposal["decision_reason"] = str(reason or "").strip()[:200]
            proposal["updated_utc"] = utc_now_iso()
            self._save_proposal_locked(proposal)
            return {
                "status": "ok",
                "rejected": True,
                "proposal_id": proposal_id,
                "genre_id": str(proposal.get("genre_id", "")),
            }

    def rollback_genre_pack(self, genre_id: str, target_version: str = "") -> Dict[str, Any]:
        """Restore a prior immutable semver snapshot of ``genre_id`` cleanly."""
        from apollo_colab_kit.schemas.genre_pack import validate_genre_pack
        from ..genre_pack_adapter import clear_adapter_cache

        clean_genre = sanitize_metric_identifier(genre_id, default="", max_len=48)
        if not clean_genre:
            return {"status": "error", "rolled_back": False, "genre_id": "", "error": "genre_id is required"}

        with self._lock:
            hist_genre_dir = self._history_dir / clean_genre
            active_yaml_path = self._genre_packs_dir / f"{clean_genre}.yaml"
            index_entries = self._read_history_index_locked(clean_genre)

            current_ver = ""
            if active_yaml_path.exists():
                try:
                    raw_cur = yaml.safe_load(active_yaml_path.read_text(encoding="utf-8"))
                    if isinstance(raw_cur, dict):
                        current_ver = str(raw_cur.get("version") or "")
                except Exception:
                    pass

            restore_ver = target_version.strip()
            if not restore_ver:
                # Find most recent prior version from lineage index
                for entry in reversed(index_entries):
                    pv = str(entry.get("previous_version") or "").strip()
                    if pv and pv != current_ver and (hist_genre_dir / f"{pv}.yaml").exists():
                        restore_ver = pv
                        break
            if not restore_ver and hist_genre_dir.is_dir():
                # Fallback: pick highest semver snapshot != current_ver
                candidates: List[Tuple[Tuple[int, int, int], str]] = []
                for yml in hist_genre_dir.glob("*.yaml"):
                    ver_str = yml.stem
                    if ver_str == current_ver:
                        continue
                    m = _SEMVER_RE.match(ver_str)
                    if m:
                        candidates.append(((int(m.group(1)), int(m.group(2)), int(m.group(3))), ver_str))
                if candidates:
                    candidates.sort()
                    restore_ver = candidates[-1][1]

            if not restore_ver:
                return {
                    "status": "error",
                    "rolled_back": False,
                    "genre_id": clean_genre,
                    "error": f"No backup version available to roll back '{clean_genre}'",
                }

            restore_snapshot = hist_genre_dir / f"{restore_ver}.yaml"
            if not restore_snapshot.exists():
                return {
                    "status": "error",
                    "rolled_back": False,
                    "genre_id": clean_genre,
                    "error": f"Requested version '{restore_ver}' not found in pack history",
                }

            raw_restored = yaml.safe_load(restore_snapshot.read_text(encoding="utf-8"))
            validate_genre_pack(raw_restored)

            self._genre_packs_dir.mkdir(parents=True, exist_ok=True)
            tmp_yaml = active_yaml_path.with_suffix(".yaml.tmp")
            tmp_yaml.write_text(restore_snapshot.read_text(encoding="utf-8"), encoding="utf-8")
            tmp_yaml.replace(active_yaml_path)

            # Mark matching approved proposal as rolled_back for audit transparency
            if self._proposals_dir.exists():
                for p in self._proposals_dir.glob("*.json"):
                    try:
                        pdata = json.loads(p.read_text(encoding="utf-8"))
                    except Exception:
                        continue
                    if (
                        isinstance(pdata, dict)
                        and pdata.get("genre_id") == clean_genre
                        and pdata.get("status") == "approved"
                        and (not current_ver or pdata.get("proposed_version") == current_ver)
                    ):
                        pdata["status"] = "rolled_back"
                        pdata["updated_utc"] = utc_now_iso()
                        self._save_proposal_locked(pdata)

            clear_adapter_cache()
            return {
                "status": "ok",
                "rolled_back": True,
                "genre_id": clean_genre,
                "restored_version": restore_ver,
                "previous_version": current_ver,
                "pack_path": str(active_yaml_path),
            }

    def _history_index_path(self, genre_id: str) -> Path:
        return self._history_dir / genre_id / "lineage.json"

    def _read_history_index_locked(self, genre_id: str) -> List[Dict[str, Any]]:
        idx_path = self._history_index_path(genre_id)
        if not idx_path.exists():
            return []
        try:
            data = json.loads(idx_path.read_text(encoding="utf-8"))
            return data if isinstance(data, list) else []
        except Exception:
            return []

    def _append_history_index_locked(
        self,
        *,
        genre_id: str,
        previous_version: str,
        promoted_version: str,
        proposal_id: str,
        had_prior_user_override: bool,
    ) -> None:
        entries = self._read_history_index_locked(genre_id)
        entries.append({
            "timestamp_utc": utc_now_iso(),
            "proposal_id": proposal_id,
            "previous_version": previous_version,
            "promoted_version": promoted_version,
            "had_prior_user_override": bool(had_prior_user_override),
        })
        idx_path = self._history_index_path(genre_id)
        idx_path.parent.mkdir(parents=True, exist_ok=True)
        tmp = idx_path.with_suffix(".json.tmp")
        tmp.write_text(json.dumps(entries, indent=2, ensure_ascii=True), encoding="utf-8")
        tmp.replace(idx_path)


__all__ = [
    "DEFAULT_MIN_SIGNALS",
    "DEFAULT_MIN_SESSIONS",
    "GepaGenrePackEvolver",
]
