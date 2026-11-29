/*
  ==============================================================================

    AgentThreadState.cpp

    Implementation of `.mmg` ValueTree persistence for Producer Agent threads.

  ==============================================================================
*/

#include "AgentThreadState.h"

namespace Project
{
    namespace
    {
        juce::String serializeToolActivities(const std::vector<ToolActivityItem>& items)
        {
            if (items.empty())
                return {};
            juce::Array<juce::var> arr;
            for (const auto& it : items)
                arr.add(it.toVar());
            return juce::JSON::toString(juce::var(arr), true);
        }

        std::vector<ToolActivityItem> deserializeToolActivities(const juce::String& jsonStr)
        {
            std::vector<ToolActivityItem> out;
            if (jsonStr.isEmpty())
                return out;
            auto parsed = juce::JSON::parse(jsonStr);
            if (auto* arr = parsed.getArray())
            {
                for (const auto& item : *arr)
                    out.push_back(ToolActivityItem::fromVar(item));
            }
            return out;
        }

        juce::String serializeActionCards(const std::vector<AgentActionCardData>& cards)
        {
            if (cards.empty())
                return {};
            juce::Array<juce::var> arr;
            for (const auto& c : cards)
                arr.add(c.toVar());
            return juce::JSON::toString(juce::var(arr), true);
        }

        std::vector<AgentActionCardData> deserializeActionCards(const juce::String& jsonStr)
        {
            std::vector<AgentActionCardData> out;
            if (jsonStr.isEmpty())
                return out;
            auto parsed = juce::JSON::parse(jsonStr);
            if (auto* arr = parsed.getArray())
            {
                for (const auto& item : *arr)
                    out.push_back(AgentActionCardData::fromVar(item));
            }
            return out;
        }

        juce::String serializeDawActions(const std::vector<DawActionSpec>& actions)
        {
            if (actions.empty())
                return {};
            juce::Array<juce::var> arr;
            for (const auto& a : actions)
                arr.add(a.toVar());
            return juce::JSON::toString(juce::var(arr), true);
        }

        std::vector<DawActionSpec> deserializeDawActions(const juce::String& jsonStr)
        {
            std::vector<DawActionSpec> out;
            if (jsonStr.isEmpty())
                return out;
            auto parsed = juce::JSON::parse(jsonStr);
            if (auto* arr = parsed.getArray())
            {
                for (const auto& item : *arr)
                    out.push_back(DawActionSpec::fromVar(item));
            }
            return out;
        }
    }

    AgentThreadState::AgentThreadState(ProjectState& ps)
        : projectState(ps)
    {
    }

    juce::ValueTree AgentThreadState::getOrCreateAgentChatNode()
    {
        return projectState.getAgentChatNode();
    }

    juce::ValueTree AgentThreadState::getAgentChatNodeConst() const
    {
        return projectState.getState().getChildWithName(IDs::AGENT_CHAT);
    }

    juce::String AgentThreadState::getActiveThreadId() const
    {
        auto root = getAgentChatNodeConst();
        if (!root.isValid())
            return "default";
        auto tid = root.getProperty(IDs::activeThreadId).toString();
        return tid.isNotEmpty() ? tid : juce::String("default");
    }

    void AgentThreadState::setActiveThreadId(const juce::String& threadId)
    {
        auto root = getOrCreateAgentChatNode();
        root.setProperty(IDs::activeThreadId, threadId.isNotEmpty() ? threadId : juce::String("default"), nullptr);
    }

    AgencyMode AgentThreadState::getSavedAgencyMode() const
    {
        auto root = getAgentChatNodeConst();
        if (!root.isValid())
            return AgencyMode::OneClick;
        return agencyModeFromWireString(root.getProperty(IDs::agencyMode, "one_click").toString());
    }

    void AgentThreadState::setSavedAgencyMode(AgencyMode mode)
    {
        auto root = getOrCreateAgentChatNode();
        root.setProperty(IDs::agencyMode, agencyModeToWireString(mode), nullptr);
    }

    bool AgentThreadState::getAttachSessionContext() const
    {
        auto root = getAgentChatNodeConst();
        if (!root.isValid())
            return true;
        return (bool)root.getProperty(IDs::attachContext, true);
    }

    void AgentThreadState::setAttachSessionContext(bool attached)
    {
        auto root = getOrCreateAgentChatNode();
        root.setProperty(IDs::attachContext, attached, nullptr);
    }

