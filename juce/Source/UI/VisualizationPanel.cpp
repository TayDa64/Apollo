/*
  ==============================================================================

    VisualizationPanel.cpp
    
    Implementation of the tabbed visualization panel.
    Phase 6: Piano Roll Visualization
    Phase 7: Waveform & Spectrum Visualization

  ==============================================================================
*/

#include "VisualizationPanel.h"
#include "ExpansionBrowserPanel.h"
#include "Theme/ColourScheme.h"
#include "Theme/LayoutConstants.h"

namespace
{
void drawGenerationBadge(juce::Graphics& g,
                         juce::Rectangle<int>& badgeArea,
                         const juce::String& text,
                         juce::Colour accent)
{
    if (text.isEmpty() || badgeArea.getWidth() < Layout::badgeMinWidth)
        return;

    auto badgeFont = juce::Font(Layout::fontSizeXS, juce::Font::bold);
    const int desiredWidth = juce::roundToInt((float)text.length() * Layout::fontSizeXS * 0.62f)
                             + Layout::badgePaddingX * 2;
    const int badgeWidth = juce::jlimit(Layout::badgeMinWidth, badgeArea.getWidth(), desiredWidth);
    auto badgeBounds = badgeArea.removeFromRight(badgeWidth).withHeight(Layout::badgeHeight);
    badgeArea.removeFromRight(Layout::componentGapSM);

    g.setColour(accent.withAlpha(0.18f));
    g.fillRoundedRectangle(badgeBounds.toFloat(), Layout::borderRadiusSM);
    g.setColour(accent.withAlpha(0.72f));
    g.drawRoundedRectangle(badgeBounds.toFloat(), Layout::borderRadiusSM, 1.0f);
    g.setColour(AppColours::textPrimary);
    g.setFont(badgeFont);
    g.drawText(text, badgeBounds.reduced(Layout::paddingSM, 0), juce::Justification::centred, true);
}

int resolveAudioChannelForProjectTrack(const Project::ProjectState& projectState, int projectTrackIndex)
{
    if (projectTrackIndex < 0)
        return projectTrackIndex;

    auto trackNode = projectState.findTrackNode(projectTrackIndex);
    if (Project::ProjectState::isAudioTrack(trackNode))
        return -1;
    if (trackNode.isValid() && trackNode.hasProperty(Project::IDs::midiChannel))
        return (int)trackNode.getProperty(Project::IDs::midiChannel);

    return projectTrackIndex;
}

std::array<float, UI::ApolloSynthInspector::kNumMacros> synthMacrosToArray(const mmg::SynthMacroParams& p)
{
    return { p.tone, p.resonance, p.drive, p.attack, p.release, p.glide, p.breath, p.space };
}

mmg::SynthMacroParams arrayToSynthMacros(const std::array<float, UI::ApolloSynthInspector::kNumMacros>& a)
{
    mmg::SynthMacroParams p;
    p.tone      = a[0];
    p.resonance = a[1];
    p.drive     = a[2];
    p.attack    = a[3];
    p.release   = a[4];
    p.glide     = a[5];
    p.breath    = a[6];
    p.space     = a[7];
    return p;
}

std::optional<std::array<float, UI::ApolloSynthInspector::kNumMacros>> parseAiBaselineMacrosJson(
    const juce::String& baselineJson,
    const std::array<float, UI::ApolloSynthInspector::kNumMacros>& fallbackDefaults)
{
    if (baselineJson.trim().isEmpty())
        return std::nullopt;

    const auto parsed = juce::JSON::parse(baselineJson);
    auto* obj = parsed.getDynamicObject();
    if (obj == nullptr)
        return std::nullopt;

    static constexpr const char* kMacroKeys[UI::ApolloSynthInspector::kNumMacros] = {
        "tone", "resonance", "drive", "attack", "release", "glide", "breath", "space"
    };

    auto baseline = fallbackDefaults;
    bool foundAny = false;
    for (int i = 0; i < UI::ApolloSynthInspector::kNumMacros; ++i)
    {
        if (obj->hasProperty(kMacroKeys[i]))
        {
            const float val = static_cast<float>(static_cast<double>(obj->getProperty(kMacroKeys[i])));
            if (std::isfinite(val))
            {
                baseline[static_cast<size_t>(i)] = juce::jlimit(0.0f, 1.0f, val);
                foundAny = true;
            }
        }
    }
    return foundAny ? std::optional<std::array<float, UI::ApolloSynthInspector::kNumMacros>>(baseline)
                    : std::nullopt;
}

bool resolveBasicSynthParam(const juce::String& paramKey,
                            mmg::AudioEngine::DefaultSynthParam& outEngineParam,
                            juce::Identifier& outProjectId)
{
    if (paramKey == "defaultSynthAttack")
    {
        outEngineParam = mmg::AudioEngine::DefaultSynthParam::AttackSeconds;
        outProjectId = Project::IDs::defaultSynthAttack;
        return true;
    }
    if (paramKey == "defaultSynthDecay")
    {
        outEngineParam = mmg::AudioEngine::DefaultSynthParam::DecaySeconds;
        outProjectId = Project::IDs::defaultSynthDecay;
        return true;
    }
    if (paramKey == "defaultSynthSustain")
    {
        outEngineParam = mmg::AudioEngine::DefaultSynthParam::SustainLevel;
        outProjectId = Project::IDs::defaultSynthSustain;
        return true;
    }
    if (paramKey == "defaultSynthRelease")
    {
        outEngineParam = mmg::AudioEngine::DefaultSynthParam::ReleaseSeconds;
        outProjectId = Project::IDs::defaultSynthRelease;
        return true;
    }
    if (paramKey == "defaultSynthCutoff")
    {
        outEngineParam = mmg::AudioEngine::DefaultSynthParam::CutoffHz;
        outProjectId = Project::IDs::defaultSynthCutoff;
        return true;
    }
    if (paramKey == "defaultSynthLfoRate")
    {
        outEngineParam = mmg::AudioEngine::DefaultSynthParam::LfoRateHz;
        outProjectId = Project::IDs::defaultSynthLfoRate;
        return true;
    }
    if (paramKey == "defaultSynthLfoDepth")
    {
        outEngineParam = mmg::AudioEngine::DefaultSynthParam::LfoDepth;
        outProjectId = Project::IDs::defaultSynthLfoDepth;
        return true;
    }
    return false;
}

bool isDefaultSynthTrackProperty(const juce::Identifier& property)
{
    return property == Project::IDs::defaultSynthWaveform
        || property == Project::IDs::defaultSynthAttack
        || property == Project::IDs::defaultSynthDecay
        || property == Project::IDs::defaultSynthSustain
        || property == Project::IDs::defaultSynthRelease
        || property == Project::IDs::defaultSynthCutoff
        || property == Project::IDs::defaultSynthLfoRate
        || property == Project::IDs::defaultSynthLfoDepth;
}

void overlayDeepParamsJsonIntoUiMaps(
    const juce::String& deepJson,
    std::unordered_map<std::string, float>& ioDeepVals,
    std::array<mmg::DrumCategoryOverride, mmg::ApolloAnalogSynth::kNumDrumCategories>& ioDrums)
{
    const auto trimmed = deepJson.trim();
    if (trimmed.isEmpty())
        return;

    const auto parsed = juce::JSON::parse(trimmed);
    auto* root = parsed.getDynamicObject();
    if (root == nullptr)
        return;

    if (auto* paramsObj = root->getProperty("params").getDynamicObject())
    {
        for (const auto& kv : paramsObj->getProperties())
        {
            const auto paramOpt = mmg::ApolloAnalogSynth::findDeepParamByKey(kv.name.toString());
            if (!paramOpt.has_value())
                continue;
            const float v = static_cast<float>(static_cast<double>(kv.value));
            if (std::isfinite(v))
            {
                if (const char* canonKey = mmg::ApolloAnalogSynth::getDeepParamKey(*paramOpt))
                    ioDeepVals[canonKey] = v;
            }
        }
    }

    if (auto* drumsObj = root->getProperty("drums").getDynamicObject())
    {
        for (int c = 0; c < mmg::ApolloAnalogSynth::kNumDrumCategories; ++c)
        {
            const char* catKey = mmg::ApolloAnalogSynth::getDrumCategoryKey(static_cast<mmg::DrumSynthCategory>(c));
            if (catKey == nullptr || !drumsObj->hasProperty(catKey))
                continue;
            auto* catObj = drumsObj->getProperty(catKey).getDynamicObject();
            if (catObj == nullptr)
                continue;

            auto& ov = ioDrums[static_cast<size_t>(c)];
            if (catObj->hasProperty("model"))      ov.model      = static_cast<int>(catObj->getProperty("model"));
            if (catObj->hasProperty("tuneSemi"))   ov.tuneSemi   = static_cast<float>(static_cast<double>(catObj->getProperty("tuneSemi")));
            if (catObj->hasProperty("decayScale")) ov.decayScale = static_cast<float>(static_cast<double>(catObj->getProperty("decayScale")));
            if (catObj->hasProperty("snapAmt"))    ov.snapAmt    = static_cast<float>(static_cast<double>(catObj->getProperty("snapAmt")));
            if (catObj->hasProperty("toneOffset")) ov.toneOffset = static_cast<float>(static_cast<double>(catObj->getProperty("toneOffset")));
            if (catObj->hasProperty("levelDb"))    ov.levelDb    = static_cast<float>(static_cast<double>(catObj->getProperty("levelDb")));
            if (catObj->hasProperty("pan"))        ov.pan        = static_cast<float>(static_cast<double>(catObj->getProperty("pan")));
        }
    }
}
}

//==============================================================================
VisualizationPanel::VisualizationPanel(AppState& state, mmg::AudioEngine& engine)
    : appState(state),
      audioEngine(engine)
{
    DBG("VisualizationPanel constructor - Phase 7 with Waveform & Spectrum");
    
    // Create arrangement view (DAW-style multi-track view)
    arrangementView = std::make_unique<UI::ArrangementView>(audioEngine);
    arrangementView->setProjectState(&appState.getProjectState());
    arrangementView->setBPM(appState.getBPM());
    arrangementView->addListener(this);  // Listen for Piano Roll requests from track expand
    arrangementView->onPlaybackModeToggled = [this](bool isLiveMix) {
        if (onPlaybackModeToggled)
            onPlaybackModeToggled(isLiveMix);
    };
    arrangementView->onTrackTakePillClicked = [this](int trackIndex, int oneBasedTakeNumber) {
        if (onTrackTakePillClicked)
            onTrackTakePillClicked(trackIndex, oneBasedTakeNumber);
    };
    arrangementView->onTrackOpenPluginEditorRequested = [this](int trackIndex) {
        if (onTrackOpenPluginEditorRequested)
            onTrackOpenPluginEditorRequested(trackIndex);
    };
    arrangementView->onTrackOpenSynthInspectorRequested = [this](int trackIndex) {
        openSynthInspectorForTrack(trackIndex);
    };
    addAndMakeVisible(*arrangementView);
    
    // Create piano roll
    pianoRoll = std::make_unique<PianoRollComponent>(audioEngine);
    pianoRoll->addListener(this);
    pianoRoll->setBPM(appState.getBPM());
    pianoRoll->setProjectState(&appState.getProjectState()); // Connect to project state
    addChildComponent(*pianoRoll);  // Hidden by default, Arrange tab is first

    // Create togglable Akai MPC 16-Pad Deck (docks cleanly inside Piano Roll tab)
    mpcPadDeck = std::make_unique<MpcPadDeckComponent>(audioEngine, &appState.getProjectState());
    mpcPadDeck->addListener(this);
    if (auto* chopEditor = mpcPadDeck->getChopEditor())
    {
        chopEditor->onRequestBrowserSync = [this]() {
            if (studioBrowser == nullptr || mpcPadDeck == nullptr)
                return;
            auto* chop = mpcPadDeck->getChopEditor();
            if (chop == nullptr)
                return;
            const auto sel = studioBrowser->resolveCurrentSamplerSelection();
            if (sel.url.isEmpty())
            {
                const juce::String msg = "No active Studio Browser URL to sync";
                infoLabel.setText(msg, juce::dontSendNotification);
                listeners.call([&msg](Listener& l) { l.statusMessageRequested(msg, false); });
                return;
            }
            chop->prefillYouTubeSection(sel.url, sel.startSeconds, sel.durationSeconds, sel.videoDurationSeconds);
            const double clampedStart = (std::isfinite(sel.startSeconds) && sel.startSeconds > 0.0) ? sel.startSeconds : 0.0;
            const double resolvedDur = chop->getYouTubeDurationSeconds();
            const juce::String msg = "Synced Sampler from Browser -> "
                + mmg::MpcSampleCaptureEngine::formatTimestamp(clampedStart)
                + " - "
                + mmg::MpcSampleCaptureEngine::formatTimestamp(clampedStart + resolvedDur);
            infoLabel.setText(msg, juce::dontSendNotification);
            listeners.call([&msg](Listener& l) { l.statusMessageRequested(msg, false); });
        };
    }
    addChildComponent(*mpcPadDeck);
    
    // Create waveform visualizer
    waveform = std::make_unique<WaveformComponent>();
    waveform->setDisplayMode(WaveformComponent::DisplayMode::Filled);
    addChildComponent(*waveform);
    
    // Create Tonal Balance Control 3-inspired Spectrum & Corrective EQ suite
    spectrum = std::make_unique<SpectrumComponent>();
    spectrum->setDisplayMode(SpectrumComponent::DisplayMode::Glow);
    spectrum->setFrequencyScale(SpectrumComponent::FrequencyScale::Logarithmic);
    spectrum->setEQProcessor(&audioEngine.getTonalBalanceEQ());
    spectrum->setPopOutCallback([this]() {
        listeners.call(&Listener::spectrumPopOutRequested);
    });
    addChildComponent(*spectrum);

    spectrumPoppedOutLabel.setFont(juce::Font(13.0f));
    spectrumPoppedOutLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    spectrumPoppedOutLabel.setJustificationType(juce::Justification::centred);
    addChildComponent(spectrumPoppedOutLabel);
    
    // Create recent files panel
    recentFiles = std::make_unique<RecentFilesPanel>(appState, audioEngine);
    recentFiles->addListener(this);
    addChildComponent(*recentFiles);

    // Create strictly lazy Studio Browser & Sandbox Host (0 WebView2 instances at startup)
    studioBrowser = std::make_unique<StudioBrowserComponent>();
    studioBrowser->onPopOutRequested = [this]() {
        listeners.call(&Listener::browserPopOutRequested);
    };
    studioBrowser->onSendSelectionToSamplerRequested = [this](const StudioBrowserComponent::SamplerCaptureSelection& sel) {
        sendSelectionToSampler(sel);
    };
    // Leave legacy studioBrowser->onSendToSamplerRequested unbound so MainComponent::browserSendToSamplerRequested
    // does not double-prefill and clobber the explicit Start/End selection resolved by StudioBrowserComponent.
    studioBrowser->onAnalyzeUrlRequested = [this](const juce::String& url) {
        listeners.call([&](Listener& l) { l.browserAnalyzeUrlRequested(url); });
    };
    studioBrowser->onAttachUrlChanged = [this](bool attached, const juce::String& url) {
        listeners.call([&](Listener& l) { l.browserAttachUrlChanged(attached, url); });
    };
    studioBrowser->onAskAgentRequested = [this](const juce::String& url, const juce::String& note) {
        listeners.call([&](Listener& l) { l.browserAskAgentRequested(url, note); });
    };
    studioBrowser->onStatusMessage = [this](const juce::String& message, bool isError) {
        listeners.call([&](Listener& l) { l.statusMessageRequested(message, isError); });
    };
    addChildComponent(*studioBrowser);

    browserPoppedOutLabel.setFont(juce::Font(13.0f));
    browserPoppedOutLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    browserPoppedOutLabel.setJustificationType(juce::Justification::centred);
    addChildComponent(browserPoppedOutLabel);
    
    // Register for audio samples
    audioEngine.addVisualizationListener(this);
    
    // Setup tab buttons
    auto setupTab = [this](juce::TextButton& tab, const juce::String& name, int index) {
        tab.setButtonText(name);
        tab.setClickingTogglesState(false);
        tab.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
        tab.setColour(juce::TextButton::textColourOnId, AppColours::textPrimary);
        tab.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
        tab.onClick = [this, index]() { showTab(index); };
        addAndMakeVisible(tab);
    };
    
    setupTab(arrangeTab, "Arrange", 0);
    setupTab(pianoRollTab, "Piano Roll", 1);
    setupTab(waveformTab, "Waveform", 2);
    setupTab(spectrumTab, "Spectrum", 3);
    setupTab(recentFilesTab, "Files", 4);
    setupTab(browserTab, "Browser", 5);

    // Compact Takes drawer toggle chip (hidden by default until a multi-take song loads)
    takesToggleButton.setButtonText("Takes");
    takesToggleButton.setClickingTogglesState(false);
    takesToggleButton.setTooltip("Show or hide Take Lanes drawer");
    takesToggleButton.onClick = [this]() {
        if (onToggleTakeLanesRequested)
            onToggleTakeLanesRequested();
    };
    addChildComponent(takesToggleButton);
    updateTakesToggleButtonStyle();

    // Slice 12: Compact + Stem button (teal/accent tint, visible on Arrange tab)
    generateStemButton.setButtonText("+ Stem");
    generateStemButton.setClickingTogglesState(false);
    generateStemButton.setColour(juce::TextButton::buttonColourId, AppColours::mpcAccent.darker(0.42f));
    generateStemButton.setColour(juce::TextButton::buttonOnColourId, AppColours::mpcAccent.darker(0.22f));
    generateStemButton.setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    generateStemButton.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
    generateStemButton.setTooltip("Generate Audio-Native Neural Stem onto a synced Audio Track");
    generateStemButton.onClick = [this]() {
        openNeuralStemRequestDialog();
    };
    addAndMakeVisible(generateStemButton);
    
    // Info label
    infoLabel.setFont(juce::Font(11.0f));
    infoLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    infoLabel.setJustificationType(juce::Justification::centredRight);
    addAndMakeVisible(infoLabel);

    // Legacy Default Synth controls kept hidden (unified into ApolloSynthInspector Basic mode; .mmg state preserved)
    defaultSynthGroup.setText("Default Synth");
    defaultSynthGroup.setColour(juce::GroupComponent::textColourId, AppColours::textSecondary);
    defaultSynthGroup.setColour(juce::GroupComponent::outlineColourId, AppColours::border);
    addChildComponent(defaultSynthGroup);

    defaultSynthTitle.setFont(juce::Font(11.0f).boldened());
    defaultSynthTitle.setColour(juce::Label::textColourId, AppColours::textPrimary);
    defaultSynthTitle.setJustificationType(juce::Justification::centredLeft);
    addChildComponent(defaultSynthTitle);

    defaultSynthWaveformLabel.setText("Wave", juce::dontSendNotification);
    defaultSynthWaveformLabel.setFont(juce::Font(10.0f));
    defaultSynthWaveformLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    addChildComponent(defaultSynthWaveformLabel);

    defaultSynthWaveform.addItem("Sine", 1);
    defaultSynthWaveform.addItem("Triangle", 2);
    defaultSynthWaveform.addItem("Saw", 3);
    defaultSynthWaveform.addItem("Square", 4);
    defaultSynthWaveform.setSelectedId(1, juce::dontSendNotification);
    defaultSynthWaveform.onChange = [this]() {
        if (isUpdatingDefaultSynthControls)
            return;

        const auto wf = defaultSynthWaveform.getSelectedId();
        if (wf <= 0)
            return;

        mmg::AudioEngine::DefaultSynthWaveform waveformEnum = mmg::AudioEngine::DefaultSynthWaveform::Sine;
        switch (wf)
        {
            case 1: waveformEnum = mmg::AudioEngine::DefaultSynthWaveform::Sine; break;
            case 2: waveformEnum = mmg::AudioEngine::DefaultSynthWaveform::Triangle; break;
            case 3: waveformEnum = mmg::AudioEngine::DefaultSynthWaveform::Saw; break;
            case 4: waveformEnum = mmg::AudioEngine::DefaultSynthWaveform::Square; break;
            default: break;
        }

        const int audioTrackIndex = resolveAudioChannelForProjectTrack(appState.getProjectState(), selectedTrackIndex);
        if (audioTrackIndex >= 0)
            audioEngine.setTrackDefaultSynthWaveform(audioTrackIndex, waveformEnum);
        persistDefaultSynthControlToProject(selectedTrackIndex, Project::IDs::defaultSynthWaveform, wf);
    };
    defaultSynthWaveform.setColour(juce::ComboBox::backgroundColourId, AppColours::inputBg);
    defaultSynthWaveform.setColour(juce::ComboBox::textColourId, AppColours::textPrimary);
    defaultSynthWaveform.setColour(juce::ComboBox::outlineColourId, AppColours::inputBorder);
    defaultSynthWaveform.setColour(juce::ComboBox::arrowColourId, AppColours::textSecondary);
    addChildComponent(defaultSynthWaveform);

    auto setupSlider = [](juce::Slider& s, double min, double max, double step, const juce::String& suffix) {
        s.setSliderStyle(juce::Slider::LinearHorizontal);
        s.setTextBoxStyle(juce::Slider::TextBoxRight, false, 64, 18);
        s.setRange(min, max, step);
        s.setTextValueSuffix(suffix);

        // Ensure the control is visible and usable in the app's dark theme.
        s.setColour(juce::Slider::trackColourId, AppColours::primary.withAlpha(0.60f));
        s.setColour(juce::Slider::thumbColourId, AppColours::primaryLight);
        s.setColour(juce::Slider::backgroundColourId, AppColours::surfaceAlt);
        s.setColour(juce::Slider::textBoxTextColourId, AppColours::textPrimary);
        s.setColour(juce::Slider::textBoxBackgroundColourId, AppColours::inputBg);
        s.setColour(juce::Slider::textBoxOutlineColourId, AppColours::inputBorder);
    };

    defaultSynthAttackLabel.setText("Attack", juce::dontSendNotification);
    defaultSynthAttackLabel.setFont(juce::Font(10.0f));
    defaultSynthAttackLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    addChildComponent(defaultSynthAttackLabel);
    setupSlider(defaultSynthAttack, 0.001, 2.0, 0.001, " s");
    defaultSynthAttack.setValue(0.001, juce::dontSendNotification);
    defaultSynthAttack.onValueChange = [this]() {
        if (isUpdatingDefaultSynthControls)
            return;
        const int audioTrackIndex = resolveAudioChannelForProjectTrack(appState.getProjectState(), selectedTrackIndex);
        if (audioTrackIndex >= 0)
        {
            audioEngine.setTrackDefaultSynthParam(audioTrackIndex,
                                                  mmg::AudioEngine::DefaultSynthParam::AttackSeconds,
                                                  (float)defaultSynthAttack.getValue());
        }
        persistDefaultSynthControlToProject(selectedTrackIndex, Project::IDs::defaultSynthAttack, (float)defaultSynthAttack.getValue());
    };
    addChildComponent(defaultSynthAttack);

    defaultSynthReleaseLabel.setText("Release", juce::dontSendNotification);
    defaultSynthReleaseLabel.setFont(juce::Font(10.0f));
    defaultSynthReleaseLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    addChildComponent(defaultSynthReleaseLabel);
    setupSlider(defaultSynthRelease, 0.01, 5.0, 0.001, " s");
    defaultSynthRelease.setValue(0.2, juce::dontSendNotification);
    defaultSynthRelease.onValueChange = [this]() {
        if (isUpdatingDefaultSynthControls)
            return;
        const int audioTrackIndex = resolveAudioChannelForProjectTrack(appState.getProjectState(), selectedTrackIndex);
        if (audioTrackIndex >= 0)
        {
            audioEngine.setTrackDefaultSynthParam(audioTrackIndex,
                                                  mmg::AudioEngine::DefaultSynthParam::ReleaseSeconds,
                                                  (float)defaultSynthRelease.getValue());
        }
        persistDefaultSynthControlToProject(selectedTrackIndex, Project::IDs::defaultSynthRelease, (float)defaultSynthRelease.getValue());
    };
    addChildComponent(defaultSynthRelease);

    defaultSynthCutoffLabel.setText("Cutoff", juce::dontSendNotification);
    defaultSynthCutoffLabel.setFont(juce::Font(10.0f));
    defaultSynthCutoffLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    addChildComponent(defaultSynthCutoffLabel);
    setupSlider(defaultSynthCutoff, 50.0, 20000.0, 1.0, " Hz");
    defaultSynthCutoff.setSkewFactorFromMidPoint(1500.0);
    defaultSynthCutoff.setValue(16000.0, juce::dontSendNotification);
    defaultSynthCutoff.onValueChange = [this]() {
        if (isUpdatingDefaultSynthControls)
            return;
        const int audioTrackIndex = resolveAudioChannelForProjectTrack(appState.getProjectState(), selectedTrackIndex);
        if (audioTrackIndex >= 0)
        {
            audioEngine.setTrackDefaultSynthParam(audioTrackIndex,
                                                  mmg::AudioEngine::DefaultSynthParam::CutoffHz,
                                                  (float)defaultSynthCutoff.getValue());
        }
        persistDefaultSynthControlToProject(selectedTrackIndex, Project::IDs::defaultSynthCutoff, (float)defaultSynthCutoff.getValue());
    };
    addChildComponent(defaultSynthCutoff);

    defaultSynthLfoRateLabel.setText("LFO Rate", juce::dontSendNotification);
    defaultSynthLfoRateLabel.setFont(juce::Font(10.0f));
    defaultSynthLfoRateLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    addChildComponent(defaultSynthLfoRateLabel);
    setupSlider(defaultSynthLfoRate, 0.0, 20.0, 0.01, " Hz");
    defaultSynthLfoRate.setValue(5.0, juce::dontSendNotification);
    defaultSynthLfoRate.onValueChange = [this]() {
        if (isUpdatingDefaultSynthControls)
            return;
        const int audioTrackIndex = resolveAudioChannelForProjectTrack(appState.getProjectState(), selectedTrackIndex);
        if (audioTrackIndex >= 0)
        {
            audioEngine.setTrackDefaultSynthParam(audioTrackIndex,
                                                  mmg::AudioEngine::DefaultSynthParam::LfoRateHz,
                                                  (float)defaultSynthLfoRate.getValue());
        }
        persistDefaultSynthControlToProject(selectedTrackIndex, Project::IDs::defaultSynthLfoRate, (float)defaultSynthLfoRate.getValue());
    };
    addChildComponent(defaultSynthLfoRate);

    defaultSynthLfoDepthLabel.setText("LFO Depth", juce::dontSendNotification);
    defaultSynthLfoDepthLabel.setFont(juce::Font(10.0f));
    defaultSynthLfoDepthLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    addChildComponent(defaultSynthLfoDepthLabel);
    setupSlider(defaultSynthLfoDepth, 0.0, 1.0, 0.001, "");
    defaultSynthLfoDepth.setValue(0.0, juce::dontSendNotification);
    defaultSynthLfoDepth.onValueChange = [this]() {
        if (isUpdatingDefaultSynthControls)
            return;
        const int audioTrackIndex = resolveAudioChannelForProjectTrack(appState.getProjectState(), selectedTrackIndex);
        if (audioTrackIndex >= 0)
        {
            audioEngine.setTrackDefaultSynthParam(audioTrackIndex,
                                                  mmg::AudioEngine::DefaultSynthParam::LfoDepth,
                                                  (float)defaultSynthLfoDepth.getValue());
        }
        persistDefaultSynthControlToProject(selectedTrackIndex, Project::IDs::defaultSynthLfoDepth, (float)defaultSynthLfoDepth.getValue());
    };
    addChildComponent(defaultSynthLfoDepth);

    // Slice 10D-2: Mount ApolloSynthInspector alongside untouched defaultSynthGroup
    synthInspector = std::make_unique<UI::ApolloSynthInspector>();
    synthInspector->onMacroLiveChanged = [this](int macroIndex, float value01) {
        if (isUpdatingSynthInspector || selectedTrackIndex < 0)
            return;
        const int audioCh = resolveAudioChannelForProjectTrack(appState.getProjectState(), selectedTrackIndex);
        if (audioCh >= 0)
            audioEngine.setTrackSynthMacro(audioCh, macroIndex, value01);
    };
    synthInspector->onMacroGestureCommitted = [this](int macroIndex, float value01) {
        if (isUpdatingSynthInspector || selectedTrackIndex < 0)
            return;
        auto& ps = appState.getProjectState();
        const int audioCh = resolveAudioChannelForProjectTrack(ps, selectedTrackIndex);
        if (audioCh >= 0)
            audioEngine.setTrackSynthMacro(audioCh, macroIndex, value01);
        ps.setTrackSynthMacro(selectedTrackIndex, macroIndex, value01, true);
        auto trackNode = ps.findTrackNode(selectedTrackIndex);
        if (trackNode.isValid() && !Project::ProjectState::isAudioTrack(trackNode))
        {
            const auto src = trackNode.getProperty(Project::IDs::synthMacroSource).toString().trim();
            if (src.equalsIgnoreCase("ai"))
                trackNode.setProperty(Project::IDs::synthMacroSource, "ai+user", &ps.getUndoManager());
        }
    };
    synthInspector->onResetMacrosRequested = [this]() {
        if (selectedTrackIndex < 0)
            return;
        auto& ps = appState.getProjectState();
        const int audioCh = resolveAudioChannelForProjectTrack(ps, selectedTrackIndex);
        ps.clearTrackSynthMacros(selectedTrackIndex, true);
        auto trackNode = ps.findTrackNode(selectedTrackIndex);
        if (trackNode.isValid() && !Project::ProjectState::isAudioTrack(trackNode)
            && trackNode.hasProperty(Project::IDs::synthMacroAiBaseline))
        {
            trackNode.removeProperty(Project::IDs::synthMacroAiBaseline, &ps.getUndoManager());
        }
        if (audioCh >= 0)
            audioEngine.resetTrackSynthMacrosToPreset(audioCh);
        refreshSynthInspectorFromProjectState();
    };
    synthInspector->onPresetSelected = [this](const juce::String& presetId) {
        if (isUpdatingSynthInspector || selectedTrackIndex < 0)
            return;
        if (!mmg::ApolloAnalogSynth::isApolloStudioSynthId(presetId))
            return;
        {
            juce::ScopedValueSetter<bool> guard(isUpdatingSynthInspector, true);
            auto& ps = appState.getProjectState();
            ps.clearTrackSynthMacros(selectedTrackIndex, false);
            ps.setTrackSynthDeepParamsJson(selectedTrackIndex, {}, false);
            auto trackNode = ps.findTrackNode(selectedTrackIndex);
            if (trackNode.isValid() && !Project::ProjectState::isAudioTrack(trackNode)
                && trackNode.hasProperty(Project::IDs::synthMacroAiBaseline))
            {
                trackNode.removeProperty(Project::IDs::synthMacroAiBaseline, nullptr);
            }
            arrangementTrackInstrumentSelected(selectedTrackIndex, presetId);
            if (listeners.isEmpty())
            {
                const int audioCh = resolveAudioChannelForProjectTrack(ps, selectedTrackIndex);
                if (audioCh >= 0)
                    audioEngine.loadTrackInstrument(audioCh, presetId);
            }
        }
        refreshSynthInspectorFromProjectState();
        refreshTrackDeviceStripFromProjectState();
    };
    synthInspector->onUserPresetSelected = [this](const juce::String& basePresetId,
                                                  const std::array<float, UI::ApolloSynthInspector::kNumMacros>& macros,
                                                  const juce::String& userPresetId) {
        if (isUpdatingSynthInspector || selectedTrackIndex < 0)
            return;
        if (!mmg::ApolloAnalogSynth::isApolloStudioSynthId(basePresetId))
            return;
        {
            juce::ScopedValueSetter<bool> guard(isUpdatingSynthInspector, true);
            auto& ps = appState.getProjectState();
            ps.clearTrackSynthMacros(selectedTrackIndex, false);
            arrangementTrackInstrumentSelected(selectedTrackIndex, basePresetId);

            const int audioCh = resolveAudioChannelForProjectTrack(ps, selectedTrackIndex);
            if (audioCh >= 0)
                audioEngine.setTrackSynthMacros(audioCh, arrayToSynthMacros(macros));

            auto trackNode = ps.getTrackNode(selectedTrackIndex);
            if (trackNode.isValid() && !Project::ProjectState::isAudioTrack(trackNode))
            {
                auto& um = ps.getUndoManager();
                um.beginNewTransaction("Load Synth User Preset");
                const auto& propIds = Project::ProjectState::getSynthMacroPropertyIds();
                for (int i = 0; i < UI::ApolloSynthInspector::kNumMacros; ++i)
                    trackNode.setProperty(propIds[static_cast<size_t>(i)], macros[static_cast<size_t>(i)], &um);
                trackNode.setProperty(Project::IDs::synthMacroSource, "user", &um);
                if (trackNode.hasProperty(Project::IDs::synthMacroAiBaseline))
                    trackNode.removeProperty(Project::IDs::synthMacroAiBaseline, &um);
                if (userPresetId.isNotEmpty())
                    trackNode.setProperty(Project::IDs::synthUserPresetId, userPresetId, &um);
            }
        }
        refreshSynthInspectorFromProjectState();
        refreshTrackDeviceStripFromProjectState();
    };
    synthInspector->onPopOutToggled = [this](bool shouldPopOut) {
        setSynthInspectorPoppedOut(shouldPopOut);
    };
    synthInspector->onOpenInstrumentDesignerRequested = [this]() {
        const int targetIdx = (selectedTrackIndex >= 0) ? selectedTrackIndex : 0;
        openGrandInstrumentDesignerForTrack(targetIdx);
    };
    {
        juce::Component::SafePointer<VisualizationPanel> safePanel(this);
        ExpansionBrowserPanel::setDefaultInstrumentDesignerHandler(
            [safePanel](const juce::String& initialPatchId) {
                if (safePanel == nullptr)
                    return;
                const int targetIdx = (safePanel->selectedTrackIndex >= 0) ? safePanel->selectedTrackIndex : 0;
                safePanel->openGrandInstrumentDesignerForTrack(targetIdx, initialPatchId);
            });
    }
    synthInspector->onCollapseToggled = [this](bool /*isCollapsed*/) {
        resized();
        repaint();
    };
    synthInspector->setLiveMixActiveProvider([this]() {
        return audioEngine.isPreferLiveTracksMix() || !audioEngine.hasAudioFileLoaded();
    });
    synthInspector->onSwitchToLiveMixRequested = [this]() {
        if (onPlaybackModeToggled)
        {
            onPlaybackModeToggled(true);
        }
        else
        {
            appState.getProjectState().setPreferLiveMix(true);
            audioEngine.setPreferLiveTracksMix(true);
            setMasterWavPlaybackMode(false);
        }
        if (synthInspector != nullptr)
            synthInspector->repaint();
    };

    // Slice 16C: Unified Synth Engine Switcher, Basic Synth, Deep Params & Live-13 Drum Tuner Callbacks
    synthInspector->onEngineSwitchRequested = [this](int trackIdx, const juce::String& targetPresetId) {
        if (isUpdatingSynthInspector)
            return;
        const int idx = (trackIdx >= 0) ? trackIdx : selectedTrackIndex;
        if (idx < 0)
            return;

        {
            juce::ScopedValueSetter<bool> guard(isUpdatingSynthInspector, true);
            auto& ps = appState.getProjectState();
            ps.clearTrackSynthMacros(idx, false);
            ps.setTrackSynthDeepParamsJson(idx, {}, false);
            auto trackNode = ps.findTrackNode(idx);
            if (trackNode.isValid() && !Project::ProjectState::isAudioTrack(trackNode)
                && trackNode.hasProperty(Project::IDs::synthMacroAiBaseline))
            {
                trackNode.removeProperty(Project::IDs::synthMacroAiBaseline, nullptr);
            }

            arrangementTrackInstrumentSelected(idx, targetPresetId);

            if (listeners.isEmpty())
            {
                const int audioCh = resolveAudioChannelForProjectTrack(ps, idx);
                if (audioCh >= 0)
                {
                    if (targetPresetId.isEmpty() || targetPresetId == "default_sine")
                    {
                        audioEngine.loadTrackInstrument(audioCh, "");
                        applyDefaultSynthControlsToEngine(idx);
                    }
                    else if (mmg::ApolloAnalogSynth::isApolloStudioSynthId(targetPresetId))
                    {
                        audioEngine.loadTrackInstrument(audioCh, targetPresetId);
                    }
                }
            }
        }
        refreshSynthInspectorFromProjectState();
        refreshTrackDeviceStripFromProjectState();
    };

    synthInspector->onBasicWaveformChanged = [this](int trackIdx, int waveformId) {
        if (isUpdatingSynthInspector)
            return;
        const int idx = (trackIdx >= 0) ? trackIdx : selectedTrackIndex;
        if (idx < 0)
            return;

        const int clampedWf = juce::jlimit(1, 4, waveformId);
        auto& ps = appState.getProjectState();
        const int audioCh = resolveAudioChannelForProjectTrack(ps, idx);
        if (audioCh >= 0)
        {
            audioEngine.setTrackDefaultSynthWaveform(
                audioCh,
                static_cast<mmg::AudioEngine::DefaultSynthWaveform>(clampedWf - 1));
        }

        juce::ScopedValueSetter<bool> guard(isUpdatingSynthInspector, true);
        ps.setTrackDefaultSynthControl(idx, Project::IDs::defaultSynthWaveform, clampedWf, true);
    };

    synthInspector->onBasicParamLiveChanged = [this](int trackIdx, const juce::String& paramKey, float value) {
        if (isUpdatingSynthInspector)
            return;
        const int idx = (trackIdx >= 0) ? trackIdx : selectedTrackIndex;
        if (idx < 0)
            return;

        mmg::AudioEngine::DefaultSynthParam engineParam;
        juce::Identifier propId;
        if (!resolveBasicSynthParam(paramKey, engineParam, propId))
            return;

        const int audioCh = resolveAudioChannelForProjectTrack(appState.getProjectState(), idx);
        if (audioCh >= 0)
            audioEngine.setTrackDefaultSynthParam(audioCh, engineParam, value);
    };

    synthInspector->onBasicParamCommitted = [this](int trackIdx, const juce::String& paramKey, float value) {
        if (isUpdatingSynthInspector)
            return;
        const int idx = (trackIdx >= 0) ? trackIdx : selectedTrackIndex;
        if (idx < 0)
            return;

        mmg::AudioEngine::DefaultSynthParam engineParam;
        juce::Identifier propId;
        if (!resolveBasicSynthParam(paramKey, engineParam, propId))
            return;

        auto& ps = appState.getProjectState();
        const int audioCh = resolveAudioChannelForProjectTrack(ps, idx);
        if (audioCh >= 0)
            audioEngine.setTrackDefaultSynthParam(audioCh, engineParam, value);

        juce::ScopedValueSetter<bool> guard(isUpdatingSynthInspector, true);
        ps.setTrackDefaultSynthControl(idx, propId, value, true);
    };

    synthInspector->onDeepParamLiveChanged = [this](int trackIdx, const juce::String& paramKey, float value) {
        if (isUpdatingSynthInspector)
            return;
        const int idx = (trackIdx >= 0) ? trackIdx : selectedTrackIndex;
        if (idx < 0)
            return;

        const auto paramOpt = mmg::ApolloAnalogSynth::findDeepParamByKey(paramKey);
        if (!paramOpt.has_value())
            return;

        const int audioCh = resolveAudioChannelForProjectTrack(appState.getProjectState(), idx);
        if (audioCh >= 0)
            audioEngine.setTrackSynthDeepParam(audioCh, *paramOpt, value);
    };

    synthInspector->onDeepParamCommitted = [this](int trackIdx, const juce::String& paramKey, float value) {
        if (isUpdatingSynthInspector)
            return;
        const int idx = (trackIdx >= 0) ? trackIdx : selectedTrackIndex;
        if (idx < 0)
            return;

        auto& ps = appState.getProjectState();
        const int audioCh = resolveAudioChannelForProjectTrack(ps, idx);
        if (audioCh < 0)
            return;

        if (const auto paramOpt = mmg::ApolloAnalogSynth::findDeepParamByKey(paramKey); paramOpt.has_value())
            audioEngine.setTrackSynthDeepParam(audioCh, *paramOpt, value);

        juce::ScopedValueSetter<bool> guard(isUpdatingSynthInspector, true);
        ps.setTrackSynthDeepParamsJson(idx, audioEngine.exportTrackSynthDeepParamsJson(audioCh), true);
    };

    synthInspector->onDrumCategoryChanged = [this](int trackIdx,
                                                   int categoryIndex,
                                                   int model,
                                                   float tuneSemi,
                                                   float decayScale,
                                                   float snapAmt,
                                                   float toneOffset,
                                                   float levelDb,
                                                   float pan) {
        if (isUpdatingSynthInspector)
            return;
        const int idx = (trackIdx >= 0) ? trackIdx : selectedTrackIndex;
        if (idx < 0 || categoryIndex < 0 || categoryIndex >= mmg::ApolloAnalogSynth::kNumDrumCategories)
            return;

        const int audioCh = resolveAudioChannelForProjectTrack(appState.getProjectState(), idx);
        if (audioCh >= 0)
        {
            mmg::DrumCategoryOverride ov;
            ov.model = model;
            ov.tuneSemi = tuneSemi;
            ov.decayScale = decayScale;
            ov.snapAmt = snapAmt;
            ov.toneOffset = toneOffset;
            ov.levelDb = levelDb;
            ov.pan = pan;
            audioEngine.setTrackDrumCategoryOverride(audioCh,
                                                     static_cast<mmg::DrumSynthCategory>(categoryIndex),
                                                     ov);
        }
    };

    synthInspector->onDrumCategoryCommitted = [this](int trackIdx,
                                                     int categoryIndex,
                                                     int model,
                                                     float tuneSemi,
                                                     float decayScale,
                                                     float snapAmt,
                                                     float toneOffset,
                                                     float levelDb,
                                                     float pan) {
        if (isUpdatingSynthInspector)
            return;
        const int idx = (trackIdx >= 0) ? trackIdx : selectedTrackIndex;
        if (idx < 0 || categoryIndex < 0 || categoryIndex >= mmg::ApolloAnalogSynth::kNumDrumCategories)
            return;

        auto& ps = appState.getProjectState();
        const int audioCh = resolveAudioChannelForProjectTrack(ps, idx);
        if (audioCh < 0)
            return;

        mmg::DrumCategoryOverride ov;
        ov.model = model;
        ov.tuneSemi = tuneSemi;
        ov.decayScale = decayScale;
        ov.snapAmt = snapAmt;
        ov.toneOffset = toneOffset;
        ov.levelDb = levelDb;
        ov.pan = pan;
        audioEngine.setTrackDrumCategoryOverride(audioCh,
                                                 static_cast<mmg::DrumSynthCategory>(categoryIndex),
                                                 ov);

        juce::ScopedValueSetter<bool> guard(isUpdatingSynthInspector, true);
        ps.setTrackSynthDeepParamsJson(idx, audioEngine.exportTrackSynthDeepParamsJson(audioCh), true);
    };

    synthInspector->onDrumCategoryAuditionClicked = [this](int trackIdx, int midiNote) {
        const int idx = (trackIdx >= 0) ? trackIdx : selectedTrackIndex;
        if (idx < 0)
            return;
        const int audioCh = resolveAudioChannelForProjectTrack(appState.getProjectState(), idx);
        if (audioCh >= 0)
            audioEngine.playNote(audioCh, juce::jlimit(0, 127, midiNote), 0.85f, 0.25f);
    };

    // Slice 16.2: Standalone Built-in Synth Audition (works when transport is stopped & in Master WAV mode)
    synthInspector->onSynthAuditionTriggered = [this](int trackIdx, int midiNote, bool chordMode, bool holdMode) {
        const int idx = (trackIdx >= 0) ? trackIdx : selectedTrackIndex;
        if (idx < 0)
            return;
        const int audioCh = resolveAudioChannelForProjectTrack(appState.getProjectState(), idx);
        if (audioCh < 0)
            return;

        if (activeSynthAuditionChannel >= 0 && activeSynthAuditionChannel != audioCh)
            audioEngine.stopTrackSynthAudition(activeSynthAuditionChannel);

        const uint32_t gen = ++synthAuditionReleaseGen;
        activeSynthAuditionChannel = audioCh;
        activeSynthAuditionHold = holdMode;
        audioEngine.triggerTrackSynthAudition(audioCh, juce::jlimit(0, 127, midiNote), 0.85f, chordMode);

        if (!holdMode)
        {
            juce::Component::SafePointer<VisualizationPanel> safeThis(this);
            juce::Timer::callAfterDelay(850, [safeThis, gen, audioCh]() {
                if (safeThis == nullptr)
                    return;
                if (safeThis->synthAuditionReleaseGen != gen)
                    return;
                safeThis->audioEngine.stopTrackSynthAudition(audioCh);
                if (safeThis->activeSynthAuditionChannel == audioCh && !safeThis->activeSynthAuditionHold)
                    safeThis->activeSynthAuditionChannel = -1;
            });
        }
    };

    synthInspector->onSynthAuditionStopped = [this](int trackIdx) {
        int audioCh = (trackIdx >= 0)
            ? resolveAudioChannelForProjectTrack(appState.getProjectState(), trackIdx)
            : activeSynthAuditionChannel;
        if (audioCh < 0)
            audioCh = activeSynthAuditionChannel;

        ++synthAuditionReleaseGen;
        if (audioCh >= 0)
            audioEngine.stopTrackSynthAudition(audioCh);
        if (activeSynthAuditionChannel >= 0 && activeSynthAuditionChannel != audioCh)
            audioEngine.stopTrackSynthAudition(activeSynthAuditionChannel);

        activeSynthAuditionChannel = -1;
        activeSynthAuditionHold = false;
        if (synthInspector != nullptr && synthInspector->isAuditionHolding())
            synthInspector->setAuditionHolding(false);
    };

    synthInspector->onPreferredHeightChanged = [this]() {
        if (synthInspectorPopOutWindow != nullptr && synthInspector != nullptr && synthInspector->isPoppedOut())
        {
            const int targetH = synthInspector->isDeepViewActive()
                ? UI::ApolloSynthInspector::kDeepPopOutHeight
                : UI::ApolloSynthInspector::kPopOutHeight;
            const int desiredH = targetH + synthInspectorPopOutWindow->getTitleBarHeight();
            if (synthInspectorPopOutWindow->getHeight() != desiredH)
                synthInspectorPopOutWindow->setSize(synthInspectorPopOutWindow->getWidth(), desiredH);
        }
        resized();
        repaint();
    };
    addChildComponent(*synthInspector);

    // Slice 16A: First-class Audio & Neural Stem Inspector (CompactDock on Tab 0, FullEditor on Tab 1)
    audioStemInspector = std::make_unique<UI::AudioStemInspector>();
    audioStemInspector->onClipGainLiveChanged = [this](int trackIdx, int clipOrdinal, float gainDb) {
        if (isUpdatingAudioStemInspector || trackIdx < 0)
            return;
        const int audioTrackId = appState.getProjectState().getAudioTrackId(trackIdx);
        if (audioTrackId <= 0)
            return;
        const juce::String clipIdStr = resolveAudioClipIdForInspector(trackIdx, clipOrdinal);
        if (clipIdStr.isNotEmpty())
            audioEngine.getAudioTrackEngine().setClipGainDbLive(audioTrackId, clipIdStr, gainDb);
        else
            audioEngine.getAudioTrackEngine().setClipGainDbLive(audioTrackId, clipOrdinal, gainDb);
    };
    audioStemInspector->onClipGainCommitted = [this](int trackIdx, int clipOrdinal, float gainDb) {
        if (isUpdatingAudioStemInspector || trackIdx < 0)
            return;
        auto& ps = appState.getProjectState();
        const int audioTrackId = ps.getAudioTrackId(trackIdx);
        const juce::String clipIdStr = resolveAudioClipIdForInspector(trackIdx, clipOrdinal);
        if (audioTrackId > 0)
        {
            if (clipIdStr.isNotEmpty())
                audioEngine.getAudioTrackEngine().setClipGainDbLive(audioTrackId, clipIdStr, gainDb);
            else
                audioEngine.getAudioTrackEngine().setClipGainDbLive(audioTrackId, clipOrdinal, gainDb);
        }
        if (clipIdStr.isNotEmpty())
        {
            juce::ScopedValueSetter<bool> guard(isUpdatingAudioStemInspector, true);
            ps.setAudioClipGain(clipIdStr, gainDb);
        }
        if (arrangementView != nullptr)
            arrangementView->repaint();
    };
    audioStemInspector->onAutoNormalizeClicked = [this](int trackIdx, int clipOrdinal) {
        if (trackIdx < 0)
            return;
        auto& ps = appState.getProjectState();
        const int audioTrackId = ps.getAudioTrackId(trackIdx);
        const juce::String clipIdStr = resolveAudioClipIdForInspector(trackIdx, clipOrdinal);
        if (clipIdStr.isEmpty())
            return;

        auto clipNode = ps.findAudioClipNode(clipIdStr);
        const juce::String filePath = clipNode.isValid()
            ? clipNode.getProperty(Project::IDs::path).toString()
            : juce::String();
        double sr = 44100.0;
        auto decoded = resolveDecodedAudioForClip(audioTrackId, clipIdStr, filePath, sr);
        if (decoded == nullptr || decoded->getNumSamples() <= 0)
            return;

        const float normGainDb = mmg::StemLoudnessAnalyzer::computeNormalizeGainDb(*decoded, sr, -16.0f, -2.0f);
        if (audioTrackId > 0)
            audioEngine.getAudioTrackEngine().setClipGainDbLive(audioTrackId, clipIdStr, normGainDb);
        {
            juce::ScopedValueSetter<bool> guard(isUpdatingAudioStemInspector, true);
            ps.setAudioClipGain(clipIdStr, normGainDb);
        }
        refreshAudioStemInspectorFromProjectState();
        if (arrangementView != nullptr)
            arrangementView->repaint();
    };
    audioStemInspector->onGainTrimLiveChanged = [this](int trackIdx, float trimDb) {
        if (isUpdatingAudioStemInspector || trackIdx < 0)
            return;
        const int audioTrackId = appState.getProjectState().getAudioTrackId(trackIdx);
        if (audioTrackId > 0)
            audioEngine.getAudioTrackEngine().setTrackGainTrimDb(audioTrackId, trimDb);
    };
    audioStemInspector->onGainTrimCommitted = [this](int trackIdx, float trimDb) {
        if (isUpdatingAudioStemInspector || trackIdx < 0)
            return;
        auto& ps = appState.getProjectState();
        const int audioTrackId = ps.getAudioTrackId(trackIdx);
        if (audioTrackId > 0)
            audioEngine.getAudioTrackEngine().setTrackGainTrimDb(audioTrackId, trimDb);
        juce::ScopedValueSetter<bool> guard(isUpdatingAudioStemInspector, true);
        ps.setAudioTrackGainTrimDb(trackIdx, trimDb, true);
    };
    audioStemInspector->onFilterCutoffsLiveChanged = [this](int trackIdx, float hpfHz, float lpfHz) {
        if (isUpdatingAudioStemInspector || trackIdx < 0)
            return;
        const int audioTrackId = appState.getProjectState().getAudioTrackId(trackIdx);
        if (audioTrackId > 0)
        {
            auto& ate = audioEngine.getAudioTrackEngine();
            ate.setTrackHpfCutoffHz(audioTrackId, hpfHz);
            ate.setTrackLpfCutoffHz(audioTrackId, lpfHz);
        }
    };
    audioStemInspector->onFilterCutoffsCommitted = [this](int trackIdx, float hpfHz, float lpfHz) {
        if (isUpdatingAudioStemInspector || trackIdx < 0)
            return;
        auto& ps = appState.getProjectState();
        const int audioTrackId = ps.getAudioTrackId(trackIdx);
        if (audioTrackId > 0)
        {
            auto& ate = audioEngine.getAudioTrackEngine();
            ate.setTrackHpfCutoffHz(audioTrackId, hpfHz);
            ate.setTrackLpfCutoffHz(audioTrackId, lpfHz);
        }
        juce::ScopedValueSetter<bool> guard(isUpdatingAudioStemInspector, true);
        ps.setAudioTrackFilterCutoffs(trackIdx, hpfHz, lpfHz, true);
    };
    audioStemInspector->onPanChanged = [this](int trackIdx, float pan) {
        if (isUpdatingAudioStemInspector || trackIdx < 0)
            return;
        auto& ps = appState.getProjectState();
        const int audioTrackId = ps.getAudioTrackId(trackIdx);
        if (audioTrackId > 0)
            audioEngine.getAudioTrackEngine().setTrackPan(audioTrackId, pan);
        juce::ScopedValueSetter<bool> guard(isUpdatingAudioStemInspector, true);
        ps.setTrackPan(trackIdx, pan);
    };
    audioStemInspector->onMuteToggled = [this](int trackIdx, bool muted) {
        if (isUpdatingAudioStemInspector || trackIdx < 0)
            return;
        auto& ps = appState.getProjectState();
        const int audioTrackId = ps.getAudioTrackId(trackIdx);
        if (audioTrackId > 0)
            audioEngine.getAudioTrackEngine().setTrackMute(audioTrackId, muted);
        juce::ScopedValueSetter<bool> guard(isUpdatingAudioStemInspector, true);
        ps.setTrackMute(trackIdx, muted);
    };
    audioStemInspector->onSoloToggled = [this](int trackIdx, bool soloed) {
        if (isUpdatingAudioStemInspector || trackIdx < 0)
            return;
        auto& ps = appState.getProjectState();
        const int audioTrackId = ps.getAudioTrackId(trackIdx);
        if (audioTrackId > 0)
            audioEngine.getAudioTrackEngine().setTrackSolo(audioTrackId, soloed);
        juce::ScopedValueSetter<bool> guard(isUpdatingAudioStemInspector, true);
        ps.setTrackSolo(trackIdx, soloed);
    };
    audioStemInspector->onPhaseInvertToggled = [this](int trackIdx, bool inverted) {
        if (isUpdatingAudioStemInspector || trackIdx < 0)
            return;
        auto& ps = appState.getProjectState();
        const int audioTrackId = ps.getAudioTrackId(trackIdx);
        if (audioTrackId > 0)
            audioEngine.getAudioTrackEngine().setTrackPhaseInvert(audioTrackId, inverted);
        juce::ScopedValueSetter<bool> guard(isUpdatingAudioStemInspector, true);
        ps.setAudioTrackParam(trackIdx, Project::IDs::phaseInvert, inverted);
    };
    audioStemInspector->onLoopletChanged = [this](int trackIdx, int clipOrdinal, bool loopEnabled, float startFrac, float endFrac, bool reverse) {
        if (isUpdatingAudioStemInspector || trackIdx < 0)
            return;
        auto& ps = appState.getProjectState();
        const int audioTrackId = ps.getAudioTrackId(trackIdx);
        const juce::String clipIdStr = resolveAudioClipIdForInspector(trackIdx, clipOrdinal);
        {
            juce::ScopedValueSetter<bool> guard(isUpdatingAudioStemInspector, true);
            if (clipIdStr.isNotEmpty())
                ps.setAudioClipLooplet(trackIdx, clipIdStr, loopEnabled, startFrac, endFrac, reverse, true);
            else
                ps.setAudioClipLooplet(trackIdx, clipOrdinal, loopEnabled, startFrac, endFrac, reverse, true);
        }
        if (audioTrackId > 0 && clipIdStr.isNotEmpty())
        {
            auto clips = audioEngine.getAudioTrackEngine().getTrackClips(audioTrackId);
            for (auto& clip : clips)
            {
                if (clip.id == clipIdStr)
                {
                    clip.loopEnabled = loopEnabled;
                    clip.loopStartFrac = startFrac;
                    clip.loopEndFrac = endFrac;
                    clip.reverse = reverse;
                    audioEngine.getAudioTrackEngine().updateClip(audioTrackId, clip);
                    if (stemAuditionSnapshot.active && stemAuditionSnapshot.audioTrackId == audioTrackId)
                    {
                        const double bpm = juce::jmax(20.0,
                            audioEngine.getNativeBpm() > 0.0
                                ? audioEngine.getNativeBpm()
                                : static_cast<double>(appState.getBPM()));
                        const double clipStartSec = juce::jmax(0.0, clip.startBeats * (60.0 / bpm));
                        const double clipDurSec = clip.durationSeconds > 0.02
                            ? clip.durationSeconds
                            : (boundAudioStemClipDurSec > 0.02 ? boundAudioStemClipDurSec : 4.0);
                        double loopStartSec = clipStartSec;
                        double loopEndSec = clipStartSec + clipDurSec;
                        if (loopEnabled)
                        {
                            const double f0 = juce::jlimit(0.0, 0.95, static_cast<double>(startFrac));
                            const double f1 = juce::jlimit(f0 + 0.05, 1.0, static_cast<double>(endFrac));
                            if (clipDurSec * (f1 - f0) > 0.02)
                            {
                                loopStartSec = clipStartSec + f0 * clipDurSec;
                                loopEndSec = clipStartSec + f1 * clipDurSec;
                            }
                        }
                        audioEngine.setLoopRegion(loopStartSec, loopEndSec);
                    }
                    break;
                }
            }
        }
    };
    audioStemInspector->onOpenFxChainClicked = [this](int trackIdx) {
        if (audioStemInspector != nullptr && audioStemInspector->isPoppedOut()
            && stemStudioPopOutContent != nullptr)
        {
            stemStudioPopOutContent->setFxDrawerExpanded(!stemStudioPopOutContent->isFxDrawerExpanded());
            return;
        }
        listeners.call([trackIdx](Listener& l) {
            l.trackOpenFxChainRequested(trackIdx);
        });
    };
    audioStemInspector->onOpenInArrangeClicked = [this]() {
        showTab(0);
    };
    audioStemInspector->onCollapsedToggled = [this]() {
        resized();
        repaint();
    };
    audioStemInspector->onPopOutToggled = [this](bool wantPopOut) {
        setStemStudioPoppedOut(wantPopOut);
    };
    audioStemInspector->onAuditionToggled = [this](int trackIdx, int clipOrdinal, bool wantAudition) {
        if (wantAudition)
            startStemAudition(trackIdx, clipOrdinal);
        else
            stopStemAuditionIfActive();
    };
    audioStemInspector->onTransportLoopStemToggled = [this](int trackIdx, int clipOrdinal, bool shouldLoopStemRange) {
        handleTransportLoopStemToggled(trackIdx, clipOrdinal, shouldLoopStemRange);
    };
    audioStemInspector->onRefineStemRequested = [this](int trackIdx, int clipId) {
        if (onRefineStemRequested)
            onRefineStemRequested(trackIdx, boundAudioStemTrackId, clipId);
    };
    audioStemInspector->onChopPreviewRequested = [this](int trackIdx,
                                                        int clipOrdinal,
                                                        const UI::AudioStemInspector::StemChopUiOptions& opts) {
        handleStemChopPreviewRequested(trackIdx, clipOrdinal, opts);
    };
    audioStemInspector->onChopPreviewSliceClicked = [this](int sliceIdx) {
        handleStemChopPreviewSliceClicked(sliceIdx);
    };
    audioStemInspector->onChopToPadsRequested = [this](int trackIdx,
                                                       int clipOrdinal,
                                                       const UI::AudioStemInspector::StemChopUiOptions& opts) {
        handleStemChopToPadsRequested(trackIdx, clipOrdinal, opts);
    };
    audioStemInspector->onOpenInChopEditorRequested = [this](int trackIdx,
                                                             int clipOrdinal,
                                                             const UI::AudioStemInspector::StemChopUiOptions& opts) {
        handleOpenStemInChopEditorRequested(trackIdx, clipOrdinal, opts);
    };
    addChildComponent(*audioStemInspector);

    // Slice 16B: Inline horizontal Track Device Strip (docked on Tab 0 & Tab 1 when not FullEditor)
    trackDeviceStrip = std::make_unique<UI::TrackDeviceStrip>();
    trackDeviceStrip->onFxParamLiveChanged = [this](const juce::String& busKey,
                                                    const juce::String& slotId,
                                                    const juce::String& paramKey,
                                                    float value) {
        if (isUpdatingTrackDeviceStrip)
            return;
        applyTrackDeviceStripLiveParamToEngine(busKey, slotId, paramKey, value);
    };
    trackDeviceStrip->onFxChainChanged = [this](const juce::String& busKey, const FXChainData& chain) {
        if (isUpdatingTrackDeviceStrip)
            return;
        juce::ScopedValueSetter<bool> guard(isUpdatingTrackDeviceStrip, true);
        const juce::var chainVar = serializeFxChainToVar(chain);
        const juce::String chainJson = juce::JSON::toString(chainVar, true);
        appState.getProjectState().setFXChainForBus(busKey, chainJson);
        applyTrackDeviceStripFxChainToEngine(busKey, chain);
        if (boundAudioStemBusKey.isNotEmpty() && busKey == boundAudioStemBusKey)
        {
            if (audioStemInspector != nullptr)
                audioStemInspector->setFxCount(chain.size());
            if (stemStudioPopOutContent != nullptr)
                stemStudioPopOutContent->setFxChain(busKey, chain);
        }
        if (onDeviceStripFxChainChanged)
            onDeviceStripFxChainChanged(busKey, chain);
    };
    trackDeviceStrip->onTargetBusSelected = [this](const juce::String& busKey) {
        if (isUpdatingTrackDeviceStrip || trackDeviceStrip == nullptr)
            return;
        juce::ScopedValueSetter<bool> guard(isUpdatingTrackDeviceStrip, true);
        const auto chain = parseFxChainJsonString(appState.getProjectState().getFXChainForBus(busKey));
        trackDeviceStrip->setFxChain(busKey, chain);
    };
    trackDeviceStrip->onOpenFullFxDrawerRequested = [this](const juce::String& busKey) {
        if (onDeviceStripOpenFullFxDrawerRequested)
        {
            onDeviceStripOpenFullFxDrawerRequested(busKey);
            return;
        }
        const int fallbackIdx = juce::jmax(0, selectedTrackIndex);
        listeners.call([fallbackIdx](Listener& l) {
            l.trackOpenFxChainRequested(fallbackIdx);
        });
    };
    trackDeviceStrip->onPreferredHeightChanged = [this]() {
        resized();
        repaint();
    };
    addChildComponent(*trackDeviceStrip);

    // Listen for ProjectState synthMacro* undo/redo/.mmg changes
    appState.getProjectState().addStateListener(this);
    
    // Initialize with Arrange view visible
    currentTab = 0;
    updateTabButtons();
    
    // Sync initial track count to piano roll
    if (pianoRoll && arrangementView)
    {
        int trackCount = arrangementView->getTrackList().getTrackCount();
        pianoRoll->setTrackCount(trackCount);

        trackIsDrumKit.clear();
        for (int i = 0; i < trackCount; ++i)
            trackIsDrumKit.add(false);

        trackInstrumentIds.clear();
        for (int i = 0; i < trackCount; ++i)
            trackInstrumentIds.add("default_sine");
    }

    updateDefaultSynthControlsVisibility();

    // Load initial values from ProjectState (track 0) and apply to engine
    syncDefaultSynthControlsFromProject(selectedTrackIndex);
    applyDefaultSynthControlsToEngine(selectedTrackIndex);
    if (pianoRoll)
        pianoRoll->soloTrack(selectedTrackIndex);
    syncMpcPadDeckTrackContext();
    
    // Set default theme
    // Register for Akai MPC hardware workspace controls (Main, Browse, Track Select, Undo, Jog)
    audioEngine.addListener(this);

    themeManager.setTheme(GenreTheme::defaultTheme());
    updateTheme();
}

