"""
Local Studio Docs & Isolated COOP/COEP Wasm Sandbox Origin Host (Slice 3).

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
   - Serves ``/sandbox`` (dark-themed Apollo Wasm Linux / ``unkernel`` readiness host
     with live ``crossOriginIsolated``, ``SharedArrayBuffer``, JSPI checks and
     ``window.ApolloSandboxBridge`` WebView2 ``postMessage`` helper).
   - Serves ``/sandbox/status`` (JSON asset manifest & ``unkernel_installed`` status).
   - Serves ``/sandbox/assets/<filename>`` with strict ``Path.resolve()`` containment
     checks blocking traversal, drive letters, and escaping symlinks.
"""

from __future__ import annotations

from http import HTTPStatus
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
import mimetypes
import os
from pathlib import Path
import threading
from typing import Any, Dict, List, Optional, Tuple
import urllib.parse

from .contracts import AGENT_RUNTIME_SCHEMA_VERSION

DEFAULT_BROWSER_HOST = "127.0.0.1"
DEFAULT_DOCS_PORT = 18421
DEFAULT_SANDBOX_PORT = 18422

COOP_HEADER_VALUE = "same-origin"
COEP_HEADER_VALUE = "require-corp"
CORP_HEADER_VALUE = "same-origin"
NO_STORE_HEADER_VALUE = "no-store"

_UNKERNEL_ASSET_SUFFIXES = (".wasm", ".img")

_CUSTOM_MIME_TYPES: Dict[str, str] = {
    ".wasm": "application/wasm",
    ".js": "application/javascript; charset=utf-8",
    ".mjs": "application/javascript; charset=utf-8",
    ".json": "application/json; charset=utf-8",
    ".html": "text/html; charset=utf-8",
    ".css": "text/css; charset=utf-8",
    ".img": "application/octet-stream",
    ".bin": "application/octet-stream",
    ".mid": "audio/midi",
    ".midi": "audio/midi",
    ".wav": "audio/wav",
}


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


def _is_strictly_inside(candidate: Path, root: Path) -> bool:
    """Return True iff ``candidate`` is strictly contained within ``root``."""
    try:
        candidate.relative_to(root)
    except ValueError:
        return False
    return candidate != root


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
        <li><strong>Safe MIDI Edits:</strong> transpose notes, scale velocities, and quantize tracks — destructive actions are strictly blocked and every batch wraps in 1-step Undo.</li>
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
        <li><strong>Pop Out / Dock &amp; Sandbox:</strong> Float the browser into a resizable window or switch to the isolated COOP/COEP <code>Sandbox</code> origin for Wasm Linux (<code>unkernel</code>) tools.</li>
      </ul>
    </section>
  </main>

  <footer>Apollo Studio Local Docs Origin &bull; Offline-First &bull; Schema v1</footer>
</body>
</html>
"""


def render_sandbox_html() -> str:
    """Return dark-themed COOP/COEP Wasm Linux (unkernel-ready) Sandbox Host HTML."""
    return r"""<!DOCTYPE html>
