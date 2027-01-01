"""Apollo Hybrid Instrument Patch v1 (.apollo_inst) — Python contract, factory bank & persistence.

Pure-Python Pydantic v2 contract synchronized 1-to-1 with:
- docs/muse-specs/schemas/apollo_instrument.v1.schema.json
- juce/Source/Audio/HybridInstrument.h / .cpp

Supports:
- 1..4 hybrid layers combining Apollo's 5 physical/DSP engines and bundled FluidR3_GM SF2 layers
- Articulation & expression controls (legato/portamento, vibrato, key-release noise, round-robin)
- 3-band stereo acoustic body resonator presets
- Atomic ~/.apollo/instruments/<slug>.apollo_inst persistence + ~/.apollo/instrument_catalog.json sync
- Producer Agent safe creation & tweaking helpers with bounded musical clamps
"""

from __future__ import annotations

import json
import os
import re
import tempfile
from pathlib import Path
from typing import Any, Literal, Optional

from pydantic import BaseModel, ConfigDict, Field, model_validator

SCHEMA_VERSION = "apollo_instrument_v1"
PATCH_EXTENSION = ".apollo_inst"

FamilyType = Literal[
    "Keys", "Strings", "Guitar", "Bass", "Brass", "Lead", "Pad", "Drums", "World", "FX"
]
SourceKindType = Literal["apollo_synth", "sf2_gm"]
LegatoModeType = Literal["poly", "mono", "legato"]
ReleaseNoiseType = Literal[
    "off", "piano_damper", "fret_lift", "key_click", "woodwind_pad", "bow_air"
]
BodyPresetType = Literal[
    "off",
    "concert_soundboard",
    "wooden_guitar",
    "wooden_bass",
    "brass_bell",
    "tine_cabinet",
    "chamber_hall",
    "krar_bowl",
    "custom",
]

VALID_BODY_PRESETS: dict[BodyPresetType, tuple[float, float, float, float, float, float, float, float, float]] = {
    "off": (180.0, 2.2, 0.0, 680.0, 2.6, 0.0, 2400.0, 2.0, 0.0),
    "concert_soundboard": (135.0, 2.0, 3.2, 520.0, 2.4, 2.1, 2650.0, 1.9, 1.8),
    "wooden_guitar": (110.0, 3.6, 4.5, 430.0, 2.8, 2.6, 2150.0, 2.2, 1.5),
    "wooden_bass": (86.0, 3.0, 4.8, 290.0, 2.5, 2.4, 1450.0, 1.8, -1.5),
    "brass_bell": (260.0, 2.1, 1.8, 980.0, 3.2, 3.8, 2950.0, 2.6, 3.2),
    "tine_cabinet": (165.0, 1.9, 2.6, 740.0, 2.4, 2.8, 3100.0, 2.1, 2.2),
    "chamber_hall": (195.0, 1.6, 2.0, 860.0, 2.1, 2.4, 3400.0, 1.7, 1.9),
    "krar_bowl": (148.0, 4.0, 4.2, 620.0, 3.4, 3.4, 2550.0, 2.8, 2.4),
    "custom": (180.0, 2.2, 0.0, 680.0, 2.6, 0.0, 2400.0, 2.0, 0.0),
}

_SLUG_RE = re.compile(r"[^a-z0-9_]+")


def slugify_instrument_name(name: str, fallback: str = "custom_instrument") -> str:
    clean = _SLUG_RE.sub("_", str(name or "").strip().lower()).strip("_")
    if not clean:
        clean = fallback
    return clean[:64]


def _clamp(val: float, lo: float, hi: float) -> float:
    return max(lo, min(hi, float(val)))


class SynthMacrosV1(BaseModel):
    model_config = ConfigDict(extra="forbid")

    tone: float = Field(default=0.5, ge=0.0, le=1.0)
    resonance: float = Field(default=0.5, ge=0.0, le=1.0)
    drive: float = Field(default=0.5, ge=0.0, le=1.0)
    attack: float = Field(default=0.5, ge=0.0, le=1.0)
    release: float = Field(default=0.5, ge=0.0, le=1.0)
    glide: float = Field(default=0.0, ge=0.0, le=1.0)
    breath: float = Field(default=0.5, ge=0.0, le=1.0)
    space: float = Field(default=0.35, ge=0.0, le=1.0)


class HybridLayerV1(BaseModel):
    model_config = ConfigDict(extra="forbid")

    id: str = Field(min_length=1, max_length=32)
    name: str = Field(min_length=1, max_length=64)
    enabled: bool = True
    solo: bool = False
    source_kind: SourceKindType = "apollo_synth"
    preset_id: str = Field(default="studio:rhodes_mk1", max_length=64)
    sf2_bank: int = Field(default=0, ge=0, le=128)
    sf2_program: int = Field(default=0, ge=0, le=127)
    level_db: float = Field(default=0.0, ge=-36.0, le=12.0)
    pan: float = Field(default=0.0, ge=-1.0, le=1.0)
    transpose_semi: int = Field(default=0, ge=-36, le=36)
    detune_cents: float = Field(default=0.0, ge=-100.0, le=100.0)
    low_note: int = Field(default=0, ge=0, le=127)
    high_note: int = Field(default=127, ge=0, le=127)
    low_vel: int = Field(default=1, ge=1, le=127)
    high_vel: int = Field(default=127, ge=1, le=127)
    vel_crossfade: int = Field(default=12, ge=0, le=64)
    filter_cutoff_hz: float = Field(default=18000.0, ge=80.0, le=20000.0)
    filter_resonance: float = Field(default=0.1, ge=0.0, le=0.95)
    macros: Optional[SynthMacrosV1] = None
    deep_params: Optional[dict[str, float]] = None

    @model_validator(mode="after")
    def _ensure_ranges(self) -> "HybridLayerV1":
        if self.low_note > self.high_note:
            self.low_note, self.high_note = self.high_note, self.low_note
        if self.low_vel > self.high_vel:
            self.low_vel, self.high_vel = self.high_vel, self.low_vel
        return self


