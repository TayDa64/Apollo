/*
  ==============================================================================

    ProgressOverlay.cpp

    Implementation of resizable centered generation ProgressOverlay with
    zero-extension completion, FTC-compliant Sponsored slot (sponsor_feed_v1),
    IAB MRC 1s viewability tracking, >= 30s rotation floor, and Studio Browser
    click-through minimize-to-status-bar handoff.

  ==============================================================================
*/

#include "ProgressOverlay.h"
#include "Theme/ColourScheme.h"

#include <cmath>
#include <cstring>

namespace
{
constexpr int kCompactCardWidth = 360;
constexpr int kCompactCardHeight = 304;

constexpr int kDefaultExpandedWidth = 500;
constexpr int kDefaultExpandedHeight = 460;
constexpr int kMinExpandedWidth = 360;
constexpr int kMaxExpandedWidth = 760;
constexpr int kMinExpandedHeight = 340;
constexpr int kMaxExpandedHeight = 640;

constexpr int kResizeGripSize = 18;
constexpr int kHoverExitCloseDelayMs = 250;
constexpr int kFeedFetchTimeoutMs = 1800;
constexpr size_t kMaxRemoteFeedBytes = 256 * 1024;
constexpr int kStudioTipRotationMs = 15000;

constexpr int kNumStudioTips = 6;
const char* const kApolloStudioTips[kNumStudioTips] = {
    "Studio Tip: Switch between Master WAV and Live Mix anytime in Arrange or Mixer to A/B edits.",
    "Studio Tip: Use + Stem in Prompt Only mode for pure acoustic horns, strings, or guitar timbre.",
    "Studio Tip: Select any bar range in Arrange to regenerate targeted sections without losing the rest.",
    "Studio Tip: Click any MIDI track instrument menu to audition Studio SF2, SFZ, Analog, or VST3 sounds.",
    "Studio Tip: Open the Audio Stem Inspector to chop loops straight onto the 16 MPC pads.",
    "Studio Tip: Every mixer edit, track mute, and neural stem addition supports instant Ctrl+Z undo."
};

#if JUCE_WEB_BROWSER
juce::String buildSandboxedSponsorDataUrl(const juce::String& htmlSnippet)
{
    juce::String doc;
    doc << "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
        << "<meta http-equiv=\"Content-Security-Policy\" content=\""
        << "default-src 'none'; img-src https:; style-src 'unsafe-inline'; "
        << "script-src 'none'; frame-ancestors 'none'; form-action 'none';\">"
        << "<style>"
        << "html,body{margin:0;padding:8px 10px;overflow:hidden;"
        << "background:#303036;color:#E6E6EC;font-family:'Segoe UI',sans-serif;"
        << "font-size:13px;line-height:1.35;}"
        << "a{color:#4FC3F7;text-decoration:none;font-weight:600;}"
        << "</style></head><body>"
        << htmlSnippet
        << "</body></html>";

    const auto utf8 = doc.toRawUTF8();
    const auto encoded = juce::Base64::toBase64(utf8, std::strlen(utf8));
    return "data:text/html;charset=utf-8;base64," + encoded;
}
#endif
} // namespace

//==============================================================================
#if JUCE_WEB_BROWSER
class ProgressOverlay::SponsorWebView : public juce::WebBrowserComponent
{
public:
    explicit SponsorWebView(const juce::WebBrowserComponent::Options& options)
        : juce::WebBrowserComponent(options)
    {
    }

    std::function<void(const juce::String& httpsUrl)> onSafeHttpsLinkActivated;

    void loadSandboxedHtmlSnippet(const juce::String& htmlSnippet)
    {
        allowInitialDataLoad = true;
        goToURL(buildSandboxedSponsorDataUrl(htmlSnippet));
    }

    bool pageAboutToLoad(const juce::String& newURL) override
    {
        const auto trimmed = newURL.trim();
        if (trimmed.isEmpty() || trimmed.equalsIgnoreCase("about:blank"))
            return true;

        if (allowInitialDataLoad && trimmed.startsWithIgnoreCase("data:text/html;charset=utf-8;base64,"))
        {
            allowInitialDataLoad = false;
            return true;
        }

        // Never navigate inside the ad box; route safe https clicks to Studio Browser.
        if (ApolloMonetization::isSafeHttpsUrl(trimmed) && onSafeHttpsLinkActivated)
            onSafeHttpsLinkActivated(trimmed);

        return false;
    }

    void newWindowAttemptingToLoad(const juce::String& newURL) override
    {
        const auto trimmed = newURL.trim();
        if (ApolloMonetization::isSafeHttpsUrl(trimmed) && onSafeHttpsLinkActivated)
            onSafeHttpsLinkActivated(trimmed);
    }

private:
    bool allowInitialDataLoad = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SponsorWebView)
};
#endif

//==============================================================================
ProgressOverlay::ProgressOverlay(AppState& state)
    : appState(state),
      expandedCardWidth(kDefaultExpandedWidth),
      expandedCardHeight(kDefaultExpandedHeight),
      resizeStartWidth(kDefaultExpandedWidth),
      resizeStartHeight(kDefaultExpandedHeight),
      fetchToken(std::make_shared<std::atomic<uint64_t>>(0))
{
    setVisible(false);
    setAlwaysOnTop(true);

    // Title
    titleLabel.setText("Generating Music", juce::dontSendNotification);
    titleLabel.setFont(juce::Font(juce::FontOptions(22.0f, juce::Font::bold)));
    titleLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
    titleLabel.setJustificationType(juce::Justification::centred);
    titleLabel.setInterceptsMouseClicks(false, false);
    addAndMakeVisible(titleLabel);

    // Step label
    stepLabel.setText("Initializing...", juce::dontSendNotification);
    stepLabel.setFont(juce::Font(juce::FontOptions(14.0f, juce::Font::bold)));
    stepLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
    stepLabel.setJustificationType(juce::Justification::centred);
    stepLabel.setInterceptsMouseClicks(false, false);
    addAndMakeVisible(stepLabel);

    // Detail label
    detailLabel.setText("", juce::dontSendNotification);
    detailLabel.setFont(juce::Font(juce::FontOptions(12.0f)));
    detailLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    detailLabel.setJustificationType(juce::Justification::centred);
    detailLabel.setInterceptsMouseClicks(false, false);
    addAndMakeVisible(detailLabel);

    // Percent label (overlaid inside ring)
    percentLabel.setText("0%", juce::dontSendNotification);
    percentLabel.setFont(juce::Font(juce::FontOptions(28.0f, juce::Font::bold)));
    percentLabel.setColour(juce::Label::textColourId, AppColours::primary);
    percentLabel.setJustificationType(juce::Justification::centred);
    percentLabel.setInterceptsMouseClicks(false, false);
    addAndMakeVisible(percentLabel);

    // Cancel / View Generated Song button
    cancelButton.setColour(juce::TextButton::buttonColourId, AppColours::error);
    cancelButton.setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    cancelButton.onClick = [this] {
        if (overlayState == OverlayState::HoverHeldComplete || dismissible)
        {
            closeImmediately();
            return;
        }

        stepLabel.setText("Cancelling...", juce::dontSendNotification);
        cancelButton.setEnabled(false);
        listeners.call(&Listener::cancelRequested);

        const uint64_t expectedSession = sessionSequence;
        juce::Component::SafePointer<ProgressOverlay> safeThis(this);
        juce::Timer::callAfterDelay(500, [safeThis, expectedSession] {
            if (safeThis != nullptr && safeThis->sessionSequence == expectedSession)
                safeThis->hide();
        });
    };
    addAndMakeVisible(cancelButton);

    // Sponsor next '>' button (rotates immediately to next eligible card without hiding panel)
    nextSponsorButton.setButtonText(">");
    nextSponsorButton.setTooltip("Next sponsor card");
    nextSponsorButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    nextSponsorButton.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
    nextSponsorButton.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
    nextSponsorButton.onClick = [this] { rotateToNextEligibleSponsor(); };
    nextSponsorButton.addMouseListener(this, false);
    addChildComponent(nextSponsorButton);

    // Sponsor dismiss 'X' button (never cancels generation)
    dismissSponsorButton.setButtonText("X");
    dismissSponsorButton.setTooltip("Hide ads for this generation");
    dismissSponsorButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    dismissSponsorButton.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
    dismissSponsorButton.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
    dismissSponsorButton.onClick = [this] { dismissSponsorSlot(); };
    dismissSponsorButton.addMouseListener(this, false);
    addChildComponent(dismissSponsorButton);

    // Sponsor primary CTA pill button
    sponsorCtaButton.setButtonText("Explore ->");
    sponsorCtaButton.setTooltip("Open sponsor page in Apollo Studio Browser");
    sponsorCtaButton.setColour(juce::TextButton::buttonColourId, AppColours::primary);
    sponsorCtaButton.setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    sponsorCtaButton.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
    sponsorCtaButton.onClick = [this] { triggerSponsorClick(); };
    sponsorCtaButton.addMouseListener(this, false);
    addChildComponent(sponsorCtaButton);

    appState.addListener(this);
}

