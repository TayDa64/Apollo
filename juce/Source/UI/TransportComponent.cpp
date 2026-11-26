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

//==============================================================================
TransportComponent::TransportComponent(AppState& state, mmg::AudioEngine& engine)
    : appState(state),
      audioEngine(engine)
{
    setupButtons();
    setupSliders();
    setupLabels();
    updateSaveButtonState(true);
    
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
    playButton.setTooltip("Play the loaded audio file/reference or dry MIDI preview.");
    playButton.onClick = [this] { playClicked(); };
    addAndMakeVisible(playButton);
    
    // Pause button
    pauseButton.setColour(juce::TextButton::buttonColourId, AppColours::warning);
    pauseButton.setTooltip("Pause the current audio file/reference or dry MIDI preview.");
    pauseButton.onClick = [this] { pauseClicked(); };
    pauseButton.setEnabled(false);
    addAndMakeVisible(pauseButton);
    
    // Stop button
    stopButton.setColour(juce::TextButton::buttonColourId, AppColours::error);
    stopButton.setTooltip("Stop playback and return to the start of the current audio file/reference or dry MIDI preview.");
    stopButton.onClick = [this] { stopClicked(); };
    stopButton.setEnabled(false);
    addAndMakeVisible(stopButton);

    // Loop button
    loopButton.setColour(juce::ToggleButton::textColourId, AppColours::textSecondary);
    loopButton.setColour(juce::ToggleButton::tickColourId, AppColours::primary);
    loopButton.setTooltip("Loop the currently loaded preview/reference.");
    loopButton.onClick = [this] {
        audioEngine.setLooping(loopButton.getToggleState());
    };
    addAndMakeVisible(loopButton);
    
    // Tools dropdown button (MPC-style - replaces bottom tabs)
    toolsButton.setColour(juce::TextButton::buttonColourId, AppColours::surface.brighter(0.1f));
    toolsButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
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
    testToneButton.setColour(juce::ToggleButton::textColourId, AppColours::textSecondary);
    testToneButton.setColour(juce::ToggleButton::tickColourId, AppColours::primary);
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
    
    // Contextual Save / Save As button:
    // - Untitled project: "Save As" / "Save As*" (left-click opens Save As)
    // - Existing .mmg project: "Save" / "Save *" (left-click quick-saves)
    // - Shift+click or right-click opens Save / Save As... / Export MIDI (.mid)... menu
    saveButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    saveButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    saveButton.getProperties().set("fontSize", 12.0f);
    saveButton.onClick = [this] {
        if (juce::ModifierKeys::getCurrentModifiers().isShiftDown())
        {
            showSaveOptionsMenu();
            return;
        }
        const bool hasProjectFile = appState.getCurrentProjectFile().existsAsFile();
        listeners.call(&Listener::transportSaveRequested, !hasProjectFile, false);
    };
    saveButton.addMouseListener(this, false);
    addAndMakeVisible(saveButton);

    // Open MIDI / Apollo Project button
    loadMidiButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    loadMidiButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    loadMidiButton.setTooltip("Open an Apollo project (.mmg) or MIDI file (.mid).");
    loadMidiButton.onClick = [this] {
        auto chooser = std::make_shared<juce::FileChooser>(
            "Open Apollo Project or MIDI File...",
            appState.getDefaultSaveDirectory(),
            "*.mmg;*.mid;*.midi"
        );
        
        chooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
            [this, chooser](const juce::FileChooser& fc)
            {
                auto file = fc.getResult();
                if (file.existsAsFile())
                {
                    testToneButton.setToggleState(false, juce::dontSendNotification);
                    audioEngine.setTestToneEnabled(false);
                    listeners.call(&Listener::transportOpenFileRequested, file);
                }
            });
    };
    addAndMakeVisible(loadMidiButton);
    
    // Audio settings button
    audioSettingsButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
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
    bpmLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    addAndMakeVisible(bpmLabel);
    
    // Time display
    timeDisplay.setText("0:00", juce::dontSendNotification);
    timeDisplay.setFont(juce::Font(16.0f, juce::Font::bold));
    timeDisplay.setJustificationType(juce::Justification::centredRight);
    addAndMakeVisible(timeDisplay);
    
    // Bar:Beat display
    barBeatDisplay.setText("1:1", juce::dontSendNotification);
    barBeatDisplay.setFont(juce::Font(12.0f));
    barBeatDisplay.setColour(juce::Label::textColourId, AppColours::primary);
    barBeatDisplay.setJustificationType(juce::Justification::centred);
    barBeatDisplay.setTooltip("Bar : Beat");
    addAndMakeVisible(barBeatDisplay);
    
    // Duration display
    durationDisplay.setText("/ 0:00", juce::dontSendNotification);
    durationDisplay.setColour(juce::Label::textColourId, AppColours::textSecondary);
    durationDisplay.setJustificationType(juce::Justification::centredLeft);
    addAndMakeVisible(durationDisplay);
    
    // Status label (shows playback status like "Ready", "Playing", "Loaded: file.mid")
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

