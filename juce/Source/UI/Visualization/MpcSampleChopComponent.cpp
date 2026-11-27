/*
  ==============================================================================

    MpcSampleChopComponent.cpp

    Implementation of the Akai MPC-style Sample Chop Editor & Live Sampling Studio.

  ==============================================================================
*/

#include "MpcSampleChopComponent.h"
#include "../Theme/ColourScheme.h"
#include "../../Communication/PythonManager.h"
#include <algorithm>
#include <cmath>

namespace
{

bool isSupportedChopAudioPath(const juce::String& path)
{
    const auto lower = path.toLowerCase();
    return lower.endsWith(".wav") || lower.endsWith(".aif") || lower.endsWith(".aiff")
        || lower.endsWith(".flac") || lower.endsWith(".ogg") || lower.endsWith(".mp3");
}

juce::Colour getSliceRegionColour(int sliceIdx)
{
    static const juce::Colour kPalette[] = {
        juce::Colour(0xFF00D4AA), // MPC cyan
        juce::Colour(0xFFFFB74D), // MPC amber
        juce::Colour(0xFF4FC3F7), // Sky blue
        juce::Colour(0xFFAB47BC), // Violet
        juce::Colour(0xFF66BB6A), // Emerald
        juce::Colour(0xFFEF5350), // Coral red
        juce::Colour(0xFFFFD54F), // Gold
        juce::Colour(0xFF26C6DA)  // Teal
    };
    return kPalette[(size_t)(juce::jmax(0, sliceIdx) % 8)];
}

juce::String formatPadBadge(int sliceIdx)
{
    return "A" + juce::String(sliceIdx + 1).paddedLeft('0', 2);
}

juce::String formatDurationSec(double sec)
{
    if (sec < 0.0)
        sec = 0.0;
    const int mins = (int)(sec / 60.0);
    const double rem = sec - (double)mins * 60.0;
    if (mins > 0)
        return juce::String(mins) + ":" + juce::String(rem, 1).paddedLeft('0', 4);
    return juce::String(rem, 2) + "s";
}

void styleCombo(juce::ComboBox& cb)
{
    cb.setColour(juce::ComboBox::backgroundColourId, AppColours::mpcControlBg);
    cb.setColour(juce::ComboBox::textColourId, AppColours::textPrimary);
    cb.setColour(juce::ComboBox::outlineColourId, AppColours::border);
    cb.setColour(juce::ComboBox::arrowColourId, AppColours::textSecondary);
    cb.setWantsKeyboardFocus(false);
}

void stylePillButton(juce::TextButton& btn, bool active, juce::Colour accent)
{
    btn.setToggleState(active, juce::dontSendNotification);
    btn.setColour(juce::TextButton::buttonColourId,
                  active ? accent.withAlpha(0.24f) : AppColours::mpcControlRaised);
    btn.setColour(juce::TextButton::buttonOnColourId,
                  active ? accent.withAlpha(0.32f) : AppColours::mpcControlRaised);
    btn.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
    btn.setColour(juce::TextButton::textColourOnId, accent);
}

} // namespace

