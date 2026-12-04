"""Runtime Bridge between ``multimodal_gen`` and pure-Python ``apollo_colab_kit.genre_packs``.

Provides cached Tier-0/1/2 resolution, prompt genre detection, Roman-numeral
cycle parsing, Euclidean/step-grid timeline decoding, and authoritative scale
interval lookup (preserving ethnomusicological Ethiopian *qenet* intervals)
with safe fallback so legacy tests never break.
"""

from __future__ import annotations

import re
from pathlib import Path
from typing import Any, Dict, List, Optional, Sequence, Tuple, Union

from .utils import normalize_genre

# Authoritative ethnomusicological qenet intervals (synced 1:1 with ethiopian_sot.QENET_INTERVALS)
_QENET_INTERVALS_FALLBACK: Dict[str, Tuple[int, ...]] = {
    "tizita_major": (0, 2, 4, 7, 9),
    "tizita_minor": (0, 2, 3, 7, 8),
    "bati_major": (0, 4, 5, 7, 11),
    "bati_minor": (0, 3, 5, 7, 10),
    "ambassel": (0, 1, 5, 7, 8),
    "anchihoye": (0, 1, 5, 6, 9),
}


def _get_qenet_intervals() -> Dict[str, Tuple[int, ...]]:
    try:
        from .ethiopian_sot import QENET_INTERVALS

        return QENET_INTERVALS
    except Exception:
        return _QENET_INTERVALS_FALLBACK

# =============================================================================
# OPTIONAL PURE-PYTHON ``apollo_colab_kit.genre_packs`` IMPORT
# =============================================================================

_PACK_TYPE: Optional[type] = None
_RECIPE_TYPE: Optional[type] = None
_ARCHETYPE_TYPE: Optional[type] = None

try:
    from apollo_colab_kit.genre_mix import (
        GenreMixRecipeV1,
        GenreMixSlotsV1,
        compose_genre_mix as _kit_compose_mix,
    )
    from apollo_colab_kit.genre_packs import (
        GenrePackV1,
        clear_genre_pack_cache as _clear_kit_cache,
        compile_tier0_local_brief as _kit_compile_tier0,
        compile_tier1_frontier_brief as _kit_compile_tier1,
        compile_tier2_runtime_spec as _kit_compile_tier2,
        get_all_genre_aliases as _kit_get_all_aliases,
        list_genre_packs as _kit_list_packs,
        normalize_genre_key as _kit_normalize_key,
        resolve_genre_pack as _kit_resolve_pack,
    )

    _PACK_TYPE = GenrePackV1
    _RECIPE_TYPE = GenreMixRecipeV1
    _GENRE_PACKS_AVAILABLE = True
except Exception:  # pragma: no cover - defensive fallback if kit absent
    GenreMixRecipeV1 = Any  # type: ignore[misc,assignment]
    GenreMixSlotsV1 = Any  # type: ignore[misc,assignment]
    _kit_compose_mix = None  # type: ignore[assignment]
    GenrePackV1 = Any  # type: ignore[misc,assignment]
    _clear_kit_cache = None  # type: ignore[assignment]
    _kit_compile_tier0 = None  # type: ignore[assignment]
    _kit_compile_tier1 = None  # type: ignore[assignment]
    _kit_compile_tier2 = None  # type: ignore[assignment]
    _kit_get_all_aliases = None  # type: ignore[assignment]
    _kit_list_packs = None  # type: ignore[assignment]
    _kit_normalize_key = None  # type: ignore[assignment]
    _kit_resolve_pack = None  # type: ignore[assignment]
    _GENRE_PACKS_AVAILABLE = False

try:
    from apollo_colab_kit.genre_packs import (
        GenreArchetypeV1,
        list_genre_archetypes as _kit_list_archetypes,
        select_genre_archetype as _kit_select_archetype,
    )

    _ARCHETYPE_TYPE = GenreArchetypeV1
except Exception:  # pragma: no cover - graceful fallback before archetype engine is installed
    GenreArchetypeV1 = Any  # type: ignore[misc,assignment]
    _kit_list_archetypes = None  # type: ignore[assignment]
    _kit_select_archetype = None  # type: ignore[assignment]
    _ARCHETYPE_TYPE = None


# Process-level Tier-2 runtime spec cache keyed by normalized lookup token (default search dirs only)
_TIER2_CACHE: Dict[str, Optional[Dict[str, Any]]] = {}

