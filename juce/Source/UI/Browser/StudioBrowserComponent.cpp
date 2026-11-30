/*
  ==============================================================================

    StudioBrowserComponent.cpp

    Implementation of Slice 3 Lazy Edge WebView2 Studio Browser & unkernel
    Sandbox Host UI.

  ==============================================================================
*/

#include "StudioBrowserComponent.h"
#include "../Theme/ColourScheme.h"
#include "../Theme/LayoutConstants.h"
#include <cmath>

namespace
{
constexpr int kRow1Height = 32;
constexpr int kRow2Height = 30;
constexpr int kRow3Height = 30;
constexpr int kSpaUrlPollIntervalMs = 600;
constexpr int kSandboxBridgeDrainIntervalMs = 150;

bool isAsciiAlpha(juce::juce_wchar c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool isAsciiDigit(juce::juce_wchar c)
{
    return c >= '0' && c <= '9';
}

bool isValidIpv4Literal(const juce::String& host)
{
    auto parts = juce::StringArray::fromTokens(host, ".", "");
    if (parts.size() != 4)
        return false;
    for (const auto& p : parts)
    {
        if (p.isEmpty() || p.length() > 3)
            return false;
        for (int i = 0; i < p.length(); ++i)
        {
            if (!isAsciiDigit(p[i]))
                return false;
        }
        const int val = p.getIntValue();
        if (val < 0 || val > 255)
            return false;
    }
    return true;
}

bool isLocalHostName(const juce::String& host)
{
    return host.equalsIgnoreCase("localhost")
        || host == "127.0.0.1"
        || isValidIpv4Literal(host);
}

int measureButtonWidth(const juce::String& label, int minWidth = 28, int padX = 22)
{
    juce::GlyphArrangement ga;
    ga.addLineOfText(juce::Font(juce::FontOptions(13.0f)), label, 0.0f, 0.0f);
    const auto bounds = ga.getBoundingBox(0, -1, false);
    const int textW = juce::roundToInt(std::ceil(bounds.getWidth()));
    return juce::jmax(minWidth, textW + padX);
}

#if JUCE_WEB_BROWSER
// Transparent shim for the isolated COOP/COEP Sandbox origin ONLY:
// allows sandbox pages to call either window.__JUCE__.backend.emitEvent(id, obj)
// OR window.chrome.webview.postMessage(JSON.stringify({ type: "...", ... })).
static constexpr const char* kSandboxPostMessageBridgeScript = R"JS(
(function() {
  if (window.__apolloSandboxShimInstalled) return;
  window.__apolloSandboxShimInstalled = true;
  if (window.chrome && window.chrome.webview && typeof window.chrome.webview.postMessage === "function") {
    var origPost = window.chrome.webview.postMessage.bind(window.chrome.webview);
    window.chrome.webview.postMessage = function(msg) {
      try {
        var parsed = (typeof msg === "string") ? JSON.parse(msg) : msg;
        if (parsed && typeof parsed === "object" && !parsed.eventId && typeof parsed.type === "string") {
          return origPost(JSON.stringify({ eventId: parsed.type, payload: parsed }));
        }
      } catch (e) {}
      return origPost(typeof msg === "string" ? msg : JSON.stringify(msg));
    };
  }
})();
)JS";

// ExecuteScript fallback bridge for the isolated COOP/COEP Sandbox origin ONLY:
// Guarantees live JS<->C++ bridge even if Edge WebView2 strips window.chrome.webview
// across a COOP same-origin renderer process swap on 127.0.0.1.
static constexpr const char* kSandboxEvalBridgeBootstrapScript = R"JS(
(function() {
  if (!Array.isArray(window.__apolloOutbox)) {
    window.__apolloOutbox = [];
  }
  window.__apolloDrainOutbox = function() {
    var batch = window.__apolloOutbox.splice(0, window.__apolloOutbox.length);
    return JSON.stringify(batch);
  };
  var listeners = {};
  if (!window.__JUCE__) {
    window.__JUCE__ = {};
  }
  window.__JUCE__.postMessage = function(raw) {
    try {
      var parsed = (typeof raw === "string") ? JSON.parse(raw) : raw;
      if (parsed && typeof parsed === "object" && parsed.eventId) {
        window.__apolloOutbox.push({ eventId: String(parsed.eventId), payload: parsed.payload || {} });
        return;
      }
      if (parsed && typeof parsed === "object" && parsed.type) {
        window.__apolloOutbox.push({ eventId: String(parsed.type), payload: parsed });
      }
    } catch (e) {}
  };
  if (!window.__JUCE__.backend) {
    window.__JUCE__.backend = {
      addEventListener: function(eventId, fn) {
        if (!listeners[eventId]) listeners[eventId] = [];
        listeners[eventId].push(fn);
        return [eventId, listeners[eventId].length - 1];
      },
      removeEventListener: function(token) {
        if (!Array.isArray(token)) return;
        var list = listeners[token[0]];
        if (list && typeof token[1] === "number") list[token[1]] = null;
      },
      emitEvent: function(eventId, obj) {
        window.__apolloOutbox.push({ eventId: String(eventId || "sandbox_ready"), payload: obj || {} });
      },
      emitByBackend: function(eventId, jsonStr) {
        var data = jsonStr;
        try { if (typeof jsonStr === "string") data = JSON.parse(jsonStr); } catch (e) {}
        var list = listeners[eventId] || [];
        for (var i = 0; i < list.length; ++i) {
          if (typeof list[i] === "function") {
            try { list[i](data); } catch (e) {}
          }
        }
      }
    };
  }
  if (window.ApolloSandboxBridge) {
    if (typeof window.ApolloSandboxBridge.attachHostListeners === "function") {
      window.ApolloSandboxBridge.attachHostListeners();
    }
    if (typeof window.ApolloSandboxBridge.sendReady === "function") {
      window.ApolloSandboxBridge.sendReady({ initial: true, transport: "eval_bridge", origin: window.location.origin });
    }
  }
  return "ok";
})();
)JS";
#endif
} // namespace

//==============================================================================
#if JUCE_WEB_BROWSER
class StudioBrowserComponent::IsolatedWebView : public juce::WebBrowserComponent
{
public:
    IsolatedWebView(const juce::WebBrowserComponent::Options& options,
                    bool enforceOriginLockIn)
        : juce::WebBrowserComponent(options),
          enforceOriginLock(enforceOriginLockIn)
    {
    }

    void setAllowedOrigin(const juce::String& origin)
    {
        allowedOrigin = origin.trim().toLowerCase();
    }

    std::function<void(const juce::String& url)> onUrlChanged;
    std::function<void(const juce::String& url)> onPageFinished;
    std::function<void(const juce::String& errorInfo)> onNetworkError;

