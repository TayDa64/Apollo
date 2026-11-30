"""
Local Studio Docs & Isolated COOP/COEP Live ``unkernel`` Wasm Linux Sandbox Host
(Slice 3 + Slice 3.5).

Runs TWO strictly isolated localhost HTTP servers bound to ``127.0.0.1`` using
only Python's standard library (``http.server.ThreadingHTTPServer``):

1. **Docs Origin** (``http://127.0.0.1:<docs_port>``):
   - Serves ``/docs`` (offline-first dark-themed Apollo Quick Reference & Workflow Guide)
   - Serves ``/health`` (``{"status": "ok"}``)
   - Intentionally omits COOP/COEP headers so normal links & embeds work freely.

2. **Isolated COOP/COEP Sandbox Origin** (``http://127.0.0.1:<sandbox_port>``):
   - Strictly separate port/origin from Docs (``docs_port != sandbox_port``).
   - EVERY response sets:
       * ``Cross-Origin-Opener-Policy: same-origin``
       * ``Cross-Origin-Embedder-Policy: require-corp``
       * ``Cross-Origin-Resource-Policy: same-origin``
       * ``Cache-Control: no-store``
   - Serves ``/sandbox`` (Apollo-themed Split Studio Sandbox hosting live
     ``unkernel`` Wasm Linux, terminal, 4 studio script templates, Handoff Dock,
     and bidirectional ``window.ApolloSandboxBridge``).
   - Serves ``GET /sandbox/status`` (manifest, installer progress, handoff files,
     templates, and default offline / ephemeral flags).
   - Serves ``POST /sandbox/install`` (opt-in 1-click ``pithings/unkernel`` installer).
   - Serves ``POST /sandbox/reset`` (clears ephemeral ``handoff/`` temp files).
   - Serves ``POST /sandbox/handoff`` (strictly validated MIDI ``MThd`` and WAV
     ``RIFF....WAVE`` persistence inside ``sandbox_dir/handoff`` <= 16 MB).
   - Serves ``GET`` / ``HEAD`` ``/sandbox/assets/<filename>`` with RFC 9110 HTTP
     ``Range:`` support (``Accept-Ranges: bytes``, ``206 Partial Content``,
     ``Content-Range``, ``416 Range Not Satisfiable``) and strict ``Path.resolve()``
     containment checks.
"""

from __future__ import annotations

import base64
import binascii
from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import mimetypes
import os
from pathlib import Path
import re
import threading
from typing import Any, Callable, Dict, List, Optional, Tuple
import urllib.parse

from .contracts import AGENT_RUNTIME_SCHEMA_VERSION
from .sandbox_installer import (
    SandboxInstaller,
    is_unkernel_runtime_ready,
    reset_sandbox_handoff,
)

DEFAULT_BROWSER_HOST = "127.0.0.1"
DEFAULT_DOCS_PORT = 18421
DEFAULT_SANDBOX_PORT = 18422

COOP_HEADER_VALUE = "same-origin"
COEP_HEADER_VALUE = "require-corp"
CORP_HEADER_VALUE = "same-origin"
NO_STORE_HEADER_VALUE = "no-store"

MAX_HANDOFF_BYTES = 16 * 1024 * 1024  # 16 MiB binary ceiling
_MAX_HANDOFF_JSON_BODY_BYTES = 24 * 1024 * 1024  # Base64 overhead ceiling
_STREAM_CHUNK_BYTES = 65536

_UNKERNEL_ASSET_SUFFIXES = (".wasm", ".img", ".erofs")

_CUSTOM_MIME_TYPES: Dict[str, str] = {
    ".wasm": "application/wasm",
    ".js": "application/javascript; charset=utf-8",
    ".mjs": "application/javascript; charset=utf-8",
    ".json": "application/json; charset=utf-8",
    ".html": "text/html; charset=utf-8",
    ".css": "text/css; charset=utf-8",
    ".img": "application/octet-stream",
    ".erofs": "application/octet-stream",
    ".bin": "application/octet-stream",
    ".mid": "audio/midi",
    ".midi": "audio/midi",
    ".wav": "audio/wav",
}

_MIDI_MAGIC = b"MThd"
_RIFF_MAGIC = b"RIFF"
_WAVE_MAGIC = b"WAVE"
_SAFE_STEM_RE = re.compile(r"[^A-Za-z0-9._-]+")


DEFAULT_SANDBOX_TEMPLATES: List[Dict[str, Any]] = [
    {
        "id": "euclidean_rhythm_midi",
        "title": "Euclidean Rhythm MIDI",
        "description": "Generate an E(5,16) polyrhythm pattern and write a valid Standard MIDI File into /mnt/handoff/euclidean_rhythm.mid.",
        "network": "offline",
        "timeout_s": 15,
        "script": (
            "sh -c 'mkdir -p /mnt/handoff; "
            "awk \"BEGIN { k=5; n=16; printf \\\"Euclidean E(%d,%d): \\\", k, n; "
            "for(i=0;i<n;i++){ hit=(int((i*k)/n)!=int(((i+1)*k)/n)); printf \\\"%s \\\", hit?\\\"x\\\":\\\".\\\" } printf \\\"\\\\n\\\" }\"; "
            "printf \"MThd\\000\\000\\000\\006\\000\\000\\000\\001\\001\\340MTrk\\000\\000\\000\\034"
            "\\000\\220\\044\\144\\160\\200\\044\\000\\000\\220\\044\\120\\160\\200\\044\\000"
            "\\000\\220\\044\\144\\160\\200\\044\\000\\000\\377\\057\\000\" > /mnt/handoff/euclidean_rhythm.mid; "
            "ls -lh /mnt/handoff/euclidean_rhythm.mid'"
        ),
    },
    {
        "id": "chord_voicing_scale_math",
        "title": "Chord Voicing & Scale Math",
        "description": "Compute MIDI note numbers & Hz frequencies for Tezeta pentatonic and Jazz min9/maj7 voicings.",
        "network": "offline",
        "timeout_s": 15,
        "script": (
            "awk 'BEGIN { "
            "split(\"C C# D D# E F F# G G# A A# B\", nn, \" \"); "
            "print \"=== A Tezeta Minor Pentatonic (A3=57) ===\"; "
            "split(\"0 2 3 7 8 12\", tz, \" \"); "
            "for(i=1;i<=6;i++){ m=57+tz[i]; f=440*(2^((m-69)/12)); printf \"  MIDI %d (%s%d) = %.2f Hz\\n\", m, nn[(m%12)+1], int(m/12)-1, f } "
            "print \"=== Dm9 Jazz Voicing (D3 F3 A3 C4 E4) ===\"; "
            "split(\"50 53 57 60 64\", ch, \" \"); "
            "for(i=1;i<=5;i++){ m=ch[i]; f=440*(2^((m-69)/12)); printf \"  MIDI %d (%s%d) = %.2f Hz\\n\", m, nn[(m%12)+1], int(m/12)-1, f } "
            "}'"
        ),
    },
    {
        "id": "tempo_delay_calc",
        "title": "Tempo / Delay Calc",
        "description": "Compute quarter, 8th, dotted-8th, triplet, and 16th delay & pre-delay timings in ms/Hz across studio tempos.",
        "network": "offline",
        "timeout_s": 15,
        "script": (
            "awk 'BEGIN { "
            "printf \"%-6s %8s %8s %9s %8s %8s\\n\", \"BPM\", \"1/4 ms\", \"1/8 ms\", \"1/8D ms\", \"1/8T ms\", \"1/16 ms\"; "
            "split(\"84 92 104 120 140\", bpms, \" \"); "
            "for(i=1;i<=5;i++){ b=bpms[i]; q=60000/b; printf \"%-6d %8.1f %8.1f %9.1f %8.1f %8.1f\\n\", b, q, q/2, q*0.75, q/3, q/4 } "
            "}'"
        ),
    },
    {
        "id": "linux_wasm_diagnostics",
        "title": "Linux & Wasm Diagnostics",
        "description": "Inspect real Linux 7.x kernel version, CPU/RAM, /mnt/handoff mount, and confirm offline net=0 isolation.",
        "network": "offline",
        "timeout_s": 15,
        "script": (
            "sh -c 'echo \"=== Kernel ===\"; uname -a; "
            "echo \"=== Distro ===\"; cat /etc/os-release 2>/dev/null | head -n 4; "
            "echo \"=== Memory ===\"; free -m 2>/dev/null || head -n 3 /proc/meminfo; "
            "echo \"=== Handoff Mount ===\"; ls -la /mnt/handoff 2>/dev/null || echo \"(not mounted)\"; "
            "echo \"=== Network Isolation (net=0) ===\"; ip -br addr 2>/dev/null || cat /proc/net/dev'"
        ),
    },
]


def resolve_sandbox_dir(sandbox_dir: Optional[str | Path] = None) -> Path:
    """Resolve the local unkernel/Wasm sandbox assets directory."""
    if sandbox_dir is not None and str(sandbox_dir).strip():
        return Path(sandbox_dir).expanduser()
    env_dir = os.environ.get("APOLLO_SANDBOX_DIR", "").strip()
    if env_dir:
        return Path(env_dir).expanduser()
    return Path.home() / ".apollo" / "sandboxes"


def default_browser_bookmarks(docs_url: str) -> List[Dict[str, str]]:
    """Return the frozen Slice 3 default Studio Browser bookmarks."""
    return [
        {"label": "YouTube", "url": "https://www.youtube.com"},
        {"label": "Splice", "url": "https://splice.com/sounds"},
        {"label": "Freesound", "url": "https://freesound.org"},
        {"label": "Apollo Docs", "url": docs_url},
    ]


def _is_strictly_inside(candidate: Path, root: Path) -> bool:
    """Return True iff ``candidate`` is strictly contained within ``root``."""
    try:
        candidate.relative_to(root)
    except ValueError:
        return False
    return candidate != root


def scan_sandbox_assets(sandbox_dir: Path) -> Tuple[bool, List[Dict[str, Any]]]:
    """
    Scan ``sandbox_dir`` for local sandbox assets without following escaping symlinks.

    Returns ``(unkernel_installed, assets)`` where each asset entry is
    ``{"name": str, "size_mb": float}``.
    """
    root_resolved = sandbox_dir.resolve(strict=False)
    if not root_resolved.exists() or not root_resolved.is_dir():
        return False, []

    assets: List[Dict[str, Any]] = []
    unkernel_installed = False

    try:
        entries = sorted(root_resolved.iterdir(), key=lambda p: p.name.lower())
    except OSError:
        return False, []

    for entry in entries:
        if entry.name.startswith("."):
            continue
        try:
            resolved = entry.resolve(strict=True)
        except OSError:
            continue
        if not _is_strictly_inside(resolved, root_resolved):
            continue
        if not resolved.is_file():
            continue
        try:
            size_bytes = resolved.stat().st_size
        except OSError:
            continue

        size_mb = round(size_bytes / (1024.0 * 1024.0), 4)
        assets.append({"name": entry.name, "size_mb": size_mb})

        lower_name = entry.name.lower()
        if any(lower_name.endswith(suffix) for suffix in _UNKERNEL_ASSET_SUFFIXES):
            unkernel_installed = True

    return unkernel_installed, assets


def scan_sandbox_handoff_files(sandbox_dir: Path) -> List[Dict[str, Any]]:
    """List validated `.mid` / `.wav` files strictly inside ``sandbox_dir / 'handoff'``."""
    root_resolved = sandbox_dir.resolve(strict=False)
    handoff_dir = root_resolved / "handoff"
    if not handoff_dir.exists() or not handoff_dir.is_dir():
        return []
    handoff_resolved = handoff_dir.resolve(strict=False)
    if not _is_strictly_inside(handoff_resolved, root_resolved):
        return []

    out: List[Dict[str, Any]] = []
    try:
        entries = sorted(handoff_resolved.iterdir(), key=lambda p: p.name.lower())
    except OSError:
        return []

    for entry in entries:
        if entry.name.startswith("."):
            continue
        try:
            resolved = entry.resolve(strict=True)
        except OSError:
            continue
        if not _is_strictly_inside(resolved, handoff_resolved) or not resolved.is_file():
            continue
        ext = resolved.suffix.lower()
        if ext not in (".mid", ".wav"):
            continue
        try:
            size_bytes = resolved.stat().st_size
        except OSError:
            continue
        out.append(
            {
                "name": entry.name,
                "kind": "midi" if ext == ".mid" else "wav",
                "path": str(resolved),
                "size_bytes": int(size_bytes),
            }
        )
    return out