void VisualizationPanel::persistDefaultSynthControlToProject(int trackIndex, const juce::Identifier& prop, const juce::var& value)
{
    auto trackNode = appState.getProjectState().getTrackNode(trackIndex);
    if (!trackNode.isValid())
        return;

    trackNode.setProperty(prop, value, nullptr);
}

void VisualizationPanel::syncDefaultSynthControlsFromProject(int trackIndex)
{
    auto trackNode = appState.getProjectState().getTrackNode(trackIndex);
    if (!trackNode.isValid())
        return;

    juce::ScopedValueSetter<bool> guard(isUpdatingDefaultSynthControls, true);

    const int wf = (int)trackNode.getProperty(Project::IDs::defaultSynthWaveform, 1);
    defaultSynthWaveform.setSelectedId(juce::jlimit(1, 4, wf), juce::dontSendNotification);

    defaultSynthAttack.setValue((double)trackNode.getProperty(Project::IDs::defaultSynthAttack, 0.001f), juce::dontSendNotification);
    defaultSynthRelease.setValue((double)trackNode.getProperty(Project::IDs::defaultSynthRelease, 0.2f), juce::dontSendNotification);
    defaultSynthCutoff.setValue((double)trackNode.getProperty(Project::IDs::defaultSynthCutoff, 16000.0f), juce::dontSendNotification);
    defaultSynthLfoRate.setValue((double)trackNode.getProperty(Project::IDs::defaultSynthLfoRate, 5.0f), juce::dontSendNotification);
    defaultSynthLfoDepth.setValue((double)trackNode.getProperty(Project::IDs::defaultSynthLfoDepth, 0.0f), juce::dontSendNotification);
}

void VisualizationPanel::applyDefaultSynthControlsToEngine(int trackIndex)
{
    auto& ps = appState.getProjectState();
    const int audioTrackIndex = resolveAudioChannelForProjectTrack(ps, trackIndex);
    if (audioTrackIndex < 0)
        return;

    auto trackNode = ps.findTrackNode(trackIndex);
    const int wf = trackNode.isValid()
        ? juce::jlimit(1, 4, (int)trackNode.getProperty(Project::IDs::defaultSynthWaveform, defaultSynthWaveform.getSelectedId() > 0 ? defaultSynthWaveform.getSelectedId() : 1))
        : juce::jlimit(1, 4, defaultSynthWaveform.getSelectedId() > 0 ? defaultSynthWaveform.getSelectedId() : 1);

    audioEngine.setTrackDefaultSynthWaveform(
        audioTrackIndex,
        static_cast<mmg::AudioEngine::DefaultSynthWaveform>(wf - 1));

    const float atk = trackNode.isValid()
        ? (float)(double)trackNode.getProperty(Project::IDs::defaultSynthAttack, defaultSynthAttack.getValue())
        : (float)defaultSynthAttack.getValue();
    const float dec = trackNode.isValid()
        ? (float)(double)trackNode.getProperty(Project::IDs::defaultSynthDecay, 0.0f)
        : 0.0f;
    const float sus = trackNode.isValid()
        ? (float)(double)trackNode.getProperty(Project::IDs::defaultSynthSustain, 1.0f)
        : 1.0f;
    const float rel = trackNode.isValid()
        ? (float)(double)trackNode.getProperty(Project::IDs::defaultSynthRelease, defaultSynthRelease.getValue())
        : (float)defaultSynthRelease.getValue();
    const float cut = trackNode.isValid()
        ? (float)(double)trackNode.getProperty(Project::IDs::defaultSynthCutoff, defaultSynthCutoff.getValue())
        : (float)defaultSynthCutoff.getValue();
    const float lfoRate = trackNode.isValid()
        ? (float)(double)trackNode.getProperty(Project::IDs::defaultSynthLfoRate, defaultSynthLfoRate.getValue())
        : (float)defaultSynthLfoRate.getValue();
    const float lfoDepth = trackNode.isValid()
        ? (float)(double)trackNode.getProperty(Project::IDs::defaultSynthLfoDepth, defaultSynthLfoDepth.getValue())
        : (float)defaultSynthLfoDepth.getValue();

    audioEngine.setTrackDefaultSynthParam(audioTrackIndex, mmg::AudioEngine::DefaultSynthParam::AttackSeconds, atk);
    audioEngine.setTrackDefaultSynthParam(audioTrackIndex, mmg::AudioEngine::DefaultSynthParam::DecaySeconds, dec);
    audioEngine.setTrackDefaultSynthParam(audioTrackIndex, mmg::AudioEngine::DefaultSynthParam::SustainLevel, sus);
    audioEngine.setTrackDefaultSynthParam(audioTrackIndex, mmg::AudioEngine::DefaultSynthParam::ReleaseSeconds, rel);
    audioEngine.setTrackDefaultSynthParam(audioTrackIndex, mmg::AudioEngine::DefaultSynthParam::CutoffHz, cut);
    audioEngine.setTrackDefaultSynthParam(audioTrackIndex, mmg::AudioEngine::DefaultSynthParam::LfoRateHz, lfoRate);
    audioEngine.setTrackDefaultSynthParam(audioTrackIndex, mmg::AudioEngine::DefaultSynthParam::LfoDepth, lfoDepth);
}

void VisualizationPanel::updatePianoRollDrumModeForCurrentSoloTrack()
{
    if (!pianoRoll)
        return;

    const int solo = pianoRoll->getSoloedTrack();
    bool shouldBeDrum = false;
    bool isMpcTrack = false;
    if (solo >= 0 && solo < trackIsDrumKit.size())
    {
        shouldBeDrum = trackIsDrumKit[solo];
    }

    // Detect dedicated MPC/Sample pad tracks AND infer drum mode from ProjectState track metadata
    if (solo >= 0)
    {
        int audioCh = solo;
        juce::String instId;
        auto trackNode = appState.getProjectState().getTrackNode(solo);
        if (trackNode.isValid())
        {
            if (trackNode.hasProperty(Project::IDs::midiChannel))
                audioCh = juce::jlimit(0, 15, (int)trackNode.getProperty(Project::IDs::midiChannel));
            const int midiCh = (int)trackNode.getProperty(Project::IDs::midiChannel, -1);
            const auto trackName = trackNode.getProperty(Project::IDs::name).toString();
            instId = trackNode.getProperty(Project::IDs::instrumentId).toString();
            if (!shouldBeDrum
                && (midiCh == 9
                    || trackName.containsIgnoreCase("drum") || trackName.containsIgnoreCase("kit")
                    || trackName.containsIgnoreCase("perc") || trackName.containsIgnoreCase("sample")))
            {
                shouldBeDrum = true;
            }
        }

        if (instId.isEmpty() && solo < trackInstrumentIds.size())
            instId = trackInstrumentIds[solo];

        const bool isAudio = trackNode.isValid() && Project::ProjectState::isAudioTrack(trackNode);
        if (!isAudio && audioCh >= 0 && audioCh < 16)
        {
            isMpcTrack = (instId == "mpc_pads")
                || audioEngine.isTrackMpcSampleOnly(audioCh)
                || (audioEngine.getMpcPadPlaybackTrack() == audioCh
                    && audioEngine.getMpcPadSamplerForTrack(audioCh).hasAnyCustomSamples());
        }
    }

    pianoRoll->setMpcPadMode(isMpcTrack);
    pianoRoll->setDrumMode(!isMpcTrack && shouldBeDrum);
}

bool VisualizationPanel::isMidiRecordOrOverdubArmed() const noexcept
{
    return mpcPadDeck != nullptr
        && (mpcPadDeck->isStepRecordEnabled() || mpcPadDeck->isOverdubEnabled());
}

void VisualizationPanel::setMidiRecordOverdubState(bool rec, bool ovr)
{
    if (isSyncingMidiRecordState)
        return;

    const bool wasArmed = lastMidiRecordArmed || isMidiRecordOrOverdubArmed() || audioEngine.isRecordingArmed();
    const bool nextRec = rec;
    const bool nextOvr = ovr && !rec;
    const bool isNowArmed = nextRec || nextOvr;

    {
        juce::ScopedValueSetter<bool> guard(isSyncingMidiRecordState, true);
        const int targetProjIdx = (pianoRoll != nullptr && pianoRoll->getSoloedTrack() >= 0)
            ? pianoRoll->getSoloedTrack()
            : juce::jmax(0, selectedTrackIndex);

        if (arrangementView != nullptr)
        {
            arrangementView->setMidiTrackRecordOverdubState(
                isNowArmed ? targetProjIdx : -1,
                nextRec,
                nextOvr);
        }

        if (mpcPadDeck != nullptr)
        {
            const juce::String msg = nextRec
                ? "Record ON: MIDI/Pad hits record into active track"
                : (nextOvr ? "Overdub ON: layering new hits over active track" : "Record/Overdub OFF");
            mpcPadDeck->setRecordOverdubState(nextRec, nextOvr, msg);
        }
        else
        {
            audioEngine.setRecordingArmed(isNowArmed);
        }
        lastMidiRecordArmed = isNowArmed;
    }

    if (wasArmed && !isNowArmed)
        notifyMidiRecordDisarmed();
}

void VisualizationPanel::notifyMidiRecordDisarmed()
{
    if (onMidiRecordDisarmed)
        onMidiRecordDisarmed();
    listeners.call(&VisualizationPanel::Listener::midiRecordDisarmed);
}

void VisualizationPanel::syncMidiRecordPillToFocusedTrack(int projectTrackIndex)
{
    if (isSyncingMidiRecordState || projectTrackIndex < 0)
        return;
    if (appState.getProjectState().isTrackAudio(projectTrackIndex))
        return;
    if (mpcPadDeck == nullptr || arrangementView == nullptr)
        return;

    const bool rec = mpcPadDeck->isStepRecordEnabled();
    const bool ovr = mpcPadDeck->isOverdubEnabled();
    if (!rec && !ovr)
        return;

    juce::ScopedValueSetter<bool> guard(isSyncingMidiRecordState, true);
    arrangementView->setMidiTrackRecordOverdubState(projectTrackIndex, rec, ovr);
}

void VisualizationPanel::syncMpcPadDeckTrackContext()
{
    if (!mpcPadDeck)
        return;

    const int projTrack = (pianoRoll && pianoRoll->getSoloedTrack() >= 0)
        ? pianoRoll->getSoloedTrack()
        : juce::jmax(0, selectedTrackIndex);

    int audioTrack = projTrack;
    juce::String trackName = "Track " + juce::String(projTrack + 1);
    auto trackNode = appState.getProjectState().getTrackNode(projTrack);
    if (trackNode.isValid())
    {
        if (trackNode.hasProperty(Project::IDs::midiChannel))
            audioTrack = (int)trackNode.getProperty(Project::IDs::midiChannel);
        const auto nameProp = trackNode.getProperty(Project::IDs::name).toString();
        if (nameProp.isNotEmpty())
            trackName = nameProp;
    }

    mpcPadDeck->setActiveTrackContext(projTrack, audioTrack, trackName);
    syncArrangeSampleTrackFlag();
}

