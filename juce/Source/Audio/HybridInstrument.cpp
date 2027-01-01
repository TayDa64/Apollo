/*
  ==============================================================================

    HybridInstrument.cpp

    Implementation of Apollo's Grand Hybrid Multi-Layer Instrument Engine
    (.apollo_inst / apollo_instrument_v1).
    Pure ASCII C++17 (MSVC-safe).

  ==============================================================================
*/

#include "HybridInstrument.h"

#include <algorithm>
#include <cmath>

namespace mmg
{

namespace
{
    constexpr float kPi = 3.14159265358979323846f;
    constexpr float kTwoPi = 6.28318530717958647692f;

    // Balanced zero-mean 8-step round-robin table for organic micro-variation
    constexpr std::array<float, 8> kRoundRobinPitchTable  { -0.85f,  0.62f, -0.35f,  0.95f, -0.68f,  0.28f, -0.92f,  0.95f };
    constexpr std::array<float, 8> kRoundRobinBrightTable {  0.55f, -0.78f,  0.90f, -0.42f,  0.72f, -0.88f,  0.30f, -0.39f };
    constexpr std::array<float, 8> kRoundRobinLevelTable  { -0.40f,  0.75f, -0.82f,  0.35f,  0.68f, -0.60f,  0.48f, -0.44f };

    inline float dbToGainSafe(float db) noexcept
    {
        if (!std::isfinite(db))
            return 1.0f;
        return std::pow(10.0f, juce::jlimit(-48.0f, 18.0f, db) * 0.05f);
    }

    inline float clampFinite(float v, float lo, float hi, float fallback) noexcept
    {
        return std::isfinite(v) ? juce::jlimit(lo, hi, v) : fallback;
    }

    // Fallback ApolloAnalogSynth preset when a patch requests an SF2 GM program
    // without a loaded shared FluidR3_GM.sf2 (e.g. headless unit tests).
    juce::String fallbackSynthPresetForGmProgram(int gmProgram)
    {
        if (gmProgram >= 0 && gmProgram <= 3)   return "studio:rhodes_mk1";
        if (gmProgram >= 4 && gmProgram <= 7)   return "studio:rhodes_mk1";
        if (gmProgram >= 8 && gmProgram <= 15)  return "studio:crystal_dx_bell";
        if (gmProgram >= 24 && gmProgram <= 31) return "studio:acoustic_guitar";
        if (gmProgram >= 32 && gmProgram <= 39) return "studio:upright_acoustic_bass";
        if (gmProgram >= 40 && gmProgram <= 55) return "studio:warm_string_ensemble";
        if (gmProgram >= 56 && gmProgram <= 71) return "studio:section_brass_horns";
        if (gmProgram >= 72 && gmProgram <= 79) return "studio:airy_flute_washint";
        if (gmProgram >= 80 && gmProgram <= 87) return "analog:g_funk_lead";
        if (gmProgram >= 104 && gmProgram <= 111) return "studio:ethiopian_krar";
        return "studio:rhodes_mk1";
    }
}

//==============================================================================
// HybridLayerSpec
//==============================================================================
void HybridLayerSpec::clampToValidBounds() noexcept
{
    if (id.trim().isEmpty())
        id = "layer_1";
    if (name.trim().isEmpty())
        name = "Layer";
    if (presetId.trim().isEmpty())
        presetId = "studio:rhodes_mk1";

    sf2Bank        = juce::jlimit(0, 128, sf2Bank);
    sf2Program     = juce::jlimit(0, 127, sf2Program);
    levelDb        = clampFinite(levelDb, -36.0f, 12.0f, 0.0f);
    pan            = clampFinite(pan, -1.0f, 1.0f, 0.0f);
    transposeSemi  = juce::jlimit(-36, 36, transposeSemi);
    detuneCents    = clampFinite(detuneCents, -100.0f, 100.0f, 0.0f);

    lowNote        = juce::jlimit(0, 127, lowNote);
    highNote       = juce::jlimit(0, 127, highNote);
    if (lowNote > highNote)
        std::swap(lowNote, highNote);

    lowVel         = juce::jlimit(1, 127, lowVel);
    highVel        = juce::jlimit(1, 127, highVel);
    if (lowVel > highVel)
        std::swap(lowVel, highVel);

    velCrossfade   = juce::jlimit(0, 64, velCrossfade);
    filterCutoffHz = clampFinite(filterCutoffHz, 80.0f, 20000.0f, 18000.0f);
    filterResonance = clampFinite(filterResonance, 0.0f, 0.95f, 0.10f);

    macros.tone      = clampFinite(macros.tone, 0.0f, 1.0f, 0.5f);
    macros.resonance = clampFinite(macros.resonance, 0.0f, 1.0f, 0.5f);
    macros.drive     = clampFinite(macros.drive, 0.0f, 1.0f, 0.5f);
    macros.attack    = clampFinite(macros.attack, 0.0f, 1.0f, 0.5f);
    macros.release   = clampFinite(macros.release, 0.0f, 1.0f, 0.5f);
    macros.glide     = clampFinite(macros.glide, 0.0f, 1.0f, 0.0f);
    macros.breath    = clampFinite(macros.breath, 0.0f, 1.0f, 0.5f);
    macros.space     = clampFinite(macros.space, 0.0f, 1.0f, 0.35f);
}

juce::var HybridLayerSpec::toJsonVar() const
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty("id", id);
    obj->setProperty("name", name);
    obj->setProperty("enabled", enabled);
    obj->setProperty("solo", solo);
    obj->setProperty("source_kind", HybridInstrumentPatch::sourceKindToString(sourceKind));
    obj->setProperty("preset_id", presetId);
    obj->setProperty("sf2_bank", sf2Bank);
    obj->setProperty("sf2_program", sf2Program);
    obj->setProperty("level_db", static_cast<double>(levelDb));
    obj->setProperty("pan", static_cast<double>(pan));
    obj->setProperty("transpose_semi", transposeSemi);
    obj->setProperty("detune_cents", static_cast<double>(detuneCents));
    obj->setProperty("low_note", lowNote);
    obj->setProperty("high_note", highNote);
    obj->setProperty("low_vel", lowVel);
    obj->setProperty("high_vel", highVel);
    obj->setProperty("vel_crossfade", velCrossfade);
    obj->setProperty("filter_cutoff_hz", static_cast<double>(filterCutoffHz));
    obj->setProperty("filter_resonance", static_cast<double>(filterResonance));

    if (hasMacros)
    {
        auto* mObj = new juce::DynamicObject();
        mObj->setProperty("tone", static_cast<double>(macros.tone));
        mObj->setProperty("resonance", static_cast<double>(macros.resonance));
        mObj->setProperty("drive", static_cast<double>(macros.drive));
        mObj->setProperty("attack", static_cast<double>(macros.attack));
        mObj->setProperty("release", static_cast<double>(macros.release));
        mObj->setProperty("glide", static_cast<double>(macros.glide));
        mObj->setProperty("breath", static_cast<double>(macros.breath));
        mObj->setProperty("space", static_cast<double>(macros.space));
        obj->setProperty("macros", juce::var(mObj));
    }

    if (deepParamsJson.trim().isNotEmpty())
    {
        const auto parsedDeep = juce::JSON::parse(deepParamsJson);
        if (parsedDeep.isObject())
            obj->setProperty("deep_params", parsedDeep);
    }

    return juce::var(obj);
}

HybridLayerSpec HybridLayerSpec::fromJsonVar(const juce::var& v, int fallbackIndex)
{
    HybridLayerSpec s;
    s.id = "layer_" + juce::String(fallbackIndex + 1);
    s.name = "Layer " + juce::String(fallbackIndex + 1);

    if (auto* obj = v.getDynamicObject())
    {
        if (obj->hasProperty("id"))               s.id = obj->getProperty("id").toString();
        if (obj->hasProperty("name"))             s.name = obj->getProperty("name").toString();
        if (obj->hasProperty("enabled"))          s.enabled = static_cast<bool>(obj->getProperty("enabled"));
        if (obj->hasProperty("solo"))             s.solo = static_cast<bool>(obj->getProperty("solo"));
        if (obj->hasProperty("source_kind"))      s.sourceKind = HybridInstrumentPatch::sourceKindFromString(obj->getProperty("source_kind").toString());
        if (obj->hasProperty("preset_id"))        s.presetId = obj->getProperty("preset_id").toString();
        if (obj->hasProperty("sf2_bank"))         s.sf2Bank = static_cast<int>(obj->getProperty("sf2_bank"));
        if (obj->hasProperty("sf2_program"))      s.sf2Program = static_cast<int>(obj->getProperty("sf2_program"));
        if (obj->hasProperty("level_db"))         s.levelDb = static_cast<float>(static_cast<double>(obj->getProperty("level_db")));
        if (obj->hasProperty("pan"))              s.pan = static_cast<float>(static_cast<double>(obj->getProperty("pan")));
        if (obj->hasProperty("transpose_semi"))   s.transposeSemi = static_cast<int>(obj->getProperty("transpose_semi"));
        if (obj->hasProperty("detune_cents"))     s.detuneCents = static_cast<float>(static_cast<double>(obj->getProperty("detune_cents")));
        if (obj->hasProperty("low_note"))         s.lowNote = static_cast<int>(obj->getProperty("low_note"));
        if (obj->hasProperty("high_note"))        s.highNote = static_cast<int>(obj->getProperty("high_note"));
        if (obj->hasProperty("low_vel"))          s.lowVel = static_cast<int>(obj->getProperty("low_vel"));
        if (obj->hasProperty("high_vel"))         s.highVel = static_cast<int>(obj->getProperty("high_vel"));
        if (obj->hasProperty("vel_crossfade"))    s.velCrossfade = static_cast<int>(obj->getProperty("vel_crossfade"));
        if (obj->hasProperty("filter_cutoff_hz")) s.filterCutoffHz = static_cast<float>(static_cast<double>(obj->getProperty("filter_cutoff_hz")));
        if (obj->hasProperty("filter_resonance")) s.filterResonance = static_cast<float>(static_cast<double>(obj->getProperty("filter_resonance")));

        if (auto* mObj = obj->getProperty("macros").getDynamicObject())
        {
            s.hasMacros = true;
            if (mObj->hasProperty("tone"))      s.macros.tone = static_cast<float>(static_cast<double>(mObj->getProperty("tone")));
            if (mObj->hasProperty("resonance")) s.macros.resonance = static_cast<float>(static_cast<double>(mObj->getProperty("resonance")));
            if (mObj->hasProperty("drive"))     s.macros.drive = static_cast<float>(static_cast<double>(mObj->getProperty("drive")));
            if (mObj->hasProperty("attack"))    s.macros.attack = static_cast<float>(static_cast<double>(mObj->getProperty("attack")));
            if (mObj->hasProperty("release"))   s.macros.release = static_cast<float>(static_cast<double>(mObj->getProperty("release")));
            if (mObj->hasProperty("glide"))     s.macros.glide = static_cast<float>(static_cast<double>(mObj->getProperty("glide")));
            if (mObj->hasProperty("breath"))    s.macros.breath = static_cast<float>(static_cast<double>(mObj->getProperty("breath")));
            if (mObj->hasProperty("space"))     s.macros.space = static_cast<float>(static_cast<double>(mObj->getProperty("space")));
        }

        if (obj->hasProperty("deep_params") && obj->getProperty("deep_params").isObject())
            s.deepParamsJson = juce::JSON::toString(obj->getProperty("deep_params"), true);
    }

    s.clampToValidBounds();
    return s;
}

//==============================================================================
// ArticulationSpec
//==============================================================================
void ArticulationSpec::clampToValidBounds() noexcept
{
    portamentoMs              = clampFinite(portamentoMs, 0.0f, 1000.0f, 0.0f);
    vibratoRateHz             = clampFinite(vibratoRateHz, 0.2f, 12.0f, 5.2f);
    vibratoDepthCents         = clampFinite(vibratoDepthCents, 0.0f, 100.0f, 0.0f);
    vibratoDelayMs            = clampFinite(vibratoDelayMs, 0.0f, 2000.0f, 260.0f);
    vibratoModWheelDepthCents = clampFinite(vibratoModWheelDepthCents, 0.0f, 120.0f, 28.0f);
    releaseNoiseLevel         = clampFinite(releaseNoiseLevel, 0.0f, 1.0f, 0.0f);
    releaseNoiseTone          = clampFinite(releaseNoiseTone, 0.0f, 1.0f, 0.5f);
    roundRobinDepth           = clampFinite(roundRobinDepth, 0.0f, 1.0f, 0.35f);
    roundRobinPitchCents      = clampFinite(roundRobinPitchCents, 0.0f, 15.0f, 3.5f);
    roundRobinBrightnessPct   = clampFinite(roundRobinBrightnessPct, 0.0f, 25.0f, 8.0f);
    roundRobinLevelDb         = clampFinite(roundRobinLevelDb, 0.0f, 2.5f, 0.6f);
}

