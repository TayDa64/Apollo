/*
  ==============================================================================

    AkaiMpcController.cpp

    Implementation of the Akai MPC Studio (MK2 / Black / MK1) USB-MIDI protocol
    handler and bi-directional RGB pad + button LED feedback driver.

  ==============================================================================
*/

#include "AkaiMpcController.h"
#include <chrono>
#include <cmath>
#include <future>
#include <thread>

namespace mmg
{

namespace
{
constexpr std::array<int, 23> kKnownButtonLeds = {
    AkaiMpcController::kBtnPadMute,
    AkaiMpcController::kBtnErase,
    AkaiMpcController::kBtnNoteRepeat,
    AkaiMpcController::kBtnQuantize,
    AkaiMpcController::kBtnTrackSelect,
    AkaiMpcController::kBtnProgramSelect,
    AkaiMpcController::kBtnBankA,
    AkaiMpcController::kBtnBankB,
    AkaiMpcController::kBtnBankC,
    AkaiMpcController::kBtnBankD,
    AkaiMpcController::kBtnFullLevel,
    AkaiMpcController::kBtnSixteenLevel,
    AkaiMpcController::kBtnShift,
    AkaiMpcController::kBtnBrowse,
    AkaiMpcController::kBtnMain,
    AkaiMpcController::kBtnUndo,
    AkaiMpcController::kBtnLocate,
    AkaiMpcController::kBtnRecord,
    AkaiMpcController::kBtnOverdub,
    AkaiMpcController::kBtnStop,
    AkaiMpcController::kBtnPlay,
    AkaiMpcController::kBtnPlayStart,
    AkaiMpcController::kBtnCopy
};

uint8_t clamp7Bit(int v) noexcept
{
    return (uint8_t)juce::jlimit(0, 127, v);
}
} // namespace

//==============================================================================
AkaiMpcController::~AkaiMpcController()
{
    shutdown();
}

//==============================================================================
// Pure Static Protocol & Classification Helpers
//==============================================================================

bool AkaiMpcController::isMpcControlPortName(const juce::String& deviceName)
{
    const auto lower = deviceName.toLowerCase();
    if (lower.isEmpty())
        return false;

    // Exclude keyboards (MPK series), virtual synth outputs, and the MPC's
    // external 3.5mm TRS DIN passthrough port ("MPC Studio mk2 MIDI Port").
    if (lower.contains("mpk")
        || lower.contains("midi port")
        || lower.contains("wavetable")
        || lower.contains("gs "))
    {
        return false;
    }

    if (lower.contains("mpc studio")
        || lower.contains("mpc renaissance")
        || lower.contains("mpc touch")
        || lower.contains("mpc element")
        || lower.contains("mpc live")
        || lower.contains("mpc one")
        || lower.contains("mpc x"))
    {
        return true;
    }

    return lower.contains("mpc") && (lower.contains("public") || lower.contains("private"));
}

MpcHardwareModel AkaiMpcController::detectModelFromPortName(const juce::String& deviceName)
{
    if (!isMpcControlPortName(deviceName))
        return MpcHardwareModel::None;

    const auto lower = deviceName.toLowerCase();
    if (lower.contains("mk2") || lower.contains("mk 2") || lower.contains("mkii") || lower.contains("studio 2"))
        return MpcHardwareModel::MpcStudioMk2;

    if (lower.contains("black"))
        return MpcHardwareModel::MpcStudioBlack;

    return MpcHardwareModel::MpcStudioMk1;
}

bool AkaiMpcController::isPreferredLedOutputPort(const juce::String& deviceName)
{
    if (!isMpcControlPortName(deviceName))
        return false;

    const auto lower = deviceName.toLowerCase();
    return !lower.contains("private");
}

int AkaiMpcController::mapHardwarePadNoteToPadIndex(int midiNote, MpcHardwareModel /*model*/)
{
    // Factory Akai MPC Studio (Mk2 / Black / Mk1) Bank A hardware pad map
    for (int i = 0; i < MpcPadSampler::numPads; ++i)
    {
        if (kMpcStudioPadNotes[(size_t)i] == midiNote)
            return i;
    }

    // Fallback for Chromatic C1 pad mapping (MIDI notes 36..51)
    if (midiNote >= 36 && midiNote <= 51)
        return midiNote - 36;

    return -1;
}

MpcHardwareAction AkaiMpcController::mapChannel1NoteToAction(int midiNote)
{
    switch (midiNote)
    {
        case kBtnPlay:          return MpcHardwareAction::Play;
        case kBtnPlayStart:     return MpcHardwareAction::PlayStart;
        case kBtnStop:          return MpcHardwareAction::Stop;
        case kBtnRecord:        return MpcHardwareAction::Record;
        case kBtnOverdub:       return MpcHardwareAction::Overdub;
        case kBtnFullLevel:     return MpcHardwareAction::FullLevel;
        case kBtnSixteenLevel:  return MpcHardwareAction::SixteenLevel;
        case kBtnBankA:         return MpcHardwareAction::BankA;
        case kBtnBankB:         return MpcHardwareAction::BankB;
        case kBtnBankC:         return MpcHardwareAction::BankC;
        case kBtnBankD:         return MpcHardwareAction::BankD;
        case kBtnShift:         return MpcHardwareAction::Shift;
        case kBtnUndo:          return MpcHardwareAction::Undo;
        case kBtnErase:         return MpcHardwareAction::Erase;
        case kBtnNoteRepeat:    return MpcHardwareAction::NoteRepeat;
        case kBtnQuantize:      return MpcHardwareAction::Quantize;
        case kBtnTrackSelect:   return MpcHardwareAction::TrackSelect;
        case kBtnProgramSelect: return MpcHardwareAction::ProgramSelect;
        case kBtnPadMute:       return MpcHardwareAction::PadMute;
        case kBtnBrowse:        return MpcHardwareAction::Browse;
        case kBtnMain:          return MpcHardwareAction::Main;
        case kBtnLocate:        return MpcHardwareAction::Locate;
        case kBtnCopy:            return MpcHardwareAction::Copy;
        case kBtnJogPress:        return MpcHardwareAction::JogPress;
        case kBtnTouchStripTouch: return MpcHardwareAction::TouchStripTouch;
        default:                  return MpcHardwareAction::UnmappedButton;
    }
}

int AkaiMpcController::decodeJogWheelDelta(int ccValue)
{
    const int v = juce::jlimit(0, 127, ccValue);
    if (v == 0 || v == 64)
        return 0;
    if (v < 64)
        return v;
    return v - 128; // 127 -> -1, 126 -> -2, ...
}

int AkaiMpcController::bankIndexToTransposeSemitones(int bankIndex)
{
    switch (juce::jlimit(0, 3, bankIndex))
    {
        case 0:  return 0;   // Bank A
        case 1:  return 12;  // Bank B (+1 octave)
        case 2:  return 24;  // Bank C (+2 octaves)
        case 3:  return -12; // Bank D (-1 octave)
        default: return 0;
    }
}

float AkaiMpcController::computeSixteenLevelVelocity(int padIndex)
{
    const int idx = juce::jlimit(0, MpcPadSampler::numPads - 1, padIndex);
    return (float)(idx + 1) / (float)MpcPadSampler::numPads; // 0.0625 .. 1.0
}

float AkaiMpcController::computeSixteenLevelTuneSemitones(int padIndex)
{
    const int idx = juce::jlimit(0, MpcPadSampler::numPads - 1, padIndex);
    return (float)(idx - 7); // -7 .. +8 semitones (Pad 8 / index 7 = 0 st center)
}

float AkaiMpcController::computeSixteenLevelDecayMs(int padIndex)
{
    const int idx = juce::jlimit(0, MpcPadSampler::numPads - 1, padIndex);
    const float t = (float)idx / (float)(MpcPadSampler::numPads - 1);
    return 25.0f * std::pow(80.0f, t); // 25 ms .. 2000 ms logarithmic ramp
}

float AkaiMpcController::computeSixteenLevelFilterCutoffHz(int padIndex)
{
    const int idx = juce::jlimit(0, MpcPadSampler::numPads - 1, padIndex);
    const float t = (float)idx / (float)(MpcPadSampler::numPads - 1);
    return 220.0f * std::pow(20000.0f / 220.0f, t); // 220 Hz .. 20000 Hz logarithmic ramp
}

juce::String AkaiMpcController::getSixteenLevelModeName(MpcSixteenLevelMode mode)
{
    switch (mode)
    {
        case MpcSixteenLevelMode::Velocity: return "Velocity";
        case MpcSixteenLevelMode::Tune:     return "Tune";
        case MpcSixteenLevelMode::Decay:    return "Decay";
        case MpcSixteenLevelMode::Filter:   return "Filter";
        default:                            return "Velocity";
    }
}

bool AkaiMpcController::isDualColorButtonLed(int buttonNote)
{
    switch (buttonNote)
    {
        case kBtnPadMute:
        case kBtnErase:
        case kBtnQuantize:
        case kBtnTrackSelect:
        case kBtnProgramSelect:
        case kBtnCopy:
            return true;
        default:
            return false;
    }
}

uint8_t AkaiMpcController::encodeButtonLedState(int buttonNote, bool active, bool useAltColor)
{
    if (isDualColorButtonLed(buttonNote))
    {
        if (active)
            return useAltColor ? kDualLedColor2Full : kDualLedColor1Full;
        return useAltColor ? kDualLedColor1Dim : kDualLedColor2Dim;
    }

    return active ? kLedFull : kLedDim;
}

juce::MidiMessage AkaiMpcController::buildMk2PadRgbSysEx(int padIndex, uint8_t r7, uint8_t g7, uint8_t b7)
{
    // Wire format: F0 47 47 4A 65 00 04 <pad 0..15> <R 0..127> <G 0..127> <B 0..127> F7
    // juce::MidiMessage::createSysExMessage automatically wraps with F0 and F7.
    const uint8_t payload[10] = {
        0x47,                                              // Akai Manufacturer ID
        0x47,                                              // Akai Sub-ID / Device ID
        0x4A,                                              // MPC Studio Mk2 Model ID
        0x65,                                              // RGB Pad LED Command
        0x00,                                              // Payload length MSB
        0x04,                                              // Payload length LSB (4 bytes: pad, R, G, B)
        (uint8_t)juce::jlimit(0, MpcPadSampler::numPads - 1, padIndex),
        clamp7Bit((int)r7),
        clamp7Bit((int)g7),
        clamp7Bit((int)b7)
    };
    return juce::MidiMessage::createSysExMessage(payload, (int)sizeof(payload));
}

juce::MidiMessage AkaiMpcController::buildButtonLedCC(int buttonNote, uint8_t ledState)
{
    return juce::MidiMessage::controllerEvent(
        1,
        juce::jlimit(0, 127, buttonNote),
        (int)clamp7Bit((int)ledState));
}

MpcPadRgb AkaiMpcController::computeRestingPadRgb(int padIndex, const MpcLedSurfaceState& state)
{
    const int idx = juce::jlimit(0, MpcPadSampler::numPads - 1, padIndex);

    if (state.midiLearnPadIndex == idx)
        return { 127, 24, 118 }; // Vivid magenta for active MIDI Learn target

    if (state.isLazyChopMode)
    {
        if (state.padLazyChopAssigned[(size_t)idx])
            return { 12, 118, 127 }; // Vivid cyan for pads with a Lazy Chop slice dropped
        if (state.selectedPadIndex == idx)
            return { 127, 92, 24 };  // Bright amber-white for next target slice pad
        return { 14, 16, 22 };       // Dim idle pad
    }

    if (state.isPadMuteMode)
    {
        const bool selected = (state.selectedPadIndex == idx);
        if (state.padMuted[(size_t)idx])
            return selected ? MpcPadRgb { 72, 8, 8 } : MpcPadRgb { 40, 4, 4 };    // Dim crimson = muted
        return selected ? MpcPadRgb { 28, 127, 64 } : MpcPadRgb { 12, 110, 38 };  // Vivid emerald = unmuted / live
    }

    if (state.isSixteenLevel)
    {
        // Smooth 16-step ramp across pads 0..15 tinted by 16-Level mode (or locked pad source for Velocity)
        const int srcIdx = juce::jlimit(0, MpcPadSampler::numPads - 1, state.sixteenLevelPadIndex);
        const bool srcHasCustom = state.padHasCustomSample[(size_t)srcIdx];
        const auto srcType = state.padSourceTypes[(size_t)srcIdx];

        MpcPadRgb peak { 127, 68, 12 }; // Warm MPC amber default
        if (state.sixteenLevelMode == MpcSixteenLevelMode::Velocity)
        {
            if (srcHasCustom && srcType == MpcPadSourceType::SampleFile)
                peak = { 16, 116, 127 };    // Cyan for WAV sample
            else if (srcHasCustom && srcType == MpcPadSourceType::Instrument)
                peak = { 112, 42, 127 };    // Violet for instrument zone
        }
        else if (state.sixteenLevelMode == MpcSixteenLevelMode::Tune)
        {
            peak = (idx == 7) ? MpcPadRgb { 127, 127, 127 } : MpcPadRgb { 34, 124, 72 }; // Emerald + white center
        }
        else if (state.sixteenLevelMode == MpcSixteenLevelMode::Decay)
        {
            peak = { 127, 48, 22 }; // Warm coral/orange for Decay
        }
        else if (state.sixteenLevelMode == MpcSixteenLevelMode::Filter)
        {
            peak = { 24, 92, 127 }; // Electric cyan-blue for Filter
        }

        const float scale = 0.14f + 0.86f * computeSixteenLevelVelocity(idx);
        return {
            clamp7Bit((int)std::round((float)peak.r * scale)),
            clamp7Bit((int)std::round((float)peak.g * scale)),
            clamp7Bit((int)std::round((float)peak.b * scale))
        };
    }

    if (state.padMuted[(size_t)idx])
        return { 18, 4, 4 }; // Dim muted pad indicator

    const bool selected = (state.selectedPadIndex == idx);
    const bool hasCustom = state.padHasCustomSample[(size_t)idx];
    const auto srcType = state.padSourceTypes[(size_t)idx];

    if (hasCustom && srcType == MpcPadSourceType::SampleFile)
        return selected ? MpcPadRgb { 26, 108, 127 } : MpcPadRgb { 0, 68, 96 };

    if (hasCustom && srcType == MpcPadSourceType::Instrument)
        return selected ? MpcPadRgb { 104, 44, 127 } : MpcPadRgb { 66, 18, 98 };

    // Default TrackNote pads: authentic warm MPC Amber/Orange (subtle tint per bank)
    switch (juce::jlimit(0, 3, state.activeBank))
    {
        case 1:  return selected ? MpcPadRgb { 42, 120, 74 } : MpcPadRgb { 14, 72, 34 };  // Bank B: emerald
        case 2:  return selected ? MpcPadRgb { 48, 92, 127 } : MpcPadRgb { 16, 48, 92 };  // Bank C: cobalt
        case 3:  return selected ? MpcPadRgb { 127, 54, 78 } : MpcPadRgb { 88, 20, 38 };  // Bank D: crimson
        default: return selected ? MpcPadRgb { 124, 68, 14 } : MpcPadRgb { 82, 34, 4 };   // Bank A: classic amber
    }
}

MpcPadRgb AkaiMpcController::computeHitPadRgb(int padIndex, const MpcLedSurfaceState& state, float velocity)
{
    const auto base = computeRestingPadRgb(padIndex, state);
    const float v = juce::jlimit(0.35f, 1.0f, velocity);

    // Push brightly toward white-tinted highlight proportional to velocity
    const int r = (int)std::round((float)base.r + (127.0f - (float)base.r) * (0.45f + 0.50f * v));
    const int g = (int)std::round((float)base.g + (127.0f - (float)base.g) * (0.45f + 0.50f * v));
    const int b = (int)std::round((float)base.b + (127.0f - (float)base.b) * (0.40f + 0.45f * v));
    return { clamp7Bit(r), clamp7Bit(g), clamp7Bit(b) };
}

const std::array<int, 23>& AkaiMpcController::getKnownButtonLedNumbers()
{
    return kKnownButtonLeds;
}

//==============================================================================
// Hardware MIDI Output Lifecycle & Live LED Updates
//==============================================================================

void AkaiMpcController::releaseOutputSafely(std::unique_ptr<juce::MidiOutput> out)
{
    if (out == nullptr)
        return;

   #if JUCE_WINDOWS
    // Akai MPC Studio Mk2's Windows WinMM driver can intermittently stall inside
    // midiOutClose() when interacting with Windows midisrv/wdmaud2. Close on a
    // worker thread with a bounded wait so healthy drivers close synchronously (<2ms)
    // while stalled drivers never deadlock Apollo's UI thread or hang process exit.
    auto done = std::make_shared<std::promise<void>>();
    auto fut = done->get_future();
    std::thread([dev = std::move(out), done]() mutable
    {
        dev.reset();
        try { done->set_value(); } catch (...) {}
    }).detach();
    fut.wait_for(std::chrono::milliseconds(300));
   #else
    out.reset();
   #endif
}

bool AkaiMpcController::refreshOutputDevice(bool allowConnection)
{
    std::unique_ptr<juce::MidiOutput> staleOutput;
    bool connectedNow = false;

    {
        const juce::ScopedLock sl(outputLock);

        const auto outDevices = juce::MidiOutput::getAvailableDevices();
        juce::MidiDeviceInfo chosen;
        bool foundPreferred = false;
        bool foundFallback = false;

        for (const auto& dev : outDevices)
        {
            if (isPreferredLedOutputPort(dev.name))
            {
                chosen = dev;
                foundPreferred = true;
                break;
            }
            if (!foundFallback && isMpcControlPortName(dev.name))
            {
                chosen = dev;
                foundFallback = true;
            }
        }

        if (!foundPreferred && !foundFallback)
        {
            if (midiOutput != nullptr)
                staleOutput = std::move(midiOutput);
            ledOutputEnabled = false;
            connectedDeviceId.clear();
            connectedDeviceName.clear();
            connectedModel = MpcHardwareModel::None;
            padHeld.fill(false);
        }
        else if (!allowConnection)
        {
            // Keep the WinMM handle open while the device remains attached (darkening
            // all LEDs cleanly) so toggling MIDI Off/On never triggers Akai's Windows
            // midiOutClose() driver stall.
            if (midiOutput != nullptr && ledOutputEnabled)
                turnOffAllLedsLocked();
            ledOutputEnabled = false;
            padHeld.fill(false);
        }
        else if (midiOutput != nullptr && connectedDeviceId == chosen.identifier)
        {
            if (!ledOutputEnabled)
            {
                ledOutputEnabled = true;
                sendAllLedsLocked();
            }
            connectedNow = true;
        }
        else
        {
            if (midiOutput != nullptr)
            {
                if (ledOutputEnabled)
                    turnOffAllLedsLocked();
                staleOutput = std::move(midiOutput);
            }

            auto opened = juce::MidiOutput::openDevice(chosen.identifier);
            if (opened == nullptr)
            {
                DBG("AkaiMpcController: Failed to open MIDI Out port: " << chosen.name);
                ledOutputEnabled = false;
                connectedDeviceId.clear();
                connectedDeviceName.clear();
                connectedModel = MpcHardwareModel::None;
            }
            else
            {
                midiOutput = std::move(opened);
                ledOutputEnabled = true;
                connectedDeviceId = chosen.identifier;
                connectedDeviceName = chosen.name;
                connectedModel = detectModelFromPortName(chosen.name);
                padHeld.fill(false);

                DBG("AkaiMpcController: Connected LED MIDI Out -> " << connectedDeviceName);
                sendAllLedsLocked();
                connectedNow = true;
            }
        }
    }

    if (staleOutput != nullptr)
        releaseOutputSafely(std::move(staleOutput));

    return connectedNow;
}

void AkaiMpcController::shutdown()
{
    std::unique_ptr<juce::MidiOutput> closingOutput;
    {
        const juce::ScopedLock sl(outputLock);
        if (midiOutput != nullptr)
        {
            turnOffAllLedsLocked();
            closingOutput = std::move(midiOutput);
        }
        ledOutputEnabled = false;
        connectedDeviceId.clear();
        connectedDeviceName.clear();
        connectedModel = MpcHardwareModel::None;
        padHeld.fill(false);
    }

    if (closingOutput != nullptr)
        releaseOutputSafely(std::move(closingOutput));
}

bool AkaiMpcController::isConnected() const
{
    const juce::ScopedLock sl(outputLock);
    return midiOutput != nullptr && ledOutputEnabled;
}

MpcHardwareModel AkaiMpcController::getConnectedModel() const
{
    const juce::ScopedLock sl(outputLock);
    return ledOutputEnabled ? connectedModel : MpcHardwareModel::None;
}

juce::String AkaiMpcController::getConnectedDeviceName() const
{
    const juce::ScopedLock sl(outputLock);
    return ledOutputEnabled ? connectedDeviceName : juce::String{};
}

void AkaiMpcController::updateSurfaceState(const MpcLedSurfaceState& state, bool forceFullRefresh)
{
    const juce::ScopedLock sl(outputLock);
    const auto prev = cachedState;
    cachedState = state;

    if (midiOutput == nullptr || !ledOutputEnabled)
        return;

    if (forceFullRefresh)
    {
        sendAllLedsLocked();
        return;
    }

    // Diff pad RGB LEDs
    for (int i = 0; i < MpcPadSampler::numPads; ++i)
    {
        if (padHeld[(size_t)i])
            continue;

        const auto oldRgb = computeRestingPadRgb(i, prev);
        const auto newRgb = computeRestingPadRgb(i, cachedState);
        if (oldRgb != newRgb)
            sendPadRgbLocked(i, newRgb);
    }

    // Diff button LEDs
    for (int cc : kKnownButtonLeds)
    {
        const uint8_t oldLed = computeRestingButtonLedForState(cc, prev);
        const uint8_t newLed = computeRestingButtonLedForState(cc, cachedState);
        if (oldLed != newLed)
            sendButtonLedLocked(cc, newLed);
    }
}

void AkaiMpcController::setTransportPlaying(bool playing)
{
    const juce::ScopedLock sl(outputLock);
    if (cachedState.isPlaying == playing)
        return;

    cachedState.isPlaying = playing;
    if (midiOutput == nullptr || !ledOutputEnabled)
        return;

    sendButtonLedLocked(kBtnPlay, playing ? kLedFull : kLedDim);
    sendButtonLedLocked(kBtnStop, playing ? kLedDim : kLedFull);
}

void AkaiMpcController::setPadHitFlash(int padIndex, float velocity, bool active)
{
    if (padIndex < 0 || padIndex >= MpcPadSampler::numPads)
        return;

    const juce::ScopedLock sl(outputLock);
    padHeld[(size_t)padIndex] = active;

    if (midiOutput == nullptr || !ledOutputEnabled)
        return;

    if (active)
        sendPadRgbLocked(padIndex, computeHitPadRgb(padIndex, cachedState, velocity));
    else
        sendPadRgbLocked(padIndex, computeRestingPadRgb(padIndex, cachedState));
}

void AkaiMpcController::clearHeldPadsAndRefresh()
{
    const juce::ScopedLock sl(outputLock);
    padHeld.fill(false);
    if (midiOutput != nullptr && ledOutputEnabled)
        sendAllLedsLocked();
}

void AkaiMpcController::pulseButtonLed(int buttonNote, bool pressed)
{
    if (buttonNote < 0 || buttonNote > 127 || buttonNote == kBtnJogPress)
        return;

    const juce::ScopedLock sl(outputLock);
    if (midiOutput == nullptr || !ledOutputEnabled)
        return;

    const uint8_t state = pressed
        ? encodeButtonLedState(buttonNote, true, false)
        : computeRestingButtonLedLocked(buttonNote);
    sendButtonLedLocked(buttonNote, state);
}

void AkaiMpcController::refreshAllLeds()
{
    const juce::ScopedLock sl(outputLock);
    if (midiOutput != nullptr && ledOutputEnabled)
        sendAllLedsLocked();
}

//==============================================================================
// Private Helpers (caller holds outputLock)
//==============================================================================

uint8_t AkaiMpcController::computeRestingButtonLedForState(int buttonNote, const MpcLedSurfaceState& s)
{
    switch (buttonNote)
    {
        case kBtnPlay:         return s.isPlaying ? kLedFull : kLedDim;
        case kBtnStop:         return s.isPlaying ? kLedDim : kLedFull;
        case kBtnRecord:       return s.isRecording ? kLedFull : kLedDim;
        case kBtnOverdub:      return s.isOverdubbing ? kLedFull : kLedDim;
        case kBtnFullLevel:    return (s.isFullLevel && !(s.isSixteenLevel && s.sixteenLevelMode == MpcSixteenLevelMode::Velocity)) ? kLedFull : kLedDim;
        case kBtnSixteenLevel: return s.isSixteenLevel ? kLedFull : kLedDim;
        case kBtnBankA:        return (s.activeBank == 0) ? kLedFull : kLedDim;
        case kBtnBankB:        return (s.activeBank == 1) ? kLedFull : kLedDim;
        case kBtnBankC:        return (s.activeBank == 2) ? kLedFull : kLedDim;
        case kBtnBankD:        return (s.activeBank == 3) ? kLedFull : kLedDim;
        case kBtnShift:        return s.isShiftHeld ? kLedFull : kLedDim;
        case kBtnNoteRepeat:   return (s.isNoteRepeatHeld || s.isNoteRepeatLatched) ? kLedFull : kLedDim;
        case kBtnQuantize:     return encodeButtonLedState(kBtnQuantize, s.isQuantizeEnabled, false);
        case kBtnPadMute:      return encodeButtonLedState(kBtnPadMute, s.isPadMuteMode, false);
        default:               return encodeButtonLedState(buttonNote, false, false);
    }
}

uint8_t AkaiMpcController::computeRestingButtonLedLocked(int buttonNote) const
{
    return computeRestingButtonLedForState(buttonNote, cachedState);
}

void AkaiMpcController::sendPadRgbLocked(int padIndex, MpcPadRgb rgb)
{
    if (midiOutput == nullptr || padIndex < 0 || padIndex >= MpcPadSampler::numPads)
        return;

    if (connectedModel == MpcHardwareModel::MpcStudioMk2)
    {
        midiOutput->sendMessageNow(buildMk2PadRgbSysEx(padIndex, rgb.r, rgb.g, rgb.b));
    }
    else
    {
        // MPC Studio Black / MK1 fallback: Channel 10 CC/Note pad brightness
        const int brightness = juce::jmax((int)rgb.r, juce::jmax((int)rgb.g, (int)rgb.b));
        const int ccVal = (brightness <= 0) ? 0 : (brightness > 96 ? 2 : 1);
        midiOutput->sendMessageNow(
            juce::MidiMessage::controllerEvent(10, kMpcStudioPadNotes[(size_t)padIndex], ccVal));
    }
}

void AkaiMpcController::sendButtonLedLocked(int buttonNote, uint8_t state)
{
    if (midiOutput == nullptr || buttonNote < 0 || buttonNote > 127)
        return;

    midiOutput->sendMessageNow(buildButtonLedCC(buttonNote, state));
}

void AkaiMpcController::sendAllLedsLocked()
{
    for (int i = 0; i < MpcPadSampler::numPads; ++i)
        sendPadRgbLocked(i, computeRestingPadRgb(i, cachedState));

    for (int cc : kKnownButtonLeds)
        sendButtonLedLocked(cc, computeRestingButtonLedLocked(cc));
}

void AkaiMpcController::turnOffAllLedsLocked()
{
    for (int i = 0; i < MpcPadSampler::numPads; ++i)
        sendPadRgbLocked(i, { 0, 0, 0 });

    for (int cc : kKnownButtonLeds)
        sendButtonLedLocked(cc, kLedOff);
}

} // namespace mmg
