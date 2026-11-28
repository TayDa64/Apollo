/*
  ==============================================================================

    AudioSettingsDialog.cpp

    Implementation of Apollo's Audio I/O settings dialog with Independent
    Cross-Device / Cross-Sample-Rate Windows WASAPI input selection, live
    30 Hz input peak/RMS metering, and hardware/driver diagnostic hints.

  ==============================================================================
*/

#include "AudioSettingsDialog.h"
#include "Theme/ColourScheme.h"
#include "WindowUtils.h"

#include <cmath>

namespace
{
constexpr int kSameAsOutputComboId = 1;
constexpr int kCaptureDeviceBaseId = 100;

juce::String formatSampleRateKHz(double sr)
{
    if (sr <= 0.0)
        return "? kHz";
    const double khz = sr / 1000.0;
    if (std::abs(khz - std::round(khz)) < 0.05)
        return juce::String(static_cast<int>(std::round(khz))) + " kHz";
    return juce::String(khz, 1) + " kHz";
}

float linearToMeterNorm(float linear)
{
    if (linear <= 1e-5f)
        return 0.0f;
    const float db = juce::Decibels::gainToDecibels(linear, -60.0f);
    return juce::jlimit(0.0f, 1.0f, (db + 60.0f) / 60.0f);
}
} // namespace

//==============================================================================
AudioSettingsDialog::AudioSettingsDialog(mmg::AudioEngine& engine)
    : audioEngine(engine)
{
    // Title
    titleLabel.setText("Audio I/O Settings", juce::dontSendNotification);
    titleLabel.setFont(juce::Font(18.0f, juce::Font::bold));
    titleLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
    addAndMakeVisible(titleLabel);

    // Setup JUCE output/driver/SR/buffer/MIDI selector
    setupDeviceSelector();

    // Independent Input Capture section
    inputSectionLabel.setText("Independent Input Capture (WASAPI + ASIO Cross-Device / Cross-Sample-Rate)",
                              juce::dontSendNotification);
    inputSectionLabel.setFont(juce::Font(12.5f, juce::Font::bold));
    inputSectionLabel.setColour(juce::Label::textColourId, AppColours::mpcAccent);
    addAndMakeVisible(inputSectionLabel);

    inputDeviceLabel.setText("Input Device:", juce::dontSendNotification);
    inputDeviceLabel.setFont(juce::Font(12.5f));
    inputDeviceLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
    inputDeviceLabel.setJustificationType(juce::Justification::centredLeft);
    addAndMakeVisible(inputDeviceLabel);

    inputDeviceCombo.setColour(juce::ComboBox::backgroundColourId, AppColours::mpcControlBg);
    inputDeviceCombo.setColour(juce::ComboBox::textColourId, AppColours::textPrimary);
    inputDeviceCombo.setColour(juce::ComboBox::outlineColourId, AppColours::border);
    inputDeviceCombo.setTooltip("Choose Same as Output for lowest latency, or any Windows WASAPI / ASIO input device (e.g. Tascam Portacapture X8 via USB-C) at its own native sample rate while keeping headphones on your main output interface.");
    inputDeviceCombo.onChange = [this]() { onIndependentInputComboChanged(); };
    addAndMakeVisible(inputDeviceCombo);

    refreshDevicesButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    refreshDevicesButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    refreshDevicesButton.setTooltip("Rescan active Windows audio capture endpoints");
    refreshDevicesButton.onClick = [this]() {
        refreshIndependentInputList();
        updateInfoLabel();
    };
    addAndMakeVisible(refreshDevicesButton);

    inputMeterLabel.setText("Input Level:", juce::dontSendNotification);
    inputMeterLabel.setFont(juce::Font(12.5f));
    inputMeterLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
    inputMeterLabel.setJustificationType(juce::Justification::centredLeft);
    addAndMakeVisible(inputMeterLabel);

    inputLevelDbLabel.setText("No signal", juce::dontSendNotification);
    inputLevelDbLabel.setFont(juce::Font(11.5f, juce::Font::bold));
    inputLevelDbLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    inputLevelDbLabel.setJustificationType(juce::Justification::centredRight);
    addAndMakeVisible(inputLevelDbLabel);

    retryInputButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    retryInputButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    retryInputButton.setTooltip("Open or retry audio input capture immediately to test microphone signal");
    retryInputButton.onClick = [this]() {
        audioEngine.clearFailedAudioInputProbeCache();
        if (inputDeviceCombo.getSelectedId() == kSameAsOutputComboId)
            audioEngine.setIndependentInputDevice({});
        audioEngine.ensureAudioInputOpen(2, true);
        refreshIndependentInputList();
        updateInfoLabel();
    };
    addAndMakeVisible(retryInputButton);

    // Diagnostics & Latency info labels
    infoLabel.setFont(juce::Font(12.0f));
    infoLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
    infoLabel.setJustificationType(juce::Justification::topLeft);
    addAndMakeVisible(infoLabel);

    hintLabel.setFont(juce::Font(11.5f));
    hintLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    hintLabel.setJustificationType(juce::Justification::topLeft);
    addAndMakeVisible(hintLabel);

    // Close button
    closeButton.setColour(juce::TextButton::buttonColourId, AppColours::primary);
    closeButton.setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    closeButton.onClick = [this]() {
        if (auto* parent = findParentComponentOfClass<juce::DialogWindow>())
            parent->closeButtonPressed();
        else if (auto* window = findParentComponentOfClass<AudioSettingsWindow>())
            window->closeButtonPressed();
    };
    addAndMakeVisible(closeButton);

    // Listen for device changes from both AudioDeviceManager and AudioEngine
    audioEngine.getDeviceManager().addChangeListener(this);
    audioEngine.addListener(this);

    refreshIndependentInputList();
    updateInfoLabel();
    startTimerHz(30);

    setSize(640, 720);
}

