"""
Slice 10D-1 — Catalog Playability Verification & Strict Sub-Role Conflict Guard Tests.

Covers:
1. Stdlib-only guarantee on ``multimodal_gen/instrument_catalog.py`` and preservation
   of exactly 8 built-in ``apollo_analog`` factory presets.
2. ``is_item_playable`` (free helper & ``InstrumentCatalog.is_item_playable``) for:
   - ``apollo_analog``, ``apollo_studio``, ``vst3`` (always playable)
   - ``xpm`` (0-zone stub vs real playable layers in parent dir, ``Samples/``, and nested subdir)
   - ``sfz`` (missing WAV vs existing WAV relative to SFZ dir and ``default_path=``)
   - ``sf2``, ``audio``, ``multisample_folder`` (existing vs missing / empty folder)
3. ``resolve_default_for_role(..., require_playable=True)`` vs default ``False``
   (Slice 10A/10B backward compatibility).
4. Strict sub-role conflict guard preventing unpinned expansions (e.g. ``organ`` XPM)
   from hijacking specific sub-roles (e.g. ``"Rhodes (Keys)"``).
"""

from __future__ import annotations

import ast
from pathlib import Path

from multimodal_gen.instrument_catalog import (
    CatalogItem,
    InstrumentCatalog,
    get_apollo_analog_presets,
    is_item_playable,
)


# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------

def _write_dummy_audio(path: Path, content: bytes = b"RIFF0000WAVE") -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(content)
    return path


def _write_stub_xpm(path: Path, program_type: str = "Drum") -> Path:
    """Write a 0-zone stub XPM with no ``<Layer>`` sample references."""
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
    return path


def _write_layered_xpm(
    path: Path,
    *,
    program_type: str = "Drum",
    sample_file: str = "",
    sample_name: str = "",
) -> Path:
    """Write an XPM containing a ``<Layer>`` with ``<SampleFile>`` / ``<SampleName>``."""
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        "<MPCVObject>\n"
        f'  <Program type="{program_type}">\n'
        f"    <ProgramName>{path.stem}</ProgramName>\n"
        "    <Instruments>\n"
        '      <Instrument number="1">\n'
        "        <Layers>\n"
        '          <Layer number="1">\n'
        "            <Active>True</Active>\n"
        f"            <SampleName>{sample_name}</SampleName>\n"
        f"            <SampleFile>{sample_file}</SampleFile>\n"
        "          </Layer>\n"
        "        </Layers>\n"
        "      </Instrument>\n"
        "    </Instruments>\n"
        "  </Program>\n"
        "</MPCVObject>\n",
        encoding="utf-8",
    )
    return path


def _make_item(
    *,
    item_id: str,
    display_name: str,
    family: str,
    canonical_role: str,
    source_type: str,
    path: Path | str = "",
) -> CatalogItem:
    return CatalogItem(
        id=item_id,
        display_name=display_name,
        family=family,
        canonical_role=canonical_role,
        pack_name="TestPack",
        source_type=source_type,
        path=Path(path).as_posix() if isinstance(path, Path) else path,
    )


# ---------------------------------------------------------------------------
# 1. Stdlib-Only & 8 Built-In Analog Presets Invariants
# ---------------------------------------------------------------------------

def test_stdlib_only_and_eight_builtin_analog_presets() -> None:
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

    presets = get_apollo_analog_presets()
    assert len(presets) == 8
    assert all(p.source_type == "apollo_analog" for p in presets)


# ---------------------------------------------------------------------------
# 2. Always-Playable Built-In & Plugin Source Types
# ---------------------------------------------------------------------------

def test_always_playable_source_types(tmp_path: Path) -> None:
    cat = InstrumentCatalog(catalog_path=tmp_path / "catalog.json")

    analog_item = _make_item(
        item_id="analog:moog_sub_bass",
        display_name="Moog Sub Bass",
        family="Bass",
        canonical_role="moog_bass",
        source_type="apollo_analog",
    )
    studio_item = _make_item(
        item_id="studio:rhodes_mk1",
        display_name="Rhodes Mk1",
        family="Keys",
        canonical_role="rhodes",
        source_type="apollo_studio",
    )
    vst3_item = _make_item(
        item_id="vst3:vital_synth",
        display_name="Vital",
        family="Lead",
        canonical_role="synth_lead",
        source_type="vst3",
        path="C:/Program Files/Common Files/VST3/Vital.vst3",
    )

    for item in (analog_item, studio_item, vst3_item):
        assert is_item_playable(item) is True
        assert cat.is_item_playable(item) is True
        assert InstrumentCatalog.is_item_playable(item) is True


