/*
  ==============================================================================

    AgentBridgeClient.cpp

    Implementation of additive Slice 5A JSON-RPC 2.0 client helpers for
    Apollo's RSI feedback, GEPA GenrePack proposals, and human-gated promotion.

  ==============================================================================
*/

#include "AgentBridgeClient.h"
#include <thread>

//==============================================================================
AgentBridgeClient::RpcResponse AgentBridgeClient::RpcResponse::fromJsonString(
    const juce::String& methodName,
    const juce::String& reqId,
    const juce::String& bodyJson)
{
    RpcResponse resp;
    resp.method = methodName;
    resp.requestId = reqId;

    auto parsed = juce::JSON::parse(bodyJson);
    auto* obj = parsed.getDynamicObject();
    if (obj == nullptr)
    {
        resp.ok = false;
        resp.errorCode = -32700;
        resp.errorMessage = "Invalid JSON-RPC response payload";
        return resp;
    }

    if (obj->hasProperty("id") && !obj->getProperty("id").isVoid())
        resp.requestId = obj->getProperty("id").toString();

    if (auto* errObj = obj->getProperty("error").getDynamicObject())
    {
        resp.ok = false;
        resp.errorCode = (int)errObj->getProperty("code");
        resp.errorMessage = errObj->getProperty("message").toString();
        return resp;
    }

    if (obj->hasProperty("result"))
    {
        resp.ok = true;
        resp.result = obj->getProperty("result");
        return resp;
    }

    resp.ok = true;
    resp.result = parsed;
    return resp;
}

//==============================================================================
AgentBridgeClient::AgentBridgeClient(const juce::String& jsonRpcEndpoint)
    : endpointUrl(jsonRpcEndpoint),
      aliveFlag(std::make_shared<std::atomic<bool>>(true))
{
}

AgentBridgeClient::~AgentBridgeClient()
{
    if (aliveFlag)
        aliveFlag->store(false);
}

//==============================================================================
juce::String AgentBridgeClient::nextRequestId()
{
    const int seq = ++requestCounter;
    return "rsi_rpc_" + juce::String(seq);
}

juce::var AgentBridgeClient::buildJsonRpcEnvelope(const juce::String& method,
                                                  const juce::var& params,
                                                  const juce::String& requestId)
{
    juce::DynamicObject::Ptr env = new juce::DynamicObject();
    env->setProperty("jsonrpc", "2.0");
    env->setProperty("method", method);
    if (params.isObject())
        env->setProperty("params", params);
    else
        env->setProperty("params", juce::var(new juce::DynamicObject()));
    env->setProperty("id", requestId.isNotEmpty() ? requestId : ("rsi_" + juce::Uuid().toString().substring(0, 8)));
    return juce::var(env.get());
}

juce::var AgentBridgeClient::buildRecordRsiFeedbackParams(const ProducerFeedbackPayload& feedback)
{
    return feedback.toVar(SCHEMA_VERSION);
}

juce::var AgentBridgeClient::buildListRsiProposalsParams(const juce::String& genreId,
                                                         const juce::String& status)
{
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("schema_version", SCHEMA_VERSION);
    if (genreId.isNotEmpty())
        obj->setProperty("genre_id", genreId);
    if (status.isNotEmpty())
        obj->setProperty("status", status);
    return juce::var(obj.get());
}

juce::var AgentBridgeClient::buildGenerateRsiProposalsParams(const juce::String& genreId,
                                                             int minSignals,
                                                             int minSessions)
{
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("schema_version", SCHEMA_VERSION);
    if (genreId.isNotEmpty())
        obj->setProperty("genre_id", genreId);
    obj->setProperty("min_signals", juce::jmax(1, minSignals));
    obj->setProperty("min_sessions", juce::jmax(1, minSessions));
    return juce::var(obj.get());
}

juce::var AgentBridgeClient::buildApproveRsiProposalParams(const juce::String& proposalId)
{
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("schema_version", SCHEMA_VERSION);
    obj->setProperty("proposal_id", proposalId);
    return juce::var(obj.get());
}

juce::var AgentBridgeClient::buildRejectRsiProposalParams(const juce::String& proposalId,
                                                          const juce::String& reason)
{
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("schema_version", SCHEMA_VERSION);
    obj->setProperty("proposal_id", proposalId);
    if (reason.isNotEmpty())
        obj->setProperty("reason", reason);
    return juce::var(obj.get());
}