juce::var ArticulationSpec::toJsonVar() const
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty("legato_mode", HybridInstrumentPatch::legatoModeToString(legatoMode));
    obj->setProperty("portamento_ms", static_cast<double>(portamentoMs));
    obj->setProperty("retrigger_on_legato", retriggerOnLegato);
    obj->setProperty("vibrato_rate_hz", static_cast<double>(vibratoRateHz));
    obj->setProperty("vibrato_depth_cents", static_cast<double>(vibratoDepthCents));
    obj->setProperty("vibrato_delay_ms", static_cast<double>(vibratoDelayMs));
    obj->setProperty("vibrato_mod_wheel_depth_cents", static_cast<double>(vibratoModWheelDepthCents));
    obj->setProperty("release_noise_type", HybridInstrumentPatch::releaseNoiseTypeToString(releaseNoiseType));
    obj->setProperty("release_noise_level", static_cast<double>(releaseNoiseLevel));
    obj->setProperty("release_noise_tone", static_cast<double>(releaseNoiseTone));
    obj->setProperty("round_robin_depth", static_cast<double>(roundRobinDepth));
    obj->setProperty("round_robin_pitch_cents", static_cast<double>(roundRobinPitchCents));
    obj->setProperty("round_robin_brightness_pct", static_cast<double>(roundRobinBrightnessPct));
    obj->setProperty("round_robin_level_db", static_cast<double>(roundRobinLevelDb));
    return juce::var(obj);
}

ArticulationSpec ArticulationSpec::fromJsonVar(const juce::var& v)
{
    ArticulationSpec a;
    if (auto* obj = v.getDynamicObject())
    {
        if (obj->hasProperty("legato_mode"))                   a.legatoMode = HybridInstrumentPatch::legatoModeFromString(obj->getProperty("legato_mode").toString());
        if (obj->hasProperty("portamento_ms"))                 a.portamentoMs = static_cast<float>(static_cast<double>(obj->getProperty("portamento_ms")));
        if (obj->hasProperty("retrigger_on_legato"))           a.retriggerOnLegato = static_cast<bool>(obj->getProperty("retrigger_on_legato"));
        if (obj->hasProperty("vibrato_rate_hz"))               a.vibratoRateHz = static_cast<float>(static_cast<double>(obj->getProperty("vibrato_rate_hz")));
        if (obj->hasProperty("vibrato_depth_cents"))           a.vibratoDepthCents = static_cast<float>(static_cast<double>(obj->getProperty("vibrato_depth_cents")));
        if (obj->hasProperty("vibrato_delay_ms"))              a.vibratoDelayMs = static_cast<float>(static_cast<double>(obj->getProperty("vibrato_delay_ms")));
        if (obj->hasProperty("vibrato_mod_wheel_depth_cents")) a.vibratoModWheelDepthCents = static_cast<float>(static_cast<double>(obj->getProperty("vibrato_mod_wheel_depth_cents")));
        if (obj->hasProperty("release_noise_type"))            a.releaseNoiseType = HybridInstrumentPatch::releaseNoiseTypeFromString(obj->getProperty("release_noise_type").toString());
        if (obj->hasProperty("release_noise_level"))           a.releaseNoiseLevel = static_cast<float>(static_cast<double>(obj->getProperty("release_noise_level")));
        if (obj->hasProperty("release_noise_tone"))            a.releaseNoiseTone = static_cast<float>(static_cast<double>(obj->getProperty("release_noise_tone")));
        if (obj->hasProperty("round_robin_depth"))             a.roundRobinDepth = static_cast<float>(static_cast<double>(obj->getProperty("round_robin_depth")));
        if (obj->hasProperty("round_robin_pitch_cents"))       a.roundRobinPitchCents = static_cast<float>(static_cast<double>(obj->getProperty("round_robin_pitch_cents")));
        if (obj->hasProperty("round_robin_brightness_pct"))    a.roundRobinBrightnessPct = static_cast<float>(static_cast<double>(obj->getProperty("round_robin_brightness_pct")));
        if (obj->hasProperty("round_robin_level_db"))          a.roundRobinLevelDb = static_cast<float>(static_cast<double>(obj->getProperty("round_robin_level_db")));
    }
    a.clampToValidBounds();
    return a;
}

//==============================================================================
// BodyResonatorSpec
//==============================================================================
BodyResonatorSpec BodyResonatorSpec::fromPreset(BodyResonatorPreset p, float mixValue) noexcept
{
    BodyResonatorSpec b;
    b.preset = p;
    b.mix = (p == BodyResonatorPreset::Off) ? 0.0f : clampFinite(mixValue, 0.0f, 1.0f, 0.45f);

    switch (p)
    {
        case BodyResonatorPreset::ConcertSoundboard:
            b.band1Hz = 135.0f; b.band1Q = 2.0f; b.band1Db = 3.2f;
            b.band2Hz = 520.0f; b.band2Q = 2.4f; b.band2Db = 2.1f;
            b.band3Hz = 2650.0f; b.band3Q = 1.9f; b.band3Db = 1.8f;
            break;
        case BodyResonatorPreset::WoodenGuitar:
            b.band1Hz = 110.0f; b.band1Q = 3.6f; b.band1Db = 4.5f;
            b.band2Hz = 430.0f; b.band2Q = 2.8f; b.band2Db = 2.6f;
            b.band3Hz = 2150.0f; b.band3Q = 2.2f; b.band3Db = 1.5f;
            break;
        case BodyResonatorPreset::WoodenBass:
            b.band1Hz = 86.0f; b.band1Q = 3.0f; b.band1Db = 4.8f;
            b.band2Hz = 290.0f; b.band2Q = 2.5f; b.band2Db = 2.4f;
            b.band3Hz = 1450.0f; b.band3Q = 1.8f; b.band3Db = -1.5f;
            break;
        case BodyResonatorPreset::BrassBell:
            b.band1Hz = 260.0f; b.band1Q = 2.1f; b.band1Db = 1.8f;
            b.band2Hz = 980.0f; b.band2Q = 3.2f; b.band2Db = 3.8f;
            b.band3Hz = 2950.0f; b.band3Q = 2.6f; b.band3Db = 3.2f;
            break;
        case BodyResonatorPreset::TineCabinet:
            b.band1Hz = 165.0f; b.band1Q = 1.9f; b.band1Db = 2.6f;
            b.band2Hz = 740.0f; b.band2Q = 2.4f; b.band2Db = 2.8f;
            b.band3Hz = 3100.0f; b.band3Q = 2.1f; b.band3Db = 2.2f;
            break;
        case BodyResonatorPreset::ChamberHall:
            b.band1Hz = 195.0f; b.band1Q = 1.6f; b.band1Db = 2.0f;
            b.band2Hz = 860.0f; b.band2Q = 2.1f; b.band2Db = 2.4f;
            b.band3Hz = 3400.0f; b.band3Q = 1.7f; b.band3Db = 1.9f;
            break;
        case BodyResonatorPreset::KrarBowl:
            b.band1Hz = 148.0f; b.band1Q = 4.0f; b.band1Db = 4.2f;
            b.band2Hz = 620.0f; b.band2Q = 3.4f; b.band2Db = 3.4f;
            b.band3Hz = 2550.0f; b.band3Q = 2.8f; b.band3Db = 2.4f;
            break;
        case BodyResonatorPreset::Off:
        case BodyResonatorPreset::Custom:
        default:
            break;
    }

    b.clampToValidBounds();
    return b;
}

void BodyResonatorSpec::clampToValidBounds() noexcept
{
    mix     = clampFinite(mix, 0.0f, 1.0f, 0.0f);
    band1Hz = clampFinite(band1Hz, 60.0f, 1200.0f, 180.0f);
    band1Q  = clampFinite(band1Q, 0.5f, 12.0f, 2.2f);
    band1Db = clampFinite(band1Db, -12.0f, 12.0f, 0.0f);
    band2Hz = clampFinite(band2Hz, 200.0f, 4000.0f, 680.0f);
    band2Q  = clampFinite(band2Q, 0.5f, 12.0f, 2.6f);
    band2Db = clampFinite(band2Db, -12.0f, 12.0f, 0.0f);
    band3Hz = clampFinite(band3Hz, 800.0f, 10000.0f, 2400.0f);
    band3Q  = clampFinite(band3Q, 0.5f, 12.0f, 2.0f);
    band3Db = clampFinite(band3Db, -12.0f, 12.0f, 0.0f);
}

juce::var BodyResonatorSpec::toJsonVar() const
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty("preset", HybridInstrumentPatch::bodyPresetToString(preset));
    obj->setProperty("mix", static_cast<double>(mix));
    obj->setProperty("band1_hz", static_cast<double>(band1Hz));
    obj->setProperty("band1_q", static_cast<double>(band1Q));
    obj->setProperty("band1_db", static_cast<double>(band1Db));
    obj->setProperty("band2_hz", static_cast<double>(band2Hz));
    obj->setProperty("band2_q", static_cast<double>(band2Q));
    obj->setProperty("band2_db", static_cast<double>(band2Db));
    obj->setProperty("band3_hz", static_cast<double>(band3Hz));
    obj->setProperty("band3_q", static_cast<double>(band3Q));
    obj->setProperty("band3_db", static_cast<double>(band3Db));
    return juce::var(obj);
}

BodyResonatorSpec BodyResonatorSpec::fromJsonVar(const juce::var& v)
{
    BodyResonatorSpec b;
    if (auto* obj = v.getDynamicObject())
    {
        if (obj->hasProperty("preset"))
        {
            const auto p = HybridInstrumentPatch::bodyPresetFromString(obj->getProperty("preset").toString());
            const float m = obj->hasProperty("mix") ? static_cast<float>(static_cast<double>(obj->getProperty("mix"))) : 0.45f;
            b = fromPreset(p, m);
        }
        if (obj->hasProperty("mix"))      b.mix = static_cast<float>(static_cast<double>(obj->getProperty("mix")));
        if (obj->hasProperty("band1_hz")) b.band1Hz = static_cast<float>(static_cast<double>(obj->getProperty("band1_hz")));
        if (obj->hasProperty("band1_q"))  b.band1Q = static_cast<float>(static_cast<double>(obj->getProperty("band1_q")));
        if (obj->hasProperty("band1_db")) b.band1Db = static_cast<float>(static_cast<double>(obj->getProperty("band1_db")));
        if (obj->hasProperty("band2_hz")) b.band2Hz = static_cast<float>(static_cast<double>(obj->getProperty("band2_hz")));
        if (obj->hasProperty("band2_q"))  b.band2Q = static_cast<float>(static_cast<double>(obj->getProperty("band2_q")));
        if (obj->hasProperty("band2_db")) b.band2Db = static_cast<float>(static_cast<double>(obj->getProperty("band2_db")));
        if (obj->hasProperty("band3_hz")) b.band3Hz = static_cast<float>(static_cast<double>(obj->getProperty("band3_hz")));
        if (obj->hasProperty("band3_q"))  b.band3Q = static_cast<float>(static_cast<double>(obj->getProperty("band3_q")));
        if (obj->hasProperty("band3_db")) b.band3Db = static_cast<float>(static_cast<double>(obj->getProperty("band3_db")));
    }
    b.clampToValidBounds();
    return b;
}

//==============================================================================
// HybridInstrumentPatch
//==============================================================================
juce::String HybridInstrumentPatch::sourceKindToString(HybridSourceKind k)
{
    return k == HybridSourceKind::Sf2Gm ? "sf2_gm" : "apollo_synth";
}

HybridSourceKind HybridInstrumentPatch::sourceKindFromString(const juce::String& s)
{
    const auto norm = s.trim().toLowerCase();
    return (norm == "sf2_gm" || norm == "sf2") ? HybridSourceKind::Sf2Gm : HybridSourceKind::ApolloSynth;
}

juce::String HybridInstrumentPatch::legatoModeToString(LegatoMode m)
{
    switch (m)
    {
        case LegatoMode::Mono:   return "mono";
        case LegatoMode::Legato: return "legato";
        case LegatoMode::Poly:
        default:                 return "poly";
    }
}

LegatoMode HybridInstrumentPatch::legatoModeFromString(const juce::String& s)
{
    const auto norm = s.trim().toLowerCase();
    if (norm == "mono")   return LegatoMode::Mono;
    if (norm == "legato") return LegatoMode::Legato;
    return LegatoMode::Poly;
}

juce::String HybridInstrumentPatch::releaseNoiseTypeToString(ReleaseNoiseType t)
{
    switch (t)
    {
        case ReleaseNoiseType::PianoDamper: return "piano_damper";
        case ReleaseNoiseType::FretLift:    return "fret_lift";
        case ReleaseNoiseType::KeyClick:    return "key_click";
        case ReleaseNoiseType::WoodwindPad: return "woodwind_pad";
        case ReleaseNoiseType::BowAir:      return "bow_air";
        case ReleaseNoiseType::Off:
        default:                            return "off";
    }
}

