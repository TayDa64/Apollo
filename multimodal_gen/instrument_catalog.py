"""
Unified Instant Instrument Catalog (Slice 10A / 10B — ``catalog.v1``).

Provides a zero-heavy-dependency, instant-load instrument catalog shared
between Python and JUCE at ``~/.apollo/instrument_catalog.json``:

- 8 curated built-in ``Apollo Analog`` factory presets always present.
- First-class ``vst3`` instrument support (preserved across reloads/imports/
  refreshes, upserted from JUCE plugin scans with persistent ``user_overrides``).
- Hybrid Zero-Copy / Copy-Into-Library importer with arbitrary-depth
  recursive discovery across nested and sibling folders.
- Multisample folder collapsing (>6 note-named audio files -> 1 folder entry).
- Fast directory fingerprinting (``dir_mtime_ns``, ``file_count``) for
  ``<5ms`` unchanged-root reloads and incremental re-indexing.
- Deterministic breadcrumb + filename + XPM ``<Program type>`` + VST3 classifier
  (no audio DSP, no ML models, stdlib only).
- Persistent ``user_overrides`` that always win across rescans.
- Opt-in ``enrich_unknown_items(tagger_fn)`` hook touching ONLY ``Unknown`` items.
- Role-aware default routing (User Pin [including VST3] > Apollo Analog for
  Lead/Bass/Pad/Brass > Indexed Expansion/SFZ for Drums/Keys > GM SF2 fallback).
- Compact family-grouped AI catalog summary for AI Planner / ACP.

Stdlib ONLY — never imports numpy, scipy, librosa, or torch.
"""

from __future__ import annotations

from dataclasses import dataclass, field
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import tempfile
import time
from typing import Any, Callable, Dict, Iterable, List, Mapping, Optional, Sequence, Set, Tuple
import xml.etree.ElementTree as ET


# ---------------------------------------------------------------------------
# Schema & Constants
# ---------------------------------------------------------------------------

CATALOG_SCHEMA_VERSION: int = 1
CATALOG_FORMAT: str = "apollo_catalog_v1"

CANONICAL_FAMILIES: Tuple[str, ...] = (
    "Drums",
    "Bass",
    "Keys",
    "Lead",
    "Pad",
    "Strings",
    "Brass",
    "Guitar",
    "FX",
    "Unknown",
)
_CANONICAL_FAMILY_MAP: Dict[str, str] = {f.lower(): f for f in CANONICAL_FAMILIES}

SKIP_DIR_NAMES: Set[str] = {
    ".git",
    "__MACOSX",
    ".svn",
    ".hg",
    "__pycache__",
    "node_modules",
}

AUDIO_EXTENSIONS: Set[str] = {".wav", ".flac", ".aif", ".aiff"}
INSTRUMENT_EXTENSIONS: Set[str] = {".xpm", ".sfz", ".sf2"}
INDEXABLE_EXTENSIONS: Set[str] = INSTRUMENT_EXTENSIONS | AUDIO_EXTENSIONS

MULTISAMPLE_NOTE_THRESHOLD: int = 6

# Matches standard musical pitch names in filenames such as:
#   Rhodes_C3.wav, Lead-F#4.wav, Bass_Bb1_v127.flac, Pad A-1.aif, C4.wav
_NOTE_NAME_RE = re.compile(
    r"(?:^|[_\-\s])([A-Ga-g][#b]?-?[0-8])(?:[_\-\s]|$)"
)

# Leading numeric / prefix strip for clean display names:
#   Inst-04_GF_Ld02 -> GF_Ld02
#   03_WC_Sub -> WC_Sub
_LEADING_PREFIX_RE = re.compile(
    r"^(?:(?:inst|trk|track|prg|prog|patch|snd)[-_\s]*)?\d{1,3}[-_\s]+",
    re.IGNORECASE,
)

# Token splitter that also separates camelCase and letter/digit boundaries
# (e.g. "Ld02" -> ["Ld", "02"], "Rhds73" -> ["Rhds", "73"], "WarmPad" -> ["Warm", "Pad"])
_TOKEN_PART_RE = re.compile(r"[A-Z]+(?=[A-Z][a-z]|\d|$)|[A-Z]?[a-z]+|\d+")

_PRESERVE_CASE_TOKENS: Dict[str, str] = {
    "rnb": "RnB",
    "lofi": "Lo-Fi",
    "gfunk": "G-Funk",
    "gf": "GF",
    "wc": "WC",
    "fx": "FX",
    "sfx": "SFX",
    "fm": "FM",
    "ep": "EP",
    "mpc": "MPC",
    "lp": "LP",
    "hp": "HP",
    "eq": "EQ",
    "dx7": "DX7",
    "tb303": "TB303",
    "tr808": "TR808",
    "tr909": "TR909",
    "808": "808",
    "909": "909",
}


# ---------------------------------------------------------------------------
# Default Paths
# ---------------------------------------------------------------------------

def get_default_catalog_path() -> Path:
    """Return the canonical shared catalog path (``~/.apollo/instrument_catalog.json``)."""
    return Path.home() / ".apollo" / "instrument_catalog.json"


def get_default_library_root() -> Path:
    """Return the canonical Apollo copy-in library root (``~/.apollo/library``)."""
    return Path.home() / ".apollo" / "library"


def _normalize_posix_path(path: Path | str) -> str:
    """Convert path to a consistent forward-slash string."""
    if isinstance(path, Path):
        return path.as_posix()
    return str(path).replace("\\", "/")


def _path_key(path_str: str) -> str:
    """Case-insensitive comparison key on Windows, exact on POSIX."""
    norm = _normalize_posix_path(path_str).rstrip("/")
    return norm.lower() if os.name == "nt" else norm


# ---------------------------------------------------------------------------
# Data Models (Exact `catalog.v1` JSON Shape)
# ---------------------------------------------------------------------------

@dataclass
class CatalogSource:
    """An imported source root tracked by the catalog."""

    root_path: str
    pack_name: str
    copied_to_library: bool = False
    dir_mtime_ns: int = 0
    file_count: int = 0

    def to_dict(self) -> Dict[str, Any]:
        return {
            "root_path": _normalize_posix_path(self.root_path),
            "pack_name": str(self.pack_name),
            "copied_to_library": bool(self.copied_to_library),
            "dir_mtime_ns": int(self.dir_mtime_ns),
            "file_count": int(self.file_count),
        }

    @classmethod
    def from_dict(cls, data: Dict[str, Any]) -> "CatalogSource":
        return cls(
            root_path=_normalize_posix_path(str(data.get("root_path", ""))),
            pack_name=str(data.get("pack_name", "")),
            copied_to_library=bool(data.get("copied_to_library", False)),
            dir_mtime_ns=int(data.get("dir_mtime_ns", 0) or 0),
            file_count=int(data.get("file_count", 0) or 0),
        )


@dataclass
class CatalogItem:
    """A single instrument entry in ``catalog.v1``."""

    id: str
    display_name: str
    family: str
    canonical_role: str
    pack_name: str
    source_type: str
    path: str = ""
    tags: List[str] = field(default_factory=list)
    favorite: bool = False
    pinned_role: str = ""
    user_edited: bool = False

    def to_dict(self) -> Dict[str, Any]:
        return {
            "id": str(self.id),
            "display_name": str(self.display_name),
            "family": str(self.family),
            "canonical_role": str(self.canonical_role),
            "pack_name": str(self.pack_name),
            "source_type": str(self.source_type),
            "path": _normalize_posix_path(self.path) if self.path else "",
            "tags": [str(t) for t in self.tags],
            "favorite": bool(self.favorite),
            "pinned_role": str(self.pinned_role),
            "user_edited": bool(self.user_edited),
        }

    @classmethod
    def from_dict(cls, data: Dict[str, Any]) -> "CatalogItem":
        raw_tags = data.get("tags")
        tags = [str(t) for t in raw_tags] if isinstance(raw_tags, list) else []
        raw_path = str(data.get("path", "") or "")
        return cls(
            id=str(data.get("id", "")),
            display_name=str(data.get("display_name", "")),
            family=normalize_family(str(data.get("family", "Unknown"))),
            canonical_role=str(data.get("canonical_role", "unknown") or "unknown"),
            pack_name=str(data.get("pack_name", "")),
            source_type=str(data.get("source_type", "")),
            path=_normalize_posix_path(raw_path) if raw_path else "",
            tags=tags,
            favorite=bool(data.get("favorite", False)),
            pinned_role=str(data.get("pinned_role", "") or ""),
            user_edited=bool(data.get("user_edited", False)),
        )


@dataclass
class ClassificationResult:
    """Deterministic classification result for an instrument asset."""

    family: str
    canonical_role: str
    display_name: str
    tags: List[str]


# ---------------------------------------------------------------------------
# Built-In 8 Apollo Analog Factory Presets
# ---------------------------------------------------------------------------

def get_apollo_analog_presets() -> List[CatalogItem]:
    """Return fresh instances of the 8 built-in Apollo Analog factory presets."""
    return [
        CatalogItem(
            id="analog:gfunk_whine_lead",
            display_name="G-Funk Whine Lead",
            family="Lead",
            canonical_role="whine_lead",
            pack_name="Apollo Analog",
            source_type="apollo_analog",
            path="",
            tags=["g_funk", "west_coast", "glide", "monophonic", "analog"],
            favorite=False,
            pinned_role="",
            user_edited=False,
        ),
        CatalogItem(
            id="analog:moog_sub_bass",
            display_name="Moog Sub Bass",
            family="Bass",
            canonical_role="moog_bass",
            pack_name="Apollo Analog",
            source_type="apollo_analog",
            path="",
            tags=["g_funk", "funk", "sub", "moog", "analog"],
            favorite=False,
            pinned_role="",
            user_edited=False,
        ),
        CatalogItem(
            id="analog:warm_analog_pad",
            display_name="Warm Analog Pad",
            family="Pad",
            canonical_role="warm_pad",
            pack_name="Apollo Analog",
            source_type="apollo_analog",
            path="",
            tags=["warm", "sustained", "chorus", "analog", "g_funk", "rnb"],
            favorite=False,
            pinned_role="",
            user_edited=False,
        ),
        CatalogItem(
            id="analog:poly_synth_brass",
            display_name="Poly Synth Brass",
            family="Brass",
            canonical_role="brass_stabs",
            pack_name="Apollo Analog",
            source_type="apollo_analog",
            path="",
            tags=["brass", "funk", "g_funk", "punchy", "analog"],
            favorite=False,
            pinned_role="",
            user_edited=False,
        ),
        CatalogItem(
            id="analog:talkbox_lead",
            display_name="Talkbox Synth Lead",
            family="Lead",
            canonical_role="talkbox_lead",
            pack_name="Apollo Analog",
            source_type="apollo_analog",
            path="",
            tags=["g_funk", "funk", "formant", "analog"],
            favorite=False,
            pinned_role="",
            user_edited=False,
        ),
        CatalogItem(
            id="analog:classic_saw_lead",
            display_name="Classic Saw Lead",
            family="Lead",
            canonical_role="synth_lead",
            pack_name="Apollo Analog",
            source_type="apollo_analog",
            path="",
            tags=["lead", "saw", "glide", "analog"],
            favorite=False,
            pinned_role="",
            user_edited=False,
        ),
        CatalogItem(
            id="analog:funk_clav_synth",
            display_name="Funk Clav Synth",
            family="Keys",
            canonical_role="clavinet",
            pack_name="Apollo Analog",
            source_type="apollo_analog",
            path="",
            tags=["funk", "g_funk", "plucky", "analog"],
            favorite=False,
            pinned_role="",
            user_edited=False,
        ),
        CatalogItem(
            id="analog:lofi_warm_keys",
            display_name="Lo-Fi Warm Keys",
            family="Keys",
            canonical_role="rhodes",
            pack_name="Apollo Analog",
            source_type="apollo_analog",
            path="",
            tags=["lofi", "rnb", "warm", "keys", "analog"],
            favorite=False,
            pinned_role="",
            user_edited=False,
        ),
    ]


# ---------------------------------------------------------------------------
# Built-In 16 Apollo Studio Synth Presets & Engine / Macro Metadata (Slice 10D-2)
# ---------------------------------------------------------------------------

APOLLO_SYNTH_MACRO_KEYS: Tuple[str, ...] = (
    "tone",
    "resonance",
    "drive",
    "attack",
    "release",
    "glide",
    "breath",
    "space",
)

_APOLLO_PRESET_ENGINE_MAP: Dict[str, str] = {
    # 8 Apollo Analog presets (Virtual Analog)
    "analog:gfunk_whine_lead": "virtual_analog",
    "analog:moog_sub_bass": "virtual_analog",
    "analog:warm_analog_pad": "virtual_analog",
    "analog:poly_synth_brass": "virtual_analog",
    "analog:talkbox_lead": "virtual_analog",
    "analog:classic_saw_lead": "virtual_analog",
    "analog:funk_clav_synth": "virtual_analog",
    "analog:lofi_warm_keys": "virtual_analog",
    # 16 Apollo Studio presets across VA, FM, Pluck, Drums, Ensemble engines
    "studio:808_sub_glide": "virtual_analog",
    "studio:rhodes_mk1": "fm_electric_piano",
    "studio:wurlitzer_200a": "fm_electric_piano",
    "studio:clavinet_d6": "fm_electric_piano",
    "studio:fm_solid_bass": "fm_electric_piano",
    "studio:crystal_dx_bell": "fm_electric_piano",
    "studio:acoustic_guitar": "waveguide_pluck",
    "studio:upright_acoustic_bass": "waveguide_pluck",
    "studio:ethiopian_krar": "waveguide_pluck",
    "studio:concert_harp": "waveguide_pluck",
    "studio:gm_808_drum_kit": "physical_drum_kit",
    "studio:gm_acoustic_drum_kit": "physical_drum_kit",
    "studio:warm_string_ensemble": "formant_ensemble",
    "studio:section_brass_horns": "formant_ensemble",
    "studio:vocal_choir_pad": "formant_ensemble",
    "studio:airy_flute_washint": "formant_ensemble",
}


