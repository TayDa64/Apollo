"""
Opt-in 1-click installer & lifecycle manager for Apollo's live ``unkernel``
Wasm Linux Sandbox (Slice 3.5).

Downloads verified upstream release artifacts from ``pithings/unkernel``
(with npm registry fallback for ``unkernel.tgz``) strictly into the user's
local ``sandbox_dir`` (``~/.apollo/sandboxes/`` or ``APOLLO_SANDBOX_DIR``) so
the isolated COOP/COEP ``/sandbox`` origin loads 100% locally with zero
external CDN fetches at runtime.

Verified upstream release (2026-11-29):
- GitHub repo: ``pithings/unkernel``
- Tag: ``v0.3.0-261129-61519ce``
- ``unkernel.tgz`` (6,850,595 bytes): contains ``package/dist/web.mjs``,
  ``package/dist/_chunks/*.mjs``, and ``package/dist/unkernel.wasm`` (13,481,795 bytes)
- ``alpine.erofs`` (4,046,848 bytes, SHA-256 ``22e7226a1025ae2bdac7bc82c3508f037c20f73056fe0c8e8b1ae8c0a93b4095``)
"""

from __future__ import annotations

import hashlib
import io
import json
import os
from pathlib import Path
import shutil
import tarfile
import threading
import time
from typing import Any, Callable, Dict, List, Optional, Tuple
import urllib.error
import urllib.request


UNKERNEL_GITHUB_REPO = "pithings/unkernel"
UNKERNEL_DEFAULT_TAG = "v0.3.0-261129-61519ce"
UNKERNEL_DEFAULT_NPM_VERSION = "0.3.0-261129-61519ce"

UNKERNEL_RELEASES_API_URL = (
    f"https://api.github.com/repos/{UNKERNEL_GITHUB_REPO}/releases/latest"
)
UNKERNEL_NPM_LATEST_URL = "https://registry.npmjs.org/unkernel/latest"

UNKERNEL_DEFAULT_TGZ_URL = (
    f"https://github.com/{UNKERNEL_GITHUB_REPO}/releases/download/"
    f"{UNKERNEL_DEFAULT_TAG}/unkernel.tgz"
)
UNKERNEL_DEFAULT_NPM_TGZ_URL = (
    f"https://registry.npmjs.org/unkernel/-/unkernel-{UNKERNEL_DEFAULT_NPM_VERSION}.tgz"
)
UNKERNEL_DEFAULT_ALPINE_EROFS_URL = (
    f"https://github.com/{UNKERNEL_GITHUB_REPO}/releases/download/"
    f"{UNKERNEL_DEFAULT_TAG}/alpine.erofs"
)
UNKERNEL_DEFAULT_DISTROS_JSON_URL = (
    f"https://github.com/{UNKERNEL_GITHUB_REPO}/releases/download/"
    f"{UNKERNEL_DEFAULT_TAG}/distros.json"
)
UNKERNEL_DEFAULT_ALPINE_SHA256 = (
    "22e7226a1025ae2bdac7bc82c3508f037c20f73056fe0c8e8b1ae8c0a93b4095"
)

_WASM_MAGIC = b"\x00asm"
_USER_AGENT = "Apollo-Studio-Sandbox-Installer/1.0 (+https://github.com/pithings/unkernel)"

# Exact browser-side ES module & kernel members extracted from `unkernel.tgz`.
# Keeps the local footprint lean by skipping Node/CLI/TypeScript/GPU-only blobs.
_TARBALL_EXTRACT_MAP: Dict[str, str] = {
    "package/dist/web.mjs": "web.mjs",
    "package/dist/unkernel.wasm": "unkernel.wasm",
    "package/dist/_chunks/core.mjs": "_chunks/core.mjs",
    "package/dist/_chunks/client.mjs": "_chunks/client.mjs",
    "package/dist/_chunks/rolldown-runtime.mjs": "_chunks/rolldown-runtime.mjs",
    "package/dist/_chunks/vk-host.mjs": "_chunks/vk-host.mjs",
    "package/dist/_chunks/vk-shader.mjs": "_chunks/vk-shader.mjs",
}

