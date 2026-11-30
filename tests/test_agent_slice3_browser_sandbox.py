"""
Comprehensive Slice 3 tests for Apollo's Local Studio Docs & Isolated COOP/COEP
Wasm Sandbox Origin Host:
1. Local Docs origin (`/docs`, `/health`) serves offline dark HTML WITHOUT COOP/COEP
2. Isolated Sandbox origin (`/sandbox`, `/sandbox/status`, `/sandbox/assets/<name>`)
   runs on a strictly distinct origin (`docs_port != sandbox_port`) and sets exact
   COOP/COEP/CORP/Cache-Control headers on every response
3. Asset scanning (`*.wasm`, `rootfs*.img`) & safe serving with `CORP: same-origin`
4. Strict path-traversal & escape rejection (raw `..`, `%2e%2e`, backslashes, drive
   letters, absolute paths, escaping symlinks)
5. Port-busy fallback, distinct-origin enforcement, and clean `stop()` socket release
6. `AgentModuleRegistry` enables `rail_tab.browser_webview2` (v1.0.0) and registers
   `sandbox.unkernel_wasm` (`kind="sandbox"`, `enabled=False`, `slice_target="slice_3_5"`)
7. OSC `/agent/browser/info` handler emits exact frozen `/agent/browser/info_response`
   payload and tears down cleanly in `MusicGenOSCServer.stop()`
"""

from __future__ import annotations

import http.client
import json
from pathlib import Path
import re
import shutil
import socket
import subprocess
from typing import Any, List
import urllib.request

import pytest

from multimodal_gen.agent_runtime import (
    AgentModuleRegistry,
    BrowserHostServer,
    COEP_HEADER_VALUE,
    COOP_HEADER_VALUE,
    CORP_HEADER_VALUE,
    resolve_sandbox_dir,
)
from multimodal_gen.agent_runtime.browser_host import _resolve_safe_asset_path
from multimodal_gen.server.config import OSCAddresses, SCHEMA_VERSION, ServerConfig
from multimodal_gen.server.osc_server import MusicGenOSCServer


def _http_get(port: int, raw_path: str, method: str = "GET") -> tuple[int, dict[str, str], bytes]:
    """Perform a raw HTTP request against 127.0.0.1:<port> without client-side path normalization."""
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5.0)
    try:
        conn.request(method, raw_path)
        resp = conn.getresponse()
        body = resp.read()
        headers = {k.lower(): v for k, v in resp.getheaders()}
        return resp.status, headers, body
    finally:
        conn.close()


# =============================================================================
# 1. Docs Origin (No COOP/COEP) & Isolated COOP/COEP Sandbox Origin
# =============================================================================


def test_docs_and_sandbox_origins_headers_and_html(tmp_path: Path):
    sandbox_dir = tmp_path / "sandboxes"
    sandbox_dir.mkdir()

    with BrowserHostServer(docs_port=0, sandbox_port=0, sandbox_dir=sandbox_dir) as host:
        assert host.is_running is True
        assert host.docs_port > 0
        assert host.sandbox_port > 0
        assert host.docs_port != host.sandbox_port
        assert host.docs_url == f"http://127.0.0.1:{host.docs_port}/docs"
        assert host.sandbox_origin == f"http://127.0.0.1:{host.sandbox_port}"
        assert host.sandbox_url == f"http://127.0.0.1:{host.sandbox_port}/sandbox"

        # /docs returns HTTP 200 HTML WITHOUT COOP / COEP headers
        status, headers, body = _http_get(host.docs_port, "/docs")
        assert status == 200
        assert "text/html" in headers.get("content-type", "")
        assert "cross-origin-opener-policy" not in headers
        assert "cross-origin-embedder-policy" not in headers
        html_text = body.decode("utf-8")
        for expected_topic in (
            "Chat Agent",
            "Agency Modes",
            "DAW Direct Tools",
            "Live Sampler",
            "Audio Tracks",
            "Browser",
        ):
            assert expected_topic in html_text

        # /health on docs origin
        h_status, _, h_body = _http_get(host.docs_port, "/health")
        assert h_status == 200
        assert json.loads(h_body.decode("utf-8")) == {"status": "ok"}

        # /sandbox returns HTTP 200 HTML WITH exact COOP/COEP/CORP/Cache-Control headers
        sb_status, sb_headers, sb_body = _http_get(host.sandbox_port, "/sandbox")
        assert sb_status == 200
        assert "text/html" in sb_headers.get("content-type", "")
        assert sb_headers.get("cross-origin-opener-policy") == COOP_HEADER_VALUE == "same-origin"
        assert sb_headers.get("cross-origin-embedder-policy") == COEP_HEADER_VALUE == "require-corp"
        assert sb_headers.get("cross-origin-resource-policy") == CORP_HEADER_VALUE == "same-origin"
        assert sb_headers.get("cache-control") == "no-store"

        sb_html = sb_body.decode("utf-8")
        for marker in (
            "window.crossOriginIsolated",
            "SharedArrayBuffer",
            "WebAssembly.Suspending",
            "/sandbox/status",
            "window.ApolloSandboxBridge",
            "postMessage",
            "sandbox_ready",
            "midi_handoff",
            "audio_handoff",
            "ask_agent",
            "Send Test Ping to Apollo",
        ):
            assert marker in sb_html

        # 404 on sandbox origin STILL carries COOP/COEP/CORP/Cache-Control
        nf_status, nf_headers, _ = _http_get(host.sandbox_port, "/does-not-exist")
        assert nf_status == 404
        assert nf_headers.get("cross-origin-opener-policy") == "same-origin"
        assert nf_headers.get("cross-origin-embedder-policy") == "require-corp"
        assert nf_headers.get("cross-origin-resource-policy") == "same-origin"
        assert nf_headers.get("cache-control") == "no-store"


