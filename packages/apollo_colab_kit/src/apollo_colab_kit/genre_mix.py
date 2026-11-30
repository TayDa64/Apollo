"""Pure-Python Role-Slot Genre Mixing (``GenreMixRecipeV1`` -> ``GenrePackV1``).

Dependencies: Python stdlib + Pydantic v2 + PyYAML ONLY (via ``apollo_colab_kit``).
NEVER imports ``multimodal_gen`` or any heavy audio/ML libraries.

Design guarantees:
- All source ``GenrePackV1`` YAML files and resolved registry packs remain 100%
  pure and immutable.
- ``compose_genre_mix()`` synthesizes a transient, strictly validated
  ``GenrePackV1`` inheriting each musical slot (``rhythm``, ``harmony``,
  ``bass``, ``lead``, ``form``, ``mix_targets``) from its designated source pack
  and optionally applying normalized macro ``blend_weights`` across numeric
  ranges (BPM, swing, groove humanization, role densities, mix targets, and
  verifier soft bands).
- Roles, ``mandatory_instruments``, ``forbidden_*`` lists, ``forbidden_signatures``,
  and ``verifiers`` are coherently reconciled so deterministic verifiers evaluate
  valid cross-genre hybrids fairly without false cross-slot conflicts.
"""

from __future__ import annotations

import copy
import math
import re
from pathlib import Path
from typing import Any, Dict, List, Literal, Optional, Sequence, Set, Tuple, Union

from pydantic import BaseModel, ConfigDict, Field, field_validator, model_validator

from .genre_packs import (
    GenrePackError,
    GenrePackRegistry,
    get_default_registry,
    load_genre_pack_registry,
    normalize_genre_key,
)
from .schemas.genre_pack import (
    GENRE_PACK_SCHEMA_VERSION,
    GenrePackV1,
    validate_genre_pack,
)

GENRE_MIX_SCHEMA_VERSION = "genre_mix_v1"

_STRICT_CONFIG = ConfigDict(extra="forbid", frozen=True)
_PACK_ID_RE = re.compile(r"^[a-z][a-z0-9_]{1,47}$")

# Canonical instrument tokens associated with each role for coherent slot merging
_DRUM_TOKENS = frozenset(
    {
        "drums",
        "drum_kit",
        "kick",
        "snare",
        "clap",
        "hihat",
        "hi_hat",
        "hihat_open",
        "hihat_roll",
        "trap_hihat_roll",
        "rim",
        "ride",
        "crash",
        "cymbal",
        "tom",
        "shaker",
        "perc",
        "percussion",
        "kebero",
        "atamo",
        "timpani",
        "timpani_drum",
        "triangle",
        "acoustic_swing_ride",
    }
)

_BASS_TOKENS = frozenset(
    {
        "bass",
        "808",
        "sub_bass",
        "synth_bass",
        "electric_bass",
        "upright_bass",
        "upright_walking_bass",
        "contrabass",
        "moog_bass",
        "reese_bass",
    }
)

_HARMONY_ROLES = ("keys", "pad", "strings")
_HARMONY_METRICS = frozenset({"SC", "PCE", "VLC", "POLY"})
_RHYTHM_METRICS = frozenset({"GPS", "SYNC", "EB"})
_FORM_METRICS = frozenset({"ADC"})


def _reject_bool(value: Any, field_name: str) -> Any:
    if isinstance(value, bool):
        raise ValueError(f"{field_name} must be numeric, not bool")
    return value


def _dedupe_preserve(items: Sequence[str]) -> List[str]:
    seen: Set[str] = set()
    out: List[str] = []
    for item in items:
        s = str(item or "").strip()
        if s and s not in seen:
            seen.add(s)
            out.append(s)
    return out


def _clean_optional_str(value: Any, field_name: str) -> Optional[str]:
    if value is None:
        return None
    if not isinstance(value, str):
        raise ValueError(f"{field_name} must be a string or null")
    cleaned = value.strip()
    return cleaned if cleaned else None


def _sanitize_mix_id(raw: str) -> str:
    slug = normalize_genre_key(raw)
    if not slug:
        slug = "genre_mix"
    if not slug[0].isalpha():
        slug = f"mix_{slug}"
    if len(slug) < 2:
        slug = f"{slug}_x"
    return slug[:48].rstrip("_") or "mix_custom"


class GenreMixSlotsV1(BaseModel):
    """Per-slot source genre overrides for Role-Slot Genre Mixing."""

    model_config = _STRICT_CONFIG

    rhythm: Optional[str] = None
    harmony: Optional[str] = None
    bass: Optional[str] = None
    lead: Optional[str] = None
    form: Optional[str] = None
    mix_targets: Optional[str] = None

    @field_validator("rhythm", "harmony", "bass", "lead", "form", "mix_targets", mode="before")
    @classmethod
    def _validate_slot_name(cls, v: Any, info: Any) -> Optional[str]:
        return _clean_optional_str(v, str(info.field_name))

    def active_slots(self) -> Dict[str, str]:
        """Return only non-empty slot assignments."""
        out: Dict[str, str] = {}
        for slot_name in ("rhythm", "harmony", "bass", "lead", "form", "mix_targets"):
            val = getattr(self, slot_name)
            if val:
                out[slot_name] = val
        return out


