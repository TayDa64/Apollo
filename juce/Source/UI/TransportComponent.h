/*
  ==============================================================================

    TransportComponent.h
    
    Transport controls: play, pause, stop, position, BPM.

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "../Application/AppState.h"
#include "../Audio/AudioEngine.h"

// Forward declaration
class AudioSettingsDialog;

//==============================================================================
/**
    Transport bar component with playback controls and time display.
*/
class TransportComponent  : public juce::Component,
                           private AppState::Listener,
                           private mmg::AudioEngine::Listener,
                           private juce::Timer
{
public:
    //==============================================================================
    TransportComponent(AppState& state, mmg::AudioEngine& engine);
    ~TransportComponent() override;

    //==============================================================================
    void paint(juce::Graphics&) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& event) override;
    
    //==============================================================================
    /** Listener for transport events */
    class Listener
    {
    public:
        virtual ~Listener() = default;
        virtual void transportPlayRequested() = 0;
        virtual void transportPauseRequested() = 0;
        virtual void transportStopRequested() = 0;
        virtual void transportRecordRequested() {}
        virtual void transportClickToggled(bool enabled) { juce::ignoreUnused(enabled); }
        virtual void transportCountInChanged(int bars) { juce::ignoreUnused(bars); }
        virtual void transportPositionChanged(double newPosition) = 0;
        virtual void transportBPMChanged(int newBPM) = 0;
        virtual void toolsMenuItemSelected(int itemId) {}  // 1=Instruments, 2=FX, 3=Expansions, 4=Mixer, 5=Takes, 6=Controls
        virtual void transportSaveRequested(bool forceSaveAs, bool exportMidiOnly) { juce::ignoreUnused(forceSaveAs, exportMidiOnly); }
        virtual void transportExportMixWavRequested() {}
        virtual void transportOpenFileRequested(const juce::File& file) { juce::ignoreUnused(file); }
    };
    
    void addListener(Listener* listener);
    void removeListener(Listener* listener);

    /** Sync the displayed BPM slider to a loaded or generated song's BPM. */
    void setBPM(int bpm, bool sendNotification = false);

    /** Display a transient status message in the transport bar (e.g. recording/count-in/input error). */
    void showTransientStatus(const juce::String& text, juce::Colour colour);

    /** Sync Click toggle & Count-In selector from AudioTrackEngine. */
    void syncClickAndCountInFromEngine();

    /** Programmatically set/query Metronome Click and Count-In state. */
    void setClickEnabled(bool enabled, bool notifyListeners = false);
    bool isClickEnabled() const;
    void setCountInBars(int bars, bool notifyListeners = false);
    int getCountInBars() const;
    void setAudioRecordingActive(bool isRecording);
    void setCountInStatus(bool isCountingIn, int remainingBeats = 0);

    /** Optional provider used by the Tools menu to display checkmarks for open tools. */
    void setToolActiveProvider(std::function<bool(int)> provider) { toolActiveProvider = std::move(provider); }

    /** Slice 7 (#7a): Explicit WAV export callbacks from the Save As menu (100% compatible with existing listeners). */
    std::function<void()> onExportMasterWavRequested;
    std::function<void()> onExportLiveMixWavRequested;

    /** Slice 7 Round-2 (#5): Build/inspect the Save As popup menu (Save Project, Export Master WAV, Export Live Mix WAV, Export MIDI). */
    juce::PopupMenu buildSaveOptionsMenu() const;
    juce::StringArray getSaveMenuLabels() const;

    /** Slice 7 (#10): Sanitize multi-line status/error text into a crisp single-line summary. */
    static juce::String sanitizeStatusLine(const juce::String& raw, int maxChars = 48);

    /** Supported file wildcard for the Open Project / MIDI / Stem / Audio file chooser. */
    static juce::String getOpenFileWildcard();

    /** Inspection helpers for BPM change safeguard state & diagnostics. */
    bool isBpmSafeguardWarningActive() const noexcept { return bpmDivergedWarning; }
    juce::String getBpmControlTooltip() { return bpmSlider.getTooltip(); }
    juce::String getStatusText() const { return statusLabel.getText(); }
    juce::String getStatusTooltip() { return statusLabel.getTooltip(); }

    /** Slice 18B: Sync/inspect Transport Rec button ("Rec" / "ARM" / "REC" / "CI.."). */
    void refreshTransportButtonStates() { updateButtonStates(); }
    juce::String getRecordButtonTextForTest() const { return recButton.getButtonText(); }

    /** Slice 18.1: Inspect Transport status banner text and colour (G18.1-02). */
    juce::String getStatusTextForTest() const { return statusLabel.getText(); }
    juce::Colour getStatusColourForTest() const { return statusLabel.findColour(juce::Label::textColourId); }

    /** Slice 18.2: Inspect Transport bar:beat readout (G18.2-03). */
    juce::String getBarBeatTextForTest() const { return barBeatDisplay.getText(); }
    void refreshTimeDisplay() { currentPosition = audioEngine.getPlaybackPosition(); updateTimeDisplay(); }