    bool pageAboutToLoad(const juce::String& newURL) override
    {
        const auto trimmed = newURL.trim();
        if (trimmed.isEmpty() || trimmed.equalsIgnoreCase("about:blank"))
            return true;

        bool safe = false;
        const auto normalized = StudioBrowserComponent::normalizeUrl(trimmed, safe);
        if (!safe)
            return false;

        if (enforceOriginLock && allowedOrigin.isNotEmpty())
        {
            const auto targetOrigin = StudioBrowserComponent::extractOrigin(normalized);
            if (targetOrigin != allowedOrigin)
                return false;
        }

        if (onUrlChanged)
            onUrlChanged(normalized);
        return true;
    }

    void pageFinishedLoading(const juce::String& url) override
    {
        bool safe = false;
        const auto normalized = StudioBrowserComponent::normalizeUrl(url, safe);
        if (safe)
        {
            if (onUrlChanged)
                onUrlChanged(normalized);
            if (onPageFinished)
                onPageFinished(normalized);
        }
    }

    bool pageLoadHadNetworkError(const juce::String& errorInfo) override
    {
        if (onNetworkError)
            onNetworkError(errorInfo);
        // Return false to prevent JUCE from navigating to an ad-hoc data: error URL loop.
        return false;
    }

    void newWindowAttemptingToLoad(const juce::String& newURL) override
    {
        bool safe = false;
        const auto normalized = StudioBrowserComponent::normalizeUrl(newURL, safe);
        if (!safe)
            return;

        if (enforceOriginLock && allowedOrigin.isNotEmpty())
        {
            if (StudioBrowserComponent::extractOrigin(normalized) != allowedOrigin)
                return;
        }

        goToURL(normalized);
    }

private:
    bool enforceOriginLock = false;
    juce::String allowedOrigin;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(IsolatedWebView)
};
#endif

//==============================================================================
StudioBrowserComponent::StudioBrowserComponent()
{
    const auto appDataRoot = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
                                 .getChildFile("Apollo")
                                 .getChildFile("WebView2");
    webUserDataDir = appDataRoot.getChildFile("Web");
    sandboxUserDataDir = appDataRoot.getChildFile("Sandbox");

    setupDefaultBookmarks();

    // Sub-tab buttons
    auto styleToggleBtn = [](juce::TextButton& btn, const juce::String& tip) {
        btn.setClickingTogglesState(false);
        btn.setTooltip(tip);
        btn.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
        btn.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
        btn.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
    };

    styleToggleBtn(webSubTabButton, "Studio Web Browser (isolated profile, bookmarks & DAW bridges)");
    webSubTabButton.onClick = [this]() { setSubTab(SubTab::Web); };
    addAndMakeVisible(webSubTabButton);

    styleToggleBtn(sandboxSubTabButton, "COOP/COEP Isolated Wasm Linux Sandbox (unkernel-ready)");
    sandboxSubTabButton.onClick = [this]() { setSubTab(SubTab::Sandbox); };
    addAndMakeVisible(sandboxSubTabButton);

    // Nav buttons
    auto setupNavBtn = [this](juce::TextButton& btn, const juce::String& tip, std::function<void()> cb) {
        btn.setTooltip(tip);
        btn.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
        btn.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
        btn.onClick = std::move(cb);
        addAndMakeVisible(btn);
    };

    setupNavBtn(backButton, "Back", [this]() { goBack(); });
    setupNavBtn(forwardButton, "Forward", [this]() { goForward(); });
    setupNavBtn(reloadButton, "Reload", [this]() { reloadCurrentView(); });

    // Address bar
    addressBar.setMultiLine(false);
    addressBar.setReturnKeyStartsNewLine(false);
    addressBar.setTextToShowWhenEmpty("Enter URL (e.g. youtube.com, splice.com, freesound.org)...", AppColours::textDisabled);
    addressBar.setColour(juce::TextEditor::backgroundColourId, AppColours::inputBg);
    addressBar.setColour(juce::TextEditor::textColourId, AppColours::textPrimary);
    addressBar.setColour(juce::TextEditor::outlineColourId, AppColours::inputBorder);
    addressBar.setColour(juce::TextEditor::focusedOutlineColourId, AppColours::primary);
    addressBar.setFont(juce::Font(juce::FontOptions(12.0f)));
    addressBar.setText(currentWebUrl, juce::dontSendNotification);
    addressBar.onReturnKey = [this]() { handleAddressBarReturn(); };
    addAndMakeVisible(addressBar);

    setupNavBtn(goButton, "Navigate to URL", [this]() { handleAddressBarReturn(); });

    // 1-Click Pop Out / Dock button
    popOutButton.setTooltip("Pop out Studio Browser into a resizable floating window (preserves live page URL)");
    popOutButton.setColour(juce::TextButton::buttonColourId, AppColours::primary.withAlpha(0.24f));
    popOutButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    popOutButton.onClick = [this]() {
        if (onPopOutRequested)
            onPopOutRequested();
    };
    addAndMakeVisible(popOutButton);

    // Sandbox status banner (visible on Sandbox sub-tab)
    sandboxStatusLabel.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
    sandboxStatusLabel.setColour(juce::Label::textColourId, AppColours::secondary);
    sandboxStatusLabel.setJustificationType(juce::Justification::centredLeft);
    addChildComponent(sandboxStatusLabel);

    // 4 Studio DAW Bridges
    auto setupBridgeBtn = [this](juce::TextButton& btn,
                                 juce::Colour bg,
                                 const juce::String& tip,
                                 std::function<void()> cb) {
        btn.setTooltip(tip);
        btn.setColour(juce::TextButton::buttonColourId, bg);
        btn.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
        btn.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
        btn.onClick = std::move(cb);
        addAndMakeVisible(btn);
    };

    setupBridgeBtn(sendToSamplerButton, AppColours::surfaceRaised,
                   "Send current URL to MPC Live Sampler (YouTube / Audio Grab)",
                   [this]() {
                       const auto url = getCurrentUrl();
                       if (url.isNotEmpty() && onSendToSamplerRequested)
                           onSendToSamplerRequested(url);
                   });

    setupBridgeBtn(analyzeRefButton, AppColours::surfaceRaised,
                   "Analyze BPM, key, and musical hints from current URL into Chat",
                   [this]() {
                       const auto url = getCurrentUrl();
                       if (url.isNotEmpty() && onAnalyzeUrlRequested)
                           onAnalyzeUrlRequested(url);
                   });

    attachUrlButton.setClickingTogglesState(true);
    attachUrlButton.setToggleState(attachUrlEnabled, juce::dontSendNotification);
    attachUrlButton.setTooltip("Attach active browser URL to Producer Agent Session Context chip");
    attachUrlButton.onClick = [this]() {
        setAttachUrlEnabled(attachUrlButton.getToggleState());
    };
    addAndMakeVisible(attachUrlButton);

    setupBridgeBtn(askAgentButton, AppColours::primary.withAlpha(0.32f),
                   "Prefill Producer Agent composer with current page reference",
                   [this]() {
                       const auto url = getCurrentUrl();
                       if (url.isNotEmpty() && onAskAgentRequested)
                           onAskAgentRequested(url, {});
                   });

    // Placeholder (shown before lazy activation, during peer re-attach, or in headless builds)
    placeholderLabel.setFont(juce::Font(juce::FontOptions(13.0f)));
    placeholderLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    placeholderLabel.setJustificationType(juce::Justification::centred);
    placeholderLabel.setText("Studio Browser is lazy-loaded. Click Browser tab or Pop Out to initialize Edge WebView2.",
                             juce::dontSendNotification);
    addAndMakeVisible(placeholderLabel);

    rebuildBookmarkButtons();
    updateSubTabAppearance();
    updateAttachButtonAppearance();
    updateSandboxStatusBanner();

    // INVARIANT: Strictly zero WebView2 instances created on construction!
    jassert(!webInstanceCreated && !sandboxInstanceCreated);
}

