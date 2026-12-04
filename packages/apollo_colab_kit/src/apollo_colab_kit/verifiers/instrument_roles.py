"""Pure-Python Single Source of Truth (SSOT) for instrument-role mapping & mandatory checks.

Shared by:
- ``apollo_colab_kit.verifiers.genre_rules``
- ``apollo_colab_kit.verifiers.rewards``
- ``multimodal_gen.agent_runtime.rsi_fast_loop``

Design invariants:
- 100% pure Python (stdlib + ``apollo_colab_kit`` only; zero heavy deps).
- Exact-token, role-gated matching ONLY (zero substring matching).
- Forbidden instruments are always subtracted from accepted sets.
- Archetype substitutions apply ONLY when ``archetype.genre_id == pack.id`` and
  never remove a mandatory role/slot requirement.
"""

from __future__ import annotations

from typing import Any, Dict, Iterable, List, Mapping, Optional, Sequence, Set, Tuple, Union
from pathlib import Path

from ..genre_packs import list_genre_archetypes, normalize_genre_key
from ..schemas.genre_pack import GenreArchetypeV1, GenrePackV1

_VALID_SCORE_PLAN_ROLES = frozenset({"drums", "bass", "keys", "lead", "strings", "fx", "pad"})

# Canonical exact-token equivalence families for GenrePack mandatory_instruments.
# Forbidden elements from the active pack are ALWAYS subtracted before matching.
MANDATORY_EQUIVALENTS: Dict[str, Tuple[str, ...]] = {
    "kick": (
        "kick",
        "bass_drum",
        "drums",
        "drum_kit",
        "acoustic_drums",
        "kit",
        "trap_kit",
        "rock_kit",
        "g_funk_kit",
        "funk_kit",
        "hiphop_kit",
        "boom_bap_kit",
        "jazz_kit",
        "house_kit",
        "lofi_kit",
        "amapiano_kit",
        "afrobeats_kit",
    ),
    "snare": (
        "snare",
        "rim",
        "rimshot",
        "clap",
        "drums",
        "drum_kit",
        "acoustic_drums",
        "kit",
        "trap_kit",
        "rock_kit",
        "g_funk_kit",
        "funk_kit",
        "hiphop_kit",
        "boom_bap_kit",
        "jazz_kit",
        "house_kit",
        "lofi_kit",
        "amapiano_kit",
        "afrobeats_kit",
    ),
    "hihat": (
        "hihat",
        "hi_hat",
        "hihat_open",
        "ride",
        "drums",
        "drum_kit",
        "acoustic_drums",
        "kit",
        "trap_kit",
        "rock_kit",
        "g_funk_kit",
        "funk_kit",
        "hiphop_kit",
        "boom_bap_kit",
        "jazz_kit",
        "house_kit",
        "lofi_kit",
    ),
    "clap": (
        "clap",
        "snare",
        "drums",
        "drum_kit",
        "acoustic_drums",
        "kit",
        "house_kit",
        "g_funk_kit",
    ),
    "ride": (
        "ride",
        "ride_cymbal",
        "hihat",
        "drums",
        "drum_kit",
        "acoustic_drums",
        "jazz_kit",
        "kit",
    ),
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
        "double_bass",
        "acoustic_bass",
        "moog_bass",
        "funk_bass",
        "slap_bass",
        "sub_bass",
        "clean_sine_bass",
        "begena",
    ),
    "contrabass": (
        "contrabass",
        "upright_bass",
        "double_bass",
        "acoustic_bass",
        "bass",
    ),
    "synth_bass": (
        "synth_bass",
        "bass",
        "moog_bass",
        "funk_bass",
        "sub_bass",
        "clean_sine_bass",
    ),
    "slap_bass": (
        "slap_bass",
        "funk_bass",
        "electric_bass",
        "bass",
        "synth_bass",
        "moog_bass",
    ),
    "whine_lead": (
        "whine_lead",
        "moog_lead",
        "pfunk_synth_lead",
        "sine_whistle",
        "whistle_lead",
        "synth_lead",
        "talkbox",
        "talk_box",
        "talkbox_lead",
        "portamento_whine_lead",
        "smooth_whistle_lead",
        "brass_whine_call_response",
        "gfunk_lead",
        "lead",
    ),
    "rhodes": (
        "rhodes",
        "electric_piano",
        "epiano",
        "wurlitzer",
        "clavinet",
        "organ",
        "wah_guitar",
    ),
    "clavinet": (
        "clavinet",
        "rhodes",
        "wurlitzer",
        "electric_piano",
        "epiano",
        "keys",
    ),
    "piano": (
        "piano",
        "rhodes",
        "electric_piano",
        "epiano",
        "wurlitzer",
        "keys",
        "grand_piano",
        "upright_piano",
    ),
    "organ": ("organ", "farfisa", "hammond", "hammond_organ", "rhodes", "keys"),
    "guitar": (
        "guitar",
        "electric_guitar",
        "acoustic_guitar",
        "distorted_guitar",
        "clean_guitar",
        "rhythm_guitar",
        "wah_guitar",
    ),
    "sax": ("sax", "saxophone", "tenor_sax", "alto_sax", "horn", "brass", "brass_stabs"),
    "strings": ("strings", "violin", "cello", "viola", "string_ensemble"),
    "pad": ("pad", "synth_pad", "warm_pad", "ambient_pad", "choir"),
    "krar": ("krar",),
    "masenqo": ("masenqo", "masinko"),
    "washint": ("washint", "flute"),
}