void VisualizationPanel::syncArrangeSampleTrackFlag()
{
    if (mpcPadDeck == nullptr)
        return;

    bool isSelectedMpcSampleTrack = false;
    if (currentTab == 0 && selectedTrackIndex >= 0)
    {
        auto& ps = appState.getProjectState();
        auto trackNode = ps.findTrackNode(selectedTrackIndex);
        if (trackNode.isValid() && !Project::ProjectState::isAudioTrack(trackNode))
        {
            const auto instId = trackNode.getProperty(Project::IDs::instrumentId).toString().trim();
            const int audioCh = trackNode.hasProperty(Project::IDs::midiChannel)
                ? juce::jlimit(0, 15, static_cast<int>(trackNode.getProperty(Project::IDs::midiChannel)))
                : juce::jlimit(0, 15, selectedTrackIndex);
            isSelectedMpcSampleTrack = instId.equalsIgnoreCase("mpc_pads")
                                       || instId.startsWithIgnoreCase("mpc_kit:")
                                       || audioEngine.isTrackMpcSampleOnly(audioCh);
        }
        else if (!trackNode.isValid() && selectedTrackIndex < trackInstrumentIds.size())
        {
            const auto& cachedInst = trackInstrumentIds.getReference(selectedTrackIndex);
            isSelectedMpcSampleTrack = cachedInst.equalsIgnoreCase("mpc_pads")
                                       || cachedInst.startsWithIgnoreCase("mpc_kit:");
        }
    }

    mpcPadDeck->setArrangeSampleTrackActive(isSelectedMpcSampleTrack);
}

bool VisualizationPanel::handlePadKeyPressed(const juce::KeyPress& key)
{
    if (mpcPadDeck == nullptr)
        return false;

    if ((currentTab == 1 && mpcPadDeckVisible)
        || mpcPadDeck->isChopPoppedOut()
        || mpcPadDeck->canAcceptKeyboardPadInput())
    {
        return mpcPadDeck->handleKeyPress(key);
    }
    return false;
}

void VisualizationPanel::handlePadKeyStateChanged()
{
    if (mpcPadDeck != nullptr)
        mpcPadDeck->keyStateChanged(false);
}

void VisualizationPanel::refreshMpcPadsFromProjectState()
{
    auto& state = appState.getProjectState();
    if (arrangementView)
        arrangementView->setProjectState(&state);
    if (pianoRoll)
        pianoRoll->setProjectState(&state);

    // Re-apply MPC Sample Track silence on any track saved with instrumentId == "mpc_pads"
    if (auto mixerNode = state.getMixerNode(); mixerNode.isValid())
    {
        for (const auto& child : mixerNode)
        {
            if (!child.hasType(Project::IDs::TRACK) || Project::ProjectState::isAudioTrack(child))
                continue;
            const int idx = (int)child.getProperty(Project::IDs::index, -1);
            if (idx < 0)
                continue;
            const auto instId = child.getProperty(Project::IDs::instrumentId).toString();
            const int audioCh = child.hasProperty(Project::IDs::midiChannel)
                ? juce::jlimit(0, 15, (int)child.getProperty(Project::IDs::midiChannel))
                : idx;
            if (instId == "mpc_pads")
            {
                audioEngine.setTrackMpcSampleOnly(audioCh, true);
                while (trackInstrumentIds.size() <= idx)
                    trackInstrumentIds.add("default_sine");
                trackInstrumentIds.set(idx, "mpc_pads");
                while (trackIsDrumKit.size() <= idx)
                    trackIsDrumKit.add(false);
                trackIsDrumKit.set(idx, true);
            }
        }
    }

    if (mpcPadDeck)
    {
        mpcPadDeck->setProjectState(&state);
        syncMpcPadDeckTrackContext();
    }
    updateDefaultSynthControlsVisibility();
    updatePianoRollDrumModeForCurrentSoloTrack();
    if (pianoRoll != nullptr)
        pianoRoll->repaint();
}

VisualizationPanel::~VisualizationPanel()
{
    stopTimer();
    stopStemAuditionIfActive();
    stopSynthAuditionIfActive();
    appState.getProjectState().removeStateListener(this);

    if (mpcPadDeck != nullptr)
    {
        if (auto* chopEditor = mpcPadDeck->getChopEditor())
            chopEditor->onRequestBrowserSync = nullptr;
    }
    if (studioBrowser != nullptr)
        studioBrowser->onSendSelectionToSamplerRequested = nullptr;

    if (synthInspector != nullptr)
    {
        synthInspector->setScopeSampleProvider({});
        synthInspector->setLiveMixActiveProvider({});
        synthInspector->onSwitchToLiveMixRequested = nullptr;
        synthInspector->onEngineSwitchRequested = nullptr;
        synthInspector->onBasicWaveformChanged = nullptr;
        synthInspector->onBasicParamLiveChanged = nullptr;
        synthInspector->onBasicParamCommitted = nullptr;
        synthInspector->onDeepParamLiveChanged = nullptr;
        synthInspector->onDeepParamCommitted = nullptr;
        synthInspector->onDrumCategoryChanged = nullptr;
        synthInspector->onDrumCategoryCommitted = nullptr;
        synthInspector->onDrumCategoryAuditionClicked = nullptr;
        synthInspector->onSynthAuditionTriggered = nullptr;
        synthInspector->onSynthAuditionStopped = nullptr;
        synthInspector->onOpenInstrumentDesignerRequested = nullptr;
        synthInspector->onPreferredHeightChanged = nullptr;
    }

    ExpansionBrowserPanel::setDefaultInstrumentDesignerHandler(nullptr);

    if (trackDeviceStrip != nullptr)
    {
        trackDeviceStrip->onFxParamLiveChanged = nullptr;
        trackDeviceStrip->onFxChainChanged = nullptr;
        trackDeviceStrip->onTargetBusSelected = nullptr;
        trackDeviceStrip->onOpenFullFxDrawerRequested = nullptr;
        trackDeviceStrip->onPreferredHeightChanged = nullptr;
    }

    if (audioStemInspector != nullptr)
    {
        audioStemInspector->onPopOutToggled = nullptr;
        audioStemInspector->onAuditionToggled = nullptr;
        audioStemInspector->onTransportLoopStemToggled = nullptr;
        audioStemInspector->onRefineStemRequested = nullptr;
        audioStemInspector->onOpenFxChainClicked = nullptr;
        audioStemInspector->onOpenInArrangeClicked = nullptr;
        audioStemInspector->onCollapsedToggled = nullptr;
        audioStemInspector->onChopPreviewRequested = nullptr;
        audioStemInspector->onChopPreviewSliceClicked = nullptr;
        audioStemInspector->onChopToPadsRequested = nullptr;
        audioStemInspector->onOpenInChopEditorRequested = nullptr;
    }
    cachedStemChopPreviewSample.reset();
    cachedStemChopPreviewSlices.clear();

    if (stemStudioPopOutWindow != nullptr)
    {
        stemStudioPopOutWindow->onWindowClosed = nullptr;
        stemStudioPopOutWindow->clearContentComponent();
        stemStudioPopOutWindow->setVisible(false);
        stemStudioPopOutWindow.reset();
    }

    if (stemStudioPopOutContent != nullptr)
    {
        stemStudioPopOutContent->onFxChainChanged = nullptr;
        stemStudioPopOutContent->onFxParamLiveChanged = nullptr;
        stemStudioPopOutContent->onOpenFullFxDrawerRequested = nullptr;
        stemStudioPopOutContent->onFxDrawerToggled = nullptr;
        stemStudioPopOutContent->detachHostedInspector();
        stemStudioPopOutContent.reset();
    }

    if (synthInspectorPopOutWindow != nullptr)
    {
        synthInspectorPopOutWindow->onWindowClosed = nullptr;
        synthInspectorPopOutWindow->clearContentComponent();
        synthInspectorPopOutWindow->setVisible(false);
        synthInspectorPopOutWindow.reset();
    }

    closeGrandInstrumentDesigner();

    if (neuralStemDialogWindow != nullptr)
    {
        neuralStemDialogWindow->setVisible(false);
        neuralStemDialogWindow.reset();
    }

    // Unregister from audio engine
    audioEngine.removeListener(this);
    audioEngine.removeVisualizationListener(this);
    
    if (arrangementView)
        arrangementView->removeListener(this);
    if (pianoRoll)
        pianoRoll->removeListener(this);
    if (mpcPadDeck)
        mpcPadDeck->removeListener(this);
    if (recentFiles)
        recentFiles->removeListener(this);
}

//==============================================================================
void VisualizationPanel::paint(juce::Graphics& g)
{
    // Background
    g.fillAll(AppColours::surface);
    
    // Tab bar background
    auto tabBar = getLocalBounds().removeFromTop(tabHeight);
    g.setColour(AppColours::surfaceAlt);
    g.fillRect(tabBar);
    
    // Border below tabs
    g.setColour(AppColours::border);
    g.drawHorizontalLine(tabHeight - 1, 0.0f, (float)getWidth());

    if (hasGenerationResultSummary)
    {
        auto summaryBounds = getLocalBounds().withTrimmedTop(tabHeight)
                                               .removeFromTop(generationResultSummaryHeight)
                                               .reduced(Layout::paddingMD, Layout::paddingSM);
        paintGenerationResultSummary(g, summaryBounds);
    }
}

void VisualizationPanel::resized()
{
    auto bounds = getLocalBounds();
    
    // Tab bar
    auto tabBar = bounds.removeFromTop(tabHeight);
    
    int tabWidth = 75;
    arrangeTab.setBounds(tabBar.removeFromLeft(tabWidth).reduced(2, 2));
    pianoRollTab.setBounds(tabBar.removeFromLeft(tabWidth).reduced(2, 2));
    waveformTab.setBounds(tabBar.removeFromLeft(tabWidth).reduced(2, 2));
    spectrumTab.setBounds(tabBar.removeFromLeft(tabWidth).reduced(2, 2));
    recentFilesTab.setBounds(tabBar.removeFromLeft(tabWidth).reduced(2, 2));
    browserTab.setBounds(tabBar.removeFromLeft(tabWidth).reduced(2, 2));
    
    // Compact Takes toggle chip (visible ONLY when current song has takes)
    if (takesToggleAvailable)
    {
        takesToggleButton.setVisible(true);
        takesToggleButton.setBounds(tabBar.removeFromRight(68).reduced(2, 3));
        tabBar.removeFromRight(4);
    }
    else
    {
        takesToggleButton.setVisible(false);
        takesToggleButton.setBounds(0, 0, 0, 0);
    }

    // Slice 12: Compact + Stem trigger button (56px, visible on Arrange tab next to Takes)
    if (currentTab == 0)
    {
        generateStemButton.setVisible(true);
        generateStemButton.setBounds(tabBar.removeFromRight(56).reduced(0, 3));
        tabBar.removeFromRight(4);
    }
    else
    {
        generateStemButton.setVisible(false);
        generateStemButton.setBounds(0, 0, 0, 0);
    }

    // Info label on right side of tab bar
    infoLabel.setBounds(tabBar.removeFromRight(juce::jmin(200, juce::jmax(0, tabBar.getWidth()))).reduced(4, 2));

    if (hasGenerationResultSummary)
        bounds.removeFromTop(generationResultSummaryHeight);
    
    // Content area
    // Needs enough vertical space for labels + visible slider tracks/thumbs.
    // (On high DPI, the previous 92px effectively collapsed slider hit targets.)
    const bool showDefaultSynth = defaultSynthGroup.isVisible();
    const bool showDockedInspector = !showDefaultSynth
        && synthInspector != nullptr
        && synthInspector->isVisible()
        && !synthInspector->isPoppedOut()
        && synthInspector->getParentComponent() == this;
    const bool showDockedAudioStemInspector = !showDefaultSynth
        && !showDockedInspector
        && currentTab == 0
        && audioStemInspector != nullptr
        && audioStemInspector->isVisible()
        && !audioStemInspector->isPoppedOut()
        && audioStemInspector->getParentComponent() == this
        && audioStemInspector->getLayoutMode() == UI::AudioStemInspector::LayoutMode::CompactDock;
    const bool showFullAudioStemInspector = (currentTab == 1)
        && audioStemInspector != nullptr
        && audioStemInspector->isVisible()
        && !audioStemInspector->isPoppedOut()
        && audioStemInspector->getParentComponent() == this
        && audioStemInspector->getLayoutMode() == UI::AudioStemInspector::LayoutMode::FullEditor;
    const bool showDeviceStrip = (currentTab == 0 || currentTab == 1)
        && !showFullAudioStemInspector
        && trackDeviceStrip != nullptr
        && trackDeviceStrip->isVisible();

    int synthStripHeight = 0;
    if (showDefaultSynth)
        synthStripHeight = 148;
    else if (showDockedInspector)
    {
        const int maxDockedH = juce::jmax(UI::ApolloSynthInspector::kExpandedHeight,
                                          juce::jmin(UI::ApolloSynthInspector::kDeepExpandedHeight,
                                                     getHeight() * 30 / 100));
        synthStripHeight = juce::jmin(synthInspector->getPreferredHeight(), maxDockedH);
    }
    else if (showDockedAudioStemInspector)
        synthStripHeight = audioStemInspector->getPreferredHeight();

    const int deviceStripHeight = showDeviceStrip
        ? juce::jlimit(UI::TrackDeviceStrip::kCollapsedHeight,
                       UI::TrackDeviceStrip::kDeepMaxHeight,
                       trackDeviceStrip->getPreferredHeight())
        : 0;

    const bool hasDockedTrackInspector = (showDefaultSynth || showDockedInspector || showDockedAudioStemInspector)
        && synthStripHeight > 0;
    const bool externalInspectorDockedBeside = (showDockedInspector || showDockedAudioStemInspector)
        && synthStripHeight > 0;
    if (trackDeviceStrip != nullptr
        && trackDeviceStrip->isExternalInspectorDocked() != externalInspectorDockedBeside)
    {
        trackDeviceStrip->setExternalInspectorDocked(externalInspectorDockedBeside);
    }
    const bool dockSideBySide = showDeviceStrip
        && !trackDeviceStrip->isCollapsed()
        && hasDockedTrackInspector
        && bounds.getWidth() >= 640;

    juce::Rectangle<int> synthArea;
    juce::Rectangle<int> deviceStripArea;

    if (dockSideBySide)
    {
        const int unifiedH = juce::jmax(synthStripHeight, deviceStripHeight);
        auto unifiedDock = bounds.removeFromBottom(unifiedH);
        const int totalW = unifiedDock.getWidth();
        const int leftW = juce::jlimit(380, juce::jmax(380, totalW - 260), totalW * 52 / 100);
        auto leftSlot = unifiedDock.removeFromLeft(leftW);
        synthArea = leftSlot.removeFromBottom(synthStripHeight);
        deviceStripArea = unifiedDock.removeFromBottom(deviceStripHeight);
    }
    else
    {
        if (showDeviceStrip && deviceStripHeight > 0)
            deviceStripArea = bounds.removeFromBottom(deviceStripHeight);
        if (hasDockedTrackInspector)
            synthArea = bounds.removeFromBottom(synthStripHeight);
    }

    auto contentArea = bounds;
    
    if (arrangementView)
        arrangementView->setBounds(contentArea);
    if (pianoRoll)
    {
        if (showFullAudioStemInspector)
        {
            pianoRoll->setBounds(contentArea);
            const int toolbarH = pianoRoll->getToolbarHeight();
            audioStemInspector->setBounds(contentArea.withTrimmedTop(toolbarH));
            audioStemInspector->toFront(false);
            if (mpcPadDeck != nullptr)
                mpcPadDeck->setVisible(false);
        }
        else if (currentTab == 1 && mpcPadDeckVisible && mpcPadDeck != nullptr)
        {
            auto splitArea = contentArea;
            const int totalW = splitArea.getWidth();
            int deckW = (totalW >= 540)
                ? juce::jlimit(296, 360, totalW * 34 / 100)
                : juce::jmin(260, totalW / 2);
            deckW = juce::jlimit(180, juce::jmax(180, totalW - 220), deckW);
            auto padArea = splitArea.removeFromRight(deckW);
            pianoRoll->setBounds(splitArea);
            mpcPadDeck->setBounds(padArea);
        }
        else
        {
            pianoRoll->setBounds(contentArea);
        }
    }
    if (waveform)
        waveform->setBounds(contentArea);
    if (spectrum && !spectrumPoppedOut)
        spectrum->setBounds(contentArea);
    spectrumPoppedOutLabel.setBounds(contentArea);
    if (recentFiles)
        recentFiles->setBounds(contentArea);
    if (studioBrowser && !browserPoppedOut)
        studioBrowser->setBounds(contentArea);
    browserPoppedOutLabel.setBounds(contentArea);

    if (showDefaultSynth && synthStripHeight > 0)
    {
        defaultSynthGroup.setBounds(synthArea.reduced(6, 4));

        auto inner = defaultSynthGroup.getBounds().reduced(12, 18);
        auto header = inner.removeFromTop(18);
        defaultSynthTitle.setBounds(header.removeFromLeft(240));

        // Layout controls in two rows with enough height for a draggable slider.
        const int rowGap = 10;
        const int rowHeight = juce::jmax(40, (inner.getHeight() - rowGap) / 2);
        auto row1 = inner.removeFromTop(rowHeight);
        inner.removeFromTop(rowGap);
        auto row2 = inner.removeFromTop(rowHeight);

        auto layoutLabeled = [](juce::Label& label, juce::Component& comp, juce::Rectangle<int> area) {
            auto top = area.removeFromTop(14);
            label.setBounds(top);
            comp.setBounds(area);
        };

        auto third1 = row1.getWidth() / 3;
        auto a1 = row1.removeFromLeft(third1);
        auto a2 = row1.removeFromLeft(third1);
        auto a3 = row1;

        layoutLabeled(defaultSynthWaveformLabel, defaultSynthWaveform, a1.reduced(6, 0));
        layoutLabeled(defaultSynthAttackLabel, defaultSynthAttack, a2.reduced(6, 0));
        layoutLabeled(defaultSynthReleaseLabel, defaultSynthRelease, a3.reduced(6, 0));

        auto third2 = row2.getWidth() / 3;
        auto b1 = row2.removeFromLeft(third2);
        auto b2 = row2.removeFromLeft(third2);
        auto b3 = row2;

        layoutLabeled(defaultSynthCutoffLabel, defaultSynthCutoff, b1.reduced(6, 0));
        layoutLabeled(defaultSynthLfoRateLabel, defaultSynthLfoRate, b2.reduced(6, 0));
        layoutLabeled(defaultSynthLfoDepthLabel, defaultSynthLfoDepth, b3.reduced(6, 0));
    }
    else if (showDockedInspector && synthStripHeight > 0)
    {
        synthInspector->setBounds(synthArea);
    }
    else if (showDockedAudioStemInspector && synthStripHeight > 0)
    {
        audioStemInspector->setBounds(synthArea);
    }

    if (showDeviceStrip && !deviceStripArea.isEmpty())
    {
        trackDeviceStrip->setBounds(deviceStripArea);
    }
}

void VisualizationPanel::paintGenerationResultSummary(juce::Graphics& g, juce::Rectangle<int> bounds) const
{
    if (bounds.isEmpty())
        return;

    const bool isBackendReference = generationResultSummary.playbackMode.containsIgnoreCase("backend");
    const auto accent = isBackendReference ? AppColours::success : AppColours::warning;

    auto outer = bounds.toFloat();
    g.setColour(AppColours::surfaceRaised.withAlpha(0.96f));
    g.fillRoundedRectangle(outer, Layout::borderRadiusLG);
    g.setColour(accent.withAlpha(0.62f));
    g.drawRoundedRectangle(outer.reduced(0.5f), Layout::borderRadiusLG, 1.0f);

    auto accentBar = bounds.reduced(Layout::paddingSM, Layout::paddingSM).removeFromLeft(4);
    g.setColour(accent.withAlpha(0.78f));
    g.fillRoundedRectangle(accentBar.toFloat(), Layout::borderRadiusSM);

    auto content = bounds.reduced(Layout::paddingLG, Layout::paddingMD);
    content.removeFromLeft(Layout::paddingMD);

    auto header = content.removeFromTop(20);
    auto titleArea = header.removeFromLeft(juce::jmin(180, header.getWidth() / 2));
    g.setColour(AppColours::textPrimary);
    g.setFont(juce::Font(Layout::fontSizeMD, juce::Font::bold));
    g.drawText("Last Generation", titleArea, juce::Justification::centredLeft, true);

    auto badgeArea = header;
    drawGenerationBadge(g, badgeArea, generationResultSummary.playbackMode, accent);
    drawGenerationBadge(g, badgeArea, generationResultSummary.stage.isNotEmpty() ? "Stage: " + generationResultSummary.stage : juce::String(), AppColours::secondary);
    drawGenerationBadge(g, badgeArea, generationResultSummary.renderer.isNotEmpty() ? "Renderer: " + generationResultSummary.renderer : juce::String(), AppColours::primaryLight);

    auto fileLine = content.removeFromTop(20);
    const auto fileName = generationResultSummary.fileName.isNotEmpty()
                              ? generationResultSummary.fileName
                              : juce::String("(output file not reported)");
    g.setColour(AppColours::textPrimary);
    g.setFont(juce::Font(Layout::fontSizeSM, juce::Font::bold));
    g.drawText("Output: " + fileName, fileLine, juce::Justification::centredLeft, true);

    if (content.getHeight() > 0)
    {
        const auto diagnostic = generationResultSummary.diagnosticLine.isNotEmpty()
                                    ? generationResultSummary.diagnosticLine
                                    : juce::String("Diagnostics: no compact render diagnostics reported");
        g.setColour(AppColours::textSecondary);
        g.setFont(juce::Font(Layout::fontSizeXS));
        g.drawText(diagnostic, content, juce::Justification::centredLeft, true);
    }
}

//==============================================================================
void VisualizationPanel::loadMidiFile(const juce::File& midiFile)
{
    DBG("VisualizationPanel::loadMidiFile: " << midiFile.getFullPathName());
    DBG("  AppState ProjectState address: " << juce::String::toHexString((juce::pointer_sized_int)&appState.getProjectState()));
    
    if (midiFile.existsAsFile())
    {
        // Load into piano roll (which updates ProjectState)
        if (pianoRoll)
        {
            DBG("  Calling pianoRoll->loadMidiFile...");
            pianoRoll->loadMidiFile(midiFile);
            DBG("  PianoRoll load complete");
        }
        
        // Check notes in ProjectState after import
        auto& ps = appState.getProjectState();
        auto notesNode = ps.getState().getChildWithName(Project::IDs::NOTES);
        DBG("  After import: NOTES node has " << notesNode.getNumChildren() << " children");
        
        // Rebind ArrangementView only if not already listening to ProjectState
        // (atomic importMidiFile() already refreshes bound ArrangementView once on NOTES swap).
        if (arrangementView && arrangementView->getProjectState() != &appState.getProjectState())
        {
            DBG("  Rebinding ArrangementView...");
            arrangementView->setProjectState(&appState.getProjectState());
            DBG("  ArrangementView rebound");
        }
        
        // Keep Piano Roll focused on Track 0 (clean single-track view) after loading a new song
        if (pianoRoll)
        {
            selectedTrackIndex = 0;
            pianoRoll->soloTrack(0);
            updatePianoRollDrumModeForCurrentSoloTrack();
            syncMpcPadDeckTrackContext();
        }

        // Switch to Arrange view to show all tracks
        showTab(0);
        DBG("  Switched to Arrange tab");
    }
    else
    {
        DBG("  ERROR: File doesn't exist");
    }
}

void VisualizationPanel::setOutputDirectory(const juce::File& directory)
{
    if (recentFiles)
        recentFiles->setOutputDirectory(directory);
    if (spectrum && directory.isDirectory())
        spectrum->setCustomCurvesDirectory(directory.getChildFile("tonal_curves"));
}

void VisualizationPanel::setSpectrumPoppedOut(bool poppedOut)
{
    if (spectrumPoppedOut == poppedOut || spectrum == nullptr)
        return;

    spectrumPoppedOut = poppedOut;
    if (poppedOut)
    {
        removeChildComponent(spectrum.get());
        spectrum->setPoppedOutState(true);
        spectrum->setVisible(true);
    }
    else
    {
        addChildComponent(*spectrum);
        spectrum->setPoppedOutState(false);
        spectrum->setVisible(currentTab == 3);
    }

    spectrumPoppedOutLabel.setVisible(spectrumPoppedOut && currentTab == 3);
    resized();
    repaint();
}

void VisualizationPanel::setBrowserPoppedOut(bool poppedOut)
{
    if (browserPoppedOut == poppedOut || studioBrowser == nullptr)
        return;

    browserPoppedOut = poppedOut;
    if (poppedOut)
    {
        removeChildComponent(studioBrowser.get());
        studioBrowser->setPoppedOutState(true);
        studioBrowser->setVisible(true);
    }
    else
    {
        addChildComponent(*studioBrowser);
        studioBrowser->setPoppedOutState(false);
        studioBrowser->setVisible(currentTab == 5);
    }

    browserPoppedOutLabel.setVisible(browserPoppedOut && currentTab == 5);
    resized();
    if (!poppedOut && studioBrowser->isActivated())
        studioBrowser->reattachWebViewsForNewPeer();
    repaint();
}

bool VisualizationPanel::openUrlInBrowserTab(const juce::String& url, const juce::String& title)
{
    if (studioBrowser == nullptr)
        return false;

    bool safe = false;
    const auto normalized = StudioBrowserComponent::normalizeUrl(url, safe);
    if (!safe || normalized.isEmpty())
        return false;

    if (studioBrowser->getSubTab() != StudioBrowserComponent::SubTab::Web)
        studioBrowser->setSubTab(StudioBrowserComponent::SubTab::Web);

    if (!studioBrowser->openUrlInNewTab(normalized, title))
        return false;

    if (browserPoppedOut)
    {
        if (!studioBrowser->isActivated())
            studioBrowser->activateBrowser();
        if (auto* topLevel = studioBrowser->getTopLevelComponent())
        {
            if (topLevel != getTopLevelComponent())
            {
                topLevel->setVisible(true);
                topLevel->toFront(true);
            }
        }
    }
    else
    {
        showBrowserTab();
    }

    return true;
}

bool VisualizationPanel::sendSelectionToSampler(const StudioBrowserComponent::SamplerCaptureSelection& sel)
{
    const auto trimmed = sel.url.trim();
    if (trimmed.isEmpty() || mpcPadDeck == nullptr)
        return false;

    showTab(1);
    if (pianoRoll != nullptr)
        pianoRoll->setPadDeckVisible(true);
    pianoRollPadDeckToggled(true);

    mpcPadDeck->showChopView();
    auto* chop = mpcPadDeck->getChopEditor();
    if (chop == nullptr)
        return false;

    chop->prefillYouTubeSection(trimmed, sel.startSeconds, sel.durationSeconds, sel.videoDurationSeconds);

    const double clampedStart = (std::isfinite(sel.startSeconds) && sel.startSeconds > 0.0) ? sel.startSeconds : 0.0;
    const double resolvedDur = chop->getYouTubeDurationSeconds();
    const juce::String msg = "Sent to Live Sampler: "
        + mmg::MpcSampleCaptureEngine::formatTimestamp(clampedStart) + " - "
        + mmg::MpcSampleCaptureEngine::formatTimestamp(clampedStart + resolvedDur)
        + " -> " + trimmed;
    infoLabel.setText(msg, juce::dontSendNotification);
    listeners.call([&msg](Listener& l) { l.statusMessageRequested(msg, false); });
    return true;
}

bool VisualizationPanel::sendUrlToSampler(const juce::String& url)
{
    const auto trimmed = url.trim();
    if (trimmed.isEmpty())
        return false;

    StudioBrowserComponent::SamplerCaptureSelection sel;
    sel.url = trimmed;
    sel.startSeconds = mmg::MpcSampleCaptureEngine::extractUrlStartSeconds(trimmed);
    sel.durationSeconds = 30.0;
    sel.hasExplicitStart = (sel.startSeconds > 0.0);
    sel.hasExplicitDuration = false;
    sel.videoDurationSeconds = 0.0;
    return sendSelectionToSampler(sel);
}

void VisualizationPanel::refreshRecentFiles()
{
    if (recentFiles)
        recentFiles->refresh();
}

void VisualizationPanel::showTab(int index)
{
    DBG("VisualizationPanel::showTab(" << index << ")");
    currentTab = juce::jlimit(0, numTabs - 1, index);
    
    // Update visibility
    if (arrangementView) arrangementView->setVisible(currentTab == 0);
    generateStemButton.setVisible(currentTab == 0);
    if (pianoRoll) pianoRoll->setVisible(currentTab == 1);
    if (mpcPadDeck) mpcPadDeck->setVisible(currentTab == 1 && mpcPadDeckVisible);
    if (waveform) waveform->setVisible(currentTab == 2);
    if (spectrum && !spectrumPoppedOut) spectrum->setVisible(currentTab == 3);
    spectrumPoppedOutLabel.setVisible(spectrumPoppedOut && currentTab == 3);
    if (recentFiles) recentFiles->setVisible(currentTab == 4);
    if (studioBrowser && !browserPoppedOut) studioBrowser->setVisible(currentTab == 5);
    browserPoppedOutLabel.setVisible(browserPoppedOut && currentTab == 5);
    if (currentTab == 5 && studioBrowser != nullptr)
        studioBrowser->activateBrowser();
    
    // Sync track count, active track focus, drum mode, and MPC pad routing when switching to Piano Roll
    if (currentTab == 1 && pianoRoll && arrangementView)
    {
        const int mixerCount = appState.getProjectState().getMixerNode().getNumChildren();
        const int trackCount = juce::jmax(arrangementView->getTrackList().getTrackCount(), mixerCount);
        pianoRoll->setTrackCount(trackCount);
        if (pianoRoll->getSoloedTrack() >= trackCount && trackCount > 0)
            pianoRoll->soloTrack(0);
        updatePianoRollDrumModeForCurrentSoloTrack();
        syncMpcPadDeckTrackContext();
    }

    syncArrangeSampleTrackFlag();

    resized();
    
    updateTabButtons();
    
    // Update info label based on tab
    switch (currentTab)
    {
        case 0:
            infoLabel.setText("Multi-track arrangement view", juce::dontSendNotification);
            break;
        case 1:
            infoLabel.setText("Hover notes for info", juce::dontSendNotification);
            break;
        case 2:
            infoLabel.setText("Real-time waveform", juce::dontSendNotification);
            break;
        case 3:
            infoLabel.setText("Tonal Balance & Dynamic EQ", juce::dontSendNotification);
            break;
        case 4:
            infoLabel.setText("", juce::dontSendNotification);
            break;
        case 5:
            infoLabel.setText("Studio Browser & Sandbox", juce::dontSendNotification);
            break;
    }
    
    repaint();

    updateDefaultSynthControlsVisibility();
}

void VisualizationPanel::setBPM(int bpm)
{
    if (pianoRoll)
        pianoRoll->setBPM(bpm);
    if (arrangementView)
        arrangementView->setBPM(bpm);
}

void VisualizationPanel::setGenre(const juce::String& genre)
{
    auto newTheme = GenreTheme::getThemeForGenre(genre);
    themeManager.transitionTo(newTheme, 0.5f);
    updateTheme();
    if (spectrum)
        spectrum->setGenreHint(genre);
    
    DBG("VisualizationPanel: Set genre theme to " << newTheme.name);
}

void VisualizationPanel::setGenerationResultSummary(const juce::String& playbackMode,
                                                    const juce::String& fileName,
                                                    const juce::String& renderer,
                                                    const juce::String& stage,
                                                    const juce::String& diagnosticLine)
{
    generationResultSummary.playbackMode = playbackMode.trim();
    generationResultSummary.fileName = fileName.trim();
    generationResultSummary.renderer = renderer.trim();
    generationResultSummary.stage = stage.trim();
    generationResultSummary.diagnosticLine = diagnosticLine.trim();
    hasGenerationResultSummary = true;

    resized();
    repaint();
}

void VisualizationPanel::clearGenerationResultSummary()
{
    generationResultSummary = {};
    hasGenerationResultSummary = false;

    resized();
    repaint();
}

void VisualizationPanel::setLoopRegion(double startSeconds, double endSeconds)
{
    if (pianoRoll)
        pianoRoll->setLoopRegion(startSeconds, endSeconds);
    if (arrangementView != nullptr && startSeconds >= 0.0 && endSeconds > startSeconds)
    {
        const double bpm = juce::jmax(20.0,
            audioEngine.getNativeBpm() > 0.0
                ? audioEngine.getNativeBpm()
                : static_cast<double>(appState.getBPM()));
        const double secPerBar = (60.0 / bpm) * 4.0;
        const int startBar1 = static_cast<int>(std::floor(startSeconds / secPerBar + 1.0e-4)) + 1;
        const int endBar1 = juce::jmax(startBar1, static_cast<int>(std::ceil(endSeconds / secPerBar - 1.0e-4)));
        const int startBar0 = juce::jmax(0, startBar1 - 1);
        const int endBar0 = juce::jmax(startBar0 + 1, endBar1);
        arrangementView->setLoopBarRangeFromExternal(startBar0, endBar0, audioEngine.isLooping());
    }
    syncAudioStemTransportLoopState();
}

void VisualizationPanel::clearLoopRegion()
{
    if (pianoRoll)
        pianoRoll->clearLoopRegion();
    if (arrangementView != nullptr)
        arrangementView->clearExternalLoopState();
    syncAudioStemTransportLoopState();
}

void VisualizationPanel::updateTabButtons()
{
    juce::Colour activeColour = AppColours::primary;
    juce::Colour inactiveColour = AppColours::surfaceAlt.darker(0.1f);
    juce::Colour activeTextColour = juce::Colours::white;
    juce::Colour inactiveTextColour = AppColours::textSecondary;
    
    auto styleTab = [&](juce::TextButton& tab, bool isActive) {
        tab.setColour(juce::TextButton::buttonColourId, 
                      isActive ? activeColour : inactiveColour);
        tab.setColour(juce::TextButton::textColourOnId, 
                      isActive ? activeTextColour : inactiveTextColour);
        tab.setColour(juce::TextButton::textColourOffId, 
                      isActive ? activeTextColour : inactiveTextColour);
        tab.repaint();
    };
    
    styleTab(arrangeTab, currentTab == 0);
    styleTab(pianoRollTab, currentTab == 1);
    styleTab(waveformTab, currentTab == 2);
    styleTab(spectrumTab, currentTab == 3);
    styleTab(recentFilesTab, currentTab == 4);
    styleTab(browserTab, currentTab == 5);
}

void VisualizationPanel::updateTheme()
{
    const auto& theme = themeManager.getTheme();
    
    if (waveform)
        waveform->setTheme(theme);
    if (spectrum)
        spectrum->setTheme(theme);
}

//==============================================================================
void VisualizationPanel::audioSamplesReady(const float* leftSamples, 
                                            const float* rightSamples, 
                                            int numSamples)
{
    // Called from audio thread - forward to visualizers
    if (waveform)
        waveform->pushSamples(leftSamples, rightSamples, numSamples);
    if (spectrum)
    {
        spectrum->setSampleRate(audioEngine.getSampleRate());
        spectrum->setDirectVocalTrackRms(audioEngine.getDirectVocalTrackRms());
        spectrum->pushSamples(leftSamples, rightSamples, numSamples);
    }
}

//==============================================================================
void VisualizationPanel::fileSelected(const juce::File& file)
{
    // If it's a MIDI file, load it into the piano roll
    // (We handle loading here, not in listeners, to avoid double-loading)
    if (file.hasFileExtension(".mid;.midi"))
    {
        loadMidiFile(file);
    }
    
    // Forward to our listeners AFTER loading so they get the updated state
    listeners.call([&file](Listener& l) { l.fileSelected(file); });
}

void VisualizationPanel::analyzeFileRequested(const juce::File& file)
{
    // Forward to our listeners
    listeners.call([&file](Listener& l) { l.analyzeFileRequested(file); });
}

void VisualizationPanel::importAudioToTrackRequested(const juce::File& audioFile,
                                                     bool atPlayhead,
                                                     bool copyToImports)
{
    listeners.call([&audioFile, atPlayhead, copyToImports](Listener& l) {
        l.importAudioToTrackRequested(audioFile, atPlayhead, copyToImports);
    });
}

void VisualizationPanel::loadAudioAsMasterReferenceRequested(const juce::File& audioFile)
{
    listeners.call([&audioFile](Listener& l) {
        l.loadAudioAsMasterReferenceRequested(audioFile);
    });
}

