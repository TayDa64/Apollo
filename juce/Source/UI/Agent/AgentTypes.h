/*
  ==============================================================================

    AgentTypes.h

    Modular Slice 1 data contracts for Apollo's Producer Agent Rail:
    - Agency modes (Ask | 1-Click | Auto)
    - Toggleable SessionContextSnapshot (BPM, key, tracks, selected clip, browser URL)
    - Collapsible ToolActivityItem pills
    - Clickable / undoable AgentActionCardData
    - Privacy-first TokenUsageInfo & live AgentStreamChunk

  ==============================================================================
*/

#pragma once

#include <juce_core/juce_core.h>
#include <vector>

//==============================================================================
enum class AgencyMode
{
    Ask = 1,
    OneClick = 2,
    Auto = 3
};

inline juce::String agencyModeToWireString(AgencyMode mode)
{
    switch (mode)
    {
        case AgencyMode::Ask:      return "ask";
        case AgencyMode::Auto:     return "auto";
        case AgencyMode::OneClick:
        default:                   return "one_click";
    }
}

inline AgencyMode agencyModeFromWireString(const juce::String& raw)
{
    const auto norm = raw.trim().toLowerCase().replaceCharacter('-', '_');
    if (norm == "ask" || norm == "confirm")
        return AgencyMode::Ask;
    if (norm == "auto" || norm == "autopilot")
        return AgencyMode::Auto;
    return AgencyMode::OneClick;
}

inline juce::String agencyModeToDisplayName(AgencyMode mode)
{
    switch (mode)
    {
        case AgencyMode::Ask:      return "Ask";
        case AgencyMode::Auto:     return "Auto";
        case AgencyMode::OneClick:
        default:                   return "1-Click";
    }
}

//==============================================================================
struct DawActionSpec
{
    juce::String actionId;
    juce::String toolName;
    juce::String category; // transport | mixer | fx | midi
    juce::String target;
    juce::String summary;
    juce::var params;      // JSON object

    static DawActionSpec fromVar(const juce::var& v)
    {
        DawActionSpec spec;
        if (auto* obj = v.getDynamicObject())
        {
            spec.actionId = obj->getProperty("action_id").toString();
            spec.toolName = obj->getProperty("tool_name").toString().trim().toLowerCase();
            spec.category = obj->getProperty("category").toString().trim().toLowerCase();
            spec.target = obj->getProperty("target").toString();
            spec.summary = obj->getProperty("summary").toString();
            auto p = obj->getProperty("params");
            if (p.isObject())
                spec.params = p;
        }
        return spec;
    }

    juce::var toVar() const
    {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("action_id", actionId);
        obj->setProperty("tool_name", toolName);
        obj->setProperty("category", category);
        obj->setProperty("target", target);
        obj->setProperty("summary", summary);
        if (params.isObject())
            obj->setProperty("params", params);
        else
            obj->setProperty("params", juce::var(new juce::DynamicObject()));
        return juce::var(obj.get());
    }
};

//==============================================================================
struct SessionContextSnapshot
{
    bool attached = true;
    int bpm = 0;
    int referenceBpm = 0;
    juce::String key;
    juce::String genre;
    int bars = 8;
    double durationSeconds = 0.0;
    bool vocalPocket = false;
    int numTakes = 1;
    juce::StringArray trackNames;
    juce::String selectedClip;
    juce::String activeBrowserUrl;
    juce::String projectName;
    juce::var dawState; // Optional structured Slice 2 DAW state snapshot

    juce::var toJsonVar() const
    {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("attached", attached);
        obj->setProperty("bpm", bpm);
        if (referenceBpm >= 40)
            obj->setProperty("reference_bpm", referenceBpm);
        obj->setProperty("key", key);
        obj->setProperty("genre", genre);
        obj->setProperty("bars", bars);
        if (durationSeconds > 0.0)
            obj->setProperty("duration_seconds", durationSeconds);
        if (vocalPocket)
            obj->setProperty("vocal_pocket", true);
        obj->setProperty("num_takes", numTakes);
        obj->setProperty("selected_clip", selectedClip);
        obj->setProperty("active_browser_url", activeBrowserUrl);
        obj->setProperty("project_name", projectName);

        juce::Array<juce::var> tracksArr;
        for (const auto& t : trackNames)
            if (t.isNotEmpty())
                tracksArr.add(t);
        obj->setProperty("tracks", tracksArr);
        if (dawState.isObject())
            obj->setProperty("daw_state", dawState);
        return juce::var(obj.get());
    }

