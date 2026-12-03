"""Slice 5A Pillar A: Fast-Loop Monotonic Verify-Repair Engine.

Transforms symbolic ScorePlanV1 planning and in-DAW repair from a blind 1-shot
pipeline into a deterministic, strictly monotonic verify-repair loop backed by
``apollo_colab_kit.verifiers.rewards.evaluate_with_diagnostics()`` and
``VerifierDiagnosticV1`` (``apollo_diag_v1``).

Locked ``/grill-me`` policies:
- **Apollo Local**: Best-of-N (default ``N=2``) candidate plans + max ``1``
  surgical repair pass.
- **Frontier ACP / BYOK**: Single-shot (``N=1``) + auto-run max ``1`` repair
  **ONLY** on hard-gate failure (``G_hard == 0``) **AND** only when the daily
  USD/token budget allows. Otherwise skip auto-repair and return the
  ``VerifierDiagnosticV1`` with ``ask_one_click_recommended=True`` for the UI
  Ask / 1-Click diagnostic card.
- **Monotonic Accept Rule**: Accept repaired candidate ``y'`` **IFF**:
  1. ``G_hard(y') >= G_hard(y)``
  2. ``R_det(y') > R_det(y)``
  3. Zero previously passing hard gates in ``hard_gates`` regress.
- **Pre-DAW ScorePlanV1 Surgical Patcher**: Deterministic repair for BPM,
  meter, key/mode fallback, mandatory/forbidden instruments, chord density,
  tension curve, and section bar sums without mutating the frozen
  ``score_plan.v1`` contract.
- **In-DAW Repair Dispatcher**: Routes MIDI/audio bar-or-track faults to
  ``multimodal_gen/server/section_regenerator.py`` OR builds validated
  allowlisted ``DawToolExecutor`` micro-batches (``<= 16`` non-destructive
  actions).
- **Optional ``unkernel`` Wasm Custom Pack Verifier Hook**: Invokes an
  injected offline (``net=0``) ``sandbox_exec`` runner ONLY when
  ``pack.verifiers.wasm_custom_verifier`` is configured AND a runner callback
  is explicitly injected.
"""

from __future__ import annotations

import copy
import json
import math
import statistics
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Callable, Dict, List, Literal, Mapping, Optional, Sequence, Set, Tuple, Union

from apollo_colab_kit.schemas.genre_pack import GenrePackV1
from apollo_colab_kit.schemas.rsi_records import DiagnosticFaultV1, VerifierDiagnosticV1
from apollo_colab_kit.schemas.score_plan import ScorePlanV1
from apollo_colab_kit.verifiers.rewards import evaluate_with_diagnostics

from ..genre_pack_adapter import (
    detect_genre_from_prompt,
    parse_roman_numeral_symbol,
    resolve_pack,
)
from .contracts import AgencyMode, AgentActionCard
from .daw_tools import (
    MAX_DAW_ACTIONS_PER_TURN,
    build_daw_action_card,
    validate_daw_actions,
)
from .settings import AgentSettingsStore


ProviderKindLiteral = Literal["local", "frontier"]

_VALID_SCALE_MODES = frozenset(
    {"major", "minor", "dorian", "phrygian", "lydian", "mixolydian", "locrian"}
)
_VALID_TRACK_ROLES = frozenset({"drums", "bass", "keys", "lead", "strings", "fx", "pad"})
_VALID_SECTION_TYPES = frozenset(
    {"intro", "verse", "pre_chorus", "chorus", "drop", "bridge", "breakdown", "outro"}
)

_SHARP_NAMES = ("C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B")
_FLAT_NAMES = ("C", "Db", "D", "Eb", "E", "F", "Gb", "G", "Ab", "A", "Bb", "B")
_FLAT_PREFERRED_KEYS = frozenset({"F", "Bb", "Eb", "Ab", "Db", "Gb", "D", "G", "C"})
_KEY_TO_PC: Dict[str, int] = {
    "C": 0,
    "B#": 0,
    "C#": 1,
    "Db": 1,
    "D": 2,
    "D#": 3,
    "Eb": 3,
    "E": 4,
    "Fb": 4,
    "F": 5,
    "E#": 5,
    "F#": 6,
    "Gb": 6,
    "G": 7,
    "G#": 8,
    "Ab": 8,
    "A": 9,
    "A#": 10,
    "Bb": 10,
    "B": 11,
    "Cb": 11,
}

# Synced with apollo_colab_kit.verifiers.genre_rules._MANDATORY_EQUIVALENTS
_MANDATORY_EQUIVALENTS: Dict[str, Tuple[str, ...]] = {
    "kick": ("kick", "bass_drum", "drums", "drum_kit", "acoustic_drums", "kit", "trap_kit", "rock_kit"),
    "snare": ("snare", "rim", "clap", "drums", "drum_kit", "acoustic_drums", "kit", "trap_kit", "rock_kit"),
    "hihat": ("hihat", "hi_hat", "hihat_open", "ride", "drums", "drum_kit", "acoustic_drums", "kit"),
    "shaker": ("shaker", "perc", "percussion", "amapiano_shaker"),
    "kebero": ("kebero", "kebero_6_8", "kebero_groove", "kebero_drums"),
    "808": ("808", "808_clean", "sub_808", "808_bass", "808_sub"),
    "log_drum": ("log_drum", "logdrum", "amapiano_log_drum", "log_drum_weave"),
    "bass": (
        "bass",
        "synth_bass",
        "electric_bass",
        "upright_bass",
        "contrabass",
        "moog_bass",
        "funk_bass",
        "sub_bass",
        "begena",
    ),
    "synth_bass": ("synth_bass", "bass", "moog_bass", "funk_bass", "sub_bass", "clean_sine_bass"),
    "whine_lead": ("whine_lead", "synth_lead", "talkbox", "portamento_whine_lead", "gfunk_lead", "lead"),
    "rhodes": ("rhodes", "electric_piano", "epiano", "wurlitzer"),
    "piano": ("piano", "rhodes", "electric_piano", "keys", "grand_piano", "upright_piano"),
    "organ": ("organ", "farfisa", "hammond", "rhodes", "keys"),
    "guitar": ("guitar", "electric_guitar", "acoustic_guitar", "distorted_guitar", "clean_guitar", "rhythm_guitar"),
    "sax": ("sax", "saxophone", "tenor_sax", "alto_sax", "horn", "brass"),
    "strings": ("strings", "violin", "cello", "viola", "string_ensemble"),
    "pad": ("pad", "synth_pad", "warm_pad", "ambient_pad", "choir"),
    "krar": ("krar",),
    "masenqo": ("masenqo", "masinko"),
    "washint": ("washint", "flute"),
}

_INSTRUMENT_TO_ROLE: Dict[str, str] = {
    "kick": "drums",
    "snare": "drums",
    "hihat": "drums",
    "shaker": "drums",
    "kebero": "drums",
    "drums": "drums",
    "drum_kit": "drums",
    "acoustic_drums": "drums",
    "808": "bass",
    "808_clean": "bass",
    "bass": "bass",
    "synth_bass": "bass",
    "electric_bass": "bass",
    "upright_bass": "bass",
    "contrabass": "bass",
    "log_drum": "bass",
    "rhodes": "keys",
    "piano": "keys",
    "electric_piano": "keys",
    "organ": "keys",
    "guitar": "keys",
    "electric_guitar": "keys",
    "acoustic_guitar": "keys",
    "whine_lead": "lead",
    "synth_lead": "lead",
    "talkbox": "lead",
    "sax": "lead",
    "krar": "lead",
    "washint": "lead",
    "masenqo": "lead",
    "strings": "strings",
    "pad": "pad",
    "warm_pad": "pad",
}

_ROLE_DEFAULT_INSTRUMENT: Dict[str, str] = {
    "drums": "drums",
    "bass": "bass",
    "keys": "rhodes",
    "lead": "synth_lead",
    "strings": "strings",
    "pad": "pad",
    "fx": "riser",
}

_ROLE_DEFAULT_OCTAVE: Dict[str, Optional[int]] = {
    "drums": None,
    "bass": 2,
    "keys": 3,
    "lead": 4,
    "strings": 4,
    "pad": 4,
    "fx": None,
}

_SECTION_DEFAULT_TENSION: Dict[str, float] = {
    "intro": 0.25,
    "verse": 0.50,
    "pre_chorus": 0.68,
    "chorus": 0.86,
    "drop": 0.90,
    "bridge": 0.58,
    "breakdown": 0.30,
    "outro": 0.22,
}


# =============================================================================
# CONFIGURATION & DATA CLASSES
# =============================================================================


@dataclass(frozen=True)
class RsiFastLoopConfig:
    """Fast-Loop Verify-Repair settings matching Slice 5A locked ``/grill-me`` defaults."""

    local_best_of_n: int = 2
    local_max_repairs: int = 1
    frontier_max_repairs: int = 1
    frontier_hard_gate_only: bool = True
    daily_usd_cap: float = 2.0
    daily_token_cap: int = 250_000
    estimated_repair_usd: float = 0.02
    estimated_repair_tokens: int = 2500
    wasm_timeout_s: int = 15

    def __post_init__(self) -> None:
        object.__setattr__(self, "local_best_of_n", max(1, min(3, int(self.local_best_of_n))))
        object.__setattr__(self, "local_max_repairs", max(0, min(2, int(self.local_max_repairs))))
        object.__setattr__(self, "frontier_max_repairs", max(0, min(1, int(self.frontier_max_repairs))))
        object.__setattr__(self, "frontier_hard_gate_only", bool(self.frontier_hard_gate_only))
        object.__setattr__(self, "daily_usd_cap", max(0.0, float(self.daily_usd_cap)))
        object.__setattr__(self, "daily_token_cap", max(0, int(self.daily_token_cap)))
        object.__setattr__(self, "estimated_repair_usd", max(0.0, float(self.estimated_repair_usd)))
        object.__setattr__(self, "estimated_repair_tokens", max(0, int(self.estimated_repair_tokens)))
        object.__setattr__(self, "wasm_timeout_s", max(1, min(30, int(self.wasm_timeout_s))))

    @classmethod
    def from_settings(cls, settings_or_store: Any) -> "RsiFastLoopConfig":
        """Duck-typed loader from ``AgentSettings``, ``AgentSettingsStore``, or dict."""
        if settings_or_store is None:
            return cls()
        obj: Any = settings_or_store
        get_fn = getattr(obj, "get", None)
        if callable(get_fn) and not isinstance(obj, Mapping):
            try:
                obj = get_fn()
            except Exception:
                return cls()

        # Support either flat attributes on AgentSettings or nested `rsi` / `rsi_config` object/dict
        sources: List[Any] = [obj]
        for nested_attr in ("rsi", "rsi_config", "rsi_settings"):
            nested = obj.get(nested_attr) if isinstance(obj, Mapping) else getattr(obj, nested_attr, None)
            if nested is not None:
                sources.insert(0, nested)

        def _pick(names: Sequence[str], default: Any) -> Any:
            for src in sources:
                for name in names:
                    if isinstance(src, Mapping):
                        if name in src and src[name] is not None:
                            return src[name]
                    else:
                        val = getattr(src, name, None)
                        if val is not None:
                            return val
            return default

        return cls(
            local_best_of_n=int(_pick(("rsi_fast_local_best_of_n", "local_best_of_n"), 2)),
            local_max_repairs=int(_pick(("rsi_fast_local_max_repairs", "local_max_repairs"), 1)),
            frontier_max_repairs=int(_pick(("rsi_fast_frontier_max_repairs", "frontier_max_repairs"), 1)),
            frontier_hard_gate_only=bool(
                _pick(("rsi_fast_frontier_hard_gate_only", "frontier_hard_gate_only"), True)
            ),
            daily_usd_cap=float(_pick(("rsi_daily_usd_cap", "daily_usd_cap"), 2.0)),
            daily_token_cap=int(_pick(("rsi_daily_token_cap", "daily_token_cap"), 250_000)),
        )


@dataclass(frozen=True)
class MonotonicDecision:
    """Result of applying the strict Monotonic Accept Rule between ``y`` and ``y'``."""

    accepted: bool
    reason: str
    reward_delta: float
    hard_gate_before: bool
    hard_gate_after: bool
    regressed_gates: List[str] = field(default_factory=list)


@dataclass
class WasmVerifierResult:
    """Result of invoking an optional offline ``unkernel`` Wasm custom pack verifier."""

    invoked: bool
    passed: bool
    status: str  # "passed" | "failed" | "skipped_not_configured" | "skipped_no_runner" | "error"
    script_ref: Optional[str] = None
    score: Optional[float] = None
    faults: List[DiagnosticFaultV1] = field(default_factory=list)
    raw_output: Optional[Dict[str, Any]] = None
    error_message: Optional[str] = None