<html lang="en">
<head>
  <meta charset="utf-8" />
  <meta name="viewport" content="width=device-width, initial-scale=1" />
  <title>Apollo Wasm Linux Sandbox Host (unkernel-ready)</title>
  <style>
    :root {
      --bg: #0b0f14;
      --surface: #141a22;
      --surface-alt: #1b2430;
      --border: #2c3746;
      --text: #e6edf3;
      --muted: #8b949e;
      --accent: #58a6ff;
      --ok: #2ecc71;
      --warn: #f39c12;
      --err: #f85149;
    }
    * { box-sizing: border-box; }
    body {
      margin: 0;
      padding: 22px 26px 40px;
      background: var(--bg);
      color: var(--text);
      font-family: "Segoe UI", -apple-system, BlinkMacSystemFont, Roboto, Helvetica, Arial, sans-serif;
      line-height: 1.5;
    }
    .container { max-width: 980px; margin: 0 auto; }
    header {
      padding: 18px 22px;
      background: linear-gradient(135deg, #141a22 0%, #152130 100%);
      border: 1px solid var(--border);
      border-radius: 12px;
      margin-bottom: 18px;
    }
    header h1 { margin: 0 0 6px; font-size: 21px; }
    header p { margin: 0; color: var(--muted); font-size: 13.5px; }
    .grid {
      display: grid;
      grid-template-columns: repeat(auto-fit, minmax(260px, 1fr));
      gap: 14px;
      margin-bottom: 16px;
    }
    .card {
      background: var(--surface);
      border: 1px solid var(--border);
      border-radius: 12px;
      padding: 16px 18px;
    }
    .card h2 {
      margin: 0 0 10px;
      font-size: 14.5px;
      color: var(--accent);
      text-transform: uppercase;
      letter-spacing: 0.5px;
    }
    .badge-row {
      display: flex;
      justify-content: space-between;
      align-items: center;
      padding: 8px 0;
      border-bottom: 1px solid rgba(44, 55, 70, 0.65);
      font-size: 13px;
    }
    .badge-row:last-child { border-bottom: none; }
    .pill {
      display: inline-block;
      padding: 3px 10px;
      border-radius: 999px;
      font-size: 11.5px;
      font-weight: 700;
      letter-spacing: 0.35px;
    }
    .pill.ok { color: var(--ok); background: rgba(46, 204, 113, 0.18); border: 1px solid rgba(46, 204, 113, 0.65); }
    .pill.warn { color: var(--warn); background: rgba(243, 156, 18, 0.16); border: 1px solid rgba(243, 156, 18, 0.55); }
    .pill.err { color: var(--err); background: rgba(248, 81, 73, 0.16); border: 1px solid rgba(248, 81, 73, 0.55); }
    code {
      background: var(--surface-alt);
      border: 1px solid var(--border);
      border-radius: 5px;
      padding: 2px 6px;
      font-family: Consolas, "Cascadia Code", monospace;
      font-size: 12px;
      color: #c9d1d9;
      word-break: break-all;
    }
    button {
      background: var(--accent);
      color: #091018;
      border: none;
      border-radius: 8px;
      padding: 9px 14px;
      font-weight: 700;
      font-size: 13px;
      cursor: pointer;
    }
    button:hover { filter: brightness(1.08); }
    button.secondary {
      background: var(--surface-alt);
      color: var(--text);
      border: 1px solid var(--border);
      margin-left: 8px;
    }
    #asset-summary {
      margin-top: 8px;
      font-size: 12.5px;
      color: var(--text);
    }
    #asset-list {
      margin: 8px 0 0;
      padding-left: 18px;
      font-size: 12.5px;
      color: var(--muted);
    }
    #bridge-log {
      margin-top: 12px;
      background: #080b0f;
      border: 1px solid var(--border);
      border-radius: 8px;
      padding: 10px 12px;
      font-family: Consolas, "Cascadia Code", monospace;
      font-size: 12px;
      color: #a5d6ff;
      min-height: 88px;
      max-height: 200px;
      overflow-y: auto;
      white-space: pre-wrap;
    }
  </style>