juce::var AgentBridgeClient::buildRollbackGenrePackParams(const juce::String& genreId,
                                                          const juce::String& targetVersion)
{
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("schema_version", SCHEMA_VERSION);
    obj->setProperty("genre_id", genreId);
    if (targetVersion.isNotEmpty())
        obj->setProperty("target_version", targetVersion);
    return juce::var(obj.get());
}

juce::var AgentBridgeClient::buildComposeGenreMixParams(const GenreMixRecipeSpec& recipe)
{
    return recipe.toVar(SCHEMA_VERSION);
}

juce::var AgentBridgeClient::buildOrchestrateVocalOverdubParams(const VocalOverdubRequestSpec& request)
{
    return request.toVar(SCHEMA_VERSION);
}

juce::var AgentBridgeClient::buildSaveThreadsParams(const juce::var& threadsPayload,
                                                    const juce::String& storagePath)
{
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("schema_version", SCHEMA_VERSION);

    if (auto* srcObj = threadsPayload.getDynamicObject())
    {
        for (const auto& prop : srcObj->getProperties())
        {
            if (prop.name.toString() != "schema_version")
                obj->setProperty(prop.name, prop.value);
        }
        if (!obj->hasProperty("threads"))
            obj->setProperty("threads", juce::Array<juce::var>());
    }
    else if (threadsPayload.isArray())
    {
        obj->setProperty("threads", threadsPayload);
    }
    else
    {
        obj->setProperty("threads", juce::Array<juce::var>());
    }

    if (storagePath.isNotEmpty())
        obj->setProperty("storage_path", storagePath);
    return juce::var(obj.get());
}

juce::var AgentBridgeClient::buildLoadThreadsParams(const juce::String& storagePath)
{
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("schema_version", SCHEMA_VERSION);
    if (storagePath.isNotEmpty())
        obj->setProperty("storage_path", storagePath);
    return juce::var(obj.get());
}

juce::var AgentBridgeClient::buildGetRsiModelStatusParams(const juce::String& registryPath)
{
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("schema_version", SCHEMA_VERSION);
    if (registryPath.isNotEmpty())
        obj->setProperty("registry_path", registryPath);
    return juce::var(obj.get());
}

juce::var AgentBridgeClient::buildPromoteRsiCheckpointParams(const juce::String& version,
                                                             const juce::String& ggufPath,
                                                             const juce::var& verdict,
                                                             const juce::String& baseModel,
                                                             const juce::String& expectedSha256,
                                                             const juce::String& registryPath)
{
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("schema_version", SCHEMA_VERSION);
    obj->setProperty("version", version);
    obj->setProperty("gguf_path", ggufPath);
    if (verdict.isObject())
        obj->setProperty("verdict", verdict);
    else if (verdict.isString() && verdict.toString().trim().isNotEmpty())
    {
        auto parsed = juce::JSON::parse(verdict.toString());
        if (parsed.isObject())
            obj->setProperty("verdict", parsed);
    }
    obj->setProperty("base_model", baseModel.isNotEmpty() ? baseModel : juce::String("gemma4"));
    if (expectedSha256.isNotEmpty())
        obj->setProperty("expected_sha256", expectedSha256);
    if (registryPath.isNotEmpty())
        obj->setProperty("registry_path", registryPath);
    return juce::var(obj.get());
}

juce::var AgentBridgeClient::buildRollbackRsiCheckpointParams(const juce::String& reason,
                                                              const juce::String& registryPath)
{
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("schema_version", SCHEMA_VERSION);
    obj->setProperty("reason", reason.isNotEmpty() ? reason : juce::String("manual"));
    if (registryPath.isNotEmpty())
        obj->setProperty("registry_path", registryPath);
    return juce::var(obj.get());
}

juce::var AgentBridgeClient::buildSetRsiDistillOptInParams(bool optIn,
                                                           const juce::var& providerAllowlist,
                                                           bool mergeAllowlist)
{
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("schema_version", SCHEMA_VERSION);
    obj->setProperty("rsi_frontier_distill_opt_in", optIn);
    if (providerAllowlist.isObject())
    {
        obj->setProperty("rsi_distill_provider_allowlist", providerAllowlist);
        obj->setProperty("merge_allowlist", mergeAllowlist);
    }
    return juce::var(obj.get());
}

