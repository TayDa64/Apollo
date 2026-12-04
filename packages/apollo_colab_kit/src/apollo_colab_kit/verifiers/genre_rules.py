"""Genre Rules DSL v2 + GenrePack v1 Enforced Validation & Diagnostic Faults.

Upgrades genre rules enforcement for Apollo Slice 4:
- Resolves ``GenrePackV1`` as the single source of truth via
  ``apollo_colab_kit.genre_packs.resolve_genre_pack``.
- Closes RLVR Loophole #1:
  - Unregistered / unknown genres cap at ``0.50`` instead of receiving a
    ``1.0`` free pass (``genre_pack_resolved=False``).
  - Missing ``mandatory_instruments`` emit ``RuleSeverity.ERROR`` hard-gate
    failures (``valid=False``) instead of soft ``-0.10 WARNING``s.
- Emits structured ``DiagnosticFaultV1`` / ``VerifierDiagnosticV1`` faults for
  Fast-Loop repair and RLVR auditing.
- Preserves full backward compatibility with ``GenreRulesEngine``,
  ``validate_generation``, ``repair_violations``, ``is_forbidden``, and
  ``get_mandatory_patterns``.
"""

from __future__ import annotations

import json
import logging
from dataclasses import dataclass, field
from enum import Enum
from pathlib import Path
from typing import Any, Dict, List, Mapping, Optional, Sequence, Set, Tuple

from ..genre_packs import normalize_genre_key, resolve_genre_pack
from ..schemas.genre_pack import GenreArchetypeV1, GenrePackV1
from ..schemas.rsi_records import (
    DiagnosticFaultV1,
    DiagnosticSeverityLiteral,
    VerifierDiagnosticV1,
)
from .instrument_roles import (
    INSTRUMENT_TO_ROLE as _INSTRUMENT_TO_ROLE,
    MANDATORY_EQUIVALENTS as _MANDATORY_EQUIVALENTS,
    find_unsatisfied_mandatory,
)

logger = logging.getLogger(__name__)

UNKNOWN_GENRE_SCORE_CAP = 0.50


# =============================================================================
# RULE SEVERITY & TYPES
# =============================================================================


class RuleSeverity(Enum):
    """Severity level for rule violations."""

    ERROR = "error"       # Must not happen, blocks generation / fails hard gate
    WARNING = "warning"   # Strongly discouraged, auto-repair available
    INFO = "info"         # Suggestion only, logged but allowed


class PatternType(Enum):
    """Types of musical pattern constraints."""

    DRUM = "drum"
    BASS = "bass"
    MELODIC = "melodic"
    RHYTHMIC = "rhythmic"
    HARMONIC = "harmonic"
    TEXTURE = "texture"


class MixRuleType(Enum):
    """Types of mix/mastering rules."""

    DYNAMICS = "dynamics"
    SPECTRAL = "spectral"
    STEREO = "stereo"
    LOUDNESS = "loudness"


# =============================================================================
# PATTERN SPECIFICATION DATA STRUCTURES
# =============================================================================


@dataclass
class PatternSpec:
    """Specification for a mandatory or recommended pattern."""

    name: str
    type: PatternType
    description: str

    beats: List[float] = field(default_factory=list)
    velocity_range: Tuple[int, int] = (60, 127)
    swing_percent: float = 0.0
    density: str = "8th"

    section_types: List[str] = field(default_factory=list)
    min_bars: int = 1

    @classmethod
    def from_dict(cls, name: str, data: Dict[str, Any]) -> "PatternSpec":
        vr = data.get("velocity_range", [60, 127])
        return cls(
            name=name,
            type=PatternType(data.get("type", "drum")),
            description=data.get("description", ""),
            beats=list(data.get("beats", [])),
            velocity_range=(int(vr[0]), int(vr[1])),
            swing_percent=float(data.get("swing_percent", 0.0)),
            density=str(data.get("density", "8th")),
            section_types=list(data.get("section_types", [])),
            min_bars=int(data.get("min_bars", 1)),
        )

    def to_dict(self) -> Dict[str, Any]:
        return {
            "name": self.name,
            "type": self.type.value,
            "description": self.description,
            "beats": self.beats,
            "velocity_range": list(self.velocity_range),
            "swing_percent": self.swing_percent,
            "density": self.density,
            "section_types": self.section_types,
            "min_bars": self.min_bars,
        }


@dataclass
class ForbiddenSignature:
    """A combination or pattern that must NOT appear in a genre."""

    id: str
    description: str
    severity: RuleSeverity

    elements: List[str] = field(default_factory=list)
    patterns: List[str] = field(default_factory=list)
    combinations: List[List[str]] = field(default_factory=list)

    replacement: Optional[str] = None
    repair_action: str = "remove"

    @classmethod
    def from_dict(cls, sig_id: str, data: Dict[str, Any]) -> "ForbiddenSignature":
        severity_str = data.get("severity", "warning")
        try:
            severity = RuleSeverity(severity_str)
        except ValueError:
            severity = RuleSeverity.WARNING

        return cls(
            id=sig_id,
            description=data.get("description", ""),
            severity=severity,
            elements=list(data.get("elements", [])),
            patterns=list(data.get("patterns", [])),
            combinations=list(data.get("combinations", [])),
            replacement=data.get("replacement"),
            repair_action=str(data.get("repair_action", "remove")),
        )

    def to_dict(self) -> Dict[str, Any]:
        return {
            "id": self.id,
            "description": self.description,
            "severity": self.severity.value,
            "elements": self.elements,
            "patterns": self.patterns,
            "combinations": self.combinations,
            "replacement": self.replacement,
            "repair_action": self.repair_action,
        }


@dataclass
class MixRule:
    """Mix/mastering guardrail for a genre."""

    id: str
    type: MixRuleType
    description: str

    allowed_fx: List[str] = field(default_factory=list)
    forbidden_fx: List[str] = field(default_factory=list)

    max_brightness: float = 1.0
    min_warmth: float = 0.0
    max_sub_bass: float = 1.0

    min_dynamic_range_db: float = 0.0
    max_peak_db: float = 0.0
    allow_hard_clip: bool = False

    @classmethod
    def from_dict(cls, rule_id: str, data: Dict[str, Any]) -> "MixRule":
        mix_type_str = data.get("type", "dynamics")
        try:
            mix_type = MixRuleType(mix_type_str)
        except ValueError:
            mix_type = MixRuleType.DYNAMICS

        return cls(
            id=rule_id,
            type=mix_type,
            description=data.get("description", ""),
            allowed_fx=list(data.get("allowed_fx", [])),
            forbidden_fx=list(data.get("forbidden_fx", [])),
            max_brightness=float(data.get("max_brightness", 1.0)),
            min_warmth=float(data.get("min_warmth", 0.0)),
            max_sub_bass=float(data.get("max_sub_bass", 1.0)),
            min_dynamic_range_db=float(data.get("min_dynamic_range_db", 0.0)),
            max_peak_db=float(data.get("max_peak_db", 0.0)),
            allow_hard_clip=bool(data.get("allow_hard_clip", False)),
        )

    def to_dict(self) -> Dict[str, Any]:
        return {
            "id": self.id,
            "type": self.type.value,
            "description": self.description,
            "allowed_fx": self.allowed_fx,
            "forbidden_fx": self.forbidden_fx,
            "max_brightness": self.max_brightness,
            "min_warmth": self.min_warmth,
            "max_sub_bass": self.max_sub_bass,
            "min_dynamic_range_db": self.min_dynamic_range_db,
            "max_peak_db": self.max_peak_db,
            "allow_hard_clip": self.allow_hard_clip,
        }