    juce::String formatChipLabel() const
    {
        if (!attached)
            return "Context: Detached (click to attach)";

        juce::StringArray parts;
        if (bpm > 0)
        {
            juce::String bpmText = juce::String(bpm) + " BPM";
            if (referenceBpm >= 40 && referenceBpm != bpm)
                bpmText += " (was " + juce::String(referenceBpm) + ")";
            parts.add(bpmText);
        }
        if (key.isNotEmpty())
            parts.add(key);
        if (trackNames.size() > 0)
            parts.add(juce::String(trackNames.size()) + (trackNames.size() == 1 ? " track" : " tracks"));
        if (selectedClip.isNotEmpty())
            parts.add("Clip: " + selectedClip.substring(0, 16));
        if (activeBrowserUrl.isNotEmpty())
            parts.add("Web");
        if (vocalPocket)
            parts.add("Vocal Pocket");

        if (parts.isEmpty())
            return "Context: Attached (Session)";
        return "Context: " + parts.joinIntoString(" | ");
    }
};

//==============================================================================
struct ToolActivityItem
{
    juce::String toolCallId;
    juce::String title;
    juce::String name;
    juce::String kind = "tool";
    juce::String status = "completed"; // pending | running | completed | error | denied
    juce::String summary;
    int elapsedMs = 0;

    static ToolActivityItem fromVar(const juce::var& v)
    {
        ToolActivityItem item;
        if (auto* obj = v.getDynamicObject())
        {
            item.toolCallId = obj->getProperty("tool_call_id").toString();
            item.title = obj->getProperty("title").toString();
            item.name = obj->getProperty("name").toString();
            item.kind = obj->getProperty("kind").toString();
            item.status = obj->getProperty("status").toString();
            item.summary = obj->getProperty("summary").toString();
            item.elapsedMs = (int)obj->getProperty("elapsed_ms");
            if (item.title.isEmpty())
                item.title = item.name.isNotEmpty() ? item.name : "Tool";
            if (item.status.isEmpty())
                item.status = "completed";
        }
        return item;
    }

    juce::var toVar() const
    {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("tool_call_id", toolCallId);
        obj->setProperty("title", title);
        obj->setProperty("name", name);
        obj->setProperty("kind", kind);
        obj->setProperty("status", status);
        obj->setProperty("summary", summary);
        obj->setProperty("elapsed_ms", elapsedMs);
        return juce::var(obj.get());
    }
};

//==============================================================================
struct AgentActionCardData
{
    juce::String actionId;
    juce::String actionType = "generate"; // generate | regenerate | set_bpm | apply_prompt
    juce::String label = "Generate This";
    juce::String description;
    juce::String prompt;
    juce::String negativePrompt;
    juce::String genre;
    int bpm = 0;
    int bars = 0;
    bool requiresConfirmation = false;
    bool undoable = true;

    static AgentActionCardData fromVar(const juce::var& v)
    {
        AgentActionCardData card;
        if (auto* obj = v.getDynamicObject())
        {
            card.actionId = obj->getProperty("action_id").toString();
            card.actionType = obj->getProperty("action_type").toString();
            card.label = obj->getProperty("label").toString();
            card.description = obj->getProperty("description").toString();
            card.requiresConfirmation = (bool)obj->getProperty("requires_confirmation");
            if (obj->hasProperty("undoable"))
                card.undoable = (bool)obj->getProperty("undoable");

            if (auto* params = obj->getProperty("params").getDynamicObject())
            {
                card.prompt = params->getProperty("prompt").toString();
                card.negativePrompt = params->getProperty("negative_prompt").toString();
                card.genre = params->getProperty("genre").toString();
                card.bpm = (int)params->getProperty("bpm");
                card.bars = (int)params->getProperty("bars");
            }
        }
        return card;
    }

    juce::var toVar() const
    {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("action_id", actionId);
        obj->setProperty("action_type", actionType);
        obj->setProperty("label", label);
        obj->setProperty("description", description);
        obj->setProperty("requires_confirmation", requiresConfirmation);
        obj->setProperty("undoable", undoable);

        juce::DynamicObject::Ptr params = new juce::DynamicObject();
        params->setProperty("prompt", prompt);
        params->setProperty("negative_prompt", negativePrompt);
        params->setProperty("genre", genre);
        params->setProperty("bpm", bpm);
        params->setProperty("bars", bars);
        obj->setProperty("params", juce::var(params.get()));
        return juce::var(obj.get());
    }
};

//==============================================================================
struct TokenUsageInfo
{
    juce::String providerId;
    juce::String acpHostId;
    juce::String modelId;
    int inputTokens = 0;
    int outputTokens = 0;
    int cachedTokens = 0;
    int reasoningTokens = 0;
    int totalTokens = 0;
    double estimatedCostUsd = 0.0;
    int latencyMs = 0;
    bool estimated = false;

    static TokenUsageInfo fromVar(const juce::var& v)
    {
        TokenUsageInfo u;
        if (auto* obj = v.getDynamicObject())
        {
            u.providerId = obj->getProperty("provider_id").toString();
            u.acpHostId = obj->getProperty("acp_host_id").toString();
            u.modelId = obj->getProperty("model_id").toString();
            u.inputTokens = (int)obj->getProperty("input_tokens");
            u.outputTokens = (int)obj->getProperty("output_tokens");
            u.cachedTokens = (int)obj->getProperty("cached_tokens");
            u.reasoningTokens = (int)obj->getProperty("reasoning_tokens");
            u.totalTokens = (int)obj->getProperty("total_tokens");
            u.estimatedCostUsd = (double)obj->getProperty("estimated_cost_usd");
            u.latencyMs = (int)obj->getProperty("latency_ms");
            u.estimated = (bool)obj->getProperty("estimated");
            if (u.totalTokens <= 0)
                u.totalTokens = u.inputTokens + u.outputTokens + u.reasoningTokens;
        }
        return u;
    }

