/*
  ==============================================================================

    GrandInstrumentDesignerComponent.cpp

    Implementation of Apollo's Grand Instrument Designer JUCE workbench.
    Pure ASCII C++17 (MSVC-safe).

  ==============================================================================
*/

#include "GrandInstrumentDesignerComponent.h"
#include "../Audio/InstrumentCatalog.h"

namespace UI
{

namespace
{
    const juce::Colour kBgCanvas       { 0xFF141821 };
    const juce::Colour kPanelBg        { 0xFF1B212E };
    const juce::Colour kPanelBorder    { 0xFF2E384D };
    const juce::Colour kAccentTeal     { 0xFF5AD2C5 };
    const juce::Colour kAccentAmber    { 0xFFF3B86C };
    const juce::Colour kAccentViolet   { 0xFFA694F5 };
    const juce::Colour kTextPrimary    { 0xFFF1F5F9 };
    const juce::Colour kTextMuted      { 0xFF94A3B8 };

    struct GmProgramChoice
    {
        int program;
        const char* label;
    };

    const std::array<GmProgramChoice, 32> kCuratedGmPrograms {{
        { 0,   "GM 000 - Acoustic Grand Piano" },
        { 1,   "GM 001 - Bright Acoustic Piano" },
        { 4,   "GM 004 - Electric Piano 1 (Rhodes)" },
        { 5,   "GM 005 - Electric Piano 2 (DX)" },
        { 7,   "GM 007 - Clavinet" },
        { 11,  "GM 011 - Vibraphone" },
        { 12,  "GM 012 - Marimba" },
        { 16,  "GM 016 - Drawbar Organ" },
        { 19,  "GM 019 - Church Organ" },
        { 24,  "GM 024 - Nylon Acoustic Guitar" },
        { 25,  "GM 025 - Steel Acoustic Guitar" },
        { 26,  "GM 026 - Jazz Electric Guitar" },
        { 27,  "GM 027 - Clean Electric Guitar" },
        { 32,  "GM 032 - Acoustic Upright Bass" },
        { 33,  "GM 033 - Electric Finger Bass" },
        { 35,  "GM 035 - Fretless Bass" },
        { 40,  "GM 040 - Solo Violin" },
        { 42,  "GM 042 - Solo Cello" },
        { 46,  "GM 046 - Orchestral Harp" },
        { 48,  "GM 048 - String Ensemble 1" },
        { 49,  "GM 049 - Slow Strings" },
        { 52,  "GM 052 - Choir Aahs" },
        { 56,  "GM 056 - Solo Trumpet" },
        { 57,  "GM 057 - Trombone" },
        { 60,  "GM 060 - French Horn" },
        { 61,  "GM 061 - Brass Section" },
        { 65,  "GM 065 - Alto Sax" },
        { 66,  "GM 066 - Tenor Sax" },
        { 73,  "GM 073 - Concert Flute" },
        { 89,  "GM 089 - Warm Pad" },
        { 105, "GM 105 - Banjo / Pluck" },
        { 107, "GM 107 - Koto / Krar Tail" }
    }};

    void styleSmallButton(juce::TextButton& btn, juce::Colour bg, juce::Colour fg, const juce::String& tip)
    {
        btn.setColour(juce::TextButton::buttonColourId, bg);
        btn.setColour(juce::TextButton::buttonOnColourId, bg.brighter(0.22f));
        btn.setColour(juce::TextButton::textColourOffId, fg);
        btn.setColour(juce::TextButton::textColourOnId, fg);
        btn.setTooltip(tip);
    }