//==============================================================================
MpcSampleChopComponent::MpcSampleChopComponent(mmg::AudioEngine& engine, Project::ProjectState* state)
    : audioEngine(engine),
      projectState(state)
{
    if (projectState != nullptr)
        captureEngine.setOutputDirectory(mmg::MpcSampleCaptureEngine::resolveCapturedSamplesDirectory(projectState->getCurrentFile()));

    captureEngine.setCompletionCallback([this](mmg::MpcCaptureResult res)
    {
        {
            std::lock_guard<std::mutex> lock(pendingResultMutex);
            pendingCaptureResult = std::move(res);
        }
        captureCompletionPending.store(true, std::memory_order_release);
    });

    // Top bar
    loadFileButton.setTooltip("Load an audio file (.wav/.aif/.flac/.ogg/.mp3) to chop, or drag-and-drop onto the waveform");
    loadFileButton.setColour(juce::TextButton::buttonColourId, AppColours::mpcControlRaised);
    loadFileButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    loadFileButton.onClick = [this] { browseAndLoadAudioFile(); };
    addAndMakeVisible(loadFileButton);

    tabAppButton.setTooltip("Live sample from YouTube in Chrome/Edge/Firefox, Spotify, Apple Music, Tidal, or all desktop audio via Windows WASAPI");
    tabAppButton.onClick = [this] { setCaptureTab(CaptureTab::AppOrSystem); };
    addAndMakeVisible(tabAppButton);

    tabResampleButton.setTooltip("Resample Apollo's own master mix output (2/4/8 Bars or Free) directly into the Chop Editor");
    tabResampleButton.onClick = [this] { setCaptureTab(CaptureTab::MasterResample); };
    addAndMakeVisible(tabResampleButton);

    tabUrlButton.setTooltip("Paste a YouTube or audio URL to grab a section straight into the Chop Editor");
    tabUrlButton.onClick = [this] { setCaptureTab(CaptureTab::YouTubeUrl); };
    addAndMakeVisible(tabUrlButton);

    popOutButton.setTooltip("Pop Chop Editor into a large floating window so you can see both the 16 pads and full waveform");
    popOutButton.setColour(juce::TextButton::buttonColourId, AppColours::primary.withAlpha(0.22f));
    popOutButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    popOutButton.onClick = [this]
    {
        if (onPopOutRequested)
            onPopOutRequested(!poppedOut);
    };
    addAndMakeVisible(popOutButton);

    // App / System Capture controls
    styleCombo(appSourceCombo);
    appSourceCombo.setTooltip("Choose a desktop app (Chrome/YouTube, Spotify, etc.) or All System Audio (excluding Apollo)");
    addAndMakeVisible(appSourceCombo);

    refreshAppsButton.setTooltip("Rescan active desktop apps outputting audio (browsers, Spotify, Apple Music, etc.)");
    refreshAppsButton.setColour(juce::TextButton::buttonColourId, AppColours::mpcControlRaised);
    refreshAppsButton.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
    refreshAppsButton.onClick = [this]
    {
        refreshAudioAppsList();
        emitStatus("Scanned desktop audio apps (" + juce::String((int)detectedAudioApps.size()) + " found)");
    };
    addAndMakeVisible(refreshAppsButton);

    threshAutoToggle.setClickingTogglesState(true);
    threshAutoToggle.setToggleState(thresholdAutoStartEnabled, juce::dontSendNotification);
    threshAutoToggle.setTooltip("Auto-Start on Audio (-36 dB with 45 ms pre-roll): arm capture, switch to YouTube/Spotify and hit Play");
    threshAutoToggle.onClick = [this]
    {
        thresholdAutoStartEnabled = threshAutoToggle.getToggleState();
        updateControlVisibilityAndStyles();
    };
    addAndMakeVisible(threshAutoToggle);

    appRecordButton.setTooltip("Start / Stop recording from selected desktop app or system audio");
    appRecordButton.onClick = [this]
    {
        const auto st = captureEngine.getState();
        if (st == mmg::MpcCaptureState::ArmedWaitingForAudio || st == mmg::MpcCaptureState::RecordingLoopback)
        {
            captureEngine.stopCapture(false);
        }
        else
        {
            stopLazyChop(true);
            audioEngine.getMpcPadSampler().stopChopPreview();
            if (projectState != nullptr)
                captureEngine.setOutputDirectory(mmg::MpcSampleCaptureEngine::resolveCapturedSamplesDirectory(projectState->getCurrentFile()));

            const int selId = appSourceCombo.getSelectedId();
            uint32_t targetPid = 0;
            juce::String label = "System Audio (Excl. Apollo)";
            if (selId >= 10)
            {
                const size_t idx = (size_t)(selId - 10);
                if (idx < detectedAudioApps.size())
                {
                    targetPid = detectedAudioApps[idx].processId;
                    label = detectedAudioApps[idx].displayLabel;
                }
            }
            if (captureEngine.startAppOrSystemCapture(targetPid, label, thresholdAutoStartEnabled))
                emitStatus(captureEngine.getStatusText());
            else
                emitStatus(captureEngine.getStatusText());
        }
        updateControlVisibilityAndStyles();
    };
    addAndMakeVisible(appRecordButton);

    // Master Resample controls
    styleCombo(resampleBarsCombo);
    resampleBarsCombo.setTooltip("Resample length locked to Apollo's project BPM");
    resampleBarsCombo.addItem("2 Bars", 2);
    resampleBarsCombo.addItem("4 Bars", 4);
    resampleBarsCombo.addItem("8 Bars", 8);
    resampleBarsCombo.addItem("Free", 100);
    resampleBarsCombo.setSelectedId(4, juce::dontSendNotification);
    addChildComponent(resampleBarsCombo);

    resampleButton.setTooltip("Record Apollo's master mix bus straight into the Chop Editor");
    resampleButton.onClick = [this]
    {
        if (captureEngine.getState() == mmg::MpcCaptureState::RecordingMaster)
        {
            captureEngine.stopCapture(false);
            if (visualizationListenerAttached)
            {
                audioEngine.removeVisualizationListener(this);
                visualizationListenerAttached = false;
            }
        }
        else
        {
            stopLazyChop(true);
            audioEngine.getMpcPadSampler().stopChopPreview();
            if (projectState != nullptr)
                captureEngine.setOutputDirectory(mmg::MpcSampleCaptureEngine::resolveCapturedSamplesDirectory(projectState->getCurrentFile()));

            const int sel = resampleBarsCombo.getSelectedId();
            const int numBars = (sel == 100) ? 0 : sel;
            const double bpm = getProjectBpm();
            const double sr = (audioEngine.getSampleRate() > 0.0) ? audioEngine.getSampleRate() : 44100.0;

            if (!visualizationListenerAttached)
            {
                audioEngine.addVisualizationListener(this);
                visualizationListenerAttached = true;
            }

            if (captureEngine.startMasterResample(numBars, bpm, sr))
            {
                if (!audioEngine.isPlaying())
                    audioEngine.play();
                emitStatus(captureEngine.getStatusText());
            }
        }
        updateControlVisibilityAndStyles();
    };
    addChildComponent(resampleButton);

    // YouTube / URL Grab controls
    urlEditor.setTextToShowWhenEmpty("Paste YouTube / SoundCloud URL...", AppColours::textDisabled);
    urlEditor.setColour(juce::TextEditor::backgroundColourId, AppColours::mpcControlBg);
    urlEditor.setColour(juce::TextEditor::textColourId, AppColours::textPrimary);
    urlEditor.setColour(juce::TextEditor::outlineColourId, AppColours::border);
    urlEditor.setColour(juce::TextEditor::focusedOutlineColourId, AppColours::mpcAccent);
    urlEditor.setFont(juce::Font(juce::FontOptions(11.0f)));
    urlEditor.onReturnKey = [this]
    {
        dismissTextEditorFocus();
        if (urlEditor.getText().trim().isNotEmpty())
            urlGrabButton.triggerClick();
    };
    addChildComponent(urlEditor);

    urlStartEditor.setText("0:00", juce::dontSendNotification);
    urlStartEditor.setTooltip("Start timestamp (e.g. 0:00, 0:30, 1:15)");
    urlStartEditor.setColour(juce::TextEditor::backgroundColourId, AppColours::mpcControlBg);
    urlStartEditor.setColour(juce::TextEditor::textColourId, AppColours::textPrimary);
    urlStartEditor.setColour(juce::TextEditor::outlineColourId, AppColours::border);
    urlStartEditor.setFont(juce::Font(juce::FontOptions(11.0f)));
    urlStartEditor.onReturnKey = [this]
    {
        dismissTextEditorFocus();
        if (urlEditor.getText().trim().isNotEmpty())
            urlGrabButton.triggerClick();
    };
    addChildComponent(urlStartEditor);

    styleCombo(urlDurationCombo);
    urlDurationCombo.setTooltip("Clip duration to extract from the URL (max 120s)");
    urlDurationCombo.addItem("15s", 15);
    urlDurationCombo.addItem("30s", 30);
    urlDurationCombo.addItem("60s", 60);
    urlDurationCombo.addItem("120s", 120);
    urlDurationCombo.setSelectedId(30, juce::dontSendNotification);
    addChildComponent(urlDurationCombo);

    urlGrabButton.setTooltip("Download audio clip from YouTube/URL directly into the Chop Editor (or Cancel)");
    urlGrabButton.onClick = [this]
    {
        dismissTextEditorFocus();
        if (captureEngine.getState() == mmg::MpcCaptureState::DownloadingUrl)
        {
            captureEngine.cancelAll();
            emitStatus("Cancelled URL sample grab");
        }
        else
        {
            stopLazyChop(true);
            audioEngine.getMpcPadSampler().stopChopPreview();
            if (projectState != nullptr)
                captureEngine.setOutputDirectory(mmg::MpcSampleCaptureEngine::resolveCapturedSamplesDirectory(projectState->getCurrentFile()));

            const auto url = urlEditor.getText().trim();
            const double startSec = mmg::MpcSampleCaptureEngine::parseTimeToSeconds(urlStartEditor.getText());
            const double durSec = (double)juce::jmax(10, urlDurationCombo.getSelectedId());
            const auto pyExe = PythonManager::findPython();

            if (captureEngine.startYouTubeUrlGrab(url, startSec, durSec, pyExe, audioEngine.getAudioFormatManager()))
                emitStatus(captureEngine.getStatusText());
            else
                emitStatus(captureEngine.getStatusText());
        }
        updateControlVisibilityAndStyles();
    };
    addChildComponent(urlGrabButton);

    // Waveform transport & zoom toolbar
    playPreviewButton.setTooltip("Audition selected slice (or full sample if none selected) / Stop");
    playPreviewButton.onClick = [this]
    {
        dismissTextEditorFocus();
        auto& sampler = audioEngine.getMpcPadSampler();
        if (sampler.isChopPreviewPlaying())
        {
            if (lazyChopSession.isActive())
                stopLazyChop(true);
            else
                sampler.stopChopPreview();
        }
        else if (loadedSample != nullptr)
        {
            if (selectedSliceIndex >= 0 && selectedSliceIndex < (int)slices.size())
                auditionSlice(selectedSliceIndex);
            else
                auditionFullSample();
        }
        updateControlVisibilityAndStyles();
    };
    addAndMakeVisible(playPreviewButton);

    auto configureZoomBtn = [this](juce::TextButton& btn, const juce::String& tip, std::function<void()> fn)
    {
        btn.setTooltip(tip);
        btn.setColour(juce::TextButton::buttonColourId, AppColours::mpcControlRaised);
        btn.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
        btn.onClick = std::move(fn);
        addAndMakeVisible(btn);
    };
    configureZoomBtn(zoomInButton, "Zoom in waveform", [this]
    {
        const double center = 0.5 * (viewStartFrac + viewEndFrac);
        const double halfSpan = juce::jmax(0.01, 0.5 * (viewEndFrac - viewStartFrac) * 0.55);
        viewStartFrac = juce::jlimit(0.0, 1.0 - 2.0 * halfSpan, center - halfSpan);
        viewEndFrac = juce::jlimit(viewStartFrac + 0.02, 1.0, center + halfSpan);
        rebuildWaveformCache();
        repaint();
    });
    configureZoomBtn(zoomOutButton, "Zoom out waveform", [this]
    {
        const double center = 0.5 * (viewStartFrac + viewEndFrac);
        const double halfSpan = juce::jmin(0.5, 0.5 * (viewEndFrac - viewStartFrac) * 1.8);
        viewStartFrac = juce::jlimit(0.0, 1.0, center - halfSpan);
        viewEndFrac = juce::jlimit(0.0, 1.0, center + halfSpan);
        if (viewEndFrac - viewStartFrac >= 0.995) { viewStartFrac = 0.0; viewEndFrac = 1.0; }
        rebuildWaveformCache();
        repaint();
    });
    configureZoomBtn(zoomFitButton, "Fit entire sample in view", [this]
    {
        viewStartFrac = 0.0;
        viewEndFrac = 1.0;
        rebuildWaveformCache();
        repaint();
    });

    zeroSnapToggle.setClickingTogglesState(true);
    zeroSnapToggle.setToggleState(zeroSnapEnabled, juce::dontSendNotification);
    zeroSnapToggle.setTooltip("Snap chop markers to nearest zero-crossing (+/- 128 samples) to eliminate clicks");
    zeroSnapToggle.onClick = [this]
    {
        zeroSnapEnabled = zeroSnapToggle.getToggleState();
        updateControlVisibilityAndStyles();
    };
    addAndMakeVisible(zeroSnapToggle);

    // Chop mode selector & controls
    styleCombo(chopModeCombo);
    chopModeCombo.setTooltip("Chop method: Threshold (transients), Regions (equal), BPM Grid + Auto-Repitch, or Lazy Chop (live pad tapping)");
    chopModeCombo.addItem("Threshold", 1);
    chopModeCombo.addItem("Regions", 2);
    chopModeCombo.addItem("BPM Grid", 3);
    chopModeCombo.addItem("Lazy Chop", 4);
    chopModeCombo.setSelectedId(1, juce::dontSendNotification);
    chopModeCombo.onChange = [this]
    {
        const int id = juce::jlimit(1, 4, chopModeCombo.getSelectedId());
        setChopMode(static_cast<ChopMode>(id - 1));
    };
    addAndMakeVisible(chopModeCombo);

    thresholdSensSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    thresholdSensSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 36, 18);
    thresholdSensSlider.setRange(0.0, 100.0, 1.0);
    thresholdSensSlider.setValue(55.0, juce::dontSendNotification);
    thresholdSensSlider.setTextValueSuffix("%");
    thresholdSensSlider.setTooltip("Transient detection sensitivity (higher = catches softer hits)");
    thresholdSensSlider.setColour(juce::Slider::trackColourId, AppColours::mpcAccent.withAlpha(0.75f));
    thresholdSensSlider.setColour(juce::Slider::thumbColourId, AppColours::textPrimary);
    thresholdSensSlider.setColour(juce::Slider::backgroundColourId, AppColours::mpcControlBg);
    thresholdSensSlider.setColour(juce::Slider::textBoxTextColourId, AppColours::textSecondary);
    thresholdSensSlider.setColour(juce::Slider::textBoxBackgroundColourId, AppColours::mpcControlBg);
    thresholdSensSlider.setColour(juce::Slider::textBoxOutlineColourId, AppColours::borderSubtle);
    thresholdSensSlider.onDragEnd = [this] { if (activeChopMode == ChopMode::Threshold && loadedSample != nullptr) runCurrentAutoChop(); };
    addAndMakeVisible(thresholdSensSlider);

    styleCombo(minSliceMsCombo);
    minSliceMsCombo.setTooltip("Minimum spacing between detected transient slices");
    minSliceMsCombo.addItem("40ms", 40);
    minSliceMsCombo.addItem("60ms", 60);
    minSliceMsCombo.addItem("100ms", 100);
    minSliceMsCombo.addItem("160ms", 160);
    minSliceMsCombo.setSelectedId(60, juce::dontSendNotification);
    minSliceMsCombo.onChange = [this] { if (activeChopMode == ChopMode::Threshold && loadedSample != nullptr) runCurrentAutoChop(); };
    addAndMakeVisible(minSliceMsCombo);

    styleCombo(regionCountCombo);
    regionCountCombo.setTooltip("Equal region slices across the full sample");
    regionCountCombo.addItem("4 Slices", 4);
    regionCountCombo.addItem("8 Slices", 8);
    regionCountCombo.addItem("16 Slices", 16);
    regionCountCombo.setSelectedId(16, juce::dontSendNotification);
    regionCountCombo.onChange = [this] { if (activeChopMode == ChopMode::Regions && loadedSample != nullptr) runCurrentAutoChop(); };
    addChildComponent(regionCountCombo);

    sampleBpmSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    sampleBpmSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 46, 18);
    sampleBpmSlider.setRange(50.0, 200.0, 0.5);
    sampleBpmSlider.setValue(getProjectBpm(), juce::dontSendNotification);
    sampleBpmSlider.setTextValueSuffix("bpm");
    sampleBpmSlider.setTooltip("Original tempo of the loaded sample (used for BPM Grid slicing & MPC Auto-Repitch)");
    sampleBpmSlider.setColour(juce::Slider::trackColourId, AppColours::mpcAmber.withAlpha(0.75f));
    sampleBpmSlider.setColour(juce::Slider::thumbColourId, AppColours::textPrimary);
    sampleBpmSlider.setColour(juce::Slider::backgroundColourId, AppColours::mpcControlBg);
    sampleBpmSlider.setColour(juce::Slider::textBoxTextColourId, AppColours::textSecondary);
    sampleBpmSlider.setColour(juce::Slider::textBoxBackgroundColourId, AppColours::mpcControlBg);
    sampleBpmSlider.setColour(juce::Slider::textBoxOutlineColourId, AppColours::borderSubtle);
    sampleBpmSlider.onDragEnd = [this] { if (activeChopMode == ChopMode::BpmGrid && loadedSample != nullptr) runCurrentAutoChop(); };
    addChildComponent(sampleBpmSlider);

    styleCombo(beatsPerSliceCombo);
    beatsPerSliceCombo.setTooltip("Musical beat length per BPM-grid slice");
    beatsPerSliceCombo.addItem("1/2 Beat", 1);
    beatsPerSliceCombo.addItem("1 Beat", 2);
    beatsPerSliceCombo.addItem("2 Beats", 3);
    beatsPerSliceCombo.addItem("4 Beats", 4);
    beatsPerSliceCombo.setSelectedId(2, juce::dontSendNotification);
    beatsPerSliceCombo.onChange = [this] { if (activeChopMode == ChopMode::BpmGrid && loadedSample != nullptr) runCurrentAutoChop(); };
    addChildComponent(beatsPerSliceCombo);

    autoRepitchToggle.setClickingTogglesState(true);
    autoRepitchToggle.setTooltip("Classic MPC Auto-Repitch: shifts applied chop pitch by 12*log2(ProjectBPM / SampleBPM) to lock tempo");
    autoRepitchToggle.onClick = [this]
    {
        autoRepitchEnabled = autoRepitchToggle.getToggleState();
        updateControlVisibilityAndStyles();
        if (autoRepitchEnabled)
        {
            const float st = mmg::MpcSampleChopper::computeAutoRepitchSemitones(getProjectBpm(), sampleBpmSlider.getValue());
            emitStatus("Auto-Repitch ON: " + juce::String(st >= 0.0f ? "+" : "") + juce::String(st, 2) + " st");
        }
    };
    addChildComponent(autoRepitchToggle);

    sliceNowButton.setTooltip("Generate chop slices using current mode & parameters");
    sliceNowButton.setColour(juce::TextButton::buttonColourId, AppColours::mpcControlRaised);
    sliceNowButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    sliceNowButton.onClick = [this]
    {
        dismissTextEditorFocus();
        runCurrentAutoChop();
    };
    addAndMakeVisible(sliceNowButton);

    // Lazy Chop controls
    lazyStartButton.setTooltip("Start Lazy Chop: plays sample live — tap pads on MPC Studio Mk2, QWERTY, 10-Key, or 'Tap Slice' to drop chops in real time!");
    lazyStartButton.onClick = [this]
    {
        if (lazyChopSession.isActive())
            stopLazyChop(true);
        else
            startLazyChop();
    };
    addChildComponent(lazyStartButton);

    lazyTapButton.setTooltip("Drop a Lazy Chop slice marker at the current playhead (or tap any physical MPC pad!)");
    lazyTapButton.setColour(juce::TextButton::buttonColourId, AppColours::mpcAmber.withAlpha(0.28f));
    lazyTapButton.setColour(juce::TextButton::textColourOffId, AppColours::mpcAmber);
    lazyTapButton.onClick = [this]
    {
        handleLazyChopPadTap(lazyChopSession.getNumDroppedSlices());
    };
    addChildComponent(lazyTapButton);

    lazyUndoButton.setTooltip("Undo the most recently dropped Lazy Chop slice marker");
    lazyUndoButton.setColour(juce::TextButton::buttonColourId, AppColours::mpcControlRaised);
    lazyUndoButton.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
    lazyUndoButton.onClick = [this]
    {
        if (lazyChopSession.undoLastTap())
        {
            slices = lazyChopSession.buildSlices();
            selectedSliceIndex = slices.empty() ? -1 : (int)slices.size() - 1;
            if (onLazyChopStateChanged)
                onLazyChopStateChanged(lazyChopSession.isActive(), lazyChopSession.getNumDroppedSlices());
            emitStatus("Undid last Lazy Chop marker (" + juce::String((int)slices.size()) + " slices)");
            repaint();
        }
    };
    addChildComponent(lazyUndoButton);

    // Apply row controls
    styleCombo(applyChokeCombo);
    applyChokeCombo.setTooltip("Choke / Mute Group assigned to applied chop pads (G1 = chops cut each other off cleanly)");
    applyChokeCombo.addItem("Grp: Off", 1);
    for (int g = 1; g <= 8; ++g)
        applyChokeCombo.addItem("Choke G" + juce::String(g), 1 + g);
    applyChokeCombo.setSelectedId(2, juce::dontSendNotification); // Default G1 classic MPC chop choke
    addAndMakeVisible(applyChokeCombo);

    applyPlayModeButton.setTooltip("Hold (Gate): plays while pad/key is held (up to slice end) and stops on release; 1-Shot: plays full slice on tap");
    applyPlayModeButton.onClick = [this]
    {
        applyPlayMode = (applyPlayMode == mmg::MpcPadPlayMode::OneShot)
            ? mmg::MpcPadPlayMode::NoteOn
            : mmg::MpcPadPlayMode::OneShot;
        applyPlayModeButton.setButtonText(applyPlayMode == mmg::MpcPadPlayMode::NoteOn ? "Hold" : "1-Shot");
        updateControlVisibilityAndStyles();
    };
    addAndMakeVisible(applyPlayModeButton);

    applyToPadsButton.setTooltip("Apply chops zero-copy to MPC Pads A01..A16 on the active track (promotes Default Sine track to Sample Track)");
    applyToPadsButton.setColour(juce::TextButton::buttonColourId, AppColours::mpcAccent.withAlpha(0.28f));
    applyToPadsButton.setColour(juce::TextButton::textColourOffId, AppColours::mpcAccentStrong);
    applyToPadsButton.onClick = [this] { applySlicesToPads(false); };
    addAndMakeVisible(applyToPadsButton);

    applyToNewTrackButton.setTooltip("Create a dedicated new MPC Sample Track in the current Apollo song and apply these chops to it");
    applyToNewTrackButton.setColour(juce::TextButton::buttonColourId, AppColours::mpcAmber.withAlpha(0.24f));
    applyToNewTrackButton.setColour(juce::TextButton::textColourOffId, AppColours::mpcAmber);
    applyToNewTrackButton.onClick = [this] { applySlicesToPads(true); };
    addAndMakeVisible(applyToNewTrackButton);

    saveKitButton.setTooltip("Save these chopped pads as a permanent reusable MPC Instrument / Kit (.xpm + bundled WAV) in UserKits");
    saveKitButton.setColour(juce::TextButton::buttonColourId, AppColours::primary.withAlpha(0.24f));
    saveKitButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    saveKitButton.onClick = [this]
    {
        if (applySlicesToPads(false) && onSaveKitRequested)
            onSaveKitRequested(loadedSample != nullptr ? loadedSample->sampleName : juce::String("Apollo_Chop_Kit"));
    };
    addAndMakeVisible(saveKitButton);

    // Prevent toolbar buttons/sliders from hijacking Spacebar DAW transport
    for (auto* b : { &loadFileButton, &tabAppButton, &tabResampleButton, &tabUrlButton, &popOutButton,
                     &refreshAppsButton, &threshAutoToggle, &appRecordButton, &resampleButton, &urlGrabButton,
                     &playPreviewButton, &zoomInButton, &zoomOutButton, &zoomFitButton, &zeroSnapToggle,
                     &autoRepitchToggle, &sliceNowButton, &lazyStartButton, &lazyTapButton, &lazyUndoButton,
                     &applyPlayModeButton, &applyToPadsButton, &applyToNewTrackButton, &saveKitButton })
    {
        b->setWantsKeyboardFocus(false);
    }
    thresholdSensSlider.setWantsKeyboardFocus(false);
    sampleBpmSlider.setWantsKeyboardFocus(false);

    refreshAudioAppsList();
    updateControlVisibilityAndStyles();
    startTimerHz(30);
}