@dataclass
class FastLoopResult:
    """End-to-end outcome of Fast-Loop candidate selection and monotonic repair."""

    score_plan: Dict[str, Any]
    diagnostic: VerifierDiagnosticV1
    initial_diagnostic: VerifierDiagnosticV1
    provider_kind: ProviderKindLiteral
    candidates_evaluated: int = 1
    selected_candidate_index: int = 0
    repairs_attempted: int = 0
    repairs_accepted: int = 0
    repair_status: str = "no_repair_needed"
    repair_notes: List[str] = field(default_factory=list)
    ask_one_click_recommended: bool = False
    budget_reason: Optional[str] = None
    wasm_verifier: Optional[WasmVerifierResult] = None

    def to_compact_dict(self) -> Dict[str, Any]:
        """Serialize compact metadata suitable for worker/planner diagnostics."""
        out: Dict[str, Any] = {
            "provider_kind": self.provider_kind,
            "candidates_evaluated": self.candidates_evaluated,
            "selected_candidate_index": self.selected_candidate_index,
            "repairs_attempted": self.repairs_attempted,
            "repairs_accepted": self.repairs_accepted,
            "repair_status": self.repair_status,
            "repair_notes": list(self.repair_notes[:8]),
            "ask_one_click_recommended": self.ask_one_click_recommended,
            "initial_reward": round(float(self.initial_diagnostic.composite_reward), 6),
            "final_reward": round(float(self.diagnostic.composite_reward), 6),
            "hard_gate_passed": bool(self.diagnostic.hard_gate_passed),
            "fault_count": len(self.diagnostic.faults),
        }
        if self.budget_reason:
            out["budget_reason"] = self.budget_reason
        if self.wasm_verifier is not None:
            out["wasm_verifier"] = {
                "invoked": self.wasm_verifier.invoked,
                "passed": self.wasm_verifier.passed,
                "status": self.wasm_verifier.status,
                "script_ref": self.wasm_verifier.script_ref,
            }
        return out


@dataclass
class SectionRegenerationPlan:
    """Structured bar/track regeneration request for ``section_regenerator.py``."""

    start_bar: int  # 0-based inclusive (matches section_regenerator.regenerate_section)
    end_bar: int  # 0-based exclusive
    target_tracks: List[str]
    reason: str
    fault_gate_ids: List[str] = field(default_factory=list)


@dataclass
class InDawRepairDispatch:
    """Combined in-DAW repair dispatch plan & optional execution result."""

    mode: Literal["none", "section_regenerator", "daw_tools", "hybrid"]
    regeneration_plan: Optional[SectionRegenerationPlan] = None
    daw_actions: List[Dict[str, Any]] = field(default_factory=list)
    action_card: Optional[AgentActionCard] = None
    executed: bool = False
    accepted: Optional[bool] = None
    regenerated_midi_path: Optional[str] = None
    regenerated_audio_path: Optional[str] = None
    post_diagnostic: Optional[VerifierDiagnosticV1] = None
    notes: List[str] = field(default_factory=list)


# =============================================================================
# 1. MONOTONIC ACCEPT RULE
# =============================================================================


def should_accept_repair(
    before: VerifierDiagnosticV1,
    after: VerifierDiagnosticV1,
    *,
    min_reward_epsilon: float = 1e-9,
) -> MonotonicDecision:
    """Enforce the strict Slice 5A Monotonic Accept Rule.

    Accept repaired candidate ``y'`` IFF:
    1. ``G_hard(y') >= G_hard(y)``
    2. ``R_det(y') > R_det(y)``
    3. Zero previously passing hard gates in ``before.hard_gates`` regress.
    """
    g_before = bool(before.hard_gate_passed)
    g_after = bool(after.hard_gate_passed)
    delta = round(float(after.composite_reward) - float(before.composite_reward), 9)

    regressed: List[str] = []
    for gate_name, passed_before in before.hard_gates.items():
        if passed_before and not bool(after.hard_gates.get(gate_name, False)):
            regressed.append(gate_name)

    if int(g_after) < int(g_before):
        return MonotonicDecision(
            accepted=False,
            reason="hard_gate_regressed",
            reward_delta=delta,
            hard_gate_before=g_before,
            hard_gate_after=g_after,
            regressed_gates=regressed,
        )

    if regressed:
        return MonotonicDecision(
            accepted=False,
            reason=f"individual_hard_gate_regressed: {', '.join(regressed)}",
            reward_delta=delta,
            hard_gate_before=g_before,
            hard_gate_after=g_after,
            regressed_gates=regressed,
        )

    if delta <= float(min_reward_epsilon):
        return MonotonicDecision(
            accepted=False,
            reason="reward_did_not_strictly_improve",
            reward_delta=delta,
            hard_gate_before=g_before,
            hard_gate_after=g_after,
            regressed_gates=[],
        )

    return MonotonicDecision(
        accepted=True,
        reason="monotonic_improvement",
        reward_delta=delta,
        hard_gate_before=g_before,
        hard_gate_after=g_after,
        regressed_gates=[],
    )


# =============================================================================
# 2. OPTIONAL OFFLINE UNKERNEL WASM CUSTOM PACK VERIFIER HOOK
# =============================================================================

SandboxRunnerFn = Callable[[Dict[str, Any]], Dict[str, Any]]


def run_wasm_custom_verifier(
    genre_pack: Optional[GenrePackV1],
    plan_dict: Mapping[str, Any],
    *,
    midi_path: Optional[Union[str, Path]] = None,
    sandbox_runner: Optional[SandboxRunnerFn] = None,
    timeout_s: int = 15,
) -> WasmVerifierResult:
    """Run ``pack.verifiers.wasm_custom_verifier`` via offline ``sandbox_exec`` (``net=0``).

    Strictly skips unless BOTH ``genre_pack.verifiers.wasm_custom_verifier`` is
    configured AND a ``sandbox_runner`` callback is explicitly injected.
    Validates the ``sandbox_exec`` action through ``daw_tools.validate_daw_actions``
    so the offline ``network="offline"`` (``net=0``) security invariant is always
    enforced.
    """
    if genre_pack is None:
        return WasmVerifierResult(
            invoked=False,
            passed=True,
            status="skipped_not_configured",
        )
    script_ref = (genre_pack.verifiers.wasm_custom_verifier or "").strip()
    if not script_ref:
        return WasmVerifierResult(
            invoked=False,
            passed=True,
            status="skipped_not_configured",
        )
    if sandbox_runner is None:
        return WasmVerifierResult(
            invoked=False,
            passed=True,
            status="skipped_no_runner",
            script_ref=script_ref,
        )

    # Build a validated offline sandbox_exec action (enforcing net=0 & script/timeout bounds)
    context_payload = {
        "genre_id": genre_pack.id,
        "bpm": plan_dict.get("bpm"),
        "key": plan_dict.get("key"),
        "mode": plan_dict.get("mode"),
        "time_signature": plan_dict.get("time_signature"),
        "midi_path": str(midi_path) if midi_path else None,
    }
    raw_action = [
        {
            "tool_name": "sandbox_exec",
            "params": {
                "title": f"GenrePack Wasm Verifier: {genre_pack.id}",
                "script": script_ref,
                "timeout_s": max(1, min(30, int(timeout_s))),
                "network": "offline",
            },
        }
    ]
    valid_actions, _activities = validate_daw_actions(raw_action, agency_mode=AgencyMode.AUTO)
    if not valid_actions:
        return WasmVerifierResult(
            invoked=False,
            passed=False,
            status="error",
            script_ref=script_ref,
            error_message="sandbox_exec_validation_rejected",
        )

    exec_payload: Dict[str, Any] = {
        **valid_actions[0]["params"],
        "network": "offline",  # Hard security invariant: net=0
        "net": 0,
        "verifier_script": script_ref,
        "context": context_payload,
    }

    try:
        raw_out = sandbox_runner(exec_payload)
    except Exception as exc:
        return WasmVerifierResult(
            invoked=True,
            passed=False,
            status="error",
            script_ref=script_ref,
            error_message=f"{type(exc).__name__}: {exc}",
            faults=[
                DiagnosticFaultV1(
                    gate_id="wasm_custom_verifier_error",
                    severity="warning",
                    message=f"Wasm custom verifier '{script_ref}' raised {type(exc).__name__}: {exc}",
                    metric_name="wasm_custom_verifier",
                )
            ],
        )

    if not isinstance(raw_out, Mapping):
        raw_out = {"passed": bool(raw_out)}

    passed = bool(raw_out.get("passed", True))
    score_raw = raw_out.get("score")
    score_val: Optional[float] = None
    if isinstance(score_raw, (int, float)) and not isinstance(score_raw, bool) and math.isfinite(float(score_raw)):
        score_val = max(0.0, min(1.0, float(score_raw)))

    parsed_faults: List[DiagnosticFaultV1] = []
    raw_faults = raw_out.get("faults")
    fault_items: Sequence[Any] = (
        raw_faults
        if isinstance(raw_faults, Sequence) and not isinstance(raw_faults, (str, bytes))
        else ()
    )
    for item in fault_items:
        if isinstance(item, DiagnosticFaultV1):
            parsed_faults.append(item)
        elif isinstance(item, Mapping):
            try:
                parsed_faults.append(DiagnosticFaultV1.model_validate(dict(item)))
            except Exception:
                msg = str(item.get("message") or f"Wasm verifier fault in {genre_pack.id}")
                parsed_faults.append(
                    DiagnosticFaultV1(
                        gate_id=str(item.get("gate_id") or "wasm_custom_verifier_fault"),
                        severity="error" if not passed else "warning",
                        message=msg,
                        metric_name="wasm_custom_verifier",
                    )
                )

    if not passed and not parsed_faults:
        parsed_faults.append(
            DiagnosticFaultV1(
                gate_id="wasm_custom_verifier_failed",
                severity="error",
                message=str(raw_out.get("message") or f"Wasm custom verifier '{script_ref}' failed"),
                metric_name="wasm_custom_verifier",
                measured_value=score_val,
                suggested_repair_tool="regenerate_section",
            )
        )

    return WasmVerifierResult(
        invoked=True,
        passed=passed,
        status="passed" if passed else "failed",
        script_ref=script_ref,
        score=score_val,
        faults=parsed_faults,
        raw_output=dict(raw_out),
    )


def _merge_wasm_result_into_diagnostic(
    diag: VerifierDiagnosticV1,
    wasm_res: Optional[WasmVerifierResult],
) -> VerifierDiagnosticV1:
    """Return a validated ``VerifierDiagnosticV1`` enriched with optional Wasm results."""
    if wasm_res is None or not wasm_res.invoked:
        return diag

    hard_gates = dict(diag.hard_gates)
    hard_gates["wasm_custom_verifier"] = bool(wasm_res.passed)
    hard_gate_passed = bool(diag.hard_gate_passed) and bool(wasm_res.passed)

    metric_scores = dict(diag.metric_scores)
    if wasm_res.score is not None:
        metric_scores["wasm_custom_verifier"] = round(float(wasm_res.score), 6)

    faults = list(diag.faults) + list(wasm_res.faults)
    repair_hints = list(diag.repair_hints)
    for f in wasm_res.faults:
        hint = f"{f.gate_id}: {f.message}"
        if hint not in repair_hints:
            repair_hints.append(hint)

    composite = float(diag.composite_reward)
    if not hard_gate_passed:
        composite = min(composite, 0.25)
    elif wasm_res.score is not None:
        # Gentle bounded blend so passing Wasm score refines ranking without dominating Tier A
        composite = round(max(0.0, min(1.0, 0.90 * composite + 0.10 * float(wasm_res.score))), 6)

    return VerifierDiagnosticV1(
        genre_id=diag.genre_id,
        genre_pack_resolved=diag.genre_pack_resolved,
        hard_gate_passed=hard_gate_passed,
        composite_reward=composite,
        hard_gates=hard_gates,
        metric_scores=metric_scores,
        raw_metrics=dict(diag.raw_metrics),
        penalties=dict(diag.penalties),
        faults=faults,
        repair_hints=repair_hints,
        plan_id=diag.plan_id,
        verifier_version=diag.verifier_version,
    )


# =============================================================================
# 3. PRE-DAW SCOREPLANV1 SURGICAL PATCHER
# =============================================================================


def _normalize_role(raw_role: str) -> str:
    r = (raw_role or "").strip().lower()
    if r in _VALID_TRACK_ROLES:
        return r
    if r in ("chords", "piano", "organ", "rhodes", "guitar"):
        return "keys"
    if r in ("melody", "solo", "brass", "horn", "sax"):
        return "lead"
    if r in ("perc", "percussion", "kit", "drum"):
        return "drums"
    if r in ("sub", "808"):
        return "bass"
    return "keys"


def _instrument_satisfies_mandatory(inst: str, mandatory: str) -> bool:
    i_low = inst.strip().lower()
    m_low = mandatory.strip().lower()
    if not i_low or not m_low:
        return False
    if i_low == m_low or m_low in i_low:
        return True
    equivalents = _MANDATORY_EQUIVALENTS.get(m_low, (m_low,))
    return any(eq == i_low or eq in i_low for eq in equivalents)