    juce::String formatCompactBadge() const
    {
        if (totalTokens <= 0 && inputTokens <= 0 && outputTokens <= 0)
            return {};
        juce::String badge;
        if (estimated)
            badge << "~";
        badge << juce::String(totalTokens) << " tok ("
              << juce::String(inputTokens) << " in / "
              << juce::String(outputTokens) << " out)";
        if (estimatedCostUsd > 0.00001)
            badge << " | $" << juce::String(estimatedCostUsd, 4);
        return badge;
    }
};

//==============================================================================
struct AuthMethodInfo
{
    juce::String id;
    juce::String name;
    juce::String description;
    juce::String kind; // "agent" | "terminal" | "api_key"
    juce::String command;
    juce::StringArray args;

    static AuthMethodInfo fromVar(const juce::var& v)
    {
        AuthMethodInfo m;
        if (auto* obj = v.getDynamicObject())
        {
            m.id = obj->getProperty("id").toString();
            m.name = obj->getProperty("name").toString();
            m.description = obj->getProperty("description").toString();
            m.kind = obj->getProperty("kind").toString();
            m.command = obj->getProperty("command").toString();
            if (auto* arr = obj->getProperty("args").getArray())
            {
                for (const auto& item : *arr)
                    m.args.add(item.toString());
            }
        }
        return m;
    }

    juce::var toVar() const
    {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("id", id);
        obj->setProperty("name", name);
        obj->setProperty("description", description);
        obj->setProperty("kind", kind);
        obj->setProperty("command", command);
        juce::Array<juce::var> argsArr;
        for (const auto& a : args)
            argsArr.add(a);
        obj->setProperty("args", argsArr);
        return juce::var(obj.get());
    }
};

//==============================================================================
struct AgentStreamChunk
{
    juce::String requestId;
    juce::String threadId = "default";
    juce::String providerId;
    int seq = 0;
    juce::String kind; // text | thought | tool_call | tool_update | usage | done | error
    juce::String delta;
    bool hasToolActivity = false;
    ToolActivityItem toolActivity;
    bool hasUsage = false;
    TokenUsageInfo usage;
    bool done = false;

    static AgentStreamChunk fromJson(const juce::String& jsonString)
    {
        AgentStreamChunk c;
        auto parsed = juce::JSON::parse(jsonString);
        if (auto* obj = parsed.getDynamicObject())
        {
            c.requestId = obj->getProperty("request_id").toString();
            c.threadId = obj->getProperty("thread_id").toString();
            if (c.threadId.isEmpty())
                c.threadId = "default";
            c.providerId = obj->getProperty("provider_id").toString();
            c.seq = (int)obj->getProperty("seq");
            c.kind = obj->getProperty("kind").toString();
            c.delta = obj->getProperty("delta").toString();
            c.done = (bool)obj->getProperty("done");

            auto toolVar = obj->getProperty("tool_activity");
            if (toolVar.isObject())
            {
                c.hasToolActivity = true;
                c.toolActivity = ToolActivityItem::fromVar(toolVar);
            }
            auto usageVar = obj->getProperty("usage");
            if (usageVar.isObject())
            {
                c.hasUsage = true;
                c.usage = TokenUsageInfo::fromVar(usageVar);
            }
        }
        return c;
    }
};

//==============================================================================
// Slice 5A: VerifierDiagnosticV1 (apollo_diag_v1)
//==============================================================================
struct VerifierDiagnosticFault
{
    juce::String gateId;
    juce::String severity = "error"; // error | warning | info
    juce::String message;
    juce::Array<int> barIndices;
    juce::String trackRole;
    juce::String metricName;
    juce::String suggestedRepairTool;
    juce::var repairParams;

    static VerifierDiagnosticFault fromVar(const juce::var& v)
    {
        VerifierDiagnosticFault f;
        if (auto* obj = v.getDynamicObject())
        {
            f.gateId = obj->getProperty("gate_id").toString();
            f.severity = obj->getProperty("severity").toString();
            if (f.severity.isEmpty())
                f.severity = "error";
            f.message = obj->getProperty("message").toString();
            f.trackRole = obj->getProperty("track_role").toString();
            f.metricName = obj->getProperty("metric_name").toString();
            f.suggestedRepairTool = obj->getProperty("suggested_repair_tool").toString();
            if (auto* bars = obj->getProperty("bar_indices").getArray())
            {
                for (const auto& b : *bars)
                    f.barIndices.add((int)b);
            }
            auto rp = obj->getProperty("repair_params");
            if (rp.isObject())
                f.repairParams = rp;
        }
        return f;
    }

