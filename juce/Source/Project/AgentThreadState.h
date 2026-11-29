/*
  ==============================================================================

    AgentThreadState.h

    Modular `.mmg` persistence manager for Producer Agent chat threads,
    messages, collapsible tool activities, action cards, agency mode, and
    token badges. Operates directly on ProjectState's AGENT_CHAT ValueTree.

  ==============================================================================
*/

#pragma once

#include <juce_core/juce_core.h>
#include <juce_data_structures/juce_data_structures.h>
#include "ProjectState.h"
#include "../UI/Agent/AgentTypes.h"
#include <vector>

namespace Project
{
    struct PersistedAgentMessage
    {
        juce::String messageId;
        juce::String role; // "user" | "agent" | "system"
        juce::String header;
        juce::String body;
        juce::String suggestedPrompt;
        juce::String providerId;
        juce::String timestampIso;
        int inputTokens = 0;
        int outputTokens = 0;
        int totalTokens = 0;
        bool tokensEstimated = false;
        std::vector<ToolActivityItem> toolActivities;
        std::vector<AgentActionCardData> actionCards;
        std::vector<DawActionSpec> dawActions;
    };

    struct PersistedAgentThreadSummary
    {
        juce::String threadId;
        juce::String title;
        juce::String providerId;
        AgencyMode agencyMode = AgencyMode::OneClick;
        int messageCount = 0;
        juce::String updatedAtIso;
    };

    class AgentThreadState
    {
    public:
        explicit AgentThreadState(ProjectState& projectState);

        juce::ValueTree getOrCreateAgentChatNode();
        juce::ValueTree getAgentChatNodeConst() const;

        juce::String getActiveThreadId() const;
        void setActiveThreadId(const juce::String& threadId);

        AgencyMode getSavedAgencyMode() const;
        void setSavedAgencyMode(AgencyMode mode);

        bool getAttachSessionContext() const;
        void setAttachSessionContext(bool attached);

        juce::String createThread(const juce::String& title = "New Thread",
                                  const juce::String& providerId = "apollo_local",
                                  AgencyMode mode = AgencyMode::OneClick);
        juce::String findEmptyThreadId() const;
        juce::String createOrReuseEmptyThread(const juce::String& title = "New Thread",
                                              const juce::String& providerId = "apollo_local",
                                              AgencyMode mode = AgencyMode::OneClick);
        bool deleteThread(const juce::String& threadId);
        void updateThreadMetadata(const juce::String& threadId,
                                  const juce::String& providerId,
                                  AgencyMode mode);
        juce::String ensureDefaultThread();

        std::vector<PersistedAgentThreadSummary> listThreads() const;
        std::vector<PersistedAgentMessage> getMessages(const juce::String& threadId) const;

        void appendMessage(const juce::String& threadId, const PersistedAgentMessage& message);
        void clearThread(const juce::String& threadId);

        /** Build compact recent history array for AgentChatRequest */
        juce::Array<juce::var> buildRecentHistoryVar(const juce::String& threadId, int maxMessages = 10) const;

    private:
        juce::ValueTree findThreadNode(const juce::String& threadId) const;
        juce::ValueTree getOrCreateThreadNode(const juce::String& threadId);

        ProjectState& projectState;
    };
}
