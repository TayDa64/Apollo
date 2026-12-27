"""Gate G23A-01: Deterministic packaging tests for Slice 23A Windows installer & model pack."""

from __future__ import annotations

import hashlib
import json
import re
import shutil
import subprocess
import zipfile
from pathlib import Path
from typing import Any

import pytest

REPO_ROOT = Path(__file__).resolve().parents[1]
ISS_PATH = REPO_ROOT / "packaging" / "apollo_core.iss"
INSTALLER_SCRIPT = REPO_ROOT / "scripts" / "build_windows_installer.ps1"
MODEL_PACK_SCRIPT = REPO_ROOT / "scripts" / "build_model_pack.ps1"
AZURE_METADATA_EXAMPLE = REPO_ROOT / "packaging" / "azure_signing_metadata.example.json"


def _resolve_powershell() -> str:
    """Return pwsh or Windows PowerShell executable path."""
    for candidate in ("pwsh", "powershell"):
        found = shutil.which(candidate)
        if found:
            return found
    pytest.fail("Neither 'pwsh' nor 'powershell' was found on PATH.")


def _sha256_bytes(data: bytes) -> str:
    return hashlib.sha256(data).hexdigest()


def _sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def _parse_iss_sections(iss_text: str) -> dict[str, list[str]]:
    """Parse an Inno Setup .iss file into section-name -> non-empty, non-comment lines."""
    sections: dict[str, list[str]] = {"__header__": []}
    current = "__header__"
    for raw_line in iss_text.splitlines():
        line = raw_line.strip()
        if not line or line.startswith(";"):
            continue
        match = re.match(r"^\[([A-Za-z0-9_]+)\]$", line)
        if match:
            current = match.group(1)
            sections.setdefault(current, [])
            continue
        sections.setdefault(current, []).append(line)
    return sections


def _parse_ps_ast(script_path: Path) -> dict[str, Any]:
    """Parse a PowerShell script via System.Management.Automation.Language.Parser."""
    ps_exe = _resolve_powershell()
    ps_code = (
        "$tokens = $null; $errors = $null; "
        "$ast = [System.Management.Automation.Language.Parser]::ParseFile("
        f"'{str(script_path)}', [ref]$tokens, [ref]$errors); "
        "$paramNames = @(); "
        "if ($null -ne $ast.ParamBlock) { "
        "  $paramNames = @($ast.ParamBlock.Parameters | ForEach-Object { $_.Name.VariablePath.UserPath }) "
        "}; "
        "$errList = @($errors | ForEach-Object { $_.Message }); "
        "[ordered]@{ error_count = $errList.Count; errors = $errList; params = $paramNames } "
        "| ConvertTo-Json -Depth 4 -Compress"
    )
    proc = subprocess.run(
        [ps_exe, "-NoProfile", "-NonInteractive", "-Command", ps_code],
        capture_output=True,
        text=True,
        check=False,
        timeout=30,
    )
    assert proc.returncode == 0, (
        f"PowerShell AST invocation failed for {script_path.name}:\n"
        f"STDOUT: {proc.stdout}\nSTDERR: {proc.stderr}"
    )
    parsed: Any = json.loads(proc.stdout.strip())
    assert isinstance(parsed, dict)
    return parsed