ReleaseNoiseType HybridInstrumentPatch::releaseNoiseTypeFromString(const juce::String& s)
{
    const auto norm = s.trim().toLowerCase();
    if (norm == "piano_damper") return ReleaseNoiseType::PianoDamper;
    if (norm == "fret_lift")    return ReleaseNoiseType::FretLift;
    if (norm == "key_click")    return ReleaseNoiseType::KeyClick;
    if (norm == "woodwind_pad") return ReleaseNoiseType::WoodwindPad;
    if (norm == "bow_air")      return ReleaseNoiseType::BowAir;
    return ReleaseNoiseType::Off;
}

juce::String HybridInstrumentPatch::bodyPresetToString(BodyResonatorPreset p)
{
    switch (p)
    {
        case BodyResonatorPreset::ConcertSoundboard: return "concert_soundboard";
        case BodyResonatorPreset::WoodenGuitar:      return "wooden_guitar";
        case BodyResonatorPreset::WoodenBass:        return "wooden_bass";
        case BodyResonatorPreset::BrassBell:         return "brass_bell";
        case BodyResonatorPreset::TineCabinet:       return "tine_cabinet";
        case BodyResonatorPreset::ChamberHall:       return "chamber_hall";
        case BodyResonatorPreset::KrarBowl:          return "krar_bowl";
        case BodyResonatorPreset::Custom:            return "custom";
        case BodyResonatorPreset::Off:
        default:                                     return "off";
    }
}

BodyResonatorPreset HybridInstrumentPatch::bodyPresetFromString(const juce::String& s)
{
    const auto norm = s.trim().toLowerCase();
    if (norm == "concert_soundboard") return BodyResonatorPreset::ConcertSoundboard;
    if (norm == "wooden_guitar")      return BodyResonatorPreset::WoodenGuitar;
    if (norm == "wooden_bass")        return BodyResonatorPreset::WoodenBass;
    if (norm == "brass_bell")         return BodyResonatorPreset::BrassBell;
    if (norm == "tine_cabinet")       return BodyResonatorPreset::TineCabinet;
    if (norm == "chamber_hall")       return BodyResonatorPreset::ChamberHall;
    if (norm == "krar_bowl")          return BodyResonatorPreset::KrarBowl;
    if (norm == "custom")             return BodyResonatorPreset::Custom;
    return BodyResonatorPreset::Off;
}

juce::String HybridInstrumentPatch::slugify(const juce::String& rawName, const juce::String& fallback)
{
    juce::String out;
    bool prevUnderscore = true;
    for (int i = 0; i < rawName.length(); ++i)
    {
        const auto ch = static_cast<char>(juce::CharacterFunctions::toLowerCase(rawName[i]));
        if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9'))
        {
            out += ch;
            prevUnderscore = false;
        }
        else if (!prevUnderscore)
        {
            out += '_';
            prevUnderscore = true;
        }
    }
    out = out.trimCharactersAtEnd("_");
    if (out.isEmpty())
        out = fallback;
    return out.substring(0, 64);
}

bool HybridInstrumentPatch::isHybridInstrumentId(const juce::String& instrumentId)
{
    const auto lower = instrumentId.trim().toLowerCase();
    return lower.startsWith("hybrid:") || lower.startsWith("user_inst:");
}

void HybridInstrumentPatch::clampToValidBounds()
{
    if (!isHybridInstrumentId(id))
        id = "user_inst:" + slugify(displayName);
    if (displayName.trim().isEmpty())
        displayName = "Custom Hybrid Instrument";
    if (family.trim().isEmpty())
        family = "Keys";
    if (canonicalRole.trim().isEmpty())
        canonicalRole = "keys";
    if (author.trim().isEmpty())
        author = "LikuLabs";

    fallbackGmProgram = juce::jlimit(0, 127, fallbackGmProgram);
    masterGainDb = clampFinite(masterGainDb, -24.0f, 12.0f, 0.0f);

    if (layers.empty())
    {
        HybridLayerSpec def;
        def.id = "layer_1";
        def.name = "Primary Layer";
        def.sourceKind = HybridSourceKind::ApolloSynth;
        def.presetId = "studio:rhodes_mk1";
        layers.push_back(def);
    }
    if (static_cast<int>(layers.size()) > kMaxLayers)
        layers.resize(static_cast<size_t>(kMaxLayers));

    for (size_t i = 0; i < layers.size(); ++i)
    {
        if (layers[i].id.trim().isEmpty())
            layers[i].id = "layer_" + juce::String(static_cast<int>(i) + 1);
        layers[i].clampToValidBounds();
    }

    articulation.clampToValidBounds();
    bodyResonator.clampToValidBounds();
}

juce::var HybridInstrumentPatch::toJsonVar() const
{
    auto* root = new juce::DynamicObject();
    root->setProperty("schema_version", juce::String(kSchemaVersion));
    root->setProperty("id", id);
    root->setProperty("display_name", displayName);
    root->setProperty("family", family);
    root->setProperty("canonical_role", canonicalRole);
    root->setProperty("author", author);
    root->setProperty("description", description);

    juce::Array<juce::var> tagArr;
    for (const auto& t : tags)
        tagArr.add(t);
    root->setProperty("tags", tagArr);

    root->setProperty("fallback_gm_program", fallbackGmProgram);
    root->setProperty("master_gain_db", static_cast<double>(masterGainDb));

    juce::Array<juce::var> layerArr;
    for (const auto& l : layers)
        layerArr.add(l.toJsonVar());
    root->setProperty("layers", layerArr);

    root->setProperty("articulation", articulation.toJsonVar());
    root->setProperty("body_resonator", bodyResonator.toJsonVar());
    return juce::var(root);
}

juce::String HybridInstrumentPatch::toJsonString(bool pretty) const
{
    return juce::JSON::toString(toJsonVar(), !pretty);
}

std::optional<HybridInstrumentPatch> HybridInstrumentPatch::fromJsonVar(const juce::var& v)
{
    auto* root = v.getDynamicObject();
    if (root == nullptr)
        return std::nullopt;

    const auto sv = root->getProperty("schema_version").toString().trim();
    if (sv.isNotEmpty() && sv != kSchemaVersion)
        return std::nullopt;

    HybridInstrumentPatch p;
    if (root->hasProperty("id"))                  p.id = root->getProperty("id").toString().trim();
    if (root->hasProperty("display_name"))        p.displayName = root->getProperty("display_name").toString().trim();
    if (root->hasProperty("family"))              p.family = root->getProperty("family").toString().trim();
    if (root->hasProperty("canonical_role"))      p.canonicalRole = root->getProperty("canonical_role").toString().trim();
    if (root->hasProperty("author"))              p.author = root->getProperty("author").toString().trim();
    if (root->hasProperty("description"))         p.description = root->getProperty("description").toString();
    if (root->hasProperty("fallback_gm_program")) p.fallbackGmProgram = static_cast<int>(root->getProperty("fallback_gm_program"));
    if (root->hasProperty("master_gain_db"))      p.masterGainDb = static_cast<float>(static_cast<double>(root->getProperty("master_gain_db")));

    if (auto* tArr = root->getProperty("tags").getArray())
    {
        for (const auto& t : *tArr)
        {
            const auto ts = t.toString().trim();
            if (ts.isNotEmpty())
                p.tags.addIfNotAlreadyThere(ts);
        }
    }

    p.layers.clear();
    if (auto* lArr = root->getProperty("layers").getArray())
    {
        const int count = juce::jmin(kMaxLayers, lArr->size());
        for (int i = 0; i < count; ++i)
            p.layers.push_back(HybridLayerSpec::fromJsonVar(lArr->getReference(i), i));
    }

    if (root->hasProperty("articulation"))
        p.articulation = ArticulationSpec::fromJsonVar(root->getProperty("articulation"));
    if (root->hasProperty("body_resonator"))
        p.bodyResonator = BodyResonatorSpec::fromJsonVar(root->getProperty("body_resonator"));

    p.clampToValidBounds();
    return p;
}

std::optional<HybridInstrumentPatch> HybridInstrumentPatch::fromJsonString(const juce::String& jsonStr)
{
    if (jsonStr.trim().isEmpty())
        return std::nullopt;
    const auto parsed = juce::JSON::parse(jsonStr);
    if (parsed.isVoid())
        return std::nullopt;
    return fromJsonVar(parsed);
}