</head>
<body>
  <div class="container">
    <header>
      <h1>Apollo Wasm Linux Sandbox Host (<code>unkernel</code>-ready)</h1>
      <p>Strictly isolated localhost origin serving <code>Cross-Origin-Opener-Policy: same-origin</code> &amp; <code>Cross-Origin-Embedder-Policy: require-corp</code>.</p>
    </header>

    <div class="grid">
      <div class="card">
        <h2>Browser Runtime Isolation</h2>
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
      </div>

      <div class="card">
        <h2>Local unkernel Assets</h2>
        <div class="badge-row">
          <span>unkernel Runtime Status</span>
          <span id="badge-unkernel" class="pill warn">SCANNING</span>
        </div>
        <div style="margin-top:8px; font-size:12.5px; color:var(--muted);">
          Sandbox Directory:<br />
          <code id="sandbox-dir-val">Checking /sandbox/status...</code>
        </div>
        <div id="asset-summary">Scanning local sandbox directory...</div>
        <ul id="asset-list"></ul>
      </div>
    </div>

    <div class="card">
      <h2>Apollo WebView2 PostMessage Bridge</h2>
      <p style="margin:0 0 12px; font-size:13px; color:var(--muted);">
        Exposes <code>window.ApolloSandboxBridge</code> for <code>sandbox_ready</code>, <code>midi_handoff</code>, <code>audio_handoff</code>, and <code>ask_agent</code> messages over <code>window.chrome?.webview?.postMessage</code>.
      </p>
      <div>
        <button id="btn-test-ping" type="button">Send Test Ping to Apollo</button>
        <button id="btn-refresh-status" type="button" class="secondary">Refresh Asset Status</button>
      </div>
      <div id="bridge-log">Bridge initialized. Ready for sandbox messages.</div>
    </div>
  </div>

  <script>
    (function () {
      const logEl = document.getElementById("bridge-log");
      let pingCounter = 0;
      let attachedBackendRef = null;
      let initialReadySent = false;
      const seenReplyKeys = new Set();

      function appendLog(line) {
        if (!logEl) return;
        const ts = new Date().toISOString().split("T")[1].replace("Z", "");
        logEl.textContent += "\n[" + ts + "] " + line;
        logEl.scrollTop = logEl.scrollHeight;
      }

      function setBadge(id, ok, labelOk, labelFail, warnOnly) {
        const el = document.getElementById(id);
        if (!el) return;
        el.textContent = ok ? labelOk : labelFail;
        el.className = "pill " + (ok ? "ok" : (warnOnly ? "warn" : "err"));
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

      function ensureReplyListenerAttached() {
        try {
          if (window.__JUCE__ && window.__JUCE__.backend && typeof window.__JUCE__.backend.addEventListener === "function") {
            if (attachedBackendRef === window.__JUCE__.backend) {
              return true;
            }
            window.__JUCE__.backend.addEventListener("apollo_sandbox_reply", function (reply) {
              handleHostReply(reply);
            });
            attachedBackendRef = window.__JUCE__.backend;
            return true;
          }
        } catch (err) {
          appendLog("Failed to attach apollo_sandbox_reply listener: " + String(err));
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
        askAgent: function (prompt, extra) {
          return postMessageToApollo(Object.assign({ type: "ask_agent", prompt: String(prompt || "") }, extra || {}));
        },
        onHostReply: handleHostReply,
        attachHostListeners: ensureReplyListenerAttached,
        attachReplyListener: ensureReplyListenerAttached,
        hasNativeBridge: function () {
          return getBridgeDiagnostics().available;
        },
        diagnostics: getBridgeDiagnostics,
        capabilities: computeCapabilities
      };

      ensureReplyListenerAttached();
      renderCapabilityBadges();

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
              li.textContent = "Drop unkernel.wasm and rootfs.img into the sandbox directory above, then click Refresh Asset Status.";
              listEl.appendChild(li);
            } else {
              assets.forEach(function (item) {
                const li = document.createElement("li");
                li.textContent = String(item.name) + " (" + String(item.size_mb) + " MB)";
                listEl.appendChild(li);
              });
            }
          }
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

      const pingBtn = document.getElementById("btn-test-ping");
      if (pingBtn) {
        pingBtn.addEventListener("click", function () {
          window.ApolloSandboxBridge.sendPing();
        });
      }

      const refreshBtn = document.getElementById("btn-refresh-status");
      if (refreshBtn) {
        refreshBtn.addEventListener("click", function () {
          loadStatus();
        });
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


def _make_sandbox_handler(
    sandbox_html: bytes,
    sandbox_dir_provider: Any,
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
        ) -> None:
            self.send_response(status)
            self._write_isolation_headers()
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            if not head_only and body:
                self.wfile.write(body)

        def _send_json(self, status: int, data: Dict[str, Any], head_only: bool = False) -> None:
            body = json.dumps(data).encode("utf-8")
            self._send_payload(status, "application/json; charset=utf-8", body, head_only=head_only)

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
                current_dir: Path = sandbox_dir_provider()
                installed, assets = scan_sandbox_assets(current_dir)
                self._send_json(
                    HTTPStatus.OK,
                    {
                        "sandbox_dir": str(current_dir),
                        "unkernel_installed": installed,
                        "assets": assets,
                        "coop_coep_enabled": True,
                    },
                    head_only=head_only,
                )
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
                try:
                    data = resolved_path.read_bytes()
                except OSError:
                    self._send_json(HTTPStatus.NOT_FOUND, {"error": "not_found"}, head_only=head_only)
                    return
                mime = _guess_asset_mime(resolved_path)
                self._send_payload(HTTPStatus.OK, mime, data, head_only=head_only)
                return

            self._send_json(HTTPStatus.NOT_FOUND, {"error": "not_found"}, head_only=head_only)

        def do_GET(self) -> None:  # noqa: N802
            self._dispatch(head_only=False)

        def do_HEAD(self) -> None:  # noqa: N802
            self._dispatch(head_only=True)

        def do_POST(self) -> None:  # noqa: N802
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
            sandbox_handler = _make_sandbox_handler(sandbox_html, lambda: self._sandbox_dir)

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
        installed, assets = scan_sandbox_assets(self._sandbox_dir)
        return {
            "sandbox_dir": str(self._sandbox_dir),
            "unkernel_installed": installed,
            "assets": assets,
            "coop_coep_enabled": True,
        }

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
