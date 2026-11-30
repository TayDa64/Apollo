"""Tests for Slice 5B Pillar A: Requested Song Duration -> Exact BPM/Meter Bar Math
(Finding #2) and Role-Slot Genre Mixing runtime integration."""

from __future__ import annotations

from typing import Any, Dict, Union

import pytest

from apollo_colab_kit import GenreMixRecipeV1, GenreMixSlotsV1
from multimodal_gen.arranger import Arranger
from multimodal_gen.genre_pack_adapter import (
    compile_frontier_brief,
    compile_local_brief,
    get_runtime_spec,
    resolve_genre_or_mix,
)
from multimodal_gen.midi_generator import MidiGenerator
from multimodal_gen.prompt_parser import (
    ParsedPrompt,
    compute_bars_for_duration,
    extract_duration_seconds,
    extract_explicit_bars,
    parse_prompt,
)
from multimodal_gen.server.neural_planner import (
    ApolloNeuralPlanner,
    NeuralPlannerConfig,
    apply_request_overrides_to_plan,
)
from multimodal_gen.server.worker import (
    GenerationRequest,
    build_run_generation_kwargs,
    resolve_effective_duration_bars,
)
from multimodal_gen.synthesizers.neural_runtime import (
    NeuralBackendConfig,
    NeuralBackendStatus,
    NeuralGenerationRequest,
    NeuralGenerationResponse,
    NeuralRenderResult,
    ScorePlanV1,
)


# =============================================================================
# 1. DURATION EXPRESSION PARSING & EXACT BPM/METER BAR MATH (FINDING #2)
# =============================================================================


@pytest.mark.parametrize(
    ("prompt", "expected_seconds"),
    [
        ("2 min chill lofi beat at 85 BPM", 120.0),
        ("3 minutes dark trap at 120 BPM", 180.0),
        ("2.5 min neo soul groove", 150.0),
        ("3-minute ethio jazz in 6/8 at 104 BPM", 180.0),
        ("2:30 g-funk track at 92 BPM", 150.0),
        ("1:45 boom bap beat", 105.0),
        ("ambient synthwave track 90s", 90.0),
        ("house anthem 180 seconds at 124 BPM", 180.0),
        ("4m rnb slow jam", 240.0),
        ("2m30s jazz quartet", 150.0),
    ],
)
def test_extract_duration_seconds_natural_formats(prompt: str, expected_seconds: float):
    assert extract_duration_seconds(prompt) == pytest.approx(expected_seconds)


def test_decade_cues_are_not_misread_as_seconds():
    assert extract_duration_seconds("90s boom bap hip hop with dusty drums") is None
    assert extract_duration_seconds("90s rock anthem in E minor") is None
    assert extract_duration_seconds("80s synthwave groove at 110 BPM") is None
    parsed = parse_prompt("90s boom bap hip hop with dusty drums")
    assert parsed.has_explicit_duration is False
    assert parsed.target_bars is None


def test_extract_explicit_bars_and_parsed_prompt_flags():
    assert extract_explicit_bars("dark trap beat 64 bars at 140 BPM") == 64
    assert extract_explicit_bars("32-bar jazz progression") == 32

    parsed_dur = parse_prompt("3 minute house track at 120 BPM")
    assert parsed_dur.has_explicit_duration is True
    assert parsed_dur.duration_source == "prompt_duration"
    assert parsed_dur.target_duration_seconds == pytest.approx(180.0)
    assert parsed_dur.target_bars == 92

    parsed_68 = parse_prompt("3 minute ethio jazz in 6/8 at 104 BPM")
    assert parsed_68.time_signature == (6, 8)
    assert parsed_68.bpm == pytest.approx(104.0)
    assert parsed_68.has_explicit_duration is True
    assert parsed_68.target_bars == 104

    parsed_bars = parse_prompt("boom bap beat 64 bars at 96 BPM")
    assert parsed_bars.has_explicit_duration is True
    assert parsed_bars.duration_source == "prompt_bars"
    assert parsed_bars.target_bars == 64
    assert parsed_bars.target_duration_seconds == pytest.approx(160.0)


