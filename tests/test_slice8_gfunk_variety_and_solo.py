"""Slice 8 & Round-2 Pillar B Tests: Reusable Archetype/Palette Runtime Integration,
Authentic 90s West Coast G-Funk Breathing-Space Musicology, Canonical 6-Step Planner
Pipeline, Articulation/Groove Fixes & Spotlight Breakdown-to-Climax Solo.
"""

from __future__ import annotations

import math
from typing import Any, Dict, List, Optional, Tuple, Union

import mido
import pytest

from multimodal_gen.articulation_translator import translate_and_express
from multimodal_gen.genre_pack_adapter import (
    compile_frontier_brief,
    compile_local_brief,
    get_runtime_spec,
    list_runtime_archetypes,
    select_runtime_archetype,
)
from multimodal_gen.groove_clock import GENRE_GROOVE_SPECS, get_genre_groove_spec
from multimodal_gen.phrase_composer import PhraseNote
from multimodal_gen.score_plan_adapter import build_arrangement_from_plan, score_plan_to_parsed_prompt
from multimodal_gen.score_plan_binder import audit_midi_continuity, generate_score_plan_midi
from multimodal_gen.server.neural_planner import (
    ApolloNeuralPlanner,
    NeuralPlannerConfig,
    apply_archetype_to_plan,
    ensure_plan_hygiene,
)
from multimodal_gen.synthesizers.neural_runtime import (
    NeuralBackendConfig,
    NeuralBackendStatus,
    NeuralGenerationRequest,
    NeuralGenerationResponse,
    NeuralRenderResult,
    NeuralRuntimeProtocol,
    ScorePlanV1,
)


# =============================================================================
# HELPERS
# =============================================================================


def _extract_track_notes(track: mido.MidiTrack) -> List[Tuple[int, int, int]]:
    """Return list of (start_tick, pitch, velocity) for all note_on > 0."""
    cur = 0
    out: List[Tuple[int, int, int]] = []
    for msg in track:
        cur += int(msg.time)
        if msg.type == "note_on" and msg.velocity > 0:
            out.append((cur, int(msg.note), int(msg.velocity)))
    return out


def _extract_track_ccs(track: mido.MidiTrack) -> List[Tuple[int, int, int]]:
    """Return list of (tick, control, value) for all control_change messages."""
    cur = 0
    out: List[Tuple[int, int, int]] = []
    for msg in track:
        cur += int(msg.time)
        if msg.type == "control_change":
            out.append((cur, int(msg.control), int(msg.value)))
    return out


def _extract_track_pitchwheels(track: mido.MidiTrack) -> List[Tuple[int, int]]:
    """Return list of (tick, pitch) for all pitchwheel messages."""
    cur = 0
    out: List[Tuple[int, int]] = []
    for msg in track:
        cur += int(msg.time)
        if msg.type == "pitchwheel":
            out.append((cur, int(msg.pitch)))
    return out


def _extract_track_programs(mid: mido.MidiFile) -> Dict[str, int]:
    """Return mapping of track_name -> GM program for all melodic tracks."""
    progs: Dict[str, int] = {}
    for tr in mid.tracks:
        for msg in tr:
            if msg.type == "program_change":
                progs[str(tr.name)] = int(msg.program)
                break
    return progs


def _notes_in_bar_range(
    events: List[Tuple[int, int, int]],
    start_bar_1based: int,
    end_bar_1based: int,
    ticks_per_bar: int = 1920,
) -> List[Tuple[int, int, int]]:
    lo = (start_bar_1based - 1) * ticks_per_bar
    hi = end_bar_1based * ticks_per_bar
    return [(t, p, v) for (t, p, v) in events if lo <= t < hi]


