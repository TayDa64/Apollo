/*
  ==============================================================================

    ControlsPanel.cpp

  ==============================================================================
*/

#include "ControlsPanel.h"
#include "../Application/AppConfig.h"
#include "Theme/ColourScheme.h"
#include "Theme/LayoutConstants.h"

namespace
{
    void styleLabel(juce::Label& label, bool emphasis = false)
    {
        label.setColour(juce::Label::textColourId, emphasis ? AppColours::textPrimary : AppColours::textSecondary);
        label.setFont(juce::Font(emphasis ? Layout::fontSizeTitle : Layout::fontSizeMD,
                                 emphasis ? juce::Font::bold : juce::Font::plain));
    }

    void styleCombo(juce::ComboBox& combo)
    {
        combo.setColour(juce::ComboBox::backgroundColourId, AppColours::inputBg);
        combo.setColour(juce::ComboBox::outlineColourId, AppColours::inputBorder);
        combo.setColour(juce::ComboBox::focusedOutlineColourId, AppColours::focusRing);
        combo.setColour(juce::ComboBox::textColourId, AppColours::textPrimary);
        combo.setColour(juce::ComboBox::arrowColourId, AppColours::primaryLight);
    }

    void styleEditor(juce::TextEditor& editor)
    {
        editor.setColour(juce::TextEditor::backgroundColourId, AppColours::inputBg);
        editor.setColour(juce::TextEditor::outlineColourId, AppColours::inputBorder);
        editor.setColour(juce::TextEditor::focusedOutlineColourId, AppColours::focusRing);
        editor.setColour(juce::TextEditor::textColourId, AppColours::textPrimary);
        editor.setColour(juce::TextEditor::highlightColourId, AppColours::primary.withAlpha(0.35f));
    }

    void styleSlider(juce::Slider& slider)
    {
        slider.setColour(juce::Slider::thumbColourId, AppColours::primaryLight);
        slider.setColour(juce::Slider::trackColourId, AppColours::primary.withAlpha(0.75f));
        slider.setColour(juce::Slider::backgroundColourId, AppColours::surfaceSunken);
        slider.setColour(juce::Slider::textBoxBackgroundColourId, AppColours::inputBg);
        slider.setColour(juce::Slider::textBoxOutlineColourId, AppColours::inputBorder);
        slider.setColour(juce::Slider::textBoxTextColourId, AppColours::textPrimary);
    }

    void styleButton(juce::TextButton& button, juce::Colour colour)
    {
        button.setColour(juce::TextButton::buttonColourId, colour);
        button.setColour(juce::TextButton::buttonOnColourId, colour.brighter(0.12f));
        button.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
        button.setColour(juce::TextButton::textColourOnId, AppColours::textPrimary);
    }

    void drawSection(juce::Graphics& g, juce::Rectangle<float> bounds, const juce::String& title)
    {
        g.setColour(AppColours::surfaceRaised.withAlpha(0.54f));
        g.fillRoundedRectangle(bounds, Layout::borderRadiusMD);
        g.setColour(AppColours::borderSubtle);
        g.drawRoundedRectangle(bounds, Layout::borderRadiusMD, 1.0f);

        if (title.isNotEmpty())
        {
            auto headerRect = bounds.reduced(12.0f, 6.0f).removeFromTop(18.0f);
            g.setColour(AppColours::primaryLight);
            g.setFont(juce::Font(11.5f, juce::Font::bold));
            g.drawText(title, headerRect, juce::Justification::centredLeft, true);

            g.setColour(AppColours::borderSubtle.withAlpha(0.8f));
            g.drawHorizontalLine((int)(headerRect.getBottom() + 3.0f), bounds.getX() + 10.0f, bounds.getRight() - 10.0f);
        }
    }

    juce::File controlsSettingsFile()
    {
        auto appDataDir = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
            .getChildFile(AppConfig::companyName)
            .getChildFile(AppConfig::appName);
        appDataDir.createDirectory();
        return appDataDir.getChildFile("settings.xml");
    }
}