ProgressOverlay::~ProgressOverlay()
{
    if (fetchToken != nullptr)
        fetchToken->fetch_add(1, std::memory_order_relaxed);

    stopTimer();
    nextSponsorButton.removeMouseListener(this);
    dismissSponsorButton.removeMouseListener(this);
    sponsorCtaButton.removeMouseListener(this);
    destroyOptionalSponsorWebView();
    appState.removeListener(this);
}

//==============================================================================
juce::Rectangle<int> ProgressOverlay::computeCardBounds() const noexcept
{
    const auto bounds = getLocalBounds();
    const bool showSponsor = isSponsorPanelVisible();

    int targetW = showSponsor ? expandedCardWidth : kCompactCardWidth;
    int targetH = showSponsor ? expandedCardHeight : kCompactCardHeight;

    if (showSponsor)
    {
        targetW = juce::jlimit(kMinExpandedWidth, kMaxExpandedWidth, targetW);
        targetH = juce::jlimit(kMinExpandedHeight, kMaxExpandedHeight, targetH);
    }

    if (bounds.getWidth() > 0 && bounds.getHeight() > 0)
    {
        const int maxAvailW = juce::jmax(220, bounds.getWidth() - 32);
        const int maxAvailH = juce::jmax(220, bounds.getHeight() - 32);
        targetW = juce::jmin(targetW, maxAvailW);
        targetH = juce::jmin(targetH, maxAvailH);
        return juce::Rectangle<int>(targetW, targetH).withCentre(bounds.getCentre());
    }

    return juce::Rectangle<int>(0, 0, targetW, targetH);
}

juce::Rectangle<int> ProgressOverlay::computeTopProgressBounds(const juce::Rectangle<int>& cardBounds) const noexcept
{
    const auto inner = cardBounds.reduced(16, 14);
    if (!isSponsorPanelVisible())
        return inner;

    const int topH = juce::jlimit(146, 196, static_cast<int>(std::round(inner.getHeight() * 0.44)));
    return inner.withHeight(topH);
}

juce::Rectangle<int> ProgressOverlay::computeSponsorPanelBounds(const juce::Rectangle<int>& cardBounds) const noexcept
{
    if (!isSponsorPanelVisible())
        return {};

    const auto inner = cardBounds.reduced(16, 14);
    const auto topBounds = computeTopProgressBounds(cardBounds);
    const int sponsorTop = topBounds.getBottom() + 10;
    const int sponsorBottom = inner.getBottom() - 4;
    if (sponsorBottom <= sponsorTop + 40)
        return {};

    return juce::Rectangle<int>(inner.getX(), sponsorTop, inner.getWidth(), sponsorBottom - sponsorTop);
}

juce::Rectangle<int> ProgressOverlay::computeResizeGripBounds(const juce::Rectangle<int>& cardBounds) const noexcept
{
    if (!isSponsorPanelVisible())
        return {};

    return juce::Rectangle<int>(cardBounds.getRight() - kResizeGripSize - 2,
                                cardBounds.getBottom() - kResizeGripSize - 2,
                                kResizeGripSize,
                                kResizeGripSize);
}