MpcSampleChopComponent::~MpcSampleChopComponent()
{
    stopTimer();
    stopAllActivity();
}

//==============================================================================
void MpcSampleChopComponent::setProjectState(Project::ProjectState* state)
{
    projectState = state;
    if (projectState != nullptr)
        captureEngine.setOutputDirectory(mmg::MpcSampleCaptureEngine::resolveCapturedSamplesDirectory(projectState->getCurrentFile()));
}

void MpcSampleChopComponent::setPoppedOutState(bool isPopped)
{
    poppedOut = isPopped;
    popOutButton.setButtonText(poppedOut ? "Dock" : "Pop Out");
    popOutButton.setTooltip(poppedOut
        ? "Dock Sample Chop Editor back inside the MPC Pad Deck"
        : "Pop Chop Editor into a large floating window so you can see both the 16 pads and full waveform");
    resized();
    repaint();
}

double MpcSampleChopComponent::getProjectBpm() const
{
    const double native = audioEngine.getNativeBpm();
    const double ratio = audioEngine.getPlaybackRateRatio();
    if (native > 0.0)
        return juce::jlimit(30.0, 260.0, native * (ratio > 0.0 ? ratio : 1.0));
    return 120.0;
}

void MpcSampleChopComponent::dismissTextEditorFocus()
{
    urlEditor.giveAwayKeyboardFocus();
    urlStartEditor.giveAwayKeyboardFocus();
    if (auto* top = getTopLevelComponent())
    {
        if (top->isShowing() && top->getWantsKeyboardFocus())
            top->grabKeyboardFocus();
    }
}

void MpcSampleChopComponent::emitStatus(const juce::String& text)
{
    statusText = text;
    if (onStatusMessage)
        onStatusMessage(text);
    repaint();
}

void MpcSampleChopComponent::stopAllActivity()
{
    stopLazyChop(true);
    audioEngine.getMpcPadSampler().stopChopPreview();
    if (visualizationListenerAttached)
    {
        audioEngine.removeVisualizationListener(this);
        visualizationListenerAttached = false;
    }
    captureEngine.cancelAll();
    updateControlVisibilityAndStyles();
}

//==============================================================================
bool MpcSampleChopComponent::loadAudioFile(const juce::File& file)
{
    if (!file.existsAsFile())
        return false;

    auto decoded = mmg::MpcPadSampler::decodeSampleFile(file,
                                                        audioEngine.getAudioFormatManager(),
                                                        mmg::MpcPadSampler::kMaxChopSourceSeconds);
    if (decoded == nullptr || decoded->lengthInSamples <= 1)
    {
        emitStatus("Could not decode audio file: " + file.getFileName());
        return false;
    }

    loadSharedSample(decoded, 0.0, "Loaded " + file.getFileName() + " ("
                     + formatDurationSec((double)decoded->lengthInSamples / decoded->sampleRate) + ")");
    return true;
}

void MpcSampleChopComponent::loadSharedSample(std::shared_ptr<const mmg::MpcPadSampleData> sample,
                                              double hintBpm,
                                              const juce::String& statusMsg)
{
    stopLazyChop(false);
    audioEngine.getMpcPadSampler().stopChopPreview();

    loadedSample = std::move(sample);
    viewStartFrac = 0.0;
    viewEndFrac = 1.0;
    selectedSliceIndex = -1;
    slices.clear();

    if (hintBpm >= 40.0 && hintBpm <= 240.0)
        sampleBpmSlider.setValue(hintBpm, juce::dontSendNotification);
    else
        sampleBpmSlider.setValue(getProjectBpm(), juce::dontSendNotification);

    rebuildWaveformCache();

    if (loadedSample != nullptr && loadedSample->lengthInSamples > 1)
    {
        if (activeChopMode != ChopMode::LazyChop)
            runCurrentAutoChop();
        else
            slices.push_back({ 0, loadedSample->lengthInSamples });
    }

    updateControlVisibilityAndStyles();
    if (statusMsg.isNotEmpty())
        emitStatus(statusMsg);
    repaint();
}

