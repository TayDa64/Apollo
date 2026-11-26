/*
  ==============================================================================

    MpcHardwareAndNumpadTests.cpp

    Headless C++ verification suite for:
    - Finding #2: Ten-Key Numpad 16-Pad scan code mapping (NumLock OFF) +
                  preservation of existing QWERTY & Key Learn bindings.
    - Finding #4: Akai MPC Studio (MK2 / Black / MK1) port detection,
                  Channel 10 pad vs Channel 1 button separation, jog wheel
                  decoding, RGB pad SysEx encoding, and button LED CC encoding.

  ==============================================================================
*/

#include <juce_core/juce_core.h>
#include <juce_audio_devices/juce_audio_devices.h>
#include "Audio/MpcPadSampler.h"
#include "Audio/AkaiMpcController.h"

#include <chrono>
#include <cstring>
#include <iostream>
#include <set>
#include <vector>

namespace
{
int gFailures = 0;

void expect(bool condition, const char* expr, int line)
{
    if (!condition)
    {
        std::cerr << "[FAIL] Line " << line << ": " << expr << std::endl;
        ++gFailures;
    }
}

#define EXPECT(cond) expect((cond), #cond, __LINE__)

void testTenKeyNumpadMapping()
{
    using mmg::MpcPadSampler;

    struct NumpadCase
    {
        unsigned int scanCode;
        bool isExtended;
        unsigned int vk;
        int expectedPad;
        const char* expectedBadge;
    };

    const std::vector<NumpadCase> all16 = {
        { 0x52, false, 0x2D, 0,  "0"   }, // Numpad 0 (VK_INSERT when NumLock OFF) -> A01
        { 0x50, false, 0x28, 1,  "2"   }, // Numpad 2 (VK_DOWN)   -> A02
        { 0x53, false, 0x2E, 2,  "."   }, // Numpad . (VK_DELETE) -> A03
        { 0x1C, true,  0x0D, 3,  "ENT" }, // Numpad Enter         -> A04
        { 0x4F, false, 0x23, 4,  "1"   }, // Numpad 1 (VK_END)    -> A05
        { 0x4C, false, 0x0C, 5,  "5"   }, // Numpad 5 (VK_CLEAR)  -> A06
        { 0x4D, false, 0x27, 6,  "6"   }, // Numpad 6 (VK_RIGHT)  -> A07
        { 0x51, false, 0x22, 7,  "3"   }, // Numpad 3 (VK_NEXT)   -> A08
        { 0x4B, false, 0x25, 8,  "4"   }, // Numpad 4 (VK_LEFT)   -> A09
        { 0x48, false, 0x26, 9,  "8"   }, // Numpad 8 (VK_UP)     -> A10
        { 0x49, false, 0x21, 10, "9"   }, // Numpad 9 (VK_PRIOR)  -> A11
        { 0x4E, false, 0x6B, 11, "+"   }, // Numpad + (VK_ADD)    -> A12
        { 0x47, false, 0x24, 12, "7"   }, // Numpad 7 (VK_HOME)   -> A13
        { 0x35, true,  0x6F, 13, "/"   }, // Numpad / (VK_DIVIDE) -> A14
        { 0x37, false, 0x6A, 14, "*"   }, // Numpad * (VK_MULTIPLY)-> A15
        { 0x4A, false, 0x6D, 15, "-"   }  // Numpad - (VK_SUBTRACT)-> A16
    };

    std::set<int> seenPads;
    for (const auto& tc : all16)
    {
        const int mapped = MpcPadSampler::findPadIndexForNumpadScanCode(tc.scanCode, tc.isExtended, tc.vk);
        EXPECT(mapped == tc.expectedPad);
        seenPads.insert(mapped);
        EXPECT(MpcPadSampler::getNumpadKeyBadgeForPad(tc.expectedPad) == juce::String(tc.expectedBadge));
    }
    EXPECT((int)seenPads.size() == MpcPadSampler::numPads);
    EXPECT(MpcPadSampler::getNumpadKeyBadgeForPad(-1) == "--");
    EXPECT(MpcPadSampler::getNumpadKeyBadgeForPad(16) == "--");

    // Dedicated navigation keys (isExtended == true) MUST NEVER trigger numpad pads
    const unsigned int navScans[] = { 0x47, 0x48, 0x49, 0x4B, 0x4D, 0x4F, 0x50, 0x51, 0x52, 0x53 };
    for (unsigned int sc : navScans)
        EXPECT(MpcPadSampler::findPadIndexForNumpadScanCode(sc, true, 0) == -1);

    // Main Enter (0x1C, non-extended), Main Slash (0x35, non-extended), PrintScreen (0x37 ext / VK_SNAPSHOT)
    EXPECT(MpcPadSampler::findPadIndexForNumpadScanCode(0x1C, false, 0x0D) == -1);
    EXPECT(MpcPadSampler::findPadIndexForNumpadScanCode(0x35, false, 0xBF) == -1);
    EXPECT(MpcPadSampler::findPadIndexForNumpadScanCode(0x37, true,  0x2C) == -1);
    EXPECT(MpcPadSampler::findPadIndexForNumpadScanCode(0x37, false, 0x2C) == -1);
    EXPECT(MpcPadSampler::findPadIndexForNumpadScanCode(0x39, false, 0x20) == -1); // Space

    // Verify all 16 existing QWERTY bindings remain untouched & independent
    MpcPadSampler sampler;
    const int expectedQwerty[16] = {
        'Z', 'X', 'C', 'V',
        'A', 'S', 'D', 'F',
        'Q', 'W', 'E', 'R',
        '1', '2', '3', '4'
    };
    for (int i = 0; i < MpcPadSampler::numPads; ++i)
    {
        EXPECT(sampler.getPadConfig(i).keyCode == expectedQwerty[i]);
        EXPECT(sampler.findPadIndexForKeyCode(expectedQwerty[i]) == i);
    }

    // Custom Key Learn remapping does not disturb numpad mapping
    sampler.setPadKeyCode(0, 'M');
    EXPECT(sampler.findPadIndexForKeyCode('M') == 0);
    EXPECT(sampler.findPadIndexForKeyCode('m') == 0);
    EXPECT(MpcPadSampler::findPadIndexForNumpadScanCode(0x52, false, 0x2D) == 0);
}

void testMpcPortClassification()
{
    using mmg::AkaiMpcController;
    using mmg::MpcHardwareModel;

    EXPECT(AkaiMpcController::isMpcControlPortName("MPC Studio mk2 Public"));
    EXPECT(AkaiMpcController::detectModelFromPortName("MPC Studio mk2 Public") == MpcHardwareModel::MpcStudioMk2);
    EXPECT(AkaiMpcController::isPreferredLedOutputPort("MPC Studio mk2 Public"));

    // External 3.5mm TRS DIN passthrough port must NOT be treated as MPC control buttons
    EXPECT(!AkaiMpcController::isMpcControlPortName("MPC Studio mk2 MIDI Port"));
    EXPECT(AkaiMpcController::detectModelFromPortName("MPC Studio mk2 MIDI Port") == MpcHardwareModel::None);
    EXPECT(!AkaiMpcController::isPreferredLedOutputPort("MPC Studio mk2 MIDI Port"));

    // Standard MIDI keyboards & interfaces must NOT be classified as MPC control ports
    EXPECT(!AkaiMpcController::isMpcControlPortName("Focusrite USB MIDI"));
    EXPECT(!AkaiMpcController::isMpcControlPortName("RedNet Control"));
    EXPECT(!AkaiMpcController::isMpcControlPortName("Microsoft GS Wavetable Synth"));
    EXPECT(!AkaiMpcController::isMpcControlPortName("MPK mini 3"));
    EXPECT(!AkaiMpcController::isMpcControlPortName(""));

    // Other MPC models
    EXPECT(AkaiMpcController::isMpcControlPortName("MPC Studio Black"));
    EXPECT(AkaiMpcController::detectModelFromPortName("MPC Studio Black") == MpcHardwareModel::MpcStudioBlack);
    EXPECT(AkaiMpcController::isPreferredLedOutputPort("MPC Studio Black"));

    EXPECT(AkaiMpcController::isMpcControlPortName("MPC Studio Public"));
    EXPECT(AkaiMpcController::detectModelFromPortName("MPC Studio Public") == MpcHardwareModel::MpcStudioMk1);

    EXPECT(AkaiMpcController::isMpcControlPortName("MPC Studio Private"));
    EXPECT(!AkaiMpcController::isPreferredLedOutputPort("MPC Studio Private"));
}

void testMpcPadAndButtonMapping()
{
    using mmg::AkaiMpcController;
    using mmg::MpcHardwareModel;
    using mmg::MpcHardwareAction;

    // All 16 physical MPC Studio Mk2 Channel 10 pad notes -> 0..15 bijectively
    std::set<int> pads;
    for (int i = 0; i < 16; ++i)
    {
        const int note = AkaiMpcController::kMpcStudioPadNotes[(size_t)i];
        const int idx = AkaiMpcController::mapHardwarePadNoteToPadIndex(note, MpcHardwareModel::MpcStudioMk2);
        EXPECT(idx == i);
        pads.insert(idx);
    }
    EXPECT((int)pads.size() == 16);

    // Chromatic fallback for notes not in factory map (e.g. 39, 41, 50)
    EXPECT(AkaiMpcController::mapHardwarePadNoteToPadIndex(39, MpcHardwareModel::MpcStudioMk1) == 3);
    EXPECT(AkaiMpcController::mapHardwarePadNoteToPadIndex(41, MpcHardwareModel::MpcStudioMk1) == 5);
    EXPECT(AkaiMpcController::mapHardwarePadNoteToPadIndex(50, MpcHardwareModel::MpcStudioMk1) == 14);
    EXPECT(AkaiMpcController::mapHardwarePadNoteToPadIndex(12, MpcHardwareModel::MpcStudioMk2) == -1);
    EXPECT(AkaiMpcController::mapHardwarePadNoteToPadIndex(127, MpcHardwareModel::MpcStudioMk2) == -1);

    // Verified Channel 1 hardware control buttons
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(82)  == MpcHardwareAction::Play);
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(83)  == MpcHardwareAction::PlayStart);
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(81)  == MpcHardwareAction::Stop);
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(73)  == MpcHardwareAction::Record);
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(80)  == MpcHardwareAction::Overdub);
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(39)  == MpcHardwareAction::FullLevel);
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(40)  == MpcHardwareAction::SixteenLevel);
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(35)  == MpcHardwareAction::BankA);
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(36)  == MpcHardwareAction::BankB);
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(37)  == MpcHardwareAction::BankC);
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(38)  == MpcHardwareAction::BankD);
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(49)  == MpcHardwareAction::Shift);
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(67)  == MpcHardwareAction::Undo);
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(9)   == MpcHardwareAction::Erase);
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(11)  == MpcHardwareAction::NoteRepeat);
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(12)  == MpcHardwareAction::Quantize);
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(13)  == MpcHardwareAction::TrackSelect);
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(14)  == MpcHardwareAction::ProgramSelect);
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(4)   == MpcHardwareAction::PadMute);
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(50)  == MpcHardwareAction::Browse);
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(52)  == MpcHardwareAction::Main);
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(70)  == MpcHardwareAction::Locate);
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(122) == MpcHardwareAction::Copy);
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(111) == MpcHardwareAction::JogPress);

    // Unmapped Channel 1 button must be classified as UnmappedButton (swallowed, never synth note)
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(60) == MpcHardwareAction::UnmappedButton);
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(0)  == MpcHardwareAction::UnmappedButton);
    EXPECT(AkaiMpcController::mapChannel1NoteToAction(127) == MpcHardwareAction::UnmappedButton);

    // 16-Level velocity ramp (pad 0 = 1/16 .. pad 15 = 16/16)
    EXPECT(AkaiMpcController::computeSixteenLevelVelocity(0)  > 0.06f && AkaiMpcController::computeSixteenLevelVelocity(0) < 0.07f);
    EXPECT(AkaiMpcController::computeSixteenLevelVelocity(15) == 1.0f);
    for (int i = 1; i < 16; ++i)
        EXPECT(AkaiMpcController::computeSixteenLevelVelocity(i) > AkaiMpcController::computeSixteenLevelVelocity(i - 1));

    // Dual-color vs single-color button LED encoding
    EXPECT(AkaiMpcController::isDualColorButtonLed(AkaiMpcController::kBtnPadMute));
    EXPECT(AkaiMpcController::isDualColorButtonLed(AkaiMpcController::kBtnErase));
    EXPECT(AkaiMpcController::isDualColorButtonLed(AkaiMpcController::kBtnQuantize));
    EXPECT(AkaiMpcController::isDualColorButtonLed(AkaiMpcController::kBtnTrackSelect));
    EXPECT(AkaiMpcController::isDualColorButtonLed(AkaiMpcController::kBtnProgramSelect));
    EXPECT(AkaiMpcController::isDualColorButtonLed(AkaiMpcController::kBtnCopy));
    EXPECT(!AkaiMpcController::isDualColorButtonLed(AkaiMpcController::kBtnPlay));
    EXPECT(!AkaiMpcController::isDualColorButtonLed(AkaiMpcController::kBtnStop));
    EXPECT(!AkaiMpcController::isDualColorButtonLed(AkaiMpcController::kBtnBankA));

    EXPECT(AkaiMpcController::encodeButtonLedState(AkaiMpcController::kBtnPlay, false) == AkaiMpcController::kLedDim);
    EXPECT(AkaiMpcController::encodeButtonLedState(AkaiMpcController::kBtnPlay, true)  == AkaiMpcController::kLedFull);
    EXPECT(AkaiMpcController::encodeButtonLedState(AkaiMpcController::kBtnTrackSelect, false) == AkaiMpcController::kDualLedColor2Dim);
    EXPECT(AkaiMpcController::encodeButtonLedState(AkaiMpcController::kBtnTrackSelect, true)  == AkaiMpcController::kDualLedColor1Full);

    // Jog wheel relative 7-bit decoding
    EXPECT(AkaiMpcController::decodeJogWheelDelta(1)   == 1);
    EXPECT(AkaiMpcController::decodeJogWheelDelta(5)   == 5);
    EXPECT(AkaiMpcController::decodeJogWheelDelta(127) == -1);
    EXPECT(AkaiMpcController::decodeJogWheelDelta(125) == -3);
    EXPECT(AkaiMpcController::decodeJogWheelDelta(0)   == 0);
    EXPECT(AkaiMpcController::decodeJogWheelDelta(64)  == 0);

    // Bank transpose
    EXPECT(AkaiMpcController::bankIndexToTransposeSemitones(0) == 0);
    EXPECT(AkaiMpcController::bankIndexToTransposeSemitones(1) == 12);
    EXPECT(AkaiMpcController::bankIndexToTransposeSemitones(2) == 24);
    EXPECT(AkaiMpcController::bankIndexToTransposeSemitones(3) == -12);
    EXPECT(AkaiMpcController::bankIndexToTransposeSemitones(99) == -12);
    EXPECT(AkaiMpcController::bankIndexToTransposeSemitones(-5) == 0);
}