ROCK_FAMILY_IDS = frozenset(
    {
        "rock",
        "classic_rock",
        "grunge",
        "punk_rock",
        "indie_rock",
        "alternative_rock",
    }
)

_KEY_TO_PC: Dict[str, int] = {
    "C": 0, "B#": 0, "C#": 1, "Db": 1, "D": 2, "D#": 3, "Eb": 3,
    "E": 4, "Fb": 4, "F": 5, "E#": 5, "F#": 6, "Gb": 6, "G": 7,
    "G#": 8, "Ab": 8, "A": 9, "A#": 10, "Bb": 10, "B": 11, "Cb": 11,
}


def is_genre_packs_available() -> bool:
    """Return True if ``apollo_colab_kit.genre_packs`` is importable."""
    return _GENRE_PACKS_AVAILABLE


def clear_adapter_cache() -> None:
    """Clear both the adapter's Tier-2 cache and the underlying GenrePack registry cache."""
    _TIER2_CACHE.clear()
    if _clear_kit_cache is not None:
        _clear_kit_cache()


def _normalize_lookup(raw: Optional[str]) -> str:
    text = str(raw or "").strip()
    if not text:
        return ""
    if _kit_normalize_key is not None:
        return _kit_normalize_key(text)
    return normalize_genre(text)


def resolve_pack(
    genre_or_alias: Optional[str],
    *,
    search_dirs: Optional[Sequence[Union[str, Path]]] = None,
    include_user_dir: bool = True,
) -> Optional[Any]:
    """Resolve a genre ID or alias to a ``GenrePackV1`` (or ``None`` if unknown/unavailable)."""
    if not _GENRE_PACKS_AVAILABLE or _kit_resolve_pack is None:
        return None
    raw = str(genre_or_alias or "").strip()
    if not raw:
        return None
    try:
        pack = _kit_resolve_pack(
            raw,
            search_dirs=search_dirs,
            include_user_dir=include_user_dir,
            strict=False,
        )
        if pack is not None:
            return pack
        norm = normalize_genre(raw)
        if norm and norm != raw:
            return _kit_resolve_pack(
                norm,
                search_dirs=search_dirs,
                include_user_dir=include_user_dir,
                strict=False,
            )
    except Exception:
        return None
    return None


GenreOrMixInput = Union[str, GenreMixRecipeV1, GenrePackV1, Dict[str, Any], None]


def resolve_genre_or_mix(
    genre_or_recipe: GenreOrMixInput,
    *,
    search_dirs: Optional[Sequence[Union[str, Path]]] = None,
    include_user_dir: bool = True,
    strict: bool = False,
) -> Optional[Any]:
    """Resolve either a single genre string, a ``GenrePackV1``, or a ``GenreMixRecipeV1`` / dict.

    Allows Tier-0/1/2 compilers and runtime strategies to consume single genres
    and pure-Python role-slot mixed recipes interchangeably.
    """
    if not _GENRE_PACKS_AVAILABLE or genre_or_recipe is None:
        return None

    # Already a resolved GenrePackV1
    if _PACK_TYPE is not None and isinstance(genre_or_recipe, _PACK_TYPE):
        return genre_or_recipe

    # Role-Slot GenreMixRecipeV1 or recipe dictionary
    is_recipe_obj = _RECIPE_TYPE is not None and isinstance(genre_or_recipe, _RECIPE_TYPE)
    if is_recipe_obj or isinstance(genre_or_recipe, dict):
        if _kit_compose_mix is None:
            return None
        try:
            recipe_arg: Any = genre_or_recipe
            return _kit_compose_mix(
                recipe_arg,
                search_dirs=search_dirs,
                include_user_dir=include_user_dir,
            )
        except Exception:
            if strict:
                raise
            return None

    if isinstance(genre_or_recipe, str):
        if strict and _kit_resolve_pack is not None:
            return _kit_resolve_pack(
                genre_or_recipe,
                search_dirs=search_dirs,
                include_user_dir=include_user_dir,
                strict=True,
            )
        return resolve_pack(
            genre_or_recipe,
            search_dirs=search_dirs,
            include_user_dir=include_user_dir,
        )

    return None


