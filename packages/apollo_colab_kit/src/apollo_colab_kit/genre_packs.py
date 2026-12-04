"""Pure-Python ``GenrePack v1`` Loader, DAG Inheritance/Mixin Resolver & 3-Tier Compiler.

Dependencies: Python stdlib + Pydantic v2 + PyYAML ONLY.
NEVER imports ``multimodal_gen`` or any heavy audio/ML libraries.

Resolution order (Blueprint §3.2):
    parent chain (root -> leaf, cycle-checked, max depth 6)
    -> mixins left-to-right (each recursively resolved)
    -> child fields

Merge semantics:
    - Dicts deep-merge (RFC 7396 style).
    - Scalars override.
    - Lists replace by default UNLESS the child value is a patch dict containing
      ``$add`` and/or ``$remove`` keys (preserving order & deduplicating).
    - ``abstract``, ``extends``, ``mixins``, and ``aliases`` are pack-local
      metadata (never leaked from parents/mixins to concrete child packs).

Drop-in overrides:
    Built-in packs live under ``configs/genre_packs/{base,mixins,genres}/*.yaml``.
    Local user/community drop-ins live in ``~/.apollo/genre_packs/`` (plus any
    custom ``search_dirs``) and override built-in packs of the same ``id`` or
    add brand-new genres with zero Python edits.
"""

from __future__ import annotations

import copy
import os
import re
from pathlib import Path
from typing import Any, Dict, Iterable, List, Literal, Optional, Sequence, Set, Tuple, TypeGuard, Union

import yaml

from .schemas.genre_pack import (
    GENRE_ARCHETYPE_SCHEMA_VERSION,
    GENRE_PACK_SCHEMA_VERSION,
    GenreArchetypeV1,
    GenrePackV1,
    validate_genre_archetype,
    validate_genre_pack,
)

MAX_INHERITANCE_DEPTH = 6
USER_GENRE_PACKS_DIR = Path.home() / ".apollo" / "genre_packs"

# Pack-local metadata keys that must NOT be inherited from parents or mixins
_NON_INHERITED_KEYS = frozenset({"id", "display_name", "abstract", "extends", "mixins", "aliases"})


class GenrePackError(ValueError):
    """Base error for ``GenrePack v1`` discovery, resolution, or validation failures."""


class GenrePackCycleError(GenrePackError):
    """Raised when ``extends`` or ``mixins`` form a cyclic dependency."""


class GenrePackDepthError(GenrePackError):
    """Raised when an inheritance chain exceeds ``MAX_INHERITANCE_DEPTH``."""


class GenrePackNotFoundError(GenrePackError):
    """Raised when a genre ID, alias, parent, or mixin cannot be resolved."""


def normalize_genre_key(raw: str) -> str:
    """Normalize a genre ID or alias into canonical snake_case lookup form."""
    s = str(raw or "").strip().lower()
    if not s:
        return ""
    s = s.replace("&", "_and_")
    s = s.replace("'", "")
    s = re.sub(r"[^a-z0-9]+", "_", s)
    s = re.sub(r"_+", "_", s).strip("_")
    return s


def _is_list_patch_dict(value: Any) -> TypeGuard[Dict[str, Any]]:
    if not isinstance(value, dict) or not value:
        return False
    return set(value.keys()).issubset({"$add", "$remove"})


def _apply_list_patch(base_list: List[Any], patch: Dict[str, Any]) -> List[Any]:
    result = copy.deepcopy(base_list)
    to_remove = patch.get("$remove") or []
    if not isinstance(to_remove, list):
        raise GenrePackError(f"$remove must be a list, got {type(to_remove).__name__}")
    if to_remove:
        result = [item for item in result if item not in to_remove]

    to_add = patch.get("$add") or []
    if not isinstance(to_add, list):
        raise GenrePackError(f"$add must be a list, got {type(to_add).__name__}")
    for item in to_add:
        if item not in result:
            result.append(copy.deepcopy(item))
    return result


def _materialize_list_patches(obj: Any) -> Any:
    """Recursively convert any remaining ``$add``/``$remove`` patch dicts into concrete lists."""
    if _is_list_patch_dict(obj):
        return _apply_list_patch([], obj)
    if isinstance(obj, dict):
        return {k: _materialize_list_patches(v) for k, v in obj.items()}
    if isinstance(obj, list):
        return [_materialize_list_patches(item) for item in obj]
    return copy.deepcopy(obj)


def _deep_merge(base: Dict[str, Any], overlay: Dict[str, Any]) -> Dict[str, Any]:
    """Deep-merge two raw YAML dictionaries with ``$add``/``$remove`` array patch support."""
    merged = copy.deepcopy(base)
    for key, val in overlay.items():
        if key in merged:
            prev = merged[key]
            if isinstance(prev, list) and _is_list_patch_dict(val):
                merged[key] = _apply_list_patch(prev, val)
            elif _is_list_patch_dict(prev) and _is_list_patch_dict(val):
                merged[key] = _apply_list_patch(_apply_list_patch([], prev), val)
            elif isinstance(prev, dict) and isinstance(val, dict) and not _is_list_patch_dict(val):
                merged[key] = _deep_merge(prev, val)
            else:
                merged[key] = copy.deepcopy(val)
        else:
            merged[key] = copy.deepcopy(val)
    return merged


def _strip_pack_local_meta(doc: Dict[str, Any]) -> Dict[str, Any]:
    return {k: copy.deepcopy(v) for k, v in doc.items() if k not in _NON_INHERITED_KEYS}