//==============================================================================
void ProgressOverlay::paint(juce::Graphics& g)
{
    const float alpha = juce::jlimit(0.0f, 1.0f, fadeAlpha);

    // Semi-transparent modal backdrop
    g.setColour(AppColours::background.withAlpha(alpha * 0.88f));
    g.fillAll();

    const auto cardBoundsInt = computeCardBounds();
    const auto cardBounds = cardBoundsInt.toFloat();

    // Subtle elevation shadow
    g.setColour(juce::Colours::black.withAlpha(alpha * 0.42f));
    g.fillRoundedRectangle(cardBounds.expanded(2.0f).translated(0.0f, 4.0f), 14.0f);

    // Card surface + border
    g.setColour(AppColours::surface.withAlpha(alpha));
    g.fillRoundedRectangle(cardBounds, 12.0f);

    const auto borderColour = (overlayState == OverlayState::HoverHeldComplete)
        ? AppColours::success.withAlpha(alpha * 0.85f)
        : AppColours::border.withAlpha(alpha);
    g.setColour(borderColour);
    g.drawRoundedRectangle(cardBounds, 12.0f, 1.2f);

    // Progress ring
    const auto ringBounds = progressRingBounds.isEmpty()
        ? juce::Rectangle<float>(92.0f, 92.0f).withCentre({ cardBounds.getCentreX(), cardBounds.getY() + 98.0f })
        : progressRingBounds;
    const auto ringCenter = ringBounds.getCentre();
    const float ringRadius = juce::jmax(16.0f, ringBounds.getWidth() * 0.44f);
    const float strokeWidth = ringBounds.getWidth() >= 82.0f ? 6.0f : 5.0f;

    // Background ring track
    g.setColour(AppColours::surfaceAlt.withAlpha(alpha));
    g.drawEllipse(ringBounds.reduced(strokeWidth), strokeWidth);

    // Progress arc
    const auto ringAccent = (overlayState == OverlayState::HoverHeldComplete)
        ? AppColours::success
        : (overlayState == OverlayState::Error ? AppColours::error : AppColours::primary);

    const float clampedProgress = static_cast<float>(juce::jlimit(0.0, 1.0, currentProgress));
    if (clampedProgress > 0.001f)
    {
        juce::Path progressArc;
        const float startAngle = -juce::MathConstants<float>::halfPi;
        const float endAngle = startAngle + clampedProgress * juce::MathConstants<float>::twoPi;
        progressArc.addCentredArc(ringCenter.x, ringCenter.y, ringRadius, ringRadius,
                                  0.0f, startAngle, endAngle, true);
        g.setColour(ringAccent.withAlpha(alpha));
        g.strokePath(progressArc, juce::PathStrokeType(strokeWidth,
                                                       juce::PathStrokeType::curved,
                                                       juce::PathStrokeType::rounded));
    }

    // Animated spinner arc for indeterminate start or active finalizing state
    if (overlayState == OverlayState::Generating && (clampedProgress < 0.02f || clampedProgress >= 0.985f))
    {
        juce::Path spinnerArc;
        const float spinStart = spinnerAngle;
        const float spinEnd = spinnerAngle + juce::MathConstants<float>::halfPi;
        spinnerArc.addCentredArc(ringCenter.x, ringCenter.y, ringRadius, ringRadius,
                                 0.0f, spinStart, spinEnd, true);
        g.setColour(AppColours::primaryLight.withAlpha(alpha * 0.65f));
        g.strokePath(spinnerArc, juce::PathStrokeType(strokeWidth,
                                                      juce::PathStrokeType::curved,
                                                      juce::PathStrokeType::rounded));
    }

    // Bottom Sponsored slot (or subtle rotating non-ad Apollo Studio Tip in compact mode)
    if (!isSponsorPanelVisible())
    {
        if (overlayState == OverlayState::Generating)
        {
            const int tipTop = detailLabel.getBottom() + 8;
            const int tipBottom = cancelButton.getY() - 8;
            if (tipBottom - tipTop >= 26)
            {
                const auto tipBox = juce::Rectangle<int>(cardBoundsInt.getX() + 18,
                                                         tipTop,
                                                         cardBoundsInt.getWidth() - 36,
                                                         tipBottom - tipTop);
                g.setColour(AppColours::surfaceAlt.withAlpha(alpha * 0.85f));
                g.fillRoundedRectangle(tipBox.toFloat(), 6.0f);
                g.setColour(AppColours::borderSubtle.withAlpha(alpha));
                g.drawRoundedRectangle(tipBox.toFloat(), 6.0f, 1.0f);

                g.setFont(juce::Font(juce::FontOptions(11.0f)));
                g.setColour(AppColours::textSecondary.withAlpha(alpha));
                g.drawFittedText(getCurrentStudioTipText(),
                                 tipBox.reduced(10, 4),
                                 juce::Justification::centred,
                                 2,
                                 0.92f);
            }
        }
        return;
    }

    const auto sponsorBoundsInt = computeSponsorPanelBounds(cardBoundsInt);
    if (sponsorBoundsInt.isEmpty())
        return;

    const auto& slot = sponsorSlots[static_cast<size_t>(activeSponsorIndex)];
    const auto sponsorBounds = sponsorBoundsInt.toFloat();

    // Subtle divider between top progress block and sponsor card
    g.setColour(AppColours::separator.withAlpha(alpha));
    g.drawHorizontalLine(sponsorBoundsInt.getY() - 5,
                         static_cast<float>(sponsorBoundsInt.getX()),
                         static_cast<float>(sponsorBoundsInt.getRight()));

    // Sponsor card container
    const auto panelFill = sponsorHovered ? AppColours::surfaceRaised.brighter(0.05f) : AppColours::surfaceRaised;
    g.setColour(panelFill.withAlpha(alpha));
    g.fillRoundedRectangle(sponsorBounds, 10.0f);

    const auto panelOutline = sponsorHovered ? AppColours::primaryLight.withAlpha(alpha * 0.85f)
                                             : AppColours::borderSubtle.withAlpha(alpha);
    g.setColour(panelOutline);
    g.drawRoundedRectangle(sponsorBounds, 10.0f, 1.0f);

    // Header row inside sponsor panel: FTC disclosure badge + partner name pill + rotation counter
    auto inner = sponsorBoundsInt.reduced(12, 10);
    auto headerRow = inner.removeFromTop(24);
    headerRow.removeFromRight(58); // space for '>' next and 'X' dismiss buttons

    const auto disclosureText = ApolloMonetization::ensureCompliantDisclosureLabel(slot.disclosureLabel);
    const auto badgeFont = juce::Font(juce::FontOptions(10.5f, juce::Font::bold));
    const int badgeTextW = juce::roundToInt(std::ceil(juce::GlyphArrangement::getStringWidth(badgeFont, disclosureText)));
    const int badgeW = juce::jlimit(68, juce::jmax(68, headerRow.getWidth() - 10), badgeTextW + 16);
    const auto badgeRect = headerRow.removeFromLeft(badgeW).reduced(0, 2);

    g.setColour(AppColours::badgeBg.withAlpha(alpha));
    g.fillRoundedRectangle(badgeRect.toFloat(), 4.0f);
    g.setColour(AppColours::badgeBorder.withAlpha(alpha));
    g.drawRoundedRectangle(badgeRect.toFloat(), 4.0f, 1.0f);
    g.setFont(badgeFont);
    g.setColour(AppColours::textPrimary.withAlpha(alpha));
    g.drawText(disclosureText, badgeRect, juce::Justification::centred, true);

    const int rotationIntervalMs = ApolloMonetization::clampRotationSeconds(slot.rotationSeconds) * 1000;
    const int totalSlots = juce::jmax(1, static_cast<int>(sponsorSlots.size()));
    const int slotNumber = juce::jlimit(1, totalSlots, activeSponsorIndex + 1);
    const int remainingMs = juce::jmax(0, rotationIntervalMs - activeSponsorRotationMs);
    const int remainingSecs = juce::jmax(0, (remainingMs + 999) / 1000);
    const juce::String counterText = (overlayState == OverlayState::HoverHeldComplete)
        ? (juce::String(slotNumber) + "/" + juce::String(totalSlots) + " - Ready")
        : (isUserInteractingWithSponsor()
            ? (juce::String(slotNumber) + "/" + juce::String(totalSlots) + " - Paused")
            : (juce::String(slotNumber) + "/" + juce::String(totalSlots) + " - " + juce::String(remainingSecs) + "s"));

    const auto counterFont = juce::Font(juce::FontOptions(10.5f));
    const int counterTextW = juce::roundToInt(std::ceil(juce::GlyphArrangement::getStringWidth(counterFont, counterText)));
    if (headerRow.getWidth() >= counterTextW + 12)
    {
        const auto counterRect = headerRow.removeFromRight(counterTextW + 8);
        g.setFont(counterFont);
        g.setColour(AppColours::textSecondary.withAlpha(alpha));
        g.drawText(counterText, counterRect, juce::Justification::centredRight, true);
    }

    if (slot.sponsorName.isNotEmpty() && headerRow.getWidth() > 48)
    {
        headerRow.removeFromLeft(8);
        const auto partnerFont = juce::Font(juce::FontOptions(11.0f, juce::Font::bold));
        const int partnerTextW = juce::roundToInt(std::ceil(juce::GlyphArrangement::getStringWidth(partnerFont, slot.sponsorName)));
        const int partnerW = juce::jmin(headerRow.getWidth(), partnerTextW + 16);
        const auto partnerRect = headerRow.removeFromLeft(partnerW).reduced(0, 2);

        g.setColour(AppColours::surfaceAlt.withAlpha(alpha));
        g.fillRoundedRectangle(partnerRect.toFloat(), 4.0f);
        g.setColour(AppColours::border.withAlpha(alpha));
        g.drawRoundedRectangle(partnerRect.toFloat(), 4.0f, 1.0f);
        g.setFont(partnerFont);
        g.setColour(AppColours::mpcAccent.withAlpha(alpha));
        g.drawText(slot.sponsorName, partnerRect, juce::Justification::centred, true);
    }

    // Native Studio Card body (drawn whenever WebView2 creative is not mounted)
    bool webViewActive = false;
#if JUCE_WEB_BROWSER
    webViewActive = (sponsorWebView != nullptr && sponsorWebView->isVisible());
#endif
    if (!webViewActive)
    {
        inner.removeFromTop(8);
        auto footerRow = inner.removeFromBottom(32);

        // Headline
        const int headlineH = inner.getHeight() >= 76 ? 24 : 20;
        const auto headlineRect = inner.removeFromTop(headlineH);
        g.setFont(juce::Font(juce::FontOptions(14.5f, juce::Font::bold)));
        g.setColour(AppColours::textPrimary.withAlpha(alpha));
        g.drawFittedText(slot.headline, headlineRect, juce::Justification::centredLeft, 1, 0.9f);

        // Body copy (2-3 lines)
        inner.removeFromTop(4);
        if (inner.getHeight() >= 18 && slot.body.isNotEmpty())
        {
            g.setFont(juce::Font(juce::FontOptions(12.0f)));
            g.setColour(AppColours::textSecondary.withAlpha(alpha));
            const int maxLines = inner.getHeight() >= 54 ? 3 : 2;
            g.drawFittedText(slot.body, inner, juce::Justification::topLeft, maxLines, 0.92f);
        }

        // Subtle "Ad-free with Apollo Pro" hint on right side of footer row
        const auto ctaBounds = sponsorCtaButton.getBounds();
        const int hintLeft = juce::jmax(footerRow.getX(), ctaBounds.getRight() + 10);
        if (footerRow.getRight() - hintLeft >= 80)
        {
            const auto hintRect = juce::Rectangle<int>(hintLeft, footerRow.getY(),
                                                       footerRow.getRight() - hintLeft, footerRow.getHeight());
            g.setFont(juce::Font(juce::FontOptions(10.5f)));
            g.setColour(AppColours::textDisabled.withAlpha(alpha));
            g.drawText("Ad-free with Apollo Pro", hintRect, juce::Justification::centredRight, true);
        }
    }

    // Subtle 2px rotation progress bar along bottom edge of sponsor card
    const float rotFraction = (rotationIntervalMs > 0)
        ? juce::jlimit(0.0f, 1.0f, static_cast<float>(activeSponsorRotationMs) / static_cast<float>(rotationIntervalMs))
        : 0.0f;
    const auto barTrack = juce::Rectangle<float>(sponsorBounds.getX() + 10.0f,
                                                 sponsorBounds.getBottom() - 3.0f,
                                                 juce::jmax(0.0f, sponsorBounds.getWidth() - 20.0f),
                                                 2.0f);
    if (barTrack.getWidth() > 4.0f)
    {
        g.setColour(AppColours::surfaceAlt.withAlpha(alpha * 0.85f));
        g.fillRoundedRectangle(barTrack, 1.0f);
        const float fillW = barTrack.getWidth() * rotFraction;
        if (fillW > 0.5f)
        {
            const auto barAccent = isUserInteractingWithSponsor() ? AppColours::mpcAccent : AppColours::primary;
            g.setColour(barAccent.withAlpha(alpha * 0.85f));
            g.fillRoundedRectangle(barTrack.withWidth(fillW), 1.0f);
        }
    }

    // Bottom-right resize grip indicator (3 subtle diagonal lines)
    const auto grip = computeResizeGripBounds(cardBoundsInt);
    if (!grip.isEmpty())
    {
        g.setColour(AppColours::textSecondary.withAlpha(alpha * 0.55f));
        for (int i = 0; i < 3; ++i)
        {
            const float offset = static_cast<float>(i * 4);
            g.drawLine(static_cast<float>(grip.getRight() - 3) - offset,
                       static_cast<float>(grip.getBottom() - 2),
                       static_cast<float>(grip.getRight() - 2),
                       static_cast<float>(grip.getBottom() - 3) - offset,
                       1.2f);
        }
    }
}