# ---------------------------------------------------------------------------
# 3. XPM Playability Checks & Routing with require_playable
# ---------------------------------------------------------------------------

def test_zero_zone_stub_xpm_not_playable_and_skipped_when_required(tmp_path: Path) -> None:
    pack = tmp_path / "StubPack"
    stub_xpm = _write_stub_xpm(pack / "Drums" / "Stub_Kit.xpm", program_type="DrumProgram")

    cat = InstrumentCatalog(catalog_path=tmp_path / "catalog.json")
    cat.import_source(pack, copy_into_library=False)

    stub_item = next(it for it in cat.items if it.source_type == "xpm")
    assert Path(stub_item.path).resolve() == stub_xpm.resolve()
    assert is_item_playable(stub_item) is False
    assert cat.is_item_playable(stub_item) is False

    # Backward compatibility (default require_playable=False) still picks stub XPM
    compat_winner = cat.resolve_default_for_role("drums")
    assert compat_winner is not None
    assert compat_winner.id == stub_item.id

    # Strict mode (require_playable=True) skips 0-zone stub XPM -> None (GM SF2 fallback)
    strict_winner = cat.resolve_default_for_role("drums", require_playable=True)
    assert strict_winner is None


def test_real_playable_xpm_wins_when_role_matches(tmp_path: Path) -> None:
    pack = tmp_path / "DrumPack"
    # Unplayable 0-zone stub (alphabetically earlier) + real playable kit
    _write_stub_xpm(pack / "Drums" / "AAA_Broken_Kit.xpm", program_type="DrumProgram")
    _write_layered_xpm(
        pack / "Drums" / "ZZZ_Live_Kit.xpm",
        program_type="DrumProgram",
        sample_file="Kick_01.wav",
        sample_name="Kick_01",
    )
    _write_dummy_audio(pack / "Drums" / "Kick_01.wav")

    cat = InstrumentCatalog(catalog_path=tmp_path / "catalog.json")
    cat.import_source(pack, copy_into_library=False)

    broken_item = next(it for it in cat.items if it.path.endswith("AAA_Broken_Kit.xpm"))
    live_item = next(it for it in cat.items if it.path.endswith("ZZZ_Live_Kit.xpm"))

    assert is_item_playable(broken_item) is False
    assert is_item_playable(live_item) is True

    winner = cat.resolve_default_for_role("drums", require_playable=True)
    assert winner is not None
    assert winner.id == live_item.id


def test_xpm_sample_resolution_samples_subfolder_and_recursive_formats(tmp_path: Path) -> None:
    # 1. SampleName without extension inside Samples/ subfolder (.flac)
    samples_dir = tmp_path / "PackSamples"
    xpm_samples = _write_layered_xpm(
        samples_dir / "Kit_Samples.xpm",
        program_type="Drum",
        sample_name="Snare_Crack",
    )
    _write_dummy_audio(samples_dir / "Samples" / "Snare_Crack.flac")
    item_samples = _make_item(
        item_id="xpm:samples_sub",
        display_name="Kit Samples",
        family="Drums",
        canonical_role="drum_kit",
        source_type="xpm",
        path=xpm_samples,
    )
    assert is_item_playable(item_samples) is True

    # 2. SampleName matched recursively inside nested audio folder (.aif)
    nested_dir = tmp_path / "PackNested"
    xpm_nested = _write_layered_xpm(
        nested_dir / "Kit_Nested.xpm",
        program_type="Drum",
        sample_name="Hat_Closed",
    )
    _write_dummy_audio(nested_dir / "Audio" / "Hats" / "Hat_Closed.aif")
    item_nested = _make_item(
        item_id="xpm:nested_sub",
        display_name="Kit Nested",
        family="Drums",
        canonical_role="drum_kit",
        source_type="xpm",
        path=xpm_nested,
    )
    assert is_item_playable(item_nested) is True

    # 3. XPM with non-empty Layer referencing a WAV that does NOT exist on disk
    missing_dir = tmp_path / "PackMissingWav"
    xpm_missing_wav = _write_layered_xpm(
        missing_dir / "Kit_Missing.xpm",
        program_type="Drum",
        sample_file="Ghost_Kick.wav",
        sample_name="Ghost_Kick",
    )
    _write_dummy_audio(missing_dir / "Unrelated_Snare.wav")
    item_missing_wav = _make_item(
        item_id="xpm:missing_wav",
        display_name="Kit Missing",
        family="Drums",
        canonical_role="drum_kit",
        source_type="xpm",
        path=xpm_missing_wav,
    )
    assert is_item_playable(item_missing_wav) is False