//==============================================================================
// 8 Built-In Core Acoustic & Studio Archetypes (1:1 parity with apollo_instrument.py)
//==============================================================================
std::vector<HybridInstrumentPatch> HybridInstrumentPatch::getBuiltInFactoryPatches()
{
    std::vector<HybridInstrumentPatch> bank;
    bank.reserve(8);

    // 1. Concert Grand Piano
    {
        HybridInstrumentPatch p;
        p.id = "hybrid:concert_grand_piano";
        p.displayName = "Concert Grand Piano";
        p.family = "Keys";
        p.canonicalRole = "piano";
        p.author = "LikuLabs";
        p.description = "FluidR3 Acoustic Grand layered with high-velocity FM hammer sheen, felt damper release noise, and soundboard resonance.";
        p.tags = { "piano", "grand", "acoustic", "keys", "classical", "rnb", "hybrid" };
        p.fallbackGmProgram = 0;
        p.masterGainDb = 0.0f;

        HybridLayerSpec l1;
        l1.id = "layer_1"; l1.name = "Acoustic Grand Core";
        l1.sourceKind = HybridSourceKind::Sf2Gm; l1.sf2Bank = 0; l1.sf2Program = 0;
        l1.levelDb = 0.0f; l1.pan = 0.0f; l1.lowNote = 21; l1.highNote = 108;
        l1.lowVel = 1; l1.highVel = 127; l1.velCrossfade = 0;
        l1.filterCutoffHz = 15500.0f; l1.filterResonance = 0.08f;

        HybridLayerSpec l2;
        l2.id = "layer_2"; l2.name = "Hammer Sparkle (High Vel)";
        l2.sourceKind = HybridSourceKind::ApolloSynth; l2.presetId = "studio:crystal_dx_bell";
        l2.levelDb = -16.5f; l2.pan = 0.08f; l2.lowNote = 48; l2.highNote = 108;
        l2.lowVel = 78; l2.highVel = 127; l2.velCrossfade = 24;
        l2.filterCutoffHz = 9200.0f; l2.filterResonance = 0.12f;
        l2.hasMacros = true;
        l2.macros = { 0.62f, 0.18f, 0.15f, 0.04f, 0.36f, 0.0f, 0.25f, 0.32f };

        p.layers = { l1, l2 };
        p.articulation.legatoMode = LegatoMode::Poly;
        p.articulation.vibratoRateHz = 4.8f;
        p.articulation.vibratoDepthCents = 0.0f;
        p.articulation.vibratoDelayMs = 400.0f;
        p.articulation.vibratoModWheelDepthCents = 12.0f;
        p.articulation.releaseNoiseType = ReleaseNoiseType::PianoDamper;
        p.articulation.releaseNoiseLevel = 0.16f;
        p.articulation.releaseNoiseTone = 0.42f;
        p.articulation.roundRobinDepth = 0.42f;
        p.articulation.roundRobinPitchCents = 2.2f;
        p.articulation.roundRobinBrightnessPct = 9.0f;
        p.articulation.roundRobinLevelDb = 0.55f;
        p.bodyResonator = BodyResonatorSpec::fromPreset(BodyResonatorPreset::ConcertSoundboard, 0.38f);
        p.clampToValidBounds();
        bank.push_back(std::move(p));
    }

    // 2. Rhodes Mk1 Stage
    {
        HybridInstrumentPatch p;
        p.id = "hybrid:rhodes_mk1_stage";
        p.displayName = "Rhodes Mk1 Stage";
        p.family = "Keys";
        p.canonicalRole = "rhodes";
        p.author = "LikuLabs";
        p.description = "4-Op FM tine bark blended with warm SF2 electric piano body, mechanical key-off click, and tine cabinet resonance.";
        p.tags = { "rhodes", "ep", "neo_soul", "rnb", "lofi", "jazz", "keys", "hybrid" };
        p.fallbackGmProgram = 4;
        p.masterGainDb = 0.0f;

        HybridLayerSpec l1;
        l1.id = "layer_1"; l1.name = "FM Suitcase Tine Core";
        l1.sourceKind = HybridSourceKind::ApolloSynth; l1.presetId = "studio:rhodes_mk1";
        l1.levelDb = -1.0f; l1.pan = -0.06f; l1.lowNote = 28; l1.highNote = 103;
        l1.filterCutoffHz = 12500.0f; l1.filterResonance = 0.14f;
        l1.hasMacros = true;
        l1.macros = { 0.58f, 0.22f, 0.34f, 0.05f, 0.48f, 0.0f, 0.38f, 0.40f };

        HybridLayerSpec l2;
        l2.id = "layer_2"; l2.name = "Warm Electric Body";
        l2.sourceKind = HybridSourceKind::Sf2Gm; l2.sf2Bank = 0; l2.sf2Program = 4;
        l2.levelDb = -5.5f; l2.pan = 0.06f; l2.lowNote = 28; l2.highNote = 103;
        l2.lowVel = 1; l2.highVel = 115; l2.velCrossfade = 18;
        l2.filterCutoffHz = 7800.0f; l2.filterResonance = 0.10f;

        p.layers = { l1, l2 };
        p.articulation.legatoMode = LegatoMode::Poly;
        p.articulation.vibratoRateHz = 4.4f;
        p.articulation.vibratoDepthCents = 4.5f;
        p.articulation.vibratoDelayMs = 320.0f;
        p.articulation.vibratoModWheelDepthCents = 24.0f;
        p.articulation.releaseNoiseType = ReleaseNoiseType::KeyClick;
        p.articulation.releaseNoiseLevel = 0.14f;
        p.articulation.releaseNoiseTone = 0.52f;
        p.articulation.roundRobinDepth = 0.40f;
        p.articulation.roundRobinPitchCents = 3.0f;
        p.articulation.roundRobinBrightnessPct = 10.0f;
        p.articulation.roundRobinLevelDb = 0.60f;
        p.bodyResonator = BodyResonatorSpec::fromPreset(BodyResonatorPreset::TineCabinet, 0.42f);
        p.clampToValidBounds();
        bank.push_back(std::move(p));
    }

    // 3. Bowed Chamber Strings
    {
        HybridInstrumentPatch p;
        p.id = "hybrid:bowed_chamber_strings";
        p.displayName = "Bowed Chamber Strings";
        p.family = "Strings";
        p.canonicalRole = "strings";
        p.author = "LikuLabs";
        p.description = "Formant-bowed ensemble fused with SF2 Strings, smooth legato glide, delayed expressive vibrato, and bow-air release.";
        p.tags = { "strings", "orchestral", "cinematic", "chamber", "legato", "vibrato", "hybrid" };
        p.fallbackGmProgram = 48;
        p.masterGainDb = -0.5f;

        HybridLayerSpec l1;
        l1.id = "layer_1"; l1.name = "SF2 String Ensemble";
        l1.sourceKind = HybridSourceKind::Sf2Gm; l1.sf2Bank = 0; l1.sf2Program = 48;
        l1.levelDb = -1.0f; l1.pan = -0.10f; l1.lowNote = 36; l1.highNote = 96;
        l1.velCrossfade = 16; l1.filterCutoffHz = 11800.0f; l1.filterResonance = 0.10f;

        HybridLayerSpec l2;
        l2.id = "layer_2"; l2.name = "Bowed Formant Rosin";
        l2.sourceKind = HybridSourceKind::ApolloSynth; l2.presetId = "studio:warm_string_ensemble";
        l2.levelDb = -4.5f; l2.pan = 0.10f; l2.detuneCents = 5.0f; l2.lowNote = 36; l2.highNote = 96;
        l2.velCrossfade = 16; l2.filterCutoffHz = 9600.0f; l2.filterResonance = 0.16f;
        l2.hasMacros = true;
        l2.macros = { 0.55f, 0.28f, 0.20f, 0.46f, 0.62f, 0.24f, 0.58f, 0.52f };

        p.layers = { l1, l2 };
        p.articulation.legatoMode = LegatoMode::Legato;
        p.articulation.portamentoMs = 85.0f;
        p.articulation.retriggerOnLegato = false;
        p.articulation.vibratoRateHz = 5.4f;
        p.articulation.vibratoDepthCents = 16.0f;
        p.articulation.vibratoDelayMs = 340.0f;
        p.articulation.vibratoModWheelDepthCents = 36.0f;
        p.articulation.releaseNoiseType = ReleaseNoiseType::BowAir;
        p.articulation.releaseNoiseLevel = 0.14f;
        p.articulation.releaseNoiseTone = 0.58f;
        p.articulation.roundRobinDepth = 0.38f;
        p.articulation.roundRobinPitchCents = 4.5f;
        p.articulation.roundRobinBrightnessPct = 8.5f;
        p.articulation.roundRobinLevelDb = 0.50f;
        p.bodyResonator = BodyResonatorSpec::fromPreset(BodyResonatorPreset::ChamberHall, 0.46f);
        p.clampToValidBounds();
        bank.push_back(std::move(p));
    }

    // 4. Acoustic Guitar Hybrid
    {
        HybridInstrumentPatch p;
        p.id = "hybrid:acoustic_guitar_hybrid";
        p.displayName = "Acoustic Guitar Hybrid";
        p.family = "Guitar";
        p.canonicalRole = "guitar";
        p.author = "LikuLabs";
        p.description = "Karplus-Strong waveguide pick physics combined with SF2 acoustic sustain, wooden box resonance, and fret-lift release noise.";
        p.tags = { "guitar", "acoustic", "pluck", "lofi", "rnb", "folk", "hybrid" };
        p.fallbackGmProgram = 25;
        p.masterGainDb = 0.0f;

        HybridLayerSpec l1;
        l1.id = "layer_1"; l1.name = "Waveguide Pick Physics";
        l1.sourceKind = HybridSourceKind::ApolloSynth; l1.presetId = "studio:acoustic_guitar";
        l1.levelDb = -1.5f; l1.pan = -0.08f; l1.lowNote = 40; l1.highNote = 88;
        l1.velCrossfade = 14; l1.filterCutoffHz = 13200.0f; l1.filterResonance = 0.14f;
        l1.hasMacros = true;
        l1.macros = { 0.60f, 0.25f, 0.22f, 0.04f, 0.44f, 0.0f, 0.42f, 0.30f };

        HybridLayerSpec l2;
        l2.id = "layer_2"; l2.name = "Steel String Acoustic Body";
        l2.sourceKind = HybridSourceKind::Sf2Gm; l2.sf2Bank = 0; l2.sf2Program = 25;
        l2.levelDb = -3.5f; l2.pan = 0.08f; l2.lowNote = 40; l2.highNote = 88;
        l2.velCrossfade = 14; l2.filterCutoffHz = 11200.0f; l2.filterResonance = 0.10f;

        p.layers = { l1, l2 };
        p.articulation.legatoMode = LegatoMode::Poly;
        p.articulation.vibratoRateHz = 5.0f;
        p.articulation.vibratoDepthCents = 5.0f;
        p.articulation.vibratoDelayMs = 360.0f;
        p.articulation.vibratoModWheelDepthCents = 22.0f;
        p.articulation.releaseNoiseType = ReleaseNoiseType::FretLift;
        p.articulation.releaseNoiseLevel = 0.18f;
        p.articulation.releaseNoiseTone = 0.64f;
        p.articulation.roundRobinDepth = 0.52f;
        p.articulation.roundRobinPitchCents = 4.0f;
        p.articulation.roundRobinBrightnessPct = 12.0f;
        p.articulation.roundRobinLevelDb = 0.80f;
        p.bodyResonator = BodyResonatorSpec::fromPreset(BodyResonatorPreset::WoodenGuitar, 0.48f);
        p.clampToValidBounds();
        bank.push_back(std::move(p));
    }

    // 5. Warm Upright Bass
    {
        HybridInstrumentPatch p;
        p.id = "hybrid:warm_upright_bass";
        p.displayName = "Warm Upright Bass";
        p.family = "Bass";
        p.canonicalRole = "acoustic_bass";
        p.author = "LikuLabs";
        p.description = "SF2 plucked upright layered with warm wooden sub weight, legato slide, finger-lift release, and wooden bass body resonance.";
        p.tags = { "bass", "upright", "acoustic_bass", "jazz", "boom_bap", "lofi", "ethio_jazz", "hybrid" };
        p.fallbackGmProgram = 32;
        p.masterGainDb = 0.5f;

        HybridLayerSpec l1;
        l1.id = "layer_1"; l1.name = "SF2 Plucked Upright";
        l1.sourceKind = HybridSourceKind::Sf2Gm; l1.sf2Bank = 0; l1.sf2Program = 32;
        l1.levelDb = 0.0f; l1.pan = 0.0f; l1.lowNote = 24; l1.highNote = 67;
        l1.filterCutoffHz = 5200.0f; l1.filterResonance = 0.12f;

        HybridLayerSpec l2;
        l2.id = "layer_2"; l2.name = "Warm Wood Sub Core";
        l2.sourceKind = HybridSourceKind::ApolloSynth; l2.presetId = "studio:upright_acoustic_bass";
        l2.levelDb = -6.5f; l2.pan = 0.0f; l2.lowNote = 24; l2.highNote = 60;
        l2.velCrossfade = 16; l2.filterCutoffHz = 1850.0f; l2.filterResonance = 0.15f;
        l2.hasMacros = true;
        l2.macros = { 0.38f, 0.18f, 0.26f, 0.08f, 0.42f, 0.22f, 0.30f, 0.18f };

        p.layers = { l1, l2 };
        p.articulation.legatoMode = LegatoMode::Legato;
        p.articulation.portamentoMs = 52.0f;
        p.articulation.retriggerOnLegato = true;
        p.articulation.vibratoRateHz = 4.2f;
        p.articulation.vibratoDepthCents = 4.0f;
        p.articulation.vibratoDelayMs = 380.0f;
        p.articulation.vibratoModWheelDepthCents = 18.0f;
        p.articulation.releaseNoiseType = ReleaseNoiseType::FretLift;
        p.articulation.releaseNoiseLevel = 0.14f;
        p.articulation.releaseNoiseTone = 0.36f;
        p.articulation.roundRobinDepth = 0.48f;
        p.articulation.roundRobinPitchCents = 4.5f;
        p.articulation.roundRobinBrightnessPct = 10.5f;
        p.articulation.roundRobinLevelDb = 0.75f;
        p.bodyResonator = BodyResonatorSpec::fromPreset(BodyResonatorPreset::WoodenBass, 0.50f);
        p.clampToValidBounds();
        bank.push_back(std::move(p));
    }

    // 6. Studio Brass Section
    {
        HybridInstrumentPatch p;
        p.id = "hybrid:studio_brass_section";
        p.displayName = "Studio Brass Section";
        p.family = "Brass";
        p.canonicalRole = "brass";
        p.author = "LikuLabs";
        p.description = "Punchy SF2 brass section reinforced with FormantEnsemble lip/breath bite, brass-bell resonance, and delayed horn vibrato.";
        p.tags = { "brass", "horns", "ethio_jazz", "jazz", "boom_bap", "g_funk", "cinematic", "hybrid" };
        p.fallbackGmProgram = 61;
        p.masterGainDb = -0.5f;

        HybridLayerSpec l1;
        l1.id = "layer_1"; l1.name = "SF2 Brass Ensemble";
        l1.sourceKind = HybridSourceKind::Sf2Gm; l1.sf2Bank = 0; l1.sf2Program = 61;
        l1.levelDb = -0.5f; l1.pan = -0.08f; l1.lowNote = 36; l1.highNote = 90;
        l1.velCrossfade = 16; l1.filterCutoffHz = 12400.0f; l1.filterResonance = 0.14f;

        HybridLayerSpec l2;
        l2.id = "layer_2"; l2.name = "Formant Lip & Breath Bite";
        l2.sourceKind = HybridSourceKind::ApolloSynth; l2.presetId = "studio:section_brass_horns";
        l2.levelDb = -4.5f; l2.pan = 0.08f; l2.detuneCents = 4.0f; l2.lowNote = 40; l2.highNote = 90;
        l2.lowVel = 58; l2.highVel = 127; l2.velCrossfade = 22;
        l2.filterCutoffHz = 9800.0f; l2.filterResonance = 0.20f;
        l2.hasMacros = true;
        l2.macros = { 0.68f, 0.30f, 0.36f, 0.20f, 0.38f, 0.12f, 0.64f, 0.36f };

        p.layers = { l1, l2 };
        p.articulation.legatoMode = LegatoMode::Poly;
        p.articulation.portamentoMs = 35.0f;
        p.articulation.vibratoRateHz = 5.6f;
        p.articulation.vibratoDepthCents = 12.0f;
        p.articulation.vibratoDelayMs = 280.0f;
        p.articulation.vibratoModWheelDepthCents = 34.0f;
        p.articulation.releaseNoiseType = ReleaseNoiseType::WoodwindPad;
        p.articulation.releaseNoiseLevel = 0.12f;
        p.articulation.releaseNoiseTone = 0.48f;
        p.articulation.roundRobinDepth = 0.44f;
        p.articulation.roundRobinPitchCents = 4.0f;
        p.articulation.roundRobinBrightnessPct = 11.0f;
        p.articulation.roundRobinLevelDb = 0.65f;
        p.bodyResonator = BodyResonatorSpec::fromPreset(BodyResonatorPreset::BrassBell, 0.44f);
        p.clampToValidBounds();
        bank.push_back(std::move(p));
    }

    // 7. Analog Poly Lead
    {
        HybridInstrumentPatch p;
        p.id = "hybrid:analog_poly_lead";
        p.displayName = "Analog Poly Lead";
        p.family = "Lead";
        p.canonicalRole = "synth_lead";
        p.author = "LikuLabs";
        p.description = "Dual PolyBLEP analog ladder lead layered with subtle airy octave shimmer, legato portamento, and mod-wheel vibrato.";
        p.tags = { "lead", "synth_lead", "analog", "g_funk", "rnb", "electronic", "legato", "hybrid" };
        p.fallbackGmProgram = 80;
        p.masterGainDb = -1.0f;

        HybridLayerSpec l1;
        l1.id = "layer_1"; l1.name = "PolyBLEP Ladder Lead";
        l1.sourceKind = HybridSourceKind::ApolloSynth; l1.presetId = "analog:g_funk_lead";
        l1.levelDb = 0.0f; l1.pan = -0.05f; l1.lowNote = 36; l1.highNote = 108;
        l1.filterCutoffHz = 14500.0f; l1.filterResonance = 0.22f;
        l1.hasMacros = true;
        l1.macros = { 0.64f, 0.32f, 0.30f, 0.08f, 0.40f, 0.48f, 0.25f, 0.35f };

        HybridLayerSpec l2;
        l2.id = "layer_2"; l2.name = "Airy Octave Shimmer";
        l2.sourceKind = HybridSourceKind::ApolloSynth; l2.presetId = "studio:airy_flute_washint";
        l2.levelDb = -13.0f; l2.pan = 0.05f; l2.transposeSemi = 12; l2.detuneCents = 6.0f;
        l2.lowNote = 54; l2.highNote = 108; l2.lowVel = 64; l2.highVel = 127; l2.velCrossfade = 24;
        l2.filterCutoffHz = 11000.0f; l2.filterResonance = 0.14f;
        l2.hasMacros = true;
        l2.macros = { 0.58f, 0.18f, 0.12f, 0.18f, 0.46f, 0.48f, 0.55f, 0.44f };

        p.layers = { l1, l2 };
        p.articulation.legatoMode = LegatoMode::Legato;
        p.articulation.portamentoMs = 72.0f;
        p.articulation.retriggerOnLegato = false;
        p.articulation.vibratoRateHz = 5.8f;
        p.articulation.vibratoDepthCents = 14.0f;
        p.articulation.vibratoDelayMs = 220.0f;
        p.articulation.vibratoModWheelDepthCents = 48.0f;
        p.articulation.releaseNoiseType = ReleaseNoiseType::Off;
        p.articulation.releaseNoiseLevel = 0.0f;
        p.articulation.roundRobinDepth = 0.26f;
        p.articulation.roundRobinPitchCents = 2.5f;
        p.articulation.roundRobinBrightnessPct = 6.0f;
        p.articulation.roundRobinLevelDb = 0.35f;
        p.bodyResonator = BodyResonatorSpec::fromPreset(BodyResonatorPreset::TineCabinet, 0.22f);
        p.clampToValidBounds();
        bank.push_back(std::move(p));
    }

    // 8. World Krar Pluck
    {
        HybridInstrumentPatch p;
        p.id = "hybrid:world_krar_pluck";
        p.displayName = "World Krar Pluck";
        p.family = "World";
        p.canonicalRole = "krar";
        p.author = "LikuLabs";
        p.description = "Ethiopian Krar lyre pairing Karplus-Strong waveguide buzz with acoustic SF2 plucked tail, wooden bowl resonator, and 8-step round-robin.";
        p.tags = { "krar", "ethiopian", "ethio_jazz", "eskista", "world", "pluck", "lyre", "hybrid" };
        p.fallbackGmProgram = 107;
        p.masterGainDb = 0.0f;

        HybridLayerSpec l1;
        l1.id = "layer_1"; l1.name = "Krar Waveguide Buzz";
        l1.sourceKind = HybridSourceKind::ApolloSynth; l1.presetId = "studio:ethiopian_krar";
        l1.levelDb = 0.0f; l1.pan = -0.06f; l1.lowNote = 43; l1.highNote = 91;
        l1.filterCutoffHz = 12800.0f; l1.filterResonance = 0.18f;
        l1.hasMacros = true;
        l1.macros = { 0.62f, 0.34f, 0.28f, 0.03f, 0.45f, 0.0f, 0.45f, 0.32f };

        HybridLayerSpec l2;
        l2.id = "layer_2"; l2.name = "Acoustic Plucked Tail";
        l2.sourceKind = HybridSourceKind::Sf2Gm; l2.sf2Bank = 0; l2.sf2Program = 107;
        l2.levelDb = -7.0f; l2.pan = 0.06f; l2.lowNote = 43; l2.highNote = 91;
        l2.velCrossfade = 14; l2.filterCutoffHz = 9600.0f; l2.filterResonance = 0.12f;

        p.layers = { l1, l2 };
        p.articulation.legatoMode = LegatoMode::Poly;
        p.articulation.vibratoRateHz = 5.2f;
        p.articulation.vibratoDepthCents = 6.0f;
        p.articulation.vibratoDelayMs = 260.0f;
        p.articulation.vibratoModWheelDepthCents = 22.0f;
        p.articulation.releaseNoiseType = ReleaseNoiseType::FretLift;
        p.articulation.releaseNoiseLevel = 0.16f;
        p.articulation.releaseNoiseTone = 0.68f;
        p.articulation.roundRobinDepth = 0.58f;
        p.articulation.roundRobinPitchCents = 5.0f;
        p.articulation.roundRobinBrightnessPct = 14.0f;
        p.articulation.roundRobinLevelDb = 0.90f;
        p.bodyResonator = BodyResonatorSpec::fromPreset(BodyResonatorPreset::KrarBowl, 0.54f);
        p.clampToValidBounds();
        bank.push_back(std::move(p));
    }

    return bank;
}