@pytest.mark.parametrize(
    ("seconds", "bpm", "meter", "expected_bars"),
    [
        (180.0, 120.0, (4, 4), 92),   # 90 raw -> 22.5 phrases -> half-up 23 * 4 = 92
        (180.0, 104.0, (6, 8), 104),  # 3.0 beats/bar -> 104.0 exact
        (120.0, 120.0, (4, 4), 60),
        (150.0, 120.0, (4, 4), 76),   # 75 raw -> 18.75 -> 19 * 4 = 76
        (240.0, 120.0, (4, 4), 120),
        (180.0, 90.0, (3, 4), 92),    # 3.0 beats/bar -> 90 raw -> 92
        (180.0, 120.0, (12, 8), 60),  # 6.0 beats/bar -> 60 exact
        (5.0, 120.0, (4, 4), 4),      # clamped to min_bars=4
        (900.0, 160.0, (4, 4), 256),  # clamped to max_bars=256
    ],
)
def test_compute_bars_for_duration_exact_meter_math(
    seconds: float,
    bpm: float,
    meter: tuple[int, int],
    expected_bars: int,
):
    assert compute_bars_for_duration(seconds, bpm, meter) == expected_bars


# =============================================================================
# 2. SERVER / WORKER PRECEDENCE (DEFAULT 8-BAR WIDGET NEVER CLOBBERS PROMPT)
# =============================================================================


def test_worker_prompt_duration_not_clobbered_by_default_8_bars():
    req_44 = GenerationRequest(
        prompt="3 minutes dark trap at 120 BPM",
        duration_bars=8,  # untouched UI default
        explicit_duration=False,
    )
    kwargs_44 = build_run_generation_kwargs(req_44, output_dir="output", progress_callback=lambda *_: None)
    assert kwargs_44["duration_bars"] == 92

    req_68 = GenerationRequest(
        prompt="3 minute ethio jazz in 6/8 at 104 BPM",
        duration_bars=8,  # untouched UI default
        explicit_duration=False,
    )
    kwargs_68 = build_run_generation_kwargs(req_68, output_dir="output", progress_callback=lambda *_: None)
    assert kwargs_68["duration_bars"] == 104


def test_worker_explicit_duration_seconds_and_explicit_override_precedence():
    # Explicit request.duration_seconds takes top precedence
    req_sec = GenerationRequest(
        prompt="warm neo soul groove at 120 BPM",
        duration_bars=8,
        duration_seconds=150.0,  # 2:30 -> 76 bars
    )
    kwargs_sec = build_run_generation_kwargs(req_sec, output_dir="output", progress_callback=lambda *_: None)
    assert kwargs_sec["duration_bars"] == 76

    # Explicit options["duration_seconds"] also works cleanly
    req_opt_sec = GenerationRequest(
        prompt="ethio jazz in 6/8 at 104 BPM",
        duration_bars=8,
        options={"duration_seconds": 180.0},
    )
    assert resolve_effective_duration_bars(req_opt_sec) == 104

    # Explicit user bar override wins even if prompt mentions a different duration
    req_override = GenerationRequest(
        prompt="3 minute dark trap at 120 BPM",
        duration_bars=16,
        explicit_duration=True,
    )
    assert resolve_effective_duration_bars(req_override) == 16

    # Auto (duration_bars=0) without prompt duration yields None (no 8-bar clamp)
    req_auto = GenerationRequest(
        prompt="smooth g-funk beat at 92 BPM",
        duration_bars=0,
    )
    assert resolve_effective_duration_bars(req_auto) is None

    # Backward compatibility: no prompt duration + default duration_bars=8
    req_legacy = GenerationRequest(prompt="smooth g-funk beat at 92 BPM")
    assert resolve_effective_duration_bars(req_legacy, for_neural_planner=False) == 8
    assert resolve_effective_duration_bars(req_legacy, for_neural_planner=True) is None


# =============================================================================
# 3. ARRANGER FULL MULTI-MINUTE SCALING UP TO 256 BARS ACROSS METERS
# =============================================================================