class ArticulationSpecV1(BaseModel):
    model_config = ConfigDict(extra="forbid")

    legato_mode: LegatoModeType = "poly"
    portamento_ms: float = Field(default=0.0, ge=0.0, le=1000.0)
    retrigger_on_legato: bool = False
    vibrato_rate_hz: float = Field(default=5.2, ge=0.2, le=12.0)
    vibrato_depth_cents: float = Field(default=0.0, ge=0.0, le=100.0)
    vibrato_delay_ms: float = Field(default=260.0, ge=0.0, le=2000.0)
    vibrato_mod_wheel_depth_cents: float = Field(default=28.0, ge=0.0, le=120.0)
    release_noise_type: ReleaseNoiseType = "off"
    release_noise_level: float = Field(default=0.0, ge=0.0, le=1.0)
    release_noise_tone: float = Field(default=0.5, ge=0.0, le=1.0)
    round_robin_depth: float = Field(default=0.35, ge=0.0, le=1.0)
    round_robin_pitch_cents: float = Field(default=3.5, ge=0.0, le=15.0)
    round_robin_brightness_pct: float = Field(default=8.0, ge=0.0, le=25.0)
    round_robin_level_db: float = Field(default=0.6, ge=0.0, le=2.5)


class BodyResonatorSpecV1(BaseModel):
    model_config = ConfigDict(extra="forbid")

    preset: BodyPresetType = "off"
    mix: float = Field(default=0.0, ge=0.0, le=1.0)
    band1_hz: float = Field(default=180.0, ge=60.0, le=1200.0)
    band1_q: float = Field(default=2.2, ge=0.5, le=12.0)
    band1_db: float = Field(default=0.0, ge=-12.0, le=12.0)
    band2_hz: float = Field(default=680.0, ge=200.0, le=4000.0)
    band2_q: float = Field(default=2.6, ge=0.5, le=12.0)
    band2_db: float = Field(default=0.0, ge=-12.0, le=12.0)
    band3_hz: float = Field(default=2400.0, ge=800.0, le=10000.0)
    band3_q: float = Field(default=2.0, ge=0.5, le=12.0)
    band3_db: float = Field(default=0.0, ge=-12.0, le=12.0)

    @classmethod
    def from_preset(cls, preset: BodyPresetType, mix: float = 0.45) -> "BodyResonatorSpecV1":
        b1f, b1q, b1g, b2f, b2q, b2g, b3f, b3q, b3g = VALID_BODY_PRESETS[preset]
        return cls(
            preset=preset,
            mix=_clamp(mix, 0.0, 1.0) if preset != "off" else 0.0,
            band1_hz=b1f,
            band1_q=b1q,
            band1_db=b1g,
            band2_hz=b2f,
            band2_q=b2q,
            band2_db=b2g,
            band3_hz=b3f,
            band3_q=b3q,
            band3_db=b3g,
        )


class ApolloInstrumentPatchV1(BaseModel):
    model_config = ConfigDict(extra="forbid")

    schema_version: Literal["apollo_instrument_v1"] = SCHEMA_VERSION
    id: str = Field(pattern=r"^(hybrid|user_inst):[a-z0-9_]{1,64}$")
    display_name: str = Field(min_length=1, max_length=80)
    family: FamilyType
    canonical_role: str = Field(min_length=1, max_length=48)
    author: str = Field(default="LikuLabs", max_length=64)
    description: str = Field(default="", max_length=240)
    tags: list[str] = Field(default_factory=list, max_length=24)
    fallback_gm_program: int = Field(default=0, ge=0, le=127)
    master_gain_db: float = Field(default=0.0, ge=-24.0, le=12.0)
    layers: list[HybridLayerV1] = Field(min_length=1, max_length=4)
    articulation: ArticulationSpecV1 = Field(default_factory=ArticulationSpecV1)
    body_resonator: BodyResonatorSpecV1 = Field(default_factory=BodyResonatorSpecV1)


# ==============================================================================
# 8 Built-In Factory Archetypes (Zero Paid Packs Required — 1:1 Parity with C++)
# ==============================================================================

