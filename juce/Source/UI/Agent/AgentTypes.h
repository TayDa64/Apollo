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
