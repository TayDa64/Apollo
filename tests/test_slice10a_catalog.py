"""
Slice 10A — Unified Instant Instrument Catalog (`catalog.v1`) Tests.

Covers:
1. Stdlib-only zero heavy dependency guarantee for `instrument_catalog.py`.
2. Exact shared `catalog.v1` JSON schema & 8 built-in Apollo Analog presets.
3. Arbitrary-depth (6-level) nested discovery + sibling folders + ignored dirs
   + >6 note-named multisample folder collapse + one-shot preservation.
4. Hybrid Zero-Copy and `copy_into_library=True` import modes.
5. Fast `<5ms` unchanged-root reload, incremental re-index on file addition,
   and persistent `user_overrides` survival across rescans.
6. Cryptic vendor filename classification, XPM `<Program type>` parsing,
   `<50ms` classification speed, and opt-in `enrich_unknown_items` touching
   ONLY `Unknown` items.
7. Role-aware default routing priorities (User Pin > Apollo Analog for
   Lead/Bass/Pad/Brass > Expansion/SFZ for Drums/Keys > GM SF2 fallback).
8. Compact AI catalog summary (`get_ai_catalog_summary`).
9. All 5 JSON-RPC `catalog/*` endpoints cleanly dispatched.
"""

from __future__ import annotations

import ast
import json
from pathlib import Path
import shutil
import time
from typing import Any, Dict, List

import pytest

from multimodal_gen.instrument_catalog import (
    CATALOG_FORMAT,
    CATALOG_SCHEMA_VERSION,
    CatalogItem,
    InstrumentCatalog,
    classify_asset,
    get_apollo_analog_presets,
)
from multimodal_gen.server.jsonrpc_server import (
    JSONRPC_INVALID_PARAMS,
    MusicGenJSONRPCServer,
)


# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------

def _write_xpm(path: Path, program_type: str = "KeygroupProgram") -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        "<MPCVObject>\n"
        f'  <Program type="{program_type}">\n'
        f"    <ProgramName>{path.stem}</ProgramName>\n"
        "  </Program>\n"
        "</MPCVObject>\n",
        encoding="utf-8",
    )


def _write_dummy_file(path: Path, content: bytes = b"RIFF0000WAVE") -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(content)


def _create_nested_pack(base_dir: Path, pack_name: str = "Funk O Rama") -> Path:
    pack = base_dir / pack_name
    pack.mkdir(parents=True, exist_ok=True)

    # Sibling folders at top level (all must be discovered, never first-folder-only)
    _write_xpm(pack / "Drums" / "RnB-Kit-01.xpm", program_type="DrumProgram")
    _write_dummy_file(pack / "Drums" / "Kick_01.wav")
    _write_dummy_file(pack / "Drums" / "Snare_01.wav")
    _write_dummy_file(pack / "Drums" / "Hat_01.wav")

    _write_dummy_file(pack / "Keys" / "B_Rhds73.sfz", b"<region> sample=a.wav\n")
    _write_xpm(pack / "Leads" / "Inst-04_GF_Ld02.xpm", program_type="KeygroupProgram")
    _write_dummy_file(pack / "Bass" / "03_WC_Sub.wav")
    _write_dummy_file(pack / "Pads" / "Warm_Str_Pad.sfz", b"<region> sample=p.wav\n")

    # 6-level deeply nested folder (must NOT stop at depth 3!)
    deep_xpm = (
        pack
        / "Expansions"
        / "WestCoast"
        / "Vol1"
        / "Synths"
        / "Leads"
        / "Vintage"
        / "Deep_GFunk_Whine.xpm"
    )
    _write_xpm(deep_xpm, program_type="KeygroupProgram")

    # Multisample folder with 8 note-named WAVs (>6 -> collapse to 1 entry)
    ms_dir = pack / "Keys" / "Vintage_Rhodes_Multi"
    for note in ("C2", "D2", "E2", "F#2", "A2", "C3", "E3", "G3"):
        _write_dummy_file(ms_dir / f"Rhodes_{note}.wav")

    # Ignored directories (.git, __MACOSX, hidden .cache)
    _write_xpm(pack / ".git" / "Ignored_Git_Lead.xpm", program_type="KeygroupProgram")
    _write_xpm(pack / "__MACOSX" / "Ignored_Mac_Kit.xpm", program_type="DrumProgram")
    _write_dummy_file(pack / ".hidden_dir" / "Ignored_Hidden.wav")

    return pack


