/*
  ==============================================================================

    TakeLaneComponent.cpp

    Implementation of compact Horizontal Comp Matrix take lane UI components.

  ==============================================================================
*/

#include "TakeLaneComponent.h"
#include "Theme/ColourScheme.h"

namespace
{
    const juce::Colour kLikeEmeraldColour     { 0xFF1F9D6A };
    const juce::Colour kDislikeCrimsonColour  { 0xFFB33A46 };
    const juce::Colour kPickFavoritesAccent   { 0xFFD97724 };

    // Role accent bar colours (Drums blue, Bass green, Keys orange, Lead purple, Pad pink)
    const juce::Colour kRoleDrumsBlue         { 0xFF3B9EFF };
    const juce::Colour kRoleBassGreen         { 0xFF2ECC71 };
    const juce::Colour kRoleKeysOrange        { 0xFFF08C2E };
    const juce::Colour kRoleLeadPurple        { 0xFF9B6BFF };
    const juce::Colour kRolePadPink           { 0xFFEC6BA9 };
    const juce::Colour kRoleDefaultSlate      { 0xFF7B8FA6 };

    TakeRating intToTakeRating(int value)
    {
        if (value > 0)
            return TakeRating::Liked;
        if (value < 0)
            return TakeRating::Disliked;
        return TakeRating::None;
    }

    juce::String toTitleCaseAscii(const juce::String& raw)
    {
        juce::String cleaned = raw.trim().replaceCharacter('_', ' ').replaceCharacter('-', ' ');
        if (cleaned.isEmpty())
            return {};

        juce::String result;
        bool capNext = true;
        for (int i = 0; i < cleaned.length(); ++i)
        {
            const juce::juce_wchar ch = cleaned[i];
            if (ch == ' ')
            {
                if (result.isNotEmpty() && !result.endsWithChar(' '))
                    result << ' ';
                capNext = true;
            }
            else if (capNext)
            {
                result << juce::CharacterFunctions::toUpperCase(ch);
                capNext = false;
            }
            else
            {
                result << juce::CharacterFunctions::toLowerCase(ch);
            }
        }
        return result.trim();
    }

    juce::String stripBracketedTags(const juce::String& raw)
    {
        juce::String out;
        int depth = 0;
        for (int i = 0; i < raw.length(); ++i)
        {
            const juce::juce_wchar ch = raw[i];
            if (ch == '[')
            {
                ++depth;
                continue;
            }
            if (ch == ']')
            {
                if (depth > 0)
                    --depth;
                continue;
            }
            if (depth == 0)
                out << ch;
        }
        return out.trim();
    }

    juce::String stripTakeSuffix(const juce::String& raw)
    {
        const auto lower = raw.toLowerCase();
        const int idx = lower.lastIndexOf("_take_");
        if (idx > 0)
        {
            const auto tail = raw.substring(idx + 6).trim();
            if (tail.isNotEmpty() && tail.containsOnly("0123456789"))
                return raw.substring(0, idx).trim();
        }
        return raw.trim();
    }

    void splitTrackRoleAndDetail(const juce::String& rawTrackName,
                                 juce::String& outRole,
                                 juce::String& outDetail)
    {
        outRole.clear();
        outDetail.clear();

        auto cleaned = stripTakeSuffix(stripBracketedTags(rawTrackName));
        if (cleaned.isEmpty())
            cleaned = rawTrackName.trim();
        if (cleaned.isEmpty())
        {
            outRole = "Track";
            return;
        }

        const int colonPos = cleaned.indexOfChar(':');
        if (colonPos >= 0)
        {
            const auto leftRaw = cleaned.substring(0, colonPos).trim();
            const auto rightRaw = cleaned.substring(colonPos + 1).trim();
            outRole = toTitleCaseAscii(leftRaw);
            outDetail = toTitleCaseAscii(rightRaw);

            if (outRole.isEmpty())
            {
                outRole = outDetail.isNotEmpty() ? outDetail : "Track";
                outDetail.clear();
            }
            else if (outDetail.equalsIgnoreCase(outRole))
            {
                outDetail.clear();
            }
        }
        else
        {
            outRole = toTitleCaseAscii(cleaned);
            if (outRole.isEmpty())
                outRole = cleaned;
        }
    }

    juce::String extractTrackBaseKey(const juce::String& track)
    {
        auto cleaned = stripTakeSuffix(stripBracketedTags(track));
        const int colonPos = cleaned.indexOfChar(':');
        if (colonPos > 0)
            cleaned = cleaned.substring(0, colonPos);
        return cleaned.trim().toLowerCase();
    }
}

//==============================================================================
// Free helper: parseOneBasedTakeIndex
//==============================================================================

int parseOneBasedTakeIndex(const juce::String& takeId)
{
    const auto trimmed = takeId.trim();
    if (trimmed.isEmpty())
        return 0;

    // Reject explicit negative pure numbers such as "-1" or "-02"
    if (trimmed.startsWithChar('-') && trimmed.length() > 1
        && trimmed.substring(1).containsOnly("0123456789"))
    {
        return 0;
    }

    // 1) Pure digits ("1", "01", "2", "12")
    if (trimmed.containsOnly("0123456789"))
    {
        const int val = trimmed.getIntValue();
        return val > 0 ? val : 0;
    }

    // 2) Trailing digit run ("take_002", "take_2", "Take 3", "TAKE-003", "#2", "T02")
    const int len = trimmed.length();
    int digitStart = len;
    while (digitStart > 0 && juce::CharacterFunctions::isDigit(trimmed[digitStart - 1]))
        --digitStart;

    if (digitStart < len)
    {
        // Reject explicit negative sign preceded by separator ("take_-2", "take -2")
        const bool isNegativeAfterSep =
            (digitStart >= 2 && trimmed[digitStart - 1] == '-'
             && (trimmed[digitStart - 2] == '_' || trimmed[digitStart - 2] == ' '));

        if (!isNegativeAfterSep)
        {
            const int val = trimmed.substring(digitStart, len).getIntValue();
            if (val > 0)
                return val;
        }
        return 0;
    }

    // 3) Embedded "take" token followed by optional separator and digits ("take_002_rhythm", "Take 2 (Mix)")
    const auto lower = trimmed.toLowerCase();
    int searchFrom = 0;
    while (true)
    {
        const int pos = lower.indexOf(searchFrom, "take");
        if (pos < 0)
            break;

        int i = pos + 4;
        while (i < len && (trimmed[i] == '_' || trimmed[i] == '-' || trimmed[i] == ' '
                           || trimmed[i] == ':' || trimmed[i] == '#'))
        {
            ++i;
        }

        const int numStart = i;
        while (i < len && juce::CharacterFunctions::isDigit(trimmed[i]))
            ++i;

        if (i > numStart)
        {
            const int val = trimmed.substring(numStart, i).getIntValue();
            if (val > 0)
                return val;
        }

        searchFrom = pos + 4;
    }

    return 0;
}