@dataclass
class GenreRuleset:
    """Complete ruleset for a single genre."""

    genre: str
    version: str = "1.0.0"

    mandatory_patterns: Dict[str, PatternSpec] = field(default_factory=dict)
    forbidden_signatures: Dict[str, ForbiddenSignature] = field(default_factory=dict)
    mix_rules: Dict[str, MixRule] = field(default_factory=dict)
    mandatory_instruments: List[str] = field(default_factory=list)
    mandatory_roles: List[str] = field(default_factory=list)
    requires_drums: bool = True
    require_mandatory_instruments: bool = True
    role_allowed_instruments: Dict[str, List[str]] = field(default_factory=dict)
    _source_pack: Optional[GenrePackV1] = field(default=None, repr=False)
    _source_archetype: Optional[GenreArchetypeV1] = field(default=None, repr=False)

    _forbidden_elements: Set[str] = field(default_factory=set)

    def __post_init__(self) -> None:
        self._forbidden_elements = set()
        for sig in self.forbidden_signatures.values():
            self._forbidden_elements.update(e.lower() for e in sig.elements)

    @classmethod
    def from_dict(cls, genre: str, data: Dict[str, Any]) -> "GenreRuleset":
        ruleset = cls(
            genre=genre,
            version=str(data.get("version", "1.0.0")),
            mandatory_instruments=list(data.get("mandatory_instruments", [])),
            mandatory_roles=list(data.get("mandatory_roles", [])),
            requires_drums=bool(data.get("requires_drums", True)),
            require_mandatory_instruments=bool(data.get("require_mandatory_instruments", True)),
        )

        for name, pattern_data in data.get("mandatory_patterns", {}).items():
            ruleset.mandatory_patterns[name] = PatternSpec.from_dict(name, pattern_data)

        for sig_id, sig_data in data.get("forbidden_signatures", {}).items():
            ruleset.forbidden_signatures[sig_id] = ForbiddenSignature.from_dict(sig_id, sig_data)

        for rule_id, rule_data in data.get("mix_rules", {}).items():
            ruleset.mix_rules[rule_id] = MixRule.from_dict(rule_id, rule_data)

        ruleset.__post_init__()
        return ruleset

    @classmethod
    def from_genre_pack(
        cls,
        pack: GenrePackV1,
        *,
        legacy_defaults: Optional[Dict[str, Any]] = None,
        archetype: Optional[GenreArchetypeV1] = None,
    ) -> "GenreRuleset":
        """Build an enforced ``GenreRuleset`` directly from a resolved ``GenrePackV1``."""
        valid_arch = (
            archetype
            if (
                archetype is not None
                and normalize_genre_key(archetype.genre_id) == normalize_genre_key(pack.id)
            )
            else None
        )
        role_allowed: Dict[str, List[str]] = {
            role.lower(): [
                x.strip().lower()
                for x in ([spec.default_instrument, *spec.allowed_instruments])
                if x.strip()
            ]
            for role, spec in pack.roles.role_specs.items()
        }
        if valid_arch is not None:
            for a_role, a_inst in valid_arch.role_instruments.items():
                r_key = a_role.strip().lower()
                i_tok = a_inst.strip().lower()
                if r_key and i_tok:
                    bucket = role_allowed.setdefault(r_key, [])
                    if i_tok not in bucket:
                        bucket.append(i_tok)

        ruleset = cls(
            genre=pack.id,
            version=pack.version,
            mandatory_instruments=[i.strip().lower() for i in pack.roles.mandatory_instruments if i.strip()],
            mandatory_roles=[r.strip().lower() for r in pack.roles.mandatory_roles if r.strip()],
            requires_drums=bool(pack.roles.requires_drums and pack.verifiers.hard_invariants.require_drums),
            require_mandatory_instruments=bool(pack.verifiers.hard_invariants.require_mandatory_instruments),
            role_allowed_instruments=role_allowed,
            _source_pack=pack,
            _source_archetype=valid_arch,
        )

        # Build replacement hint lookup from legacy rules (preserves auto-repair swaps like 808_distorted -> clean_sine_bass)
        legacy_replacements: Dict[str, Tuple[str, str]] = {}
        if legacy_defaults:
            for _sid, sdata in legacy_defaults.get("forbidden_signatures", {}).items():
                repl = sdata.get("replacement")
                action = str(sdata.get("repair_action", "remove"))
                if repl:
                    for elem in sdata.get("elements", []):
                        legacy_replacements[str(elem).lower()] = (action, str(repl))

        # 1. Explicit forbidden signatures from GenrePackV1
        covered_elements: Set[str] = set()
        for sig in pack.roles.forbidden_signatures:
            try:
                sev = RuleSeverity(sig.severity)
            except ValueError:
                sev = RuleSeverity.ERROR
            elems = [e.strip().lower() for e in sig.elements if e.strip()]
            covered_elements.update(elems)
            # If the signature specifies no replacement and groups elements where a legacy
            # replacement exists, split element-specific replacement rules cleanly for repair.
            if sig.replacement is None and any(e in legacy_replacements for e in elems):
                rem_elems = [e for e in elems if e not in legacy_replacements]
                if rem_elems or sig.patterns:
                    ruleset.forbidden_signatures[sig.id] = ForbiddenSignature(
                        id=sig.id,
                        description=sig.description or f"Forbidden signature {sig.id} in {pack.id}",
                        severity=sev,
                        elements=rem_elems,
                        patterns=[p.strip().lower() for p in sig.patterns if p.strip()],
                        replacement=None,
                        repair_action=sig.repair_action,
                    )
                for e in elems:
                    if e in legacy_replacements:
                        act, repl = legacy_replacements[e]
                        sub_id = f"{sig.id}__{e}"
                        ruleset.forbidden_signatures[sub_id] = ForbiddenSignature(
                            id=sub_id,
                            description=sig.description or f"Forbidden element '{e}' in {pack.id}",
                            severity=sev,
                            elements=[e],
                            replacement=repl,
                            repair_action=act,
                        )
            else:
                ruleset.forbidden_signatures[sig.id] = ForbiddenSignature(
                    id=sig.id,
                    description=sig.description or f"Forbidden signature {sig.id} in {pack.id}",
                    severity=sev,
                    elements=elems,
                    patterns=[p.strip().lower() for p in sig.patterns if p.strip()],
                    replacement=sig.replacement,
                    repair_action=sig.repair_action,
                )

        # 2. Pack-level forbidden_instruments & forbidden_drums not already covered
        extra_forbidden = [
            e.strip().lower()
            for e in (*pack.roles.forbidden_instruments, *pack.roles.forbidden_drums)
            if e.strip() and e.strip().lower() not in covered_elements
        ]
        if extra_forbidden:
            # Separate items that have legacy replacement suggestions
            plain_remove: List[str] = []
            for elem in dict.fromkeys(extra_forbidden):
                if elem in legacy_replacements:
                    act, repl = legacy_replacements[elem]
                    ruleset.forbidden_signatures[f"pack_forbidden_{elem}"] = ForbiddenSignature(
                        id=f"pack_forbidden_{elem}",
                        description=f"'{elem}' is forbidden in {pack.display_name}",
                        severity=RuleSeverity.ERROR,
                        elements=[elem],
                        replacement=repl,
                        repair_action=act,
                    )
                else:
                    plain_remove.append(elem)
            if plain_remove:
                ruleset.forbidden_signatures["pack_forbidden_elements"] = ForbiddenSignature(
                    id="pack_forbidden_elements",
                    description=f"Forbidden instruments/drums for {pack.display_name}",
                    severity=RuleSeverity.ERROR,
                    elements=plain_remove,
                    repair_action="remove",
                )

        # 3. Mandatory timelines -> PatternSpecs
        for tl in pack.rhythm.timelines:
            if tl.mandatory:
                ptype = PatternType.BASS if tl.role == "bass" else PatternType.DRUM
                ruleset.mandatory_patterns[tl.name] = PatternSpec(
                    name=tl.name,
                    type=ptype,
                    description=f"Mandatory {pack.id} timeline '{tl.name}' ({tl.role})",
                    beats=list(pack.rhythm.backbeat_beats),
                    swing_percent=pack.rhythm.default_swing,
                    density=pack.rhythm.hihat_density,
                )

        # 4. Mix targets -> MixRule
        mt = pack.form.mix_targets
        ruleset.mix_rules[f"{pack.id}_spectral"] = MixRule(
            id=f"{pack.id}_spectral",
            type=MixRuleType.SPECTRAL,
            description=f"Spectral targets for {pack.display_name}",
            allowed_fx=list(mt.allowed_fx),
            forbidden_fx=list(mt.forbidden_fx),
            max_brightness=float(mt.brightness_range[1]),
            min_warmth=float(mt.warmth_range[0]),
            max_sub_bass=float(mt.sub_bass_presence[1]),
            min_dynamic_range_db=float(mt.min_dynamic_range_db),
        )

        ruleset.__post_init__()
        return ruleset

    def to_dict(self) -> Dict[str, Any]:
        return {
            "genre": self.genre,
            "version": self.version,
            "mandatory_instruments": list(self.mandatory_instruments),
            "mandatory_roles": list(self.mandatory_roles),
            "requires_drums": self.requires_drums,
            "mandatory_patterns": {k: v.to_dict() for k, v in self.mandatory_patterns.items()},
            "forbidden_signatures": {k: v.to_dict() for k, v in self.forbidden_signatures.items()},
            "mix_rules": {k: v.to_dict() for k, v in self.mix_rules.items()},
        }