def test_apollo_core_iss_branding_and_setup_invariants() -> None:
    """Verify Inno Setup script branding, per-user defaults, icon, shortcuts, and LZMA2."""
    assert ISS_PATH.is_file(), f"Missing Inno Setup script: {ISS_PATH}"
    text = ISS_PATH.read_text(encoding="utf-8")

    # Pure ASCII and strictly zero github.com URLs/references
    assert text.isascii(), "packaging/apollo_core.iss must remain pure ASCII"
    assert "github.com" not in text.lower(), "packaging/apollo_core.iss must not reference github.com"

    # Preprocessor defines & defaults
    assert "#ifndef AppVersion" in text
    assert '#define AppVersion "1.0.0"' in text
    assert '#define AppName "Apollo"' in text
    assert '#define AppPublisher "LikuLabs"' in text
    assert '#define AppPublisherURL "https://likulabs.com"' in text
    assert '#define AppSupportURL "https://apollo.likulabs.com/support.html"' in text
    assert '#define AppUpdatesURL "https://apollo.likulabs.com/#download"' in text
    assert 'dist\\staging\\apollo-core' in text
    assert 'dist\\release' in text

    sections = _parse_iss_sections(text)
    for required_section in (
        "Setup",
        "Languages",
        "Tasks",
        "Files",
        "Icons",
        "Registry",
        "Run",
        "UninstallDelete",
    ):
        assert required_section in sections, f"Missing [{required_section}] section in apollo_core.iss"

    setup_kv: dict[str, str] = {}
    for line in sections["Setup"]:
        if "=" in line and not line.startswith("#"):
            k, v = line.split("=", 1)
            setup_kv[k.strip()] = v.strip()

    assert setup_kv.get("AppName") == "{#AppName}"
    assert setup_kv.get("AppPublisher") == "{#AppPublisher}"
    assert setup_kv.get("AppPublisherURL") == "{#AppPublisherURL}"
    assert setup_kv.get("PrivilegesRequired") == "lowest"
    assert setup_kv.get("PrivilegesRequiredOverridesAllowed") == "dialog"
    assert r"\{#AppPublisher}\{#AppName}" in setup_kv.get("DefaultDirName", "")
    assert setup_kv.get("OutputBaseFilename") == "ApolloSetup-v{#AppVersion}"
    assert setup_kv.get("Compression") == "lzma2/ultra64"
    assert setup_kv.get("SolidCompression") == "yes"
    assert setup_kv.get("ChangesAssociations") == "yes"

    # Verify SetupIconFile points to a real Option-B .ico asset in the repo
    icon_rel = setup_kv.get("SetupIconFile", "")
    assert icon_rel.endswith("Apollo.ico"), f"Unexpected SetupIconFile: {icon_rel!r}"
    resolved_icon = (ISS_PATH.parent / icon_rel).resolve()
    assert resolved_icon.is_file(), f"SetupIconFile does not exist on disk: {resolved_icon}"

    # Verify Desktop shortcut task + Desktop & Start Menu [Icons] entries
    tasks_blob = "\n".join(sections["Tasks"])
    assert 'Name: "desktopicon"' in tasks_blob
    assert 'Name: "associate_apollo"' in tasks_blob

    icons_blob = "\n".join(sections["Icons"])
    assert "{autodesktop}" in icons_blob and "Tasks: desktopicon" in icons_blob
    assert "{autoprograms}" in icons_blob
    assert "{uninstallexe}" in icons_blob

    # Verify .apollo file association uses HKA (per-user safe)
    registry_blob = "\n".join(sections["Registry"])
    assert "Root: HKA;" in registry_blob
    assert "{#AppAssocExt}" in registry_blob
    assert "Software\\Classes\\" in registry_blob