def _resolve_genre_id_for_archetype(
    genre_or_recipe: GenreOrMixInput,
    *,
    search_dirs: Optional[Sequence[Union[str, Path]]] = None,
    include_user_dir: bool = True,
) -> Optional[str]:
    if genre_or_recipe is None:
        return None
    if isinstance(genre_or_recipe, str):
        pack = resolve_pack(
            genre_or_recipe,
            search_dirs=search_dirs,
            include_user_dir=include_user_dir,
        )
        if pack is not None:
            return str(pack.id)
        return _normalize_lookup(genre_or_recipe) or None
    pack = resolve_genre_or_mix(
        genre_or_recipe,
        search_dirs=search_dirs,
        include_user_dir=include_user_dir,
    )
    if pack is not None:
        base_id = str(getattr(pack, "id", "") or "").strip()
        if base_id and base_id != "custom_mix":
            return base_id
        extends_id = str(getattr(pack, "extends", "") or "").strip()
        if extends_id:
            return extends_id
    if isinstance(genre_or_recipe, dict):
        base_genre = str(genre_or_recipe.get("base_genre") or "").strip()
        if base_genre:
            return _normalize_lookup(base_genre) or None
    return None


def list_runtime_archetypes(
    genre_or_recipe: GenreOrMixInput,
    *,
    search_dirs: Optional[Sequence[Union[str, Path]]] = None,
    include_user_dir: bool = True,
) -> List[Any]:
    """Return all registered ``GenreArchetypeV1`` entries for a genre or mix recipe."""
    if not _GENRE_PACKS_AVAILABLE or _kit_list_archetypes is None:
        return []
    genre_id = _resolve_genre_id_for_archetype(
        genre_or_recipe,
        search_dirs=search_dirs,
        include_user_dir=include_user_dir,
    )
    if not genre_id:
        return []
    try:
        return list(
            _kit_list_archetypes(
                genre_id,
                search_dirs=search_dirs,
                include_user_dir=include_user_dir,
            )
        )
    except Exception:
        return []


def select_runtime_archetype(
    genre_or_recipe: GenreOrMixInput,
    *,
    seed: Optional[int] = None,
    prompt: str = "",
    recent_archetype_ids: Optional[Sequence[str]] = None,
    search_dirs: Optional[Sequence[Union[str, Path]]] = None,
    include_user_dir: bool = True,
) -> Optional[Any]:
    """Select a ``GenreArchetypeV1`` for *genre_or_recipe*, honoring prompt keywords and avoiding recent repeats."""
    if not _GENRE_PACKS_AVAILABLE or _kit_select_archetype is None:
        return None
    genre_id = _resolve_genre_id_for_archetype(
        genre_or_recipe,
        search_dirs=search_dirs,
        include_user_dir=include_user_dir,
    )
    if not genre_id:
        return None
    try:
        return _kit_select_archetype(
            genre_id,
            seed=seed,
            prompt=prompt,
            avoid_ids=list(recent_archetype_ids) if recent_archetype_ids else None,
            search_dirs=search_dirs,
            include_user_dir=include_user_dir,
        )
    except Exception:
        return None


def _coerce_archetype_arg(
    pack: Any,
    archetype: Optional[Any],
    *,
    search_dirs: Optional[Sequence[Union[str, Path]]] = None,
    include_user_dir: bool = True,
) -> Optional[Any]:
    if archetype is None:
        return None
    if isinstance(archetype, str):
        target = _normalize_lookup(archetype)
        if not target:
            return None
        pack_id = str(getattr(pack, "id", "") or "").strip()
        for cand in list_runtime_archetypes(
            pack_id,
            search_dirs=search_dirs,
            include_user_dir=include_user_dir,
        ):
            if _normalize_lookup(str(getattr(cand, "id", ""))) == target:
                return cand
        return None
    return archetype


