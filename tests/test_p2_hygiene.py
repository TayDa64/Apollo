"""P2 External Model Storage, Model Tier Routing, Log Rotation & FluidSynth Hygiene Tests."""

from __future__ import annotations

import json
from pathlib import Path
import subprocess
from typing import Any, Dict, List

import pytest

from multimodal_gen.agent_bridge import AgentBridgeRegistry
from multimodal_gen.agent_runtime.settings import (
    AgentSettingsStore,
    ModelStorageConfig,
    build_model_storage_snapshot,
    classify_gguf_tier,
    discover_local_models,
    probe_gpu_vram_mb,
)
import multimodal_gen.fluidsynth_runtime as fluidsynth_runtime
from multimodal_gen.server.config import ServerConfig
from multimodal_gen.server.neural_planner import ApolloNeuralPlanner, NeuralPlannerConfig
from multimodal_gen.server.osc_server import MusicGenOSCServer


# ============================================================================
# 1. External Model Storage, Discovery, Classification & VRAM Probe
# ============================================================================


def test_classify_gguf_tier_handles_26b_e4b_and_custom():
    assert classify_gguf_tier("gemma-4-E4B-it.Q4_K_M.gguf") == "local_e4b"
    assert classify_gguf_tier("apollo-4b-finetune.gguf") == "local_e4b"
    # 26B-A4B contains both "26b" and "4b" -> must classify as local_26b
    assert classify_gguf_tier("gemma-4-26B-A4B-it.Q4_K_M.gguf") == "local_26b"
    assert classify_gguf_tier("gemma-4-26b-q4.gguf") == "local_26b"
    assert classify_gguf_tier("qwen-3-8b-instruct.gguf") == "custom"


def test_discover_local_models_scans_external_and_repo_deduplicated(monkeypatch, tmp_path):
    monkeypatch.delenv("APOLLO_MODELS_DIR", raising=False)
    monkeypatch.delenv("APOLLO_NEURAL_MODEL", raising=False)

    ext_dir = tmp_path / "external_models"
    repo_dir = tmp_path / "repo_models"
    ext_dir.mkdir()
    repo_dir.mkdir()

    # Same filename in both directories -> external models_dir copy must win without duplication
    ext_e4b = ext_dir / "gemma-4-E4B-it.Q4_K_M.gguf"
    ext_e4b.write_bytes(b"A" * (2 * 1024 * 1024))  # 2.0 MB
    repo_e4b = repo_dir / "gemma-4-E4B-it.Q4_K_M.gguf"
    repo_e4b.write_bytes(b"B" * (1 * 1024 * 1024))  # 1.0 MB duplicate in repo

    # Distinct 26B model only in external dir, custom model only in repo dir, plus non-gguf ignored
    ext_26b = ext_dir / "gemma-4-26B-A4B-it.Q4_K_M.gguf"
    ext_26b.write_bytes(b"C" * (3 * 1024 * 1024))  # 3.0 MB
    repo_custom = repo_dir / "custom-score-planner.gguf"
    repo_custom.write_bytes(b"D" * (1 * 1024 * 1024))  # 1.0 MB
    (ext_dir / "README.txt").write_text("ignore me", encoding="utf-8")

    cfg = ModelStorageConfig(models_dir=str(ext_dir), active_tier="local_e4b")
    snapshot = build_model_storage_snapshot(cfg, repo_models_dir=repo_dir, vram_hint_mb=10240)

    assert snapshot["models_dir"] == str(ext_dir)
    assert snapshot["active_tier"] == "local_e4b"
    assert snapshot["vram_hint_mb"] == 10240
    assert snapshot["total_local_models_mb"] == pytest.approx(6.0, abs=0.1)

    discovered = snapshot["discovered_models"]
    filenames = [m["filename"] for m in discovered]
    assert len(discovered) == 3
    assert filenames.count("gemma-4-E4B-it.Q4_K_M.gguf") == 1

    by_name = {m["filename"]: m for m in discovered}
    assert by_name["gemma-4-E4B-it.Q4_K_M.gguf"]["path"] == str(ext_e4b.resolve())
    assert by_name["gemma-4-E4B-it.Q4_K_M.gguf"]["tier"] == "local_e4b"
    assert by_name["gemma-4-E4B-it.Q4_K_M.gguf"]["active"] is True
    assert by_name["gemma-4-26B-A4B-it.Q4_K_M.gguf"]["tier"] == "local_26b"
    assert by_name["gemma-4-26B-A4B-it.Q4_K_M.gguf"]["active"] is False
    assert by_name["custom-score-planner.gguf"]["tier"] == "custom"
    assert by_name["custom-score-planner.gguf"]["active"] is False

    tiers = {t["tier_id"]: t for t in snapshot["tiers"]}
    assert set(tiers.keys()) == {"local_e4b", "local_26b", "remote_http"}
    assert tiers["local_e4b"]["available"] is True
    assert tiers["local_26b"]["available"] is True
    assert tiers["remote_http"]["available"] is False