StudioBrowserComponent::~StudioBrowserComponent()
{
    stopTimer();
}

//==============================================================================
void StudioBrowserComponent::setupDefaultBookmarks()
{
    bookmarks.clear();
    bookmarks.push_back({ "YouTube", "https://www.youtube.com" });
    bookmarks.push_back({ "Splice", "https://splice.com/sounds" });
    bookmarks.push_back({ "Freesound", "https://freesound.org" });
    bookmarks.push_back({ "Apollo Docs", hostInfo.docsUrl.isNotEmpty()
                                             ? hostInfo.docsUrl
                                             : juce::String("http://127.0.0.1:18421/docs") });
}

void StudioBrowserComponent::rebuildBookmarkButtons()
{
    bookmarkButtons.clear(true);
    for (const auto& bm : bookmarks)
    {
        auto* btn = new juce::TextButton(bm.label);
        btn->setTooltip(bm.url);
        btn->setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
        btn->setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
        const auto targetUrl = bm.url;
        btn->onClick = [this, targetUrl]() {
            setSubTab(SubTab::Web);
            navigateToUrl(targetUrl);
        };
        addChildComponent(btn);
        bookmarkButtons.add(btn);
    }
    updateSubTabAppearance();
    resized();
}

//==============================================================================
bool StudioBrowserComponent::isUsingWebView2Backend() const noexcept
{
#if JUCE_WEB_BROWSER && JUCE_WINDOWS && JUCE_USE_WIN_WEBVIEW2
    auto opts = juce::WebBrowserComponent::Options{}
        .withBackend(juce::WebBrowserComponent::Options::Backend::webview2);
    return juce::WebBrowserComponent::areOptionsSupported(opts);
#elif JUCE_WEB_BROWSER
    return true;
#else
    return false;
#endif
}

void StudioBrowserComponent::activateBrowser()
{
    browserActivated = true;
    pendingReattachOnShow = false;

    if (activeSubTab == SubTab::Web)
        ensureWebInstanceCreated();
    else
        ensureSandboxInstanceCreated();

    updateSubTabAppearance();
    updateActivePollTimer();
    notifyAttachedUrlIfEnabled();
    resized();
    repaint();
}

void StudioBrowserComponent::setSubTab(SubTab tab)
{
    activeSubTab = tab;

    if (browserActivated && !pendingReattachOnShow)
    {
        if (activeSubTab == SubTab::Web)
            ensureWebInstanceCreated();
        else
            ensureSandboxInstanceCreated();
    }

    updateSubTabAppearance();
    updateActivePollTimer();
    notifyAttachedUrlIfEnabled();
    resized();
    repaint();
}

void StudioBrowserComponent::prepareForPeerReparent()
{
    stopTimer();
    spaPollInFlight = false;
    sandboxDrainInFlight = false;
    sandboxReloadedForBridge = false;
    sandboxUsingEvalBridge = false;

#if JUCE_WEB_BROWSER
    if (webView != nullptr)
    {
        removeChildComponent(webView.get());
        webView.reset();
    }
    if (sandboxView != nullptr)
    {
        removeChildComponent(sandboxView.get());
        sandboxView.reset();
    }
#endif

    // Clear instance flags so reattachWebViewsForNewPeer() recreates cleanly on the new Win32 HWND.
    // All logical state (browserActivated, currentWebUrl, currentSandboxUrl, activeSubTab,
    // attachUrlEnabled, hostInfo, bookmarks) is strictly preserved!
    webInstanceCreated = false;
    sandboxInstanceCreated = false;
    pendingReattachOnShow = browserActivated;

    placeholderLabel.setText("Reconnecting Studio Browser to window...", juce::dontSendNotification);
    placeholderLabel.setVisible(true);
    repaint();
}

void StudioBrowserComponent::reattachWebViewsForNewPeer()
{
    if (!browserActivated)
    {
        pendingReattachOnShow = false;
        return;
    }

    // If component is hidden (e.g. docked while main workspace is on Arrange / Piano Roll),
    // defer WebView2 creation until visibilityChanged() / parentHierarchyChanged() when shown!
    if (!isVisible())
    {
        pendingReattachOnShow = true;
        return;
    }

#if JUCE_WEB_BROWSER
    if (!isShowing() || getPeer() == nullptr)
    {
        pendingReattachOnShow = true;
        if (isShowing())
        {
            juce::Component::SafePointer<StudioBrowserComponent> safeThis(this);
            juce::MessageManager::callAsync([safeThis]() {
                if (safeThis != nullptr && safeThis->pendingReattachOnShow && safeThis->isShowing())
                    safeThis->reattachWebViewsForNewPeer();
            });
        }
        return;
    }
#endif

    pendingReattachOnShow = false;

    if (activeSubTab == SubTab::Web)
        ensureWebInstanceCreated();
    else
        ensureSandboxInstanceCreated();

    updateSubTabAppearance();
    updateActivePollTimer();
    resized();
    repaint();
}

void StudioBrowserComponent::ensureWebInstanceCreated()
{
    if (webInstanceCreated)
        return;

    webInstanceCreated = true;

#if JUCE_WEB_BROWSER
    webUserDataDir.createDirectory();

    auto winOpts = juce::WebBrowserComponent::Options::WinWebView2{}
        .withUserDataFolder(webUserDataDir)
        .withBackgroundColour(AppColours::background)
        .withStatusBarDisabled();

    // Security: Native JS->C++ integration is strictly DISABLED on the general Web sub-tab.
    auto opts = juce::WebBrowserComponent::Options{}
        .withBackend(juce::WebBrowserComponent::Options::Backend::webview2)
        .withKeepPageLoadedWhenBrowserIsHidden()
        .withNativeIntegrationEnabled(false)
        .withWinWebView2Options(winOpts);

    webView = std::make_unique<IsolatedWebView>(opts, false);
    juce::Component::SafePointer<StudioBrowserComponent> safeThis(this);
    webView->onUrlChanged = [safeThis](const juce::String& url) {
        if (safeThis != nullptr)
            safeThis->syncLiveWebUrlFromBrowser(url);
    };
    webView->onNetworkError = [safeThis](const juce::String& err) {
        if (safeThis == nullptr)
            return;
        safeThis->lastErrorMessage = "Web load error: " + err;
        if (safeThis->onStatusMessage)
            safeThis->onStatusMessage(safeThis->lastErrorMessage, true);
    };
    addChildComponent(*webView);

    if (currentWebUrl.isNotEmpty())
        webView->goToURL(currentWebUrl);
#endif
}