std::optional<HybridInstrumentPatch> HybridInstrumentPatch::findBuiltInFactoryPatchById(const juce::String& id)
{
    const auto needle = id.trim();
    if (needle.isEmpty())
        return std::nullopt;
    static const auto kBank = getBuiltInFactoryPatches();
    for (const auto& p : kBank)
    {
        if (p.id.equalsIgnoreCase(needle))
            return p;
    }
    return std::nullopt;
}

juce::File HybridInstrumentPatch::getDefaultInstrumentsDir()
{
    return juce::File::getSpecialLocation(juce::File::userHomeDirectory)
        .getChildFile(".apollo")
        .getChildFile("instruments");
}

bool HybridInstrumentPatch::saveToFile(const HybridInstrumentPatch& patch, const juce::File& file)
{
    HybridInstrumentPatch copy = patch;
    copy.clampToValidBounds();
    const auto parent = file.getParentDirectory();
    if (!parent.exists() && !parent.createDirectory())
        return false;

    const auto tmpFile = parent.getChildFile("." + file.getFileName() + ".tmp");
    if (!tmpFile.replaceWithText(copy.toJsonString(true) + "\n", false, false, "\n"))
        return false;
    return tmpFile.moveFileTo(file);
}

std::optional<HybridInstrumentPatch> HybridInstrumentPatch::loadFromFile(const juce::File& file)
{
    if (!file.existsAsFile())
        return std::nullopt;
    return fromJsonString(file.loadFileAsString());
}

std::vector<HybridInstrumentPatch> HybridInstrumentPatch::loadAllUserPatches(const juce::File& dir)
{
    std::vector<HybridInstrumentPatch> out;
    if (!dir.isDirectory())
        return out;

    const auto files = dir.findChildFiles(juce::File::findFiles, false, "*.apollo_inst");
    for (const auto& f : files)
    {
        if (auto loaded = loadFromFile(f))
            out.push_back(std::move(*loaded));
    }
    std::sort(out.begin(), out.end(), [](const HybridInstrumentPatch& a, const HybridInstrumentPatch& b)
    {
        return a.displayName.compareIgnoreCase(b.displayName) < 0;
    });
    return out;
}

std::optional<HybridInstrumentPatch> HybridInstrumentPatch::resolveById(const juce::String& id, const juce::File& userDir)
{
    const auto needle = id.trim();
    if (needle.isEmpty())
        return std::nullopt;

    // User patches on disk take priority (allows customizing/overriding factory templates)
    if (userDir.isDirectory())
    {
        const auto userPatches = loadAllUserPatches(userDir);
        for (const auto& up : userPatches)
        {
            if (up.id.equalsIgnoreCase(needle))
                return up;
        }
    }

    return findBuiltInFactoryPatchById(needle);
}

//==============================================================================
// StereoPeakingBiquad (Audio EQ Cookbook peaking EQ for modal body bands)
//==============================================================================
void HybridInstrument::StereoPeakingBiquad::configurePeak(double sr, float freqHz, float q, float gainDb) noexcept
{
    const double safeSr = sr > 1000.0 ? sr : 44100.0;
    const double safeFreq = juce::jlimit(40.0, safeSr * 0.45, static_cast<double>(freqHz));
    const double safeQ = juce::jlimit(0.4, 16.0, static_cast<double>(q));
    const double A = std::pow(10.0, static_cast<double>(juce::jlimit(-18.0f, 18.0f, gainDb)) / 40.0);
    const double w0 = 2.0 * 3.14159265358979323846 * safeFreq / safeSr;
    const double cosW0 = std::cos(w0);
    const double alpha = std::sin(w0) / (2.0 * safeQ);

    const double nb0 = 1.0 + alpha * A;
    const double nb1 = -2.0 * cosW0;
    const double nb2 = 1.0 - alpha * A;
    const double na0 = 1.0 + alpha / A;
    const double na1 = -2.0 * cosW0;
    const double na2 = 1.0 - alpha / A;

    const double invA0 = 1.0 / na0;
    b0 = static_cast<float>(nb0 * invA0);
    b1 = static_cast<float>(nb1 * invA0);
    b2 = static_cast<float>(nb2 * invA0);
    a1 = static_cast<float>(na1 * invA0);
    a2 = static_cast<float>(na2 * invA0);
}

void HybridInstrument::StereoPeakingBiquad::processSample(float& l, float& r) noexcept
{
    const float yL = b0 * l + z1L;
    z1L = b1 * l - a1 * yL + z2L;
    z2L = b2 * l - a2 * yL;
    l = yL;

    const float yR = b0 * r + z1R;
    z1R = b1 * r - a1 * yR + z2R;
    z2R = b2 * r - a2 * yR;
    r = yR;
}

//==============================================================================
// HybridInstrument DSP Runtime
//==============================================================================
HybridInstrument::HybridInstrument()
{
    lastNoteVelocities.fill(0.0f);
    noteCurrentlySounding.fill(false);
    noteOnSampleStamp.fill(0);
    sustainedPendingOff.fill(false);
    scopeRing.fill(0.0f);

    for (auto& layer : layers)
    {
        layer.synth = std::make_unique<ApolloAnalogSynth>();
        layer.sf2 = std::make_unique<SF2Instrument>();
    }
}

void HybridInstrument::prepare(double sr, int blockSize)
{
    sampleRate = sr > 1000.0 ? sr : 44100.0;
    maxBlockSize = juce::jmax(64, blockSize);

    juce::dsp::ProcessSpec spec;
    spec.sampleRate = sampleRate;
    spec.maximumBlockSize = static_cast<juce::uint32>(maxBlockSize);
    spec.numChannels = 1;

    for (auto& layer : layers)
    {
        if (!layer.synth)
            layer.synth = std::make_unique<ApolloAnalogSynth>();
        layer.synth->prepare(sampleRate, maxBlockSize);

        if (!layer.sf2)
            layer.sf2 = std::make_unique<SF2Instrument>();
        layer.sf2->prepareToPlay(sampleRate, maxBlockSize);

        layer.scratch.setSize(2, maxBlockSize, false, true, true);

        layer.filterL.prepare(spec);
        layer.filterR.prepare(spec);
        layer.filterL.setType(juce::dsp::StateVariableTPTFilterType::lowpass);
        layer.filterR.setType(juce::dsp::StateVariableTPTFilterType::lowpass);
        layer.filterL.reset();
        layer.filterR.reset();
    }

    updateBodyResonatorCoeffs();
    reset();
}

void HybridInstrument::reset() noexcept
{
    heldNoteCount = 0;
    activeMonoNote = -1;
    sustainDown = false;
    sustainedPendingOff.fill(false);
    lastNoteVelocities.fill(0.0f);
    noteCurrentlySounding.fill(false);
    noteOnSampleStamp.fill(0);
    sampleClock = 0;

    currentPitchMidi = 60.0f;
    targetPitchMidi = 60.0f;
    pitchWheelNorm = 0.0f;
    modWheelNorm = 0.0f;
    expressionNorm = 1.0f;

    vibratoPhase = 0.0f;
    vibratoDelayElapsedSec = 0.0f;
    vibratoEnv = 0.0f;

    roundRobinCounter = 0;
    lastRoundRobinPitchCents = 0.0f;
    currentRrPitchCents = 0.0f;
    currentRrBrightMult = 1.0f;
    currentRrLevelMult = 1.0f;
    rngState = 0x51A7BEEFu;

    for (auto& v : releaseVoices)
        v.active = false;

    for (auto& band : bodyBands)
        band.reset();

    for (auto& layer : layers)
    {
        layer.activeTransposedNote.fill(-1);
        layer.noteSounding.fill(false);
        layer.filterL.reset();
        layer.filterR.reset();
        if (layer.synth)
            layer.synth->reset();
        if (layer.sf2 && layer.sf2Ready)
            layer.sf2->allNotesOff();
    }

    scopeRing.fill(0.0f);
    scopeWritePos.store(0, std::memory_order_relaxed);
    scopeHasSignal.store(false, std::memory_order_relaxed);
}

