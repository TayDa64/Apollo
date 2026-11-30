"""Standalone pure-Python schemas, verifiers, prompt sweep, and dataset exporter for Apollo."""

from __future__ import annotations

from . import genre_mix, genre_packs, prompt_sweep, schemas, verifiers
from .genre_mix import (
    GENRE_MIX_SCHEMA_VERSION,
    GenreMixRecipeV1,
    GenreMixSlotsV1,
    compose_genre_mix,
    validate_genre_mix_recipe,
)
from .genre_packs import (
    GenrePackRegistry,
    compile_genre_prompt,
    compile_tier0_local_brief,
    compile_tier1_frontier_brief,
    compile_tier2_runtime_spec,
    get_all_genre_aliases,
    list_genre_packs,
    resolve_genre_pack,
)

__version__ = "0.1.0"

__all__ = [
    "__version__",
    "schemas",
    "verifiers",
    "prompt_sweep",
    "genre_packs",
    "genre_mix",
    "GENRE_MIX_SCHEMA_VERSION",
    "GenreMixSlotsV1",
    "GenreMixRecipeV1",
    "validate_genre_mix_recipe",
    "compose_genre_mix",
    "GenrePackRegistry",
    "resolve_genre_pack",
    "list_genre_packs",
    "get_all_genre_aliases",
    "compile_tier0_local_brief",
    "compile_tier1_frontier_brief",
    "compile_tier2_runtime_spec",
    "compile_genre_prompt",
]