def _roman_to_chord_symbol(roman: str, key: str, mode: str) -> str:
    parsed = parse_roman_numeral_symbol(roman)
    tonic = _KEY_TO_PC.get(key, _KEY_TO_PC.get(key[:1].upper(), 0))
    use_flats = key in _FLAT_PREFERRED_KEYS or "b" in key or mode in ("minor", "dorian", "phrygian")
    names = _FLAT_NAMES if use_flats else _SHARP_NAMES

    if parsed is None:
        return f"{names[tonic]}m7" if mode != "major" else f"{names[tonic]}maj7"

    semi, quality, _fn = parsed
    root_name = names[(tonic + semi) % 12]
    return f"{root_name}{quality}"


def _build_genre_chord_map(
    total_bars: int,
    key: str,
    mode: str,
    pack: Optional[GenrePackV1],
) -> List[Dict[str, Any]]:
    """Build a valid chord_map with >= ceil(total_bars / 2) entries and >= 2 distinct chords."""
    total_bars = max(8, int(total_bars))
    roman_cycle: List[str] = []
    if pack is not None and pack.harmony.grammar.section_cycles:
        for sec_key in ("verse", "chorus", "main", "intro"):
            cycles = pack.harmony.grammar.section_cycles.get(sec_key)
            if cycles and cycles[0]:
                roman_cycle = [str(tok) for tok in cycles[0] if str(tok).strip()]
                break
        if not roman_cycle:
            for cycles in pack.harmony.grammar.section_cycles.values():
                if cycles and cycles[0]:
                    roman_cycle = [str(tok) for tok in cycles[0] if str(tok).strip()]
                    break

    if not roman_cycle:
        if mode == "major":
            roman_cycle = ["Imaj7", "vi7", "ii7", "V7"]
        elif mode == "dorian":
            roman_cycle = ["i7", "IV7", "i7", "bVII7"]
        elif mode == "phrygian":
            roman_cycle = ["i", "bII", "bVII", "i"]
        else:
            roman_cycle = ["i7", "bVImaj7", "bVII7", "v7"]

    symbols = [_roman_to_chord_symbol(tok, key, mode) for tok in roman_cycle]
    # Guarantee at least 2 distinct chords
    if len(set(symbols)) < 2:
        alt = _roman_to_chord_symbol("IV7" if mode == "major" else "bVImaj7", key, mode)
        symbols.append(alt)

    # Emit 1 chord every 2 bars (bars 1, 3, 5, ...) so density >= 1 chord / 2 bars
    chord_map: List[Dict[str, Any]] = []
    step = 2
    idx = 0
    for bar in range(1, total_bars + 1, step):
        chord_map.append({"bar": bar, "chord": symbols[idx % len(symbols)]})
        idx += 1

    # Ensure at least ceil(total_bars / 2) entries
    required = max(2, math.ceil(total_bars / 2.0))
    if len(chord_map) < required:
        chord_map.append({"bar": total_bars, "chord": symbols[idx % len(symbols)]})
    return chord_map


def _build_dynamic_tension_curve(
    sections: Sequence[Mapping[str, Any]],
    *,
    min_std: float = 0.08,
) -> List[float]:
    """Generate a bar-aligned tension curve in ``[0.0, 1.0]`` with ``pstdev >= min_std``."""
    curve: List[float] = []
    for sec in sections:
        bars = max(1, int(sec.get("bars", 4) or 4))
        sec_type = str(sec.get("type") or "verse").strip().lower()
        base = sec.get("tension")
        if not isinstance(base, (int, float)) or isinstance(base, bool):
            base = sec.get("energy")
        if not isinstance(base, (int, float)) or isinstance(base, bool):
            base = _SECTION_DEFAULT_TENSION.get(sec_type, 0.55)
        base_f = max(0.10, min(0.92, float(base)))
        for i in range(bars):
            frac = (i / float(max(1, bars - 1))) if bars > 1 else 0.5
            # Gentle intra-section rise so bars breathe naturally
            delta = (frac - 0.5) * 0.14
            curve.append(round(max(0.05, min(0.98, base_f + delta)), 3))

    if len(curve) < 4:
        curve = [0.28, 0.52, 0.78, 0.62]

    target_std = max(0.10, float(min_std) + 0.02)
    if statistics.pstdev(curve) < target_std:
        n = len(curve)
        # Shape an authentic low -> build -> peak -> release arc
        shaped: List[float] = []
        for idx in range(n):
            pos = idx / float(max(1, n - 1))
            if pos < 0.25:
                val = 0.28 + 0.8 * pos
            elif pos < 0.75:
                val = 0.48 + 0.84 * (pos - 0.25)
            else:
                val = 0.90 - 1.4 * (pos - 0.75)
            shaped.append(round(max(0.08, min(0.95, val)), 3))
        curve = shaped
    return curve


def _ensure_valid_sections(
    sections: Sequence[Mapping[str, Any]],
    pack: Optional[GenrePackV1],
) -> List[Dict[str, Any]]:
    """Ensure >= 2 sections and >= 8 total bars while preserving valid sections."""
    cleaned: List[Dict[str, Any]] = []
    for idx, s in enumerate(sections):
        if not isinstance(s, Mapping):
            continue
        sec_type = str(s.get("type") or "verse").strip().lower()
        if sec_type not in _VALID_SECTION_TYPES:
            sec_type = "verse"
        bars = max(1, int(s.get("bars", 4) or 4))
        entry: Dict[str, Any] = {
            "name": str(s.get("name") or sec_type.title() or f"Section {idx + 1}"),
            "type": sec_type,
            "bars": bars,
        }
        if isinstance(s.get("energy"), (int, float)) and not isinstance(s.get("energy"), bool):
            entry["energy"] = max(0.0, min(1.0, float(s["energy"])))
        if isinstance(s.get("tension"), (int, float)) and not isinstance(s.get("tension"), bool):
            entry["tension"] = max(0.0, min(1.0, float(s["tension"])))
        cleaned.append(entry)

    total = sum(s["bars"] for s in cleaned)
    if len(cleaned) >= 2 and total >= 8:
        return cleaned

    if pack is not None and pack.form.sections:
        built: List[Dict[str, Any]] = []
        for tmpl in pack.form.sections:
            built.append(
                {
                    "name": tmpl.name,
                    "type": tmpl.type,
                    "bars": max(2, int(tmpl.bars)),
                    "energy": round(sum(tmpl.energy_range) / 2.0, 2),
                    "tension": round(sum(tmpl.tension_range) / 2.0, 2),
                }
            )
        if len(built) >= 2 and sum(s["bars"] for s in built) >= 8:
            return built

    phrase = int(pack.form.phrase_unit_bars) if pack is not None else 4
    if not cleaned:
        return [
            {"name": "Intro", "type": "intro", "bars": phrase, "energy": 0.40, "tension": 0.30},
            {"name": "Verse", "type": "verse", "bars": phrase * 2, "energy": 0.68, "tension": 0.58},
            {"name": "Chorus", "type": "chorus", "bars": phrase * 2, "energy": 0.88, "tension": 0.85},
        ]

    if len(cleaned) == 1:
        first_bars = max(phrase, cleaned[0]["bars"])
        cleaned[0]["bars"] = first_bars
        cleaned[0].setdefault("energy", 0.55)
        cleaned[0].setdefault("tension", 0.42)
        cleaned.append(
            {
                "name": "Chorus",
                "type": "chorus",
                "bars": max(phrase, 8 - first_bars),
                "energy": 0.86,
                "tension": 0.82,
            }
        )
    else:
        while sum(s["bars"] for s in cleaned) < 8:
            cleaned[-1]["bars"] += phrase
    return cleaned