@pytest.mark.parametrize(
    ("prompt", "expected_bars", "expected_sec", "tol_sec"),
    [
        ("2 min pop track at 120 BPM", 60, 120.0, 5.0),
        ("3 minutes pop track at 120 BPM", 92, 184.0, 1.0),
        ("4 minutes house track at 120 BPM", 120, 240.0, 1.0),
        ("3 minute ethio jazz in 6/8 at 104 BPM", 104, 180.0, 0.5),
        ("3 minute waltz jazz in 3/4 at 90 BPM", 92, 184.0, 1.0),
        ("3 minute ethiopian groove in 12/8 at 120 BPM", 60, 180.0, 0.5),
    ],
)
def test_arranger_honors_multi_minute_durations_across_meters(
    prompt: str,
    expected_bars: int,
    expected_sec: float,
    tol_sec: float,
):
    parsed = parse_prompt(prompt)
    arrangement = Arranger().create_arrangement(parsed)

    assert arrangement.total_bars == expected_bars
    assert arrangement.duration_seconds() == pytest.approx(expected_sec, abs=tol_sec)
    # Every section aligned on 4-bar phrase boundaries
    assert all(sec.bars % 4 == 0 and sec.bars >= 4 for sec in arrangement.sections)
    # Intro and Outro stay crisp (not stretched absurdly)
    if arrangement.sections[0].section_type.value == "intro":
        assert arrangement.sections[0].bars <= 12
    if arrangement.sections[-1].section_type.value == "outro":
        assert arrangement.sections[-1].bars <= 12


def test_arranger_scales_cleanly_to_256_bars():
    parsed = ParsedPrompt(genre="pop", bpm=140.0, time_signature=(4, 4), target_bars=256)
    arrangement = Arranger().create_arrangement(parsed)
    assert arrangement.total_bars == 256
    assert all(sec.bars % 4 == 0 and sec.bars >= 4 for sec in arrangement.sections)
    sec_types = {s.section_type.value for s in arrangement.sections}
    assert {"intro", "verse", "chorus", "outro"}.issubset(sec_types)


# =============================================================================
# 4. SCOREPLANV1 SCALING & NEURAL PLANNER DURATION PRECEDENCE
# =============================================================================


def _sample_score_plan_dict() -> dict:
    return {
        "schema_version": "score_plan_v1",
        "prompt": "dark trap beat at 120 BPM in C minor",
        "bpm": 120.0,
        "key": "C",
        "mode": "minor",
        "genre": "trap",
        "duration_bars": 24,
        "sections": [
            {"name": "Intro", "type": "intro", "bars": 4, "energy": 0.35, "tension": 0.3},
            {"name": "Verse 1", "type": "verse", "bars": 8, "energy": 0.65, "tension": 0.55},
            {"name": "Chorus 1", "type": "chorus", "bars": 8, "energy": 0.9, "tension": 0.85},
            {"name": "Outro", "type": "outro", "bars": 4, "energy": 0.3, "tension": 0.25},
        ],
        "chord_map": [
            {"bar": 1, "chord": "Cm"},
            {"bar": 5, "chord": "Ab"},
            {"bar": 9, "chord": "Bb"},
            {"bar": 13, "chord": "Gm"},
        ],
        "tension_curve": [0.3, 0.55, 0.85, 0.25],
        "tracks": [
            {
                "role": "drums",
                "instrument": "drums",
                "activation": [
                    {"section": "Intro", "active": True},
                    {"section": "Verse 1", "active": True},
                    {"section": "Chorus 1", "active": True},
                    {"section": "Outro", "active": True},
                ],
            },
            {
                "role": "bass",
                "instrument": "808",
                "activation": [
                    {"section": "Intro", "active": False},
                    {"section": "Verse 1", "active": True},
                    {"section": "Chorus 1", "active": True},
                    {"section": "Outro", "active": False},
                ],
            },
            {"role": "keys", "instrument": "piano"},
        ],
    }


@pytest.mark.parametrize("target_bars", [92, 104, 160, 256])
def test_score_plan_scales_cleanly_up_to_256_bars(target_bars: int):
    scaled = apply_request_overrides_to_plan(_sample_score_plan_dict(), duration_bars=target_bars)
    validated = ScorePlanV1.model_validate(scaled)

    assert validated.duration_bars == target_bars
    assert sum(sec.bars for sec in validated.sections) == target_bars
    assert all(sec.bars % 4 == 0 and sec.bars >= 4 for sec in validated.sections)

    # Track activations propagated to all newly created sections so no section goes silent
    bass_track = next(t for t in validated.tracks if t.role == "bass")
    assert bass_track.activation is not None
    act_names = {a.section for a in bass_track.activation}
    for sec in validated.sections:
        assert sec.name in act_names


