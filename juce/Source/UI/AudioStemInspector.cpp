/*
  ==============================================================================

    AudioStemInspector.cpp

    Implementation of the first-class Audio & Neural Stem Inspector component.
    Pure ASCII source (MSVC-safe).

  ==============================================================================
*/

#include "AudioStemInspector.h"
#include "Theme/ColourScheme.h"
#include "Theme/ScientificNomenclature.h"

#include <algorithm>
#include <cmath>
#include <iterator>

namespace UI
{

namespace
{
    constexpr float kMinHpfActiveHz = 20.0f;
    constexpr float kMaxLpfBypassHz = 19900.0f;

    float linearToMeterNorm(float lin) noexcept
    {
        if (lin <= 1.0e-5f)
            return 0.0f;
        const float db = juce::Decibels::gainToDecibels(lin, -60.0f);
        return juce::jlimit(0.0f, 1.0f, (db + 60.0f) / 60.0f);
    }

    void styleTogglePill(juce::TextButton& btn,
                         bool active,
                         juce::Colour activeBg,
                         juce::Colour activeFg)
    {
        btn.setColour(juce::TextButton::buttonColourId,
                      active ? activeBg : AppColours::mpcControlRaised);
        btn.setColour(juce::TextButton::buttonOnColourId,
                      active ? activeBg : AppColours::mpcControlRaised);
        btn.setColour(juce::TextButton::textColourOffId,
                      active ? activeFg : AppColours::textSecondary);
        btn.setColour(juce::TextButton::textColourOnId,
                      active ? activeFg : AppColours::textSecondary);
    }
}

//==============================================================================
AudioStemInspector::AudioStemInspector()
{
    const auto stemAccent = SciTerms::accentColour(SciTerms::kStemGainDb);
    const auto vcfAccent  = SciTerms::accentColour(SciTerms::kStemHpfFc);

    // Header buttons (all buttons disable keyboard focus so pressing Enter never triggers toggles or NORM)
    setWantsKeyboardFocus(true);

    auditionButton.setWantsKeyboardFocus(false);
    auditionButton.getProperties().set("fontSize", 10.5);
    auditionButton.setTooltip("Solo-loop this stem through live Gain, Trim, Filters, Looplet, and FX without playing the full mix (Space)");
    auditionButton.onClick = [this]() {
        if (isUpdatingControls)
            return;
        const bool wantAudition = !auditionActive;
        setAuditionActive(wantAudition);
        if (onAuditionToggled)
            onAuditionToggled(boundState.projectTrackIndex, boundState.primaryClipId, wantAudition);
    };
    addAndMakeVisible(auditionButton);

    muteButton.setWantsKeyboardFocus(false);
    muteButton.setClickingTogglesState(true);
    muteButton.setTooltip("Mute this audio/stem track.");
    muteButton.onClick = [this]() {
        if (isUpdatingControls)
            return;
        boundState.muted = muteButton.getToggleState();
        updateButtonStyles();
        if (onMuteToggled && boundState.projectTrackIndex >= 0)
            onMuteToggled(boundState.projectTrackIndex, boundState.muted);
    };
    addAndMakeVisible(muteButton);

    soloButton.setWantsKeyboardFocus(false);
    soloButton.setClickingTogglesState(true);
    soloButton.setTooltip("Solo this audio/stem track.");
    soloButton.onClick = [this]() {
        if (isUpdatingControls)
            return;
        boundState.soloed = soloButton.getToggleState();
        updateButtonStyles();
        if (onSoloToggled && boundState.projectTrackIndex >= 0)
            onSoloToggled(boundState.projectTrackIndex, boundState.soloed);
    };
    addAndMakeVisible(soloButton);

    phaseButton.setWantsKeyboardFocus(false);
    phaseButton.setButtonText(SciTerms::symPhase());
    phaseButton.setClickingTogglesState(true);
    phaseButton.setTooltip(SciTerms::tooltipFor("phaseInvert"));
    phaseButton.onClick = [this]() {
        if (isUpdatingControls)
            return;
        boundState.phaseInvert = phaseButton.getToggleState();
        updateButtonStyles();
        if (onPhaseInvertToggled && boundState.projectTrackIndex >= 0)
            onPhaseInvertToggled(boundState.projectTrackIndex, boundState.phaseInvert);
    };
    addAndMakeVisible(phaseButton);

    fxButton.setWantsKeyboardFocus(false);
    fxButton.setTooltip("Open insert FX chain for this audio/stem track.");
    fxButton.onClick = [this]() {
        if (onOpenFxChainClicked && boundState.projectTrackIndex >= 0)
            onOpenFxChainClicked(boundState.projectTrackIndex);
    };
    addAndMakeVisible(fxButton);

    loopletDrawerButton.setWantsKeyboardFocus(false);
    loopletDrawerButton.setClickingTogglesState(true);
    loopletDrawerButton.setTooltip("Expand or collapse Looplet (LOOP / REV / Start / End) controls.");
    loopletDrawerButton.onClick = [this]() {
        if (isUpdatingControls)
            return;
        if (layoutMode == LayoutMode::CompactDock)
        {
            setLoopletExpanded(loopletDrawerButton.getToggleState());
            if (onCollapsedToggled)
                onCollapsedToggled();
        }
        else
        {
            boundState.loopEnabled = loopletDrawerButton.getToggleState();
            loopToggleButton.setToggleState(boundState.loopEnabled, juce::dontSendNotification);
            updateButtonStyles();
            emitLoopletChanged();
        }
    };
    addAndMakeVisible(loopletDrawerButton);

    arrangeButton.setWantsKeyboardFocus(false);
    arrangeButton.setTooltip("Switch back to Arrange timeline view.");
    arrangeButton.onClick = [this]() {
        if (onOpenInArrangeClicked)
            onOpenInArrangeClicked();
    };
    addAndMakeVisible(arrangeButton);

    popOutButton.setWantsKeyboardFocus(false);
    popOutButton.setTooltip("Pop out Stem Studio into a floating window.");
    popOutButton.onClick = [this]() {
        const bool wantPopOut = !poppedOut;
        if (onPopOutToggled)
            onPopOutToggled(wantPopOut);
        else
            setPoppedOut(wantPopOut);
    };
    addAndMakeVisible(popOutButton);

    collapseButton.setWantsKeyboardFocus(false);
    collapseButton.setTooltip("Collapse or expand the Audio Stem Inspector dock.");
    collapseButton.onClick = [this]() {
        setCollapsed(!collapsed);
        if (onCollapsedToggled)
            onCollapsedToggled();
    };
    addAndMakeVisible(collapseButton);

    // Primary DSP rotary sliders
    configureRotarySlider(clipGainSlider, -24.0, 24.0, 0.1, 0.0, stemAccent,
                          SciTerms::tooltipFor("clipGainDb"));
    clipGainSlider.onDragStart = [this]() { clipGainDragging = true; };
    clipGainSlider.onValueChange = [this]() {
        if (isUpdatingControls)
            return;
        boundState.clipGainDb = static_cast<float>(clipGainSlider.getValue());
        refreshDynamicLabels();
        repaint();
        if (boundState.projectTrackIndex >= 0 && boundState.primaryClipId >= 0)
        {
            if (onClipGainLiveChanged)
                onClipGainLiveChanged(boundState.projectTrackIndex, boundState.primaryClipId, boundState.clipGainDb);
            if (!clipGainDragging && onClipGainCommitted)
                onClipGainCommitted(boundState.projectTrackIndex, boundState.primaryClipId, boundState.clipGainDb);
        }
    };
    clipGainSlider.onDragEnd = [this]() {
        clipGainDragging = false;
        if (isUpdatingControls)
            return;
        boundState.clipGainDb = static_cast<float>(clipGainSlider.getValue());
        if (onClipGainCommitted && boundState.projectTrackIndex >= 0 && boundState.primaryClipId >= 0)
            onClipGainCommitted(boundState.projectTrackIndex, boundState.primaryClipId, boundState.clipGainDb);
    };
    configureCaptionLabel(clipGainCaption, SciTerms::kStemGainDb.shortLabel, SciTerms::tooltipFor("clipGainDb"));
    configureValueLabel(clipGainValueLabel, "0.0 dB");

    normalizeButton.setWantsKeyboardFocus(false);
    normalizeButton.setTooltip(SciTerms::tooltipFor("autoNormalize16"));
    normalizeButton.getProperties().set("fontSize", 10.5);
    normalizeButton.setColour(juce::TextButton::buttonColourId, stemAccent.withAlpha(0.24f));
    normalizeButton.setColour(juce::TextButton::textColourOffId, AppColours::mpcAccentStrong);
    normalizeButton.onClick = [this]() {
        if (onAutoNormalizeClicked && boundState.projectTrackIndex >= 0 && boundState.primaryClipId >= 0)
            onAutoNormalizeClicked(boundState.projectTrackIndex, boundState.primaryClipId);
    };
    addAndMakeVisible(normalizeButton);

    configureRotarySlider(gainTrimSlider, -24.0, 24.0, 0.1, 0.0, stemAccent,
                          SciTerms::tooltipFor("gainTrimDb"));
    gainTrimSlider.onDragStart = [this]() { gainTrimDragging = true; };
    gainTrimSlider.onValueChange = [this]() {
        if (isUpdatingControls)
            return;
        boundState.gainTrimDb = static_cast<float>(gainTrimSlider.getValue());
        refreshDynamicLabels();
        if (boundState.projectTrackIndex >= 0)
        {
            if (onGainTrimLiveChanged)
                onGainTrimLiveChanged(boundState.projectTrackIndex, boundState.gainTrimDb);
            if (!gainTrimDragging && onGainTrimCommitted)
                onGainTrimCommitted(boundState.projectTrackIndex, boundState.gainTrimDb);
        }
    };
    gainTrimSlider.onDragEnd = [this]() {
        gainTrimDragging = false;
        if (isUpdatingControls)
            return;
        boundState.gainTrimDb = static_cast<float>(gainTrimSlider.getValue());
        if (onGainTrimCommitted && boundState.projectTrackIndex >= 0)
            onGainTrimCommitted(boundState.projectTrackIndex, boundState.gainTrimDb);
    };
    configureCaptionLabel(gainTrimCaption, SciTerms::kStemTrimDb.shortLabel, SciTerms::tooltipFor("gainTrimDb"));
    configureValueLabel(gainTrimValueLabel, "0.0 dB");

    configureRotarySlider(hpfSlider, 0.0, 2000.0, 1.0, 0.0, vcfAccent,
                          SciTerms::tooltipFor("hpfCutoffHz"));
    hpfSlider.setSkewFactorFromMidPoint(240.0);
    hpfSlider.onDragStart = [this]() { hpfDragging = true; };
    hpfSlider.onValueChange = [this]() {
        if (isUpdatingControls)
            return;
        boundState.hpfCutoffHz = currentEffectiveHpfHz();
        refreshDynamicLabels();
        if (boundState.projectTrackIndex >= 0)
        {
            if (onFilterCutoffsLiveChanged)
                onFilterCutoffsLiveChanged(boundState.projectTrackIndex, boundState.hpfCutoffHz, boundState.lpfCutoffHz);
            if (!hpfDragging && onFilterCutoffsCommitted)
                onFilterCutoffsCommitted(boundState.projectTrackIndex, boundState.hpfCutoffHz, boundState.lpfCutoffHz);
        }
    };
    hpfSlider.onDragEnd = [this]() {
        hpfDragging = false;
        if (isUpdatingControls)
            return;
        boundState.hpfCutoffHz = currentEffectiveHpfHz();
        if (onFilterCutoffsCommitted && boundState.projectTrackIndex >= 0)
            onFilterCutoffsCommitted(boundState.projectTrackIndex, boundState.hpfCutoffHz, boundState.lpfCutoffHz);
    };
    configureCaptionLabel(hpfCaption, SciTerms::kStemHpfFc.shortLabel, SciTerms::tooltipFor("hpfCutoffHz"));
    configureValueLabel(hpfValueLabel, "OFF");

    configureRotarySlider(lpfSlider, 400.0, 20000.0, 10.0, 20000.0, vcfAccent,
                          SciTerms::tooltipFor("lpfCutoffHz"));
    lpfSlider.setSkewFactorFromMidPoint(4000.0);
    lpfSlider.onDragStart = [this]() { lpfDragging = true; };
    lpfSlider.onValueChange = [this]() {
        if (isUpdatingControls)
            return;
        boundState.lpfCutoffHz = currentEffectiveLpfHz();
        refreshDynamicLabels();
        if (boundState.projectTrackIndex >= 0)
        {
            if (onFilterCutoffsLiveChanged)
                onFilterCutoffsLiveChanged(boundState.projectTrackIndex, boundState.hpfCutoffHz, boundState.lpfCutoffHz);
            if (!lpfDragging && onFilterCutoffsCommitted)
                onFilterCutoffsCommitted(boundState.projectTrackIndex, boundState.hpfCutoffHz, boundState.lpfCutoffHz);
        }
    };
    lpfSlider.onDragEnd = [this]() {
        lpfDragging = false;
        if (isUpdatingControls)
            return;
        boundState.lpfCutoffHz = currentEffectiveLpfHz();
        if (onFilterCutoffsCommitted && boundState.projectTrackIndex >= 0)
            onFilterCutoffsCommitted(boundState.projectTrackIndex, boundState.hpfCutoffHz, boundState.lpfCutoffHz);
    };
    configureCaptionLabel(lpfCaption, SciTerms::kStemLpfFc.shortLabel, SciTerms::tooltipFor("lpfCutoffHz"));
    configureValueLabel(lpfValueLabel, "OFF");

    configureRotarySlider(panSlider, -1.0, 1.0, 0.01, 0.0, AppColours::mpcAmber,
                          SciTerms::tooltipFor("pan"));
    panSlider.onValueChange = [this]() {
        if (isUpdatingControls)
            return;
        boundState.pan = static_cast<float>(panSlider.getValue());
        refreshDynamicLabels();
        if (onPanChanged && boundState.projectTrackIndex >= 0)
            onPanChanged(boundState.projectTrackIndex, boundState.pan);
    };
    configureCaptionLabel(panCaption, SciTerms::kStemPan.shortLabel, SciTerms::tooltipFor("pan"));
    configureValueLabel(panValueLabel, "C");

    // Collapsible Looplet bar controls
    loopToggleButton.setWantsKeyboardFocus(false);
    loopToggleButton.setClickingTogglesState(true);
    loopToggleButton.setTooltip(SciTerms::tooltipFor("clipLoopEnabled"));
    loopToggleButton.onClick = [this]() {
        if (isUpdatingControls)
            return;
        boundState.loopEnabled = loopToggleButton.getToggleState();
        updateButtonStyles();
        repaint();
        emitLoopletChanged();
    };
    addAndMakeVisible(loopToggleButton);

    reverseToggleButton.setWantsKeyboardFocus(false);
    reverseToggleButton.setClickingTogglesState(true);
    reverseToggleButton.setTooltip(SciTerms::tooltipFor("clipReverse"));
    reverseToggleButton.onClick = [this]() {
        if (isUpdatingControls)
            return;
        boundState.reverse = reverseToggleButton.getToggleState();
        updateButtonStyles();
        repaint();
        emitLoopletChanged();
    };
    addAndMakeVisible(reverseToggleButton);

    configureCaptionLabel(loopStartCaption, "START", "Loop region start position as percentage of clip length.");
    loopStartSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    loopStartSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 44, 18);
    loopStartSlider.setRange(0.0, 95.0, 1.0);
    loopStartSlider.setTextValueSuffix("%");
    loopStartSlider.setColour(juce::Slider::thumbColourId, stemAccent);
    loopStartSlider.setColour(juce::Slider::trackColourId, stemAccent.withAlpha(0.55f));
    loopStartSlider.setColour(juce::Slider::backgroundColourId, AppColours::mpcControlBg);
    loopStartSlider.setColour(juce::Slider::textBoxTextColourId, AppColours::textPrimary);
    loopStartSlider.setColour(juce::Slider::textBoxOutlineColourId, AppColours::borderSubtle);
    loopStartSlider.setTooltip("Loop region start point (% of clip).");
    loopStartSlider.onValueChange = [this]() {
        if (isUpdatingControls)
            return;
        float startF = static_cast<float>(loopStartSlider.getValue() * 0.01);
        float endF = juce::jmax(startF + 0.05f, boundState.loopEndFrac);
        endF = juce::jlimit(0.05f, 1.0f, endF);
        startF = juce::jmin(startF, endF - 0.05f);
        boundState.loopStartFrac = startF;
        boundState.loopEndFrac = endF;
        isUpdatingControls = true;
        loopEndSlider.setValue(static_cast<double>(endF) * 100.0, juce::dontSendNotification);
        isUpdatingControls = false;
        repaint();
        emitLoopletChanged();
    };
    addAndMakeVisible(loopStartSlider);

