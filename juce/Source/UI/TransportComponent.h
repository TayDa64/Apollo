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
        virtual void transportPositionChanged(double newPosition) = 0;
        virtual void transportBPMChanged(int newBPM) = 0;
        virtual void toolsMenuItemSelected(int itemId) {}  // 1=Instruments, 2=FX, 3=Expansions, 4=Mixer, 5=Takes, 6=Controls
        virtual void transportSaveRequested(bool forceSaveAs, bool exportMidiOnly) { juce::ignoreUnused(forceSaveAs, exportMidiOnly); }
        virtual void transportOpenFileRequested(const juce::File& file) { juce::ignoreUnused(file); }
    };
    
    void addListener(Listener* listener);
    void removeListener(Listener* listener);

    /** Sync the displayed BPM slider to a loaded or generated song's BPM. */
    void setBPM(int bpm, bool sendNotification = false);

    /** Optional provider used by the Tools menu to display checkmarks for open tools. */
    void setToolActiveProvider(std::function<bool(int)> provider) { toolActiveProvider = std::move(provider); }

private:
    //==============================================================================
    void setupButtons();
    void setupSliders();
    void setupLabels();
    void setStatusText(const juce::String& text, juce::Colour colour);
    juce::String getCapabilityHelperText() const;
    juce::String buildStatusTooltip(const juce::String& status) const;
    void updateButtonStates();
    void updateSaveButtonState(bool force = false);
    void showSaveOptionsMenu();
    void updateTimeDisplay();
    
    // Button callbacks
    void playClicked();
    void pauseClicked();
    void stopClicked();
    
    // AppState::Listener
    void onGenerationStarted() override;
    void onGenerationProgress(const GenerationProgress& progress) override;
    void onGenerationCompleted(const juce::File& outputFile) override;
    void onGenerationError(const juce::String& error) override;
    void onConnectionStatusChanged(bool connected) override;
    
    // AudioEngine::Listener
    void transportStateChanged(mmg::AudioEngine::TransportState newState) override;
    void audioDeviceChanged() override;
    void playbackPositionChanged(double positionSeconds) override;
    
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
    juce::ToggleButton loopButton{ "Loop" };
    
    // Position slider
    juce::Slider positionSlider;
    juce::Label positionLabel;
    
    // BPM control
    juce::Slider bpmSlider;
    juce::Label bpmLabel;
    
    // Test tone (for audio verification)
    juce::ToggleButton testToneButton{ "Test Tone" };
    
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
    bool lastUnsavedChangesState = false;
    bool lastHasProjectFileState = false;
    std::function<bool(int)> toolActiveProvider;
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TransportComponent)
};