ControlsPanel::ControlsPanel()
{
    juce::PropertiesFile::Options options;
    options.applicationName = AppConfig::appName;
    options.filenameSuffix = ".xml";
    options.folderName = AppConfig::companyName;
    options.osxLibrarySubFolder = "Application Support";
    settings = std::make_unique<juce::PropertiesFile>(controlsSettingsFile(), options);

    titleLabel.setText("Generation Controls | Global + Next", juce::dontSendNotification);
    titleLabel.setJustificationType(juce::Justification::centredLeft);
    styleLabel(titleLabel, true);
    addAndMakeVisible(titleLabel);

    tensionShapeLabel.setText("Tension Arc Shape", juce::dontSendNotification);
    styleLabel(tensionShapeLabel);
    addAndMakeVisible(tensionShapeLabel);

    tensionShapeCombo.addItem("(auto)", 1);
    tensionShapeCombo.addItem("rising", 2);
    tensionShapeCombo.addItem("falling", 3);
    tensionShapeCombo.addItem("arch", 4);
    tensionShapeCombo.addItem("valley", 5);
    tensionShapeCombo.addItem("flat", 6);
    tensionShapeCombo.setSelectedId(1);
    styleCombo(tensionShapeCombo);
    addAndMakeVisible(tensionShapeCombo);

    tensionIntensityLabel.setText("Tension Intensity", juce::dontSendNotification);
    styleLabel(tensionIntensityLabel);
    addAndMakeVisible(tensionIntensityLabel);

    tensionIntensitySlider.setRange(0.0, 1.0, 0.01);
    tensionIntensitySlider.setValue(0.0);
    tensionIntensitySlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 60, 18);
    styleSlider(tensionIntensitySlider);
    addAndMakeVisible(tensionIntensitySlider);

    motifModeLabel.setText("Motif Mode", juce::dontSendNotification);
    styleLabel(motifModeLabel);
    addAndMakeVisible(motifModeLabel);

    motifModeCombo.addItem("(auto)", 1);
    motifModeCombo.addItem("on", 2);
    motifModeCombo.addItem("off", 3);
    motifModeCombo.setSelectedId(1);
    styleCombo(motifModeCombo);
    addAndMakeVisible(motifModeCombo);

    numMotifsLabel.setText("Num Motifs", juce::dontSendNotification);
    styleLabel(numMotifsLabel);
    addAndMakeVisible(numMotifsLabel);

    numMotifsSlider.setRange(1, 3, 1);
    numMotifsSlider.setValue(1);
    numMotifsSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 60, 18);
    styleSlider(numMotifsSlider);
    addAndMakeVisible(numMotifsSlider);

    presetLabel.setText("Preset", juce::dontSendNotification);
    styleLabel(presetLabel);
    addAndMakeVisible(presetLabel);

    presetEditor.setTextToShowWhenEmpty("(optional)", juce::Colours::grey);
    styleEditor(presetEditor);
    addAndMakeVisible(presetEditor);

    stylePresetLabel.setText("Style Preset", juce::dontSendNotification);
    styleLabel(stylePresetLabel);
    addAndMakeVisible(stylePresetLabel);

    stylePresetEditor.setTextToShowWhenEmpty("(optional)", juce::Colours::grey);
    styleEditor(stylePresetEditor);
    addAndMakeVisible(stylePresetEditor);

    productionPresetLabel.setText("Production Preset", juce::dontSendNotification);
    styleLabel(productionPresetLabel);
    addAndMakeVisible(productionPresetLabel);

    productionPresetEditor.setTextToShowWhenEmpty("(optional)", juce::Colours::grey);
    styleEditor(productionPresetEditor);
    addAndMakeVisible(productionPresetEditor);

    orchestralStagePresetLabel.setText("Orchestral Stage", juce::dontSendNotification);
    styleLabel(orchestralStagePresetLabel);
    addAndMakeVisible(orchestralStagePresetLabel);

    orchestralStagePresetCombo.addItem("Auto", 1);
    orchestralStagePresetCombo.addItem("Chamber", 2);
    orchestralStagePresetCombo.addItem("Concert", 3);
    orchestralStagePresetCombo.addItem("Epic", 4);
    orchestralStagePresetCombo.setSelectedId(1);
    orchestralStagePresetCombo.setTooltip("Override the cinematic/classical orchestral stage preset for the next generation. Auto preserves prompt keyword behavior.");
    orchestralStagePresetCombo.onChange = [this]() {
        savePersistentStageSelection();
        updateStageReadout();
    };
    styleCombo(orchestralStagePresetCombo);
    addAndMakeVisible(orchestralStagePresetCombo);

    orchestralStageReadoutLabel.setJustificationType(juce::Justification::centredLeft);
    orchestralStageReadoutLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    orchestralStageReadoutLabel.setFont(juce::Font(Layout::fontSizeXS));
    addAndMakeVisible(orchestralStageReadoutLabel);

    loadPersistentStageSelection();
    updateStageReadout();

    neuralPlannerLabel.setText("Apollo Neural Planner", juce::dontSendNotification);
    styleLabel(neuralPlannerLabel);
    addAndMakeVisible(neuralPlannerLabel);

    neuralPlannerCombo.addItem("Auto (Gemma 4 if local)", 1);
    neuralPlannerCombo.addItem("Gemma 4 Neural", 2);
    neuralPlannerCombo.addItem("Deterministic", 3);
    neuralPlannerCombo.setSelectedId(1);
    neuralPlannerCombo.setTooltip("Choose whether generation uses the local Apollo Gemma 4 GGUF planner (with automatic deterministic fallback if offline) or deterministic planning only.");
    neuralPlannerCombo.onChange = [this]() {
        savePersistentNeuralSelection();
        updateNeuralReadout();
    };
    styleCombo(neuralPlannerCombo);
    addAndMakeVisible(neuralPlannerCombo);

    neuralPlannerReadoutLabel.setJustificationType(juce::Justification::centredLeft);
    neuralPlannerReadoutLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    neuralPlannerReadoutLabel.setFont(juce::Font(Layout::fontSizeXS));
    addAndMakeVisible(neuralPlannerReadoutLabel);

    loadPersistentNeuralSelection();
    updateNeuralReadout();

    seedLabel.setText("Seed", juce::dontSendNotification);
    styleLabel(seedLabel);
    addAndMakeVisible(seedLabel);

    seedEditor.setTextToShowWhenEmpty("(optional integer)", juce::Colours::grey);
    styleEditor(seedEditor);
    addAndMakeVisible(seedEditor);

    durationBarsLabel.setText("Duration (Bars)", juce::dontSendNotification);
    styleLabel(durationBarsLabel);
    addAndMakeVisible(durationBarsLabel);

    durationBarsSlider.setRange(1, 128, 1);
    durationBarsSlider.setValue(8);
    durationBarsSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 60, 18);
    styleSlider(durationBarsSlider);
    addAndMakeVisible(durationBarsSlider);

    applyGlobalButton.setButtonText("Apply Global Defaults");
    styleButton(applyGlobalButton, AppColours::primaryDark);
    applyGlobalButton.onClick = [this]() {
        listeners.call(&Listener::controlsApplyGlobalRequested, buildOverrides());
    };
    addAndMakeVisible(applyGlobalButton);

    clearGlobalButton.setButtonText("Clear Global Defaults");
    styleButton(clearGlobalButton, AppColours::buttonBg);
    clearGlobalButton.onClick = [this]() {
        listeners.call(&Listener::controlsClearGlobalRequested, juce::StringArray{});
    };
    addAndMakeVisible(clearGlobalButton);

    nextScopeLabel.setText("Apply Next To", juce::dontSendNotification);
    styleLabel(nextScopeLabel);
    addAndMakeVisible(nextScopeLabel);

    nextScopeCombo.addItem("Both (Generate + Regenerate)", 1);
    nextScopeCombo.addItem("Generate only", 2);
    nextScopeCombo.addItem("Regenerate only", 3);
    nextScopeCombo.setSelectedId(1);
    styleCombo(nextScopeCombo);
    addAndMakeVisible(nextScopeCombo);

    nextStatusLabel.setText("Next overrides: (none)", juce::dontSendNotification);
    nextStatusLabel.setJustificationType(juce::Justification::centredLeft);
    nextStatusLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    nextStatusLabel.setFont(juce::Font(Layout::fontSizeSM, juce::Font::bold));
    addAndMakeVisible(nextStatusLabel);

    applyNextButton.setButtonText("Apply to Next Request");
    styleButton(applyNextButton, AppColours::accent.darker(0.1f));
    applyNextButton.onClick = [this]() {
        NextScope scope = NextScope::Both;
        const auto selected = nextScopeCombo.getSelectedId();
        if (selected == 2)
            scope = NextScope::GenerateOnly;
        else if (selected == 3)
            scope = NextScope::RegenerateOnly;

        listeners.call(&Listener::controlsApplyNextRequestRequested, buildOverrides(), scope);
    };
    addAndMakeVisible(applyNextButton);

    clearNextButton.setButtonText("Clear Next Request");
    styleButton(clearNextButton, AppColours::buttonBg);
    clearNextButton.onClick = [this]() {
        listeners.call(&Listener::controlsClearNextRequestRequested);
    };
    addAndMakeVisible(clearNextButton);

    clearNextButton.setEnabled(false);
}