def _get_synth_engine_for_item(item: CatalogItem) -> str:
    """Return the canonical DSP engine slug for an Apollo built-in synth preset."""
    mapped = _APOLLO_PRESET_ENGINE_MAP.get(item.id)
    if mapped is not None:
        return mapped
    if item.source_type == "apollo_analog" or item.id.startswith("analog:"):
        return "virtual_analog"
    return "apollo_studio"


def get_apollo_studio_presets() -> List[CatalogItem]:
    """Return fresh instances of the 16 built-in Apollo Studio multi-engine presets."""
    return [
        CatalogItem(
            id="studio:808_sub_glide",
            display_name="808 Glide Sub Bass",
            family="Bass",
            canonical_role="808_bass",
            pack_name="Apollo Studio",
            source_type="apollo_studio",
            path="",
            tags=["trap", "trap_soul", "drill", "rnb", "808", "sub", "glide", "studio"],
            favorite=False,
            pinned_role="",
            user_edited=False,
        ),
        CatalogItem(
            id="studio:rhodes_mk1",
            display_name="Suitcase Rhodes MkI",
            family="Keys",
            canonical_role="rhodes",
            pack_name="Apollo Studio",
            source_type="apollo_studio",
            path="",
            tags=["rnb", "neo_soul", "lofi", "jazz", "ethio_jazz", "rhodes", "fm", "studio"],
            favorite=False,
            pinned_role="",
            user_edited=False,
        ),
        CatalogItem(
            id="studio:wurlitzer_200a",
            display_name="Wurlitzer 200A EP",
            family="Keys",
            canonical_role="wurlitzer",
            pack_name="Apollo Studio",
            source_type="apollo_studio",
            path="",
            tags=["neo_soul", "classic_rock", "rnb", "lofi", "wurlitzer", "fm", "studio"],
            favorite=False,
            pinned_role="",
            user_edited=False,
        ),
        CatalogItem(
            id="studio:clavinet_d6",
            display_name="Funk Clavinet D6",
            family="Keys",
            canonical_role="clavinet",
            pack_name="Apollo Studio",
            source_type="apollo_studio",
            path="",
            tags=["g_funk", "funk", "boom_bap", "clavinet", "fm", "studio"],
            favorite=False,
            pinned_role="",
            user_edited=False,
        ),
        CatalogItem(
            id="studio:fm_solid_bass",
            display_name="FM Solid Bass",
            family="Bass",
            canonical_role="synth_bass",
            pack_name="Apollo Studio",
            source_type="apollo_studio",
            path="",
            tags=["house", "rnb", "g_funk", "ethio_jazz", "fm", "bass", "studio"],
            favorite=False,
            pinned_role="",
            user_edited=False,
        ),
        CatalogItem(
            id="studio:crystal_dx_bell",
            display_name="Crystal FM Bells",
            family="Keys",
            canonical_role="keys",
            pack_name="Apollo Studio",
            source_type="apollo_studio",
            path="",
            tags=["trap_soul", "rnb", "ambient", "lofi", "bell", "fm", "studio"],
            favorite=False,
            pinned_role="",
            user_edited=False,
        ),
        CatalogItem(
            id="studio:acoustic_guitar",
            display_name="Acoustic & Pluck Guitar",
            family="Guitar",
            canonical_role="guitar",
            pack_name="Apollo Studio",
            source_type="apollo_studio",
            path="",
            tags=["lofi", "rnb", "trap_soul", "rock", "indie_rock", "acoustic", "pluck", "studio"],
            favorite=False,
            pinned_role="",
            user_edited=False,
        ),
        CatalogItem(
            id="studio:upright_acoustic_bass",
            display_name="Upright Acoustic Bass",
            family="Bass",
            canonical_role="acoustic_bass",
            pack_name="Apollo Studio",
            source_type="apollo_studio",
            path="",
            tags=["jazz", "boom_bap", "lofi", "ethio_jazz", "acoustic", "upright", "pluck", "studio"],
            favorite=False,
            pinned_role="",
            user_edited=False,
        ),
        CatalogItem(
            id="studio:ethiopian_krar",
            display_name="Ethiopian Krar (Lyre)",
            family="Guitar",
            canonical_role="guitar",
            pack_name="Apollo Studio",
            source_type="apollo_studio",
            path="",
            tags=["krar", "ethiopian", "ethio_jazz", "ethiopian_traditional", "eskista", "pluck", "studio"],
            favorite=False,
            pinned_role="",
            user_edited=False,
        ),
        CatalogItem(
            id="studio:concert_harp",
            display_name="Concert Harp",
            family="Strings",
            canonical_role="strings",
            pack_name="Apollo Studio",
            source_type="apollo_studio",
            path="",
            tags=["harp", "cinematic", "classical", "ambient", "trap_soul", "pluck", "studio"],
            favorite=False,
            pinned_role="",
            user_edited=False,
        ),
        CatalogItem(
            id="studio:gm_808_drum_kit",
            display_name="Apollo 808/909 Drum Kit",
            family="Drums",
            canonical_role="drum_kit",
            pack_name="Apollo Studio",
            source_type="apollo_studio",
            path="",
            tags=["trap", "trap_soul", "g_funk", "house", "rnb", "808", "909", "kit", "studio"],
            favorite=False,
            pinned_role="",
            user_edited=False,
        ),
        CatalogItem(
            id="studio:gm_acoustic_drum_kit",
            display_name="Apollo Studio Acoustic Kit",
            family="Drums",
            canonical_role="drum_kit",
            pack_name="Apollo Studio",
            source_type="apollo_studio",
            path="",
            tags=["boom_bap", "rock", "jazz", "lofi", "ethiopian", "ethio_jazz", "acoustic", "kit", "studio"],
            favorite=False,
            pinned_role="",
            user_edited=False,
        ),
        CatalogItem(
            id="studio:warm_string_ensemble",
            display_name="Warm String Ensemble",
            family="Strings",
            canonical_role="strings",
            pack_name="Apollo Studio",
            source_type="apollo_studio",
            path="",
            tags=["cinematic", "classical", "rnb", "trap_soul", "ethiopian", "strings", "ensemble", "studio"],
            favorite=False,
            pinned_role="",
            user_edited=False,
        ),
        CatalogItem(
            id="studio:section_brass_horns",
            display_name="Section Brass Horns",
            family="Brass",
            canonical_role="brass_stabs",
            pack_name="Apollo Studio",
            source_type="apollo_studio",
            path="",
            tags=["ethio_jazz", "boom_bap", "jazz", "cinematic", "g_funk", "brass", "ensemble", "studio"],
            favorite=False,
            pinned_role="",
            user_edited=False,
        ),
        CatalogItem(
            id="studio:vocal_choir_pad",
            display_name="Vocal & Choir Pad",
            family="Pad",
            canonical_role="warm_pad",
            pack_name="Apollo Studio",
            source_type="apollo_studio",
            path="",
            tags=["vocal", "choir", "rnb", "trap_soul", "cinematic", "ambient", "ensemble", "studio"],
            favorite=False,
            pinned_role="",
            user_edited=False,
        ),
        CatalogItem(
            id="studio:airy_flute_washint",
            display_name="Airy Flute / Washint",
            family="Lead",
            canonical_role="synth_lead",
            pack_name="Apollo Studio",
            source_type="apollo_studio",
            path="",
            tags=["flute", "washint", "ethiopian", "ethio_jazz", "classical", "lofi", "ensemble", "studio"],
            favorite=False,
            pinned_role="",
            user_edited=False,
        ),
    ]


def get_all_built_in_synth_presets() -> List[CatalogItem]:
    """Return all 24 built-in Apollo synth presets (8 analog + 16 studio)."""
    return get_apollo_analog_presets() + get_apollo_studio_presets()


# ---------------------------------------------------------------------------
# Deterministic Breadcrumb & Metadata Classifier
# ---------------------------------------------------------------------------

def normalize_family(family: str) -> str:
    """Normalize a family label to one of the 10 canonical catalog families."""
    cleaned = (family or "").strip().lower()
    return _CANONICAL_FAMILY_MAP.get(cleaned, "Unknown")


def _tokenize_segment(text: str) -> List[str]:
    """Split a filename or folder segment into normalized lowercase tokens."""
    tokens: List[str] = []
    for raw_chunk in re.split(r"[^A-Za-z0-9]+", text):
        if not raw_chunk:
            continue
        low_chunk = raw_chunk.lower()
        parts = _TOKEN_PART_RE.findall(raw_chunk)
        if len(parts) > 1:
            tokens.append(low_chunk)
            for part in parts:
                tokens.append(part.lower())
        else:
            tokens.append(low_chunk)
    return tokens


def clean_display_name(stem: str) -> str:
    """Convert a raw filename stem into a clean, readable Title Case display name."""
    cleaned = _LEADING_PREFIX_RE.sub("", stem.strip())
    if not cleaned:
        cleaned = stem.strip()
    spaced = re.sub(r"[_\-]+", " ", cleaned)
    spaced = re.sub(r"\s+", " ", spaced).strip()
    if not spaced:
        return "Untitled"

    words: List[str] = []
    for word in spaced.split(" "):
        low = word.lower()
        if low in _PRESERVE_CASE_TOKENS:
            words.append(_PRESERVE_CASE_TOKENS[low])
        elif word.isupper() and 2 <= len(word) <= 3:
            words.append(word)
        elif any(ch.isupper() for ch in word[1:]):
            # Preserve intentional camelCase / mixed case like "LoFi" or "MoogBass"
            words.append(word[0].upper() + word[1:])
        else:
            words.append(word.capitalize())
    return " ".join(words)