//==============================================================================
// TakeLaneItem
//==============================================================================

TakeLaneItem::TakeLaneItem(const TakeLane& take, int indexNumber)
    : takeLane(take),
      displayNumber(indexNumber),
      displayLabel(formatTakeDisplayLabel(take, indexNumber)),
      variationLabel(formatVariationLabel(take.variationType)),
      compactVariationLabel(formatCompactVariationLabel(take.variationType))
{
    setMouseCursor(juce::MouseCursor::PointingHandCursor);
    setTooltip(buildTakeTooltip(takeLane, displayLabel, variationLabel));

    // Single compact Play/Stop toggle button
    playToggleButton.setClickingTogglesState(false);
    playToggleButton.getProperties().set("fontSize", 10.5f);
    playToggleButton.onClick = [this]()
    {
        if (playing)
        {
            if (onStopClicked)
                onStopClicked();
        }
        else
        {
            if (onPlayClicked)
                onPlayClicked(takeLane.takeId, takeLane.midiPath);
        }
    };
    updatePlayButtonVisuals();

    // Mutually exclusive Like / Dislike toggle buttons
    for (auto* b : { &likeButton, &dislikeButton })
    {
        b->setClickingTogglesState(false);
        b->setColour(juce::TextButton::buttonColourId, AppColours::surfaceRaised);
        b->setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
        b->setColour(juce::TextButton::textColourOnId, juce::Colours::white);
        b->getProperties().set("fontSize", 10.5f);
    }
    likeButton.setColour(juce::TextButton::buttonOnColourId, kLikeEmeraldColour);
    dislikeButton.setColour(juce::TextButton::buttonOnColourId, kDislikeCrimsonColour);

    likeButton.setTooltip("Like " + displayLabel);
    dislikeButton.setTooltip("Dislike " + displayLabel);

    likeButton.onClick = [this]()
    {
        handleRatingButtonClicked(TakeRating::Liked);
    };
    dislikeButton.onClick = [this]()
    {
        handleRatingButtonClicked(TakeRating::Disliked);
    };

    addAndMakeVisible(playToggleButton);
    addAndMakeVisible(likeButton);
    addAndMakeVisible(dislikeButton);
}

void TakeLaneItem::updatePlayButtonVisuals()
{
    playToggleButton.setButtonText(playing ? "[]" : ">");
    playToggleButton.setTooltip(playing ? "Stop audition" : ("Audition " + displayLabel));

    if (playing)
    {
        playToggleButton.setColour(juce::TextButton::buttonColourId, AppColours::error.withAlpha(0.90f));
        playToggleButton.setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    }
    else
    {
        playToggleButton.setColour(juce::TextButton::buttonColourId, AppColours::buttonBg);
        playToggleButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    }
}

void TakeLaneItem::handleRatingButtonClicked(TakeRating clickedRating)
{
    const TakeRating nextRating = (rating == clickedRating) ? TakeRating::None : clickedRating;
    setRating(nextRating);

    if (onRatingChanged)
        onRatingChanged(takeLane.takeId, rating);

    const bool likedNow = (rating == TakeRating::Liked);
    if (onKeepToggled)
        onKeepToggled(takeLane.takeId, likedNow);
    if (onFavoriteToggled)
        onFavoriteToggled(takeLane.takeId, likedNow);
}

void TakeLaneItem::paint(juce::Graphics& g)
{
    const auto bounds = getLocalBounds().toFloat().reduced(0.75f);
    constexpr float cornerRadius = 5.0f;

    // Card surface fill
    juce::Colour bgColour = AppColours::surfaceAlt;
    if (playing)
        bgColour = AppColours::success.withAlpha(selected ? 0.24f : 0.16f);
    else if (selected)
        bgColour = AppColours::primary.withAlpha(0.20f);
    else if (rating == TakeRating::Disliked)
        bgColour = AppColours::surfaceAlt.interpolatedWith(kDislikeCrimsonColour, 0.11f);
    else if (hovered)
        bgColour = AppColours::rowHover;

    g.setColour(bgColour);
    g.fillRoundedRectangle(bounds, cornerRadius);

    // Card border (crisp 1.5px accent border when active)
    juce::Colour borderColour = AppColours::borderSubtle;
    float borderThickness = 1.0f;

    if (selected)
    {
        borderThickness = 1.5f;
        if (playing)
            borderColour = AppColours::success;
        else if (rating == TakeRating::Liked)
            borderColour = kLikeEmeraldColour;
        else
            borderColour = AppColours::primaryLight;
    }
    else if (hovered)
    {
        borderColour = AppColours::border.brighter(0.35f);
    }
    else if (rating == TakeRating::Liked)
    {
        borderColour = kLikeEmeraldColour.withAlpha(0.60f);
    }
    else if (rating == TakeRating::Disliked)
    {
        borderColour = kDislikeCrimsonColour.withAlpha(0.45f);
    }

    g.setColour(borderColour);
    g.drawRoundedRectangle(bounds, cornerRadius, borderThickness);

    // Center content area strictly between playToggleButton and likeButton (guaranteed zero overlap)
    const int contentLeft = playToggleButton.getRight() + 5;
    const int contentRight = likeButton.getX() - 4;
    if (contentRight - contentLeft <= 12)
        return;

    auto contentArea = juce::Rectangle<int>(contentLeft, 0, contentRight - contentLeft, getHeight());

    // Glowing accent dot on active take card
    if (selected && contentArea.getWidth() >= 44)
    {
        const juce::Colour dotColour = playing
            ? AppColours::success
            : (rating == TakeRating::Liked ? kLikeEmeraldColour : AppColours::mpcAccentStrong);

        const float cx = (float)contentArea.getX() + 4.5f;
        const float cy = (float)getHeight() * 0.5f;

        g.setColour(dotColour.withAlpha(0.26f));
        g.fillEllipse(cx - 5.0f, cy - 5.0f, 10.0f, 10.0f);

        g.setColour(dotColour);
        g.fillEllipse(cx - 2.75f, cy - 2.75f, 5.5f, 5.5f);

        contentArea.removeFromLeft(11);
    }

    // Crisp Take label ("Take 1", "Take 2", "Take 3")
    const juce::Font labelFont(juce::FontOptions(12.0f, selected ? juce::Font::bold : juce::Font::plain));
    const int idealLabelW = juce::GlyphArrangement::getStringWidthInt(labelFont, displayLabel) + 4;
    const int labelW = juce::jmin(contentArea.getWidth(), idealLabelW);
    auto labelRect = contentArea.removeFromLeft(labelW);

    juce::Colour labelColour = selected ? AppColours::textPrimary : AppColours::textPrimary.withAlpha(0.84f);
    if (!selected && rating == TakeRating::Disliked)
        labelColour = AppColours::textSecondary.withAlpha(0.75f);

    g.setColour(labelColour);
    g.setFont(labelFont);
    g.drawText(displayLabel, labelRect, juce::Justification::centredLeft, true);

    // Optional tiny variation pill (Mix / Rhy / Mel / etc.) ONLY when card width >= 175px
    if (getWidth() >= 175 && compactVariationLabel.isNotEmpty() && contentArea.getWidth() >= 34)
    {
        contentArea.removeFromLeft(5);

        const juce::Font pillFont(juce::FontOptions(10.0f, juce::Font::bold));
        const int pillW = juce::jlimit(28, 40, juce::GlyphArrangement::getStringWidthInt(pillFont, compactVariationLabel) + 10);

        if (contentArea.getWidth() >= pillW)
        {
            auto pillArea = contentArea.removeFromLeft(pillW);
            auto pillBounds = pillArea.withSizeKeepingCentre(pillW, 16).toFloat();

            const auto varLower = takeLane.variationType.trim().toLowerCase();
            juce::Colour pillColour = AppColours::accent;
            if (varLower == "rhythm")
                pillColour = kRoleDrumsBlue;
            else if (varLower == "melody" || varLower == "pitch")
                pillColour = kRoleLeadPurple;
            else if (varLower == "timing")
                pillColour = AppColours::mpcAccent;
            else if (varLower == "velocity" || varLower == "dynamics")
                pillColour = AppColours::mpcAmber;
            else if (varLower == "combined")
                pillColour = kRoleKeysOrange;
            else if (varLower == "harmony")
                pillColour = kRolePadPink;
            else
                pillColour = AppColours::textSecondary;

            g.setColour(pillColour.withAlpha(0.18f));
            g.fillRoundedRectangle(pillBounds, 3.0f);
            g.setColour(pillColour.withAlpha(0.55f));
            g.drawRoundedRectangle(pillBounds, 3.0f, 1.0f);

            g.setColour(AppColours::textPrimary.withAlpha(0.90f));
            g.setFont(pillFont);
            g.drawText(compactVariationLabel, pillBounds, juce::Justification::centred, false);
        }
    }
}