def find_builtin_genre_packs_dir() -> Optional[Path]:
    """Locate the repository's canonical ``configs/genre_packs`` directory."""
    env_override = os.environ.get("APOLLO_GENRE_PACKS_DIR", "").strip()
    if env_override:
        p = Path(env_override)
        if p.is_dir():
            return p

    # Walk upward from this file and from CWD looking for configs/genre_packs
    candidates: List[Path] = []
    here = Path(__file__).resolve()
    for parent in here.parents:
        candidates.append(parent / "configs" / "genre_packs")
    cwd = Path.cwd().resolve()
    candidates.append(cwd / "configs" / "genre_packs")
    for parent in cwd.parents:
        candidates.append(parent / "configs" / "genre_packs")

    for cand in candidates:
        if cand.is_dir():
            return cand
    return None


def _iter_yaml_files(root: Path) -> List[Path]:
    if not root.is_dir():
        return []
    files: List[Path] = []
    for ext in ("*.yaml", "*.yml"):
        for path in root.rglob(ext):
            try:
                rel_parts = [p.lower() for p in path.relative_to(root).parts[:-1]]
            except ValueError:
                rel_parts = []
            if "archetypes" in rel_parts:
                continue
            files.append(path)
    return sorted(set(files), key=lambda p: str(p).lower())


def _iter_archetype_yaml_files(root: Path) -> List[Path]:
    if not root.is_dir():
        return []
    target = root if root.name.lower() == "archetypes" else (root / "archetypes")
    if not target.is_dir():
        return []
    files: List[Path] = []
    for ext in ("*.yaml", "*.yml"):
        files.extend(target.rglob(ext))
    return sorted(set(files), key=lambda p: str(p).lower())


class GenrePackRegistry:
    """In-memory DAG resolver & lookup registry for ``GenrePack v1`` YAML files."""

    def __init__(
        self,
        raw_docs: Dict[str, Dict[str, Any]],
        source_paths: Optional[Dict[str, Path]] = None,
    ) -> None:
        self._raw_docs: Dict[str, Dict[str, Any]] = {
            k: copy.deepcopy(v) for k, v in raw_docs.items()
        }
        self._source_paths: Dict[str, Path] = dict(source_paths or {})
        self._resolved: Dict[str, GenrePackV1] = {}
        self._alias_index: Dict[str, str] = {}
        self._build_all()

    @classmethod
    def from_directories(
        cls,
        search_dirs: Optional[Sequence[Union[str, Path]]] = None,
        *,
        include_user_dir: bool = True,
        user_dir: Optional[Union[str, Path]] = None,
    ) -> "GenrePackRegistry":
        """Discover and merge YAML packs across ordered search directories.

        Later directories override earlier ones when pack ``id`` matches,
        enabling local drop-in overrides in ``~/.apollo/genre_packs/``.
        """
        ordered_dirs: List[Path] = []
        if search_dirs is not None:
            for d in search_dirs:
                ordered_dirs.append(Path(d))
        else:
            builtin = find_builtin_genre_packs_dir()
            if builtin is not None:
                ordered_dirs.append(builtin)

        if include_user_dir:
            u_dir = Path(user_dir) if user_dir is not None else USER_GENRE_PACKS_DIR
            if u_dir.is_dir():
                ordered_dirs.append(u_dir)

        raw_docs: Dict[str, Dict[str, Any]] = {}
        source_paths: Dict[str, Path] = {}
        for directory in ordered_dirs:
            for yaml_path in _iter_yaml_files(directory):
                data = yaml.safe_load(yaml_path.read_text(encoding="utf-8"))
                if not isinstance(data, dict):
                    raise GenrePackError(f"Expected YAML mapping in {yaml_path}")
                if data.get("schema_version") == GENRE_ARCHETYPE_SCHEMA_VERSION:
                    continue
                pack_id = str(data.get("id") or "").strip()
                if not pack_id:
                    raise GenrePackError(f"Missing required 'id' field in {yaml_path}")
                raw_docs[pack_id] = data
                source_paths[pack_id] = yaml_path

        return cls(raw_docs, source_paths=source_paths)

    def _resolve_raw_dict(
        self,
        pack_id: str,
        *,
        stack: Tuple[str, ...] = (),
        depth: int = 0,
    ) -> Dict[str, Any]:
        if pack_id in stack:
            cycle_path = " -> ".join([*stack, pack_id])
            raise GenrePackCycleError(f"Cyclic GenrePack inheritance/mixin detected: {cycle_path}")
        if depth > MAX_INHERITANCE_DEPTH:
            chain = " -> ".join([*stack, pack_id])
            raise GenrePackDepthError(
                f"GenrePack inheritance depth exceeded max ({MAX_INHERITANCE_DEPTH}): {chain}"
            )
        if pack_id not in self._raw_docs:
            raise GenrePackNotFoundError(f"Referenced GenrePack '{pack_id}' not found")

        raw = self._raw_docs[pack_id]
        next_stack = (*stack, pack_id)

        accumulated: Dict[str, Any] = {}

        # 1. Single-parent chain (root -> leaf)
        parent_id = raw.get("extends")
        if parent_id:
            parent_doc = self._resolve_raw_dict(str(parent_id), stack=next_stack, depth=depth + 1)
            accumulated = _deep_merge(accumulated, _strip_pack_local_meta(parent_doc))

        # 2. Mixins left-to-right
        mixins = raw.get("mixins") or []
        if not isinstance(mixins, list):
            raise GenrePackError(f"Pack '{pack_id}' mixins must be a list")
        for mixin_id in mixins:
            mixin_doc = self._resolve_raw_dict(str(mixin_id), stack=next_stack, depth=depth + 1)
            accumulated = _deep_merge(accumulated, _strip_pack_local_meta(mixin_doc))

        # 3. Child overrides (with explicit pack-local metadata preserved)
        child_body = _strip_pack_local_meta(raw)
        merged = _deep_merge(accumulated, child_body)

        # Attach pack-local identity & provenance metadata
        merged["schema_version"] = raw.get("schema_version", GENRE_PACK_SCHEMA_VERSION)
        merged["id"] = pack_id
        merged["version"] = raw.get("version", accumulated.get("version", "1.0.0"))
        merged["display_name"] = raw.get("display_name", pack_id.replace("_", " ").title())
        merged["abstract"] = bool(raw.get("abstract", False))
        merged["extends"] = parent_id if parent_id else None
        merged["mixins"] = list(mixins)
        merged["aliases"] = list(raw.get("aliases") or [])

        return merged

    def _build_all(self) -> None:
        self._resolved.clear()
        self._alias_index.clear()

        for pack_id in sorted(self._raw_docs.keys()):
            merged = _materialize_list_patches(self._resolve_raw_dict(pack_id))
            pack = validate_genre_pack(merged)
            self._resolved[pack.id] = pack

        # Build alias lookup index for concrete packs first, keeping canonical IDs authoritative
        for pack in self._resolved.values():
            if pack.abstract:
                continue
            self._alias_index[normalize_genre_key(pack.id)] = pack.id

        for pack in self._resolved.values():
            if pack.abstract:
                continue
            for alias in pack.aliases:
                norm = normalize_genre_key(alias)
                if norm and norm not in self._alias_index:
                    self._alias_index[norm] = pack.id

    def resolve(self, genre_id_or_alias: str, *, include_abstract: bool = False) -> GenrePackV1:
        """Resolve a canonical genre ID or alias to a validated ``GenrePackV1``."""
        pack = self.resolve_optional(genre_id_or_alias, include_abstract=include_abstract)
        if pack is None:
            raise GenrePackNotFoundError(f"Unknown GenrePack id or alias: {genre_id_or_alias!r}")
        return pack

    def resolve_optional(
        self,
        genre_id_or_alias: str,
        *,
        include_abstract: bool = False,
    ) -> Optional[GenrePackV1]:
        """Resolve a genre ID or alias, returning ``None`` if unregistered."""
        norm = normalize_genre_key(genre_id_or_alias)
        if not norm:
            return None
        canonical = self._alias_index.get(norm)
        if canonical is not None:
            return self._resolved[canonical]
        if include_abstract and norm in self._resolved:
            return self._resolved[norm]
        return None

    def list_packs(self, *, include_abstract: bool = False) -> List[GenrePackV1]:
        """Return sorted list of loaded ``GenrePackV1`` objects."""
        return [
            self._resolved[pid]
            for pid in sorted(self._resolved.keys())
            if include_abstract or not self._resolved[pid].abstract
        ]

    def list_ids(self, *, include_abstract: bool = False) -> List[str]:
        return [p.id for p in self.list_packs(include_abstract=include_abstract)]

    def get_all_aliases(self) -> Dict[str, str]:
        """Return mapping of every normalized alias (and canonical ID) -> canonical pack ID."""
        return dict(self._alias_index)

    def get_source_path(self, pack_id: str) -> Optional[Path]:
        return self._source_paths.get(pack_id)


