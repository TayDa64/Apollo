/*
  ==============================================================================

    ApolloSynthInspector.cpp

    Implementation of UI::ApolloSynthInspector - Unified Built-in Synth
    Configurator strip with:
      - 1-click Built-in Engine Switcher Pill Bar (Basic / Analog / FM-Tine /
        Pluck / Drums / Ensemble, collapsing to Engine ComboBox < 620 px)
      - Upgraded Basic Synth Mode (8 scientific controls with 1-drag = 1-Undo)
      - Compact Studio Macro Mode (8 macros, A/B compare, AI baseline ticks,
        user preset persistence, Dual Live Visualizer pop-out)
      - Deep Parameter View (engine-adapted OSC/VCF/ENV/LFO/OP/STR/FORM tabs
        and Live-13-inspired 6-category Drum Synth tuner + Audition)

    Pure ASCII source (MSVC-safe).

  ==============================================================================
*/

#include "ApolloSynthInspector.h"
#include "Theme/ColourScheme.h"
#include "Theme/LayoutConstants.h"
#include "Theme/ScientificNomenclature.h"

#include <algorithm>
#include <cmath>

namespace UI
{

namespace
{
constexpr int kBuiltInPresetBaseId = 1000;
constexpr int kUserPresetBaseId = 2000;
constexpr float kModifiedEpsilon = 0.005f;

constexpr const char* kEnginePillNames[ApolloSynthInspector::kNumEngines] = {
    "Basic", "Analog", "FM-Tine", "Pluck", "Drums", "Ensemble"
};

constexpr const char* kEnginePillTooltips[ApolloSynthInspector::kNumEngines] = {
    "Switch track to Basic Synthesizer (Waveform, ADSR, Low-Pass Filter, LFO)",
    "Switch track to Apollo Analog (Dual-Osc Virtual Analog + 24 dB Ladder Filter)",
    "Switch track to FM-Tine (4-Op Phase-Modulation Rhodes / Electric Piano)",
    "Switch track to Pluck (Karplus-Strong Physical Waveguide Guitar / Pluck)",
    "Switch track to Drums (Live-13 Physical / Analog GM Drum Kit Synthesizer)",
    "Switch track to Ensemble (Parallel Formant Strings, Choir & Brass)"
};

constexpr const char* kBasicParamKeys[ApolloSynthInspector::kNumBasicParams] = {
    "defaultSynthAttack",
    "defaultSynthDecay",
    "defaultSynthSustain",
    "defaultSynthRelease",
    "defaultSynthCutoff",
    "defaultSynthLfoRate",
    "defaultSynthLfoDepth"
};

constexpr float kBasicParamDefaults[ApolloSynthInspector::kNumBasicParams] = {
    0.001f, 0.15f, 0.80f, 0.20f, 16000.0f, 5.0f, 0.0f
};

constexpr const char* kDrumCategoryLabels[ApolloSynthInspector::kNumDrumCategories] = {
    "KICK", "SNARE", "CLAP", "HAT", "TOM", "CYM"
};

constexpr const char* kDrumCategoryTooltips[ApolloSynthInspector::kNumDrumCategories] = {
    "Tune & shape Kick Drum voices (GM MIDI 35/36)",
    "Tune & shape Snare Drum voices (GM MIDI 38/40)",
    "Tune & shape Hand Clap voices (GM MIDI 39)",
    "Tune & shape Hi-Hat voices with choke group (GM MIDI 42/44/46)",
    "Tune & shape Tom voices (GM MIDI 41/43/45/47/48/50)",
    "Tune & shape Cymbal & Percussion voices (GM MIDI 37, 49-82)"
};

constexpr int kDrumCategoryAuditionNotes[ApolloSynthInspector::kNumDrumCategories] = {
    36, 38, 39, 42, 45, 49
};

juce::String toLowerKey(const juce::String& key)
{
    return key.trim().toLowerCase();
}

void styleCompactControlButton(juce::TextButton& btn, const juce::String& tooltip)
{
    btn.setWantsKeyboardFocus(false);
    btn.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    btn.setColour(juce::TextButton::buttonOnColourId, AppColours::primary);
    btn.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    btn.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
    btn.setTooltip(tooltip);
}

void styleDarkComboBox(juce::ComboBox& box)
{
    box.setColour(juce::ComboBox::backgroundColourId, AppColours::mpcControlBg);
    box.setColour(juce::ComboBox::textColourId, AppColours::textPrimary);
    box.setColour(juce::ComboBox::outlineColourId, AppColours::mpcControlBorder);
    box.setColour(juce::ComboBox::focusedOutlineColourId, AppColours::mpcAccentStrong);
    box.setColour(juce::ComboBox::arrowColourId, AppColours::mpcAccentStrong);
}

juce::StringArray makeOscWaveChoices()
{
    return juce::StringArray { "SIN", "TRI", "SAW", "PLS" };
}

juce::StringArray makeFilterModeChoices()
{
    return juce::StringArray { "LP24", "LP12", "BP12", "HP12" };
}

juce::StringArray makeDrumModelChoices()
{
    return juce::StringArray { "Preset", "Analog", "Acoustic", "FM" };
}
} // namespace

//==============================================================================
ApolloSynthInspector::ApolloSynthInspector()
{
    setWantsKeyboardFocus(true);

    builtInPresets = mmg::ApolloAnalogSynth::getAllBuiltInPresets();
    loadUserPresets();

    for (int i = 0; i < kNumDrumCategories; ++i)
    {
        drumCategories[(size_t)i] = DrumCategoryUiState {};
        drumCategories[(size_t)i].category = i;
    }

    // 1-Click Engine Switcher Pills (Header Left, >= 620 px)
    for (int i = 0; i < kNumEngines; ++i)
    {
        auto& btn = enginePillButtons[(size_t)i];
        btn.setButtonText(kEnginePillNames[i]);
        styleCompactControlButton(btn, kEnginePillTooltips[i]);
        btn.onClick = [this, i]() { handleEngineSwitchByIndex(i); };
        addAndMakeVisible(btn);
    }

    // Compact Engine Switcher ComboBox (Header Left, < 620 px)
    styleDarkComboBox(engineCombo);
    for (int i = 0; i < kNumEngines; ++i)
        engineCombo.addItem(kEnginePillNames[i], i + 1);
    engineCombo.setSelectedId(2, juce::dontSendNotification); // Analog default
    engineCombo.setTooltip("Switch built-in synthesizer engine for this track");
    engineCombo.onChange = [this]()
    {
        if (isUpdatingControls)
            return;
        const int sel = engineCombo.getSelectedId();
        if (sel >= 1 && sel <= kNumEngines)
            handleEngineSwitchByIndex(sel - 1);
    };
    engineCombo.setVisible(false);
    addChildComponent(engineCombo);

    // Preset selector ComboBox
    presetCombo.setTextWhenNothingSelected("Select Synth Preset...");
    styleDarkComboBox(presetCombo);
    presetCombo.setTooltip("Select a built-in Apollo Studio Synth preset or saved User Preset");
    presetCombo.onChange = [this]() { onPresetComboChanged(); };
    addAndMakeVisible(presetCombo);

    // Preset step buttons
    styleCompactControlButton(prevPresetButton, "Previous Synth Preset");
    prevPresetButton.onClick = [this]() { stepPreset(-1); };
    addAndMakeVisible(prevPresetButton);

    styleCompactControlButton(nextPresetButton, "Next Synth Preset");
    nextPresetButton.onClick = [this]() { stepPreset(1); };
    addAndMakeVisible(nextPresetButton);

    styleCompactControlButton(pageToggleButton, "Switch Macro Knob Page (1-4 / 5-8)");
    pageToggleButton.onClick = [this]() { toggleKnobPage(); };
    pageToggleButton.setVisible(false);
    addChildComponent(pageToggleButton);

    // Standalone Synth Audition controls (Aud = tap or press-and-hold; Hold = latched sustained chord/note)
    styleCompactControlButton(auditionButton,
                              "Audition this track's live synth engine while tweaking controls");
    auditionButton.setWantsKeyboardFocus(false);
    auditionButton.onStateChange = [this]()
    {
        const auto st = auditionButton.getState();
        if (st == juce::Button::buttonDown)
        {
            if (!auditionMouseDown)
            {
                auditionMouseDown = true;
                suppressNextAuditionClick = true;
                auditionMouseDownMs = juce::Time::getMillisecondCounterHiRes();
                ++auditionReleaseToken;
                if (auditionHolding)
                    setAuditionHolding(false);
                if (onSynthAuditionTriggered)
                {
                    onSynthAuditionTriggered(boundTrackIndex,
                                             getCurrentAuditionMidiNote(),
                                             shouldAuditionUseChordMode(false),
                                             true);
                }
            }
        }
        else if (auditionMouseDown)
        {
            auditionMouseDown = false;
            if (st == juce::Button::buttonNormal)
            {
                suppressNextAuditionClick = false;
            }
            else
            {
                juce::Component::SafePointer<ApolloSynthInspector> safeThis(this);
                juce::MessageManager::callAsync([safeThis]()
                {
                    if (safeThis != nullptr && !safeThis->auditionMouseDown)
                        safeThis->suppressNextAuditionClick = false;
                });
            }
            const double heldMs = juce::Time::getMillisecondCounterHiRes() - auditionMouseDownMs;
            if (heldMs >= 220.0)
            {
                if (!auditionHolding && onSynthAuditionStopped)
                    onSynthAuditionStopped(boundTrackIndex);
            }
            else
            {
                const uint32_t tok = ++auditionReleaseToken;
                const int targetTrack = boundTrackIndex;
                const int remainMs = juce::jlimit(60, 350, static_cast<int>(std::round(350.0 - heldMs)));
                juce::Component::SafePointer<ApolloSynthInspector> safeThis(this);
                juce::Timer::callAfterDelay(remainMs, [safeThis, tok, targetTrack]()
                {
                    if (safeThis == nullptr)
                        return;
                    if (safeThis->auditionReleaseToken == tok
                        && !safeThis->auditionHolding
                        && !safeThis->auditionMouseDown)
                    {
                        if (safeThis->onSynthAuditionStopped)
                            safeThis->onSynthAuditionStopped(targetTrack);
                    }
                });
            }
        }
    };
    auditionButton.onClick = [this]()
    {
        if (suppressNextAuditionClick)
        {
            suppressNextAuditionClick = false;
            return;
        }
        ++auditionReleaseToken;
        if (auditionHolding)
            setAuditionHolding(false);
        if (onSynthAuditionTriggered)
        {
            onSynthAuditionTriggered(boundTrackIndex,
                                     getCurrentAuditionMidiNote(),
                                     shouldAuditionUseChordMode(false),
                                     false);
        }
    };
    addAndMakeVisible(auditionButton);

    styleCompactControlButton(holdButton,
                              "Latch a sustained audition chord/note ON while tweaking synth controls (Space)");
    holdButton.setWantsKeyboardFocus(false);
    holdButton.onClick = [this]()
    {
        if (isUpdatingControls)
            return;
        ++auditionReleaseToken;
        const bool wantHold = !auditionHolding;
        setAuditionHolding(wantHold);
        if (wantHold)
        {
            if (onSynthAuditionTriggered)
            {
                onSynthAuditionTriggered(boundTrackIndex,
                                         getCurrentAuditionMidiNote(),
                                         shouldAuditionUseChordMode(true),
                                         true);
            }
        }
        else
        {
            if (onSynthAuditionStopped)
                onSynthAuditionStopped(boundTrackIndex);
        }
    };
    addAndMakeVisible(holdButton);

    // [Macro | Deep] View Toggle Button
    styleCompactControlButton(deepToggleButton,
                              "Toggle Deep Synth Parameter Editor (OSC, VCF, ENV, LFO, Drum Kit)");
    deepToggleButton.setClickingTogglesState(true);
    deepToggleButton.setColour(juce::TextButton::buttonOnColourId, juce::Colour(SciTerms::Accents::kVcf));
    deepToggleButton.setColour(juce::TextButton::textColourOnId, juce::Colours::black);
    deepToggleButton.onClick = [this]()
    {
        if (isUpdatingControls)
            return;
        setDeepViewActive(deepToggleButton.getToggleState());
    };
    addAndMakeVisible(deepToggleButton);

    styleCompactControlButton(compareButton, "Compare Current (A) vs Preset Default (B)");
    compareButton.setClickingTogglesState(true);
    compareButton.setColour(juce::TextButton::buttonOnColourId, AppColours::mpcAmber.withAlpha(0.85f));
    compareButton.setColour(juce::TextButton::textColourOnId, juce::Colours::black);
    compareButton.onClick = [this]() { onCompareToggled(); };
    addAndMakeVisible(compareButton);

    styleCompactControlButton(resetButton, "Reset Synth Parameters to Defaults");
    resetButton.onClick = [this]() { onResetClicked(); };
    addAndMakeVisible(resetButton);

    styleCompactControlButton(saveButton, "Save Current Macros as User Preset");
    saveButton.onClick = [this]() { showSavePresetDialog(); };
    addAndMakeVisible(saveButton);

    styleCompactControlButton(popOutButton, "Pop Out Studio Synth Controls");
    popOutButton.onClick = [this]()
    {
        const bool desiredPopOut = !poppedOut;
        if (onPopOutToggled)
            onPopOutToggled(desiredPopOut);
        else
            setPoppedOut(desiredPopOut);
    };
    addAndMakeVisible(popOutButton);

    styleCompactControlButton(designerButton, "Open Grand Instrument Designer (Hybrid Multi-Layer Patch Workbench)");
    designerButton.setColour(juce::TextButton::textColourOffId, juce::Colour(0xFF5AD2C5));
    designerButton.onClick = [this]()
    {
        if (onOpenInstrumentDesignerRequested)
            onOpenInstrumentDesignerRequested();
    };
    addAndMakeVisible(designerButton);

    styleCompactControlButton(collapseButton, "Collapse / Expand Studio Synth Controls");
    collapseButton.onClick = [this]()
    {
        const bool nextCollapsed = !collapsed;
        setCollapsed(nextCollapsed);
        if (onCollapseToggled)
            onCollapseToggled(nextCollapsed);
    };
    addAndMakeVisible(collapseButton);

    // 8 rotary macro knobs + labels (Studio Macro Mode)
    for (int i = 0; i < kNumMacros; ++i)
    {
        auto& slider = macroSliders[(size_t)i];
        slider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        slider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        slider.setRange(0.0, 1.0, 0.005);
        slider.setValue(0.5, juce::dontSendNotification);
        slider.setDoubleClickReturnValue(true, 0.5);
        slider.setPopupDisplayEnabled(true, false, this);
        slider.setNumDecimalPlacesToDisplay(2);
        slider.setColour(juce::Slider::rotarySliderOutlineColourId, AppColours::mpcControlBorder);
        slider.setColour(juce::Slider::thumbColourId, AppColours::textPrimary);

        slider.onDragStart = [this, i]()
        {
            sliderDragging[(size_t)i] = true;
            if (compareModeB)
            {
                compareModeB = false;
                compareButton.setToggleState(false, juce::dontSendNotification);
            }
        };

        slider.onValueChange = [this, i]()
        {
            if (isUpdatingControls)
                return;

            const juce::String prevBadge = getMacroSourceBadgeText();
            const float val = juce::jlimit(0.0f, 1.0f, static_cast<float>(macroSliders[(size_t)i].getValue()));
            currentMacros[(size_t)i] = val;
            recomputeModifiedFlag();

            if (getMacroSourceBadgeText() != prevBadge)
            {
                resized();
                repaint();
            }
            else if (visualizerVisible && !envFilterBounds.isEmpty())
            {
                repaint(envFilterBounds);
            }

            if (onMacroLiveChanged)
                onMacroLiveChanged(i, val);

            // Non-drag changes (double-click reset, wheel, or programmatic setValue)
            // commit immediately as a single undoable step.
            if (!sliderDragging[(size_t)i])
            {
                if (onMacroGestureCommitted)
                    onMacroGestureCommitted(i, val);
            }
        };

        slider.onDragEnd = [this, i]()
        {
            if (!sliderDragging[(size_t)i])
                return;
            sliderDragging[(size_t)i] = false;

            const float val = juce::jlimit(0.0f, 1.0f, static_cast<float>(macroSliders[(size_t)i].getValue()));
            currentMacros[(size_t)i] = val;
            recomputeModifiedFlag();

            if (onMacroGestureCommitted)
                onMacroGestureCommitted(i, val);
        };

        addAndMakeVisible(slider);

        auto& label = macroLabels[(size_t)i];
        label.setFont(juce::Font(juce::FontOptions(Layout::fontSizeXS)));
        label.setColour(juce::Label::textColourId, AppColours::textSecondary);
        label.setJustificationType(juce::Justification::centred);
        label.setInterceptsMouseClicks(false, false);
        addAndMakeVisible(label);
    }

    // Basic Mode Controls (WAVE + 7 scientific rotary sliders)
    styleDarkComboBox(basicWaveCombo);
    basicWaveCombo.addItem("SIN", 1);
    basicWaveCombo.addItem("TRI", 2);
    basicWaveCombo.addItem("SAW", 3);
    basicWaveCombo.addItem("PLS", 4);
    basicWaveCombo.setSelectedId(1, juce::dontSendNotification);
    basicWaveCombo.setTooltip(SciTerms::kSynthWave.tooltip);
    basicWaveCombo.onChange = [this]()
    {
        if (isUpdatingControls)
            return;
        const int wf = juce::jlimit(1, 4, basicWaveCombo.getSelectedId());
        basicWaveformId = wf;
        if (onBasicWaveformChanged)
            onBasicWaveformChanged(boundTrackIndex, wf);
    };
    basicWaveCombo.setVisible(false);
    addChildComponent(basicWaveCombo);

    basicWaveLabel.setText(SciTerms::displayLabel(SciTerms::kSynthWave), juce::dontSendNotification);
    basicWaveLabel.setFont(juce::Font(juce::FontOptions(Layout::fontSizeXS)));
    basicWaveLabel.setColour(juce::Label::textColourId, SciTerms::accentColour(SciTerms::kSynthWave).withAlpha(0.90f));
    basicWaveLabel.setJustificationType(juce::Justification::centred);
    basicWaveLabel.setInterceptsMouseClicks(false, false);
    basicWaveLabel.setTooltip(SciTerms::kSynthWave.tooltip);
    basicWaveLabel.setVisible(false);
    addChildComponent(basicWaveLabel);

    struct BasicControlDef
    {
        const SciTerms::ControlSpec* spec;
        double minVal;
        double maxVal;
        double step;
        double skewMid;
        double defVal;
        const char* suffix;
        int decimals;
    };

    const BasicControlDef kBasicDefs[kNumBasicParams] = {
        { &SciTerms::kSynthEnvA,   0.001, 2.0,     0.001, 0.15,   0.001,   " s",  3 },
        { &SciTerms::kSynthEnvD,   0.005, 4.0,     0.005, 0.30,   0.15,    " s",  3 },
        { &SciTerms::kSynthEnvS,   0.0,   1.0,     0.005, 0.0,    0.80,    "",    2 },
        { &SciTerms::kSynthEnvR,   0.01,  5.0,     0.005, 0.40,   0.20,    " s",  3 },
        { &SciTerms::kSynthFc,     50.0,  20000.0, 1.0,   1500.0, 16000.0, " Hz", 0 },
        { &SciTerms::kSynthLfoHz,  0.0,   20.0,    0.05,  4.0,    5.0,     " Hz", 2 },
        { &SciTerms::kSynthModPct, 0.0,   1.0,     0.005, 0.0,    0.0,     "",    2 }
    };

    for (int i = 0; i < kNumBasicParams; ++i)
    {
        const auto& def = kBasicDefs[i];
        const juce::Colour accentCol = SciTerms::accentColour(*def.spec);

        auto& slider = basicSliders[(size_t)i];
        slider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        slider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        slider.setRange(def.minVal, def.maxVal, def.step);
        if (def.skewMid > 0.0)
            slider.setSkewFactorFromMidPoint(def.skewMid);
        slider.setValue(def.defVal, juce::dontSendNotification);
        slider.setDoubleClickReturnValue(true, def.defVal);
        slider.setPopupDisplayEnabled(true, false, this);
        slider.setNumDecimalPlacesToDisplay(def.decimals);
        slider.setTextValueSuffix(def.suffix);
        slider.setColour(juce::Slider::rotarySliderOutlineColourId, AppColours::mpcControlBorder);
        slider.setColour(juce::Slider::rotarySliderFillColourId, accentCol);
        slider.setColour(juce::Slider::thumbColourId, AppColours::textPrimary);
        slider.setTooltip(def.spec->tooltip);

        slider.onDragStart = [this, i]()
        {
            basicSliderDragging[(size_t)i] = true;
        };

        slider.onValueChange = [this, i]()
        {
            if (isUpdatingControls)
                return;

            const float val = static_cast<float>(basicSliders[(size_t)i].getValue());
            basicParamValues[(size_t)i] = val;

            if (visualizerVisible && !envFilterBounds.isEmpty())
                repaint(envFilterBounds);

            const juce::String key(kBasicParamKeys[i]);
            if (onBasicParamLiveChanged)
                onBasicParamLiveChanged(boundTrackIndex, key, val);

            if (!basicSliderDragging[(size_t)i])
            {
                if (onBasicParamCommitted)
                    onBasicParamCommitted(boundTrackIndex, key, val);
            }
        };

        slider.onDragEnd = [this, i]()
        {
            if (!basicSliderDragging[(size_t)i])
                return;
            basicSliderDragging[(size_t)i] = false;

            const float val = static_cast<float>(basicSliders[(size_t)i].getValue());
            basicParamValues[(size_t)i] = val;
            const juce::String key(kBasicParamKeys[i]);
            if (onBasicParamCommitted)
                onBasicParamCommitted(boundTrackIndex, key, val);
        };

        slider.setVisible(false);
        addChildComponent(slider);

        auto& label = basicLabels[(size_t)i];
        label.setText(SciTerms::displayLabel(*def.spec), juce::dontSendNotification);
        label.setFont(juce::Font(juce::FontOptions(Layout::fontSizeXS)));
        label.setColour(juce::Label::textColourId, accentCol.withAlpha(0.88f));
        label.setJustificationType(juce::Justification::centred);
        label.setInterceptsMouseClicks(false, false);
        label.setTooltip(def.spec->tooltip);
        label.setVisible(false);
        addChildComponent(label);
    }

    // Deep Mode Sub-Tab Pills
    for (int i = 0; i < kMaxDeepSubTabs; ++i)
    {
        auto& btn = deepSubTabButtons[(size_t)i];
        styleCompactControlButton(btn, "Select deep parameter group");
        btn.onClick = [this, i]()
        {
            if (currentEngineType == mmg::SynthEngineType::PhysicalDrumKit)
            {
                activeDrumCategory = juce::jlimit(0, kNumDrumCategories - 1, i);
                activeDeepSubTab = activeDrumCategory;
            }
            else
            {
                activeDeepSubTab = i;
            }
            rebuildDeepSubTabsAndSlots();
            resized();
            repaint();
        };
        btn.setVisible(false);
        addChildComponent(btn);
    }

    // Drum Audition Button
    styleCompactControlButton(drumAuditionButton,
                              "Audition the selected Drum Synth category voice immediately");
    drumAuditionButton.setColour(juce::TextButton::buttonColourId,
                                 AppColours::categoryDrums.withAlpha(0.28f));
    drumAuditionButton.setColour(juce::TextButton::textColourOffId,
                                 AppColours::categoryDrums.brighter(0.35f));
    drumAuditionButton.onClick = [this]()
    {
        if (onDrumCategoryAuditionClicked)
            onDrumCategoryAuditionClicked(boundTrackIndex,
                                          getAuditionMidiNoteForDrumCategory(activeDrumCategory));
    };
    drumAuditionButton.setVisible(false);
    addChildComponent(drumAuditionButton);

    // Reusable Deep Slot Widgets (up to kMaxDeepSlots)
    for (int i = 0; i < kMaxDeepSlots; ++i)
    {
        auto& slot = deepSlots[(size_t)i];
        slot.slider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
        slot.slider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
        slot.slider.setPopupDisplayEnabled(true, false, this);
        slot.slider.setColour(juce::Slider::rotarySliderOutlineColourId, AppColours::mpcControlBorder);
        slot.slider.setColour(juce::Slider::thumbColourId, AppColours::textPrimary);
        slot.slider.onDragStart = [this, i]()
        {
            deepSlots[(size_t)i].dragging = true;
        };
        slot.slider.onValueChange = [this, i]()
        {
            if (isUpdatingControls)
                return;
            handleDeepSlotLiveChange(i);
            if (!deepSlots[(size_t)i].dragging)
                handleDeepSlotCommitted(i);
        };
        slot.slider.onDragEnd = [this, i]()
        {
            if (!deepSlots[(size_t)i].dragging)
                return;
            deepSlots[(size_t)i].dragging = false;
            handleDeepSlotCommitted(i);
        };
        slot.slider.setVisible(false);
        addChildComponent(slot.slider);

        styleDarkComboBox(slot.combo);
        slot.combo.onChange = [this, i]()
        {
            if (isUpdatingControls)
                return;
            handleDeepSlotLiveChange(i);
            handleDeepSlotCommitted(i);
        };
        slot.combo.setVisible(false);
        addChildComponent(slot.combo);

        styleCompactControlButton(slot.toggle, "Toggle parameter state");
        slot.toggle.setClickingTogglesState(true);
        slot.toggle.onClick = [this, i]()
        {
            if (isUpdatingControls)
                return;
            handleDeepSlotLiveChange(i);
            handleDeepSlotCommitted(i);
        };
        slot.toggle.setVisible(false);
        addChildComponent(slot.toggle);

        slot.label.setFont(juce::Font(juce::FontOptions(Layout::fontSizeXS)));
        slot.label.setColour(juce::Label::textColourId, AppColours::textSecondary);
        slot.label.setJustificationType(juce::Justification::centred);
        slot.label.setInterceptsMouseClicks(false, false);
        slot.label.setVisible(false);
        addChildComponent(slot.label);
    }

    rebuildPresetCombo();
    updateMacroLabelsAndTheme();
    updateEngineSwitcherTheme();
    updateAuditionButtonStyles();
    rebuildDeepSubTabsAndSlots();
}

ApolloSynthInspector::~ApolloSynthInspector()
{
    stopTimer();
}

//==============================================================================
void ApolloSynthInspector::bindToTrack(int trackIndex,
                                       const juce::String& trackName,
                                       const juce::String& presetId,
                                       const std::array<float, kNumMacros>& newCurrentMacros,
                                       const std::array<float, kNumMacros>& newDefaultMacros,
                                       bool isModifiedFlag)
{
    const int prevHeight = getPreferredHeight();
    const int prevTrackIndex = boundTrackIndex;
    const bool trackChanged = (boundTrackIndex != trackIndex);
    const bool modeChanged = basicMode;
    const auto prevEngine = currentEngineType;

    if (trackChanged && auditionHolding)
    {
        setAuditionHolding(false);
        if (onSynthAuditionStopped && prevTrackIndex >= 0)
            onSynthAuditionStopped(prevTrackIndex);
    }

    basicMode = false;
    boundTrackIndex = trackIndex;
    boundTrackName = trackName;
    boundPresetId = presetId;
    currentEngineType = mmg::ApolloAnalogSynth::getEngineTypeForPreset(presetId);

    if (trackChanged || prevEngine != currentEngineType)
    {
        activeDeepSubTab = 0;
        activeDrumCategory = 0;
    }

    if (trackChanged)
    {
        aiBaselineMacros.reset();
        macroSourceTag.clear();
        deepParamValues.clear();
        for (int i = 0; i < kNumDrumCategories; ++i)
        {
            drumCategories[(size_t)i] = DrumCategoryUiState {};
            drumCategories[(size_t)i].category = i;
        }
    }

    for (int i = 0; i < kNumMacros; ++i)
    {
        const float defVal = std::isfinite(newDefaultMacros[(size_t)i])
            ? juce::jlimit(0.0f, 1.0f, newDefaultMacros[(size_t)i])
            : 0.5f;
        const float curVal = std::isfinite(newCurrentMacros[(size_t)i])
            ? juce::jlimit(0.0f, 1.0f, newCurrentMacros[(size_t)i])
            : defVal;
        defaultMacros[(size_t)i] = defVal;
        currentMacros[(size_t)i] = curVal;
        savedAMacros[(size_t)i] = curVal;
        sliderDragging[(size_t)i] = false;
    }

    compareModeB = false;
    macrosModified = isModifiedFlag;
    if (!macrosModified)
        recomputeModifiedFlag();

    {
        const juce::ScopedValueSetter<bool> updateGuard(isUpdatingControls, true);
        compareButton.setToggleState(false, juce::dontSendNotification);
        deepToggleButton.setToggleState(deepViewActive, juce::dontSendNotification);

        for (int i = 0; i < kNumMacros; ++i)
        {
            macroSliders[(size_t)i].setDoubleClickReturnValue(true, static_cast<double>(defaultMacros[(size_t)i]));
            macroSliders[(size_t)i].setValue(static_cast<double>(currentMacros[(size_t)i]), juce::dontSendNotification);
        }

        // Match built-in preset in ComboBox
        int matchedComboId = 0;
        for (int i = 0; i < static_cast<int>(builtInPresets.size()); ++i)
        {
            if (builtInPresets[(size_t)i].id.equalsIgnoreCase(boundPresetId))
            {
                matchedComboId = kBuiltInPresetBaseId + i;
                break;
            }
        }
        if (matchedComboId > 0)
            presetCombo.setSelectedId(matchedComboId, juce::dontSendNotification);
        else
            presetCombo.setSelectedId(0, juce::dontSendNotification);
    }

    updateMacroLabelsAndTheme();
    updateEngineSwitcherTheme();
    updateAuditionButtonStyles();
    rebuildDeepSubTabsAndSlots();

    if (trackChanged || modeChanged || prevEngine != currentEngineType)
        resized();

    if (getPreferredHeight() != prevHeight && onPreferredHeightChanged)
        onPreferredHeightChanged();

    repaint();
}

void ApolloSynthInspector::bindToBasicSynthTrack(int trackIndex,
                                                 const juce::String& trackName,
                                                 int waveformId,
                                                 float attackSec,
                                                 float decaySec,
                                                 float sustainLevel,
                                                 float releaseSec,
                                                 float cutoffHz,
                                                 float lfoRateHz,
                                                 float lfoDepth)
{
    const int prevHeight = getPreferredHeight();
    const int prevTrackIndex = boundTrackIndex;
    const bool trackChanged = (boundTrackIndex != trackIndex);

    if (trackChanged && auditionHolding)
    {
        setAuditionHolding(false);
        if (onSynthAuditionStopped && prevTrackIndex >= 0)
            onSynthAuditionStopped(prevTrackIndex);
    }

    basicMode = true;
    deepViewActive = false;
    boundTrackIndex = trackIndex;
    boundTrackName = trackName;
    boundPresetId = "default_sine";

    if (trackChanged)
    {
        aiBaselineMacros.reset();
        macroSourceTag.clear();
    }

    basicWaveformId = juce::jlimit(1, 4, waveformId <= 0 ? 1 : waveformId);
    basicParamValues[0] = std::isfinite(attackSec)    ? juce::jlimit(0.001f, 2.0f, attackSec)       : kBasicParamDefaults[0];
    basicParamValues[1] = std::isfinite(decaySec)     ? juce::jlimit(0.005f, 4.0f, decaySec)        : kBasicParamDefaults[1];
    basicParamValues[2] = std::isfinite(sustainLevel) ? juce::jlimit(0.0f, 1.0f, sustainLevel)      : kBasicParamDefaults[2];
    basicParamValues[3] = std::isfinite(releaseSec)   ? juce::jlimit(0.01f, 5.0f, releaseSec)       : kBasicParamDefaults[3];
    basicParamValues[4] = std::isfinite(cutoffHz)     ? juce::jlimit(50.0f, 20000.0f, cutoffHz)     : kBasicParamDefaults[4];
    basicParamValues[5] = std::isfinite(lfoRateHz)    ? juce::jlimit(0.0f, 20.0f, lfoRateHz)        : kBasicParamDefaults[5];
    basicParamValues[6] = std::isfinite(lfoDepth)     ? juce::jlimit(0.0f, 1.0f, lfoDepth)          : kBasicParamDefaults[6];
    basicSliderDragging.fill(false);

    {
        const juce::ScopedValueSetter<bool> updateGuard(isUpdatingControls, true);
        deepToggleButton.setToggleState(false, juce::dontSendNotification);
        basicWaveCombo.setSelectedId(basicWaveformId, juce::dontSendNotification);
        for (int i = 0; i < kNumBasicParams; ++i)
            basicSliders[(size_t)i].setValue(static_cast<double>(basicParamValues[(size_t)i]), juce::dontSendNotification);
    }

    updateEngineSwitcherTheme();
    updateAuditionButtonStyles();
    resized();

    if (getPreferredHeight() != prevHeight && onPreferredHeightChanged)
        onPreferredHeightChanged();

    repaint();
}

void ApolloSynthInspector::setDeepViewActive(bool active)
{
    const bool desired = basicMode ? false : active;
    if (deepViewActive == desired)
    {
        const juce::ScopedValueSetter<bool> updateGuard(isUpdatingControls, true);
        deepToggleButton.setToggleState(deepViewActive, juce::dontSendNotification);
        return;
    }

    const int prevHeight = getPreferredHeight();
    deepViewActive = desired;

    {
        const juce::ScopedValueSetter<bool> updateGuard(isUpdatingControls, true);
        deepToggleButton.setToggleState(deepViewActive, juce::dontSendNotification);
    }

    if (deepViewActive)
        rebuildDeepSubTabsAndSlots();

    resized();
    repaint();

    if (getPreferredHeight() != prevHeight && onPreferredHeightChanged)
        onPreferredHeightChanged();
}

void ApolloSynthInspector::setDeepParamValues(const std::unordered_map<std::string, float>& values)
{
    for (const auto& kv : values)
    {
        if (std::isfinite(kv.second))
        {
            const std::string lower = toLowerKey(juce::String(kv.first)).toStdString();
            deepParamValues[lower] = kv.second;
        }
    }

    syncDeepSlotValuesFromState();
    repaint();
}

float ApolloSynthInspector::getDeepParamValue(const juce::String& paramKey, float fallback) const
{
    const std::string lower = toLowerKey(paramKey).toStdString();
    const auto it = deepParamValues.find(lower);
    if (it != deepParamValues.end())
        return it->second;
    return fallback;
}

void ApolloSynthInspector::setDrumCategoryValues(int catIndex,
                                                 int model,
                                                 float tuneSemi,
                                                 float decayScale,
                                                 float snapAmt,
                                                 float toneOffset,
                                                 float levelDb,
                                                 float pan)
{
    if (catIndex < 0 || catIndex >= kNumDrumCategories)
        return;

    auto& cat = drumCategories[(size_t)catIndex];
    cat.category = catIndex;
    cat.model = juce::jlimit(-1, 2, model);
    cat.tuneSemi = std::isfinite(tuneSemi) ? juce::jlimit(-12.0f, 12.0f, tuneSemi) : 0.0f;
    cat.decayScale = std::isfinite(decayScale) ? juce::jlimit(0.25f, 4.0f, decayScale) : 1.0f;
    cat.snapAmt = std::isfinite(snapAmt) ? (snapAmt < 0.0f ? -1.0f : juce::jlimit(0.0f, 1.0f, snapAmt)) : -1.0f;
    cat.toneOffset = std::isfinite(toneOffset) ? juce::jlimit(-1.0f, 1.0f, toneOffset) : 0.0f;
    cat.levelDb = std::isfinite(levelDb) ? juce::jlimit(-12.0f, 6.0f, levelDb) : 0.0f;
    cat.pan = std::isfinite(pan) ? (pan > 1.5f ? 2.0f : juce::jlimit(-1.0f, 1.0f, pan)) : 2.0f;

    if (currentEngineType == mmg::SynthEngineType::PhysicalDrumKit
        && activeDrumCategory == catIndex)
    {
        syncDeepSlotValuesFromState();
    }
    repaint();
}

ApolloSynthInspector::DrumCategoryUiState ApolloSynthInspector::getDrumCategoryValues(int catIndex) const noexcept
{
    if (catIndex < 0 || catIndex >= kNumDrumCategories)
        return {};
    return drumCategories[(size_t)catIndex];
}

void ApolloSynthInspector::setCollapsed(bool shouldCollapse)
{
    if (poppedOut)
    {
        if (collapsed)
        {
            collapsed = false;
            resized();
            repaint();
        }
        return;
    }

    if (collapsed == shouldCollapse)
        return;

    const int prevHeight = getPreferredHeight();
    collapsed = shouldCollapse;
    collapseButton.setButtonText(collapsed ? ">" : "v");
    resized();
    repaint();

    if (getPreferredHeight() != prevHeight && onPreferredHeightChanged)
        onPreferredHeightChanged();
}

void ApolloSynthInspector::setPoppedOut(bool shouldPopOut)
{
    if (poppedOut == shouldPopOut)
    {
        updateVisualizerTimerState();
        return;
    }

    const int prevHeight = getPreferredHeight();
    poppedOut = shouldPopOut;
    if (poppedOut)
    {
        collapsed = false;
        collapseButton.setVisible(false);
        popOutButton.setButtonText("Dock");
        popOutButton.setTooltip("Dock Studio Synth Controls back into panel");
    }
    else
    {
        collapseButton.setVisible(true);
        collapseButton.setButtonText(collapsed ? ">" : "v");
        popOutButton.setButtonText("^");
        popOutButton.setTooltip("Pop Out Studio Synth Controls");
    }

    popOutButton.setColour(juce::TextButton::buttonColourId,
                           poppedOut ? AppColours::primary : AppColours::surfaceAlt);
    popOutButton.setColour(juce::TextButton::textColourOffId,
                           poppedOut ? juce::Colours::white : AppColours::textPrimary);
    resized();
    updateVisualizerTimerState();
    repaint();

    if (getPreferredHeight() != prevHeight && onPreferredHeightChanged)
        onPreferredHeightChanged();
}

void ApolloSynthInspector::setAuditionHolding(bool holding)
{
    if (auditionHolding == holding)
        return;
    auditionHolding = holding;
    updateAuditionButtonStyles();
    repaint();
}

void ApolloSynthInspector::setScopeSampleProvider(std::function<bool(float*, int)> provider)
{
    scopeSampleProvider = std::move(provider);
    if (!scopeSampleProvider)
    {
        scopeSamples.fill(0.0f);
        scopeDisplayGain = 1.0f;
        scopeWasSilent = true;
    }
    else
    {
        refreshScopeSamples();
    }

    if (visualizerVisible && !scopeBounds.isEmpty())
        repaint(scopeBounds);
}

void ApolloSynthInspector::setLiveMixActiveProvider(std::function<bool()> provider)
{
    liveMixActiveProvider = std::move(provider);
    if (visualizerVisible && !scopeBounds.isEmpty())
        repaint(scopeBounds);
}

bool ApolloSynthInspector::isLiveMixActiveForScope() const
{
    return liveMixActiveProvider ? liveMixActiveProvider() : true;
}

juce::String ApolloSynthInspector::getScopeStatusPillText() const
{
    return isLiveMixActiveForScope() ? juce::String()
                                     : juce::String("Live Scope active in Live Mix mode");
}

void ApolloSynthInspector::setAiBaselineMacros(const std::optional<std::array<float, 8>>& baseline,
                                               const juce::String& macroSource)
{
    if (baseline.has_value())
    {
        std::array<float, kNumMacros> clamped {};
        for (int i = 0; i < kNumMacros; ++i)
        {
            const float v = (*baseline)[static_cast<size_t>(i)];
            clamped[static_cast<size_t>(i)] = std::isfinite(v) ? juce::jlimit(0.0f, 1.0f, v) : 0.5f;
        }
        aiBaselineMacros = clamped;
    }
    else
    {
        aiBaselineMacros.reset();
    }

    macroSourceTag = macroSource.trim().toLowerCase();
    resized();
    repaint();
}

bool ApolloSynthInspector::hasDivergedFromAiBaseline() const noexcept
{
    if (!aiBaselineMacros.has_value())
        return false;

    const auto& active = compareModeB ? defaultMacros : currentMacros;
    for (int i = 0; i < kNumMacros; ++i)
    {
        if (std::abs(active[static_cast<size_t>(i)] - (*aiBaselineMacros)[static_cast<size_t>(i)]) > kModifiedEpsilon)
            return true;
    }
    return false;
}

juce::String ApolloSynthInspector::getMacroSourceBadgeText() const
{
    if (basicMode || !aiBaselineMacros.has_value())
        return {};

    if (macroSourceTag == "ai+user")
        return "AI+User";

    if (macroSourceTag == "ai" || macroSourceTag.isEmpty())
        return hasDivergedFromAiBaseline() ? "AI+User" : "AI";

    return {};
}

bool ApolloSynthInspector::areAllMacroSlidersLaidOut() const noexcept
{
    const auto localBounds = getLocalBounds();
    if (localBounds.isEmpty())
        return false;

    for (int i = 0; i < kNumMacros; ++i)
    {
        const auto& slider = macroSliders[static_cast<size_t>(i)];
        if (!slider.isVisible())
            return false;
        const auto sb = slider.getBounds();
        if (sb.getWidth() <= 0 || sb.getHeight() <= 0)
            return false;
        if (!localBounds.contains(sb))
            return false;
    }
    return true;
}

int ApolloSynthInspector::getPreferredHeight() const noexcept
{
    if (poppedOut)
        return 0;
    if (collapsed)
        return kCollapsedHeight;
    return (deepViewActive && !basicMode) ? kDeepExpandedHeight : kExpandedHeight;
}

juce::String ApolloSynthInspector::getEngineBadgeText() const
{
    if (basicMode)
        return "Basic";
    return mmg::ApolloAnalogSynth::getEngineDisplayName(currentEngineType);
}

juce::String ApolloSynthInspector::getMacroLabelText(int macroIndex) const
{
    if (macroIndex < 0 || macroIndex >= kNumMacros)
        return {};
    return macroLabels[(size_t)macroIndex].getText();
}

juce::Slider* ApolloSynthInspector::getMacroSlider(int macroIndex)
{
    if (macroIndex < 0 || macroIndex >= kNumMacros)
        return nullptr;
    return &macroSliders[(size_t)macroIndex];
}

//==============================================================================
// Headless Test Helpers
//==============================================================================

void ApolloSynthInspector::clickEnginePillForTest(const juce::String& engineName)
{
    const juce::String target = engineName.trim().toLowerCase();
    int idx = -1;
    if (target == "basic" || target == "default" || target == "default_sine")
        idx = 0;
    else if (target == "analog" || target == "va" || target == "virtualanalog")
        idx = 1;
    else if (target == "fm-tine" || target == "fm" || target == "tine" || target == "fmelectricpiano")
        idx = 2;
    else if (target == "pluck" || target == "waveguide" || target == "waveguidepluck")
        idx = 3;
    else if (target == "drums" || target == "drum" || target == "physicaldrumkit")
        idx = 4;
    else if (target == "ensemble" || target == "formant" || target == "formantensemble")
        idx = 5;

    if (idx >= 0)
        handleEngineSwitchByIndex(idx);
}

void ApolloSynthInspector::setDeepViewActiveForTest(bool active)
{
    setDeepViewActive(active);
}

void ApolloSynthInspector::setDeepParamForTest(const juce::String& paramKey, float value, bool commit)
{
    const juce::String cleanKey = paramKey.trim();
    if (cleanKey.isEmpty() || !std::isfinite(value))
        return;

    const std::string lower = toLowerKey(cleanKey).toStdString();
    deepParamValues[lower] = value;

    // Sync any currently displayed slot matching this key
    syncDeepSlotValuesFromState();

    if (onDeepParamLiveChanged)
        onDeepParamLiveChanged(boundTrackIndex, cleanKey, value);
    if (commit && onDeepParamCommitted)
        onDeepParamCommitted(boundTrackIndex, cleanKey, value);

    repaint();
}

void ApolloSynthInspector::setActiveDeepSubTabForTest(int subTabIndex)
{
    if (currentEngineType == mmg::SynthEngineType::PhysicalDrumKit)
    {
        activeDrumCategory = juce::jlimit(0, kNumDrumCategories - 1, subTabIndex);
        activeDeepSubTab = activeDrumCategory;
    }
    else
    {
        activeDeepSubTab = juce::jmax(0, subTabIndex);
    }
    rebuildDeepSubTabsAndSlots();
    resized();
    repaint();
}

bool ApolloSynthInspector::hasZeroOverlappingDeepControls() const noexcept
{
    const auto localBounds = getLocalBounds();
    if (localBounds.isEmpty())
        return false;

    if (deepViewActive && !collapsed && !basicMode && visibleDeepSlotCount <= 0)
        return false;

    std::vector<juce::Rectangle<int>> visibleRects;
    visibleRects.reserve(48);

    auto collectIfVisible = [&](const juce::Component& comp) -> bool
    {
        if (!comp.isVisible())
            return true;
        const auto b = comp.getBounds();
        if (b.getWidth() <= 0 || b.getHeight() <= 0)
            return false;
        if (!localBounds.contains(b))
            return false;
        visibleRects.push_back(b);
        return true;
    };

    for (const auto& btn : enginePillButtons)
        if (!collectIfVisible(btn)) return false;
    if (!collectIfVisible(engineCombo)) return false;
    if (!collectIfVisible(presetCombo)) return false;
    if (!collectIfVisible(prevPresetButton)) return false;
    if (!collectIfVisible(nextPresetButton)) return false;
    if (!collectIfVisible(pageToggleButton)) return false;
    if (!collectIfVisible(auditionButton)) return false;
    if (!collectIfVisible(holdButton)) return false;
    if (!collectIfVisible(deepToggleButton)) return false;
    if (!collectIfVisible(compareButton)) return false;
    if (!collectIfVisible(resetButton)) return false;
    if (!collectIfVisible(saveButton)) return false;
    if (!collectIfVisible(popOutButton)) return false;
    if (!collectIfVisible(collapseButton)) return false;

    for (const auto& s : macroSliders)
        if (!collectIfVisible(s)) return false;
    for (const auto& l : macroLabels)
        if (!collectIfVisible(l)) return false;

    if (!collectIfVisible(basicWaveCombo)) return false;
    if (!collectIfVisible(basicWaveLabel)) return false;
    for (const auto& s : basicSliders)
        if (!collectIfVisible(s)) return false;
    for (const auto& l : basicLabels)
        if (!collectIfVisible(l)) return false;

    for (const auto& tab : deepSubTabButtons)
        if (!collectIfVisible(tab)) return false;
    if (!collectIfVisible(drumAuditionButton)) return false;

    for (const auto& slot : deepSlots)
    {
        if (!collectIfVisible(slot.slider)) return false;
        if (!collectIfVisible(slot.combo)) return false;
        if (!collectIfVisible(slot.toggle)) return false;
        if (!collectIfVisible(slot.label)) return false;
    }

    for (size_t i = 0; i < visibleRects.size(); ++i)
    {
        for (size_t j = i + 1; j < visibleRects.size(); ++j)
        {
            if (visibleRects[i].intersects(visibleRects[j]))
                return false;
        }
    }

    return true;
}

void ApolloSynthInspector::clickAuditionForTest(bool holdMode)
{
    if (holdMode)
    {
        ++auditionReleaseToken;
        setAuditionHolding(true);
        if (onSynthAuditionTriggered)
        {
            onSynthAuditionTriggered(boundTrackIndex,
                                     getCurrentAuditionMidiNote(),
                                     shouldAuditionUseChordMode(true),
                                     true);
        }
        return;
    }

    if (auditionButton.isEnabled() && auditionButton.onClick)
        auditionButton.onClick();
}

void ApolloSynthInspector::stopAuditionForTest()
{
    ++auditionReleaseToken;
    auditionMouseDown = false;
    suppressNextAuditionClick = false;
    setAuditionHolding(false);
    if (onSynthAuditionStopped)
        onSynthAuditionStopped(boundTrackIndex);
}

bool ApolloSynthInspector::keyPressed(const juce::KeyPress& key)
{
    if (dynamic_cast<juce::TextEditor*>(juce::Component::getCurrentlyFocusedComponent()) != nullptr)
        return false;

    if (key == juce::KeyPress::returnKey)
        return true;

    if (key == juce::KeyPress::spaceKey)
    {
        ++auditionReleaseToken;
        const bool wantHold = !auditionHolding;
        setAuditionHolding(wantHold);
        if (wantHold)
        {
            if (onSynthAuditionTriggered)
            {
                onSynthAuditionTriggered(boundTrackIndex,
                                         getCurrentAuditionMidiNote(),
                                         shouldAuditionUseChordMode(true),
                                         true);
            }
        }
        else
        {
            if (onSynthAuditionStopped)
                onSynthAuditionStopped(boundTrackIndex);
        }
        return true;
    }

    return false;
}

//==============================================================================
// User Preset Persistence (~/.apollo/synth_user_presets.json)
//==============================================================================

juce::File ApolloSynthInspector::getDefaultUserPresetsFile()
{
    return juce::File::getSpecialLocation(juce::File::userHomeDirectory)
        .getChildFile(".apollo")
        .getChildFile("synth_user_presets.json");
}

bool ApolloSynthInspector::loadUserPresets(const juce::File& file)
{
    userPresets.clear();
    if (!file.existsAsFile())
        return false;

    const juce::var parsed = juce::JSON::parse(file.loadFileAsString());
    if (!parsed.isObject())
        return false;

    auto* arr = parsed.getProperty("presets", juce::var()).getArray();
    if (arr == nullptr)
        return false;

    for (const auto& entryVar : *arr)
    {
        if (!entryVar.isObject())
            continue;

        UserPresetEntry entry;
        entry.id = entryVar.getProperty("id", "").toString().trim();
        entry.basePresetId = entryVar.getProperty("base", "").toString().trim();
        entry.name = entryVar.getProperty("name", "").toString().trim();
        entry.createdAt = entryVar.getProperty("created_at", "").toString().trim();

        if (entry.id.isEmpty() || entry.basePresetId.isEmpty())
            continue;

        if (entry.name.isEmpty())
            entry.name = entry.id.fromFirstOccurrenceOf(":", false, false).replaceCharacter('_', ' ').trim();

        // Seed defaults from base preset
        const auto baseDefs = mmg::ApolloAnalogSynth::getPresetDefaultMacros(entry.basePresetId);
        entry.macros = {
            baseDefs.tone, baseDefs.resonance, baseDefs.drive, baseDefs.attack,
            baseDefs.release, baseDefs.glide, baseDefs.breath, baseDefs.space
        };

        const juce::var macrosVar = entryVar.getProperty("macros", juce::var());
        if (macrosVar.isObject())
        {
            for (int i = 0; i < kNumMacros; ++i)
            {
                const char* key = getCanonicalMacroKey(i);
                if (macrosVar.hasProperty(key))
                {
                    const float v = static_cast<float>(static_cast<double>(macrosVar.getProperty(key, entry.macros[(size_t)i])));
                    if (std::isfinite(v))
                        entry.macros[(size_t)i] = juce::jlimit(0.0f, 1.0f, v);
                }
            }
        }

        userPresets.push_back(std::move(entry));
    }

    rebuildPresetCombo();
    return true;
}

bool ApolloSynthInspector::saveCurrentAsUserPreset(const juce::String& presetName, const juce::File& file)
{
    const juce::String cleanName = presetName.trim();
    if (cleanName.isEmpty() || boundPresetId.isEmpty() || basicMode)
        return false;

    const juce::String slug = makeUserPresetSlug(cleanName);
    if (slug.isEmpty())
        return false;

    const juce::String userId = "user:" + slug;

    UserPresetEntry entry;
    entry.id = userId;
    entry.name = cleanName;
    entry.basePresetId = boundPresetId;
    entry.macros = compareModeB ? savedAMacros : currentMacros;
    entry.createdAt = juce::Time::getCurrentTime().toISO8601(true);

    bool replaced = false;
    for (auto& existing : userPresets)
    {
        if (existing.id.equalsIgnoreCase(userId))
        {
            existing = entry;
            replaced = true;
            break;
        }
    }
    if (!replaced)
        userPresets.push_back(entry);

    const juce::File parentDir = file.getParentDirectory();
    if (!parentDir.exists() && !parentDir.createDirectory())
        return false;

    auto* rootObj = new juce::DynamicObject();
    rootObj->setProperty("schema_version", "synth_user_presets_v1");

    juce::Array<juce::var> presetsArr;
    for (const auto& p : userPresets)
    {
        auto* pObj = new juce::DynamicObject();
        pObj->setProperty("id", p.id);
        pObj->setProperty("name", p.name);
        pObj->setProperty("base", p.basePresetId);

        auto* macrosObj = new juce::DynamicObject();
        for (int i = 0; i < kNumMacros; ++i)
        {
            const double q = std::round(static_cast<double>(juce::jlimit(0.0f, 1.0f, p.macros[(size_t)i])) * 100.0) / 100.0;
            macrosObj->setProperty(getCanonicalMacroKey(i), q);
        }
        pObj->setProperty("macros", juce::var(macrosObj));
        pObj->setProperty("created_at", p.createdAt);
        presetsArr.add(juce::var(pObj));
    }
    rootObj->setProperty("presets", presetsArr);

    const juce::String jsonText = juce::JSON::toString(juce::var(rootObj), false);
    juce::TemporaryFile tempFile(file);
    if (!tempFile.getFile().replaceWithText(jsonText, false, false, "\n"))
        return false;

    const bool ok = tempFile.overwriteTargetFileWithTemporary();
    if (ok)
        rebuildPresetCombo();
    return ok;
}

//==============================================================================
// Paint & Layout
//==============================================================================

void ApolloSynthInspector::paint(juce::Graphics& g)
{
    auto bounds = getLocalBounds().toFloat();
    g.setColour(AppColours::surfaceSunken);
    g.fillRoundedRectangle(bounds.reduced(1.0f), Layout::borderRadiusSM);

    const juce::Colour accent = basicMode ? getBasicEngineAccentColour()
                                          : getEngineAccentColour(currentEngineType);

    g.setColour(AppColours::border);
    g.drawRoundedRectangle(bounds.reduced(0.5f), Layout::borderRadiusSM, 1.0f);

    // Subtle top accent hairline matching active synth engine
    g.setColour(accent.withAlpha(0.65f));
    g.fillRect(bounds.getX() + 4.0f, bounds.getY() + 1.0f, bounds.getWidth() - 8.0f, 1.5f);

    // Optional fallback engine badge pill (only when bounds are explicitly allocated)
    if (!engineBadgeBounds.isEmpty())
    {
        auto pill = engineBadgeBounds.toFloat();
        g.setColour(accent.withAlpha(0.22f));
        g.fillRoundedRectangle(pill, 4.0f);
        g.setColour(accent.withAlpha(0.85f));
        g.drawRoundedRectangle(pill.reduced(0.5f), 4.0f, 1.0f);
        g.setColour(accent.brighter(0.25f));
        g.setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::bold)));
        g.drawText(getEngineBadgeText(), engineBadgeBounds, juce::Justification::centred, false);
    }

    // Basic mode subtitle caption in header
    if (basicMode && !basicModeTitleBounds.isEmpty())
    {
        g.setColour(AppColours::textSecondary);
        g.setFont(juce::Font(juce::FontOptions(10.0f, juce::Font::bold)));
        const juce::String caption = boundTrackName.isNotEmpty()
            ? (boundTrackName + " - Basic Synth")
            : juce::String("Basic Synth");
        g.drawText(caption, basicModeTitleBounds, juce::Justification::centredLeft, true);
    }

    // AI / AI+User source pill badge
    const juce::String sourceBadge = getMacroSourceBadgeText();
    if (!aiSourceBadgeBounds.isEmpty() && sourceBadge.isNotEmpty())
    {
        const bool isAiUser = sourceBadge.containsIgnoreCase("User");
        const juce::Colour badgeCol = isAiUser ? AppColours::mpcAmber : juce::Colour(0xFF00D4E6);
        auto pill = aiSourceBadgeBounds.toFloat();
        g.setColour(badgeCol.withAlpha(0.20f));
        g.fillRoundedRectangle(pill, 4.0f);
        g.setColour(badgeCol.withAlpha(0.88f));
        g.drawRoundedRectangle(pill.reduced(0.5f), 4.0f, 1.0f);
        g.setColour(badgeCol.brighter(0.25f));
        g.setFont(juce::Font(juce::FontOptions(9.5f, juce::Font::bold)));
        g.drawText(sourceBadge, aiSourceBadgeBounds, juce::Justification::centred, false);
    }

    // Modified dot indicator
    if (!basicMode && !modifiedDotBounds.isEmpty() && macrosModified)
    {
        g.setColour(AppColours::mpcAmber);
        g.fillEllipse(modifiedDotBounds.toFloat());
    }

    // Subtle deep parameter panel well background
    if (deepViewActive && !basicMode && !deepPanelBounds.isEmpty())
    {
        g.setColour(AppColours::background.withAlpha(0.45f));
        g.fillRoundedRectangle(deepPanelBounds.toFloat(), 4.0f);
        g.setColour(AppColours::borderSubtle);
        g.drawRoundedRectangle(deepPanelBounds.toFloat().reduced(0.5f), 4.0f, 1.0f);
    }

    // Dual Live Visualizer (floating pop-out only when height >= 180 px)
    if (visualizerVisible && !visualizerBounds.isEmpty())
    {
        paintOscilloscope(g, scopeBounds, accent);
        paintEnvFilterCurve(g, envFilterBounds, accent);
    }
}