AudioSettingsDialog::~AudioSettingsDialog()
{
    stopTimer();
    audioEngine.removeListener(this);
    audioEngine.getDeviceManager().removeChangeListener(this);
    deviceSelector = nullptr;
}

void AudioSettingsDialog::changeListenerCallback(juce::ChangeBroadcaster* source)
{
    if (source == &audioEngine.getDeviceManager())
    {
        audioEngine.clearFailedAudioInputProbeCache();
        refreshIndependentInputList();
        updateInfoLabel();
    }
}

void AudioSettingsDialog::audioDeviceChanged()
{
    refreshIndependentInputList();
    updateInfoLabel();
}

void AudioSettingsDialog::timerCallback()
{
    const float rawPeak = audioEngine.getLiveInputPeakLevel();
    const float rawRms = audioEngine.getLiveInputRmsLevel();
    const int peakCh = audioEngine.getLiveInputPeakChannel();
    const bool inputActive = (audioEngine.getActiveInputChannelCount() > 0);

    const float rmsNorm = linearToMeterNorm(rawRms);
    const float peakNorm = linearToMeterNorm(rawPeak);

    meterSmoothedRms = (rmsNorm > meterSmoothedRms) ? rmsNorm : (meterSmoothedRms * 0.84f);
    if (meterSmoothedRms < 0.004f)
        meterSmoothedRms = 0.0f;

    meterPeakHold = (peakNorm > meterPeakHold) ? peakNorm : (meterPeakHold * 0.94f);
    if (meterPeakHold < 0.004f)
        meterPeakHold = 0.0f;

    const juce::String chSuffix = (peakCh >= 0) ? (" Ch" + juce::String(peakCh + 1)) : juce::String();

    if (!inputActive)
    {
        inputLevelDbLabel.setText("Input off", juce::dontSendNotification);
        inputLevelDbLabel.setColour(juce::Label::textColourId, AppColours::textDisabled);
    }
    else if (rawPeak > 0.98f)
    {
        inputLevelDbLabel.setText("CLIP!" + chSuffix, juce::dontSendNotification);
        inputLevelDbLabel.setColour(juce::Label::textColourId, AppColours::error);
    }
    else if (rawPeak > 1e-4f)
    {
        const float db = juce::Decibels::gainToDecibels(rawPeak, -60.0f);
        inputLevelDbLabel.setText(juce::String(db, 1) + " dB" + chSuffix, juce::dontSendNotification);
        inputLevelDbLabel.setColour(juce::Label::textColourId,
                                    (db > -6.0f) ? AppColours::warning : AppColours::mpcAccent);
    }
    else
    {
        inputLevelDbLabel.setText("No signal", juce::dontSendNotification);
        inputLevelDbLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    }

    const juce::String curErr = audioEngine.getLastAudioInputError();
    if (inputActive != lastActiveInputState || curErr != lastDisplayedInputError)
    {
        lastActiveInputState = inputActive;
        lastDisplayedInputError = curErr;
        refreshIndependentInputList();
        updateInfoLabel();
    }

    if (!inputMeterBounds.isEmpty())
        repaint(inputMeterBounds.expanded(2));
}