    configureCaptionLabel(loopEndCaption, "END", "Loop region end position as percentage of clip length.");
    loopEndSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    loopEndSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 44, 18);
    loopEndSlider.setRange(5.0, 100.0, 1.0);
    loopEndSlider.setTextValueSuffix("%");
    loopEndSlider.setColour(juce::Slider::thumbColourId, stemAccent);
    loopEndSlider.setColour(juce::Slider::trackColourId, stemAccent.withAlpha(0.55f));
    loopEndSlider.setColour(juce::Slider::backgroundColourId, AppColours::mpcControlBg);
    loopEndSlider.setColour(juce::Slider::textBoxTextColourId, AppColours::textPrimary);
    loopEndSlider.setColour(juce::Slider::textBoxOutlineColourId, AppColours::borderSubtle);
    loopEndSlider.setTooltip("Loop region end point (% of clip).");
    loopEndSlider.onValueChange = [this]() {
        if (isUpdatingControls)
            return;
        float endF = static_cast<float>(loopEndSlider.getValue() * 0.01);
        float startF = juce::jmin(boundState.loopStartFrac, endF - 0.05f);
        startF = juce::jlimit(0.0f, 0.95f, startF);
        endF = juce::jmax(endF, startF + 0.05f);
        boundState.loopStartFrac = startF;
        boundState.loopEndFrac = endF;
        isUpdatingControls = true;
        loopStartSlider.setValue(static_cast<double>(startF) * 100.0, juce::dontSendNotification);
        isUpdatingControls = false;
        repaint();
        emitLoopletChanged();
    };
    addAndMakeVisible(loopEndSlider);

    fadeInfoLabel.setFont(juce::Font(juce::FontOptions(10.0f)));
    fadeInfoLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    fadeInfoLabel.setJustificationType(juce::Justification::centredRight);
    fadeInfoLabel.setTooltip(SciTerms::tooltipFor("fadeInSeconds") + " / " + SciTerms::tooltipFor("fadeOutSeconds"));
    addAndMakeVisible(fadeInfoLabel);

    updateButtonStyles();
    refreshDynamicLabels();
}

