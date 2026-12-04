"""Deterministic, hard-gated ``[0.0, 1.0]`` GRPO / RLVR reward functions for Apollo.

All rewards are 100% pure Python (stdlib + ``mido`` + ``pydantic`` + ``PyYAML``),
deterministic, finite, and strictly bounded in ``[0.0, 1.0]``.

Closes all 4 active Slice 4 RLVR reward-hacking loopholes:
1. Unregistered/unknown genres cap at ``<= 0.50`` (no free ``1.0`` pass) and
   missing ``mandatory_instruments`` emit ``ERROR`` hard-gate failures.
2. Plan-only (text-only) rollouts enforce ``plan_fidelity``,
   ``harmonic_structure`` (>= 1 chord/2 bars, ``tension_curve`` std >= 0.08,
   valid section bar sum), and ``instrumentation_diversity`` so degenerate
   1-section/1-track/empty-chord plans fail ``G_hard`` and cap at ``<= 0.25``.
3. Silent-track critic hacking is blocked via ``compute_bkas`` (``0.0``/FAIL on
   empty ``kick_ticks`` for drum-requiring genres; ``lock`` vs ``interweave``
   modes) and ``compute_vlc`` (FAIL/``0.0`` score on ``< 2`` chord voicings).
4. 2-tier multiplicative hard gate ``G_hard(x, y)`` caps any invalid or
   degenerate rollout at ``<= 0.25``, while valid rollouts scale in
   ``[0.25, 1.0]`` with ``P_rep`` (4-bar repeat) and ``P_dup`` (batch Jaccard)
   anti-mode-collapse penalties, and ``evaluate_with_diagnostics()`` emits
   typed ``VerifierDiagnosticV1`` payloads.
"""

from __future__ import annotations

import json
import math
import re
import statistics
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Dict, List, Mapping, Optional, Sequence, Set, Tuple, Union

from pydantic import ValidationError

from ..genre_packs import normalize_genre_key, resolve_genre_pack
from ..schemas.genre_pack import GenreArchetypeV1, GenrePackV1
from ..schemas.rsi_records import DiagnosticFaultV1, VerifierDiagnosticV1
from ..schemas.score_plan import ScorePlanV1
from .critics import run_all_critics
from .genre_rules import (
    UNKNOWN_GENRE_SCORE_CAP,
    GenreRulesEngine,
    RuleSeverity,
    get_genre_rules,
)
from .instrument_ranges import get_range
from .instrument_roles import (
    normalize_track_role,
    resolve_plan_archetype,
    track_active_in_section,
)
from .midi_features import (
    compute_batch_novelty_penalty,
    compute_plan_4bar_repeat_rate,
    compute_repetition_penalty,
    compute_section_contrast,
    extract_critic_features_from_midi,
    extract_mir_features_from_midi,
    extract_note_tuples_from_midi,
    extract_plan_fingerprint,
)
from .quality import QualityValidator, resolve_scale_intervals, score_metric_band


_JSON_FENCE_RE = re.compile(r"```(?:json)?\s*(\{.*\})\s*```", re.DOTALL)
_PROMPT_BPM_RE = re.compile(r"\b(\d{2,3}(?:\.\d+)?)\s*bpm\b", re.IGNORECASE)
_PROMPT_KEY_MODE_RE = re.compile(
    r"\bin\s+([A-G][#b]?)\s+(major|minor|dorian|phrygian|lydian|mixolydian|locrian)\b",
    re.IGNORECASE,
)

_REQUIRED_SCORE_PLAN_KEYS = (
    "schema_version",
    "prompt",
    "bpm",
    "key",
    "mode",
    "sections",
    "tracks",
)

HARD_GATE_FAIL_CAP = 0.25
MIN_TENSION_STD = 0.08
DEFAULT_ALPHA_REP = 0.25
DEFAULT_ALPHA_NOV = 0.30
DEFAULT_TAU_GENRE = 0.50

DEFAULT_REWARD_WEIGHTS: Dict[str, float] = {
    "schema": 0.15,
    "genre_rules": 0.20,
    "plan_fidelity": 0.15,
    "harmonic_structure": 0.15,
    "instrumentation_diversity": 0.10,
    "instrument_range": 0.08,
    "critics": 0.09,
    "midi_quality": 0.08,
}


def _clamp01(value: float) -> float:
    if not math.isfinite(value):
        return 0.0
    return max(0.0, min(1.0, float(value)))


def _try_parse_json_dict(candidate: Any) -> Optional[Dict[str, Any]]:
    if isinstance(candidate, ScorePlanV1):
        return candidate.to_schema_dict()
    if isinstance(candidate, Mapping):
        return dict(candidate)
    if not isinstance(candidate, str):
        return None
    text = candidate.strip()
    if not text:
        return None
    fenced = _JSON_FENCE_RE.search(text)
    if fenced:
        text = fenced.group(1).strip()
    try:
        parsed = json.loads(text)
    except (json.JSONDecodeError, ValueError):
        return None
    return parsed if isinstance(parsed, dict) else None


def _resolve_pack_safe(genre: Optional[str]) -> Optional[GenrePackV1]:
    if not genre:
        return None
    try:
        return resolve_genre_pack(str(genre))
    except Exception:
        return None


def _extract_tracks_summary(
    parsed: Mapping[str, Any],
) -> Tuple[List[str], List[str], List[str], List[str]]:
    """Extract ``(instruments, drums, patterns, roles)`` from a ``ScorePlanV1`` dict."""
    instruments: List[str] = []
    drums: List[str] = []
    patterns: List[str] = []
    roles: List[str] = []

    for track in parsed.get("tracks") or []:
        if not isinstance(track, Mapping):
            continue
        role = str(track.get("role") or "").strip().lower()
        inst = str(track.get("instrument") or "").strip().lower()
        hint = str(track.get("pattern_hint") or "").strip().lower()
        if role:
            roles.append(role)
        if hint:
            patterns.append(hint)
        if not inst:
            continue
        if role == "drums":
            drums.append(inst)
        else:
            instruments.append(inst)
    return instruments, drums, patterns, roles


@dataclass(frozen=True)
class RewardBreakdown:
    """Detailed breakdown of deterministic hard-gated GRPO / RLVR verifier rewards."""

    total_reward: float
    schema_reward: float
    genre_rules_reward: float
    instrument_range_reward: float
    critics_reward: float
    midi_quality_reward: float
    weights: Dict[str, float] = field(default_factory=dict)
    diagnostics: Dict[str, Any] = field(default_factory=dict)
    # Slice 4 additions (defaulted for full backward compatibility)
    plan_fidelity_reward: float = 1.0
    harmonic_structure_reward: float = 1.0
    instrumentation_diversity_reward: float = 1.0
    hard_gate_passed: bool = True
    hard_gates: Dict[str, bool] = field(default_factory=dict)
    repetition_penalty: float = 0.0
    novelty_penalty: float = 0.0
    verifier_diagnostic: Optional[VerifierDiagnosticV1] = None

    def to_dict(self) -> Dict[str, Any]:
        return {
            "total_reward": self.total_reward,
            "schema_reward": self.schema_reward,
            "genre_rules_reward": self.genre_rules_reward,
            "plan_fidelity_reward": self.plan_fidelity_reward,
            "harmonic_structure_reward": self.harmonic_structure_reward,
            "instrumentation_diversity_reward": self.instrumentation_diversity_reward,
            "instrument_range_reward": self.instrument_range_reward,
            "critics_reward": self.critics_reward,
            "midi_quality_reward": self.midi_quality_reward,
            "hard_gate_passed": self.hard_gate_passed,
            "hard_gates": dict(self.hard_gates),
            "repetition_penalty": self.repetition_penalty,
            "novelty_penalty": self.novelty_penalty,
            "weights": dict(self.weights),
            "diagnostics": dict(self.diagnostics),
        }


# =============================================================================
# INDIVIDUAL REWARD COMPONENTS
# =============================================================================


def schema_reward(completion: Union[str, Mapping[str, Any], ScorePlanV1]) -> float:
    """Compute shaped schema validity reward in ``[0.0, 1.0]``.

    - ``0.0``: unparseable / non-object output
    - ``0.15 .. 0.50``: valid JSON object with partial required keys
    - ``1.0``: strict ``ScorePlanV1`` Pydantic validation passes with zero errors
    """
    if isinstance(completion, ScorePlanV1):
        return 1.0
    parsed = _try_parse_json_dict(completion)
    if parsed is None:
        return 0.0

    try:
        ScorePlanV1.model_validate(parsed)
        return 1.0
    except ValidationError:
        present = sum(1 for key in _REQUIRED_SCORE_PLAN_KEYS if key in parsed)
        fraction = present / float(len(_REQUIRED_SCORE_PLAN_KEYS))
        return round(_clamp01(0.15 + 0.35 * fraction), 6)