# Token -> (family, role_hint, base_weight)
_FAMILY_TOKEN_RULES: Dict[str, Tuple[str, str, float]] = {
    # Drums
    "drums": ("Drums", "drum_kit", 1.2),
    "drum": ("Drums", "drum_kit", 1.2),
    "drumkit": ("Drums", "drum_kit", 1.5),
    "kit": ("Drums", "drum_kit", 1.3),
    "kits": ("Drums", "drum_kit", 1.2),
    "drm": ("Drums", "drum_kit", 1.1),
    "kick": ("Drums", "kick", 1.3),
    "kicks": ("Drums", "kick", 1.2),
    "kck": ("Drums", "kick", 1.2),
    "kik": ("Drums", "kick", 1.2),
    "bd": ("Drums", "kick", 1.0),
    "bassdrum": ("Drums", "kick", 1.4),
    "snare": ("Drums", "snare", 1.3),
    "snares": ("Drums", "snare", 1.2),
    "snr": ("Drums", "snare", 1.2),
    "sd": ("Drums", "snare", 1.0),
    "rim": ("Drums", "snare", 1.0),
    "rimshot": ("Drums", "snare", 1.2),
    "hihat": ("Drums", "hihat", 1.3),
    "hihats": ("Drums", "hihat", 1.2),
    "hat": ("Drums", "hihat", 1.1),
    "hats": ("Drums", "hihat", 1.1),
    "hh": ("Drums", "hihat", 1.1),
    "chh": ("Drums", "hihat", 1.1),
    "ohh": ("Drums", "hihat", 1.1),
    "cymbal": ("Drums", "hihat", 1.2),
    "cymbals": ("Drums", "hihat", 1.1),
    "cym": ("Drums", "hihat", 1.1),
    "crash": ("Drums", "hihat", 1.1),
    "ride": ("Drums", "hihat", 1.0),
    "clap": ("Drums", "clap", 1.3),
    "claps": ("Drums", "clap", 1.2),
    "clp": ("Drums", "clap", 1.2),
    "snap": ("Drums", "clap", 1.0),
    "perc": ("Drums", "percussion", 1.2),
    "percs": ("Drums", "percussion", 1.2),
    "percussion": ("Drums", "percussion", 1.3),
    "shaker": ("Drums", "percussion", 1.2),
    "tamb": ("Drums", "percussion", 1.1),
    "tambourine": ("Drums", "percussion", 1.2),
    "conga": ("Drums", "percussion", 1.2),
    "bongo": ("Drums", "percussion", 1.2),
    "cowbell": ("Drums", "percussion", 1.2),
    "tom": ("Drums", "percussion", 1.1),
    "toms": ("Drums", "percussion", 1.1),
    "timbale": ("Drums", "percussion", 1.2),
    "clave": ("Drums", "percussion", 1.1),
    # Bass
    "bass": ("Bass", "bass", 1.3),
    "basses": ("Bass", "bass", 1.2),
    "bs": ("Bass", "bass", 1.0),
    "bss": ("Bass", "bass", 1.1),
    "sub": ("Bass", "sub_bass", 1.4),
    "subbass": ("Bass", "sub_bass", 1.5),
    "moog": ("Bass", "moog_bass", 1.3),
    "minimoog": ("Bass", "moog_bass", 1.4),
    "synthbass": ("Bass", "synth_bass", 1.5),
    "synbass": ("Bass", "synth_bass", 1.4),
    "sbass": ("Bass", "synth_bass", 1.3),
    "slapbass": ("Bass", "slap_bass", 1.5),
    "slap": ("Bass", "slap_bass", 1.0),
    "808": ("Bass", "808_bass", 1.2),
    "reese": ("Bass", "synth_bass", 1.3),
    "pbass": ("Bass", "bass", 1.3),
    "jbass": ("Bass", "bass", 1.3),
    "fretless": ("Bass", "bass", 1.2),
    "lowend": ("Bass", "sub_bass", 1.1),
    # Keys
    "keys": ("Keys", "keys", 1.2),
    "key": ("Keys", "keys", 1.0),
    "keyboard": ("Keys", "keys", 1.2),
    "keyboards": ("Keys", "keys", 1.2),
    "kbd": ("Keys", "keys", 1.2),
    "kb": ("Keys", "keys", 1.0),
    "rhodes": ("Keys", "rhodes", 1.5),
    "rhds": ("Keys", "rhodes", 1.5),
    "rhode": ("Keys", "rhodes", 1.4),
    "epiano": ("Keys", "rhodes", 1.4),
    "ep": ("Keys", "rhodes", 1.1),
    "tine": ("Keys", "rhodes", 1.2),
    "suitcase": ("Keys", "rhodes", 1.1),
    "wurlitzer": ("Keys", "wurlitzer", 1.5),
    "wurli": ("Keys", "wurlitzer", 1.4),
    "wurly": ("Keys", "wurlitzer", 1.4),
    "wurl": ("Keys", "wurlitzer", 1.3),
    "clav": ("Keys", "clavinet", 1.4),
    "clavinet": ("Keys", "clavinet", 1.5),
    "clv": ("Keys", "clavinet", 1.3),
    "piano": ("Keys", "piano", 1.4),
    "pianos": ("Keys", "piano", 1.3),
    "pno": ("Keys", "piano", 1.4),
    "grand": ("Keys", "piano", 1.0),
    "organ": ("Keys", "organ", 1.4),
    "organs": ("Keys", "organ", 1.3),
    "org": ("Keys", "organ", 1.3),
    "hammond": ("Keys", "organ", 1.4),
    "b3": ("Keys", "organ", 1.2),
    "vibes": ("Keys", "keys", 1.1),
    "vibraphone": ("Keys", "keys", 1.2),
    "marimba": ("Keys", "keys", 1.2),
    "mallet": ("Keys", "keys", 1.1),
    "celesta": ("Keys", "keys", 1.2),
    "harpsichord": ("Keys", "keys", 1.3),
    "bell": ("Keys", "keys", 1.0),
    "bells": ("Keys", "keys", 1.0),
    # Lead
    "lead": ("Lead", "synth_lead", 1.4),
    "leads": ("Lead", "synth_lead", 1.3),
    "ld": ("Lead", "synth_lead", 1.3),
    "lds": ("Lead", "synth_lead", 1.2),
    "synthlead": ("Lead", "synth_lead", 1.5),
    "sawlead": ("Lead", "synth_lead", 1.5),
    "whine": ("Lead", "whine_lead", 1.5),
    "worm": ("Lead", "whine_lead", 1.3),
    "whistle": ("Lead", "whine_lead", 1.2),
    "talkbox": ("Lead", "talkbox_lead", 1.5),
    "tbx": ("Lead", "talkbox_lead", 1.4),
    "vocoder": ("Lead", "talkbox_lead", 1.3),
    # Pad
    "pad": ("Pad", "warm_pad", 1.4),
    "pads": ("Pad", "warm_pad", 1.3),
    "pd": ("Pad", "warm_pad", 1.2),
    "warmpad": ("Pad", "warm_pad", 1.5),
    "atmo": ("Pad", "warm_pad", 1.2),
    "atmos": ("Pad", "warm_pad", 1.2),
    "atmosphere": ("Pad", "warm_pad", 1.3),
    "ambient": ("Pad", "warm_pad", 1.1),
    "amb": ("Pad", "warm_pad", 1.0),
    "drone": ("Pad", "warm_pad", 1.1),
    "swell": ("Pad", "warm_pad", 1.1),
    "soundscape": ("Pad", "warm_pad", 1.2),
    "choir": ("Pad", "warm_pad", 1.2),
    # Strings
    "strings": ("Strings", "strings", 1.4),
    "string": ("Strings", "strings", 1.3),
    "str": ("Strings", "strings", 1.2),
    "strs": ("Strings", "strings", 1.2),
    "strg": ("Strings", "strings", 1.2),
    "violin": ("Strings", "strings", 1.4),
    "violins": ("Strings", "strings", 1.4),
    "viola": ("Strings", "strings", 1.4),
    "cello": ("Strings", "strings", 1.4),
    "orchestra": ("Strings", "strings", 1.3),
    "orch": ("Strings", "strings", 1.2),
    "pizz": ("Strings", "strings", 1.3),
    "pizzicato": ("Strings", "strings", 1.4),
    "spiccato": ("Strings", "strings", 1.4),
    # Brass
    "brass": ("Brass", "brass_stabs", 1.4),
    "brs": ("Brass", "brass_stabs", 1.3),
    "brss": ("Brass", "brass_stabs", 1.3),
    "synthbrass": ("Brass", "brass_stabs", 1.5),
    "horn": ("Brass", "brass_stabs", 1.3),
    "horns": ("Brass", "brass_stabs", 1.3),
    "hrn": ("Brass", "brass_stabs", 1.2),
    "trumpet": ("Brass", "brass_stabs", 1.4),
    "tpt": ("Brass", "brass_stabs", 1.3),
    "sax": ("Brass", "brass_stabs", 1.4),
    "saxophone": ("Brass", "brass_stabs", 1.4),
    "trombone": ("Brass", "brass_stabs", 1.4),
    "trb": ("Brass", "brass_stabs", 1.2),
    "stab": ("Brass", "brass_stabs", 1.1),
    "stabs": ("Brass", "brass_stabs", 1.1),
    "fanfare": ("Brass", "brass_stabs", 1.2),
    # Guitar
    "guitar": ("Guitar", "guitar", 1.4),
    "guitars": ("Guitar", "guitar", 1.4),
    "gtr": ("Guitar", "guitar", 1.4),
    "gtrs": ("Guitar", "guitar", 1.3),
    "gt": ("Guitar", "guitar", 1.1),
    "strat": ("Guitar", "guitar", 1.3),
    "tele": ("Guitar", "guitar", 1.2),
    "lespaul": ("Guitar", "guitar", 1.3),
    "nylon": ("Guitar", "guitar", 1.2),
    "wah": ("Guitar", "guitar", 1.1),
    "funkgtr": ("Guitar", "guitar", 1.5),
    # FX
    "fx": ("FX", "fx", 1.4),
    "sfx": ("FX", "fx", 1.4),
    "riser": ("FX", "fx", 1.4),
    "risers": ("FX", "fx", 1.3),
    "sweep": ("FX", "fx", 1.3),
    "sweeps": ("FX", "fx", 1.3),
    "impact": ("FX", "fx", 1.3),
    "impacts": ("FX", "fx", 1.3),
    "downlifter": ("FX", "fx", 1.4),
    "uplifter": ("FX", "fx", 1.4),
    "whoosh": ("FX", "fx", 1.3),
    "foley": ("FX", "fx", 1.3),
    "transition": ("FX", "fx", 1.2),
    "scratch": ("FX", "fx", 1.2),
    "siren": ("FX", "fx", 1.2),
    "laser": ("FX", "fx", 1.2),
    "vinyl": ("FX", "fx", 1.1),
    "noise": ("FX", "fx", 1.0),
}

_STYLE_TAG_MAP: Dict[str, Tuple[str, ...]] = {
    "gf": ("g_funk", "west_coast"),
    "gfunk": ("g_funk", "west_coast"),
    "wc": ("west_coast", "g_funk"),
    "westcoast": ("west_coast", "g_funk"),
    "rnb": ("rnb",),
    "neosoul": ("rnb", "soul"),
    "soul": ("soul", "rnb"),
    "funk": ("funk",),
    "fnk": ("funk",),
    "lofi": ("lofi",),
    "trap": ("trap",),
    "boombap": ("boom_bap",),
    "house": ("house",),
    "jazz": ("jazz",),
    "jazzy": ("jazz",),
    "warm": ("warm",),
    "analog": ("analog",),
    "vintage": ("vintage",),
    "retro": ("retro",),
    "classic": ("classic",),
    "clean": ("clean",),
    "dirty": ("dirty",),
    "dark": ("dark",),
    "bright": ("bright",),
    "punchy": ("punchy",),
    "smooth": ("smooth",),
    "soft": ("soft",),
    "glide": ("glide",),
    "mono": ("monophonic",),
    "monophonic": ("monophonic",),
    "poly": ("polyphonic",),
    "sub": ("sub",),
    "wah": ("wah",),
    "chorus": ("chorus",),
    "acoustic": ("acoustic",),
    "electric": ("electric",),
    "synth": ("synth",),
    "saw": ("saw",),
    "sine": ("sine",),
    "fm": ("fm",),
    "kit": ("kit",),
    "rhodes": ("rhodes",),
    "rhds": ("rhodes",),
    "moog": ("moog",),
    "808": ("808",),
    "909": ("909",),
}

_DEFAULT_ROLE_FOR_FAMILY: Dict[str, str] = {
    "Drums": "drum_kit",
    "Bass": "bass",
    "Keys": "keys",
    "Lead": "synth_lead",
    "Pad": "warm_pad",
    "Strings": "strings",
    "Brass": "brass_stabs",
    "Guitar": "guitar",
    "FX": "fx",
    "Unknown": "unknown",
}


def extract_xpm_program_type(xpm_path: Path | str) -> str:
    """Quickly extract ``<Program type="...">`` from an MPC ``.xpm`` XML file.

    Uses ``xml.etree.ElementTree.iterparse`` and stops immediately at the
    first ``<Program>`` start tag, with a fast header regex fallback for
    malformed vendor XML files.
    """
    p = Path(xpm_path)
    try:
        for _event, elem in ET.iterparse(p, events=("start",)):
            tag = elem.tag.split("}")[-1] if "}" in elem.tag else elem.tag
            if tag == "Program":
                return str(elem.attrib.get("type", "") or "").strip()
    except Exception:
        pass

    # Fallback: scan first 2KB header for <Program ... type="...">
    try:
        with p.open("r", encoding="utf-8", errors="ignore") as fh:
            head = fh.read(2048)
        m = re.search(r"<Program\b[^>]*\btype\s*=\s*['\"]([^'\"]+)['\"]", head, re.IGNORECASE)
        if m:
            return m.group(1).strip()
    except Exception:
        pass
    return ""


def classify_asset(
    path: Path | str,
    root: Path | str,
    xpm_program_type: str = "",
) -> ClassificationResult:
    """Deterministically classify an instrument file or folder from breadcrumbs + metadata.

    Pure stdlib, zero DSP/audio loading, ``<0.1ms`` per asset.
    """
    asset_path = Path(path)
    root_path = Path(root)

    try:
        rel = asset_path.relative_to(root_path)
        rel_parts = list(rel.parts)
    except ValueError:
        rel_parts = [asset_path.name]

    # Split into parent breadcrumb folders + leaf name
    if rel_parts:
        leaf_raw = rel_parts[-1]
        dir_parts = rel_parts[:-1]
    else:
        leaf_raw = asset_path.name
        dir_parts = []

    # Include pack folder name (root_path.name) as low-weight top breadcrumb context
    pack_part = root_path.name
    stem = Path(leaf_raw).stem if asset_path.suffix.lower() in INDEXABLE_EXTENSIONS else leaf_raw
    display_name = clean_display_name(stem)

    scores: Dict[str, float] = {fam: 0.0 for fam in CANONICAL_FAMILIES if fam != "Unknown"}
    role_votes: Dict[str, Dict[str, float]] = {fam: {} for fam in scores}
    tags_seen: List[str] = []

    def _add_tag(tag: str) -> None:
        if tag and tag not in tags_seen:
            tags_seen.append(tag)

    def _score_tokens(tokens: Sequence[str], weight_mult: float, is_leaf: bool = False) -> None:
        last_matched_fam: Optional[str] = None
        last_matched_role: Optional[str] = None
        for tok in tokens:
            if tok in _STYLE_TAG_MAP:
                for st in _STYLE_TAG_MAP[tok]:
                    _add_tag(st)
            rule = _FAMILY_TOKEN_RULES.get(tok)
            if rule is not None:
                fam, role_hint, base_w = rule
                contrib = base_w * weight_mult
                scores[fam] += contrib
                role_votes[fam][role_hint] = role_votes[fam].get(role_hint, 0.0) + contrib
                last_matched_fam = fam
                last_matched_role = role_hint
        # Linguistic head-noun tie-breaker for compound filenames (e.g. "Warm_Str_Pad" -> Pad, "Bass_Drum" -> Drums)
        if is_leaf and last_matched_fam is not None:
            scores[last_matched_fam] += 0.65 * weight_mult
            if last_matched_role is not None:
                role_votes[last_matched_fam][last_matched_role] = (
                    role_votes[last_matched_fam].get(last_matched_role, 0.0) + 0.65 * weight_mult
                )

    # 1. XPM Program Type signal
    prog_low = (xpm_program_type or "").strip().lower()
    if prog_low == "drumprogram":
        scores["Drums"] += 6.0
        role_votes["Drums"]["drum_kit"] = role_votes["Drums"].get("drum_kit", 0.0) + 4.0
        _add_tag("drum_program")
    elif prog_low == "keygroupprogram":
        _add_tag("keygroup")

    # 2. Pack root name (lightweight context — mainly for style tags, weak family weight)
    if pack_part:
        pack_tokens = _tokenize_segment(pack_part)
        _score_tokens(pack_tokens, weight_mult=0.5, is_leaf=False)

    # 3. Relative folder breadcrumb (deeper folders closer to asset get higher weight)
    n_dirs = len(dir_parts)
    for idx, seg in enumerate(dir_parts):
        dist_from_leaf = n_dirs - idx
        w = 2.0 if dist_from_leaf == 1 else 1.25
        _score_tokens(_tokenize_segment(seg), weight_mult=w, is_leaf=False)

    # 4. Leaf filename / folder stem (highest weight)
    leaf_tokens = _tokenize_segment(stem)
    _score_tokens(leaf_tokens, weight_mult=3.0, is_leaf=True)

    # Pick winning family
    best_family = "Unknown"
    best_score = 0.0
    for fam, sc in scores.items():
        if sc > best_score:
            best_score = sc
            best_family = fam

    if best_score <= 0.0:
        best_family = "Unknown"
        canonical_role = "unknown"
    else:
        fam_roles = role_votes.get(best_family, {})
        if fam_roles:
            canonical_role = max(fam_roles.items(), key=lambda kv: kv[1])[0]
            # For Keys, a specific sub-role (e.g. organ, rhodes, piano, clavinet, wurlitzer)
            # in the breadcrumb/filename should beat the generic "keys" family bucket.
            if best_family == "Keys" and canonical_role == "keys":
                specific_keys_roles = {
                    r: v for r, v in fam_roles.items() if r != "keys"
                }
                if specific_keys_roles:
                    canonical_role = max(
                        specific_keys_roles.items(), key=lambda kv: kv[1]
                    )[0]
        else:
            canonical_role = _DEFAULT_ROLE_FOR_FAMILY.get(best_family, "unknown")

        # Contextual role refinements for studio accuracy
        tag_set = set(tags_seen)
        if best_family == "Lead" and canonical_role == "synth_lead":
            if "g_funk" in tag_set or "west_coast" in tag_set:
                canonical_role = "whine_lead"
        elif best_family == "Bass" and canonical_role == "bass":
            if "moog" in tag_set or "g_funk" in tag_set:
                canonical_role = "moog_bass"
            elif "synth" in tag_set or "analog" in tag_set:
                canonical_role = "synth_bass"

    # Add canonical family lowercase tag if classified
    if best_family != "Unknown":
        _add_tag(best_family.lower())

    return ClassificationResult(
        family=best_family,
        canonical_role=canonical_role,
        display_name=display_name,
        tags=tags_seen,
    )