def get_runtime_spec(
    genre_or_alias: GenreOrMixInput,
    *,
    archetype: Optional[Any] = None,
    search_dirs: Optional[Sequence[Union[str, Path]]] = None,
    include_user_dir: bool = True,
) -> Optional[Dict[str, Any]]:
    """Return the compiled Tier-2 runtime dictionary for a genre or mix recipe, or ``None``."""
    if not _GENRE_PACKS_AVAILABLE or _kit_compile_tier2 is None:
        return None

    if not isinstance(genre_or_alias, str):
        pack = resolve_genre_or_mix(
            genre_or_alias,
            search_dirs=search_dirs,
            include_user_dir=include_user_dir,
        )
        if pack is None:
            return None
        resolved_arch = _coerce_archetype_arg(
            pack,
            archetype,
            search_dirs=search_dirs,
            include_user_dir=include_user_dir,
        )
        try:
            if resolved_arch is not None:
                return _kit_compile_tier2(pack, archetype=resolved_arch)
            return _kit_compile_tier2(pack)
        except Exception:
            return None

    key = _normalize_lookup(genre_or_alias)
    if not key:
        return None

    use_cache = search_dirs is None and include_user_dir and archetype is None
    if use_cache and key in _TIER2_CACHE:
        return _TIER2_CACHE[key]

    pack = resolve_pack(
        genre_or_alias,
        search_dirs=search_dirs,
        include_user_dir=include_user_dir,
    )
    if pack is None:
        if use_cache:
            _TIER2_CACHE[key] = None
        return None

    resolved_arch = _coerce_archetype_arg(
        pack,
        archetype,
        search_dirs=search_dirs,
        include_user_dir=include_user_dir,
    )
    try:
        if resolved_arch is not None:
            spec = _kit_compile_tier2(pack, archetype=resolved_arch)
        else:
            spec = _kit_compile_tier2(pack)
    except Exception:
        return None

    if use_cache:
        _TIER2_CACHE[key] = spec
        pack_id = str(spec.get("id") or "")
        if pack_id:
            _TIER2_CACHE[pack_id] = spec
    return spec


def compile_local_brief(
    genre_or_alias: GenreOrMixInput,
    *,
    archetype: Optional[Any] = None,
    search_dirs: Optional[Sequence[Union[str, Path]]] = None,
    include_user_dir: bool = True,
) -> Optional[str]:
    """Compile a Tier-0 (~150-220 token) Gemma 4 DNA card for a genre or mix recipe."""
    if not _GENRE_PACKS_AVAILABLE or _kit_compile_tier0 is None:
        return None
    pack = resolve_genre_or_mix(
        genre_or_alias,
        search_dirs=search_dirs,
        include_user_dir=include_user_dir,
    )
    if pack is None:
        return None
    resolved_arch = _coerce_archetype_arg(
        pack,
        archetype,
        search_dirs=search_dirs,
        include_user_dir=include_user_dir,
    )
    try:
        if resolved_arch is not None:
            return _kit_compile_tier0(pack, archetype=resolved_arch)
        return _kit_compile_tier0(pack)
    except Exception:
        return None


def compile_frontier_brief(
    genre_or_alias: GenreOrMixInput,
    *,
    archetype: Optional[Any] = None,
    search_dirs: Optional[Sequence[Union[str, Path]]] = None,
    include_user_dir: bool = True,
) -> Optional[str]:
    """Compile a Tier-1 (~450-650 token) Frontier ACP/BYOK producer brief for a genre or mix recipe."""
    if not _GENRE_PACKS_AVAILABLE or _kit_compile_tier1 is None:
        return None
    pack = resolve_genre_or_mix(
        genre_or_alias,
        search_dirs=search_dirs,
        include_user_dir=include_user_dir,
    )
    if pack is None:
        return None
    resolved_arch = _coerce_archetype_arg(
        pack,
        archetype,
        search_dirs=search_dirs,
        include_user_dir=include_user_dir,
    )
    try:
        if resolved_arch is not None:
            return _kit_compile_tier1(pack, archetype=resolved_arch)
        return _kit_compile_tier1(pack)
    except Exception:
        return None


def list_registered_pack_ids(
    *,
    search_dirs: Optional[Sequence[Union[str, Path]]] = None,
    include_user_dir: bool = True,
) -> List[str]:
    """Return sorted list of all concrete ``GenrePackV1`` IDs."""
    if not _GENRE_PACKS_AVAILABLE or _kit_list_packs is None:
        return []
    try:
        return [
            p.id
            for p in _kit_list_packs(
                include_abstract=False,
                search_dirs=search_dirs,
                include_user_dir=include_user_dir,
            )
        ]
    except Exception:
        return []