def test_neural_planner_honors_prompt_duration_without_8_bar_clobber():
    class _FakeRuntime:
        def __init__(self, cfg: NeuralBackendConfig) -> None:
            self.cfg = cfg

        def probe(self) -> NeuralBackendStatus:
            return NeuralBackendStatus(
                backend_name="fake",
                enabled=True,
                available=True,
                details={"can_generate_plan": True},
            )

        def generate_plan(
            self, request: Union[NeuralGenerationRequest, Dict[str, Any]]
        ) -> NeuralGenerationResponse:
            req_id = request.request_id if isinstance(request, NeuralGenerationRequest) else str(request.get("request_id", ""))
            return NeuralGenerationResponse(
                request_id=req_id,
                backend_name="fake",
                transport="remote_http",
                model_id="fake-gemma4",
                success=True,
                score_plan=ScorePlanV1.model_validate(_sample_score_plan_dict()),
                latency_ms=1.0,
            )

        def render_midi_to_audio(
            self,
            midi_path: str,
            output_path: str,
            *,
            parsed: Any = None,
            sample_rate: int = 44100,
        ) -> NeuralRenderResult:
            return NeuralRenderResult(
                success=False,
                attempted=False,
                backend_name="fake",
                skip_reason="unsupported_in_test",
            )

    planner = ApolloNeuralPlanner(
        config=NeuralPlannerConfig(
            mode="remote_http",
            endpoint_url="http://127.0.0.1:18091/v1/chat/completions",
            rsi_fast_loop_enabled=False,
        ),
        runtime_factory=lambda cfg: _FakeRuntime(cfg),
    )

    outcome = planner.plan_score(
        request_id="req-3min",
        prompt="3 minutes dark trap beat at 120 BPM in C minor",
        duration_bars=0,
    )
    assert outcome.score_plan is not None
    assert outcome.score_plan["duration_bars"] == 92
    assert sum(s["bars"] for s in outcome.score_plan["sections"]) == 92


# =============================================================================
# 5. ADAPTER resolve_genre_or_mix & MIXED-RECIPE MIDI GENERATION
# =============================================================================


def test_adapter_resolve_genre_or_mix_and_midi_generation():
    recipe = GenreMixRecipeV1(
        base_genre="ethio_jazz",
        slots=GenreMixSlotsV1(
            rhythm="trap",
            harmony="ethio_jazz",
            bass="g_funk",
        ),
        display_name="Trap x Ethio-Jazz x G-Funk",
    )

    single = resolve_genre_or_mix("g_funk")
    assert single is not None and single.id == "g_funk"

    mixed = resolve_genre_or_mix(recipe)
    mixed_from_dict = resolve_genre_or_mix(recipe.to_schema_dict())
    assert mixed is not None and mixed_from_dict is not None
    assert mixed.id == mixed_from_dict.id

    spec = get_runtime_spec(recipe)
    t0 = compile_local_brief(recipe)
    t1 = compile_frontier_brief(recipe)
    assert spec is not None and spec["rhythm"]["half_time_snare"] is True
    assert spec["harmony"]["qenet_mode"] is not None
    assert t0 is not None and mixed.id in t0
    assert t1 is not None and "VERIFIER SOFT BANDS" in t1

    # Generate actual MIDI using parameters derived from the mixed recipe
    bpm = float(spec["rhythm"]["default_bpm"])
    parsed = ParsedPrompt(
        genre=mixed.extends or "ethio_jazz",
        bpm=bpm,
        time_signature=tuple(spec["rhythm"]["default_meter"]),  # type: ignore[arg-type]
        key=str((spec["harmony"]["preferred_keys"] or ["C"])[0]),
        instruments=list(spec["roles"]["mandatory_instruments"]),
        target_bars=16,
    )
    arrangement = Arranger().create_arrangement(parsed)
    midi = MidiGenerator().generate(arrangement, parsed)
    total_notes = sum(
        1 for tr in midi.tracks for msg in tr if msg.type == "note_on" and msg.velocity > 0
    )
    assert len(midi.tracks) >= 3
    assert total_notes > 20