def test_apollo_core_iss_files_allowlist_and_exclusions() -> None:
    """Verify [Files] includes core runtime assets and never bundles forbidden directories."""
    sections = _parse_iss_sections(ISS_PATH.read_text(encoding="utf-8"))
    file_lines = sections["Files"]
    source_paths: list[str] = []
    for line in file_lines:
        match = re.search(r'Source:\s*"([^"]+)"', line)
        assert match is not None, f"Unparseable [Files] line: {line}"
        source_paths.append(match.group(1))

    joined_sources = "\n".join(source_paths)

    # Required Bundle 1 runtime components
    for required_token in (
        r"{#StagingDir}\{#AppExeName}",
        r"{#StagingDir}\main.py",
        r"{#StagingDir}\python\*",
        r"{#StagingDir}\multimodal_gen\*",
        r"{#StagingDir}\apollo_colab_kit\*",
        r"{#StagingDir}\configs\*",
        r"{#StagingDir}\skills\*",
        r"{#StagingDir}\tools\fluidsynth\*",
        r"{#StagingDir}\assets\soundfonts\FluidR3_GM.sf2",
        r"{#StagingDir}\LICENSE.txt",
        r"{#StagingDir}\THIRD_PARTY_NOTICES.txt",
        r"{#StagingDir}\apollo_bundle_manifest.json",
    ):
        assert required_token in source_paths, f"Missing required [Files] source: {required_token}"

    # Forbidden dev/secret/model artifacts must NEVER appear in [Files] Source paths
    lowered_sources = joined_sources.lower()
    for forbidden in (".venv", ".git", "\\output", "\\models", ".pdb", "__pycache__", ".apollo"):
        assert forbidden not in lowered_sources, (
            f"Forbidden artifact {forbidden!r} referenced in [Files] Source paths"
        )

    # Recursive Python/backend entries must explicitly exclude caches and debug symbols
    mg_line = next(line for line in file_lines if r"multimodal_gen\*" in line)
    assert "__pycache__" in mg_line and "*.pyc" in mg_line and "*.pdb" in mg_line and "tests" in mg_line

    py_line = next(line for line in file_lines if r"python\*" in line)
    assert "__pycache__" in py_line and "*.pyc" in py_line and "*.pdb" in py_line


def test_packaging_scripts_pure_ascii_and_no_github_urls() -> None:
    """Verify all Slice 23A packaging scripts are pure ASCII with zero github.com URLs."""
    for artifact in (ISS_PATH, INSTALLER_SCRIPT, MODEL_PACK_SCRIPT):
        assert artifact.is_file(), f"Missing Slice 23A file: {artifact}"
        content = artifact.read_text(encoding="utf-8")
        assert content.isascii(), f"{artifact.name} must remain pure ASCII"
        assert "github.com" not in content.lower(), f"{artifact.name} must not contain github.com URLs"


@pytest.mark.parametrize(
    ("script_path", "expected_params"),
    [
        (
            INSTALLER_SCRIPT,
            ("Version", "SkipPythonDownload", "StageOnly", "SignToolPath", "AzureSigningMetadata"),
        ),
        (
            MODEL_PACK_SCRIPT,
            ("Version", "SourceDir", "OutputDir", "DryRun", "SplitPartSizeBytes"),
        ),
    ],
)
def test_powershell_scripts_parse_cleanly_via_ast(
    script_path: Path,
    expected_params: tuple[str, ...],
) -> None:
    """Validate zero PowerShell syntax errors via official PowerShell Language Parser AST."""
    result = _parse_ps_ast(script_path)
    assert result["error_count"] == 0, f"AST parse errors in {script_path.name}: {result['errors']}"
    declared_params = set(result["params"])
    for expected in expected_params:
        assert expected in declared_params, (
            f"Missing parameter -{expected} in {script_path.name}; found: {sorted(declared_params)}"
        )


def test_azure_signing_metadata_example_parses_with_required_keys() -> None:
    """The committed example metadata has exactly the 3 non-secret keys, ASCII only."""
    assert AZURE_METADATA_EXAMPLE.is_file(), f"Missing {AZURE_METADATA_EXAMPLE}"
    raw = AZURE_METADATA_EXAMPLE.read_text(encoding="utf-8")
    assert raw.isascii(), "azure_signing_metadata.example.json must remain pure ASCII"
    data = json.loads(raw)
    assert isinstance(data, dict)
    assert data == {
        "Endpoint": "https://wus2.codesigning.azure.net/",
        "CodeSigningAccountName": "likulabs-apollo-sign",
        "CertificateProfileName": "apollo-windows-public",
    }
    lowered = raw.lower()
    for forbidden in ("tenant", "subscription", "secret", "password", "token", "client_id", "clientid"):
        assert forbidden not in lowered, f"Example metadata must not contain '{forbidden}'"