class GenreMixRecipeV1(BaseModel):
    """Pure-Python recipe for composing a transient hybrid ``GenrePackV1``."""

    model_config = _STRICT_CONFIG

    schema_version: Literal["genre_mix_v1"] = GENRE_MIX_SCHEMA_VERSION
    base_genre: str = Field(..., min_length=1)
    slots: Optional[GenreMixSlotsV1] = None
    blend_weights: Optional[Dict[str, float]] = None
    display_name: Optional[str] = None
    mix_id: Optional[str] = None

    @field_validator("base_genre", mode="before")
    @classmethod
    def _validate_base_genre(cls, v: Any) -> str:
        if not isinstance(v, str) or not v.strip():
            raise ValueError("base_genre must be a non-empty genre ID or alias")
        return v.strip()

    @field_validator("display_name", mode="before")
    @classmethod
    def _validate_display_name(cls, v: Any) -> Optional[str]:
        return _clean_optional_str(v, "display_name")

    @field_validator("mix_id", mode="before")
    @classmethod
    def _validate_mix_id(cls, v: Any) -> Optional[str]:
        cleaned = _clean_optional_str(v, "mix_id")
        if cleaned is None:
            return None
        if not _PACK_ID_RE.match(cleaned):
            raise ValueError(
                f"mix_id {cleaned!r} must match GenrePackV1 id pattern '^[a-z][a-z0-9_]{{1,47}}$'"
            )
        return cleaned

    @field_validator("blend_weights", mode="before")
    @classmethod
    def _validate_blend_weights(cls, v: Any) -> Optional[Dict[str, float]]:
        if v is None:
            return None
        if not isinstance(v, dict):
            raise ValueError("blend_weights must be a mapping of genre_id -> positive float weight")
        if not v:
            return None
        cleaned: Dict[str, float] = {}
        for raw_key, raw_weight in v.items():
            if not isinstance(raw_key, str) or not raw_key.strip():
                raise ValueError("blend_weights keys must be non-empty genre IDs or aliases")
            w_val = _reject_bool(raw_weight, f"blend_weights[{raw_key!r}]")
            try:
                w_float = float(w_val)
            except (TypeError, ValueError) as exc:
                raise ValueError(f"blend_weights[{raw_key!r}] must be numeric") from exc
            if not math.isfinite(w_float) or w_float < 0.0:
                raise ValueError(f"blend_weights[{raw_key!r}] must be finite and >= 0.0")
            cleaned[raw_key.strip()] = w_float
        if sum(cleaned.values()) <= 0.0:
            raise ValueError("blend_weights must have positive total weight")
        return cleaned

    @model_validator(mode="after")
    def _validate_non_empty_blend(self) -> "GenreMixRecipeV1":
        if self.blend_weights is not None and sum(self.blend_weights.values()) <= 0.0:
            raise ValueError("blend_weights must have positive total weight")
        return self

    def normalized_blend_weights(self) -> Dict[str, float]:
        """Return normalized blend weights summing to 1.0 (omitting zero-weight entries)."""
        if not self.blend_weights:
            return {}
        positive = {k: float(w) for k, w in self.blend_weights.items() if float(w) > 0.0}
        total = sum(positive.values())
        if total <= 0.0:
            return {}
        return {k: w / total for k, w in positive.items()}

    def to_schema_dict(self) -> Dict[str, Any]:
        """Serialize recipe to a JSON-compliant dict."""
        return self.model_dump(mode="json", exclude_none=True)


def validate_genre_mix_recipe(
    data: Union[GenreMixRecipeV1, Dict[str, Any]],
) -> GenreMixRecipeV1:
    """Validate a dict or ``GenreMixRecipeV1`` strictly against ``genre_mix_v1``."""
    if isinstance(data, GenreMixRecipeV1):
        return data
    return GenreMixRecipeV1.model_validate(data)


def _blend_scalar(items: Sequence[Tuple[float, float]]) -> float:
    total_w = sum(w for _, w in items)
    if total_w <= 0.0:
        return items[0][0]
    return sum(val * w for val, w in items) / total_w


def _blend_pair(
    items: Sequence[Tuple[Tuple[float, float], float]],
    *,
    min_bound: Optional[float] = None,
    max_bound: Optional[float] = None,
    digits: int = 4,
) -> Tuple[float, float]:
    total_w = sum(w for _, w in items)
    if total_w <= 0.0:
        lo, hi = items[0][0]
    else:
        lo = sum(pair[0] * w for pair, w in items) / total_w
        hi = sum(pair[1] * w for pair, w in items) / total_w
    if min_bound is not None:
        lo = max(min_bound, lo)
        hi = max(min_bound, hi)
    if max_bound is not None:
        lo = min(max_bound, lo)
        hi = min(max_bound, hi)
    if lo > hi:
        lo, hi = hi, lo
    return (round(lo, digits), round(hi, digits))


