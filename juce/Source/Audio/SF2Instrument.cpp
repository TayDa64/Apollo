/*
  ==============================================================================

    SF2Instrument.cpp
    
    Implementation of SF2 instrument using TinySoundFont.

  ==============================================================================
*/

// Include TSF implementation in this translation unit only
#define TSF_IMPLEMENTATION
#include "External/tsf.h"

#include "SF2Instrument.h"
#include <cmath>

namespace mmg
{

namespace
{
// Protects TinySoundFont's shared refCount in tsf_copy() / tsf_close().
juce::CriticalSection& getTsfRefCountLock()
{
    static juce::CriticalSection sharedLock;
    return sharedLock;
}

inline uint16_t expand7BitTo14Bit(int val) noexcept
{
    const uint16_t clamped = static_cast<uint16_t>(juce::jlimit(0, 127, val));
    return static_cast<uint16_t>((clamped << 7) | clamped);
}

inline uint16_t expandPanMsbTo14Bit(int val) noexcept
{
    const int clamped = juce::jlimit(0, 127, val);
    if (clamped == 64)
        return 8192u;
    return expand7BitTo14Bit(clamped);
}

inline float computeQuadraticChannelVolume(uint16_t vol14, uint16_t expr14) noexcept
{
    const float v = static_cast<float>(vol14) / 16383.0f;
    const float e = static_cast<float>(expr14) / 16383.0f;
    return std::pow(v * e, 2.0f);
}

inline float computeNormalizedChannelPan(uint16_t pan14) noexcept
{
    if (pan14 == 8192u)
        return 0.5f;
    return juce::jlimit(0.0f, 1.0f, static_cast<float>(pan14) / 16383.0f);
}
} // namespace

//==============================================================================
SF2Instrument::SF2Instrument()
{
    renderBuffer.resize(kDefaultPreallocatedFrames * 2, 0.0f);
}

SF2Instrument::~SF2Instrument()
{
    unload();
}

void SF2Instrument::initializeChannelStateLocked()
{
    if (soundFont == nullptr)
        return;

    // Pre-allocate TSF channel 0 off the audio thread so subsequent audio-thread
    // pitchwheel/CC calls never invoke malloc/realloc inside tsf_channel_init().
    tsf_channel_set_presetindex(soundFont, kDefaultChannel, activePreset.load(std::memory_order_acquire));
    resetChannelStateInPlaceLocked();
}

void SF2Instrument::rebuildPresetCacheLocked()
{
    std::vector<SF2PresetInfo> snapshot;
    if (soundFont != nullptr)
    {
        const int count = tsf_get_presetcount(soundFont);
        snapshot.reserve(static_cast<size_t>(juce::jmax(0, count)));
        for (int i = 0; i < count; ++i)
        {
            SF2PresetInfo info;
            info.index = i;
            info.bank = (soundFont->presets != nullptr) ? static_cast<int>(soundFont->presets[i].bank) : 0;
            info.presetNumber = (soundFont->presets != nullptr) ? static_cast<int>(soundFont->presets[i].preset) : i;
            const char* rawName = tsf_get_presetname(soundFont, i);
            info.name = (rawName != nullptr) ? juce::String(rawName) : juce::String();
            snapshot.push_back(std::move(info));
        }
    }

    const juce::ScopedLock cacheLock(presetCacheLock);
    cachedPresets = std::move(snapshot);
}

void SF2Instrument::clearPortamentoTuningLocked() noexcept
{
    portamentoOffsetSemitones = 0.0f;
    portamentoOffsetAtomic.store(0.0f, std::memory_order_relaxed);
    if (soundFont != nullptr && soundFont->channels != nullptr && activeModWheel == 0 && tuningModApplied)
    {
        tsf_channel_set_tuning(soundFont, kDefaultChannel, baseTuningSemitones);
        tuningModApplied = false;
    }
}

void SF2Instrument::applyQuadraticVolumeLocked() noexcept
{
    const float vol = computeQuadraticChannelVolume(audioVolume14, audioExpression14);
    channelVolumeAtomic.store(vol, std::memory_order_relaxed);
    if (soundFont != nullptr && soundFont->channels != nullptr)
        tsf_channel_set_volume(soundFont, kDefaultChannel, vol);
}

void SF2Instrument::applyChannelPanLocked() noexcept
{
    const float pan01 = computeNormalizedChannelPan(audioPan14);
    channelPanAtomic.store(pan01, std::memory_order_relaxed);
    if (soundFont != nullptr && soundFont->channels != nullptr)
        tsf_channel_set_pan(soundFont, kDefaultChannel, pan01);
}

void SF2Instrument::resetBrightnessFilterStateLocked() noexcept
{
    bfZ1L = 0.0f;
    bfZ2L = 0.0f;
    bfZ1R = 0.0f;
    bfZ2R = 0.0f;
}

void SF2Instrument::updateBrightnessFilterCoefficientsLocked() noexcept
{
    const int cc = juce::jlimit(0, 127, activeBrightness);
    const double sr = currentSampleRate;

    if (cc == 64 || sr <= 0.0)
    {
        bfB0 = 1.0f;
        bfB1 = 0.0f;
        bfB2 = 0.0f;
        bfA1 = 0.0f;
        bfA2 = 0.0f;
        if (brightnessFilterLastCc != 64)
            resetBrightnessFilterStateLocked();
        brightnessFilterLastCc = 64;
        brightnessFilterLastSr = sr;
        return;
    }

    if (cc == brightnessFilterLastCc && std::abs(sr - brightnessFilterLastSr) <= 0.5)
        return;

    if (brightnessFilterLastCc == 64 || std::abs(sr - brightnessFilterLastSr) > 0.5)
        resetBrightnessFilterStateLocked();

    constexpr double kInvSqrt2 = 0.7071067811865475;
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a0 = 1.0, a1 = 0.0, a2 = 0.0;

    if (cc < 64)
    {
        // Smooth warm 2nd-order Butterworth LPF: 550 Hz (CC74=0) -> 14 kHz (CC74=63)
        const double t = static_cast<double>(cc) / 64.0;
        const double fc = juce::jlimit(80.0, sr * 0.42, 550.0 * std::pow(14000.0 / 550.0, t));
        const double w0 = (2.0 * juce::MathConstants<double>::pi * fc) / sr;
        const double cosw0 = std::cos(w0);
        const double sinw0 = std::sin(w0);
        const double alpha = sinw0 / (2.0 * kInvSqrt2);

        a0 = 1.0 + alpha;
        b0 = (1.0 - cosw0) * 0.5;
        b1 = 1.0 - cosw0;
        b2 = (1.0 - cosw0) * 0.5;
        a1 = -2.0 * cosw0;
        a2 = 1.0 - alpha;
    }
    else
    {
        // Gentle air/presence RBJ High-Shelf up to +2.5 dB @ 3.2 kHz (CC74=65..127)
        const double norm = static_cast<double>(cc - 64) / 63.0;
        const double gainDb = 2.5 * norm;
        const double fc = juce::jlimit(200.0, sr * 0.42, 3200.0);
        const double A = std::pow(10.0, gainDb / 40.0);
        const double w0 = (2.0 * juce::MathConstants<double>::pi * fc) / sr;
        const double cosw0 = std::cos(w0);
        const double sinw0 = std::sin(w0);
        const double twoSqrtAAlpha = 2.0 * std::sqrt(A) * (sinw0 * kInvSqrt2);

        a0 = (A + 1.0) - (A - 1.0) * cosw0 + twoSqrtAAlpha;
        b0 = A * ((A + 1.0) + (A - 1.0) * cosw0 + twoSqrtAAlpha);
        b1 = -2.0 * A * ((A - 1.0) + (A + 1.0) * cosw0);
        b2 = A * ((A + 1.0) + (A - 1.0) * cosw0 - twoSqrtAAlpha);
        a1 = 2.0 * ((A - 1.0) - (A + 1.0) * cosw0);
        a2 = (A + 1.0) - (A - 1.0) * cosw0 - twoSqrtAAlpha;
    }

    const double invA0 = (std::abs(a0) > 1.0e-12) ? (1.0 / a0) : 1.0;
    bfB0 = static_cast<float>(b0 * invA0);
    bfB1 = static_cast<float>(b1 * invA0);
    bfB2 = static_cast<float>(b2 * invA0);
    bfA1 = static_cast<float>(a1 * invA0);
    bfA2 = static_cast<float>(a2 * invA0);
    brightnessFilterLastCc = cc;
    brightnessFilterLastSr = sr;
}

void SF2Instrument::applyBrightnessFilterLocked(int numFrames) noexcept
{
    if (activeBrightness == 64 || numFrames <= 0)
    {
        if (brightnessFilterLastCc != 64)
            updateBrightnessFilterCoefficientsLocked();
        return;
    }

    updateBrightnessFilterCoefficientsLocked();

    const float b0 = bfB0;
    const float b1 = bfB1;
    const float b2 = bfB2;
    const float a1 = bfA1;
    const float a2 = bfA2;
    float z1L = bfZ1L;
    float z2L = bfZ2L;
    float z1R = bfZ1R;
    float z2R = bfZ2R;

    float* data = renderBuffer.data();
    for (int i = 0; i < numFrames; ++i)
    {
        const size_t idx = static_cast<size_t>(i) * 2;

        const float inL = data[idx];
        const float outL = b0 * inL + z1L;
        z1L = b1 * inL - a1 * outL + z2L;
        z2L = b2 * inL - a2 * outL;
        data[idx] = outL;

        const float inR = data[idx + 1];
        const float outR = b0 * inR + z1R;
        z1R = b1 * inR - a1 * outR + z2R;
        z2R = b2 * inR - a2 * outR;
        data[idx + 1] = outR;
    }

    bfZ1L = (std::abs(z1L) < 1.0e-20f) ? 0.0f : z1L;
    bfZ2L = (std::abs(z2L) < 1.0e-20f) ? 0.0f : z2L;
    bfZ1R = (std::abs(z1R) < 1.0e-20f) ? 0.0f : z1R;
    bfZ2R = (std::abs(z2R) < 1.0e-20f) ? 0.0f : z2R;
}

void SF2Instrument::resetChannelStateInPlaceLocked() noexcept
{
    // Flush any pending MIDI events (including queued noteOns) cleanly on the consumer side
    const int pending = midiEventFifo.getNumReady();
    if (pending > 0)
    {
        const auto discardScope = midiEventFifo.read(pending);
        juce::ignoreUnused(discardScope);
    }

    activePresetDirty.store(false, std::memory_order_release);

    if (soundFont != nullptr && soundFont->channels != nullptr)
    {
        tsf_channel_midi_control(soundFont, kDefaultChannel, 121, 0);
        tsf_channel_set_sustain(soundFont, kDefaultChannel, 0);
        tsf_channel_set_pitchwheel(soundFont, kDefaultChannel, 8192);
        tsf_channel_set_pitchrange(soundFont, kDefaultChannel, 2.0f);
        tsf_channel_set_tuning(soundFont, kDefaultChannel, 0.0f);
        tsf_channel_midi_control(soundFont, kDefaultChannel, 74, 64);
        tsf_channel_set_presetindex(soundFont, kDefaultChannel, activePreset.load(std::memory_order_acquire));
    }

    pitchWheelAtomic.store(8192, std::memory_order_relaxed);
    pitchRangeAtomic.store(2.0f, std::memory_order_relaxed);
    modWheelAtomic.store(0, std::memory_order_relaxed);
    expressionAtomic.store(127, std::memory_order_relaxed);
    sustainActiveAtomic.store(false, std::memory_order_relaxed);
    portamentoEnabledAtomic.store(false, std::memory_order_relaxed);
    portamentoTimeAtomic.store(0, std::memory_order_relaxed);
    brightnessAtomic.store(64, std::memory_order_relaxed);
    volume14Atomic.store(16383u, std::memory_order_relaxed);
    expression14Atomic.store(16383u, std::memory_order_relaxed);
    pan14Atomic.store(8192u, std::memory_order_relaxed);
    channelVolumeAtomic.store(1.0f, std::memory_order_relaxed);
    channelPanAtomic.store(0.5f, std::memory_order_relaxed);
    rpnMsbAtomic.store(127, std::memory_order_relaxed);
    rpnLsbAtomic.store(127, std::memory_order_relaxed);
    rpnDataMsbAtomic.store(2, std::memory_order_relaxed);
    rpnDataLsbAtomic.store(0, std::memory_order_relaxed);
    portamentoOffsetAtomic.store(0.0f, std::memory_order_relaxed);
    heldNoteCountAtomic.store(0, std::memory_order_relaxed);
    activeVoiceCountAtomic.store(0, std::memory_order_relaxed);

    heldNotes.fill(0);
    heldNoteCount = 0;
    activeModWheel = 0;
    activePortamentoEnabled = false;
    activePortamentoTime = 0;
    activeBrightness = 64;
    audioVolume14 = 16383u;
    audioExpression14 = 16383u;
    audioPan14 = 8192u;
    lastMidiNote = -1;
    portamentoOffsetSemitones = 0.0f;
    vibratoPhase = 0.0;
    baseTuningSemitones = 0.0f;
    tuningModApplied = false;
    audioRpnMsb = 127;
    audioRpnLsb = 127;
    audioRpnDataMsb = 2;
    audioRpnDataLsb = 0;
    brightnessFilterLastCc = 64;
    bfB0 = 1.0f;
    bfB1 = 0.0f;
    bfB2 = 0.0f;
    bfA1 = 0.0f;
    bfA2 = 0.0f;
    resetBrightnessFilterStateLocked();
}

void SF2Instrument::enqueueMidiEvent(const MidiEvent& ev) noexcept
{
    const juce::SpinLock::ScopedLockType writeGuard(midiQueueWriteLock);
    const auto scope = midiEventFifo.write(1);
    if (scope.blockSize1 > 0)
    {
        midiEventBuffer[static_cast<size_t>(scope.startIndex1)] = ev;
    }
    else if (scope.blockSize2 > 0)
    {
        midiEventBuffer[static_cast<size_t>(scope.startIndex2)] = ev;
    }
}

void SF2Instrument::drainMidiEventsLocked() noexcept
{
    if (activePresetDirty.exchange(false, std::memory_order_acq_rel))
    {
        const int preset = activePreset.load(std::memory_order_acquire);
        if (soundFont != nullptr && soundFont->channels != nullptr)
            tsf_channel_set_presetindex(soundFont, kDefaultChannel, preset);
        lastMidiNote = -1;
        clearPortamentoTuningLocked();
    }

    int noteOnsInBlock = 0;
    const int numReady = midiEventFifo.getNumReady();
    if (numReady <= 0)
        return;

    const auto scope = midiEventFifo.read(numReady);
    for (int i = 0; i < scope.blockSize1; ++i)
        applyMidiEventLocked(midiEventBuffer[static_cast<size_t>(scope.startIndex1 + i)], noteOnsInBlock);
    for (int i = 0; i < scope.blockSize2; ++i)
        applyMidiEventLocked(midiEventBuffer[static_cast<size_t>(scope.startIndex2 + i)], noteOnsInBlock);
}

void SF2Instrument::applyMidiEventLocked(const MidiEvent& ev, int& noteOnsInBlock) noexcept
{
    switch (ev.kind)
    {
        case MidiEventKind::NoteOn:
        {
            const int note = ev.value1;
            const int channel = ev.channel;
            const float velocity = ev.floatValue;

            if (velocity <= 0.0f)
            {
                MidiEvent offEv;
                offEv.kind = MidiEventKind::NoteOff;
                offEv.channel = channel;
                offEv.value1 = note;
                applyMidiEventLocked(offEv, noteOnsInBlock);
                break;
            }

            if (note >= 0 && note < 128)
            {
                auto& count = heldNotes[static_cast<size_t>(note)];
                if (count < 255)
                {
                    ++count;
                    ++heldNoteCount;
                    heldNoteCountAtomic.store(heldNoteCount, std::memory_order_relaxed);
                }
            }

            ++noteOnsInBlock;

            // If channel is -1, use channel 0 with the active preset so TSF applies pitchwheel & CCs
            if (channel < 0)
            {
                // Guard polyphonic chords and simultaneous noteOns against channel-wide portamento detune
                const bool isPolyphonicChord = (heldNoteCount > 1) || (noteOnsInBlock > 1);
                if (isPolyphonicChord)
                {
                    clearPortamentoTuningLocked();
                }
                else if (activePortamentoEnabled && activePortamentoTime > 0
                         && lastMidiNote >= 0 && lastMidiNote != note)
                {
                    portamentoOffsetSemitones = juce::jlimit(
                        -24.0f, 24.0f, static_cast<float>(lastMidiNote - note));
                    portamentoOffsetAtomic.store(portamentoOffsetSemitones, std::memory_order_relaxed);
                    if (soundFont != nullptr && soundFont->channels != nullptr)
                    {
                        tsf_channel_set_tuning(soundFont, kDefaultChannel,
                                               baseTuningSemitones + portamentoOffsetSemitones);
                        tuningModApplied = true;
                    }
                }

                lastMidiNote = note;

                if (soundFont != nullptr)
                {
                    const int preset = activePreset.load(std::memory_order_acquire);
                    if (soundFont->channels != nullptr)
                    {
                        tsf_channel_set_presetindex(soundFont, kDefaultChannel, preset);
                        tsf_channel_note_on(soundFont, kDefaultChannel, note, velocity);
                    }
                    else
                    {
                        tsf_note_on(soundFont, preset, note, velocity);
                    }
                }
            }
            else if (soundFont != nullptr)
            {
                // Use channel as preset index (common for GM compatibility)
                tsf_note_on(soundFont, channel, note, velocity);
            }
            break;
        }

        case MidiEventKind::NoteOff:
        {
            const int note = ev.value1;
            const int channel = ev.channel;

            if (note >= 0 && note < 128)
            {
                auto& count = heldNotes[static_cast<size_t>(note)];
                if (count > 0)
                {
                    --count;
                    heldNoteCount = juce::jmax(0, heldNoteCount - 1);
                    heldNoteCountAtomic.store(heldNoteCount, std::memory_order_relaxed);
                }
            }

            if (soundFont != nullptr)
            {
                if (channel < 0)
                {
                    if (soundFont->channels != nullptr)
                        tsf_channel_note_off(soundFont, kDefaultChannel, note);
                    else
                        tsf_note_off(soundFont, activePreset.load(std::memory_order_acquire), note);
                }
                else
                {
                    tsf_note_off(soundFont, channel, note);
                }
            }
            break;
        }

        case MidiEventKind::ChokeNote:
        {
            const int note = ev.value1;
            const int channel = ev.channel;

            if (note >= 0 && note < 128)
            {
                auto& count = heldNotes[static_cast<size_t>(note)];
                if (count > 0)
                {
                    heldNoteCount = juce::jmax(0, heldNoteCount - static_cast<int>(count));
                    count = 0;
                    heldNoteCountAtomic.store(heldNoteCount, std::memory_order_relaxed);
                }
            }

            if (soundFont != nullptr && soundFont->voices != nullptr)
            {
                const int targetPreset = (channel < 0) ? activePreset.load(std::memory_order_acquire) : channel;
                struct tsf_voice* v = soundFont->voices;
                struct tsf_voice* vEnd = v + soundFont->voiceNum;
                for (; v != vEnd; ++v)
                {
                    if (v->playingPreset == targetPreset && v->playingKey == note)
                        tsf_voice_endquick(soundFont, v);
                }
            }
            break;
        }

        case MidiEventKind::PitchWheel:
        {
            if (soundFont != nullptr && soundFont->channels != nullptr)
            {
                const int pw = juce::jlimit(0, 16383, ev.value1);
                tsf_channel_set_pitchwheel(soundFont, kDefaultChannel, pw);
            }
            break;
        }

        case MidiEventKind::PitchRangeCents:
        {
            if (soundFont != nullptr && soundFont->channels != nullptr)
            {
                const float semitones = juce::jlimit(0.0f, 24.0f, static_cast<float>(ev.value1) * 0.01f);
                tsf_channel_set_pitchrange(soundFont, kDefaultChannel, semitones);
            }
            break;
        }

        case MidiEventKind::ControlChange:
        {
            const int cc = juce::jlimit(0, 127, ev.value1);
            const int val = juce::jlimit(0, 127, ev.value2);
            const bool hasTsfChannel = (soundFont != nullptr && soundFont->channels != nullptr);
            switch (cc)
            {
                case 1: // Modulation Wheel (Vibrato)
                    activeModWheel = val;
                    if (activeModWheel == 0 && std::abs(portamentoOffsetSemitones) <= 0.0005f
                        && tuningModApplied && hasTsfChannel)
                    {
                        tsf_channel_set_tuning(soundFont, kDefaultChannel, baseTuningSemitones);
                        tuningModApplied = false;
                    }
                    break;

                case 5: // Portamento Time
                    activePortamentoTime = val;
                    break;

                case 65: // Portamento On/Off
                    activePortamentoEnabled = (val >= 64);
                    if (!activePortamentoEnabled && std::abs(portamentoOffsetSemitones) > 0.0005f)
                        clearPortamentoTuningLocked();
                    break;

                case 7: // Channel Volume MSB (SF2/FluidSynth quadratic curve)
                    audioVolume14 = expand7BitTo14Bit(val);
                    applyQuadraticVolumeLocked();
                    break;

                case 39: // Channel Volume LSB
                    audioVolume14 = static_cast<uint16_t>((audioVolume14 & 0x3F80u) | static_cast<uint16_t>(val));
                    applyQuadraticVolumeLocked();
                    break;

                case 11: // Expression MSB (SF2/FluidSynth quadratic curve)
                    audioExpression14 = expand7BitTo14Bit(val);
                    applyQuadraticVolumeLocked();
                    break;

                case 43: // Expression LSB
                    audioExpression14 = static_cast<uint16_t>((audioExpression14 & 0x3F80u) | static_cast<uint16_t>(val));
                    applyQuadraticVolumeLocked();
                    break;

                case 10: // Pan MSB
                    audioPan14 = expandPanMsbTo14Bit(val);
                    applyChannelPanLocked();
                    break;

                case 42: // Pan LSB
                    audioPan14 = static_cast<uint16_t>((audioPan14 & 0x3F80u) | static_cast<uint16_t>(val));
                    applyChannelPanLocked();
                    break;

                case 74: // Brightness / Filter Cutoff (processed lock-free in renderNextBlock)
                    activeBrightness = val;
                    break;

                case 101: // RPN MSB
                    audioRpnMsb = val;
                    if (hasTsfChannel)
                        tsf_channel_midi_control(soundFont, kDefaultChannel, cc, val);
                    break;

                case 100: // RPN LSB
                    audioRpnLsb = val;
                    if (hasTsfChannel)
                        tsf_channel_midi_control(soundFont, kDefaultChannel, cc, val);
                    break;

                case 98: // NRPN LSB
                case 99: // NRPN MSB
                    audioRpnMsb = 127;
                    audioRpnLsb = 127;
                    if (hasTsfChannel)
                        tsf_channel_midi_control(soundFont, kDefaultChannel, cc, val);
                    break;

                case 6: // Data Entry MSB
                    if (audioRpnMsb == 0 && audioRpnLsb == 0)
                    {
                        audioRpnDataMsb = val;
                        audioRpnDataLsb = 0;
                        const float semitones = juce::jlimit(0.0f, 24.0f, static_cast<float>(val));
                        if (hasTsfChannel)
                            tsf_channel_set_pitchrange(soundFont, kDefaultChannel, semitones);
                    }
                    else if (hasTsfChannel)
                    {
                        tsf_channel_midi_control(soundFont, kDefaultChannel, cc, val);
                        if (audioRpnMsb == 0 && (audioRpnLsb == 1 || audioRpnLsb == 2))
                            baseTuningSemitones = tsf_channel_get_tuning(soundFont, kDefaultChannel);
                    }
                    break;

                case 38: // Data Entry LSB
                    if (audioRpnMsb == 0 && audioRpnLsb == 0)
                    {
                        audioRpnDataLsb = val;
                        const float semitones = juce::jlimit(
                            0.0f, 24.0f,
                            static_cast<float>(audioRpnDataMsb) + 0.01f * static_cast<float>(val));
                        if (hasTsfChannel)
                            tsf_channel_set_pitchrange(soundFont, kDefaultChannel, semitones);
                    }
                    else if (hasTsfChannel)
                    {
                        tsf_channel_midi_control(soundFont, kDefaultChannel, cc, val);
                        if (audioRpnMsb == 0 && audioRpnLsb == 1)
                            baseTuningSemitones = tsf_channel_get_tuning(soundFont, kDefaultChannel);
                    }
                    break;

                case 120: // All Sound Off
                case 123: // All Notes Off
                    heldNotes.fill(0);
                    heldNoteCount = 0;
                    heldNoteCountAtomic.store(0, std::memory_order_relaxed);
                    clearPortamentoTuningLocked();
                    if (hasTsfChannel)
                        tsf_channel_midi_control(soundFont, kDefaultChannel, cc, val);
                    break;

                case 121: // Reset All Controllers
                    if (hasTsfChannel)
                    {
                        tsf_channel_midi_control(soundFont, kDefaultChannel, 121, 0);
                        tsf_channel_set_sustain(soundFont, kDefaultChannel, 0);
                        tsf_channel_set_pitchwheel(soundFont, kDefaultChannel, 8192);
                        tsf_channel_set_pitchrange(soundFont, kDefaultChannel, 2.0f);
                        tsf_channel_set_tuning(soundFont, kDefaultChannel, 0.0f);
                        tsf_channel_midi_control(soundFont, kDefaultChannel, 74, 64);
                    }
                    activeModWheel = 0;
                    activePortamentoEnabled = false;
                    activePortamentoTime = 0;
                    activeBrightness = 64;
                    audioVolume14 = 16383u;
                    audioExpression14 = 16383u;
                    audioPan14 = 8192u;
                    channelVolumeAtomic.store(1.0f, std::memory_order_relaxed);
                    channelPanAtomic.store(0.5f, std::memory_order_relaxed);
                    brightnessFilterLastCc = 64;
                    bfB0 = 1.0f;
                    bfB1 = 0.0f;
                    bfB2 = 0.0f;
                    bfA1 = 0.0f;
                    bfA2 = 0.0f;
                    resetBrightnessFilterStateLocked();
                    portamentoOffsetSemitones = 0.0f;
                    portamentoOffsetAtomic.store(0.0f, std::memory_order_relaxed);
                    vibratoPhase = 0.0;
                    baseTuningSemitones = 0.0f;
                    tuningModApplied = false;
                    lastMidiNote = -1;
                    audioRpnMsb = 127;
                    audioRpnLsb = 127;
                    audioRpnDataMsb = 2;
                    audioRpnDataLsb = 0;
                    break;

                case 0:  // Bank Select MSB (managed by MidiPlayer / handleProgramChange)
                case 32: // Bank Select LSB
                    break;

                default:
                    // Handles CC11/CC43 Expression, CC64 Sustain, CC7/CC39 Volume,
                    // CC10/CC42 Pan.
                    if (hasTsfChannel)
                        tsf_channel_midi_control(soundFont, kDefaultChannel, cc, val);
                    break;
            }
            break;
        }
    }
}

//==============================================================================
// Loading
//==============================================================================

bool SF2Instrument::load(const juce::File& sf2File)
{
    unload();
    
    if (!sf2File.existsAsFile())
    {
        DBG("SF2Instrument: File not found: " << sf2File.getFullPathName());
        return false;
    }
    
    const juce::ScopedLock sl(lock);
    
    // Load the soundfont
    soundFont = tsf_load_filename(sf2File.getFullPathName().toRawUTF8());
    
    if (soundFont == nullptr)
    {
        DBG("SF2Instrument: Failed to load: " << sf2File.getFullPathName());
        return false;
    }
    
    {
        const juce::ScopedLock cacheLock(presetCacheLock);
        filePath = sf2File.getFullPathName();
    }
    loadedAtomic.store(true, std::memory_order_release);

    // Configure output headroom (-0.5 dB) and pre-allocate voice pool off the audio thread
    tsf_set_output(soundFont, TSF_STEREO_INTERLEAVED,
                   static_cast<int>(currentSampleRate), globalVolumeDb);
    tsf_set_max_voices(soundFont, kMaxPreallocatedVoices);
    initializeChannelStateLocked();
    rebuildPresetCacheLocked();

    DBG("SF2Instrument: Loaded " << sf2File.getFileName()
        << " with " << getNumPresets() << " presets");

    return true;
}

bool SF2Instrument::loadFromMemory(const void* data, int size)
{
    unload();

    const juce::ScopedLock sl(lock);

    soundFont = tsf_load_memory(data, size);

    if (soundFont == nullptr)
    {
        DBG("SF2Instrument: Failed to load from memory");
        return false;
    }

    {
        const juce::ScopedLock cacheLock(presetCacheLock);
        filePath = "<memory>";
    }
    loadedAtomic.store(true, std::memory_order_release);

    tsf_set_output(soundFont, TSF_STEREO_INTERLEAVED,
                   static_cast<int>(currentSampleRate), globalVolumeDb);
    tsf_set_max_voices(soundFont, kMaxPreallocatedVoices);
    initializeChannelStateLocked();
    rebuildPresetCacheLocked();

    return true;
}

bool SF2Instrument::loadFromShared(const SF2Instrument& source)
{
    if (&source == this)
        return isLoaded();

    unload();

    const juce::String srcFilePath = source.getFilePath();

    const juce::ScopedLock sl(lock);
    const juce::ScopedLock refSl(getTsfRefCountLock());

    if (source.soundFont == nullptr)
        return false;

    soundFont = tsf_copy(source.soundFont);
    if (soundFont == nullptr)
        return false;

    {
        const juce::ScopedLock cacheLock(presetCacheLock);
        filePath = srcFilePath;
    }
    activePreset.store(0, std::memory_order_release);
    activePresetDirty.store(false, std::memory_order_release);
    loadedAtomic.store(true, std::memory_order_release);

    tsf_set_output(soundFont, TSF_STEREO_INTERLEAVED,
                   static_cast<int>(currentSampleRate), globalVolumeDb);
    tsf_set_max_voices(soundFont, kMaxPreallocatedVoices);
    initializeChannelStateLocked();
    rebuildPresetCacheLocked();

    return true;
}

void SF2Instrument::unload()
{
    const juce::ScopedLock sl(lock);

    if (soundFont != nullptr)
    {
        const juce::ScopedLock refSl(getTsfRefCountLock());
        tsf_close(soundFont);
        soundFont = nullptr;
    }

    loadedAtomic.store(false, std::memory_order_release);
    {
        const juce::ScopedLock cacheLock(presetCacheLock);
        filePath.clear();
        cachedPresets.clear();
    }
    activePreset.store(0, std::memory_order_release);
    activePresetDirty.store(false, std::memory_order_release);
    resetChannelStateInPlaceLocked();
}

juce::String SF2Instrument::getFilePath() const
{
    const juce::ScopedLock cacheLock(presetCacheLock);
    return filePath;
}

//==============================================================================
// Preset Information (reads immutable cached snapshot; never contends with audio lock)
//==============================================================================

int SF2Instrument::getNumPresets() const
{
    const juce::ScopedLock cacheLock(presetCacheLock);
    return static_cast<int>(cachedPresets.size());
}

SF2PresetInfo SF2Instrument::getPresetInfo(int index) const
{
    const juce::ScopedLock cacheLock(presetCacheLock);
    if (index >= 0 && index < static_cast<int>(cachedPresets.size()))
        return cachedPresets[static_cast<size_t>(index)];

    SF2PresetInfo info;
    info.index = index;
    info.bank = 0;
    info.presetNumber = index;
    return info;
}

std::vector<SF2PresetInfo> SF2Instrument::getAllPresets() const
{
    const juce::ScopedLock cacheLock(presetCacheLock);
    return cachedPresets;
}

int SF2Instrument::findPreset(int bank, int presetNumber) const
{
    const juce::ScopedLock cacheLock(presetCacheLock);
    for (const auto& preset : cachedPresets)
    {
        if (preset.bank == bank && preset.presetNumber == presetNumber)
            return preset.index;
    }
    return -1;
}

void SF2Instrument::setActivePreset(int presetIndex)
{
    if (presetIndex >= 0 && presetIndex < getNumPresets())
    {
        activePreset.store(presetIndex, std::memory_order_release);
        activePresetDirty.store(true, std::memory_order_release);
    }
}

//==============================================================================
// Playback
//==============================================================================

void SF2Instrument::prepareToPlay(double sampleRate, int samplesPerBlock)
{
    const juce::ScopedLock sl(lock);

    if (sampleRate > 0.0)
        currentSampleRate = sampleRate;
    if (samplesPerBlock > 0)
        currentBufferSize = samplesPerBlock;
    
    // Pre-allocate render buffer for interleaved stereo under lock so audio thread never allocates
    const size_t targetFrames = static_cast<size_t>(
        juce::jmax(currentBufferSize, static_cast<int>(kDefaultPreallocatedFrames)));
    if (renderBuffer.size() < targetFrames * 2)
        renderBuffer.resize(targetFrames * 2, 0.0f);
    
    if (soundFont != nullptr)
    {
        tsf_set_output(soundFont, TSF_STEREO_INTERLEAVED,
                       static_cast<int>(currentSampleRate), globalVolumeDb);
        if (soundFont->channels == nullptr)
            initializeChannelStateLocked();
    }
    brightnessFilterLastSr = 0.0;
    resetBrightnessFilterStateLocked();
}

void SF2Instrument::setSampleRate(double sampleRate)
{
    const juce::ScopedLock sl(lock);

    if (sampleRate > 0.0)
        currentSampleRate = sampleRate;
    
    if (soundFont != nullptr)
    {
        tsf_set_output(soundFont, TSF_STEREO_INTERLEAVED,
                       static_cast<int>(currentSampleRate), globalVolumeDb);
    }
    brightnessFilterLastSr = 0.0;
    resetBrightnessFilterStateLocked();
}

void SF2Instrument::releaseResources()
{
    const juce::ScopedLock sl(lock);
    renderBuffer.clear();
    renderBuffer.shrink_to_fit();
}

void SF2Instrument::noteOn(int channel, int midiNoteNumber, float velocity)
{
    if (velocity <= 0.0f)
    {
        noteOff(channel, midiNoteNumber);
        return;
    }

    MidiEvent ev;
    ev.kind = MidiEventKind::NoteOn;
    ev.channel = channel;
    ev.value1 = midiNoteNumber;
    ev.floatValue = velocity;
    enqueueMidiEvent(ev);
}

void SF2Instrument::noteOn(int midiNoteNumber, float velocity)
{
    noteOn(-1, midiNoteNumber, velocity);
}

void SF2Instrument::noteOff(int channel, int midiNoteNumber)
{
    MidiEvent ev;
    ev.kind = MidiEventKind::NoteOff;
    ev.channel = channel;
    ev.value1 = midiNoteNumber;
    enqueueMidiEvent(ev);
}

void SF2Instrument::noteOff(int midiNoteNumber)
{
    noteOff(-1, midiNoteNumber);
}

void SF2Instrument::chokeNote(int channel, int midiNoteNumber)
{
    MidiEvent ev;
    ev.kind = MidiEventKind::ChokeNote;
    ev.channel = channel;
    ev.value1 = midiNoteNumber;
    enqueueMidiEvent(ev);
}

void SF2Instrument::chokeNote(int midiNoteNumber)
{
    chokeNote(-1, midiNoteNumber);
}

void SF2Instrument::allNotesOff()
{
    const juce::ScopedLock sl(lock);

    if (soundFont != nullptr)
    {
        // End active voices cleanly without calling tsf_reset() (which frees soundFont->channels).
        if (soundFont->voices != nullptr)
        {
            struct tsf_voice* v = soundFont->voices;
            struct tsf_voice* vEnd = v + soundFont->voiceNum;
            for (; v != vEnd; ++v)
            {
                if (v->playingPreset != -1 && (v->ampenv.segment < TSF_SEGMENT_RELEASE || v->ampenv.parameters.release))
                    tsf_voice_endquick(soundFont, v);
            }
        }
        resetChannelStateInPlaceLocked();
    }
    else
    {
        resetChannelStateInPlaceLocked();
    }
}

void SF2Instrument::silenceActiveVoicesPreservingControllers()
{
    const juce::ScopedLock sl(lock);

    if (soundFont != nullptr && soundFont->voices != nullptr)
    {
        struct tsf_voice* v = soundFont->voices;
        struct tsf_voice* vEnd = v + soundFont->voiceNum;
        for (; v != vEnd; ++v)
        {
            if (v->playingPreset != -1 && (v->ampenv.segment < TSF_SEGMENT_RELEASE || v->ampenv.parameters.release))
                tsf_voice_endquick(soundFont, v);
        }
    }

    heldNotes.fill(0);
    heldNoteCount = 0;
    heldNoteCountAtomic.store(0, std::memory_order_relaxed);
    activeVoiceCountAtomic.store(0, std::memory_order_relaxed);
    lastMidiNote = -1;
    clearPortamentoTuningLocked();
}

void SF2Instrument::setPitchWheel(int pitchWheelValue) noexcept
{
    const int clamped = juce::jlimit(0, 16383, pitchWheelValue);
    pitchWheelAtomic.store(clamped, std::memory_order_relaxed);
    MidiEvent ev;
    ev.kind = MidiEventKind::PitchWheel;
    ev.value1 = clamped;
    enqueueMidiEvent(ev);
}

void SF2Instrument::setPitchRange(float semitones) noexcept
{
    const float clamped = juce::jlimit(0.0f, 24.0f, semitones);
    pitchRangeAtomic.store(clamped, std::memory_order_relaxed);
    const int cents = static_cast<int>(std::lround(clamped * 100.0f));
    MidiEvent ev;
    ev.kind = MidiEventKind::PitchRangeCents;
    ev.value1 = cents;
    enqueueMidiEvent(ev);
}

void SF2Instrument::handleMidiControlChange(int controllerNumber, int controllerValue) noexcept
{
    const int cc = juce::jlimit(0, 127, controllerNumber);
    const int val = juce::jlimit(0, 127, controllerValue);

    switch (cc)
    {
        case 1:
            modWheelAtomic.store(val, std::memory_order_relaxed);
            break;
        case 5:
            portamentoTimeAtomic.store(val, std::memory_order_relaxed);
            break;
        case 7:
        {
            const uint16_t v14 = expand7BitTo14Bit(val);
            volume14Atomic.store(v14, std::memory_order_relaxed);
            const uint16_t e14 = expression14Atomic.load(std::memory_order_relaxed);
            channelVolumeAtomic.store(computeQuadraticChannelVolume(v14, e14), std::memory_order_relaxed);
            break;
        }
        case 39:
        {
            const uint16_t prev = volume14Atomic.load(std::memory_order_relaxed);
            const uint16_t v14 = static_cast<uint16_t>((prev & 0x3F80u) | static_cast<uint16_t>(val));
            volume14Atomic.store(v14, std::memory_order_relaxed);
            const uint16_t e14 = expression14Atomic.load(std::memory_order_relaxed);
            channelVolumeAtomic.store(computeQuadraticChannelVolume(v14, e14), std::memory_order_relaxed);
            break;
        }
        case 10:
        {
            const uint16_t p14 = expandPanMsbTo14Bit(val);
            pan14Atomic.store(p14, std::memory_order_relaxed);
            channelPanAtomic.store(computeNormalizedChannelPan(p14), std::memory_order_relaxed);
            break;
        }
        case 42:
        {
            const uint16_t prev = pan14Atomic.load(std::memory_order_relaxed);
            const uint16_t p14 = static_cast<uint16_t>((prev & 0x3F80u) | static_cast<uint16_t>(val));
            pan14Atomic.store(p14, std::memory_order_relaxed);
            channelPanAtomic.store(computeNormalizedChannelPan(p14), std::memory_order_relaxed);
            break;
        }
        case 11:
        {
            expressionAtomic.store(val, std::memory_order_relaxed);
            const uint16_t e14 = expand7BitTo14Bit(val);
            expression14Atomic.store(e14, std::memory_order_relaxed);
            const uint16_t v14 = volume14Atomic.load(std::memory_order_relaxed);
            channelVolumeAtomic.store(computeQuadraticChannelVolume(v14, e14), std::memory_order_relaxed);
            break;
        }
        case 43:
        {
            const uint16_t prev = expression14Atomic.load(std::memory_order_relaxed);
            const uint16_t e14 = static_cast<uint16_t>((prev & 0x3F80u) | static_cast<uint16_t>(val));
            expression14Atomic.store(e14, std::memory_order_relaxed);
            const uint16_t v14 = volume14Atomic.load(std::memory_order_relaxed);
            channelVolumeAtomic.store(computeQuadraticChannelVolume(v14, e14), std::memory_order_relaxed);
            break;
        }
        case 64:
            sustainActiveAtomic.store(val >= 64, std::memory_order_relaxed);
            break;
        case 65:
            portamentoEnabledAtomic.store(val >= 64, std::memory_order_relaxed);
            break;
        case 74:
            brightnessAtomic.store(val, std::memory_order_relaxed);
            break;
        case 101:
            rpnMsbAtomic.store(val, std::memory_order_relaxed);
            break;
        case 100:
            rpnLsbAtomic.store(val, std::memory_order_relaxed);
            break;
        case 98:
        case 99:
            rpnMsbAtomic.store(127, std::memory_order_relaxed);
            rpnLsbAtomic.store(127, std::memory_order_relaxed);
            break;
        case 6:
            if (rpnMsbAtomic.load(std::memory_order_relaxed) == 0
                && rpnLsbAtomic.load(std::memory_order_relaxed) == 0)
            {
                rpnDataMsbAtomic.store(val, std::memory_order_relaxed);
                rpnDataLsbAtomic.store(0, std::memory_order_relaxed);
                pitchRangeAtomic.store(juce::jlimit(0.0f, 24.0f, static_cast<float>(val)),
                                       std::memory_order_relaxed);
            }
            break;
        case 38:
            if (rpnMsbAtomic.load(std::memory_order_relaxed) == 0
                && rpnLsbAtomic.load(std::memory_order_relaxed) == 0)
            {
                rpnDataLsbAtomic.store(val, std::memory_order_relaxed);
                const float range = juce::jlimit(
                    0.0f, 24.0f,
                    static_cast<float>(rpnDataMsbAtomic.load(std::memory_order_relaxed))
                        + 0.01f * static_cast<float>(val));
                pitchRangeAtomic.store(range, std::memory_order_relaxed);
            }
            break;
        case 121:
            pitchWheelAtomic.store(8192, std::memory_order_relaxed);
            pitchRangeAtomic.store(2.0f, std::memory_order_relaxed);
            modWheelAtomic.store(0, std::memory_order_relaxed);
            expressionAtomic.store(127, std::memory_order_relaxed);
            sustainActiveAtomic.store(false, std::memory_order_relaxed);
            portamentoEnabledAtomic.store(false, std::memory_order_relaxed);
            portamentoTimeAtomic.store(0, std::memory_order_relaxed);
            brightnessAtomic.store(64, std::memory_order_relaxed);
            volume14Atomic.store(16383u, std::memory_order_relaxed);
            expression14Atomic.store(16383u, std::memory_order_relaxed);
            pan14Atomic.store(8192u, std::memory_order_relaxed);
            channelVolumeAtomic.store(1.0f, std::memory_order_relaxed);
            channelPanAtomic.store(0.5f, std::memory_order_relaxed);
            rpnMsbAtomic.store(127, std::memory_order_relaxed);
            rpnLsbAtomic.store(127, std::memory_order_relaxed);
            rpnDataMsbAtomic.store(2, std::memory_order_relaxed);
            rpnDataLsbAtomic.store(0, std::memory_order_relaxed);
            break;
        default:
            break;
    }

    MidiEvent ev;
    ev.kind = MidiEventKind::ControlChange;
    ev.value1 = cc;
    ev.value2 = val;
    enqueueMidiEvent(ev);
}

void SF2Instrument::renderNextBlock(juce::AudioBuffer<float>& buffer, int startSample, int numSamples)
{
    const juce::ScopedTryLock sl(lock);

    if (!sl.isLocked() || numSamples <= 0)
        return;

    drainMidiEventsLocked();

    if (soundFont == nullptr)
        return;

    // Never allow channel-wide portamento bend while polyphonic notes are held
    if (heldNoteCount > 1 && std::abs(portamentoOffsetSemitones) > 0.0005f)
        clearPortamentoTuningLocked();

    const int maxChunkFrames = static_cast<int>(renderBuffer.size() / 2);
    if (maxChunkFrames <= 0)
        return;

    auto* leftOutBase = buffer.getWritePointer(0, startSample);
    auto* rightOutBase = buffer.getNumChannels() > 1 ? buffer.getWritePointer(1, startSample) : nullptr;

    int rendered = 0;
    while (rendered < numSamples)
    {
        const int blockFrames = juce::jmin(numSamples - rendered, maxChunkFrames);
        const bool modActive = (soundFont->channels != nullptr)
            && ((activeModWheel > 0) || (std::abs(portamentoOffsetSemitones) > 0.0005f));

        if (!modActive)
        {
            if (tuningModApplied && soundFont->channels != nullptr)
            {
                tsf_channel_set_tuning(soundFont, kDefaultChannel, baseTuningSemitones);
                tuningModApplied = false;
            }
            tsf_render_float(soundFont, renderBuffer.data(), blockFrames, 0);
        }
        else
        {
            constexpr int kModSubBlock = 64;
            constexpr double kVibratoRateHz = 5.5;
            constexpr float kMaxVibratoSemitones = 0.50f; // +/- 50 cents at CC1=127

            int subOffset = 0;
            while (subOffset < blockFrames)
            {
                const int subFrames = juce::jmin(kModSubBlock, blockFrames - subOffset);
                float vibSemitones = 0.0f;
                if (activeModWheel > 0 && currentSampleRate > 0.0)
                {
                    const float depth = (static_cast<float>(activeModWheel) / 127.0f) * kMaxVibratoSemitones;
                    vibSemitones = static_cast<float>(std::sin(vibratoPhase)) * depth;
                    vibratoPhase += (2.0 * juce::MathConstants<double>::pi * kVibratoRateHz * subFrames)
                                    / currentSampleRate;
                    if (vibratoPhase >= 2.0 * juce::MathConstants<double>::pi)
                        vibratoPhase = std::fmod(vibratoPhase, 2.0 * juce::MathConstants<double>::pi);
                }

                tsf_channel_set_tuning(soundFont, kDefaultChannel,
                                       baseTuningSemitones + vibSemitones + portamentoOffsetSemitones);
                tuningModApplied = true;

                tsf_render_float(soundFont, renderBuffer.data() + static_cast<size_t>(subOffset) * 2,
                                 subFrames, 0);

                if (std::abs(portamentoOffsetSemitones) > 0.0005f && currentSampleRate > 0.0)
                {
                    if (activePortamentoTime <= 0 || heldNoteCount > 1)
                    {
                        portamentoOffsetSemitones = 0.0f;
                    }
                    else
                    {
                        const double norm = static_cast<double>(activePortamentoTime) / 127.0;
                        const double glideSec = 0.015 * std::pow(50.0, norm);
                        const double tauSec = glideSec / 3.0;
                        const double chunkSec = static_cast<double>(subFrames) / currentSampleRate;
                        portamentoOffsetSemitones *= static_cast<float>(std::exp(-chunkSec / tauSec));
                        if (std::abs(portamentoOffsetSemitones) <= 0.0005f)
                            portamentoOffsetSemitones = 0.0f;
                    }
                    portamentoOffsetAtomic.store(portamentoOffsetSemitones, std::memory_order_relaxed);
                }

                subOffset += subFrames;
            }
        }

        // Apply lock-free CC74 Brightness LPF/High-Shelf (bit-exact bypass at CC74 == 64)
        applyBrightnessFilterLocked(blockFrames);

        // De-interleave and mix into output buffer
        auto* leftOut = leftOutBase + rendered;
        auto* rightOut = rightOutBase != nullptr ? (rightOutBase + rendered) : nullptr;

        for (int i = 0; i < blockFrames; ++i)
        {
            const float left = renderBuffer[static_cast<size_t>(i) * 2] * gain;
            const float right = renderBuffer[static_cast<size_t>(i) * 2 + 1] * gain;

            leftOut[i] += left;
            if (rightOut != nullptr)
                rightOut[i] += right;
        }

        rendered += blockFrames;
    }

    activeVoiceCountAtomic.store(tsf_active_voice_count(soundFont), std::memory_order_relaxed);
}

//==============================================================================
// Settings
//==============================================================================

void SF2Instrument::setGlobalVolumeDb(float db)
{
    const juce::ScopedLock sl(lock);
    globalVolumeDb = db;
    globalVolumeDbAtomic.store(db, std::memory_order_relaxed);

    if (soundFont != nullptr)
    {
        tsf_set_output(soundFont, TSF_STEREO_INTERLEAVED,
                       static_cast<int>(currentSampleRate), globalVolumeDb);
    }
}

void SF2Instrument::setChorusEnabled(bool /*enabled*/)
{
    // TinySoundFont doesn't support effects - would need external processing
}

void SF2Instrument::setReverbEnabled(bool /*enabled*/)
{
    // TinySoundFont doesn't support effects - would need external processing
}

} // namespace mmg