def test_installer_script_signing_command_and_verification_contract() -> None:
    """Static contract: ACS timestamp flags, dlib/dmdf signing, and Authenticode verification."""
    text = INSTALLER_SCRIPT.read_text(encoding="utf-8")
    assert text.isascii()
    assert re.search(
        r"sign /v /fd SHA256 /tr 'http://timestamp\.acs\.microsoft\.com' /td SHA256 /dlib \$dlib /dmdf \$metadata",
        text,
    ), "Azure signing command must use /tr http://timestamp.acs.microsoft.com /td SHA256 /dlib /dmdf"
    assert "Get-AuthenticodeSignature" in text
    assert re.search(r"\.Status\s+-ne\s+'Valid'", text), "Must throw unless Authenticode Status is Valid"
    assert "APOLLO_AZURE_SIGNING_METADATA" in text
    assert "azure_signing_metadata.json" in text
    assert "ArtifactSigningClient" in text
    assert "Windows Kits" in text
    # Unsigned fallback must be an explicit, non-throwing path.
    assert "build stays UNSIGNED" in text
    # Every signtool invocation must carry a timestamp (/tr and /td).
    for line in text.splitlines():
        if re.search(r"&\s+\$signTool\s+sign\b", line):
            assert "/tr " in line and "/td SHA256" in line, f"signtool call without timestamp: {line.strip()}"
    # Never print secrets: no debug tracing, no echo of metadata contents.
    assert "/debug" not in text


def test_azure_signing_metadata_real_file_not_committed() -> None:
    """Only the .example.json is committed; the real metadata file must not be tracked."""
    git = shutil.which("git")
    if git is None:
        pytest.skip("git not available")
    proc = subprocess.run(
        [git, "ls-files", "--", "packaging/azure_signing_metadata.json"],
        cwd=REPO_ROOT,
        capture_output=True,
        text=True,
        check=False,
        timeout=30,
    )
    if proc.returncode != 0:
        pytest.skip("not a git checkout")
    assert proc.stdout.strip() == ""