# =============================================================================
# MODULE-LEVEL REGISTRY CACHE & PUBLIC FUNCTIONS
# =============================================================================

_DEFAULT_REGISTRIES: Dict[bool, GenrePackRegistry] = {}
_DEFAULT_ARCHETYPES: Dict[bool, Dict[str, List[GenreArchetypeV1]]] = {}


def clear_genre_pack_cache() -> None:
    """Clear the cached default ``GenrePackRegistry`` and archetype caches."""
    _DEFAULT_REGISTRIES.clear()
    _DEFAULT_ARCHETYPES.clear()


def load_genre_pack_registry(
    search_dirs: Optional[Sequence[Union[str, Path]]] = None,
    *,
    include_user_dir: bool = True,
    user_dir: Optional[Union[str, Path]] = None,
) -> GenrePackRegistry:
    """Load a fresh ``GenrePackRegistry`` from ``search_dirs`` (and optional user drop-in dir)."""
    return GenrePackRegistry.from_directories(
        search_dirs=search_dirs,
        include_user_dir=include_user_dir,
        user_dir=user_dir,
    )


def get_default_registry(*, include_user_dir: bool = True) -> GenrePackRegistry:
    """Return the process-cached default ``GenrePackRegistry``."""
    reg = _DEFAULT_REGISTRIES.get(include_user_dir)
    if reg is None:
        reg = load_genre_pack_registry(include_user_dir=include_user_dir)
        _DEFAULT_REGISTRIES[include_user_dir] = reg
    return reg


def resolve_genre_pack(
    genre_id_or_alias: str,
    *,
    search_dirs: Optional[Sequence[Union[str, Path]]] = None,
    include_user_dir: bool = True,
    include_abstract: bool = False,
    strict: bool = False,
) -> Optional[GenrePackV1]:
    """Resolve a genre ID or alias to a ``GenrePackV1`` (or ``None`` if unknown when ``strict=False``)."""
    reg = (
        get_default_registry(include_user_dir=include_user_dir)
        if search_dirs is None
        else load_genre_pack_registry(search_dirs=search_dirs, include_user_dir=include_user_dir)
    )
    if strict:
        return reg.resolve(genre_id_or_alias, include_abstract=include_abstract)
    return reg.resolve_optional(genre_id_or_alias, include_abstract=include_abstract)


def list_genre_packs(
    *,
    include_abstract: bool = False,
    search_dirs: Optional[Sequence[Union[str, Path]]] = None,
    include_user_dir: bool = True,
) -> List[GenrePackV1]:
    """List all resolved ``GenrePackV1`` objects."""
    reg = (
        get_default_registry(include_user_dir=include_user_dir)
        if search_dirs is None
        else load_genre_pack_registry(search_dirs=search_dirs, include_user_dir=include_user_dir)
    )
    return reg.list_packs(include_abstract=include_abstract)