def repair_score_plan_from_diagnostic(
    plan: Union[Mapping[str, Any], ScorePlanV1],
    diagnostic: VerifierDiagnosticV1,
    *,
    genre_pack: Optional[GenrePackV1] = None,
    locked_overrides: Optional[Mapping[str, Any]] = None,
) -> Tuple[Dict[str, Any], List[str]]:
    """Deterministically patch a ``ScorePlanV1`` dict based on ``VerifierDiagnosticV1`` faults.

    Never mutates the frozen ``score_plan.v1`` contract — always validates the
    repaired dict via ``ScorePlanV1.model_validate()`` before returning.
    Explicit ``locked_overrides`` (e.g. user UI BPM/key/mode) are preserved.
    """
    patched: Dict[str, Any] = copy.deepcopy(
        plan.to_schema_dict() if isinstance(plan, ScorePlanV1) else dict(plan)
    )
    overrides = dict(locked_overrides or {})
    notes: List[str] = []

    # Ensure core required fields exist even if repairing a slightly malformed dict
    patched["schema_version"] = "score_plan_v1"
    if not str(patched.get("prompt") or "").strip():
        patched["prompt"] = f"{diagnostic.genre_id or 'music'} track"

    # Resolve GenrePackV1
    pack = genre_pack
    if pack is None:
        raw_g = str(patched.get("genre") or "").strip()
        if raw_g:
            pack = resolve_pack(raw_g)
    if pack is None and diagnostic.genre_id and diagnostic.genre_id != "unknown":
        pack = resolve_pack(diagnostic.genre_id)
    if pack is None:
        detected = detect_genre_from_prompt(str(patched.get("prompt") or ""))
        if detected:
            pack = resolve_pack(detected)
            if pack is not None and not overrides.get("genre"):
                patched["genre"] = pack.id
                notes.append(f"set_genre:{pack.id}")

    faults_by_gate: Dict[str, List[DiagnosticFaultV1]] = {}
    for f in diagnostic.faults:
        faults_by_gate.setdefault(f.gate_id, []).append(f)

    # 1. BPM repair (respect explicit user UI override if locked)
    if not overrides.get("bpm"):
        if "prompt_bpm_mismatch" in faults_by_gate:
            target = faults_by_gate["prompt_bpm_mismatch"][0].repair_params.get("target_bpm")
            if isinstance(target, (int, float)) and not isinstance(target, bool):
                patched["bpm"] = max(30.0, min(220.0, float(target)))
                notes.append(f"repair_prompt_bpm:{patched['bpm']:.0f}")
        elif (
            "bpm_out_of_pack_range" in faults_by_gate or "bpm_soft_drift" in faults_by_gate
        ) and pack is not None:
            lo, hi = pack.rhythm.bpm_range
            cur_bpm = float(patched.get("bpm") or pack.rhythm.default_bpm)
            if cur_bpm < lo or cur_bpm > hi:
                patched["bpm"] = float(pack.rhythm.default_bpm)
                notes.append(f"repair_pack_bpm:{patched['bpm']:.0f}")
    cur_bpm_val = patched.get("bpm")
    if not isinstance(cur_bpm_val, (int, float)) or isinstance(cur_bpm_val, bool) or not (30.0 <= float(cur_bpm_val) <= 220.0):
        patched["bpm"] = float(pack.rhythm.default_bpm) if pack is not None else 110.0
        notes.append(f"clamp_bpm:{patched['bpm']:.0f}")

    # 2. Key & mode fallback repair
    if "prompt_key_mode_mismatch" in faults_by_gate:
        rp = faults_by_gate["prompt_key_mode_mismatch"][0].repair_params
        if not overrides.get("key") and rp.get("key"):
            patched["key"] = str(rp["key"])
            notes.append(f"repair_key:{patched['key']}")
        if not overrides.get("mode") and rp.get("mode") in _VALID_SCALE_MODES:
            patched["mode"] = str(rp["mode"])
            notes.append(f"repair_mode:{patched['mode']}")

    if not overrides.get("mode") and pack is not None:
        allowed_modes = {ss.score_plan_mode_fallback for ss in pack.harmony.scale_systems}
        cur_mode = str(patched.get("mode") or "").strip().lower()
        if cur_mode not in _VALID_SCALE_MODES or (
            "mode_outside_pack_scales" in faults_by_gate and cur_mode not in allowed_modes
        ):
            patched["mode"] = str(pack.default_score_plan_mode)
            notes.append(f"repair_mode_fallback:{patched['mode']}")

    cur_key = str(patched.get("key") or "").strip()
    if cur_key not in _KEY_TO_PC:
        fallback_key = (
            pack.harmony.preferred_keys[0]
            if (pack is not None and pack.harmony.preferred_keys)
            else "C"
        )
        patched["key"] = fallback_key
        notes.append(f"repair_key:{fallback_key}")

    cur_mode_final = str(patched.get("mode") or "").strip().lower()
    if cur_mode_final not in _VALID_SCALE_MODES:
        patched["mode"] = str(pack.default_score_plan_mode) if pack is not None else "minor"
        notes.append(f"repair_mode:{patched['mode']}")

    # 3. Time signature repair
    if pack is not None and (
        "meter_disallowed" in faults_by_gate or "meter_unspecified_non_4_4" in faults_by_gate
    ):
        patched["time_signature"] = list(pack.rhythm.default_meter)
        notes.append(f"repair_meter:{pack.rhythm.default_meter[0]}/{pack.rhythm.default_meter[1]}")

    # 4. Sections & duration_bars sum repair
    raw_sections_val = patched.get("sections")
    raw_sections: List[Mapping[str, Any]] = (
        [s for s in raw_sections_val if isinstance(s, Mapping)]
        if isinstance(raw_sections_val, list)
        else []
    )
    repaired_sections = _ensure_valid_sections(raw_sections, pack)
    if repaired_sections != raw_sections:
        patched["sections"] = repaired_sections
        notes.append(f"repair_sections:{len(repaired_sections)}")
    total_bars = sum(int(s["bars"]) for s in patched["sections"])
    if patched.get("duration_bars") != total_bars:
        patched["duration_bars"] = total_bars
        notes.append(f"repair_duration_bars:{total_bars}")

    # 5. Tracks: strip/replace forbidden instruments, patterns & self-avoided constraints
    raw_tracks = [
        dict(t) for t in (patched.get("tracks") or []) if isinstance(t, Mapping)
    ]
    forbidden_tokens: Set[str] = set()
    forbidden_patterns: Set[str] = set()
    replacements: Dict[str, str] = {}
    remove_only_tokens: Set[str] = set()

    if pack is not None:
        forbidden_tokens.update(e.strip().lower() for e in pack.roles.forbidden_instruments if e.strip())
        forbidden_tokens.update(e.strip().lower() for e in pack.roles.forbidden_drums if e.strip())
        for sig in pack.roles.forbidden_signatures:
            for el in sig.elements:
                el_low = el.strip().lower()
                if not el_low:
                    continue
                forbidden_tokens.add(el_low)
                if sig.replacement:
                    replacements[el_low] = sig.replacement.strip().lower()
                elif sig.repair_action == "remove":
                    remove_only_tokens.add(el_low)
            for pat in sig.patterns:
                pat_low = pat.strip().lower()
                if pat_low:
                    forbidden_patterns.add(pat_low)
                    if sig.replacement:
                        replacements[pat_low] = sig.replacement.strip().lower()

    constraints = patched.get("constraints")
    if isinstance(constraints, Mapping):
        for k in ("avoid_instruments", "avoid_drums"):
            for item in constraints.get(k) or []:
                tok = str(item).strip().lower()
                if tok:
                    forbidden_tokens.add(tok)

    for f in diagnostic.faults:
        for rem in f.repair_params.get("remove_instruments") or []:
            tok = str(rem).strip().lower()
            if tok:
                forbidden_tokens.add(tok)

    cleaned_tracks: List[Dict[str, Any]] = []
    for tr in raw_tracks:
        role = _normalize_role(str(tr.get("role") or "keys"))
        inst = str(tr.get("instrument") or "").strip()
        inst_low = inst.lower()
        hint = str(tr.get("pattern_hint") or "").strip()
        hint_low = hint.lower()

        if inst_low in forbidden_tokens or any(ft in inst_low for ft in forbidden_tokens if len(ft) >= 3):
            matched_ft = next(
                (ft for ft in forbidden_tokens if ft == inst_low or (len(ft) >= 3 and ft in inst_low)),
                inst_low,
            )
            repl = replacements.get(matched_ft)
            if not repl and pack is not None and role in pack.roles.role_specs:
                cand = pack.roles.role_specs[role].default_instrument
                if cand.lower() not in forbidden_tokens:
                    repl = cand
            if not repl and matched_ft not in remove_only_tokens:
                cand_def = _ROLE_DEFAULT_INSTRUMENT.get(role, "piano")
                if cand_def.lower() not in forbidden_tokens:
                    repl = cand_def
            if repl:
                tr["instrument"] = repl
                notes.append(f"replace_forbidden:{inst_low}->{repl}")
            else:
                notes.append(f"remove_forbidden:{inst_low}")
                continue

        if hint_low and (
            hint_low in forbidden_patterns
            or hint_low in forbidden_tokens
            or any(fp in hint_low for fp in forbidden_patterns if len(fp) >= 3)
        ):
            repl_pat = replacements.get(hint_low)
            if not repl_pat and pack is not None and role in pack.roles.role_specs:
                hints = [
                    h for h in pack.roles.role_specs[role].pattern_hints
                    if h.lower() not in forbidden_patterns and h.lower() not in forbidden_tokens
                ]
                repl_pat = hints[0] if hints else None
            if repl_pat:
                tr["pattern_hint"] = repl_pat
                notes.append(f"replace_pattern_hint:{hint_low}->{repl_pat}")
            else:
                tr.pop("pattern_hint", None)
                notes.append(f"clear_forbidden_pattern:{hint_low}")

        tr["role"] = role
        if not str(tr.get("instrument") or "").strip():
            tr["instrument"] = _ROLE_DEFAULT_INSTRUMENT.get(role, "piano")
        cleaned_tracks.append(tr)

    # 6. Add missing mandatory roles & mandatory instruments from GenrePackV1
    if pack is not None:
        present_roles = {str(t.get("role") or "").lower() for t in cleaned_tracks}
        present_insts = [str(t.get("instrument") or "").lower() for t in cleaned_tracks]

        def _make_track_for(role: str, instrument: str) -> Dict[str, Any]:
            norm_role = _normalize_role(role)
            spec = pack.roles.role_specs.get(norm_role)
            track: Dict[str, Any] = {
                "role": norm_role,
                "instrument": instrument,
            }
            if spec is not None:
                if spec.default_octave is not None:
                    track["octave"] = int(spec.default_octave)
                elif _ROLE_DEFAULT_OCTAVE.get(norm_role) is not None:
                    track["octave"] = _ROLE_DEFAULT_OCTAVE[norm_role]
                mid_density = round((spec.density_range[0] + spec.density_range[1]) / 2.0, 2)
                track["density"] = max(0.0, min(1.0, mid_density))
                safe_hints = [
                    h for h in spec.pattern_hints
                    if h.lower() not in forbidden_patterns and h.lower() not in forbidden_tokens
                ]
                if safe_hints:
                    track["pattern_hint"] = safe_hints[0]
            else:
                if _ROLE_DEFAULT_OCTAVE.get(norm_role) is not None:
                    track["octave"] = _ROLE_DEFAULT_OCTAVE[norm_role]
                track["density"] = 0.65
            return track

        for mand_inst in pack.roles.mandatory_instruments:
            m_low = mand_inst.strip().lower()
            if not m_low or m_low in forbidden_tokens:
                continue
            if any(_instrument_satisfies_mandatory(existing, m_low) for existing in present_insts):
                continue
            role_for_inst = _INSTRUMENT_TO_ROLE.get(m_low, "keys")
            # For drum sub-elements (kick/snare/hihat), a single drums track satisfies them unless specific percussion (shaker/kebero)
            inst_to_add = (
                pack.roles.role_specs["drums"].default_instrument
                if (m_low in ("kick", "snare", "hihat") and "drums" in pack.roles.role_specs)
                else m_low
            )
            if inst_to_add.lower() in forbidden_tokens:
                inst_to_add = m_low
            cleaned_tracks.append(_make_track_for(role_for_inst, inst_to_add))
            present_roles.add(_normalize_role(role_for_inst))
            present_insts.append(inst_to_add.lower())
            notes.append(f"add_mandatory_instrument:{inst_to_add}")

        for mand_role in pack.roles.mandatory_roles:
            norm_role = _normalize_role(mand_role)
            if norm_role in present_roles:
                continue
            spec = pack.roles.role_specs.get(norm_role)
            inst_name = spec.default_instrument if spec is not None else _ROLE_DEFAULT_INSTRUMENT.get(norm_role, "piano")
            if inst_name.lower() in forbidden_tokens:
                inst_name = _ROLE_DEFAULT_INSTRUMENT.get(norm_role, "piano")
            cleaned_tracks.append(_make_track_for(norm_role, inst_name))
            present_roles.add(norm_role)
            present_insts.append(inst_name.lower())
            notes.append(f"add_mandatory_role:{norm_role}")

    # Guarantee non-degenerate track count (>= 2 unless solo genre)
    solo_allowed = (
        pack is not None
        and not pack.roles.requires_drums
        and len(pack.roles.mandatory_roles) <= 1
    )
    min_tracks = 1 if solo_allowed else 2
    default_backfill: List[Tuple[str, str]] = [
        ("drums", "drums"),
        ("bass", "bass"),
        ("keys", "rhodes"),
        ("lead", "synth_lead"),
    ]
    for bf_role, bf_inst in default_backfill:
        if len(cleaned_tracks) >= min_tracks:
            break
        if bf_inst in forbidden_tokens:
            continue
        if any(str(t.get("role") or "").lower() == bf_role for t in cleaned_tracks):
            continue
        tr_entry: Dict[str, Any] = {"role": bf_role, "instrument": bf_inst, "density": 0.65}
        if _ROLE_DEFAULT_OCTAVE.get(bf_role) is not None:
            tr_entry["octave"] = _ROLE_DEFAULT_OCTAVE[bf_role]
        cleaned_tracks.append(tr_entry)
        notes.append(f"backfill_track:{bf_role}")

    patched["tracks"] = cleaned_tracks

    # 7. Chord map density & progression repair
    raw_chords = [
        c for c in (patched.get("chord_map") or [])
        if isinstance(c, Mapping) and str(c.get("chord") or "").strip()
    ]
    min_chords = (
        pack.verifiers.hard_invariants.min_chord_changes if pack is not None else 2
    )
    req_chords = max(min_chords, math.ceil(max(total_bars, 2) / 2.0)) if min_chords > 0 else 0
    distinct_chords = len({str(c.get("chord")).strip() for c in raw_chords})
    if (
        "missing_or_sparse_chord_map" in faults_by_gate
        or "static_chord_progression" in faults_by_gate
        or (req_chords > 0 and (len(raw_chords) < req_chords or distinct_chords < min(2, min_chords)))
    ):
        patched["chord_map"] = _build_genre_chord_map(
            total_bars=total_bars,
            key=str(patched["key"]),
            mode=str(patched["mode"]),
            pack=pack,
        )
        notes.append(f"repair_chord_map:{len(patched['chord_map'])}")

    # 8. Tension curve repair (ensure std >= max(0.08, pack.min_tension_std))
    raw_tc = patched.get("tension_curve")
    tc_vals = [
        float(v)
        for v in (raw_tc if isinstance(raw_tc, list) else [])
        if isinstance(v, (int, float)) and not isinstance(v, bool)
    ]
    min_tc_std = max(
        0.08,
        float(pack.verifiers.hard_invariants.min_tension_std) if pack is not None else 0.08,
    )
    tc_std = statistics.pstdev(tc_vals) if len(tc_vals) >= 2 else 0.0
    if (
        "missing_or_constant_tension_curve" in faults_by_gate
        or "flat_tension_curve" in faults_by_gate
        or len(tc_vals) < 2
        or tc_std < min_tc_std
    ):
        patched["tension_curve"] = _build_dynamic_tension_curve(
            patched["sections"],
            min_std=min_tc_std,
        )
        notes.append(f"repair_tension_curve:std={statistics.pstdev(patched['tension_curve']):.2f}")

    # Strict validation against frozen ScorePlanV1 contract
    validated = ScorePlanV1.model_validate(patched)
    return validated.to_schema_dict(), notes


# =============================================================================
# 4. USAGE BUDGET DUCK-TYPED COORDINATION
# =============================================================================


def _check_repair_budget(
    usage_tracker: Any,
    config: RsiFastLoopConfig,
    provider_id: str,
    estimated_usd: float,
    estimated_tokens: int,
) -> Tuple[bool, str]:
    """Check whether Frontier RSI repair spend is permitted by usage budget."""
    if usage_tracker is not None:
        fn = getattr(usage_tracker, "can_spend_rsi_repair", None)
        if callable(fn):
            try:
                res = fn(
                    provider_id,
                    estimated_usd,
                    estimated_tokens,
                    daily_usd_cap=config.daily_usd_cap,
                    daily_token_cap=config.daily_token_cap,
                )
            except TypeError:
                try:
                    res = fn(provider_id, estimated_usd, estimated_tokens)
                except Exception as exc:
                    return False, f"budget_check_error:{type(exc).__name__}"
            if isinstance(res, tuple) and len(res) >= 2:
                return bool(res[0]), str(res[1])
            return bool(res), "ok" if res else "daily_budget_exceeded"

    if config.daily_usd_cap <= 0.0 or estimated_usd > config.daily_usd_cap:
        return False, "daily_usd_cap_exceeded"
    if config.daily_token_cap <= 0 or estimated_tokens > config.daily_token_cap:
        return False, "daily_token_cap_exceeded"
    return True, "ok"


def _record_repair_budget(
    usage_tracker: Any,
    provider_id: str,
    usd: float,
    tokens: int,
) -> None:
    if usage_tracker is None:
        return
    fn = getattr(usage_tracker, "record_rsi_repair_usage", None)
    if callable(fn):
        try:
            fn(provider_id, usd, tokens)
        except TypeError:
            try:
                fn(provider_id=provider_id, usd=usd, tokens=tokens)
            except Exception:
                pass


# =============================================================================
# 5. FAST-LOOP ORCHESTRATOR (LOCAL N=2 + FRONTIER HARD-GATE-ONLY)
# =============================================================================

RepairCallbackFn = Callable[
    [Dict[str, Any], VerifierDiagnosticV1],
    Optional[Union[Dict[str, Any], ScorePlanV1]],
]