//==============================================================================
void MpcSampleChopComponent::refreshAudioAppsList()
{
    const uint32_t prevPid = [&]() -> uint32_t
    {
        const int id = appSourceCombo.getSelectedId();
        if (id >= 10 && (size_t)(id - 10) < detectedAudioApps.size())
            return detectedAudioApps[(size_t)(id - 10)].processId;
        return 0;
    }();

    detectedAudioApps = Audio::WasapiLoopbackCapture::enumerateAudioApps();

    appSourceCombo.clear(juce::dontSendNotification);
    appSourceCombo.addItem("All System Audio (Excl. Apollo)", 1);

    int restoreId = 1;
    if (!detectedAudioApps.empty())
    {
        appSourceCombo.addSeparator();
        for (size_t i = 0; i < detectedAudioApps.size(); ++i)
        {
            const auto& app = detectedAudioApps[i];
            const juce::String prefix = app.isActive ? "[LIVE] " : "";
            const int itemId = 10 + (int)i;
            appSourceCombo.addItem(prefix + app.displayLabel, itemId);
            if (prevPid != 0 && app.processId == prevPid)
                restoreId = itemId;
        }
    }
    appSourceCombo.setSelectedId(restoreId, juce::dontSendNotification);
}

void MpcSampleChopComponent::setCaptureTab(CaptureTab tab)
{
    if (tab != CaptureTab::YouTubeUrl)
        dismissTextEditorFocus();
    activeCaptureTab = tab;
    if (tab == CaptureTab::AppOrSystem && detectedAudioApps.empty())
        refreshAudioAppsList();
    updateControlVisibilityAndStyles();
    resized();
    repaint();
}

void MpcSampleChopComponent::setChopMode(ChopMode mode)
{
    if (activeChopMode == ChopMode::LazyChop && mode != ChopMode::LazyChop && lazyChopSession.isActive())
        stopLazyChop(true);

    activeChopMode = mode;
    chopModeCombo.setSelectedId(static_cast<int>(mode) + 1, juce::dontSendNotification);

    if (loadedSample != nullptr && mode != ChopMode::LazyChop)
        runCurrentAutoChop();

    updateControlVisibilityAndStyles();
    resized();
    repaint();
}

void MpcSampleChopComponent::runCurrentAutoChop()
{
    if (loadedSample == nullptr || loadedSample->lengthInSamples <= 1)
    {
        emitStatus("Load or sample audio first before chopping");
        return;
    }

    const int64_t len = static_cast<int64_t>(loadedSample->lengthInSamples);
    if (activeChopMode == ChopMode::Threshold)
    {
        const float sens = (float)(thresholdSensSlider.getValue() / 100.0);
        const float minMs = (float)juce::jmax(20, minSliceMsCombo.getSelectedId());
        slices = mmg::MpcSampleChopper::chopByThreshold(loadedSample->buffer,
                                                        loadedSample->sampleRate,
                                                        len,
                                                        sens,
                                                        minMs,
                                                        mmg::MpcPadSampler::numPads,
                                                        zeroSnapEnabled);
        if (slices.empty())
            slices.push_back({ 0, len });
        emitStatus("Threshold chop: " + juce::String((int)slices.size()) + " slices ("
                   + juce::String((int)thresholdSensSlider.getValue()) + "% sens)");
    }
    else if (activeChopMode == ChopMode::Regions)
    {
        const int regions = juce::jlimit(2, 16, regionCountCombo.getSelectedId());
        slices = mmg::MpcSampleChopper::chopByRegions(len, regions, &loadedSample->buffer, zeroSnapEnabled);
        emitStatus("Regions chop: " + juce::String((int)slices.size()) + " equal slices");
    }
    else if (activeChopMode == ChopMode::BpmGrid)
    {
        const double sampleBpm = sampleBpmSlider.getValue();
        double beats = 1.0;
        switch (beatsPerSliceCombo.getSelectedId())
        {
            case 1: beats = 0.5; break;
            case 2: beats = 1.0; break;
            case 3: beats = 2.0; break;
            case 4: beats = 4.0; break;
            default: beats = 1.0; break;
        }
        slices = mmg::MpcSampleChopper::chopByBpmGrid(len,
                                                      loadedSample->sampleRate,
                                                      sampleBpm,
                                                      beats,
                                                      mmg::MpcPadSampler::numPads,
                                                      &loadedSample->buffer,
                                                      zeroSnapEnabled);
        juce::String msg = "BPM Grid (" + juce::String(sampleBpm, 1) + " BPM): " + juce::String((int)slices.size()) + " slices";
        if (autoRepitchEnabled)
        {
            const float st = mmg::MpcSampleChopper::computeAutoRepitchSemitones(getProjectBpm(), sampleBpm);
            msg += " · Repitch " + juce::String(st >= 0.0f ? "+" : "") + juce::String(st, 1) + " st";
        }
        emitStatus(msg);
    }

    selectedSliceIndex = slices.empty() ? -1 : 0;
    repaint();
}

//==============================================================================
// Lazy Chop (Live Pad-Tap Slicing)
//==============================================================================

void MpcSampleChopComponent::startLazyChop()
{
    dismissTextEditorFocus();
    if (loadedSample == nullptr || loadedSample->lengthInSamples <= 1)
    {
        emitStatus("Load or sample audio first to start Lazy Chop");
        return;
    }

    activeChopMode = ChopMode::LazyChop;
    chopModeCombo.setSelectedId(static_cast<int>(ChopMode::LazyChop) + 1, juce::dontSendNotification);

    lazyChopSession.reset(static_cast<int64_t>(loadedSample->lengthInSamples),
                          loadedSample->sampleRate,
                          mmg::MpcPadSampler::numPads,
                          25.0f);
    slices.clear();
    selectedSliceIndex = -1;

    audioEngine.setMpcLazyChopMode(true);
    audioEngine.getMpcPadSampler().startChopPreview(loadedSample, 0, loadedSample->lengthInSamples, false, 0.92f);

    if (onLazyChopStateChanged)
        onLazyChopStateChanged(true, 0);

    updateControlVisibilityAndStyles();
    emitStatus("LAZY CHOP LIVE: tap pads on MPC Studio Mk2, keyboard, or 'Tap Slice' as sample plays!");
    repaint();
}

bool MpcSampleChopComponent::handleLazyChopPadTap(int /*padIndex*/)
{
    if (!lazyChopSession.isActive() || loadedSample == nullptr)
        return false;

    auto& sampler = audioEngine.getMpcPadSampler();
    const int64_t pos = sampler.getChopPreviewSamplePosition();

    if (lazyChopSession.recordTap(pos, &loadedSample->buffer, zeroSnapEnabled))
    {
        slices = lazyChopSession.buildSlices();
        selectedSliceIndex = (int)slices.size() - 1;

        const int count = lazyChopSession.getNumDroppedSlices();
        if (onLazyChopStateChanged)
            onLazyChopStateChanged(true, count);

        emitStatus("Lazy Chop: dropped " + formatPadBadge(count - 1) + " @ "
                   + formatDurationSec((double)pos / juce::jmax(1.0, loadedSample->sampleRate))
                   + " (" + juce::String(count) + "/16)");

        if (count >= mmg::MpcPadSampler::numPads)
            stopLazyChop(true);
        else
            repaint();
        return true;
    }

    return false;
}

void MpcSampleChopComponent::stopLazyChop(bool keepSlices)
{
    const bool wasActive = lazyChopSession.isActive();
    lazyChopSession.stop();
    audioEngine.setMpcLazyChopMode(false);

    if (wasActive)
    {
        audioEngine.getMpcPadSampler().stopChopPreview();
        if (keepSlices)
        {
            const auto built = lazyChopSession.buildSlices();
            if (!built.empty())
            {
                slices = built;
                selectedSliceIndex = 0;
            }
        }
        if (onLazyChopStateChanged)
            onLazyChopStateChanged(false, (int)slices.size());
        emitStatus("Lazy Chop finished (" + juce::String((int)slices.size()) + " slices ready -> click Apply to Pads)");
        updateControlVisibilityAndStyles();
        repaint();
    }
}

//==============================================================================
bool MpcSampleChopComponent::applySlicesToPads(bool createNewSampleTrack)
{
    if (loadedSample == nullptr || loadedSample->lengthInSamples <= 1)
    {
        emitStatus("No sample loaded to apply to pads");
        return false;
    }

    // Release URL text-editor focus immediately so QWERTY & NumLock pad audition works right away!
    dismissTextEditorFocus();

    if (lazyChopSession.isActive())
        stopLazyChop(true);

    audioEngine.getMpcPadSampler().stopChopPreview();

    if (slices.empty())
        slices.push_back({ 0, loadedSample->lengthInSamples });

    const int chokeGroup = juce::jmax(0, applyChokeCombo.getSelectedId() - 1);
    const float repitchSt = (activeChopMode == ChopMode::BpmGrid && autoRepitchEnabled)
        ? mmg::MpcSampleChopper::computeAutoRepitchSemitones(getProjectBpm(), sampleBpmSlider.getValue())
        : 0.0f;

    const int assigned = audioEngine.getMpcPadSampler().applyChopsToPads(loadedSample,
                                                                         slices,
                                                                         0,
                                                                         chokeGroup,
                                                                         repitchSt,
                                                                         applyPlayMode);
    if (assigned > 0)
    {
        if (!createNewSampleTrack)
            audioEngine.setMpcPadPlaybackTrack(activeAudioTrackIndex);

        juce::String summary = "Applied " + juce::String(assigned) + " chops (" + loadedSample->sampleName + ") to A01.."
                             + formatPadBadge(assigned - 1)
                             + (applyPlayMode == mmg::MpcPadPlayMode::NoteOn ? " · Hold" : " · 1-Shot");
        if (chokeGroup > 0)
            summary += " · Choke G" + juce::String(chokeGroup);
        if (std::abs(repitchSt) > 0.05f)
            summary += " · " + juce::String(repitchSt >= 0.0f ? "+" : "") + juce::String(repitchSt, 1) + "st";

        emitStatus(summary);
        if (onChopsApplied)
            onChopsApplied(assigned, loadedSample->sampleName, createNewSampleTrack, summary);
        return true;
    }

    emitStatus("Could not apply chops to pads");
    return false;
}

void MpcSampleChopComponent::auditionSlice(int sliceIndex)
{
    if (loadedSample == nullptr || sliceIndex < 0 || sliceIndex >= (int)slices.size())
        return;

    selectedSliceIndex = sliceIndex;
    const auto& s = slices[(size_t)sliceIndex];
    audioEngine.getMpcPadSampler().startChopPreview(loadedSample, s.startSample, s.endSample, false, 0.92f);
    repaint();
}