def get_all_genre_aliases(
    *,
    search_dirs: Optional[Sequence[Union[str, Path]]] = None,
    include_user_dir: bool = True,
) -> Dict[str, str]:
    """Return a dict mapping every normalized alias/ID to its canonical ``GenrePackV1.id``."""
    reg = (
        get_default_registry(include_user_dir=include_user_dir)
        if search_dirs is None
        else load_genre_pack_registry(search_dirs=search_dirs, include_user_dir=include_user_dir)
    )
    return reg.get_all_aliases()


# =============================================================================
# DECLARATIVE GENRE ARCHETYPE DISCOVERY & PALETTE ROTATION
# =============================================================================


def _parse_archetype_yaml_file(yaml_path: Path) -> List[GenreArchetypeV1]:
    data = yaml.safe_load(yaml_path.read_text(encoding="utf-8"))
    if data is None:
        return []

    raw_items: List[Dict[str, Any]] = []
    file_genre_id: Optional[str] = None
    file_schema_version = GENRE_ARCHETYPE_SCHEMA_VERSION

    if isinstance(data, list):
        for item in data:
            if not isinstance(item, dict):
                raise GenrePackError(f"Expected archetype mapping in {yaml_path}")
            raw_items.append(copy.deepcopy(item))
    elif isinstance(data, dict):
        if "archetypes" in data:
            file_genre_id = str(data.get("genre_id") or "").strip() or None
            file_schema_version = str(
                data.get("schema_version") or GENRE_ARCHETYPE_SCHEMA_VERSION
            )
            entries = data.get("archetypes")
            if not isinstance(entries, list):
                raise GenrePackError(f"'archetypes' must be a list in {yaml_path}")
            for item in entries:
                if not isinstance(item, dict):
                    raise GenrePackError(f"Expected archetype mapping in {yaml_path}")
                raw_items.append(copy.deepcopy(item))
        else:
            raw_items.append(copy.deepcopy(data))
    else:
        raise GenrePackError(f"Expected YAML mapping or list in {yaml_path}")

    parsed: List[GenreArchetypeV1] = []
    for item in raw_items:
        if "genre_id" not in item and file_genre_id:
            item["genre_id"] = file_genre_id
        if "schema_version" not in item:
            item["schema_version"] = file_schema_version
        parsed.append(validate_genre_archetype(item))
    return parsed


def _load_all_archetypes(
    *,
    search_dirs: Optional[Sequence[Union[str, Path]]] = None,
    include_user_dir: bool = True,
    user_dir: Optional[Union[str, Path]] = None,
) -> Dict[str, List[GenreArchetypeV1]]:
    use_cache = search_dirs is None and user_dir is None
    if use_cache and include_user_dir in _DEFAULT_ARCHETYPES:
        return _DEFAULT_ARCHETYPES[include_user_dir]

    ordered_dirs: List[Path] = []
    if search_dirs is not None:
        for d in search_dirs:
            ordered_dirs.append(Path(d))
    else:
        builtin = find_builtin_genre_packs_dir()
        if builtin is not None:
            ordered_dirs.append(builtin)

    if include_user_dir:
        u_dir = Path(user_dir) if user_dir is not None else USER_GENRE_PACKS_DIR
        if u_dir.is_dir():
            ordered_dirs.append(u_dir)

    by_genre: Dict[str, Dict[str, GenreArchetypeV1]] = {}
    for directory in ordered_dirs:
        for yaml_path in _iter_archetype_yaml_files(directory):
            for arch in _parse_archetype_yaml_file(yaml_path):
                gid = normalize_genre_key(arch.genre_id)
                bucket = by_genre.setdefault(gid, {})
                bucket[arch.id] = arch

    result: Dict[str, List[GenreArchetypeV1]] = {
        gid: list(bucket.values()) for gid, bucket in by_genre.items()
    }
    if use_cache:
        _DEFAULT_ARCHETYPES[include_user_dir] = result
    return result


def _resolve_archetype_genre_id(
    genre_id: str,
    *,
    search_dirs: Optional[Sequence[Union[str, Path]]] = None,
    include_user_dir: bool = True,
) -> str:
    norm = normalize_genre_key(genre_id)
    if not norm:
        return ""
    try:
        pack = resolve_genre_pack(
            genre_id,
            search_dirs=search_dirs,
            include_user_dir=include_user_dir,
            strict=False,
        )
        if pack is not None:
            return normalize_genre_key(pack.id)
    except Exception:
        pass
    return norm


def _normalize_keyword_phrase(raw: str) -> str:
    return normalize_genre_key(raw).replace("_", " ")


def list_genre_archetypes(
    genre_id: str,
    *,
    search_dirs: Optional[Sequence[Union[str, Path]]] = None,
    include_user_dir: bool = True,
    user_dir: Optional[Union[str, Path]] = None,
) -> List[GenreArchetypeV1]:
    """Return all declarative ``GenreArchetypeV1`` definitions for *genre_id* (or alias)."""
    canonical = _resolve_archetype_genre_id(
        genre_id,
        search_dirs=search_dirs,
        include_user_dir=include_user_dir,
    )
    if not canonical:
        return []
    all_archetypes = _load_all_archetypes(
        search_dirs=search_dirs,
        include_user_dir=include_user_dir,
        user_dir=user_dir,
    )
    return list(all_archetypes.get(canonical, ()))