def get_factory_hybrid_patches() -> list[ApolloInstrumentPatchV1]:
    """Return the 8 canonical built-in timbre-accurate Hybrid starter instruments."""
    return [
        ApolloInstrumentPatchV1(
            id="hybrid:concert_grand_piano",
            display_name="Concert Grand Piano",
            family="Keys",
            canonical_role="piano",
            author="LikuLabs",
            description="Bundled FluidR3 Acoustic Grand layered with velocity-blooming FM hammer sheen, felt damper release noise, and a concert soundboard resonator.",
            tags=["piano", "grand", "acoustic", "keys", "classical", "rnb", "hybrid"],
            fallback_gm_program=0,
            master_gain_db=0.0,
            layers=[
                HybridLayerV1(
                    id="layer_1",
                    name="Acoustic Grand Core",
                    source_kind="sf2_gm",
                    sf2_bank=0,
                    sf2_program=0,
                    level_db=0.0,
                    pan=0.0,
                    low_note=21,
                    high_note=108,
                    low_vel=1,
                    high_vel=127,
                    vel_crossfade=0,
                    filter_cutoff_hz=15500.0,
                    filter_resonance=0.08,
                ),
                HybridLayerV1(
                    id="layer_2",
                    name="Hammer Sparkle (High Vel)",
                    source_kind="apollo_synth",
                    preset_id="studio:crystal_dx_bell",
                    level_db=-16.5,
                    pan=0.08,
                    low_note=48,
                    high_note=108,
                    low_vel=78,
                    high_vel=127,
                    vel_crossfade=24,
                    filter_cutoff_hz=9200.0,
                    filter_resonance=0.12,
                    macros=SynthMacrosV1(tone=0.62, resonance=0.18, drive=0.15, attack=0.04, release=0.36, glide=0.0, breath=0.25, space=0.32),
                ),
            ],
            articulation=ArticulationSpecV1(
                legato_mode="poly",
                portamento_ms=0.0,
                vibrato_rate_hz=4.8,
                vibrato_depth_cents=0.0,
                vibrato_delay_ms=400.0,
                vibrato_mod_wheel_depth_cents=12.0,
                release_noise_type="piano_damper",
                release_noise_level=0.16,
                release_noise_tone=0.42,
                round_robin_depth=0.42,
                round_robin_pitch_cents=2.2,
                round_robin_brightness_pct=9.0,
                round_robin_level_db=0.55,
            ),
            body_resonator=BodyResonatorSpecV1.from_preset("concert_soundboard", mix=0.38),
        ),
        ApolloInstrumentPatchV1(
            id="hybrid:rhodes_mk1_stage",
            display_name="Rhodes Mk1 Stage",
            family="Keys",
            canonical_role="rhodes",
            author="LikuLabs",
            description="4-Op FM tine bark blended with warm SF2 electric piano body, mechanical key-off click, tine cabinet resonance, and subtle round-robin warmth.",
            tags=["rhodes", "ep", "neo_soul", "rnb", "lofi", "jazz", "keys", "hybrid"],
            fallback_gm_program=4,
            master_gain_db=0.0,
            layers=[
                HybridLayerV1(
                    id="layer_1",
                    name="FM Suitcase Tine Core",
                    source_kind="apollo_synth",
                    preset_id="studio:rhodes_mk1",
                    level_db=-1.0,
                    pan=-0.06,
                    low_note=28,
                    high_note=103,
                    low_vel=1,
                    high_vel=127,
                    vel_crossfade=12,
                    filter_cutoff_hz=12500.0,
                    filter_resonance=0.14,
                    macros=SynthMacrosV1(tone=0.58, resonance=0.22, drive=0.34, attack=0.05, release=0.48, glide=0.0, breath=0.38, space=0.40),
                ),
                HybridLayerV1(
                    id="layer_2",
                    name="Warm Electric Body",
                    source_kind="sf2_gm",
                    sf2_bank=0,
                    sf2_program=4,
                    level_db=-5.5,
                    pan=0.06,
                    low_note=28,
                    high_note=103,
                    low_vel=1,
                    high_vel=115,
                    vel_crossfade=18,
                    filter_cutoff_hz=7800.0,
                    filter_resonance=0.10,
                ),
            ],
            articulation=ArticulationSpecV1(
                legato_mode="poly",
                portamento_ms=0.0,
                vibrato_rate_hz=4.4,
                vibrato_depth_cents=4.5,
                vibrato_delay_ms=320.0,
                vibrato_mod_wheel_depth_cents=24.0,
                release_noise_type="key_click",
                release_noise_level=0.14,
                release_noise_tone=0.52,
                round_robin_depth=0.40,
                round_robin_pitch_cents=3.0,
                round_robin_brightness_pct=10.0,
                round_robin_level_db=0.6,
            ),
            body_resonator=BodyResonatorSpecV1.from_preset("tine_cabinet", mix=0.42),
        ),
        ApolloInstrumentPatchV1(
            id="hybrid:bowed_chamber_strings",
            display_name="Bowed Chamber Strings",
            family="Strings",
            canonical_role="strings",
            author="LikuLabs",
            description="Formant-bowed ensemble fused with SF2 Strings, smooth legato glide, delayed expressive vibrato bloom, bow-air release, and chamber hall resonance.",
            tags=["strings", "orchestral", "cinematic", "chamber", "legato", "vibrato", "hybrid"],
            fallback_gm_program=48,
            master_gain_db=-0.5,
            layers=[
                HybridLayerV1(
                    id="layer_1",
                    name="SF2 String Ensemble",
                    source_kind="sf2_gm",
                    sf2_bank=0,
                    sf2_program=48,
                    level_db=-1.0,
                    pan=-0.10,
                    low_note=36,
                    high_note=96,
                    low_vel=1,
                    high_vel=127,
                    vel_crossfade=16,
                    filter_cutoff_hz=11800.0,
                    filter_resonance=0.10,
                ),
                HybridLayerV1(
                    id="layer_2",
                    name="Bowed Formant Rosin",
                    source_kind="apollo_synth",
                    preset_id="studio:warm_string_ensemble",
                    level_db=-4.5,
                    pan=0.10,
                    detune_cents=5.0,
                    low_note=36,
                    high_note=96,
                    low_vel=1,
                    high_vel=127,
                    vel_crossfade=16,
                    filter_cutoff_hz=9600.0,
                    filter_resonance=0.16,
                    macros=SynthMacrosV1(tone=0.55, resonance=0.28, drive=0.20, attack=0.46, release=0.62, glide=0.24, breath=0.58, space=0.52),
                ),
            ],
            articulation=ArticulationSpecV1(
                legato_mode="legato",
                portamento_ms=85.0,
                retrigger_on_legato=False,
                vibrato_rate_hz=5.4,
                vibrato_depth_cents=16.0,
                vibrato_delay_ms=340.0,
                vibrato_mod_wheel_depth_cents=36.0,
                release_noise_type="bow_air",
                release_noise_level=0.14,
                release_noise_tone=0.58,
                round_robin_depth=0.38,
                round_robin_pitch_cents=4.5,
                round_robin_brightness_pct=8.5,
                round_robin_level_db=0.5,
            ),
            body_resonator=BodyResonatorSpecV1.from_preset("chamber_hall", mix=0.46),
        ),
        ApolloInstrumentPatchV1(
            id="hybrid:acoustic_guitar_hybrid",
            display_name="Acoustic Guitar Hybrid",
            family="Guitar",
            canonical_role="guitar",
            author="LikuLabs",
            description="Karplus-Strong waveguide pick attack combined with SF2 acoustic steel/nylon sustain, wooden guitar box resonance, fret-lift release noise, and round-robin.",
            tags=["guitar", "acoustic", "pluck", "lofi", "rnb", "folk", "hybrid"],
            fallback_gm_program=25,
            master_gain_db=0.0,
            layers=[
                HybridLayerV1(
                    id="layer_1",
                    name="Waveguide Pick Physics",
                    source_kind="apollo_synth",
                    preset_id="studio:acoustic_guitar",
                    level_db=-1.5,
                    pan=-0.08,
                    low_note=40,
                    high_note=88,
                    low_vel=1,
                    high_vel=127,
                    vel_crossfade=14,
                    filter_cutoff_hz=13200.0,
                    filter_resonance=0.14,
                    macros=SynthMacrosV1(tone=0.60, resonance=0.25, drive=0.22, attack=0.04, release=0.44, glide=0.0, breath=0.42, space=0.30),
                ),
                HybridLayerV1(
                    id="layer_2",
                    name="Steel String Acoustic Body",
                    source_kind="sf2_gm",
                    sf2_bank=0,
                    sf2_program=25,
                    level_db=-3.5,
                    pan=0.08,
                    low_note=40,
                    high_note=88,
                    low_vel=1,
                    high_vel=127,
                    vel_crossfade=14,
                    filter_cutoff_hz=11200.0,
                    filter_resonance=0.10,
                ),
            ],
            articulation=ArticulationSpecV1(
                legato_mode="poly",
                portamento_ms=0.0,
                vibrato_rate_hz=5.0,
                vibrato_depth_cents=5.0,
                vibrato_delay_ms=360.0,
                vibrato_mod_wheel_depth_cents=22.0,
                release_noise_type="fret_lift",
                release_noise_level=0.18,
                release_noise_tone=0.64,
                round_robin_depth=0.52,
                round_robin_pitch_cents=4.0,
                round_robin_brightness_pct=12.0,
                round_robin_level_db=0.8,
            ),
            body_resonator=BodyResonatorSpecV1.from_preset("wooden_guitar", mix=0.48),
        ),
        ApolloInstrumentPatchV1(
            id="hybrid:warm_upright_bass",
            display_name="Warm Upright Bass",
            family="Bass",
            canonical_role="acoustic_bass",
            author="LikuLabs",
            description="SF2 plucked acoustic upright layered with controlled analog sub-wood weight, legato slide, finger-lift release noise, and deep wooden bass body resonance.",
            tags=["bass", "upright", "acoustic_bass", "jazz", "boom_bap", "lofi", "ethio_jazz", "hybrid"],
            fallback_gm_program=32,
            master_gain_db=0.5,
            layers=[
                HybridLayerV1(
                    id="layer_1",
                    name="SF2 Plucked Upright",
                    source_kind="sf2_gm",
                    sf2_bank=0,
                    sf2_program=32,
                    level_db=0.0,
                    pan=0.0,
                    low_note=24,
                    high_note=67,
                    low_vel=1,
                    high_vel=127,
                    vel_crossfade=12,
                    filter_cutoff_hz=5200.0,
                    filter_resonance=0.12,
                ),
                HybridLayerV1(
                    id="layer_2",
                    name="Warm Wood Sub Core",
                    source_kind="apollo_synth",
                    preset_id="studio:upright_acoustic_bass",
                    level_db=-6.5,
                    pan=0.0,
                    low_note=24,
                    high_note=60,
                    low_vel=1,
                    high_vel=127,
                    vel_crossfade=16,
                    filter_cutoff_hz=1850.0,
                    filter_resonance=0.15,
                    macros=SynthMacrosV1(tone=0.38, resonance=0.18, drive=0.26, attack=0.08, release=0.42, glide=0.22, breath=0.30, space=0.18),
                ),
            ],
            articulation=ArticulationSpecV1(
                legato_mode="legato",
                portamento_ms=52.0,
                retrigger_on_legato=True,
                vibrato_rate_hz=4.2,
                vibrato_depth_cents=4.0,
                vibrato_delay_ms=380.0,
                vibrato_mod_wheel_depth_cents=18.0,
                release_noise_type="fret_lift",
                release_noise_level=0.14,
                release_noise_tone=0.36,
                round_robin_depth=0.48,
                round_robin_pitch_cents=4.5,
                round_robin_brightness_pct=10.5,
                round_robin_level_db=0.75,
            ),
            body_resonator=BodyResonatorSpecV1.from_preset("wooden_bass", mix=0.50),
        ),
        ApolloInstrumentPatchV1(
            id="hybrid:studio_brass_section",
            display_name="Studio Brass Section",
            family="Brass",
            canonical_role="brass",
            author="LikuLabs",
            description="Punchy SF2 brass section reinforced with FormantEnsemble lip-buzz/breath presence, brass-bell resonance, delayed horn vibrato, and pad release.",
            tags=["brass", "horns", "ethio_jazz", "jazz", "boom_bap", "g_funk", "cinematic", "hybrid"],
            fallback_gm_program=61,
            master_gain_db=-0.5,
            layers=[
                HybridLayerV1(
                    id="layer_1",
                    name="SF2 Brass Ensemble",
                    source_kind="sf2_gm",
                    sf2_bank=0,
                    sf2_program=61,
                    level_db=-0.5,
                    pan=-0.08,
                    low_note=36,
                    high_note=90,
                    low_vel=1,
                    high_vel=127,
                    vel_crossfade=16,
                    filter_cutoff_hz=12400.0,
                    filter_resonance=0.14,
                ),
                HybridLayerV1(
                    id="layer_2",
                    name="Formant Lip & Breath Bite",
                    source_kind="apollo_synth",
                    preset_id="studio:section_brass_horns",
                    level_db=-4.5,
                    pan=0.08,
                    detune_cents=4.0,
                    low_note=40,
                    high_note=90,
                    low_vel=58,
                    high_vel=127,
                    vel_crossfade=22,
                    filter_cutoff_hz=9800.0,
                    filter_resonance=0.20,
                    macros=SynthMacrosV1(tone=0.68, resonance=0.30, drive=0.36, attack=0.20, release=0.38, glide=0.12, breath=0.64, space=0.36),
                ),
            ],
            articulation=ArticulationSpecV1(
                legato_mode="poly",
                portamento_ms=35.0,
                vibrato_rate_hz=5.6,
                vibrato_depth_cents=12.0,
                vibrato_delay_ms=280.0,
                vibrato_mod_wheel_depth_cents=34.0,
                release_noise_type="woodwind_pad",
                release_noise_level=0.12,
                release_noise_tone=0.48,
                round_robin_depth=0.44,
                round_robin_pitch_cents=4.0,
                round_robin_brightness_pct=11.0,
                round_robin_level_db=0.65,
            ),
            body_resonator=BodyResonatorSpecV1.from_preset("brass_bell", mix=0.44),
        ),
        ApolloInstrumentPatchV1(
            id="hybrid:analog_poly_lead",
            display_name="Analog Poly Lead",
            family="Lead",
            canonical_role="synth_lead",
            author="LikuLabs",
            description="Dual PolyBLEP analog ladder lead layered with subtle FM overtone shimmer, silky legato portamento, mod-wheel vibrato, and subtle cabinet air.",
            tags=["lead", "synth_lead", "analog", "g_funk", "rnb", "electronic", "legato", "hybrid"],
            fallback_gm_program=80,
            master_gain_db=-1.0,
            layers=[
                HybridLayerV1(
                    id="layer_1",
                    name="PolyBLEP Ladder Lead",
                    source_kind="apollo_synth",
                    preset_id="analog:g_funk_lead",
                    level_db=0.0,
                    pan=-0.05,
                    low_note=36,
                    high_note=108,
                    low_vel=1,
                    high_vel=127,
                    vel_crossfade=12,
                    filter_cutoff_hz=14500.0,
                    filter_resonance=0.22,
                    macros=SynthMacrosV1(tone=0.64, resonance=0.32, drive=0.30, attack=0.08, release=0.40, glide=0.48, breath=0.25, space=0.35),
                ),
                HybridLayerV1(
                    id="layer_2",
                    name="Airy Octave Shimmer",
                    source_kind="apollo_synth",
                    preset_id="studio:airy_flute_washint",
                    level_db=-13.0,
                    pan=0.05,
                    transpose_semi=12,
                    detune_cents=6.0,
                    low_note=54,
                    high_note=108,
                    low_vel=64,
                    high_vel=127,
                    vel_crossfade=24,
                    filter_cutoff_hz=11000.0,
                    filter_resonance=0.14,
                    macros=SynthMacrosV1(tone=0.58, resonance=0.18, drive=0.12, attack=0.18, release=0.46, glide=0.48, breath=0.55, space=0.44),
                ),
            ],
            articulation=ArticulationSpecV1(
                legato_mode="legato",
                portamento_ms=72.0,
                retrigger_on_legato=False,
                vibrato_rate_hz=5.8,
                vibrato_depth_cents=14.0,
                vibrato_delay_ms=220.0,
                vibrato_mod_wheel_depth_cents=48.0,
                release_noise_type="off",
                release_noise_level=0.0,
                release_noise_tone=0.5,
                round_robin_depth=0.26,
                round_robin_pitch_cents=2.5,
                round_robin_brightness_pct=6.0,
                round_robin_level_db=0.35,
            ),
            body_resonator=BodyResonatorSpecV1.from_preset("tine_cabinet", mix=0.22),
        ),
        ApolloInstrumentPatchV1(
            id="hybrid:world_krar_pluck",
            display_name="World Krar Pluck",
            family="World",
            canonical_role="krar",
            author="LikuLabs",
            description="Authentic Ethiopian Krar lyre pairing Karplus-Strong string buzz with acoustic SF2 plucked harp/koto tail, wooden bowl resonator, and lively 8-step round-robin.",
            tags=["krar", "ethiopian", "ethio_jazz", "eskista", "world", "pluck", "lyre", "hybrid"],
            fallback_gm_program=107,
            master_gain_db=0.0,
            layers=[
                HybridLayerV1(
                    id="layer_1",
                    name="Krar Waveguide Buzz",
                    source_kind="apollo_synth",
                    preset_id="studio:ethiopian_krar",
                    level_db=0.0,
                    pan=-0.06,
                    low_note=43,
                    high_note=91,
                    low_vel=1,
                    high_vel=127,
                    vel_crossfade=12,
                    filter_cutoff_hz=12800.0,
                    filter_resonance=0.18,
                    macros=SynthMacrosV1(tone=0.62, resonance=0.34, drive=0.28, attack=0.03, release=0.45, glide=0.0, breath=0.45, space=0.32),
                ),
                HybridLayerV1(
                    id="layer_2",
                    name="Acoustic Plucked Tail",
                    source_kind="sf2_gm",
                    sf2_bank=0,
                    sf2_program=107,
                    level_db=-7.0,
                    pan=0.06,
                    low_note=43,
                    high_note=91,
                    low_vel=1,
                    high_vel=127,
                    vel_crossfade=14,
                    filter_cutoff_hz=9600.0,
                    filter_resonance=0.12,
                ),
            ],
            articulation=ArticulationSpecV1(
                legato_mode="poly",
                portamento_ms=0.0,
                vibrato_rate_hz=5.2,
                vibrato_depth_cents=6.0,
                vibrato_delay_ms=260.0,
                vibrato_mod_wheel_depth_cents=22.0,
                release_noise_type="fret_lift",
                release_noise_level=0.16,
                release_noise_tone=0.68,
                round_robin_depth=0.58,
                round_robin_pitch_cents=5.0,
                round_robin_brightness_pct=14.0,
                round_robin_level_db=0.9,
            ),
            body_resonator=BodyResonatorSpecV1.from_preset("krar_bowl", mix=0.54),
        ),
    ]