void TransportComponent::setStatusText(const juce::String& text, juce::Colour colour)
{
    statusLabel.setText(text, juce::dontSendNotification);
    statusLabel.setColour(juce::Label::textColourId, colour);
    statusLabel.setTooltip(buildStatusTooltip(text));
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
    
    // Bottom border
    g.setColour(AppColours::border);
    g.drawLine(0.0f, (float)getHeight() - 0.5f, (float)getWidth(), (float)getHeight() - 0.5f, 1.0f);
}

void TransportComponent::resized()
{
    auto bounds = getLocalBounds().reduced(Layout::paddingMD, 2);
    auto helperArea = bounds.removeFromBottom(14);
    capabilityLabel.setBounds(helperArea);

    const int buttonHeight = Layout::buttonHeightMD;
    const int buttonWidth = 60;
    const int smallButtonWidth = 50;
    const int centerY = bounds.getCentreY() - buttonHeight / 2;
    
    // Use FlexBox for responsive layout
    // Left section - transport buttons + Tools dropdown
    juce::FlexBox leftFlex = Layout::createRowFlex();
    leftFlex.items.add(juce::FlexItem(playButton).withWidth((float)buttonWidth).withHeight((float)buttonHeight));
    leftFlex.items.add(juce::FlexItem().withWidth(4.0f));  // Gap
    leftFlex.items.add(juce::FlexItem(pauseButton).withWidth((float)buttonWidth).withHeight((float)buttonHeight));
    leftFlex.items.add(juce::FlexItem().withWidth(4.0f));
    leftFlex.items.add(juce::FlexItem(stopButton).withWidth((float)buttonWidth).withHeight((float)buttonHeight));
    leftFlex.items.add(juce::FlexItem().withWidth(4.0f));
    leftFlex.items.add(juce::FlexItem(loopButton).withWidth((float)smallButtonWidth).withHeight((float)buttonHeight));
    leftFlex.items.add(juce::FlexItem().withWidth(8.0f));
    leftFlex.items.add(juce::FlexItem(saveButton).withWidth(62.0f).withHeight((float)buttonHeight));
    leftFlex.items.add(juce::FlexItem().withWidth(4.0f));
    leftFlex.items.add(juce::FlexItem(loadMidiButton).withWidth(52.0f).withHeight((float)buttonHeight));
    leftFlex.items.add(juce::FlexItem().withWidth(4.0f));
    leftFlex.items.add(juce::FlexItem(audioSettingsButton).withWidth(52.0f).withHeight((float)buttonHeight));
    leftFlex.items.add(juce::FlexItem().withWidth(8.0f));
    leftFlex.items.add(juce::FlexItem(toolsButton).withWidth(58.0f).withHeight((float)buttonHeight));  // Tools dropdown
    
    // Calculate left section width (accommodates Transport + Save As + Open + Audio + Tools)
    int leftSectionWidth = juce::jmin(506, bounds.getWidth() / 2);
    auto leftSection = bounds.removeFromLeft(leftSectionWidth);
    leftFlex.performLayout(leftSection.withY(centerY).withHeight(buttonHeight));
    
    // Right section - Status, BPM, test tone. Keep BPM/test-tone fixed and preserve
    // generous width for the center time readout + position scrub bar.
    const int fixedRightControlsWidth = 35 + 100 + 8 + 90 + 8;
    const int minStatusLabelWidth = 110;
    const int maxStatusLabelWidth = 220;
    const int minCenterSectionWidth = 300;
    const int minRightSectionWidth = fixedRightControlsWidth + minStatusLabelWidth;
    const int maxRightSectionWidth = fixedRightControlsWidth + maxStatusLabelWidth;
    const int availableForRight = bounds.getWidth() - minCenterSectionWidth;
    int rightSectionWidth = juce::jlimit(minRightSectionWidth,
                                        maxRightSectionWidth,
                                        juce::jmax(minRightSectionWidth, availableForRight));
    rightSectionWidth = juce::jmin(rightSectionWidth, bounds.getWidth());
    const float statusLabelWidth = (float)juce::jmax(0, rightSectionWidth - fixedRightControlsWidth);
    auto rightSection = bounds.removeFromRight(rightSectionWidth);
    
    juce::FlexBox rightFlex = Layout::createRowFlex(juce::FlexBox::JustifyContent::flexEnd);
    rightFlex.items.add(juce::FlexItem(bpmLabel).withWidth(35.0f).withHeight(20.0f));
    rightFlex.items.add(juce::FlexItem(bpmSlider).withWidth(100.0f).withHeight(20.0f));
    rightFlex.items.add(juce::FlexItem().withWidth(8.0f));
    rightFlex.items.add(juce::FlexItem(testToneButton).withWidth(90.0f).withHeight(20.0f));
    rightFlex.items.add(juce::FlexItem().withWidth(8.0f));
    rightFlex.items.add(juce::FlexItem(statusLabel).withWidth(statusLabelWidth).withHeight(20.0f));
    rightFlex.performLayout(rightSection.withY(centerY + 4).withHeight(20));
    
    // Center section - time display and position slider
    bounds.removeFromLeft(Layout::paddingLG);
    bounds.removeFromRight(Layout::paddingLG);
    
    // Time display section (fixed width)
    auto timeSection = bounds.removeFromLeft(130);
    
    juce::FlexBox timeFlex = Layout::createRowFlex();
    timeFlex.items.add(juce::FlexItem(timeDisplay).withWidth(45.0f).withHeight(20.0f));
    timeFlex.items.add(juce::FlexItem(durationDisplay).withWidth(45.0f).withHeight(20.0f));
    timeFlex.items.add(juce::FlexItem(barBeatDisplay).withFlex(1.0f).withHeight(20.0f));
    timeFlex.performLayout(timeSection.withY(centerY + 4).withHeight(20));
    
    bounds.removeFromLeft(Layout::paddingMD);
    
    // Position slider (fills remaining space)
    positionSlider.setBounds(bounds.withY(centerY + 4).withHeight(20));
}

