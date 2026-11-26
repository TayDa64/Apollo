/*
  ==============================================================================

    SpectrumComponent.cpp

    Implementation of Apollo's Tonal Balance Control 3-inspired Spectrum &
    Mixing Analysis Suite.

  ==============================================================================
*/

#include "SpectrumComponent.h"
#include "../Theme/ColourScheme.h"
#include <algorithm>
#include <cmath>

namespace
{
constexpr float kMinFreqHz = 20.0f;
constexpr float kMaxFreqHz = 20000.0f;
constexpr float kMinRelDb = -15.0f;
constexpr float kMaxRelDb = 15.0f;

juce::String formatFreqShort(float hz)
{
    if (hz >= 1000.0f)
    {
        const float khz = hz / 1000.0f;
        return (khz >= 10.0f) ? (juce::String(khz, 1) + "k")
                              : (juce::String(khz, 2).trimCharactersAtEnd("0").trimCharactersAtEnd(".") + "k");
    }
    return juce::String(static_cast<int>(std::round(hz))) + "Hz";
}

juce::String formatSignedDb(float db, int decimals = 1)
{
    const juce::String prefix = (db >= 0.05f) ? "+" : "";
    return prefix + juce::String(db, decimals) + " dB";
}
} // namespace

//==============================================================================
SpectrumComponent::SpectrumComponent()
{
    // Default custom curves storage directory
    auto appDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    auto repoOutput = appDir.getParentDirectory().getParentDirectory()
                            .getParentDirectory().getParentDirectory()
                            .getChildFile("output");
    if (repoOutput.isDirectory())
        customCurvesDir = repoOutput.getChildFile("tonal_curves");
    else
        customCurvesDir = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
                              .getChildFile("Apollo").getChildFile("tonal_curves");

    auto styleCompactBtn = [](juce::TextButton& b, float fontSize = 11.5f) {
        b.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
        b.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
        b.getProperties().set("fontSize", fontSize);
    };

    // Row 1: View mode pills
    for (auto* btn : { &fineViewBtn, &broadViewBtn, &classicViewBtn })
    {
        styleCompactBtn(*btn, 11.5f);
        addAndMakeVisible(*btn);
    }
    fineViewBtn.setTooltip("Fine View: 31-band 1/3-octave spectral balance curve against target corridor");
    broadViewBtn.setTooltip("Broad View: 4-band Low / Low-Mid / High-Mid / High target balance ranges");
    classicViewBtn.setTooltip("Classic View: 64-band FFT bars with peak hold + target & EQ overlay");
    fineViewBtn.onClick = [this] { setBalanceViewMode(BalanceViewMode::Fine); };
    broadViewBtn.onClick = [this] { setBalanceViewMode(BalanceViewMode::Broad); };
    classicViewBtn.onClick = [this] { setBalanceViewMode(BalanceViewMode::Classic); };

    // Target A & B ComboBoxes + Blender Slider
    targetACombo.setTooltip("Target Curve A (primary genre or custom reference curve)");
    targetACombo.onChange = [this] {
        const int idx = targetACombo.getSelectedItemIndex();
        if (idx >= 0 && idx < static_cast<int>(allCurves.size()))
        {
            targetAIndex = idx;
            userPinnedTargetA = true;
            rebuildActiveBlendedTarget();
            repaint();
        }
    };
    addAndMakeVisible(targetACombo);

    targetBlendSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    targetBlendSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    targetBlendSlider.setRange(0.0, 1.0, 0.01);
    targetBlendSlider.setValue(0.0, juce::dontSendNotification);
    targetBlendSlider.setTooltip("Target Blender: morph smoothly between Target Curve A (0%) and Target Curve B (100%)");
    targetBlendSlider.onValueChange = [this] {
        targetBlendMix = static_cast<float>(targetBlendSlider.getValue());
        rebuildActiveBlendedTarget();
        repaint();
    };
    addAndMakeVisible(targetBlendSlider);

    blendPercentLabel.setFont(juce::Font(11.0f, juce::Font::bold));
    blendPercentLabel.setColour(juce::Label::textColourId, AppColours::mpcAccent);
    blendPercentLabel.setJustificationType(juce::Justification::centred);
    addAndMakeVisible(blendPercentLabel);

    targetBCombo.setTooltip("Target Curve B (secondary curve for Target Blender morphing)");
    targetBCombo.onChange = [this] {
        const int idx = targetBCombo.getSelectedItemIndex();
        if (idx >= 0 && idx < static_cast<int>(allCurves.size()))
        {
            targetBIndex = idx;
            rebuildActiveBlendedTarget();
            repaint();
        }
    };
    addAndMakeVisible(targetBCombo);

    // Averaging window
    averagingCombo.addItem("Live", 1);
    averagingCombo.addItem("2s Avg", 2);
    averagingCombo.addItem("5s Avg", 3);
    averagingCombo.addItem("10s Avg", 4);
    averagingCombo.addItem("Inf Avg", 5);
    averagingCombo.setSelectedId(2, juce::dontSendNotification);
    averagingCombo.setTooltip("Spectral averaging window (TBC-style integration time)");
    averagingCombo.onChange = [this] {
        const int id = averagingCombo.getSelectedId();
        analyzer.setAveragingMode(static_cast<Audio::TonalBalanceAnalyzer::AveragingMode>(
            juce::jlimit(0, 4, id - 1)));
    };
    addAndMakeVisible(averagingCombo);

    styleCompactBtn(resetAvgBtn, 11.0f);
    resetAvgBtn.setTooltip("Reset integrated spectral average");
    resetAvgBtn.onClick = [this] {
        analyzer.resetAverage();
        repaint();
    };
    addAndMakeVisible(resetAvgBtn);

    styleCompactBtn(popOutBtn, 11.0f);
    popOutBtn.setTooltip("Pop out Spectrum / Tonal Balance into a standalone floating window (great alongside Spotify/YouTube)");
    popOutBtn.onClick = [this] {
        if (popOutCallback)
            popOutCallback();
    };
    addAndMakeVisible(popOutBtn);

    // Row 2: Input source (Apollo Mix vs External System Audio via WASAPI Loopback)
    styleCompactBtn(sourceApolloBtn, 11.5f);
    sourceApolloBtn.setTooltip("Analyze Apollo's live stereo master output");
    sourceApolloBtn.onClick = [this] { setInputSource(InputSource::ApolloMix); };
    addAndMakeVisible(sourceApolloBtn);

    styleCompactBtn(sourceExternalBtn, 11.5f);
    sourceExternalBtn.setTooltip("Profile external system audio (Spotify, YouTube, browser) via Windows WASAPI Loopback");
    sourceExternalBtn.setEnabled(Audio::WasapiLoopbackCapture::isSupportedOnThisPlatform());
    sourceExternalBtn.onClick = [this] { setInputSource(InputSource::ExternalSystemAudio); };
    addAndMakeVisible(sourceExternalBtn);

    sourceStatusLabel.setFont(juce::Font(11.0f));
    sourceStatusLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    sourceStatusLabel.setJustificationType(juce::Justification::centredLeft);
    sourceStatusLabel.setText("Source: Apollo Mix", juce::dontSendNotification);
    addAndMakeVisible(sourceStatusLabel);

    // Reference Capture & Import
    styleCompactBtn(captureRefBtn, 11.5f);
    captureRefBtn.setTooltip("Capture a custom target curve from the currently playing Apollo project or external system audio");
    captureRefBtn.onClick = [this] { toggleLiveCapture(); };
    addAndMakeVisible(captureRefBtn);

    styleCompactBtn(importRefBtn, 11.5f);
    importRefBtn.setTooltip("Import an audio reference file (WAV/MP3/FLAC/AIFF/OGG) to generate a custom target curve");
    importRefBtn.onClick = [this] { importReferenceAudioFile(); };
    addAndMakeVisible(importRefBtn);

    // Master EQ controls
    styleCompactBtn(eqEnableBtn, 11.5f);
    eqEnableBtn.setTooltip("Toggle Apollo's built-in 6-band Parametric + Dynamic EQ on the live playback bus");
    eqEnableBtn.onClick = [this] {
        if (eqProcessor != nullptr)
        {
            eqProcessor->setBypassed(!eqProcessor->isBypassed());
            updateEQHeaderButtons();
            repaint();
        }
    };
    addAndMakeVisible(eqEnableBtn);

    styleCompactBtn(autoMatchBtn, 11.5f);
    autoMatchBtn.setTooltip("Auto-Suggest gentle corrective EQ (+/- 3.5 dB) toward the active blended target curve");
    autoMatchBtn.onClick = [this] { applyAutoMatchEQ(); };
    addAndMakeVisible(autoMatchBtn);

    styleCompactBtn(resetEqBtn, 11.0f);
    resetEqBtn.setTooltip("Reset all 6 corrective EQ bands to 0 dB neutral");
    resetEqBtn.onClick = [this] {
        if (eqProcessor != nullptr)
        {
            eqProcessor->resetAllBands();
            syncInspectorFromSelectedBand();
            transientStatusText = "Reset all 6 EQ bands";
            transientStatusFrames = 90;
            repaint();
        }
    };
    addAndMakeVisible(resetEqBtn);

    // Bottom EQ Band Inspector controls
    for (int i = 0; i < Audio::TonalBalanceEQProcessor::numBands; ++i)
    {
        auto& btn = bandSelectBtns[static_cast<size_t>(i)];
        btn.setButtonText(juce::String(i + 1));
        styleCompactBtn(btn, 11.5f);
        btn.setTooltip("Select EQ Band " + juce::String(i + 1) + " (drag node directly on spectrum graph)");
        btn.onClick = [this, i] { selectEQBand(i); };
        addAndMakeVisible(btn);
    }

    bandEnabledToggle.setColour(juce::ToggleButton::textColourId, AppColours::textPrimary);
    bandEnabledToggle.setColour(juce::ToggleButton::tickColourId, AppColours::mpcAccent);
    bandEnabledToggle.onClick = [this] {
        if (!syncingInspector && eqProcessor != nullptr)
        {
            eqProcessor->setBandEnabled(selectedBandIndex, bandEnabledToggle.getToggleState());
            repaint();
        }
    };
    addAndMakeVisible(bandEnabledToggle);

    bandTypeCombo.addItem("Low Shelf", 1);
    bandTypeCombo.addItem("Bell", 2);
    bandTypeCombo.addItem("High Shelf", 3);
    bandTypeCombo.addItem("HPF", 4);
    bandTypeCombo.addItem("LPF", 5);
    bandTypeCombo.onChange = [this] {
        if (!syncingInspector && eqProcessor != nullptr)
        {
            const int id = bandTypeCombo.getSelectedId();
            if (id >= 1 && id <= 5)
            {
                eqProcessor->setBandType(selectedBandIndex,
                    static_cast<Audio::TonalBalanceEQProcessor::FilterType>(id - 1));
                syncInspectorFromSelectedBand();
                repaint();
            }
        }
    };
    addAndMakeVisible(bandTypeCombo);

    auto setupCompactLabel = [this](juce::Label& l) {
        l.setFont(juce::Font(10.5f));
        l.setColour(juce::Label::textColourId, AppColours::textSecondary);
        l.setJustificationType(juce::Justification::centredRight);
        addAndMakeVisible(l);
    };

    auto setupCompactSlider = [this](juce::Slider& s, double minV, double maxV, double step, const juce::String& suffix, int textW) {
        s.setSliderStyle(juce::Slider::LinearHorizontal);
        s.setTextBoxStyle(juce::Slider::TextBoxRight, false, textW, 20);
        s.setRange(minV, maxV, step);
        s.setTextValueSuffix(suffix);
        s.setColour(juce::Slider::thumbColourId, AppColours::primaryLight);
        s.setColour(juce::Slider::trackColourId, AppColours::primary);
        addAndMakeVisible(s);
    };

    setupCompactLabel(bandFreqLabel);
    setupCompactSlider(bandFreqSlider, 20.0, 20000.0, 1.0, " Hz", 54);
    bandFreqSlider.setSkewFactorFromMidPoint(1000.0);
    bandFreqSlider.onValueChange = [this] {
        if (!syncingInspector && eqProcessor != nullptr)
        {
            eqProcessor->setBandFrequency(selectedBandIndex, static_cast<float>(bandFreqSlider.getValue()));
            repaint();
        }
    };

    setupCompactLabel(bandGainLabel);
    setupCompactSlider(bandGainSlider, -12.0, 12.0, 0.1, " dB", 48);
    bandGainSlider.setDoubleClickReturnValue(true, 0.0);
    bandGainSlider.onValueChange = [this] {
        if (!syncingInspector && eqProcessor != nullptr)
        {
            eqProcessor->setBandGain(selectedBandIndex, static_cast<float>(bandGainSlider.getValue()));
            repaint();
        }
    };

    setupCompactLabel(bandQLabel);
    setupCompactSlider(bandQSlider, 0.3, 10.0, 0.05, "", 38);
    bandQSlider.setSkewFactorFromMidPoint(1.5);
    bandQSlider.setDoubleClickReturnValue(true, 1.0);
    bandQSlider.onValueChange = [this] {
        if (!syncingInspector && eqProcessor != nullptr)
        {
            eqProcessor->setBandQ(selectedBandIndex, static_cast<float>(bandQSlider.getValue()));
            repaint();
        }
    };

    styleCompactBtn(bandDynToggle, 11.5f);
    bandDynToggle.setTooltip("Enable Dynamic EQ mode for frequency-dependent gain control on this band");
    bandDynToggle.onClick = [this] {
        if (!syncingInspector && eqProcessor != nullptr)
        {
            const auto p = eqProcessor->getBandParams(selectedBandIndex);
            eqProcessor->setBandDynamicEnabled(selectedBandIndex, !p.dynamicEnabled);
            syncInspectorFromSelectedBand();
            repaint();
        }
    };
    addAndMakeVisible(bandDynToggle);

    setupCompactLabel(bandThreshLabel);
    setupCompactSlider(bandThreshSlider, -48.0, 0.0, 0.5, " dB", 46);
    bandThreshSlider.setTooltip("Dynamic EQ threshold (dBFS) where frequency-dependent gain begins");
    bandThreshSlider.onValueChange = [this] {
        if (!syncingInspector && eqProcessor != nullptr)
            eqProcessor->setBandThresholdDb(selectedBandIndex, static_cast<float>(bandThreshSlider.getValue()));
    };

    setupCompactLabel(bandRangeLabel);
    setupCompactSlider(bandRangeSlider, -12.0, 12.0, 0.2, " dB", 48);
    bandRangeSlider.setDoubleClickReturnValue(true, -3.0);
    bandRangeSlider.setTooltip("Dynamic EQ max gain range (negative = dynamic cut on peaks, positive = dynamic boost)");
    bandRangeSlider.onValueChange = [this] {
        if (!syncingInspector && eqProcessor != nullptr)
        {
            eqProcessor->setBandDynamicRangeDb(selectedBandIndex, static_cast<float>(bandRangeSlider.getValue()));
            repaint();
        }
    };

    bandDynReadoutLabel.setFont(juce::Font(11.0f, juce::Font::bold));
    bandDynReadoutLabel.setColour(juce::Label::textColourId, AppColours::mpcAmber);
    bandDynReadoutLabel.setJustificationType(juce::Justification::centredRight);
    bandDynReadoutLabel.setText("Static", juce::dontSendNotification);
    addAndMakeVisible(bandDynReadoutLabel);

    // Load curves and initialize state
    reloadTargetCurves("modern", "hip_hop");
    setBalanceViewMode(BalanceViewMode::Fine);
    setInputSource(InputSource::ApolloMix);
    selectEQBand(0);
    updateEQHeaderButtons();

    startTimerHz(30); // Smooth 30fps refresh for spectrum, dynamic EQ curve, and meters
}

