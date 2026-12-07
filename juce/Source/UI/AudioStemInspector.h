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

#include <functional>
#include <memory>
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

    void setLoopletExpanded(bool shouldExpand);
    bool isLoopletExpanded() const noexcept { return loopletExpanded; }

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
    juce::String getBadgeText() const;
    juce::Rectangle<int> getWaveformBounds() const noexcept { return waveformBounds; }
    void clickNormalizeForTest();
    bool areControlsLaidOut() const noexcept;

    //==========================================================================
    // Component Overrides
    //==========================================================================

    void paint(juce::Graphics& g) override;
    void resized() override;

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

    static juce::String formatDb(float db);
    static juce::String formatHz(float hz, bool isHpf);
    static juce::String formatPan(float pan);

    BoundStemState boundState;
    LayoutMode layoutMode = LayoutMode::CompactDock;
    bool collapsed = false;
    bool loopletExpanded = false;
    bool isUpdatingControls = false;

    // Cached downsampled stereo waveform peak envelope (0..1 per bin)
    static constexpr int kWaveformBins = 256;
    std::vector<float> wavePeaksL;
    std::vector<float> wavePeaksR;
    double cachedSampleRate = 44100.0;
    double cachedAudioDurationSec = 0.0;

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
    juce::TextButton muteButton { "M" };
    juce::TextButton soloButton { "S" };
    juce::TextButton phaseButton;
    juce::TextButton fxButton { "FX (0)" };
    juce::TextButton loopletDrawerButton { "LOOP" };
    juce::TextButton arrangeButton { "Arrange" };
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
    juce::Label loopStartCaption;
    juce::Slider loopStartSlider;
    juce::Label loopEndCaption;
    juce::Slider loopEndSlider;
    juce::Label fadeInfoLabel;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AudioStemInspector)
};

} // namespace UI