void TakeLaneItem::resized()
{
    const int w = getWidth();
    const int h = getHeight();
    const int btnH = juce::jmin(20, juce::jmax(16, h - 6));
    const int btnY = (h - btnH) / 2;

    const bool wideCard = (w >= 230);
    const bool ultraNarrow = (w < 135);

    const int padX = ultraNarrow ? 3 : 4;
    const int playW = ultraNarrow ? 22 : 24;

    playToggleButton.setBounds(padX, btnY, playW, btnH);

    // Responsive Like / Dislike buttons
    const int likeW = wideCard ? 40 : (ultraNarrow ? 22 : 26);
    const int dislikeW = wideCard ? 50 : (ultraNarrow ? 22 : 26);
    const int gap = wideCard ? 4 : (ultraNarrow ? 2 : 3);

    likeButton.setButtonText(wideCard ? "Like" : "+");
    dislikeButton.setButtonText(wideCard ? "Dislike" : "-");

    const int dislikeX = juce::jmax(playToggleButton.getRight() + 4, w - padX - dislikeW);
    const int likeX = juce::jmax(playToggleButton.getRight() + 2, dislikeX - gap - likeW);

    likeButton.setBounds(likeX, btnY, likeW, btnH);
    dislikeButton.setBounds(dislikeX, btnY, dislikeW, btnH);
}

void TakeLaneItem::mouseDown(const juce::MouseEvent& e)
{
    juce::ignoreUnused(e);
    if (!selected && onSelected)
        onSelected(takeLane.takeId, takeLane.midiPath);
}

void TakeLaneItem::mouseEnter(const juce::MouseEvent& e)
{
    juce::ignoreUnused(e);
    hovered = true;
    repaint();
}

void TakeLaneItem::mouseExit(const juce::MouseEvent& e)
{
    juce::ignoreUnused(e);
    hovered = false;
    repaint();
}

void TakeLaneItem::setSelected(bool shouldBeSelected)
{
    if (selected != shouldBeSelected)
    {
        selected = shouldBeSelected;
        repaint();
    }
}

void TakeLaneItem::setPlaying(bool shouldBePlaying)
{
    if (playing != shouldBePlaying)
    {
        playing = shouldBePlaying;
        updatePlayButtonVisuals();
        repaint();
    }
}

void TakeLaneItem::setRating(TakeRating newRating)
{
    rating = newRating;
    likeButton.setToggleState(rating == TakeRating::Liked, juce::dontSendNotification);
    dislikeButton.setToggleState(rating == TakeRating::Disliked, juce::dontSendNotification);
    repaint();
}

juce::String TakeLaneItem::formatTakeDisplayLabel(const TakeLane& take, int indexNumber)
{
    if (indexNumber > 0)
        return "Take " + juce::String(indexNumber);

    const int parsed = parseOneBasedTakeIndex(take.takeId);
    if (parsed > 0)
        return "Take " + juce::String(parsed);

    const auto id = take.takeId.trim();
    if (id.isNotEmpty())
        return id;

    return "Take 1";
}

juce::String TakeLaneItem::formatVariationLabel(const juce::String& variationType)
{
    const auto lower = variationType.trim().toLowerCase();
    if (lower.isEmpty() || lower == "original" || lower == "base")
        return "Original";
    if (lower == "combined")
        return "Combined";
    if (lower == "rhythm")
        return "Rhythm";
    if (lower == "melody")
        return "Melody";
    if (lower == "pitch")
        return "Pitch";
    if (lower == "timing")
        return "Timing";
    if (lower == "velocity" || lower == "dynamics")
        return "Dynamics";
    if (lower == "harmony")
        return "Harmony";
    return toTitleCaseAscii(variationType);
}

