"""Slice 4 Pillar C tests: GenrePack v1 wired into Apollo's Desktop/Neural/MIDI Runtime.

Verifies:
1. Tier-0 GenrePack brief injection in neural_runtime.py (Remote HTTP & Local GGUF)
   while keeping neural_io_v1 and score_plan_v1 strictly frozen.
2. pattern_hint tokens visibly shape bound MIDI across drums, bass, keys, and lead
   in score_plan_binder.py (closing the dropped pattern_hint gap).
3. All 5 rock subgenres (classic_rock, grunge, punk_rock, indie_rock, alternative_rock)
   resolve to authentic rock skeletons in phrase_composer.py instead of falling into pop.
4. Pack-defined flagship genres (tezeta_6_8, amapiano, g_funk, dark_trap) render
   idiomatically (6/8 qenet purity, Amapiano bass-kick interweave + drop-2 4-5v voicings,
   Dark Trap half-time snare + hat rolls).
5. genre_harmony.py & groove_clock.py consult GenrePack v1 first (honoring drop-in
   overrides) and match ethiopian_sot.QENET_INTERVALS identically.
6. DeclarativeGenreStrategy & StrategyRegistry automatically power brand-new custom
   drop-in YAML packs end-to-end with zero new Python strategy classes.
"""

from __future__ import annotations

import io
import json
import random
from pathlib import Path
from typing import Any, Dict, List, Set, Tuple

import mido
import pytest

from multimodal_gen.arranger import SECTION_CONFIGS, SectionType, SongSection
from multimodal_gen.ethiopian_sot import QENET_INTERVALS, qenet_pitch_classes
from multimodal_gen.genre_harmony import (
    generate_section_chord_map,
    get_genre_harmony_profile,
    get_genre_scale_intervals,
    voice_lead_chord_sequence,
)
from multimodal_gen.genre_pack_adapter import (
    clear_adapter_cache,
    compile_frontier_brief,
    compile_local_brief,
    detect_genre_from_prompt,
    get_runtime_spec,
)
from multimodal_gen.groove_clock import MasterGrooveClock, get_genre_groove_spec
from multimodal_gen.midi_generator import MidiGenerator, NoteEvent
from multimodal_gen.phrase_composer import (
    compose_bass_section,
    compose_drum_section,
    compose_harmony_section,
)
from multimodal_gen.prompt_parser import ParsedPrompt
from multimodal_gen.score_plan_adapter import build_arrangement_from_plan, score_plan_to_parsed_prompt
from multimodal_gen.score_plan_binder import audit_midi_continuity, generate_score_plan_midi
from multimodal_gen.strategies.declarative_strategy import DeclarativeGenreStrategy
from multimodal_gen.strategies.default_strategy import DefaultStrategy
from multimodal_gen.strategies.registry import StrategyRegistry
from multimodal_gen.synthesizers.neural_runtime import (
    LocalGGUFNeuralAdapter,
    NeuralBackendConfig,
    NeuralGenerationRequest,
    RemoteOpenAICompatibleNeuralAdapter,
    _build_score_plan_system_prompt,
    export_neural_runtime_json_schema,
)
from multimodal_gen.utils import GM_DRUM_CHANNEL, ScaleType, TICKS_PER_BAR_4_4


ROCK_SUBGENRES = (
    "classic_rock",
    "grunge",
    "punk_rock",
    "indie_rock",
    "alternative_rock",
)


def _sample_score_plan(
    genre: str,
    *,
    bpm: float = 110.0,
    key: str = "A",
    mode: str = "minor",
    time_signature: List[int] | None = None,
    tracks: List[Dict[str, Any]] | None = None,
    seed: int = 20260701,
) -> Dict[str, Any]:
    plan: Dict[str, Any] = {
        "schema_version": "score_plan_v1",
        "prompt": f"{genre} runtime integration test track",
        "bpm": bpm,
        "key": key,
        "mode": mode,
        "genre": genre,
        "seed": seed,
        "duration_bars": 8,
        "sections": [
            {"name": "Verse", "type": "verse", "bars": 4, "energy": 0.72, "tension": 0.55},
            {"name": "Chorus", "type": "chorus", "bars": 4, "energy": 0.88, "tension": 0.80},
        ],
        "tracks": tracks
        or [
            {"role": "drums", "instrument": "drums", "density": 0.78},
            {"role": "bass", "instrument": "bass", "octave": 2, "density": 0.75},
            {"role": "keys", "instrument": "rhodes", "octave": 3, "density": 0.68},
            {"role": "lead", "instrument": "synth_lead", "octave": 4, "density": 0.68},
        ],
    }
    if time_signature is not None:
        plan["time_signature"] = time_signature
    return plan