# ---------------------------------------------------------------------------
# 1. Zero Heavy Dependencies Check
# ---------------------------------------------------------------------------

def test_stdlib_only_no_heavy_imports() -> None:
    module_path = Path(__file__).resolve().parents[1] / "multimodal_gen" / "instrument_catalog.py"
    tree = ast.parse(module_path.read_text(encoding="utf-8"))
    forbidden = {"librosa", "scipy", "numpy", "torch", "pydantic", "mido", "soundfile", "pygame"}

    imported: set[str] = set()
    for node in ast.walk(tree):
        if isinstance(node, ast.Import):
            for alias in node.names:
                imported.add(alias.name.split(".")[0])
        elif isinstance(node, ast.ImportFrom) and node.module:
            imported.add(node.module.split(".")[0])

    assert imported.isdisjoint(forbidden), f"Forbidden heavy imports found: {imported & forbidden}"


# ---------------------------------------------------------------------------
# 2. Exact catalog.v1 Schema & 8 Built-In Apollo Analog Presets
# ---------------------------------------------------------------------------

def test_builtin_analog_presets_and_exact_schema(tmp_path: Path) -> None:
    catalog_file = tmp_path / ".apollo" / "instrument_catalog.json"
    cat = InstrumentCatalog(catalog_path=catalog_file, library_root=tmp_path / "library")
    cat.save()

    raw = json.loads(catalog_file.read_text(encoding="utf-8"))
    assert set(raw.keys()) == {
        "schema_version",
        "catalog_format",
        "updated_at",
        "sources",
        "items",
        "user_overrides",
    }
    assert raw["schema_version"] == CATALOG_SCHEMA_VERSION == 1
    assert raw["catalog_format"] == CATALOG_FORMAT == "apollo_catalog_v1"
    assert isinstance(raw["updated_at"], float)
    assert isinstance(raw["sources"], list)
    assert isinstance(raw["items"], list)
    assert isinstance(raw["user_overrides"], dict)

    expected_ids = {
        "analog:gfunk_whine_lead",
        "analog:moog_sub_bass",
        "analog:warm_analog_pad",
        "analog:poly_synth_brass",
        "analog:talkbox_lead",
        "analog:classic_saw_lead",
        "analog:funk_clav_synth",
        "analog:lofi_warm_keys",
    }
    actual_ids = {it["id"] for it in raw["items"]}
    assert expected_ids == actual_ids
    assert len(get_apollo_analog_presets()) == 8

    item_keys = {
        "id",
        "display_name",
        "family",
        "canonical_role",
        "pack_name",
        "source_type",
        "path",
        "tags",
        "favorite",
        "pinned_role",
        "user_edited",
    }
    for it in raw["items"]:
        assert set(it.keys()) == item_keys
        assert it["pack_name"] == "Apollo Analog"
        assert it["source_type"] == "apollo_analog"
        assert it["path"] == ""
        assert it["favorite"] is False
        assert it["pinned_role"] == ""
        assert it["user_edited"] is False


# ---------------------------------------------------------------------------
# 3. 6-Level Nested Discovery + Sibling Folders + Multisample Collapse
# ---------------------------------------------------------------------------