//==============================================================================
void AudioSettingsDialog::setupDeviceSelector()
{
    deviceSelector = std::make_unique<juce::AudioDeviceSelectorComponent>(
        audioEngine.getDeviceManager(),
        0, 16,    // 0-16 input channels (for same-device full-duplex)
        1, 2,     // 1-2 output channels (mono/stereo)
        true,     // Show MIDI input options (hardware pad controllers / keyboards)
        false,    // No MIDI output
        false,    // Individual channels so mono mic inputs are selectable
        false     // Show sample rate & buffer size options
    );

    addAndMakeVisible(*deviceSelector);
}

void AudioSettingsDialog::refreshIndependentInputList()
{
    syncingInputCombo = true;

    cachedCaptureDevices = audioEngine.getAvailableIndependentInputDevices();
    inputDeviceCombo.clear(juce::dontSendNotification);
    inputDeviceCombo.addItem("Same as Output (Low-Latency Duplex)", kSameAsOutputComboId);

    const juce::String selectedId = audioEngine.getSelectedIndependentInputId();
    const juce::String activeIndepId = audioEngine.isUsingIndependentInput()
        ? audioEngine.getIndependentAudioInput().getActiveDeviceId()
        : juce::String();
    const juce::String activeIndepName = audioEngine.isUsingIndependentInput()
        ? audioEngine.getIndependentAudioInput().getActiveDeviceName()
        : juce::String();

    int matchedComboId = kSameAsOutputComboId;
    for (size_t i = 0; i < cachedCaptureDevices.size(); ++i)
    {
        const auto& dev = cachedCaptureDevices[i];
        const int itemId = kCaptureDeviceBaseId + static_cast<int>(i);

        juce::String label = dev.name;
        if (dev.isAsio && dev.numChannels <= 0)
        {
            label += " [ASIO]";
        }
        else
        {
            label += " [" + (dev.isAsio ? juce::String("ASIO, ") : juce::String("WASAPI, "))
                   + formatSampleRateKHz(dev.nativeSampleRate)
                   + ", " + juce::String(dev.numChannels) + " ch]";
        }
        if (dev.isDefault)
            label += " (Default)";
        if (dev.isBluetoothHint)
            label += " [BT]";

        inputDeviceCombo.addItem(label, itemId);

        const bool matchesSelected = selectedId.isNotEmpty()
            && (dev.id == selectedId || dev.name.equalsIgnoreCase(selectedId));
        const bool matchesActive = audioEngine.isUsingIndependentInput()
            && ((activeIndepId.isNotEmpty() && dev.id == activeIndepId)
                || (activeIndepName.isNotEmpty() && dev.name.equalsIgnoreCase(activeIndepName)));

        if (matchesSelected || matchesActive)
            matchedComboId = itemId;
    }

    inputDeviceCombo.setSelectedId(matchedComboId, juce::dontSendNotification);
    syncingInputCombo = false;
}

void AudioSettingsDialog::onIndependentInputComboChanged()
{
    if (syncingInputCombo)
        return;

    const int selId = inputDeviceCombo.getSelectedId();
    if (selId <= 0)
        return;

    if (selId == kSameAsOutputComboId)
    {
        audioEngine.setIndependentInputDevice({});
        if (audioEngine.getActiveInputChannelCount() == 0)
            audioEngine.ensureAudioInputOpen(2, false);
        refreshIndependentInputList();
        updateInfoLabel();
        return;
    }

    const int idx = selId - kCaptureDeviceBaseId;
    if (idx >= 0 && idx < static_cast<int>(cachedCaptureDevices.size()))
    {
        const auto& dev = cachedCaptureDevices[static_cast<size_t>(idx)];
        audioEngine.clearFailedAudioInputProbeCache();
        audioEngine.setIndependentInputDevice(dev.id.isNotEmpty() ? dev.id : dev.name);
        updateInfoLabel();
    }
}