void testMpcLedProtocolEncoding()
{
    using mmg::AkaiMpcController;
    using mmg::MpcLedSurfaceState;
    using mmg::MpcPadSourceType;

    // Exact MPC Studio Mk2 RGB Pad LED SysEx: F0 47 47 4A 65 00 04 00 7F 00 00 F7
    const auto redPad0 = AkaiMpcController::buildMk2PadRgbSysEx(0, 0x7F, 0x00, 0x00);
    EXPECT(redPad0.isSysEx());
    EXPECT(redPad0.getRawDataSize() == 12);
    const auto* raw = redPad0.getRawData();
    const uint8_t expected[12] = { 0xF0, 0x47, 0x47, 0x4A, 0x65, 0x00, 0x04, 0x00, 0x7F, 0x00, 0x00, 0xF7 };
    for (int i = 0; i < 12; ++i)
        EXPECT(raw[i] == expected[i]);

    // Boundary clamping: pad > 15 and RGB > 127 must clamp strictly to 7-bit MIDI safe values
    const auto clampedPad = AkaiMpcController::buildMk2PadRgbSysEx(99, 255, 200, 128);
    EXPECT(clampedPad.getRawDataSize() == 12);
    EXPECT(clampedPad.getRawData()[7]  == 0x0F);
    EXPECT(clampedPad.getRawData()[8]  == 0x7F);
    EXPECT(clampedPad.getRawData()[9]  == 0x7F);
    EXPECT(clampedPad.getRawData()[10] == 0x7F);

    // Button LED CC on Channel 1: Play (82) Full (2) -> B0 52 02
    const auto playFull = AkaiMpcController::buildButtonLedCC(AkaiMpcController::kBtnPlay, AkaiMpcController::kLedFull);
    EXPECT(playFull.isController());
    EXPECT(playFull.getChannel() == 1);
    EXPECT(playFull.getControllerNumber() == 82);
    EXPECT(playFull.getControllerValue() == 2);
    EXPECT(playFull.getRawDataSize() == 3);
    EXPECT(playFull.getRawData()[0] == 0xB0);
    EXPECT(playFull.getRawData()[1] == 82);
    EXPECT(playFull.getRawData()[2] == 2);

    // Distinct RGB colors for TrackNote, SampleFile, Instrument, MIDI Learn, and Hit Flash
    MpcLedSurfaceState state;
    state.selectedPadIndex = 0;
    state.midiLearnPadIndex = 3;
    state.padSourceTypes[1] = MpcPadSourceType::SampleFile;
    state.padHasCustomSample[1] = true;
    state.padSourceTypes[2] = MpcPadSourceType::Instrument;
    state.padHasCustomSample[2] = true;

    const auto trkCol = AkaiMpcController::computeRestingPadRgb(4, state);
    const auto selCol = AkaiMpcController::computeRestingPadRgb(0, state);
    const auto wavCol = AkaiMpcController::computeRestingPadRgb(1, state);
    const auto instCol = AkaiMpcController::computeRestingPadRgb(2, state);
    const auto learnCol = AkaiMpcController::computeRestingPadRgb(3, state);
    const auto hitCol = AkaiMpcController::computeHitPadRgb(4, state, 1.0f);

    EXPECT(trkCol != wavCol);
    EXPECT(wavCol != instCol);
    EXPECT(trkCol != learnCol);
    EXPECT(selCol.r > trkCol.r);
    EXPECT(hitCol.r >= trkCol.r && hitCol.g >= trkCol.g && hitCol.b >= trkCol.b);
    EXPECT(hitCol.r <= 127 && hitCol.g <= 127 && hitCol.b <= 127);

    // 16-Level mode RGB gradient must monotonically increase in brightness from Pad 0 to Pad 15
    MpcLedSurfaceState sixteenState;
    sixteenState.isSixteenLevel = true;
    sixteenState.sixteenLevelPadIndex = 0;
    const auto lvl0  = AkaiMpcController::computeRestingPadRgb(0, sixteenState);
    const auto lvl7  = AkaiMpcController::computeRestingPadRgb(7, sixteenState);
    const auto lvl15 = AkaiMpcController::computeRestingPadRgb(15, sixteenState);
    EXPECT(lvl0.r < lvl7.r && lvl7.r < lvl15.r);
    EXPECT(lvl15.r <= 127 && lvl15.g <= 127 && lvl15.b <= 127);

    EXPECT(AkaiMpcController::getKnownButtonLedNumbers().size() == 23);
}