# ---------------------------------------------------------------------------
# First-Class VST3 Plugin Classifier & ID Normalization (Slice 10B)
# ---------------------------------------------------------------------------

# Token / collapsed-name -> (family, role_hint, base_weight, extra_tags)
_VST3_PLUGIN_RULES: Dict[str, Tuple[str, str, float, Tuple[str, ...]]] = {
    # Flagship wavetable / virtual-analog lead & poly synths
    "vital": ("Lead", "synth_lead", 1.5, ("synth", "wavetable")),
    "serum": ("Lead", "synth_lead", 1.5, ("synth", "wavetable")),
    "massive": ("Lead", "synth_lead", 1.4, ("synth", "wavetable")),
    "massivex": ("Lead", "synth_lead", 1.4, ("synth", "wavetable")),
    "sylenth": ("Lead", "synth_lead", 1.4, ("synth", "analog")),
    "sylenth1": ("Lead", "synth_lead", 1.4, ("synth", "analog")),
    "pigments": ("Lead", "synth_lead", 1.4, ("synth", "wavetable")),
    "phaseplant": ("Lead", "synth_lead", 1.4, ("synth", "wavetable")),
    "surge": ("Lead", "synth_lead", 1.4, ("synth",)),
    "surgext": ("Lead", "synth_lead", 1.4, ("synth",)),
    "spire": ("Lead", "synth_lead", 1.4, ("synth",)),
    "hive": ("Lead", "synth_lead", 1.4, ("synth",)),
    "zebra": ("Lead", "synth_lead", 1.4, ("synth",)),
    "zebra2": ("Lead", "synth_lead", 1.4, ("synth",)),
    "zebralette": ("Lead", "synth_lead", 1.3, ("synth",)),
    "diva": ("Lead", "synth_lead", 1.4, ("synth", "analog")),
    "helm": ("Lead", "synth_lead", 1.3, ("synth",)),
    "dexed": ("Lead", "synth_lead", 1.3, ("synth", "fm")),
    "fm8": ("Lead", "synth_lead", 1.3, ("synth", "fm")),
    "synth1": ("Lead", "synth_lead", 1.3, ("synth", "analog")),
    "tyrelln6": ("Lead", "synth_lead", 1.3, ("synth", "analog")),
    "repro": ("Lead", "synth_lead", 1.3, ("synth", "analog")),
    "prophet": ("Lead", "synth_lead", 1.3, ("synth", "analog")),
    # Iconic analog polysynths / pad machines
    "obxd": ("Pad", "warm_pad", 1.5, ("synth", "analog", "polyphonic")),
    "obx": ("Pad", "warm_pad", 1.4, ("synth", "analog", "polyphonic")),
    "obxa": ("Pad", "warm_pad", 1.4, ("synth", "analog", "polyphonic")),
    "oberheim": ("Pad", "warm_pad", 1.4, ("synth", "analog")),
    "omnisphere": ("Pad", "warm_pad", 1.4, ("synth", "warm")),
    "absynth": ("Pad", "warm_pad", 1.4, ("synth",)),
    "padshop": ("Pad", "warm_pad", 1.5, ("synth",)),
    "juno": ("Pad", "warm_pad", 1.4, ("synth", "analog")),
    "taluno": ("Pad", "warm_pad", 1.4, ("synth", "analog")),
    "jupiter": ("Pad", "warm_pad", 1.3, ("synth", "analog")),
    "solina": ("Pad", "warm_pad", 1.4, ("synth", "vintage")),
    "mellotron": ("Pad", "warm_pad", 1.3, ("vintage",)),
    # Bass instruments / synths
    "trilian": ("Bass", "bass", 1.5, ("bass",)),
    "sublab": ("Bass", "sub_bass", 1.5, ("sub", "808")),
    "sublabxl": ("Bass", "sub_bass", 1.5, ("sub", "808")),
    "modobass": ("Bass", "bass", 1.5, ("electric",)),
    "monark": ("Bass", "moog_bass", 1.5, ("moog", "analog", "synth")),
    "miniv": ("Bass", "moog_bass", 1.4, ("moog", "analog", "synth")),
    "sub37": ("Bass", "moog_bass", 1.4, ("moog", "analog", "synth")),
    "subboombass": ("Bass", "sub_bass", 1.5, ("sub", "synth")),
    "abl3": ("Bass", "synth_bass", 1.4, ("synth", "analog")),
    "phosycon": ("Bass", "synth_bass", 1.4, ("synth", "analog")),
    # Keys / Piano / Electric Piano / Organ
    "keyscape": ("Keys", "keys", 1.6, ("piano", "rhodes", "vintage")),
    "pianoteq": ("Keys", "piano", 1.5, ("piano", "acoustic")),
    "addictivekeys": ("Keys", "keys", 1.5, ("piano",)),
    "keyzone": ("Keys", "piano", 1.4, ("piano",)),
    "loungelizard": ("Keys", "rhodes", 1.5, ("rhodes", "electric")),
    "scarbee": ("Keys", "rhodes", 1.4, ("rhodes", "vintage")),
    "stage73": ("Keys", "rhodes", 1.5, ("rhodes", "vintage")),
    "ivory": ("Keys", "piano", 1.4, ("piano",)),
    "noire": ("Keys", "piano", 1.4, ("piano",)),
    "ravenscroft": ("Keys", "piano", 1.4, ("piano",)),
    "vb3": ("Keys", "organ", 1.5, ("vintage",)),
    "b3v": ("Keys", "organ", 1.5, ("vintage",)),
    "clavinetv": ("Keys", "clavinet", 1.5, ("funk", "vintage")),
    "wurliv": ("Keys", "wurlitzer", 1.5, ("vintage",)),
    "analoglab": ("Keys", "keys", 1.3, ("synth", "analog")),
    # Drums / Drum Machines
    "mtpowerdrumkit": ("Drums", "drum_kit", 1.6, ("kit", "acoustic")),
    "powerdrumkit": ("Drums", "drum_kit", 1.6, ("kit", "acoustic")),
    "addictivedrums": ("Drums", "drum_kit", 1.6, ("kit",)),
    "ezdrummer": ("Drums", "drum_kit", 1.6, ("kit",)),
    "superiordrummer": ("Drums", "drum_kit", 1.6, ("kit",)),
    "mododrum": ("Drums", "drum_kit", 1.5, ("kit",)),
    "sitala": ("Drums", "drum_kit", 1.5, ("kit",)),
    "battery": ("Drums", "drum_kit", 1.4, ("kit",)),
    "bfd": ("Drums", "drum_kit", 1.4, ("kit",)),
    "bfd3": ("Drums", "drum_kit", 1.4, ("kit",)),
    "ssd5": ("Drums", "drum_kit", 1.5, ("kit",)),
    "stevenslatedrums": ("Drums", "drum_kit", 1.5, ("kit",)),
    "microtonic": ("Drums", "drum_kit", 1.4, ("kit", "synth")),
    "drumazon": ("Drums", "drum_kit", 1.5, ("kit", "909")),
    "nepheton": ("Drums", "drum_kit", 1.5, ("kit", "808")),
    "kick2": ("Drums", "kick", 1.5, ("synth",)),
    # Strings / Orchestral Samplers
    "spitfire": ("Strings", "strings", 1.25, ("orchestral",)),
    "labs": ("Strings", "strings", 1.25, ("sampler",)),
    "spitfirelabs": ("Strings", "strings", 1.4, ("sampler", "orchestral")),
    "bbcso": ("Strings", "strings", 1.5, ("orchestral",)),
    "cinestrings": ("Strings", "strings", 1.5, ("orchestral",)),
    "albion": ("Strings", "strings", 1.4, ("orchestral",)),
    "sessionstrings": ("Strings", "strings", 1.5, ("orchestral",)),
    "kontakt": ("Strings", "strings", 1.1, ("sampler",)),
    # Guitar
    "ampleguitar": ("Guitar", "guitar", 1.5, ()),
    "shreddage": ("Guitar", "guitar", 1.5, ("electric",)),
    "realguitar": ("Guitar", "guitar", 1.5, ("acoustic",)),
    "realstrat": ("Guitar", "guitar", 1.5, ("electric",)),
    "sessionguitarist": ("Guitar", "guitar", 1.5, ()),
    # Brass
    "sessionhorns": ("Brass", "brass_stabs", 1.5, ()),
    "chrisheinhorns": ("Brass", "brass_stabs", 1.5, ()),
}


def _normalize_vst3_id(
    raw_id: str,
    display_name: str = "",
    file_or_identifier: str = "",
) -> str:
    """Ensure a VST3 catalog item ID always begins with ``vst3:``."""
    cleaned = (raw_id or "").strip()
    if cleaned:
        if cleaned.lower().startswith("vst3:"):
            suffix = cleaned[5:].strip()
            if suffix:
                return f"vst3:{suffix}"
        else:
            return f"vst3:{cleaned}"

    seed = (file_or_identifier or display_name).strip()
    if not seed:
        return ""
    slug_src = display_name.strip() or Path(seed).stem or seed
    slug = re.sub(r"[^a-z0-9]+", "_", slug_src.lower()).strip("_")[:32] or "plugin"
    digest = hashlib.sha1(seed.lower().encode("utf-8")).hexdigest()[:8]
    return f"vst3:{slug}_{digest}"


def _collapsed_and_bigram_tokens(text: str) -> List[str]:
    """Return collapsed alphanumeric key and adjacent word bigrams for plugin matching."""
    out: List[str] = []
    collapsed = re.sub(r"[^a-z0-9]+", "", (text or "").lower())
    if collapsed:
        out.append(collapsed)
    raw_words = [w.lower() for w in re.split(r"[^A-Za-z0-9]+", text or "") if w]
    for idx in range(len(raw_words) - 1):
        out.append(raw_words[idx] + raw_words[idx + 1])
    return out


def classify_vst3_plugin(
    display_name: str,
    manufacturer: str = "",
    category: str = "",
) -> ClassificationResult:
    """Deterministically classify a VST3 instrument from its name, category, and vendor.

    Pure stdlib, zero DSP/ML dependencies, ``<0.1ms`` per plugin.
    """
    clean_name = (display_name or "").strip() or "VST3 Plugin"
    scores: Dict[str, float] = {fam: 0.0 for fam in CANONICAL_FAMILIES if fam != "Unknown"}
    role_votes: Dict[str, Dict[str, float]] = {fam: {} for fam in scores}
    tags_seen: List[str] = ["vst3"]

    def _add_tag(tag: str) -> None:
        if tag and tag not in tags_seen:
            tags_seen.append(tag)

    def _score_general_tokens(tokens: Sequence[str], weight_mult: float) -> None:
        for tok in tokens:
            if tok in _STYLE_TAG_MAP:
                for st in _STYLE_TAG_MAP[tok]:
                    _add_tag(st)
            rule = _FAMILY_TOKEN_RULES.get(tok)
            if rule is not None:
                fam, role_hint, base_w = rule
                contrib = base_w * weight_mult
                scores[fam] += contrib
                role_votes[fam][role_hint] = role_votes[fam].get(role_hint, 0.0) + contrib

    def _score_plugin_rules(candidates: Iterable[str], weight_mult: float) -> None:
        seen_keys: Set[str] = set()
        for key in candidates:
            if not key or key in seen_keys:
                continue
            seen_keys.add(key)
            prule = _VST3_PLUGIN_RULES.get(key)
            if prule is not None:
                fam, role_hint, base_w, extra_tags = prule
                contrib = base_w * weight_mult
                scores[fam] += contrib
                role_votes[fam][role_hint] = role_votes[fam].get(role_hint, 0.0) + contrib
                for et in extra_tags:
                    _add_tag(et)

    name_tokens = _tokenize_segment(clean_name)
    cat_tokens = _tokenize_segment(category or "")
    mfr_tokens = _tokenize_segment(manufacturer or "")

    # 1. Explicit musical family tokens in display_name (highest weight)
    _score_general_tokens(name_tokens, weight_mult=3.0)

    # 2. Explicit musical family tokens in VST3 category string (e.g. "Instrument|Piano")
    _score_general_tokens(cat_tokens, weight_mult=2.5)

    # 3. Known VST3 plugin heuristics (display_name tokens + collapsed forms)
    name_keys = list(name_tokens) + _collapsed_and_bigram_tokens(clean_name)
    _score_plugin_rules(name_keys, weight_mult=2.2)

    # 4. Vendor context (low weight for family, helpful for tags & brand-specific instruments)
    _score_general_tokens(mfr_tokens, weight_mult=0.5)
    mfr_keys = list(mfr_tokens) + _collapsed_and_bigram_tokens(manufacturer or "")
    _score_plugin_rules(mfr_keys, weight_mult=0.7)

    # Pick winning family
    best_family = "Unknown"
    best_score = 0.0
    for fam, sc in scores.items():
        if sc > best_score:
            best_score = sc
            best_family = fam

    all_tokens = set(name_tokens) | set(cat_tokens)
    if best_score <= 0.0:
        # Generic VST3 synth fallback when category/name says Synth/Synthesizer
        if "synth" in all_tokens or "synthesizer" in all_tokens:
            best_family = "Lead"
            canonical_role = "synth_lead"
            _add_tag("synth")
        else:
            best_family = "Unknown"
            canonical_role = "unknown"
    else:
        fam_roles = role_votes.get(best_family, {})
        if fam_roles:
            canonical_role = max(fam_roles.items(), key=lambda kv: kv[1])[0]
        else:
            canonical_role = _DEFAULT_ROLE_FOR_FAMILY.get(best_family, "unknown")

    if "sampler" in all_tokens:
        _add_tag("sampler")
    if best_family != "Unknown":
        _add_tag(best_family.lower())

    return ClassificationResult(
        family=best_family,
        canonical_role=canonical_role,
        display_name=clean_name,
        tags=tags_seen,
    )