void VisualizationPanel::chopAudioFileToPadsRequested(const juce::File& audioFile,
                                                      int chopModeId,
                                                      bool openChopEditor)
{
    if (!audioFile.existsAsFile())
        return;

    auto sample = lookupOrDecodeAudioFileZeroCopy(audioFile);
    if (sample == nullptr || sample->lengthInSamples <= 0)
        return;

    const double projectBpm = juce::jmax(20.0,
        audioEngine.getNativeBpm() > 0.0
            ? audioEngine.getNativeBpm()
            : static_cast<double>(appState.getBPM()));

    mmg::StemChopRequest req;
    switch (chopModeId)
    {
        case 1: req.mode = mmg::StemChopMode::Transient; break;
        case 2: req.mode = mmg::StemChopMode::BarQuarter; break;
        case 3: req.mode = mmg::StemChopMode::BarHalf; break;
        case 4: req.mode = mmg::StemChopMode::BarFull; break;
        default: req.mode = mmg::StemChopMode::Equal16; break;
    }
    req.useLoopRegion = false;
    req.projectBpm = projectBpm;
    req.maxSlices = 16;
    req.snapZeroCrossings = true;

    const auto slices = mmg::MpcSampleChopper::chopWindow(sample->getBuffer(),
                                                          sample->sampleRate,
                                                          sample->lengthInSamples,
                                                          req);
    if (slices.empty())
        return;

    const juce::String displayName = audioFile.getFileNameWithoutExtension().isNotEmpty()
        ? audioFile.getFileNameWithoutExtension()
        : audioFile.getFileName();

    if (openChopEditor)
    {
        stopStemAuditionIfActive();
        clearStemChopPreviewCache();
        const juce::String summary = "Chop Editor: " + displayName + " (" + juce::String((int)slices.size()) + " slices)";
        if (mpcPadDeck != nullptr)
            mpcPadDeck->openChopViewWithSharedSample(sample, slices, projectBpm, summary);
        mpcPadDeckVisible = true;
        showTab(1);
        if (pianoRoll != nullptr)
            pianoRoll->setPadDeckVisible(true);
        pianoRollPadDeckToggled(true);
        infoLabel.setText(summary, juce::dontSendNotification);
        return;
    }

    mmg::MpcChopApplyOptions applyOpts;
    applyOpts.startPadIndex = 0;
    applyOpts.muteGroup = 1;
    applyOpts.playMode = mmg::MpcPadPlayMode::OneShot;
    applyOpts.bakedGainDb = 0.0f;
    applyOpts.bakedReverse = false;

    const juce::String summary = "Chopped " + displayName + " -> " + juce::String((int)slices.size()) + " MPC Pads";
    commitSharedSampleChopsToPads(sample, slices, applyOpts, displayName, summary);
}

void VisualizationPanel::pianoRollNoteHovered(const MidiNoteEvent* note)
{
    if (currentTab == 1)
    {
        if (note != nullptr)
        {
            juce::String info = MidiNoteEvent::getNoteName(note->noteNumber);
            info += " | Vel: " + juce::String(note->velocity);
            info += " | Track " + juce::String(note->trackIndex + 1);
            infoLabel.setText(info, juce::dontSendNotification);
        }
        else
        {
            infoLabel.setText("Hover notes for info", juce::dontSendNotification);
        }
    }
}

void VisualizationPanel::pianoRollSeekRequested(double positionSeconds)
{
    DBG("Piano roll seek to: " << positionSeconds << "s");
}

void VisualizationPanel::pianoRollSoloTrackChanged(int soloedTrack)
{
    if (soloedTrack != selectedTrackIndex)
        stopSynthAuditionIfActive();
    if (stemAuditionSnapshot.active && soloedTrack != stemAuditionSnapshot.projectTrackIndex)
        stopStemAuditionIfActive();

    // When the user selects a specific track in the Piano Roll, treat it as the active track
    // for Default Synth / Audio Stem Inspector controls, MPC Pad Deck routing, and per-track UI context.
    if (soloedTrack >= 0)
    {
        selectedTrackIndex = soloedTrack;
        if (appState.getProjectState().isTrackAudio(soloedTrack))
        {
            updateDefaultSynthControlsVisibility();
            infoLabel.setText("Audio / Stem Inspector", juce::dontSendNotification);
            return;
        }

        updateDefaultSynthControlsVisibility();
        syncDefaultSynthControlsFromProject(soloedTrack);
        applyDefaultSynthControlsToEngine(soloedTrack);
        updatePianoRollDrumModeForCurrentSoloTrack();
    }
    else
    {
        updateDefaultSynthControlsVisibility();
    }
    syncMpcPadDeckTrackContext();
    if (soloedTrack >= 0)
        syncMidiRecordPillToFocusedTrack(soloedTrack);
}

void VisualizationPanel::pianoRollPadDeckToggled(bool visible)
{
    mpcPadDeckVisible = visible;
    if (mpcPadDeck)
        mpcPadDeck->setVisible(currentTab == 1 && mpcPadDeckVisible);

    syncMpcPadDeckTrackContext();
    resized();
    repaint();
}

void VisualizationPanel::mpcPadNoteRecorded(int midiNote, int velocity)
{
    if (pianoRoll)
        pianoRoll->insertNoteAtPlayhead(midiNote, velocity);
}

void VisualizationPanel::mpcPadHeldNoteCommitted(int midiNote,
                                                 int velocity,
                                                 double startBeats,
                                                 double lengthBeats,
                                                 bool advanceStoppedPlayhead)
{
    if (pianoRoll)
        pianoRoll->commitHeldRecordedNote(midiNote, velocity, startBeats, lengthBeats, advanceStoppedPlayhead);
}

void VisualizationPanel::mpcPadLiveHoldPreviewsChanged(const std::vector<MpcPadDeckComponent::LiveRecordedHoldPreview>& previews)
{
    if (!pianoRoll)
        return;

    std::vector<PianoRollComponent::LiveRecordedNotePreview> converted;
    converted.reserve(previews.size());
    for (const auto& p : previews)
        converted.push_back({ p.midiNote, p.startBeats, p.lengthBeats });
    pianoRoll->setLiveRecordedNotePreviews(converted);
}

double VisualizationPanel::mpcPadRequestStepRecordAnchorBeat()
{
    return pianoRoll ? pianoRoll->getStepRecordAnchorBeat() : -1.0;
}

double VisualizationPanel::mpcPadRequestGridStepBeats()
{
    return pianoRoll ? pianoRoll->getGridStepBeats() : 0.25;
}

int VisualizationPanel::mpcPrepareTrackForChopApply(const juce::String& sampleName, bool createNewSampleTrack)
{
    mpcChopsAppliedToTrack(sampleName, createNewSampleTrack);

    const int projTrack = (pianoRoll != nullptr && pianoRoll->getSoloedTrack() >= 0)
        ? pianoRoll->getSoloedTrack()
        : juce::jmax(0, selectedTrackIndex);

    int audioTrack = projTrack;
    auto trackNode = appState.getProjectState().getTrackNode(projTrack);
    if (trackNode.isValid() && trackNode.hasProperty(Project::IDs::midiChannel))
        audioTrack = juce::jlimit(0, 15, (int)trackNode.getProperty(Project::IDs::midiChannel));

    return juce::jlimit(0, 15, audioTrack);
}

void VisualizationPanel::mpcPadRecordOverdubStateChanged(int projectTrackIndex, bool rec, bool ovr)
{
    if (isSyncingMidiRecordState)
        return;

    const bool wasArmed = lastMidiRecordArmed;
    const bool isNowArmed = rec || ovr;
    lastMidiRecordArmed = isNowArmed;

    {
        juce::ScopedValueSetter<bool> guard(isSyncingMidiRecordState, true);
        if (arrangementView != nullptr)
        {
            arrangementView->setMidiTrackRecordOverdubState(
                isNowArmed ? projectTrackIndex : -1,
                rec,
                ovr);
        }
    }

    if (wasArmed && !isNowArmed)
        notifyMidiRecordDisarmed();
}

void VisualizationPanel::mpcChopsAppliedToTrack(const juce::String& sampleName, bool createNewSampleTrack)
{
    auto& state = appState.getProjectState();
    const juce::String cleanSample = sampleName.trim();
    const juce::String sampleTrackName = cleanSample.isNotEmpty()
        ? ("Sample: " + cleanSample.substring(0, 20))
        : juce::String("Sample Pad Track");

    // Never overwrite a linear Audio Track with an MPC Sample MIDI track
    const int activeProjTrack = (pianoRoll && pianoRoll->getSoloedTrack() >= 0)
        ? pianoRoll->getSoloedTrack()
        : juce::jmax(0, selectedTrackIndex);
    if (!createNewSampleTrack && state.isTrackAudio(activeProjTrack))
        createNewSampleTrack = true;

    if (createNewSampleTrack && arrangementView != nullptr)
    {
        // Pick the first free 0-based MIDI channel (0..15), preferring non-drum channels first
        std::array<bool, 16> usedCh {};
        if (auto mixerNode = state.getMixerNode(); mixerNode.isValid())
        {
            for (const auto& child : mixerNode)
            {
                if (!child.hasType(Project::IDs::TRACK) || Project::ProjectState::isAudioTrack(child))
                    continue;
                const int idx = (int)child.getProperty(Project::IDs::index, -1);
                const int ch = child.hasProperty(Project::IDs::midiChannel)
                    ? juce::jlimit(0, 15, (int)child.getProperty(Project::IDs::midiChannel))
                    : juce::jlimit(0, 15, juce::jmax(0, idx));
                usedCh[(size_t)ch] = true;
            }
        }

        int freeCh = -1;
        for (int ch = 0; ch < 16; ++ch)
        {
            if (ch != 9 && !usedCh[(size_t)ch])
            {
                freeCh = ch;
                break;
            }
        }
        if (freeCh < 0 && !usedCh[9])
            freeCh = 9;
        if (freeCh < 0)
            freeCh = 15;

        auto& trackList = arrangementView->getTrackList();
        trackList.addTrack(UI::TrackType::MIDI, sampleTrackName);
        const int newTrackIdx = trackList.getTrackCount() - 1;

        auto newTrackNode = state.getTrackNode(newTrackIdx);
        if (newTrackNode.isValid())
        {
            newTrackNode.setProperty(Project::IDs::name, sampleTrackName, nullptr);
            newTrackNode.setProperty(Project::IDs::midiChannel, freeCh, nullptr);
            newTrackNode.setProperty(Project::IDs::instrumentId, "mpc_pads", nullptr);
            if (cleanSample.isNotEmpty())
                newTrackNode.setProperty(Project::IDs::mpcKitName, cleanSample, nullptr);
            if (newTrackNode.hasProperty(Project::IDs::mpcKitPath))
                newTrackNode.removeProperty(Project::IDs::mpcKitPath, nullptr);
        }

        if (auto* hdr = trackList.getTrackHeader(newTrackIdx))
        {
            hdr->setTrackName(sampleTrackName);
            hdr->setSelectedInstrument("mpc_pads");
        }

        audioEngine.setTrackMpcSampleOnly(freeCh, true);
        audioEngine.setMpcPadPlaybackTrack(freeCh);
        audioEngine.setMpcPadMidiTrack(freeCh);

        while (trackIsDrumKit.size() <= newTrackIdx)
            trackIsDrumKit.add(false);
        trackIsDrumKit.set(newTrackIdx, true);

        while (trackInstrumentIds.size() <= newTrackIdx)
            trackInstrumentIds.add("default_sine");
        trackInstrumentIds.set(newTrackIdx, "mpc_pads");

        selectedTrackIndex = newTrackIdx;
        if (pianoRoll != nullptr)
        {
            pianoRoll->setTrackCount(trackList.getTrackCount());
            pianoRoll->soloTrack(newTrackIdx);
        }
        trackList.selectTrack(newTrackIdx);

        // Link directly into current Apollo song playback if a Master WAV is loaded alongside MIDI
        if (audioEngine.hasAudioFileLoaded() && audioEngine.hasMidiLoaded() && !audioEngine.isPreferLiveTracksMix())
        {
            if (onPlaybackModeToggled)
            {
                onPlaybackModeToggled(true);
            }
            else
            {
                audioEngine.setPreferLiveTracksMix(true);
                appState.getProjectState().setPreferLiveMix(true);
                setMasterWavPlaybackMode(false);
            }
        }

        updateDefaultSynthControlsVisibility();
        updatePianoRollDrumModeForCurrentSoloTrack();
        syncMpcPadDeckTrackContext();
        if (pianoRoll != nullptr)
            pianoRoll->repaint();
        return;
    }

    // Applying onto active track: if it is still on Default (Sine), promote it to MPC Sample Track
    // so Pad Mute never falls through to the Default Sine synth!
    const int projTrack = (pianoRoll && pianoRoll->getSoloedTrack() >= 0)
        ? pianoRoll->getSoloedTrack()
        : juce::jmax(0, selectedTrackIndex);

    int audioTrack = projTrack;
    auto trackNode = state.getTrackNode(projTrack);
    if (trackNode.isValid())
    {
        if (trackNode.hasProperty(Project::IDs::midiChannel))
            audioTrack = juce::jlimit(0, 15, (int)trackNode.getProperty(Project::IDs::midiChannel));

        const auto curInst = trackNode.getProperty(Project::IDs::instrumentId).toString();
        if (curInst.isEmpty() || curInst == "default_sine" || curInst == "mpc_pads")
        {
            trackNode.setProperty(Project::IDs::instrumentId, "mpc_pads", nullptr);
            if (cleanSample.isNotEmpty())
                trackNode.setProperty(Project::IDs::mpcKitName, cleanSample, nullptr);
            audioEngine.setTrackMpcSampleOnly(audioTrack, true);

            const auto curName = trackNode.getProperty(Project::IDs::name).toString();
            if (cleanSample.isNotEmpty() && (curName.isEmpty() || curName.startsWith("Track ")))
            {
                trackNode.setProperty(Project::IDs::name, sampleTrackName, nullptr);
                if (arrangementView != nullptr)
                {
                    if (auto* hdr = arrangementView->getTrackList().getTrackHeader(projTrack))
                        hdr->setTrackName(sampleTrackName);
                }
            }

            if (arrangementView != nullptr)
            {
                if (auto* hdr = arrangementView->getTrackList().getTrackHeader(projTrack))
                    hdr->setSelectedInstrument("mpc_pads");
            }

            while (trackIsDrumKit.size() <= projTrack)
                trackIsDrumKit.add(false);
            trackIsDrumKit.set(projTrack, true);

            while (trackInstrumentIds.size() <= projTrack)
                trackInstrumentIds.add("default_sine");
            trackInstrumentIds.set(projTrack, "mpc_pads");
        }
    }

    audioEngine.setMpcPadPlaybackTrack(audioTrack);
    updateDefaultSynthControlsVisibility();
    updatePianoRollDrumModeForCurrentSoloTrack();
    syncMpcPadDeckTrackContext();
    if (pianoRoll != nullptr)
        pianoRoll->repaint();
}

void VisualizationPanel::mpcPadNotesBatchRecorded(const std::vector<mmg::MpcRecordedNoteEvent>& events,
                                                  bool startNewTransaction)
{
    if (pianoRoll)
        pianoRoll->insertRecordedNotesBatch(events, "MPC Note Repeat", startNewTransaction);
}

void VisualizationPanel::mpcQuantizeTrackRequested(mmg::MpcNoteRepeatDivision division, double swingPercent)
{
    if (pianoRoll)
        pianoRoll->quantizeActiveTrackNotes(division, swingPercent);
}

void VisualizationPanel::mpcPadStatusMessage(const juce::String& message)
{
    if (currentTab == 1)
        infoLabel.setText(message, juce::dontSendNotification);
}

void VisualizationPanel::transportStateChanged(mmg::AudioEngine::TransportState newState)
{
    if (newState == mmg::AudioEngine::TransportState::Stopped)
    {
        if (stemAuditionSnapshot.active && !isRestoringStemAudition)
            stopStemAuditionIfActive();
        if (activeSynthAuditionChannel >= 0 || activeSynthAuditionHold)
        {
            ++synthAuditionReleaseGen;
            activeSynthAuditionChannel = -1;
            activeSynthAuditionHold = false;
            if (synthInspector != nullptr && synthInspector->isAuditionHolding())
                synthInspector->setAuditionHolding(false);
        }
    }
}

void VisualizationPanel::mpcHardwareActionReceived(mmg::MpcHardwareAction action, int value, bool isPressed)
{
    if (!isPressed)
        return;

    using Action = mmg::MpcHardwareAction;
    switch (action)
    {
        case Action::Main:
            showTab(currentTab == 1 ? 0 : 1);
            infoLabel.setText(currentTab == 1 ? "MPC Main: Piano Roll" : "MPC Main: Arrange View", juce::dontSendNotification);
            break;

        case Action::Browse:
            if (!audioEngine.isMpcShiftHeld())
            {
                showTab(4); // Files / Browser tab
                infoLabel.setText("MPC Browse: Files", juce::dontSendNotification);
            }
            break;

        case Action::TrackSelect:
        {
            const int trackCount = arrangementView ? arrangementView->getTrackList().getTrackCount() : 0;
            if (trackCount > 0)
            {
                const int cur = juce::jlimit(0, trackCount - 1, selectedTrackIndex);
                const int dir = audioEngine.isMpcShiftHeld() ? -1 : 1;
                const int nextTrack = (cur + dir + trackCount) % trackCount;
                arrangementView->getTrackList().selectTrack(nextTrack);
                arrangementTrackSelected(nextTrack);
                infoLabel.setText("MPC Track: " + juce::String(nextTrack + 1) + "/" + juce::String(trackCount),
                                  juce::dontSendNotification);
            }
            break;
        }

        case Action::PadMute:
        {
            if (audioEngine.isMpcShiftHeld())
            {
                // AudioEngine authoritatively unmuted all pads if any were muted (value != 0).
                // Only toggle active track Solo when no pads were muted (value == 0).
                if (value != 0)
                {
                    infoLabel.setText("MPC Shift+Pad Mute: All Pads Unmuted", juce::dontSendNotification);
                    break;
                }

                const int trackCount = arrangementView ? arrangementView->getTrackList().getTrackCount() : 0;
                if (trackCount > 0)
                {
                    const int idx = juce::jlimit(0, trackCount - 1, selectedTrackIndex);
                    auto trackNode = appState.getProjectState().getTrackNode(idx);
                    if (trackNode.isValid())
                    {
                        const bool nextSolo = !(bool)trackNode.getProperty(Project::IDs::solo, false);
                        appState.getProjectState().setTrackSolo(idx, nextSolo);
                        if (Project::ProjectState::isAudioTrack(trackNode))
                        {
                            const int audioTrackId = (int)trackNode.getProperty(Project::IDs::audioTrackId, -1);
                            if (audioTrackId > 0)
                                audioEngine.getAudioTrackEngine().setTrackSolo(audioTrackId, nextSolo);
                        }
                        else
                        {
                            const int midiCh = trackNode.hasProperty(Project::IDs::midiChannel)
                                ? (int)trackNode.getProperty(Project::IDs::midiChannel)
                                : idx;
                            if (auto* t = audioEngine.getTrack(midiCh))
                                t->setSolo(nextSolo);
                        }
                        infoLabel.setText("MPC Track " + juce::String(idx + 1) + (nextSolo ? " Solo ON" : " Solo OFF"),
                                          juce::dontSendNotification);
                    }
                }
            }
            else
            {
                // Live Pad Mute mode on Akai MPC Studio Mk2 is toggled authoritatively in AudioEngine
                infoLabel.setText(audioEngine.isMpcPadMuteMode()
                                      ? "MPC Pad Mute Mode: ON (tap pads to mute/unmute)"
                                      : "MPC Pad Mute Mode: OFF",
                                  juce::dontSendNotification);
            }
            break;
        }

        case Action::Locate:
            infoLabel.setText("MPC Locate: 0.00s", juce::dontSendNotification);
            break;

        case Action::JogPress:
        {
            if (audioEngine.isMpcShiftHeld())
            {
                if (audioEngine.isPlaying())
                    audioEngine.pause();
                else
                    audioEngine.play();
                infoLabel.setText(audioEngine.isPlaying() ? "MPC Play" : "MPC Pause", juce::dontSendNotification);
            }
            else
            {
                if (currentTab != 1)
                    showTab(1);
                const bool nextVisible = !mpcPadDeckVisible;
                if (pianoRoll)
                    pianoRoll->setPadDeckVisible(nextVisible);
                pianoRollPadDeckToggled(nextVisible);
                infoLabel.setText(nextVisible ? "MPC Pad Deck: Open" : "MPC Pad Deck: Hidden",
                                  juce::dontSendNotification);
            }
            break;
        }

        case Action::Undo:
            if (audioEngine.isMpcShiftHeld())
            {
                appState.getProjectState().redo();
                infoLabel.setText("MPC Redo", juce::dontSendNotification);
            }
            else
            {
                appState.getProjectState().undo();
                infoLabel.setText("MPC Undo", juce::dontSendNotification);
            }
            break;

        case Action::JogWheelDelta:
        {
            const double stepSec = 0.5 * (double)value;
            const double curPos = audioEngine.getPlaybackPosition();
            const double totalLen = audioEngine.getTotalDuration();
            const double nextPos = (totalLen > 0.0)
                ? juce::jlimit(0.0, totalLen, curPos + stepSec)
                : juce::jmax(0.0, curPos + stepSec);
            audioEngine.setPlaybackPosition(nextPos);
            infoLabel.setText("MPC Jog: " + juce::String(nextPos, 2) + "s", juce::dontSendNotification);
            break;
        }

        default:
            break;
    }
}

void VisualizationPanel::arrangementTrackSelected(int trackIndex)
{
    if (trackIndex != selectedTrackIndex)
        stopSynthAuditionIfActive();
    if (stemAuditionSnapshot.active && trackIndex != stemAuditionSnapshot.projectTrackIndex)
        stopStemAuditionIfActive();

    selectedTrackIndex = trackIndex;
    if (appState.getProjectState().isTrackAudio(trackIndex))
    {
        if (pianoRoll != nullptr && pianoRoll->getSoloedTrack() >= 0)
            pianoRoll->soloTrack(trackIndex);
        updateDefaultSynthControlsVisibility();
        syncArrangeSampleTrackFlag();
        return;
    }

    updateDefaultSynthControlsVisibility();
    syncArrangeSampleTrackFlag();

    // Sync Default Synth controls from saved per-track state
    syncDefaultSynthControlsFromProject(trackIndex);
    applyDefaultSynthControlsToEngine(trackIndex);

    if (!pianoRoll)
        return;

    pianoRoll->setAuditionTrackIndex(trackIndex);

    // Keep Piano Roll single-track focus synchronized with the selected track in Arrange
    // (unless the user explicitly chose "All Tracks (Overlay)").
    if (pianoRoll->getSoloedTrack() >= 0)
    {
        pianoRoll->soloTrack(trackIndex);
        updatePianoRollDrumModeForCurrentSoloTrack();
    }
    else
    {
        const bool isKit = (trackIndex >= 0 && trackIndex < trackIsDrumKit.size()) ? trackIsDrumKit[trackIndex] : false;
        pianoRoll->setDrumMode(isKit);
    }

    syncMpcPadDeckTrackContext();
    syncMidiRecordPillToFocusedTrack(trackIndex);
}

void VisualizationPanel::arrangementTrackPianoRollRequested(int trackIndex)
{
    DBG("ArrangementView requested Piano Roll for track " << trackIndex);

    if (trackIndex != selectedTrackIndex)
        stopSynthAuditionIfActive();
    if (stemAuditionSnapshot.active && trackIndex != stemAuditionSnapshot.projectTrackIndex)
        stopStemAuditionIfActive();

    selectedTrackIndex = trackIndex;

    // Switch to Piano Roll tab and focus the requested track (Audio/Stem tracks open FullEditor AudioStemInspector)
    showTab(1);  // Piano Roll is tab 1
    
    if (pianoRoll)
        pianoRoll->soloTrack(trackIndex);

    if (appState.getProjectState().isTrackAudio(trackIndex))
    {
        updateDefaultSynthControlsVisibility();
        infoLabel.setText("Audio / Stem Inspector - Track " + juce::String(trackIndex + 1),
                          juce::dontSendNotification);
        return;
    }

    if (pianoRoll)
    {
        updatePianoRollDrumModeForCurrentSoloTrack();
        syncMpcPadDeckTrackContext();
        updateDefaultSynthControlsVisibility();
        infoLabel.setText("Editing Track " + juce::String(trackIndex + 1), juce::dontSendNotification);
    }
}

void VisualizationPanel::arrangementMidiClipPianoRollRequested(int trackIndex, double startBeats, double endBeats)
{
    arrangementTrackPianoRollRequested(trackIndex);
    if (pianoRoll != nullptr && !appState.getProjectState().isTrackAudio(trackIndex))
        pianoRoll->frameBeatRange(startBeats, endBeats);
}

void VisualizationPanel::scheduleMidiClipPlaybackSync()
{
    if (pendingMidiClipPlaybackSync)
        return;
    pendingMidiClipPlaybackSync = true;
    juce::Component::SafePointer<VisualizationPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis]() {
        if (safeThis == nullptr)
            return;
        safeThis->pendingMidiClipPlaybackSync = false;

        // Guard against clobbering active live Audio or MIDI recording mid-take
        if (safeThis->audioEngine.isAudioRecording()
            || (safeThis->audioEngine.isPlaying() && safeThis->isMidiRecordOrOverdubArmed()))
        {
            return;
        }

        auto compedMidi = safeThis->appState.getProjectState().exportCompedMidiFile();
        safeThis->audioEngine.updateMidiDataPreservingTransport(compedMidi);
    });
}

void VisualizationPanel::arrangementRegenerateRequested(int startBar, int endBar, const juce::StringArray& tracks)
{
    DBG("ArrangementView requested regeneration: bars " << startBar << "-" << endBar);
    
    // Forward to MainComponent via listener
    listeners.call([startBar, endBar, &tracks](Listener& l) {
        l.regenerateRequested(startBar, endBar, tracks);
    });
}

void VisualizationPanel::arrangementTrackInstrumentSelected(int trackIndex, const juce::String& instrumentId)
{
    DBG("Track " << trackIndex << " instrument selected: " << instrumentId);

    // Resolve audio MIDI channel for this project track
    int audioTrackIndex = trackIndex;
    auto trackNode = appState.getProjectState().getTrackNode(trackIndex);
    if (trackNode.isValid() && trackNode.hasProperty(Project::IDs::midiChannel))
        audioTrackIndex = juce::jlimit(0, 15, (int)trackNode.getProperty(Project::IDs::midiChannel));

    // Slice 18B: Intercept saved user Sample Kit selection ("mpc_kit:<fullPath>") locally
    if (instrumentId.startsWithIgnoreCase("mpc_kit:"))
    {
        const juce::File xpmFile(instrumentId.substring(8).trim());
        const auto res = audioEngine.loadMpcPadXpmKitForTrack(audioTrackIndex, xpmFile);
        if (!res.success)
        {
            const juce::String err = "Failed to load Sample Kit: "
                + (res.errorMessage.isNotEmpty() ? res.errorMessage : xpmFile.getFileName());
            infoLabel.setText(err, juce::dontSendNotification);
            listeners.call([&err](Listener& l) { l.statusMessageRequested(err, true); });
            return;
        }

        audioEngine.setTrackMpcSampleOnly(audioTrackIndex, true);
        audioEngine.setMpcPadPlaybackTrack(audioTrackIndex);
        if (audioEngine.hasAudioFileLoaded() && audioEngine.hasMidiLoaded() && !audioEngine.isPreferLiveTracksMix())
        {
            if (onPlaybackModeToggled)
            {
                onPlaybackModeToggled(true);
            }
            else
            {
                audioEngine.setPreferLiveTracksMix(true);
                appState.getProjectState().setPreferLiveMix(true);
                setMasterWavPlaybackMode(false);
            }
        }

        const juce::String kitName = res.programName.trim().isNotEmpty()
            ? res.programName.trim()
            : xpmFile.getFileNameWithoutExtension().trim();
        const juce::String kitPath = xpmFile.getFullPathName();

        std::array<mmg::MpcPadConfig, mmg::MpcPadSampler::numPads> padConfigs {};
        const auto& trackSampler = audioEngine.getMpcPadSamplerForTrack(audioTrackIndex);
        for (int p = 0; p < mmg::MpcPadSampler::numPads; ++p)
            padConfigs[(size_t)p] = trackSampler.getPadConfig(p);

        {
            juce::ScopedValueSetter<bool> padGuard(isUpdatingMpcPads, true);
            if (trackNode.isValid())
            {
                trackNode.setProperty(Project::IDs::instrumentId, "mpc_pads", nullptr);
                trackNode.setProperty(Project::IDs::mpcKitName, kitName, nullptr);
                trackNode.setProperty(Project::IDs::mpcKitPath, kitPath, nullptr);
            }
            appState.getProjectState().saveTrackMpcPads(trackIndex, padConfigs, kitName, kitPath, nullptr);
        }

        if (trackIndex >= 0)
        {
            while (trackIsDrumKit.size() <= trackIndex)
                trackIsDrumKit.add(false);
            trackIsDrumKit.set(trackIndex, true);

            while (trackInstrumentIds.size() <= trackIndex)
                trackInstrumentIds.add("default_sine");
            trackInstrumentIds.set(trackIndex, "mpc_pads");
        }

        if (trackIndex == selectedTrackIndex && !isUpdatingSynthInspector)
            updateDefaultSynthControlsVisibility();
        if (pianoRoll && pianoRoll->getSoloedTrack() == trackIndex)
        {
            updatePianoRollDrumModeForCurrentSoloTrack();
            pianoRoll->repaint();
        }

        if (trackIndex == selectedTrackIndex || (pianoRoll != nullptr && pianoRoll->getSoloedTrack() == trackIndex))
        {
            syncMpcPadDeckTrackContext();
            if (mpcPadDeck != nullptr)
            {
                juce::ScopedValueSetter<bool> padGuard(isUpdatingMpcPads, true);
                mpcPadDeck->savePadsToProjectState();
                mpcPadDeck->repaint();
            }
        }

        const juce::String msg = "Loaded Sample Kit: " + kitName + " (" + juce::String(res.padsLoaded) + " pads)";
        infoLabel.setText(msg, juce::dontSendNotification);
        listeners.call([&msg](Listener& l) { l.statusMessageRequested(msg, false); });
        return;
    }

    if (trackNode.isValid())
        trackNode.setProperty(Project::IDs::instrumentId, instrumentId.isEmpty() ? "default_sine" : instrumentId, nullptr);

    // Handle dedicated MPC Sample Track ("mpc_pads") locally without falling through to Default Sine
    if (instrumentId == "mpc_pads")
    {
        audioEngine.setTrackMpcSampleOnly(audioTrackIndex, true);
        audioEngine.setMpcPadPlaybackTrack(audioTrackIndex);
        if (audioEngine.hasAudioFileLoaded() && audioEngine.hasMidiLoaded() && !audioEngine.isPreferLiveTracksMix())
        {
            if (onPlaybackModeToggled)
            {
                onPlaybackModeToggled(true);
            }
            else
            {
                audioEngine.setPreferLiveTracksMix(true);
                appState.getProjectState().setPreferLiveMix(true);
                setMasterWavPlaybackMode(false);
            }
        }

        if (trackIndex >= 0)
        {
            while (trackIsDrumKit.size() <= trackIndex)
                trackIsDrumKit.add(false);
            trackIsDrumKit.set(trackIndex, true);

            while (trackInstrumentIds.size() <= trackIndex)
                trackInstrumentIds.add("default_sine");
            trackInstrumentIds.set(trackIndex, instrumentId);
        }

        if (trackIndex == selectedTrackIndex && !isUpdatingSynthInspector)
            updateDefaultSynthControlsVisibility();
        if (pianoRoll && pianoRoll->getSoloedTrack() == trackIndex)
        {
            updatePianoRollDrumModeForCurrentSoloTrack();
            pianoRoll->repaint();
        }
        syncMpcPadDeckTrackContext();
        return;
    }

    if (audioEngine.isTrackMpcSampleOnly(audioTrackIndex))
        audioEngine.setTrackMpcSampleOnly(audioTrackIndex, false);

    // Update local per-track mode (drum kit vs chromatic) so Piano Roll can label keys appropriately.
    bool isDrumKit = false;
    if (instrumentId.isNotEmpty() && instrumentId != "default_sine")
    {
        if (const auto* def = audioEngine.getInstrumentDefinition(instrumentId))
        {
            isDrumKit = (!def->isChromatic) || (def->category == "drums");
        }
        else
        {
            // Fallback heuristic if definition isn't available
            isDrumKit = instrumentId.containsIgnoreCase("drum") || instrumentId.containsIgnoreCase("kit");
        }
    }

    if (trackIndex >= 0)
    {
        while (trackIsDrumKit.size() <= trackIndex)
            trackIsDrumKit.add(false);
        trackIsDrumKit.set(trackIndex, isDrumKit);

        while (trackInstrumentIds.size() <= trackIndex)
            trackInstrumentIds.add("default_sine");
        trackInstrumentIds.set(trackIndex, instrumentId);
    }

    if (trackIndex == selectedTrackIndex && !isUpdatingSynthInspector)
        updateDefaultSynthControlsVisibility();

    // If the piano roll is currently editing this track, update labels immediately.
    if (pianoRoll && pianoRoll->getSoloedTrack() == trackIndex)
        updatePianoRollDrumModeForCurrentSoloTrack();

    syncArrangeSampleTrackFlag();
    
    // Forward to MainComponent via listener
    listeners.call([trackIndex, &instrumentId](Listener& l) {
        l.trackInstrumentSelected(trackIndex, instrumentId);
    });
}

void VisualizationPanel::updateDefaultSynthControlsVisibility()
{
    // Slice 16C: Legacy bare defaultSynthGroup stays hidden; Default Synth is unified into ApolloSynthInspector Basic mode.
    const bool shouldShow = false;

    if (defaultSynthGroup.isVisible() != shouldShow)
    {
        defaultSynthGroup.setVisible(shouldShow);
        defaultSynthTitle.setVisible(shouldShow);
        defaultSynthWaveform.setVisible(shouldShow);
        defaultSynthWaveformLabel.setVisible(shouldShow);
        defaultSynthAttack.setVisible(shouldShow);
        defaultSynthAttackLabel.setVisible(shouldShow);
        defaultSynthRelease.setVisible(shouldShow);
        defaultSynthReleaseLabel.setVisible(shouldShow);
        defaultSynthCutoff.setVisible(shouldShow);
        defaultSynthCutoffLabel.setVisible(shouldShow);
        defaultSynthLfoRate.setVisible(shouldShow);
        defaultSynthLfoRateLabel.setVisible(shouldShow);
        defaultSynthLfoDepth.setVisible(shouldShow);
        defaultSynthLfoDepthLabel.setVisible(shouldShow);

        resized();
    }

    refreshSynthInspectorFromProjectState();
    refreshAudioStemInspectorFromProjectState();
    refreshTrackDeviceStripFromProjectState();
}

