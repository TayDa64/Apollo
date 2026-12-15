/*
  ==============================================================================

    AudioStemInspector.h

    First-class Audio & Neural Stem Inspector component supporting both:
    - CompactDock (bottom dock slot in Arrange view: 124 px standard, 28 px
      collapsed, 196 px with Looplet drawer expanded)
    - FullEditor (full-canvas editor in Piano Roll tab when an audio or neural
      stem track is selected)

    Self-contained callback-driven API with lock-free live drag callbacks and
    single-step Undo commit callbacks. Pure ASCII source (MSVC-safe).

  ==============================================================================
*/

#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include "TrackDeviceStrip.h"

#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace UI
{

//==============================================================================
class AudioStemInspector : public juce::Component
{
public:
    enum class LayoutMode
    {
        CompactDock,
        FullEditor
    };

    static constexpr int kCompactHeight = 124;
    static constexpr int kCollapsedHeight = 28;
    static constexpr int kExpandedLoopletHeight = 196;

    struct BoundStemState
    {
        int projectTrackIndex = -1;
        int audioTrackId = -1;
        int primaryClipId = -1;
        juce::String trackName;
        juce::String clipFileName;
        bool isNeuralStem = false;
        float clipGainDb = 0.0f;
        float gainTrimDb = 0.0f;
        float hpfCutoffHz = 0.0f;
        float lpfCutoffHz = 20000.0f;
        float pan = 0.0f;
        bool muted = false;
        bool soloed = false;
        bool phaseInvert = false;
        float fadeInSec = 0.0f;
        float fadeOutSec = 0.0f;
        bool loopEnabled = false;
        float loopStartFrac = 0.0f;
        float loopEndFrac = 1.0f;
        bool reverse = false;
        float approxLufs = -120.0f;
        float peakDbfs = -120.0f;
        int fxCount = 0;
    };

    struct StemChopUiOptions
    {
        int modeIndex = 0; // 0=Equal16, 1=Transient, 2=BarQuarter, 3=BarHalf, 4=BarFull
        bool useLoopRegion = false;
        int muteGroup = 1;
        bool oneShot = true;
        bool bakeGainAndReverse = true;
        bool snapZeroCrossings = true;
    };

    AudioStemInspector();
    ~AudioStemInspector() override = default;

    //==========================================================================
    // Public Sync API
    //==========================================================================

    void bindToAudioTrack(const BoundStemState& state,
                          std::shared_ptr<const juce::AudioBuffer<float>> decodedAudio = nullptr,
                          double sampleRate = 44100.0);

    void setLayoutMode(LayoutMode mode);
    LayoutMode getLayoutMode() const noexcept { return layoutMode; }

    void setCollapsed(bool shouldCollapse);
    bool isCollapsed() const noexcept { return collapsed; }

    void setPoppedOut(bool shouldPopOut);
    bool isPoppedOut() const noexcept { return poppedOut; }

    void setFxCount(int count);
    int getFxCount() const noexcept { return boundState.fxCount; }

    void setLoopletExpanded(bool shouldExpand);
    bool isLoopletExpanded() const noexcept { return loopletExpanded; }

    void setAuditionActive(bool active);
    bool isAuditionActive() const noexcept { return auditionActive; }

    void setTransportLoopStemActive(bool active);
    bool isTransportLoopStemActive() const noexcept { return transportLoopStemActive; }

    bool isZeroCrossingSnapEnabled() const noexcept { return zeroCrossingSnapEnabled; }
    void setZeroCrossingSnapEnabled(bool enabled);

    void setChopPreviewSlices(const std::vector<std::pair<float, float>>& normalizedSlices, bool active);
    void clearChopPreviewSlices();
    int getChopPreviewSliceCount() const noexcept { return static_cast<int>(chopPreviewSlices.size()); }
    bool isChopPreviewActive() const noexcept { return chopPreviewActive; }

    void setLiveMeters(float peakL,
                       float peakR,
                       float rmsL,
                       float rmsR,
                       double playheadSec = -1.0,
                       double clipStartSec = 0.0,
                       double clipDurSec = 0.0);

    int getPreferredHeight() const noexcept;

    //==========================================================================
    // Callbacks (Lock-Free Live Drag + 1-Step Undo Commit)
    //==========================================================================

    std::function<void(int trackIdx, int clipId, float gainDb)> onClipGainLiveChanged;
    std::function<void(int trackIdx, int clipId, float gainDb)> onClipGainCommitted;
    std::function<void(int trackIdx, int clipId)> onAutoNormalizeClicked;

    std::function<void(int trackIdx, float trimDb)> onGainTrimLiveChanged;
    std::function<void(int trackIdx, float trimDb)> onGainTrimCommitted;

    std::function<void(int trackIdx, float hpfHz, float lpfHz)> onFilterCutoffsLiveChanged;
    std::function<void(int trackIdx, float hpfHz, float lpfHz)> onFilterCutoffsCommitted;

    std::function<void(int trackIdx, float pan)> onPanChanged;
    std::function<void(int trackIdx, bool muted)> onMuteToggled;
    std::function<void(int trackIdx, bool soloed)> onSoloToggled;
    std::function<void(int trackIdx, bool phaseInvert)> onPhaseInvertToggled;

    std::function<void(int trackIdx, int clipId, bool loopEnabled, float startFrac, float endFrac, bool reverse)> onLoopletChanged;

    std::function<void(int trackIdx)> onOpenFxChainClicked;
    std::function<void()> onOpenInArrangeClicked;
    std::function<void()> onCollapsedToggled;
    std::function<void(bool wantPopOut)> onPopOutToggled;
    std::function<void(int trackIndex, int clipId, bool wantAudition)> onAuditionToggled;
    std::function<void(int trackIdx, int clipId, bool shouldLoopStemRange)> onTransportLoopStemToggled;
    std::function<void(int trackIdx, int clipId)> onRefineStemRequested;

    std::function<void(int trackIdx, int clipId, const StemChopUiOptions& opts)> onChopToPadsRequested;
    std::function<void(int trackIdx, int clipId, const StemChopUiOptions& opts)> onOpenInChopEditorRequested;
    std::function<void(int trackIdx, int clipId, const StemChopUiOptions& opts)> onChopPreviewRequested;
    std::function<void(int sliceIndex)> onChopPreviewSliceClicked;

    //==========================================================================
    // Headless Test & Inspection Getters
    //==========================================================================

    int getBoundTrackIndex() const noexcept { return boundState.projectTrackIndex; }
    int getBoundClipId() const noexcept { return boundState.primaryClipId; }
    float getClipGainValue() const noexcept { return static_cast<float>(clipGainSlider.getValue()); }
    float getGainTrimValue() const noexcept { return static_cast<float>(gainTrimSlider.getValue()); }
    float getHpfCutoffValue() const noexcept { return currentEffectiveHpfHz(); }
    float getLpfCutoffValue() const noexcept { return currentEffectiveLpfHz(); }
    float getPanValue() const noexcept { return static_cast<float>(panSlider.getValue()); }
    bool isLoopEnabled() const noexcept { return loopToggleButton.getToggleState(); }
    bool isReverseEnabled() const noexcept { return reverseToggleButton.getToggleState(); }
    float getLoopStartFrac() const noexcept { return boundState.loopStartFrac; }
    float getLoopEndFrac() const noexcept { return boundState.loopEndFrac; }
    juce::String getBadgeText() const;
    juce::Rectangle<int> getWaveformBounds() const noexcept { return waveformBounds; }
    juce::Rectangle<int> getTransportLoopStemButtonBounds() const noexcept { return transportLoopStemButton.getBounds(); }
    juce::Rectangle<int> getRefineStemButtonBounds() const noexcept { return refineStemButton.getBounds(); }
    bool isRefineStemButtonVisible() const noexcept { return refineStemButton.isVisible(); }
    void clickNormalizeForTest();
    void clickPopOutButtonForTest();
    void clickAuditionButtonForTest();
    void clickTransportLoopStemForTest();
    void clickRefineStemForTest();
    bool isChopToPadsButtonEnabled() const noexcept { return chopToPadsButton.isEnabled(); }
    void triggerChopToPadsForTest(const StemChopUiOptions& opts);
    void clickChopPreviewSliceForTest(int sliceIndex);
    bool areControlsLaidOut() const noexcept;
    bool hasZeroOverlappingChildren() const noexcept;

    //==========================================================================
    // Component Overrides
    //==========================================================================

    void paint(juce::Graphics& g) override;
    void paintOverChildren(juce::Graphics& g) override;
    void resized() override;
    bool keyPressed(const juce::KeyPress& key) override;
    void mouseMove(const juce::MouseEvent& event) override;
    void mouseExit(const juce::MouseEvent& event) override;
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;

private:
    void rebuildWaveformCache(const juce::AudioBuffer<float>* buffer, double sampleRate);
    void configureRotarySlider(juce::Slider& slider,
                               double minVal,
                               double maxVal,
                               double interval,
                               double defaultVal,
                               juce::Colour accent,
                               const juce::String& tooltip);
    void configureCaptionLabel(juce::Label& label, const juce::String& text, const juce::String& tooltip);
    void configureValueLabel(juce::Label& label, const juce::String& text);
    void refreshDynamicLabels();
    void updateButtonStyles();
    void emitLoopletChanged();

    float currentEffectiveHpfHz() const noexcept;
    float currentEffectiveLpfHz() const noexcept;

    void paintHeader(juce::Graphics& g, juce::Rectangle<int> area) const;
    void paintWaveformCanvas(juce::Graphics& g, juce::Rectangle<int> area) const;
    void paintLiveMeters(juce::Graphics& g, juce::Rectangle<int> area) const;

    enum class LoopHandle
    {
        None = 0,
        Start,
        End
    };

    juce::Rectangle<int> getWaveformInnerBounds() const noexcept;
    LoopHandle hitTestLoopHandle(juce::Point<int> pos) const noexcept;
    int hitTestChopPreviewSlice(juce::Point<int> pos) const noexcept;
    float snapFracToZeroCrossing(float frac) const noexcept;
    double getEffectiveClipDurationSeconds() const noexcept;
    StemChopUiOptions buildDefaultChopOptions() const noexcept;
    void openQuickChopPopover();

    static juce::String formatDb(float db);
    static juce::String formatHz(float hz, bool isHpf);
    static juce::String formatPan(float pan);
    static juce::String formatTimecodeMs(double seconds);

    BoundStemState boundState;
    LayoutMode layoutMode = LayoutMode::CompactDock;
    bool collapsed = false;
    bool poppedOut = false;
    bool loopletExpanded = false;
    bool auditionActive = false;
    bool transportLoopStemActive = false;
    bool isUpdatingControls = false;

    // Cached downsampled stereo waveform peak envelope (0..1 per bin)
    static constexpr int kWaveformBins = 256;
    std::shared_ptr<const juce::AudioBuffer<float>> decodedBuffer;
    std::vector<float> wavePeaksL;
    std::vector<float> wavePeaksR;
    double cachedSampleRate = 44100.0;
    double cachedAudioDurationSec = 0.0;

    // Precision zero-pop loop handle drag & zero-crossing snap state
    bool zeroCrossingSnapEnabled = true;
    LoopHandle hoveredLoopHandle = LoopHandle::None;
    LoopHandle draggedLoopHandle = LoopHandle::None;
    int loopDragLastMouseX = 0;
    float loopDragAccumFrac = 0.0f;

    // Visual 1..16 chop preview overlay state
    std::vector<std::pair<float, float>> chopPreviewSlices;
    bool chopPreviewActive = false;
    int hoveredChopSliceIndex = -1;
    StemChopUiOptions lastChopOptions;

    // Live metering and playhead state
    float livePeakL = 0.0f;
    float livePeakR = 0.0f;
    float liveRmsL = 0.0f;
    float liveRmsR = 0.0f;
    double livePlayheadSec = -1.0;
    double liveClipStartSec = 0.0;
    double liveClipDurSec = 0.0;

    // Drag gesture tracking (1 drag = 1 Undo commit)
    bool clipGainDragging = false;
    bool gainTrimDragging = false;
    bool hpfDragging = false;
    bool lpfDragging = false;

    // Cached paint bounds
    juce::Rectangle<int> headerBounds;
    juce::Rectangle<int> badgeBounds;
    juce::Rectangle<int> titleBounds;
    juce::Rectangle<int> loudnessReadoutBounds;
    juce::Rectangle<int> waveformBounds;
    juce::Rectangle<int> meterBounds;
    juce::Rectangle<int> loopletBarBounds;

    // Header buttons
    juce::TextButton auditionButton { "> Aud" };
    juce::TextButton transportLoopStemButton { "Loop Stem" };
    juce::TextButton refineStemButton { "Refine" };
    juce::TextButton muteButton { "M" };
    juce::TextButton soloButton { "S" };
    juce::TextButton phaseButton;
    juce::TextButton fxButton { "FX (0)" };
    juce::TextButton loopletDrawerButton { "LOOP" };
    juce::TextButton chopToPadsButton { "-> 16 Pads" };
    juce::TextButton arrangeButton { "Arrange" };
    juce::TextButton popOutButton { "^" };
    juce::TextButton collapseButton { "v" };

    // Primary audio stem DSP controls
    juce::Slider clipGainSlider;
    juce::Label clipGainCaption;
    juce::Label clipGainValueLabel;
    juce::TextButton normalizeButton { "NORM -16" };

    juce::Slider gainTrimSlider;
    juce::Label gainTrimCaption;
    juce::Label gainTrimValueLabel;

    juce::Slider hpfSlider;
    juce::Label hpfCaption;
    juce::Label hpfValueLabel;

    juce::Slider lpfSlider;
    juce::Label lpfCaption;
    juce::Label lpfValueLabel;

    juce::Slider panSlider;
    juce::Label panCaption;
    juce::Label panValueLabel;

    // Collapsible Looplet controls
    juce::TextButton loopToggleButton { "LOOP" };
    juce::TextButton reverseToggleButton { "REV" };
    juce::TextButton zeroSnapToggleButton { "Z-Snap" };
    juce::Label loopStartCaption;
    juce::Slider loopStartSlider;
    juce::Label loopEndCaption;
    juce::Slider loopEndSlider;
    juce::Label fadeInfoLabel;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AudioStemInspector)
};