SpectrumComponent::~SpectrumComponent()
{
    stopTimer();
    loopbackCapture.stop();
    referenceImportPool.removeAllJobs(true, 2000);
}

//==============================================================================
// Audio Thread Input
//==============================================================================
void SpectrumComponent::pushSamples(const float* samples, int numSamples)
{
    if (inputSourceAtomic.load(std::memory_order_relaxed) != static_cast<int>(InputSource::ApolloMix))
        return;
    analyzer.pushStereoSamples(samples, samples, numSamples, apolloSampleRate.load(std::memory_order_relaxed));
}

void SpectrumComponent::pushSamples(const float* leftSamples, const float* rightSamples, int numSamples)
{
    if (inputSourceAtomic.load(std::memory_order_relaxed) != static_cast<int>(InputSource::ApolloMix))
        return;
    analyzer.pushStereoSamples(leftSamples, rightSamples, numSamples, apolloSampleRate.load(std::memory_order_relaxed));
}

void SpectrumComponent::clear()
{
    analyzer.reset();
    repaint();
}

void SpectrumComponent::setSampleRate(double sampleRate)
{
    if (sampleRate > 8000.0)
        apolloSampleRate.store(sampleRate, std::memory_order_relaxed);
}

void SpectrumComponent::setDirectVocalTrackRms(float rmsLinear)
{
    if (inputSourceAtomic.load(std::memory_order_relaxed) == static_cast<int>(InputSource::ApolloMix))
        analyzer.setDirectVocalTrackRms(rmsLinear);
    else
        analyzer.setDirectVocalTrackRms(0.0f);
}

//==============================================================================
// Engine & Workspace Bindings
//==============================================================================
void SpectrumComponent::setEQProcessor(Audio::TonalBalanceEQProcessor* eq)
{
    eqProcessor = eq;
    syncInspectorFromSelectedBand();
    updateEQHeaderButtons();
    repaint();
}

void SpectrumComponent::setCustomCurvesDirectory(const juce::File& directory)
{
    if (directory != juce::File())
    {
        customCurvesDir = directory;
        const juce::String curA = (targetAIndex >= 0 && targetAIndex < static_cast<int>(allCurves.size()))
                                      ? allCurves[static_cast<size_t>(targetAIndex)].id
                                      : "modern";
        const juce::String curB = (targetBIndex >= 0 && targetBIndex < static_cast<int>(allCurves.size()))
                                      ? allCurves[static_cast<size_t>(targetBIndex)].id
                                      : "hip_hop";
        reloadTargetCurves(curA, curB);
    }
}

void SpectrumComponent::setGenreHint(const juce::String& genreName)
{
    if (userPinnedTargetA || genreName.trim().isEmpty())
        return;

    const auto matchedId = Audio::TonalTargetLibrary::matchGenreCurveId(genreName);
    for (int i = 0; i < static_cast<int>(allCurves.size()); ++i)
    {
        if (allCurves[static_cast<size_t>(i)].id == matchedId)
        {
            targetAIndex = i;
            targetACombo.setSelectedItemIndex(i, juce::dontSendNotification);
            rebuildActiveBlendedTarget();
            repaint();
            break;
        }
    }
}

void SpectrumComponent::setPoppedOutState(bool isPoppedOut)
{
    poppedOut = isPoppedOut;
    popOutBtn.setButtonText(poppedOut ? "Dock" : "Pop Out");
    popOutBtn.setColour(juce::TextButton::buttonColourId,
                        poppedOut ? AppColours::primary : AppColours::surfaceAlt);
    popOutBtn.repaint();
}

void SpectrumComponent::setDisplayMode(DisplayMode mode)
{
    legacyDisplayMode = mode;
    repaint();
}

void SpectrumComponent::setFrequencyScale(FrequencyScale scale)
{
    frequencyScale = scale;
    repaint();
}

void SpectrumComponent::setTheme(const GenreTheme& newTheme)
{
    theme = newTheme;
    repaint();
}

void SpectrumComponent::setPeakHoldEnabled(bool enabled)
{
    peakHoldEnabled = enabled;
    repaint();
}

//==============================================================================
// Target Curve Library & Blender
//==============================================================================
void SpectrumComponent::reloadTargetCurves(const juce::String& selectCurveIdA,
                                           const juce::String& selectCurveIdB)
{
    allCurves = Audio::TonalTargetLibrary::createBuiltInCurves();
    auto customCurves = Audio::TonalTargetLibrary::loadCustomCurves(customCurvesDir);
    for (auto& c : customCurves)
        allCurves.push_back(std::move(c));

    targetACombo.clear(juce::dontSendNotification);
    targetBCombo.clear(juce::dontSendNotification);

    int foundA = 0;
    int foundB = std::min(1, static_cast<int>(allCurves.size()) - 1);

    for (int i = 0; i < static_cast<int>(allCurves.size()); ++i)
    {
        const auto& c = allCurves[static_cast<size_t>(i)];
        const juce::String label = c.isCustom ? ("[Ref] " + c.name) : c.name;
        targetACombo.addItem(label, i + 1);
        targetBCombo.addItem(label, i + 1);
        if (selectCurveIdA.isNotEmpty() && c.id == selectCurveIdA)
            foundA = i;
        if (selectCurveIdB.isNotEmpty() && c.id == selectCurveIdB)
            foundB = i;
    }

    targetAIndex = juce::jlimit(0, std::max(0, static_cast<int>(allCurves.size()) - 1), foundA);
    targetBIndex = juce::jlimit(0, std::max(0, static_cast<int>(allCurves.size()) - 1), foundB);
    targetACombo.setSelectedItemIndex(targetAIndex, juce::dontSendNotification);
    targetBCombo.setSelectedItemIndex(targetBIndex, juce::dontSendNotification);

    rebuildActiveBlendedTarget();
}

void SpectrumComponent::rebuildActiveBlendedTarget()
{
    if (allCurves.empty())
        return;

    const auto& a = allCurves[static_cast<size_t>(juce::jlimit(0, static_cast<int>(allCurves.size()) - 1, targetAIndex))];
    const auto& b = allCurves[static_cast<size_t>(juce::jlimit(0, static_cast<int>(allCurves.size()) - 1, targetBIndex))];
    activeTargetCurve = Audio::TonalTargetLibrary::blendCurves(a, b, targetBlendMix);

    const int pctB = static_cast<int>(std::round(targetBlendMix * 100.0f));
    const int pctA = 100 - pctB;
    if (pctB == 0)
        blendPercentLabel.setText("A 100%", juce::dontSendNotification);
    else if (pctA == 0)
        blendPercentLabel.setText("B 100%", juce::dontSendNotification);
    else
        blendPercentLabel.setText(juce::String(pctA) + "/" + juce::String(pctB), juce::dontSendNotification);
}