void VisualizationPanel::refreshSynthInspectorFromProjectState()
{
    if (synthInspector == nullptr)
        return;
    ++synthInspectorRefreshCountForTest;

    const bool inRelevantTab = (currentTab == 0 || currentTab == 1);
    bool isStudioSynth = false;
    bool isBasicSynth = false;
    juce::String instrumentId;
    juce::String trackName;

    if (selectedTrackIndex >= 0)
    {
        auto& ps = appState.getProjectState();
        auto trackNode = ps.findTrackNode(selectedTrackIndex);
        if (trackNode.isValid())
        {
            if (!Project::ProjectState::isAudioTrack(trackNode))
            {
                instrumentId = trackNode.getProperty(Project::IDs::instrumentId).toString().trim();
                trackName = trackNode.getProperty(Project::IDs::name).toString().trim();
                isStudioSynth = mmg::ApolloAnalogSynth::isApolloStudioSynthId(instrumentId);
                isBasicSynth = (instrumentId.isEmpty() || instrumentId == "default_sine");
            }
        }
        else if (selectedTrackIndex < trackInstrumentIds.size())
        {
            instrumentId = trackInstrumentIds.getReference(selectedTrackIndex).trim();
            isStudioSynth = mmg::ApolloAnalogSynth::isApolloStudioSynthId(instrumentId);
            isBasicSynth = (instrumentId.isEmpty() || instrumentId == "default_sine");
        }
    }

    if (trackName.isEmpty() && selectedTrackIndex >= 0)
        trackName = "Track " + juce::String(selectedTrackIndex + 1);

    const bool shouldShow = (inRelevantTab || synthInspector->isPoppedOut())
        && (isStudioSynth || isBasicSynth)
        && selectedTrackIndex >= 0;

    bool needsLayout = false;

    if (shouldShow && isBasicSynth)
    {
        auto& ps = appState.getProjectState();
        auto trackNode = ps.findTrackNode(selectedTrackIndex);
        const int audioCh = resolveAudioChannelForProjectTrack(ps, selectedTrackIndex);

        int wfId = (audioCh >= 0)
            ? (static_cast<int>(audioEngine.getTrackDefaultSynthWaveform(audioCh)) + 1)
            : 1;
        float atk = (audioCh >= 0)
            ? audioEngine.getTrackDefaultSynthParam(audioCh, mmg::AudioEngine::DefaultSynthParam::AttackSeconds)
            : 0.001f;
        float dec = (audioCh >= 0)
            ? audioEngine.getTrackDefaultSynthParam(audioCh, mmg::AudioEngine::DefaultSynthParam::DecaySeconds)
            : 0.15f;
        float sus = (audioCh >= 0)
            ? audioEngine.getTrackDefaultSynthParam(audioCh, mmg::AudioEngine::DefaultSynthParam::SustainLevel)
            : 0.80f;
        float rel = (audioCh >= 0)
            ? audioEngine.getTrackDefaultSynthParam(audioCh, mmg::AudioEngine::DefaultSynthParam::ReleaseSeconds)
            : 0.20f;
        float cut = (audioCh >= 0)
            ? audioEngine.getTrackDefaultSynthParam(audioCh, mmg::AudioEngine::DefaultSynthParam::CutoffHz)
            : 16000.0f;
        float lfoRate = (audioCh >= 0)
            ? audioEngine.getTrackDefaultSynthParam(audioCh, mmg::AudioEngine::DefaultSynthParam::LfoRateHz)
            : 5.0f;
        float lfoDepth = (audioCh >= 0)
            ? audioEngine.getTrackDefaultSynthParam(audioCh, mmg::AudioEngine::DefaultSynthParam::LfoDepth)
            : 0.0f;

        if (trackNode.isValid() && !Project::ProjectState::isAudioTrack(trackNode))
        {
            if (trackNode.hasProperty(Project::IDs::defaultSynthWaveform))
                wfId = static_cast<int>(trackNode.getProperty(Project::IDs::defaultSynthWaveform));
            if (trackNode.hasProperty(Project::IDs::defaultSynthAttack))
                atk = static_cast<float>(static_cast<double>(trackNode.getProperty(Project::IDs::defaultSynthAttack)));
            if (trackNode.hasProperty(Project::IDs::defaultSynthDecay))
                dec = static_cast<float>(static_cast<double>(trackNode.getProperty(Project::IDs::defaultSynthDecay)));
            if (trackNode.hasProperty(Project::IDs::defaultSynthSustain))
                sus = static_cast<float>(static_cast<double>(trackNode.getProperty(Project::IDs::defaultSynthSustain)));
            if (trackNode.hasProperty(Project::IDs::defaultSynthRelease))
                rel = static_cast<float>(static_cast<double>(trackNode.getProperty(Project::IDs::defaultSynthRelease)));
            if (trackNode.hasProperty(Project::IDs::defaultSynthCutoff))
                cut = static_cast<float>(static_cast<double>(trackNode.getProperty(Project::IDs::defaultSynthCutoff)));
            if (trackNode.hasProperty(Project::IDs::defaultSynthLfoRate))
                lfoRate = static_cast<float>(static_cast<double>(trackNode.getProperty(Project::IDs::defaultSynthLfoRate)));
            if (trackNode.hasProperty(Project::IDs::defaultSynthLfoDepth))
                lfoDepth = static_cast<float>(static_cast<double>(trackNode.getProperty(Project::IDs::defaultSynthLfoDepth)));
        }

        {
            juce::ScopedValueSetter<bool> guard(isUpdatingSynthInspector, true);
            synthInspector->bindToBasicSynthTrack(selectedTrackIndex,
                                                  trackName,
                                                  wfId,
                                                  atk,
                                                  dec,
                                                  sus,
                                                  rel,
                                                  cut,
                                                  lfoRate,
                                                  lfoDepth);
            synthInspector->setScopeSampleProvider({});
        }

        if (!synthInspector->isPoppedOut())
        {
            if (!synthInspector->isVisible())
            {
                synthInspector->setVisible(true);
                needsLayout = true;
            }
        }
        else if (synthInspectorPopOutWindow != nullptr)
        {
            synthInspectorPopOutWindow->setName("Apollo Basic Synth - " + trackName);
        }
    }
    else if (shouldShow && isStudioSynth)
    {
        auto& ps = appState.getProjectState();
        const auto defaultArr = synthMacrosToArray(mmg::ApolloAnalogSynth::getPresetDefaultMacros(instrumentId));
        std::array<float, UI::ApolloSynthInspector::kNumMacros> currentArr = defaultArr;
        bool modified = ps.hasAnyTrackSynthMacros(selectedTrackIndex);
        for (int i = 0; i < UI::ApolloSynthInspector::kNumMacros; ++i)
        {
            currentArr[static_cast<size_t>(i)] = ps.getTrackSynthMacro(selectedTrackIndex, i, defaultArr[static_cast<size_t>(i)]);
            if (std::abs(currentArr[static_cast<size_t>(i)] - defaultArr[static_cast<size_t>(i)]) > 0.004f)
                modified = true;
        }

        juce::ScopedValueSetter<bool> guard(isUpdatingSynthInspector, true);
        synthInspector->bindToTrack(selectedTrackIndex, trackName, instrumentId, currentArr, defaultArr, modified);

        // Slice 11: Sync AI baseline macro markers + source pill and lock-free live scope tap
        auto trackNode = ps.findTrackNode(selectedTrackIndex);
        juce::String macroSource;
        std::optional<std::array<float, UI::ApolloSynthInspector::kNumMacros>> baselineOpt;
        if (trackNode.isValid() && !Project::ProjectState::isAudioTrack(trackNode))
        {
            macroSource = trackNode.getProperty(Project::IDs::synthMacroSource).toString().trim();
            const bool aiOrigin = macroSource.equalsIgnoreCase("ai") || macroSource.equalsIgnoreCase("ai+user");
            if (aiOrigin)
            {
                const juce::String baselineJson = trackNode.getProperty(Project::IDs::synthMacroAiBaseline).toString();
                baselineOpt = parseAiBaselineMacrosJson(baselineJson, defaultArr);
            }
        }
        synthInspector->setAiBaselineMacros(baselineOpt, macroSource);

        const int scopeAudioCh = resolveAudioChannelForProjectTrack(ps, selectedTrackIndex);
        if (scopeAudioCh >= 0)
        {
            synthInspector->setScopeSampleProvider([this, scopeAudioCh](float* dest, int numSamples) {
                return audioEngine.copyTrackSynthScopeSamples(scopeAudioCh, dest, numSamples);
            });
        }
        else
        {
            synthInspector->setScopeSampleProvider({});
        }

        // Slice 16C: Sync deep synth parameters & 6-category drum overrides from AudioEngine + ProjectState
        const juce::String deepJson = ps.getTrackSynthDeepParamsJson(selectedTrackIndex);
        std::unordered_map<std::string, float> deepVals;
        std::array<mmg::DrumCategoryOverride, mmg::ApolloAnalogSynth::kNumDrumCategories> drumOverrides {};
        if (scopeAudioCh >= 0 && audioEngine.isTrackUsingApolloAnalog(scopeAudioCh))
        {
            if (deepJson.isNotEmpty() && audioEngine.exportTrackSynthDeepParamsJson(scopeAudioCh).isEmpty())
                audioEngine.applyTrackSynthDeepParamsJson(scopeAudioCh, deepJson);

            for (int p = 0; p < mmg::ApolloAnalogSynth::kNumDeepParams; ++p)
            {
                const auto paramId = static_cast<mmg::SynthDeepParamId>(p);
                if (const char* key = mmg::ApolloAnalogSynth::getDeepParamKey(paramId))
                    deepVals[key] = audioEngine.getTrackSynthDeepParam(scopeAudioCh, paramId);
            }
            for (int c = 0; c < mmg::ApolloAnalogSynth::kNumDrumCategories; ++c)
                drumOverrides[static_cast<size_t>(c)] = audioEngine.getTrackDrumCategoryOverride(
                    scopeAudioCh, static_cast<mmg::DrumSynthCategory>(c));
        }
        overlayDeepParamsJsonIntoUiMaps(deepJson, deepVals, drumOverrides);
        if (!deepVals.empty())
            synthInspector->setDeepParamValues(deepVals);
        for (int c = 0; c < mmg::ApolloAnalogSynth::kNumDrumCategories; ++c)
        {
            const auto& ov = drumOverrides[static_cast<size_t>(c)];
            synthInspector->setDrumCategoryValues(c,
                                                  ov.model,
                                                  ov.tuneSemi,
                                                  ov.decayScale,
                                                  ov.snapAmt,
                                                  ov.toneOffset,
                                                  ov.levelDb,
                                                  ov.pan);
        }

        if (!synthInspector->isPoppedOut())
        {
            if (!synthInspector->isVisible())
            {
                synthInspector->setVisible(true);
                needsLayout = true;
            }
        }
        else if (synthInspectorPopOutWindow != nullptr)
        {
            synthInspectorPopOutWindow->setName("Apollo Studio Synth - " + trackName);
        }
    }
    else
    {
        synthInspector->setScopeSampleProvider({});
        if (synthInspector->isPoppedOut())
        {
            setSynthInspectorPoppedOut(false);
            needsLayout = true;
        }
        if (synthInspector->isVisible())
        {
            synthInspector->setVisible(false);
            needsLayout = true;
        }
    }

    if (needsLayout)
    {
        resized();
        repaint();
    }
}

void VisualizationPanel::openSynthInspectorForTrack(int trackIndex)
{
    if (trackIndex < 0)
        return;

    if (currentTab != 0 && currentTab != 1)
        showTab(0);

    arrangementTrackSelected(trackIndex);

    if (synthInspector != nullptr)
    {
        synthInspector->setCollapsed(false);
        refreshSynthInspectorFromProjectState();
        if (synthInspector->isPoppedOut() && synthInspectorPopOutWindow != nullptr)
        {
            synthInspectorPopOutWindow->setVisible(true);
            synthInspectorPopOutWindow->toFront(true);
        }
        else
        {
            resized();
            repaint();
            synthInspector->grabKeyboardFocus();
        }
    }
}

void VisualizationPanel::openGrandInstrumentDesignerForTrack(int trackIndex, const juce::String& initialPatchId)
{
    const int idx = juce::jmax(0, trackIndex);
    auto& ps = appState.getProjectState();
    auto trackNode = ps.findTrackNode(idx);
    const int audioCh = (trackNode.isValid() && trackNode.hasProperty(Project::IDs::midiChannel))
        ? juce::jlimit(0, 15, static_cast<int>(trackNode.getProperty(Project::IDs::midiChannel)))
        : juce::jlimit(0, 15, idx);
    const juce::String trackName = (trackNode.isValid() && trackNode.hasProperty(Project::IDs::name))
        ? trackNode.getProperty(Project::IDs::name).toString()
        : ("Track " + juce::String(idx + 1));

    // Resolve starting patch: explicit ID -> live track hybrid -> ProjectState JSON -> factory Grand Piano
    std::optional<mmg::HybridInstrumentPatch> startingPatch;
    if (initialPatchId.trim().isNotEmpty())
        startingPatch = mmg::HybridInstrumentPatch::resolveById(initialPatchId.trim());
    if (!startingPatch.has_value())
        startingPatch = audioEngine.getTrackHybridInstrumentPatch(audioCh);
    if (!startingPatch.has_value())
    {
        const auto savedJson = ps.getTrackHybridInstrumentJson(idx);
        if (savedJson.isNotEmpty())
            startingPatch = mmg::HybridInstrumentPatch::fromJsonString(savedJson);
    }
    if (!startingPatch.has_value())
    {
        const auto bank = mmg::HybridInstrumentPatch::getBuiltInFactoryPatches();
        startingPatch = bank.empty() ? mmg::HybridInstrumentPatch() : bank.front();
    }

    if (hybridDesigner == nullptr)
        hybridDesigner = std::make_unique<UI::GrandInstrumentDesignerComponent>();

    hybridDesigner->refreshTemplateList();
    hybridDesigner->bindToTrack(idx, trackName, *startingPatch);
    audioEngine.loadTrackHybridInstrument(audioCh, *startingPatch);

    juce::Component::SafePointer<VisualizationPanel> safeThis(this);

    hybridDesigner->onPatchLiveChanged = [safeThis, audioCh](const mmg::HybridInstrumentPatch& patch)
    {
        if (safeThis == nullptr)
            return;
        safeThis->audioEngine.updateTrackHybridInstrument(audioCh, patch);
    };

    hybridDesigner->onPatchCommitted = [safeThis, idx, audioCh](const mmg::HybridInstrumentPatch& patch)
    {
        if (safeThis == nullptr)
            return;
        safeThis->audioEngine.updateTrackHybridInstrument(audioCh, patch);
        auto& proj = safeThis->appState.getProjectState();
        proj.setTrackHybridInstrumentJson(idx, patch.toJsonString(false), true);
        proj.setInstrument(idx, patch.displayName, patch.id);
        safeThis->refreshTrackDeviceStripFromProjectState();
    };

    hybridDesigner->onSaveToCatalogRequested = [safeThis](const mmg::HybridInstrumentPatch& patch, juce::String& outMessage) -> bool
    {
        if (safeThis == nullptr)
            return false;
        const auto slug = mmg::HybridInstrumentPatch::slugify(patch.displayName);
        const auto outFile = mmg::HybridInstrumentPatch::getDefaultInstrumentsDir()
            .getChildFile(slug + ".apollo_inst");
        if (!mmg::HybridInstrumentPatch::saveToFile(patch, outFile))
        {
            outMessage = "Failed to save " + outFile.getFileName();
            return false;
        }
        auto& catalog = safeThis->audioEngine.getInstrumentCatalog();
        catalog.registerUserHybridPatch(patch, outFile);
        catalog.saveToDisk();

        // Immediately sync Track Header dropdowns & "Search Instruments..." without requiring restart
        std::vector<UI::InstrumentMenuItem> catalogMenuItems;
        const auto& allItems = catalog.getAllItems();
        catalogMenuItems.reserve(allItems.size());
        for (const auto& item : allItems)
        {
            UI::InstrumentMenuItem menuItem;
            menuItem.id = item.id;
            menuItem.name = item.displayName;
            menuItem.category = item.family;
            menuItem.collection = item.packName;
            catalogMenuItems.push_back(std::move(menuItem));
        }
        safeThis->setAdditionalInstrumentMenuItems(catalogMenuItems);

        outMessage = "Saved " + patch.id + " (" + outFile.getFileName() + ") and synced to Track Headers";
        return true;
    };

    hybridDesigner->onAuditionRequested = [safeThis, audioCh](int midiNote, bool chordMode, bool roundRobinBurst)
    {
        if (safeThis == nullptr)
            return;

        if (!roundRobinBurst)
        {
            safeThis->audioEngine.triggerTrackSynthAudition(audioCh, midiNote, 0.85f, chordMode);
            juce::Timer::callAfterDelay(650, [safeThis, audioCh]()
            {
                if (safeThis != nullptr)
                    safeThis->audioEngine.stopTrackSynthAudition(audioCh);
            });
            return;
        }

        // 4-note repeated-strike burst to clearly hear round-robin micro-variation & key-release noise
        for (int step = 0; step < 4; ++step)
        {
            const int startDelayMs = step * 240;
            const int stopDelayMs  = startDelayMs + 160;
            juce::Timer::callAfterDelay(startDelayMs, [safeThis, audioCh, midiNote]()
            {
                if (safeThis != nullptr)
                    safeThis->audioEngine.triggerTrackSynthAudition(audioCh, midiNote, 0.82f, false);
            });
            juce::Timer::callAfterDelay(stopDelayMs, [safeThis, audioCh]()
            {
                if (safeThis != nullptr)
                    safeThis->audioEngine.stopTrackSynthAudition(audioCh);
            });
        }
    };

    hybridDesigner->onAuditionStopped = [safeThis, audioCh]()
    {
        if (safeThis != nullptr)
            safeThis->audioEngine.stopTrackSynthAudition(audioCh);
    };

    hybridDesigner->setScopeSampleProvider([safeThis, audioCh](float* dest, int numSamples) -> bool
    {
        if (safeThis == nullptr)
            return false;
        return safeThis->audioEngine.copyTrackSynthScopeSamples(audioCh, dest, numSamples);
    });

    if (hybridDesignerWindow == nullptr)
    {
        hybridDesignerWindow = std::make_unique<FloatingToolWindow>(
            "Apollo Grand Instrument Designer - " + trackName,
            AppColours::surface,
            hybridDesigner.get());
        hybridDesignerWindow->setResizeLimits(780, 560, 1440, 960);
        hybridDesignerWindow->onWindowClosed = [safeThis]()
        {
            if (safeThis != nullptr)
                safeThis->closeGrandInstrumentDesigner();
        };
    }
    else
    {
        hybridDesignerWindow->setName("Apollo Grand Instrument Designer - " + trackName);
        hybridDesignerWindow->setContentNonOwned(hybridDesigner.get(), false);
    }

    hybridDesignerWindow->present(UI::GrandInstrumentDesignerComponent::kDefaultWidth,
                                  UI::GrandInstrumentDesignerComponent::kDefaultHeight,
                                  this);
    hybridDesigner->setVisible(true);
    hybridDesigner->resized();
}

void VisualizationPanel::closeGrandInstrumentDesigner()
{
    if (hybridDesigner != nullptr)
    {
        hybridDesigner->onPatchLiveChanged = nullptr;
        hybridDesigner->onPatchCommitted = nullptr;
        hybridDesigner->onSaveToCatalogRequested = nullptr;
        hybridDesigner->onAuditionRequested = nullptr;
        hybridDesigner->onAuditionStopped = nullptr;
        hybridDesigner->setScopeSampleProvider({});
    }
    if (hybridDesignerWindow != nullptr)
    {
        hybridDesignerWindow->onWindowClosed = nullptr;
        hybridDesignerWindow->clearContentComponent();
        hybridDesignerWindow->setVisible(false);
        hybridDesignerWindow.reset();
    }
}

void VisualizationPanel::setSynthInspectorPoppedOut(bool shouldPopOut)
{
    if (synthInspector == nullptr || isChangingSynthPopOut)
        return;

    juce::ScopedValueSetter<bool> popOutGuard(isChangingSynthPopOut, true);

    if (shouldPopOut)
    {
        if (synthInspector->isPoppedOut() && synthInspectorPopOutWindow != nullptr)
        {
            synthInspectorPopOutWindow->present(UI::ApolloSynthInspector::kPopOutWidth,
                                                UI::ApolloSynthInspector::kPopOutHeight,
                                                this);
            return;
        }

        removeChildComponent(synthInspector.get());
        synthInspector->setCollapsed(false);
        synthInspector->setPoppedOut(true);

        if (synthInspectorPopOutWindow == nullptr)
        {
            const juce::String title = "Apollo Studio Synth - "
                + (synthInspector->getBoundTrackName().isNotEmpty()
                       ? synthInspector->getBoundTrackName()
                       : juce::String("Track " + juce::String(selectedTrackIndex + 1)));
            synthInspectorPopOutWindow = std::make_unique<FloatingToolWindow>(
                title, AppColours::surface, synthInspector.get());
            synthInspectorPopOutWindow->setResizeLimits(480, 210, 1280, 720);
            juce::Component::SafePointer<VisualizationPanel> safeThis(this);
            synthInspectorPopOutWindow->onWindowClosed = [safeThis]() {
                if (safeThis != nullptr)
                    safeThis->setSynthInspectorPoppedOut(false);
            };
        }
        else
        {
            synthInspectorPopOutWindow->setContentNonOwned(synthInspector.get(), false);
        }

        synthInspectorPopOutWindow->present(UI::ApolloSynthInspector::kPopOutWidth,
                                            UI::ApolloSynthInspector::kPopOutHeight,
                                            this);
        synthInspector->setVisible(true);
        synthInspector->resized();

        resized();
        repaint();
    }
    else
    {
        const bool alreadyCleanlyDocked = !synthInspector->isPoppedOut()
            && synthInspectorPopOutWindow == nullptr
            && synthInspector->getParentComponent() == this;
        if (alreadyCleanlyDocked)
            return;

        stopSynthAuditionIfActive();

        // Keep callback closure alive on the stack if invoked from FloatingToolWindow::closeButtonPressed()
        std::function<void()> savedCloseCallback;
        if (synthInspectorPopOutWindow != nullptr)
        {
            savedCloseCallback = std::move(synthInspectorPopOutWindow->onWindowClosed);
            synthInspectorPopOutWindow->clearContentComponent();
            synthInspectorPopOutWindow->setVisible(false);
            synthInspectorPopOutWindow.reset();
        }

        addAndMakeVisible(synthInspector.get());
        synthInspector->setPoppedOut(false);
        synthInspector->setCollapsed(false);
        synthInspector->setVisible(true);

        refreshSynthInspectorFromProjectState();
        resized();
        if (synthInspector->isVisible())
            synthInspector->resized();
        repaint();
    }
}

void VisualizationPanel::simulateSynthPopOutWindowClosedForTest()
{
    if (synthInspectorPopOutWindow != nullptr)
        synthInspectorPopOutWindow->closeButtonPressed();
    else
        setSynthInspectorPoppedOut(false);
}

bool VisualizationPanel::isSynthAuditionActiveForTest() const noexcept
{
    return activeSynthAuditionChannel >= 0
        && audioEngine.isTrackSynthAuditionActive(activeSynthAuditionChannel);
}

void VisualizationPanel::stopSynthAuditionIfActive()
{
    ++synthAuditionReleaseGen;
    if (activeSynthAuditionChannel >= 0)
        audioEngine.stopTrackSynthAudition(activeSynthAuditionChannel);
    activeSynthAuditionChannel = -1;
    activeSynthAuditionHold = false;
    if (synthInspector != nullptr && synthInspector->isAuditionHolding())
        synthInspector->setAuditionHolding(false);
}

void VisualizationPanel::startStemAudition(int trackIndex, int clipOrdinal)
{
    if (stemAuditionSnapshot.active)
        stopStemAuditionIfActive();

    auto& ps = appState.getProjectState();
    const int targetTrackIdx = (trackIndex >= 0) ? trackIndex : selectedTrackIndex;
    int audioTrackId = (targetTrackIdx >= 0) ? ps.getAudioTrackId(targetTrackIdx) : -1;
    if (audioTrackId <= 0)
        audioTrackId = boundAudioStemTrackId;
    if (audioTrackId <= 0)
    {
        if (audioStemInspector != nullptr)
            audioStemInspector->setAuditionActive(false);
        return;
    }

    stopSynthAuditionIfActive();

    auto& ate = audioEngine.getAudioTrackEngine();
    StemAuditionSnapshot snap;
    snap.active = true;
    snap.projectTrackIndex = targetTrackIdx;
    snap.audioTrackId = audioTrackId;
    snap.prevWasPlaying = audioEngine.isPlaying();
    snap.prevLooping = audioEngine.isLooping();
    snap.prevLoopStart = audioEngine.getLoopRegionStart();
    snap.prevLoopEnd = audioEngine.getLoopRegionEnd();
    snap.prevPlayhead = audioEngine.getPlaybackPosition();
    snap.prevPreferLiveTracksMix = audioEngine.isPreferLiveTracksMix();

    for (const int id : ate.getTrackIds())
    {
        mmg::AudioTrackConfig cfg;
        if (ate.getTrackConfig(id, cfg))
        {
            snap.prevAudioTrackSolos.emplace_back(id, cfg.soloed);
            snap.prevAudioTrackMutes.emplace_back(id, cfg.muted);
        }
    }

    const int midiTrackCount = audioEngine.getNumTracks();
    for (int i = 0; i < midiTrackCount; ++i)
    {
        if (auto* track = audioEngine.getTrack(i))
            snap.prevMidiTrackMutes.emplace_back(i, track->isMuted());
    }

    const double bpm = juce::jmax(20.0,
        audioEngine.getNativeBpm() > 0.0
            ? audioEngine.getNativeBpm()
            : static_cast<double>(appState.getBPM()));
    const juce::String clipIdStr = resolveAudioClipIdForInspector(targetTrackIdx, clipOrdinal);

    double clipStartSec = juce::jmax(0.0, boundAudioStemClipStartSec);
    double clipDurSec = boundAudioStemClipDurSec;
    bool loopEnabled = false;
    float loopStartFrac = 0.0f;
    float loopEndFrac = 1.0f;

    bool foundEngineClip = false;
    const auto engineClips = ate.getTrackClips(audioTrackId);
    const mmg::AudioClipData* chosenClip = nullptr;
    for (const auto& c : engineClips)
    {
        if (clipIdStr.isNotEmpty() && c.id == clipIdStr)
        {
            chosenClip = &c;
            break;
        }
        if (chosenClip == nullptr)
            chosenClip = &c;
    }
    if (chosenClip != nullptr)
    {
        foundEngineClip = true;
        clipStartSec = juce::jmax(0.0, chosenClip->startBeats * (60.0 / bpm));
        if (chosenClip->durationSeconds > 0.02)
            clipDurSec = chosenClip->durationSeconds;
        loopEnabled = chosenClip->loopEnabled;
        loopStartFrac = chosenClip->loopStartFrac;
        loopEndFrac = chosenClip->loopEndFrac;
    }

    if (!foundEngineClip && clipIdStr.isNotEmpty())
    {
        auto clipNode = ps.findAudioClipNode(clipIdStr);
        if (clipNode.isValid())
        {
            clipStartSec = juce::jmax(0.0,
                static_cast<double>(clipNode.getProperty(Project::IDs::startBeats, 0.0)) * (60.0 / bpm));
            const double nodeDur = static_cast<double>(clipNode.getProperty(Project::IDs::durationSeconds, 0.0));
            if (nodeDur > 0.02)
                clipDurSec = nodeDur;
            bool rev = false;
            ps.getAudioClipLooplet(clipIdStr, loopEnabled, loopStartFrac, loopEndFrac, rev);
        }
    }

    if (clipDurSec <= 0.02)
        clipDurSec = 4.0;

    double startSec = clipStartSec;
    double endSec = clipStartSec + clipDurSec;
    if (loopEnabled)
    {
        const double f0 = juce::jlimit(0.0, 0.95, static_cast<double>(loopStartFrac));
        const double f1 = juce::jlimit(f0 + 0.05, 1.0, static_cast<double>(loopEndFrac));
        const double subStart = clipStartSec + f0 * clipDurSec;
        const double subEnd = clipStartSec + f1 * clipDurSec;
        if (subEnd > subStart + 0.02)
        {
            startSec = subStart;
            endSec = subEnd;
        }
    }

    stemAuditionSnapshot = std::move(snap);

    if (!audioEngine.isPreferLiveTracksMix())
        audioEngine.setPreferLiveTracksMix(true);

    for (const auto& kv : stemAuditionSnapshot.prevMidiTrackMutes)
    {
        if (auto* track = audioEngine.getTrack(kv.first))
            track->setMute(true);
    }

    for (const auto& kv : stemAuditionSnapshot.prevAudioTrackSolos)
        ate.setTrackSolo(kv.first, kv.first == audioTrackId);
    ate.setTrackSolo(audioTrackId, true);
    ate.setTrackMute(audioTrackId, false);

    audioEngine.setLoopRegion(startSec, endSec);
    audioEngine.setLooping(true);
    audioEngine.setPlaybackPosition(startSec);
    audioEngine.play();

    if (audioStemInspector != nullptr)
        audioStemInspector->setAuditionActive(true);
}

void VisualizationPanel::stopStemAuditionIfActive()
{
    if (!stemAuditionSnapshot.active || isRestoringStemAudition)
    {
        if (audioStemInspector != nullptr && audioStemInspector->isAuditionActive())
            audioStemInspector->setAuditionActive(false);
        return;
    }

    juce::ScopedValueSetter<bool> restoreGuard(isRestoringStemAudition, true);
    StemAuditionSnapshot snap = std::move(stemAuditionSnapshot);
    stemAuditionSnapshot = {};

    audioEngine.stop();

    auto& ate = audioEngine.getAudioTrackEngine();
    for (const auto& kv : snap.prevAudioTrackSolos)
        ate.setTrackSolo(kv.first, kv.second);
    for (const auto& kv : snap.prevAudioTrackMutes)
        ate.setTrackMute(kv.first, kv.second);

    for (const auto& kv : snap.prevMidiTrackMutes)
    {
        if (auto* track = audioEngine.getTrack(kv.first))
            track->setMute(kv.second);
    }

    audioEngine.setPreferLiveTracksMix(snap.prevPreferLiveTracksMix);
    audioEngine.setLoopRegion(snap.prevLoopStart, snap.prevLoopEnd);
    audioEngine.setLooping(snap.prevLooping);
    audioEngine.setPlaybackPosition(snap.prevPlayhead);

    if (audioStemInspector != nullptr)
        audioStemInspector->setAuditionActive(false);
    syncAudioStemTransportLoopState();
}

bool VisualizationPanel::resolveStemClipTimelineRange(int trackIndex,
                                                      int clipOrdinal,
                                                      double& outStartSec,
                                                      double& outEndSec,
                                                      juce::String& outStemName) const
{
    auto& ps = appState.getProjectState();
    const int targetTrackIdx = (trackIndex >= 0) ? trackIndex : selectedTrackIndex;
    int audioTrackId = (targetTrackIdx >= 0) ? ps.getAudioTrackId(targetTrackIdx) : -1;
    if (audioTrackId <= 0)
        audioTrackId = boundAudioStemTrackId;

    auto trackNode = (targetTrackIdx >= 0) ? ps.findTrackNode(targetTrackIdx) : juce::ValueTree();
    outStemName = trackNode.isValid()
        ? trackNode.getProperty(Project::IDs::name).toString().trim()
        : juce::String();
    if (outStemName.isEmpty())
        outStemName = "Stem";

    const double bpm = juce::jmax(20.0,
        audioEngine.getNativeBpm() > 0.0
            ? audioEngine.getNativeBpm()
            : static_cast<double>(appState.getBPM()));
    const juce::String clipIdStr = resolveAudioClipIdForInspector(targetTrackIdx, clipOrdinal);

    double clipStartSec = juce::jmax(0.0, boundAudioStemClipStartSec);
    double clipDurSec = boundAudioStemClipDurSec;
    bool foundClip = false;

    if (audioTrackId > 0)
    {
        auto& ate = audioEngine.getAudioTrackEngine();
        const auto engineClips = ate.getTrackClips(audioTrackId);
        const mmg::AudioClipData* chosenClip = nullptr;
        for (const auto& c : engineClips)
        {
            if (clipIdStr.isNotEmpty() && c.id == clipIdStr)
            {
                chosenClip = &c;
                break;
            }
            if (chosenClip == nullptr)
                chosenClip = &c;
        }
        if (chosenClip != nullptr)
        {
            foundClip = true;
            clipStartSec = juce::jmax(0.0, chosenClip->startBeats * (60.0 / bpm));
            double maxAvailableSec = 0.0;
            mmg::AudioTrackEngine::DecodedClipView view;
            if (ate.getClipDecodedView(audioTrackId, chosenClip->id, view)
                && view.buffer != nullptr && view.buffer->getNumSamples() > 0 && view.sampleRate > 0.0)
            {
                const double totalSec = static_cast<double>(view.buffer->getNumSamples()) / view.sampleRate;
                maxAvailableSec = juce::jmax(0.0, totalSec - juce::jmax(0.0, chosenClip->sourceOffsetSeconds));
            }
            if (chosenClip->durationSeconds > 0.0)
            {
                clipDurSec = (chosenClip->loopEnabled || maxAvailableSec <= 0.0)
                    ? chosenClip->durationSeconds
                    : juce::jmin(chosenClip->durationSeconds, maxAvailableSec);
            }
            else if (maxAvailableSec > 0.0)
            {
                clipDurSec = maxAvailableSec;
            }
        }
    }

    if (!foundClip && clipIdStr.isNotEmpty())
    {
        auto clipNode = ps.findAudioClipNode(clipIdStr);
        if (clipNode.isValid())
        {
            foundClip = true;
            clipStartSec = juce::jmax(0.0,
                static_cast<double>(clipNode.getProperty(Project::IDs::startBeats, 0.0)) * (60.0 / bpm));
            const double nodeDur = static_cast<double>(clipNode.getProperty(Project::IDs::durationSeconds, 0.0));
            if (nodeDur > 0.0)
                clipDurSec = nodeDur;
        }
    }

    if (!foundClip && boundAudioStemClipDurSec <= 0.0 && audioTrackId <= 0)
        return false;

    outStartSec = juce::jmax(0.0, clipStartSec);
    outEndSec = juce::jmax(outStartSec + 0.05, outStartSec + juce::jmax(0.0, clipDurSec));
    return true;
}

void VisualizationPanel::syncAudioStemTransportLoopState()
{
    if (audioStemInspector == nullptr || stemAuditionSnapshot.active)
        return;

    const int boundTrackIdx = audioStemInspector->getBoundTrackIndex();
    const int boundClipOrdinal = audioStemInspector->getBoundClipId();
    double clipStartSec = 0.0;
    double clipEndSec = 0.0;
    juce::String stemName;
    const bool hasRange = (boundTrackIdx >= 0 || boundAudioStemTrackId > 0)
        && resolveStemClipTimelineRange(boundTrackIdx, boundClipOrdinal, clipStartSec, clipEndSec, stemName);

    const bool matchesStemLoop = hasRange
        && audioEngine.isLooping()
        && audioEngine.hasLoopRegion()
        && std::abs(audioEngine.getLoopRegionStart() - clipStartSec) <= 0.05
        && std::abs(audioEngine.getLoopRegionEnd() - clipEndSec) <= 0.05;

    if (audioStemInspector->isTransportLoopStemActive() != matchesStemLoop)
        audioStemInspector->setTransportLoopStemActive(matchesStemLoop);
}

void VisualizationPanel::handleTransportLoopStemToggled(int trackIndex, int clipOrdinal, bool shouldLoopStemRange)
{
    if (stemAuditionSnapshot.active)
        stopStemAuditionIfActive();

    if (shouldLoopStemRange)
    {
        double clipStartSec = 0.0;
        double clipEndSec = 0.0;
        juce::String stemName;
        if (!resolveStemClipTimelineRange(trackIndex, clipOrdinal, clipStartSec, clipEndSec, stemName))
        {
            if (audioStemInspector != nullptr)
                audioStemInspector->setTransportLoopStemActive(false);
            return;
        }

        const double bpm = juce::jmax(20.0,
            audioEngine.getNativeBpm() > 0.0
                ? audioEngine.getNativeBpm()
                : static_cast<double>(appState.getBPM()));
        const double secPerBar = (60.0 / bpm) * 4.0;
        const int startBar1 = static_cast<int>(std::floor(clipStartSec / secPerBar + 1.0e-4)) + 1;
        const int endBar1 = juce::jmax(startBar1, static_cast<int>(std::ceil(clipEndSec / secPerBar - 1.0e-4)));
        const int startBar0 = juce::jmax(0, startBar1 - 1);
        const int endBar0 = juce::jmax(startBar0 + 1, endBar1);

        audioEngine.setLoopRegion(clipStartSec, clipEndSec);
        audioEngine.setLooping(true);
        setLoopRegion(clipStartSec, clipEndSec);
        if (arrangementView != nullptr)
            arrangementView->setLoopBarRangeFromExternal(startBar0, endBar0, true);
        if (onStemTransportLoopRegionChanged)
            onStemTransportLoopRegionChanged(clipStartSec, clipEndSec, true);
        if (audioStemInspector != nullptr)
            audioStemInspector->setTransportLoopStemActive(true);

        const juce::String msg = "Looping stem range: " + stemName
            + " (Bars " + juce::String(startBar1) + "-" + juce::String(endBar1) + ")";
        listeners.call([msg](Listener& l) {
            l.statusMessageRequested(msg, false);
        });
    }
    else
    {
        audioEngine.setLoopRegion(-1.0, -1.0);
        audioEngine.setLooping(false);
        clearLoopRegion();
        if (arrangementView != nullptr)
            arrangementView->clearExternalLoopState();
        if (onStemTransportLoopRegionChanged)
            onStemTransportLoopRegionChanged(-1.0, -1.0, false);
        if (audioStemInspector != nullptr)
            audioStemInspector->setTransportLoopStemActive(false);

        const juce::String msg = "Stem loop off";
        listeners.call([msg](Listener& l) {
            l.statusMessageRequested(msg, false);
        });
    }
}