void AudioSettingsDialog::updateInfoLabel()
{
    juce::String info;
    juce::String hint;
    juce::Colour hintColour = AppColours::textSecondary;

    auto* device = audioEngine.getDeviceManager().getCurrentAudioDevice();
    const bool usingIndep = audioEngine.isUsingIndependentInput();
    const juce::String activeInName = audioEngine.getActiveInputDeviceName();
    const double activeInSr = audioEngine.getActiveInputSampleRate();
    const int activeInCh = audioEngine.getActiveInputChannelCount();
    const juce::String lastInErr = audioEngine.getLastAudioInputError();

    if (device != nullptr)
    {
        const double outSr = device->getCurrentSampleRate();
        const int bufSize = device->getCurrentBufferSizeSamples();
        const int activeOut = device->getActiveOutputChannels().countNumberOfSetBits();
        const int inLatSamples = audioEngine.getInputLatencySamples();
        const int outLatSamples = audioEngine.getOutputLatencySamples();
        const double inLatMs = (outSr > 0.0) ? (static_cast<double>(inLatSamples) / outSr) * 1000.0 : 0.0;
        const double outLatMs = (outSr > 0.0) ? (static_cast<double>(outLatSamples) / outSr) * 1000.0 : 0.0;
        const double roundTripMs = audioEngine.getRoundTripLatencyMs();

        const auto setup = audioEngine.getDeviceManager().getAudioDeviceSetup();
        const juce::String outName = setup.outputDeviceName.isNotEmpty() ? setup.outputDeviceName : device->getName();

        info += "Output: " + outName + " (" + device->getTypeName() + ")  |  "
              + juce::String(outSr, 0) + " Hz  |  " + juce::String(bufSize) + " smp  |  "
              + juce::String(activeOut) + " ch\n";

        if (usingIndep && activeInCh > 0)
        {
            const juce::String backendTag = audioEngine.isUsingAsioIndependentInput()
                ? "Independent ASIO"
                : "Independent WASAPI";
            info += "Input: " + activeInName + " (" + backendTag + ")  |  "
                  + juce::String(activeInSr, 0) + " Hz";
            if (std::abs(activeInSr - outSr) > 1.0)
                info += " -> " + juce::String(outSr, 0) + " Hz SRC";
            info += "  |  " + juce::String(activeInCh) + " ch\n";
        }
        else if (activeInCh > 0)
        {
            info += "Input: " + activeInName + " (Same-Device Duplex)  |  "
                  + juce::String(activeInSr, 0) + " Hz  |  " + juce::String(activeInCh) + " ch\n";
        }
        else
        {
            info += "Input: Off (safe stereo output) - pick an Input Device above or arm an Audio Track [R]\n";
        }

        info += "Latency: In " + juce::String(inLatMs, 1) + " ms (" + juce::String(inLatSamples) + " smp)"
              + "  |  Out " + juce::String(outLatMs, 1) + " ms (" + juce::String(outLatSamples) + " smp)"
              + "  |  Round-Trip " + juce::String(roundTripMs, 1) + " ms";

        // Contextual hardware / driver diagnostics
        const bool isBtOutput = mmg::AudioEngine::isLikelyBluetoothDeviceName(outName);
        const bool isPortacapture = activeInName.toLowerCase().contains("portacapture")
                                 || activeInName.toLowerCase().contains("tascam")
                                 || lastInErr.toLowerCase().contains("portacapture")
                                 || lastInErr.toLowerCase().contains("tascam");

        if (lastInErr.isNotEmpty())
        {
            hint = "Input error: " + lastInErr;
            if (isPortacapture || lastInErr.toLowerCase().contains("mismatch")
                || lastInErr.toLowerCase().contains("sample rate"))
            {
                hint += " Tip: On Portacapture X8, set USB Fs to 48 or 96 kHz (192 kHz is SD-only) to match Windows Sound settings.";
            }
            hintColour = AppColours::error;
        }
        else if (isBtOutput)
        {
            hint = "Bluetooth A2DP output detected (~150-250 ms latency). Keep track Monitor [I] = Off while recording; Independent Input keeps Bluetooth out of 16 kHz HFP mode.";
            hintColour = AppColours::warning;
        }
        else if (usingIndep && std::abs(activeInSr - outSr) > 1.0)
        {
            hint = "Cross-sample-rate lock-free resampling active ("
                 + formatSampleRateKHz(activeInSr) + " -> " + formatSampleRateKHz(outSr)
                 + "). No USB FS mismatch across separate interfaces.";
            hintColour = AppColours::mpcAccent;
        }
        else if (isPortacapture)
        {
            hint = "Tascam Portacapture X8 active at native " + formatSampleRateKHz(activeInSr)
                 + " (USB interface supports 44.1/48/96 kHz; 192 kHz is SD-card only).";
            hintColour = AppColours::mpcAccent;
        }
        else if (activeInCh > 0)
        {
            hint = "Live input active. Speak or play into your mic/interface to verify the Input Level meter above.";
            hintColour = AppColours::textSecondary;
        }
        else
        {
            juce::String detectedAsioName;
            for (const auto& d : cachedCaptureDevices)
            {
                if (d.isAsio)
                {
                    detectedAsioName = d.name;
                    if (d.name.toLowerCase().contains("portacapture") || d.name.toLowerCase().contains("tascam"))
                        break;
                }
            }
            if (detectedAsioName.isNotEmpty())
            {
                hint = "Detected ASIO input: " + detectedAsioName
                     + ". Select it in Input Device above to capture via USB while monitoring through your headphones.";
                hintColour = AppColours::mpcAccent;
            }
            else
            {
                hint = "Tip: Select any USB mic or ASIO/WASAPI interface (e.g. Portacapture X8) in Independent Input above to mix hardware across sample rates.";
                hintColour = AppColours::textSecondary;
            }
        }
    }
    else
    {
        info = "No audio output device selected.\n"
               "Select an audio driver and output device from the list above.";
        hint = "Audio output is currently inactive.";
        hintColour = AppColours::warning;
    }

    infoLabel.setText(info, juce::dontSendNotification);
    hintLabel.setText(hint, juce::dontSendNotification);
    hintLabel.setColour(juce::Label::textColourId, hintColour);
    lastActiveInputState = (activeInCh > 0);
    lastDisplayedInputError = lastInErr;
}