def test_deep_nested_and_sibling_folder_discovery(tmp_path: Path) -> None:
    pack = _create_nested_pack(tmp_path / "packs")
    cat = InstrumentCatalog(
        catalog_path=tmp_path / "catalog.json",
        library_root=tmp_path / "library",
    )

    res = cat.import_source(pack, copy_into_library=False)
    assert res["source"]["copied_to_library"] is False
    assert res["source"]["pack_name"] == "Funk O Rama"

    names = {it.display_name for it in cat.items}
    paths = {it.path for it in cat.items if it.path}

    # 6-level deeply nested file MUST be discovered
    assert any(p.endswith("/Expansions/WestCoast/Vol1/Synths/Leads/Vintage/Deep_GFunk_Whine.xpm") for p in paths)

    # All sibling folders (Drums/, Keys/, Leads/, Bass/, Pads/) MUST be discovered
    assert any(p.endswith("/Drums/RnB-Kit-01.xpm") for p in paths)
    assert any(p.endswith("/Drums/Kick_01.wav") for p in paths)
    assert any(p.endswith("/Keys/B_Rhds73.sfz") for p in paths)
    assert any(p.endswith("/Leads/Inst-04_GF_Ld02.xpm") for p in paths)
    assert any(p.endswith("/Bass/03_WC_Sub.wav") for p in paths)
    assert any(p.endswith("/Pads/Warm_Str_Pad.sfz") for p in paths)

    # >6 note-named WAVs collapsed into 1 multisample_folder entry (NOT 8 individual slices)
    ms_items = [it for it in cat.items if it.source_type == "multisample_folder"]
    assert len(ms_items) == 1
    assert ms_items[0].family == "Keys"
    assert ms_items[0].canonical_role == "rhodes"
    assert "multisample" in ms_items[0].tags
    assert not any("Rhodes_C2.wav" in p for p in paths)

    # Ignored dirs MUST NOT appear
    assert not any(".git" in p or "__MACOSX" in p or ".hidden_dir" in p for p in paths)
    assert "Ignored Git Lead" not in names


# ---------------------------------------------------------------------------
# 4. Hybrid Importer: Zero-Copy AND copy_into_library=True
# ---------------------------------------------------------------------------

def test_hybrid_zero_copy_and_copy_into_library(tmp_path: Path) -> None:
    src_zero = _create_nested_pack(tmp_path / "external_packs", pack_name="ZeroCopyPack")
    src_copy = _create_nested_pack(tmp_path / "external_packs", pack_name="CopiedPack")
    lib_root = tmp_path / "apollo_library"

    cat = InstrumentCatalog(
        catalog_path=tmp_path / "catalog.json",
        library_root=lib_root,
    )

    # Zero-copy import
    res_zero = cat.import_source(src_zero, copy_into_library=False)
    assert res_zero["source"]["copied_to_library"] is False
    assert Path(res_zero["source"]["root_path"]).resolve() == src_zero.resolve()
    assert not (lib_root / "ZeroCopyPack").exists()

    # Copy-into-library import
    res_copy = cat.import_source(src_copy, copy_into_library=True, library_root=lib_root)
    assert res_copy["source"]["copied_to_library"] is True
    expected_lib_dir = (lib_root / "CopiedPack").resolve()
    assert expected_lib_dir.is_dir()
    assert Path(res_copy["source"]["root_path"]).resolve() == expected_lib_dir

    # Copied items live inside library and survive removal of the original external folder
    shutil.rmtree(src_copy)
    copied_items = [it for it in cat.items if it.pack_name == "CopiedPack"]
    assert len(copied_items) > 0
    for it in copied_items:
        assert Path(it.path).exists()


# ---------------------------------------------------------------------------
# 5. <5ms Unchanged Reload + Incremental Re-Index + User Override Survival
# ---------------------------------------------------------------------------