void MpcSampleChopComponent::auditionFullSample()
{
    if (loadedSample == nullptr)
        return;
    audioEngine.getMpcPadSampler().startChopPreview(loadedSample, 0, loadedSample->lengthInSamples, false, 0.92f);
    repaint();
}

//==============================================================================
// AudioEngine::VisualizationListener & 30 Hz Timer
//==============================================================================

void MpcSampleChopComponent::audioSamplesReady(const float* leftSamples,
                                               const float* rightSamples,
                                               int numSamples)
{
    if (captureEngine.getState() == mmg::MpcCaptureState::RecordingMaster)
    {
        captureEngine.pushMasterAudioBlock(leftSamples,
                                           rightSamples,
                                           numSamples,
                                           audioEngine.getSampleRate());
    }
}

void MpcSampleChopComponent::handleCaptureCompleted(mmg::MpcCaptureResult result)
{
    if (visualizationListenerAttached)
    {
        audioEngine.removeVisualizationListener(this);
        visualizationListenerAttached = false;
    }

    if (result.success && result.sampleData != nullptr)
    {
        const double sec = (double)result.sampleData->lengthInSamples / juce::jmax(1.0, result.sampleData->sampleRate);
        juce::String msg = "Sampled " + formatDurationSec(sec) + " (" + result.sourceName + ")";
        if (result.savedWavFile.existsAsFile())
            msg += " · saved " + result.savedWavFile.getFileName();
        loadSharedSample(result.sampleData, result.detectedOrHintBpm, msg);
    }
    else if (result.errorMessage.isNotEmpty())
    {
        emitStatus(result.errorMessage);
    }

    updateControlVisibilityAndStyles();
    repaint();
}

void MpcSampleChopComponent::timerCallback()
{
    // 1. Check if bar-locked resample or max-duration cap triggered auto-stop
    if (captureEngine.hasAutoStopReady())
    {
        captureEngine.stopCapture(false);
    }

    // 2. Deliver completed capture / URL download cleanly on the JUCE message thread
    if (captureCompletionPending.exchange(false, std::memory_order_acquire))
    {
        mmg::MpcCaptureResult ready;
        {
            std::lock_guard<std::mutex> lock(pendingResultMutex);
            ready = std::move(pendingCaptureResult);
        }
        handleCaptureCompleted(std::move(ready));
    }

    // 3. Auto-finish Lazy Chop if preview reached end of sample
    auto& sampler = audioEngine.getMpcPadSampler();
    if (lazyChopSession.isActive() && !sampler.isChopPreviewPlaying())
    {
        stopLazyChop(true);
    }

    const bool busy = captureEngine.isBusy();
    const bool playingPreview = sampler.isChopPreviewPlaying();
    if (playingPreview != wasPlayingPreview || busy != wasCaptureBusy)
    {
        wasPlayingPreview = playingPreview;
        wasCaptureBusy = busy;
        updateControlVisibilityAndStyles();
        repaint();
    }
    else if (busy || playingPreview)
    {
        repaint();
    }
}

//==============================================================================
// FileDragAndDropTarget
//==============================================================================

bool MpcSampleChopComponent::isInterestedInFileDrag(const juce::StringArray& files)
{
    for (const auto& f : files)
        if (isSupportedChopAudioPath(f))
            return true;
    return false;
}

void MpcSampleChopComponent::fileDragEnter(const juce::StringArray&, int, int)
{
    isFileDragOver = true;
    repaint(waveformBounds);
}

void MpcSampleChopComponent::fileDragExit(const juce::StringArray&)
{
    isFileDragOver = false;
    repaint(waveformBounds);
}

void MpcSampleChopComponent::filesDropped(const juce::StringArray& files, int, int)
{
    isFileDragOver = false;
    for (const auto& path : files)
    {
        if (isSupportedChopAudioPath(path))
        {
            loadAudioFile(juce::File(path));
            return;
        }
    }
    repaint();
}

juce::File MpcSampleChopComponent::resolveCurrentSongAudioFile() const
{
    auto loaded = audioEngine.getLoadedAudioFile();
    if (loaded.existsAsFile())
        return loaded;

    if (projectState != nullptr)
    {
        auto genNode = projectState->getState().getChildWithName(Project::IDs::GENERATION);
        if (genNode.isValid())
        {
            const auto rawPath = genNode.getProperty(Project::IDs::audioPath).toString().trim();
            if (rawPath.isNotEmpty())
            {
                juce::File f = juce::File::isAbsolutePath(rawPath)
                    ? juce::File(rawPath)
                    : projectState->getCurrentFile().getParentDirectory().getChildFile(rawPath);
                if (f.existsAsFile())
                    return f;
            }
        }
    }
    return {};
}

void MpcSampleChopComponent::openAudioFileBrowser()
{
    auto startDir = captureEngine.getOutputDirectory();
    if (!startDir.isDirectory())
        startDir = juce::File::getSpecialLocation(juce::File::userHomeDirectory);

    activeFileChooser = std::make_unique<juce::FileChooser>(
        "Select Audio File to Chop",
        startDir,
        "*.wav;*.aif;*.aiff;*.flac;*.ogg;*.mp3");

    juce::Component::SafePointer<MpcSampleChopComponent> safeThis(this);
    activeFileChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                   [safeThis](const juce::FileChooser& chooser)
                                   {
                                       if (safeThis == nullptr)
                                           return;
                                       auto f = chooser.getResult();
                                       if (f.existsAsFile())
                                           safeThis->loadAudioFile(f);
                                   });
}

void MpcSampleChopComponent::browseAndLoadAudioFile()
{
    const auto songAudio = resolveCurrentSongAudioFile();
    if (!songAudio.existsAsFile())
    {
        openAudioFileBrowser();
        return;
    }

    juce::PopupMenu menu;
    menu.addItem(1, "Load Current Apollo Song (" + songAudio.getFileName() + ")");
    menu.addItem(2, "Browse Audio File (.wav/.mp3/.flac)...");

    juce::Component::SafePointer<MpcSampleChopComponent> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&loadFileButton),
                       [safeThis, songAudio](int chosen)
                       {
                           if (safeThis == nullptr || chosen <= 0)
                               return;
                           if (chosen == 1)
                               safeThis->loadAudioFile(songAudio);
                           else if (chosen == 2)
                               safeThis->openAudioFileBrowser();
                       });
}

//==============================================================================
// Waveform Geometry, Cache & Mouse Interaction
//==============================================================================

void MpcSampleChopComponent::rebuildWaveformCache()
{
    const int w = juce::jmax(1, waveformBounds.getWidth());
    if (loadedSample == nullptr || loadedSample->lengthInSamples <= 0)
    {
        peakMinCache.clear();
        peakMaxCache.clear();
        cachedPeakWidth = 0;
        cachedPeakSamplePtr = nullptr;
        return;
    }

    if (cachedPeakSamplePtr == loadedSample.get()
        && cachedPeakWidth == w
        && std::abs(cachedPeakStartFrac - viewStartFrac) < 1e-6
        && std::abs(cachedPeakEndFrac - viewEndFrac) < 1e-6)
    {
        return;
    }

    peakMinCache.assign((size_t)w, 0.0f);
    peakMaxCache.assign((size_t)w, 0.0f);

    const auto& buf = loadedSample->buffer;
    const int totalLen = loadedSample->lengthInSamples;
    const int numCh = buf.getNumChannels();
    const float* ch0 = buf.getReadPointer(0);
    const float* ch1 = (numCh > 1) ? buf.getReadPointer(1) : ch0;

    const double startSample = viewStartFrac * (double)totalLen;
    const double spanSamples = juce::jmax(1.0, (viewEndFrac - viewStartFrac) * (double)totalLen);

    for (int px = 0; px < w; ++px)
    {
        const int s0 = juce::jlimit(0, totalLen - 1, (int)std::floor(startSample + ((double)px / (double)w) * spanSamples));
        const int s1 = juce::jlimit(s0 + 1, totalLen, (int)std::ceil(startSample + ((double)(px + 1) / (double)w) * spanSamples));
        const int stride = juce::jmax(1, (s1 - s0) / 64);

        float mn = 0.0f;
        float mx = 0.0f;
        for (int s = s0; s < s1; s += stride)
        {
            const float v = 0.5f * (ch0[s] + ch1[s]);
            if (v < mn) mn = v;
            if (v > mx) mx = v;
        }
        peakMinCache[(size_t)px] = mn;
        peakMaxCache[(size_t)px] = mx;
    }

    cachedPeakWidth = w;
    cachedPeakStartFrac = viewStartFrac;
    cachedPeakEndFrac = viewEndFrac;
    cachedPeakSamplePtr = loadedSample.get();
}

int64_t MpcSampleChopComponent::xToSample(int x) const
{
    if (loadedSample == nullptr || loadedSample->lengthInSamples <= 0 || waveformBounds.getWidth() <= 0)
        return 0;

    const double norm = juce::jlimit(0.0, 1.0, (double)(x - waveformBounds.getX()) / (double)waveformBounds.getWidth());
    const double frac = viewStartFrac + norm * (viewEndFrac - viewStartFrac);
    return juce::jlimit<int64_t>(0, loadedSample->lengthInSamples, (int64_t)std::llround(frac * (double)loadedSample->lengthInSamples));
}

float MpcSampleChopComponent::sampleToX(int64_t sampleIndex) const
{
    if (loadedSample == nullptr || loadedSample->lengthInSamples <= 0 || waveformBounds.getWidth() <= 0)
        return (float)waveformBounds.getX();

    const double frac = (double)sampleIndex / (double)loadedSample->lengthInSamples;
    const double span = juce::jmax(1e-6, viewEndFrac - viewStartFrac);
    const double norm = (frac - viewStartFrac) / span;
    return (float)waveformBounds.getX() + (float)(norm * (double)waveformBounds.getWidth());
}

int MpcSampleChopComponent::findSliceAtSample(int64_t sampleIndex) const
{
    for (int i = 0; i < (int)slices.size(); ++i)
    {
        if (sampleIndex >= slices[(size_t)i].startSample && sampleIndex <= slices[(size_t)i].endSample)
            return i;
    }
    return -1;
}

MpcSampleChopComponent::BoundaryHit MpcSampleChopComponent::hitTestSliceBoundary(juce::Point<int> pt) const
{
    if (loadedSample == nullptr || !waveformBounds.contains(pt))
        return {};

    constexpr float kHitRadiusPx = 6.0f;
    BoundaryHit best;
    float bestDist = kHitRadiusPx + 1.0f;

    for (int i = 0; i < (int)slices.size(); ++i)
    {
        const float sx = sampleToX(slices[(size_t)i].startSample);
        const float distStart = std::abs((float)pt.x - sx);
        if (distStart <= kHitRadiusPx && distStart < bestDist)
        {
            bestDist = distStart;
            best = { i, true };
        }

        const float ex = sampleToX(slices[(size_t)i].endSample);
        const float distEnd = std::abs((float)pt.x - ex);
        if (distEnd <= kHitRadiusPx && distEnd < bestDist)
        {
            bestDist = distEnd;
            best = { i, false };
        }
    }
    return best;
}