void SpectrumComponent::setBalanceViewMode(BalanceViewMode mode)
{
    viewMode = mode;
    auto stylePill = [](juce::TextButton& b, bool active) {
        b.setColour(juce::TextButton::buttonColourId, active ? AppColours::primary : AppColours::surfaceAlt);
        b.setColour(juce::TextButton::textColourOffId, active ? juce::Colours::white : AppColours::textSecondary);
    };
    stylePill(fineViewBtn, mode == BalanceViewMode::Fine);
    stylePill(broadViewBtn, mode == BalanceViewMode::Broad);
    stylePill(classicViewBtn, mode == BalanceViewMode::Classic);
    repaint();
}

void SpectrumComponent::setInputSource(InputSource source)
{
    if (source == InputSource::ExternalSystemAudio && !Audio::WasapiLoopbackCapture::isSupportedOnThisPlatform())
        source = InputSource::ApolloMix;

    inputSourceAtomic.store(static_cast<int>(source), std::memory_order_relaxed);
    analyzer.resetAverage();

    if (source == InputSource::ExternalSystemAudio)
    {
        analyzer.setDirectVocalTrackRms(0.0f);
        if (!loopbackCapture.isRunning())
        {
            const bool started = loopbackCapture.start(
                [this](const float* l, const float* r, int n, double sr) {
                    if (inputSourceAtomic.load(std::memory_order_relaxed) == static_cast<int>(InputSource::ExternalSystemAudio))
                        analyzer.pushStereoSamples(l, r, n, sr);
                });
            if (!started)
            {
                inputSourceAtomic.store(static_cast<int>(InputSource::ApolloMix), std::memory_order_relaxed);
                source = InputSource::ApolloMix;
            }
        }
    }
    else
    {
        if (loopbackCapture.isRunning())
            loopbackCapture.stop();
    }

    const bool isExt = (source == InputSource::ExternalSystemAudio);
    sourceApolloBtn.setColour(juce::TextButton::buttonColourId, !isExt ? AppColours::primary : AppColours::surfaceAlt);
    sourceApolloBtn.setColour(juce::TextButton::textColourOffId, !isExt ? juce::Colours::white : AppColours::textSecondary);
    sourceExternalBtn.setColour(juce::TextButton::buttonColourId, isExt ? AppColours::mpcAccent : AppColours::surfaceAlt);
    sourceExternalBtn.setColour(juce::TextButton::textColourOffId, isExt ? AppColours::background : AppColours::textSecondary);

    if (isExt)
        sourceStatusLabel.setText("External: " + loopbackCapture.getStatusText(), juce::dontSendNotification);
    else
        sourceStatusLabel.setText("Source: Apollo Master Bus", juce::dontSendNotification);

    repaint();
}

void SpectrumComponent::toggleLiveCapture()
{
    if (!analyzer.isCapturingReference())
    {
        analyzer.beginReferenceCapture();
        captureRefBtn.setButtonText("Stop & Save (0.0s)");
        captureRefBtn.setColour(juce::TextButton::buttonColourId, AppColours::error);
        captureRefBtn.setColour(juce::TextButton::textColourOffId, juce::Colours::white);
        repaint();
        return;
    }

    // Stop capture and build curve
    Audio::TonalTargetCurve captured;
    const bool isExternal = (inputSourceAtomic.load(std::memory_order_relaxed) == static_cast<int>(InputSource::ExternalSystemAudio));
    const juce::String defaultName = (isExternal ? "External Ref " : "Project Ref ")
                                     + juce::Time::getCurrentTime().formatted("%H%M%S");
    const bool ok = analyzer.finishReferenceCapture(defaultName, captured);

    captureRefBtn.setButtonText("Capture Curve");
    captureRefBtn.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    captureRefBtn.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);

    if (!ok)
    {
        transientStatusText = "Need active audio playing (~1s+) to capture a reference curve";
        transientStatusFrames = 120;
        repaint();
        return;
    }

    // Prompt user for custom reference curve name
    auto* aw = new juce::AlertWindow("Save Reference Target Curve",
                                     "Enter a name for this captured tonal balance curve:",
                                     juce::AlertWindow::InfoIcon);
    aw->addTextEditor("curveName", defaultName, "Curve name:");
    aw->addButton("Save Target", 1, juce::KeyPress(juce::KeyPress::returnKey));
    aw->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));

    juce::Component::SafePointer<SpectrumComponent> safeThis(this);
    juce::Component::SafePointer<juce::AlertWindow> safeAw(aw);
    aw->enterModalState(true, juce::ModalCallbackFunction::create(
        [safeThis, safeAw, captured](int result) mutable {
            if (result == 1 && safeThis != nullptr && safeAw != nullptr)
            {
                auto name = safeAw->getTextEditorContents("curveName").trim();
                if (name.isNotEmpty())
                    captured.name = name;
                captured.id = "custom_" + captured.name.toLowerCase().retainCharacters("abcdefghijklmnopqrstuvwxyz0123456789_")
                              + "_" + juce::String(juce::Time::currentTimeMillis() % 100000);
                if (Audio::TonalTargetLibrary::saveCustomCurve(captured, safeThis->customCurvesDir))
                {
                    const juce::String curB = (safeThis->targetBIndex >= 0 && safeThis->targetBIndex < static_cast<int>(safeThis->allCurves.size()))
                                                  ? safeThis->allCurves[static_cast<size_t>(safeThis->targetBIndex)].id
                                                  : "hip_hop";
                    safeThis->userPinnedTargetA = true;
                    safeThis->targetBlendMix = 0.0f;
                    safeThis->targetBlendSlider.setValue(0.0, juce::dontSendNotification);
                    safeThis->reloadTargetCurves(captured.id, curB);
                    safeThis->transientStatusText = "Saved target curve: " + captured.name;
                    safeThis->transientStatusFrames = 120;
                    safeThis->repaint();
                }
            }
            // Owned by JUCE ModalComponentManager (deleteWhenDismissed = true)
        }), true);
}

void SpectrumComponent::importReferenceAudioFile()
{
    importFileChooser = std::make_unique<juce::FileChooser>(
        "Import Reference Track for Tonal Balance Target...",
        juce::File::getSpecialLocation(juce::File::userMusicDirectory),
        "*.wav;*.aiff;*.aif;*.flac;*.mp3;*.ogg");

    juce::Component::SafePointer<SpectrumComponent> safeThis(this);
    importFileChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [safeThis](const juce::FileChooser& fc) {
            if (safeThis == nullptr)
                return;
            const auto file = fc.getResult();
            if (!file.existsAsFile())
                return;

            safeThis->transientStatusText = "Profiling " + file.getFileName() + "...";
            safeThis->transientStatusFrames = 180;
            safeThis->repaint();

            const auto curvesDir = safeThis->customCurvesDir;
            safeThis->referenceImportPool.addJob([safeThis, file, curvesDir]() {
                Audio::TonalTargetCurve curve;
                juce::String err;
                const bool ok = Audio::TonalBalanceAnalyzer::profileAudioFile(
                    file, file.getFileNameWithoutExtension(), curve, &err);
                if (ok)
                    Audio::TonalTargetLibrary::saveCustomCurve(curve, curvesDir);

                juce::MessageManager::callAsync([safeThis, ok, curve, err]() {
                    if (safeThis == nullptr)
                        return;
                    if (ok)
                    {
                        const juce::String curB = (safeThis->targetBIndex >= 0 && safeThis->targetBIndex < static_cast<int>(safeThis->allCurves.size()))
                                                      ? safeThis->allCurves[static_cast<size_t>(safeThis->targetBIndex)].id
                                                      : "modern";
                        safeThis->userPinnedTargetA = true;
                        safeThis->targetBlendMix = 0.0f;
                        safeThis->targetBlendSlider.setValue(0.0, juce::dontSendNotification);
                        safeThis->reloadTargetCurves(curve.id, curB);
                        safeThis->transientStatusText = "Loaded reference curve: " + curve.name;
                        safeThis->transientStatusFrames = 150;
                    }
                    else
                    {
                        safeThis->transientStatusText = "Reference import failed: " + err;
                        safeThis->transientStatusFrames = 150;
                    }
                    safeThis->repaint();
                });
            });
        });
}

void SpectrumComponent::applyAutoMatchEQ()
{
    if (eqProcessor == nullptr)
        return;

    if (!analyzer.hasValidSpectrum())
    {
        transientStatusText = "Play audio first so Auto-Match can measure spectral balance";
        transientStatusFrames = 120;
        repaint();
        return;
    }

    std::array<float, 6> freqs {};
    for (int i = 0; i < Audio::TonalBalanceEQProcessor::numBands; ++i)
        freqs[static_cast<size_t>(i)] = eqProcessor->getBandParams(i).frequencyHz;

    const auto suggested = Audio::TonalBalanceAnalyzer::computeSuggestedEQGains(
        analyzer.getFineCurveDb(), activeTargetCurve, freqs, 3.5f);

    eqProcessor->setBypassed(false);
    for (int i = 0; i < Audio::TonalBalanceEQProcessor::numBands; ++i)
    {
        const auto p = eqProcessor->getBandParams(i);
        // Leave HPF / LPF cut filters untouched so Auto-Match never unexpectedly filters bass/treble
        if (p.type == Audio::TonalBalanceEQProcessor::FilterType::HighPass
            || p.type == Audio::TonalBalanceEQProcessor::FilterType::LowPass)
            continue;

        eqProcessor->setBandEnabled(i, true);
        eqProcessor->setBandGain(i, juce::jlimit(-12.0f, 12.0f, p.gainDb + suggested[static_cast<size_t>(i)]));
    }

    syncInspectorFromSelectedBand();
    updateEQHeaderButtons();
    transientStatusText = "Applied gentle Auto-Match EQ toward " + activeTargetCurve.name;
    transientStatusFrames = 120;
    repaint();
}

//==============================================================================
// EQ Band Inspector Synchronization
//==============================================================================
void SpectrumComponent::selectEQBand(int bandIndex)
{
    selectedBandIndex = juce::jlimit(0, Audio::TonalBalanceEQProcessor::numBands - 1, bandIndex);
    syncInspectorFromSelectedBand();
    repaint();
}

