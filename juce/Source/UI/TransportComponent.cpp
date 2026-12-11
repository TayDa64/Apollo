/*
  ==============================================================================

    TransportComponent.cpp
    
    Implementation of transport controls.

  ==============================================================================
*/

#include "TransportComponent.h"
#include "Theme/ColourScheme.h"
#include "Theme/LayoutConstants.h"
#include "AudioSettingsDialog.h"
#include <cmath>

//==============================================================================
// Custom Vector Metronome Pendulum Button
//==============================================================================
TransportComponent::MetronomeButton::MetronomeButton()
    : juce::Button("Metronome")
{
    setClickingTogglesState(true);
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
}

void TransportComponent::MetronomeButton::mouseDown(const juce::MouseEvent& event)
{
    if (event.mods.isPopupMenu())
    {
        if (onRightClick)
            onRightClick();
        return;
    }
    juce::Button::mouseDown(event);
}

void TransportComponent::MetronomeButton::setAnimationState(float pendulumAngleRadians,
                                                            float beatPulse,
                                                            bool countingIn)
{
    const float clampedPulse = juce::jlimit(0.0f, 1.0f, beatPulse);
    const bool changed = (std::abs(pendulumAngle - pendulumAngleRadians) > 0.01f)
                         || (std::abs(pulseAmount - clampedPulse) > 0.02f)
                         || (isCountingIn != countingIn);
    if (!changed)
        return;

    pendulumAngle = pendulumAngleRadians;
    pulseAmount = clampedPulse;
    isCountingIn = countingIn;
    repaint();
}

void TransportComponent::MetronomeButton::paintButton(juce::Graphics& g,
                                                      bool isMouseOver,
                                                      bool isButtonDown)
{
    const auto bounds = getLocalBounds().toFloat().reduced(0.5f);
    const float corner = 4.0f;
    const bool isOn = getToggleState();

    // Background & border colours clearly distinguish OFF (muted grey) vs ON (cyan) vs Count-In (amber)
    juce::Colour bgColour = AppColours::surfaceAlt;
    juce::Colour borderColour = AppColours::border;
    juce::Colour bodyColour = AppColours::textSecondary;
    juce::Colour armColour = AppColours::textSecondary.brighter(0.15f);

    if (isCountingIn)
    {
        bgColour = AppColours::warning.withAlpha(0.24f + 0.22f * pulseAmount);
        borderColour = AppColours::warning;
        bodyColour = AppColours::mpcAmber;
        armColour = AppColours::warning.brighter(0.25f);
    }
    else if (isOn)
    {
        bgColour = AppColours::mpcAccent.withAlpha(0.18f + 0.16f * pulseAmount);
        borderColour = AppColours::mpcAccent.interpolatedWith(AppColours::mpcAccentStrong, pulseAmount);
        bodyColour = AppColours::mpcAccent;
        armColour = AppColours::mpcAccentStrong;
    }

    if (isButtonDown)
        bgColour = isOn || isCountingIn ? bgColour.darker(0.25f) : AppColours::buttonPressed;
    else if (isMouseOver)
        bgColour = isOn || isCountingIn ? bgColour.brighter(0.14f) : AppColours::buttonHover;

    if (!isEnabled())
    {
        bgColour = bgColour.withMultipliedAlpha(0.35f);
        bodyColour = AppColours::textDisabled;
        armColour = AppColours::textDisabled;
    }

    g.setColour(bgColour);
    g.fillRoundedRectangle(bounds, corner);

    g.setColour(borderColour);
    g.drawRoundedRectangle(bounds, corner, (isOn || isCountingIn) ? 1.25f : 1.0f);

    // Classic metronome pyramid/trapezoid body + base line + angled pendulum arm & sliding weight
    const float iconH = juce::jmax(12.0f, bounds.getHeight() - 9.0f);
    const float iconW = juce::jmin(bounds.getWidth() - 8.0f, iconH * 0.92f);
    const float cx = bounds.getCentreX();
    const float topY = bounds.getCentreY() - iconH * 0.5f + 0.5f;
    const float botY = bounds.getCentreY() + iconH * 0.5f + 0.5f;
    const float topHalfW = iconW * 0.22f;
    const float botHalfW = iconW * 0.48f;

    juce::Path body;
    body.startNewSubPath(cx - topHalfW, topY);
    body.lineTo(cx + topHalfW, topY);
    body.lineTo(cx + botHalfW, botY);
    body.lineTo(cx - botHalfW, botY);
    body.closeSubPath();
    auto roundedBody = body.createPathWithRoundedCorners(1.4f);

    g.setColour(bodyColour.withAlpha((isOn || isCountingIn) ? 0.22f : 0.12f));
    g.fillPath(roundedBody);

    g.setColour(bodyColour);
    g.strokePath(roundedBody, juce::PathStrokeType(1.4f, juce::PathStrokeType::mitered, juce::PathStrokeType::rounded));

    // Inner lower faceplate bar
    const float baseLineY = botY - iconH * 0.25f;
    const float tBase = (baseLineY - topY) / juce::jmax(1.0f, iconH);
    const float baseHalfW = topHalfW + (botHalfW - topHalfW) * tBase - 0.8f;
    g.setColour(bodyColour.withAlpha(0.75f));
    g.drawLine(cx - baseHalfW, baseLineY, cx + baseHalfW, baseLineY, 1.1f);

    // Pendulum arm pivoting from lower center
    const float pivotX = cx;
    const float pivotY = baseLineY;
    const float armLen = iconH * 0.78f;
    const float sinA = std::sin(pendulumAngle);
    const float cosA = std::cos(pendulumAngle);
    const float tipX = pivotX + sinA * armLen;
    const float tipY = pivotY - cosA * armLen;

    // Subtle beat pulse glow behind the pendulum weight when ON / counting in
    if ((isOn || isCountingIn) && pulseAmount > 0.05f)
    {
        const float wx = pivotX + sinA * (armLen * 0.62f);
        const float wy = pivotY - cosA * (armLen * 0.62f);
        const float glowR = 4.5f + 2.5f * pulseAmount;
        g.setColour(armColour.withAlpha(0.32f * pulseAmount));
        g.fillEllipse(wx - glowR, wy - glowR, glowR * 2.0f, glowR * 2.0f);
    }

    g.setColour(armColour);
    g.drawLine(pivotX, pivotY, tipX, tipY, 1.6f);

    // Sliding trapezoidal weight along the pendulum arm
    const float weightDist = armLen * 0.62f;
    const float wx = pivotX + sinA * weightDist;
    const float wy = pivotY - cosA * weightDist;
    juce::Path weight;
    weight.addRoundedRectangle(-2.6f, -1.7f, 5.2f, 3.4f, 0.9f);
    weight.applyTransform(juce::AffineTransform::rotation(pendulumAngle).translated(wx, wy));
    g.setColour(armColour);
    g.fillPath(weight);

    // Small pivot dot
    g.fillEllipse(pivotX - 1.3f, pivotY - 1.3f, 2.6f, 2.6f);
}

//==============================================================================
// Ultra-Compact Count-In Badge Pill ("CI" / "1B" / "2B")
//==============================================================================
TransportComponent::CountInPillButton::CountInPillButton()
    : juce::Button("CountIn")
{
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
}

void TransportComponent::CountInPillButton::mouseDown(const juce::MouseEvent& event)
{
    if (event.mods.isPopupMenu())
    {
        if (onRightClick)
            onRightClick();
        return;
    }
    juce::Button::mouseDown(event);
}

void TransportComponent::CountInPillButton::setCountInBars(int bars)
{
    const int clamped = juce::jlimit(0, 4, bars);
    if (countInBars != clamped)
    {
        countInBars = clamped;
        repaint();
    }
}

void TransportComponent::CountInPillButton::setCountdownState(bool countingIn,
                                                              int remainingBeats,
                                                              float beatPulse)
{
    const float clampedPulse = juce::jlimit(0.0f, 1.0f, beatPulse);
    const bool changed = (isCountingIn != countingIn)
                         || (countdownBeats != remainingBeats)
                         || (std::abs(pulseAmount - clampedPulse) > 0.03f);
    if (!changed)
        return;

    isCountingIn = countingIn;
    countdownBeats = remainingBeats;
    pulseAmount = clampedPulse;
    repaint();
}

