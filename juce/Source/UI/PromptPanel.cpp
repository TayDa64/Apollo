/*
  ==============================================================================

    PromptPanel.cpp
    
    Implementation of the full-vertical, collapsible Producer Agent Rail
    (Slice 1: live streaming cards, collapsible tool activity pills,
    Ask | 1-Click | Auto agency modes, toggleable session context chip,
    .mmg multi-thread persistence, and Agent Settings/Usage/Memory dialog).

  ==============================================================================
*/

#include "PromptPanel.h"
#include "../Project/DawToolExecutor.h"
#include "Theme/ColourScheme.h"
#include "Theme/LayoutConstants.h"
#include <cmath>
#include <string>
#include <thread>

namespace
{
juce::File& getStaticThreadStoreOverride()
{
    static juce::File overrideFile;
    return overrideFile;
}

bool isAsciiAlpha(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

bool isAsciiDigit(char c)
{
    return c >= '0' && c <= '9';
}

bool isAsciiAlnum(char c)
{
    return isAsciiAlpha(c) || isAsciiDigit(c);
}

juce::String formatUpdateAvailableStatus(const ApolloUpdates::UpdateManifest& manifest)
{
    juce::String versionLabel = manifest.latestVersion.trim();
    if (versionLabel.startsWithIgnoreCase("v"))
        versionLabel = versionLabel.substring(1).trim();
    if (versionLabel.isEmpty())
        versionLabel = "new";

    juce::String status = "Update v" + versionLabel + " available";
    if (manifest.sizeBytes > 0)
    {
        const double bytes = static_cast<double>(manifest.sizeBytes);
        constexpr double kBytesPerMb = 1024.0 * 1024.0;
        constexpr double kBytesPerGb = 1024.0 * 1024.0 * 1024.0;
        if (bytes >= kBytesPerGb)
            status << " (" << juce::String(bytes / kBytesPerGb, 1) << " GB)";
        else if (bytes >= kBytesPerMb)
            status << " (" << juce::String(static_cast<juce::int64>(std::llround(bytes / kBytesPerMb))) << " MB)";
        else
            status << " (" << juce::String(juce::jmax<juce::int64>(1, static_cast<juce::int64>(manifest.sizeBytes / 1024))) << " KB)";
    }
    return status;
}

const juce::Identifier kDurationPresetIdProp("durationPresetId");
const juce::Identifier kDurationSecondsProp("durationSeconds");

juce::String prettifyGenreSlug(const juce::String& raw)
{
    auto clean = raw.trim().replaceCharacter('_', ' ').replaceCharacter('-', ' ');
    if (clean.isEmpty())
        return {};
    juce::StringArray words;
    words.addTokens(clean, " ", "");
    words.removeEmptyStrings();
    for (int i = 0; i < words.size(); ++i)
    {
        auto w = words[i];
        if (w.equalsIgnoreCase("rnb"))
            words.set(i, "R&B");
        else if (w.equalsIgnoreCase("g") && i + 1 < words.size() && words[i + 1].equalsIgnoreCase("funk"))
            words.set(i, "G");
        else
            words.set(i, w.substring(0, 1).toUpperCase() + w.substring(1).toLowerCase());
    }
    return words.joinIntoString(" ");
}

juce::String normalizeStemConditioningMode(const juce::String& raw)
{
    auto clean = raw.trim();
    for (int pass = 0; pass < 4; ++pass)
    {
        const auto prev = clean;
        clean = clean.trim();
        if (clean.startsWith("**") && clean.endsWith("**") && clean.length() >= 4)
            clean = clean.substring(2, clean.length() - 2);
        else if (clean.startsWith("__") && clean.endsWith("__") && clean.length() >= 4)
            clean = clean.substring(2, clean.length() - 2);
        else if (clean.length() >= 2
                 && ((clean.startsWithChar('`') && clean.endsWithChar('`'))
                     || (clean.startsWithChar('"') && clean.endsWithChar('"'))
                     || (clean.startsWithChar('\'') && clean.endsWithChar('\''))
                     || (clean.startsWithChar('*') && clean.endsWithChar('*'))
                     || (clean.startsWithChar('<') && clean.endsWithChar('>'))))
            clean = clean.substring(1, clean.length() - 1);
        clean = clean.trim();
        while (clean.endsWithChar('.') || clean.endsWithChar(',') || clean.endsWithChar(';'))
            clean = clean.dropLastCharacters(1).trim();
        if (clean == prev)
            break;
    }

    auto slug = clean.toLowerCase()
                    .replaceCharacter('-', '_')
                    .replaceCharacter(' ', '_')
                    .replace("+", "_");
    while (slug.contains("__"))
        slug = slug.replace("__", "_");

    if (slug == "prompt_only" || slug == "prompt")
        return "prompt_only";
    if (slug == "drums_bass_only" || slug == "drums_bass" || slug == "drums_and_bass")
        return "drums_bass_only";
    if (slug == "rhythm_bed" || slug == "rhythm")
        return "rhythm_bed";
    if (slug == "full_mix" || slug == "full")
        return "full_mix";
    return {};
}

juce::String stripMarkdownPromptWrappers(const juce::String& raw)
{
    auto clean = PromptPanel::stripMemoryDiagnostics(raw).trim();
    for (int pass = 0; pass < 6; ++pass)
    {
        const auto prev = clean;
        clean = clean.trim();
        if (clean.startsWith("**") && clean.endsWith("**") && clean.length() >= 4)
            clean = clean.substring(2, clean.length() - 2);
        else if (clean.startsWith("__") && clean.endsWith("__") && clean.length() >= 4)
            clean = clean.substring(2, clean.length() - 2);
        else if (clean.length() >= 2
                 && ((clean.startsWithChar('`') && clean.endsWithChar('`'))
                     || (clean.startsWithChar('"') && clean.endsWithChar('"'))
                     || (clean.startsWithChar('\'') && clean.endsWithChar('\''))
                     || (clean.startsWithChar('*') && clean.endsWithChar('*'))))
            clean = clean.substring(1, clean.length() - 1);
        clean = clean.trim();
        if (clean == prev)
            break;
    }
    return PromptPanel::sanitizeSuggestedPrompt(clean);
}

bool matchDirectiveLine(const juce::String& rawLine,
                        const juce::String& tagName,
                        juce::String& outValue)
{
    auto line = rawLine.trim();
    while (line.startsWith("- ") || line.startsWith("* ") || line.startsWith("+ ") || line.startsWith("> "))
        line = line.substring(2).trimStart();
    if (line.startsWithChar('>'))
        line = line.substring(1).trimStart();

    const int colonIdx = line.indexOfChar(':');
    if (colonIdx < 0)
        return false;

    const juce::String rawLhs = line.substring(0, colonIdx).trim();
    const juce::String lhs = rawLhs.removeCharacters("*_`").trim().toLowerCase().replaceCharacter(' ', '_');
    if (lhs != tagName.toLowerCase())
        return false;

    juce::String rhs = line.substring(colonIdx + 1).trim();
    if (rawLhs.startsWith("**") && !rawLhs.endsWith("**") && rhs.startsWith("**"))
        rhs = rhs.substring(2).trimStart();
    else if (rawLhs.startsWith("__") && !rawLhs.endsWith("__") && rhs.startsWith("__"))
        rhs = rhs.substring(2).trimStart();
    else if (rawLhs.startsWithChar('`') && !rawLhs.endsWithChar('`') && rhs.startsWithChar('`'))
        rhs = rhs.substring(1).trimStart();
    else if (rawLhs.startsWithChar('*') && !rawLhs.endsWithChar('*') && rhs.startsWithChar('*'))
        rhs = rhs.substring(1).trimStart();

    outValue = rhs.trim();
    return true;
}

struct ParsedStemProposal
{
    bool found = false;
    bool hasExplicitStemPromptTag = false;
    bool hasExplicitMode = false;
    juce::String stemPrompt;
    juce::String conditioningMode;
    juce::String cleanedProseBody;
};

ParsedStemProposal parseStemProposalDetails(const juce::String& reply, bool allowGenericPromptFallback)
{
    ParsedStemProposal result;
    if (reply.trim().isEmpty())
        return result;

    const juce::String normalized = reply.replace("\r\n", "\n").replaceCharacter('\r', '\n');
    juce::StringArray lines;
    lines.addLines(normalized);

    std::vector<bool> isDirectiveLine((size_t)lines.size(), false);
    juce::String explicitStemPrompt;
    juce::String genericPrompt;
    juce::String explicitMode;

    auto isAnyDirective = [](const juce::String& l) -> bool {
        juce::String dummy;
        return matchDirectiveLine(l, "stem_prompt", dummy)
            || matchDirectiveLine(l, "stem_mode", dummy)
            || matchDirectiveLine(l, "prompt", dummy);
    };

    for (int i = 0; i < lines.size(); ++i)
    {
        juce::String val;
        if (matchDirectiveLine(lines[i], "stem_prompt", val))
        {
            isDirectiveLine[(size_t)i] = true;
            if (val.isEmpty())
            {
                for (int j = i + 1; j < lines.size(); ++j)
                {
                    if (lines[j].trim().isEmpty())
                        continue;
                    if (!isAnyDirective(lines[j]))
                    {
                        val = lines[j].trim();
                        isDirectiveLine[(size_t)j] = true;
                    }
                    break;
                }
            }
            const auto cleaned = stripMarkdownPromptWrappers(val);
            if (cleaned.isNotEmpty())
                explicitStemPrompt = cleaned;
        }
        else if (matchDirectiveLine(lines[i], "stem_mode", val))
        {
            isDirectiveLine[(size_t)i] = true;
            if (val.isEmpty())
            {
                for (int j = i + 1; j < lines.size(); ++j)
                {
                    if (lines[j].trim().isEmpty())
                        continue;
                    if (!isAnyDirective(lines[j]))
                    {
                        const auto nextMode = normalizeStemConditioningMode(lines[j]);
                        if (nextMode.isNotEmpty())
                        {
                            val = lines[j].trim();
                            isDirectiveLine[(size_t)j] = true;
                        }
                    }
                    break;
                }
            }
            const auto normMode = normalizeStemConditioningMode(val);
            if (normMode.isNotEmpty())
                explicitMode = normMode;
        }
        else if (allowGenericPromptFallback && matchDirectiveLine(lines[i], "prompt", val))
        {
            isDirectiveLine[(size_t)i] = true;
            if (val.isEmpty())
            {
                for (int j = i + 1; j < lines.size(); ++j)
                {
                    if (lines[j].trim().isEmpty())
                        continue;
                    if (!isAnyDirective(lines[j]))
                    {
                        val = lines[j].trim();
                        isDirectiveLine[(size_t)j] = true;
                    }
                    break;
                }
            }
            const auto cleaned = stripMarkdownPromptWrappers(val);
            if (cleaned.isNotEmpty())
                genericPrompt = cleaned;
        }
    }

    // Inline fallback in case the model placed STEM_PROMPT: mid-line without a preceding newline
    if (explicitStemPrompt.isEmpty())
    {
        const juce::String lower = normalized.toLowerCase();
        const int spIdx = lower.indexOf("stem_prompt:");
        if (spIdx >= 0)
        {
            const int valueStart = spIdx + 12;
            const int nlIdx = normalized.indexOfChar(valueStart, '\n');
            const int smIdx = lower.indexOf(valueStart, "stem_mode:");
            int valueEnd = normalized.length();
            if (nlIdx >= 0)
                valueEnd = juce::jmin(valueEnd, nlIdx);
            if (smIdx >= 0)
                valueEnd = juce::jmin(valueEnd, smIdx);
            const auto cleaned = stripMarkdownPromptWrappers(normalized.substring(valueStart, valueEnd));
            if (cleaned.isNotEmpty())
                explicitStemPrompt = cleaned;
        }
    }

    if (explicitMode.isEmpty())
    {
        const juce::String lower = normalized.toLowerCase();
        const int smIdx = lower.indexOf("stem_mode:");
        if (smIdx >= 0)
        {
            const int valueStart = smIdx + 10;
            const int nlIdx = normalized.indexOfChar(valueStart, '\n');
            const int valueEnd = (nlIdx >= 0) ? nlIdx : normalized.length();
            const auto normMode = normalizeStemConditioningMode(normalized.substring(valueStart, valueEnd));
            if (normMode.isNotEmpty())
                explicitMode = normMode;
        }
    }

    if (explicitStemPrompt.isNotEmpty())
    {
        result.hasExplicitStemPromptTag = true;
        result.stemPrompt = explicitStemPrompt;
    }
    else if (allowGenericPromptFallback && genericPrompt.isNotEmpty())
    {
        result.stemPrompt = genericPrompt;
    }

    result.hasExplicitMode = explicitMode.isNotEmpty();
    result.conditioningMode = explicitMode;
    result.found = result.stemPrompt.isNotEmpty();

    juce::StringArray proseLines;
    for (int i = 0; i < lines.size(); ++i)
    {
        if (isDirectiveLine[(size_t)i])
            continue;
        juce::String line = lines[i];
        const int inlineTag = line.toLowerCase().indexOf("stem_prompt:");
        if (inlineTag >= 0)
            line = line.substring(0, inlineTag).trimEnd();
        const int inlineMode = line.toLowerCase().indexOf("stem_mode:");
        if (inlineMode >= 0)
            line = line.substring(0, inlineMode).trimEnd();
        proseLines.add(line);
    }

    result.cleanedProseBody = PromptPanel::stripMemoryDiagnostics(proseLines.joinIntoString("\n"));
    return result;
}
} // namespace

//==============================================================================
// ChatMessageCard -- live-streaming card with collapsible tool activity pill,
// agency-mode action buttons, and compact token usage badge
//==============================================================================
class PromptPanel::ChatMessageCard : public juce::Component
{
public:
    enum class Role { User, Agent, System, Welcome, Proposal };

    ChatMessageCard(Role r, const juce::String& header, const juce::String& bodyText,
                    const juce::String& suggestedPromptText = {},
                    const juce::String& primaryActionText = {},
                    const juce::String& secondaryActionText = {},
                    const juce::String& streamReqId = {})
        : role(r), headerText(header),
          body(r == Role::User ? bodyText : PromptPanel::stripMemoryDiagnostics(bodyText)),
          suggestedPrompt(PromptPanel::sanitizeSuggestedPrompt(suggestedPromptText)),
          streamingRequestId(streamReqId),
          createdAtMs(juce::Time::currentTimeMillis())
    {
        if (streamingRequestId.isNotEmpty())
        {
            streamingActive = true;
            awaitingFirstDelta = body.isEmpty() || body == "Thinking..." || body.startsWith("Connecting to ");
        }
        rebuildActionButtons(primaryActionText, secondaryActionText);
    }

    void setButtons(const juce::String& primaryActionText,
                    const juce::String& secondaryActionText,
                    const juce::String& tertiaryActionText = {})
    {
        rebuildActionButtons(primaryActionText, secondaryActionText, tertiaryActionText);
        if (onLayoutChanged)
            onLayoutChanged();
        resized();
        repaint();
    }

    void addStarterChip(const juce::String& label, std::function<void()> onClickCb)
    {
        auto* btn = starterButtons.add(new juce::TextButton(label));
        btn->setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
        btn->setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
        btn->onClick = std::move(onClickCb);
        addAndMakeVisible(btn);
    }

    void appendDelta(const juce::String& delta)
    {
        if (delta.isEmpty())
            return;
        if (awaitingFirstDelta || body == "Thinking..." || body.startsWith("Connecting to "))
        {
            body.clear();
            awaitingFirstDelta = false;
        }
        body += delta;
        if (role != Role::User && body.containsIgnoreCase("[memory:"))
        {
            const int startIdx = body.toLowerCase().indexOf("[memory:");
            if (startIdx >= 0 && body.indexOfChar(startIdx + 8, ']') >= 0)
                body = PromptPanel::stripMemoryDiagnostics(body);
        }
        repaint();
    }

    void upsertToolActivity(const ToolActivityItem& item)
    {
        bool updated = false;
        for (auto& existing : toolActivities)
        {
            if (existing.toolCallId.isNotEmpty() && existing.toolCallId == item.toolCallId)
            {
                existing = item;
                updated = true;
                break;
            }
        }
        if (!updated)
            toolActivities.push_back(item);
        ensureToolPillButton();
        repaint();
    }

    void setToolActivities(const std::vector<ToolActivityItem>& items)
    {
        toolActivities = items;
        ensureToolPillButton();
        repaint();
    }

    void setUsageInfo(const TokenUsageInfo& info)
    {
        usageBadgeText = info.formatCompactBadge();
        repaint();
    }

    void setVerifierDiagnostic(const VerifierDiagnosticInfo& diag)
    {
        hasDiagnostic = true;
        diagnostic = diag;
        diagnosticBadgeText = diag.formatCompactBadge();
        diagnosticFaultSummary = diag.formatRepairSummary();

        if (diag.needsRepair())
        {
            if (repairBtn == nullptr)
            {
                repairBtn = std::make_unique<juce::TextButton>("Repair");
                repairBtn->setColour(juce::TextButton::buttonColourId,
                                     diag.hardGatePassed ? AppColours::warning.darker(0.35f) : AppColours::error.darker(0.2f));
                repairBtn->setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
                repairBtn->setTooltip("1-click surgical repair for verifier diagnostic faults");
                repairBtn->onClick = [this]() {
                    if (onRepairAction)
                        onRepairAction();
                };
                addAndMakeVisible(*repairBtn);
            }
            else
            {
                repairBtn->setVisible(true);
            }
        }
        else
        {
            repairBtn.reset();
        }
        resized();
        repaint();
    }

    void setAudioAuditSummary(const juce::String& summary)
    {
        audioAuditSummary = summary.trim();
        resized();
        repaint();
    }

    void setProposalData(const RsiProposalCardData& data)
    {
        role = Role::Proposal;
        proposalCard = true;
        proposalData = data;
        headerText = data.formatHeader();
        body = data.formatSignalSummary();
        if (data.summary.isNotEmpty())
            body << "\n" << data.summary;

        const bool pending = data.isPending();
        rebuildActionButtons("Approve & Promote", "Reject", "Rollback");
        if (primaryBtn != nullptr)
        {
            primaryBtn->setColour(juce::TextButton::buttonColourId,
                                  pending ? AppColours::success.darker(0.2f) : AppColours::surfaceAlt);
            primaryBtn->setEnabled(pending);
        }
        if (secondaryBtn != nullptr)
        {
            secondaryBtn->setColour(juce::TextButton::buttonColourId,
                                    pending ? AppColours::error.darker(0.3f) : AppColours::surfaceAlt);
            secondaryBtn->setEnabled(pending);
        }
        if (tertiaryBtn != nullptr)
        {
            tertiaryBtn->setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
            tertiaryBtn->setEnabled(true);
        }
        resized();
        repaint();
    }

    bool isRsiProposalCard() const { return proposalCard; }
    const RsiProposalCardData& getProposalData() const { return proposalData; }
    bool matchesProposalId(const juce::String& propId) const
    {
        return proposalCard && propId.isNotEmpty() && proposalData.proposalId == propId;
    }

    juce::String getDiagnosticBadgeText() const { return hasDiagnostic ? diagnosticBadgeText : juce::String(); }
    bool isRepairButtonVisible() const { return repairBtn != nullptr && repairBtn->isVisible(); }
    double getDwellSeconds() const
    {
        const int64_t elapsedMs = juce::jmax<int64_t>(0, juce::Time::currentTimeMillis() - createdAtMs);
        return (double)elapsedMs / 1000.0;
    }

    void finalizeContent(const juce::String& newHeader,
                         const juce::String& finalBody,
                         const juce::String& newSuggestedPrompt,
                         const juce::String& primaryText,
                         const juce::String& secondaryText,
                         const juce::String& tertiaryText = {})
    {
        streamingActive = false;
        awaitingFirstDelta = false;
        streamingRequestId.clear();
        if (newHeader.isNotEmpty())
            headerText = newHeader;
        if (finalBody.isNotEmpty())
            body = (role == Role::User) ? finalBody : PromptPanel::stripMemoryDiagnostics(finalBody);
        suggestedPrompt = PromptPanel::sanitizeSuggestedPrompt(newSuggestedPrompt);
        rebuildActionButtons(primaryText, secondaryText, tertiaryText);
        resized();
        repaint();
    }

    void enableRevertRegenerationButton(std::function<void()> onRevertCb)
    {
        onRevertAction = std::move(onRevertCb);
        if (revertBtn == nullptr)
        {
            revertBtn = std::make_unique<juce::TextButton>("Revert");
            revertBtn->setColour(juce::TextButton::buttonColourId, AppColours::warning.darker(0.35f));
            revertBtn->setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
            revertBtn->setTooltip("Restore MIDI and Master WAV from before this regeneration");
            revertBtn->getProperties().set("fontSize", 11.5f);
            revertBtn->onClick = [this]() { triggerRevertAction(); };
            addAndMakeVisible(*revertBtn);
        }
        else
        {
            revertBtn->setButtonText("Revert");
            revertBtn->setColour(juce::TextButton::buttonColourId, AppColours::warning.darker(0.35f));
            revertBtn->setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
            revertBtn->setEnabled(true);
            revertBtn->setVisible(true);
        }
        resized();
        repaint();
    }

    void triggerRevertAction()
    {
        if (revertBtn == nullptr || !revertBtn->isEnabled())
            return;
        revertBtn->setEnabled(false);
        revertBtn->setButtonText("Reverted");
        revertBtn->setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
        revertBtn->setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
        if (onRevertAction)
            onRevertAction();
        if (onLayoutChanged)
            onLayoutChanged();
        resized();
        repaint();
    }

    bool hasRevertButton() const { return revertBtn != nullptr; }
    bool isRevertButtonVisible() const { return revertBtn != nullptr && revertBtn->isVisible(); }
    bool isRevertButtonEnabled() const { return revertBtn != nullptr && revertBtn->isEnabled(); }
    juce::String getRevertButtonLabel() const { return revertBtn != nullptr ? revertBtn->getButtonText() : juce::String(); }

    bool matchesStreamRequest(const juce::String& reqId) const
    {
        return streamingActive && streamingRequestId.isNotEmpty() && streamingRequestId == reqId;
    }

    bool isAwaitingFirstDelta() const { return awaitingFirstDelta; }

    juce::String getHeaderText() const { return headerText; }
    juce::String getBodyText() const { return body; }
    int getToolCount() const { return (int)toolActivities.size(); }
    bool areToolsExpanded() const { return toolsExpanded; }
    juce::String getPrimaryActionLabel() const { return primaryBtn != nullptr ? primaryBtn->getButtonText() : juce::String(); }
    juce::String getSecondaryActionLabel() const { return secondaryBtn != nullptr ? secondaryBtn->getButtonText() : juce::String(); }
    juce::String getTertiaryActionLabel() const { return tertiaryBtn != nullptr ? tertiaryBtn->getButtonText() : juce::String(); }

    void setToolsExpanded(bool expand)
    {
        if (toolsExpanded == expand)
            return;
        toolsExpanded = expand;
        updateToolPillLabel();
        if (onLayoutChanged)
            onLayoutChanged();
        repaint();
    }

    // Slice 7 (#6 & #7b): Compact Like / Dislike / Critique controls on generation cards
    void enableCritiqueControls(const std::vector<CritiqueSectionSpec>& sections,
                                const juce::StringArray& trackRoles = {})
    {
        critiqueEnabled = true;
        if (likeBtn == nullptr)
        {
            likeBtn = std::make_unique<juce::TextButton>("Like");
            likeBtn->setClickingTogglesState(true);
            likeBtn->setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
            likeBtn->setColour(juce::TextButton::buttonOnColourId, AppColours::success.darker(0.15f));
            likeBtn->setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
            likeBtn->setColour(juce::TextButton::textColourOnId, juce::Colours::white);
            likeBtn->setTooltip("Like this generation (records positive preference)");
            likeBtn->onClick = [this]() {
                if (likeBtn->getToggleState())
                {
                    selectedBinaryLabel = 1;
                    if (dislikeBtn != nullptr)
                        dislikeBtn->setToggleState(false, juce::dontSendNotification);
                    if (onQuickFeedback)
                        onQuickFeedback(1);
                }
                else
                {
                    selectedBinaryLabel = 0;
                }
            };
            addAndMakeVisible(*likeBtn);
        }
        if (dislikeBtn == nullptr)
        {
            dislikeBtn = std::make_unique<juce::TextButton>("Dislike");
            dislikeBtn->setClickingTogglesState(true);
            dislikeBtn->setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
            dislikeBtn->setColour(juce::TextButton::buttonOnColourId, AppColours::error.darker(0.15f));
            dislikeBtn->setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
            dislikeBtn->setColour(juce::TextButton::textColourOnId, juce::Colours::white);
            dislikeBtn->setTooltip("Dislike this generation (records negative preference and opens critique)");
            dislikeBtn->onClick = [this]() {
                if (dislikeBtn->getToggleState())
                {
                    selectedBinaryLabel = -1;
                    if (likeBtn != nullptr)
                        likeBtn->setToggleState(false, juce::dontSendNotification);
                    if (onQuickFeedback)
                        onQuickFeedback(-1);
                }
                else
                {
                    selectedBinaryLabel = 0;
                }
            };
            addAndMakeVisible(*dislikeBtn);
        }
        if (critiqueToggleBtn == nullptr)
        {
            critiqueToggleBtn = std::make_unique<juce::TextButton>("Critique");
            critiqueToggleBtn->setClickingTogglesState(true);
            critiqueToggleBtn->setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
            critiqueToggleBtn->setColour(juce::TextButton::buttonOnColourId, AppColours::mpcAmber.darker(0.2f));
            critiqueToggleBtn->setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
            critiqueToggleBtn->setColour(juce::TextButton::textColourOnId, juce::Colours::black);
            critiqueToggleBtn->setTooltip("Expand section/track highlight chips and Markdown critique editor");
            critiqueToggleBtn->onClick = [this]() {
                setCritiqueExpanded(critiqueToggleBtn->getToggleState());
            };
            addAndMakeVisible(*critiqueToggleBtn);
        }

        if (critiqueOpinionEditor == nullptr)
        {
            critiqueOpinionEditor = std::make_unique<juce::TextEditor>();
            critiqueOpinionEditor->setMultiLine(true);
            critiqueOpinionEditor->setReturnKeyStartsNewLine(true);
            critiqueOpinionEditor->setScrollbarsShown(true);
            critiqueOpinionEditor->setFont(juce::Font(11.5f));
            critiqueOpinionEditor->setTextToShowWhenEmpty(
                "Markdown critique (e.g. higher chorus hook, simpler intro drums)...",
                AppColours::textSecondary.withAlpha(0.75f));
            critiqueOpinionEditor->setColour(juce::TextEditor::backgroundColourId, AppColours::inputBg);
            critiqueOpinionEditor->setColour(juce::TextEditor::outlineColourId, AppColours::inputBorder);
            critiqueOpinionEditor->setColour(juce::TextEditor::textColourId, AppColours::textPrimary);
            addChildComponent(*critiqueOpinionEditor);
        }
        if (saveCritiqueBtn == nullptr)
        {
            saveCritiqueBtn = std::make_unique<juce::TextButton>("Save Preference");
            saveCritiqueBtn->setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
            saveCritiqueBtn->setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
            saveCritiqueBtn->setTooltip("Save highlighted critique & Markdown opinion to producer memory");
            saveCritiqueBtn->onClick = [this]() { triggerSaveCritique(); };
            addChildComponent(*saveCritiqueBtn);
        }
        if (repairHighlightedBtn == nullptr)
        {
            repairHighlightedBtn = std::make_unique<juce::TextButton>("Save & Repair MIDI");
            repairHighlightedBtn->setColour(juce::TextButton::buttonColourId, AppColours::primary);
            repairHighlightedBtn->setColour(juce::TextButton::textColourOffId, juce::Colours::white);
            repairHighlightedBtn->setTooltip("Regenerate highlighted MIDI song sections/tracks (for neural audio stems, click Refine in the Stem Inspector)");
            repairHighlightedBtn->onClick = [this]() { triggerRepairHighlighted(); };
            addChildComponent(*repairHighlightedBtn);
        }

        setCritiqueTrackRoles(trackRoles);
        setCritiqueSections(sections);
        updateCritiqueDrawerVisibility();
        resized();
        repaint();
    }

    void setCritiqueTrackRoles(const juce::StringArray& trackRoles)
    {
        juce::StringArray effectiveRoles;
        for (const auto& r : trackRoles)
        {
            const auto trimmed = r.trim();
            if (trimmed.isEmpty())
                continue;
            bool exists = false;
            for (const auto& existing : effectiveRoles)
            {
                if (existing.equalsIgnoreCase(trimmed))
                {
                    exists = true;
                    break;
                }
            }
            if (!exists)
                effectiveRoles.add(trimmed);
        }
        if (effectiveRoles.isEmpty())
            effectiveRoles = juce::StringArray { "Drums", "Bass", "Keys", "Lead" };

        if (!critiqueEnabled)
            return;

        juce::StringArray prevSelected;
        for (auto* btn : trackChipButtons)
            if (btn != nullptr && btn->getToggleState())
                prevSelected.add(btn->getButtonText());

        trackChipButtons.clear();
        for (const auto& t : effectiveRoles)
        {
            auto* chip = trackChipButtons.add(new juce::TextButton(t));
            chip->setClickingTogglesState(true);
            bool wasSelected = false;
            for (const auto& prev : prevSelected)
            {
                if (prev.equalsIgnoreCase(t))
                {
                    wasSelected = true;
                    break;
                }
            }
            chip->setToggleState(wasSelected, juce::dontSendNotification);
            chip->setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
            chip->setColour(juce::TextButton::buttonOnColourId, AppColours::mpcAccent.darker(0.15f));
            chip->setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
            chip->setColour(juce::TextButton::textColourOnId, juce::Colours::black);
            chip->setTooltip("Highlight track role: " + t);
            chip->onClick = [this]() { notifyHighlightSelectionChanged(); };
            addChildComponent(chip);
        }

        updateCritiqueDrawerVisibility();
        if (onLayoutChanged)
            onLayoutChanged();
        resized();
        repaint();
    }

    juce::StringArray getCritiqueTrackChipLabels() const
    {
        juce::StringArray labels;
        for (auto* btn : trackChipButtons)
            if (btn != nullptr)
                labels.add(btn->getButtonText());
        return labels;
    }

    void setCritiqueSections(const std::vector<CritiqueSectionSpec>& sections)
    {
        // Keep ALL distinct sections (including Intro, Verse 1, Pre-Chorus, Chorus 1, Bridge, Solo, Outro);
        // deduplicate only exact identical (name, startBar, endBar) triples.
        critiqueSectionSpecs.clear();
        for (const auto& sec : sections)
        {
            if (sec.name.trim().isEmpty())
                continue;
            bool exactDup = false;
            for (const auto& existing : critiqueSectionSpecs)
            {
                if (existing.name.equalsIgnoreCase(sec.name.trim())
                    && existing.startBar == sec.startBar
                    && existing.endBar == sec.endBar)
                {
                    exactDup = true;
                    break;
                }
            }
            if (!exactDup)
                critiqueSectionSpecs.push_back(sec);
        }

        if (!critiqueEnabled)
            return;

        juce::StringArray prevSelected;
        for (auto* btn : sectionChipButtons)
            if (btn->getToggleState())
                prevSelected.add(btn->getButtonText());

        sectionChipButtons.clear();
        for (const auto& sec : critiqueSectionSpecs)
        {
            auto* chip = sectionChipButtons.add(new juce::TextButton(sec.name));
            chip->setClickingTogglesState(true);
            chip->setToggleState(prevSelected.contains(sec.name), juce::dontSendNotification);
            chip->setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
            chip->setColour(juce::TextButton::buttonOnColourId, AppColours::mpcAmber);
            chip->setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
            chip->setColour(juce::TextButton::textColourOnId, juce::Colours::black);
            chip->getProperties().set("fontSize", 11.0f);
            chip->setTooltip("Highlight " + sec.name + " (Bars " + juce::String(sec.startBar)
                             + "-" + juce::String(sec.endBar) + ")");
            chip->onClick = [this]() { notifyHighlightSelectionChanged(); };
            addChildComponent(chip);
        }
        updateCritiqueDrawerVisibility();
        if (onLayoutChanged)
            onLayoutChanged();
        resized();
        repaint();
    }

    juce::StringArray getCritiqueSectionChipLabels() const
    {
        juce::StringArray labels;
        for (auto* btn : sectionChipButtons)
            if (btn != nullptr)
                labels.add(btn->getButtonText());
        return labels;
    }

    bool isCritiqueEnabled() const noexcept { return critiqueEnabled; }
    bool isCritiqueExpanded() const noexcept { return critiqueExpanded; }

    void setCritiqueExpanded(bool expand)
    {
        if (!critiqueEnabled)
            return;
        critiqueExpanded = expand;
        if (critiqueToggleBtn != nullptr)
            critiqueToggleBtn->setToggleState(expand, juce::dontSendNotification);
        updateCritiqueDrawerVisibility();
        if (onLayoutChanged)
            onLayoutChanged();
        resized();
        repaint();
    }

    void setCritiqueOpinionText(const juce::String& markdown)
    {
        if (critiqueOpinionEditor != nullptr)
            critiqueOpinionEditor->setText(markdown, false);
    }

    void toggleCritiqueSection(const juce::String& sectionName)
    {
        for (auto* btn : sectionChipButtons)
        {
            if (btn->getButtonText().equalsIgnoreCase(sectionName.trim()))
            {
                btn->setToggleState(!btn->getToggleState(), juce::dontSendNotification);
                notifyHighlightSelectionChanged();
                return;
            }
        }
    }

    void toggleCritiqueTrack(const juce::String& trackRole)
    {
        for (auto* btn : trackChipButtons)
        {
            if (btn->getButtonText().equalsIgnoreCase(trackRole.trim()))
            {
                btn->setToggleState(!btn->getToggleState(), juce::dontSendNotification);
                notifyHighlightSelectionChanged();
                return;
            }
        }
    }

    void triggerSaveCritique()
    {
        if (!critiqueEnabled || !onSaveCritique)
            return;
        juce::StringArray secNames;
        std::vector<std::pair<int, int>> barRanges;
        juce::StringArray tracks;
        collectHighlightSelection(secNames, barRanges, tracks);
        const juce::String opinion = critiqueOpinionEditor != nullptr ? critiqueOpinionEditor->getText().trim() : juce::String();
        onSaveCritique(selectedBinaryLabel, opinion, secNames, barRanges, tracks);
    }

    void triggerRepairHighlighted()
    {
        if (!critiqueEnabled || !onRepairHighlighted)
            return;
        juce::StringArray secNames;
        std::vector<std::pair<int, int>> barRanges;
        juce::StringArray tracks;
        collectHighlightSelection(secNames, barRanges, tracks);
        const juce::String opinion = critiqueOpinionEditor != nullptr ? critiqueOpinionEditor->getText().trim() : juce::String();
        onRepairHighlighted(selectedBinaryLabel, opinion, secNames, barRanges, tracks);
    }

    struct LayoutGeometry
    {
        int innerW = 120;
        int headerTop = 6;
        int headerHeight = 16;
        int bodyTop = 22;
        int bodyHeight = 0;
        int bodyBottom = 22;
        int bodyGapAfter = 4;
        int toolPillTop = 26;
        int toolDetailsTop = 48;
        int toolDetailsHeight = 0;
        int promptBoxTop = 0;
        int promptBoxHeight = 0;
        int promptBoxBottom = 0;
        int diagRowTop = 0;
        int totalHeight = 48;
    };

    static juce::TextLayout buildWrappedTextLayout(const juce::String& text,
                                                   float fontSize,
                                                   juce::Colour colour,
                                                   int maxWidthPx)
    {
        juce::TextLayout layout;
        if (text.isEmpty())
            return layout;

        juce::AttributedString attrStr;
        attrStr.setWordWrap(juce::AttributedString::WordWrap::byWord);
        attrStr.setLineSpacing(2.0f);
        attrStr.setJustification(juce::Justification::topLeft);
        attrStr.append(text, juce::Font(juce::FontOptions(fontSize)), colour);
        layout.createLayout(attrStr, (float)juce::jmax(40, maxWidthPx));
        return layout;
    }

    static int measureWrappedTextHeight(const juce::String& text,
                                        float fontSize,
                                        int maxWidthPx)
    {
        if (text.isEmpty())
            return 0;
        const auto layout = buildWrappedTextLayout(text, fontSize, AppColours::textPrimary, maxWidthPx);
        return static_cast<int>(std::ceil(layout.getHeight())) + 2;
    }