void SpectrumComponent::syncInspectorFromSelectedBand()
{
    syncingInspector = true;

    for (int i = 0; i < Audio::TonalBalanceEQProcessor::numBands; ++i)
    {
        auto& btn = bandSelectBtns[static_cast<size_t>(i)];
        const bool isSel = (i == selectedBandIndex);
        const auto col = getBandColour(i);
        const bool isDyn = (eqProcessor != nullptr) && eqProcessor->getBandParams(i).dynamicEnabled;
        btn.setButtonText(isDyn ? (juce::String(i + 1) + "D") : juce::String(i + 1));
        btn.setColour(juce::TextButton::buttonColourId, isSel ? col : AppColours::surfaceAlt);
        btn.setColour(juce::TextButton::textColourOffId, isSel ? AppColours::background : col);
    }

    if (eqProcessor != nullptr)
    {
        const auto p = eqProcessor->getBandParams(selectedBandIndex);
        const bool supportsGainAndDyn = (p.type == Audio::TonalBalanceEQProcessor::FilterType::Bell
                                         || p.type == Audio::TonalBalanceEQProcessor::FilterType::LowShelf
                                         || p.type == Audio::TonalBalanceEQProcessor::FilterType::HighShelf);

        bandEnabledToggle.setToggleState(p.enabled, juce::dontSendNotification);
        bandTypeCombo.setSelectedId(static_cast<int>(p.type) + 1, juce::dontSendNotification);
        bandFreqSlider.setValue(p.frequencyHz, juce::dontSendNotification);
        bandGainSlider.setValue(supportsGainAndDyn ? p.gainDb : 0.0, juce::dontSendNotification);
        bandGainSlider.setEnabled(supportsGainAndDyn);
        bandGainLabel.setAlpha(supportsGainAndDyn ? 1.0f : 0.40f);
        bandQSlider.setValue(p.q, juce::dontSendNotification);

        const bool dynActive = supportsGainAndDyn && p.dynamicEnabled;
        bandDynToggle.setEnabled(supportsGainAndDyn);
        bandDynToggle.setAlpha(supportsGainAndDyn ? 1.0f : 0.45f);
        bandDynToggle.setColour(juce::TextButton::buttonColourId,
                                dynActive ? AppColours::mpcAmber : AppColours::surfaceAlt);
        bandDynToggle.setColour(juce::TextButton::textColourOffId,
                                dynActive ? AppColours::background : AppColours::textSecondary);
        bandThreshSlider.setValue(p.thresholdDb, juce::dontSendNotification);
        bandRangeSlider.setValue(p.dynamicRangeDb, juce::dontSendNotification);
        bandThreshSlider.setEnabled(dynActive);
        bandRangeSlider.setEnabled(dynActive);
        bandThreshLabel.setAlpha(dynActive ? 1.0f : 0.45f);
        bandRangeLabel.setAlpha(dynActive ? 1.0f : 0.45f);
        if (!supportsGainAndDyn)
            bandDynReadoutLabel.setText("Cut", juce::dontSendNotification);
        else if (!dynActive)
            bandDynReadoutLabel.setText("Static", juce::dontSendNotification);
    }

    syncingInspector = false;
}

void SpectrumComponent::updateEQHeaderButtons()
{
    const bool active = (eqProcessor != nullptr) && !eqProcessor->isBypassed();
    eqEnableBtn.setButtonText(active ? "EQ On" : "EQ Bypassed");
    eqEnableBtn.setColour(juce::TextButton::buttonColourId, active ? AppColours::primary : AppColours::surfaceAlt);
    eqEnableBtn.setColour(juce::TextButton::textColourOffId, active ? juce::Colours::white : AppColours::textSecondary);
}

//==============================================================================
// Timer Callback (30 Hz)
//==============================================================================
void SpectrumComponent::timerCallback()
{
    if (!isShowing())
    {
        // Keep active Reference Capture running across tab switches; otherwise discard stale FIFO data
        if (analyzer.isCapturingReference())
            analyzer.processPendingSamples();
        else
            analyzer.discardPendingSamples();
        return;
    }

    const bool processed = analyzer.processPendingSamples();

    if (analyzer.isCapturingReference())
    {
        captureRefBtn.setButtonText("Stop & Save (" + juce::String(analyzer.getCaptureElapsedSeconds(), 1) + "s)");
    }

    if (transientStatusFrames > 0)
    {
        --transientStatusFrames;
        sourceStatusLabel.setText(transientStatusText, juce::dontSendNotification);
        if (transientStatusFrames == 0)
        {
            if (inputSourceAtomic.load(std::memory_order_relaxed) == static_cast<int>(InputSource::ExternalSystemAudio))
                sourceStatusLabel.setText("External: " + loopbackCapture.getStatusText(), juce::dontSendNotification);
            else
                sourceStatusLabel.setText("Source: Apollo Master Bus", juce::dontSendNotification);
        }
    }
    else if (inputSourceAtomic.load(std::memory_order_relaxed) == static_cast<int>(InputSource::ExternalSystemAudio))
    {
        sourceStatusLabel.setText("External: " + loopbackCapture.getStatusText(), juce::dontSendNotification);
    }

    if (eqProcessor != nullptr)
    {
        const auto p = eqProcessor->getBandParams(selectedBandIndex);
        if (p.dynamicEnabled)
        {
            const float dynDb = eqProcessor->getCurrentDynamicGainDb(selectedBandIndex);
            bandDynReadoutLabel.setText("Dyn " + formatSignedDb(dynDb, 1), juce::dontSendNotification);
        }
    }

    if (processed || analyzer.hasValidSpectrum() || draggingBandIndex >= 0 || analyzer.isCapturingReference())
        repaint();
}

//==============================================================================
// Coordinate Mapping & Direct EQ Node Interaction
//==============================================================================
float SpectrumComponent::freqToCanvasX(float freqHz) const
{
    const float clamped = juce::jlimit(kMinFreqHz, kMaxFreqHz, freqHz);
    const float norm = (std::log10(clamped) - std::log10(kMinFreqHz))
                       / (std::log10(kMaxFreqHz) - std::log10(kMinFreqHz));
    return static_cast<float>(canvasBounds.getX()) + norm * static_cast<float>(canvasBounds.getWidth());
}

float SpectrumComponent::canvasXToFreq(float x) const
{
    if (canvasBounds.getWidth() <= 1)
        return 1000.0f;
    const float norm = juce::jlimit(0.0f, 1.0f,
        (x - static_cast<float>(canvasBounds.getX())) / static_cast<float>(canvasBounds.getWidth()));
    const float logF = std::log10(kMinFreqHz) + norm * (std::log10(kMaxFreqHz) - std::log10(kMinFreqHz));
    return juce::jlimit(kMinFreqHz, kMaxFreqHz, std::pow(10.0f, logF));
}

float SpectrumComponent::relativeDbToCanvasY(float db) const
{
    const float plotTop = static_cast<float>(canvasBounds.getY() + 14);
    const float plotBottom = static_cast<float>(canvasBounds.getBottom() - 22);
    const float clamped = juce::jlimit(kMinRelDb, kMaxRelDb, db);
    return juce::jmap(clamped, kMinRelDb, kMaxRelDb, plotBottom, plotTop);
}

float SpectrumComponent::canvasYToRelativeDb(float y) const
{
    const float plotTop = static_cast<float>(canvasBounds.getY() + 14);
    const float plotBottom = static_cast<float>(canvasBounds.getBottom() - 22);
    return juce::jlimit(-12.0f, 12.0f, juce::jmap(y, plotBottom, plotTop, kMinRelDb, kMaxRelDb));
}

juce::Colour SpectrumComponent::getBandColour(int bandIndex)
{
    static const std::array<juce::Colour, 6> kPalette {{
        juce::Colour(0xFFFF6B6B),  // 1: Low (Coral)
        juce::Colour(0xFFFFB74D),  // 2: Low-Mid (Amber)
        juce::Colour(0xFF4ADE80),  // 3: Mid (Emerald)
        juce::Colour(0xFF00D4AA),  // 4: Upper-Mid (Cyan)
        juce::Colour(0xFF56C4FF),  // 5: Presence (Sky)
        juce::Colour(0xFFC084FC)   // 6: Air (Violet)
    }};
    return kPalette[static_cast<size_t>(juce::jlimit(0, 5, bandIndex))];
}

int SpectrumComponent::hitTestEQNode(juce::Point<float> pt) const
{
    if (eqProcessor == nullptr || !canvasBounds.toFloat().contains(pt))
        return -1;

    int bestIdx = -1;
    float bestDistSq = 16.0f * 16.0f;
    for (int i = 0; i < Audio::TonalBalanceEQProcessor::numBands; ++i)
    {
        const auto p = eqProcessor->getBandParams(i);
        const bool isCutFilter = (p.type == Audio::TonalBalanceEQProcessor::FilterType::HighPass
                                  || p.type == Audio::TonalBalanceEQProcessor::FilterType::LowPass);
        const float nx = freqToCanvasX(p.frequencyHz);
        const float ny = relativeDbToCanvasY(isCutFilter ? 0.0f : p.gainDb);
        const float dx = pt.x - nx;
        const float dy = pt.y - ny;
        const float d2 = dx * dx + dy * dy;
        if (d2 < bestDistSq)
        {
            bestDistSq = d2;
            bestIdx = i;
        }
    }
    return bestIdx;
}

void SpectrumComponent::mouseDown(const juce::MouseEvent& e)
{
    const auto pt = e.position;
    if (!canvasBounds.toFloat().contains(pt))
        return;

    const int hit = hitTestEQNode(pt);
    if (hit >= 0)
    {
        selectEQBand(hit);
        draggingBandIndex = hit;
        if (eqProcessor != nullptr && eqProcessor->isBypassed())
        {
            eqProcessor->setBypassed(false);
            updateEQHeaderButtons();
        }
        repaint();
    }
}

void SpectrumComponent::mouseDrag(const juce::MouseEvent& e)
{
    lastMousePos = e.position;
    if (draggingBandIndex < 0 || eqProcessor == nullptr)
        return;

    const auto p = eqProcessor->getBandParams(draggingBandIndex);
    const bool isCutFilter = (p.type == Audio::TonalBalanceEQProcessor::FilterType::HighPass
                              || p.type == Audio::TonalBalanceEQProcessor::FilterType::LowPass);
    const float newFreq = canvasXToFreq(e.position.x);
    const float newGain = canvasYToRelativeDb(e.position.y);

    eqProcessor->setBandEnabled(draggingBandIndex, true);
    eqProcessor->setBandFrequency(draggingBandIndex, newFreq);
    if (!isCutFilter)
        eqProcessor->setBandGain(draggingBandIndex, newGain);
    syncInspectorFromSelectedBand();
    repaint();
}

void SpectrumComponent::mouseUp(const juce::MouseEvent&)
{
    draggingBandIndex = -1;
}

void SpectrumComponent::mouseMove(const juce::MouseEvent& e)
{
    lastMousePos = e.position;
    mouseInCanvas = canvasBounds.toFloat().contains(e.position);
    const int newHover = mouseInCanvas ? hitTestEQNode(e.position) : -1;
    if (newHover != hoveredBandIndex)
    {
        hoveredBandIndex = newHover;
        setMouseCursor(hoveredBandIndex >= 0 ? juce::MouseCursor::DraggingHandCursor : juce::MouseCursor::NormalCursor);
    }
    if (mouseInCanvas)
        repaint();
}

void SpectrumComponent::mouseExit(const juce::MouseEvent&)
{
    mouseInCanvas = false;
    hoveredBandIndex = -1;
    setMouseCursor(juce::MouseCursor::NormalCursor);
    repaint();
}

void SpectrumComponent::mouseDoubleClick(const juce::MouseEvent& e)
{
    if (eqProcessor == nullptr || !canvasBounds.toFloat().contains(e.position))
        return;

    const int hit = hitTestEQNode(e.position);
    if (hit >= 0)
    {
        // Double-click node resets gain to 0 dB
        selectEQBand(hit);
        eqProcessor->setBandGain(hit, 0.0f);
        syncInspectorFromSelectedBand();
        repaint();
        return;
    }

    // Double-click empty canvas moves nearest frequency band to clicked point
    const float clickedFreq = canvasXToFreq(e.position.x);
    const float clickedGain = canvasYToRelativeDb(e.position.y);
    int nearest = 0;
    float bestLogDiff = 999.0f;
    for (int i = 0; i < Audio::TonalBalanceEQProcessor::numBands; ++i)
    {
        const float f = eqProcessor->getBandParams(i).frequencyHz;
        const float d = std::abs(std::log2(f) - std::log2(clickedFreq));
        if (d < bestLogDiff)
        {
            bestLogDiff = d;
            nearest = i;
        }
    }

    eqProcessor->setBypassed(false);
    eqProcessor->setBandEnabled(nearest, true);
    eqProcessor->setBandFrequency(nearest, clickedFreq);
    eqProcessor->setBandGain(nearest, clickedGain);
    selectEQBand(nearest);
    updateEQHeaderButtons();
    repaint();
}