# =============================================================================
# 2. Sandbox Asset Detection (`/sandbox/status`) & Safe Asset Serving
# =============================================================================


def test_sandbox_status_detects_wasm_and_img_and_serves_assets_with_corp(tmp_path: Path):
    sandbox_dir = tmp_path / "sb_assets"
    sandbox_dir.mkdir()

    with BrowserHostServer(docs_port=0, sandbox_port=0, sandbox_dir=sandbox_dir) as host:
        # Empty directory -> unkernel_installed == False
        s0, h0, b0 = _http_get(host.sandbox_port, "/sandbox/status")
        assert s0 == 200
        assert h0.get("cross-origin-opener-policy") == "same-origin"
        assert h0.get("cross-origin-embedder-policy") == "require-corp"
        assert h0.get("cross-origin-resource-policy") == "same-origin"
        assert h0.get("cache-control") == "no-store"
        data0 = json.loads(b0.decode("utf-8"))
        assert data0["sandbox_dir"] == str(sandbox_dir)
        assert data0["unkernel_installed"] is False
        assert data0["assets"] == []
        assert data0["coop_coep_enabled"] is True

        # Place mock unkernel.wasm & rootfs.img inside sandbox_dir
        wasm_bytes = b"\x00asm\x01\x00\x00\x00mock_unkernel_payload"
        img_bytes = b"ROOTFS_EXT2_MOCK_IMAGE_0123456789" * 64
        (sandbox_dir / "unkernel.wasm").write_bytes(wasm_bytes)
        (sandbox_dir / "rootfs.img").write_bytes(img_bytes)

        s1, _, b1 = _http_get(host.sandbox_port, "/sandbox/status")
        assert s1 == 200
        data1 = json.loads(b1.decode("utf-8"))
        assert data1["unkernel_installed"] is True
        assert data1["coop_coep_enabled"] is True
        asset_map = {a["name"]: a["size_mb"] for a in data1["assets"]}
        assert "unkernel.wasm" in asset_map
        assert "rootfs.img" in asset_map
        assert isinstance(asset_map["unkernel.wasm"], float)

        # Serve /sandbox/assets/unkernel.wasm with exact bytes & CORP: same-origin
        a_status, a_headers, a_body = _http_get(host.sandbox_port, "/sandbox/assets/unkernel.wasm")
        assert a_status == 200
        assert a_body == wasm_bytes
        assert a_headers.get("content-type") == "application/wasm"
        assert a_headers.get("cross-origin-opener-policy") == "same-origin"
        assert a_headers.get("cross-origin-embedder-policy") == "require-corp"
        assert a_headers.get("cross-origin-resource-policy") == "same-origin"
        assert a_headers.get("cache-control") == "no-store"

        # Serve /sandbox/assets/rootfs.img
        i_status, i_headers, i_body = _http_get(host.sandbox_port, "/sandbox/assets/rootfs.img")
        assert i_status == 200
        assert i_body == img_bytes
        assert i_headers.get("cross-origin-resource-policy") == "same-origin"

        # Missing asset returns 404 (still with COOP/COEP/CORP)
        m_status, m_headers, _ = _http_get(host.sandbox_port, "/sandbox/assets/missing.wasm")
        assert m_status == 404
        assert m_headers.get("cross-origin-resource-policy") == "same-origin"