//==============================================================================
void TransportComponent::updateButtonStates()
{
    // Enable play if the engine has MIDI or an audio file loaded.
    const bool hasAudio = audioEngine.hasAudioFileLoaded() || audioEngine.hasMidiLoaded();
    isPlaying = audioEngine.isPlaying();
    
    playButton.setEnabled(hasAudio && !isPlaying);
    pauseButton.setEnabled(hasAudio && isPlaying);
    stopButton.setEnabled(hasAudio && (isPlaying || currentPosition > 0.001 || audioEngine.getTransportState() == mmg::AudioEngine::TransportState::Paused));
    positionSlider.setEnabled(hasAudio);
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
        saveButton.setTooltip("Save changes to " + appState.getCurrentProjectFile().getFileName()
                              + " [Ctrl+S]. Shift+click or right-click for Save As / Export MIDI.");
    }
    else
    {
        saveButton.setButtonText(dirty ? "Save As*" : "Save As");
        saveButton.setTooltip("Save As Apollo project (.mmg) or MIDI (.mid) [Ctrl+Shift+S]. Shift+click or right-click for menu.");
    }

    saveButton.setColour(juce::TextButton::buttonColourId,
                         dirty ? AppColours::primary : AppColours::surfaceAlt);
    saveButton.setColour(juce::TextButton::textColourOffId,
                         dirty ? juce::Colours::white : AppColours::textPrimary);
    saveButton.repaint();
}