//==============================================================================
void AudioStemInspector::bindToAudioTrack(const BoundStemState& state,
                                          std::shared_ptr<const juce::AudioBuffer<float>> decodedAudio,
                                          double sampleRate)
{
    boundState = state;
    boundState.clipGainDb   = juce::jlimit(-24.0f, 24.0f, boundState.clipGainDb);
    boundState.gainTrimDb   = juce::jlimit(-24.0f, 24.0f, boundState.gainTrimDb);
    boundState.hpfCutoffHz  = juce::jlimit(0.0f, 2000.0f, boundState.hpfCutoffHz);
    boundState.lpfCutoffHz  = juce::jlimit(400.0f, 20000.0f, boundState.lpfCutoffHz);
    boundState.pan          = juce::jlimit(-1.0f, 1.0f, boundState.pan);
    boundState.loopStartFrac = juce::jlimit(0.0f, 0.95f, boundState.loopStartFrac);
    boundState.loopEndFrac   = juce::jlimit(boundState.loopStartFrac + 0.05f, 1.0f, boundState.loopEndFrac);

    isUpdatingControls = true;
    clipGainSlider.setValue(boundState.clipGainDb, juce::dontSendNotification);
    gainTrimSlider.setValue(boundState.gainTrimDb, juce::dontSendNotification);
    hpfSlider.setValue(boundState.hpfCutoffHz, juce::dontSendNotification);
    lpfSlider.setValue(boundState.lpfCutoffHz, juce::dontSendNotification);
    panSlider.setValue(boundState.pan, juce::dontSendNotification);

    muteButton.setToggleState(boundState.muted, juce::dontSendNotification);
    soloButton.setToggleState(boundState.soloed, juce::dontSendNotification);
    phaseButton.setToggleState(boundState.phaseInvert, juce::dontSendNotification);
    loopToggleButton.setToggleState(boundState.loopEnabled, juce::dontSendNotification);
    reverseToggleButton.setToggleState(boundState.reverse, juce::dontSendNotification);
    loopStartSlider.setValue(static_cast<double>(boundState.loopStartFrac) * 100.0, juce::dontSendNotification);
    loopEndSlider.setValue(static_cast<double>(boundState.loopEndFrac) * 100.0, juce::dontSendNotification);

    const bool hasClip = (boundState.primaryClipId >= 0);
    clipGainSlider.setEnabled(hasClip);
    normalizeButton.setEnabled(hasClip);
    loopToggleButton.setEnabled(hasClip);
    reverseToggleButton.setEnabled(hasClip);
    loopStartSlider.setEnabled(hasClip);
    loopEndSlider.setEnabled(hasClip);

    isUpdatingControls = false;

    rebuildWaveformCache(decodedAudio.get(), sampleRate);
    updateButtonStyles();
    refreshDynamicLabels();
    repaint();
}

void AudioStemInspector::setLayoutMode(LayoutMode mode)
{
    if (layoutMode == mode)
        return;
    layoutMode = mode;
    if (layoutMode == LayoutMode::FullEditor)
        collapsed = false;
    updateButtonStyles();
    resized();
    repaint();
}

void AudioStemInspector::setCollapsed(bool shouldCollapse)
{
    if (layoutMode == LayoutMode::FullEditor || poppedOut)
        shouldCollapse = false;
    if (collapsed == shouldCollapse)
        return;
    collapsed = shouldCollapse;
    updateButtonStyles();
    resized();
    repaint();
}

void AudioStemInspector::setPoppedOut(bool shouldPopOut)
{
    if (poppedOut == shouldPopOut)
        return;
    poppedOut = shouldPopOut;
    if (poppedOut)
        collapsed = false;
    updateButtonStyles();
    resized();
    repaint();
}

void AudioStemInspector::setFxCount(int count)
{
    const int clamped = juce::jmax(0, count);
    if (boundState.fxCount == clamped)
        return;
    boundState.fxCount = clamped;
    refreshDynamicLabels();
    updateButtonStyles();
    repaint();
}