void StudioBrowserComponent::ensureSandboxInstanceCreated()
{
    if (sandboxInstanceCreated)
        return;

    sandboxInstanceCreated = true;
    sandboxReloadedForBridge = false;
    sandboxUsingEvalBridge = false;
    sandboxDrainInFlight = false;

    if (currentSandboxUrl.isEmpty() && hostInfo.sandboxUrl.isNotEmpty())
        currentSandboxUrl = hostInfo.sandboxUrl;

#if JUCE_WEB_BROWSER
    sandboxUserDataDir.createDirectory();

    auto winOpts = juce::WebBrowserComponent::Options::WinWebView2{}
        .withUserDataFolder(sandboxUserDataDir)
        .withBackgroundColour(AppColours::background)
        .withStatusBarDisabled();

    juce::Component::SafePointer<StudioBrowserComponent> safeThis(this);
    auto makeBridgeListener = [safeThis](const juce::String& eventId) {
        return [safeThis, eventId](const juce::var& payload) {
            if (safeThis != nullptr)
                safeThis->handleSandboxBridgeEvent(eventId, payload);
        };
    };

    auto opts = juce::WebBrowserComponent::Options{}
        .withBackend(juce::WebBrowserComponent::Options::Backend::webview2)
        .withKeepPageLoadedWhenBrowserIsHidden()
        .withNativeIntegrationEnabled(true)
        .withUserScript(kSandboxPostMessageBridgeScript)
        .withEventListener("apollo_sandbox", makeBridgeListener("apollo_sandbox"))
        .withEventListener("sandbox_ready", makeBridgeListener("sandbox_ready"))
        .withEventListener("sandbox_ping", makeBridgeListener("sandbox_ping"))
        .withEventListener("ask_agent", makeBridgeListener("ask_agent"))
        .withEventListener("midi_handoff", makeBridgeListener("midi_handoff"))
        .withEventListener("audio_handoff", makeBridgeListener("audio_handoff"))
        .withWinWebView2Options(winOpts);

    sandboxView = std::make_unique<IsolatedWebView>(opts, true);
    if (hostInfo.sandboxOrigin.isNotEmpty())
        sandboxView->setAllowedOrigin(hostInfo.sandboxOrigin);
    sandboxView->onUrlChanged = [safeThis](const juce::String& url) {
        if (safeThis == nullptr)
            return;
        safeThis->currentSandboxUrl = url;
        if (safeThis->activeSubTab == SubTab::Sandbox && !safeThis->addressBar.hasKeyboardFocus(true))
            safeThis->addressBar.setText(url, juce::dontSendNotification);
        safeThis->notifyAttachedUrlIfEnabled();
    };
    sandboxView->onPageFinished = [safeThis](const juce::String& url) {
        if (safeThis != nullptr)
            safeThis->handleSandboxPageFinished(url);
    };
    sandboxView->onNetworkError = [safeThis](const juce::String& err) {
        if (safeThis == nullptr)
            return;
        safeThis->lastErrorMessage = "Sandbox load error: " + err;
        safeThis->updateSandboxStatusBanner();
        if (safeThis->onStatusMessage)
            safeThis->onStatusMessage(safeThis->lastErrorMessage, true);
    };
    addChildComponent(*sandboxView);

    if (currentSandboxUrl.isNotEmpty())
        sandboxView->goToURL(currentSandboxUrl);
#endif
}

void StudioBrowserComponent::handleSandboxPageFinished(const juce::String& /*url*/)
{
#if JUCE_WEB_BROWSER
    if (sandboxView == nullptr)
        return;

    juce::Component::SafePointer<StudioBrowserComponent> safeThis(this);
    sandboxView->evaluateJavascript(
        "JSON.stringify({hasJuce:!!(window.__JUCE__&&window.__JUCE__.backend),"
        "hasWebview:!!(window.chrome&&window.chrome.webview&&typeof window.chrome.webview.postMessage==='function'),"
        "coi:!!window.crossOriginIsolated})",
        [safeThis](juce::WebBrowserComponent::EvaluationResult result) {
            if (safeThis == nullptr || safeThis->sandboxView == nullptr)
                return;

            bool hasJuce = false;
            bool hasWebview = false;
            if (const auto* val = result.getResult(); val != nullptr && val->isString())
            {
                auto parsed = juce::JSON::parse(val->toString());
                if (auto* obj = parsed.getDynamicObject())
                {
                    hasJuce = (bool)obj->getProperty("hasJuce");
                    hasWebview = (bool)obj->getProperty("hasWebview");
                }
            }

            DBG("StudioBrowserComponent: sandbox page probe hasJuce=" << (int)hasJuce
                << " hasWebview=" << (int)hasWebview
                << " reloaded=" << (int)safeThis->sandboxReloadedForBridge);

            // JUCE 8.0.11 queues AddScriptToExecuteOnDocumentCreated async before initial Navigate().
            // If WebView2 native bridge exists (hasWebview) but __JUCE__ missed the initial 127.0.0.1 load,
            // a single same-origin refresh() ensures all document-created scripts run before inline <script>.
            if (!hasJuce && hasWebview && !safeThis->sandboxReloadedForBridge)
            {
                safeThis->sandboxReloadedForBridge = true;
                safeThis->sandboxView->refresh();
                return;
            }

            // If window.chrome.webview is unavailable (e.g. COOP same-origin process isolation)
            // or __JUCE__ still did not attach, install our ExecuteScript fallback bridge immediately.
            if (!hasJuce || !hasWebview)
            {
                safeThis->installSandboxEvalBridge();
            }
        });
#endif
}

void StudioBrowserComponent::installSandboxEvalBridge()
{
#if JUCE_WEB_BROWSER
    if (sandboxView == nullptr)
        return;

    sandboxUsingEvalBridge = true;
    sandboxView->evaluateJavascript(kSandboxEvalBridgeBootstrapScript);
    updateActivePollTimer();
#endif
}

//==============================================================================
void StudioBrowserComponent::visibilityChanged()
{
    if (pendingReattachOnShow && browserActivated && isVisible())
        reattachWebViewsForNewPeer();
    updateActivePollTimer();
}

void StudioBrowserComponent::parentHierarchyChanged()
{
    if (pendingReattachOnShow && browserActivated && isVisible())
        reattachWebViewsForNewPeer();
    updateActivePollTimer();
}

void StudioBrowserComponent::updateActivePollTimer()
{
#if JUCE_WEB_BROWSER
    const bool pollWebSpa = browserActivated
        && activeSubTab == SubTab::Web
        && webView != nullptr
        && isShowing();
    const bool drainSandboxBridge = browserActivated
        && activeSubTab == SubTab::Sandbox
        && sandboxView != nullptr
        && sandboxUsingEvalBridge
        && isShowing();

    if (drainSandboxBridge)
    {
        startTimer(kSandboxBridgeDrainIntervalMs);
    }
    else if (pollWebSpa)
    {
        startTimer(kSpaUrlPollIntervalMs);
    }
    else
    {
        stopTimer();
        spaPollInFlight = false;
        sandboxDrainInFlight = false;
    }
#else
    stopTimer();
#endif
}