_ALWAYS_PLAYABLE_SOURCE_TYPES: Set[str] = {
    "apollo_analog",
    "apollo_studio",
    "vst3",
}

_XPM_AUDIO_FALLBACK_EXTENSIONS: Tuple[str, ...] = (".wav", ".aif", ".aiff", ".flac")

# Matches SFZ `default_path=` and `sample=` opcodes while allowing spaces inside filenames
_SFZ_PATH_OPCODE_RE = re.compile(
    r"(?:^|[\s>])(default_path|sample)\s*=\s*(.+?)(?=(?:\s+[a-zA-Z_][a-zA-Z0-9_]*\s*=|\s*<|$))",
    re.IGNORECASE | re.MULTILINE,
)


def _extract_xpm_layer_sample_refs(xpm_path: Path) -> List[str]:
    """Extract non-empty ``<SampleFile>`` / ``<SampleName>`` texts inside ``<Layer>`` elements."""
    refs: List[str] = []
    parsed_ok = False
    try:
        tree = ET.parse(xpm_path)
        root = tree.getroot()
        parsed_ok = True
        for elem in root.iter():
            tag = elem.tag.split("}")[-1] if "}" in elem.tag else elem.tag
            if tag.lower() != "layer":
                continue
            for child in elem.iter():
                if child is elem:
                    continue
                ctag = child.tag.split("}")[-1] if "}" in child.tag else child.tag
                if ctag.lower() in {"samplefile", "samplename"}:
                    txt = (child.text or "").strip()
                    if txt:
                        refs.append(txt)
    except Exception:
        parsed_ok = False

    if not parsed_ok:
        try:
            raw_text = xpm_path.read_text(encoding="utf-8", errors="ignore")
            for layer_match in re.finditer(
                r"<Layer\b[^>]*>(.*?)</Layer>", raw_text, re.IGNORECASE | re.DOTALL
            ):
                block = layer_match.group(1)
                for tag_match in re.finditer(
                    r"<(?:SampleFile|SampleName)\b[^>]*>(.*?)</(?:SampleFile|SampleName)>",
                    block,
                    re.IGNORECASE | re.DOTALL,
                ):
                    txt = tag_match.group(1).strip()
                    if txt:
                        refs.append(txt)
        except OSError:
            return []
    return refs


def _xpm_ref_exists_fast(xpm_dir: Path, search_dirs: Sequence[Path], ref: str) -> bool:
    """Check XPM parent dir and ``Samples/`` subfolder for a single sample reference."""
    ref_norm = ref.replace("\\", "/").strip()
    if not ref_norm:
        return False
    ref_path = Path(ref_norm)
    base_name = ref_path.name
    if not base_name:
        return False

    has_audio_ext = ref_path.suffix.lower() in AUDIO_EXTENSIONS
    if has_audio_ext:
        if ref_path.is_absolute() and ref_path.is_file():
            return True
        rel_candidates = [ref_norm] if not ref_path.is_absolute() else []
        name_candidates = [base_name]
    else:
        if ref_path.is_absolute():
            for ext in _XPM_AUDIO_FALLBACK_EXTENSIONS:
                if Path(f"{ref_norm}{ext}").is_file():
                    return True
        rel_candidates = (
            [f"{ref_norm}{ext}" for ext in _XPM_AUDIO_FALLBACK_EXTENSIONS]
            if not ref_path.is_absolute()
            else []
        )
        name_candidates = [f"{base_name}{ext}" for ext in _XPM_AUDIO_FALLBACK_EXTENSIONS]

    for rel_cand in rel_candidates:
        if (xpm_dir / rel_cand).is_file():
            return True
        for sdir in search_dirs[1:]:
            if (sdir / rel_cand).is_file():
                return True

    for name_cand in name_candidates:
        for sdir in search_dirs:
            if (sdir / name_cand).is_file():
                return True

    return False


def _is_xpm_playable(xpm_path: Path) -> bool:
    """Return ``True`` if an XPM file has ``>= 1`` ``<Layer>`` referencing an existing audio file."""
    if not xpm_path.is_file():
        return False
    refs = _extract_xpm_layer_sample_refs(xpm_path)
    if not refs:
        return False

    xpm_dir = xpm_path.parent
    search_dirs: List[Path] = [xpm_dir]
    for sub in ("Samples", "samples"):
        sub_dir = xpm_dir / sub
        if sub_dir.is_dir() and sub_dir not in search_dirs:
            search_dirs.append(sub_dir)

    # Fast path: direct parent dir and Samples/ subfolder
    for ref in refs:
        if _xpm_ref_exists_fast(xpm_dir, search_dirs, ref):
            return True

    # Recursive fallback under XPM parent directory (walked at most once)
    audio_names_lower: Set[str] = set()
    audio_stems_lower: Set[str] = set()
    for dirpath_str, dirnames, filenames in os.walk(xpm_dir, topdown=True):
        dirnames[:] = [d for d in dirnames if not _is_skipped_dir(d)]
        for fname in filenames:
            if fname.startswith("."):
                continue
            dot = fname.rfind(".")
            if dot != -1 and fname[dot:].lower() in AUDIO_EXTENSIONS:
                audio_names_lower.add(fname.lower())
                audio_stems_lower.add(fname[:dot].lower())

    if not audio_names_lower:
        return False

    for ref in refs:
        ref_norm = ref.replace("\\", "/").strip()
        base = Path(ref_norm).name
        if not base:
            continue
        base_low = base.lower()
        if Path(base).suffix.lower() in AUDIO_EXTENSIONS:
            if base_low in audio_names_lower:
                return True
        else:
            if base_low in audio_stems_lower:
                return True
            for ext in _XPM_AUDIO_FALLBACK_EXTENSIONS:
                if (base_low + ext) in audio_names_lower:
                    return True

    return False


def _is_sfz_playable(sfz_path: Path) -> bool:
    """Return ``True`` if an SFZ file has ``>= 1`` ``sample=`` resolving to an existing audio file."""
    if not sfz_path.is_file():
        return False
    try:
        raw_text = sfz_path.read_text(encoding="utf-8", errors="ignore")
    except OSError:
        return False

    cleaned = "\n".join(line.split("//", 1)[0] for line in raw_text.splitlines())
    sfz_dir = sfz_path.parent
    default_path = ""

    for match in _SFZ_PATH_OPCODE_RE.finditer(cleaned):
        opcode = match.group(1).lower()
        val = match.group(2).strip().strip('"').strip("'").strip()
        val_norm = val.replace("\\", "/")
        if opcode == "default_path":
            default_path = val_norm
            continue

        if not val_norm or val_norm.startswith("*"):
            continue

        sample_path = Path(val_norm)
        if sample_path.is_absolute():
            if sample_path.is_file() and sample_path.suffix.lower() in AUDIO_EXTENSIONS:
                return True
            continue

        if default_path:
            dp_path = Path(default_path)
            cand = (
                dp_path / val_norm
                if dp_path.is_absolute()
                else sfz_dir / default_path.lstrip("/") / val_norm
            )
        else:
            cand = sfz_dir / val_norm

        if cand.is_file() and cand.suffix.lower() in AUDIO_EXTENSIONS:
            return True

    return False


def _is_folder_playable(folder_path: Path) -> bool:
    """Return ``True`` if ``folder_path`` is an existing directory with ``>= 1`` audio file."""
    if not folder_path.is_dir():
        return False
    for _dirpath, dirnames, filenames in os.walk(folder_path, topdown=True):
        dirnames[:] = [d for d in dirnames if not _is_skipped_dir(d)]
        for fname in filenames:
            if fname.startswith("."):
                continue
            dot = fname.rfind(".")
            if dot != -1 and fname[dot:].lower() in AUDIO_EXTENSIONS:
                return True
    return False


def is_item_playable(item: CatalogItem) -> bool:
    """Return ``True`` if ``item`` can be loaded and played with non-empty audio.

    - ``apollo_analog``, ``apollo_studio``, ``vst3`` -> ``True``.
    - ``xpm`` -> file exists and XML contains ``>= 1`` ``<Layer>`` with non-empty
      ``<SampleFile>`` or ``<SampleName>`` resolving to an existing audio file on disk.
    - ``sfz`` -> file exists and contains ``>= 1`` ``sample=`` opcode resolving to
      an existing audio file relative to SFZ parent dir (respecting ``default_path=``).
    - ``sf2``, ``audio`` -> file exists on disk.
    - ``multisample_folder`` -> directory exists on disk and contains ``>= 1`` audio file.
    """
    src = (item.source_type or "").strip().lower()
    if src in _ALWAYS_PLAYABLE_SOURCE_TYPES:
        return True

    raw_path = (item.path or "").strip()
    if not raw_path:
        return False

    asset_path = Path(raw_path)
    if src == "xpm":
        return _is_xpm_playable(asset_path)
    if src == "sfz":
        return _is_sfz_playable(asset_path)
    if src in {"sf2", "audio"}:
        return asset_path.is_file()
    if src == "multisample_folder":
        return _is_folder_playable(asset_path)
    return False


# ---------------------------------------------------------------------------
# Role Normalization & Default Routing Helpers
# ---------------------------------------------------------------------------

_SPECIFIC_SUB_ROLES: Set[str] = {
    "rhodes",
    "wurlitzer",
    "clavinet",
    "piano",
    "organ",
    "strings",
    "brass",
    "guitar",
}

# Ordered from most specific to least specific so compound labels like
# "Rhodes Electric Piano" resolve to "rhodes" rather than generic "piano".
_SUB_ROLE_TOKEN_GROUPS: Tuple[Tuple[str, Set[str]], ...] = (
    ("rhodes", {"rhodes", "rhds", "rhode", "epiano", "ep", "tine", "suitcase"}),
    ("wurlitzer", {"wurlitzer", "wurli", "wurly", "wurl"}),
    ("clavinet", {"clavinet", "clav", "clv"}),
    ("organ", {"organ", "organs", "org", "hammond", "b3"}),
    ("piano", {"piano", "pianos", "pno", "grand"}),
    (
        "strings",
        {
            "strings",
            "string",
            "str",
            "strs",
            "strg",
            "violin",
            "violins",
            "viola",
            "cello",
            "orchestra",
            "orch",
            "pizz",
            "pizzicato",
            "spiccato",
        },
    ),
    (
        "brass",
        {
            "brass",
            "brs",
            "brss",
            "synthbrass",
            "horn",
            "horns",
            "hrn",
            "trumpet",
            "tpt",
            "sax",
            "saxophone",
            "trombone",
            "trb",
            "fanfare",
        },
    ),
    (
        "guitar",
        {
            "guitar",
            "guitars",
            "gtr",
            "gtrs",
            "gt",
            "strat",
            "tele",
            "lespaul",
            "nylon",
            "funkgtr",
        },
    ),
)


def _infer_specific_sub_role(*values: str) -> str:
    """Infer a specific musical sub-role (e.g. ``rhodes``, ``organ``, ``piano``) or ``""``."""
    for raw in values:
        norm = _normalize_role_token(raw)
        if not norm:
            continue
        if norm in _SPECIFIC_SUB_ROLES:
            return norm
        if norm in {"brass_stabs", "synth_brass"}:
            return "brass"
        if norm in {"electric_piano", "e_piano", "epiano"}:
            return "rhodes"
        tokens = set(_tokenize_segment(raw))
        if "electric" in tokens and "piano" in tokens and not (
            tokens & {"wurlitzer", "wurli", "wurly", "wurl", "clavinet", "clav"}
        ):
            return "rhodes"
        for sub_role, tok_set in _SUB_ROLE_TOKEN_GROUPS:
            if tokens & tok_set:
                return sub_role
    return ""


def _has_sub_role_conflict(
    target_sub_role: str,
    item_canonical_role: str,
    item_display_name: str = "",
    *,
    user_edited: bool = False,
) -> bool:
    """Return ``True`` when an unpinned item's sub-role conflicts with ``target_sub_role``."""
    if not target_sub_role or target_sub_role not in _SPECIFIC_SUB_ROLES:
        return False
    item_sub_role = _infer_specific_sub_role(item_canonical_role)
    if not item_sub_role and not user_edited and item_display_name:
        item_sub_role = _infer_specific_sub_role(item_display_name)
    if not item_sub_role:
        return False
    return item_sub_role != target_sub_role

_ANALOG_PREFERRED_ROLES: Set[str] = {
    "lead",
    "whine_lead",
    "gfunk_lead",
    "g_funk_lead",
    "talkbox",
    "talkbox_lead",
    "synth_lead",
    "saw_lead",
    "mono_lead",
    "moog_bass",
    "synth_bass",
    "analog_bass",
    "pad",
    "warm_pad",
    "synth_pad",
    "analog_pad",
    "brass_stabs",
    "synth_brass",
}