def find_factory_hybrid_patch(patch_id: str) -> Optional[ApolloInstrumentPatchV1]:
    needle = str(patch_id or "").strip().lower()
    if not needle:
        return None
    for patch in get_factory_hybrid_patches():
        if patch.id.lower() == needle:
            return patch.model_copy(deep=True)
    return None


# ==============================================================================
# Persistence (~/.apollo/instruments/*.apollo_inst & ~/.apollo/instrument_catalog.json)
# ==============================================================================

def get_default_instruments_dir() -> Path:
    return Path.home() / ".apollo" / "instruments"


def get_default_catalog_file() -> Path:
    return Path.home() / ".apollo" / "instrument_catalog.json"


def _atomic_write_json(path: Path, payload: dict[str, Any]) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    fd, tmp_name = tempfile.mkstemp(prefix=f".{path.name}.", suffix=".tmp", dir=str(path.parent))
    try:
        with os.fdopen(fd, "w", encoding="utf-8", newline="\n") as fh:
            json.dump(payload, fh, indent=2, ensure_ascii=True)
            fh.write("\n")
        os.replace(tmp_name, path)
    except Exception:
        try:
            os.unlink(tmp_name)
        except OSError:
            pass
        raise


def save_instrument_patch(
    patch: ApolloInstrumentPatchV1,
    instruments_dir: Optional[Path] = None,
    *,
    register_catalog: bool = True,
    catalog_file: Optional[Path] = None,
) -> Path:
    """Validate and atomically save a .apollo_inst patch to disk, optionally indexing in catalog.v1."""
    validated = ApolloInstrumentPatchV1.model_validate(patch.model_dump(exclude_none=True))
    target_dir = instruments_dir or get_default_instruments_dir()
    slug = slugify_instrument_name(validated.id.split(":", 1)[-1])
    out_path = target_dir / f"{slug}{PATCH_EXTENSION}"
    _atomic_write_json(out_path, validated.model_dump(exclude_none=True))
    if register_catalog:
        register_patch_in_catalog(validated, out_path, catalog_file=catalog_file)
    return out_path