    LayoutGeometry computeLayoutGeometry(int width) const
    {
        LayoutGeometry geom;
        geom.innerW = juce::jmax(120, width - 24);
        int y = 6; // matches getLocalBounds().reduced(10, 6) top padding

        geom.headerTop = y;
        geom.headerHeight = 16;
        y += geom.headerHeight;

        geom.bodyTop = y;
        geom.bodyHeight = measureWrappedTextHeight(body, 12.0f, geom.innerW);
        geom.bodyBottom = geom.bodyTop + geom.bodyHeight;
        geom.bodyGapAfter = 4;
        y = geom.bodyBottom + geom.bodyGapAfter;

        geom.toolPillTop = y;
        if (!toolActivities.empty())
        {
            y += 22;
            if (toolsExpanded)
            {
                geom.toolDetailsTop = y;
                geom.toolDetailsHeight = (int)toolActivities.size() * 19 + 6;
                y += geom.toolDetailsHeight;
            }
        }

        if (suggestedPrompt.isNotEmpty())
        {
            y += 3;
            const int promptInnerW = juce::jmax(40, geom.innerW - 12);
            const int promptTextH = measureWrappedTextHeight(suggestedPrompt, 11.2f, promptInnerW);
            geom.promptBoxTop = y;
            geom.promptBoxHeight = promptTextH + 10;
            geom.promptBoxBottom = geom.promptBoxTop + geom.promptBoxHeight;
            y = geom.promptBoxBottom + 3;
        }

        if (hasDiagnostic)
        {
            y += 3;
            geom.diagRowTop = y;
            y += 21;
            if (diagnosticFaultSummary.isNotEmpty())
                y += 15;
        }

        if (audioAuditSummary.isNotEmpty())
            y += 15;

        if (proposalCard)
        {
            const int totalDiffLines = (int)proposalData.diffLines.size() + proposalData.negativePatternNotes.size();
            if (totalDiffLines > 0)
            {
                y += 3;
                const int visibleLines = juce::jmin(8, totalDiffLines);
                y += visibleLines * 15 + 8;
            }
            if (proposalData.hasPareto)
                y += 2 + 15;
        }

        if (usageBadgeText.isNotEmpty())
            y += 2 + 15;

        const int actionH = measureWrappedButtonsHeight(collectActionButtons(), geom.innerW, 24, 5, 4);
        if (actionH > 0)
            y += 6 + actionH;

        if (critiqueEnabled)
        {
            y += 4 + 22;
            if (critiqueExpanded)
            {
                const int secH = measureWrappedButtonsHeight(collectOwnedButtons(sectionChipButtons), geom.innerW, 20, 4, 3);
                const int trkH = measureWrappedButtonsHeight(collectOwnedButtons(trackChipButtons), geom.innerW, 20, 4, 3);
                const int submitH = measureWrappedButtonsHeight(collectCritiqueSubmitButtons(), geom.innerW, 24, 5, 4);
                if (secH > 0) y += 4 + secH;
                if (trkH > 0) y += 4 + trkH;
                y += 4 + 50 + 4 + submitH;
            }
        }

        if (!starterButtons.isEmpty())
            y += 4 + starterButtons.size() * 25;

        y += 6; // bottom padding matching getLocalBounds().reduced(10, 6)
        geom.totalHeight = juce::jmax(48, y);
        return geom;
    }

    int getPreferredHeight(int width) const
    {
        return computeLayoutGeometry(width).totalHeight;
    }

    void paint(juce::Graphics& g) override
    {
        auto bounds = getLocalBounds().toFloat().reduced(2.0f, 1.5f);

        juce::Colour bg = AppColours::surfaceAlt;
        juce::Colour border = AppColours::border;
        juce::Colour accent = AppColours::primary;

        if (role == Role::User)
        {
            bg = AppColours::primary.withAlpha(0.16f);
            border = AppColours::primary.withAlpha(0.45f);
            accent = AppColours::primaryLight;
        }
        else if (role == Role::System)
        {
            bg = AppColours::surface.brighter(0.05f);
            border = AppColours::success.withAlpha(0.45f);
            accent = AppColours::success;
        }
        else if (role == Role::Welcome)
        {
            bg = AppColours::surface.brighter(0.04f);
            border = AppColours::border;
            accent = AppColours::accent;
        }
        else if (role == Role::Proposal)
        {
            bg = AppColours::surfaceRaised;
            border = proposalData.isPending() ? AppColours::secondary.withAlpha(0.75f)
                                              : AppColours::border;
            accent = proposalData.isPending() ? AppColours::secondary : AppColours::textSecondary;
        }

        g.setColour(bg);
        g.fillRoundedRectangle(bounds, 7.0f);
        g.setColour(border);
        g.drawRoundedRectangle(bounds.reduced(0.5f), 7.0f, 1.0f);

        // Left vertical accent stripe
        g.setColour(accent);
        g.fillRoundedRectangle(bounds.getX() + 1.0f, bounds.getY() + 5.0f, 3.0f, bounds.getHeight() - 10.0f, 1.5f);

        auto textArea = getLocalBounds().reduced(10, 6);
        textArea.removeFromLeft(4);
        const auto geom = computeLayoutGeometry(getWidth());
        const int drawW = juce::jmax(40, textArea.getWidth());

        // Header badge
        juce::String displayHeader = headerText;
        if (streamingActive)
            displayHeader += "  [Streaming...]";
        g.setColour(accent);
        g.setFont(juce::Font(juce::FontOptions(11.5f, juce::Font::bold)));
        g.drawFittedText(displayHeader, textArea.removeFromTop(geom.headerHeight), juce::Justification::centredLeft, 1);

        // Body text (exact TextLayout height + strict clip region so text can never overflow)
        auto bodyArea = textArea.removeFromTop(geom.bodyHeight);
        if (body.isNotEmpty() && geom.bodyHeight > 0)
        {
            const auto bodyLayout = buildWrappedTextLayout(body, 12.0f, AppColours::textPrimary, drawW);
            g.saveState();
            g.reduceClipRegion(bodyArea);
            bodyLayout.draw(g, bodyArea.toFloat());
            g.restoreState();
        }
        textArea.removeFromTop(geom.bodyGapAfter);

        // Collapsible tool activity details (pill button itself is laid out in resized())
        if (!toolActivities.empty())
        {
            textArea.removeFromTop(22);
            if (toolsExpanded)
            {
                auto detailBox = textArea.removeFromTop(geom.toolDetailsHeight);
                g.setColour(AppColours::background.withAlpha(0.65f));
                g.fillRoundedRectangle(detailBox.toFloat(), 5.0f);
                g.setColour(AppColours::border.withAlpha(0.75f));
                g.drawRoundedRectangle(detailBox.toFloat().reduced(0.5f), 5.0f, 1.0f);

                auto inner = detailBox.reduced(6, 3);
                g.setFont(juce::Font(juce::FontOptions(11.0f)));
                for (const auto& t : toolActivities)
                {
                    auto row = inner.removeFromTop(19);
                    juce::String statusGlyph = (t.status == "error" || t.status == "denied") ? "[!]"
                                             : (t.status == "running" ? "[..]" : "[ok]");
                    g.setColour(t.status == "error" || t.status == "denied" ? AppColours::error : AppColours::success);
                    g.drawText(statusGlyph, row.removeFromLeft(28), juce::Justification::centredLeft);

                    juce::String line = t.title;
                    if (t.summary.isNotEmpty())
                        line += ": " + t.summary;
                    if (t.elapsedMs > 0)
                        line += " (" + juce::String(t.elapsedMs) + "ms)";
                    g.setColour(AppColours::textSecondary);
                    g.drawFittedText(line, row, juce::Justification::centredLeft, 1);
                }
            }
        }

        // Optional suggested prompt preview box
        if (suggestedPrompt.isNotEmpty())
        {
            textArea.removeFromTop(3);
            auto boxArea = textArea.removeFromTop(geom.promptBoxHeight);
            g.setColour(AppColours::background.withAlpha(0.75f));
            g.fillRoundedRectangle(boxArea.toFloat(), 5.0f);
            g.setColour(AppColours::border);
            g.drawRoundedRectangle(boxArea.toFloat().reduced(0.5f), 5.0f, 1.0f);

            auto promptRect = boxArea.reduced(6, 5);
            const auto promptLayout = buildWrappedTextLayout(suggestedPrompt, 11.2f, AppColours::textSecondary,
                                                             juce::jmax(40, promptRect.getWidth()));
            g.saveState();
            g.reduceClipRegion(promptRect);
            promptLayout.draw(g, promptRect.toFloat());
            g.restoreState();
            textArea.removeFromTop(3);
        }

        // Optional compact VerifierDiagnostic badge row (Slice 5A)
        if (hasDiagnostic)
        {
            textArea.removeFromTop(3);
            auto diagRow = textArea.removeFromTop(21);
            const juce::Colour badgeTint = !diagnostic.hardGatePassed
                ? AppColours::error
                : (diagnostic.needsRepair() ? AppColours::warning : AppColours::success);
            const int repairReserve = (repairBtn != nullptr && repairBtn->isVisible()) ? 64 : 0;
            auto pillBounds = diagRow.withTrimmedRight(repairReserve).toFloat();
            const float pillW = juce::jmin(pillBounds.getWidth(),
                                           (float)juce::Font(11.0f, juce::Font::bold).getStringWidth(diagnosticBadgeText) + 16.0f);
            pillBounds.setWidth(juce::jmax(88.0f, pillW));
            g.setColour(badgeTint.withAlpha(0.18f));
            g.fillRoundedRectangle(pillBounds, 4.0f);
            g.setColour(badgeTint.withAlpha(0.8f));
            g.drawRoundedRectangle(pillBounds.reduced(0.5f), 4.0f, 1.0f);
            g.setColour(badgeTint.brighter(0.35f));
            g.setFont(juce::Font(11.0f, juce::Font::bold));
            g.drawFittedText(diagnosticBadgeText, pillBounds.toNearestInt().reduced(6, 1),
                             juce::Justification::centredLeft, 1);

            if (diagnosticFaultSummary.isNotEmpty())
            {
                g.setColour(AppColours::textSecondary);
                g.setFont(juce::Font(10.5f));
                g.drawFittedText(diagnosticFaultSummary, textArea.removeFromTop(15),
                                 juce::Justification::centredLeft, 1);
            }
        }

        if (audioAuditSummary.isNotEmpty())
        {
            g.setColour(AppColours::textSecondary);
            g.setFont(juce::Font(10.5f));
            g.drawFittedText(audioAuditSummary, textArea.removeFromTop(15),
                             juce::Justification::centredLeft, 1);
        }

        // Optional Human-Gated GenrePack Proposal Diff Box & Pareto summary (Slice 5A)
        if (proposalCard)
        {
            const int totalDiffLines = (int)proposalData.diffLines.size() + proposalData.negativePatternNotes.size();
            if (totalDiffLines > 0)
            {
                textArea.removeFromTop(3);
                const int visibleLines = juce::jmin(8, totalDiffLines);
                auto diffBox = textArea.removeFromTop(visibleLines * 15 + 8);
                g.setColour(AppColours::surfaceSunken);
                g.fillRoundedRectangle(diffBox.toFloat(), 5.0f);
                g.setColour(AppColours::border.withAlpha(0.85f));
                g.drawRoundedRectangle(diffBox.toFloat().reduced(0.5f), 5.0f, 1.0f);

                auto inner = diffBox.reduced(7, 4);
                g.setFont(juce::Font(11.0f));
                int drawn = 0;
                for (const auto& d : proposalData.diffLines)
                {
                    if (drawn >= visibleLines)
                        break;
                    g.setColour(AppColours::textPrimary);
                    g.drawFittedText(d.formatLine(), inner.removeFromTop(15), juce::Justification::centredLeft, 1);
                    ++drawn;
                }
                for (const auto& note : proposalData.negativePatternNotes)
                {
                    if (drawn >= visibleLines)
                        break;
                    g.setColour(AppColours::warning.withAlpha(0.9f));
                    g.drawFittedText("- " + note, inner.removeFromTop(15), juce::Justification::centredLeft, 1);
                    ++drawn;
                }
            }

            if (proposalData.hasPareto)
            {
                textArea.removeFromTop(2);
                g.setColour(AppColours::mpcAccent);
                g.setFont(juce::Font(10.5f, juce::Font::bold));
                g.drawFittedText(proposalData.formatParetoSummary(), textArea.removeFromTop(15),
                                 juce::Justification::centredLeft, 1);
            }
        }

        // Optional compact token usage footer
        if (usageBadgeText.isNotEmpty())
        {
            textArea.removeFromTop(2);
            g.setColour(AppColours::textSecondary.withAlpha(0.85f));
            g.setFont(juce::Font(10.5f));
            g.drawFittedText(usageBadgeText, textArea.removeFromTop(15), juce::Justification::centredLeft, 1);
        }
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced(10, 6);
        area.removeFromLeft(4);
        const auto geom = computeLayoutGeometry(getWidth());

        // Position collapsible tool pill right beneath body text
        if (toolPillBtn != nullptr && !toolActivities.empty())
        {
            const int pillW = juce::jmin(area.getWidth(), 148);
            toolPillBtn->setBounds(area.getX(), geom.toolPillTop, pillW, 19);
        }
        if (hasDiagnostic && repairBtn != nullptr && repairBtn->isVisible())
        {
            const int btnW = 58;
            repairBtn->setBounds(area.getRight() - btnW, geom.diagRowTop, btnW, 20);
        }

        // Bottom-up layout for interactive footer rows
        if (!starterButtons.isEmpty())
        {
            auto chipStack = area.removeFromBottom(starterButtons.size() * 25);
            for (auto* btn : starterButtons)
            {
                btn->setBounds(chipStack.removeFromTop(22));
                chipStack.removeFromTop(3);
            }
            area.removeFromBottom(4);
        }

        // Slice 7 (#6 & #7b): Critique controls anchored cleanly at bottom of generation card
        if (critiqueEnabled)
        {
            if (critiqueExpanded)
            {
                auto submitBtns = collectCritiqueSubmitButtons();
                const int submitH = measureWrappedButtonsHeight(submitBtns, area.getWidth(), 24, 5, 4);
                auto submitArea = area.removeFromBottom(submitH);
                layoutWrappedButtons(submitBtns, submitArea, 24, 5, 4);
                area.removeFromBottom(4);

                if (critiqueOpinionEditor != nullptr)
                    critiqueOpinionEditor->setBounds(area.removeFromBottom(50));
                area.removeFromBottom(4);

                auto trkBtns = collectOwnedButtons(trackChipButtons);
                const int trkH = measureWrappedButtonsHeight(trkBtns, area.getWidth(), 20, 4, 3);
                if (trkH > 0)
                {
                    auto trkArea = area.removeFromBottom(trkH);
                    layoutWrappedButtons(trkBtns, trkArea, 20, 4, 3);
                    area.removeFromBottom(4);
                }

                auto secBtns = collectOwnedButtons(sectionChipButtons);
                const int secH = measureWrappedButtonsHeight(secBtns, area.getWidth(), 20, 4, 3);
                if (secH > 0)
                {
                    auto secArea = area.removeFromBottom(secH);
                    layoutWrappedButtons(secBtns, secArea, 20, 4, 3);
                    area.removeFromBottom(4);
                }
            }

            auto feedbackRow = area.removeFromBottom(22);
            std::vector<juce::TextButton*> fbBtns;
            if (likeBtn != nullptr) fbBtns.push_back(likeBtn.get());
            if (dislikeBtn != nullptr) fbBtns.push_back(dislikeBtn.get());
            if (critiqueToggleBtn != nullptr) fbBtns.push_back(critiqueToggleBtn.get());
            layoutWrappedButtons(fbBtns, feedbackRow, 22, 5, 4);
            area.removeFromBottom(4);
        }

        // Slice 7 (#3): Dynamically sized & wrapped action buttons so "Generate This" NEVER clips
        auto actionBtns = collectActionButtons();
        if (!actionBtns.empty())
        {
            const int actionH = measureWrappedButtonsHeight(actionBtns, area.getWidth(), 24, 5, 4);
            auto btnArea = area.removeFromBottom(actionH);
            layoutWrappedButtons(actionBtns, btnArea, 24, 5, 4);
        }
    }

    std::function<void()> onPrimaryAction;
    std::function<void()> onSecondaryAction;
    std::function<void()> onTertiaryAction;
    std::function<void()> onRepairAction;
    std::function<void()> onRevertAction;
    std::function<void()> onLayoutChanged;
    std::function<void(int binaryLabel)> onQuickFeedback;
    std::function<void(const juce::StringArray&,
                       const std::vector<std::pair<int, int>>&,
                       const juce::StringArray&)> onHighlightSelectionChanged;
    std::function<void(int binaryLabel,
                       const juce::String& opinionMarkdown,
                       const juce::StringArray& sectionNames,
                       const std::vector<std::pair<int, int>>& barRanges,
                       const juce::StringArray& trackRoles)> onSaveCritique;
    std::function<void(int binaryLabel,
                       const juce::String& opinionMarkdown,
                       const juce::StringArray& sectionNames,
                       const std::vector<std::pair<int, int>>& barRanges,
                       const juce::StringArray& trackRoles)> onRepairHighlighted;

private:
    std::vector<juce::TextButton*> collectActionButtons() const
    {
        std::vector<juce::TextButton*> out;
        if (primaryBtn != nullptr) out.push_back(primaryBtn.get());
        if (secondaryBtn != nullptr) out.push_back(secondaryBtn.get());
        if (tertiaryBtn != nullptr) out.push_back(tertiaryBtn.get());
        if (revertBtn != nullptr) out.push_back(revertBtn.get());
        return out;
    }

    std::vector<juce::TextButton*> collectCritiqueSubmitButtons() const
    {
        std::vector<juce::TextButton*> out;
        if (saveCritiqueBtn != nullptr) out.push_back(saveCritiqueBtn.get());
        if (repairHighlightedBtn != nullptr) out.push_back(repairHighlightedBtn.get());
        return out;
    }

    static std::vector<juce::TextButton*> collectOwnedButtons(const juce::OwnedArray<juce::TextButton>& arr)
    {
        std::vector<juce::TextButton*> out;
        out.reserve((size_t)arr.size());
        for (auto* b : arr)
            if (b != nullptr)
                out.push_back(b);
        return out;
    }

    static int measureButtonNaturalWidth(const juce::TextButton* btn, int maxWidth)
    {
        if (btn == nullptr)
            return 0;
        const float measureFontSize = btn->getProperties().contains("fontSize")
            ? juce::jmax(11.5f, (float)btn->getProperties()["fontSize"] + 1.5f)
            : 13.5f;
        const int textW = juce::Font(juce::FontOptions(measureFontSize, juce::Font::bold))
                              .getStringWidth(btn->getButtonText());
        return juce::jlimit(52, juce::jmax(52, maxWidth), textW + 26);
    }

    static int measureWrappedButtonsHeight(const std::vector<juce::TextButton*>& btns,
                                           int availWidth,
                                           int rowHeight,
                                           int hGap,
                                           int vGap)
    {
        if (btns.empty() || availWidth <= 20)
            return 0;
        int rows = 1;
        int x = 0;
        for (const auto* b : btns)
        {
            const int w = measureButtonNaturalWidth(b, availWidth);
            if (x > 0 && x + w > availWidth)
            {
                ++rows;
                x = 0;
            }
            x += w + hGap;
        }
        return rows * rowHeight + (rows - 1) * vGap;
    }

    static void layoutWrappedButtons(const std::vector<juce::TextButton*>& btns,
                                     juce::Rectangle<int> area,
                                     int rowHeight,
                                     int hGap,
                                     int vGap)
    {
        if (btns.empty() || area.getWidth() <= 20)
            return;
        int x = area.getX();
        int y = area.getY();
        const int maxX = area.getRight();
        for (auto* b : btns)
        {
            const int w = measureButtonNaturalWidth(b, area.getWidth());
            if (x > area.getX() && x + w > maxX)
            {
                x = area.getX();
                y += rowHeight + vGap;
            }
            b->setBounds(x, y, juce::jmin(w, maxX - x), rowHeight);
            x += w + hGap;
        }
    }

    void updateCritiqueDrawerVisibility()
    {
        const bool showDrawer = critiqueEnabled && critiqueExpanded;
        for (auto* btn : sectionChipButtons)
            btn->setVisible(showDrawer);
        for (auto* btn : trackChipButtons)
            btn->setVisible(showDrawer);
        if (critiqueOpinionEditor != nullptr)
            critiqueOpinionEditor->setVisible(showDrawer);
        if (saveCritiqueBtn != nullptr)
            saveCritiqueBtn->setVisible(showDrawer);
        if (repairHighlightedBtn != nullptr)
            repairHighlightedBtn->setVisible(showDrawer);
    }

    void collectHighlightSelection(juce::StringArray& sectionNames,
                                   std::vector<std::pair<int, int>>& barRanges,
                                   juce::StringArray& trackRoles) const
    {
        sectionNames.clear();
        barRanges.clear();
        trackRoles.clear();

        for (int i = 0; i < sectionChipButtons.size() && i < (int)critiqueSectionSpecs.size(); ++i)
        {
            if (sectionChipButtons[i]->getToggleState())
            {
                const auto& spec = critiqueSectionSpecs[(size_t)i];
                sectionNames.add(spec.name);
                barRanges.emplace_back(spec.startBar, spec.endBar);
            }
        }
        for (auto* btn : trackChipButtons)
        {
            if (btn->getToggleState())
                trackRoles.add(btn->getButtonText());
        }
    }

    void notifyHighlightSelectionChanged()
    {
        if (!onHighlightSelectionChanged)
            return;
        juce::StringArray secNames;
        std::vector<std::pair<int, int>> barRanges;
        juce::StringArray tracks;
        collectHighlightSelection(secNames, barRanges, tracks);
        onHighlightSelectionChanged(secNames, barRanges, tracks);
    }

    void rebuildActionButtons(const juce::String& primaryActionText,
                              const juce::String& secondaryActionText,
                              const juce::String& tertiaryActionText = {})
    {
        primaryBtn.reset();
        secondaryBtn.reset();
        tertiaryBtn.reset();

        if (primaryActionText.isNotEmpty())
        {
            primaryBtn = std::make_unique<juce::TextButton>(primaryActionText);
            primaryBtn->setColour(juce::TextButton::buttonColourId, AppColours::primary);
            primaryBtn->setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
            primaryBtn->getProperties().set("fontSize", 11.5f);
            primaryBtn->onClick = [this]() { if (auto cb = onPrimaryAction) cb(); };
            addAndMakeVisible(*primaryBtn);
        }
        if (secondaryActionText.isNotEmpty())
        {
            secondaryBtn = std::make_unique<juce::TextButton>(secondaryActionText);
            secondaryBtn->setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
            secondaryBtn->setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
            secondaryBtn->getProperties().set("fontSize", 11.5f);
            secondaryBtn->onClick = [this]() { if (auto cb = onSecondaryAction) cb(); };
            addAndMakeVisible(*secondaryBtn);
        }
        if (tertiaryActionText.isNotEmpty())
        {
            tertiaryBtn = std::make_unique<juce::TextButton>(tertiaryActionText);
            tertiaryBtn->setColour(juce::TextButton::buttonColourId, AppColours::surface.brighter(0.08f));
            tertiaryBtn->setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
            tertiaryBtn->getProperties().set("fontSize", 11.5f);
            tertiaryBtn->onClick = [this]() { if (auto cb = onTertiaryAction) cb(); };
            addAndMakeVisible(*tertiaryBtn);
        }
    }

    void ensureToolPillButton()
    {
        if (toolActivities.empty())
            return;
        if (toolPillBtn == nullptr)
        {
            toolPillBtn = std::make_unique<juce::TextButton>();
            toolPillBtn->setColour(juce::TextButton::buttonColourId, AppColours::surface.brighter(0.08f));
            toolPillBtn->setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
            toolPillBtn->onClick = [this]() { setToolsExpanded(!toolsExpanded); };
            addAndMakeVisible(*toolPillBtn);
        }
        updateToolPillLabel();
        resized();
    }

    void updateToolPillLabel()
    {
        if (toolPillBtn == nullptr)
            return;
        const int n = (int)toolActivities.size();
        const juce::String prefix = toolsExpanded ? "v " : "> ";
        toolPillBtn->setButtonText(prefix + juce::String(n) + (n == 1 ? " tool activity" : " tool activities"));
    }

    Role role;
    juce::String headerText;
    juce::String body;
    juce::String suggestedPrompt;
    juce::String usageBadgeText;
    juce::String streamingRequestId;
    int64_t createdAtMs = 0;
    bool streamingActive = false;
    bool awaitingFirstDelta = false;
    bool toolsExpanded = false;
    bool hasDiagnostic = false;
    VerifierDiagnosticInfo diagnostic;
    juce::String diagnosticBadgeText;
    juce::String diagnosticFaultSummary;
    juce::String audioAuditSummary;
    bool proposalCard = false;
    RsiProposalCardData proposalData;
    std::vector<ToolActivityItem> toolActivities;
    std::unique_ptr<juce::TextButton> toolPillBtn;
    std::unique_ptr<juce::TextButton> repairBtn;
    std::unique_ptr<juce::TextButton> revertBtn;
    std::unique_ptr<juce::TextButton> primaryBtn;
    std::unique_ptr<juce::TextButton> secondaryBtn;
    std::unique_ptr<juce::TextButton> tertiaryBtn;
    juce::OwnedArray<juce::TextButton> starterButtons;

    // Slice 7 (#6 & #7b) critique drawer state
    bool critiqueEnabled = false;
    bool critiqueExpanded = false;
    int selectedBinaryLabel = 0;
    std::vector<CritiqueSectionSpec> critiqueSectionSpecs;
    std::unique_ptr<juce::TextButton> likeBtn;
    std::unique_ptr<juce::TextButton> dislikeBtn;
    std::unique_ptr<juce::TextButton> critiqueToggleBtn;
    juce::OwnedArray<juce::TextButton> sectionChipButtons;
    juce::OwnedArray<juce::TextButton> trackChipButtons;
    std::unique_ptr<juce::TextEditor> critiqueOpinionEditor;
    std::unique_ptr<juce::TextButton> saveCritiqueBtn;
    std::unique_ptr<juce::TextButton> repairHighlightedBtn;
};

//==============================================================================
// CollapseChevronButton -- crisp vector double-chevron that never truncates
//==============================================================================
class PromptPanel::CollapseChevronButton : public juce::Button
{
public:
    CollapseChevronButton() : juce::Button("CollapseSidebar") {}

    void setPointingRight(bool right)
    {
        if (pointingRight != right)
        {
            pointingRight = right;
            repaint();
        }
    }

    void paintButton(juce::Graphics& g, bool shouldDrawButtonAsHighlighted, bool shouldDrawButtonAsDown) override
    {
        auto bounds = getLocalBounds().toFloat().reduced(0.5f);
        auto bg = shouldDrawButtonAsDown ? AppColours::buttonPressed
                : (shouldDrawButtonAsHighlighted ? AppColours::buttonHover : AppColours::surfaceAlt);
        g.setColour(bg);
        g.fillRoundedRectangle(bounds, 4.0f);
        g.setColour(AppColours::border);
        g.drawRoundedRectangle(bounds, 4.0f, 1.0f);

        const float cx = bounds.getCentreX();
        const float cy = bounds.getCentreY();
        const float dir = pointingRight ? 1.0f : -1.0f;

        auto drawChevron = [&](float offsetX)
        {
            juce::Path p;
            p.startNewSubPath(cx + offsetX - dir * 2.5f, cy - 4.0f);
            p.lineTo(cx + offsetX + dir * 2.0f, cy);
            p.lineTo(cx + offsetX - dir * 2.5f, cy + 4.0f);
            g.strokePath(p, juce::PathStrokeType(1.7f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        };

        g.setColour(AppColours::textPrimary);
        drawChevron(-2.5f);
        drawChevron(2.5f);
    }

private:
    bool pointingRight = false;
};

//==============================================================================
// ComposerResizeHandle -- horizontal drag splitter to resize the prompt input
//==============================================================================
class PromptPanel::ComposerResizeHandle : public juce::Component,
                                          public juce::SettableTooltipClient
{
public:
    ComposerResizeHandle()
    {
        setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
        setTooltip("Drag up/down to resize prompt box (double-click to reset)");
    }

    void paint(juce::Graphics& g) override
    {
        const float cx = (float)getWidth() * 0.5f;
        const float cy = (float)getHeight() * 0.5f;

        g.setColour(dragging ? AppColours::primary.withAlpha(0.85f)
                             : (hovered ? AppColours::textSecondary.withAlpha(0.65f)
                                        : AppColours::border.withAlpha(0.55f)));
        g.fillRoundedRectangle(8.0f, cy - 0.75f, (float)getWidth() - 16.0f, 1.5f, 0.75f);

        g.setColour(dragging ? AppColours::primaryLight
                             : (hovered ? AppColours::textPrimary
                                        : AppColours::textSecondary.withAlpha(0.7f)));
        g.fillRoundedRectangle(cx - 20.0f, cy - 2.0f, 40.0f, 4.0f, 2.0f);
    }

    void mouseEnter(const juce::MouseEvent&) override { hovered = true; repaint(); }
    void mouseExit(const juce::MouseEvent&) override { hovered = false; repaint(); }

    void mouseDown(const juce::MouseEvent& e) override
    {
        dragging = true;
        dragStartScreenY = e.getScreenY();
        if (onDragStarted)
            onDragStarted();
        repaint();
    }

    void mouseDrag(const juce::MouseEvent& e) override
    {
        if (onDragged)
            onDragged(dragStartScreenY - e.getScreenY());
    }

    void mouseUp(const juce::MouseEvent&) override
    {
        dragging = false;
        repaint();
    }

    void mouseDoubleClick(const juce::MouseEvent&) override
    {
        if (onResetRequested)
            onResetRequested();
    }

    std::function<void()> onDragStarted;
    std::function<void(int)> onDragged;
    std::function<void()> onResetRequested;

private:
    bool hovered = false;
    bool dragging = false;
    int dragStartScreenY = 0;
};

//==============================================================================
PromptPanel::PromptPanel(AppState& state, const juce::File& threadStoreOverride)
    : appState(state),
      threadStoreFile(threadStoreOverride.getFullPathName().isNotEmpty()
                          ? threadStoreOverride
                          : getDefaultThreadStoreFile())
{
    setupHeaderControls();
    setupChatThread();
    setupQuickTagChips();
    setupPromptInput();
    setupNegativePromptInput();
    setupGenreSelector();
    setupDurationControls();
    setupGenerateButton();
    setupHistoryButton();
    setupStatusPanel();

    setViewMode(ViewMode::Chat);
    isConnected = appState.isServerConnected();
    rsiBridgeClient.setNetworkEnabled(isConnected);

    // Auto-load persisted local threads BEFORE creating an empty default thread
    {
        Project::AgentThreadState ts(appState.getProjectState());
        if (ts.listThreads().empty())
            loadThreadsFromDisk();
    }
    reloadThreadsFromProjectState();
    
    appState.addListener(this);

    // Only run silent startup checks in the real standalone desktop app
    // so headless unit tests stay 100% deterministic and offline-safe.
    if (juce::JUCEApplicationBase::isStandaloneApp())
    {
        triggerSilentStartupUpdateCheck();
        triggerSilentStartupLicenseVerify();
    }
}

PromptPanel::~PromptPanel()
{
    appState.removeListener(this);
    if (!threadsLoadedFromProjectFile)
    {
        bool hasAnyMessage = false;
        Project::AgentThreadState ts(appState.getProjectState());
        const auto threads = ts.listThreads();
        for (const auto& t : threads)
        {
            if (t.messageCount > 0)
            {
                hasAnyMessage = true;
                break;
            }
        }
        if (threadStoreDirty || hasAnyMessage || threads.size() > 1)
            saveThreadsToDisk();
    }
    settingsWindow.reset();
}

//==============================================================================
void PromptPanel::setupHeaderControls()
{
    modeCombo.addItem("Chat", 1);
    modeCombo.addItem("Builder", 2);
    modeCombo.setSelectedId(1, juce::dontSendNotification);
    modeCombo.setTooltip("Switch workspace mode (Chat Agent / Prompt Builder - extensible for Slice 3 Browser tab)");
    modeCombo.onChange = [this]() {
        const int id = modeCombo.getSelectedId();
        setViewMode(id == 2 ? ViewMode::Builder : ViewMode::Chat);
    };
    addAndMakeVisible(modeCombo);

    providerIds = { "apollo_local", "antigravity_cli", "claude_sdk", "openai_codex", "gemini_cli", "copilot_cli" };
    providerBaseNames["apollo_local"] = "Apollo Local";
    providerBaseNames["antigravity_cli"] = "Antigravity ACP";
    providerBaseNames["claude_sdk"] = "Claude ACP";
    providerBaseNames["openai_codex"] = "Codex ACP";
    providerBaseNames["gemini_cli"] = "Gemini ACP";
    providerBaseNames["copilot_cli"] = "Copilot ACP";
    providerCombo.addItem("Apollo Local", 1);
    providerCombo.addItem("Antigravity ACP", 2);
    providerCombo.addItem("Claude ACP", 3);
    providerCombo.addItem("Codex ACP", 4);
    providerCombo.addItem("Gemini ACP", 5);
    providerCombo.addItem("Copilot ACP", 6);
    providerCombo.setSelectedId(1, juce::dontSendNotification);
    providerCombo.setTooltip("Select Producer Agent provider (Apollo Local offline or Universal ACP CLI reusing subscription login)");
    providerCombo.onChange = [this]() {
        pendingProviderId.clear();
        const juce::String newId = getSelectedProviderId();
        const juce::String newLabel = providerCombo.getText().isNotEmpty() ? providerCombo.getText() : newId;

        if (lastSelectedProviderId.isNotEmpty() && !newId.equalsIgnoreCase(lastSelectedProviderId))
        {
            Project::AgentThreadState ts(appState.getProjectState());
            const bool threadHasHistory = activeThreadId.isNotEmpty()
                && !ts.getMessages(activeThreadId).empty();
            if (threadHasHistory && viewMode == ViewMode::Chat)
            {
                const juce::String oldLabel = lastSelectedProviderLabel.isNotEmpty()
                    ? lastSelectedProviderLabel
                    : lastSelectedProviderId;
                addSystemCard(
                    "Model / Provider Switched",
                    "Switched chat provider: " + oldLabel + " -> " + newLabel
                        + ". Changing models starts a new provider context window (Apollo passes a compact summary of recent turns). "
                        "Use Threads -> + New Thread for a completely fresh context.",
                    {}, {}, true);
            }
        }

        lastSelectedProviderId = newId;
        lastSelectedProviderLabel = newLabel;

        if (activeThreadId.isNotEmpty())
        {
            Project::AgentThreadState ts(appState.getProjectState());
            ts.updateThreadMetadata(activeThreadId, newId, agencyMode);
            persistThreadsAfterMutation();
        }
        resized();
    };
    addAndMakeVisible(providerCombo);

    agencyCombo.addItem("Ask", (int)AgencyMode::Ask);
    agencyCombo.addItem("1-Click", (int)AgencyMode::OneClick);
    agencyCombo.addItem("Auto", (int)AgencyMode::Auto);
    agencyCombo.setSelectedId((int)AgencyMode::OneClick, juce::dontSendNotification);
    agencyCombo.setTooltip("Agency Mode: Ask (always confirm) | 1-Click (default action cards) | Auto (undoable autopilot)");
    agencyCombo.onChange = [this]() {
        const int id = agencyCombo.getSelectedId();
        if (id == (int)AgencyMode::Ask)
            setAgencyMode(AgencyMode::Ask, true);
        else if (id == (int)AgencyMode::Auto)
            setAgencyMode(AgencyMode::Auto, true);
        else
            setAgencyMode(AgencyMode::OneClick, true);
    };
    addAndMakeVisible(agencyCombo);

    threadsButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    threadsButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    threadsButton.setTooltip("Switch or create conversation threads (auto-saved locally & inside .mmg projects)");
    threadsButton.onClick = [this]() { showThreadsPopup(); };
    addAndMakeVisible(threadsButton);

    settingsButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    settingsButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    settingsButton.setTooltip("Agent Settings: Providers, Plan, Neural Stems, Skills, Tools, Usage & Privacy, Memory");
    settingsButton.onClick = [this]() { openAgentSettingsDialog(); };
    addAndMakeVisible(settingsButton);

    collapseButton = std::make_unique<CollapseChevronButton>();
    collapseButton->setPointingRight(false);
    collapseButton->setTooltip("Collapse / expand Agent sidebar");
    collapseButton->onClick = [this]() { setCollapsed(!collapsed); };
    addAndMakeVisible(*collapseButton);

    // Toggleable auto-attached Session Context chip
    contextChipButton.setClickingTogglesState(true);
    contextChipButton.setToggleState(true, juce::dontSendNotification);
    contextChipButton.setTooltip("Toggle auto-attaching session context (BPM, key, tracks, selected clip, active browser URL) to agent turns");
    contextChipButton.onClick = [this]() {
        setSessionContextAttached(contextChipButton.getToggleState(), true);
    };
    addAndMakeVisible(contextChipButton);
    updateContextChipAppearance();
}

void PromptPanel::setupChatThread()
{
    chatViewport.setViewedComponent(&chatContainer, false);
    chatViewport.setScrollBarsShown(true, false);
    addAndMakeVisible(chatViewport);

    composerResizeHandle = std::make_unique<ComposerResizeHandle>();
    {
        auto dragStartH = std::make_shared<int>(composerInputHeight);
        composerResizeHandle->onDragStarted = [this, dragStartH]() {
            *dragStartH = composerInputHeight;
        };
        composerResizeHandle->onDragged = [this, dragStartH](int deltaUp) {
            const int fixedChrome = 72 + 24 + 24 + 32 + 26 + 34 + (showExcludeInChat ? 32 : 0) + 110;
            const int maxH = juce::jmax(96, getHeight() - fixedChrome);
            const int clamped = juce::jlimit(54, maxH, *dragStartH + deltaUp);
            if (clamped != composerInputHeight)
            {
                composerInputHeight = clamped;
                resized();
            }
        };
        composerResizeHandle->onResetRequested = [this]() {
            composerInputHeight = 76;
            resized();
        };
    }
    addAndMakeVisible(*composerResizeHandle);
}

void PromptPanel::setupQuickTagChips()
{
    quickTagsLabel.setText("Quick Tags", juce::dontSendNotification);
    quickTagsLabel.setFont(juce::Font(11.5f, juce::Font::bold));
    quickTagsLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    addAndMakeVisible(quickTagsLabel);

    const juce::StringArray tags = {
        "warm analog", "dark moody", "swung pocket", "808 glide",
        "rhodes chords", "cinematic", "vinyl warmth", "sparse space"
    };
    for (const auto& tag : tags)
    {
        auto* btn = quickTagButtons.add(new juce::TextButton("+ " + tag));
        btn->setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
        btn->setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
        btn->onClick = [this, tag]() {
            appendToPrompt(tag + ",");
            promptInput.grabKeyboardFocus();
        };
        addAndMakeVisible(btn);
    }
}

void PromptPanel::setupPromptInput()
{
    promptLabel.setText("Prompt", juce::dontSendNotification);
    promptLabel.setFont(juce::Font(13.0f, juce::Font::bold));
    promptLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
    addAndMakeVisible(promptLabel);
    
    promptInput.setMultiLine(true);
    promptInput.setReturnKeyStartsNewLine(false);
    promptInput.setScrollbarsShown(true);
    promptInput.setPopupMenuEnabled(true);
    promptInput.setTextToShowWhenEmpty("Describe your track or ask the Producer Agent...",
                                       AppColours::textSecondary);
    promptInput.setFont(juce::Font(13.5f));
    
    promptInput.onReturnKey = [this] {
        if (isGenerating || promptInput.getText().trim().isEmpty())
            return;
        if (viewMode == ViewMode::Chat)
            triggerAskAgent();
        else
            triggerGenerate();
    };
    
    addAndMakeVisible(promptInput);
}

void PromptPanel::setupNegativePromptInput()
{
    negativePromptLabel.setText("Exclude (optional)", juce::dontSendNotification);
    negativePromptLabel.setFont(juce::Font(12.0f));
    negativePromptLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    addAndMakeVisible(negativePromptLabel);
    
    negativePromptInput.setMultiLine(false);
    negativePromptInput.setReturnKeyStartsNewLine(false);
    negativePromptInput.setScrollbarsShown(false);
    negativePromptInput.setPopupMenuEnabled(true);
    negativePromptInput.setTextToShowWhenEmpty("Exclude e.g. hi-hat rolls, 808, brass...",
                                               AppColours::textSecondary.withAlpha(0.75f));
    negativePromptInput.setFont(juce::Font(12.5f));
    negativePromptInput.setColour(juce::TextEditor::backgroundColourId,
                                  AppColours::surface.darker(0.15f));
    negativePromptInput.onReturnKey = [this] {
        if (!isGenerating && promptInput.getText().trim().isNotEmpty())
            triggerGenerate();
    };
    addAndMakeVisible(negativePromptInput);

    excludeToggleButton.setClickingTogglesState(true);
    excludeToggleButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    excludeToggleButton.setColour(juce::TextButton::buttonOnColourId, AppColours::primary.withAlpha(0.45f));
    excludeToggleButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    excludeToggleButton.setColour(juce::TextButton::textColourOnId, AppColours::textPrimary);
    excludeToggleButton.setTooltip("Show/hide Exclude (negative prompt) field");
    excludeToggleButton.onClick = [this]() {
        showExcludeInChat = excludeToggleButton.getToggleState();
        resized();
    };
    addAndMakeVisible(excludeToggleButton);
}

void PromptPanel::setupGenreSelector()
{
    genreLabel.setText("Genre", juce::dontSendNotification);
    genreLabel.setFont(juce::Font(12.0f));
    genreLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    genreLabel.setVisible(false);
    addChildComponent(genreLabel);
    
    genrePresets = {
        { "G-Funk",     "",    92 },
        { "Trap",       "",    140 },
        { "Boom Bap",   "",    90 },
        { "Lo-Fi",      "",    85 },
        { "Drill",      "",    140 },
        { "RnB",        "",    100 },
        { "Jazz Hop",   "",    88 },
        { "Custom",     "",    100 }
    };
    
    for (int i = 0; i < (int)genrePresets.size(); ++i)
        genreSelector.addItem(genrePresets[i].name, i + 1);
    genreSelector.setSelectedId(1);
    genreSelector.setVisible(false);
    addChildComponent(genreSelector);
}

void PromptPanel::setupDurationControls()
{
    durationLabel.setText("Duration", juce::dontSendNotification);
    durationLabel.setFont(juce::Font(12.0f));
    durationLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    addAndMakeVisible(durationLabel);
    
    durationSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    durationSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 60, 20);
    durationSlider.setRange(4, 256, 4);
    durationSlider.setValue(appState.getDurationBars(), juce::dontSendNotification);
    durationSlider.setTextValueSuffix(" bars");
    durationSlider.onValueChange = [this] {
        int bars = juce::jlimit(4, 256, (int)durationSlider.getValue());
        durationExplicitlySelected = true;
        selectedDurationSeconds = 0.0;
        appState.setDurationBars(bars);
        syncDurationControlsFromBars(bars);
        persistDurationPresetToActiveThread(bars, 0.0);
    };
    addAndMakeVisible(durationSlider);

    takesLabel.setText("Takes", juce::dontSendNotification);
    takesLabel.setFont(juce::Font(12.0f));
    takesLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    addAndMakeVisible(takesLabel);

    takesSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    takesSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 60, 20);
    takesSlider.setRange(1, 8, 1);
    takesSlider.setValue(appState.getNumTakes(), juce::dontSendNotification);
    takesSlider.setTextValueSuffix(" takes");
    takesSlider.onValueChange = [this] {
        int takes = (int)takesSlider.getValue();
        appState.setNumTakes(takes);
        takesPillCombo.setSelectedId(takes, juce::dontSendNotification);
    };
    addAndMakeVisible(takesSlider);