# Canonical instrument -> ScorePlanV1 role mapping.
INSTRUMENT_TO_ROLE: Dict[str, str] = {
    "kick": "drums",
    "bass_drum": "drums",
    "snare": "drums",
    "hihat": "drums",
    "hi_hat": "drums",
    "clap": "drums",
    "rim": "drums",
    "rimshot": "drums",
    "ride": "drums",
    "cowbell": "drums",
    "shaker": "drums",
    "kebero": "drums",
    "drums": "drums",
    "drum_kit": "drums",
    "acoustic_drums": "drums",
    "kit": "drums",
    "trap_kit": "drums",
    "rock_kit": "drums",
    "g_funk_kit": "drums",
    "funk_kit": "drums",
    "house_kit": "drums",
    "jazz_kit": "drums",
    "808": "bass",
    "808_clean": "bass",
    "bass": "bass",
    "synth_bass": "bass",
    "moog_bass": "bass",
    "funk_bass": "bass",
    "slap_bass": "bass",
    "electric_bass": "bass",
    "upright_bass": "bass",
    "contrabass": "bass",
    "double_bass": "bass",
    "sub_bass": "bass",
    "clean_sine_bass": "bass",
    "log_drum": "bass",
    "begena": "bass",
    "rhodes": "keys",
    "wurlitzer": "keys",
    "clavinet": "keys",
    "piano": "keys",
    "electric_piano": "keys",
    "epiano": "keys",
    "organ": "keys",
    "hammond": "keys",
    "hammond_organ": "keys",
    "farfisa": "keys",
    "guitar": "keys",
    "electric_guitar": "keys",
    "acoustic_guitar": "keys",
    "clean_guitar": "keys",
    "rhythm_guitar": "keys",
    "wah_guitar": "keys",
    "brass_stabs": "keys",
    "whine_lead": "lead",
    "moog_lead": "lead",
    "pfunk_synth_lead": "lead",
    "sine_whistle": "lead",
    "whistle_lead": "lead",
    "synth_lead": "lead",
    "talkbox": "lead",
    "talk_box": "lead",
    "talkbox_lead": "lead",
    "sax": "lead",
    "saxophone": "lead",
    "krar": "lead",
    "washint": "lead",
    "masenqo": "lead",
    "strings": "strings",
    "pad": "pad",
    "warm_pad": "pad",
    "synth_pad": "pad",
    "ambient_pad": "pad",
}