void TransportComponent::CountInPillButton::paintButton(juce::Graphics& g,
                                                        bool isMouseOver,
                                                        bool isButtonDown)
{
    const auto bounds = getLocalBounds().toFloat().reduced(0.5f);
    const float corner = 4.0f;
    const bool active = (countInBars > 0);

    juce::Colour bgColour = AppColours::surfaceAlt;
    juce::Colour borderColour = AppColours::border;
    juce::Colour textColour = AppColours::textSecondary;
    juce::String labelText = "CI";

    if (isCountingIn)
    {
        bgColour = AppColours::warning.withAlpha(0.82f + 0.18f * pulseAmount);
        borderColour = AppColours::warning.brighter(0.25f);
        textColour = juce::Colours::black;
        labelText = "-" + juce::String(juce::jmax(1, countdownBeats));
    }
    else if (active)
    {
        bgColour = AppColours::mpcAmber.withAlpha(countInBars >= 2 ? 0.28f : 0.20f);
        borderColour = AppColours::mpcAmber.withAlpha(0.9f);
        textColour = AppColours::mpcAmber.brighter(0.25f);
        labelText = juce::String(countInBars) + "B";
    }

    if (isButtonDown)
        bgColour = (active || isCountingIn) ? bgColour.darker(0.25f) : AppColours::buttonPressed;
    else if (isMouseOver)
        bgColour = (active || isCountingIn) ? bgColour.brighter(0.14f) : AppColours::buttonHover;

    if (!isEnabled())
    {
        bgColour = bgColour.withMultipliedAlpha(0.35f);
        textColour = AppColours::textDisabled;
    }

    g.setColour(bgColour);
    g.fillRoundedRectangle(bounds, corner);

    g.setColour(borderColour);
    g.drawRoundedRectangle(bounds, corner, (active || isCountingIn) ? 1.2f : 1.0f);

    g.setColour(textColour);
    g.setFont(juce::Font((active || isCountingIn) ? 11.5f : 10.5f, juce::Font::bold));
    g.drawText(labelText, getLocalBounds(), juce::Justification::centred, false);
}

//==============================================================================
TransportComponent::TransportComponent(AppState& state, mmg::AudioEngine& engine)
    : appState(state),
      audioEngine(engine)
{
    setupButtons();
    setupSliders();
    setupLabels();
    currentPosition = audioEngine.getPlaybackPosition();
    totalDuration = audioEngine.getTotalDuration();
    updateTimeDisplay();
    updateSaveButtonState(true);
    updateBpmSafeguardHighlight();
    
    appState.addListener(this);
    audioEngine.addListener(this);
    startTimerHz(30); // Update display at 30fps
}

TransportComponent::~TransportComponent()
{
    saveButton.removeMouseListener(this);
    appState.removeListener(this);
    audioEngine.removeListener(this);
    stopTimer();
}

//==============================================================================
void TransportComponent::setupButtons()
{
    // Play button
    playButton.setColour(juce::TextButton::buttonColourId, AppColours::success);
    playButton.getProperties().set("fontSize", 12.5f);
    playButton.setTooltip("Play the loaded audio file/reference or dry MIDI preview.");
    playButton.onClick = [this] { playClicked(); };
    addAndMakeVisible(playButton);
    
    // Pause button
    pauseButton.setColour(juce::TextButton::buttonColourId, AppColours::warning);
    pauseButton.getProperties().set("fontSize", 12.5f);
    pauseButton.setTooltip("Pause the current audio file/reference or dry MIDI preview.");
    pauseButton.onClick = [this] { pauseClicked(); };
    pauseButton.setEnabled(false);
    addAndMakeVisible(pauseButton);
    
    // Stop button
    stopButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    stopButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    stopButton.getProperties().set("fontSize", 12.5f);
    stopButton.setTooltip("Stop playback / recording and return to start.");
    stopButton.onClick = [this] { stopClicked(); };
    stopButton.setEnabled(false);
    addAndMakeVisible(stopButton);

    // Global Record button (Audio Track + MIDI / Sample Pad recording)
    recButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF6E2228));
    recButton.setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    recButton.getProperties().set("fontSize", 12.5f);
    recButton.setTooltip("Record armed Audio or MIDI / Sample Pad Tracks [R].");
    recButton.onClick = [this] {
        listeners.call(&Listener::transportRecordRequested);
    };
    addAndMakeVisible(recButton);

    // Loop toggle button (sleek DAW pill button so "Loop" never truncates)
    loopButton.setClickingTogglesState(true);
    loopButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    loopButton.setColour(juce::TextButton::buttonOnColourId, AppColours::primary);
    loopButton.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
    loopButton.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
    loopButton.getProperties().set("fontSize", 12.5f);
    loopButton.setTooltip("Loop the currently loaded preview/reference [L].");
    loopButton.onClick = [this] {
        audioEngine.setLooping(loopButton.getToggleState());
    };
    addAndMakeVisible(loopButton);

    // Custom vector Metronome Pendulum icon button (left-click toggles click, right-click opens Count-In menu)
    metronomeButton.onClick = [this] {
        setClickEnabled(metronomeButton.getToggleState(), true);
    };
    metronomeButton.onRightClick = [this] {
        showCountInMenu(&metronomeButton);
    };
    addAndMakeVisible(metronomeButton);

    // Ultra-compact Count-In badge pill (left-click cycles Off -> 1B -> 2B -> Off, right-click opens menu)
    countInButton.onClick = [this] {
        const int cur = getCountInBars();
        const int next = (cur == 0) ? 1 : ((cur == 1) ? 2 : 0);
        setCountInBars(next, true);
    };
    countInButton.onRightClick = [this] {
        showCountInMenu(&countInButton);
    };
    addAndMakeVisible(countInButton);
    syncClickAndCountInFromEngine();
    updateMetronomeAndCountInTooltips();
    
    // Tools dropdown button (MPC-style - replaces bottom tabs)
    toolsButton.setColour(juce::TextButton::buttonColourId, AppColours::surface.brighter(0.1f));
    toolsButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    toolsButton.getProperties().set("fontSize", 12.5f);
    toolsButton.onClick = [this] {
        auto isTicked = [this](int toolId) -> bool {
            return toolActiveProvider ? toolActiveProvider(toolId) : false;
        };

        juce::PopupMenu menu;
        menu.addItem(1, "Instruments", true, isTicked(1));
        menu.addItem(2, "FX Chain", true, isTicked(2));
        menu.addItem(3, "Expansions", true, isTicked(3));
        menu.addItem(4, "Mixer", true, isTicked(4));
        menu.addItem(5, "Takes", true, isTicked(5));
        menu.addItem(6, "Controls", true, isTicked(6));
        menu.addSeparator();
        menu.addItem(7, "Mastering Suite", true, isTicked(7));  // New 8-feature mastering suite
        menu.addItem(8, "Spectrum / Tonal Balance", true, isTicked(8));
        menu.addSeparator();
        menu.addItem(9, "Scan VST3 Plugins...", !audioEngine.getPluginHostManager().isScanning(), false);
        
        juce::Component::SafePointer<TransportComponent> safeThis(this);
        menu.showMenuAsync(juce::PopupMenu::Options()
            .withTargetComponent(&toolsButton)
            .withMinimumWidth(160),
            [safeThis](int result) {
                if (safeThis != nullptr && result > 0)
                    safeThis->listeners.call(&Listener::toolsMenuItemSelected, result);
            });
    };
    addAndMakeVisible(toolsButton);
}