def test_fast_reload_incremental_refresh_and_override_survival(tmp_path: Path) -> None:
    pack = _create_nested_pack(tmp_path / "packs", pack_name="IncrementalPack")
    catalog_file = tmp_path / "catalog.json"

    cat = InstrumentCatalog(catalog_path=catalog_file, library_root=tmp_path / "library")
    cat.import_source(pack, copy_into_library=False)

    # Apply persistent user override to an imported item
    lead_item = next(it for it in cat.items if it.path.endswith("Inst-04_GF_Ld02.xpm"))
    cat.retag(
        lead_item.id,
        display_name="My Custom G-Funk Whine",
        family="Lead",
        canonical_role="whine_lead",
        tags=["custom_tag", "g_funk"],
        favorite=True,
        pinned_role="lead",
    )

    # Verify JSON load from disk is <5ms (warm OS page cache)
    cat2 = InstrumentCatalog(catalog_path=catalog_file, auto_load=False)
    cat2.load()  # warm
    t0 = time.perf_counter()
    cat2.load()
    load_ms = (time.perf_counter() - t0) * 1000.0
    assert load_ms < 5.0, f"Expected <5ms JSON catalog load, got {load_ms:.3f}ms"

    # Unchanged root -> skipped completely!
    refresh_unchanged = cat2.refresh_if_changed()
    assert refresh_unchanged["checked_sources"] == 1
    assert refresh_unchanged["skipped_sources"] == 1
    assert refresh_unchanged["refreshed_sources"] == 0

    # Add a brand-new file inside a nested subfolder -> triggers incremental re-index
    new_sfz = pack / "Keys" / "Brand_New_Wurlitzer.sfz"
    _write_dummy_file(new_sfz, b"<region> sample=wurli.wav\n")

    refresh_changed = cat2.refresh_if_changed()
    assert refresh_changed["refreshed_sources"] == 1
    assert refresh_changed["skipped_sources"] == 0
    assert any(it.path.endswith("Brand_New_Wurlitzer.sfz") for it in cat2.items)

    # User override MUST survive the rescan completely intact!
    reloaded_lead = cat2.get_item(lead_item.id)
    assert reloaded_lead is not None
    assert reloaded_lead.user_edited is True
    assert reloaded_lead.display_name == "My Custom G-Funk Whine"
    assert reloaded_lead.family == "Lead"
    assert reloaded_lead.canonical_role == "whine_lead"
    assert reloaded_lead.tags == ["custom_tag", "g_funk"]
    assert reloaded_lead.favorite is True
    assert reloaded_lead.pinned_role == "lead"

    # Also verify exact user_overrides JSON shape on disk
    raw = json.loads(catalog_file.read_text(encoding="utf-8"))
    ov = raw["user_overrides"][lead_item.id]
    assert set(ov.keys()) == {
        "display_name",
        "family",
        "canonical_role",
        "tags",
        "favorite",
        "pinned_role",
    }
    assert ov["favorite"] is True
    assert ov["pinned_role"] == "lead"


# ---------------------------------------------------------------------------
# 6. Cryptic Vendor Filename Classification & Opt-In Unknown Enrichment
# ---------------------------------------------------------------------------

def test_cryptic_vendor_classification_and_speed(tmp_path: Path) -> None:
    root = tmp_path / "VendorPack"

    c1 = classify_asset(root / "Inst-04_GF_Ld02.xpm", root, xpm_program_type="KeygroupProgram")
    assert c1.family == "Lead"
    assert c1.canonical_role in {"whine_lead", "synth_lead"}
    assert not c1.display_name.startswith("Inst")
    assert "g_funk" in c1.tags

    c2 = classify_asset(root / "03_WC_Sub.wav", root)
    assert c2.family == "Bass"
    assert c2.canonical_role == "sub_bass"
    assert not c2.display_name.startswith("03")
    assert "west_coast" in c2.tags

    c3 = classify_asset(root / "B_Rhds73.sfz", root)
    assert c3.family == "Keys"
    assert c3.canonical_role == "rhodes"

    c4 = classify_asset(root / "RnB-Kit-01.xpm", root, xpm_program_type="DrumProgram")
    assert c4.family == "Drums"
    assert c4.canonical_role == "drum_kit"

    c5 = classify_asset(root / "Warm_Str_Pad.sfz", root)
    assert c5.family in {"Pad", "Strings"}

    c_unk = classify_asset(root / "Misc" / "QQQ_9999.wav", root)
    assert c_unk.family == "Unknown"
    assert c_unk.canonical_role == "unknown"

    # Performance budget: 200 classifications must finish well under 50ms
    t0 = time.perf_counter()
    for i in range(200):
        classify_asset(root / "Synths" / f"Inst-{i:02d}_GF_Ld{i:02d}.xpm", root, "KeygroupProgram")
    elapsed_ms = (time.perf_counter() - t0) * 1000.0
    assert elapsed_ms < 50.0, f"200 classifications took {elapsed_ms:.2f}ms (budget <50ms)"