_KIT_DRUM_ELEMENTS = frozenset({"kick", "snare", "hihat", "clap", "ride"})


def _norm_token(raw: Any) -> str:
    return str(raw or "").strip().lower()


def normalize_track_role(raw_role: Optional[str]) -> str:
    """Normalize a raw track/slot role string into a canonical ``ScorePlanV1`` role."""
    r = _norm_token(raw_role)
    if r in _VALID_SCORE_PLAN_ROLES:
        return r
    if r in ("chords", "piano", "organ", "rhodes", "wurlitzer", "clavinet", "guitar", "brass", "harmony"):
        return "keys"
    if r in ("melody", "solo", "horn", "sax", "whistle", "synth_lead"):
        return "lead"
    if r in ("perc", "percussion", "kit", "drum"):
        return "drums"
    if r in ("sub", "808"):
        return "bass"
    if r in ("string", "orchestra"):
        return "strings"
    return "keys"


def _pack_forbidden_tokens(pack: GenrePackV1) -> Set[str]:
    forbidden: Set[str] = set()
    for item in pack.roles.forbidden_instruments:
        tok = _norm_token(item)
        if tok:
            forbidden.add(tok)
    for item in pack.roles.forbidden_drums:
        tok = _norm_token(item)
        if tok:
            forbidden.add(tok)
    for sig in pack.roles.forbidden_signatures:
        for el in sig.elements:
            tok = _norm_token(el)
            if tok:
                forbidden.add(tok)
    return forbidden


def resolve_plan_archetype(
    plan: Mapping[str, Any],
    pack: Optional[GenrePackV1] = None,
    *,
    search_dirs: Optional[Sequence[Union[str, Path]]] = None,
    include_user_dir: bool = True,
) -> Optional[GenreArchetypeV1]:
    """Resolve an archetype declared on *plan* strictly within *pack.id*'s own archetypes.

    Reads ``"archetype:<id>"`` entries from ``plan["influences"]`` (or an explicit
    ``plan["archetype_id"]`` if present). Only returns an archetype whose
    ``arch.genre_id == pack.id`` — cross-genre archetype claims are rejected.
    """
    if pack is None or not isinstance(plan, Mapping):
        return None

    claimed_ids: List[str] = []
    explicit_id = plan.get("archetype_id")
    if isinstance(explicit_id, str) and explicit_id.strip():
        claimed_ids.append(normalize_genre_key(explicit_id))

    influences = plan.get("influences")
    if isinstance(influences, Sequence) and not isinstance(influences, (str, bytes)):
        for item in influences:
            if not isinstance(item, str):
                continue
            text = item.strip()
            if text.lower().startswith("archetype:"):
                aid = normalize_genre_key(text.split(":", 1)[1])
                if aid and aid not in claimed_ids:
                    claimed_ids.append(aid)

    if not claimed_ids:
        return None

    pack_archetypes = list_genre_archetypes(
        pack.id,
        search_dirs=search_dirs,
        include_user_dir=include_user_dir,
    )
    by_id = {
        normalize_genre_key(a.id): a
        for a in pack_archetypes
        if normalize_genre_key(a.genre_id) == normalize_genre_key(pack.id)
    }
    for cid in claimed_ids:
        matched = by_id.get(cid)
        if matched is not None:
            return matched
    return None


