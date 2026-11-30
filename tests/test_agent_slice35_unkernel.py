"""
Comprehensive Slice 3.5 tests for Apollo's live ``unkernel`` Wasm Linux Sandbox,
RFC 9110 Range 206 Server, Handoff Validation, Opt-In Installer & ``sandbox_exec``:

1. HTTP ``Range:`` (``206 Partial Content``, ``Content-Range``, ``Accept-Ranges: bytes``,
   ``416 Range Not Satisfiable``) + ``HEAD`` + ``COOP``/``COEP``/``CORP`` on all responses
2. ``/sandbox/status``, ``/sandbox/reset``, and ``/sandbox/handoff`` strict magic-byte
   (``MThd`` / ``RIFF....WAVE``), 16 MB limit, and path-traversal rejection
3. ``SandboxInstaller`` verified ``pithings/unkernel`` upstream metadata, mocked tarball
   download & atomic extraction, SHA-256 verification, offline/rate-limit error handling,
   and clean uninstall
4. ``sandbox_exec`` tool validation (forced ``network == "offline"``, ``timeout_s`` clamped
   ``1..30``, empty / >4000 char script rejection), ``Setup -> Tools`` auto-migration &
   ``ask``/``deny`` policy gating, and end-to-end BYOK mock turn
5. ``render_sandbox_html()`` ``node --check`` (``RC=0``) + Node VM runtime verification
   of ``onHostCommand`` (``pause_for_recording``, ``run_script``, ``stop``, ``reset``)
   with ``nonce`` deduplication and Handoff Dock events
6. ``AgentModuleRegistry`` enables ``sandbox.unkernel_wasm`` (``enabled=True``, ``1.0.0``)
"""

from __future__ import annotations

import base64
import hashlib
import http.client
import io
import json
from pathlib import Path
import re
import shutil
import subprocess
import tarfile
from typing import Any, Dict, List, Optional
import urllib.error

import pytest

from multimodal_gen.agent_bridge import AgentBridgeRegistry
from multimodal_gen.agent_runtime import (
    AgencyMode,
    AgentModuleRegistry,
    AgentSettingsStore,
    BrowserHostServer,
    ByokHttpAdapter,
    COEP_HEADER_VALUE,
    COOP_HEADER_VALUE,
    CORP_HEADER_VALUE,
    DAW_TOOL_SPECS,
    DEFAULT_SANDBOX_TEMPLATES,
    InMemorySecretStore,
    MAX_HANDOFF_BYTES,
    ProviderInstanceConfig,
    SandboxInstaller,
    UNKERNEL_DEFAULT_ALPINE_EROFS_URL,
    UNKERNEL_DEFAULT_NPM_TGZ_URL,
    UNKERNEL_DEFAULT_TAG,
    UNKERNEL_DEFAULT_TGZ_URL,
    UNKERNEL_GITHUB_REPO,
    build_daw_action_card,
    build_daw_tools_prompt_instructions,
    is_unkernel_runtime_ready,
    parse_http_byte_range,
    reset_sandbox_handoff,
    uninstall_sandbox_assets,
    validate_and_save_handoff,
    validate_daw_actions,
)


def _http_req(
    port: int,
    raw_path: str,
    method: str = "GET",
    headers: Optional[Dict[str, str]] = None,
    body: Optional[bytes] = None,
) -> tuple[int, dict[str, str], bytes]:
    conn = http.client.HTTPConnection("127.0.0.1", port, timeout=5.0)
    try:
        conn.request(method, raw_path, body=body, headers=headers or {})
        resp = conn.getresponse()
        data = resp.read()
        resp_headers = {k.lower(): v for k, v in resp.getheaders()}
        return resp.status, resp_headers, data
    finally:
        conn.close()


def _assert_coop_coep(headers: Dict[str, str]) -> None:
    assert headers.get("cross-origin-opener-policy") == COOP_HEADER_VALUE == "same-origin"
    assert headers.get("cross-origin-embedder-policy") == COEP_HEADER_VALUE == "require-corp"
    assert headers.get("cross-origin-resource-policy") == CORP_HEADER_VALUE == "same-origin"
    assert headers.get("cache-control") == "no-store"


def _make_mock_unkernel_tgz(
    *,
    wasm_bytes: bytes = b"\x00asm\x01\x00\x00\x00mock_unkernel_kernel_payload",
    web_js: bytes = b"export async function createKernel(opts) { return { stop() {} }; }\n",
    core_js: bytes = b"export const CORE = 1;\n",
) -> bytes:
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w:gz") as tf:
        files = {
            "package/dist/web.mjs": web_js,
            "package/dist/_chunks/core.mjs": core_js,
            "package/dist/_chunks/rolldown-runtime.mjs": b"export const rt = 1;\n",
            "package/dist/unkernel.wasm": wasm_bytes,
            "package/dist/node.mjs": b"// should be skipped\n",
        }
        for name, content in files.items():
            info = tarfile.TarInfo(name=name)
            info.size = len(content)
            tf.addfile(info, io.BytesIO(content))
    return buf.getvalue()


class _MockUrlResponse:
    def __init__(self, data: bytes) -> None:
        self._stream = io.BytesIO(data)
        self.headers = {"Content-Length": str(len(data))}

    def read(self, n: int = -1) -> bytes:
        return self._stream.read(n)

    def __enter__(self) -> "_MockUrlResponse":
        return self

    def __exit__(self, *args: Any) -> bool:
        return False


# =============================================================================
# 1. RFC 9110 HTTP Range (206 / 416) + HEAD + COOP/COEP/CORP
# =============================================================================


