/*
  ==============================================================================

    ApolloSynthInspector.cpp

    Implementation of UI::ApolloSynthInspector - compact studio synth controls
    with engine-adapted macro labels, A/B compare, user preset persistence,
    pop-out/collapse modes, and 1-drag = 1-Undo gesture commit discipline.

  ==============================================================================
*/

#include "ApolloSynthInspector.h"
#include "Theme/ColourScheme.h"
#include "Theme/LayoutConstants.h"

#include <cmath>

namespace UI
{

namespace
{
constexpr int kBuiltInPresetBaseId = 1000;
constexpr int kUserPresetBaseId = 2000;
constexpr float kModifiedEpsilon = 0.005f;
}

//==============================================================================
ApolloSynthInspector::ApolloSynthInspector()
{
    builtInPresets = mmg::ApolloAnalogSynth::getAllBuiltInPresets();
    loadUserPresets();

    // Preset selector ComboBox
    presetCombo.setTextWhenNothingSelected("Select Synth Preset...");
    presetCombo.setColour(juce::ComboBox::backgroundColourId, AppColours::mpcControlBg);
    presetCombo.setColour(juce::ComboBox::textColourId, AppColours::textPrimary);
    presetCombo.setColour(juce::ComboBox::outlineColourId, AppColours::mpcControlBorder);
    presetCombo.setColour(juce::ComboBox::focusedOutlineColourId, AppColours::mpcAccentStrong);
    presetCombo.setColour(juce::ComboBox::arrowColourId, AppColours::mpcAccentStrong);
    presetCombo.onChange = [this]() { onPresetComboChanged(); };
    addAndMakeVisible(presetCombo);

    // Preset step buttons
    auto styleCompactButton = [](juce::TextButton& btn, const juce::String& tooltip)
    {
        btn.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
        btn.setColour(juce::TextButton::buttonOnColourId, AppColours::primary);
        btn.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
        btn.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
        btn.setTooltip(tooltip);
    };

    styleCompactButton(prevPresetButton, "Previous Synth Preset");
    prevPresetButton.onClick = [this]() { stepPreset(-1); };
    addAndMakeVisible(prevPresetButton);

    styleCompactButton(nextPresetButton, "Next Synth Preset");
    nextPresetButton.onClick = [this]() { stepPreset(1); };
    addAndMakeVisible(nextPresetButton);

    styleCompactButton(pageToggleButton, "Switch Macro Knob Page (1-4 / 5-8)");
    pageToggleButton.onClick = [this]() { toggleKnobPage(); };
    pageToggleButton.setVisible(false);
    addChildComponent(pageToggleButton);

    styleCompactButton(compareButton, "Compare Current (A) vs Preset Default (B)");
    compareButton.setClickingTogglesState(true);
    compareButton.setColour(juce::TextButton::buttonOnColourId, AppColours::mpcAmber.withAlpha(0.85f));
    compareButton.setColour(juce::TextButton::textColourOnId, juce::Colours::black);
    compareButton.onClick = [this]() { onCompareToggled(); };
    addAndMakeVisible(compareButton);

    styleCompactButton(resetButton, "Reset All Macros to Preset Defaults");
    resetButton.onClick = [this]() { onResetClicked(); };
    addAndMakeVisible(resetButton);

    styleCompactButton(saveButton, "Save Current Macros as User Preset");
    saveButton.onClick = [this]() { showSavePresetDialog(); };
    addAndMakeVisible(saveButton);

    styleCompactButton(popOutButton, "Pop Out / Dock Studio Synth Controls");
    popOutButton.onClick = [this]()
    {
        const bool nextPop = !poppedOut;
        setPoppedOut(nextPop);
        if (onPopOutToggled)
            onPopOutToggled(nextPop);
    };
    addAndMakeVisible(popOutButton);

    styleCompactButton(collapseButton, "Collapse / Expand Studio Synth Controls");
    collapseButton.onClick = [this]()
    {
        const bool nextCollapsed = !collapsed;
        setCollapsed(nextCollapsed);
        if (onCollapseToggled)
            onCollapseToggled(nextCollapsed);
    };
    addAndMakeVisible(collapseButton);

    // 8 rotary macro knobs + labels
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

            const float val = juce::jlimit(0.0f, 1.0f, static_cast<float>(macroSliders[(size_t)i].getValue()));
            currentMacros[(size_t)i] = val;
            recomputeModifiedFlag();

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

    rebuildPresetCombo();
    updateMacroLabelsAndTheme();
}

ApolloSynthInspector::~ApolloSynthInspector() = default;

//==============================================================================
void ApolloSynthInspector::bindToTrack(int trackIndex,
                                       const juce::String& trackName,
                                       const juce::String& presetId,
                                       const std::array<float, kNumMacros>& newCurrentMacros,
                                       const std::array<float, kNumMacros>& newDefaultMacros,
                                       bool isModifiedFlag)
{
    boundTrackIndex = trackIndex;
    boundTrackName = trackName;
    boundPresetId = presetId;
    currentEngineType = mmg::ApolloAnalogSynth::getEngineTypeForPreset(presetId);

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

    isUpdatingControls = true;
    compareButton.setToggleState(false, juce::dontSendNotification);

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

    isUpdatingControls = false;

    updateMacroLabelsAndTheme();
    repaint();
}

void ApolloSynthInspector::setCollapsed(bool shouldCollapse)
{
    if (collapsed == shouldCollapse)
        return;

    collapsed = shouldCollapse;
    collapseButton.setButtonText(collapsed ? ">" : "v");
    resized();
    repaint();
}

void ApolloSynthInspector::setPoppedOut(bool shouldPopOut)
{
    if (poppedOut == shouldPopOut)
        return;

    poppedOut = shouldPopOut;
    popOutButton.setColour(juce::TextButton::buttonColourId,
                           poppedOut ? AppColours::primary : AppColours::surfaceAlt);
    popOutButton.setColour(juce::TextButton::textColourOffId,
                           poppedOut ? juce::Colours::white : AppColours::textPrimary);
    resized();
    repaint();
}

int ApolloSynthInspector::getPreferredHeight() const noexcept
{
    if (poppedOut)
        return 0;
    return collapsed ? kCollapsedHeight : kExpandedHeight;
}

juce::String ApolloSynthInspector::getEngineBadgeText() const
{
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
    if (cleanName.isEmpty() || boundPresetId.isEmpty())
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

    const juce::Colour accent = getEngineAccentColour(currentEngineType);

    g.setColour(AppColours::border);
    g.drawRoundedRectangle(bounds.reduced(0.5f), Layout::borderRadiusSM, 1.0f);

    // Subtle top accent hairline matching active synth engine
    g.setColour(accent.withAlpha(0.65f));
    g.fillRect(bounds.getX() + 4.0f, bounds.getY() + 1.0f, bounds.getWidth() - 8.0f, 1.5f);

    // Engine badge pill (64x18)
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

    // Modified dot indicator
    if (!modifiedDotBounds.isEmpty() && macrosModified)
    {
        g.setColour(AppColours::mpcAmber);
        g.fillEllipse(modifiedDotBounds.toFloat());
    }
}

void ApolloSynthInspector::paintOverChildren(juce::Graphics& g)
{
    if (collapsed || poppedOut)
        return;

    // Draw subtle default-value anchor tick on each visible rotary knob
    const juce::Colour tickCol = AppColours::textPrimary.withAlpha(0.65f);
    g.setColour(tickCol);

    for (int i = 0; i < kNumMacros; ++i)
    {
        const auto& slider = macroSliders[(size_t)i];
        if (!slider.isVisible())
            continue;

        const auto rp = slider.getRotaryParameters();
        const float normDef = juce::jlimit(0.0f, 1.0f, defaultMacros[(size_t)i]);
        const float angle = rp.startAngleRadians + normDef * (rp.endAngleRadians - rp.startAngleRadians);

        const auto sb = slider.getBounds().toFloat();
        const float cx = sb.getCentreX();
        const float cy = sb.getCentreY();
        const float outerR = juce::jmin(sb.getWidth(), sb.getHeight()) * 0.48f;
        const float innerR = outerR - 3.5f;

        const float sinA = std::sin(angle);
        const float cosA = -std::cos(angle);
        g.drawLine(cx + innerR * sinA, cy + innerR * cosA,
                   cx + outerR * sinA, cy + outerR * cosA,
                   1.4f);
    }
}

void ApolloSynthInspector::resized()
{
    auto bounds = getLocalBounds();
    if (bounds.getHeight() <= 0 || bounds.getWidth() <= 0 || poppedOut)
    {
        engineBadgeBounds = {};
        modifiedDotBounds = {};
        for (int i = 0; i < kNumMacros; ++i)
        {
            macroSliders[(size_t)i].setVisible(false);
            macroLabels[(size_t)i].setVisible(false);
        }
        return;
    }

    // Top margin (4 px) + Header row (22 px)
    auto content = bounds.reduced(6, 0);
    content.removeFromTop(collapsed ? 2 : 4);
    auto headerRow = content.removeFromTop(22);

    // Left: Engine badge (64x18)
    engineBadgeBounds = headerRow.removeFromLeft(64).withSizeKeepingCentre(64, 18);
    headerRow.removeFromLeft(6);

    // Right: Collapse, Pop-out, Save, Reset, A/B, and optional Page chip
    collapseButton.setBounds(headerRow.removeFromRight(22).withSizeKeepingCentre(22, 20));
    headerRow.removeFromRight(3);
    popOutButton.setBounds(headerRow.removeFromRight(22).withSizeKeepingCentre(22, 20));
    headerRow.removeFromRight(5);
    saveButton.setBounds(headerRow.removeFromRight(44).withSizeKeepingCentre(44, 20));
    headerRow.removeFromRight(3);
    resetButton.setBounds(headerRow.removeFromRight(46).withSizeKeepingCentre(46, 20));
    headerRow.removeFromRight(3);
    compareButton.setBounds(headerRow.removeFromRight(30).withSizeKeepingCentre(30, 20));

    const bool useNarrowPaging = (!collapsed && getWidth() < kNarrowPagingThresholdPx);
    if (useNarrowPaging)
    {
        headerRow.removeFromRight(4);
        pageToggleButton.setVisible(true);
        pageToggleButton.setBounds(headerRow.removeFromRight(34).withSizeKeepingCentre(34, 20));
    }
    else
    {
        pageToggleButton.setVisible(false);
        pageToggleButton.setBounds(0, 0, 0, 0);
    }

    headerRow.removeFromRight(6);

    // Remaining left/middle header: Preset Combo (180..240 px clamped to available) + [<] [>] + modified dot
    const int availForPreset = juce::jmax(60, headerRow.getWidth() - 52);
    const int comboW = juce::jlimit(90, 240, juce::jmin(availForPreset, 220));
    presetCombo.setBounds(headerRow.removeFromLeft(comboW).withSizeKeepingCentre(comboW, 20));
    headerRow.removeFromLeft(3);
    prevPresetButton.setBounds(headerRow.removeFromLeft(18).withSizeKeepingCentre(18, 20));
    headerRow.removeFromLeft(2);
    nextPresetButton.setBounds(headerRow.removeFromLeft(18).withSizeKeepingCentre(18, 20));
    headerRow.removeFromLeft(5);
    modifiedDotBounds = (headerRow.getWidth() >= 8)
        ? headerRow.removeFromLeft(8).withSizeKeepingCentre(7, 7)
        : juce::Rectangle<int>();

    if (collapsed)
    {
        for (int i = 0; i < kNumMacros; ++i)
        {
            macroSliders[(size_t)i].setVisible(false);
            macroLabels[(size_t)i].setVisible(false);
        }
        return;
    }

    // Gap (4 px) + Knob row (72 px) + bottom margin (8 px)
    content.removeFromTop(4);
    auto knobRow = content.removeFromTop(72);

    const int firstIdx = useNarrowPaging ? (activeKnobPage * 4) : 0;
    const int visibleCount = useNarrowPaging ? 4 : kNumMacros;
    const int cellW = juce::jmax(56, knobRow.getWidth() / visibleCount);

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

        auto cell = knobRow.removeFromLeft(cellW);
        auto knobArea = cell.removeFromTop(50).withSizeKeepingCentre(44, 44);
        auto labelArea = cell.removeFromTop(14);
        macroSliders[(size_t)i].setBounds(knobArea);
        macroLabels[(size_t)i].setBounds(labelArea);
    }
}