void StudioBrowserComponent::timerCallback()
{
#if JUCE_WEB_BROWSER
    if (!browserActivated || !isShowing())
    {
        stopTimer();
        spaPollInFlight = false;
        sandboxDrainInFlight = false;
        return;
    }

    if (activeSubTab == SubTab::Sandbox && sandboxView != nullptr && sandboxUsingEvalBridge)
    {
        if (sandboxDrainInFlight)
            return;

        sandboxDrainInFlight = true;
        juce::Component::SafePointer<StudioBrowserComponent> safeThis(this);
        sandboxView->evaluateJavascript(
            "window.__apolloDrainOutbox ? window.__apolloDrainOutbox() : '[]'",
            [safeThis](juce::WebBrowserComponent::EvaluationResult result) {
                if (safeThis == nullptr)
                    return;
                safeThis->sandboxDrainInFlight = false;
                if (const auto* val = result.getResult(); val != nullptr && val->isString())
                {
                    auto parsed = juce::JSON::parse(val->toString());
                    if (auto* arr = parsed.getArray())
                    {
                        for (const auto& item : *arr)
                        {
                            if (auto* obj = item.getDynamicObject())
                            {
                                const auto evId = obj->getProperty("eventId").toString();
                                const auto payload = obj->getProperty("payload");
                                if (evId.isNotEmpty())
                                    safeThis->handleSandboxBridgeEvent(evId, payload);
                            }
                        }
                    }
                }
            });
        return;
    }

    if (activeSubTab != SubTab::Web || webView == nullptr)
    {
        stopTimer();
        spaPollInFlight = false;
        return;
    }

    if (spaPollInFlight)
        return;

    spaPollInFlight = true;
    juce::Component::SafePointer<StudioBrowserComponent> safeThis(this);
    webView->evaluateJavascript(
        "window.location.href",
        [safeThis](juce::WebBrowserComponent::EvaluationResult result) {
            if (safeThis == nullptr)
                return;
            safeThis->spaPollInFlight = false;
            if (const auto* val = result.getResult())
            {
                if (val->isString())
                    safeThis->syncLiveWebUrlFromBrowser(val->toString());
            }
        });
#endif
}

bool StudioBrowserComponent::syncLiveWebUrlFromBrowser(const juce::String& liveUrl)
{
    bool safe = false;
    const auto normalized = normalizeUrl(liveUrl, safe);
    if (!safe || normalized.isEmpty())
        return false;

    const bool urlChanged = (normalized != currentWebUrl);
    currentWebUrl = normalized;

    if (activeSubTab == SubTab::Web && !addressBar.hasKeyboardFocus(true))
    {
        if (addressBar.getText() != currentWebUrl)
            addressBar.setText(currentWebUrl, juce::dontSendNotification);
    }

    if (urlChanged)
        notifyAttachedUrlIfEnabled();

    return true;
}

//==============================================================================
juce::String StudioBrowserComponent::normalizeUrl(const juce::String& rawInput, bool& isSafeOut)
{
    isSafeOut = false;
    const auto trimmed = rawInput.trim();
    if (trimmed.isEmpty())
        return {};

    // Reject ASCII control chars (newline/CR/NUL/tab injection)
    for (int i = 0; i < trimmed.length(); ++i)
    {
        const auto ch = trimmed[i];
        if (ch < 0x20 || ch == 0x7f)
            return {};
    }

    const auto lower = trimmed.toLowerCase();

    // Explicit http:// or https://
    if (lower.startsWith("http://") || lower.startsWith("https://"))
    {
        const int schemeEnd = trimmed.indexOf("://");
        const auto afterScheme = trimmed.substring(schemeEnd + 3);
        if (afterScheme.isEmpty() || afterScheme.startsWith("/") || afterScheme.containsAnyOf(" \t"))
            return {};

        const auto schemeLower = trimmed.substring(0, schemeEnd).toLowerCase();
        isSafeOut = true;
        return schemeLower + "://" + afterScheme;
    }

    // Check if there is a colon before the first '/', '?', or '#'
    int firstDelim = trimmed.length();
    for (int i = 0; i < trimmed.length(); ++i)
    {
        const auto ch = trimmed[i];
        if (ch == '/' || ch == '?' || ch == '#')
        {
            firstDelim = i;
            break;
        }
    }

    const auto authorityOrScheme = trimmed.substring(0, firstDelim);
    const int colonPos = authorityOrScheme.indexOfChar(':');
    if (colonPos >= 0)
    {
        const auto beforeColon = authorityOrScheme.substring(0, colonPos);
        const auto afterColon = authorityOrScheme.substring(colonPos + 1);

        // Allow host:port shorthand ONLY for localhost / IPv4 with numeric port
        bool portAllDigits = afterColon.isNotEmpty();
        for (int i = 0; i < afterColon.length(); ++i)
        {
            if (!isAsciiDigit(afterColon[i]))
            {
                portAllDigits = false;
                break;
            }
        }

        if (portAllDigits && isLocalHostName(beforeColon))
        {
            if (trimmed.containsAnyOf(" \t"))
                return {};
            isSafeOut = true;
            return "http://" + trimmed;
        }

        // Everything else with a colon (javascript:, file:, data:, vbscript:, blob:, about:, etc.) is blocked!
        return {};
    }

    // Bare hostname or domain (e.g. "youtube.com", "youtube.com/watch?v=123", "localhost/docs")
    if (trimmed.containsAnyOf(" \t"))
        return {};

    if (authorityOrScheme.isEmpty() || (!isAsciiAlpha(authorityOrScheme[0]) && !isAsciiDigit(authorityOrScheme[0])))
        return {};

    if (isLocalHostName(authorityOrScheme))
    {
        isSafeOut = true;
        return "http://" + trimmed;
    }

    if (authorityOrScheme.containsChar('.'))
    {
        isSafeOut = true;
        return "https://" + trimmed;
    }

    return {};
}

juce::String StudioBrowserComponent::extractOrigin(const juce::String& url)
{
    bool safe = false;
    const auto normalized = normalizeUrl(url, safe);
    if (!safe)
        return {};

    const int schemeEnd = normalized.indexOf("://");
    if (schemeEnd < 0)
        return {};

    const int hostStart = schemeEnd + 3;
    int hostEnd = normalized.length();
    for (int i = hostStart; i < normalized.length(); ++i)
    {
        const auto ch = normalized[i];
        if (ch == '/' || ch == '?' || ch == '#')
        {
            hostEnd = i;
            break;
        }
    }

    const auto hostPort = normalized.substring(hostStart, hostEnd);
    if (hostPort.isEmpty())
        return {};

    return normalized.substring(0, hostEnd).toLowerCase();
}