_REQUIRED_TARBALL_MEMBERS: Tuple[str, ...] = (
    "package/dist/web.mjs",
    "package/dist/unkernel.wasm",
)

_MANAGED_FILES: Tuple[str, ...] = (
    "web.mjs",
    "unkernel.wasm",
    "alpine.erofs",
    "distros.json",
    "unkernel_manifest.json",
)


def _is_strictly_inside(candidate: Path, root: Path) -> bool:
    try:
        candidate.relative_to(root)
    except ValueError:
        return False
    return candidate != root


def _atomic_write_bytes(target: Path, data: bytes) -> None:
    """Write ``data`` to ``target`` atomically via a sibling ``.tmp`` file."""
    target.parent.mkdir(parents=True, exist_ok=True)
    tmp_path = target.with_name(f".{target.name}.{os.getpid()}.{threading.get_ident()}.tmp")
    try:
        with open(tmp_path, "wb") as handle:
            handle.write(data)
            handle.flush()
            try:
                os.fsync(handle.fileno())
            except OSError:
                pass
        os.replace(tmp_path, target)
    finally:
        if tmp_path.exists():
            try:
                tmp_path.unlink()
            except OSError:
                pass


def is_unkernel_runtime_ready(sandbox_dir: Path) -> bool:
    """Return True when the local browser bundle (``web.mjs`` + ``unkernel.wasm`` + ``alpine.erofs``) is present."""
    root = sandbox_dir.resolve(strict=False)
    if not root.exists() or not root.is_dir():
        return False
    required = (
        root / "web.mjs",
        root / "unkernel.wasm",
        root / "alpine.erofs",
    )
    for item in required:
        try:
            resolved = item.resolve(strict=True)
        except OSError:
            return False
        if not _is_strictly_inside(resolved, root) or not resolved.is_file():
            return False
        try:
            if resolved.stat().st_size <= 0:
                return False
        except OSError:
            return False
    return True


def reset_sandbox_handoff(sandbox_dir: Path) -> Dict[str, Any]:
    """Remove ephemeral files strictly inside ``sandbox_dir / 'handoff'``."""
    root = sandbox_dir.resolve(strict=False)
    handoff_dir = root / "handoff"
    removed = 0
    if handoff_dir.exists() and handoff_dir.is_dir():
        handoff_resolved = handoff_dir.resolve(strict=False)
        if _is_strictly_inside(handoff_resolved, root):
            try:
                entries = list(handoff_resolved.iterdir())
            except OSError:
                entries = []
            for entry in entries:
                try:
                    if entry.is_symlink():
                        entry.unlink()
                        removed += 1
                        continue
                    resolved = entry.resolve(strict=False)
                    if not _is_strictly_inside(resolved, handoff_resolved):
                        continue
                    if resolved.is_file():
                        resolved.unlink()
                        removed += 1
                    elif resolved.is_dir():
                        shutil.rmtree(resolved)
                        removed += 1
                except OSError:
                    continue
    return {"ok": True, "removed": removed, "handoff_dir": str(handoff_dir)}


def uninstall_sandbox_assets(sandbox_dir: Path) -> Dict[str, Any]:
    """Remove managed ``unkernel`` runtime assets from ``sandbox_dir`` safely."""
    root = sandbox_dir.resolve(strict=False)
    removed: List[str] = []
    if not root.exists() or not root.is_dir():
        return {"ok": True, "removed": removed}

    for rel_name in _MANAGED_FILES:
        target = root / rel_name
        try:
            if target.exists() or target.is_symlink():
                resolved = target.resolve(strict=False)
                if target.is_symlink() or _is_strictly_inside(resolved, root):
                    target.unlink()
                    removed.append(rel_name)
        except OSError:
            continue

    chunks_dir = root / "_chunks"
    try:
        if chunks_dir.exists() and chunks_dir.is_dir() and not chunks_dir.is_symlink():
            resolved_chunks = chunks_dir.resolve(strict=False)
            if _is_strictly_inside(resolved_chunks, root):
                shutil.rmtree(resolved_chunks)
                removed.append("_chunks/")
    except OSError:
        pass

    return {"ok": True, "removed": removed}