# =============================================================================
# VALIDATION RESULT DATA STRUCTURES
# =============================================================================


@dataclass
class RuleViolation:
    """A single rule violation found during validation."""

    rule_id: str
    rule_type: str  # "forbidden_signature", "missing_mandatory", "mix_rule", "unregistered_genre"
    severity: RuleSeverity
    message: str
    elements_involved: List[str]
    repair_suggestion: Optional[str] = None
    auto_repaired: bool = False


@dataclass
class ValidationResult:
    """Complete validation result for a generation request."""

    genre: str
    valid: bool

    violations: List[RuleViolation] = field(default_factory=list)
    warnings: List[str] = field(default_factory=list)
    repairs_applied: List[Dict[str, Any]] = field(default_factory=list)

    forbidden_used: List[str] = field(default_factory=list)
    mandatory_missing: List[str] = field(default_factory=list)
    mix_violations: List[str] = field(default_factory=list)

    rule_decisions: List[Dict[str, Any]] = field(default_factory=list)

    # Slice 4 additions
    genre_pack_resolved: bool = True
    score_cap: float = 1.0
    diagnostic_faults: List[DiagnosticFaultV1] = field(default_factory=list)

    def compute_score(self) -> float:
        """Compute bounded ``[0.0, score_cap]`` deterministic genre-rules score."""
        score = 1.0
        for violation in self.violations:
            if violation.severity == RuleSeverity.ERROR:
                score -= 0.40
            elif violation.severity == RuleSeverity.WARNING:
                score -= 0.10
            else:
                score -= 0.03
        return round(max(0.0, min(self.score_cap, score)), 6)

    def to_verifier_diagnostic(
        self,
        *,
        composite_reward: Optional[float] = None,
        plan_id: Optional[str] = None,
    ) -> VerifierDiagnosticV1:
        """Build a strict ``VerifierDiagnosticV1`` (``apollo_diag_v1``) payload."""
        score = self.compute_score() if composite_reward is None else max(0.0, min(1.0, float(composite_reward)))
        repair_hints = [
            v.repair_suggestion
            for v in self.violations
            if v.repair_suggestion
        ]
        return VerifierDiagnosticV1(
            genre_id=self.genre or "unknown",
            genre_pack_resolved=self.genre_pack_resolved,
            hard_gate_passed=self.valid and self.genre_pack_resolved,
            composite_reward=round(score, 6),
            hard_gates={
                "genre_pack_resolved": self.genre_pack_resolved,
                "zero_error_forbidden": not any(
                    v.rule_type == "forbidden_signature" and v.severity == RuleSeverity.ERROR
                    for v in self.violations
                ),
                "mandatory_instruments_present": not any(
                    v.rule_type == "missing_mandatory" and v.severity == RuleSeverity.ERROR
                    for v in self.violations
                ),
            },
            metric_scores={"genre_rules": self.compute_score()},
            raw_metrics={
                "error_violations": float(sum(1 for v in self.violations if v.severity == RuleSeverity.ERROR)),
                "warning_violations": float(sum(1 for v in self.violations if v.severity == RuleSeverity.WARNING)),
                "mandatory_missing_count": float(len(self.mandatory_missing)),
            },
            faults=list(self.diagnostic_faults),
            repair_hints=repair_hints,
            plan_id=plan_id,
        )

    def to_dict(self) -> Dict[str, Any]:
        return {
            "genre": self.genre,
            "valid": self.valid,
            "genre_pack_resolved": self.genre_pack_resolved,
            "score_cap": self.score_cap,
            "violations": [
                {
                    "rule_id": v.rule_id,
                    "rule_type": v.rule_type,
                    "severity": v.severity.value,
                    "message": v.message,
                    "elements": v.elements_involved,
                    "repair": v.repair_suggestion,
                    "auto_repaired": v.auto_repaired,
                }
                for v in self.violations
            ],
            "warnings": self.warnings,
            "repairs_applied": self.repairs_applied,
            "forbidden_used": self.forbidden_used,
            "mandatory_missing": self.mandatory_missing,
            "mix_violations": self.mix_violations,
            "rule_decisions": self.rule_decisions,
            "diagnostic_faults": [f.model_dump(mode="json") for f in self.diagnostic_faults],
        }


