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
#include "../../Audio/MpcSampleCaptureEngine.h"
#include <cmath>
#include <cstring>
#include <filesystem>

namespace
{
constexpr int kTabStripHeight = 28;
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

bool containsControlChars(const juce::String& text)
{
    for (int i = 0; i < text.length(); ++i)
    {
        const auto ch = text[i];
        if (ch < 0x20 || ch == 0x7f)
            return true;
    }
    return false;
}

bool containsParentTraversalSegment(const juce::String& rawPath)
{
    auto parts = juce::StringArray::fromTokens(rawPath, "/\\", "");
    for (const auto& seg : parts)
    {
        if (seg == "..")
            return true;
    }
    return false;
}

bool resolveCanonicalPath(const juce::File& file, juce::File& canonicalOut)
{
    std::error_code ec;
#if JUCE_WINDOWS
    std::filesystem::path p(file.getFullPathName().toWideCharPointer());
    auto canon = std::filesystem::canonical(p, ec);
    if (ec)
        return false;
    canonicalOut = juce::File(juce::String(canon.wstring().c_str()));
#else
    std::filesystem::path p(file.getFullPathName().toRawUTF8());
    auto canon = std::filesystem::canonical(p, ec);
    if (ec)
        return false;
    canonicalOut = juce::File(juce::String::fromUTF8(canon.string().c_str()));
#endif
    return true;
}

bool verifyHandoffMagicBytes(const juce::File& file, const juce::String& kind, juce::String& errorOut)
{
    const auto fileSize = file.getSize();
    if (kind == "midi")
    {
        if (fileSize < 14)
        {
            errorOut = "MIDI file too small (< 14 bytes)";
            return false;
        }
        if (fileSize > 8 * 1024 * 1024)
        {
            errorOut = "MIDI file exceeds 8 MB limit";
            return false;
        }
    }
    else if (kind == "audio")
    {
        if (fileSize < 12)
        {
            errorOut = "WAV file too small (< 12 bytes)";
            return false;
        }
        if (fileSize > 64 * 1024 * 1024)
        {
            errorOut = "WAV file exceeds 64 MB limit";
            return false;
        }
    }

    juce::FileInputStream stream(file);
    if (!stream.openedOk())
    {
        errorOut = "Unable to open handoff file for verification";
        return false;
    }

    unsigned char header[12] = {};
    const int bytesRead = stream.read(header, 12);
    if (kind == "midi")
    {
        if (bytesRead < 4 || std::memcmp(header, "MThd", 4) != 0)
        {
            errorOut = "Invalid MIDI magic bytes (expected MThd)";
            return false;
        }
        return true;
    }
    if (kind == "audio")
    {
        if (bytesRead < 12
            || std::memcmp(header, "RIFF", 4) != 0
            || std::memcmp(header + 8, "WAVE", 4) != 0)
        {
            errorOut = "Invalid WAV magic bytes (expected RIFF....WAVE)";
            return false;
        }
        return true;
    }

    errorOut = "Unsupported handoff kind";
    return false;
}

int measureButtonWidth(const juce::String& label, int minWidth = 28, int padX = 22)
{
    juce::GlyphArrangement ga;
    ga.addLineOfText(juce::Font(juce::FontOptions(13.0f)), label, 0.0f, 0.0f);
    const auto bounds = ga.getBoundingBox(0, -1, false);
    const int textW = juce::roundToInt(std::ceil(bounds.getWidth()));
    return juce::jmax(minWidth, textW + padX);
}

juce::String extractUrlHostLower(const juce::String& normalizedUrl)
{
    const int schemeEnd = normalizedUrl.indexOf("://");
    if (schemeEnd < 0)
        return {};
    const int hostStart = schemeEnd + 3;
    int hostEnd = normalizedUrl.length();
    for (int i = hostStart; i < normalizedUrl.length(); ++i)
    {
        const auto ch = normalizedUrl[i];
        if (ch == '/' || ch == '?' || ch == '#')
        {
            hostEnd = i;
            break;
        }
    }
    return normalizedUrl.substring(hostStart, hostEnd).toLowerCase();
}

juce::String extractQueryParamValue(const juce::String& query, const juce::String& keyName)
{
    auto pairs = juce::StringArray::fromTokens(query, "&", "");
    for (const auto& pair : pairs)
    {
        const int eq = pair.indexOfChar('=');
        if (eq > 0 && pair.substring(0, eq).equalsIgnoreCase(keyName))
            return pair.substring(eq + 1).trim();
    }
    return {};
}

juce::String extractCanonicalVideoKey(const juce::String& normalizedUrl)
{
    const auto trimmed = normalizedUrl.trim();
    if (trimmed.isEmpty())
        return {};

    const int hashPos = trimmed.indexOfChar('#');
    const auto beforeHash = (hashPos >= 0) ? trimmed.substring(0, hashPos) : trimmed;
    const int qPos = beforeHash.indexOfChar('?');
    const auto baseNoQuery = (qPos >= 0) ? beforeHash.substring(0, qPos) : beforeHash;
    const auto query = (qPos >= 0) ? beforeHash.substring(qPos + 1) : juce::String();

    const int schemeEnd = baseNoQuery.indexOf("://");
    if (schemeEnd < 0)
        return baseNoQuery.toLowerCase();

    const int hostStart = schemeEnd + 3;
    const int pathStart = baseNoQuery.indexOfChar(hostStart, '/');
    const auto hostLower = ((pathStart >= 0) ? baseNoQuery.substring(hostStart, pathStart)
                                             : baseNoQuery.substring(hostStart)).toLowerCase();
    const auto path = (pathStart >= 0) ? baseNoQuery.substring(pathStart) : juce::String("/");

    // YouTube /watch?v=ID -> canonical key by video ID (preserve marks across &t= / #... edits)
    if (hostLower.contains("youtube.com") && path.equalsIgnoreCase("/watch"))
    {
        const auto vid = extractQueryParamValue(query, "v");
        if (vid.isNotEmpty())
            return "youtube:watch:" + vid;
    }

    // YouTube Shorts /shorts/ID -> canonical key by Shorts ID (swipe to next Short auto-clears marks)
    if (hostLower.contains("youtube.com") && path.startsWithIgnoreCase("/shorts/"))
    {
        const auto rest = path.substring(8);
        const int nextSlash = rest.indexOfChar('/');
        const auto shortId = (nextSlash >= 0) ? rest.substring(0, nextSlash) : rest;
        if (shortId.isNotEmpty())
            return "youtube:shorts:" + shortId;
    }

    // Shortened youtu.be/ID
    if (hostLower == "youtu.be" || hostLower == "www.youtu.be")
    {
        const auto rest = path.trimCharactersAtStart("/");
        const int nextSlash = rest.indexOfChar('/');
        const auto vid = (nextSlash >= 0) ? rest.substring(0, nextSlash) : rest;
        if (vid.isNotEmpty())
            return "youtube:watch:" + vid;
    }

    return hostLower + path;
}

juce::String formatCompactMarkTime(double seconds)
{
    const double safeSec = (std::isfinite(seconds) && seconds > 0.0) ? seconds : 0.0;
    const int total = static_cast<int>(std::floor(safeSec + 0.05));
    const int hrs = total / 3600;
    const int mins = (total % 3600) / 60;
    const int secs = total % 60;
    if (hrs > 0)
        return juce::String(hrs) + ":" + juce::String(mins).paddedLeft('0', 2) + ":" + juce::String(secs).paddedLeft('0', 2);
    return juce::String(mins) + ":" + juce::String(secs).paddedLeft('0', 2);
}

#if JUCE_WEB_BROWSER
// Zero-side-effect Web sub-tab media probe: reads window.location.href and scans all <video>/<audio>
// elements, preferring the playing + viewport-visible element (handles YouTube Shorts multi-<video> carousels).
static constexpr const char* kWebMediaProbeScript = R"JS(
(function() {
  try {
    var href = String((window.location && window.location.href) ? window.location.href : '');
    var nodes = Array.prototype.slice.call(document.querySelectorAll('video, audio'));
    var vw = window.innerWidth || (document.documentElement ? document.documentElement.clientWidth : 1) || 1;
    var vh = window.innerHeight || (document.documentElement ? document.documentElement.clientHeight : 1) || 1;
    var vcx = vw * 0.5;
    var vcy = vh * 0.5;
    var best = null;
    var bestRank = -1;
    var bestDist = 1e18;
    for (var i = 0; i < nodes.length; ++i) {
      var el = nodes[i];
      if (!el) continue;
      var ct = Number(el.currentTime);
      if (!isFinite(ct) || ct < 0) ct = 0;
      var dur = Number(el.duration);
      if (!isFinite(dur) || dur < 0) dur = 0;
      var rect = el.getBoundingClientRect ? el.getBoundingClientRect() : null;
      var visible = false;
      var dist = 1e17;
      if (rect && rect.width > 4 && rect.height > 4) {
        var ix = Math.max(0, Math.min(rect.right, vw) - Math.max(rect.left, 0));
        var iy = Math.max(0, Math.min(rect.bottom, vh) - Math.max(rect.top, 0));
        visible = (ix > 4 && iy > 4);
        var cx = rect.left + rect.width * 0.5;
        var cy = rect.top + rect.height * 0.5;
        dist = Math.hypot(cx - vcx, cy - vcy);
      }
      var playing = (!el.paused && !el.ended);
      var rank = 0;
      if (playing && visible && dur > 0) rank = 4;
      else if (playing && dur > 0) rank = 3;
      else if (visible && el.readyState >= 1 && (dur > 0 || ct > 0)) rank = 2;
      else if (ct > 0 || dur > 0) rank = 1;
      else continue;
      if (rank > bestRank || (rank === bestRank && dist < bestDist)) {
        bestRank = rank;
        bestDist = dist;
        best = { hasVideo: true, currentTime: ct, duration: dur, paused: !!el.paused };
      }
    }
    if (!best) best = { hasVideo: false, currentTime: 0, duration: 0, paused: true };
    return JSON.stringify({
      href: href,
      hasVideo: best.hasVideo,
      currentTime: best.currentTime,
      duration: best.duration,
      paused: best.paused
    });
  } catch (e) {
    return JSON.stringify({ href: '', hasVideo: false, currentTime: 0, duration: 0, paused: true });
  }
})();
)JS";
#endif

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

    // Initialize default single Web tab (tab strip stays hidden while tabs.size() <= 1)
    tabs.push_back({ deriveTabTitle(currentWebUrl), currentWebUrl });
    activeTabIndex = 0;

    for (int i = 0; i < kMaxBrowserTabs; ++i)
    {
        auto& titleBtn = tabTitleButtons[static_cast<size_t>(i)];
        titleBtn.setClickingTogglesState(false);
        titleBtn.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
        titleBtn.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
        titleBtn.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
        titleBtn.onClick = [this, i]() { selectTab(i); };
        addChildComponent(titleBtn);

        auto& closeBtn = tabCloseButtons[static_cast<size_t>(i)];
        closeBtn.setButtonText("x");
        closeBtn.setTooltip("Close tab");
        closeBtn.setClickingTogglesState(false);
        closeBtn.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
        closeBtn.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
        closeBtn.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
        closeBtn.onClick = [this, i]() { closeTab(i); };
        addChildComponent(closeBtn);
    }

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

    // Sandbox status banner (visible inline on the single 32px Sandbox header row)
    sandboxStatusLabel.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
    sandboxStatusLabel.setColour(juce::Label::textColourId, AppColours::secondary);
    sandboxStatusLabel.setJustificationType(juce::Justification::centredLeft);
    sandboxStatusLabel.setMinimumHorizontalScale(0.75f);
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

    setupBridgeBtn(markInButton, AppColours::surfaceAlt,
                   "Mark section Start (In) from live video playback time (Shift-click or right-click to clear)",
                   [this]() {
                       const bool clearReq = juce::ModifierKeys::getCurrentModifiersRealtime().isShiftDown();
                       if (clearReq)
                           performMarkIn(true);
                       else
                           probeMediaThenRun([this]() { performMarkIn(false); });
                   });
    markInButton.addMouseListener(this, false);

    setupBridgeBtn(markOutButton, AppColours::surfaceAlt,
                   "Mark section End (Out) from live video playback time (Shift-click or right-click to clear)",
                   [this]() {
                       const bool clearReq = juce::ModifierKeys::getCurrentModifiersRealtime().isShiftDown();
                       if (clearReq)
                           performMarkOut(true);
                       else
                           probeMediaThenRun([this]() { performMarkOut(false); });
                   });
    markOutButton.addMouseListener(this, false);

    setupBridgeBtn(sendToSamplerButton, AppColours::surfaceRaised,
                   "Send current URL & live timestamp (or In/Out marks) to 16-Pad Live Sampler",
                   [this]() {
                       probeMediaThenRun([this]() { performSendToSampler(); });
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
    lastCanonicalVideoKey = extractCanonicalVideoKey(currentWebUrl);
    updateSamplerMarkButtonAppearance(false);
    updateTabStripAppearance();
    updateSubTabAppearance();
    updateAttachButtonAppearance();
    updateSandboxStatusBanner();

    // INVARIANT: Strictly zero WebView2 instances created on construction!
    jassert(!webInstanceCreated && !sandboxInstanceCreated);
}

StudioBrowserComponent::~StudioBrowserComponent()
{
    stopTimer();
    markInButton.removeMouseListener(this);
    markOutButton.removeMouseListener(this);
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
    sandboxBridgeReady = false;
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
        kWebMediaProbeScript,
        [safeThis](juce::WebBrowserComponent::EvaluationResult result) {
            if (safeThis == nullptr)
                return;
            safeThis->spaPollInFlight = false;
            if (const auto* val = result.getResult())
            {
                if (val->isString())
                    safeThis->applyMediaProbeJson(val->toString());
                else if (val->isObject())
                    safeThis->applyMediaProbeJson(juce::JSON::toString(*val, true));
            }
        });
#endif
}