def select_genre_archetype(
    genre_id: str,
    *,
    seed: Optional[int] = None,
    prompt: str = "",
    avoid_ids: Optional[Sequence[str]] = None,
    search_dirs: Optional[Sequence[Union[str, Path]]] = None,
    include_user_dir: bool = True,
    user_dir: Optional[Union[str, Path]] = None,
) -> Optional[GenreArchetypeV1]:
    """Select an archetype for *genre_id*, honoring prompt keywords first then rotating cleanly.

    Selection order:
    1. If *prompt* matches one or more archetype ``prompt_keywords`` on word boundaries,
       pick the highest-scoring match (breaking ties by avoiding ``avoid_ids`` then *seed*).
    2. Otherwise, filter out ``avoid_ids`` so consecutive generations rotate cleanly through
       all archetypes without back-to-back repeats, then pick deterministically via *seed*
       (or index ``0`` when *seed* is ``None``).
    """
    archetypes = list_genre_archetypes(
        genre_id,
        search_dirs=search_dirs,
        include_user_dir=include_user_dir,
        user_dir=user_dir,
    )
    if not archetypes:
        return None

    avoid_list = [
        normalize_genre_key(a)
        for a in (avoid_ids or ())
        if str(a or "").strip()
    ]
    avoid_set = set(avoid_list)

    # 1. Explicit prompt keyword match wins first
    norm_prompt = _normalize_keyword_phrase(prompt)
    if norm_prompt:
        padded_prompt = f" {norm_prompt} "
        scored: List[Tuple[Tuple[int, int], GenreArchetypeV1]] = []
        for arch in archetypes:
            matched_phrases: Set[str] = set()
            for kw in arch.prompt_keywords:
                kw_norm = _normalize_keyword_phrase(kw)
                if kw_norm and f" {kw_norm} " in padded_prompt:
                    matched_phrases.add(kw_norm)
            if matched_phrases:
                max_len = max(len(p) for p in matched_phrases)
                scored.append(((len(matched_phrases), max_len), arch))
        if scored:
            best_score = max(score for score, _ in scored)
            top_matches = [arch for score, arch in scored if score == best_score]
            if len(top_matches) > 1 and avoid_set:
                fresh_top = [
                    a for a in top_matches if normalize_genre_key(a.id) not in avoid_set
                ]
                if fresh_top:
                    top_matches = fresh_top
            idx = 0 if seed is None else (abs(int(seed)) % len(top_matches))
            return top_matches[idx]

    # 2. Deterministic rotation avoiding recently used archetypes
    candidates = [
        a for a in archetypes if normalize_genre_key(a.id) not in avoid_set
    ]
    if not candidates:
        if len(archetypes) > 1 and avoid_list:
            last_used = avoid_list[-1]
            candidates = [
                a for a in archetypes if normalize_genre_key(a.id) != last_used
            ]
        if not candidates:
            candidates = list(archetypes)

    idx = 0 if seed is None else (abs(int(seed)) % len(candidates))
    return candidates[idx]


# =============================================================================
# 3-TIER PROMPT & RUNTIME COMPILER
# =============================================================================


def _format_cycle(cycles: Dict[str, List[List[str]]], key: str) -> str:
    opts = cycles.get(key) or []
    if not opts:
        return "i-IV-V-i"
    return "-".join(opts[0])


def _compact_form_line(pack: GenrePackV1) -> str:
    secs = pack.form.sections
    if not secs:
        return f"FORM({pack.form.default_total_bars}b): intro(4)->verse(8)->chorus(8)->bridge(4)->chorus(8)"
    parts = []
    for s in secs[:6]:
        mid_e = round((s.energy_range[0] + s.energy_range[1]) / 2.0, 2)
        parts.append(f"{s.type}({s.bars},e.{int(mid_e * 100):02d})")
    total = sum(s.bars for s in secs)
    return f"FORM({total}b): " + "->".join(parts)


def _format_targets_compact(pack: GenrePackV1) -> str:
    st = pack.verifiers.soft_targets
    hi = pack.verifiers.hard_invariants
    items: List[str] = [f"SC>={hi.min_scale_consistency:.2f}", f"EB<={hi.max_empty_bar_ratio:.2f}"]
    if "VLC" in st:
        items.append(f"VLC<={st['VLC'].max:.1f}")
    if "BKAS" in st:
        items.append(f"BKAS({pack.roles.bass_kick_mode})={st['BKAS'].min:.2f}-{st['BKAS'].max:.2f}")
    if "PCE" in st:
        items.append(f"PCE={st['PCE'].min:.1f}-{st['PCE'].max:.1f}")
    if "SYNC" in st:
        items.append(f"SYNC={st['SYNC'].min:.2f}-{st['SYNC'].max:.2f}")
    return ", ".join(items)


def _resolve_effective_primary_scale(
    pack: GenrePackV1,
    archetype: Optional[GenreArchetypeV1],
):
    prim = pack.primary_scale
    if archetype is None:
        return prim
    wanted = normalize_genre_key(archetype.primary_scale)
    if not wanted:
        return prim
    for scale in pack.harmony.scale_systems:
        if normalize_genre_key(scale.name) == wanted:
            return scale
    for scale in pack.harmony.scale_systems:
        if normalize_genre_key(scale.score_plan_mode_fallback) == wanted:
            return scale
    return prim