def effective_mandatory_slots(
    pack: GenrePackV1,
    archetype: Optional[GenreArchetypeV1] = None,
) -> List[Tuple[str, str, Set[str]]]:
    """Compute ``[(req_token, required_role, accepted_exact_tokens), ...]`` for *pack*.

    - Exact-token accepted sets only (never substring matched).
    - Forbidden tokens from *pack* are always subtracted.
    - When *archetype* matches ``pack.id``, adds the archetype's role instrument and
      pattern hint for that role (substituting the role's instrument without ever
      removing the mandatory slot).
    """
    forbidden = _pack_forbidden_tokens(pack)
    valid_arch = (
        archetype
        if (
            archetype is not None
            and normalize_genre_key(archetype.genre_id) == normalize_genre_key(pack.id)
        )
        else None
    )

    slots: List[Tuple[str, str, Set[str]]] = []
    for raw_req in pack.roles.mandatory_instruments:
        req = _norm_token(raw_req)
        if not req:
            continue

        req_role = INSTRUMENT_TO_ROLE.get(req, "")
        if not req_role:
            for r_name, spec in pack.roles.role_specs.items():
                if _norm_token(spec.default_instrument) == req:
                    req_role = normalize_track_role(r_name)
                    break

        accepted: Set[str] = {req}
        accepted.update(MANDATORY_EQUIVALENTS.get(req, ()))

        # Pull role_specs default + allowed_instruments when req is that role's default
        # or a generic kit drum element (never leaking generic "drums" into kebero/shaker)
        if req_role and req_role in pack.roles.role_specs:
            rspec = pack.roles.role_specs[req_role]
            spec_default = _norm_token(rspec.default_instrument)
            if spec_default == req or (req_role == "drums" and req in _KIT_DRUM_ELEMENTS):
                if spec_default:
                    accepted.add(spec_default)
                for al in rspec.allowed_instruments:
                    al_tok = _norm_token(al)
                    if al_tok:
                        accepted.add(al_tok)
                for ph in rspec.pattern_hints:
                    ph_tok = _norm_token(ph)
                    if ph_tok:
                        accepted.add(ph_tok)

        # Archetype substitution (only when archetype.genre_id == pack.id)
        if valid_arch is not None and req_role:
            arch_inst = _norm_token(valid_arch.role_instruments.get(req_role))
            if arch_inst and (req_role != "drums" or req in _KIT_DRUM_ELEMENTS or arch_inst in accepted):
                accepted.add(arch_inst)
            arch_hint = _norm_token(valid_arch.pattern_hints.get(req_role))
            if arch_hint and (req_role != "drums" or req in _KIT_DRUM_ELEMENTS):
                accepted.add(arch_hint)

        accepted -= forbidden
        slots.append((req, req_role, accepted))

    return slots


def _suggest_instrument_for_slot(
    req: str,
    req_role: str,
    pack: GenrePackV1,
    archetype: Optional[GenreArchetypeV1],
    forbidden: Set[str],
) -> str:
    if (
        archetype is not None
        and normalize_genre_key(archetype.genre_id) == normalize_genre_key(pack.id)
        and req_role
    ):
        arch_inst = _norm_token(archetype.role_instruments.get(req_role))
        if arch_inst and arch_inst not in forbidden:
            if req_role != "drums" or req in _KIT_DRUM_ELEMENTS:
                return arch_inst
    if req in _KIT_DRUM_ELEMENTS and "drums" in pack.roles.role_specs:
        drum_def = _norm_token(pack.roles.role_specs["drums"].default_instrument)
        if drum_def and drum_def not in forbidden:
            return drum_def
    return req