//==============================================================================
// Internal Helpers
//==============================================================================

juce::Colour ApolloSynthInspector::getEngineAccentColour(mmg::SynthEngineType engine)
{
    switch (engine)
    {
        case mmg::SynthEngineType::VirtualAnalog:   return AppColours::mpcAmber;       // Warm amber
        case mmg::SynthEngineType::FmElectricPiano: return AppColours::mpcAccent;      // Studio teal
        case mmg::SynthEngineType::WaveguidePluck:  return AppColours::categoryStrings;// Acoustic green
        case mmg::SynthEngineType::PhysicalDrumKit: return AppColours::categoryDrums;  // Punchy red
        case mmg::SynthEngineType::FormantEnsemble: return AppColours::categorySynths; // Rich violet
        default:                                    return AppColours::mpcAmber;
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
    isUpdatingControls = true;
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

    isUpdatingControls = false;
}

void ApolloSynthInspector::updateMacroLabelsAndTheme()
{
    const juce::Colour accent = getEngineAccentColour(currentEngineType);
    for (int i = 0; i < kNumMacros; ++i)
    {
        const juce::String label = getMacroDisplayLabel(currentEngineType, i);
        macroLabels[(size_t)i].setText(label, juce::dontSendNotification);
        macroSliders[(size_t)i].setColour(juce::Slider::rotarySliderFillColourId, accent);
        macroSliders[(size_t)i].setTooltip(label + " (double-click to reset to preset default)");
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

            isUpdatingControls = true;
            currentMacros = chosen.macros;
            savedAMacros = chosen.macros;
            compareModeB = false;
            compareButton.setToggleState(false, juce::dontSendNotification);
            for (int i = 0; i < kNumMacros; ++i)
                macroSliders[(size_t)i].setValue(static_cast<double>(chosen.macros[(size_t)i]), juce::dontSendNotification);
            isUpdatingControls = false;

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
    if (isUpdatingControls)
        return;

    compareModeB = compareButton.getToggleState();

    isUpdatingControls = true;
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
    isUpdatingControls = false;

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
    compareModeB = false;
    isUpdatingControls = true;
    compareButton.setToggleState(false, juce::dontSendNotification);
    currentMacros = defaultMacros;
    savedAMacros = defaultMacros;
    for (int i = 0; i < kNumMacros; ++i)
        macroSliders[(size_t)i].setValue(static_cast<double>(defaultMacros[(size_t)i]), juce::dontSendNotification);
    isUpdatingControls = false;

    macrosModified = false;
    repaint();

    if (onResetMacrosRequested)
        onResetMacrosRequested();
}

void ApolloSynthInspector::showSavePresetDialog()
{
    auto* dialog = new juce::AlertWindow("Save Synth User Preset",
                                         "Enter a name for this Apollo Synth preset:",
                                         juce::MessageBoxIconType::NoIcon,
                                         this);
    const juce::String defaultName = boundTrackName.isNotEmpty() ? (boundTrackName + " Custom") : juce::String("My Synth Preset");
    dialog->addTextEditor("presetName", defaultName, "Preset Name:");
    dialog->addButton("Save", 1, juce::KeyPress(juce::KeyPress::returnKey));
    dialog->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));

    juce::Component::SafePointer<ApolloSynthInspector> safeThis(this);
    dialog->enterModalState(true, juce::ModalCallbackFunction::create(
        [safeThis, dialog](int result)
        {
            if (result == 1 && safeThis != nullptr)
            {
                const juce::String entered = dialog->getTextEditorContents("presetName").trim();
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

} // namespace UI