def compile_tier0_local_brief(
    pack: GenrePackV1,
    *,
    archetype: Optional[GenreArchetypeV1] = None,
) -> str:
    """Compile a compact ~150-220 token DNA card for Apollo Local (Gemma 4 4K context)."""
    parent_note = f" (extends {pack.extends})" if pack.extends else ""
    num, den = pack.rhythm.default_meter
    bpm_lo, bpm_hi = archetype.bpm_range if archetype is not None else pack.rhythm.bpm_range
    default_bpm = archetype.default_bpm if archetype is not None else pack.rhythm.default_bpm
    sw_lo, sw_hi = archetype.swing_range if archetype is not None else pack.rhythm.swing_range
    prim = _resolve_effective_primary_scale(pack, archetype)
    iv_str = ",".join(str(x) for x in prim.intervals)
    eff_keys = (
        archetype.preferred_keys
        if (archetype is not None and archetype.preferred_keys)
        else pack.harmony.preferred_keys
    )
    keys_str = ",".join(eff_keys[:4])

    eff_cycles = copy.deepcopy(pack.harmony.grammar.section_cycles)
    if archetype is not None and archetype.section_cycles:
        for sec_key, sec_opts in archetype.section_cycles.items():
            if sec_opts:
                eff_cycles[sec_key] = copy.deepcopy(sec_opts)

    v_cyc = _format_cycle(eff_cycles, "verse")
    c_cyc = _format_cycle(eff_cycles, "chorus")
    v_lo, v_hi = pack.harmony.voicing.voices_range

    if archetype is not None and archetype.role_instruments:
        req_list = list(dict.fromkeys([*archetype.role_instruments.values(), *pack.roles.mandatory_instruments]))
        req_inst = ",".join(req_list[:6])
    else:
        req_inst = ",".join(pack.roles.mandatory_instruments[:6]) or ",".join(pack.roles.mandatory_roles[:5])
    forbid_all = list(dict.fromkeys([*pack.roles.forbidden_instruments, *pack.roles.forbidden_drums]))
    forbid_str = ",".join(forbid_all[:6]) if forbid_all else "none"

    hint_parts: List[str] = []
    for role in ("drums", "bass", "keys", "lead"):
        if archetype is not None and role in archetype.pattern_hints:
            hint_parts.append(f"{role}={archetype.pattern_hints[role]}")
        else:
            spec = pack.roles.role_specs.get(role)
            if spec and spec.pattern_hints:
                hint_parts.append(f"{role}={spec.pattern_hints[0]}")
    hints_str = ", ".join(hint_parts) if hint_parts else "genre_idiomatic"

    lines = [
        f"[GENRE: {pack.id}{parent_note}]",
        (
            f"METER: {num}/{den} ({pack.rhythm.feel}, {pack.rhythm.subdivision_grid}) | "
            f"BPM: {int(bpm_lo)}-{int(bpm_hi)} (def {int(default_bpm)}) | "
            f"SWING: {sw_lo:.2f}-{sw_hi:.2f}"
        ),
        (
            f"SCALE: {prim.name} [{iv_str}] (ScorePlan mode={prim.score_plan_mode_fallback}) | "
            f"KEYS: {keys_str}"
        ),
        (
            f"HARMONY: V:{v_cyc} | C:{c_cyc} | "
            f"VOICING: {pack.harmony.voicing.style} {v_lo}-{v_hi}v"
        ),
        f"REQ_INST: {req_inst} | FORBID: {forbid_str}",
        f"HINTS: {hints_str}",
        _compact_form_line(pack),
        f"TARGETS: {_format_targets_compact(pack)}",
    ]
    if archetype is not None:
        lines.append(
            f"ARCHETYPE: {archetype.id} ({archetype.name}) | MOTIF: {archetype.melody_motif_family}"
        )
    return "\n".join(lines)


def compile_tier1_frontier_brief(
    pack: GenrePackV1,
    *,
    archetype: Optional[GenreArchetypeV1] = None,
) -> str:
    """Compile a rich ~450-650 token producer brief for Frontier ACP / BYOK models."""
    tier0 = compile_tier0_local_brief(pack, archetype=archetype)
    sections: List[str] = [tier0, ""]

    if archetype is not None:
        inst_str = ", ".join(f"{r}={i}" for r, i in archetype.role_instruments.items()) or "default"
        hint_str = ", ".join(f"{r}={h}" for r, h in archetype.pattern_hints.items()) or "default"
        accents_str = ", ".join(f"{k}={v}" for k, v in archetype.drum_accents.items()) or "none"
        sections.append("ACTIVE ARCHETYPE:")
        sections.append(f"  - {archetype.id}: {archetype.name} — {archetype.description}")
        sections.append(
            f"  - Palette: {inst_str} | Motif: {archetype.melody_motif_family}"
        )
        sections.append(f"  - Pattern Hints: {hint_str} | Drum Accents: {accents_str}")
        sections.append("")

    # Scales & Harmonic Grammar
    scale_lines = [
        f"  - {s.name}: intervals={s.intervals}, ScorePlan mode_fallback={s.score_plan_mode_fallback}, weight={s.weight}"
        for s in pack.harmony.scale_systems
    ]
    turnarounds = [
        " -> ".join(t) for t in pack.harmony.grammar.cadence_turnarounds[:3]
    ]
    sections.append("HARMONIC GRAMMAR & SCALES:")
    sections.extend(scale_lines)
    sections.append(
        f"  - Extensions: {', '.join(pack.harmony.voicing.extensions) or 'triads'} | "
        f"SecDom={pack.harmony.voicing.allow_secondary_dominants} | "
        f"TritoneSub={pack.harmony.voicing.allow_tritone_sub} | "
        f"ModalInterchange={pack.harmony.voicing.allow_modal_interchange}"
    )
    if turnarounds:
        sections.append(f"  - Turnarounds: {' ; '.join(turnarounds)}")
    if pack.harmony.grammar.qenet_mode:
        sections.append(f"  - Active Qenet Mode: {pack.harmony.grammar.qenet_mode}")

    # Roles & Pattern Hints
    sections.append("")
    sections.append(
        f"ROLES (requires_drums={pack.roles.requires_drums}, bass_kick_mode={pack.roles.bass_kick_mode}):"
    )
    sections.append(
        f"  - Mandatory roles: {', '.join(pack.roles.mandatory_roles)} | "
        f"Optional: {', '.join(pack.roles.optional_roles)} | "
        f"Recommended inst: {', '.join(pack.roles.recommended_instruments[:8])}"
    )
    for role_name, rspec in pack.roles.role_specs.items():
        hints = ", ".join(rspec.pattern_hints[:3]) if rspec.pattern_hints else "none"
        artics = ", ".join(rspec.articulations[:3]) if rspec.articulations else "default"
        sections.append(
            f"  - {role_name}: inst={rspec.default_instrument}, midi={rspec.midi_range[0]}-{rspec.midi_range[1]}, "
            f"density={rspec.density_range[0]:.2f}-{rspec.density_range[1]:.2f}, "
            f"hints=[{hints}], artic=[{artics}]"
        )

    # Rhythm Timelines & Forbidden Signatures
    if pack.rhythm.timelines:
        sections.append("")
        sections.append("SIGNATURE TIMELINES:")
        for tl in pack.rhythm.timelines[:4]:
            desc = f"grid='{tl.step_grid}'" if tl.step_grid else f"euclidean={tl.euclidean}"
            sections.append(f"  - {tl.name} ({tl.role}, mandatory={tl.mandatory}): {desc}")

    if pack.roles.forbidden_signatures:
        sections.append("")
        sections.append("FORBIDDEN SIGNATURES:")
        for sig in pack.roles.forbidden_signatures[:5]:
            elems = ",".join([*sig.elements, *sig.patterns][:5])
            repl = f" -> replace with {sig.replacement}" if sig.replacement else ""
            sections.append(f"  - [{sig.severity.upper()}] {sig.id}: {elems} ({sig.repair_action}{repl})")

    # Mix Targets & Soft Verifier Bands
    mt = pack.form.mix_targets
    sections.append("")
    sections.append(
        f"MIX TARGETS: LUFS {mt.target_lufs_range[0]:.1f}..{mt.target_lufs_range[1]:.1f} | "
        f"Warmth {mt.warmth_range[0]:.2f}..{mt.warmth_range[1]:.2f} | "
        f"Brightness {mt.brightness_range[0]:.2f}..{mt.brightness_range[1]:.2f} | "
        f"SubBass {mt.sub_bass_presence[0]:.2f}..{mt.sub_bass_presence[1]:.2f}"
    )
    if pack.verifiers.soft_targets:
        band_parts = [
            f"{k}=[{b.min:.2f}, ideal={b.ideal:.2f}, {b.max:.2f}]"
            for k, b in pack.verifiers.soft_targets.items()
        ]
        sections.append("VERIFIER SOFT BANDS: " + " | ".join(band_parts))

    # Exemplars (up to 2)
    if pack.exemplars:
        sections.append("")
        sections.append("EXEMPLARS:")
        for ex in pack.exemplars[:2]:
            grids = "; ".join(f"{r}:{g}" for r, g in list(ex.step_grids.items())[:3])
            chords = "-".join(ex.chords[:4])
            sections.append(
                f"  - {ex.name}: {ex.meter[0]}/{ex.meter[1]} @ {int(ex.bpm)}bpm {ex.key} {ex.scale} | "
                f"chords=[{chords}] | grids=[{grids}]"
            )

    return "\n".join(sections)


