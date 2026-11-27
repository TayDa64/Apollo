/*
  ==============================================================================

    AkaiMpcController.h

    Dedicated Akai MPC Studio (MK2 / Black / MK1) USB-MIDI hardware protocol
    handler and bi-directional LED feedback driver.

    Key responsibilities:
    - Distinguish Akai MPC control surface ports (e.g. "MPC Studio mk2 Public")
      from external MIDI keyboards and 3.5mm TRS passthrough ports
      ("MPC Studio mk2 MIDI Port").
    - Separate Channel 10 physical pads (mapped 1:1 to Apollo's 4x4 A01..A16
      pad grid) from Channel 1 hardware control buttons so pressing Play, Stop,
      Rec, Bank, Shift, Undo, etc. NEVER leaks stray notes into the selected
      track instrument.
    - Drive hardware RGB pad LEDs (MPC Studio Mk2 SysEx F0 47 47 4A 65 ...)
      and single/dual-color button backlight LEDs (Channel 1 CC 0=Off, 1=Dim,
      2=Full) with instant hit-flash and clean shutdown darkening.

  ==============================================================================
*/

#pragma once

#include <juce_audio_devices/juce_audio_devices.h>
#include "MpcPadSampler.h"
#include <array>
#include <cstdint>
#include <memory>

namespace mmg
{

//==============================================================================
enum class MpcHardwareModel
{
    None = 0,
    MpcStudioMk2,   // Model ID 0x4A: RGB pad SysEx (cmd 0x65), Ch1 CC button LEDs
    MpcStudioBlack, // Model ID 0x3D: Ch1 CC button LEDs + Ch10 pad LEDs
    MpcStudioMk1    // Original MPC Studio / Touch / Renaissance / Element
};

//==============================================================================
enum class MpcSixteenLevelMode
{
    Velocity = 0,   // Pad 0..15 -> 1/16 .. 16/16 velocity
    Tune     = 1,   // Pad 0..15 -> chromatic pitch spread (-7 .. +8 semitones)
    Decay    = 2,   // Pad 0..15 -> tight (25 ms) .. open (2000 ms) decay
    Filter   = 3    // Pad 0..15 -> warm LPF (220 Hz) .. wide open (20000 Hz)
};

//==============================================================================
enum class MpcHardwareAction
{
    None = 0,
    Play,           // Ch1 Note 82
    PlayStart,      // Ch1 Note 83
    Stop,           // Ch1 Note 81
    Record,         // Ch1 Note 73
    Overdub,        // Ch1 Note 80
    FullLevel,      // Ch1 Note 39
    SixteenLevel,   // Ch1 Note 40
    BankA,          // Ch1 Note 35
    BankB,          // Ch1 Note 36
    BankC,          // Ch1 Note 37
    BankD,          // Ch1 Note 38
    Shift,          // Ch1 Note 49
    Undo,           // Ch1 Note 67 (Shift+Undo = Redo)
    Erase,          // Ch1 Note 9  (Clear selected pad; Shift+Erase = All Notes Off)
    NoteRepeat,     // Ch1 Note 11 (Shift+NoteRepeat = Latch)
    Quantize,       // Ch1 Note 12 (Timing Correct sharing Swing%)
    TrackSelect,    // Ch1 Note 13 (Next track; Shift+Track = Prev track)
    ProgramSelect,  // Ch1 Note 14 (Cycle Bank A..D; Shift+Prog = Load .XPM)
    PadMute,        // Ch1 Note 4  (Mute active track; Shift+PadMute = Solo)
    Browse,         // Ch1 Note 50 (Browse files / Shift+Browse = Load .XPM)
    Main,           // Ch1 Note 52 (Toggle Arrange / Piano Roll)
    Locate,         // Ch1 Note 70 (Rewind playhead to 0.0s)
    Copy,           // Ch1 Note 122
    JogPress,       // Ch1 Note 111 (Jog wheel push: toggle MPC Pad Deck)
    JogWheelDelta,  // Ch1 CC 100  (relative delta: +N CW, -N CCW)
    TouchStripTouch,// Ch1 Note 78 (MPC Studio Mk2 touch strip finger touch on/off)
    TouchStripValue,// Ch1 CC 33   (MPC Studio Mk2 touch strip position 0..127)
    UnmappedButton  // Any other Ch1 hardware button (acknowledged visually, never plays synth)
};

//==============================================================================
struct MpcPadRgb
{
    uint8_t r = 0; // 0..127 (7-bit MIDI)
    uint8_t g = 0; // 0..127 (7-bit MIDI)
    uint8_t b = 0; // 0..127 (7-bit MIDI)

    bool operator==(const MpcPadRgb& other) const noexcept
    {
        return r == other.r && g == other.g && b == other.b;
    }

