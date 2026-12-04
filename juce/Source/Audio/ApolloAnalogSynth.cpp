/*
  ==============================================================================

    ApolloAnalogSynth.cpp

    Built-in Expressive Virtual-Analog DSP Synthesizer ("Apollo Analog").
    Pure JUCE C++ implementation (juce_audio_basics + juce_dsp).

  ==============================================================================
*/

#include "ApolloAnalogSynth.h"

#include <algorithm>
#include <cmath>

namespace mmg
{

namespace
{
    constexpr double kTwoPi = 6.283185307179586476925286766559;
    constexpr double kPi    = 3.1415926535897932384626433832795;

    constexpr std::array<float, ApolloAnalogSynth::kMaxVoices> kPolyPanOffsets = {
        -0.75f, 0.75f, -0.40f, 0.40f, -1.00f, 1.00f, -0.20f, 0.20f
    };

    inline float sanitizeAndClamp(float sample) noexcept
    {
        if (!std::isfinite(sample))
            return 0.0f;
        return juce::jlimit(-1.0f, 1.0f, sample);
    }

    inline float softClipAnalog(float x, float drive) noexcept
    {
        if (drive <= 1.001f)
            return x;
        const float norm = std::tanh(drive);
        return (norm > 1.0e-5f) ? (std::tanh(x * drive) / norm) : x;
    }
} // namespace

//==============================================================================
// BiquadFilter & DcBlocker helpers
//==============================================================================

void ApolloAnalogSynth::BiquadFilter::configurePeaking(double sampleRate,
                                                       float freqHz,
                                                       float q,
                                                       float gainDb) noexcept
{
    if (sampleRate <= 0.0 || std::abs(gainDb) < 0.05f || freqHz <= 20.0f)
    {
        enabled = false;
        b0 = 1.0f;
        b1 = 0.0f;
        b2 = 0.0f;
        a1 = 0.0f;
        a2 = 0.0f;
        return;
    }

    const double clampedFreq = juce::jlimit(40.0, sampleRate * 0.42, static_cast<double>(freqHz));
    const double clampedQ    = juce::jlimit(0.3, 8.0, static_cast<double>(q));
    const double aAmp        = std::pow(10.0, static_cast<double>(gainDb) / 40.0);
    const double w0          = kTwoPi * clampedFreq / sampleRate;
    const double cosW0       = std::cos(w0);
    const double alpha       = std::sin(w0) / (2.0 * clampedQ);

    const double nb0 = 1.0 + alpha * aAmp;
    const double nb1 = -2.0 * cosW0;
    const double nb2 = 1.0 - alpha * aAmp;
    const double na0 = 1.0 + alpha / aAmp;
    const double na1 = -2.0 * cosW0;
    const double na2 = 1.0 - alpha / aAmp;

    if (std::abs(na0) < 1.0e-9)
    {
        enabled = false;
        return;
    }

    const double invA0 = 1.0 / na0;
    b0 = static_cast<float>(nb0 * invA0);
    b1 = static_cast<float>(nb1 * invA0);
    b2 = static_cast<float>(nb2 * invA0);
    a1 = static_cast<float>(na1 * invA0);
    a2 = static_cast<float>(na2 * invA0);
    enabled = true;
}

void ApolloAnalogSynth::DcBlocker::setSampleRate(double sampleRate) noexcept
{
    const double safeSr = (sampleRate > 1000.0) ? sampleRate : 44100.0;
    // ~14 Hz high-pass pole for clean DC removal without touching 30 Hz sub bass
    const double pole = 1.0 - (kTwoPi * 14.0 / safeSr);
    r = static_cast<float>(juce::jlimit(0.90, 0.9995, pole));
}

//==============================================================================
// Curated Factory Preset Table (8 studio-grade patches matching catalog.v1)
//==============================================================================

const std::array<ApolloAnalogSynth::PresetParams, ApolloAnalogSynth::kNumFactoryPresets>&
ApolloAnalogSynth::getPresetTable()
{
    static const std::array<PresetParams, kNumFactoryPresets> table = {{
        // 0: analog:gfunk_whine_lead
        // Silky West Coast sine + soft triangle monophonic legato lead with 65ms glide,
        // smooth 24dB ladder filter (~3400Hz), delayed natural vibrato, subtle chorus.
        {
            "analog:gfunk_whine_lead",
            "G-Funk Whine Lead",
            "Lead",
            "whine_lead",
            true,   // monophonic
            true,   // alwaysGlide
            65.0f,  // glideMs

            OscWave::Sine,     0.72f, 0.50f,  0.0f,
            OscWave::Triangle, 0.28f, 0.50f,  2.5f, 0.0f,
            0.0f,   // subSineMix
            0.0f,   // bellTransientMix
            0.06f,  // bellDecaySec

            0.012f, 0.160f, 0.88f, 0.180f, // amp ADSR

            3400.0f, 0.15f, 1.12f, 450.0f, 0.55f, 0.25f, // filter cutoff/res/drive/env/key/vel
            0.025f,  0.220f, 0.65f, 0.200f,              // filter ADSR

            5.3f, 0.220f, 0.240f, 0.18f, 0.55f, // vibrato rate/delay/ramp/base/CC1
            2.0f, 20.0f,                         // analog pitch drift cents / filter drift Hz

            0.0f, 0.0f, 1.0f,                    // presence peak disabled (pure silky tone)

            0.22f, 0.55f, 0.22f, 8.5f, 0.08f,    // subtle stereo chorus
            0.0f,   // stereoSpread (mono voice, chorus gives gentle width)
            1.10f,  // gentle warmth
            0.66f   // outputGain
        },

        // 1: analog:moog_sub_bass
        // Monophonic legato punchy PolyBLEP saw + -1 oct sub sine, 32ms glide,
        // resonant 24dB Moog ladder (~420Hz + snappy +1600Hz 180ms pluck), dry tight mono.
        {
            "analog:moog_sub_bass",
            "Moog Sub Bass",
            "Bass",
            "moog_bass",
            true,   // monophonic
            true,   // alwaysGlide
            32.0f,  // glideMs

            OscWave::Saw,      0.64f, 0.50f,  0.0f,
            OscWave::Triangle, 0.16f, 0.50f, -2.0f, 0.0f,
            0.60f,  // subSineMix (-1 oct deep sub foundation)
            0.0f,
            0.05f,

            0.003f, 0.220f, 0.84f, 0.110f, // amp ADSR

            420.0f, 0.32f, 1.45f, 1600.0f, 0.35f, 0.45f,
            0.003f, 0.180f, 0.16f, 0.130f,

            4.8f, 0.450f, 0.300f, 0.0f, 0.25f,
            1.5f, 12.0f,

            0.0f, 0.0f, 1.0f,

            0.0f, 0.50f, 0.15f, 7.0f, 0.0f, // chorus bypassed for mono-focused low end
            0.0f,   // stereoSpread (strictly mono-focused)
            1.35f,  // warm analog saturation
            0.60f
        },

        // 2: analog:warm_analog_pad
        // 8-voice polyphonic detuned dual PolyBLEP saw + triangle (+/- 6 cents),
        // slow breathing attack (280ms) & release (650ms), warm 24dB ladder (~1650Hz),
        // lush stereo chorus (~0.42), organic analog pitch drift.
        {
            "analog:warm_analog_pad",
            "Warm Analog Pad",
            "Pad",
            "warm_pad",
            false,  // 8-voice polyphonic
            false,
            0.0f,

            OscWave::Saw,      0.52f, 0.50f, -6.0f,
            OscWave::Triangle, 0.48f, 0.50f,  6.0f, 0.0f,
            0.0f,
            0.0f,
            0.05f,

            0.280f, 0.450f, 0.82f, 0.650f,

            1650.0f, 0.18f, 1.18f, 950.0f, 0.40f, 0.30f,
            0.420f,  0.800f, 0.55f, 0.700f,

            4.6f, 0.500f, 0.400f, 0.06f, 0.35f,
            4.5f, 45.0f,

            0.0f, 0.0f, 1.0f,

            0.42f, 0.45f, 0.45f, 11.0f, 0.14f,
            0.40f,  // wide poly voice stereo spread
            1.15f,
            0.46f
        },

        // 3: analog:poly_synth_brass
        // 8-voice polyphonic punchy detuned dual saws (+/- 8 cents),
        // brassy filter envelope punch (28ms attack, 240ms decay, 0.45 sustain), warm width.
        {
            "analog:poly_synth_brass",
            "Poly Synth Brass",
            "Brass",
            "brass_stabs",
            false,  // 8-voice polyphonic
            false,
            0.0f,

            OscWave::Saw, 0.56f, 0.50f, -8.0f,
            OscWave::Saw, 0.52f, 0.50f,  8.0f, 0.0f,
            0.0f,
            0.0f,
            0.05f,

            0.012f, 0.260f, 0.78f, 0.240f,

            850.0f, 0.24f, 1.32f, 2800.0f, 0.50f, 0.55f,
            0.028f, 0.240f, 0.45f, 0.220f,

            5.2f, 0.350f, 0.250f, 0.04f, 0.35f,
            3.5f, 30.0f,

            0.0f, 0.0f, 1.0f,

            0.28f, 0.62f, 0.28f, 9.0f, 0.10f,
            0.34f,
            1.26f,
            0.44f
        },

        // 4: analog:talkbox_lead
        // Monophonic legato expressive resonant pulse + saw with vocal mid-band presence,
        // 55ms glide, expressive vibrato (CC1), warm saturation.
        {
            "analog:talkbox_lead",
            "Talkbox Lead",
            "Lead",
            "talkbox_lead",
            true,   // monophonic
            true,   // alwaysGlide
            55.0f,  // glideMs

            OscWave::Pulse, 0.56f, 0.36f, -3.0f,
            OscWave::Saw,   0.44f, 0.50f,  3.0f, 0.0f,
            0.0f,
            0.0f,
            0.05f,

            0.010f, 0.160f, 0.86f, 0.170f,

            1950.0f, 0.46f, 1.55f, 1450.0f, 0.55f, 0.40f,
            0.018f,  0.260f, 0.58f, 0.180f,

            5.6f, 0.160f, 0.200f, 0.20f, 0.65f,
            2.5f, 25.0f,

            1150.0f, 4.2f, 1.6f, // vocal formant mid-band presence

            0.18f, 0.60f, 0.20f, 7.5f, 0.06f,
            0.0f,
            1.45f,  // warm saturation
            0.50f
        },

        // 5: analog:classic_saw_lead
        // Monophonic legato bright dual-saw lead (+/- 5 cents), 40ms glide,
        // crisp 24dB ladder filter + stereo chorus.
        {
            "analog:classic_saw_lead",
            "Classic Saw Lead",
            "Lead",
            "synth_lead",
            true,   // monophonic
            true,   // alwaysGlide
            40.0f,  // glideMs

            OscWave::Saw, 0.56f, 0.50f, -5.0f,
            OscWave::Saw, 0.50f, 0.50f,  5.0f, 0.0f,
            0.0f,
            0.0f,
            0.05f,

            0.006f, 0.180f, 0.85f, 0.180f,

            2800.0f, 0.24f, 1.30f, 2400.0f, 0.60f, 0.45f,
            0.008f,  0.240f, 0.55f, 0.180f,

            5.4f, 0.200f, 0.220f, 0.14f, 0.55f,
            2.5f, 22.0f,

            0.0f, 0.0f, 1.0f,

            0.30f, 0.70f, 0.30f, 8.5f, 0.12f,
            0.0f,
            1.28f,
            0.58f
        },

        // 6: analog:funk_clav_synth
        // 8-voice polyphonic snappy pulse (PW=0.22) + triangle,
        // ultra-fast percussive filter pluck (2ms attack, 160ms decay, 0.12 sustain), dry punch.
        {
            "analog:funk_clav_synth",
            "Funk Clav Synth",
            "Keys",
            "clav",
            false,  // 8-voice polyphonic
            false,
            0.0f,

            OscWave::Pulse,    0.68f, 0.22f, 0.0f,
            OscWave::Triangle, 0.32f, 0.50f, 2.0f, 0.0f,
            0.0f,
            0.0f,
            0.04f,

            0.002f, 0.220f, 0.28f, 0.095f,

            520.0f, 0.34f, 1.38f, 4200.0f, 0.50f, 0.65f,
            0.002f, 0.160f, 0.12f, 0.090f,

            5.0f, 0.400f, 0.250f, 0.0f, 0.28f,
            1.5f, 15.0f,

            1800.0f, 2.2f, 1.2f, // crisp clavinet bite

            0.0f, 0.50f, 0.15f, 7.0f, 0.0f, // tight dry funk punch (no chorus)
            0.10f,
            1.25f,
            0.36f
        },

        // 7: analog:lofi_warm_keys
        // 8-voice polyphonic warm sine + soft triangle electric keys,
        // subtle organic pitch drift (+/- 4 cents), gentle bell-like attack, warm chorus.
        {
            "analog:lofi_warm_keys",
            "Lo-Fi Warm Keys",
            "Keys",
            "electric_piano",
            false,  // 8-voice polyphonic
            false,
            0.0f,

            OscWave::Sine,     0.64f, 0.50f, -2.0f,
            OscWave::Triangle, 0.36f, 0.50f,  2.0f, 0.0f,
            0.0f,
            0.18f,  // gentle bell-like tine attack harmonic (+12 semitones)
            0.075f, // 75ms bell decay

            0.005f, 0.680f, 0.42f, 0.380f,

            2100.0f, 0.12f, 1.15f, 1100.0f, 0.45f, 0.50f,
            0.004f,  0.380f, 0.32f, 0.320f,

            4.2f, 0.450f, 0.350f, 0.05f, 0.32f,
            4.0f, 28.0f,

            0.0f, 0.0f, 1.0f,

            0.32f, 0.48f, 0.34f, 10.5f, 0.10f,
            0.28f,
            1.14f,
            0.40f
        }
    }};

    return table;
}

int ApolloAnalogSynth::findPresetIndexById(const juce::String& presetId)
{
    const auto normalized = presetId.trim().toLowerCase();
    if (normalized.isEmpty())
        return -1;

    const auto& table = getPresetTable();
    for (int i = 0; i < kNumFactoryPresets; ++i)
    {
        if (normalized == table[static_cast<size_t>(i)].id)
            return i;
    }
    return -1;
}

//==============================================================================
// Static Preset Discovery & Role Matching
//==============================================================================

bool ApolloAnalogSynth::isApolloAnalogId(const juce::String& instrumentId)
{
    const auto normalized = instrumentId.trim().toLowerCase();
    return normalized.startsWith("analog:") && normalized.length() > 7;
}

std::vector<ApolloAnalogSynth::PresetInfo> ApolloAnalogSynth::getFactoryPresets()
{
    const auto& table = getPresetTable();
    std::vector<PresetInfo> result;
    result.reserve(static_cast<size_t>(kNumFactoryPresets));

    for (const auto& p : table)
    {
        result.push_back(PresetInfo{
            juce::String(p.id),
            juce::String(p.displayName),
            juce::String(p.family),
            juce::String(p.canonicalRole)
        });
    }
    return result;
}

juce::String ApolloAnalogSynth::suggestPresetForRole(const juce::String& roleOrTrackName,
                                                     const juce::String& genre)
{
    const auto raw = roleOrTrackName.trim();
    if (raw.isEmpty())
        return {};

    // Direct analog preset ID pass-through
    const int directIdx = findPresetIndexById(raw);
    if (directIdx >= 0)
        return juce::String(getPresetTable()[static_cast<size_t>(directIdx)].id);

    const auto role = raw.toLowerCase();
    const auto g = genre.trim().toLowerCase();

    // Never hijack drums, percussion, vocals, acoustic guitar, or orchestral strings
    if (role.contains("drum") || role.contains("kick") || role.contains("snare")
        || role.contains("hat") || role.contains("clap") || role.contains("perc")
        || role.contains("cymbal") || role.contains("tom") || role.contains("808_kit")
        || role.contains("vocal") || role.contains("vox") || role.contains("choir")
        || role.contains("guitar") || role.contains("violin") || role.contains("cello")
        || role.contains("acoustic_piano") || role.contains("grand_piano")
        || role.contains("acoustic_bass") || role.contains("upright"))
    {
        return {};
    }

    // G-Funk Whine Lead
    if (role.contains("whine") || role.contains("gfunk") || role.contains("g-funk")
        || role.contains("g_funk") || role.contains("west_coast") || role.contains("westcoast"))
    {
        return "analog:gfunk_whine_lead";
    }

    // Talkbox Lead
    if (role.contains("talkbox") || role.contains("talk_box") || role.contains("vocoder"))
    {
        return "analog:talkbox_lead";
    }

    // Funk Clav Synth
    if (role.contains("clav") || role.contains("funk_key") || role.contains("synth_pluck"))
    {
        return "analog:funk_clav_synth";
    }

    // Poly Synth Brass
    if (role.contains("brass") || role.contains("stab") || role.contains("horn")
        || role.contains("polysynth"))
    {
        return "analog:poly_synth_brass";
    }

    // Warm Analog Pad
    if (role.contains("pad") || role.contains("atmosphere") || role.contains("ambient")
        || role.contains("drone") || role.contains("swell") || role.contains("texture"))
    {
        return "analog:warm_analog_pad";
    }

    // Moog Sub Bass
    if (role.contains("moog") || role.contains("synth_bass") || role.contains("synthbass")
        || role.contains("sub_bass") || role.contains("subbass") || role.contains("analog_bass")
        || role.contains("bass_synth") || role.contains("funk_bass") || role == "sub"
        || role.contains("bass"))
    {
        return "analog:moog_sub_bass";
    }

    // Leads (genre-aware selection between G-Funk Whine and Classic Saw)
    if (role.contains("lead") || role.contains("melody") || role.contains("solo"))
    {
        if (g.contains("g_funk") || g.contains("gfunk") || g.contains("g-funk")
            || g.contains("west") || g.contains("funk"))
        {
            return "analog:gfunk_whine_lead";
        }
        return "analog:classic_saw_lead";
    }

    // Lo-Fi Warm Keys / Electric Piano / Warm Keys
    if (role.contains("lofi") || role.contains("lo-fi") || role.contains("lo_fi")
        || role.contains("warm_key") || role.contains("analog_key") || role.contains("synth_key")
        || role.contains("electric_piano") || role.contains("epiano") || role.contains("rhodes")
        || role.contains("wurlitzer") || role == "ep" || role == "keys")
    {
        return "analog:lofi_warm_keys";
    }

    return {};
}

//==============================================================================
// Construction & Lifecycle
//==============================================================================

ApolloAnalogSynth::ApolloAnalogSynth()
{
    // Seed per-voice analog drift oscillators with distinct deterministic phases
    for (int i = 0; i < kMaxVoices; ++i)
    {
        auto& v = voices[static_cast<size_t>(i)];
        v.driftPhaseA = 0.137 * static_cast<double>(i + 1);
        v.driftPhaseB = 0.293 * static_cast<double>(i + 2);
    }

    requestedPresetIndex.store(0, std::memory_order_release);
    prepare(44100.0, kInternalBlockSize);
}

void ApolloAnalogSynth::prepare(double sampleRate, int maxBlockSize)
{
    currentSampleRate = (sampleRate > 1000.0) ? sampleRate : 44100.0;
    preparedMaxBlockSize = std::max(kInternalBlockSize, std::max(1, maxBlockSize));

    // ~10ms exponential smoothing coefficient for pitch bend, mod wheel, volume, expression, CC74
    controlSmootherCoeff = static_cast<float>(1.0 - std::exp(-1.0 / (0.010 * currentSampleRate)));

    juce::dsp::ProcessSpec monoSpec;
    monoSpec.sampleRate = currentSampleRate;
    monoSpec.maximumBlockSize = static_cast<juce::uint32>(kInternalBlockSize);
    monoSpec.numChannels = 1;

    for (auto& v : voices)
    {
        v.ampEnv.setSampleRate(currentSampleRate);
        v.filterEnv.setSampleRate(currentSampleRate);
        v.filter.prepare(monoSpec);
        v.filter.setMode(juce::dsp::LadderFilterMode::LPF24);
    }

    chorusL.prepare(monoSpec);
    chorusR.prepare(monoSpec);

    dcBlockerL.setSampleRate(currentSampleRate);
    dcBlockerR.setSampleRate(currentSampleRate);

    const int idx = juce::jlimit(0, kNumFactoryPresets - 1,
                                 requestedPresetIndex.load(std::memory_order_acquire));
    applyPresetParameters(idx);
    resetAudioStateInternal();
}

void ApolloAnalogSynth::reset()
{
    pitchWheelAtomic.store(8192, std::memory_order_relaxed);
    modWheelAtomic.store(0, std::memory_order_relaxed);
    expressionAtomic.store(127, std::memory_order_relaxed);
    sustainAtomic.store(false, std::memory_order_relaxed);
    portamentoEnabledAtomic.store(false, std::memory_order_relaxed);
    portamentoTimeAtomic.store(-1, std::memory_order_relaxed);
    cutoffCcAtomic.store(64, std::memory_order_relaxed);

    enqueueEvent(EventKind::Reset, 0, 0.0f);
}

bool ApolloAnalogSynth::loadPresetById(const juce::String& presetId)
{
    const int idx = findPresetIndexById(presetId);
    if (idx < 0)
        return false;

    requestedPresetIndex.store(idx, std::memory_order_release);
    return true;
}

juce::String ApolloAnalogSynth::getCurrentPresetId() const
{
    const int idx = juce::jlimit(0, kNumFactoryPresets - 1,
                                 requestedPresetIndex.load(std::memory_order_acquire));
    return juce::String(getPresetTable()[static_cast<size_t>(idx)].id);
}

ApolloAnalogSynth::PresetInfo ApolloAnalogSynth::getCurrentPresetInfo() const
{
    const int idx = juce::jlimit(0, kNumFactoryPresets - 1,
                                 requestedPresetIndex.load(std::memory_order_acquire));
    const auto& p = getPresetTable()[static_cast<size_t>(idx)];
    return PresetInfo{
        juce::String(p.id),
        juce::String(p.displayName),
        juce::String(p.family),
        juce::String(p.canonicalRole)
    };
}

//==============================================================================
// Public Lock-Free MIDI & Parameter Entry Points
//==============================================================================

void ApolloAnalogSynth::noteOn(int midiNote, float velocity)
{
    const int clampedNote = juce::jlimit(0, 127, midiNote);
    const float clampedVel = juce::jlimit(0.0f, 1.0f, std::isfinite(velocity) ? velocity : 0.0f);
    if (clampedVel <= 0.0f)
    {
        noteOff(clampedNote);
        return;
    }
    enqueueEvent(EventKind::NoteOn, clampedNote, clampedVel);
}

void ApolloAnalogSynth::noteOff(int midiNote)
{
    const int clampedNote = juce::jlimit(0, 127, midiNote);
    enqueueEvent(EventKind::NoteOff, clampedNote, 0.0f);
}

void ApolloAnalogSynth::allNotesOff()
{
    sustainAtomic.store(false, std::memory_order_relaxed);
    enqueueEvent(EventKind::AllNotesOff, 0, 0.0f);
}

void ApolloAnalogSynth::allSoundOff()
{
    sustainAtomic.store(false, std::memory_order_relaxed);
    enqueueEvent(EventKind::AllSoundOff, 0, 0.0f);
}

void ApolloAnalogSynth::setPitchBend(int pitchWheelValue14Bit)
{
    const int clamped = juce::jlimit(0, 16383, pitchWheelValue14Bit);
    pitchWheelAtomic.store(clamped, std::memory_order_relaxed);

    const float bipolar = (clamped >= 8192)
        ? (static_cast<float>(clamped - 8192) / 8191.0f)
        : (static_cast<float>(clamped - 8192) / 8192.0f);
    enqueueEvent(EventKind::PitchBend, clamped, juce::jlimit(-1.0f, 1.0f, bipolar));
}

void ApolloAnalogSynth::setPitchBendNormalized(float bipolarValue)
{
    const float clamped = juce::jlimit(-1.0f, 1.0f, std::isfinite(bipolarValue) ? bipolarValue : 0.0f);
    const int raw14 = (clamped >= 0.0f)
        ? juce::jlimit(8192, 16383, 8192 + static_cast<int>(std::lround(clamped * 8191.0f)))
        : juce::jlimit(0, 8192, 8192 + static_cast<int>(std::lround(clamped * 8192.0f)));
    pitchWheelAtomic.store(raw14, std::memory_order_relaxed);
    enqueueEvent(EventKind::PitchBend, raw14, clamped);
}

void ApolloAnalogSynth::setPitchBendRange(float semitones)
{
    const float clamped = juce::jlimit(0.0f, 24.0f, std::isfinite(semitones) ? semitones : 2.0f);
    pitchRangeAtomic.store(clamped, std::memory_order_relaxed);
    enqueueEvent(EventKind::PitchRange, 0, clamped);
}

void ApolloAnalogSynth::setController(int ccNumber, int ccValue)
{
    const int cc = juce::jlimit(0, 127, ccNumber);
    const int val = juce::jlimit(0, 127, ccValue);

    switch (cc)
    {
        case 1:   modWheelAtomic.store(val, std::memory_order_relaxed); break;
        case 5:   portamentoTimeAtomic.store(val, std::memory_order_relaxed); break;
        case 11:  expressionAtomic.store(val, std::memory_order_relaxed); break;
        case 64:  sustainAtomic.store(val >= 64, std::memory_order_relaxed); break;
        case 65:  portamentoEnabledAtomic.store(val >= 64, std::memory_order_relaxed); break;
        case 74:  cutoffCcAtomic.store(val, std::memory_order_relaxed); break;
        case 120:
        case 123: sustainAtomic.store(false, std::memory_order_relaxed); break;
        case 121:
            pitchWheelAtomic.store(8192, std::memory_order_relaxed);
            modWheelAtomic.store(0, std::memory_order_relaxed);
            expressionAtomic.store(127, std::memory_order_relaxed);
            sustainAtomic.store(false, std::memory_order_relaxed);
            portamentoEnabledAtomic.store(false, std::memory_order_relaxed);
            portamentoTimeAtomic.store(-1, std::memory_order_relaxed);
            cutoffCcAtomic.store(64, std::memory_order_relaxed);
            break;
        default: break;
    }

    enqueueEvent(EventKind::ControlChange, cc, static_cast<float>(val));
}

void ApolloAnalogSynth::setGain(float newGain) noexcept
{
    const float safe = std::isfinite(newGain) ? juce::jlimit(0.0f, 4.0f, newGain) : 1.0f;
    masterGainAtomic.store(safe, std::memory_order_relaxed);
}

//==============================================================================
// Lock-Free Ring Buffer
//==============================================================================

void ApolloAnalogSynth::enqueueEvent(EventKind kind, int param1, float param2) noexcept
{
    const uint32_t write = eventWriteIdx.load(std::memory_order_relaxed);
    const uint32_t read  = eventReadIdx.load(std::memory_order_acquire);
    const uint32_t next  = (write + 1u) & kEventQueueMask;

    if (next == read)
        return; // Queue full; drop gracefully without blocking audio thread

    eventQueue[write] = PendingEvent{ kind, param1, param2 };
    eventWriteIdx.store(next, std::memory_order_release);
}

void ApolloAnalogSynth::drainPendingEvents() noexcept
{
    uint32_t read = eventReadIdx.load(std::memory_order_relaxed);
    const uint32_t write = eventWriteIdx.load(std::memory_order_acquire);

    while (read != write)
    {
        const PendingEvent ev = eventQueue[read];
        read = (read + 1u) & kEventQueueMask;
        eventReadIdx.store(read, std::memory_order_release);

        switch (ev.kind)
        {
            case EventKind::NoteOn:
                triggerNoteOnAudio(ev.param1, ev.param2);
                break;
            case EventKind::NoteOff:
                triggerNoteOffAudio(ev.param1);
                break;
            case EventKind::AllNotesOff:
                triggerAllNotesOffAudio();
                break;
            case EventKind::AllSoundOff:
                triggerAllSoundOffAudio();
                break;
            case EventKind::PitchBend:
                pitchBendTarget = juce::jlimit(-1.0f, 1.0f, ev.param2);
                break;
            case EventKind::PitchRange:
                pitchRangeSemitones = juce::jlimit(0.0f, 24.0f, ev.param2);
                break;
            case EventKind::ControlChange:
                handleControlChangeAudio(ev.param1, static_cast<int>(ev.param2));
                break;
            case EventKind::Reset:
                resetAudioStateInternal();
                break;
        }
    }
}

void ApolloAnalogSynth::handleMidiMessage(const juce::MidiMessage& msg) noexcept
{
    if (msg.isNoteOn())
    {
        const float vel = msg.getFloatVelocity();
        if (vel > 0.0f)
            triggerNoteOnAudio(msg.getNoteNumber(), vel);
        else
            triggerNoteOffAudio(msg.getNoteNumber());
    }
    else if (msg.isNoteOff())
    {
        triggerNoteOffAudio(msg.getNoteNumber());
    }
    else if (msg.isPitchWheel())
    {
        const int raw = juce::jlimit(0, 16383, msg.getPitchWheelValue());
        pitchWheelAtomic.store(raw, std::memory_order_relaxed);
        pitchBendTarget = (raw >= 8192)
            ? (static_cast<float>(raw - 8192) / 8191.0f)
            : (static_cast<float>(raw - 8192) / 8192.0f);
    }
    else if (msg.isController())
    {
        const int cc = msg.getControllerNumber();
        const int val = msg.getControllerValue();
        switch (cc)
        {
            case 1:   modWheelAtomic.store(val, std::memory_order_relaxed); break;
            case 5:   portamentoTimeAtomic.store(val, std::memory_order_relaxed); break;
            case 11:  expressionAtomic.store(val, std::memory_order_relaxed); break;
            case 64:  sustainAtomic.store(val >= 64, std::memory_order_relaxed); break;
            case 65:  portamentoEnabledAtomic.store(val >= 64, std::memory_order_relaxed); break;
            case 74:  cutoffCcAtomic.store(val, std::memory_order_relaxed); break;
            case 120:
            case 123: sustainAtomic.store(false, std::memory_order_relaxed); break;
            default: break;
        }
        handleControlChangeAudio(cc, val);
    }
    else if (msg.isAllNotesOff())
    {
        sustainAtomic.store(false, std::memory_order_relaxed);
        triggerAllNotesOffAudio();
    }
    else if (msg.isAllSoundOff())
    {
        sustainAtomic.store(false, std::memory_order_relaxed);
        triggerAllSoundOffAudio();
    }
}

//==============================================================================
// Preset Sync & Internal Reset (Audio Thread, Zero Allocations)
//==============================================================================

void ApolloAnalogSynth::syncPresetOnAudioThread() noexcept
{
    const int reqIdx = juce::jlimit(0, kNumFactoryPresets - 1,
                                    requestedPresetIndex.load(std::memory_order_acquire));
    if (reqIdx != activePresetIndex)
    {
        applyPresetParameters(reqIdx);
    }
}

void ApolloAnalogSynth::applyPresetParameters(int presetIdx) noexcept
{
    const int clampedIdx = juce::jlimit(0, kNumFactoryPresets - 1, presetIdx);
    const bool switchingMode = (activePresetIndex >= 0)
        && (activePreset.monophonic != getPresetTable()[static_cast<size_t>(clampedIdx)].monophonic);

    activePresetIndex = clampedIdx;
    activePreset = getPresetTable()[static_cast<size_t>(clampedIdx)];

    juce::ADSR::Parameters ampParams;
    ampParams.attack  = activePreset.ampAttackSec;
    ampParams.decay   = activePreset.ampDecaySec;
    ampParams.sustain = activePreset.ampSustain;
    ampParams.release = activePreset.ampReleaseSec;

    juce::ADSR::Parameters filtParams;
    filtParams.attack  = activePreset.filterAttackSec;
    filtParams.decay   = activePreset.filterDecaySec;
    filtParams.sustain = activePreset.filterSustain;
    filtParams.release = activePreset.filterReleaseSec;

    const float safeRes   = juce::jlimit(0.0f, 0.90f, activePreset.filterResonance);
    const float safeDrive = juce::jlimit(1.0f, 3.5f, activePreset.filterDrive);

    for (int i = 0; i < kMaxVoices; ++i)
    {
        auto& v = voices[static_cast<size_t>(i)];
        v.ampEnv.setParameters(ampParams);
        v.filterEnv.setParameters(filtParams);
        v.filter.setMode(juce::dsp::LadderFilterMode::LPF24);
        v.filter.setResonance(safeRes);
        v.filter.setDrive(safeDrive);

        if (activePreset.monophonic || activePreset.stereoSpread <= 0.001f)
        {
            v.panL = 0.70710678f;
            v.panR = 0.70710678f;
        }
        else
        {
            const float pan = juce::jlimit(-0.85f, 0.85f,
                                           kPolyPanOffsets[static_cast<size_t>(i)] * activePreset.stereoSpread);
            const float angle = (pan + 1.0f) * static_cast<float>(kPi * 0.25);
            v.panL = std::cos(angle);
            v.panR = std::sin(angle);
        }

        if (switchingMode && activePreset.monophonic && i > 0)
        {
            v.active = false;
            v.sustainedByPedal = false;
            v.ampEnv.reset();
            v.filterEnv.reset();
        }
    }

    if (switchingMode)
        monoStackCount = 0;

    // Configure optional mid-band presence shaping (Talkbox / Clav)
    presenceL.configurePeaking(currentSampleRate, activePreset.presenceFreqHz,
                               activePreset.presenceQ, activePreset.presenceGainDb);
    presenceR.configurePeaking(currentSampleRate, activePreset.presenceFreqHz,
                               activePreset.presenceQ, activePreset.presenceGainDb);
    presenceL.reset();
    presenceR.reset();

    // Configure dual-LFO stereo analog chorus (offset L/R rate and centre delay for true width)
    const float safeRate  = juce::jlimit(0.05f, 10.0f, activePreset.chorusRateHz);
    const float safeDepth = juce::jlimit(0.0f, 1.0f, activePreset.chorusDepth);
    const float safeDelay = juce::jlimit(2.0f, 35.0f, activePreset.chorusCentreDelayMs);
    const float safeFb    = juce::jlimit(-0.5f, 0.5f, activePreset.chorusFeedback);
    const float safeMix   = juce::jlimit(0.0f, 1.0f, activePreset.chorusMix);

    chorusL.setRate(safeRate);
    chorusL.setDepth(safeDepth);
    chorusL.setCentreDelay(safeDelay);
    chorusL.setFeedback(safeFb);
    chorusL.setMix(safeMix);

    chorusR.setRate(juce::jlimit(0.05f, 10.0f, safeRate * 1.17f));
    chorusR.setDepth(safeDepth);
    chorusR.setCentreDelay(juce::jlimit(2.0f, 35.0f, safeDelay + 2.1f));
    chorusR.setFeedback(safeFb);
    chorusR.setMix(safeMix);

    updateActiveVoiceCountAtomic();
}

void ApolloAnalogSynth::resetAudioStateInternal() noexcept
{
    for (auto& v : voices)
    {
        v.active = false;
        v.sustainedByPedal = false;
        v.midiNote = -1;
        v.velocity = 0.0f;
        v.targetVelocity = 0.0f;
        v.phase1 = 0.0;
        v.phase2 = 0.0;
        v.phaseSub = 0.0;
        v.phaseBell = 0.0;
        v.bellEnv = 0.0f;
        v.vibratoPhase = 0.0;
        v.noteAgeSec = 0.0;
        v.ampEnv.reset();
        v.filterEnv.reset();
        v.filter.reset();
    }

    monoStackCount = 0;
    lastPlayedMidiNote = -1;
    voiceAgeCounter = 0;

    resetControllersAudio();

    presenceL.reset();
    presenceR.reset();
    chorusL.reset();
    chorusR.reset();
    dcBlockerL.reset();
    dcBlockerR.reset();

    activeVoiceCountAtomic.store(0, std::memory_order_relaxed);
}

void ApolloAnalogSynth::resetControllersAudio() noexcept
{
    pitchBendTarget = 0.0f;
    pitchBendSmoothed = 0.0f;
    modWheelTarget = 0.0f;
    modWheelSmoothed = 0.0f;
    volumeTarget = 1.0f;
    volumeSmoothed = 1.0f;
    expressionTarget = 1.0f;
    expressionSmoothed = 1.0f;
    cutoffCcTarget = 64.0f;
    cutoffCcSmoothed = 64.0f;
    sustainPedalDown = false;
    portamentoEnabled = false;
    portamentoTimeOverrideCc = -1;
}

//==============================================================================
// Voice Management & MIDI Performance Logic (Audio Thread)
//==============================================================================

float ApolloAnalogSynth::getEffectiveGlideSeconds() const noexcept
{
    if (portamentoTimeOverrideCc >= 0)
    {
        if (portamentoTimeOverrideCc == 0)
            return 0.0f;
        // Musical exponential curve: CC1 -> 5ms, CC64 -> ~65ms, CC127 -> 800ms
        const float norm = static_cast<float>(portamentoTimeOverrideCc - 1) / 126.0f;
        return 0.005f * std::pow(160.0f, norm);
    }

    if (activePreset.glideMs > 0.0f)
        return activePreset.glideMs * 0.001f;

    // Polyphonic preset with CC65 Portamento On and no explicit CC5 override: gentle 45ms glide
    return portamentoEnabled ? 0.045f : 0.0f;
}

float ApolloAnalogSynth::computeVoiceTargetCutoff(const Voice& v,
                                                  float filterEnvValue,
                                                  float filterDriftHz) const noexcept
{
    // CC74 live cutoff modulation: 64 = neutral (1.0x), 0 = -3 octaves, 127 = +3 octaves
    const float ccNorm = (cutoffCcSmoothed - 64.0f) / 63.0f;
    const float ccMult = std::pow(2.0f, ccNorm * 3.0f);

    // Subtle mod-wheel brightness shimmer (keeps leads expressive on CC1 swells)
    const float modMult = 1.0f + modWheelSmoothed * 0.14f;

    // Keyboard tracking centered around Middle C (MIDI 60)
    const float keyOffsetOctaves = static_cast<float>(v.currentMidiNote - 60.0) / 12.0f;
    const float keyTrackMult = std::pow(2.0f, keyOffsetOctaves * activePreset.filterKeyTrack);

    const float baseCutoff = activePreset.filterCutoffHz * ccMult * modMult * keyTrackMult;
    const float velScale = (1.0f - activePreset.velocityToFilter)
                         + (activePreset.velocityToFilter * v.velocity);
    const float envOffset = filterEnvValue * activePreset.filterEnvDepthHz * velScale;

    const float maxSafeHz = std::min(18000.0f, static_cast<float>(currentSampleRate * 0.42));
    return juce::jlimit(60.0f, maxSafeHz, baseCutoff + envOffset + filterDriftHz);
}

void ApolloAnalogSynth::triggerNoteOnAudio(int midiNote, float velocity) noexcept
{
    syncPresetOnAudioThread();

    const int note = juce::jlimit(0, 127, midiNote);
    const float vel = juce::jlimit(0.01f, 1.0f, velocity);

    if (activePreset.monophonic)
    {
        auto& v = voices[0];
        const bool wasLegatoHeld = (monoStackCount > 0) && v.active && v.ampEnv.isActive();

        // Remove any duplicate entry of this note from the mono stack
        for (int i = 0; i < monoStackCount; ++i)
        {
            if (monoStack[static_cast<size_t>(i)].note == note)
            {
                for (int j = i; j + 1 < monoStackCount; ++j)
                    monoStack[static_cast<size_t>(j)] = monoStack[static_cast<size_t>(j + 1)];
                --monoStackCount;
                break;
            }
        }

        // Push new note onto top of mono stack (drop oldest if full)
        if (monoStackCount >= static_cast<int>(kMonoStackCapacity))
        {
            for (int j = 0; j + 1 < monoStackCount; ++j)
                monoStack[static_cast<size_t>(j)] = monoStack[static_cast<size_t>(j + 1)];
            --monoStackCount;
        }
        monoStack[static_cast<size_t>(monoStackCount++)] = MonoNoteEntry{ note, vel, false };

        const bool shouldGlide = (lastPlayedMidiNote >= 0)
            && (wasLegatoHeld || activePreset.alwaysGlide || portamentoEnabled)
            && (getEffectiveGlideSeconds() > 0.0005f);

        v.midiNote = note;
        v.targetMidiNote = static_cast<double>(note);
        v.sustainedByPedal = false;
        v.ageOrder = ++voiceAgeCounter;

        if (wasLegatoHeld)
        {
            // True legato glide: preserve oscillator phases, envelope continuity, and vibrato
            v.targetVelocity = vel;
            if (!shouldGlide)
                v.currentMidiNote = static_cast<double>(note);
        }
        else
        {
            const bool voiceWasAudible = v.active && v.ampEnv.isActive();
            if (shouldGlide)
            {
                if (!voiceWasAudible)
                    v.currentMidiNote = static_cast<double>(lastPlayedMidiNote);
            }
            else
            {
                v.currentMidiNote = static_cast<double>(note);
            }

            v.active = true;
            v.velocity = vel;
            v.targetVelocity = vel;
            v.noteAgeSec = 0.0;
            v.bellEnv = (activePreset.bellTransientMix > 0.001f) ? 1.0f : 0.0f;

            if (!voiceWasAudible)
            {
                v.phase1 = 0.0;
                v.phase2 = 0.0;
                v.phaseSub = 0.0;
                v.phaseBell = 0.0;
                v.vibratoPhase = 0.0;

                // Snap filter cutoff cleanly on a silent voice start so fast plucks never lag
                const float initEnv = (activePreset.filterAttackSec <= 0.005f) ? 1.0f : 0.0f;
                v.filter.setCutoffFrequencyHz(computeVoiceTargetCutoff(v, initEnv, 0.0f));
                v.filter.reset();
            }

            v.ampEnv.noteOn();
            v.filterEnv.noteOn();
        }

        lastPlayedMidiNote = note;
        updateActiveVoiceCountAtomic();
        return;
    }

    // Polyphonic voice allocation (8 voices)
    int chosenIndex = -1;

    // 1) Reuse voice already playing the same MIDI note to avoid phase buildup
    for (int i = 0; i < kMaxVoices; ++i)
    {
        if (voices[static_cast<size_t>(i)].active && voices[static_cast<size_t>(i)].midiNote == note)
        {
            chosenIndex = i;
            break;
        }
    }

    // 2) First completely inactive voice
    if (chosenIndex < 0)
    {
        for (int i = 0; i < kMaxVoices; ++i)
        {
            if (!voices[static_cast<size_t>(i)].active)
            {
                chosenIndex = i;
                break;
            }
        }
    }

    // 3) Steal oldest voice (preferring voices already releasing or sustained)
    if (chosenIndex < 0)
    {
        uint64_t oldestAge = UINT64_MAX;
        for (int i = 0; i < kMaxVoices; ++i)
        {
            const auto& cand = voices[static_cast<size_t>(i)];
            if (cand.ageOrder < oldestAge)
            {
                oldestAge = cand.ageOrder;
                chosenIndex = i;
            }
        }
    }

    if (chosenIndex < 0)
        chosenIndex = 0;

    auto& v = voices[static_cast<size_t>(chosenIndex)];
    const bool wasFresh = !v.active;
    const bool shouldGlide = portamentoEnabled && (lastPlayedMidiNote >= 0)
                          && (getEffectiveGlideSeconds() > 0.0005f);

    v.active = true;
    v.sustainedByPedal = false;
    v.midiNote = note;
    v.ageOrder = ++voiceAgeCounter;
    v.velocity = vel;
    v.targetVelocity = vel;
    v.targetMidiNote = static_cast<double>(note);
    v.currentMidiNote = shouldGlide ? static_cast<double>(lastPlayedMidiNote)
                                    : static_cast<double>(note);
    v.noteAgeSec = 0.0;
    v.bellEnv = (activePreset.bellTransientMix > 0.001f) ? 1.0f : 0.0f;

    if (wasFresh)
    {
        v.phase1 = 0.0;
        v.phase2 = 0.0;
        v.phaseSub = 0.0;
        v.phaseBell = 0.0;
        v.vibratoPhase = 0.0;

        const float initEnv = (activePreset.filterAttackSec <= 0.005f) ? 1.0f : 0.0f;
        v.filter.setCutoffFrequencyHz(computeVoiceTargetCutoff(v, initEnv, 0.0f));
        v.filter.reset();
    }

    v.ampEnv.noteOn();
    v.filterEnv.noteOn();

    lastPlayedMidiNote = note;
    updateActiveVoiceCountAtomic();
}

void ApolloAnalogSynth::triggerNoteOffAudio(int midiNote) noexcept
{
    syncPresetOnAudioThread();
    const int note = juce::jlimit(0, 127, midiNote);

    if (activePreset.monophonic)
    {
        if (sustainPedalDown)
        {
            for (int i = 0; i < monoStackCount; ++i)
            {
                if (monoStack[static_cast<size_t>(i)].note == note)
                    monoStack[static_cast<size_t>(i)].sustained = true;
            }
            return;
        }

        bool removed = false;
        for (int i = 0; i < monoStackCount; ++i)
        {
            if (monoStack[static_cast<size_t>(i)].note == note)
            {
                for (int j = i; j + 1 < monoStackCount; ++j)
                    monoStack[static_cast<size_t>(j)] = monoStack[static_cast<size_t>(j + 1)];
                --monoStackCount;
                removed = true;
                break;
            }
        }

        if (!removed)
            return;

        auto& v = voices[0];
        if (monoStackCount > 0)
        {
            // Glide smoothly back to top remaining held note (last-note priority)
            const auto& top = monoStack[static_cast<size_t>(monoStackCount - 1)];
            v.midiNote = top.note;
            v.targetMidiNote = static_cast<double>(top.note);
            v.targetVelocity = top.velocity;
            if (getEffectiveGlideSeconds() <= 0.0005f)
                v.currentMidiNote = static_cast<double>(top.note);
            lastPlayedMidiNote = top.note;
        }
        else if (v.active)
        {
            v.ampEnv.noteOff();
            v.filterEnv.noteOff();
        }
        return;
    }

    // Polyphonic note off
    for (auto& v : voices)
    {
        if (v.active && v.midiNote == note)
        {
            if (sustainPedalDown)
            {
                v.sustainedByPedal = true;
            }
            else
            {
                v.ampEnv.noteOff();
                v.filterEnv.noteOff();
            }
        }
    }
}

void ApolloAnalogSynth::releaseSustainedNotesAudio() noexcept
{
    if (activePreset.monophonic)
    {
        int writePos = 0;
        for (int i = 0; i < monoStackCount; ++i)
        {
            if (!monoStack[static_cast<size_t>(i)].sustained)
                monoStack[static_cast<size_t>(writePos++)] = monoStack[static_cast<size_t>(i)];
        }
        monoStackCount = writePos;

        auto& v = voices[0];
        if (monoStackCount > 0)
        {
            const auto& top = monoStack[static_cast<size_t>(monoStackCount - 1)];
            v.midiNote = top.note;
            v.targetMidiNote = static_cast<double>(top.note);
            v.targetVelocity = top.velocity;
        }
        else if (v.active)
        {
            v.ampEnv.noteOff();
            v.filterEnv.noteOff();
        }
        return;
    }

    for (auto& v : voices)
    {
        if (v.active && v.sustainedByPedal)
        {
            v.sustainedByPedal = false;
            v.ampEnv.noteOff();
            v.filterEnv.noteOff();
        }
    }
}

void ApolloAnalogSynth::triggerAllNotesOffAudio() noexcept
{
    sustainPedalDown = false;
    monoStackCount = 0;

    for (auto& v : voices)
    {
        v.sustainedByPedal = false;
        if (v.active)
        {
            v.ampEnv.noteOff();
            v.filterEnv.noteOff();
        }
    }
}

void ApolloAnalogSynth::triggerAllSoundOffAudio() noexcept
{
    sustainPedalDown = false;
    monoStackCount = 0;

    for (auto& v : voices)
    {
        v.active = false;
        v.sustainedByPedal = false;
        v.midiNote = -1;
        v.ampEnv.reset();
        v.filterEnv.reset();
        v.filter.reset();
    }

    presenceL.reset();
    presenceR.reset();
    chorusL.reset();
    chorusR.reset();
    dcBlockerL.reset();
    dcBlockerR.reset();

    activeVoiceCountAtomic.store(0, std::memory_order_relaxed);
}

void ApolloAnalogSynth::handleControlChangeAudio(int ccNumber, int ccValue) noexcept
{
    const int val = juce::jlimit(0, 127, ccValue);

    switch (ccNumber)
    {
        case 1: // Mod Wheel
            modWheelTarget = static_cast<float>(val) / 127.0f;
            break;

        case 5: // Portamento Time
            portamentoTimeOverrideCc = val;
            break;

        case 7: // Channel Volume (squared taper for musical dB feel, 127 = unity)
        {
            const float norm = static_cast<float>(val) / 127.0f;
            volumeTarget = norm * norm;
            break;
        }

        case 11: // Expression (smooth musical taper, 127 = unity)
        {
            const float norm = static_cast<float>(val) / 127.0f;
            expressionTarget = norm * norm;
            break;
        }

        case 64: // Sustain Pedal
        {
            const bool nowDown = (val >= 64);
            if (sustainPedalDown && !nowDown)
            {
                sustainPedalDown = false;
                releaseSustainedNotesAudio();
            }
            else
            {
                sustainPedalDown = nowDown;
            }
            break;
        }

        case 65: // Portamento On/Off
            portamentoEnabled = (val >= 64);
            break;

        case 74: // Filter Cutoff / Brightness
            cutoffCcTarget = static_cast<float>(val);
            break;

        case 120: // All Sound Off
            triggerAllSoundOffAudio();
            break;

        case 121: // Reset All Controllers
            resetControllersAudio();
            break;

        case 123: // All Notes Off
            triggerAllNotesOffAudio();
            break;

        default:
            break;
    }
}

void ApolloAnalogSynth::updateActiveVoiceCountAtomic() noexcept
{
    int count = 0;
    for (const auto& v : voices)
    {
        if (v.active)
            ++count;
    }
    activeVoiceCountAtomic.store(count, std::memory_order_relaxed);
}

//==============================================================================
// Band-Limited PolyBLEP / PolyBLAMP Oscillators
//==============================================================================

float ApolloAnalogSynth::polyBlep(double t, double dt) noexcept
{
    if (dt <= 1.0e-9)
        return 0.0f;

    if (t < dt)
    {
        const double x = t / dt;
        return static_cast<float>(x + x - x * x - 1.0);
    }
    if (t > 1.0 - dt)
    {
        const double x = (t - 1.0) / dt;
        return static_cast<float>(x * x + x + x + 1.0);
    }
    return 0.0f;
}

float ApolloAnalogSynth::polyBlamp(double t, double dt) noexcept
{
    if (dt <= 1.0e-9)
        return 0.0f;

    if (t < dt)
    {
        const double u = 1.0 - (t / dt);
        return static_cast<float>((dt / 3.0) * u * u * u);
    }
    if (t > 1.0 - dt)
    {
        const double u = 1.0 - ((1.0 - t) / dt);
        return static_cast<float>((dt / 3.0) * u * u * u);
    }
    return 0.0f;
}

float ApolloAnalogSynth::generateOscillator(OscWave wave,
                                            double phase,
                                            double dt,
                                            float pulseWidth) noexcept
{
    switch (wave)
    {
        case OscWave::Sine:
            return static_cast<float>(std::sin(kTwoPi * phase));

        case OscWave::Triangle:
        {
            // Exact triangle with 2nd-order PolyBLAMP corner rounding at p=0.25 and p=0.75
            float tri = 0.0f;
            if (phase < 0.25)
                tri = static_cast<float>(4.0 * phase);
            else if (phase < 0.75)
                tri = static_cast<float>(2.0 - 4.0 * phase);
            else
                tri = static_cast<float>(4.0 * phase - 4.0);

            double tPeak = phase - 0.25;
            if (tPeak < 0.0)
                tPeak += 1.0;

            double tTrough = phase - 0.75;
            if (tTrough < 0.0)
                tTrough += 1.0;

            tri -= 4.0f * polyBlamp(tPeak, dt);
            tri += 4.0f * polyBlamp(tTrough, dt);
            return tri;
        }

        case OscWave::Saw:
        {
            float saw = static_cast<float>(2.0 * phase - 1.0);
            saw -= polyBlep(phase, dt);
            return saw;
        }

        case OscWave::Pulse:
        {
            const double pw = juce::jlimit(0.08, 0.92, static_cast<double>(pulseWidth));
            float pulse = (phase < pw) ? 1.0f : -1.0f;
            pulse += polyBlep(phase, dt);

            double shifted = phase - pw;
            if (shifted < 0.0)
                shifted += 1.0;
            pulse -= polyBlep(shifted, dt);

            // Remove DC bias caused by asymmetric duty cycle
            pulse -= static_cast<float>(2.0 * pw - 1.0);
            return pulse;
        }
    }
    return 0.0f;
}

double ApolloAnalogSynth::midiNoteToHz(double midiNote) noexcept
{
    const double clamped = juce::jlimit(-12.0, 140.0, midiNote);
    return 440.0 * std::pow(2.0, (clamped - 69.0) / 12.0);
}

//==============================================================================
// Audio Rendering (Zero Heap Allocations, Zero Blocking Locks)
//==============================================================================

void ApolloAnalogSynth::renderNextBlock(juce::AudioBuffer<float>& outputBuffer,
                                        const juce::MidiBuffer& midiMessages,
                                        int startSample,
                                        int numSamples)
{
    juce::ScopedNoDenormals noDenormals;

    const int totalBufferSamples = outputBuffer.getNumSamples();
    const int numChannels = outputBuffer.getNumChannels();
    if (numChannels <= 0 || numSamples <= 0 || startSample < 0
        || startSample + numSamples > totalBufferSamples)
    {
        return;
    }

    syncPresetOnAudioThread();
    drainPendingEvents();

    auto renderSegment = [&](int relStart, int relCount) noexcept
    {
        int offset = relStart;
        int remaining = relCount;
        while (remaining > 0)
        {
            const int chunk = std::min(remaining, kInternalBlockSize);
            renderSubBlock(mixScratchL.data(), mixScratchR.data(), chunk);

            const int dstStart = startSample + offset;
            if (numChannels >= 2)
            {
                float* outL = outputBuffer.getWritePointer(0, dstStart);
                float* outR = outputBuffer.getWritePointer(1, dstStart);
                for (int i = 0; i < chunk; ++i)
                {
                    outL[i] += mixScratchL[static_cast<size_t>(i)];
                    outR[i] += mixScratchR[static_cast<size_t>(i)];
                }
            }
            else
            {
                float* outMono = outputBuffer.getWritePointer(0, dstStart);
                for (int i = 0; i < chunk; ++i)
                {
                    outMono[i] += 0.5f * (mixScratchL[static_cast<size_t>(i)]
                                        + mixScratchR[static_cast<size_t>(i)]);
                }
            }

            offset += chunk;
            remaining -= chunk;
        }
    };

    int cursor = 0;
    for (const auto metadata : midiMessages)
    {
        int eventRelPos = metadata.samplePosition - startSample;
        if (eventRelPos >= numSamples)
            continue;
        if (eventRelPos < 0)
            eventRelPos = 0;

        if (eventRelPos > cursor)
        {
            renderSegment(cursor, eventRelPos - cursor);
            cursor = eventRelPos;
        }

        handleMidiMessage(metadata.getMessage());
    }

    if (cursor < numSamples)
        renderSegment(cursor, numSamples - cursor);

    updateActiveVoiceCountAtomic();
}

void ApolloAnalogSynth::renderNextBlock(juce::AudioBuffer<float>& outputBuffer,
                                        int startSample,
                                        int numSamples)
{
    static const juce::MidiBuffer kEmptyMidi;
    renderNextBlock(outputBuffer, kEmptyMidi, startSample, numSamples);
}

void ApolloAnalogSynth::processBlock(juce::AudioBuffer<float>& buffer,
                                     const juce::MidiBuffer& midiMessages)
{
    renderNextBlock(buffer, midiMessages, 0, buffer.getNumSamples());
}

void ApolloAnalogSynth::renderSubBlock(float* destL, float* destR, int numSamples) noexcept
{
    std::fill_n(destL, numSamples, 0.0f);
    std::fill_n(destR, numSamples, 0.0f);

    const double invSr = 1.0 / currentSampleRate;
    const float glideSec = getEffectiveGlideSeconds();
    // tau = glideSec / 3.0 so ~95% of the glide completes within glideSec
    const double glideCoeff = (glideSec > 0.0005f)
        ? (1.0 - std::exp(-invSr / (static_cast<double>(glideSec) / 3.0)))
        : 1.0;

    const float bellDecayCoeff = (activePreset.bellDecaySec > 0.001f)
        ? static_cast<float>(std::exp(-invSr / static_cast<double>(activePreset.bellDecaySec)))
        : 0.0f;

    const double osc1DetuneSemi = static_cast<double>(activePreset.osc1DetuneCents) * 0.01;
    const double osc2DetuneSemi = static_cast<double>(activePreset.osc2DetuneCents) * 0.01
                                + static_cast<double>(activePreset.osc2SemitoneOffset);

    const double vibratoInc = static_cast<double>(activePreset.vibratoRateHz) * invSr;
    const double driftIncA  = 0.23 * invSr;
    const double driftIncB  = 0.37 * invSr;

    // Advance global control smoothers once per sample across the block (store block average for filter)
    const float ctrlAlpha = 1.0f - std::pow(1.0f - controlSmootherCoeff, static_cast<float>(numSamples));
    pitchBendSmoothed  += (pitchBendTarget  - pitchBendSmoothed)  * ctrlAlpha;
    modWheelSmoothed   += (modWheelTarget   - modWheelSmoothed)   * ctrlAlpha;
    cutoffCcSmoothed   += (cutoffCcTarget   - cutoffCcSmoothed)   * ctrlAlpha;

    const double pitchBendSemi = static_cast<double>(pitchBendSmoothed * pitchRangeSemitones);

    bool anyVoiceAudible = false;

    for (int vi = 0; vi < kMaxVoices; ++vi)
    {
        auto& v = voices[static_cast<size_t>(vi)];
        if (!v.active)
            continue;

        anyVoiceAudible = true;

        // Compute organic analog micro-drift for this sub-block
        const double driftSample = 0.62 * std::sin(kTwoPi * v.driftPhaseA)
                                 + 0.38 * std::sin(kTwoPi * v.driftPhaseB);
        const double pitchDriftSemi = driftSample * static_cast<double>(activePreset.analogDriftCents) * 0.01;
        const float filterDriftHz   = static_cast<float>(driftSample) * activePreset.filterDriftHz;

        // Advance filter ADSR across this sub-block and sample representative level for ladder filter
        float filtEnvSum = 0.0f;
        for (int i = 0; i < numSamples; ++i)
            filtEnvSum += v.filterEnv.getNextSample();
        const float filtEnvAvg = filtEnvSum / static_cast<float>(numSamples);

        // Update 24dB Moog Ladder Filter cutoff smoothly
        const float targetCutoff = computeVoiceTargetCutoff(v, filtEnvAvg, filterDriftHz);
        v.filter.setCutoffFrequencyHz(targetCutoff);

        // Generate anti-aliased oscillator mix into voiceScratch
        for (int i = 0; i < numSamples; ++i)
        {
            // Continuous exponential portamento glide
            v.currentMidiNote += (v.targetMidiNote - v.currentMidiNote) * glideCoeff;
            v.velocity += (v.targetVelocity - v.velocity) * 0.01f;

            // Delayed vibrato bloom + immediate CC1 mod wheel vibrato
            double autoVibDepth = 0.0;
            if (activePreset.vibratoBaseSemitones > 0.0f
                && v.noteAgeSec > static_cast<double>(activePreset.vibratoDelaySec))
            {
                const double elapsed = v.noteAgeSec - static_cast<double>(activePreset.vibratoDelaySec);
                const double ramp = (activePreset.vibratoRampSec > 0.001f)
                    ? juce::jlimit(0.0, 1.0, elapsed / static_cast<double>(activePreset.vibratoRampSec))
                    : 1.0;
                autoVibDepth = ramp * static_cast<double>(activePreset.vibratoBaseSemitones);
            }
            const double modVibDepth = static_cast<double>(modWheelSmoothed * activePreset.vibratoModWheelSemitones);
            const double vibratoSemi = std::sin(kTwoPi * v.vibratoPhase) * (autoVibDepth + modVibDepth);

            const double baseNote = v.currentMidiNote + pitchBendSemi + vibratoSemi + pitchDriftSemi;

            const double freq1 = midiNoteToHz(baseNote + osc1DetuneSemi);
            const double dt1   = juce::jlimit(1.0e-7, 0.47, freq1 * invSr);
            float sample = activePreset.osc1Mix
                * generateOscillator(activePreset.osc1Wave, v.phase1, dt1, activePreset.osc1PulseWidth);
            v.phase1 += dt1;
            if (v.phase1 >= 1.0)
                v.phase1 -= std::floor(v.phase1);

            if (activePreset.osc2Mix > 0.0001f)
            {
                const double freq2 = midiNoteToHz(baseNote + osc2DetuneSemi);
                const double dt2   = juce::jlimit(1.0e-7, 0.47, freq2 * invSr);
                sample += activePreset.osc2Mix
                    * generateOscillator(activePreset.osc2Wave, v.phase2, dt2, activePreset.osc2PulseWidth);
                v.phase2 += dt2;
                if (v.phase2 >= 1.0)
                    v.phase2 -= std::floor(v.phase2);
            }

            if (activePreset.subSineMix > 0.0001f)
            {
                const double freqSub = midiNoteToHz(baseNote - 12.0);
                const double dtSub   = juce::jlimit(1.0e-7, 0.47, freqSub * invSr);
                sample += activePreset.subSineMix * static_cast<float>(std::sin(kTwoPi * v.phaseSub));
                v.phaseSub += dtSub;
                if (v.phaseSub >= 1.0)
                    v.phaseSub -= std::floor(v.phaseSub);
            }

            if (activePreset.bellTransientMix > 0.0001f && v.bellEnv > 1.0e-4f)
            {
                const double freqBell = midiNoteToHz(baseNote + 12.0);
                const double dtBell   = juce::jlimit(1.0e-7, 0.47, freqBell * invSr);
                sample += activePreset.bellTransientMix * v.bellEnv * v.velocity
                        * static_cast<float>(std::sin(kTwoPi * v.phaseBell));
                v.phaseBell += dtBell;
                if (v.phaseBell >= 1.0)
                    v.phaseBell -= std::floor(v.phaseBell);
                v.bellEnv *= bellDecayCoeff;
            }

            // Scale into LadderFilter sweet spot (keeps saturation LUT smooth and musical)
            voiceScratch[static_cast<size_t>(i)] = sample * 0.55f;

            v.vibratoPhase += vibratoInc;
            if (v.vibratoPhase >= 1.0)
                v.vibratoPhase -= 1.0;

            v.noteAgeSec += invSr;
        }

        // Advance slow organic drift phases for this sub-block
        v.driftPhaseA += driftIncA * static_cast<double>(numSamples);
        if (v.driftPhaseA >= 1.0)
            v.driftPhaseA -= std::floor(v.driftPhaseA);
        v.driftPhaseB += driftIncB * static_cast<double>(numSamples);
        if (v.driftPhaseB >= 1.0)
            v.driftPhaseB -= std::floor(v.driftPhaseB);

        // Run per-voice 24 dB/oct Moog Ladder Filter
        float* voicePtr = voiceScratch.data();
        juce::dsp::AudioBlock<float> voiceBlock(&voicePtr, 1, static_cast<size_t>(numSamples));
        juce::dsp::ProcessContextReplacing<float> filterCtx(voiceBlock);
        v.filter.process(filterCtx);

        // Apply per-sample amp ADSR + velocity + stereo pan and sum into stereo mix bus
        const float velGain = 0.25f + 0.75f * v.velocity;
        for (int i = 0; i < numSamples; ++i)
        {
            const float env = v.ampEnv.getNextSample();
            const float s = voiceScratch[static_cast<size_t>(i)] * env * velGain;
            destL[i] += s * v.panL;
            destR[i] += s * v.panR;
        }

        if (!v.ampEnv.isActive())
        {
            v.active = false;
            v.sustainedByPedal = false;
            v.midiNote = -1;
        }
    }

    // Optional mid-band vocal/clav presence peaking EQ
    if (presenceL.enabled && anyVoiceAudible)
    {
        for (int i = 0; i < numSamples; ++i)
        {
            destL[i] = presenceL.processSample(destL[i]);
            destR[i] = presenceR.processSample(destR[i]);
        }
    }

    // Dual-LFO Stereo Analog Chorus (bypassed completely on dry bass/clav presets)
    if (activePreset.chorusMix > 0.001f)
    {
        float* ptrL = destL;
        float* ptrR = destR;
        juce::dsp::AudioBlock<float> blockL(&ptrL, 1, static_cast<size_t>(numSamples));
        juce::dsp::AudioBlock<float> blockR(&ptrR, 1, static_cast<size_t>(numSamples));
        juce::dsp::ProcessContextReplacing<float> ctxL(blockL);
        juce::dsp::ProcessContextReplacing<float> ctxR(blockR);
        chorusL.process(ctxL);
        chorusR.process(ctxR);
    }

    // Final stage: volume/expression smoothing, gentle analog soft-clip, DC blocker, safety clamp
    const float presetAndMasterGain = activePreset.outputGain
                                    * masterGainAtomic.load(std::memory_order_relaxed);
    const float satDrive = activePreset.saturationDrive;

    for (int i = 0; i < numSamples; ++i)
    {
        volumeSmoothed     += (volumeTarget     - volumeSmoothed)     * controlSmootherCoeff;
        expressionSmoothed += (expressionTarget - expressionSmoothed) * controlSmootherCoeff;
        const float dynGain = presetAndMasterGain * volumeSmoothed * expressionSmoothed;

        float outL = softClipAnalog(destL[i] * dynGain, satDrive);
        float outR = softClipAnalog(destR[i] * dynGain, satDrive);

        outL = dcBlockerL.processSample(outL);
        outR = dcBlockerR.processSample(outR);

        destL[i] = sanitizeAndClamp(outL);
        destR[i] = sanitizeAndClamp(outR);
    }
}

} // namespace mmg