void TransportComponent::setupSliders()
{
    // Position slider - allow click-to-jump and drag scrubbing while playing, paused, or stopped
    positionSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    positionSlider.setTextBoxStyle(juce::Slider::NoTextBox, true, 0, 0);
    positionSlider.setRange(0.0, 1.0, 0.0005);
    positionSlider.setValue(0.0, juce::dontSendNotification);
    positionSlider.setSliderSnapsToMousePosition(true);
    positionSlider.setTooltip("Click or drag to scrub playback position");
    positionSlider.onDragStart = [this] {
        isScrubbingSlider = true;
    };
    positionSlider.onDragEnd = [this] {
        isScrubbingSlider = false;
        if (totalDuration > 0.0)
        {
            currentPosition = positionSlider.getValue() * totalDuration;
            audioEngine.setPlaybackPosition(currentPosition);
            updateTimeDisplay();
            updateButtonStates();
            listeners.call(&TransportComponent::Listener::transportPositionChanged, currentPosition);
        }
    };
    positionSlider.onValueChange = [this] {
        const double dur = audioEngine.getTotalDuration();
        if (dur > 0.0)
            totalDuration = dur;

        if (totalDuration > 0.0)
        {
            currentPosition = positionSlider.getValue() * totalDuration;
            audioEngine.setPlaybackPosition(currentPosition);
            updateTimeDisplay();
            updateButtonStates();
            listeners.call(&TransportComponent::Listener::transportPositionChanged, currentPosition);
        }
    };
    addAndMakeVisible(positionSlider);
    
    // BPM slider
    bpmSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    bpmSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 45, 20);
    bpmSlider.setRange(40, 240, 1);
    bpmSlider.setValue(appState.getBPM(), juce::dontSendNotification);
    bpmSlider.setTooltip("Adjust live playback tempo (BPM) and grid speed");
    bpmSlider.onValueChange = [this] {
        int newBPM = (int)bpmSlider.getValue();
        appState.setBPM(newBPM);
        listeners.call(&TransportComponent::Listener::transportBPMChanged, newBPM);
    };
    addAndMakeVisible(bpmSlider);
    
    // Test tone toggle (for verifying audio output works)
    testToneButton.setClickingTogglesState(true);
    testToneButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    testToneButton.setColour(juce::TextButton::buttonOnColourId, AppColours::primary);
    testToneButton.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
    testToneButton.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
    testToneButton.getProperties().set("fontSize", 11.5f);
    testToneButton.setTooltip("Play a dry test tone through the audio device. This does not use live FX or mastering.");
    testToneButton.onClick = [this] {
        bool enabled = testToneButton.getToggleState();
        audioEngine.setTestToneEnabled(enabled);
        if (enabled && !audioEngine.isPlaying())
        {
            audioEngine.play(); // Start playback to hear the test tone
        }
        else if (!enabled && audioEngine.isPlaying())
        {
            audioEngine.stop();
        }
    };
    addAndMakeVisible(testToneButton);
    
    // Save As / Export menu button:
    // Left-click (and right-click) ALWAYS opens the Save / Export menu with:
    // Save Project (.mmg)... | Export Master WAV... | Export Live Mix WAV... | Export MIDI (.mid)...
    saveButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    saveButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    saveButton.getProperties().set("fontSize", 12.0f);
    saveButton.onClick = [this] {
        showSaveOptionsMenu();
    };
    saveButton.addMouseListener(this, false);
    addAndMakeVisible(saveButton);

    // Open MIDI / Apollo Project / Stem / Audio button
    loadMidiButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    loadMidiButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    loadMidiButton.getProperties().set("fontSize", 12.5f);
    loadMidiButton.setTooltip("Open an Apollo project (.mmg), MIDI (.mid), or import vocals/stems/audio (.wav/.flac/.mp3/.aiff).");
    loadMidiButton.onClick = [this] {
        auto chooser = std::make_shared<juce::FileChooser>(
            "Open Project, MIDI, Stem, or Audio File...",
            appState.getDefaultSaveDirectory(),
            getOpenFileWildcard()
        );
        
        juce::Component::SafePointer<TransportComponent> safeThis(this);
        chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
            [safeThis, chooser](const juce::FileChooser& fc)
            {
                if (safeThis == nullptr)
                    return;
                auto file = fc.getResult();
                if (file.existsAsFile())
                {
                    safeThis->testToneButton.setToggleState(false, juce::dontSendNotification);
                    safeThis->audioEngine.setTestToneEnabled(false);
                    safeThis->listeners.call(&Listener::transportOpenFileRequested, file);
                }
            });
    };
    addAndMakeVisible(loadMidiButton);
    
    // Audio settings button
    audioSettingsButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    audioSettingsButton.getProperties().set("fontSize", 12.5f);
    audioSettingsButton.setTooltip("Audio Settings");
    audioSettingsButton.onClick = [this] {
        AudioSettingsDialog::showDialog(audioEngine, this);
    };
    addAndMakeVisible(audioSettingsButton);
}

void TransportComponent::setupLabels()
{
    // Position label
    positionLabel.setText("Position", juce::dontSendNotification);
    positionLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    addAndMakeVisible(positionLabel);
    
    // BPM label
    bpmLabel.setText("BPM", juce::dontSendNotification);
    bpmLabel.setFont(juce::Font(12.0f));
    bpmLabel.setBorderSize(juce::BorderSize<int>(0, 2, 0, 2));
    bpmLabel.setJustificationType(juce::Justification::centredRight);
    bpmLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    addAndMakeVisible(bpmLabel);
    
    // Time display
    timeDisplay.setText("0:00", juce::dontSendNotification);
    timeDisplay.setFont(juce::Font(14.5f, juce::Font::bold));
    timeDisplay.setBorderSize(juce::BorderSize<int>(0, 2, 0, 2));
    timeDisplay.setJustificationType(juce::Justification::centredRight);
    addAndMakeVisible(timeDisplay);
    
    // Bar:Beat display
    barBeatDisplay.setText("1:1", juce::dontSendNotification);
    barBeatDisplay.setFont(juce::Font(12.0f, juce::Font::bold));
    barBeatDisplay.setBorderSize(juce::BorderSize<int>(0, 2, 0, 2));
    barBeatDisplay.setColour(juce::Label::textColourId, AppColours::primary);
    barBeatDisplay.setJustificationType(juce::Justification::centred);
    barBeatDisplay.setTooltip("Bar : Beat");
    addAndMakeVisible(barBeatDisplay);
    
    // Duration display
    durationDisplay.setText("/ 0:00", juce::dontSendNotification);
    durationDisplay.setFont(juce::Font(12.5f));
    durationDisplay.setBorderSize(juce::BorderSize<int>(0, 1, 0, 2));
    durationDisplay.setColour(juce::Label::textColourId, AppColours::textSecondary);
    durationDisplay.setJustificationType(juce::Justification::centredLeft);
    addAndMakeVisible(durationDisplay);
    
    // Status label (shows playback status like "Ready", "Playing", "Loaded: file.mid")
    statusLabel.setFont(juce::Font(11.5f));
    statusLabel.setMinimumHorizontalScale(1.0f);
    statusLabel.setJustificationType(juce::Justification::centredLeft);
    setStatusText("Ready", AppColours::textSecondary);
    addAndMakeVisible(statusLabel);

    capabilityLabel.setFont(juce::Font(11.0f));
    capabilityLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    capabilityLabel.setJustificationType(juce::Justification::centredLeft);
    capabilityLabel.setText(getCapabilityHelperText(), juce::dontSendNotification);
    capabilityLabel.setTooltip(buildStatusTooltip("Playback scope reference"));
    addAndMakeVisible(capabilityLabel);
    
    // Connection indicator - REMOVED (now shown only in main status bar)
    // This avoids duplicate status indicators which confuse users
    connectionIndicator.setVisible(false);
}

juce::String TransportComponent::getOpenFileWildcard()
{
    return "*.mmg;*.mid;*.midi;*.wav;*.wave;*.flac;*.mp3;*.aiff;*.aif;*.ogg";
}

juce::String TransportComponent::sanitizeStatusLine(const juce::String& raw, int maxChars)
{
    juce::String cleaned = raw.replaceCharacters("\r\n\t", "   ");
    juce::String collapsed;
    bool prevSpace = false;
    for (int i = 0; i < cleaned.length(); ++i)
    {
        const auto ch = cleaned[i];
        if (ch == ' ')
        {
            if (!prevSpace && collapsed.isNotEmpty())
                collapsed << ' ';
            prevSpace = true;
        }
        else
        {
            collapsed << ch;
            prevSpace = false;
        }
    }
    collapsed = collapsed.trim();
    const int limit = juce::jmax(8, maxChars);
    if (collapsed.length() > limit)
        collapsed = collapsed.substring(0, limit - 3).trimEnd() + "...";
    return collapsed;
}