def detect_genre_from_prompt(
    prompt: str,
    *,
    genre_hint: Optional[str] = None,
    search_dirs: Optional[Sequence[Union[str, Path]]] = None,
    include_user_dir: bool = True,
) -> Optional[str]:
    """Detect a canonical ``GenrePackV1.id`` from *genre_hint* or free-text *prompt*.

    Resolution priority:
    1. Explicit *genre_hint* resolved directly against ``GenrePackRegistry``.
    2. Longest token-bounded match in *prompt* against all registered pack IDs & aliases
       (so ``"dark trap"`` resolves to ``dark_trap`` before ``trap`` and
       ``"classic rock"`` resolves to ``classic_rock`` before ``rock``).
    """
    if not _GENRE_PACKS_AVAILABLE or _kit_get_all_aliases is None:
        return None

    if genre_hint:
        pack = resolve_pack(
            genre_hint,
            search_dirs=search_dirs,
            include_user_dir=include_user_dir,
        )
        if pack is not None:
            return str(pack.id)

    text = str(prompt or "").strip()
    if not text:
        return None

    # Normalize prompt text into space-delimited lowercase tokens for clean word-boundary matching
    norm_prompt = f" {_normalize_lookup(text).replace('_', ' ')} "
    if len(norm_prompt.strip()) < 2:
        return None

    try:
        alias_map = _kit_get_all_aliases(
            search_dirs=search_dirs,
            include_user_dir=include_user_dir,
        )
    except Exception:
        return None

    # Sort longest aliases first so specific subgenres win over generic parent names
    sorted_aliases = sorted(
        ((alias.replace("_", " "), canonical) for alias, canonical in alias_map.items() if alias),
        key=lambda item: (-len(item[0]), item[0]),
    )
    for phrase, canonical in sorted_aliases:
        if len(phrase) < 3:
            continue
        if f" {phrase} " in norm_prompt:
            return canonical

    return None


# =============================================================================
# FAMILY / SCALE / TIMELINE / ROMAN-NUMERAL RUNTIME HELPERS
# =============================================================================


def is_rock_family_genre(genre: Optional[str], spec: Optional[Dict[str, Any]] = None) -> bool:
    """Return True if *genre* (or *spec*) belongs to the rock family (all 5 subgenres + custom)."""
    g = _normalize_lookup(genre)
    if g in ROCK_FAMILY_IDS or "rock" in g or g in ("grunge", "punk"):
        return True
    if spec:
        family = str(spec.get("family") or "").strip().lower()
        extends = str(spec.get("extends") or "").strip().lower()
        if family == "rock" or "rock" in extends:
            return True
    return False


def is_ethiopian_pack(genre: Optional[str], spec: Optional[Dict[str, Any]] = None) -> bool:
    """Return True if *genre* or *spec* belongs to the Ethiopian *qenet* family."""
    g = _normalize_lookup(genre)
    if g in ("ethio_jazz", "ethiopian_traditional", "eskista", "ethiopian", "tezeta_6_8", "tezeta"):
        return True
    if spec:
        if str(spec.get("family") or "").strip().lower() == "ethiopian":
            return True
        if (spec.get("harmony") or {}).get("qenet_mode"):
            return True
    return False


def get_pack_scale_intervals(
    genre: Optional[str],
    mode: Optional[str] = None,
    *,
    runtime_spec: Optional[Dict[str, Any]] = None,
    search_dirs: Optional[Sequence[Union[str, Path]]] = None,
) -> Optional[Tuple[int, ...]]:
    """Resolve exact semitone scale intervals from a GenrePack (matching ``ethiopian_sot`` for qenet)."""
    spec = runtime_spec or get_runtime_spec(genre, search_dirs=search_dirs)
    if not spec:
        return None
    harmony = spec.get("harmony") or {}
    qenet_mode = harmony.get("qenet_mode")
    mode_norm = str(mode or "").strip().lower()

    qenet_table = _get_qenet_intervals()

    # Check scale_systems for explicit mode / qenet match first
    systems = harmony.get("scale_systems") or []
    if mode_norm:
        for sys_item in systems:
            name = str(sys_item.get("name") or "").strip().lower()
            fallback = str(sys_item.get("score_plan_mode_fallback") or "").strip().lower()
            if name == mode_norm:
                if name in qenet_table:
                    return qenet_table[name]
                ivs = sys_item.get("intervals")
                if ivs:
                    return tuple(int(x) % 12 for x in ivs)
            if fallback == mode_norm and name in qenet_table:
                return qenet_table[name]
        for sys_item in systems:
            fallback = str(sys_item.get("score_plan_mode_fallback") or "").strip().lower()
            if fallback == mode_norm:
                ivs = sys_item.get("intervals")
                if ivs:
                    return tuple(int(x) % 12 for x in ivs)

    # Default to primary_scale (enforcing authoritative ethiopian_sot qenet intervals)
    primary = harmony.get("primary_scale") or {}
    prim_name = str(primary.get("name") or qenet_mode or "").strip().lower()
    if prim_name in qenet_table:
        return qenet_table[prim_name]
    prim_ivs = primary.get("intervals")
    if prim_ivs:
        return tuple(int(x) % 12 for x in prim_ivs)
    if qenet_mode and str(qenet_mode).lower() in qenet_table:
        return qenet_table[str(qenet_mode).lower()]
    return None


