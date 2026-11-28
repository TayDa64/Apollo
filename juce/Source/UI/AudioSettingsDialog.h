/*
  ==============================================================================

    AudioSettingsDialog.h

    Audio I/O settings dialog for output device selection, sample rate,
    buffer size, independent cross-device/cross-sample-rate Windows WASAPI
    input capture, live input level metering, and latency/driver diagnostics.

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_audio_utils/juce_audio_utils.h>
#include "../Audio/AudioEngine.h"

#include <vector>

//==============================================================================
class AudioSettingsDialog : public juce::Component,
                            private juce::ChangeListener,
                            private mmg::AudioEngine::Listener,
                            private juce::Timer
{
public:
    explicit AudioSettingsDialog(mmg::AudioEngine& engine);
    ~AudioSettingsDialog() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

    /** Show the dialog as a non-modal window. */
    static void showDialog(mmg::AudioEngine& engine, juce::Component* parent);

    /** Recommended minimum size for this dialog. */
    static juce::Rectangle<int> getRecommendedSize() { return { 0, 0, 640, 720 }; }

private:
    void changeListenerCallback(juce::ChangeBroadcaster* source) override;
    void audioDeviceChanged() override;
    void timerCallback() override;

    void setupDeviceSelector();
    void refreshIndependentInputList();
    void onIndependentInputComboChanged();
    void updateInfoLabel();
    void drawInputLevelMeter(juce::Graphics& g, juce::Rectangle<int> bounds) const;

    mmg::AudioEngine& audioEngine;

    // JUCE's built-in audio device selector (Output, Driver, Sample Rate, Buffer Size, MIDI)
    std::unique_ptr<juce::AudioDeviceSelectorComponent> deviceSelector;

    // Header
    juce::Label titleLabel;

    // Independent Cross-Device / Cross-Sample-Rate Input Capture strip
    juce::Label inputSectionLabel;
    juce::Label inputDeviceLabel;
    juce::ComboBox inputDeviceCombo;
    juce::TextButton refreshDevicesButton { "Refresh" };
    juce::Label inputMeterLabel;
    juce::Label inputLevelDbLabel;
    juce::TextButton retryInputButton { "Test / Retry" };

    std::vector<mmg::CaptureDeviceInfo> cachedCaptureDevices;
    bool syncingInputCombo = false;

    // Live 30 Hz input level meter state
    juce::Rectangle<int> inputCardBounds;
    juce::Rectangle<int> inputMeterBounds;
    juce::Rectangle<int> infoCardBounds;
    float meterSmoothedRms = 0.0f;
    float meterPeakHold = 0.0f;
    bool lastActiveInputState = false;
    juce::String lastDisplayedInputError;

    // Status & smart diagnostic hints
    juce::Label infoLabel;
    juce::Label hintLabel;

    // Bottom close button
    juce::TextButton closeButton { "Close" };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AudioSettingsDialog)
};

//==============================================================================
class AudioSettingsWindow : public juce::DocumentWindow
{
public:
    explicit AudioSettingsWindow(mmg::AudioEngine& engine)
        : juce::DocumentWindow("Audio Settings",
                               juce::Desktop::getInstance().getDefaultLookAndFeel()
                                   .findColour(juce::ResizableWindow::backgroundColourId),
                               juce::DocumentWindow::closeButton)
    {
        setUsingNativeTitleBar(true);
        setContentOwned(new AudioSettingsDialog(engine), true);
        setResizable(true, true);
        centreWithSize(getWidth(), getHeight());
        setVisible(true);
    }

    void closeButtonPressed() override
    {
        delete this;
    }

private:
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AudioSettingsWindow)
};