void TransportComponent::setStatusText(const juce::String& text, juce::Colour colour)
{
    const juce::String summary = sanitizeStatusLine(text, 48);
    statusLabel.setText(summary, juce::dontSendNotification);
    statusLabel.setColour(juce::Label::textColourId, colour);
    statusLabel.setTooltip(buildStatusTooltip(text));
}

void TransportComponent::syncRecordingStatusBanner(bool isAudioRec, bool isMidiRecArmed, bool isEnginePlaying)
{
    if (isAudioRec)
    {
        setStatusText("Recording Audio Track(s)... press Stop or Rec to finish", AppColours::error);
    }
    else if (isMidiRecArmed && isEnginePlaying)
    {
        setStatusText("REC MIDI / Pads - live take active (press Stop or Rec to finish)", AppColours::mpcAmber);
    }
    else if (isMidiRecArmed && !isEnginePlaying)
    {
        setStatusText("ARMED (MIDI / Pads) - press Play or Rec, or play keys/pads", AppColours::mpcAmber);
    }
    else if (!isEnginePlaying)
    {
        const juce::String currentStatus = statusLabel.getText();
        if (currentStatus.startsWith("REC MIDI")
            || currentStatus.startsWith("ARMED (MIDI")
            || currentStatus.startsWith("Recording MIDI"))
        {
            setStatusText("Ready", AppColours::textSecondary);
        }
    }
}

juce::String TransportComponent::getCapabilityHelperText() const
{
    return "Scope: backend WAV/reference = mastered offline | live MIDI = dry/no live FX/mastering | external audio = generic reference";
}

juce::String TransportComponent::buildStatusTooltip(const juce::String& status) const
{
    return status
        + "\n\nPlayback scope:\n"
        + "- Backend-generated WAV/reference = mastered offline path\n"
        + "- Live MIDI preview = dry/unmastered with no live FX/mastering\n"
        + "- External loaded audio = generic audio file/reference unless provenance is known";
}

//==============================================================================
void TransportComponent::paint(juce::Graphics& g)
{
    // Background
    g.setColour(AppColours::surface);
    g.fillRect(getLocalBounds());

    // BPM Change Safeguard Highlight ring when user diverges from generated/loaded tempo
    if (bpmDivergedWarning)
    {
        auto bpmBounds = bpmLabel.getBounds().getUnion(bpmSlider.getBounds()).toFloat().expanded(2.0f, 1.5f);
        if (!bpmBounds.isEmpty())
        {
            g.setColour(AppColours::warning.withAlpha(0.16f));
            g.fillRoundedRectangle(bpmBounds, 5.0f);
            g.setColour(AppColours::warning.interpolatedWith(AppColours::error, 0.35f));
            g.drawRoundedRectangle(bpmBounds, 5.0f, 1.8f);
        }
    }
    
    // Bottom border
    g.setColour(AppColours::border);
    g.drawLine(0.0f, (float)getHeight() - 0.5f, (float)getWidth(), (float)getHeight() - 0.5f, 1.0f);
}

void TransportComponent::resized()
{
    const int totalW = getWidth();
    const int horizPad = (totalW < 950) ? Layout::paddingSM : Layout::paddingMD;
    auto bounds = getLocalBounds().reduced(horizPad, 2);
    auto helperArea = bounds.removeFromBottom(14);
    capabilityLabel.setBounds(helperArea);

    const int buttonHeight = juce::jmin(Layout::buttonHeightMD, juce::jmax(22, bounds.getHeight()));
    const int centerY = bounds.getCentreY() - buttonHeight / 2;
    const int compactRowHeight = juce::jmin(22, buttonHeight);
    const int compactY = bounds.getCentreY() - compactRowHeight / 2;

    // Left section - transport buttons (Play/Pause/Stop/Rec/Loop + Metronome/Count-In + Save/Open/Audio/Tools)
    // Fixed non-truncating widths summing to exactly 524px so "Loop" (50px), "Save As*" (60px), etc. NEVER truncate.
    // Width math: 44+3 + 48+3 + 44+3 + 44+4 + 50+4 + 30+2 + 28+6 + 60+3 + 46+3 + 48+3 + 48 = 524px.
    constexpr int kLeftSectionWidth = 524;
    juce::FlexBox leftFlex = Layout::createRowFlex();
    leftFlex.items.add(juce::FlexItem(playButton).withWidth(44.0f).withHeight((float)buttonHeight));
    leftFlex.items.add(juce::FlexItem().withWidth(3.0f));
    leftFlex.items.add(juce::FlexItem(pauseButton).withWidth(48.0f).withHeight((float)buttonHeight));
    leftFlex.items.add(juce::FlexItem().withWidth(3.0f));
    leftFlex.items.add(juce::FlexItem(stopButton).withWidth(44.0f).withHeight((float)buttonHeight));
    leftFlex.items.add(juce::FlexItem().withWidth(3.0f));
    leftFlex.items.add(juce::FlexItem(recButton).withWidth(44.0f).withHeight((float)buttonHeight));
    leftFlex.items.add(juce::FlexItem().withWidth(4.0f));
    leftFlex.items.add(juce::FlexItem(loopButton).withWidth(50.0f).withHeight((float)buttonHeight));
    leftFlex.items.add(juce::FlexItem().withWidth(4.0f));
    leftFlex.items.add(juce::FlexItem(metronomeButton).withWidth(30.0f).withHeight((float)buttonHeight));
    leftFlex.items.add(juce::FlexItem().withWidth(2.0f));
    leftFlex.items.add(juce::FlexItem(countInButton).withWidth(28.0f).withHeight((float)buttonHeight));
    leftFlex.items.add(juce::FlexItem().withWidth(6.0f));
    leftFlex.items.add(juce::FlexItem(saveButton).withWidth(60.0f).withHeight((float)buttonHeight));
    leftFlex.items.add(juce::FlexItem().withWidth(3.0f));
    leftFlex.items.add(juce::FlexItem(loadMidiButton).withWidth(46.0f).withHeight((float)buttonHeight));
    leftFlex.items.add(juce::FlexItem().withWidth(3.0f));
    leftFlex.items.add(juce::FlexItem(audioSettingsButton).withWidth(48.0f).withHeight((float)buttonHeight));
    leftFlex.items.add(juce::FlexItem().withWidth(3.0f));
    leftFlex.items.add(juce::FlexItem(toolsButton).withWidth(48.0f).withHeight((float)buttonHeight));

    const int actualLeftWidth = juce::jmin(kLeftSectionWidth, bounds.getWidth());
    auto leftSection = bounds.removeFromLeft(actualLeftWidth);
    leftFlex.performLayout(leftSection.withY(centerY).withHeight(buttonHeight));

    // Right section - BPM, Test Tone, and adaptive Status label.
    // Keep BPM + Test Tone always readable without truncation (40px accommodates bold "BPM!" safeguard badge)
    // and protect generous space for the center scrubber.
    const int bpmLabelW = 40;
    const int bpmSliderW = (totalW < 950) ? 78 : 88;
    const int testToneW = 68;
    const int fixedRightControlsWidth = bpmLabelW + bpmSliderW + 4 + testToneW; // 190px (<950) or 200px (>=950)
    constexpr int statusGap = 6;
    constexpr int minVisibleStatusWidth = 60;
    constexpr int maxStatusLabelWidth = 210;
    constexpr int timeSectionWidth = 122;
    constexpr int centerPaddingTotal = Layout::paddingSM * 3; // 12px
    constexpr int minScrubberWidth = 116;
    constexpr int minCenterSectionWidth = timeSectionWidth + centerPaddingTotal + minScrubberWidth; // 250px

    const int remainingForCenterAndRight = bounds.getWidth();
    const int rawStatusSpace = remainingForCenterAndRight - minCenterSectionWidth - fixedRightControlsWidth - statusGap;
    const bool showStatus = (rawStatusSpace >= minVisibleStatusWidth);
    const int statusLabelWidth = showStatus ? juce::jlimit(minVisibleStatusWidth, maxStatusLabelWidth, rawStatusSpace) : 0;
    const int rightSectionWidth = juce::jmin(
        remainingForCenterAndRight,
        fixedRightControlsWidth + (showStatus ? (statusGap + statusLabelWidth) : 0));

    auto rightSection = bounds.removeFromRight(rightSectionWidth);
    statusLabel.setVisible(showStatus);

    juce::FlexBox rightFlex = Layout::createRowFlex(juce::FlexBox::JustifyContent::flexEnd);
    rightFlex.items.add(juce::FlexItem(bpmLabel).withWidth((float)bpmLabelW).withHeight((float)compactRowHeight));
    rightFlex.items.add(juce::FlexItem(bpmSlider).withWidth((float)bpmSliderW).withHeight((float)compactRowHeight));
    rightFlex.items.add(juce::FlexItem().withWidth(4.0f));
    rightFlex.items.add(juce::FlexItem(testToneButton).withWidth((float)testToneW).withHeight((float)compactRowHeight));
    if (showStatus)
    {
        rightFlex.items.add(juce::FlexItem().withWidth((float)statusGap));
        rightFlex.items.add(juce::FlexItem(statusLabel).withWidth((float)statusLabelWidth).withHeight((float)compactRowHeight));
    }
    rightFlex.performLayout(rightSection.withY(compactY).withHeight(compactRowHeight));

    // Center section - time display, bar:beat, and flexing position scrubber
    bounds.removeFromLeft(Layout::paddingSM);
    bounds.removeFromRight(Layout::paddingSM);

    auto timeSection = bounds.removeFromLeft(juce::jmin(timeSectionWidth, bounds.getWidth()));
    juce::FlexBox timeFlex = Layout::createRowFlex();
    timeFlex.items.add(juce::FlexItem(timeDisplay).withWidth(40.0f).withHeight((float)compactRowHeight));
    timeFlex.items.add(juce::FlexItem(durationDisplay).withWidth(42.0f).withHeight((float)compactRowHeight));
    timeFlex.items.add(juce::FlexItem(barBeatDisplay).withFlex(1.0f).withHeight((float)compactRowHeight));
    timeFlex.performLayout(timeSection.withY(compactY).withHeight(compactRowHeight));

    bounds.removeFromLeft(Layout::paddingSM);

    // Position slider fills all remaining center width
    positionSlider.setBounds(bounds.withY(compactY).withHeight(compactRowHeight));
}