def get_pack_pitch_classes(
    genre: Optional[str],
    key: str,
    mode: Optional[str] = None,
    *,
    runtime_spec: Optional[Dict[str, Any]] = None,
    search_dirs: Optional[Sequence[Union[str, Path]]] = None,
) -> Optional[Tuple[int, ...]]:
    """Return tonic-transposed pitch classes (0..11) from a GenrePack's scale system."""
    intervals = get_pack_scale_intervals(
        genre,
        mode=mode,
        runtime_spec=runtime_spec,
        search_dirs=search_dirs,
    )
    if not intervals:
        return None
    k = str(key or "C").strip()
    tonic = _KEY_TO_PC.get(k, _KEY_TO_PC.get(k[:1].upper(), 0))
    return tuple((tonic + iv) % 12 for iv in intervals)


# Roman-numeral chord symbol parser (e.g. "i9", "IV13", "bVIImaj9", "bVImaj7", "Vsus4", "iiø7", "i5")
_ROMAN_RE = re.compile(
    r"^(?P<acc>bb|##|b|#)?(?P<num>VII|VI|IV|V|III|II|I|vii|vi|iv|v|iii|ii|i)(?P<qual>.*)$"
)

_ROMAN_TO_SEMI: Dict[str, int] = {
    "I": 0,
    "II": 2,
    "III": 4,
    "IV": 5,
    "V": 7,
    "VI": 9,
    "VII": 11,
}


def parse_roman_numeral_symbol(symbol: str) -> Optional[Tuple[int, str, str]]:
    """Parse a GenrePack Roman numeral token into ``(semitone_offset, quality, function)``.

    Examples:
        ``"i9"`` -> ``(0, "m9", "T")``
        ``"IV13"`` -> ``(5, "13", "PD")``
        ``"bVIImaj9"`` -> ``(10, "maj9", "MI")``
        ``"bVImaj7"`` -> ``(8, "maj7", "MI")``
        ``"Vsus4"`` -> ``(7, "sus4", "D")``
        ``"i5"`` -> ``(0, "5", "T")``
        ``"iiø7"`` -> ``(2, "m7b5", "PD")``
        ``"bII"`` -> ``(1, "", "MI")``
    """
    cleaned = str(symbol or "").strip()
    if not cleaned:
        return None
    # Strip secondary dominant slash target for root parsing (e.g. "V7/ii" -> "V7")
    is_sec_dom = "/" in cleaned
    base_token = cleaned.split("/", 1)[0].strip()
    m = _ROMAN_RE.match(base_token)
    if not m:
        return None

    acc = m.group("acc") or ""
    num = m.group("num")
    qual_raw = (m.group("qual") or "").strip()

    is_lower = num.islower()
    semi = _ROMAN_TO_SEMI[num.upper()]
    if acc == "b":
        semi = (semi - 1) % 12
    elif acc == "bb":
        semi = (semi - 2) % 12
    elif acc == "#":
        semi = (semi + 1) % 12
    elif acc == "##":
        semi = (semi + 2) % 12

    # Normalize chord quality
    if qual_raw == "5":
        quality = "5"
    elif "ø" in qual_raw or "m7b5" in qual_raw:
        quality = "m7b5"
    elif qual_raw.startswith(("°", "o", "dim")):
        quality = "dim7" if "7" in qual_raw else "dim"
    elif qual_raw.startswith(("+", "aug")):
        quality = "aug"
    elif "sus2" in qual_raw:
        quality = "sus2"
    elif "sus" in qual_raw:
        quality = "sus4"
    elif qual_raw.startswith("maj") or qual_raw.startswith("M"):
        quality = qual_raw
    elif is_lower:
        if not qual_raw:
            quality = "m"
        elif qual_raw.startswith(("m", "min")):
            quality = qual_raw
        else:
            quality = f"m{qual_raw}"
    else:
        quality = qual_raw

    # Infer harmonic function
    if is_sec_dom:
        fn = "SD"
    elif acc:
        fn = "TR" if (semi == 1 and "7" in quality) else "MI"
    elif semi in (0, 3, 9):
        fn = "T"
    elif semi in (2, 5):
        fn = "PD"
    elif semi in (7, 11):
        fn = "D"
    else:
        fn = "MI"

    return (semi, quality, fn)