void ProgressOverlay::resized()
{
    const auto cardBounds = computeCardBounds();
    const bool showSponsor = isSponsorPanelVisible();

    if (!showSponsor)
    {
        // Compact centered modal layout with room for subtle rotating Apollo Studio Tip
        auto content = cardBounds.reduced(20, 14);
        titleLabel.setFont(juce::Font(juce::FontOptions(22.0f, juce::Font::bold)));
        titleLabel.setJustificationType(juce::Justification::centred);
        titleLabel.setBounds(content.removeFromTop(28));

        const int ringSize = 90;
        const auto ringRect = juce::Rectangle<int>(ringSize, ringSize)
                                  .withCentre({ cardBounds.getCentreX(), content.getY() + 50 });
        progressRingBounds = ringRect.toFloat();

        percentLabel.setFont(juce::Font(juce::FontOptions(24.0f, juce::Font::bold)));
        percentLabel.setBounds(ringRect.reduced(8, 20));

        stepLabel.setJustificationType(juce::Justification::centred);
        stepLabel.setBounds(juce::Rectangle<int>(content.getWidth(), 22)
                                .withCentre({ cardBounds.getCentreX(), ringRect.getBottom() + 16 }));

        detailLabel.setJustificationType(juce::Justification::centred);
        detailLabel.setBounds(juce::Rectangle<int>(content.getWidth(), 18)
                                  .withCentre({ cardBounds.getCentreX(), ringRect.getBottom() + 36 }));

        const int btnW = (overlayState == OverlayState::HoverHeldComplete) ? 176 : 116;
        cancelButton.setBounds(juce::Rectangle<int>(btnW, 32)
                                   .withCentre({ cardBounds.getCentreX(), cardBounds.getBottom() - 28 }));

        nextSponsorButton.setVisible(false);
        dismissSponsorButton.setVisible(false);
        sponsorCtaButton.setVisible(false);
#if JUCE_WEB_BROWSER
        if (sponsorWebView != nullptr)
            sponsorWebView->setVisible(false);
#endif
        return;
    }

    // Expanded resizable modal layout: top progress block + bottom Sponsored slot
    auto topArea = computeTopProgressBounds(cardBounds);

    // Title row
    titleLabel.setFont(juce::Font(juce::FontOptions(20.0f, juce::Font::bold)));
    titleLabel.setJustificationType(juce::Justification::centred);
    titleLabel.setBounds(topArea.removeFromTop(26));

    topArea.removeFromTop(6);

    // Action button row pinned cleanly at bottom of top progress section
    const int actionBtnH = 32;
    auto actionRow = topArea.removeFromBottom(actionBtnH);
    const int btnW = (overlayState == OverlayState::HoverHeldComplete) ? 186 : 122;
    cancelButton.setBounds(juce::Rectangle<int>(btnW, actionBtnH).withCentre(actionRow.getCentre()));

    topArea.removeFromBottom(6);

    // Middle row: ring on left, step + detail text on right
    const int ringSize = juce::jlimit(62, 86, topArea.getHeight() - 2);
    auto ringArea = topArea.removeFromLeft(ringSize + 8);
    const auto ringRect = juce::Rectangle<int>(ringSize, ringSize).withCentre(ringArea.getCentre());
    progressRingBounds = ringRect.toFloat();

    const float pctFontSize = ringSize >= 78 ? 22.0f : 18.0f;
    percentLabel.setFont(juce::Font(juce::FontOptions(pctFontSize, juce::Font::bold)));
    percentLabel.setBounds(ringRect.reduced(6, 14));

    topArea.removeFromLeft(10);
    const int textBlockCenterY = topArea.getCentreY();
    stepLabel.setJustificationType(juce::Justification::centredLeft);
    stepLabel.setBounds(topArea.getX(), textBlockCenterY - 22, topArea.getWidth(), 22);

    detailLabel.setJustificationType(juce::Justification::centredLeft);
    detailLabel.setBounds(topArea.getX(), textBlockCenterY + 2, topArea.getWidth(), 32);

    // Sponsor panel layout
    const auto sponsorPanel = computeSponsorPanelBounds(cardBounds);
    auto sponsorInner = sponsorPanel.reduced(12, 10);
    auto sponsorHeader = sponsorInner.removeFromTop(24);
    dismissSponsorButton.setVisible(true);
    dismissSponsorButton.setBounds(sponsorHeader.removeFromRight(24).withHeight(24));
    sponsorHeader.removeFromRight(4);
    nextSponsorButton.setVisible(true);
    nextSponsorButton.setBounds(sponsorHeader.removeFromRight(24).withHeight(24));

    bool webViewActive = false;
#if JUCE_WEB_BROWSER
    if (sponsorWebView != nullptr && allowWebViewCreatives)
    {
        const auto& slot = sponsorSlots[static_cast<size_t>(activeSponsorIndex)];
        if (slot.creativeType == "webview_html" && slot.htmlSnippet.isNotEmpty())
        {
            webViewActive = true;
            sponsorInner.removeFromTop(6);
            sponsorWebView->setVisible(true);
            sponsorWebView->setBounds(sponsorInner);
            sponsorCtaButton.setVisible(false);
        }
        else
        {
            sponsorWebView->setVisible(false);
        }
    }
#endif

    if (!webViewActive)
    {
        auto footerRow = sponsorInner.removeFromBottom(32);
        const auto ctaText = sponsorCtaButton.getButtonText();
        const auto ctaFont = juce::Font(juce::FontOptions(12.5f, juce::Font::bold));
        const int textW = juce::roundToInt(std::ceil(juce::GlyphArrangement::getStringWidth(ctaFont, ctaText)));
        const int ctaW = juce::jlimit(112, juce::jmin(210, footerRow.getWidth()), textW + 28);
        sponsorCtaButton.setVisible(true);
        sponsorCtaButton.setBounds(footerRow.removeFromLeft(ctaW).reduced(0, 1));
    }
}

//==============================================================================
void ProgressOverlay::mouseDown(const juce::MouseEvent& event)
{
    const auto pos = event.getEventRelativeTo(this).getPosition();
    const auto cardBounds = computeCardBounds();

    // Check bottom-right resize grip first (only active when sponsor panel is visible)
    if (isSponsorPanelVisible() && computeResizeGripBounds(cardBounds).contains(pos))
    {
        draggingResizeGrip = true;
        resizeDragOrigin = pos;
        resizeStartWidth = cardBounds.getWidth();
        resizeStartHeight = cardBounds.getHeight();
        return;
    }

    // Click inside sponsor card body triggers click-through (excluding >, X, and CTA buttons which handle own onClick)
    if (event.originalComponent == this && isSponsorPanelVisible())
    {
        const auto sponsorBounds = computeSponsorPanelBounds(cardBounds);
        if (sponsorBounds.contains(pos)
            && !nextSponsorButton.getBounds().contains(pos)
            && !dismissSponsorButton.getBounds().contains(pos)
            && !sponsorCtaButton.getBounds().contains(pos))
        {
            triggerSponsorClick();
            return;
        }
    }

    if ((dismissible || overlayState == OverlayState::HoverHeldComplete) && !cardBounds.contains(pos))
        closeImmediately();
}