//==============================================================================
void TransportComponent::updateButtonStates()
{
    // Enable play if the engine has Master WAV, MIDI, Audio Clips, armed/active recording, or Metronome Click.
    // ALWAYS keep Stop & Pause enabled whenever transport is playing/paused/counting-in/recording/test-tone
    // (even on a blank project with free-running transport!).
    const bool hasAudio = audioEngine.hasPlayableContent();
    const bool isCountingIn = audioEngine.getAudioTrackEngine().isCountingIn();
    const bool isAudioRec = audioEngine.isAudioRecording();
    const bool isMidiRecArmed = audioEngine.isRecordingArmed();
    const bool isPaused = (audioEngine.getTransportState() == mmg::AudioEngine::TransportState::Paused);
    const bool isTestTone = audioEngine.isTestToneEnabled();
    const bool isClickOn = audioEngine.getAudioTrackEngine().isClickEnabled();
    isPlaying = audioEngine.isPlaying();
    const bool isAnyRecActive = isAudioRec || (isMidiRecArmed && isPlaying);
    lastMidiRecArmedState = isMidiRecArmed;
    
    playButton.setEnabled((hasAudio || isClickOn || isMidiRecArmed) && !isPlaying && !isCountingIn);
    pauseButton.setEnabled(isPlaying);
    stopButton.setEnabled(isCountingIn || isAnyRecActive || isPlaying || isPaused || isTestTone || currentPosition > 0.001);
    positionSlider.setEnabled((hasAudio || isPlaying || currentPosition > 0.001) && !isCountingIn);

    if (isCountingIn)
    {
        recButton.setButtonText("CI..");
        recButton.setColour(juce::TextButton::buttonColourId, AppColours::warning);
        recButton.setColour(juce::TextButton::textColourOffId, juce::Colours::black);
    }
    else if (isAnyRecActive)
    {
        recButton.setButtonText("REC");
        recButton.setColour(juce::TextButton::buttonColourId, AppColours::error);
        recButton.setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    }
    else if (isMidiRecArmed && !isPlaying && !isAudioRec)
    {
        recButton.setButtonText("ARM");
        recButton.setColour(juce::TextButton::buttonColourId, AppColours::error.withAlpha(0.55f));
        recButton.setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    }
    else
    {
        recButton.setButtonText("Rec");
        recButton.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF6E2228));
        recButton.setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    }

    if (!isCountingIn)
        syncRecordingStatusBanner(isAudioRec, isMidiRecArmed, isPlaying);
}

void TransportComponent::showTransientStatus(const juce::String& text, juce::Colour colour)
{
    setStatusText(text, colour);
}

void TransportComponent::syncClickAndCountInFromEngine()
{
    auto& ate = audioEngine.getAudioTrackEngine();
    const bool clickOn = ate.isClickEnabled();
    const int ciBars = ate.getCountInBars();
    bool changed = false;

    if (metronomeButton.getToggleState() != clickOn)
    {
        metronomeButton.setToggleState(clickOn, juce::dontSendNotification);
        metronomeButton.repaint();
        changed = true;
    }

    if (countInButton.getCountInBars() != ciBars)
    {
        countInButton.setCountInBars(ciBars);
        changed = true;
    }

    if (changed)
        updateMetronomeAndCountInTooltips();
}

void TransportComponent::setClickEnabled(bool enabled, bool notifyListeners)
{
    audioEngine.getAudioTrackEngine().setClickEnabled(enabled);
    metronomeButton.setToggleState(enabled, juce::dontSendNotification);
    metronomeButton.repaint();
    updateMetronomeAndCountInTooltips();

    if (notifyListeners)
    {
        setStatusText(enabled ? "Metronome Click ON" : "Metronome Click OFF",
                      enabled ? AppColours::mpcAccent : AppColours::textSecondary);
        listeners.call(&TransportComponent::Listener::transportClickToggled, enabled);
    }
}

bool TransportComponent::isClickEnabled() const
{
    return audioEngine.getAudioTrackEngine().isClickEnabled();
}

void TransportComponent::setCountInBars(int bars, bool notifyListeners)
{
    const int clamped = juce::jlimit(0, 4, bars);
    audioEngine.getAudioTrackEngine().setCountInBars(clamped);
    countInButton.setCountInBars(clamped);
    updateMetronomeAndCountInTooltips();

    if (notifyListeners)
    {
        const juce::String msg = (clamped > 0)
            ? ("Count-In: " + juce::String(clamped) + " Bar" + (clamped > 1 ? "s" : ""))
            : "Count-In: Off";
        setStatusText(msg, clamped > 0 ? AppColours::mpcAmber : AppColours::textSecondary);
        listeners.call(&TransportComponent::Listener::transportCountInChanged, clamped);
    }
}

int TransportComponent::getCountInBars() const
{
    return audioEngine.getAudioTrackEngine().getCountInBars();
}

void TransportComponent::setAudioRecordingActive(bool isRecording)
{
    juce::ignoreUnused(isRecording);
    updateButtonStates();
}

void TransportComponent::setCountInStatus(bool isCountingIn, int remainingBeats)
{
    countInButton.setCountdownState(isCountingIn, remainingBeats, isCountingIn ? 0.6f : 0.0f);
    if (!isCountingIn)
        metronomeButton.setAnimationState(0.38f, 0.0f, false);
    updateButtonStates();
}

void TransportComponent::showCountInMenu(juce::Component* target)
{
    auto& ate = audioEngine.getAudioTrackEngine();
    const int currentBars = ate.getCountInBars();
    const bool clickOn = ate.isClickEnabled();

    juce::PopupMenu menu;
    menu.addSectionHeader("Recording Count-In");
    menu.addItem(1, "Count-In: Off", true, currentBars == 0);
    menu.addItem(2, "Count-In: 1 Bar", true, currentBars == 1);
    menu.addItem(3, "Count-In: 2 Bars", true, currentBars >= 2);
    menu.addSeparator();
    menu.addItem(10, "Metronome Click (C)", true, clickOn);

    juce::Component::SafePointer<TransportComponent> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options()
        .withTargetComponent(target != nullptr ? target : static_cast<juce::Component*>(&countInButton))
        .withMinimumWidth(170),
        [safeThis](int result)
        {
            if (safeThis == nullptr || result <= 0)
                return;

            if (result == 1)
                safeThis->setCountInBars(0, true);
            else if (result == 2)
                safeThis->setCountInBars(1, true);
            else if (result == 3)
                safeThis->setCountInBars(2, true);
            else if (result == 10)
                safeThis->setClickEnabled(!safeThis->isClickEnabled(), true);
        });
}