    barsPillCombo.addItem("Duration: Auto", kDurationAutoId);
    barsPillCombo.addSeparator();
    barsPillCombo.addItem("Duration: 1 min", kDuration1MinId);
    barsPillCombo.addItem("Duration: 2 min", kDuration2MinId);
    barsPillCombo.addItem("Duration: 3 min", kDuration3MinId);
    barsPillCombo.addItem("Duration: 4 min", kDuration4MinId);
    barsPillCombo.addSeparator();
    for (int b : { 8, 16, 32, 64 })
        barsPillCombo.addItem("Duration: " + juce::String(b) + " bars", b);
    barsPillCombo.setSelectedId(kDurationAutoId, juce::dontSendNotification);
    barsPillCombo.setTooltip("Generation length: Auto (honors prompt duration), musical minutes, or explicit bar count (persisted per thread)");
    barsPillCombo.onChange = [this]() {
        applySelectedDurationPreset(barsPillCombo.getSelectedId(), true);
    };
    addAndMakeVisible(barsPillCombo);

    for (int t = 1; t <= 8; ++t)
        takesPillCombo.addItem(juce::String(t) + (t == 1 ? " take" : " takes"), t);
    takesPillCombo.setSelectedId(juce::jlimit(1, 8, appState.getNumTakes()), juce::dontSendNotification);
    takesPillCombo.setTooltip("Number of comping takes per track");
    takesPillCombo.onChange = [this]() {
        int takes = takesPillCombo.getSelectedId();
        if (takes > 0)
        {
            appState.setNumTakes(takes);
            takesSlider.setValue(takes, juce::dontSendNotification);
            resized();
        }
    };
    addAndMakeVisible(takesPillCombo);
    
    durationValueLabel.setVisible(false);
}

void PromptPanel::setupGenerateButton()
{
    askAgentButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    askAgentButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    askAgentButton.setTooltip("Send to Producer Agent for orchestration advice, prompt refinement, or draft creation (Enter)");
    askAgentButton.onClick = [this]() {
        if (isAgentStreaming && activeStreamRequestId.isNotEmpty())
        {
            stopActiveAgentStream();
            return;
        }
        triggerAskAgent();
    };
    addAndMakeVisible(askAgentButton);

    generateButton.setColour(juce::TextButton::buttonColourId, AppColours::primary);
    generateButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    generateButton.setButtonText("Generate");
    generateButton.onClick = [this] { triggerGenerate(); };
    generateButton.setEnabled(true);
    generateButton.setVisible(true);
    addAndMakeVisible(generateButton);
    
    cancelButton.setColour(juce::TextButton::buttonColourId, AppColours::error);
    cancelButton.onClick = [this] {
        listeners.call(&PromptPanel::Listener::cancelRequested);
    };
    cancelButton.setVisible(false);
    addChildComponent(cancelButton);
    
    analyzeButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    analyzeButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    analyzeButton.setTooltip("Analyze a reference audio file or URL to extract BPM, key, and prompt hints");
    analyzeButton.onClick = [this] {
        juce::PopupMenu menu;
        menu.addItem(1, "Analyze Local File...");
        menu.addItem(2, "Analyze URL...");
        menu.addSeparator();
        menu.addItem(3, "Tip: Drag & drop audio anywhere on this panel", false, false);
        
        juce::Component::SafePointer<PromptPanel> safeThis(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&analyzeButton),
            [safeThis](int result) {
                if (safeThis == nullptr)
                    return;
                if (result == 1)
                {
                    auto chooser = std::make_shared<juce::FileChooser>(
                        "Select Audio File to Analyze",
                        juce::File::getSpecialLocation(juce::File::userMusicDirectory),
                        "*.wav;*.mp3;*.flac;*.aiff;*.ogg;*.m4a;*.mid;*.midi");
                    
                    chooser->launchAsync(juce::FileBrowserComponent::openMode
                                         | juce::FileBrowserComponent::canSelectFiles,
                        [safeThis, chooser](const juce::FileChooser& fc) {
                            if (safeThis == nullptr)
                                return;
                            auto file = fc.getResult();
                            if (file.existsAsFile())
                                safeThis->listeners.call(&PromptPanel::Listener::analyzeFileRequested, file);
                        });
                }
                else if (result == 2)
                {
                    safeThis->showAnalyzeUrlDialog();
                }
            });
    };
    addAndMakeVisible(analyzeButton);
}

void PromptPanel::setupHistoryButton()
{
    historyButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    historyButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    historyButton.setTooltip("Show recent prompts (favorites and history)");
    historyButton.onClick = [this] { showHistoryPopup(); };
    addAndMakeVisible(historyButton);
}

void PromptPanel::setupStatusPanel()
{
    generationStatusLabel.setText("Status: Idle", juce::dontSendNotification);
    generationStatusLabel.setFont(juce::Font(11.5f, juce::Font::bold));
    generationStatusLabel.setMinimumHorizontalScale(1.0f);
    generationStatusLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    addAndMakeVisible(generationStatusLabel);

    generationDetailLabel.setText("Ready", juce::dontSendNotification);
    generationDetailLabel.setFont(juce::Font(11.5f));
    generationDetailLabel.setMinimumHorizontalScale(1.0f);
    generationDetailLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    addAndMakeVisible(generationDetailLabel);
}

//==============================================================================
void PromptPanel::setViewMode(ViewMode newMode)
{
    viewMode = newMode;
    modeCombo.setSelectedId(viewMode == ViewMode::Builder ? 2 : 1, juce::dontSendNotification);
    resized();
    repaint();
}

void PromptPanel::setCollapsed(bool shouldCollapse)
{
    if (collapsed == shouldCollapse)
        return;

    collapsed = shouldCollapse;
    if (collapseButton != nullptr)
    {
        collapseButton->setPointingRight(collapsed);
        collapseButton->setTooltip(collapsed ? "Expand Agent sidebar" : "Collapse Agent sidebar");
    }

    listeners.call(&PromptPanel::Listener::sidebarCollapseToggled, collapsed);
    resized();
    repaint();
}

juce::String PromptPanel::getSelectedProviderId() const
{
    const int idx = providerCombo.getSelectedItemIndex();
    if (idx >= 0 && idx < providerIds.size())
        return providerIds[idx];
    return "apollo_local";
}

juce::String PromptPanel::getSelectedPlannerProviderId() const
{
    const juce::String raw = getSelectedProviderId().trim().toLowerCase();
    if (raw.isEmpty() || raw == "apollo_local" || raw == "local" || raw == "default")
        return "apollo_local";
    if (raw == "antigravity_cli" || raw == "antigravity_acp" || raw == "antigravity")
        return "antigravity_acp";
    if (raw == "claude_sdk" || raw == "claude_acp" || raw == "anthropic_api" || raw == "claude")
        return "claude";
    if (raw == "gemini_cli" || raw == "gemini_acp" || raw == "gemini_api" || raw == "gemini")
        return "gemini";
    if (raw == "openai_api" || raw == "openai")
        return "openai";
    if (raw == "openai_codex" || raw == "codex_acp" || raw == "codex")
        return "codex";
    if (raw == "copilot_cli" || raw == "copilot_acp" || raw == "copilot")
        return "copilot";
    return raw;
}

juce::String PromptPanel::getSelectedPlannerProviderDisplayName() const
{
    const juce::String rawId = getSelectedProviderId().trim();
    const auto key = rawId.toLowerCase().toStdString();
    if (auto it = providerBaseNames.find(key); it != providerBaseNames.end() && it->second.isNotEmpty())
        return it->second;

    juce::String label = providerCombo.getText().trim();
    const int bracketIdx = label.indexOf(" [");
    if (bracketIdx > 0)
        label = label.substring(0, bracketIdx).trim();
    if (label.isNotEmpty())
        return label;

    return resolveProviderDisplayName(rawId);
}

bool PromptPanel::selectProviderById(const juce::String& providerId)
{
    const juce::String target = providerId.trim();
    if (target.isEmpty())
        return false;
    for (int i = 0; i < providerIds.size(); ++i)
    {
        if (providerIds[i].equalsIgnoreCase(target))
        {
            pendingProviderId.clear();
            providerCombo.setSelectedItemIndex(i, juce::dontSendNotification);
            lastSelectedProviderId = providerIds[i];
            lastSelectedProviderLabel = providerCombo.getText();
            return true;
        }
    }
    pendingProviderId = target;
    return false;
}

void PromptPanel::setAgencyMode(AgencyMode mode, bool persist)
{
    agencyMode = mode;
    agencyCombo.setSelectedId((int)mode, juce::dontSendNotification);
    if (persist)
    {
        Project::AgentThreadState ts(appState.getProjectState());
        ts.setSavedAgencyMode(mode);
        if (activeThreadId.isNotEmpty())
            ts.updateThreadMetadata(activeThreadId, getSelectedProviderId(), mode);
        persistThreadsAfterMutation();
    }
    resized();
}

void PromptPanel::setSessionContextAttached(bool attached, bool persist)
{
    sessionContext.attached = attached;
    contextChipButton.setToggleState(attached, juce::dontSendNotification);
    if (persist)
    {
        Project::AgentThreadState ts(appState.getProjectState());
        ts.setAttachSessionContext(attached);
        persistThreadsAfterMutation();
    }
    updateContextChipAppearance();
}

void PromptPanel::setSessionContext(const SessionContextSnapshot& snapshot)
{
    const bool keepAttached = sessionContext.attached;
    sessionContext = snapshot;
    sessionContext.attached = keepAttached;
    updateContextChipAppearance();
}

void PromptPanel::setActiveBrowserUrl(const juce::String& url)
{
    const auto cleaned = url.trim();
    if (sessionContext.activeBrowserUrl == cleaned)
        return;
    sessionContext.activeBrowserUrl = cleaned;
    updateContextChipAppearance();
}

void PromptPanel::prefillComposerForBrowserReference(const juce::String& url,
                                                     const juce::String& promptSuffix)
{
    if (collapsed)
        setCollapsed(false);
    if (viewMode != ViewMode::Chat)
        setViewMode(ViewMode::Chat);

    const auto cleanedUrl = url.trim();
    const auto cleanedSuffix = promptSuffix.trim();
    juce::String prefill;
    if (cleanedUrl.isNotEmpty())
        prefill = "Reference page: " + cleanedUrl + " - ";
    if (cleanedSuffix.isNotEmpty())
        prefill += cleanedSuffix;

    promptInput.setText(prefill, juce::dontSendNotification);
    promptInput.moveCaretToEnd();
    promptInput.grabKeyboardFocus();
}

void PromptPanel::updateContextChipAppearance()
{
    auto live = buildCurrentContextSnapshot();
    contextChipButton.setButtonText(live.formatChipLabel());

    const bool bpmDiverged = sessionContext.attached
        && live.referenceBpm >= 40
        && live.bpm >= 40
        && live.referenceBpm != live.bpm;

    if (bpmDiverged)
    {
        contextChipButton.setColour(juce::TextButton::buttonColourId, AppColours::warning.withAlpha(0.28f));
        contextChipButton.setColour(juce::TextButton::buttonOnColourId, AppColours::warning.withAlpha(0.32f));
        contextChipButton.setColour(juce::TextButton::textColourOffId, AppColours::warning.brighter(0.25f));
        contextChipButton.setColour(juce::TextButton::textColourOnId, AppColours::warning.brighter(0.30f));
        contextChipButton.setTooltip(
            "Tempo changed to " + juce::String(live.bpm) + " BPM (was " + juce::String(live.referenceBpm) + " BPM). "
            "MIDI tracks and metronome adapt live, while rendered audio/sample clips stay at the original tempo until regenerated or re-recorded. "
            "Click to toggle attaching session context.");
    }
    else
    {
        contextChipButton.setColour(juce::TextButton::buttonColourId,
                                    sessionContext.attached ? AppColours::primary.withAlpha(0.24f)
                                                            : AppColours::surface.darker(0.1f));
        contextChipButton.setColour(juce::TextButton::buttonOnColourId, AppColours::primary.withAlpha(0.28f));
        contextChipButton.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
        contextChipButton.setColour(juce::TextButton::textColourOnId, AppColours::textPrimary);
        contextChipButton.setTooltip("Toggle auto-attaching session context (BPM, key, tracks, selected clip, active browser URL) to agent turns");
    }
    contextChipButton.repaint();
}

SessionContextSnapshot PromptPanel::buildCurrentContextSnapshot() const
{
    SessionContextSnapshot snap;
    snap.attached = sessionContext.attached;
    snap.selectedClip = sessionContext.selectedClip;
    snap.activeBrowserUrl = sessionContext.activeBrowserUrl;

    // Always read authoritative live workspace state from AppState & ProjectState
    // (never pinned to stale values from previous projects or setSessionContext calls)
    snap.bpm = appState.getBPM();
    snap.referenceBpm = appState.isBpmDivergedFromReference() ? appState.getReferenceBPM() : 0;
    snap.key = appState.getKey().trim();
    snap.genre = appState.getGenre().trim();
    snap.bars = appState.getDurationBars();
    snap.durationSeconds = selectedDurationSeconds > 0.0 ? selectedDurationSeconds : lastResolvedDurationSeconds;
    snap.vocalPocket = vocalPocketEnabled;
    snap.numTakes = appState.getNumTakes();

    auto mixerNode = appState.getProjectState().getState().getChildWithName(Project::IDs::MIXER);
    if (mixerNode.isValid())
    {
        for (int i = 0; i < mixerNode.getNumChildren(); ++i)
        {
            auto child = mixerNode.getChild(i);
            if (child.hasType(Project::IDs::TRACK))
            {
                auto tName = child.getProperty(Project::IDs::name).toString().trim();
                if (tName.isNotEmpty())
                    snap.trackNames.add(tName);
            }
        }
    }
    else if (!sessionContext.trackNames.isEmpty())
    {
        snap.trackNames = sessionContext.trackNames;
    }

    auto projFile = appState.getCurrentProjectFile();
    if (projFile.existsAsFile())
        snap.projectName = projFile.getFileNameWithoutExtension();

    if (snap.attached)
        snap.dawState = Project::DawToolExecutor::captureDawStateVar(appState);

    return snap;
}

juce::String PromptPanel::resolveProviderDisplayName(const juce::String& providerId) const
{
    const auto key = providerId.trim().toLowerCase().toStdString();
    if (auto it = providerBaseNames.find(key); it != providerBaseNames.end() && it->second.isNotEmpty())
        return it->second;
    if (key == "apollo_local")
        return "Apollo Local";
    return providerId.trim().isNotEmpty() ? providerId.trim() : juce::String("Apollo Local");
}

juce::String PromptPanel::getProviderDisplayLabel(const juce::String& providerId) const
{
    const auto target = providerId.trim();
    for (int i = 0; i < providerIds.size(); ++i)
    {
        if (providerIds[i].equalsIgnoreCase(target))
            return providerCombo.getItemText(i);
    }
    return {};
}

void PromptPanel::updateProvidersFromJson(const juce::String& json)
{
    auto parsed = juce::JSON::parse(json);
    auto* obj = parsed.getDynamicObject();
    if (obj == nullptr)
        return;

    auto* arr = obj->getProperty("providers").getArray();
    if (arr == nullptr || arr->isEmpty())
        return;

    const juce::String desiredId = pendingProviderId.isNotEmpty()
        ? pendingProviderId
        : getSelectedProviderId();
    providerCombo.clear(juce::dontSendNotification);
    providerIds.clear();

    int selectedIndex = 0;
    bool matchedDesired = false;
    for (int i = 0; i < arr->size(); ++i)
    {
        if (auto* p = (*arr)[i].getDynamicObject())
        {
            const juce::String id = p->getProperty("provider_id").toString();
            const juce::String name = p->getProperty("display_name").toString();
            const bool avail = (bool)p->getProperty("available");
            const juce::String authStatus = p->getProperty("auth_status").toString().trim().toLowerCase();
            if (id.isEmpty())
                continue;

            providerIds.add(id);
            const juce::String baseName = name.isNotEmpty() ? name : id;
            providerBaseNames[id.toLowerCase().toStdString()] = baseName;

            juce::String label = baseName;
            if (id != "apollo_local")
            {
                if (authStatus == "missing_key")
                    label += " [BYOK Key Needed]";
                else if (authStatus == "auth_required")
                    label += " [Sign In]";
                else if (authStatus == "not_installed")
                    label += " [Setup]";
                else if (authStatus == "disabled")
                    label += " [Disabled]";
                else if (authStatus.isEmpty() && !avail)
                    label += " [Setup]";
            }

            providerCombo.addItem(label, providerIds.size());
            if (id.equalsIgnoreCase(desiredId))
            {
                selectedIndex = providerIds.size() - 1;
                matchedDesired = true;
            }
        }
    }

    if (matchedDesired)
        pendingProviderId.clear();

    if (providerIds.size() > 0)
    {
        providerCombo.setSelectedItemIndex(selectedIndex, juce::dontSendNotification);
        lastSelectedProviderId = getSelectedProviderId();
        lastSelectedProviderLabel = providerCombo.getText();
    }

    resized();
}

void PromptPanel::updateAgentSettingsFromJson(const juce::String& json)
{
    lastSettingsJson = json;
    if (settingsWindow != nullptr)
        settingsWindow->getContent().updateSettingsJson(json);
}

void PromptPanel::updateAgentUsageFromJson(const juce::String& json)
{
    lastUsageJson = json;
    if (settingsWindow != nullptr)
        settingsWindow->getContent().updateUsageJson(json);
}

void PromptPanel::updateAgentMemoryFromJson(const juce::String& json)
{
    lastMemoryJson = json;
    if (settingsWindow != nullptr)
        settingsWindow->getContent().updateMemoryJson(json);
}

void PromptPanel::updateAgentRegistryFromJson(const juce::String& json)
{
    lastRegistryJson = json;
    if (settingsWindow != nullptr)
        settingsWindow->getContent().updateRegistryJson(json);
}

void PromptPanel::updateAgentProviderProbeFromJson(const juce::String& json)
{
    lastProbeJson = json;
    if (settingsWindow != nullptr)
        settingsWindow->getContent().updateProbeResultJson(json);
}

void PromptPanel::updateAgentProviderLoginFromJson(const juce::String& json)
{
    lastLoginJson = json;
    if (auto parsed = juce::JSON::parse(json); auto* obj = parsed.getDynamicObject())
    {
        const auto pid = obj->getProperty("provider_id").toString().trim().toLowerCase();
        if (pid.isNotEmpty())
            recentCardLoginClickMs.erase(pid.toStdString());
    }
    if (settingsWindow != nullptr)
        settingsWindow->getContent().updateLoginResultJson(json);
}

void PromptPanel::openAgentSettingsDialog(bool focusProvidersTab)
{
    if (settingsWindow == nullptr)
    {
        settingsWindow = std::make_unique<AgentSettingsDialogWindow>();
        auto& content = settingsWindow->getContent();
        content.setAgentBridgeClient(&rsiBridgeClient);
        juce::Component::SafePointer<PromptPanel> safePanel(this);
        auto refreshRsiModelStatus = [safePanel]() {
            if (safePanel == nullptr)
                return;
            safePanel->rsiBridgeClient.getRsiModelStatus({}, [safePanel](const AgentBridgeClient::RpcResponse& resp) {
                if (safePanel == nullptr || !resp.ok || !resp.result.isObject())
                    return;
                const auto json = juce::JSON::toString(resp.result, true);
                auto apply = [safePanel, json]() {
                    if (safePanel == nullptr)
                        return;
                    safePanel->lastRsiModelStatusJson = json;
                    if (safePanel->settingsWindow != nullptr)
                        safePanel->settingsWindow->getContent().updateRsiModelStatusJson(json);
                };
                if (juce::MessageManager::existsAndIsCurrentThread())
                    apply();
                else
                    juce::MessageManager::callAsync(apply);
            });
        };
        content.onUpdateSettings = [this](const juce::String& patch) {
            listeners.call(&PromptPanel::Listener::agentSettingsUpdateRequested, patch);
        };
        content.onResetUsage = [this](const juce::String& hostId) {
            listeners.call(&PromptPanel::Listener::agentUsageResetRequested, hostId);
        };
        content.onMemoryFeedback = [this](const juce::String& feedback) {
            listeners.call(&PromptPanel::Listener::agentMemoryFeedbackRequested, feedback);
        };
        content.onProbeProvider = [this](const juce::String& providerId) {
            listeners.call(&PromptPanel::Listener::agentProviderProbeRequested, providerId);
        };
        content.onLoginProvider = [this](const juce::String& providerId, const juce::String& methodId) {
            listeners.call(&PromptPanel::Listener::agentProviderLoginRequested, providerId, methodId);
        };
        content.onSetProviderKey = [this](const juce::String& providerId, const juce::String& apiKey) {
            listeners.call(&PromptPanel::Listener::agentProviderKeySetRequested, providerId, apiKey);
        };
        content.onDeleteProviderKey = [this](const juce::String& providerId) {
            listeners.call(&PromptPanel::Listener::agentProviderKeyDeleteRequested, providerId);
        };
        content.onRegistryGetRequested = [this]() {
            listeners.call(&PromptPanel::Listener::agentRegistryGetRequested);
        };
        content.onPlanTierChanged = [this](ApolloMonetization::PlanTier tier) {
            appState.setPlanTier(tier);
        };
        content.onSponsorFeedUrlChanged = [this](const juce::String& url) {
            appState.setSponsorFeedUrl(url);
        };
        content.onLicenseActivateRequested = [this](const juce::String& licenseKey) {
            bool expected = false;
            if (!licenseOpInFlight.compare_exchange_strong(expected, true))
            {
                if (settingsWindow != nullptr)
                    settingsWindow->getContent().setFeedbackStatus("License operation already in progress...", false);
                return;
            }

            if (settingsWindow != nullptr)
                settingsWindow->getContent().setFeedbackStatus("Activating license key...", false);

            juce::Component::SafePointer<PromptPanel> safeThis(this);
            ApolloMonetization::LicenseManager mgrCopy = appState.getLicenseManager();
            const juce::String keyCopy = licenseKey;

            std::thread([safeThis, mgrCopy = std::move(mgrCopy), keyCopy]() mutable {
                const auto res = mgrCopy.activateLicenseKey(keyCopy);
                if (juce::MessageManager::getInstanceWithoutCreating() == nullptr)
                    return;

                juce::MessageManager::callAsync([safeThis, res]() {
                    if (safeThis == nullptr)
                        return;

                    safeThis->licenseOpInFlight.store(false);

                    if (res.ok)
                    {
                        safeThis->appState.setLicenseState(res.state);
                        if (safeThis->settingsWindow != nullptr)
                        {
                            auto& dialogContent = safeThis->settingsWindow->getContent();
                            dialogContent.setLicenseState(res.state);
                            dialogContent.setCommercialPlanState(
                                safeThis->appState.getPlanTier(),
                                safeThis->appState.getSponsorFeedUrl(),
                                safeThis->appState.getEntitlementState().creditsBalanceMicroUsd);
                            dialogContent.setFeedbackStatus(
                                "License activated: " + ApolloMonetization::planTierDisplayName(res.state.planTier),
                                false);
                        }
                    }
                    else if (safeThis->settingsWindow != nullptr)
                    {
                        const juce::String errText = res.errorMessage.isNotEmpty()
                            ? res.errorMessage
                            : juce::String("Unable to activate license key.");
                        safeThis->settingsWindow->getContent().setFeedbackStatus(
                            "Activation failed: " + errText,
                            true);
                    }
                });
            }).detach();
        };
        content.onLicenseDeactivateRequested = [this]() {
            bool expected = false;
            if (!licenseOpInFlight.compare_exchange_strong(expected, true))
            {
                if (settingsWindow != nullptr)
                    settingsWindow->getContent().setFeedbackStatus("License operation already in progress...", false);
                return;
            }

            if (settingsWindow != nullptr)
                settingsWindow->getContent().setFeedbackStatus("Deactivating this device...", false);

            juce::Component::SafePointer<PromptPanel> safeThis(this);
            ApolloMonetization::LicenseManager mgrCopy = appState.getLicenseManager();

            std::thread([safeThis, mgrCopy = std::move(mgrCopy)]() mutable {
                const auto res = mgrCopy.deactivateCurrentDevice();
                if (juce::MessageManager::getInstanceWithoutCreating() == nullptr)
                    return;

                juce::MessageManager::callAsync([safeThis, res]() {
                    if (safeThis == nullptr)
                        return;

                    safeThis->licenseOpInFlight.store(false);
                    safeThis->appState.setLicenseState(res.state);

                    if (safeThis->settingsWindow != nullptr)
                    {
                        auto& dialogContent = safeThis->settingsWindow->getContent();
                        dialogContent.setLicenseState(res.state);
                        dialogContent.setCommercialPlanState(
                            safeThis->appState.getPlanTier(),
                            safeThis->appState.getSponsorFeedUrl(),
                            safeThis->appState.getEntitlementState().creditsBalanceMicroUsd);

                        if (res.ok)
                        {
                            dialogContent.setFeedbackStatus(
                                "Device deactivated. Apollo reverted to Free tier.",
                                false);
                        }
                        else
                        {
                            const juce::String errText = res.errorMessage.isNotEmpty()
                                ? res.errorMessage
                                : juce::String("Local license cleared, but server could not be reached.");
                            dialogContent.setFeedbackStatus(
                                "Deactivation notice: " + errText,
                                true);
                        }
                    }
                });
            }).detach();
        };
        content.onCheckForUpdatesRequested = [this]() {
            bool expected = false;
            if (!updateOpInFlight.compare_exchange_strong(expected, true))
            {
                if (settingsWindow != nullptr)
                    settingsWindow->getContent().setFeedbackStatus("Update operation already in progress...", false);
                return;
            }

            if (settingsWindow != nullptr)
                settingsWindow->getContent().setFeedbackStatus("Checking for updates...", false);

            juce::Component::SafePointer<PromptPanel> safeThis(this);
            ApolloUpdates::UpdateManager updaterCopy = updateManager;

            std::thread([safeThis, updaterCopy = std::move(updaterCopy)]() mutable {
                const auto res = updaterCopy.checkForUpdates(ApolloUpdates::kCurrentAppVersion);
                if (juce::MessageManager::getInstanceWithoutCreating() == nullptr)
                    return;

                juce::MessageManager::callAsync([safeThis, res]() {
                    if (safeThis == nullptr)
                        return;

                    safeThis->updateOpInFlight.store(false);

                    if (res.ok && res.updateAvailable)
                    {
                        safeThis->cachedAvailableUpdate = res.manifest;
                        safeThis->hasAvailableUpdate = true;
                        safeThis->cachedUpdateStatusText = formatUpdateAvailableStatus(res.manifest);

                        if (safeThis->settingsWindow != nullptr)
                        {
                            auto& dialogContent = safeThis->settingsWindow->getContent();
                            dialogContent.setUpdateStatus(
                                safeThis->cachedUpdateStatusText,
                                true,
                                res.manifest.latestVersion);
                            dialogContent.setFeedbackStatus(
                                safeThis->cachedUpdateStatusText + ". Click Install Update to download and verify SHA-256.",
                                false);
                        }
                    }
                    else if (res.ok)
                    {
                        safeThis->cachedAvailableUpdate = ApolloUpdates::UpdateManifest {};
                        safeThis->hasAvailableUpdate = false;
                        safeThis->cachedUpdateStatusText = "Apollo v"
                            + juce::String(ApolloUpdates::kCurrentAppVersion)
                            + " - Up to date";

                        if (safeThis->settingsWindow != nullptr)
                        {
                            auto& dialogContent = safeThis->settingsWindow->getContent();
                            dialogContent.setUpdateStatus(safeThis->cachedUpdateStatusText, false);
                            dialogContent.setFeedbackStatus("Apollo is up to date.", false);
                        }
                    }
                    else
                    {
                        safeThis->cachedAvailableUpdate = ApolloUpdates::UpdateManifest {};
                        safeThis->hasAvailableUpdate = false;
                        safeThis->cachedUpdateStatusText = "Update check unavailable (offline)";

                        if (safeThis->settingsWindow != nullptr)
                        {
                            auto& dialogContent = safeThis->settingsWindow->getContent();
                            dialogContent.setUpdateStatus(safeThis->cachedUpdateStatusText, false);
                            const juce::String errText = res.errorMessage.isNotEmpty()
                                ? res.errorMessage
                                : juce::String("Unable to reach Apollo update server.");
                            dialogContent.setFeedbackStatus("Update check failed: " + errText, true);
                        }
                    }
                });
            }).detach();
        };
        content.onInstallUpdateRequested = [this]() {
            if (!hasAvailableUpdate)
            {
                if (settingsWindow != nullptr)
                    settingsWindow->getContent().setFeedbackStatus("No verified update is currently available.", true);
                return;
            }

            bool expected = false;
            if (!updateOpInFlight.compare_exchange_strong(expected, true))
            {
                if (settingsWindow != nullptr)
                    settingsWindow->getContent().setFeedbackStatus("Update operation already in progress...", false);
                return;
            }

            if (settingsWindow != nullptr)
                settingsWindow->getContent().setFeedbackStatus("Downloading & verifying update...", false);

            juce::Component::SafePointer<PromptPanel> safeThis(this);
            ApolloUpdates::UpdateManager updaterCopy = updateManager;
            const ApolloUpdates::UpdateManifest manifestCopy = cachedAvailableUpdate;

            std::thread([safeThis, updaterCopy = std::move(updaterCopy), manifestCopy]() mutable {
                const auto res = updaterCopy.downloadAndVerifyInstaller(manifestCopy);
                if (juce::MessageManager::getInstanceWithoutCreating() == nullptr)
                    return;

                juce::MessageManager::callAsync([safeThis, res]() {
                    if (safeThis == nullptr)
                        return;

                    safeThis->updateOpInFlight.store(false);

                    if (res.ok && res.installerFile.existsAsFile())
                    {
                        const bool launched = res.installerFile.startAsProcess(
                            ApolloUpdates::UpdateManager::buildUpgradeLaunchArgs());
                        if (safeThis->settingsWindow != nullptr)
                        {
                            if (launched)
                            {
                                safeThis->settingsWindow->getContent().setFeedbackStatus(
                                    "Verified SHA-256! Launching Apollo upgrade installer...",
                                    false);
                            }
                            else
                            {
                                safeThis->settingsWindow->getContent().setFeedbackStatus(
                                    "Verified SHA-256, but failed to launch installer: "
                                        + res.installerFile.getFullPathName(),
                                    true);
                            }
                        }
                    }
                    else if (safeThis->settingsWindow != nullptr)
                    {
                        const juce::String errText = res.errorMessage.isNotEmpty()
                            ? res.errorMessage
                            : juce::String("Installer download or SHA-256 verification failed.");
                        safeThis->settingsWindow->getContent().setFeedbackStatus(
                            "Update download/verification failed: " + errText,
                            true);
                    }
                });
            }).detach();
        };
        content.onRefreshRsiModelStatus = refreshRsiModelStatus;
        content.onRefreshRequested = [this, refreshRsiModelStatus]() {
            listeners.call(&PromptPanel::Listener::agentSettingsGetRequested);
            listeners.call(&PromptPanel::Listener::agentUsageGetRequested);
            listeners.call(&PromptPanel::Listener::agentMemoryGetRequested,
                           appState.getCurrentProjectFile().getFileNameWithoutExtension());
            listeners.call(&PromptPanel::Listener::agentRegistryGetRequested);
            refreshRsiModelStatus();
        };
        settingsWindow->onClosed = [this]() {
            settingsWindow.reset();
        };
    }

    if (focusProvidersTab)
        settingsWindow->getContent().selectProvidersTab();

    settingsWindow->getContent().setLicenseState(appState.getLicenseState());
    settingsWindow->getContent().setCommercialPlanState(
        appState.getPlanTier(),
        appState.getSponsorFeedUrl(),
        appState.getEntitlementState().creditsBalanceMicroUsd);
    settingsWindow->getContent().setUpdateStatus(
        cachedUpdateStatusText,
        hasAvailableUpdate,
        hasAvailableUpdate ? cachedAvailableUpdate.latestVersion : juce::String());

    if (lastSettingsJson.isNotEmpty())
        settingsWindow->getContent().updateSettingsJson(lastSettingsJson);
    if (lastUsageJson.isNotEmpty())
        settingsWindow->getContent().updateUsageJson(lastUsageJson);
    if (lastMemoryJson.isNotEmpty())
        settingsWindow->getContent().updateMemoryJson(lastMemoryJson);
    if (lastRegistryJson.isNotEmpty())
        settingsWindow->getContent().updateRegistryJson(lastRegistryJson);
    if (lastProbeJson.isNotEmpty())
        settingsWindow->getContent().updateProbeResultJson(lastProbeJson);
    if (lastLoginJson.isNotEmpty())
        settingsWindow->getContent().updateLoginResultJson(lastLoginJson);
    if (lastRsiModelStatusJson.isNotEmpty())
        settingsWindow->getContent().updateRsiModelStatusJson(lastRsiModelStatusJson);

    listeners.call(&PromptPanel::Listener::agentSettingsGetRequested);
    listeners.call(&PromptPanel::Listener::agentUsageGetRequested);
    listeners.call(&PromptPanel::Listener::agentMemoryGetRequested,
                   appState.getCurrentProjectFile().getFileNameWithoutExtension());
    listeners.call(&PromptPanel::Listener::agentRegistryGetRequested);
    if (settingsWindow != nullptr && settingsWindow->getContent().onRefreshRsiModelStatus)
        settingsWindow->getContent().onRefreshRsiModelStatus();
    if (settingsWindow != nullptr)
        settingsWindow->getContent().probeNeuralStems();

    settingsWindow->setVisible(true);
    settingsWindow->toFront(true);
}