# =============================================================================
# LEGACY DEFAULT GENRE RULES (Retained for backwards compatibility & repair hints)
# =============================================================================

DEFAULT_GENRE_RULES: Dict[str, Dict[str, Any]] = {
    "trap": {
        "version": "1.0.0",
        "mandatory_patterns": {
            "trap_half_time_snare": {
                "type": "drum",
                "description": "Snare on beat 3 (half-time feel)",
                "beats": [3.0],
                "velocity_range": [90, 127],
                "section_types": ["verse", "chorus", "drop"],
            },
            "trap_808_presence": {
                "type": "bass",
                "description": "808 bass must be present",
                "density": "sustain",
            },
            "trap_hihat_16th": {
                "type": "drum",
                "description": "Dense 16th note hi-hats",
                "density": "16th",
                "section_types": ["verse", "chorus", "drop"],
            },
        },
        "forbidden_signatures": {
            "no_boom_bap_swing": {
                "description": "Boom bap swing pattern doesn't fit trap",
                "severity": "warning",
                "patterns": ["boom_bap_swing"],
                "replacement": "straight_16th",
                "repair_action": "replace",
            }
        },
        "mix_rules": {
            "trap_808_presence": {
                "type": "spectral",
                "description": "Strong sub-bass presence required",
                "max_sub_bass": 1.0,
                "min_warmth": 0.3,
            },
            "trap_allow_softclip": {
                "type": "dynamics",
                "description": "Soft clipping allowed on master",
                "allowed_fx": ["soft_clip", "saturation"],
                "allow_hard_clip": False,
            },
        },
    },
    "trap_soul": {
        "version": "1.0.0",
        "mandatory_patterns": {
            "trapsoul_smooth_hihat": {
                "type": "drum",
                "description": "Clean 8th note hi-hats, not dense 16ths",
                "density": "8th",
                "swing_percent": 0.08,
            },
            "trapsoul_rhodes_chords": {
                "type": "melodic",
                "description": "Rhodes or piano chords for warmth",
            },
        },
        "forbidden_signatures": {
            "no_trap_hihat_rolls": {
                "description": "Trap-style hi-hat rolls break the smooth vibe",
                "severity": "error",
                "elements": ["hihat_roll", "hihat_triplet_roll"],
                "patterns": ["trap_hihat_16th"],
                "replacement": "standard_8th_hihat",
                "repair_action": "replace",
            },
            "no_aggressive_808": {
                "description": "Distorted 808s too harsh for trap soul",
                "severity": "warning",
                "elements": ["808_distorted", "808_aggressive"],
                "replacement": "808_clean",
                "repair_action": "replace",
            },
        },
        "mix_rules": {
            "trapsoul_warmth": {
                "type": "spectral",
                "description": "Warm, smooth character required",
                "min_warmth": 0.6,
                "max_brightness": 0.6,
            }
        },
    },
    "boom_bap": {
        "version": "1.0.0",
        "mandatory_patterns": {
            "boom_bap_kick_placement": {
                "type": "drum",
                "description": "Classic boom bap kick pattern",
                "beats": [1.0, 2.5, 3.0],
                "swing_percent": 0.10,
            },
            "boom_bap_snare_backbeat": {
                "type": "drum",
                "description": "Snare on 2 and 4 (backbeat)",
                "beats": [2.0, 4.0],
                "velocity_range": [85, 110],
            },
            "boom_bap_mpc_swing": {
                "type": "rhythmic",
                "description": "MPC-style swing feel",
                "swing_percent": 0.10,
            },
        },
        "forbidden_signatures": {
            "no_808_glide": {
                "description": "808 glides/slides are not authentic boom bap",
                "severity": "error",
                "elements": ["808_glide", "808_slide", "808_portamento"],
                "replacement": "bass_staccato",
                "repair_action": "replace",
            },
            "no_trap_hihat_rolls": {
                "description": "Dense trap rolls break the classic feel",
                "severity": "error",
                "elements": ["hihat_roll", "hihat_triplet_roll"],
                "patterns": ["trap_hihat_16th"],
                "repair_action": "remove",
            },
            "no_half_time_snare": {
                "description": "Boom bap uses full backbeat, not half-time",
                "severity": "warning",
                "patterns": ["half_time_snare"],
                "replacement": "backbeat_snare",
                "repair_action": "replace",
            },
        },
        "mix_rules": {
            "boom_bap_warmth": {
                "type": "spectral",
                "description": "Warm, vinyl character",
                "min_warmth": 0.65,
                "max_brightness": 0.55,
            },
            "boom_bap_dynamics": {
                "type": "dynamics",
                "description": "SP-1200 style compression, not modern brickwall",
                "forbidden_fx": ["brickwall_limiter", "multiband_limit"],
                "allowed_fx": ["tape_saturation", "sp1200_crunch", "light_compression"],
                "min_dynamic_range_db": 6.0,
            },
        },
    },
    "g_funk": {
        "version": "1.0.0",
        "mandatory_patterns": {
            "gfunk_swing_hihat": {
                "type": "drum",
                "description": "Swung 8th note hi-hats",
                "density": "8th",
                "swing_percent": 0.15,
            },
            "gfunk_synth_lead": {
                "type": "melodic",
                "description": "Portamento synth lead characteristic of G-Funk",
            },
            "gfunk_funk_bass": {
                "type": "bass",
                "description": "Funk-style bass (not 808)",
            },
        },
        "forbidden_signatures": {
            "no_trap_hihat_rolls": {
                "description": "Trap hi-hat patterns break the funk groove",
                "severity": "error",
                "elements": ["hihat_roll", "hihat_triplet_roll"],
                "patterns": ["trap_hihat_16th"],
                "repair_action": "remove",
            },
            "no_distorted_808": {
                "description": "Distorted 808s not authentic G-Funk",
                "severity": "error",
                "elements": ["808_distorted", "808_aggressive", "808_trap"],
                "replacement": "clean_sine_bass",
                "repair_action": "replace",
            },
            "no_trap_snare": {
                "description": "Trap snares don't fit G-Funk aesthetic",
                "severity": "warning",
                "elements": ["trap_snare", "snap_snare"],
                "replacement": "funk_snare",
                "repair_action": "replace",
            },
        },
        "mix_rules": {
            "gfunk_warmth": {
                "type": "spectral",
                "description": "Warm, vintage character",
                "min_warmth": 0.7,
                "max_brightness": 0.65,
            },
            "gfunk_stereo": {
                "type": "stereo",
                "description": "Wide stereo image for synths",
                "allowed_fx": ["stereo_width", "phaser", "chorus"],
            },
        },
    },
    "lofi": {
        "version": "1.0.0",
        "mandatory_patterns": {
            "lofi_swing": {
                "type": "rhythmic",
                "description": "Lazy swing feel",
                "swing_percent": 0.12,
            },
            "lofi_dusty_texture": {
                "type": "texture",
                "description": "Vinyl crackle or tape noise required",
            },
        },
        "forbidden_signatures": {
            "no_trap_elements": {
                "description": "Dense trap patterns break the chill vibe",
                "severity": "error",
                "elements": ["hihat_roll", "hihat_triplet_roll", "trap_snare"],
                "patterns": ["trap_hihat_16th"],
                "repair_action": "remove",
            },
            "no_bright_synths": {
                "description": "Bright/harsh synths don't fit lo-fi aesthetic",
                "severity": "warning",
                "elements": ["synth_lead_bright", "supersaw"],
                "replacement": "rhodes",
                "repair_action": "replace",
            },
        },
        "mix_rules": {
            "lofi_no_brickwall": {
                "type": "dynamics",
                "description": "No harsh limiting - preserve dynamics",
                "forbidden_fx": ["brickwall_limiter", "multiband_limit"],
                "allowed_fx": ["tape_saturation", "light_compression", "vinyl_crackle"],
                "min_dynamic_range_db": 8.0,
            },
            "lofi_character": {
                "type": "spectral",
                "description": "Warm, dark, filtered character",
                "min_warmth": 0.8,
                "max_brightness": 0.4,
            },
        },
    },
    "house": {
        "version": "1.0.0",
        "mandatory_patterns": {
            "house_four_on_floor": {
                "type": "drum",
                "description": "4-on-the-floor kick pattern",
                "beats": [1.0, 2.0, 3.0, 4.0],
                "velocity_range": [100, 120],
            },
            "house_offbeat_hihat": {
                "type": "drum",
                "description": "Hi-hats on offbeats",
                "beats": [1.5, 2.5, 3.5, 4.5],
                "density": "8th_offbeat",
            },
            "house_clap_backbeat": {
                "type": "drum",
                "description": "Clap on 2 and 4",
                "beats": [2.0, 4.0],
            },
        },
        "forbidden_signatures": {
            "no_trap_elements": {
                "description": "Trap elements break the 4/4 groove",
                "severity": "error",
                "elements": ["808_trap", "trap_snare", "hihat_roll"],
                "repair_action": "remove",
            },
            "no_half_time": {
                "description": "Half-time feel breaks house energy",
                "severity": "error",
                "patterns": ["half_time_snare", "trap_half_time"],
                "repair_action": "remove",
            },
        },
        "mix_rules": {
            "house_sidechain": {
                "type": "dynamics",
                "description": "Sidechain compression for pumping effect",
                "allowed_fx": ["sidechain_duck", "sidechain_compression"],
            },
            "house_brightness": {
                "type": "spectral",
                "description": "Bright, energetic character",
                "max_brightness": 0.8,
            },
        },
    },
    "drill": {
        "version": "1.0.0",
        "mandatory_patterns": {
            "drill_808_slides": {
                "type": "bass",
                "description": "808 slides are characteristic of drill",
            },
            "drill_half_time_snare": {
                "type": "drum",
                "description": "Half-time snare pattern",
                "beats": [3.0],
            },
        },
        "forbidden_signatures": {},
        "mix_rules": {
            "drill_sub_bass": {
                "type": "spectral",
                "description": "Heavy sub-bass presence",
                "max_sub_bass": 1.0,
            },
            "drill_dark": {
                "type": "spectral",
                "description": "Dark, aggressive character",
                "max_brightness": 0.5,
            },
        },
    },
    "rnb": {
        "version": "1.0.0",
        "mandatory_patterns": {
            "rnb_smooth_groove": {
                "type": "rhythmic",
                "description": "Smooth, laid-back groove",
                "swing_percent": 0.08,
            }
        },
        "forbidden_signatures": {
            "no_dense_hihats": {
                "description": "Dense hi-hat patterns break the smooth vibe",
                "severity": "warning",
                "patterns": ["trap_hihat_16th"],
                "repair_action": "remove",
            },
            "no_distorted_808": {
                "description": "Distorted bass too harsh for R&B",
                "severity": "warning",
                "elements": ["808_distorted"],
                "replacement": "clean_bass",
                "repair_action": "replace",
            },
        },
        "mix_rules": {
            "rnb_warmth": {
                "type": "spectral",
                "description": "Warm, smooth character",
                "min_warmth": 0.75,
            }
        },
    },
    "ethiopian_traditional": {
        "version": "1.0.0",
        "mandatory_patterns": {
            "ethiopian_kebero": {
                "type": "drum",
                "description": "Kebero drum patterns required",
            },
            "ethiopian_pentatonic": {
                "type": "harmonic",
                "description": "Ethiopian pentatonic modes (tizita, bati, etc.)",
            },
        },
        "forbidden_signatures": {
            "no_808": {
                "description": "808 bass not authentic for traditional Ethiopian",
                "severity": "error",
                "elements": ["808", "808_distorted", "808_clean"],
                "repair_action": "remove",
            },
            "no_synth_leads": {
                "description": "Modern synth leads break traditional feel",
                "severity": "warning",
                "elements": ["synth_lead", "synth_lead_bright"],
                "repair_action": "remove",
            },
        },
        "mix_rules": {
            "ethiopian_natural": {
                "type": "spectral",
                "description": "Natural, acoustic character",
                "min_warmth": 0.7,
            }
        },
    },
    "eskista": {
        "version": "1.0.0",
        "mandatory_patterns": {
            "eskista_pulse": {
                "type": "rhythmic",
                "description": "Characteristic eskista dance rhythm",
            }
        },
        "forbidden_signatures": {
            "no_808": {
                "description": "808 not authentic for eskista",
                "severity": "error",
                "elements": ["808", "808_distorted"],
                "repair_action": "remove",
            }
        },
        "mix_rules": {},
    },
}