def load_instrument_patch(path: Path) -> ApolloInstrumentPatchV1:
    raw = json.loads(Path(path).read_text(encoding="utf-8"))
    return ApolloInstrumentPatchV1.model_validate(raw)


def list_user_instrument_patches(instruments_dir: Optional[Path] = None) -> list[ApolloInstrumentPatchV1]:
    target_dir = instruments_dir or get_default_instruments_dir()
    if not target_dir.is_dir():
        return []
    patches: list[ApolloInstrumentPatchV1] = []
    for entry in sorted(target_dir.glob(f"*{PATCH_EXTENSION}")):
        try:
            patches.append(load_instrument_patch(entry))
        except Exception:
            continue
    return patches


def resolve_instrument_patch(
    patch_id: str,
    instruments_dir: Optional[Path] = None,
) -> Optional[ApolloInstrumentPatchV1]:
    """Resolve user patch on disk first (allowing user overrides), then built-in factory archetypes."""
    needle = str(patch_id or "").strip().lower()
    if not needle:
        return None
    for user_patch in list_user_instrument_patches(instruments_dir=instruments_dir):
        if user_patch.id.lower() == needle:
            return user_patch
    return find_factory_hybrid_patch(needle)


def register_patch_in_catalog(
    patch: ApolloInstrumentPatchV1,
    patch_path: Path,
    *,
    catalog_file: Optional[Path] = None,
) -> Path:
    """Upsert a .apollo_inst entry cleanly into ~/.apollo/instrument_catalog.json (catalog.v1)."""
    cat_path = catalog_file or get_default_catalog_file()
    data: dict[str, Any]
    if cat_path.is_file():
        try:
            loaded = json.loads(cat_path.read_text(encoding="utf-8"))
            data = loaded if isinstance(loaded, dict) else {}
        except Exception:
            data = {}
    else:
        data = {}

    data.setdefault("format", "apollo_catalog_v1")
    data.setdefault("schema_version", 1)
    data.setdefault("sources", [])
    data.setdefault("overrides", {})
    items = data.get("items")
    if not isinstance(items, list):
        items = []
        data["items"] = items

    tags = list(dict.fromkeys([*patch.tags, "apollo_inst", "hybrid"]))
    entry: dict[str, Any] = {
        "id": patch.id,
        "display_name": patch.display_name,
        "family": patch.family,
        "canonical_role": patch.canonical_role,
        "pack_name": "Apollo User Instruments" if patch.id.startswith("user_inst:") else "Apollo Hybrid Studio",
        "source_type": "apollo_inst",
        "path": str(patch_path),
        "pinned_role": "",
        "favorite": False,
        "user_edited": patch.id.startswith("user_inst:"),
        "tags": tags,
    }

    replaced = False
    for idx, existing in enumerate(items):
        if isinstance(existing, dict) and str(existing.get("id", "")).lower() == patch.id.lower():
            entry["favorite"] = bool(existing.get("favorite", False))
            entry["pinned_role"] = str(existing.get("pinned_role", ""))
            items[idx] = entry
            replaced = True
            break
    if not replaced:
        items.append(entry)

    _atomic_write_json(cat_path, data)
    return cat_path


