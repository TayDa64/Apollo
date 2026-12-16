/*
  ==============================================================================

    ProgressOverlay.h

    Resizable centered generation progress modal with:
    - Zero-extension completion contract (0 ms close unless user is actively
      hovering/interacting with the sponsor card)
    - FTC-compliant, dismissible bottom Sponsored card (sponsor_feed_v1)
    - IAB MRC >= 1000 ms viewability tracking & >= 30 s rotation floor
    - Click-through handoff to internal Studio Browser with minimize-to-status-bar
    - Optional isolated WebView2 creative surface (native integration disabled)

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#if JUCE_WEB_BROWSER
 #include <juce_gui_extra/juce_gui_extra.h>
#endif

#include "../Application/AppState.h"
#include "../Application/SponsorFeedTypes.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

//==============================================================================
/**
    Semi-transparent modal overlay showing generation progress and an optional,
    FTC-compliant, user-dismissible Sponsored card on Free tier.
*/
class ProgressOverlay  : public juce::Component,
                         private AppState::Listener,
                         private juce::Timer
{
public:
    //==============================================================================
    ProgressOverlay(AppState& state);
    ~ProgressOverlay() override;

    //==============================================================================
    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseMove(const juce::MouseEvent& event) override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;
    void mouseEnter(const juce::MouseEvent& event) override;
    void mouseExit(const juce::MouseEvent& event) override;
    bool keyPressed(const juce::KeyPress& key) override;

    //==============================================================================
    /** Listener for overlay events */
    class Listener
    {
    public:
        virtual ~Listener() = default;
        virtual void cancelRequested() = 0;

        virtual void sponsorClicked(const juce::String& url,
                                    const juce::String& slotId,
                                    const juce::String& sponsorName)
        {
            juce::ignoreUnused(url, slotId, sponsorName);
        }

        virtual void sponsorImpressionRecorded(const juce::String& slotId,
                                               const juce::String& sponsorName,
                                               const juce::String& beaconUrl)
        {
            juce::ignoreUnused(slotId, sponsorName, beaconUrl);
        }

        virtual void overlayMinimizedToStatusBar() {}
    };

    void addListener(Listener* listener);
    void removeListener(Listener* listener);

    //==============================================================================
    /** Show/hide and lifecycle controls */
    void show();
    void hide();
    bool isShowing() const { return isVisible(); }

    /**
        Strict zero-extension completion entry point (called synchronously by
        MainComponent when generation output is ready).
        - If NOT interacting with sponsor panel: closes immediately (0 ms).
        - If hovering/interacting with sponsor panel: enters HoverHeldComplete
          ("Song Ready!" + "View Generated Song" primary button) and auto-closes
          shortly after mouseExit.
    */
    void notifyGenerationReady();

    /** Minimize overlay to status bar without cancelling generation (e.g. ad click-through). */
    void minimizeToStatusBar();

    /** Restore overlay from minimized status bar state. */
    void expandFromStatusBar();
    bool isMinimizedToStatusBar() const noexcept { return minimizedToStatusBar; }

    /** Dismiss active sponsor slot for the current generation without cancelling. */
    void dismissSponsorSlot();

    /** Optional sandboxed WebView2 creative opt-in (defaults to false / native card). */
    void setAllowWebViewCreatives(bool allowed);
    bool isWebViewCreativesAllowed() const noexcept { return allowWebViewCreatives; }

    //==============================================================================
    // Headless test helpers (G22.1-A1..A4, G22.2)
    void setSponsorSlotsForTest(const std::vector<ApolloMonetization::SponsorSlot>& slots);
    void advanceSponsorClockMsForTest(int deltaMs);
    void setElapsedSecondsForTest(double elapsedSeconds);
    void setSponsorHoveredForTest(bool hovered);
    void clickSponsorDismissForTest();
    void clickNextSponsorForTest();
    void clickSponsorCtaForTest();
    int getDefaultHouseSponsorSlotCountForTest() const noexcept;

    bool isSponsorPanelVisible() const noexcept;
    bool isHoverHeldComplete() const noexcept;
    juce::String getActiveSponsorSlotId() const;
    juce::String getActiveSponsorDisclosureText() const;
    juce::String getDetailLabelTextForTest() const { return detailLabel.getText(); }
    juce::String getActiveStudioTipTextForTest() const;
    juce::Rectangle<int> getCardBoundsForTest() const noexcept;
    juce::Rectangle<int> getCancelButtonBoundsForTest() const noexcept;
    juce::Rectangle<int> getNextSponsorButtonBoundsForTest() const noexcept { return nextSponsorButton.getBounds(); }
    void resizeCardForTest(int newWidth, int newHeight);

private:
    //==============================================================================
    enum class OverlayState
    {
        Hidden = 0,
        Generating = 1,
        MinimizedToStatusBar = 2,
        HoverHeldComplete = 3,
        Error = 4
    };

    //==============================================================================
    // AppState::Listener
    void onGenerationStarted() override;
    void onGenerationProgress(const GenerationProgress& progress) override;
    void onGenerationCompleted(const juce::File& outputFile) override;
    void onGenerationError(const juce::String& error) override;
    void onConnectionStatusChanged(bool connected) override;

    // Timer for animation, IAB viewability & rotation cadence
    void timerCallback() override;

    //==============================================================================
    // Layout geometry helpers (single source of truth)
    juce::Rectangle<int> computeCardBounds() const noexcept;
    juce::Rectangle<int> computeTopProgressBounds(const juce::Rectangle<int>& cardBounds) const noexcept;
    juce::Rectangle<int> computeSponsorPanelBounds(const juce::Rectangle<int>& cardBounds) const noexcept;
    juce::Rectangle<int> computeResizeGripBounds(const juce::Rectangle<int>& cardBounds) const noexcept;

    // State & sponsor helpers
    void runOnMessageThread(std::function<void()> callback);
    void applyGenerationProgress(const GenerationProgress& progress);
    void closeImmediately();
    bool isUserInteractingWithSponsor() const noexcept;
    void updateSponsorHoverState(bool hovered);

    bool isSlotEligible(const ApolloMonetization::SponsorSlot& slot) const;
    bool fallbackToEligibleHouseSlots();
    void selectInitialEligibleSponsor();
    void rotateToNextEligibleSponsor();
    void advanceSponsorClockMs(int deltaMs);
    void triggerSponsorClick(const juce::String& overrideUrl = {});
    void syncSponsorUiComponents();
    void startAsyncSponsorFeedFetch(const juce::String& feedUrl);
    juce::String formatDetailWithElapsed(double totalElapsed) const;
    juce::String getCurrentStudioTipText() const;

    void updateOptionalSponsorWebView();
    void destroyOptionalSponsorWebView();

    //==============================================================================
    AppState& appState;
    juce::ListenerList<Listener> listeners;

    // Top generation block controls
    juce::Label titleLabel;
    juce::Label stepLabel;
    juce::Label detailLabel;
    juce::Label percentLabel;
    juce::TextButton cancelButton{ "Cancel" };

    // Bottom sponsor controls (native Studio Card)
    juce::TextButton nextSponsorButton{ ">" };
    juce::TextButton dismissSponsorButton{ "X" };
    juce::TextButton sponsorCtaButton{ "Explore ->" };

#if JUCE_WEB_BROWSER
    class SponsorWebView;
    std::unique_ptr<SponsorWebView> sponsorWebView;
    juce::String loadedWebViewSlotId;
#endif

    // Overlay & progress state
    OverlayState overlayState = OverlayState::Hidden;
    double currentProgress = 0.0;
    juce::String currentStep = "Initializing...";
    juce::String currentDetail;
    double lastProgressSeconds = 0.0;
    double startTimeSeconds = 0.0;

    // Animation
    float spinnerAngle = 0.0f;
    float fadeAlpha = 0.0f;
    bool fadingIn = false;
    bool fadingOut = false;
    bool dismissible = false;
    bool minimizedToStatusBar = false;
    uint64_t sessionSequence = 0;

    // Resizable card dimensions (expanded sponsor mode)
    int expandedCardWidth = 500;
    int expandedCardHeight = 460;
    bool draggingResizeGrip = false;
    juce::Point<int> resizeDragOrigin;
    int resizeStartWidth = 500;
    int resizeStartHeight = 460;

    // Sponsor feed, viewability & rotation state
    std::vector<ApolloMonetization::SponsorSlot> sponsorSlots;
    std::vector<ApolloMonetization::SponsorSlot> cachedRemoteSlots;
    bool hasCustomTestSlots = false;
    bool allowWebViewCreatives = false;
    bool sponsorDismissed = false;
    bool sponsorHovered = false;
    int activeSponsorIndex = -1;
    int nextGenerationSlotOffset = 0;

    int activeSponsorVisibleMs = 0;
    int activeSponsorRotationMs = 0;
    bool activeSponsorImpressionRecorded = false;

    // Compact-card rotating non-ad Apollo Studio Tip state
    int activeStudioTipIndex = 0;
    int studioTipElapsedMs = 0;

    // Hover-held completion exit grace timer
    bool hoverExitPending = false;
    int hoverExitElapsedMs = 0;

    // Monotonic timer tick tracking
    int64_t lastTimerTickMs = 0;

    // Cached ring rect computed during layout for synchronized painting
    juce::Rectangle<float> progressRingBounds;

    // Cancellation token for async sponsor feed fetch
    std::shared_ptr<std::atomic<uint64_t>> fetchToken;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ProgressOverlay)
};