void StudioBrowserComponent::applyMediaProbeJson(const juce::String& jsonText)
{
    const auto trimmed = jsonText.trim();
    if (trimmed.isEmpty())
        return;

    auto parsed = juce::JSON::parse(trimmed);
    auto* obj = parsed.getDynamicObject();
    if (obj == nullptr)
    {
        // Backward compatibility if raw URL string passed
        syncLiveWebUrlFromBrowser(trimmed);
        return;
    }

    const auto href = obj->getProperty("href").toString().trim();
    if (href.isNotEmpty())
        syncLiveWebUrlFromBrowser(href);

    LiveMediaSnapshot snap;
    snap.href = href.isNotEmpty() ? currentWebUrl : lastMediaSnapshot.href;
    snap.hasVideo = (bool)obj->getProperty("hasVideo");
    const double rawTime = (double)obj->getProperty("currentTime");
    const double rawDur = (double)obj->getProperty("duration");
    snap.currentTime = (std::isfinite(rawTime) && rawTime > 0.0) ? rawTime : 0.0;
    snap.duration = (std::isfinite(rawDur) && rawDur > 0.0) ? rawDur : 0.0;
    snap.paused = obj->hasProperty("paused") ? (bool)obj->getProperty("paused") : true;
    lastMediaSnapshot = snap;
}