juce::var AgentBridgeClient::buildExportRsiDistillBundleParams(const juce::String& outputDir,
                                                               const juce::String& strictLeakageMode,
                                                               const juce::String& bundleId)
{
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("schema_version", SCHEMA_VERSION);
    if (outputDir.isNotEmpty())
        obj->setProperty("output_dir", outputDir);
    const auto modeNorm = strictLeakageMode.trim().toLowerCase();
    obj->setProperty("strict_leakage_mode", (modeNorm == "raise") ? juce::String("raise") : juce::String("filter"));
    if (bundleId.isNotEmpty())
        obj->setProperty("bundle_id", bundleId);
    return juce::var(obj.get());
}

juce::var AgentBridgeClient::buildListGenrePacksParams(bool includeAbstract)
{
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("schema_version", SCHEMA_VERSION);
    obj->setProperty("include_abstract", includeAbstract);
    return juce::var(obj.get());
}

juce::var AgentBridgeClient::buildRepairHighlightedParams(const ProducerFeedbackPayload& critique,
                                                          const juce::var& scorePlan,
                                                          const juce::String& midiPath,
                                                          const juce::String& providerId)
{
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("schema_version", SCHEMA_VERSION);
    obj->setProperty("genre_id", critique.genreId.isNotEmpty() ? critique.genreId : juce::String("unknown"));
    obj->setProperty("session_id", critique.sessionId.isNotEmpty() ? critique.sessionId : juce::String("default"));
    if (critique.binaryLabel == 1 || critique.binaryLabel == -1)
        obj->setProperty("binary_label", critique.binaryLabel);
    if (critique.signalType.isNotEmpty())
        obj->setProperty("signal_type", critique.signalType);
    if (critique.planHash.isNotEmpty())
        obj->setProperty("plan_hash", critique.planHash);

    obj->setProperty("opinion_markdown", critique.opinionMarkdown.trim().substring(0, 2000));

    juce::Array<juce::var> secArr;
    for (const auto& s : critique.highlightedSections)
    {
        const auto trimmed = s.trim();
        if (trimmed.isNotEmpty())
            secArr.add(trimmed);
    }
    obj->setProperty("highlighted_sections", secArr);

    juce::Array<juce::var> rangeArr;
    for (const auto& r : critique.highlightedBarRanges)
    {
        const int lo = juce::jmax(0, juce::jmin(r.first, r.second));
        const int hi = juce::jmax(lo, juce::jmax(r.first, r.second));
        juce::Array<juce::var> pairArr;
        pairArr.add(lo);
        pairArr.add(hi);
        rangeArr.add(pairArr);
    }
    obj->setProperty("highlighted_bar_ranges", rangeArr);

    juce::Array<juce::var> trackArr;
    for (const auto& t : critique.highlightedTracks)
    {
        const auto trimmed = t.trim();
        if (trimmed.isNotEmpty())
            trackArr.add(trimmed);
    }
    obj->setProperty("highlighted_tracks", trackArr);

    if (scorePlan.isObject())
        obj->setProperty("score_plan", scorePlan);
    if (midiPath.isNotEmpty())
        obj->setProperty("midi_path", midiPath);
    const juce::String effectiveProvider = providerId.isNotEmpty() ? providerId : critique.providerTag;
    if (effectiveProvider.isNotEmpty())
        obj->setProperty("provider_id", effectiveProvider);

    return juce::var(obj.get());
}

std::vector<RsiProposalCardData> AgentBridgeClient::parseProposalsFromVar(const juce::var& payload)
{
    std::vector<RsiProposalCardData> out;
    if (payload.isArray())
    {
        if (auto* arr = payload.getArray())
        {
            for (const auto& item : *arr)
                out.push_back(RsiProposalCardData::fromVar(item));
        }
        return out;
    }

    if (auto* obj = payload.getDynamicObject())
    {
        if (auto* resObj = obj->getProperty("result").getDynamicObject())
        {
            if (auto* arr = resObj->getProperty("proposals").getArray())
            {
                for (const auto& item : *arr)
                    out.push_back(RsiProposalCardData::fromVar(item));
                return out;
            }
        }
        if (auto* arr = obj->getProperty("proposals").getArray())
        {
            for (const auto& item : *arr)
                out.push_back(RsiProposalCardData::fromVar(item));
            return out;
        }
        if (obj->hasProperty("proposal_id") || obj->hasProperty("genre_id"))
        {
            out.push_back(RsiProposalCardData::fromVar(payload));
        }
    }
    return out;
}