def genre_rules_reward(
    plan_or_elements: Union[str, Mapping[str, Any], ScorePlanV1, Sequence[str]],
    *,
    genre: Optional[str] = None,
    drum_elements: Optional[Sequence[str]] = None,
    patterns_used: Optional[Sequence[str]] = None,
    engine: Optional[GenreRulesEngine] = None,
    genre_pack: Optional[GenrePackV1] = None,
    archetype: Optional[GenreArchetypeV1] = None,
) -> float:
    """Compute deterministic genre-rules conformance reward in ``[0.0, 1.0]``.

    Closes Loophole #1:
    - Unregistered / unknown genres cap at ``0.50`` instead of ``1.0``.
    - Missing ``mandatory_instruments`` emit ``ERROR`` (``-0.40`` each).
    """
    rules = engine or get_genre_rules()
    resolved_genre = (genre or "").strip().lower()
    instruments: List[str] = []
    drums: List[str] = list(drum_elements or [])
    patterns: List[str] = list(patterns_used or [])
    roles_present: Optional[List[str]] = None
    plan_tracks: Optional[Sequence[Mapping[str, Any]]] = None
    effective_archetype = archetype

    if isinstance(plan_or_elements, (list, tuple, set)):
        instruments = [str(x).strip().lower() for x in plan_or_elements if str(x).strip()]
    else:
        parsed = _try_parse_json_dict(plan_or_elements)
        if parsed is None:
            return 0.0
        if not resolved_genre:
            resolved_genre = str(parsed.get("genre") or "").strip().lower()
        p_insts, p_drums, p_pats, p_roles = _extract_tracks_summary(parsed)
        instruments.extend(p_insts)
        drums.extend(p_drums)
        patterns.extend(p_pats)
        roles_present = p_roles
        raw_tracks = parsed.get("tracks")
        if isinstance(raw_tracks, list):
            plan_tracks = [t for t in raw_tracks if isinstance(t, Mapping)]
        if effective_archetype is None:
            eff_pack = genre_pack or _resolve_pack_safe(resolved_genre)
            effective_archetype = resolve_plan_archetype(parsed, eff_pack)

    if not resolved_genre:
        return UNKNOWN_GENRE_SCORE_CAP

    result = rules.validate_elements(
        resolved_genre,
        instruments=instruments,
        drum_elements=drums,
        patterns_used=patterns or None,
        genre_pack=genre_pack,
        roles_present=roles_present,
        tracks=plan_tracks,
        archetype=effective_archetype,
    )
    return result.compute_score()


def _evaluate_plan_fidelity(
    parsed: Mapping[str, Any],
    *,
    genre_pack: Optional[GenrePackV1] = None,
) -> Tuple[float, bool, List[DiagnosticFaultV1], Dict[str, Any]]:
    """Evaluate prompt + GenrePack fidelity for a parsed ``ScorePlanV1``."""
    faults: List[DiagnosticFaultV1] = []
    checks_passed = 0.0
    checks_total = 0.0
    hard_ok = True
    meta: Dict[str, Any] = {}

    prompt_text = str(parsed.get("prompt") or "")
    raw_bpm = parsed.get("bpm")
    bpm = float(raw_bpm) if isinstance(raw_bpm, (int, float)) and not isinstance(raw_bpm, bool) else 0.0
    key = str(parsed.get("key") or "").strip()
    mode = str(parsed.get("mode") or "").strip().lower()
    raw_ts = parsed.get("time_signature")
    time_sig: Optional[Tuple[int, int]] = (
        (int(raw_ts[0]), int(raw_ts[1]))
        if isinstance(raw_ts, (list, tuple)) and len(raw_ts) == 2
        else None
    )

    bpm_tol = genre_pack.verifiers.hard_invariants.bpm_tolerance if genre_pack is not None else 8.0

    # 1. Pack BPM range conformance
    if genre_pack is not None:
        checks_total += 1.0
        lo, hi = genre_pack.rhythm.bpm_range
        if lo <= bpm <= hi:
            checks_passed += 1.0
        elif (lo - bpm_tol) <= bpm <= (hi + bpm_tol):
            checks_passed += 0.5
            faults.append(
                DiagnosticFaultV1(
                    gate_id="bpm_soft_drift",
                    severity="warning",
                    message=f"BPM {bpm:.1f} slightly outside {genre_pack.id} range [{lo:.0f}, {hi:.0f}]",
                    metric_name="bpm",
                    measured_value=bpm,
                    expected_range=(lo, hi),
                    suggested_repair_tool="author_score_plan",
                    repair_params={"target_bpm": genre_pack.rhythm.default_bpm},
                )
            )
        else:
            hard_ok = False
            faults.append(
                DiagnosticFaultV1(
                    gate_id="bpm_out_of_pack_range",
                    severity="error",
                    message=f"BPM {bpm:.1f} violates {genre_pack.id} range [{lo:.0f}, {hi:.0f}] (+/-{bpm_tol:.0f})",
                    metric_name="bpm",
                    measured_value=bpm,
                    expected_range=(lo, hi),
                    suggested_repair_tool="author_score_plan",
                    repair_params={"target_bpm": genre_pack.rhythm.default_bpm},
                )
            )

    # 2. Explicit prompt BPM match
    bpm_match = _PROMPT_BPM_RE.search(prompt_text)
    if bpm_match:
        checks_total += 1.0
        req_bpm = float(bpm_match.group(1))
        diff = abs(bpm - req_bpm)
        if diff <= 2.0:
            checks_passed += 1.0
        elif diff <= bpm_tol:
            checks_passed += 0.5
        else:
            hard_ok = False
            faults.append(
                DiagnosticFaultV1(
                    gate_id="prompt_bpm_mismatch",
                    severity="error",
                    message=f"Plan BPM {bpm:.1f} disagrees with prompt BPM {req_bpm:.1f}",
                    metric_name="bpm",
                    measured_value=bpm,
                    expected_range=(max(30.0, req_bpm - bpm_tol), min(220.0, req_bpm + bpm_tol)),
                    suggested_repair_tool="author_score_plan",
                    repair_params={"target_bpm": req_bpm},
                )
            )

    # 3. Explicit prompt Key/Mode match
    km_match = _PROMPT_KEY_MODE_RE.search(prompt_text)
    if km_match:
        checks_total += 1.0
        req_key = km_match.group(1).upper()
        req_mode = km_match.group(2).lower()
        key_ok = key.upper() == req_key
        mode_ok = mode == req_mode
        if key_ok and mode_ok:
            checks_passed += 1.0
        elif key_ok or mode_ok:
            checks_passed += 0.5
            faults.append(
                DiagnosticFaultV1(
                    gate_id="prompt_key_mode_mismatch",
                    severity="warning",
                    message=f"Plan {key} {mode} partially differs from prompt {req_key} {req_mode}",
                    metric_name="key_mode",
                    suggested_repair_tool="author_score_plan",
                    repair_params={"key": req_key, "mode": req_mode},
                )
            )
        else:
            hard_ok = False
            faults.append(
                DiagnosticFaultV1(
                    gate_id="prompt_key_mode_mismatch",
                    severity="error",
                    message=f"Plan {key} {mode} mismatches prompt {req_key} {req_mode}",
                    metric_name="key_mode",
                    suggested_repair_tool="author_score_plan",
                    repair_params={"key": req_key, "mode": req_mode},
                )
            )

    # 4. Time signature conformance to pack allowed_meters
    if genre_pack is not None:
        checks_total += 1.0
        eff_ts = time_sig or (4, 4)
        if eff_ts in genre_pack.rhythm.allowed_meters:
            checks_passed += 1.0
        elif time_sig is None:
            # ScorePlanV1 omits optional time_signature (defaults to 4/4 in legacy plans);
            # warn if pack prefers non-4/4 like 6/8 unless explicitly mismatched
            checks_passed += 0.5
            faults.append(
                DiagnosticFaultV1(
                    gate_id="meter_unspecified_non_4_4",
                    severity="warning",
                    message=f"Genre {genre_pack.id} expects meter {genre_pack.rhythm.default_meter}, plan omitted time_signature",
                    metric_name="time_signature",
                    suggested_repair_tool="author_score_plan",
                    repair_params={"time_signature": list(genre_pack.rhythm.default_meter)},
                )
            )
        else:
            hard_ok = False
            faults.append(
                DiagnosticFaultV1(
                    gate_id="meter_disallowed",
                    severity="error",
                    message=f"Time signature {eff_ts} not allowed for {genre_pack.id} (allowed: {genre_pack.rhythm.allowed_meters})",
                    metric_name="time_signature",
                    suggested_repair_tool="author_score_plan",
                    repair_params={"time_signature": list(genre_pack.rhythm.default_meter)},
                )
            )

    # 5. Pack scale mode fallback compatibility
    if genre_pack is not None and mode:
        checks_total += 1.0
        allowed_modes = {ss.score_plan_mode_fallback for ss in genre_pack.harmony.scale_systems}
        if mode in allowed_modes:
            checks_passed += 1.0
        else:
            checks_passed += 0.4
            faults.append(
                DiagnosticFaultV1(
                    gate_id="mode_outside_pack_scales",
                    severity="warning",
                    message=f"Mode '{mode}' is not among {genre_pack.id} scale fallbacks {sorted(allowed_modes)}",
                    metric_name="mode",
                    suggested_repair_tool="author_score_plan",
                    repair_params={"mode": genre_pack.default_score_plan_mode},
                )
            )

    # 6. Plan self-declared constraints.avoid_instruments / avoid_drums honored
    constraints = parsed.get("constraints")
    if isinstance(constraints, Mapping):
        avoid_inst = {str(x).strip().lower() for x in (constraints.get("avoid_instruments") or []) if str(x).strip()}
        avoid_drums = {str(x).strip().lower() for x in (constraints.get("avoid_drums") or []) if str(x).strip()}
        insts, drums, _pats, _roles = _extract_tracks_summary(parsed)
        leaked = (set(insts) & avoid_inst) | (set(drums) & avoid_drums)
        if avoid_inst or avoid_drums:
            checks_total += 1.0
            if not leaked:
                checks_passed += 1.0
            else:
                hard_ok = False
                faults.append(
                    DiagnosticFaultV1(
                        gate_id="plan_avoid_constraint_violated",
                        severity="error",
                        message=f"Plan tracks include self-excluded instruments/drums: {sorted(leaked)}",
                        metric_name="constraints",
                        suggested_repair_tool="author_score_plan",
                        repair_params={"remove_instruments": sorted(leaked)},
                    )
                )

    # 7. duration_bars vs sections bar sum consistency
    sections = parsed.get("sections") or []
    section_bars = sum(
        int(s.get("bars", 0) or 0)
        for s in sections
        if isinstance(s, Mapping)
    )
    duration_bars = parsed.get("duration_bars")
    if isinstance(duration_bars, int) and not isinstance(duration_bars, bool):
        checks_total += 1.0
        if section_bars == duration_bars:
            checks_passed += 1.0
        else:
            hard_ok = False
            faults.append(
                DiagnosticFaultV1(
                    gate_id="duration_bars_mismatch",
                    severity="error",
                    message=f"Section bar sum ({section_bars}) != duration_bars ({duration_bars})",
                    metric_name="duration_bars",
                    measured_value=float(section_bars),
                    expected_range=(float(duration_bars), float(duration_bars)),
                    suggested_repair_tool="author_score_plan",
                    repair_params={"duration_bars": section_bars},
                )
            )

    score = round(_clamp01(checks_passed / checks_total), 6) if checks_total > 0.0 else 1.0
    meta["bpm"] = bpm
    meta["section_bars"] = section_bars
    return score, hard_ok, faults, meta