# ==============================================================================
# Producer Agent Safe Builders (create / tweak .apollo_inst by JSON tool call)
# ==============================================================================

def build_patch_from_agent_params(params: dict[str, Any]) -> ApolloInstrumentPatchV1:
    """Create a validated user_inst:* patch from Producer Agent parameters (optionally starting from a factory template)."""
    base_id = str(params.get("base_template") or params.get("template_id") or "").strip()
    base = find_factory_hybrid_patch(base_id) if base_id else None

    raw_name = str(params.get("display_name") or params.get("name") or (base.display_name if base else "Custom Hybrid Instrument")).strip()
    display_name = raw_name[:80] if raw_name else "Custom Hybrid Instrument"
    slug = slugify_instrument_name(str(params.get("slug") or display_name))
    patch_id = f"user_inst:{slug}"

    if base is not None:
        patch = base.model_copy(deep=True)
        patch.id = patch_id
        patch.display_name = display_name
        patch.author = str(params.get("author") or "Apollo Producer Agent")[:64]
    else:
        family = str(params.get("family") or "Keys")
        if family not in ("Keys", "Strings", "Guitar", "Bass", "Brass", "Lead", "Pad", "Drums", "World", "FX"):
            family = "Keys"
        canonical_role = str(params.get("canonical_role") or params.get("role") or family.lower()).strip()[:48] or "keys"
        raw_layers = params.get("layers")
        layers: list[HybridLayerV1] = []
        if isinstance(raw_layers, list) and raw_layers:
            for idx, item in enumerate(raw_layers[:4]):
                if not isinstance(item, dict):
                    continue
                layers.append(
                    HybridLayerV1(
                        id=str(item.get("id") or f"layer_{idx + 1}")[:32],
                        name=str(item.get("name") or f"Layer {idx + 1}")[:64],
                        enabled=bool(item.get("enabled", True)),
                        solo=bool(item.get("solo", False)),
                        source_kind="sf2_gm" if item.get("source_kind") == "sf2_gm" else "apollo_synth",
                        preset_id=str(item.get("preset_id") or "studio:rhodes_mk1")[:64],
                        sf2_bank=int(_clamp(float(item.get("sf2_bank", 0)), 0, 128)),
                        sf2_program=int(_clamp(float(item.get("sf2_program", 0)), 0, 127)),
                        level_db=_clamp(float(item.get("level_db", 0.0)), -36.0, 12.0),
                        pan=_clamp(float(item.get("pan", 0.0)), -1.0, 1.0),
                        transpose_semi=int(_clamp(float(item.get("transpose_semi", 0)), -36, 36)),
                        detune_cents=_clamp(float(item.get("detune_cents", 0.0)), -100.0, 100.0),
                        low_note=int(_clamp(float(item.get("low_note", 0)), 0, 127)),
                        high_note=int(_clamp(float(item.get("high_note", 127)), 0, 127)),
                        low_vel=int(_clamp(float(item.get("low_vel", 1)), 1, 127)),
                        high_vel=int(_clamp(float(item.get("high_vel", 127)), 1, 127)),
                        vel_crossfade=int(_clamp(float(item.get("vel_crossfade", 12)), 0, 64)),
                        filter_cutoff_hz=_clamp(float(item.get("filter_cutoff_hz", 14000.0)), 80.0, 20000.0),
                        filter_resonance=_clamp(float(item.get("filter_resonance", 0.12)), 0.0, 0.95),
                    )
                )
        if not layers:
            layers = [
                HybridLayerV1(
                    id="layer_1",
                    name="Primary Synth Layer",
                    source_kind="apollo_synth",
                    preset_id="studio:rhodes_mk1",
                )
            ]
        patch = ApolloInstrumentPatchV1(
            id=patch_id,
            display_name=display_name,
            family=family,  # type: ignore[arg-type]
            canonical_role=canonical_role,
            author=str(params.get("author") or "Apollo Producer Agent")[:64],
            description=str(params.get("description") or "")[:240],
            fallback_gm_program=int(_clamp(float(params.get("fallback_gm_program", 0)), 0, 127)),
            layers=layers,
        )

    return tweak_patch_with_agent_params(patch, params)