std::vector<RsiProposalCardData> AgentBridgeClient::parseProposalsFromJson(const juce::String& jsonStr)
{
    return parseProposalsFromVar(juce::JSON::parse(jsonStr));
}

//==============================================================================
juce::var AgentBridgeClient::recordRsiFeedback(const ProducerFeedbackPayload& feedback,
                                               ResponseCallback onResponse)
{
    return dispatchRpc(kMethodRecordRsiFeedback,
                       buildRecordRsiFeedbackParams(feedback),
                       std::move(onResponse));
}

juce::var AgentBridgeClient::listRsiProposals(const juce::String& genreId,
                                              const juce::String& status,
                                              ResponseCallback onResponse)
{
    return dispatchRpc(kMethodListRsiProposals,
                       buildListRsiProposalsParams(genreId, status),
                       std::move(onResponse));
}

juce::var AgentBridgeClient::generateRsiProposals(const juce::String& genreId,
                                                  int minSignals,
                                                  int minSessions,
                                                  ResponseCallback onResponse)
{
    return dispatchRpc(kMethodGenerateRsiProposals,
                       buildGenerateRsiProposalsParams(genreId, minSignals, minSessions),
                       std::move(onResponse));
}

juce::var AgentBridgeClient::approveRsiProposal(const juce::String& proposalId,
                                                ResponseCallback onResponse)
{
    return dispatchRpc(kMethodApproveRsiProposal,
                       buildApproveRsiProposalParams(proposalId),
                       std::move(onResponse));
}

juce::var AgentBridgeClient::rejectRsiProposal(const juce::String& proposalId,
                                               const juce::String& reason,
                                               ResponseCallback onResponse)
{
    return dispatchRpc(kMethodRejectRsiProposal,
                       buildRejectRsiProposalParams(proposalId, reason),
                       std::move(onResponse));
}

juce::var AgentBridgeClient::rollbackGenrePack(const juce::String& genreId,
                                               const juce::String& targetVersion,
                                               ResponseCallback onResponse)
{
    return dispatchRpc(kMethodRollbackGenrePack,
                       buildRollbackGenrePackParams(genreId, targetVersion),
                       std::move(onResponse));
}

juce::var AgentBridgeClient::composeGenreMix(const GenreMixRecipeSpec& recipe,
                                             ResponseCallback onResponse)
{
    return dispatchRpc(kMethodComposeGenreMix,
                       buildComposeGenreMixParams(recipe),
                       std::move(onResponse));
}

juce::var AgentBridgeClient::orchestrateVocalOverdub(const VocalOverdubRequestSpec& request,
                                                     ResponseCallback onResponse)
{
    return dispatchRpc(kMethodOrchestrateVocalOverdub,
                       buildOrchestrateVocalOverdubParams(request),
                       std::move(onResponse));
}

juce::var AgentBridgeClient::saveThreadsToBridge(const juce::var& threadsPayload,
                                                 const juce::String& storagePath,
                                                 ResponseCallback onResponse)
{
    return dispatchRpc(kMethodSaveThreads,
                       buildSaveThreadsParams(threadsPayload, storagePath),
                       std::move(onResponse));
}

juce::var AgentBridgeClient::loadThreadsFromBridge(const juce::String& storagePath,
                                                   ResponseCallback onResponse)
{
    return dispatchRpc(kMethodLoadThreads,
                       buildLoadThreadsParams(storagePath),
                       std::move(onResponse));
}

juce::var AgentBridgeClient::getRsiModelStatus(const juce::String& registryPath,
                                               ResponseCallback onResponse)
{
    return dispatchRpc(kMethodGetRsiModelStatus,
                       buildGetRsiModelStatusParams(registryPath),
                       std::move(onResponse));
}

juce::var AgentBridgeClient::promoteRsiCheckpoint(const juce::String& version,
                                                  const juce::String& ggufPath,
                                                  const juce::var& verdict,
                                                  const juce::String& baseModel,
                                                  const juce::String& expectedSha256,
                                                  const juce::String& registryPath,
                                                  ResponseCallback onResponse)
{
    return dispatchRpc(kMethodPromoteRsiCheckpoint,
                       buildPromoteRsiCheckpointParams(version, ggufPath, verdict, baseModel, expectedSha256, registryPath),
                       std::move(onResponse));
}