void AudioStemInspector::setLoopletExpanded(bool shouldExpand)
{
    if (loopletExpanded == shouldExpand)
        return;
    loopletExpanded = shouldExpand;
    updateButtonStyles();
    resized();
    repaint();
}

void AudioStemInspector::setAuditionActive(bool active)
{
    if (auditionActive == active)
        return;
    auditionActive = active;
    updateButtonStyles();
    repaint();
}

void AudioStemInspector::setLiveMeters(float peakL,
                                       float peakR,
                                       float rmsL,
                                       float rmsR,
                                       double playheadSec,
                                       double clipStartSec,
                                       double clipDurSec)
{
    livePeakL = juce::jlimit(0.0f, 4.0f, peakL);
    livePeakR = juce::jlimit(0.0f, 4.0f, peakR);
    liveRmsL  = juce::jlimit(0.0f, 4.0f, rmsL);
    liveRmsR  = juce::jlimit(0.0f, 4.0f, rmsR);
    livePlayheadSec = playheadSec;
    liveClipStartSec = clipStartSec;
    liveClipDurSec = clipDurSec;

    const float livePeakMax = juce::jmax(livePeakL, livePeakR);
    if (livePeakMax > 1.0e-5f)
        boundState.peakDbfs = juce::Decibels::gainToDecibels(livePeakMax, -120.0f);

    if (isShowing())
        repaint();
}

int AudioStemInspector::getPreferredHeight() const noexcept
{
    if (poppedOut)
        return 0;
    if (collapsed)
        return kCollapsedHeight;
    if (layoutMode == LayoutMode::FullEditor)
        return 280;
    return loopletExpanded ? kExpandedLoopletHeight : kCompactHeight;
}

juce::String AudioStemInspector::getBadgeText() const
{
    return boundState.isNeuralStem ? juce::String("STEM") : juce::String("AUD");
}

void AudioStemInspector::clickNormalizeForTest()
{
    if (normalizeButton.isEnabled() && normalizeButton.onClick)
        normalizeButton.onClick();
}

void AudioStemInspector::clickPopOutButtonForTest()
{
    if (popOutButton.isEnabled() && popOutButton.onClick)
        popOutButton.onClick();
}

void AudioStemInspector::clickAuditionButtonForTest()
{
    if (auditionButton.isEnabled() && auditionButton.onClick)
        auditionButton.onClick();
}

bool AudioStemInspector::keyPressed(const juce::KeyPress& key)
{
    if (dynamic_cast<juce::TextEditor*>(juce::Component::getCurrentlyFocusedComponent()) != nullptr)
        return false;

    if (key == juce::KeyPress::spaceKey)
    {
        const bool wantAudition = !auditionActive;
        setAuditionActive(wantAudition);
        if (onAuditionToggled)
            onAuditionToggled(boundState.projectTrackIndex, boundState.primaryClipId, wantAudition);
        return true;
    }

    if (key == juce::KeyPress::returnKey)
        return true;

    return false;
}

bool AudioStemInspector::areControlsLaidOut() const noexcept
{
    if (collapsed)
        return collapseButton.isVisible() && collapseButton.getWidth() > 0 && collapseButton.getHeight() > 0;

    const juce::Component* primaries[] = {
        &clipGainSlider,
        &normalizeButton,
        &gainTrimSlider,
        &hpfSlider,
        &lpfSlider,
        &panSlider
    };

    for (auto* c : primaries)
    {
        if (!c->isVisible() || c->getWidth() <= 0 || c->getHeight() <= 0)
            return false;
    }

    for (size_t i = 0; i < std::size(primaries); ++i)
    {
        const auto rA = primaries[i]->getBounds();
        for (size_t j = i + 1; j < std::size(primaries); ++j)
        {
            if (rA.intersects(primaries[j]->getBounds()))
                return false;
        }
    }

    const bool showLooplet = (layoutMode == LayoutMode::FullEditor) || loopletExpanded;
    if (showLooplet)
    {
        const juce::Component* loopControls[] = {
            &loopToggleButton, &reverseToggleButton, &loopStartSlider, &loopEndSlider
        };
        for (auto* c : loopControls)
        {
            if (!c->isVisible() || c->getWidth() <= 0 || c->getHeight() <= 0)
                return false;
        }
    }

    return true;
}

//==============================================================================
void AudioStemInspector::rebuildWaveformCache(const juce::AudioBuffer<float>* buffer, double sampleRate)
{
    wavePeaksL.clear();
    wavePeaksR.clear();
    cachedSampleRate = (sampleRate > 0.0) ? sampleRate : 44100.0;
    cachedAudioDurationSec = 0.0;

    if (buffer == nullptr || buffer->getNumSamples() <= 0 || buffer->getNumChannels() <= 0)
        return;

    const int numSamples = buffer->getNumSamples();
    const int numChannels = buffer->getNumChannels();
    cachedAudioDurationSec = static_cast<double>(numSamples) / cachedSampleRate;

    const int bins = juce::jmin(kWaveformBins, numSamples);
    wavePeaksL.assign(static_cast<size_t>(bins), 0.0f);
    wavePeaksR.assign(static_cast<size_t>(bins), 0.0f);

    const float* chL = buffer->getReadPointer(0);
    const float* chR = (numChannels > 1) ? buffer->getReadPointer(1) : chL;

    for (int b = 0; b < bins; ++b)
    {
        const int s0 = static_cast<int>((static_cast<int64_t>(b) * numSamples) / bins);
        const int s1 = juce::jmax(s0 + 1, static_cast<int>((static_cast<int64_t>(b + 1) * numSamples) / bins));
        float pL = 0.0f;
        float pR = 0.0f;
        for (int s = s0; s < s1 && s < numSamples; ++s)
        {
            pL = juce::jmax(pL, std::abs(chL[s]));
            pR = juce::jmax(pR, std::abs(chR[s]));
        }
        wavePeaksL[static_cast<size_t>(b)] = pL;
        wavePeaksR[static_cast<size_t>(b)] = pR;
    }
}

void AudioStemInspector::configureRotarySlider(juce::Slider& slider,
                                               double minVal,
                                               double maxVal,
                                               double interval,
                                               double defaultVal,
                                               juce::Colour accent,
                                               const juce::String& tooltip)
{
    slider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
    slider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    slider.setRange(minVal, maxVal, interval);
    slider.setDoubleClickReturnValue(true, defaultVal);
    slider.setValue(defaultVal, juce::dontSendNotification);
    slider.setColour(juce::Slider::rotarySliderFillColourId, accent);
    slider.setColour(juce::Slider::rotarySliderOutlineColourId, AppColours::mpcControlBorder);
    slider.setColour(juce::Slider::thumbColourId, AppColours::textPrimary);
    slider.setTooltip(tooltip);
    addAndMakeVisible(slider);
}

void AudioStemInspector::configureCaptionLabel(juce::Label& label,
                                               const juce::String& text,
                                               const juce::String& tooltip)
{
    label.setText(text, juce::dontSendNotification);
    label.setFont(juce::Font(juce::FontOptions(9.5f, juce::Font::bold)));
    label.setColour(juce::Label::textColourId, AppColours::textSecondary);
    label.setJustificationType(juce::Justification::centred);
    label.setTooltip(tooltip);
    addAndMakeVisible(label);
}

void AudioStemInspector::configureValueLabel(juce::Label& label, const juce::String& text)
{
    label.setText(text, juce::dontSendNotification);
    label.setFont(juce::Font(juce::FontOptions(9.5f)));
    label.setColour(juce::Label::textColourId, AppColours::textPrimary);
    label.setJustificationType(juce::Justification::centred);
    addAndMakeVisible(label);
}

float AudioStemInspector::currentEffectiveHpfHz() const noexcept
{
    const float raw = static_cast<float>(hpfSlider.getValue());
    return (raw < kMinHpfActiveHz) ? 0.0f : raw;
}