# =============================================================================
# 3. Strict Path-Traversal & Symlink Escape Blocking
# =============================================================================


def test_sandbox_assets_blocks_path_traversal_and_escape(tmp_path: Path):
    parent_secret = tmp_path / "secret.txt"
    parent_secret.write_text("TOP_SECRET_DO_NOT_LEAK", encoding="utf-8")

    sandbox_dir = tmp_path / "nested" / "sandboxes"
    sandbox_dir.mkdir(parents=True)
    (sandbox_dir / "ok.wasm").write_bytes(b"\x00asm")

    with BrowserHostServer(docs_port=0, sandbox_port=0, sandbox_dir=sandbox_dir) as host:
        attack_paths = [
            "/sandbox/assets/../../secret.txt",
            "/sandbox/assets/../secret.txt",
            "/sandbox/assets/%2e%2e/%2e%2e/secret.txt",
            "/sandbox/assets/..%2f..%2fsecret.txt",
            "/sandbox/assets/..\\..\\secret.txt",
            "/sandbox/assets/%5c..%5csecret.txt",
            "/sandbox/assets/C:/Windows/win.ini",
            "/sandbox/assets//etc/passwd",
            "/sandbox/assets/./ok.wasm",
            "/sandbox/assets/ok.wasm%00.txt",
        ]
        for attack in attack_paths:
            status, headers, body = _http_get(host.sandbox_port, attack)
            assert status in (403, 404), f"Expected 403/404 for {attack}, got {status}"
            assert b"TOP_SECRET_DO_NOT_LEAK" not in body
            assert headers.get("cross-origin-opener-policy") == "same-origin"
            assert headers.get("cross-origin-embedder-policy") == "require-corp"
            assert headers.get("cross-origin-resource-policy") == "same-origin"

        # Direct helper check for traversal
        resolved, code = _resolve_safe_asset_path(sandbox_dir, "../../secret.txt")
        assert resolved is None
        assert code == 403

        # Escaping symlink check (skip symlink creation gracefully if Windows lacks privilege)
        link_path = sandbox_dir / "escape_link.wasm"
        try:
            link_path.symlink_to(parent_secret)
        except OSError:
            link_path = None
        if link_path is not None:
            sym_status, _, sym_body = _http_get(host.sandbox_port, "/sandbox/assets/escape_link.wasm")
            assert sym_status in (403, 404)
            assert b"TOP_SECRET_DO_NOT_LEAK" not in sym_body


# =============================================================================
# 4. Port Fallback, Distinct-Origin Guarantee & Clean Lifecycle Shutdown
# =============================================================================


def test_browser_host_port_fallback_distinct_origins_and_clean_stop(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
):
    # Env var resolution for APOLLO_SANDBOX_DIR
    env_dir = tmp_path / "env_sandboxes"
    monkeypatch.setenv("APOLLO_SANDBOX_DIR", str(env_dir))
    assert resolve_sandbox_dir() == env_dir

    # Occupy a local TCP port to force fallback
    blocker = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    blocker.bind(("127.0.0.1", 0))
    blocker.listen(1)
    busy_port = blocker.getsockname()[1]

    try:
        host = BrowserHostServer(docs_port=busy_port, sandbox_port=busy_port, sandbox_dir=env_dir)
        host.start()
        try:
            assert host.is_running is True
            assert host.docs_port != busy_port
            assert host.sandbox_port != busy_port
            assert host.docs_port != host.sandbox_port
            docs_port = host.docs_port
            sandbox_port = host.sandbox_port
            assert _http_get(docs_port, "/health")[0] == 200
            assert _http_get(sandbox_port, "/sandbox/status")[0] == 200
        finally:
            host.stop()

        assert host.is_running is False
        assert host.docs_port == 0
        assert host.sandbox_port == 0

        # Sockets are cleanly closed after stop()
        with pytest.raises(OSError):
            _http_get(docs_port, "/health")
        with pytest.raises(OSError):
            _http_get(sandbox_port, "/sandbox/status")
    finally:
        blocker.close()


