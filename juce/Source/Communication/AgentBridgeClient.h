/*
  ==============================================================================

    AgentBridgeClient.h

    Additive JSON-RPC 2.0 client helpers for Slice 5A RSI workflows
    (strictly SCHEMA_VERSION = 1 compatible):
      - recordRsiFeedback(...)    -> rsi/record_feedback
      - listRsiProposals(...)     -> rsi/list_proposals
      - generateRsiProposals(...) -> rsi/generate_proposals
      - approveRsiProposal(...)   -> rsi/approve_proposal
      - rejectRsiProposal(...)    -> rsi/reject_proposal
      - rollbackGenrePack(...)    -> rsi/rollback_pack

  ==============================================================================
*/

#pragma once

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <atomic>
#include <functional>
#include <memory>
#include <vector>
#include "Messages.h"
#include "../UI/Agent/AgentTypes.h"

//==============================================================================
class AgentBridgeClient
{
public:
    struct RpcResponse
    {
        bool ok = false;
        juce::String method;
        juce::String requestId;
        juce::var result;
        int errorCode = 0;
        juce::String errorMessage;

        static RpcResponse fromJsonString(const juce::String& methodName,
                                          const juce::String& reqId,
                                          const juce::String& bodyJson);
    };

    using ResponseCallback = std::function<void(const RpcResponse&)>;
    using RpcTransport = std::function<void(const juce::String& method,
                                            const juce::var& requestEnvelope,
                                            ResponseCallback onResponse)>;

    //==============================================================================
    static constexpr const char* kMethodRecordRsiFeedback      = "rsi/record_feedback";
    static constexpr const char* kMethodListRsiProposals       = "rsi/list_proposals";
    static constexpr const char* kMethodGenerateRsiProposals   = "rsi/generate_proposals";
    static constexpr const char* kMethodApproveRsiProposal     = "rsi/approve_proposal";
    static constexpr const char* kMethodRejectRsiProposal      = "rsi/reject_proposal";
    static constexpr const char* kMethodRollbackGenrePack      = "rsi/rollback_pack";
    static constexpr const char* kMethodComposeGenreMix        = "genre/compose_mix";
    static constexpr const char* kMethodOrchestrateVocalOverdub = "vocal/orchestrate_overdub";
    static constexpr const char* kMethodSaveThreads            = "threads/save";
    static constexpr const char* kMethodLoadThreads            = "threads/load";
    static constexpr const char* kMethodGetRsiModelStatus      = "rsi/model_status";
    static constexpr const char* kMethodPromoteRsiCheckpoint   = "rsi/promote_checkpoint";
    static constexpr const char* kMethodRollbackRsiCheckpoint  = "rsi/rollback_checkpoint";
    static constexpr const char* kMethodSetRsiDistillOptIn     = "rsi/set_distill_opt_in";
    static constexpr const char* kMethodExportRsiDistillBundle = "rsi/export_distill_bundle";
    static constexpr const char* kMethodListGenrePacks         = "genre/list_packs";
    static constexpr const char* kMethodRepairHighlighted      = "rsi/repair_highlighted";

    explicit AgentBridgeClient(const juce::String& jsonRpcEndpoint = "http://127.0.0.1:8765");
    ~AgentBridgeClient();

    void setEndpointUrl(const juce::String& url) { endpointUrl = url; }
    juce::String getEndpointUrl() const { return endpointUrl; }

    /** Optional custom transport (primarily for deterministic headless unit tests). */
    void setTransport(RpcTransport customTransport) { transport = std::move(customTransport); }
    bool hasCustomTransport() const { return static_cast<bool>(transport); }

    /** Enable/disable live HTTP fallback when no custom transport is installed. */
    void setNetworkEnabled(bool enabled) { networkEnabled = enabled; }
    bool isNetworkEnabled() const { return networkEnabled; }

    //==============================================================================
    // Additive Slice 5A JSON-RPC helpers (non-blocking by default)
    juce::var recordRsiFeedback(const ProducerFeedbackPayload& feedback,
                                ResponseCallback onResponse = {});

    juce::var listRsiProposals(const juce::String& genreId = {},
                               const juce::String& status = {},
                               ResponseCallback onResponse = {});

    juce::var generateRsiProposals(const juce::String& genreId = {},
                                   int minSignals = 5,
                                   int minSessions = 2,
                                   ResponseCallback onResponse = {});

    juce::var approveRsiProposal(const juce::String& proposalId,
                                 ResponseCallback onResponse = {});

    juce::var rejectRsiProposal(const juce::String& proposalId,
                                const juce::String& reason = {},
                                ResponseCallback onResponse = {});

    juce::var rollbackGenrePack(const juce::String& genreId,
                                const juce::String& targetVersion = {},
                                ResponseCallback onResponse = {});

    //==============================================================================
    // Additive Slice 5B JSON-RPC helpers (strictly SCHEMA_VERSION = 1)
    juce::var composeGenreMix(const GenreMixRecipeSpec& recipe,
                              ResponseCallback onResponse = {});

    juce::var orchestrateVocalOverdub(const VocalOverdubRequestSpec& request,
                                      ResponseCallback onResponse = {});