void HybridInstrument::configureLayerEngine(LayerRuntime& layer,
                                            const HybridLayerSpec& spec,
                                            const SF2Instrument* sharedMasterSf2,
                                            bool forceReload)
{
    layer.spec = spec;
    layer.active = true;

    if (spec.sourceKind == HybridSourceKind::Sf2Gm && sharedMasterSf2 != nullptr && sharedMasterSf2->isLoaded())
    {
        const bool needClone = forceReload || !layer.sf2Ready || !layer.sf2 || !layer.sf2->isLoaded();
        if (needClone)
        {
            if (!layer.sf2)
                layer.sf2 = std::make_unique<SF2Instrument>();
            layer.sf2->prepareToPlay(sampleRate, maxBlockSize);
            layer.sf2Ready = layer.sf2->loadFromShared(*sharedMasterSf2);
        }

        if (layer.sf2Ready && (needClone || layer.loadedSf2Bank != spec.sf2Bank || layer.loadedSf2Program != spec.sf2Program))
        {
            int presetIdx = layer.sf2->findPreset(spec.sf2Bank, spec.sf2Program);
            if (presetIdx < 0)
                presetIdx = layer.sf2->findPreset(0, spec.sf2Program);
            if (presetIdx < 0)
                presetIdx = 0;
            layer.sf2->setActivePreset(presetIdx);
            layer.sf2->setPitchRange(24.0f);
            layer.loadedSf2Bank = spec.sf2Bank;
            layer.loadedSf2Program = spec.sf2Program;
        }
    }
    else
    {
        layer.sf2Ready = false;
        if (!layer.synth)
            layer.synth = std::make_unique<ApolloAnalogSynth>();
        layer.synth->prepare(sampleRate, maxBlockSize);

        const juce::String targetPreset = (spec.sourceKind == HybridSourceKind::Sf2Gm)
            ? fallbackSynthPresetForGmProgram(spec.sf2Program)
            : (ApolloAnalogSynth::isApolloStudioSynthId(spec.presetId) ? spec.presetId : juce::String("studio:rhodes_mk1"));

        if (forceReload || !layer.loadedPresetId.equalsIgnoreCase(targetPreset))
        {
            layer.synth->loadPresetById(targetPreset, false, false);
            layer.loadedPresetId = targetPreset;
        }

        if (spec.hasMacros)
            layer.synth->setSynthMacros(spec.macros);
        if (spec.deepParamsJson.trim().isNotEmpty())
            layer.synth->applyDeepParamsFromJson(spec.deepParamsJson);

        layer.synth->setPitchBendRange(24.0f);
    }

    layer.lastAppliedCutoffHz = spec.filterCutoffHz;
    layer.lastAppliedResonance = spec.filterResonance;
    layer.filterL.setCutoffFrequency(juce::jlimit(80.0f, static_cast<float>(sampleRate * 0.45), spec.filterCutoffHz));
    layer.filterR.setCutoffFrequency(juce::jlimit(80.0f, static_cast<float>(sampleRate * 0.45), spec.filterCutoffHz));
    const float q = 0.707f + spec.filterResonance * 4.5f;
    layer.filterL.setResonance(q);
    layer.filterR.setResonance(q);
}

bool HybridInstrument::loadPatch(const HybridInstrumentPatch& rawPatch, const SF2Instrument* sharedMasterSf2)
{
    HybridInstrumentPatch patch = rawPatch;
    patch.clampToValidBounds();

    reset();

    const int count = juce::jmin(kMaxLayers, static_cast<int>(patch.layers.size()));
    bool anySolo = false;
    for (int i = 0; i < count; ++i)
    {
        configureLayerEngine(layers[static_cast<size_t>(i)], patch.layers[static_cast<size_t>(i)], sharedMasterSf2, true);
        if (patch.layers[static_cast<size_t>(i)].enabled && patch.layers[static_cast<size_t>(i)].solo)
            anySolo = true;
    }
    for (int i = count; i < kMaxLayers; ++i)
    {
        layers[static_cast<size_t>(i)].active = false;
        layers[static_cast<size_t>(i)].sf2Ready = false;
    }

    liveArticulation = patch.articulation;
    liveBodySpec = patch.bodyResonator;
    updateBodyResonatorCoeffs();

    activeLayerCount.store(count, std::memory_order_release);
    anyLayerSoloed.store(anySolo, std::memory_order_release);
    masterLinearGain.store(dbToGainSafe(patch.masterGainDb), std::memory_order_release);

    {
        const juce::SpinLock::ScopedLockType sl(patchMetaLock);
        currentPatch = std::move(patch);
    }
    return true;
}

bool HybridInstrument::updatePatch(const HybridInstrumentPatch& rawPatch, const SF2Instrument* sharedMasterSf2)
{
    HybridInstrumentPatch patch = rawPatch;
    patch.clampToValidBounds();

    const int count = juce::jmin(kMaxLayers, static_cast<int>(patch.layers.size()));
    bool anySolo = false;
    for (int i = 0; i < count; ++i)
    {
        configureLayerEngine(layers[static_cast<size_t>(i)], patch.layers[static_cast<size_t>(i)], sharedMasterSf2, false);
        if (patch.layers[static_cast<size_t>(i)].enabled && patch.layers[static_cast<size_t>(i)].solo)
            anySolo = true;
    }
    for (int i = count; i < kMaxLayers; ++i)
    {
        layers[static_cast<size_t>(i)].active = false;
    }

    liveArticulation = patch.articulation;
    liveBodySpec = patch.bodyResonator;
    updateBodyResonatorCoeffs();

    activeLayerCount.store(count, std::memory_order_release);
    anyLayerSoloed.store(anySolo, std::memory_order_release);
    masterLinearGain.store(dbToGainSafe(patch.masterGainDb), std::memory_order_release);

    {
        const juce::SpinLock::ScopedLockType sl(patchMetaLock);
        currentPatch = std::move(patch);
    }
    return true;
}

HybridInstrumentPatch HybridInstrument::getCurrentPatch() const
{
    const juce::SpinLock::ScopedLockType sl(patchMetaLock);
    return currentPatch;
}

juce::String HybridInstrument::getCurrentPatchId() const
{
    const juce::SpinLock::ScopedLockType sl(patchMetaLock);
    return currentPatch.id;
}

juce::String HybridInstrument::getCurrentPatchName() const
{
    const juce::SpinLock::ScopedLockType sl(patchMetaLock);
    return currentPatch.displayName;
}

void HybridInstrument::updateBodyResonatorCoeffs() noexcept
{
    bodyBands[0].configurePeak(sampleRate, liveBodySpec.band1Hz, liveBodySpec.band1Q, liveBodySpec.band1Db);
    bodyBands[1].configurePeak(sampleRate, liveBodySpec.band2Hz, liveBodySpec.band2Q, liveBodySpec.band2Db);
    bodyBands[2].configurePeak(sampleRate, liveBodySpec.band3Hz, liveBodySpec.band3Q, liveBodySpec.band3Db);
}

float HybridInstrument::computeVelocityWeight(int velocity127,
                                              int lowVel,
                                              int highVel,
                                              int crossfadeWidth) noexcept
{
    const int v = juce::jlimit(1, 127, velocity127);
    const int lo = juce::jlimit(1, 127, lowVel);
    const int hi = juce::jlimit(lo, 127, highVel);
    if (v >= lo && v <= hi)
        return 1.0f;

    const int fade = juce::jlimit(0, 64, crossfadeWidth);
    if (fade <= 0)
        return 0.0f;

    const int dist = (v < lo) ? (lo - v) : (v - hi);
    if (dist >= fade)
        return 0.0f;

    const float frac = static_cast<float>(dist) / static_cast<float>(fade);
    return 0.5f * (1.0f + std::cos(kPi * frac));
}

float HybridInstrument::nextNoiseSample() noexcept
{
    uint32_t x = rngState;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rngState = x;
    return (static_cast<float>(x & 0x00FFFFFFu) / 8388608.0f) - 1.0f;
}

void HybridInstrument::triggerLayersNoteOn(int midiNote,
                                           float velocity01,
                                           float rrPitchCents,
                                           float rrBrightMult,
                                           float rrLevelMult) noexcept
{
    const int count = activeLayerCount.load(std::memory_order_acquire);
    const bool soloActive = anyLayerSoloed.load(std::memory_order_acquire);
    const int vel127 = juce::jlimit(1, 127, static_cast<int>(std::lround(velocity01 * 127.0f)));
    const int safeInputNote = juce::jlimit(0, 127, midiNote);

    for (int i = 0; i < count; ++i)
    {
        auto& layer = layers[static_cast<size_t>(i)];
        if (!layer.active || !layer.spec.enabled)
            continue;
        if (soloActive && !layer.spec.solo)
            continue;
        if (safeInputNote < layer.spec.lowNote || safeInputNote > layer.spec.highNote)
            continue;

        const float velWeight = computeVelocityWeight(vel127, layer.spec.lowVel, layer.spec.highVel, layer.spec.velCrossfade);
        if (velWeight <= 0.0005f)
            continue;

        const int transposedNote = juce::jlimit(0, 127, safeInputNote + layer.spec.transposeSemi);
        const float effectiveVel = juce::jlimit(0.01f, 1.0f, velocity01 * velWeight * rrLevelMult);

        // Apply per-note round-robin brightness tilt to layer filter
        const float maxCut = static_cast<float>(sampleRate * 0.45);
        const float targetCut = juce::jlimit(80.0f, maxCut, layer.spec.filterCutoffHz * rrBrightMult);
        layer.filterL.setCutoffFrequency(targetCut);
        layer.filterR.setCutoffFrequency(targetCut);
        layer.lastAppliedCutoffHz = targetCut;

        // If the same input note was still sounding on this layer, release its previous transposed note first
        if (layer.noteSounding[static_cast<size_t>(safeInputNote)]
            && layer.activeTransposedNote[static_cast<size_t>(safeInputNote)] >= 0)
        {
            const int prevNote = layer.activeTransposedNote[static_cast<size_t>(safeInputNote)];
            if (layer.sf2Ready && layer.sf2)
                layer.sf2->noteOff(prevNote);
            else if (layer.synth)
                layer.synth->noteOff(prevNote);
        }

        layer.activeTransposedNote[static_cast<size_t>(safeInputNote)] = transposedNote;
        layer.noteSounding[static_cast<size_t>(safeInputNote)] = true;

        // Trigger voice (SF2 or ApolloAnalogSynth)
        if (layer.sf2Ready && layer.sf2)
        {
            const float detuneSemi = (layer.spec.detuneCents + rrPitchCents) * 0.01f;
            const int pw14 = juce::jlimit(0, 16383, 8192 + static_cast<int>(std::lround((detuneSemi / 24.0f) * 8191.0f)));
            layer.sf2->setPitchWheel(pw14);
            layer.sf2->noteOn(transposedNote, effectiveVel);
        }
        else if (layer.synth)
        {
            const float detuneSemi = (layer.spec.detuneCents + rrPitchCents) * 0.01f;
            layer.synth->setPitchBendNormalized(juce::jlimit(-1.0f, 1.0f, detuneSemi / 24.0f));
            layer.synth->noteOn(transposedNote, effectiveVel);
        }
    }
}

void HybridInstrument::triggerLayersNoteOff(int midiNote) noexcept
{
    const int count = activeLayerCount.load(std::memory_order_acquire);
    const int safeInputNote = juce::jlimit(0, 127, midiNote);

    for (int i = 0; i < count; ++i)
    {
        auto& layer = layers[static_cast<size_t>(i)];
        if (!layer.active)
            continue;
        if (!layer.noteSounding[static_cast<size_t>(safeInputNote)])
            continue;

        const int prevNote = layer.activeTransposedNote[static_cast<size_t>(safeInputNote)];
        layer.noteSounding[static_cast<size_t>(safeInputNote)] = false;
        layer.activeTransposedNote[static_cast<size_t>(safeInputNote)] = -1;

        if (prevNote >= 0)
        {
            if (layer.sf2Ready && layer.sf2)
                layer.sf2->noteOff(prevNote);
            else if (layer.synth)
                layer.synth->noteOff(prevNote);
        }
    }
}