def test_build_model_pack_dry_run_and_verified_zip_manifest(tmp_path: Path) -> None:
    """Run build_model_pack.ps1 on a tiny fixture dir and verify zip + SHA-256 manifest."""
    ps_exe = _resolve_powershell()

    source_dir = tmp_path / "fixture_models"
    output_dir = tmp_path / "release_out"

    # Create tiny synthetic ACE-Step v1 + Gemma 4 GGUF fixture files
    expected_files: dict[str, bytes] = {
        "ace-step-v1/config.json": b'{"model_type":"ace_step_v1","version":"1.0"}\n',
        "ace-step-v1/ace_step_transformer/weights.safetensors": b"ST-FAKE-WEIGHTS-0123456789" * 64,
        "gemma-4-E4B-it.Q4_K_M.gguf": b"GGUF-FAKE-CHECKPOINT-ABCDEF" * 128,
    }
    for rel, payload in expected_files.items():
        target = source_dir / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(payload)

    # Add junk files that must be excluded from model pack
    junk_paths = [
        source_dir / "ace-step-v1" / ".cache" / "huggingface" / "blob.metadata",
        source_dir / "ace-step-v1" / "__pycache__" / "temp.pyc",
        source_dir / "partial.tmp",
    ]
    for junk in junk_paths:
        junk.parent.mkdir(parents=True, exist_ok=True)
        junk.write_bytes(b"exclude-me")

    # 1. Dry-run must succeed without creating zip or manifest
    dry_proc = subprocess.run(
        [
            ps_exe,
            "-NoProfile",
            "-NonInteractive",
            "-File",
            str(MODEL_PACK_SCRIPT),
            "-Version",
            "1.2.3",
            "-SourceDir",
            str(source_dir),
            "-OutputDir",
            str(output_dir),
            "-DryRun",
        ],
        capture_output=True,
        text=True,
        check=False,
        timeout=60,
    )
    assert dry_proc.returncode == 0, f"DryRun failed:\nSTDOUT:\n{dry_proc.stdout}\nSTDERR:\n{dry_proc.stderr}"
    assert not (output_dir / "Apollo-Offline-Models-v1.2.3.zip").exists()
    assert not (output_dir / "model_pack_manifest.json").exists()

    # 2. Full pack build against tiny fixture dir
    build_proc = subprocess.run(
        [
            ps_exe,
            "-NoProfile",
            "-NonInteractive",
            "-File",
            str(MODEL_PACK_SCRIPT),
            "-Version",
            "1.2.3",
            "-SourceDir",
            str(source_dir),
            "-OutputDir",
            str(output_dir),
        ],
        capture_output=True,
        text=True,
        check=False,
        timeout=60,
    )
    assert build_proc.returncode == 0, (
        f"build_model_pack.ps1 failed:\nSTDOUT:\n{build_proc.stdout}\nSTDERR:\n{build_proc.stderr}"
    )

    zip_path = output_dir / "Apollo-Offline-Models-v1.2.3.zip"
    sha_path = output_dir / "Apollo-Offline-Models-v1.2.3.zip.sha256"
    manifest_path = output_dir / "model_pack_manifest.json"

    assert zip_path.is_file()
    assert sha_path.is_file()
    assert manifest_path.is_file()

    # Validate ZIP integrity and exact file contents
    with zipfile.ZipFile(zip_path, "r") as zf:
        assert zf.testzip() is None
        archive_members = sorted(zf.namelist())
        assert archive_members == sorted(expected_files.keys())
        for rel, expected_payload in expected_files.items():
            assert zf.read(rel) == expected_payload

    # Validate model_pack_manifest.json schema and SHA-256 checksums
    manifest: dict[str, Any] = json.loads(manifest_path.read_text(encoding="utf-8"))
    assert manifest["schema_version"] == 1
    assert manifest["contract"] == "model_pack_manifest_v1"
    assert manifest["product"] == "Apollo"
    assert manifest["publisher"] == "LikuLabs"
    assert manifest["version"] == "1.2.3"
    assert manifest["r2_bucket"] == "apollo-downloads"
    assert manifest["total_files"] == len(expected_files)
    assert manifest["total_bytes"] == sum(len(v) for v in expected_files.values())

    archive_meta = manifest["archive"]
    actual_zip_sha = _sha256_file(zip_path)
    assert archive_meta["filename"] == "Apollo-Offline-Models-v1.2.3.zip"
    assert archive_meta["bytes"] == zip_path.stat().st_size
    assert archive_meta["sha256"] == actual_zip_sha
    assert archive_meta["split"] is False
    assert len(archive_meta["parts"]) == 1
    assert archive_meta["parts"][0]["sha256"] == actual_zip_sha

    # Verify .sha256 sidecar matches archive SHA-256
    sidecar_line = sha_path.read_text(encoding="utf-8").strip().splitlines()[0]
    assert sidecar_line == f"{actual_zip_sha}  Apollo-Offline-Models-v1.2.3.zip"

    # Verify every per-file entry in manifest matches source bytes and SHA-256
    manifest_files = {entry["path"]: entry for entry in manifest["files"]}
    assert set(manifest_files.keys()) == set(expected_files.keys())
    for rel, expected_payload in expected_files.items():
        entry = manifest_files[rel]
        assert entry["bytes"] == len(expected_payload)
        assert entry["sha256"] == _sha256_bytes(expected_payload)

    component_ids = {c["id"]: c for c in manifest["components"]}
    assert "ace-step-v1" in component_ids
    assert component_ids["ace-step-v1"]["kind"] == "neural_stems"
    assert "gemma-4-gguf" in component_ids
    assert component_ids["gemma-4-gguf"]["kind"] == "local_llm"