    juce::var toVar() const
    {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("gate_id", gateId);
        obj->setProperty("severity", severity);
        obj->setProperty("message", message);
        juce::Array<juce::var> bars;
        for (int b : barIndices)
            bars.add(b);
        obj->setProperty("bar_indices", bars);
        if (trackRole.isNotEmpty())
            obj->setProperty("track_role", trackRole);
        if (metricName.isNotEmpty())
            obj->setProperty("metric_name", metricName);
        if (suggestedRepairTool.isNotEmpty())
            obj->setProperty("suggested_repair_tool", suggestedRepairTool);
        if (repairParams.isObject())
            obj->setProperty("repair_params", repairParams);
        return juce::var(obj.get());
    }
};

struct VerifierDiagnosticInfo
{
    juce::String schemaVersion = "apollo_diag_v1";
    juce::String genreId;
    bool genrePackResolved = true;
    bool hardGatePassed = true;
    double compositeReward = 0.0;
    std::vector<VerifierDiagnosticFault> faults;
    juce::StringArray repairHints;
    juce::String planId;
    juce::String verifierVersion = "1.0.0";

    bool needsRepair() const
    {
        return !hardGatePassed || !faults.empty();
    }

    juce::String formatCompactBadge() const
    {
        const double clampedScore = juce::jlimit(0.0, 1.0, compositeReward);
        const juce::String scoreText = juce::String(clampedScore, 2);
        if (!hardGatePassed)
            return "[Gate Fail | Score " + scoreText + "]";
        if (!faults.empty())
            return "[Genre Warn | Score " + scoreText + "]";
        return "[Genre OK | Score " + scoreText + "]";
    }

    juce::String formatRepairSummary() const
    {
        if (!faults.empty())
        {
            const auto& f = faults[0];
            juce::String line = f.gateId.isNotEmpty() ? (f.gateId + ": " + f.message) : f.message;
            if (faults.size() > 1)
                line += " (+" + juce::String((int)faults.size() - 1) + " more)";
            return line;
        }
        if (!repairHints.isEmpty())
            return repairHints[0];
        return {};
    }

    juce::String buildRepairPrompt() const
    {
        juce::String prompt = "Repair ";
        prompt += genreId.isNotEmpty() ? genreId : juce::String("current");
        prompt += " arrangement";
        if (!faults.empty())
        {
            juce::StringArray parts;
            const int maxFaults = juce::jmin(3, (int)faults.size());
            for (int i = 0; i < maxFaults; ++i)
            {
                const auto& f = faults[(size_t)i];
                if (f.message.isNotEmpty())
                    parts.add(f.message);
                else if (f.gateId.isNotEmpty())
                    parts.add(f.gateId);
            }
            if (!parts.isEmpty())
                prompt += ": fix " + parts.joinIntoString("; ");
        }
        else if (!repairHints.isEmpty())
        {
            prompt += ": " + repairHints[0];
        }
        return prompt;
    }

    static VerifierDiagnosticInfo fromVar(const juce::var& v)
    {
        VerifierDiagnosticInfo d;
        if (auto* obj = v.getDynamicObject())
        {
            const auto sv = obj->getProperty("schema_version").toString();
            if (sv.isNotEmpty())
                d.schemaVersion = sv;
            d.genreId = obj->getProperty("genre_id").toString();
            if (obj->hasProperty("genre_pack_resolved"))
                d.genrePackResolved = (bool)obj->getProperty("genre_pack_resolved");
            if (obj->hasProperty("hard_gate_passed"))
                d.hardGatePassed = (bool)obj->getProperty("hard_gate_passed");
            d.compositeReward = (double)obj->getProperty("composite_reward");
            d.planId = obj->getProperty("plan_id").toString();
            const auto ver = obj->getProperty("verifier_version").toString();
            if (ver.isNotEmpty())
                d.verifierVersion = ver;
            if (auto* faultArr = obj->getProperty("faults").getArray())
            {
                for (const auto& item : *faultArr)
                    d.faults.push_back(VerifierDiagnosticFault::fromVar(item));
            }
            if (auto* hintArr = obj->getProperty("repair_hints").getArray())
            {
                for (const auto& item : *hintArr)
                {
                    const auto s = item.toString();
                    if (s.isNotEmpty())
                        d.repairHints.add(s);
                }
            }
        }
        return d;
    }

    juce::var toVar() const
    {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("schema_version", schemaVersion);
        obj->setProperty("genre_id", genreId);
        obj->setProperty("genre_pack_resolved", genrePackResolved);
        obj->setProperty("hard_gate_passed", hardGatePassed);
        obj->setProperty("composite_reward", compositeReward);
        if (planId.isNotEmpty())
            obj->setProperty("plan_id", planId);
        obj->setProperty("verifier_version", verifierVersion);

        juce::Array<juce::var> faultArr;
        for (const auto& f : faults)
            faultArr.add(f.toVar());
        obj->setProperty("faults", faultArr);

        juce::Array<juce::var> hintArr;
        for (const auto& h : repairHints)
            hintArr.add(h);
        obj->setProperty("repair_hints", hintArr);
        return juce::var(obj.get());
    }
};