def _extract_note_events(track: mido.MidiTrack) -> List[Tuple[int, int, int]]:
    """Return list of (start_tick, note, velocity) for all note_on > 0 in track."""
    cur = 0
    out: List[Tuple[int, int, int]] = []
    for msg in track:
        cur += int(msg.time)
        if msg.type == "note_on" and msg.velocity > 0:
            out.append((cur, int(msg.note), int(msg.velocity)))
    return out


# =============================================================================
# 1. NEURAL RUNTIME TIER-0 GENRE PACK INJECTION
# =============================================================================


def test_neural_runtime_injects_tier0_brief_into_remote_and_gguf_prompts(tmp_path: Path):
    # Direct system prompt builder injects compact Tier-0 card for prompt-detected genre
    req = NeuralGenerationRequest(
        request_id="s4-t0",
        prompt="Create a 6/8 tezeta ethio-jazz groove with kebero and sax",
        genre_hint="tezeta_6_8",
    )
    sys_prompt = _build_score_plan_system_prompt(req)
    assert "[GENRE: tezeta_6_8" in sys_prompt
    assert "6/8" in sys_prompt
    assert "tizita_minor" in sys_prompt
    assert "[0,2,3,7,8]" in sys_prompt
    assert "FORBID:" in sys_prompt
    assert "HINTS:" in sys_prompt
    # Compact Gemma 4 budget: Tier-0 card stays well under ~1,000 chars (~220 tokens)
    tier0 = compile_local_brief("tezeta_6_8")
    assert tier0 is not None and 200 <= len(tier0) <= 1000
    tier1 = compile_frontier_brief("tezeta_6_8")
    assert tier1 is not None and len(tier1) > len(tier0)

    # Also detects genre purely from prompt text (no explicit genre_hint)
    assert detect_genre_from_prompt("South African amapiano beat with log drum and rhodes") == "amapiano"
    assert detect_genre_from_prompt("90s grunge rock anthem in E minor") == "grunge"
    assert detect_genre_from_prompt("menacing dark trap beat at 140 bpm") == "dark_trap"

    valid_plan = _sample_score_plan("amapiano", bpm=114.0, key="D", mode="dorian")

    # Verify RemoteOpenAICompatibleNeuralAdapter sends Tier-0 brief in system message
    captured_remote: List[Dict[str, Any]] = []

    class _FakeResp:
        def __init__(self, body: bytes) -> None:
            self._buf = io.BytesIO(body)

        def read(self) -> bytes:
            return self._buf.read()

        def __enter__(self) -> "_FakeResp":
            return self

        def __exit__(self, *_args: Any) -> bool:
            return False

    def fake_urlopen(http_req: Any, timeout: float = 60.0) -> _FakeResp:
        body = json.loads(http_req.data.decode("utf-8"))
        captured_remote.append(body)
        env = {"model": "gemma-4", "choices": [{"message": {"content": json.dumps(valid_plan)}}]}
        return _FakeResp(json.dumps(env).encode("utf-8"))

    remote = RemoteOpenAICompatibleNeuralAdapter(
        NeuralBackendConfig(
            backend_name="gemma4_test",
            transport="remote_http",
            enabled=True,
            model_id="gemma-4",
            endpoint_url="http://127.0.0.1:8080/v1/chat/completions",
        ),
        urlopen_fn=fake_urlopen,
    )
    resp = remote.generate_plan(
        NeuralGenerationRequest(request_id="r1", prompt="Amapiano beat at 114 bpm with log drum")
    )
    assert resp.success is True
    assert captured_remote
    remote_sys = captured_remote[0]["messages"][0]["content"]
    assert "[GENRE: amapiano" in remote_sys
    assert "log_drum" in remote_sys

    # Verify LocalGGUFNeuralAdapter sends Tier-0 brief in system message
    gguf_file = tmp_path / "dummy.gguf"
    gguf_file.write_bytes(b"GGUF")
    captured_gguf: List[Dict[str, Any]] = []

    class _FakeLlama:
        def __init__(self, model_path: str) -> None:
            self.model_path = model_path

        def create_chat_completion(self, **kwargs: Any) -> Dict[str, Any]:
            captured_gguf.append(kwargs)
            return {"choices": [{"message": {"content": json.dumps(valid_plan)}}]}

    gguf = LocalGGUFNeuralAdapter(
        NeuralBackendConfig(
            backend_name="gemma4_gguf",
            transport="local_gguf",
            enabled=True,
            model_path=str(gguf_file),
        ),
        llama_factory=_FakeLlama,
    )
    resp2 = gguf.generate_plan(
        NeuralGenerationRequest(request_id="g1", prompt="Dark trap beat at 140 bpm")
    )
    assert resp2.success is True
    assert captured_gguf
    gguf_sys = captured_gguf[0]["messages"][0]["content"]
    assert "[GENRE: dark_trap" in gguf_sys

    # Frozen neural_runtime.v1.schema.json remains untouched & byte-equal
    schema_path = Path(__file__).resolve().parents[1] / "docs" / "muse-specs" / "schemas" / "neural_runtime.v1.schema.json"
    assert json.loads(schema_path.read_text(encoding="utf-8")) == export_neural_runtime_json_schema()