def test_build_model_pack_split_parts_reassembly(tmp_path: Path) -> None:
    """Verify -SplitPartSizeBytes emits verified parts that reassemble into the exact ZIP."""
    ps_exe = _resolve_powershell()

    source_dir = tmp_path / "split_src"
    output_dir = tmp_path / "split_out"
    source_dir.mkdir(parents=True)

    # Create incompressible pseudo-random bytes so ZIP exceeds 1024 bytes cleanly
    payload = bytes((i * 73 + 19) % 256 for i in range(4096))
    (source_dir / "gemma-4-test.gguf").write_bytes(payload)

    proc = subprocess.run(
        [
            ps_exe,
            "-NoProfile",
            "-NonInteractive",
            "-File",
            str(MODEL_PACK_SCRIPT),
            "-Version",
            "1.0.0",
            "-SourceDir",
            str(source_dir),
            "-OutputDir",
            str(output_dir),
            "-SplitPartSizeBytes",
            "1024",
        ],
        capture_output=True,
        text=True,
        check=False,
        timeout=60,
    )
    assert proc.returncode == 0, f"Split build failed:\nSTDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}"

    manifest: dict[str, Any] = json.loads((output_dir / "model_pack_manifest.json").read_text(encoding="utf-8"))
    archive_meta = manifest["archive"]
    assert archive_meta["split"] is True
    assert len(archive_meta["parts"]) >= 4
    assert not (output_dir / archive_meta["filename"]).exists()

    # Reassemble parts in index order and verify full archive SHA-256 + ZIP integrity
    reassembled = bytearray()
    for part in sorted(archive_meta["parts"], key=lambda p: int(p["index"])):
        part_path = output_dir / part["filename"]
        assert part_path.is_file()
        part_bytes = part_path.read_bytes()
        assert len(part_bytes) == part["bytes"]
        assert _sha256_bytes(part_bytes) == part["sha256"]
        reassembled.extend(part_bytes)

    assert len(reassembled) == archive_meta["bytes"]
    assert _sha256_bytes(bytes(reassembled)) == archive_meta["sha256"]

    rebuilt_zip = tmp_path / "rebuilt.zip"
    rebuilt_zip.write_bytes(bytes(reassembled))
    with zipfile.ZipFile(rebuilt_zip, "r") as zf:
        assert zf.testzip() is None
        assert zf.read("gemma-4-test.gguf") == payload