juce::String TakeLaneItem::formatCompactVariationLabel(const juce::String& variationType)
{
    const auto lower = variationType.trim().toLowerCase();
    if (lower.isEmpty() || lower == "original" || lower == "base")
        return "Orig";
    if (lower == "combined")
        return "Mix";
    if (lower == "rhythm")
        return "Rhy";
    if (lower == "melody")
        return "Mel";
    if (lower == "pitch")
        return "Pit";
    if (lower == "timing")
        return "Tim";
    if (lower == "velocity" || lower == "dynamics")
        return "Dyn";
    if (lower == "harmony")
        return "Har";

    const auto titled = toTitleCaseAscii(variationType);
    return titled.substring(0, juce::jmin(3, titled.length()));
}

juce::String TakeLaneItem::buildTakeTooltip(const TakeLane& take,
                                            const juce::String& takeLabel,
                                            const juce::String& variationText)
{
    juce::String tip = takeLabel;
    if (take.takeId.isNotEmpty() && take.takeId != takeLabel)
        tip << " (" << take.takeId << ")";

    if (variationText.isNotEmpty())
        tip << " | Variation: " << variationText;

    if (take.seed != 0)
        tip << " | Seed: " << juce::String(take.seed);

    if (take.midiPath.isNotEmpty())
    {
        auto fileName = take.midiPath.fromLastOccurrenceOf("/", false, false);
        fileName = fileName.fromLastOccurrenceOf("\\", false, false);
        tip << " | File: " << (fileName.isNotEmpty() ? fileName : take.midiPath);
    }

    return tip;
}

//==============================================================================
// TrackTakeLaneContainer
//==============================================================================

TrackTakeLaneContainer::TrackTakeLaneContainer(const juce::String& name)
    : trackName(name),
      roleAccentColour(getRoleAccentColour(name))
{
    splitTrackRoleAndDetail(trackName, roleLabel, detailLabel);
    updateHeaderSummary();
}

juce::String TrackTakeLaneContainer::formatShortTrackName(const juce::String& rawTrackName)
{
    juce::String role;
    juce::String detail;
    splitTrackRoleAndDetail(rawTrackName, role, detail);

    if (detail.isNotEmpty())
        return role + " - " + detail;
    return role;
}

juce::Colour TrackTakeLaneContainer::getRoleAccentColour(const juce::String& rawTrackName)
{
    const auto lower = rawTrackName.trim().toLowerCase();

    if (lower.contains("drum") || lower.contains("perc") || lower.contains("kit")
        || lower.contains("kick") || lower.contains("snare") || lower.contains("hat"))
        return kRoleDrumsBlue;

    if (lower.contains("bass") || lower.contains("808") || lower.contains("sub"))
        return kRoleBassGreen;

    if (lower.contains("key") || lower.contains("piano") || lower.contains("rhodes")
        || lower.contains("organ") || lower.contains("clav") || lower.contains("chord")
        || lower.contains("guitar") || lower.contains("gtr"))
        return kRoleKeysOrange;

    if (lower.contains("lead") || lower.contains("synth") || lower.contains("melod")
        || lower.contains("arp") || lower.contains("pluck") || lower.contains("brass")
        || lower.contains("horn") || lower.contains("flute"))
        return kRoleLeadPurple;

    if (lower.contains("pad") || lower.contains("string") || lower.contains("atmos")
        || lower.contains("ambient") || lower.contains("choir") || lower.contains("vox")
        || lower.contains("vocal") || lower.contains("fx"))
        return kRolePadPink;

    return kRoleDefaultSlate;
}

int TrackTakeLaneContainer::getPreferredHeight() const
{
    return rowHeight;
}

void TrackTakeLaneContainer::paint(juce::Graphics& g)
{
    const auto bounds = getLocalBounds().toFloat();

    // Compact horizontal row surface
    g.setColour(AppColours::surface);
    g.fillRoundedRectangle(bounds, Layout::borderRadiusSM);
    g.setColour(AppColours::borderSubtle);
    g.drawRoundedRectangle(bounds.reduced(0.5f), Layout::borderRadiusSM, 1.0f);

    // 3px vertical role-colored accent bar on the left edge
    g.setColour(roleAccentColour);
    g.fillRoundedRectangle(3.0f, 4.0f, 3.0f, juce::jmax(4.0f, bounds.getHeight() - 8.0f), 1.5f);

    // Subtle vertical divider between left track label column and take cards
    g.setColour(AppColours::borderSubtle.withAlpha(0.75f));
    g.fillRect(trackLabelWidth, 4, 1, juce::jmax(1, getHeight() - 8));

    // Smart human-readable short track name inside left 144px label zone
    auto labelArea = juce::Rectangle<int>(10, 0, trackLabelWidth - 14, getHeight());
    const juce::Font roleFont(juce::FontOptions(12.0f, juce::Font::bold));

    if (detailLabel.isEmpty())
    {
        g.setColour(AppColours::textPrimary);
        g.setFont(roleFont);
        g.drawText(roleLabel, labelArea, juce::Justification::centredLeft, true);
    }
    else
    {
        const int roleW = juce::jmin(labelArea.getWidth(), juce::GlyphArrangement::getStringWidthInt(roleFont, roleLabel) + 2);
        auto roleRect = labelArea.removeFromLeft(roleW);

        g.setColour(AppColours::textPrimary);
        g.setFont(roleFont);
        g.drawText(roleLabel, roleRect, juce::Justification::centredLeft, true);

        if (labelArea.getWidth() >= 24)
        {
            const juce::Font detailFont(juce::FontOptions(11.0f, juce::Font::plain));
            g.setColour(AppColours::textSecondary);
            g.setFont(detailFont);
            g.drawText(" - " + detailLabel, labelArea, juce::Justification::centredLeft, true);
        }
    }

    if (takeItems.isEmpty())
    {
        auto emptyCells = getLocalBounds().withTrimmedLeft(trackLabelWidth + 10).withTrimmedRight(8);
        g.setColour(AppColours::textDisabled);
        g.setFont(juce::Font(juce::FontOptions(11.5f)));
        g.drawText("No takes available", emptyCells, juce::Justification::centredLeft, true);
    }
}

void TrackTakeLaneContainer::resized()
{
    const int n = takeItems.size();
    if (n <= 0)
        return;

    const int cellsX = trackLabelWidth + 6;
    const int cellsRightPad = 6;
    const int availW = juce::jmax(0, getWidth() - cellsX - cellsRightPad);
    if (availW <= 0)
        return;

    const int cardH = juce::jmin(takeCardHeight, juce::jmax(20, getHeight() - 4));
    const int cardY = (getHeight() - cardH) / 2;

    const int totalGaps = juce::jmax(0, (n - 1) * takeCardGap);
    const int usableW = juce::jmax(n * 48, availW - totalGaps);
    const int baseCardW = usableW / n;
    const int remainder = juce::jmax(0, usableW - baseCardW * n);

    int x = cellsX;
    for (int i = 0; i < n; ++i)
    {
        const int cardW = baseCardW + (i < remainder ? 1 : 0);
        takeItems[i]->setBounds(x, cardY, cardW, cardH);
        x += cardW + takeCardGap;
    }
}

