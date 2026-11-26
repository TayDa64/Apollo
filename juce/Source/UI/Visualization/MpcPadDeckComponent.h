/*
  ==============================================================================

    MpcPadDeckComponent.h

    Togglable 16-pad Akai MPC-style Bank A pad deck for the Piano Roll.

    Phase 1 foundation (Round 2 Part 1, Slice 2):
    - 4x4 Akai MPC pad layout (A01..A16, bottom-left to top-right)
    - Ergonomic QWERTY key mapping (1234 / QWER / ASDF / ZXCV) + Key Learn
    - Hardware MIDI input selector + per-pad MIDI Learn + live visual feedback
    - Per-pad audio sample loading (.wav/.aif/.flac/.ogg/.mp3), drag-and-drop,
      expansion/library instrument assignment, and .xpm kit loading
    - Per-pad Level, Pan, Tune controls + optional Step/Live Rec to Piano Roll
    - ProjectState persistence (<MPC_PADS>)

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "../../Audio/AudioEngine.h"
#include "../../Project/ProjectState.h"
#include "../TrackList/TrackHeaderComponent.h"
#include <array>
#include <map>
#include <vector>

class MpcPadDeckComponent : public juce::Component,
                            public juce::FileDragAndDropTarget,
                            private mmg::AudioEngine::Listener,
                            private juce::Timer
{
public:
    class Listener
    {
    public:
        virtual ~Listener() = default;
        /** Fired when a pad (or hardware MIDI note) is triggered while Step/Live Rec is enabled. */
        virtual void mpcPadNoteRecorded(int midiNote, int velocity)
        {
            juce::ignoreUnused(midiNote, velocity);
        }
        /** Fired when sample-accurate Note Repeat or swung Timing Correct records exact-beat notes. */
        virtual void mpcPadNotesBatchRecorded(const std::vector<mmg::MpcRecordedNoteEvent>& events,
                                              bool startNewTransaction)
        {
            juce::ignoreUnused(events, startNewTransaction);
        }
        /** Fired when Shift+Quantize applies MPC Timing Correct to active track notes. */
        virtual void mpcQuantizeTrackRequested(mmg::MpcNoteRepeatDivision division, double swingPercent)
        {
            juce::ignoreUnused(division, swingPercent);
        }
        /** Fired for status bar feedback if desired. */
        virtual void mpcPadStatusMessage(const juce::String& message)
        {
            juce::ignoreUnused(message);
        }
    };

    MpcPadDeckComponent(mmg::AudioEngine& engine, Project::ProjectState* state);
    ~MpcPadDeckComponent() override;

    //==========================================================================
    void setProjectState(Project::ProjectState* state);
    void setActiveTrackContext(int projectTrackIndex, int audioTrackIndex, const juce::String& trackName);

    void setAvailableInstruments(const std::map<juce::String, std::vector<const mmg::InstrumentDefinition*>>& byCategory);
    void setAdditionalInstrumentMenuItems(const std::vector<UI::InstrumentMenuItem>& items);

    /** Handle QWERTY pad trigger or active Key Learn capture. Returns true if consumed. */
    bool handleKeyPress(const juce::KeyPress& key);

    /** Handle Windows ten-key numpad scan-code event when NumLock is OFF. Returns true if consumed. */
    bool handleWindowsNumpadKeyEvent(unsigned int scanCode,
                                     bool isExtended,
                                     unsigned int virtualKey,
                                     bool isKeyUp,
                                     bool isAutoRepeat);

    /** Sync persisted pad configs from ProjectState into MpcPadSampler. */
    void loadPadsFromProjectState();

    /** Save current pad configs into ProjectState (<MPC_PADS>). */
    void savePadsToProjectState();

    void addListener(Listener* listener) { listeners.add(listener); }
    void removeListener(Listener* listener) { listeners.remove(listener); }

    //==========================================================================
    // Component overrides
    void paint(juce::Graphics& g) override;
    void resized() override;
    void visibilityChanged() override;
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;
    void mouseMove(const juce::MouseEvent& event) override;
    void mouseExit(const juce::MouseEvent& event) override;
    bool keyPressed(const juce::KeyPress& key) override;
    bool keyStateChanged(bool isKeyDown) override;

    //==========================================================================
    // FileDragAndDropTarget overrides
    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void fileDragEnter(const juce::StringArray& files, int x, int y) override;
    void fileDragMove(const juce::StringArray& files, int x, int y) override;
    void fileDragExit(const juce::StringArray& files) override;
    void filesDropped(const juce::StringArray& files, int x, int y) override;