# ---------------------------------------------------------------------------
# 4. Strict Sub-Role Conflict Guard
# ---------------------------------------------------------------------------

def test_conflicting_organ_xpm_does_not_win_rhodes(tmp_path: Path) -> None:
    pack = tmp_path / "KeysPack"
    _write_layered_xpm(
        pack / "Keys" / "Inst-Keys-Cheez Organ.xpm",
        program_type="KeygroupProgram",
        sample_file="Organ_C3.wav",
        sample_name="Organ_C3",
    )
    _write_dummy_audio(pack / "Keys" / "Organ_C3.wav")

    cat = InstrumentCatalog(catalog_path=tmp_path / "catalog.json")
    cat.import_source(pack, copy_into_library=False)

    organ_item = next(it for it in cat.items if it.source_type == "xpm")
    assert organ_item.family == "Keys"
    assert organ_item.canonical_role == "organ"
    assert is_item_playable(organ_item) is True

    # Organ XPM MUST NOT match "Rhodes (Keys)" or "rhodes"
    assert cat.resolve_default_for_role("Rhodes (Keys)", require_playable=True) is None
    assert cat.resolve_default_for_role("rhodes", require_playable=True) is None
    assert cat.resolve_default_for_role("keys", track_name="Rhodes (Keys)", require_playable=True) is None

    # Organ XPM MUST still match an explicit Organ request
    organ_winner = cat.resolve_default_for_role("Organ (Keys)", require_playable=True)
    assert organ_winner is not None
    assert organ_winner.id == organ_item.id

    # Adding a real playable Rhodes XPM wins "Rhodes (Keys)" while Organ stays rejected
    _write_layered_xpm(
        pack / "Keys" / "Suitcase_Rhodes_73.xpm",
        program_type="KeygroupProgram",
        sample_file="Rhodes_C3.wav",
        sample_name="Rhodes_C3",
    )
    _write_dummy_audio(pack / "Keys" / "Rhodes_C3.wav")
    cat.import_source(pack, copy_into_library=False)

    rhodes_item = next(
        it for it in cat.items if it.source_type == "xpm" and it.canonical_role == "rhodes"
    )
    assert is_item_playable(rhodes_item) is True

    rhodes_winner = cat.resolve_default_for_role("Rhodes (Keys)", require_playable=True)
    assert rhodes_winner is not None
    assert rhodes_winner.id == rhodes_item.id


def test_specific_sub_role_conflicts_across_keys_and_acoustic_roles(tmp_path: Path) -> None:
    pack = tmp_path / "SubRolePack"
    _write_layered_xpm(
        pack / "Keys" / "Grand_Piano.xpm",
        program_type="KeygroupProgram",
        sample_file="Piano_C3.wav",
    )
    _write_dummy_audio(pack / "Keys" / "Piano_C3.wav")

    _write_layered_xpm(
        pack / "Keys" / "Funk_Clavinet.xpm",
        program_type="KeygroupProgram",
        sample_file="Clav_C3.wav",
    )
    _write_dummy_audio(pack / "Keys" / "Clav_C3.wav")

    cat = InstrumentCatalog(catalog_path=tmp_path / "catalog.json")
    cat.import_source(pack, copy_into_library=False)

    # Neither Piano nor Clavinet may hijack Wurlitzer or Organ
    assert cat.resolve_default_for_role("Wurlitzer", require_playable=True) is None
    assert cat.resolve_default_for_role("Hammond Organ", require_playable=True) is None

    # Exact sub-roles resolve to their matching playable XPM
    piano_hit = cat.resolve_default_for_role("Acoustic Piano", require_playable=True)
    assert piano_hit is not None and piano_hit.canonical_role == "piano"

    clav_hit = cat.resolve_default_for_role("Clavinet", require_playable=True)
    assert clav_hit is not None and clav_hit.canonical_role == "clavinet"


# ---------------------------------------------------------------------------
# 5. SFZ Playability (Missing WAV, Direct Relative, and default_path=)
# ---------------------------------------------------------------------------