//==============================================================================
/**
    Composite content component for the floating Stem Studio pop-out window:
    - Top Area (Main Focus): hosts a non-owning AudioStemInspector in
      LayoutMode::FullEditor filling all remaining height above the FX drawer.
    - Bottom Attached Optional Collapsible FX Drawer: starts collapsed by
      default (28 px summary bar showing FX signal flow, quick '+ FX', and
      'Full FX Rack'), expanding to 136 px to show a live inline TrackDeviceStrip.
*/
class StemStudioPopOutContent : public juce::Component
{
public:
    static constexpr int kDefaultWidth = 860;
    static constexpr int kDefaultHeight = 440;
    static constexpr int kMinWidth = 640;
    static constexpr int kMinHeight = 320;
    static constexpr int kFxDrawerCollapsedHeight = 28;
    static constexpr int kFxDrawerExpandedHeight = 136;

    explicit StemStudioPopOutContent(AudioStemInspector* inspectorToHost);
    ~StemStudioPopOutContent() override;

    //==========================================================================
    // Public API
    //==========================================================================

    void setFxChain(const juce::String& busKey, const FXChainData& chain);
    void setTargetInfo(const juce::String& busKey, const juce::String& trackName);

    void setFxDrawerExpanded(bool expanded);
    bool isFxDrawerExpanded() const noexcept { return fxDrawerExpanded; }

