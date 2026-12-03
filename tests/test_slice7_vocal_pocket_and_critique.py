"""Slice 7 Pillar B Tests:
1. P0 Bug #8 fix: `apply_vocal_pocket_carving()` safely merges ONLY valid ScorePlanV1
   track updates, validates with `ScorePlanV1.model_validate(...)`, preserves all core
   ScorePlanV1 fields, strips forbidden partial-patch keys, and attaches
   `vocal_pocket_metadata` (`modified_tracks`, `vocal_pocket_bars`,
   `call_response_gap_bars`, `target_headroom_db`) to task metadata.
2. Belt-and-suspenders #5: Empty-prompt auto-synthesis in `worker.py`.
3. Markdown critique (`opinion_markdown`, `highlighted_sections`,
   `highlighted_bar_ranges`, `highlighted_tracks`) persistence with zero-PII
   sanitization in `memory.py`, `rsi/record_feedback`, and reflection inside
   `gepa_evolver.py` proposal summaries & `negative_pattern_notes`.
4. Targeted critique-guided highlighted-section repair (`rsi/repair_highlighted`)
   via `agent_bridge.py` AND live HTTP POST on `MusicGenJSONRPCServer`, strictly
   scoped to highlighted sections/bar ranges/tracks.
"""

from __future__ import annotations

import copy
import json
from pathlib import Path
from typing import Any, Dict, Optional, Tuple
import urllib.request

import pytest

from apollo_colab_kit.schemas.score_plan import ScorePlanV1

from multimodal_gen.agent_bridge import AgentBridgeRegistry
from multimodal_gen.agent_runtime.gepa_evolver import GepaGenrePackEvolver
from multimodal_gen.agent_runtime.memory import ProducerFeedbackStore
from multimodal_gen.server.config import SCHEMA_VERSION, ServerConfig
from multimodal_gen.server.jsonrpc_server import MusicGenJSONRPCServer
from multimodal_gen.server.worker import (
    GenerationRequest,
    GenerationWorker,
    Task,
    apply_vocal_pocket_carving,
    build_run_generation_kwargs,
    synthesize_prompt_if_blank,
)


def _post_jsonrpc(
    port: int,
    method: str,
    params: Optional[Dict[str, Any]] = None,
    req_id: Any = 1,
) -> Tuple[int, Dict[str, Any]]:
    payload = {
        "jsonrpc": "2.0",
        "method": method,
        "params": params if params is not None else {},
        "id": req_id,
    }
    raw = json.dumps(payload).encode("utf-8")
    req = urllib.request.Request(
        f"http://127.0.0.1:{port}",
        data=raw,
        headers={"Content-Type": "application/json"},
        method="POST",
    )
    with urllib.request.urlopen(req, timeout=10.0) as resp:
        return int(resp.status), json.loads(resp.read().decode("utf-8"))


def _full_multi_section_score_plan() -> Dict[str, Any]:
    """Valid 32-bar ScorePlanV1 with Intro, Verse 1, Chorus 1, and Bridge."""
    return {
        "schema_version": "score_plan_v1",
        "prompt": "Driving classic rock anthem in E minor at 118 bpm",
        "bpm": 118.0,
        "key": "E",
        "mode": "minor",
        "time_signature": [4, 4],
        "genre": "classic_rock",
        "duration_bars": 32,
        "sections": [
            {"name": "Intro", "type": "intro", "bars": 8, "energy": 0.45, "tension": 0.35},
            {"name": "Verse 1", "type": "verse", "bars": 8, "energy": 0.62, "tension": 0.52},
            {"name": "Chorus 1", "type": "chorus", "bars": 8, "energy": 0.78, "tension": 0.72},
            {"name": "Bridge", "type": "bridge", "bars": 8, "energy": 0.68, "tension": 0.64},
        ],
        "chord_map": [
            {"bar": 1, "chord": "Em7"},
            {"bar": 3, "chord": "C"},
            {"bar": 5, "chord": "G"},
            {"bar": 7, "chord": "D"},
            {"bar": 9, "chord": "Em7"},
            {"bar": 11, "chord": "D"},
            {"bar": 13, "chord": "C"},
            {"bar": 15, "chord": "D"},
            {"bar": 17, "chord": "G"},
            {"bar": 19, "chord": "D"},
            {"bar": 21, "chord": "Em7"},
            {"bar": 23, "chord": "C"},
            {"bar": 25, "chord": "Em7"},
            {"bar": 27, "chord": "C"},
            {"bar": 29, "chord": "G"},
            {"bar": 31, "chord": "D"},
        ],
        "tension_curve": [
            0.30, 0.32, 0.34, 0.36, 0.38, 0.40, 0.42, 0.44,
            0.48, 0.50, 0.52, 0.54, 0.56, 0.58, 0.60, 0.62,
            0.70, 0.72, 0.74, 0.76, 0.78, 0.80, 0.78, 0.74,
            0.60, 0.62, 0.64, 0.66, 0.68, 0.70, 0.66, 0.60,
        ],
        "tracks": [
            {"role": "drums", "instrument": "acoustic_drums", "density": 0.78},
            {"role": "bass", "instrument": "electric_bass", "octave": 2, "density": 0.55},
            {"role": "keys", "instrument": "organ", "octave": 4, "density": 0.65},
            {"role": "lead", "instrument": "electric_guitar", "octave": 4, "density": 0.84},
        ],
    }