void TransportComponent::showSaveOptionsMenu()
{
    const bool hasProjectFile = appState.getCurrentProjectFile().existsAsFile();

    juce::PopupMenu menu;
    menu.addItem(1, "Save", hasProjectFile);
    menu.addItem(2, "Save As...");
    menu.addSeparator();
    menu.addItem(3, "Export MIDI (.mid)...");

    juce::Component::SafePointer<TransportComponent> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options()
        .withTargetComponent(&saveButton)
        .withMinimumWidth(160),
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
    
    // Calculate bar:beat display
    int bpm = appState.getBPM();
    if (bpm > 0)
    {
        double secondsPerBeat = 60.0 / bpm;
        double totalBeats = juce::jmax(0.0, currentPosition) / secondsPerBeat;
        
        int bar = (int)(totalBeats / 4.0) + 1;  // 4 beats per bar
        int beat = (int)std::fmod(totalBeats, 4.0) + 1;
        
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
    double duration = audioEngine.getTotalDuration();
    
    if (!hasLoadedAudio && !hasMidi)
    {
        setStatusText("No audio or MIDI loaded - generate or load a file first", AppColours::error);
        return;
    }
    
    audioEngine.play();
    isPlaying = true;
    updateButtonStates();
    
    setStatusText(juce::String(hasLoadedAudio
                                   ? "Playing loaded audio file/reference... (dur: "
                                   : "Playing dry/unmastered MIDI preview... (dur: ")
                      + juce::String(duration, 1)
                      + (hasLoadedAudio ? "s)" : "s, no live FX/mastering)"),
                  AppColours::success);
    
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
    audioEngine.stop();
    isPlaying = false;
    currentPosition = 0.0;
    updateTimeDisplay();
    updateButtonStates();
    listeners.call(&TransportComponent::Listener::transportStopRequested);
}

//==============================================================================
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
        
        // Get actual duration from AudioEngine if MIDI or audio is loaded
        if (audioEngine.hasAudioFileLoaded() || audioEngine.hasMidiLoaded())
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
    });
}

void TransportComponent::onGenerationError(const juce::String& error)
{
    juce::MessageManager::callAsync([this, error] {
        setStatusText("Error: " + error, AppColours::error);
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

//==============================================================================
void TransportComponent::timerCallback()
{
    // Sync contextual Save / Save As button whenever dirty or project-file state changes
    updateSaveButtonState(false);

    // Update playback position if playing
    const bool hasLoadedAudio = audioEngine.hasAudioFileLoaded();
    const bool hasMidi = audioEngine.hasMidiLoaded();
    const bool hasPlayableMedia = hasLoadedAudio || hasMidi;

    if (hasPlayableMedia)
    {
        const double dur = audioEngine.getTotalDuration();
        if (dur > 0.0 && std::abs(dur - totalDuration) > 0.05)
        {
            totalDuration = dur;
            updateTimeDisplay();
        }
    }

    if (audioEngine.isPlaying() && hasPlayableMedia)
    {
        if (!isScrubbingSlider && !positionSlider.isMouseButtonDown())
        {
            currentPosition = audioEngine.getPlaybackPosition();
            totalDuration = audioEngine.getTotalDuration();
            updateTimeDisplay();
        }
        
        // Show detailed playback debug status with honest mastering-path labeling.
        setStatusText(juce::String(hasLoadedAudio
                                       ? "Playing loaded audio file/reference: "
                                       : "Playing dry/unmastered MIDI preview (no live FX/mastering): ")
                          + audioEngine.getPlaybackDebugStatus(),
                      AppColours::success);
    }
    else if (hasPlayableMedia && !isScrubbingSlider && !positionSlider.isMouseButtonDown())
    {
        const double enginePos = audioEngine.getPlaybackPosition();
        if (std::abs(enginePos - currentPosition) > 0.02)
        {
            currentPosition = enginePos;
            updateTimeDisplay();
            updateButtonStates();
        }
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
}