    juce::var saveThreadsToBridge(const juce::var& threadsPayload,
                                  const juce::String& storagePath = {},
                                  ResponseCallback onResponse = {});

    juce::var loadThreadsFromBridge(const juce::String& storagePath = {},
                                    ResponseCallback onResponse = {});

    //==============================================================================
    // Additive Slice 6 / 6.5 JSON-RPC helpers (strictly SCHEMA_VERSION = 1)
    juce::var getRsiModelStatus(const juce::String& registryPath = {},
                                ResponseCallback onResponse = {});

    juce::var promoteRsiCheckpoint(const juce::String& version,
                                   const juce::String& ggufPath,
                                   const juce::var& verdict,
                                   const juce::String& baseModel = "gemma4",
                                   const juce::String& expectedSha256 = {},
                                   const juce::String& registryPath = {},
                                   ResponseCallback onResponse = {});

    juce::var rollbackRsiCheckpoint(const juce::String& reason = "manual",
                                    const juce::String& registryPath = {},
                                    ResponseCallback onResponse = {});

    juce::var setRsiDistillOptIn(bool optIn,
                                 const juce::var& providerAllowlist = {},
                                 bool mergeAllowlist = false,
                                 ResponseCallback onResponse = {});

    juce::var exportRsiDistillBundle(const juce::String& outputDir = {},
                                     const juce::String& strictLeakageMode = "filter",
                                     const juce::String& bundleId = {},
                                     ResponseCallback onResponse = {});

    juce::var listGenrePacks(bool includeAbstract = false,
                             ResponseCallback onResponse = {});

    //==============================================================================
    // Additive Slice 7 JSON-RPC helper (strictly SCHEMA_VERSION = 1)
    juce::var repairHighlightedSections(const ProducerFeedbackPayload& critique,
                                        const juce::var& scorePlan = {},
                                        const juce::String& midiPath = {},
                                        const juce::String& providerId = {},
                                        ResponseCallback onResponse = {});

    //==============================================================================
    // Pure JSON-RPC 2.0 payload builders & parsers (SCHEMA_VERSION = 1)
    static juce::var buildJsonRpcEnvelope(const juce::String& method,
                                          const juce::var& params,
                                          const juce::String& requestId = {});

    static juce::var buildRecordRsiFeedbackParams(const ProducerFeedbackPayload& feedback);
    static juce::var buildListRsiProposalsParams(const juce::String& genreId = {},
                                                 const juce::String& status = {});
    static juce::var buildGenerateRsiProposalsParams(const juce::String& genreId = {},
                                                     int minSignals = 5,
                                                     int minSessions = 2);
    static juce::var buildApproveRsiProposalParams(const juce::String& proposalId);
    static juce::var buildRejectRsiProposalParams(const juce::String& proposalId,
                                                  const juce::String& reason = {});
    static juce::var buildRollbackGenrePackParams(const juce::String& genreId,
                                                  const juce::String& targetVersion = {});
    static juce::var buildComposeGenreMixParams(const GenreMixRecipeSpec& recipe);
    static juce::var buildOrchestrateVocalOverdubParams(const VocalOverdubRequestSpec& request);
    static juce::var buildSaveThreadsParams(const juce::var& threadsPayload,
                                            const juce::String& storagePath = {});
    static juce::var buildLoadThreadsParams(const juce::String& storagePath = {});
    static juce::var buildGetRsiModelStatusParams(const juce::String& registryPath = {});
    static juce::var buildPromoteRsiCheckpointParams(const juce::String& version,
                                                     const juce::String& ggufPath,
                                                     const juce::var& verdict,
                                                     const juce::String& baseModel = "gemma4",
                                                     const juce::String& expectedSha256 = {},
                                                     const juce::String& registryPath = {});
    static juce::var buildRollbackRsiCheckpointParams(const juce::String& reason = "manual",
                                                      const juce::String& registryPath = {});
    static juce::var buildSetRsiDistillOptInParams(bool optIn,
                                                   const juce::var& providerAllowlist = {},
                                                   bool mergeAllowlist = false);
    static juce::var buildExportRsiDistillBundleParams(const juce::String& outputDir = {},
                                                       const juce::String& strictLeakageMode = "filter",
                                                       const juce::String& bundleId = {});
    static juce::var buildListGenrePacksParams(bool includeAbstract = false);
    static juce::var buildRepairHighlightedParams(const ProducerFeedbackPayload& critique,
                                                  const juce::var& scorePlan = {},
                                                  const juce::String& midiPath = {},
                                                  const juce::String& providerId = {});

    static std::vector<RsiProposalCardData> parseProposalsFromVar(const juce::var& payload);
    static std::vector<RsiProposalCardData> parseProposalsFromJson(const juce::String& jsonStr);

private:
    juce::var dispatchRpc(const juce::String& method,
                          const juce::var& params,
                          ResponseCallback onResponse);

    juce::String nextRequestId();

    juce::String endpointUrl;
    RpcTransport transport;
    bool networkEnabled = true;
    std::atomic<int> requestCounter { 0 };
    std::shared_ptr<std::atomic<bool>> aliveFlag;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AgentBridgeClient)
};