private:
    //==============================================================================
    /** Custom vector-drawn Metronome Pendulum icon button (left-click toggles click, right-click opens Count-In menu). */
    class MetronomeButton : public juce::Button
    {
    public:
        MetronomeButton();
        void paintButton(juce::Graphics& g, bool isMouseOver, bool isButtonDown) override;
        void mouseDown(const juce::MouseEvent& event) override;

        void setAnimationState(float pendulumAngleRadians, float beatPulse, bool countingIn);

        std::function<void()> onRightClick;

    private:
        float pendulumAngle = 0.38f;
        float pulseAmount = 0.0f;
        bool isCountingIn = false;
    };

    /** Ultra-compact Count-In badge pill ("CI" / "1B" / "2B"; left-click cycles, right-click opens menu). */
    class CountInPillButton : public juce::Button
    {
    public:
        CountInPillButton();
        void paintButton(juce::Graphics& g, bool isMouseOver, bool isButtonDown) override;
        void mouseDown(const juce::MouseEvent& event) override;

        void setCountInBars(int bars);
        int getCountInBars() const noexcept { return countInBars; }
        void setCountdownState(bool countingIn, int remainingBeats, float beatPulse);

        std::function<void()> onRightClick;

    private:
        int countInBars = 0;
        bool isCountingIn = false;
        int countdownBeats = 0;
        float pulseAmount = 0.0f;
    };

    //==============================================================================
    void setupButtons();
    void setupSliders();
    void setupLabels();
    void setStatusText(const juce::String& text, juce::Colour colour);
    void syncRecordingStatusBanner(bool isAudioRec, bool isMidiRecArmed, bool isEnginePlaying);
    juce::String getCapabilityHelperText() const;
    juce::String buildStatusTooltip(const juce::String& status) const;
    void updateButtonStates();
    void updateSaveButtonState(bool force = false);
    void showSaveOptionsMenu();
    void showCountInMenu(juce::Component* target);
    void updateMetronomeAndCountInTooltips();
    void updateTimeDisplay();
    void updateBpmSafeguardHighlight();
    
    // Button callbacks
    void playClicked();
    void pauseClicked();
    void stopClicked();
    
    // AppState::Listener
    void onNewProjectCreated() override;
    void onProjectLoaded(const juce::File& file) override;
    void onGenerationStarted() override;
    void onGenerationProgress(const GenerationProgress& progress) override;
    void onGenerationCompleted(const juce::File& outputFile) override;
    void onGenerationError(const juce::String& error) override;
    void onConnectionStatusChanged(bool connected) override;
    void onSessionContextChanged() override;
    void onTransportBpmChanged(int newBpm) override;
    
    // AudioEngine::Listener
    void transportStateChanged(mmg::AudioEngine::TransportState newState) override;
    void audioDeviceChanged() override;
    void playbackPositionChanged(double positionSeconds) override;
    void audioRecordingStateChanged(bool isRecording) override;
    
    // Timer
    void timerCallback() override;
    
    //==============================================================================
    AppState& appState;
    mmg::AudioEngine& audioEngine;
    juce::ListenerList<Listener> listeners;
    
    // Transport buttons
    juce::TextButton playButton{ "Play" };
    juce::TextButton pauseButton{ "Pause" };
    juce::TextButton stopButton{ "Stop" };
    juce::TextButton recButton{ "Rec" };
    juce::TextButton loopButton{ "Loop" };
    MetronomeButton metronomeButton;
    CountInPillButton countInButton;
    
    // Position slider
    juce::Slider positionSlider;
    juce::Label positionLabel;
    
    // BPM control
    juce::Slider bpmSlider;
    juce::Label bpmLabel;
    
    // Test tone (for audio verification)
    juce::TextButton testToneButton{ "Test Tone" };
    
    // Save As & Open project/MIDI buttons
    juce::TextButton saveButton{ "Save As" };
    juce::TextButton loadMidiButton{ "Open" };
    
    // Tools dropdown (replaces bottom tabs)
    juce::TextButton toolsButton{ "Tools" };
    
    // Time display
    juce::Label timeDisplay;
    juce::Label barBeatDisplay;  // Bar:Beat display (e.g., "3:2")
    juce::Label durationDisplay;
    
    // Audio settings button
    juce::TextButton audioSettingsButton{ "Audio" };
    
    // Status
    juce::Label statusLabel;
    juce::Label capabilityLabel;
    juce::Label connectionIndicator;
    
    // State
    bool isPlaying = false;
    bool isScrubbingSlider = false;
    double currentPosition = 0.0;
    double totalDuration = 0.0;
    bool lastHasAudioState = false;
    bool lastMidiRecArmedState = false;
    bool lastUnsavedChangesState = false;
    bool lastHasProjectFileState = false;
    bool bpmDivergedWarning = false;
    int lastReferenceBpmShown = 0;
    int lastCurrentBpmShown = 0;
    double lastNativeBpmShown = 0.0;
    bool wasCountingIn = false;
    std::function<bool(int)> toolActiveProvider;
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TransportComponent)
};