bool StudioBrowserComponent::navigateToUrl(const juce::String& rawInput)
{
    bool safe = false;
    const auto normalized = normalizeUrl(rawInput, safe);
    if (!safe)
    {
        lastErrorMessage = "Blocked unsafe or invalid URL: " + rawInput.trim().substring(0, 80);
        if (onStatusMessage)
            onStatusMessage(lastErrorMessage, true);
        return false;
    }

    lastErrorMessage.clear();
    currentWebUrl = normalized;
    if (activeSubTab == SubTab::Web)
        addressBar.setText(currentWebUrl, juce::dontSendNotification);

#if JUCE_WEB_BROWSER
    if (browserActivated && !pendingReattachOnShow)
    {
        ensureWebInstanceCreated();
        if (webView != nullptr)
            webView->goToURL(currentWebUrl);
    }
#endif

    notifyAttachedUrlIfEnabled();
    return true;
}

void StudioBrowserComponent::goBack()
{
#if JUCE_WEB_BROWSER
    if (activeSubTab == SubTab::Web && webView != nullptr)
        webView->goBack();
    else if (activeSubTab == SubTab::Sandbox && sandboxView != nullptr)
        sandboxView->goBack();
#endif
}

void StudioBrowserComponent::goForward()
{
#if JUCE_WEB_BROWSER
    if (activeSubTab == SubTab::Web && webView != nullptr)
        webView->goForward();
    else if (activeSubTab == SubTab::Sandbox && sandboxView != nullptr)
        sandboxView->goForward();
#endif
}

void StudioBrowserComponent::reloadCurrentView()
{
#if JUCE_WEB_BROWSER
    if (activeSubTab == SubTab::Web && webView != nullptr)
        webView->refresh();
    else if (activeSubTab == SubTab::Sandbox && sandboxView != nullptr)
        sandboxView->refresh();
#endif
}

juce::String StudioBrowserComponent::getCurrentUrl() const
{
    if (activeSubTab == SubTab::Sandbox)
        return currentSandboxUrl.isNotEmpty() ? currentSandboxUrl : hostInfo.sandboxUrl;
    return currentWebUrl;
}

//==============================================================================
bool StudioBrowserComponent::updateBrowserInfoFromJson(const juce::String& json)
{
    auto parsed = juce::JSON::parse(json);
    auto* obj = parsed.getDynamicObject();
    if (obj == nullptr)
        return false;

    BrowserHostInfo info;
    info.schemaVersion = (int)obj->getProperty("schema_version");
    if (info.schemaVersion <= 0)
        info.schemaVersion = 1;
    info.docsUrl = obj->getProperty("docs_url").toString().trim();
    info.sandboxUrl = obj->getProperty("sandbox_url").toString().trim();
    info.sandboxOrigin = obj->getProperty("sandbox_origin").toString().trim();
    if (info.sandboxOrigin.isEmpty() && info.sandboxUrl.isNotEmpty())
        info.sandboxOrigin = extractOrigin(info.sandboxUrl);
    info.sandboxDir = obj->getProperty("sandbox_dir").toString().trim();
    info.unkernelInstalled = (bool)obj->getProperty("unkernel_installed");
    info.coopCoepEnabled = (bool)obj->getProperty("coop_coep_enabled");

    if (auto* arr = obj->getProperty("bookmarks").getArray())
    {
        for (const auto& item : *arr)
        {
            if (auto* bmObj = item.getDynamicObject())
            {
                const auto label = bmObj->getProperty("label").toString().trim();
                const auto rawUrl = bmObj->getProperty("url").toString().trim();
                bool safe = false;
                const auto normalized = normalizeUrl(rawUrl, safe);
                if (label.isNotEmpty() && safe)
                    info.bookmarks.push_back({ label, normalized });
            }
        }
    }

    hostInfo = std::move(info);

    if (!hostInfo.bookmarks.empty())
        bookmarks = hostInfo.bookmarks;
    else
        setupDefaultBookmarks();

    if (hostInfo.sandboxUrl.isNotEmpty())
        currentSandboxUrl = hostInfo.sandboxUrl;

    rebuildBookmarkButtons();
    updateSandboxStatusBanner();

#if JUCE_WEB_BROWSER
    if (sandboxView != nullptr && hostInfo.sandboxUrl.isNotEmpty())
    {
        sandboxView->setAllowedOrigin(hostInfo.sandboxOrigin);
        sandboxView->goToURL(hostInfo.sandboxUrl);
    }
#endif

    return true;
}

//==============================================================================
void StudioBrowserComponent::setPoppedOutState(bool poppedOut)
{
    poppedOutState = poppedOut;
    popOutButton.setButtonText(poppedOutState ? "Dock" : "Pop Out");
    popOutButton.setTooltip(poppedOutState
                                ? "Dock Studio Browser back into the main workspace tab"
                                : "Pop out Studio Browser into a resizable floating window (preserves live page URL)");
    resized();
    repaint();
}

void StudioBrowserComponent::setAttachUrlEnabled(bool enabled)
{
    attachUrlEnabled = enabled;
    attachUrlButton.setToggleState(enabled, juce::dontSendNotification);
    updateAttachButtonAppearance();

    if (onAttachUrlChanged)
        onAttachUrlChanged(attachUrlEnabled, attachUrlEnabled ? getCurrentUrl() : juce::String());
}