void ProgressOverlay::mouseMove(const juce::MouseEvent& event)
{
    const auto pos = event.getEventRelativeTo(this).getPosition();
    const auto cardBounds = computeCardBounds();
    const bool showSponsor = isSponsorPanelVisible();
    const auto sponsorBounds = computeSponsorPanelBounds(cardBounds);
    const auto gripBounds = computeResizeGripBounds(cardBounds);

    updateSponsorHoverState(showSponsor && sponsorBounds.contains(pos));

    if (showSponsor && gripBounds.contains(pos))
        setMouseCursor(juce::MouseCursor::BottomRightCornerResizeCursor);
    else if (showSponsor && sponsorBounds.contains(pos)
             && !nextSponsorButton.getBounds().contains(pos)
             && !dismissSponsorButton.getBounds().contains(pos))
        setMouseCursor(juce::MouseCursor::PointingHandCursor);
    else
        setMouseCursor(juce::MouseCursor::NormalCursor);
}

void ProgressOverlay::mouseDrag(const juce::MouseEvent& event)
{
    if (!draggingResizeGrip)
        return;

    const auto pos = event.getEventRelativeTo(this).getPosition();
    const int dx = pos.x - resizeDragOrigin.x;
    const int dy = pos.y - resizeDragOrigin.y;

    // Card is centered, so 2*delta tracks the dragged bottom-right corner 1:1.
    expandedCardWidth = juce::jlimit(kMinExpandedWidth, kMaxExpandedWidth, resizeStartWidth + dx * 2);
    expandedCardHeight = juce::jlimit(kMinExpandedHeight, kMaxExpandedHeight, resizeStartHeight + dy * 2);
    resized();
    repaint();
}

void ProgressOverlay::mouseUp(const juce::MouseEvent& /*event*/)
{
    if (draggingResizeGrip)
    {
        draggingResizeGrip = false;
        if (overlayState == OverlayState::HoverHeldComplete && !sponsorHovered)
        {
            hoverExitPending = true;
            hoverExitElapsedMs = 0;
        }
    }
}

void ProgressOverlay::mouseEnter(const juce::MouseEvent& event)
{
    mouseMove(event);
}

void ProgressOverlay::mouseExit(const juce::MouseEvent& event)
{
    const auto pos = event.getEventRelativeTo(this).getPosition();
    const auto cardBounds = computeCardBounds();
    const auto sponsorBounds = computeSponsorPanelBounds(cardBounds);

    if (!isSponsorPanelVisible() || !sponsorBounds.contains(pos))
        updateSponsorHoverState(false);

    if (!draggingResizeGrip)
        setMouseCursor(juce::MouseCursor::NormalCursor);
}

bool ProgressOverlay::keyPressed(const juce::KeyPress& key)
{
    if ((dismissible || overlayState == OverlayState::HoverHeldComplete)
        && key.isKeyCode(juce::KeyPress::escapeKey))
    {
        closeImmediately();
        return true;
    }
    return false;
}

//==============================================================================
void ProgressOverlay::show()
{
    ++sessionSequence;
    overlayState = OverlayState::Generating;
    minimizedToStatusBar = false;
    draggingResizeGrip = false;

    currentProgress = 0.0;
    currentStep = "Initializing...";
    currentDetail.clear();
    lastProgressSeconds = 0.0;
    dismissible = false;

    titleLabel.setText("Generating Music", juce::dontSendNotification);
    titleLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
    stepLabel.setText(currentStep, juce::dontSendNotification);
    stepLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
    detailLabel.setText("", juce::dontSendNotification);
    percentLabel.setText("0%", juce::dontSendNotification);
    percentLabel.setColour(juce::Label::textColourId, AppColours::primary);

    cancelButton.setButtonText("Cancel");
    cancelButton.setColour(juce::TextButton::buttonColourId, AppColours::error);
    cancelButton.setEnabled(true);

    startTimeSeconds = juce::Time::getCurrentTime().toMilliseconds() / 1000.0;
    lastTimerTickMs = static_cast<int64_t>(juce::Time::getMillisecondCounterHiRes());

    fadeAlpha = 1.0f;
    fadingIn = false;
    fadingOut = false;

    // Reset sponsor interaction/viewability state for this generation
    sponsorDismissed = false;
    sponsorHovered = false;
    hoverExitPending = false;
    hoverExitElapsedMs = 0;
    activeSponsorVisibleMs = 0;
    activeSponsorRotationMs = 0;
    activeSponsorImpressionRecorded = false;
    activeSponsorIndex = -1;
    studioTipElapsedMs = 0;
    activeStudioTipIndex = static_cast<int>(sessionSequence % static_cast<uint64_t>(kNumStudioTips));

    if (appState.shouldShowGenerationSponsors())
    {
        if (!hasCustomTestSlots)
        {
            if (!cachedRemoteSlots.empty())
                sponsorSlots = cachedRemoteSlots;
            else
                sponsorSlots = ApolloMonetization::buildDefaultHouseSponsorSlots();
        }

        selectInitialEligibleSponsor();

        if (!hasCustomTestSlots)
        {
            const auto feedUrl = appState.getSponsorFeedUrl().trim();
            if (ApolloMonetization::isSafeHttpsUrl(feedUrl))
                startAsyncSponsorFeedFetch(feedUrl);
        }
    }
    else
    {
        destroyOptionalSponsorWebView();
    }

    syncSponsorUiComponents();
    setVisible(true);
    toFront(true);
    resized();
    repaint();
    startTimerHz(60);
}

void ProgressOverlay::hide()
{
    closeImmediately();
}

void ProgressOverlay::notifyGenerationReady()
{
    runOnMessageThread([this] {
        if (overlayState == OverlayState::Hidden)
            return;

        // If minimized to Studio Browser, cleanly end generation state without popping back up.
        if (minimizedToStatusBar || overlayState == OverlayState::MinimizedToStatusBar)
        {
            closeImmediately();
            return;
        }

        // Strict zero-extension contract: close immediately unless user is actively
        // hovering/interacting with an active sponsor card.
        if (!isSponsorPanelVisible() || !isUserInteractingWithSponsor())
        {
            closeImmediately();
            return;
        }

        // User is actively engaging with the sponsor panel -> HoverHeldComplete
        overlayState = OverlayState::HoverHeldComplete;
        currentProgress = 1.0;
        dismissible = true;
        hoverExitPending = false;
        hoverExitElapsedMs = 0;

        titleLabel.setText("Song Ready!", juce::dontSendNotification);
        titleLabel.setColour(juce::Label::textColourId, AppColours::success);
        percentLabel.setText("100%", juce::dontSendNotification);
        percentLabel.setColour(juce::Label::textColourId, AppColours::success);
        stepLabel.setText("Your track is ready to play", juce::dontSendNotification);
        stepLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
        detailLabel.setText("Click View Generated Song or move cursor away", juce::dontSendNotification);

        cancelButton.setButtonText("View Generated Song");
        cancelButton.setColour(juce::TextButton::buttonColourId, AppColours::primary);
        cancelButton.setEnabled(true);

        resized();
        repaint();
    });
}

void ProgressOverlay::minimizeToStatusBar()
{
    if (overlayState != OverlayState::Generating)
        return;

    minimizedToStatusBar = true;
    overlayState = OverlayState::MinimizedToStatusBar;
    sponsorHovered = false;
    draggingResizeGrip = false;
    hoverExitPending = false;
    hoverExitElapsedMs = 0;

    stopTimer();
    setVisible(false);
    listeners.call(&Listener::overlayMinimizedToStatusBar);
}

void ProgressOverlay::expandFromStatusBar()
{
    if (!minimizedToStatusBar && overlayState != OverlayState::MinimizedToStatusBar)
        return;

    minimizedToStatusBar = false;
    overlayState = OverlayState::Generating;
    fadeAlpha = 1.0f;
    fadingIn = false;
    fadingOut = false;
    lastTimerTickMs = static_cast<int64_t>(juce::Time::getMillisecondCounterHiRes());

    syncSponsorUiComponents();
    setVisible(true);
    toFront(true);
    resized();
    repaint();
    startTimerHz(60);
}

void ProgressOverlay::dismissSponsorSlot()
{
    sponsorDismissed = true;
    sponsorHovered = false;
    draggingResizeGrip = false;
    activeSponsorIndex = -1;
    activeSponsorVisibleMs = 0;
    activeSponsorRotationMs = 0;
    activeSponsorImpressionRecorded = false;
    destroyOptionalSponsorWebView();

    if (overlayState == OverlayState::HoverHeldComplete)
    {
        closeImmediately();
        return;
    }

    syncSponsorUiComponents();
    resized();
    repaint();
}