    bool operator!=(const MpcPadRgb& other) const noexcept
    {
        return !(*this == other);
    }
};

//==============================================================================
struct MpcLedSurfaceState
{
    std::array<MpcPadSourceType, MpcPadSampler::numPads> padSourceTypes {};
    std::array<bool, MpcPadSampler::numPads> padHasCustomSample {};
    std::array<bool, MpcPadSampler::numPads> padMuted {};
    std::array<bool, MpcPadSampler::numPads> padLazyChopAssigned {};
    int selectedPadIndex = 0;
    int midiLearnPadIndex = -1;
    int activeBank = 0; // 0=A, 1=B, 2=C, 3=D
    bool isPlaying = false;
    bool isRecording = false;
    bool isOverdubbing = false;
    bool isFullLevel = true;
    bool isSixteenLevel = false;
    MpcSixteenLevelMode sixteenLevelMode = MpcSixteenLevelMode::Velocity;
    int sixteenLevelPadIndex = 0;
    bool isShiftHeld = false;
    bool isNoteRepeatHeld = false;
    bool isNoteRepeatLatched = false;
    bool isQuantizeEnabled = false;
    bool isPadMuteMode = false;
    bool isLazyChopMode = false;
};

//==============================================================================
class AkaiMpcController
{
public:
    // Verified Akai MPC Studio Mk2 Channel 1 Button Note / LED CC numbers
    static constexpr int kBtnPadMute       = 4;
    static constexpr int kBtnErase         = 9;
    static constexpr int kBtnNoteRepeat    = 11;
    static constexpr int kBtnQuantize      = 12;
    static constexpr int kBtnTrackSelect   = 13;
    static constexpr int kBtnProgramSelect = 14;
    static constexpr int kBtnBankA         = 35;
    static constexpr int kBtnBankB         = 36;
    static constexpr int kBtnBankC         = 37;
    static constexpr int kBtnBankD         = 38;
    static constexpr int kBtnFullLevel     = 39;
    static constexpr int kBtnSixteenLevel  = 40;
    static constexpr int kBtnShift         = 49;
    static constexpr int kBtnBrowse        = 50;
    static constexpr int kBtnMain          = 52;
    static constexpr int kBtnUndo          = 67;
    static constexpr int kBtnLocate        = 70;
    static constexpr int kBtnRecord        = 73;
    static constexpr int kBtnTouchStripTouch = 78; // MPC Studio Mk2 touch strip finger touch
    static constexpr int kBtnOverdub       = 80;
    static constexpr int kBtnStop          = 81;
    static constexpr int kBtnPlay          = 82;
    static constexpr int kBtnPlayStart     = 83;
    static constexpr int kBtnJogPress      = 111; // Push encoder switch (no LED)
    static constexpr int kBtnCopy          = 122;

    static constexpr int kCcTouchStripValue = 33;  // MPC Studio Mk2 touch strip CC (0..127)
    static constexpr int kCcJogWheel       = 100;

    // Single-color button LED brightness states (Channel 1 CC value)
    static constexpr uint8_t kLedOff            = 0;
    static constexpr uint8_t kLedDim            = 1;
    static constexpr uint8_t kLedFull           = 2;

    // Dual-color (Red/White) button LED states on MPC Studio Mk2 (Channel 1 CC value)
    static constexpr uint8_t kDualLedOff        = 0;
    static constexpr uint8_t kDualLedColor1Dim  = 1; // Red Dim
    static constexpr uint8_t kDualLedColor2Dim  = 2; // White Dim
    static constexpr uint8_t kDualLedColor1Full = 3; // Red Full
    static constexpr uint8_t kDualLedColor2Full = 4; // White Full

    // Factory MPC Studio Mk2 Channel 10 pad note map (Pad A01..A16, bottom-left to top-right)
    static constexpr std::array<int, MpcPadSampler::numPads> kMpcStudioPadNotes = {
        37, 36, 42, 82, // Row 0 (bottom, A01..A04)
        40, 38, 46, 44, // Row 1 (A05..A08)
        48, 47, 45, 43, // Row 2 (A09..A12)
        49, 55, 51, 53  // Row 3 (top, A13..A16)
    };

    AkaiMpcController() = default;
    ~AkaiMpcController();

    //==========================================================================
    // Pure static protocol & classification helpers (unit-testable, no hardware)
    //==========================================================================
    static bool isMpcControlPortName(const juce::String& deviceName);
    static MpcHardwareModel detectModelFromPortName(const juce::String& deviceName);
    static bool isPreferredLedOutputPort(const juce::String& deviceName);

    /** Map an incoming Channel 10 pad note from an MPC Studio to physical pad index (0..15), or -1. */
    static int mapHardwarePadNoteToPadIndex(int midiNote, MpcHardwareModel model);

    /** Map an incoming Channel 1 button note from an MPC Studio to an Apollo hardware action. */
    static MpcHardwareAction mapChannel1NoteToAction(int midiNote);

    /** Decode Akai relative 7-bit jog wheel CC 100 value into signed step delta (+CW / -CCW). */
    static int decodeJogWheelDelta(int ccValue);

