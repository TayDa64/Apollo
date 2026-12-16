/*
  ==============================================================================

    StudioBrowserComponent.h

    Slice 3 Lazy Edge WebView2 Studio Browser & unkernel Sandbox Host UI.

    Key guarantees:
    - Strictly lazy-initialized: ZERO WebView2 instances allocated on construction.
      Web instance is created only on activateBrowser(); Sandbox instance is created
      only when switching to the Sandbox sub-tab while activated.
    - Two strictly isolated WebView2 instances with separate user-data directories:
      * Web sub-tab (Apollo/WebView2/Web): native integration DISABLED, studio
        bookmarks, URL normalization with unsafe-scheme blocking, Back/Forward/Reload,
        and SPA URL tracking (YouTube search/video navigation updates address bar
        and Attach URL automatically).
      * Sandbox sub-tab (Apollo/WebView2/Sandbox): COOP/COEP isolated origin,
        native JS<->C++ event bridge (sandbox_ready, sandbox_ping -> apollo_sandbox_reply
        pong + onHostReply, ask_agent, midi_handoff, audio_handoff), plus automatic
        1-shot reload / ExecuteScript fallback bridge to eliminate JUCE 8.0.11
        AddScriptToExecuteOnDocumentCreated vs Navigate races on loopback COOP/COEP.
    - Clean Win32/WebView2 peer reparenting (prepareForPeerReparent /
      reattachWebViewsForNewPeer with pendingReattachOnShow deferral when docked
      while hidden) for 1-click Pop Out / Dock with zero orphaned HWNDs.
    - 4 Studio DAW Bridges: Send to Sampler, Analyze Ref, Attach URL, Ask Agent.
    - Compiles headlessly when JUCE_WEB_BROWSER == 0 (for unit tests) while keeping
      all URL validation, SPA sync, peer reparent deferral, info parsing, and
      bridges testable.

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#if JUCE_WEB_BROWSER
 #include <juce_gui_extra/juce_gui_extra.h>
#endif

#include <array>
#include <functional>
#include <memory>
#include <vector>

//==============================================================================
class StudioBrowserComponent : public juce::Component,
                               private juce::Timer
{
public:
    enum class SubTab
    {
        Web = 0,
        Sandbox = 1
    };

    struct Bookmark
    {
        juce::String label;
        juce::String url;
    };

    struct BrowserTab
    {
        juce::String title;
        juce::String url;
    };

    static constexpr int kMaxBrowserTabs = 8;

    struct SamplerCaptureSelection
    {
        juce::String url;
        double startSeconds = 0.0;
        double durationSeconds = 30.0;
        bool hasExplicitStart = false;
        bool hasExplicitDuration = false;
        double videoDurationSeconds = 0.0;
    };

    struct BrowserHostInfo
    {
        int schemaVersion = 1;
        juce::String docsUrl;
        juce::String sandboxUrl;
        juce::String sandboxOrigin;
        juce::String sandboxDir;
        bool unkernelInstalled = false;
        bool coopCoepEnabled = false;
        std::vector<Bookmark> bookmarks;
    };

    StudioBrowserComponent();
    ~StudioBrowserComponent() override;

    //==========================================================================
    // Lazy lifecycle & sub-tab control
    void activateBrowser();
    bool isActivated() const noexcept { return browserActivated; }

    /** Strictly false until activateBrowser() lazily creates the Web instance. */
    bool isWebInstanceCreated() const noexcept { return webInstanceCreated; }

    /** Strictly false until user switches to Sandbox sub-tab while activated. */
    bool isSandboxInstanceCreated() const noexcept { return sandboxInstanceCreated; }

    /** True when compiled with Windows Edge Chromium WebView2 support (and runtime available). */
    bool isUsingWebView2Backend() const noexcept;

    void setSubTab(SubTab tab);
    SubTab getSubTab() const noexcept { return activeSubTab; }

    //==========================================================================
    // Clean Win32/WebView2 top-level peer reparenting (Pop Out <-> Dock)
    /** Preserve all URL/tab/bridge state and tear down live WebView2 HWNDs before moving peer. */
    void prepareForPeerReparent();

    /** Recreate active WebView2 on the new top-level peer (or defer via pendingReattachOnShow if hidden). */
    void reattachWebViewsForNewPeer();

    /** True when peer reparenting deferred WebView2 recreation until the component becomes visible. */
    bool isPendingReattachOnShow() const noexcept { return pendingReattachOnShow; }

    //==========================================================================
    // Navigation & URL validation
    /** Normalize user input to an http/https URL; sets isSafeOut=false on blocked schemes. */
    static juce::String normalizeUrl(const juce::String& rawInput, bool& isSafeOut);

    /** Extract normalized lowercase "scheme://host[:port]" origin, or empty string if invalid. */
    static juce::String extractOrigin(const juce::String& url);

    /** Navigate the Web sub-tab (returns false if URL is blocked/invalid). */
    bool navigateToUrl(const juce::String& rawInput);

    //==========================================================================
    // Slice 22.1: Lightweight multi-tab helper (shares single lazy WebView2)
    /** Open URL in a new browser tab (or activate existing tab if URL already open).
        Validates http/https strictly via normalizeUrl(); returns false on unsafe/invalid URLs. */
    bool openUrlInNewTab(const juce::String& url, const juce::String& title = {});

    int getTabCount() const noexcept { return static_cast<int>(tabs.size()); }
    int getActiveTabIndex() const noexcept { return activeTabIndex; }
    juce::String getActiveTabUrl() const;
    juce::String getActiveTabTitle() const;
    juce::String getTabTitle(int index) const;
    juce::String getTabUrl(int index) const;
    bool isTabStripVisible() const noexcept;
    void selectTab(int index);
    void closeTab(int index);

    /** Sync a live URL observed from SPA navigation (e.g. YouTube history.pushState). */
    bool syncLiveWebUrlFromBrowser(const juce::String& liveUrl);

    void goBack();
    void goForward();
    void reloadCurrentView();

    juce::String getCurrentUrl() const;
    juce::String getCurrentWebUrl() const { return currentWebUrl; }
    juce::String getCurrentSandboxUrl() const { return currentSandboxUrl; }
    juce::String getAddressBarText() const { return addressBar.getText(); }
    juce::String getSandboxSubTabLabel() const { return sandboxSubTabButton.getButtonText(); }
    int getSandboxSubTabButtonWidth() const noexcept { return sandboxSubTabButton.getWidth(); }
    int getChromeHeight() const { return computeChromeHeightForWidth(getWidth()); }
    bool areWebNavigationControlsVisible() const noexcept;
    bool areWebDawBridgeButtonsVisible() const noexcept;
    bool areSamplerMarkButtonsVisible() const noexcept;
    juce::Rectangle<int> getContentViewportBounds() const;
    juce::String getWebUserDataPath() const { return webUserDataDir.getFullPathName(); }
    juce::String getSandboxUserDataPath() const { return sandboxUserDataDir.getFullPathName(); }

    //==========================================================================
    // Slice 18C: Live Media Probe, In/Out Section Pickers & Headless Test Helpers
    /** Resolve active URL + Start/Duration section from In/Out marks, live <video>, or URL ?t=. */
    SamplerCaptureSelection resolveCurrentSamplerSelection() const;

    /** Inject a simulated JS media probe JSON payload ({href, hasVideo, currentTime, duration, paused}). */
    void injectMediaProbeJsonForTest(const juce::String& jsonText);

    /** Headless test triggers for In / Out / Send to Sampler actions. */
    void triggerMarkInForTest();
    void triggerMarkOutForTest();
    void triggerSendToSamplerForTest();

    bool hasMarkedInPoint() const noexcept { return hasMarkedIn; }
    bool hasMarkedOutPoint() const noexcept { return hasMarkedOut; }
    double getMarkedInSeconds() const noexcept { return markedInSeconds; }
    double getMarkedOutSeconds() const noexcept { return markedOutSeconds; }
    juce::String getMarkInButtonText() const { return markInButton.getButtonText(); }
    juce::String getMarkOutButtonText() const { return markOutButton.getButtonText(); }

    //==========================================================================
    // Backend /agent/browser/info_response integration
    bool updateBrowserInfoFromJson(const juce::String& json);
    const BrowserHostInfo& getBrowserHostInfo() const noexcept { return hostInfo; }
    const std::vector<Bookmark>& getBookmarks() const noexcept { return bookmarks; }

    //==========================================================================
    // Pop-out & Studio DAW Bridges
    void setPoppedOutState(bool poppedOut);
    bool isPoppedOut() const noexcept { return poppedOutState; }

    void setAttachUrlEnabled(bool enabled);
    bool isAttachUrlEnabled() const noexcept { return attachUrlEnabled; }

    /** Handle a native JS->C++ event from the isolated Sandbox origin (also callable in tests). */
    void handleSandboxBridgeEvent(const juce::String& eventId, const juce::var& payload);
    bool isSandboxBridgeReady() const noexcept { return sandboxBridgeReady; }
    bool isSandboxCrossOriginIsolated() const noexcept { return sandboxCrossOriginIsolated; }
    int getSandboxPingCount() const noexcept { return sandboxPingCount; }
    juce::var getLastSandboxReply() const { return lastSandboxReply; }
    juce::String getSandboxStatusText() const { return sandboxStatusLabel.getText(); }
    juce::String getLastErrorMessage() const { return lastErrorMessage; }

    //==========================================================================
    // Slice 3.5: Validated Sandbox Handoff, Host Commands & Audio Recording Guardrail
    /**
     * Strictly validate a sandbox handoff file path inside `<sandboxDir>/handoff`.
     * Enforces canonical containment, rejects empty paths / `..` traversal / escaping symlinks,
     * validates extension (`.mid`/`.midi` for `midi`, `.wav` for `audio`), and verifies magic bytes
     * (`MThd` for MIDI, `RIFF....WAVE` for WAV). Returns resolved File on success, empty File on reject.
     */
    static juce::File validateSandboxHandoffFile(const juce::File& sandboxDir,
                                                 const juce::String& rawPath,
                                                 const juce::String& expectedKind,
                                                 juce::String* errorOut = nullptr);

    /** Validate a handoff path against the configured `hostInfo.sandboxDir`. */
    juce::File validateSandboxHandoffFile(const juce::String& rawPath,
                                          const juce::String& expectedKind,
                                          juce::String* errorOut = nullptr) const;

    /**
     * Send a C++->JS host command to the isolated Sandbox view with a monotonic nonce.
     * Delivered via BOTH `emitEventIfBrowserIsVisible("apollo_sandbox_command", ...)`
     * and `evaluateJavascript("window.ApolloSandboxBridge && window.ApolloSandboxBridge.onHostCommand(...)")`.
     */
    void sendSandboxCommand(const juce::String& command, const juce::var& extraPayload = {});

    /** Real-time audio recording guardrail: pause Wasm VM immediately during recording (0% CPU contention). */
    void pauseSandboxForAudioRecording(bool recording);
    bool isSandboxPausedForAudioRecording() const noexcept { return pausedForAudioRecording; }

    /**
     * Route a validated `sandbox_exec` script to the isolated Sandbox sub-tab.
     * Activates browser if needed, queues if sandbox is still booting or paused for recording,
     * and flushes automatically once `sandbox_ready` fires (and recording is inactive).
     */
    bool runSandboxScript(const juce::String& title, const juce::String& script, int timeoutSeconds = 15);
    void stopSandboxExecution();
    void resetSandbox();

    bool hasPendingSandboxScript() const noexcept { return pendingSandboxScript.valid; }
    juce::String getPendingSandboxScriptTitle() const { return pendingSandboxScript.title; }
    juce::var getLastSandboxCommand() const { return lastSandboxCommand; }
    int getSandboxCommandDispatchCount() const noexcept { return sandboxCommandDispatchCount; }
    juce::File getLastValidatedHandoffFile() const { return lastValidatedHandoffFile; }

    // Callbacks wired by VisualizationPanel / MainComponent
    std::function<void()> onPopOutRequested;
    std::function<void(const juce::String& url)> onSendToSamplerRequested;
    std::function<void(const SamplerCaptureSelection& selection)> onSendSelectionToSamplerRequested;
    std::function<void(const juce::String& url)> onAnalyzeUrlRequested;
    std::function<void(bool attached, const juce::String& url)> onAttachUrlChanged;
    std::function<void(const juce::String& url, const juce::String& note)> onAskAgentRequested;
    std::function<void(const juce::String& eventType, const juce::var& payload)> onSandboxHandoff;
    std::function<void(const juce::File& midiFile)> onSandboxMidiHandoff;
    std::function<void(const juce::File& audioFile)> onSandboxAudioHandoff;
    std::function<void(const juce::String& message, bool isError)> onStatusMessage;

    //==========================================================================
    void paint(juce::Graphics& g) override;
    void resized() override;
    void visibilityChanged() override;
    void parentHierarchyChanged() override;
    void mouseDown(const juce::MouseEvent& event) override;