    juce::String AgentThreadState::ensureDefaultThread()
    {
        auto root = getOrCreateAgentChatNode();
        juce::String active = root.getProperty(IDs::activeThreadId).toString();
        if (active.isNotEmpty() && findThreadNode(active).isValid())
            return active;

        for (int i = 0; i < root.getNumChildren(); ++i)
        {
            auto child = root.getChild(i);
            if (child.hasType(IDs::AGENT_THREAD))
            {
                auto tid = child.getProperty(IDs::threadId).toString();
                if (tid.isNotEmpty())
                {
                    root.setProperty(IDs::activeThreadId, tid, nullptr);
                    return tid;
                }
            }
        }

        return createThread("Main Thread", "apollo_local", getSavedAgencyMode());
    }

    juce::String AgentThreadState::createThread(const juce::String& title,
                                                const juce::String& providerId,
                                                AgencyMode mode)
    {
        auto root = getOrCreateAgentChatNode();
        const juce::String tid = "thread_" + juce::Uuid().toString().substring(0, 8);
        const juce::String nowIso = juce::Time::getCurrentTime().toISO8601(true);

        juce::ValueTree threadNode(IDs::AGENT_THREAD);
        threadNode.setProperty(IDs::threadId, tid, nullptr);
        threadNode.setProperty(IDs::title, title.isNotEmpty() ? title : juce::String("Session Thread"), nullptr);
        threadNode.setProperty(IDs::providerId, providerId.isNotEmpty() ? providerId : juce::String("apollo_local"), nullptr);
        threadNode.setProperty(IDs::agencyMode, agencyModeToWireString(mode), nullptr);
        threadNode.setProperty(IDs::updatedAt, nowIso, nullptr);

        root.addChild(threadNode, -1, nullptr);
        root.setProperty(IDs::activeThreadId, tid, nullptr);
        return tid;
    }

    juce::String AgentThreadState::findEmptyThreadId() const
    {
        auto root = getAgentChatNodeConst();
        if (!root.isValid())
            return {};

        for (int i = 0; i < root.getNumChildren(); ++i)
        {
            auto child = root.getChild(i);
            if (!child.hasType(IDs::AGENT_THREAD))
                continue;
            const juce::String tid = child.getProperty(IDs::threadId).toString();
            if (tid.isEmpty())
                continue;
            int msgCount = 0;
            for (int m = 0; m < child.getNumChildren(); ++m)
                if (child.getChild(m).hasType(IDs::AGENT_MESSAGE))
                    ++msgCount;
            if (msgCount == 0)
                return tid;
        }
        return {};
    }

    juce::String AgentThreadState::createOrReuseEmptyThread(const juce::String& title,
                                                            const juce::String& providerId,
                                                            AgencyMode mode)
    {
        const juce::String emptyId = findEmptyThreadId();
        if (emptyId.isNotEmpty())
        {
            auto root = getOrCreateAgentChatNode();
            auto existing = findThreadNode(emptyId);
            if (existing.isValid())
            {
                if (providerId.isNotEmpty())
                    existing.setProperty(IDs::providerId, providerId, nullptr);
                existing.setProperty(IDs::agencyMode, agencyModeToWireString(mode), nullptr);
                existing.setProperty(IDs::updatedAt, juce::Time::getCurrentTime().toISO8601(true), nullptr);
            }
            root.setProperty(IDs::activeThreadId, emptyId, nullptr);
            return emptyId;
        }

        return createThread(title, providerId, mode);
    }

    bool AgentThreadState::deleteThread(const juce::String& threadId)
    {
        auto root = getAgentChatNodeConst();
        if (!root.isValid() || threadId.isEmpty())
            return false;

        int threadCount = 0;
        int targetIndex = -1;
        for (int i = 0; i < root.getNumChildren(); ++i)
        {
            auto child = root.getChild(i);
            if (!child.hasType(IDs::AGENT_THREAD))
                continue;
            ++threadCount;
            if (child.getProperty(IDs::threadId).toString() == threadId)
                targetIndex = i;
        }

        if (threadCount <= 1 || targetIndex < 0)
            return false;

        root.removeChild(targetIndex, nullptr);

        if (root.getProperty(IDs::activeThreadId).toString() == threadId)
        {
            juce::String replacementId;
            for (int i = 0; i < root.getNumChildren(); ++i)
            {
                auto child = root.getChild(i);
                if (child.hasType(IDs::AGENT_THREAD))
                {
                    auto tid = child.getProperty(IDs::threadId).toString();
                    if (tid.isNotEmpty())
                    {
                        replacementId = tid;
                        break;
                    }
                }
            }
            if (replacementId.isNotEmpty())
                root.setProperty(IDs::activeThreadId, replacementId, nullptr);
        }

        return true;
    }