def _evaluate_harmonic_structure(
    parsed: Mapping[str, Any],
    *,
    genre_pack: Optional[GenrePackV1] = None,
    has_midi_evidence: bool = False,
) -> Tuple[float, bool, List[DiagnosticFaultV1], Dict[str, Any]]:
    """Evaluate plan harmonic structure, tension curve std >= 0.08, and section form.

    Closes Loophole #2: degenerate 1-section / empty-chord / flat-tension plans fail
    ``non_degenerate`` (``G_hard = 0`` -> capped at ``<= 0.25``).
    """
    faults: List[DiagnosticFaultV1] = []
    non_degenerate = True

    sections = [s for s in (parsed.get("sections") or []) if isinstance(s, Mapping)]
    section_bars = [int(s.get("bars", 0) or 0) for s in sections]
    total_bars = sum(section_bars)
    duration_bars = parsed.get("duration_bars")
    bar_sum_valid = (
        total_bars >= 8
        and len(sections) >= 2
        and (
            not isinstance(duration_bars, int)
            or isinstance(duration_bars, bool)
            or total_bars == duration_bars
        )
    )

    # 1. Section structure score
    if len(sections) >= 2 and total_bars >= 8:
        sec_score = 1.0 if bar_sum_valid else 0.4
    else:
        sec_score = 0.0
        non_degenerate = False
        faults.append(
            DiagnosticFaultV1(
                gate_id="degenerate_section_form",
                severity="error",
                message=f"Degenerate form: {len(sections)} section(s), {total_bars} total bars (require >=2 sections and >=8 bars)",
                metric_name="sections",
                measured_value=float(total_bars),
                expected_range=(8.0, 256.0),
                suggested_repair_tool="author_score_plan",
                repair_params={"min_sections": 2, "min_bars": 8},
            )
        )

    # 2. Chord map density (>= 1 chord per 2 bars)
    raw_chords = [
        c for c in (parsed.get("chord_map") or [])
        if isinstance(c, Mapping) and str(c.get("chord") or "").strip()
    ]
    min_chord_changes = (
        genre_pack.verifiers.hard_invariants.min_chord_changes
        if genre_pack is not None
        else 2
    )
    required_chords = max(min_chord_changes, math.ceil(max(total_bars, 2) / 2.0)) if min_chord_changes > 0 else 0
    chord_count = len(raw_chords)
    distinct_chords = len({str(c.get("chord")).strip() for c in raw_chords})

    if required_chords == 0:
        chord_score = 1.0
    elif chord_count >= required_chords and distinct_chords >= min(2, min_chord_changes):
        chord_score = 1.0
    elif chord_count >= max(2, min_chord_changes):
        chord_score = round(_clamp01(chord_count / float(required_chords)), 6)
        if distinct_chords < 2 and min_chord_changes >= 2:
            chord_score = min(chord_score, 0.4)
            faults.append(
                DiagnosticFaultV1(
                    gate_id="static_chord_progression",
                    severity="warning",
                    message="Chord progression repeats only a single chord symbol",
                    metric_name="chord_density",
                    measured_value=float(distinct_chords),
                    expected_range=(2.0, 16.0),
                    suggested_repair_tool="author_score_plan",
                )
            )
    else:
        chord_score = round(_clamp01(chord_count / float(max(required_chords, 1))), 6)
        # On text-only plans (no MIDI yet), empty/insufficient chord_map is degenerate (Loophole #2)
        if not has_midi_evidence:
            non_degenerate = False
            faults.append(
                DiagnosticFaultV1(
                    gate_id="missing_or_sparse_chord_map",
                    severity="error",
                    message=f"Chord map has {chord_count} chord(s) over {total_bars} bars (require >=1 chord/2 bars, min {required_chords})",
                    metric_name="chord_density",
                    measured_value=float(chord_count),
                    expected_range=(float(required_chords), float(max(total_bars, required_chords))),
                    suggested_repair_tool="author_score_plan",
                    repair_params={"min_chords": required_chords},
                )
            )

    # 3. Tension curve std >= 0.08
    raw_tc = parsed.get("tension_curve")
    tc_vals = [
        float(v)
        for v in (raw_tc if isinstance(raw_tc, list) else [])
        if isinstance(v, (int, float)) and not isinstance(v, bool)
    ]
    min_std = max(
        MIN_TENSION_STD,
        float(genre_pack.verifiers.hard_invariants.min_tension_std) if genre_pack is not None else MIN_TENSION_STD,
    )
    tc_std = statistics.pstdev(tc_vals) if len(tc_vals) >= 2 else 0.0
    if len(tc_vals) >= 2 and tc_std >= min_std:
        tc_score = 1.0
    elif len(tc_vals) >= 2 and tc_std > 0.0:
        tc_score = round(_clamp01(tc_std / min_std), 6)
        if not has_midi_evidence and tc_std < 0.04:
            non_degenerate = False
        faults.append(
            DiagnosticFaultV1(
                gate_id="flat_tension_curve",
                severity="error" if (not has_midi_evidence and tc_std < 0.04) else "warning",
                message=f"tension_curve std={tc_std:.4f} is below target {min_std:.2f}",
                metric_name="tension_curve_std",
                measured_value=round(tc_std, 4),
                expected_range=(min_std, 0.50),
                suggested_repair_tool="author_score_plan",
                repair_params={"min_tension_std": min_std},
            )
        )
    else:
        tc_score = 0.0
        if not has_midi_evidence:
            non_degenerate = False
        faults.append(
            DiagnosticFaultV1(
                gate_id="missing_or_constant_tension_curve",
                severity="error" if not has_midi_evidence else "warning",
                message=f"tension_curve missing or constant (len={len(tc_vals)}, std={tc_std:.4f}; require std >= {min_std:.2f})",
                metric_name="tension_curve_std",
                measured_value=round(tc_std, 4),
                expected_range=(min_std, 0.50),
                suggested_repair_tool="author_score_plan",
            )
        )

    score = round(_clamp01((sec_score + chord_score + tc_score) / 3.0), 6)
    return (
        score,
        non_degenerate,
        faults,
        {
            "total_bars": total_bars,
            "section_count": len(sections),
            "chord_count": chord_count,
            "tension_curve_std": round(tc_std, 6),
        },
    )