def find_unsatisfied_mandatory(
    pack: GenrePackV1,
    *,
    tracks: Optional[Sequence[Mapping[str, Any]]] = None,
    instruments: Optional[Sequence[str]] = None,
    drum_elements: Optional[Sequence[str]] = None,
    patterns: Optional[Sequence[str]] = None,
    archetype: Optional[GenreArchetypeV1] = None,
) -> List[Tuple[str, str, str]]:
    """Return ``[(req_token, required_role, suggested_instrument), ...]`` for missing slots.

    When *tracks* is supplied, matching is strictly **role-gated** and **exact-token**
    (no substring matching; forbidden tokens never satisfy a requirement).
    When *tracks* is ``None``, checks exact tokens across *instruments* / *drum_elements*
    / *patterns* (minus forbidden) for backward compatibility with flat-list callers.
    """
    forbidden = _pack_forbidden_tokens(pack)
    slots = effective_mandatory_slots(pack, archetype=archetype)
    missing: List[Tuple[str, str, str]] = []

    if tracks is not None:
        normalized_tracks: List[Tuple[str, str, str]] = []
        for tr in tracks:
            if not isinstance(tr, Mapping):
                continue
            t_role = normalize_track_role(str(tr.get("role") or ""))
            t_inst = _norm_token(tr.get("instrument"))
            t_pat = _norm_token(tr.get("pattern_hint"))
            normalized_tracks.append((t_role, t_inst, t_pat))

        for req, req_role, accepted in slots:
            if req in forbidden:
                continue
            satisfied = False
            for t_role, t_inst, t_pat in normalized_tracks:
                if req_role and t_role != req_role:
                    continue
                if t_inst and t_inst not in forbidden and t_inst in accepted:
                    satisfied = True
                    break
                if t_pat and t_pat not in forbidden and t_pat in accepted:
                    satisfied = True
                    break
            if not satisfied:
                suggested = _suggest_instrument_for_slot(req, req_role, pack, archetype, forbidden)
                missing.append((req, req_role or "keys", suggested))
        return missing

    # Legacy flat-list path (tracks=None): exact-token matching with forbidden subtracted
    clean_insts = {_norm_token(x) for x in (instruments or ()) if _norm_token(x)} - forbidden
    clean_drums = {_norm_token(x) for x in (drum_elements or ()) if _norm_token(x)} - forbidden
    clean_pats = {_norm_token(x) for x in (patterns or ()) if _norm_token(x)} - forbidden
    all_clean = clean_insts | clean_drums | clean_pats

    for req, req_role, accepted in slots:
        if req in forbidden:
            continue
        if not all_clean.intersection(accepted):
            suggested = _suggest_instrument_for_slot(req, req_role, pack, archetype, forbidden)
            missing.append((req, req_role or "keys", suggested))
    return missing


def track_active_in_section(
    track: Mapping[str, Any],
    section: Mapping[str, Any],
) -> bool:
    """Return True if *track* is active in *section* (honoring both name & type keys).

    Resolution priority:
    1. Exact normalized ``section["name"]`` match in ``track["activation"]``
    2. ``"solo"`` activation entry when ``"solo"`` appears in ``section["name"]``
    3. Exact normalized ``section["type"]`` match in ``track["activation"]``
    4. Default ``True`` when ``activation`` is absent or does not mention this section.
    """
    raw_act = track.get("activation")
    if not isinstance(raw_act, Sequence) or isinstance(raw_act, (str, bytes)) or not raw_act:
        return True

    act_map: Dict[str, bool] = {}
    for entry in raw_act:
        if isinstance(entry, Mapping):
            key = normalize_genre_key(str(entry.get("section") or ""))
            if key:
                act_map[key] = bool(entry.get("active", True))
        else:
            sec_attr = getattr(entry, "section", None)
            if sec_attr:
                key = normalize_genre_key(str(sec_attr))
                if key:
                    act_map[key] = bool(getattr(entry, "active", True))

    if not act_map:
        return True

    sec_name = normalize_genre_key(str(section.get("name") or ""))
    sec_type = normalize_genre_key(str(section.get("type") or ""))

    if sec_name and sec_name in act_map:
        return act_map[sec_name]
    if sec_name and "solo" in sec_name and "solo" in act_map:
        return act_map["solo"]
    if sec_type and sec_type in act_map:
        return act_map[sec_type]
    return True


__all__ = [
    "MANDATORY_EQUIVALENTS",
    "INSTRUMENT_TO_ROLE",
    "normalize_track_role",
    "resolve_plan_archetype",
    "effective_mandatory_slots",
    "find_unsatisfied_mandatory",
    "track_active_in_section",
]