def test_env_apollo_models_dir_is_scanned_by_default(monkeypatch, tmp_path):
    ext_dir = tmp_path / "env_models"
    empty_repo = tmp_path / "empty_repo_models"
    ext_dir.mkdir()
    empty_repo.mkdir()
    (ext_dir / "gemma-4-E4B-it.Q4_K_M.gguf").write_bytes(b"X" * (1024 * 1024))

    monkeypatch.setenv("APOLLO_MODELS_DIR", str(ext_dir))
    monkeypatch.delenv("APOLLO_NEURAL_MODEL", raising=False)

    cfg = ModelStorageConfig()
    assert cfg.effective_models_dir() == str(ext_dir)
    models = discover_local_models(cfg, repo_models_dir=empty_repo)
    assert len(models) == 1
    assert models[0]["tier"] == "local_e4b"
    assert models[0]["active"] is True


def test_probe_gpu_vram_mb_safe_when_nvidia_smi_absent_and_parses_when_present(monkeypatch):
    monkeypatch.setattr("multimodal_gen.agent_runtime.settings.shutil.which", lambda _name: None)
    assert probe_gpu_vram_mb(force_refresh=True) == 0

    def fake_run(cmd, **kwargs):
        return subprocess.CompletedProcess(args=cmd, returncode=0, stdout="10240\n24576\n", stderr="")

    monkeypatch.setattr("multimodal_gen.agent_runtime.settings.shutil.which", lambda _name: "nvidia-smi")
    monkeypatch.setattr("multimodal_gen.agent_runtime.settings.subprocess.run", fake_run)
    assert probe_gpu_vram_mb(force_refresh=True) == 24576
    # Cached value persists without re-running subprocess
    monkeypatch.setattr("multimodal_gen.agent_runtime.settings.shutil.which", lambda _name: None)
    assert probe_gpu_vram_mb(force_refresh=False) == 24576
    # Reset cache cleanly
    assert probe_gpu_vram_mb(force_refresh=True) == 0


# ============================================================================
# 2. Settings Persistence, Wire Contract & Neural Planner Tier Routing
# ============================================================================