def _evaluate_instrumentation_diversity(
    parsed: Mapping[str, Any],
    *,
    genre_pack: Optional[GenrePackV1] = None,
) -> Tuple[float, bool, List[DiagnosticFaultV1], Dict[str, Any]]:
    """Evaluate role & instrument diversity so 1-track degenerate plans fail."""
    faults: List[DiagnosticFaultV1] = []
    instruments, drums, patterns, roles = _extract_tracks_summary(parsed)
    unique_roles = set(roles)
    unique_instruments = set(instruments) | set(drums)

    solo_allowed = (
        genre_pack is not None
        and not genre_pack.roles.requires_drums
        and len(genre_pack.roles.mandatory_roles) <= 1
    )
    min_tracks = 1 if solo_allowed else 2
    total_tracks = len(parsed.get("tracks") or [])
    non_degenerate = total_tracks >= min_tracks and len(unique_instruments) >= min_tracks

    if not non_degenerate:
        faults.append(
            DiagnosticFaultV1(
                gate_id="degenerate_instrumentation",
                severity="error",
                message=f"Degenerate track count ({total_tracks} track(s), {len(unique_instruments)} unique instrument(s); require >= {min_tracks})",
                metric_name="instrumentation_diversity",
                measured_value=float(len(unique_instruments)),
                expected_range=(float(min_tracks), 12.0),
                suggested_repair_tool="author_score_plan",
            )
        )

    target_roles = max(3, len(genre_pack.roles.mandatory_roles)) if genre_pack is not None else 3
    if solo_allowed:
        target_roles = max(1, len(genre_pack.roles.mandatory_roles)) if genre_pack is not None else 1

    role_ratio = _clamp01(len(unique_roles) / float(max(target_roles, 1)))
    inst_ratio = _clamp01(len(unique_instruments) / float(max(target_roles, 1)))

    # Check pack mandatory_roles coverage
    mandatory_role_ratio = 1.0
    if genre_pack is not None and genre_pack.roles.mandatory_roles:
        req_roles = {r.lower() for r in genre_pack.roles.mandatory_roles}
        covered = len(unique_roles & req_roles)
        mandatory_role_ratio = covered / float(len(req_roles))
        missing_roles = sorted(req_roles - unique_roles)
        if missing_roles:
            faults.append(
                DiagnosticFaultV1(
                    gate_id="missing_mandatory_role",
                    severity="warning",
                    message=f"Missing mandatory role(s) {missing_roles} for {genre_pack.id}",
                    metric_name="mandatory_roles",
                    suggested_repair_tool="author_score_plan",
                    repair_params={"add_roles": missing_roles},
                )
            )

    score = round(_clamp01(0.40 * role_ratio + 0.35 * inst_ratio + 0.25 * mandatory_role_ratio), 6)
    return (
        score,
        non_degenerate,
        faults,
        {
            "unique_roles": len(unique_roles),
            "unique_instruments": len(unique_instruments),
            "pattern_hint_count": len(patterns),
        },
    )


def plan_fidelity_reward(
    plan: Union[str, Mapping[str, Any], ScorePlanV1],
    *,
    genre: Optional[str] = None,
    genre_pack: Optional[GenrePackV1] = None,
) -> float:
    """Compute bounded ``[0.0, 1.0]`` plan-level prompt & GenrePack fidelity reward."""
    parsed = _try_parse_json_dict(plan)
    if parsed is None:
        return 0.0
    pack = genre_pack or _resolve_pack_safe(genre or parsed.get("genre"))
    score, _ok, _faults, _meta = _evaluate_plan_fidelity(parsed, genre_pack=pack)
    return score


def harmonic_structure_reward(
    plan: Union[str, Mapping[str, Any], ScorePlanV1],
    *,
    genre: Optional[str] = None,
    genre_pack: Optional[GenrePackV1] = None,
) -> float:
    """Compute bounded ``[0.0, 1.0]`` harmonic structure & tension-arc reward."""
    parsed = _try_parse_json_dict(plan)
    if parsed is None:
        return 0.0
    pack = genre_pack or _resolve_pack_safe(genre or parsed.get("genre"))
    score, _ok, _faults, _meta = _evaluate_harmonic_structure(parsed, genre_pack=pack)
    return score


def instrumentation_diversity_reward(
    plan: Union[str, Mapping[str, Any], ScorePlanV1],
    *,
    genre: Optional[str] = None,
    genre_pack: Optional[GenrePackV1] = None,
) -> float:
    """Compute bounded ``[0.0, 1.0]`` role & instrument diversity reward."""
    parsed = _try_parse_json_dict(plan)
    if parsed is None:
        return 0.0
    pack = genre_pack or _resolve_pack_safe(genre or parsed.get("genre"))
    score, _ok, _faults, _meta = _evaluate_instrumentation_diversity(parsed, genre_pack=pack)
    return score


def _extract_pitch_list(notes: Sequence[Any]) -> List[int]:
    pitches: List[int] = []
    for item in notes:
        if isinstance(item, int) and not isinstance(item, bool):
            pitches.append(item)
        elif isinstance(item, (tuple, list)) and len(item) >= 3:
            pitches.append(int(item[2]))
        elif isinstance(item, Mapping) and "pitch" in item:
            pitches.append(int(item["pitch"]))
    return pitches


def instrument_range_reward(
    notes_or_tracks: Union[Sequence[Any], Mapping[str, Sequence[Any]]],
    *,
    instrument: str = "piano",
) -> float:
    """Compute playable-range & sweet-spot compliance reward in ``[0.0, 1.0]``."""
    if isinstance(notes_or_tracks, Mapping):
        track_scores: List[float] = []
        for inst_name, track_notes in notes_or_tracks.items():
            pitches = _extract_pitch_list(track_notes)
            if not pitches:
                continue
            track_scores.append(instrument_range_reward(pitches, instrument=str(inst_name)))
        if not track_scores:
            return 0.0
        return round(_clamp01(sum(track_scores) / float(len(track_scores))), 6)

    pitches = _extract_pitch_list(notes_or_tracks)
    if not pitches:
        return 0.0

    inst_range = get_range(instrument)
    in_playable = sum(1 for p in pitches if inst_range.low <= p <= inst_range.high)
    in_sweet = sum(1 for p in pitches if inst_range.sweet_low <= p <= inst_range.sweet_high)
    playable_ratio = in_playable / float(len(pitches))
    sweet_ratio = in_sweet / float(len(pitches))
    return round(_clamp01(0.75 * playable_ratio + 0.25 * sweet_ratio), 6)