def _clamp_scalar(val: float, lo: float, hi: float, digits: int = 4) -> float:
    return round(max(lo, min(hi, val)), digits)


def _resolve_blend_packs(
    recipe: GenreMixRecipeV1,
    registry: GenrePackRegistry,
) -> List[Tuple[GenrePackV1, float]]:
    """Resolve and normalize ``blend_weights`` into ``[(GenrePackV1, weight), ...]``."""
    raw_weights = recipe.normalized_blend_weights()
    if not raw_weights:
        return []
    by_id: Dict[str, Tuple[GenrePackV1, float]] = {}
    for key, weight in raw_weights.items():
        pack = registry.resolve(key)
        if pack.id in by_id:
            prev_pack, prev_w = by_id[pack.id]
            by_id[pack.id] = (prev_pack, prev_w + weight)
        else:
            by_id[pack.id] = (pack, weight)
    total = sum(w for _, w in by_id.values())
    if total <= 0.0:
        return []
    return [(pack, w / total) for pack, w in by_id.values()]


def _collect_protected_tokens(
    rhythm_pack: GenrePackV1,
    harmony_pack: GenrePackV1,
    bass_pack: GenrePackV1,
    lead_pack: GenrePackV1,
    role_specs: Dict[str, Dict[str, Any]],
    mandatory_instruments: Sequence[str],
    mandatory_roles: Sequence[str],
) -> Tuple[Set[str], Set[str]]:
    """Collect instrument/drum/role tokens and pattern hints actively used by chosen slots."""
    tokens: Set[str] = set()
    patterns: Set[str] = set()

    for inst in mandatory_instruments:
        tokens.add(inst.lower())
    for role in mandatory_roles:
        tokens.add(role.lower())

    for rspec in role_specs.values():
        def_inst = str(rspec.get("default_instrument") or "").strip().lower()
        if def_inst:
            tokens.add(def_inst)
        for allowed in rspec.get("allowed_instruments") or []:
            tokens.add(str(allowed).strip().lower())
        for hint in rspec.get("pattern_hints") or []:
            patterns.add(str(hint).strip().lower())
        for artic in rspec.get("articulations") or []:
            patterns.add(str(artic).strip().lower())

    if rhythm_pack.rhythm.hihat_rolls:
        tokens.update({"hihat_roll", "trap_hihat_roll", "hihat"})
        patterns.update({"hihat_roll", "trap_hihat_roll", "trap_half_time_rolls", "trap_hihat_16th"})
    if rhythm_pack.rhythm.feel == "swing":
        patterns.add("swing")
    for tl in rhythm_pack.rhythm.timelines:
        patterns.add(tl.name.lower())

    # Include default instruments from explicitly active packs
    for src_pack, role_keys in (
        (rhythm_pack, ("drums",)),
        (bass_pack, ("bass",)),
        (harmony_pack, _HARMONY_ROLES),
        (lead_pack, ("lead",)),
    ):
        for rk in role_keys:
            sp = src_pack.roles.role_specs.get(rk)
            if sp is not None:
                tokens.add(sp.default_instrument.lower())
                for a in sp.allowed_instruments:
                    tokens.add(a.lower())
                for h in sp.pattern_hints:
                    patterns.add(h.lower())

    # If 808 is active in bass or rhythm, protect common 808 token variants
    if "808" in tokens or "sub_bass" in tokens:
        tokens.update({"808", "sub_bass"})
    if "kebero" in tokens:
        tokens.add("kebero")

    return tokens, patterns