def _lead_full_bar_rest_ratio(lead_evs: List[Tuple[int, int, int]], total_bars: int, ticks_per_bar: int = 1920) -> float:
    active_bars = {
        (t // ticks_per_bar) + 1
        for t, _, _ in lead_evs
        if 0 <= t < total_bars * ticks_per_bar
    }
    return (total_bars - len(active_bars)) / float(max(1, total_bars))


def _bass_octave_leaps_per_bar(bass_evs: List[Tuple[int, int, int]], total_bars: int) -> float:
    if len(bass_evs) < 2:
        return 0.0
    leaps = sum(
        1
        for (_, p1, _), (_, p2, _) in zip(bass_evs, bass_evs[1:])
        if abs(p2 - p1) >= 12
    )
    return leaps / float(max(1, total_bars))


def _make_static_gfunk_boilerplate_plan(*, duplicate_leads: bool = False) -> ScorePlanV1:
    """Deliberately static boilerplate G-Funk ScorePlanV1 simulating a repetitive local LLM.

    Uses a realistic 44-bar studio arrangement (Intro, V1, C1, V2, Bridge, Solo, Final Chorus, Outro)
    and deliberately omits ``tension_curve`` to verify ``ensure_plan_hygiene`` synthesizes it cleanly.
    """
    tracks: List[Dict[str, Any]] = [
        {"role": "drums", "instrument": "drums", "density": 0.78},
        {"role": "bass", "instrument": "synth_bass", "octave": 2, "density": 0.75},
        {"role": "keys", "instrument": "rhodes", "octave": 3, "density": 0.68},
        {"role": "lead", "instrument": "whine_lead", "octave": 5, "density": 0.70},
    ]
    if duplicate_leads:
        tracks.append({"role": "lead", "instrument": "guitar", "octave": 4, "density": 0.65})
    return ScorePlanV1.model_validate(
        {
            "schema_version": "score_plan_v1",
            "prompt": "G-Funk instrumental groove",
            "bpm": 92.0,
            "key": "G",
            "mode": "minor",
            "time_signature": [4, 4],
            "genre": "g_funk",
            "duration_bars": 44,
            "sections": [
                {"name": "Intro", "type": "intro", "bars": 4, "energy": 0.38, "tension": 0.28},
                {"name": "Verse 1", "type": "verse", "bars": 8, "energy": 0.62, "tension": 0.50},
                {"name": "Chorus 1", "type": "chorus", "bars": 8, "energy": 0.88, "tension": 0.84},
                {"name": "Bridge", "type": "bridge", "bars": 4, "energy": 0.56, "tension": 0.68},
                {"name": "Solo", "type": "verse", "bars": 8, "energy": 0.86, "tension": 0.86},
                {"name": "Final Chorus", "type": "chorus", "bars": 8, "energy": 0.96, "tension": 0.94},
                {"name": "Outro", "type": "outro", "bars": 4, "energy": 0.34, "tension": 0.24},
            ],
            "tracks": tracks,
        }
    )


class _StaticFakeRuntime:
    """Fake neural runtime returning the exact same boilerplate plan on every call."""

    def __init__(
        self,
        cfg: NeuralBackendConfig,
        plan_factory: Any,
        captured: List[NeuralGenerationRequest],
    ) -> None:
        self.config = cfg
        self._plan_factory = plan_factory
        self._captured = captured

    def probe(self) -> NeuralBackendStatus:
        return NeuralBackendStatus(
            backend_name=self.config.backend_name,
            enabled=True,
            available=True,
            details={"can_generate_plan": True},
        )

    def generate_plan(
        self,
        request: Union[NeuralGenerationRequest, Dict[str, Any]],
    ) -> NeuralGenerationResponse:
        req = (
            request
            if isinstance(request, NeuralGenerationRequest)
            else NeuralGenerationRequest.model_validate(request)
        )
        self._captured.append(req)
        return NeuralGenerationResponse(
            request_id=req.request_id,
            backend_name=self.config.backend_name,
            model_id=self.config.model_id,
            success=True,
            score_plan=self._plan_factory(),
            latency_ms=12.5,
            usage={"prompt_tokens": 120, "completion_tokens": 220},
        )

    def generate_instrument_patch(
        self,
        request: Union[NeuralGenerationRequest, Dict[str, Any]],
    ) -> NeuralGenerationResponse:
        req = (
            request
            if isinstance(request, NeuralGenerationRequest)
            else NeuralGenerationRequest.model_validate(request)
        )
        return NeuralGenerationResponse(
            request_id=req.request_id,
            backend_name=self.config.backend_name,
            model_id=self.config.model_id,
            success=False,
            skip_reason="unsupported",
        )

    def render_midi_to_audio(
        self,
        midi_path: str,
        output_path: str,
        *,
        parsed: Any = None,
        sample_rate: int = 44100,
    ) -> NeuralRenderResult:
        _ = (midi_path, output_path, parsed, sample_rate)
        return NeuralRenderResult(
            success=False,
            attempted=False,
            backend_name=self.config.backend_name,
            skip_reason="unsupported",
        )


def _make_fake_planner(
    plan_factory: Any,
    *,
    fast_loop: bool = True,
) -> Tuple[ApolloNeuralPlanner, List[NeuralGenerationRequest]]:
    captured: List[NeuralGenerationRequest] = []

    def _factory(cfg: NeuralBackendConfig) -> NeuralRuntimeProtocol:
        return _StaticFakeRuntime(cfg, plan_factory, captured)

    cfg = NeuralPlannerConfig(
        mode="remote_http",
        endpoint_url="http://127.0.0.1:18091/v1/chat/completions",
        rsi_fast_loop_enabled=fast_loop,
    )
    return ApolloNeuralPlanner(config=cfg, runtime_factory=_factory), captured


# =============================================================================
# 1. ADAPTER ARCHETYPE SELECTION & TIER-0/1/2 THREADING
# =============================================================================


def test_genre_pack_adapter_archetype_selection_and_tier_threading():
    gfunk_archs = list_runtime_archetypes("g_funk", include_user_dir=False)
    wc_archs = list_runtime_archetypes("west_coast", include_user_dir=False)
    assert len(gfunk_archs) == 4
    assert [a.id for a in gfunk_archs] == [a.id for a in wc_archs]

    expected_ids = {
        "chronic_moog_whine",
        "pfunk_talkbox_bounce",
        "smooth_whistle_cruiser",
        "dogg_pound_pocket",
    }
    assert {a.id for a in gfunk_archs} == expected_ids

    # Keyword selection honors prompt mentions
    pfunk = select_runtime_archetype("g_funk", prompt="west coast talkbox bounce", include_user_dir=False)
    assert pfunk is not None and pfunk.id == "pfunk_talkbox_bounce"
    whistle = select_runtime_archetype("west_coast", prompt="smooth whistle cruiser", include_user_dir=False)
    assert whistle is not None and whistle.id == "smooth_whistle_cruiser"

    # Tier-0/1/2 compilers accept archetype cleanly without mutating base spec cache
    base_spec = get_runtime_spec("g_funk", include_user_dir=False)
    pfunk_spec = get_runtime_spec("g_funk", archetype=pfunk, include_user_dir=False)
    whistle_spec = get_runtime_spec("g_funk", archetype="smooth_whistle_cruiser", include_user_dir=False)
    assert base_spec is not None and base_spec.get("archetype") is None
    assert pfunk_spec is not None and (pfunk_spec.get("archetype") or {}).get("id") == "pfunk_talkbox_bounce"
    assert whistle_spec is not None and (whistle_spec.get("archetype") or {}).get("id") == "smooth_whistle_cruiser"
    assert (whistle_spec.get("rhythm") or {}).get("drum_accents", {}).get("rimshot") is True
    assert (pfunk_spec.get("rhythm") or {}).get("drum_accents", {}).get("cowbell_808") is False

    t0_pfunk = compile_local_brief("g_funk", archetype=pfunk, include_user_dir=False)
    t1_whistle = compile_frontier_brief("g_funk", archetype=whistle, include_user_dir=False)
    assert t0_pfunk is not None and "pfunk_talkbox_bounce" in t0_pfunk
    assert t1_whistle is not None and "smooth_whistle_cruiser" in t1_whistle


# =============================================================================
# 2. GROOVE CLOCK & ARTICULATION TRANSLATOR ROUND-2 GUARANTEES
# =============================================================================


def test_gfunk_groove_clock_swing16_and_articulation_bass_lead_expression():
    # 1. MasterGrooveClock g_funk synced to swing_16 with full limb_pocket_ms
    base_spec = GENRE_GROOVE_SPECS["g_funk"]
    assert base_spec.subdivision_grid == "swing_16"
    for limb in ("rimshot", "ghost_snare", "cowbell", "open_hat"):
        assert limb in base_spec.limb_pocket_ms, f"Missing {limb} in g_funk limb_pocket_ms"

    resolved_spec = get_genre_groove_spec("g_funk")
    assert resolved_spec.subdivision_grid == "swing_16"
    for limb in ("rimshot", "ghost_snare", "cowbell", "open_hat"):
        assert limb in resolved_spec.limb_pocket_ms

    # 2. Bass: ZERO CC11 swells and ZERO nonzero CC1 vibrato!
    bass_notes = [
        PhraseNote(43, 0, 480, 100, 1, 1, 0.0, True, True, False, True, 0),
        PhraseNote(50, 720, 360, 92, 1, 1, 1.5, False, False, False, False, 0),
        PhraseNote(53, 1200, 480, 94, 1, 1, 2.5, False, False, True, False, 0),
    ]
    _, bass_ccs = translate_and_express(
        bass_notes,
        role="bass",
        instrument="moog_bass",
        gm_program=38,
        genre="g_funk",
        bpm=92.0,
        channel=1,
    )
    bass_cc11 = [ev for ev in bass_ccs if ev.kind == "cc" and ev.control == 11]
    bass_cc1 = [ev for ev in bass_ccs if ev.kind == "cc" and ev.control == 1]
    assert len(bass_cc11) == 1 and bass_cc11[0].tick == 0 and bass_cc11[0].value == 110
    assert all(ev.value == 0 for ev in bass_cc1)

    # 3. G-Funk Lead: CC11=104 reset on EVERY onset, RPN 0,0=2st, smooth 8-10pt 4096/st pitchwheel glide!
    lead_notes = [
        PhraseNote(79, 0, 720, 96, 2, 1, 0.0, True, True, False, False, -2),
        PhraseNote(82, 960, 240, 92, 2, 1, 2.0, False, False, True, False, -2),
    ]
    _, lead_ccs = translate_and_express(
        lead_notes,
        role="lead",
        instrument="whine_lead",
        gm_program=80,
        genre="g_funk",
        bpm=92.0,
        channel=2,
    )
    # RPN 0,0 = 2st emitted at tick 0
    rpn_ccs = {(ev.control, ev.value) for ev in lead_ccs if ev.kind == "cc" and ev.tick == 0}
    assert (101, 0) in rpn_ccs and (100, 0) in rpn_ccs and (6, 2) in rpn_ccs
    # CC11=104 reset on BOTH onsets (tick 0 and tick 960)
    cc11_onsets = {(ev.tick, ev.value) for ev in lead_ccs if ev.kind == "cc" and ev.control == 11}
    assert (0, 104) in cc11_onsets and (960, 104) in cc11_onsets
    # Smooth multi-point pitchwheel glide with true GM -8192 for -2 semitones!
    pws = [ev for ev in lead_ccs if ev.kind == "pitchwheel"]
    assert len(pws) >= 16, f"Expected smooth 9-point glides per note, got {len(pws)} pitchwheel events"
    assert any(ev.value <= -8000 for ev in pws), f"Expected true GM 4096/st (-8192), got {[e.value for e in pws[:10]]}"

    # 4. G-Funk Keys / Clavinet: ZERO chord strum smear (all simultaneous chord notes share exact start_tick!)
    chord_notes = [
        PhraseNote(55, 480, 240, 84, 3, 1, 1.0, False, False, False, True, 0),
        PhraseNote(58, 480, 240, 82, 3, 1, 1.0, False, False, False, False, 0),
        PhraseNote(62, 480, 240, 80, 3, 1, 1.0, False, False, True, False, 0),
    ]
    trans_keys, _ = translate_and_express(
        chord_notes,
        role="keys",
        instrument="clavinet",
        gm_program=7,
        genre="g_funk",
        bpm=92.0,
        channel=3,
    )
    assert len({n.start_tick for n in trans_keys}) == 1, f"Clavinet strum smeared chord ticks: {[n.start_tick for n in trans_keys]}"


# =============================================================================
# 3. 4 CONSECUTIVE NO-PROMPT G-FUNK GENERATIONS: ROTATION + VERIFIER SOLID WIN
# =============================================================================


def test_four_consecutive_no_prompt_gfunk_generations_rotate_all_four_archetypes():
    # Even when the LLM outputs duplicate lead tracks AND no tension_curve, the canonical
    # 6-step pipeline deduplicates leads, applies archetype activations, synthesizes dynamic
    # tension_curve, and passes RSI Fast-Loop verification with G_hard=True, R_det >= 0.85, faults=[]!
    planner, captured_reqs = _make_fake_planner(
        lambda: _make_static_gfunk_boilerplate_plan(duplicate_leads=True),
        fast_loop=True,
    )

    archetype_ids: List[str] = []
    keys: List[str] = []
    seeds: List[int] = []
    gm_program_sets: List[Tuple[int, ...]] = []
    drum_sigs: List[Tuple[Tuple[int, int, int], ...]] = []
    bass_sigs: List[Tuple[Tuple[int, int], ...]] = []
    lead_contours: List[Tuple[Tuple[int, ...], ...]] = []
    cowbell_hits_by_arch: Dict[str, int] = {}
    rimshot_hits_by_arch: Dict[str, int] = {}

    for idx in range(4):
        outcome = planner.plan_score(
            request_id=f"gfunk-noprompt-{idx}",
            prompt="",
            genre="G-Funk",
            seed=None,
            fast_loop=True,
        )
        assert outcome.score_plan is not None
        plan = outcome.score_plan
        ScorePlanV1.model_validate(plan)

        arch_id = str(outcome.diagnostics.get("archetype_id") or "")
        arch_name = str(outcome.diagnostics.get("archetype_name") or "")
        assert arch_id, f"Missing archetype_id on generation {idx}"
        assert arch_name, f"Missing archetype_name on generation {idx}"
        assert f"archetype:{arch_id}" in (plan.get("influences") or [])

        # Canonical P3 Hygiene: dynamic tension_curve aligned to duration_bars with std >= 0.08!
        tc = list(plan.get("tension_curve") or [])
        assert len(tc) == int(plan["duration_bars"]) == 44
        mean_tc = sum(tc) / float(len(tc))
        std_tc = math.sqrt(sum((x - mean_tc) ** 2 for x in tc) / float(len(tc)))
        assert std_tc >= 0.08, f"{arch_id} flat tension_curve std={std_tc:.4f}"

        # Single-lead deduplication: <= 1 lead track (no competing 2nd lead!)
        lead_plan_tracks = [t for t in plan["tracks"] if t["role"] == "lead"]
        assert len(lead_plan_tracks) <= 1, f"{arch_id} leaked duplicate lead tracks: {lead_plan_tracks}"

        # Verifier Solid-Win Gate: ALL 4 G-Funk archetypes pass G_hard=True, R_det >= 0.85, faults=[]!
        vdiag = outcome.diagnostics.get("verifier_diagnostic")
        assert isinstance(vdiag, dict), f"{arch_id} missing verifier_diagnostic"
        assert vdiag.get("hard_gate_passed") is True, f"{arch_id} failed hard gates: {vdiag.get('faults')}"
        reward_val = float(vdiag.get("composite_reward", vdiag.get("total_reward", 0.0)))
        assert reward_val >= 0.85, (
            f"{arch_id} reward too low ({reward_val}): faults={vdiag.get('faults')}"
        )
        assert vdiag.get("faults") == [], f"{arch_id} unexpected verifier faults: {vdiag.get('faults')}"

        archetype_ids.append(arch_id)
        keys.append(str(plan["key"]))
        seeds.append(int(plan["seed"]))

        # Render full MIDI via ScorePlanBinder and verify musical diversity & breathing space!
        parsed = score_plan_to_parsed_prompt(plan)
        arr = build_arrangement_from_plan(plan, parsed)
        mid = generate_score_plan_midi(arr, parsed)

        cont = audit_midi_continuity(mid, expected_bars=44, time_signature=(4, 4))
        assert cont.passed is True, f"{arch_id} continuity failed: empty={cont.empty_bars}, gap={cont.max_silent_gap_beats}"

        progs = tuple(sorted(_extract_track_programs(mid).values()))
        gm_program_sets.append(progs)

        drum_tr = next(t for t in mid.tracks if t.name.lower().startswith("drums:"))
        drum_evs = _extract_track_notes(drum_tr)
        # Verse 1 + Chorus 1 drum signature (bars 5..20)
        vc_drums = _notes_in_bar_range(drum_evs, 5, 20)
        drum_sig = tuple(sorted({((t // 1920) % 4, (t % 1920) // 120, p) for t, p, _ in vc_drums}))
        drum_sigs.append(drum_sig)
        cowbell_hits_by_arch[arch_id] = sum(1 for _, p, _ in vc_drums if p == 56)
        rimshot_hits_by_arch[arch_id] = sum(1 for _, p, _ in vc_drums if p == 37)

        # Bass pocket check: <= 0.60 octave leaps/bar & ZERO CC11 swells on bass!
        bass_tr = next(t for t in mid.tracks if t.name.lower().startswith("bass:"))
        bass_evs = _extract_track_notes(bass_tr)
        bass_ccs = _extract_track_ccs(bass_tr)
        bass_cc11 = [c for c in bass_ccs if c[1] == 11]
        assert len(bass_cc11) <= 1, f"{arch_id} emitted {len(bass_cc11)} CC11 swells on bass!"
        leaps_per_bar = _bass_octave_leaps_per_bar(bass_evs, total_bars=44)
        assert leaps_per_bar <= 0.60, f"{arch_id} excessive bass octave leaps/bar: {leaps_per_bar:.2f}"
        vc_bass = _notes_in_bar_range(bass_evs, 5, 12)
        bass_sig = tuple(((t - 4 * 1920) // 120, p % 12) for t, p, _ in vc_bass)
        bass_sigs.append(bass_sig)

        # Lead breathing, register, velocity & zero-tritone checks across ALL 4 G-Funk archetypes!
        lead_tracks = [t for t in mid.tracks if t.name.lower().startswith("lead:")]
        assert len(lead_tracks) == 1, f"{arch_id} expected 1 lead track, got {len(lead_tracks)}"
        lead_evs = _extract_track_notes(lead_tracks[0])
        rest_ratio = _lead_full_bar_rest_ratio(lead_evs, total_bars=44)
        assert rest_ratio >= 0.35, f"{arch_id} lead rest ratio too low: {rest_ratio:.2%}"

        # Round-3 Lead Register / Tritone / Velocity Guards:
        # Solo spans bars 25..32 -> non-solo max <= 84 (C6), overall max <= 86 (D6),
        # 0 consecutive tritone leaps (abs(dp) == 6), max velocity <= 84!
        solo_lo, solo_hi = 24 * 1920, 32 * 1920
        assert max(p for _, p, _ in lead_evs) <= 86, (
            f"{arch_id} lead exceeded MIDI 86 (max={max(p for _, p, _ in lead_evs)})"
        )
        non_solo_pitches = [p for t, p, _ in lead_evs if not (solo_lo <= t < solo_hi)]
        assert non_solo_pitches and max(non_solo_pitches) <= 84, (
            f"{arch_id} non-solo lead exceeded MIDI 84 (max={max(non_solo_pitches)})"
        )
        tritone_leaps = [
            (p1, p2)
            for (_, p1, _), (_, p2, _) in zip(lead_evs, lead_evs[1:])
            if abs(p2 - p1) == 6
        ]
        assert len(tritone_leaps) == 0, f"{arch_id} emitted consecutive tritone leaps: {tritone_leaps}"
        assert max(v for _, _, v in lead_evs) <= 84, (
            f"{arch_id} lead velocity too harsh (max={max(v for _, _, v in lead_evs)})"
        )

        # Round-3 Pad: brass_stabs multi-note synchronized chord verification!
        pad_tracks = [t for t in mid.tracks if t.name.lower().startswith("pad:") and "brass" in t.name.lower()]
        if arch_id == "dogg_pound_pocket":
            assert len(pad_tracks) == 1, f"dogg_pound_pocket missing Pad: brass_stabs track: {[t.name for t in mid.tracks]}"
            pad_evs = _extract_track_notes(pad_tracks[0])
            assert pad_evs, "Pad: brass_stabs emitted zero notes"
            by_tick: Dict[int, List[int]] = {}
            for t, p, _ in pad_evs:
                by_tick.setdefault(t, []).append(p)
            assert all(len(ps) >= 2 for ps in by_tick.values()), (
                f"Pad: brass_stabs collapsed to monophonic notes: {list(by_tick.values())[:8]}"
            )
            assert max(p for _, p, _ in pad_evs) <= 72 and min(p for _, p, _ in pad_evs) >= 55

        chorus_contour = tuple(
            tuple(p for _, p, _ in _notes_in_bar_range(lead_evs, b, b))
            for b in range(13, 21)
        )
        lead_contours.append(chorus_contour)

    # 1. All 4 consecutive no-prompt runs rotated through all 4 distinct G-Funk archetypes!
    assert len(set(archetype_ids)) == 4, f"Expected 4 distinct archetypes, got {archetype_ids}"
    assert set(archetype_ids) == {
        "chronic_moog_whine",
        "pfunk_talkbox_bounce",
        "smooth_whistle_cruiser",
        "dogg_pound_pocket",
    }

    # 2. All 4 generations used fresh variation seeds, distinct keys, and distinct GM palettes!
    assert len(set(seeds)) == 4, f"Variation seeds collided: {seeds}"
    assert len(set(keys)) == 4, f"Expected 4 distinct archetype keys, got {keys}"
    assert len(set(gm_program_sets)) == 4, f"Expected 4 distinct GM program palettes, got {gm_program_sets}"
    assert len(captured_reqs) == 4 and len({r.seed for r in captured_reqs}) == 4

    # 3. Verify genuine GM 808 cowbell (MIDI 56) and crisp rimshot (MIDI 37) presence!
    assert cowbell_hits_by_arch["chronic_moog_whine"] > 0
    assert cowbell_hits_by_arch["smooth_whistle_cruiser"] > 0
    assert cowbell_hits_by_arch["dogg_pound_pocket"] > 0
    assert cowbell_hits_by_arch["pfunk_talkbox_bounce"] == 0
    assert rimshot_hits_by_arch["smooth_whistle_cruiser"] > 0
    assert rimshot_hits_by_arch["dogg_pound_pocket"] > 0

    # 4. Verify distinct drum patterns, bass rhythms, and melodic contours across all 4!
    assert len(set(drum_sigs)) == 4, "Drum patterns did not diverge across all 4 G-Funk archetypes"
    assert len(set(bass_sigs)) == 4, "Bass rhythms/pitches did not diverge across all 4 G-Funk archetypes"
    assert len(set(lead_contours)) == 4, "Melodic contours did not diverge across all 4 G-Funk archetypes"

    # 5. Fifth consecutive call starts a new cycle and NEVER repeats the 4th archetype back-to-back!
    fifth = planner.plan_score(
        request_id="gfunk-noprompt-4",
        prompt="",
        genre="G-Funk",
        seed=None,
        fast_loop=True,
    )
    assert fifth.score_plan is not None
    assert fifth.diagnostics.get("archetype_id") != archetype_ids[-1]


# =============================================================================
# 4. SPOTLIGHT BREAKDOWN-TO-CLIMAX SOLO ACROSS ALL GENRES
# =============================================================================


@pytest.mark.parametrize(
    ("genre", "bpm", "key", "mode", "tracks"),
    [
        (
            "g_funk",
            92.0,
            "G",
            "dorian",
            [
                {"role": "drums", "instrument": "g_funk_kit", "pattern_hint": "boom_clap_pocket", "density": 0.78},
                {"role": "bass", "instrument": "moog_bass", "pattern_hint": "bouncy_moog_funk_bass", "octave": 2, "density": 0.78},
                {"role": "keys", "instrument": "rhodes", "pattern_hint": "rhodes_extended_pads", "octave": 3, "density": 0.70},
                {"role": "keys", "instrument": "clavinet", "pattern_hint": "pfunk_skank", "octave": 4, "density": 0.65},
                {"role": "lead", "instrument": "whine_lead", "pattern_hint": "portamento_whine_lead", "octave": 5, "density": 0.75},
            ],
        ),
        (
            "classic_rock",
            112.0,
            "A",
            "mixolydian",
            [
                {"role": "drums", "instrument": "drums", "density": 0.80},
                {"role": "bass", "instrument": "bass", "octave": 2, "density": 0.80},
                {"role": "keys", "instrument": "electric_guitar", "octave": 3, "density": 0.78},
                {"role": "lead", "instrument": "overdrive_guitar", "octave": 4, "density": 0.78},
            ],
        ),
        (
            "funk",
            114.0,
            "E",
            "dorian",
            [
                {"role": "drums", "instrument": "drums", "density": 0.82},
                {"role": "bass", "instrument": "slap_bass", "octave": 2, "density": 0.80},
                {"role": "keys", "instrument": "clavinet", "octave": 4, "density": 0.78},
                {"role": "lead", "instrument": "tenor_sax", "octave": 4, "density": 0.75},
            ],
        ),
        (
            "ethio_jazz",
            102.0,
            "A",
            "minor",
            [
                {"role": "drums", "instrument": "drums", "density": 0.72},
                {"role": "bass", "instrument": "upright_bass", "octave": 2, "density": 0.70},
                {"role": "keys", "instrument": "organ", "octave": 3, "density": 0.68},
                {"role": "lead", "instrument": "tenor_sax", "octave": 4, "density": 0.75},
            ],
        ),
        (
            "pop",
            118.0,
            "C",
            "major",
            [
                {"role": "drums", "instrument": "drums", "density": 0.78},
                {"role": "bass", "instrument": "bass", "octave": 2, "density": 0.75},
                {"role": "keys", "instrument": "piano", "octave": 3, "density": 0.72},
                {"role": "lead", "instrument": "synth_lead", "octave": 4, "density": 0.75},
            ],
        ),
    ],
)
def test_spotlight_breakdown_to_climax_solo_across_all_genres(
    genre: str,
    bpm: float,
    key: str,
    mode: str,
    tracks: List[Dict[str, Any]],
):
    # Bars layout:
    # 1..4 Intro | 5..12 Verse 1 | 13..20 Chorus 1 | 21..24 Bridge | 25..32 Solo (8 bars) | 33..40 Final Chorus | 41..44 Outro
    plan: Dict[str, Any] = {
        "schema_version": "score_plan_v1",
        "prompt": f"Studio {genre} arrangement with dramatic spotlight Solo into Final Chorus",
        "bpm": bpm,
        "key": key,
        "mode": mode,
        "time_signature": [4, 4],
        "genre": genre,
        "seed": 20260808,
        "duration_bars": 44,
        "sections": [
            {"name": "Intro", "type": "intro", "bars": 4, "energy": 0.38, "tension": 0.30},
            {"name": "Verse 1", "type": "verse", "bars": 8, "energy": 0.64, "tension": 0.52},
            {"name": "Chorus 1", "type": "chorus", "bars": 8, "energy": 0.88, "tension": 0.84},
            {"name": "Bridge", "type": "bridge", "bars": 4, "energy": 0.58, "tension": 0.72},
            {"name": "Solo", "type": "verse", "bars": 8, "energy": 0.88, "tension": 0.88},
            {"name": "Final Chorus", "type": "chorus", "bars": 8, "energy": 0.96, "tension": 0.94},
            {"name": "Outro", "type": "outro", "bars": 4, "energy": 0.34, "tension": 0.25},
        ],
        "tension_curve": [0.30, 0.52, 0.84, 0.72, 0.88, 0.94, 0.25],
        "tracks": tracks,
    }

    parsed = score_plan_to_parsed_prompt(plan)
    arr = build_arrangement_from_plan(plan, parsed)
    mid = generate_score_plan_midi(arr, parsed)

    # Zero dead air across the entire 44-bar arrangement (including spotlight Solo!)
    cont = audit_midi_continuity(mid, expected_bars=44, time_signature=(4, 4))
    assert cont.passed is True, f"{genre} continuity failed: empty={cont.empty_bars}, gap={cont.max_silent_gap_beats}"

    # Solo spans bars 25..32 -> First Half = bars 25..28, Second Half = bars 29..32
    drum_tr = next(t for t in mid.tracks if t.name.lower().startswith("drums:"))
    bass_tr = next(t for t in mid.tracks if t.name.lower().startswith("bass:"))
    keys_tracks = [t for t in mid.tracks if t.name.lower().startswith("keys:")]
    lead_tr = next(t for t in mid.tracks if t.name.lower().startswith("lead:"))

    drum_evs = _extract_track_notes(drum_tr)
    bass_evs = _extract_track_notes(bass_tr)
    keys_evs = [ev for kt in keys_tracks for ev in _extract_track_notes(kt)]
    lead_evs = _extract_track_notes(lead_tr)

    d_first = _notes_in_bar_range(drum_evs, 25, 28)
    d_second = _notes_in_bar_range(drum_evs, 29, 32)
    b_first = _notes_in_bar_range(bass_evs, 25, 28)
    b_second = _notes_in_bar_range(bass_evs, 29, 32)
    k_first = _notes_in_bar_range(keys_evs, 25, 28)
    k_second = _notes_in_bar_range(keys_evs, 29, 32)
    l_first = _notes_in_bar_range(lead_evs, 25, 28)
    l_second = _notes_in_bar_range(lead_evs, 29, 32)

    # 1. Bass muted in first half, roars back in second half!
    assert len(b_first) == 0, f"{genre}: Bass was not muted in Solo first half ({len(b_first)} notes)"
    assert len(b_second) >= 8, f"{genre}: Bass did not return strongly in Solo second half ({len(b_second)} notes)"

    # 2. Keys/Harmony dramatically stripped in first half (at most soft bar-1 downbeat whisper),
    #    and completely silent on bars 26..28 before slamming back in for bars 29..32!
    k_first_tail = _notes_in_bar_range(keys_evs, 26, 28)
    assert len(k_first_tail) == 0, f"{genre}: Keys still playing on Solo bars 2-4 ({len(k_first_tail)} notes)"
    assert len(k_first) <= 2, f"{genre}: Keys first half exceeded bar-1 whisper ({len(k_first)} notes)"
    assert len(k_second) >= 8, f"{genre}: Keys did not return in Solo second half ({len(k_second)} notes)"

    # 3. Drums simplified in first half (NO snare 38, NO clap 39, NO crash 49; tight kick 36 + rimshot 37 / hat 42),
    #    then full snare + crash + climactic density slam back in during second half!
    d_first_pitches = {p for _, p, _ in d_first}
    d_second_pitches = {p for _, p, _ in d_second}
    assert 36 in d_first_pitches, f"{genre}: Solo first half missing minimal Kick (36)"
    assert 38 not in d_first_pitches, f"{genre}: Solo first half leaked busy Snare (38)"
    assert 39 not in d_first_pitches, f"{genre}: Solo first half leaked Clap (39)"
    assert 49 not in d_first_pitches, f"{genre}: Solo first half leaked Crash (49)"
    assert 38 in d_second_pitches, f"{genre}: Solo second half did not bring back Snare (38)"
    assert 49 in d_second_pitches, f"{genre}: Solo second half missing re-entry Crash (49)"
    assert len(d_second) > len(d_first), f"{genre}: Solo second half drum density ({len(d_second)}) <= first half ({len(d_first)})"

    # 4. Spotlight Lead stays prominent across ALL 8 Solo bars and climbs in velocity/pitch in second half!
    l_first_bars = {(t // 1920) + 1 for t, _, _ in l_first}
    l_second_bars = {(t // 1920) + 1 for t, _, _ in l_second}
    assert l_first_bars == {25, 26, 27, 28}, f"{genre}: Spotlight Lead dropped out in first half: {l_first_bars}"
    assert l_second_bars == {29, 30, 31, 32}, f"{genre}: Spotlight Lead dropped out in second half: {l_second_bars}"
    mean_v1 = sum(v for _, _, v in l_first) / float(len(l_first))
    mean_v2 = sum(v for _, _, v in l_second) / float(len(l_second))
    if genre == "g_funk":
        assert mean_v1 >= 68.0, f"{genre}: Spotlight Lead velocity too quiet in first half ({mean_v1:.1f})"
        assert max(v for _, _, v in (l_first + l_second)) <= 84
        assert max(p for _, p, _ in (l_first + l_second)) <= 86
    else:
        assert mean_v1 >= 80.0, f"{genre}: Spotlight Lead velocity too quiet in first half ({mean_v1:.1f})"
    assert mean_v2 >= mean_v1, f"{genre}: Spotlight Lead did not build into climax ({mean_v1:.1f} -> {mean_v2:.1f})"


# =============================================================================
# 5. EXPLICIT USER PROMPT & UI OVERRIDES ALWAYS WIN OVER ARCHETYPE DEFAULTS
# =============================================================================


def test_explicit_prompt_and_ui_overrides_win_over_archetype_defaults():
    planner, _ = _make_fake_planner(_make_static_gfunk_boilerplate_plan, fast_loop=True)

    # Explicit prompt override: BPM=95, Key=D minor, Instrument=clavinet
    outcome = planner.plan_score(
        request_id="gfunk-explicit-prompt",
        prompt="g-funk at 95 bpm in D minor with clavinet",
        genre="G-Funk",
        seed=None,
        fast_loop=True,
    )
    assert outcome.score_plan is not None
    plan = outcome.score_plan
    ScorePlanV1.model_validate(plan)

    assert plan["bpm"] == 95.0
    assert plan["key"] == "D"
    assert plan["mode"] == "minor"
    keys_tracks = [t for t in plan["tracks"] if t["role"] == "keys"]
    assert any("clavinet" in str(t["instrument"]).lower() for t in keys_tracks), (
        f"Explicit clavinet prompt override lost: {plan['tracks']}"
    )

    # Render to MIDI and confirm Clavinet GM program 7 is emitted!
    parsed = score_plan_to_parsed_prompt(plan)
    arr = build_arrangement_from_plan(plan, parsed)
    mid = generate_score_plan_midi(arr, parsed)
    progs = _extract_track_programs(mid)
    assert 7 in progs.values(), f"Expected Clavinet GM program 7 in {progs}"

    # Direct apply_archetype_to_plan + ensure_plan_hygiene test: explicit UI args beat both!
    whistle_arch = select_runtime_archetype("g_funk", prompt="smooth whistle cruiser", include_user_dir=False)
    assert whistle_arch is not None
    base_plan = _make_static_gfunk_boilerplate_plan().to_schema_dict()
    overridden = ensure_plan_hygiene(
        apply_archetype_to_plan(
            base_plan,
            whistle_arch,
            prompt="g-funk at 95 bpm in D minor with clavinet",
            explicit_bpm=91,
            explicit_key="E",
            explicit_mode="minor",
            explicit_seed=12345,
        )
    )
    assert overridden["bpm"] == 91.0
    assert overridden["key"] == "E"
    assert overridden["mode"] == "minor"
    assert overridden["seed"] == 12345
    assert len(overridden.get("tension_curve") or []) == 44
    assert any(
        t["role"] == "keys" and "clavinet" in str(t["instrument"]).lower()
        for t in overridden["tracks"]
    )