void TrackTakeLaneContainer::setTakes(const std::vector<TakeLane>& takes)
{
    takeItems.clear();
    selectedTakeId.clear();
    playingTakeId.clear();

    int displayIndex = 1;
    for (const auto& take : takes)
    {
        auto* item = new TakeLaneItem(take, displayIndex++);
        item->onSelected = [this](const juce::String& takeId, const juce::String& midiPath)
        {
            handleTakeSelected(takeId, midiPath);
        };
        item->onPlayClicked = [this](const juce::String& takeId, const juce::String& midiPath)
        {
            handlePlayRequested(takeId, midiPath);
        };
        item->onStopClicked = [this]()
        {
            handleStopRequested();
        };
        item->onRatingChanged = [this](const juce::String& takeId, TakeRating rating)
        {
            handleRatingChanged(takeId, rating);
        };

        takeItems.add(item);
        addAndMakeVisible(item);
    }

    // Select first take by default
    if (!takeItems.isEmpty())
    {
        takeItems[0]->setSelected(true);
        selectedTakeId = takeItems[0]->getTakeLane().takeId;
    }

    updateHeaderSummary();
    resized();
}

void TrackTakeLaneContainer::clearTakes()
{
    takeItems.clear();
    selectedTakeId.clear();
    playingTakeId.clear();
    updateHeaderSummary();
    resized();
}

void TrackTakeLaneContainer::clearPlayingState()
{
    if (playingTakeId.isEmpty())
        return;

    playingTakeId.clear();
    for (auto* item : takeItems)
        item->setPlaying(false);
}

juce::String TrackTakeLaneContainer::resolveTakeId(const juce::String& takeId) const
{
    const auto trimmed = takeId.trim();
    if (trimmed.isEmpty())
        return {};

    // 1) Exact match against item takeId
    for (auto* item : takeItems)
    {
        if (item->getTakeLane().takeId == trimmed)
            return item->getTakeLane().takeId;
    }

    // 2) Case-insensitive match against item takeId
    for (auto* item : takeItems)
    {
        if (item->getTakeLane().takeId.equalsIgnoreCase(trimmed))
            return item->getTakeLane().takeId;
    }

    // 3) Parsed 1-based integer matching either item's parsed take index OR 1-based slot index
    const int parsedTarget = parseOneBasedTakeIndex(trimmed);
    if (parsedTarget > 0)
    {
        for (auto* item : takeItems)
        {
            if (parseOneBasedTakeIndex(item->getTakeLane().takeId) == parsedTarget)
                return item->getTakeLane().takeId;
        }

        if (parsedTarget >= 1 && parsedTarget <= takeItems.size())
            return takeItems[parsedTarget - 1]->getTakeLane().takeId;
    }

    return {};
}

void TrackTakeLaneContainer::selectTake(const juce::String& takeId)
{
    const auto resolved = resolveTakeId(takeId);
    const auto targetId = resolved.isNotEmpty() ? resolved : takeId;

    for (auto* item : takeItems)
    {
        const bool shouldSelect = (item->getTakeLane().takeId == targetId);
        item->setSelected(shouldSelect);
    }
    selectedTakeId = targetId;
    updateHeaderSummary();
}

void TrackTakeLaneContainer::setTakeRating(const juce::String& takeId, TakeRating rating)
{
    const auto resolved = resolveTakeId(takeId);
    if (resolved.isEmpty())
        return;

    for (auto* item : takeItems)
    {
        if (item->getTakeLane().takeId == resolved)
        {
            item->setRating(rating);
            break;
        }
    }
    updateHeaderSummary();
}

std::vector<int> TrackTakeLaneContainer::getTakeRatings() const
{
    std::vector<int> ratings;
    ratings.reserve((size_t)takeItems.size());
    for (auto* item : takeItems)
        ratings.push_back(static_cast<int>(item->getRating()));
    return ratings;
}

juce::String TrackTakeLaneContainer::getTakeMidiPath(const juce::String& takeId) const
{
    const auto resolved = resolveTakeId(takeId);
    if (resolved.isEmpty())
        return {};

    for (auto* item : takeItems)
    {
        if (item->getTakeLane().takeId == resolved)
            return item->getTakeLane().midiPath;
    }
    return {};
}

juce::String TrackTakeLaneContainer::selectFavoriteOrFallback()
{
    if (takeItems.isEmpty())
        return {};

    TakeLaneItem* chosen = nullptr;

    // Priority 1: first Liked take
    for (auto* item : takeItems)
    {
        if (item->getRating() == TakeRating::Liked)
        {
            chosen = item;
            break;
        }
    }

    // Priority 2: first non-Disliked take
    if (chosen == nullptr)
    {
        for (auto* item : takeItems)
        {
            if (item->getRating() != TakeRating::Disliked)
            {
                chosen = item;
                break;
            }
        }
    }

    // Priority 3: fallback to Take 1 if all takes are Disliked
    if (chosen == nullptr)
        chosen = takeItems[0];

    const auto chosenId = chosen->getTakeLane().takeId;
    selectTake(chosenId);
    return chosenId;
}

juce::String TrackTakeLaneContainer::selectFirstTake()
{
    if (takeItems.isEmpty())
        return {};

    const auto firstId = takeItems[0]->getTakeLane().takeId;
    selectTake(firstId);
    return firstId;
}

void TrackTakeLaneContainer::handlePlayRequested(const juce::String& takeId, const juce::String& midiPath)
{
    playingTakeId = takeId;
    for (auto* item : takeItems)
        item->setPlaying(item->getTakeLane().takeId == takeId);

    if (onPlayRequested)
        onPlayRequested(trackName, takeId, midiPath);
}

void TrackTakeLaneContainer::handleStopRequested()
{
    playingTakeId.clear();
    for (auto* item : takeItems)
        item->setPlaying(false);

    if (onStopRequested)
        onStopRequested(trackName);
}

void TrackTakeLaneContainer::handleTakeSelected(const juce::String& takeId, const juce::String& midiPath)
{
    selectTake(takeId);

    if (onTakeSelected)
        onTakeSelected(trackName, takeId, midiPath);
}