def _derive_groove_clock_grid(pack: GenrePackV1) -> str:
    """Map ``GenrePackRhythmV1`` to ``groove_clock.py`` SubdivisionGrid literal."""
    num, den = pack.rhythm.default_meter
    if pack.rhythm.feel == "rubato":
        return "rubato_free"
    if den == 8 and num == 6:
        return "compound_6_8"
    if den == 8 and num == 12:
        return "compound_12_8"
    if pack.rhythm.feel == "swing" or pack.rhythm.default_swing >= 0.08:
        return "swing_8" if pack.rhythm.subdivision_grid == "8th" else "swing_16"
    return "straight_8" if pack.rhythm.subdivision_grid == "8th" else "straight_16"


def compile_tier2_runtime_spec(
    pack: GenrePackV1,
    *,
    archetype: Optional[GenreArchetypeV1] = None,
) -> Dict[str, Any]:
    """Compile a structured Tier-2 runtime dictionary for deterministic MIDI/groove/strategy layers.

    Consumed directly by:
    - ``multimodal_gen/score_plan_binder.py``
    - ``multimodal_gen/phrase_composer.py``
    - ``multimodal_gen/genre_harmony.py``
    - ``multimodal_gen/groove_clock.py``
    - ``multimodal_gen/strategies/declarative_strategy.py``

    When *archetype* is provided, overlays its ``role_instruments``, ``pattern_hints``,
    ``drum_accents``, ``melody_motif_family``, ``bpm_range`` / ``default_bpm``,
    ``swing_range`` / ``default_swing``, ``preferred_keys``, ``primary_scale``, and
    ``section_cycles``, and attaches top-level ``"archetype"`` metadata.
    """
    prim = _resolve_effective_primary_scale(pack, archetype)
    eff_bpm_range = list(archetype.bpm_range) if archetype is not None else list(pack.rhythm.bpm_range)
    eff_default_bpm = archetype.default_bpm if archetype is not None else pack.rhythm.default_bpm
    eff_swing_range = list(archetype.swing_range) if archetype is not None else list(pack.rhythm.swing_range)
    eff_default_swing = archetype.default_swing if archetype is not None else pack.rhythm.default_swing
    swing_ratio = round(0.50 + min(0.34, max(0.0, eff_default_swing)) * 0.50, 4)

    eff_preferred_keys = (
        list(archetype.preferred_keys)
        if (archetype is not None and archetype.preferred_keys)
        else list(pack.harmony.preferred_keys)
    )
    eff_section_cycles = copy.deepcopy(pack.harmony.grammar.section_cycles)
    if archetype is not None and archetype.section_cycles:
        for sec_name, cycles in archetype.section_cycles.items():
            if cycles:
                eff_section_cycles[sec_name] = copy.deepcopy(cycles)

    role_specs_out: Dict[str, Dict[str, Any]] = {
        r: rs.model_dump(mode="json") for r, rs in pack.roles.role_specs.items()
    }
    pattern_hints_by_role: Dict[str, List[str]] = {
        role: list(rspec.pattern_hints)
        for role, rspec in pack.roles.role_specs.items()
    }
    default_instruments_by_role: Dict[str, str] = {
        role: rspec.default_instrument
        for role, rspec in pack.roles.role_specs.items()
    }

    if archetype is not None:
        for role, inst in archetype.role_instruments.items():
            default_instruments_by_role[role] = inst
            if role in role_specs_out:
                role_specs_out[role]["default_instrument"] = inst
                allowed = role_specs_out[role].get("allowed_instruments")
                if isinstance(allowed, list) and allowed and inst not in allowed:
                    role_specs_out[role]["allowed_instruments"] = [inst, *allowed]
        for role, hint in archetype.pattern_hints.items():
            existing = list(pattern_hints_by_role.get(role) or [])
            merged_hints = [hint, *[h for h in existing if h != hint]]
            pattern_hints_by_role[role] = merged_hints
            if role in role_specs_out:
                role_specs_out[role]["pattern_hints"] = list(merged_hints)

    return {
        "schema_version": pack.schema_version,
        "id": pack.id,
        "version": pack.version,
        "display_name": pack.display_name,
        "family": pack.family or pack.extends or pack.id,
        "extends": pack.extends,
        "mixins": list(pack.mixins),
        "aliases": list(pack.aliases),
        "archetype": archetype.to_schema_dict() if archetype is not None else None,
        "rhythm": {
            "bpm_range": eff_bpm_range,
            "default_bpm": eff_default_bpm,
            "allowed_meters": [list(m) for m in pack.rhythm.allowed_meters],
            "default_meter": list(pack.rhythm.default_meter),
            "subdivision_grid": pack.rhythm.subdivision_grid,
            "groove_clock_grid": _derive_groove_clock_grid(pack),
            "feel": pack.rhythm.feel,
            "swing_range": eff_swing_range,
            "default_swing": eff_default_swing,
            "swing_ratio": swing_ratio,
            "backbeat_beats": list(pack.rhythm.backbeat_beats),
            "hihat_density": pack.rhythm.hihat_density,
            "hihat_rolls": pack.rhythm.hihat_rolls,
            "half_time_snare": pack.rhythm.half_time_snare,
            "groove_template": pack.rhythm.groove_template.model_dump(mode="json"),
            "timelines": [t.model_dump(mode="json") for t in pack.rhythm.timelines],
            "drum_accents": copy.deepcopy(archetype.drum_accents) if archetype is not None else {},
        },
        "harmony": {
            "preferred_keys": eff_preferred_keys,
            "primary_scale": prim.model_dump(mode="json"),
            "scale_systems": [s.model_dump(mode="json") for s in pack.harmony.scale_systems],
            "scale_intervals": {s.name: list(s.intervals) for s in pack.harmony.scale_systems},
            "score_plan_mode_fallback": prim.score_plan_mode_fallback,
            "harmonic_rhythm_bars": list(pack.harmony.harmonic_rhythm_bars),
            "voicing": pack.harmony.voicing.model_dump(mode="json"),
            "section_cycles": eff_section_cycles,
            "cadence_turnarounds": copy.deepcopy(pack.harmony.grammar.cadence_turnarounds),
            "qenet_mode": pack.harmony.grammar.qenet_mode,
        },
        "roles": {
            "requires_drums": pack.roles.requires_drums,
            "bass_kick_mode": pack.roles.bass_kick_mode,
            "mandatory_roles": list(pack.roles.mandatory_roles),
            "optional_roles": list(pack.roles.optional_roles),
            "forbidden_roles": list(pack.roles.forbidden_roles),
            "mandatory_instruments": list(pack.roles.mandatory_instruments),
            "recommended_instruments": list(pack.roles.recommended_instruments),
            "forbidden_instruments": list(pack.roles.forbidden_instruments),
            "forbidden_drums": list(pack.roles.forbidden_drums),
            "forbidden_signatures": [
                sig.model_dump(mode="json") for sig in pack.roles.forbidden_signatures
            ],
            "role_specs": role_specs_out,
            "pattern_hints_by_role": pattern_hints_by_role,
            "default_instruments_by_role": default_instruments_by_role,
            "melody_motif_family": archetype.melody_motif_family if archetype is not None else None,
        },
        "form": pack.form.model_dump(mode="json"),
        "verifiers": pack.verifiers.model_dump(mode="json"),
        "exemplars": [ex.model_dump(mode="json") for ex in pack.exemplars],
    }