# =============================================================================
# GENRE RULES ENGINE
# =============================================================================


class GenreRulesEngine:
    """Engine for validating and enforcing ``GenrePack v1`` + legacy genre rules."""

    def __init__(
        self,
        rules_path: Optional[Path] = None,
        *,
        search_dirs: Optional[Sequence[Path]] = None,
    ) -> None:
        self._rules_path = rules_path
        self._search_dirs = search_dirs
        self._custom_rulesets: Dict[str, GenreRuleset] = {}
        self._legacy_rulesets: Dict[str, GenreRuleset] = {}
        self._pack_cache: Dict[str, GenreRuleset] = {}
        self._load_rules()

    def _load_rules(self) -> None:
        """Load built-in legacy defaults and optional custom JSON rules."""
        for genre, data in DEFAULT_GENRE_RULES.items():
            self._legacy_rulesets[genre] = GenreRuleset.from_dict(genre, data)

        if self._rules_path and self._rules_path.exists():
            try:
                with open(self._rules_path, "r", encoding="utf-8") as f:
                    custom_rules = json.load(f)
                for genre, data in custom_rules.get("genres", {}).items():
                    self._custom_rulesets[normalize_genre_key(genre)] = GenreRuleset.from_dict(genre, data)
                logger.info("Loaded custom genre rules from %s", self._rules_path)
            except Exception as e:
                logger.warning("Failed to load custom rules: %s", e)

    def _resolve_pack(self, genre: str) -> Optional[GenrePackV1]:
        norm = normalize_genre_key(genre)
        if not norm:
            return None
        try:
            return resolve_genre_pack(norm, search_dirs=self._search_dirs)
        except Exception as exc:
            logger.debug("GenrePack resolution failed for %r: %s", genre, exc)
            return None

    def _resolve_ruleset(
        self,
        genre: str,
        *,
        genre_pack: Optional[GenrePackV1] = None,
        archetype: Optional[GenreArchetypeV1] = None,
    ) -> Tuple[Optional[GenreRuleset], bool]:
        """Resolve ``(ruleset, is_registered_pack)`` for *genre*."""
        norm = normalize_genre_key(genre)
        if not norm:
            return (None, False)

        if norm in self._custom_rulesets:
            return (self._custom_rulesets[norm], True)

        pack = genre_pack if genre_pack is not None else self._resolve_pack(norm)
        if pack is not None:
            valid_arch = (
                archetype
                if (
                    archetype is not None
                    and normalize_genre_key(archetype.genre_id) == normalize_genre_key(pack.id)
                )
                else None
            )
            arch_key = valid_arch.id if valid_arch is not None else ""
            cache_key = f"{pack.id}@{pack.version}:{arch_key}"
            if cache_key not in self._pack_cache:
                legacy = DEFAULT_GENRE_RULES.get(pack.id) or DEFAULT_GENRE_RULES.get(norm)
                self._pack_cache[cache_key] = GenreRuleset.from_genre_pack(
                    pack,
                    legacy_defaults=legacy,
                    archetype=valid_arch,
                )
            return (self._pack_cache[cache_key], True)

        # Fallback to legacy ruleset ONLY if explicitly present in DEFAULT_GENRE_RULES
        if norm in self._legacy_rulesets:
            return (self._legacy_rulesets[norm], True)

        return (None, False)

    # =========================================================================
    # PUBLIC API - Validation
    # =========================================================================

    def validate_elements(
        self,
        genre: str,
        instruments: List[str],
        drum_elements: List[str],
        patterns_used: Optional[List[str]] = None,
        *,
        genre_pack: Optional[GenrePackV1] = None,
        roles_present: Optional[Sequence[str]] = None,
        tracks: Optional[Sequence[Mapping[str, Any]]] = None,
        archetype: Optional[GenreArchetypeV1] = None,
    ) -> ValidationResult:
        """Validate instrument and drum choices against ``GenrePack v1`` rules.

        Closes Loophole #1:
        - Unregistered / unknown genres set ``genre_pack_resolved=False`` and
          ``score_cap=0.50`` with a structured ``DiagnosticFaultV1`` fault.
        - Missing ``mandatory_instruments`` emit ``RuleSeverity.ERROR`` and set
          ``valid=False`` (hard-gate failure), with structured ``DiagnosticFaultV1``.
        """
        norm_genre = normalize_genre_key(genre) or str(genre or "").strip().lower()
        result = ValidationResult(genre=norm_genre or "unknown", valid=True)

        ruleset, resolved = self._resolve_ruleset(
            genre,
            genre_pack=genre_pack,
            archetype=archetype,
        )
        if not resolved or ruleset is None:
            result.genre_pack_resolved = False
            result.score_cap = UNKNOWN_GENRE_SCORE_CAP
            msg = f"Unregistered/unknown genre '{genre}': capped at {UNKNOWN_GENRE_SCORE_CAP:.2f} (no GenrePack v1 found)"
            result.warnings.append(msg)
            result.rule_decisions.append({"type": "unregistered_genre", "genre": genre, "score_cap": UNKNOWN_GENRE_SCORE_CAP})
            result.diagnostic_faults.append(
                DiagnosticFaultV1(
                    gate_id="genre_pack_unregistered",
                    severity="warning",
                    message=msg,
                    metric_name="genre_rules",
                    measured_value=UNKNOWN_GENRE_SCORE_CAP,
                    expected_range=(0.50, 1.0),
                    suggested_repair_tool="resolve_genre_pack",
                    repair_params={"genre": str(genre)},
                )
            )
            return result

        result.genre = ruleset.genre
        result.genre_pack_resolved = True

        norm_instruments = [str(x).strip().lower() for x in instruments if str(x).strip()]
        norm_drums = [str(x).strip().lower() for x in drum_elements if str(x).strip()]
        norm_patterns = {str(x).strip().lower() for x in (patterns_used or []) if str(x).strip()}
        all_elements = set(norm_instruments + norm_drums)

        # 1. Check forbidden signatures
        for sig_id, signature in ruleset.forbidden_signatures.items():
            violation = self._check_forbidden_signature(signature, all_elements, norm_patterns)
            if violation:
                result.violations.append(violation)
                result.forbidden_used.extend(violation.elements_involved)

                if violation.severity == RuleSeverity.ERROR:
                    result.valid = False

                sev_lit: DiagnosticSeverityLiteral = (
                    "error"
                    if violation.severity == RuleSeverity.ERROR
                    else ("warning" if violation.severity == RuleSeverity.WARNING else "info")
                )
                result.diagnostic_faults.append(
                    DiagnosticFaultV1(
                        gate_id=f"forbidden_{sig_id}",
                        severity=sev_lit,
                        message=violation.message or f"Forbidden element(s) {violation.elements_involved} in {ruleset.genre}",
                        metric_name="forbidden_signatures",
                        suggested_repair_tool="author_score_plan",
                        repair_params={
                            "action": signature.repair_action,
                            "elements": violation.elements_involved,
                            "replacement": signature.replacement,
                            "genre": ruleset.genre,
                        },
                    )
                )
                result.rule_decisions.append(
                    {
                        "type": "forbidden_violation",
                        "rule_id": sig_id,
                        "elements": violation.elements_involved,
                        "repair": violation.repair_suggestion,
                    }
                )

        # 2. Check GenrePack mandatory_instruments -> ERROR hard-gate failure!
        if ruleset.mandatory_instruments and ruleset.require_mandatory_instruments:
            if ruleset._source_pack is not None:
                missing_slots = find_unsatisfied_mandatory(
                    ruleset._source_pack,
                    tracks=tracks,
                    instruments=norm_instruments,
                    drum_elements=norm_drums,
                    patterns=list(norm_patterns),
                    archetype=ruleset._source_archetype,
                )
            else:
                missing_slots = [
                    (req, _INSTRUMENT_TO_ROLE.get(req, "keys"), req)
                    for req in ruleset.mandatory_instruments
                    if not self._is_mandatory_instrument_satisfied(
                        req,
                        all_elements=all_elements,
                        patterns=norm_patterns,
                        ruleset=ruleset,
                    )
                ]

            for req, role_guess, suggested_inst in missing_slots:
                msg = f"Missing mandatory instrument '{req}' for genre '{ruleset.genre}'"
                violation = RuleViolation(
                    rule_id=f"missing_mandatory_{req}",
                    rule_type="missing_mandatory",
                    severity=RuleSeverity.ERROR,
                    message=msg,
                    elements_involved=[req],
                    repair_suggestion=f"Add mandatory instrument '{suggested_inst}' for {ruleset.genre}",
                )
                result.violations.append(violation)
                result.mandatory_missing.append(req)
                result.valid = False

                result.diagnostic_faults.append(
                    DiagnosticFaultV1(
                        gate_id="missing_mandatory_instrument",
                        severity="error",
                        message=msg,
                        track_role=role_guess,
                        metric_name="mandatory_instruments",
                        suggested_repair_tool="author_score_plan",
                        repair_params={
                            "add_instrument": suggested_inst,
                            "mandatory_token": req,
                            "role": role_guess,
                            "genre": ruleset.genre,
                        },
                    )
                )
                result.rule_decisions.append(
                    {
                        "type": "mandatory_instrument_missing",
                        "instrument": req,
                        "severity": "error",
                    }
                )

        # 3. Check drums required if genre requires drums and no drum element/role present
        if ruleset.requires_drums:
            has_drum = bool(norm_drums) or bool(
                all_elements.intersection({"drums", "drum_kit", "acoustic_drums", "kit", "kick", "snare", "hihat", "kebero", "shaker", "clap", "rim"})
            ) or (roles_present is not None and "drums" in {r.lower() for r in roles_present})
            if not has_drum and not any(v.rule_type == "missing_mandatory" for v in result.violations):
                msg = f"Drum-requiring genre '{ruleset.genre}' is missing percussion/drums"
                result.violations.append(
                    RuleViolation(
                        rule_id="missing_mandatory_drums",
                        rule_type="missing_mandatory",
                        severity=RuleSeverity.ERROR,
                        message=msg,
                        elements_involved=["drums"],
                        repair_suggestion=f"Add drums track for {ruleset.genre}",
                    )
                )
                result.mandatory_missing.append("drums")
                result.valid = False
                result.diagnostic_faults.append(
                    DiagnosticFaultV1(
                        gate_id="missing_mandatory_drums",
                        severity="error",
                        message=msg,
                        track_role="drums",
                        metric_name="requires_drums",
                        suggested_repair_tool="author_score_plan",
                        repair_params={"add_role": "drums", "genre": ruleset.genre},
                    )
                )

        # 4. Check legacy/timeline mandatory patterns (only when no pack mandatory_instruments defined)
        if not ruleset.mandatory_instruments:
            for pattern_name, pattern in ruleset.mandatory_patterns.items():
                if not self._is_pattern_satisfied(pattern, all_elements, norm_patterns):
                    violation = RuleViolation(
                        rule_id=pattern_name,
                        rule_type="missing_mandatory",
                        severity=RuleSeverity.ERROR if ruleset.require_mandatory_instruments else RuleSeverity.WARNING,
                        message=f"Missing mandatory pattern: {pattern.description}",
                        elements_involved=[pattern_name],
                        repair_suggestion=f"Add {pattern.type.value} pattern: {pattern_name}",
                    )
                    result.violations.append(violation)
                    result.mandatory_missing.append(pattern_name)
                    if violation.severity == RuleSeverity.ERROR:
                        result.valid = False
                    result.diagnostic_faults.append(
                        DiagnosticFaultV1(
                            gate_id="missing_mandatory_pattern",
                            severity="error" if violation.severity == RuleSeverity.ERROR else "warning",
                            message=violation.message,
                            metric_name="mandatory_patterns",
                            suggested_repair_tool="author_score_plan",
                            repair_params={"add_pattern": pattern_name, "genre": ruleset.genre},
                        )
                    )

        return result

    def validate_mix_settings(
        self,
        genre: str,
        fx_chain: List[str],
        spectral_profile: Optional[Dict[str, float]] = None,
    ) -> ValidationResult:
        """Validate mix/FX settings against genre mix rules."""
        result = ValidationResult(genre=genre, valid=True)

        ruleset, resolved = self._resolve_ruleset(genre)
        if not resolved or not ruleset:
            result.genre_pack_resolved = False
            result.score_cap = UNKNOWN_GENRE_SCORE_CAP
            return result

        fx_set = {x.strip().lower() for x in fx_chain}

        for rule_id, rule in ruleset.mix_rules.items():
            forbidden_used = fx_set.intersection(x.lower() for x in rule.forbidden_fx)
            if forbidden_used:
                violation = RuleViolation(
                    rule_id=rule_id,
                    rule_type="mix_rule",
                    severity=RuleSeverity.WARNING,
                    message=f"FX '{', '.join(sorted(forbidden_used))}' not recommended for {ruleset.genre}",
                    elements_involved=sorted(forbidden_used),
                    repair_suggestion=f"Consider using: {', '.join(rule.allowed_fx)}",
                )
                result.violations.append(violation)
                result.mix_violations.append(rule_id)

            if spectral_profile and rule.type == MixRuleType.SPECTRAL:
                brightness = spectral_profile.get("brightness", 0.5)
                warmth = spectral_profile.get("warmth", 0.5)

                if brightness > rule.max_brightness:
                    result.warnings.append(
                        f"Brightness ({brightness:.2f}) exceeds recommended max ({rule.max_brightness:.2f}) for {ruleset.genre}"
                    )
                if warmth < rule.min_warmth:
                    result.warnings.append(
                        f"Warmth ({warmth:.2f}) below recommended min ({rule.min_warmth:.2f}) for {ruleset.genre}"
                    )

        return result

    # =========================================================================
    # PUBLIC API - Pattern Queries
    # =========================================================================

    def get_mandatory_patterns(self, genre: str) -> List[PatternSpec]:
        ruleset, _ = self._resolve_ruleset(genre)
        if not ruleset:
            return []
        return list(ruleset.mandatory_patterns.values())

    def get_forbidden_elements(self, genre: str) -> Set[str]:
        ruleset, _ = self._resolve_ruleset(genre)
        if not ruleset:
            return set()
        return ruleset._forbidden_elements.copy()

    def get_forbidden_signatures(self, genre: str) -> List[ForbiddenSignature]:
        ruleset, _ = self._resolve_ruleset(genre)
        if not ruleset:
            return []
        return list(ruleset.forbidden_signatures.values())

    def get_mix_rules(self, genre: str) -> List[MixRule]:
        ruleset, _ = self._resolve_ruleset(genre)
        if not ruleset:
            return []
        return list(ruleset.mix_rules.values())

    def is_element_forbidden(self, genre: str, element: str) -> Tuple[bool, Optional[str]]:
        ruleset, _ = self._resolve_ruleset(genre)
        if not ruleset:
            return (False, None)
        needle = element.strip().lower()
        for signature in ruleset.forbidden_signatures.values():
            if needle in (e.lower() for e in signature.elements):
                return (True, signature.replacement)
        return (False, None)

    # =========================================================================
    # PUBLIC API - Auto-Repair
    # =========================================================================

    def repair_violations(
        self,
        genre: str,
        elements: List[str],
        auto_repair: bool = True,
    ) -> Tuple[List[str], List[Dict[str, Any]]]:
        """Auto-repair elements that violate genre rules."""
        repair_log: List[Dict[str, Any]] = []
        result_elements: List[Optional[str]] = list(elements)

        ruleset, _ = self._resolve_ruleset(genre)
        if not ruleset:
            return (list(elements), repair_log)

        for signature in ruleset.forbidden_signatures.values():
            sig_elems = {e.lower() for e in signature.elements}
            for i, element in enumerate(result_elements):
                if element is not None and element.strip().lower() in sig_elems:
                    repair_entry: Dict[str, Any] = {
                        "original": element,
                        "rule_id": signature.id,
                        "reason": signature.description,
                        "action": signature.repair_action,
                    }

                    if auto_repair:
                        if signature.repair_action == "remove":
                            result_elements[i] = None
                            repair_entry["result"] = "removed"
                        elif signature.repair_action == "replace" and signature.replacement:
                            result_elements[i] = signature.replacement
                            repair_entry["result"] = signature.replacement
                        else:
                            repair_entry["result"] = "no_repair_available"
                    else:
                        repair_entry["suggestion"] = signature.replacement or "remove"

                    repair_log.append(repair_entry)

        cleaned_elements: List[str] = [e for e in result_elements if e is not None]
        return (cleaned_elements, repair_log)

    def suggest_additions(self, genre: str, current_elements: List[str]) -> List[str]:
        suggestions: List[str] = []
        ruleset, _ = self._resolve_ruleset(genre)
        if not ruleset:
            return suggestions

        if ruleset._source_pack is not None:
            missing = find_unsatisfied_mandatory(
                ruleset._source_pack,
                instruments=current_elements,
                drum_elements=[],
                patterns=[],
                archetype=ruleset._source_archetype,
            )
            return list(dict.fromkeys(req for req, _role, _sugg in missing))

        current_set = {e.strip().lower() for e in current_elements}
        for req in ruleset.mandatory_instruments:
            if not self._is_mandatory_instrument_satisfied(req, all_elements=current_set, patterns=set(), ruleset=ruleset):
                suggestions.append(req)
        return list(dict.fromkeys(suggestions))

    # =========================================================================
    # PUBLIC API - Export
    # =========================================================================

    def get_all_genres(self) -> List[str]:
        from ..genre_packs import list_genre_packs

        pack_ids = [p.id for p in list_genre_packs(search_dirs=self._search_dirs)]
        return sorted(set(pack_ids) | set(self._legacy_rulesets.keys()) | set(self._custom_rulesets.keys()))

    def get_ruleset(self, genre: str) -> Optional[GenreRuleset]:
        ruleset, _ = self._resolve_ruleset(genre)
        return ruleset

    def to_dict(self) -> Dict[str, Any]:
        out: Dict[str, Any] = {}
        for g in self.get_all_genres():
            rs = self.get_ruleset(g)
            if rs is not None:
                out[g] = rs.to_dict()
        return out

    def to_json(self, pretty: bool = False) -> str:
        if pretty:
            return json.dumps(self.to_dict(), indent=2)
        return json.dumps(self.to_dict(), separators=(",", ":"))

    # =========================================================================
    # PRIVATE METHODS
    # =========================================================================

    def _is_mandatory_instrument_satisfied(
        self,
        req: str,
        *,
        all_elements: Set[str],
        patterns: Set[str],
        ruleset: GenreRuleset,
    ) -> bool:
        req_norm = req.strip().lower()
        # Exclude forbidden elements from ever satisfying a mandatory requirement
        clean_elements = all_elements - ruleset._forbidden_elements
        if req_norm in clean_elements:
            return True

        # Check static equivalence family
        candidates: Set[str] = set(_MANDATORY_EQUIVALENTS.get(req_norm, (req_norm,)))

        # Also check role_specs allowed_instruments if req is the role's default instrument
        for _role, allowed in ruleset.role_allowed_instruments.items():
            if allowed and allowed[0] == req_norm:
                candidates.update(allowed)

        candidates -= ruleset._forbidden_elements
        if clean_elements.intersection(candidates):
            return True

        # Exact-token pattern check (zero substring matching)
        clean_patterns = patterns - ruleset._forbidden_elements
        if clean_patterns.intersection(candidates):
            return True

        return False

    def _check_forbidden_signature(
        self,
        signature: ForbiddenSignature,
        elements: Set[str],
        patterns: Set[str],
    ) -> Optional[RuleViolation]:
        triggered_by: List[str] = []

        for elem in signature.elements:
            if elem.lower() in elements:
                triggered_by.append(elem)

        for pattern in signature.patterns:
            if pattern.lower() in patterns:
                triggered_by.append(pattern)

        for combo in signature.combinations:
            if combo and all(c.lower() in elements for c in combo):
                triggered_by.extend(combo)

        if triggered_by:
            return RuleViolation(
                rule_id=signature.id,
                rule_type="forbidden_signature",
                severity=signature.severity,
                message=signature.description,
                elements_involved=sorted(set(triggered_by)),
                repair_suggestion=signature.replacement,
            )

        return None

    def _is_pattern_satisfied(
        self,
        pattern: PatternSpec,
        elements: Set[str],
        patterns: Set[str],
    ) -> bool:
        if pattern.name.lower() in patterns:
            return True
        if pattern.type == PatternType.DRUM:
            if pattern.density in ("16th", "8th"):
                return bool(elements.intersection({"hihat", "drums", "drum_kit"}))
            return bool(elements.intersection({"kick", "snare", "drums", "drum_kit", "kebero"}))
        if pattern.type == PatternType.BASS:
            return bool(elements.intersection({"808", "bass", "synth_bass", "log_drum", "contrabass"}))
        if pattern.type == PatternType.MELODIC:
            return bool(elements.intersection({"piano", "rhodes", "synth", "synth_lead", "keys", "guitar", "strings", "organ", "sax"}))
        if pattern.type == PatternType.TEXTURE:
            return bool(elements.intersection({"vinyl_crackle", "tape_hiss", "rain", "ambient", "pad"}))
        return True


