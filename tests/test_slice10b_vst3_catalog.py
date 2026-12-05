"""
Slice 10B — First-Class VST3 Instrument Support in `catalog.v1` Tests.

Covers:
1. Stdlib-only zero heavy dependency guarantee for `instrument_catalog.py`.
2. `upsert_vst3_plugins` deterministic classification of Vital, OB-Xd, Spitfire LABS,
   Serum, Keyscape, and MT Power DrumKit + ID prefixing + fallback pack_name + tags.
3. JUCE-written `vst3:*` items surviving `load()` -> `import_source(new_expansion_dir)`
   -> `refresh_if_changed()` -> `save()` -> reload with ZERO loss.
4. Priority 1 routing for User-Pinned VST3 over Apollo Analog & Expansions, plus
   persistent `user_overrides` survival across VST3 re-scans and reinstalls.
5. `search(source_type="vst3")`, `search(family="VST3")`, `get_ai_catalog_summary()`,
   and `summary()` (`vst3_count`).
6. JSON-RPC `catalog/register_vst3`, `catalog/search(source_type="vst3")`,
   `catalog/summary`, and `catalog/resolve_role`.
"""

from __future__ import annotations

import ast
import json
from pathlib import Path
from typing import Any, Dict, List

from multimodal_gen.instrument_catalog import (
    CATALOG_FORMAT,
    CATALOG_SCHEMA_VERSION,
    InstrumentCatalog,
)
from multimodal_gen.server.jsonrpc_server import (
    JSONRPC_INVALID_PARAMS,
    MusicGenJSONRPCServer,
)


# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------

def _sample_vst3_scan() -> List[Dict[str, Any]]:
    return [
        {
            "id": "vst3:vital_synth",
            "display_name": "Vital",
            "manufacturer": "Matt Tytel",
            "category": "Instrument|Synth",
            "file_or_identifier": "C:\\Program Files\\Common Files\\VST3\\Vital.vst3",
        },
        {
            "id": "ob_xd_synth",  # Intentionally missing "vst3:" prefix -> must be prefixed
            "display_name": "OB-Xd",
            "manufacturer": "discoDSP",
            "category": "Instrument|Synth",
            "file_or_identifier": "C:\\Program Files\\Common Files\\VST3\\OB-Xd.vst3",
        },
        {
            "id": "vst3:spitfire_labs",
            "display_name": "Spitfire LABS",
            "manufacturer": "Spitfire Audio",
            "category": "Instrument|Sampler",
            "file_or_identifier": "C:\\Program Files\\Common Files\\VST3\\LABS.vst3",
        },
        {
            "id": "vst3:xfer_serum",
            "display_name": "Serum",
            "manufacturer": "Xfer Records",
            "category": "Instrument|Synth",
            "file_or_identifier": "C:\\Program Files\\Common Files\\VST3\\Serum_x64.vst3",
        },
        {
            "id": "vst3:spectrasonics_keyscape",
            "display_name": "Keyscape",
            "manufacturer": "Spectrasonics",
            "category": "Instrument|Piano",
            "file_or_identifier": "C:\\Program Files\\Common Files\\VST3\\Keyscape.vst3",
        },
        {
            "id": "vst3:mt_power_drumkit",
            "display_name": "MT Power DrumKit",
            "manufacturer": "",  # Empty manufacturer -> falls back to "VST3 Plugins"
            "category": "Instrument|Drum",
            "file_or_identifier": "C:\\Program Files\\Common Files\\VST3\\MT-PowerDrumKit.vst3",
        },
    ]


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


def _create_expansion_pack(base_dir: Path, name: str = "WestCoast_Pack") -> Path:
    pack = base_dir / name
    _write_xpm(pack / "Drums" / "G_Funk_Kit.xpm", program_type="DrumProgram")
    _write_xpm(pack / "Keys" / "Vintage_Rhodes.xpm", program_type="KeygroupProgram")
    _write_xpm(pack / "Leads" / "Classic_Whine_Lead.xpm", program_type="KeygroupProgram")
    return pack


# ---------------------------------------------------------------------------
# 1. Stdlib-Only Check
# ---------------------------------------------------------------------------

def test_instrument_catalog_remains_stdlib_only() -> None:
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
# 2. Classification & Normalization in upsert_vst3_plugins
# ---------------------------------------------------------------------------