void HybridInstrument::triggerReleaseNoiseVoice(int midiNote, float velocity01) noexcept
{
    if (liveArticulation.releaseNoiseType == ReleaseNoiseType::Off
        || liveArticulation.releaseNoiseLevel <= 0.001f)
    {
        return;
    }

    // Count already-active release voices so simultaneous chord releases never stack into a loud burst
    int activeNow = 0;
    int slot = -1;
    float lowestEnv = 1e9f;
    for (int i = 0; i < kMaxReleaseVoices; ++i)
    {
        if (releaseVoices[static_cast<size_t>(i)].active)
        {
            ++activeNow;
            if (releaseVoices[static_cast<size_t>(i)].env < lowestEnv)
            {
                lowestEnv = releaseVoices[static_cast<size_t>(i)].env;
                if (slot < 0)
                    slot = i;
            }
        }
        else if (slot < 0)
        {
            slot = i;
        }
    }
    if (slot < 0)
        slot = 0;

    auto& v = releaseVoices[static_cast<size_t>(slot)];
    v.active = true;
    v.type = liveArticulation.releaseNoiseType;
    v.ic1 = 0.0f;
    v.ic2 = 0.0f;

    const int safeNote = juce::jlimit(0, 127, midiNote);
    const float noteNorm = juce::jlimit(0.0f, 1.0f, static_cast<float>(safeNote - 24) / 72.0f);
    const float tone = juce::jlimit(0.0f, 1.0f, liveArticulation.releaseNoiseTone);
    const float velScale = 0.40f + 0.60f * juce::jlimit(0.05f, 1.0f, velocity01);

    // Notes held longer have naturally lost string/air energy before release
    const uint64_t heldSamples = (sampleClock >= noteOnSampleStamp[static_cast<size_t>(safeNote)])
        ? (sampleClock - noteOnSampleStamp[static_cast<size_t>(safeNote)])
        : 0u;
    const float holdSec = static_cast<float>(static_cast<double>(heldSamples) / juce::jmax(1000.0, sampleRate));
    const float holdAtten = 0.40f + 0.60f * std::exp(-holdSec * 1.6f);
    const float polyDuck = 1.0f / std::sqrt(static_cast<float>(activeNow + 1));

    // Gentle stereo spread across keyboard register
    const float pan = (noteNorm - 0.5f) * 0.45f;
    const float angle = (pan + 1.0f) * 0.25f * kPi;
    v.panL = std::cos(angle);
    v.panR = std::sin(angle);

    // Physically faithful, zero-snare acoustic micro-transients:
    // - Felt / wood / cork contacts use damped 2-pole lowpass (v2) with NO resonant hiss or drum-body sine.
    // - String / bow releases use unity-normalized (v1 * k) high-band whisper with smooth attack.
    float cutoffHz = 200.0f;
    float q = 0.72f;
    float decayMs = 20.0f;
    float attackMs = 5.0f;
    float modeScalar = 0.08f;
    v.useLowpass = true;

    switch (v.type)
    {
        case ReleaseNoiseType::PianoDamper:
            // Soft wool-felt damper settling onto strings (warm lowpass absorption, zero snare hiss)
            v.useLowpass = true;
            cutoffHz = 110.0f + tone * 140.0f + noteNorm * 45.0f;
            q = 0.707f;
            attackMs = 8.0f;
            decayMs = 26.0f - noteNorm * 6.0f;
            modeScalar = 0.14f;
            break;
        case ReleaseNoiseType::FretLift:
            // Feather-light finger touch off acoustic string (soft attack, high silky brush, zero snare snap)
            v.useLowpass = false;
            cutoffHz = 3000.0f + tone * 2200.0f + noteNorm * 400.0f;
            q = 1.35f;
            attackMs = 5.0f;
            decayMs = 15.0f;
            modeScalar = 0.028f;
            break;
        case ReleaseNoiseType::KeyClick:
            // Subtle vintage wooden key-bed return tick (damped lowpass, ultra-short 7ms decay)
            v.useLowpass = true;
            cutoffHz = 320.0f + tone * 420.0f;
            q = 0.75f;
            attackMs = 1.5f;
            decayMs = 7.0f;
            modeScalar = 0.068f;
            break;
        case ReleaseNoiseType::WoodwindPad:
            // Soft damped cork/leather key pad closure (warm lowpass, zero snare sizzle)
            v.useLowpass = true;
            cutoffHz = 160.0f + tone * 220.0f;
            q = 0.72f;
            attackMs = 4.0f;
            decayMs = 13.0f;
            modeScalar = 0.090f;
            break;
        case ReleaseNoiseType::BowAir:
            // Whisper-quiet rosin air fade on bow lift (slow 16ms attack so it never pops)
            v.useLowpass = false;
            cutoffHz = 2200.0f + tone * 2000.0f;
            q = 0.90f;
            attackMs = 16.0f;
            decayMs = 42.0f;
            modeScalar = 0.024f;
            break;
        case ReleaseNoiseType::Off:
        default:
            v.active = false;
            return;
    }

    v.gain = liveArticulation.releaseNoiseLevel * velScale * holdAtten * polyDuck * modeScalar;

    const float sr = static_cast<float>(sampleRate);
    v.env = 1.0f;
    v.envDecay = std::exp(-1.0f / juce::jmax(8.0f, (decayMs * 0.001f) * sr));
    v.attackEnv = 0.0f;
    v.attackStep = 1.0f / juce::jmax(4.0f, (attackMs * 0.001f) * sr);

    // Cytomic TPT SVF coefficients (bandpass output normalized by v.k = 1/Q for unity peak gain)
    const float fc = juce::jlimit(60.0f, sr * 0.44f, cutoffHz);
    v.g = std::tan(kPi * fc / sr);
    v.k = 1.0f / juce::jmax(0.5f, q);
    v.a1 = 1.0f / (1.0f + v.g * (v.g + v.k));
    v.a2 = v.g * v.a1;
    v.a3 = v.g * v.a2;
}

void HybridInstrument::renderReleaseNoiseInto(juce::AudioBuffer<float>& buffer, int startSample, int numSamples) noexcept
{
    auto* outL = buffer.getWritePointer(0, startSample);
    auto* outR = buffer.getNumChannels() > 1 ? buffer.getWritePointer(1, startSample) : nullptr;

    for (auto& v : releaseVoices)
    {
        if (!v.active)
            continue;

        for (int s = 0; s < numSamples; ++s)
        {
            if (v.attackEnv < 1.0f)
                v.attackEnv = juce::jmin(1.0f, v.attackEnv + v.attackStep);

            const float n = nextNoiseSample();
            const float v3 = n - v.ic2;
            const float v1 = v.a1 * v.ic1 + v.a2 * v3;
            const float v2 = v.ic2 + v.a2 * v.ic1 + v.a3 * v3;
            v.ic1 = 2.0f * v1 - v.ic1;
            v.ic2 = 2.0f * v2 - v.ic2;

            // Unity-normalized filter output: v2 = 2-pole lowpass, v1 * k = unity-gain bandpass
            const float sig = v.useLowpass ? v2 : (v1 * v.k);

            const float sample = sig * v.gain * v.env * v.attackEnv;
            outL[s] += sample * v.panL;
            if (outR != nullptr)
                outR[s] += sample * v.panR;

            v.env *= v.envDecay;
            if (v.env < 1.0e-4f)
            {
                v.active = false;
                break;
            }
        }
    }
}

void HybridInstrument::noteOn(int midiNote, float velocity01) noexcept
{
    const int note = juce::jlimit(0, 127, midiNote);
    const float vel = juce::jlimit(0.01f, 1.0f, velocity01);
    lastNoteVelocities[static_cast<size_t>(note)] = vel;
    noteCurrentlySounding[static_cast<size_t>(note)] = true;
    noteOnSampleStamp[static_cast<size_t>(note)] = sampleClock;
    sustainedPendingOff[static_cast<size_t>(note)] = false;

    // Advance deterministic 8-step round-robin cycle
    const int rrIdx = (roundRobinCounter++) & 7;
    const float rrDepth = liveArticulation.roundRobinDepth;
    currentRrPitchCents = kRoundRobinPitchTable[static_cast<size_t>(rrIdx)] * liveArticulation.roundRobinPitchCents * rrDepth;
    lastRoundRobinPitchCents = currentRrPitchCents;
    const float brightFrac = (kRoundRobinBrightTable[static_cast<size_t>(rrIdx)] * liveArticulation.roundRobinBrightnessPct * 0.01f) * rrDepth;
    currentRrBrightMult = juce::jlimit(0.65f, 1.40f, 1.0f + brightFrac);
    const float levelDeltaDb = kRoundRobinLevelTable[static_cast<size_t>(rrIdx)] * liveArticulation.roundRobinLevelDb * rrDepth;
    currentRrLevelMult = dbToGainSafe(levelDeltaDb);

    // Update held-note stack
    const bool wasHoldingAny = (heldNoteCount > 0);
    // Remove duplicate if already held
    for (int i = 0; i < heldNoteCount; ++i)
    {
        if (heldNotes[static_cast<size_t>(i)].note == note)
        {
            for (int j = i; j < heldNoteCount - 1; ++j)
                heldNotes[static_cast<size_t>(j)] = heldNotes[static_cast<size_t>(j + 1)];
            --heldNoteCount;
            break;
        }
    }
    if (heldNoteCount < kMaxHeldNotes)
        heldNotes[static_cast<size_t>(heldNoteCount++)] = { note, vel };
    else
        heldNotes[static_cast<size_t>(kMaxHeldNotes - 1)] = { note, vel };

    if (liveArticulation.legatoMode == LegatoMode::Poly)
    {
        currentPitchMidi = static_cast<float>(note);
        targetPitchMidi = static_cast<float>(note);
        if (!wasHoldingAny)
        {
            vibratoDelayElapsedSec = 0.0f;
            vibratoEnv = 0.0f;
        }
        triggerLayersNoteOn(note, vel, currentRrPitchCents, currentRrBrightMult, currentRrLevelMult);
        return;
    }

    // Mono or Legato mode
    const bool isLegatoTransition = wasHoldingAny && (activeMonoNote >= 0);
    targetPitchMidi = static_cast<float>(note);
    if (!isLegatoTransition || liveArticulation.portamentoMs <= 0.5f)
        currentPitchMidi = targetPitchMidi;

    if (!isLegatoTransition)
    {
        vibratoDelayElapsedSec = 0.0f;
        vibratoEnv = 0.0f;
        activeMonoNote = note;
        triggerLayersNoteOn(note, vel, currentRrPitchCents, currentRrBrightMult, currentRrLevelMult);
    }
    else if (liveArticulation.legatoMode == LegatoMode::Mono || liveArticulation.retriggerOnLegato)
    {
        // Release previous mono note and retrigger at new pitch (keeping glide from currentPitchMidi)
        if (activeMonoNote >= 0)
            triggerLayersNoteOff(activeMonoNote);
        activeMonoNote = note;
        triggerLayersNoteOn(note, vel, currentRrPitchCents, currentRrBrightMult, currentRrLevelMult);
    }
    // Else: pure Legato non-retrigger — keep activeMonoNote sounding and glide its pitch via pitch offset!
}

void HybridInstrument::noteOff(int midiNote) noexcept
{
    const int note = juce::jlimit(0, 127, midiNote);
    const bool wasSounding = noteCurrentlySounding[static_cast<size_t>(note)];
    noteCurrentlySounding[static_cast<size_t>(note)] = false;

    // Only fire key-release noise if this note was actually sounding (prevents duplicate noteOff artifacts)
    if (wasSounding && (liveArticulation.releaseNoiseType != ReleaseNoiseType::PianoDamper || !sustainDown))
        triggerReleaseNoiseVoice(note, lastNoteVelocities[static_cast<size_t>(note)]);

    // Remove from held-note stack
    for (int i = 0; i < heldNoteCount; ++i)
    {
        if (heldNotes[static_cast<size_t>(i)].note == note)
        {
            for (int j = i; j < heldNoteCount - 1; ++j)
                heldNotes[static_cast<size_t>(j)] = heldNotes[static_cast<size_t>(j + 1)];
            --heldNoteCount;
            break;
        }
    }

    if (sustainDown)
    {
        sustainedPendingOff[static_cast<size_t>(note)] = true;
        return;
    }

    if (liveArticulation.legatoMode == LegatoMode::Poly)
    {
        triggerLayersNoteOff(note);
        return;
    }

    // Mono / Legato release
    if (heldNoteCount > 0)
    {
        const auto& prev = heldNotes[static_cast<size_t>(heldNoteCount - 1)];
        targetPitchMidi = static_cast<float>(prev.note);
        if (liveArticulation.portamentoMs <= 0.5f)
            currentPitchMidi = targetPitchMidi;

        if (liveArticulation.legatoMode == LegatoMode::Mono || liveArticulation.retriggerOnLegato)
        {
            if (activeMonoNote >= 0)
                triggerLayersNoteOff(activeMonoNote);
            activeMonoNote = prev.note;
            triggerLayersNoteOn(prev.note, prev.velocity, currentRrPitchCents, currentRrBrightMult, currentRrLevelMult);
        }
    }
    else
    {
        if (activeMonoNote >= 0)
        {
            triggerLayersNoteOff(activeMonoNote);
            activeMonoNote = -1;
        }
        triggerLayersNoteOff(note);
    }
}