_ROLE_TO_FAMILY_HINTS: Dict[str, str] = {
    "drums": "Drums",
    "drum": "Drums",
    "drum_kit": "Drums",
    "kit": "Drums",
    "kick": "Drums",
    "snare": "Drums",
    "hihat": "Drums",
    "clap": "Drums",
    "percussion": "Drums",
    "bass": "Bass",
    "sub_bass": "Bass",
    "moog_bass": "Bass",
    "synth_bass": "Bass",
    "808_bass": "Bass",
    "slap_bass": "Bass",
    "acoustic_bass": "Bass",
    "electric_bass": "Bass",
    "keys": "Keys",
    "piano": "Keys",
    "rhodes": "Keys",
    "epiano": "Keys",
    "wurlitzer": "Keys",
    "clavinet": "Keys",
    "organ": "Keys",
    "lead": "Lead",
    "whine_lead": "Lead",
    "gfunk_lead": "Lead",
    "talkbox_lead": "Lead",
    "synth_lead": "Lead",
    "pad": "Pad",
    "warm_pad": "Pad",
    "synth_pad": "Pad",
    "strings": "Strings",
    "brass": "Brass",
    "brass_stabs": "Brass",
    "synth_brass": "Brass",
    "guitar": "Guitar",
    "fx": "FX",
}


def _normalize_role_token(value: str) -> str:
    return re.sub(r"[^a-z0-9]+", "_", (value or "").strip().lower()).strip("_")


def _infer_family_for_role(role: str, track_name: str = "") -> str:
    for raw in (role, track_name):
        norm = _normalize_role_token(raw)
        if not norm:
            continue
        if norm in _ROLE_TO_FAMILY_HINTS:
            return _ROLE_TO_FAMILY_HINTS[norm]
        if norm in _CANONICAL_FAMILY_MAP:
            return _CANONICAL_FAMILY_MAP[norm]
        # Token-based inference
        for tok in _tokenize_segment(raw):
            if tok in _FAMILY_TOKEN_RULES:
                return _FAMILY_TOKEN_RULES[tok][0]
    return "Unknown"


def _normalize_genre_tokens(genre: str) -> Set[str]:
    norm = _normalize_role_token(genre)
    if not norm:
        return set()
    out: Set[str] = {norm}
    if norm in {"g_funk", "gfunk"}:
        out.update({"g_funk", "west_coast"})
        return out
    if norm in {"r_b", "rnb"}:
        out.update({"rnb", "soul"})
        return out
    if norm in {"lo_fi", "lofi"}:
        out.add("lofi")
        return out
    if norm in {"boom_bap", "boombap"}:
        out.add("boom_bap")
        return out
    for tok in _tokenize_segment(genre):
        if len(tok) >= 2:
            out.add(tok)
            if tok in _STYLE_TAG_MAP:
                out.update(_STYLE_TAG_MAP[tok])
    return out


# ---------------------------------------------------------------------------
# Fast Directory Fingerprinting & Scanning Helpers
# ---------------------------------------------------------------------------

def _is_skipped_dir(name: str) -> bool:
    return name.startswith(".") or name in SKIP_DIR_NAMES


def _compute_dir_fingerprint(root_path: Path) -> Tuple[int, int]:
    """Compute ``(max_mtime_ns, indexable_file_count)`` across arbitrary depth.

    Uses ``os.scandir`` recursively (no file opens) so unchanged trees verify
    in ``<5ms``.
    """
    if not root_path.exists():
        return (0, 0)

    if root_path.is_file():
        st = root_path.stat()
        count = 1 if root_path.suffix.lower() in INDEXABLE_EXTENSIONS else 0
        return (st.st_mtime_ns, count)

    max_mtime = 0
    file_count = 0
    stack: List[str] = [str(root_path)]

    try:
        max_mtime = root_path.stat().st_mtime_ns
    except OSError:
        pass

    while stack:
        current = stack.pop()
        try:
            with os.scandir(current) as it:
                for entry in it:
                    name = entry.name
                    try:
                        if entry.is_dir(follow_symlinks=False):
                            if _is_skipped_dir(name):
                                continue
                            st = entry.stat(follow_symlinks=False)
                            if st.st_mtime_ns > max_mtime:
                                max_mtime = st.st_mtime_ns
                            stack.append(entry.path)
                        elif entry.is_file(follow_symlinks=False):
                            dot_idx = name.rfind(".")
                            if dot_idx != -1 and name[dot_idx:].lower() in INDEXABLE_EXTENSIONS:
                                file_count += 1
                                st = entry.stat(follow_symlinks=False)
                                if st.st_mtime_ns > max_mtime:
                                    max_mtime = st.st_mtime_ns
                    except OSError:
                        continue
        except OSError:
            continue

    return (max_mtime, file_count)


def _is_note_named_audio(filename: str) -> bool:
    stem = Path(filename).stem
    return _NOTE_NAME_RE.search(stem) is not None


def _make_item_id(prefix: str, asset_path: Path) -> str:
    norm = _normalize_posix_path(asset_path.resolve())
    digest = hashlib.sha1(norm.lower().encode("utf-8")).hexdigest()[:8]
    slug_src = asset_path.stem if asset_path.suffix.lower() in INDEXABLE_EXTENSIONS else asset_path.name
    slug = re.sub(r"[^a-z0-9]+", "_", slug_src.lower()).strip("_")[:32] or "item"
    return f"{prefix}:{slug}_{digest}"


def _copy_pack_into_library(src_path: Path, dest_path: Path) -> Path:
    """Copy a source folder (or single file) into ``dest_path`` cleanly."""
    if src_path.is_file():
        dest_path.mkdir(parents=True, exist_ok=True)
        dest_file = dest_path / src_path.name
        if src_path.resolve() != dest_file.resolve():
            shutil.copy2(src_path, dest_file)
        return dest_file

    if src_path.resolve() == dest_path.resolve():
        return dest_path

    def _ignore(_dir: str, names: List[str]) -> Set[str]:
        return {n for n in names if _is_skipped_dir(n)}

    dest_path.parent.mkdir(parents=True, exist_ok=True)
    shutil.copytree(src_path, dest_path, dirs_exist_ok=True, ignore=_ignore)
    return dest_path


# ---------------------------------------------------------------------------
# InstrumentCatalog
# ---------------------------------------------------------------------------

