/*
  ==============================================================================

    ApolloSynthInspector.h

    Compact Studio Synth Controls strip for Apollo built-in multi-engine synths
    (Apollo Analog + Apollo Studio: Analog, FM-Tine, Pluck, Drums, Ensemble).

    Layout heights:
    - Expanded : 110 px (4 + 22 header + 4 gap + 72 knob row + 8 margin)
    - Collapsed:  26 px (header row only)
    - PoppedOut:   0 px docked slot (floats in external DocumentWindow, 620 x 260 px with Dual Visualizer)

    Gesture / Undo contract:
    - onMacroLiveChanged      fires on every drag tick (lock-free audio atomic ONLY)
    - onMacroGestureCommitted fires ONCE on drag end / reset / commit (1 Undo step)

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "../Audio/ApolloAnalogSynth.h"

#include <array>
#include <functional>
#include <optional>
#include <vector>

namespace UI
{

//==============================================================================
class ApolloSynthInspector : public juce::Component,
                             private juce::Timer
{
public:
    static constexpr int kNumMacros = 8;
    static constexpr int kExpandedHeight = 110;
    static constexpr int kCollapsedHeight = 26;
    static constexpr int kPopOutWidth = 620;
    static constexpr int kPopOutHeight = 260;
    static constexpr int kVisualizerMinHeight = 180;
    static constexpr int kNarrowPagingThresholdPx = 560;

    struct UserPresetEntry
    {
        juce::String id;            // "user:<slug>"
        juce::String name;          // Human-readable display name
        juce::String basePresetId;  // "analog:*" or "studio:*"
        std::array<float, kNumMacros> macros { 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f };
        juce::String createdAt;
    };

    ApolloSynthInspector();
    ~ApolloSynthInspector() override;

    //==========================================================================
    // Public Sync API
    //==========================================================================

    void bindToTrack(int trackIndex,
                     const juce::String& trackName,
                     const juce::String& presetId,
                     const std::array<float, kNumMacros>& currentMacros,
                     const std::array<float, kNumMacros>& defaultMacros,
                     bool isModified);

    void setCollapsed(bool shouldCollapse);
    bool isCollapsed() const noexcept { return collapsed; }

    void setPoppedOut(bool shouldPopOut);
    bool isPoppedOut() const noexcept { return poppedOut; }

    /** Connect a lock-free per-track oscilloscope sample provider (returns true when active). */
    void setScopeSampleProvider(std::function<bool(float*, int)> provider);

    /** Connect a provider reporting whether Live Mix synth playback is currently active. */
    void setLiveMixActiveProvider(std::function<bool()> provider);
    bool isLiveMixActiveForScope() const;

    /** Set optional AI-authored baseline macro values and source tag ("ai", "ai+user", etc.). */
    void setAiBaselineMacros(const std::optional<std::array<float, 8>>& baseline,
                             const juce::String& macroSource = {});

    bool hasAiBaselineMacros() const noexcept { return aiBaselineMacros.has_value(); }
    juce::String getMacroSourceBadgeText() const;

    int getPreferredHeight() const noexcept;

    // Test & layout inspection getters
    juce::Rectangle<int> getVisualizerBounds() const noexcept { return visualizerBounds; }
    juce::Rectangle<int> getScopeBounds() const noexcept { return scopeBounds; }
    bool isVisualizerVisible() const noexcept { return visualizerVisible; }
    bool areAllMacroSlidersLaidOut() const noexcept;
    bool isVisualizerTimerRunning() const noexcept { return isTimerRunning(); }
    float getScopeDisplayGainForTest() const noexcept { return scopeDisplayGain; }
    juce::String getScopeStatusPillText() const;
    void clickPopOutButtonForTest()
    {
        if (popOutButton.isEnabled() && popOutButton.onClick)
            popOutButton.onClick();
    }

    //==========================================================================
    // State Inspection & User Presets (~/.apollo/synth_user_presets.json)
    //==========================================================================

    int getBoundTrackIndex() const noexcept { return boundTrackIndex; }
    juce::String getBoundTrackName() const { return boundTrackName; }
    juce::String getBoundPresetId() const { return boundPresetId; }
    mmg::SynthEngineType getCurrentEngineType() const noexcept { return currentEngineType; }
    juce::String getEngineBadgeText() const;
    juce::String getMacroLabelText(int macroIndex) const;
    bool isModified() const noexcept { return macrosModified; }
    bool isCompareModeActive() const noexcept { return compareModeB; }

    const std::array<float, kNumMacros>& getCurrentMacros() const noexcept { return currentMacros; }
    const std::array<float, kNumMacros>& getDefaultMacros() const noexcept { return defaultMacros; }
    juce::Slider* getMacroSlider(int macroIndex);

    static juce::File getDefaultUserPresetsFile();
    bool loadUserPresets(const juce::File& file = getDefaultUserPresetsFile());
    bool saveCurrentAsUserPreset(const juce::String& presetName,
                                 const juce::File& file = getDefaultUserPresetsFile());
    int getUserPresetCount() const noexcept { return static_cast<int>(userPresets.size()); }

    //==========================================================================
    // Callbacks (1 drag = 1 Undo step)
    //==========================================================================

    std::function<void(int macroIndex, float value01)> onMacroLiveChanged;
    std::function<void(int macroIndex, float value01)> onMacroGestureCommitted;
    std::function<void()> onResetMacrosRequested;
    std::function<void(const juce::String& presetId)> onPresetSelected;
    std::function<void(bool shouldPopOut)> onPopOutToggled;
    std::function<void(bool isCollapsed)> onCollapseToggled;
    std::function<void()> onSwitchToLiveMixRequested;

    /** Optional callback for applying a saved User Preset atomically.
        If unset, selecting a User Preset falls back to onPresetSelected(basePresetId)
        followed by onMacroLiveChanged / onMacroGestureCommitted for each macro. */
    std::function<void(const juce::String& basePresetId,
                       const std::array<float, kNumMacros>& macros,
                       const juce::String& userPresetId)> onUserPresetSelected;

    //==========================================================================
    // Component Overrides
    //==========================================================================

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    void visibilityChanged() override;
    void parentHierarchyChanged() override;
    void mouseMove(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;

private:
    void timerCallback() override;
    void updateVisualizerTimerState();
    void refreshScopeSamples();
    void paintOscilloscope(juce::Graphics& g, juce::Rectangle<int> area, juce::Colour accent) const;
    void paintEnvFilterCurve(juce::Graphics& g, juce::Rectangle<int> area, juce::Colour accent) const;
    bool hasDivergedFromAiBaseline() const noexcept;
    static juce::Colour getEngineAccentColour(mmg::SynthEngineType engine);
    static const char* getCanonicalMacroKey(int macroIndex);
    static juce::String getMacroDisplayLabel(mmg::SynthEngineType engine, int macroIndex);
    static juce::String makeUserPresetSlug(const juce::String& name);

    void rebuildPresetCombo();
    void updateMacroLabelsAndTheme();
    void recomputeModifiedFlag();
    void stepPreset(int delta);
    void onPresetComboChanged();
    void onCompareToggled();
    void onResetClicked();
    void showSavePresetDialog();
    void toggleKnobPage();

    int boundTrackIndex = -1;
    juce::String boundTrackName;
    juce::String boundPresetId;
    mmg::SynthEngineType currentEngineType = mmg::SynthEngineType::VirtualAnalog;

    std::array<float, kNumMacros> currentMacros { 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f };
    std::array<float, kNumMacros> defaultMacros { 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f };
    std::array<float, kNumMacros> savedAMacros  { 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f };
    std::optional<std::array<float, kNumMacros>> aiBaselineMacros;
    juce::String macroSourceTag;
    std::array<bool, kNumMacros> sliderDragging { false, false, false, false, false, false, false, false };

    bool macrosModified = false;
    bool compareModeB = false;
    bool collapsed = false;
    bool poppedOut = false;
    bool visualizerVisible = false;
    bool isUpdatingControls = false;
    int activeKnobPage = 0; // 0 = knobs 1-4, 1 = knobs 5-8 (used only when width < 560)

    std::function<bool(float*, int)> scopeSampleProvider;
    std::function<bool()> liveMixActiveProvider;
    std::array<float, mmg::ApolloAnalogSynth::kScopeBufferSize> scopeSamples {};
    float scopeDisplayGain = 1.0f;
    bool scopeWasSilent = true;

    std::vector<mmg::ApolloAnalogSynth::PresetInfo> builtInPresets;
    std::vector<UserPresetEntry> userPresets;

    // Header & visualizer layout bounds
    juce::Rectangle<int> engineBadgeBounds;
    juce::Rectangle<int> aiSourceBadgeBounds;
    juce::Rectangle<int> modifiedDotBounds;
    juce::Rectangle<int> visualizerBounds;
    juce::Rectangle<int> scopeBounds;
    juce::Rectangle<int> envFilterBounds;
    juce::ComboBox presetCombo;
    juce::TextButton prevPresetButton { "<" };
    juce::TextButton nextPresetButton { ">" };
    juce::TextButton pageToggleButton { "1-4" };
    juce::TextButton compareButton { "A/B" };
    juce::TextButton resetButton { "Reset" };
    juce::TextButton saveButton { "Save" };
    juce::TextButton popOutButton { "^" };
    juce::TextButton collapseButton { "v" };

    // 8 Macro rotary sliders + labels
    std::array<juce::Slider, kNumMacros> macroSliders;
    std::array<juce::Label, kNumMacros> macroLabels;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ApolloSynthInspector)
};

} // namespace UI
