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

    styleCompactButton(popOutButton, "Pop Out Studio Synth Controls");
    popOutButton.onClick = [this]()
    {
        const bool desiredPopOut = !poppedOut;
        if (onPopOutToggled)
            onPopOutToggled(desiredPopOut);
        else
            setPoppedOut(desiredPopOut);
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

    rebuildPresetCombo();
    updateMacroLabelsAndTheme();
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
    const bool trackChanged = (boundTrackIndex != trackIndex);
    boundTrackIndex = trackIndex;
    boundTrackName = trackName;
    boundPresetId = presetId;
    currentEngineType = mmg::ApolloAnalogSynth::getEngineTypeForPreset(presetId);

    if (trackChanged)
    {
        aiBaselineMacros.reset();
        macroSourceTag.clear();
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
    if (trackChanged)
        resized();
    repaint();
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

    collapsed = shouldCollapse;
    collapseButton.setButtonText(collapsed ? ">" : "v");
    resized();
    repaint();
}

void ApolloSynthInspector::setPoppedOut(bool shouldPopOut)
{
    if (poppedOut == shouldPopOut)
    {
        updateVisualizerTimerState();
        return;
    }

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
    if (!aiBaselineMacros.has_value())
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
    if (!modifiedDotBounds.isEmpty() && macrosModified)
    {
        g.setColour(AppColours::mpcAmber);
        g.fillEllipse(modifiedDotBounds.toFloat());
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

    const auto& m = compareModeB ? defaultMacros : currentMacros;
    const float tone    = juce::jlimit(0.0f, 1.0f, m[0]);
    const float bite    = juce::jlimit(0.0f, 1.0f, m[1]);
    const float drive   = juce::jlimit(0.0f, 1.0f, m[2]);
    const float attack  = juce::jlimit(0.0f, 1.0f, m[3]);
    const float release = juce::jlimit(0.0f, 1.0f, m[4]);
    const float space   = juce::jlimit(0.0f, 1.0f, m[7]);

    // 1. Live Filter / Tone Frequency Response Curve (cyan/teal secondary trace)
    const juce::Colour filterCol(0xFF38BDF8);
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

    float baseSustain = 0.62f;
    if (currentEngineType == mmg::SynthEngineType::WaveguidePluck)
        baseSustain = 0.28f;
    else if (currentEngineType == mmg::SynthEngineType::PhysicalDrumKit)
        baseSustain = 0.14f;
    else if (currentEngineType == mmg::SynthEngineType::FmElectricPiano)
        baseSustain = 0.36f;
    const float susLevel = juce::jlimit(0.12f, 0.88f, baseSustain + 0.14f * drive);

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
    if (!poppedOut && collapsed)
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

void ApolloSynthInspector::resized()
{
    auto bounds = getLocalBounds();
    if (bounds.getHeight() <= 0 || bounds.getWidth() <= 0)
    {
        engineBadgeBounds = {};
        aiSourceBadgeBounds = {};
        modifiedDotBounds = {};
        visualizerBounds = {};
        scopeBounds = {};
        envFilterBounds = {};
        visualizerVisible = false;
        for (int i = 0; i < kNumMacros; ++i)
        {
            macroSliders[(size_t)i].setVisible(false);
            macroLabels[(size_t)i].setVisible(false);
        }
        updateVisualizerTimerState();
        return;
    }

    const bool isDockedCollapsed = (!poppedOut && collapsed);

    // Top margin + Header row (22 px)
    auto content = bounds.reduced(6, 0);
    content.removeFromTop(isDockedCollapsed ? 2 : (poppedOut ? 6 : 4));
    auto headerRow = content.removeFromTop(22);

    // Left: Engine badge (64x18) + optional AI / AI+User source pill
    engineBadgeBounds = headerRow.removeFromLeft(64).withSizeKeepingCentre(64, 18);
    headerRow.removeFromLeft(5);

    const juce::String sourceBadge = getMacroSourceBadgeText();
    if (sourceBadge.isNotEmpty())
    {
        const int pillW = sourceBadge.length() > 3 ? 52 : 26;
        aiSourceBadgeBounds = headerRow.removeFromLeft(pillW).withSizeKeepingCentre(pillW, 18);
        headerRow.removeFromLeft(5);
    }
    else
    {
        aiSourceBadgeBounds = {};
    }

    // Right: Collapse (hidden when popped out), Pop-out / Dock, Save, Reset, A/B, and optional Page chip
    if (poppedOut)
    {
        collapseButton.setVisible(false);
        collapseButton.setBounds(0, 0, 0, 0);
        popOutButton.setVisible(true);
        popOutButton.setBounds(headerRow.removeFromRight(42).withSizeKeepingCentre(42, 20));
    }
    else
    {
        collapseButton.setVisible(true);
        collapseButton.setBounds(headerRow.removeFromRight(22).withSizeKeepingCentre(22, 20));
        headerRow.removeFromRight(3);
        popOutButton.setVisible(true);
        popOutButton.setBounds(headerRow.removeFromRight(22).withSizeKeepingCentre(22, 20));
    }

    headerRow.removeFromRight(5);
    saveButton.setVisible(true);
    saveButton.setBounds(headerRow.removeFromRight(44).withSizeKeepingCentre(44, 20));
    headerRow.removeFromRight(3);
    resetButton.setVisible(true);
    resetButton.setBounds(headerRow.removeFromRight(46).withSizeKeepingCentre(46, 20));
    headerRow.removeFromRight(3);
    compareButton.setVisible(true);
    compareButton.setBounds(headerRow.removeFromRight(30).withSizeKeepingCentre(30, 20));

    const bool useNarrowPaging = (!isDockedCollapsed && getWidth() < kNarrowPagingThresholdPx);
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

    // Remaining left/middle header: Preset Combo + [<] [>] + modified dot
    const int availForPreset = juce::jmax(60, headerRow.getWidth() - 52);
    const int comboW = juce::jlimit(80, 240, juce::jmin(availForPreset, 220));
    presetCombo.setVisible(true);
    presetCombo.setBounds(headerRow.removeFromLeft(comboW).withSizeKeepingCentre(comboW, 20));
    headerRow.removeFromLeft(3);
    prevPresetButton.setVisible(true);
    prevPresetButton.setBounds(headerRow.removeFromLeft(18).withSizeKeepingCentre(18, 20));
    headerRow.removeFromLeft(2);
    nextPresetButton.setVisible(true);
    nextPresetButton.setBounds(headerRow.removeFromLeft(18).withSizeKeepingCentre(18, 20));
    headerRow.removeFromLeft(5);
    modifiedDotBounds = (headerRow.getWidth() >= 8)
        ? headerRow.removeFromLeft(8).withSizeKeepingCentre(7, 7)
        : juce::Rectangle<int>();

    if (isDockedCollapsed)
    {
        visualizerVisible = false;
        visualizerBounds = {};
        scopeBounds = {};
        envFilterBounds = {};
        for (int i = 0; i < kNumMacros; ++i)
        {
            macroSliders[(size_t)i].setVisible(false);
            macroLabels[(size_t)i].setVisible(false);
        }
        updateVisualizerTimerState();
        return;
    }

    // Dual Live Visualizer strip (floating pop-out ONLY when height >= 180 px)
    if (poppedOut && bounds.getHeight() >= kVisualizerMinHeight)
    {
        content.removeFromTop(6);
        constexpr int kKnobBlockWithMargin = 72 + 6 + 6; // knob row + gap + bottom margin
        const int vizH = juce::jmax(48, content.getHeight() - kKnobBlockWithMargin);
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

    // Knob row (72 px)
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
    resized();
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