void StudioBrowserComponent::handleSandboxBridgeEvent(const juce::String& eventId, const juce::var& payload)
{
    auto id = eventId.trim().toLowerCase();
    auto* obj = payload.getDynamicObject();

    // Support legacy wrapper eventId "apollo_sandbox" by reading payload.type
    if (id == "apollo_sandbox" && obj != nullptr)
    {
        const auto innerType = obj->getProperty("type").toString().trim().toLowerCase();
        id = innerType.isNotEmpty() ? innerType : juce::String("sandbox_ready");
    }

    const bool isPing = (id == "sandbox_ping") || (obj != nullptr && (bool)obj->getProperty("ping"));

    if (id == "sandbox_ready" || id == "sandbox_ping")
    {
        sandboxBridgeReady = true;
        if (obj != nullptr)
        {
            if (obj->hasProperty("crossOriginIsolated"))
                sandboxCrossOriginIsolated = (bool)obj->getProperty("crossOriginIsolated");
            else if (obj->hasProperty("cross_origin_isolated"))
                sandboxCrossOriginIsolated = (bool)obj->getProperty("cross_origin_isolated");

            if (obj->hasProperty("sharedArrayBuffer"))
                sandboxSharedArrayBuffer = (bool)obj->getProperty("sharedArrayBuffer");
            else if (obj->hasProperty("shared_array_buffer"))
                sandboxSharedArrayBuffer = (bool)obj->getProperty("shared_array_buffer");

            if (obj->hasProperty("jspi"))
                sandboxJspiSupported = (bool)obj->getProperty("jspi");
        }

        if (isPing)
        {
            ++sandboxPingCount;
            const int seqVal = (obj != nullptr && obj->hasProperty("seq"))
                ? (int)obj->getProperty("seq")
                : sandboxPingCount;
            const juce::String nonceVal = (obj != nullptr && obj->hasProperty("nonce"))
                ? obj->getProperty("nonce").toString()
                : juce::String("apollo-pong-" + juce::String(sandboxPingCount));

            juce::DynamicObject::Ptr replyObj = new juce::DynamicObject();
            replyObj->setProperty("type", "pong");
            replyObj->setProperty("seq", seqVal);
            replyObj->setProperty("nonce", nonceVal);
            replyObj->setProperty("status", "connected");
            replyObj->setProperty("host", "Apollo");
            replyObj->setProperty("origin", hostInfo.sandboxOrigin);
            replyObj->setProperty("coopCoep", hostInfo.coopCoepEnabled || sandboxCrossOriginIsolated);
            replyObj->setProperty("pingCount", sandboxPingCount);
            replyObj->setProperty("message", "pong (Apollo JUCE WebView2 host, ping #" + juce::String(sandboxPingCount) + ")");
            lastSandboxReply = juce::var(replyObj.get());

#if JUCE_WEB_BROWSER
            if (sandboxView != nullptr)
            {
                sandboxView->emitEventIfBrowserIsVisible("apollo_sandbox_reply", lastSandboxReply);
                const auto replyJson = juce::JSON::toString(lastSandboxReply, true);
                sandboxView->evaluateJavascript(
                    "if (window.ApolloSandboxBridge && typeof window.ApolloSandboxBridge.onHostReply === 'function') "
                    "{ window.ApolloSandboxBridge.onHostReply(" + replyJson + "); }");
            }
#endif

            updateSubTabAppearance();
            updateSandboxStatusBanner();
            resized();
            if (onStatusMessage)
                onStatusMessage("Sandbox bridge ping #" + juce::String(sandboxPingCount) + " -> pong", false);
            return;
        }

        updateSubTabAppearance();
        updateSandboxStatusBanner();
        resized();
        if (onStatusMessage)
            onStatusMessage("Sandbox WebView2 bridge connected", false);
        return;
    }

    if (id == "ask_agent")
    {
        juce::String note;
        if (obj != nullptr)
        {
            note = obj->getProperty("prompt").toString().trim();
            if (note.isEmpty())
                note = obj->getProperty("message").toString().trim();
        }
        if (onAskAgentRequested)
            onAskAgentRequested(getCurrentUrl(), note);
        return;
    }

    if (id == "midi_handoff" || id == "audio_handoff")
    {
        if (onSandboxHandoff)
            onSandboxHandoff(id, payload);
        if (onStatusMessage)
            onStatusMessage("Sandbox handoff received: " + id, false);
        return;
    }
}

//==============================================================================
void StudioBrowserComponent::handleAddressBarReturn()
{
    if (activeSubTab != SubTab::Web)
        setSubTab(SubTab::Web);
    navigateToUrl(addressBar.getText());
}

void StudioBrowserComponent::notifyAttachedUrlIfEnabled()
{
    if (!attachUrlEnabled || !onAttachUrlChanged)
        return;

    const auto url = getCurrentUrl();
    if (url.isNotEmpty())
        onAttachUrlChanged(true, url);
}

void StudioBrowserComponent::updateSubTabAppearance()
{
    const bool isWeb = (activeSubTab == SubTab::Web);
    const bool sandboxIsolatedOk = (sandboxBridgeReady && sandboxCrossOriginIsolated);
    const juce::Colour emerald(0xff2ecc71);

    webSubTabButton.setColour(juce::TextButton::buttonColourId,
                              isWeb ? AppColours::primary : AppColours::surfaceAlt);
    webSubTabButton.setColour(juce::TextButton::textColourOffId,
                              isWeb ? juce::Colours::white : AppColours::textSecondary);

    sandboxSubTabButton.setButtonText(sandboxIsolatedOk ? "Sandbox [OK]" : "Sandbox");
    if (sandboxIsolatedOk)
    {
        sandboxSubTabButton.setColour(juce::TextButton::buttonColourId,
                                      !isWeb ? emerald.darker(0.32f) : emerald.withAlpha(0.24f));
        sandboxSubTabButton.setColour(juce::TextButton::textColourOffId,
                                      !isWeb ? juce::Colours::white : emerald.brighter(0.25f));
    }
    else
    {
        sandboxSubTabButton.setColour(juce::TextButton::buttonColourId,
                                      !isWeb ? AppColours::secondary : AppColours::surfaceAlt);
        sandboxSubTabButton.setColour(juce::TextButton::textColourOffId,
                                      !isWeb ? juce::Colours::white : AppColours::textSecondary);
    }

    addressBar.setReadOnly(!isWeb);
    if (!addressBar.hasKeyboardFocus(true))
        addressBar.setText(isWeb ? currentWebUrl : getCurrentUrl(), juce::dontSendNotification);
    goButton.setEnabled(isWeb);

    for (auto* btn : bookmarkButtons)
        btn->setVisible(isWeb);
    sandboxStatusLabel.setVisible(!isWeb);

#if JUCE_WEB_BROWSER
    const bool hasActiveView = isWeb ? (webView != nullptr) : (sandboxView != nullptr);
    if (webView != nullptr)
        webView->setVisible(browserActivated && isWeb);
    if (sandboxView != nullptr)
        sandboxView->setVisible(browserActivated && !isWeb);
    placeholderLabel.setVisible(!browserActivated || !hasActiveView);
#else
    placeholderLabel.setVisible(true);
    if (browserActivated)
    {
        placeholderLabel.setText(
            isWeb ? ("Studio Web Browser (headless mode) -> " + currentWebUrl)
                  : ("COOP/COEP Sandbox Host (headless mode) -> " + getCurrentUrl()),
            juce::dontSendNotification);
    }
#endif
}

void StudioBrowserComponent::updateAttachButtonAppearance()
{
    attachUrlButton.setColour(juce::TextButton::buttonColourId,
                              attachUrlEnabled ? AppColours::success.withAlpha(0.28f)
                                               : AppColours::surfaceAlt);
    attachUrlButton.setColour(juce::TextButton::textColourOffId,
                              attachUrlEnabled ? AppColours::textPrimary : AppColours::textSecondary);
    attachUrlButton.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
    attachUrlButton.repaint();
}

void StudioBrowserComponent::updateSandboxStatusBanner()
{
    juce::String status;
    if (hostInfo.coopCoepEnabled || sandboxCrossOriginIsolated)
        status << "COOP/COEP Isolated Origin";
    else
        status << "Sandbox Origin (waiting for server)";

    status << " | ";
    status << (hostInfo.unkernelInstalled ? "unkernel-installed" : "unkernel-ready");

    if (sandboxBridgeReady)
    {
        if (sandboxPingCount > 0)
            status << " | Bridge: Pong #" << juce::String(sandboxPingCount);
        else
            status << " | Bridge: Connected";
        if (sandboxSharedArrayBuffer)
            status << " | SAB";
        if (sandboxJspiSupported)
            status << " | JSPI";
    }

    if (hostInfo.sandboxOrigin.isNotEmpty())
        status << " | " << hostInfo.sandboxOrigin;

    sandboxStatusLabel.setText(status, juce::dontSendNotification);
}