# =============================================================================
# 5. Module Registry Updates (`modules.py`)
# =============================================================================


def test_module_registry_enables_browser_webview2_and_registers_unkernel_sandbox():
    reg = AgentModuleRegistry()

    browser_mod = reg.get("rail_tab.browser_webview2")
    assert browser_mod is not None
    assert browser_mod.enabled is True
    assert browser_mod.version == "1.0.0"
    assert browser_mod.kind == "rail_tab"
    assert browser_mod.slice_target == "slice_3"
    assert "lazy_webview2" in browser_mod.capabilities

    sandbox_mod = reg.get("sandbox.unkernel_wasm")
    assert sandbox_mod is not None
    assert sandbox_mod.kind == "sandbox"
    assert sandbox_mod.enabled is True
    assert sandbox_mod.version == "1.0.0"
    assert sandbox_mod.slice_target == "slice_3_5"
    for cap in (
        "coop_coep_origin",
        "shared_array_buffer",
        "wasm_linux_ready",
        "postmessage_bridge",
    ):
        assert cap in sandbox_mod.capabilities


# =============================================================================
# 6. OSC `/agent/browser/info` -> `/agent/browser/info_response` Wire Contract
# =============================================================================


def test_osc_server_browser_info_emits_exact_frozen_contract(
    tmp_path: Path, monkeypatch: pytest.MonkeyPatch
):
    assert OSCAddresses.AGENT_BROWSER_INFO == "/agent/browser/info"
    assert OSCAddresses.AGENT_BROWSER_INFO_RESPONSE == "/agent/browser/info_response"

    sandbox_dir = tmp_path / "osc_sandboxes"
    sandbox_dir.mkdir()

    cfg = ServerConfig(
        recv_port=0,
        send_port=0,
        browser_docs_port=0,
        browser_sandbox_port=0,
        browser_sandbox_dir=str(sandbox_dir),
    )
    server = MusicGenOSCServer(cfg)

    sent: List[tuple[str, tuple[Any, ...]]] = []

    def _capture(address: str, *args: Any) -> None:
        sent.append((address, args))

    monkeypatch.setattr(server, "_send_message", _capture)

    try:
        server._handle_agent_browser_info(OSCAddresses.AGENT_BROWSER_INFO, "{}")

        assert len(sent) == 1
        addr, args = sent[0]
        assert addr == OSCAddresses.AGENT_BROWSER_INFO_RESPONSE
        assert len(args) == 1

        payload = json.loads(str(args[0]))
        assert set(payload.keys()) == {
            "schema_version",
            "docs_url",
            "sandbox_url",
            "sandbox_origin",
            "sandbox_dir",
            "unkernel_installed",
            "coop_coep_enabled",
            "bookmarks",
        }
        assert payload["schema_version"] == SCHEMA_VERSION == 1
        assert payload["docs_url"].startswith("http://127.0.0.1:")
        assert payload["docs_url"].endswith("/docs")
        assert payload["sandbox_origin"].startswith("http://127.0.0.1:")
        assert payload["sandbox_url"] == f"{payload['sandbox_origin']}/sandbox"
        assert payload["docs_url"].rsplit("/", 1)[0] != payload["sandbox_origin"]
        assert payload["sandbox_dir"] == str(sandbox_dir)
        assert payload["unkernel_installed"] is False
        assert payload["coop_coep_enabled"] is True
        assert payload["bookmarks"] == [
            {"label": "YouTube", "url": "https://www.youtube.com"},
            {"label": "Splice", "url": "https://splice.com/sounds"},
            {"label": "Freesound", "url": "https://freesound.org"},
            {"label": "Apollo Docs", "url": payload["docs_url"]},
        ]

        # Probe live URLs returned by OSC payload
        with urllib.request.urlopen(payload["docs_url"], timeout=5.0) as docs_resp:
            assert docs_resp.status == 200
            assert "Cross-Origin-Opener-Policy" not in docs_resp.headers
        with urllib.request.urlopen(payload["sandbox_url"], timeout=5.0) as sb_resp:
            assert sb_resp.status == 200
            assert sb_resp.headers.get("Cross-Origin-Opener-Policy") == "same-origin"
            assert sb_resp.headers.get("Cross-Origin-Embedder-Policy") == "require-corp"
            assert sb_resp.headers.get("Cross-Origin-Resource-Policy") == "same-origin"
    finally:
        server.stop()

    assert server._browser_host is None