def test_enrich_unknown_items_only_touches_unknown(tmp_path: Path) -> None:
    pack = tmp_path / "MixedPack"
    _write_dummy_file(pack / "Leads" / "Inst-04_GF_Ld02.wav")
    _write_dummy_file(pack / "Misc" / "ZZZ_9000.wav")
    _write_dummy_file(pack / "Misc" / "QX_42.wav")

    cat = InstrumentCatalog(catalog_path=tmp_path / "catalog.json")
    cat.import_source(pack)

    called_ids: List[str] = []

    def _tagger(item: CatalogItem) -> Dict[str, Any]:
        called_ids.append(item.id)
        return {
            "family": "FX",
            "canonical_role": "fx",
            "tags": ["enriched_by_hook"],
        }

    enriched_count = cat.enrich_unknown_items(_tagger)
    assert enriched_count == 2
    assert len(called_ids) == 2

    # Ensure NONE of the known items (including the 8 Apollo Analog presets and the GF Lead) were sent to tagger_fn
    for item_id in called_ids:
        assert not item_id.startswith("analog:")
        item = cat.get_item(item_id)
        assert item is not None
        assert item.family == "FX"
        assert "enriched_by_hook" in item.tags


# ---------------------------------------------------------------------------
# 7. Role-Aware Default Routing Priorities
# ---------------------------------------------------------------------------

def test_role_aware_default_routing_priorities(tmp_path: Path) -> None:
    cat = InstrumentCatalog(catalog_path=tmp_path / "catalog.json")

    # Fresh catalog (no expansions):
    # Priority 2A: Lead / Synth Bass / Pad / Synth Brass -> Apollo Analog presets
    lead_gf = cat.resolve_default_for_role("whine_lead", genre="g_funk")
    assert lead_gf is not None and lead_gf.id == "analog:gfunk_whine_lead"

    talkbox = cat.resolve_default_for_role("talkbox_lead", genre="g_funk")
    assert talkbox is not None and talkbox.id == "analog:talkbox_lead"

    moog = cat.resolve_default_for_role("moog_bass", genre="g_funk")
    assert moog is not None and moog.id == "analog:moog_sub_bass"

    pad = cat.resolve_default_for_role("warm_pad", genre="rnb")
    assert pad is not None and pad.id == "analog:warm_analog_pad"

    brass = cat.resolve_default_for_role("brass_stabs", genre="funk")
    assert brass is not None and brass.id == "analog:poly_synth_brass"

    # Priority 3: Drums / Strings / Guitar with no indexed expansion -> None (GM SF2 fallback)
    assert cat.resolve_default_for_role("drums", genre="g_funk") is None
    assert cat.resolve_default_for_role("strings", genre="rnb") is None
    assert cat.resolve_default_for_role("guitar", genre="funk") is None

    # Import an expansion with Drums + Keys + Lead
    pack = _create_nested_pack(tmp_path / "packs")
    cat.import_source(pack)

    # Priority 2B: Drums & Keys now prefer indexed Expansion/SFZ!
    drums_resolved = cat.resolve_default_for_role("drums", genre="rnb")
    assert drums_resolved is not None
    assert drums_resolved.source_type == "xpm"
    assert drums_resolved.family == "Drums"

    keys_resolved = cat.resolve_default_for_role("rhodes", genre="rnb")
    assert keys_resolved is not None
    assert keys_resolved.source_type != "apollo_analog"
    assert keys_resolved.family == "Keys"

    # Lead STILL prefers Apollo Analog over expansion when not pinned
    lead_still_analog = cat.resolve_default_for_role("whine_lead", genre="g_funk")
    assert lead_still_analog is not None
    assert lead_still_analog.source_type == "apollo_analog"

    # Priority 1: User-pinned item ALWAYS wins (even over Apollo Analog for Lead!)
    exp_lead = next(
        it for it in cat.items if it.source_type == "xpm" and it.family == "Lead"
    )
    cat.retag(exp_lead.id, pinned_role="whine_lead")
    pinned_winner = cat.resolve_default_for_role("whine_lead", genre="g_funk")
    assert pinned_winner is not None
    assert pinned_winner.id == exp_lead.id


# ---------------------------------------------------------------------------
# 8. Compact AI Catalog Summary
# ---------------------------------------------------------------------------