    void AgentThreadState::updateThreadMetadata(const juce::String& threadId,
                                                const juce::String& providerId,
                                                AgencyMode mode)
    {
        auto threadNode = findThreadNode(threadId);
        if (!threadNode.isValid())
            return;
        if (providerId.isNotEmpty())
            threadNode.setProperty(IDs::providerId, providerId, nullptr);
        threadNode.setProperty(IDs::agencyMode, agencyModeToWireString(mode), nullptr);
    }

    std::vector<PersistedAgentThreadSummary> AgentThreadState::listThreads() const
    {
        std::vector<PersistedAgentThreadSummary> result;
        auto root = getAgentChatNodeConst();
        if (!root.isValid())
            return result;

        for (int i = 0; i < root.getNumChildren(); ++i)
        {
            auto child = root.getChild(i);
            if (!child.hasType(IDs::AGENT_THREAD))
                continue;
            PersistedAgentThreadSummary summary;
            summary.threadId = child.getProperty(IDs::threadId).toString();
            summary.title = child.getProperty(IDs::title, "Session Thread").toString();
            summary.providerId = child.getProperty(IDs::providerId, "apollo_local").toString();
            summary.agencyMode = agencyModeFromWireString(child.getProperty(IDs::agencyMode, "one_click").toString());
            summary.updatedAtIso = child.getProperty(IDs::updatedAt).toString();
            int count = 0;
            for (int m = 0; m < child.getNumChildren(); ++m)
                if (child.getChild(m).hasType(IDs::AGENT_MESSAGE))
                    ++count;
            summary.messageCount = count;
            if (summary.threadId.isNotEmpty())
                result.push_back(summary);
        }
        return result;
    }

    std::vector<PersistedAgentMessage> AgentThreadState::getMessages(const juce::String& threadId) const
    {
        std::vector<PersistedAgentMessage> messages;
        auto threadNode = findThreadNode(threadId);
        if (!threadNode.isValid())
            return messages;

        for (int i = 0; i < threadNode.getNumChildren(); ++i)
        {
            auto child = threadNode.getChild(i);
            if (!child.hasType(IDs::AGENT_MESSAGE))
                continue;

            PersistedAgentMessage msg;
            msg.messageId = child.getProperty(IDs::id).toString();
            msg.role = child.getProperty(IDs::role, "agent").toString();
            msg.header = child.getProperty(IDs::title).toString();
            msg.body = child.getProperty(IDs::body).toString();
            msg.suggestedPrompt = child.getProperty(IDs::suggestedPrompt).toString();
            msg.providerId = child.getProperty(IDs::providerId).toString();
            msg.timestampIso = child.getProperty(IDs::updatedAt).toString();
            msg.inputTokens = (int)child.getProperty(IDs::inputTokens, 0);
            msg.outputTokens = (int)child.getProperty(IDs::outputTokens, 0);
            msg.totalTokens = (int)child.getProperty(IDs::totalTokens, 0);
            msg.tokensEstimated = (bool)child.getProperty(IDs::tokensEstimated, false);
            msg.toolActivities = deserializeToolActivities(child.getProperty(IDs::toolActivitiesJson).toString());
            msg.actionCards = deserializeActionCards(child.getProperty(IDs::actionCardsJson).toString());
            msg.dawActions = deserializeDawActions(child.getProperty(IDs::dawActionsJson).toString());
            messages.push_back(std::move(msg));
        }
        return messages;
    }