void TrackTakeLaneContainer::handleRatingChanged(const juce::String& takeId, TakeRating rating)
{
    updateHeaderSummary();

    if (onTakeRatingChanged)
        onTakeRatingChanged(trackName, takeId, rating);
}

void TrackTakeLaneContainer::updateHeaderSummary()
{
    juce::String tip = trackName;
    if (!takeItems.isEmpty())
    {
        juce::String activeLabel;
        int likedCount = 0;
        for (auto* item : takeItems)
        {
            if (item->isSelected())
                activeLabel = item->getDisplayLabel();
            if (item->getRating() == TakeRating::Liked)
                ++likedCount;
        }

        tip << " | " << juce::String(takeItems.size())
            << (takeItems.size() == 1 ? " take" : " takes");
        if (activeLabel.isNotEmpty())
            tip << " | Active: " << activeLabel;
        if (likedCount > 0)
            tip << " | " << juce::String(likedCount) << " Liked";
    }

    setTooltip(tip);
    repaint();
}

//==============================================================================
// TakeLanePanel::StatusPill
//==============================================================================

void TakeLanePanel::StatusPill::setStatus(const juce::String& newText, juce::Colour newColour)
{
    text = newText;
    colour = newColour;
    setTooltip(newText);
    repaint();
}

void TakeLanePanel::StatusPill::paint(juce::Graphics& g)
{
    if (text.isEmpty() || getWidth() < 44)
        return;

    const auto bounds = getLocalBounds().toFloat().reduced(0.5f, 1.0f);
    g.setColour(colour.withAlpha(0.11f));
    g.fillRoundedRectangle(bounds, 4.0f);
    g.setColour(colour.withAlpha(0.32f));
    g.drawRoundedRectangle(bounds, 4.0f, 1.0f);

    // Compact leading status dot
    const float dotX = bounds.getX() + 7.0f;
    const float dotY = bounds.getCentreY();
    g.setColour(colour);
    g.fillEllipse(dotX - 2.5f, dotY - 2.5f, 5.0f, 5.0f);

    auto textArea = getLocalBounds().withTrimmedLeft(16).withTrimmedRight(6);
    if (textArea.getWidth() <= 8)
        return;

    g.setColour(AppColours::textPrimary.withAlpha(0.88f));
    g.setFont(juce::Font(juce::FontOptions(11.5f)));
    g.drawText(text, textArea, juce::Justification::centredLeft, true);
}

//==============================================================================
// TakeLanePanel
//==============================================================================

TakeLanePanel::TakeLanePanel()
{
    titleLabel.setText("Take Lanes", juce::dontSendNotification);
    titleLabel.setFont(juce::Font(juce::FontOptions(13.5f, juce::Font::bold)));
    titleLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
    titleLabel.setJustificationType(juce::Justification::centredLeft);
    addAndMakeVisible(titleLabel);

    statusPill.setStatus("Click any take to comp live.", AppColours::textSecondary);
    addAndMakeVisible(statusPill);

    // Compact single-row studio toolbar: Pick Favorites | Reset | Save Comp... | X
    pickFavoritesButton.setColour(juce::TextButton::buttonColourId, kPickFavoritesAccent);
    pickFavoritesButton.setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    pickFavoritesButton.getProperties().set("fontSize", 11.5f);
    pickFavoritesButton.setTooltip("Auto-select each track's Liked take (or first non-Disliked take) into the live comp.");
    pickFavoritesButton.onClick = [this]() { handlePickFavoritesClicked(); };
    addAndMakeVisible(pickFavoritesButton);

    resetButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    resetButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    resetButton.getProperties().set("fontSize", 11.5f);
    resetButton.setTooltip("Reset comp selections back to Take 1 / original state.");
    resetButton.onClick = [this]() { handleResetClicked(); };
    addAndMakeVisible(resetButton);

    saveCompButton.setColour(juce::TextButton::buttonColourId, kLikeEmeraldColour);
    saveCompButton.setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    saveCompButton.getProperties().set("fontSize", 11.5f);
    saveCompButton.setTooltip("Export Master WAV, Export Live Mix WAV, Export Comped MIDI, or Save Project.");
    saveCompButton.onClick = [this]() { handleSaveCompClicked(); };
    addAndMakeVisible(saveCompButton);

    closeButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    closeButton.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
    closeButton.getProperties().set("fontSize", 11.5f);
    closeButton.setTooltip("Hide Take Lanes");
    closeButton.onClick = [this]() { handleCloseClicked(); };
    addAndMakeVisible(closeButton);

    emptyLabel.setText("Generate music with Takes > 1 to audition and comp takes here.",
                       juce::dontSendNotification);
    emptyLabel.setFont(juce::Font(juce::FontOptions(12.5f)));
    emptyLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    emptyLabel.setJustificationType(juce::Justification::centred);
    addAndMakeVisible(emptyLabel);

    viewport.setViewedComponent(&containerHolder, false);
    viewport.setScrollBarsShown(true, false);
    viewport.setScrollBarThickness(8);
    addAndMakeVisible(viewport);
}

TakeLanePanel::~TakeLanePanel()
{
}

int TakeLanePanel::getPreferredPanelHeight() const
{
    const int numTracks = trackContainers.size();
    if (numTracks <= 0)
        return headerHeight + 68;

    const int rowStep = TrackTakeLaneContainer::rowHeight + trackRowSpacing;
    const int rowsHeight = numTracks * rowStep - trackRowSpacing;
    const int idealHeight = headerHeight + contentPaddingV * 2 + rowsHeight;
    return juce::jlimit(84, 340, idealHeight);
}

void TakeLanePanel::paint(juce::Graphics& g)
{
    g.fillAll(AppColours::background);

    // Compact 32px header surface & bottom border
    g.setColour(AppColours::surface);
    g.fillRect(0, 0, getWidth(), headerHeight);
    g.setColour(AppColours::border);
    g.drawHorizontalLine(headerHeight - 1, 0.0f, (float)getWidth());
}