def critics_reward(
    *,
    midi_path: Optional[Union[str, Path, Any]] = None,
    voicings: Optional[Sequence[Sequence[int]]] = None,
    bass_notes: Optional[Sequence[Dict[str, int]]] = None,
    kick_ticks: Optional[Sequence[int]] = None,
    tolerance_ticks: int = 60,
    tension_curve: Optional[Sequence[float]] = None,
    note_density_per_beat: Optional[Sequence[float]] = None,
    time_signature: Tuple[int, int] = (4, 4),
    genre: Optional[str] = None,
    genre_pack: Optional[GenrePackV1] = None,
) -> float:
    """Compute bounded ``[0.0, 1.0]`` reward from genre-parameterized VLC, BKAS, and ADC critics."""
    pack = genre_pack or _resolve_pack_safe(genre)
    eff_ts = time_signature
    if pack is not None and time_signature == (4, 4):
        eff_ts = pack.rhythm.default_meter

    if midi_path is not None:
        features = extract_critic_features_from_midi(
            midi_path,
            time_signature=eff_ts,
            tension_curve=list(tension_curve) if tension_curve is not None else None,
        )
        voicings = features.voicings if voicings is None else voicings
        bass_notes = features.bass_notes if bass_notes is None else bass_notes
        kick_ticks = features.kick_ticks if kick_ticks is None else kick_ticks
        tension_curve = features.tension_curve if tension_curve is None else tension_curve
        note_density_per_beat = (
            features.note_density_per_beat
            if note_density_per_beat is None
            else note_density_per_beat
        )

    bkas_mode = pack.roles.bass_kick_mode if pack is not None else "lock"
    require_drums = (
        bool(pack.roles.requires_drums and pack.verifiers.hard_invariants.require_drums)
        if pack is not None
        else True
    )
    vlc_band = pack.verifiers.soft_targets.get("VLC") if pack is not None else None
    bkas_band = pack.verifiers.soft_targets.get("BKAS") if pack is not None else None
    adc_band = pack.verifiers.soft_targets.get("ADC") if pack is not None else None

    report = run_all_critics(
        voicings=voicings,
        bass_notes=bass_notes,
        kick_ticks=kick_ticks,
        tolerance_ticks=tolerance_ticks,
        tension_curve=tension_curve,
        note_density_per_beat=note_density_per_beat,
        vlc_threshold=vlc_band.max if vlc_band is not None else 3.0,
        bkas_mode=bkas_mode,
        bkas_band=(bkas_band.min, bkas_band.ideal, bkas_band.max) if bkas_band is not None else None,
        require_drums=require_drums,
        adc_threshold=adc_band.min if adc_band is not None else 0.6,
    )

    metric_map = {m.name: m for m in report.metrics}

    vlc_m = metric_map["VLC"]
    if vlc_m.degenerate:
        vlc_score = 0.0
    elif vlc_band is not None:
        vlc_score = score_metric_band("VLC", vlc_m.value, vlc_band)
    else:
        vlc_score = _clamp01(vlc_m.score)

    bkas_m = metric_map["BKAS"]
    if bkas_m.degenerate:
        bkas_score = 0.0
    elif bkas_band is not None:
        bkas_score = score_metric_band("BKAS", bkas_m.value, bkas_band, bkas_mode=bkas_mode)
    else:
        bkas_score = _clamp01(bkas_m.score)

    adc_m = metric_map["ADC"]
    if adc_m.degenerate:
        adc_score = 0.0
    elif adc_band is not None:
        adc_score = score_metric_band("ADC", adc_m.value, adc_band)
    else:
        adc_score = _clamp01(adc_m.score)

    return round(_clamp01((vlc_score + bkas_score + adc_score) / 3.0), 6)


def midi_quality_reward(
    notes: Optional[Sequence[Tuple[int, int, int, int]]] = None,
    *,
    midi_path: Optional[Union[str, Path]] = None,
    genre: str = "pop",
    key: str = "C",
    scale: str = "major",
    tempo: float = 120.0,
    ticks_per_beat: int = 480,
    instrument: str = "piano",
    reference_notes: Optional[Sequence[Tuple[int, int, int, int]]] = None,
    tension_curve_data: Optional[Sequence[float]] = None,
    strict_mode: bool = False,
    genre_pack: Optional[GenrePackV1] = None,
    time_signature: Optional[Tuple[int, int]] = None,
) -> float:
    """Compute bounded ``[0.0, 1.0]`` overall MIDI quality reward via ``QualityValidator``."""
    resolved_notes: List[Tuple[int, int, int, int]]
    resolved_ref: Optional[List[Tuple[int, int, int, int]]] = (
        list(reference_notes) if reference_notes is not None else None
    )
    resolved_tpb = ticks_per_beat

    if notes is not None:
        resolved_notes = list(notes)
    elif midi_path is not None:
        resolved_tpb, melodic_notes, drum_notes = extract_note_tuples_from_midi(midi_path)
        resolved_notes = melodic_notes if melodic_notes else drum_notes
        if resolved_ref is None:
            resolved_ref = drum_notes
    else:
        return 0.0

    if not resolved_notes:
        return 0.0

    validator = QualityValidator(strict_mode=strict_mode)
    report = validator.validate(
        resolved_notes,
        genre=genre,
        key=key,
        scale=scale,
        tempo=int(round(tempo)),
        ticks_per_beat=resolved_tpb,
        instrument=instrument,
        reference_notes=resolved_ref,
        tension_curve_data=list(tension_curve_data) if tension_curve_data is not None else None,
        genre_pack=genre_pack,
        time_signature=time_signature,
    )
    return round(_clamp01(report.overall_score), 6)


# =============================================================================
# HARD-GATED COMPOSITE REWARD + DIAGNOSTICS
# =============================================================================