void TransportComponent::updateMetronomeAndCountInTooltips()
{
    const bool clickOn = isClickEnabled();
    const int bars = getCountInBars();

    metronomeButton.setTooltip(
        juce::String("Metronome Click (C): ") + (clickOn ? "ON" : "OFF")
        + " - Right-click for Count-In");

    if (bars <= 0)
    {
        countInButton.setTooltip(
            "Count-In: Off - Click to cycle (Off / 1 Bar / 2 Bars) or right-click to choose. "
            "Plays click bars before audio recording begins.");
    }
    else
    {
        const juce::String barLabel = juce::String(bars) + (bars == 1 ? " Bar" : " Bars");
        countInButton.setTooltip(
            "Count-In: " + barLabel
            + " - Click to cycle (Off / 1 Bar / 2 Bars) or right-click to choose. "
            "Plays " + barLabel + " of click before audio recording begins.");
    }
}

void TransportComponent::mouseDown(const juce::MouseEvent& event)
{
    if (event.eventComponent == &saveButton && event.mods.isPopupMenu())
    {
        showSaveOptionsMenu();
        return;
    }
    juce::Component::mouseDown(event);
}

void TransportComponent::updateSaveButtonState(bool force)
{
    const bool dirty = appState.hasUnsavedChanges();
    const bool hasProjectFile = appState.getCurrentProjectFile().existsAsFile();

    if (!force && dirty == lastUnsavedChangesState && hasProjectFile == lastHasProjectFileState)
        return;

    lastUnsavedChangesState = dirty;
    lastHasProjectFileState = hasProjectFile;

    if (hasProjectFile)
    {
        saveButton.setButtonText(dirty ? "Save *" : "Save");
        saveButton.setTooltip("Open Save / Export menu for " + appState.getCurrentProjectFile().getFileName()
                              + " (Save Project (.mmg), Export Master WAV, Export Live Mix WAV, Export MIDI).");
    }
    else
    {
        saveButton.setButtonText(dirty ? "Save As*" : "Save As");
        saveButton.setTooltip("Open Save / Export menu (Save Project (.mmg), Export Master WAV, Export Live Mix WAV, Export MIDI).");
    }

    saveButton.setColour(juce::TextButton::buttonColourId,
                         dirty ? AppColours::primary : AppColours::surfaceAlt);
    saveButton.setColour(juce::TextButton::textColourOffId,
                         dirty ? juce::Colours::white : AppColours::textPrimary);
    saveButton.repaint();
}

juce::PopupMenu TransportComponent::buildSaveOptionsMenu() const
{
    const bool hasProjectFile = appState.getCurrentProjectFile().existsAsFile();
    const bool canExportMaster = audioEngine.hasAudioFileLoaded()
                                 || audioEngine.hasMidiLoaded()
                                 || audioEngine.getAudioTrackEngine().hasAnyClips();
    const bool canExportLiveMix = audioEngine.hasPlayableContent();

    juce::PopupMenu menu;
    if (hasProjectFile)
    {
        menu.addItem(1, "Save Project (.mmg)", true);
        menu.addItem(2, "Save Project As (.mmg)...");
    }
    else
    {
        menu.addItem(2, "Save Project (.mmg)...");
    }
    menu.addSeparator();
    menu.addItem(4, "Export Master WAV...", canExportMaster);
    menu.addItem(5, "Export Live Mix WAV...", canExportLiveMix);
    menu.addSeparator();
    menu.addItem(3, "Export MIDI (.mid)...");
    return menu;
}

juce::StringArray TransportComponent::getSaveMenuLabels() const
{
    juce::StringArray labels;
    const auto menu = buildSaveOptionsMenu();
    juce::PopupMenu::MenuItemIterator it(menu);
    while (it.next())
    {
        const auto& item = it.getItem();
        if (!item.isSeparator && item.text.isNotEmpty())
            labels.add(item.text);
    }
    return labels;
}

void TransportComponent::showSaveOptionsMenu()
{
    juce::PopupMenu menu = buildSaveOptionsMenu();

    juce::Component::SafePointer<TransportComponent> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options()
        .withTargetComponent(&saveButton)
        .withMinimumWidth(210),
        [safeThis](int result)
        {
            if (safeThis == nullptr || result <= 0)
                return;
            if (result == 1)
                safeThis->listeners.call(&Listener::transportSaveRequested, false, false);
            else if (result == 2)
                safeThis->listeners.call(&Listener::transportSaveRequested, true, false);
            else if (result == 3)
                safeThis->listeners.call(&Listener::transportSaveRequested, true, true);
            else if (result == 4)
            {
                if (safeThis->onExportMasterWavRequested)
                    safeThis->onExportMasterWavRequested();
                else
                    safeThis->listeners.call(&Listener::transportExportMixWavRequested);
            }
            else if (result == 5)
            {
                if (safeThis->onExportLiveMixWavRequested)
                    safeThis->onExportLiveMixWavRequested();
                else
                    safeThis->listeners.call(&Listener::transportExportMixWavRequested);
            }
        });
}

void TransportComponent::updateTimeDisplay()
{
    // Format time as M:SS
    int currentSecs = juce::jmax(0, (int)currentPosition);
    int totalSecs = juce::jmax(0, (int)totalDuration);
    
    juce::String currentStr = juce::String(currentSecs / 60) + ":" + 
                              juce::String(currentSecs % 60).paddedLeft('0', 2);
    juce::String totalStr = juce::String(totalSecs / 60) + ":" + 
                            juce::String(totalSecs % 60).paddedLeft('0', 2);
    
    timeDisplay.setText(currentStr, juce::dontSendNotification);
    durationDisplay.setText("/ " + totalStr, juce::dontSendNotification);
    
    // Calculate bar:beat display from nativeAudioBpm (getPlaybackPosition() is always in native-tempo seconds)
    const double nativeBpm = audioEngine.getNativeBpm();
    lastNativeBpmShown = nativeBpm;
    const double effectiveBpm = (nativeBpm > 0.0) ? nativeBpm : (double)appState.getBPM();
    if (effectiveBpm > 0.0)
    {
        const double totalBeats = juce::jmax(0.0, currentPosition) * (effectiveBpm / 60.0);
        const int totalWholeBeats = (int)std::floor(totalBeats + 1.0e-9);
        const int bar = (totalWholeBeats / 4) + 1;   // 4 beats per bar, 1-based
        const int beat = (totalWholeBeats % 4) + 1;  // 1..4

        barBeatDisplay.setText(juce::String(bar) + ":" + juce::String(beat),
                               juce::dontSendNotification);
    }
    
    if (totalDuration > 0.0 && !isScrubbingSlider && !positionSlider.isMouseButtonDown())
    {
        const double normalized = juce::jlimit(0.0, 1.0, currentPosition / totalDuration);
        positionSlider.setValue(normalized, juce::dontSendNotification);
    }
}

//==============================================================================
void TransportComponent::playClicked()
{
    // Debug: Show state before playing
    bool hasLoadedAudio = audioEngine.hasAudioFileLoaded();
    bool hasMidi = audioEngine.hasMidiLoaded();
    bool hasPlayable = audioEngine.hasPlayableContent();
    double duration = audioEngine.getTotalDuration();
    
    if (!hasPlayable && !audioEngine.isRecordingArmed() && !audioEngine.getAudioTrackEngine().isClickEnabled())
    {
        setStatusText("No audio or MIDI loaded - generate or load a file first", AppColours::error);
        return;
    }
    
    audioEngine.play();
    isPlaying = true;
    updateButtonStates();
    
    if (!audioEngine.isRecordingArmed() && !audioEngine.isAudioRecording())
    {
        setStatusText(juce::String(hasLoadedAudio
                                       ? "Playing loaded audio file/reference... (dur: "
                                       : (hasMidi ? "Playing dry/unmastered MIDI preview... (dur: "
                                                  : "Playing Audio Tracks... (dur: "))
                          + juce::String(duration, 1)
                          + (hasLoadedAudio || !hasMidi ? "s)" : "s, no live FX/mastering)"),
                      AppColours::success);
    }
    
    listeners.call(&TransportComponent::Listener::transportPlayRequested);
}