void PromptPanel::openNeuralStemsSettingsDialog()
{
    openAgentSettingsDialog(true);
    if (settingsWindow != nullptr)
        settingsWindow->getContent().focusNeuralStemsSection();
}

void PromptPanel::triggerSilentStartupUpdateCheck()
{
    if (!juce::JUCEApplicationBase::isStandaloneApp())
        return;

    bool expected = false;
    if (!updateOpInFlight.compare_exchange_strong(expected, true))
        return;

    juce::Component::SafePointer<PromptPanel> safeThis(this);
    ApolloUpdates::UpdateManager updaterCopy = updateManager;

    std::thread([safeThis, updaterCopy = std::move(updaterCopy)]() mutable {
        const auto res = updaterCopy.checkForUpdates(ApolloUpdates::kCurrentAppVersion);
        if (juce::MessageManager::getInstanceWithoutCreating() == nullptr)
            return;

        juce::MessageManager::callAsync([safeThis, res]() {
            if (safeThis == nullptr)
                return;

            safeThis->updateOpInFlight.store(false);

            if (res.ok && res.updateAvailable)
            {
                safeThis->cachedAvailableUpdate = res.manifest;
                safeThis->hasAvailableUpdate = true;
                safeThis->cachedUpdateStatusText = formatUpdateAvailableStatus(res.manifest);

                if (safeThis->settingsWindow != nullptr)
                {
                    safeThis->settingsWindow->getContent().setUpdateStatus(
                        safeThis->cachedUpdateStatusText,
                        true,
                        res.manifest.latestVersion);
                }
            }
            else if (res.ok)
            {
                safeThis->cachedAvailableUpdate = ApolloUpdates::UpdateManifest {};
                safeThis->hasAvailableUpdate = false;
                safeThis->cachedUpdateStatusText = "Apollo v"
                    + juce::String(ApolloUpdates::kCurrentAppVersion)
                    + " - Up to date";

                if (safeThis->settingsWindow != nullptr)
                    safeThis->settingsWindow->getContent().setUpdateStatus(safeThis->cachedUpdateStatusText, false);
            }
        });
    }).detach();
}

void PromptPanel::triggerSilentStartupLicenseVerify()
{
    if (!juce::JUCEApplicationBase::isStandaloneApp())
        return;

    if (appState.getLicenseState().licenseKey.isEmpty())
        return;

    bool expected = false;
    if (!licenseOpInFlight.compare_exchange_strong(expected, true))
        return;

    juce::Component::SafePointer<PromptPanel> safeThis(this);
    ApolloMonetization::LicenseManager mgrCopy = appState.getLicenseManager();

    std::thread([safeThis, mgrCopy = std::move(mgrCopy)]() mutable {
        const auto res = mgrCopy.verifyCachedLicense();
        if (juce::MessageManager::getInstanceWithoutCreating() == nullptr)
            return;

        juce::MessageManager::callAsync([safeThis, res]() {
            if (safeThis == nullptr)
                return;

            safeThis->licenseOpInFlight.store(false);
            safeThis->appState.setLicenseState(res.state);

            if (safeThis->settingsWindow != nullptr)
            {
                auto& dialogContent = safeThis->settingsWindow->getContent();
                dialogContent.setLicenseState(res.state);
                dialogContent.setCommercialPlanState(
                    safeThis->appState.getPlanTier(),
                    safeThis->appState.getSponsorFeedUrl(),
                    safeThis->appState.getEntitlementState().creditsBalanceMicroUsd);
            }
        });
    }).detach();
}

//==============================================================================
// Slice 5B: Durable Local Thread Store (~/.apollo/agent_threads.json),
// Accurate Duration Math, and Vocal Pocket / Bridge Helpers
//==============================================================================
juce::File PromptPanel::getDefaultThreadStoreFile()
{
    const auto& overrideFile = getStaticThreadStoreOverride();
    if (overrideFile.getFullPathName().isNotEmpty())
        return overrideFile;

    return juce::File::getSpecialLocation(juce::File::userHomeDirectory)
        .getChildFile(".apollo")
        .getChildFile("agent_threads.json");
}

void PromptPanel::setDefaultThreadStoreFileForTesting(const juce::File& file)
{
    getStaticThreadStoreOverride() = file;
}

void PromptPanel::setThreadStoreFileForTesting(const juce::File& file)
{
    threadStoreFile = file;
    threadsLoadedFromProjectFile = false;
    threadStoreDirty = false;

    if (file.existsAsFile() && loadThreadsFromDisk())
        return;

    // Fresh/missing store file: reset in-memory threads cleanly without touching disk yet
    auto root = appState.getProjectState().getAgentChatNode();
    root.removeAllChildren(nullptr);
    root.removeProperty(Project::IDs::activeThreadId, nullptr);
    activeThreadId.clear();
    reloadThreadsFromProjectState();
}

juce::var PromptPanel::buildAgentThreadsJsonVar() const
{
    Project::AgentThreadState ts(appState.getProjectState());
    const auto threads = ts.listThreads();
    const juce::String curActive = ts.getActiveThreadId().isNotEmpty()
        ? ts.getActiveThreadId()
        : activeThreadId;

    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("schema_version", SCHEMA_VERSION);
    root->setProperty("active_thread_id", curActive);
    root->setProperty("agency_mode", agencyModeToWireString(ts.getSavedAgencyMode()));
    root->setProperty("attach_session_context", ts.getAttachSessionContext());
    root->setProperty("duration_preset_id", getSelectedDurationPresetId());
    if (selectedDurationSeconds > 0.0)
        root->setProperty("duration_seconds", selectedDurationSeconds);
    root->setProperty("updated_at", juce::Time::getCurrentTime().toISO8601(true));

    auto chatNodeConst = appState.getProjectState().getState().getChildWithName(Project::IDs::AGENT_CHAT);

    juce::Array<juce::var> threadsArr;
    for (const auto& t : threads)
    {
        juce::DynamicObject::Ptr tObj = new juce::DynamicObject();
        tObj->setProperty("thread_id", t.threadId);
        tObj->setProperty("title", t.title);
        tObj->setProperty("provider_id", t.providerId);
        tObj->setProperty("agency_mode", agencyModeToWireString(t.agencyMode));
        tObj->setProperty("created_at", t.updatedAtIso);
        tObj->setProperty("updated_at", t.updatedAtIso);

        int savedPreset = 0;
        double savedDurSec = 0.0;
        if (chatNodeConst.isValid())
        {
            for (int c = 0; c < chatNodeConst.getNumChildren(); ++c)
            {
                auto child = chatNodeConst.getChild(c);
                if (child.hasType(Project::IDs::AGENT_THREAD)
                    && child.getProperty(Project::IDs::threadId).toString() == t.threadId)
                {
                    savedPreset = (int)child.getProperty(kDurationPresetIdProp, 0);
                    savedDurSec = (double)child.getProperty(kDurationSecondsProp, 0.0);
                    break;
                }
            }
        }
        if (savedPreset <= 0 && t.threadId == curActive)
        {
            savedPreset = getSelectedDurationPresetId();
            savedDurSec = selectedDurationSeconds;
        }
        if (savedPreset > 0)
            tObj->setProperty("duration_preset_id", savedPreset);
        if (savedDurSec > 0.0)
            tObj->setProperty("duration_seconds", savedDurSec);

        juce::Array<juce::var> msgsArr;
        const auto messages = ts.getMessages(t.threadId);
        for (const auto& m : messages)
        {
            juce::DynamicObject::Ptr mObj = new juce::DynamicObject();
            mObj->setProperty("message_id", m.messageId);
            mObj->setProperty("role", m.role);
            mObj->setProperty("header", m.header);
            mObj->setProperty("text", m.body);
            mObj->setProperty("body", m.body);
            const juce::String cleanPrompt = sanitizeSuggestedPrompt(m.suggestedPrompt);
            if (cleanPrompt.isNotEmpty())
                mObj->setProperty("suggested_prompt", cleanPrompt);
            if (m.providerId.isNotEmpty())
                mObj->setProperty("provider_id", m.providerId);
            if (m.timestampIso.isNotEmpty())
                mObj->setProperty("timestamp", m.timestampIso);
            if (m.totalTokens > 0 || m.inputTokens > 0 || m.outputTokens > 0)
            {
                mObj->setProperty("input_tokens", m.inputTokens);
                mObj->setProperty("output_tokens", m.outputTokens);
                mObj->setProperty("total_tokens", m.totalTokens);
                mObj->setProperty("tokens_estimated", m.tokensEstimated);
            }
            if (!m.toolActivities.empty())
            {
                juce::Array<juce::var> arr;
                for (const auto& item : m.toolActivities)
                    arr.add(item.toVar());
                mObj->setProperty("tool_activities", arr);
            }
            if (!m.actionCards.empty())
            {
                juce::Array<juce::var> arr;
                for (const auto& item : m.actionCards)
                    arr.add(item.toVar());
                mObj->setProperty("action_cards", arr);
            }
            if (!m.dawActions.empty())
            {
                juce::Array<juce::var> arr;
                for (const auto& item : m.dawActions)
                    arr.add(item.toVar());
                mObj->setProperty("daw_actions", arr);
            }
            msgsArr.add(juce::var(mObj.get()));
        }
        tObj->setProperty("messages", msgsArr);
        threadsArr.add(juce::var(tObj.get()));
    }

    root->setProperty("threads", threadsArr);
    return juce::var(root.get());
}

juce::String PromptPanel::saveAgentThreadsToJson() const
{
    return juce::JSON::toString(buildAgentThreadsJsonVar(), true);
}

bool PromptPanel::loadAgentThreadsFromVar(const juce::var& rootVar, bool persistToDisk)
{
    auto* rootObj = rootVar.getDynamicObject();
    if (rootObj == nullptr)
        return false;

    auto* threadsArr = rootObj->getProperty("threads").getArray();
    if (threadsArr == nullptr || threadsArr->isEmpty())
        return false;

    auto chatNode = appState.getProjectState().getAgentChatNode();
    chatNode.removeAllChildren(nullptr);

    const juce::String savedModeStr = rootObj->getProperty("agency_mode").toString();
    if (savedModeStr.isNotEmpty())
        chatNode.setProperty(Project::IDs::agencyMode, savedModeStr, nullptr);
    if (rootObj->hasProperty("attach_session_context"))
        chatNode.setProperty(Project::IDs::attachContext, (bool)rootObj->getProperty("attach_session_context"), nullptr);
    const int rootDurationPreset = (int)rootObj->getProperty("duration_preset_id");
    if (rootDurationPreset > 0)
        chatNode.setProperty(kDurationPresetIdProp, rootDurationPreset, nullptr);
    const double rootDurationSec = (double)rootObj->getProperty("duration_seconds");
    if (rootDurationSec > 0.0)
        chatNode.setProperty(kDurationSecondsProp, rootDurationSec, nullptr);

    juce::String firstThreadId;
    juce::String requestedActive = rootObj->getProperty("active_thread_id").toString();
    bool activeFound = false;
    int loadedCount = 0;

    for (const auto& tVar : *threadsArr)
    {
        auto* tObj = tVar.getDynamicObject();
        if (tObj == nullptr)
            continue;

        juce::String tid = tObj->getProperty("thread_id").toString().trim();
        if (tid.isEmpty())
            tid = "thread_" + juce::Uuid().toString().substring(0, 8);

        juce::String title = tObj->getProperty("title").toString();
        if (title.isEmpty())
            title = "Session Thread";
        juce::String prov = tObj->getProperty("provider_id").toString();
        if (prov.isEmpty())
            prov = "apollo_local";
        juce::String modeStr = tObj->getProperty("agency_mode").toString();
        if (modeStr.isEmpty())
            modeStr = savedModeStr.isNotEmpty() ? savedModeStr : juce::String("one_click");
        juce::String updatedAt = tObj->getProperty("updated_at").toString();
        if (updatedAt.isEmpty())
            updatedAt = tObj->getProperty("created_at").toString();
        if (updatedAt.isEmpty())
            updatedAt = juce::Time::getCurrentTime().toISO8601(true);

        juce::ValueTree threadNode(Project::IDs::AGENT_THREAD);
        threadNode.setProperty(Project::IDs::threadId, tid, nullptr);
        threadNode.setProperty(Project::IDs::title, title, nullptr);
        threadNode.setProperty(Project::IDs::providerId, prov, nullptr);
        threadNode.setProperty(Project::IDs::agencyMode, modeStr, nullptr);
        threadNode.setProperty(Project::IDs::updatedAt, updatedAt, nullptr);
        const int threadDurPreset = (int)tObj->getProperty("duration_preset_id");
        if (threadDurPreset > 0)
            threadNode.setProperty(kDurationPresetIdProp, threadDurPreset, nullptr);
        const double threadDurSec = (double)tObj->getProperty("duration_seconds");
        if (threadDurSec > 0.0)
            threadNode.setProperty(kDurationSecondsProp, threadDurSec, nullptr);

        if (auto* msgsArr = tObj->getProperty("messages").getArray())
        {
            for (const auto& mVar : *msgsArr)
            {
                auto* mObj = mVar.getDynamicObject();
                if (mObj == nullptr)
                    continue;

                juce::String mid = mObj->getProperty("message_id").toString();
                if (mid.isEmpty())
                    mid = juce::Uuid().toString();
                juce::String role = mObj->getProperty("role").toString();
                if (role.isEmpty())
                    role = "agent";
                juce::String header = mObj->getProperty("header").toString();
                juce::String body = mObj->getProperty("body").toString();
                if (body.isEmpty())
                    body = mObj->getProperty("text").toString();
                juce::String suggestedPrompt = sanitizeSuggestedPrompt(mObj->getProperty("suggested_prompt").toString());
                juce::String msgProv = mObj->getProperty("provider_id").toString();
                juce::String tsIso = mObj->getProperty("timestamp").toString();
                if (tsIso.isEmpty())
                    tsIso = updatedAt;

                juce::ValueTree msgNode(Project::IDs::AGENT_MESSAGE);
                msgNode.setProperty(Project::IDs::id, mid, nullptr);
                msgNode.setProperty(Project::IDs::role, role, nullptr);
                msgNode.setProperty(Project::IDs::title, header, nullptr);
                msgNode.setProperty(Project::IDs::body, body, nullptr);
                if (suggestedPrompt.isNotEmpty())
                    msgNode.setProperty(Project::IDs::suggestedPrompt, suggestedPrompt, nullptr);
                if (msgProv.isNotEmpty())
                    msgNode.setProperty(Project::IDs::providerId, msgProv, nullptr);
                msgNode.setProperty(Project::IDs::updatedAt, tsIso, nullptr);

                const int inTok = (int)mObj->getProperty("input_tokens");
                const int outTok = (int)mObj->getProperty("output_tokens");
                const int totTok = (int)mObj->getProperty("total_tokens");
                if (totTok > 0 || inTok > 0 || outTok > 0)
                {
                    msgNode.setProperty(Project::IDs::inputTokens, inTok, nullptr);
                    msgNode.setProperty(Project::IDs::outputTokens, outTok, nullptr);
                    msgNode.setProperty(Project::IDs::totalTokens, totTok, nullptr);
                    msgNode.setProperty(Project::IDs::tokensEstimated, (bool)mObj->getProperty("tokens_estimated"), nullptr);
                }

                if (auto toolsVar = mObj->getProperty("tool_activities"); toolsVar.isArray() && toolsVar.size() > 0)
                    msgNode.setProperty(Project::IDs::toolActivitiesJson, juce::JSON::toString(toolsVar, true), nullptr);
                if (auto cardsVar = mObj->getProperty("action_cards"); cardsVar.isArray() && cardsVar.size() > 0)
                    msgNode.setProperty(Project::IDs::actionCardsJson, juce::JSON::toString(cardsVar, true), nullptr);
                if (auto dawVar = mObj->getProperty("daw_actions"); dawVar.isArray() && dawVar.size() > 0)
                    msgNode.setProperty(Project::IDs::dawActionsJson, juce::JSON::toString(dawVar, true), nullptr);

                threadNode.addChild(msgNode, -1, nullptr);
            }
        }

        chatNode.addChild(threadNode, -1, nullptr);
        if (firstThreadId.isEmpty())
            firstThreadId = tid;
        if (requestedActive.isNotEmpty() && tid == requestedActive)
            activeFound = true;
        ++loadedCount;
    }

    if (loadedCount == 0)
        return false;

    const juce::String resolvedActive = activeFound ? requestedActive : firstThreadId;
    chatNode.setProperty(Project::IDs::activeThreadId, resolvedActive, nullptr);
    activeThreadId = resolvedActive;
    reloadThreadsFromProjectState();

    if (persistToDisk)
        persistThreadsAfterMutation();

    return true;
}

bool PromptPanel::loadAgentThreadsFromJson(const juce::String& jsonStr, bool persistToDisk)
{
    if (jsonStr.trim().isEmpty())
        return false;
    return loadAgentThreadsFromVar(juce::JSON::parse(jsonStr), persistToDisk);
}

bool PromptPanel::saveThreadsToDisk() const
{
    if (threadStoreFile.getFullPathName().isEmpty())
        return false;

    auto parentDir = threadStoreFile.getParentDirectory();
    if (!parentDir.exists())
        parentDir.createDirectory();

    const juce::String json = saveAgentThreadsToJson();
    auto tmpFile = threadStoreFile.getSiblingFile(
        threadStoreFile.getFileName() + ".tmp." + juce::Uuid().toString().substring(0, 8));

    if (!tmpFile.replaceWithText(json))
    {
        tmpFile.deleteFile();
        return false;
    }

    if (!tmpFile.moveFileTo(threadStoreFile))
    {
        tmpFile.deleteFile();
        return false;
    }

    return true;
}

bool PromptPanel::loadThreadsFromDisk()
{
    if (!threadStoreFile.existsAsFile())
        return false;
    const juce::String json = threadStoreFile.loadFileAsString();
    return loadAgentThreadsFromJson(json, false);
}

void PromptPanel::persistThreadsAfterMutation()
{
    threadsLoadedFromProjectFile = false;
    threadStoreDirty = true;
    saveThreadsToDisk();
}

bool PromptPanel::renameThread(const juce::String& threadId, const juce::String& newTitle)
{
    const juce::String cleanTitle = newTitle.trim();
    if (threadId.isEmpty() || cleanTitle.isEmpty())
        return false;

    auto chatNode = appState.getProjectState().getAgentChatNode();
    for (int i = 0; i < chatNode.getNumChildren(); ++i)
    {
        auto child = chatNode.getChild(i);
        if (child.hasType(Project::IDs::AGENT_THREAD)
            && child.getProperty(Project::IDs::threadId).toString() == threadId)
        {
            child.setProperty(Project::IDs::title, cleanTitle, nullptr);
            child.setProperty(Project::IDs::updatedAt, juce::Time::getCurrentTime().toISO8601(true), nullptr);
            persistThreadsAfterMutation();
            return true;
        }
    }
    return false;
}

int PromptPanel::computeBarsFromDuration(double seconds,
                                         double bpm,
                                         int timeSigNum,
                                         int timeSigDen,
                                         int phraseUnit,
                                         int minBars,
                                         int maxBars)
{
    const int lo = juce::jmax(1, minBars);
    const int hi = juce::jmax(lo, maxBars);
    if (seconds <= 0.0 || bpm <= 0.0 || timeSigNum <= 0 || timeSigDen <= 0)
        return juce::jlimit(lo, hi, 8);

    const int unit = juce::jmax(1, phraseUnit);
    const double beatsPerBar = (double)timeSigNum * (4.0 / (double)timeSigDen);
    const double barSec = beatsPerBar * (60.0 / bpm);
    if (barSec <= 0.0)
        return juce::jlimit(lo, hi, 8);

    const double rawBars = seconds / barSec;
    const int snapped = (int)std::floor(rawBars / (double)unit + 0.5) * unit;
    return juce::jlimit(lo, hi, snapped);
}

double PromptPanel::extractRequestedDurationSeconds(const juce::String& prompt)
{
    const std::string s = prompt.toLowerCase().toStdString();
    const size_t n = s.size();

    // 1. Check MM:SS patterns (e.g. "2:30", "1:45", "3:00")
    for (size_t i = 1; i + 2 < n; ++i)
    {
        if (s[i] != ':')
            continue;
        if ((i >= 1 && s[i - 1] == ':') || (i + 1 < n && s[i + 1] == ':'))
            continue;

        // Digits to the left of ':'
        size_t l = i;
        while (l > 0 && isAsciiDigit(s[l - 1]))
            --l;
        const size_t mmLen = i - l;
        if (mmLen < 1 || mmLen > 2)
            continue;
        if (l > 0 && (isAsciiAlnum(s[l - 1]) || s[l - 1] == ':' || s[l - 1] == '.'))
            continue;

        // Exactly 2 digits to the right of ':'
        size_t r = i + 1;
        while (r < n && isAsciiDigit(s[r]))
            ++r;
        const size_t ssLen = r - (i + 1);
        if (ssLen != 2)
            continue;
        if (r < n && (isAsciiAlnum(s[r]) || s[r] == ':'))
            continue;

        const int mm = std::stoi(s.substr(l, mmLen));
        const int ss = std::stoi(s.substr(i + 1, ssLen));
        if (mm >= 0 && mm <= 30 && ss >= 0 && ss < 60)
        {
            const int total = mm * 60 + ss;
            if (total > 0)
                return (double)total;
        }
    }

    // 2. Scan numeric duration expressions: "2 min", "3 minutes", "2.5 min", "3-minute", "4m", "90s", "180 seconds"
    for (size_t i = 0; i < n; )
    {
        if (!isAsciiDigit(s[i]))
        {
            ++i;
            continue;
        }
        if (i > 0 && (isAsciiAlnum(s[i - 1]) || s[i - 1] == '.' || s[i - 1] == '/' || s[i - 1] == ':'))
        {
            while (i < n && isAsciiDigit(s[i]))
                ++i;
            continue;
        }

        size_t numStart = i;
        while (i < n && isAsciiDigit(s[i]))
            ++i;
        if (i + 1 < n && s[i] == '.' && isAsciiDigit(s[i + 1]))
        {
            ++i;
            while (i < n && isAsciiDigit(s[i]))
                ++i;
        }
        const std::string numStr = s.substr(numStart, i - numStart);

        // Skip fraction denominators like 6/8 or 4/4
        if (i < n && s[i] == '/')
            continue;

        size_t sepStart = i;
        bool hasDash = false;
        while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '-'))
        {
            if (s[i] == '-')
                hasDash = true;
            ++i;
        }
        const bool hadSep = (i > sepStart);

        size_t unitStart = i;
        while (i < n && isAsciiAlpha(s[i]))
            ++i;
        if (i == unitStart)
            continue;

        const std::string unit = s.substr(unitStart, i - unitStart);
        double val = 0.0;
        try
        {
            val = std::stod(numStr);
        }
        catch (...)
        {
            continue;
        }

        if (unit == "min" || unit == "mins" || unit == "minute" || unit == "minutes")
        {
            if (val > 0.0 && val <= 30.0)
                return val * 60.0;
        }
        else if (unit == "m" && (!hadSep || hasDash))
        {
            if (val > 0.0 && val <= 30.0)
                return val * 60.0;
        }
        else if (unit == "sec" || unit == "secs" || unit == "second" || unit == "seconds")
        {
            if (val > 0.0 && val <= 1800.0)
                return val;
        }
        else if (unit == "s" && !hadSep)
        {
            const int intVal = (int)std::round(val);
            const bool isDrumMachine = (intVal == 303 || intVal == 606 || intVal == 707
                                        || intVal == 808 || intVal == 909);
            if (!isDrumMachine && val > 0.0 && val <= 600.0)
                return val;
        }
    }

    return 0.0;
}

int PromptPanel::extractRequestedBars(const juce::String& prompt)
{
    const std::string s = prompt.toLowerCase().toStdString();
    const size_t n = s.size();

    for (size_t i = 0; i < n; )
    {
        if (!isAsciiDigit(s[i]))
        {
            ++i;
            continue;
        }
        if (i > 0 && (isAsciiAlnum(s[i - 1]) || s[i - 1] == '.' || s[i - 1] == '/'))
        {
            while (i < n && isAsciiDigit(s[i]))
                ++i;
            continue;
        }

        size_t numStart = i;
        while (i < n && isAsciiDigit(s[i]))
            ++i;
        const std::string numStr = s.substr(numStart, i - numStart);

        while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '-'))
            ++i;

        size_t unitStart = i;
        while (i < n && isAsciiAlpha(s[i]))
            ++i;
        if (i == unitStart)
            continue;

        const std::string unit = s.substr(unitStart, i - unitStart);
        if (unit == "bar" || unit == "bars" || unit == "measure" || unit == "measures")
        {
            const int bars = std::stoi(numStr);
            if (bars >= 4 && bars <= 256)
                return bars;
        }
    }
    return 0;
}

int PromptPanel::extractPromptBpm(const juce::String& prompt, int fallbackBpm)
{
    const auto lowerPrompt = prompt.toLowerCase();
    int searchPos = 0;
    while (searchPos < lowerPrompt.length())
    {
        const int bpmIdx = lowerPrompt.indexOf(searchPos, "bpm");
        if (bpmIdx < 0)
            break;
        const bool afterOk = (bpmIdx + 3 >= lowerPrompt.length())
            || !juce::CharacterFunctions::isLetterOrDigit(lowerPrompt[bpmIdx + 3]);
        int endNum = bpmIdx - 1;
        while (endNum >= 0 && juce::CharacterFunctions::isWhitespace(lowerPrompt[endNum]))
            --endNum;
        int startNum = endNum;
        while (startNum >= 0 && juce::CharacterFunctions::isDigit(lowerPrompt[startNum]))
            --startNum;
        ++startNum;
        const bool beforeOk = (startNum <= 0)
            || !juce::CharacterFunctions::isLetterOrDigit(lowerPrompt[startNum - 1]);
        if (afterOk && beforeOk && startNum <= endNum)
        {
            const int parsedBpm = lowerPrompt.substring(startNum, endNum + 1).getIntValue();
            if (parsedBpm >= 40 && parsedBpm <= 240)
                return parsedBpm;
        }
        searchPos = bpmIdx + 3;
    }
    return (fallbackBpm >= 40 && fallbackBpm <= 240) ? fallbackBpm : 120;
}

std::pair<int, int> PromptPanel::extractPromptTimeSignature(const juce::String& prompt,
                                                            const juce::String& genre)
{
    const std::string s = prompt.toLowerCase().toStdString();
    const size_t n = s.size();
    for (size_t i = 1; i + 1 < n; ++i)
    {
        if (s[i] != '/')
            continue;
        size_t l = i;
        while (l > 0 && isAsciiDigit(s[l - 1]))
            --l;
        size_t r = i + 1;
        while (r < n && isAsciiDigit(s[r]))
            ++r;
        if (l == i || r == i + 1)
            continue;
        if (l > 0 && isAsciiAlnum(s[l - 1]))
            continue;
        if (r < n && isAsciiAlnum(s[r]))
            continue;
        const int num = std::stoi(s.substr(l, i - l));
        const int den = std::stoi(s.substr(i + 1, r - (i + 1)));
        if (num >= 2 && num <= 16 && (den == 2 || den == 4 || den == 8 || den == 16))
            return { num, den };
    }

    const juce::String combined = (prompt + " " + genre).toLowerCase();
    if (combined.contains("tezeta") || combined.contains("tizita")
        || combined.contains("eskista") || combined.contains("ethio")
        || combined.contains("bati") || combined.contains("ambassel")
        || combined.contains("anchihoye"))
    {
        return { 6, 8 };
    }

    return { 4, 4 };
}

double PromptPanel::getPresetDurationSeconds(int presetId) const
{
    switch (presetId)
    {
        case kDuration1MinId: return 60.0;
        case kDuration2MinId: return 120.0;
        case kDuration3MinId: return 180.0;
        case kDuration4MinId: return 240.0;
        default:              return 0.0;
    }
}

void PromptPanel::syncDurationControlsFromBars(int bars)
{
    const int clamped = juce::jlimit(4, 256, bars);
    durationSlider.setValue(clamped, juce::dontSendNotification);
    if (clamped == 8 || clamped == 16 || clamped == 32 || clamped == 64)
        barsPillCombo.setSelectedId(clamped, juce::dontSendNotification);
}

void PromptPanel::applySelectedDurationPreset(int presetId, bool persist)
{
    if (presetId <= 0)
        return;

    if (presetId == kDurationAutoId)
    {
        durationExplicitlySelected = false;
        selectedDurationSeconds = 0.0;
        if (persist)
            persistDurationPresetToActiveThread(presetId, 0.0);
        resized();
        return;
    }

    const double presetSec = getPresetDurationSeconds(presetId);
    if (presetSec > 0.0)
    {
        durationExplicitlySelected = true;
        selectedDurationSeconds = presetSec;
        const int bpm = appState.getBPM() > 0 ? appState.getBPM() : 120;
        const auto [num, den] = extractPromptTimeSignature(promptInput.getText(), appState.getGenre());
        const int computedBars = computeBarsFromDuration(presetSec, (double)bpm, num, den, 4);
        appState.setDurationBars(computedBars);
        durationSlider.setValue(computedBars, juce::dontSendNotification);
        if (persist)
            persistDurationPresetToActiveThread(presetId, presetSec);
        resized();
        return;
    }

    // Explicit bar preset (8, 16, 32, 64)
    durationExplicitlySelected = true;
    selectedDurationSeconds = 0.0;
    const int clamped = juce::jlimit(4, 256, presetId);
    appState.setDurationBars(clamped);
    durationSlider.setValue(clamped, juce::dontSendNotification);
    if (persist)
        persistDurationPresetToActiveThread(clamped, 0.0);
    resized();
}

void PromptPanel::setSelectedDurationPreset(int presetId, bool persist)
{
    if (presetId <= 0)
        return;
    if (barsPillCombo.indexOfItemId(presetId) >= 0)
        barsPillCombo.setSelectedId(presetId, juce::dontSendNotification);
    applySelectedDurationPreset(presetId, persist);
}

void PromptPanel::persistDurationPresetToActiveThread(int presetId, double durationSec)
{
    auto chatNode = appState.getProjectState().getAgentChatNode();
    chatNode.setProperty(kDurationPresetIdProp, presetId, nullptr);
    if (durationSec > 0.0)
        chatNode.setProperty(kDurationSecondsProp, durationSec, nullptr);
    else
        chatNode.removeProperty(kDurationSecondsProp, nullptr);

    if (activeThreadId.isNotEmpty())
    {
        for (int i = 0; i < chatNode.getNumChildren(); ++i)
        {
            auto child = chatNode.getChild(i);
            if (child.hasType(Project::IDs::AGENT_THREAD)
                && child.getProperty(Project::IDs::threadId).toString() == activeThreadId)
            {
                child.setProperty(kDurationPresetIdProp, presetId, nullptr);
                if (durationSec > 0.0)
                    child.setProperty(kDurationSecondsProp, durationSec, nullptr);
                else
                    child.removeProperty(kDurationSecondsProp, nullptr);
                break;
            }
        }
    }
    persistThreadsAfterMutation();
}

void PromptPanel::restoreDurationPresetForThread(const juce::String& threadId)
{
    int savedPreset = 0;
    auto chatNode = appState.getProjectState().getState().getChildWithName(Project::IDs::AGENT_CHAT);
    if (chatNode.isValid())
    {
        if (threadId.isNotEmpty())
        {
            for (int i = 0; i < chatNode.getNumChildren(); ++i)
            {
                auto child = chatNode.getChild(i);
                if (child.hasType(Project::IDs::AGENT_THREAD)
                    && child.getProperty(Project::IDs::threadId).toString() == threadId)
                {
                    savedPreset = (int)child.getProperty(kDurationPresetIdProp, 0);
                    break;
                }
            }
        }
        if (savedPreset <= 0)
            savedPreset = (int)chatNode.getProperty(kDurationPresetIdProp, 0);
    }

    if (savedPreset > 0)
        setSelectedDurationPreset(savedPreset, false);
}

int PromptPanel::getPersistedDurationPresetIdForActiveThread() const
{
    auto chatNode = appState.getProjectState().getState().getChildWithName(Project::IDs::AGENT_CHAT);
    if (chatNode.isValid())
    {
        if (activeThreadId.isNotEmpty())
        {
            for (int i = 0; i < chatNode.getNumChildren(); ++i)
            {
                auto child = chatNode.getChild(i);
                if (child.hasType(Project::IDs::AGENT_THREAD)
                    && child.getProperty(Project::IDs::threadId).toString() == activeThreadId)
                {
                    const int v = (int)child.getProperty(kDurationPresetIdProp, 0);
                    if (v > 0)
                        return v;
                    break;
                }
            }
        }
        const int fallback = (int)chatNode.getProperty(kDurationPresetIdProp, 0);
        if (fallback > 0)
            return fallback;
    }
    return getSelectedDurationPresetId();
}

void PromptPanel::selectDurationPresetForTesting(int presetId)
{
    setSelectedDurationPreset(presetId, true);
}

void PromptPanel::setActiveGenreAndBpmForPromptSynthesis(const juce::String& genreName,
                                                        const juce::String& activeMixLabel,
                                                        int bpm)
{
    activeSynthesisGenreName = genreName.trim();
    activeSynthesisMixLabel = activeMixLabel.trim();
    activeSynthesisBpm = (bpm >= 40 && bpm <= 240) ? bpm : 0;
}