void TakeLanePanel::resized()
{
    auto bounds = getLocalBounds();

    // Single compact 32px header row
    auto headerRow = bounds.removeFromTop(headerHeight).reduced(contentPaddingH, 4);
    constexpr int btnGap = 6;

    // Right studio buttons: [Pick Favorites (108)] [Reset (62)] [Save Comp... (104)] [X (28)]
    closeButton.setBounds(headerRow.removeFromRight(28));
    headerRow.removeFromRight(btnGap);
    saveCompButton.setBounds(headerRow.removeFromRight(104));
    headerRow.removeFromRight(btnGap);
    resetButton.setBounds(headerRow.removeFromRight(62));
    headerRow.removeFromRight(btnGap);
    pickFavoritesButton.setBounds(headerRow.removeFromRight(108));
    headerRow.removeFromRight(8);

    // Left: Bold Take Lanes title + compact inline status pill
    const int titleW = juce::jmin(headerRow.getWidth(), 82);
    titleLabel.setBounds(headerRow.removeFromLeft(titleW));

    headerRow.removeFromLeft(6);
    if (headerRow.getWidth() >= 48)
    {
        statusPill.setVisible(true);
        statusPill.setBounds(headerRow);
    }
    else
    {
        statusPill.setVisible(false);
        statusPill.setBounds(0, 0, 0, 0);
    }

    // Main content area
    bounds.reduce(contentPaddingH, contentPaddingV);

    if (trackContainers.isEmpty())
    {
        emptyLabel.setVisible(true);
        viewport.setVisible(false);
        emptyLabel.setBounds(bounds);
    }
    else
    {
        emptyLabel.setVisible(false);
        viewport.setVisible(true);
        viewport.setBounds(bounds);
        updateLayout();
    }
}

void TakeLanePanel::setAvailableTakes(const juce::String& takesJson)
{
    clearAllTakes();

    auto json = juce::JSON::parse(takesJson);
    if (!json.isObject())
        return;

    auto* obj = json.getDynamicObject();
    if (!obj)
        return;

    // Check for "tracks" key (direct response) or root object (tracks as keys)
    auto tracksVar = obj->getProperty("tracks");
    auto* tracksObj = tracksVar.isObject() ? tracksVar.getDynamicObject() : obj;

    if (!tracksObj)
        return;

    for (const auto& prop : tracksObj->getProperties())
    {
        juce::String trackName = prop.name.toString();
        auto takesArray = prop.value;

        if (!takesArray.isArray())
            continue;

        std::vector<TakeLane> takes;
        for (int i = 0; i < takesArray.size(); ++i)
            takes.push_back(TakeLane::fromJson(takesArray[i]));

        if (!takes.empty())
        {
            auto* container = new TrackTakeLaneContainer(trackName);
            container->setTakes(takes);
            container->onTakeSelected = [this](const juce::String& track, const juce::String& takeId, const juce::String& midiPath)
            {
                handleTrackTakeSelected(track, takeId, midiPath);
            };
            container->onPlayRequested = [this](const juce::String& track, const juce::String& takeId, const juce::String& midiPath)
            {
                handlePlayRequested(track, takeId, midiPath);
            };
            container->onStopRequested = [this](const juce::String& track)
            {
                handleStopRequested(track);
            };
            container->onTakeRatingChanged = [this](const juce::String& track, const juce::String& takeId, TakeRating rating)
            {
                handleTrackTakeRatingChanged(track, takeId, rating);
            };
            trackContainers.add(container);
            containerHolder.addAndMakeVisible(container);
        }
    }

    if (trackContainers.isEmpty())
    {
        setStatusMessage("No takes available yet. Generate with Takes > 1.", AppColours::textSecondary);
    }
    else
    {
        setStatusMessage("Click any take to comp live, Like favorites, then Save Comp.", AppColours::textSecondary);
    }

    resized();
}

void TakeLanePanel::clearAllTakes()
{
    trackContainers.clear();
    setStatusMessage("Click any take to comp live.", AppColours::textSecondary);
    resized();
}

void TakeLanePanel::confirmTakeSelection(const juce::String& track, const juce::String& takeId)
{
    juce::String displayTake = takeId;
    if (auto* container = findTrackContainer(track))
    {
        const auto resolved = container->resolveTakeId(takeId);
        if (resolved.isNotEmpty())
        {
            container->selectTake(resolved);
            const int parsed = parseOneBasedTakeIndex(resolved);
            if (parsed > 0)
                displayTake = "Take " + juce::String(parsed);
        }
    }

    setStatusMessage("Confirmed " + TrackTakeLaneContainer::formatShortTrackName(track) + ": " + displayTake,
                     AppColours::success);
}

void TakeLanePanel::setSelectedTakeForTrack(const juce::String& track, const juce::String& takeId, bool notifyListeners)
{
    auto* container = findTrackContainer(track);
    if (container == nullptr)
        return;

    const auto resolved = container->resolveTakeId(takeId);
    if (resolved.isEmpty())
        return;

    container->selectTake(resolved);

    if (notifyListeners)
    {
        const auto midiPath = container->getTakeMidiPath(resolved);
        handleTrackTakeSelected(container->getTrackName(), resolved, midiPath);
    }
}

void TakeLanePanel::setTakeRatingForTrack(const juce::String& track, const juce::String& takeId, int rating)
{
    auto* container = findTrackContainer(track);
    if (container == nullptr)
        return;

    container->setTakeRating(takeId, intToTakeRating(rating));
}

std::map<juce::String, juce::String> TakeLanePanel::getSelectedTakesMap() const
{
    std::map<juce::String, juce::String> result;
    for (auto* container : trackContainers)
    {
        const auto selectedId = container->getSelectedTakeId();
        if (selectedId.isNotEmpty())
            result[container->getTrackName()] = selectedId;
    }
    return result;
}

std::map<juce::String, juce::String> TakeLanePanel::applyPickFavoritesSelection()
{
    std::map<juce::String, juce::String> selectedMap;
    for (auto* container : trackContainers)
    {
        const auto chosenId = container->selectFavoriteOrFallback();
        if (chosenId.isNotEmpty())
            selectedMap[container->getTrackName()] = chosenId;
    }
    return selectedMap;
}

std::vector<int> TakeLanePanel::getTakeRatingsForTrack(const juce::String& track) const
{
    if (auto* container = findTrackContainer(track))
        return container->getTakeRatings();
    return {};
}

juce::String TakeLanePanel::getTakeMidiPath(const juce::String& track, const juce::String& takeId) const
{
    if (auto* container = findTrackContainer(track))
        return container->getTakeMidiPath(takeId);
    return {};
}

void TakeLanePanel::setStatusMessage(const juce::String& text, juce::Colour colour)
{
    statusPill.setStatus(text, colour);
}

void TakeLanePanel::addListener(Listener* listener)
{
    listeners.add(listener);
}

void TakeLanePanel::removeListener(Listener* listener)
{
    listeners.remove(listener);
}