void VisualizationPanel::valueTreePropertyChanged(juce::ValueTree& tree, const juce::Identifier& property)
{
    if (tree.hasType(Project::IDs::MPC_PADS) || tree.hasType(Project::IDs::PAD))
    {
        if (!isUpdatingMpcPads)
            scheduleMpcPadsReloadFromProjectState();
        return;
    }

    if (tree.hasType(Project::IDs::FX_UNIT) || tree.hasType(Project::IDs::FX_BUS))
    {
        if (!isUpdatingTrackDeviceStrip)
            scheduleTrackDeviceStripRefresh();
        return;
    }

    if (tree.hasType(Project::IDs::MIDI_CLIP))
    {
        if (property == Project::IDs::clipMuted
            || property == Project::IDs::startBeats
            || property == Project::IDs::endBeats)
        {
            scheduleMidiClipPlaybackSync();
        }
        return;
    }

    if (tree.hasType(Project::IDs::AUDIO_CLIP))
    {
        auto clipsNode = tree.getParent();
        auto trackNode = clipsNode.isValid() ? clipsNode.getParent() : juce::ValueTree();
        if (Project::ProjectState::isAudioTrack(trackNode))
        {
            const int audioTrackId = static_cast<int>(trackNode.getProperty(Project::IDs::audioTrackId, -1));
            const juce::String clipIdStr = tree.getProperty(Project::IDs::clipId).toString();
            if (audioTrackId > 0 && clipIdStr.isNotEmpty() && property == Project::IDs::gainDb)
            {
                const float gainDb = static_cast<float>(static_cast<double>(tree.getProperty(Project::IDs::gainDb, 0.0f)));
                audioEngine.getAudioTrackEngine().setClipGainDbLive(audioTrackId, clipIdStr, gainDb);
            }
            if (!isUpdatingAudioStemInspector
                && (property == Project::IDs::gainDb
                    || property == Project::IDs::clipLoopEnabled
                    || property == Project::IDs::clipLoopStartFrac
                    || property == Project::IDs::clipLoopEndFrac
                    || property == Project::IDs::clipReverse
                    || property == Project::IDs::fadeInSeconds
                    || property == Project::IDs::fadeOutSeconds
                    || property == Project::IDs::name
                    || property == Project::IDs::path))
            {
                refreshAudioStemInspectorFromProjectState();
            }
        }
        return;
    }

    if (!tree.hasType(Project::IDs::TRACK))
        return;

    if (Project::ProjectState::isAudioTrack(tree))
    {
        const int audioTrackId = static_cast<int>(tree.getProperty(Project::IDs::audioTrackId, -1));
        if (audioTrackId > 0)
        {
            auto& ate = audioEngine.getAudioTrackEngine();
            if (property == Project::IDs::gainTrimDb)
                ate.setTrackGainTrimDb(audioTrackId, static_cast<float>(static_cast<double>(tree.getProperty(property, 0.0f))));
            else if (property == Project::IDs::hpfCutoffHz)
                ate.setTrackHpfCutoffHz(audioTrackId, static_cast<float>(static_cast<double>(tree.getProperty(property, 0.0f))));
            else if (property == Project::IDs::lpfCutoffHz)
                ate.setTrackLpfCutoffHz(audioTrackId, static_cast<float>(static_cast<double>(tree.getProperty(property, 20000.0f))));
        }

        if (!isUpdatingAudioStemInspector
            && (property == Project::IDs::gainTrimDb
                || property == Project::IDs::hpfCutoffHz
                || property == Project::IDs::lpfCutoffHz
                || property == Project::IDs::pan
                || property == Project::IDs::mute
                || property == Project::IDs::solo
                || property == Project::IDs::phaseInvert
                || property == Project::IDs::name))
        {
            refreshAudioStemInspectorFromProjectState();
        }
        return;
    }

    const int trackIdx = static_cast<int>(tree.getProperty(Project::IDs::index, -1));
    if (trackIdx < 0)
        return;

    if (Project::ProjectState::isSynthMacroProperty(property))
    {
        auto& ps = appState.getProjectState();
        const int audioCh = resolveAudioChannelForProjectTrack(ps, trackIdx);
        if (audioCh >= 0)
        {
            const juce::String instId = tree.getProperty(Project::IDs::instrumentId).toString().trim();
            if (!ps.hasAnyTrackSynthMacros(trackIdx))
            {
                audioEngine.resetTrackSynthMacrosToPreset(audioCh);
            }
            else
            {
                const auto& propIds = Project::ProjectState::getSynthMacroPropertyIds();
                const auto defaultArr = synthMacrosToArray(mmg::ApolloAnalogSynth::getPresetDefaultMacros(instId));
                for (int i = 0; i < UI::ApolloSynthInspector::kNumMacros; ++i)
                {
                    if (property == propIds[static_cast<size_t>(i)])
                    {
                        const float val = ps.getTrackSynthMacro(trackIdx, i, defaultArr[static_cast<size_t>(i)]);
                        audioEngine.setTrackSynthMacro(audioCh, i, val);
                        break;
                    }
                }
            }
        }

        if (trackIdx == selectedTrackIndex && !isUpdatingSynthInspector)
            refreshSynthInspectorFromProjectState();
    }
    else if (property == Project::IDs::synthDeepParamsJson)
    {
        auto& ps = appState.getProjectState();
        const int audioCh = resolveAudioChannelForProjectTrack(ps, trackIdx);
        if (audioCh >= 0)
            audioEngine.applyTrackSynthDeepParamsJson(audioCh, ps.getTrackSynthDeepParamsJson(trackIdx));

        if (trackIdx == selectedTrackIndex && !isUpdatingSynthInspector)
            refreshSynthInspectorFromProjectState();
    }
    else if (isDefaultSynthTrackProperty(property))
    {
        applyDefaultSynthControlsToEngine(trackIdx);
        if (trackIdx == selectedTrackIndex && !isUpdatingSynthInspector)
            refreshSynthInspectorFromProjectState();
    }
    else if (property == Project::IDs::instrumentId && trackIdx == selectedTrackIndex)
    {
        if (!isUpdatingSynthInspector)
            updateDefaultSynthControlsVisibility();
        syncArrangeSampleTrackFlag();
    }
}

void VisualizationPanel::valueTreeChildAdded(juce::ValueTree& parentTree, juce::ValueTree& childWhichHasBeenAdded)
{
    if (!isUpdatingMpcPads
        && (childWhichHasBeenAdded.hasType(Project::IDs::MPC_PADS)
            || childWhichHasBeenAdded.hasType(Project::IDs::PAD)
            || parentTree.hasType(Project::IDs::MPC_PADS)
            || (childWhichHasBeenAdded.hasType(Project::IDs::TRACK)
                && childWhichHasBeenAdded.getChildWithName(Project::IDs::MPC_PADS).isValid())))
    {
        scheduleMpcPadsReloadFromProjectState();
    }
    if (!isUpdatingTrackDeviceStrip
        && (childWhichHasBeenAdded.hasType(Project::IDs::FX_UNIT)
            || childWhichHasBeenAdded.hasType(Project::IDs::FX_BUS)
            || parentTree.hasType(Project::IDs::FX_BUS)
            || parentTree.hasType(Project::IDs::FX_CHAINS)))
    {
        scheduleTrackDeviceStripRefresh();
    }
    if (childWhichHasBeenAdded.hasType(Project::IDs::MIDI_CLIP)
        || childWhichHasBeenAdded.hasType(Project::IDs::MIDI_CLIPS)
        || parentTree.hasType(Project::IDs::MIDI_CLIPS))
    {
        scheduleMidiClipPlaybackSync();
    }
    if (isUpdatingAudioStemInspector)
        return;
    if (childWhichHasBeenAdded.hasType(Project::IDs::AUDIO_CLIP)
        || Project::ProjectState::isAudioTrack(childWhichHasBeenAdded))
    {
        refreshAudioStemInspectorFromProjectState();
    }
}

void VisualizationPanel::valueTreeChildRemoved(juce::ValueTree& parentTree, juce::ValueTree& childWhichHasBeenRemoved, int indexFromWhichChildWasRemoved)
{
    juce::ignoreUnused(indexFromWhichChildWasRemoved);
    if (!isUpdatingMpcPads
        && (childWhichHasBeenRemoved.hasType(Project::IDs::MPC_PADS)
            || childWhichHasBeenRemoved.hasType(Project::IDs::PAD)
            || parentTree.hasType(Project::IDs::MPC_PADS)
            || (childWhichHasBeenRemoved.hasType(Project::IDs::TRACK)
                && childWhichHasBeenRemoved.getChildWithName(Project::IDs::MPC_PADS).isValid())))
    {
        scheduleMpcPadsReloadFromProjectState();
    }
    if (!isUpdatingTrackDeviceStrip
        && (childWhichHasBeenRemoved.hasType(Project::IDs::FX_UNIT)
            || childWhichHasBeenRemoved.hasType(Project::IDs::FX_BUS)
            || parentTree.hasType(Project::IDs::FX_BUS)
            || parentTree.hasType(Project::IDs::FX_CHAINS)))
    {
        scheduleTrackDeviceStripRefresh();
    }
    if (childWhichHasBeenRemoved.hasType(Project::IDs::MIDI_CLIP)
        || childWhichHasBeenRemoved.hasType(Project::IDs::MIDI_CLIPS)
        || parentTree.hasType(Project::IDs::MIDI_CLIPS))
    {
        scheduleMidiClipPlaybackSync();
    }
    if (isUpdatingAudioStemInspector)
        return;
    if (childWhichHasBeenRemoved.hasType(Project::IDs::AUDIO_CLIP)
        || Project::ProjectState::isAudioTrack(childWhichHasBeenRemoved))
    {
        refreshAudioStemInspectorFromProjectState();
    }
}

juce::String VisualizationPanel::resolveAudioClipIdForInspector(int trackIndex, int clipOrdinal) const
{
    auto trackNode = appState.getProjectState().findTrackNode(trackIndex);
    if (!Project::ProjectState::isAudioTrack(trackNode))
        return {};

    auto clipsNode = trackNode.getChildWithName(Project::IDs::AUDIO_CLIPS);
    if (!clipsNode.isValid())
        return {};

    int ordinal = 0;
    juce::String firstId;
    for (const auto& child : clipsNode)
    {
        if (!child.hasType(Project::IDs::AUDIO_CLIP))
            continue;
        const juce::String cid = child.getProperty(Project::IDs::clipId).toString();
        if (firstId.isEmpty() && cid.isNotEmpty())
            firstId = cid;
        if (ordinal == clipOrdinal && cid.isNotEmpty())
            return cid;
        ++ordinal;
    }

    if (boundAudioStemClipId.isNotEmpty())
    {
        for (const auto& child : clipsNode)
        {
            if (child.hasType(Project::IDs::AUDIO_CLIP)
                && child.getProperty(Project::IDs::clipId).toString() == boundAudioStemClipId)
            {
                return boundAudioStemClipId;
            }
        }
    }

    return firstId;
}

std::shared_ptr<const juce::AudioBuffer<float>> VisualizationPanel::resolveDecodedAudioForClip(
    int audioTrackId,
    const juce::String& clipId,
    const juce::String& filePath,
    double& outSampleRate) const
{
    outSampleRate = 44100.0;
    if (audioTrackId > 0 && clipId.isNotEmpty())
    {
        mmg::AudioTrackEngine::DecodedClipView view;
        if (audioEngine.getAudioTrackEngine().getClipDecodedView(audioTrackId, clipId, view)
            && view.buffer != nullptr && view.numSamples > 0)
        {
            outSampleRate = view.sampleRate > 0.0 ? view.sampleRate : 44100.0;
            return view.buffer;
        }
    }

    if (filePath.isNotEmpty())
    {
        juce::File resolvedFile(filePath);
        if (!juce::File::isAbsolutePath(filePath))
        {
            auto projFile = appState.getCurrentProjectFile();
            if (projFile.existsAsFile())
                resolvedFile = projFile.getParentDirectory().getChildFile(filePath);
        }
        if (resolvedFile.existsAsFile())
        {
            std::unique_ptr<juce::AudioFormatReader> reader(
                audioEngine.getAudioFormatManager().createReaderFor(resolvedFile));
            if (reader != nullptr && reader->sampleRate > 0.0 && reader->lengthInSamples > 0)
            {
                const int numCh = juce::jlimit(1, 2, static_cast<int>(reader->numChannels));
                const int numSamples = static_cast<int>(juce::jmin<juce::int64>(reader->lengthInSamples, 44100LL * 600LL));
                auto decoded = std::make_shared<juce::AudioBuffer<float>>(numCh, numSamples);
                if (reader->read(decoded.get(), 0, numSamples, 0, true, numCh > 1))
                {
                    outSampleRate = reader->sampleRate;
                    return decoded;
                }
            }
        }
    }

    return nullptr;
}

void VisualizationPanel::refreshAudioStemInspectorFromProjectState()
{
    if (audioStemInspector == nullptr)
        return;

    auto& ps = appState.getProjectState();
    int activeTrackIdx = -1;
    if (currentTab == 0)
        activeTrackIdx = selectedTrackIndex;
    else if (currentTab == 1)
        activeTrackIdx = (pianoRoll != nullptr) ? pianoRoll->getSoloedTrack() : selectedTrackIndex;

    auto trackNode = (activeTrackIdx >= 0) ? ps.findTrackNode(activeTrackIdx) : juce::ValueTree();
    const bool chopEditorOwnsTab1 = (currentTab == 1)
        && mpcPadDeckVisible
        && mpcPadDeck != nullptr
        && !mpcPadDeck->isShowingPadsView()
        && !audioStemInspector->isPoppedOut();
    const bool shouldShow = (currentTab == 0 || (currentTab == 1 && !chopEditorOwnsTab1))
        && trackNode.isValid()
        && Project::ProjectState::isAudioTrack(trackNode);

    const int prevBoundTrackId = boundAudioStemTrackId;
    const juce::String prevBoundClipId = boundAudioStemClipId;

    bool needsLayout = false;

    if (shouldShow)
    {
        const bool isPopped = audioStemInspector->isPoppedOut();
        const auto targetMode = (isPopped || currentTab == 1)
            ? UI::AudioStemInspector::LayoutMode::FullEditor
            : UI::AudioStemInspector::LayoutMode::CompactDock;
        if (audioStemInspector->getLayoutMode() != targetMode)
        {
            audioStemInspector->setLayoutMode(targetMode);
            needsLayout = true;
        }

        UI::AudioStemInspector::BoundStemState state;
        state.projectTrackIndex = activeTrackIdx;
        state.audioTrackId = static_cast<int>(trackNode.getProperty(Project::IDs::audioTrackId, -1));
        state.trackName = trackNode.getProperty(Project::IDs::name).toString().trim();
        if (state.trackName.isEmpty())
            state.trackName = "Audio " + juce::String(activeTrackIdx + 1);
        state.gainTrimDb = ps.getAudioTrackGainTrimDb(activeTrackIdx);
        state.hpfCutoffHz = ps.getAudioTrackHpfCutoffHz(activeTrackIdx);
        state.lpfCutoffHz = ps.getAudioTrackLpfCutoffHz(activeTrackIdx);
        state.pan = static_cast<float>(static_cast<double>(trackNode.getProperty(Project::IDs::pan, 0.0f)));
        state.muted = static_cast<bool>(trackNode.getProperty(Project::IDs::mute, false));
        state.soloed = static_cast<bool>(trackNode.getProperty(Project::IDs::solo, false));
        state.phaseInvert = static_cast<bool>(trackNode.getProperty(Project::IDs::phaseInvert, false));

        juce::String clipPath;
        juce::String chosenClipId;
        int chosenOrdinal = -1;
        juce::ValueTree chosenClipNode;
        auto clipsNode = trackNode.getChildWithName(Project::IDs::AUDIO_CLIPS);
        if (clipsNode.isValid())
        {
            int ordinal = 0;
            for (const auto& child : clipsNode)
            {
                if (!child.hasType(Project::IDs::AUDIO_CLIP))
                    continue;
                const juce::String cid = child.getProperty(Project::IDs::clipId).toString();
                if (!chosenClipNode.isValid())
                {
                    chosenClipNode = child;
                    chosenClipId = cid;
                    chosenOrdinal = ordinal;
                }
                if (boundAudioStemClipId.isNotEmpty() && cid == boundAudioStemClipId)
                {
                    chosenClipNode = child;
                    chosenClipId = cid;
                    chosenOrdinal = ordinal;
                    break;
                }
                ++ordinal;
            }
        }

        const juce::String stemBusKey = Project::ProjectState::getTrackFxBusKey(trackNode);
        if (state.audioTrackId != prevBoundTrackId || chosenClipId != prevBoundClipId)
            clearStemChopPreviewCache();
        boundAudioStemTrackId = state.audioTrackId;
        boundAudioStemBusKey = stemBusKey;
        boundAudioStemClipId = chosenClipId;
        boundAudioStemClipStartSec = 0.0;
        boundAudioStemClipDurSec = 0.0;

        if (chosenClipNode.isValid())
        {
            state.primaryClipId = chosenOrdinal;
            clipPath = chosenClipNode.getProperty(Project::IDs::path).toString();
            const juce::String clipName = chosenClipNode.getProperty(Project::IDs::name).toString().trim();
            state.clipFileName = clipPath.isNotEmpty() ? juce::File(clipPath).getFileName() : clipName;
            state.clipGainDb = static_cast<float>(static_cast<double>(chosenClipNode.getProperty(Project::IDs::gainDb, 0.0f)));
            state.fadeInSec = static_cast<float>(static_cast<double>(chosenClipNode.getProperty(Project::IDs::fadeInSeconds, 0.0)));
            state.fadeOutSec = static_cast<float>(static_cast<double>(chosenClipNode.getProperty(Project::IDs::fadeOutSeconds, 0.0)));
            ps.getAudioClipLooplet(chosenClipId,
                                   state.loopEnabled,
                                   state.loopStartFrac,
                                   state.loopEndFrac,
                                   state.reverse);

            const double bpm = juce::jmax(20.0, static_cast<double>(appState.getBPM()));
            const double startBeats = static_cast<double>(chosenClipNode.getProperty(Project::IDs::startBeats, 0.0));
            boundAudioStemClipStartSec = startBeats * (60.0 / bpm);
            boundAudioStemClipDurSec = static_cast<double>(chosenClipNode.getProperty(Project::IDs::durationSeconds, 0.0));
        }

        state.isNeuralStem = state.trackName.containsIgnoreCase("neural")
            || state.trackName.containsIgnoreCase("stem")
            || clipPath.containsIgnoreCase("neural_stem_")
            || clipPath.containsIgnoreCase("/stems/")
            || clipPath.containsIgnoreCase("\\stems\\");

        const auto stemFxChain = parseFxChainJsonString(ps.getFXChainForBus(stemBusKey));
        int fxCount = stemFxChain.size();
        if (fxCount == 0 && state.audioTrackId > 0)
            fxCount = audioEngine.getAudioTrackEngine().getTrackFXCount(state.audioTrackId);
        state.fxCount = fxCount;

        double sampleRate = 44100.0;
        auto decoded = resolveDecodedAudioForClip(state.audioTrackId, chosenClipId, clipPath, sampleRate);
        if (decoded != nullptr && decoded->getNumSamples() > 0)
        {
            const auto metrics = mmg::StemLoudnessAnalyzer::analyzeBuffer(*decoded, sampleRate);
            state.approxLufs = metrics.approxLufs;
            state.peakDbfs = metrics.peakDbfs;
        }

        {
            juce::ScopedValueSetter<bool> guard(isUpdatingAudioStemInspector, true);
            audioStemInspector->bindToAudioTrack(state, decoded, sampleRate);
        }
        syncAudioStemTransportLoopState();

        if (isPopped)
        {
            if (stemStudioPopOutWindow != nullptr)
                stemStudioPopOutWindow->setName("Apollo Stem Studio - " + state.trackName);
            if (stemStudioPopOutContent != nullptr)
            {
                juce::ScopedValueSetter<bool> guard(isUpdatingTrackDeviceStrip, true);
                stemStudioPopOutContent->setTargetInfo(stemBusKey, state.trackName);
                stemStudioPopOutContent->setFxChain(stemBusKey, stemFxChain);
            }
            if (pianoRoll != nullptr && pianoRoll->isAudioInspectorOverlayMode())
            {
                pianoRoll->setAudioInspectorOverlayMode(false);
                needsLayout = true;
            }
        }
        else
        {
            if (!audioStemInspector->isVisible())
            {
                audioStemInspector->setVisible(true);
                needsLayout = true;
            }

            if (currentTab == 1)
            {
                if (pianoRoll != nullptr && !pianoRoll->isAudioInspectorOverlayMode())
                {
                    pianoRoll->setAudioInspectorOverlayMode(true);
                    needsLayout = true;
                }
                if (mpcPadDeck != nullptr && mpcPadDeck->isVisible())
                {
                    mpcPadDeck->setVisible(false);
                    needsLayout = true;
                }
            }
            else if (pianoRoll != nullptr && pianoRoll->isAudioInspectorOverlayMode())
            {
                pianoRoll->setAudioInspectorOverlayMode(false);
                needsLayout = true;
            }
        }

        if (!isTimerRunning())
            startTimer(50);
    }
    else
    {
        clearStemChopPreviewCache();
        if (stemAuditionSnapshot.active)
            stopStemAuditionIfActive();

        boundAudioStemTrackId = -1;
        boundAudioStemBusKey.clear();
        boundAudioStemClipId.clear();
        boundAudioStemClipStartSec = 0.0;
        boundAudioStemClipDurSec = 0.0;

        if (audioStemInspector->isPoppedOut())
        {
            setStemStudioPoppedOut(false);
            needsLayout = true;
        }
        if (audioStemInspector->isVisible())
        {
            audioStemInspector->setVisible(false);
            needsLayout = true;
        }
        if (pianoRoll != nullptr && pianoRoll->isAudioInspectorOverlayMode())
        {
            pianoRoll->setAudioInspectorOverlayMode(false);
            needsLayout = true;
        }
        if (currentTab == 1 && mpcPadDeck != nullptr)
        {
            const bool shouldShowPadDeck = mpcPadDeckVisible;
            if (mpcPadDeck->isVisible() != shouldShowPadDeck)
            {
                mpcPadDeck->setVisible(shouldShowPadDeck);
                needsLayout = true;
            }
        }
        if (isTimerRunning())
            stopTimer();
    }

    if (needsLayout)
    {
        resized();
        repaint();
    }
}

bool VisualizationPanel::resolveStemChopSource(int trackIdx,
                                               int clipOrdinal,
                                               ResolvedStemChopSource& outSource) const
{
    outSource = {};
    if (trackIdx < 0)
        return false;

    auto& ps = appState.getProjectState();
    auto trackNode = ps.findTrackNode(trackIdx);
    const int audioTrackId = ps.getAudioTrackId(trackIdx);
    juce::String clipIdStr = resolveAudioClipIdForInspector(trackIdx, clipOrdinal);
    auto clipNode = clipIdStr.isNotEmpty() ? ps.findAudioClipNode(clipIdStr) : juce::ValueTree();

    outSource.audioTrackId = audioTrackId;
    outSource.clipId = clipIdStr;
    outSource.trackGainTrimDb = ps.getAudioTrackGainTrimDb(trackIdx);

    juce::String clipPath;
    juce::String clipName;
    const juce::String trackName = trackNode.isValid()
        ? trackNode.getProperty(Project::IDs::name).toString().trim()
        : juce::String();

    if (clipNode.isValid())
    {
        clipPath = clipNode.getProperty(Project::IDs::path).toString().trim();
        clipName = clipNode.getProperty(Project::IDs::name).toString().trim();
        outSource.clipGainDb = static_cast<float>(static_cast<double>(clipNode.getProperty(Project::IDs::gainDb, 0.0f)));
        outSource.sourceOffsetSeconds = static_cast<double>(clipNode.getProperty(Project::IDs::sourceOffsetSeconds, 0.0));
        outSource.clipDurationSeconds = static_cast<double>(clipNode.getProperty(Project::IDs::durationSeconds, 0.0));
        ps.getAudioClipLooplet(clipIdStr,
                               outSource.loopEnabled,
                               outSource.loopStartFrac,
                               outSource.loopEndFrac,
                               outSource.clipReverse);
    }

    if (audioTrackId > 0)
    {
        const auto engineClips = audioEngine.getAudioTrackEngine().getTrackClips(audioTrackId);
        const mmg::AudioClipData* matchedClip = nullptr;
        for (const auto& c : engineClips)
        {
            if (clipIdStr.isNotEmpty() && c.id == clipIdStr)
            {
                matchedClip = &c;
                break;
            }
        }
        if (matchedClip == nullptr && !engineClips.empty())
        {
            const int safeOrd = juce::jlimit(0, static_cast<int>(engineClips.size()) - 1, juce::jmax(0, clipOrdinal));
            matchedClip = &engineClips[static_cast<size_t>(safeOrd)];
        }
        if (matchedClip != nullptr)
        {
            if (clipIdStr.isEmpty())
            {
                clipIdStr = matchedClip->id;
                outSource.clipId = clipIdStr;
            }
            if (clipPath.isEmpty())
                clipPath = matchedClip->filePath.trim();
            if (clipName.isEmpty())
                clipName = matchedClip->name.trim();
            if (!clipNode.isValid())
            {
                outSource.clipGainDb = matchedClip->gainDb;
                outSource.sourceOffsetSeconds = matchedClip->sourceOffsetSeconds;
                outSource.clipDurationSeconds = matchedClip->durationSeconds;
                outSource.loopEnabled = matchedClip->loopEnabled;
                outSource.loopStartFrac = matchedClip->loopStartFrac;
                outSource.loopEndFrac = matchedClip->loopEndFrac;
                outSource.clipReverse = matchedClip->reverse;
            }
        }
    }

    juce::File sourceFile;
    if (clipPath.isNotEmpty())
    {
        sourceFile = juce::File::isAbsolutePath(clipPath)
            ? juce::File(clipPath)
            : (appState.getCurrentProjectFile().existsAsFile()
                ? appState.getCurrentProjectFile().getParentDirectory().getChildFile(clipPath)
                : juce::File(clipPath));
    }

    juce::String displayName = clipName;
    if (displayName.isEmpty() && sourceFile != juce::File())
        displayName = sourceFile.getFileNameWithoutExtension();
    if (displayName.isEmpty())
        displayName = trackName;
    if (displayName.isEmpty())
        displayName = "Stem";
    if (displayName.containsChar('.'))
    {
        const auto ext = displayName.fromLastOccurrenceOf(".", false, false).toLowerCase();
        if (ext == "wav" || ext == "mp3" || ext == "flac" || ext == "aiff" || ext == "aif" || ext == "ogg")
            displayName = displayName.upToLastOccurrenceOf(".", false, false);
    }
    outSource.displayName = displayName;

    if (audioTrackId > 0 && clipIdStr.isNotEmpty())
    {
        mmg::AudioTrackEngine::DecodedClipView view;
        if (audioEngine.getAudioTrackEngine().getClipDecodedView(audioTrackId, clipIdStr, view)
            && view.buffer != nullptr
            && view.numSamples > 0)
        {
            const double sr = view.sampleRate > 0.0 ? view.sampleRate : 44100.0;
            outSource.wrappedSample = mmg::MpcPadSampler::wrapSharedAudioBuffer(view.buffer,
                                                                                sr,
                                                                                displayName,
                                                                                sourceFile);
            return outSource.wrappedSample != nullptr && outSource.wrappedSample->lengthInSamples > 0;
        }
    }

    double decodedSr = 44100.0;
    auto decoded = resolveDecodedAudioForClip(audioTrackId, clipIdStr, clipPath, decodedSr);
    if (decoded == nullptr || decoded->getNumSamples() <= 0)
        return false;

    outSource.wrappedSample = mmg::MpcPadSampler::wrapSharedAudioBuffer(decoded,
                                                                        decodedSr,
                                                                        displayName,
                                                                        sourceFile);
    return outSource.wrappedSample != nullptr && outSource.wrappedSample->lengthInSamples > 0;
}

mmg::StemChopRequest VisualizationPanel::buildStemChopRequest(
    const UI::AudioStemInspector::StemChopUiOptions& opts,
    const ResolvedStemChopSource& src,
    double projectBpm)
{
    mmg::StemChopRequest req;
    switch (opts.modeIndex)
    {
        case 1: req.mode = mmg::StemChopMode::Transient; break;
        case 2: req.mode = mmg::StemChopMode::BarQuarter; break;
        case 3: req.mode = mmg::StemChopMode::BarHalf; break;
        case 4: req.mode = mmg::StemChopMode::BarFull; break;
        default: req.mode = mmg::StemChopMode::Equal16; break;
    }
    req.useLoopRegion = opts.useLoopRegion;
    req.loopStartFrac = src.loopStartFrac;
    req.loopEndFrac = src.loopEndFrac;
    req.sourceOffsetSeconds = src.sourceOffsetSeconds;
    req.clipDurationSeconds = src.clipDurationSeconds;
    req.projectBpm = juce::jmax(20.0, projectBpm);
    req.maxSlices = 16;
    req.snapZeroCrossings = opts.snapZeroCrossings;
    return req;
}

std::shared_ptr<const mmg::MpcPadSampleData> VisualizationPanel::lookupOrDecodeAudioFileZeroCopy(
    const juce::File& audioFile) const
{
    if (!audioFile.existsAsFile())
        return nullptr;

    const juce::String targetKey = mmg::MpcPadSampler::makeCanonicalSampleCacheKey(audioFile);
    const auto& ate = audioEngine.getAudioTrackEngine();
    const auto trackIds = ate.getTrackIds();
    for (int tid : trackIds)
    {
        const auto clips = ate.getTrackClips(tid);
        for (const auto& clip : clips)
        {
            const juce::String rawPath = clip.filePath.trim();
            if (rawPath.isEmpty())
                continue;
            juce::File clipFile = juce::File::isAbsolutePath(rawPath)
                ? juce::File(rawPath)
                : (appState.getCurrentProjectFile().existsAsFile()
                    ? appState.getCurrentProjectFile().getParentDirectory().getChildFile(rawPath)
                    : juce::File(rawPath));
            const juce::String clipKey = mmg::MpcPadSampler::makeCanonicalSampleCacheKey(clipFile);
            if ((targetKey.isNotEmpty() && clipKey == targetKey)
                || clipFile.getFullPathName() == audioFile.getFullPathName())
            {
                mmg::AudioTrackEngine::DecodedClipView view;
                if (ate.getClipDecodedView(tid, clip.id, view)
                    && view.buffer != nullptr
                    && view.numSamples > 0
                    && view.sampleRate > 0.0)
                {
                    const juce::String sampleName = audioFile.getFileNameWithoutExtension().isNotEmpty()
                        ? audioFile.getFileNameWithoutExtension()
                        : (clip.name.isNotEmpty() ? clip.name : juce::String("Sample"));
                    return mmg::MpcPadSampler::wrapSharedAudioBuffer(view.buffer,
                                                                     view.sampleRate,
                                                                     sampleName,
                                                                     audioFile);
                }
            }
        }
    }

    return mmg::MpcPadSampler::decodeSampleFile(audioFile, audioEngine.getAudioFormatManager());
}

void VisualizationPanel::clearStemChopPreviewCache()
{
    cachedStemChopPreviewSample.reset();
    cachedStemChopPreviewSlices.clear();
    if (audioStemInspector != nullptr)
        audioStemInspector->clearChopPreviewSlices();
}

void VisualizationPanel::handleStemChopPreviewRequested(int trackIdx,
                                                        int clipOrdinal,
                                                        const UI::AudioStemInspector::StemChopUiOptions& opts)
{
    ResolvedStemChopSource src;
    if (!resolveStemChopSource(trackIdx, clipOrdinal, src))
    {
        clearStemChopPreviewCache();
        return;
    }

    const double projectBpm = juce::jmax(20.0,
        audioEngine.getNativeBpm() > 0.0
            ? audioEngine.getNativeBpm()
            : static_cast<double>(appState.getBPM()));

    const auto req = buildStemChopRequest(opts, src, projectBpm);
    const auto slices = mmg::MpcSampleChopper::chopWindow(src.wrappedSample->getBuffer(),
                                                          src.wrappedSample->sampleRate,
                                                          src.wrappedSample->lengthInSamples,
                                                          req);
    if (slices.empty())
    {
        clearStemChopPreviewCache();
        return;
    }

    std::vector<std::pair<float, float>> normSlices;
    normSlices.reserve(slices.size());
    const double invLen = 1.0 / static_cast<double>(juce::jmax(1, src.wrappedSample->lengthInSamples));
    for (const auto& s : slices)
    {
        const float f0 = juce::jlimit(0.0f, 1.0f, static_cast<float>(static_cast<double>(s.startSample) * invLen));
        const float f1 = juce::jlimit(f0, 1.0f, static_cast<float>(static_cast<double>(s.endSample) * invLen));
        normSlices.emplace_back(f0, f1);
    }

    cachedStemChopPreviewSample = src.wrappedSample;
    cachedStemChopPreviewSlices = slices;
    if (audioStemInspector != nullptr)
        audioStemInspector->setChopPreviewSlices(normSlices, true);
}

void VisualizationPanel::handleStemChopPreviewSliceClicked(int sliceIdx)
{
    if (cachedStemChopPreviewSample == nullptr)
        return;
    if (sliceIdx < 0 || sliceIdx >= static_cast<int>(cachedStemChopPreviewSlices.size()))
        return;

    const auto& slice = cachedStemChopPreviewSlices[static_cast<size_t>(sliceIdx)];
    audioEngine.getMpcPadSampler().startChopPreview(cachedStemChopPreviewSample,
                                                    slice.startSample,
                                                    slice.endSample);
}

void VisualizationPanel::handleStemChopToPadsRequested(int trackIdx,
                                                       int clipOrdinal,
                                                       const UI::AudioStemInspector::StemChopUiOptions& opts)
{
    ResolvedStemChopSource src;
    if (!resolveStemChopSource(trackIdx, clipOrdinal, src))
        return;

    const double projectBpm = juce::jmax(20.0,
        audioEngine.getNativeBpm() > 0.0
            ? audioEngine.getNativeBpm()
            : static_cast<double>(appState.getBPM()));

    const auto req = buildStemChopRequest(opts, src, projectBpm);
    const auto slices = mmg::MpcSampleChopper::chopWindow(src.wrappedSample->getBuffer(),
                                                          src.wrappedSample->sampleRate,
                                                          src.wrappedSample->lengthInSamples,
                                                          req);
    if (slices.empty())
        return;

    mmg::MpcChopApplyOptions applyOpts;
    applyOpts.startPadIndex = 0;
    applyOpts.muteGroup = opts.muteGroup;
    applyOpts.playMode = opts.oneShot ? mmg::MpcPadPlayMode::OneShot : mmg::MpcPadPlayMode::NoteOn;
    applyOpts.bakedGainDb = opts.bakeGainAndReverse
        ? juce::jlimit(-24.0f, 24.0f, src.clipGainDb + src.trackGainTrimDb)
        : 0.0f;
    applyOpts.bakedReverse = opts.bakeGainAndReverse && src.clipReverse;

    const juce::String summary = "Chopped " + src.displayName
        + " -> " + juce::String(static_cast<int>(slices.size())) + " MPC Pads";
    commitSharedSampleChopsToPads(src.wrappedSample, slices, applyOpts, src.displayName, summary);
}

void VisualizationPanel::handleOpenStemInChopEditorRequested(int trackIdx,
                                                             int clipOrdinal,
                                                             const UI::AudioStemInspector::StemChopUiOptions& opts)
{
    ResolvedStemChopSource src;
    if (!resolveStemChopSource(trackIdx, clipOrdinal, src))
        return;

    stopStemAuditionIfActive();

    const double projectBpm = juce::jmax(20.0,
        audioEngine.getNativeBpm() > 0.0
            ? audioEngine.getNativeBpm()
            : static_cast<double>(appState.getBPM()));

    const auto req = buildStemChopRequest(opts, src, projectBpm);
    const auto slices = mmg::MpcSampleChopper::chopWindow(src.wrappedSample->getBuffer(),
                                                          src.wrappedSample->sampleRate,
                                                          src.wrappedSample->lengthInSamples,
                                                          req);
    clearStemChopPreviewCache();

    const juce::String summary = "Chop Editor: " + src.displayName
        + " (" + juce::String(static_cast<int>(slices.size())) + " slices)";
    if (mpcPadDeck != nullptr)
        mpcPadDeck->openChopViewWithSharedSample(src.wrappedSample, slices, projectBpm, summary);

    mpcPadDeckVisible = true;
    showTab(1);
    if (pianoRoll != nullptr)
        pianoRoll->setPadDeckVisible(true);
    pianoRollPadDeckToggled(true);
    infoLabel.setText(summary, juce::dontSendNotification);
}