def test_sandbox_assets_range_206_416_and_head_preserve_coop_coep(tmp_path: Path):
    sandbox_dir = tmp_path / "range_sb"
    sandbox_dir.mkdir()
    payload = bytes(range(256)) * 4  # 1024 bytes
    (sandbox_dir / "alpine.erofs").write_bytes(payload)
    chunks_dir = sandbox_dir / "_chunks"
    chunks_dir.mkdir()
    (chunks_dir / "core.mjs").write_text("export const ok = true;\n", encoding="utf-8")

    # Unit checks for parse_http_byte_range
    assert parse_http_byte_range("bytes=0-15", 1024) == ((0, 15), True)
    assert parse_http_byte_range("bytes=1000-", 1024) == ((1000, 1023), True)
    assert parse_http_byte_range("bytes=-16", 1024) == ((1008, 1023), True)
    assert parse_http_byte_range("bytes=500-99999", 1024) == ((500, 1023), True)
    assert parse_http_byte_range("bytes=1024-1030", 1024) == (None, False)
    assert parse_http_byte_range("bytes=50-10", 1024) == (None, False)
    assert parse_http_byte_range("items=0-10", 1024) == (None, False)

    with BrowserHostServer(docs_port=0, sandbox_port=0, sandbox_dir=sandbox_dir) as host:
        # Full GET sets Accept-Ranges: bytes
        st, hdrs, body = _http_req(host.sandbox_port, "/sandbox/assets/alpine.erofs")
        assert st == 200
        assert hdrs.get("accept-ranges") == "bytes"
        assert hdrs.get("content-length") == "1024"
        assert body == payload
        _assert_coop_coep(hdrs)

        # HEAD returns headers & Content-Length with zero body
        st_h, hdrs_h, body_h = _http_req(host.sandbox_port, "/sandbox/assets/alpine.erofs", method="HEAD")
        assert st_h == 200
        assert hdrs_h.get("accept-ranges") == "bytes"
        assert hdrs_h.get("content-length") == "1024"
        assert body_h == b""
        _assert_coop_coep(hdrs_h)

        # Range: bytes=0-15 -> 206 Partial Content
        st_r, hdrs_r, body_r = _http_req(
            host.sandbox_port,
            "/sandbox/assets/alpine.erofs",
            headers={"Range": "bytes=0-15"},
        )
        assert st_r == 206
        assert hdrs_r.get("accept-ranges") == "bytes"
        assert hdrs_r.get("content-range") == "bytes 0-15/1024"
        assert hdrs_r.get("content-length") == "16"
        assert body_r == payload[0:16]
        _assert_coop_coep(hdrs_r)

        # Suffix Range: bytes=-32 -> 206
        st_suf, hdrs_suf, body_suf = _http_req(
            host.sandbox_port,
            "/sandbox/assets/alpine.erofs",
            headers={"Range": "bytes=-32"},
        )
        assert st_suf == 206
        assert hdrs_suf.get("content-range") == "bytes 992-1023/1024"
        assert body_suf == payload[-32:]
        _assert_coop_coep(hdrs_suf)

        # Open-ended Range: bytes=1000- -> 206
        st_open, hdrs_open, body_open = _http_req(
            host.sandbox_port,
            "/sandbox/assets/alpine.erofs",
            headers={"Range": "bytes=1000-"},
        )
        assert st_open == 206
        assert hdrs_open.get("content-range") == "bytes 1000-1023/1024"
        assert body_open == payload[1000:]
        _assert_coop_coep(hdrs_open)

        # HEAD with Range -> 206 with Content-Range and empty body
        st_hr, hdrs_hr, body_hr = _http_req(
            host.sandbox_port,
            "/sandbox/assets/alpine.erofs",
            method="HEAD",
            headers={"Range": "bytes=10-29"},
        )
        assert st_hr == 206
        assert hdrs_hr.get("content-range") == "bytes 10-29/1024"
        assert hdrs_hr.get("content-length") == "20"
        assert body_hr == b""
        _assert_coop_coep(hdrs_hr)

        # Invalid / unsatisfiable ranges -> 416 Range Not Satisfiable + COOP/COEP/CORP
        for bad_range in ("bytes=2000-2010", "bytes=50-10", "bytes=bad-range", "bytes=-0", "chars=0-5"):
            st_bad, hdrs_bad, body_bad = _http_req(
                host.sandbox_port,
                "/sandbox/assets/alpine.erofs",
                headers={"Range": bad_range},
            )
            assert st_bad == 416, f"Expected 416 for {bad_range}, got {st_bad}"
            assert hdrs_bad.get("content-range") == "bytes */1024"
            assert hdrs_bad.get("accept-ranges") == "bytes"
            assert body_bad == b""
            _assert_coop_coep(hdrs_bad)

        # Nested ES chunk serves cleanly with JS MIME + CORP
        st_js, hdrs_js, body_js = _http_req(host.sandbox_port, "/sandbox/assets/_chunks/core.mjs")
        assert st_js == 200
        assert "javascript" in hdrs_js.get("content-type", "")
        assert b"export const ok = true;" in body_js
        _assert_coop_coep(hdrs_js)


# =============================================================================
# 2. /sandbox/status, /sandbox/handoff Magic-Byte & Traversal Guards, /sandbox/reset
# =============================================================================