int StudioBrowserComponent::computeChromeHeightForWidth(int width) const
{
    const int samplerW = measureButtonWidth(sendToSamplerButton.getButtonText(), 118, 26);
    const int analyzeW = measureButtonWidth(analyzeRefButton.getButtonText(), 94, 26);
    const int attachW = measureButtonWidth(attachUrlButton.getButtonText(), 92, 26);
    const int askW = measureButtonWidth(askAgentButton.getButtonText(), 86, 26);
    const int bridgesTotalW = samplerW + analyzeW + attachW + askW + 20;

    int leftNeededW = 220;
    if (activeSubTab == SubTab::Web)
    {
        leftNeededW = 0;
        for (auto* btn : bookmarkButtons)
            leftNeededW += measureButtonWidth(btn->getButtonText(), 64, 24) + 4;
    }

    const bool wrapSecondRow = (width < (leftNeededW + bridgesTotalW + 24));
    return kRow1Height + kRow2Height + (wrapSecondRow ? kRow3Height : 0);
}

//==============================================================================
void StudioBrowserComponent::paint(juce::Graphics& g)
{
    g.fillAll(AppColours::background);

    const int chromeH = computeChromeHeightForWidth(getWidth());
    auto topChrome = getLocalBounds().removeFromTop(chromeH);
    g.setColour(AppColours::surface);
    g.fillRect(topChrome);

    g.setColour(AppColours::border);
    g.drawHorizontalLine(kRow1Height, 0.0f, (float)getWidth());
    if (chromeH > kRow1Height + kRow2Height)
        g.drawHorizontalLine(kRow1Height + kRow2Height, 0.0f, (float)getWidth());
    g.drawHorizontalLine(chromeH - 1, 0.0f, (float)getWidth());
}

void StudioBrowserComponent::resized()
{
    auto bounds = getLocalBounds();
    const int totalW = bounds.getWidth();

    // Row 1 (32px): [Web] [Sandbox] | [<] [>] [R] | [Address Bar (flex)] | [Go] [Pop Out / Dock]
    auto row1 = bounds.removeFromTop(kRow1Height).reduced(6, 3);

    const int webW = measureButtonWidth(webSubTabButton.getButtonText(), 48, 20);
    const int sandboxW = measureButtonWidth(sandboxSubTabButton.getButtonText(), 68, 22);
    webSubTabButton.setBounds(row1.removeFromLeft(webW));
    row1.removeFromLeft(3);
    sandboxSubTabButton.setBounds(row1.removeFromLeft(sandboxW));
    row1.removeFromLeft(8);

    backButton.setBounds(row1.removeFromLeft(28));
    row1.removeFromLeft(2);
    forwardButton.setBounds(row1.removeFromLeft(28));
    row1.removeFromLeft(2);
    reloadButton.setBounds(row1.removeFromLeft(28));
    row1.removeFromLeft(8);

    const int popOutW = juce::jmax(measureButtonWidth("Pop Out", 74, 24),
                                   measureButtonWidth("Dock", 74, 24));
    const int goW = measureButtonWidth(goButton.getButtonText(), 38, 20);
    popOutButton.setBounds(row1.removeFromRight(popOutW));
    row1.removeFromRight(4);
    goButton.setBounds(row1.removeFromRight(goW));
    row1.removeFromRight(4);
    addressBar.setBounds(row1);

    // Measure DAW Bridge widths generously so ZERO button titles ever truncate
    const int samplerW = measureButtonWidth(sendToSamplerButton.getButtonText(), 118, 26);
    const int analyzeW = measureButtonWidth(analyzeRefButton.getButtonText(), 94, 26);
    const int attachW = measureButtonWidth(attachUrlButton.getButtonText(), 92, 26);
    const int askW = measureButtonWidth(askAgentButton.getButtonText(), 86, 26);
    const int bridgesTotalW = samplerW + analyzeW + attachW + askW + 20;

    int leftNeededW = 220;
    if (activeSubTab == SubTab::Web)
    {
        leftNeededW = 0;
        for (auto* btn : bookmarkButtons)
            leftNeededW += measureButtonWidth(btn->getButtonText(), 64, 24) + 4;
    }

    const bool wrapSecondRow = (totalW < (leftNeededW + bridgesTotalW + 24));

    auto layoutBridges = [&](juce::Rectangle<int> strip, bool alignRight) {
        if (alignRight)
        {
            askAgentButton.setBounds(strip.removeFromRight(askW));
            strip.removeFromRight(4);
            attachUrlButton.setBounds(strip.removeFromRight(attachW));
            strip.removeFromRight(4);
            analyzeRefButton.setBounds(strip.removeFromRight(analyzeW));
            strip.removeFromRight(4);
            sendToSamplerButton.setBounds(strip.removeFromRight(samplerW));
        }
        else
        {
            sendToSamplerButton.setBounds(strip.removeFromLeft(samplerW));
            strip.removeFromLeft(4);
            analyzeRefButton.setBounds(strip.removeFromLeft(analyzeW));
            strip.removeFromLeft(4);
            attachUrlButton.setBounds(strip.removeFromLeft(attachW));
            strip.removeFromLeft(4);
            askAgentButton.setBounds(strip.removeFromLeft(askW));
        }
    };

    auto layoutBookmarksOrStatus = [&](juce::Rectangle<int> strip) {
        if (activeSubTab == SubTab::Web)
        {
            for (auto* btn : bookmarkButtons)
            {
                const int w = measureButtonWidth(btn->getButtonText(), 64, 24);
                if (strip.getWidth() >= w)
                {
                    btn->setVisible(true);
                    btn->setBounds(strip.removeFromLeft(w));
                    strip.removeFromLeft(4);
                }
                else
                {
                    btn->setVisible(false);
                    btn->setBounds({});
                }
            }
            sandboxStatusLabel.setVisible(false);
        }
        else
        {
            for (auto* btn : bookmarkButtons)
                btn->setVisible(false);
            sandboxStatusLabel.setVisible(true);
            sandboxStatusLabel.setBounds(strip);
        }
    };

    auto row2 = bounds.removeFromTop(kRow2Height).reduced(6, 3);
    if (!wrapSecondRow)
    {
        auto bridgeStrip = row2.removeFromRight(bridgesTotalW - 8);
        row2.removeFromRight(8);
        layoutBridges(bridgeStrip, true);
        layoutBookmarksOrStatus(row2);
    }
    else
    {
        layoutBookmarksOrStatus(row2);
        auto row3 = bounds.removeFromTop(kRow3Height).reduced(6, 3);
        layoutBridges(row3, false);
    }

    // Content area
    placeholderLabel.setBounds(bounds.reduced(16));
#if JUCE_WEB_BROWSER
    if (webView != nullptr)
        webView->setBounds(bounds);
    if (sandboxView != nullptr)
        sandboxView->setBounds(bounds);
#endif
}