void ProgressOverlay::setAllowWebViewCreatives(bool allowed)
{
    if (allowWebViewCreatives == allowed)
        return;

    allowWebViewCreatives = allowed;
    if (!allowWebViewCreatives)
        destroyOptionalSponsorWebView();
    else
        updateOptionalSponsorWebView();

    resized();
    repaint();
}

//==============================================================================
// Headless test helpers
void ProgressOverlay::setSponsorSlotsForTest(const std::vector<ApolloMonetization::SponsorSlot>& slots)
{
    hasCustomTestSlots = true;
    sponsorSlots = slots;

    if (overlayState == OverlayState::Generating || overlayState == OverlayState::HoverHeldComplete)
    {
        sponsorDismissed = false;
        activeSponsorVisibleMs = 0;
        activeSponsorRotationMs = 0;
        activeSponsorImpressionRecorded = false;
        activeSponsorIndex = -1;

        if (appState.shouldShowGenerationSponsors())
            selectInitialEligibleSponsor();

        syncSponsorUiComponents();
        resized();
        repaint();
    }
}

void ProgressOverlay::advanceSponsorClockMsForTest(int deltaMs)
{
    advanceSponsorClockMs(deltaMs);
}

void ProgressOverlay::setElapsedSecondsForTest(double elapsedSeconds)
{
    const double nowSeconds = juce::Time::getCurrentTime().toMilliseconds() / 1000.0;
    const double clamped = juce::jmax(0.0, elapsedSeconds);
    startTimeSeconds = nowSeconds - clamped;
    detailLabel.setText(formatDetailWithElapsed(clamped), juce::dontSendNotification);
}

void ProgressOverlay::setSponsorHoveredForTest(bool hovered)
{
    updateSponsorHoverState(hovered);
}

void ProgressOverlay::clickSponsorDismissForTest()
{
    dismissSponsorSlot();
}

void ProgressOverlay::clickNextSponsorForTest()
{
    if (isSponsorPanelVisible())
        rotateToNextEligibleSponsor();
}

void ProgressOverlay::clickSponsorCtaForTest()
{
    triggerSponsorClick();
}

int ProgressOverlay::getDefaultHouseSponsorSlotCountForTest() const noexcept
{
    try
    {
        return static_cast<int>(ApolloMonetization::buildDefaultHouseSponsorSlots().size());
    }
    catch (...)
    {
        return 0;
    }
}

juce::String ProgressOverlay::getActiveStudioTipTextForTest() const
{
    return getCurrentStudioTipText();
}

bool ProgressOverlay::isSponsorPanelVisible() const noexcept
{
    if (sponsorDismissed || minimizedToStatusBar)
        return false;
    if (overlayState != OverlayState::Generating && overlayState != OverlayState::HoverHeldComplete)
        return false;
    if (!appState.shouldShowGenerationSponsors())
        return false;
    return activeSponsorIndex >= 0 && activeSponsorIndex < static_cast<int>(sponsorSlots.size());
}

bool ProgressOverlay::isHoverHeldComplete() const noexcept
{
    return overlayState == OverlayState::HoverHeldComplete;
}

juce::String ProgressOverlay::getActiveSponsorSlotId() const
{
    if (!isSponsorPanelVisible())
        return {};
    return sponsorSlots[static_cast<size_t>(activeSponsorIndex)].id;
}

juce::String ProgressOverlay::getActiveSponsorDisclosureText() const
{
    if (!isSponsorPanelVisible())
        return {};
    return ApolloMonetization::ensureCompliantDisclosureLabel(
        sponsorSlots[static_cast<size_t>(activeSponsorIndex)].disclosureLabel);
}

juce::Rectangle<int> ProgressOverlay::getCardBoundsForTest() const noexcept
{
    return computeCardBounds();
}

juce::Rectangle<int> ProgressOverlay::getCancelButtonBoundsForTest() const noexcept
{
    return cancelButton.getBounds();
}

void ProgressOverlay::resizeCardForTest(int newWidth, int newHeight)
{
    expandedCardWidth = juce::jlimit(kMinExpandedWidth, kMaxExpandedWidth, newWidth);
    expandedCardHeight = juce::jlimit(kMinExpandedHeight, kMaxExpandedHeight, newHeight);
    resized();
    repaint();
}

//==============================================================================
// AppState::Listener
void ProgressOverlay::onGenerationStarted()
{
    runOnMessageThread([this] { show(); });
}

void ProgressOverlay::onGenerationProgress(const GenerationProgress& progress)
{
    runOnMessageThread([this, progress] { applyGenerationProgress(progress); });
}

void ProgressOverlay::onGenerationCompleted(const juce::File& /*outputFile*/)
{
    notifyGenerationReady();
}

void ProgressOverlay::onGenerationError(const juce::String& error)
{
    runOnMessageThread([this, error] {
        overlayState = OverlayState::Error;
        minimizedToStatusBar = false;
        sponsorDismissed = true;
        sponsorHovered = false;
        activeSponsorIndex = -1;
        dismissible = true;
        destroyOptionalSponsorWebView();

        titleLabel.setText("Generation Error", juce::dontSendNotification);
        titleLabel.setColour(juce::Label::textColourId, AppColours::error);
        stepLabel.setText("Error: " + error, juce::dontSendNotification);
        stepLabel.setColour(juce::Label::textColourId, AppColours::error);
        detailLabel.setText("Click Close or outside to dismiss", juce::dontSendNotification);
        cancelButton.setButtonText("Close");
        cancelButton.setColour(juce::TextButton::buttonColourId, AppColours::primary);
        cancelButton.setEnabled(true);

        setVisible(true);
        toFront(true);
        resized();
        repaint();

        const uint64_t expectedSession = sessionSequence;
        juce::Component::SafePointer<ProgressOverlay> safeThis(this);
        juce::Timer::callAfterDelay(2000, [safeThis, expectedSession] {
            if (safeThis != nullptr
                && safeThis->sessionSequence == expectedSession
                && safeThis->overlayState == OverlayState::Error)
            {
                safeThis->closeImmediately();
            }
        });
    });
}

void ProgressOverlay::onConnectionStatusChanged(bool /*connected*/)
{
}

//==============================================================================
void ProgressOverlay::timerCallback()
{
    const int64_t nowMs = static_cast<int64_t>(juce::Time::getMillisecondCounterHiRes());
    const int deltaMs = (lastTimerTickMs > 0)
        ? juce::jlimit(0, 250, static_cast<int>(nowMs - lastTimerTickMs))
        : 16;
    lastTimerTickMs = nowMs;

    // Spinner animation
    spinnerAngle += 0.1f;
    if (spinnerAngle > juce::MathConstants<float>::twoPi)
        spinnerAngle -= juce::MathConstants<float>::twoPi;

    // Fade animation (kept strictly fast/non-blocking; completion never fades)
    if (fadingIn)
    {
        fadeAlpha = juce::jmin(1.0f, fadeAlpha + 0.25f);
        if (fadeAlpha >= 1.0f)
            fadingIn = false;
    }
    else if (fadingOut)
    {
        closeImmediately();
        return;
    }

    if (isVisible())
    {
        const double nowSeconds = juce::Time::getCurrentTime().toMilliseconds() / 1000.0;
        const double totalElapsed = (startTimeSeconds > 0.0) ? (nowSeconds - startTimeSeconds) : 0.0;

        if (overlayState == OverlayState::Generating && totalElapsed >= 2.0)
            detailLabel.setText(formatDetailWithElapsed(totalElapsed), juce::dontSendNotification);

        auto* topLevel = getTopLevelComponent();
        const bool hostWindowVisible = (topLevel == nullptr || topLevel->isVisible());
        if (hostWindowVisible)
            advanceSponsorClockMs(deltaMs);
    }

    if (isVisible())
        repaint();
}

//==============================================================================
void ProgressOverlay::runOnMessageThread(std::function<void()> callback)
{
    auto* mm = juce::MessageManager::getInstanceWithoutCreating();
    if (mm == nullptr || mm->isThisTheMessageThread())
    {
        callback();
        return;
    }

    juce::Component::SafePointer<ProgressOverlay> safeThis(this);
    juce::MessageManager::callAsync([safeThis, cb = std::move(callback)]() mutable {
        if (safeThis != nullptr)
            cb();
    });
}