def _reconcile_roles(
    *,
    base_pack: GenrePackV1,
    rhythm_pack: GenrePackV1,
    harmony_pack: GenrePackV1,
    bass_pack: GenrePackV1,
    lead_pack: GenrePackV1,
    active_slots: Dict[str, str],
    weighted_packs: Sequence[Tuple[GenrePackV1, float]],
) -> Dict[str, Any]:
    """Coherently merge ``roles`` across base pack, role slots, and macro blend weights."""
    roles = base_pack.roles.model_dump(mode="json")
    role_specs: Dict[str, Dict[str, Any]] = dict(roles.get("role_specs") or {})

    # 1. Assign per-role specs from slot owners
    if "rhythm" in active_slots and "drums" in rhythm_pack.roles.role_specs:
        role_specs["drums"] = rhythm_pack.roles.role_specs["drums"].model_dump(mode="json")
    if "bass" in active_slots and "bass" in bass_pack.roles.role_specs:
        role_specs["bass"] = bass_pack.roles.role_specs["bass"].model_dump(mode="json")
    if "harmony" in active_slots:
        for h_role in _HARMONY_ROLES:
            if h_role in harmony_pack.roles.role_specs:
                role_specs[h_role] = harmony_pack.roles.role_specs[h_role].model_dump(mode="json")
    if "lead" in active_slots and "lead" in lead_pack.roles.role_specs:
        role_specs["lead"] = lead_pack.roles.role_specs["lead"].model_dump(mode="json")

    # 2. Blend role density_range values if blend_weights is provided
    if weighted_packs:
        for rname, rspec in role_specs.items():
            density_samples: List[Tuple[Tuple[float, float], float]] = []
            for wp, weight in weighted_packs:
                wp_spec = wp.roles.role_specs.get(rname)
                if wp_spec is not None:
                    density_samples.append((wp_spec.density_range, weight))
            if density_samples:
                lo, hi = _blend_pair(density_samples, min_bound=0.0, max_bound=1.0, digits=3)
                rspec["density_range"] = [lo, hi]

    roles["role_specs"] = role_specs
    roles["requires_drums"] = bool(rhythm_pack.roles.requires_drums)
    if "bass" in active_slots:
        roles["bass_kick_mode"] = bass_pack.roles.bass_kick_mode
    elif "rhythm" in active_slots:
        roles["bass_kick_mode"] = rhythm_pack.roles.bass_kick_mode

    # 3. Reconcile mandatory_roles & optional_roles
    mandatory_roles = list(roles.get("mandatory_roles") or [])
    if "rhythm" in active_slots:
        if rhythm_pack.roles.requires_drums and "drums" not in mandatory_roles:
            mandatory_roles.insert(0, "drums")
        elif not rhythm_pack.roles.requires_drums:
            mandatory_roles = [r for r in mandatory_roles if r != "drums"]
    if "bass" in active_slots and "bass" not in mandatory_roles:
        mandatory_roles.append("bass")
    if "harmony" in active_slots:
        for h_role in _HARMONY_ROLES:
            if h_role in harmony_pack.roles.mandatory_roles and h_role not in mandatory_roles:
                mandatory_roles.append(h_role)
    if "lead" in active_slots and "lead" in lead_pack.roles.mandatory_roles and "lead" not in mandatory_roles:
        mandatory_roles.append("lead")
    mandatory_roles = _dedupe_preserve(mandatory_roles)

    optional_roles = _dedupe_preserve(
        [
            *(roles.get("optional_roles") or []),
            *(rhythm_pack.roles.optional_roles if "rhythm" in active_slots else []),
            *(harmony_pack.roles.optional_roles if "harmony" in active_slots else []),
            *(bass_pack.roles.optional_roles if "bass" in active_slots else []),
            *(lead_pack.roles.optional_roles if "lead" in active_slots else []),
        ]
    )
    optional_roles = [r for r in optional_roles if r not in mandatory_roles]

    # 4. Reconcile mandatory_instruments cleanly by slot ownership
    has_instrument_slots = any(s in active_slots for s in ("rhythm", "harmony", "bass", "lead"))
    if not has_instrument_slots:
        mandatory_instruments = _dedupe_preserve(roles.get("mandatory_instruments") or [])
    else:
        slot_mandatory: List[str] = []

        # Rhythm / drum instruments
        if "rhythm" in active_slots:
            if rhythm_pack.roles.requires_drums:
                rhythm_drums = [
                    inst
                    for inst in rhythm_pack.roles.mandatory_instruments
                    if inst.lower() in _DRUM_TOKENS
                ]
                if not rhythm_drums:
                    d_spec = rhythm_pack.roles.role_specs.get("drums")
                    if d_spec is not None and d_spec.default_instrument.lower() != "drums":
                        rhythm_drums = [d_spec.default_instrument]
                    else:
                        rhythm_drums = ["kick", "snare", "hihat"]
                slot_mandatory.extend(rhythm_drums)
        else:
            slot_mandatory.extend(
                inst
                for inst in base_pack.roles.mandatory_instruments
                if inst.lower() in _DRUM_TOKENS
            )

        # Bass instrument
        if "bass" in active_slots:
            b_spec = bass_pack.roles.role_specs.get("bass")
            if b_spec is not None:
                slot_mandatory.append(b_spec.default_instrument)
            else:
                bass_insts = [
                    inst
                    for inst in bass_pack.roles.mandatory_instruments
                    if inst.lower() in _BASS_TOKENS
                ]
                slot_mandatory.extend(bass_insts or ["bass"])
        else:
            slot_mandatory.extend(
                inst
                for inst in base_pack.roles.mandatory_instruments
                if inst.lower() in _BASS_TOKENS
            )

        # Harmony instruments (keys / pad / strings)
        if "harmony" in active_slots:
            h_added = False
            for h_role in _HARMONY_ROLES:
                if h_role in harmony_pack.roles.role_specs and (
                    h_role in harmony_pack.roles.mandatory_roles or h_role == "keys"
                ):
                    slot_mandatory.append(harmony_pack.roles.role_specs[h_role].default_instrument)
                    h_added = True
            if not h_added:
                slot_mandatory.extend(
                    inst
                    for inst in harmony_pack.roles.mandatory_instruments
                    if inst.lower() not in _DRUM_TOKENS and inst.lower() not in _BASS_TOKENS
                )
        else:
            # Keep base pack's non-drum, non-bass, non-lead instruments
            base_lead_inst = (
                base_pack.roles.role_specs["lead"].default_instrument.lower()
                if "lead" in base_pack.roles.role_specs
                else ""
            )
            for inst in base_pack.roles.mandatory_instruments:
                low = inst.lower()
                if low in _DRUM_TOKENS or low in _BASS_TOKENS:
                    continue
                if "lead" in active_slots and low == base_lead_inst:
                    continue
                slot_mandatory.append(inst)

        # Lead instrument
        if "lead" in active_slots:
            l_spec = lead_pack.roles.role_specs.get("lead")
            if l_spec is not None:
                slot_mandatory.append(l_spec.default_instrument)

        mandatory_instruments = _dedupe_preserve(slot_mandatory)

    # 5. Merge recommended instruments & neutralize cross-slot forbidden conflicts
    protected_tokens, protected_patterns = _collect_protected_tokens(
        rhythm_pack=rhythm_pack,
        harmony_pack=harmony_pack,
        bass_pack=bass_pack,
        lead_pack=lead_pack,
        role_specs=role_specs,
        mandatory_instruments=mandatory_instruments,
        mandatory_roles=mandatory_roles,
    )

    forbidden_roles = [
        r for r in _dedupe_preserve(roles.get("forbidden_roles") or [])
        if r.lower() not in protected_tokens and r not in mandatory_roles
    ]
    forbidden_instruments = [
        inst
        for inst in _dedupe_preserve(
            [
                *(base_pack.roles.forbidden_instruments or []),
                *(rhythm_pack.roles.forbidden_instruments if "rhythm" in active_slots else []),
                *(harmony_pack.roles.forbidden_instruments if "harmony" in active_slots else []),
                *(bass_pack.roles.forbidden_instruments if "bass" in active_slots else []),
                *(lead_pack.roles.forbidden_instruments if "lead" in active_slots else []),
            ]
        )
        if inst.lower() not in protected_tokens
    ]
    forbidden_drums = [
        d
        for d in _dedupe_preserve(
            [
                *(base_pack.roles.forbidden_drums or []),
                *(rhythm_pack.roles.forbidden_drums if "rhythm" in active_slots else []),
            ]
        )
        if d.lower() not in protected_tokens
    ]

    # Filter forbidden_signatures so hybrid slot choices are never falsely rejected
    cleaned_signatures: List[Dict[str, Any]] = []
    seen_sig_ids: Set[str] = set()
    for sig_dict in roles.get("forbidden_signatures") or []:
        sig_id = str(sig_dict.get("id") or "")
        if not sig_id or sig_id in seen_sig_ids:
            continue
        rem_elements = [
            e for e in (sig_dict.get("elements") or []) if str(e).strip().lower() not in protected_tokens
        ]
        rem_patterns = [
            p for p in (sig_dict.get("patterns") or []) if str(p).strip().lower() not in protected_patterns
        ]
        if not rem_elements and not rem_patterns:
            continue
        new_sig = copy.deepcopy(sig_dict)
        new_sig["elements"] = rem_elements
        new_sig["patterns"] = rem_patterns
        cleaned_signatures.append(new_sig)
        seen_sig_ids.add(sig_id)

    forbid_inst_set = {x.lower() for x in forbidden_instruments}
    recommended_instruments = [
        inst
        for inst in _dedupe_preserve(
            [
                *(base_pack.roles.recommended_instruments or []),
                *(rhythm_pack.roles.recommended_instruments if "rhythm" in active_slots else []),
                *(harmony_pack.roles.recommended_instruments if "harmony" in active_slots else []),
                *(bass_pack.roles.recommended_instruments if "bass" in active_slots else []),
                *(lead_pack.roles.recommended_instruments if "lead" in active_slots else []),
            ]
        )
        if inst.lower() not in forbid_inst_set
    ]

    roles["mandatory_roles"] = mandatory_roles
    roles["optional_roles"] = optional_roles
    roles["forbidden_roles"] = forbidden_roles
    roles["mandatory_instruments"] = mandatory_instruments
    roles["recommended_instruments"] = recommended_instruments
    roles["forbidden_instruments"] = forbidden_instruments
    roles["forbidden_drums"] = forbidden_drums
    roles["forbidden_signatures"] = cleaned_signatures
    return roles