def test_sandbox_handoff_validates_magic_bytes_size_traversal_and_reset(tmp_path: Path):
    sandbox_dir = tmp_path / "handoff_sb"
    sandbox_dir.mkdir()

    valid_midi = b"MThd\x00\x00\x00\x06\x00\x00\x00\x01\x01\xe0MTrk\x00\x00\x00\x04\x00\xff\x2f\x00"
    valid_wav = b"RIFF\x24\x00\x00\x00WAVEfmt \x10\x00\x00\x00\x01\x00\x01\x00\x44\xac\x00\x00"

    with BrowserHostServer(docs_port=0, sandbox_port=0, sandbox_dir=sandbox_dir) as host:
        # Initial /sandbox/status includes all Slice 3.5 contract keys
        st0, hdrs0, b0 = _http_req(host.sandbox_port, "/sandbox/status")
        assert st0 == 200
        _assert_coop_coep(hdrs0)
        s0 = json.loads(b0.decode("utf-8"))
        assert s0["net_default"] == "offline"
        assert s0["persist_opfs_default"] is False
        assert s0["install_state"] == "idle"
        assert s0["install_progress"] == 0
        assert isinstance(s0["install_message"], str)
        assert s0["handoff_files"] == []
        assert len(s0["templates"]) == 4 == len(DEFAULT_SANDBOX_TEMPLATES)

        # Valid MIDI handoff -> 200 & persisted strictly under sandbox_dir/handoff
        midi_body = json.dumps({
            "kind": "midi",
            "filename": "euclidean_rhythm.mid",
            "data_base64": base64.b64encode(valid_midi).decode("ascii"),
        }).encode("utf-8")
        st_m, hdrs_m, b_m = _http_req(
            host.sandbox_port,
            "/sandbox/handoff",
            method="POST",
            headers={"Content-Type": "application/json"},
            body=midi_body,
        )
        assert st_m == 200
        _assert_coop_coep(hdrs_m)
        res_m = json.loads(b_m.decode("utf-8"))
        assert res_m["ok"] is True
        assert res_m["filename"] == "euclidean_rhythm.mid"
        assert res_m["size_bytes"] == len(valid_midi)
        saved_midi = Path(res_m["path"])
        assert saved_midi.parent == (sandbox_dir / "handoff").resolve()
        assert saved_midi.read_bytes() == valid_midi

        # Valid WAV handoff -> 200
        wav_body = json.dumps({
            "kind": "wav",
            "filename": "synth_chop.wav",
            "data_base64": base64.b64encode(valid_wav).decode("ascii"),
        }).encode("utf-8")
        st_w, hdrs_w, b_w = _http_req(
            host.sandbox_port,
            "/sandbox/handoff",
            method="POST",
            headers={"Content-Type": "application/json"},
            body=wav_body,
        )
        assert st_w == 200
        _assert_coop_coep(hdrs_w)
        res_w = json.loads(b_w.decode("utf-8"))
        assert res_w["ok"] is True
        assert res_w["filename"] == "synth_chop.wav"
        assert Path(res_w["path"]).read_bytes() == valid_wav

        # Both appear in /sandbox/status handoff_files
        _, _, b1 = _http_req(host.sandbox_port, "/sandbox/status")
        s1 = json.loads(b1.decode("utf-8"))
        assert {f["name"] for f in s1["handoff_files"]} == {"euclidean_rhythm.mid", "synth_chop.wav"}

        # Reject fake MIDI magic, fake WAV magic, traversal filenames, bad base64, bad kind
        bad_cases = [
            {"kind": "midi", "filename": "fake.mid", "data_base64": base64.b64encode(b"MZ_FAKE_EXE_PAYLOAD_1234").decode()},
            {"kind": "midi", "filename": "short.mid", "data_base64": base64.b64encode(b"MThd\x00\x00").decode()},
            {"kind": "wav", "filename": "fake.wav", "data_base64": base64.b64encode(b"RIFF\x24\x00\x00\x00AVI fakewav").decode()},
            {"kind": "midi", "filename": "../escape.mid", "data_base64": base64.b64encode(valid_midi).decode()},
            {"kind": "wav", "filename": "..\\escape.wav", "data_base64": base64.b64encode(valid_wav).decode()},
            {"kind": "midi", "filename": "sub/escape.mid", "data_base64": base64.b64encode(valid_midi).decode()},
            {"kind": "midi", "filename": "C:evil.mid", "data_base64": base64.b64encode(valid_midi).decode()},
            {"kind": "exe", "filename": "bad.exe", "data_base64": base64.b64encode(valid_midi).decode()},
            {"kind": "midi", "filename": "badb64.mid", "data_base64": "!!!not_base64!!!"},
            {"kind": "midi", "filename": "empty.mid", "data_base64": ""},
        ]
        for payload_dict in bad_cases:
            st_err, hdrs_err, b_err = _http_req(
                host.sandbox_port,
                "/sandbox/handoff",
                method="POST",
                headers={"Content-Type": "application/json"},
                body=json.dumps(payload_dict).encode("utf-8"),
            )
            assert st_err in (400, 403), f"Expected 400/403 for {payload_dict}, got {st_err}: {b_err!r}"
            _assert_coop_coep(hdrs_err)
            assert json.loads(b_err.decode("utf-8")).get("ok") is False

        # Oversized payload (> 16 MB) rejected with 413
        oversized_b64 = "A" * (((MAX_HANDOFF_BYTES * 4) // 3) + 64)
        code_over, res_over = validate_and_save_handoff(sandbox_dir, "midi", "huge.mid", oversized_b64)
        assert code_over == 413
        assert res_over["ok"] is False
        assert res_over["error"] == "payload_too_large"

        # POST /sandbox/reset clears handoff files cleanly
        st_rst, hdrs_rst, b_rst = _http_req(host.sandbox_port, "/sandbox/reset", method="POST")
        assert st_rst == 200
        _assert_coop_coep(hdrs_rst)
        rst_data = json.loads(b_rst.decode("utf-8"))
        assert rst_data["ok"] is True
        assert rst_data["removed"] == 2
        assert list((sandbox_dir / "handoff").iterdir()) == []


# =============================================================================
# 3. SandboxInstaller Real Upstream Metadata, Mocked Atomic Download & Errors
# =============================================================================


def test_sandbox_installer_verified_urls_mocked_atomic_install_and_uninstall(tmp_path: Path):
    # Confirm real verified upstream pithings/unkernel release metadata (no fictional URLs)
    assert UNKERNEL_GITHUB_REPO == "pithings/unkernel"
    assert UNKERNEL_DEFAULT_TAG.startswith("v0.")
    assert "github.com/pithings/unkernel/releases/download/" in UNKERNEL_DEFAULT_TGZ_URL
    assert UNKERNEL_DEFAULT_TGZ_URL.endswith("/unkernel.tgz")
    assert "registry.npmjs.org/unkernel/-/unkernel-" in UNKERNEL_DEFAULT_NPM_TGZ_URL
    assert "github.com/pithings/unkernel/releases/download/" in UNKERNEL_DEFAULT_ALPINE_EROFS_URL
    assert UNKERNEL_DEFAULT_ALPINE_EROFS_URL.endswith("/alpine.erofs")

    sandbox_dir = tmp_path / "inst_sb"
    mock_tgz = _make_mock_unkernel_tgz()
    mock_alpine = b"EROFS_MOCK_ALPINE_ROOTFS_IMAGE_" * 32
    mock_alpine_sha = hashlib.sha256(mock_alpine).hexdigest()
    mock_release_json = json.dumps({
        "tag_name": UNKERNEL_DEFAULT_TAG,
        "assets": [
            {"name": "unkernel.tgz", "size": len(mock_tgz), "browser_download_url": UNKERNEL_DEFAULT_TGZ_URL},
            {"name": "alpine.erofs", "size": len(mock_alpine), "browser_download_url": UNKERNEL_DEFAULT_ALPINE_EROFS_URL},
            {"name": "distros.json", "size": 120, "browser_download_url": "https://example.invalid/distros.json"},
        ],
    }).encode("utf-8")
    mock_distros_json = json.dumps({
        "distros": [{"name": "alpine", "file": "alpine.erofs", "sha256": mock_alpine_sha}]
    }).encode("utf-8")

    requested_urls: List[str] = []

    def _mock_urlopen(req: Any, timeout: float = 45.0) -> _MockUrlResponse:
        url = req.full_url if hasattr(req, "full_url") else str(req)
        requested_urls.append(url)
        if "releases/latest" in url:
            return _MockUrlResponse(mock_release_json)
        if url.endswith("distros.json"):
            return _MockUrlResponse(mock_distros_json)
        if url.endswith("unkernel.tgz"):
            return _MockUrlResponse(mock_tgz)
        if url.endswith("alpine.erofs"):
            return _MockUrlResponse(mock_alpine)
        raise AssertionError(f"Unexpected URL: {url}")

    installer = SandboxInstaller(sandbox_dir, urlopen_fn=_mock_urlopen)
    with BrowserHostServer(docs_port=0, sandbox_port=0, sandbox_dir=sandbox_dir, installer=installer) as host:
        st_post, hdrs_post, b_post = _http_req(host.sandbox_port, "/sandbox/install", method="POST")
        assert st_post in (200, 202)
        _assert_coop_coep(hdrs_post)
        assert json.loads(b_post.decode("utf-8"))["ok"] is True

        installer.wait(timeout=10.0)
        final = installer.get_status()
        assert final["state"] == "installed", f"Unexpected installer status: {final}"
        assert final["progress_pct"] == 100
        assert final["runtime_ready"] is True
        assert is_unkernel_runtime_ready(sandbox_dir) is True

        # Atomic writes leave zero .tmp files behind
        all_files = list(sandbox_dir.rglob("*"))
        assert not any(p.name.endswith(".tmp") for p in all_files)
        assert (sandbox_dir / "web.mjs").is_file()
        assert (sandbox_dir / "_chunks" / "core.mjs").is_file()
        assert (sandbox_dir / "unkernel.wasm").read_bytes().startswith(b"\x00asm")
        assert (sandbox_dir / "alpine.erofs").read_bytes() == mock_alpine
        assert not (sandbox_dir / "node.mjs").exists()

        # /sandbox/status now reflects installed state
        _, _, st_body = _http_req(host.sandbox_port, "/sandbox/status")
        st_data = json.loads(st_body.decode("utf-8"))
        assert st_data["unkernel_installed"] is True
        assert st_data["runtime_ready"] is True
        assert st_data["install_state"] == "installed"
        assert st_data["install_progress"] == 100

    # Keep an unrelated user file, verify uninstall only removes managed unkernel assets
    user_note = sandbox_dir / "user_notes.txt"
    user_note.write_text("keep me", encoding="utf-8")
    un_res = uninstall_sandbox_assets(sandbox_dir)
    assert un_res["ok"] is True
    assert "unkernel.wasm" in un_res["removed"]
    assert "alpine.erofs" in un_res["removed"]
    assert user_note.exists()
    assert is_unkernel_runtime_ready(sandbox_dir) is False
    assert reset_sandbox_handoff(sandbox_dir)["ok"] is True


def test_sandbox_installer_handles_offline_and_corrupt_wasm_safely(tmp_path: Path):
    # 1. Offline / network error -> graceful error state
    def _offline_urlopen(req: Any, timeout: float = 45.0) -> Any:
        raise urllib.error.URLError("offline test")

    sb_off = tmp_path / "offline_sb"
    inst_off = SandboxInstaller(sb_off, urlopen_fn=_offline_urlopen, resolve_latest=False)
    res_off = inst_off.install_sync()
    assert res_off["state"] == "error"
    assert "offline" in res_off["message"].lower() or "install failed" in res_off["message"].lower()
    assert is_unkernel_runtime_ready(sb_off) is False

    # 2. Bad wasm magic bytes -> rejected cleanly without writing corrupt unkernel.wasm
    bad_tgz = _make_mock_unkernel_tgz(wasm_bytes=b"NOT_A_WASM_BINARY_HEADER")
    mock_alpine = b"EROFS_PAYLOAD_" * 16

    def _corrupt_urlopen(req: Any, timeout: float = 45.0) -> _MockUrlResponse:
        url = req.full_url if hasattr(req, "full_url") else str(req)
        if url.endswith(".tgz"):
            return _MockUrlResponse(bad_tgz)
        return _MockUrlResponse(mock_alpine)

    sb_bad = tmp_path / "corrupt_sb"
    inst_bad = SandboxInstaller(
        sb_bad, urlopen_fn=_corrupt_urlopen, resolve_latest=False, verify_sha256=False
    )
    res_bad = inst_bad.install_sync()
    assert res_bad["state"] == "error"
    assert "magic" in res_bad["error"].lower()
    assert not (sb_bad / "unkernel.wasm").exists()


# =============================================================================
# 4. sandbox_exec Policy Gating, Forced Offline net=0 & Timeout Clamping
# =============================================================================


def test_sandbox_exec_validation_policy_migration_and_byok_turn(tmp_path: Path):
    assert "sandbox_exec" in DAW_TOOL_SPECS
    assert DAW_TOOL_SPECS["sandbox_exec"].category == "sandbox"
    assert DAW_TOOL_SPECS["sandbox_exec"].permission_tool_id == "sandbox_exec"

    # Legacy settings file without sandbox_exec auto-migrates with default_policy="ask"
    settings_path = tmp_path / "legacy_settings.json"
    settings_path.write_text(
        json.dumps({
            "schema_version": 1,
            "tools": [
                {
                    "tool_id": "daw_transport_control",
                    "name": "Transport",
                    "description": "Legacy",
                    "enabled": True,
                    "permission_policy": "allow",
                    "category": "daw",
                    "builtin": True,
                }
            ],
        }),
        encoding="utf-8",
    )
    store = AgentSettingsStore(storage_path=settings_path)
    sb_tool = next((t for t in store.get().tools if t.tool_id == "sandbox_exec"), None)
    assert sb_tool is not None
    assert sb_tool.enabled is True
    assert sb_tool.permission_policy == "ask"
    assert sb_tool.category == "sandbox"

    # Validate valid + clamped + forced-offline + rejected actions
    raw = [
        {
            "tool_name": "sandbox_exec",
            "params": {
                "title": "Euclidean Rhythm MIDI",
                "script": "python3 -c 'print(123)'",
                "timeout_s": 999,
                "network": "online",  # MUST be coerced to "offline"
            },
        },
        {
            "tool_name": "sandbox_exec",
            "params": {
                "title": "Min Timeout",
                "script": "uname -a",
                "timeout_s": 0,
                "network": "wisp",
            },
        },
        {"tool_name": "sandbox_exec", "params": {"title": "Empty", "script": "   "}},
        {"tool_name": "sandbox_exec", "params": {"title": "TooLong", "script": "x" * 4001}},
        {"tool_name": "sandbox_exec", "params": {"title": "MaxOk", "script": "x" * 4000}},
        {"tool_name": "sandbox_exec", "params": {"title": "BadTimeout", "script": "echo hi", "timeout_s": float("nan")}},
    ]
    valid, acts = validate_daw_actions(raw, store, AgencyMode.ONE_CLICK, None)
    assert len(valid) == 3

    a0 = valid[0]
    assert a0["action_id"] == "daw_1"
    assert a0["tool_name"] == "sandbox_exec"
    assert a0["category"] == "sandbox"
    assert a0["target"] == "unkernel"
    assert a0["summary"] == "Run offline sandbox script: Euclidean Rhythm MIDI"
    assert a0["params"] == {
        "title": "Euclidean Rhythm MIDI",
        "script": "python3 -c 'print(123)'",
        "timeout_s": 30,
        "network": "offline",
    }
    assert valid[1]["params"]["timeout_s"] == 1
    assert valid[1]["params"]["network"] == "offline"
    assert len(valid[2]["params"]["script"]) == 4000
    assert valid[2]["params"]["timeout_s"] == 15
    assert valid[2]["params"]["network"] == "offline"

    # Because sandbox_exec default_policy="ask", ONE_CLICK card requires confirmation!
    card = build_daw_action_card([a0], AgencyMode.ONE_CLICK, settings_store=store)
    assert card is not None
    assert card.requires_confirmation is True

    # Prompt instructions include sandbox_exec concisely
    instr = build_daw_tools_prompt_instructions(settings_store=store)
    assert "sandbox_exec" in instr
    assert "offline" in instr.lower()

    # Deny policy blocks sandbox_exec & removes it from prompt instructions
    store.update({"update_tool": {"tool_id": "sandbox_exec", "permission_policy": "deny"}})
    denied_valid, denied_acts = validate_daw_actions([raw[0]], store, AgencyMode.AUTO, None)
    assert denied_valid == []
    assert denied_acts[0].status == "denied"
    assert "sandbox_exec" not in build_daw_tools_prompt_instructions(settings_store=store)

    # End-to-end BYOK mock turn emitting sandbox_exec
    secrets = InMemorySecretStore()
    secrets.set_secret("openai_api", "sk-sandbox-test")
    registry = AgentBridgeRegistry(config_dir=tmp_path / "cfg_sb_byok", secret_store=secrets)

    class _FakeSse:
        def __init__(self, lines: List[str]):
            self._lines = [ln.encode("utf-8") for ln in lines]
            self.headers = {"Content-Type": "text/event-stream"}

        def __iter__(self):
            return iter(self._lines)

        def __enter__(self):
            return self

        def __exit__(self, *args):
            return False

        def close(self):
            pass

    def _fake_urlopen(req: Any, timeout: float = 90.0) -> Any:
        reply_text = (
            "Running Euclidean rhythm generator in the offline sandbox.\n\n"
            "```daw_actions\n"
            '[{"tool_name": "sandbox_exec", "params": {"title": "Euclidean Rhythm MIDI", '
            '"script": "echo euclidean", "timeout_s": 45, "network": "proxy"}}]\n'
            "```"
        )
        return _FakeSse([
            f'data: {json.dumps({"model": "gpt-4.1-mini", "choices": [{"delta": {"content": reply_text}}]})}\n',
            "\n",
            "data: [DONE]\n\n",
        ])

    cfg = ProviderInstanceConfig(
        provider_id="openai_api",
        display_name="OpenAI (BYOK)",
        driver_kind="byok_http",
        provider_preset="openai_api",
        base_url="https://api.openai.com/v1",
        model_id="gpt-4.1-mini",
        requires_api_key=True,
    )
    registry.register(
        ByokHttpAdapter(cfg, secret_store=secrets, urlopen_fn=_fake_urlopen, settings_store=registry.settings_store)
    )
    turn = registry.handle_turn({
        "request_id": "sb-turn-1",
        "provider_id": "openai_api",
        "agency_mode": "one_click",
        "message": "run a euclidean rhythm script in the sandbox",
    })
    assert turn["status"] == "ok"
    assert turn["suggested_action"] == "apply_daw_actions"
    assert len(turn["daw_actions"]) == 1
    assert turn["daw_actions"][0]["tool_name"] == "sandbox_exec"
    assert turn["daw_actions"][0]["params"]["network"] == "offline"
    assert turn["daw_actions"][0]["params"]["timeout_s"] == 30
    assert turn["action_cards"][0]["requires_confirmation"] is True


# =============================================================================
# 5. render_sandbox_html() node --check + Node VM onHostCommand Verification
# =============================================================================


def test_sandbox_html_node_check_and_host_command_dedupe(tmp_path: Path):
    sandbox_dir = tmp_path / "vm_harness_sb"
    sandbox_dir.mkdir()

    with BrowserHostServer(docs_port=0, sandbox_port=0, sandbox_dir=sandbox_dir) as host:
        st, hdrs, html_bytes = _http_req(host.sandbox_port, "/sandbox")
        assert st == 200
        _assert_coop_coep(hdrs)
        html_text = html_bytes.decode("utf-8")

        # Verify key Split Studio Sandbox UI controls & badges exist
        for marker in (
            'id="installBtn"',
            "Install Alpine",
            "Reinstall Alpine",
            "Start Shell",
            "Offline (net=0)",
            "Allow Proxy",
            "Persist Workspace (OPFS)",
            "Studio Rail",
            "flex-wrap: nowrap;",
            "top-badge-coi",
            "top-badge-sab",
            "top-badge-jspi",
            "Paused during active audio recording",
            "Send Output to Chat",
            "Import MIDI to Arranger",
            "Send WAV to Sampler",
            "apollo_sandbox_command",
            "onHostCommand",
        ):
            assert marker in html_text, f"Missing marker in /sandbox HTML: {marker}"

        scripts = re.findall(r"<script[^>]*>(.*?)</script>", html_text, flags=re.IGNORECASE | re.DOTALL)
        assert len(scripts) >= 1

        node_bin = shutil.which("node")
        assert node_bin is not None, "node required on PATH for JS syntax & VM verification"

        script_path = tmp_path / "slice35_sandbox_0.js"
        script_path.write_text(scripts[0], encoding="utf-8")
        chk = subprocess.run([node_bin, "--check", str(script_path)], capture_output=True, text=True, timeout=15)
        assert chk.returncode == 0, f"node --check failed:\n{chk.stderr}"

        _, _, status_bytes = _http_req(host.sandbox_port, "/sandbox/status")
        status_json = json.loads(status_bytes.decode("utf-8"))

        harness_path = tmp_path / "slice35_vm_harness.js"
        harness_code = r"""
const fs = require("fs");
const vm = require("vm");

const scriptSrc = fs.readFileSync(process.argv[2], "utf8");
let statusPayload = JSON.parse(process.argv[3]);

function makeEl(id) {
  let _innerHTML = "";
  return {
    id,
    textContent: "",
    get innerHTML() { return _innerHTML; },
    set innerHTML(v) { _innerHTML = String(v || ""); if (!_innerHTML) this.children = []; },
    className: "",
    hidden: false,
    value: "",
    checked: false,
    style: {},
    scrollTop: 0,
    scrollHeight: 100,
    children: [],
    listeners: {},
    appendChild(child) { this.children.push(child); },
    addEventListener(evt, fn) { this.listeners[evt] = fn; },
    click() { if (this.listeners.click) this.listeners.click(); },
  };
}

const ids = [
  "bridge-log", "terminal-screen", "terminal-input", "vm-state-label", "badge-boot-ms",
  "recording-pause-banner", "installBtn", "install-callout", "install-progress-strip", "install-progress-text",
  "install-progress-bar", "install-progress-pct", "chk-allow-proxy", "chk-persist-opfs",
  "badge-net", "studio-rail", "template-list", "handoff-summary", "handoff-list",
  "badge-coi", "badge-sab", "badge-jspi", "top-badge-coi", "top-badge-sab", "top-badge-jspi",
  "badge-unkernel", "sandbox-dir-val", "asset-summary", "asset-list",
  "btn-test-ping", "btn-refresh-status", "btn-reinstall-alpine",
  "btn-install-callout", "btn-start-vm", "btn-stop-vm", "btn-reset-vm",
  "btn-send-chat", "btn-handoff-midi", "btn-handoff-wav", "btn-toggle-rail"
];
const elements = {};
for (const id of ids) elements[id] = makeEl(id);

const emitted = [];
const backendListeners = {};
const fetchCalls = [];

const sandboxGlobal = {
  console, Date, Set, JSON, Object, Array, String, Boolean, Number, Math, Error, RegExp, isFinite,
  setTimeout, clearTimeout, setInterval, clearInterval,
  SharedArrayBuffer: typeof SharedArrayBuffer !== "undefined" ? SharedArrayBuffer : function FakeSAB() {},
  WebAssembly: { Suspending: function FakeSuspending() {} },
  fetch: async function (url, opts) {
    fetchCalls.push({ url, method: (opts && opts.method) || "GET", body: (opts && opts.body) || "" });
    if (url === "/sandbox/status") {
      return { ok: true, status: 200, json: async () => statusPayload };
    }
    if (url === "/sandbox/install") {
      statusPayload = Object.assign({}, statusPayload, {
        unkernel_installed: true,
        runtime_ready: true,
        install_state: "installed",
        install_progress: 100,
        install_message: "Installed unkernel + Alpine Linux",
        assets: [{ name: "unkernel.wasm", size_mb: 12.8 }, { name: "alpine.erofs", size_mb: 3.9 }],
      });
      return { ok: true, status: 200, json: async () => ({ ok: true, state: "installed", message: "Installed" }) };
    }
    if (url === "/sandbox/reset") {
      return { ok: true, status: 200, json: async () => ({ ok: true, removed: 0, handoff_files: [] }) };
    }
    return { ok: true, status: 200, json: async () => ({ ok: true }) };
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
sandboxGlobal.window.__JUCE__ = {
  backend: {
    emitEvent(name, payload) { emitted.push({ name, payload }); },
    addEventListener(name, fn) { backendListeners[name] = fn; },
  },
};

vm.runInNewContext(scriptSrc, sandboxGlobal);

(async () => {
  await new Promise((r) => setTimeout(r, 30));

  // Verify #installBtn is VISIBLE when unkernel_installed === false
  const installVisWhenMissing = {
    hidden: elements["installBtn"].hidden,
    display: elements["installBtn"].style.display,
    cls: elements["installBtn"].className,
    calloutHidden: elements["install-callout"].hidden,
  };

  // Click #installBtn -> installs -> #installBtn & callout auto-HIDE
  elements["installBtn"].click();
  await new Promise((r) => setTimeout(r, 30));
  const installVisAfterInstall = {
    hidden: elements["installBtn"].hidden,
    display: elements["installBtn"].style.display,
    cls: elements["installBtn"].className,
    calloutHidden: elements["install-callout"].hidden,
  };

  // Refresh Asset Status with unkernel_installed === true keeps #installBtn hidden
  elements["btn-refresh-status"].click();
  await new Promise((r) => setTimeout(r, 30));
  const installVisAfterRefreshInstalled = {
    hidden: elements["installBtn"].hidden,
    display: elements["installBtn"].style.display,
    cls: elements["installBtn"].className,
  };

  // Refresh Asset Status after assets cleared (unkernel_installed === false) restores #installBtn
  statusPayload = Object.assign({}, statusPayload, {
    unkernel_installed: false,
    runtime_ready: false,
    install_state: "idle",
    install_progress: 0,
    assets: [],
  });
  elements["btn-refresh-status"].click();
  await new Promise((r) => setTimeout(r, 30));
  const installVisAfterCleared = {
    hidden: elements["installBtn"].hidden,
    display: elements["installBtn"].style.display,
    cls: elements["installBtn"].className,
    calloutHidden: elements["install-callout"].hidden,
  };

  // Click subtle "Reinstall Alpine" button -> sends { force: true } and hides #installBtn again
  elements["btn-reinstall-alpine"].click();
  await new Promise((r) => setTimeout(r, 30));
  const installVisAfterReinstall = {
    hidden: elements["installBtn"].hidden,
    display: elements["installBtn"].style.display,
    cls: elements["installBtn"].className,
  };

  // 1. pause_for_recording delivered via BOTH event listener and onHostCommand with same nonce -> deduped!
  const pauseCmd = { command: "pause_for_recording", recording: true, nonce: "rec-nonce-1" };
  backendListeners["apollo_sandbox_command"](pauseCmd);
  const dupRes = sandboxGlobal.window.ApolloSandboxBridge.onHostCommand(pauseCmd);
  const pausedBannerClass = elements["recording-pause-banner"].className;
  const pausedState = sandboxGlobal.window.ApolloSandboxBridge.getState().pausedForRecording;

  // Resume recording = false
  const resumeRes = sandboxGlobal.window.ApolloSandboxBridge.onHostCommand({
    command: "pause_for_recording",
    recording: false,
    nonce: "rec-nonce-2",
  });
  const resumedBannerClass = elements["recording-pause-banner"].className;

  // 2. run_script delivered via BOTH paths with same nonce -> forced offline + clamped timeout + deduped!
  const runCmd = {
    command: "run_script",
    title: "Euclidean Rhythm MIDI",
    script: "echo euclidean",
    timeout_s: 99,
    network: "online",
    nonce: "run-nonce-1",
  };
  const runFirst = sandboxGlobal.window.ApolloSandboxBridge.onHostCommand(runCmd);
  const runDup = sandboxGlobal.window.ApolloSandboxBridge.onHostCommand(runCmd);

  // 3. stop & reset commands
  const stopRes = sandboxGlobal.window.ApolloSandboxBridge.onHostCommand({ command: "stop", nonce: "stop-1" });
  const resetRes = sandboxGlobal.window.ApolloSandboxBridge.onHostCommand({ command: "reset", nonce: "reset-1" });

  // 4. Bridge events: ask_agent, midi_handoff, audio_handoff
  sandboxGlobal.window.ApolloSandboxBridge.askAgent("Euclidean output");
  sandboxGlobal.window.ApolloSandboxBridge.sendMidiHandoff({ path: "/sb/handoff/a.mid", filename: "a.mid" });
  sandboxGlobal.window.ApolloSandboxBridge.sendAudioHandoff({ path: "/sb/handoff/b.wav", filename: "b.wav" });

  await new Promise((r) => setTimeout(r, 30));

  process.stdout.write(JSON.stringify({
    installVisWhenMissing,
    installVisAfterInstall,
    installVisAfterRefreshInstalled,
    installVisAfterCleared,
    installVisAfterReinstall,
    topBadges: {
      coi: { text: elements["top-badge-coi"].textContent, cls: elements["top-badge-coi"].className },
      sab: { text: elements["top-badge-sab"].textContent, cls: elements["top-badge-sab"].className },
      jspi: { text: elements["top-badge-jspi"].textContent, cls: elements["top-badge-jspi"].className },
    },
    dupRes,
    pausedBannerClass,
    pausedState,
    resumeRes,
    resumedBannerClass,
    runFirst,
    runDup,
    stopRes,
    resetRes,
    templateCount: elements["template-list"].children.length,
    netBadge: elements["badge-net"].textContent,
    proxyChecked: elements["chk-allow-proxy"].checked,
    opfsChecked: elements["chk-persist-opfs"].checked,
    state: sandboxGlobal.window.ApolloSandboxBridge.getState(),
    emitted,
    fetchCalls,
  }));
})();
"""
        harness_path.write_text(harness_code, encoding="utf-8")
        proc = subprocess.run(
            [node_bin, str(harness_path), str(script_path), json.dumps(status_json)],
            capture_output=True,
            text=True,
            timeout=15,
        )
        assert proc.returncode == 0, f"VM harness failed:\nSTDOUT: {proc.stdout}\nSTDERR: {proc.stderr}"
        out = json.loads(proc.stdout)

        # Verify #installBtn visibility toggles cleanly across installed=false -> true -> false -> true
        assert out["installVisWhenMissing"] == {"hidden": False, "display": "", "cls": "", "calloutHidden": False}
        assert out["installVisAfterInstall"] == {"hidden": True, "display": "none", "cls": "hidden", "calloutHidden": True}
        assert out["installVisAfterRefreshInstalled"] == {"hidden": True, "display": "none", "cls": "hidden"}
        assert out["installVisAfterCleared"] == {"hidden": False, "display": "", "cls": "", "calloutHidden": False}
        assert out["installVisAfterReinstall"] == {"hidden": True, "display": "none", "cls": "hidden"}

        # Reinstall button sent POST /sandbox/install with force:true
        install_posts = [c for c in out["fetchCalls"] if c["url"] == "/sandbox/install" and c["method"] == "POST"]
        assert len(install_posts) == 2
        assert json.loads(install_posts[0]["body"]) == {"force": False}
        assert json.loads(install_posts[1]["body"]) == {"force": True}

        # Compact single-row topbar capability badges render green
        assert out["topBadges"] == {
            "coi": {"text": "COI", "cls": "pill ok"},
            "sab": {"text": "SAB", "cls": "pill ok"},
            "jspi": {"text": "JSPI", "cls": "pill ok"},
        }

        assert out["pausedState"] is True
        assert out["pausedBannerClass"] == "active"
        assert out["dupRes"] == {"handled": False, "deduped": True}
        assert out["resumeRes"]["pausedForRecording"] is False
        assert out["resumedBannerClass"] == ""
        assert out["runFirst"] == {"handled": True, "command": "run_script", "network": "offline", "timeout_s": 30}
        assert out["runDup"] == {"handled": False, "deduped": True}
        assert out["stopRes"] == {"handled": True, "command": "stop"}
        assert out["resetRes"] == {"handled": True, "command": "reset"}
        assert out["templateCount"] == 4
        assert out["netBadge"] == "Offline (net=0)"
        assert out["proxyChecked"] is False
        assert out["opfsChecked"] is False
        assert any(c["url"] == "/sandbox/reset" and c["method"] == "POST" for c in out["fetchCalls"])

        emitted_by_name = {e["name"]: e["payload"] for e in out["emitted"]}
        assert emitted_by_name["ask_agent"]["text"] == "Euclidean output"
        assert emitted_by_name["midi_handoff"]["filename"] == "a.mid"
        assert emitted_by_name["audio_handoff"]["filename"] == "b.wav"


# =============================================================================
# 6. modules.py Enables sandbox.unkernel_wasm (v1.0.0)
# =============================================================================


def test_module_registry_enables_sandbox_unkernel_wasm_v1():
    reg = AgentModuleRegistry()
    mod = reg.get("sandbox.unkernel_wasm")
    assert mod is not None
    assert mod.enabled is True
    assert mod.version == "1.0.0"
    assert mod.kind == "sandbox"
    assert mod.slice_target == "slice_3_5"
    for cap in (
        "coop_coep_origin",
        "shared_array_buffer",
        "wasm_linux_ready",
        "postmessage_bridge",
        "range_206_server",
        "offline_sandbox_exec",
        "midi_wav_handoff",
    ):
        assert cap in mod.capabilities