class InstrumentCatalog:
    """Unified Instant Instrument Catalog (``catalog.v1``)."""

    def __init__(
        self,
        catalog_path: Optional[Path | str] = None,
        library_root: Optional[Path | str] = None,
        auto_load: bool = True,
    ) -> None:
        self.catalog_path: Path = (
            Path(catalog_path).expanduser()
            if catalog_path is not None
            else get_default_catalog_path()
        )
        self.library_root: Path = (
            Path(library_root).expanduser()
            if library_root is not None
            else get_default_library_root()
        )

        self.schema_version: int = CATALOG_SCHEMA_VERSION
        self.catalog_format: str = CATALOG_FORMAT
        self.updated_at: float = time.time()

        self._sources: List[CatalogSource] = []
        self._items: List[CatalogItem] = []
        self._items_by_id: Dict[str, CatalogItem] = {}
        self._user_overrides: Dict[str, Dict[str, Any]] = {}

        if auto_load and self.catalog_path.exists():
            self.load()
        else:
            self._ensure_builtin_presets()
            self._apply_all_overrides()

    # -- Properties ---------------------------------------------------------

    @property
    def sources(self) -> List[CatalogSource]:
        return list(self._sources)

    @property
    def items(self) -> List[CatalogItem]:
        return list(self._items)

    @property
    def user_overrides(self) -> Dict[str, Dict[str, Any]]:
        return {k: dict(v) for k, v in self._user_overrides.items()}

    def get_item(self, item_id: str) -> Optional[CatalogItem]:
        return self._items_by_id.get(item_id)

    def get_vst3_instruments(self) -> List[CatalogItem]:
        """Return all registered VST3 plugin instruments in catalog order."""
        return [item for item in self._items if item.source_type == "vst3"]

    def upsert_vst3_plugins(
        self,
        plugins: Sequence[Mapping[str, Any]],
        *,
        save: bool = False,
    ) -> int:
        """Sync the catalog's ``vst3`` instruments to a freshly scanned plugin snapshot.

        - Ensures every item ID starts with ``vst3:``, sets ``source_type="vst3"``,
          ``pack_name=manufacturer or "VST3 Plugins"``, and ``path=file_or_identifier``.
        - Deterministically classifies ``family`` and ``canonical_role`` from name,
          category, and manufacturer tokens, always including the ``"vst3"`` tag.
        - Removes stale ``vst3:*`` entries no longer present in the scan snapshot
          while keeping ALL non-VST3 items and the full ``user_overrides`` map intact
          so Favorite, Pin-to-Role, and Re-Tag overrides survive re-scans and
          re-installations.

        Returns the number of registered VST3 plugins after sync.
        """
        new_vst3_items: List[CatalogItem] = []
        seen_index: Dict[str, int] = {}

        for raw in plugins:
            if not isinstance(raw, Mapping):
                continue

            raw_id = str(raw.get("id", "") or "").strip()
            raw_display = str(
                raw.get("display_name")
                or raw.get("displayName")
                or raw.get("name")
                or ""
            ).strip()
            manufacturer = str(
                raw.get("manufacturer") or raw.get("vendor") or ""
            ).strip()
            category = str(raw.get("category", "") or "").strip()
            file_or_identifier = str(
                raw.get("file_or_identifier")
                or raw.get("fileOrIdentifier")
                or raw.get("path")
                or ""
            ).strip()

            item_id = _normalize_vst3_id(raw_id, raw_display, file_or_identifier)
            if not item_id:
                continue

            if not raw_display:
                if file_or_identifier:
                    raw_display = clean_display_name(Path(file_or_identifier).stem)
                else:
                    raw_display = clean_display_name(item_id[5:])

            cls_res = classify_vst3_plugin(
                display_name=raw_display,
                manufacturer=manufacturer,
                category=category,
            )
            tags = list(cls_res.tags)
            extra_tags = raw.get("tags")
            if isinstance(extra_tags, (list, tuple)):
                for extra in extra_tags:
                    t_str = str(extra).strip()
                    if t_str and t_str not in tags:
                        tags.append(t_str)
            if "vst3" not in tags:
                tags.insert(0, "vst3")

            item = CatalogItem(
                id=item_id,
                display_name=cls_res.display_name,
                family=cls_res.family,
                canonical_role=cls_res.canonical_role,
                pack_name=manufacturer if manufacturer else "VST3 Plugins",
                source_type="vst3",
                path=_normalize_posix_path(file_or_identifier)
                if file_or_identifier
                else "",
                tags=tags,
                favorite=False,
                pinned_role="",
                user_edited=False,
            )
            self._apply_override_to_item(item)

            if item_id in seen_index:
                new_vst3_items[seen_index[item_id]] = item
            else:
                seen_index[item_id] = len(new_vst3_items)
                new_vst3_items.append(item)

        # Keep all non-VST3 items intact; replace stale VST3 entries with new snapshot.
        kept_non_vst3 = [
            it
            for it in self._items
            if it.source_type != "vst3" and not it.id.lower().startswith("vst3:")
        ]
        self._items = kept_non_vst3 + new_vst3_items
        self._items_by_id = {it.id: it for it in self._items}

        self._ensure_builtin_presets()
        self._apply_all_overrides()

        if save:
            self.save()

        return len(new_vst3_items)

    # -- Serialization (Atomic Read/Write) ----------------------------------

    def to_dict(self) -> Dict[str, Any]:
        """Serialize the catalog to the exact ``catalog.v1`` JSON schema."""
        return {
            "schema_version": self.schema_version,
            "catalog_format": self.catalog_format,
            "updated_at": float(self.updated_at),
            "sources": [s.to_dict() for s in self._sources],
            "items": [item.to_dict() for item in self._items],
            "user_overrides": {
                item_id: {
                    "display_name": str(ov.get("display_name", "")),
                    "family": normalize_family(str(ov.get("family", "Unknown"))),
                    "canonical_role": str(ov.get("canonical_role", "")),
                    "tags": [str(t) for t in ov.get("tags", [])],
                    "favorite": bool(ov.get("favorite", False)),
                    "pinned_role": str(ov.get("pinned_role", "")),
                }
                for item_id, ov in self._user_overrides.items()
            },
        }

    def save(self, path: Optional[Path | str] = None) -> Path:
        """Atomically persist the catalog JSON so concurrent readers never see partial writes."""
        target = Path(path).expanduser() if path is not None else self.catalog_path
        target.parent.mkdir(parents=True, exist_ok=True)
        self.updated_at = time.time()
        payload = json.dumps(self.to_dict(), indent=2, ensure_ascii=True)

        fd, tmp_name = tempfile.mkstemp(
            prefix=".instrument_catalog_",
            suffix=".tmp",
            dir=str(target.parent),
        )
        try:
            with os.fdopen(fd, "w", encoding="utf-8") as fh:
                fh.write(payload)
                fh.flush()
            os.replace(tmp_name, target)
        except Exception:
            try:
                os.unlink(tmp_name)
            except OSError:
                pass
            raise
        return target

    def load(self, path: Optional[Path | str] = None) -> bool:
        """Load the catalog JSON from disk (``<5ms``), seeding built-ins and overrides."""
        target = Path(path).expanduser() if path is not None else self.catalog_path
        if not target.exists():
            self._sources = []
            self._items = []
            self._items_by_id = {}
            self._user_overrides = {}
            self._ensure_builtin_presets()
            return False

        raw = json.loads(target.read_text(encoding="utf-8"))
        if not isinstance(raw, dict):
            raise ValueError(f"Invalid catalog JSON root in {target}")

        self.schema_version = int(raw.get("schema_version", CATALOG_SCHEMA_VERSION))
        self.catalog_format = str(raw.get("catalog_format", CATALOG_FORMAT))
        self.updated_at = float(raw.get("updated_at", time.time()))

        raw_sources = raw.get("sources", [])
        self._sources = [
            CatalogSource.from_dict(s)
            for s in raw_sources
            if isinstance(s, dict) and s.get("root_path")
        ]

        raw_overrides = raw.get("user_overrides", {})
        self._user_overrides = {}
        if isinstance(raw_overrides, dict):
            for item_id, ov in raw_overrides.items():
                if isinstance(ov, dict):
                    self._user_overrides[str(item_id)] = {
                        "display_name": str(ov.get("display_name", "")),
                        "family": normalize_family(str(ov.get("family", "Unknown"))),
                        "canonical_role": str(ov.get("canonical_role", "")),
                        "tags": [str(t) for t in ov.get("tags", [])]
                        if isinstance(ov.get("tags"), list)
                        else [],
                        "favorite": bool(ov.get("favorite", False)),
                        "pinned_role": str(ov.get("pinned_role", "") or ""),
                    }

        raw_items = raw.get("items", [])
        self._items = []
        self._items_by_id = {}
        if isinstance(raw_items, list):
            for entry in raw_items:
                if isinstance(entry, dict) and entry.get("id"):
                    item = CatalogItem.from_dict(entry)
                    self._add_or_replace_item(item)

        self._ensure_builtin_presets()
        self._apply_all_overrides()
        return True

    # -- Built-Ins & Overrides ----------------------------------------------

    def _add_or_replace_item(self, item: CatalogItem) -> None:
        if item.id in self._items_by_id:
            for idx, existing in enumerate(self._items):
                if existing.id == item.id:
                    self._items[idx] = item
                    break
        else:
            self._items.append(item)
        self._items_by_id[item.id] = item

    def _ensure_builtin_presets(self) -> None:
        """Ensure all 8 Apollo Analog factory presets are present in the catalog."""
        presets = get_apollo_analog_presets()
        missing = [p for p in presets if p.id not in self._items_by_id]
        if missing:
            # Keep built-in presets ordered at the front for deterministic JSON
            self._items = missing + self._items
            for p in missing:
                self._items_by_id[p.id] = p

    def seed_apollo_studio_presets(self, *, save: bool = False) -> int:
        """Opt-in helper to register all 16 Apollo Studio built-in presets in this catalog."""
        added = 0
        for preset in get_apollo_studio_presets():
            if preset.id not in self._items_by_id:
                self._apply_override_to_item(preset)
                self._add_or_replace_item(preset)
                added += 1
        if added > 0 and save:
            self.save()
        return added

    def _apply_override_to_item(self, item: CatalogItem) -> None:
        ov = self._user_overrides.get(item.id)
        if not ov:
            return
        if ov.get("display_name"):
            item.display_name = str(ov["display_name"])
        if ov.get("family"):
            item.family = normalize_family(str(ov["family"]))
        if ov.get("canonical_role"):
            item.canonical_role = str(ov["canonical_role"])
        if isinstance(ov.get("tags"), list):
            item.tags = [str(t) for t in ov["tags"]]
        if "favorite" in ov:
            item.favorite = bool(ov["favorite"])
        if "pinned_role" in ov:
            item.pinned_role = str(ov["pinned_role"] or "")
        item.user_edited = True

    def _apply_all_overrides(self) -> None:
        for item in self._items:
            self._apply_override_to_item(item)

    def retag(
        self,
        instrument_id: str,
        *,
        family: Optional[str] = None,
        canonical_role: Optional[str] = None,
        display_name: Optional[str] = None,
        tags: Optional[Sequence[str]] = None,
        favorite: Optional[bool] = None,
        pinned_role: Optional[str] = None,
        save: bool = True,
    ) -> CatalogItem:
        """Persist user overrides for an item so they always survive rescans."""
        item = self._items_by_id.get(instrument_id)
        if item is None:
            raise KeyError(f"Instrument not found in catalog: {instrument_id}")

        existing_ov = self._user_overrides.get(instrument_id, {})
        new_display = (
            str(display_name)
            if display_name is not None
            else str(existing_ov.get("display_name") or item.display_name)
        )
        new_family = (
            normalize_family(family)
            if family is not None
            else normalize_family(str(existing_ov.get("family") or item.family))
        )
        new_role = (
            str(canonical_role)
            if canonical_role is not None
            else str(existing_ov.get("canonical_role") or item.canonical_role)
        )
        existing_tags = existing_ov.get("tags")
        if tags is not None:
            new_tags = [str(t) for t in tags]
        elif isinstance(existing_tags, list):
            new_tags = [str(t) for t in existing_tags]
        else:
            new_tags = list(item.tags)
        new_favorite = (
            bool(favorite)
            if favorite is not None
            else bool(existing_ov.get("favorite", item.favorite))
        )
        new_pinned = (
            str(pinned_role)
            if pinned_role is not None
            else str(existing_ov.get("pinned_role", item.pinned_role))
        )

        self._user_overrides[instrument_id] = {
            "display_name": new_display,
            "family": new_family,
            "canonical_role": new_role,
            "tags": new_tags,
            "favorite": new_favorite,
            "pinned_role": new_pinned,
        }
        self._apply_override_to_item(item)
        if save:
            self.save()
        return item

    # Alias matching JUCE C++ naming convention
    set_user_override = retag

    # -- Hybrid Importer & Arbitrary-Depth Scanner --------------------------

    def _scan_root_items(self, root_path: Path, pack_name: str) -> List[CatalogItem]:
        """Recursively discover all instruments under ``root_path`` at arbitrary depth."""
        discovered: List[CatalogItem] = []

        if root_path.is_file():
            ext = root_path.suffix.lower()
            if ext in INDEXABLE_EXTENSIONS:
                item = self._build_file_item(root_path, root_path.parent, pack_name)
                if item is not None:
                    discovered.append(item)
            return discovered

        for dirpath_str, dirnames, filenames in os.walk(root_path, topdown=True):
            # Prune hidden / VCS / macOS metadata directories in-place
            dirnames[:] = sorted(d for d in dirnames if not _is_skipped_dir(d))
            filenames_sorted = sorted(filenames)
            cur_dir = Path(dirpath_str)

            note_audio_files: List[Path] = []
            other_audio_files: List[Path] = []

            for fname in filenames_sorted:
                if fname.startswith("."):
                    continue
                fpath = cur_dir / fname
                ext = fpath.suffix.lower()
                if ext in INSTRUMENT_EXTENSIONS:
                    item = self._build_file_item(fpath, root_path, pack_name)
                    if item is not None:
                        discovered.append(item)
                elif ext in AUDIO_EXTENSIONS:
                    if _is_note_named_audio(fname):
                        note_audio_files.append(fpath)
                    else:
                        other_audio_files.append(fpath)

            # Smart multisample folder collapse: >6 note-named WAV/FLAC/AIF -> 1 folder instrument
            if len(note_audio_files) > MULTISAMPLE_NOTE_THRESHOLD:
                folder_item = self._build_multisample_folder_item(
                    cur_dir, root_path, pack_name, len(note_audio_files)
                )
                discovered.append(folder_item)
            else:
                for af in note_audio_files:
                    item = self._build_file_item(af, root_path, pack_name)
                    if item is not None:
                        discovered.append(item)

            for af in other_audio_files:
                item = self._build_file_item(af, root_path, pack_name)
                if item is not None:
                    discovered.append(item)

        return discovered

    def _build_file_item(
        self,
        file_path: Path,
        root_path: Path,
        pack_name: str,
    ) -> Optional[CatalogItem]:
        ext = file_path.suffix.lower()
        xpm_type = ""
        if ext == ".xpm":
            source_type = "xpm"
            prefix = "xpm"
            xpm_type = extract_xpm_program_type(file_path)
        elif ext == ".sfz":
            source_type = "sfz"
            prefix = "sfz"
        elif ext == ".sf2":
            source_type = "sf2"
            prefix = "sf2"
        elif ext in AUDIO_EXTENSIONS:
            source_type = "audio"
            prefix = "audio"
        else:
            return None

        cls_res = classify_asset(file_path, root_path, xpm_program_type=xpm_type)
        item_id = _make_item_id(prefix, file_path)
        return CatalogItem(
            id=item_id,
            display_name=cls_res.display_name,
            family=cls_res.family,
            canonical_role=cls_res.canonical_role,
            pack_name=pack_name,
            source_type=source_type,
            path=_normalize_posix_path(file_path.resolve()),
            tags=list(cls_res.tags),
            favorite=False,
            pinned_role="",
            user_edited=False,
        )

    def _build_multisample_folder_item(
        self,
        folder_path: Path,
        root_path: Path,
        pack_name: str,
        sample_count: int,
    ) -> CatalogItem:
        cls_res = classify_asset(folder_path, root_path)
        tags = list(cls_res.tags)
        if "multisample" not in tags:
            tags.append("multisample")
        item_id = _make_item_id("folder", folder_path)
        return CatalogItem(
            id=item_id,
            display_name=cls_res.display_name,
            family=cls_res.family,
            canonical_role=cls_res.canonical_role,
            pack_name=pack_name,
            source_type="multisample_folder",
            path=_normalize_posix_path(folder_path.resolve()),
            tags=tags,
            favorite=False,
            pinned_role="",
            user_edited=False,
        )

    def _remove_items_under_root(self, root_path_str: str) -> None:
        root_key = _path_key(root_path_str)
        root_prefix = root_key + "/"
        kept: List[CatalogItem] = []
        for item in self._items:
            if item.source_type in {"apollo_analog", "apollo_studio", "vst3"} or not item.path:
                kept.append(item)
                continue
            item_key = _path_key(item.path)
            if item_key == root_key or item_key.startswith(root_prefix):
                continue
            kept.append(item)
        self._items = kept
        self._items_by_id = {it.id: it for it in self._items}

    def _upsert_source(self, source: CatalogSource) -> None:
        src_key = _path_key(source.root_path)
        for idx, existing in enumerate(self._sources):
            if _path_key(existing.root_path) == src_key:
                self._sources[idx] = source
                return
        self._sources.append(source)

    def import_source(
        self,
        path: Path | str,
        copy_into_library: bool = False,
        library_root: Optional[Path | str] = None,
        save: bool = True,
    ) -> Dict[str, Any]:
        """Import a pack folder (or file) via Zero-Copy or Copy-Into-Library mode.

        Returns a summary dictionary with ``source``, ``imported_count``,
        ``total_items``, and ``elapsed_ms``.
        """
        t0 = time.perf_counter()
        src_path = Path(path).expanduser().resolve()
        if not src_path.exists():
            raise FileNotFoundError(f"Source path does not exist: {src_path}")

        pack_name = src_path.stem if src_path.is_file() else (src_path.name or "Imported Pack")

        if copy_into_library:
            lib_root = (
                Path(library_root).expanduser().resolve()
                if library_root is not None
                else self.library_root.resolve()
            )
            dest = lib_root / pack_name
            effective_root = _copy_pack_into_library(src_path, dest)
        else:
            effective_root = src_path

        dir_mtime_ns, file_count = _compute_dir_fingerprint(effective_root)
        norm_root = _normalize_posix_path(effective_root.resolve())

        source_obj = CatalogSource(
            root_path=norm_root,
            pack_name=pack_name,
            copied_to_library=bool(copy_into_library),
            dir_mtime_ns=dir_mtime_ns,
            file_count=file_count,
        )

        # Replace any stale entries from this root, then index fresh items
        self._remove_items_under_root(norm_root)
        discovered = self._scan_root_items(effective_root, pack_name)
        for item in discovered:
            self._apply_override_to_item(item)
            self._add_or_replace_item(item)

        self._upsert_source(source_obj)
        self._ensure_builtin_presets()
        self._apply_all_overrides()

        if save:
            self.save()

        elapsed_ms = (time.perf_counter() - t0) * 1000.0
        return {
            "source": source_obj.to_dict(),
            "imported_count": len(discovered),
            "total_items": len(self._items),
            "elapsed_ms": round(elapsed_ms, 3),
        }

    def refresh_if_changed(self, save: bool = True) -> Dict[str, Any]:
        """Incrementally re-index ONLY source roots whose directory fingerprint changed.

        Unchanged roots are skipped completely without parsing files or
        rewriting JSON.
        """
        t0 = time.perf_counter()
        checked = 0
        refreshed = 0
        skipped = 0
        removed = 0
        dirty = False

        surviving_sources: List[CatalogSource] = []

        for src in list(self._sources):
            checked += 1
            root_p = Path(src.root_path)
            if not root_p.exists():
                self._remove_items_under_root(src.root_path)
                removed += 1
                dirty = True
                continue

            cur_mtime_ns, cur_file_count = _compute_dir_fingerprint(root_p)
            if cur_mtime_ns == src.dir_mtime_ns and cur_file_count == src.file_count:
                skipped += 1
                surviving_sources.append(src)
                continue

            # Root changed -> re-index ONLY this root
            self._remove_items_under_root(src.root_path)
            discovered = self._scan_root_items(root_p, src.pack_name)
            for item in discovered:
                self._apply_override_to_item(item)
                self._add_or_replace_item(item)

            src.dir_mtime_ns = cur_mtime_ns
            src.file_count = cur_file_count
            surviving_sources.append(src)
            refreshed += 1
            dirty = True

        self._sources = surviving_sources
        self._ensure_builtin_presets()
        self._apply_all_overrides()

        if dirty and save:
            self.save()

        elapsed_ms = (time.perf_counter() - t0) * 1000.0
        return {
            "checked_sources": checked,
            "refreshed_sources": refreshed,
            "skipped_sources": skipped,
            "removed_sources": removed,
            "total_items": len(self._items),
            "elapsed_ms": round(elapsed_ms, 3),
        }

    # -- Opt-In Enrichment Hook for Unknown Items ---------------------------

    def enrich_unknown_items(
        self,
        tagger_fn: Callable[[CatalogItem], Optional[Dict[str, Any]]],
        save: bool = True,
    ) -> int:
        """Strictly opt-in enrichment hook invoked ONLY on items with ``family == "Unknown"``.

        Never touches already-classified items or user-edited items.
        """
        enriched = 0
        for item in self._items:
            if item.family != "Unknown" or item.user_edited:
                continue
            suggestion = tagger_fn(item)
            if not isinstance(suggestion, dict):
                continue

            changed = False
            if "family" in suggestion and suggestion["family"]:
                new_fam = normalize_family(str(suggestion["family"]))
                if new_fam != item.family:
                    item.family = new_fam
                    changed = True
            if "canonical_role" in suggestion and suggestion["canonical_role"]:
                new_role = str(suggestion["canonical_role"])
                if new_role != item.canonical_role:
                    item.canonical_role = new_role
                    changed = True
            if "display_name" in suggestion and suggestion["display_name"]:
                new_name = str(suggestion["display_name"])
                if new_name != item.display_name:
                    item.display_name = new_name
                    changed = True
            if isinstance(suggestion.get("tags"), list):
                merged = list(item.tags)
                for tag in suggestion["tags"]:
                    s_tag = str(tag)
                    if s_tag and s_tag not in merged:
                        merged.append(s_tag)
                if merged != item.tags:
                    item.tags = merged
                    changed = True
            if changed:
                enriched += 1

        if enriched > 0 and save:
            self.save()
        return enriched

    # -- Search & Filtering -------------------------------------------------

    def search(
        self,
        query: str = "",
        family: str = "",
        role: str = "",
        source_type: str = "",
        favorites_only: bool = False,
        limit: int = 100,
    ) -> List[CatalogItem]:
        """Fast deterministic search across catalog items."""
        q_tokens = [tok.lower() for tok in re.split(r"\s+", (query or "").strip()) if tok]
        fam_filter = (family or "").strip()
        fam_low = fam_filter.lower()
        role_norm = _normalize_role_token(role)
        src_filter = (source_type or "").strip().lower()

        scored: List[Tuple[float, str, CatalogItem]] = []
        for item in self._items:
            if favorites_only and not item.favorite:
                continue
            if fam_low and fam_low != "all":
                if fam_low == "analog":
                    if item.source_type != "apollo_analog":
                        continue
                elif fam_low == "studio":
                    if item.source_type != "apollo_studio":
                        continue
                elif fam_low == "vst3":
                    if item.source_type != "vst3":
                        continue
                elif item.family.lower() != fam_low:
                    continue
            if src_filter and item.source_type.lower() != src_filter:
                continue
            if role_norm:
                item_role_norm = _normalize_role_token(item.canonical_role)
                item_pin_norm = _normalize_role_token(item.pinned_role)
                if role_norm not in item_role_norm and role_norm != item_pin_norm:
                    continue

            haystack = " ".join(
                [
                    item.id,
                    item.display_name,
                    item.family,
                    item.canonical_role,
                    item.pack_name,
                    item.source_type,
                    item.pinned_role,
                    " ".join(item.tags),
                ]
            ).lower()

            if q_tokens and not all(tok in haystack for tok in q_tokens):
                continue

            score = 0.0
            if item.pinned_role:
                score += 2.0
            if item.favorite:
                score += 1.5
            if q_tokens:
                name_low = item.display_name.lower()
                if all(tok in name_low for tok in q_tokens):
                    score += 3.0
                if " ".join(q_tokens) == name_low:
                    score += 2.0
            scored.append((-score, item.display_name.lower(), item))

        scored.sort(key=lambda t: (t[0], t[1]))
        lim = max(1, int(limit)) if limit else len(scored)
        return [t[2] for t in scored[:lim]]

    # -- Playability & Role-Aware Default Routing ---------------------------

    @staticmethod
    def is_item_playable(item: CatalogItem) -> bool:
        """Return ``True`` if ``item`` can be loaded and played with non-empty audio."""
        return is_item_playable(item)

    def resolve_default_for_role(
        self,
        role: str,
        genre: str = "",
        track_name: str = "",
        require_playable: bool = False,
    ) -> Optional[CatalogItem]:
        """Resolve the default instrument for a track role using studio priority rules.

        Priority 1: User-pinned item (``pinned_role`` matches role/track/family).
        Priority 2:
          - Synth Lead / Synth Bass / Pad / Synth Brass -> curated ``Apollo Analog`` preset.
          - Drums / Keys (and other acoustic/kit roles) -> indexed Expansion/SFZ if present.
        Priority 3: ``None`` (caller falls back to GM SF2).

        When ``require_playable=True``, any candidate failing ``is_item_playable(item)``
        is skipped. Unpinned expansions whose ``canonical_role`` conflicts with a
        specific requested sub-role (e.g. ``organ`` vs ``rhodes``) are never auto-picked.
        """
        role_norm = _normalize_role_token(role)
        track_norm = _normalize_role_token(track_name)
        target_family = _infer_family_for_role(role, track_name)
        target_sub_role = _infer_specific_sub_role(role, track_name)
        genre_tokens = _normalize_genre_tokens(genre)
        track_tokens = set(_tokenize_segment(track_name)) | set(_tokenize_segment(role))

        # --- Priority 1: User-pinned item ---
        pinned_candidates: List[Tuple[float, CatalogItem]] = []
        for item in self._items:
            pin_norm = _normalize_role_token(item.pinned_role)
            if not pin_norm:
                continue
            if require_playable and not is_item_playable(item):
                continue
            pin_family = _infer_family_for_role(item.pinned_role)
            match_score = 0.0
            if role_norm and pin_norm == role_norm:
                match_score = 100.0
            elif track_norm and pin_norm == track_norm:
                match_score = 95.0
            elif target_family != "Unknown" and (
                pin_family == target_family or pin_norm == target_family.lower()
            ):
                match_score = 80.0
            if match_score > 0.0:
                if item.favorite:
                    match_score += 2.0
                pinned_candidates.append((match_score, item))

        if pinned_candidates:
            pinned_candidates.sort(key=lambda pair: (-pair[0], pair[1].display_name.lower()))
            return pinned_candidates[0][1]

        # --- Priority 2A: Analog-preferred Synth Lead / Synth Bass / Pad / Synth Brass ---
        is_analog_preferred = (
            role_norm in _ANALOG_PREFERRED_ROLES
            or track_norm in _ANALOG_PREFERRED_ROLES
            or target_family in {"Lead", "Pad"}
            or (
                target_family == "Bass"
                and (
                    "moog" in track_tokens
                    or "synth" in track_tokens
                    or "sub" in track_tokens
                    or "g_funk" in genre_tokens
                    or "west_coast" in genre_tokens
                )
            )
            or (
                target_family == "Brass"
                and (
                    "stab" in track_tokens
                    or "stabs" in track_tokens
                    or "synth" in track_tokens
                    or "g_funk" in genre_tokens
                    or "funk" in genre_tokens
                )
            )
        )

        if is_analog_preferred:
            analog_candidates: List[Tuple[float, CatalogItem]] = []
            for item in self._items:
                if item.source_type != "apollo_analog":
                    continue
                if require_playable and not is_item_playable(item):
                    continue
                if target_family != "Unknown" and item.family != target_family:
                    continue
                score = 10.0
                item_role_norm = _normalize_role_token(item.canonical_role)
                item_tags = set(t.lower() for t in item.tags)

                if role_norm and item_role_norm == role_norm:
                    score += 30.0
                if track_norm and item_role_norm == track_norm:
                    score += 25.0
                # Specific track/role token hits (e.g. "talkbox", "whine", "saw", "moog")
                name_tokens = set(_tokenize_segment(item.display_name)) | item_tags | {item_role_norm}
                for tok in track_tokens:
                    if tok in name_tokens and tok not in {"lead", "bass", "pad", "brass", "synth"}:
                        score += 12.0
                # Genre tag overlap
                genre_overlap = len(genre_tokens & item_tags)
                score += genre_overlap * 8.0
                if item.favorite:
                    score += 2.0
                analog_candidates.append((score, item))

            if analog_candidates:
                analog_candidates.sort(key=lambda pair: (-pair[0], pair[1].id))
                return analog_candidates[0][1]

        # --- Priority 2B: Indexed Expansion / SFZ for Drums / Keys (and other roles) ---
        source_priority = {
            "xpm": 10.0,
            "sfz": 9.5,
            "multisample_folder": 8.0,
            "sf2": 7.0,
            "vst3": 6.0,
            "audio": 5.0,
        }
        expansion_candidates: List[Tuple[float, CatalogItem]] = []
        for item in self._items:
            if item.source_type == "apollo_analog":
                continue
            if require_playable and not is_item_playable(item):
                continue
            if _has_sub_role_conflict(
                target_sub_role,
                item.canonical_role,
                item.display_name,
                user_edited=item.user_edited,
            ):
                continue
            item_role_norm = _normalize_role_token(item.canonical_role)
            item_sub_role = _infer_specific_sub_role(item.canonical_role)
            family_matches = target_family != "Unknown" and item.family == target_family
            role_matches = bool(
                (role_norm and item_role_norm == role_norm)
                or (target_sub_role and item_sub_role == target_sub_role)
            )
            if not family_matches and not role_matches:
                continue

            score = source_priority.get(item.source_type, 4.0)
            if role_matches:
                score += 20.0
            if family_matches:
                score += 10.0

            item_tags = set(t.lower() for t in item.tags)
            genre_overlap = len(genre_tokens & item_tags)
            score += genre_overlap * 6.0

            name_tokens = set(_tokenize_segment(item.display_name)) | item_tags
            for tok in track_tokens:
                if tok in name_tokens:
                    score += 4.0
            if item.favorite:
                score += 3.0
            expansion_candidates.append((score, item))

        if expansion_candidates:
            expansion_candidates.sort(key=lambda pair: (-pair[0], pair[1].display_name.lower()))
            return expansion_candidates[0][1]

        # --- Priority 3: GM SF2 fallback ---
        return None

    # -- Compact AI Summary -------------------------------------------------

    def get_ai_catalog_summary(
        self,
        genre: str = "",
        max_per_family: int = 6,
    ) -> Dict[str, Any]:
        """Return a concise family-grouped summary for AI Planner / ACP."""
        genre_norm = _normalize_role_token(genre)
        genre_tokens = _normalize_genre_tokens(genre)
        limit = max(1, int(max_per_family))

        grouped: Dict[str, List[CatalogItem]] = {}
        for item in self._items:
            grouped.setdefault(item.family, []).append(item)

        families_out: Dict[str, List[Dict[str, Any]]] = {}
        family_counts: Dict[str, int] = {}
        text_parts: List[str] = []
        source_rank_bonus: Dict[str, float] = {
            "apollo_analog": 4.5,
            "apollo_studio": 4.4,
            "vst3": 4.0,
            "xpm": 3.0,
            "sfz": 2.8,
            "multisample_folder": 2.2,
            "sf2": 1.5,
            "audio": 0.0,
        }
        vst3_count = sum(1 for item in self._items if item.source_type == "vst3")

        for fam in CANONICAL_FAMILIES:
            fam_items = grouped.get(fam, [])
            if not fam_items:
                continue
            family_counts[fam] = len(fam_items)

            def _rank(it: CatalogItem) -> Tuple[float, str]:
                sc = source_rank_bonus.get(it.source_type, 0.0)
                if it.pinned_role:
                    sc += 12.0
                if it.favorite:
                    sc += 6.0
                if genre_tokens:
                    it_tags = {t.lower() for t in it.tags}
                    if genre_norm and genre_norm in it_tags:
                        sc += 8.0
                    sc += 2.0 * len(genre_tokens & it_tags)
                return (-sc, it.display_name.lower())

            ranked = sorted(fam_items, key=_rank)[:limit]
            ranked_entries: List[Dict[str, Any]] = []
            for it in ranked:
                entry: Dict[str, Any] = {
                    "id": it.id,
                    "display_name": it.display_name,
                    "canonical_role": it.canonical_role,
                    "source_type": it.source_type,
                    "pack_name": it.pack_name,
                    "favorite": it.favorite,
                    "pinned_role": it.pinned_role,
                }
                if it.source_type in {"apollo_analog", "apollo_studio"}:
                    entry["engine"] = _get_synth_engine_for_item(it)
                    entry["macro_keys"] = list(APOLLO_SYNTH_MACRO_KEYS)
                ranked_entries.append(entry)
            families_out[fam] = ranked_entries
            names_preview = ", ".join(
                f"{it.display_name} [{it.source_type}]" for it in ranked
            )
            text_parts.append(f"{fam} ({len(fam_items)}): {names_preview}")

        return {
            "schema_version": self.schema_version,
            "catalog_format": self.catalog_format,
            "total_items": len(self._items),
            "source_count": len(self._sources),
            "vst3_count": vst3_count,
            "genre_filter": genre,
            "families": families_out,
            "family_counts": family_counts,
            "summary_text": " | ".join(text_parts),
        }

    def summary(
        self,
        genre: str = "",
        max_per_family: int = 6,
    ) -> Dict[str, Any]:
        """Alias for ``get_ai_catalog_summary`` including ``vst3_count``."""
        return self.get_ai_catalog_summary(genre=genre, max_per_family=max_per_family)


# ---------------------------------------------------------------------------
# Convenience Singleton Accessor
# ---------------------------------------------------------------------------

_DEFAULT_CATALOG: Optional[InstrumentCatalog] = None


def get_instrument_catalog(reload: bool = False) -> InstrumentCatalog:
    """Return the process-wide default ``InstrumentCatalog`` instance."""
    global _DEFAULT_CATALOG
    if _DEFAULT_CATALOG is None:
        _DEFAULT_CATALOG = InstrumentCatalog(auto_load=True)
    elif reload:
        _DEFAULT_CATALOG.load()
    return _DEFAULT_CATALOG