float AudioStemInspector::currentEffectiveLpfHz() const noexcept
{
    const float raw = static_cast<float>(lpfSlider.getValue());
    return (raw >= kMaxLpfBypassHz) ? 20000.0f : raw;
}

void AudioStemInspector::refreshDynamicLabels()
{
    clipGainValueLabel.setText(formatDb(boundState.clipGainDb), juce::dontSendNotification);
    gainTrimValueLabel.setText(formatDb(boundState.gainTrimDb), juce::dontSendNotification);
    hpfValueLabel.setText(formatHz(boundState.hpfCutoffHz, true), juce::dontSendNotification);
    lpfValueLabel.setText(formatHz(boundState.lpfCutoffHz, false), juce::dontSendNotification);
    panValueLabel.setText(formatPan(boundState.pan), juce::dontSendNotification);

    fxButton.setButtonText("FX (" + juce::String(juce::jmax(0, boundState.fxCount)) + ")");

    const int finMs  = static_cast<int>(std::round(juce::jmax(0.0f, boundState.fadeInSec) * 1000.0f));
    const int foutMs = static_cast<int>(std::round(juce::jmax(0.0f, boundState.fadeOutSec) * 1000.0f));
    fadeInfoLabel.setText("FIN " + juce::String(finMs) + "ms " + SciTerms::symMidDot()
                          + " FOUT " + juce::String(foutMs) + "ms",
                          juce::dontSendNotification);
}

void AudioStemInspector::updateButtonStyles()
{
    const auto stemAccent = SciTerms::accentColour(SciTerms::kStemGainDb);

    auditionButton.setButtonText(auditionActive ? "[] Stop" : "> Aud");
    auditionButton.setToggleState(auditionActive, juce::dontSendNotification);
    auditionButton.setColour(juce::TextButton::buttonColourId,
                             auditionActive ? AppColours::mpcAccent.withAlpha(0.92f)
                                            : AppColours::mpcAccent.withAlpha(0.18f));
    auditionButton.setColour(juce::TextButton::buttonOnColourId,
                             AppColours::mpcAccent.withAlpha(0.92f));
    auditionButton.setColour(juce::TextButton::textColourOffId,
                             auditionActive ? juce::Colours::black : AppColours::mpcAccentStrong);
    auditionButton.setColour(juce::TextButton::textColourOnId, juce::Colours::black);

    styleTogglePill(muteButton, boundState.muted,
                    AppColours::error.withAlpha(0.32f), AppColours::error.brighter(0.3f));
    styleTogglePill(soloButton, boundState.soloed,
                    AppColours::mpcAmber.withAlpha(0.30f), AppColours::mpcAmber);
    styleTogglePill(phaseButton, boundState.phaseInvert,
                    stemAccent.withAlpha(0.30f), AppColours::mpcAccentStrong);

    const bool hasFx = (boundState.fxCount > 0);
    styleTogglePill(fxButton, hasFx,
                    AppColours::primary.withAlpha(0.28f), AppColours::focusRing);

    const bool loopDrawerActive = (layoutMode == LayoutMode::CompactDock) ? loopletExpanded : boundState.loopEnabled;
    loopletDrawerButton.setToggleState(loopDrawerActive, juce::dontSendNotification);
    styleTogglePill(loopletDrawerButton, loopDrawerActive,
                    stemAccent.withAlpha(0.26f), AppColours::mpcAccentStrong);

    styleTogglePill(loopToggleButton, boundState.loopEnabled,
                    stemAccent.withAlpha(0.30f), AppColours::mpcAccentStrong);
    styleTogglePill(reverseToggleButton, boundState.reverse,
                    AppColours::mpcAmber.withAlpha(0.28f), AppColours::mpcAmber);

    arrangeButton.setColour(juce::TextButton::buttonColourId, AppColours::mpcControlRaised);
    arrangeButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);

    popOutButton.setButtonText(poppedOut ? "Dock" : "^");
    popOutButton.setTooltip(poppedOut
        ? "Dock Stem Studio back into the bottom inspector."
        : "Pop out Stem Studio into a floating window.");
    popOutButton.setColour(juce::TextButton::buttonColourId,
                           poppedOut ? AppColours::primary : AppColours::mpcControlRaised);
    popOutButton.setColour(juce::TextButton::textColourOffId,
                           poppedOut ? juce::Colours::white : AppColours::textPrimary);

    collapseButton.setButtonText(collapsed ? ">" : "v");
    collapseButton.setColour(juce::TextButton::buttonColourId, AppColours::mpcControlRaised);
    collapseButton.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
}

void AudioStemInspector::emitLoopletChanged()
{
    if (onLoopletChanged && boundState.projectTrackIndex >= 0 && boundState.primaryClipId >= 0)
    {
        onLoopletChanged(boundState.projectTrackIndex,
                         boundState.primaryClipId,
                         boundState.loopEnabled,
                         boundState.loopStartFrac,
                         boundState.loopEndFrac,
                         boundState.reverse);
    }
}

juce::String AudioStemInspector::formatDb(float db)
{
    if (std::abs(db) < 0.05f)
        return "0.0 dB";
    return (db > 0.0f ? "+" : "") + juce::String(db, 1) + " dB";
}

juce::String AudioStemInspector::formatHz(float hz, bool isHpf)
{
    if (isHpf && hz < kMinHpfActiveHz)
        return "OFF";
    if (!isHpf && hz >= kMaxLpfBypassHz)
        return "OFF";
    if (hz >= 1000.0f)
        return juce::String(hz / 1000.0f, 1) + " kHz";
    return juce::String(static_cast<int>(std::round(hz))) + " Hz";
}

juce::String AudioStemInspector::formatPan(float pan)
{
    const int pct = static_cast<int>(std::round(juce::jlimit(-1.0f, 1.0f, pan) * 100.0f));
    if (std::abs(pct) <= 2)
        return "C";
    return (pct < 0 ? "L" : "R") + juce::String(std::abs(pct));
}

//==============================================================================
void AudioStemInspector::paint(juce::Graphics& g)
{
    const auto bounds = getLocalBounds();
    g.fillAll(AppColours::surface);

    // Outer top accent rule + subtle studio border
    const auto accent = boundState.isNeuralStem
        ? SciTerms::accentColour(SciTerms::kStemGainDb)
        : AppColours::info;
    g.setColour(accent.withAlpha(0.65f));
    g.fillRect(bounds.getX(), bounds.getY(), bounds.getWidth(), 2);

    g.setColour(AppColours::border);
    g.drawRect(bounds, 1);

    paintHeader(g, headerBounds);

    if (collapsed)
        return;

    if (!waveformBounds.isEmpty())
        paintWaveformCanvas(g, waveformBounds);

    if (!meterBounds.isEmpty())
        paintLiveMeters(g, meterBounds);

    if (!loopletBarBounds.isEmpty())
    {
        g.setColour(AppColours::surfaceSunken.withAlpha(0.85f));
        g.fillRoundedRectangle(loopletBarBounds.toFloat(), 4.0f);
        g.setColour(AppColours::borderSubtle);
        g.drawRoundedRectangle(loopletBarBounds.toFloat().reduced(0.5f), 4.0f, 1.0f);
    }
}

