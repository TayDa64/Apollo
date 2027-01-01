/*
  ==============================================================================

    ApolloSynthInspector.h

    Unified Studio Synth Configurator strip for Apollo built-in synths
    (Basic / Default Synth + Apollo Analog + Apollo Studio: Analog, FM-Tine,
    Pluck, Drums, Ensemble).

    Layout heights:
    - Expanded (Macro / Basic): 110 px (4 + 22 header + 4 gap + 72 knob row + 8 margin)
    - Expanded (Deep View)    : 186 px (header + 22 px sub-tab bar + deep parameter grid)
    - Collapsed               :  26 px (header row only)
    - PoppedOut               :   0 px docked slot (floats in external DocumentWindow,
                                620 x 260 px Macro / 620 x 340 px Deep with Dual Visualizer)

    Gesture / Undo contract:
    - onMacroLiveChanged / onBasicParamLiveChanged / onDeepParamLiveChanged
        fire on every drag tick (lock-free audio atomic ONLY)
    - onMacroGestureCommitted / onBasicParamCommitted / onDeepParamCommitted
        fire ONCE on drag end / reset / commit (1 Undo step)

    Pure ASCII source (MSVC-safe).

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "../Audio/ApolloAnalogSynth.h"

#include <array>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace UI
{

//==============================================================================
class ApolloSynthInspector : public juce::Component,
                             private juce::Timer
{
public:
    static constexpr int kNumMacros = 8;
    static constexpr int kNumBasicParams = 7; // Attack, Decay, Sustain, Release, Cutoff, LfoRate, LfoDepth (+ Waveform)
    static constexpr int kNumEngines = 6;     // Basic, Analog, FM-Tine, Pluck, Drums, Ensemble
    static constexpr int kNumDrumCategories = 6; // Kick, Snare, Clap, Hat, Tom, Cym
    static constexpr int kMaxDeepSlots = 10;
    static constexpr int kMaxDeepSubTabs = 6;

    static constexpr int kExpandedHeight = 110;
    static constexpr int kDeepExpandedHeight = 186;
    static constexpr int kCollapsedHeight = 26;
    static constexpr int kPopOutWidth = 620;
    static constexpr int kPopOutHeight = 260;
    static constexpr int kDeepPopOutHeight = 340;
    static constexpr int kVisualizerMinHeight = 180;
    static constexpr int kNarrowPagingThresholdPx = 560;
    static constexpr int kEnginePillCollapseThresholdPx = 620;

    struct UserPresetEntry
    {
        juce::String id;            // "user:<slug>"
        juce::String name;          // Human-readable display name
        juce::String basePresetId;  // "analog:*" or "studio:*"
        std::array<float, kNumMacros> macros { 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f };
        juce::String createdAt;
    };

    struct DrumCategoryUiState
    {
        int category = 0;       // 0=Kick, 1=Snare, 2=Clap, 3=Hat, 4=Tom, 5=Cym
        int model = -1;         // -1=Preset, 0=Analog, 1=Acoustic, 2=FM
        float tuneSemi = 0.0f;  // -12..+12
        float decayScale = 1.0f;// 0.25..4.0
        float snapAmt = -1.0f;  // <0 = inherit, 0..1
        float toneOffset = 0.0f;// -1..+1
        float levelDb = 0.0f;   // -12..+6
        float pan = 2.0f;       // >1.5 = inherit, -1..+1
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

    void bindToBasicSynthTrack(int trackIndex,
                               const juce::String& trackName,
                               int waveformId,
                               float attackSec,
                               float decaySec,
                               float sustainLevel,
                               float releaseSec,
                               float cutoffHz,
                               float lfoRateHz,
                               float lfoDepth);

    void setDeepViewActive(bool active);
    bool isDeepViewActive() const noexcept { return deepViewActive; }
    bool isBasicMode() const noexcept { return basicMode; }

    void setDeepParamValues(const std::unordered_map<std::string, float>& values);
    float getDeepParamValue(const juce::String& paramKey, float fallback = 0.0f) const;

    void setDrumCategoryValues(int catIndex,
                               int model,
                               float tuneSemi,
                               float decayScale,
                               float snapAmt,
                               float toneOffset,
                               float levelDb,
                               float pan);
    DrumCategoryUiState getDrumCategoryValues(int catIndex) const noexcept;

    void setCollapsed(bool shouldCollapse);
    bool isCollapsed() const noexcept { return collapsed; }

    void setPoppedOut(bool shouldPopOut);
    bool isPoppedOut() const noexcept { return poppedOut; }

    void setAuditionHolding(bool holding);
    bool isAuditionHolding() const noexcept { return auditionHolding; }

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

    //==========================================================================
    // Test & Layout Inspection Getters / Helpers
    //==========================================================================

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

    void clickDesignerButtonForTest()
    {
        if (designerButton.isEnabled() && designerButton.onClick)
            designerButton.onClick();
    }

    void clickEnginePillForTest(const juce::String& engineName);
    void setDeepViewActiveForTest(bool active);
    void setDeepParamForTest(const juce::String& paramKey, float value, bool commit);
    void setActiveDeepSubTabForTest(int subTabIndex);
    int getActiveDeepSubTabIndex() const noexcept { return activeDeepSubTab; }
    bool hasZeroOverlappingDeepControls() const noexcept;

    void clickAuditionForTest(bool holdMode = false);
    void stopAuditionForTest();
    bool resetButtonWantsKeyboardFocus() const noexcept { return resetButton.getWantsKeyboardFocus(); }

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

    // Existing Macro & Preset Callbacks
    std::function<void(int macroIndex, float value01)> onMacroLiveChanged;
    std::function<void(int macroIndex, float value01)> onMacroGestureCommitted;
    std::function<void()> onResetMacrosRequested;
    std::function<void(const juce::String& presetId)> onPresetSelected;
    std::function<void(bool shouldPopOut)> onPopOutToggled;
    std::function<void()> onOpenInstrumentDesignerRequested;
    std::function<void(bool isCollapsed)> onCollapseToggled;
    std::function<void()> onSwitchToLiveMixRequested;

    /** Optional callback for applying a saved User Preset atomically.
        If unset, selecting a User Preset falls back to onPresetSelected(basePresetId)
        followed by onMacroLiveChanged / onMacroGestureCommitted for each macro. */
    std::function<void(const juce::String& basePresetId,
                       const std::array<float, kNumMacros>& macros,
                       const juce::String& userPresetId)> onUserPresetSelected;

    // Slice 16C Unified Synth Configurator Callbacks
    std::function<void(int trackIndex, const juce::String& targetPresetId)> onEngineSwitchRequested;

    std::function<void(int trackIndex, int waveformId)> onBasicWaveformChanged;
    std::function<void(int trackIndex, const juce::String& paramKey, float value)> onBasicParamLiveChanged;
    std::function<void(int trackIndex, const juce::String& paramKey, float value)> onBasicParamCommitted;

    std::function<void(int trackIndex, const juce::String& paramKey, float value)> onDeepParamLiveChanged;
    std::function<void(int trackIndex, const juce::String& paramKey, float value)> onDeepParamCommitted;

    std::function<void(int trackIndex,
                       int categoryIndex,
                       int model,
                       float tuneSemi,
                       float decayScale,
                       float snapAmt,
                       float toneOffset,
                       float levelDb,
                       float pan)> onDrumCategoryChanged;

    /** Optional single-step Undo commit hook for drum category sliders (fires on drag end / combo change). */
    std::function<void(int trackIndex,
                       int categoryIndex,
                       int model,
                       float tuneSemi,
                       float decayScale,
                       float snapAmt,
                       float toneOffset,
                       float levelDb,
                       float pan)> onDrumCategoryCommitted;

    std::function<void(int trackIndex, int midiNote)> onDrumCategoryAuditionClicked;
    std::function<void(int trackIndex, int midiNote, bool chordMode, bool holdMode)> onSynthAuditionTriggered;
    std::function<void(int trackIndex)> onSynthAuditionStopped;
    std::function<void()> onPreferredHeightChanged;

    //==========================================================================
    // Component Overrides
    //==========================================================================

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    bool keyPressed(const juce::KeyPress& key) override;
    void visibilityChanged() override;
    void parentHierarchyChanged() override;
    void mouseMove(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;

private:
    enum class DeepControlKind
    {
        Knob,
        Combo,
        Toggle
    };

    struct DeepSlotSpec
    {
        juce::String paramKey;
        juce::String shortLabel;
        juce::String tooltip;
        juce::Colour accent;
        DeepControlKind kind = DeepControlKind::Knob;
        double minVal = 0.0;
        double maxVal = 1.0;
        double step = 0.01;
        double defaultVal = 0.5;
        double skewMidpoint = 0.0; // <= 0 means linear
        juce::String valueSuffix;
        juce::StringArray comboChoices;
        int drumFieldIndex = -1; // >= 0 for Drum category slots (0..6)
    };

    struct DeepSlotWidget
    {
        juce::Slider slider;
        juce::ComboBox combo;
        juce::TextButton toggle;
        juce::Label label;
        DeepSlotSpec spec;
        bool active = false;
        bool dragging = false;
    };

    void timerCallback() override;
    void updateVisualizerTimerState();
    void refreshScopeSamples();
    void paintOscilloscope(juce::Graphics& g, juce::Rectangle<int> area, juce::Colour accent) const;
    void paintEnvFilterCurve(juce::Graphics& g, juce::Rectangle<int> area, juce::Colour accent) const;
    bool hasDivergedFromAiBaseline() const noexcept;
    static juce::Colour getEngineAccentColour(mmg::SynthEngineType engine);
    static juce::Colour getBasicEngineAccentColour();
    static juce::Colour getEnginePillAccentColour(int enginePillIndex);
    static juce::String getCanonicalPresetIdForEngineIndex(int enginePillIndex);
    static const char* getCanonicalMacroKey(int macroIndex);
    static juce::String getMacroDisplayLabel(mmg::SynthEngineType engine, int macroIndex);
    static juce::String makeUserPresetSlug(const juce::String& name);

    int getActiveEnginePillIndex() const noexcept;
    void updateEngineSwitcherTheme();
    void handleEngineSwitchByIndex(int enginePillIndex);

    void rebuildPresetCombo();
    void updateMacroLabelsAndTheme();
    void recomputeModifiedFlag();
    void stepPreset(int delta);
    void onPresetComboChanged();
    void onCompareToggled();
    void onResetClicked();
    void showSavePresetDialog();
    void toggleKnobPage();

    // Deep view builders & sync helpers
    void rebuildDeepSubTabsAndSlots();
    void populateDeepSlotsForCurrentTab();
    void syncDeepSlotValuesFromState();
    void handleDeepSlotLiveChange(int slotIdx);
    void handleDeepSlotCommitted(int slotIdx);
    void fireDrumCategoryCallback(bool commit);
    int getAuditionMidiNoteForDrumCategory(int catIndex) const noexcept;
    int getCurrentAuditionMidiNote() const noexcept;
    bool shouldAuditionUseChordMode(bool holdMode) const noexcept;
    void updateAuditionButtonStyles();
    void hideAllMacroWidgets();
    void hideAllBasicWidgets();
    void hideAllDeepWidgets();

    int boundTrackIndex = -1;
    juce::String boundTrackName;
    juce::String boundPresetId;
    mmg::SynthEngineType currentEngineType = mmg::SynthEngineType::VirtualAnalog;
    bool basicMode = false;
    bool deepViewActive = false;
    int activeDeepSubTab = 0;
    int activeDrumCategory = 0;

    std::array<float, kNumMacros> currentMacros { 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f };
    std::array<float, kNumMacros> defaultMacros { 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f };
    std::array<float, kNumMacros> savedAMacros  { 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f };
    std::optional<std::array<float, kNumMacros>> aiBaselineMacros;
    juce::String macroSourceTag;
    std::array<bool, kNumMacros> sliderDragging { false, false, false, false, false, false, false, false };

    // Basic Synth mode state
    int basicWaveformId = 1; // 1=SIN, 2=TRI, 3=SAW, 4=PLS
    std::array<float, kNumBasicParams> basicParamValues {
        0.001f, 0.15f, 0.80f, 0.20f, 16000.0f, 5.0f, 0.0f
    };
    std::array<bool, kNumBasicParams> basicSliderDragging {
        false, false, false, false, false, false, false
    };

    // Deep Synth & Drum Category state
    std::unordered_map<std::string, float> deepParamValues;
    std::array<DrumCategoryUiState, kNumDrumCategories> drumCategories {};

    bool macrosModified = false;
    bool compareModeB = false;
    bool collapsed = false;
    bool poppedOut = false;
    bool auditionHolding = false;
    bool auditionMouseDown = false;
    bool suppressNextAuditionClick = false;
    double auditionMouseDownMs = 0.0;
    uint32_t auditionReleaseToken = 0;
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
    juce::Rectangle<int> basicModeTitleBounds;
    juce::Rectangle<int> visualizerBounds;
    juce::Rectangle<int> scopeBounds;
    juce::Rectangle<int> envFilterBounds;
    juce::Rectangle<int> deepPanelBounds;

    // Header 1-click Engine Switcher (6 pills >= 620 px, compact ComboBox < 620 px)
    std::array<juce::TextButton, kNumEngines> enginePillButtons;
    juce::ComboBox engineCombo;

    juce::ComboBox presetCombo;
    juce::TextButton prevPresetButton { "<" };
    juce::TextButton nextPresetButton { ">" };
    juce::TextButton pageToggleButton { "1-4" };
    juce::TextButton auditionButton { "Aud" };
    juce::TextButton holdButton { "Hold" };
    juce::TextButton deepToggleButton { "DEEP" };
    juce::TextButton compareButton { "A/B" };
    juce::TextButton resetButton { "Reset" };
    juce::TextButton saveButton { "Save" };
    juce::TextButton popOutButton { "^" };
    juce::TextButton designerButton { "Design" };
    juce::TextButton collapseButton { "v" };

    // 8 Macro rotary sliders + labels (Studio Macro mode)
    std::array<juce::Slider, kNumMacros> macroSliders;
    std::array<juce::Label, kNumMacros> macroLabels;

    // Basic mode controls (1 Waveform combo + 7 rotary sliders + 8 labels)
    juce::ComboBox basicWaveCombo;
    juce::Label basicWaveLabel;
    std::array<juce::Slider, kNumBasicParams> basicSliders;
    std::array<juce::Label, kNumBasicParams> basicLabels;

    // Deep mode controls (sub-tab pills + Drum Audition button + 10 reusable slots)
    std::array<juce::TextButton, kMaxDeepSubTabs> deepSubTabButtons;
    int visibleSubTabCount = 0;
    juce::TextButton drumAuditionButton { "AUD" };
    std::array<DeepSlotWidget, kMaxDeepSlots> deepSlots;
    int visibleDeepSlotCount = 0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ApolloSynthInspector)
};

} // namespace UI