# =============================================================================
# 7. Inline `/sandbox` JS Syntax (`node --check`) & Runtime Bridge Verification
# =============================================================================


def test_sandbox_inline_js_syntax_and_runtime_bridge(tmp_path: Path):
    sandbox_dir = tmp_path / "js_check_sandboxes"
    sandbox_dir.mkdir()

    with BrowserHostServer(docs_port=0, sandbox_port=0, sandbox_dir=sandbox_dir) as host:
        status, _, html_bytes = _http_get(host.sandbox_port, "/sandbox")
        assert status == 200
        html_text = html_bytes.decode("utf-8")

        scripts = re.findall(r"<script[^>]*>(.*?)</script>", html_text, flags=re.IGNORECASE | re.DOTALL)
        assert len(scripts) >= 1, "Expected at least one inline <script> block in /sandbox HTML"

        # Verify /sandbox/status JSON is valid and reflects empty sandbox_dir
        st_code, _, st_body = _http_get(host.sandbox_port, "/sandbox/status")
        assert st_code == 200
        st_json = json.loads(st_body.decode("utf-8"))
        assert st_json["sandbox_dir"] == str(sandbox_dir)
        assert st_json["unkernel_installed"] is False
        assert st_json["assets"] == []
        assert st_json["coop_coep_enabled"] is True

        node_bin = shutil.which("node")
        assert node_bin is not None, "Expected node on PATH for JS syntax verification"

        # 1. Syntax-check every extracted <script> block with `node --check`
        for idx, script_src in enumerate(scripts):
            script_file = tmp_path / f"sandbox_inline_{idx}.js"
            script_file.write_text(script_src, encoding="utf-8")
            check_proc = subprocess.run(
                [node_bin, "--check", str(script_file)],
                capture_output=True,
                text=True,
                timeout=15,
            )
            assert check_proc.returncode == 0, (
                f"Inline /sandbox <script> #{idx} failed node --check:\n"
                f"STDOUT: {check_proc.stdout}\nSTDERR: {check_proc.stderr}"
            )

        # 2. Execute extracted <script> in a lightweight Node DOM harness to prove
        #    green badges, /sandbox/status rendering, ping emission, and deduped pong logging
        harness_path = tmp_path / "sandbox_runtime_harness.js"
        script_0_path = tmp_path / "sandbox_inline_0.js"
        harness_code = r"""
const fs = require("fs");
const vm = require("vm");

const scriptSrc = fs.readFileSync(process.argv[2], "utf8");
const statusPayload = JSON.parse(process.argv[3]);

function makeEl(id) {
  return {
    id,
    textContent: "",
    innerHTML: "",
    className: "",
    scrollTop: 0,
    scrollHeight: 100,
    children: [],
    listeners: {},
    appendChild(child) { this.children.push(child); },
    addEventListener(evt, fn) { this.listeners[evt] = fn; },
  };
}

const elements = {
  "bridge-log": makeEl("bridge-log"),
  "badge-coi": makeEl("badge-coi"),
  "badge-sab": makeEl("badge-sab"),
  "badge-jspi": makeEl("badge-jspi"),
  "badge-unkernel": makeEl("badge-unkernel"),
  "sandbox-dir-val": makeEl("sandbox-dir-val"),
  "asset-summary": makeEl("asset-summary"),
  "asset-list": makeEl("asset-list"),
  "btn-test-ping": makeEl("btn-test-ping"),
  "btn-refresh-status": makeEl("btn-refresh-status"),
};
elements["bridge-log"].textContent = "Bridge initialized. Ready for sandbox messages.";

const emittedEvents = [];
const backendListeners = {};

const sandboxGlobal = {
  console,
  Date,
  Set,
  JSON,
  Object,
  Array,
  String,
  Boolean,
  Error,
  setTimeout,
  SharedArrayBuffer: typeof SharedArrayBuffer !== "undefined" ? SharedArrayBuffer : function FakeSAB() {},
  WebAssembly: { Suspending: function FakeSuspending() {} },
  fetch: async function (url) {
    if (url !== "/sandbox/status") throw new Error("unexpected url: " + url);
    return { ok: true, status: 200, json: async () => statusPayload };
  },
  document: {
    readyState: "complete",
    getElementById(id) { return elements[id] || null; },
    createElement(tag) { return makeEl(tag); },
  },
};

sandboxGlobal.window = sandboxGlobal;
sandboxGlobal.window.crossOriginIsolated = true;
sandboxGlobal.window.location = { origin: "http://127.0.0.1:18422" };

// Start WITHOUT window.__JUCE__ to test delayed async injection & retry (zero spurious PREVIEW!)
vm.runInNewContext(scriptSrc, sandboxGlobal);

(async () => {
  // Attach JUCE backend 50ms after script load (before the 150ms retry fires)
  await new Promise((r) => setTimeout(r, 50));
  sandboxGlobal.window.__JUCE__ = {
    backend: {
      emitEvent(name, payload) { emittedEvents.push({ name, payload }); },
      addEventListener(name, fn) { backendListeners[name] = fn; },
    },
  };

  await new Promise((r) => setTimeout(r, 175));

  // Click Send Test Ping to Apollo
  elements["btn-test-ping"].listeners.click();

  // Simulate C++ replying via BOTH emitEventIfBrowserIsVisible AND evaluateJavascript(onHostReply)
  const pong = {
    type: "pong",
    host: "Apollo",
    coopCoep: true,
    timestamp: "2026-11-29T13:15:00Z",
    message: "pong (Apollo JUCE WebView2 host)",
  };
  backendListeners["apollo_sandbox_reply"](pong);
  sandboxGlobal.window.ApolloSandboxBridge.onHostReply(pong);

  // Also test raw window.chrome.webview.postMessage fallback sends native JUCE {eventId, payload} envelope
  const rawWebviewMsgs = [];
  sandboxGlobal.window.__JUCE__ = undefined;
  sandboxGlobal.window.chrome = {
    webview: {
      postMessage(payload) { rawWebviewMsgs.push(payload); },
    },
  };
  sandboxGlobal.window.ApolloSandboxBridge.sendPing();

  const out = {
    coi: { text: elements["badge-coi"].textContent, cls: elements["badge-coi"].className },
    sab: { text: elements["badge-sab"].textContent, cls: elements["badge-sab"].className },
    jspi: { text: elements["badge-jspi"].textContent, cls: elements["badge-jspi"].className },
    dir: elements["sandbox-dir-val"].textContent,
    summary: elements["asset-summary"].textContent,
    emittedEvents,
    rawWebviewMsgs,
    log: elements["bridge-log"].textContent,
  };
  process.stdout.write(JSON.stringify(out));
})();
"""
        harness_path.write_text(harness_code, encoding="utf-8")
        run_proc = subprocess.run(
            [node_bin, str(harness_path), str(script_0_path), json.dumps(st_json)],
            capture_output=True,
            text=True,
            timeout=15,
        )
        assert run_proc.returncode == 0, (
            f"Sandbox runtime harness failed:\nSTDOUT: {run_proc.stdout}\nSTDERR: {run_proc.stderr}"
        )
        result = json.loads(run_proc.stdout)

        # Badges turned green with explicit YES / TRUE labels
        assert result["coi"] == {"text": "YES / TRUE", "cls": "pill ok"}
        assert result["sab"] == {"text": "YES / TRUE", "cls": "pill ok"}
        assert result["jspi"] == {"text": "YES / TRUE (JSPI)", "cls": "pill ok"}

        # /sandbox/status rendered cleanly instead of staying on "Loading..."
        assert result["dir"] == str(sandbox_dir)
        assert f"0 assets installed in {sandbox_dir} (ready for unkernel.wasm)" == result["summary"]

        # Delayed __JUCE__ attachment delivered initial sandbox_ready + ping with ZERO PREVIEW fallback
        assert "PREVIEW (no native WebView2 host" not in result["log"]
        initial_events = [e for e in result["emittedEvents"] if e["name"] == "sandbox_ready" and e["payload"].get("initial")]
        assert len(initial_events) == 1
        ping_events = [e for e in result["emittedEvents"] if e["name"] == "sandbox_ready" and e["payload"].get("ping")]
        assert len(ping_events) == 1
        assert "Sending ping to Apollo host..." in result["log"]
        assert result["log"].count("Apollo host replied: pong (") == 1

        # Fallback chrome.webview.postMessage wraps message in JUCE {eventId, payload} envelope
        assert len(result["rawWebviewMsgs"]) == 1
        raw_env = json.loads(result["rawWebviewMsgs"][0])
        assert raw_env["eventId"] == "sandbox_ready"
        assert raw_env["payload"]["ping"] is True