def test_upsert_vst3_plugins_classification_and_metadata(tmp_path: Path) -> None:
    cat = InstrumentCatalog(catalog_path=tmp_path / "catalog.json")
    count = cat.upsert_vst3_plugins(_sample_vst3_scan())
    assert count == 6
    assert len(cat.get_vst3_instruments()) == 6

    vital = cat.get_item("vst3:vital_synth")
    assert vital is not None
    assert vital.source_type == "vst3"
    assert vital.family == "Lead"
    assert vital.canonical_role == "synth_lead"
    assert vital.pack_name == "Matt Tytel"
    assert vital.path == "C:/Program Files/Common Files/VST3/Vital.vst3"
    assert "vst3" in vital.tags

    # Prefix auto-enforcement ("ob_xd_synth" -> "vst3:ob_xd_synth")
    obxd = cat.get_item("vst3:ob_xd_synth")
    assert obxd is not None
    assert obxd.source_type == "vst3"
    assert obxd.family in {"Pad", "Lead"}
    assert obxd.canonical_role in {"warm_pad", "synth_lead"}
    assert obxd.pack_name == "discoDSP"
    assert "vst3" in obxd.tags

    labs = cat.get_item("vst3:spitfire_labs")
    assert labs is not None
    assert labs.source_type == "vst3"
    assert labs.family in {"Strings", "Keys", "Pad"}
    assert labs.canonical_role in {"strings", "keys", "warm_pad"}
    assert labs.pack_name == "Spitfire Audio"
    assert "vst3" in labs.tags

    serum = cat.get_item("vst3:xfer_serum")
    assert serum is not None
    assert serum.family == "Lead"
    assert serum.canonical_role == "synth_lead"
    assert "vst3" in serum.tags

    keyscape = cat.get_item("vst3:spectrasonics_keyscape")
    assert keyscape is not None
    assert keyscape.family == "Keys"
    assert keyscape.canonical_role in {"keys", "piano"}
    assert keyscape.pack_name == "Spectrasonics"
    assert "vst3" in keyscape.tags

    drumkit = cat.get_item("vst3:mt_power_drumkit")
    assert drumkit is not None
    assert drumkit.family == "Drums"
    assert drumkit.canonical_role == "drum_kit"
    assert drumkit.pack_name == "VST3 Plugins"
    assert "vst3" in drumkit.tags


# ---------------------------------------------------------------------------
# 3. JUCE-Written VST3 Survival Across load -> import_source -> refresh -> save
# ---------------------------------------------------------------------------

def test_juce_written_vst3_survives_load_import_refresh_save(tmp_path: Path) -> None:
    catalog_file = tmp_path / ".apollo" / "instrument_catalog.json"
    catalog_file.parent.mkdir(parents=True, exist_ok=True)
    expansion_dir = _create_expansion_pack(tmp_path / "expansions")

    # Simulate a catalog JSON written by JUCE containing vst3:* items,
    # including one whose path happens to sit inside the expansion folder.
    juce_payload = {
        "schema_version": CATALOG_SCHEMA_VERSION,
        "catalog_format": CATALOG_FORMAT,
        "updated_at": 1700000000.0,
        "sources": [],
        "items": [
            {
                "id": "vst3:vital_juce",
                "display_name": "Vital",
                "family": "Lead",
                "canonical_role": "synth_lead",
                "pack_name": "Matt Tytel",
                "source_type": "vst3",
                "path": "C:/Program Files/Common Files/VST3/Vital.vst3",
                "tags": ["vst3", "synth", "lead"],
                "favorite": True,
                "pinned_role": "",
                "user_edited": False,
            },
            {
                "id": "vst3:embedded_synth",
                "display_name": "Embedded Synth",
                "family": "Pad",
                "canonical_role": "warm_pad",
                "pack_name": "Indie Audio",
                "source_type": "vst3",
                "path": (expansion_dir / "Embedded.vst3").as_posix(),
                "tags": ["vst3", "pad"],
                "favorite": False,
                "pinned_role": "",
                "user_edited": False,
            },
        ],
        "user_overrides": {},
    }
    catalog_file.write_text(json.dumps(juce_payload, indent=2), encoding="utf-8")

    # 1. load()
    cat = InstrumentCatalog(catalog_path=catalog_file, auto_load=False)
    assert cat.load() is True
    assert {it.id for it in cat.get_vst3_instruments()} == {
        "vst3:vital_juce",
        "vst3:embedded_synth",
    }

    # 2. import_source(new_expansion_dir)
    imp = cat.import_source(expansion_dir, copy_into_library=False)
    assert imp["imported_count"] == 3
    assert {it.id for it in cat.get_vst3_instruments()} == {
        "vst3:vital_juce",
        "vst3:embedded_synth",
    }

    # 3. Mutate expansion folder and run refresh_if_changed()
    _write_xpm(expansion_dir / "Bass" / "Deep_Moog.xpm", program_type="KeygroupProgram")
    ref = cat.refresh_if_changed()
    assert ref["refreshed_sources"] == 1
    assert {it.id for it in cat.get_vst3_instruments()} == {
        "vst3:vital_juce",
        "vst3:embedded_synth",
    }

    # 4. save() + fresh reload from disk -> ZERO loss!
    cat.save()
    cat_reloaded = InstrumentCatalog(catalog_path=catalog_file, auto_load=True)
    reloaded_vst3 = {it.id: it for it in cat_reloaded.get_vst3_instruments()}
    assert set(reloaded_vst3.keys()) == {"vst3:vital_juce", "vst3:embedded_synth"}
    assert reloaded_vst3["vst3:vital_juce"].display_name == "Vital"
    assert reloaded_vst3["vst3:vital_juce"].favorite is True
    assert reloaded_vst3["vst3:embedded_synth"].pack_name == "Indie Audio"