void ControlsPanel::loadPersistentStageSelection()
{
    if (!settings)
        return;

    const auto preset = settings->getValue("orchestralStagePreset", "Auto").trim().toLowerCase();
    if (preset == "chamber")
        orchestralStagePresetCombo.setSelectedId(2, juce::dontSendNotification);
    else if (preset == "concert")
        orchestralStagePresetCombo.setSelectedId(3, juce::dontSendNotification);
    else if (preset == "epic")
        orchestralStagePresetCombo.setSelectedId(4, juce::dontSendNotification);
    else
        orchestralStagePresetCombo.setSelectedId(1, juce::dontSendNotification);
}

void ControlsPanel::savePersistentStageSelection()
{
    if (!settings)
        return;

    settings->setValue("orchestralStagePreset", orchestralStagePresetCombo.getText());
    settings->saveIfNeeded();
}

void ControlsPanel::updateStageReadout()
{
    const auto preset = orchestralStagePresetCombo.getText().trim().toLowerCase();
    juce::String readout;
    if (preset == "chamber")
        readout = "Stage: Chamber | narrower, intimate seating; softer beds";
    else if (preset == "concert")
        readout = "Stage: Concert | balanced seating baseline";
    else if (preset == "epic")
        readout = "Stage: Epic | wider L/R seating; stronger support/lead separation";
    else
        readout = "Stage: Auto | prompt keywords choose chamber/concert/epic";

    orchestralStageReadoutLabel.setText(readout, juce::dontSendNotification);
}