void AudioStemInspector::paintHeader(juce::Graphics& g, juce::Rectangle<int> area) const
{
    if (area.isEmpty())
        return;

    g.setColour(AppColours::surfaceRaised);
    g.fillRect(area);
    g.setColour(AppColours::borderSubtle);
    g.drawHorizontalLine(area.getBottom() - 1,
                         static_cast<float>(area.getX()),
                         static_cast<float>(area.getRight()));

    // STEM / AUD pill
    const auto pillAccent = boundState.isNeuralStem
        ? SciTerms::accentColour(SciTerms::kStemGainDb)
        : AppColours::info;
    if (!badgeBounds.isEmpty())
    {
        g.setColour(pillAccent.withAlpha(0.22f));
        g.fillRoundedRectangle(badgeBounds.toFloat(), 4.0f);
        g.setColour(pillAccent.withAlpha(0.85f));
        g.drawRoundedRectangle(badgeBounds.toFloat().reduced(0.5f), 4.0f, 1.0f);
        g.setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::bold)));
        g.setColour(pillAccent.brighter(0.25f));
        g.drawText(getBadgeText(), badgeBounds, juce::Justification::centred, false);
    }

    // Track + Clip title
    if (!titleBounds.isEmpty())
    {
        juce::String label = boundState.trackName.isNotEmpty()
            ? boundState.trackName
            : juce::String("Audio Track");
        if (boundState.clipFileName.isNotEmpty())
            label << " " << SciTerms::symMidDot() << " " << boundState.clipFileName;

        g.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
        g.setColour(AppColours::textPrimary);
        g.drawText(label, titleBounds, juce::Justification::centredLeft, true);
    }

    // LUFS + Peak dBFS readout pill
    if (!loudnessReadoutBounds.isEmpty() && loudnessReadoutBounds.getWidth() >= 96)
    {
        const bool hotPeak = (boundState.peakDbfs > -0.5f);
        const bool quietStem = (boundState.approxLufs > -110.0f && boundState.approxLufs < -24.0f);

        juce::String lufsStr = (boundState.approxLufs > -110.0f)
            ? (juce::String(boundState.approxLufs, 1) + " LUFS")
            : juce::String("-- LUFS");
        juce::String pkStr = (boundState.peakDbfs > -110.0f)
            ? ("PK " + juce::String(boundState.peakDbfs, 1) + " dBFS")
            : juce::String("PK --");

        const juce::Colour textCol = hotPeak
            ? AppColours::error.brighter(0.2f)
            : (quietStem ? AppColours::warning : AppColours::textSecondary);

        g.setColour(AppColours::mpcControlBg);
        g.fillRoundedRectangle(loudnessReadoutBounds.toFloat(), 4.0f);
        g.setColour(hotPeak ? AppColours::error.withAlpha(0.7f) : AppColours::borderSubtle);
        g.drawRoundedRectangle(loudnessReadoutBounds.toFloat().reduced(0.5f), 4.0f, 1.0f);

        g.setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::bold)));
        g.setColour(textCol);
        g.drawText(lufsStr + "  " + pkStr,
                   loudnessReadoutBounds.reduced(6, 0),
                   juce::Justification::centred,
                   true);
    }
}

void AudioStemInspector::paintWaveformCanvas(juce::Graphics& g, juce::Rectangle<int> area) const
{
    g.setColour(AppColours::surfaceSunken);
    g.fillRoundedRectangle(area.toFloat(), 4.0f);
    g.setColour(AppColours::borderSubtle);
    g.drawRoundedRectangle(area.toFloat().reduced(0.5f), 4.0f, 1.0f);

    const auto inner = area.reduced(4, 3);
    if (inner.getWidth() <= 4 || inner.getHeight() <= 4)
        return;

    const float midY = inner.getCentreY() * 1.0f;
    g.setColour(AppColours::borderSubtle.withAlpha(0.55f));
    g.drawHorizontalLine(static_cast<int>(midY),
                         static_cast<float>(inner.getX()),
                         static_cast<float>(inner.getRight()));

    if (wavePeaksL.empty())
    {
        g.setFont(juce::Font(juce::FontOptions(10.5f)));
        g.setColour(AppColours::textDisabled);
        const juce::String placeholder = (boundState.primaryClipId < 0)
            ? "No audio clip on this track"
            : "Waveform preview ready";
        g.drawText(placeholder, inner, juce::Justification::centred, true);
        return;
    }

    const float gainLin = juce::Decibels::decibelsToGain(boundState.clipGainDb);
    const auto waveCol = boundState.isNeuralStem
        ? SciTerms::accentColour(SciTerms::kStemGainDb)
        : AppColours::primaryLight;

    const int bins = static_cast<int>(wavePeaksL.size());
    const float binW = static_cast<float>(inner.getWidth()) / static_cast<float>(bins);
    const float halfH = static_cast<float>(inner.getHeight()) * 0.46f;

    for (int i = 0; i < bins; ++i)
    {
        const int srcIdx = boundState.reverse ? (bins - 1 - i) : i;
        const float rawL = wavePeaksL[static_cast<size_t>(srcIdx)] * gainLin;
        const float rawR = wavePeaksR[static_cast<size_t>(srcIdx)] * gainLin;
        const bool clipped = (rawL > 0.99f || rawR > 0.99f);

        const float hL = juce::jmax(1.0f, juce::jlimit(0.0f, 1.0f, rawL) * halfH);
        const float hR = juce::jmax(1.0f, juce::jlimit(0.0f, 1.0f, rawR) * halfH);
        const float x = static_cast<float>(inner.getX()) + static_cast<float>(i) * binW;
        const float barW = juce::jmax(1.0f, binW - 0.35f);

        g.setColour(clipped ? AppColours::error.withAlpha(0.90f) : waveCol.withAlpha(0.82f));
        g.fillRect(x, midY - hL, barW, hL);
        g.setColour(clipped ? AppColours::error.withAlpha(0.75f) : waveCol.withAlpha(0.62f));
        g.fillRect(x, midY, barW, hR);
    }

    // Fade-in / fade-out overlays
    const double durSec = (liveClipDurSec > 0.0) ? liveClipDurSec : cachedAudioDurationSec;
    if (durSec > 0.01)
    {
        if (boundState.fadeInSec > 0.001f)
        {
            const float finFrac = juce::jlimit(0.0f, 0.5f, static_cast<float>(boundState.fadeInSec / durSec));
            const float finW = finFrac * static_cast<float>(inner.getWidth());
            juce::Path finPath;
            finPath.startNewSubPath(static_cast<float>(inner.getX()), static_cast<float>(inner.getY()));
            finPath.lineTo(static_cast<float>(inner.getX()) + finW, static_cast<float>(inner.getY()));
            finPath.lineTo(static_cast<float>(inner.getX()), static_cast<float>(inner.getBottom()));
            finPath.closeSubPath();
            g.setColour(AppColours::background.withAlpha(0.45f));
            g.fillPath(finPath);
        }
        if (boundState.fadeOutSec > 0.001f)
        {
            const float foutFrac = juce::jlimit(0.0f, 0.5f, static_cast<float>(boundState.fadeOutSec / durSec));
            const float foutW = foutFrac * static_cast<float>(inner.getWidth());
            juce::Path foutPath;
            foutPath.startNewSubPath(static_cast<float>(inner.getRight()), static_cast<float>(inner.getY()));
            foutPath.lineTo(static_cast<float>(inner.getRight()) - foutW, static_cast<float>(inner.getY()));
            foutPath.lineTo(static_cast<float>(inner.getRight()), static_cast<float>(inner.getBottom()));
            foutPath.closeSubPath();
            g.setColour(AppColours::background.withAlpha(0.45f));
            g.fillPath(foutPath);
        }
    }

    // Loop region shading + brackets
    if (boundState.loopEnabled)
    {
        const float lx0 = static_cast<float>(inner.getX()) + boundState.loopStartFrac * static_cast<float>(inner.getWidth());
        const float lx1 = static_cast<float>(inner.getX()) + boundState.loopEndFrac * static_cast<float>(inner.getWidth());
        const auto loopCol = SciTerms::accentColour(SciTerms::kStemLoop);
        g.setColour(loopCol.withAlpha(0.14f));
        g.fillRect(lx0, static_cast<float>(inner.getY()), juce::jmax(2.0f, lx1 - lx0), static_cast<float>(inner.getHeight()));
        g.setColour(loopCol.withAlpha(0.90f));
        g.drawVerticalLine(static_cast<int>(lx0), static_cast<float>(inner.getY()), static_cast<float>(inner.getBottom()));
        g.drawVerticalLine(static_cast<int>(lx1), static_cast<float>(inner.getY()), static_cast<float>(inner.getBottom()));
    }

    // Live playhead line
    if (livePlayheadSec >= liveClipStartSec && liveClipDurSec > 0.001)
    {
        const double frac = (livePlayheadSec - liveClipStartSec) / liveClipDurSec;
        if (frac >= 0.0 && frac <= 1.0)
        {
            const int px = inner.getX() + static_cast<int>(std::round(frac * static_cast<double>(inner.getWidth())));
            g.setColour(AppColours::playhead.withAlpha(0.92f));
            g.drawVerticalLine(px, static_cast<float>(inner.getY()), static_cast<float>(inner.getBottom()));
        }
    }
}