def validate_and_save_handoff(
    sandbox_dir: Path,
    kind: str,
    filename: str,
    data_base64: str,
) -> Tuple[int, Dict[str, Any]]:
    """
    Validate and atomically save a MIDI or WAV handoff artifact strictly inside
    ``sandbox_dir / 'handoff'``.

    Enforces:
    - ``kind`` in ``("midi", "wav")``
    - Strict filename containment (rejects ``..``, ``/``, ``\\``, ``:``, NUL bytes)
    - Base64 payload <= 16 MB and non-empty
    - Strict magic bytes: ``b"MThd"`` (>= 14 bytes) for MIDI; ``b"RIFF"....b"WAVE"`` (>= 12 bytes) for WAV
    """
    norm_kind = str(kind or "").strip().lower()
    if norm_kind not in ("midi", "wav"):
        return HTTPStatus.BAD_REQUEST, {"ok": False, "error": "invalid_kind"}

    raw_name = str(filename or "").strip()
    if not raw_name:
        return HTTPStatus.BAD_REQUEST, {"ok": False, "error": "missing_filename"}
    if (
        "\x00" in raw_name
        or "/" in raw_name
        or "\\" in raw_name
        or ":" in raw_name
        or ".." in raw_name
        or raw_name.startswith(".")
    ):
        return HTTPStatus.BAD_REQUEST, {"ok": False, "error": "invalid_filename"}

    stem = Path(raw_name).stem
    safe_stem = _SAFE_STEM_RE.sub("_", stem).strip("._-")[:80]
    if not safe_stem:
        return HTTPStatus.BAD_REQUEST, {"ok": False, "error": "invalid_filename"}

    expected_ext = ".mid" if norm_kind == "midi" else ".wav"
    safe_filename = f"{safe_stem}{expected_ext}"

    if not isinstance(data_base64, str) or not data_base64.strip():
        return HTTPStatus.BAD_REQUEST, {"ok": False, "error": "empty_payload"}

    cleaned_b64 = re.sub(r"\s+", "", data_base64)
    # Quick upper-bound check before allocating decoded buffer
    if len(cleaned_b64) > ((MAX_HANDOFF_BYTES * 4) // 3) + 16:
        return HTTPStatus.REQUEST_ENTITY_TOO_LARGE, {"ok": False, "error": "payload_too_large"}

    try:
        raw_bytes = base64.b64decode(cleaned_b64, validate=True)
    except (binascii.Error, ValueError):
        return HTTPStatus.BAD_REQUEST, {"ok": False, "error": "invalid_base64"}

    if not raw_bytes:
        return HTTPStatus.BAD_REQUEST, {"ok": False, "error": "empty_payload"}
    if len(raw_bytes) > MAX_HANDOFF_BYTES:
        return HTTPStatus.REQUEST_ENTITY_TOO_LARGE, {"ok": False, "error": "payload_too_large"}

    if norm_kind == "midi":
        if len(raw_bytes) < 14 or raw_bytes[:4] != _MIDI_MAGIC:
            return HTTPStatus.BAD_REQUEST, {"ok": False, "error": "invalid_midi_magic"}
    else:
        if len(raw_bytes) < 12 or raw_bytes[:4] != _RIFF_MAGIC or raw_bytes[8:12] != _WAVE_MAGIC:
            return HTTPStatus.BAD_REQUEST, {"ok": False, "error": "invalid_wav_magic"}

    root_resolved = sandbox_dir.resolve(strict=False)
    handoff_dir = root_resolved / "handoff"
    handoff_dir.mkdir(parents=True, exist_ok=True)
    handoff_resolved = handoff_dir.resolve(strict=True)
    if not _is_strictly_inside(handoff_resolved, root_resolved):
        return HTTPStatus.FORBIDDEN, {"ok": False, "error": "forbidden"}

    target = (handoff_resolved / safe_filename).resolve(strict=False)
    if not _is_strictly_inside(target, handoff_resolved):
        return HTTPStatus.FORBIDDEN, {"ok": False, "error": "forbidden"}

    tmp_path = target.with_name(f".{safe_filename}.{os.getpid()}.{threading.get_ident()}.tmp")
    try:
        with open(tmp_path, "wb") as handle:
            handle.write(raw_bytes)
            handle.flush()
        os.replace(tmp_path, target)
    except OSError as exc:
        if tmp_path.exists():
            try:
                tmp_path.unlink()
            except OSError:
                pass
        return HTTPStatus.INTERNAL_SERVER_ERROR, {"ok": False, "error": f"write_failed: {exc}"}

    return HTTPStatus.OK, {
        "ok": True,
        "kind": norm_kind,
        "path": str(target.resolve(strict=False)),
        "filename": safe_filename,
        "size_bytes": len(raw_bytes),
    }


def parse_http_byte_range(
    range_header: str,
    total_size: int,
) -> Tuple[Optional[Tuple[int, int]], bool]:
    """
    Parse an RFC 9110 single byte-range ``Range: bytes=...`` header.

    Returns ``((start, end), True)`` when satisfiable (inclusive byte indices),
    or ``(None, False)`` when invalid/unsatisfiable (caller must emit HTTP 416).
    """
    raw = str(range_header or "").strip()
    if not raw.lower().startswith("bytes="):
        return None, False

    spec = raw[6:].strip()
    if not spec or "," in spec or "-" not in spec:
        return None, False
    if total_size <= 0:
        return None, False

    start_s, end_s = spec.split("-", 1)
    start_s = start_s.strip()
    end_s = end_s.strip()

    if not start_s and not end_s:
        return None, False

    # Suffix range: bytes=-N (last N bytes)
    if not start_s:
        if not end_s.isdigit():
            return None, False
        suffix = int(end_s)
        if suffix <= 0:
            return None, False
        start = max(0, total_size - suffix)
        end = total_size - 1
        return (start, end), True

    if not start_s.isdigit():
        return None, False
    start = int(start_s)
    if start >= total_size:
        return None, False

    if not end_s:
        return (start, total_size - 1), True

    if not end_s.isdigit():
        return None, False
    end = int(end_s)
    if end < start:
        return None, False

    return (start, min(end, total_size - 1)), True


def _resolve_safe_asset_path(sandbox_dir: Path, raw_rel_path: str) -> Tuple[Optional[Path], int]:
    """
    Validate and resolve a requested ``/sandbox/assets/<path>`` subpath.

    Returns ``(resolved_path, http_status)`` where ``http_status`` is ``200`` on
    success or ``403`` / ``404`` when blocked or missing.
    """
    decoded = urllib.parse.unquote(raw_rel_path)
    if not decoded or "\x00" in decoded:
        return None, HTTPStatus.FORBIDDEN

    # Block absolute paths, Windows drive letters / alternate streams, backslashes,
    # and any dot-segment traversal before touching the filesystem.
    if decoded.startswith("/") or decoded.startswith("\\") or ":" in decoded or "\\" in decoded:
        return None, HTTPStatus.FORBIDDEN

    parts = decoded.split("/")
    if any(part in ("", ".", "..") for part in parts):
        return None, HTTPStatus.FORBIDDEN

    root_resolved = sandbox_dir.resolve(strict=False)
    candidate = root_resolved.joinpath(*parts)

    # Check lexical/symlink resolution strictly inside sandbox_dir
    try:
        resolved = candidate.resolve(strict=False)
    except OSError:
        return None, HTTPStatus.FORBIDDEN

    if not _is_strictly_inside(resolved, root_resolved):
        return None, HTTPStatus.FORBIDDEN

    if not resolved.exists() or not resolved.is_file():
        return None, HTTPStatus.NOT_FOUND

    # Re-verify strict symlink resolution on existing file
    try:
        strict_resolved = candidate.resolve(strict=True)
    except OSError:
        return None, HTTPStatus.NOT_FOUND

    if not _is_strictly_inside(strict_resolved, root_resolved) or not strict_resolved.is_file():
        return None, HTTPStatus.FORBIDDEN

    return strict_resolved, HTTPStatus.OK


def _guess_asset_mime(path: Path) -> str:
    ext = path.suffix.lower()
    if ext in _CUSTOM_MIME_TYPES:
        return _CUSTOM_MIME_TYPES[ext]
    guessed, _ = mimetypes.guess_type(str(path))
    return guessed or "application/octet-stream"


def render_docs_html() -> str:
    """Return offline-first dark-themed Apollo Quick Reference & Workflow Guide HTML."""
    return r"""<!DOCTYPE html>
<html lang="en">
<head>
  <meta charset="utf-8" />
  <meta name="viewport" content="width=device-width, initial-scale=1" />
  <title>Apollo Studio Quick Reference &amp; Workflow Guide</title>
  <style>
    :root {
      --bg: #0d1117;
      --surface: #161b22;
      --surface-alt: #1c222b;
      --border: #30363d;
      --text: #e6edf3;
      --muted: #8b949e;
      --accent: #58a6ff;
      --green: #3fb950;
      --purple: #bc8cff;
      --amber: #d29922;
    }
    * { box-sizing: border-box; }
    body {
      margin: 0;
      padding: 24px 28px 48px;
      background: var(--bg);
      color: var(--text);
      font-family: "Segoe UI", -apple-system, BlinkMacSystemFont, Roboto, Helvetica, Arial, sans-serif;
      line-height: 1.55;
    }
    header {
      max-width: 1080px;
      margin: 0 auto 24px;
      padding: 20px 24px;
      background: linear-gradient(135deg, #161b22 0%, #141d2e 100%);
      border: 1px solid var(--border);
      border-radius: 12px;
    }
    header h1 {
      margin: 0 0 6px;
      font-size: 24px;
      letter-spacing: 0.2px;
    }
    header p {
      margin: 0;
      color: var(--muted);
      font-size: 14px;
    }
    nav {
      max-width: 1080px;
      margin: 0 auto 22px;
      display: flex;
      flex-wrap: wrap;
      gap: 8px;
    }
    nav a {
      color: var(--accent);
      text-decoration: none;
      background: var(--surface);
      border: 1px solid var(--border);
      border-radius: 999px;
      padding: 5px 12px;
      font-size: 12.5px;
      font-weight: 600;
    }
    nav a:hover {
      background: var(--surface-alt);
      border-color: var(--accent);
    }
    main {
      max-width: 1080px;
      margin: 0 auto;
      display: grid;
      grid-template-columns: repeat(auto-fit, minmax(310px, 1fr));
      gap: 16px;
    }
    section {
      background: var(--surface);
      border: 1px solid var(--border);
      border-radius: 12px;
      padding: 18px 20px;
    }
    h2 {
      margin: 0 0 10px;
      font-size: 16px;
      color: var(--accent);
      display: flex;
      align-items: center;
      gap: 8px;
    }
    ul {
      margin: 0;
      padding-left: 18px;
      font-size: 13.5px;
      color: var(--text);
    }
    li { margin-bottom: 7px; }
    code {
      background: var(--surface-alt);
      border: 1px solid var(--border);
      border-radius: 5px;
      padding: 1px 6px;
      font-family: Consolas, "Cascadia Code", monospace;
      font-size: 12px;
      color: var(--purple);
    }
    .badge {
      display: inline-block;
      padding: 2px 8px;
      border-radius: 999px;
      font-size: 11px;
      font-weight: 600;
      margin-right: 4px;
      border: 1px solid var(--border);
    }
    .b-ask { color: var(--amber); border-color: rgba(210,153,34,0.45); background: rgba(210,153,34,0.12); }
    .b-one { color: var(--accent); border-color: rgba(88,166,255,0.45); background: rgba(88,166,255,0.12); }
    .b-auto { color: var(--green); border-color: rgba(63,185,80,0.45); background: rgba(63,185,80,0.12); }
    footer {
      max-width: 1080px;
      margin: 26px auto 0;
      color: var(--muted);
      font-size: 12px;
      text-align: center;
    }
  </style>
</head>
<body>
  <header>
    <h1>Apollo Studio Quick Reference &amp; Workflow Guide</h1>
    <p>Offline-first local documentation served directly from Apollo on <code>127.0.0.1</code> — zero cloud requirement.</p>
  </header>

  <nav>
    <a href="#chat-agent">Chat Agent</a>
    <a href="#agency-modes">Agency Modes</a>
    <a href="#daw-tools">DAW Tools</a>
    <a href="#sampler">Live Sampler</a>
    <a href="#audio-tracks">Audio Tracks</a>
    <a href="#browser-bridges">Browser Bridges</a>
  </nav>

  <main>
    <section id="chat-agent">
      <h2>1. Producer Chat Agent</h2>
      <ul>
        <li>Switch seamlessly between <strong>Apollo Local</strong> (offline / Gemma 4 GGUF), <strong>ACP CLI subscriptions</strong> (Antigravity <code>agy</code>, Gemini CLI, Claude Code, Codex), and <strong>BYOK HTTP</strong> providers.</li>
        <li>Live token streaming, tool-call pills, persistent <code>.mmg</code> threads, and inspectable progressive learning memory.</li>
        <li>Session Context chip attaches current BPM, key, genre, track list, FX state, and active browser URL when enabled.</li>
      </ul>
    </section>

    <section id="agency-modes">
      <h2>2. Agency Modes</h2>
      <ul>
        <li><span class="badge b-ask">Ask</span> Review every suggested generation or DAW edit card before applying.</li>
        <li><span class="badge b-one">1-Click</span> Safe read tools run automatically; studio edits appear as 1-click confirmation cards.</li>
        <li><span class="badge b-auto">Auto</span> Safe non-destructive DAW tools execute directly into the project with a single atomic <code>Ctrl+Z</code> undo point.</li>
      </ul>
    </section>

    <section id="daw-tools">
      <h2>3. DAW Direct Tools</h2>
      <ul>
        <li><strong>Transport &amp; Arrangement:</strong> set BPM, key, genre, bar length, and mastering preset.</li>
        <li><strong>Mixer &amp; FX:</strong> adjust track volume (dB or relative), pan, stereo width, mute/solo, and toggle/tune bus FX parameters.</li>
        <li><strong>Safe MIDI Edits &amp; Sandbox:</strong> transpose notes, scale velocities, quantize tracks, or run offline Wasm Linux scripts via <code>sandbox_exec</code>.</li>
      </ul>
    </section>

    <section id="sampler">
      <h2>4. Live Sampler &amp; MPC Pads</h2>
      <ul>
        <li>Capture audio from local files, live inputs, or reference URLs directly into the <strong>Live Sampler</strong> chop view.</li>
        <li>Auto-slice transients, audition chops across 16 velocity-sensitive pads, and drag/render chops straight into the arrangement.</li>
      </ul>
    </section>

    <section id="audio-tracks">
      <h2>5. Audio Tracks &amp; Vocal FX</h2>
      <ul>
        <li>Record multi-track vocals or live hardware via low-latency <strong>WASAPI / ASIO</strong> I/O with independent monitoring.</li>
        <li>Shape tracks with per-channel EQ, Compressor, Delay, Reverb, and Limiter chains, then bounce full mixdowns.</li>
      </ul>
    </section>

    <section id="browser-bridges">
      <h2>6. Studio Browser &amp; Sandbox Bridges</h2>
      <ul>
        <li><strong>Send to Sampler:</strong> Push the active YouTube / sample page URL straight into the Live Sampler input.</li>
        <li><strong>Analyze Ref:</strong> Inspect a reference URL for BPM, key, and production hints directly in Chat.</li>
        <li><strong>Attach URL &amp; Ask Agent:</strong> Share your active page with the Producer Agent or prefill a reference prompt.</li>
        <li><strong>Pop Out / Dock &amp; Sandbox:</strong> Float the browser into a resizable window or boot live offline Alpine Linux inside the isolated COOP/COEP <code>Sandbox</code> origin.</li>
      </ul>
    </section>
  </main>

  <footer>Apollo Studio Local Docs Origin &bull; Offline-First &bull; Schema v1</footer>
</body>
</html>
"""


def render_sandbox_html() -> str:
    """Return dark-themed Apollo Split Studio Sandbox HTML hosting live ``unkernel`` Wasm Linux."""
    return r"""<!DOCTYPE html>
<html lang="en">
<head>
  <meta charset="utf-8" />
  <meta name="viewport" content="width=device-width, initial-scale=1" />
  <title>Apollo Wasm Linux Sandbox (unkernel)</title>
  <style>
    :root {
      --bg: #0a0e14;
      --surface: #121821;
      --surface-alt: #19222e;
      --border: #283445;
      --text: #e6edf3;
      --muted: #8b949e;
      --accent: #58a6ff;
      --ok: #2ecc71;
      --warn: #f39c12;
      --err: #f85149;
      --purple: #bc8cff;
    }
    * { box-sizing: border-box; }
    html, body {
      margin: 0;
      padding: 0;
      height: 100%;
      background: var(--bg);
      color: var(--text);
      font-family: "Segoe UI", -apple-system, BlinkMacSystemFont, Roboto, Helvetica, Arial, sans-serif;
      font-size: 13px;
    }
    .app-shell {
      display: flex;
      flex-direction: column;
      height: 100vh;
      overflow: hidden;
    }
    .topbar {
      display: flex;
      flex-wrap: nowrap;
      align-items: center;
      gap: 5px;
      padding: 6px 10px;
      background: linear-gradient(135deg, #121821 0%, #152130 100%);
      border-bottom: 1px solid var(--border);
      overflow-x: auto;
    }
    .brand {
      font-weight: 700;
      font-size: 12.5px;
      color: var(--text);
      margin-right: 2px;
      white-space: nowrap;
      flex-shrink: 0;
    }
    .brand code {
      color: var(--accent);
      background: rgba(88, 166, 255, 0.12);
      border: 1px solid rgba(88, 166, 255, 0.35);
      border-radius: 4px;
      padding: 1px 4px;
      font-size: 11px;
    }
    button {
      background: var(--accent);
      color: #081018;
      border: 1px solid transparent;
      border-radius: 6px;
      padding: 5px 10px;
      font-weight: 700;
      font-size: 12px;
      cursor: pointer;
      white-space: nowrap;
    }
    .topbar button {
      padding: 4px 8px;
      font-size: 11.5px;
      flex-shrink: 0;
    }
    button:hover { filter: brightness(1.08); }
    button:disabled { opacity: 0.48; cursor: not-allowed; }
    button.secondary {
      background: var(--surface-alt);
      color: var(--text);
      border-color: var(--border);
    }
    button.danger {
      background: rgba(248, 81, 73, 0.18);
      color: #ff9a95;
      border-color: rgba(248, 81, 73, 0.5);
    }
    button.subtle {
      background: transparent;
      color: var(--muted);
      border: 1px dashed var(--border);
      font-weight: 600;
      font-size: 11px;
      padding: 4px 8px;
    }
    button.subtle:hover {
      color: var(--text);
      border-color: var(--accent);
    }
    .hidden { display: none !important; }
    .toggle-label {
      display: inline-flex;
      align-items: center;
      gap: 4px;
      font-size: 11px;
      color: var(--muted);
      background: var(--surface);
      border: 1px solid var(--border);
      border-radius: 6px;
      padding: 3px 6px;
      user-select: none;
      cursor: pointer;
      white-space: nowrap;
      flex-shrink: 0;
    }
    .toggle-label input { margin: 0; accent-color: var(--accent); }
    .spacer { flex: 1 1 auto; min-width: 4px; }
    .pill {
      display: inline-block;
      padding: 2px 7px;
      border-radius: 999px;
      font-size: 10.5px;
      font-weight: 700;
      letter-spacing: 0.25px;
      white-space: nowrap;
      flex-shrink: 0;
    }
    .topbar .pill {
      padding: 2px 6px;
      font-size: 10.5px;
    }
    .pill.ok { color: var(--ok); background: rgba(46, 204, 113, 0.16); border: 1px solid rgba(46, 204, 113, 0.6); }
    .pill.warn { color: var(--warn); background: rgba(243, 156, 18, 0.15); border: 1px solid rgba(243, 156, 18, 0.5); }
    .pill.err { color: var(--err); background: rgba(248, 81, 73, 0.16); border: 1px solid rgba(248, 81, 73, 0.55); }
    .pill.info { color: var(--accent); background: rgba(88, 166, 255, 0.14); border: 1px solid rgba(88, 166, 255, 0.45); }
    #recording-pause-banner {
      display: none;
      padding: 7px 14px;
      background: rgba(243, 156, 18, 0.18);
      border-bottom: 1px solid rgba(243, 156, 18, 0.55);
      color: #ffd180;
      font-weight: 700;
      font-size: 12.5px;
    }
    #recording-pause-banner.active { display: block; }
    .progress-strip {
      display: none;
      padding: 6px 12px;
      background: var(--surface);
      border-bottom: 1px solid var(--border);
      align-items: center;
      gap: 10px;
      font-size: 12px;
    }
    .progress-strip.active { display: flex; }
    .progress-track {
      flex: 1;
      height: 7px;
      background: #0b1017;
      border-radius: 999px;
      overflow: hidden;
      border: 1px solid var(--border);
    }
    .progress-fill {
      height: 100%;
      width: 0%;
      background: linear-gradient(90deg, var(--accent), var(--ok));
      transition: width 0.2s ease;
    }
    .workspace {
      display: flex;
      flex: 1 1 auto;
      min-height: 0;
      overflow: hidden;
    }
    .terminal-pane {
      flex: 1 1 auto;
      display: flex;
      flex-direction: column;
      min-width: 0;
      background: #080b10;
    }
    .term-toolbar {
      display: flex;
      align-items: center;
      gap: 8px;
      padding: 6px 12px;
      background: var(--surface);
      border-bottom: 1px solid var(--border);
      font-size: 12px;
    }
    #vm-state-label {
      font-family: Consolas, "Cascadia Code", monospace;
      color: var(--muted);
    }
    #install-callout {
      margin: 12px 12px 0;
      padding: 12px 14px;
      background: linear-gradient(135deg, rgba(88, 166, 255, 0.12), rgba(188, 140, 255, 0.08));
      border: 1px solid rgba(88, 166, 255, 0.4);
      border-radius: 8px;
      display: flex;
      align-items: center;
      justify-content: space-between;
      gap: 12px;
    }
    #install-callout.hidden { display: none; }
    #terminal-screen {
      flex: 1 1 auto;
      margin: 0;
      padding: 12px 14px;
      overflow-y: auto;
      font-family: Consolas, "Cascadia Code", "Courier New", monospace;
      font-size: 12.5px;
      line-height: 1.45;
      color: #d7e4f2;
      white-space: pre-wrap;
      word-break: break-word;
      outline: none;
    }
    .term-input-row {
      display: flex;
      align-items: center;
      gap: 8px;
      padding: 8px 12px;
      background: var(--surface);
      border-top: 1px solid var(--border);
    }
    .prompt-sigil {
      font-family: Consolas, "Cascadia Code", monospace;
      color: var(--ok);
      font-weight: 700;
    }
    #terminal-input {
      flex: 1;
      background: #0b1017;
      color: var(--text);
      border: 1px solid var(--border);
      border-radius: 6px;
      padding: 6px 10px;
      font-family: Consolas, "Cascadia Code", monospace;
      font-size: 12.5px;
    }
    #terminal-input:focus { outline: none; border-color: var(--accent); }
    .studio-rail {
      width: 320px;
      flex: 0 0 320px;
      display: flex;
      flex-direction: column;
      gap: 10px;
      padding: 10px 12px;
      background: var(--surface);
      border-left: 1px solid var(--border);
      overflow-y: auto;
    }
    .studio-rail.collapsed { display: none; }
    .rail-card {
      background: #0f151e;
      border: 1px solid var(--border);
      border-radius: 8px;
      padding: 10px 12px;
    }
    .rail-card h2 {
      margin: 0 0 8px;
      font-size: 11.5px;
      text-transform: uppercase;
      letter-spacing: 0.6px;
      color: var(--accent);
    }
    .template-btn {
      width: 100%;
      text-align: left;
      background: var(--surface-alt);
      color: var(--text);
      border: 1px solid var(--border);
      border-radius: 6px;
      padding: 7px 9px;
      margin-bottom: 6px;
      font-weight: 600;
      font-size: 12px;
      display: block;
    }
    .template-btn:hover { border-color: var(--accent); }
    .template-btn small {
      display: block;
      font-weight: 400;
      color: var(--muted);
      font-size: 11px;
      margin-top: 2px;
      white-space: normal;
    }
    .dock-actions {
      display: grid;
      grid-template-columns: 1fr;
      gap: 6px;
      margin-bottom: 8px;
    }
    .dock-actions button { width: 100%; text-align: left; }
    .badge-row {
      display: flex;
      justify-content: space-between;
      align-items: center;
      padding: 4px 0;
      font-size: 11.5px;
      border-bottom: 1px solid rgba(40, 52, 69, 0.5);
    }
    .badge-row:last-child { border-bottom: none; }
    code {
      font-family: Consolas, "Cascadia Code", monospace;
      font-size: 11.5px;
      color: #c9d1d9;
      word-break: break-all;
    }
    #asset-summary, #handoff-summary {
      margin-top: 6px;
      font-size: 11.5px;
      color: var(--muted);
    }
    #asset-list, #handoff-list {
      margin: 5px 0 0;
      padding-left: 16px;
      font-size: 11.5px;
      color: var(--muted);
    }
    #bridge-log {
      margin-top: 8px;
      background: #070a0e;
      border: 1px solid var(--border);
      border-radius: 6px;
      padding: 8px 9px;
      font-family: Consolas, "Cascadia Code", monospace;
      font-size: 11px;
      color: #a5d6ff;
      min-height: 76px;
      max-height: 150px;
      overflow-y: auto;
      white-space: pre-wrap;
    }
  </style>
</head>
<body>
  <div class="app-shell">
    <div class="topbar">
      <span class="brand">Apollo <code>unkernel</code></span>
      <button id="installBtn" type="button">Install Alpine (~11 MB)</button>
      <button id="btn-start-vm" type="button" class="secondary">Start Shell</button>
      <button id="btn-stop-vm" type="button" class="danger">Stop</button>
      <button id="btn-reset-vm" type="button" class="secondary">Reset</button>

      <span id="badge-net" class="pill ok">Offline (net=0)</span>
      <label class="toggle-label" title="Opt-in Wisp network proxy (OFF by default; sandbox_exec always forces offline)">
        <input id="chk-allow-proxy" type="checkbox" /> Allow Proxy
      </label>
      <label class="toggle-label" title="Persist Workspace (OPFS) — off by default (ephemeral)">
        <input id="chk-persist-opfs" type="checkbox" /> OPFS
      </label>

      <span class="spacer"></span>
      <span id="badge-boot-ms" class="pill info" title="Last Linux VM boot duration">-- ms</span>
      <span id="top-badge-coi" class="pill warn" title="window.crossOriginIsolated">COI</span>
      <span id="top-badge-sab" class="pill warn" title="SharedArrayBuffer">SAB</span>
      <span id="top-badge-jspi" class="pill warn" title="WebAssembly.Suspending (JSPI)">JSPI</span>
      <button id="btn-toggle-rail" type="button" class="secondary">Studio Rail</button>
    </div>

    <div id="recording-pause-banner">
      Paused during active audio recording (0% VM CPU). Sandbox resumes after recording stops.
    </div>

    <div id="install-progress-strip" class="progress-strip">
      <span id="install-progress-text">Preparing download...</span>
      <div class="progress-track"><div id="install-progress-bar" class="progress-fill"></div></div>
      <span id="install-progress-pct">0%</span>
    </div>

    <div class="workspace">
      <div class="terminal-pane">
        <div class="term-toolbar">
          <span id="vm-state-label">VM: stopped (offline net=0)</span>
          <span class="spacer"></span>
          <button id="btn-copy-term" type="button" class="secondary">Copy</button>
          <button id="btn-clear-term" type="button" class="secondary">Clear</button>
        </div>

        <div id="install-callout">
          <div>
            <strong>Alpine Wasm Linux (unkernel) not installed yet.</strong>
            <div style="color:var(--muted); font-size:12px;">Click Install Alpine (~11 MB) to download the real <code>pithings/unkernel</code> kernel &amp; rootfs strictly into local storage under <code>COEP: require-corp</code>.</div>
          </div>
          <button id="btn-install-callout" type="button">Install Alpine (~11 MB)</button>
        </div>

        <pre id="terminal-screen" tabindex="0">Apollo Wasm Linux Sandbox Host (unkernel)
Isolated localhost origin with Cross-Origin-Opener-Policy: same-origin &amp; Cross-Origin-Embedder-Policy: require-corp.
Default network mode: Offline (net=0). Workspace persistence (OPFS): OFF.
Click "Install Alpine (~11 MB)" or "Start Shell" to boot Linux 7.x in WebAssembly.
</pre>

        <div class="term-input-row">
          <span class="prompt-sigil">apollo-linux$</span>
          <input id="terminal-input" type="text" placeholder="Type a Linux command (e.g. uname -a) and press Enter..." autocomplete="off" />
          <button id="btn-send-cmd" type="button">Run</button>
        </div>
      </div>

      <aside id="studio-rail" class="studio-rail">
        <div class="rail-card">
          <h2>Studio Script Templates</h2>
          <div id="template-list"></div>
        </div>

        <div class="rail-card">
          <h2>Handoff Dock</h2>
          <div class="dock-actions">
            <button id="btn-send-chat" type="button">Send Output to Chat</button>
            <button id="btn-handoff-midi" type="button" class="secondary">Import MIDI to Arranger</button>
            <button id="btn-handoff-wav" type="button" class="secondary">Send WAV to Sampler</button>
            <button id="btn-test-ping" type="button" class="secondary">Send Test Ping to Apollo</button>
            <button id="btn-refresh-status" type="button" class="secondary">Refresh Asset Status</button>
            <button id="btn-reinstall-alpine" type="button" class="subtle">Reinstall Alpine</button>
          </div>
          <div id="handoff-summary">No staged MIDI/WAV handoff files yet (/mnt/handoff).</div>
          <ul id="handoff-list"></ul>
        </div>

        <div class="rail-card">
          <h2>Runtime &amp; Local Assets</h2>
          <div class="badge-row">
            <span><code>window.crossOriginIsolated</code></span>
            <span id="badge-coi" class="pill warn">CHECKING</span>
          </div>
          <div class="badge-row">
            <span><code>SharedArrayBuffer</code></span>
            <span id="badge-sab" class="pill warn">CHECKING</span>
          </div>
          <div class="badge-row">
            <span><code>WebAssembly.Suspending</code> (JSPI)</span>
            <span id="badge-jspi" class="pill warn">CHECKING</span>
          </div>
          <div class="badge-row">
            <span>unkernel Runtime</span>
            <span id="badge-unkernel" class="pill warn">SCANNING</span>
          </div>
          <div style="margin-top:6px; font-size:11.5px; color:var(--muted);">
            Sandbox Dir: <code id="sandbox-dir-val">Checking /sandbox/status...</code>
          </div>
          <div id="asset-summary">Scanning local sandbox directory...</div>
          <ul id="asset-list"></ul>
        </div>

        <div class="rail-card">
          <h2>Apollo WebView2 Bridge</h2>
          <div style="font-size:11px; color:var(--muted);">
            <code>window.ApolloSandboxBridge</code> &bull; <code>postMessage</code>:
            <code>sandbox_ready</code>, <code>midi_handoff</code>, <code>audio_handoff</code>, <code>ask_agent</code>
          </div>
          <div id="bridge-log">Bridge initialized. Ready for sandbox messages.</div>
        </div>
      </aside>
    </div>
  </div>

  <script>
    (function () {
      const logEl = document.getElementById("bridge-log");
      const termEl = document.getElementById("terminal-screen");
      const termInputEl = document.getElementById("terminal-input");
      const vmStateEl = document.getElementById("vm-state-label");
      const bootMsEl = document.getElementById("badge-boot-ms");
      const pauseBannerEl = document.getElementById("recording-pause-banner");
      const installBtnEl = document.getElementById("installBtn");
      const installCalloutEl = document.getElementById("install-callout");
      const progressStripEl = document.getElementById("install-progress-strip");
      const progressTextEl = document.getElementById("install-progress-text");
      const progressBarEl = document.getElementById("install-progress-bar");
      const progressPctEl = document.getElementById("install-progress-pct");
      const allowProxyChk = document.getElementById("chk-allow-proxy");
      const persistOpfsChk = document.getElementById("chk-persist-opfs");
      const netBadgeEl = document.getElementById("badge-net");
      const studioRailEl = document.getElementById("studio-rail");
      const templateListEl = document.getElementById("template-list");
      const handoffSummaryEl = document.getElementById("handoff-summary");
      const handoffListEl = document.getElementById("handoff-list");

      let pingCounter = 0;
      let attachedBackendRef = null;
      let initialReadySent = false;
      const seenReplyKeys = new Set();
      const seenCommandNonces = new Set();

      let activeVm = null;
      let activeMemFs = null;
      let activeVmNetwork = "offline";
      let vmBooting = false;
      let pausedForRecording = false;
      let runtimeInstalled = false;
      let installPollTimer = null;
      let terminalHistoryText = "";
      let stagedHandoffFiles = [];
      let hostCommandsExecuted = [];

      const FALLBACK_TEMPLATES = [
        {
          id: "euclidean_rhythm_midi",
          title: "Euclidean Rhythm MIDI",
          description: "Generate E(5,16) rhythm + /mnt/handoff/euclidean_rhythm.mid",
          timeout_s: 15,
          network: "offline",
          script: "sh -c 'mkdir -p /mnt/handoff; echo \"Euclidean E(5,16): x . . x . . x . x . . x . . x .\"'"
        },
        {
          id: "chord_voicing_scale_math",
          title: "Chord Voicing & Scale Math",
          description: "Compute Tezeta pentatonic & Jazz min9 Hz/MIDI tables",
          timeout_s: 15,
          network: "offline",
          script: "awk 'BEGIN { print \"A Tezeta: 57 59 60 64 65 69\" }'"
        },
        {
          id: "tempo_delay_calc",
          title: "Tempo / Delay Calc",
          description: "Calculate studio delay & pre-delay ms for 84-140 BPM",
          timeout_s: 15,
          network: "offline",
          script: "awk 'BEGIN { printf \"120 BPM: 1/4=500.0ms 1/8=250.0ms 1/8D=375.0ms\\n\" }'"
        },
        {
          id: "linux_wasm_diagnostics",
          title: "Linux & Wasm Diagnostics",
          description: "Inspect Linux 7.x kernel, RAM, and net=0 offline isolation",
          timeout_s: 15,
          network: "offline",
          script: "uname -a"
        }
      ];
      let currentTemplates = FALLBACK_TEMPLATES.slice();

      function nowMs() {
        try {
          if (typeof performance !== "undefined" && typeof performance.now === "function") {
            return performance.now();
          }
        } catch (e) {}
        return Date.now();
      }

      function stripAnsi(text) {
        return String(text || "").replace(/\x1b\[[0-9;?]*[ -/]*[@-~]/g, "").replace(/\r\n/g, "\n");
      }

      function decodeBytes(bytes) {
        if (typeof bytes === "string") return bytes;
        try {
          if (typeof TextDecoder !== "undefined") {
            return new TextDecoder("utf-8", { fatal: false }).decode(bytes);
          }
        } catch (e) {}
        let out = "";
        if (bytes && typeof bytes.length === "number") {
          for (let i = 0; i < bytes.length; i += 1) {
            out += String.fromCharCode(bytes[i]);
          }
        }
        return out;
      }

      function bytesToBase64(bytes) {
        let bin = "";
        for (let i = 0; i < bytes.length; i += 1) {
          bin += String.fromCharCode(bytes[i]);
        }
        if (typeof btoa === "function") {
          return btoa(bin);
        }
        return "";
      }

      function appendLog(line) {
        if (!logEl) return;
        const ts = new Date().toISOString().split("T")[1].replace("Z", "");
        logEl.textContent += "\n[" + ts + "] " + line;
        logEl.scrollTop = logEl.scrollHeight;
      }

      function appendTerminal(text) {
        const clean = stripAnsi(text);
        if (!clean) return;
        terminalHistoryText += clean;
        if (terminalHistoryText.length > 64000) {
          terminalHistoryText = terminalHistoryText.slice(-48000);
        }
        if (termEl) {
          termEl.textContent += clean;
          if (termEl.textContent.length > 64000) {
            termEl.textContent = termEl.textContent.slice(-48000);
          }
          termEl.scrollTop = termEl.scrollHeight;
        }
      }

      function setVmStateLabel(msg) {
        if (vmStateEl) {
          vmStateEl.textContent = "VM: " + String(msg || "stopped");
        }
      }

      function setBadge(id, ok, labelOk, labelFail, warnOnly) {
        const el = document.getElementById(id);
        if (!el) return;
        el.textContent = ok ? labelOk : labelFail;
        el.className = "pill " + (ok ? "ok" : (warnOnly ? "warn" : "err"));
      }

      function updateNetworkBadge() {
        const proxyOn = Boolean(allowProxyChk && allowProxyChk.checked);
        if (!netBadgeEl) return;
        if (proxyOn) {
          netBadgeEl.textContent = "Proxy Opt-In";
          netBadgeEl.className = "pill warn";
        } else {
          netBadgeEl.textContent = "Offline (net=0)";
          netBadgeEl.className = "pill ok";
        }
      }

      function computeCapabilities() {
        let coi = false;
        let sab = false;
        let jspi = false;
        try { coi = Boolean(window.crossOriginIsolated); } catch (e) {}
        try { sab = typeof SharedArrayBuffer !== "undefined"; } catch (e) {}
        try { jspi = typeof WebAssembly !== "undefined" && typeof WebAssembly.Suspending === "function"; } catch (e) {}
        return { crossOriginIsolated: coi, sharedArrayBuffer: sab, jspi: jspi };
      }

      function renderCapabilityBadges() {
        try {
          const caps = computeCapabilities();
          setBadge("badge-coi", caps.crossOriginIsolated, "YES / TRUE", "NO / FALSE", true);
          setBadge("badge-sab", caps.sharedArrayBuffer, "YES / TRUE", "NO / FALSE", true);
          setBadge("badge-jspi", caps.jspi, "YES / TRUE (JSPI)", "NOT DETECTED", true);
          setBadge("top-badge-coi", caps.crossOriginIsolated, "COI", "NO COI", true);
          setBadge("top-badge-sab", caps.sharedArrayBuffer, "SAB", "NO SAB", true);
          setBadge("top-badge-jspi", caps.jspi, "JSPI", "NO JSPI", true);
          return caps;
        } catch (err) {
          appendLog("Capability check error: " + String(err));
          return { crossOriginIsolated: false, sharedArrayBuffer: false, jspi: false };
        }
      }

      function getBridgeDiagnostics() {
        const hasJuce = typeof window.__JUCE__ !== "undefined" && window.__JUCE__ !== null;
        const hasBackend = Boolean(hasJuce && window.__JUCE__.backend && typeof window.__JUCE__.backend.emitEvent === "function");
        const hasJucePost = Boolean(hasJuce && typeof window.__JUCE__.postMessage === "function");
        const hasChromeWebview = Boolean(
          window.chrome && window.chrome.webview && typeof window.chrome.webview.postMessage === "function"
        );
        return {
          hasJuce: hasJuce,
          hasBackend: hasBackend,
          hasJucePost: hasJucePost,
          hasChromeWebview: hasChromeWebview,
          available: hasBackend || hasJucePost || hasChromeWebview
        };
      }

      function handleHostReply(rawReply) {
        let replyObj = rawReply;
        if (typeof rawReply === "string") {
          try { replyObj = JSON.parse(rawReply); } catch (e) { replyObj = { message: rawReply }; }
        }
        if (!replyObj || typeof replyObj !== "object") {
          replyObj = { message: String(rawReply || "ok") };
        }
        const dedupeKey = String(
          replyObj.nonce || replyObj.timestamp || replyObj.seq || replyObj.message || JSON.stringify(replyObj)
        );
        if (seenReplyKeys.has(dedupeKey)) {
          return false;
        }
        seenReplyKeys.add(dedupeKey);
        if (seenReplyKeys.size > 64) {
          seenReplyKeys.clear();
          seenReplyKeys.add(dedupeKey);
        }

        const detailParts = [];
        if (replyObj.host) detailParts.push("host=" + String(replyObj.host));
        if (typeof replyObj.coopCoep !== "undefined") detailParts.push("coopCoep=" + String(replyObj.coopCoep));
        if (typeof replyObj.seq !== "undefined") detailParts.push("seq=" + String(replyObj.seq));
        if (replyObj.message && String(replyObj.message).toLowerCase().indexOf("pong") === -1) {
          detailParts.push(String(replyObj.message));
        }
        const detail = detailParts.length > 0
          ? detailParts.join(", ")
          : String(replyObj.message || "Apollo JUCE WebView2 host");
        appendLog("Apollo host replied: pong (" + detail + ")");
        return true;
      }

      async function stopActiveVm(reason) {
        if (activeVm) {
          const vmToStop = activeVm;
          activeVm = null;
          activeMemFs = null;
          try {
            if (typeof vmToStop.stop === "function") {
              await vmToStop.stop();
            }
          } catch (err) {
            appendLog("VM stop warning: " + String(err));
          }
          appendTerminal("\n[apollo-sandbox] VM stopped" + (reason ? " (" + reason + ")" : "") + ".\n");
        }
        vmBooting = false;
        setVmStateLabel(pausedForRecording ? "paused (audio recording)" : "stopped (offline net=0)");
      }

      async function stageGuestHandoffFile(memPath) {
        if (!activeMemFs) return;
        const cleanPath = String(memPath || "").replace(/^\/+/, "");
        const lower = cleanPath.toLowerCase();
        const isMidi = lower.endsWith(".mid") || lower.endsWith(".midi");
        const isWav = lower.endsWith(".wav");
        if (!isMidi && !isWav) return;
        try {
          let fileBytes = null;
          if (typeof activeMemFs.readFile === "function") {
            fileBytes = activeMemFs.readFile("/" + cleanPath);
          } else if (typeof activeMemFs.readBytes === "function") {
            fileBytes = activeMemFs.readBytes("/" + cleanPath);
          }
          if (!fileBytes || !fileBytes.length) return;
          const b64 = bytesToBase64(fileBytes);
          if (!b64) return;
          const baseName = cleanPath.split("/").pop() || (isMidi ? "sandbox.mid" : "sandbox.wav");
          const resp = await fetch("/sandbox/handoff", {
            method: "POST",
            headers: { "Content-Type": "application/json" },
            body: JSON.stringify({
              kind: isMidi ? "midi" : "wav",
              filename: baseName,
              data_base64: b64
            })
          });
          const data = await resp.json();
          if (resp.ok && data && data.ok) {
            appendLog("Staged " + data.kind + " handoff: " + data.filename + " (" + String(data.size_bytes) + " bytes)");
            await loadStatus();
          } else {
            appendLog("Handoff rejected for " + baseName + ": " + String((data && data.error) || resp.status));
          }
        } catch (err) {
          appendLog("Handoff stage error: " + String(err));
        }
      }

      async function bootUnkernelVm(forceOffline) {
        if (pausedForRecording) {
          appendTerminal("\n[apollo-sandbox] Blocked boot: active audio recording guardrail is engaged.\n");
          return null;
        }
        const effectiveOffline = Boolean(forceOffline) || !(allowProxyChk && allowProxyChk.checked);
        if (activeVm) {
          if (forceOffline && activeVmNetwork !== "offline") {
            await stopActiveVm("enforcing offline net=0");
          } else {
            return activeVm;
          }
        }
        if (vmBooting) return null;
        if (!runtimeInstalled) {
          appendTerminal("\n[apollo-sandbox] unkernel assets not installed yet. Click 'Install Alpine (~11 MB)' first.\n");
          return null;
        }

        vmBooting = true;
        setVmStateLabel("booting Linux 7.x (" + (effectiveOffline ? "offline net=0" : "proxy opt-in") + ")...");
        const t0 = nowMs();
        try {
          const mod = await import("/sandbox/assets/web.mjs");
          const createKernel = mod.createKernel;
          if (typeof createKernel !== "function") {
            throw new Error("web.mjs missing createKernel export");
          }
          const bootOpts = {
            kernel: "/sandbox/assets/unkernel.wasm",
            distro: "/sandbox/assets/alpine.erofs"
          };
          if (typeof mod.MemoryFs === "function") {
            activeMemFs = new mod.MemoryFs();
            if (typeof activeMemFs.onChange === "function") {
              activeMemFs.onChange(function (ev) {
                if (ev && ev.path && (ev.type === "write" || ev.type === "create" || ev.type === "modify")) {
                  stageGuestHandoffFile(ev.path);
                }
              });
            }
            bootOpts.mounts = { "/mnt/handoff": activeMemFs };
          }
          if (persistOpfsChk && persistOpfsChk.checked && typeof mod.openDataDisk === "function") {
            try {
              bootOpts.disks = [await mod.openDataDisk()];
            } catch (diskErr) {
              appendLog("OPFS data disk unavailable, continuing ephemeral: " + String(diskErr));
            }
          }
          // Network strictly omitted when offline (net=0 default and forced for sandbox_exec)
          activeVmNetwork = effectiveOffline ? "offline" : "proxy";
          const vm = await createKernel(bootOpts);
          if (pausedForRecording) {
            if (typeof vm.stop === "function") {
              await vm.stop();
            }
            vmBooting = false;
            return null;
          }
          activeVm = vm;
          const bootMs = Math.max(1, Math.round(nowMs() - t0));
          if (bootMsEl) {
            bootMsEl.textContent = String(bootMs) + " ms";
            bootMsEl.className = "pill ok";
          }
          setVmStateLabel("running (" + activeVmNetwork + ", " + String(bootMs) + " ms)");
          appendTerminal("\n[apollo-sandbox] Alpine Linux booted in " + String(bootMs) + " ms (net=" + (effectiveOffline ? "0" : "proxy") + ").\n");

          if (typeof vm.onOutput === "function") {
            vm.onOutput(function (bytes) {
              appendTerminal(decodeBytes(bytes));
            });
          }
          if (vm.exited && typeof vm.exited.then === "function") {
            vm.exited.then(function (info) {
              if (activeVm === vm) {
                activeVm = null;
                setVmStateLabel("exited (" + String((info && info.kind) || "halt") + ")");
              }
            }).catch(function () {});
          }
          vmBooting = false;
          return vm;
        } catch (err) {
          vmBooting = false;
          activeVm = null;
          setVmStateLabel("boot error");
          appendTerminal("\n[apollo-sandbox] Boot failed: " + String(err) + "\n");
          appendLog("unkernel boot error: " + String(err));
          return null;
        }
      }

      async function executeSandboxScript(opts) {
        const title = String((opts && opts.title) || "Sandbox Script").slice(0, 80);
        const script = String((opts && opts.script) || "");
        if (!script.trim() || script.length > 4000) {
          appendLog("Rejected sandbox script (empty or >4000 chars)");
          return { ok: false, error: "invalid_script" };
        }
        let timeoutS = Number((opts && opts.timeout_s) || 15);
        if (!isFinite(timeoutS)) timeoutS = 15;
        timeoutS = Math.max(1, Math.min(30, Math.round(timeoutS)));

        if (pausedForRecording) {
          appendTerminal("\n[apollo-sandbox] Deferred '" + title + "' while audio recording is active.\n");
          return { ok: false, error: "paused_for_recording" };
        }

        appendTerminal("\n--- [" + title + "] (offline net=0, timeout=" + String(timeoutS) + "s) ---\n$ " + script + "\n");
        const vm = await bootUnkernelVm(true);
        if (!vm) {
          return { ok: false, error: "vm_not_ready" };
        }
        try {
          if (typeof vm.exec === "function") {
            const res = await vm.exec("sh", ["-c", script]);
            if (res && res.stdout) appendTerminal(String(res.stdout) + "\n");
            if (res && res.stderr) appendTerminal(String(res.stderr) + "\n");
            appendTerminal("[exit " + String((res && typeof res.exitCode !== "undefined") ? res.exitCode : 0) + "]\n");
          } else if (typeof vm.write === "function") {
            vm.write(script + "\n");
          }
          return { ok: true, title: title, timeout_s: timeoutS, network: "offline" };
        } catch (err) {
          appendTerminal("[script error] " + String(err) + "\n");
          return { ok: false, error: String(err) };
        }
      }

      async function handleResetCommand() {
        await stopActiveVm("reset");
        terminalHistoryText = "";
        if (termEl) {
          termEl.textContent = "Apollo Wasm Linux Sandbox reset.\n";
        }
        try {
          await fetch("/sandbox/reset", { method: "POST" });
        } catch (err) {
          appendLog("Reset endpoint error: " + String(err));
        }
        await loadStatus();
      }

      function handleHostCommand(rawCmd) {
        let cmdObj = rawCmd;
        if (typeof rawCmd === "string") {
          try { cmdObj = JSON.parse(rawCmd); } catch (e) { cmdObj = null; }
        }
        if (!cmdObj || typeof cmdObj !== "object") {
          return { handled: false, reason: "invalid_command" };
        }

        const nonce = String(cmdObj.nonce || "");
        if (nonce) {
          if (seenCommandNonces.has(nonce)) {
            return { handled: false, deduped: true };
          }
          seenCommandNonces.add(nonce);
          if (seenCommandNonces.size > 128) {
            seenCommandNonces.clear();
            seenCommandNonces.add(nonce);
          }
        }

        const command = String(cmdObj.command || "").trim().toLowerCase();
        hostCommandsExecuted.push({ command: command, nonce: nonce, recording: Boolean(cmdObj.recording) });
        appendLog("Host command: " + command + (nonce ? " (nonce=" + nonce + ")" : ""));

        if (command === "pause_for_recording") {
          pausedForRecording = Boolean(cmdObj.recording);
          if (pauseBannerEl) {
            pauseBannerEl.className = pausedForRecording ? "active" : "";
          }
          if (pausedForRecording) {
            stopActiveVm("audio recording started");
          } else {
            setVmStateLabel(activeVm ? "running" : "ready (recording stopped)");
          }
          return { handled: true, command: command, pausedForRecording: pausedForRecording };
        }

        if (command === "run_script") {
          const safeOpts = {
            title: String(cmdObj.title || "Agent Sandbox Script"),
            script: String(cmdObj.script || ""),
            timeout_s: Math.max(1, Math.min(30, Math.round(Number(cmdObj.timeout_s || 15) || 15))),
            network: "offline"
          };
          executeSandboxScript(safeOpts);
          return { handled: true, command: command, network: "offline", timeout_s: safeOpts.timeout_s };
        }

        if (command === "stop") {
          stopActiveVm("host stop");
          return { handled: true, command: command };
        }

        if (command === "reset") {
          handleResetCommand();
          return { handled: true, command: command };
        }

        return { handled: false, reason: "unknown_command" };
      }

      function ensureReplyListenerAttached() {
        try {
          if (window.__JUCE__ && window.__JUCE__.backend && typeof window.__JUCE__.backend.addEventListener === "function") {
            if (attachedBackendRef === window.__JUCE__.backend) {
              return true;
            }
            window.__JUCE__.backend.addEventListener("apollo_sandbox_reply", function (reply) {
              handleHostReply(reply);
            });
            window.__JUCE__.backend.addEventListener("apollo_sandbox_command", function (cmd) {
              handleHostCommand(cmd);
            });
            attachedBackendRef = window.__JUCE__.backend;
            return true;
          }
        } catch (err) {
          appendLog("Failed to attach host listeners: " + String(err));
        }
        return false;
      }

      function postMessageToApollo(rawMsg) {
        ensureReplyListenerAttached();
        const msg = Object.assign({ type: "sandbox_ready" }, rawMsg || {});
        const eventName = String(msg.type || "sandbox_ready");
        const jsonPayload = JSON.stringify(msg);
        const juceEnvelope = JSON.stringify({ eventId: eventName, payload: msg });
        const diag = getBridgeDiagnostics();
        let delivered = false;
        let transport = "none";

        try {
          if (diag.hasBackend) {
            window.__JUCE__.backend.emitEvent(eventName, msg);
            delivered = true;
            transport = "juce.backend";
          } else if (diag.hasJucePost) {
            window.__JUCE__.postMessage(juceEnvelope);
            delivered = true;
            transport = "juce.postMessage";
          } else if (diag.hasChromeWebview) {
            window.chrome.webview.postMessage(juceEnvelope);
            delivered = true;
            transport = "chrome.webview";
          }
        } catch (err) {
          appendLog("Bridge dispatch error (" + transport + "): " + String(err));
          if (!delivered && diag.hasChromeWebview) {
            try {
              window.chrome.webview.postMessage(juceEnvelope);
              delivered = true;
              transport = "chrome.webview.fallback";
            } catch (err2) {
              appendLog("Fallback WebView2 postMessage error: " + String(err2));
            }
          }
        }

        if (delivered) {
          appendLog("SENT -> Apollo (" + transport + "): " + jsonPayload);
        } else {
          appendLog(
            "PREVIEW (no native WebView2 host; hasJUCE=" + String(diag.hasJuce) +
            ", hasBackend=" + String(diag.hasBackend) +
            ", hasChromeWebview=" + String(diag.hasChromeWebview) + "): " + jsonPayload
          );
        }
        return { delivered: delivered, transport: transport, message: msg };
      }

      window.ApolloSandboxBridge = {
        post: postMessageToApollo,
        send: function (type, payload) {
          return postMessageToApollo(Object.assign({ type: String(type || "sandbox_ready") }, payload || {}));
        },
        sendReady: function (extra) {
          return postMessageToApollo(Object.assign({ type: "sandbox_ready" }, computeCapabilities(), extra || {}));
        },
        sendPing: function (extra) {
          pingCounter += 1;
          appendLog("Sending ping to Apollo host...");
          return postMessageToApollo(Object.assign(
            {
              type: "sandbox_ready",
              ping: true,
              seq: pingCounter,
              nonce: String(Date.now()) + "-" + String(pingCounter),
              origin: window.location.origin
            },
            computeCapabilities(),
            extra || {}
          ));
        },
        sendMidiHandoff: function (payload) {
          return postMessageToApollo(Object.assign({ type: "midi_handoff" }, payload || {}));
        },
        sendAudioHandoff: function (payload) {
          return postMessageToApollo(Object.assign({ type: "audio_handoff" }, payload || {}));
        },
        askAgent: function (text, extra) {
          const cleanText = String(text || "");
          return postMessageToApollo(Object.assign({ type: "ask_agent", text: cleanText, prompt: cleanText }, extra || {}));
        },
        onHostReply: handleHostReply,
        onHostCommand: handleHostCommand,
        attachHostListeners: ensureReplyListenerAttached,
        attachReplyListener: ensureReplyListenerAttached,
        hasNativeBridge: function () {
          return getBridgeDiagnostics().available;
        },
        diagnostics: getBridgeDiagnostics,
        capabilities: computeCapabilities,
        getState: function () {
          return {
            pausedForRecording: pausedForRecording,
            runtimeInstalled: runtimeInstalled,
            vmRunning: Boolean(activeVm),
            activeVmNetwork: activeVmNetwork,
            hostCommandsExecuted: hostCommandsExecuted.slice(),
            stagedHandoffCount: stagedHandoffFiles.length
          };
        }
      };

      function renderTemplates(templates) {
        if (!templateListEl) return;
        templateListEl.innerHTML = "";
        (templates || []).forEach(function (tpl) {
          const btn = document.createElement("button");
          btn.type = "button";
          btn.className = "template-btn";
          btn.textContent = String(tpl.title || tpl.id || "Template");
          if (tpl.description) {
            const sm = document.createElement("small");
            sm.textContent = String(tpl.description);
            btn.appendChild(sm);
          }
          btn.addEventListener("click", function () {
            executeSandboxScript({
              title: tpl.title,
              script: tpl.script,
              timeout_s: tpl.timeout_s || 15,
              network: "offline"
            });
          });
          templateListEl.appendChild(btn);
        });
      }

      function renderHandoffFiles(files) {
        stagedHandoffFiles = Array.isArray(files) ? files : [];
        if (handoffSummaryEl) {
          handoffSummaryEl.textContent = stagedHandoffFiles.length === 0
            ? "No staged MIDI/WAV handoff files yet (/mnt/handoff)."
            : String(stagedHandoffFiles.length) + " staged handoff file(s) ready.";
        }
        if (handoffListEl) {
          handoffListEl.innerHTML = "";
          stagedHandoffFiles.forEach(function (f) {
            const li = document.createElement("li");
            li.textContent = String(f.name) + " (" + String(f.kind) + ", " + String(f.size_bytes) + " B)";
            handoffListEl.appendChild(li);
          });
        }
      }

      function stopInstallPoller() {
        if (installPollTimer !== null && typeof clearInterval === "function") {
          clearInterval(installPollTimer);
          installPollTimer = null;
        }
      }

      function setInstallControlsVisible(showInstall) {
        const shouldHide = !Boolean(showInstall);
        if (installBtnEl) {
          installBtnEl.className = shouldHide ? "hidden" : "";
          installBtnEl.hidden = shouldHide;
          if (installBtnEl.style) installBtnEl.style.display = shouldHide ? "none" : "";
        }
        if (installCalloutEl) {
          installCalloutEl.className = shouldHide ? "hidden" : "";
          installCalloutEl.hidden = shouldHide;
          if (installCalloutEl.style) installCalloutEl.style.display = shouldHide ? "none" : "";
        }
      }

      function updateInstallProgressUi(data) {
        const st = String((data && data.install_state) || "idle");
        const pct = Math.max(0, Math.min(100, Number((data && data.install_progress) || 0) || 0));
        const msg = String((data && data.install_message) || "");
        const ready = Boolean(data && (data.unkernel_installed || data.runtime_ready || st === "installed"));
        runtimeInstalled = ready;

        setInstallControlsVisible(!ready);
        if (progressStripEl) {
          const showStrip = (st === "downloading" || st === "extracting" || st === "error");
          progressStripEl.className = "progress-strip" + (showStrip ? " active" : "");
        }
        if (progressTextEl) progressTextEl.textContent = msg || ("Status: " + st);
        if (progressPctEl) progressPctEl.textContent = String(pct) + "%";
        if (progressBarEl && progressBarEl.style) progressBarEl.style.width = String(pct) + "%";

        if (st !== "downloading" && st !== "extracting") {
          stopInstallPoller();
        }
      }

      async function triggerInstall(forceReinstall) {
        try {
          if (progressStripEl) progressStripEl.className = "progress-strip active";
          if (progressTextEl) {
            progressTextEl.textContent = forceReinstall
              ? "Re-downloading pithings/unkernel runtime..."
              : "Starting pithings/unkernel download...";
          }
          const resp = await fetch("/sandbox/install", {
            method: "POST",
            headers: { "Content-Type": "application/json" },
            body: JSON.stringify({ force: Boolean(forceReinstall) })
          });
          const data = await resp.json();
          appendLog("Install trigger: " + String((data && data.message) || resp.status));
          if (data && data.state === "installed") {
            setInstallControlsVisible(false);
          }
          if (typeof setInterval === "function" && installPollTimer === null) {
            installPollTimer = setInterval(function () {
              loadStatus();
            }, 600);
          }
          await loadStatus();
        } catch (err) {
          appendLog("Install request error: " + String(err));
        }
      }

      async function loadStatus() {
        const dirEl = document.getElementById("sandbox-dir-val");
        const summaryEl = document.getElementById("asset-summary");
        const listEl = document.getElementById("asset-list");
        try {
          const resp = await fetch("/sandbox/status", { cache: "no-store" });
          if (!resp.ok) {
            throw new Error("HTTP " + String(resp.status));
          }
          const data = await resp.json();
          const sandboxDir = String(data.sandbox_dir || "(unknown)");
          const assets = Array.isArray(data.assets) ? data.assets : [];

          if (dirEl) dirEl.textContent = sandboxDir;
          setBadge(
            "badge-unkernel",
            Boolean(data.unkernel_installed),
            "YES / INSTALLED",
            "READY (0 ASSETS)",
            true
          );

          if (summaryEl) {
            if (assets.length === 0) {
              summaryEl.textContent = "0 assets installed in " + sandboxDir + " (ready for unkernel.wasm)";
            } else {
              summaryEl.textContent = String(assets.length) + " asset(s) installed in " + sandboxDir;
            }
          }

          if (listEl) {
            listEl.innerHTML = "";
            if (assets.length === 0) {
              const li = document.createElement("li");
              li.textContent = "Click Install Alpine (~11 MB) to fetch unkernel.wasm, web.mjs, and alpine.erofs locally.";
              listEl.appendChild(li);
            } else {
              assets.forEach(function (item) {
                const li = document.createElement("li");
                li.textContent = String(item.name) + " (" + String(item.size_mb) + " MB)";
                listEl.appendChild(li);
              });
            }
          }

          if (Array.isArray(data.templates) && data.templates.length > 0) {
            currentTemplates = data.templates;
            renderTemplates(currentTemplates);
          }
          renderHandoffFiles(data.handoff_files || []);
          updateInstallProgressUi(data);
        } catch (err) {
          setBadge("badge-unkernel", false, "YES / INSTALLED", "STATUS ERROR", false);
          if (dirEl) dirEl.textContent = "Error loading /sandbox/status";
          if (summaryEl) summaryEl.textContent = "Failed to load /sandbox/status: " + String(err);
          appendLog("Failed to fetch /sandbox/status: " + String(err));
        }
      }

      function sendInitialReadyWithRetry(attempt) {
        if (initialReadySent) return;
        ensureReplyListenerAttached();
        if (getBridgeDiagnostics().available) {
          initialReadySent = true;
          window.ApolloSandboxBridge.sendReady({ initial: true, origin: window.location.origin });
          return;
        }
        if (attempt === 0) {
          setTimeout(function () { sendInitialReadyWithRetry(1); }, 150);
          return;
        }
        if (attempt === 1) {
          setTimeout(function () { sendInitialReadyWithRetry(2); }, 350);
          return;
        }
        initialReadySent = true;
        window.ApolloSandboxBridge.sendReady({ initial: true, origin: window.location.origin });
      }

      ensureReplyListenerAttached();
      renderCapabilityBadges();
      updateNetworkBadge();
      renderTemplates(currentTemplates);

      const bindClick = function (id, fn) {
        const el = document.getElementById(id);
        if (el) el.addEventListener("click", fn);
      };

      bindClick("btn-test-ping", function () { window.ApolloSandboxBridge.sendPing(); });
      bindClick("btn-refresh-status", function () { loadStatus(); });
      bindClick("installBtn", function () { triggerInstall(false); });
      bindClick("btn-install-callout", function () { triggerInstall(false); });
      bindClick("btn-reinstall-alpine", function () { triggerInstall(true); });
      bindClick("btn-start-vm", function () { bootUnkernelVm(false); });
      bindClick("btn-stop-vm", function () { stopActiveVm("user stop"); });
      bindClick("btn-reset-vm", function () { handleResetCommand(); });
      bindClick("btn-toggle-rail", function () {
        if (studioRailEl) {
          studioRailEl.className = studioRailEl.className.indexOf("collapsed") === -1
            ? "studio-rail collapsed"
            : "studio-rail";
        }
      });
      bindClick("btn-clear-term", function () {
        terminalHistoryText = "";
        if (termEl) termEl.textContent = "";
      });
      bindClick("btn-copy-term", function () {
        const text = (termEl && termEl.textContent) || terminalHistoryText || "";
        try {
          if (typeof navigator !== "undefined" && navigator.clipboard && typeof navigator.clipboard.writeText === "function") {
            navigator.clipboard.writeText(text);
            appendLog("Copied terminal output to clipboard");
          }
        } catch (err) {
          appendLog("Clipboard copy unavailable: " + String(err));
        }
      });
      bindClick("btn-send-chat", function () {
        const excerpt = ((termEl && termEl.textContent) || terminalHistoryText || "").trim().slice(-2000);
        window.ApolloSandboxBridge.askAgent(
          excerpt ? ("Sandbox terminal output:\n" + excerpt) : "Sandbox ready — help me craft a studio script."
        );
      });
      bindClick("btn-handoff-midi", function () {
        const midiFile = stagedHandoffFiles.find(function (f) { return f.kind === "midi"; });
        if (!midiFile) {
          appendLog("No staged .mid file found in /mnt/handoff yet. Run 'Euclidean Rhythm MIDI' first.");
          return;
        }
        window.ApolloSandboxBridge.sendMidiHandoff({ path: midiFile.path, filename: midiFile.name });
      });
      bindClick("btn-handoff-wav", function () {
        const wavFile = stagedHandoffFiles.find(function (f) { return f.kind === "wav"; });
        if (!wavFile) {
          appendLog("No staged .wav file found in /mnt/handoff yet.");
          return;
        }
        window.ApolloSandboxBridge.sendAudioHandoff({ path: wavFile.path, filename: wavFile.name });
      });
      bindClick("btn-send-cmd", function () {
        if (!termInputEl) return;
        const cmd = String(termInputEl.value || "").trim();
        if (!cmd) return;
        termInputEl.value = "";
        if (activeVm && typeof activeVm.write === "function") {
          activeVm.write(cmd + "\n");
        } else {
          executeSandboxScript({ title: "Terminal Command", script: cmd, timeout_s: 15, network: "offline" });
        }
      });

      if (termInputEl && typeof termInputEl.addEventListener === "function") {
        termInputEl.addEventListener("keydown", function (ev) {
          if (ev && ev.key === "Enter") {
            const btn = document.getElementById("btn-send-cmd");
            if (btn && typeof btn.click === "function") btn.click();
          }
        });
      }
      if (allowProxyChk && typeof allowProxyChk.addEventListener === "function") {
        allowProxyChk.addEventListener("change", updateNetworkBadge);
      }

      loadStatus();
      if (typeof document !== "undefined" && document.readyState === "loading" && typeof document.addEventListener === "function") {
        document.addEventListener("DOMContentLoaded", function () {
          sendInitialReadyWithRetry(0);
        });
      } else {
        sendInitialReadyWithRetry(0);
      }
    })();
  </script>
</body>
</html>
"""


class _IsolatedThreadingHTTPServer(ThreadingHTTPServer):
    """ThreadingHTTPServer that avoids Windows SO_REUSEADDR port hijacking."""

    allow_reuse_address = os.name != "nt"
    daemon_threads = True


def _bind_local_server(
    host: str,
    preferred_port: int,
    handler_cls: type[BaseHTTPRequestHandler],
    forbidden_port: Optional[int] = None,
) -> Tuple[_IsolatedThreadingHTTPServer, int]:
    """Bind a ThreadingHTTPServer on ``(host, preferred_port)`` with ephemeral fallback."""
    target_port = int(preferred_port)
    if target_port < 0 or target_port > 65535:
        target_port = 0
    if forbidden_port is not None and target_port != 0 and target_port == forbidden_port:
        target_port = 0

    try:
        server = _IsolatedThreadingHTTPServer((host, target_port), handler_cls)
    except OSError:
        server = _IsolatedThreadingHTTPServer((host, 0), handler_cls)

    bound_port = int(server.server_address[1])
    if forbidden_port is not None and bound_port == forbidden_port:
        server.server_close()
        server = _IsolatedThreadingHTTPServer((host, 0), handler_cls)
        bound_port = int(server.server_address[1])

    return server, bound_port


def _make_docs_handler(docs_html: bytes) -> type[BaseHTTPRequestHandler]:
    class _DocsRequestHandler(BaseHTTPRequestHandler):
        def log_message(self, format: str, *args: Any) -> None:  # noqa: A002
            return None

        def _send_payload(
            self,
            status: int,
            content_type: str,
            body: bytes,
            head_only: bool = False,
        ) -> None:
            self.send_response(status)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            if not head_only and body:
                self.wfile.write(body)

        def _dispatch(self, head_only: bool = False) -> None:
            parsed = urllib.parse.urlsplit(self.path)
            path = parsed.path or "/"
            if path in ("/", "/docs", "/docs/"):
                self._send_payload(HTTPStatus.OK, "text/html; charset=utf-8", docs_html, head_only=head_only)
                return
            if path == "/health":
                body = json.dumps({"status": "ok"}).encode("utf-8")
                self._send_payload(HTTPStatus.OK, "application/json; charset=utf-8", body, head_only=head_only)
                return
            body = json.dumps({"error": "not_found"}).encode("utf-8")
            self._send_payload(HTTPStatus.NOT_FOUND, "application/json; charset=utf-8", body, head_only=head_only)

        def do_GET(self) -> None:  # noqa: N802
            self._dispatch(head_only=False)

        def do_HEAD(self) -> None:  # noqa: N802
            self._dispatch(head_only=True)

    return _DocsRequestHandler


def _build_sandbox_status_payload(
    sandbox_dir: Path,
    installer: SandboxInstaller,
) -> Dict[str, Any]:
    installed, assets = scan_sandbox_assets(sandbox_dir)
    inst_status = installer.get_status()
    handoff_files = scan_sandbox_handoff_files(sandbox_dir)
    return {
        "sandbox_dir": str(sandbox_dir),
        "unkernel_installed": installed,
        "runtime_ready": bool(inst_status.get("runtime_ready", is_unkernel_runtime_ready(sandbox_dir))),
        "assets": assets,
        "coop_coep_enabled": True,
        "install_state": str(inst_status["state"]),
        "install_progress": int(inst_status["progress_pct"]),
        "install_message": str(inst_status["message"]),
        "install_bytes_downloaded": int(inst_status["bytes_downloaded"]),
        "install_total_bytes": int(inst_status["total_bytes"]),
        "unkernel_tag": str(inst_status["tag"]),
        "handoff_dir": str(sandbox_dir / "handoff"),
        "handoff_files": handoff_files,
        "templates": DEFAULT_SANDBOX_TEMPLATES,
        "net_default": "offline",
        "persist_opfs_default": False,
    }


def _make_sandbox_handler(
    sandbox_html: bytes,
    sandbox_dir_provider: Callable[[], Path],
    installer_provider: Callable[[], SandboxInstaller],
) -> type[BaseHTTPRequestHandler]:
    class _SandboxRequestHandler(BaseHTTPRequestHandler):
        def log_message(self, format: str, *args: Any) -> None:  # noqa: A002
            return None

        def _write_isolation_headers(self) -> None:
            self.send_header("Cross-Origin-Opener-Policy", COOP_HEADER_VALUE)
            self.send_header("Cross-Origin-Embedder-Policy", COEP_HEADER_VALUE)
            self.send_header("Cross-Origin-Resource-Policy", CORP_HEADER_VALUE)
            self.send_header("Cache-Control", NO_STORE_HEADER_VALUE)

        def _send_payload(
            self,
            status: int,
            content_type: str,
            body: bytes,
            head_only: bool = False,
            extra_headers: Optional[Dict[str, str]] = None,
        ) -> None:
            self.send_response(status)
            self._write_isolation_headers()
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(body)))
            if extra_headers:
                for k, v in extra_headers.items():
                    self.send_header(k, v)
            self.end_headers()
            if not head_only and body:
                self.wfile.write(body)

        def _send_json(
            self,
            status: int,
            data: Dict[str, Any],
            head_only: bool = False,
        ) -> None:
            body = json.dumps(data).encode("utf-8")
            self._send_payload(status, "application/json; charset=utf-8", body, head_only=head_only)

        def _serve_asset(self, resolved_path: Path, head_only: bool) -> None:
            try:
                total_size = resolved_path.stat().st_size
            except OSError:
                self._send_json(HTTPStatus.NOT_FOUND, {"error": "not_found"}, head_only=head_only)
                return

            mime = _guess_asset_mime(resolved_path)
            range_hdr = self.headers.get("Range")

            if range_hdr is not None:
                parsed_range, ok = parse_http_byte_range(range_hdr, total_size)
                if not ok or parsed_range is None:
                    self.send_response(HTTPStatus.REQUESTED_RANGE_NOT_SATISFIABLE)
                    self._write_isolation_headers()
                    self.send_header("Accept-Ranges", "bytes")
                    self.send_header("Content-Range", f"bytes */{total_size}")
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return

                start, end = parsed_range
                length = end - start + 1
                self.send_response(HTTPStatus.PARTIAL_CONTENT)
                self._write_isolation_headers()
                self.send_header("Accept-Ranges", "bytes")
                self.send_header("Content-Type", mime)
                self.send_header("Content-Range", f"bytes {start}-{end}/{total_size}")
                self.send_header("Content-Length", str(length))
                self.end_headers()
                if head_only or length <= 0:
                    return
                try:
                    with open(resolved_path, "rb") as handle:
                        handle.seek(start)
                        remaining = length
                        while remaining > 0:
                            chunk = handle.read(min(_STREAM_CHUNK_BYTES, remaining))
                            if not chunk:
                                break
                            self.wfile.write(chunk)
                            remaining -= len(chunk)
                except OSError:
                    return
                return

            # Standard full-file 200 OK with Accept-Ranges: bytes
            self.send_response(HTTPStatus.OK)
            self._write_isolation_headers()
            self.send_header("Accept-Ranges", "bytes")
            self.send_header("Content-Type", mime)
            self.send_header("Content-Length", str(total_size))
            self.end_headers()
            if head_only or total_size <= 0:
                return
            try:
                with open(resolved_path, "rb") as handle:
                    while True:
                        chunk = handle.read(_STREAM_CHUNK_BYTES)
                        if not chunk:
                            break
                        self.wfile.write(chunk)
            except OSError:
                return

        def _read_json_body(self, max_bytes: int) -> Tuple[Optional[Dict[str, Any]], int, str]:
            raw_len = self.headers.get("Content-Length", "0").strip()
            try:
                content_len = int(raw_len) if raw_len else 0
            except ValueError:
                return None, HTTPStatus.BAD_REQUEST, "invalid_content_length"
            if content_len < 0:
                return None, HTTPStatus.BAD_REQUEST, "invalid_content_length"
            if content_len > max_bytes:
                return None, HTTPStatus.REQUEST_ENTITY_TOO_LARGE, "payload_too_large"
            if content_len == 0:
                return {}, HTTPStatus.OK, ""
            raw_body = self.rfile.read(content_len)
            try:
                parsed = json.loads(raw_body.decode("utf-8"))
            except (UnicodeDecodeError, json.JSONDecodeError):
                return None, HTTPStatus.BAD_REQUEST, "invalid_json"
            if not isinstance(parsed, dict):
                return None, HTTPStatus.BAD_REQUEST, "expected_json_object"
            return parsed, HTTPStatus.OK, ""

        def _dispatch(self, head_only: bool = False) -> None:
            parsed = urllib.parse.urlsplit(self.path)
            path = parsed.path or "/"

            if path in ("/", "/sandbox", "/sandbox/"):
                self._send_payload(HTTPStatus.OK, "text/html; charset=utf-8", sandbox_html, head_only=head_only)
                return

            if path == "/health":
                self._send_json(
                    HTTPStatus.OK,
                    {"status": "ok", "coop_coep_enabled": True},
                    head_only=head_only,
                )
                return

            if path == "/sandbox/status":
                current_dir = sandbox_dir_provider()
                payload = _build_sandbox_status_payload(current_dir, installer_provider())
                self._send_json(HTTPStatus.OK, payload, head_only=head_only)
                return

            asset_prefix = "/sandbox/assets/"
            if path.startswith(asset_prefix):
                rel_raw = path[len(asset_prefix):]
                current_dir = sandbox_dir_provider()
                resolved_path, status_code = _resolve_safe_asset_path(current_dir, rel_raw)
                if resolved_path is None:
                    err_label = "forbidden" if status_code == HTTPStatus.FORBIDDEN else "not_found"
                    self._send_json(status_code, {"error": err_label}, head_only=head_only)
                    return
                self._serve_asset(resolved_path, head_only=head_only)
                return

            self._send_json(HTTPStatus.NOT_FOUND, {"error": "not_found"}, head_only=head_only)

        def do_GET(self) -> None:  # noqa: N802
            self._dispatch(head_only=False)

        def do_HEAD(self) -> None:  # noqa: N802
            self._dispatch(head_only=True)

        def do_POST(self) -> None:  # noqa: N802
            parsed = urllib.parse.urlsplit(self.path)
            path = parsed.path or "/"

            if path == "/sandbox/install":
                body, err_status, err_code = self._read_json_body(max_bytes=16384)
                if body is None:
                    self._send_json(err_status, {"ok": False, "error": err_code})
                    return
                force = bool(body.get("force", False))
                inst_status = installer_provider().start_install(force=force)
                code = HTTPStatus.OK if inst_status.get("state") == "installed" else HTTPStatus.ACCEPTED
                self._send_json(code, {"ok": True, **inst_status})
                return

            if path == "/sandbox/reset":
                current_dir = sandbox_dir_provider()
                result = reset_sandbox_handoff(current_dir)
                self._send_json(HTTPStatus.OK, {**result, "handoff_files": []})
                return

            if path == "/sandbox/handoff":
                body, err_status, err_code = self._read_json_body(max_bytes=_MAX_HANDOFF_JSON_BODY_BYTES)
                if body is None:
                    self._send_json(err_status, {"ok": False, "error": err_code})
                    return
                status_code, resp_obj = validate_and_save_handoff(
                    sandbox_dir_provider(),
                    kind=str(body.get("kind") or ""),
                    filename=str(body.get("filename") or ""),
                    data_base64=str(body.get("data_base64") or ""),
                )
                self._send_json(status_code, resp_obj)
                return

            self._send_json(HTTPStatus.METHOD_NOT_ALLOWED, {"error": "method_not_allowed"})

    return _SandboxRequestHandler