void HybridInstrument::allNotesOff() noexcept
{
    heldNoteCount = 0;
    activeMonoNote = -1;
    sustainDown = false;
    noteCurrentlySounding.fill(false);
    sustainedPendingOff.fill(false);

    const int count = activeLayerCount.load(std::memory_order_acquire);
    for (int i = 0; i < count; ++i)
    {
        auto& layer = layers[static_cast<size_t>(i)];
        layer.noteSounding.fill(false);
        layer.activeTransposedNote.fill(-1);
        if (layer.sf2Ready && layer.sf2)
            layer.sf2->allNotesOff();
        if (layer.synth)
            layer.synth->allNotesOff();
    }
}

void HybridInstrument::setPitchWheel(int pitchWheel14Bit) noexcept
{
    const int clamped = juce::jlimit(0, 16383, pitchWheel14Bit);
    pitchWheelNorm = (clamped >= 8192)
        ? static_cast<float>(clamped - 8192) / 8191.0f
        : static_cast<float>(clamped - 8192) / 8192.0f;
}

void HybridInstrument::setPitchBendRange(float semitones) noexcept
{
    pitchBendRangeSemitones = clampFinite(semitones, 0.0f, 24.0f, 2.0f);
}

void HybridInstrument::setModWheel(float mod01) noexcept
{
    modWheelNorm = clampFinite(mod01, 0.0f, 1.0f, 0.0f);
}

void HybridInstrument::setExpression(float expr01) noexcept
{
    expressionNorm = clampFinite(expr01, 0.0f, 1.0f, 1.0f);
}

void HybridInstrument::setSustainPedal(bool down) noexcept
{
    const bool wasDown = sustainDown;
    sustainDown = down;

    const int count = activeLayerCount.load(std::memory_order_acquire);
    for (int i = 0; i < count; ++i)
    {
        auto& layer = layers[static_cast<size_t>(i)];
        if (!layer.active)
            continue;
        if (layer.sf2Ready && layer.sf2)
            layer.sf2->handleMidiControlChange(64, down ? 127 : 0);
        else if (layer.synth)
            layer.synth->setController(64, down ? 127 : 0);
    }

    if (wasDown && !down)
    {
        for (int n = 0; n < 128; ++n)
        {
            if (sustainedPendingOff[static_cast<size_t>(n)])
            {
                sustainedPendingOff[static_cast<size_t>(n)] = false;
                if (liveArticulation.releaseNoiseType == ReleaseNoiseType::PianoDamper)
                    triggerReleaseNoiseVoice(n, lastNoteVelocities[static_cast<size_t>(n)]);
                triggerLayersNoteOff(n);
            }
        }
    }
}

void HybridInstrument::handleControlChange(int ccNumber, int ccValue) noexcept
{
    const int val = juce::jlimit(0, 127, ccValue);
    switch (ccNumber)
    {
        case 1:
            setModWheel(static_cast<float>(val) / 127.0f);
            break;
        case 11:
            setExpression(static_cast<float>(val) / 127.0f);
            break;
        case 64:
            setSustainPedal(val >= 64);
            break;
        case 120:
        case 123:
            allNotesOff();
            break;
        default:
            break;
    }
}

void HybridInstrument::pushLayerPitchExpression(float totalPitchOffsetSemitones) noexcept
{
    const int count = activeLayerCount.load(std::memory_order_acquire);
    for (int i = 0; i < count; ++i)
    {
        auto& layer = layers[static_cast<size_t>(i)];
        if (!layer.active || !layer.spec.enabled)
            continue;

        const float layerOffsetSemi = totalPitchOffsetSemitones + (layer.spec.detuneCents + currentRrPitchCents) * 0.01f;
        const float norm24 = juce::jlimit(-1.0f, 1.0f, layerOffsetSemi / 24.0f);

        if (layer.sf2Ready && layer.sf2)
        {
            const int pw14 = juce::jlimit(0, 16383, 8192 + static_cast<int>(std::lround(norm24 * 8191.0f)));
            layer.sf2->setPitchWheel(pw14);
        }
        else if (layer.synth)
        {
            layer.synth->setPitchBendNormalized(norm24);
        }
    }
}

void HybridInstrument::renderNextBlock(juce::AudioBuffer<float>& buffer, int startSample, int numSamples) noexcept
{
    if (numSamples <= 0 || buffer.getNumChannels() == 0)
        return;

    const int safeSamples = juce::jmin(numSamples, buffer.getNumSamples() - startSample);
    if (safeSamples <= 0)
        return;

    // Clear target output slice first
    for (int ch = 0; ch < buffer.getNumChannels(); ++ch)
        buffer.clear(ch, startSample, safeSamples);

    const float dtBlock = static_cast<float>(safeSamples) / static_cast<float>(sampleRate);

    // 1. Update Legato / Portamento pitch glide
    if (liveArticulation.legatoMode != LegatoMode::Poly && std::abs(targetPitchMidi - currentPitchMidi) > 1.0e-4f)
    {
        if (liveArticulation.portamentoMs <= 0.5f)
        {
            currentPitchMidi = targetPitchMidi;
        }
        else
        {
            const float tau = juce::jmax(0.002f, liveArticulation.portamentoMs * 0.001f * 0.35f);
            const float alpha = 1.0f - std::exp(-dtBlock / tau);
            currentPitchMidi += (targetPitchMidi - currentPitchMidi) * alpha;
        }
    }

    // 2. Update Expressive Vibrato LFO (with fade-in delay + CC1 mod-wheel depth)
    const float totalVibCents = liveArticulation.vibratoDepthCents + modWheelNorm * liveArticulation.vibratoModWheelDepthCents;
    float vibOffsetSemi = 0.0f;
    if (totalVibCents > 0.05f && (heldNoteCount > 0 || sustainDown))
    {
        vibratoDelayElapsedSec += dtBlock;
        const float delaySec = liveArticulation.vibratoDelayMs * 0.001f;
        const float targetEnv = (modWheelNorm > 0.05f || vibratoDelayElapsedSec >= delaySec) ? 1.0f : 0.0f;
        const float rampRate = 1.0f - std::exp(-dtBlock / 0.14f);
        vibratoEnv += (targetEnv - vibratoEnv) * rampRate;

        vibratoPhase += kTwoPi * liveArticulation.vibratoRateHz * dtBlock;
        if (vibratoPhase >= kTwoPi)
            vibratoPhase = std::fmod(vibratoPhase, kTwoPi);

        vibOffsetSemi = (std::sin(vibratoPhase) * totalVibCents * vibratoEnv) * 0.01f;
    }
    else
    {
        vibratoEnv *= std::exp(-dtBlock / 0.05f);
    }

    // 3. Push unified pitch expression (glide offset + user pitch wheel + vibrato) to all active layers
    float glideOffsetSemi = 0.0f;
    if (liveArticulation.legatoMode != LegatoMode::Poly && activeMonoNote >= 0)
        glideOffsetSemi = currentPitchMidi - static_cast<float>(activeMonoNote);
    const float userBendSemi = pitchWheelNorm * pitchBendRangeSemitones;
    pushLayerPitchExpression(glideOffsetSemi + userBendSemi + vibOffsetSemi);

    // 4. Render and sum active layers (chunked safely by maxBlockSize so scratch never reallocates)
    const int count = activeLayerCount.load(std::memory_order_acquire);
    const bool soloActive = anyLayerSoloed.load(std::memory_order_acquire);

    int offset = 0;
    while (offset < safeSamples)
    {
        const int chunk = juce::jmin(maxBlockSize, safeSamples - offset);

        for (int i = 0; i < count; ++i)
        {
            auto& layer = layers[static_cast<size_t>(i)];
            if (!layer.active || !layer.spec.enabled)
                continue;
            if (soloActive && !layer.spec.solo)
                continue;
            if (layer.scratch.getNumSamples() < chunk)
                continue;

            layer.scratch.clear(0, chunk);

            if (layer.sf2Ready && layer.sf2)
                layer.sf2->renderNextBlock(layer.scratch, 0, chunk);
            else if (layer.synth)
                layer.synth->renderNextBlock(layer.scratch, 0, chunk);
            else
                continue;

            // Per-layer TPT lowpass tone filter + constant-power stereo pan + level
            const float layerGain = dbToGainSafe(layer.spec.levelDb);
            const float panAngle = (layer.spec.pan + 1.0f) * 0.25f * kPi;
            const float gainL = layerGain * std::cos(panAngle) * 1.41421356f;
            const float gainR = layerGain * std::sin(panAngle) * 1.41421356f;
            const bool applyFilter = (layer.lastAppliedCutoffHz < 19500.0f || layer.spec.filterResonance > 0.12f);

            const float* srcL = layer.scratch.getReadPointer(0);
            const float* srcR = layer.scratch.getReadPointer(1);
            float* dstL = buffer.getWritePointer(0, startSample + offset);
            float* dstR = buffer.getNumChannels() > 1 ? buffer.getWritePointer(1, startSample + offset) : nullptr;

            for (int s = 0; s < chunk; ++s)
            {
                float l = srcL[s];
                float r = srcR[s];
                if (applyFilter)
                {
                    l = layer.filterL.processSample(0, l);
                    r = layer.filterR.processSample(0, r);
                }
                dstL[s] += l * gainL;
                if (dstR != nullptr)
                    dstR[s] += r * gainR;
            }
        }

        offset += chunk;
    }

    // 5. Add polyphonic key-release noise transients
    renderReleaseNoiseInto(buffer, startSample, safeSamples);

    // 6. Post-sum 3-band stereo Modal / Formant Acoustic Body Resonator + Master Gain + Soft Ceiling + Scope Tap
    const bool bodyActive = (liveBodySpec.preset != BodyResonatorPreset::Off && liveBodySpec.mix > 0.001f);
    const float wetMix = bodyActive ? liveBodySpec.mix : 0.0f;
    const float dryMix = 1.0f - wetMix;
    const float masterGain = masterLinearGain.load(std::memory_order_relaxed) * (0.25f + 0.75f * expressionNorm);

    auto* outL = buffer.getWritePointer(0, startSample);
    auto* outR = buffer.getNumChannels() > 1 ? buffer.getWritePointer(1, startSample) : nullptr;

    uint32_t wPos = scopeWritePos.load(std::memory_order_relaxed);
    float peakAbs = 0.0f;

    for (int s = 0; s < safeSamples; ++s)
    {
        float l = outL[s];
        float r = (outR != nullptr) ? outR[s] : l;

        if (bodyActive)
        {
            float bl = l;
            float br = r;
            bodyBands[0].processSample(bl, br);
            bodyBands[1].processSample(bl, br);
            bodyBands[2].processSample(bl, br);
            l = l * dryMix + bl * wetMix;
            r = r * dryMix + br * wetMix;
        }

        l *= masterGain;
        r *= masterGain;

        // Soft finite ceiling prevents harsh digital clipping when stacking 4 loud layers
        if (!std::isfinite(l)) l = 0.0f;
        if (!std::isfinite(r)) r = 0.0f;
        l = std::tanh(l * 0.85f) * 1.17647f;
        r = std::tanh(r * 0.85f) * 1.17647f;

        outL[s] = l;
        if (outR != nullptr)
            outR[s] = r;

        const float mono = 0.5f * (l + r);
        scopeRing[wPos & (kScopeRingSize - 1)] = mono;
        ++wPos;
        peakAbs = juce::jmax(peakAbs, std::abs(mono));
    }

    scopeWritePos.store(wPos, std::memory_order_release);
    if (peakAbs > 1.0e-4f)
        scopeHasSignal.store(true, std::memory_order_relaxed);
    sampleClock += static_cast<uint64_t>(safeSamples);
}

bool HybridInstrument::copyScopeSamples(float* dest, int numSamples) const noexcept
{
    if (dest == nullptr || numSamples <= 0)
        return false;

    const int n = juce::jmin(numSamples, kScopeRingSize);
    const uint32_t endPos = scopeWritePos.load(std::memory_order_acquire);
    const uint32_t startPos = endPos - static_cast<uint32_t>(n);

    for (int i = 0; i < n; ++i)
        dest[i] = scopeRing[(startPos + static_cast<uint32_t>(i)) & (kScopeRingSize - 1)];

    return scopeHasSignal.load(std::memory_order_relaxed);
}

int HybridInstrument::getActiveReleaseNoiseVoiceCount() const noexcept
{
    int count = 0;
    for (const auto& v : releaseVoices)
    {
        if (v.active)
            ++count;
    }
    return count;
}

} // namespace mmg