bool VisualizationPanel::commitSharedSampleChopsToPads(
    std::shared_ptr<const mmg::MpcPadSampleData> wrappedSample,
    const std::vector<mmg::MpcChopSlice>& slices,
    const mmg::MpcChopApplyOptions& applyOpts,
    const juce::String& sampleDisplayName,
    const juce::String& statusSummary)
{
    if (wrappedSample == nullptr || slices.empty())
        return false;

    stopStemAuditionIfActive();

    const juce::String cleanDisplay = sampleDisplayName.trim().isNotEmpty()
        ? sampleDisplayName.trim()
        : juce::String("Chop");
    const juce::String sampleTrackName = "Sample: " + cleanDisplay;

    // Determine target track & whether to allocate a new Sample Track FIRST so applying
    // chops NEVER mutates the previously selected track's per-track MpcPadSampler.
    auto& ps = appState.getProjectState();
    const int curTrackIdx = (currentTab == 1 && pianoRoll != nullptr && pianoRoll->getSoloedTrack() >= 0)
        ? pianoRoll->getSoloedTrack()
        : selectedTrackIndex;
    auto curTrackNode = (curTrackIdx >= 0) ? ps.findTrackNode(curTrackIdx) : juce::ValueTree();
    bool reuseExistingMpcTrack = curTrackNode.isValid()
        && !Project::ProjectState::isAudioTrack(curTrackNode)
        && curTrackNode.getProperty(Project::IDs::instrumentId).toString().trim() == "mpc_pads";

    int targetProjectTrackIdx = reuseExistingMpcTrack ? curTrackIdx : -1;
    juce::ValueTree targetTrackNode = reuseExistingMpcTrack ? curTrackNode : juce::ValueTree();

    // If re-chopping the exact same stem while focused on its Audio Stem track, reuse its
    // existing "Sample: <name>" mpc_pads track in place instead of spawning duplicate tracks.
    if (!reuseExistingMpcTrack)
    {
        if (auto mixerNode = ps.getMixerNode(); mixerNode.isValid())
        {
            for (const auto& child : mixerNode)
            {
                if (!child.hasType(Project::IDs::TRACK) || Project::ProjectState::isAudioTrack(child))
                    continue;
                if (child.getProperty(Project::IDs::instrumentId).toString().trim() == "mpc_pads"
                    && child.getProperty(Project::IDs::name).toString().trim().equalsIgnoreCase(sampleTrackName))
                {
                    reuseExistingMpcTrack = true;
                    targetTrackNode = child;
                    targetProjectTrackIdx = static_cast<int>(child.getProperty(Project::IDs::index, -1));
                    break;
                }
            }
        }
    }

    const bool createNewSampleTrack = !reuseExistingMpcTrack;
    int existingAudioCh = -1;
    if (reuseExistingMpcTrack && targetTrackNode.isValid())
    {
        existingAudioCh = targetTrackNode.hasProperty(Project::IDs::midiChannel)
            ? juce::jlimit(0, 15, static_cast<int>(targetTrackNode.getProperty(Project::IDs::midiChannel)))
            : juce::jlimit(0, 15, juce::jmax(0, targetProjectTrackIdx));
    }

    // Stage the chop layout off-track (zero PCM copy) so live track samplers stay untouched
    // until commitMpcChopToPadsTransaction resolves the exact target channel.
    mmg::MpcPadSampler stagingSampler;
    if (reuseExistingMpcTrack && existingAudioCh >= 0)
        stagingSampler.copyPadSlotsFrom(audioEngine.getMpcPadSamplerForTrack(existingAudioCh));

    const int applied = stagingSampler.applyChopsToPads(wrappedSample, slices, applyOpts);
    if (applied <= 0)
        return false;

    std::array<mmg::MpcPadConfig, 16> padConfigs {};
    for (int p = 0; p < mmg::MpcPadSampler::numPads; ++p)
        padConfigs[static_cast<size_t>(p)] = stagingSampler.getPadConfig(p);

    juce::StringArray maskTokens;
    for (int t = 0; t < 16; ++t)
        maskTokens.add(juce::String(static_cast<int>(audioEngine.getMpcTrackPadMuteMask(t))));
    const juce::String muteMasksCsv = maskTokens.joinIntoString(",");

    int outProjectTrackIdx = reuseExistingMpcTrack ? targetProjectTrackIdx : -1;
    int outAudioMidiChannel = existingAudioCh;
    bool committed = false;
    {
        juce::ScopedValueSetter<bool> padGuard(isUpdatingMpcPads, true);
        committed = ps.commitMpcChopToPadsTransaction(padConfigs,
                                                     createNewSampleTrack ? -1 : existingAudioCh,
                                                     muteMasksCsv,
                                                     createNewSampleTrack,
                                                     sampleTrackName,
                                                     outProjectTrackIdx,
                                                     outAudioMidiChannel,
                                                     cleanDisplay);
    }

    if (!committed)
        return false;

    if (reuseExistingMpcTrack && outProjectTrackIdx < 0)
        outProjectTrackIdx = targetProjectTrackIdx;
    if (outAudioMidiChannel < 0)
        outAudioMidiChannel = juce::jlimit(0, 15, outProjectTrackIdx >= 0 ? outProjectTrackIdx : 0);

    audioEngine.getMpcPadSamplerForTrack(outAudioMidiChannel).copyPadSlotsFrom(stagingSampler);
    audioEngine.setTrackMpcSampleOnly(outAudioMidiChannel, true);
    audioEngine.setMpcPadPlaybackTrack(outAudioMidiChannel);
    audioEngine.setMpcPadMidiTrack(outAudioMidiChannel);

    if (outProjectTrackIdx >= 0)
    {
        while (trackIsDrumKit.size() <= outProjectTrackIdx)
            trackIsDrumKit.add(false);
        trackIsDrumKit.set(outProjectTrackIdx, true);

        while (trackInstrumentIds.size() <= outProjectTrackIdx)
            trackInstrumentIds.add("default_sine");
        trackInstrumentIds.set(outProjectTrackIdx, "mpc_pads");

        selectedTrackIndex = outProjectTrackIdx;
    }

    if (audioEngine.hasAudioFileLoaded() && audioEngine.hasMidiLoaded() && !audioEngine.isPreferLiveTracksMix())
    {
        if (onPlaybackModeToggled)
        {
            onPlaybackModeToggled(true);
        }
        else
        {
            audioEngine.setPreferLiveTracksMix(true);
            appState.getProjectState().setPreferLiveMix(true);
            setMasterWavPlaybackMode(false);
        }
    }

    clearStemChopPreviewCache();

    int totalTrackCount = ps.getMixerNode().getNumChildren();
    if (arrangementView != nullptr)
    {
        totalTrackCount = juce::jmax(totalTrackCount, arrangementView->getTrackList().getTrackCount());
        if (outProjectTrackIdx >= 0)
            arrangementView->getTrackList().selectTrack(outProjectTrackIdx);
    }

    if (pianoRoll != nullptr)
    {
        if (totalTrackCount > 0)
            pianoRoll->setTrackCount(totalTrackCount);
        if (outProjectTrackIdx >= 0)
            pianoRoll->soloTrack(outProjectTrackIdx);
        pianoRoll->setAudioInspectorOverlayMode(false);
    }

    mpcPadDeckVisible = true;
    showTab(1);
    if (pianoRoll != nullptr)
        pianoRoll->setPadDeckVisible(true);
    pianoRollPadDeckToggled(true);

    updateDefaultSynthControlsVisibility();
    updatePianoRollDrumModeForCurrentSoloTrack();
    syncMpcPadDeckTrackContext();
    if (pianoRoll != nullptr)
        pianoRoll->repaint();

    if (mpcPadDeck != nullptr)
        mpcPadDeck->showPadsViewAndRefresh(statusSummary);
    if (statusSummary.isNotEmpty())
        infoLabel.setText(statusSummary, juce::dontSendNotification);

    return true;
}

void VisualizationPanel::scheduleMpcPadsReloadFromProjectState()
{
    if (isUpdatingMpcPads || pendingMpcPadsUndoSync)
        return;

    pendingMpcPadsUndoSync = true;
    juce::Component::SafePointer<VisualizationPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis]() {
        if (safeThis == nullptr)
            return;
        safeThis->pendingMpcPadsUndoSync = false;
        if (safeThis->isUpdatingMpcPads || safeThis->mpcPadDeck == nullptr)
            return;

        auto& ps = safeThis->appState.getProjectState();
        auto rootPadsNode = ps.getState().getChildWithName(Project::IDs::MPC_PADS);
        bool hasAnyPersistedPads = (rootPadsNode.isValid() && rootPadsNode.getNumChildren() > 0);
        if (!hasAnyPersistedPads)
        {
            if (auto mixerNode = ps.getMixerNode(); mixerNode.isValid())
            {
                for (const auto& trackNode : mixerNode)
                {
                    if (!trackNode.hasType(Project::IDs::TRACK) || Project::ProjectState::isAudioTrack(trackNode))
                        continue;
                    auto trackPads = trackNode.getChildWithName(Project::IDs::MPC_PADS);
                    if (trackPads.isValid() && trackPads.getNumChildren() > 0)
                    {
                        hasAnyPersistedPads = true;
                        break;
                    }
                }
            }
        }
        if (!hasAnyPersistedPads)
        {
            safeThis->audioEngine.resetAllMpcPadSamplersToDefaults();
            safeThis->mpcPadDeck->repaint();
        }
        else
        {
            safeThis->mpcPadDeck->loadPadsFromProjectState();
        }

        safeThis->syncMpcPadDeckTrackContext();
        safeThis->updatePianoRollDrumModeForCurrentSoloTrack();
        if (safeThis->pianoRoll != nullptr)
            safeThis->pianoRoll->repaint();
    });
}

void VisualizationPanel::setStemStudioPoppedOut(bool shouldPopOut)
{
    if (audioStemInspector == nullptr || isChangingStemPopOut)
        return;

    juce::ScopedValueSetter<bool> popOutGuard(isChangingStemPopOut, true);

    if (shouldPopOut)
    {
        if (audioStemInspector->isPoppedOut() && stemStudioPopOutWindow != nullptr)
        {
            stemStudioPopOutWindow->present(UI::StemStudioPopOutContent::kDefaultWidth,
                                            UI::StemStudioPopOutContent::kDefaultHeight,
                                            this);
            return;
        }

        auto& ps = appState.getProjectState();
        int activeTrackIdx = audioStemInspector->getBoundTrackIndex();
        if (activeTrackIdx < 0)
            activeTrackIdx = (currentTab == 1 && pianoRoll != nullptr) ? pianoRoll->getSoloedTrack() : selectedTrackIndex;
        if (activeTrackIdx < 0)
            activeTrackIdx = 0;

        auto trackNode = ps.findTrackNode(activeTrackIdx);
        juce::String trackName = trackNode.isValid()
            ? trackNode.getProperty(Project::IDs::name).toString().trim()
            : juce::String();
        if (trackName.isEmpty())
            trackName = "Audio " + juce::String(activeTrackIdx + 1);
        const juce::String busKey = trackNode.isValid()
            ? Project::ProjectState::getTrackFxBusKey(trackNode)
            : (boundAudioStemBusKey.isNotEmpty()
                   ? boundAudioStemBusKey
                   : Project::ProjectState::getMidiTrackFxBusKey(activeTrackIdx));
        boundAudioStemBusKey = busKey;

        removeChildComponent(audioStemInspector.get());
        audioStemInspector->setCollapsed(false);
        audioStemInspector->setPoppedOut(true);

        stemStudioPopOutContent = std::make_unique<UI::StemStudioPopOutContent>(audioStemInspector.get());
        stemStudioPopOutContent->setTargetInfo(busKey, trackName);
        {
            juce::ScopedValueSetter<bool> guard(isUpdatingTrackDeviceStrip, true);
            const auto chain = parseFxChainJsonString(ps.getFXChainForBus(busKey));
            stemStudioPopOutContent->setFxChain(busKey, chain);
        }

        stemStudioPopOutContent->onFxParamLiveChanged = [this](const juce::String& bk,
                                                               const juce::String& slotId,
                                                               const juce::String& paramKey,
                                                               float value) {
            if (isUpdatingTrackDeviceStrip)
                return;
            applyTrackDeviceStripLiveParamToEngine(bk, slotId, paramKey, value);
        };
        stemStudioPopOutContent->onFxChainChanged = [this](const juce::String& bk, const FXChainData& ch) {
            if (isUpdatingTrackDeviceStrip)
                return;
            juce::ScopedValueSetter<bool> guard(isUpdatingTrackDeviceStrip, true);
            const juce::var chainVar = serializeFxChainToVar(ch);
            const juce::String chainJson = juce::JSON::toString(chainVar, true);
            appState.getProjectState().setFXChainForBus(bk, chainJson);
            applyTrackDeviceStripFxChainToEngine(bk, ch);
            if (trackDeviceStrip != nullptr && trackDeviceStrip->getActiveBusKey() == bk)
                trackDeviceStrip->setFxChain(bk, ch);
            if (audioStemInspector != nullptr)
                audioStemInspector->setFxCount(ch.size());
            if (onDeviceStripFxChainChanged)
                onDeviceStripFxChainChanged(bk, ch);
        };
        stemStudioPopOutContent->onOpenFullFxDrawerRequested = [this](const juce::String& bk) {
            if (onDeviceStripOpenFullFxDrawerRequested)
            {
                onDeviceStripOpenFullFxDrawerRequested(bk);
                return;
            }
            const int fallbackIdx = juce::jmax(0, selectedTrackIndex);
            listeners.call([fallbackIdx](Listener& l) {
                l.trackOpenFxChainRequested(fallbackIdx);
            });
        };

        const juce::String title = "Apollo Stem Studio - " + trackName;
        stemStudioPopOutWindow = std::make_unique<FloatingToolWindow>(
            title, AppColours::surface, stemStudioPopOutContent.get());
        stemStudioPopOutWindow->setResizeLimits(UI::StemStudioPopOutContent::kMinWidth,
                                                UI::StemStudioPopOutContent::kMinHeight,
                                                1920,
                                                1080);
        juce::Component::SafePointer<VisualizationPanel> safeThis(this);
        stemStudioPopOutWindow->onWindowClosed = [safeThis]() {
            if (safeThis != nullptr)
                safeThis->setStemStudioPoppedOut(false);
        };

        stemStudioPopOutWindow->present(UI::StemStudioPopOutContent::kDefaultWidth,
                                        UI::StemStudioPopOutContent::kDefaultHeight,
                                        this);
        stemStudioPopOutContent->setVisible(true);
        stemStudioPopOutContent->resized();
        audioStemInspector->setVisible(true);
        audioStemInspector->resized();

        if (pianoRoll != nullptr && pianoRoll->isAudioInspectorOverlayMode())
            pianoRoll->setAudioInspectorOverlayMode(false);

        resized();
        repaint();
    }
    else
    {
        const bool alreadyCleanlyDocked = !audioStemInspector->isPoppedOut()
            && stemStudioPopOutWindow == nullptr
            && stemStudioPopOutContent == nullptr
            && audioStemInspector->getParentComponent() == this;
        if (alreadyCleanlyDocked)
            return;

        stopStemAuditionIfActive();

        // Keep callback closure alive on the stack if invoked from FloatingToolWindow::closeButtonPressed()
        std::function<void()> savedCloseCallback;
        if (stemStudioPopOutWindow != nullptr)
        {
            savedCloseCallback = std::move(stemStudioPopOutWindow->onWindowClosed);
            stemStudioPopOutWindow->clearContentComponent();
            stemStudioPopOutWindow->setVisible(false);
            stemStudioPopOutWindow.reset();
        }

        if (stemStudioPopOutContent != nullptr)
        {
            stemStudioPopOutContent->onFxChainChanged = nullptr;
            stemStudioPopOutContent->onFxParamLiveChanged = nullptr;
            stemStudioPopOutContent->onOpenFullFxDrawerRequested = nullptr;
            stemStudioPopOutContent->onFxDrawerToggled = nullptr;
            stemStudioPopOutContent->detachHostedInspector();
            stemStudioPopOutContent.reset();
        }

        addChildComponent(*audioStemInspector);
        audioStemInspector->setPoppedOut(false);
        audioStemInspector->setCollapsed(false);
        audioStemInspector->setLayoutMode(currentTab == 1
                                              ? UI::AudioStemInspector::LayoutMode::FullEditor
                                              : UI::AudioStemInspector::LayoutMode::CompactDock);

        refreshAudioStemInspectorFromProjectState();
        refreshTrackDeviceStripFromProjectState();
        resized();
        if (audioStemInspector->isVisible())
            audioStemInspector->resized();
        repaint();
    }
}

void VisualizationPanel::closeStemStudioPopOutForTest()
{
    if (stemStudioPopOutWindow != nullptr)
        stemStudioPopOutWindow->closeButtonPressed();
    else
        setStemStudioPoppedOut(false);
}

FXChainData VisualizationPanel::parseFxChainJsonString(const juce::String& jsonText)
{
    FXChainData chain;
    const auto trimmed = jsonText.trim();
    if (trimmed.isEmpty() || trimmed == "[]")
        return chain;

    const auto parsed = juce::JSON::parse(trimmed);
    if (auto* arr = parsed.getArray())
    {
        for (const auto& item : *arr)
            chain.add(FXUnit::fromJSON(item));
    }
    return chain;
}

juce::var VisualizationPanel::serializeFxChainToVar(const FXChainData& chain)
{
    juce::Array<juce::var> arr;
    for (const auto& unit : chain)
        arr.add(unit.toJSON());
    return juce::var(arr);
}

void VisualizationPanel::applyTrackDeviceStripFxChainToEngine(const juce::String& busKey, const FXChainData& chain)
{
    const juce::String cleanKey = busKey.trim();
    const juce::var chainVar = serializeFxChainToVar(chain);

    if (cleanKey == "master" || cleanKey == "drums" || cleanKey == "bass" || cleanKey == "melodic")
    {
        audioEngine.setBusFXChain(cleanKey, chainVar);
    }
    else if (cleanKey.startsWith("audio_track_"))
    {
        const int audioTrackId = cleanKey.fromFirstOccurrenceOf("audio_track_", false, false).getIntValue();
        if (audioTrackId > 0)
            audioEngine.getAudioTrackEngine().setTrackFXChain(audioTrackId, chainVar);
    }
    else if (cleanKey.startsWith("track_"))
    {
        const int projTrackIdx = cleanKey.fromFirstOccurrenceOf("track_", false, false).getIntValue();
        const int audioCh = resolveAudioChannelForProjectTrack(appState.getProjectState(), projTrackIdx);
        if (audioCh >= 0 && audioCh < 16)
            audioEngine.setMidiTrackFXChain(audioCh, chainVar);
    }

    audioEngine.collectRetiredLiveFxChains();
}

void VisualizationPanel::applyTrackDeviceStripLiveParamToEngine(const juce::String& busKey,
                                                                const juce::String& slotId,
                                                                const juce::String& paramKey,
                                                                float value)
{
    const juce::String cleanKey = busKey.trim();
    if (cleanKey == "master" || cleanKey == "drums" || cleanKey == "bass" || cleanKey == "melodic")
    {
        audioEngine.setBusFXParameterLive(cleanKey, slotId, paramKey, value);
    }
    else if (cleanKey.startsWith("audio_track_"))
    {
        const int audioTrackId = cleanKey.fromFirstOccurrenceOf("audio_track_", false, false).getIntValue();
        if (audioTrackId > 0)
            audioEngine.getAudioTrackEngine().setTrackFXParameterLive(audioTrackId, slotId, paramKey, value);
    }
    else if (cleanKey.startsWith("track_"))
    {
        const int projTrackIdx = cleanKey.fromFirstOccurrenceOf("track_", false, false).getIntValue();
        const int audioCh = resolveAudioChannelForProjectTrack(appState.getProjectState(), projTrackIdx);
        if (audioCh >= 0 && audioCh < 16)
            audioEngine.setMidiTrackFXParameterLive(audioCh, slotId, paramKey, value);
    }
}

void VisualizationPanel::scheduleTrackDeviceStripRefresh()
{
    if (pendingTrackDeviceStripRefresh)
        return;
    pendingTrackDeviceStripRefresh = true;
    const uint32_t scheduledGen = trackDeviceStripRefreshGen;
    juce::Component::SafePointer<VisualizationPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis, scheduledGen]() {
        if (safeThis == nullptr)
            return;
        safeThis->pendingTrackDeviceStripRefresh = false;
        if (safeThis->isUpdatingTrackDeviceStrip)
            return;
        if (safeThis->trackDeviceStripRefreshGen != scheduledGen)
            return;
        safeThis->refreshTrackDeviceStripFromProjectState();
    });
}

void VisualizationPanel::refreshTrackDeviceStripFromProjectState()
{
    if (trackDeviceStrip == nullptr)
        return;
    ++trackDeviceStripRefreshGen;
    ++trackDeviceStripRefreshCountForTest;

    const bool fullAudioOverlay = (currentTab == 1)
        && audioStemInspector != nullptr
        && audioStemInspector->isVisible()
        && !audioStemInspector->isPoppedOut()
        && audioStemInspector->getParentComponent() == this
        && audioStemInspector->getLayoutMode() == UI::AudioStemInspector::LayoutMode::FullEditor;
    const bool shouldShow = (currentTab == 0 || currentTab == 1) && !fullAudioOverlay;

    auto& ps = appState.getProjectState();
    int activeTrackIdx = selectedTrackIndex;
    if (currentTab == 1 && pianoRoll != nullptr && pianoRoll->getSoloedTrack() >= 0)
        activeTrackIdx = pianoRoll->getSoloedTrack();
    if (activeTrackIdx < 0)
        activeTrackIdx = 0;

    juce::String trackBusKey = Project::ProjectState::getMidiTrackFxBusKey(activeTrackIdx);
    juce::String targetName = "Track " + juce::String(activeTrackIdx + 1);
    juce::String badge = "MIDI";
    juce::Colour accent = AppColours::primaryLight;

    auto trackNode = ps.findTrackNode(activeTrackIdx);
    if (trackNode.isValid())
    {
        const juce::String propName = trackNode.getProperty(Project::IDs::name).toString().trim();
        if (propName.isNotEmpty())
            targetName = propName;

        trackBusKey = Project::ProjectState::getTrackFxBusKey(trackNode);

        if (Project::ProjectState::isAudioTrack(trackNode))
        {
            const bool isStem = targetName.containsIgnoreCase("stem")
                || targetName.containsIgnoreCase("neural");
            badge = isStem ? "STEM" : "AUD";
            accent = AppColours::mpcAccent;
        }
        else
        {
            const juce::String instId = trackNode.getProperty(Project::IDs::instrumentId).toString().trim();
            if (mmg::ApolloAnalogSynth::isApolloStudioSynthId(instId))
            {
                badge = "SYNTH";
                accent = juce::Colour(0xFFFFB74D);
            }
            else if (instId.isEmpty() || instId == "default_sine")
            {
                badge = "SINE";
                accent = AppColours::primary;
            }
        }
    }

    const bool externalInspectorDockedBeside =
        (!defaultSynthGroup.isVisible()
         && ((synthInspector != nullptr && synthInspector->isVisible()
              && !synthInspector->isPoppedOut() && synthInspector->getParentComponent() == this)
             || (currentTab == 0 && audioStemInspector != nullptr && audioStemInspector->isVisible()
                 && !audioStemInspector->isPoppedOut() && audioStemInspector->getParentComponent() == this
                 && audioStemInspector->getLayoutMode() == UI::AudioStemInspector::LayoutMode::CompactDock)));

    {
        juce::ScopedValueSetter<bool> guard(isUpdatingTrackDeviceStrip, true);
        trackDeviceStrip->setExternalInspectorDocked(externalInspectorDockedBeside);
        trackDeviceStrip->setTargetInfo(trackBusKey, targetName, badge, accent);
        const juce::String effectiveBusKey = trackDeviceStrip->getActiveBusKey();
        const auto chain = parseFxChainJsonString(ps.getFXChainForBus(effectiveBusKey));
        trackDeviceStrip->setFxChain(effectiveBusKey, chain);

        // Slice 16.1: Keep AudioStemInspector FX (N) badge & floating Stem Studio FX drawer live-synced
        const juce::String stemSyncBusKey = boundAudioStemBusKey.isNotEmpty()
            ? boundAudioStemBusKey
            : ((trackNode.isValid() && Project::ProjectState::isAudioTrack(trackNode)) ? trackBusKey : juce::String());
        if (stemSyncBusKey.isNotEmpty())
        {
            const auto stemChain = (stemSyncBusKey == effectiveBusKey)
                ? chain
                : parseFxChainJsonString(ps.getFXChainForBus(stemSyncBusKey));
            if (audioStemInspector != nullptr)
                audioStemInspector->setFxCount(stemChain.size());
            if (stemStudioPopOutContent != nullptr)
                stemStudioPopOutContent->setFxChain(stemSyncBusKey, stemChain);
        }
    }

    const bool visChanged = (trackDeviceStrip->isVisible() != shouldShow);
    trackDeviceStrip->setVisible(shouldShow);
    if (visChanged)
    {
        resized();
        repaint();
    }
}

void VisualizationPanel::setExternalFxDrawerOpen(bool open)
{
    if (externalFxDrawerOpen == open)
        return;

    externalFxDrawerOpen = open;
    if (trackDeviceStrip != nullptr)
    {
        if (open)
        {
            trackDeviceStripCollapsedBeforeDrawer = trackDeviceStrip->isCollapsed();
            trackDeviceStrip->setCollapsed(true);
        }
        else
        {
            trackDeviceStrip->setCollapsed(trackDeviceStripCollapsedBeforeDrawer);
        }
    }

    resized();
    repaint();
}

void VisualizationPanel::timerCallback()
{
    if (audioStemInspector == nullptr || !audioStemInspector->isVisible())
    {
        stopTimer();
        return;
    }

    float peak = 0.0f;
    float rms = 0.0f;
    if (boundAudioStemTrackId > 0)
    {
        const auto meters = audioEngine.getAudioTrackEngine().getTrackMeters(boundAudioStemTrackId);
        peak = meters.outputPeak;
        rms = meters.outputRms;
    }

    const double playheadSec = audioEngine.getPlaybackPosition();
    audioStemInspector->setLiveMeters(peak, peak, rms, rms,
                                      playheadSec,
                                      boundAudioStemClipStartSec,
                                      boundAudioStemClipDurSec);
    syncAudioStemTransportLoopState();
}

void VisualizationPanel::arrangementTrackLoadSF2Requested(int trackIndex)
{
    DBG("Track " << trackIndex << " SF2 load requested");
    listeners.call([trackIndex](Listener& l) {
        l.trackLoadSF2Requested(trackIndex);
    });
}

void VisualizationPanel::arrangementTrackLoadSFZRequested(int trackIndex)
{
    DBG("Track " << trackIndex << " SFZ load requested");
    listeners.call([trackIndex](Listener& l) {
        l.trackLoadSFZRequested(trackIndex);
    });
}

void VisualizationPanel::arrangementTrackOpenFxChainRequested(int trackIndex)
{
    listeners.call([trackIndex](Listener& l) {
        l.trackOpenFxChainRequested(trackIndex);
    });
}

void VisualizationPanel::arrangementMidiTrackRecordArmChanged(int trackIndex, bool armed)
{
    if (isSyncingMidiRecordState)
        return;
    if (trackIndex < 0 || appState.getProjectState().isTrackAudio(trackIndex))
        return;

    const bool wasArmed = lastMidiRecordArmed || isMidiRecordOrOverdubArmed() || audioEngine.isRecordingArmed();
    {
        juce::ScopedValueSetter<bool> guard(isSyncingMidiRecordState, true);
        if (armed)
        {
            if (arrangementView != nullptr && arrangementView->getSelectedTrackIndex() != trackIndex)
                arrangementView->getTrackList().selectTrack(trackIndex);
            arrangementTrackSelected(trackIndex);

            if (arrangementView != nullptr)
                arrangementView->setMidiTrackRecordOverdubState(trackIndex, true, false);
            if (mpcPadDeck != nullptr)
                mpcPadDeck->setRecordOverdubState(true, false, "Record ON: MIDI/Pad hits record into active track");
            else
                audioEngine.setRecordingArmed(true);
            lastMidiRecordArmed = true;
        }
        else
        {
            if (arrangementView != nullptr)
                arrangementView->setMidiTrackRecordOverdubState(-1, false, false);
            if (mpcPadDeck != nullptr)
                mpcPadDeck->setRecordOverdubState(false, false, "Record OFF");
            else
                audioEngine.setRecordingArmed(false);
            lastMidiRecordArmed = false;
        }
    }

    if (wasArmed && !armed)
        notifyMidiRecordDisarmed();
}

void VisualizationPanel::arrangementTrackOverdubChanged(int trackIndex, bool overdub)
{
    if (isSyncingMidiRecordState)
        return;
    if (trackIndex < 0 || appState.getProjectState().isTrackAudio(trackIndex))
        return;

    const bool wasArmed = lastMidiRecordArmed || isMidiRecordOrOverdubArmed() || audioEngine.isRecordingArmed();
    {
        juce::ScopedValueSetter<bool> guard(isSyncingMidiRecordState, true);
        if (overdub)
        {
            if (arrangementView != nullptr && arrangementView->getSelectedTrackIndex() != trackIndex)
                arrangementView->getTrackList().selectTrack(trackIndex);
            arrangementTrackSelected(trackIndex);

            if (arrangementView != nullptr)
                arrangementView->setMidiTrackRecordOverdubState(trackIndex, false, true);
            if (mpcPadDeck != nullptr)
                mpcPadDeck->setRecordOverdubState(false, true, "Overdub ON: layering new hits over existing track notes");
            else
                audioEngine.setRecordingArmed(true);
            lastMidiRecordArmed = true;
        }
        else
        {
            if (arrangementView != nullptr)
                arrangementView->setMidiTrackRecordOverdubState(-1, false, false);
            if (mpcPadDeck != nullptr)
                mpcPadDeck->setRecordOverdubState(false, false, "Overdub OFF");
            else
                audioEngine.setRecordingArmed(false);
            lastMidiRecordArmed = false;
        }
    }

    if (wasArmed && !overdub)
        notifyMidiRecordDisarmed();
}

void VisualizationPanel::arrangementStatusMessage(const juce::String& message, bool isError)
{
    infoLabel.setText(message, juce::dontSendNotification);
    listeners.call([&message, isError](Listener& l) {
        l.statusMessageRequested(message, isError);
    });
}

//==============================================================================
void VisualizationPanel::addListener(Listener* listener)
{
    listeners.add(listener);
}

void VisualizationPanel::removeListener(Listener* listener)
{
    listeners.remove(listener);
}

//==============================================================================
void VisualizationPanel::setMasterWavPlaybackMode(bool isMasterWav)
{
    if (arrangementView != nullptr)
        arrangementView->setMasterWavPlaybackMode(isMasterWav);
    if (synthInspector != nullptr && synthInspector->isVisualizerVisible())
        synthInspector->repaint();
}

bool VisualizationPanel::isMasterWavPlaybackMode() const
{
    return arrangementView != nullptr && arrangementView->isMasterWavPlaybackMode();
}

int VisualizationPanel::getMixModeButtonWidth() const
{
    return arrangementView != nullptr ? arrangementView->getMixModeButtonWidth() : 0;
}

void VisualizationPanel::setTakesToggleAvailable(bool hasTakes, bool isOpen)
{
    const bool normalizedOpen = hasTakes && isOpen;
    const bool visibilityChanged = (takesToggleAvailable != hasTakes) || (takesToggleButton.isVisible() != hasTakes);
    takesToggleAvailable = hasTakes;
    takesToggleOpen = normalizedOpen;
    takesToggleButton.setVisible(hasTakes);
    updateTakesToggleButtonStyle();
    if (visibilityChanged)
        resized();
    repaint();
}

void VisualizationPanel::updateTakesToggleButtonStyle()
{
    takesToggleButton.setButtonText("Takes");
    takesToggleButton.setColour(juce::TextButton::buttonColourId,
                                takesToggleOpen ? AppColours::primary : AppColours::surfaceRaised);
    takesToggleButton.setColour(juce::TextButton::textColourOnId,
                                takesToggleOpen ? juce::Colours::white : AppColours::primaryLight);
    takesToggleButton.setColour(juce::TextButton::textColourOffId,
                                takesToggleOpen ? juce::Colours::white : AppColours::primaryLight);
    takesToggleButton.setTooltip(takesToggleOpen ? "Hide Take Lanes drawer" : "Show Take Lanes drawer");
    takesToggleButton.repaint();
}

void VisualizationPanel::refreshTrackTakeBadges()
{
    if (arrangementView != nullptr)
        arrangementView->refreshTrackTakeBadges();
}

namespace
{
juce::String normalizeStemConditioningMode(const juce::String& mode)
{
    const auto trimmed = mode.trim().toLowerCase();
    if (trimmed == "drums_bass_only"
        || trimmed == "rhythm_bed"
        || trimmed == "full_mix"
        || trimmed == "prompt_only")
    {
        return trimmed;
    }
    if (trimmed == "none")
        return "prompt_only";
    return "rhythm_bed";
}

juce::String normalizeStemBedFollowPreset(const juce::String& preset)
{
    const auto trimmed = preset.trim().toLowerCase();
    if (trimmed == "independent" || trimmed == "tight" || trimmed == "balanced")
        return trimmed;
    return "balanced";
}

juce::String resolveStemTrackDisplayName(const juce::ValueTree& trackNode, int fallbackOrdinal)
{
    juce::String name = trackNode.getProperty(Project::IDs::name).toString().trim();
    if (name.isEmpty())
    {
        const int idx = (int)trackNode.getProperty(Project::IDs::index, fallbackOrdinal);
        name = (Project::ProjectState::isAudioTrack(trackNode) ? "Audio " : "Track ")
             + juce::String(idx + 1);
    }
    return name;
}

juce::String resolveStemTrackInstrumentId(const juce::ValueTree& trackNode)
{
    if (Project::ProjectState::isAudioTrack(trackNode))
        return {};

    juce::String instrumentId = trackNode.getProperty(Project::IDs::instrumentId).toString().trim();
    if (instrumentId.isEmpty())
    {
        const int midiChannel = trackNode.hasProperty(Project::IDs::midiChannel)
            ? (int)trackNode.getProperty(Project::IDs::midiChannel)
            : (int)trackNode.getProperty(Project::IDs::index, -1);
        if (midiChannel == 9)
            instrumentId = "midi:drums";
        else if (trackNode.hasProperty(Project::IDs::midiProgram))
            instrumentId = "gm_program:"
                + juce::String(juce::jlimit(0, 127, (int)trackNode.getProperty(Project::IDs::midiProgram, 0)));
    }
    return instrumentId;
}

juce::String formatStemBedTrackList(const juce::StringArray& names)
{
    constexpr int kMaxShown = 4;
    juce::StringArray shown;
    const int limit = juce::jmin(kMaxShown, names.size());
    for (int i = 0; i < limit; ++i)
        shown.add(names[i]);

    juce::String out = shown.joinIntoString(" + ");
    if (names.size() > kMaxShown)
        out += " + " + juce::String(names.size() - kMaxShown) + " more";
    return out;
}

bool isOrchestralStemGenre(const juce::String& genre)
{
    const auto g = genre.trim().toLowerCase();
    return g.contains("cinematic")
        || g.contains("classical")
        || g.contains("orchestral")
        || g.contains("film_score")
        || g.contains("film score")
        || g.contains("symphon")
        || g.contains("soundtrack");
}

bool isBuiltInDefaultStemPrompt(const juce::String& prompt, const juce::String& genre = {})
{
    const auto trimmed = prompt.trim();
    if (trimmed.isEmpty())
        return true;

    static const char* const kRoles[] = {
        "lead", "strings", "pad", "brass", "vocal_texture", "choir", "woodwinds", "guitar", "solo"
    };
    for (const char* role : kRoles)
    {
        if (trimmed == VisualizationPanel::defaultPromptForStemRole(role, {})
            || trimmed == VisualizationPanel::defaultPromptForStemRole(role, "cinematic")
            || (genre.isNotEmpty() && trimmed == VisualizationPanel::defaultPromptForStemRole(role, genre)))
            return true;
    }
    return false;
}
} // namespace

juce::String VisualizationPanel::defaultPromptForStemRole(const juce::String& role, const juce::String& genre)
{
    const auto normalized = role.trim().toLowerCase();
    if (isOrchestralStemGenre(genre))
    {
        if (normalized == "brass")
            return "epic orchestral French horns, trumpets, and trombones playing rich legato brass fanfare and warm symphonic horn chords";
        if (normalized == "strings")
            return "lush orchestral string ensemble with expressive legato violins, violas, and warm cello swells in a concert hall";
        if (normalized == "woodwinds")
            return "warm orchestral woodwinds with expressive legato flutes, oboes, and clarinets in a concert hall";
        if (normalized == "choir" || normalized == "vocal_texture")
            return "ethereal symphonic choir with warm sustained legato choral harmonies in a concert hall";
        if (normalized == "pad")
            return "warm cinematic orchestral string and choral pad swell with lush concert hall ambience";
        if (normalized == "lead" || normalized == "solo")
            return "expressive solo orchestral horn and violin melody with lyrical legato phrasing and concert hall air";
    }

    if (normalized == "lead")
        return "expressive analog synth lead melody with smooth portamento and warm saturation";
    if (normalized == "pad")
        return "lush warm atmospheric synth pad swell with gentle stereo movement";
    if (normalized == "brass")
        return "dry punchy studio brass section, crisp trumpet and trombone stabs and horn riffs, close-mic acoustic brass only";
    if (normalized == "vocal_texture" || normalized == "choir")
        return "ethereal soulful vocal harmonies and airy choir texture";
    if (normalized == "guitar")
        return "clean expressive electric guitar chords and melodic fills with warm amp tone";
    if (normalized == "solo")
        return "expressive melodic solo improvisation with dynamic phrasing and room air";
    return "expressive soulful acoustic strings swell with warm room air";
}

bool VisualizationPanel::isMelodicTimbralStemRole(const juce::String& role) noexcept
{
    try
    {
        const auto norm = role.trim().toLowerCase();
        return norm == "brass"
            || norm == "strings"
            || norm == "lead"
            || norm == "solo"
            || norm == "synth_lead"
            || norm == "guitar"
            || norm == "woodwinds"
            || norm == "vocal_texture"
            || norm == "choir";
    }
    catch (...)
    {
        return false;
    }
}

