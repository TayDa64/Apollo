/*
  ==============================================================================

    TrackDeviceStrip.h

    Ableton Live 13-inspired horizontal signal-flow rack docked at the bottom
    of VisualizationPanel:
    - Header row (26 px): collapse toggle, target badge & name, collapsed
      signal-flow mini-pills, Track/Bus pivot selector, and FX Rack button
    - Slot 0 container: non-owning host for Synth / Audio Stem inspector (or
      compact built-in Bus Card when targeting Master/Drums/Bass/Melodic)
    - Inline horizontal FX rack viewport with compact (76x90) & in-place
      expanded (210x90) FX cards, micro-rotary knobs, ST/M/S routing, ON/BYP,
      inline Delta/Solo toggles, and contextual '+' categorized insert menu

    Pure ASCII source (MSVC-safe).

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "FXChainPanel.h"

#include <functional>
#include <memory>
#include <vector>

namespace UI
{

//==============================================================================
class TrackDeviceStrip : public juce::Component
{
public:
    static constexpr int kStandardHeight    = 124;
    static constexpr int kCollapsedHeight   = 28;
    static constexpr int kDeepMaxHeight     = 186;
    static constexpr int kHeaderHeight      = 26;
    static constexpr int kCompactCardWidth  = 76;
    static constexpr int kExpandedCardWidth = 210;
    static constexpr int kCardHeight        = 90;
    static constexpr int kInsertButtonWidth = 32;

    TrackDeviceStrip();
    ~TrackDeviceStrip() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

    //==========================================================================
    // Slot 0 & Target Binding API
    //==========================================================================

    /** Attach a non-owning Slot 0 inspector component (e.g. Synth or Stem inspector). */
    void setSlotZeroComponent(juce::Component* comp,
                              const juce::String& badge,
                              juce::Colour accent);

    /** Update active track target metadata shown in the header and Slot 0 badge. */
    void setTargetInfo(const juce::String& trackBusKey,
                       const juce::String& targetName,
                       const juce::String& badge,
                       juce::Colour accent);

    /** Sync inline FX rack from canonical FXChainData without firing change callbacks. */
    void setFxChain(const juce::String& busKey, const FXChainData& chain);

    const FXChainData& getFxChain() const noexcept { return currentChain; }
    const juce::String& getActiveBusKey() const noexcept { return activeBusKey; }

    void setDeepMode(bool shouldUseDeepHeight);
    bool isDeepMode() const noexcept { return deepMode; }

    /** When true, hides the redundant CompactBusCard for track targets when no Slot 0
        component is docked (so inline FX cards + '+' start cleanly at the left edge),
        while still showing CompactBusCard when pivoted to Master/Drums/Bass/Melodic. */
    void setExternalInspectorDocked(bool externalDocked);
    bool isExternalInspectorDocked() const noexcept { return externalInspectorDocked; }

    /** Show or hide the built-in 26 px header bar (default true; hidden inside
        StemStudioPopOutContent's collapsible FX drawer which supplies its own header). */
    void setHeaderVisible(bool visible);
    bool isHeaderVisible() const noexcept { return headerVisible; }

    /** Open the contextual categorized FX + presets insert menu anchored to targetComponent
        (defaults to the inline '+' button). */
    void showInsertMenu(juce::Component* targetComponent = nullptr);

    //==========================================================================
    // Callbacks
    //==========================================================================

    std::function<void(const juce::String& busKey, const FXChainData& chain)> onFxChainChanged;
    std::function<void(const juce::String& busKey,
                       const juce::String& slotId,
                       const juce::String& paramKey,
                       float value)> onFxParamLiveChanged;
    std::function<void(const juce::String& busKey)> onTargetBusSelected;
    std::function<void(const juce::String& busKey)> onOpenFullFxDrawerRequested;
    std::function<void()> onPreferredHeightChanged;

    //==========================================================================
    // Headless Inspection & Automated Test Helpers
    //==========================================================================

    int getPreferredHeight() const noexcept;
    void setCollapsed(bool shouldCollapse);
    bool isCollapsed() const noexcept { return collapsed; }

    int getInlineFxSlotCount() const noexcept { return currentChain.size(); }
    int getSelectedFxSlotIndex() const noexcept { return selectedSlotIndex; }

    void insertFxForTest(const juce::String& type);
    void selectFxSlotForTest(int index);
    bool toggleFxBypassForTest(int index);
    bool setFxParameterForTest(int index,
                               const juce::String& paramKey,
                               float value,
                               bool liveOnly = false);

    bool hasZeroOverlappingChildren() const noexcept;
    bool allControlsHaveTooltips() const noexcept;

private:
    class InlineFxCard;
    class CompactBusCard;
    class FxRackCanvas;

    bool isBusTargetKey(const juce::String& key) const noexcept;
    bool shouldHideSlotZeroArea() const noexcept;
    juce::String displayNameForActiveTarget() const;
    juce::String badgeForActiveTarget() const;
    juce::Colour accentForActiveTarget() const;

    void syncBusPivotCombo();
    void updateSlotZeroVisibility();
    void rebuildFxCards();
    void scheduleRebuildFxCards();
    bool isAnyCardDragging() const noexcept;
    void layoutFxRackContent();
    void applyPresetToActiveBus(const juce::String& presetId);
    void emitChainChanged();
    void emitParamLiveChanged(const juce::String& slotId,
                              const juce::String& paramKey,
                              float value);

    // State
    bool collapsed = false;
    bool deepMode = false;
    bool externalInspectorDocked = false;
    bool headerVisible = true;
    bool updatingControls = false;
    bool pendingCardRebuild = false;
    bool deferredRebuildRequested = false;
    int activeChildCallbackDepth = 0;

    juce::String trackTargetBusKey = "track_0";
    juce::String trackTargetName   = "Track 1";
    juce::String activeBusKey      = "track_0";

    juce::Component* slotZeroComponent = nullptr;
    juce::String slotZeroBadge = "SYNTH";
    juce::Colour slotZeroAccent { 0xFFFFB74D };

    FXChainData currentChain;
    int selectedSlotIndex = -1;

    // Header Controls
    juce::TextButton collapseButton { "v" };
    juce::ComboBox busPivotCombo;
    juce::TextButton openFxDrawerButton { "FX Rack" };

    // Slot 0 Host & Built-in Bus Card
    juce::Component slotZeroHost;
    std::unique_ptr<CompactBusCard> compactBusCard;

    // Inline FX Viewport & Cards
    juce::Viewport fxViewport;
    std::unique_ptr<FxRackCanvas> fxRackCanvas;
    juce::OwnedArray<InlineFxCard> fxCards;
    juce::TextButton addFxButton { "+" };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TrackDeviceStrip)
};

} // namespace UI