class SandboxInstaller:
    """
    Thread-safe opt-in background downloader & extractor for ``pithings/unkernel``.

    All network calls flow through ``urlopen_fn`` so unit tests can mock releases
    and tarball extraction deterministically without touching the network.
    """

    def __init__(
        self,
        sandbox_dir: Path,
        *,
        urlopen_fn: Optional[Callable[..., Any]] = None,
        resolve_latest: bool = True,
        verify_sha256: bool = True,
        timeout_seconds: float = 45.0,
    ) -> None:
        self._sandbox_dir = Path(sandbox_dir)
        self._urlopen = urlopen_fn or urllib.request.urlopen
        self._resolve_latest = bool(resolve_latest)
        self._verify_sha256 = bool(verify_sha256)
        self._timeout = max(5.0, float(timeout_seconds))

        self._lock = threading.RLock()
        self._thread: Optional[threading.Thread] = None
        initial_ready = is_unkernel_runtime_ready(self._sandbox_dir)
        self._state: str = "installed" if initial_ready else "idle"
        self._progress_pct: int = 100 if initial_ready else 0
        self._message: str = (
            "unkernel + Alpine Linux installed locally"
            if initial_ready
            else "Not installed (opt-in ~11 MB download)"
        )
        self._bytes_downloaded: int = 0
        self._total_bytes: int = 0
        self._tag: str = UNKERNEL_DEFAULT_TAG
        self._error: str = ""

    @property
    def sandbox_dir(self) -> Path:
        return self._sandbox_dir

    def get_status(self) -> Dict[str, Any]:
        with self._lock:
            runtime_ready = is_unkernel_runtime_ready(self._sandbox_dir)
            if self._state == "idle" and runtime_ready:
                self._state = "installed"
                self._progress_pct = 100
                self._message = "unkernel + Alpine Linux installed locally"
            elif self._state == "installed" and not runtime_ready:
                self._state = "idle"
                self._progress_pct = 0
                self._message = "Not installed (opt-in ~11 MB download)"
            return {
                "state": self._state,
                "progress_pct": int(self._progress_pct),
                "message": self._message,
                "bytes_downloaded": int(self._bytes_downloaded),
                "total_bytes": int(self._total_bytes),
                "tag": self._tag,
                "error": self._error,
                "runtime_ready": runtime_ready,
            }

    def start_install(self, *, force: bool = False) -> Dict[str, Any]:
        """Start the opt-in background download thread (idempotent if already active)."""
        with self._lock:
            if self._state in ("downloading", "extracting"):
                return self.get_status()
            if not force and is_unkernel_runtime_ready(self._sandbox_dir):
                self._state = "installed"
                self._progress_pct = 100
                self._message = "unkernel + Alpine Linux already installed locally"
                self._error = ""
                return self.get_status()

            self._state = "downloading"
            self._progress_pct = 1
            self._message = "Resolving pithings/unkernel release assets..."
            self._bytes_downloaded = 0
            self._total_bytes = 0
            self._error = ""

            worker = threading.Thread(
                target=self._run_install_worker,
                kwargs={"force": force},
                name="ApolloSandboxInstaller",
                daemon=True,
            )
            self._thread = worker
            worker.start()
            return self.get_status()

    def install_sync(self, *, force: bool = False) -> Dict[str, Any]:
        """Run installation synchronously on the caller's thread and return final status."""
        with self._lock:
            if not force and is_unkernel_runtime_ready(self._sandbox_dir):
                self._state = "installed"
                self._progress_pct = 100
                self._message = "unkernel + Alpine Linux already installed locally"
                self._error = ""
                return self.get_status()
            self._state = "downloading"
            self._progress_pct = 1
            self._message = "Resolving pithings/unkernel release assets..."
            self._bytes_downloaded = 0
            self._total_bytes = 0
            self._error = ""
        self._run_install_worker(force=force)
        return self.get_status()

    def wait(self, timeout: Optional[float] = None) -> None:
        with self._lock:
            thread = self._thread
        if thread is not None and thread.is_alive():
            thread.join(timeout=timeout)

    def _set_progress(
        self,
        *,
        state: Optional[str] = None,
        progress_pct: Optional[int] = None,
        message: Optional[str] = None,
        bytes_downloaded: Optional[int] = None,
        total_bytes: Optional[int] = None,
        tag: Optional[str] = None,
        error: Optional[str] = None,
    ) -> None:
        with self._lock:
            if state is not None:
                self._state = state
            if progress_pct is not None:
                self._progress_pct = max(0, min(100, int(progress_pct)))
            if message is not None:
                self._message = message
            if bytes_downloaded is not None:
                self._bytes_downloaded = max(0, int(bytes_downloaded))
            if total_bytes is not None:
                self._total_bytes = max(0, int(total_bytes))
            if tag is not None:
                self._tag = tag
            if error is not None:
                self._error = error

    def _open_url(self, url: str) -> Any:
        req = urllib.request.Request(
            url,
            headers={
                "User-Agent": _USER_AGENT,
                "Accept": "*/*",
            },
            method="GET",
        )
        return self._urlopen(req, timeout=self._timeout)

    def _resolve_release_plan(self) -> Dict[str, Any]:
        """Resolve real upstream ``pithings/unkernel`` asset URLs with safe pinned fallback."""
        plan: Dict[str, Any] = {
            "tag": UNKERNEL_DEFAULT_TAG,
            "tgz_urls": [UNKERNEL_DEFAULT_TGZ_URL, UNKERNEL_DEFAULT_NPM_TGZ_URL],
            "alpine_url": UNKERNEL_DEFAULT_ALPINE_EROFS_URL,
            "distros_url": UNKERNEL_DEFAULT_DISTROS_JSON_URL,
            "alpine_sha256": UNKERNEL_DEFAULT_ALPINE_SHA256,
            "expected_total_bytes": 6_850_595 + 4_046_848,
        }
        if not self._resolve_latest:
            return plan

        try:
            with self._open_url(UNKERNEL_RELEASES_API_URL) as resp:
                raw = resp.read().decode("utf-8", errors="replace")
            release = json.loads(raw)
            if not isinstance(release, dict):
                return plan
            tag = str(release.get("tag_name") or "").strip()
            assets = release.get("assets")
            if not tag or not isinstance(assets, list):
                return plan

            asset_map: Dict[str, Tuple[str, int]] = {}
            for item in assets:
                if not isinstance(item, dict):
                    continue
                name = str(item.get("name") or "").strip()
                dl_url = str(item.get("browser_download_url") or "").strip()
                size = int(item.get("size") or 0)
                if name and dl_url:
                    asset_map[name] = (dl_url, size)

            if "unkernel.tgz" in asset_map and "alpine.erofs" in asset_map:
                tgz_url, tgz_size = asset_map["unkernel.tgz"]
                alpine_url, alpine_size = asset_map["alpine.erofs"]
                npm_ver = tag[1:] if tag.startswith("v") else tag
                npm_fallback = f"https://registry.npmjs.org/unkernel/-/unkernel-{npm_ver}.tgz"
                plan["tag"] = tag
                plan["tgz_urls"] = [tgz_url, npm_fallback]
                plan["alpine_url"] = alpine_url
                plan["expected_total_bytes"] = max(1, tgz_size + alpine_size)
                if "distros.json" in asset_map:
                    plan["distros_url"] = asset_map["distros.json"][0]
                if tag != UNKERNEL_DEFAULT_TAG:
                    plan["alpine_sha256"] = ""
        except Exception:
            # Offline / rate-limited GitHub API -> keep verified pinned URLs
            pass

        # Best-effort fetch distros.json for up-to-date alpine.erofs SHA-256
        distros_url = str(plan.get("distros_url") or "").strip()
        if distros_url:
            try:
                with self._open_url(distros_url) as resp:
                    distros_raw = resp.read().decode("utf-8", errors="replace")
                distros_obj = json.loads(distros_raw)
                if isinstance(distros_obj, dict) and isinstance(distros_obj.get("distros"), list):
                    for d in distros_obj["distros"]:
                        if isinstance(d, dict) and str(d.get("name", "")).lower() == "alpine":
                            sha = str(d.get("sha256") or "").strip().lower()
                            if len(sha) == 64:
                                plan["alpine_sha256"] = sha
                            break
            except Exception:
                pass

        return plan

    def _download_bytes(
        self,
        url: str,
        *,
        label: str,
        base_downloaded: int,
        expected_total: int,
        pct_start: int,
        pct_end: int,
    ) -> bytes:
        buf = bytearray()
        with self._open_url(url) as resp:
            content_len = 0
            headers = getattr(resp, "headers", None)
            if headers is not None:
                raw_cl = headers.get("Content-Length")
                if raw_cl:
                    try:
                        content_len = max(0, int(raw_cl))
                    except ValueError:
                        content_len = 0

            effective_total = max(expected_total, base_downloaded + content_len, 1)
            self._set_progress(
                state="downloading",
                message=f"Downloading {label}...",
                bytes_downloaded=base_downloaded,
                total_bytes=effective_total,
                progress_pct=pct_start,
            )

            while True:
                chunk = resp.read(65536)
                if not chunk:
                    break
                buf.extend(chunk)
                cur = base_downloaded + len(buf)
                denom = content_len if content_len > 0 else max(len(buf), 1)
                frac = min(1.0, len(buf) / float(denom))
                pct = pct_start + int(round((pct_end - pct_start) * frac))
                self._set_progress(
                    state="downloading",
                    progress_pct=pct,
                    bytes_downloaded=cur,
                    total_bytes=max(effective_total, cur),
                    message=f"Downloading {label} ({round(len(buf) / (1024 * 1024), 1)} MB)...",
                )
        return bytes(buf)

    def _extract_unkernel_tarball(self, tgz_bytes: bytes, dest_root: Path) -> List[str]:
        """Safely extract browser-only ES modules & ``unkernel.wasm`` atomically."""
        extracted: List[str] = []
        found_members: Dict[str, bytes] = {}
        try:
            with tarfile.open(fileobj=io.BytesIO(tgz_bytes), mode="r:gz") as tf:
                for member in tf.getmembers():
                    if not member.isfile():
                        continue
                    norm_name = member.name.lstrip("./")
                    if norm_name in _TARBALL_EXTRACT_MAP:
                        stream = tf.extractfile(member)
                        if stream is None:
                            continue
                        found_members[norm_name] = stream.read()
        except (tarfile.TarError, EOFError, OSError) as exc:
            raise ValueError(f"Invalid unkernel.tgz archive: {exc}") from exc

        for req in _REQUIRED_TARBALL_MEMBERS:
            if req not in found_members or not found_members[req]:
                raise ValueError(f"unkernel.tgz missing required asset '{req}'")

        wasm_bytes = found_members["package/dist/unkernel.wasm"]
        if len(wasm_bytes) < 8 or not wasm_bytes.startswith(_WASM_MAGIC):
            raise ValueError("unkernel.wasm failed WebAssembly magic header check (\\x00asm)")

        web_js_bytes = found_members["package/dist/web.mjs"]
        try:
            web_js_text = web_js_bytes.decode("utf-8")
        except UnicodeDecodeError as exc:
            raise ValueError("web.mjs is not valid UTF-8 JavaScript") from exc
        if len(web_js_text.strip()) < 8:
            raise ValueError("web.mjs appears empty or truncated")

        root_resolved = dest_root.resolve(strict=False)
        for member_name, payload in found_members.items():
            rel_out = _TARBALL_EXTRACT_MAP[member_name]
            out_path = (root_resolved / rel_out).resolve(strict=False)
            if not _is_strictly_inside(out_path, root_resolved):
                raise ValueError(f"Blocked unsafe extraction target: {rel_out}")
            _atomic_write_bytes(out_path, payload)
            extracted.append(rel_out)

        return sorted(extracted)

    def _run_install_worker(self, *, force: bool = False) -> None:
        del force
        t0 = time.monotonic()
        try:
            self._sandbox_dir.mkdir(parents=True, exist_ok=True)
            plan = self._resolve_release_plan()
            tag = str(plan["tag"])
            expected_total = int(plan["expected_total_bytes"])
            self._set_progress(
                state="downloading",
                tag=tag,
                progress_pct=3,
                total_bytes=expected_total,
                message=f"Downloading unkernel {tag} runtime...",
            )

            # 1. Download unkernel.tgz (GitHub Release primary, npm tarball fallback)
            tgz_bytes: Optional[bytes] = None
            last_err: Optional[Exception] = None
            for url in plan["tgz_urls"]:
                try:
                    tgz_bytes = self._download_bytes(
                        str(url),
                        label="unkernel.tgz",
                        base_downloaded=0,
                        expected_total=expected_total,
                        pct_start=5,
                        pct_end=55,
                    )
                    if tgz_bytes:
                        break
                except Exception as exc:
                    last_err = exc
                    continue
            if not tgz_bytes:
                raise RuntimeError(
                    f"Failed to download unkernel.tgz ({last_err or 'empty response'})"
                )

            # 2. Download alpine.erofs
            alpine_bytes = self._download_bytes(
                str(plan["alpine_url"]),
                label="alpine.erofs",
                base_downloaded=len(tgz_bytes),
                expected_total=max(expected_total, len(tgz_bytes)),
                pct_start=56,
                pct_end=90,
            )
            if len(alpine_bytes) < 16:
                raise ValueError("alpine.erofs download appears empty or truncated")

            expected_sha = str(plan.get("alpine_sha256") or "").strip().lower()
            actual_sha = hashlib.sha256(alpine_bytes).hexdigest().lower()
            if self._verify_sha256 and expected_sha and actual_sha != expected_sha:
                raise ValueError(
                    f"alpine.erofs SHA-256 mismatch (expected {expected_sha[:12]}..., got {actual_sha[:12]}...)"
                )

            # 3. Extract & atomically install assets
            self._set_progress(
                state="extracting",
                progress_pct=92,
                message="Extracting unkernel WebAssembly runtime & Alpine rootfs...",
            )
            extracted = self._extract_unkernel_tarball(tgz_bytes, self._sandbox_dir)
            alpine_target = self._sandbox_dir / "alpine.erofs"
            _atomic_write_bytes(alpine_target, alpine_bytes)

            manifest = {
                "repo": UNKERNEL_GITHUB_REPO,
                "tag": tag,
                "installed_at": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
                "alpine_erofs_sha256": actual_sha,
                "alpine_erofs_bytes": len(alpine_bytes),
                "extracted_files": extracted + ["alpine.erofs"],
            }
            _atomic_write_bytes(
                self._sandbox_dir / "unkernel_manifest.json",
                json.dumps(manifest, indent=2).encode("utf-8"),
            )

            elapsed_s = round(time.monotonic() - t0, 1)
            total_dl = len(tgz_bytes) + len(alpine_bytes)
            self._set_progress(
                state="installed",
                progress_pct=100,
                bytes_downloaded=total_dl,
                total_bytes=total_dl,
                message=f"Installed unkernel {tag} + Alpine Linux ({elapsed_s}s)",
                error="",
            )
        except urllib.error.HTTPError as exc:
            hint = "GitHub rate-limited (HTTP 403/429)" if exc.code in (403, 429) else f"HTTP {exc.code}"
            self._set_progress(
                state="error",
                message=f"Install failed ({hint}). Check internet connection or retry later.",
                error=f"{hint}: {exc.reason}",
            )
        except (urllib.error.URLError, TimeoutError, OSError) as exc:
            self._set_progress(
                state="error",
                message="Install failed (offline or network unreachable). Apollo Sandbox stays ready offline.",
                error=str(exc)[:240],
            )
        except Exception as exc:
            self._set_progress(
                state="error",
                message=f"Install failed: {str(exc)[:180]}",
                error=str(exc)[:240],
            )