//==============================================================================
// Slice 5A: Human-Gated GEPA GenrePack Proposal Diff Card Data
//==============================================================================
struct RsiProposalDiffLine
{
    juce::String path;
    juce::String beforeValue;
    juce::String afterValue;
    juce::String rationale;
    juce::String rawLine;

    juce::String formatLine() const
    {
        if (rawLine.isNotEmpty())
            return rawLine;
        if (beforeValue.isEmpty() && afterValue.isEmpty())
            return path;
        juce::String out;
        if (path.isNotEmpty())
            out << path << ": ";
        out << beforeValue << " -> " << afterValue;
        return out;
    }

    static RsiProposalDiffLine fromVar(const juce::var& v)
    {
        RsiProposalDiffLine line;
        if (auto* obj = v.getDynamicObject())
        {
            line.path = obj->getProperty("path").toString();
            if (line.path.isEmpty())
                line.path = obj->getProperty("field").toString();
            if (line.path.isEmpty())
                line.path = obj->getProperty("key").toString();

            auto pickVal = [obj](const char* k1, const char* k2, const char* k3) -> juce::String {
                if (obj->hasProperty(k1) && !obj->getProperty(k1).isVoid())
                {
                    auto val = obj->getProperty(k1);
                    return (val.isObject() || val.isArray()) ? juce::JSON::toString(val, true) : val.toString();
                }
                if (obj->hasProperty(k2) && !obj->getProperty(k2).isVoid())
                {
                    auto val = obj->getProperty(k2);
                    return (val.isObject() || val.isArray()) ? juce::JSON::toString(val, true) : val.toString();
                }
                if (obj->hasProperty(k3) && !obj->getProperty(k3).isVoid())
                {
                    auto val = obj->getProperty(k3);
                    return (val.isObject() || val.isArray()) ? juce::JSON::toString(val, true) : val.toString();
                }
                return {};
            };

            line.beforeValue = pickVal("before", "old_value", "from");
            line.afterValue = pickVal("after", "new_value", "to");
            line.rationale = obj->getProperty("rationale").toString();
            if (line.rationale.isEmpty())
                line.rationale = obj->getProperty("reason").toString();
        }
        else if (v.isString())
        {
            line.rawLine = v.toString();
        }
        return line;
    }

    juce::var toVar() const
    {
        if (rawLine.isNotEmpty() && path.isEmpty() && beforeValue.isEmpty() && afterValue.isEmpty())
            return juce::var(rawLine);
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("path", path);
        obj->setProperty("before", beforeValue);
        obj->setProperty("after", afterValue);
        if (rationale.isNotEmpty())
            obj->setProperty("rationale", rationale);
        return juce::var(obj.get());
    }
};

struct RsiProposalCardData
{
    juce::String proposalId;
    juce::String genreId;
    juce::String status = "pending"; // pending | approved | rejected | rolled_back
    juce::String baseVersion;
    juce::String proposedVersion;
    juce::String createdUtc;
    int signalCount = 0;
    int sessionCount = 0;
    juce::String summary;
    std::vector<RsiProposalDiffLine> diffLines;
    juce::var beforeFields;
    juce::var afterFields;
    bool hasPareto = false;
    double genreAdherence = 0.0;
    double producerKeepRate = 0.0;
    double diversityEntropy = 0.0;
    bool paretoDominates = false;
    bool zeroRegression = true;
    juce::StringArray negativePatternNotes;
    bool requiresHumanApproval = true;

    bool isPending() const
    {
        return status.equalsIgnoreCase("pending") || status.equalsIgnoreCase("proposed") || status.isEmpty();
    }

    juce::String formatHeader() const
    {
        juce::String hdr = "GenrePack Proposal: " + (genreId.isNotEmpty() ? genreId : juce::String("unknown"));
        if (baseVersion.isNotEmpty() && proposedVersion.isNotEmpty())
            hdr += " (" + baseVersion + " -> " + proposedVersion + ")";
        else if (proposedVersion.isNotEmpty())
            hdr += " (v" + proposedVersion + ")";
        return hdr;
    }

    juce::String formatSignalSummary() const
    {
        juce::String s = juce::String(signalCount) + (signalCount == 1 ? " signal" : " signals");
        if (sessionCount > 0)
            s += " across " + juce::String(sessionCount) + (sessionCount == 1 ? " session" : " sessions");
        s += " | Status: " + (status.isNotEmpty() ? status : juce::String("pending"));
        return s;
    }

    juce::String formatParetoSummary() const
    {
        if (!hasPareto)
            return {};
        juce::String s = "Pareto: Adherence " + juce::String(genreAdherence, 2)
                       + " | Keep " + juce::String(producerKeepRate, 2)
                       + " | Diversity " + juce::String(diversityEntropy, 2);
        if (paretoDominates)
            s += " | Dominates";
        if (zeroRegression)
            s += " | 0-Reg";
        return s;
    }