def test_update_model_storage_persists_and_is_backward_compatible(monkeypatch, tmp_path):
    monkeypatch.delenv("APOLLO_MODELS_DIR", raising=False)
    settings_path = tmp_path / "agent_settings.json"
    # Legacy settings file without model_storage key
    settings_path.write_text(
        json.dumps({"schema_version": 1, "default_provider_id": "apollo_local"}),
        encoding="utf-8",
    )

    store = AgentSettingsStore(settings_path)
    loaded = store.get()
    assert loaded.model_storage.active_tier == "local_e4b"
    assert loaded.model_storage.remote_model_id == "gemma-4-26b-a4b"

    ext_dir = tmp_path / "my_models"
    ext_dir.mkdir()
    updated = store.update(
        {
            "update_model_storage": {
                "models_dir": str(ext_dir),
                "active_tier": "remote_http",
                "remote_endpoint": "http://10.0.0.5:8091/v1/chat/completions",
                "remote_model_id": "gemma-4-26b-a4b-it",
            }
        }
    )
    assert updated.model_storage.models_dir == str(ext_dir)
    assert updated.model_storage.active_tier == "remote_http"
    assert updated.model_storage.remote_endpoint == "http://10.0.0.5:8091/v1/chat/completions"
    assert updated.model_storage.remote_model_id == "gemma-4-26b-a4b-it"

    # Reload from disk and verify persistence
    reloaded = AgentSettingsStore(settings_path).get()
    assert reloaded.model_storage.models_dir == str(ext_dir)
    assert reloaded.model_storage.active_tier == "remote_http"
    assert reloaded.model_storage.remote_endpoint == "http://10.0.0.5:8091/v1/chat/completions"
    assert reloaded.model_storage.remote_model_id == "gemma-4-26b-a4b-it"


def test_agent_bridge_get_settings_exposes_frozen_model_storage_wire_contract(monkeypatch, tmp_path):
    ext_dir = tmp_path / "ext_models"
    ext_dir.mkdir()
    (ext_dir / "gemma-4-26B-A4B-it.Q4_K_M.gguf").write_bytes(b"Z" * (2 * 1024 * 1024))

    monkeypatch.delenv("APOLLO_MODELS_DIR", raising=False)
    monkeypatch.setattr("multimodal_gen.agent_runtime.settings.probe_gpu_vram_mb", lambda **kw: 10240)

    bridge = AgentBridgeRegistry(config_dir=tmp_path / "cfg")
    res = bridge.update_settings(
        {
            "update_model_storage": {
                "models_dir": str(ext_dir),
                "active_tier": "local_26b",
                "remote_endpoint": "http://127.0.0.1:9999/v1/chat/completions",
                "remote_model_id": "gemma-4-26b-a4b",
            }
        }
    )

    assert "model_storage" in res
    ms = res["model_storage"]
    expected_keys = {
        "models_dir",
        "active_tier",
        "remote_endpoint",
        "remote_model_id",
        "total_local_models_mb",
        "discovered_models",
        "tiers",
        "vram_hint_mb",
    }
    assert expected_keys.issubset(set(ms.keys()))
    assert ms["models_dir"] == str(ext_dir)
    assert ms["active_tier"] == "local_26b"
    assert ms["remote_endpoint"] == "http://127.0.0.1:9999/v1/chat/completions"
    assert ms["remote_model_id"] == "gemma-4-26b-a4b"
    assert ms["vram_hint_mb"] == 10240
    assert isinstance(ms["total_local_models_mb"], float)
    assert len(ms["tiers"]) == 3
    tier_map = {t["tier_id"]: t for t in ms["tiers"]}
    assert tier_map["local_26b"]["available"] is True
    assert tier_map["remote_http"]["available"] is True

    active_26b = [m for m in ms["discovered_models"] if m["tier"] == "local_26b"]
    assert len(active_26b) == 1
    assert active_26b[0]["active"] is True