def tweak_patch_with_agent_params(
    patch: ApolloInstrumentPatchV1,
    params: dict[str, Any],
) -> ApolloInstrumentPatchV1:
    """Apply bounded articulation, body resonator, and layer tweaks to an existing patch."""
    updated = patch.model_copy(deep=True)

    if "description" in params and isinstance(params["description"], str):
        updated.description = params["description"][:240]
    if "master_gain_db" in params and isinstance(params["master_gain_db"], (int, float)):
        updated.master_gain_db = _clamp(params["master_gain_db"], -24.0, 12.0)

    art = params.get("articulation")
    if isinstance(art, dict):
        if art.get("legato_mode") in ("poly", "mono", "legato"):
            updated.articulation.legato_mode = art["legato_mode"]
        if isinstance(art.get("portamento_ms"), (int, float)):
            updated.articulation.portamento_ms = _clamp(art["portamento_ms"], 0.0, 1000.0)
        if isinstance(art.get("retrigger_on_legato"), bool):
            updated.articulation.retrigger_on_legato = art["retrigger_on_legato"]
        if isinstance(art.get("vibrato_rate_hz"), (int, float)):
            updated.articulation.vibrato_rate_hz = _clamp(art["vibrato_rate_hz"], 0.2, 12.0)
        if isinstance(art.get("vibrato_depth_cents"), (int, float)):
            updated.articulation.vibrato_depth_cents = _clamp(art["vibrato_depth_cents"], 0.0, 100.0)
        if isinstance(art.get("vibrato_delay_ms"), (int, float)):
            updated.articulation.vibrato_delay_ms = _clamp(art["vibrato_delay_ms"], 0.0, 2000.0)
        if isinstance(art.get("vibrato_mod_wheel_depth_cents"), (int, float)):
            updated.articulation.vibrato_mod_wheel_depth_cents = _clamp(art["vibrato_mod_wheel_depth_cents"], 0.0, 120.0)
        if art.get("release_noise_type") in ("off", "piano_damper", "fret_lift", "key_click", "woodwind_pad", "bow_air"):
            updated.articulation.release_noise_type = art["release_noise_type"]
        if isinstance(art.get("release_noise_level"), (int, float)):
            updated.articulation.release_noise_level = _clamp(art["release_noise_level"], 0.0, 1.0)
        if isinstance(art.get("release_noise_tone"), (int, float)):
            updated.articulation.release_noise_tone = _clamp(art["release_noise_tone"], 0.0, 1.0)
        if isinstance(art.get("round_robin_depth"), (int, float)):
            updated.articulation.round_robin_depth = _clamp(art["round_robin_depth"], 0.0, 1.0)
        if isinstance(art.get("round_robin_pitch_cents"), (int, float)):
            updated.articulation.round_robin_pitch_cents = _clamp(art["round_robin_pitch_cents"], 0.0, 15.0)
        if isinstance(art.get("round_robin_brightness_pct"), (int, float)):
            updated.articulation.round_robin_brightness_pct = _clamp(art["round_robin_brightness_pct"], 0.0, 25.0)
        if isinstance(art.get("round_robin_level_db"), (int, float)):
            updated.articulation.round_robin_level_db = _clamp(art["round_robin_level_db"], 0.0, 2.5)

    body = params.get("body_resonator")
    if isinstance(body, dict):
        preset = body.get("preset")
        if preset in VALID_BODY_PRESETS:
            mix = float(body.get("mix", updated.body_resonator.mix or 0.42))
            updated.body_resonator = BodyResonatorSpecV1.from_preset(preset, mix=mix)
        if isinstance(body.get("mix"), (int, float)):
            updated.body_resonator.mix = _clamp(body["mix"], 0.0, 1.0)
        for field_name, lo, hi in (
            ("band1_hz", 60.0, 1200.0),
            ("band1_q", 0.5, 12.0),
            ("band1_db", -12.0, 12.0),
            ("band2_hz", 200.0, 4000.0),
            ("band2_q", 0.5, 12.0),
            ("band2_db", -12.0, 12.0),
            ("band3_hz", 800.0, 10000.0),
            ("band3_q", 0.5, 12.0),
            ("band3_db", -12.0, 12.0),
        ):
            val = body.get(field_name)
            if isinstance(val, (int, float)):
                setattr(updated.body_resonator, field_name, _clamp(val, lo, hi))

    layer_tweaks = params.get("layer_tweaks")
    if isinstance(layer_tweaks, list):
        for tweak in layer_tweaks:
            if not isinstance(tweak, dict):
                continue
            idx = int(tweak.get("layer_index", 0))
            if idx < 0 or idx >= len(updated.layers):
                continue
            layer = updated.layers[idx]
            if isinstance(tweak.get("enabled"), bool):
                layer.enabled = tweak["enabled"]
            if isinstance(tweak.get("level_db"), (int, float)):
                layer.level_db = _clamp(tweak["level_db"], -36.0, 12.0)
            if isinstance(tweak.get("pan"), (int, float)):
                layer.pan = _clamp(tweak["pan"], -1.0, 1.0)
            if isinstance(tweak.get("detune_cents"), (int, float)):
                layer.detune_cents = _clamp(tweak["detune_cents"], -100.0, 100.0)
            if isinstance(tweak.get("filter_cutoff_hz"), (int, float)):
                layer.filter_cutoff_hz = _clamp(tweak["filter_cutoff_hz"], 80.0, 20000.0)
            if isinstance(tweak.get("filter_resonance"), (int, float)):
                layer.filter_resonance = _clamp(tweak["filter_resonance"], 0.0, 0.95)
            if isinstance(tweak.get("low_note"), (int, float)):
                layer.low_note = int(_clamp(tweak["low_note"], 0, 127))
            if isinstance(tweak.get("high_note"), (int, float)):
                layer.high_note = int(_clamp(tweak["high_note"], 0, 127))
            if isinstance(tweak.get("low_vel"), (int, float)):
                layer.low_vel = int(_clamp(tweak["low_vel"], 1, 127))
            if isinstance(tweak.get("high_vel"), (int, float)):
                layer.high_vel = int(_clamp(tweak["high_vel"], 1, 127))
            if layer.low_note > layer.high_note:
                layer.low_note, layer.high_note = layer.high_note, layer.low_note
            if layer.low_vel > layer.high_vel:
                layer.low_vel, layer.high_vel = layer.high_vel, layer.low_vel

    return ApolloInstrumentPatchV1.model_validate(updated.model_dump(exclude_none=True))