def composite_grpo_reward(
    completion: Union[str, Mapping[str, Any], ScorePlanV1],
    *,
    notes: Optional[Sequence[Tuple[int, int, int, int]]] = None,
    midi_path: Optional[Union[str, Path, Any]] = None,
    genre: Optional[str] = None,
    key: Optional[str] = None,
    scale: Optional[str] = None,
    tempo: Optional[float] = None,
    instrument: str = "piano",
    weights: Optional[Mapping[str, float]] = None,
    genre_pack: Optional[GenrePackV1] = None,
    archetype: Optional[GenreArchetypeV1] = None,
    batch_fingerprints: Optional[Sequence[Set[str]]] = None,
    alpha_rep: float = DEFAULT_ALPHA_REP,
    alpha_nov: float = DEFAULT_ALPHA_NOV,
    tau_genre: float = DEFAULT_TAU_GENRE,
    plan_id: Optional[str] = None,
) -> RewardBreakdown:
    """Compute hard-gated deterministic RLVR reward ``R_det(x, y)`` in ``[0.0, 1.0]``.

    Implements Blueprint §4.4:
    - ``G_hard(x, y) = schema_valid * non_degenerate * zero_error_forbidden * prompt_hard_constraints``
    - If ``G_hard == 0``: ``R_det = 0.25 * r_schema_partial(y)`` (capped at ``<= 0.25``)
    - If ``G_hard == 1``: ``R_det = 0.25 + 0.75 * clip(sum(w_k * r_k) - alpha_rep * P_rep - alpha_nov * P_dup)``
    - If genre is unregistered (no ``GenrePack v1``): capped at ``<= 0.50``.
    """
    parsed = _try_parse_json_dict(completion)
    raw_genre = genre if genre is not None else (parsed.get("genre") if parsed else None)
    effective_genre = str(raw_genre or "").strip()
    pack = genre_pack or _resolve_pack_safe(effective_genre)
    genre_pack_resolved = pack is not None
    effective_archetype = archetype or (
        resolve_plan_archetype(parsed, pack) if parsed is not None else None
    )

    effective_key = str(key or (parsed.get("key") if parsed else None) or "C")
    effective_scale = str(scale or (parsed.get("mode") if parsed else None) or "minor")
    raw_tempo = tempo if tempo is not None else (parsed.get("bpm") if parsed else 120.0)
    try:
        effective_tempo = (
            float(raw_tempo)
            if raw_tempo is not None and not isinstance(raw_tempo, bool)
            else 120.0
        )
    except (TypeError, ValueError):
        effective_tempo = 120.0

    raw_ts = parsed.get("time_signature") if isinstance(parsed, dict) else None
    if isinstance(raw_ts, (list, tuple)) and len(raw_ts) == 2:
        effective_ts = (int(raw_ts[0]), int(raw_ts[1]))
    elif pack is not None:
        effective_ts = pack.rhythm.default_meter
    else:
        effective_ts = (4, 4)

    tension_curve = parsed.get("tension_curve") if isinstance(parsed, dict) else None
    if not isinstance(tension_curve, list):
        tension_curve = None

    # 1. Schema gate
    r_schema = schema_reward(completion)
    schema_valid = r_schema == 1.0
    all_faults: List[DiagnosticFaultV1] = []
    if not schema_valid:
        all_faults.append(
            DiagnosticFaultV1(
                gate_id="schema_invalid",
                severity="error",
                message="Output failed strict ScorePlanV1 Pydantic schema validation",
                metric_name="schema",
                measured_value=r_schema,
                expected_range=(1.0, 1.0),
                suggested_repair_tool="author_score_plan",
            )
        )

    # 2. Genre rules gate (Loophole #1: unknown caps <= 0.50; missing mandatory -> ERROR)
    rules_engine = get_genre_rules()
    if parsed is not None:
        p_insts, p_drums, p_pats, p_roles = _extract_tracks_summary(parsed)
        raw_tracks_obj = parsed.get("tracks")
        plan_tracks_list = (
            [t for t in raw_tracks_obj if isinstance(t, Mapping)]
            if isinstance(raw_tracks_obj, list)
            else None
        )
        rules_res = rules_engine.validate_elements(
            effective_genre,
            instruments=p_insts,
            drum_elements=p_drums,
            patterns_used=p_pats or None,
            genre_pack=pack,
            roles_present=p_roles,
            tracks=plan_tracks_list,
            archetype=effective_archetype,
        )
        r_genre = rules_res.compute_score()
        genre_pack_resolved = genre_pack_resolved or rules_res.genre_pack_resolved
        zero_error_forbidden = rules_res.valid
        all_faults.extend(rules_res.diagnostic_faults)
    else:
        r_genre = 0.0
        zero_error_forbidden = False

    has_midi_evidence = notes is not None or midi_path is not None

    # 3. Plan-level verifiers (Loophole #2: fidelity, harmonic structure, instrumentation diversity)
    if parsed is not None:
        r_fidelity, prompt_hard_ok, fid_faults, fid_meta = _evaluate_plan_fidelity(
            parsed, genre_pack=pack
        )
        r_harmonic, harmonic_non_degen, harm_faults, harm_meta = _evaluate_harmonic_structure(
            parsed, genre_pack=pack, has_midi_evidence=has_midi_evidence
        )
        r_diversity, div_non_degen, div_faults, div_meta = _evaluate_instrumentation_diversity(
            parsed, genre_pack=pack
        )
        all_faults.extend(fid_faults)
        all_faults.extend(harm_faults)
        all_faults.extend(div_faults)
        plan_non_degenerate = harmonic_non_degen and div_non_degen
    else:
        r_fidelity = 0.0
        r_harmonic = 0.0
        r_diversity = 0.0
        prompt_hard_ok = False
        plan_non_degenerate = False
        fid_meta, harm_meta, div_meta = {}, {}, {}

    # 4. MIDI / MIR verification & critics (Loophole #3 + Blueprint §4.3 metrics)
    midi_non_degenerate = True
    raw_metrics: Dict[str, float] = {
        "schema": r_schema,
        "genre_rules": r_genre,
        "plan_fidelity": r_fidelity,
        "harmonic_structure": r_harmonic,
        "instrumentation_diversity": r_diversity,
    }
    metric_scores: Dict[str, float] = dict(raw_metrics)
    p_rep = 0.0
    p_sec_contrast = 0.0
    p_breath = 0.0
    breath_shortfalls: List[float] = []
    breath_flagged_keys: Set[str] = set()
    sec_contrast_val: Optional[float] = None
    fingerprint: Set[str] = extract_plan_fingerprint(parsed) if parsed is not None else set()

    # 3b. Opt-in plan-level breathing-space guards (ONLY when declared in pack.verifiers.soft_targets)
    if parsed is not None and pack is not None and pack.verifiers.soft_targets:
        soft_targets = pack.verifiers.soft_targets
        tracks_seq = [t for t in (parsed.get("tracks") or []) if isinstance(t, Mapping)]
        if "LEAD_TRACKS" in soft_targets and tracks_seq:
            lead_count = sum(
                1 for t in tracks_seq if normalize_track_role(str(t.get("role") or "")) == "lead"
            )
            if lead_count > 0:
                band = soft_targets["LEAD_TRACKS"]
                val = float(lead_count)
                sc_val = round(score_metric_band("LEAD_TRACKS", val, band), 6)
                raw_metrics["LEAD_TRACKS"] = val
                metric_scores["LEAD_TRACKS"] = sc_val
                if val < band.min or val > band.max:
                    breath_flagged_keys.add("LEAD_TRACKS")
                    breath_shortfalls.append(1.0 - sc_val)
                    all_faults.append(
                        DiagnosticFaultV1(
                            gate_id="breathing_lead_tracks_out_of_band",
                            severity="warning",
                            message=(
                                f"LEAD_TRACKS={int(lead_count)} outside target range "
                                f"[{band.min:.0f}, {band.max:.0f}] for {pack.id}"
                            ),
                            track_role="lead",
                            metric_name="LEAD_TRACKS",
                            measured_value=val,
                            expected_range=(band.min, band.max),
                            suggested_repair_tool="regenerate_section",
                        )
                    )

        if "INTRO_LAYERS" in soft_targets and tracks_seq:
            has_explicit_activation = any(bool(t.get("activation")) for t in tracks_seq)
            plan_secs = [s for s in (parsed.get("sections") or []) if isinstance(s, Mapping)]
            if (
                has_explicit_activation
                and plan_secs
                and str(plan_secs[0].get("type") or "").strip().lower() == "intro"
            ):
                intro_layers = sum(
                    1 for t in tracks_seq if track_active_in_section(t, plan_secs[0])
                )
                band = soft_targets["INTRO_LAYERS"]
                val = float(intro_layers)
                sc_val = round(score_metric_band("INTRO_LAYERS", val, band), 6)
                raw_metrics["INTRO_LAYERS"] = val
                metric_scores["INTRO_LAYERS"] = sc_val
                if val < band.min or val > band.max:
                    breath_flagged_keys.add("INTRO_LAYERS")
                    breath_shortfalls.append(1.0 - sc_val)
                    all_faults.append(
                        DiagnosticFaultV1(
                            gate_id="breathing_intro_layers_out_of_band",
                            severity="warning",
                            message=(
                                f"INTRO_LAYERS={int(intro_layers)} outside target range "
                                f"[{band.min:.0f}, {band.max:.0f}] for {pack.id}"
                            ),
                            metric_name="INTRO_LAYERS",
                            measured_value=val,
                            expected_range=(band.min, band.max),
                            suggested_repair_tool="regenerate_section",
                        )
                    )

    if has_midi_evidence:
        _scale_name, scale_intervals = resolve_scale_intervals(effective_scale, genre_pack=pack)
        if midi_path is not None:
            tpb, melodic_notes, drum_notes = extract_note_tuples_from_midi(midi_path)
            eval_notes = melodic_notes if melodic_notes else drum_notes
            breakdown_bars: List[int] = []
            plan_section_ranges: List[Tuple[str, int, int]] = []
            if parsed is not None:
                bar_cursor = 0
                for sec in parsed.get("sections") or []:
                    if not isinstance(sec, Mapping):
                        continue
                    sec_bars = max(0, int(sec.get("bars", 0) or 0))
                    sec_type = str(sec.get("type") or "").strip().lower()
                    if sec_bars > 0:
                        plan_section_ranges.append((sec_type or "section", bar_cursor + 1, bar_cursor + sec_bars))
                    if sec_type == "breakdown":
                        breakdown_bars.extend(range(bar_cursor, bar_cursor + sec_bars))
                    bar_cursor += sec_bars
            mir = extract_mir_features_from_midi(
                midi_path,
                root=effective_key,
                scale_intervals=scale_intervals,
                time_signature=effective_ts,
                tension_curve=tension_curve,
                exclude_bars=breakdown_bars or None,
                tau_genre=tau_genre,
                section_bar_ranges=plan_section_ranges or None,
            )
            r_range = instrument_range_reward(eval_notes, instrument=instrument)
            r_critics = critics_reward(
                midi_path=midi_path,
                tension_curve=tension_curve,
                time_signature=effective_ts,
                genre=effective_genre or None,
                genre_pack=pack,
            )
            r_quality = midi_quality_reward(
                eval_notes,
                genre=effective_genre or "pop",
                key=effective_key,
                scale=effective_scale,
                tempo=effective_tempo,
                ticks_per_beat=tpb,
                instrument=instrument,
                reference_notes=drum_notes,
                tension_curve_data=tension_curve,
                genre_pack=pack,
                time_signature=effective_ts,
            )

            # Check MIDI hard invariants & non-degeneracy
            require_drums = (
                bool(pack.roles.requires_drums and pack.verifiers.hard_invariants.require_drums)
                if pack is not None
                else True
            )
            max_eb = (
                pack.verifiers.hard_invariants.max_empty_bar_ratio
                if pack is not None
                else 0.08
            )
            min_sc = (
                pack.verifiers.hard_invariants.min_scale_consistency
                if pack is not None
                else 0.70
            )
            min_chords = (
                pack.verifiers.hard_invariants.min_chord_changes
                if pack is not None
                else 2
            )

            if not eval_notes:
                midi_non_degenerate = False
                all_faults.append(
                    DiagnosticFaultV1(
                        gate_id="empty_midi",
                        severity="error",
                        message="MIDI artifact contains zero notes",
                        metric_name="EB",
                        measured_value=1.0,
                        expected_range=(0.0, max_eb),
                        suggested_repair_tool="regenerate_section",
                    )
                )
            if require_drums and len(mir.critic_features.kick_ticks) == 0:
                midi_non_degenerate = False
                all_faults.append(
                    DiagnosticFaultV1(
                        gate_id="empty_kick_ticks",
                        severity="error",
                        message=f"No kick drum hits found on drum-requiring genre '{effective_genre or 'default'}'",
                        track_role="drums",
                        metric_name="BKAS",
                        measured_value=0.0,
                        expected_range=(0.20, 1.0),
                        suggested_repair_tool="regenerate_section",
                        repair_params={"track_role": "drums"},
                    )
                )
            if min_chords >= 2 and len(mir.critic_features.voicings) < 2:
                midi_non_degenerate = False
                all_faults.append(
                    DiagnosticFaultV1(
                        gate_id="degenerate_voicings",
                        severity="error",
                        message=f"Fewer than 2 multi-voice chord voicings found in MIDI ({len(mir.critic_features.voicings)})",
                        track_role="keys",
                        metric_name="VLC",
                        measured_value=0.0,
                        expected_range=(0.4, 3.5),
                        suggested_repair_tool="regenerate_section",
                        repair_params={"track_role": "keys"},
                    )
                )
            if mir.empty_bar_ratio > max_eb:
                midi_non_degenerate = False
                all_faults.append(
                    DiagnosticFaultV1(
                        gate_id="excessive_empty_bars",
                        severity="error",
                        message=f"Empty-bar ratio {mir.empty_bar_ratio:.2%} exceeds max {max_eb:.2%}",
                        metric_name="EB",
                        measured_value=mir.empty_bar_ratio,
                        expected_range=(0.0, max_eb),
                        suggested_repair_tool="regenerate_section",
                    )
                )
            if melodic_notes and mir.scale_consistency < min_sc:
                prompt_hard_ok = False
                all_faults.append(
                    DiagnosticFaultV1(
                        gate_id="scale_consistency_below_floor",
                        severity="error",
                        message=f"Scale consistency SC={mir.scale_consistency:.3f} below floor {min_sc:.2f}",
                        metric_name="SC",
                        measured_value=mir.scale_consistency,
                        expected_range=(min_sc, 1.0),
                        suggested_repair_tool="regenerate_section",
                    )
                )

            raw_metrics.update(
                {
                    "SC": mir.scale_consistency,
                    "PCE": mir.pce_4bar,
                    "PCE_1bar": mir.pce_1bar,
                    "GPS": mir.groove_pattern_similarity,
                    "SYNC": mir.syncopation_index,
                    "EB": mir.empty_bar_ratio,
                    "POLY": mir.polyphony_chords if mir.polyphony_chords > 0 else mir.polyphony_overall,
                    "POLY_lead": mir.polyphony_lead,
                }
            )
            covered_sections = [
                rng_item for rng_item in plan_section_ranges if rng_item[1] <= mir.total_bars
            ]
            if len(covered_sections) >= 2:
                sec_contrast_val = (
                    mir.section_contrast
                    if mir.section_contrast is not None
                    else compute_section_contrast(
                        midi_path, covered_sections, time_signature=effective_ts
                    )
                )
                raw_metrics["SEC_CONTRAST"] = sec_contrast_val
                metric_scores["SEC_CONTRAST"] = sec_contrast_val
                if sec_contrast_val < 0.25:
                    p_sec_contrast = round(0.25 - sec_contrast_val, 6)
                    all_faults.append(
                        DiagnosticFaultV1(
                            gate_id="low_section_contrast",
                            severity="warning",
                            message=(
                                f"Section contrast SEC_CONTRAST={sec_contrast_val:.3f} is low "
                                "(sections sound overly repetitive; add distinct harmonic, melodic, and texture contrast)"
                            ),
                            metric_name="SEC_CONTRAST",
                            measured_value=sec_contrast_val,
                            expected_range=(0.25, 1.0),
                            suggested_repair_tool="regenerate_section",
                        )
                    )
            if pack is not None:
                for mid_key in ("SC", "PCE", "GPS", "SYNC", "EB", "POLY"):
                    band = pack.verifiers.soft_targets.get(mid_key)
                    if band is not None and mid_key in raw_metrics:
                        metric_scores[mid_key] = round(
                            score_metric_band(mid_key, raw_metrics[mid_key], band), 6
                        )

                # Opt-in MIDI-level breathing-space & musicality guards (ONLY when declared in soft_targets)
                _breath_role_map: Dict[str, Optional[str]] = {
                    "LEAD_TRACKS": "lead",
                    "LEAD_REST": "lead",
                    "LEAD_OVERLAP": "lead",
                    "LEAD_SYLLABLE": "lead",
                    "LEAD_TRITONE_RATE": "lead",
                    "LEAD_HARSH_HIGH_RATE": "lead",
                    "BASS_LEAP": "bass",
                    "INTRO_BAR1_LAYERS": None,
                }
                for b_key in (
                    "LEAD_TRACKS",
                    "LEAD_REST",
                    "LEAD_OVERLAP",
                    "INTRO_BAR1_LAYERS",
                    "BASS_LEAP",
                    "LEAD_SYLLABLE",
                    "LEAD_TRITONE_RATE",
                    "LEAD_HARSH_HIGH_RATE",
                ):
                    band = pack.verifiers.soft_targets.get(b_key)
                    if band is None or b_key not in mir.breathing_metrics:
                        continue
                    b_val = float(mir.breathing_metrics[b_key])
                    b_score = round(score_metric_band(b_key, b_val, band), 6)
                    raw_metrics[b_key] = b_val
                    metric_scores[b_key] = b_score
                    if (b_val < band.min or b_val > band.max) and b_key not in breath_flagged_keys:
                        breath_flagged_keys.add(b_key)
                        breath_shortfalls.append(1.0 - b_score)
                        all_faults.append(
                            DiagnosticFaultV1(
                                gate_id=f"breathing_{b_key.lower()}_out_of_band",
                                severity="warning",
                                message=(
                                    f"{b_key}={b_val:.3f} outside target band "
                                    f"[{band.min:.2f}, {band.max:.2f}] for {pack.id}"
                                ),
                                track_role=_breath_role_map.get(b_key),
                                metric_name=b_key,
                                measured_value=round(b_val, 4),
                                expected_range=(band.min, band.max),
                                suggested_repair_tool="regenerate_section",
                            )
                        )

            p_rep = mir.repetition_penalty
            fingerprint = fingerprint | mir.fingerprint
        else:
            assert notes is not None
            melodic_notes = list(notes)
            if not melodic_notes:
                midi_non_degenerate = False
            r_range = instrument_range_reward(melodic_notes, instrument=instrument)
            r_critics = 0.5
            r_quality = midi_quality_reward(
                melodic_notes,
                genre=effective_genre or "pop",
                key=effective_key,
                scale=effective_scale,
                tempo=effective_tempo,
                instrument=instrument,
                tension_curve_data=tension_curve,
                genre_pack=pack,
                time_signature=effective_ts,
            )
            if parsed is not None:
                p_rep = compute_repetition_penalty(
                    compute_plan_4bar_repeat_rate(parsed), tau_genre=tau_genre
                )
    else:
        r_range = 1.0
        r_critics = 1.0
        r_quality = 1.0
        if parsed is not None:
            p_rep = compute_repetition_penalty(
                compute_plan_4bar_repeat_rate(parsed), tau_genre=tau_genre
            )

    metric_scores["instrument_range"] = r_range
    metric_scores["critics"] = r_critics
    metric_scores["midi_quality"] = r_quality

    # 5. Batch novelty penalty P_dup
    p_dup = (
        compute_batch_novelty_penalty(fingerprint, batch_fingerprints)
        if batch_fingerprints
        else 0.0
    )

    # 6. Multiplicative Hard Gate G_hard(x, y)
    non_degenerate = plan_non_degenerate and midi_non_degenerate
    hard_gates = {
        "schema_valid": schema_valid,
        "non_degenerate": non_degenerate,
        "zero_error_forbidden": zero_error_forbidden,
        "prompt_hard_constraints": prompt_hard_ok,
    }
    hard_gate_passed = all(hard_gates.values())

    # 7. Active weights & 2-tier reward equation (Blueprint §4.4)
    base_weights = dict(DEFAULT_REWARD_WEIGHTS)
    if weights:
        for k, v in weights.items():
            if k in base_weights and v >= 0.0:
                base_weights[k] = float(v)

    active_keys = (
        (
            "schema",
            "genre_rules",
            "plan_fidelity",
            "harmonic_structure",
            "instrumentation_diversity",
            "instrument_range",
            "critics",
            "midi_quality",
        )
        if has_midi_evidence
        else (
            "schema",
            "genre_rules",
            "plan_fidelity",
            "harmonic_structure",
            "instrumentation_diversity",
        )
    )
    scores = {
        "schema": r_schema,
        "genre_rules": r_genre,
        "plan_fidelity": r_fidelity,
        "harmonic_structure": r_harmonic,
        "instrumentation_diversity": r_diversity,
        "instrument_range": r_range,
        "critics": r_critics,
        "midi_quality": r_quality,
    }
    denom = sum(base_weights[k] for k in active_keys)

    if breath_shortfalls:
        p_breath = round(sum(breath_shortfalls) / float(len(breath_shortfalls)), 6)

    if not hard_gate_passed:
        total = HARD_GATE_FAIL_CAP * r_schema
    elif denom <= 0.0:
        total = 0.0
    else:
        weighted_avg = sum(base_weights[k] * scores[k] for k in active_keys) / denom
        sec_contrast_bonus = 0.04 * sec_contrast_val if sec_contrast_val is not None else 0.0
        penalized = _clamp01(
            weighted_avg
            - float(alpha_rep) * p_rep
            - float(alpha_nov) * p_dup
            - 0.35 * p_sec_contrast
            - 0.20 * p_breath
            + sec_contrast_bonus
        )
        total = HARD_GATE_FAIL_CAP + (1.0 - HARD_GATE_FAIL_CAP) * penalized

    # Loophole #1: Unregistered / unknown genres can NEVER exceed 0.50
    if not genre_pack_resolved:
        total = min(total, UNKNOWN_GENRE_SCORE_CAP)

    total = round(_clamp01(total), 6)

    repair_hints = list(
        dict.fromkeys(
            f"{f.gate_id}: {f.message}"
            for f in all_faults
            if f.severity in ("error", "warning")
        )
    )
    penalties_dict: Dict[str, float] = {"P_rep": p_rep, "P_dup": p_dup}
    if sec_contrast_val is not None:
        penalties_dict["P_sec_contrast"] = p_sec_contrast
    if p_breath > 0.0:
        penalties_dict["P_breath"] = p_breath
    verifier_diag = VerifierDiagnosticV1(
        genre_id=(pack.id if pack is not None else (normalize_genre_key(effective_genre) or "unknown")),
        genre_pack_resolved=genre_pack_resolved,
        hard_gate_passed=hard_gate_passed,
        composite_reward=total,
        hard_gates=hard_gates,
        metric_scores=metric_scores,
        raw_metrics=raw_metrics,
        penalties=penalties_dict,
        faults=all_faults,
        repair_hints=repair_hints,
        plan_id=plan_id,
    )

    return RewardBreakdown(
        total_reward=total,
        schema_reward=r_schema,
        genre_rules_reward=r_genre,
        instrument_range_reward=r_range,
        critics_reward=r_critics,
        midi_quality_reward=r_quality,
        weights={k: base_weights[k] for k in active_keys},
        diagnostics={
            "has_midi_evidence": has_midi_evidence,
            "genre": pack.id if pack is not None else (effective_genre or "unknown"),
            "genre_pack_resolved": genre_pack_resolved,
            "archetype_id": effective_archetype.id if effective_archetype is not None else None,
            "key": effective_key,
            "scale": effective_scale,
            "tempo": effective_tempo,
            "time_signature": list(effective_ts),
            "hard_gate_passed": hard_gate_passed,
            "hard_gates": hard_gates,
            "plan_meta": {**fid_meta, **harm_meta, **div_meta},
        },
        plan_fidelity_reward=r_fidelity,
        harmonic_structure_reward=r_harmonic,
        instrumentation_diversity_reward=r_diversity,
        hard_gate_passed=hard_gate_passed,
        hard_gates=hard_gates,
        repetition_penalty=p_rep,
        novelty_penalty=p_dup,
        verifier_diagnostic=verifier_diag,
    )