def test_neural_planner_routes_tiers_and_respects_env_overrides(monkeypatch, tmp_path):
    monkeypatch.delenv("APOLLO_NEURAL_MODEL", raising=False)
    monkeypatch.delenv("APOLLO_NEURAL_ENDPOINT", raising=False)
    monkeypatch.delenv("APOLLO_NEURAL_MODEL_ID", raising=False)
    monkeypatch.delenv("APOLLO_NEURAL_PLANNER", raising=False)
    monkeypatch.delenv("APOLLO_MODELS_DIR", raising=False)

    ext_dir = tmp_path / "ext_models"
    empty_repo = tmp_path / "empty_repo_models"
    ext_dir.mkdir()
    empty_repo.mkdir()
    fake_server = tmp_path / "llama-server.exe"
    fake_server.write_bytes(b"bin")
    monkeypatch.setenv("APOLLO_LLAMA_SERVER_BIN", str(fake_server))

    e4b_file = ext_dir / "gemma-4-E4B-it.Q4_K_M.gguf"
    e4b_file.write_bytes(b"e4b")
    moe_26b_file = ext_dir / "gemma-4-26B-A4B-it.Q4_K_M.gguf"
    moe_26b_file.write_bytes(b"26b")

    # 1) local_e4b resolves external E4B GGUF
    storage_e4b = ModelStorageConfig(models_dir=str(ext_dir), active_tier="local_e4b")
    planner = ApolloNeuralPlanner(model_storage=storage_e4b, repo_models_dir=empty_repo)
    probe_e4b = planner.probe()
    assert probe_e4b["ready"] is True
    assert probe_e4b["transport"] == "local_llama_server"
    assert Path(planner.config.model_path).resolve() == e4b_file.resolve()

    # 2) Dynamic switch to local_26b resolves 26B GGUF & calls stop on old server manager
    stop_calls: List[int] = []
    monkeypatch.setattr(planner._server_manager, "stop", lambda: stop_calls.append(1))
    probe_26b = planner.apply_model_storage(
        {"models_dir": str(ext_dir), "active_tier": "local_26b"},
        repo_models_dir=empty_repo,
    )
    assert len(stop_calls) == 1
    assert probe_26b["ready"] is True
    assert probe_26b["transport"] == "local_llama_server"
    assert Path(planner.config.model_path).resolve() == moe_26b_file.resolve()
    assert planner.config.model_id == "apollo-gemma-4-26b-a4b"

    # 3) Dynamic switch to remote_http routes to remote_endpoint + remote_model_id
    probe_remote = planner.apply_model_storage(
        {
            "models_dir": str(ext_dir),
            "active_tier": "remote_http",
            "remote_endpoint": "http://gpu-box:8091/v1/chat/completions",
            "remote_model_id": "gemma-4-26b-a4b",
        },
        repo_models_dir=empty_repo,
    )
    assert len(stop_calls) == 2
    assert probe_remote["ready"] is True
    assert probe_remote["transport"] == "remote_http"
    assert probe_remote["endpoint_url"] == "http://gpu-box:8091/v1/chat/completions"
    assert probe_remote["model_id"] == "gemma-4-26b-a4b"

    # 4) remote_http with empty endpoint reports missing_endpoint_url cleanly
    probe_missing = planner.apply_model_storage(
        {"models_dir": str(ext_dir), "active_tier": "remote_http", "remote_endpoint": ""},
        repo_models_dir=empty_repo,
    )
    assert probe_missing["ready"] is False
    assert probe_missing["reason"] == "missing_endpoint_url"

    # 5) Explicit APOLLO_NEURAL_MODEL env var overrides model_storage
    override_model = tmp_path / "override-gemma.gguf"
    override_model.write_bytes(b"override")
    monkeypatch.setenv("APOLLO_NEURAL_MODEL", str(override_model))
    cfg_override = NeuralPlannerConfig.from_env(model_storage=storage_e4b, repo_models_dir=empty_repo)
    assert cfg_override.model_path == str(override_model)
    assert cfg_override.endpoint_url is None


# ============================================================================
# 3. Rotating Log Hygiene
# ============================================================================


def test_server_config_default_log_rotation_bounds():
    cfg = ServerConfig()
    assert cfg.log_max_bytes == 5 * 1024 * 1024
    assert cfg.log_backup_count == 3