void SpectrumComponent::mouseWheelMove(const juce::MouseEvent& e, const juce::MouseWheelDetails& wheel)
{
    if (eqProcessor == nullptr || !canvasBounds.toFloat().contains(e.position))
        return;

    const int targetBand = (hoveredBandIndex >= 0) ? hoveredBandIndex : selectedBandIndex;
    const auto p = eqProcessor->getBandParams(targetBand);
    const float factor = (wheel.deltaY > 0.0f) ? 1.15f : (1.0f / 1.15f);
    eqProcessor->setBandQ(targetBand, juce::jlimit(0.3f, 10.0f, p.q * factor));
    selectEQBand(targetBand);
    repaint();
}

//==============================================================================
// Layout
//==============================================================================
void SpectrumComponent::resized()
{
    auto area = getLocalBounds().reduced(6);
    const int totalW = area.getWidth();
    const bool compact = (totalW < 780);

    // Row 1: View Pills | Target A + Blend + Target B | Avg + Rst + Pop Out
    auto row1 = area.removeFromTop(26);
    fineViewBtn.setBounds(row1.removeFromLeft(compact ? 36 : 42));
    row1.removeFromLeft(2);
    broadViewBtn.setBounds(row1.removeFromLeft(compact ? 42 : 48));
    row1.removeFromLeft(2);
    classicViewBtn.setBounds(row1.removeFromLeft(compact ? 46 : 54));
    row1.removeFromLeft(compact ? 5 : 8);

    popOutBtn.setBounds(row1.removeFromRight(compact ? 54 : 62));
    row1.removeFromRight(3);
    resetAvgBtn.setBounds(row1.removeFromRight(compact ? 30 : 36));
    row1.removeFromRight(3);
    averagingCombo.setBounds(row1.removeFromRight(compact ? 64 : 76));
    row1.removeFromRight(compact ? 5 : 8);

    // Remaining space in Row 1 goes to Target A | Blend | Target B
    const int availBlender = row1.getWidth();
    const int blendLabelW = compact ? 42 : 48;
    const int minSliderW = 44;
    const int maxComboEach = std::max(60, (availBlender - blendLabelW - minSliderW - 8) / 2);
    const int comboW = juce::jlimit(60, 155, std::min(availBlender / 3, maxComboEach));
    targetACombo.setBounds(row1.removeFromLeft(comboW));
    row1.removeFromLeft(4);
    targetBCombo.setBounds(row1.removeFromRight(comboW));
    row1.removeFromRight(4);
    blendPercentLabel.setBounds(row1.removeFromRight(blendLabelW));
    targetBlendSlider.setBounds(row1);

    area.removeFromTop(4);

    // Row 2: Source | Reference Workflow | EQ Master
    auto row2 = area.removeFromTop(24);
    sourceApolloBtn.setBounds(row2.removeFromLeft(compact ? 68 : 78));
    row2.removeFromLeft(2);
    sourceExternalBtn.setBounds(row2.removeFromLeft(compact ? 82 : 96));
    row2.removeFromLeft(4);

    resetEqBtn.setBounds(row2.removeFromRight(compact ? 54 : 64));
    row2.removeFromRight(3);
    autoMatchBtn.setBounds(row2.removeFromRight(compact ? 68 : 80));
    row2.removeFromRight(3);
    eqEnableBtn.setBounds(row2.removeFromRight(compact ? 62 : 76));
    row2.removeFromRight(compact ? 5 : 8);
    importRefBtn.setBounds(row2.removeFromRight(compact ? 72 : 86));
    row2.removeFromRight(3);
    captureRefBtn.setBounds(row2.removeFromRight(compact ? 98 : 122));
    row2.removeFromRight(4);
    sourceStatusLabel.setBounds(row2);

    area.removeFromTop(6);

    // Right Metering Dock (scales smoothly from 176px on narrow splits to 248px when wide/popped out)
    const int dockWidth = juce::jlimit(176, 248, totalW / 4);
    meterDockBounds = area.removeFromRight(dockWidth);
    area.removeFromRight(6);

    // Left Side: Spectrum+EQ Canvas (top) + Band Inspector Strip (bottom, 56px)
    inspectorBounds = area.removeFromBottom(56);
    area.removeFromBottom(4);
    canvasBounds = area;

    // Layout Band Inspector Strip (2 compact rows inside inspectorBounds)
    auto insp = inspectorBounds.reduced(5, 4);
    const bool inspCompact = (insp.getWidth() < 640);
    auto inspTop = insp.removeFromTop(22);
    insp.removeFromTop(4);
    auto inspBot = insp;

    // Adapt slider text-box widths for compact vs wide inspector strips so tracks stay comfortably draggable
    bandFreqSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, inspCompact ? 46 : 54, 20);
    bandGainSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, inspCompact ? 42 : 48, 20);
    bandThreshSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, inspCompact ? 42 : 46, 20);
    bandRangeSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, inspCompact ? 42 : 48, 20);

    // Inspector Top Row: Band pills 1..6 | On | Type | Freq | Gain
    const int pillW = inspCompact ? 22 : 28;
    for (int i = 0; i < Audio::TonalBalanceEQProcessor::numBands; ++i)
    {
        bandSelectBtns[static_cast<size_t>(i)].setBounds(inspTop.removeFromLeft(pillW));
        inspTop.removeFromLeft(2);
    }
    inspTop.removeFromLeft(3);
    bandEnabledToggle.setBounds(inspTop.removeFromLeft(inspCompact ? 36 : 42));
    inspTop.removeFromLeft(3);
    bandTypeCombo.setBounds(inspTop.removeFromLeft(inspCompact ? 74 : 88));
    inspTop.removeFromLeft(4);

    const int halfTop = std::max(72, inspTop.getWidth() / 2);
    auto freqSlot = inspTop.removeFromLeft(halfTop);
    bandFreqLabel.setBounds(freqSlot.removeFromLeft(inspCompact ? 24 : 30));
    bandFreqSlider.setBounds(freqSlot);

    bandGainLabel.setBounds(inspTop.removeFromLeft(inspCompact ? 24 : 30));
    bandGainSlider.setBounds(inspTop);

    // Inspector Bottom Row: Q | Dyn toggle | Threshold | Range | Live Dyn Readout
    bandQLabel.setBounds(inspBot.removeFromLeft(inspCompact ? 14 : 18));
    bandQSlider.setBounds(inspBot.removeFromLeft(inspCompact ? 92 : 116));
    inspBot.removeFromLeft(inspCompact ? 4 : 8);
    bandDynToggle.setBounds(inspBot.removeFromLeft(inspCompact ? 34 : 40));
    inspBot.removeFromLeft(4);
    bandDynReadoutLabel.setBounds(inspBot.removeFromRight(inspCompact ? 62 : 78));
    inspBot.removeFromRight(3);

    const int halfBot = std::max(68, inspBot.getWidth() / 2);
    auto thrSlot = inspBot.removeFromLeft(halfBot);
    bandThreshLabel.setBounds(thrSlot.removeFromLeft(inspCompact ? 20 : 24));
    bandThreshSlider.setBounds(thrSlot);

    bandRangeLabel.setBounds(inspBot.removeFromLeft(inspCompact ? 22 : 26));
    bandRangeSlider.setBounds(inspBot);
}

//==============================================================================
// Painting
//==============================================================================
void SpectrumComponent::paint(juce::Graphics& g)
{
    g.fillAll(AppColours::background);

    const auto canvasF = canvasBounds.toFloat();
    if (!canvasF.isEmpty())
    {
        drawCanvasBackground(g, canvasF);

        switch (viewMode)
        {
            case BalanceViewMode::Fine:
                drawFineTargetAndSpectrum(g, canvasF);
                break;
            case BalanceViewMode::Broad:
                drawBroadTargetAndSpectrum(g, canvasF);
                break;
            case BalanceViewMode::Classic:
                drawClassicSpectrum(g, canvasF);
                break;
        }

        drawEQOverlay(g, canvasF);
        drawHoverReadout(g, canvasF);
    }

    drawInspectorBackground(g, inspectorBounds.toFloat());
    drawMeteringDock(g, meterDockBounds.toFloat());
}

void SpectrumComponent::drawCanvasBackground(juce::Graphics& g, const juce::Rectangle<float>& area) const
{
    juce::ColourGradient bg(juce::Colour(0xFF141720), area.getX(), area.getY(),
                            juce::Colour(0xFF0E1016), area.getX(), area.getBottom(), false);
    g.setGradientFill(bg);
    g.fillRoundedRectangle(area, 6.0f);

    // Horizontal relative dB grid lines
    static constexpr int dbLines[] = { -12, -6, 0, 6, 12 };
    g.setFont(10.0f);
    for (int db : dbLines)
    {
        const float y = relativeDbToCanvasY(static_cast<float>(db));
        g.setColour(db == 0 ? juce::Colour(0x38FFFFFF) : juce::Colour(0x18FFFFFF));
        g.drawHorizontalLine(static_cast<int>(y), area.getX() + 4.0f, area.getRight() - 4.0f);

        g.setColour(AppColours::textDisabled);
        const juce::String lbl = (db > 0 ? "+" : "") + juce::String(db);
        g.drawText(lbl, static_cast<int>(area.getX() + 4), static_cast<int>(y - 7), 24, 14, juce::Justification::centredLeft);
    }

    // Vertical log frequency lines & labels
    static constexpr float freqTicks[] = { 30, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 16000 };
    for (float f : freqTicks)
    {
        const float x = freqToCanvasX(f);
        g.setColour(juce::Colour(0x16FFFFFF));
        g.drawVerticalLine(static_cast<int>(x), area.getY() + 6.0f, area.getBottom() - 20.0f);

        g.setColour(AppColours::textSecondary.withAlpha(0.75f));
        const juce::String lbl = (f >= 1000.0f) ? (juce::String(static_cast<int>(f / 1000.0f)) + "k")
                                                : juce::String(static_cast<int>(f));
        g.drawText(lbl, static_cast<int>(x - 16), static_cast<int>(area.getBottom() - 18), 32, 14, juce::Justification::centred);
    }

    // Target title badge (top-right inside canvas)
    const juce::String targetTitle = "Target: " + activeTargetCurve.name;
    g.setFont(juce::Font(11.0f, juce::Font::bold));
    g.setColour(juce::Colour(0xFF7EC8FF).withAlpha(0.85f));
    g.drawText(targetTitle,
               static_cast<int>(area.getRight() - 250),
               static_cast<int>(area.getY() + 4),
               242, 16,
               juce::Justification::centredRight);

    g.setColour(AppColours::border);
    g.drawRoundedRectangle(area.reduced(0.5f), 6.0f, 1.0f);
}