private:
    // AudioEngine::Listener
    void hardwareMidiNoteReceived(int noteNumber, float velocity, bool isNoteOn) override;
    void mpcHardwarePadTriggered(int padIndex, int resolvedMidiNote, float velocity, bool isNoteOn) override;
    void mpcHardwareActionReceived(mmg::MpcHardwareAction action, int value, bool isPressed) override;
    void mpcHardwareConnectionChanged(bool connected, const juce::String& deviceName) override;

    // Timer (glow decay + NumLock state + MIDI device list refresh)
    void timerCallback() override;

    //==========================================================================
    // Internal helpers
    int getPadIndexAt(juce::Point<int> point) const;
    void selectPad(int padIndex);
    void triggerPadFromUI(int padIndex, float velocity, bool autoReleaseTrackNote = false);
    void releasePadFromUI(int padIndex);
    void showPadContextMenu(int padIndex, juce::Point<int> screenPos);
    void browseAndLoadSampleForPad(int padIndex);
    void browseAndLoadXpmKit();
    void browseAndExportXpmKit();
    void loadXpmKitFile(const juce::File& xpmFile);
    void loadSampleFileForPad(int padIndex, const juce::File& file);
    void loadCatalogInstrumentForPad(int padIndex, const juce::String& instrumentId, const juce::String& displayName);

    void beginKeyLearn(int padIndex);
    void cancelKeyLearn();
    void beginMidiLearn(int padIndex);
    void cancelMidiLearn();

    void refreshMidiInputSelector();
    void syncInspectorFromSelectedPad();
    void syncHardwareLeds(bool forceFullRefresh = false);
    void updateToggleStyles();
    void setStatusText(const juce::String& text);
    void setRecordOverdubState(bool recActive, bool ovrActive, const juce::String& statusMsg);
    bool isRecordingOrOverdubbing() const { return stepRecordEnabled || overdubEnabled; }
    void releaseAnyReleasedQwertyKeys();
    bool isNumLockOff() const;
    void installNumpadKeyboardHook();
    void removeNumpadKeyboardHook();

    //==========================================================================
    mmg::AudioEngine& audioEngine;
    Project::ProjectState* projectState = nullptr;
    juce::ListenerList<Listener> listeners;

    int activeProjectTrackIndex = 0;
    int activeAudioTrackIndex = 0;
    juce::String activeTrackName { "Track 1" };

    // Header & routing controls
    juce::TextButton loadXpmButton { "Load .XPM" };
    juce::ComboBox midiInputSelector;
    juce::TextButton qwertyToggle { "Keys" };
    juce::TextButton fullLevelToggle { "Full" };
    juce::TextButton stepRecToggle { "Rec" };
    juce::TextButton overdubToggle { "Ovr" };

    // Performance row (Note Repeat, Division, Swing, Gate, 16-Level Mode, Quantize/TC)
    juce::TextButton noteRepeatToggle { "NR" };
    juce::ComboBox noteRepeatDivCombo;
    juce::ComboBox swingCombo;
    juce::TextButton sixteenLevelModeButton { "16L" };
    juce::TextButton quantizeToggle { "TC" };

    // Selected-pad inspector controls
    juce::TextButton loadSampleButton { "Sample..." };
    juce::TextButton keyLearnButton { "Key Learn" };
    juce::TextButton midiLearnButton { "MIDI Learn" };
    juce::TextButton clearPadButton { "Clear" };

    // Selected-pad voice & chop controls (Choke Group, One-Shot/Gate, Poly/Mono, Reverse)
    juce::ComboBox padMuteGroupCombo;
    juce::TextButton padPlayModeButton { "1-Shot" };
    juce::TextButton padPolyModeButton { "Poly" };
    juce::TextButton padReverseButton { "Rev" };

    juce::Slider padVolumeSlider;
    juce::Slider padPanSlider;
    juce::Slider padTuneSlider;
    bool updatingInspector = false;

    // File chooser kept alive for async native dialog
    std::unique_ptr<juce::FileChooser> activeFileChooser;

    // Available instruments for right-click assignment menu
    std::map<juce::String, std::vector<const mmg::InstrumentDefinition*>> availableInstruments;
    std::vector<UI::InstrumentMenuItem> additionalInstrumentMenuItems;

    // Interactive pad state
    std::array<juce::Rectangle<int>, mmg::MpcPadSampler::numPads> padBounds;
    std::array<float, mmg::MpcPadSampler::numPads> padFlash { {} };
    std::array<bool, mmg::MpcPadSampler::numPads> uiTriggeredLedFlash { {} };
    std::array<bool, mmg::MpcPadSampler::numPads> numpadPadHeld { {} };
    std::array<int, mmg::MpcPadSampler::numPads> qwertyHeldKeyCodes { {} };
    juce::Rectangle<int> padGridBounds;
    juce::Rectangle<int> inspectorBounds;

    int selectedPadIndex = 0;
    int hoveredPadIndex = -1;
    int mouseHeldPadIndex = -1;
    int keyLearnPadIndex = -1;
    int midiLearnPadIndex = -1;
    int activeBankIndex = 0; // 0=A, 1=B, 2=C, 3=D
    int sixteenLevelPadIndex = 0;
    mmg::MpcSixteenLevelMode sixteenLevelMode = mmg::MpcSixteenLevelMode::Velocity;
    int cachedNoteRepeatDivIndex = static_cast<int>(mmg::MpcNoteRepeatDivision::Sixteenth);
    bool cachedNoteRepeatActive = false;
    bool cachedQuantizeEnabled = false;

    bool qwertyEnabled = true;
    bool fullLevelEnabled = true;
    bool sixteenLevelEnabled = false;
    bool stepRecordEnabled = false;
    bool overdubEnabled = false;
    bool cachedNumLockOff = false;

    // Drag-and-drop visual state
    bool isFileDragOver = false;
    bool fileDragIsXpm = false;
    int fileDragHoverPad = -1;

    // MIDI device refresh tracking
    juce::StringArray cachedMidiDeviceIds;
    int midiRefreshTickCounter = 0;

    // Windows thread-local WH_KEYBOARD handle for NumLock-OFF ten-key pad capture
    void* winKeyboardHookHandle = nullptr;

    juce::String statusText { "Drop WAV/XPM on pads · NumLock OFF = 10-Key Pads · Right-click for instruments" };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MpcPadDeckComponent)
};