//==============================================================================
void AudioSettingsDialog::drawInputLevelMeter(juce::Graphics& g, juce::Rectangle<int> bounds) const
{
    auto r = bounds.toFloat();
    g.setColour(AppColours::background);
    g.fillRoundedRectangle(r, 4.0f);

    // Subtle scale ticks (-36 dB, -18 dB, -12 dB, -6 dB)
    g.setColour(AppColours::borderSubtle.withAlpha(0.55f));
    for (float dbTick : { -36.0f, -18.0f, -12.0f, -6.0f })
    {
        const float norm = (dbTick + 60.0f) / 60.0f;
        const float x = r.getX() + r.getWidth() * norm;
        g.drawVerticalLine(static_cast<int>(std::round(x)), r.getY() + 2.0f, r.getBottom() - 2.0f);
    }

    auto inner = r.reduced(2.0f);
    if (meterSmoothedRms > 0.002f)
    {
        const float fillW = inner.getWidth() * juce::jlimit(0.0f, 1.0f, meterSmoothedRms);
        juce::ColourGradient grad(AppColours::success, inner.getX(), inner.getY(),
                                  AppColours::error, inner.getRight(), inner.getY(), false);
        grad.addColour(0.75, AppColours::mpcAccent);
        grad.addColour(0.86, AppColours::warning);
        g.setGradientFill(grad);
        g.fillRoundedRectangle(inner.withWidth(fillW), 2.5f);
    }

    if (meterPeakHold > 0.005f)
    {
        const float px = inner.getX() + inner.getWidth() * juce::jlimit(0.0f, 1.0f, meterPeakHold);
        const juce::Colour peakCol = (meterPeakHold > 0.94f)
            ? AppColours::error
            : ((meterPeakHold > 0.80f) ? AppColours::warning : juce::Colours::white);
        g.setColour(peakCol);
        g.fillRect(px - 1.5f, inner.getY(), 3.0f, inner.getHeight());
    }

    g.setColour(AppColours::border);
    g.drawRoundedRectangle(r, 4.0f, 1.0f);
}