# ---------------------------------------------------------------------------
# 4. Priority 1 User-Pinned VST3 & Override Survival Across VST3 Re-Scans
# ---------------------------------------------------------------------------

def test_pinned_vst3_wins_priority_1_and_overrides_survive_rescans(tmp_path: Path) -> None:
    catalog_file = tmp_path / "catalog.json"
    expansion_dir = _create_expansion_pack(tmp_path / "expansions")

    cat = InstrumentCatalog(catalog_path=catalog_file)
    cat.import_source(expansion_dir, copy_into_library=False)
    cat.upsert_vst3_plugins(_sample_vst3_scan(), save=True)

    # Before pinning: Apollo Analog still wins Lead, XPM expansion still wins Drums
    lead_default = cat.resolve_default_for_role("whine_lead", genre="g_funk")
    assert lead_default is not None
    assert lead_default.source_type == "apollo_analog"

    drums_default = cat.resolve_default_for_role("drums", genre="g_funk")
    assert drums_default is not None
    assert drums_default.source_type == "xpm"

    # Pin Vital to whine_lead -> MUST beat Apollo Analog (Priority 1)
    cat.retag(
        "vst3:vital_synth",
        display_name="Vital G-Funk Lead",
        family="Lead",
        canonical_role="whine_lead",
        tags=["vst3", "g_funk", "my_lead"],
        favorite=True,
        pinned_role="whine_lead",
    )
    pinned_lead = cat.resolve_default_for_role("whine_lead", genre="g_funk")
    assert pinned_lead is not None
    assert pinned_lead.id == "vst3:vital_synth"

    # Pin MT Power DrumKit to drums -> MUST beat XPM expansion (Priority 1)
    cat.retag(
        "vst3:mt_power_drumkit",
        favorite=True,
        pinned_role="drums",
    )
    pinned_drums = cat.resolve_default_for_role("drum_kit", genre="g_funk")
    assert pinned_drums is not None
    assert pinned_drums.id == "vst3:mt_power_drumkit"

    # Re-scan subset (Serum & MT Power DrumKit removed temporarily) -> stale removed,
    # Vital overrides preserved, user_overrides map kept intact for removed plugin!
    subset = [p for p in _sample_vst3_scan() if p["id"] in {"vst3:vital_synth", "vst3:spectrasonics_keyscape"}]
    assert cat.upsert_vst3_plugins(subset, save=True) == 2
    assert cat.get_item("vst3:xfer_serum") is None
    assert cat.get_item("vst3:mt_power_drumkit") is None
    assert "vst3:mt_power_drumkit" in cat.user_overrides

    vital_after = cat.get_item("vst3:vital_synth")
    assert vital_after is not None
    assert vital_after.user_edited is True
    assert vital_after.display_name == "Vital G-Funk Lead"
    assert vital_after.favorite is True
    assert vital_after.pinned_role == "whine_lead"
    assert "my_lead" in vital_after.tags

    # Re-install / re-scan full set -> MT Power DrumKit override automatically restored!
    assert cat.upsert_vst3_plugins(_sample_vst3_scan(), save=True) == 6
    restored_drums = cat.get_item("vst3:mt_power_drumkit")
    assert restored_drums is not None
    assert restored_drums.user_edited is True
    assert restored_drums.favorite is True
    assert restored_drums.pinned_role == "drums"
    resolved_drums = cat.resolve_default_for_role("drums", genre="g_funk")
    assert resolved_drums is not None
    assert resolved_drums.id == "vst3:mt_power_drumkit"


# ---------------------------------------------------------------------------
# 5. Search, AI Catalog Summary & summary() vst3_count
# ---------------------------------------------------------------------------