    void styleCombo(juce::ComboBox& cb, const juce::String& tip)
    {
        cb.setColour(juce::ComboBox::backgroundColourId, juce::Colour(0xFF111620));
        cb.setColour(juce::ComboBox::outlineColourId, kPanelBorder);
        cb.setColour(juce::ComboBox::textColourId, kTextPrimary);
        cb.setColour(juce::ComboBox::arrowColourId, kAccentTeal);
        cb.setTooltip(tip);
    }
}

//==============================================================================
GrandInstrumentDesignerComponent::GrandInstrumentDesignerComponent()
{
    scopeSamples.fill(0.0f);

    const auto factory = mmg::HybridInstrumentPatch::getBuiltInFactoryPatches();
    currentPatch = factory.empty() ? mmg::HybridInstrumentPatch() : factory.front();
    baselinePatchA = currentPatch;

    titleLabel.setText("Grand Instrument Designer", juce::dontSendNotification);
    titleLabel.setFont(juce::Font(juce::FontOptions(15.0f, juce::Font::bold)));
    titleLabel.setColour(juce::Label::textColourId, kTextPrimary);
    addAndMakeVisible(titleLabel);

    styleCombo(templateCombo, "Load a built-in acoustic archetype or saved user .apollo_inst patch");
    templateCombo.onChange = [this]()
    {
        if (updatingUi) return;
        const int idx = templateCombo.getSelectedItemIndex();
        if (idx >= 0 && idx < static_cast<int>(templateCatalog.size()))
        {
            setPatch(templateCatalog[static_cast<size_t>(idx)], true);
            emitCommittedChange();
            setStatusText("Loaded template: " + currentPatch.displayName);
        }
    };
    addAndMakeVisible(templateCombo);

    nameEditor.setColour(juce::TextEditor::backgroundColourId, juce::Colour(0xFF111620));
    nameEditor.setColour(juce::TextEditor::outlineColourId, kPanelBorder);
    nameEditor.setColour(juce::TextEditor::textColourId, kTextPrimary);
    nameEditor.setTooltip("Custom instrument name (used when saving .apollo_inst)");
    nameEditor.onTextChange = [this]()
    {
        if (updatingUi) return;
        const auto txt = nameEditor.getText().trim();
        if (txt.isNotEmpty())
        {
            currentPatch.displayName = txt.substring(0, 80);
            if (!currentPatch.id.startsWithIgnoreCase("user_inst:"))
                currentPatch.id = "user_inst:" + mmg::HybridInstrumentPatch::slugify(currentPatch.displayName);
        }
    };
    addAndMakeVisible(nameEditor);

    styleCombo(familyCombo, "Instrument catalog family");
    const juce::StringArray families { "Keys", "Strings", "Guitar", "Bass", "Brass", "Lead", "Pad", "World", "Drums", "FX" };
    for (int i = 0; i < families.size(); ++i)
        familyCombo.addItem(families[i], i + 1);
    familyCombo.onChange = [this]()
    {
        if (updatingUi) return;
        currentPatch.family = familyCombo.getText();
        emitCommittedChange();
    };
    addAndMakeVisible(familyCombo);

    styleSmallButton(compareBtn, juce::Colour(0xFF232C3F), kTextPrimary, "Toggle A/B compare against baseline patch");
    compareBtn.onClick = [this]() { toggleCompareForTest(); };
    addAndMakeVisible(compareBtn);

    styleSmallButton(auditionNoteBtn, juce::Colour(0xFF1D4245), kAccentTeal, "Audition single C4 note");
    auditionNoteBtn.onClick = [this]()
    {
        if (onAuditionRequested)
            onAuditionRequested(60, false, false);
    };
    addAndMakeVisible(auditionNoteBtn);

    styleSmallButton(auditionChordBtn, juce::Colour(0xFF1D4245), kAccentTeal, "Audition velocity-sensitive triad");
    auditionChordBtn.onClick = [this]()
    {
        if (onAuditionRequested)
            onAuditionRequested(60, true, false);
    };
    addAndMakeVisible(auditionChordBtn);

    styleSmallButton(auditionRrBtn, juce::Colour(0xFF2D2745), kAccentViolet, "Audition 4-note round-robin micro-variation test");
    auditionRrBtn.onClick = [this]()
    {
        if (onAuditionRequested)
            onAuditionRequested(60, false, true);
    };
    addAndMakeVisible(auditionRrBtn);

    styleSmallButton(saveCatalogBtn, juce::Colour(0xFF3E301D), kAccentAmber, "Save custom .apollo_inst to ~/.apollo/instruments and index in Catalog");
    saveCatalogBtn.onClick = [this]() { triggerSaveForTest(); };
    addAndMakeVisible(saveCatalogBtn);

    // Layer tabs
    for (int i = 0; i < 4; ++i)
    {
        auto& btn = layerTabButtons[static_cast<size_t>(i)];
        btn.setButtonText("Layer " + juce::String(i + 1));
        styleSmallButton(btn, juce::Colour(0xFF202838), kTextPrimary, "Select Layer " + juce::String(i + 1));
        btn.onClick = [this, i]()
        {
            if (i < static_cast<int>(currentPatch.layers.size()))
            {
                selectedLayerIndex = i;
                syncLayerEditorFromPatch();
                repaint();
            }
        };
        addAndMakeVisible(btn);
    }

    styleSmallButton(addLayerBtn, juce::Colour(0xFF1F363B), kAccentTeal, "Add a new hybrid layer (up to 4)");
    addLayerBtn.onClick = [this]() { addLayerForTest(); };
    addAndMakeVisible(addLayerBtn);

    styleSmallButton(removeLayerBtn, juce::Colour(0xFF3A2228), juce::Colour(0xFFFCA5A5), "Remove selected layer (minimum 1)");
    removeLayerBtn.onClick = [this]() { removeSelectedLayerForTest(); };
    addAndMakeVisible(removeLayerBtn);

    layerEnabledToggle.setColour(juce::ToggleButton::textColourId, kTextPrimary);
    layerEnabledToggle.setColour(juce::ToggleButton::tickColourId, kAccentTeal);
    layerEnabledToggle.onClick = [this]()
    {
        if (updatingUi || selectedLayerIndex >= static_cast<int>(currentPatch.layers.size())) return;
        currentPatch.layers[static_cast<size_t>(selectedLayerIndex)].enabled = layerEnabledToggle.getToggleState();
        emitCommittedChange();
    };
    addAndMakeVisible(layerEnabledToggle);

    layerSoloToggle.setColour(juce::ToggleButton::textColourId, kAccentAmber);
    layerSoloToggle.setColour(juce::ToggleButton::tickColourId, kAccentAmber);
    layerSoloToggle.onClick = [this]()
    {
        if (updatingUi || selectedLayerIndex >= static_cast<int>(currentPatch.layers.size())) return;
        currentPatch.layers[static_cast<size_t>(selectedLayerIndex)].solo = layerSoloToggle.getToggleState();
        emitCommittedChange();
    };
    addAndMakeVisible(layerSoloToggle);

    styleCombo(sourceKindCombo, "Layer sound engine source (Apollo 5-engine DSP or bundled FluidR3 GM SF2)");
    sourceKindCombo.addItem("Apollo DSP Synth", 1);
    sourceKindCombo.addItem("FluidR3 GM SF2", 2);
    sourceKindCombo.onChange = [this]()
    {
        if (updatingUi || selectedLayerIndex >= static_cast<int>(currentPatch.layers.size())) return;
        auto& layer = currentPatch.layers[static_cast<size_t>(selectedLayerIndex)];
        layer.sourceKind = (sourceKindCombo.getSelectedId() == 2)
            ? mmg::HybridSourceKind::Sf2Gm
            : mmg::HybridSourceKind::ApolloSynth;
        populateSourcePresetCombo(layer.sourceKind);
        emitCommittedChange();
    };
    addAndMakeVisible(sourceKindCombo);

    styleCombo(sourcePresetCombo, "Select Apollo DSP synth preset or GM SoundFont program for this layer");
    sourcePresetCombo.onChange = [this]()
    {
        if (updatingUi || selectedLayerIndex >= static_cast<int>(currentPatch.layers.size())) return;
        auto& layer = currentPatch.layers[static_cast<size_t>(selectedLayerIndex)];
        if (layer.sourceKind == mmg::HybridSourceKind::Sf2Gm)
        {
            const int idx = sourcePresetCombo.getSelectedItemIndex();
            if (idx >= 0 && idx < static_cast<int>(kCuratedGmPrograms.size()))
            {
                layer.sf2Bank = 0;
                layer.sf2Program = kCuratedGmPrograms[static_cast<size_t>(idx)].program;
            }
        }
        else
        {
            const auto idText = sourcePresetCombo.getText().upToFirstOccurrenceOf(" - ", false, false).trim();
            if (idText.isNotEmpty())
                layer.presetId = idText;
        }
        emitCommittedChange();
    };
    addAndMakeVisible(sourcePresetCombo);

    // Layer sliders
    setupRotarySlider(layerLevelSlider, layerLevelLabel, "Level", -36.0, 12.0, 0.5, " dB", [this](float v)
    {
        if (selectedLayerIndex < static_cast<int>(currentPatch.layers.size()))
            currentPatch.layers[static_cast<size_t>(selectedLayerIndex)].levelDb = v;
    });
    setupRotarySlider(layerPanSlider, layerPanLabel, "Pan", -1.0, 1.0, 0.02, "", [this](float v)
    {
        if (selectedLayerIndex < static_cast<int>(currentPatch.layers.size()))
            currentPatch.layers[static_cast<size_t>(selectedLayerIndex)].pan = v;
    });
    setupRotarySlider(layerTransposeSlider, layerTransposeLabel, "Trans", -24.0, 24.0, 1.0, " st", [this](float v)
    {
        if (selectedLayerIndex < static_cast<int>(currentPatch.layers.size()))
            currentPatch.layers[static_cast<size_t>(selectedLayerIndex)].transposeSemi = static_cast<int>(std::lround(v));
    });
    setupRotarySlider(layerDetuneSlider, layerDetuneLabel, "Detune", -50.0, 50.0, 0.5, " c", [this](float v)
    {
        if (selectedLayerIndex < static_cast<int>(currentPatch.layers.size()))
            currentPatch.layers[static_cast<size_t>(selectedLayerIndex)].detuneCents = v;
    });
    setupRotarySlider(layerLowNoteSlider, layerLowNoteLabel, "LowKey", 0.0, 127.0, 1.0, "", [this](float v)
    {
        if (selectedLayerIndex < static_cast<int>(currentPatch.layers.size()))
        {
            auto& l = currentPatch.layers[static_cast<size_t>(selectedLayerIndex)];
            l.lowNote = juce::jmin(static_cast<int>(v), l.highNote);
        }
    });
    setupRotarySlider(layerHighNoteSlider, layerHighNoteLabel, "HiKey", 0.0, 127.0, 1.0, "", [this](float v)
    {
        if (selectedLayerIndex < static_cast<int>(currentPatch.layers.size()))
        {
            auto& l = currentPatch.layers[static_cast<size_t>(selectedLayerIndex)];
            l.highNote = juce::jmax(static_cast<int>(v), l.lowNote);
        }
    });
    setupRotarySlider(layerLowVelSlider, layerLowVelLabel, "LowVel", 1.0, 127.0, 1.0, "", [this](float v)
    {
        if (selectedLayerIndex < static_cast<int>(currentPatch.layers.size()))
        {
            auto& l = currentPatch.layers[static_cast<size_t>(selectedLayerIndex)];
            l.lowVel = juce::jmin(static_cast<int>(v), l.highVel);
        }
    });
    setupRotarySlider(layerHighVelSlider, layerHighVelLabel, "HiVel", 1.0, 127.0, 1.0, "", [this](float v)
    {
        if (selectedLayerIndex < static_cast<int>(currentPatch.layers.size()))
        {
            auto& l = currentPatch.layers[static_cast<size_t>(selectedLayerIndex)];
            l.highVel = juce::jmax(static_cast<int>(v), l.lowVel);
        }
    });
    setupRotarySlider(layerVelXfadeSlider, layerVelXfadeLabel, "XFade", 0.0, 64.0, 1.0, "", [this](float v)
    {
        if (selectedLayerIndex < static_cast<int>(currentPatch.layers.size()))
            currentPatch.layers[static_cast<size_t>(selectedLayerIndex)].velCrossfade = static_cast<int>(v);
    });
    setupRotarySlider(layerCutoffSlider, layerCutoffLabel, "Cutoff", 120.0, 20000.0, 20.0, " Hz", [this](float v)
    {
        if (selectedLayerIndex < static_cast<int>(currentPatch.layers.size()))
            currentPatch.layers[static_cast<size_t>(selectedLayerIndex)].filterCutoffHz = v;
    });
    layerCutoffSlider.setSkewFactorFromMidPoint(2400.0);
    setupRotarySlider(layerResoSlider, layerResoLabel, "Reso", 0.0, 0.9, 0.01, "", [this](float v)
    {
        if (selectedLayerIndex < static_cast<int>(currentPatch.layers.size()))
            currentPatch.layers[static_cast<size_t>(selectedLayerIndex)].filterResonance = v;
    });

    // Articulation & Expression Deck
    styleCombo(legatoModeCombo, "Polyphonic, Monophonic, or Legato smooth pitch-glide mode");
    legatoModeCombo.addItem("Poly", 1);
    legatoModeCombo.addItem("Mono", 2);
    legatoModeCombo.addItem("Legato", 3);
    legatoModeCombo.onChange = [this]()
    {
        if (updatingUi) return;
        const int id = legatoModeCombo.getSelectedId();
        currentPatch.articulation.legatoMode = (id == 2) ? mmg::LegatoMode::Mono
            : (id == 3) ? mmg::LegatoMode::Legato : mmg::LegatoMode::Poly;
        emitCommittedChange();
    };
    addAndMakeVisible(legatoModeCombo);

    retriggerLegatoToggle.setColour(juce::ToggleButton::textColourId, kTextPrimary);
    retriggerLegatoToggle.setColour(juce::ToggleButton::tickColourId, kAccentViolet);
    retriggerLegatoToggle.onClick = [this]()
    {
        if (updatingUi) return;
        currentPatch.articulation.retriggerOnLegato = retriggerLegatoToggle.getToggleState();
        emitCommittedChange();
    };
    addAndMakeVisible(retriggerLegatoToggle);

    setupRotarySlider(portamentoSlider, portamentoLabel, "Glide", 0.0, 600.0, 1.0, " ms", [this](float v)
    { currentPatch.articulation.portamentoMs = v; });
    setupRotarySlider(vibRateSlider, vibRateLabel, "VibHz", 0.5, 10.0, 0.1, " Hz", [this](float v)
    { currentPatch.articulation.vibratoRateHz = v; });
    setupRotarySlider(vibDepthSlider, vibDepthLabel, "VibDep", 0.0, 60.0, 0.5, " c", [this](float v)
    { currentPatch.articulation.vibratoDepthCents = v; });
    setupRotarySlider(vibDelaySlider, vibDelayLabel, "VibDly", 0.0, 1200.0, 10.0, " ms", [this](float v)
    { currentPatch.articulation.vibratoDelayMs = v; });
    setupRotarySlider(vibModWheelSlider, vibModWheelLabel, "ModVib", 0.0, 80.0, 1.0, " c", [this](float v)
    { currentPatch.articulation.vibratoModWheelDepthCents = v; });

    styleCombo(releaseNoiseCombo, "Acoustic key-release transient texture on note-off");
    releaseNoiseCombo.addItem("Release: Off", 1);
    releaseNoiseCombo.addItem("Piano Damper", 2);
    releaseNoiseCombo.addItem("Fret Lift", 3);
    releaseNoiseCombo.addItem("Key Click", 4);
    releaseNoiseCombo.addItem("Woodwind Pad", 5);
    releaseNoiseCombo.addItem("Bow Air", 6);
    releaseNoiseCombo.onChange = [this]()
    {
        if (updatingUi) return;
        const int idx = juce::jlimit(0, 5, releaseNoiseCombo.getSelectedId() - 1);
        currentPatch.articulation.releaseNoiseType = static_cast<mmg::ReleaseNoiseType>(idx);
        emitCommittedChange();
    };
    addAndMakeVisible(releaseNoiseCombo);

    setupRotarySlider(releaseLevelSlider, releaseLevelLabel, "RelLvl", 0.0, 1.0, 0.01, "", [this](float v)
    { currentPatch.articulation.releaseNoiseLevel = v; });
    setupRotarySlider(releaseToneSlider, releaseToneLabel, "RelTon", 0.0, 1.0, 0.01, "", [this](float v)
    { currentPatch.articulation.releaseNoiseTone = v; });

    setupRotarySlider(rrDepthSlider, rrDepthLabel, "RR Mix", 0.0, 1.0, 0.01, "", [this](float v)
    { currentPatch.articulation.roundRobinDepth = v; });
    setupRotarySlider(rrPitchSlider, rrPitchLabel, "RR Pit", 0.0, 12.0, 0.2, " c", [this](float v)
    { currentPatch.articulation.roundRobinPitchCents = v; });
    setupRotarySlider(rrBrightSlider, rrBrightLabel, "RR Brt", 0.0, 25.0, 0.5, "%", [this](float v)
    { currentPatch.articulation.roundRobinBrightnessPct = v; });
    setupRotarySlider(rrLevelSlider, rrLevelLabel, "RR Lvl", 0.0, 2.5, 0.05, " dB", [this](float v)
    { currentPatch.articulation.roundRobinLevelDb = v; });

    // Body Resonator & Master
    styleCombo(bodyPresetCombo, "Acoustic body cavity / soundboard resonator preset");
    bodyPresetCombo.addItem("Body: Off", 1);
    bodyPresetCombo.addItem("Concert Soundboard", 2);
    bodyPresetCombo.addItem("Wooden Guitar Box", 3);
    bodyPresetCombo.addItem("Wooden Bass Box", 4);
    bodyPresetCombo.addItem("Brass Bell", 5);
    bodyPresetCombo.addItem("Tine Cabinet", 6);
    bodyPresetCombo.addItem("Chamber Hall", 7);
    bodyPresetCombo.addItem("Krar Bowl", 8);
    bodyPresetCombo.addItem("Custom", 9);
    bodyPresetCombo.onChange = [this]()
    {
        if (updatingUi) return;
        const int idx = juce::jlimit(0, 8, bodyPresetCombo.getSelectedId() - 1);
        const auto preset = static_cast<mmg::BodyResonatorPreset>(idx);
        if (preset != mmg::BodyResonatorPreset::Custom)
        {
            const float keepMix = (preset == mmg::BodyResonatorPreset::Off)
                ? 0.0f
                : (currentPatch.bodyResonator.mix > 0.05f ? currentPatch.bodyResonator.mix : 0.42f);
            currentPatch.bodyResonator = mmg::BodyResonatorSpec::fromPreset(preset, keepMix);
            syncBodyResonatorFromPatch();
        }
        else
        {
            currentPatch.bodyResonator.preset = mmg::BodyResonatorPreset::Custom;
        }
        emitCommittedChange();
    };
    addAndMakeVisible(bodyPresetCombo);

    setupRotarySlider(bodyMixSlider, bodyMixLabel, "BodyMix", 0.0, 1.0, 0.01, "", [this](float v)
    { currentPatch.bodyResonator.mix = v; });
    setupRotarySlider(masterGainSlider, masterGainLabel, "Master", -18.0, 9.0, 0.5, " dB", [this](float v)
    { currentPatch.masterGainDb = v; });

    setupRotarySlider(band1HzSlider, band1HzLabel, "B1 Hz", 60.0, 800.0, 2.0, "", [this](float v)
    { currentPatch.bodyResonator.band1Hz = v; currentPatch.bodyResonator.preset = mmg::BodyResonatorPreset::Custom; });
    setupRotarySlider(band1DbSlider, band1DbLabel, "B1 dB", -9.0, 9.0, 0.2, "", [this](float v)
    { currentPatch.bodyResonator.band1Db = v; currentPatch.bodyResonator.preset = mmg::BodyResonatorPreset::Custom; });
    setupRotarySlider(band2HzSlider, band2HzLabel, "B2 Hz", 200.0, 3200.0, 5.0, "", [this](float v)
    { currentPatch.bodyResonator.band2Hz = v; currentPatch.bodyResonator.preset = mmg::BodyResonatorPreset::Custom; });
    setupRotarySlider(band2DbSlider, band2DbLabel, "B2 dB", -9.0, 9.0, 0.2, "", [this](float v)
    { currentPatch.bodyResonator.band2Db = v; currentPatch.bodyResonator.preset = mmg::BodyResonatorPreset::Custom; });
    setupRotarySlider(band3HzSlider, band3HzLabel, "B3 Hz", 800.0, 8000.0, 10.0, "", [this](float v)
    { currentPatch.bodyResonator.band3Hz = v; currentPatch.bodyResonator.preset = mmg::BodyResonatorPreset::Custom; });
    setupRotarySlider(band3DbSlider, band3DbLabel, "B3 dB", -9.0, 9.0, 0.2, "", [this](float v)
    { currentPatch.bodyResonator.band3Db = v; currentPatch.bodyResonator.preset = mmg::BodyResonatorPreset::Custom; });

    statusLabel.setText("Ready - edit layers, articulation, or acoustic body, then Save .apollo_inst", juce::dontSendNotification);
    statusLabel.setFont(juce::Font(juce::FontOptions(11.5f)));
    statusLabel.setColour(juce::Label::textColourId, kTextMuted);
    addAndMakeVisible(statusLabel);

    refreshTemplateList();
    syncControlsFromPatch();
    setSize(kDefaultWidth, kDefaultHeight);
    startTimerHz(30);
}

GrandInstrumentDesignerComponent::~GrandInstrumentDesignerComponent()
{
    stopTimer();
    if (onAuditionStopped)
        onAuditionStopped();
}

void GrandInstrumentDesignerComponent::setupRotarySlider(juce::Slider& slider,
                                                         juce::Label& label,
                                                         const juce::String& caption,
                                                         double minVal,
                                                         double maxVal,
                                                         double step,
                                                         const juce::String& suffix,
                                                         std::function<void(float)> onValueChanged)
{
    slider.setSliderStyle(juce::Slider::RotaryHorizontalVerticalDrag);
    slider.setTextBoxStyle(juce::Slider::TextBoxBelow, false, 56, 15);
    slider.setRange(minVal, maxVal, step);
    slider.setTextValueSuffix(suffix);
    slider.setColour(juce::Slider::rotarySliderFillColourId, kAccentTeal);
    slider.setColour(juce::Slider::rotarySliderOutlineColourId, juce::Colour(0xFF2B3548));
    slider.setColour(juce::Slider::thumbColourId, kTextPrimary);
    slider.setColour(juce::Slider::textBoxTextColourId, kTextPrimary);
    slider.setColour(juce::Slider::textBoxOutlineColourId, juce::Colours::transparentBlack);
    slider.onValueChange = [this, &slider, onValueChanged]()
    {
        if (updatingUi) return;
        onValueChanged(static_cast<float>(slider.getValue()));
        emitLiveChange();
    };
    slider.onDragEnd = [this]()
    {
        if (updatingUi) return;
        emitCommittedChange();
    };
    addAndMakeVisible(slider);

    label.setText(caption, juce::dontSendNotification);
    label.setFont(juce::Font(juce::FontOptions(10.5f, juce::Font::bold)));
    label.setColour(juce::Label::textColourId, kTextMuted);
    label.setJustificationType(juce::Justification::centred);
    addAndMakeVisible(label);
}

void GrandInstrumentDesignerComponent::populateSourcePresetCombo(mmg::HybridSourceKind kind)
{
    const bool prevUpdating = updatingUi;
    updatingUi = true;
    sourcePresetCombo.clear(juce::dontSendNotification);

    if (kind == mmg::HybridSourceKind::Sf2Gm)
    {
        int itemId = 1;
        for (const auto& gm : kCuratedGmPrograms)
            sourcePresetCombo.addItem(gm.label, itemId++);
    }
    else
    {
        int itemId = 1;
        for (const auto& p : mmg::InstrumentCatalog::getBuiltInStudioPresets())
            sourcePresetCombo.addItem(p.id + " - " + p.displayName, itemId++);
        for (const auto& p : mmg::InstrumentCatalog::getBuiltInAnalogPresets())
            sourcePresetCombo.addItem(p.id + " - " + p.displayName, itemId++);
    }
    updatingUi = prevUpdating;
}

void GrandInstrumentDesignerComponent::refreshTemplateList(const juce::File& userDir)
{
    const bool prevUpdating = updatingUi;
    updatingUi = true;
    templateCatalog.clear();
    templateCombo.clear(juce::dontSendNotification);

    const auto factory = mmg::HybridInstrumentPatch::getBuiltInFactoryPatches();
    for (const auto& f : factory)
        templateCatalog.push_back(f);

    const auto userPatches = mmg::HybridInstrumentPatch::loadAllUserPatches(userDir);
    for (const auto& u : userPatches)
        templateCatalog.push_back(u);

    int itemId = 1;
    for (const auto& p : templateCatalog)
    {
        const juce::String prefix = p.id.startsWithIgnoreCase("user_inst:") ? "[User] " : "[Factory] ";
        templateCombo.addItem(prefix + p.displayName, itemId++);
    }

    for (size_t i = 0; i < templateCatalog.size(); ++i)
    {
        if (templateCatalog[i].id.equalsIgnoreCase(currentPatch.id))
        {
            templateCombo.setSelectedItemIndex(static_cast<int>(i), juce::dontSendNotification);
            break;
        }
    }
    updatingUi = prevUpdating;
}

void GrandInstrumentDesignerComponent::bindToTrack(int trackIndex,
                                                   const juce::String& trackName,
                                                   const mmg::HybridInstrumentPatch& initialPatch)
{
    boundTrackIndex = trackIndex;
    boundTrackName = trackName.trim().isEmpty() ? ("Track " + juce::String(trackIndex + 1)) : trackName.trim();
    titleLabel.setText("Grand Instrument Designer - " + boundTrackName, juce::dontSendNotification);
    setPatch(initialPatch, true);
}

void GrandInstrumentDesignerComponent::setPatch(const mmg::HybridInstrumentPatch& patch, bool updateBaselineA)
{
    currentPatch = patch;
    currentPatch.clampToValidBounds();
    if (updateBaselineA)
    {
        baselinePatchA = currentPatch;
        compareModeB = false;
    }
    selectedLayerIndex = juce::jlimit(0, juce::jmax(0, static_cast<int>(currentPatch.layers.size()) - 1), selectedLayerIndex);
    syncControlsFromPatch();
    repaint();
}

void GrandInstrumentDesignerComponent::setStatusText(const juce::String& message, bool isError)
{
    statusIsError = isError;
    statusLabel.setText(message, juce::dontSendNotification);
    statusLabel.setColour(juce::Label::textColourId, isError ? juce::Colour(0xFFFCA5A5) : kAccentTeal);
}

void GrandInstrumentDesignerComponent::setScopeSampleProvider(std::function<bool(float*, int)> provider)
{
    scopeProvider = std::move(provider);
}

void GrandInstrumentDesignerComponent::syncControlsFromPatch()
{
    const bool prevUpdating = updatingUi;
    updatingUi = true;

    nameEditor.setText(currentPatch.displayName, false);
    for (int i = 0; i < familyCombo.getNumItems(); ++i)
    {
        if (familyCombo.getItemText(i).equalsIgnoreCase(currentPatch.family))
        {
            familyCombo.setSelectedItemIndex(i, juce::dontSendNotification);
            break;
        }
    }

    compareBtn.setButtonText(compareModeB ? "A/B (A)" : "A/B (B)");
    syncLayerEditorFromPatch();
    syncArticulationFromPatch();
    syncBodyResonatorFromPatch();

    updatingUi = prevUpdating;
}

void GrandInstrumentDesignerComponent::syncLayerEditorFromPatch()
{
    const bool prevUpdating = updatingUi;
    updatingUi = true;

    const int numLayers = static_cast<int>(currentPatch.layers.size());
    selectedLayerIndex = juce::jlimit(0, juce::jmax(0, numLayers - 1), selectedLayerIndex);

    for (int i = 0; i < 4; ++i)
    {
        auto& btn = layerTabButtons[static_cast<size_t>(i)];
        const bool exists = (i < numLayers);
        btn.setEnabled(exists);
        if (exists)
        {
            const auto& l = currentPatch.layers[static_cast<size_t>(i)];
            const juce::String tag = (l.sourceKind == mmg::HybridSourceKind::Sf2Gm) ? "SF2" : "DSP";
            btn.setButtonText("L" + juce::String(i + 1) + " " + tag + (l.enabled ? "" : " (Off)"));
            const bool active = (i == selectedLayerIndex);
            btn.setColour(juce::TextButton::buttonColourId, active ? juce::Colour(0xFF1F4B52) : juce::Colour(0xFF202838));
            btn.setColour(juce::TextButton::textColourOffId, active ? kAccentTeal : kTextPrimary);
        }
        else
        {
            btn.setButtonText("L" + juce::String(i + 1) + " (Empty)");
            btn.setColour(juce::TextButton::buttonColourId, juce::Colour(0xFF171C27));
            btn.setColour(juce::TextButton::textColourOffId, kTextMuted.withAlpha(0.5f));
        }
    }

    addLayerBtn.setEnabled(numLayers < mmg::HybridInstrumentPatch::kMaxLayers);
    removeLayerBtn.setEnabled(numLayers > 1);

    if (numLayers > 0)
    {
        const auto& l = currentPatch.layers[static_cast<size_t>(selectedLayerIndex)];
        layerEnabledToggle.setToggleState(l.enabled, juce::dontSendNotification);
        layerSoloToggle.setToggleState(l.solo, juce::dontSendNotification);
        sourceKindCombo.setSelectedId(l.sourceKind == mmg::HybridSourceKind::Sf2Gm ? 2 : 1, juce::dontSendNotification);
        populateSourcePresetCombo(l.sourceKind);

        if (l.sourceKind == mmg::HybridSourceKind::Sf2Gm)
        {
            int bestIdx = 0;
            for (size_t i = 0; i < kCuratedGmPrograms.size(); ++i)
            {
                if (kCuratedGmPrograms[i].program == l.sf2Program)
                {
                    bestIdx = static_cast<int>(i);
                    break;
                }
            }
            sourcePresetCombo.setSelectedItemIndex(bestIdx, juce::dontSendNotification);
        }
        else
        {
            for (int i = 0; i < sourcePresetCombo.getNumItems(); ++i)
            {
                if (sourcePresetCombo.getItemText(i).startsWithIgnoreCase(l.presetId))
                {
                    sourcePresetCombo.setSelectedItemIndex(i, juce::dontSendNotification);
                    break;
                }
            }
        }

        layerLevelSlider.setValue(l.levelDb, juce::dontSendNotification);
        layerPanSlider.setValue(l.pan, juce::dontSendNotification);
        layerTransposeSlider.setValue(l.transposeSemi, juce::dontSendNotification);
        layerDetuneSlider.setValue(l.detuneCents, juce::dontSendNotification);
        layerLowNoteSlider.setValue(l.lowNote, juce::dontSendNotification);
        layerHighNoteSlider.setValue(l.highNote, juce::dontSendNotification);
        layerLowVelSlider.setValue(l.lowVel, juce::dontSendNotification);
        layerHighVelSlider.setValue(l.highVel, juce::dontSendNotification);
        layerVelXfadeSlider.setValue(l.velCrossfade, juce::dontSendNotification);
        layerCutoffSlider.setValue(l.filterCutoffHz, juce::dontSendNotification);
        layerResoSlider.setValue(l.filterResonance, juce::dontSendNotification);
    }

    updatingUi = prevUpdating;
}

void GrandInstrumentDesignerComponent::syncArticulationFromPatch()
{
    const bool prevUpdating = updatingUi;
    updatingUi = true;

    const auto& a = currentPatch.articulation;
    legatoModeCombo.setSelectedId(static_cast<int>(a.legatoMode) + 1, juce::dontSendNotification);
    retriggerLegatoToggle.setToggleState(a.retriggerOnLegato, juce::dontSendNotification);
    portamentoSlider.setValue(a.portamentoMs, juce::dontSendNotification);
    vibRateSlider.setValue(a.vibratoRateHz, juce::dontSendNotification);
    vibDepthSlider.setValue(a.vibratoDepthCents, juce::dontSendNotification);
    vibDelaySlider.setValue(a.vibratoDelayMs, juce::dontSendNotification);
    vibModWheelSlider.setValue(a.vibratoModWheelDepthCents, juce::dontSendNotification);

    releaseNoiseCombo.setSelectedId(static_cast<int>(a.releaseNoiseType) + 1, juce::dontSendNotification);
    releaseLevelSlider.setValue(a.releaseNoiseLevel, juce::dontSendNotification);
    releaseToneSlider.setValue(a.releaseNoiseTone, juce::dontSendNotification);

    rrDepthSlider.setValue(a.roundRobinDepth, juce::dontSendNotification);
    rrPitchSlider.setValue(a.roundRobinPitchCents, juce::dontSendNotification);
    rrBrightSlider.setValue(a.roundRobinBrightnessPct, juce::dontSendNotification);
    rrLevelSlider.setValue(a.roundRobinLevelDb, juce::dontSendNotification);

    updatingUi = prevUpdating;
}

void GrandInstrumentDesignerComponent::syncBodyResonatorFromPatch()
{
    const bool prevUpdating = updatingUi;
    updatingUi = true;

    const auto& b = currentPatch.bodyResonator;
    bodyPresetCombo.setSelectedId(static_cast<int>(b.preset) + 1, juce::dontSendNotification);
    bodyMixSlider.setValue(b.mix, juce::dontSendNotification);
    masterGainSlider.setValue(currentPatch.masterGainDb, juce::dontSendNotification);
    band1HzSlider.setValue(b.band1Hz, juce::dontSendNotification);
    band1DbSlider.setValue(b.band1Db, juce::dontSendNotification);
    band2HzSlider.setValue(b.band2Hz, juce::dontSendNotification);
    band2DbSlider.setValue(b.band2Db, juce::dontSendNotification);
    band3HzSlider.setValue(b.band3Hz, juce::dontSendNotification);
    band3DbSlider.setValue(b.band3Db, juce::dontSendNotification);

    updatingUi = prevUpdating;
}

void GrandInstrumentDesignerComponent::emitLiveChange()
{
    currentPatch.clampToValidBounds();
    if (onPatchLiveChanged)
        onPatchLiveChanged(currentPatch);
}

void GrandInstrumentDesignerComponent::emitCommittedChange()
{
    currentPatch.clampToValidBounds();
    if (onPatchCommitted)
        onPatchCommitted(currentPatch);
}

void GrandInstrumentDesignerComponent::selectLayerForTest(int layerIdx)
{
    if (layerIdx >= 0 && layerIdx < static_cast<int>(currentPatch.layers.size()))
    {
        selectedLayerIndex = layerIdx;
        syncLayerEditorFromPatch();
    }
}

void GrandInstrumentDesignerComponent::addLayerForTest()
{
    if (static_cast<int>(currentPatch.layers.size()) >= mmg::HybridInstrumentPatch::kMaxLayers)
        return;

    mmg::HybridLayerSpec next;
    const int n = static_cast<int>(currentPatch.layers.size()) + 1;
    next.id = "layer_" + juce::String(n);
    next.name = "Layer " + juce::String(n);
    next.sourceKind = (n % 2 == 0) ? mmg::HybridSourceKind::Sf2Gm : mmg::HybridSourceKind::ApolloSynth;
    next.presetId = "studio:warm_string_ensemble";
    next.sf2Program = 48;
    next.levelDb = -6.0f;
    currentPatch.layers.push_back(next);
    selectedLayerIndex = static_cast<int>(currentPatch.layers.size()) - 1;
    syncLayerEditorFromPatch();
    emitCommittedChange();
    setStatusText("Added Layer " + juce::String(n));
}

void GrandInstrumentDesignerComponent::removeSelectedLayerForTest()
{
    if (currentPatch.layers.size() <= 1)
        return;
    currentPatch.layers.erase(currentPatch.layers.begin() + selectedLayerIndex);
    selectedLayerIndex = juce::jlimit(0, static_cast<int>(currentPatch.layers.size()) - 1, selectedLayerIndex);
    syncLayerEditorFromPatch();
    emitCommittedChange();
    setStatusText("Removed layer (" + juce::String(static_cast<int>(currentPatch.layers.size())) + " active)");
}

void GrandInstrumentDesignerComponent::toggleCompareForTest()
{
    if (!compareModeB)
    {
        compareStashB = currentPatch;
        compareModeB = true;
        currentPatch = baselinePatchA;
        setStatusText("Comparing baseline A");
    }
    else
    {
        currentPatch = compareStashB;
        compareModeB = false;
        setStatusText("Returned to edited patch B");
    }
    syncControlsFromPatch();
    emitLiveChange();
}

void GrandInstrumentDesignerComponent::triggerSaveForTest()
{
    const auto name = nameEditor.getText().trim();
    if (name.isNotEmpty())
        currentPatch.displayName = name.substring(0, 80);
    currentPatch.id = "user_inst:" + mmg::HybridInstrumentPatch::slugify(currentPatch.displayName);
    currentPatch.author = "User";
    currentPatch.clampToValidBounds();

    juce::String msg;
    if (onSaveToCatalogRequested)
    {
        const bool ok = onSaveToCatalogRequested(currentPatch, msg);
        setStatusText(msg.isNotEmpty() ? msg : (ok ? "Saved " + currentPatch.id : "Save failed"), !ok);
        if (ok)
        {
            baselinePatchA = currentPatch;
            refreshTemplateList();
        }
        return;
    }

    const auto outFile = mmg::HybridInstrumentPatch::getDefaultInstrumentsDir()
        .getChildFile(mmg::HybridInstrumentPatch::slugify(currentPatch.displayName) + ".apollo_inst");
    const bool saved = mmg::HybridInstrumentPatch::saveToFile(currentPatch, outFile);
    setStatusText(saved ? ("Saved " + outFile.getFileName()) : "Failed to write .apollo_inst file", !saved);
    if (saved)
    {
        baselinePatchA = currentPatch;
        refreshTemplateList();
    }
}

void GrandInstrumentDesignerComponent::timerCallback()
{
    if (scopeProvider)
    {
        const bool hasSig = scopeProvider(scopeSamples.data(), static_cast<int>(scopeSamples.size()));
        if (hasSig || scopeActive)
        {
            scopeActive = hasSig;
            repaint(scopeRect);
        }
    }
}

void GrandInstrumentDesignerComponent::paint(juce::Graphics& g)
{
    g.fillAll(kBgCanvas);

    auto drawPanel = [&](juce::Rectangle<int> rect, const juce::String& header, juce::Colour accent)
    {
        if (rect.isEmpty()) return;
        g.setColour(kPanelBg);
        g.fillRoundedRectangle(rect.toFloat(), 10.0f);
        g.setColour(kPanelBorder);
        g.drawRoundedRectangle(rect.toFloat().reduced(0.5f), 10.0f, 1.0f);

        g.setColour(accent);
        g.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
        g.drawText(header, rect.getX() + 12, rect.getY() + 7, rect.getWidth() - 24, 18, juce::Justification::centredLeft);
    };

    drawPanel(layerPanelRect, "1. HYBRID LAYER RACK (UP TO 4 LAYERS: APOLLO DSP + FLUIDR3 GM SF2)", kAccentTeal);
    drawPanel(artPanelRect,   "2. ARTICULATION & EXPRESSION (LEGATO, VIBRATO, RELEASE NOISE, ROUND-ROBIN)", kAccentViolet);
    drawPanel(bodyPanelRect,  "3. ACOUSTIC BODY RESONATOR & LIVE OSCILLOSCOPE", kAccentAmber);

    // Paint live oscilloscope inside bodyPanelRect
    if (!scopeRect.isEmpty())
    {
        g.setColour(juce::Colour(0xFF0E121B));
        g.fillRoundedRectangle(scopeRect.toFloat(), 8.0f);
        g.setColour(kPanelBorder);
        g.drawRoundedRectangle(scopeRect.toFloat().reduced(0.5f), 8.0f, 1.0f);

        const float midY = static_cast<float>(scopeRect.getCentreY());
        g.setColour(juce::Colour(0xFF243044));
        g.drawHorizontalLine(static_cast<int>(midY), static_cast<float>(scopeRect.getX() + 6), static_cast<float>(scopeRect.getRight() - 6));

        juce::Path wave;
        const int n = static_cast<int>(scopeSamples.size());
        const float w = static_cast<float>(scopeRect.getWidth() - 12);
        const float h = static_cast<float>(scopeRect.getHeight() - 12) * 0.45f;
        for (int i = 0; i < n; ++i)
        {
            const float x = static_cast<float>(scopeRect.getX() + 6) + (static_cast<float>(i) / static_cast<float>(n - 1)) * w;
            const float y = midY - juce::jlimit(-1.0f, 1.0f, scopeSamples[static_cast<size_t>(i)]) * h;
            if (i == 0) wave.startNewSubPath(x, y);
            else        wave.lineTo(x, y);
        }
        g.setColour(scopeActive ? kAccentTeal : kTextMuted.withAlpha(0.45f));
        g.strokePath(wave, juce::PathStrokeType(1.6f));
    }
}

void GrandInstrumentDesignerComponent::resized()
{
    auto area = getLocalBounds().reduced(12);

    // Top bar (row 1: title + action buttons, row 2: template + name + family)
    auto topRow1 = area.removeFromTop(26);
    saveCatalogBtn.setBounds(topRow1.removeFromRight(130));
    topRow1.removeFromRight(6);
    auditionRrBtn.setBounds(topRow1.removeFromRight(58));
    topRow1.removeFromRight(4);
    auditionChordBtn.setBounds(topRow1.removeFromRight(58));
    topRow1.removeFromRight(4);
    auditionNoteBtn.setBounds(topRow1.removeFromRight(62));
    topRow1.removeFromRight(6);
    compareBtn.setBounds(topRow1.removeFromRight(58));
    topRow1.removeFromRight(8);
    titleLabel.setBounds(topRow1);

    area.removeFromTop(6);
    auto topRow2 = area.removeFromTop(26);
    templateCombo.setBounds(topRow2.removeFromLeft(260));
    topRow2.removeFromLeft(8);
    familyCombo.setBounds(topRow2.removeFromRight(110));
    topRow2.removeFromRight(8);
    nameEditor.setBounds(topRow2);

    area.removeFromTop(10);
    auto footerRow = area.removeFromBottom(20);
    statusLabel.setBounds(footerRow);
    area.removeFromBottom(6);

    // Top half: Hybrid Layer Rack
    layerPanelRect = area.removeFromTop(214);
    auto lp = layerPanelRect.reduced(12);
    lp.removeFromTop(22);

    auto tabRow = lp.removeFromTop(24);
    for (int i = 0; i < 4; ++i)
    {
        layerTabButtons[static_cast<size_t>(i)].setBounds(tabRow.removeFromLeft(116));
        tabRow.removeFromLeft(4);
    }
    removeLayerBtn.setBounds(tabRow.removeFromRight(70));
    tabRow.removeFromRight(4);
    addLayerBtn.setBounds(tabRow.removeFromRight(70));

    lp.removeFromTop(6);
    auto srcRow = lp.removeFromTop(24);
    layerEnabledToggle.setBounds(srcRow.removeFromLeft(70));
    layerSoloToggle.setBounds(srcRow.removeFromLeft(62));
    srcRow.removeFromLeft(6);
    sourceKindCombo.setBounds(srcRow.removeFromLeft(148));
    srcRow.removeFromLeft(6);
    sourcePresetCombo.setBounds(srcRow);

    lp.removeFromTop(8);
    auto layoutKnobRow = [](juce::Rectangle<int> row,
                            std::initializer_list<std::pair<juce::Slider*, juce::Label*>> pairs)
    {
        const int n = static_cast<int>(pairs.size());
        if (n <= 0) return;
        const int cellW = row.getWidth() / n;
        for (const auto& pair : pairs)
        {
            auto cell = row.removeFromLeft(cellW).reduced(2, 0);
            pair.second->setBounds(cell.removeFromTop(14));
            pair.first->setBounds(cell);
        }
    };

    layoutKnobRow(lp, {
        { &layerLevelSlider,     &layerLevelLabel },
        { &layerPanSlider,       &layerPanLabel },
        { &layerTransposeSlider, &layerTransposeLabel },
        { &layerDetuneSlider,    &layerDetuneLabel },
        { &layerLowNoteSlider,   &layerLowNoteLabel },
        { &layerHighNoteSlider,  &layerHighNoteLabel },
        { &layerLowVelSlider,    &layerLowVelLabel },
        { &layerHighVelSlider,   &layerHighVelLabel },
        { &layerVelXfadeSlider,  &layerVelXfadeLabel },
        { &layerCutoffSlider,    &layerCutoffLabel },
        { &layerResoSlider,      &layerResoLabel }
    });

    area.removeFromTop(10);

    // Bottom split: Left = Articulation & Expression, Right = Acoustic Body Resonator & Scope
    const int leftW = static_cast<int>(area.getWidth() * 0.56f);
    artPanelRect = area.removeFromLeft(leftW);
    area.removeFromLeft(10);
    bodyPanelRect = area;

    // Articulation layout
    auto ap = artPanelRect.reduced(12);
    ap.removeFromTop(22);
    auto artRow1 = ap.removeFromTop(24);
    legatoModeCombo.setBounds(artRow1.removeFromLeft(110));
    artRow1.removeFromLeft(6);
    retriggerLegatoToggle.setBounds(artRow1.removeFromLeft(90));
    artRow1.removeFromLeft(8);
    releaseNoiseCombo.setBounds(artRow1);

    ap.removeFromTop(8);
    const int halfArtH = (ap.getHeight() - 6) / 2;
    auto artKnobsTop = ap.removeFromTop(halfArtH);
    ap.removeFromTop(6);
    auto artKnobsBot = ap;

    layoutKnobRow(artKnobsTop, {
        { &portamentoSlider,   &portamentoLabel },
        { &vibRateSlider,      &vibRateLabel },
        { &vibDepthSlider,     &vibDepthLabel },
        { &vibDelaySlider,     &vibDelayLabel },
        { &vibModWheelSlider,  &vibModWheelLabel }
    });

    layoutKnobRow(artKnobsBot, {
        { &releaseLevelSlider, &releaseLevelLabel },
        { &releaseToneSlider,  &releaseToneLabel },
        { &rrDepthSlider,      &rrDepthLabel },
        { &rrPitchSlider,      &rrPitchLabel },
        { &rrBrightSlider,     &rrBrightLabel },
        { &rrLevelSlider,      &rrLevelLabel }
    });

    // Body Resonator + Scope layout
    auto bp = bodyPanelRect.reduced(12);
    bp.removeFromTop(22);
    auto bodyTopRow = bp.removeFromTop(24);
    bodyPresetCombo.setBounds(bodyTopRow);

    bp.removeFromTop(6);
    auto bodyKnobRow1 = bp.removeFromTop(84);
    layoutKnobRow(bodyKnobRow1, {
        { &bodyMixSlider,    &bodyMixLabel },
        { &masterGainSlider, &masterGainLabel },
        { &band1HzSlider,    &band1HzLabel },
        { &band1DbSlider,    &band1DbLabel }
    });

    bp.removeFromTop(4);
    auto bodyKnobRow2 = bp.removeFromTop(84);
    layoutKnobRow(bodyKnobRow2, {
        { &band2HzSlider, &band2HzLabel },
        { &band2DbSlider, &band2DbLabel },
        { &band3HzSlider, &band3HzLabel },
        { &band3DbSlider, &band3DbLabel }
    });

    bp.removeFromTop(6);
    scopeRect = bp;
}

bool GrandInstrumentDesignerComponent::hasZeroOverlappingChildren() const noexcept
{
    std::vector<juce::Rectangle<int>> rects;
    rects.reserve(static_cast<size_t>(getNumChildComponents()));
    for (int i = 0; i < getNumChildComponents(); ++i)
    {
        auto* c = getChildComponent(i);
        if (c == nullptr || !c->isVisible())
            continue;
        const auto r = c->getBounds();
        if (r.isEmpty())
            continue;
        for (const auto& existing : rects)
        {
            if (existing.intersects(r))
                return false;
        }
        rects.push_back(r);
    }
    return true;
}

} // namespace UI