juce::String PromptPanel::synthesizeDefaultPromptIfEmpty() const
{
    const juce::String existing = promptInput.getText().trim();
    if (existing.isNotEmpty())
        return existing;

    juce::String durationPrefix;
    if (durationExplicitlySelected && selectedDurationSeconds > 0.0)
    {
        const int mins = juce::jmax(1, (int)std::round(selectedDurationSeconds / 60.0));
        durationPrefix = juce::String(mins) + " minute";
    }
    else if (durationExplicitlySelected && appState.getDurationBars() > 0)
    {
        durationPrefix = juce::String(appState.getDurationBars()) + " bar";
    }

    juce::String genrePart;
    if (activeSynthesisMixLabel.isNotEmpty())
    {
        genrePart = activeSynthesisMixLabel;
    }
    else if (activeSynthesisGenreName.isNotEmpty() && !activeSynthesisGenreName.equalsIgnoreCase("auto"))
    {
        genrePart = activeSynthesisGenreName;
    }
    else
    {
        const juce::String stateGenre = appState.getGenre().trim();
        if (stateGenre.isNotEmpty() && !stateGenre.equalsIgnoreCase("auto"))
            genrePart = prettifyGenreSlug(stateGenre);
        else
            genrePart = "instrumental";
    }

    const int effBpm = (activeSynthesisBpm >= 40 && activeSynthesisBpm <= 240)
        ? activeSynthesisBpm
        : ((appState.getBPM() >= 40 && appState.getBPM() <= 240) ? appState.getBPM() : 110);

    juce::String synthesized;
    if (durationPrefix.isNotEmpty())
        synthesized << durationPrefix << " ";
    synthesized << genrePart << " track at " << juce::String(effBpm) << " BPM";
    if (vocalPocketEnabled)
        synthesized << " with vocal pocket";
    return synthesized;
}

std::vector<CritiqueSectionSpec> PromptPanel::getEffectiveCritiqueSections() const
{
    if (!critiqueSections.empty())
        return critiqueSections;

    const int totalBars = juce::jmax(8, appState.getDurationBars());
    std::vector<CritiqueSectionSpec> defaults;
    if (totalBars <= 16)
    {
        defaults.push_back({ "Intro", 1, 4, "intro" });
        defaults.push_back({ "Verse 1", 5, juce::jmin(totalBars, 8), "verse" });
        if (totalBars > 8)
            defaults.push_back({ "Chorus 1", 9, juce::jmin(totalBars, 12), "chorus" });
        if (totalBars > 12)
            defaults.push_back({ "Bridge", 13, juce::jmin(totalBars, 14), "bridge" });
        if (totalBars > 14)
            defaults.push_back({ "Outro", 15, totalBars, "outro" });
    }
    else if (totalBars <= 40)
    {
        defaults.push_back({ "Intro", 1, 4, "intro" });
        defaults.push_back({ "Verse 1", 5, 12, "verse" });
        defaults.push_back({ "Chorus 1", 13, 20, "chorus" });
        defaults.push_back({ "Bridge", 21, juce::jmin(totalBars, 28), "bridge" });
        if (totalBars > 28)
            defaults.push_back({ "Outro", 29, totalBars, "outro" });
    }
    else
    {
        defaults.push_back({ "Intro", 1, 4, "intro" });
        defaults.push_back({ "Verse 1", 5, 16, "verse" });
        defaults.push_back({ "Pre-Chorus", 17, 20, "pre_chorus" });
        defaults.push_back({ "Chorus 1", 21, 32, "chorus" });
        defaults.push_back({ "Bridge", 33, 40, "bridge" });
        defaults.push_back({ "Solo", 41, juce::jmin(totalBars, 48), "solo" });
        if (totalBars > 48)
            defaults.push_back({ "Outro", 49, totalBars, "outro" });
    }
    return defaults;
}

std::vector<CritiqueSectionSpec> PromptPanel::extractSectionsFromGenerationResult(
    const GenerationResult& result,
    int fallbackTotalBars)
{
    if (!result.sectionSpecs.empty())
        return result.sectionSpecs;

    int totalBars = juce::jlimit(4, 256, fallbackTotalBars > 0 ? fallbackTotalBars : 64);
    if (result.duration > 0.5f && result.bpm >= 30)
    {
        totalBars = juce::jlimit(4, 256,
                                 (int)std::round((double)result.duration / ((60.0 / (double)result.bpm) * 4.0)));
    }

    juce::StringArray names;
    if (!result.sections.isEmpty())
    {
        std::map<juce::String, int> seenCounts;
        for (const auto& rawName : result.sections)
        {
            auto trimmed = rawName.trim();
            if (trimmed.isEmpty())
                continue;
            const auto key = trimmed.toLowerCase();
            const int countSoFar = ++seenCounts[key];
            if (countSoFar > 1 && !trimmed.containsAnyOf("0123456789"))
                trimmed = trimmed + " " + juce::String(countSoFar);
            names.add(trimmed);
        }
    }

    if (names.isEmpty())
    {
        if (totalBars <= 16)
            names = { "Intro", "Verse 1", "Chorus 1", "Bridge", "Outro" };
        else if (totalBars < 48)
            names = { "Intro", "Verse 1", "Chorus 1", "Verse 2", "Bridge", "Chorus 2", "Outro" };
        else
            names = { "Intro", "Verse 1", "Pre-Chorus", "Chorus 1", "Verse 2", "Chorus 2", "Bridge", "Solo", "Final Chorus", "Outro" };
    }

    std::vector<CritiqueSectionSpec> out;
    const int count = juce::jmax(1, names.size());
    int barCursor = 1;
    for (int i = 0; i < count; ++i)
    {
        const int remainingBars = juce::jmax(1, totalBars - barCursor + 1);
        const int remainingSections = count - i;
        const int span = (i == count - 1)
            ? remainingBars
            : juce::jmax(1, remainingBars / remainingSections);

        CritiqueSectionSpec spec;
        spec.name = names[i].trim();
        if (spec.name.isEmpty())
            spec.name = "Section " + juce::String(i + 1);
        spec.sectionType = spec.name.toLowerCase().replaceCharacter(' ', '_');
        spec.startBar = barCursor;
        spec.endBar = juce::jmax(barCursor, barCursor + span - 1);
        out.push_back(spec);
        barCursor = spec.endBar + 1;
    }
    return out;
}

void PromptPanel::appendRegenerationNoticeCard(const juce::String& title,
                                               const juce::String& body,
                                               bool attachCritiqueControls)
{
    const juce::String cardTitle = title.trim().isNotEmpty() ? title.trim() : juce::String("Targeted Regeneration");
    const juce::String cardBody = body.trim();
    updateGenerationStatus(cardTitle, cardBody);

    if (viewMode == ViewMode::Chat)
    {
        addSystemCard(cardTitle, cardBody, {}, {}, attachCritiqueControls);
        if (attachCritiqueControls && !chatCards.isEmpty())
        {
            juce::Component::SafePointer<PromptPanel> safeThis(this);
            auto* card = chatCards.getLast();
            card->onLayoutChanged = [safeThis]() {
                if (safeThis != nullptr)
                    safeThis->layoutChatCards(false);
            };
            wireCritiqueControlsOnCard(card, appState.getGenre());
            layoutChatCards(true);
        }
    }
    repaint();
}

void PromptPanel::setNextCompletionCardOverride(const juce::String& header,
                                                const juce::String& body,
                                                bool showRevertRegenButton)
{
    pendingCompletionCardTitle = header.trim();
    pendingCompletionCardBody = body.trim();
    pendingCompletionCardShowRevert = showRevertRegenButton;
}

juce::String PromptPanel::stripMemoryDiagnostics(const juce::String& raw)
{
    if (raw.isEmpty())
        return {};

    juce::String cleaned = raw;
    const juce::String marker = "[memory:";

    for (;;)
    {
        const int startIdx = cleaned.toLowerCase().indexOf(marker);
        if (startIdx < 0)
            break;

        const int closeIdx = cleaned.indexOfChar(startIdx + marker.length(), ']');
        const int removeEnd = (closeIdx >= 0) ? (closeIdx + 1) : cleaned.length();

        juce::String before = cleaned.substring(0, startIdx);
        juce::String after = cleaned.substring(removeEnd);

        // Trim horizontal spaces before a standalone line-level [Memory: ...] block
        juce::String beforeNoHoriz = before;
        while (beforeNoHoriz.endsWithChar(' ') || beforeNoHoriz.endsWithChar('\t'))
            beforeNoHoriz = beforeNoHoriz.dropLastCharacters(1);
        const bool startsOwnLine = beforeNoHoriz.isEmpty()
            || beforeNoHoriz.endsWithChar('\n')
            || beforeNoHoriz.endsWith("\r\n");

        if (startsOwnLine)
        {
            before = beforeNoHoriz;
            if (after.startsWith("\r\n"))
                after = after.substring(2);
            else if (after.startsWithChar('\n'))
                after = after.substring(1);
            else if (after.trim().isEmpty())
                before = before.trimEnd();
        }
        else if (before.endsWithChar(' ') && after.startsWithChar(' '))
        {
            after = after.substring(1);
        }

        cleaned = before + after;
    }

    while (cleaned.contains("\r\n\r\n\r\n"))
        cleaned = cleaned.replace("\r\n\r\n\r\n", "\r\n\r\n");
    while (cleaned.contains("\n\n\n"))
        cleaned = cleaned.replace("\n\n\n", "\n\n");

    return cleaned.trim();
}

juce::String PromptPanel::stripMemoryDiagnosticsForTest(const juce::String& raw)
{
    return stripMemoryDiagnostics(raw);
}

bool PromptPanel::extractStemProposal(const juce::String& reply,
                                      juce::String& outStemPrompt,
                                      juce::String& outMode)
{
    outStemPrompt.clear();
    outMode.clear();

    const auto parsed = parseStemProposalDetails(reply, true);
    if (!parsed.found)
        return false;

    outStemPrompt = parsed.stemPrompt;
    outMode = parsed.hasExplicitMode ? parsed.conditioningMode : juce::String("prompt_only");
    return true;
}

bool PromptPanel::extractStemProposalForTest(const juce::String& reply,
                                             juce::String& outStemPrompt,
                                             juce::String& outMode)
{
    return extractStemProposal(reply, outStemPrompt, outMode);
}

void PromptPanel::simulateStemRefineReplyForTest(const StemRefineContext& ctx, const juce::String& reply)
{
    AgentChatReply syntheticReply;
    syntheticReply.requestId = "stem_refine_test_" + juce::String(juce::Time::currentTimeMillis());
    syntheticReply.threadId = activeThreadId.isNotEmpty() ? activeThreadId : juce::String("default");
    syntheticReply.providerId = getSelectedProviderId();
    syntheticReply.providerName = "Apollo Agent";
    syntheticReply.agencyMode = agencyMode;
    syntheticReply.replyText = reply;

    pendingStemRefineContexts[syntheticReply.requestId.toStdString()] = ctx;
    activeStemRefineCtx = ctx;
    hasActiveStemRefineCtx = true;

    applyAgentReplyOnMessageThread(syntheticReply);
}

juce::String PromptPanel::sanitizeSuggestedPrompt(const juce::String& raw)
{
    return stripMemoryDiagnostics(raw);
}

juce::String PromptPanel::sanitizeSuggestedPromptForTest(const juce::String& raw)
{
    return sanitizeSuggestedPrompt(raw);
}

PromptPanel::ChatCardLayoutAudit PromptPanel::auditCardLayoutForTest(const juce::String& body,
                                                                     const juce::String& suggestedPrompt,
                                                                     int cardWidth,
                                                                     bool withRevertButton)
{
    const int safeW = juce::jmax(144, cardWidth);
    const juce::String cleanPrompt = sanitizeSuggestedPrompt(suggestedPrompt);
    ChatMessageCard card(ChatMessageCard::Role::Agent,
                         "Apollo Agent",
                         body,
                         cleanPrompt,
                         cleanPrompt.isNotEmpty() ? "Generate This" : juce::String(),
                         cleanPrompt.isNotEmpty() ? "Edit Prompt" : juce::String());
    if (withRevertButton)
        card.enableRevertRegenerationButton({});

    const int prefH = card.getPreferredHeight(safeW);
    card.setBounds(0, 0, safeW, prefH);
    card.resized();

    const auto geom = card.computeLayoutGeometry(safeW);
    ChatCardLayoutAudit audit;
    audit.bodyBottom = geom.bodyBottom;
    audit.promptBoxTop = geom.promptBoxTop;
    audit.promptBoxBottom = geom.promptBoxBottom;
    audit.totalHeight = prefH;
    audit.hasRevertButton = card.hasRevertButton();
    return audit;
}

void PromptPanel::setSongSectionsForCritique(const std::vector<CritiqueSectionSpec>& sections)
{
    critiqueSections = sections;
    const auto effective = getEffectiveCritiqueSections();
    for (auto* card : chatCards)
    {
        if (card != nullptr && card->isCritiqueEnabled())
            card->setCritiqueSections(effective);
    }
    layoutChatCards(false);
}

juce::StringArray PromptPanel::extractTrackRolesFromTrackNames(const juce::StringArray& trackNames)
{
    auto canonicalizeRoleToken = [](const juce::String& raw) -> juce::String {
        const auto token = raw.trim().toLowerCase();
        if (token.isEmpty())
            return {};
        if (token == "drums" || token == "drum" || token == "percussion" || token == "perc")
            return "Drums";
        if (token == "bass")
            return "Bass";
        if (token == "keys" || token == "key" || token == "harmony" || token == "chords")
            return "Keys";
        if (token == "lead" || token == "melody")
            return "Lead";
        if (token == "pad" || token == "pads")
            return "Pad";
        if (token == "strings" || token == "string")
            return "Strings";
        if (token == "brass" || token == "horns")
            return "Brass";
        if (token == "guitar" || token == "gtr")
            return "Guitar";
        if (token == "vocals" || token == "vocal" || token == "vox" || token == "voice")
            return "Vocals";
        return raw.trim().substring(0, 1).toUpperCase() + raw.trim().substring(1).toLowerCase();
    };

    auto inferRoleFromTrackName = [&canonicalizeRoleToken](const juce::String& rawName) -> juce::String {
        const auto trimmed = rawName.trim();
        const auto lower = trimmed.toLowerCase();
        if (lower.isEmpty() || lower == "master" || lower == "conductor" || lower == "tempo")
            return {};
        if (lower.startsWith("track ") || lower.startsWith("audio "))
        {
            const auto suffix = lower.fromFirstOccurrenceOf(" ", false, false).trim();
            if (suffix.containsOnly("0123456789"))
                return {};
        }

        // 1. Explicit parenthesized role tag: e.g. "Brass Stabs (Pad)", "Clavinet (Keys)"
        const int openParen = trimmed.lastIndexOfChar('(');
        const int closeParen = trimmed.lastIndexOfChar(')');
        if (openParen >= 0 && closeParen > openParen + 1)
        {
            const auto tag = trimmed.substring(openParen + 1, closeParen).trim();
            if (tag.isNotEmpty())
                return canonicalizeRoleToken(tag);
        }

        // 2. Explicit "Role: instrument" prefix: e.g. "Pad: brass_stabs", "Lead: whine_lead"
        const int colonPos = trimmed.indexOfChar(':');
        if (colonPos > 0 && colonPos <= 16)
        {
            const auto prefix = trimmed.substring(0, colonPos).trim().toLowerCase();
            if (prefix == "drums" || prefix == "drum" || prefix == "percussion"
                || prefix == "bass" || prefix == "keys" || prefix == "key"
                || prefix == "harmony" || prefix == "chords"
                || prefix == "lead" || prefix == "melody"
                || prefix == "pad" || prefix == "pads"
                || prefix == "strings" || prefix == "string"
                || prefix == "brass" || prefix == "horns"
                || prefix == "guitar" || prefix == "gtr"
                || prefix == "vocals" || prefix == "vocal" || prefix == "vox")
            {
                return canonicalizeRoleToken(prefix);
            }
        }

        // 3. Infer canonical role from bare track name
        if (lower.contains("drum") || lower.contains("kit") || lower.contains("perc")
            || lower.contains("kick") || lower.contains("snare") || lower.contains("hat"))
            return "Drums";
        if (lower.contains("bass") || lower.contains("808") || lower.contains("sub"))
            return "Bass";
        if (lower.contains("pad"))
            return "Pad";
        if (lower.contains("string") || lower.contains("violin") || lower.contains("cello") || lower.contains("viola"))
            return "Strings";
        if (lower.contains("brass") || lower.contains("horn") || lower.contains("trumpet") || lower.contains("trombone"))
            return "Brass";
        if (lower.contains("key") || lower.contains("piano") || lower.contains("rhodes")
            || lower.contains("wurl") || lower.contains("organ") || lower.contains("clav")
            || lower.contains("chord") || lower.contains("harm") || lower.contains("rhythm"))
            return "Keys";
        if (lower.contains("vocal") || lower.contains("vox") || lower.contains("voice")
            || lower.contains("choir") || lower.contains("sing"))
            return "Vocals";
        if (lower.contains("lead") || lower.contains("melod") || lower.contains("solo")
            || lower.contains("flute") || lower.contains("sax") || lower.contains("whistle")
            || lower.contains("whine"))
            return "Lead";
        if (lower.contains("guitar") || lower.contains("gtr"))
            return "Guitar";
        if (lower.contains("synth"))
            return "Lead";
        return {};
    };

    juce::StringArray discovered;
    auto addUnique = [&discovered](const juce::String& role) {
        if (role.isEmpty())
            return;
        for (const auto& existing : discovered)
            if (existing.equalsIgnoreCase(role))
                return;
        discovered.add(role);
    };

    for (const auto& name : trackNames)
        addUnique(inferRoleFromTrackName(name));

    // Order standard roles consistently while preserving any extra custom roles
    const juce::StringArray preferredOrder {
        "Drums", "Bass", "Keys", "Lead", "Pad", "Strings", "Brass", "Guitar", "Vocals"
    };
    juce::StringArray ordered;
    for (const auto& stdRole : preferredOrder)
    {
        for (const auto& found : discovered)
        {
            if (found.equalsIgnoreCase(stdRole))
            {
                ordered.add(stdRole);
                break;
            }
        }
    }
    for (const auto& found : discovered)
    {
        bool already = false;
        for (const auto& item : ordered)
        {
            if (item.equalsIgnoreCase(found))
            {
                already = true;
                break;
            }
        }
        if (!already)
            ordered.add(found);
    }
    return ordered;
}

juce::StringArray PromptPanel::getEffectiveCritiqueTrackRoles() const
{
    if (!critiqueTrackRoles.isEmpty())
        return critiqueTrackRoles;
    return juce::StringArray { "Drums", "Bass", "Keys", "Lead" };
}

void PromptPanel::setSongTracksForCritique(const juce::StringArray& trackRoles)
{
    critiqueTrackRoles.clear();
    for (const auto& r : trackRoles)
    {
        const auto trimmed = r.trim();
        if (trimmed.isEmpty())
            continue;
        bool exists = false;
        for (const auto& existing : critiqueTrackRoles)
        {
            if (existing.equalsIgnoreCase(trimmed))
            {
                exists = true;
                break;
            }
        }
        if (!exists)
            critiqueTrackRoles.add(trimmed);
    }

    const auto effective = getEffectiveCritiqueTrackRoles();
    for (auto* card : chatCards)
    {
        if (card != nullptr && card->isCritiqueEnabled())
            card->setCritiqueTrackRoles(effective);
    }
    layoutChatCards(false);
}

void PromptPanel::syncSongTracksForCritiqueFromProjectState()
{
    juce::StringArray trackNames;
    auto mixerNode = appState.getProjectState().getMixerNode();
    if (mixerNode.isValid())
    {
        for (const auto& child : mixerNode)
        {
            if (child.hasType(Project::IDs::TRACK))
            {
                const auto name = child.getProperty(Project::IDs::name).toString().trim();
                if (name.isNotEmpty())
                    trackNames.add(name);
            }
        }
    }
    setSongTracksForCritique(extractTrackRolesFromTrackNames(trackNames));
}

ProducerFeedbackPayload PromptPanel::buildCritiquePayload(int binaryLabel,
                                                          const juce::String& opinionMarkdown,
                                                          const juce::StringArray& sectionNames,
                                                          const std::vector<std::pair<int, int>>& barRanges,
                                                          const juce::StringArray& trackRoles) const
{
    ProducerFeedbackPayload fb;
    fb.sessionId = activeThreadId.isNotEmpty() ? activeThreadId : juce::String("default");
    fb.genreId = appState.getGenre().trim().isNotEmpty() ? appState.getGenre().trim() : juce::String("unknown");
    fb.signalType = (binaryLabel < 0) ? juce::String("undone") : juce::String("kept");
    fb.binaryLabel = (binaryLabel == 1 || binaryLabel == -1) ? binaryLabel : 0;
    fb.providerTag = getSelectedProviderId();
    fb.opinionMarkdown = opinionMarkdown.trim().substring(0, 2000);
    fb.highlightedSections = sectionNames;
    fb.highlightedBarRanges = barRanges;
    fb.highlightedTracks = trackRoles;
    return fb;
}

void PromptPanel::wireCritiqueControlsOnCard(ChatMessageCard* card, const juce::String& genreId)
{
    if (card == nullptr)
        return;

    card->enableCritiqueControls(getEffectiveCritiqueSections(), getEffectiveCritiqueTrackRoles());

    juce::Component::SafePointer<PromptPanel> safeThis(this);
    juce::Component::SafePointer<ChatMessageCard> safeCard(card);
    const juce::String cardGenre = genreId.trim();

    card->onLayoutChanged = [safeThis, safeCard]()
    {
        if (safeThis != nullptr)
        {
            auto* ensureCard = (safeCard != nullptr && safeCard->isCritiqueExpanded())
                ? safeCard.getComponent()
                : nullptr;
            safeThis->layoutChatCards(false, ensureCard);
        }
    };

    card->onHighlightSelectionChanged = [safeThis](const juce::StringArray& secNames,
                                                   const std::vector<std::pair<int, int>>& barRanges,
                                                   const juce::StringArray& tracks)
    {
        if (safeThis != nullptr && safeThis->onHighlightedSectionsChanged)
            safeThis->onHighlightedSectionsChanged(secNames, barRanges, tracks);
    };

    card->onQuickFeedback = [safeThis, safeCard, cardGenre](int binaryLabel)
    {
        if (safeThis == nullptr)
            return;
        auto fb = safeThis->buildCritiquePayload(binaryLabel, {}, {}, {}, {});
        if (cardGenre.isNotEmpty())
            fb.genreId = cardGenre;
        fb.dwellSeconds = (safeCard != nullptr) ? safeCard->getDwellSeconds() : 0.0;

        if (safeThis->onSaveProducerCritique)
            safeThis->onSaveProducerCritique(fb);
        else
            safeThis->rsiBridgeClient.recordRsiFeedback(fb);

        safeThis->listeners.call(&PromptPanel::Listener::agentRsiFeedbackEmitted, fb);
        safeThis->updateGenerationStatus("Saved", binaryLabel > 0 ? "Liked preference saved" : "Disliked preference saved");
    };

    card->onSaveCritique = [safeThis, safeCard, cardGenre](int binaryLabel,
                                                           const juce::String& opinion,
                                                           const juce::StringArray& secNames,
                                                           const std::vector<std::pair<int, int>>& barRanges,
                                                           const juce::StringArray& tracks)
    {
        if (safeThis == nullptr)
            return;
        auto fb = safeThis->buildCritiquePayload(binaryLabel, opinion, secNames, barRanges, tracks);
        if (cardGenre.isNotEmpty())
            fb.genreId = cardGenre;
        fb.dwellSeconds = (safeCard != nullptr) ? safeCard->getDwellSeconds() : 0.0;

        if (safeThis->onSaveProducerCritique)
            safeThis->onSaveProducerCritique(fb);
        else
            safeThis->rsiBridgeClient.recordRsiFeedback(fb);

        safeThis->listeners.call(&PromptPanel::Listener::agentRsiFeedbackEmitted, fb);
        safeThis->updateGenerationStatus("Saved", "Critique preference saved");
    };

    card->onRepairHighlighted = [safeThis, safeCard, cardGenre](int binaryLabel,
                                                                const juce::String& opinion,
                                                                const juce::StringArray& secNames,
                                                                const std::vector<std::pair<int, int>>& barRanges,
                                                                const juce::StringArray& tracks)
    {
        if (safeThis == nullptr)
            return;
        const int effectiveLabel = (binaryLabel == 1 || binaryLabel == -1) ? binaryLabel : -1;
        auto fb = safeThis->buildCritiquePayload(effectiveLabel, opinion, secNames, barRanges, tracks);
        if (cardGenre.isNotEmpty())
            fb.genreId = cardGenre;
        fb.signalType = "regenerated";
        fb.dwellSeconds = (safeCard != nullptr) ? safeCard->getDwellSeconds() : 0.0;

        if (safeThis->onRepairHighlightedRequested)
            safeThis->onRepairHighlightedRequested(fb);
        else
            safeThis->rsiBridgeClient.repairHighlightedSections(fb);

        safeThis->listeners.call(&PromptPanel::Listener::agentRsiFeedbackEmitted, fb);
        safeThis->updateGenerationStatus("Repairing", "Repairing highlighted sections...");
    };
}

juce::String PromptPanel::sanitizeSingleLineStatus(const juce::String& raw, int maxChars)
{
    juce::String cleaned = raw.replaceCharacters("\r\n\t", "   ");
    juce::String collapsed;
    bool prevSpace = false;
    for (int i = 0; i < cleaned.length(); ++i)
    {
        const auto ch = cleaned[i];
        if (ch == ' ')
        {
            if (!prevSpace && collapsed.isNotEmpty())
                collapsed << ' ';
            prevSpace = true;
        }
        else
        {
            collapsed << ch;
            prevSpace = false;
        }
    }
    collapsed = collapsed.trim();
    const int limit = juce::jmax(8, maxChars);
    if (collapsed.length() > limit)
        collapsed = collapsed.substring(0, limit - 3).trimEnd() + "...";
    return collapsed;
}

PromptPanel::ResolvedDuration PromptPanel::resolveDurationForPrompt(const juce::String& prompt) const
{
    ResolvedDuration res;
    const int fallbackBpm = appState.getBPM() > 0 ? appState.getBPM() : 120;
    const int effectiveBpm = extractPromptBpm(prompt, fallbackBpm);
    const auto [meterNum, meterDen] = extractPromptTimeSignature(prompt, appState.getGenre());

    // 1. Explicit minute preset selected in dropdown
    if (durationExplicitlySelected && selectedDurationSeconds > 0.0)
    {
        res.durationSeconds = selectedDurationSeconds;
        res.bars = computeBarsFromDuration(selectedDurationSeconds, (double)effectiveBpm, meterNum, meterDen, 4);
        res.explicitDuration = true;
        return res;
    }

    // 2. Auto (Prompt) or untouched default: honor prompt duration / explicit prompt bars first
    if (!durationExplicitlySelected)
    {
        const double promptSec = extractRequestedDurationSeconds(prompt);
        if (promptSec > 0.0)
        {
            res.durationSeconds = promptSec;
            res.bars = computeBarsFromDuration(promptSec, (double)effectiveBpm, meterNum, meterDen, 4);
            res.explicitDuration = true;
            return res;
        }

        const int promptBars = extractRequestedBars(prompt);
        if (promptBars > 0)
        {
            res.durationSeconds = 0.0;
            res.bars = juce::jlimit(4, 256, promptBars);
            res.explicitDuration = true;
            return res;
        }

        res.durationSeconds = 0.0;
        res.bars = juce::jlimit(4, 256, appState.getDurationBars());
        res.explicitDuration = false;
        return res;
    }

    // 3. Explicit bar preset / slider selected by user
    res.durationSeconds = 0.0;
    res.bars = juce::jlimit(4, 256, appState.getDurationBars());
    res.explicitDuration = true;
    return res;
}

void PromptPanel::setVocalPocketEnabled(bool enabled)
{
    if (vocalPocketEnabled == enabled)
        return;
    vocalPocketEnabled = enabled;
    updateContextChipAppearance();
}

juce::var PromptPanel::buildGenerationOptionsVar() const
{
    juce::DynamicObject::Ptr opts = new juce::DynamicObject();
    if (lastResolvedDurationSeconds > 0.0)
        opts->setProperty("duration_seconds", lastResolvedDurationSeconds);
    opts->setProperty("explicit_duration", lastExplicitDuration);
    opts->setProperty("vocal_pocket", vocalPocketEnabled);
    opts->setProperty("planner_provider", getSelectedPlannerProviderId());
    opts->setProperty("planner_provider_label", getSelectedPlannerProviderDisplayName());
    return juce::var(opts.get());
}

void PromptPanel::triggerOrchestrateVocalOverdub()
{
    if (onOrchestrateVocalOverdubRequested)
        onOrchestrateVocalOverdubRequested();
}

void PromptPanel::showStatusNotice(const juce::String& status, const juce::String& detail)
{
    updateGenerationStatus(status, detail);
}

juce::var PromptPanel::requestComposeGenreMix(const GenreMixRecipeSpec& recipe,
                                              AgentBridgeClient::ResponseCallback onResponse)
{
    return rsiBridgeClient.composeGenreMix(recipe, std::move(onResponse));
}

juce::var PromptPanel::requestOrchestrateVocalOverdub(const VocalOverdubRequestSpec& request,
                                                      AgentBridgeClient::ResponseCallback onResponse)
{
    return rsiBridgeClient.orchestrateVocalOverdub(request, std::move(onResponse));
}

juce::var PromptPanel::syncThreadsToBridge(const juce::String& storagePath,
                                           AgentBridgeClient::ResponseCallback onResponse)
{
    return rsiBridgeClient.saveThreadsToBridge(buildAgentThreadsJsonVar(), storagePath, std::move(onResponse));
}

juce::var PromptPanel::syncThreadsFromBridge(const juce::String& storagePath,
                                             AgentBridgeClient::ResponseCallback onResponse)
{
    juce::Component::SafePointer<PromptPanel> safeThis(this);
    return rsiBridgeClient.loadThreadsFromBridge(storagePath, [safeThis, cb = std::move(onResponse)](const AgentBridgeClient::RpcResponse& resp) {
        if (safeThis != nullptr && resp.ok && resp.result.isObject())
            safeThis->loadAgentThreadsFromVar(resp.result, false);
        if (cb)
            cb(resp);
    });
}

//==============================================================================
void PromptPanel::reloadThreadsFromProjectState()
{
    cancelActiveStreamIfNeeded();
    Project::AgentThreadState ts(appState.getProjectState());
    activeThreadId = ts.ensureDefaultThread();
    setAgencyMode(ts.getSavedAgencyMode(), false);
    setSessionContextAttached(ts.getAttachSessionContext(), false);
    for (const auto& t : ts.listThreads())
    {
        if (t.threadId == activeThreadId)
        {
            if (t.providerId.isNotEmpty())
                selectProviderById(t.providerId);
            break;
        }
    }
    renderPersistedThread(activeThreadId);
    restoreDurationPresetForThread(activeThreadId);
    updateContextChipAppearance();
}

void PromptPanel::renderPersistedThread(const juce::String& threadId)
{
    chatCards.clear();
    lastActivePrompt.clear();
    pendingStemRefineContexts.clear();
    recentStemProposalClickMs.clear();
    hasActiveStemRefineCtx = false;
    isAgentStreaming = false;
    activeStreamRequestId.clear();
    askAgentButton.setButtonText("Ask Agent");

    Project::AgentThreadState ts(appState.getProjectState());
    auto messages = ts.getMessages(threadId);
    if (messages.empty())
    {
        addWelcomeCard();
        layoutChatCards(false);
        return;
    }

    for (const auto& m : messages)
    {
        if (m.role == "user")
        {
            addUserCard(m.body, false);
        }
        else if (m.role == "system")
        {
            addSystemCard(m.header.isNotEmpty() ? m.header : "Apollo", m.body,
                          sanitizeSuggestedPrompt(m.suggestedPrompt), {}, false);
        }
        else
        {
            // Reconstruct persisted action cards (generate params + Set BPM tertiary action)
            juce::String resolvedPrompt = sanitizeSuggestedPrompt(m.suggestedPrompt);
            juce::String negCopy;
            juce::String genreCopy;
            int genBpmCopy = 0;
            int barsCopy = 0;
            int cardBpm = 0;
            juce::String bpmActionLabel;

            for (const auto& ac : m.actionCards)
            {
                if (ac.actionType == "generate" || ac.actionType == "regenerate")
                {
                    if (resolvedPrompt.isEmpty() && ac.prompt.isNotEmpty())
                        resolvedPrompt = sanitizeSuggestedPrompt(ac.prompt);
                    if (negCopy.isEmpty() && ac.negativePrompt.isNotEmpty())
                        negCopy = ac.negativePrompt;
                    if (genreCopy.isEmpty() && ac.genre.isNotEmpty())
                        genreCopy = ac.genre;
                    if (genBpmCopy <= 0 && ac.bpm >= 40 && ac.bpm <= 240)
                        genBpmCopy = ac.bpm;
                    if (barsCopy <= 0 && ac.bars >= 4 && ac.bars <= 256)
                        barsCopy = ac.bars;
                }
                else if (ac.actionType == "set_bpm" && ac.bpm >= 40 && ac.bpm <= 240)
                {
                    cardBpm = ac.bpm;
                    bpmActionLabel = ac.label.isNotEmpty()
                        ? ac.label
                        : ("Set " + juce::String(cardBpm) + " BPM");
                    if (genreCopy.isEmpty() && ac.genre.isNotEmpty())
                        genreCopy = ac.genre;
                }
            }
            if (bpmActionLabel.isEmpty() && genBpmCopy >= 40 && genBpmCopy <= 240)
            {
                cardBpm = genBpmCopy;
                bpmActionLabel = "Set " + juce::String(cardBpm) + " BPM";
            }
            if (genBpmCopy <= 0 && cardBpm >= 40 && cardBpm <= 240)
                genBpmCopy = cardBpm;

            const bool hasPrompt = resolvedPrompt.isNotEmpty();
            const bool hasDawActions = !m.dawActions.empty();
            const int dawCount = (int)m.dawActions.size();
            if (hasPrompt)
                lastActivePrompt = resolvedPrompt;

            juce::String primaryLbl;
            juce::String secondaryLbl;
            juce::String tertiaryLbl;
            const juce::String genActionLbl = (agencyMode == AgencyMode::Ask) ? "Confirm & Generate" : "Generate This";

            if (hasDawActions)
            {
                if (agencyMode == AgencyMode::Ask)
                {
                    primaryLbl = "Confirm & Apply (" + juce::String(dawCount) + ")";
                    secondaryLbl = hasPrompt ? genActionLbl : juce::String();
                }
                else
                {
                    primaryLbl = "Apply " + juce::String(dawCount)
                        + (dawCount == 1 ? " DAW Action" : " DAW Actions");
                    secondaryLbl = "Undo";
                    tertiaryLbl = hasPrompt ? genActionLbl : juce::String();
                }
            }
            else
            {
                primaryLbl = hasPrompt ? genActionLbl : juce::String();
                secondaryLbl = hasPrompt ? "Edit Prompt" : juce::String();
                tertiaryLbl = bpmActionLabel;
            }

            auto* card = chatCards.add(new ChatMessageCard(
                ChatMessageCard::Role::Agent,
                m.header.isNotEmpty() ? m.header : "Apollo Agent",
                m.body,
                resolvedPrompt,
                primaryLbl,
                secondaryLbl));
            if (tertiaryLbl.isNotEmpty())
                card->setButtons(primaryLbl, secondaryLbl, tertiaryLbl);

            card->setToolActivities(m.toolActivities);
            if (m.totalTokens > 0)
            {
                TokenUsageInfo u;
                u.inputTokens = m.inputTokens;
                u.outputTokens = m.outputTokens;
                u.totalTokens = m.totalTokens;
                u.estimated = m.tokensEstimated;
                card->setUsageInfo(u);
            }
            card->onLayoutChanged = [this]() { layoutChatCards(false); };

            juce::Component::SafePointer<PromptPanel> safeThis(this);
            juce::Component::SafePointer<ChatMessageCard> safePersistedCard(card);
            const juce::String promptCopy = resolvedPrompt;
            const juce::String persistedGenre = genreCopy.isNotEmpty() ? genreCopy : appState.getGenre();
            const juce::String persistedProvider = m.providerId;
            auto makePersistedFeedback = [safeThis, safePersistedCard, persistedGenre, persistedProvider](
                const juce::String& signalType, int binaryLabel)
            {
                if (safeThis == nullptr)
                    return;
                const double dwell = (safePersistedCard != nullptr) ? safePersistedCard->getDwellSeconds() : 0.0;
                safeThis->emitActionCardFeedback(signalType, binaryLabel, persistedGenre, persistedProvider, -1.0, dwell);
            };
            auto makePersistedGenCb = [safeThis, promptCopy, negCopy, genBpmCopy, barsCopy, genreCopy, makePersistedFeedback]() {
                if (safeThis == nullptr)
                    return;
                makePersistedFeedback("kept", 1);
                if (negCopy.isNotEmpty())
                    safeThis->negativePromptInput.setText(negCopy, false);
                if (barsCopy >= 4 && barsCopy <= 256)
                {
                    safeThis->appState.setDurationBars(barsCopy);
                    safeThis->syncDurationControlsFromBars(barsCopy);
                }
                if ((genBpmCopy >= 40 && genBpmCopy <= 240) || genreCopy.isNotEmpty())
                    safeThis->listeners.call(&PromptPanel::Listener::agentApplyParametersRequested, genBpmCopy, genreCopy, true);
                safeThis->triggerGenerate(promptCopy);
            };

            if (hasDawActions)
            {
                const auto dawActionsCopy = m.dawActions;
                if (agencyMode == AgencyMode::Ask)
                {
                    juce::Component::SafePointer<ChatMessageCard> safeCard(card);
                    card->onPrimaryAction = [safeThis, safeCard, dawActionsCopy, dawCount, hasPrompt, genActionLbl, makePersistedGenCb, makePersistedFeedback]() {
                        if (safeThis == nullptr)
                            return;
                        makePersistedFeedback("kept", 1);
                        safeThis->listeners.call(&PromptPanel::Listener::agentApplyDawActionsRequested,
                                                 dawActionsCopy,
                                                 juce::String("Apollo Agent DAW Actions"));
                        if (safeCard != nullptr)
                        {
                            safeCard->setButtons("Applied (" + juce::String(dawCount) + ")",
                                                 "Undo",
                                                 hasPrompt ? genActionLbl : juce::String());
                            safeCard->onSecondaryAction = [safeThis, makePersistedFeedback]() {
                                if (safeThis != nullptr)
                                {
                                    makePersistedFeedback("undone", -1);
                                    safeThis->listeners.call(&PromptPanel::Listener::agentUndoRequested);
                                }
                            };
                            if (hasPrompt)
                                safeCard->onTertiaryAction = makePersistedGenCb;
                        }
                    };
                    if (hasPrompt)
                        card->onSecondaryAction = makePersistedGenCb;
                }
                else
                {
                    card->onPrimaryAction = [safeThis, dawActionsCopy, makePersistedFeedback]() {
                        if (safeThis != nullptr)
                        {
                            makePersistedFeedback("kept", 1);
                            safeThis->listeners.call(&PromptPanel::Listener::agentApplyDawActionsRequested,
                                                     dawActionsCopy,
                                                     juce::String("Apollo Agent DAW Actions"));
                        }
                    };
                    card->onSecondaryAction = [safeThis, makePersistedFeedback]() {
                        if (safeThis != nullptr)
                        {
                            makePersistedFeedback("undone", -1);
                            safeThis->listeners.call(&PromptPanel::Listener::agentUndoRequested);
                        }
                    };
                    if (hasPrompt)
                        card->onTertiaryAction = makePersistedGenCb;
                }
            }
            else
            {
                if (hasPrompt)
                {
                    card->onPrimaryAction = makePersistedGenCb;
                    card->onSecondaryAction = [safeThis, promptCopy]() {
                        if (safeThis != nullptr)
                        {
                            safeThis->promptInput.setText(promptCopy, false);
                            safeThis->promptInput.grabKeyboardFocus();
                        }
                    };
                }
                if (bpmActionLabel.isNotEmpty() && cardBpm >= 40)
                {
                    card->onTertiaryAction = [safeThis, cardBpm, genreCopy, makePersistedFeedback]() {
                        if (safeThis != nullptr)
                        {
                            makePersistedFeedback("kept", 1);
                            safeThis->listeners.call(&PromptPanel::Listener::agentApplyParametersRequested, cardBpm, genreCopy, true);
                        }
                    };
                }
            }
            chatContainer.addAndMakeVisible(card);
        }
    }

    layoutChatCards(true);
}