def _reconcile_verifiers(
    *,
    base_pack: GenrePackV1,
    rhythm_pack: GenrePackV1,
    harmony_pack: GenrePackV1,
    bass_pack: GenrePackV1,
    form_pack: GenrePackV1,
    active_slots: Dict[str, str],
    weighted_packs: Sequence[Tuple[GenrePackV1, float]],
) -> Dict[str, Any]:
    """Merge ``verifiers`` (hard invariants & soft target bands) fairly for hybrids."""
    hi = base_pack.verifiers.hard_invariants.model_dump(mode="json")
    hi["require_drums"] = bool(rhythm_pack.verifiers.hard_invariants.require_drums)
    hi["min_scale_consistency"] = float(harmony_pack.verifiers.hard_invariants.min_scale_consistency)
    hi["min_chord_changes"] = int(harmony_pack.verifiers.hard_invariants.min_chord_changes)
    hi["max_empty_bar_ratio"] = max(
        float(base_pack.verifiers.hard_invariants.max_empty_bar_ratio),
        float(rhythm_pack.verifiers.hard_invariants.max_empty_bar_ratio),
        float(form_pack.verifiers.hard_invariants.max_empty_bar_ratio),
    )
    hi["min_tension_std"] = min(
        float(base_pack.verifiers.hard_invariants.min_tension_std),
        float(form_pack.verifiers.hard_invariants.min_tension_std),
    )
    hi["bpm_tolerance"] = max(
        float(base_pack.verifiers.hard_invariants.bpm_tolerance),
        float(rhythm_pack.verifiers.hard_invariants.bpm_tolerance),
    )

    # Collect soft_targets by musical slot ownership
    soft_targets: Dict[str, Dict[str, Any]] = {}
    all_keys: Set[str] = set(base_pack.verifiers.soft_targets.keys())
    for sp in (rhythm_pack, harmony_pack, bass_pack, form_pack):
        all_keys.update(sp.verifiers.soft_targets.keys())
    for wp, _ in weighted_packs:
        all_keys.update(wp.verifiers.soft_targets.keys())

    for metric in sorted(all_keys):
        if weighted_packs and not (
            (metric in _HARMONY_METRICS and "harmony" in active_slots)
            or (metric in _RHYTHM_METRICS and "rhythm" in active_slots)
            or (metric in _FORM_METRICS and "form" in active_slots)
            or (metric == "BKAS" and ("bass" in active_slots or "rhythm" in active_slots))
        ):
            samples = [
                (wp.verifiers.soft_targets[metric], w)
                for wp, w in weighted_packs
                if metric in wp.verifiers.soft_targets
            ]
            if samples:
                tot_w = sum(w for _, w in samples)
                lo = round(sum(b.min * w for b, w in samples) / tot_w, 4)
                ideal = round(sum(b.ideal * w for b, w in samples) / tot_w, 4)
                hi_v = round(sum(b.max * w for b, w in samples) / tot_w, 4)
                wt = round(sum(b.weight * w for b, w in samples) / tot_w, 4)
                lo = min(lo, hi_v)
                ideal = max(lo, min(hi_v, ideal))
                soft_targets[metric] = {
                    "min": lo,
                    "ideal": ideal,
                    "max": hi_v,
                    "weight": max(0.0, min(10.0, wt)),
                }
                continue

        if metric in _HARMONY_METRICS:
            owner = harmony_pack if metric in harmony_pack.verifiers.soft_targets else base_pack
            band = owner.verifiers.soft_targets.get(metric)
            if band is not None:
                soft_targets[metric] = band.model_dump(mode="json")
        elif metric in _RHYTHM_METRICS:
            owner = rhythm_pack if metric in rhythm_pack.verifiers.soft_targets else base_pack
            band = owner.verifiers.soft_targets.get(metric)
            if band is not None:
                soft_targets[metric] = band.model_dump(mode="json")
        elif metric in _FORM_METRICS:
            owner = form_pack if metric in form_pack.verifiers.soft_targets else base_pack
            band = owner.verifiers.soft_targets.get(metric)
            if band is not None:
                soft_targets[metric] = band.model_dump(mode="json")
        elif metric == "BKAS":
            rb = rhythm_pack.verifiers.soft_targets.get("BKAS")
            bb = bass_pack.verifiers.soft_targets.get("BKAS")
            if rb is not None and bb is not None and rhythm_pack.id != bass_pack.id:
                lo = round(min(rb.min, bb.min), 4)
                hi_v = round(max(rb.max, bb.max), 4)
                ideal = _clamp_scalar((rb.ideal + bb.ideal) / 2.0, lo, hi_v, digits=4)
                wt = round((rb.weight + bb.weight) / 2.0, 4)
                soft_targets["BKAS"] = {
                    "min": lo,
                    "ideal": ideal,
                    "max": hi_v,
                    "weight": max(0.0, min(10.0, wt)),
                }
            else:
                chosen = bb if ("bass" in active_slots and bb is not None) else (rb or bb or base_pack.verifiers.soft_targets.get("BKAS"))
                if chosen is not None:
                    soft_targets["BKAS"] = chosen.model_dump(mode="json")
        else:
            band = base_pack.verifiers.soft_targets.get(metric)
            if band is not None:
                soft_targets[metric] = band.model_dump(mode="json")

    return {
        "hard_invariants": hi,
        "soft_targets": soft_targets,
        "wasm_custom_verifier": base_pack.verifiers.wasm_custom_verifier,
    }