void TransportComponent::pauseClicked()
{
    audioEngine.pause();
    isPlaying = false;
    updateButtonStates();
    listeners.call(&TransportComponent::Listener::transportPauseRequested);
}

void TransportComponent::stopClicked()
{
    // Notify listeners first so active audio recording / count-in is cleanly finalized & committed
    listeners.call(&TransportComponent::Listener::transportStopRequested);
    audioEngine.stop();
    isPlaying = false;
    currentPosition = 0.0;
    updateTimeDisplay();
    updateButtonStates();
}

//==============================================================================
void TransportComponent::updateBpmSafeguardHighlight()
{
    const bool diverged = appState.isBpmDivergedFromReference();
    const int curBpm = appState.getBPM();
    const int refBpm = appState.getReferenceBPM();

    bpmDivergedWarning = diverged;
    lastCurrentBpmShown = curBpm;
    lastReferenceBpmShown = refBpm;

    if (diverged)
    {
        const juce::String warnTip =
            "Tempo changed to " + juce::String(curBpm) + " BPM (was " + juce::String(refBpm) + " BPM). "
            "MIDI tracks and metronome adapt live, while rendered audio/sample clips stay at "
            + juce::String(refBpm) + " BPM until regenerated or re-recorded. "
            "Return to " + juce::String(refBpm) + " BPM or generate a new track to clear.";
        bpmLabel.setText("BPM!", juce::dontSendNotification);
        bpmLabel.setFont(juce::Font(12.0f, juce::Font::bold));
        bpmLabel.setColour(juce::Label::textColourId, AppColours::warning);
        bpmLabel.setTooltip(warnTip);
        bpmSlider.setColour(juce::Slider::textBoxOutlineColourId, AppColours::warning);
        bpmSlider.setColour(juce::Slider::textBoxTextColourId, AppColours::warning.brighter(0.2f));
        bpmSlider.setTooltip(warnTip);
    }
    else
    {
        const juce::String normalTip = "Adjust live playback tempo (BPM) and grid speed";
        bpmLabel.setText("BPM", juce::dontSendNotification);
        bpmLabel.setFont(juce::Font(12.0f));
        bpmLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
        bpmLabel.setTooltip(normalTip);
        bpmSlider.removeColour(juce::Slider::textBoxOutlineColourId);
        bpmSlider.removeColour(juce::Slider::textBoxTextColourId);
        bpmSlider.setTooltip(normalTip);
    }

    repaint();
}

void TransportComponent::onNewProjectCreated()
{
    if (juce::MessageManager::existsAndIsCurrentThread())
    {
        updateBpmSafeguardHighlight();
        updateTimeDisplay();
        return;
    }
    juce::Component::SafePointer<TransportComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis] {
        if (safeThis != nullptr)
        {
            safeThis->updateBpmSafeguardHighlight();
            safeThis->updateTimeDisplay();
        }
    });
}

void TransportComponent::onProjectLoaded(const juce::File& /*file*/)
{
    if (juce::MessageManager::existsAndIsCurrentThread())
    {
        updateBpmSafeguardHighlight();
        updateTimeDisplay();
        return;
    }
    juce::Component::SafePointer<TransportComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis] {
        if (safeThis != nullptr)
        {
            safeThis->updateBpmSafeguardHighlight();
            safeThis->updateTimeDisplay();
        }
    });
}

void TransportComponent::onSessionContextChanged()
{
    if (juce::MessageManager::existsAndIsCurrentThread())
    {
        updateBpmSafeguardHighlight();
        updateTimeDisplay();
        return;
    }
    juce::Component::SafePointer<TransportComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis] {
        if (safeThis != nullptr)
        {
            safeThis->updateBpmSafeguardHighlight();
            safeThis->updateTimeDisplay();
        }
    });
}

void TransportComponent::onTransportBpmChanged(int newBpm)
{
    if (juce::MessageManager::existsAndIsCurrentThread())
    {
        if (newBpm >= 40 && newBpm <= 240 && (int)bpmSlider.getValue() != newBpm)
            bpmSlider.setValue((double)newBpm, juce::dontSendNotification);
        updateBpmSafeguardHighlight();
        updateTimeDisplay();
        return;
    }
    juce::Component::SafePointer<TransportComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, newBpm] {
        if (safeThis == nullptr)
            return;
        if (newBpm >= 40 && newBpm <= 240 && (int)safeThis->bpmSlider.getValue() != newBpm)
            safeThis->bpmSlider.setValue((double)newBpm, juce::dontSendNotification);
        safeThis->updateBpmSafeguardHighlight();
        safeThis->updateTimeDisplay();
    });
}

void TransportComponent::onGenerationStarted()
{
    juce::MessageManager::callAsync([this] {
        setStatusText("Generating...", AppColours::primary);
    });
}

void TransportComponent::onGenerationProgress(const GenerationProgress& progress)
{
    juce::MessageManager::callAsync([this, progress] {
        setStatusText(progress.stepName + " (" +
                          juce::String((int)(progress.progress * 100)) + "%)",
                      AppColours::primary);
    });
}

void TransportComponent::onGenerationCompleted(const juce::File& outputFile)
{
    juce::MessageManager::callAsync([this, outputFile] {
        const bool outputIsAudio = outputFile.hasFileExtension(".wav;.wave;.aiff;.aif;.flac;.mp3;.ogg");
        const bool outputIsMidi = outputFile.hasFileExtension(".mid;.midi");
        const juce::String readyStatus = outputIsAudio
            ? "Ready backend mastered reference: " + outputFile.getFileName()
            : (outputIsMidi
                   ? "Ready dry/unmastered MIDI preview/fallback: " + outputFile.getFileName()
                         + " (no live FX/mastering)"
                   : "Ready: " + outputFile.getFileName());
        setStatusText(readyStatus, AppColours::success);
        
        // Get actual duration from AudioEngine if MIDI, WAV, or Audio Clips are loaded
        if (audioEngine.hasPlayableContent())
        {
            totalDuration = audioEngine.getTotalDuration();
        }
        else
        {
            // Fallback to calculated duration from BPM and bars
            totalDuration = (double)appState.getDurationBars() * 60.0 / (double)appState.getBPM() * 4.0;
        }
        
        currentPosition = 0.0;
        updateTimeDisplay();
        updateButtonStates();
        updateBpmSafeguardHighlight();
    });
}

void TransportComponent::onGenerationError(const juce::String& error)
{
    if (juce::MessageManager::existsAndIsCurrentThread())
    {
        setStatusText("Error: " + error, AppColours::error);
        return;
    }
    juce::Component::SafePointer<TransportComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, error] {
        if (safeThis != nullptr)
            safeThis->setStatusText("Error: " + error, AppColours::error);
    });
}

void TransportComponent::onConnectionStatusChanged(bool /*connected*/)
{
    // Connection status now shown in main status bar only
    // This prevents duplicate/confusing status indicators
}

//==============================================================================
// AudioEngine::Listener
void TransportComponent::transportStateChanged(mmg::AudioEngine::TransportState newState)
{
    juce::Component::SafePointer<TransportComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, newState] {
        if (safeThis == nullptr)
            return;

        using State = mmg::AudioEngine::TransportState;
        
        switch (newState)
        {
            case State::Playing:
                safeThis->isPlaying = true;
                safeThis->updateButtonStates();
                break;
                
            case State::Paused:
                safeThis->isPlaying = false;
                safeThis->currentPosition = safeThis->audioEngine.getPlaybackPosition();
                safeThis->updateTimeDisplay();
                safeThis->updateButtonStates();
                break;
                
            case State::Stopped:
                safeThis->isPlaying = false;
                safeThis->currentPosition = 0.0;
                safeThis->updateTimeDisplay();
                safeThis->updateButtonStates();
                // Sync test tone button state AND engine state
                safeThis->audioEngine.setTestToneEnabled(false);
                safeThis->testToneButton.setToggleState(false, juce::dontSendNotification);
                break;
                
            default:
                break;
        }
    });
}