class RsiFastLoopEngine:
    """Monotonic Fast-Loop Verify-Repair engine for Apollo Local & Frontier ACP/BYOK."""

    def __init__(
        self,
        config: Optional[RsiFastLoopConfig] = None,
        *,
        usage_tracker: Any = None,
        sandbox_runner: Optional[SandboxRunnerFn] = None,
    ) -> None:
        self.config = config or RsiFastLoopConfig()
        self.usage_tracker = usage_tracker
        self.sandbox_runner = sandbox_runner

    def evaluate_candidate(
        self,
        plan: Union[Mapping[str, Any], ScorePlanV1],
        *,
        midi_path: Optional[Union[str, Path]] = None,
        genre_pack: Optional[GenrePackV1] = None,
        plan_id: Optional[str] = None,
        sandbox_runner: Optional[SandboxRunnerFn] = None,
    ) -> Tuple[Dict[str, Any], VerifierDiagnosticV1, Optional[WasmVerifierResult]]:
        """Evaluate a ``ScorePlanV1`` (+ optional MIDI + optional Wasm hook)."""
        validated = (
            plan if isinstance(plan, ScorePlanV1) else ScorePlanV1.model_validate(dict(plan))
        )
        plan_dict = validated.to_schema_dict()
        pack = genre_pack or resolve_pack(str(plan_dict.get("genre") or ""))
        if pack is None:
            detected = detect_genre_from_prompt(str(plan_dict.get("prompt") or ""))
            if detected:
                pack = resolve_pack(detected)

        _score, diags = evaluate_with_diagnostics(
            plan_dict,
            midi_path=midi_path,
            genre=pack.id if pack is not None else plan_dict.get("genre"),
            genre_pack=pack,
            plan_id=plan_id,
        )
        diag = diags[0]
        runner = sandbox_runner if sandbox_runner is not None else self.sandbox_runner
        wasm_res = run_wasm_custom_verifier(
            pack,
            plan_dict,
            midi_path=midi_path,
            sandbox_runner=runner,
            timeout_s=self.config.wasm_timeout_s,
        )
        diag = _merge_wasm_result_into_diagnostic(diag, wasm_res)
        return plan_dict, diag, wasm_res

    def run_plan_loop(
        self,
        candidates: Sequence[Union[Mapping[str, Any], ScorePlanV1]],
        *,
        provider_kind: ProviderKindLiteral = "local",
        provider_id: str = "apollo_local",
        midi_path: Optional[Union[str, Path]] = None,
        genre_pack: Optional[GenrePackV1] = None,
        locked_overrides: Optional[Mapping[str, Any]] = None,
        repair_callback: Optional[RepairCallbackFn] = None,
        usage_tracker: Any = None,
        sandbox_runner: Optional[SandboxRunnerFn] = None,
        plan_id: Optional[str] = None,
    ) -> FastLoopResult:
        """Select best candidate (Local N=2 / Frontier N=1) and run monotonic repair.

        Args:
            candidates: One or more candidate ``ScorePlanV1`` dicts/models.
                - Local evaluates up to ``config.local_best_of_n`` (default 2).
                - Frontier evaluates single-shot (1 candidate).
            provider_kind: ``"local"`` (Apollo Local) or ``"frontier"`` (ACP/BYOK).
            provider_id: Provider identifier for usage budget checks.
            midi_path: Optional rendered MIDI path for Tier-A MIDI verification.
            genre_pack: Optional pre-resolved ``GenrePackV1``.
            locked_overrides: Explicit user UI overrides preserved during repair.
            repair_callback: Optional LLM/custom repair callable; falls back to
                deterministic Pre-DAW ``repair_score_plan_from_diagnostic``.
            usage_tracker: Optional tracker overriding ``self.usage_tracker``.
            sandbox_runner: Optional offline Wasm runner overriding ``self.sandbox_runner``.
        """
        if not candidates:
            raise ValueError("RsiFastLoopEngine.run_plan_loop requires at least 1 candidate plan")

        max_candidates = self.config.local_best_of_n if provider_kind == "local" else 1
        active_candidates = list(candidates[:max_candidates])

        evaluated: List[Tuple[int, Dict[str, Any], VerifierDiagnosticV1, Optional[WasmVerifierResult]]] = []
        for idx, cand in enumerate(active_candidates):
            p_dict, diag, wasm_res = self.evaluate_candidate(
                cand,
                midi_path=midi_path,
                genre_pack=genre_pack,
                plan_id=plan_id,
                sandbox_runner=sandbox_runner,
            )
            evaluated.append((idx, p_dict, diag, wasm_res))

        # Rank candidates: passing hard gates always beat failing hard gates, then highest composite_reward
        best_idx, best_plan, best_diag, best_wasm = max(
            evaluated,
            key=lambda item: (1 if item[2].hard_gate_passed else 0, float(item[2].composite_reward)),
        )
        initial_diag = best_diag

        max_repairs = (
            self.config.local_max_repairs
            if provider_kind == "local"
            else self.config.frontier_max_repairs
        )
        tracker = usage_tracker if usage_tracker is not None else self.usage_tracker
        has_any_faults = bool(best_diag.faults)
        hard_gate_failed = not bool(best_diag.hard_gate_passed)

        # Decide whether auto-repair should execute under locked /grill-me policy
        if max_repairs <= 0:
            return FastLoopResult(
                score_plan=best_plan,
                diagnostic=best_diag,
                initial_diagnostic=initial_diag,
                provider_kind=provider_kind,
                candidates_evaluated=len(evaluated),
                selected_candidate_index=best_idx,
                repair_status="repairs_disabled",
                ask_one_click_recommended=(hard_gate_failed or has_any_faults),
                wasm_verifier=best_wasm,
            )

        if provider_kind == "frontier":
            if self.config.frontier_hard_gate_only and not hard_gate_failed:
                return FastLoopResult(
                    score_plan=best_plan,
                    diagnostic=best_diag,
                    initial_diagnostic=initial_diag,
                    provider_kind=provider_kind,
                    candidates_evaluated=len(evaluated),
                    selected_candidate_index=best_idx,
                    repair_status="skipped_hard_gate_passed" if has_any_faults else "no_repair_needed",
                    ask_one_click_recommended=has_any_faults,
                    wasm_verifier=best_wasm,
                )
            if not hard_gate_failed and not has_any_faults:
                return FastLoopResult(
                    score_plan=best_plan,
                    diagnostic=best_diag,
                    initial_diagnostic=initial_diag,
                    provider_kind=provider_kind,
                    candidates_evaluated=len(evaluated),
                    selected_candidate_index=best_idx,
                    repair_status="no_repair_needed",
                    ask_one_click_recommended=False,
                    wasm_verifier=best_wasm,
                )

            budget_ok, budget_reason = _check_repair_budget(
                tracker,
                self.config,
                provider_id,
                self.config.estimated_repair_usd,
                self.config.estimated_repair_tokens,
            )
            if not budget_ok:
                return FastLoopResult(
                    score_plan=best_plan,
                    diagnostic=best_diag,
                    initial_diagnostic=initial_diag,
                    provider_kind=provider_kind,
                    candidates_evaluated=len(evaluated),
                    selected_candidate_index=best_idx,
                    repair_status="budget_capped_ask",
                    budget_reason=budget_reason,
                    ask_one_click_recommended=True,
                    wasm_verifier=best_wasm,
                )
        else:
            # Apollo Local: skip repair if plan already passes hard gates with zero faults and high reward
            if not hard_gate_failed and not has_any_faults and float(best_diag.composite_reward) >= 0.95:
                return FastLoopResult(
                    score_plan=best_plan,
                    diagnostic=best_diag,
                    initial_diagnostic=initial_diag,
                    provider_kind=provider_kind,
                    candidates_evaluated=len(evaluated),
                    selected_candidate_index=best_idx,
                    repair_status="no_repair_needed",
                    ask_one_click_recommended=False,
                    wasm_verifier=best_wasm,
                )

        # Execute up to max_repairs strictly monotonic surgical repair passes
        repairs_attempted = 0
        repairs_accepted = 0
        all_notes: List[str] = []
        last_status = "no_repair_needed"

        for _attempt in range(max_repairs):
            if not best_diag.faults and best_diag.hard_gate_passed:
                break
            repairs_attempted += 1
            repaired_candidate: Optional[Dict[str, Any]] = None
            pass_notes: List[str] = []

            if repair_callback is not None:
                try:
                    raw_cb = repair_callback(copy.deepcopy(best_plan), best_diag)
                    if raw_cb is not None:
                        repaired_candidate = (
                            raw_cb.to_schema_dict()
                            if isinstance(raw_cb, ScorePlanV1)
                            else ScorePlanV1.model_validate(dict(raw_cb)).to_schema_dict()
                        )
                        pass_notes.append("repair_callback_candidate")
                except Exception as exc:
                    pass_notes.append(f"repair_callback_error:{type(exc).__name__}")
                if provider_kind == "frontier":
                    _record_repair_budget(
                        tracker,
                        provider_id,
                        self.config.estimated_repair_usd,
                        self.config.estimated_repair_tokens,
                    )

            if repaired_candidate is None:
                try:
                    repaired_candidate, patch_notes = repair_score_plan_from_diagnostic(
                        best_plan,
                        best_diag,
                        genre_pack=genre_pack,
                        locked_overrides=locked_overrides,
                    )
                    pass_notes.extend(patch_notes)
                except Exception as exc:
                    last_status = f"repair_patch_failed:{type(exc).__name__}"
                    all_notes.extend(pass_notes)
                    break

            cand_plan, cand_diag, cand_wasm = self.evaluate_candidate(
                repaired_candidate,
                midi_path=midi_path,
                genre_pack=genre_pack,
                plan_id=plan_id,
                sandbox_runner=sandbox_runner,
            )
            decision = should_accept_repair(best_diag, cand_diag)
            if decision.accepted:
                best_plan = cand_plan
                best_diag = cand_diag
                best_wasm = cand_wasm
                repairs_accepted += 1
                all_notes.extend(pass_notes)
                last_status = "repaired_accepted"
            else:
                all_notes.append(f"rejected:{decision.reason}")
                last_status = f"repair_rejected:{decision.reason}"
                break

        ask_ui = (not best_diag.hard_gate_passed) or (
            provider_kind == "frontier" and bool(best_diag.faults)
        )
        return FastLoopResult(
            score_plan=best_plan,
            diagnostic=best_diag,
            initial_diagnostic=initial_diag,
            provider_kind=provider_kind,
            candidates_evaluated=len(evaluated),
            selected_candidate_index=best_idx,
            repairs_attempted=repairs_attempted,
            repairs_accepted=repairs_accepted,
            repair_status=last_status,
            repair_notes=all_notes,
            ask_one_click_recommended=ask_ui,
            wasm_verifier=best_wasm,
        )


# =============================================================================
# 6. IN-DAW BAR/TRACK SURGICAL REPAIR DISPATCHER
# =============================================================================