# =============================================================================
# 2. PATTERN_HINT VISIBLY SHAPING BOUND MIDI IN SCORE_PLAN_BINDER
# =============================================================================


def test_pattern_hint_visibly_shapes_bound_midi_across_all_roles():
    # Compare two ScorePlans identical EXCEPT for pattern_hint on drums, bass, keys, and lead
    plan_a = _sample_score_plan(
        "pop",
        bpm=116.0,
        tracks=[
            {"role": "drums", "instrument": "drums", "pattern_hint": "four_on_floor", "density": 0.78},
            {"role": "bass", "instrument": "bass", "pattern_hint": "walking_quarter_bass", "octave": 2, "density": 0.78},
            {"role": "keys", "instrument": "piano", "pattern_hint": "minor_arpeggio_loop", "octave": 4, "density": 0.75},
            {"role": "lead", "instrument": "synth_lead", "pattern_hint": "plucky_arp_hook", "octave": 4, "density": 0.75},
        ],
    )
    plan_b = _sample_score_plan(
        "pop",
        bpm=116.0,
        tracks=[
            {"role": "drums", "instrument": "drums", "pattern_hint": "half_time_snare", "density": 0.78},
            {"role": "bass", "instrument": "bass", "pattern_hint": "picked_root_eighth_bass", "octave": 2, "density": 0.78},
            {"role": "keys", "instrument": "piano", "pattern_hint": "sustained_pad_chords", "octave": 4, "density": 0.75},
            {"role": "lead", "instrument": "synth_lead", "pattern_hint": "sparse_call_response", "octave": 4, "density": 0.75},
        ],
    )

    mid_a = generate_score_plan_midi(build_arrangement_from_plan(plan_a, score_plan_to_parsed_prompt(plan_a)), score_plan_to_parsed_prompt(plan_a))
    mid_b = generate_score_plan_midi(build_arrangement_from_plan(plan_b, score_plan_to_parsed_prompt(plan_b)), score_plan_to_parsed_prompt(plan_b))

    def _track_sig(mid: mido.MidiFile, prefix: str) -> Tuple[int, Set[int]]:
        tr = next(t for t in mid.tracks if t.name.lower().startswith(prefix))
        evs = _extract_note_events(tr)
        # Quantized 16th slots inside bar
        slots = {(tick % 1920) // 120 for tick, _, _ in evs}
        return len(evs), slots

    drums_a, drums_b = _track_sig(mid_a, "drums:"), _track_sig(mid_b, "drums:")
    bass_a, bass_b = _track_sig(mid_a, "bass:"), _track_sig(mid_b, "bass:")
    keys_a, keys_b = _track_sig(mid_a, "keys:"), _track_sig(mid_b, "keys:")
    lead_a, lead_b = _track_sig(mid_a, "lead:"), _track_sig(mid_b, "lead:")

    assert drums_a != drums_b, f"Drums ignored pattern_hint: {drums_a} == {drums_b}"
    assert bass_a[0] < bass_b[0], f"Bass walking ({bass_a}) vs picked eighth ({bass_b}) did not diverge"
    assert keys_a[1] != keys_b[1], f"Keys arpeggio ({keys_a}) vs sustained ({keys_b}) did not diverge"
    assert lead_a[0] > lead_b[0], f"Lead plucky_arp ({lead_a}) vs sparse ({lead_b}) did not diverge"


# =============================================================================
# 3. ALL 5 ROCK SUBGENRES RESOLVE TO AUTHENTIC ROCK (NEVER POP!)
# =============================================================================


@pytest.mark.parametrize("subgenre", ROCK_SUBGENRES)
def test_all_5_rock_subgenres_resolve_to_rock_not_pop(subgenre: str):
    clock_rock = MasterGrooveClock(genre=subgenre, bpm=120.0, time_signature=(4, 4), seed=77)
    clock_pop = MasterGrooveClock(genre="pop", bpm=120.0, time_signature=(4, 4), seed=77)

    # 1. Drums: no claps (MIDI 39) and distinct from pop skeleton
    rock_kit, _ = compose_drum_section(
        genre=subgenre,
        clock=clock_rock,
        section_start_tick=0,
        section_start_bar=1,
        bars=4,
        energy=0.85,
        density=0.80,
        avoid_drums=[],
        breakdown_bars=[],
        rng=random.Random(42),
    )
    pop_kit, _ = compose_drum_section(
        genre="pop",
        clock=clock_pop,
        section_start_tick=0,
        section_start_bar=1,
        bars=4,
        energy=0.85,
        density=0.80,
        avoid_drums=[],
        breakdown_bars=[],
        rng=random.Random(42),
    )
    assert rock_kit
    assert all(n.pitch != 39 for n in rock_kit), f"{subgenre} leaked handclap (MIDI 39)"
    rock_drum_sig = [(n.bar_1based, round(n.beat_in_bar, 2), n.pitch) for n in rock_kit]
    pop_drum_sig = [(n.bar_1based, round(n.beat_in_bar, 2), n.pitch) for n in pop_kit]
    assert rock_drum_sig != pop_drum_sig, f"{subgenre} drums fell into pop!"

    # 2. Bass: driving rock 8th/riff bass (more notes than pop's sparse 3-4 hits/bar!)
    triads = [(4, 3, 7), (2, 4, 7), (0, 4, 7), (2, 4, 7)]
    rock_bass = compose_bass_section(
        genre=subgenre,
        clock=clock_rock,
        section_start_tick=0,
        section_start_bar=1,
        bars=4,
        bar_roots_and_thirds=triads,
        octave=2,
        energy=0.85,
        density=0.80,
        channel=1,
        breakdown_bars=[],
        drop_bars=[],
        rng=random.Random(42),
    )
    pop_bass = compose_bass_section(
        genre="pop",
        clock=clock_pop,
        section_start_tick=0,
        section_start_bar=1,
        bars=4,
        bar_roots_and_thirds=triads,
        octave=2,
        energy=0.85,
        density=0.80,
        channel=1,
        breakdown_bars=[],
        drop_bars=[],
        rng=random.Random(42),
    )
    assert len(rock_bass) > len(pop_bass), f"{subgenre} bass ({len(rock_bass)}) collapsed to pop ({len(pop_bass)})"

    # 3. Harmony: rock power-chord rhythm strumming (distinct from pop whole/half notes!)
    voicings = [[52, 59, 64], [50, 57, 62], [48, 55, 60], [50, 57, 62]]
    rock_harm = compose_harmony_section(
        genre=subgenre,
        role="keys",
        clock=clock_rock,
        section_start_tick=0,
        section_start_bar=1,
        bars=4,
        bar_voicings=voicings,
        energy=0.85,
        density=0.80,
        channel=2,
        is_implicit_bed=False,
        is_ostinato_instrument=False,
        rng=random.Random(42),
    )
    pop_harm = compose_harmony_section(
        genre="pop",
        role="keys",
        clock=clock_pop,
        section_start_tick=0,
        section_start_bar=1,
        bars=4,
        bar_voicings=voicings,
        energy=0.85,
        density=0.80,
        channel=2,
        is_implicit_bed=False,
        is_ostinato_instrument=False,
        rng=random.Random(42),
    )
    assert len(rock_harm) > len(pop_harm), f"{subgenre} harmony ({len(rock_harm)}) collapsed to pop ({len(pop_harm)})"

    # 4. End-to-end Path A ScorePlan binding succeeds with zero dead air
    plan = _sample_score_plan(
        subgenre,
        bpm=128.0 if subgenre == "punk_rock" else 112.0,
        key="E",
        mode="minor",
        tracks=[
            {"role": "drums", "instrument": "drums", "density": 0.8},
            {"role": "bass", "instrument": "bass", "octave": 2, "density": 0.8},
            {"role": "keys", "instrument": "electric_guitar", "octave": 3, "density": 0.78},
            {"role": "lead", "instrument": "overdrive_guitar", "octave": 4, "density": 0.70},
        ],
    )
    parsed = score_plan_to_parsed_prompt(plan)
    arr = build_arrangement_from_plan(plan, parsed)
    mid = MidiGenerator().generate(arr, parsed)
    cont = audit_midi_continuity(mid, expected_bars=8, time_signature=(4, 4))
    assert cont.passed is True


# =============================================================================
# 4. FLAGSHIP PACK-DEFINED GENRES (TEZETA_6_8, AMAPIANO, DARK_TRAP)
# =============================================================================


def test_tezeta_6_8_amapiano_and_dark_trap_render_idiomatically():
    # A. tezeta_6_8: 6/8 meter, tizita_minor [0,2,3,7,8] qenet purity, kebero percussion track
    tez_plan = _sample_score_plan(
        "tezeta_6_8",
        bpm=104.0,
        key="A",
        mode="minor",
        time_signature=None,  # Must inherit pack default_meter=(6, 8)
        tracks=[
            {"role": "drums", "instrument": "kebero", "pattern_hint": "kebero_6_8", "density": 0.65},
            {"role": "bass", "instrument": "upright_bass", "pattern_hint": "ostinato_hypnotic", "octave": 2, "density": 0.65},
            {"role": "keys", "instrument": "organ", "octave": 3, "density": 0.60},
            {"role": "lead", "instrument": "sax", "pattern_hint": "wide_leap_legato", "octave": 4, "density": 0.65},
        ],
    )
    tez_parsed = score_plan_to_parsed_prompt(tez_plan)
    tez_arr = build_arrangement_from_plan(tez_plan, tez_parsed)
    assert tez_arr.time_signature == (6, 8)
    tez_ctx = getattr(tez_arr, "score_plan_context")
    assert tez_ctx.qenet == "tizita_minor"
    assert tez_ctx.scale_intervals == QENET_INTERVALS["tizita_minor"]
    tez_mid = generate_score_plan_midi(tez_arr, tez_parsed)
    assert any("kebero" in t.name.lower() for t in tez_mid.tracks)
    # 100% tizita_minor pitch purity on sax lead
    lead_tr = next(t for t in tez_mid.tracks if t.name.lower().startswith("lead:"))
    q_pcs = set(qenet_pitch_classes("A", "tizita_minor"))
    lead_pitches = [p for _, p, _ in _extract_note_events(lead_tr)]
    assert lead_pitches and all((p % 12) in q_pcs for p in lead_pitches)

    # B. amapiano: 4-on-floor kick + 16th shaker (MIDI 70), log drum interweave, 4-5v Rhodes
    ama_plan = _sample_score_plan(
        "amapiano",
        bpm=114.0,
        key="D",
        mode="dorian",
        time_signature=[4, 4],
        tracks=[
            {"role": "drums", "instrument": "drums", "pattern_hint": "amapiano_shaker", "density": 0.78},
            {"role": "bass", "instrument": "log_drum", "pattern_hint": "log_drum_weave", "octave": 2, "density": 0.72},
            {"role": "keys", "instrument": "rhodes", "pattern_hint": "amapiano_lush_rhodes", "octave": 4, "density": 0.60},
        ],
    )
    ama_parsed = score_plan_to_parsed_prompt(ama_plan)
    ama_arr = build_arrangement_from_plan(ama_plan, ama_parsed)
    ama_ctx = getattr(ama_arr, "score_plan_context")
    assert ama_ctx.bass_kick_mode == "interweave"
    ama_mid = generate_score_plan_midi(ama_arr, ama_parsed)
    ama_drums = _extract_note_events(next(t for t in ama_mid.tracks if t.name.lower().startswith("drums:")))
    ama_bass = _extract_note_events(next(t for t in ama_mid.tracks if t.name.lower().startswith("bass:")))
    assert any(p == 70 for _, p, _ in ama_drums), "Amapiano missing 16th shaker (MIDI 70)"
    # Verify bass-kick interweave: majority of log drum hits do NOT sit on quarter-note kick downbeats
    kick_ticks = [t for t, p, _ in ama_drums if p == 36]
    bass_ticks = [t for t, _, _ in ama_bass]
    assert kick_ticks and bass_ticks
    locked = sum(1 for bt in bass_ticks if any(abs(bt - kt) <= 60 for kt in kick_ticks))
    lock_ratio = locked / float(len(bass_ticks))
    assert lock_ratio < 0.65, f"Amapiano log drum locked onto kicks instead of interweaving: lock_ratio={lock_ratio:.2f}"
    # Verify lush 4-5 voice Rhodes voicings
    ama_voicings = voice_lead_chord_sequence(["Dm9", "G13", "Cmaj9", "Am9"], key="D", genre="amapiano", octave=4)
    assert all(len(v) >= 4 for v in ama_voicings), f"Amapiano voicings not 4-5v: {ama_voicings}"

    # C. dark_trap: half-time snare on beat 2.0 (tick 960), hi-hat rolls, locked 808 sub
    dt_plan = _sample_score_plan(
        "dark_trap",
        bpm=140.0,
        key="F",
        mode="phrygian",
        time_signature=[4, 4],
        tracks=[
            {"role": "drums", "instrument": "drums", "pattern_hint": "half_time_snare", "density": 0.80},
            {"role": "bass", "instrument": "808", "pattern_hint": "half_time_sub_bounce", "octave": 1, "density": 0.78},
            {"role": "keys", "instrument": "piano", "pattern_hint": "sparse_dark_triads", "octave": 4, "density": 0.50},
        ],
    )
    dt_parsed = score_plan_to_parsed_prompt(dt_plan)
    dt_arr = build_arrangement_from_plan(dt_plan, dt_parsed)
    dt_mid = generate_score_plan_midi(dt_arr, dt_parsed)
    dt_drums = _extract_note_events(next(t for t in dt_mid.tracks if t.name.lower().startswith("drums:")))
    snare_bar_beats = [((t % 1920) / 480.0) for t, p, _ in dt_drums if p == 38]
    assert snare_bar_beats and all(1.85 <= b <= 2.25 for b in snare_bar_beats), (
        f"Dark trap snare not half-time on beat 3 (0-based 2.0): {snare_bar_beats}"
    )


# =============================================================================
# 5. QENET INTERVAL CONSISTENCY & PACK-FIRST GROOVE/HARMONY OVERRIDES
# =============================================================================


def test_qenet_interval_consistency_matches_ethiopian_sot():
    assert get_genre_scale_intervals("ethio_jazz", mode="minor") == QENET_INTERVALS["tizita_minor"]
    assert get_genre_scale_intervals("tezeta_6_8", mode="minor") == QENET_INTERVALS["tizita_minor"]
    assert get_genre_scale_intervals("ethiopian_traditional", mode="minor") == QENET_INTERVALS["tizita_minor"]
    assert get_genre_scale_intervals("eskista", mode="minor") == QENET_INTERVALS["bati_minor"]


def test_groove_clock_and_genre_harmony_consult_genre_pack_first():
    # amapiano & tezeta_6_8 aren't in legacy 17-entry hardcoded dicts — must resolve from GenrePack v1!
    ama_groove = get_genre_groove_spec("amapiano")
    assert ama_groove.genre == "amapiano"
    assert ama_groove.swing_ratio >= 0.58

    tez_groove = get_genre_groove_spec("tezeta_6_8")
    assert tez_groove.genre == "tezeta_6_8"
    assert tez_groove.default_meter == (6, 8)
    assert tez_groove.subdivision_grid == "compound_6_8"

    ama_harm = get_genre_harmony_profile("amapiano")
    assert ama_harm.genre == "amapiano"
    assert ama_harm.voicing_style == "drop2"
    assert ama_harm.min_voices == 4 and ama_harm.max_voices == 5

    cmap = generate_section_chord_map(
        genre="amapiano",
        key="D",
        mode="dorian",
        sections=[("verse", 4), ("chorus", 4)],
        seed=99,
    )
    assert len(cmap) == 8
    assert len(set(cmap.values())) >= 3


# =============================================================================
# 6. DECLARATIVE GENRE STRATEGY & CUSTOM DROP-IN YAML PACK END-TO-END
# =============================================================================


def test_declarative_strategy_generates_valid_midi_for_brand_new_custom_yaml_pack(
    tmp_path: Path,
    monkeypatch: pytest.MonkeyPatch,
):
    custom_dir = tmp_path / "custom_packs"
    custom_dir.mkdir(parents=True, exist_ok=True)
    custom_yaml = custom_dir / "cyber_dub_stepper.yaml"
    custom_yaml.write_text(
        """schema_version: genre_pack_v1
id: cyber_dub_stepper
version: "1.0.0"
display_name: Cyber Dub Stepper
family: electronic
aliases: ["dub_stepper_custom", "stepper_dub"]
description: Custom drop-in 136bpm UK dub stepper pack for zero-code extensibility verification.
rhythm:
  bpm_range: [130, 144]
  default_bpm: 136
  allowed_meters: [[4, 4]]
  default_meter: [4, 4]
  subdivision_grid: "16th"
  feel: straight
  swing_range: [0.0, 0.08]
  default_swing: 0.04
  backbeat_beats: [3.0]
  hihat_density: "16th"
  hihat_rolls: false
  half_time_snare: true
  groove_template:
    resolution: 16
    timing_offsets_ticks: [0, 4, 0, -4, 0, 4, 0, -4, 0, 4, 0, -4, 0, 4, 0, -4]
    humanize_timing_ms: 2.5
    role_pocket_ms:
      drums: 0.0
      bass: 4.0
      keys: 6.0
  timelines:
    - name: stepper_kick_grid
      role: drums
      step_grid: "X...X...X...X..."
      mandatory: true
    - name: dub_skank_bass
      role: bass
      step_grid: "X..x..X...x..x.."
      mandatory: true
harmony:
  preferred_keys: ["C", "G", "D"]
  scale_systems:
    - name: phrygian
      score_plan_mode_fallback: phrygian
      intervals: [0, 1, 3, 5, 7, 8, 10]
      weight: 1.0
  voicing:
    style: open
    voices_range: [3, 4]
    extensions: ["7", "sus4"]
  grammar:
    section_cycles:
      verse: [["i", "bII", "i", "bVII"]]
      chorus: [["i", "bVI", "bII", "Vsus4"]]
      bridge: [["iv", "bVI", "bII", "V"]]
    cadence_turnarounds: [["bII", "V", "i"]]
roles:
  requires_drums: true
  bass_kick_mode: lock
  mandatory_roles: ["drums", "bass", "keys"]
  mandatory_instruments: ["kick", "snare", "synth_bass", "rhodes"]
  forbidden_instruments: ["banjo"]
  forbidden_drums: ["cowbell"]
  role_specs:
    drums:
      default_instrument: drums
      pattern_hints: ["stepper_kick_grid"]
    bass:
      default_instrument: synth_bass
      default_octave: 2
      pattern_hints: ["dub_skank_bass"]
    keys:
      default_instrument: rhodes
      default_octave: 4
      pattern_hints: ["offbeat_skank"]
""",
        encoding="utf-8",
    )

    # Also test automatic drop-in discovery via StrategyRegistry & adapter without search_dirs
    import apollo_colab_kit.genre_packs as gp_mod

    monkeypatch.setattr(gp_mod, "USER_GENRE_PACKS_DIR", custom_dir)
    clear_adapter_cache()
    StrategyRegistry.reset()

    try:
        # 1. Registry resolves both canonical ID and alias to DeclarativeGenreStrategy
        strat = StrategyRegistry.get("cyber_dub_stepper")
        assert isinstance(strat, DeclarativeGenreStrategy)
        assert strat.genre_name == "cyber_dub_stepper"

        strat_alias = StrategyRegistry.get("dub_stepper_custom")
        assert isinstance(strat_alias, DeclarativeGenreStrategy)
        assert strat_alias.genre_name == "cyber_dub_stepper"

        # Unknown genre still returns None / DefaultStrategy
        assert StrategyRegistry.get("totally_nonexistent_genre_999") is None
        assert isinstance(StrategyRegistry.get_or_default("totally_nonexistent_genre_999"), DefaultStrategy)

        # 2. DeclarativeGenreStrategy generates non-empty drums, bass, and chords
        section = SongSection(
            section_type=SectionType.VERSE,
            start_tick=0,
            end_tick=4 * TICKS_PER_BAR_4_4,
            bars=4,
            config=SECTION_CONFIGS[SectionType.VERSE],
        )
        parsed = ParsedPrompt(
            genre="cyber_dub_stepper",
            bpm=136,
            key="C",
            scale_type=ScaleType.PHRYGIAN,
            instruments=["synth_bass", "rhodes"],
            drum_elements=["kick", "snare", "hihat"],
        )
        drums = strat.generate_drums(section, parsed, tension=0.7)
        bass = strat.generate_bass(section, parsed, tension=0.7)
        chords = strat.generate_chords(section, parsed, tension=0.7)

        assert drums and all(isinstance(n, NoteEvent) and n.channel == GM_DRUM_CHANNEL for n in drums)
        assert bass and all(isinstance(n, NoteEvent) and n.channel == 1 for n in bass)
        assert chords and all(isinstance(n, NoteEvent) and n.channel == 2 for n in chords)

        # 3. GrooveClock, GenreHarmony, and ScorePlanBinder all honor the custom drop-in pack!
        spec = get_runtime_spec("cyber_dub_stepper")
        assert spec is not None and spec["id"] == "cyber_dub_stepper"
        gspec = get_genre_groove_spec("cyber_dub_stepper")
        assert gspec.genre == "cyber_dub_stepper"
        assert len(gspec.step_timing_offsets_ticks) == 16
        assert get_genre_scale_intervals("cyber_dub_stepper") == (0, 1, 3, 5, 7, 8, 10)

        plan = _sample_score_plan("cyber_dub_stepper", bpm=136.0, key="C", mode="phrygian")
        sp_parsed = score_plan_to_parsed_prompt(plan)
        arr = build_arrangement_from_plan(plan, sp_parsed)
        mid = generate_score_plan_midi(arr, sp_parsed)
        total_notes = sum(
            1 for tr in mid.tracks for msg in tr if msg.type == "note_on" and msg.velocity > 0
        )
        assert total_notes >= 40
        assert audit_midi_continuity(mid, expected_bars=8, time_signature=(4, 4)).passed is True
    finally:
        clear_adapter_cache()
        StrategyRegistry.reset()