    /** Safely detach the non-owning hosted AudioStemInspector before window close. */
    void detachHostedInspector();

    UI::TrackDeviceStrip& getAttachedFxStrip() noexcept { return attachedFxStrip; }
    const UI::TrackDeviceStrip& getAttachedFxStrip() const noexcept { return attachedFxStrip; }

    // Headless inspection helpers
    juce::String getDrawerSummaryText() const;
    juce::Rectangle<int> getHostedInspectorBounds() const noexcept;
    juce::Rectangle<int> getFxDrawerBounds() const noexcept { return fxDrawerBounds; }
    bool hasZeroOverlappingChildren() const noexcept;

    //==========================================================================
    // Forwarded Callbacks
    //==========================================================================

    std::function<void(const juce::String& busKey, const FXChainData& chain)> onFxChainChanged;
    std::function<void(const juce::String& busKey,
                       const juce::String& slotId,
                       const juce::String& paramKey,
                       float value)> onFxParamLiveChanged;
    std::function<void(const juce::String& busKey)> onOpenFullFxDrawerRequested;
    std::function<void(bool expanded)> onFxDrawerToggled;

    //==========================================================================
    // Component Overrides
    //==========================================================================

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseUp(const juce::MouseEvent& event) override;

private:
    void refreshDrawerHeader();

    AudioStemInspector* hostedInspector = nullptr;
    UI::TrackDeviceStrip attachedFxStrip;

    bool fxDrawerExpanded = false;
    juce::String currentBusKey = "track_0";
    juce::String currentTrackName = "Audio Track";
    FXChainData cachedChain;

    juce::Rectangle<int> fxDrawerBounds;
    juce::Rectangle<int> fxDrawerHeaderBounds;
    juce::Rectangle<int> fxDrawerBodyBounds;
    juce::Rectangle<int> drawerSummaryBounds;

    juce::TextButton drawerToggleButton { ">" };
    juce::TextButton quickAddFxButton { "+ FX" };
    juce::TextButton fullFxRackButton { "Full FX Rack" };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(StemStudioPopOutContent)
};

} // namespace UI