void SpectrumComponent::drawFineTargetAndSpectrum(juce::Graphics& g, const juce::Rectangle<float>& area) const
{
    const auto& freqs = Audio::TonalTargetLibrary::getFineBandFrequencies();
    const float plotBottom = area.getBottom() - 22.0f;

    // 1. Subtle live FFT backdrop bars (adds immediate musical liveliness without obscuring target corridor)
    const auto& classic = analyzer.getClassicSpectrum01();
    const float barW = area.getWidth() / static_cast<float>(classic.size());
    g.setColour(AppColours::primary.withAlpha(0.11f));
    for (size_t i = 0; i < classic.size(); ++i)
    {
        const float h = classic[i] * (area.getHeight() - 36.0f) * 0.65f;
        if (h > 1.0f)
            g.fillRect(area.getX() + static_cast<float>(i) * barW, plotBottom - h, std::max(1.0f, barW - 1.0f), h);
    }

    // 2. Translucent Target Corridor (minDb .. maxDb)
    juce::Path corridor;
    juce::Path upperLine;
    juce::Path lowerLine;
    juce::Path centerLine;

    for (int i = 0; i < Audio::TonalTargetCurve::numFineBands; ++i)
    {
        const float x = freqToCanvasX(freqs[static_cast<size_t>(i)]);
        const float yMax = relativeDbToCanvasY(activeTargetCurve.maxDb[static_cast<size_t>(i)]);
        const float yCenter = relativeDbToCanvasY(activeTargetCurve.centerDb[static_cast<size_t>(i)]);
        if (i == 0)
        {
            corridor.startNewSubPath(x, yMax);
            upperLine.startNewSubPath(x, yMax);
            centerLine.startNewSubPath(x, yCenter);
        }
        else
        {
            corridor.lineTo(x, yMax);
            upperLine.lineTo(x, yMax);
            centerLine.lineTo(x, yCenter);
        }
    }

    for (int i = Audio::TonalTargetCurve::numFineBands - 1; i >= 0; --i)
    {
        const float x = freqToCanvasX(freqs[static_cast<size_t>(i)]);
        const float yMin = relativeDbToCanvasY(activeTargetCurve.minDb[static_cast<size_t>(i)]);
        corridor.lineTo(x, yMin);
        if (i == Audio::TonalTargetCurve::numFineBands - 1)
            lowerLine.startNewSubPath(x, yMin);
        else
            lowerLine.lineTo(x, yMin);
    }
    corridor.closeSubPath();

    g.setColour(juce::Colour(0xFF2B88E6).withAlpha(0.24f));
    g.fillPath(corridor);

    g.setColour(juce::Colour(0xFF5FB4FF).withAlpha(0.60f));
    g.strokePath(upperLine, juce::PathStrokeType(1.25f));
    g.strokePath(lowerLine, juce::PathStrokeType(1.25f));

    const float dashes[2] = { 4.0f, 4.0f };
    juce::Path dashedCenter;
    juce::PathStrokeType(1.0f).createDashedStroke(dashedCenter, centerLine, dashes, 2);
    g.setColour(juce::Colour(0xFF9AD2FF).withAlpha(0.35f));
    g.fillPath(dashedCenter);

    // 3. Live 31-band Spectral Balance Curve (color-coded inside/outside target)
    if (!analyzer.hasValidSpectrum())
    {
        g.setFont(12.5f);
        g.setColour(AppColours::textSecondary.withAlpha(0.7f));
        g.drawText("Play your project or switch to External Audio (Spotify/YouTube) to analyze tonal balance",
                   area.toNearestInt(), juce::Justification::centred);
        return;
    }

    const auto& liveDb = analyzer.getFineCurveDb();
    for (int i = 0; i + 1 < Audio::TonalTargetCurve::numFineBands; ++i)
    {
        const float x0 = freqToCanvasX(freqs[static_cast<size_t>(i)]);
        const float y0 = relativeDbToCanvasY(liveDb[static_cast<size_t>(i)]);
        const float x1 = freqToCanvasX(freqs[static_cast<size_t>(i + 1)]);
        const float y1 = relativeDbToCanvasY(liveDb[static_cast<size_t>(i + 1)]);

        const float avgVal = 0.5f * (liveDb[static_cast<size_t>(i)] + liveDb[static_cast<size_t>(i + 1)]);
        const float avgMin = 0.5f * (activeTargetCurve.minDb[static_cast<size_t>(i)] + activeTargetCurve.minDb[static_cast<size_t>(i + 1)]);
        const float avgMax = 0.5f * (activeTargetCurve.maxDb[static_cast<size_t>(i)] + activeTargetCurve.maxDb[static_cast<size_t>(i + 1)]);

        float excess = 0.0f;
        if (avgVal < avgMin) excess = avgMin - avgVal;
        else if (avgVal > avgMax) excess = avgVal - avgMax;

        juce::Colour segCol = juce::Colour(0xFF2EE6B8); // Inside target: crisp emerald-cyan
        if (excess > 3.0f)
            segCol = juce::Colour(0xFFFF5E6C);          // Significantly out: coral-red
        else if (excess > 0.1f)
            segCol = juce::Colour(0xFFFFB74D);          // Slightly out: warm amber

        // Soft glow underlay
        g.setColour(segCol.withAlpha(0.28f));
        g.drawLine(x0, y0, x1, y1, 5.5f);

        // Crisp foreground curve
        g.setColour(segCol);
        g.drawLine(x0, y0, x1, y1, 2.3f);
    }
}

void SpectrumComponent::drawBroadTargetAndSpectrum(juce::Graphics& g, const juce::Rectangle<float>& area) const
{
    const auto& edges = Audio::TonalTargetLibrary::getBroadBandEdgesHz();
    const auto& liveBroad = analyzer.getBroadCurveDb();

    for (int b = 0; b < Audio::TonalTargetCurve::numBroadBands; ++b)
    {
        const float x0 = freqToCanvasX(edges[static_cast<size_t>(b)]) + 4.0f;
        const float x1 = freqToCanvasX(edges[static_cast<size_t>(b + 1)]) - 4.0f;
        const float colW = std::max(24.0f, x1 - x0);

        const float yTop = relativeDbToCanvasY(activeTargetCurve.broadMaxDb[static_cast<size_t>(b)]);
        const float yBot = relativeDbToCanvasY(activeTargetCurve.broadMinDb[static_cast<size_t>(b)]);
        const float yCtr = relativeDbToCanvasY(activeTargetCurve.broadCenterDb[static_cast<size_t>(b)]);

        // Subtle column backdrop
        g.setColour(juce::Colour(0x0AFFFFFF));
        g.fillRoundedRectangle(x0, area.getY() + 22.0f, colW, area.getHeight() - 44.0f, 4.0f);

        // Target tolerance window
        juce::Rectangle<float> tgtBox(x0 + 6.0f, yTop, colW - 12.0f, std::max(6.0f, yBot - yTop));
        g.setColour(juce::Colour(0xFF2B88E6).withAlpha(0.28f));
        g.fillRoundedRectangle(tgtBox, 4.0f);
        g.setColour(juce::Colour(0xFF64B5F6).withAlpha(0.70f));
        g.drawRoundedRectangle(tgtBox, 4.0f, 1.4f);

        // Center tick
        g.setColour(juce::Colour(0x66FFFFFF));
        g.drawHorizontalLine(static_cast<int>(yCtr), tgtBox.getX() + 4.0f, tgtBox.getRight() - 4.0f);

        // Band header label
        g.setFont(juce::Font(11.0f, juce::Font::bold));
        g.setColour(AppColours::textSecondary);
        g.drawText(Audio::TonalTargetLibrary::getBroadBandLabel(b),
                   static_cast<int>(x0), static_cast<int>(area.getY() + 24),
                   static_cast<int>(colW), 16, juce::Justification::centred);

        if (analyzer.hasValidSpectrum())
        {
            const float val = liveBroad[static_cast<size_t>(b)];
            const float lo = activeTargetCurve.broadMinDb[static_cast<size_t>(b)];
            const float hi = activeTargetCurve.broadMaxDb[static_cast<size_t>(b)];
            const bool inTarget = (val >= lo && val <= hi);
            const float dev = (val > hi) ? (val - hi) : ((val < lo) ? (val - lo) : 0.0f);

            const juce::Colour indCol = inTarget
                                            ? juce::Colour(0xFF2EE6B8)
                                            : (std::abs(dev) > 3.0f ? juce::Colour(0xFFFF5E6C) : juce::Colour(0xFFFFB74D));

            const float yVal = relativeDbToCanvasY(val);
            const float barX = x0 + 14.0f;
            const float barW = std::max(12.0f, colW - 28.0f);

            // Glow + crisp horizontal level bar (TBC3 Broad signature!)
            g.setColour(indCol.withAlpha(0.30f));
            g.fillRoundedRectangle(barX - 2.0f, yVal - 5.0f, barW + 4.0f, 10.0f, 4.0f);
            g.setColour(indCol);
            g.fillRoundedRectangle(barX, yVal - 2.5f, barW, 5.0f, 2.5f);

            // Deviation readout pill
            const juce::String statusTxt = inTarget ? "In Target" : formatSignedDb(dev, 1);
            g.setFont(juce::Font(10.5f, juce::Font::bold));
            g.setColour(indCol);
            g.drawText(statusTxt,
                       static_cast<int>(x0), static_cast<int>(area.getBottom() - 38),
                       static_cast<int>(colW), 14, juce::Justification::centred);
        }
    }
}

void SpectrumComponent::drawClassicSpectrum(juce::Graphics& g, const juce::Rectangle<float>& area) const
{
    const auto& bars = analyzer.getClassicSpectrum01();
    const auto& peaks = analyzer.getClassicPeakHold01();
    const float plotTop = area.getY() + 18.0f;
    const float plotBottom = area.getBottom() - 22.0f;
    const float plotH = std::max(10.0f, plotBottom - plotTop);
    const float barW = (area.getWidth() - 8.0f) / static_cast<float>(bars.size());
    const float gap = std::max(1.0f, barW * 0.16f);

    for (size_t i = 0; i < bars.size(); ++i)
    {
        const float x = area.getX() + 4.0f + static_cast<float>(i) * barW + gap * 0.5f;
        const float val = juce::jlimit(0.0f, 1.0f, bars[i]);
        const float h = val * plotH;
        const float y = plotBottom - h;
        const juce::Colour col = theme.getSpectrumColour(static_cast<float>(i) / static_cast<float>(bars.size() - 1));

        if (h > 1.0f)
        {
            juce::ColourGradient grad(col.brighter(0.25f), x, y, col.darker(0.35f), x, plotBottom, false);
            g.setGradientFill(grad);
            g.fillRoundedRectangle(x, y, std::max(1.0f, barW - gap), h, 2.0f);
        }

        if (peakHoldEnabled && peaks[i] > 0.01f)
        {
            const float py = plotBottom - juce::jlimit(0.0f, 1.0f, peaks[i]) * plotH;
            g.setColour(theme.spectrumPeak);
            g.fillRect(x, py - 1.0f, std::max(1.0f, barW - gap), 2.0f);
        }
    }

    // Also render subtle target corridor outline on Classic view for reference
    const auto& freqs = Audio::TonalTargetLibrary::getFineBandFrequencies();
    juce::Path targetCenter;
    for (int i = 0; i < Audio::TonalTargetCurve::numFineBands; ++i)
    {
        const float x = freqToCanvasX(freqs[static_cast<size_t>(i)]);
        const float y = relativeDbToCanvasY(activeTargetCurve.centerDb[static_cast<size_t>(i)]);
        if (i == 0) targetCenter.startNewSubPath(x, y);
        else targetCenter.lineTo(x, y);
    }
    g.setColour(juce::Colour(0x8864B5F6));
    g.strokePath(targetCenter, juce::PathStrokeType(1.5f));
}