TrackTakeLaneContainer* TakeLanePanel::findTrackContainer(const juce::String& track) const
{
    const auto trimmed = track.trim();
    if (trimmed.isEmpty())
        return nullptr;

    // 1) Exact match
    for (auto* container : trackContainers)
    {
        if (container->getTrackName() == trimmed)
            return container;
    }

    // 2) Case-insensitive match
    for (auto* container : trackContainers)
    {
        if (container->getTrackName().trim().equalsIgnoreCase(trimmed))
            return container;
    }

    // 3) Unique base-role match (e.g. "Drums" <-> "Drums: g_funk_kit [rimshot_cowbell_pocket]")
    const auto targetBase = extractTrackBaseKey(trimmed);
    if (targetBase.isNotEmpty())
    {
        TrackTakeLaneContainer* matched = nullptr;
        int matchCount = 0;
        for (auto* container : trackContainers)
        {
            if (extractTrackBaseKey(container->getTrackName()) == targetBase)
            {
                matched = container;
                ++matchCount;
            }
        }
        if (matchCount == 1)
            return matched;
    }

    return nullptr;
}

void TakeLanePanel::handleTrackTakeSelected(const juce::String& track, const juce::String& takeId, const juce::String& midiPath)
{
    const int parsed = parseOneBasedTakeIndex(takeId);
    const juce::String takeLabel = parsed > 0 ? ("Take " + juce::String(parsed)) : takeId;
    setStatusMessage("Comp: " + TrackTakeLaneContainer::formatShortTrackName(track) + " -> " + takeLabel,
                     AppColours::primary);

    listeners.call([track, takeId, midiPath](Listener& l)
    {
        l.takeSelected(track, takeId, midiPath);
    });
}

void TakeLanePanel::handlePlayRequested(const juce::String& track, const juce::String& takeId, const juce::String& midiPath)
{
    // Audition playback is single-track globally: clear playing state on sibling track rows
    for (auto* container : trackContainers)
    {
        if (container->getTrackName() != track)
            container->clearPlayingState();
    }

    listeners.call([track, takeId, midiPath](Listener& l)
    {
        l.takePlayRequested(track, takeId, midiPath);
    });
}

void TakeLanePanel::handleStopRequested(const juce::String& track)
{
    listeners.call([track](Listener& l)
    {
        l.takeStopRequested(track);
    });
}

void TakeLanePanel::handleTrackTakeRatingChanged(const juce::String& track, const juce::String& takeId, TakeRating rating)
{
    const int ratingInt = static_cast<int>(rating);
    const int parsed = parseOneBasedTakeIndex(takeId);
    const juce::String takeLabel = parsed > 0 ? ("Take " + juce::String(parsed)) : takeId;
    const juce::String shortTrack = TrackTakeLaneContainer::formatShortTrackName(track);

    if (rating == TakeRating::Liked)
        setStatusMessage("Liked " + shortTrack + " " + takeLabel + ".", kLikeEmeraldColour);
    else if (rating == TakeRating::Disliked)
        setStatusMessage("Disliked " + shortTrack + " " + takeLabel + ".", kDislikeCrimsonColour);
    else
        setStatusMessage("Cleared rating for " + shortTrack + " " + takeLabel + ".", AppColours::textSecondary);

    listeners.call([track, takeId, ratingInt](Listener& l)
    {
        l.takeRatingChanged(track, takeId, ratingInt);
    });
}

void TakeLanePanel::handlePickFavoritesClicked()
{
    if (trackContainers.isEmpty())
    {
        setStatusMessage("No takes loaded to pick favorites from.", AppColours::textSecondary);
        return;
    }

    const auto selectedMap = applyPickFavoritesSelection();
    setStatusMessage("Picked favorites across " + juce::String((int)selectedMap.size()) + " tracks.",
                     kLikeEmeraldColour);

    listeners.call([](Listener& l)
    {
        l.pickFavoritesRequested();
    });
}

void TakeLanePanel::handleResetClicked()
{
    for (auto* container : trackContainers)
        container->selectFirstTake();

    setStatusMessage("Reset comp selections to Take 1.", AppColours::warning);

    listeners.call([](Listener& l)
    {
        l.revertCompRequested();
    });
}

void TakeLanePanel::handleSaveCompClicked()
{
    juce::PopupMenu menu;
    menu.addItem(1, "Export Master WAV (Backend Rendered)...");
    menu.addItem(2, "Export Live Mix WAV...");
    menu.addItem(3, "Export Comped MIDI (.mid)...");
    menu.addSeparator();
    menu.addItem(4, "Save Project (.mmg)...");

    juce::Component::SafePointer<TakeLanePanel> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&saveCompButton),
                       [safeThis](int choice)
                       {
                           if (safeThis == nullptr || choice == 0)
                               return;

                           if (choice == 1)
                           {
                               safeThis->setStatusMessage("Exporting Master WAV (backend render)...", AppColours::warning);
                               safeThis->listeners.call([](Listener& l) { l.saveCompMasterWavRequested(); });
                           }
                           else if (choice == 2)
                           {
                               safeThis->setStatusMessage("Exporting Live Mix WAV...", AppColours::primary);
                               safeThis->listeners.call([](Listener& l) { l.saveCompLiveMixWavRequested(); });
                           }
                           else if (choice == 3)
                           {
                               safeThis->setStatusMessage("Exporting Comped MIDI (.mid)...", AppColours::primary);
                               safeThis->listeners.call([](Listener& l) { l.saveCompMidiRequested(); });
                           }
                           else if (choice == 4)
                           {
                               safeThis->setStatusMessage("Saving Project (.mmg)...", kLikeEmeraldColour);
                               safeThis->listeners.call([](Listener& l) { l.saveCompProjectRequested(); });
                           }
                       });
}

void TakeLanePanel::handleCloseClicked()
{
    listeners.call([](Listener& l)
    {
        l.closeTakeLanesRequested();
    });
}

void TakeLanePanel::updateLayout()
{
    const int n = trackContainers.size();
    int totalHeight = 0;
    for (int i = 0; i < n; ++i)
    {
        totalHeight += trackContainers[i]->getPreferredHeight();
        if (i + 1 < n)
            totalHeight += trackRowSpacing;
    }

    const bool needsScroll = totalHeight > viewport.getHeight();
    const int scrollReserve = needsScroll ? (viewport.getScrollBarThickness() + 2) : 0;
    const int holderWidth = juce::jmax(0, viewport.getWidth() - scrollReserve);

    containerHolder.setBounds(0, 0, holderWidth, totalHeight);

    int y = 0;
    for (int i = 0; i < n; ++i)
    {
        auto* container = trackContainers[i];
        const int h = container->getPreferredHeight();
        container->setBounds(0, y, holderWidth, h);
        y += h + trackRowSpacing;
    }
}