void MpcSampleChopComponent::mouseMove(const juce::MouseEvent& event)
{
    const auto hit = hitTestSliceBoundary(event.getPosition());
    if (hit.sliceIndex != hoveredBoundary.sliceIndex || hit.isStart != hoveredBoundary.isStart)
    {
        hoveredBoundary = hit;
        setMouseCursor(hit.sliceIndex >= 0 ? juce::MouseCursor::LeftRightResizeCursor : juce::MouseCursor::NormalCursor);
        repaint(waveformBounds);
    }
}

void MpcSampleChopComponent::mouseDown(const juce::MouseEvent& event)
{
    dismissTextEditorFocus();
    if (loadedSample == nullptr || !waveformBounds.contains(event.getPosition()))
        return;

    const int64_t clickSample = xToSample(event.x);
    const int clickedSlice = findSliceAtSample(clickSample);

    if (event.mods.isRightButtonDown())
    {
        showWaveformContextMenu(event.getScreenPosition(), clickSample, clickedSlice);
        return;
    }

    if (event.mods.isMiddleButtonDown() || event.mods.isAltDown())
    {
        draggingWaveformPan = true;
        panAnchorX = event.x;
        panAnchorStartFrac = viewStartFrac;
        return;
    }

    // Check slice boundary handle drag first
    const auto hit = hitTestSliceBoundary(event.getPosition());
    if (hit.sliceIndex >= 0)
    {
        draggedBoundary = hit;
        selectedSliceIndex = hit.sliceIndex;
        repaint(waveformBounds);
        return;
    }

    if (clickedSlice >= 0)
        auditionSlice(clickedSlice);
    else
        audioEngine.getMpcPadSampler().startChopPreview(loadedSample, clickSample, loadedSample->lengthInSamples, false, 0.92f);
}

void MpcSampleChopComponent::mouseDrag(const juce::MouseEvent& event)
{
    if (loadedSample == nullptr)
        return;

    if (draggingWaveformPan && waveformBounds.getWidth() > 0)
    {
        const double span = viewEndFrac - viewStartFrac;
        const double deltaFrac = -(double)(event.x - panAnchorX) / (double)waveformBounds.getWidth() * span;
        viewStartFrac = juce::jlimit(0.0, juce::jmax(0.0, 1.0 - span), panAnchorStartFrac + deltaFrac);
        viewEndFrac = juce::jlimit(span, 1.0, viewStartFrac + span);
        rebuildWaveformCache();
        repaint(waveformBounds);
        return;
    }

    if (draggedBoundary.sliceIndex >= 0)
    {
        const int64_t target = xToSample(event.x);
        const bool linkAdjacent = !event.mods.isShiftDown();
        mmg::MpcSampleChopper::moveSliceBoundary(slices,
                                                 draggedBoundary.sliceIndex,
                                                 draggedBoundary.isStart,
                                                 target,
                                                 loadedSample->lengthInSamples,
                                                 linkAdjacent,
                                                 &loadedSample->buffer,
                                                 zeroSnapEnabled);
        repaint(waveformBounds);
    }
}

void MpcSampleChopComponent::mouseUp(const juce::MouseEvent&)
{
    if (draggedBoundary.sliceIndex >= 0)
    {
        const int idx = draggedBoundary.sliceIndex;
        draggedBoundary = {};
        if (idx >= 0 && idx < (int)slices.size())
            auditionSlice(idx);
    }
    draggingWaveformPan = false;
}

void MpcSampleChopComponent::mouseDoubleClick(const juce::MouseEvent& event)
{
    if (loadedSample == nullptr || !waveformBounds.contains(event.getPosition()))
        return;

    const int64_t splitSample = xToSample(event.x);
    const int created = mmg::MpcSampleChopper::insertManualSplit(slices,
                                                                 splitSample,
                                                                 loadedSample->lengthInSamples,
                                                                 mmg::MpcPadSampler::numPads,
                                                                 &loadedSample->buffer,
                                                                 zeroSnapEnabled);
    if (created >= 0)
    {
        selectedSliceIndex = created;
        emitStatus("Inserted slice " + formatPadBadge(created) + " (" + juce::String((int)slices.size()) + " total)");
        auditionSlice(created);
    }
}

void MpcSampleChopComponent::mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel)
{
    if (loadedSample == nullptr || !waveformBounds.contains(event.getPosition()))
        return;

    const double span = viewEndFrac - viewStartFrac;
    if (event.mods.isShiftDown() || std::abs(wheel.deltaX) > std::abs(wheel.deltaY))
    {
        const double delta = (std::abs(wheel.deltaX) > 0.001f ? -wheel.deltaX : -wheel.deltaY) * span * 0.25;
        viewStartFrac = juce::jlimit(0.0, juce::jmax(0.0, 1.0 - span), viewStartFrac + delta);
        viewEndFrac = juce::jlimit(span, 1.0, viewStartFrac + span);
    }
    else
    {
        const double anchorNorm = juce::jlimit(0.0, 1.0, (double)(event.x - waveformBounds.getX()) / (double)juce::jmax(1, waveformBounds.getWidth()));
        const double anchorFrac = viewStartFrac + anchorNorm * span;
        const double factor = (wheel.deltaY > 0.0f) ? 0.78 : 1.28;
        const double nextSpan = juce::jlimit(0.015, 1.0, span * factor);
        viewStartFrac = juce::jlimit(0.0, juce::jmax(0.0, 1.0 - nextSpan), anchorFrac - anchorNorm * nextSpan);
        viewEndFrac = juce::jlimit(nextSpan, 1.0, viewStartFrac + nextSpan);
    }
    rebuildWaveformCache();
    repaint(waveformBounds);
}

void MpcSampleChopComponent::showWaveformContextMenu(juce::Point<int> screenPos, int64_t clickSample, int clickedSlice)
{
    juce::PopupMenu menu;
    menu.addItem(1, "Split Slice Here", (int)slices.size() < mmg::MpcPadSampler::numPads);
    if (clickedSlice >= 0)
    {
        menu.addItem(2, "Audition " + formatPadBadge(clickedSlice));
        menu.addItem(3, "Delete " + formatPadBadge(clickedSlice), slices.size() > 1);
    }
    menu.addSeparator();
    menu.addItem(4, "Snap All Boundaries to Zero-Crossings", !slices.empty());
    menu.addItem(5, "Clear All Slices (Single Region)", !slices.empty());

    juce::Component::SafePointer<MpcSampleChopComponent> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea({ screenPos.x, screenPos.y, 1, 1 }),
                       [safeThis, clickSample, clickedSlice](int chosen)
                       {
                           if (safeThis == nullptr || safeThis->loadedSample == nullptr || chosen <= 0)
                               return;

                           const int64_t len = safeThis->loadedSample->lengthInSamples;
                           if (chosen == 1)
                           {
                               const int created = mmg::MpcSampleChopper::insertManualSplit(
                                   safeThis->slices, clickSample, len, mmg::MpcPadSampler::numPads,
                                   &safeThis->loadedSample->buffer, safeThis->zeroSnapEnabled);
                               if (created >= 0)
                                   safeThis->auditionSlice(created);
                           }
                           else if (chosen == 2 && clickedSlice >= 0)
                           {
                               safeThis->auditionSlice(clickedSlice);
                           }
                           else if (chosen == 3 && clickedSlice >= 0 && clickedSlice < (int)safeThis->slices.size() && safeThis->slices.size() > 1)
                           {
                               if (clickedSlice > 0)
                                   safeThis->slices[(size_t)(clickedSlice - 1)].endSample = safeThis->slices[(size_t)clickedSlice].endSample;
                               safeThis->slices.erase(safeThis->slices.begin() + clickedSlice);
                               safeThis->selectedSliceIndex = juce::jlimit(0, (int)safeThis->slices.size() - 1, clickedSlice - 1);
                               safeThis->repaint();
                           }
                           else if (chosen == 4)
                           {
                               for (int i = 0; i < (int)safeThis->slices.size(); ++i)
                               {
                                   mmg::MpcSampleChopper::moveSliceBoundary(safeThis->slices, i, true,
                                       safeThis->slices[(size_t)i].startSample, len, true,
                                       &safeThis->loadedSample->buffer, true);
                               }
                               safeThis->emitStatus("Snapped all slice markers to zero-crossings");
                               safeThis->repaint();
                           }
                           else if (chosen == 5)
                           {
                               safeThis->slices.clear();
                               safeThis->slices.push_back({ 0, len });
                               safeThis->selectedSliceIndex = 0;
                               safeThis->repaint();
                           }
                       });
}

//==============================================================================
// Visibility, Styles & Responsive Layout
//==============================================================================