def parse_step_grid_beats(
    step_grid: str,
    beats_per_bar: float = 4.0,
) -> List[Tuple[float, float]]:
    """Decode a step-grid string (e.g. ``'X..o.xX..o.x'`` or ``'..x..x.X..x.xx..'``).

    Returns list of ``(beat_in_bar, velocity_weight)`` pairs:
        ``X`` -> 1.00 (strong accent)
        ``O`` -> 0.92 (open / secondary accent)
        ``x`` -> 0.78 (normal hit)
        ``o`` -> 0.62 (ghost / soft hit)
        ``.`` / ``-`` -> rest
    """
    tokens = [ch for ch in str(step_grid or "") if not ch.isspace()]
    if not tokens:
        return []
    n = len(tokens)
    step_beats = float(beats_per_bar) / float(n)
    weights = {"X": 1.0, "O": 0.92, "x": 0.78, "o": 0.62}
    hits: List[Tuple[float, float]] = []
    for idx, ch in enumerate(tokens):
        w = weights.get(ch)
        if w is not None:
            hits.append((round(idx * step_beats, 4), w))
    return hits


def euclidean_beats(
    k: int,
    n: int,
    rotation: int = 0,
    beats_per_bar: float = 4.0,
) -> List[Tuple[float, float]]:
    """Generate Bjorklund Euclidean rhythm ``E(k, n, rotation)`` as ``(beat_in_bar, weight)``."""
    if n <= 0 or k <= 0:
        return []
    k = min(k, n)
    # Deterministic evenly-spaced Bjorklund distribution
    pattern = [1 if ((i * k) % n) < k else 0 for i in range(n)]
    if rotation:
        rot = rotation % n
        pattern = pattern[-rot:] + pattern[:-rot]
    step_beats = float(beats_per_bar) / float(n)
    out: List[Tuple[float, float]] = []
    for idx, val in enumerate(pattern):
        if val:
            weight = 1.0 if idx == 0 else (0.88 if (idx * 2) % n == 0 else 0.74)
            out.append((round(idx * step_beats, 4), weight))
    return out


def extract_role_timelines(
    runtime_spec: Optional[Dict[str, Any]],
    role: str,
    beats_per_bar: float = 4.0,
) -> List[Tuple[str, List[Tuple[float, float]], bool]]:
    """Extract decoded ``(name, [(beat, weight), ...], mandatory)`` timelines for *role*."""
    if not runtime_spec:
        return []
    rhythm = runtime_spec.get("rhythm") or {}
    role_low = str(role or "").strip().lower()
    results: List[Tuple[str, List[Tuple[float, float]], bool]] = []
    for tl in rhythm.get("timelines") or []:
        if str(tl.get("role") or "").strip().lower() != role_low:
            continue
        name = str(tl.get("name") or role_low)
        mandatory = bool(tl.get("mandatory", False))
        hits: List[Tuple[float, float]] = []
        if tl.get("step_grid"):
            hits = parse_step_grid_beats(str(tl["step_grid"]), beats_per_bar=beats_per_bar)
        elif tl.get("euclidean"):
            k, n, rot = tl["euclidean"]
            hits = euclidean_beats(int(k), int(n), int(rot), beats_per_bar=beats_per_bar)
        if hits:
            results.append((name, hits, mandatory))
    return results


__all__ = [
    "ROCK_FAMILY_IDS",
    "GenreArchetypeV1",
    "GenreMixRecipeV1",
    "GenreMixSlotsV1",
    "GenreOrMixInput",
    "is_genre_packs_available",
    "clear_adapter_cache",
    "resolve_pack",
    "resolve_genre_or_mix",
    "list_runtime_archetypes",
    "select_runtime_archetype",
    "get_runtime_spec",
    "compile_local_brief",
    "compile_frontier_brief",
    "list_registered_pack_ids",
    "detect_genre_from_prompt",
    "is_rock_family_genre",
    "is_ethiopian_pack",
    "get_pack_scale_intervals",
    "get_pack_pitch_classes",
    "parse_roman_numeral_symbol",
    "parse_step_grid_beats",
    "euclidean_beats",
    "extract_role_timelines",
]