void PromptPanel::switchToThread(const juce::String& threadId)
{
    if (threadId.isEmpty() || threadId == activeThreadId)
        return;
    cancelActiveStreamIfNeeded();
    activeThreadId = threadId;
    Project::AgentThreadState ts(appState.getProjectState());
    ts.setActiveThreadId(threadId);

    for (const auto& t : ts.listThreads())
    {
        if (t.threadId == threadId)
        {
            if (t.providerId.isNotEmpty())
                selectProviderById(t.providerId);
            setAgencyMode(t.agencyMode, false);
            break;
        }
    }

    renderPersistedThread(threadId);
    restoreDurationPresetForThread(threadId);
    updateContextChipAppearance();
    persistThreadsAfterMutation();
}

juce::String PromptPanel::createOrReuseNewThread()
{
    Project::AgentThreadState ts(appState.getProjectState());
    const juce::String tid = ts.createOrReuseEmptyThread("New Thread", getSelectedProviderId(), agencyMode);
    if (tid != activeThreadId)
    {
        switchToThread(tid);
    }
    else
    {
        renderPersistedThread(tid);
        updateContextChipAppearance();
        persistThreadsAfterMutation();
    }
    return tid;
}

bool PromptPanel::deleteCurrentThread()
{
    Project::AgentThreadState ts(appState.getProjectState());
    if (!ts.deleteThread(activeThreadId))
        return false;

    cancelActiveStreamIfNeeded();
    const juce::String nextId = ts.ensureDefaultThread();
    activeThreadId.clear();
    switchToThread(nextId);
    return true;
}

void PromptPanel::showThreadsPopup()
{
    Project::AgentThreadState ts(appState.getProjectState());
    auto threads = ts.listThreads();

    juce::PopupMenu menu;
    menu.addItem(1, "+ New Thread");
    menu.addItem(2, "Clear Current Thread");
    menu.addItem(3, "Delete Current Thread", threads.size() > 1, false);
    menu.addSeparator();
    menu.addItem(4, "Vocal Pocket Mode", true, vocalPocketEnabled);
    menu.addItem(5, "Orchestrate Vocal Overdub");
    menu.addSeparator();
    menu.addSectionHeader("Saved Threads");

    for (int i = 0; i < (int)threads.size(); ++i)
    {
        const auto& t = threads[(size_t)i];
        juce::String label = t.title + " (" + juce::String(t.messageCount) + ")";
        menu.addItem(100 + i, label, true, t.threadId == activeThreadId);
    }

    juce::Component::SafePointer<PromptPanel> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&threadsButton),
        [safeThis, threads](int result) {
            if (safeThis == nullptr || result <= 0)
                return;
            if (result == 1)
            {
                safeThis->createOrReuseNewThread();
            }
            else if (result == 2)
            {
                safeThis->clearChatThread();
            }
            else if (result == 3)
            {
                safeThis->deleteCurrentThread();
            }
            else if (result == 4)
            {
                safeThis->setVocalPocketEnabled(!safeThis->isVocalPocketEnabled());
            }
            else if (result == 5)
            {
                safeThis->triggerOrchestrateVocalOverdub();
            }
            else if (result >= 100)
            {
                const int idx = result - 100;
                if (idx >= 0 && idx < (int)threads.size())
                    safeThis->switchToThread(threads[(size_t)idx].threadId);
            }
        });
}

//==============================================================================
void PromptPanel::triggerGenerate(const juce::String& promptOverride)
{
    if (isGenerating)
        return;

    juce::String mainPrompt = promptOverride.trim().isNotEmpty()
        ? promptOverride.trim()
        : promptInput.getText().trim();

    if (mainPrompt.isEmpty())
        mainPrompt = synthesizeDefaultPromptIfEmpty();
    if (mainPrompt.isEmpty())
        return;

    if (promptOverride.trim().isNotEmpty() && viewMode != ViewMode::Chat)
        promptInput.setText(mainPrompt, false);

    // Slice 5B Finding #2: resolve accurate BPM/meter-matched duration before dispatching generate
    const auto resolvedDuration = resolveDurationForPrompt(mainPrompt);
    lastResolvedDurationSeconds = resolvedDuration.durationSeconds;
    lastExplicitDuration = resolvedDuration.explicitDuration;
    appState.setDurationBars(resolvedDuration.bars);
    durationSlider.setValue(resolvedDuration.bars, juce::dontSendNotification);

    lastActivePrompt = mainPrompt;
    juce::String finalPrompt = mainPrompt;
    const juce::String negative = negativePromptInput.getText().trim();
    if (negative.isNotEmpty())
        finalPrompt += " negative prompt: " + negative;

    historyManager.addPrompt(mainPrompt, "", appState.getBPM(), appState.getKey());
    appState.setPrompt(finalPrompt);

    if (viewMode == ViewMode::Chat)
    {
        promptInput.clear();
        addUserCard("Generate: " + mainPrompt, true);
    }

    const auto options = buildGenerationOptionsVar();
    if (onGenerateRequested)
        onGenerateRequested(finalPrompt, options);
    listeners.call(&PromptPanel::Listener::generateRequested, finalPrompt);
}

void PromptPanel::triggerAskAgent()
{
    const juce::String message = promptInput.getText().trim();
    if (message.isEmpty())
        return;

    hasActiveStemRefineCtx = false;

    if (isAgentStreaming && activeStreamRequestId.isNotEmpty())
        stopActiveAgentStream();

    addUserCard(message, true);
    promptInput.clear();

    Project::AgentThreadState ts(appState.getProjectState());
    if (activeThreadId.isEmpty())
        activeThreadId = ts.ensureDefaultThread();
    ts.updateThreadMetadata(activeThreadId, getSelectedProviderId(), agencyMode);
    persistThreadsAfterMutation();

    const auto resolvedDuration = resolveDurationForPrompt(message);
    lastResolvedDurationSeconds = resolvedDuration.durationSeconds;
    lastExplicitDuration = resolvedDuration.explicitDuration;

    AgentChatRequest req;
    req.generateRequestId();
    req.threadId = activeThreadId;
    req.projectId = appState.getCurrentProjectFile().getFileNameWithoutExtension();
    req.providerId = getSelectedProviderId();
    req.agencyMode = agencyMode;
    req.mode = lastActivePrompt.isNotEmpty() ? "refine" : "chat";
    req.message = message;
    req.activePrompt = lastActivePrompt;
    req.negativePrompt = negativePromptInput.getText().trim();
    req.bpm = appState.getBPM();
    req.key = appState.getKey();
    req.genre = appState.getGenre();
    req.bars = resolvedDuration.bars;
    req.durationSeconds = resolvedDuration.durationSeconds;
    req.explicitDuration = resolvedDuration.explicitDuration;
    req.vocalPocket = vocalPocketEnabled;
    req.numTakes = appState.getNumTakes();
    req.stream = true;
    req.sessionContext = buildCurrentContextSnapshot();
    req.history = ts.buildRecentHistoryVar(activeThreadId, 10);

    if (!isConnected)
    {
        AgentChatReply offlineReply;
        offlineReply.requestId = req.requestId;
        offlineReply.threadId = req.threadId;
        offlineReply.providerId = req.providerId;
        offlineReply.providerName = "Apollo Local (Offline)";
        offlineReply.agencyMode = agencyMode;
        offlineReply.replyText = "Backend is currently offline. Prepared your prompt draft below - start or reconnect the server, then click Generate This.";
        offlineReply.suggestedPrompt = sanitizeSuggestedPrompt(lastActivePrompt.isNotEmpty()
            ? (lastActivePrompt + ", " + message)
            : message);
        offlineReply.suggestedAction = "generate";
        appendAgentReply(offlineReply);
        return;
    }

    // Create live streaming placeholder card immediately for zero-latency feedback
    activeStreamRequestId = req.requestId;
    isAgentStreaming = true;
    updateAskButtonStreamingStyle();

    const juce::String providerDisplay = resolveProviderDisplayName(req.providerId);
    auto* streamCard = chatCards.add(new ChatMessageCard(
        ChatMessageCard::Role::Agent,
        providerDisplay.isNotEmpty() ? providerDisplay : "Apollo Agent",
        "Connecting to " + (providerDisplay.isNotEmpty() ? providerDisplay : juce::String("Apollo Agent")) + "...",
        {}, {}, {},
        req.requestId));
    streamCard->onLayoutChanged = [this]() { layoutChatCards(false); };
    chatContainer.addAndMakeVisible(streamCard);
    layoutChatCards(true);

    listeners.call(&PromptPanel::Listener::agentChatRequested, req);
}

juce::String PromptPanel::buildAgenticStemRefinePromptForTest(const StemRefineContext& ctx)
{
    StemRefineContext resolvedCtx = ctx;
    const juce::String normCtxMode = normalizeStemConditioningMode(resolvedCtx.conditioningMode);
    resolvedCtx.conditioningMode = normCtxMode.isNotEmpty() ? normCtxMode : juce::String("prompt_only");

    if (resolvedCtx.startBar < 1)
        resolvedCtx.startBar = 1;
    if (resolvedCtx.durationBars < 1)
        resolvedCtx.durationBars = 16;

    const int startBar = resolvedCtx.startBar;
    const int durBars = resolvedCtx.durationBars;
    const int endBar = startBar + durBars - 1;

    const juce::String stemLabel = resolvedCtx.trackName.trim().isNotEmpty()
        ? resolvedCtx.trackName.trim()
        : (resolvedCtx.role.trim().isNotEmpty()
            ? ("Neural " + resolvedCtx.role.trim())
            : juce::String("Neural Stem"));
    const juce::String directionText = resolvedCtx.userDirection.trim().isNotEmpty()
        ? resolvedCtx.userDirection.trim()
        : juce::String("Brainstorm a musical stem fitting this arrangement");

    juce::String structuredPrompt;
    structuredPrompt << "[STEM REFINE REQUEST]\n";
    if (resolvedCtx.songGenre.trim().isNotEmpty())
        structuredPrompt << "Genre: " << resolvedCtx.songGenre.trim() << "\n";
    if (resolvedCtx.songBpm > 0)
        structuredPrompt << "Tempo: " << juce::String(resolvedCtx.songBpm) << " BPM\n";
    const juce::String keyAndMode = (resolvedCtx.songKey.trim() + " " + resolvedCtx.songMode.trim()).trim();
    if (keyAndMode.isNotEmpty())
        structuredPrompt << "Key/Mode: " << keyAndMode << "\n";
    if (resolvedCtx.songPrompt.trim().isNotEmpty())
        structuredPrompt << "Song Prompt: " << resolvedCtx.songPrompt.trim() << "\n";
    if (resolvedCtx.songSectionsSummary.trim().isNotEmpty())
        structuredPrompt << "Section Map: " << resolvedCtx.songSectionsSummary.trim() << "\n";
    if (resolvedCtx.activeTracksSummary.trim().isNotEmpty())
        structuredPrompt << "Active Tracks: " << resolvedCtx.activeTracksSummary.trim() << "\n";

    structuredPrompt << "Target Stem: " << stemLabel;
    if (resolvedCtx.role.trim().isNotEmpty())
        structuredPrompt << " (Role: " << resolvedCtx.role.trim() << ")";
    structuredPrompt << "\n";
    structuredPrompt << "Bar Range: Bars " << juce::String(startBar) << "-" << juce::String(endBar)
                     << " (" << juce::String(durBars) << " bars)\n";
    structuredPrompt << "Current Conditioning Mode: " << resolvedCtx.conditioningMode << "\n";
    if (resolvedCtx.approxLufs > -119.0f || resolvedCtx.peakDbfs > -119.0f)
    {
        structuredPrompt << "Stem Loudness: "
                         << juce::String(resolvedCtx.approxLufs, 1) << " LUFS, Peak "
                         << juce::String(resolvedCtx.peakDbfs, 1) << " dBFS\n";
    }
    structuredPrompt << "Producer Direction: " << directionText << "\n\n";
    structuredPrompt << "ACE-Step Acoustic Tag Discipline (STRICT):\n";
    structuredPrompt << "- For brass, leads, guitars, and melodic solos, AVOID pad-triggering words: "
                        "\"swells\", \"breathing\", \"warm pad\", \"atmospheric\", \"ambient wash\", \"heavy reverb\".\n";
    structuredPrompt << "- Use dry, concrete, rhythmic studio instrument phrasing with clear articulations and rests "
                        "(e.g., \"solo jazz trumpet and trombone, crisp brass stabs, syncopated horn riff, dry close-mic studio recording\").\n";
    structuredPrompt << "- Default STEM_MODE: prompt_only for melodic solo roles "
                        "(brass, lead, solo, strings, woodwinds, guitar, synth_lead) unless the user explicitly requests "
                        "drums+bass pocket lock (drums_bass_only).\n\n";
    structuredPrompt << "Reason briefly through the song structure, genre, tempo, key, and stem role, "
                        "explain why your proposed stem fits musically without clashing with the active tracks, "
                        "and end your response with these exact two lines:\n";
    structuredPrompt << "STEM_PROMPT: <single clean ACE-Step stem prompt describing ONLY the target instrument, dry studio phrasing, register, articulations, rests, and musical fit>\n";
    structuredPrompt << "STEM_MODE: <prompt_only or drums_bass_only>";
    return structuredPrompt;
}

void PromptPanel::triggerAgenticStemRefine(const StemRefineContext& ctx)
{
    if (collapsed)
        setCollapsed(false);
    if (viewMode != ViewMode::Chat)
        setViewMode(ViewMode::Chat);

    StemRefineContext resolvedCtx = ctx;
    if (resolvedCtx.userDirection.trim().isEmpty())
    {
        const juce::String composerDir = promptInput.getText().trim();
        if (composerDir.isNotEmpty())
        {
            resolvedCtx.userDirection = composerDir;
            promptInput.clear();
        }
    }

    if (resolvedCtx.songBpm <= 0)
        resolvedCtx.songBpm = appState.getBPM();
    if (resolvedCtx.songKey.trim().isEmpty())
        resolvedCtx.songKey = appState.getKey();
    if (resolvedCtx.songGenre.trim().isEmpty())
        resolvedCtx.songGenre = appState.getGenre();
    if (resolvedCtx.songPrompt.trim().isEmpty() && lastActivePrompt.isNotEmpty())
        resolvedCtx.songPrompt = lastActivePrompt;

    const juce::String normCtxMode = normalizeStemConditioningMode(resolvedCtx.conditioningMode);
    resolvedCtx.conditioningMode = normCtxMode.isNotEmpty() ? normCtxMode : juce::String("prompt_only");

    if (resolvedCtx.startBar < 1)
        resolvedCtx.startBar = 1;
    if (resolvedCtx.durationBars < 1)
        resolvedCtx.durationBars = 16;

    if (isAgentStreaming && activeStreamRequestId.isNotEmpty())
        stopActiveAgentStream();

    const int startBar = resolvedCtx.startBar;
    const int durBars = resolvedCtx.durationBars;
    const int endBar = startBar + durBars - 1;

    const juce::String stemLabel = resolvedCtx.trackName.trim().isNotEmpty()
        ? resolvedCtx.trackName.trim()
        : (resolvedCtx.role.trim().isNotEmpty()
            ? ("Neural " + resolvedCtx.role.trim())
            : juce::String("Neural Stem"));
    const juce::String directionText = resolvedCtx.userDirection.trim().isNotEmpty()
        ? resolvedCtx.userDirection.trim()
        : juce::String("Brainstorm a musical stem fitting this arrangement");

    const juce::String userBubble = "Refine " + stemLabel
        + " (Bars " + juce::String(startBar) + "-" + juce::String(endBar) + "): "
        + directionText;
    addUserCard(userBubble, true);

    Project::AgentThreadState ts(appState.getProjectState());
    if (activeThreadId.isEmpty())
        activeThreadId = ts.ensureDefaultThread();
    ts.updateThreadMetadata(activeThreadId, getSelectedProviderId(), agencyMode);
    persistThreadsAfterMutation();

    const juce::String keyAndMode = (resolvedCtx.songKey.trim() + " " + resolvedCtx.songMode.trim()).trim();
    const juce::String structuredPrompt = buildAgenticStemRefinePromptForTest(resolvedCtx);

    AgentChatRequest req;
    req.generateRequestId();
    req.threadId = activeThreadId;
    req.projectId = appState.getCurrentProjectFile().getFileNameWithoutExtension();
    req.providerId = getSelectedProviderId();
    req.agencyMode = agencyMode;
    req.mode = "refine";
    req.message = structuredPrompt;
    req.activePrompt = resolvedCtx.songPrompt.trim().isNotEmpty() ? resolvedCtx.songPrompt.trim() : lastActivePrompt;
    req.negativePrompt = negativePromptInput.getText().trim();
    req.bpm = resolvedCtx.songBpm > 0 ? resolvedCtx.songBpm : appState.getBPM();
    req.key = resolvedCtx.songKey.trim().isNotEmpty() ? resolvedCtx.songKey.trim() : appState.getKey();
    req.genre = resolvedCtx.songGenre.trim().isNotEmpty() ? resolvedCtx.songGenre.trim() : appState.getGenre();
    req.bars = durBars;
    req.durationSeconds = (req.bpm > 0) ? ((double)durBars * 4.0 * 60.0 / (double)req.bpm) : 0.0;
    req.explicitDuration = true;
    req.vocalPocket = vocalPocketEnabled;
    req.numTakes = appState.getNumTakes();
    req.stream = true;
    req.sessionContext = buildCurrentContextSnapshot();
    req.history = ts.buildRecentHistoryVar(activeThreadId, 10);

    if (pendingStemRefineContexts.size() > 32)
        pendingStemRefineContexts.clear();
    pendingStemRefineContexts[req.requestId.toStdString()] = resolvedCtx;
    activeStemRefineCtx = resolvedCtx;
    hasActiveStemRefineCtx = true;

    if (!isConnected)
    {
        juce::String draftPrompt;
        const juce::String rolePart = resolvedCtx.role.trim().isNotEmpty() ? resolvedCtx.role.trim() : stemLabel;
        draftPrompt << "Expressive " << rolePart << " stem";
        if (keyAndMode.isNotEmpty())
            draftPrompt << " in " << keyAndMode;
        if (resolvedCtx.songBpm > 0)
            draftPrompt << " at " << juce::String(resolvedCtx.songBpm) << " BPM";
        if (resolvedCtx.songGenre.trim().isNotEmpty())
            draftPrompt << ", fitting " << resolvedCtx.songGenre.trim() << " arrangement";
        if (resolvedCtx.userDirection.trim().isNotEmpty())
            draftPrompt << ", " << resolvedCtx.userDirection.trim();

        AgentChatReply offlineReply;
        offlineReply.requestId = req.requestId;
        offlineReply.threadId = req.threadId;
        offlineReply.providerId = req.providerId;
        offlineReply.providerName = "Apollo Local (Offline)";
        offlineReply.agencyMode = agencyMode;
        offlineReply.replyText = "Backend is currently offline. Prepared a targeted stem draft for "
            + stemLabel + " (Bars " + juce::String(startBar) + "-" + juce::String(endBar) + ").\n"
            + "STEM_PROMPT: " + draftPrompt + "\n"
            + "STEM_MODE: " + resolvedCtx.conditioningMode;
        offlineReply.suggestedPrompt = draftPrompt;
        offlineReply.suggestedAction = "generate";
        appendAgentReply(offlineReply);
        return;
    }

    activeStreamRequestId = req.requestId;
    isAgentStreaming = true;
    updateAskButtonStreamingStyle();

    const juce::String providerDisplay = resolveProviderDisplayName(req.providerId);
    auto* streamCard = chatCards.add(new ChatMessageCard(
        ChatMessageCard::Role::Agent,
        providerDisplay.isNotEmpty() ? providerDisplay : "Apollo Agent",
        "Brainstorming " + stemLabel + " with "
            + (providerDisplay.isNotEmpty() ? providerDisplay : juce::String("Apollo Agent")) + "...",
        {}, {}, {},
        req.requestId));
    streamCard->onLayoutChanged = [this]() { layoutChatCards(false); };
    chatContainer.addAndMakeVisible(streamCard);
    layoutChatCards(true);

    listeners.call(&PromptPanel::Listener::agentChatRequested, req);
}

void PromptPanel::addUserCard(const juce::String& text, bool persistToProject)
{
    auto* card = chatCards.add(new ChatMessageCard(ChatMessageCard::Role::User, "You", text));
    chatContainer.addAndMakeVisible(card);
    layoutChatCards(true);

    if (persistToProject)
    {
        Project::AgentThreadState ts(appState.getProjectState());
        if (activeThreadId.isEmpty())
            activeThreadId = ts.ensureDefaultThread();
        Project::PersistedAgentMessage msg;
        msg.role = "user";
        msg.header = "You";
        msg.body = text;
        msg.providerId = getSelectedProviderId();
        ts.appendMessage(activeThreadId, msg);
        persistThreadsAfterMutation();
    }
}

void PromptPanel::addSystemCard(const juce::String& title, const juce::String& body,
                                const juce::String& actionPrompt, const juce::String& actionLabel,
                                bool persistToProject)
{
    const juce::String cleanActionPrompt = sanitizeSuggestedPrompt(actionPrompt);
    auto* card = chatCards.add(new ChatMessageCard(
        ChatMessageCard::Role::System,
        title,
        body,
        cleanActionPrompt,
        actionLabel.isNotEmpty() ? actionLabel : (cleanActionPrompt.isNotEmpty() ? "New Variation" : ""),
        cleanActionPrompt.isNotEmpty() ? "Use in Composer" : ""));

    if (cleanActionPrompt.isNotEmpty())
    {
        card->onPrimaryAction = [this, cleanActionPrompt]() { triggerGenerate(cleanActionPrompt); };
        card->onSecondaryAction = [this, cleanActionPrompt]() {
            promptInput.setText(cleanActionPrompt, false);
            promptInput.grabKeyboardFocus();
        };
    }

    chatContainer.addAndMakeVisible(card);
    layoutChatCards(true);

    if (persistToProject)
    {
        Project::AgentThreadState ts(appState.getProjectState());
        if (activeThreadId.isEmpty())
            activeThreadId = ts.ensureDefaultThread();
        Project::PersistedAgentMessage msg;
        msg.role = "system";
        msg.header = title;
        msg.body = body;
        msg.suggestedPrompt = cleanActionPrompt;
        ts.appendMessage(activeThreadId, msg);
        persistThreadsAfterMutation();
    }
}

void PromptPanel::addWelcomeCard()
{
    auto* card = chatCards.add(new ChatMessageCard(
        ChatMessageCard::Role::Welcome,
        "Apollo Producer Agent",
        "Ask for ideas, refine tracks, or drop reference audio."));

    struct Starter { const char* label; const char* prompt; };
    const Starter starters[] = {
        { "Ethiopian Jazz (104 BPM)", "ethiopian tezeta jazz groove with krar, washint flute, masenqo, and warm upright bass at 104 bpm" },
        { "West Coast G-Funk (92 BPM)", "laid back west coast g-funk beat at 92 bpm with moog sine lead, rhodes chords, and deep synth bass" },
        { "Dark Atmospheric Trap (140 BPM)", "dark atmospheric trap beat at 140 bpm with 808 glides, crisp hats, and eerie bell melody" }
    };

    for (const auto& s : starters)
    {
        juce::String promptStr(s.prompt);
        card->addStarterChip(s.label, [this, promptStr]() {
            promptInput.setText(promptStr, false);
            lastActivePrompt = promptStr;
            triggerGenerate(promptStr);
        });
    }

    chatContainer.addAndMakeVisible(card);
    layoutChatCards(false);
}

void PromptPanel::updateAskButtonStreamingStyle()
{
    askAgentButton.setButtonText(isAgentStreaming ? "Stop" : "Ask Agent");
    askAgentButton.setColour(juce::TextButton::buttonColourId,
                             isAgentStreaming ? AppColours::error.withAlpha(0.78f) : AppColours::surfaceAlt);
    askAgentButton.setEnabled(!isGenerating);
    askAgentButton.repaint();
}

void PromptPanel::clearChatThread()
{
    cancelActiveStreamIfNeeded();

    Project::AgentThreadState ts(appState.getProjectState());
    if (activeThreadId.isNotEmpty())
        ts.clearThread(activeThreadId);
    persistThreadsAfterMutation();
    chatCards.clear();
    lastActivePrompt.clear();
    pendingStemRefineContexts.clear();
    recentStemProposalClickMs.clear();
    hasActiveStemRefineCtx = false;
    isAgentStreaming = false;
    activeStreamRequestId.clear();
    updateAskButtonStreamingStyle();
    addWelcomeCard();
    layoutChatCards(false);
}

void PromptPanel::cancelActiveStreamIfNeeded()
{
    if (!isAgentStreaming || activeStreamRequestId.isEmpty())
        return;
    const auto cancelledReqId = activeStreamRequestId;
    pendingStemRefineContexts.erase(cancelledReqId.toStdString());
    recordCancelledStreamRequest(cancelledReqId);
    listeners.call(&PromptPanel::Listener::agentCancelRequested, cancelledReqId);
    isAgentStreaming = false;
    activeStreamRequestId.clear();
    updateAskButtonStreamingStyle();
}

void PromptPanel::recordCancelledStreamRequest(const juce::String& requestId)
{
    if (requestId.isEmpty())
        return;
    cancelledStreamRequestIds.removeString(requestId);
    cancelledStreamRequestIds.add(requestId);
    while (cancelledStreamRequestIds.size() > kMaxCancelledStreamIds)
        cancelledStreamRequestIds.remove(0);
}

bool PromptPanel::isStreamRequestCancelled(const juce::String& requestId) const
{
    return requestId.isNotEmpty() && cancelledStreamRequestIds.contains(requestId);
}

bool PromptPanel::stopActiveAgentStream()
{
    if (!isAgentStreaming || activeStreamRequestId.isEmpty())
        return false;

    const auto cancelledReqId = activeStreamRequestId;
    pendingStemRefineContexts.erase(cancelledReqId.toStdString());
    recordCancelledStreamRequest(cancelledReqId);
    listeners.call(&PromptPanel::Listener::agentCancelRequested, cancelledReqId);

    if (auto* card = findStreamingCard(cancelledReqId))
    {
        const auto partial = card->getBodyText();
        const bool isPlaceholder = card->isAwaitingFirstDelta()
            || partial == "Thinking..."
            || partial.startsWith("Connecting to ");
        card->finalizeContent({}, isPlaceholder ? "Turn cancelled. [Cancelled]" : (partial + "\n[Cancelled]"), {}, {}, {});
    }

    isAgentStreaming = false;
    activeStreamRequestId.clear();
    updateAskButtonStreamingStyle();
    layoutChatCards(false);
    return true;
}

PromptPanel::ChatMessageCard* PromptPanel::findStreamingCard(const juce::String& requestId) const
{
    for (int i = chatCards.size() - 1; i >= 0; --i)
    {
        if (chatCards[i]->matchesStreamRequest(requestId))
            return chatCards[i];
    }
    return nullptr;
}

void PromptPanel::appendAgentStreamChunk(const AgentStreamChunk& chunk)
{
    if (juce::MessageManager::existsAndIsCurrentThread())
    {
        applyStreamChunkOnMessageThread(chunk);
        return;
    }

    juce::Component::SafePointer<PromptPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis, chunk]() {
        if (safeThis != nullptr)
            safeThis->applyStreamChunkOnMessageThread(chunk);
    });
}

void PromptPanel::applyStreamChunkOnMessageThread(const AgentStreamChunk& chunk)
{
    // Ignore late UDP stream chunks arriving for a request the user already stopped
    if (isStreamRequestCancelled(chunk.requestId))
        return;

    // Respect thread isolation: never render another explicit thread's chunks in the active view
    const bool hasExplicitThread = chunk.threadId.isNotEmpty() && chunk.threadId != "default";
    if (hasExplicitThread && activeThreadId.isNotEmpty()
        && chunk.threadId != activeThreadId
        && findStreamingCard(chunk.requestId) == nullptr)
    {
        return;
    }

    auto* card = findStreamingCard(chunk.requestId);
    if (card == nullptr)
    {
        // Ignore chunks belonging to a different request while another stream is active
        if (chunk.requestId.isNotEmpty() && activeStreamRequestId.isNotEmpty()
            && chunk.requestId != activeStreamRequestId)
        {
            return;
        }
        // Ignore stray empty terminal chunks that never had an active card
        if (chunk.done && chunk.delta.isEmpty() && !chunk.hasToolActivity && !chunk.hasUsage)
            return;

        if (activeStreamRequestId.isEmpty() && chunk.requestId.isNotEmpty() && !chunk.done)
        {
            activeStreamRequestId = chunk.requestId;
            isAgentStreaming = true;
            updateAskButtonStreamingStyle();
        }

        card = chatCards.add(new ChatMessageCard(
            ChatMessageCard::Role::Agent,
            chunk.providerId.isNotEmpty() ? chunk.providerId : "Apollo Agent",
            {}, {}, {}, {},
            chunk.requestId));
        card->onLayoutChanged = [this]() { layoutChatCards(false); };
        chatContainer.addAndMakeVisible(card);
    }

    if (chunk.kind == "text")
        card->appendDelta(chunk.delta);
    else if ((chunk.kind == "tool_call" || chunk.kind == "tool_update") && chunk.hasToolActivity)
        card->upsertToolActivity(chunk.toolActivity);
    else if (chunk.kind == "usage" && chunk.hasUsage)
        card->setUsageInfo(chunk.usage);

    if (chunk.done)
    {
        if (chunk.requestId == activeStreamRequestId)
        {
            isAgentStreaming = false;
            updateAskButtonStreamingStyle();
        }
    }

    layoutChatCards(true);
}

void PromptPanel::appendAgentReply(const AgentChatReply& reply)
{
    if (juce::MessageManager::existsAndIsCurrentThread())
    {
        applyAgentReplyOnMessageThread(reply);
        return;
    }

    juce::Component::SafePointer<PromptPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis, reply]() {
        if (safeThis != nullptr)
            safeThis->applyAgentReplyOnMessageThread(reply);
    });
}