    static RsiProposalCardData fromVar(const juce::var& v)
    {
        RsiProposalCardData p;
        if (auto* obj = v.getDynamicObject())
        {
            p.proposalId = obj->getProperty("proposal_id").toString();
            if (p.proposalId.isEmpty())
                p.proposalId = obj->getProperty("id").toString();
            p.genreId = obj->getProperty("genre_id").toString();
            p.status = obj->getProperty("status").toString();
            if (p.status.isEmpty())
                p.status = "pending";
            p.baseVersion = obj->getProperty("base_version").toString();
            if (p.baseVersion.isEmpty())
                p.baseVersion = obj->getProperty("current_version").toString();
            p.proposedVersion = obj->getProperty("proposed_version").toString();
            if (p.proposedVersion.isEmpty())
                p.proposedVersion = obj->getProperty("target_version").toString();
            p.createdUtc = obj->getProperty("created_utc").toString();
            p.signalCount = (int)obj->getProperty("signal_count");
            if (p.signalCount <= 0)
                p.signalCount = (int)obj->getProperty("supporting_signals");
            p.sessionCount = (int)obj->getProperty("session_count");
            if (p.sessionCount <= 0)
                p.sessionCount = (int)obj->getProperty("distinct_sessions");
            p.summary = obj->getProperty("summary").toString();
            if (p.summary.isEmpty())
                p.summary = obj->getProperty("rationale").toString();

            auto bf = obj->getProperty("before_fields");
            if (bf.isObject())
                p.beforeFields = bf;
            auto af = obj->getProperty("after_fields");
            if (af.isObject())
                p.afterFields = af;

            auto parseDiffArray = [&](const juce::var& arrVar) {
                if (auto* arr = arrVar.getArray())
                {
                    for (const auto& item : *arr)
                        p.diffLines.push_back(RsiProposalDiffLine::fromVar(item));
                }
            };
            if (obj->hasProperty("diff_lines"))
                parseDiffArray(obj->getProperty("diff_lines"));
            else if (obj->hasProperty("diffs"))
                parseDiffArray(obj->getProperty("diffs"));
            else if (obj->hasProperty("changes"))
                parseDiffArray(obj->getProperty("changes"));

            auto paretoVar = obj->getProperty("pareto_scores");
            if (!paretoVar.isObject())
                paretoVar = obj->getProperty("pareto");
            if (auto* po = paretoVar.getDynamicObject())
            {
                p.hasPareto = true;
                p.genreAdherence = (double)po->getProperty("genre_adherence");
                p.producerKeepRate = (double)po->getProperty("producer_keep_rate");
                p.diversityEntropy = (double)po->getProperty("diversity_entropy");
                p.paretoDominates = (bool)po->getProperty("pareto_dominates");
                if (po->hasProperty("zero_regression"))
                    p.zeroRegression = (bool)po->getProperty("zero_regression");
            }
            else if (obj->hasProperty("genre_adherence") || obj->hasProperty("producer_keep_rate"))
            {
                p.hasPareto = true;
                p.genreAdherence = (double)obj->getProperty("genre_adherence");
                p.producerKeepRate = (double)obj->getProperty("producer_keep_rate");
                p.diversityEntropy = (double)obj->getProperty("diversity_entropy");
            }

            if (auto* notesArr = obj->getProperty("negative_pattern_notes").getArray())
            {
                for (const auto& item : *notesArr)
                {
                    const auto note = item.toString();
                    if (note.isNotEmpty())
                        p.negativePatternNotes.add(note);
                }
            }
            if (obj->hasProperty("requires_human_approval"))
                p.requiresHumanApproval = (bool)obj->getProperty("requires_human_approval");
        }
        return p;
    }

    juce::var toVar() const
    {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("proposal_id", proposalId);
        obj->setProperty("genre_id", genreId);
        obj->setProperty("status", status);
        if (baseVersion.isNotEmpty())
            obj->setProperty("base_version", baseVersion);
        if (proposedVersion.isNotEmpty())
            obj->setProperty("proposed_version", proposedVersion);
        if (createdUtc.isNotEmpty())
            obj->setProperty("created_utc", createdUtc);
        obj->setProperty("signal_count", signalCount);
        obj->setProperty("session_count", sessionCount);
        if (summary.isNotEmpty())
            obj->setProperty("summary", summary);
        juce::Array<juce::var> diffArr;
        for (const auto& d : diffLines)
            diffArr.add(d.formatLine());
        obj->setProperty("diff_lines", diffArr);
        if (beforeFields.isObject())
            obj->setProperty("before_fields", beforeFields);
        if (afterFields.isObject())
            obj->setProperty("after_fields", afterFields);
        if (hasPareto)
        {
            juce::DynamicObject::Ptr po = new juce::DynamicObject();
            po->setProperty("genre_adherence", genreAdherence);
            po->setProperty("producer_keep_rate", producerKeepRate);
            po->setProperty("diversity_entropy", diversityEntropy);
            po->setProperty("pareto_dominates", paretoDominates);
            po->setProperty("zero_regression", zeroRegression);
            obj->setProperty("pareto_scores", juce::var(po.get()));
        }
        if (!negativePatternNotes.isEmpty())
        {
            juce::Array<juce::var> notesArr;
            for (const auto& n : negativePatternNotes)
                notesArr.add(n);
            obj->setProperty("negative_pattern_notes", notesArr);
        }
        obj->setProperty("requires_human_approval", requiresHumanApproval);
        return juce::var(obj.get());
    }
};