class BrowserHostServer:
    """
    Manages Apollo's two strictly isolated localhost HTTP servers:
    - Local Docs Server (``127.0.0.1:<docs_port>``)
    - Isolated COOP/COEP Sandbox Server (``127.0.0.1:<sandbox_port>``)
    """

    def __init__(
        self,
        host: str = DEFAULT_BROWSER_HOST,
        docs_port: Optional[int] = None,
        sandbox_port: Optional[int] = None,
        sandbox_dir: Optional[str | Path] = None,
        installer: Optional[SandboxInstaller] = None,
    ) -> None:
        self._host = host or DEFAULT_BROWSER_HOST
        self._preferred_docs_port = (
            DEFAULT_DOCS_PORT
            if docs_port is None
            else int(docs_port)
        )
        self._preferred_sandbox_port = (
            DEFAULT_SANDBOX_PORT
            if sandbox_port is None
            else int(sandbox_port)
        )
        self._sandbox_dir = resolve_sandbox_dir(sandbox_dir)
        self._installer = installer or SandboxInstaller(self._sandbox_dir)

        self._lock = threading.RLock()
        self._docs_server: Optional[_IsolatedThreadingHTTPServer] = None
        self._sandbox_server: Optional[_IsolatedThreadingHTTPServer] = None
        self._docs_thread: Optional[threading.Thread] = None
        self._sandbox_thread: Optional[threading.Thread] = None
        self._docs_port: int = 0
        self._sandbox_port: int = 0
        self._running: bool = False

    @property
    def host(self) -> str:
        return self._host

    @property
    def is_running(self) -> bool:
        with self._lock:
            return self._running

    @property
    def docs_port(self) -> int:
        with self._lock:
            return self._docs_port

    @property
    def sandbox_port(self) -> int:
        with self._lock:
            return self._sandbox_port

    @property
    def sandbox_dir(self) -> Path:
        return self._sandbox_dir

    @property
    def installer(self) -> SandboxInstaller:
        return self._installer

    @property
    def docs_url(self) -> str:
        port = self.docs_port
        return f"http://{self._host}:{port}/docs" if port > 0 else ""

    @property
    def sandbox_origin(self) -> str:
        port = self.sandbox_port
        return f"http://{self._host}:{port}" if port > 0 else ""

    @property
    def sandbox_url(self) -> str:
        origin = self.sandbox_origin
        return f"{origin}/sandbox" if origin else ""

    def start(self) -> "BrowserHostServer":
        """Start both isolated HTTP origins on background daemon threads (idempotent)."""
        with self._lock:
            if self._running:
                return self

            docs_html = render_docs_html().encode("utf-8")
            sandbox_html = render_sandbox_html().encode("utf-8")

            docs_handler = _make_docs_handler(docs_html)
            sandbox_handler = _make_sandbox_handler(
                sandbox_html,
                lambda: self._sandbox_dir,
                lambda: self._installer,
            )

            docs_srv, bound_docs_port = _bind_local_server(
                self._host,
                self._preferred_docs_port,
                docs_handler,
            )
            try:
                sandbox_srv, bound_sandbox_port = _bind_local_server(
                    self._host,
                    self._preferred_sandbox_port,
                    sandbox_handler,
                    forbidden_port=bound_docs_port,
                )
            except Exception:
                docs_srv.server_close()
                raise

            self._docs_server = docs_srv
            self._sandbox_server = sandbox_srv
            self._docs_port = bound_docs_port
            self._sandbox_port = bound_sandbox_port

            self._docs_thread = threading.Thread(
                target=docs_srv.serve_forever,
                kwargs={"poll_interval": 0.1},
                name="ApolloDocsHTTP",
                daemon=True,
            )
            self._sandbox_thread = threading.Thread(
                target=sandbox_srv.serve_forever,
                kwargs={"poll_interval": 0.1},
                name="ApolloSandboxHTTP",
                daemon=True,
            )
            self._docs_thread.start()
            self._sandbox_thread.start()
            self._running = True
            return self

    def ensure_started(self) -> "BrowserHostServer":
        """Ensure both origins are running and return self."""
        return self.start()

    def stop(self) -> None:
        """Stop both HTTP servers promptly and release their sockets."""
        with self._lock:
            docs_srv = self._docs_server
            sandbox_srv = self._sandbox_server
            docs_thread = self._docs_thread
            sandbox_thread = self._sandbox_thread

            self._docs_server = None
            self._sandbox_server = None
            self._docs_thread = None
            self._sandbox_thread = None
            self._docs_port = 0
            self._sandbox_port = 0
            self._running = False

        for srv in (docs_srv, sandbox_srv):
            if srv is not None:
                try:
                    srv.shutdown()
                except Exception:
                    pass
                try:
                    srv.server_close()
                except Exception:
                    pass

        for thread in (docs_thread, sandbox_thread):
            if thread is not None and thread.is_alive():
                thread.join(timeout=2.0)

    def get_sandbox_status(self) -> Dict[str, Any]:
        """Return live `/sandbox/status` payload for the configured sandbox directory."""
        return _build_sandbox_status_payload(self._sandbox_dir, self._installer)

    def get_browser_info(self) -> Dict[str, Any]:
        """Return the frozen Slice 3 `/agent/browser/info_response` JSON payload."""
        self.ensure_started()
        docs_url = self.docs_url
        sandbox_origin = self.sandbox_origin
        sandbox_url = self.sandbox_url
        unkernel_installed, _ = scan_sandbox_assets(self._sandbox_dir)
        return {
            "schema_version": AGENT_RUNTIME_SCHEMA_VERSION,
            "docs_url": docs_url,
            "sandbox_url": sandbox_url,
            "sandbox_origin": sandbox_origin,
            "sandbox_dir": str(self._sandbox_dir),
            "unkernel_installed": unkernel_installed,
            "coop_coep_enabled": True,
            "bookmarks": default_browser_bookmarks(docs_url),
        }

    def __enter__(self) -> "BrowserHostServer":
        return self.start()

    def __exit__(self, exc_type: Any, exc: Any, tb: Any) -> None:
        self.stop()