void MpcSampleChopComponent::updateControlVisibilityAndStyles()
{
    stylePillButton(tabAppButton, activeCaptureTab == CaptureTab::AppOrSystem, AppColours::mpcAccent);
    stylePillButton(tabResampleButton, activeCaptureTab == CaptureTab::MasterResample, AppColours::mpcAmber);
    stylePillButton(tabUrlButton, activeCaptureTab == CaptureTab::YouTubeUrl, AppColours::error);
    stylePillButton(threshAutoToggle, thresholdAutoStartEnabled, AppColours::mpcAmber);
    stylePillButton(zeroSnapToggle, zeroSnapEnabled, AppColours::mpcAccent);
    stylePillButton(autoRepitchToggle, autoRepitchEnabled, AppColours::mpcAmber);
    stylePillButton(applyPlayModeButton, applyPlayMode == mmg::MpcPadPlayMode::NoteOn, AppColours::mpcAccent);

    const auto capState = captureEngine.getState();
    const bool appActive = (capState == mmg::MpcCaptureState::ArmedWaitingForAudio
                         || capState == mmg::MpcCaptureState::RecordingLoopback);
    const bool masterActive = (capState == mmg::MpcCaptureState::RecordingMaster);
    const bool urlActive = (capState == mmg::MpcCaptureState::DownloadingUrl);

    appRecordButton.setButtonText(appActive ? "Stop" : (thresholdAutoStartEnabled ? "Arm" : "Rec"));
    stylePillButton(appRecordButton, appActive, AppColours::error);

    resampleButton.setButtonText(masterActive ? "Stop" : "Resample");
    stylePillButton(resampleButton, masterActive, AppColours::error);

    urlGrabButton.setButtonText(urlActive ? "Cancel" : "Grab");
    stylePillButton(urlGrabButton, urlActive, urlActive ? AppColours::error : AppColours::mpcAccent);

    const bool lazyActive = lazyChopSession.isActive();
    lazyStartButton.setButtonText(lazyActive ? "Stop Lazy" : "Start Lazy");
    stylePillButton(lazyStartButton, lazyActive, AppColours::error);
    lazyTapButton.setEnabled(lazyActive);
    lazyUndoButton.setEnabled(lazyChopSession.getNumDroppedSlices() > 0);

    const bool playingPreview = audioEngine.getMpcPadSampler().isChopPreviewPlaying();
    playPreviewButton.setButtonText(playingPreview ? "Stop" : "Play");
    stylePillButton(playPreviewButton, playingPreview, AppColours::success);

    // Capture tab visibility
    const bool showApp = (activeCaptureTab == CaptureTab::AppOrSystem);
    const bool showRes = (activeCaptureTab == CaptureTab::MasterResample);
    const bool showUrl = (activeCaptureTab == CaptureTab::YouTubeUrl);

    appSourceCombo.setVisible(showApp);
    refreshAppsButton.setVisible(showApp);
    threshAutoToggle.setVisible(showApp);
    appRecordButton.setVisible(showApp);

    resampleBarsCombo.setVisible(showRes);
    resampleButton.setVisible(showRes);

    urlEditor.setVisible(showUrl);
    urlStartEditor.setVisible(showUrl);
    urlDurationCombo.setVisible(showUrl);
    urlGrabButton.setVisible(showUrl);

    // Chop mode controls visibility
    const bool isThresh = (activeChopMode == ChopMode::Threshold);
    const bool isRegions = (activeChopMode == ChopMode::Regions);
    const bool isBpm = (activeChopMode == ChopMode::BpmGrid);
    const bool isLazy = (activeChopMode == ChopMode::LazyChop);

    thresholdSensSlider.setVisible(isThresh);
    minSliceMsCombo.setVisible(isThresh);
    regionCountCombo.setVisible(isRegions);
    sampleBpmSlider.setVisible(isBpm);
    beatsPerSliceCombo.setVisible(isBpm);
    autoRepitchToggle.setVisible(isBpm);
    sliceNowButton.setVisible(!isLazy);

    lazyStartButton.setVisible(isLazy);
    lazyTapButton.setVisible(isLazy);
    lazyUndoButton.setVisible(isLazy);

    const bool hasSample = (loadedSample != nullptr && loadedSample->lengthInSamples > 1);
    playPreviewButton.setEnabled(hasSample);
    applyToPadsButton.setEnabled(hasSample);
    applyToNewTrackButton.setEnabled(hasSample);
    saveKitButton.setEnabled(hasSample);
}

void MpcSampleChopComponent::resized()
{
    auto area = getLocalBounds().reduced(6, 5);
    const bool wide = area.getWidth() >= 560;

    // Row 1: Top bar (Load Audio | Capture Source Tabs | Pop Out / Dock)
    auto topRow = area.removeFromTop(22);
    loadFileButton.setBounds(topRow.removeFromLeft(wide ? 92 : 72));
    topRow.removeFromLeft(4);
    popOutButton.setBounds(topRow.removeFromRight(wide ? 68 : 54));
    topRow.removeFromRight(4);

    const int tabW = juce::jmax(44, (topRow.getWidth() - 6) / 3);
    tabAppButton.setBounds(topRow.removeFromLeft(tabW));
    topRow.removeFromLeft(3);
    tabResampleButton.setBounds(topRow.removeFromLeft(tabW));
    topRow.removeFromLeft(3);
    tabUrlButton.setBounds(topRow);
    area.removeFromTop(4);

    // Row 2: Active Live Capture Strip (App/Sys Loopback | Master Resample | YouTube URL)
    const int capH = (activeCaptureTab == CaptureTab::YouTubeUrl && !wide) ? 46 : 24;
    captureStripBounds = area.removeFromTop(capH);
    auto capInner = captureStripBounds.reduced(4, 2);
    meterBounds = {};

    if (activeCaptureTab == CaptureTab::AppOrSystem)
    {
        appRecordButton.setBounds(capInner.removeFromRight(wide ? 64 : 46));
        capInner.removeFromRight(3);
        threshAutoToggle.setBounds(capInner.removeFromRight(wide ? 50 : 38));
        capInner.removeFromRight(3);
        refreshAppsButton.setBounds(capInner.removeFromRight(wide ? 48 : 36));
        capInner.removeFromRight(4);
        if (wide)
        {
            meterBounds = capInner.removeFromRight(84).reduced(0, 3);
            capInner.removeFromRight(6);
        }
        appSourceCombo.setBounds(capInner);
    }
    else if (activeCaptureTab == CaptureTab::MasterResample)
    {
        resampleButton.setBounds(capInner.removeFromRight(wide ? 86 : 68));
        capInner.removeFromRight(4);
        resampleBarsCombo.setBounds(capInner.removeFromLeft(wide ? 110 : 88));
        capInner.removeFromLeft(6);
        meterBounds = capInner.reduced(0, 3);
    }
    else // YouTube URL
    {
        if (wide)
        {
            urlGrabButton.setBounds(capInner.removeFromRight(64));
            capInner.removeFromRight(4);
            urlDurationCombo.setBounds(capInner.removeFromRight(62));
            capInner.removeFromRight(4);
            urlStartEditor.setBounds(capInner.removeFromRight(52));
            capInner.removeFromRight(4);
            urlEditor.setBounds(capInner);
        }
        else
        {
            auto r1 = capInner.removeFromTop(20);
            urlEditor.setBounds(r1);
            capInner.removeFromTop(2);
            auto r2 = capInner;
            urlGrabButton.setBounds(r2.removeFromRight(54));
            r2.removeFromRight(3);
            urlDurationCombo.setBounds(r2.removeFromRight(56));
            r2.removeFromRight(3);
            urlStartEditor.setBounds(r2.removeFromLeft(52));
        }
    }
    area.removeFromTop(4);

    // Bottom rows (reserved before giving remaining space to waveform canvas)
    // Status line at very bottom (16px)
    area.removeFromBottom(16);
    area.removeFromBottom(3);

    // Apply row (24px wide, or 2 compact rows when docked narrow so Apply / +Sample Trk / Save Kit never clip)
    if (wide)
    {
        auto applyRow = area.removeFromBottom(24);
        applyChokeCombo.setBounds(applyRow.removeFromLeft(94));
        applyRow.removeFromLeft(4);
        applyPlayModeButton.setBounds(applyRow.removeFromLeft(52));
        applyRow.removeFromLeft(4);
        saveKitButton.setBounds(applyRow.removeFromRight(68));
        applyRow.removeFromRight(4);
        applyToNewTrackButton.setBounds(applyRow.removeFromRight(98));
        applyRow.removeFromRight(4);
        applyToPadsButton.setBounds(applyRow);
    }
    else
    {
        auto applyRow2 = area.removeFromBottom(22);
        area.removeFromBottom(3);
        auto applyRow1 = area.removeFromBottom(22);

        applyChokeCombo.setBounds(applyRow1.removeFromLeft(88));
        applyRow1.removeFromLeft(4);
        applyPlayModeButton.setBounds(applyRow1.removeFromLeft(50));
        applyRow1.removeFromLeft(4);
        applyToPadsButton.setBounds(applyRow1);

        const int halfW = (applyRow2.getWidth() - 4) / 2;
        applyToNewTrackButton.setBounds(applyRow2.removeFromLeft(halfW));
        applyRow2.removeFromLeft(4);
        saveKitButton.setBounds(applyRow2);
    }
    area.removeFromBottom(4);

    // Chop mode controls row (22px, or 2 rows when narrow + BPM Grid)
    const bool splitChopRow = !wide && (activeChopMode == ChopMode::BpmGrid || activeChopMode == ChopMode::Threshold);
    auto chopArea = area.removeFromBottom(splitChopRow ? 46 : 22);
    if (splitChopRow)
    {
        auto cr1 = chopArea.removeFromTop(21);
        chopArea.removeFromTop(4);
        auto cr2 = chopArea;

        chopModeCombo.setBounds(cr1.removeFromLeft(94));
        cr1.removeFromLeft(4);
        sliceNowButton.setBounds(cr1.removeFromRight(48));
        cr1.removeFromRight(4);
        if (activeChopMode == ChopMode::Threshold)
        {
            minSliceMsCombo.setBounds(cr1);
            thresholdSensSlider.setBounds(cr2);
        }
        else if (activeChopMode == ChopMode::BpmGrid)
        {
            beatsPerSliceCombo.setBounds(cr1.removeFromLeft(juce::jmax(58, cr1.getWidth() - 56)));
            cr1.removeFromLeft(3);
            autoRepitchToggle.setBounds(cr1);
            sampleBpmSlider.setBounds(cr2);
        }
    }
    else
    {
        chopModeCombo.setBounds(chopArea.removeFromLeft(wide ? 104 : 86));
        chopArea.removeFromLeft(4);

        if (activeChopMode == ChopMode::Threshold)
        {
            sliceNowButton.setBounds(chopArea.removeFromRight(52));
            chopArea.removeFromRight(4);
            minSliceMsCombo.setBounds(chopArea.removeFromRight(68));
            chopArea.removeFromRight(4);
            thresholdSensSlider.setBounds(chopArea);
        }
        else if (activeChopMode == ChopMode::Regions)
        {
            sliceNowButton.setBounds(chopArea.removeFromRight(56));
            chopArea.removeFromRight(4);
            regionCountCombo.setBounds(chopArea);
        }
        else if (activeChopMode == ChopMode::BpmGrid)
        {
            sliceNowButton.setBounds(chopArea.removeFromRight(52));
            chopArea.removeFromRight(4);
            autoRepitchToggle.setBounds(chopArea.removeFromRight(62));
            chopArea.removeFromRight(4);
            beatsPerSliceCombo.setBounds(chopArea.removeFromRight(76));
            chopArea.removeFromRight(4);
            sampleBpmSlider.setBounds(chopArea);
        }
        else // Lazy Chop
        {
            const int uW = wide ? 64 : 46;
            lazyUndoButton.setBounds(chopArea.removeFromRight(uW));
            chopArea.removeFromRight(4);
            const int half = (chopArea.getWidth() - 4) / 2;
            lazyStartButton.setBounds(chopArea.removeFromLeft(half));
            chopArea.removeFromLeft(4);
            lazyTapButton.setBounds(chopArea);
        }
    }
    area.removeFromBottom(4);

    // Waveform transport & zoom bar (20px)
    auto waveBar = area.removeFromBottom(20);
    playPreviewButton.setBounds(waveBar.removeFromLeft(50));
    waveBar.removeFromLeft(4);
    zeroSnapToggle.setBounds(waveBar.removeFromLeft(52));
    zoomFitButton.setBounds(waveBar.removeFromRight(32));
    waveBar.removeFromRight(2);
    zoomOutButton.setBounds(waveBar.removeFromRight(24));
    waveBar.removeFromRight(2);
    zoomInButton.setBounds(waveBar.removeFromRight(24));
    area.removeFromBottom(4);

    // Remaining vertical space -> Waveform Canvas (never overflow into lower toolbars)
    waveformBounds = area.withHeight(juce::jmax(0, area.getHeight()));
    rebuildWaveformCache();
}