//==============================================================================
// Slice 7: Critique Section Descriptor for Highlighted-Section Repair
//==============================================================================
struct CritiqueSectionSpec
{
    juce::String name;        // e.g. "Intro", "Verse 1", "Chorus 1", "Bridge", "Solo", "Outro"
    int startBar = 1;         // 1-based inclusive start bar
    int endBar = 4;           // 1-based inclusive end bar
    juce::String sectionType; // optional: "intro" | "verse" | "pre_chorus" | "chorus" | "bridge" | "solo" | "outro"
};

//==============================================================================
// Slice 5A / 7: Zero-PII ProducerFeedbackV1 (apollo_feedback_v1) Payload
//==============================================================================
struct ProducerFeedbackPayload
{
    juce::String feedbackId;
    juce::String sessionId = "default";
    juce::String timestampUtc;
    juce::String genreId = "unknown";
    juce::String signalType = "kept"; // kept | exported | undone | regenerated | take_selected | manual_edit | reference_analysis
    int binaryLabel = 0; // +1 for kept/exported, -1 for undone/regenerated, 0 = omitted
    juce::String planHash;
    juce::String chosenPlanHash;
    juce::String rejectedPlanHash;
    double dwellSeconds = -1.0;
    double verifierReward = -1.0;
    juce::String providerTag;

    // Slice 7 additive producer critique & section highlighting fields
    juce::String opinionMarkdown;
    juce::StringArray highlightedSections;
    std::vector<std::pair<int, int>> highlightedBarRanges; // 1-based inclusive [start_bar, end_bar]
    juce::StringArray highlightedTracks;

    juce::var toVar(int protocolSchemaVersion = 1) const
    {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("schema_version", protocolSchemaVersion);
        if (feedbackId.isNotEmpty())
            obj->setProperty("feedback_id", feedbackId);
        obj->setProperty("session_id", sessionId.isNotEmpty() ? sessionId : juce::String("default"));
        obj->setProperty("timestamp_utc", timestampUtc.isNotEmpty() ? timestampUtc : juce::Time::getCurrentTime().toISO8601(true));
        obj->setProperty("genre_id", genreId.isNotEmpty() ? genreId : juce::String("unknown"));
        obj->setProperty("signal_type", signalType.isNotEmpty() ? signalType : juce::String("kept"));
        if (binaryLabel == 1 || binaryLabel == -1)
            obj->setProperty("binary_label", binaryLabel);
        if (planHash.isNotEmpty())
            obj->setProperty("plan_hash", planHash);
        if (chosenPlanHash.isNotEmpty())
            obj->setProperty("chosen_plan_hash", chosenPlanHash);
        if (rejectedPlanHash.isNotEmpty())
            obj->setProperty("rejected_plan_hash", rejectedPlanHash);
        if (dwellSeconds >= 0.0)
            obj->setProperty("dwell_seconds", dwellSeconds);
        if (verifierReward >= 0.0 && verifierReward <= 1.0)
            obj->setProperty("verifier_reward", verifierReward);
        if (providerTag.isNotEmpty())
            obj->setProperty("provider_tag", providerTag);
        if (opinionMarkdown.trim().isNotEmpty())
            obj->setProperty("opinion_markdown", opinionMarkdown.trim().substring(0, 2000));
        if (!highlightedSections.isEmpty())
        {
            juce::Array<juce::var> secArr;
            for (const auto& s : highlightedSections)
            {
                const auto trimmed = s.trim();
                if (trimmed.isNotEmpty())
                    secArr.add(trimmed);
            }
            if (!secArr.isEmpty())
                obj->setProperty("highlighted_sections", secArr);
        }
        if (!highlightedBarRanges.empty())
        {
            juce::Array<juce::var> rangeArr;
            for (const auto& r : highlightedBarRanges)
            {
                const int lo = juce::jmax(0, juce::jmin(r.first, r.second));
                const int hi = juce::jmax(lo, juce::jmax(r.first, r.second));
                juce::Array<juce::var> pairArr;
                pairArr.add(lo);
                pairArr.add(hi);
                rangeArr.add(pairArr);
            }
            if (!rangeArr.isEmpty())
                obj->setProperty("highlighted_bar_ranges", rangeArr);
        }
        if (!highlightedTracks.isEmpty())
        {
            juce::Array<juce::var> trackArr;
            for (const auto& t : highlightedTracks)
            {
                const auto trimmed = t.trim();
                if (trimmed.isNotEmpty())
                    trackArr.add(trimmed);
            }
            if (!trackArr.isEmpty())
                obj->setProperty("highlighted_tracks", trackArr);
        }
        return juce::var(obj.get());
    }
};