juce::var AgentBridgeClient::rollbackRsiCheckpoint(const juce::String& reason,
                                                   const juce::String& registryPath,
                                                   ResponseCallback onResponse)
{
    return dispatchRpc(kMethodRollbackRsiCheckpoint,
                       buildRollbackRsiCheckpointParams(reason, registryPath),
                       std::move(onResponse));
}

juce::var AgentBridgeClient::setRsiDistillOptIn(bool optIn,
                                                const juce::var& providerAllowlist,
                                                bool mergeAllowlist,
                                                ResponseCallback onResponse)
{
    return dispatchRpc(kMethodSetRsiDistillOptIn,
                       buildSetRsiDistillOptInParams(optIn, providerAllowlist, mergeAllowlist),
                       std::move(onResponse));
}

juce::var AgentBridgeClient::exportRsiDistillBundle(const juce::String& outputDir,
                                                    const juce::String& strictLeakageMode,
                                                    const juce::String& bundleId,
                                                    ResponseCallback onResponse)
{
    return dispatchRpc(kMethodExportRsiDistillBundle,
                       buildExportRsiDistillBundleParams(outputDir, strictLeakageMode, bundleId),
                       std::move(onResponse));
}

juce::var AgentBridgeClient::listGenrePacks(bool includeAbstract,
                                            ResponseCallback onResponse)
{
    return dispatchRpc(kMethodListGenrePacks,
                       buildListGenrePacksParams(includeAbstract),
                       std::move(onResponse));
}

juce::var AgentBridgeClient::repairHighlightedSections(const ProducerFeedbackPayload& critique,
                                                       const juce::var& scorePlan,
                                                       const juce::String& midiPath,
                                                       const juce::String& providerId,
                                                       ResponseCallback onResponse)
{
    return dispatchRpc(kMethodRepairHighlighted,
                       buildRepairHighlightedParams(critique, scorePlan, midiPath, providerId),
                       std::move(onResponse));
}

//==============================================================================
juce::var AgentBridgeClient::dispatchRpc(const juce::String& method,
                                         const juce::var& params,
                                         ResponseCallback onResponse)
{
    const juce::String reqId = nextRequestId();
    const juce::var envelope = buildJsonRpcEnvelope(method, params, reqId);

    if (transport)
    {
        transport(method, envelope, std::move(onResponse));
        return envelope;
    }

    if (!networkEnabled || endpointUrl.isEmpty())
    {
        if (onResponse)
        {
            RpcResponse offlineResp;
            offlineResp.ok = false;
            offlineResp.method = method;
            offlineResp.requestId = reqId;
            offlineResp.errorCode = -32000;
            offlineResp.errorMessage = "JSON-RPC network transport disabled";
            onResponse(offlineResp);
        }
        return envelope;
    }

    const juce::String urlCopy = endpointUrl;
    const juce::String payloadJson = juce::JSON::toString(envelope, true);
    auto alive = aliveFlag;

    std::thread([urlCopy, payloadJson, method, reqId, alive, cb = std::move(onResponse)]() mutable {
        RpcResponse resp;
        resp.method = method;
        resp.requestId = reqId;

        juce::URL url(urlCopy);
        url = url.withPOSTData(payloadJson);

        int statusCode = 0;
        auto options = juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inPostData)
                           .withExtraHeaders("Content-Type: application/json\r\n")
                           .withConnectionTimeoutMs(2500)
                           .withStatusCode(&statusCode);

        if (auto stream = url.createInputStream(options))
        {
            const juce::String body = stream->readEntireStreamAsString();
            resp = RpcResponse::fromJsonString(method, reqId, body);
            if (statusCode >= 400 && resp.ok)
            {
                resp.ok = false;
                resp.errorCode = statusCode;
                resp.errorMessage = "HTTP status " + juce::String(statusCode);
            }
        }
        else
        {
            resp.ok = false;
            resp.errorCode = -32001;
            resp.errorMessage = "Unable to connect to JSON-RPC endpoint";
        }

        if (!cb || !alive || !alive->load())
            return;

        if (juce::MessageManager::getInstanceWithoutCreating() != nullptr)
        {
            juce::MessageManager::callAsync([alive, cb = std::move(cb), resp]() mutable {
                if (alive && alive->load() && cb)
                    cb(resp);
            });
        }
        else
        {
            cb(resp);
        }
    }).detach();

    return envelope;
}