//==============================================================================
void MpcSampleChopComponent::paint(juce::Graphics& g)
{
    g.fillAll(AppColours::surfaceSunken);

    // Capture strip background
    g.setColour(AppColours::mpcControlBg);
    g.fillRoundedRectangle(captureStripBounds.toFloat(), 4.0f);
    const bool recording = captureEngine.isBusy();
    g.setColour(recording ? AppColours::error.withAlpha(0.75f) : AppColours::borderSubtle);
    g.drawRoundedRectangle(captureStripBounds.toFloat(), 4.0f, 1.0f);

    // Live input level meter inside capture strip (wide / Resample dedicated bar, or slim bottom strip in narrow docked mode)
    const float peak = juce::jlimit(0.0f, 1.0f, captureEngine.getInputPeakLevel());
    if (!meterBounds.isEmpty())
    {
        g.setColour(AppColours::surfaceSunken);
        g.fillRoundedRectangle(meterBounds.toFloat(), 3.0f);
        if (peak > 0.002f)
        {
            const float fillW = (float)meterBounds.getWidth() * std::sqrt(peak);
            const auto fillCol = (peak > 0.92f) ? AppColours::error : (peak > 0.65f ? AppColours::mpcAmber : AppColours::mpcAccent);
            g.setColour(fillCol);
            g.fillRoundedRectangle((float)meterBounds.getX(), (float)meterBounds.getY(), fillW, (float)meterBounds.getHeight(), 3.0f);
        }
        g.setColour(AppColours::borderSubtle);
        g.drawRoundedRectangle(meterBounds.toFloat(), 3.0f, 1.0f);
    }
    else if (recording && peak > 0.002f && captureStripBounds.getWidth() > 16)
    {
        auto slimBar = captureStripBounds.reduced(4, 1).removeFromBottom(3).toFloat();
        const float fillW = slimBar.getWidth() * std::sqrt(peak);
        const auto fillCol = (peak > 0.92f) ? AppColours::error : (peak > 0.65f ? AppColours::mpcAmber : AppColours::mpcAccent);
        g.setColour(fillCol);
        g.fillRoundedRectangle(slimBar.getX(), slimBar.getY(), fillW, slimBar.getHeight(), 1.5f);
    }

    // Waveform canvas background
    const auto wfF = waveformBounds.toFloat();
    g.setColour(juce::Colour(0xFF121319));
    g.fillRoundedRectangle(wfF, 5.0f);

    // Center zero line
    const float midY = wfF.getCentreY();
    g.setColour(AppColours::borderSubtle.withAlpha(0.55f));
    g.drawHorizontalLine((int)std::round(midY), wfF.getX() + 1.0f, wfF.getRight() - 1.0f);

    if (loadedSample != nullptr && loadedSample->lengthInSamples > 0)
    {
        g.saveState();
        g.reduceClipRegion(waveformBounds.reduced(1));

        // 1. Slice regions + numbered pad badges
        for (int i = 0; i < (int)slices.size(); ++i)
        {
            const auto& sl = slices[(size_t)i];
            const float x0 = sampleToX(sl.startSample);
            const float x1 = sampleToX(sl.endSample);
            if (x1 < wfF.getX() || x0 > wfF.getRight())
                continue;

            const auto col = getSliceRegionColour(i);
            const bool isSel = (i == selectedSliceIndex);
            const float rx0 = juce::jmax(wfF.getX(), x0);
            const float rx1 = juce::jmin(wfF.getRight(), x1);
            if (rx1 > rx0)
            {
                g.setColour(col.withAlpha(isSel ? 0.22f : 0.09f));
                g.fillRect(rx0, wfF.getY(), rx1 - rx0, wfF.getHeight());
            }

            // Pad badge pill along top of slice
            if (x0 >= wfF.getX() - 2.0f && x0 < wfF.getRight() - 16.0f && (x1 - x0) >= 16.0f)
            {
                juce::Rectangle<float> badge(x0 + 2.0f, wfF.getY() + 2.0f, 24.0f, 13.0f);
                g.setColour(col.withAlpha(isSel ? 0.92f : 0.65f));
                g.fillRoundedRectangle(badge, 3.0f);
                g.setColour(juce::Colour(0xFF0E1014));
                g.setFont(juce::Font(juce::FontOptions(8.5f, juce::Font::bold)));
                g.drawText(formatPadBadge(i), badge, juce::Justification::centred, false);
            }
        }

        // 2. Waveform peaks
        rebuildWaveformCache();
        const float halfH = (wfF.getHeight() - 16.0f) * 0.48f;
        const float waveMidY = wfF.getY() + 14.0f + (wfF.getHeight() - 14.0f) * 0.5f;
        g.setColour(AppColours::mpcAccentStrong.withAlpha(0.86f));
        const int w = juce::jmin(waveformBounds.getWidth(), (int)peakMinCache.size());
        for (int px = 0; px < w; ++px)
        {
            const float yTop = waveMidY - peakMaxCache[(size_t)px] * halfH;
            const float yBot = waveMidY - peakMinCache[(size_t)px] * halfH;
            const float h = juce::jmax(1.0f, yBot - yTop);
            g.fillRect((float)(waveformBounds.getX() + px), yTop, 1.0f, h);
        }

        // 3. Slice boundary vertical handles
        for (int i = 0; i < (int)slices.size(); ++i)
        {
            const auto& sl = slices[(size_t)i];
            const auto col = getSliceRegionColour(i);
            const float sx = sampleToX(sl.startSample);
            if (sx >= wfF.getX() && sx <= wfF.getRight())
            {
                const bool hot = (draggedBoundary.sliceIndex == i && draggedBoundary.isStart)
                              || (hoveredBoundary.sliceIndex == i && hoveredBoundary.isStart);
                g.setColour(hot ? juce::Colours::white : col.withAlpha(0.92f));
                g.drawLine(sx, wfF.getY(), sx, wfF.getBottom(), hot ? 2.2f : 1.3f);
            }

            const bool drawIndependentEnd = (i == (int)slices.size() - 1)
                                         || (sl.endSample != slices[(size_t)(i + 1)].startSample);
            if (drawIndependentEnd)
            {
                const float ex = sampleToX(sl.endSample);
                if (ex >= wfF.getX() && ex <= wfF.getRight())
                {
                    const bool hot = (draggedBoundary.sliceIndex == i && !draggedBoundary.isStart)
                                  || (hoveredBoundary.sliceIndex == i && !hoveredBoundary.isStart);
                    g.setColour(hot ? juce::Colours::white : col.withAlpha(0.75f));
                    g.drawLine(ex, wfF.getY(), ex, wfF.getBottom(), hot ? 2.2f : 1.2f);
                }
            }
        }

        // 4. Live Playhead during audition or Lazy Chop
        auto& sampler = audioEngine.getMpcPadSampler();
        if (sampler.isChopPreviewPlaying())
        {
            const int64_t pos = sampler.getChopPreviewSamplePosition();
            const float px = sampleToX(pos);
            if (px >= wfF.getX() && px <= wfF.getRight())
            {
                g.setColour(lazyChopSession.isActive() ? AppColours::mpcAmber : juce::Colours::white);
                g.drawLine(px, wfF.getY(), px, wfF.getBottom(), 2.0f);
            }
        }

        // Sample metadata overlay bottom-right of waveform
        const double totalSec = (double)loadedSample->lengthInSamples / juce::jmax(1.0, loadedSample->sampleRate);
        const juce::String meta = loadedSample->sampleName + " · " + formatDurationSec(totalSec)
                                + " · " + juce::String((int)slices.size()) + " slices";
        auto metaBox = waveformBounds.reduced(6, 4).removeFromBottom(14);
        g.setColour(AppColours::textSecondary.withAlpha(0.85f));
        g.setFont(juce::Font(juce::FontOptions(9.5f)));
        g.drawText(meta, metaBox, juce::Justification::centredRight, true);

        g.restoreState();
    }
    else
    {
        // Empty waveform prompt
        g.setColour(AppColours::textSecondary);
        g.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
        g.drawText("Drop Audio Here · Sample YouTube / Spotify · or Resample Master",
                   waveformBounds.reduced(12).translated(0, -8),
                   juce::Justification::centred, true);
        g.setColour(AppColours::textDisabled);
        g.setFont(juce::Font(juce::FontOptions(9.8f)));
        g.drawText("Pick Chrome/Spotify in App/Sys -> Arm -> hit Play, or paste a YouTube URL",
                   waveformBounds.reduced(12).translated(0, 10),
                   juce::Justification::centred, true);
    }

    // Live Recording overlay badge on waveform
    if (recording)
    {
        const auto capState = captureEngine.getState();
        juce::String badgeText;
        if (capState == mmg::MpcCaptureState::ArmedWaitingForAudio)
            badgeText = "ARMED — waiting for audio...";
        else if (capState == mmg::MpcCaptureState::DownloadingUrl)
            badgeText = "DOWNLOADING URL AUDIO...";
        else
        {
            badgeText = "REC " + formatDurationSec(captureEngine.getCapturedSeconds());
            if (captureEngine.getTargetSeconds() > 0.0)
                badgeText += " / " + formatDurationSec(captureEngine.getTargetSeconds());
        }

        auto pill = waveformBounds.reduced(8, 6).removeFromTop(20).removeFromRight(190);
        g.setColour(AppColours::error.withAlpha(0.88f));
        g.fillRoundedRectangle(pill.toFloat(), 4.0f);
        g.setColour(juce::Colours::white);
        g.setFont(juce::Font(juce::FontOptions(9.5f, juce::Font::bold)));
        g.drawText(badgeText, pill, juce::Justification::centred, false);
    }

    // Waveform border (highlight on drag-over or Lazy Chop live)
    juce::Colour borderCol = AppColours::border;
    if (isFileDragOver)
        borderCol = AppColours::mpcAccentStrong;
    else if (lazyChopSession.isActive())
        borderCol = AppColours::mpcAmber;
    g.setColour(borderCol);
    g.drawRoundedRectangle(wfF, 5.0f, (isFileDragOver || lazyChopSession.isActive()) ? 1.8f : 1.0f);

    // Bottom status bar
    auto statusArea = getLocalBounds().reduced(6, 4).removeFromBottom(14);
    g.setColour(AppColours::textSecondary);
    g.setFont(juce::Font(juce::FontOptions(9.5f)));
    g.drawText(captureEngine.isBusy() ? captureEngine.getStatusText() : statusText,
               statusArea,
               juce::Justification::centredLeft,
               true);
}