    /** Bank transpose in semitones for TrackNote pads (Bank A=0, B=+12, C=+24, D=-12). */
    static int bankIndexToTransposeSemitones(int bankIndex);

    /** Velocity scalar (1/16 .. 1.0) for 16-Level Velocity mode on padIndex (0..15). */
    static float computeSixteenLevelVelocity(int padIndex);

    /** Semitone offset (-7 .. +8 st, 0 st at pad 7) for 16-Level Tune mode on padIndex (0..15). */
    static float computeSixteenLevelTuneSemitones(int padIndex);

    /** Percussive decay duration (25 ms .. 2000 ms) for 16-Level Decay mode on padIndex (0..15). */
    static float computeSixteenLevelDecayMs(int padIndex);

    /** Low-pass filter cutoff (220 Hz .. 20000 Hz) for 16-Level Filter mode on padIndex (0..15). */
    static float computeSixteenLevelFilterCutoffHz(int padIndex);

    /** Human-readable label for a 16-Level mode ("Velocity", "Tune", "Decay", "Filter"). */
    static juce::String getSixteenLevelModeName(MpcSixteenLevelMode mode);

    /** Returns true if buttonNote addresses a dual-color (Red/White) LED on MPC Studio Mk2. */
    static bool isDualColorButtonLed(int buttonNote);

    /** Resolve semantic resting/pressed LED CC value for a single- or dual-color button. */
    static uint8_t encodeButtonLedState(int buttonNote, bool active, bool useAltColor = false);

    /** Build an Akai MPC Studio Mk2 RGB pad LED SysEx message (F0 47 47 4A 65 00 04 pad R G B F7). */
    static juce::MidiMessage buildMk2PadRgbSysEx(int padIndex, uint8_t r7, uint8_t g7, uint8_t b7);

    /** Build an Akai MPC Studio button backlight CC message on Channel 1 (B0 cc state). */
    static juce::MidiMessage buildButtonLedCC(int buttonNote, uint8_t ledState);

    /** Compute resting and hit-flash RGB colors (7-bit 0..127) for a pad. */
    static MpcPadRgb computeRestingPadRgb(int padIndex, const MpcLedSurfaceState& state);
    static MpcPadRgb computeHitPadRgb(int padIndex, const MpcLedSurfaceState& state, float velocity);
    static uint8_t computeRestingButtonLedForState(int buttonNote, const MpcLedSurfaceState& state);

    static const std::array<int, 23>& getKnownButtonLedNumbers();

    //==========================================================================
    // Hardware MIDI Output Lifecycle & Live LED Updates (thread-safe)
    //==========================================================================
    /** Scan MIDI output devices and open/maintain connection to an Akai MPC control port.
        Returns true if an MPC output device is connected and ready for LED feedback. */
    bool refreshOutputDevice(bool allowConnection);

    /** Darken all LEDs cleanly and close the MIDI output device without deadlocking on Windows WinMM. */
    void shutdown();

    bool isConnected() const;
    MpcHardwareModel getConnectedModel() const;
    juce::String getConnectedDeviceName() const;

    /** Update full surface state (pads, selection, learn, bank, transport, toggles) and sync LEDs. */
    void updateSurfaceState(const MpcLedSurfaceState& state, bool forceFullRefresh = false);

    /** Fast transport LED sync (Play/Stop). */
    void setTransportPlaying(bool playing);

    /** Instant pad LED hit flash (active=true) or restore to resting color (active=false). */
    void setPadHitFlash(int padIndex, float velocity, bool active);

    /** Clear any stuck held-pad flash flags and restore all resting LEDs (e.g. All Notes Off panic). */
    void clearHeldPadsAndRefresh();

    /** Instant button backlight pulse (pressed=true -> Full, pressed=false -> resting Dim/Full). */
    void pulseButtonLed(int buttonNote, bool pressed);

    /** Force-send all 16 pad RGB LEDs and all known button LEDs. */
    void refreshAllLeds();

private:
    static void releaseOutputSafely(std::unique_ptr<juce::MidiOutput> out);
    void sendPadRgbLocked(int padIndex, MpcPadRgb rgb);
    void sendButtonLedLocked(int buttonNote, uint8_t state);
    void sendAllLedsLocked();
    void turnOffAllLedsLocked();
    uint8_t computeRestingButtonLedLocked(int buttonNote) const;

    mutable juce::CriticalSection outputLock;
    std::unique_ptr<juce::MidiOutput> midiOutput;
    bool ledOutputEnabled = false;
    juce::String connectedDeviceId;
    juce::String connectedDeviceName;
    MpcHardwareModel connectedModel = MpcHardwareModel::None;

    MpcLedSurfaceState cachedState;
    std::array<bool, MpcPadSampler::numPads> padHeld {};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AkaiMpcController)
};

} // namespace mmg