void PromptPanel::applyAgentReplyOnMessageThread(const AgentChatReply& reply)
{
    // Ignore late cancelled or racing replies for a request already stopped by the user
    if (isStreamRequestCancelled(reply.requestId))
        return;

    // Never spawn or persist an orphan cancelled card when no active streaming card matches
    if (reply.status == "cancelled" && findStreamingCard(reply.requestId) == nullptr)
        return;

    if (reply.requestId.isEmpty() || reply.requestId == activeStreamRequestId)
    {
        isAgentStreaming = false;
        activeStreamRequestId.clear();
        updateAskButtonStreamingStyle();
    }

    const bool hasActualOverride = reply.actualProviderId.isNotEmpty()
        && !reply.actualProviderId.equalsIgnoreCase(reply.providerId);
    const bool legacyLocalFallback = reply.hasUsage && reply.usage.modelId == "apollo_local_fallback";
    const bool isFallback = reply.fallbackUsed || hasActualOverride || legacyLocalFallback;
    const juce::String effectiveActualProviderId = reply.actualProviderId.isNotEmpty()
        ? reply.actualProviderId
        : (isFallback ? juce::String("apollo_local") : reply.providerId);

    juce::String baseHeader = reply.providerName.isNotEmpty()
        ? reply.providerName
        : resolveProviderDisplayName(reply.providerId);
    if (baseHeader.isEmpty())
        baseHeader = "Apollo Agent";

    juce::String header = baseHeader;
    if (isFallback)
    {
        const juce::String actualName = resolveProviderDisplayName(effectiveActualProviderId);
        if (reply.status == "auth_required")
            header += " [Auth Required -> Handled by " + actualName + "]";
        else if (reply.status == "missing_key")
            header += " [BYOK Key Needed -> Handled by " + actualName + "]";
        else
            header += " [Fallback -> Handled by " + actualName + "]";
    }
    else
    {
        const juce::String modelLabel = reply.actualModelId.isNotEmpty()
            ? reply.actualModelId
            : (reply.hasUsage ? reply.usage.modelId : juce::String());
        if (modelLabel.isNotEmpty())
            header += " (" + modelLabel + ")";
        if (reply.status == "auth_required")
            header += " [Auth Required]";
        else if (reply.status == "missing_key")
            header += " [BYOK Key Needed]";
        else if (agencyMode == AgencyMode::Auto)
            header += " [Auto]";
        else if (agencyMode == AgencyMode::Ask)
            header += " [Ask]";
    }

    // Resolve whether this reply belongs to a tracked Agentic Refine Stem turn
    bool isMatchedStemRefineRequest = false;
    StemRefineContext stemRefineCtx;
    if (reply.requestId.isNotEmpty())
    {
        if (auto it = pendingStemRefineContexts.find(reply.requestId.toStdString());
            it != pendingStemRefineContexts.end())
        {
            stemRefineCtx = it->second;
            pendingStemRefineContexts.erase(it);
            isMatchedStemRefineRequest = true;
        }
    }
    if (!isMatchedStemRefineRequest && hasActiveStemRefineCtx)
    {
        if (reply.requestId.isEmpty() || reply.replyText.containsIgnoreCase("stem_prompt:"))
        {
            stemRefineCtx = activeStemRefineCtx;
            isMatchedStemRefineRequest = true;
        }
    }

    const auto parsedStemProposal = parseStemProposalDetails(reply.replyText, isMatchedStemRefineRequest);
    const juce::String cleanSuggestedPrompt = sanitizeSuggestedPrompt(reply.suggestedPrompt);

    juce::String resolvedStemPrompt = parsedStemProposal.stemPrompt;
    if (resolvedStemPrompt.isEmpty() && isMatchedStemRefineRequest && cleanSuggestedPrompt.isNotEmpty())
        resolvedStemPrompt = cleanSuggestedPrompt;

    juce::String resolvedStemMode = parsedStemProposal.hasExplicitMode
        ? parsedStemProposal.conditioningMode
        : normalizeStemConditioningMode(stemRefineCtx.conditioningMode);
    if (resolvedStemMode.isEmpty())
        resolvedStemMode = "prompt_only";

    const bool isAuthRequired = (reply.status == "auth_required");
    const bool isMissingKey = (reply.status == "missing_key");
    const bool isStemProposalCard = !isAuthRequired
        && !isMissingKey
        && resolvedStemPrompt.isNotEmpty()
        && (isMatchedStemRefineRequest || (parsedStemProposal.hasExplicitStemPromptTag && hasActiveStemRefineCtx));

    if (isStemProposalCard && !header.containsIgnoreCase("Stem Proposal"))
        header += " [Stem Proposal]";

    juce::String body = isStemProposalCard
        ? parsedStemProposal.cleanedProseBody
        : stripMemoryDiagnostics(reply.replyText);
    if (isFallback && reply.fallbackReason.isNotEmpty() && !body.containsIgnoreCase(reply.fallbackReason))
        body << (body.isNotEmpty() ? "\n" : "") << "[Fallback Reason: " << reply.fallbackReason << "]";
    else if (!isFallback && reply.fallbackReason.isNotEmpty() && !body.containsIgnoreCase(reply.fallbackReason))
        body << (body.isNotEmpty() ? "\n" : "") << "[Fallback: " << reply.fallbackReason << "]";
    body = stripMemoryDiagnostics(body);

    if (isStemProposalCard && body.isEmpty())
    {
        const juce::String targetName = stemRefineCtx.trackName.trim().isNotEmpty()
            ? stemRefineCtx.trackName.trim()
            : (stemRefineCtx.role.trim().isNotEmpty() ? stemRefineCtx.role.trim() : juce::String("Neural Stem"));
        const int sBar = juce::jmax(1, stemRefineCtx.startBar);
        const int eBar = sBar + juce::jmax(1, stemRefineCtx.durationBars) - 1;
        body = "Proposed stem for " + targetName
            + " (Bars " + juce::String(sBar) + "-" + juce::String(eBar)
            + ", mode: " + resolvedStemMode + ").";
    }

    const juce::String targetThreadId = (reply.threadId.isNotEmpty() && reply.threadId != "default")
        ? reply.threadId
        : activeThreadId;
    const bool belongsToActiveThread = (targetThreadId.isEmpty() || activeThreadId.isEmpty()
        || targetThreadId == activeThreadId
        || findStreamingCard(reply.requestId) != nullptr);

    // Sync the model/provider picker whenever a fallback actually handled the turn
    if (belongsToActiveThread && isFallback && effectiveActualProviderId.isNotEmpty())
    {
        selectProviderById(effectiveActualProviderId);
        if (activeThreadId.isNotEmpty())
        {
            Project::AgentThreadState tsSync(appState.getProjectState());
            tsSync.updateThreadMetadata(activeThreadId, getSelectedProviderId(), agencyMode);
        }
        resized();
    }

    const juce::String cardSuggestedPrompt = isStemProposalCard ? resolvedStemPrompt : cleanSuggestedPrompt;
    const bool hasPrompt = cardSuggestedPrompt.isNotEmpty();
    const bool hasSuggestedBpm = (reply.suggestedBpm >= 40 && reply.suggestedBpm <= 240);
    const bool hasDawActions = !isStemProposalCard && !reply.dawActions.empty();
    const int dawActionCount = hasDawActions ? (int)reply.dawActions.size() : 0;

    if (hasDawActions)
    {
        const auto dawSummaryLine = Project::DawToolExecutor::formatActionsSummaryLine(reply.dawActions);
        if (dawSummaryLine.isNotEmpty() && !body.contains(dawSummaryLine))
            body << (body.isNotEmpty() ? "\n" : "") << dawSummaryLine;
    }

    const bool autoExecutedDawActions = belongsToActiveThread
        && !isStemProposalCard
        && (agencyMode == AgencyMode::Auto)
        && hasDawActions
        && reply.status != "auth_required"
        && reply.status != "missing_key";

    const bool autoExecutedParams = belongsToActiveThread
        && !isStemProposalCard
        && (agencyMode == AgencyMode::Auto)
        && !autoExecutedDawActions
        && (hasSuggestedBpm || reply.suggestedGenre.isNotEmpty());

    // Respect Agency Modes:
    // - Ask: never auto-mutates negativePrompt, bars, BPM, genre, or DAW state without explicit confirmation
    // - 1-Click: updates draft helpers & offers clickable 1-click action cards (including DAW actions & Set BPM)
    // - Auto: applies safe undoable parameters / DAW actions automatically + surfaces inline Undo Auto button
    if (belongsToActiveThread && !isStemProposalCard && agencyMode != AgencyMode::Ask)
    {
        if (reply.suggestedNegativePrompt.isNotEmpty())
            negativePromptInput.setText(reply.suggestedNegativePrompt, false);

        if (reply.suggestedBars >= 4 && reply.suggestedBars <= 256)
        {
            appState.setDurationBars(reply.suggestedBars);
            syncDurationControlsFromBars(reply.suggestedBars);
        }
    }

    if (autoExecutedDawActions)
    {
        listeners.call(&PromptPanel::Listener::agentApplyDawActionsRequested,
                       reply.dawActions,
                       juce::String("Apollo Agent Auto DAW Actions"));
        body << "\n[Auto-applied " << juce::String(dawActionCount)
             << (dawActionCount == 1 ? " DAW action" : " DAW actions")
             << " - Undo available]";
    }
    else if (autoExecutedParams)
    {
        listeners.call(&PromptPanel::Listener::agentApplyParametersRequested,
                       reply.suggestedBpm, reply.suggestedGenre, true);
        body << "\n[Auto-applied project parameters - Undo available]";
    }

    if (belongsToActiveThread && !isStemProposalCard && hasPrompt)
        lastActivePrompt = cardSuggestedPrompt;

    // Persist finalized agent reply into its own .mmg ProjectState thread (never corrupting another thread)
    {
        Project::AgentThreadState ts(appState.getProjectState());
        juce::String persistTid = targetThreadId;
        if (persistTid.isEmpty())
            persistTid = ts.ensureDefaultThread();
        if (activeThreadId.isEmpty())
            activeThreadId = persistTid;
        Project::PersistedAgentMessage msg;
        msg.role = "agent";
        msg.header = header;
        msg.body = body;
        msg.suggestedPrompt = cardSuggestedPrompt;
        msg.providerId = reply.providerId;
        msg.toolActivities = reply.toolActivities;
        msg.dawActions = reply.dawActions;

        // Normalize persisted action cards so both explicit actionCards and top-level
        // suggested_* fields (prompt, negativePrompt, genre, BPM, bars) survive .mmg reload.
        auto persistedCards = reply.actionCards;
        bool hasGenerateCard = false;
        bool hasSetBpmCard = false;
        for (auto& ac : persistedCards)
        {
            if (ac.actionType == "generate" || ac.actionType == "regenerate")
            {
                hasGenerateCard = true;
                ac.prompt = sanitizeSuggestedPrompt(ac.prompt);
                if (ac.prompt.isEmpty() && hasPrompt)
                    ac.prompt = cardSuggestedPrompt;
                if (ac.negativePrompt.isEmpty() && reply.suggestedNegativePrompt.isNotEmpty())
                    ac.negativePrompt = reply.suggestedNegativePrompt;
                if (ac.genre.isEmpty() && reply.suggestedGenre.isNotEmpty())
                    ac.genre = reply.suggestedGenre;
                if ((ac.bpm < 40 || ac.bpm > 240) && hasSuggestedBpm)
                    ac.bpm = reply.suggestedBpm;
                if ((ac.bars < 4 || ac.bars > 256) && reply.suggestedBars >= 4 && reply.suggestedBars <= 256)
                    ac.bars = reply.suggestedBars;
            }
            else if (ac.actionType == "set_bpm" && ac.bpm >= 40 && ac.bpm <= 240)
            {
                hasSetBpmCard = true;
                if (ac.genre.isEmpty() && reply.suggestedGenre.isNotEmpty())
                    ac.genre = reply.suggestedGenre;
                if (ac.label.isEmpty())
                    ac.label = "Set " + juce::String(ac.bpm) + " BPM";
            }
        }
        if (!isStemProposalCard && hasPrompt && !hasGenerateCard)
        {
            AgentActionCardData genCard;
            genCard.actionId = "persisted_gen";
            genCard.actionType = "generate";
            genCard.label = "Generate This";
            genCard.prompt = cardSuggestedPrompt;
            genCard.negativePrompt = reply.suggestedNegativePrompt;
            genCard.genre = reply.suggestedGenre;
            genCard.bpm = hasSuggestedBpm ? reply.suggestedBpm : 0;
            genCard.bars = (reply.suggestedBars >= 4 && reply.suggestedBars <= 256) ? reply.suggestedBars : 0;
            persistedCards.push_back(std::move(genCard));
        }
        if (!isStemProposalCard && hasSuggestedBpm && !hasSetBpmCard)
        {
            AgentActionCardData bpmCard;
            bpmCard.actionId = "persisted_bpm";
            bpmCard.actionType = "set_bpm";
            bpmCard.label = "Set " + juce::String(reply.suggestedBpm) + " BPM";
            bpmCard.bpm = reply.suggestedBpm;
            bpmCard.genre = reply.suggestedGenre;
            persistedCards.push_back(std::move(bpmCard));
        }
        msg.actionCards = std::move(persistedCards);
        if (reply.hasUsage)
        {
            msg.inputTokens = reply.usage.inputTokens;
            msg.outputTokens = reply.usage.outputTokens;
            msg.totalTokens = reply.usage.totalTokens;
            msg.tokensEstimated = reply.usage.estimated;
        }
        ts.appendMessage(persistTid, msg);
        persistThreadsAfterMutation();
    }

    if (!belongsToActiveThread)
        return;

    const juce::String genActionLabel = (agencyMode == AgencyMode::Ask) ? "Confirm & Generate" : "Generate This";

    juce::String primaryText;
    juce::String secondaryText;
    juce::String tertiaryText;

    // Find optional Set-BPM action card for 1-Click / Ask modes (Auto uses Undo Auto)
    int cardBpm = hasSuggestedBpm ? reply.suggestedBpm : 0;
    juce::String bpmActionLabel;
    for (const auto& ac : reply.actionCards)
    {
        if (ac.actionType == "set_bpm" && ac.bpm >= 40 && ac.bpm <= 240)
        {
            cardBpm = ac.bpm;
            bpmActionLabel = ac.label.isNotEmpty() ? ac.label : ("Set " + juce::String(cardBpm) + " BPM");
            break;
        }
    }
    if (bpmActionLabel.isEmpty() && cardBpm >= 40)
        bpmActionLabel = "Set " + juce::String(cardBpm) + " BPM";

    if (isAuthRequired)
    {
        primaryText = "Sign In";
        secondaryText = "Open Settings";
        if (hasPrompt)
            tertiaryText = genActionLabel;
    }
    else if (isMissingKey)
    {
        primaryText = "Open Settings";
        if (hasPrompt)
        {
            secondaryText = genActionLabel;
            tertiaryText = "Edit Prompt";
        }
    }
    else if (isStemProposalCard)
    {
        primaryText = "Replace Stem";
        secondaryText = "New Stem Track";
        tertiaryText = "Edit Prompt";
    }
    else if (hasDawActions)
    {
        if (agencyMode == AgencyMode::Ask)
        {
            primaryText = "Confirm & Apply (" + juce::String(dawActionCount) + ")";
            if (hasPrompt)
            {
                secondaryText = genActionLabel;
                tertiaryText = "Edit Prompt";
            }
        }
        else if (agencyMode == AgencyMode::Auto)
        {
            primaryText = "Undo Auto";
            if (hasPrompt)
            {
                secondaryText = genActionLabel;
                tertiaryText = "Edit Prompt";
            }
        }
        else
        {
            primaryText = "Apply " + juce::String(dawActionCount)
                + (dawActionCount == 1 ? " DAW Action" : " DAW Actions");
            secondaryText = "Undo";
            if (hasPrompt)
                tertiaryText = genActionLabel;
        }
    }
    else
    {
        if (hasPrompt)
        {
            primaryText = genActionLabel;
            secondaryText = "Edit Prompt";
        }
        if (autoExecutedParams)
            tertiaryText = "Undo Auto";
        else if (bpmActionLabel.isNotEmpty())
            tertiaryText = bpmActionLabel;
    }

    auto* card = findStreamingCard(reply.requestId);
    if (card != nullptr)
    {
        card->finalizeContent(header, body, cardSuggestedPrompt, primaryText, secondaryText, tertiaryText);
    }
    else
    {
        card = chatCards.add(new ChatMessageCard(
            ChatMessageCard::Role::Agent,
            header,
            body,
            cardSuggestedPrompt,
            primaryText,
            secondaryText));
        if (tertiaryText.isNotEmpty())
            card->setButtons(primaryText, secondaryText, tertiaryText);
        card->onLayoutChanged = [this]() { layoutChatCards(false); };
        chatContainer.addAndMakeVisible(card);
    }

    if (!reply.toolActivities.empty())
        card->setToolActivities(reply.toolActivities);
    if (reply.hasUsage)
        card->setUsageInfo(reply.usage);

    juce::Component::SafePointer<PromptPanel> safeThis(this);
    juce::Component::SafePointer<ChatMessageCard> safeDiagCard(card);
    if (reply.hasVerifierDiagnostic)
    {
        const auto diagCopy = reply.verifierDiagnostic;
        const auto diagJson = juce::JSON::toString(diagCopy.toVar(), true);
        card->setVerifierDiagnostic(diagCopy);
        card->onRepairAction = [safeThis, diagCopy, diagJson]() {
            if (safeThis == nullptr)
                return;
            const auto repairPrompt = diagCopy.buildRepairPrompt();
            if (repairPrompt.isNotEmpty())
                safeThis->promptInput.setText(repairPrompt, false);
            if (safeThis->onRepairGenerationRequested)
                safeThis->onRepairGenerationRequested(diagJson);
            safeThis->listeners.call(&PromptPanel::Listener::agentDiagnosticRepairRequested, diagCopy);
        };
    }

    const juce::String promptCopy = cardSuggestedPrompt;
    const juce::String negCopy = reply.suggestedNegativePrompt;
    const int bpmCopy = reply.suggestedBpm;
    const int barsCopy = reply.suggestedBars;
    const juce::String genreCopy = reply.suggestedGenre;
    const juce::String feedbackGenre = genreCopy.isNotEmpty()
        ? genreCopy
        : (reply.hasVerifierDiagnostic && reply.verifierDiagnostic.genreId.isNotEmpty()
            ? reply.verifierDiagnostic.genreId
            : appState.getGenre());
    const juce::String feedbackProvider = effectiveActualProviderId.isNotEmpty()
        ? effectiveActualProviderId
        : reply.providerId;
    const double feedbackReward = reply.hasVerifierDiagnostic
        ? reply.verifierDiagnostic.compositeReward
        : -1.0;

    auto makeFeedbackEmitter = [safeThis, safeDiagCard, feedbackGenre, feedbackProvider, feedbackReward](
        const juce::String& signalType, int binaryLabel)
    {
        if (safeThis == nullptr)
            return;
        const double dwell = (safeDiagCard != nullptr) ? safeDiagCard->getDwellSeconds() : 0.0;
        safeThis->emitActionCardFeedback(signalType, binaryLabel, feedbackGenre, feedbackProvider, feedbackReward, dwell);
    };

    auto makeGenerateCallback = [safeThis, promptCopy, negCopy, bpmCopy, barsCopy, genreCopy, makeFeedbackEmitter]() {
        if (safeThis == nullptr)
            return;
        makeFeedbackEmitter("kept", 1);
        if (negCopy.isNotEmpty())
            safeThis->negativePromptInput.setText(negCopy, false);
        if (barsCopy >= 4 && barsCopy <= 256)
        {
            safeThis->appState.setDurationBars(barsCopy);
            safeThis->syncDurationControlsFromBars(barsCopy);
        }
        if ((bpmCopy >= 40 && bpmCopy <= 240) || genreCopy.isNotEmpty())
            safeThis->listeners.call(&PromptPanel::Listener::agentApplyParametersRequested, bpmCopy, genreCopy, true);
        safeThis->triggerGenerate(promptCopy);
    };

    if (isAuthRequired)
    {
        const juce::String loginProviderId = reply.providerId;
        const juce::String firstMethodId = reply.authMethods.empty() ? juce::String() : reply.authMethods[0].id;
        card->onPrimaryAction = [safeThis, loginProviderId, firstMethodId]() {
            if (safeThis == nullptr)
                return;
            const std::string key = loginProviderId.trim().toLowerCase().toStdString();
            const int64_t nowMs = juce::Time::currentTimeMillis();
            if (auto it = safeThis->recentCardLoginClickMs.find(key);
                it != safeThis->recentCardLoginClickMs.end() && (nowMs - it->second) < 3000)
            {
                return;
            }
            safeThis->recentCardLoginClickMs[key] = nowMs;
            safeThis->listeners.call(&PromptPanel::Listener::agentProviderLoginRequested, loginProviderId, firstMethodId);
        };
        card->onSecondaryAction = [safeThis]() {
            if (safeThis != nullptr)
                safeThis->openAgentSettingsDialog(true);
        };
        if (hasPrompt)
            card->onTertiaryAction = makeGenerateCallback;
    }
    else if (isMissingKey)
    {
        card->onPrimaryAction = [safeThis]() {
            if (safeThis != nullptr)
                safeThis->openAgentSettingsDialog(true);
        };
        if (hasPrompt)
        {
            card->onSecondaryAction = makeGenerateCallback;
            card->onTertiaryAction = [safeThis, promptCopy]() {
                if (safeThis != nullptr)
                {
                    safeThis->promptInput.setText(promptCopy, false);
                    safeThis->promptInput.grabKeyboardFocus();
                }
            };
        }
    }
    else if (isStemProposalCard)
    {
        const StemRefineContext ctxCopy = stemRefineCtx;
        const juce::String stemPromptCopy = resolvedStemPrompt;
        const juce::String stemModeCopy = resolvedStemMode;
        const ChatMessageCard* cardKey = card;
        auto canTriggerStemAction = [safeThis, cardKey]() -> bool {
            if (safeThis == nullptr)
                return false;
            if (safeThis->isNeuralStemInFlight && safeThis->isNeuralStemInFlight())
            {
                safeThis->showStatusNotice("Neural Stem", "Stem generation already in progress...");
                return false;
            }
            const int64_t nowMs = juce::Time::currentTimeMillis();
            if (auto it = safeThis->recentStemProposalClickMs.find(cardKey);
                it != safeThis->recentStemProposalClickMs.end()
                && (nowMs - it->second) < kStemProposalDebounceMs)
            {
                safeThis->showStatusNotice("Neural Stem", "Stem generation already in progress...");
                return false;
            }
            safeThis->recentStemProposalClickMs[cardKey] = nowMs;
            return true;
        };
        card->onPrimaryAction = [safeThis, ctxCopy, stemPromptCopy, stemModeCopy, makeFeedbackEmitter, canTriggerStemAction]() {
            if (!canTriggerStemAction())
                return;
            makeFeedbackEmitter("kept", 1);
            if (auto cb = safeThis->onReplaceStemFromAgent)
                cb(ctxCopy, stemPromptCopy, stemModeCopy);
        };
        card->onSecondaryAction = [safeThis, ctxCopy, stemPromptCopy, stemModeCopy, makeFeedbackEmitter, canTriggerStemAction]() {
            if (!canTriggerStemAction())
                return;
            makeFeedbackEmitter("kept", 1);
            if (auto cb = safeThis->onNewStemFromAgent)
                cb(ctxCopy, stemPromptCopy, stemModeCopy);
        };
        card->onTertiaryAction = [safeThis, stemPromptCopy]() {
            if (safeThis != nullptr)
            {
                safeThis->promptInput.setText(stemPromptCopy, false);
                safeThis->promptInput.grabKeyboardFocus();
            }
        };
    }
    else if (hasDawActions)
    {
        const auto dawActionsCopy = reply.dawActions;
        if (agencyMode == AgencyMode::Ask)
        {
            juce::Component::SafePointer<ChatMessageCard> safeCard(card);
            card->onPrimaryAction = [safeThis, safeCard, dawActionsCopy, dawActionCount, hasPrompt, genActionLabel, makeGenerateCallback, makeFeedbackEmitter]() {
                if (safeThis == nullptr)
                    return;
                makeFeedbackEmitter("kept", 1);
                safeThis->listeners.call(&PromptPanel::Listener::agentApplyDawActionsRequested,
                                         dawActionsCopy,
                                         juce::String("Apollo Agent DAW Actions"));
                if (safeCard != nullptr)
                {
                    safeCard->setButtons("Applied (" + juce::String(dawActionCount) + ")",
                                         "Undo",
                                         hasPrompt ? genActionLabel : juce::String());
                    safeCard->onSecondaryAction = [safeThis, makeFeedbackEmitter]() {
                        if (safeThis != nullptr)
                        {
                            makeFeedbackEmitter("undone", -1);
                            safeThis->listeners.call(&PromptPanel::Listener::agentUndoRequested);
                        }
                    };
                    if (hasPrompt)
                        safeCard->onTertiaryAction = makeGenerateCallback;
                }
            };
            if (hasPrompt)
            {
                card->onSecondaryAction = makeGenerateCallback;
                card->onTertiaryAction = [safeThis, promptCopy]() {
                    if (safeThis != nullptr)
                    {
                        safeThis->promptInput.setText(promptCopy, false);
                        safeThis->promptInput.grabKeyboardFocus();
                    }
                };
            }
        }
        else if (agencyMode == AgencyMode::Auto)
        {
            card->onPrimaryAction = [safeThis, makeFeedbackEmitter]() {
                if (safeThis != nullptr)
                {
                    makeFeedbackEmitter("undone", -1);
                    safeThis->listeners.call(&PromptPanel::Listener::agentUndoRequested);
                }
            };
            if (hasPrompt)
            {
                card->onSecondaryAction = makeGenerateCallback;
                card->onTertiaryAction = [safeThis, promptCopy]() {
                    if (safeThis != nullptr)
                    {
                        safeThis->promptInput.setText(promptCopy, false);
                        safeThis->promptInput.grabKeyboardFocus();
                    }
                };
            }
        }
        else
        {
            card->onPrimaryAction = [safeThis, dawActionsCopy, makeFeedbackEmitter]() {
                if (safeThis != nullptr)
                {
                    makeFeedbackEmitter("kept", 1);
                    safeThis->listeners.call(&PromptPanel::Listener::agentApplyDawActionsRequested,
                                             dawActionsCopy,
                                             juce::String("Apollo Agent DAW Actions"));
                }
            };
            card->onSecondaryAction = [safeThis, makeFeedbackEmitter]() {
                if (safeThis != nullptr)
                {
                    makeFeedbackEmitter("undone", -1);
                    safeThis->listeners.call(&PromptPanel::Listener::agentUndoRequested);
                }
            };
            if (hasPrompt)
                card->onTertiaryAction = makeGenerateCallback;
        }
    }
    else
    {
        if (hasPrompt)
        {
            card->onPrimaryAction = makeGenerateCallback;
            card->onSecondaryAction = [safeThis, promptCopy]() {
                if (safeThis != nullptr)
                {
                    safeThis->promptInput.setText(promptCopy, false);
                    safeThis->promptInput.grabKeyboardFocus();
                }
            };
        }

        if (autoExecutedParams)
        {
            card->onTertiaryAction = [safeThis, makeFeedbackEmitter]() {
                if (safeThis != nullptr)
                {
                    makeFeedbackEmitter("undone", -1);
                    safeThis->listeners.call(&PromptPanel::Listener::agentUndoRequested);
                }
            };
        }
        else if (bpmActionLabel.isNotEmpty() && cardBpm >= 40)
        {
            card->onTertiaryAction = [safeThis, cardBpm, genreCopy, makeFeedbackEmitter]() {
                if (safeThis != nullptr)
                {
                    makeFeedbackEmitter("kept", 1);
                    safeThis->listeners.call(&PromptPanel::Listener::agentApplyParametersRequested, cardBpm, genreCopy, true);
                }
            };
        }
    }

    // Surface any pending Human-Gated GenrePack proposals (NEVER auto-approved, even in Auto mode)
    for (const auto& prop : reply.rsiProposals)
        applyRsiProposalCardOnMessageThread(prop);

    layoutChatCards(true);
}

void PromptPanel::appendReferenceAnalysisCard(const juce::String& summary, const juce::String& promptHints)
{
    juce::Component::SafePointer<PromptPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis, summary, promptHints]() {
        if (safeThis == nullptr)
            return;
        safeThis->addSystemCard("Reference Analysis", summary, promptHints, "Generate From Hints", true);
    });
}

void PromptPanel::appendGenerationDiagnosticCard(const GenerationResult& result)
{
    if (!result.hasVerifierDiagnostic)
        return;

    auto apply = [this, result]() {
        juce::String summary = "Generation audit";
        if (result.genre.isNotEmpty())
            summary += " for " + result.genre;
        if (result.bpm > 0)
            summary += " (" + juce::String(result.bpm) + " BPM)";

        auto* card = chatCards.add(new ChatMessageCard(
            ChatMessageCard::Role::System,
            "Verifier Audit",
            summary));
        card->onLayoutChanged = [this]() { layoutChatCards(false); };
        const auto diagCopy = result.verifierDiagnostic;
        const auto diagJson = juce::JSON::toString(diagCopy.toVar(), true);
        card->setVerifierDiagnostic(diagCopy);
        juce::Component::SafePointer<PromptPanel> safeThis(this);
        card->onRepairAction = [safeThis, diagCopy, diagJson]() {
            if (safeThis == nullptr)
                return;
            const auto repairPrompt = diagCopy.buildRepairPrompt();
            if (repairPrompt.isNotEmpty())
                safeThis->promptInput.setText(repairPrompt, false);
            if (safeThis->onRepairGenerationRequested)
                safeThis->onRepairGenerationRequested(diagJson);
            safeThis->listeners.call(&PromptPanel::Listener::agentDiagnosticRepairRequested, diagCopy);
        };
        wireCritiqueControlsOnCard(card, result.genre.isNotEmpty() ? result.genre : diagCopy.genreId);
        chatContainer.addAndMakeVisible(card);
        layoutChatCards(true);
    };

    if (juce::MessageManager::existsAndIsCurrentThread())
    {
        apply();
        return;
    }

    juce::Component::SafePointer<PromptPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis, result]() {
        if (safeThis != nullptr)
            safeThis->appendGenerationDiagnosticCard(result);
    });
}

juce::String PromptPanel::formatAudioAuditSummary(const juce::String& audioAuditJson)
{
    if (audioAuditJson.trim().isEmpty())
        return {};
    auto parsed = juce::JSON::parse(audioAuditJson);
    auto* obj = parsed.getDynamicObject();
    if (obj == nullptr)
        return {};

    juce::StringArray parts;
    if (obj->hasProperty("passed"))
        parts.add((bool)obj->getProperty("passed") ? "Audio Audit: Pass" : "Audio Audit: Warn");
    else
        parts.add("Audio Audit");

    if (obj->hasProperty("genre_match_score"))
        parts.add("Match " + juce::String((double)obj->getProperty("genre_match_score"), 2));
    else if (obj->hasProperty("mix_audit_score"))
        parts.add("Mix " + juce::String((double)obj->getProperty("mix_audit_score"), 2));

    if (obj->hasProperty("issue_count"))
    {
        const int issues = (int)obj->getProperty("issue_count");
        parts.add("Issues " + juce::String(issues));
    }
    if (obj->hasProperty("correction_count"))
    {
        const int corrections = (int)obj->getProperty("correction_count");
        if (corrections > 0)
            parts.add("Fixed " + juce::String(corrections));
    }
    return parts.joinIntoString(" | ");
}

void PromptPanel::displayGenerationDiagnostic(const juce::String& verifierDiagnosticJson,
                                              const juce::String& audioAuditJson)
{
    if (verifierDiagnosticJson.trim().isEmpty() && audioAuditJson.trim().isEmpty())
        return;

    if (juce::MessageManager::existsAndIsCurrentThread())
    {
        applyGenerationDiagnosticOnMessageThread(verifierDiagnosticJson, audioAuditJson);
        return;
    }

    juce::Component::SafePointer<PromptPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis, verifierDiagnosticJson, audioAuditJson]() {
        if (safeThis != nullptr)
            safeThis->applyGenerationDiagnosticOnMessageThread(verifierDiagnosticJson, audioAuditJson);
    });
}

void PromptPanel::applyGenerationDiagnosticOnMessageThread(const juce::String& verifierDiagnosticJson,
                                                           const juce::String& audioAuditJson)
{
    bool hasDiag = false;
    VerifierDiagnosticInfo diag;
    if (verifierDiagnosticJson.trim().isNotEmpty())
    {
        auto parsedDiag = juce::JSON::parse(verifierDiagnosticJson);
        if (parsedDiag.isObject())
        {
            hasDiag = true;
            diag = VerifierDiagnosticInfo::fromVar(parsedDiag);
        }
    }

    const juce::String audioSummary = formatAudioAuditSummary(audioAuditJson);
    if (!hasDiag && audioSummary.isEmpty())
        return;

    ChatMessageCard* targetCard = nullptr;
    if (!chatCards.isEmpty() && chatCards.getLast()->getHeaderText().startsWith("Generation Complete"))
    {
        targetCard = chatCards.getLast();
    }
    else
    {
        juce::String summary = "Generation audit";
        if (hasDiag && diag.genreId.isNotEmpty())
            summary += " for " + diag.genreId;
        targetCard = chatCards.add(new ChatMessageCard(
            ChatMessageCard::Role::System,
            "Verifier Audit",
            summary));
        targetCard->onLayoutChanged = [this]() { layoutChatCards(false); };
        chatContainer.addAndMakeVisible(targetCard);
    }

    if (hasDiag)
    {
        targetCard->setVerifierDiagnostic(diag);
        const auto diagCopy = diag;
        const auto diagJson = verifierDiagnosticJson.trim().isNotEmpty()
            ? verifierDiagnosticJson
            : juce::JSON::toString(diagCopy.toVar(), true);
        juce::Component::SafePointer<PromptPanel> safeThis(this);
        targetCard->onRepairAction = [safeThis, diagCopy, diagJson]() {
            if (safeThis == nullptr)
                return;
            const auto repairPrompt = diagCopy.buildRepairPrompt();
            if (repairPrompt.isNotEmpty())
                safeThis->promptInput.setText(repairPrompt, false);
            if (safeThis->onRepairGenerationRequested)
                safeThis->onRepairGenerationRequested(diagJson);
            safeThis->listeners.call(&PromptPanel::Listener::agentDiagnosticRepairRequested, diagCopy);
        };
    }

    if (audioSummary.isNotEmpty())
        targetCard->setAudioAuditSummary(audioSummary);

    wireCritiqueControlsOnCard(targetCard, hasDiag ? diag.genreId : appState.getGenre());
    layoutChatCards(true);
}

PromptPanel::ChatMessageCard* PromptPanel::findProposalCard(const juce::String& proposalId) const
{
    if (proposalId.isEmpty())
        return nullptr;
    for (int i = chatCards.size() - 1; i >= 0; --i)
    {
        if (chatCards[i]->matchesProposalId(proposalId))
            return chatCards[i];
    }
    return nullptr;
}

void PromptPanel::wireProposalCardActions(ChatMessageCard* card, const RsiProposalCardData& proposal)
{
    if (card == nullptr)
        return;

    juce::Component::SafePointer<PromptPanel> safeThis(this);
    juce::Component::SafePointer<ChatMessageCard> safeCard(card);
    const auto propCopy = proposal;

    auto notifyPacksChangedOnMessageThread = [safeThis]() {
        if (safeThis == nullptr)
            return;
        auto fire = [safeThis]() {
            if (safeThis != nullptr && safeThis->onGenrePacksChanged)
                safeThis->onGenrePacksChanged();
        };
        if (juce::MessageManager::existsAndIsCurrentThread())
            fire();
        else
            juce::MessageManager::callAsync(fire);
    };

    // Human-gated actions ONLY (zero silent auto-approval)
    card->onPrimaryAction = [safeThis, safeCard, propCopy, notifyPacksChangedOnMessageThread]() {
        if (safeThis == nullptr)
            return;
        auto updated = propCopy;
        safeThis->rsiBridgeClient.approveRsiProposal(
            propCopy.proposalId,
            [safeThis, propCopy, notifyPacksChangedOnMessageThread](const AgentBridgeClient::RpcResponse& resp) {
                if (safeThis == nullptr)
                    return;
                if (resp.ok)
                {
                    safeThis->updateGenerationStatus("GenrePack", "Promoted " + propCopy.genreId);
                    notifyPacksChangedOnMessageThread();
                }
                else if (resp.errorMessage.isNotEmpty())
                {
                    safeThis->updateGenerationStatus("Error", "Promote failed: " + resp.errorMessage);
                }
            });
        updated.status = "approved";
        if (safeCard != nullptr)
        {
            safeCard->setProposalData(updated);
            safeThis->wireProposalCardActions(safeCard.getComponent(), updated);
            safeThis->layoutChatCards(false);
        }
        safeThis->listeners.call(&PromptPanel::Listener::agentRsiProposalActionDispatched,
                                 juce::String(AgentBridgeClient::kMethodApproveRsiProposal),
                                 propCopy.proposalId,
                                 propCopy.genreId);
    };

    card->onSecondaryAction = [safeThis, safeCard, propCopy]() {
        if (safeThis == nullptr)
            return;
        auto updated = propCopy;
        safeThis->rsiBridgeClient.rejectRsiProposal(
            propCopy.proposalId,
            "Rejected in Agent Rail",
            [safeThis, propCopy](const AgentBridgeClient::RpcResponse& resp) {
                if (safeThis == nullptr)
                    return;
                if (resp.ok)
                    safeThis->updateGenerationStatus("GenrePack", "Rejected proposal for " + propCopy.genreId);
                else if (resp.errorMessage.isNotEmpty())
                    safeThis->updateGenerationStatus("Error", "Reject failed: " + resp.errorMessage);
            });
        updated.status = "rejected";
        if (safeCard != nullptr)
        {
            safeCard->setProposalData(updated);
            safeThis->wireProposalCardActions(safeCard.getComponent(), updated);
            safeThis->layoutChatCards(false);
        }
        safeThis->listeners.call(&PromptPanel::Listener::agentRsiProposalActionDispatched,
                                 juce::String(AgentBridgeClient::kMethodRejectRsiProposal),
                                 propCopy.proposalId,
                                 propCopy.genreId);
    };

    card->onTertiaryAction = [safeThis, safeCard, propCopy, notifyPacksChangedOnMessageThread]() {
        if (safeThis == nullptr)
            return;
        auto updated = propCopy;
        safeThis->rsiBridgeClient.rollbackGenrePack(
            propCopy.genreId,
            propCopy.baseVersion,
            [safeThis, propCopy, notifyPacksChangedOnMessageThread](const AgentBridgeClient::RpcResponse& resp) {
                if (safeThis == nullptr)
                    return;
                if (resp.ok)
                {
                    safeThis->updateGenerationStatus("GenrePack", "Rolled back " + propCopy.genreId);
                    notifyPacksChangedOnMessageThread();
                }
                else if (resp.errorMessage.isNotEmpty())
                {
                    safeThis->updateGenerationStatus("Error", "Rollback failed: " + resp.errorMessage);
                }
            });
        updated.status = "rolled_back";
        if (safeCard != nullptr)
        {
            safeCard->setProposalData(updated);
            safeThis->wireProposalCardActions(safeCard.getComponent(), updated);
            safeThis->layoutChatCards(false);
        }
        safeThis->listeners.call(&PromptPanel::Listener::agentRsiProposalActionDispatched,
                                 juce::String(AgentBridgeClient::kMethodRollbackGenrePack),
                                 propCopy.proposalId,
                                 propCopy.genreId);
    };
}

void PromptPanel::applyRsiProposalCardOnMessageThread(const RsiProposalCardData& proposal)
{
    auto* card = findProposalCard(proposal.proposalId);
    if (card == nullptr)
    {
        card = chatCards.add(new ChatMessageCard(
            ChatMessageCard::Role::Proposal,
            proposal.formatHeader(),
            proposal.formatSignalSummary()));
        card->onLayoutChanged = [this]() { layoutChatCards(false); };
        chatContainer.addAndMakeVisible(card);
    }

    card->setProposalData(proposal);
    wireProposalCardActions(card, proposal);
    layoutChatCards(true);
}

void PromptPanel::appendRsiProposalCard(const RsiProposalCardData& proposal)
{
    if (juce::MessageManager::existsAndIsCurrentThread())
    {
        applyRsiProposalCardOnMessageThread(proposal);
        return;
    }

    juce::Component::SafePointer<PromptPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis, proposal]() {
        if (safeThis != nullptr)
            safeThis->applyRsiProposalCardOnMessageThread(proposal);
    });
}

void PromptPanel::updateRsiProposalsFromJson(const juce::String& json)
{
    const auto proposals = AgentBridgeClient::parseProposalsFromJson(json);
    if (proposals.empty())
        return;

    auto applyAll = [this, proposals]() {
        for (const auto& p : proposals)
            applyRsiProposalCardOnMessageThread(p);
    };

    if (juce::MessageManager::existsAndIsCurrentThread())
    {
        applyAll();
        return;
    }

    juce::Component::SafePointer<PromptPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis, proposals]() {
        if (safeThis == nullptr)
            return;
        for (const auto& p : proposals)
            safeThis->applyRsiProposalCardOnMessageThread(p);
    });
}