void ProgressOverlay::applyGenerationProgress(const GenerationProgress& progress)
{
    if (overlayState != OverlayState::Generating && overlayState != OverlayState::MinimizedToStatusBar)
        return;

    lastProgressSeconds = juce::Time::getCurrentTime().toMilliseconds() / 1000.0;

    if (progress.progress >= 0.999f)
    {
        currentProgress = 0.99;
        currentStep = "Finalizing audio & tracks...";
        currentDetail = progress.message.isNotEmpty() ? progress.message : "Loading MIDI & audio stems...";
        percentLabel.setText("99%", juce::dontSendNotification);
    }
    else
    {
        currentProgress = juce::jlimit(0.0, 0.99, static_cast<double>(progress.progress));
        currentStep = progress.stepName.isNotEmpty() ? progress.stepName : "Working...";
        currentDetail = progress.message;
        const int pct = juce::jlimit(0, 99, static_cast<int>(currentProgress * 100.0));
        percentLabel.setText(juce::String(pct) + "%", juce::dontSendNotification);
    }

    const double totalElapsed = (startTimeSeconds > 0.0)
        ? (lastProgressSeconds - startTimeSeconds)
        : 0.0;
    stepLabel.setText(currentStep, juce::dontSendNotification);
    detailLabel.setText(formatDetailWithElapsed(totalElapsed), juce::dontSendNotification);

    if (isVisible())
        repaint();
}

void ProgressOverlay::closeImmediately()
{
    ++sessionSequence;
    overlayState = OverlayState::Hidden;
    minimizedToStatusBar = false;
    draggingResizeGrip = false;
    sponsorHovered = false;
    hoverExitPending = false;
    hoverExitElapsedMs = 0;
    fadingIn = false;
    fadingOut = false;
    fadeAlpha = 0.0f;
    dismissible = false;

    stopTimer();
    setVisible(false);

    // Reset controls for next generation
    titleLabel.setText("Generating Music", juce::dontSendNotification);
    titleLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
    stepLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
    percentLabel.setColour(juce::Label::textColourId, AppColours::primary);
    cancelButton.setButtonText("Cancel");
    cancelButton.setColour(juce::TextButton::buttonColourId, AppColours::error);
    cancelButton.setEnabled(true);
    setMouseCursor(juce::MouseCursor::NormalCursor);

    destroyOptionalSponsorWebView();
}

bool ProgressOverlay::isUserInteractingWithSponsor() const noexcept
{
    return sponsorHovered || draggingResizeGrip;
}

void ProgressOverlay::updateSponsorHoverState(bool hovered)
{
    const bool effectiveHover = hovered && isSponsorPanelVisible();
    if (sponsorHovered == effectiveHover)
        return;

    sponsorHovered = effectiveHover;

    if (overlayState == OverlayState::HoverHeldComplete)
    {
        if (isUserInteractingWithSponsor())
        {
            hoverExitPending = false;
            hoverExitElapsedMs = 0;
        }
        else
        {
            hoverExitPending = true;
            hoverExitElapsedMs = 0;
        }
    }

    if (isVisible())
        repaint();
}

bool ProgressOverlay::isSlotEligible(const ApolloMonetization::SponsorSlot& slot) const
{
    if (slot.id.trim().isEmpty())
        return false;
    if (!ApolloMonetization::isSafeHttpsUrl(slot.clickUrl))
        return false;

    const int maxPerDay = slot.maxImpressionsPerDay;
    if (maxPerDay > 0 && appState.getSponsorDailyImpressionCount(slot.id) >= maxPerDay)
        return false;

    return true;
}

bool ProgressOverlay::fallbackToEligibleHouseSlots()
{
    auto houseSlots = ApolloMonetization::buildDefaultHouseSponsorSlots();
    const int houseCount = static_cast<int>(houseSlots.size());
    if (houseCount <= 0)
        return false;

    const int startOffset = nextGenerationSlotOffset % houseCount;
    for (int i = 0; i < houseCount; ++i)
    {
        const int idx = (startOffset + i) % houseCount;
        if (isSlotEligible(houseSlots[static_cast<size_t>(idx)]))
        {
            sponsorSlots = std::move(houseSlots);
            activeSponsorIndex = idx;
            activeSponsorVisibleMs = 0;
            activeSponsorRotationMs = 0;
            activeSponsorImpressionRecorded = false;
            nextGenerationSlotOffset = (idx + 1) % houseCount;
            return true;
        }
    }
    return false;
}

void ProgressOverlay::selectInitialEligibleSponsor()
{
    activeSponsorIndex = -1;
    activeSponsorVisibleMs = 0;
    activeSponsorRotationMs = 0;
    activeSponsorImpressionRecorded = false;

    const int count = static_cast<int>(sponsorSlots.size());
    if (count > 0)
    {
        const int startOffset = hasCustomTestSlots ? 0 : (nextGenerationSlotOffset % count);
        for (int i = 0; i < count; ++i)
        {
            const int idx = (startOffset + i) % count;
            if (isSlotEligible(sponsorSlots[static_cast<size_t>(idx)]))
            {
                activeSponsorIndex = idx;
                if (!hasCustomTestSlots)
                    nextGenerationSlotOffset = (idx + 1) % count;
                return;
            }
        }
    }

    // If all remote/paid slots hit their daily cap, fall back cleanly to eligible house slots.
    if (!hasCustomTestSlots || !sponsorSlots.empty())
        fallbackToEligibleHouseSlots();
}

void ProgressOverlay::rotateToNextEligibleSponsor()
{
    const int count = static_cast<int>(sponsorSlots.size());
    if (count <= 0)
    {
        if (!hasCustomTestSlots && fallbackToEligibleHouseSlots())
        {
            syncSponsorUiComponents();
            resized();
            repaint();
            return;
        }
        activeSponsorIndex = -1;
        syncSponsorUiComponents();
        resized();
        repaint();
        return;
    }

    const int startIdx = (activeSponsorIndex >= 0) ? ((activeSponsorIndex + 1) % count) : 0;
    int nextEligible = -1;
    for (int i = 0; i < count; ++i)
    {
        const int idx = (startIdx + i) % count;
        if (isSlotEligible(sponsorSlots[static_cast<size_t>(idx)]))
        {
            nextEligible = idx;
            break;
        }
    }

    if (nextEligible < 0)
    {
        if (fallbackToEligibleHouseSlots())
        {
            syncSponsorUiComponents();
            resized();
            repaint();
            return;
        }

        activeSponsorIndex = -1;
        activeSponsorVisibleMs = 0;
        activeSponsorRotationMs = 0;
        activeSponsorImpressionRecorded = false;
        destroyOptionalSponsorWebView();
        syncSponsorUiComponents();
        resized();
        repaint();
        return;
    }

    if (nextEligible == activeSponsorIndex)
    {
        // Same single eligible slot remains visible: reset rotation clock without double-counting impression.
        activeSponsorRotationMs = 0;
        return;
    }

    activeSponsorIndex = nextEligible;
    activeSponsorVisibleMs = 0;
    activeSponsorRotationMs = 0;
    activeSponsorImpressionRecorded = false;
    syncSponsorUiComponents();
    resized();
    repaint();
}

void ProgressOverlay::advanceSponsorClockMs(int deltaMs)
{
    if (deltaMs <= 0)
        return;

    // Handle post-exit close grace period when generation already completed under hover
    if (overlayState == OverlayState::HoverHeldComplete)
    {
        if (hoverExitPending && !isUserInteractingWithSponsor())
        {
            hoverExitElapsedMs += deltaMs;
            if (hoverExitElapsedMs >= kHoverExitCloseDelayMs)
            {
                closeImmediately();
                return;
            }
        }
    }

    if (!isSponsorPanelVisible())
    {
        if (overlayState == OverlayState::Generating && isVisible())
        {
            studioTipElapsedMs += deltaMs;
            if (studioTipElapsedMs >= kStudioTipRotationMs)
            {
                const int steps = studioTipElapsedMs / kStudioTipRotationMs;
                studioTipElapsedMs %= kStudioTipRotationMs;
                activeStudioTipIndex = (activeStudioTipIndex + steps) % kNumStudioTips;
                repaint();
            }
        }
        return;
    }

    if (!isVisible())
        return;

    const auto& slot = sponsorSlots[static_cast<size_t>(activeSponsorIndex)];

    // IAB MRC 1 continuous second (>= 1000 ms floor) viewability tracking
    activeSponsorVisibleMs += deltaMs;
    const int minViewMs = ApolloMonetization::clampMinViewMs(slot.minViewMs);
    if (!activeSponsorImpressionRecorded && activeSponsorVisibleMs >= minViewMs)
    {
        activeSponsorImpressionRecorded = true;
        appState.incrementSponsorDailyImpressionCount(slot.id);
        listeners.call(&Listener::sponsorImpressionRecorded,
                       slot.id,
                       slot.sponsorName,
                       slot.impressionBeaconUrl);
    }

    // Conventional >= 30s rotation floor during active generation; never rotate while hovering/interacting
    if (overlayState == OverlayState::Generating && !isUserInteractingWithSponsor())
    {
        activeSponsorRotationMs += deltaMs;
        const int rotationIntervalMs = ApolloMonetization::clampRotationSeconds(slot.rotationSeconds) * 1000;
        if (activeSponsorRotationMs >= rotationIntervalMs)
            rotateToNextEligibleSponsor();
    }
}