//==============================================================================
void AudioSettingsDialog::paint(juce::Graphics& g)
{
    g.fillAll(AppColours::background);

    // Subtle divider under title
    g.setColour(AppColours::borderSubtle);
    g.drawHorizontalLine(50, 16.0f, static_cast<float>(getWidth()) - 16.0f);

    // Recessed card behind Independent Input Capture controls
    if (!inputCardBounds.isEmpty())
    {
        auto card = inputCardBounds.toFloat();
        g.setColour(AppColours::surface);
        g.fillRoundedRectangle(card, 6.0f);
        g.setColour(AppColours::mpcAccent.withAlpha(0.35f));
        g.drawRoundedRectangle(card, 6.0f, 1.0f);
    }

    // Live Input Level meter bar
    if (!inputMeterBounds.isEmpty())
        drawInputLevelMeter(g, inputMeterBounds);

    // Recessed card behind diagnostics & latency readout
    if (!infoCardBounds.isEmpty())
    {
        auto card = infoCardBounds.toFloat();
        g.setColour(AppColours::surface);
        g.fillRoundedRectangle(card, 6.0f);
        g.setColour(AppColours::borderSubtle);
        g.drawRoundedRectangle(card, 6.0f, 1.0f);
    }
}

void AudioSettingsDialog::resized()
{
    auto bounds = getLocalBounds().reduced(16);

    // Title at top
    titleLabel.setBounds(bounds.removeFromTop(28));
    bounds.removeFromTop(14);

    // Bottom close button bar
    auto buttonArea = bounds.removeFromBottom(34);
    closeButton.setBounds(buttonArea.removeFromRight(108).withHeight(32));
    bounds.removeFromBottom(10);

    // Diagnostics & Latency card (bottom)
    infoCardBounds = bounds.removeFromBottom(118);
    {
        auto inner = infoCardBounds.reduced(10, 8);
        infoLabel.setBounds(inner.removeFromTop(62));
        inner.removeFromTop(4);
        hintLabel.setBounds(inner);
    }
    bounds.removeFromBottom(10);

    // Independent Input Capture card (above diagnostics)
    inputCardBounds = bounds.removeFromBottom(104);
    {
        auto inner = inputCardBounds.reduced(10, 8);
        inputSectionLabel.setBounds(inner.removeFromTop(20));
        inner.removeFromTop(6);

        auto row1 = inner.removeFromTop(26);
        inputDeviceLabel.setBounds(row1.removeFromLeft(88));
        row1.removeFromLeft(6);
        refreshDevicesButton.setBounds(row1.removeFromRight(76));
        row1.removeFromRight(6);
        inputDeviceCombo.setBounds(row1);

        inner.removeFromTop(8);
        auto row2 = inner.removeFromTop(26);
        inputMeterLabel.setBounds(row2.removeFromLeft(88));
        row2.removeFromLeft(6);
        retryInputButton.setBounds(row2.removeFromRight(92));
        row2.removeFromRight(8);
        inputLevelDbLabel.setBounds(row2.removeFromRight(104));
        row2.removeFromRight(8);
        inputMeterBounds = row2.reduced(0, 4);
    }
    bounds.removeFromBottom(10);

    // Built-in JUCE AudioDeviceSelectorComponent fills the top space
    if (deviceSelector)
        deviceSelector->setBounds(bounds);
}

//==============================================================================
void AudioSettingsDialog::showDialog(mmg::AudioEngine& engine, juce::Component* parent)
{
    auto* dialog = new AudioSettingsDialog(engine);
    auto* anchor = (parent != nullptr) ? parent->getTopLevelComponent() : nullptr;

    juce::DialogWindow::LaunchOptions options;
    options.dialogTitle = "Audio I/O Settings";
    options.dialogBackgroundColour = AppColours::background;
    options.content.setOwned(dialog);
    options.componentToCentreAround = anchor;
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = true;

    if (auto* dw = options.launchAsync())
    {
        WindowUtils::fitAndCentreWindow(*dw, 640, 720, anchor);
        WindowUtils::applyDarkTitleBar(*dw);
    }
}