VisualizationPanel::StemConditionedParams VisualizationPanel::resolveConditionedStemParamsForRole(
    const juce::String& role,
    const juce::String& bedFollowPreset,
    const juce::String& conditioningMode)
{
    StemConditionedParams out;
    const juce::String mode = normalizeStemConditioningMode(conditioningMode);
    const juce::String preset = normalizeStemBedFollowPreset(bedFollowPreset);
    out.bedFollowPreset = preset;

    if (mode == "prompt_only")
    {
        out.conditioningMixLevel = 0.0;
        out.guidanceScale = 10.0;
        return out;
    }

    const bool isMelodicTimbral = isMelodicTimbralStemRole(role);
    if (preset == "independent")
    {
        out.conditioningMixLevel = 0.15;
        out.guidanceScale = 14.5;
    }
    else if (preset == "tight")
    {
        out.conditioningMixLevel = isMelodicTimbral ? 0.40 : 0.55;
        out.guidanceScale = isMelodicTimbral ? 12.5 : 11.5;
    }
    else
    {
        out.conditioningMixLevel = isMelodicTimbral ? 0.25 : 0.35;
        out.guidanceScale = isMelodicTimbral ? 13.5 : 12.0;
    }

    // Apply bleed safety caps matching MainComponent::buildNeuralStemRpcPayload
    if (mode == "full_mix")
        out.conditioningMixLevel = juce::jmin(0.20, out.conditioningMixLevel);
    else if (mode == "rhythm_bed" && isMelodicTimbral)
        out.conditioningMixLevel = juce::jmin(0.22, out.conditioningMixLevel);

    return out;
}

VisualizationPanel::StemRoleDefaults VisualizationPanel::resolveDefaultStemSettingsForRole(
    const juce::String& role,
    const juce::String& bedFollowPreset,
    bool hasPureRhythmTracks)
{
    juce::ignoreUnused(hasPureRhythmTracks);

    StemRoleDefaults out;
    const bool isMelodicTimbral = isMelodicTimbralStemRole(role);
    const juce::String preset = normalizeStemBedFollowPreset(bedFollowPreset);
    out.bedFollowPreset = preset;

    if (isMelodicTimbral)
    {
        out.conditioningMode = "prompt_only";
        out.conditioningMixLevel = 0.0;
        out.guidanceScale = 10.0;
        return out;
    }

    out.conditioningMode = "rhythm_bed";
    const auto condParams = resolveConditionedStemParamsForRole(role, preset, out.conditioningMode);
    out.conditioningMixLevel = condParams.conditioningMixLevel;
    out.guidanceScale = condParams.guidanceScale;
    return out;
}

void VisualizationPanel::triggerGenerateNeuralStemForTest(const NeuralStemUiRequest& req)
{
    NeuralStemUiRequest normalized = req;
    normalized.role = normalized.role.trim().toLowerCase();
    if (normalized.role.isEmpty())
        normalized.role = "strings";
    normalized.prompt = normalized.prompt.trim();
    normalized.startBar = juce::jmax(1, normalized.startBar);
    normalized.durationBars = juce::jlimit(1, 32, normalized.durationBars);
    normalized.conditioningMode = normalizeStemConditioningMode(normalized.conditioningMode);
    normalized.bedFollowPreset = normalizeStemBedFollowPreset(normalized.bedFollowPreset);
    if (normalized.conditioningMixLevel >= 0.0)
        normalized.conditioningMixLevel = juce::jlimit(0.0, 1.0, normalized.conditioningMixLevel);
    if (normalized.guidanceScale >= 0.0)
        normalized.guidanceScale = juce::jlimit(0.0, 30.0, normalized.guidanceScale);

    if (onGenerateNeuralStemRequested)
        onGenerateNeuralStemRequested(normalized);
}

juce::StringArray VisualizationPanel::getMatchingMidiTrackNamesForRole(const juce::String& role) const
{
    juce::StringArray matchedNames;
    const juce::String normalizedRole = role.trim().toLowerCase();
    if (normalizedRole.isEmpty())
        return matchedNames;

    auto mixer = appState.getProjectState().getMixerNode();
    for (int i = 0; i < mixer.getNumChildren(); ++i)
    {
        const auto child = mixer.getChild(i);
        if (!child.hasType(Project::IDs::TRACK))
            continue;
        if (Project::ProjectState::isAudioTrack(child))
            continue;
        if ((bool)child.getProperty(Project::IDs::mute, false))
            continue;

        const juce::String trackName = resolveStemTrackDisplayName(child, i);
        const juce::String instrumentId = resolveStemTrackInstrumentId(child);
        if (mmg::AudioEngine::doesTrackMatchStemRole(trackName, instrumentId, normalizedRole))
            matchedNames.add(trackName);
    }
    return matchedNames;
}

bool VisualizationPanel::hasMatchingMidiTrackForRole(const juce::String& role) const
{
    return !getMatchingMidiTrackNamesForRole(role).isEmpty();
}

bool VisualizationPanel::hasPureRhythmSectionTracks() const
{
    auto mixer = appState.getProjectState().getMixerNode();
    for (int i = 0; i < mixer.getNumChildren(); ++i)
    {
        const auto child = mixer.getChild(i);
        if (!child.hasType(Project::IDs::TRACK))
            continue;
        if (Project::ProjectState::isAudioTrack(child))
            continue;
        if ((bool)child.getProperty(Project::IDs::mute, false))
            continue;

        const juce::String trackName = resolveStemTrackDisplayName(child, i);
        const juce::String instrumentId = resolveStemTrackInstrumentId(child);
        const int midiChannel = child.hasProperty(Project::IDs::midiChannel)
            ? (int)child.getProperty(Project::IDs::midiChannel)
            : (int)child.getProperty(Project::IDs::index, i);
        if (mmg::AudioEngine::isTrackPureRhythmSection(trackName, instrumentId, midiChannel))
            return true;
    }
    return false;
}

juce::String VisualizationPanel::describeStemBed(const juce::String& role,
                                                 const juce::String& conditioningMode) const
{
    const juce::String normalizedMode = normalizeStemConditioningMode(conditioningMode);
    if (normalizedMode == "prompt_only")
        return "No audio bed - text prompt only";

    const juce::String normalizedRole = role.trim().toLowerCase();
    auto mixer = appState.getProjectState().getMixerNode();

    juce::StringArray audibleNames;
    juce::StringArray bedNames;
    juce::StringArray matchedNames;

    for (int i = 0; i < mixer.getNumChildren(); ++i)
    {
        const auto child = mixer.getChild(i);
        if (!child.hasType(Project::IDs::TRACK))
            continue;
        if ((bool)child.getProperty(Project::IDs::mute, false))
            continue;

        const juce::String trackName = resolveStemTrackDisplayName(child, i);
        const juce::String instrumentId = resolveStemTrackInstrumentId(child);
        const int midiChannel = Project::ProjectState::isAudioTrack(child)
            ? -1
            : (child.hasProperty(Project::IDs::midiChannel)
                ? (int)child.getProperty(Project::IDs::midiChannel)
                : (int)child.getProperty(Project::IDs::index, i));
        audibleNames.add(trackName);

        if (normalizedMode == "drums_bass_only")
        {
            if (mmg::AudioEngine::isTrackPureRhythmSection(trackName, instrumentId, midiChannel))
                bedNames.add(trackName);
            else
                matchedNames.add(trackName);
        }
        else if (normalizedMode == "rhythm_bed"
                 && mmg::AudioEngine::doesTrackMatchStemRole(trackName, instrumentId, normalizedRole))
        {
            matchedNames.add(trackName);
        }
        else
        {
            bedNames.add(trackName);
        }
    }

    if (audibleNames.isEmpty())
    {
        const bool hasMasterAudio = audioEngine.hasAudioFileLoaded()
                                    || appState.getGeneratedAudioFile().existsAsFile();
        if (!hasMasterAudio)
            return "No audio in project - text prompt only";
        if (normalizedMode == "drums_bass_only")
            return "Bed: Full Mix (Master Audio only - no separate Drums/Bass tracks)";
        if (normalizedMode == "full_mix")
            return "Bed: Full Mix (Master Audio)";
        return "Bed: Full Mix (no matching track to mute)";
    }

    if (normalizedMode == "full_mix")
        return "Bed: Full Mix (" + formatStemBedTrackList(audibleNames) + ")";

    if (normalizedMode == "drums_bass_only")
    {
        if (bedNames.isEmpty())
            return "Bed: Drums + Bass Only (0 rhythm tracks - prompt only; muting: "
                 + matchedNames.joinIntoString(", ") + ")";

        const juce::String countLabel = juce::String(bedNames.size())
            + (bedNames.size() == 1 ? " track" : " tracks");

        if (matchedNames.isEmpty())
            return "Bed: Drums + Bass Only (" + countLabel + ": " + formatStemBedTrackList(bedNames) + ")";

        return "Bed: Drums + Bass Only (" + countLabel + "; muting: "
             + matchedNames.joinIntoString(", ") + ")";
    }

    if (matchedNames.isEmpty())
        return "Bed: Full Mix (no matching track to mute)";

    if (bedNames.isEmpty())
        return "Bed: Full Mix (" + matchedNames.joinIntoString(", ") + " is the only track)";

    return "Bed: " + formatStemBedTrackList(bedNames)
         + " (muting: " + matchedNames.joinIntoString(", ") + ")";
}

juce::String VisualizationPanel::describeStemConditioningGuidance(const juce::String& role,
                                                                  const juce::String& conditioningMode,
                                                                  const juce::String& bedFollowPreset) const
{
    const juce::String mode = normalizeStemConditioningMode(conditioningMode);
    if (mode == "prompt_only")
        return "Prompt Only: AI receives text + BPM + Key only (zero song audio bed). Purest target instrument timbre.";

    const juce::String preset = normalizeStemBedFollowPreset(bedFollowPreset);
    const juce::String presetLabel = (preset == "independent")
        ? juce::String("Independent")
        : (preset == "tight" ? juce::String("Tight") : juce::String("Balanced"));

    const juce::String roleLabel = role.trim().isNotEmpty()
        ? role.trim().replaceCharacter('_', ' ')
        : juce::String("target");
    const juce::String bedSummary = describeStemBed(role, mode);

    if (mode == "drums_bass_only")
    {
        if (bedSummary.contains("0 rhythm tracks") || bedSummary.contains("No audio in project"))
            return "Drums + Bass Only: " + bedSummary + ". AI falls back to prompt-only timbre.";

        return "AI remixes Drums + Bass bed at " + presetLabel
             + " strength (" + bedSummary + "). Locks groove; keys/pads excluded.";
    }

    if (mode == "full_mix")
        return "Warning: AI remixes entire current mix via audio-to-audio at " + presetLabel
             + " strength (" + bedSummary + "). Strong bleed from existing instruments.";

    return "Warning: AI remixes ALL non-" + roleLabel + " tracks via audio-to-audio at " + presetLabel
         + " strength (" + bedSummary + "). Existing keys/pads may bleed into stem.";
}

void VisualizationPanel::dismissNeuralStemRequestDialog()
{
    if (neuralStemDialogWindow == nullptr)
        return;

    neuralStemDialogWindow->setVisible(false);
    juce::Component::SafePointer<VisualizationPanel> safeThis(this);
    if (juce::MessageManager::getInstanceWithoutCreating() != nullptr)
    {
        juce::MessageManager::callAsync([safeThis]() {
            if (safeThis != nullptr)
                safeThis->neuralStemDialogWindow.reset();
        });
    }
    else
    {
        neuralStemDialogWindow.reset();
    }
}

void VisualizationPanel::openNeuralStemRequestDialog()
{
    int defaultStartBar = 1;
    int defaultDurationBars = 8;
    if (hasCustomSelectionRange())
    {
        const int selStart0 = juce::jmax(0, getSelectionStartBar());
        const int selEnd0 = juce::jmax(selStart0 + 1, getSelectionEndBar());
        defaultStartBar = selStart0 + 1;
        defaultDurationBars = juce::jlimit(1, 32, selEnd0 - selStart0);
    }
    else
    {
        defaultStartBar = 1;
        defaultDurationBars = juce::jlimit(1, 16, juce::jmax(1, getEstimatedSongBars()));
    }

    class NeuralStemRequestContent : public juce::Component
    {
    public:
        NeuralStemRequestContent(
            int initStartBar,
            int initDurationBars,
            juce::String initGenre,
            std::function<bool()> hasPureRhythmCb,
            std::function<juce::String(const juce::String&, const juce::String&, const juce::String&)> describeGuidanceCb,
            std::function<juce::StringArray(const juce::String&)> getMatchingMidiNamesCb,
            std::function<void(const VisualizationPanel::NeuralStemUiRequest&)> onSubmitCb,
            std::function<void()> onSetupCb,
            std::function<void()> onCancelCb)
            : genre(std::move(initGenre)),
              hasPureRhythm(std::move(hasPureRhythmCb)),
              describeGuidance(std::move(describeGuidanceCb)),
              getMatchingMidiNames(std::move(getMatchingMidiNamesCb)),
              onSubmit(std::move(onSubmitCb)),
              onSetup(std::move(onSetupCb)),
              onCancel(std::move(onCancelCb))
        {
            roleLabel.setText("Stem Role", juce::dontSendNotification);
            roleLabel.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
            roleLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
            addAndMakeVisible(roleLabel);

            roleCombo.addItem("Lead", 1);
            roleCombo.addItem("Strings", 2);
            roleCombo.addItem("Pad", 3);
            roleCombo.addItem("Brass", 4);
            roleCombo.addItem("Vocal Texture", 5);
            roleCombo.addItem("Guitar", 6);
            roleCombo.addItem("Solo", 7);
            roleCombo.setSelectedId(2, juce::dontSendNotification);
            roleCombo.setColour(juce::ComboBox::backgroundColourId, AppColours::inputBg);
            roleCombo.setColour(juce::ComboBox::textColourId, AppColours::textPrimary);
            roleCombo.setColour(juce::ComboBox::outlineColourId, AppColours::inputBorder);
            roleCombo.onChange = [this]() {
                if (isBuiltInDefaultStemPrompt(promptEditor.getText(), genre))
                    promptEditor.setText(VisualizationPanel::defaultPromptForStemRole(getSelectedRoleId(), genre), juce::dontSendNotification);
                if (!userOverrodeConditioning)
                    applySmartConditioningDefaultForRole();
                updateBedFollowEnabled();
                updateBedPreview();
                updateMuteMatchingToggle();
            };
            addAndMakeVisible(roleCombo);

            condLabel.setText("Conditioning", juce::dontSendNotification);
            condLabel.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
            condLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
            addAndMakeVisible(condLabel);

            condCombo.addItem("Prompt Only (Pure Target Instrument - Best Timbre)", 4);
            condCombo.addItem("Drums + Bass Only (Groove Lock)", 1);
            condCombo.addItem("All Other Tracks (Mutes Role - May Bleed Keys/Pads)", 2);
            condCombo.addItem("Full Current Mix (Heavy Remix - High Bleed)", 3);
            condCombo.setColour(juce::ComboBox::backgroundColourId, AppColours::inputBg);
            condCombo.setColour(juce::ComboBox::textColourId, AppColours::textPrimary);
            condCombo.setColour(juce::ComboBox::outlineColourId, AppColours::inputBorder);
            condCombo.onChange = [this]() {
                userOverrodeConditioning = true;
                updateBedFollowEnabled();
                updateBedPreview();
            };
            addAndMakeVisible(condCombo);

            bedFollowLabel.setText("Bed Follow", juce::dontSendNotification);
            bedFollowLabel.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
            bedFollowLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
            addAndMakeVisible(bedFollowLabel);

            bedFollowCombo.addItem("Balanced (Recommended)", 1);
            bedFollowCombo.addItem("Independent Timbre (Lowest Bleed)", 2);
            bedFollowCombo.addItem("Tight Groove Lock", 3);
            bedFollowCombo.setTextWhenNothingSelected("N/A in Prompt Only mode");
            bedFollowCombo.setSelectedId(lastBedFollowId, juce::dontSendNotification);
            bedFollowCombo.setColour(juce::ComboBox::backgroundColourId, AppColours::inputBg);
            bedFollowCombo.setColour(juce::ComboBox::textColourId, AppColours::textPrimary);
            bedFollowCombo.setColour(juce::ComboBox::outlineColourId, AppColours::inputBorder);
            bedFollowCombo.onChange = [this]() {
                const int selId = bedFollowCombo.getSelectedId();
                if (selId > 0)
                    lastBedFollowId = selId;
                updateBedPreview();
            };
            addAndMakeVisible(bedFollowCombo);

            bedPreviewLabel.setFont(juce::Font(juce::FontOptions(10.5f)));
            bedPreviewLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
            bedPreviewLabel.setJustificationType(juce::Justification::topLeft);
            bedPreviewLabel.setMinimumHorizontalScale(1.0f);
            addAndMakeVisible(bedPreviewLabel);

            promptLabel.setText("Prompt", juce::dontSendNotification);
            promptLabel.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
            promptLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
            addAndMakeVisible(promptLabel);

            promptEditor.setMultiLine(true);
            promptEditor.setReturnKeyStartsNewLine(true);
            promptEditor.setScrollbarsShown(true);
            promptEditor.setFont(juce::Font(juce::FontOptions(12.0f)));
            promptEditor.setColour(juce::TextEditor::backgroundColourId, AppColours::inputBg);
            promptEditor.setColour(juce::TextEditor::textColourId, AppColours::textPrimary);
            promptEditor.setColour(juce::TextEditor::outlineColourId, AppColours::inputBorder);
            promptEditor.setTextToShowWhenEmpty(
                "Describe the neural stem timbre, phrasing, and space...",
                AppColours::textSecondary.withAlpha(0.75f));
            promptEditor.setText(VisualizationPanel::defaultPromptForStemRole(getSelectedRoleId(), genre),
                                 juce::dontSendNotification);
            addAndMakeVisible(promptEditor);

            startBarLabel.setText("Start Bar", juce::dontSendNotification);
            startBarLabel.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
            startBarLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
            addAndMakeVisible(startBarLabel);

            startBarEditor.setInputRestrictions(4, "0123456789");
            startBarEditor.setFont(juce::Font(juce::FontOptions(12.0f)));
            startBarEditor.setColour(juce::TextEditor::backgroundColourId, AppColours::inputBg);
            startBarEditor.setColour(juce::TextEditor::textColourId, AppColours::textPrimary);
            startBarEditor.setColour(juce::TextEditor::outlineColourId, AppColours::inputBorder);
            startBarEditor.setText(juce::String(juce::jmax(1, initStartBar)), juce::dontSendNotification);
            addAndMakeVisible(startBarEditor);

            lengthBarsLabel.setText("Length (Bars, max 32)", juce::dontSendNotification);
            lengthBarsLabel.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
            lengthBarsLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
            addAndMakeVisible(lengthBarsLabel);

            lengthBarsEditor.setInputRestrictions(3, "0123456789");
            lengthBarsEditor.setFont(juce::Font(juce::FontOptions(12.0f)));
            lengthBarsEditor.setColour(juce::TextEditor::backgroundColourId, AppColours::inputBg);
            lengthBarsEditor.setColour(juce::TextEditor::textColourId, AppColours::textPrimary);
            lengthBarsEditor.setColour(juce::TextEditor::outlineColourId, AppColours::inputBorder);
            lengthBarsEditor.setText(juce::String(juce::jlimit(1, 32, initDurationBars)), juce::dontSendNotification);
            addAndMakeVisible(lengthBarsEditor);

            muteMatchingToggle.setButtonText("Mute matching MIDI track when stem lands");
            muteMatchingToggle.setColour(juce::ToggleButton::textColourId, AppColours::textPrimary);
            muteMatchingToggle.setColour(juce::ToggleButton::tickColourId, AppColours::mpcAccent);
            muteMatchingToggle.setColour(juce::ToggleButton::tickDisabledColourId, AppColours::textDisabled);
            muteMatchingToggle.setTooltip("Keeps your MIDI track - unmute or Ctrl+Z anytime");
            addAndMakeVisible(muteMatchingToggle);

            setupBtn.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
            setupBtn.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
            setupBtn.onClick = [this]() {
                if (onSetup)
                    onSetup();
            };
            addAndMakeVisible(setupBtn);

            cancelBtn.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
            cancelBtn.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
            cancelBtn.onClick = [this]() {
                if (onCancel)
                    onCancel();
            };
            addAndMakeVisible(cancelBtn);

            generateBtn.setColour(juce::TextButton::buttonColourId, AppColours::mpcAccent.darker(0.38f));
            generateBtn.setColour(juce::TextButton::textColourOffId, juce::Colours::white);
            generateBtn.onClick = [this]() {
                VisualizationPanel::NeuralStemUiRequest req;
                req.role = getSelectedRoleId();
                req.prompt = promptEditor.getText().trim();
                if (req.prompt.isEmpty())
                    req.prompt = VisualizationPanel::defaultPromptForStemRole(req.role, genre);
                req.startBar = juce::jmax(1, startBarEditor.getText().trim().getIntValue());
                const int rawLen = lengthBarsEditor.getText().trim().getIntValue();
                req.durationBars = juce::jlimit(1, 32, rawLen > 0 ? rawLen : 8);
                req.conditioningMode = getSelectedConditioningMode();
                req.bedFollowPreset = getSelectedBedFollowPreset();
                const auto condParams = VisualizationPanel::resolveConditionedStemParamsForRole(
                    req.role, req.bedFollowPreset, req.conditioningMode);
                req.conditioningMixLevel = condParams.conditioningMixLevel;
                req.guidanceScale = condParams.guidanceScale;
                req.muteMatchingMidiTrack = muteMatchingToggle.isEnabled() && muteMatchingToggle.getToggleState();
                if (onSubmit)
                    onSubmit(req);
            };
            addAndMakeVisible(generateBtn);

            applySmartConditioningDefaultForRole();
            updateBedFollowEnabled();
            updateBedPreview();
            updateMuteMatchingToggle();

            setSize(488, 408);
        }

        void paint(juce::Graphics& g) override
        {
            g.fillAll(AppColours::surface);
        }

        void resized() override
        {
            auto r = getLocalBounds().reduced(14, 12);

            auto roleRow = r.removeFromTop(24);
            roleLabel.setBounds(roleRow.removeFromLeft(88));
            roleRow.removeFromLeft(8);
            roleCombo.setBounds(roleRow);
            r.removeFromTop(8);

            auto condRow = r.removeFromTop(24);
            condLabel.setBounds(condRow.removeFromLeft(88));
            condRow.removeFromLeft(8);
            condCombo.setBounds(condRow);
            r.removeFromTop(8);

            auto followRow = r.removeFromTop(24);
            bedFollowLabel.setBounds(followRow.removeFromLeft(88));
            followRow.removeFromLeft(8);
            bedFollowCombo.setBounds(followRow);
            r.removeFromTop(6);

            bedPreviewLabel.setBounds(r.removeFromTop(42));
            r.removeFromTop(8);

            promptLabel.setBounds(r.removeFromTop(18));
            r.removeFromTop(4);
            promptEditor.setBounds(r.removeFromTop(68));
            r.removeFromTop(10);

            auto barsRow = r.removeFromTop(24);
            startBarLabel.setBounds(barsRow.removeFromLeft(64));
            barsRow.removeFromLeft(6);
            startBarEditor.setBounds(barsRow.removeFromLeft(68));
            barsRow.removeFromLeft(14);
            lengthBarsLabel.setBounds(barsRow.removeFromLeft(148));
            barsRow.removeFromLeft(6);
            lengthBarsEditor.setBounds(barsRow.removeFromLeft(68));
            r.removeFromTop(10);

            muteMatchingToggle.setBounds(r.removeFromTop(26));

            auto btnRow = r.removeFromBottom(28);
            setupBtn.setBounds(btnRow.removeFromLeft(120));
            generateBtn.setBounds(btnRow.removeFromRight(122));
            btnRow.removeFromRight(8);
            cancelBtn.setBounds(btnRow.removeFromRight(78));
        }

    private:
        juce::String getSelectedRoleId() const
        {
            switch (roleCombo.getSelectedId())
            {
                case 1: return "lead";
                case 2: return "strings";
                case 3: return "pad";
                case 4: return "brass";
                case 5: return "vocal_texture";
                case 6: return "guitar";
                case 7: return "solo";
                default: return "strings";
            }
        }

        juce::String getSelectedConditioningMode() const
        {
            switch (condCombo.getSelectedId())
            {
                case 1: return "drums_bass_only";
                case 2: return "rhythm_bed";
                case 3: return "full_mix";
                case 4: return "prompt_only";
                default: return "prompt_only";
            }
        }

        juce::String getSelectedBedFollowPreset() const
        {
            const int selId = bedFollowCombo.getSelectedId();
            const int effectiveId = (selId > 0) ? selId : lastBedFollowId;
            switch (effectiveId)
            {
                case 1: return "balanced";
                case 2: return "independent";
                case 3: return "tight";
                default: return "balanced";
            }
        }

        void applySmartConditioningDefaultForRole()
        {
            const auto defaults = VisualizationPanel::resolveDefaultStemSettingsForRole(
                getSelectedRoleId(), getSelectedBedFollowPreset(), hasPureRhythm ? hasPureRhythm() : true);
            int targetId = 4;
            if (defaults.conditioningMode == "drums_bass_only")
                targetId = 1;
            else if (defaults.conditioningMode == "rhythm_bed")
                targetId = 2;
            else if (defaults.conditioningMode == "full_mix")
                targetId = 3;
            else if (defaults.conditioningMode == "prompt_only")
                targetId = 4;
            condCombo.setSelectedId(targetId, juce::dontSendNotification);
        }

        void updateBedFollowEnabled()
        {
            const bool isConditioned = (getSelectedConditioningMode() != "prompt_only");
            if (!isConditioned)
            {
                const int curId = bedFollowCombo.getSelectedId();
                if (curId > 0)
                    lastBedFollowId = curId;
                bedFollowCombo.setSelectedId(0, juce::dontSendNotification);
                bedFollowCombo.setTextWhenNothingSelected("N/A in Prompt Only mode");
                bedFollowCombo.setEnabled(false);
                bedFollowLabel.setAlpha(0.55f);
            }
            else
            {
                bedFollowCombo.setEnabled(true);
                if (bedFollowCombo.getSelectedId() <= 0)
                    bedFollowCombo.setSelectedId(juce::jlimit(1, 3, lastBedFollowId), juce::dontSendNotification);
                bedFollowLabel.setAlpha(1.0f);
            }
        }

        void updateBedPreview()
        {
            const juce::String mode = getSelectedConditioningMode();
            const juce::String preview = describeGuidance
                ? describeGuidance(getSelectedRoleId(), mode, getSelectedBedFollowPreset())
                : juce::String("Prompt Only: AI receives text + BPM + Key only (zero song audio bed). Purest target instrument timbre.");
            const bool isBleedWarning = (mode == "rhythm_bed" || mode == "full_mix");
            bedPreviewLabel.setColour(juce::Label::textColourId,
                                      isBleedWarning ? AppColours::mpcAmber : AppColours::textSecondary);
            bedPreviewLabel.setText(preview, juce::dontSendNotification);
            bedPreviewLabel.setTooltip(preview);
        }

        void updateMuteMatchingToggle()
        {
            const juce::StringArray names = getMatchingMidiNames
                ? getMatchingMidiNames(getSelectedRoleId())
                : juce::StringArray{};
            const bool hasMatch = !names.isEmpty();
            if (hasMatch)
            {
                const juce::String joined = names.joinIntoString(", ");
                muteMatchingToggle.setButtonText("Mute matching MIDI track when stem lands (" + joined + ")");
                muteMatchingToggle.setTooltip("Mutes " + joined
                                              + " and switches to Live Mix if Master WAV is active so the mute is audible; Ctrl+Z to undo.");
            }
            else
            {
                muteMatchingToggle.setButtonText("Mute matching MIDI track (no matching MIDI track in this song)");
                muteMatchingToggle.setTooltip("No unmuted MIDI track in this song matches the selected stem role.");
            }
            muteMatchingToggle.setEnabled(hasMatch);
            muteMatchingToggle.setToggleState(hasMatch, juce::dontSendNotification);
        }

        juce::String genre;
        std::function<bool()> hasPureRhythm;
        std::function<juce::String(const juce::String&, const juce::String&, const juce::String&)> describeGuidance;
        std::function<juce::StringArray(const juce::String&)> getMatchingMidiNames;
        std::function<void(const VisualizationPanel::NeuralStemUiRequest&)> onSubmit;
        std::function<void()> onSetup;
        std::function<void()> onCancel;
        bool userOverrodeConditioning = false;
        int lastBedFollowId = 1;

        juce::Label roleLabel;
        juce::ComboBox roleCombo;
        juce::Label condLabel;
        juce::ComboBox condCombo;
        juce::Label bedFollowLabel;
        juce::ComboBox bedFollowCombo;
        juce::Label bedPreviewLabel;
        juce::Label promptLabel;
        juce::TextEditor promptEditor;
        juce::Label startBarLabel;
        juce::TextEditor startBarEditor;
        juce::Label lengthBarsLabel;
        juce::TextEditor lengthBarsEditor;
        juce::ToggleButton muteMatchingToggle;
        juce::TextButton setupBtn { "Stem Settings..." };
        juce::TextButton cancelBtn { "Cancel" };
        juce::TextButton generateBtn { "Generate Stem" };
    };

    class NeuralStemDialogWindow : public juce::DialogWindow
    {
    public:
        explicit NeuralStemDialogWindow(std::function<void()> onClosedCb)
            : juce::DialogWindow("Generate Neural Stem", AppColours::surface, true, true),
              onClosed(std::move(onClosedCb))
        {
        }

        void closeButtonPressed() override
        {
            if (onClosed)
                onClosed();
        }

    private:
        std::function<void()> onClosed;
    };

    if (neuralStemDialogWindow != nullptr)
    {
        neuralStemDialogWindow->setVisible(false);
        neuralStemDialogWindow.reset();
    }

    juce::Component::SafePointer<VisualizationPanel> safeThis(this);
    auto dialog = std::make_unique<NeuralStemDialogWindow>([safeThis]() {
        if (safeThis != nullptr)
            safeThis->dismissNeuralStemRequestDialog();
    });

    auto* content = new NeuralStemRequestContent(
        defaultStartBar,
        defaultDurationBars,
        appState.getGenre(),
        [safeThis]() -> bool {
            if (safeThis == nullptr)
                return false;
            return safeThis->hasPureRhythmSectionTracks();
        },
        [safeThis](const juce::String& role, const juce::String& mode, const juce::String& preset) -> juce::String {
            if (safeThis == nullptr)
                return "Prompt Only: AI receives text + BPM + Key only (zero song audio bed). Purest target instrument timbre.";
            return safeThis->describeStemConditioningGuidance(role, mode, preset);
        },
        [safeThis](const juce::String& role) -> juce::StringArray {
            if (safeThis == nullptr)
                return {};
            return safeThis->getMatchingMidiTrackNamesForRole(role);
        },
        [safeThis](const NeuralStemUiRequest& req) {
            if (safeThis == nullptr)
                return;
            safeThis->dismissNeuralStemRequestDialog();
            if (safeThis->onGenerateNeuralStemRequested)
                safeThis->onGenerateNeuralStemRequested(req);
        },
        [safeThis]() {
            if (safeThis == nullptr)
                return;
            safeThis->dismissNeuralStemRequestDialog();
            if (safeThis->onOpenStemSetupRequested)
                safeThis->onOpenStemSetupRequested();
        },
        [safeThis]() {
            if (safeThis != nullptr)
                safeThis->dismissNeuralStemRequestDialog();
        });

    dialog->setContentOwned(content, true);
    dialog->setResizable(false, false);
    dialog->setUsingNativeTitleBar(true);
    dialog->centreAroundComponent(this, content->getWidth(), content->getHeight() + 28);
    dialog->setVisible(true);
    dialog->toFront(true);

    neuralStemDialogWindow = std::move(dialog);
}

void VisualizationPanel::setHighlightedSections(const juce::StringArray& sectionNames,
                                                const std::vector<std::pair<int, int>>& barRanges,
                                                const juce::StringArray& trackRoles)
{
    if (arrangementView != nullptr)
        arrangementView->setHighlightedSections(sectionNames, barRanges, trackRoles);
}

void VisualizationPanel::clearHighlightedSections()
{
    if (arrangementView != nullptr)
        arrangementView->clearHighlightedSections();
}

bool VisualizationPanel::hasHighlightedSections() const
{
    return arrangementView != nullptr && arrangementView->hasHighlightedSections();
}

const juce::StringArray& VisualizationPanel::getHighlightedSectionNames() const
{
    static const juce::StringArray empty;
    return arrangementView != nullptr ? arrangementView->getHighlightedSectionNames() : empty;
}

const std::vector<std::pair<int, int>>& VisualizationPanel::getHighlightedBarRanges() const
{
    static const std::vector<std::pair<int, int>> empty;
    return arrangementView != nullptr ? arrangementView->getHighlightedBarRanges() : empty;
}

const juce::StringArray& VisualizationPanel::getHighlightedTrackRoles() const
{
    static const juce::StringArray empty;
    return arrangementView != nullptr ? arrangementView->getHighlightedTrackRoles() : empty;
}

void VisualizationPanel::setSongSections(const std::vector<CritiqueSectionSpec>& sections)
{
    if (arrangementView != nullptr)
        arrangementView->setSongSections(sections);
}

const std::vector<CritiqueSectionSpec>& VisualizationPanel::getSongSections() const
{
    static const std::vector<CritiqueSectionSpec> empty;
    return arrangementView != nullptr ? arrangementView->getSongSections() : empty;
}

juce::Array<int> VisualizationPanel::getHighlightedTrackIndices() const
{
    return arrangementView != nullptr ? arrangementView->getHighlightedTrackIndices() : juce::Array<int>();
}

std::vector<juce::Rectangle<int>> VisualizationPanel::getHighlightedTrackLaneBounds() const
{
    return arrangementView != nullptr
        ? arrangementView->getHighlightedTrackLaneBounds()
        : std::vector<juce::Rectangle<int>>();
}

std::vector<juce::Rectangle<float>> VisualizationPanel::getPaintedHighlightRects() const
{
    return arrangementView != nullptr
        ? arrangementView->computeActiveHighlightRects()
        : std::vector<juce::Rectangle<float>>();
}

std::vector<juce::Rectangle<float>> VisualizationPanel::getRegeneratingHighlightRects() const
{
    return arrangementView != nullptr
        ? arrangementView->computeRegeneratingHighlightRects()
        : std::vector<juce::Rectangle<float>>();
}

std::vector<juce::Rectangle<float>> VisualizationPanel::getRepairedHighlightRects() const
{
    return arrangementView != nullptr
        ? arrangementView->computeRepairedHighlightRects()
        : std::vector<juce::Rectangle<float>>();
}

void VisualizationPanel::setRegeneratingHighlight(int startBar, int endBar, const juce::StringArray& tracks, bool active)
{
    if (arrangementView != nullptr)
        arrangementView->setRegeneratingHighlight(startBar, endBar, tracks, active);
}

void VisualizationPanel::clearRegeneratingHighlight()
{
    if (arrangementView != nullptr)
        arrangementView->clearRegeneratingHighlight();
}

bool VisualizationPanel::isRegeneratingHighlightActive() const
{
    return arrangementView != nullptr && arrangementView->isRegeneratingHighlightActive();
}

juce::String VisualizationPanel::getRegeneratingBannerText() const
{
    return arrangementView != nullptr ? arrangementView->getRegeneratingBannerText() : juce::String();
}

void VisualizationPanel::setRepairedHighlight(int startBar,
                                              int endBar,
                                              const juce::StringArray& tracks,
                                              const juce::String& badgeText)
{
    if (arrangementView != nullptr)
        arrangementView->setRepairedHighlight(startBar, endBar, tracks, badgeText);
}

void VisualizationPanel::clearRepairedHighlight()
{
    if (arrangementView != nullptr)
        arrangementView->clearRepairedHighlight();
}

bool VisualizationPanel::isRepairedHighlightActive() const
{
    return arrangementView != nullptr && arrangementView->isRepairedHighlightActive();
}

juce::String VisualizationPanel::getRepairedBannerText() const
{
    return arrangementView != nullptr ? arrangementView->getRepairedBannerText() : juce::String();
}

int VisualizationPanel::getSelectionStartBar() const
{
    return arrangementView != nullptr ? arrangementView->getSelectionStartBar() : 0;
}

int VisualizationPanel::getSelectionEndBar() const
{
    return arrangementView != nullptr ? arrangementView->getSelectionEndBar() : 4;
}

bool VisualizationPanel::hasCustomSelectionRange() const
{
    return arrangementView != nullptr && arrangementView->hasCustomSelectionRange();
}

int VisualizationPanel::getEstimatedSongBars() const
{
    return arrangementView != nullptr ? arrangementView->getEstimatedSongBars() : 8;
}

juce::Rectangle<int> VisualizationPanel::getTrackLaneScreenBounds(int trackIndex) const
{
    if (arrangementView == nullptr || trackIndex < 0)
        return {};
    const auto layout = arrangementView->getTrackList().computeVerticalLayout();
    const int rulerBottom = 36 + 36; // toolbarHeight + rulerHeight
    for (const auto& entry : layout.tracks)
    {
        if (entry.trackIndex == trackIndex)
            return { 248, rulerBottom + entry.y, juce::jmax(0, arrangementView->getWidth() - 248), entry.height };
    }
    return {};
}