def compile_genre_prompt(
    pack: GenrePackV1,
    tier: Literal[0, 1, 2] = 0,
    *,
    archetype: Optional[GenreArchetypeV1] = None,
) -> Union[str, Dict[str, Any]]:
    """Dispatch to Tier-0 local brief, Tier-1 frontier brief, or Tier-2 runtime spec."""
    if tier == 0:
        return compile_tier0_local_brief(pack, archetype=archetype)
    if tier == 1:
        return compile_tier1_frontier_brief(pack, archetype=archetype)
    if tier == 2:
        return compile_tier2_runtime_spec(pack, archetype=archetype)
    raise ValueError(f"Unsupported compiler tier: {tier!r} (expected 0, 1, or 2)")


__all__ = [
    "GENRE_ARCHETYPE_SCHEMA_VERSION",
    "MAX_INHERITANCE_DEPTH",
    "USER_GENRE_PACKS_DIR",
    "GenreArchetypeV1",
    "validate_genre_archetype",
    "GenrePackError",
    "GenrePackCycleError",
    "GenrePackDepthError",
    "GenrePackNotFoundError",
    "normalize_genre_key",
    "find_builtin_genre_packs_dir",
    "GenrePackRegistry",
    "clear_genre_pack_cache",
    "load_genre_pack_registry",
    "get_default_registry",
    "resolve_genre_pack",
    "list_genre_packs",
    "get_all_genre_aliases",
    "list_genre_archetypes",
    "select_genre_archetype",
    "compile_tier0_local_brief",
    "compile_tier1_frontier_brief",
    "compile_tier2_runtime_spec",
    "compile_genre_prompt",
]