void ApolloSynthInspector::paintOscilloscope(juce::Graphics& g,
                                             juce::Rectangle<int> area,
                                             juce::Colour accent) const
{
    if (area.isEmpty())
        return;

    auto bounds = area.toFloat();
    g.setColour(AppColours::background.darker(0.18f));
    g.fillRoundedRectangle(bounds, 4.0f);

    const float cy = bounds.getCentreY();
    const float innerX = bounds.getX() + 4.0f;
    const float innerW = juce::jmax(1.0f, bounds.getWidth() - 8.0f);
    const float innerTop = bounds.getY() + 4.0f;
    const float innerBottom = bounds.getBottom() - 4.0f;
    const float halfH = juce::jmax(4.0f, (innerBottom - innerTop) * 0.44f);

    // Subtle graticule grid
    g.setColour(AppColours::border.withAlpha(0.30f));
    g.drawHorizontalLine(juce::roundToInt(cy), innerX, innerX + innerW);

    g.setColour(AppColours::border.withAlpha(0.14f));
    g.drawHorizontalLine(juce::roundToInt(cy - halfH * 0.5f), innerX, innerX + innerW);
    g.drawHorizontalLine(juce::roundToInt(cy + halfH * 0.5f), innerX, innerX + innerW);
    for (int div = 1; div <= 3; ++div)
    {
        const float gx = innerX + innerW * (static_cast<float>(div) * 0.25f);
        g.drawVerticalLine(juce::roundToInt(gx), innerTop, innerBottom);
    }

    const bool liveMixActive = isLiveMixActiveForScope();

    if (!liveMixActive)
    {
        // Idle flat trace behind status pill when Master WAV reference is active
        g.setColour(accent.withAlpha(0.10f));
        g.drawLine(innerX, cy, innerX + innerW, cy, 2.0f);
        g.setColour(accent.withAlpha(0.28f));
        g.drawLine(innerX, cy, innerX + innerW, cy, 1.0f);

        const juce::String pillText = "Live Scope active in Live Mix mode";
        const juce::Font pillFont(juce::FontOptions(10.0f, juce::Font::bold));
        const int maxPillW = juce::jmax(40, area.getWidth() - 14);
        const int pillW = juce::jmin(maxPillW, 214);
        const int pillH = juce::jmin(24, juce::jmax(18, area.getHeight() - 18));
        auto pillArea = area.withSizeKeepingCentre(pillW, pillH);

        g.setColour(AppColours::surfaceRaised.withAlpha(0.92f));
        g.fillRoundedRectangle(pillArea.toFloat(), static_cast<float>(pillH) * 0.5f);
        g.setColour(AppColours::mpcAmber.withAlpha(0.75f));
        g.drawRoundedRectangle(pillArea.toFloat().reduced(0.5f), static_cast<float>(pillH) * 0.5f, 1.0f);
        g.setColour(AppColours::textPrimary);
        g.setFont(pillFont);
        g.drawText(pillText, pillArea.reduced(8, 0), juce::Justification::centred, true);
    }
    else
    {
        // Rising zero-crossing trigger stabilization across 512-sample ring buffer
        constexpr int kTotal = mmg::ApolloAnalogSynth::kScopeBufferSize;
        constexpr int kDisplay = kTotal / 2;
        float maxAbs = 0.0f;
        for (int i = 0; i < kTotal; ++i)
        {
            const float s = scopeSamples[static_cast<size_t>(i)];
            if (std::isfinite(s))
                maxAbs = juce::jmax(maxAbs, std::abs(s));
        }

        if (maxAbs < 0.0015f)
        {
            // Clean subtle flat idle trace when silent
            g.setColour(accent.withAlpha(0.14f));
            g.drawLine(innerX, cy, innerX + innerW, cy, 3.0f);
            g.setColour(accent.withAlpha(0.45f));
            g.drawLine(innerX, cy, innerX + innerW, cy, 1.2f);
        }
        else
        {
            int triggerIdx = 0;
            bool foundTrigger = false;
            bool sawNegative = false;
            for (int i = 1; i <= kTotal - kDisplay; ++i)
            {
                const float prev = scopeSamples[static_cast<size_t>(i - 1)];
                const float curr = scopeSamples[static_cast<size_t>(i)];
                if (prev <= -0.001f)
                    sawNegative = true;
                if (sawNegative && prev <= 0.0f && curr > 0.0f)
                {
                    triggerIdx = i;
                    foundTrigger = true;
                    break;
                }
            }
            if (!foundTrigger)
            {
                for (int i = 1; i <= kTotal - kDisplay; ++i)
                {
                    if (scopeSamples[static_cast<size_t>(i - 1)] <= 0.0f
                        && scopeSamples[static_cast<size_t>(i)] > 0.0f)
                    {
                        triggerIdx = i;
                        break;
                    }
                }
            }

            const float instantTarget = juce::jlimit(1.0f, 6.0f, 0.75f / juce::jmax(0.06f, maxAbs));
            const float scaleGain = juce::jlimit(1.0f, 6.0f,
                juce::jmin(scopeDisplayGain > 1.001f ? scopeDisplayGain : instantTarget,
                           0.96f / juce::jmax(0.06f, maxAbs)));
            juce::Path wavePath;
            juce::Path fillPath;
            const float xStep = innerW / static_cast<float>(kDisplay - 1);

            for (int i = 0; i < kDisplay; ++i)
            {
                const float raw = scopeSamples[static_cast<size_t>(triggerIdx + i)];
                const float clamped = std::isfinite(raw)
                    ? juce::jlimit(-1.0f, 1.0f, raw * scaleGain)
                    : 0.0f;
                const float px = innerX + static_cast<float>(i) * xStep;
                const float py = cy - clamped * halfH;

                if (i == 0)
                {
                    wavePath.startNewSubPath(px, py);
                    fillPath.startNewSubPath(px, cy);
                    fillPath.lineTo(px, py);
                }
                else
                {
                    wavePath.lineTo(px, py);
                    fillPath.lineTo(px, py);
                }
            }
            fillPath.lineTo(innerX + innerW, cy);
            fillPath.closeSubPath();

            g.setColour(accent.withAlpha(0.08f));
            g.fillPath(fillPath);

            g.setColour(accent.withAlpha(0.18f));
            g.strokePath(wavePath, juce::PathStrokeType(4.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            g.setColour(accent.withAlpha(0.45f));
            g.strokePath(wavePath, juce::PathStrokeType(2.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
            g.setColour(accent.brighter(0.35f));
            g.strokePath(wavePath, juce::PathStrokeType(1.35f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        }
    }

    g.setColour(AppColours::border.withAlpha(0.75f));
    g.drawRoundedRectangle(bounds.reduced(0.5f), 4.0f, 1.0f);

    g.setColour(AppColours::textSecondary.withAlpha(0.78f));
    g.setFont(juce::Font(juce::FontOptions(8.5f, juce::Font::bold)));
    g.drawText("SCOPE", area.reduced(6, 3), juce::Justification::topLeft, false);
}

void ApolloSynthInspector::paintEnvFilterCurve(juce::Graphics& g,
                                               juce::Rectangle<int> area,
                                               juce::Colour accent) const
{
    if (area.isEmpty())
        return;

    auto bounds = area.toFloat();
    g.setColour(AppColours::background.darker(0.18f));
    g.fillRoundedRectangle(bounds, 4.0f);

    const float padX = 8.0f;
    const float padTop = 14.0f;
    const float padBottom = 6.0f;
    const float plotX = bounds.getX() + padX;
    const float plotY = bounds.getY() + padTop;
    const float plotW = juce::jmax(10.0f, bounds.getWidth() - padX * 2.0f);
    const float plotH = juce::jmax(10.0f, bounds.getHeight() - padTop - padBottom);
    const float plotBottom = plotY + plotH;

    // Subtle reference grid
    g.setColour(AppColours::border.withAlpha(0.15f));
    g.drawHorizontalLine(juce::roundToInt(plotY + plotH * 0.5f), plotX, plotX + plotW);
    g.drawHorizontalLine(juce::roundToInt(plotBottom), plotX, plotX + plotW);
    for (int div = 1; div <= 3; ++div)
    {
        const float gx = plotX + plotW * (static_cast<float>(div) * 0.25f);
        g.drawVerticalLine(juce::roundToInt(gx), plotY, plotBottom);
    }

    float tone = 0.5f;
    float bite = 0.2f;
    float drive = 0.2f;
    float attack = 0.1f;
    float release = 0.25f;
    float space = 0.0f;
    float baseSustain = 0.62f;

    if (basicMode)
    {
        const float fcLog = std::log2(juce::jlimit(50.0f, 20000.0f, basicParamValues[4]) / 50.0f)
                            / std::log2(20000.0f / 50.0f);
        tone = juce::jlimit(0.0f, 1.0f, fcLog);
        bite = 0.10f;
        drive = 0.15f;
        attack = juce::jlimit(0.0f, 1.0f, std::sqrt(basicParamValues[0] / 2.0f));
        release = juce::jlimit(0.0f, 1.0f, std::sqrt(basicParamValues[3] / 5.0f));
        baseSustain = juce::jlimit(0.12f, 0.92f, basicParamValues[2]);
        space = 0.0f;
    }
    else
    {
        const auto& m = compareModeB ? defaultMacros : currentMacros;
        tone    = juce::jlimit(0.0f, 1.0f, m[0]);
        bite    = juce::jlimit(0.0f, 1.0f, m[1]);
        drive   = juce::jlimit(0.0f, 1.0f, m[2]);
        attack  = juce::jlimit(0.0f, 1.0f, m[3]);
        release = juce::jlimit(0.0f, 1.0f, m[4]);
        space   = juce::jlimit(0.0f, 1.0f, m[7]);

        if (currentEngineType == mmg::SynthEngineType::WaveguidePluck)
            baseSustain = 0.28f;
        else if (currentEngineType == mmg::SynthEngineType::PhysicalDrumKit)
            baseSustain = 0.14f;
        else if (currentEngineType == mmg::SynthEngineType::FmElectricPiano)
            baseSustain = 0.36f;
    }

    // 1. Live Filter / Tone Frequency Response Curve (cyan/teal secondary trace)
    const juce::Colour filterCol(SciTerms::Accents::kVcf);
    const float fcNorm = juce::jlimit(0.10f, 0.92f, 0.14f + 0.74f * tone);
    const float qGain = bite * 0.36f;
    const float qSigma = 0.085f - 0.040f * bite;
    const float passbandBase = 0.52f + 0.14f * drive;

    juce::Path filterPath;
    juce::Path filterFill;
    constexpr int kFilterSteps = 64;
    float fcMarkerX = plotX + fcNorm * plotW;
    float fcMarkerY = plotBottom - passbandBase * plotH;

    for (int i = 0; i <= kFilterSteps; ++i)
    {
        const float t = static_cast<float>(i) / static_cast<float>(kFilterSteps);
        const float ratio = std::pow(2.0f, (t - fcNorm) * 5.2f);
        const float lpMag = 1.0f / std::sqrt(1.0f + ratio * ratio * ratio * ratio);
        const float dist = (t - fcNorm) / juce::jmax(0.025f, qSigma);
        const float resBump = qGain * std::exp(-0.5f * dist * dist);
        const float level = juce::jlimit(0.02f, 0.98f, passbandBase * lpMag + resBump);

        const float px = plotX + t * plotW;
        const float py = plotBottom - level * plotH;

        if (i == 0)
        {
            filterPath.startNewSubPath(px, py);
            filterFill.startNewSubPath(px, plotBottom);
            filterFill.lineTo(px, py);
        }
        else
        {
            filterPath.lineTo(px, py);
            filterFill.lineTo(px, py);
        }

        if (std::abs(t - fcNorm) <= (0.5f / static_cast<float>(kFilterSteps)) + 0.001f)
        {
            fcMarkerX = px;
            fcMarkerY = py;
        }
    }
    filterFill.lineTo(plotX + plotW, plotBottom);
    filterFill.closeSubPath();

    g.setColour(filterCol.withAlpha(0.10f));
    g.fillPath(filterFill);
    g.setColour(filterCol.withAlpha(0.75f));
    g.strokePath(filterPath, juce::PathStrokeType(1.4f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    g.setColour(filterCol.brighter(0.30f));
    g.fillEllipse(fcMarkerX - 2.4f, fcMarkerY - 2.4f, 4.8f, 4.8f);

    // 2. Live ADSR Envelope Curve (+ subtle Space tail shimmer)
    const float attFrac = 0.04f + 0.27f * attack;
    const float decFrac = 0.16f;
    const float susFrac = 0.20f;
    const float relFrac = 0.06f + 0.27f * release;
    const float susLevel = juce::jlimit(0.12f, 0.88f, baseSustain + (basicMode ? 0.0f : 0.14f * drive));

    const float x0 = plotX;
    const float xA = x0 + attFrac * plotW;
    const float xD = xA + decFrac * plotW;
    const float xS = xD + susFrac * plotW;
    const float xR = juce::jmin(plotX + plotW, xS + relFrac * plotW);

    const float yPeak = plotY + plotH * 0.06f;
    const float ySus = plotBottom - susLevel * plotH * 0.90f;

    juce::Path envPath;
    envPath.startNewSubPath(x0, plotBottom);
    envPath.quadraticTo(x0 + (xA - x0) * 0.35f, yPeak + (plotBottom - yPeak) * 0.25f, xA, yPeak);
    envPath.quadraticTo(xA + (xD - xA) * 0.35f, ySus, xD, ySus);
    envPath.lineTo(xS, ySus);
    envPath.quadraticTo(xS + (xR - xS) * 0.35f, plotBottom - (plotBottom - ySus) * 0.18f, xR, plotBottom);

    juce::Path envFill(envPath);
    envFill.lineTo(x0, plotBottom);
    envFill.closeSubPath();

    // Subtle Space ambience tail extension behind release
    if (space > 0.04f && xR < plotX + plotW - 2.0f)
    {
        const float xTail = juce::jmin(plotX + plotW, xR + space * 0.24f * plotW);
        juce::Path tailPath;
        tailPath.startNewSubPath(xS, ySus);
        tailPath.quadraticTo(xS + (xTail - xS) * 0.40f, plotBottom - (plotBottom - ySus) * 0.22f, xTail, plotBottom);
        g.setColour(accent.withAlpha(0.28f + 0.22f * space));
        g.strokePath(tailPath, juce::PathStrokeType(1.3f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }

    g.setColour(accent.withAlpha(0.14f));
    g.fillPath(envFill);
    g.setColour(accent.withAlpha(0.28f));
    g.strokePath(envPath, juce::PathStrokeType(3.2f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    g.setColour(accent.brighter(0.25f));
    g.strokePath(envPath, juce::PathStrokeType(1.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));

    g.setColour(AppColours::border.withAlpha(0.75f));
    g.drawRoundedRectangle(bounds.reduced(0.5f), 4.0f, 1.0f);

    g.setColour(AppColours::textSecondary.withAlpha(0.78f));
    g.setFont(juce::Font(juce::FontOptions(8.5f, juce::Font::bold)));
    g.drawText("ENV / TONE", area.reduced(6, 3), juce::Justification::topLeft, false);
}

void ApolloSynthInspector::paintOverChildren(juce::Graphics& g)
{
    if ((!poppedOut && collapsed) || basicMode || deepViewActive)
        return;

    const auto& active = compareModeB ? defaultMacros : currentMacros;

    for (int i = 0; i < kNumMacros; ++i)
    {
        const auto& slider = macroSliders[(size_t)i];
        if (!slider.isVisible())
            continue;

        const auto rp = slider.getRotaryParameters();
        const auto sb = slider.getBounds().toFloat();
        const float cx = sb.getCentreX();
        const float cy = sb.getCentreY();
        const float outerR = juce::jmin(sb.getWidth(), sb.getHeight()) * 0.48f;

        // Subtle preset-default anchor tick on each visible rotary knob
        {
            const float normDef = juce::jlimit(0.0f, 1.0f, defaultMacros[(size_t)i]);
            const float angle = rp.startAngleRadians + normDef * (rp.endAngleRadians - rp.startAngleRadians);
            const float innerR = outerR - 3.5f;
            const float sinA = std::sin(angle);
            const float cosA = -std::cos(angle);

            g.setColour(AppColours::textPrimary.withAlpha(aiBaselineMacros.has_value() ? 0.42f : 0.65f));
            g.drawLine(cx + innerR * sinA, cy + innerR * cosA,
                       cx + outerR * sinA, cy + outerR * cosA,
                       1.3f);
        }

        // Crisp cyan / amber AI-baseline tick mark when AI baseline macros are present
        if (aiBaselineMacros.has_value())
        {
            const float normAi = juce::jlimit(0.0f, 1.0f, (*aiBaselineMacros)[(size_t)i]);
            const float aiAngle = rp.startAngleRadians + normAi * (rp.endAngleRadians - rp.startAngleRadians);
            const float sinAi = std::sin(aiAngle);
            const float cosAi = -std::cos(aiAngle);
            const bool knobDiverged = std::abs(active[(size_t)i] - normAi) > kModifiedEpsilon;
            const juce::Colour aiTickCol = knobDiverged
                ? AppColours::mpcAmber.brighter(0.15f)
                : juce::Colour(0xFF00E5FF);

            const float innerAi = outerR - 4.5f;
            const float outerAi = outerR + 1.4f;
            g.setColour(aiTickCol);
            g.drawLine(cx + innerAi * sinAi, cy + innerAi * cosAi,
                       cx + outerAi * sinAi, cy + outerAi * cosAi,
                       2.0f);
            g.fillEllipse(cx + outerAi * sinAi - 1.5f,
                          cy + outerAi * cosAi - 1.5f,
                          3.0f,
                          3.0f);
        }
    }
}

void ApolloSynthInspector::hideAllMacroWidgets()
{
    for (int i = 0; i < kNumMacros; ++i)
    {
        macroSliders[(size_t)i].setVisible(false);
        macroSliders[(size_t)i].setBounds(0, 0, 0, 0);
        macroLabels[(size_t)i].setVisible(false);
        macroLabels[(size_t)i].setBounds(0, 0, 0, 0);
    }
}

void ApolloSynthInspector::hideAllBasicWidgets()
{
    basicWaveCombo.setVisible(false);
    basicWaveCombo.setBounds(0, 0, 0, 0);
    basicWaveLabel.setVisible(false);
    basicWaveLabel.setBounds(0, 0, 0, 0);

    for (int i = 0; i < kNumBasicParams; ++i)
    {
        basicSliders[(size_t)i].setVisible(false);
        basicSliders[(size_t)i].setBounds(0, 0, 0, 0);
        basicLabels[(size_t)i].setVisible(false);
        basicLabels[(size_t)i].setBounds(0, 0, 0, 0);
    }
}

void ApolloSynthInspector::hideAllDeepWidgets()
{
    deepPanelBounds = {};
    for (int i = 0; i < kMaxDeepSubTabs; ++i)
    {
        deepSubTabButtons[(size_t)i].setVisible(false);
        deepSubTabButtons[(size_t)i].setBounds(0, 0, 0, 0);
    }
    drumAuditionButton.setVisible(false);
    drumAuditionButton.setBounds(0, 0, 0, 0);

    for (int i = 0; i < kMaxDeepSlots; ++i)
    {
        auto& slot = deepSlots[(size_t)i];
        slot.slider.setVisible(false);
        slot.slider.setBounds(0, 0, 0, 0);
        slot.combo.setVisible(false);
        slot.combo.setBounds(0, 0, 0, 0);
        slot.toggle.setVisible(false);
        slot.toggle.setBounds(0, 0, 0, 0);
        slot.label.setVisible(false);
        slot.label.setBounds(0, 0, 0, 0);
    }
}

void ApolloSynthInspector::resized()
{
    auto bounds = getLocalBounds();
    if (bounds.getHeight() <= 0 || bounds.getWidth() <= 0)
    {
        engineBadgeBounds = {};
        aiSourceBadgeBounds = {};
        modifiedDotBounds = {};
        basicModeTitleBounds = {};
        visualizerBounds = {};
        scopeBounds = {};
        envFilterBounds = {};
        visualizerVisible = false;

        for (auto& pill : enginePillButtons)
        {
            pill.setVisible(false);
            pill.setBounds(0, 0, 0, 0);
        }
        engineCombo.setVisible(false);
        engineCombo.setBounds(0, 0, 0, 0);
        presetCombo.setVisible(false);
        prevPresetButton.setVisible(false);
        nextPresetButton.setVisible(false);
        pageToggleButton.setVisible(false);
        auditionButton.setVisible(false);
        auditionButton.setBounds(0, 0, 0, 0);
        holdButton.setVisible(false);
        holdButton.setBounds(0, 0, 0, 0);
        deepToggleButton.setVisible(false);
        compareButton.setVisible(false);
        resetButton.setVisible(false);
        saveButton.setVisible(false);
        designerButton.setVisible(false);
        designerButton.setBounds(0, 0, 0, 0);
        popOutButton.setVisible(false);
        collapseButton.setVisible(false);

        hideAllMacroWidgets();
        hideAllBasicWidgets();
        hideAllDeepWidgets();
        updateVisualizerTimerState();
        return;
    }

    const bool isDockedCollapsed = (!poppedOut && collapsed);

    // Top margin + Header row (22 px)
    auto content = bounds.reduced(6, 0);
    content.removeFromTop(isDockedCollapsed ? 2 : (poppedOut ? 6 : 4));
    auto headerRow = content.removeFromTop(22);

    engineBadgeBounds = {};
    aiSourceBadgeBounds = {};
    modifiedDotBounds = {};
    basicModeTitleBounds = {};

    // Left: 1-Click Engine Switcher Pill Bar or compact Engine ComboBox when narrow
    auto pillFont = getLookAndFeel().getTextButtonFont(enginePillButtons[0], 19);
    if (enginePillButtons[0].getProperties().contains("fontSize"))
    {
        const float customSize = static_cast<float>(enginePillButtons[0].getProperties().getWithDefault("fontSize", 0.0));
        if (customSize > 4.0f)
            pillFont = pillFont.withHeight(customSize);
    }

    std::array<int, kNumEngines> pillWidths {};
    int totalPillWidth = 0;
    for (int i = 0; i < kNumEngines; ++i)
    {
        const int measuredW = juce::GlyphArrangement::getStringWidthInt(pillFont, kEnginePillNames[i]) + 14;
        pillWidths[(size_t)i] = juce::jmax(44, measuredW);
        totalPillWidth += pillWidths[(size_t)i];
        if (i + 1 < kNumEngines)
            totalPillWidth += 1;
    }

    const int minRightAndPresetReserve = basicMode ? 235 : 395;
    const int effectivePillThreshold = juce::jmax(kEnginePillCollapseThresholdPx,
                                                  totalPillWidth + minRightAndPresetReserve);
    const bool showEnginePills = (bounds.getWidth() >= effectivePillThreshold);
    if (showEnginePills)
    {
        engineCombo.setVisible(false);
        engineCombo.setBounds(0, 0, 0, 0);

        for (int i = 0; i < kNumEngines; ++i)
        {
            const int w = pillWidths[(size_t)i];
            if (headerRow.getWidth() >= w)
            {
                enginePillButtons[(size_t)i].setVisible(true);
                enginePillButtons[(size_t)i].setBounds(headerRow.removeFromLeft(w).withSizeKeepingCentre(w, 19));
                if (i + 1 < kNumEngines && headerRow.getWidth() >= 1)
                    headerRow.removeFromLeft(1);
            }
            else
            {
                enginePillButtons[(size_t)i].setVisible(false);
                enginePillButtons[(size_t)i].setBounds(0, 0, 0, 0);
            }
        }
        if (headerRow.getWidth() >= 4)
            headerRow.removeFromLeft(4);
    }
    else
    {
        for (auto& pill : enginePillButtons)
        {
            pill.setVisible(false);
            pill.setBounds(0, 0, 0, 0);
        }

        const int comboW = juce::jmin(74, headerRow.getWidth());
        if (comboW >= 32)
        {
            engineCombo.setVisible(true);
            engineCombo.setBounds(headerRow.removeFromLeft(comboW).withSizeKeepingCentre(comboW, 20));
            if (headerRow.getWidth() >= 4)
                headerRow.removeFromLeft(4);
        }
        else
        {
            engineCombo.setVisible(false);
            engineCombo.setBounds(0, 0, 0, 0);
        }
    }

    // Optional AI / AI+User source pill (Studio modes only)
    const juce::String sourceBadge = getMacroSourceBadgeText();
    if (!basicMode && sourceBadge.isNotEmpty())
    {
        const int pillW = sourceBadge.length() > 3 ? 46 : 24;
        if (headerRow.getWidth() >= pillW + 4)
        {
            aiSourceBadgeBounds = headerRow.removeFromLeft(pillW).withSizeKeepingCentre(pillW, 18);
            headerRow.removeFromLeft(4);
        }
    }

    // Helper to slice a button from the right only if space permits (zero overlap guarantee)
    auto placeRightBtn = [&](juce::TextButton& btn, int w, int gapAfter)
    {
        if (headerRow.getWidth() >= w)
        {
            btn.setVisible(true);
            btn.setBounds(headerRow.removeFromRight(w).withSizeKeepingCentre(w, 20));
            if (gapAfter > 0 && headerRow.getWidth() >= gapAfter)
                headerRow.removeFromRight(gapAfter);
        }
        else
        {
            btn.setVisible(false);
            btn.setBounds(0, 0, 0, 0);
        }
    };

    // Right: Collapse / PopOut / Grand Instrument Designer
    if (poppedOut)
    {
        collapseButton.setVisible(false);
        collapseButton.setBounds(0, 0, 0, 0);
        placeRightBtn(popOutButton, 38, 3);
    }
    else
    {
        placeRightBtn(collapseButton, 20, 2);
        placeRightBtn(popOutButton, 20, 3);
    }
    placeRightBtn(designerButton, 46, 3);

    const bool useNarrowPaging = (!isDockedCollapsed && !deepViewActive && bounds.getWidth() < kNarrowPagingThresholdPx);
    const int audBtnW = juce::jmax(34, juce::GlyphArrangement::getStringWidthInt(pillFont, "Aud") + 12);
    const int holdBtnW = juce::jmax(38, juce::GlyphArrangement::getStringWidthInt(pillFont, "Hold") + 12);

    if (basicMode)
    {
        saveButton.setVisible(false);
        saveButton.setBounds(0, 0, 0, 0);
        compareButton.setVisible(false);
        compareButton.setBounds(0, 0, 0, 0);
        deepToggleButton.setVisible(false);
        deepToggleButton.setBounds(0, 0, 0, 0);

        placeRightBtn(resetButton, 38, 3);
        placeRightBtn(holdButton, holdBtnW, 2);
        placeRightBtn(auditionButton, audBtnW, 3);
        if (useNarrowPaging)
            placeRightBtn(pageToggleButton, 32, 3);
        else
        {
            pageToggleButton.setVisible(false);
            pageToggleButton.setBounds(0, 0, 0, 0);
        }

        presetCombo.setVisible(false);
        presetCombo.setBounds(0, 0, 0, 0);
        prevPresetButton.setVisible(false);
        prevPresetButton.setBounds(0, 0, 0, 0);
        nextPresetButton.setVisible(false);
        nextPresetButton.setBounds(0, 0, 0, 0);

        if (headerRow.getWidth() >= 48)
            basicModeTitleBounds = headerRow.reduced(2, 0);
    }
    else
    {
        placeRightBtn(saveButton, 36, 2);
        placeRightBtn(resetButton, 38, 2);
        placeRightBtn(compareButton, 28, 2);
        placeRightBtn(deepToggleButton, 36, 3);
        placeRightBtn(holdButton, holdBtnW, 2);
        placeRightBtn(auditionButton, audBtnW, 3);

        if (useNarrowPaging)
            placeRightBtn(pageToggleButton, 32, 3);
        else
        {
            pageToggleButton.setVisible(false);
            pageToggleButton.setBounds(0, 0, 0, 0);
        }

        if (headerRow.getWidth() >= 4)
            headerRow.removeFromRight(4);

        // Middle: Preset Combo + [<] [>] + modified dot
        const int navReserve = 16 + 2 + 16 + 3 + 7; // 44 px
        if (headerRow.getWidth() >= 60 + navReserve)
        {
            const int comboW = juce::jlimit(60, 220, headerRow.getWidth() - navReserve);
            presetCombo.setVisible(true);
            presetCombo.setBounds(headerRow.removeFromLeft(comboW).withSizeKeepingCentre(comboW, 20));
            headerRow.removeFromLeft(2);
            prevPresetButton.setVisible(true);
            prevPresetButton.setBounds(headerRow.removeFromLeft(16).withSizeKeepingCentre(16, 20));
            headerRow.removeFromLeft(2);
            nextPresetButton.setVisible(true);
            nextPresetButton.setBounds(headerRow.removeFromLeft(16).withSizeKeepingCentre(16, 20));
            headerRow.removeFromLeft(3);
            if (headerRow.getWidth() >= 7)
                modifiedDotBounds = headerRow.removeFromLeft(7).withSizeKeepingCentre(7, 7);
        }
        else if (headerRow.getWidth() >= 36)
        {
            const int comboW = headerRow.getWidth();
            presetCombo.setVisible(true);
            presetCombo.setBounds(headerRow.removeFromLeft(comboW).withSizeKeepingCentre(comboW, 20));
            prevPresetButton.setVisible(false);
            prevPresetButton.setBounds(0, 0, 0, 0);
            nextPresetButton.setVisible(false);
            nextPresetButton.setBounds(0, 0, 0, 0);
        }
        else
        {
            presetCombo.setVisible(false);
            presetCombo.setBounds(0, 0, 0, 0);
            prevPresetButton.setVisible(false);
            prevPresetButton.setBounds(0, 0, 0, 0);
            nextPresetButton.setVisible(false);
            nextPresetButton.setBounds(0, 0, 0, 0);
        }
    }

    // Collapsed mode: hide all body widgets
    if (isDockedCollapsed)
    {
        visualizerVisible = false;
        visualizerBounds = {};
        scopeBounds = {};
        envFilterBounds = {};
        hideAllMacroWidgets();
        hideAllBasicWidgets();
        hideAllDeepWidgets();
        updateVisualizerTimerState();
        return;
    }

    // Dual Live Visualizer strip (floating pop-out ONLY when height >= 180 px)
    if (poppedOut && bounds.getHeight() >= kVisualizerMinHeight)
    {
        content.removeFromTop(6);
        const int reservedControlsH = (deepViewActive && !basicMode)
            ? (bounds.getHeight() >= 280 ? 156 : 116)
            : (72 + 6 + 6);
        const int vizH = juce::jmax(44, content.getHeight() - reservedControlsH);
        visualizerBounds = content.removeFromTop(vizH);
        visualizerVisible = !visualizerBounds.isEmpty();

        auto vizSplit = visualizerBounds;
        const int scopeW = juce::roundToInt(static_cast<float>(vizSplit.getWidth() - 6) * 0.55f);
        scopeBounds = vizSplit.removeFromLeft(juce::jmax(40, scopeW));
        vizSplit.removeFromLeft(6);
        envFilterBounds = vizSplit;

        content.removeFromTop(6);
    }
    else
    {
        visualizerVisible = false;
        visualizerBounds = {};
        scopeBounds = {};
        envFilterBounds = {};
        content.removeFromTop(4);
    }

    // Body Mode 1: Basic Synth Mode (8 scientific controls in 72 px strip)
    if (basicMode)
    {
        hideAllMacroWidgets();
        hideAllDeepWidgets();

        auto row = content.removeFromTop(juce::jmin(72, juce::jmax(54, content.getHeight())));
        const int firstIdx = useNarrowPaging ? (activeKnobPage * 4) : 0;
        const int visibleCount = useNarrowPaging ? 4 : 8;
        const int cellW = juce::jmax(1, row.getWidth() / visibleCount);

        for (int slot = 0; slot < 8; ++slot)
        {
            const bool showSlot = (slot >= firstIdx && slot < firstIdx + visibleCount);
            if (!showSlot)
            {
                if (slot == 0)
                {
                    basicWaveCombo.setVisible(false);
                    basicWaveCombo.setBounds(0, 0, 0, 0);
                    basicWaveLabel.setVisible(false);
                    basicWaveLabel.setBounds(0, 0, 0, 0);
                }
                else
                {
                    basicSliders[(size_t)(slot - 1)].setVisible(false);
                    basicSliders[(size_t)(slot - 1)].setBounds(0, 0, 0, 0);
                    basicLabels[(size_t)(slot - 1)].setVisible(false);
                    basicLabels[(size_t)(slot - 1)].setBounds(0, 0, 0, 0);
                }
                continue;
            }

            auto cell = (slot == firstIdx + visibleCount - 1) ? row : row.removeFromLeft(cellW);
            cell = cell.reduced(2, 0);
            const int labelH = 14;
            auto topArea = cell.removeFromTop(juce::jmax(22, cell.getHeight() - labelH - 2));
            cell.removeFromTop(2);
            auto labelArea = cell.removeFromTop(labelH);

            if (slot == 0)
            {
                const int cbW = juce::jmin(66, juce::jmax(40, topArea.getWidth() - 4));
                const int cbH = juce::jmin(24, topArea.getHeight());
                basicWaveCombo.setVisible(true);
                basicWaveCombo.setBounds(topArea.withSizeKeepingCentre(cbW, cbH));
                basicWaveLabel.setVisible(true);
                basicWaveLabel.setBounds(labelArea);
            }
            else
            {
                const int k = slot - 1;
                const int knobDim = juce::jmin(44, juce::jmax(22, juce::jmin(topArea.getWidth(), topArea.getHeight())));
                basicSliders[(size_t)k].setVisible(true);
                basicSliders[(size_t)k].setBounds(topArea.withSizeKeepingCentre(knobDim, knobDim));
                basicLabels[(size_t)k].setVisible(true);
                basicLabels[(size_t)k].setBounds(labelArea);
            }
        }

        updateVisualizerTimerState();
        return;
    }

    // Body Mode 2: Studio Deep Parameter Mode
    if (deepViewActive)
    {
        hideAllMacroWidgets();
        hideAllBasicWidgets();

        // Sub-tab pill bar (20 px)
        auto tabRow = content.removeFromTop(20);
        const bool isDrums = (currentEngineType == mmg::SynthEngineType::PhysicalDrumKit);

        if (isDrums && tabRow.getWidth() >= 48)
        {
            drumAuditionButton.setVisible(true);
            drumAuditionButton.setBounds(tabRow.removeFromRight(44).withSizeKeepingCentre(44, 19));
            if (tabRow.getWidth() >= 4)
                tabRow.removeFromRight(4);
        }
        else
        {
            drumAuditionButton.setVisible(false);
            drumAuditionButton.setBounds(0, 0, 0, 0);
        }

        const int tabGap = 3;
        const int maxPerTab = (visibleSubTabCount > 0)
            ? juce::jmax(34, (tabRow.getWidth() - tabGap * (visibleSubTabCount - 1)) / visibleSubTabCount)
            : 60;
        const int tabW = juce::jmin(78, maxPerTab);

        for (int i = 0; i < kMaxDeepSubTabs; ++i)
        {
            auto& btn = deepSubTabButtons[(size_t)i];
            if (i < visibleSubTabCount && tabRow.getWidth() >= 28)
            {
                const int w = juce::jmin(tabW, tabRow.getWidth());
                btn.setVisible(true);
                btn.setBounds(tabRow.removeFromLeft(w).withSizeKeepingCentre(w, 19));
                if (i + 1 < visibleSubTabCount && tabRow.getWidth() >= tabGap)
                    tabRow.removeFromLeft(tabGap);
            }
            else
            {
                btn.setVisible(false);
                btn.setBounds(0, 0, 0, 0);
            }
        }

        content.removeFromTop(4);
        deepPanelBounds = content.reduced(0, 2);

        auto gridArea = deepPanelBounds.reduced(4, 3);
        const int count = juce::jlimit(0, kMaxDeepSlots, visibleDeepSlotCount);

        // Hide unused slots first
        for (int i = count; i < kMaxDeepSlots; ++i)
        {
            auto& slot = deepSlots[(size_t)i];
            slot.slider.setVisible(false);
            slot.slider.setBounds(0, 0, 0, 0);
            slot.combo.setVisible(false);
            slot.combo.setBounds(0, 0, 0, 0);
            slot.toggle.setVisible(false);
            slot.toggle.setBounds(0, 0, 0, 0);
            slot.label.setVisible(false);
            slot.label.setBounds(0, 0, 0, 0);
        }

        if (count > 0 && gridArea.getWidth() > 0 && gridArea.getHeight() > 0)
        {
            const bool twoRows = (count > 7) || (gridArea.getWidth() < count * 64 && gridArea.getHeight() >= 86);
            const int numRows = twoRows ? 2 : 1;
            const int rowGap = twoRows ? 4 : 0;
            const int rowH = juce::jmax(28, (gridArea.getHeight() - rowGap) / numRows);
            const int firstRowCount = twoRows ? ((count + 1) / 2) : count;

            for (int r = 0; r < numRows; ++r)
            {
                auto rowArea = (r == numRows - 1) ? gridArea : gridArea.removeFromTop(rowH);
                if (r == 0 && twoRows && gridArea.getHeight() >= rowGap)
                    gridArea.removeFromTop(rowGap);

                const int rowStart = (r == 0) ? 0 : firstRowCount;
                const int rowEnd = (r == 0) ? firstRowCount : count;
                const int rowCols = rowEnd - rowStart;
                if (rowCols <= 0)
                    continue;

                const int cellW = juce::jmax(1, rowArea.getWidth() / rowCols);
                for (int c = 0; c < rowCols; ++c)
                {
                    const int slotIdx = rowStart + c;
                    auto& slot = deepSlots[(size_t)slotIdx];

                    auto cell = (c == rowCols - 1) ? rowArea : rowArea.removeFromLeft(cellW);
                    cell = cell.reduced(2, 0);

                    const int labelH = juce::jmin(14, juce::jmax(10, cell.getHeight() / 3));
                    const int gapY = (cell.getHeight() >= labelH + 20) ? 2 : 1;
                    auto topArea = cell.removeFromTop(juce::jmax(16, cell.getHeight() - labelH - gapY));
                    if (cell.getHeight() >= gapY)
                        cell.removeFromTop(gapY);
                    auto labelArea = cell.removeFromTop(juce::jmin(labelH, cell.getHeight()));

                    slot.label.setVisible(!labelArea.isEmpty());
                    slot.label.setBounds(labelArea);

                    slot.slider.setVisible(false);
                    slot.slider.setBounds(0, 0, 0, 0);
                    slot.combo.setVisible(false);
                    slot.combo.setBounds(0, 0, 0, 0);
                    slot.toggle.setVisible(false);
                    slot.toggle.setBounds(0, 0, 0, 0);

                    if (slot.spec.kind == DeepControlKind::Knob)
                    {
                        const int maxDim = twoRows ? 38 : 48;
                        const int knobDim = juce::jmin(maxDim,
                            juce::jmax(16, juce::jmin(topArea.getWidth(), topArea.getHeight())));
                        slot.slider.setVisible(true);
                        slot.slider.setBounds(topArea.withSizeKeepingCentre(knobDim, knobDim));
                    }
                    else if (slot.spec.kind == DeepControlKind::Combo)
                    {
                        const int cbW = juce::jmin(84, juce::jmax(34, topArea.getWidth() - 4));
                        const int cbH = juce::jmin(22, topArea.getHeight());
                        slot.combo.setVisible(true);
                        slot.combo.setBounds(topArea.withSizeKeepingCentre(cbW, cbH));
                    }
                    else // Toggle
                    {
                        const int tbW = juce::jmin(62, juce::jmax(32, topArea.getWidth() - 4));
                        const int tbH = juce::jmin(22, topArea.getHeight());
                        slot.toggle.setVisible(true);
                        slot.toggle.setBounds(topArea.withSizeKeepingCentre(tbW, tbH));
                    }
                }
            }
        }

        updateVisualizerTimerState();
        return;
    }

    // Body Mode 3: Studio Macro Mode (default, 8 macro rotary knobs)
    hideAllBasicWidgets();
    hideAllDeepWidgets();

    auto knobRow = content.removeFromTop(juce::jmin(72, juce::jmax(58, content.getHeight())));

    const int firstIdx = useNarrowPaging ? (activeKnobPage * 4) : 0;
    const int visibleCount = useNarrowPaging ? 4 : kNumMacros;
    const int cellW = juce::jmax(1, knobRow.getWidth() / visibleCount);

    for (int i = 0; i < kNumMacros; ++i)
    {
        const bool showKnob = (i >= firstIdx && i < firstIdx + visibleCount);
        macroSliders[(size_t)i].setVisible(showKnob);
        macroLabels[(size_t)i].setVisible(showKnob);

        if (!showKnob)
        {
            macroSliders[(size_t)i].setBounds(0, 0, 0, 0);
            macroLabels[(size_t)i].setBounds(0, 0, 0, 0);
            continue;
        }

        auto cell = (i == firstIdx + visibleCount - 1) ? knobRow : knobRow.removeFromLeft(cellW);
        const int knobDim = juce::jmin(44, juce::jmax(24, cell.getWidth() - 4));
        auto knobArea = cell.removeFromTop(juce::jmin(50, juce::jmax(knobDim, cell.getHeight() - 16)))
                            .withSizeKeepingCentre(knobDim, knobDim);
        auto labelArea = cell.removeFromTop(14);
        macroSliders[(size_t)i].setBounds(knobArea);
        macroLabels[(size_t)i].setBounds(labelArea);
    }

    updateVisualizerTimerState();
}

void ApolloSynthInspector::visibilityChanged()
{
    updateVisualizerTimerState();
}

void ApolloSynthInspector::parentHierarchyChanged()
{
    updateVisualizerTimerState();
}

void ApolloSynthInspector::mouseMove(const juce::MouseEvent& event)
{
    if (visualizerVisible && !scopeBounds.isEmpty()
        && scopeBounds.contains(event.getPosition())
        && !isLiveMixActiveForScope()
        && onSwitchToLiveMixRequested)
    {
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
        return;
    }
    setMouseCursor(juce::MouseCursor::NormalCursor);
}

void ApolloSynthInspector::mouseUp(const juce::MouseEvent& event)
{
    if (visualizerVisible && !scopeBounds.isEmpty()
        && scopeBounds.contains(event.getPosition())
        && !isLiveMixActiveForScope()
        && onSwitchToLiveMixRequested)
    {
        onSwitchToLiveMixRequested();
        setMouseCursor(juce::MouseCursor::NormalCursor);
        repaint(scopeBounds);
    }
}

void ApolloSynthInspector::timerCallback()
{
    if (!poppedOut || !isShowing() || !visualizerVisible)
    {
        stopTimer();
        return;
    }

    refreshScopeSamples();
    if (!scopeBounds.isEmpty())
        repaint(scopeBounds);
}

void ApolloSynthInspector::updateVisualizerTimerState()
{
    if (poppedOut && isShowing() && visualizerVisible)
    {
        if (!isTimerRunning())
            startTimerHz(30);
    }
    else
    {
        if (isTimerRunning())
            stopTimer();
    }
}

void ApolloSynthInspector::refreshScopeSamples()
{
    if (!scopeSampleProvider)
    {
        scopeSamples.fill(0.0f);
        scopeDisplayGain = 1.0f;
        scopeWasSilent = true;
        return;
    }

    const bool active = scopeSampleProvider(scopeSamples.data(),
                                            static_cast<int>(scopeSamples.size()));
    if (!active)
    {
        scopeSamples.fill(0.0f);
        scopeDisplayGain = 1.0f;
        scopeWasSilent = true;
        return;
    }

    float blockPeak = 0.0f;
    for (float s : scopeSamples)
    {
        if (std::isfinite(s))
            blockPeak = juce::jmax(blockPeak, std::abs(s));
    }

    if (blockPeak >= 0.0015f)
    {
        const float targetScale = juce::jlimit(1.0f, 6.0f, 0.75f / juce::jmax(0.06f, blockPeak));
        if (scopeWasSilent)
        {
            scopeDisplayGain = targetScale;
            scopeWasSilent = false;
        }
        else
        {
            const float alpha = (targetScale < scopeDisplayGain) ? 0.55f : 0.22f;
            scopeDisplayGain += (targetScale - scopeDisplayGain) * alpha;
        }
    }
    else
    {
        scopeDisplayGain += (1.0f - scopeDisplayGain) * 0.18f;
        if (std::abs(scopeDisplayGain - 1.0f) < 0.02f)
            scopeWasSilent = true;
    }
}

//==============================================================================
// Engine Switcher & Internal Helpers
//==============================================================================

juce::Colour ApolloSynthInspector::getEngineAccentColour(mmg::SynthEngineType engine)
{
    switch (engine)
    {
        case mmg::SynthEngineType::VirtualAnalog:   return AppColours::mpcAmber;        // Warm amber
        case mmg::SynthEngineType::FmElectricPiano: return AppColours::mpcAccent;       // Studio teal
        case mmg::SynthEngineType::WaveguidePluck:  return AppColours::categoryStrings; // Acoustic green
        case mmg::SynthEngineType::PhysicalDrumKit: return AppColours::categoryDrums;   // Punchy red
        case mmg::SynthEngineType::FormantEnsemble: return AppColours::categorySynths;  // Rich violet
        default:                                    return AppColours::mpcAmber;
    }
}

juce::Colour ApolloSynthInspector::getBasicEngineAccentColour()
{
    return AppColours::primaryLight;
}

juce::Colour ApolloSynthInspector::getEnginePillAccentColour(int enginePillIndex)
{
    switch (enginePillIndex)
    {
        case 0:  return getBasicEngineAccentColour();
        case 1:  return getEngineAccentColour(mmg::SynthEngineType::VirtualAnalog);
        case 2:  return getEngineAccentColour(mmg::SynthEngineType::FmElectricPiano);
        case 3:  return getEngineAccentColour(mmg::SynthEngineType::WaveguidePluck);
        case 4:  return getEngineAccentColour(mmg::SynthEngineType::PhysicalDrumKit);
        case 5:  return getEngineAccentColour(mmg::SynthEngineType::FormantEnsemble);
        default: return AppColours::mpcAmber;
    }
}

juce::String ApolloSynthInspector::getCanonicalPresetIdForEngineIndex(int enginePillIndex)
{
    switch (enginePillIndex)
    {
        case 0:  return "default_sine";
        case 1:  return "analog:classic_saw_lead";
        case 2:  return "studio:rhodes_mk1";
        case 3:  return "studio:acoustic_guitar";
        case 4:  return "studio:gm_808_drum_kit";
        case 5:  return "studio:warm_string_ensemble";
        default: return "analog:classic_saw_lead";
    }
}

int ApolloSynthInspector::getActiveEnginePillIndex() const noexcept
{
    if (basicMode)
        return 0;

    switch (currentEngineType)
    {
        case mmg::SynthEngineType::VirtualAnalog:   return 1;
        case mmg::SynthEngineType::FmElectricPiano: return 2;
        case mmg::SynthEngineType::WaveguidePluck:  return 3;
        case mmg::SynthEngineType::PhysicalDrumKit: return 4;
        case mmg::SynthEngineType::FormantEnsemble: return 5;
        default:                                    return 1;
    }
}

void ApolloSynthInspector::updateEngineSwitcherTheme()
{
    const int activeIdx = getActiveEnginePillIndex();
    for (int i = 0; i < kNumEngines; ++i)
    {
        auto& btn = enginePillButtons[(size_t)i];
        const juce::Colour col = getEnginePillAccentColour(i);
        const bool isActive = (i == activeIdx);
        btn.setColour(juce::TextButton::buttonColourId,
                      isActive ? col.withAlpha(0.32f) : AppColours::surfaceAlt);
        btn.setColour(juce::TextButton::textColourOffId,
                      isActive ? col.brighter(0.35f) : AppColours::textSecondary);
    }

    {
        const juce::ScopedValueSetter<bool> updateGuard(isUpdatingControls, true);
        engineCombo.setSelectedId(activeIdx + 1, juce::dontSendNotification);
        engineCombo.setColour(juce::ComboBox::outlineColourId, getEnginePillAccentColour(activeIdx).withAlpha(0.85f));
    }
}

void ApolloSynthInspector::handleEngineSwitchByIndex(int enginePillIndex)
{
    if (enginePillIndex < 0 || enginePillIndex >= kNumEngines)
        return;

    const juce::String targetPresetId = getCanonicalPresetIdForEngineIndex(enginePillIndex);
    if (onEngineSwitchRequested)
    {
        onEngineSwitchRequested(boundTrackIndex, targetPresetId);
    }
    else if (enginePillIndex > 0 && onPresetSelected)
    {
        onPresetSelected(targetPresetId);
    }
}

const char* ApolloSynthInspector::getCanonicalMacroKey(int macroIndex)
{
    static const char* const kKeys[kNumMacros] = {
        "tone", "resonance", "drive", "attack", "release", "glide", "breath", "space"
    };
    return (macroIndex >= 0 && macroIndex < kNumMacros) ? kKeys[macroIndex] : "tone";
}

juce::String ApolloSynthInspector::getMacroDisplayLabel(mmg::SynthEngineType engine, int macroIndex)
{
    switch (macroIndex)
    {
        case 0: return "Tone";
        case 1: return "Bite";
        case 2: return "Drive";
        case 3: return "Attack";
        case 4: return "Release";
        case 5:
            switch (engine)
            {
                case mmg::SynthEngineType::FmElectricPiano: return "Trem";
                case mmg::SynthEngineType::WaveguidePluck:  return "Slide";
                case mmg::SynthEngineType::PhysicalDrumKit: return "Drop";
                case mmg::SynthEngineType::VirtualAnalog:
                case mmg::SynthEngineType::FormantEnsemble:
                default:                                    return "Glide";
            }
        case 6: return "Breath";
        case 7: return "Space";
        default: return {};
    }
}

juce::String ApolloSynthInspector::makeUserPresetSlug(const juce::String& name)
{
    return name.trim().toLowerCase()
        .replaceCharacter(' ', '_')
        .replaceCharacter('-', '_')
        .retainCharacters("abcdefghijklmnopqrstuvwxyz0123456789_")
        .substring(0, 48);
}

void ApolloSynthInspector::rebuildPresetCombo()
{
    const juce::ScopedValueSetter<bool> updateGuard(isUpdatingControls, true);
    presetCombo.clear(juce::dontSendNotification);

    auto* root = presetCombo.getRootMenu();
    if (root != nullptr)
    {
        static const mmg::SynthEngineType kEngineOrder[] = {
            mmg::SynthEngineType::VirtualAnalog,
            mmg::SynthEngineType::FmElectricPiano,
            mmg::SynthEngineType::WaveguidePluck,
            mmg::SynthEngineType::PhysicalDrumKit,
            mmg::SynthEngineType::FormantEnsemble
        };

        for (const auto eng : kEngineOrder)
        {
            juce::PopupMenu sub;
            int count = 0;
            for (int i = 0; i < static_cast<int>(builtInPresets.size()); ++i)
            {
                const auto& p = builtInPresets[(size_t)i];
                if (p.engineType != eng)
                    continue;
                sub.addItem(kBuiltInPresetBaseId + i,
                            p.displayName + " [" + p.family + "]",
                            true,
                            p.id.equalsIgnoreCase(boundPresetId));
                ++count;
            }
            if (count > 0)
            {
                root->addSubMenu(mmg::ApolloAnalogSynth::getEngineDisplayName(eng)
                                     + " (" + juce::String(count) + ")",
                                 sub,
                                 true);
            }
        }

        if (!userPresets.empty())
        {
            root->addSeparator();
            juce::PopupMenu userSub;
            for (int i = 0; i < static_cast<int>(userPresets.size()); ++i)
            {
                userSub.addItem(kUserPresetBaseId + i, userPresets[(size_t)i].name, true, false);
            }
            root->addSubMenu("User (" + juce::String(static_cast<int>(userPresets.size())) + ")",
                             userSub,
                             true);
        }
    }

    // Re-select current preset
    int matchedComboId = 0;
    for (int i = 0; i < static_cast<int>(builtInPresets.size()); ++i)
    {
        if (builtInPresets[(size_t)i].id.equalsIgnoreCase(boundPresetId))
        {
            matchedComboId = kBuiltInPresetBaseId + i;
            break;
        }
    }
    if (matchedComboId > 0)
        presetCombo.setSelectedId(matchedComboId, juce::dontSendNotification);
}

void ApolloSynthInspector::updateMacroLabelsAndTheme()
{
    const juce::Colour accent = getEngineAccentColour(currentEngineType);

    static const SciTerms::ControlSpec* const kMacroSciSpecs[kNumMacros] = {
        &SciTerms::kSynthFc,
        &SciTerms::kSynthQ,
        &SciTerms::kSynthDrvDb,
        &SciTerms::kSynthEnvA,
        &SciTerms::kSynthEnvR,
        &SciTerms::kSynthGlideMs,
        &SciTerms::kSynthBreath,
        &SciTerms::kSynthSpace
    };

    for (int i = 0; i < kNumMacros; ++i)
    {
        const juce::String label = getMacroDisplayLabel(currentEngineType, i);
        macroLabels[(size_t)i].setText(label, juce::dontSendNotification);
        macroSliders[(size_t)i].setColour(juce::Slider::rotarySliderFillColourId, accent);

        const SciTerms::ControlSpec* spec = kMacroSciSpecs[i];
        if (i == 5 && currentEngineType == mmg::SynthEngineType::PhysicalDrumKit)
            spec = &SciTerms::kSynthDropSt;
        else if (i == 5 && currentEngineType == mmg::SynthEngineType::FmElectricPiano)
            spec = &SciTerms::kSynthLfoHz;

        const juce::String tip = label + ": " + juce::String(spec->tooltip)
                               + " (Double-click to reset to preset default.)";
        macroSliders[(size_t)i].setTooltip(tip);
        macroLabels[(size_t)i].setTooltip(tip);
    }
}

void ApolloSynthInspector::recomputeModifiedFlag()
{
    bool diff = false;
    for (int i = 0; i < kNumMacros; ++i)
    {
        if (std::abs(currentMacros[(size_t)i] - defaultMacros[(size_t)i]) > kModifiedEpsilon)
        {
            diff = true;
            break;
        }
    }
    if (macrosModified != diff)
    {
        macrosModified = diff;
        if (!modifiedDotBounds.isEmpty())
            repaint(modifiedDotBounds.expanded(2));
        else
            repaint();
    }
}

void ApolloSynthInspector::stepPreset(int delta)
{
    if (builtInPresets.empty())
        return;

    int curIdx = -1;
    for (int i = 0; i < static_cast<int>(builtInPresets.size()); ++i)
    {
        if (builtInPresets[(size_t)i].id.equalsIgnoreCase(boundPresetId))
        {
            curIdx = i;
            break;
        }
    }

    const int n = static_cast<int>(builtInPresets.size());
    const int nextIdx = (curIdx < 0)
        ? 0
        : ((curIdx + delta) % n + n) % n;

    const juce::String nextId = builtInPresets[(size_t)nextIdx].id;
    if (onPresetSelected)
        onPresetSelected(nextId);
}

void ApolloSynthInspector::onPresetComboChanged()
{
    if (isUpdatingControls)
        return;

    const int selId = presetCombo.getSelectedId();
    if (selId <= 0)
        return;

    if (selId >= kBuiltInPresetBaseId
        && selId < kBuiltInPresetBaseId + static_cast<int>(builtInPresets.size()))
    {
        const auto& preset = builtInPresets[(size_t)(selId - kBuiltInPresetBaseId)];
        if (onPresetSelected)
            onPresetSelected(preset.id);
        return;
    }

    if (selId >= kUserPresetBaseId
        && selId < kUserPresetBaseId + static_cast<int>(userPresets.size()))
    {
        const auto chosen = userPresets[(size_t)(selId - kUserPresetBaseId)];
        if (onUserPresetSelected)
        {
            onUserPresetSelected(chosen.basePresetId, chosen.macros, chosen.id);
        }
        else
        {
            if (onPresetSelected)
                onPresetSelected(chosen.basePresetId);

            {
                const juce::ScopedValueSetter<bool> updateGuard(isUpdatingControls, true);
                currentMacros = chosen.macros;
                savedAMacros = chosen.macros;
                compareModeB = false;
                compareButton.setToggleState(false, juce::dontSendNotification);
                for (int i = 0; i < kNumMacros; ++i)
                    macroSliders[(size_t)i].setValue(static_cast<double>(chosen.macros[(size_t)i]), juce::dontSendNotification);
            }

            recomputeModifiedFlag();
            for (int i = 0; i < kNumMacros; ++i)
            {
                if (onMacroLiveChanged)
                    onMacroLiveChanged(i, chosen.macros[(size_t)i]);
                if (onMacroGestureCommitted)
                    onMacroGestureCommitted(i, chosen.macros[(size_t)i]);
            }
        }
    }
}

void ApolloSynthInspector::onCompareToggled()
{
    if (isUpdatingControls || basicMode)
        return;

    compareModeB = compareButton.getToggleState();

    {
        const juce::ScopedValueSetter<bool> updateGuard(isUpdatingControls, true);
        if (compareModeB)
        {
            savedAMacros = currentMacros;
            for (int i = 0; i < kNumMacros; ++i)
                macroSliders[(size_t)i].setValue(static_cast<double>(defaultMacros[(size_t)i]), juce::dontSendNotification);
        }
        else
        {
            currentMacros = savedAMacros;
            for (int i = 0; i < kNumMacros; ++i)
                macroSliders[(size_t)i].setValue(static_cast<double>(currentMacros[(size_t)i]), juce::dontSendNotification);
        }
    }

    const auto& activeValues = compareModeB ? defaultMacros : currentMacros;
    for (int i = 0; i < kNumMacros; ++i)
    {
        if (onMacroLiveChanged)
            onMacroLiveChanged(i, activeValues[(size_t)i]);
    }
    repaint();
}

void ApolloSynthInspector::onResetClicked()
{
    if (basicMode)
    {
        basicWaveformId = 1;
        for (int i = 0; i < kNumBasicParams; ++i)
            basicParamValues[(size_t)i] = kBasicParamDefaults[i];

        {
            const juce::ScopedValueSetter<bool> updateGuard(isUpdatingControls, true);
            basicWaveCombo.setSelectedId(basicWaveformId, juce::dontSendNotification);
            for (int i = 0; i < kNumBasicParams; ++i)
                basicSliders[(size_t)i].setValue(static_cast<double>(basicParamValues[(size_t)i]), juce::dontSendNotification);
        }

        if (onBasicWaveformChanged)
            onBasicWaveformChanged(boundTrackIndex, basicWaveformId);

        for (int i = 0; i < kNumBasicParams; ++i)
        {
            const juce::String key(kBasicParamKeys[i]);
            if (onBasicParamLiveChanged)
                onBasicParamLiveChanged(boundTrackIndex, key, basicParamValues[(size_t)i]);
            if (onBasicParamCommitted)
                onBasicParamCommitted(boundTrackIndex, key, basicParamValues[(size_t)i]);
        }
        repaint();
        return;
    }

    compareModeB = false;
    {
        const juce::ScopedValueSetter<bool> updateGuard(isUpdatingControls, true);
        compareButton.setToggleState(false, juce::dontSendNotification);
        currentMacros = defaultMacros;
        savedAMacros = defaultMacros;
        for (int i = 0; i < kNumMacros; ++i)
            macroSliders[(size_t)i].setValue(static_cast<double>(defaultMacros[(size_t)i]), juce::dontSendNotification);
    }

    macrosModified = false;
    resized();
    repaint();

    if (onResetMacrosRequested)
        onResetMacrosRequested();
}

void ApolloSynthInspector::showSavePresetDialog()
{
    if (basicMode)
        return;

    auto* dialog = new juce::AlertWindow("Save Synth User Preset",
                                         "Enter a name for this Apollo Synth preset:",
                                         juce::MessageBoxIconType::NoIcon,
                                         this);
    const juce::String defaultName = boundTrackName.isNotEmpty() ? (boundTrackName + " Custom") : juce::String("My Synth Preset");
    dialog->addTextEditor("presetName", defaultName, "Preset Name:");
    dialog->addButton("Save", 1, juce::KeyPress(juce::KeyPress::returnKey));
    dialog->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));

    juce::Component::SafePointer<ApolloSynthInspector> safeThis(this);
    juce::Component::SafePointer<juce::AlertWindow> safeDialog(dialog);
    dialog->enterModalState(true, juce::ModalCallbackFunction::create(
        [safeThis, safeDialog](int result)
        {
            if (result == 1 && safeThis != nullptr && safeDialog != nullptr)
            {
                const juce::String entered = safeDialog->getTextEditorContents("presetName").trim();
                if (entered.isNotEmpty())
                    safeThis->saveCurrentAsUserPreset(entered);
            }
        }), true);
}

void ApolloSynthInspector::toggleKnobPage()
{
    activeKnobPage = (activeKnobPage == 0) ? 1 : 0;
    pageToggleButton.setButtonText(activeKnobPage == 0 ? "1-4" : "5-8");
    resized();
    repaint();
}

//==============================================================================
// Deep Parameter View Builders & Sync
//==============================================================================

void ApolloSynthInspector::rebuildDeepSubTabsAndSlots()
{
    struct SubTabInfo
    {
        const char* label;
        const char* tooltip;
        juce::uint32 accentArgb;
    };

    std::vector<SubTabInfo> tabs;

    switch (currentEngineType)
    {
        case mmg::SynthEngineType::VirtualAnalog:
            tabs = {
                { "OSC", "Oscillators, Pulse Width, Sub, Detune, Mono & Glide", SciTerms::Accents::kOsc },
                { "VCF", "Filter Topology (LP24/LP12/BP12/HP12), Cutoff, Resonance, Drive & Key/Vel Tracking", SciTerms::Accents::kVcf },
                { "ENV", "Amplitude (VCA) and Filter (VCF) ADSR Envelopes", SciTerms::Accents::kEnv },
                { "LFO", "Vibrato LFO, Analog Drift, Pitch Drop & Stereo Chorus/Spread", SciTerms::Accents::kLfo }
            };
            break;

        case mmg::SynthEngineType::FmElectricPiano:
            tabs = {
                { "OP",      "4-Operator FM Ratios, Modulation Index, Feedback, Decay, Tine & Bark", SciTerms::Accents::kOsc },
                { "VCF/ENV", "Filter Cutoff, Amplitude ADSR Envelope & Tremolo Rate/Depth", SciTerms::Accents::kVcf }
            };
            break;

        case mmg::SynthEngineType::WaveguidePluck:
            tabs = {
                { "STR", "Karplus-Strong String Damping, T60 Decay, Pick Position, Bridge Buzz & Body Resonator", SciTerms::Accents::kOsc }
            };
            break;

        case mmg::SynthEngineType::PhysicalDrumKit:
            for (int c = 0; c < kNumDrumCategories; ++c)
                tabs.push_back({ kDrumCategoryLabels[c], kDrumCategoryTooltips[c], AppColours::categoryDrums.getARGB() });
            break;

        case mmg::SynthEngineType::FormantEnsemble:
            tabs = {
                { "OSC/FORM", "Ensemble Oscillators, Detune & Parallel Vocal/String Formant Bank (F1/F2/Q/Body/Breath)", SciTerms::Accents::kOsc },
                { "ENV/LFO",  "Amplitude ADSR Envelope, Vibrato LFO & Ensemble Chorus Space", SciTerms::Accents::kEnv }
            };
            break;

        default:
            tabs = { { "OSC", "Oscillator controls", SciTerms::Accents::kOsc } };
            break;
    }

    visibleSubTabCount = juce::jmin(kMaxDeepSubTabs, static_cast<int>(tabs.size()));
    if (activeDeepSubTab < 0 || activeDeepSubTab >= visibleSubTabCount)
        activeDeepSubTab = 0;
    if (currentEngineType == mmg::SynthEngineType::PhysicalDrumKit)
        activeDrumCategory = juce::jlimit(0, kNumDrumCategories - 1, activeDeepSubTab);

    for (int i = 0; i < kMaxDeepSubTabs; ++i)
    {
        auto& btn = deepSubTabButtons[(size_t)i];
        if (i < visibleSubTabCount)
        {
            const auto& info = tabs[(size_t)i];
            const juce::Colour col(info.accentArgb);
            const bool isActive = (i == activeDeepSubTab);
            btn.setButtonText(info.label);
            btn.setTooltip(info.tooltip);
            btn.setColour(juce::TextButton::buttonColourId,
                          isActive ? col.withAlpha(0.30f) : AppColours::surfaceAlt);
            btn.setColour(juce::TextButton::textColourOffId,
                          isActive ? col.brighter(0.35f) : AppColours::textSecondary);
        }
    }

    populateDeepSlotsForCurrentTab();
    syncDeepSlotValuesFromState();
}

void ApolloSynthInspector::populateDeepSlotsForCurrentTab()
{
    std::vector<DeepSlotSpec> specs;
    specs.reserve(kMaxDeepSlots);

    const juce::Colour cOsc(SciTerms::Accents::kOsc);
    const juce::Colour cVcf(SciTerms::Accents::kVcf);
    const juce::Colour cEnv(SciTerms::Accents::kEnv);
    const juce::Colour cLfo(SciTerms::Accents::kLfo);
    const juce::Colour cDrum = AppColours::categoryDrums;

    auto addKnob = [&](const char* key,
                       const juce::String& label,
                       const juce::String& tooltip,
                       juce::Colour accent,
                       double minV,
                       double maxV,
                       double step,
                       double defV,
                       double skewMid,
                       const char* suffix,
                       int drumField = -1)
    {
        DeepSlotSpec s;
        s.paramKey = key;
        s.shortLabel = label;
        s.tooltip = tooltip;
        s.accent = accent;
        s.kind = DeepControlKind::Knob;
        s.minVal = minV;
        s.maxVal = maxV;
        s.step = step;
        s.defaultVal = defV;
        s.skewMidpoint = skewMid;
        s.valueSuffix = suffix;
        s.drumFieldIndex = drumField;
        specs.push_back(std::move(s));
    };

    auto addCombo = [&](const char* key,
                        const juce::String& label,
                        const juce::String& tooltip,
                        juce::Colour accent,
                        const juce::StringArray& choices,
                        double defV,
                        int drumField = -1)
    {
        DeepSlotSpec s;
        s.paramKey = key;
        s.shortLabel = label;
        s.tooltip = tooltip;
        s.accent = accent;
        s.kind = DeepControlKind::Combo;
        s.comboChoices = choices;
        s.defaultVal = defV;
        s.drumFieldIndex = drumField;
        specs.push_back(std::move(s));
    };

    auto addToggle = [&](const char* key,
                         const juce::String& label,
                         const juce::String& tooltip,
                         juce::Colour accent,
                         double defV)
    {
        DeepSlotSpec s;
        s.paramKey = key;
        s.shortLabel = label;
        s.tooltip = tooltip;
        s.accent = accent;
        s.kind = DeepControlKind::Toggle;
        s.defaultVal = defV;
        specs.push_back(std::move(s));
    };

    if (currentEngineType == mmg::SynthEngineType::VirtualAnalog)
    {
        if (activeDeepSubTab == 0) // OSC (10 controls)
        {
            addCombo("osc1Wave", "WAVE1", SciTerms::kSynthWave.tooltip, cOsc, makeOscWaveChoices(), 2.0);
            addKnob("osc1Mix", "MIX1", "Primary Oscillator 1 blend level (0 to 100%).", cOsc, 0.0, 1.0, 0.01, 0.70, 0.0, "");
            addKnob("osc1PulseWidth", SciTerms::displayLabel(SciTerms::kSynthPw), SciTerms::kSynthPw.tooltip, cOsc, 0.10, 0.90, 0.01, 0.50, 0.0, "");
            addCombo("osc2Wave", "WAVE2", "Secondary Oscillator 2 waveform shape (Sine, Triangle, Saw, Pulse).", cOsc, makeOscWaveChoices(), 1.0);
            addKnob("osc2Mix", "MIX2", SciTerms::kSynthOsc2.tooltip, cOsc, 0.0, 1.0, 0.01, 0.30, 0.0, "");
            addKnob("osc2SemitoneOffset", SciTerms::displayLabel(SciTerms::kSynthSemi), SciTerms::kSynthSemi.tooltip, cOsc, -24.0, 24.0, 1.0, 0.0, 0.0, " st");
            addKnob("osc2DetuneCents", SciTerms::displayLabel(SciTerms::kSynthDet), SciTerms::kSynthDet.tooltip, cOsc, -50.0, 50.0, 0.5, 0.0, 0.0, " c");
            addKnob("subSineMix", SciTerms::displayLabel(SciTerms::kSynthSubDb), SciTerms::kSynthSubDb.tooltip, cOsc, 0.0, 1.0, 0.01, 0.0, 0.0, "");
            addToggle("monophonic", "MONO", "Monophonic legato voice mode for leads and basslines.", cOsc, 0.0);
            addKnob("glideMs", SciTerms::displayLabel(SciTerms::kSynthGlideMs), SciTerms::kSynthGlideMs.tooltip, cLfo, 0.0, 500.0, 1.0, 0.0, 60.0, " ms");
        }
        else if (activeDeepSubTab == 1) // VCF (7 controls)
        {
            addCombo("filterMode", SciTerms::displayLabel(SciTerms::kSynthVcf), SciTerms::kSynthVcf.tooltip, cVcf, makeFilterModeChoices(), 0.0);
            addKnob("filterCutoffHz", SciTerms::displayLabel(SciTerms::kSynthFc), SciTerms::kSynthFc.tooltip, cVcf, 40.0, 20000.0, 1.0, 2200.0, 1200.0, " Hz");
            addKnob("filterResonance", SciTerms::displayLabel(SciTerms::kSynthQ), SciTerms::kSynthQ.tooltip, cVcf, 0.0, 0.95, 0.01, 0.20, 0.0, "");
            addKnob("filterDrive", SciTerms::displayLabel(SciTerms::kSynthDrvDb), SciTerms::kSynthDrvDb.tooltip, cVcf, 1.0, 4.0, 0.02, 1.15, 0.0, "x");
            addKnob("filterEnvDepthHz", SciTerms::displayLabel(SciTerms::kSynthEnvToFc), SciTerms::kSynthEnvToFc.tooltip, cVcf, -8000.0, 8000.0, 10.0, 800.0, 0.0, " Hz");
            addKnob("filterKeyTrack", SciTerms::displayLabel(SciTerms::kSynthKeyTrack), SciTerms::kSynthKeyTrack.tooltip, cVcf, 0.0, 1.0, 0.01, 0.45, 0.0, "");
            addKnob("velToFilter", "VEL" + SciTerms::symArrow() + "Fc", SciTerms::kSynthVelToVca.tooltip, cVcf, 0.0, 1.0, 0.01, 0.30, 0.0, "");
        }
        else if (activeDeepSubTab == 2) // ENV (8 controls: VCA ADSR + VCF ADSR)
        {
            addKnob("ampAttackSec", "VCA A", SciTerms::kSynthEnvA.tooltip, cEnv, 0.001, 2.0, 0.001, 0.010, 0.15, " s");
            addKnob("ampDecaySec", "VCA D", SciTerms::kSynthEnvD.tooltip, cEnv, 0.005, 4.0, 0.005, 0.200, 0.30, " s");
            addKnob("ampSustain", "VCA S", SciTerms::kSynthEnvS.tooltip, cEnv, 0.0, 1.0, 0.01, 0.80, 0.0, "");
            addKnob("ampReleaseSec", "VCA R", SciTerms::kSynthEnvR.tooltip, cEnv, 0.01, 5.0, 0.005, 0.250, 0.40, " s");
            addKnob("filterAttackSec", "VCF A", "Filter envelope attack time sweeping cutoff upward.", cVcf, 0.001, 2.0, 0.001, 0.015, 0.15, " s");
            addKnob("filterDecaySec", "VCF D", "Filter envelope decay time from peak cutoff to filter sustain.", cVcf, 0.005, 4.0, 0.005, 0.240, 0.30, " s");
            addKnob("filterSustain", "VCF S", "Filter envelope sustain depth held while a key is pressed.", cVcf, 0.0, 1.0, 0.01, 0.40, 0.0, "");
            addKnob("filterReleaseSec", "VCF R", "Filter envelope release time after note-off.", cVcf, 0.01, 5.0, 0.005, 0.220, 0.40, " s");
        }
        else // LFO (7 controls)
        {
            addKnob("lfoRateHz", SciTerms::displayLabel(SciTerms::kSynthLfoHz), SciTerms::kSynthLfoHz.tooltip, cLfo, 0.1, 20.0, 0.05, 5.0, 4.0, " Hz");
            addKnob("lfoDepth", SciTerms::displayLabel(SciTerms::kSynthModPct), SciTerms::kSynthModPct.tooltip, cLfo, 0.0, 2.0, 0.01, 0.15, 0.0, " st");
            addKnob("vibratoDelaySec", "DLY ms", "Delay time before vibrato LFO fades in after note onset.", cLfo, 0.0, 2.0, 0.01, 0.20, 0.30, " s");
            addKnob("analogDriftCents", "DRIFT " + SciTerms::symCents(), "Subtle per-voice analog pitch instability in cents for vintage warmth.", cLfo, 0.0, 25.0, 0.2, 2.0, 0.0, " c");
            addKnob("pitchDropSemitones", SciTerms::displayLabel(SciTerms::kSynthDropSt), SciTerms::kSynthDropSt.tooltip, cOsc, 0.0, 36.0, 0.5, 0.0, 0.0, " st");
            addKnob("stereoSpread", "WID %", "Per-voice stereo pan spread across the soundstage.", cLfo, 0.0, 1.0, 0.01, 0.25, 0.0, "");
            addKnob("chorusMix", SciTerms::displayLabel(SciTerms::kSynthSpace), SciTerms::kSynthSpace.tooltip, cLfo, 0.0, 1.0, 0.01, 0.20, 0.0, "");
        }
    }
    else if (currentEngineType == mmg::SynthEngineType::FmElectricPiano)
    {
        if (activeDeepSubTab == 0) // OP (8 controls)
        {
            addKnob("fmMod1Ratio", SciTerms::displayLabel(SciTerms::kSynthFmRatio), SciTerms::kSynthFmRatio.tooltip, cOsc, 0.5, 14.0, 0.05, 1.0, 3.0, "");
            addKnob("fmMod1Index", SciTerms::displayLabel(SciTerms::kSynthFmBeta), SciTerms::kSynthFmBeta.tooltip, cOsc, 0.0, 6.0, 0.02, 0.60, 0.0, "");
            addKnob("fmFeedback", "FB %", "Operator 1 self-feedback adding gritty electric piano bark and harmonics.", cOsc, 0.0, 1.0, 0.01, 0.0, 0.0, "");
            addKnob("fmMod1DecaySec", "DEC1", "Operator 1 modulator envelope decay time in seconds.", cEnv, 0.02, 4.0, 0.01, 0.80, 0.40, " s");
            addKnob("fmMod2Ratio", "OP2 r", "Secondary FM tine operator frequency ratio (bell harmonics).", cOsc, 0.5, 16.0, 0.05, 7.0, 4.0, "");
            addKnob("fmMod2Index", "OP2 " + SciTerms::symBeta(), "Secondary FM tine modulation index controlling metallic strike chime.", cOsc, 0.0, 6.0, 0.02, 0.30, 0.0, "");
            addKnob("fmTineMix", "TINE %", "Bell-like mechanical tine transient blend level.", cOsc, 0.0, 1.0, 0.01, 0.35, 0.0, "");
            addKnob("fmBarkMix", "BARK %", "Asymmetric pickup saturation adding vintage Rhodes/Wurlitzer bark.", cOsc, 0.0, 1.0, 0.01, 0.20, 0.0, "");
        }
        else // VCF/ENV (7 controls)
        {
            addKnob("filterCutoffHz", SciTerms::displayLabel(SciTerms::kSynthFc), SciTerms::kSynthFc.tooltip, cVcf, 40.0, 20000.0, 1.0, 6000.0, 1500.0, " Hz");
            addKnob("ampAttackSec", SciTerms::displayLabel(SciTerms::kSynthEnvA), SciTerms::kSynthEnvA.tooltip, cEnv, 0.001, 2.0, 0.001, 0.004, 0.15, " s");
            addKnob("ampDecaySec", SciTerms::displayLabel(SciTerms::kSynthEnvD), SciTerms::kSynthEnvD.tooltip, cEnv, 0.005, 4.0, 0.005, 1.20, 0.40, " s");
            addKnob("ampSustain", SciTerms::displayLabel(SciTerms::kSynthEnvS), SciTerms::kSynthEnvS.tooltip, cEnv, 0.0, 1.0, 0.01, 0.35, 0.0, "");
            addKnob("ampReleaseSec", SciTerms::displayLabel(SciTerms::kSynthEnvR), SciTerms::kSynthEnvR.tooltip, cEnv, 0.01, 5.0, 0.005, 0.28, 0.40, " s");
            addKnob("fmTremRateHz", "TREM Hz", "Stereo suitcase tremolo / autopan LFO rate in Hz.", cLfo, 0.1, 15.0, 0.05, 4.2, 3.5, " Hz");
            addKnob("fmTremDepth", "TREM %", "Stereo suitcase tremolo amplitude modulation depth.", cLfo, 0.0, 1.0, 0.01, 0.25, 0.0, "");
        }
    }
    else if (currentEngineType == mmg::SynthEngineType::WaveguidePluck)
    {
        // STR (7 controls)
        addKnob("wgDampingS", "DAMP", "Physical waveguide high-frequency string damping (darker vs brighter decay).", cOsc, 0.05, 0.95, 0.01, 0.28, 0.0, "");
        addKnob("wgT60Sec", SciTerms::displayLabel(SciTerms::kSynthT60), SciTerms::kSynthT60.tooltip, cEnv, 0.2, 8.0, 0.05, 2.5, 1.5, " s");
        addKnob("wgPickPos", SciTerms::displayLabel(SciTerms::kSynthPick), SciTerms::kSynthPick.tooltip, cOsc, 0.05, 0.50, 0.01, 0.18, 0.0, "");
        addKnob("wgBuzzMix", "BUZZ %", "Acoustic bridge/fret buzz nonlinearity blend.", cOsc, 0.0, 1.0, 0.01, 0.0, 0.0, "");
        addKnob("wgBody1Hz", "B1 Hz", "Primary acoustic wooden body resonator center frequency in Hz.", cVcf, 60.0, 600.0, 1.0, 98.0, 180.0, " Hz");
        addKnob("wgBody1Db", "B1 dB", "Primary acoustic wooden body resonator gain boost/cut in dB.", cVcf, -6.0, 12.0, 0.2, 4.0, 0.0, " dB");
        addKnob("chorusMix", SciTerms::displayLabel(SciTerms::kSynthSpace), SciTerms::kSynthSpace.tooltip, cLfo, 0.0, 1.0, 0.01, 0.15, 0.0, "");
    }
    else if (currentEngineType == mmg::SynthEngineType::PhysicalDrumKit)
    {
        // Per-category Drum Synth Tuner (7 controls)
        const juce::String catName(kDrumCategoryLabels[juce::jlimit(0, kNumDrumCategories - 1, activeDrumCategory)]);
        addCombo("drum_model", "MODEL",
                 catName + " synthesis model (Preset, Analog 808/909, Acoustic, or FM).",
                 cDrum, makeDrumModelChoices(), 0.0, 0);
        addKnob("drum_tune", "TUNE st",
                catName + " coarse pitch tuning in semitones (-12 to +12 st).",
                cOsc, -12.0, 12.0, 0.25, 0.0, 0.0, " st", 1);
        addKnob("drum_decay", "DEC %",
                catName + " decay time multiplier (0.25x tight to 4.0x booming).",
                cEnv, 0.25, 4.0, 0.02, 1.0, 1.0, "x", 2);
        addKnob("drum_snap", "SNAP %",
                catName + " attack transient punch, snare wire snap, or metallic strike intensity.",
                cDrum, 0.0, 1.0, 0.01, 0.50, 0.0, "", 3);
        addKnob("drum_tone", "Fc",
                catName + " filter tone brightness offset (-1.0 darker to +1.0 brighter).",
                cVcf, -1.0, 1.0, 0.02, 0.0, 0.0, "", 4);
        addKnob("drum_level", "LVL dB",
                catName + " per-category output trim level (-12 to +6 dB).",
                cDrum, -12.0, 6.0, 0.25, 0.0, 0.0, " dB", 5);
        addKnob("drum_pan", "PAN",
                catName + " stereo pan position (-1.0 Left to +1.0 Right).",
                cLfo, -1.0, 1.0, 0.02, 0.0, 0.0, "", 6);
    }
    else // FormantEnsemble
    {
        if (activeDeepSubTab == 0) // OSC/FORM (8 controls)
        {
            addCombo("osc1Wave", "WAVE1", SciTerms::kSynthWave.tooltip, cOsc, makeOscWaveChoices(), 2.0);
            addCombo("osc2Wave", "WAVE2", "Secondary ensemble oscillator waveform shape.", cOsc, makeOscWaveChoices(), 2.0);
            addKnob("osc2DetuneCents", SciTerms::displayLabel(SciTerms::kSynthDet), SciTerms::kSynthDet.tooltip, cOsc, -50.0, 50.0, 0.5, 6.0, 0.0, " c");
            addKnob("formantF1Hz", "F1 Hz", "Primary parallel formant resonator frequency F1 (150 to 1200 Hz).", cVcf, 150.0, 1200.0, 2.0, 300.0, 450.0, " Hz");
            addKnob("formantF2Hz", "F2 Hz", "Secondary parallel formant resonator frequency F2 (500 to 3500 Hz).", cVcf, 500.0, 3500.0, 5.0, 900.0, 1400.0, " Hz");
            addKnob("formantQ", SciTerms::displayLabel(SciTerms::kSynthQ), "Formant bandpass filter Q sharpness controlling vocal/bow resonance.", cVcf, 1.0, 12.0, 0.1, 4.5, 0.0, "");
            addKnob("formantBodyMix", "BODY %", "Warm low-mid instrument body blend beneath the formant bank.", cOsc, 0.0, 1.0, 0.01, 0.10, 0.0, "");
            addKnob("formantBreathMix", SciTerms::displayLabel(SciTerms::kSynthBreath), SciTerms::kSynthBreath.tooltip, cLfo, 0.0, 1.0, 0.01, 0.08, 0.0, "");
        }
        else // ENV/LFO (7 controls)
        {
            addKnob("ampAttackSec", SciTerms::displayLabel(SciTerms::kSynthEnvA), SciTerms::kSynthEnvA.tooltip, cEnv, 0.001, 2.0, 0.001, 0.20, 0.15, " s");
            addKnob("ampDecaySec", SciTerms::displayLabel(SciTerms::kSynthEnvD), SciTerms::kSynthEnvD.tooltip, cEnv, 0.005, 4.0, 0.005, 0.40, 0.30, " s");
            addKnob("ampSustain", SciTerms::displayLabel(SciTerms::kSynthEnvS), SciTerms::kSynthEnvS.tooltip, cEnv, 0.0, 1.0, 0.01, 0.85, 0.0, "");
            addKnob("ampReleaseSec", SciTerms::displayLabel(SciTerms::kSynthEnvR), SciTerms::kSynthEnvR.tooltip, cEnv, 0.01, 5.0, 0.005, 0.55, 0.40, " s");
            addKnob("lfoRateHz", SciTerms::displayLabel(SciTerms::kSynthLfoHz), SciTerms::kSynthLfoHz.tooltip, cLfo, 0.1, 20.0, 0.05, 5.2, 4.0, " Hz");
            addKnob("lfoDepth", SciTerms::displayLabel(SciTerms::kSynthModPct), SciTerms::kSynthModPct.tooltip, cLfo, 0.0, 2.0, 0.01, 0.16, 0.0, " st");
            addKnob("chorusMix", SciTerms::displayLabel(SciTerms::kSynthSpace), SciTerms::kSynthSpace.tooltip, cLfo, 0.0, 1.0, 0.01, 0.35, 0.0, "");
        }
    }

    visibleDeepSlotCount = juce::jmin(kMaxDeepSlots, static_cast<int>(specs.size()));

    const juce::ScopedValueSetter<bool> updateGuard(isUpdatingControls, true);
    for (int i = 0; i < kMaxDeepSlots; ++i)
    {
        auto& slot = deepSlots[(size_t)i];
        if (i >= visibleDeepSlotCount)
        {
            slot.active = false;
            slot.dragging = false;
            continue;
        }

        slot.active = true;
        slot.dragging = false;
        slot.spec = specs[(size_t)i];

        slot.label.setText(slot.spec.shortLabel, juce::dontSendNotification);
        slot.label.setColour(juce::Label::textColourId, slot.spec.accent.withAlpha(0.92f));
        slot.label.setTooltip(slot.spec.tooltip);

        if (slot.spec.kind == DeepControlKind::Knob)
        {
            slot.slider.setRange(slot.spec.minVal, slot.spec.maxVal, slot.spec.step);
            if (slot.spec.skewMidpoint > slot.spec.minVal && slot.spec.skewMidpoint < slot.spec.maxVal)
                slot.slider.setSkewFactorFromMidPoint(slot.spec.skewMidpoint);
            else
                slot.slider.setSkewFactor(1.0);
            slot.slider.setDoubleClickReturnValue(true, slot.spec.defaultVal);
            slot.slider.setTextValueSuffix(slot.spec.valueSuffix);
            slot.slider.setColour(juce::Slider::rotarySliderFillColourId, slot.spec.accent);
            slot.slider.setTooltip(slot.spec.tooltip);
        }
        else if (slot.spec.kind == DeepControlKind::Combo)
        {
            slot.combo.clear(juce::dontSendNotification);
            for (int c = 0; c < slot.spec.comboChoices.size(); ++c)
                slot.combo.addItem(slot.spec.comboChoices[c], c + 1);
            slot.combo.setColour(juce::ComboBox::outlineColourId, slot.spec.accent.withAlpha(0.75f));
            slot.combo.setTooltip(slot.spec.tooltip);
        }
        else // Toggle
        {
            slot.toggle.setButtonText(slot.spec.shortLabel);
            slot.toggle.setColour(juce::TextButton::buttonOnColourId, slot.spec.accent);
            slot.toggle.setColour(juce::TextButton::textColourOnId, juce::Colours::black);
            slot.toggle.setTooltip(slot.spec.tooltip);
        }
    }
}

void ApolloSynthInspector::syncDeepSlotValuesFromState()
{
    const juce::ScopedValueSetter<bool> updateGuard(isUpdatingControls, true);

    const auto& drumCat = drumCategories[(size_t)juce::jlimit(0, kNumDrumCategories - 1, activeDrumCategory)];

    for (int i = 0; i < visibleDeepSlotCount; ++i)
    {
        auto& slot = deepSlots[(size_t)i];
        if (!slot.active)
            continue;

        if (slot.spec.drumFieldIndex >= 0)
        {
            switch (slot.spec.drumFieldIndex)
            {
                case 0: // model: -1..2 -> combo ID 1..4
                    slot.combo.setSelectedId(juce::jlimit(1, 4, drumCat.model + 2), juce::dontSendNotification);
                    break;
                case 1:
                    slot.slider.setValue(static_cast<double>(drumCat.tuneSemi), juce::dontSendNotification);
                    break;
                case 2:
                    slot.slider.setValue(static_cast<double>(drumCat.decayScale), juce::dontSendNotification);
                    break;
                case 3:
                    slot.slider.setValue(static_cast<double>(drumCat.snapAmt < 0.0f ? 0.50f : drumCat.snapAmt),
                                         juce::dontSendNotification);
                    break;
                case 4:
                    slot.slider.setValue(static_cast<double>(drumCat.toneOffset), juce::dontSendNotification);
                    break;
                case 5:
                    slot.slider.setValue(static_cast<double>(drumCat.levelDb), juce::dontSendNotification);
                    break;
                case 6:
                    slot.slider.setValue(static_cast<double>(drumCat.pan > 1.5f ? 0.0f : drumCat.pan),
                                         juce::dontSendNotification);
                    break;
                default:
                    break;
            }
            continue;
        }

        const float val = getDeepParamValue(slot.spec.paramKey, static_cast<float>(slot.spec.defaultVal));
        if (slot.spec.kind == DeepControlKind::Knob)
        {
            slot.slider.setValue(juce::jlimit(slot.spec.minVal, slot.spec.maxVal, static_cast<double>(val)),
                                 juce::dontSendNotification);
        }
        else if (slot.spec.kind == DeepControlKind::Combo)
        {
            const int choiceIdx = juce::jlimit(0, juce::jmax(0, slot.spec.comboChoices.size() - 1),
                                               juce::roundToInt(val));
            slot.combo.setSelectedId(choiceIdx + 1, juce::dontSendNotification);
        }
        else // Toggle
        {
            slot.toggle.setToggleState(val >= 0.5f, juce::dontSendNotification);
        }
    }
}

void ApolloSynthInspector::handleDeepSlotLiveChange(int slotIdx)
{
    if (slotIdx < 0 || slotIdx >= visibleDeepSlotCount)
        return;

    auto& slot = deepSlots[(size_t)slotIdx];
    if (!slot.active)
        return;

    if (slot.spec.drumFieldIndex >= 0)
    {
        auto& cat = drumCategories[(size_t)juce::jlimit(0, kNumDrumCategories - 1, activeDrumCategory)];
        switch (slot.spec.drumFieldIndex)
        {
            case 0:
                cat.model = juce::jlimit(-1, 2, slot.combo.getSelectedId() - 2);
                break;
            case 1:
                cat.tuneSemi = static_cast<float>(slot.slider.getValue());
                break;
            case 2:
                cat.decayScale = static_cast<float>(slot.slider.getValue());
                break;
            case 3:
                cat.snapAmt = static_cast<float>(slot.slider.getValue());
                break;
            case 4:
                cat.toneOffset = static_cast<float>(slot.slider.getValue());
                break;
            case 5:
                cat.levelDb = static_cast<float>(slot.slider.getValue());
                break;
            case 6:
                cat.pan = static_cast<float>(slot.slider.getValue());
                break;
            default:
                break;
        }
        fireDrumCategoryCallback(false);
        return;
    }

    float val = 0.0f;
    if (slot.spec.kind == DeepControlKind::Knob)
        val = static_cast<float>(slot.slider.getValue());
    else if (slot.spec.kind == DeepControlKind::Combo)
        val = static_cast<float>(juce::jmax(0, slot.combo.getSelectedId() - 1));
    else
        val = slot.toggle.getToggleState() ? 1.0f : 0.0f;

    deepParamValues[toLowerKey(slot.spec.paramKey).toStdString()] = val;

    if (onDeepParamLiveChanged)
        onDeepParamLiveChanged(boundTrackIndex, slot.spec.paramKey, val);
}

void ApolloSynthInspector::handleDeepSlotCommitted(int slotIdx)
{
    if (slotIdx < 0 || slotIdx >= visibleDeepSlotCount)
        return;

    auto& slot = deepSlots[(size_t)slotIdx];
    if (!slot.active)
        return;

    if (slot.spec.drumFieldIndex >= 0)
    {
        fireDrumCategoryCallback(true);
        return;
    }

    float val = 0.0f;
    if (slot.spec.kind == DeepControlKind::Knob)
        val = static_cast<float>(slot.slider.getValue());
    else if (slot.spec.kind == DeepControlKind::Combo)
        val = static_cast<float>(juce::jmax(0, slot.combo.getSelectedId() - 1));
    else
        val = slot.toggle.getToggleState() ? 1.0f : 0.0f;

    deepParamValues[toLowerKey(slot.spec.paramKey).toStdString()] = val;

    if (onDeepParamCommitted)
        onDeepParamCommitted(boundTrackIndex, slot.spec.paramKey, val);
}

void ApolloSynthInspector::fireDrumCategoryCallback(bool commit)
{
    const int idx = juce::jlimit(0, kNumDrumCategories - 1, activeDrumCategory);
    const auto& cat = drumCategories[(size_t)idx];
    if (!commit)
    {
        if (onDrumCategoryChanged)
        {
            onDrumCategoryChanged(boundTrackIndex, idx, cat.model, cat.tuneSemi,
                                  cat.decayScale, cat.snapAmt, cat.toneOffset,
                                  cat.levelDb, cat.pan);
        }
    }
    else
    {
        if (onDrumCategoryCommitted)
        {
            onDrumCategoryCommitted(boundTrackIndex, idx, cat.model, cat.tuneSemi,
                                    cat.decayScale, cat.snapAmt, cat.toneOffset,
                                    cat.levelDb, cat.pan);
        }
    }
}

int ApolloSynthInspector::getAuditionMidiNoteForDrumCategory(int catIndex) const noexcept
{
    return kDrumCategoryAuditionNotes[juce::jlimit(0, kNumDrumCategories - 1, catIndex)];
}

int ApolloSynthInspector::getCurrentAuditionMidiNote() const noexcept
{
    if (!basicMode && currentEngineType == mmg::SynthEngineType::PhysicalDrumKit)
        return getAuditionMidiNoteForDrumCategory(activeDrumCategory);
    return 60;
}

bool ApolloSynthInspector::shouldAuditionUseChordMode(bool holdMode) const noexcept
{
    if (!holdMode)
        return false;
    if (!basicMode && currentEngineType == mmg::SynthEngineType::PhysicalDrumKit)
        return false;
    return true;
}

void ApolloSynthInspector::updateAuditionButtonStyles()
{
    const juce::Colour accent = basicMode ? getBasicEngineAccentColour()
                                          : getEngineAccentColour(currentEngineType);

    auditionButton.setColour(juce::TextButton::buttonColourId, accent.withAlpha(0.24f));
    auditionButton.setColour(juce::TextButton::buttonOnColourId, accent.withAlpha(0.85f));
    auditionButton.setColour(juce::TextButton::textColourOffId, accent.brighter(0.35f));
    auditionButton.setColour(juce::TextButton::textColourOnId, juce::Colours::black);

    holdButton.setToggleState(auditionHolding, juce::dontSendNotification);
    holdButton.setColour(juce::TextButton::buttonColourId,
                         auditionHolding ? AppColours::mpcAccent.withAlpha(0.92f)
                                         : AppColours::surfaceAlt);
    holdButton.setColour(juce::TextButton::buttonOnColourId,
                         AppColours::mpcAccent.withAlpha(0.92f));
    holdButton.setColour(juce::TextButton::textColourOffId,
                         auditionHolding ? juce::Colours::black : AppColours::textPrimary);
    holdButton.setColour(juce::TextButton::textColourOnId, juce::Colours::black);
}

} // namespace UI