# =============================================================================
# 1. P0 BUG #8 — VOCAL POCKET CARVING RETURNS STRICT VALID ScorePlanV1 + METADATA
# =============================================================================


def test_apply_vocal_pocket_carving_validates_score_plan_v1_and_stores_metadata(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    original_plan = _full_multi_section_score_plan()
    # Confirm input itself is strictly valid ScorePlanV1
    ScorePlanV1.model_validate(original_plan)

    req = GenerationRequest(
        prompt=original_plan["prompt"],
        request_id="req-vp-p0",
        genre="classic_rock",
        bpm=118,
        key="E",
        mode="minor",
        duration_bars=32,
        vocal_pocket=True,
        output_dir=str(tmp_path),
        score_plan=copy.deepcopy(original_plan),
    )

    carved_plan, vp_meta = apply_vocal_pocket_carving(
        req,
        score_plan=original_plan,
        genre_id="classic_rock",
        bpm=118.0,
        time_signature=(4, 4),
        total_bars=32,
    )

    assert carved_plan is not None
    assert vp_meta is not None

    # Strictly validates against frozen ScorePlanV1 (0 Pydantic errors!)
    validated = ScorePlanV1.model_validate(carved_plan)
    assert validated.prompt == original_plan["prompt"]
    assert validated.bpm == 118.0
    assert validated.key == "E"
    assert validated.mode == "minor"
    assert len(validated.sections) == 4
    assert len(validated.tracks) == 4

    # Forbidden partial-patch keys MUST NOT exist on the ScorePlanV1 dict
    for forbidden_key in (
        "modified_tracks",
        "vocal_pocket_bars",
        "call_response_gap_bars",
        "target_headroom_db",
    ):
        assert forbidden_key not in carved_plan

    # Lead density was safely carved
    lead_track = next(t for t in validated.tracks if t.role == "lead")
    assert lead_track.density is not None and lead_track.density <= 0.45

    # Metadata carries all four pocket fields cleanly
    assert vp_meta["enabled"] is True
    assert vp_meta["target_headroom_db"] == pytest.approx(-6.0)
    assert isinstance(vp_meta["vocal_pocket_bars"], list) and len(vp_meta["vocal_pocket_bars"]) > 0
    assert isinstance(vp_meta["call_response_gap_bars"], list) and len(vp_meta["call_response_gap_bars"]) > 0
    assert "electric_guitar" in vp_meta["modified_tracks"]

    # When score_plan is None, apply_vocal_pocket_carving MUST return (None, meta)
    none_plan, none_meta = apply_vocal_pocket_carving(
        req,
        score_plan=None,
        genre_id="classic_rock",
        bpm=118.0,
        time_signature=(4, 4),
        total_bars=32,
    )
    assert none_plan is None
    assert none_meta is not None and none_meta["enabled"] is True

    # End-to-end GenerationWorker._execute_task attaches vocal_pocket_metadata & valid ScorePlanV1
    captured_kwargs: Dict[str, Any] = {}

    def _fake_run_generation(**kw: Any) -> Dict[str, Any]:
        captured_kwargs.update(kw)
        # Validate right inside run_generation just like the real backend does
        ScorePlanV1.model_validate(kw["score_plan"])
        return {
            "midi": str(tmp_path / "vp_out.mid"),
            "audio": "",
            "bpm": 118,
            "key": "E minor",
            "genre": "classic_rock",
            "sections": [],
            "samples": [],
        }

    import main as main_mod

    monkeypatch.setattr(main_mod, "run_generation", _fake_run_generation)
    worker = GenerationWorker(max_workers=1)
    try:
        task = Task(id="t-vp-p0", request=req, request_id=req.request_id)
        result = worker._execute_task(task)
        assert result.success is True, f"Worker failed: {result.error_message}"
        assert isinstance(captured_kwargs["score_plan"], dict)
        ScorePlanV1.model_validate(captured_kwargs["score_plan"])
        assert "vocal_pocket_metadata" in result.metadata
        vpm = result.metadata["vocal_pocket_metadata"]
        assert vpm["target_headroom_db"] == pytest.approx(-6.0)
        assert len(vpm["vocal_pocket_bars"]) > 0
        assert len(vpm["call_response_gap_bars"]) > 0
        assert "electric_guitar" in vpm["modified_tracks"]
    finally:
        worker.shutdown(wait=False)


# =============================================================================
# 2. BELT-AND-SUSPENDERS #5 — EMPTY-PROMPT AUTO-SYNTHESIS IN worker.py
# =============================================================================


def test_empty_prompt_auto_synthesis_in_worker(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
) -> None:
    # A. Blank prompt with genre + bpm + duration_seconds + vocal_pocket
    req_blank = GenerationRequest(
        prompt="   ",
        genre="classic_rock",
        bpm=118,
        key="E",
        mode="minor",
        duration_seconds=180.0,
        vocal_pocket=True,
        output_dir=str(tmp_path),
        options={"neural_planner": "off"},
    )
    synthesized = synthesize_prompt_if_blank(req_blank)
    assert synthesized.strip() != ""
    assert "classic rock" in synthesized.lower()
    assert "118 bpm" in synthesized.lower()
    assert "3 minute" in synthesized.lower()
    assert "vocal pocket" in synthesized.lower()

    kwargs = build_run_generation_kwargs(req_blank, output_dir=str(tmp_path), progress_callback=lambda *_: None)
    assert kwargs["prompt"] == synthesized
    assert kwargs["genre_override"] == "classic_rock"
    assert kwargs["bpm_override"] == 118

    # B. Blank prompt with Role-Slot genre_mix
    req_mix = GenerationRequest(
        prompt="",
        genre="auto",
        duration_bars=32,
        genre_mix={
            "schema_version": "genre_mix_v1",
            "base_genre": "ethio_jazz",
            "slots": {"rhythm": "trap", "bass": "g_funk"},
        },
        output_dir=str(tmp_path),
    )
    mix_prompt = synthesize_prompt_if_blank(req_mix)
    assert "ethio jazz" in mix_prompt.lower()
    assert "trap" in mix_prompt.lower()
    assert "32 bars" in mix_prompt.lower()

    # C. Non-blank prompt is preserved verbatim
    req_real = GenerationRequest(prompt="Midnight Rhodes neo-soul jam at 88 bpm", genre="neo_soul")
    assert synthesize_prompt_if_blank(req_real) == "Midnight Rhodes neo-soul jam at 88 bpm"

    # D. GenerationWorker._execute_task auto-synthesizes before calling run_generation
    captured: Dict[str, Any] = {}

    def _fake_run_generation(**kw: Any) -> Dict[str, Any]:
        captured.update(kw)
        return {
            "midi": str(tmp_path / "blank_prompt.mid"),
            "audio": "",
            "bpm": kw.get("bpm_override") or 118,
            "key": "E minor",
            "genre": kw.get("genre_override") or "classic_rock",
            "sections": [],
            "samples": [],
        }

    import main as main_mod

    monkeypatch.setattr(main_mod, "run_generation", _fake_run_generation)
    worker = GenerationWorker(max_workers=1)
    try:
        task = Task(id="t-blank", request=req_blank, request_id="req-blank")
        res = worker._execute_task(task)
        assert res.success is True
        assert captured["prompt"].strip() != ""
        assert "classic rock" in captured["prompt"].lower()
        assert res.metadata.get("synthesized_prompt") == captured["prompt"]
    finally:
        worker.shutdown(wait=False)


# =============================================================================
# 3. MARKDOWN CRITIQUE PERSISTENCE, ZERO-PII SCRUBBING & GEPA REFLECTION
# =============================================================================


def test_rsi_record_feedback_critique_persisted_zero_pii_and_consumed_by_gepa(tmp_path: Path) -> None:
    cfg_dir = tmp_path / "apollo_cfg"
    registry = AgentBridgeRegistry(config_dir=cfg_dir)

    # Record 5 corroborating signals across 2 sessions with Markdown critiques & accidental PII
    critique_md = (
        "## Chorus 1 Notes\n"
        "- Chorus hook feels too low; **lift lead melody higher**\n"
        "- Intro drums are too busy, make drums simpler\n"
        "- Ref file: C:\\Users\\Alice\\Desktop\\demo.wav /Users/alice/test.mid alice@studio.io https://secret.local/a"
    )
    sessions = [
        ("sess_a", -1, critique_md, ["Chorus 1", "Intro"], [[17, 24], [1, 8]], ["lead", "drums"]),
        ("sess_a", -1, "Lead needs higher chorus hook and simpler drums", ["Chorus 1"], [[17, 24]], ["lead"]),
        ("sess_b", -1, "Simpler intro drums please", ["Intro"], [[1, 8]], ["drums"]),
        ("sess_b", 1, "Loved the bass groove in Verse 1", ["Verse 1"], [[9, 16]], ["bass"]),
        ("sess_b", 1, "Bridge chords work well after tweak", ["Bridge"], [[25, 32]], ["keys"]),
    ]

    for sid, lbl, md, secs, ranges, trks in sessions:
        res = registry.handle_jsonrpc(
            "rsi/record_feedback",
            {
                "schema_version": 1,
                "session_id": sid,
                "genre_id": "classic_rock",
                "binary_label": lbl,
                "opinion_markdown": md,
                "highlighted_sections": secs,
                "highlighted_bar_ranges": ranges,
                "highlighted_tracks": trks,
                "verifier_reward": 0.80,
            },
        )
        assert res["schema_version"] == 1
        assert res["status"] == "ok"
        assert res["recorded"] is True
        assert res["has_opinion_markdown"] is True
        assert res["highlighted_sections"] == secs
        assert res["highlighted_tracks"] == trks

    # Verify JSONL on disk preserves musical Markdown but scrubs all PII
    fb_path = registry.memory_store.feedback_store.storage_path
    raw_disk = fb_path.read_text(encoding="utf-8")
    assert "## Chorus 1 Notes" in raw_disk
    assert "**lift lead melody higher**" in raw_disk
    assert "Alice" not in raw_disk
    assert "alice@studio.io" not in raw_disk
    assert "https://secret.local" not in raw_disk
    assert "[redacted_path]" in raw_disk
    assert "[redacted_email]" in raw_disk
    assert "[redacted_url]" in raw_disk

    # Query filtering by section, track, and has_opinion
    chorus_rows = registry.memory_store.query_producer_feedback(
        genre_id="classic_rock",
        section="Chorus 1",
        has_opinion=True,
    )
    assert len(chorus_rows) == 2
    drum_rows = registry.memory_store.query_producer_feedback(
        genre_id="classic_rock",
        track="drums",
    )
    assert len(drum_rows) == 2

    # Generate GEPA proposal -> summary & negative_pattern_notes reflect producer critiques
    evolver = GepaGenrePackEvolver(
        feedback_store=ProducerFeedbackStore(feedback_path=fb_path),
        proposals_dir=cfg_dir / "rsi" / "proposals",
        genre_packs_dir=cfg_dir / "genre_packs",
        history_dir=cfg_dir / "rsi" / "pack_history",
    )
    proposals = evolver.generate_proposals(genre_id="classic_rock")
    assert len(proposals) == 1
    card = proposals[0]
    assert card["genre_id"] == "classic_rock"
    assert card["critique_count"] >= 5
    assert "Chorus 1" in card["highlighted_sections"]
    assert "lead" in card["highlighted_tracks"] or "drums" in card["highlighted_tracks"]
    assert "critique" in card["summary"].lower()
    assert "Chorus 1" in card["summary"]
    assert any("Chorus 1" in note or "higher" in note.lower() for note in card["negative_pattern_notes"])


# =============================================================================
# 4. TARGETED HIGHLIGHTED REPAIR (`rsi/repair_highlighted`) — BRIDGE & LIVE HTTP
# =============================================================================


def test_rsi_repair_highlighted_scoped_strictly_to_highlighted_sections_and_tracks(
    tmp_path: Path,
) -> None:
    cfg_dir = tmp_path / "apollo_cfg"
    registry = AgentBridgeRegistry(config_dir=cfg_dir)

    # Case A: "higher chorus hook" scoped strictly to Chorus 1 + lead
    base_plan = _full_multi_section_score_plan()
    res_chorus = registry.handle_jsonrpc(
        "rsi/repair_highlighted",
        {
            "schema_version": 1,
            "genre_id": "classic_rock",
            "binary_label": -1,
            "opinion_markdown": "Chorus 1 needs a higher chorus hook so the lead stands out!",
            "highlighted_sections": ["Chorus 1"],
            "highlighted_bar_ranges": [[17, 24]],
            "highlighted_tracks": ["lead"],
            "score_plan": copy.deepcopy(base_plan),
            "session_id": "sess-repair-1",
            "provider_id": "apollo_local",
        },
    )
    assert res_chorus["schema_version"] == 1
    assert res_chorus["status"] == "ok"
    assert res_chorus["repaired"] is True
    assert res_chorus["feedback_id"] != ""
    assert res_chorus["repaired_sections"] == ["Chorus 1"]
    assert res_chorus["repaired_tracks"] == ["lead"]
    assert res_chorus["repaired_bar_ranges"] == [[17, 24]]
    assert len(res_chorus["applied_changes"]) >= 2
    assert any(a["tool_name"] == "transpose_track_notes" and a["params"]["semitones"] == 12 for a in res_chorus["daw_actions"])
    assert res_chorus["regeneration_targets"][0]["start_bar"] == 16
    assert res_chorus["regeneration_targets"][0]["end_bar"] == 24
    assert res_chorus["diagnostic"] is not None
    assert res_chorus["diagnostic"]["schema_version"] == "apollo_diag_v1"

    repaired_plan = ScorePlanV1.model_validate(res_chorus["score_plan"]).to_schema_dict()
    assert repaired_plan != base_plan
    # Chorus 1 energy/tension lifted, Intro / Verse 1 / Bridge UNTOUCHED!
    assert repaired_plan["sections"][0] == base_plan["sections"][0]
    assert repaired_plan["sections"][1] == base_plan["sections"][1]
    assert repaired_plan["sections"][3] == base_plan["sections"][3]
    assert repaired_plan["sections"][2]["energy"] > base_plan["sections"][2]["energy"]
    # Lead raised +1 octave, drums / bass / keys UNTOUCHED!
    assert repaired_plan["tracks"][0] == base_plan["tracks"][0]
    assert repaired_plan["tracks"][1] == base_plan["tracks"][1]
    assert repaired_plan["tracks"][2] == base_plan["tracks"][2]
    assert repaired_plan["tracks"][3]["octave"] == base_plan["tracks"][3]["octave"] + 1
    # Tension curve outside bars 17-24 UNTOUCHED!
    assert repaired_plan["tension_curve"][:16] == base_plan["tension_curve"][:16]
    assert repaired_plan["tension_curve"][24:] == base_plan["tension_curve"][24:]

    # Critique was also persisted into ProducerFeedbackV1 JSONL!
    stored = registry.memory_store.query_producer_feedback(session_id="sess-repair-1")
    assert len(stored) == 1
    assert stored[0]["feedback_id"] == res_chorus["feedback_id"]
    assert "higher chorus hook" in stored[0]["opinion_markdown"]

    # Case B: "simpler intro drums" scoped strictly to Intro + drums
    res_intro = registry.handle_jsonrpc(
        "rsi/repair_highlighted",
        {
            "schema_version": 1,
            "genre_id": "classic_rock",
            "opinion_markdown": "Simpler intro drums — strip back the busy opening",
            "highlighted_sections": ["Intro"],
            "highlighted_tracks": ["drums"],
            "score_plan": copy.deepcopy(base_plan),
            "session_id": "sess-repair-2",
        },
    )
    assert res_intro["status"] == "ok"
    assert res_intro["repaired"] is True
    assert res_intro["repaired_sections"] == ["Intro"]
    assert res_intro["repaired_tracks"] == ["drums"]
    intro_plan = ScorePlanV1.model_validate(res_intro["score_plan"]).to_schema_dict()
    assert intro_plan["tracks"][0]["density"] < base_plan["tracks"][0]["density"]
    assert intro_plan["tracks"][1:] == base_plan["tracks"][1:]
    assert intro_plan["sections"][0]["energy"] < base_plan["sections"][0]["energy"]
    assert intro_plan["sections"][1:] == base_plan["sections"][1:]

    # Case C: "different bridge chords" scoped strictly to Bridge bars 25-32
    res_bridge = registry.handle_jsonrpc(
        "rsi/repair_highlighted",
        {
            "schema_version": 1,
            "genre_id": "classic_rock",
            "opinion_markdown": "Different bridge chords with fresh harmonic departure",
            "highlighted_sections": ["Bridge"],
            "highlighted_bar_ranges": [[25, 32]],
            "highlighted_tracks": ["keys"],
            "score_plan": copy.deepcopy(base_plan),
            "session_id": "sess-repair-3",
        },
    )
    assert res_bridge["status"] == "ok"
    bridge_plan = ScorePlanV1.model_validate(res_bridge["score_plan"]).to_schema_dict()
    orig_pre_bridge = [c for c in base_plan["chord_map"] if c["bar"] < 25]
    new_pre_bridge = [c for c in bridge_plan["chord_map"] if c["bar"] < 25]
    assert new_pre_bridge == orig_pre_bridge  # Intro/Verse/Chorus chords untouched!
    orig_bridge_chords = [c["chord"] for c in base_plan["chord_map"] if c["bar"] >= 25]
    new_bridge_chords = [c["chord"] for c in bridge_plan["chord_map"] if c["bar"] >= 25]
    assert new_bridge_chords != orig_bridge_chords  # Bridge chords genuinely changed!


def test_rsi_repair_highlighted_live_http_jsonrpc_server(tmp_path: Path) -> None:
    bridge = AgentBridgeRegistry(config_dir=tmp_path / "apollo_cfg")
    server = MusicGenJSONRPCServer(
        config=ServerConfig(verbose=False),
        host="127.0.0.1",
        port=0,
        agent_bridge=bridge,
    )
    server.start_async()
    assert server.port > 0

    try:
        # Test live HTTP round-trip BOTH with a ScorePlanV1 and without score_plan (direct DAW session)
        status1, body1 = _post_jsonrpc(
            server.port,
            "rsi/repair_highlighted",
            {
                "schema_version": 1,
                "genre_id": "funk",
                "binary_label": -1,
                "opinion_markdown": "Need more bass pocket in Verse 1",
                "highlighted_sections": ["Verse 1"],
                "highlighted_bar_ranges": [[9, 16]],
                "highlighted_tracks": ["bass"],
                "score_plan": _full_multi_section_score_plan(),
                "session_id": "sess-http-1",
                "provider_id": "apollo_local",
            },
            req_id=101,
        )
        assert status1 == 200
        assert "error" not in body1
        res1 = body1["result"]
        assert res1["schema_version"] == SCHEMA_VERSION
        assert res1["status"] == "ok"
        assert res1["repaired"] is True
        assert res1["repaired_sections"] == ["Verse 1"]
        assert res1["repaired_tracks"] == ["bass"]
        assert len(res1["daw_actions"]) >= 1
        assert res1["score_plan"] is not None
        ScorePlanV1.model_validate(res1["score_plan"])

        # Direct session repair without score_plan (JUCE highlight-only flow)
        status2, body2 = _post_jsonrpc(
            server.port,
            "rsi/repair_highlighted",
            {
                "schema_version": 1,
                "genre_id": "classic_rock",
                "opinion_markdown": "Higher chorus hook on lead guitar",
                "highlighted_sections": ["Chorus 1"],
                "highlighted_bar_ranges": [[17, 24]],
                "highlighted_tracks": ["lead"],
                "session_id": "sess-http-2",
            },
            req_id=102,
        )
        assert status2 == 200
        assert "error" not in body2
        res2 = body2["result"]
        assert res2["schema_version"] == SCHEMA_VERSION
        assert res2["status"] == "ok"
        assert res2["repaired"] is True
        assert res2["repaired_sections"] == ["Chorus 1"]
        assert res2["repaired_tracks"] == ["lead"]
        assert any(a["tool_name"] == "transpose_track_notes" for a in res2["daw_actions"])
        assert res2["regeneration_targets"][0]["start_bar"] == 16
        assert res2["regeneration_targets"][0]["end_bar"] == 24
        assert res2["score_plan"] is None
    finally:
        server.stop()