void ControlsPanel::loadPersistentNeuralSelection()
{
    if (!settings)
        return;

    const auto mode = settings->getValue("neuralPlannerMode", "auto").trim().toLowerCase();
    if (mode == "on")
        neuralPlannerCombo.setSelectedId(2, juce::dontSendNotification);
    else if (mode == "off")
        neuralPlannerCombo.setSelectedId(3, juce::dontSendNotification);
    else
        neuralPlannerCombo.setSelectedId(1, juce::dontSendNotification);
}

void ControlsPanel::savePersistentNeuralSelection()
{
    if (!settings)
        return;

    const auto id = neuralPlannerCombo.getSelectedId();
    const juce::String mode = (id == 2 ? "on" : (id == 3 ? "off" : "auto"));
    settings->setValue("neuralPlannerMode", mode);
    settings->saveIfNeeded();
}

void ControlsPanel::updateNeuralReadout()
{
    const auto id = neuralPlannerCombo.getSelectedId();
    juce::String readout;
    if (id == 2)
        readout = "Planner: Gemma 4 Neural | local GGUF / endpoint (fallback if offline)";
    else if (id == 3)
        readout = "Planner: Deterministic | fast rule-based arrangement (no LLM)";
    else
        readout = "Planner: Auto | uses local Gemma 4 when present, else deterministic";

    neuralPlannerReadoutLabel.setText(readout, juce::dontSendNotification);
}