//==============================================================================
// Slice 5B: Role-Slot Genre Mix (genre_mix_v1) & Vocal Overdub Contracts
//==============================================================================
struct GenreMixSlotsSpec
{
    juce::String rhythm;
    juce::String harmony;
    juce::String bass;
    juce::String lead;
    juce::String form;
    juce::String mixTargets;

    bool isEmpty() const
    {
        return rhythm.isEmpty() && harmony.isEmpty() && bass.isEmpty()
            && lead.isEmpty() && form.isEmpty() && mixTargets.isEmpty();
    }

    juce::var toVar() const
    {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        if (rhythm.isNotEmpty())
            obj->setProperty("rhythm", rhythm);
        if (harmony.isNotEmpty())
            obj->setProperty("harmony", harmony);
        if (bass.isNotEmpty())
            obj->setProperty("bass", bass);
        if (lead.isNotEmpty())
            obj->setProperty("lead", lead);
        if (form.isNotEmpty())
            obj->setProperty("form", form);
        if (mixTargets.isNotEmpty())
            obj->setProperty("mix_targets", mixTargets);
        return juce::var(obj.get());
    }
};

struct GenreMixRecipeSpec
{
    juce::String baseGenre;
    GenreMixSlotsSpec slots;
    std::vector<std::pair<juce::String, double>> blendWeights;
    juce::String displayName;
    juce::String mixId;

    juce::var toVar(int protocolSchemaVersion = 1) const
    {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("schema_version", protocolSchemaVersion);
        obj->setProperty("base_genre", baseGenre);
        if (!slots.isEmpty())
            obj->setProperty("slots", slots.toVar());
        if (!blendWeights.empty())
        {
            juce::DynamicObject::Ptr weightsObj = new juce::DynamicObject();
            for (const auto& kv : blendWeights)
            {
                if (kv.first.isNotEmpty())
                    weightsObj->setProperty(kv.first, kv.second);
            }
            obj->setProperty("blend_weights", juce::var(weightsObj.get()));
        }
        if (displayName.isNotEmpty())
            obj->setProperty("display_name", displayName);
        if (mixId.isNotEmpty())
            obj->setProperty("mix_id", mixId);
        return juce::var(obj.get());
    }
};

struct VocalPocketOptionsSpec
{
    bool enabled = true;
    bool carveLeadInVocalBars = true;
    double leadVelocityScale = 0.55;
    double midDensityCap = 0.45;
    bool callResponseInGaps = true;
    int vocalRegisterMinMidi = 55;
    int vocalRegisterMaxMidi = 79;
    juce::String keyHint;
    double targetHeadroomDb = -6.0;

    juce::var toVar() const
    {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("enabled", enabled);
        obj->setProperty("carve_lead_in_vocal_bars", carveLeadInVocalBars);
        obj->setProperty("lead_velocity_scale", leadVelocityScale);
        obj->setProperty("mid_density_cap", midDensityCap);
        obj->setProperty("call_response_in_gaps", callResponseInGaps);
        juce::Array<juce::var> reg;
        reg.add(vocalRegisterMinMidi);
        reg.add(vocalRegisterMaxMidi);
        obj->setProperty("vocal_register_midi", reg);
        if (keyHint.isNotEmpty())
            obj->setProperty("key_hint", keyHint);
        obj->setProperty("target_headroom_db", targetHeadroomDb);
        return juce::var(obj.get());
    }
};

struct VocalOverdubRequestSpec
{
    juce::String wavPath;
    juce::String genreId;
    double bpm = 0.0;
    int timeSigNum = 4;
    int timeSigDen = 4;
    int totalBars = 0;
    juce::var scorePlan;
    juce::var dawState;
    bool useDetailedVocalPocket = false;
    bool vocalPocketEnabled = true;
    VocalPocketOptionsSpec vocalPocket;

    juce::var toVar(int protocolSchemaVersion = 1) const
    {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("schema_version", protocolSchemaVersion);
        if (wavPath.isNotEmpty())
            obj->setProperty("wav_path", wavPath);
        if (genreId.isNotEmpty())
            obj->setProperty("genre_id", genreId);
        if (bpm > 0.0)
            obj->setProperty("bpm", bpm);
        if (timeSigNum > 0 && timeSigDen > 0)
        {
            juce::Array<juce::var> ts;
            ts.add(timeSigNum);
            ts.add(timeSigDen);
            obj->setProperty("time_signature", ts);
        }
        if (totalBars > 0)
            obj->setProperty("total_bars", totalBars);
        if (scorePlan.isObject())
            obj->setProperty("score_plan", scorePlan);
        if (dawState.isObject())
            obj->setProperty("daw_state", dawState);
        if (useDetailedVocalPocket)
            obj->setProperty("vocal_pocket", vocalPocket.toVar());
        else
            obj->setProperty("vocal_pocket", vocalPocketEnabled);
        return juce::var(obj.get());
    }
};