def _build_auto_mix_id(
    base_pack: GenrePackV1,
    slot_packs: Dict[str, GenrePackV1],
    weighted_packs: Sequence[Tuple[GenrePackV1, float]],
) -> str:
    parts: List[str] = ["mix", base_pack.id]
    for slot_name in ("rhythm", "harmony", "bass", "lead", "form", "mix_targets"):
        sp = slot_packs.get(slot_name)
        if sp is not None and sp.id not in parts:
            parts.append(sp.id)
    for wp, _ in weighted_packs:
        if wp.id not in parts:
            parts.append(wp.id)
    return _sanitize_mix_id("_".join(parts))


def _build_auto_display_name(
    base_pack: GenrePackV1,
    slot_packs: Dict[str, GenrePackV1],
    weighted_packs: Sequence[Tuple[GenrePackV1, float]],
) -> str:
    if weighted_packs and not slot_packs:
        chunks = [f"{p.display_name} ({int(round(w * 100))}%)" for p, w in weighted_packs]
        return " + ".join(chunks)
    names: List[str] = [base_pack.display_name]
    for slot_name in ("rhythm", "harmony", "bass", "lead", "form", "mix_targets"):
        sp = slot_packs.get(slot_name)
        if sp is not None and sp.display_name not in names:
            names.append(sp.display_name)
    for wp, _ in weighted_packs:
        if wp.display_name not in names:
            names.append(wp.display_name)
    return " x ".join(names) + " Mix"