void TransportComponent::audioDeviceChanged()
{
    // Could update UI to show current audio device info
    DBG("TransportComponent: Audio device changed");
}

void TransportComponent::playbackPositionChanged(double positionSeconds)
{
    if (juce::MessageManager::existsAndIsCurrentThread())
    {
        const double dur = audioEngine.getTotalDuration();
        if (dur > 0.0)
            totalDuration = dur;

        currentPosition = positionSeconds;
        updateTimeDisplay();
        updateButtonStates();
        return;
    }

    juce::Component::SafePointer<TransportComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis, positionSeconds] {
        if (safeThis == nullptr)
            return;

        const double dur = safeThis->audioEngine.getTotalDuration();
        if (dur > 0.0)
            safeThis->totalDuration = dur;

        safeThis->currentPosition = positionSeconds;
        safeThis->updateTimeDisplay();
        safeThis->updateButtonStates();
    });
}

void TransportComponent::audioRecordingStateChanged(bool /*isRecording*/)
{
    juce::Component::SafePointer<TransportComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis] {
        if (safeThis == nullptr)
            return;
        safeThis->updateButtonStates();
    });
}

//==============================================================================
void TransportComponent::timerCallback()
{
    // Sync contextual Save / Save As button whenever dirty or project-file state changes
    updateSaveButtonState(false);

    // Sync Loop toggle, Metronome Click & Count-In pill if toggled via keyboard shortcut
    if (loopButton.getToggleState() != audioEngine.isLooping())
        loopButton.setToggleState(audioEngine.isLooping(), juce::dontSendNotification);
    syncClickAndCountInFromEngine();

    auto& ate = audioEngine.getAudioTrackEngine();
    const bool isCountingIn = ate.isCountingIn();
    const bool isRec = audioEngine.isAudioRecording();
    const bool isMidiRecArmed = audioEngine.isRecordingArmed();
    const bool isMidiRecActive = isMidiRecArmed && audioEngine.isPlaying();

    if (isCountingIn)
    {
        wasCountingIn = true;
        const double remBeats = ate.getRemainingCountInBeats();
        const int beatCountdown = juce::jmax(1, (int)std::ceil(remBeats));
        const double beatFrac = remBeats - std::floor(remBeats);
        const float pulse = juce::jlimit(0.0f, 1.0f, 1.0f - (float)(1.0 - beatFrac) * 3.2f);
        const float swingPhase = (float)std::fmod(juce::jmax(0.0, remBeats), 2.0);
        const float angle = 0.42f * std::cos(swingPhase * juce::MathConstants<float>::pi);

        metronomeButton.setAnimationState(angle, pulse, true);
        countInButton.setCountdownState(true, beatCountdown, pulse);

        barBeatDisplay.setColour(juce::Label::textColourId, AppColours::warning);
        barBeatDisplay.setText("CI -" + juce::String(beatCountdown), juce::dontSendNotification);
        setStatusText("Count-In: " + juce::String(beatCountdown) + " beat" + (beatCountdown > 1 ? "s" : "") + "...",
                      AppColours::warning);
        updateButtonStates();
        return;
    }
    else
    {
        countInButton.setCountdownState(false, 0, 0.0f);
        barBeatDisplay.setColour(juce::Label::textColourId,
                                 isRec ? AppColours::error
                                       : (isMidiRecActive ? AppColours::mpcAmber : AppColours::primary));
        if (wasCountingIn)
        {
            wasCountingIn = false;
            currentPosition = audioEngine.getPlaybackPosition();
            updateTimeDisplay();
        }

        // Animate metronome pendulum cleanly in sync with nativeAudioBpm when playing with click ON
        if (audioEngine.isPlaying() && ate.isClickEnabled())
        {
            const double nativeBpm = audioEngine.getNativeBpm();
            const double effectiveBpm = (nativeBpm > 0.0) ? nativeBpm : (double)juce::jmax(40, appState.getBPM());
            const double totalBeats = juce::jmax(0.0, audioEngine.getPlaybackPosition()) * (effectiveBpm / 60.0);
            const double beatFrac = totalBeats - std::floor(totalBeats);
            const float pulse = juce::jlimit(0.0f, 1.0f, 1.0f - (float)beatFrac * 3.5f);
            const float swingPhase = (float)std::fmod(totalBeats, 2.0);
            const float angle = -0.42f * std::cos(swingPhase * juce::MathConstants<float>::pi);
            metronomeButton.setAnimationState(angle, pulse, false);
        }
        else
        {
            metronomeButton.setAnimationState(0.38f, 0.0f, false);
        }
    }

    if (isMidiRecArmed != lastMidiRecArmedState)
        updateButtonStates();

    // Update playback position if playing
    const bool hasLoadedAudio = audioEngine.hasAudioFileLoaded();
    const bool hasMidi = audioEngine.hasMidiLoaded();
    const bool hasPlayableMedia = audioEngine.hasPlayableContent();

    if (hasPlayableMedia)
    {
        const double dur = audioEngine.getTotalDuration();
        if (dur > 0.0 && std::abs(dur - totalDuration) > 0.05)
        {
            totalDuration = dur;
            updateTimeDisplay();
        }
    }

    if (audioEngine.isPlaying() && (hasPlayableMedia || isMidiRecArmed))
    {
        if (!isScrubbingSlider && !positionSlider.isMouseButtonDown())
        {
            currentPosition = audioEngine.getPlaybackPosition();
            totalDuration = audioEngine.getTotalDuration();
            updateTimeDisplay();
        }
        
        if (isRec || isMidiRecArmed)
        {
            syncRecordingStatusBanner(isRec, isMidiRecArmed, true);
        }
        else
        {
            // Show detailed playback debug status with honest mastering-path labeling.
            setStatusText(juce::String(hasLoadedAudio
                                           ? "Playing loaded audio file/reference: "
                                           : (hasMidi ? "Playing dry/unmastered MIDI preview (no live FX/mastering): "
                                                      : "Playing Audio Tracks: "))
                              + audioEngine.getPlaybackDebugStatus(),
                          AppColours::success);
        }
        updateButtonStates();
    }
    else
    {
        if (!isScrubbingSlider && !positionSlider.isMouseButtonDown())
        {
            const double enginePos = audioEngine.getPlaybackPosition();
            const double curNativeBpm = audioEngine.getNativeBpm();
            const bool posChanged = std::abs(enginePos - currentPosition) > 1.0e-4;
            const bool nativeBpmChanged = std::abs(curNativeBpm - lastNativeBpmShown) > 1.0e-4;
            if (posChanged || nativeBpmChanged)
            {
                currentPosition = enginePos;
                updateTimeDisplay();
                if (hasPlayableMedia)
                    updateButtonStates();
            }
        }
        syncRecordingStatusBanner(isRec, isMidiRecArmed, false);
    }
    
    // Check if button states need update (e.g. if MIDI/audio was loaded externally)
    if (hasPlayableMedia != lastHasAudioState)
    {
        lastHasAudioState = hasPlayableMedia;
        if (hasPlayableMedia)
        {
            totalDuration = audioEngine.getTotalDuration();
            currentPosition = audioEngine.getPlaybackPosition();
            updateTimeDisplay();
        }
        updateButtonStates();
        
        // Update status when playable media is loaded
        if (hasLoadedAudio)
        {
            setStatusText("Loaded audio file/reference: "
                              + juce::String(audioEngine.getTotalDuration(), 1) + "s",
                          AppColours::success);
        }
        else if (hasMidi)
        {
            setStatusText("Dry/unmastered MIDI preview loaded: "
                              + juce::String(audioEngine.getTotalDuration(), 1)
                              + "s (no live FX/mastering)",
                          AppColours::success);
        }
    }
}

//==============================================================================
void TransportComponent::addListener(Listener* listener)
{
    listeners.add(listener);
}

void TransportComponent::removeListener(Listener* listener)
{
    listeners.remove(listener);
}

void TransportComponent::setBPM(int bpm, bool sendNotification)
{
    const int clamped = juce::jlimit(40, 240, bpm);
    bpmSlider.setValue((double)clamped, sendNotification ? juce::sendNotificationSync : juce::dontSendNotification);
    updateBpmSafeguardHighlight();
    updateTimeDisplay();
}