void AudioStemInspector::paintLiveMeters(juce::Graphics& g, juce::Rectangle<int> area) const
{
    g.setColour(AppColours::mpcControlBg);
    g.fillRoundedRectangle(area.toFloat(), 3.0f);
    g.setColour(AppColours::borderSubtle);
    g.drawRoundedRectangle(area.toFloat().reduced(0.5f), 3.0f, 1.0f);

    auto inner = area.reduced(3, 3);
    if (inner.getWidth() < 4 || inner.getHeight() < 8)
        return;

    const int gap = 2;
    const int barW = juce::jmax(2, (inner.getWidth() - gap) / 2);
    auto leftBar = inner.removeFromLeft(barW);
    inner.removeFromLeft(gap);
    auto rightBar = inner.removeFromLeft(barW);

    auto drawChannelBar = [&g](juce::Rectangle<int> r, float rmsLin, float peakLin) {
        const float rmsNorm = linearToMeterNorm(rmsLin);
        const float peakNorm = linearToMeterNorm(peakLin);
        const int rmsH = static_cast<int>(std::round(rmsNorm * static_cast<float>(r.getHeight())));
        const int peakY = r.getBottom() - static_cast<int>(std::round(peakNorm * static_cast<float>(r.getHeight())));

        const bool clipping = (peakLin >= 0.944f); // > -0.5 dBFS
        const juce::Colour rmsCol = clipping
            ? AppColours::error
            : (peakLin >= 0.707f ? AppColours::warning : AppColours::mpcAccent);

        if (rmsH > 0)
        {
            g.setColour(rmsCol.withAlpha(0.85f));
            g.fillRect(r.getX(), r.getBottom() - rmsH, r.getWidth(), rmsH);
        }
        if (peakNorm > 0.01f)
        {
            g.setColour(clipping ? AppColours::error.brighter(0.25f) : AppColours::textPrimary);
            g.fillRect(r.getX(), juce::jlimit(r.getY(), r.getBottom() - 2, peakY), r.getWidth(), 2);
        }
    };

    drawChannelBar(leftBar, liveRmsL, livePeakL);
    drawChannelBar(rightBar, liveRmsR, livePeakR);
}