void SpectrumComponent::drawEQOverlay(juce::Graphics& g, const juce::Rectangle<float>& area) const
{
    if (eqProcessor == nullptr)
        return;

    const bool bypassed = eqProcessor->isBypassed();
    const float alphaScale = bypassed ? 0.30f : 1.0f;

    // 1. Sample static & dynamic EQ composite response across canvas width
    constexpr int numSamples = 140;
    juce::Path staticCurve;
    juce::Path dynamicCurve;
    juce::Path dynamicFill;
    bool anyDynamicExcursion = false;

    std::array<juce::Point<float>, numSamples> staticPts;
    std::array<juce::Point<float>, numSamples> dynPts;

    for (int i = 0; i < numSamples; ++i)
    {
        const float norm = static_cast<float>(i) / static_cast<float>(numSamples - 1);
        const float x = area.getX() + norm * area.getWidth();
        const float f = canvasXToFreq(x);

        // Show the static EQ preview curve dimmed when bypassed so it stays attached to the 6 nodes
        const float staticDb = eqProcessor->getMagnitudeResponseDb(f, false, true);
        const float dynDb = bypassed ? staticDb : eqProcessor->getMagnitudeResponseDb(f, true, false);
        if (!bypassed && std::abs(dynDb - staticDb) > 0.08f)
            anyDynamicExcursion = true;

        staticPts[static_cast<size_t>(i)] = { x, relativeDbToCanvasY(staticDb) };
        dynPts[static_cast<size_t>(i)] = { x, relativeDbToCanvasY(dynDb) };

        if (i == 0)
        {
            staticCurve.startNewSubPath(staticPts[0]);
            dynamicCurve.startNewSubPath(dynPts[0]);
        }
        else
        {
            staticCurve.lineTo(staticPts[static_cast<size_t>(i)]);
            dynamicCurve.lineTo(dynPts[static_cast<size_t>(i)]);
        }
    }

    if (anyDynamicExcursion && !bypassed)
    {
        dynamicFill.startNewSubPath(staticPts[0]);
        for (int i = 1; i < numSamples; ++i)
            dynamicFill.lineTo(staticPts[static_cast<size_t>(i)]);
        for (int i = numSamples - 1; i >= 0; --i)
            dynamicFill.lineTo(dynPts[static_cast<size_t>(i)]);
        dynamicFill.closeSubPath();

        g.setColour(AppColours::mpcAmber.withAlpha(0.28f));
        g.fillPath(dynamicFill);
        g.setColour(AppColours::mpcAmber.withAlpha(0.92f));
        g.strokePath(dynamicCurve, juce::PathStrokeType(1.8f));
    }

    // Static EQ curve
    g.setColour(juce::Colour(0xFF70D6FF).withAlpha(0.85f * alphaScale));
    g.strokePath(staticCurve, juce::PathStrokeType(1.8f));

    // 2. Interactive 6 numbered EQ band nodes
    for (int i = 0; i < Audio::TonalBalanceEQProcessor::numBands; ++i)
    {
        const auto p = eqProcessor->getBandParams(i);
        const bool isCutFilter = (p.type == Audio::TonalBalanceEQProcessor::FilterType::HighPass
                                  || p.type == Audio::TonalBalanceEQProcessor::FilterType::LowPass);
        const float displayGain = isCutFilter ? 0.0f : p.gainDb;
        const float nx = freqToCanvasX(p.frequencyHz);
        const float ny = relativeDbToCanvasY(displayGain);
        const float dynOffset = (!isCutFilter && p.dynamicEnabled) ? eqProcessor->getCurrentDynamicGainDb(i) : 0.0f;
        const float nyEff = relativeDbToCanvasY(displayGain + dynOffset);

        const auto col = getBandColour(i);
        const bool isSel = (i == selectedBandIndex);
        const bool isHov = (i == hoveredBandIndex);
        const float radius = isSel ? 9.5f : (isHov ? 8.5f : 7.5f);
        const float nodeAlpha = (p.enabled ? 1.0f : 0.38f) * alphaScale;

        // Dynamic excursion stem & ghost dot
        if (p.dynamicEnabled && p.enabled && !bypassed && std::abs(dynOffset) > 0.1f)
        {
            g.setColour(AppColours::mpcAmber.withAlpha(0.85f));
            g.drawLine(nx, ny, nx, nyEff, 2.0f);
            g.fillEllipse(nx - 3.5f, nyEff - 3.5f, 7.0f, 7.0f);
        }

        // Dynamic-enabled outer ring
        if (p.dynamicEnabled)
        {
            g.setColour(AppColours::mpcAmber.withAlpha(0.8f * nodeAlpha));
            g.drawEllipse(nx - radius - 3.0f, ny - radius - 3.0f, (radius + 3.0f) * 2.0f, (radius + 3.0f) * 2.0f, 1.5f);
        }

        // Node fill
        g.setColour(col.withAlpha(0.90f * nodeAlpha));
        g.fillEllipse(nx - radius, ny - radius, radius * 2.0f, radius * 2.0f);

        // Selection ring
        if (isSel)
        {
            g.setColour(juce::Colours::white.withAlpha(0.95f * alphaScale));
            g.drawEllipse(nx - radius - 1.0f, ny - radius - 1.0f, (radius + 1.0f) * 2.0f, (radius + 1.0f) * 2.0f, 1.8f);
        }

        // Band number
        g.setFont(juce::Font(10.0f, juce::Font::bold));
        g.setColour(AppColours::background.withAlpha(nodeAlpha));
        g.drawText(juce::String(i + 1),
                   static_cast<int>(nx - radius), static_cast<int>(ny - radius),
                   static_cast<int>(radius * 2.0f), static_cast<int>(radius * 2.0f),
                   juce::Justification::centred);
    }
}

void SpectrumComponent::drawHoverReadout(juce::Graphics& g, const juce::Rectangle<float>& area) const
{
    if (!mouseInCanvas)
        return;

    const float f = canvasXToFreq(lastMousePos.x);
    const float db = canvasYToRelativeDb(lastMousePos.y);
    juce::String txt = formatFreqShort(f) + "  |  " + formatSignedDb(db, 1);

    if (hoveredBandIndex >= 0 && eqProcessor != nullptr)
    {
        const auto p = eqProcessor->getBandParams(hoveredBandIndex);
        txt = "Band " + juce::String(hoveredBandIndex + 1) + ": "
              + formatFreqShort(p.frequencyHz) + "  " + formatSignedDb(p.gainDb, 1)
              + "  Q " + juce::String(p.q, 2)
              + (p.dynamicEnabled ? "  [Dyn]" : "");
    }

    g.setFont(10.5f);
    const float pillW = std::min(area.getWidth() - 16.0f, 230.0f);
    juce::Rectangle<float> pill(area.getX() + 34.0f, area.getY() + 4.0f, pillW, 18.0f);
    g.setColour(juce::Colour(0xCC12141A));
    g.fillRoundedRectangle(pill, 4.0f);
    g.setColour(AppColours::textPrimary);
    g.drawText(txt, pill.toNearestInt().reduced(6, 0), juce::Justification::centredLeft);
}

void SpectrumComponent::drawInspectorBackground(juce::Graphics& g, const juce::Rectangle<float>& area) const
{
    g.setColour(AppColours::surface);
    g.fillRoundedRectangle(area, 6.0f);
    g.setColour(AppColours::border);
    g.drawRoundedRectangle(area.reduced(0.5f), 6.0f, 1.0f);
}

//==============================================================================
// Enhanced Metering Dock (Vocal Balance, Dynamics, Stereo Width)
//==============================================================================
void SpectrumComponent::drawMeteringDock(juce::Graphics& g, const juce::Rectangle<float>& area) const
{
    if (area.isEmpty())
        return;

    const float gap = 6.0f;
    const float cardH = std::max(60.0f, (area.getHeight() - gap * 2.0f) / 3.0f);

    juce::Rectangle<float> card1(area.getX(), area.getY(), area.getWidth(), cardH);
    juce::Rectangle<float> card2(area.getX(), card1.getBottom() + gap, area.getWidth(), cardH);
    juce::Rectangle<float> card3(area.getX(), card2.getBottom() + gap, area.getWidth(), area.getBottom() - (card2.getBottom() + gap));

    drawVocalBalanceCard(g, card1);
    drawDynamicsCard(g, card2);
    drawStereoWidthCard(g, card3);
}

void SpectrumComponent::drawVocalBalanceCard(juce::Graphics& g, const juce::Rectangle<float>& card) const
{
    g.setColour(AppColours::surface);
    g.fillRoundedRectangle(card, 6.0f);
    g.setColour(AppColours::border);
    g.drawRoundedRectangle(card.reduced(0.5f), 6.0f, 1.0f);

    auto inner = card.reduced(9.0f, 7.0f);
    const auto& m = analyzer.getMetrics();

    // Header
    auto hdr = inner.removeFromTop(16.0f);
    g.setFont(juce::Font(10.5f, juce::Font::bold));
    g.setColour(AppColours::textPrimary);
    g.drawText("VOCAL BALANCE", hdr.toNearestInt(), juce::Justification::centredLeft);

    g.setFont(9.5f);
    g.setColour(m.usingDirectVocalStem ? AppColours::mpcAccent : AppColours::textSecondary);
    g.drawText(m.usingDirectVocalStem ? "STEM+DSP" : "FORMANT DSP", hdr.toNearestInt(), juce::Justification::centredRight);

    inner.removeFromTop(6.0f);

    // Bipolar Gauge Track (-12 dB .. +12 dB, Ideal pocket -2.0 .. +2.5 dB)
    auto barArea = inner.removeFromTop(16.0f);
    g.setColour(AppColours::surfaceSunken);
    g.fillRoundedRectangle(barArea, 4.0f);

    // Ideal pocket highlight zone
    const float pocketX0 = barArea.getX() + barArea.getWidth() * ((-2.0f + 12.0f) / 24.0f);
    const float pocketX1 = barArea.getX() + barArea.getWidth() * ((2.5f + 12.0f) / 24.0f);
    g.setColour(AppColours::mpcAccent.withAlpha(0.22f));
    g.fillRect(pocketX0, barArea.getY() + 1.0f, pocketX1 - pocketX0, barArea.getHeight() - 2.0f);
    g.setColour(AppColours::mpcAccent.withAlpha(0.55f));
    g.drawRect(pocketX0, barArea.getY() + 1.0f, pocketX1 - pocketX0, barArea.getHeight() - 2.0f, 1.0f);

    // Center zero tick
    const float cx = barArea.getCentreX();
    g.setColour(juce::Colour(0x55FFFFFF));
    g.drawVerticalLine(static_cast<int>(cx), barArea.getY(), barArea.getBottom());

    if (m.hasSignal)
    {
        const float px = barArea.getX() + m.vocalProminenceNormalized * barArea.getWidth();
        const bool inPocket = (m.vocalBalanceDb >= -2.0f && m.vocalBalanceDb <= 2.5f);
        const juce::Colour col = inPocket ? AppColours::mpcAccent : AppColours::mpcAmber;

        const float fillX = std::min(cx, px);
        const float fillW = std::abs(px - cx);
        g.setColour(col.withAlpha(0.45f));
        g.fillRoundedRectangle(fillX, barArea.getY() + 3.0f, fillW, barArea.getHeight() - 6.0f, 2.0f);

        g.setColour(col);
        g.fillRoundedRectangle(px - 2.5f, barArea.getY() + 1.0f, 5.0f, barArea.getHeight() - 2.0f, 2.0f);
    }

    inner.removeFromTop(3.0f);
    auto scaleRow = inner.removeFromTop(12.0f);
    g.setFont(9.5f);
    g.setColour(AppColours::textDisabled);
    g.drawText("Buried", scaleRow.toNearestInt(), juce::Justification::centredLeft);
    g.drawText("Ideal", scaleRow.toNearestInt(), juce::Justification::centred);
    g.drawText("Forward", scaleRow.toNearestInt(), juce::Justification::centredRight);

    // Numeric status readout
    auto readoutRow = inner.removeFromBottom(16.0f);
    g.setFont(juce::Font(11.0f, juce::Font::bold));
    if (!m.hasSignal)
    {
        g.setColour(AppColours::textDisabled);
        g.drawText("Waiting for signal...", readoutRow.toNearestInt(), juce::Justification::centred);
    }
    else
    {
        juce::String state = "Balanced";
        juce::Colour c = AppColours::mpcAccent;
        if (m.vocalBalanceDb < -2.0f) { state = "Buried"; c = AppColours::mpcAmber; }
        else if (m.vocalBalanceDb > 2.5f) { state = "Forward"; c = AppColours::mpcAmber; }

        g.setColour(c);
        g.drawText(formatSignedDb(m.vocalBalanceDb, 1) + "  (" + state + ")",
                   readoutRow.toNearestInt(), juce::Justification::centred);
    }
}