def build_in_daw_repair_dispatch(
    diagnostic: VerifierDiagnosticV1,
    *,
    total_bars: int = 8,
    audio_issues: Optional[Sequence[Mapping[str, Any]]] = None,
    settings_store: Optional[AgentSettingsStore] = None,
    agency_mode: Union[AgencyMode, str] = AgencyMode.ONE_CLICK,
    enabled_tool_ids: Optional[Sequence[str]] = None,
) -> InDawRepairDispatch:
    """Translate ``VerifierDiagnosticV1`` (and optional audio mix issues) into:

    1. A bar/track-scoped ``SectionRegenerationPlan`` for ``section_regenerator.py``
       when MIDI/note-level faults need regeneration, AND/OR
    2. A validated, strictly non-destructive ``DawToolExecutor`` micro-batch
       (``<= 16`` actions) with an undoable ``AgentActionCard``.
    """
    regen_bars: List[int] = []
    regen_tracks: List[str] = []
    regen_gates: List[str] = []
    raw_daw_actions: List[Dict[str, Any]] = []
    notes: List[str] = []

    for fault in diagnostic.faults:
        gid = fault.gate_id
        tool = (fault.suggested_repair_tool or "").strip().lower()
        rp = fault.repair_params or {}

        # A. Section regeneration faults (MIDI/bar/track structural faults)
        if tool == "regenerate_section" or gid in (
            "empty_midi",
            "empty_kick_ticks",
            "degenerate_voicings",
            "excessive_empty_bars",
            "scale_consistency_below_floor",
            "wasm_custom_verifier_failed",
        ):
            regen_gates.append(gid)
            if fault.bar_indices:
                regen_bars.extend(fault.bar_indices)
            track_role = fault.track_role or rp.get("track_role")
            if isinstance(track_role, str) and track_role.strip():
                regen_tracks.append(track_role.strip())
            continue

        # B. Safe allowlisted DAW micro-edits (non-destructive only)
        if gid in ("bpm_out_of_pack_range", "bpm_soft_drift", "prompt_bpm_mismatch"):
            target_bpm = rp.get("target_bpm")
            if isinstance(target_bpm, (int, float)) and not isinstance(target_bpm, bool):
                raw_daw_actions.append(
                    {
                        "tool_name": "set_bpm",
                        "params": {"bpm": int(round(float(target_bpm)))},
                        "summary": f"Repair BPM to {int(round(float(target_bpm)))} ({gid})",
                    }
                )
        elif gid == "prompt_key_mode_mismatch":
            k = str(rp.get("key") or "").strip()
            m = str(rp.get("mode") or "").strip()
            if k:
                raw_daw_actions.append(
                    {
                        "tool_name": "set_key",
                        "params": {"key": f"{k} {m}".strip()},
                        "summary": f"Repair key to {k} {m}".strip(),
                    }
                )
        elif gid in ("instrument_range_violation", "pitch_out_of_range"):
            trk = fault.track_role or str(rp.get("track") or "lead")
            semitones = int(rp.get("semitones", -12))
            raw_daw_actions.append(
                {
                    "tool_name": "transpose_track_notes",
                    "params": {"track": trk, "semitones": max(-24, min(24, semitones))},
                    "summary": f"Transpose {trk} {semitones:+d} st into playable range",
                }
            )
        elif gid in ("groove_quantize_drift", "swing_off_target"):
            trk = fault.track_role or str(rp.get("track") or "drums")
            raw_daw_actions.append(
                {
                    "tool_name": "quantize_track_notes",
                    "params": {
                        "track": trk,
                        "grid_beats": float(rp.get("grid_beats", 0.25)),
                        "strength": float(rp.get("strength", 0.75)),
                    },
                }
            )
        elif gid in ("velocity_flat", "dynamic_range_low"):
            trk = fault.track_role or str(rp.get("track") or "drums")
            raw_daw_actions.append(
                {
                    "tool_name": "scale_track_velocity",
                    "params": {"track": trk, "factor": float(rp.get("factor", 0.9))},
                }
            )

    # C. Optional Tier-B audio_issues -> safe non-destructive DAW micro-edits
    for issue in audio_issues or []:
        if not isinstance(issue, Mapping):
            continue
        cat = str(issue.get("category") or "").lower()
        metric = str(issue.get("metric_name") or "").lower()
        msg = str(issue.get("message") or "").lower()
        if cat == "drums" and "exceeds" in msg:
            raw_daw_actions.append(
                {
                    "tool_name": "set_track_mute",
                    "params": {"track": "drums", "muted": True},
                    "summary": "Mute drums for acoustic/classical mix target",
                }
            )
        elif cat == "bass" and "sub_bass" in metric:
            raw_daw_actions.append(
                {
                    "tool_name": "set_track_volume",
                    "params": {"track": "bass", "delta_db": -3.0},
                    "summary": "Trim bass -3.0 dB to meet GenrePack sub-bass ceiling",
                }
            )
        elif metric == "integrated_lufs" and "above" in msg:
            raw_daw_actions.append(
                {
                    "tool_name": "set_track_volume",
                    "params": {"track": "master", "delta_db": -2.0},
                    "summary": "Reduce output loudness to GenrePack LUFS range",
                }
            )
        elif cat == "dynamics" or metric == "dynamic_range_db":
            raw_daw_actions.append(
                {
                    "tool_name": "scale_track_velocity",
                    "params": {"track": "drums", "factor": 0.88},
                    "summary": "Increase mix headroom & dynamics",
                }
            )

    # Build SectionRegenerationPlan if any MIDI regeneration faults exist
    regen_plan: Optional[SectionRegenerationPlan] = None
    if regen_gates:
        safe_total = max(1, int(total_bars))
        if regen_bars:
            # DiagnosticFaultV1.bar_indices are 1-based; section_regenerator uses 0-based [start_bar, end_bar)
            start_bar = max(0, min(regen_bars) - 1)
            end_bar = min(safe_total, max(start_bar + 1, max(regen_bars)))
        else:
            start_bar = 0
            end_bar = safe_total
        unique_tracks = list(dict.fromkeys(regen_tracks))
        regen_plan = SectionRegenerationPlan(
            start_bar=start_bar,
            end_bar=end_bar,
            target_tracks=unique_tracks,
            reason=f"Repair verifier fault(s): {', '.join(dict.fromkeys(regen_gates))}",
            fault_gate_ids=list(dict.fromkeys(regen_gates)),
        )
        notes.append(
            f"section_regen:bars={start_bar + 1}-{end_bar},tracks={unique_tracks or ['all']}"
        )

    # Validate DAW micro-batch through allowlisted DawToolExecutor validator (<= 16 actions)
    capped_raw = raw_daw_actions[:MAX_DAW_ACTIONS_PER_TURN]
    valid_actions, _activities = validate_daw_actions(
        capped_raw,
        settings_store=settings_store,
        agency_mode=agency_mode,
        enabled_tool_ids=enabled_tool_ids,
    )
    action_card = (
        build_daw_action_card(valid_actions, agency_mode=agency_mode, settings_store=settings_store)
        if valid_actions
        else None
    )
    if valid_actions:
        notes.append(f"daw_micro_batch:{len(valid_actions)}_actions")

    mode: Literal["none", "section_regenerator", "daw_tools", "hybrid"]
    if regen_plan is not None and valid_actions:
        mode = "hybrid"
    elif regen_plan is not None:
        mode = "section_regenerator"
    elif valid_actions:
        mode = "daw_tools"
    else:
        mode = "none"

    return InDawRepairDispatch(
        mode=mode,
        regeneration_plan=regen_plan,
        daw_actions=valid_actions,
        action_card=action_card,
        notes=notes,
    )


def dispatch_in_daw_repair(
    plan: Union[Mapping[str, Any], ScorePlanV1],
    diagnostic: VerifierDiagnosticV1,
    *,
    source_midi_path: Optional[Union[str, Path]] = None,
    output_dir: Optional[Union[str, Path]] = None,
    audio_issues: Optional[Sequence[Mapping[str, Any]]] = None,
    execute_section_regen: bool = False,
    render_audio: bool = False,
    regenerator_fn: Optional[Callable[..., Dict[str, Any]]] = None,
    settings_store: Optional[AgentSettingsStore] = None,
    agency_mode: Union[AgencyMode, str] = AgencyMode.ONE_CLICK,
    enabled_tool_ids: Optional[Sequence[str]] = None,
) -> InDawRepairDispatch:
    """Build and optionally execute an in-DAW surgical repair with monotonic check."""
    plan_dict = plan.to_schema_dict() if isinstance(plan, ScorePlanV1) else dict(plan)
    total_bars = int(
        plan_dict.get("duration_bars")
        or sum(int(s.get("bars", 0) or 0) for s in (plan_dict.get("sections") or []) if isinstance(s, Mapping))
        or 8
    )

    dispatch = build_in_daw_repair_dispatch(
        diagnostic,
        total_bars=total_bars,
        audio_issues=audio_issues,
        settings_store=settings_store,
        agency_mode=agency_mode,
        enabled_tool_ids=enabled_tool_ids,
    )

    if (
        execute_section_regen
        and dispatch.regeneration_plan is not None
        and source_midi_path is not None
        and output_dir is not None
    ):
        regen_callable = regenerator_fn
        if regen_callable is None:
            from ..server.section_regenerator import regenerate_section as _default_regen

            regen_callable = _default_regen

        rp = dispatch.regeneration_plan
        regen_res = regen_callable(
            source_midi_path=source_midi_path,
            start_bar=rp.start_bar,
            end_bar=rp.end_bar,
            output_dir=output_dir,
            target_tracks=rp.target_tracks,
            prompt=str(plan_dict.get("prompt") or ""),
            genre=str(plan_dict.get("genre") or diagnostic.genre_id or ""),
            bpm=int(round(float(plan_dict.get("bpm") or 0))),
            key=str(plan_dict.get("key") or ""),
            mode=str(plan_dict.get("mode") or ""),
            render_audio=render_audio,
        )
        dispatch.executed = True
        new_midi = str(regen_res.get("midi") or "")
        new_audio = str(regen_res.get("audio") or "")
        if new_midi and Path(new_midi).is_file():
            _score, post_diags = evaluate_with_diagnostics(
                plan_dict,
                midi_path=new_midi,
                genre=str(plan_dict.get("genre") or diagnostic.genre_id or ""),
            )
            post_diag = post_diags[0]
            decision = should_accept_repair(diagnostic, post_diag)
            dispatch.post_diagnostic = post_diag
            dispatch.accepted = decision.accepted
            if decision.accepted:
                dispatch.regenerated_midi_path = new_midi
                dispatch.regenerated_audio_path = new_audio or None
                dispatch.notes.append(f"section_regen_accepted:delta={decision.reward_delta:+.4f}")
            else:
                dispatch.notes.append(f"section_regen_rejected:{decision.reason}")
        else:
            dispatch.accepted = False
            dispatch.notes.append("section_regen_no_midi_output")

    return dispatch


# =============================================================================
# 7. SLICE 7 CRITIQUE-GUIDED HIGHLIGHTED-SECTION TARGETED REPAIR
# =============================================================================

_SECTION_KEYWORDS: Dict[str, Tuple[str, ...]] = {
    "intro": ("intro", "opening", "start"),
    "verse": ("verse", "v1", "v2"),
    "pre_chorus": ("pre_chorus", "pre-chorus", "pre chorus", "prechorus", "build"),
    "chorus": ("chorus", "hook", "refrain", "c1", "c2"),
    "drop": ("drop",),
    "bridge": ("bridge", "middle 8", "middle eight", "b-section"),
    "breakdown": ("breakdown", "break", "solo"),
    "outro": ("outro", "ending", "fade"),
}

_TRACK_ROLE_KEYWORDS: Dict[str, Tuple[str, ...]] = {
    "drums": ("drum", "drums", "kit", "kick", "snare", "hihat", "hi-hat", "hat", "perc", "percussion", "kebero", "beat"),
    "bass": ("bass", "bassline", "808", "sub", "low end", "low-end", "slap bass", "upright"),
    "keys": ("key", "keys", "chord", "chords", "piano", "rhodes", "organ", "clav", "clavinet", "harmony", "guitar", "comp"),
    "lead": ("lead", "melody", "hook", "solo", "synth lead", "whine", "sax", "horn", "brass", "flute", "washint", "vocal"),
    "strings": ("string", "strings", "violin", "cello"),
    "pad": ("pad", "pads", "atmosphere", "ambient", "texture"),
    "fx": ("fx", "riser", "sweep", "impact"),
}


def _match_track_role_token(label: str) -> Optional[str]:
    low = str(label or "").strip().lower()
    if not low:
        return None
    if low in _VALID_TRACK_ROLES:
        return low
    for role, kws in _TRACK_ROLE_KEYWORDS.items():
        if any(kw in low for kw in kws):
            return role
    return None


def _normalize_highlighted_ranges(
    raw_ranges: Optional[Sequence[Sequence[int]]],
) -> List[Tuple[int, int]]:
    out: List[Tuple[int, int]] = []
    seen: Set[Tuple[int, int]] = set()
    if not raw_ranges:
        return out
    for pair in raw_ranges:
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
        # Convert 0-based [0, N) style to 1-based inclusive if a == 0
        if a == 0:
            a = 1
            b = max(1, b)
        key = (a, b)
        if key not in seen:
            seen.add(key)
            out.append(key)
    return out


def _section_matches_highlight(sec: Mapping[str, Any], highlight_tokens: Sequence[str]) -> bool:
    sec_name = str(sec.get("name") or "").strip().lower()
    sec_type = str(sec.get("type") or "").strip().lower()
    sec_norm = sec_name.replace("_", " ").replace("-", " ")
    for raw_tok in highlight_tokens:
        tok = str(raw_tok or "").strip().lower()
        if not tok:
            continue
        tok_norm = tok.replace("_", " ").replace("-", " ")
        if tok == sec_name or tok == sec_type or tok_norm == sec_norm:
            return True
        if tok_norm in sec_norm or (sec_norm and sec_norm in tok_norm):
            return True
        if tok_norm.replace(" ", "_") == sec_type:
            return True
        # Match solo against breakdown/bridge if producer highlights "Solo"
        if "solo" in tok_norm and ("solo" in sec_norm or sec_type == "breakdown"):
            return True
    return False