//==============================================================================
void AudioStemInspector::resized()
{
    auto area = getLocalBounds().reduced(1);
    area.removeFromTop(2); // top accent rule

    const int headerH = (layoutMode == LayoutMode::FullEditor) ? 30 : 25;
    headerBounds = area.removeFromTop(headerH);

    // Layout header controls cleanly without overlap
    auto hdr = headerBounds.reduced(6, 3);
    badgeBounds = hdr.removeFromLeft(44);
    hdr.removeFromLeft(6);

    const bool fullMode = (layoutMode == LayoutMode::FullEditor);

    // Right-side header pills
    const bool showCollapse = (!fullMode && !poppedOut);
    const bool showArrange = (fullMode && !poppedOut);
    collapseButton.setVisible(showCollapse);
    arrangeButton.setVisible(showArrange);
    popOutButton.setVisible(true);

    if (poppedOut)
    {
        collapseButton.setBounds({});
        arrangeButton.setBounds({});
        popOutButton.setBounds(hdr.removeFromRight(44));
        hdr.removeFromRight(4);
    }
    else if (!fullMode)
    {
        arrangeButton.setBounds({});
        collapseButton.setBounds(hdr.removeFromRight(22));
        hdr.removeFromRight(3);
        popOutButton.setBounds(hdr.removeFromRight(22));
        hdr.removeFromRight(4);
    }
    else
    {
        collapseButton.setBounds({});
        arrangeButton.setBounds(hdr.removeFromRight(66));
        hdr.removeFromRight(3);
        popOutButton.setBounds(hdr.removeFromRight(22));
        hdr.removeFromRight(4);
    }

    loopletDrawerButton.setVisible(true);
    loopletDrawerButton.setBounds(hdr.removeFromRight(44));
    hdr.removeFromRight(4);

    fxButton.setVisible(true);
    fxButton.setBounds(hdr.removeFromRight(52));
    hdr.removeFromRight(4);

    phaseButton.setVisible(true);
    phaseButton.setBounds(hdr.removeFromRight(24));
    hdr.removeFromRight(3);

    soloButton.setVisible(true);
    soloButton.setBounds(hdr.removeFromRight(22));
    hdr.removeFromRight(3);

    muteButton.setVisible(true);
    muteButton.setBounds(hdr.removeFromRight(22));
    hdr.removeFromRight(4);

    // Prominent standalone solo-loop Audition toggle (> Aud / [] Stop)
    {
        auto audFont = getLookAndFeel().getTextButtonFont(auditionButton, hdr.getHeight());
        if (auditionButton.getProperties().contains("fontSize"))
        {
            const float customSize = static_cast<float>(auditionButton.getProperties().getWithDefault("fontSize", 0.0));
            if (customSize > 4.0f)
                audFont = audFont.withHeight(customSize);
        }
        const int stopW = juce::GlyphArrangement::getStringWidthInt(audFont, "[] Stop") + 14;
        const int playW = juce::GlyphArrangement::getStringWidthInt(audFont, "> Aud") + 14;
        const int audW = juce::jmax(60, juce::jmax(stopW, playW));
        if (hdr.getWidth() >= audW)
        {
            auditionButton.setVisible(true);
            auditionButton.setBounds(hdr.removeFromRight(audW));
            if (hdr.getWidth() >= 6)
                hdr.removeFromRight(6);
        }
        else
        {
            auditionButton.setVisible(false);
            auditionButton.setBounds({});
        }
    }

    // Loudness readout sits between title and M/S pills when space permits
    if (hdr.getWidth() >= 260)
    {
        loudnessReadoutBounds = hdr.removeFromRight(170);
        hdr.removeFromRight(6);
    }
    else if (hdr.getWidth() >= 180)
    {
        loudnessReadoutBounds = hdr.removeFromRight(120);
        hdr.removeFromRight(6);
    }
    else
    {
        loudnessReadoutBounds = {};
    }
    titleBounds = hdr;

    const bool showBody = !collapsed;
    const bool showLooplet = showBody && (fullMode || loopletExpanded);

    clipGainSlider.setVisible(showBody);
    clipGainCaption.setVisible(showBody);
    clipGainValueLabel.setVisible(showBody);
    normalizeButton.setVisible(showBody);
    gainTrimSlider.setVisible(showBody);
    gainTrimCaption.setVisible(showBody);
    gainTrimValueLabel.setVisible(showBody);
    hpfSlider.setVisible(showBody);
    hpfCaption.setVisible(showBody);
    hpfValueLabel.setVisible(showBody);
    lpfSlider.setVisible(showBody);
    lpfCaption.setVisible(showBody);
    lpfValueLabel.setVisible(showBody);
    panSlider.setVisible(showBody);
    panCaption.setVisible(showBody);
    panValueLabel.setVisible(showBody);

    loopToggleButton.setVisible(showLooplet);
    reverseToggleButton.setVisible(showLooplet);
    loopStartCaption.setVisible(showLooplet);
    loopStartSlider.setVisible(showLooplet);
    loopEndCaption.setVisible(showLooplet);
    loopEndSlider.setVisible(showLooplet);
    fadeInfoLabel.setVisible(showLooplet);

    if (!showBody)
    {
        waveformBounds = {};
        meterBounds = {};
        loopletBarBounds = {};
        return;
    }

    auto body = area.reduced(6, 4);

    // Helper to lay out a 5-knob + NORM button DSP strip inside a target rectangle
    auto layoutKnobRack = [this](juce::Rectangle<int> rackArea) {
        const int totalW = rackArea.getWidth();
        const int gap = 4;
        const int btnH = juce::jmin(26, juce::jmax(18, rackArea.getHeight() - 12));

        auto normFont = getLookAndFeel().getTextButtonFont(normalizeButton, btnH);
        if (normalizeButton.getProperties().contains("fontSize"))
        {
            const float customSize = static_cast<float>(normalizeButton.getProperties().getWithDefault("fontSize", 0.0));
            if (customSize > 4.0f)
                normFont = normFont.withHeight(customSize);
        }

        const int fullNormW = juce::jmax(76, juce::GlyphArrangement::getStringWidthInt(normFont, "NORM -16") + 16);
        const int shortNormW = juce::jmax(50, juce::GlyphArrangement::getStringWidthInt(normFont, "NORM") + 14);
        const bool fitsFullNorm = (totalW - fullNormW - gap * 5) >= (5 * 40);
        const juce::String desiredLabel = fitsFullNorm ? juce::String("NORM -16") : juce::String("NORM");
        if (normalizeButton.getButtonText() != desiredLabel)
            normalizeButton.setButtonText(desiredLabel);

        const int minNormW = fitsFullNorm ? fullNormW : shortNormW;
        const int maxNormW = juce::jmax(minNormW, juce::jmin(108, totalW / 4));
        const int normW = juce::jlimit(minNormW, maxNormW, juce::jmax(minNormW, totalW / 6));
        const int knobsAvailW = juce::jmax(5, totalW - normW - gap * 5);
        const int cellW = juce::jmax(1, knobsAvailW / 5);

        auto placeKnobCell = [](juce::Rectangle<int> cell,
                                juce::Label& caption,
                                juce::Slider& slider,
                                juce::Label& valueLbl) {
            const int capH = 13;
            const int valH = 13;
            caption.setBounds(cell.removeFromTop(capH));
            valueLbl.setBounds(cell.removeFromBottom(valH));
            slider.setBounds(cell.reduced(1, 0));
        };

        auto c0 = rackArea.removeFromLeft(cellW);
        placeKnobCell(c0, clipGainCaption, clipGainSlider, clipGainValueLabel);
        rackArea.removeFromLeft(gap);

        auto normCell = rackArea.removeFromLeft(normW);
        normalizeButton.setBounds(normCell.withSizeKeepingCentre(normCell.getWidth(), btnH));
        rackArea.removeFromLeft(gap);

        auto c1 = rackArea.removeFromLeft(cellW);
        placeKnobCell(c1, gainTrimCaption, gainTrimSlider, gainTrimValueLabel);
        rackArea.removeFromLeft(gap);

        auto c2 = rackArea.removeFromLeft(cellW);
        placeKnobCell(c2, hpfCaption, hpfSlider, hpfValueLabel);
        rackArea.removeFromLeft(gap);

        auto c3 = rackArea.removeFromLeft(cellW);
        placeKnobCell(c3, lpfCaption, lpfSlider, lpfValueLabel);
        rackArea.removeFromLeft(gap);

        auto c4 = rackArea.removeFromLeft(juce::jmin(cellW, rackArea.getWidth()));
        placeKnobCell(c4, panCaption, panSlider, panValueLabel);
    };

    auto layoutLoopletBar = [this](juce::Rectangle<int> barArea) {
        loopletBarBounds = barArea;
        auto inner = barArea.reduced(6, 4);
        const int btnH = juce::jmin(24, inner.getHeight());

        loopToggleButton.setBounds(inner.removeFromLeft(52).withSizeKeepingCentre(52, btnH));
        inner.removeFromLeft(6);
        reverseToggleButton.setBounds(inner.removeFromLeft(44).withSizeKeepingCentre(44, btnH));
        inner.removeFromLeft(10);

        if (inner.getWidth() >= 340)
        {
            fadeInfoLabel.setVisible(true);
            fadeInfoLabel.setBounds(inner.removeFromRight(128));
            inner.removeFromRight(6);
        }
        else
        {
            fadeInfoLabel.setVisible(false);
        }

        const int pairW = juce::jmax(90, (inner.getWidth() - 10) / 2);
        auto startArea = inner.removeFromLeft(pairW);
        loopStartCaption.setBounds(startArea.removeFromLeft(38));
        loopStartSlider.setBounds(startArea);

        inner.removeFromLeft(10);
        auto endArea = inner;
        loopEndCaption.setBounds(endArea.removeFromLeft(30));
        loopEndSlider.setBounds(endArea);
    };

    if (fullMode)
    {
        // FullEditor mode (Tab 1 Piano Roll audio/stem workspace & StemStudioPopOutContent):
        // Large top waveform + live meters, middle DSP control strip, bottom Looplet bar.
        const int availH = body.getHeight();
        const int loopletH = (availH >= 190) ? 38 : juce::jmax(28, availH / 5);
        const int controlsH = (availH >= 190) ? 92 : juce::jmax(64, availH * 42 / 100);
        const int rowGap = (availH >= 190) ? 6 : 4;
        auto loopletRow = body.removeFromBottom(loopletH);
        body.removeFromBottom(rowGap);
        auto controlsRow = body.removeFromBottom(controlsH);
        body.removeFromBottom(rowGap);

        meterBounds = body.removeFromRight(22);
        body.removeFromRight(6);
        waveformBounds = body;

        layoutKnobRack(controlsRow);
        layoutLoopletBar(loopletRow);
    }
    else
    {
        // CompactDock mode (Tab 0 Arrange bottom dock):
        // Optional bottom Looplet strip when expanded; main row has Waveform + Meter on left
        // and 5 scientific DSP knobs + NORM -16 on right.
        if (showLooplet)
        {
            const int loopletH = juce::jmin(56, juce::jmax(32, body.getHeight() / 3));
            auto loopletRow = body.removeFromBottom(loopletH);
            body.removeFromBottom(4);
            layoutLoopletBar(loopletRow);
        }
        else
        {
            loopletBarBounds = {};
        }

        const int totalW = body.getWidth();
        const int minControlsW = 340;
        const int meterW = 16;

        if (totalW >= minControlsW + 110)
        {
            const int waveW = juce::jlimit(96, 360, totalW - juce::jlimit(minControlsW, 470, totalW * 58 / 100) - meterW - 12);
            waveformBounds = body.removeFromLeft(waveW);
            body.removeFromLeft(4);
            meterBounds = body.removeFromLeft(meterW);
            body.removeFromLeft(8);
            layoutKnobRack(body);
        }
        else
        {
            // Very narrow fallback: prioritize DSP controls with zero overlap
            waveformBounds = {};
            meterBounds = body.removeFromLeft(14);
            body.removeFromLeft(6);
            layoutKnobRack(body);
        }
    }
}

} // namespace UI