def compose_genre_mix(
    recipe: Union[GenreMixRecipeV1, Dict[str, Any]],
    *,
    search_dirs: Optional[Sequence[Union[str, Path]]] = None,
    include_user_dir: bool = True,
) -> GenrePackV1:
    """Compose a transient, strictly validated ``GenrePackV1`` from a ``GenreMixRecipeV1``.

    Source ``GenrePackV1`` instances and YAML files are NEVER mutated.
    """
    validated_recipe = validate_genre_mix_recipe(recipe)
    registry = (
        get_default_registry(include_user_dir=include_user_dir)
        if search_dirs is None
        else load_genre_pack_registry(search_dirs=search_dirs, include_user_dir=include_user_dir)
    )

    base_pack = registry.resolve(validated_recipe.base_genre)
    active_slots = validated_recipe.slots.active_slots() if validated_recipe.slots else {}

    slot_packs: Dict[str, GenrePackV1] = {
        slot_name: registry.resolve(genre_ref)
        for slot_name, genre_ref in active_slots.items()
    }
    weighted_packs = _resolve_blend_packs(validated_recipe, registry)

    rhythm_pack = slot_packs.get("rhythm", base_pack)
    harmony_pack = slot_packs.get("harmony", base_pack)
    bass_pack = slot_packs.get("bass", base_pack)
    lead_pack = slot_packs.get("lead", base_pack)
    form_pack = slot_packs.get("form", base_pack)
    mix_targets_pack = slot_packs.get("mix_targets", form_pack if "form" in slot_packs else base_pack)

    # --- Slot 1: Rhythm ---
    rhythm_dict = rhythm_pack.rhythm.model_dump(mode="json")
    if weighted_packs:
        bpm_lo, bpm_hi = _blend_pair(
            [(wp.rhythm.bpm_range, w) for wp, w in weighted_packs],
            min_bound=30.0,
            max_bound=220.0,
            digits=2,
        )
        default_bpm = _clamp_scalar(
            _blend_scalar([(wp.rhythm.default_bpm, w) for wp, w in weighted_packs]),
            bpm_lo,
            bpm_hi,
            digits=2,
        )
        sw_lo, sw_hi = _blend_pair(
            [(wp.rhythm.swing_range, w) for wp, w in weighted_packs],
            min_bound=0.0,
            max_bound=0.5,
            digits=4,
        )
        default_swing = _clamp_scalar(
            _blend_scalar([(wp.rhythm.default_swing, w) for wp, w in weighted_packs]),
            sw_lo,
            sw_hi,
            digits=4,
        )
        rhythm_dict["bpm_range"] = [bpm_lo, bpm_hi]
        rhythm_dict["default_bpm"] = default_bpm
        rhythm_dict["swing_range"] = [sw_lo, sw_hi]
        rhythm_dict["default_swing"] = default_swing

        gt = dict(rhythm_dict.get("groove_template") or {})
        gt["humanize_timing_ms"] = _clamp_scalar(
            _blend_scalar([(wp.rhythm.groove_template.humanize_timing_ms, w) for wp, w in weighted_packs]),
            0.0,
            30.0,
            digits=3,
        )
        gt["humanize_velocity_std"] = _clamp_scalar(
            _blend_scalar([(wp.rhythm.groove_template.humanize_velocity_std, w) for wp, w in weighted_packs]),
            0.0,
            0.5,
            digits=4,
        )
        rhythm_dict["groove_template"] = gt

    # --- Slot 2: Harmony ---
    harmony_dict = harmony_pack.harmony.model_dump(mode="json")

    # --- Slot 3: Roles ---
    roles_dict = _reconcile_roles(
        base_pack=base_pack,
        rhythm_pack=rhythm_pack,
        harmony_pack=harmony_pack,
        bass_pack=bass_pack,
        lead_pack=lead_pack,
        active_slots=active_slots,
        weighted_packs=weighted_packs,
    )

    # --- Slot 4: Form & Mix Targets ---
    form_dict = form_pack.form.model_dump(mode="json")
    mix_dict = mix_targets_pack.form.mix_targets.model_dump(mode="json")
    if weighted_packs and "mix_targets" not in active_slots:
        mix_dict["target_lufs_range"] = list(
            _blend_pair(
                [(wp.form.mix_targets.target_lufs_range, w) for wp, w in weighted_packs],
                min_bound=-30.0,
                max_bound=-4.0,
                digits=2,
            )
        )
        mix_dict["brightness_range"] = list(
            _blend_pair(
                [(wp.form.mix_targets.brightness_range, w) for wp, w in weighted_packs],
                min_bound=0.0,
                max_bound=1.0,
                digits=3,
            )
        )
        mix_dict["warmth_range"] = list(
            _blend_pair(
                [(wp.form.mix_targets.warmth_range, w) for wp, w in weighted_packs],
                min_bound=0.0,
                max_bound=1.0,
                digits=3,
            )
        )
        mix_dict["sub_bass_presence"] = list(
            _blend_pair(
                [(wp.form.mix_targets.sub_bass_presence, w) for wp, w in weighted_packs],
                min_bound=0.0,
                max_bound=1.0,
                digits=3,
            )
        )
        mix_dict["min_dynamic_range_db"] = _clamp_scalar(
            _blend_scalar([(wp.form.mix_targets.min_dynamic_range_db, w) for wp, w in weighted_packs]),
            0.0,
            30.0,
            digits=2,
        )
    form_dict["mix_targets"] = mix_dict

    # --- Slot 5: Verifiers ---
    verifiers_dict = _reconcile_verifiers(
        base_pack=base_pack,
        rhythm_pack=rhythm_pack,
        harmony_pack=harmony_pack,
        bass_pack=bass_pack,
        form_pack=form_pack,
        active_slots=active_slots,
        weighted_packs=weighted_packs,
    )

    # --- Identity & Provenance ---
    mix_id = validated_recipe.mix_id or _build_auto_mix_id(base_pack, slot_packs, weighted_packs)
    display_name = validated_recipe.display_name or _build_auto_display_name(
        base_pack, slot_packs, weighted_packs
    )

    contributor_ids: List[str] = []
    for sp in slot_packs.values():
        if sp.id != base_pack.id and sp.id not in contributor_ids:
            contributor_ids.append(sp.id)
    for wp, _ in weighted_packs:
        if wp.id != base_pack.id and wp.id not in contributor_ids:
            contributor_ids.append(wp.id)

    desc_parts = [f"Role-slot hybrid based on {base_pack.id}"]
    if slot_packs:
        slot_desc = ", ".join(f"{k}={p.id}" for k, p in slot_packs.items())
        desc_parts.append(f"slots({slot_desc})")
    if weighted_packs:
        blend_desc = ", ".join(f"{p.id}:{w:.2f}" for p, w in weighted_packs)
        desc_parts.append(f"blend({blend_desc})")

    merged_doc: Dict[str, Any] = {
        "schema_version": GENRE_PACK_SCHEMA_VERSION,
        "id": mix_id,
        "version": base_pack.version,
        "display_name": display_name,
        "abstract": False,
        "extends": base_pack.id,
        "mixins": contributor_ids,
        "aliases": [],
        "family": base_pack.family or base_pack.id,
        "description": "; ".join(desc_parts) + ".",
        "provenance": {
            "source": "studio_learned",
            "status": "verified",
            "author": "apollo_genre_mix",
        },
        "rhythm": rhythm_dict,
        "harmony": harmony_dict,
        "roles": roles_dict,
        "form": form_dict,
        "verifiers": verifiers_dict,
        "exemplars": [ex.model_dump(mode="json") for ex in base_pack.exemplars[:2]],
    }

    try:
        return validate_genre_pack(merged_doc)
    except Exception as exc:  # pragma: no cover - defensive wrap
        raise GenrePackError(f"Failed to validate composed GenrePackV1 '{mix_id}': {exc}") from exc


__all__ = [
    "GENRE_MIX_SCHEMA_VERSION",
    "GenreMixSlotsV1",
    "GenreMixRecipeV1",
    "validate_genre_mix_recipe",
    "compose_genre_mix",
]