def test_build_windows_installer_stage_only_offline_fixture(tmp_path: Path) -> None:
    """Run build_windows_installer.ps1 -SkipPythonDownload -StageOnly on a tiny synthetic repo."""
    ps_exe = _resolve_powershell()

    fake_repo = tmp_path / "repo"
    staging_dir = tmp_path / "staging"
    release_dir = tmp_path / "release"

    fake_exe = fake_repo / "juce" / "build" / "MultimodalMusicGen_artefacts" / "Release" / "Apollo.exe"
    fake_exe.parent.mkdir(parents=True, exist_ok=True)
    fake_exe.write_bytes(b"MZ-FAKE-APOLLO-RELEASE-BINARY")

    fake_icon = fake_repo / "juce" / "Resources" / "Apollo.ico"
    fake_icon.parent.mkdir(parents=True, exist_ok=True)
    fake_icon.write_bytes(b"\x00\x00\x01\x00FAKEICO")

    # multimodal_gen with runtime module + forbidden artifacts that must be stripped
    (fake_repo / "multimodal_gen" / "server").mkdir(parents=True, exist_ok=True)
    (fake_repo / "multimodal_gen" / "__init__.py").write_text("__version__ = '1.0.0'\n", encoding="utf-8")
    (fake_repo / "multimodal_gen" / "server" / "__main__.py").write_text("print('ok')\n", encoding="utf-8")
    (fake_repo / "multimodal_gen" / "__pycache__").mkdir(parents=True, exist_ok=True)
    (fake_repo / "multimodal_gen" / "__pycache__" / "stale.pyc").write_bytes(b"pyc-junk")
    (fake_repo / "multimodal_gen" / "tests").mkdir(parents=True, exist_ok=True)
    (fake_repo / "multimodal_gen" / "tests" / "test_skip.py").write_text("assert True\n", encoding="utf-8")
    (fake_repo / "multimodal_gen" / "symbols.pdb").write_bytes(b"pdb-junk")

    (fake_repo / "main.py").write_text("def run_generation():\n    return None\n", encoding="utf-8")
    (fake_repo / "packages" / "apollo_colab_kit" / "src" / "apollo_colab_kit").mkdir(parents=True, exist_ok=True)
    (fake_repo / "packages" / "apollo_colab_kit" / "src" / "apollo_colab_kit" / "__init__.py").write_text(
        "__version__ = '1.0.0'\n", encoding="utf-8"
    )

    (fake_repo / "configs" / "presets").mkdir(parents=True, exist_ok=True)
    (fake_repo / "configs" / "presets" / "lofi.yaml").write_text("name: lofi\n", encoding="utf-8")

    (fake_repo / "skills" / "composer").mkdir(parents=True, exist_ok=True)
    (fake_repo / "skills" / "composer" / "SKILL.md").write_text("# Composer\n", encoding="utf-8")

    (fake_repo / "tools" / "fluidsynth" / "bin").mkdir(parents=True, exist_ok=True)
    (fake_repo / "tools" / "fluidsynth" / "bin" / "fluidsynth.exe").write_bytes(b"MZ-FLUIDSYNTH")

    (fake_repo / "assets" / "soundfonts").mkdir(parents=True, exist_ok=True)
    (fake_repo / "assets" / "soundfonts" / "FluidR3_GM.sf2").write_bytes(b"RIFF-FAKE-SF2")

    proc = subprocess.run(
        [
            ps_exe,
            "-NoProfile",
            "-NonInteractive",
            "-File",
            str(INSTALLER_SCRIPT),
            "-Version",
            "1.0.0",
            "-SkipPythonDownload",
            "-StageOnly",
            "-RepoRoot",
            str(fake_repo),
            "-StagingDir",
            str(staging_dir),
            "-ReleaseDir",
            str(release_dir),
            "-ApolloExePath",
            str(fake_exe),
        ],
        capture_output=True,
        text=True,
        check=False,
        timeout=60,
    )
    assert proc.returncode == 0, (
        f"build_windows_installer.ps1 -StageOnly failed:\nSTDOUT:\n{proc.stdout}\nSTDERR:\n{proc.stderr}"
    )

    # Required staged outputs exist
    for rel in (
        "Apollo.exe",
        "Apollo.ico",
        "main.py",
        "LICENSE.txt",
        "THIRD_PARTY_NOTICES.txt",
        "apollo_bundle_manifest.json",
        "multimodal_gen/__init__.py",
        "multimodal_gen/server/__main__.py",
        "apollo_colab_kit/__init__.py",
        "configs/presets/lofi.yaml",
        "skills/composer/SKILL.md",
        "tools/fluidsynth/bin/fluidsynth.exe",
        "assets/soundfonts/FluidR3_GM.sf2",
    ):
        assert (staging_dir / rel).is_file(), f"Missing staged file: {rel}"

    # Excluded dev artifacts must NOT exist in staging
    assert not (staging_dir / "multimodal_gen" / "__pycache__").exists()
    assert not (staging_dir / "multimodal_gen" / "tests").exists()
    assert not (staging_dir / "multimodal_gen" / "symbols.pdb").exists()

    # Generated legal notices have zero github.com URLs
    assert "github.com" not in (staging_dir / "LICENSE.txt").read_text(encoding="utf-8").lower()
    assert "github.com" not in (staging_dir / "THIRD_PARTY_NOTICES.txt").read_text(encoding="utf-8").lower()

    # Verify apollo_bundle_manifest.json matches every staged file
    manifest: dict[str, Any] = json.loads(
        (staging_dir / "apollo_bundle_manifest.json").read_text(encoding="utf-8")
    )
    assert manifest["schema_version"] == 1
    assert manifest["contract"] == "apollo_bundle_manifest_v1"
    assert manifest["product"] == "Apollo"
    assert manifest["publisher"] == "LikuLabs"
    assert manifest["version"] == "1.0.0"
    assert manifest["python_embedded"] is False
    assert manifest["total_files"] == len(manifest["files"])

    for entry in manifest["files"]:
        staged_file = staging_dir / entry["path"]
        assert staged_file.is_file(), f"Manifest path missing from staging: {entry['path']}"
        assert staged_file.stat().st_size == entry["bytes"]
        assert _sha256_file(staged_file) == entry["sha256"]