void ControlsPanel::addListener(Listener* listener)
{
    listeners.add(listener);
}

void ControlsPanel::removeListener(Listener* listener)
{
    listeners.remove(listener);
}

void ControlsPanel::setNextOverridesIndicator(bool forGenerate, bool forRegenerate)
{
    if (!forGenerate && !forRegenerate)
    {
        nextStatusLabel.setText("Next overrides: (none)", juce::dontSendNotification);
        nextStatusLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
        clearNextButton.setEnabled(false);
        repaint();
        return;
    }

    if (forGenerate && forRegenerate)
        nextStatusLabel.setText("Next overrides armed: Generate + Regenerate", juce::dontSendNotification);
    else if (forGenerate)
        nextStatusLabel.setText("Next overrides armed: Generate", juce::dontSendNotification);
    else
        nextStatusLabel.setText("Next overrides armed: Regenerate", juce::dontSendNotification);

    nextStatusLabel.setColour(juce::Label::textColourId, AppColours::warning);
    clearNextButton.setEnabled(true);
    repaint();
}

void ControlsPanel::paint(juce::Graphics& g)
{
    g.fillAll(AppColours::background);

    auto outer = getLocalBounds().toFloat().reduced(8.0f);
    g.setColour(AppColours::surface);
    g.fillRoundedRectangle(outer, Layout::borderRadiusLG);
    g.setColour(AppColours::borderSubtle);
    g.drawRoundedRectangle(outer, Layout::borderRadiusLG, 1.0f);

    auto area = getLocalBounds().reduced(18).toFloat();
    area.removeFromTop(38.0f); // Title + spacing

    // Section 1: Creative Intent & Presets (matches resized() geometry exactly)
    const float sectionHeaderH = 30.0f;
    const float intentBodyH = 10.0f * (float)(26 + 8) + 2.0f * (float)(20 + 8) + 12.0f;
    auto intentSection = area.removeFromTop(sectionHeaderH + intentBodyH);
    drawSection(g, intentSection, "CREATIVE INTENT & PRESETS");

    area.removeFromTop(14.0f);
    const float scopeBodyH = (float)(26 + 8) + (float)(20 + 10) + 2.0f * 32.0f + 8.0f + 14.0f;
    auto scopeSection = area.removeFromTop(sectionHeaderH + scopeBodyH);
    drawSection(g, scopeSection, "OVERRIDE SCOPE & ACTIONS");
}

juce::var ControlsPanel::buildOverrides() const
{
    juce::DynamicObject::Ptr overrides = new juce::DynamicObject();

    // tension_arc_shape
    {
        const auto selectedId = tensionShapeCombo.getSelectedId();
        if (selectedId > 1)
            overrides->setProperty("tension_arc_shape", tensionShapeCombo.getText());
    }

    // tension_intensity (0 means "unset" for global controls)
    {
        const double intensity = tensionIntensitySlider.getValue();
        if (intensity > 0.0)
            overrides->setProperty("tension_intensity", intensity);
    }

    // motif_mode
    {
        const auto selectedId = motifModeCombo.getSelectedId();
        if (selectedId > 1)
            overrides->setProperty("motif_mode", motifModeCombo.getText());
    }

    // num_motifs
    overrides->setProperty("num_motifs", (int) numMotifsSlider.getValue());

    // presets
    if (presetEditor.getText().trim().isNotEmpty())
        overrides->setProperty("preset", presetEditor.getText().trim());

    if (stylePresetEditor.getText().trim().isNotEmpty())
        overrides->setProperty("style_preset", stylePresetEditor.getText().trim());

    if (productionPresetEditor.getText().trim().isNotEmpty())
        overrides->setProperty("production_preset", productionPresetEditor.getText().trim());

    if (orchestralStagePresetCombo.getSelectedId() > 1)
    {
        auto preset = orchestralStagePresetCombo.getText().trim().toLowerCase();
        if (preset == "chamber" || preset == "concert" || preset == "epic")
            overrides->setProperty("orchestral_stage_preset", preset);
    }

    // neural_planner (Phase C: auto | on | off)
    {
        const auto selectedId = neuralPlannerCombo.getSelectedId();
        const juce::String mode = (selectedId == 2 ? "on" : (selectedId == 3 ? "off" : "auto"));
        overrides->setProperty("neural_planner", mode);
    }

    // seed
    if (seedEditor.getText().trim().isNotEmpty())
    {
        const auto seedText = seedEditor.getText().trim();
        const int seedValue = seedText.getIntValue();
        if (seedValue != 0 || seedText == "0")
            overrides->setProperty("seed", seedValue);
    }

    // duration_bars (server also accepts legacy "bars" per-request, but global uses duration_bars)
    overrides->setProperty("duration_bars", (int) durationBarsSlider.getValue());

    return juce::var(overrides.get());
}