void ProgressOverlay::triggerSponsorClick(const juce::String& overrideUrl)
{
    if (!isSponsorPanelVisible())
        return;

    const auto slot = sponsorSlots[static_cast<size_t>(activeSponsorIndex)];
    const auto targetUrl = overrideUrl.trim().isNotEmpty() ? overrideUrl.trim() : slot.clickUrl.trim();
    if (!ApolloMonetization::isSafeHttpsUrl(targetUrl))
        return;

    listeners.call(&Listener::sponsorClicked, targetUrl, slot.id, slot.sponsorName);

    if (overlayState == OverlayState::HoverHeldComplete)
        closeImmediately();
    else
        minimizeToStatusBar();
}

void ProgressOverlay::syncSponsorUiComponents()
{
    if (!isSponsorPanelVisible())
    {
        nextSponsorButton.setVisible(false);
        dismissSponsorButton.setVisible(false);
        sponsorCtaButton.setVisible(false);
        destroyOptionalSponsorWebView();
        return;
    }

    const auto& slot = sponsorSlots[static_cast<size_t>(activeSponsorIndex)];
    const auto ctaText = slot.ctaLabel.trim().isNotEmpty() ? slot.ctaLabel.trim() : juce::String("Explore ->");
    sponsorCtaButton.setButtonText(ctaText);
    nextSponsorButton.setVisible(true);
    dismissSponsorButton.setVisible(true);
    sponsorCtaButton.setVisible(true);
    updateOptionalSponsorWebView();
}

juce::String ProgressOverlay::formatDetailWithElapsed(double totalElapsed) const
{
    if (overlayState != OverlayState::Generating || totalElapsed < 2.0)
        return currentDetail;

    const int totalSecs = juce::jmax(0, static_cast<int>(totalElapsed));
    const int mins = totalSecs / 60;
    const int secs = totalSecs % 60;
    const juce::String elapsed = juce::String::formatted("Elapsed %d:%02d", mins, secs);
    return currentDetail.isNotEmpty() ? (currentDetail + " - " + elapsed) : elapsed;
}

juce::String ProgressOverlay::getCurrentStudioTipText() const
{
    const int idx = juce::jlimit(0, kNumStudioTips - 1, activeStudioTipIndex);
    return juce::String(kApolloStudioTips[idx]);
}

void ProgressOverlay::startAsyncSponsorFeedFetch(const juce::String& feedUrl)
{
    if (!ApolloMonetization::isSafeHttpsUrl(feedUrl) || fetchToken == nullptr)
        return;

    const uint64_t expectedToken = fetchToken->fetch_add(1, std::memory_order_relaxed) + 1;
    auto tokenPtr = fetchToken;
    juce::Component::SafePointer<ProgressOverlay> safeThis(this);

    juce::Thread::launch([safeThis, tokenPtr, expectedToken, feedUrl] {
        if (tokenPtr->load(std::memory_order_relaxed) != expectedToken)
            return;

        const auto options = juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress)
                                 .withConnectionTimeoutMs(kFeedFetchTimeoutMs)
                                 .withNumRedirectsToFollow(2);

        auto stream = juce::URL(feedUrl).createInputStream(options);
        if (stream == nullptr)
            return;

        juce::MemoryBlock buffer;
        char chunk[4096];
        while (buffer.getSize() < kMaxRemoteFeedBytes)
        {
            if (tokenPtr->load(std::memory_order_relaxed) != expectedToken)
                return;

            const int toRead = static_cast<int>(juce::jmin(sizeof(chunk), kMaxRemoteFeedBytes - buffer.getSize()));
            const int bytesRead = stream->read(chunk, toRead);
            if (bytesRead <= 0)
                break;
            buffer.append(chunk, static_cast<size_t>(bytesRead));
        }

        if (buffer.getSize() == 0)
            return;

        const auto jsonText = juce::String::fromUTF8(static_cast<const char*>(buffer.getData()),
                                                     static_cast<int>(buffer.getSize()));
        auto parsedSlots = ApolloMonetization::parseSponsorFeedJson(jsonText);
        if (parsedSlots.empty())
            return;

        juce::MessageManager::callAsync([safeThis, tokenPtr, expectedToken, slots = std::move(parsedSlots)]() mutable {
            if (safeThis == nullptr)
                return;
            if (tokenPtr->load(std::memory_order_relaxed) != expectedToken)
                return;

            safeThis->cachedRemoteSlots = slots;

            // Only swap live slots if we have not started counting an impression or hovered yet.
            if (!safeThis->hasCustomTestSlots
                && safeThis->overlayState == OverlayState::Generating
                && !safeThis->sponsorDismissed
                && !safeThis->isUserInteractingWithSponsor()
                && !safeThis->activeSponsorImpressionRecorded
                && safeThis->appState.shouldShowGenerationSponsors())
            {
                safeThis->sponsorSlots = safeThis->cachedRemoteSlots;
                safeThis->selectInitialEligibleSponsor();
                safeThis->syncSponsorUiComponents();
                safeThis->resized();
                safeThis->repaint();
            }
        });
    });
}

void ProgressOverlay::updateOptionalSponsorWebView()
{
#if JUCE_WEB_BROWSER
    if (!allowWebViewCreatives || !isSponsorPanelVisible())
    {
        destroyOptionalSponsorWebView();
        return;
    }

    const auto& slot = sponsorSlots[static_cast<size_t>(activeSponsorIndex)];
    const bool wantsWebView = (slot.creativeType == "webview_html"
                               && slot.htmlSnippet.trim().isNotEmpty()
                               && !ApolloMonetization::containsUnsafeHtmlMarkers(slot.htmlSnippet));

    if (!wantsWebView)
    {
        destroyOptionalSponsorWebView();
        return;
    }

    if (sponsorWebView == nullptr)
    {
        const auto sponsorUdf = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory)
                                    .getChildFile("Apollo")
                                    .getChildFile("WebView2")
                                    .getChildFile("Sponsor");
        sponsorUdf.createDirectory();

        auto winOpts = juce::WebBrowserComponent::Options::WinWebView2{}
            .withUserDataFolder(sponsorUdf)
            .withBackgroundColour(AppColours::surfaceRaised)
            .withStatusBarDisabled();

        // Security: strictly zero native integration / zero AddHostObjectToScript.
        auto opts = juce::WebBrowserComponent::Options{}
            .withBackend(juce::WebBrowserComponent::Options::Backend::webview2)
            .withNativeIntegrationEnabled(false)
            .withWinWebView2Options(winOpts);

        sponsorWebView = std::make_unique<SponsorWebView>(opts);
        juce::Component::SafePointer<ProgressOverlay> safeThis(this);
        sponsorWebView->onSafeHttpsLinkActivated = [safeThis](const juce::String& url) {
            if (safeThis != nullptr)
                safeThis->triggerSponsorClick(url);
        };
        addChildComponent(*sponsorWebView);
        loadedWebViewSlotId.clear();
    }

    if (loadedWebViewSlotId != slot.id)
    {
        loadedWebViewSlotId = slot.id;
        sponsorWebView->loadSandboxedHtmlSnippet(slot.htmlSnippet);
    }
#endif
}

void ProgressOverlay::destroyOptionalSponsorWebView()
{
#if JUCE_WEB_BROWSER
    if (sponsorWebView != nullptr)
    {
        removeChildComponent(sponsorWebView.get());
        sponsorWebView.reset();
    }
    loadedWebViewSlotId.clear();
#endif
}

//==============================================================================
void ProgressOverlay::addListener(Listener* listener)
{
    listeners.add(listener);
}

void ProgressOverlay::removeListener(Listener* listener)
{
    listeners.remove(listener);
}
