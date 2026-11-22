"""Provision local portable FluidSynth and MIT-licensed FluidR3_GM.sf2 for Apollo.

Installs gitignored runtime assets into:
- ``tools/fluidsynth/`` (auto-discovered by ``multimodal_gen.fluidsynth_runtime``)
- ``assets/soundfonts/FluidR3_GM.sf2`` (auto-discovered by ``AudioRenderer.find_soundfont``)

Usage::
    .venv/Scripts/python.exe scripts/provision_audio_assets.py
    .venv/Scripts/python.exe scripts/provision_audio_assets.py --check-only
"""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import shutil
import sys
import tempfile
import urllib.request
import zipfile
from pathlib import Path
from typing import Dict, Optional

REPO_ROOT = Path(__file__).resolve().parent.parent
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

FLUIDSYNTH_WIN_URL = (
    "https://github.com/FluidSynth/fluidsynth/releases/download/"
    "v2.6.2/fluidsynth-v2.6.2-win10-x64-cpp11.zip"
)
FLUIDR3_GM_URL = (
    "https://github.com/pianobooster/fluid-soundfont/releases/download/"
    "v3.1/FluidR3_GM.sf2"
)
FLUIDR3_GM_EXPECTED_BYTES = 148398306

DEFAULT_FLUIDSYNTH_DIR = REPO_ROOT / "tools" / "fluidsynth"
DEFAULT_SOUNDFONT_PATH = REPO_ROOT / "assets" / "soundfonts" / "FluidR3_GM.sf2"


def _download_file(url: str, dest: Path, label: str) -> int:
    dest.parent.mkdir(parents=True, exist_ok=True)
    req = urllib.request.Request(url, headers={"User-Agent": "apollo-audio-provisioner/1.0"})
    tmp_path = dest.with_suffix(dest.suffix + ".part")
    bytes_written = 0
    with urllib.request.urlopen(req, timeout=120) as resp, tmp_path.open("wb") as fh:
        total_header = resp.headers.get("Content-Length")
        total = int(total_header) if total_header and total_header.isdigit() else 0
        chunk_size = 1024 * 512
        last_pct = -1
        while True:
            chunk = resp.read(chunk_size)
            if not chunk:
                break
            fh.write(chunk)
            bytes_written += len(chunk)
            if total > 0:
                pct = int((bytes_written * 100) / total)
                if pct >= last_pct + 20 or pct == 100:
                    print(f"[{label}] {pct}% ({bytes_written:,} / {total:,} bytes)", flush=True)
                    last_pct = pct
    tmp_path.replace(dest)
    return bytes_written


def _safe_extract_zip(zip_path: Path, target_dir: Path) -> None:
    target_resolved = target_dir.resolve()
    target_dir.mkdir(parents=True, exist_ok=True)
    with zipfile.ZipFile(zip_path, "r") as zf:
        for member in zf.infolist():
            dest_path = (target_dir / member.filename).resolve()
            if target_resolved != dest_path and target_resolved not in dest_path.parents:
                raise RuntimeError(f"Unsafe zip member path detected: {member.filename}")
        zf.extractall(target_dir)


def _is_valid_sf2(path: Path) -> bool:
    if not path.is_file() or path.stat().st_size < 10_000_000:
        return False
    try:
        with path.open("rb") as fh:
            header = fh.read(12)
        return header[:4] == b"RIFF" and header[8:12] == b"sfbk"
    except OSError:
        return False


def _sha256_prefix(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for block in iter(lambda: fh.read(1024 * 1024), b""):
            h.update(block)
    return h.hexdigest()[:16]


def provision_fluidsynth(target_dir: Path = DEFAULT_FLUIDSYNTH_DIR, *, force: bool = False) -> Optional[str]:
    from multimodal_gen.fluidsynth_runtime import probe_fluidsynth

    exe, available, _ = probe_fluidsynth()
    if available and exe and not force:
        return exe

    if sys.platform != "win32":
        raise RuntimeError(
            "Automated portable FluidSynth provisioning currently targets Windows x64; "
            "install fluidsynth via brew/apt/dnf on POSIX."
        )

    if force and target_dir.exists():
        shutil.rmtree(target_dir)

    with tempfile.TemporaryDirectory(prefix="apollo_fs_") as tmpdir:
        zip_path = Path(tmpdir) / "fluidsynth.zip"
        _download_file(FLUIDSYNTH_WIN_URL, zip_path, "fluidsynth")
        _safe_extract_zip(zip_path, target_dir)

    exe, available, version = probe_fluidsynth()
    if not available or not exe:
        raise RuntimeError(
            f"FluidSynth extracted to {target_dir} but probe_fluidsynth() still failed."
        )
    print(f"[fluidsynth] Ready: {exe} ({version})", flush=True)
    return exe


def provision_soundfont(dest: Path = DEFAULT_SOUNDFONT_PATH, *, force: bool = False) -> Path:
    if not force and _is_valid_sf2(dest):
        return dest

    size = _download_file(FLUIDR3_GM_URL, dest, "FluidR3_GM.sf2")
    if not _is_valid_sf2(dest):
        dest.unlink(missing_ok=True)
        raise RuntimeError(f"Downloaded file failed SF2 header validation ({size:,} bytes)")
    if size != FLUIDR3_GM_EXPECTED_BYTES:
        print(
            f"[FluidR3_GM.sf2] Note: downloaded size {size:,} differs from reference {FLUIDR3_GM_EXPECTED_BYTES:,}",
            flush=True,
        )
    print(
        f"[FluidR3_GM.sf2] Ready: {dest} ({size:,} bytes, sha256:{_sha256_prefix(dest)})",
        flush=True,
    )
    return dest


def inspect_status(soundfont_path: Path = DEFAULT_SOUNDFONT_PATH) -> Dict[str, object]:
    from multimodal_gen.fluidsynth_runtime import probe_fluidsynth

    exe, available, version = probe_fluidsynth()
    sf_ok = _is_valid_sf2(soundfont_path)
    return {
        "ready": bool(available and sf_ok),
        "fluidsynth_executable": exe,
        "fluidsynth_available": bool(available),
        "fluidsynth_version": version,
        "soundfont_path": str(soundfont_path) if sf_ok else None,
        "soundfont_bytes": soundfont_path.stat().st_size if sf_ok else 0,
    }


def main(argv: Optional[list[str]] = None) -> int:
    os.environ.setdefault("PYGAME_HIDE_SUPPORT_PROMPT", "1")
    parser = argparse.ArgumentParser(description="Provision local FluidSynth + FluidR3_GM.sf2 for Apollo")
    parser.add_argument("--check-only", action="store_true", help="Report status without downloading")
    parser.add_argument("--force", action="store_true", help="Re-download even if already present")
    parser.add_argument("--fluidsynth-dir", type=Path, default=DEFAULT_FLUIDSYNTH_DIR)
    parser.add_argument("--soundfont-path", type=Path, default=DEFAULT_SOUNDFONT_PATH)
    args = parser.parse_args(argv)

    if not args.check_only:
        provision_fluidsynth(args.fluidsynth_dir, force=args.force)
        provision_soundfont(args.soundfont_path, force=args.force)

    status = inspect_status(args.soundfont_path)
    print(json.dumps(status, indent=2))
    return 0 if status["ready"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