void PromptPanel::refreshRsiProposals(const juce::String& genreId, const juce::String& status)
{
    juce::Component::SafePointer<PromptPanel> safeThis(this);
    rsiBridgeClient.listRsiProposals(genreId, status, [safeThis](const AgentBridgeClient::RpcResponse& resp) {
        if (safeThis == nullptr || !resp.ok)
            return;
        const auto proposals = AgentBridgeClient::parseProposalsFromVar(resp.result);
        for (const auto& p : proposals)
            safeThis->appendRsiProposalCard(p);
    });
}

void PromptPanel::emitActionCardFeedback(const juce::String& signalType,
                                         int binaryLabel,
                                         const juce::String& genreId,
                                         const juce::String& providerTag,
                                         double verifierReward,
                                         double dwellSeconds)
{
    ProducerFeedbackPayload fb;
    fb.sessionId = activeThreadId.isNotEmpty() ? activeThreadId : juce::String("default");
    fb.genreId = genreId.isNotEmpty()
        ? genreId
        : (appState.getGenre().isNotEmpty() ? appState.getGenre() : juce::String("unknown"));
    fb.signalType = signalType.isNotEmpty() ? signalType : juce::String("kept");
    fb.binaryLabel = binaryLabel;
    fb.dwellSeconds = juce::jmax(0.0, dwellSeconds);
    fb.verifierReward = verifierReward;
    fb.providerTag = providerTag.isNotEmpty() ? providerTag : getSelectedProviderId();

    rsiBridgeClient.recordRsiFeedback(fb);
    listeners.call(&PromptPanel::Listener::agentRsiFeedbackEmitted, fb);
}

void PromptPanel::layoutChatCards(bool scrollToBottom, ChatMessageCard* ensureVisibleCard)
{
    const int prevScrollY = chatViewport.getViewPositionY();
    const int viewW = juce::jmax(160, chatViewport.getWidth() - 10);
    const int cardW = juce::jmax(144, viewW - 4);
    const int viewH = chatViewport.getHeight();
    int y = 2;
    for (auto* card : chatCards)
    {
        const int h = card->getPreferredHeight(cardW);
        card->setBounds(2, y, cardW, h);
        y += h + 4;
    }

    const int contentH = juce::jmax(viewH, y + 2);
    // Use setSize (NOT setBounds(0, 0, ...)) so juce::Viewport never resets viewPositionY to 0!
    chatContainer.setSize(viewW, contentH);

    const int maxScrollY = juce::jmax(0, contentH - viewH);
    if (scrollToBottom)
    {
        chatViewport.setViewPosition(0, maxScrollY);
    }
    else if (ensureVisibleCard != nullptr && viewH > 0)
    {
        int targetY = juce::jlimit(0, maxScrollY, prevScrollY);
        const int cardTop = ensureVisibleCard->getY();
        const int cardBottom = ensureVisibleCard->getBottom();
        if (cardBottom > targetY + viewH)
            targetY = juce::jlimit(0, maxScrollY, cardBottom - viewH + 6);
        else if (cardTop < targetY)
            targetY = juce::jlimit(0, maxScrollY, cardTop - 4);
        chatViewport.setViewPosition(0, targetY);
    }
    else
    {
        chatViewport.setViewPosition(0, juce::jlimit(0, maxScrollY, prevScrollY));
    }
}

juce::String PromptPanel::getLastCardHeaderText() const
{
    return chatCards.isEmpty() ? juce::String() : chatCards.getLast()->getHeaderText();
}

juce::String PromptPanel::getLastCardBodyText() const
{
    return chatCards.isEmpty() ? juce::String() : chatCards.getLast()->getBodyText();
}

juce::String PromptPanel::getLastCardBodyTextForTest() const
{
    return getLastCardBodyText();
}

int PromptPanel::getLastCardToolCount() const
{
    return chatCards.isEmpty() ? 0 : chatCards.getLast()->getToolCount();
}

bool PromptPanel::isLastCardToolsExpanded() const
{
    return !chatCards.isEmpty() && chatCards.getLast()->areToolsExpanded();
}

void PromptPanel::toggleLastCardToolsExpanded()
{
    if (!chatCards.isEmpty())
        chatCards.getLast()->setToolsExpanded(!chatCards.getLast()->areToolsExpanded());
}

juce::String PromptPanel::getLastCardPrimaryActionLabel() const
{
    return chatCards.isEmpty() ? juce::String() : chatCards.getLast()->getPrimaryActionLabel();
}

juce::String PromptPanel::getLastCardSecondaryActionLabel() const
{
    return chatCards.isEmpty() ? juce::String() : chatCards.getLast()->getSecondaryActionLabel();
}

juce::String PromptPanel::getLastCardTertiaryActionLabel() const
{
    return chatCards.isEmpty() ? juce::String() : chatCards.getLast()->getTertiaryActionLabel();
}

juce::String PromptPanel::getLastCardPrimaryButtonLabel() const
{
    return getLastCardPrimaryActionLabel();
}

juce::String PromptPanel::getLastCardSecondaryButtonLabel() const
{
    return getLastCardSecondaryActionLabel();
}

juce::String PromptPanel::getLastCardTertiaryButtonLabel() const
{
    return getLastCardTertiaryActionLabel();
}

void PromptPanel::triggerLastCardPrimaryAction()
{
    if (!chatCards.isEmpty())
        if (auto cb = chatCards.getLast()->onPrimaryAction)
            cb();
}

void PromptPanel::triggerLastCardSecondaryAction()
{
    if (!chatCards.isEmpty())
        if (auto cb = chatCards.getLast()->onSecondaryAction)
            cb();
}

void PromptPanel::triggerLastCardTertiaryAction()
{
    if (!chatCards.isEmpty())
        if (auto cb = chatCards.getLast()->onTertiaryAction)
            cb();
}

juce::String PromptPanel::getLastCardDiagnosticBadgeText() const
{
    return chatCards.isEmpty() ? juce::String() : chatCards.getLast()->getDiagnosticBadgeText();
}

bool PromptPanel::isLastCardRepairButtonVisible() const
{
    return !chatCards.isEmpty() && chatCards.getLast()->isRepairButtonVisible();
}

void PromptPanel::triggerLastCardRepairAction()
{
    if (!chatCards.isEmpty() && chatCards.getLast()->onRepairAction)
        chatCards.getLast()->onRepairAction();
}

bool PromptPanel::isLastCardRevertButtonVisible() const
{
    return !chatCards.isEmpty() && chatCards.getLast()->isRevertButtonVisible();
}

bool PromptPanel::isLastCardRevertButtonEnabled() const
{
    return !chatCards.isEmpty() && chatCards.getLast()->isRevertButtonEnabled();
}

juce::String PromptPanel::getLastCardRevertButtonLabel() const
{
    return chatCards.isEmpty() ? juce::String() : chatCards.getLast()->getRevertButtonLabel();
}

void PromptPanel::triggerLastCardRevertAction()
{
    if (!chatCards.isEmpty())
        chatCards.getLast()->triggerRevertAction();
}

int PromptPanel::getRsiProposalCardCount() const
{
    int count = 0;
    for (auto* card : chatCards)
    {
        if (card != nullptr && card->isRsiProposalCard())
            ++count;
    }
    return count;
}

juce::String PromptPanel::getLastProposalCardStatus() const
{
    for (int i = chatCards.size() - 1; i >= 0; --i)
    {
        if (chatCards[i]->isRsiProposalCard())
            return chatCards[i]->getProposalData().status;
    }
    return {};
}

juce::String PromptPanel::getLastProposalCardGenreId() const
{
    for (int i = chatCards.size() - 1; i >= 0; --i)
    {
        if (chatCards[i]->isRsiProposalCard())
            return chatCards[i]->getProposalData().genreId;
    }
    return {};
}

juce::String PromptPanel::getLastProposalCardParetoSummary() const
{
    for (int i = chatCards.size() - 1; i >= 0; --i)
    {
        if (chatCards[i]->isRsiProposalCard())
            return chatCards[i]->getProposalData().formatParetoSummary();
    }
    return {};
}

juce::StringArray PromptPanel::getLastProposalCardDiffLines() const
{
    juce::StringArray out;
    for (int i = chatCards.size() - 1; i >= 0; --i)
    {
        if (chatCards[i]->isRsiProposalCard())
        {
            for (const auto& d : chatCards[i]->getProposalData().diffLines)
                out.add(d.formatLine());
            break;
        }
    }
    return out;
}

bool PromptPanel::isLastCardCritiqueAvailable() const
{
    return !chatCards.isEmpty() && chatCards.getLast()->isCritiqueEnabled();
}

bool PromptPanel::isLastCardCritiqueExpanded() const
{
    return !chatCards.isEmpty() && chatCards.getLast()->isCritiqueExpanded();
}

void PromptPanel::setLastCardCritiqueExpanded(bool expanded)
{
    if (!chatCards.isEmpty())
        chatCards.getLast()->setCritiqueExpanded(expanded);
}

juce::StringArray PromptPanel::getLastCardCritiqueSectionChipLabels() const
{
    return chatCards.isEmpty() ? juce::StringArray() : chatCards.getLast()->getCritiqueSectionChipLabels();
}

juce::StringArray PromptPanel::getLastCardCritiqueTrackChipLabels() const
{
    return chatCards.isEmpty() ? juce::StringArray() : chatCards.getLast()->getCritiqueTrackChipLabels();
}

void PromptPanel::setLastCardCritiqueOpinionForTesting(const juce::String& markdown)
{
    if (!chatCards.isEmpty())
        chatCards.getLast()->setCritiqueOpinionText(markdown);
}

void PromptPanel::toggleLastCardCritiqueSectionForTesting(const juce::String& sectionName)
{
    if (!chatCards.isEmpty())
        chatCards.getLast()->toggleCritiqueSection(sectionName);
}

void PromptPanel::toggleLastCardCritiqueTrackForTesting(const juce::String& trackRole)
{
    if (!chatCards.isEmpty())
        chatCards.getLast()->toggleCritiqueTrack(trackRole);
}

void PromptPanel::triggerLastCardSaveCritiqueForTesting()
{
    if (!chatCards.isEmpty())
        chatCards.getLast()->triggerSaveCritique();
}

void PromptPanel::triggerLastCardRepairHighlightedForTesting()
{
    if (!chatCards.isEmpty())
        chatCards.getLast()->triggerRepairHighlighted();
}

//==============================================================================
void PromptPanel::showHistoryPopup()
{
    juce::PopupMenu menu;
    auto prompts = historyManager.getRecentPrompts(15);
    
    if (prompts.empty())
    {
        menu.addItem(-1, "(No prompt history)", false, false);
    }
    else
    {
        auto favorites = historyManager.getFavorites();
        if (!favorites.empty())
        {
            menu.addSectionHeader("Favorites");
            for (int i = 0; i < (int)favorites.size() && i < 5; i++)
            {
                juce::String displayText = favorites[i].prompt;
                if (displayText.length() > 48)
                    displayText = displayText.substring(0, 45) + "...";
                menu.addItem(100 + i, "* " + displayText);
            }
            menu.addSeparator();
        }
        
        menu.addSectionHeader("Recent Prompts");
        for (int i = 0; i < (int)prompts.size(); i++)
        {
            juce::String displayText = prompts[i].prompt;
            if (displayText.length() > 48)
                displayText = displayText.substring(0, 45) + "...";
            if (prompts[i].bpm > 0)
                displayText += " (" + juce::String(prompts[i].bpm) + " BPM)";
            menu.addItem(200 + i, displayText);
        }
        
        menu.addSeparator();
        menu.addItem(999, "Clear History");
    }
    
    juce::Component::SafePointer<PromptPanel> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&historyButton),
        [safeThis, prompts](int result) {
            if (safeThis == nullptr || result <= 0)
                return;
            if (result == 999)
            {
                safeThis->historyManager.clearHistory();
            }
            else if (result >= 100 && result < 200)
            {
                auto favorites = safeThis->historyManager.getFavorites();
                int idx = result - 100;
                if (idx >= 0 && idx < (int)favorites.size())
                    safeThis->promptSelected(favorites[idx]);
            }
            else if (result >= 200 && result < 999)
            {
                int idx = result - 200;
                if (idx >= 0 && idx < (int)prompts.size())
                    safeThis->promptSelected(prompts[idx]);
            }
        });
}

//==============================================================================
void PromptPanel::paint(juce::Graphics& g)
{
    g.setColour(AppColours::surface);
    g.fillRoundedRectangle(getLocalBounds().toFloat(), 8.0f);
    
    if (isDragOver)
    {
        g.setColour(AppColours::accent);
        g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(1.5f), 8.0f, 3.0f);
        g.setColour(AppColours::accent.withAlpha(0.12f));
        g.fillRoundedRectangle(getLocalBounds().toFloat().reduced(2.0f), 8.0f);
        g.setColour(AppColours::accent);
        g.setFont(juce::Font(15.0f, juce::Font::bold));
        g.drawText("Drop audio file to analyze", getLocalBounds(), juce::Justification::centred);
        return;
    }

    g.setColour(AppColours::border);
    g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(0.5f), 8.0f, 1.0f);

    if (collapsed)
    {
        g.saveState();
        const float cx = (float)getWidth() * 0.5f;
        const float cy = (float)getHeight() * 0.5f + 16.0f;
        g.addTransform(juce::AffineTransform::rotation(-juce::MathConstants<float>::halfPi, cx, cy));
        g.setColour(AppColours::textSecondary);
        g.setFont(juce::Font(12.0f, juce::Font::bold));
        g.drawText("APOLLO AGENT", (int)(cx - 70.0f), (int)(cy - 10.0f), 140, 20, juce::Justification::centred);
        g.restoreState();
        return;
    }

    // Header separator
    const int headerH = (viewMode == ViewMode::Chat) ? 72 : 42;
    g.setColour(AppColours::border.withAlpha(0.75f));
    g.drawHorizontalLine(headerH, 8.0f, (float)getWidth() - 8.0f);
}

void PromptPanel::mouseDown(const juce::MouseEvent& event)
{
    juce::ignoreUnused(event);
    if (collapsed)
        setCollapsed(false);
}

void PromptPanel::resized()
{
    auto bounds = getLocalBounds();

    if (collapsed)
    {
        for (int i = 0; i < getNumChildComponents(); ++i)
            getChildComponent(i)->setVisible(false);

        if (collapseButton != nullptr)
        {
            collapseButton->setVisible(true);
            collapseButton->setBounds(bounds.reduced(3, 6).removeFromTop(28));
        }
        return;
    }

    auto fitComboWidth = [](const juce::ComboBox& box, int minW, int maxW) -> int {
        const juce::String text = box.getText();
        const int measured = juce::Font(13.0f).getStringWidth(text) + 32;
        return juce::jlimit(minW, juce::jmax(minW, maxW), measured);
    };

    const bool isChat = (viewMode == ViewMode::Chat);

    // Top Header Row 1 (40 px): [Mode v] [Provider v] ... [<<]
    auto headerRow1 = bounds.removeFromTop(40).reduced(8, 6);
    if (collapseButton != nullptr)
    {
        collapseButton->setVisible(true);
        collapseButton->setBounds(headerRow1.removeFromRight(28));
        headerRow1.removeFromRight(4);
    }

    modeCombo.setVisible(true);
    providerCombo.setVisible(true);

    const int modeW = fitComboWidth(modeCombo, 64, juce::jmin(96, headerRow1.getWidth() / 2));
    modeCombo.setBounds(headerRow1.removeFromLeft(modeW));
    headerRow1.removeFromLeft(6);
    providerCombo.setBounds(headerRow1);

    // Top Header Row 2 in Chat mode (32 px): [Agency: Ask|1-Click|Auto] [Threads] [Settings]
    agencyCombo.setVisible(isChat);
    threadsButton.setVisible(isChat);
    settingsButton.setVisible(isChat);
    contextChipButton.setVisible(isChat);

    if (isChat)
    {
        auto headerRow2 = bounds.removeFromTop(32).reduced(8, 3);
        settingsButton.setBounds(headerRow2.removeFromRight(64));
        headerRow2.removeFromRight(4);
        threadsButton.setBounds(headerRow2.removeFromRight(62));
        headerRow2.removeFromRight(6);
        agencyCombo.setBounds(headerRow2);
    }

    auto body = bounds.reduced(8, 5);

    // Status row anchored at bottom in both modes
    auto statusRow = body.removeFromBottom(18);
    generationStatusLabel.setVisible(true);
    generationDetailLabel.setVisible(true);
    generationStatusLabel.setBounds(statusRow.removeFromLeft(110));
    generationDetailLabel.setBounds(statusRow);
    body.removeFromBottom(3);

    // Toggle visibility of mode-specific components
    chatViewport.setVisible(isChat);
    if (composerResizeHandle != nullptr)
        composerResizeHandle->setVisible(isChat);
    barsPillCombo.setVisible(isChat);
    takesPillCombo.setVisible(isChat);
    excludeToggleButton.setVisible(isChat);
    askAgentButton.setVisible(isChat);

    promptLabel.setVisible(!isChat);
    durationLabel.setVisible(!isChat);
    durationSlider.setVisible(!isChat);
    takesLabel.setVisible(!isChat);
    takesSlider.setVisible(!isChat);
    quickTagsLabel.setVisible(!isChat);
    for (auto* btn : quickTagButtons)
        btn->setVisible(!isChat);

    promptInput.setVisible(true);
    analyzeButton.setVisible(true);
    historyButton.setVisible(true);
    generateButton.setVisible(!isGenerating);
    cancelButton.setVisible(isGenerating);

    if (isChat)
    {
        // Primary Action Row: [Ask Agent / Stop] [Generate / Cancel]
        auto actionRow = body.removeFromBottom(30);
        const int askW = juce::jmax(86, (actionRow.getWidth() - 6) * 42 / 100);
        askAgentButton.setButtonText(isAgentStreaming ? "Stop" : "Ask Agent");
        askAgentButton.setBounds(actionRow.removeFromLeft(askW));
        actionRow.removeFromLeft(6);
        generateButton.setBounds(actionRow);
        cancelButton.setBounds(actionRow);

        body.removeFromBottom(4);

        const int barsW = fitComboWidth(barsPillCombo, 114, 156);
        const int takesW = fitComboWidth(takesPillCombo, 68, 96);
        const int exclW = 62;
        const int histW = 58;
        const int analyzeW = 64;
        const int singleRowNeeded = barsW + 4 + takesW + 8 + exclW + 4 + histW + 4 + analyzeW;
        const bool singleToolbarRow = (body.getWidth() >= singleRowNeeded);
        const int toolbarTotalH = singleToolbarRow ? 24 : (24 + 4 + 24);
        const int excludeH = showExcludeInChat ? 30 : 0;
        const int contextChipH = 24;
        const int handleH = 10;

        const int maxInputH = juce::jmax(52, body.getHeight() - toolbarTotalH - excludeH - contextChipH - handleH - 12 - 110);
        const int inputH = juce::jlimit(52, maxInputH, composerInputHeight);

        promptInput.setBounds(body.removeFromBottom(inputH));
        body.removeFromBottom(4);

        // Toggleable auto-attached Session Context chip directly above prompt composer
        contextChipButton.setBounds(body.removeFromBottom(21));
        body.removeFromBottom(4);

        if (showExcludeInChat)
        {
            negativePromptLabel.setVisible(false);
            negativePromptInput.setVisible(true);
            negativePromptInput.setBounds(body.removeFromBottom(24));
            body.removeFromBottom(4);
        }
        else
        {
            negativePromptLabel.setVisible(false);
            negativePromptInput.setVisible(false);
        }

        if (singleToolbarRow)
        {
            auto toolbarRow = body.removeFromBottom(24);
            barsPillCombo.setBounds(toolbarRow.removeFromLeft(barsW));
            toolbarRow.removeFromLeft(4);
            takesPillCombo.setBounds(toolbarRow.removeFromLeft(takesW));

            analyzeButton.setBounds(toolbarRow.removeFromRight(analyzeW));
            toolbarRow.removeFromRight(4);
            historyButton.setBounds(toolbarRow.removeFromRight(histW));
            toolbarRow.removeFromRight(4);
            excludeToggleButton.setBounds(toolbarRow.removeFromRight(exclW));
        }
        else
        {
            auto toolsRow = body.removeFromBottom(24);
            const int gap = 4;
            const int thirdTools = (toolsRow.getWidth() - gap * 2) / 3;
            excludeToggleButton.setBounds(toolsRow.removeFromLeft(thirdTools));
            toolsRow.removeFromLeft(gap);
            historyButton.setBounds(toolsRow.removeFromLeft(thirdTools));
            toolsRow.removeFromLeft(gap);
            analyzeButton.setBounds(toolsRow);
            body.removeFromBottom(4);

            auto pillRow = body.removeFromBottom(24);
            barsPillCombo.setBounds(pillRow.removeFromLeft(barsW));
            pillRow.removeFromLeft(4);
            takesPillCombo.setBounds(pillRow.removeFromLeft(takesW));
        }

        body.removeFromBottom(2);

        if (composerResizeHandle != nullptr)
            composerResizeHandle->setBounds(body.removeFromBottom(handleH));

        body.removeFromBottom(2);

        chatViewport.setBounds(body);
        layoutChatCards(false);
    }
    else
    {
        // Builder mode -- structured studio form
        negativePromptLabel.setVisible(true);
        negativePromptInput.setVisible(true);

        promptLabel.setBounds(body.removeFromTop(20));
        body.removeFromTop(4);

        const int reserved = 18 + 26 + 26 + 26 + 18 + 54 + 68 + 56;
        const int promptH = juce::jmax(64, body.getHeight() - reserved);
        promptInput.setBounds(body.removeFromTop(promptH));
        body.removeFromTop(8);

        quickTagsLabel.setBounds(body.removeFromTop(18));
        body.removeFromTop(4);
        auto chipArea = body.removeFromTop(54);
        const int cols = 2;
        const int chipH = 24;
        const int chipGap = 4;
        const int chipW = (chipArea.getWidth() - chipGap) / cols;
        for (int i = 0; i < quickTagButtons.size() && i < 4; ++i)
        {
            int r = i / cols;
            int c = i % cols;
            quickTagButtons[i]->setBounds(chipArea.getX() + c * (chipW + chipGap),
                                          chipArea.getY() + r * (chipH + chipGap),
                                          chipW, chipH);
        }
        for (int i = 4; i < quickTagButtons.size(); ++i)
            quickTagButtons[i]->setVisible(false);

        body.removeFromTop(8);

        negativePromptLabel.setBounds(body.removeFromTop(18));
        body.removeFromTop(2);
        negativePromptInput.setBounds(body.removeFromTop(26));
        body.removeFromTop(8);

        auto durRow = body.removeFromTop(26);
        durationLabel.setBounds(durRow.removeFromLeft(62));
        durationSlider.setBounds(durRow);
        body.removeFromTop(6);

        auto takesRow = body.removeFromTop(26);
        takesLabel.setBounds(takesRow.removeFromLeft(62));
        takesSlider.setBounds(takesRow);
        body.removeFromTop(10);

        auto primaryRow = body.removeFromTop(32);
        generateButton.setBounds(primaryRow);
        cancelButton.setBounds(primaryRow);
        body.removeFromTop(6);

        auto auxRow = body.removeFromTop(26);
        const int halfAux = (auxRow.getWidth() - 6) / 2;
        historyButton.setBounds(auxRow.removeFromLeft(halfAux));
        auxRow.removeFromLeft(6);
        analyzeButton.setBounds(auxRow);
    }
}

//==============================================================================
juce::String PromptPanel::getPromptText() const
{
    return promptInput.getText();
}

juce::String PromptPanel::getNegativePromptText() const
{
    return negativePromptInput.getText();
}

juce::String PromptPanel::getCombinedPrompt() const
{
    juce::String combined = promptInput.getText().trim();
    if (combined.isEmpty())
        combined = lastActivePrompt;

    juce::String negative = negativePromptInput.getText().trim();
    if (negative.isNotEmpty())
        combined += " negative prompt: " + negative;
    
    return combined;
}

void PromptPanel::setPromptText(const juce::String& text)
{
    promptInput.setText(text);
    if (text.trim().isNotEmpty())
        lastActivePrompt = text.trim();
}

void PromptPanel::appendToPrompt(const juce::String& text)
{
    juce::String current = promptInput.getText();
    if (current.isNotEmpty() && !current.endsWithChar(' '))
        current += " ";
    promptInput.setText(current + text);
}

void PromptPanel::setNegativePromptText(const juce::String& text)
{
    negativePromptInput.setText(text);
}

void PromptPanel::setGenerateEnabled(bool enabled)
{
    generateButton.setEnabled(enabled && isConnected && !isGenerating);
}

//==============================================================================
void PromptPanel::promptSelected(const PromptEntry& entry)
{
    setPromptText(entry.prompt);
    if (entry.bpm > 0)
        appState.setBPM(entry.bpm);
    if (entry.key.isNotEmpty())
        appState.setKey(entry.key);
}

//==============================================================================
void PromptPanel::onNewProjectCreated()
{
    const bool keepAttached = sessionContext.attached;
    sessionContext = SessionContextSnapshot();
    sessionContext.attached = keepAttached;
    threadsLoadedFromProjectFile = true;
    reloadThreadsFromProjectState();
}

void PromptPanel::onProjectLoaded(const juce::File& file)
{
    juce::ignoreUnused(file);
    const bool keepAttached = sessionContext.attached;
    sessionContext = SessionContextSnapshot();
    sessionContext.attached = keepAttached;
    threadsLoadedFromProjectFile = true;
    reloadThreadsFromProjectState();
}

void PromptPanel::onGenerationStarted()
{
    juce::Component::SafePointer<PromptPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis] {
        if (safeThis == nullptr)
            return;
        safeThis->isGenerating = true;
        safeThis->hasAck = false;
        safeThis->generateButton.setVisible(false);
        safeThis->cancelButton.setVisible(!safeThis->collapsed);
        safeThis->promptInput.setEnabled(false);
        safeThis->negativePromptInput.setEnabled(false);
        safeThis->durationSlider.setEnabled(false);
        safeThis->barsPillCombo.setEnabled(false);
        safeThis->takesPillCombo.setEnabled(false);
        safeThis->askAgentButton.setEnabled(false);
        safeThis->updateGenerationStatus("Generating", "Waiting for backend...");
    });
}

void PromptPanel::onGenerationProgress(const GenerationProgress& progress)
{
    lastProgress = progress;
    if (!hasAck)
    {
        hasAck = true;
        updateGenerationStatus("Active", progress.message.isNotEmpty() ? progress.message : "Generation started");
        return;
    }

    juce::String detail = progress.stepName;
    if (progress.progress > 0.0f)
        detail += " (" + juce::String((int)(progress.progress * 100.0f)) + "%)";
    if (progress.message.isNotEmpty())
        detail += " - " + progress.message;
    updateGenerationStatus("Generating", detail);
}

void PromptPanel::onGenerationCompleted(const juce::File& outputFile)
{
    juce::Component::SafePointer<PromptPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis, outputFile] {
        if (safeThis == nullptr)
            return;
        safeThis->isGenerating = false;
        juce::String detail = outputFile.existsAsFile()
            ? ("Saved: " + outputFile.getFileName())
            : "Generation finished";
        safeThis->updateGenerationStatus("Complete", detail);
        
        safeThis->generateButton.setVisible(!safeThis->collapsed);
        safeThis->generateButton.setEnabled(true);
        safeThis->generateButton.setButtonText(safeThis->isConnected ? "Generate" : "Generate (Offline)");
        safeThis->cancelButton.setVisible(false);
        
        safeThis->promptInput.setEnabled(true);
        safeThis->negativePromptInput.setEnabled(true);
        safeThis->durationSlider.setEnabled(true);
        safeThis->barsPillCombo.setEnabled(true);
        safeThis->takesPillCombo.setEnabled(true);
        safeThis->askAgentButton.setEnabled(true);

        const bool hasOverride = safeThis->pendingCompletionCardTitle.isNotEmpty()
                              || safeThis->pendingCompletionCardBody.isNotEmpty()
                              || safeThis->pendingCompletionCardShowRevert;
        const bool showRevertBtn = safeThis->pendingCompletionCardShowRevert;
        const juce::String cardTitle = hasOverride
            ? (safeThis->pendingCompletionCardTitle.isNotEmpty()
                   ? safeThis->pendingCompletionCardTitle
                   : juce::String("Section Regenerated"))
            : juce::String("Generation Complete (Apollo Music Engine)");
        const juce::String cardBody = hasOverride
            ? (safeThis->pendingCompletionCardBody.isNotEmpty()
                   ? safeThis->pendingCompletionCardBody
                   : detail)
            : (detail + "\nType a follow-up to refine, or generate another variation.");
        safeThis->pendingCompletionCardTitle.clear();
        safeThis->pendingCompletionCardBody.clear();
        safeThis->pendingCompletionCardShowRevert = false;

        if (hasOverride)
            safeThis->updateGenerationStatus("Regenerated", cardBody);

        if (safeThis->viewMode == ViewMode::Chat)
        {
            safeThis->addSystemCard(cardTitle,
                                    cardBody,
                                    hasOverride ? juce::String() : safeThis->lastActivePrompt,
                                    hasOverride ? juce::String() : juce::String("New Variation"),
                                    true);
            if (!safeThis->chatCards.isEmpty())
            {
                auto* genCard = safeThis->chatCards.getLast();
                genCard->onLayoutChanged = [safeThis]() {
                    if (safeThis != nullptr)
                        safeThis->layoutChatCards(false);
                };
                if (showRevertBtn)
                {
                    genCard->enableRevertRegenerationButton([safeThis]() {
                        if (safeThis != nullptr && safeThis->onRevertRegenerationRequested)
                            safeThis->onRevertRegenerationRequested();
                    });
                }
                safeThis->wireCritiqueControlsOnCard(genCard, safeThis->appState.getGenre());
                safeThis->layoutChatCards(true);
            }
        }
        safeThis->updateContextChipAppearance();
        safeThis->repaint();
    });
}

void PromptPanel::onGenerationError(const juce::String& error)
{
    auto apply = [this, error] {
        isGenerating = false;
        juce::String detail = error.isNotEmpty() ? error : "Generation failed or cancelled";
        updateGenerationStatus("Error", detail);
        
        generateButton.setVisible(!collapsed);
        generateButton.setEnabled(true);
        generateButton.setButtonText(isConnected ? "Generate" : "Generate (Offline)");
        cancelButton.setVisible(false);
        
        promptInput.setEnabled(true);
        negativePromptInput.setEnabled(true);
        durationSlider.setEnabled(true);
        barsPillCombo.setEnabled(true);
        takesPillCombo.setEnabled(true);
        askAgentButton.setEnabled(true);
        repaint();
    };

    if (juce::MessageManager::existsAndIsCurrentThread())
    {
        apply();
        return;
    }

    juce::Component::SafePointer<PromptPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis, error] {
        if (safeThis != nullptr)
            safeThis->onGenerationError(error);
    });
}

void PromptPanel::onConnectionStatusChanged(bool connected)
{
    auto apply = [this, connected]() {
        isConnected = connected;
        rsiBridgeClient.setNetworkEnabled(connected);
        generateButton.setEnabled(!isGenerating);
        generateButton.setButtonText(connected ? "Generate" : "Generate (Offline)");
        if (!connected && !isGenerating)
            updateGenerationStatus("Offline", "Server not connected");
        else if (connected && !isGenerating)
            updateGenerationStatus("Ready", "Connected to backend");
    };

    if (juce::MessageManager::existsAndIsCurrentThread())
    {
        apply();
        return;
    }

    juce::Component::SafePointer<PromptPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis, connected] {
        if (safeThis == nullptr)
            return;
        safeThis->isConnected = connected;
        safeThis->rsiBridgeClient.setNetworkEnabled(connected);
        safeThis->generateButton.setEnabled(!safeThis->isGenerating);
        safeThis->generateButton.setButtonText(connected ? "Generate" : "Generate (Offline)");
        if (!connected && !safeThis->isGenerating)
            safeThis->updateGenerationStatus("Offline", "Server not connected");
        else if (connected && !safeThis->isGenerating)
            safeThis->updateGenerationStatus("Ready", "Connected to backend");
    });
}

void PromptPanel::onSessionContextChanged()
{
    if (juce::MessageManager::existsAndIsCurrentThread())
    {
        updateContextChipAppearance();
        return;
    }
    juce::Component::SafePointer<PromptPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis] {
        if (safeThis != nullptr)
            safeThis->updateContextChipAppearance();
    });
}

void PromptPanel::onTransportBpmChanged(int newBpm)
{
    if (durationExplicitlySelected && selectedDurationSeconds > 0.0 && newBpm >= 40 && newBpm <= 240)
    {
        const auto [num, den] = extractPromptTimeSignature(promptInput.getText(), appState.getGenre());
        const int recomputedBars = computeBarsFromDuration(selectedDurationSeconds, (double)newBpm, num, den, 4);
        if (recomputedBars != appState.getDurationBars())
        {
            appState.setDurationBars(recomputedBars);
            durationSlider.setValue(recomputedBars, juce::dontSendNotification);
        }
    }
    onSessionContextChanged();
}

void PromptPanel::updateGenerationStatus(const juce::String& status, const juce::String& detail)
{
    auto apply = [this, status, detail] {
        const juce::String cleanStatus = sanitizeSingleLineStatus(status, 24);
        const juce::String cleanDetail = sanitizeSingleLineStatus(detail, 64);
        const juce::String fullTooltip = "Status: " + status + (detail.isNotEmpty() ? ("\n" + detail) : juce::String());

        generationStatusLabel.setText("Status: " + cleanStatus, juce::dontSendNotification);
        generationDetailLabel.setText(cleanDetail.isNotEmpty() ? cleanDetail : " ", juce::dontSendNotification);
        generationStatusLabel.setTooltip(fullTooltip);
        generationDetailLabel.setTooltip(fullTooltip);

        if (cleanStatus.equalsIgnoreCase("Error"))
            generationStatusLabel.setColour(juce::Label::textColourId, AppColours::error);
        else if (cleanStatus.equalsIgnoreCase("Complete") || cleanStatus.equalsIgnoreCase("Ready") || cleanStatus.equalsIgnoreCase("Saved"))
            generationStatusLabel.setColour(juce::Label::textColourId, AppColours::success);
        else
            generationStatusLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    };

    if (juce::MessageManager::existsAndIsCurrentThread())
    {
        apply();
        return;
    }

    juce::Component::SafePointer<PromptPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis, status, detail] {
        if (safeThis != nullptr)
            safeThis->updateGenerationStatus(status, detail);
    });
}

//==============================================================================
void PromptPanel::addListener(Listener* listener)
{
    listeners.add(listener);
}

void PromptPanel::removeListener(Listener* listener)
{
    listeners.remove(listener);
}

//==============================================================================
bool PromptPanel::isInterestedInFileDrag(const juce::StringArray& files)
{
    for (const auto& path : files)
    {
        if (isAudioFile(juce::File(path)))
            return true;
    }
    return false;
}

void PromptPanel::fileDragEnter(const juce::StringArray&, int, int)
{
    isDragOver = true;
    repaint();
}

void PromptPanel::fileDragExit(const juce::StringArray&)
{
    isDragOver = false;
    repaint();
}

void PromptPanel::filesDropped(const juce::StringArray& files, int, int)
{
    isDragOver = false;
    repaint();
    
    for (const auto& path : files)
    {
        juce::File file(path);
        if (isAudioFile(file) && file.existsAsFile())
        {
            listeners.call(&PromptPanel::Listener::analyzeFileRequested, file);
            break;
        }
    }
}

bool PromptPanel::isAudioFile(const juce::File& file) const
{
    auto ext = file.getFileExtension().toLowerCase();
    return ext == ".wav" || ext == ".mp3" || ext == ".flac"
        || ext == ".aiff" || ext == ".aif" || ext == ".ogg"
        || ext == ".m4a" || ext == ".mid" || ext == ".midi";
}

void PromptPanel::showAnalyzeUrlDialog()
{
    auto* dialog = new juce::AlertWindow("Analyze URL",
        "Enter a URL to analyze (YouTube, SoundCloud, etc.)",
        juce::MessageBoxIconType::QuestionIcon,
        this);
    
    dialog->addTextEditor("url", "", "URL:");
    dialog->addButton("Analyze", 1, juce::KeyPress(juce::KeyPress::returnKey));
    dialog->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    
    juce::Component::SafePointer<PromptPanel> safeThis(this);
    dialog->enterModalState(true, juce::ModalCallbackFunction::create(
        [safeThis, dialog](int result) {
            if (safeThis != nullptr && result == 1)
            {
                auto url = dialog->getTextEditorContents("url").trim();
                if (url.isNotEmpty())
                    safeThis->listeners.call(&PromptPanel::Listener::analyzeUrlRequested, url);
            }
            delete dialog;
        }), true);
}