def test_sfz_playability_missing_vs_valid_and_default_path(tmp_path: Path) -> None:
    sfz_dir = tmp_path / "SFZPack"
    sfz_dir.mkdir(parents=True, exist_ok=True)

    # Missing-WAV SFZ -> False
    sfz_missing = sfz_dir / "Broken_Rhodes.sfz"
    sfz_missing.write_text(
        "// Missing sample\n<region> lokey=48 hikey=72 sample=missing_note.wav\n",
        encoding="utf-8",
    )
    item_missing = _make_item(
        item_id="sfz:broken_rhodes",
        display_name="Broken Rhodes",
        family="Keys",
        canonical_role="rhodes",
        source_type="sfz",
        path=sfz_missing,
    )
    assert is_item_playable(item_missing) is False

    # Valid SFZ using default_path= and spaces in filename -> True
    _write_dummy_audio(sfz_dir / "Audio Samples" / "Rhodes C3.wav")
    sfz_default_path = sfz_dir / "Good_Rhodes.sfz"
    sfz_default_path.write_text(
        "<control>\n"
        "default_path=Audio Samples/\n"
        "<region> lokey=48 sample=Rhodes C3.wav hikey=72 // playable\n",
        encoding="utf-8",
    )
    item_good = _make_item(
        item_id="sfz:good_rhodes",
        display_name="Good Rhodes",
        family="Keys",
        canonical_role="rhodes",
        source_type="sfz",
        path=sfz_default_path,
    )
    assert is_item_playable(item_good) is True

    # Verify routing skips missing-WAV SFZ when require_playable=True
    broken_pack = tmp_path / "BrokenSfzOnly"
    broken_pack.mkdir(parents=True, exist_ok=True)
    (broken_pack / "Keys").mkdir(parents=True, exist_ok=True)
    (broken_pack / "Keys" / "Dead_Rhodes.sfz").write_text(
        "<region> sample=does_not_exist.wav\n", encoding="utf-8"
    )
    cat = InstrumentCatalog(catalog_path=tmp_path / "catalog_sfz.json")
    cat.import_source(broken_pack, copy_into_library=False)
    assert cat.resolve_default_for_role("rhodes", require_playable=True) is None


# ---------------------------------------------------------------------------
# 6. SF2, Audio, and Multisample Folder Playability
# ---------------------------------------------------------------------------

def test_sf2_audio_and_multisample_folder_playability(tmp_path: Path) -> None:
    sf2_file = _write_dummy_audio(tmp_path / "FluidR3_GM.sf2", b"RIFF0000sfbk")
    wav_file = _write_dummy_audio(tmp_path / "Sub_Bass.wav")

    non_empty_folder = tmp_path / "Rhodes_Multi"
    _write_dummy_audio(non_empty_folder / "Rhodes_C3.wav")

    empty_folder = tmp_path / "Empty_Multi"
    empty_folder.mkdir(parents=True, exist_ok=True)
    (empty_folder / "readme.txt").write_text("no audio here", encoding="utf-8")

    assert is_item_playable(
        _make_item(
            item_id="sf2:gm",
            display_name="GM",
            family="Keys",
            canonical_role="piano",
            source_type="sf2",
            path=sf2_file,
        )
    ) is True
    assert is_item_playable(
        _make_item(
            item_id="sf2:missing",
            display_name="Missing SF2",
            family="Keys",
            canonical_role="piano",
            source_type="sf2",
            path=tmp_path / "missing.sf2",
        )
    ) is False

    assert is_item_playable(
        _make_item(
            item_id="audio:sub",
            display_name="Sub",
            family="Bass",
            canonical_role="sub_bass",
            source_type="audio",
            path=wav_file,
        )
    ) is True
    assert is_item_playable(
        _make_item(
            item_id="audio:empty_path",
            display_name="No Path",
            family="Bass",
            canonical_role="sub_bass",
            source_type="audio",
            path="",
        )
    ) is False

    assert is_item_playable(
        _make_item(
            item_id="folder:rhodes",
            display_name="Rhodes Multi",
            family="Keys",
            canonical_role="rhodes",
            source_type="multisample_folder",
            path=non_empty_folder,
        )
    ) is True
    assert is_item_playable(
        _make_item(
            item_id="folder:empty",
            display_name="Empty Multi",
            family="Keys",
            canonical_role="rhodes",
            source_type="multisample_folder",
            path=empty_folder,
        )
    ) is False