def test_search_and_summaries_include_vst3(tmp_path: Path) -> None:
    expansion_dir = _create_expansion_pack(tmp_path / "expansions")
    cat = InstrumentCatalog(catalog_path=tmp_path / "catalog.json")
    cat.import_source(expansion_dir, copy_into_library=False)
    cat.upsert_vst3_plugins(_sample_vst3_scan(), save=True)

    # search(source_type="vst3") and search(family="VST3")
    by_src = cat.search(source_type="vst3")
    by_fam = cat.search(family="VST3")
    assert len(by_src) == 6
    assert {it.id for it in by_src} == {it.id for it in by_fam}
    assert all(it.source_type == "vst3" for it in by_fam)

    # Combined query + family="VST3"
    vital_hits = cat.search(query="vital", family="VST3")
    assert [it.id for it in vital_hits] == ["vst3:vital_synth"]

    # AI catalog summary and summary() alias report vst3_count & include VST3 items
    ai_sum = cat.get_ai_catalog_summary(genre="g_funk", max_per_family=6)
    alias_sum = cat.summary(genre="g_funk", max_per_family=6)
    assert ai_sum["vst3_count"] == 6
    assert alias_sum["vst3_count"] == 6
    assert "[vst3]" in ai_sum["summary_text"]
    assert "[apollo_analog]" in ai_sum["summary_text"]
    assert "[xpm]" in ai_sum["summary_text"]


# ---------------------------------------------------------------------------
# 6. JSON-RPC catalog/register_vst3, catalog/search, catalog/summary
# ---------------------------------------------------------------------------

def test_jsonrpc_vst3_endpoints(tmp_path: Path) -> None:
    catalog_file = tmp_path / "rpc_vst3_catalog.json"
    cat = InstrumentCatalog(catalog_path=catalog_file, library_root=tmp_path / "lib")
    server = MusicGenJSONRPCServer(port=0, instrument_catalog=cat)

    # Validation errors on catalog/register_vst3
    bad_missing = server.dispatch("catalog/register_vst3", {}, req_id=1)
    assert "error" in bad_missing
    assert bad_missing["error"]["code"] == JSONRPC_INVALID_PARAMS

    bad_elem = server.dispatch("catalog/register_vst3", {"plugins": ["not-a-dict"]}, req_id=2)
    assert "error" in bad_elem
    assert bad_elem["error"]["code"] == JSONRPC_INVALID_PARAMS

    # Baseline catalog/summary has vst3_count == 0
    sum0 = server.dispatch("catalog/summary", {}, req_id=3)
    assert sum0["result"]["ok"] is True
    assert sum0["result"]["vst3_count"] == 0

    # Register VST3 scan snapshot
    reg = server.dispatch(
        "catalog/register_vst3",
        {"plugins": _sample_vst3_scan()},
        req_id=4,
    )
    assert "result" in reg
    assert reg["result"]["ok"] is True
    assert reg["result"]["vst3_count"] == 6
    assert reg["result"]["total_items"] == 8 + 6
    assert len(reg["result"]["items"]) == 6

    # Verify saved to disk atomically
    assert catalog_file.exists()
    persisted = json.loads(catalog_file.read_text(encoding="utf-8"))
    persisted_vst3 = [it for it in persisted["items"] if it["source_type"] == "vst3"]
    assert len(persisted_vst3) == 6

    # catalog/summary now reports vst3_count == 6
    sum1 = server.dispatch("catalog/summary", {"max_per_family": 6}, req_id=5)
    assert sum1["result"]["ok"] is True
    assert sum1["result"]["vst3_count"] == 6

    # catalog/search(source_type="vst3") and catalog/search(family="VST3")
    srch_src = server.dispatch("catalog/search", {"source_type": "vst3"}, req_id=6)
    assert srch_src["result"]["ok"] is True
    assert srch_src["result"]["count"] == 6
    assert all(it["source_type"] == "vst3" for it in srch_src["result"]["items"])

    srch_fam = server.dispatch("catalog/search", {"family": "VST3", "query": "keyscape"}, req_id=7)
    assert srch_fam["result"]["ok"] is True
    assert srch_fam["result"]["count"] == 1
    assert srch_fam["result"]["items"][0]["id"] == "vst3:spectrasonics_keyscape"

    # Pin Keyscape via catalog/retag and verify catalog/resolve_role resolves vst3:* ID
    retag_resp = server.dispatch(
        "catalog/retag",
        {"instrument_id": "vst3:spectrasonics_keyscape", "pinned_role": "keys", "favorite": True},
        req_id=8,
    )
    assert retag_resp["result"]["ok"] is True

    res_keys = server.dispatch("catalog/resolve_role", {"role": "rhodes", "genre": "rnb"}, req_id=9)
    assert res_keys["result"]["ok"] is True
    assert res_keys["result"]["resolved"]["id"] == "vst3:spectrasonics_keyscape"
    assert res_keys["result"]["fallback"] is None