def evaluate_with_diagnostics(
    completion: Union[str, Mapping[str, Any], ScorePlanV1],
    *,
    notes: Optional[Sequence[Tuple[int, int, int, int]]] = None,
    midi_path: Optional[Union[str, Path, Any]] = None,
    genre: Optional[str] = None,
    key: Optional[str] = None,
    scale: Optional[str] = None,
    tempo: Optional[float] = None,
    instrument: str = "piano",
    weights: Optional[Mapping[str, float]] = None,
    genre_pack: Optional[GenrePackV1] = None,
    archetype: Optional[GenreArchetypeV1] = None,
    batch_fingerprints: Optional[Sequence[Set[str]]] = None,
    alpha_rep: float = DEFAULT_ALPHA_REP,
    alpha_nov: float = DEFAULT_ALPHA_NOV,
    tau_genre: float = DEFAULT_TAU_GENRE,
    plan_id: Optional[str] = None,
) -> Tuple[float, List[VerifierDiagnosticV1]]:
    """Evaluate a ScorePlan (and optional MIDI) returning ``(score, [VerifierDiagnosticV1])``."""
    breakdown = composite_grpo_reward(
        completion,
        notes=notes,
        midi_path=midi_path,
        genre=genre,
        key=key,
        scale=scale,
        tempo=tempo,
        instrument=instrument,
        weights=weights,
        genre_pack=genre_pack,
        archetype=archetype,
        batch_fingerprints=batch_fingerprints,
        alpha_rep=alpha_rep,
        alpha_nov=alpha_nov,
        tau_genre=tau_genre,
        plan_id=plan_id,
    )
    diag = breakdown.verifier_diagnostic
    assert diag is not None
    return breakdown.total_reward, [diag]