def test_osc_server_log_rotates_and_caps_disk_usage(tmp_path):
    log_path = tmp_path / "gateway.log"
    cfg = ServerConfig(
        verbose=False,
        log_file=str(log_path),
        log_max_bytes=512,
        log_backup_count=3,
    )
    server = MusicGenOSCServer(config=cfg)
    try:
        # Write UTF-8 emoji + printf-style '%' signs exceeding multiple rollovers
        for i in range(60):
            server._log(f"✅ [{i:03d}] 50.0% - Scanning expansions: kit_{i}.wav {'X' * 40}")
    finally:
        server.close_log_handler()

    assert log_path.exists()
    assert log_path.stat().st_size <= 640  # active file strictly bounded near maxBytes
    assert (tmp_path / "gateway.log.1").exists()
    assert (tmp_path / "gateway.log.2").exists()
    assert (tmp_path / "gateway.log.3").exists()
    # Backup count cap respected: .4 must never exist
    assert not (tmp_path / "gateway.log.4").exists()

    # Total bytes across active + all backups remains strictly bounded
    total_bytes = sum(p.stat().st_size for p in tmp_path.glob("gateway.log*"))
    assert total_bytes < 4 * 1024


# ============================================================================
# 4. FluidSynth Repo-Local Precedence
# ============================================================================


def test_fluidsynth_prefers_repo_local_tools_over_path_and_sibling(monkeypatch, tmp_path):
    repo_root = tmp_path / "apollo"
    repo_exe = repo_root / "tools" / "fluidsynth" / "fluidsynth-v2.6.2-win10-x64" / "bin" / "fluidsynth.exe"
    repo_exe.parent.mkdir(parents=True)
    repo_exe.write_bytes(b"repo-exe")

    sibling_exe = tmp_path / "tools" / "fluidsynth-2.4.7-win10-x64" / "bin" / "fluidsynth.exe"
    sibling_exe.parent.mkdir(parents=True)
    sibling_exe.write_bytes(b"sibling-exe")

    path_exe = tmp_path / "legacy_muse_ai" / "bin" / "fluidsynth.exe"
    path_exe.parent.mkdir(parents=True)
    path_exe.write_bytes(b"path-exe")

    monkeypatch.setattr(fluidsynth_runtime, "_get_repo_root", lambda: repo_root)
    monkeypatch.delenv("APOLLO_FLUIDSYNTH_EXE", raising=False)
    monkeypatch.delenv("MUSE_FLUIDSYNTH_EXE", raising=False)
    monkeypatch.setattr(fluidsynth_runtime.shutil, "which", lambda _name: str(path_exe))

    # Repo-local tools/ must beat both system PATH and sibling ../tools/
    assert fluidsynth_runtime.resolve_fluidsynth_executable() == str(repo_exe.resolve())

    # Explicit env override still beats repo-local
    override_exe = tmp_path / "custom" / "fluidsynth.exe"
    override_exe.parent.mkdir(parents=True)
    override_exe.write_bytes(b"override")
    monkeypatch.setenv("APOLLO_FLUIDSYNTH_EXE", str(override_exe))
    assert fluidsynth_runtime.resolve_fluidsynth_executable() == str(override_exe.resolve())


def test_fluidsynth_falls_back_to_path_then_sibling_when_repo_local_absent(monkeypatch, tmp_path):
    repo_root = tmp_path / "apollo"
    repo_root.mkdir()

    sibling_exe = tmp_path / "tools" / "fluidsynth-2.4.7-win10-x64" / "bin" / "fluidsynth.exe"
    sibling_exe.parent.mkdir(parents=True)
    sibling_exe.write_bytes(b"sibling-exe")

    path_exe = tmp_path / "system_bin" / "fluidsynth.exe"
    path_exe.parent.mkdir(parents=True)
    path_exe.write_bytes(b"path-exe")

    monkeypatch.setattr(fluidsynth_runtime, "_get_repo_root", lambda: repo_root)
    monkeypatch.delenv("APOLLO_FLUIDSYNTH_EXE", raising=False)
    monkeypatch.delenv("MUSE_FLUIDSYNTH_EXE", raising=False)
    monkeypatch.setattr(fluidsynth_runtime.shutil, "which", lambda _name: str(path_exe))

    assert fluidsynth_runtime.resolve_fluidsynth_executable() == str(path_exe.resolve())

    monkeypatch.setattr(fluidsynth_runtime.shutil, "which", lambda _name: None)
    assert fluidsynth_runtime.resolve_fluidsynth_executable() == str(sibling_exe.resolve())