void testLiveHardwareLifecycleNoHang()
{
    using mmg::AkaiMpcController;
    using mmg::MpcLedSurfaceState;

    const auto t0 = std::chrono::steady_clock::now();
    AkaiMpcController controller;

    const bool connected = controller.refreshOutputDevice(true);
    std::cout << "[LIVE] refreshOutputDevice(true) -> connected=" << (connected ? "true" : "false")
              << " name=\"" << controller.getConnectedDeviceName() << "\"" << std::endl;

    if (connected)
    {
        MpcLedSurfaceState state;
        state.selectedPadIndex = 0;
        state.activeBank = 0;
        state.isPlaying = false;
        state.isFullLevel = true;
        controller.updateSurfaceState(state, true);
        controller.setPadHitFlash(0, 1.0f, true);
        controller.clearHeldPadsAndRefresh();

        // Toggle OFF then ON (must NOT trigger Akai Windows midiOutClose deadlock!)
        const bool afterMute = controller.refreshOutputDevice(false);
        EXPECT(!afterMute);
        EXPECT(!controller.isConnected());

        const bool afterUnmute = controller.refreshOutputDevice(true);
        EXPECT(afterUnmute);
        EXPECT(controller.isConnected());
    }

    controller.shutdown();
    EXPECT(!controller.isConnected());

    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();
    std::cout << "[LIVE] Full connect/LED/mute/unmute/shutdown completed in " << elapsedMs << " ms" << std::endl;
    EXPECT(elapsedMs < 3000);
}

} // namespace

int main(int argc, char* argv[])
{
    testTenKeyNumpadMapping();
    testMpcPortClassification();
    testMpcPadAndButtonMapping();
    testMpcLedProtocolEncoding();

    for (int i = 1; i < argc; ++i)
    {
        if (std::strcmp(argv[i], "--live-hardware") == 0)
            testLiveHardwareLifecycleNoHang();
    }

    if (gFailures == 0)
    {
        std::cout << "ALL MPC HARDWARE & TEN-KEY NUMPAD TESTS PASSED" << std::endl;
        return 0;
    }
    std::cerr << gFailures << " TEST(S) FAILED" << std::endl;
    return 1;
}