private:
    class IsolatedWebView;

    struct LiveMediaSnapshot
    {
        juce::String href;
        bool hasVideo = false;
        double currentTime = 0.0;
        double duration = 0.0;
        bool paused = true;
    };

    void timerCallback() override;
    void updateActivePollTimer();
    void applyMediaProbeJson(const juce::String& jsonText);
    void probeMediaThenRun(std::function<void()> action);
    void performMarkIn(bool clearMark);
    void performMarkOut(bool clearMark);
    void performSendToSampler();
    void clearSamplerInOutMarks(bool relayout = true);
    void updateSamplerMarkButtonAppearance(bool relayout = true);
    double getActiveMediaTimestampOrUrlStart() const;
    void handleSandboxPageFinished(const juce::String& url);
    void installSandboxEvalBridge();
    void setupDefaultBookmarks();
    void rebuildBookmarkButtons();
    static juce::String deriveTabTitle(const juce::String& normalizedUrl, const juce::String& explicitTitle = {});
    void syncActiveTabUrl(const juce::String& normalizedUrl, bool updateTitleOnHostChange);
    void updateTabStripAppearance();
    void ensureWebInstanceCreated();
    void ensureSandboxInstanceCreated();
    void updateSubTabAppearance();
    void updateAttachButtonAppearance();
    void updateSandboxStatusBanner();
    void flushPendingSandboxScript();
    void notifyAttachedUrlIfEnabled();
    void handleAddressBarReturn();
    int computeChromeHeightForWidth(int width) const;

    struct PendingSandboxScript
    {
        bool valid = false;
        juce::String title;
        juce::String script;
        int timeoutSeconds = 15;
    };

    //==========================================================================
    BrowserHostInfo hostInfo;
    std::vector<Bookmark> bookmarks;

    juce::File webUserDataDir;
    juce::File sandboxUserDataDir;

    SubTab activeSubTab = SubTab::Web;
    bool browserActivated = false;
    bool webInstanceCreated = false;
    bool sandboxInstanceCreated = false;
    bool pendingReattachOnShow = false;
    bool poppedOutState = false;
    bool attachUrlEnabled = true;
    bool spaPollInFlight = false;
    bool sandboxDrainInFlight = false;
    bool sandboxReloadedForBridge = false;
    bool sandboxUsingEvalBridge = false;

    bool sandboxBridgeReady = false;
    bool sandboxCrossOriginIsolated = false;
    bool sandboxSharedArrayBuffer = false;
    bool sandboxJspiSupported = false;
    bool pausedForAudioRecording = false;
    int sandboxPingCount = 0;
    int sandboxCommandNonceCounter = 0;
    int sandboxCommandDispatchCount = 0;
    juce::var lastSandboxReply;
    juce::var lastSandboxCommand;
    juce::File lastValidatedHandoffFile;
    PendingSandboxScript pendingSandboxScript;

    juce::String currentWebUrl { "https://www.youtube.com" };
    juce::String currentSandboxUrl;
    juce::String lastErrorMessage;

    // Slice 22.1: Lightweight multi-tab model (1 default tab; strip hidden when tabs.size() <= 1)
    std::vector<BrowserTab> tabs;
    int activeTabIndex = 0;

    // Live <video>/<audio> probe snapshot & In/Out section pickers (Web sub-tab)
    LiveMediaSnapshot lastMediaSnapshot;
    juce::String lastCanonicalVideoKey;
    bool hasMarkedIn = false;
    bool hasMarkedOut = false;
    double markedInSeconds = 0.0;
    double markedOutSeconds = 0.0;

    // Top tab strip (hidden unless Web sub-tab has > 1 tab)
    std::array<juce::TextButton, kMaxBrowserTabs> tabTitleButtons;
    std::array<juce::TextButton, kMaxBrowserTabs> tabCloseButtons;

    // Top bar: sub-tabs + nav + address bar + pop-out
    juce::TextButton webSubTabButton { "Web" };
    juce::TextButton sandboxSubTabButton { "Sandbox" };
    juce::TextButton backButton { "<" };
    juce::TextButton forwardButton { ">" };
    juce::TextButton reloadButton { "R" };
    juce::TextEditor addressBar;
    juce::TextButton goButton { "Go" };
    juce::TextButton popOutButton { "Pop Out" };

    // Second row (or wrapped 2nd+3rd rows when narrow): bookmarks / status + In/Out + 4 DAW bridges
    juce::OwnedArray<juce::TextButton> bookmarkButtons;
    juce::Label sandboxStatusLabel;
    juce::TextButton markInButton { "In" };
    juce::TextButton markOutButton { "Out" };
    juce::TextButton sendToSamplerButton { "Send to Sampler" };
    juce::TextButton analyzeRefButton { "Analyze Ref" };
    juce::TextButton attachUrlButton { "Attach URL" };
    juce::TextButton askAgentButton { "Ask Agent" };

    // Lazy placeholder shown before activation, during peer re-attach, or in headless tests
    juce::Label placeholderLabel;

#if JUCE_WEB_BROWSER
    std::unique_ptr<IsolatedWebView> webView;
    std::unique_ptr<IsolatedWebView> sandboxView;
#endif

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(StudioBrowserComponent)
};