def _build_contrasting_section_chords(
    section_type: str,
    start_bar: int,
    end_bar: int,
    *,
    key: str,
    mode: str,
    pack: Optional[GenrePackV1],
    existing_chords: Sequence[str],
) -> List[Dict[str, Any]]:
    """Build contrasting chord_map entries strictly for ``[start_bar, end_bar]`` (1-based inclusive)."""
    roman_cycles: List[List[str]] = []
    if pack is not None and pack.harmony.grammar.section_cycles:
        sec_key = section_type.strip().lower()
        preferred_keys = [sec_key]
        if sec_key == "breakdown":
            preferred_keys.extend(["bridge", "solo", "chorus"])
        elif sec_key == "bridge":
            preferred_keys.extend(["pre_chorus", "chorus"])
        elif sec_key == "chorus":
            preferred_keys.extend(["pre_chorus", "bridge"])
        else:
            preferred_keys.extend(["bridge", "chorus", "verse"])
        for k in preferred_keys:
            cycles = pack.harmony.grammar.section_cycles.get(k)
            if cycles:
                for cyc in cycles:
                    cleaned = [str(tok) for tok in cyc if str(tok).strip()]
                    if cleaned:
                        roman_cycles.append(cleaned)

    # Built-in contrasting fallback progressions
    if mode == "major":
        roman_cycles.extend([
            ["IVmaj7", "iii7", "vi7", "V7"],
            ["ii7", "V7", "Imaj7", "vi7"],
            ["vi7", "IVmaj7", "ii7", "V7"],
        ])
    else:
        roman_cycles.extend([
            ["iv7", "bVII7", "bIIImaj7", "V7"],
            ["bVImaj7", "bVII7", "i7", "V7"],
            ["ii7", "V7", "i7", "bVImaj7"],
        ])

    existing_tuple = tuple(c.strip() for c in existing_chords if c.strip())
    chosen_symbols: List[str] = []
    for cyc in roman_cycles:
        syms = [_roman_to_chord_symbol(tok, key, mode) for tok in cyc]
        if len(set(syms)) < 2:
            continue
        if tuple(syms[: len(existing_tuple)]) != existing_tuple:
            chosen_symbols = syms
            break
    if not chosen_symbols:
        fallback = roman_cycles[0]
        chosen_symbols = [_roman_to_chord_symbol(tok, key, mode) for tok in fallback]
        if len(chosen_symbols) >= 2:
            chosen_symbols = chosen_symbols[1:] + chosen_symbols[:1]

    span = max(1, end_bar - start_bar + 1)
    step = 2 if span >= 4 else 1
    out: List[Dict[str, Any]] = []
    idx = 0
    for bar in range(start_bar, end_bar + 1, step):
        out.append({"bar": bar, "chord": chosen_symbols[idx % len(chosen_symbols)]})
        idx += 1
    return out