# =============================================================================
# SINGLETON INSTANCE & CONVENIENCE FUNCTIONS
# =============================================================================

_genre_rules_engine: Optional[GenreRulesEngine] = None


def get_genre_rules() -> GenreRulesEngine:
    """Get or create the global ``GenreRulesEngine`` instance."""
    global _genre_rules_engine
    if _genre_rules_engine is None:
        _genre_rules_engine = GenreRulesEngine()
    return _genre_rules_engine


def validate_generation(
    genre: str,
    instruments: List[str],
    drums: List[str],
    patterns: Optional[List[str]] = None,
) -> ValidationResult:
    """Validate generation elements (convenience function)."""
    return get_genre_rules().validate_elements(genre, instruments, drums, patterns)


def repair_violations(
    genre: str,
    elements: List[str],
) -> Tuple[List[str], List[Dict[str, Any]]]:
    """Auto-repair element violations (convenience function)."""
    return get_genre_rules().repair_violations(genre, elements)


def is_forbidden(genre: str, element: str) -> bool:
    """Check if element is forbidden (convenience function)."""
    forbidden, _ = get_genre_rules().is_element_forbidden(genre, element)
    return forbidden


def get_mandatory_patterns(genre: str) -> List[PatternSpec]:
    """Get mandatory patterns (convenience function)."""
    return get_genre_rules().get_mandatory_patterns(genre)