void SpectrumComponent::drawDynamicsCard(juce::Graphics& g, const juce::Rectangle<float>& card) const
{
    g.setColour(AppColours::surface);
    g.fillRoundedRectangle(card, 6.0f);
    g.setColour(AppColours::border);
    g.drawRoundedRectangle(card.reduced(0.5f), 6.0f, 1.0f);

    auto inner = card.reduced(9.0f, 7.0f);
    const auto& m = analyzer.getMetrics();

    auto hdr = inner.removeFromTop(16.0f);
    g.setFont(juce::Font(10.5f, juce::Font::bold));
    g.setColour(AppColours::textPrimary);
    g.drawText("DYNAMICS", hdr.toNearestInt(), juce::Justification::centredLeft);

    g.setFont(9.5f);
    g.setColour(AppColours::textSecondary);
    g.drawText("Tgt Low: " + juce::String(activeTargetCurve.targetLowEndCrestDb, 1) + " dB",
               hdr.toNearestInt(), juce::Justification::centredRight);

    inner.removeFromTop(6.0f);

    // Punch vs Density Bar (0 = Dense, 1 = Punchy)
    auto barArea = inner.removeFromTop(16.0f);
    g.setColour(AppColours::surfaceSunken);
    g.fillRoundedRectangle(barArea, 4.0f);

    // Genre target sweet-spot marker
    const float tgtNorm = juce::jlimit(0.05f, 0.95f, (activeTargetCurve.targetLowEndCrestDb - 4.0f) / 14.0f);
    const float tgtX0 = barArea.getX() + juce::jlimit(0.0f, 1.0f, tgtNorm - 0.14f) * barArea.getWidth();
    const float tgtX1 = barArea.getX() + juce::jlimit(0.0f, 1.0f, tgtNorm + 0.14f) * barArea.getWidth();
    g.setColour(AppColours::primary.withAlpha(0.26f));
    g.fillRect(tgtX0, barArea.getY() + 1.0f, tgtX1 - tgtX0, barArea.getHeight() - 2.0f);
    g.setColour(AppColours::primaryLight.withAlpha(0.65f));
    g.drawRect(tgtX0, barArea.getY() + 1.0f, tgtX1 - tgtX0, barArea.getHeight() - 2.0f, 1.0f);

    if (m.hasSignal)
    {
        const float px = barArea.getX() + m.punchToDensity01 * barArea.getWidth();
        const bool denseWarn = (m.crestFactorDb < 6.0f);
        const juce::Colour col = denseWarn ? AppColours::error : AppColours::primaryLight;

        g.setColour(col.withAlpha(0.35f));
        g.fillRoundedRectangle(barArea.getX() + 1.0f, barArea.getY() + 3.0f,
                               std::max(2.0f, px - barArea.getX() - 1.0f), barArea.getHeight() - 6.0f, 2.0f);
        g.setColour(col);
        g.fillRoundedRectangle(px - 2.5f, barArea.getY() + 1.0f, 5.0f, barArea.getHeight() - 2.0f, 2.0f);
    }

    inner.removeFromTop(3.0f);
    auto scaleRow = inner.removeFromTop(12.0f);
    g.setFont(9.5f);
    g.setColour(AppColours::textDisabled);
    g.drawText("Dense", scaleRow.toNearestInt(), juce::Justification::centredLeft);
    g.drawText("Balanced", scaleRow.toNearestInt(), juce::Justification::centred);
    g.drawText("Punchy", scaleRow.toNearestInt(), juce::Justification::centredRight);

    auto readoutRow = inner.removeFromBottom(16.0f);
    g.setFont(juce::Font(10.5f, juce::Font::bold));
    if (!m.hasSignal)
    {
        g.setColour(AppColours::textDisabled);
        g.drawText("Crest: -- dB   |   Low: -- dB", readoutRow.toNearestInt(), juce::Justification::centred);
    }
    else
    {
        const float lowDelta = std::abs(m.lowEndCrestDb - activeTargetCurve.targetLowEndCrestDb);
        g.setColour(lowDelta <= 2.5f ? AppColours::mpcAccent : AppColours::mpcAmber);
        g.drawText("Crest: " + juce::String(m.crestFactorDb, 1) + " dB   |   Low: " + juce::String(m.lowEndCrestDb, 1) + " dB",
                   readoutRow.toNearestInt(), juce::Justification::centred);
    }
}

void SpectrumComponent::drawStereoWidthCard(juce::Graphics& g, const juce::Rectangle<float>& card) const
{
    g.setColour(AppColours::surface);
    g.fillRoundedRectangle(card, 6.0f);
    g.setColour(AppColours::border);
    g.drawRoundedRectangle(card.reduced(0.5f), 6.0f, 1.0f);

    auto inner = card.reduced(9.0f, 7.0f);
    const auto& m = analyzer.getMetrics();

    auto hdr = inner.removeFromTop(16.0f);
    g.setFont(juce::Font(10.5f, juce::Font::bold));
    g.setColour(AppColours::textPrimary);
    g.drawText("STEREO WIDTH", hdr.toNearestInt(), juce::Justification::centredLeft);

    const int widthPct = static_cast<int>(std::round(m.overallWidth01 * 100.0f));
    g.setFont(juce::Font(10.5f, juce::Font::bold));
    g.setColour(m.hasSignal ? AppColours::mpcAccent : AppColours::textDisabled);
    g.drawText(m.hasSignal ? (juce::String(widthPct) + "%") : "--%", hdr.toNearestInt(), juce::Justification::centredRight);

    inner.removeFromTop(4.0f);

    // Reserve bottom 18px for Phase Correlation meter
    auto corrArea = inner.removeFromBottom(18.0f);
    inner.removeFromBottom(4.0f);

    // 4-Band Spectral Stereo Width symmetric bars (Hi -> Lo top to bottom, or Lo -> Hi)
    static constexpr const char* kShortLabels[4] = { "Hi", "HM", "LM", "Lo" };
    static constexpr int kBandOrder[4] = { 3, 2, 1, 0 }; // High at top, Low at bottom
    const float rowH = std::max(8.0f, inner.getHeight() / 4.0f);

    g.setFont(9.5f);
    for (int r = 0; r < 4; ++r)
    {
        const int bIdx = kBandOrder[r];
        auto rowRect = inner.removeFromTop(rowH).reduced(0.0f, 1.0f);
        auto lblRect = rowRect.removeFromLeft(22.0f);
        g.setColour(AppColours::textSecondary);
        g.drawText(kShortLabels[r], lblRect.toNearestInt(), juce::Justification::centredLeft);

        g.setColour(AppColours::surfaceSunken);
        g.fillRoundedRectangle(rowRect, 2.5f);

        const float cx = rowRect.getCentreX();
        g.setColour(juce::Colour(0x33FFFFFF));
        g.drawVerticalLine(static_cast<int>(cx), rowRect.getY(), rowRect.getBottom());

        if (m.hasSignal)
        {
            const float w01 = juce::jlimit(0.0f, 1.0f, m.bandWidth01[static_cast<size_t>(bIdx)]);
            const float halfSpread = w01 * (rowRect.getWidth() * 0.48f);
            // Warn if Low band (20-250 Hz) is overly wide (> 48%) or phase-negative
            const bool lowWideWarn = (bIdx == 0 && w01 > 0.48f);
            const bool phaseWarn = (m.bandCorrelation[static_cast<size_t>(bIdx)] < 0.0f);
            const juce::Colour barCol = phaseWarn ? AppColours::error
                                                  : (lowWideWarn ? AppColours::mpcAmber : juce::Colour(0xFF56C4FF));

            g.setColour(barCol.withAlpha(0.85f));
            g.fillRoundedRectangle(cx - halfSpread, rowRect.getY() + 1.5f,
                                   std::max(3.0f, halfSpread * 2.0f),
                                   std::max(3.0f, rowRect.getHeight() - 3.0f), 2.0f);
        }
    }

    // Bottom Phase Correlation Bar (-1 .. +1)
    auto corrLbl = corrArea.removeFromLeft(36.0f);
    g.setFont(9.5f);
    g.setColour(AppColours::textSecondary);
    g.drawText("Phase", corrLbl.toNearestInt(), juce::Justification::centredLeft);

    auto corrValRect = corrArea.removeFromRight(36.0f);
    auto corrBar = corrArea.reduced(2.0f, 4.0f);
    g.setColour(AppColours::surfaceSunken);
    g.fillRoundedRectangle(corrBar, 2.5f);

    const float cZeroX = corrBar.getCentreX();
    g.setColour(juce::Colour(0x44FFFFFF));
    g.drawVerticalLine(static_cast<int>(cZeroX), corrBar.getY(), corrBar.getBottom());

    if (m.hasSignal)
    {
        const float corr = juce::jlimit(-1.0f, 1.0f, m.phaseCorrelation);
        const float cx = corrBar.getX() + ((corr + 1.0f) * 0.5f) * corrBar.getWidth();
        const juce::Colour cCol = (corr < 0.0f) ? AppColours::error
                                                : ((corr < 0.25f) ? AppColours::mpcAmber : AppColours::mpcAccent);
        g.setColour(cCol);
        g.fillRoundedRectangle(std::min(cZeroX, cx), corrBar.getY() + 1.0f,
                               std::max(2.0f, std::abs(cx - cZeroX)), corrBar.getHeight() - 2.0f, 2.0f);

        g.setFont(juce::Font(9.5f, juce::Font::bold));
        g.setColour(cCol);
        g.drawText((corr >= 0.0f ? "+" : "") + juce::String(corr, 2),
                   corrValRect.toNearestInt(), juce::Justification::centredRight);
    }
    else
    {
        g.setFont(9.5f);
        g.setColour(AppColours::textDisabled);
        g.drawText("--", corrValRect.toNearestInt(), juce::Justification::centredRight);
    }
}