def grpo_batch_reward_func(
    completions: Sequence[Any],
    *,
    genres: Optional[Sequence[Optional[str]]] = None,
    weights: Optional[Mapping[str, float]] = None,
    alpha_rep: float = DEFAULT_ALPHA_REP,
    alpha_nov: float = DEFAULT_ALPHA_NOV,
    **_kwargs: Any,
) -> List[float]:
    """Batch reward callable compatible with TRL / Unsloth ``GRPOTrainer``.

    Applies batch-level novelty penalty ``P_dup`` (Jaccard > 0.85) across
    completions in the same rollout group.
    """
    candidates: List[Union[str, Mapping[str, Any], ScorePlanV1]] = []
    fingerprints: List[Set[str]] = []
    for completion in completions:
        raw_candidate: Any = completion
        if isinstance(raw_candidate, list) and raw_candidate and isinstance(raw_candidate[-1], Mapping):
            raw_candidate = raw_candidate[-1].get("content", "")
        candidate: Union[str, Mapping[str, Any], ScorePlanV1] = (
            raw_candidate
            if isinstance(raw_candidate, (str, Mapping, ScorePlanV1))
            else ""
        )
        candidates.append(candidate)
        parsed = _try_parse_json_dict(candidate)
        fingerprints.append(extract_plan_fingerprint(parsed) if parsed is not None else set())

    rewards: List[float] = []
    for idx, candidate in enumerate(candidates):
        genre_hint = genres[idx] if (genres is not None and idx < len(genres)) else None
        # Compare against earlier peers in the batch so identical duplicates incur P_dup
        peer_fps = [fp for j, fp in enumerate(fingerprints) if j < idx and fp]
        breakdown = composite_grpo_reward(
            candidate,
            genre=genre_hint,
            weights=weights,
            batch_fingerprints=peer_fps or None,
            alpha_rep=alpha_rep,
            alpha_nov=alpha_nov,
        )
        rewards.append(breakdown.total_reward)
    return rewards