    void AgentThreadState::appendMessage(const juce::String& threadId, const PersistedAgentMessage& message)
    {
        auto threadNode = getOrCreateThreadNode(threadId);
        const juce::String nowIso = message.timestampIso.isNotEmpty()
            ? message.timestampIso
            : juce::Time::getCurrentTime().toISO8601(true);

        // Auto-title thread from first user prompt if still default
        if (message.role == "user" && message.body.trim().isNotEmpty())
        {
            const juce::String curTitle = threadNode.getProperty(IDs::title).toString();
            if (curTitle.isEmpty() || curTitle == "Main Thread" || curTitle == "New Thread" || curTitle == "Session Thread")
            {
                juce::String autoTitle = message.body.trim();
                if (autoTitle.length() > 36)
                    autoTitle = autoTitle.substring(0, 33) + "...";
                threadNode.setProperty(IDs::title, autoTitle, nullptr);
            }
        }

        juce::ValueTree msgNode(IDs::AGENT_MESSAGE);
        msgNode.setProperty(IDs::id, message.messageId.isNotEmpty() ? message.messageId : juce::Uuid().toString(), nullptr);
        msgNode.setProperty(IDs::role, message.role.isNotEmpty() ? message.role : juce::String("agent"), nullptr);
        msgNode.setProperty(IDs::title, message.header, nullptr);
        msgNode.setProperty(IDs::body, message.body, nullptr);
        if (message.suggestedPrompt.isNotEmpty())
            msgNode.setProperty(IDs::suggestedPrompt, message.suggestedPrompt, nullptr);
        if (message.providerId.isNotEmpty())
            msgNode.setProperty(IDs::providerId, message.providerId, nullptr);
        msgNode.setProperty(IDs::updatedAt, nowIso, nullptr);
        if (message.totalTokens > 0 || message.inputTokens > 0 || message.outputTokens > 0)
        {
            msgNode.setProperty(IDs::inputTokens, message.inputTokens, nullptr);
            msgNode.setProperty(IDs::outputTokens, message.outputTokens, nullptr);
            msgNode.setProperty(IDs::totalTokens, message.totalTokens, nullptr);
            msgNode.setProperty(IDs::tokensEstimated, message.tokensEstimated, nullptr);
        }
        const auto toolsJson = serializeToolActivities(message.toolActivities);
        if (toolsJson.isNotEmpty())
            msgNode.setProperty(IDs::toolActivitiesJson, toolsJson, nullptr);
        const auto actionsJson = serializeActionCards(message.actionCards);
        if (actionsJson.isNotEmpty())
            msgNode.setProperty(IDs::actionCardsJson, actionsJson, nullptr);
        const auto dawActionsJsonStr = serializeDawActions(message.dawActions);
        if (dawActionsJsonStr.isNotEmpty())
            msgNode.setProperty(IDs::dawActionsJson, dawActionsJsonStr, nullptr);

        threadNode.addChild(msgNode, -1, nullptr);
        threadNode.setProperty(IDs::updatedAt, nowIso, nullptr);

        // Keep thread bounded at 120 persisted turns per thread
        while (threadNode.getNumChildren() > 120)
            threadNode.removeChild(0, nullptr);
    }

    void AgentThreadState::clearThread(const juce::String& threadId)
    {
        auto threadNode = findThreadNode(threadId);
        if (threadNode.isValid())
            threadNode.removeAllChildren(nullptr);
    }

    juce::Array<juce::var> AgentThreadState::buildRecentHistoryVar(const juce::String& threadId, int maxMessages) const
    {
        juce::Array<juce::var> out;
        auto msgs = getMessages(threadId);
        const int startIdx = juce::jmax(0, (int)msgs.size() - juce::jmax(1, maxMessages));
        for (int i = startIdx; i < (int)msgs.size(); ++i)
        {
            juce::DynamicObject::Ptr item = new juce::DynamicObject();
            item->setProperty("role", msgs[(size_t)i].role);
            item->setProperty("text", msgs[(size_t)i].body.substring(0, 500));
            out.add(juce::var(item.get()));
        }
        return out;
    }

    juce::ValueTree AgentThreadState::findThreadNode(const juce::String& threadId) const
    {
        auto root = getAgentChatNodeConst();
        if (!root.isValid())
            return {};
        for (int i = 0; i < root.getNumChildren(); ++i)
        {
            auto child = root.getChild(i);
            if (child.hasType(IDs::AGENT_THREAD)
                && child.getProperty(IDs::threadId).toString() == threadId)
            {
                return child;
            }
        }
        return {};
    }

    juce::ValueTree AgentThreadState::getOrCreateThreadNode(const juce::String& threadId)
    {
        const juce::String tid = threadId.isNotEmpty() ? threadId : ensureDefaultThread();
        auto existing = findThreadNode(tid);
        if (existing.isValid())
            return existing;

        auto root = getOrCreateAgentChatNode();
        juce::ValueTree threadNode(IDs::AGENT_THREAD);
        threadNode.setProperty(IDs::threadId, tid, nullptr);
        threadNode.setProperty(IDs::title, "Session Thread", nullptr);
        threadNode.setProperty(IDs::providerId, "apollo_local", nullptr);
        threadNode.setProperty(IDs::agencyMode, agencyModeToWireString(getSavedAgencyMode()), nullptr);
        threadNode.setProperty(IDs::updatedAt, juce::Time::getCurrentTime().toISO8601(true), nullptr);
        root.addChild(threadNode, -1, nullptr);
        return threadNode;
    }
}