void StudioBrowserComponent::probeMediaThenRun(std::function<void()> action)
{
    if (!action)
        return;

#if JUCE_WEB_BROWSER
    if (activeSubTab == SubTab::Web && webView != nullptr && browserActivated)
    {
        juce::Component::SafePointer<StudioBrowserComponent> safeThis(this);
        webView->evaluateJavascript(
            kWebMediaProbeScript,
            [safeThis, action = std::move(action)](juce::WebBrowserComponent::EvaluationResult result) {
                if (safeThis == nullptr)
                    return;
                if (const auto* val = result.getResult())
                {
                    if (val->isString())
                        safeThis->applyMediaProbeJson(val->toString());
                    else if (val->isObject())
                        safeThis->applyMediaProbeJson(juce::JSON::toString(*val, true));
                }
                action();
            });
        return;
    }
#endif

    action();
}

double StudioBrowserComponent::getActiveMediaTimestampOrUrlStart() const
{
    if (lastMediaSnapshot.hasVideo)
        return juce::jmax(0.0, std::round(lastMediaSnapshot.currentTime * 10.0) * 0.1);
    return mmg::MpcSampleCaptureEngine::extractUrlStartSeconds(getCurrentUrl());
}

void StudioBrowserComponent::performMarkIn(bool clearMark)
{
    if (clearMark)
    {
        hasMarkedIn = false;
        markedInSeconds = 0.0;
    }
    else
    {
        markedInSeconds = getActiveMediaTimestampOrUrlStart();
        hasMarkedIn = true;
        if (hasMarkedOut && markedOutSeconds <= markedInSeconds)
        {
            hasMarkedOut = false;
            markedOutSeconds = 0.0;
        }
    }
    updateSamplerMarkButtonAppearance(true);
}

void StudioBrowserComponent::performMarkOut(bool clearMark)
{
    if (clearMark)
    {
        hasMarkedOut = false;
        markedOutSeconds = 0.0;
    }
    else
    {
        markedOutSeconds = getActiveMediaTimestampOrUrlStart();
        hasMarkedOut = true;
    }
    updateSamplerMarkButtonAppearance(true);
}

void StudioBrowserComponent::performSendToSampler()
{
    const auto sel = resolveCurrentSamplerSelection();
    if (sel.url.isEmpty())
        return;

    if (onSendSelectionToSamplerRequested)
        onSendSelectionToSamplerRequested(sel);
    if (onSendToSamplerRequested)
        onSendToSamplerRequested(sel.url);
}

void StudioBrowserComponent::clearSamplerInOutMarks(bool relayout)
{
    if (!hasMarkedIn && !hasMarkedOut)
        return;
    hasMarkedIn = false;
    hasMarkedOut = false;
    markedInSeconds = 0.0;
    markedOutSeconds = 0.0;
    updateSamplerMarkButtonAppearance(relayout);
}

void StudioBrowserComponent::updateSamplerMarkButtonAppearance(bool relayout)
{
    const juce::String nextIn = hasMarkedIn
        ? ("In " + formatCompactMarkTime(markedInSeconds))
        : juce::String("In");
    const juce::String nextOut = hasMarkedOut
        ? ("Out " + formatCompactMarkTime(markedOutSeconds))
        : juce::String("Out");

    const bool changed = (markInButton.getButtonText() != nextIn)
                      || (markOutButton.getButtonText() != nextOut);

    markInButton.setButtonText(nextIn);
    markInButton.setColour(juce::TextButton::buttonColourId,
                           hasMarkedIn ? AppColours::mpcAccent.withAlpha(0.28f) : AppColours::surfaceAlt);
    markInButton.setColour(juce::TextButton::textColourOffId,
                           hasMarkedIn ? AppColours::mpcAccentStrong : AppColours::textSecondary);

    markOutButton.setButtonText(nextOut);
    markOutButton.setColour(juce::TextButton::buttonColourId,
                            hasMarkedOut ? AppColours::mpcAmber.withAlpha(0.28f) : AppColours::surfaceAlt);
    markOutButton.setColour(juce::TextButton::textColourOffId,
                            hasMarkedOut ? AppColours::mpcAmber : AppColours::textSecondary);

    if (relayout && changed && getWidth() > 0 && getHeight() > 0)
        resized();
    markInButton.repaint();
    markOutButton.repaint();
}

StudioBrowserComponent::SamplerCaptureSelection StudioBrowserComponent::resolveCurrentSamplerSelection() const
{
    SamplerCaptureSelection sel;
    sel.url = getCurrentUrl().trim();

    const double videoDur = (lastMediaSnapshot.hasVideo && lastMediaSnapshot.duration > 0.0)
        ? lastMediaSnapshot.duration
        : 0.0;
    sel.videoDurationSeconds = videoDur;

    auto computeDefaultDur = [videoDur](double startSec) -> double
    {
        if (videoDur > startSec + 0.05)
        {
            const double remaining = videoDur - startSec;
            return juce::jlimit(2.0, mmg::MpcSampleCaptureEngine::kMaxCaptureSeconds, juce::jmin(30.0, remaining));
        }
        return 30.0;
    };

    // (1) Both In & Out marked (Out > In)
    if (hasMarkedIn && hasMarkedOut && markedOutSeconds > markedInSeconds)
    {
        sel.startSeconds = juce::jmax(0.0, markedInSeconds);
        sel.durationSeconds = juce::jlimit(2.0, mmg::MpcSampleCaptureEngine::kMaxCaptureSeconds,
                                           markedOutSeconds - markedInSeconds);
        sel.hasExplicitStart = true;
        sel.hasExplicitDuration = true;
        return sel;
    }

    // (2) Only In marked
    if (hasMarkedIn)
    {
        sel.startSeconds = juce::jmax(0.0, markedInSeconds);
        sel.durationSeconds = computeDefaultDur(sel.startSeconds);
        sel.hasExplicitStart = true;
        sel.hasExplicitDuration = (videoDur > sel.startSeconds + 0.05);
        return sel;
    }

    // (3) Neither marked & live video currentTime > 0.5s
    if (lastMediaSnapshot.hasVideo && lastMediaSnapshot.currentTime > 0.5)
    {
        sel.startSeconds = std::round(lastMediaSnapshot.currentTime * 10.0) * 0.1;
        sel.durationSeconds = computeDefaultDur(sel.startSeconds);
        sel.hasExplicitStart = true;
        sel.hasExplicitDuration = (videoDur > sel.startSeconds + 0.05);
        return sel;
    }

    // (4) URL ?t= / &t= / #t= / start=
    const double urlStart = mmg::MpcSampleCaptureEngine::extractUrlStartSeconds(sel.url);
    if (urlStart > 0.0)
    {
        sel.startSeconds = urlStart;
        sel.durationSeconds = computeDefaultDur(sel.startSeconds);
        sel.hasExplicitStart = true;
        sel.hasExplicitDuration = (videoDur > sel.startSeconds + 0.05);
        return sel;
    }

    // (5) Fallback: 0.0 + min(30.0, videoDuration)
    sel.startSeconds = 0.0;
    sel.durationSeconds = computeDefaultDur(0.0);
    sel.hasExplicitStart = false;
    sel.hasExplicitDuration = (videoDur > 0.05 && videoDur < 30.0);
    return sel;
}