void ControlsPanel::resized()
{
    auto area = getLocalBounds().reduced(18);

    titleLabel.setBounds(area.removeFromTop(30));
    area.removeFromTop(8);

    // Section 1: Creative Intent & Presets
    constexpr int sectionHeaderH = 30;
    constexpr int rowH = 26;
    constexpr int rowGap = 8;
    const int intentBodyH = 10 * (rowH + rowGap) + 2 * (20 + rowGap) + 12;
    auto intentBox = area.removeFromTop(sectionHeaderH + intentBodyH);
    intentBox.removeFromTop(sectionHeaderH);
    auto intentInner = intentBox.reduced(12, 4);

    auto placeRow = [&](juce::Rectangle<int>& container, juce::Component& left, juce::Component& right, int height = 26) {
        auto r = container.removeFromTop(height);
        auto leftW = (int)(r.getWidth() * 0.44f);
        left.setBounds(r.removeFromLeft(leftW));
        right.setBounds(r);
        container.removeFromTop(rowGap);
    };

    placeRow(intentInner, tensionShapeLabel, tensionShapeCombo);
    placeRow(intentInner, tensionIntensityLabel, tensionIntensitySlider);
    placeRow(intentInner, motifModeLabel, motifModeCombo);
    placeRow(intentInner, numMotifsLabel, numMotifsSlider);
    placeRow(intentInner, presetLabel, presetEditor);
    placeRow(intentInner, stylePresetLabel, stylePresetEditor);
    placeRow(intentInner, productionPresetLabel, productionPresetEditor);
    placeRow(intentInner, orchestralStagePresetLabel, orchestralStagePresetCombo);
    orchestralStageReadoutLabel.setBounds(intentInner.removeFromTop(20));
    intentInner.removeFromTop(rowGap);
    placeRow(intentInner, neuralPlannerLabel, neuralPlannerCombo);
    neuralPlannerReadoutLabel.setBounds(intentInner.removeFromTop(20));
    intentInner.removeFromTop(rowGap);
    placeRow(intentInner, seedLabel, seedEditor);
    placeRow(intentInner, durationBarsLabel, durationBarsSlider);

    area.removeFromTop(14);

    // Section 2: Override Scope & Actions
    const int scopeBodyH = (rowH + rowGap) + (20 + 10) + 2 * 32 + 8 + 14;
    auto scopeBox = area.removeFromTop(sectionHeaderH + scopeBodyH);
    scopeBox.removeFromTop(sectionHeaderH);
    auto scopeInner = scopeBox.reduced(12, 4);

    placeRow(scopeInner, nextScopeLabel, nextScopeCombo);
    nextStatusLabel.setBounds(scopeInner.removeFromTop(20));
    scopeInner.removeFromTop(10);

    auto row1 = scopeInner.removeFromTop(32);
    applyGlobalButton.setBounds(row1.removeFromLeft((row1.getWidth() / 2) - 4));
    row1.removeFromLeft(8);
    clearGlobalButton.setBounds(row1);

    scopeInner.removeFromTop(8);
    auto row2 = scopeInner.removeFromTop(32);
    applyNextButton.setBounds(row2.removeFromLeft((row2.getWidth() / 2) - 4));
    row2.removeFromLeft(8);
    clearNextButton.setBounds(row2);
}