def test_ai_catalog_summary(tmp_path: Path) -> None:
    pack = _create_nested_pack(tmp_path / "packs")
    cat = InstrumentCatalog(catalog_path=tmp_path / "catalog.json")
    cat.import_source(pack)

    summary = cat.get_ai_catalog_summary(genre="g_funk", max_per_family=2)
    assert summary["schema_version"] == 1
    assert summary["catalog_format"] == "apollo_catalog_v1"
    assert summary["total_items"] == len(cat.items)
    assert summary["source_count"] == 1
    assert "Lead" in summary["families"]
    assert len(summary["families"]["Lead"]) <= 2
    assert "G-Funk Whine Lead" in summary["summary_text"]


# ---------------------------------------------------------------------------
# 9. JSON-RPC `catalog/*` Handlers
# ---------------------------------------------------------------------------

def test_jsonrpc_catalog_endpoints(tmp_path: Path) -> None:
    pack = _create_nested_pack(tmp_path / "packs")
    lib_root = tmp_path / "lib"
    cat = InstrumentCatalog(
        catalog_path=tmp_path / "rpc_catalog.json",
        library_root=lib_root,
    )
    server = MusicGenJSONRPCServer(port=0, instrument_catalog=cat)

    # 1. catalog/summary (baseline 8 built-ins)
    resp_sum = server.dispatch("catalog/summary", {"genre": "g_funk", "max_per_family": 4}, req_id=1)
    assert "result" in resp_sum
    assert resp_sum["result"]["ok"] is True
    assert resp_sum["result"]["total_items"] == 8

    # 2. catalog/import (validation error on missing path)
    resp_bad = server.dispatch("catalog/import", {}, req_id=2)
    assert "error" in resp_bad
    assert resp_bad["error"]["code"] == JSONRPC_INVALID_PARAMS

    # 2b. catalog/import (valid zero-copy import)
    resp_imp = server.dispatch(
        "catalog/import",
        {"path": str(pack), "copy_into_library": False},
        req_id=3,
    )
    assert "result" in resp_imp
    assert resp_imp["result"]["ok"] is True
    assert resp_imp["result"]["imported_count"] > 0
    assert resp_imp["result"]["source"]["copied_to_library"] is False

    # 3. catalog/search
    resp_search = server.dispatch(
        "catalog/search",
        {"query": "whine", "family": "Lead", "source_type": "apollo_analog"},
        req_id=4,
    )
    assert "result" in resp_search
    assert resp_search["result"]["ok"] is True
    assert resp_search["result"]["count"] >= 1
    assert resp_search["result"]["items"][0]["id"] == "analog:gfunk_whine_lead"

    # 4. catalog/retag
    target_id = next(
        it.id for it in cat.items if it.path.endswith("03_WC_Sub.wav")
    )
    resp_retag = server.dispatch(
        "catalog/retag",
        {
            "instrument_id": target_id,
            "display_name": "West Coast Mega Sub",
            "family": "Bass",
            "canonical_role": "moog_bass",
            "tags": ["west_coast", "sub", "favorite_bass"],
            "favorite": True,
            "pinned_role": "moog_bass",
        },
        req_id=5,
    )
    assert "result" in resp_retag
    assert resp_retag["result"]["ok"] is True
    assert resp_retag["result"]["item"]["user_edited"] is True
    assert resp_retag["result"]["item"]["display_name"] == "West Coast Mega Sub"
    assert resp_retag["result"]["override"]["pinned_role"] == "moog_bass"

    # 5. catalog/resolve_role (hits user pin -> target_id; hits GM fallback -> None + "gm_sf2")
    resp_res_pin = server.dispatch(
        "catalog/resolve_role",
        {"role": "moog_bass", "genre": "g_funk", "track_name": "Bass"},
        req_id=6,
    )
    assert "result" in resp_res_pin
    assert resp_res_pin["result"]["ok"] is True
    assert resp_res_pin["result"]["resolved"]["id"] == target_id
    assert resp_res_pin["result"]["fallback"] is None

    resp_res_gm = server.dispatch(
        "catalog/resolve_role",
        {"role": "strings", "genre": "cinematic"},
        req_id=7,
    )
    assert "result" in resp_res_gm
    assert resp_res_gm["result"]["ok"] is True
    assert resp_res_gm["result"]["resolved"] is None
    assert resp_res_gm["result"]["fallback"] == "gm_sf2"