def repair_highlighted_sections(
    *,
    genre_id: str = "",
    opinion_markdown: str = "",
    highlighted_sections: Optional[Sequence[str]] = None,
    highlighted_bar_ranges: Optional[Sequence[Sequence[int]]] = None,
    highlighted_tracks: Optional[Sequence[str]] = None,
    score_plan: Optional[Union[Mapping[str, Any], ScorePlanV1]] = None,
    midi_path: Optional[Union[str, Path]] = None,
    settings_store: Optional[AgentSettingsStore] = None,
    agency_mode: Union[AgencyMode, str] = AgencyMode.ONE_CLICK,
    enabled_tool_ids: Optional[Sequence[str]] = None,
) -> Dict[str, Any]:
    """Run targeted critique-guided repair scoped strictly to highlighted sections/bars/tracks.

    Translates natural producer Markdown critiques (e.g. "higher chorus hook",
    "simpler intro drums", "different bridge chords", "more bass pocket") into
    concrete section/track mutations, validated allowlisted ``DawToolExecutor``
    actions, and 0-based ``section_regenerator`` targets without touching
    unhighlighted sections or tracks.
    """
    opinion_text = str(opinion_markdown or "").strip()
    op_low = opinion_text.lower()
    raw_sections = [str(s).strip() for s in (highlighted_sections or []) if str(s or "").strip()]
    raw_ranges = _normalize_highlighted_ranges(highlighted_bar_ranges)
    raw_tracks = [str(t).strip() for t in (highlighted_tracks or []) if str(t or "").strip()]

    # Parse intent flags from natural critique text
    want_higher = any(
        kw in op_low
        for kw in ("higher", "lift", "soar", "octave up", "brighter", "stand out", "bigger", "anthem", "peak", "catchier")
    )
    want_lower = any(
        kw in op_low
        for kw in ("lower", "deeper", "darker", "warmer", "octave down", "subbier")
    )
    want_simpler = any(
        kw in op_low
        for kw in ("simpler", "simple", "sparser", "sparse", "less busy", "strip", "cleaner", "minimal", "too busy", "reduce", "less ")
    )
    want_pocket = any(
        kw in op_low
        for kw in ("pocket", "groove", "punchier", "heavier", "busier", "denser", "more bass", "more drums", "more energy", "drive", "bounce", "funky", "tighter")
    )
    want_chords = any(
        kw in op_low
        for kw in ("chord", "chords", "harmony", "harmonic", "progression", "reharmon", "different bridge", "departure", "turnaround", "modulation")
    )

    # Infer section hints from opinion_markdown ONLY when no explicit section or bar range was highlighted
    explicit_scope_given = bool(raw_sections or raw_ranges)
    inferred_sections: List[str] = list(raw_sections)
    if not explicit_scope_given and op_low:
        for sec_type, kws in _SECTION_KEYWORDS.items():
            if any(kw in op_low for kw in kws):
                inferred_sections.append(sec_type)

    # Infer track roles from highlighted_tracks or opinion_markdown
    explicit_tracks_given = bool(raw_tracks)
    target_roles: List[str] = []
    for t_lbl in raw_tracks:
        matched_r = _match_track_role_token(t_lbl)
        if matched_r and matched_r not in target_roles:
            target_roles.append(matched_r)
    if not explicit_tracks_given and op_low:
        for role_k, kws in _TRACK_ROLE_KEYWORDS.items():
            if any(kw in op_low for kw in kws):
                if role_k not in target_roles:
                    target_roles.append(role_k)

    # Resolve genre pack for harmonic & musical context
    plan_dict: Optional[Dict[str, Any]] = None
    if score_plan is not None:
        if isinstance(score_plan, ScorePlanV1):
            plan_dict = score_plan.to_schema_dict()
        else:
            plan_dict = ScorePlanV1.model_validate(dict(score_plan)).to_schema_dict()

    eff_genre = str(
        genre_id
        or (plan_dict.get("genre") if isinstance(plan_dict, dict) else "")
        or detect_genre_from_prompt(opinion_text)
        or "pop"
    ).strip() or "pop"
    genre_pack = resolve_pack(eff_genre)

    applied_changes: List[str] = []
    raw_daw_actions: List[Dict[str, Any]] = []
    regen_targets: List[Dict[str, Any]] = []
    repaired_sections: List[str] = []
    repaired_bar_ranges: List[List[int]] = []
    repaired_tracks: List[str] = []
    score_plan_patch: Dict[str, Any] = {}
    validated_plan_out: Optional[Dict[str, Any]] = None
    diag_out: Optional[Dict[str, Any]] = None

    if plan_dict is not None:
        candidate = copy.deepcopy(plan_dict)
        sections = candidate.get("sections") or []
        tracks = candidate.get("tracks") or []
        key_str = str(candidate.get("key") or "C")
        mode_str = str(candidate.get("mode") or "minor")

        # Map each section to its 1-based inclusive [start_bar, end_bar]
        section_spans: List[Tuple[int, int, int, Dict[str, Any]]] = []
        cursor = 1
        for idx, sec in enumerate(sections):
            bars = max(1, int(sec.get("bars", 4) or 4))
            section_spans.append((idx, cursor, cursor + bars - 1, sec))
            cursor += bars
        total_bars = max(1, cursor - 1)

        # Resolve strictly targeted sections
        targeted_spans: List[Tuple[int, int, int, Dict[str, Any]]] = []
        for idx, s_start, s_end, sec in section_spans:
            sec_match = bool(inferred_sections and _section_matches_highlight(sec, inferred_sections))
            bar_match = any(
                not (r_end < s_start or r_start > s_end)
                for r_start, r_end in raw_ranges
            )
            if sec_match or bar_match:
                targeted_spans.append((idx, s_start, s_end, sec))

        # Fallback if neither sections nor bar ranges matched: pick highest-energy or first section
        if not targeted_spans and section_spans:
            best_span = max(
                section_spans,
                key=lambda item: float(item[3].get("energy") or item[3].get("tension") or 0.5),
            )
            targeted_spans = [best_span]

        targeted_bar_set: Set[int] = set()
        for _idx, s_start, s_end, sec in targeted_spans:
            sec_name = str(sec.get("name") or sec.get("type") or "Section")
            if sec_name not in repaired_sections:
                repaired_sections.append(sec_name)
            # Clip bar range to explicit highlighted_bar_ranges if provided & overlapping
            eff_lo, eff_hi = s_start, s_end
            if raw_ranges:
                overlapping = [
                    (max(s_start, r_lo), min(s_end, r_hi))
                    for r_lo, r_hi in raw_ranges
                    if not (r_hi < s_start or r_lo > s_end)
                ]
                if overlapping:
                    eff_lo = min(a for a, _b in overlapping)
                    eff_hi = max(b for _a, b in overlapping)
            repaired_bar_ranges.append([eff_lo, eff_hi])
            for b in range(eff_lo, eff_hi + 1):
                targeted_bar_set.add(b)

        # Resolve strictly targeted tracks
        targeted_track_indices: List[int] = []
        for t_idx, trk in enumerate(tracks):
            t_role = str(trk.get("role") or "").strip().lower()
            t_inst = str(trk.get("instrument") or "").strip().lower()
            if explicit_tracks_given:
                matched = any(
                    (
                        lbl.lower() == t_role
                        or lbl.lower() == t_inst
                        or lbl.lower() in t_inst
                        or _match_track_role_token(lbl) == t_role
                    )
                    for lbl in raw_tracks
                )
                if matched:
                    targeted_track_indices.append(t_idx)
            elif target_roles:
                if t_role in target_roles:
                    targeted_track_indices.append(t_idx)

        if not targeted_track_indices and not explicit_tracks_given and tracks:
            # Default to lead/keys/drums based on intent
            preferred_role = "keys" if want_chords else ("drums" if want_simpler else ("bass" if want_pocket else "lead"))
            for t_idx, trk in enumerate(tracks):
                if str(trk.get("role") or "").strip().lower() == preferred_role:
                    targeted_track_indices.append(t_idx)
                    break
            if not targeted_track_indices:
                targeted_track_indices = [0]

        for t_idx in targeted_track_indices:
            trk = tracks[t_idx]
            t_lbl = str(trk.get("role") or trk.get("instrument") or f"track_{t_idx}")
            if t_lbl not in repaired_tracks:
                repaired_tracks.append(t_lbl)

        # 1. Apply strictly scoped section energy/tension & tension_curve mutations
        raw_tc = candidate.get("tension_curve")
        tension_curve: List[float] = (
            [float(x) for x in raw_tc]
            if isinstance(raw_tc, list) and len(raw_tc) >= total_bars
            else _build_dynamic_tension_curve(sections)
        )
        patched_sections_subset: List[Dict[str, Any]] = []
        for sec_idx, s_start, s_end, sec in targeted_spans:
            sec_name = str(sec.get("name") or sec.get("type") or "Section")
            sec_type = str(sec.get("type") or "verse").strip().lower()
            raw_energy = sec.get("energy")
            raw_tension = sec.get("tension")
            cur_energy = float(raw_energy) if isinstance(raw_energy, (int, float)) and not isinstance(raw_energy, bool) else 0.55
            cur_tension = float(raw_tension) if isinstance(raw_tension, (int, float)) and not isinstance(raw_tension, bool) else 0.55
            new_energy = cur_energy
            new_tension = cur_tension

            if want_simpler and not (want_higher or want_pocket):
                new_energy = round(max(0.15, cur_energy - 0.14), 3)
                new_tension = round(max(0.12, cur_tension - 0.12), 3)
                applied_changes.append(
                    f"Simplified {sec_name} (bars {s_start}-{s_end}): energy {cur_energy:.2f} -> {new_energy:.2f}, tension {cur_tension:.2f} -> {new_tension:.2f}"
                )
            elif want_higher or want_pocket or sec_type in ("chorus", "drop"):
                new_energy = round(min(0.98, max(cur_energy + 0.12, 0.78)), 3)
                new_tension = round(min(0.98, max(cur_tension + 0.12, 0.76)), 3)
                if new_energy == cur_energy:
                    new_energy = round(max(0.15, cur_energy - 0.08), 3)
                applied_changes.append(
                    f"Lifted {sec_name} (bars {s_start}-{s_end}): energy {cur_energy:.2f} -> {new_energy:.2f}, tension {cur_tension:.2f} -> {new_tension:.2f}"
                )
            elif want_lower:
                new_energy = round(max(0.18, cur_energy - 0.10), 3)
                new_tension = round(max(0.15, cur_tension - 0.08), 3)
                applied_changes.append(
                    f"Deepened {sec_name} (bars {s_start}-{s_end}): energy {cur_energy:.2f} -> {new_energy:.2f}"
                )
            else:
                # Subtle contrast shift so targeted section visibly evolves
                delta_e = 0.10 if cur_energy < 0.80 else -0.10
                new_energy = round(max(0.15, min(0.98, cur_energy + delta_e)), 3)
                new_tension = round(max(0.12, min(0.98, cur_tension + delta_e)), 3)
                applied_changes.append(
                    f"Refined {sec_name} contrast (bars {s_start}-{s_end}): energy {cur_energy:.2f} -> {new_energy:.2f}"
                )

            sec["energy"] = new_energy
            sec["tension"] = new_tension
            patched_sections_subset.append(dict(sec))

            # Update tension_curve strictly within targeted bars
            span_len = max(1, s_end - s_start + 1)
            for b in range(s_start, s_end + 1):
                if b in targeted_bar_set and 1 <= b <= len(tension_curve):
                    frac = (b - s_start) / float(max(1, span_len - 1)) if span_len > 1 else 0.5
                    val = round(max(0.05, min(0.98, new_tension + (frac - 0.5) * 0.10)), 3)
                    tension_curve[b - 1] = val

            # 2. Apply strictly scoped chord_map reharmonization when chords/harmony/bridge departure requested
            if want_chords or sec_type == "bridge":
                existing_cm = [dict(c) for c in (candidate.get("chord_map") or []) if isinstance(c, dict)]
                outside_cm = [c for c in existing_cm if not (s_start <= int(c.get("bar", 0) or 0) <= s_end)]
                inside_chords = [str(c.get("chord") or "") for c in existing_cm if s_start <= int(c.get("bar", 0) or 0) <= s_end]
                new_sec_cm = _build_contrasting_section_chords(
                    sec_type,
                    s_start,
                    s_end,
                    key=key_str,
                    mode=mode_str,
                    pack=genre_pack,
                    existing_chords=inside_chords,
                )
                merged_cm = sorted(outside_cm + new_sec_cm, key=lambda item: int(item["bar"]))
                candidate["chord_map"] = merged_cm
                chord_preview = " -> ".join(c["chord"] for c in new_sec_cm[:4])
                applied_changes.append(
                    f"Reharmonized {sec_name} (bars {s_start}-{s_end}) chords: {chord_preview}"
                )

        candidate["tension_curve"] = tension_curve

        # 3. Apply strictly scoped track mutations ONLY on targeted_track_indices
        patched_tracks_subset: List[Dict[str, Any]] = []
        for t_idx in targeted_track_indices:
            trk = tracks[t_idx]
            t_role = str(trk.get("role") or "").strip().lower()
            t_inst = str(trk.get("instrument") or t_role).strip()
            raw_density = trk.get("density")
            old_density = float(raw_density) if isinstance(raw_density, (int, float)) and not isinstance(raw_density, bool) else 0.65
            old_oct = trk.get("octave")

            if want_higher and t_role in ("lead", "keys", "strings", "pad"):
                base_oct = int(old_oct) if isinstance(old_oct, int) else (_ROLE_DEFAULT_OCTAVE.get(t_role) or 4)
                new_oct = min(6, base_oct + 1)
                new_density = round(min(0.92, max(old_density + 0.12, 0.72)), 3)
                trk["octave"] = new_oct
                trk["density"] = new_density
                trk["pattern_hint"] = "lifted_highlighted_hook"
                applied_changes.append(
                    f"Raised {t_role} ({t_inst}) octave {base_oct} -> {new_oct} and density {old_density:.2f} -> {new_density:.2f}"
                )
                raw_daw_actions.append({
                    "tool_name": "transpose_track_notes",
                    "params": {"track": t_inst, "semitones": 12},
                    "summary": f"Raise {t_inst} +12 st for lifted hook in {', '.join(repaired_sections[:2])}",
                })
                raw_daw_actions.append({
                    "tool_name": "scale_track_velocity",
                    "params": {"track": t_inst, "factor": 1.12},
                    "summary": f"Boost {t_inst} presence (+12%) in highlighted section(s)",
                })
            elif want_lower and t_role in ("lead", "keys", "bass", "strings", "pad"):
                base_oct = int(old_oct) if isinstance(old_oct, int) else (_ROLE_DEFAULT_OCTAVE.get(t_role) or 3)
                new_oct = max(2, base_oct - 1)
                trk["octave"] = new_oct
                trk["pattern_hint"] = "warm_lower_register"
                applied_changes.append(f"Lowered {t_role} ({t_inst}) octave {base_oct} -> {new_oct}")
                raw_daw_actions.append({
                    "tool_name": "transpose_track_notes",
                    "params": {"track": t_inst, "semitones": -12},
                    "summary": f"Lower {t_inst} -12 st for warmer register",
                })
            elif want_simpler and (t_role in ("drums", "keys", "lead", "pad", "strings") or not want_pocket):
                new_density = round(max(0.18, min(old_density - 0.18, old_density * 0.68)), 3)
                trk["density"] = new_density
                trk["pattern_hint"] = "sparse_clean_groove"
                applied_changes.append(
                    f"Simplified {t_role} ({t_inst}) density {old_density:.2f} -> {new_density:.2f}"
                )
                raw_daw_actions.append({
                    "tool_name": "scale_track_velocity",
                    "params": {"track": t_inst, "factor": 0.80},
                    "summary": f"Soften {t_inst} velocity (80%) for cleaner highlighted section",
                })
                raw_daw_actions.append({
                    "tool_name": "quantize_track_notes",
                    "params": {"track": t_inst, "grid_beats": 0.5, "strength": 0.80},
                    "summary": f"Simplify & tighten {t_inst} rhythmic grid",
                })
            elif want_pocket or t_role in ("bass", "drums"):
                new_density = round(min(0.92, max(old_density + 0.14, 0.70)), 3)
                trk["density"] = new_density
                trk["pattern_hint"] = "locked_syncopated_pocket"
                applied_changes.append(
                    f"Tightened {t_role} ({t_inst}) pocket: density {old_density:.2f} -> {new_density:.2f}"
                )
                raw_daw_actions.append({
                    "tool_name": "scale_track_velocity",
                    "params": {"track": t_inst, "factor": 1.14},
                    "summary": f"Boost {t_inst} pocket punch (+14%)",
                })
                raw_daw_actions.append({
                    "tool_name": "set_track_volume",
                    "params": {"track": t_inst, "delta_db": 2.0},
                    "summary": f"Lift {t_inst} +2.0 dB in mix pocket",
                })
            else:
                new_density = round(min(0.92, old_density + 0.10) if old_density < 0.78 else max(0.25, old_density - 0.12), 3)
                trk["density"] = new_density
                trk["pattern_hint"] = "critique_refined_phrasing"
                applied_changes.append(
                    f"Refined {t_role} ({t_inst}) phrasing: density {old_density:.2f} -> {new_density:.2f}"
                )
                raw_daw_actions.append({
                    "tool_name": "scale_track_velocity",
                    "params": {"track": t_inst, "factor": 1.08},
                    "summary": f"Refine {t_inst} expression in highlighted section(s)",
                })
            patched_tracks_subset.append(dict(trk))

        # Validate mutated ScorePlanV1 strictly against frozen schema
        validated_model = ScorePlanV1.model_validate(candidate)
        validated_plan_out = validated_model.to_schema_dict()

        # Re-evaluate VerifierDiagnosticV1 on the repaired plan
        _score, diags = evaluate_with_diagnostics(
            validated_plan_out,
            midi_path=midi_path,
            genre=eff_genre,
        )
        diag_out = diags[0].to_schema_dict()

        score_plan_patch = {
            "sections": patched_sections_subset,
            "tracks": patched_tracks_subset,
            "chord_map": [
                c for c in (validated_plan_out.get("chord_map") or [])
                if int(c.get("bar", 0) or 0) in targeted_bar_set
            ],
            "tension_curve": list(validated_plan_out.get("tension_curve") or []),
        }

        # Build 0-based [start_bar, end_bar) section_regenerator targets strictly for highlighted sections
        regen_track_names = [
            str(tracks[i].get("role") or tracks[i].get("instrument") or "")
            for i in targeted_track_indices
            if str(tracks[i].get("role") or tracks[i].get("instrument") or "").strip()
        ]
        for (_sec_idx, s_start, s_end, sec), br in zip(targeted_spans, repaired_bar_ranges):
            regen_targets.append({
                "start_bar": max(0, int(br[0]) - 1),
                "end_bar": max(int(br[0]), int(br[1])),
                "target_tracks": list(regen_track_names),
                "section": str(sec.get("name") or sec.get("type") or "Section"),
                "reason": opinion_text[:140] if opinion_text else f"Targeted repair for {sec.get('name') or sec.get('type')}",
            })
    else:
        # No score_plan supplied (e.g. direct JUCE session highlight critique): still emit concrete targeted DAW actions & regen targets
        repaired_sections = list(inferred_sections) if inferred_sections else ["Highlighted Section"]
        repaired_bar_ranges = [[a, b] for a, b in raw_ranges]
        repaired_tracks = list(raw_tracks) if raw_tracks else (list(target_roles) if target_roles else ["lead"])

        for trk_lbl in repaired_tracks[:4]:
            role_guess = _match_track_role_token(trk_lbl) or "lead"
            if want_higher and role_guess in ("lead", "keys", "strings", "pad"):
                raw_daw_actions.append({
                    "tool_name": "transpose_track_notes",
                    "params": {"track": trk_lbl, "semitones": 12},
                    "summary": f"Raise {trk_lbl} +12 st for lifted hook",
                })
                applied_changes.append(f"Queued +12 st melodic lift on {trk_lbl} for {', '.join(repaired_sections[:3])}")
            elif want_lower:
                raw_daw_actions.append({
                    "tool_name": "transpose_track_notes",
                    "params": {"track": trk_lbl, "semitones": -12},
                    "summary": f"Lower {trk_lbl} -12 st for deeper register",
                })
                applied_changes.append(f"Queued -12 st register drop on {trk_lbl} for {', '.join(repaired_sections[:3])}")
            elif want_simpler:
                raw_daw_actions.append({
                    "tool_name": "scale_track_velocity",
                    "params": {"track": trk_lbl, "factor": 0.80},
                    "summary": f"Simplify & soften {trk_lbl} velocity (80%)",
                })
                raw_daw_actions.append({
                    "tool_name": "quantize_track_notes",
                    "params": {"track": trk_lbl, "grid_beats": 0.5, "strength": 0.80},
                    "summary": f"Tighten {trk_lbl} rhythmic grid",
                })
                applied_changes.append(f"Simplified {trk_lbl} dynamics & grid for {', '.join(repaired_sections[:3])}")
            elif want_pocket or role_guess in ("bass", "drums"):
                raw_daw_actions.append({
                    "tool_name": "scale_track_velocity",
                    "params": {"track": trk_lbl, "factor": 1.14},
                    "summary": f"Boost {trk_lbl} pocket punch (+14%)",
                })
                raw_daw_actions.append({
                    "tool_name": "set_track_volume",
                    "params": {"track": trk_lbl, "delta_db": 2.0},
                    "summary": f"Lift {trk_lbl} +2.0 dB in mix pocket",
                })
                applied_changes.append(f"Boosted {trk_lbl} pocket & level for {', '.join(repaired_sections[:3])}")
            else:
                raw_daw_actions.append({
                    "tool_name": "scale_track_velocity",
                    "params": {"track": trk_lbl, "factor": 1.10},
                    "summary": f"Refine {trk_lbl} presence in highlighted section(s)",
                })
                applied_changes.append(f"Refined {trk_lbl} phrasing for {', '.join(repaired_sections[:3])}")

        for idx_r, (a, b) in enumerate(raw_ranges):
            sec_lbl = repaired_sections[idx_r] if idx_r < len(repaired_sections) else repaired_sections[0]
            regen_targets.append({
                "start_bar": max(0, a - 1),
                "end_bar": max(a, b),
                "target_tracks": list(repaired_tracks),
                "section": sec_lbl,
                "reason": opinion_text[:140] if opinion_text else f"Targeted repair for {sec_lbl}",
            })
        score_plan_patch = {
            "sections": [{"name": s} for s in repaired_sections],
            "tracks": [{"role": _match_track_role_token(t) or "lead", "instrument": t} for t in repaired_tracks],
        }

    # Strictly validate all DAW actions through DawToolExecutor validator (<= 16 actions)
    valid_daw_actions, _activities = validate_daw_actions(
        raw_daw_actions[:MAX_DAW_ACTIONS_PER_TURN],
        settings_store=settings_store,
        agency_mode=agency_mode,
        enabled_tool_ids=enabled_tool_ids,
    )

    summary = (
        f"Targeted repair applied {len(applied_changes)} change(s) to "
        f"{', '.join(repaired_sections[:4]) or 'selection'}"
        + (f" (tracks: {', '.join(repaired_tracks[:4])})" if repaired_tracks else "")
        + "."
    )

    return {
        "repaired": bool(applied_changes or valid_daw_actions or regen_targets),
        "genre_id": eff_genre,
        "repaired_sections": repaired_sections,
        "repaired_bar_ranges": repaired_bar_ranges,
        "repaired_tracks": repaired_tracks,
        "applied_changes": applied_changes,
        "daw_actions": valid_daw_actions,
        "regeneration_targets": regen_targets,
        "score_plan_patch": score_plan_patch,
        "score_plan": validated_plan_out,
        "diagnostic": diag_out,
        "summary": summary,
    }


__all__ = [
    "ProviderKindLiteral",
    "RsiFastLoopConfig",
    "MonotonicDecision",
    "WasmVerifierResult",
    "FastLoopResult",
    "SectionRegenerationPlan",
    "InDawRepairDispatch",
    "should_accept_repair",
    "run_wasm_custom_verifier",
    "repair_score_plan_from_diagnostic",
    "RsiFastLoopEngine",
    "build_in_daw_repair_dispatch",
    "dispatch_in_daw_repair",
    "repair_highlighted_sections",
]