void StudioBrowserComponent::injectMediaProbeJsonForTest(const juce::String& jsonText)
{
    applyMediaProbeJson(jsonText);
}

void StudioBrowserComponent::triggerMarkInForTest()
{
    performMarkIn(false);
}

void StudioBrowserComponent::triggerMarkOutForTest()
{
    performMarkOut(false);
}

void StudioBrowserComponent::triggerSendToSamplerForTest()
{
    performSendToSampler();
}

void StudioBrowserComponent::mouseDown(const juce::MouseEvent& event)
{
    if (event.mods.isRightButtonDown())
    {
        if (event.originalComponent == &markInButton)
        {
            performMarkIn(true);
            return;
        }
        if (event.originalComponent == &markOutButton)
        {
            performMarkOut(true);
            return;
        }
    }
    juce::Component::mouseDown(event);
}

bool StudioBrowserComponent::syncLiveWebUrlFromBrowser(const juce::String& liveUrl)
{
    bool safe = false;
    const auto normalized = normalizeUrl(liveUrl, safe);
    if (!safe || normalized.isEmpty())
        return false;

    const auto nextCanonical = extractCanonicalVideoKey(normalized);
    if (lastCanonicalVideoKey.isNotEmpty() && nextCanonical != lastCanonicalVideoKey)
    {
        clearSamplerInOutMarks(true);
        lastMediaSnapshot = {};
    }
    lastCanonicalVideoKey = nextCanonical;

    const bool urlChanged = (normalized != currentWebUrl);
    currentWebUrl = normalized;
    syncActiveTabUrl(normalized, true);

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
    const auto nextCanonical = extractCanonicalVideoKey(normalized);
    if (lastCanonicalVideoKey.isNotEmpty() && nextCanonical != lastCanonicalVideoKey)
    {
        clearSamplerInOutMarks(true);
        lastMediaSnapshot = {};
    }
    lastCanonicalVideoKey = nextCanonical;

    currentWebUrl = normalized;
    syncActiveTabUrl(normalized, true);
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

juce::String StudioBrowserComponent::deriveTabTitle(const juce::String& normalizedUrl,
                                                    const juce::String& explicitTitle)
{
    const auto trimmedTitle = explicitTitle.trim();
    if (trimmedTitle.isNotEmpty())
        return trimmedTitle.substring(0, 48);

    auto host = extractUrlHostLower(normalizedUrl);
    if (host.startsWith("www."))
        host = host.substring(4);

    if (host == "youtube.com" || host == "youtu.be" || host == "m.youtube.com")
        return "YouTube";
    if (host == "splice.com")
        return "Splice";
    if (host == "freesound.org")
        return "Freesound";
    if (host.startsWith("127.0.0.1:") || host.startsWith("localhost:"))
        return "Apollo Local";
    if (host.isNotEmpty())
        return host.substring(0, 48);

    return "Tab";
}

void StudioBrowserComponent::syncActiveTabUrl(const juce::String& normalizedUrl, bool updateTitleOnHostChange)
{
    if (tabs.empty())
    {
        tabs.push_back({ deriveTabTitle(normalizedUrl), normalizedUrl });
        activeTabIndex = 0;
        return;
    }

    activeTabIndex = juce::jlimit(0, static_cast<int>(tabs.size()) - 1, activeTabIndex);
    auto& tab = tabs[static_cast<size_t>(activeTabIndex)];
    const auto prevHost = extractUrlHostLower(tab.url);
    const auto nextHost = extractUrlHostLower(normalizedUrl);
    tab.url = normalizedUrl;
    if (tab.title.isEmpty() || (updateTitleOnHostChange && nextHost.isNotEmpty() && nextHost != prevHost))
        tab.title = deriveTabTitle(normalizedUrl);

    if (tabs.size() > 1)
        updateTabStripAppearance();
}

void StudioBrowserComponent::updateTabStripAppearance()
{
    const bool showStrip = isTabStripVisible();
    const int count = juce::jmin(static_cast<int>(tabs.size()), kMaxBrowserTabs);

    for (int i = 0; i < kMaxBrowserTabs; ++i)
    {
        auto& titleBtn = tabTitleButtons[static_cast<size_t>(i)];
        auto& closeBtn = tabCloseButtons[static_cast<size_t>(i)];
        const bool visible = showStrip && (i < count);
        titleBtn.setVisible(visible);
        closeBtn.setVisible(visible);

        if (!visible)
            continue;

        const auto& tab = tabs[static_cast<size_t>(i)];
        const bool isActive = (i == activeTabIndex);
        juce::String displayLabel = tab.title.isNotEmpty() ? tab.title : deriveTabTitle(tab.url);
        if (displayLabel.length() > 24)
            displayLabel = displayLabel.substring(0, 21) + "...";

        titleBtn.setButtonText(displayLabel);
        titleBtn.setTooltip(tab.title.isNotEmpty() ? (tab.title + " - " + tab.url) : tab.url);
        titleBtn.setColour(juce::TextButton::buttonColourId,
                           isActive ? AppColours::primary.withAlpha(0.85f) : AppColours::surfaceAlt);
        titleBtn.setColour(juce::TextButton::textColourOffId,
                           isActive ? juce::Colours::white : AppColours::textSecondary);

        closeBtn.setColour(juce::TextButton::buttonColourId,
                           isActive ? AppColours::primary.darker(0.25f) : AppColours::surfaceAlt.darker(0.12f));
        closeBtn.setColour(juce::TextButton::textColourOffId,
                           isActive ? juce::Colours::white : AppColours::textSecondary);
    }
}

bool StudioBrowserComponent::openUrlInNewTab(const juce::String& url, const juce::String& title)
{
    bool safe = false;
    const auto normalized = normalizeUrl(url, safe);
    if (!safe || normalized.isEmpty()
        || (!normalized.startsWithIgnoreCase("https://")
            && !normalized.startsWithIgnoreCase("http://")))
    {
        lastErrorMessage = "Blocked unsafe or invalid URL: " + url.trim().substring(0, 80);
        if (onStatusMessage)
            onStatusMessage(lastErrorMessage, true);
        return false;
    }

    lastErrorMessage.clear();

    if (tabs.empty())
    {
        tabs.push_back({ deriveTabTitle(currentWebUrl), currentWebUrl });
        activeTabIndex = 0;
    }
    else
    {
        activeTabIndex = juce::jlimit(0, static_cast<int>(tabs.size()) - 1, activeTabIndex);
        if (currentWebUrl.isNotEmpty())
            tabs[static_cast<size_t>(activeTabIndex)].url = currentWebUrl;
    }

    // If exact URL is already open, activate that tab instead of duplicating.
    for (int i = 0; i < static_cast<int>(tabs.size()); ++i)
    {
        if (tabs[static_cast<size_t>(i)].url == normalized)
        {
            if (title.trim().isNotEmpty())
                tabs[static_cast<size_t>(i)].title = deriveTabTitle(normalized, title);
            selectTab(i);
            return true;
        }
    }

    // Enforce tab cap while preserving tab 0 (user's primary workspace tab).
    if (static_cast<int>(tabs.size()) >= kMaxBrowserTabs)
    {
        const int evictIndex = (tabs.size() > 1) ? 1 : 0;
        tabs.erase(tabs.begin() + evictIndex);
        if (activeTabIndex > evictIndex)
            --activeTabIndex;
        else if (activeTabIndex >= static_cast<int>(tabs.size()))
            activeTabIndex = juce::jmax(0, static_cast<int>(tabs.size()) - 1);
    }

    tabs.push_back({ deriveTabTitle(normalized, title), normalized });
    activeTabIndex = static_cast<int>(tabs.size()) - 1;

    if (activeSubTab != SubTab::Web)
        activeSubTab = SubTab::Web;

    const auto nextCanonical = extractCanonicalVideoKey(normalized);
    if (lastCanonicalVideoKey.isNotEmpty() && nextCanonical != lastCanonicalVideoKey)
    {
        clearSamplerInOutMarks(false);
        lastMediaSnapshot = {};
    }
    lastCanonicalVideoKey = nextCanonical;

    currentWebUrl = normalized;
    addressBar.setText(currentWebUrl, juce::dontSendNotification);

#if JUCE_WEB_BROWSER
    if (browserActivated && !pendingReattachOnShow)
    {
        ensureWebInstanceCreated();
        if (webView != nullptr)
            webView->goToURL(currentWebUrl);
    }
#endif

    updateTabStripAppearance();
    updateSubTabAppearance();
    updateActivePollTimer();
    notifyAttachedUrlIfEnabled();
    resized();
    repaint();
    return true;
}

juce::String StudioBrowserComponent::getActiveTabUrl() const
{
    if (activeTabIndex >= 0 && activeTabIndex < static_cast<int>(tabs.size()))
        return tabs[static_cast<size_t>(activeTabIndex)].url;
    return currentWebUrl;
}

juce::String StudioBrowserComponent::getActiveTabTitle() const
{
    if (activeTabIndex >= 0 && activeTabIndex < static_cast<int>(tabs.size()))
        return tabs[static_cast<size_t>(activeTabIndex)].title;
    return {};
}

juce::String StudioBrowserComponent::getTabTitle(int index) const
{
    if (index >= 0 && index < static_cast<int>(tabs.size()))
        return tabs[static_cast<size_t>(index)].title;
    return {};
}

juce::String StudioBrowserComponent::getTabUrl(int index) const
{
    if (index >= 0 && index < static_cast<int>(tabs.size()))
        return tabs[static_cast<size_t>(index)].url;
    return {};
}

bool StudioBrowserComponent::isTabStripVisible() const noexcept
{
    return activeSubTab == SubTab::Web && tabs.size() > 1;
}

void StudioBrowserComponent::selectTab(int index)
{
    if (index < 0 || index >= static_cast<int>(tabs.size()))
        return;

    activeTabIndex = index;
    const auto targetUrl = tabs[static_cast<size_t>(activeTabIndex)].url;

    if (activeSubTab != SubTab::Web)
        activeSubTab = SubTab::Web;

    const bool urlChanged = (targetUrl != currentWebUrl);
    const auto nextCanonical = extractCanonicalVideoKey(targetUrl);
    if (lastCanonicalVideoKey.isNotEmpty() && nextCanonical != lastCanonicalVideoKey)
    {
        clearSamplerInOutMarks(false);
        lastMediaSnapshot = {};
    }
    lastCanonicalVideoKey = nextCanonical;

    currentWebUrl = targetUrl;
    addressBar.setText(currentWebUrl, juce::dontSendNotification);

#if JUCE_WEB_BROWSER
    if (browserActivated && !pendingReattachOnShow)
    {
        ensureWebInstanceCreated();
        if (webView != nullptr && targetUrl.isNotEmpty())
            webView->goToURL(targetUrl);
    }
#endif

    updateTabStripAppearance();
    updateSubTabAppearance();
    updateActivePollTimer();
    if (urlChanged)
        notifyAttachedUrlIfEnabled();
    resized();
    repaint();
}

void StudioBrowserComponent::closeTab(int index)
{
    if (tabs.size() <= 1)
        return;
    if (index < 0 || index >= static_cast<int>(tabs.size()))
        return;

    const bool wasActive = (index == activeTabIndex);
    tabs.erase(tabs.begin() + index);

    if (index < activeTabIndex)
        --activeTabIndex;
    else if (activeTabIndex >= static_cast<int>(tabs.size()))
        activeTabIndex = static_cast<int>(tabs.size()) - 1;

    if (wasActive)
    {
        selectTab(activeTabIndex);
        return;
    }

    updateTabStripAppearance();
    updateSubTabAppearance();
    resized();
    repaint();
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

//==============================================================================
juce::File StudioBrowserComponent::validateSandboxHandoffFile(const juce::File& sandboxDir,
                                                              const juce::String& rawPath,
                                                              const juce::String& expectedKind,
                                                              juce::String* errorOut)
{
    auto fail = [&](const juce::String& msg) -> juce::File {
        if (errorOut != nullptr)
            *errorOut = msg;
        return {};
    };

    const auto kind = expectedKind.trim().toLowerCase();
    if (kind != "midi" && kind != "audio")
        return fail("Unsupported handoff kind: " + expectedKind);

    if (containsControlChars(rawPath))
        return fail("Control characters are not allowed in handoff path");

    const auto trimmed = rawPath.trim();
    if (trimmed.isEmpty())
        return fail("Empty handoff file path");

    if (containsParentTraversalSegment(trimmed))
        return fail("Path traversal ('..') is blocked");

    if (sandboxDir == juce::File() || sandboxDir.getFullPathName().trim().isEmpty())
        return fail("Sandbox directory is not configured");

    const auto handoffDir = sandboxDir.getChildFile("handoff");
    if (!handoffDir.isDirectory())
        return fail("Sandbox handoff directory does not exist");

    juce::File canonicalHandoffDir;
    if (!resolveCanonicalPath(handoffDir, canonicalHandoffDir) || !canonicalHandoffDir.isDirectory())
        return fail("Failed to canonicalize sandbox handoff directory");

    juce::File candidate;
    if (juce::File::isAbsolutePath(trimmed))
        candidate = juce::File(trimmed);
    else
        candidate = handoffDir.getChildFile(trimmed);

    // Reject symlinks escaping handoff (also double-checked via canonical path below)
    if (candidate.isSymbolicLink())
    {
        const auto target = candidate.getLinkedTarget();
        juce::File canonicalTarget;
        if (!resolveCanonicalPath(target, canonicalTarget) || !canonicalTarget.isAChildOf(canonicalHandoffDir))
            return fail("Symlink escapes sandbox handoff directory");
    }

    if (!candidate.existsAsFile())
        return fail("Handoff file does not exist: " + candidate.getFileName());

    juce::File canonicalCandidate;
    if (!resolveCanonicalPath(candidate, canonicalCandidate) || !canonicalCandidate.existsAsFile())
        return fail("Failed to resolve canonical handoff path");

    // Strict canonical containment inside <sandboxDir>/handoff
    if (canonicalCandidate == canonicalHandoffDir || !canonicalCandidate.isAChildOf(canonicalHandoffDir))
        return fail("Handoff path escapes sandbox handoff directory");

    // Verify extension on BOTH requested path and canonical resolved target
    auto extAllowed = [&](const juce::String& extLower) {
        if (kind == "midi")
            return extLower == ".mid" || extLower == ".midi";
        return extLower == ".wav";
    };

    const auto rawExt = candidate.getFileExtension().toLowerCase();
    const auto canonicalExt = canonicalCandidate.getFileExtension().toLowerCase();
    if (!extAllowed(rawExt) || !extAllowed(canonicalExt))
    {
        return fail(kind == "midi"
                        ? ("Blocked non-MIDI extension: " + canonicalExt)
                        : ("Blocked non-WAV extension: " + canonicalExt));
    }

    juce::String magicErr;
    if (!verifyHandoffMagicBytes(canonicalCandidate, kind, magicErr))
        return fail(magicErr);

    if (errorOut != nullptr)
        errorOut->clear();
    return canonicalCandidate;
}

juce::File StudioBrowserComponent::validateSandboxHandoffFile(const juce::String& rawPath,
                                                              const juce::String& expectedKind,
                                                              juce::String* errorOut) const
{
    if (hostInfo.sandboxDir.trim().isEmpty())
    {
        if (errorOut != nullptr)
            *errorOut = "Sandbox directory is not configured";
        return {};
    }
    return validateSandboxHandoffFile(juce::File(hostInfo.sandboxDir), rawPath, expectedKind, errorOut);
}

void StudioBrowserComponent::sendSandboxCommand(const juce::String& command, const juce::var& extraPayload)
{
    const auto normCmd = command.trim().toLowerCase();
    if (normCmd.isEmpty())
        return;

    juce::DynamicObject::Ptr cmdObj = new juce::DynamicObject();
    if (auto* extraObj = extraPayload.getDynamicObject())
    {
        for (const auto& prop : extraObj->getProperties())
            cmdObj->setProperty(prop.name, prop.value);
    }

    ++sandboxCommandNonceCounter;
    cmdObj->setProperty("command", normCmd);
    cmdObj->setProperty("nonce", "apollo-cmd-" + juce::String(sandboxCommandNonceCounter));

    lastSandboxCommand = juce::var(cmdObj.get());
    ++sandboxCommandDispatchCount;

#if JUCE_WEB_BROWSER
    if (sandboxView != nullptr)
    {
        sandboxView->emitEventIfBrowserIsVisible("apollo_sandbox_command", lastSandboxCommand);
        const auto cmdJson = juce::JSON::toString(lastSandboxCommand, true);
        sandboxView->evaluateJavascript(
            "window.ApolloSandboxBridge && typeof window.ApolloSandboxBridge.onHostCommand === 'function' "
            "&& window.ApolloSandboxBridge.onHostCommand(" + cmdJson + ");");
    }
#endif
}

void StudioBrowserComponent::pauseSandboxForAudioRecording(bool recording)
{
    if (pausedForAudioRecording == recording)
        return;

    pausedForAudioRecording = recording;

    if (sandboxInstanceCreated || sandboxBridgeReady)
    {
        juce::DynamicObject::Ptr payload = new juce::DynamicObject();
        payload->setProperty("recording", recording);
        sendSandboxCommand("pause_for_recording", juce::var(payload.get()));
    }

    updateSandboxStatusBanner();
    repaint();

    if (sandboxInstanceCreated || sandboxBridgeReady)
    {
        if (onStatusMessage)
        {
            onStatusMessage(recording
                                ? "Sandbox paused during active audio recording"
                                : "Sandbox resumed after audio recording",
                            false);
        }
    }

    if (!recording && sandboxBridgeReady && pendingSandboxScript.valid)
        flushPendingSandboxScript();
}

bool StudioBrowserComponent::runSandboxScript(const juce::String& title,
                                              const juce::String& script,
                                              int timeoutSeconds)
{
    if (script.trim().isEmpty())
    {
        lastErrorMessage = "Rejected empty sandbox script";
        if (onStatusMessage)
            onStatusMessage(lastErrorMessage, true);
        return false;
    }

    if (script.length() > 4000)
    {
        lastErrorMessage = "Rejected sandbox script exceeding 4000 char limit";
        if (onStatusMessage)
            onStatusMessage(lastErrorMessage, true);
        return false;
    }

    const int clampedTimeout = juce::jlimit(1, 30, timeoutSeconds);
    const juce::String resolvedTitle = title.trim().isNotEmpty()
        ? title.trim().substring(0, 120)
        : juce::String("Sandbox Script");

    lastErrorMessage.clear();
    setSubTab(SubTab::Sandbox);
    if (!browserActivated)
        activateBrowser();

    if (pausedForAudioRecording || !sandboxBridgeReady)
    {
        pendingSandboxScript.valid = true;
        pendingSandboxScript.title = resolvedTitle;
        pendingSandboxScript.script = script;
        pendingSandboxScript.timeoutSeconds = clampedTimeout;
        updateSandboxStatusBanner();
        if (onStatusMessage)
        {
            onStatusMessage(pausedForAudioRecording
                                ? ("Sandbox script queued until audio recording stops: " + resolvedTitle)
                                : ("Sandbox booting - queued script: " + resolvedTitle),
                            false);
        }
        return true;
    }

    pendingSandboxScript = {};
    juce::DynamicObject::Ptr payload = new juce::DynamicObject();
    payload->setProperty("title", resolvedTitle);
    payload->setProperty("script", script);
    payload->setProperty("timeout_s", clampedTimeout);
    payload->setProperty("network", "offline");
    sendSandboxCommand("run_script", juce::var(payload.get()));

    updateSandboxStatusBanner();
    if (onStatusMessage)
        onStatusMessage("Running sandbox script: " + resolvedTitle, false);
    return true;
}

void StudioBrowserComponent::flushPendingSandboxScript()
{
    if (!pendingSandboxScript.valid || !sandboxBridgeReady || pausedForAudioRecording)
        return;

    const auto queued = pendingSandboxScript;
    pendingSandboxScript = {};

    juce::DynamicObject::Ptr payload = new juce::DynamicObject();
    payload->setProperty("title", queued.title);
    payload->setProperty("script", queued.script);
    payload->setProperty("timeout_s", juce::jlimit(1, 30, queued.timeoutSeconds));
    payload->setProperty("network", "offline");
    sendSandboxCommand("run_script", juce::var(payload.get()));

    updateSandboxStatusBanner();
    if (onStatusMessage)
        onStatusMessage("Running queued sandbox script: " + queued.title, false);
}

void StudioBrowserComponent::stopSandboxExecution()
{
    pendingSandboxScript = {};
    sendSandboxCommand("stop");
    updateSandboxStatusBanner();
    if (onStatusMessage)
        onStatusMessage("Stopped sandbox execution", false);
}

void StudioBrowserComponent::resetSandbox()
{
    pendingSandboxScript = {};
    sendSandboxCommand("reset");
    updateSandboxStatusBanner();
    if (onStatusMessage)
        onStatusMessage("Reset sandbox session", false);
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
            if (pausedForAudioRecording)
            {
                juce::DynamicObject::Ptr pausePayload = new juce::DynamicObject();
                pausePayload->setProperty("recording", true);
                sendSandboxCommand("pause_for_recording", juce::var(pausePayload.get()));
            }
            else if (pendingSandboxScript.valid)
            {
                flushPendingSandboxScript();
            }
            return;
        }

        updateSubTabAppearance();
        updateSandboxStatusBanner();
        resized();
        if (onStatusMessage)
            onStatusMessage("Sandbox WebView2 bridge connected", false);

        if (pausedForAudioRecording)
        {
            juce::DynamicObject::Ptr pausePayload = new juce::DynamicObject();
            pausePayload->setProperty("recording", true);
            sendSandboxCommand("pause_for_recording", juce::var(pausePayload.get()));
        }
        else if (pendingSandboxScript.valid)
        {
            flushPendingSandboxScript();
        }
        return;
    }

    if (id == "ask_agent")
    {
        juce::String note;
        if (obj != nullptr)
        {
            note = obj->getProperty("text").toString().trim();
            if (note.isEmpty())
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
        const juce::String expectedKind = (id == "midi_handoff") ? "midi" : "audio";
        const bool hasPathOrFilename = (obj != nullptr)
            && (obj->hasProperty("path") || obj->hasProperty("filename"));

        juce::String rawPath;
        if (obj != nullptr)
        {
            rawPath = obj->getProperty("path").toString().trim();
            if (rawPath.isEmpty())
                rawPath = obj->getProperty("filename").toString().trim();
        }

        // Preserve backward compatibility for legacy Slice 3 telemetry-only payloads (e.g. {"notes":16})
        // that carry neither path nor filename. Strict validated file callbacks are NEVER invoked.
        if (!hasPathOrFilename)
        {
            if (onSandboxHandoff)
                onSandboxHandoff(id, payload);
            if (onStatusMessage)
                onStatusMessage("Sandbox handoff received: " + id, false);
            return;
        }

        juce::String validationError;
        const auto validatedFile = validateSandboxHandoffFile(rawPath, expectedKind, &validationError);
        if (!validatedFile.existsAsFile())
        {
            lastErrorMessage = "Blocked sandbox " + expectedKind + " handoff: " + validationError;
            if (onStatusMessage)
                onStatusMessage(lastErrorMessage, true);
            return;
        }

        lastErrorMessage.clear();
        lastValidatedHandoffFile = validatedFile;

        if (expectedKind == "midi" && onSandboxMidiHandoff)
            onSandboxMidiHandoff(validatedFile);
        else if (expectedKind == "audio" && onSandboxAudioHandoff)
            onSandboxAudioHandoff(validatedFile);

        if (onSandboxHandoff)
            onSandboxHandoff(id, payload);

        if (onStatusMessage)
            onStatusMessage("Sandbox " + expectedKind.toUpperCase() + " handoff accepted: " + validatedFile.getFileName(), false);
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

    const juce::String nextSandboxLabel = sandboxIsolatedOk ? "Sandbox [OK]" : "Sandbox";
    const bool sandboxLabelChanged = (sandboxSubTabButton.getButtonText() != nextSandboxLabel);
    sandboxSubTabButton.setButtonText(nextSandboxLabel);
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

    // Declutter Sandbox sub-tab: hide all Web navigation, URL bar, bookmarks, and Web DAW bridges
    backButton.setVisible(isWeb);
    forwardButton.setVisible(isWeb);
    reloadButton.setVisible(isWeb);
    addressBar.setVisible(isWeb);
    addressBar.setReadOnly(!isWeb);
    if (!addressBar.hasKeyboardFocus(true))
        addressBar.setText(isWeb ? currentWebUrl : getCurrentUrl(), juce::dontSendNotification);
    goButton.setVisible(isWeb);
    goButton.setEnabled(isWeb);

    for (auto* btn : bookmarkButtons)
        btn->setVisible(isWeb);
    markInButton.setVisible(isWeb);
    markOutButton.setVisible(isWeb);
    sendToSamplerButton.setVisible(isWeb);
    analyzeRefButton.setVisible(isWeb);
    attachUrlButton.setVisible(isWeb);
    askAgentButton.setVisible(isWeb);
    sandboxStatusLabel.setVisible(!isWeb);
    updateTabStripAppearance();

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

    if (sandboxLabelChanged && getWidth() > 0 && getHeight() > 0)
        resized();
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
    if (pausedForAudioRecording)
    {
        sandboxStatusLabel.setColour(juce::Label::textColourId, AppColours::warning);
        sandboxStatusLabel.setText("Sandbox paused during active audio recording", juce::dontSendNotification);
        return;
    }

    sandboxStatusLabel.setColour(juce::Label::textColourId, AppColours::secondary);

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

    if (pendingSandboxScript.valid)
        status << " | Queued: " << pendingSandboxScript.title;

    if (hostInfo.sandboxOrigin.isNotEmpty())
        status << " | " << hostInfo.sandboxOrigin;

    sandboxStatusLabel.setText(status, juce::dontSendNotification);
}

bool StudioBrowserComponent::areWebNavigationControlsVisible() const noexcept
{
    return backButton.isVisible()
        || forwardButton.isVisible()
        || reloadButton.isVisible()
        || addressBar.isVisible()
        || goButton.isVisible();
}

bool StudioBrowserComponent::areWebDawBridgeButtonsVisible() const noexcept
{
    return markInButton.isVisible()
        || markOutButton.isVisible()
        || sendToSamplerButton.isVisible()
        || analyzeRefButton.isVisible()
        || attachUrlButton.isVisible()
        || askAgentButton.isVisible();
}

bool StudioBrowserComponent::areSamplerMarkButtonsVisible() const noexcept
{
    return markInButton.isVisible() && markOutButton.isVisible();
}

juce::Rectangle<int> StudioBrowserComponent::getContentViewportBounds() const
{
    auto bounds = getLocalBounds();
    const int chromeH = computeChromeHeightForWidth(bounds.getWidth());
    bounds.removeFromTop(chromeH);
    return bounds;
}

int StudioBrowserComponent::computeChromeHeightForWidth(int width) const
{
    // Sandbox sub-tab collapses Row 2 completely to a single compact 32px header row
    if (activeSubTab == SubTab::Sandbox)
        return kRow1Height;

    const int tabStripH = isTabStripVisible() ? kTabStripHeight : 0;

    const int markInW = measureButtonWidth(markInButton.getButtonText(), 34, 16);
    const int markOutW = measureButtonWidth(markOutButton.getButtonText(), 40, 16);
    const int samplerW = measureButtonWidth(sendToSamplerButton.getButtonText(), 118, 26);
    const int analyzeW = measureButtonWidth(analyzeRefButton.getButtonText(), 94, 26);
    const int attachW = measureButtonWidth(attachUrlButton.getButtonText(), 92, 26);
    const int askW = measureButtonWidth(askAgentButton.getButtonText(), 86, 26);
    const int bridgesTotalW = markInW + markOutW + samplerW + analyzeW + attachW + askW + 28;

    int leftNeededW = 0;
    for (auto* btn : bookmarkButtons)
        leftNeededW += measureButtonWidth(btn->getButtonText(), 64, 24) + 4;

    const bool wrapSecondRow = (width < (leftNeededW + bridgesTotalW + 24));
    return tabStripH + kRow1Height + kRow2Height + (wrapSecondRow ? kRow3Height : 0);
}

//==============================================================================
void StudioBrowserComponent::paint(juce::Graphics& g)
{
    g.fillAll(AppColours::background);

    const int chromeH = computeChromeHeightForWidth(getWidth());
    auto topChrome = getLocalBounds().removeFromTop(chromeH);
    g.setColour(AppColours::surface);
    g.fillRect(topChrome);

    const int tabStripH = isTabStripVisible() ? kTabStripHeight : 0;
    g.setColour(AppColours::border);
    if (tabStripH > 0)
        g.drawHorizontalLine(tabStripH, 0.0f, (float)getWidth());
    if (chromeH > tabStripH + kRow1Height)
        g.drawHorizontalLine(tabStripH + kRow1Height, 0.0f, (float)getWidth());
    if (chromeH > tabStripH + kRow1Height + kRow2Height)
        g.drawHorizontalLine(tabStripH + kRow1Height + kRow2Height, 0.0f, (float)getWidth());
    g.drawHorizontalLine(chromeH - 1, 0.0f, (float)getWidth());
}

void StudioBrowserComponent::resized()
{
    auto bounds = getLocalBounds();
    const int totalW = bounds.getWidth();
    const bool isWeb = (activeSubTab == SubTab::Web);

    // Optional compact top tab strip (visible ONLY in Web mode when tabs.size() > 1)
    if (isTabStripVisible())
    {
        auto tabRow = bounds.removeFromTop(kTabStripHeight).reduced(6, 3);
        const int count = juce::jmin(static_cast<int>(tabs.size()), kMaxBrowserTabs);
        const int gap = 4;
        const int closeW = 20;
        const int availW = juce::jmax(0, tabRow.getWidth() - (count - 1) * gap);
        const int pillW = juce::jlimit(64, 180, availW / juce::jmax(1, count));

        for (int i = 0; i < kMaxBrowserTabs; ++i)
        {
            auto& titleBtn = tabTitleButtons[static_cast<size_t>(i)];
            auto& closeBtn = tabCloseButtons[static_cast<size_t>(i)];
            if (i < count && tabRow.getWidth() >= 48)
            {
                auto pill = tabRow.removeFromLeft(juce::jmin(pillW, tabRow.getWidth()));
                auto closeRect = pill.removeFromRight(juce::jmin(closeW, pill.getWidth()));
                titleBtn.setVisible(true);
                closeBtn.setVisible(true);
                titleBtn.setBounds(pill);
                closeBtn.setBounds(closeRect);
                if (i + 1 < count && tabRow.getWidth() > gap)
                    tabRow.removeFromLeft(gap);
            }
            else
            {
                titleBtn.setVisible(false);
                closeBtn.setVisible(false);
                titleBtn.setBounds({});
                closeBtn.setBounds({});
            }
        }
    }
    else
    {
        for (int i = 0; i < kMaxBrowserTabs; ++i)
        {
            tabTitleButtons[static_cast<size_t>(i)].setVisible(false);
            tabCloseButtons[static_cast<size_t>(i)].setVisible(false);
            tabTitleButtons[static_cast<size_t>(i)].setBounds({});
            tabCloseButtons[static_cast<size_t>(i)].setBounds({});
        }
    }

    // Row 1 (32px)
    auto row1 = bounds.removeFromTop(kRow1Height).reduced(6, 3);

    const int webW = measureButtonWidth(webSubTabButton.getButtonText(), 48, 22);
    const auto sandboxLabel = sandboxSubTabButton.getButtonText();
    const int minSandboxW = sandboxLabel.contains("[OK]") ? 116 : 74;
    const int sandboxW = measureButtonWidth(sandboxLabel, minSandboxW, 34);
    webSubTabButton.setBounds(row1.removeFromLeft(webW));
    row1.removeFromLeft(3);
    sandboxSubTabButton.setBounds(row1.removeFromLeft(sandboxW));
    row1.removeFromLeft(8);

    const int popOutW = juce::jmax(measureButtonWidth("Pop Out", 74, 24),
                                   measureButtonWidth("Dock", 74, 24));
    popOutButton.setBounds(row1.removeFromRight(popOutW));

    if (!isWeb)
    {
        // Sandbox mode: single compact 32px header row -> [Web] [Sandbox [OK]] <statusLabel> [Pop Out / Dock]
        row1.removeFromRight(8);
        sandboxStatusLabel.setVisible(true);
        sandboxStatusLabel.setBounds(row1);

        backButton.setVisible(false);
        forwardButton.setVisible(false);
        reloadButton.setVisible(false);
        addressBar.setVisible(false);
        goButton.setVisible(false);
        backButton.setBounds({});
        forwardButton.setBounds({});
        reloadButton.setBounds({});
        addressBar.setBounds({});
        goButton.setBounds({});

        for (auto* btn : bookmarkButtons)
        {
            btn->setVisible(false);
            btn->setBounds({});
        }
        markInButton.setVisible(false);
        markOutButton.setVisible(false);
        sendToSamplerButton.setVisible(false);
        analyzeRefButton.setVisible(false);
        attachUrlButton.setVisible(false);
        askAgentButton.setVisible(false);
        markInButton.setBounds({});
        markOutButton.setBounds({});
        sendToSamplerButton.setBounds({});
        analyzeRefButton.setBounds({});
        attachUrlButton.setBounds({});
        askAgentButton.setBounds({});

        // Give 100% of remaining vertical space directly to the Sandbox WebView
        placeholderLabel.setBounds(bounds.reduced(16));
#if JUCE_WEB_BROWSER
        if (webView != nullptr)
            webView->setBounds(bounds);
        if (sandboxView != nullptr)
            sandboxView->setBounds(bounds);
#endif
        return;
    }

    // Web mode: restore full Web nav, address bar, bookmarks, In/Out pickers, and 4 Studio DAW Bridge buttons
    backButton.setVisible(true);
    forwardButton.setVisible(true);
    reloadButton.setVisible(true);
    addressBar.setVisible(true);
    goButton.setVisible(true);
    markInButton.setVisible(true);
    markOutButton.setVisible(true);
    sendToSamplerButton.setVisible(true);
    analyzeRefButton.setVisible(true);
    attachUrlButton.setVisible(true);
    askAgentButton.setVisible(true);
    sandboxStatusLabel.setVisible(false);
    sandboxStatusLabel.setBounds({});

    backButton.setBounds(row1.removeFromLeft(28));
    row1.removeFromLeft(2);
    forwardButton.setBounds(row1.removeFromLeft(28));
    row1.removeFromLeft(2);
    reloadButton.setBounds(row1.removeFromLeft(28));
    row1.removeFromLeft(8);

    const int goW = measureButtonWidth(goButton.getButtonText(), 38, 20);
    row1.removeFromRight(4);
    goButton.setBounds(row1.removeFromRight(goW));
    row1.removeFromRight(4);
    addressBar.setBounds(row1);

    // Measure DAW Bridge widths generously so ZERO button titles ever truncate
    const int markInW = measureButtonWidth(markInButton.getButtonText(), 34, 16);
    const int markOutW = measureButtonWidth(markOutButton.getButtonText(), 40, 16);
    const int samplerW = measureButtonWidth(sendToSamplerButton.getButtonText(), 118, 26);
    const int analyzeW = measureButtonWidth(analyzeRefButton.getButtonText(), 94, 26);
    const int attachW = measureButtonWidth(attachUrlButton.getButtonText(), 92, 26);
    const int askW = measureButtonWidth(askAgentButton.getButtonText(), 86, 26);
    const int bridgesTotalW = markInW + markOutW + samplerW + analyzeW + attachW + askW + 28;

    int leftNeededW = 0;
    for (auto* btn : bookmarkButtons)
        leftNeededW += measureButtonWidth(btn->getButtonText(), 64, 24) + 4;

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
            strip.removeFromRight(4);
            markOutButton.setBounds(strip.removeFromRight(markOutW));
            strip.removeFromRight(3);
            markInButton.setBounds(strip.removeFromRight(markInW));
        }
        else
        {
            markInButton.setBounds(strip.removeFromLeft(markInW));
            strip.removeFromLeft(3);
            markOutButton.setBounds(strip.removeFromLeft(markOutW));
            strip.removeFromLeft(4);
            sendToSamplerButton.setBounds(strip.removeFromLeft(samplerW));
            strip.removeFromLeft(4);
            analyzeRefButton.setBounds(strip.removeFromLeft(analyzeW));
            strip.removeFromLeft(4);
            attachUrlButton.setBounds(strip.removeFromLeft(attachW));
            strip.removeFromLeft(4);
            askAgentButton.setBounds(strip.removeFromLeft(askW));
        }
    };

    auto layoutBookmarks = [&](juce::Rectangle<int> strip) {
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
    };

    auto row2 = bounds.removeFromTop(kRow2Height).reduced(6, 3);
    if (!wrapSecondRow)
    {
        auto bridgeStrip = row2.removeFromRight(bridgesTotalW - 8);
        row2.removeFromRight(8);
        layoutBridges(bridgeStrip, true);
        layoutBookmarks(row2);
    }
    else
    {
        layoutBookmarks(row2);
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
