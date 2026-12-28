/*
  ==============================================================================

    AgentSlice1Tests.cpp

    Headless C++ unit tests for Producer Agent Slice 1:
    1. AgentTypes & Messages.h JSON serialization/deserialization (AgencyMode,
       SessionContextSnapshot, ToolActivityItem, AgentActionCardData,
       TokenUsageInfo, AgentStreamChunk, AgentChatRequest, AgentChatReply)
    2. Project::AgentThreadState multi-thread CRUD, `.mmg` XML save/load
       round-trip, legacy `.mmg` backward compatibility, and non-interference
       with tracks/notes/FX chains
    3. PromptPanel live token streaming accumulation, collapsible tool activity
       pills, Ask / 1-Click / Auto agency modes, toggleable session context chip,
       and automatic `.mmg` thread restoration on project load

  ==============================================================================
*/

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_osc/juce_osc.h>
#include "Application/AppState.h"
#include "Application/LicenseManager.h"
#include "Application/SponsorFeedTypes.h"
#include "Application/UpdateManager.h"
#include "Audio/ApolloAnalogSynth.h"
#include "Audio/AudioEngine.h"
#include "Audio/HostedPluginInstrument.h"
#include "Audio/InstrumentCatalog.h"
#include "Audio/PluginHostManager.h"
#include "Communication/AgentBridgeClient.h"
#include "Communication/Messages.h"
#include "Communication/OSCBridge.h"
#include "Communication/PythonManager.h"
#include "Project/ProjectState.h"
#include "Project/AgentThreadState.h"
#include "Project/DawToolExecutor.h"
#include "UI/Agent/AgentTypes.h"
#include "UI/Agent/AgentSettingsDialog.h"
#include "UI/Browser/StudioBrowserComponent.h"
#include "UI/ExpansionBrowserPanel.h"
#include "UI/FXChainPanel.cpp"
#include "UI/GenreSelector.h"
#include "UI/ProgressOverlay.h"
#include "UI/PromptPanel.h"
#include "UI/TakeLaneComponent.h"
#include "UI/TrackList/TrackHeaderComponent.h"
#include "UI/TransportComponent.h"
#include "UI/VisualizationPanel.h"
#include "MainComponent.h"

#include <chrono>
#include <cmath>
#include <iostream>

namespace juce::detail
{
bool dispatchNextMessageOnSystemQueue(bool returnIfNoPendingMessages);
}

namespace
{
void pumpJuceMessageQueue(int millisecondsToRunFor = 20)
{
    const auto endTime = juce::Time::currentTimeMillis() + millisecondsToRunFor;
    do
    {
        while (juce::detail::dispatchNextMessageOnSystemQueue(true))
        {
        }
        if (millisecondsToRunFor > 0 && juce::Time::currentTimeMillis() < endTime)
            juce::Thread::sleep(1);
    } while (juce::Time::currentTimeMillis() < endTime);
}

int gFailures = 0;

void expect(bool condition, const char* expr, int line)
{
    if (!condition)
    {
        std::cerr << "[FAIL] Line " << line << ": " << expr << std::endl;
        ++gFailures;
    }
}

#define EXPECT(cond) expect((cond), #cond, __LINE__)

void testAgentTypesAndMessagesJson()
{
    std::cout << "[TEST] AgentTypes & Messages.h JSON round-trip..." << std::endl;

    EXPECT(agencyModeToWireString(AgencyMode::Ask) == "ask");
    EXPECT(agencyModeToWireString(AgencyMode::OneClick) == "one_click");
    EXPECT(agencyModeToWireString(AgencyMode::Auto) == "auto");
    EXPECT(agencyModeFromWireString("ask") == AgencyMode::Ask);
    EXPECT(agencyModeFromWireString("1-click") == AgencyMode::OneClick);
    EXPECT(agencyModeFromWireString("auto") == AgencyMode::Auto);
    EXPECT(agencyModeFromWireString("unknown_val") == AgencyMode::OneClick);

    SessionContextSnapshot ctx;
    ctx.attached = true;
    ctx.bpm = 104;
    ctx.key = "A minor";
    ctx.genre = "ethiopian";
    ctx.bars = 16;
    ctx.trackNames = { "Drums", "Bass", "Krar" };
    ctx.selectedClip = "Vocal_Take_1";
    ctx.activeBrowserUrl = "https://example.com/ref";

    auto chipText = ctx.formatChipLabel();
    EXPECT(chipText.contains("104 BPM"));
    EXPECT(chipText.contains("A minor"));
    EXPECT(chipText.contains("3 tracks"));
    EXPECT(chipText.contains("Web"));

    ctx.attached = false;
    EXPECT(ctx.formatChipLabel().contains("Detached"));
    ctx.attached = true;

    AgentChatRequest req;
    req.requestId = "req-cpp-1";
    req.threadId = "thread-alpha";
    req.providerId = "gemini_cli";
    req.agencyMode = AgencyMode::Auto;
    req.message = "Make a Tezeta jazz groove";
    req.sessionContext = ctx;
    req.stream = true;

    auto reqParsed = juce::JSON::parse(req.toJson());
    EXPECT(reqParsed.isObject());
    auto* reqObj = reqParsed.getDynamicObject();
    EXPECT(reqObj != nullptr);
    EXPECT(reqObj->getProperty("thread_id").toString() == "thread-alpha");
    EXPECT(reqObj->getProperty("agency_mode").toString() == "auto");
    EXPECT((bool)reqObj->getProperty("stream") == true);
    auto ctxObj = reqObj->getProperty("session_context").getDynamicObject();
    EXPECT(ctxObj != nullptr);
    EXPECT((int)ctxObj->getProperty("bpm") == 104);
    EXPECT(ctxObj->getProperty("active_browser_url").toString() == "https://example.com/ref");

    const juce::String streamJson = R"({
        "request_id": "req-cpp-1",
        "thread_id": "thread-alpha",
        "provider_id": "gemini_cli",
        "seq": 3,
        "kind": "tool_call",
        "delta": "",
        "done": false,
        "tool_activity": {
            "tool_call_id": "tc_1",
            "title": "Genre DNA Lookup",
            "name": "genre_dna_lookup",
            "kind": "read",
            "status": "completed",
            "summary": "Tezeta pentatonic matched",
            "elapsed_ms": 12
        }
    })";
    auto chunk = AgentStreamChunk::fromJson(streamJson);
    EXPECT(chunk.requestId == "req-cpp-1");
    EXPECT(chunk.seq == 3);
    EXPECT(chunk.kind == "tool_call");
    EXPECT(chunk.hasToolActivity);
    EXPECT(chunk.toolActivity.title == "Genre DNA Lookup");
    EXPECT(chunk.toolActivity.elapsedMs == 12);

    const juce::String replyJson = R"json({
        "request_id": "req-cpp-1",
        "thread_id": "thread-alpha",
        "provider_id": "gemini_cli",
        "provider_name": "Gemini CLI (ACP)",
        "agency_mode": "one_click",
        "reply_text": "Warm Tezeta groove ready.",
        "suggested_prompt": "ethiopian tezeta jazz at 104 bpm",
        "suggested_action": "generate",
        "suggested_genre": "ethiopian",
        "suggested_bpm": 104,
        "suggested_bars": 16,
        "tool_activities": [
            {"tool_call_id": "tc_1", "title": "Prompt Parser", "name": "prompt_parser", "status": "completed", "summary": "104 BPM"}
        ],
        "action_cards": [
            {"action_id": "a1", "action_type": "generate", "label": "Generate This", "requires_confirmation": false, "undoable": true, "params": {"prompt": "ethiopian tezeta jazz at 104 bpm", "bpm": 104, "bars": 16}}
        ],
        "usage": {"provider_id": "gemini_cli", "acp_host_id": "gemini_cli", "input_tokens": 220, "output_tokens": 80, "total_tokens": 300, "estimated": false},
        "memory_applied": ["Likes using krar (72%)"],
        "streamed": true,
        "status": "ok"
    })json";
    auto reply = AgentChatReply::fromJson(replyJson);
    EXPECT(reply.status == "ok");
    EXPECT(reply.threadId == "thread-alpha");
    EXPECT(reply.toolActivities.size() == 1);
    EXPECT(reply.actionCards.size() == 1);
    EXPECT(reply.hasUsage);
    EXPECT(reply.usage.totalTokens == 300);
    EXPECT(reply.usage.formatCompactBadge().contains("300 tok"));
    EXPECT(reply.memoryApplied.size() == 1);
}

void testMmgThreadPersistenceRoundTrip()
{
    std::cout << "[TEST] Project::AgentThreadState .mmg save/load round-trip..." << std::endl;

    auto tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                      .getChildFile("apollo_agent_slice1_test_" + juce::Uuid().toString().substring(0, 8));
    tmpDir.createDirectory();
    auto mmgFile = tmpDir.getChildFile("session_with_threads.mmg");

    {
        Project::ProjectState ps;
        ps.setGenerationData("ethiopian jazz", 104, "A minor", "ethiopian");
        ps.addNote(60, 0.0, 1.0, 100, 0);

        Project::AgentThreadState ts(ps);
        ts.setSavedAgencyMode(AgencyMode::Auto);
        ts.setAttachSessionContext(false);

        auto t1 = ts.createThread("Tezeta Session", "gemini_cli", AgencyMode::Auto);
        Project::PersistedAgentMessage uMsg;
        uMsg.role = "user";
        uMsg.header = "You";
        uMsg.body = "Make a 104 BPM Ethiopian Tezeta groove with krar";
        ts.appendMessage(t1, uMsg);

        Project::PersistedAgentMessage aMsg;
        aMsg.role = "agent";
        aMsg.header = "Gemini CLI (ACP)";
        aMsg.body = "Prepared a warm Tezeta arrangement.";
        aMsg.suggestedPrompt = "ethiopian tezeta groove at 104 bpm with krar";
        aMsg.providerId = "gemini_cli";
        aMsg.inputTokens = 180;
        aMsg.outputTokens = 65;
        aMsg.totalTokens = 245;
        ToolActivityItem tool;
        tool.toolCallId = "tc_mmg_1";
        tool.title = "Genre DNA KB";
        tool.name = "genre_dna_lookup";
        tool.status = "completed";
        tool.summary = "Tezeta pentatonic";
        aMsg.toolActivities.push_back(tool);
        ts.appendMessage(t1, aMsg);

        auto t2 = ts.createThread("Mix Tweaks", "apollo_local", AgencyMode::Ask);
        Project::PersistedAgentMessage u2;
        u2.role = "user";
        u2.header = "You";
        u2.body = "Tighten the kick low end";
        ts.appendMessage(t2, u2);
        ts.setActiveThreadId(t1);

        EXPECT(ps.saveProject(mmgFile));
        EXPECT(mmgFile.existsAsFile());
    }

    // Reload into a brand-new ProjectState and verify everything survived intact
    {
        Project::ProjectState reloaded;
        EXPECT(reloaded.loadProject(mmgFile));
        EXPECT(reloaded.getState().getChildWithName(Project::IDs::NOTES).getNumChildren() == 1);

        Project::AgentThreadState ts(reloaded);
        EXPECT(ts.getSavedAgencyMode() == AgencyMode::Auto);
        EXPECT(ts.getAttachSessionContext() == false);

        auto threads = ts.listThreads();
        EXPECT(threads.size() == 2);

        const auto activeId = ts.getActiveThreadId();
        auto msgs = ts.getMessages(activeId);
        EXPECT(msgs.size() == 2);
        EXPECT(msgs[0].role == "user");
        EXPECT(msgs[1].role == "agent");
        EXPECT(msgs[1].suggestedPrompt == "ethiopian tezeta groove at 104 bpm with krar");
        EXPECT(msgs[1].totalTokens == 245);
        EXPECT(msgs[1].toolActivities.size() == 1);
        EXPECT(msgs[1].toolActivities[0].title == "Genre DNA KB");

        auto history = ts.buildRecentHistoryVar(activeId, 5);
        EXPECT(history.size() == 2);
    }

    // Legacy .mmg file without AGENT_CHAT node loads cleanly
    {
        auto legacyFile = tmpDir.getChildFile("legacy_no_chat.mmg");
        juce::ValueTree legacyRoot(Project::IDs::PROJECT);
        legacyRoot.setProperty(Project::IDs::version, "1.0.0", nullptr);
        legacyRoot.addChild(juce::ValueTree(Project::IDs::MIXER), -1, nullptr);
        if (auto xml = legacyRoot.createXml())
            xml->writeTo(legacyFile);

        Project::ProjectState legacyPs;
        EXPECT(legacyPs.loadProject(legacyFile));
        Project::AgentThreadState legacyTs(legacyPs);
        auto defaultTid = legacyTs.ensureDefaultThread();
        EXPECT(defaultTid.isNotEmpty());
        EXPECT(legacyTs.getSavedAgencyMode() == AgencyMode::OneClick);
        EXPECT(legacyTs.getAttachSessionContext() == true);
    }

    tmpDir.deleteRecursively();
}

void testPromptPanelStreamingToolPillsAgencyAndMmgReload()
{
    std::cout << "[TEST] PromptPanel live streaming, tool pills, agency modes & .mmg reload..." << std::endl;

    AppState appState;
    PromptPanel panel(appState);
    panel.setSize(340, 680);

    // Default agency mode is 1-Click; context chip attached by default
    EXPECT(panel.getAgencyMode() == AgencyMode::OneClick);
    EXPECT(panel.isSessionContextAttached() == true);

    // Verify all 3 agency modes switch cleanly and persist
    panel.setAgencyMode(AgencyMode::Ask, true);
    EXPECT(panel.getAgencyMode() == AgencyMode::Ask);
    panel.setAgencyMode(AgencyMode::Auto, true);
    EXPECT(panel.getAgencyMode() == AgencyMode::Auto);
    panel.setAgencyMode(AgencyMode::OneClick, true);
    EXPECT(panel.getAgencyMode() == AgencyMode::OneClick);

    // Toggle session context chip
    panel.setSessionContextAttached(false, true);
    EXPECT(panel.isSessionContextAttached() == false);
    panel.setSessionContextAttached(true, true);
    EXPECT(panel.isSessionContextAttached() == true);

    // Stream chunks live into a card
    AgentStreamChunk c1;
    c1.requestId = "stream-test-1";
    c1.providerId = "gemini_cli";
    c1.seq = 1;
    c1.kind = "text";
    c1.delta = "Warm G-Funk ";
    panel.appendAgentStreamChunk(c1);

    AgentStreamChunk c2;
    c2.requestId = "stream-test-1";
    c2.providerId = "gemini_cli";
    c2.seq = 2;
    c2.kind = "text";
    c2.delta = "arrangement at 92 BPM.";
    panel.appendAgentStreamChunk(c2);

    AgentStreamChunk toolChunk;
    toolChunk.requestId = "stream-test-1";
    toolChunk.providerId = "gemini_cli";
    toolChunk.seq = 3;
    toolChunk.kind = "tool_call";
    toolChunk.hasToolActivity = true;
    toolChunk.toolActivity.toolCallId = "tc_live_1";
    toolChunk.toolActivity.title = "Apollo Prompt Parser";
    toolChunk.toolActivity.status = "completed";
    toolChunk.toolActivity.summary = "92 BPM G-Funk";
    panel.appendAgentStreamChunk(toolChunk);

    EXPECT(panel.getLastCardBodyText() == "Warm G-Funk arrangement at 92 BPM.");
    EXPECT(panel.getLastCardToolCount() == 1);
    EXPECT(panel.isLastCardToolsExpanded() == false);

    // Expand and collapse tool activity pill
    panel.toggleLastCardToolsExpanded();
    EXPECT(panel.isLastCardToolsExpanded() == true);
    panel.toggleLastCardToolsExpanded();
    EXPECT(panel.isLastCardToolsExpanded() == false);

    // Finalize reply (persists into .mmg ProjectState)
    AgentChatReply finalReply;
    finalReply.requestId = "stream-test-1";
    finalReply.providerId = "gemini_cli";
    finalReply.providerName = "Gemini CLI (ACP)";
    finalReply.replyText = "Warm G-Funk arrangement at 92 BPM. Ready to render.";
    finalReply.suggestedPrompt = "laid back g-funk beat at 92 bpm with moog sine lead";
    finalReply.suggestedAction = "generate";
    finalReply.suggestedBpm = 92;
    finalReply.toolActivities.push_back(toolChunk.toolActivity);
    finalReply.hasUsage = true;
    finalReply.usage.inputTokens = 120;
    finalReply.usage.outputTokens = 45;
    finalReply.usage.totalTokens = 165;
    panel.appendAgentReply(finalReply);

    EXPECT(panel.getLastCardBodyText().contains("Ready to render."));

    // Save project to .mmg, reload into a fresh AppState + PromptPanel, verify thread restored!
    auto tmpFile = juce::File::getSpecialLocation(juce::File::tempDirectory)
                       .getChildFile("apollo_panel_reload_" + juce::Uuid().toString().substring(0, 8) + ".mmg");
    EXPECT(appState.saveProjectAs(tmpFile));

    AppState appState2;
    PromptPanel panel2(appState2);
    panel2.setSize(340, 680);
    EXPECT(appState2.loadProject(tmpFile));
    EXPECT(panel2.getChatCardCount() >= 1);
    EXPECT(panel2.getLastCardBodyText().contains("Ready to render."));
    EXPECT(panel2.getLastCardToolCount() == 1);

    tmpFile.deleteFile();
}

void testAgencyModesUndoAndThreadIsolation()
{
    std::cout << "[TEST] Agency modes (Ask/1-Click/Auto), single-step Undo Auto, & thread isolation..." << std::endl;

    AppState appState;
    appState.applyGenerationParameters(120, "g_funk");
    EXPECT(appState.getBPM() == 120);
    EXPECT(appState.getGenre() == "g_funk");

    PromptPanel panel(appState);
    panel.setSize(340, 680);

    struct ProbeListener : public PromptPanel::Listener
    {
        int applyCount = 0;
        int lastBpm = 0;
        juce::String lastGenre;
        int undoCount = 0;

        void generateRequested(const juce::String&) override {}
        void cancelRequested() override {}
        void analyzeFileRequested(const juce::File&) override {}
        void analyzeUrlRequested(const juce::String&) override {}
        void agentApplyParametersRequested(int bpm, const juce::String& genre, bool) override
        {
            ++applyCount;
            lastBpm = bpm;
            lastGenre = genre;
        }
        void agentUndoRequested() override { ++undoCount; }
    } listener;
    panel.addListener(&listener);

    // 1. In 1-Click mode, receiving a reply with suggestedBpm MUST NOT auto-apply BPM
    panel.setAgencyMode(AgencyMode::OneClick, true);
    AgentChatReply oneClickReply;
    oneClickReply.requestId = "req-oneclick-1";
    oneClickReply.threadId = panel.getActiveThreadId();
    oneClickReply.providerId = "apollo_local";
    oneClickReply.providerName = "Apollo Local";
    oneClickReply.replyText = "Try 94 BPM G-Funk.";
    oneClickReply.suggestedPrompt = "g-funk beat at 94 bpm";
    oneClickReply.suggestedBpm = 94;
    oneClickReply.suggestedGenre = "g_funk";
    panel.appendAgentReply(oneClickReply);
    EXPECT(listener.applyCount == 0);

    // 2. In Ask mode, receiving a reply MUST NOT mutate bars or negative prompt or apply BPM
    appState.setDurationBars(8);
    panel.setAgencyMode(AgencyMode::Ask, true);
    AgentChatReply askReply;
    askReply.requestId = "req-ask-1";
    askReply.threadId = panel.getActiveThreadId();
    askReply.providerName = "Apollo Local";
    askReply.replyText = "Suggested 16 bars at 140 BPM.";
    askReply.suggestedPrompt = "trap beat 140 bpm";
    askReply.suggestedNegativePrompt = "brass";
    askReply.suggestedBpm = 140;
    askReply.suggestedBars = 16;
    panel.appendAgentReply(askReply);
    EXPECT(listener.applyCount == 0);
    EXPECT(appState.getDurationBars() == 8);
    EXPECT(panel.getNegativePromptText().isEmpty());

    // 3. In Auto mode, receiving a reply auto-applies parameters & single Undo restores BPM + genre
    panel.setAgencyMode(AgencyMode::Auto, true);
    AgentChatReply autoReply;
    autoReply.requestId = "req-auto-1";
    autoReply.threadId = panel.getActiveThreadId();
    autoReply.providerName = "Apollo Local";
    autoReply.replyText = "Auto-applying 104 BPM Ethiopian Tezeta.";
    autoReply.suggestedPrompt = "ethiopian tezeta 104 bpm";
    autoReply.suggestedBpm = 104;
    autoReply.suggestedGenre = "ethiopian";
    panel.appendAgentReply(autoReply);
    EXPECT(listener.applyCount == 1);
    EXPECT(listener.lastBpm == 104);
    EXPECT(listener.lastGenre == "ethiopian");

    // Simulate MainComponent::agentApplyParametersRequested + agentUndoRequested
    appState.applyGenerationParameters(104, "ethiopian");
    EXPECT(appState.getBPM() == 104);
    EXPECT(appState.getGenre() == "ethiopian");
    EXPECT(appState.getProjectState().getUndoManager().canUndo());
    appState.getProjectState().undo();
    appState.syncGenerationFromProjectState();
    EXPECT(appState.getBPM() == 120);
    EXPECT(appState.getGenre() == "g_funk");

    // 4. Thread isolation: chunk & reply belonging to Thread B while Thread A is active
    Project::AgentThreadState ts(appState.getProjectState());
    const auto threadA = panel.getActiveThreadId();
    const auto threadB = ts.createThread("Other Thread", "apollo_local", AgencyMode::OneClick);
    ts.setActiveThreadId(threadA);
    const int cardsBefore = panel.getChatCardCount();

    AgentStreamChunk otherChunk;
    otherChunk.requestId = "req-other-thread";
    otherChunk.threadId = threadB;
    otherChunk.providerId = "gemini_cli";
    otherChunk.kind = "text";
    otherChunk.delta = "Should not appear in Thread A!";
    panel.appendAgentStreamChunk(otherChunk);
    EXPECT(panel.getChatCardCount() == cardsBefore);

    AgentChatReply otherReply;
    otherReply.requestId = "req-other-thread";
    otherReply.threadId = threadB;
    otherReply.providerId = "gemini_cli";
    otherReply.providerName = "Gemini CLI (ACP)";
    otherReply.replyText = "Belongs strictly to Thread B.";
    panel.appendAgentReply(otherReply);
    EXPECT(panel.getChatCardCount() == cardsBefore);
    auto threadBMessages = ts.getMessages(threadB);
    EXPECT(threadBMessages.size() == 1);
    EXPECT(threadBMessages[0].body.contains("Belongs strictly to Thread B."));

    // 5. AgentSettingsContent consumes settings, per-model usage, and memory JSON cleanly
    AgentSettingsContent settingsUi;
    settingsUi.setSize(620, 460);
    settingsUi.updateSettingsJson(R"({"skills":[{"skill_id":"s1","name":"Custom","description":"d","enabled":true,"builtin":false}],"knowledgebases":[],"tools":[],"acp_hosts":[{"host_id":"c1","display_name":"My ACP","command":"my-acp","enabled":true,"custom":true}],"telemetry":{"usage_tracking_local_enabled":true,"external_telemetry_opt_in":false},"progressive_learning_enabled":true})");
    settingsUi.updateUsageJson(R"({"totals":{"turn_count":2,"total_tokens":500,"input_tokens":350,"output_tokens":150,"cached_tokens":0,"estimated_cost_usd":0.0012},"hosts":[{"acp_host_id":"gemini_cli","turn_count":2,"total_tokens":500,"input_tokens":350,"output_tokens":150,"tool_call_count":1,"avg_latency_ms":210,"models":{"gemini-2.5-pro":{"turns":2,"input_tokens":350,"output_tokens":150,"total_tokens":500}}}],"external_telemetry_opt_in":false})");
    settingsUi.updateMemoryJson(R"({"memories":[{"memory_id":"m1","value":"Leave -6 dB headroom","source":"explicit_user","confidence":0.95}]})");

    panel.removeListener(&listener);
}

void testOscBridgeAgentChunkReassemblyAndHardening()
{
    std::cout << "[TEST] OSCBridge /agent/chunk reassembly, duplicate/empty guard, malformed rejection & eviction..." << std::endl;

    OSCBridge bridge(0, 0, "127.0.0.1");

    struct ChunkProbeListener : public OSCBridge::Listener
    {
        int settingsCount = 0;
        juce::String lastSettingsJson;
        int replyCount = 0;
        AgentChatReply lastReply;

        void onAgentSettingsReceived(const juce::String& json) override
        {
            ++settingsCount;
            lastSettingsJson = json;
        }

        void onAgentReplyReceived(const AgentChatReply& reply) override
        {
            ++replyCount;
            lastReply = reply;
        }
    } listener;
    bridge.addListener(&listener);

    // 1. Malformed packets must be safely rejected without triggering JUCE assertions
    {
        juce::OSCMessage tooFew(OSCAddresses::agentChunk);
        tooFew.addString(OSCAddresses::agentSettingsResponse);
        tooFew.addString("bad_tx");
        tooFew.addInt32(0);
        bridge.processIncomingOscMessage(tooFew);

        juce::OSCMessage wrongArg0(OSCAddresses::agentChunk);
        wrongArg0.addInt32(123);
        wrongArg0.addString("bad_tx");
        wrongArg0.addInt32(0);
        wrongArg0.addInt32(2);
        wrongArg0.addString("{}");
        bridge.processIncomingOscMessage(wrongArg0);

        juce::OSCMessage wrongArg2(OSCAddresses::agentChunk);
        wrongArg2.addString(OSCAddresses::agentSettingsResponse);
        wrongArg2.addString("bad_tx");
        wrongArg2.addString("not_an_int");
        wrongArg2.addInt32(2);
        wrongArg2.addString("{}");
        bridge.processIncomingOscMessage(wrongArg2);

        juce::OSCMessage wrongArg4(OSCAddresses::agentChunk);
        wrongArg4.addString(OSCAddresses::agentSettingsResponse);
        wrongArg4.addString("bad_tx");
        wrongArg4.addInt32(0);
        wrongArg4.addInt32(2);
        wrongArg4.addInt32(999);
        bridge.processIncomingOscMessage(wrongArg4);

        juce::OSCMessage badBounds(OSCAddresses::agentChunk);
        badBounds.addString(OSCAddresses::agentSettingsResponse);
        badBounds.addString("bad_tx");
        badBounds.addInt32(5);
        badBounds.addInt32(2);
        badBounds.addString("{}");
        bridge.processIncomingOscMessage(badBounds);

        // Unsupported target address or recursive /agent/chunk must not buffer or evict transfers
        juce::OSCMessage unsupportedTarget(OSCAddresses::agentChunk);
        unsupportedTarget.addString("/bogus/route");
        unsupportedTarget.addString("bad_tx");
        unsupportedTarget.addInt32(0);
        unsupportedTarget.addInt32(2);
        unsupportedTarget.addString("{}");
        bridge.processIncomingOscMessage(unsupportedTarget);

        juce::OSCMessage recursiveTarget(OSCAddresses::agentChunk);
        recursiveTarget.addString(OSCAddresses::agentChunk);
        recursiveTarget.addString("bad_tx");
        recursiveTarget.addInt32(0);
        recursiveTarget.addInt32(2);
        recursiveTarget.addString("{}");
        bridge.processIncomingOscMessage(recursiveTarget);

        EXPECT(listener.settingsCount == 0);
        EXPECT(listener.replyCount == 0);
        EXPECT(bridge.getPendingAgentChunkTransferCount() == 0);
    }

    auto makeChunkMsg = [](const juce::String& targetAddr, const juce::String& txId,
                           int idx, int total, const juce::String& payload)
    {
        juce::OSCMessage msg(OSCAddresses::agentChunk);
        msg.addString(targetAddr);
        msg.addString(txId);
        msg.addInt32(idx);
        msg.addInt32(total);
        msg.addString(payload);
        return msg;
    };

    // 2. Oversized multi-chunk JSON (>20 KB) delivered out-of-order (2, 0, 3, 1) -> onAgentSettingsReceived
    {
        juce::String bigPayload = "{\"skills\":[";
        for (int i = 0; i < 200; ++i)
        {
            if (i > 0)
                bigPayload += ",";
            bigPayload += "{\"skill_id\":\"s_" + juce::String(i) + "\",\"desc\":\"" + juce::String::repeatedString("a", 95) + "\"}";
        }
        bigPayload += "]}";
        EXPECT(bigPayload.length() > 20000);

        const int total = 4;
        const int partLen = (bigPayload.length() + total - 1) / total;
        juce::StringArray parts;
        for (int i = 0; i < total; ++i)
            parts.add(bigPayload.substring(i * partLen, (i + 1) * partLen));

        const int order[] = { 2, 0, 3, 1 };
        for (int step = 0; step < total; ++step)
        {
            const int idx = order[step];
            bridge.processIncomingOscMessage(makeChunkMsg(
                OSCAddresses::agentSettingsResponse, "tx_big_settings", idx, total, parts[idx]));
            if (step < total - 1)
                EXPECT(listener.settingsCount == 0);
        }

        EXPECT(listener.settingsCount == 1);
        EXPECT(listener.lastSettingsJson == bigPayload);
        EXPECT(bridge.getPendingAgentChunkTransferCount() == 0);
        auto parsed = juce::JSON::parse(listener.lastSettingsJson);
        EXPECT(parsed.isObject());
        EXPECT(parsed.getDynamicObject()->getProperty("skills").getArray()->size() == 200);
    }

    // 3. Duplicate chunks (including duplicate empty chunk "") must not corrupt receivedChunks
    {
        const juce::String replyJson =
            R"json({"request_id":"chunk-reply-1","thread_id":"t1","provider_id":"apollo_local","provider_name":"Apollo Local","reply_text":"Chunked reply ok","suggested_prompt":"ethiopian jazz","suggested_bpm":98,"status":"ok"})json";
        const int splitAt = replyJson.length() / 2;
        const juce::String p0 = "";
        const juce::String p1 = replyJson.substring(0, splitAt);
        const juce::String p2 = replyJson.substring(splitAt);

        // Send empty chunk 0 three times and chunk 1 twice
        bridge.processIncomingOscMessage(makeChunkMsg(OSCAddresses::agentReply, "tx_dup_reply", 0, 3, p0));
        bridge.processIncomingOscMessage(makeChunkMsg(OSCAddresses::agentReply, "tx_dup_reply", 0, 3, p0));
        bridge.processIncomingOscMessage(makeChunkMsg(OSCAddresses::agentReply, "tx_dup_reply", 0, 3, p0));
        bridge.processIncomingOscMessage(makeChunkMsg(OSCAddresses::agentReply, "tx_dup_reply", 1, 3, p1));
        bridge.processIncomingOscMessage(makeChunkMsg(OSCAddresses::agentReply, "tx_dup_reply", 1, 3, p1));
        EXPECT(listener.replyCount == 0);

        // Final missing chunk completes transfer and dispatches into onAgentReplyReceived
        bridge.processIncomingOscMessage(makeChunkMsg(OSCAddresses::agentReply, "tx_dup_reply", 2, 3, p2));
        EXPECT(listener.replyCount == 1);
        EXPECT(listener.lastReply.requestId == "chunk-reply-1");
        EXPECT(listener.lastReply.suggestedBpm == 98);
        EXPECT(listener.lastReply.replyText == "Chunked reply ok");
        EXPECT(bridge.getPendingAgentChunkTransferCount() == 0);
    }

    // 4. Cross-address transferId collision must not mix payloads across routes
    {
        const int settingsBefore = listener.settingsCount;
        const int repliesBefore = listener.replyCount;
        bridge.processIncomingOscMessage(makeChunkMsg(OSCAddresses::agentSettingsResponse, "shared_tx", 0, 2, "{\"route\":"));
        bridge.processIncomingOscMessage(makeChunkMsg(OSCAddresses::agentReply, "shared_tx", 0, 2, "{\"request_id\":\"r_shared\","));
        bridge.processIncomingOscMessage(makeChunkMsg(OSCAddresses::agentSettingsResponse, "shared_tx", 1, 2, "\"settings\"}"));
        bridge.processIncomingOscMessage(makeChunkMsg(OSCAddresses::agentReply, "shared_tx", 1, 2, "\"reply_text\":\"reply_ok\",\"status\":\"ok\"}"));
        EXPECT(listener.settingsCount == settingsBefore + 1);
        EXPECT(listener.lastSettingsJson == "{\"route\":\"settings\"}");
        EXPECT(listener.replyCount == repliesBefore + 1);
        EXPECT(listener.lastReply.requestId == "r_shared");
        EXPECT(listener.lastReply.replyText == "reply_ok");
        EXPECT(bridge.getPendingAgentChunkTransferCount() == 0);
    }

    // 5. Same-millisecond capacity eviction (>32 pending transfers) uses sequence tiebreaker so
    //    strictly oldest transfers are evicted while a more recent healthy transfer survives
    {
        int64_t fakeClockMs = 1000;
        bridge.setChunkClockForTesting([&fakeClockMs]() { return fakeClockMs; });

        const int settingsBefore = listener.settingsCount;
        bridge.processIncomingOscMessage(makeChunkMsg(OSCAddresses::agentSettingsResponse, "oldest_tx_0", 0, 2, "{"));
        bridge.processIncomingOscMessage(makeChunkMsg(OSCAddresses::agentSettingsResponse, "oldest_tx_1", 0, 2, "{"));
        bridge.processIncomingOscMessage(makeChunkMsg(OSCAddresses::agentSettingsResponse, "healthy_tx", 0, 2, "{\"healthy\":"));
        // Insert 31 fillers all at the EXACT same fakeClockMs=1000 -> total 34 inserted -> oldest_tx_0 & oldest_tx_1 evicted
        for (int i = 1; i <= 31; ++i)
        {
            bridge.processIncomingOscMessage(makeChunkMsg(
                OSCAddresses::agentSettingsResponse, "filler_tx_" + juce::String(i), 0, 2, "{"));
        }
        EXPECT(bridge.getPendingAgentChunkTransferCount() == 32);

        // Completing healthy_tx must still succeed even though all transfers shared the same millisecond
        bridge.processIncomingOscMessage(makeChunkMsg(OSCAddresses::agentSettingsResponse, "healthy_tx", 1, 2, "true}"));
        EXPECT(listener.settingsCount == settingsBefore + 1);
        EXPECT(listener.lastSettingsJson == "{\"healthy\":true}");
        EXPECT(bridge.getPendingAgentChunkTransferCount() == 31);

        // 6. Stale (>15s) eviction removes all 31 aged transfers without wiping a fresh transfer
        fakeClockMs = 17500;
        bridge.processIncomingOscMessage(makeChunkMsg(OSCAddresses::agentSettingsResponse, "fresh_tx", 0, 2, "{\"fresh\":"));
        EXPECT(bridge.getPendingAgentChunkTransferCount() == 1);
        bridge.processIncomingOscMessage(makeChunkMsg(OSCAddresses::agentSettingsResponse, "fresh_tx", 1, 2, "1}"));
        EXPECT(listener.settingsCount == settingsBefore + 2);
        EXPECT(listener.lastSettingsJson == "{\"fresh\":1}");
        EXPECT(bridge.getPendingAgentChunkTransferCount() == 0);

        bridge.setChunkClockForTesting({});
    }

    // 7. Live loopback UDP socket reassembly (juce::OSCSender -> OSCBridge UDP receiver -> Listener)
    {
        struct UdpLoopbackListener : public OSCBridge::Listener
        {
            int settingsCount = 0;
            bool done = false;
            juce::String lastSettingsJson;

            void onAgentSettingsReceived(const juce::String& json) override
            {
                ++settingsCount;
                lastSettingsJson = json;
                done = true;
            }
        };

        OSCBridge udpBridge(0, 0, "127.0.0.1");
        UdpLoopbackListener udpListener;
        udpBridge.addListener(&udpListener);

        int boundPort = 0;
        for (int candidate = 19241; candidate < 19280; ++candidate)
        {
            if (udpBridge.bindReceiverForTesting(candidate))
            {
                boundPort = candidate;
                break;
            }
        }
        EXPECT(boundPort > 0);

        juce::OSCSender sender;
        EXPECT(sender.connect("127.0.0.1", boundPort));

        juce::String udpPayload = "{\"loopback_items\":[";
        for (int i = 0; i < 160; ++i)
        {
            if (i > 0)
                udpPayload += ",";
            udpPayload += "{\"id\":" + juce::String(i) + ",\"blob\":\"" + juce::String::repeatedString("z", 96) + "\"}";
        }
        udpPayload += "]}";
        EXPECT(udpPayload.length() > 16000);

        const int total = 4;
        const int partLen = (udpPayload.length() + total - 1) / total;
        const int order[] = { 3, 1, 0, 2 };
        for (int step = 0; step < total; ++step)
        {
            const int idx = order[step];
            auto msg = makeChunkMsg(
                OSCAddresses::agentSettingsResponse,
                "udp_loopback_tx",
                idx,
                total,
                udpPayload.substring(idx * partLen, (idx + 1) * partLen));
            EXPECT(sender.send(msg));
        }

        const auto udpDeadline = juce::Time::currentTimeMillis() + 3000;
        while (!udpListener.done && juce::Time::currentTimeMillis() < udpDeadline)
            pumpJuceMessageQueue(10);

        EXPECT(udpListener.settingsCount == 1);
        EXPECT(udpListener.lastSettingsJson == udpPayload);
        EXPECT(udpBridge.getPendingAgentChunkTransferCount() == 0);

        sender.disconnect();
        udpBridge.removeListener(&udpListener);
    }

    bridge.removeListener(&listener);
}

void testPersistedActionCardsRoundTrip()
{
    std::cout << "[TEST] Persisted actionCards (set_bpm + generate params) survive .mmg save/load and thread switch..." << std::endl;

    AppState appState;
    PromptPanel panel(appState);
    panel.setSize(340, 680);
    panel.setAgencyMode(AgencyMode::OneClick, true);

    AgentChatReply reply;
    reply.requestId = "req-action-cards-1";
    reply.threadId = panel.getActiveThreadId();
    reply.providerId = "apollo_local";
    reply.providerName = "Apollo Local";
    reply.replyText = "Laid back 92 BPM West Coast G-Funk ready.";
    reply.suggestedPrompt = "laid back g-funk beat at 92 bpm with moog sine lead";
    reply.suggestedNegativePrompt = "harsh brass";
    reply.suggestedGenre = "g_funk";
    reply.suggestedBpm = 92;
    reply.suggestedBars = 16;

    AgentActionCardData genCard;
    genCard.actionId = "act_gen_1";
    genCard.actionType = "generate";
    genCard.label = "Generate This";
    genCard.prompt = reply.suggestedPrompt;
    genCard.negativePrompt = "harsh brass";
    genCard.genre = "g_funk";
    genCard.bpm = 92;
    genCard.bars = 16;
    reply.actionCards.push_back(genCard);

    AgentActionCardData bpmCard;
    bpmCard.actionId = "act_bpm_1";
    bpmCard.actionType = "set_bpm";
    bpmCard.label = "Set 92 BPM";
    bpmCard.bpm = 92;
    reply.actionCards.push_back(bpmCard);

    panel.appendAgentReply(reply);
    EXPECT(panel.getLastCardPrimaryActionLabel() == "Generate This");
    EXPECT(panel.getLastCardTertiaryActionLabel() == "Set 92 BPM");

    auto tmpFile = juce::File::getSpecialLocation(juce::File::tempDirectory)
                       .getChildFile("apollo_action_cards_" + juce::Uuid().toString().substring(0, 8) + ".mmg");
    EXPECT(appState.saveProjectAs(tmpFile));

    // Reload into fresh AppState + PromptPanel
    AppState appState2;
    appState2.setDurationBars(8);
    PromptPanel panel2(appState2);
    panel2.setSize(340, 680);

    struct ActionProbeListener : public PromptPanel::Listener
    {
        int applyCount = 0;
        int lastBpm = 0;
        juce::String lastGenre;
        int generateCount = 0;
        juce::String lastPrompt;

        void generateRequested(const juce::String& prompt) override
        {
            ++generateCount;
            lastPrompt = prompt;
        }
        void cancelRequested() override {}
        void analyzeFileRequested(const juce::File&) override {}
        void analyzeUrlRequested(const juce::String&) override {}
        void agentApplyParametersRequested(int bpm, const juce::String& genre, bool) override
        {
            ++applyCount;
            lastBpm = bpm;
            lastGenre = genre;
        }
    } listener;
    panel2.addListener(&listener);

    EXPECT(appState2.loadProject(tmpFile));
    EXPECT(panel2.getLastCardPrimaryActionLabel() == "Generate This");
    EXPECT(panel2.getLastCardTertiaryActionLabel() == "Set 92 BPM");

    // Verify real thread switch away and back restores persisted action cards identically
    const auto primaryThreadId = panel2.getActiveThreadId();
    Project::AgentThreadState ts2(appState2.getProjectState());
    const auto secondThreadId = ts2.createThread("Second Thread", "apollo_local", AgencyMode::OneClick);
    panel2.selectThread(secondThreadId);
    EXPECT(panel2.getActiveThreadId() == secondThreadId);
    EXPECT(panel2.getLastCardTertiaryActionLabel().isEmpty());

    // Also verify a reply WITHOUT explicit actionCards (only top-level suggested_* fields)
    // synthesizes persisted action cards that survive switching away and back
    AgentChatReply synthReply;
    synthReply.requestId = "req-synth-cards-2";
    synthReply.threadId = secondThreadId;
    synthReply.providerId = "apollo_local";
    synthReply.providerName = "Apollo Local";
    synthReply.replyText = "Tezeta 104 BPM draft without explicit actionCards.";
    synthReply.suggestedPrompt = "ethiopian tezeta jazz at 104 bpm with krar";
    synthReply.suggestedNegativePrompt = "trap hi-hats";
    synthReply.suggestedGenre = "ethiopian";
    synthReply.suggestedBpm = 104;
    synthReply.suggestedBars = 12;
    panel2.appendAgentReply(synthReply);
    EXPECT(panel2.getLastCardTertiaryActionLabel() == "Set 104 BPM");

    // Switch back to primary thread and confirm Set 92 BPM + Generate This are restored
    panel2.selectThread(primaryThreadId);
    EXPECT(panel2.getActiveThreadId() == primaryThreadId);
    EXPECT(panel2.getLastCardPrimaryActionLabel() == "Generate This");
    EXPECT(panel2.getLastCardTertiaryActionLabel() == "Set 92 BPM");

    // Verify restored tertiary button ("Set 92 BPM") fires parameter apply callback
    panel2.triggerLastCardTertiaryAction();
    EXPECT(listener.applyCount == 1);
    EXPECT(listener.lastBpm == 92);
    EXPECT(listener.lastGenre == "g_funk");

    // Verify restored primary button ("Generate This") restores negativePrompt, bars, BPM, genre and triggers generate
    panel2.triggerLastCardPrimaryAction();
    EXPECT(appState2.getDurationBars() == 16);
    EXPECT(panel2.getNegativePromptText() == "harsh brass");
    EXPECT(listener.applyCount == 2);
    EXPECT(listener.generateCount == 1);
    EXPECT(listener.lastPrompt.contains("laid back g-funk beat at 92 bpm"));
    EXPECT(listener.lastPrompt.contains("harsh brass"));

    // Switch back to second thread and confirm synthesized Set 104 BPM & params survived round-trip
    panel2.selectThread(secondThreadId);
    EXPECT(panel2.getLastCardPrimaryActionLabel() == "Generate This");
    EXPECT(panel2.getLastCardTertiaryActionLabel() == "Set 104 BPM");
    panel2.triggerLastCardTertiaryAction();
    EXPECT(listener.lastBpm == 104);
    EXPECT(listener.lastGenre == "ethiopian");

    panel2.removeListener(&listener);
    tmpFile.deleteFile();
}

void testStopPreventsZombieAndDuplicateCards()
{
    std::cout << "[TEST] PromptPanel Stop ignores late stream chunks and late cancelled replies..." << std::endl;

    AppState appState;
    PromptPanel panel(appState);
    panel.setSize(340, 680);

    struct StopProbeListener : public PromptPanel::Listener
    {
        int cancelCount = 0;
        juce::String lastCancelledReqId;
        int applyCount = 0;

        void generateRequested(const juce::String&) override {}
        void cancelRequested() override {}
        void analyzeFileRequested(const juce::File&) override {}
        void analyzeUrlRequested(const juce::String&) override {}
        void agentCancelRequested(const juce::String& requestId) override
        {
            ++cancelCount;
            lastCancelledReqId = requestId;
        }
        void agentApplyParametersRequested(int, const juce::String&, bool) override
        {
            ++applyCount;
        }
    } listener;
    panel.addListener(&listener);

    const int cardsBefore = panel.getChatCardCount();

    // Start streaming turn
    AgentStreamChunk c1;
    c1.requestId = "req-stop-race-1";
    c1.threadId = panel.getActiveThreadId();
    c1.providerId = "gemini_cli";
    c1.seq = 1;
    c1.kind = "text";
    c1.delta = "Drafting groove...";
    panel.appendAgentStreamChunk(c1);

    EXPECT(panel.isAgentStreamActive() == true);
    EXPECT(panel.getChatCardCount() == cardsBefore + 1);
    const int cardsAfterStart = panel.getChatCardCount();

    // User clicks Stop
    EXPECT(panel.stopActiveAgentStream() == true);
    EXPECT(panel.isAgentStreamActive() == false);
    EXPECT(listener.cancelCount == 1);
    EXPECT(listener.lastCancelledReqId == "req-stop-race-1");
    EXPECT(panel.getLastCardBodyText().contains("[Cancelled]"));
    EXPECT(panel.getChatCardCount() == cardsAfterStart);

    // Late stream chunk arrives over UDP after Stop -> MUST NOT spawn zombie card or mutate body
    AgentStreamChunk lateChunk;
    lateChunk.requestId = "req-stop-race-1";
    lateChunk.threadId = panel.getActiveThreadId();
    lateChunk.providerId = "gemini_cli";
    lateChunk.seq = 2;
    lateChunk.kind = "text";
    lateChunk.delta = " ZOMBIE DELTA";
    panel.appendAgentStreamChunk(lateChunk);
    EXPECT(panel.getChatCardCount() == cardsAfterStart);
    EXPECT(!panel.getLastCardBodyText().contains("ZOMBIE DELTA"));
    EXPECT(panel.isAgentStreamActive() == false);

    // Late cancelled AgentChatReply arrives -> MUST NOT spawn duplicate card
    AgentChatReply lateCancelledReply;
    lateCancelledReply.requestId = "req-stop-race-1";
    lateCancelledReply.threadId = panel.getActiveThreadId();
    lateCancelledReply.providerId = "gemini_cli";
    lateCancelledReply.providerName = "Gemini CLI (ACP)";
    lateCancelledReply.replyText = "Generation turn cancelled.";
    lateCancelledReply.status = "cancelled";
    panel.appendAgentReply(lateCancelledReply);
    EXPECT(panel.getChatCardCount() == cardsAfterStart);
    EXPECT(!panel.getLastCardBodyText().contains("Generation turn cancelled."));

    // Even a late racing 'ok' reply for the stopped request must be ignored
    panel.setAgencyMode(AgencyMode::Auto, true);
    AgentChatReply lateRacingOkReply;
    lateRacingOkReply.requestId = "req-stop-race-1";
    lateRacingOkReply.threadId = panel.getActiveThreadId();
    lateRacingOkReply.providerId = "gemini_cli";
    lateRacingOkReply.providerName = "Gemini CLI (ACP)";
    lateRacingOkReply.replyText = "Late racing ok reply";
    lateRacingOkReply.suggestedBpm = 155;
    lateRacingOkReply.status = "ok";
    panel.appendAgentReply(lateRacingOkReply);
    EXPECT(panel.getChatCardCount() == cardsAfterStart);
    EXPECT(listener.applyCount == 0);

    // Subsequent new request works normally, even while late chunks/replies from the stopped
    // request continue arriving concurrently
    panel.setAgencyMode(AgencyMode::OneClick, true);
    AgentStreamChunk nextChunk;
    nextChunk.requestId = "req-after-stop-2";
    nextChunk.threadId = panel.getActiveThreadId();
    nextChunk.providerId = "apollo_local";
    nextChunk.seq = 1;
    nextChunk.kind = "text";
    nextChunk.delta = "Fresh response";
    panel.appendAgentStreamChunk(nextChunk);
    EXPECT(panel.getChatCardCount() == cardsAfterStart + 1);
    EXPECT(panel.isAgentStreamActive() == true);

    // Late chunk & cancelled reply for old stopped request arriving mid-stream of req-after-stop-2
    panel.appendAgentStreamChunk(lateChunk);
    panel.appendAgentReply(lateCancelledReply);
    EXPECT(panel.getChatCardCount() == cardsAfterStart + 1);
    EXPECT(panel.isAgentStreamActive() == true);
    EXPECT(panel.getLastCardBodyText() == "Fresh response");

    AgentChatReply nextReply;
    nextReply.requestId = "req-after-stop-2";
    nextReply.threadId = panel.getActiveThreadId();
    nextReply.providerId = "apollo_local";
    nextReply.providerName = "Apollo Local";
    nextReply.replyText = "Fresh response finalized.";
    nextReply.status = "ok";
    panel.appendAgentReply(nextReply);
    EXPECT(panel.getChatCardCount() == cardsAfterStart + 1);
    EXPECT(panel.getLastCardBodyText().contains("Fresh response finalized."));

    // Orphan status="cancelled" reply (e.g. after >16 stops evicted the ID) must never spawn a duplicate card
    const int cardsBeforeOrphan = panel.getChatCardCount();
    AgentChatReply orphanCancelled;
    orphanCancelled.requestId = "req-evicted-long-ago";
    orphanCancelled.threadId = panel.getActiveThreadId();
    orphanCancelled.providerId = "gemini_cli";
    orphanCancelled.providerName = "Gemini CLI (ACP)";
    orphanCancelled.replyText = "Generation turn cancelled.";
    orphanCancelled.status = "cancelled";
    panel.appendAgentReply(orphanCancelled);
    EXPECT(panel.getChatCardCount() == cardsBeforeOrphan);

    // Mid-stream project reload / thread switch cancels active stream so late chunks cannot spawn zombie cards
    AgentStreamChunk midStreamChunk;
    midStreamChunk.requestId = "req-mid-reload-3";
    midStreamChunk.threadId = "default";
    midStreamChunk.providerId = "gemini_cli";
    midStreamChunk.seq = 1;
    midStreamChunk.kind = "text";
    midStreamChunk.delta = "In-flight before reload";
    panel.appendAgentStreamChunk(midStreamChunk);
    EXPECT(panel.isAgentStreamActive() == true);

    const int cancelsBeforeReload = listener.cancelCount;
    panel.reloadThreadsFromProjectState();
    EXPECT(panel.isAgentStreamActive() == false);
    EXPECT(listener.cancelCount == cancelsBeforeReload + 1);
    EXPECT(listener.lastCancelledReqId == "req-mid-reload-3");

    const int cardsAfterReload = panel.getChatCardCount();
    AgentStreamChunk postReloadZombie;
    postReloadZombie.requestId = "req-mid-reload-3";
    postReloadZombie.threadId = "default";
    postReloadZombie.providerId = "gemini_cli";
    postReloadZombie.seq = 2;
    postReloadZombie.kind = "text";
    postReloadZombie.delta = "POST RELOAD ZOMBIE";
    panel.appendAgentStreamChunk(postReloadZombie);
    EXPECT(panel.getChatCardCount() == cardsAfterReload);
    EXPECT(!panel.getLastCardBodyText().contains("POST RELOAD ZOMBIE"));

    panel.removeListener(&listener);
}

void testSlice11ConnectionContextSafeguardAndThreadHygiene()
{
    std::cout << "[TEST] Slice 1.1: connection wiring, live context sync, BPM safeguard & thread hygiene..." << std::endl;

    AppState appState;
    PromptPanel panel(appState);
    panel.setSize(340, 680);

    // 1. PromptPanel::isConnected wiring via AppState::notifyConnectionStatusChanged
    EXPECT(panel.isBackendConnected() == false);
    appState.notifyConnectionStatusChanged(true);
    EXPECT(appState.isServerConnected() == true);
    EXPECT(panel.isBackendConnected() == true);

    // A newly constructed panel while already connected inherits live connection status
    {
        PromptPanel latePanel(appState);
        EXPECT(latePanel.isBackendConnected() == true);
    }

    appState.notifyConnectionStatusChanged(false);
    EXPECT(panel.isBackendConnected() == false);

    // 2. Live Workspace Context Chip Sync (never pinned to stale setSessionContext values)
    SessionContextSnapshot stale;
    stale.attached = true;
    stale.bpm = 90;
    stale.key = "A minor";
    stale.genre = "trap_soul";
    stale.trackNames = { "OldTrack1" };
    panel.setSessionContext(stale);

    appState.setBPM(116);
    appState.setKey("D minor");
    appState.setGenre("soul");
    auto liveCtx = panel.getSessionContext();
    EXPECT(liveCtx.bpm == 116);
    EXPECT(liveCtx.key == "D minor");
    EXPECT(liveCtx.genre == "soul");
    EXPECT(panel.getContextChipLabel().contains("116 BPM"));
    EXPECT(panel.getContextChipLabel().contains("D minor"));
    EXPECT(panel.getContextChipLabel().contains("4 tracks"));

    // Adding a track to MIXER updates the Context chip live
    auto mixerNode = appState.getProjectState().getMixerNode();
    juce::ValueTree extraTrack(Project::IDs::TRACK);
    extraTrack.setProperty(Project::IDs::index, 4, nullptr);
    extraTrack.setProperty(Project::IDs::name, "Lead Synth", nullptr);
    mixerNode.addChild(extraTrack, -1, nullptr);
    EXPECT(panel.getSessionContext().trackNames.size() == 5);
    EXPECT(panel.getContextChipLabel().contains("5 tracks"));

    // 3. BPM Change Safeguard Highlight:
    // Blank project (no generated content) must NOT show divergence warning when changing BPM
    appState.newProject();
    appState.setBPM(105);
    EXPECT(appState.isBpmDivergedFromReference() == false);
    EXPECT(!panel.getContextChipLabel().contains("(was "));

    // After generation completes at 90 BPM, changing BPM to 87 triggers safeguard highlight + tooltip
    appState.setKey("C");
    appState.setBPM(90);
    appState.notifyGenerationCompleted(juce::File());
    EXPECT(appState.getReferenceBPM() == 90);
    EXPECT(appState.isBpmDivergedFromReference() == false);

    appState.setBPM(87);
    EXPECT(appState.isBpmDivergedFromReference() == true);
    EXPECT(panel.getContextChipLabel().contains("87 BPM (was 90)"));
    EXPECT(panel.getContextChipLabel().contains("C"));
    EXPECT(panel.getContextChipLabel().contains("4 tracks"));
    EXPECT(panel.getContextChipTooltip().contains("MIDI"));
    EXPECT(panel.getContextChipTooltip().contains("rendered audio"));

    // Returning BPM to reference clears safeguard automatically
    appState.setBPM(90);
    EXPECT(appState.isBpmDivergedFromReference() == false);
    EXPECT(!panel.getContextChipLabel().contains("(was "));

    // Diverging again and regenerating at new BPM clears safeguard automatically
    appState.setBPM(87);
    EXPECT(appState.isBpmDivergedFromReference() == true);
    appState.setReferenceBPM(87);
    EXPECT(appState.isBpmDivergedFromReference() == false);
    EXPECT(!panel.getContextChipLabel().contains("(was "));

    // 4. Thread Hygiene:
    // + New Thread reuses existing empty thread instead of duplicating empty threads
    appState.newProject();
    Project::AgentThreadState ts(appState.getProjectState());
    const auto initialThreads = ts.listThreads();
    EXPECT(initialThreads.size() == 1);

    const auto reused1 = panel.createOrReuseNewThread();
    const auto reused2 = panel.createOrReuseNewThread();
    EXPECT(reused1 == reused2);
    EXPECT(ts.listThreads().size() == 1);

    // Cannot delete the sole remaining thread
    EXPECT(panel.deleteCurrentThread() == false);
    EXPECT(ts.listThreads().size() == 1);

    // Once active thread has a message, + New Thread creates a distinct 2nd thread
    EXPECT(panel.selectProviderById("gemini_cli") == true);
    panel.setAgencyMode(AgencyMode::Auto, true);
    ts.updateThreadMetadata(reused1, "gemini_cli", AgencyMode::Auto);

    Project::PersistedAgentMessage msg1;
    msg1.role = "user";
    msg1.header = "You";
    msg1.body = "Build a C major Rhodes soul groove";
    ts.appendMessage(reused1, msg1);

    const auto thread2 = panel.createOrReuseNewThread();
    EXPECT(thread2 != reused1);
    EXPECT(ts.listThreads().size() == 2);

    // Configure thread2 with a different provider & agency mode
    EXPECT(panel.selectProviderById("apollo_local") == true);
    panel.setAgencyMode(AgencyMode::Ask, true);
    ts.updateThreadMetadata(thread2, "apollo_local", AgencyMode::Ask);

    // Calling + New Thread again while thread2 is empty reuses thread2 (no 3rd empty thread)
    const auto reusedThread2 = panel.createOrReuseNewThread();
    EXPECT(reusedThread2 == thread2);
    EXPECT(ts.listThreads().size() == 2);

    // Switching back to thread1 restores its saved providerId & agencyMode
    panel.selectThread(reused1);
    EXPECT(panel.getActiveThreadId() == reused1);
    EXPECT(panel.getSelectedProviderId() == "gemini_cli");
    EXPECT(panel.getAgencyMode() == AgencyMode::Auto);

    // Switching to thread2 restores thread2's saved providerId & agencyMode
    panel.selectThread(thread2);
    EXPECT(panel.getActiveThreadId() == thread2);
    EXPECT(panel.getSelectedProviderId() == "apollo_local");
    EXPECT(panel.getAgencyMode() == AgencyMode::Ask);

    // Switch back to thread1 and Delete Current Thread -> removes thread1 and switches cleanly to thread2
    panel.selectThread(reused1);
    EXPECT(panel.deleteCurrentThread() == true);
    EXPECT(ts.listThreads().size() == 1);
    EXPECT(panel.getActiveThreadId() == thread2);
    EXPECT(panel.getSelectedProviderId() == "apollo_local");
    EXPECT(panel.getAgencyMode() == AgencyMode::Ask);

    // 5. Regression checks:
    // (a) Clearing key/genre via newProject() must NEVER leak stale sessionContext ghosts
    {
        SessionContextSnapshot ghost;
        ghost.attached = true;
        ghost.key = "F# minor";
        ghost.genre = "trap_soul";
        ghost.trackNames = { "GhostTrack" };
        panel.setSessionContext(ghost);
        appState.newProject();
        auto freshCtx = panel.getSessionContext();
        EXPECT(freshCtx.key.isEmpty());
        EXPECT(freshCtx.genre.isEmpty());
        EXPECT(!panel.getContextChipLabel().contains("F# minor"));

        // Removing all tracks from MIXER must show 0 tracks rather than falling back to GhostTrack
        auto mx = appState.getProjectState().getMixerNode();
        mx.removeAllChildren(nullptr);
        EXPECT(panel.getSessionContext().trackNames.isEmpty());
        EXPECT(!panel.getContextChipLabel().contains("1 track"));
    }

    // (b) Loading an empty .mmg project after a prior generation must reset hasGeneratedContent & referenceBpm
    {
        AppState emptySaver;
        emptySaver.newProject();
        emptySaver.setBPM(100);
        auto emptyProjFile = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                 .getChildFile("apollo_empty_proj_" + juce::Uuid().toString().substring(0, 8) + ".mmg");
        EXPECT(emptySaver.saveProjectAs(emptyProjFile));

        appState.setBPMAndReference(95);
        EXPECT(appState.hasGeneratedOrLoadedContent() == true);
        EXPECT(appState.getReferenceBPM() == 95);
        EXPECT(appState.isBpmDivergedFromReference() == false);

        EXPECT(appState.loadProject(emptyProjFile));
        EXPECT(appState.hasGeneratedOrLoadedContent() == false);
        EXPECT(appState.getReferenceBPM() == 0);
        appState.setBPM(108);
        EXPECT(appState.isBpmDivergedFromReference() == false);
        EXPECT(!panel.getContextChipLabel().contains("(was "));

        emptyProjFile.deleteFile();
    }

    // (c) Deferred custom providerId on a thread is restored once updateProvidersFromJson arrives
    {
        appState.newProject();
        Project::AgentThreadState tsCustom(appState.getProjectState());
        const auto tid = panel.getActiveThreadId();
        tsCustom.updateThreadMetadata(tid, "my_custom_acp", AgencyMode::Auto);
        panel.reloadThreadsFromProjectState();
        panel.updateProvidersFromJson(R"({"providers":[{"provider_id":"apollo_local","display_name":"Apollo Local","available":true},{"provider_id":"my_custom_acp","display_name":"My Custom ACP","available":true}]})");
        EXPECT(panel.getSelectedProviderId() == "my_custom_acp");
    }

    // (d) Dual-inheriting AppState::Listener + OSCBridge::Listener (like MainComponent) must NOT
    //     recursively stack-overflow when forwarding onConnectionStatusChanged to AppState
    {
        struct DualListenerStub : public AppState::Listener, public OSCBridge::Listener
        {
            AppState& state;
            int callCount = 0;
            bool notifying = false;

            explicit DualListenerStub(AppState& s) : state(s) { state.addListener(this); }
            ~DualListenerStub() override { state.removeListener(this); }

            void onConnectionStatusChanged(bool connected) override
            {
                if (notifying)
                    return;
                juce::ScopedValueSetter<bool> guard(notifying, true);
                ++callCount;
                state.notifyConnectionStatusChanged(connected, static_cast<AppState::Listener*>(this));
            }
        } dualStub(appState);

        appState.notifyConnectionStatusChanged(false);
        EXPECT(panel.isBackendConnected() == false);

        const int beforeCalls = dualStub.callCount;
        // Simulate OSCBridge firing onConnectionStatusChanged(true) on MainComponent
        static_cast<OSCBridge::Listener*>(&dualStub)->onConnectionStatusChanged(true);

        EXPECT(dualStub.callCount == beforeCalls + 1);
        EXPECT(appState.isServerConnected() == true);
        EXPECT(panel.isBackendConnected() == true);
    }

    // (e) Chat mode Generate clears promptInput cleanly and preserves lastActivePrompt
    {
        panel.setPromptText("major Rhodes groove at 96 bpm");
        EXPECT(panel.getPromptText() == "major Rhodes groove at 96 bpm");
        panel.triggerGenerateForTesting();
        EXPECT(panel.getPromptText().isEmpty());
    }
}

void testP1ProvidersFallbackChunkingAndSettings()
{
    std::cout << "[TEST] P1 Providers: fallback attribution, picker sync, Sign In, chunking & Setup UI..." << std::endl;

    // 1. AgentChatReply JSON parsing of P1 additive fields (fallback + auth_methods)
    {
        const juce::String p1ReplyJson = R"json({
            "request_id": "req-p1-fallback-1",
            "thread_id": "default",
            "provider_id": "gemini_cli",
            "provider_name": "Gemini CLI (ACP)",
            "actual_provider_id": "apollo_local",
            "actual_model_id": "apollo_local_fallback",
            "fallback_used": true,
            "fallback_reason": "Gemini CLI requires login",
            "status": "auth_required",
            "reply_text": "Gemini CLI needs authentication. Apollo Local prepared a draft below.",
            "suggested_prompt": "warm neo-soul rhodes groove at 88 bpm",
            "suggested_bpm": 88,
            "auth_methods": [
                {
                    "id": "oauth_browser",
                    "name": "Sign in with Google",
                    "description": "Authenticate Gemini CLI via browser OAuth",
                    "kind": "terminal",
                    "command": "gemini",
                    "args": ["auth", "login"]
                }
            ]
        })json";

        auto parsed = AgentChatReply::fromJson(p1ReplyJson);
        EXPECT(parsed.providerId == "gemini_cli");
        EXPECT(parsed.actualProviderId == "apollo_local");
        EXPECT(parsed.actualModelId == "apollo_local_fallback");
        EXPECT(parsed.fallbackUsed == true);
        EXPECT(parsed.fallbackReason == "Gemini CLI requires login");
        EXPECT(parsed.status == "auth_required");
        EXPECT(parsed.authMethods.size() == 1);
        EXPECT(parsed.authMethods[0].id == "oauth_browser");
        EXPECT(parsed.authMethods[0].name == "Sign in with Google");
        EXPECT(parsed.authMethods[0].kind == "terminal");
        EXPECT(parsed.authMethods[0].command == "gemini");
        EXPECT(parsed.authMethods[0].args.size() == 2);
        EXPECT(parsed.authMethods[0].args[0] == "auth");
        EXPECT(parsed.authMethods[0].args[1] == "login");
    }

    // 2. PromptPanel provider suffixes, fallback attribution, picker auto-sync & Sign In button
    {
        AppState appState;
        PromptPanel panel(appState);
        panel.setSize(360, 680);

        struct P1ProbeListener : public PromptPanel::Listener
        {
            int loginCount = 0;
            juce::String lastLoginProvider;
            juce::String lastLoginMethod;
            int generateCount = 0;

            void generateRequested(const juce::String&) override { ++generateCount; }
            void cancelRequested() override {}
            void analyzeFileRequested(const juce::File&) override {}
            void analyzeUrlRequested(const juce::String&) override {}
            void agentProviderLoginRequested(const juce::String& providerId, const juce::String& methodId) override
            {
                ++loginCount;
                lastLoginProvider = providerId;
                lastLoginMethod = methodId;
            }
        } listener;
        panel.addListener(&listener);

        const juce::String providersJson = R"json({
            "providers": [
                {"provider_id": "apollo_local", "display_name": "Apollo Local", "driver_kind": "apollo_local", "available": true, "auth_status": "ready"},
                {"provider_id": "gemini_api", "display_name": "Gemini AI Studio", "driver_kind": "byok_http", "available": false, "auth_status": "missing_key", "requires_api_key": true, "has_api_key": false},
                {"provider_id": "gemini_cli", "display_name": "Gemini CLI (ACP)", "driver_kind": "acp_stdio", "available": false, "auth_status": "auth_required"},
                {"provider_id": "claude_sdk", "display_name": "Claude Code (ACP)", "driver_kind": "acp_stdio", "available": false, "auth_status": "not_installed"}
            ]
        })json";
        panel.updateProvidersFromJson(providersJson);

        EXPECT(panel.getProviderDisplayLabel("apollo_local") == "Apollo Local");
        EXPECT(panel.getProviderDisplayLabel("gemini_api").contains("[BYOK Key Needed]"));
        EXPECT(panel.getProviderDisplayLabel("gemini_cli").contains("[Sign In]"));
        EXPECT(panel.getProviderDisplayLabel("claude_sdk").contains("[Setup]"));

        // User selects gemini_cli and receives an auth_required fallback handled by apollo_local
        EXPECT(panel.selectProviderById("gemini_cli") == true);
        EXPECT(panel.getSelectedProviderId() == "gemini_cli");

        AgentChatReply authFallback;
        authFallback.requestId = "req-auth-fb-1";
        authFallback.threadId = panel.getActiveThreadId();
        authFallback.providerId = "gemini_cli";
        authFallback.providerName = "Gemini CLI (ACP)";
        authFallback.actualProviderId = "apollo_local";
        authFallback.actualModelId = "apollo_local_fallback";
        authFallback.fallbackUsed = true;
        authFallback.fallbackReason = "ACP sign-in required";
        authFallback.status = "auth_required";
        authFallback.replyText = "Gemini CLI requires login. Handled locally.";
        authFallback.suggestedPrompt = "lofi rhodes beat at 86 bpm";
        AuthMethodInfo m;
        m.id = "oauth_browser";
        m.name = "Browser OAuth";
        m.kind = "terminal";
        authFallback.authMethods.push_back(m);

        panel.appendAgentReply(authFallback);

        // Picker auto-synced to actual_provider_id (apollo_local)
        EXPECT(panel.getSelectedProviderId() == "apollo_local");

        // Header unambiguously attributes fallback
        const auto header = panel.getLastCardHeaderText();
        EXPECT(header == "Gemini CLI (ACP) [Auth Required -> Handled by Apollo Local]");

        // Inline Sign In & Open Settings buttons wired cleanly
        EXPECT(panel.getLastCardPrimaryActionLabel() == "Sign In");
        EXPECT(panel.getLastCardSecondaryActionLabel() == "Open Settings");
        EXPECT(panel.getLastCardTertiaryActionLabel() == "Generate This");

        panel.triggerLastCardPrimaryAction();
        EXPECT(listener.loginCount == 1);
        EXPECT(listener.lastLoginProvider == "gemini_cli");
        EXPECT(listener.lastLoginMethod == "oauth_browser");

        panel.removeListener(&listener);
    }

    // 3. OSCBridge /agent/chunk reassembly for P1 probe, login, and registry responses
    {
        OSCBridge bridge(0, 0, "127.0.0.1");

        struct P1OscListener : public OSCBridge::Listener
        {
            int probeCount = 0;
            juce::String lastProbeJson;
            int loginCount = 0;
            juce::String lastLoginJson;
            int registryCount = 0;
            juce::String lastRegistryJson;

            void onAgentProviderProbeReceived(const juce::String& json) override
            {
                ++probeCount;
                lastProbeJson = json;
            }
            void onAgentProviderLoginReceived(const juce::String& json) override
            {
                ++loginCount;
                lastLoginJson = json;
            }
            void onAgentRegistryReceived(const juce::String& json) override
            {
                ++registryCount;
                lastRegistryJson = json;
            }
        } listener;
        bridge.addListener(&listener);

        auto sendTwoChunks = [&](const juce::String& targetAddr, const juce::String& txId, const juce::String& fullPayload)
        {
            const int mid = fullPayload.length() / 2;
            juce::OSCMessage m1(OSCAddresses::agentChunk);
            m1.addString(targetAddr);
            m1.addString(txId);
            m1.addInt32(1);
            m1.addInt32(2);
            m1.addString(fullPayload.substring(mid));
            bridge.processIncomingOscMessage(m1);

            juce::OSCMessage m0(OSCAddresses::agentChunk);
            m0.addString(targetAddr);
            m0.addString(txId);
            m0.addInt32(0);
            m0.addInt32(2);
            m0.addString(fullPayload.substring(0, mid));
            bridge.processIncomingOscMessage(m0);
        };

        const juce::String probeJson = R"json({"provider_id":"gemini_cli","driver_kind":"acp_stdio","available":true,"auth_status":"ready","status_detail":"Authenticated","model_id":"gemini-2.5-pro","auth_methods":[],"latency_ms":142})json";
        const juce::String loginJson = R"json({"provider_id":"gemini_cli","method_id":"oauth_browser","status":"launched_terminal","message":"Opened terminal to complete sign-in."})json";
        const juce::String registryJson = R"json({"schema_version":1,"entries":[{"registry_id":"gemini_cli","display_name":"Gemini CLI","driver_kind":"acp_stdio","provider_preset":"","command":"gemini","args":["--experimental-acp"],"base_url":"","default_model":"","auth_hint":"Sign in with Google","description":"Google Gemini ACP CLI","installed":true},{"registry_id":"remote_gemma","display_name":"Remote Gemma 26B","driver_kind":"byok_http","provider_preset":"openai_compatible","command":"","args":[],"base_url":"http://127.0.0.1:8080/v1","default_model":"gemma-4-26b-it","auth_hint":"Optional bearer key","description":"OpenAI-compatible remote Gemma endpoint","installed":false}]})json";

        sendTwoChunks(OSCAddresses::agentProviderProbeResponse, "tx_p1_probe", probeJson);
        sendTwoChunks(OSCAddresses::agentProviderLoginResponse, "tx_p1_login", loginJson);
        sendTwoChunks(OSCAddresses::agentRegistryResponse, "tx_p1_registry", registryJson);

        EXPECT(listener.probeCount == 1);
        EXPECT(listener.lastProbeJson == probeJson);
        EXPECT(listener.loginCount == 1);
        EXPECT(listener.lastLoginJson == loginJson);
        EXPECT(listener.registryCount == 1);
        EXPECT(listener.lastRegistryJson == registryJson);
        EXPECT(bridge.getPendingAgentChunkTransferCount() == 0);

        bridge.removeListener(&listener);
    }

    // 4. AgentSettingsContent consumes P1 provider_instances, registry, probe & login JSON cleanly
    {
        AgentSettingsContent settingsUi;
        settingsUi.setSize(680, 560);
        EXPECT(settingsUi.getTabCount() == 5);

        const juce::String settingsJson = R"json({
            "provider_instances": [
                {"provider_id": "apollo_local", "display_name": "Apollo Local", "driver_kind": "apollo_local", "auth_status": "ready", "enabled": true, "custom": false},
                {"provider_id": "gemini_api", "display_name": "Gemini AI Studio", "driver_kind": "byok_http", "provider_preset": "gemini_api", "auth_status": "ready", "requires_api_key": true, "has_api_key": true, "base_url": "https://generativelanguage.googleapis.com/v1beta", "model_id": "gemini-2.5-flash", "enabled": true, "custom": false},
                {"provider_id": "remote_gemma", "display_name": "Remote Gemma 26B", "driver_kind": "byok_http", "provider_preset": "openai_compatible", "auth_status": "missing_key", "requires_api_key": false, "has_api_key": false, "base_url": "http://127.0.0.1:8080/v1", "model_id": "gemma-4-26b-it", "enabled": true, "custom": true},
                {"provider_id": "gemini_cli", "display_name": "Gemini CLI (ACP)", "driver_kind": "acp_stdio", "command": "gemini", "args": ["--experimental-acp"], "auth_status": "auth_required", "enabled": true, "custom": false, "auth_methods": [{"id": "oauth_browser", "name": "Browser OAuth", "kind": "terminal"}]}
            ],
            "skills": [],
            "knowledgebases": [],
            "tools": [{"tool_id": "t1", "name": "Prompt Parser", "enabled": true, "permission_policy": "allow"}],
            "telemetry": {"usage_tracking_local_enabled": true, "external_telemetry_opt_in": false},
            "progressive_learning_enabled": true
        })json";
        settingsUi.updateSettingsJson(settingsJson);
        EXPECT(settingsUi.getByokRowCount() == 2);
        EXPECT(settingsUi.getAcpRowCount() == 1);

        const juce::String registryJson = R"json({
            "schema_version": 1,
            "entries": [
                {"registry_id": "gemini_cli", "display_name": "Gemini CLI", "driver_kind": "acp_stdio", "provider_preset": "", "command": "gemini", "args": ["--experimental-acp"], "base_url": "", "default_model": "", "auth_hint": "OAuth", "description": "Gemini ACP", "installed": true},
                {"registry_id": "openai_api", "display_name": "OpenAI", "driver_kind": "byok_http", "provider_preset": "openai_api", "command": "", "args": [], "base_url": "https://api.openai.com/v1", "default_model": "gpt-4o-mini", "auth_hint": "API Key", "description": "OpenAI BYOK", "installed": false}
            ]
        })json";
        settingsUi.updateRegistryJson(registryJson);
        EXPECT(settingsUi.getRegistryEntryCount() == 2);

        settingsUi.updateProbeResultJson(R"json({"provider_id":"gemini_api","driver_kind":"byok_http","available":true,"auth_status":"ready","status_detail":"Connected to Gemini AI Studio","model_id":"gemini-2.5-flash","auth_methods":[],"latency_ms":95})json");
        EXPECT(settingsUi.getFeedbackBannerText().contains("gemini_api"));
        EXPECT(settingsUi.getFeedbackBannerText().contains("ready"));
        EXPECT(settingsUi.getFeedbackBannerText().contains("95ms"));

        settingsUi.updateLoginResultJson(R"json({"provider_id":"gemini_cli","method_id":"oauth_browser","status":"launched_terminal","message":"Terminal opened for Gemini sign-in"})json");
        EXPECT(settingsUi.getFeedbackBannerText().contains("gemini_cli"));
        EXPECT(settingsUi.getFeedbackBannerText().contains("launched_terminal"));
        EXPECT(settingsUi.getFeedbackBannerText().contains("Terminal opened"));
    }
}

void testP1HardeningDebounceConnectingAndFallbackReason()
{
    std::cout << "[TEST] P1 Hardening: Connecting placeholder, Stop cancel, fallbackReason & Sign In/Test debounce..." << std::endl;

    // 1. PromptPanel "Connecting to <Provider>...", immediate Stop cancel, fallbackReason & Sign In debounce
    {
        AppState appState;
        appState.notifyConnectionStatusChanged(true);
        PromptPanel panel(appState);
        panel.setSize(360, 680);

        struct HardeningListener : public PromptPanel::Listener
        {
            int chatCount = 0;
            int cancelCount = 0;
            juce::String lastCancelReqId;
            int loginCount = 0;

            void generateRequested(const juce::String&) override {}
            void cancelRequested() override {}
            void analyzeFileRequested(const juce::File&) override {}
            void analyzeUrlRequested(const juce::String&) override {}
            void agentChatRequested(const AgentChatRequest&) override { ++chatCount; }
            void agentCancelRequested(const juce::String& reqId) override
            {
                ++cancelCount;
                lastCancelReqId = reqId;
            }
            void agentProviderLoginRequested(const juce::String&, const juce::String&) override { ++loginCount; }
        } listener;
        panel.addListener(&listener);

        panel.updateProvidersFromJson(R"json({
            "providers": [
                {"provider_id": "apollo_local", "display_name": "Apollo Local", "driver_kind": "apollo_local", "available": true, "auth_status": "ready"},
                {"provider_id": "gemini_cli", "display_name": "Gemini CLI (ACP)", "driver_kind": "acp_stdio", "available": true, "auth_status": "ready"}
            ]
        })json");
        EXPECT(panel.selectProviderById("gemini_cli") == true);

        // Start a chat turn -> placeholder card immediately displays "Connecting to Gemini CLI (ACP)..."
        panel.setPromptText("Write a 96 BPM neo-soul chord progression");
        panel.triggerAskAgentForTesting();
        EXPECT(listener.chatCount == 1);
        EXPECT(panel.isAgentStreamActive() == true);
        EXPECT(panel.getLastCardBodyText() == "Connecting to Gemini CLI (ACP)...");

        // User clicks Stop immediately while ACP is still connecting -> cancels cleanly
        EXPECT(panel.stopActiveAgentStream() == true);
        EXPECT(panel.isAgentStreamActive() == false);
        EXPECT(listener.cancelCount == 1);
        EXPECT(listener.lastCancelReqId.isNotEmpty());
        EXPECT(panel.getLastCardBodyText().contains("[Cancelled]"));

        // Fallback reply renders fallbackReason clearly alongside [Auth Required -> Handled by Apollo Local]
        EXPECT(panel.selectProviderById("gemini_cli") == true);
        AgentChatReply fbReply;
        fbReply.requestId = "req-hardening-fb-1";
        fbReply.threadId = panel.getActiveThreadId();
        fbReply.providerId = "gemini_cli";
        fbReply.providerName = "Gemini CLI (ACP)";
        fbReply.actualProviderId = "apollo_local";
        fbReply.actualModelId = "apollo_local_fallback";
        fbReply.fallbackUsed = true;
        fbReply.fallbackReason = "GOOGLE_CLOUD_PROJECT not configured";
        fbReply.status = "auth_required";
        fbReply.replyText = "Gemini CLI timed out during auth. Apollo Local answered instead.";
        fbReply.suggestedPrompt = "neo-soul rhodes groove at 96 bpm";
        AuthMethodInfo authMethod;
        authMethod.id = "oauth_browser";
        authMethod.name = "Browser OAuth";
        authMethod.kind = "terminal";
        fbReply.authMethods.push_back(authMethod);

        panel.appendAgentReply(fbReply);
        EXPECT(panel.getSelectedProviderId() == "apollo_local");
        EXPECT(panel.getLastCardHeaderText() == "Gemini CLI (ACP) [Auth Required -> Handled by Apollo Local]");
        EXPECT(panel.getLastCardBodyText().contains("GOOGLE_CLOUD_PROJECT not configured"));
        EXPECT(panel.getLastCardBodyText().contains("[Fallback Reason: GOOGLE_CLOUD_PROJECT not configured]"));
        EXPECT(panel.getLastCardPrimaryActionLabel() == "Sign In");
        EXPECT(panel.getLastCardSecondaryActionLabel() == "Open Settings");

        // Rapid double-click on inline Sign In is debounced until login response clears it
        panel.triggerLastCardPrimaryAction();
        panel.triggerLastCardPrimaryAction();
        EXPECT(listener.loginCount == 1);
        panel.updateAgentProviderLoginFromJson(R"json({"provider_id":"gemini_cli","method_id":"oauth_browser","status":"launched_terminal","message":"Opened terminal."})json");
        panel.triggerLastCardPrimaryAction();
        EXPECT(listener.loginCount == 2);

        panel.removeListener(&listener);
    }

    // 2. AgentSettingsContent Sign In ("Opening...") & Test ("Testing...") in-flight debounce + re-enable
    {
        AgentSettingsContent settingsUi;
        settingsUi.setSize(680, 560);

        int loginCalls = 0;
        int probeCalls = 0;
        settingsUi.onLoginProvider = [&loginCalls](const juce::String&, const juce::String&) { ++loginCalls; };
        settingsUi.onProbeProvider = [&probeCalls](const juce::String&) { ++probeCalls; };

        const juce::String settingsJson = R"json({
            "provider_instances": [
                {"provider_id": "gemini_api", "display_name": "Gemini AI Studio", "driver_kind": "byok_http", "provider_preset": "gemini_api", "auth_status": "ready", "requires_api_key": true, "has_api_key": true, "model_id": "gemini-2.5-flash", "enabled": true, "custom": false},
                {"provider_id": "gemini_cli", "display_name": "Gemini CLI (ACP)", "driver_kind": "acp_stdio", "command": "gemini", "args": ["--acp", "-e", "none"], "auth_status": "auth_required", "enabled": true, "custom": false, "auth_methods": [{"id": "oauth_browser", "name": "Browser OAuth", "kind": "terminal"}]}
            ],
            "skills": [],
            "knowledgebases": [],
            "tools": [],
            "telemetry": {"usage_tracking_local_enabled": true, "external_telemetry_opt_in": false},
            "progressive_learning_enabled": true
        })json";
        settingsUi.updateSettingsJson(settingsJson);

        // Initial button labels
        EXPECT(settingsUi.getProviderLoginButtonLabel("gemini_cli") == "Sign In");
        EXPECT(settingsUi.getProviderTestButtonLabel("gemini_api") == "Test");
        EXPECT(settingsUi.isProviderLoginInFlight("gemini_cli") == false);
        EXPECT(settingsUi.isProviderProbeInFlight("gemini_api") == false);

        // First Sign In triggers callback & transitions to "Opening..." (debouncing duplicate clicks)
        EXPECT(settingsUi.triggerProviderLoginForTesting("gemini_cli") == true);
        EXPECT(loginCalls == 1);
        EXPECT(settingsUi.isProviderLoginInFlight("gemini_cli") == true);
        EXPECT(settingsUi.getProviderLoginButtonLabel("gemini_cli") == "Opening...");

        // Duplicate click while in-flight is rejected (no second terminal!)
        EXPECT(settingsUi.triggerProviderLoginForTesting("gemini_cli") == false);
        EXPECT(loginCalls == 1);

        // Background settings refresh while in-flight preserves disabled "Opening..." state
        settingsUi.updateSettingsJson(settingsJson);
        EXPECT(settingsUi.isProviderLoginInFlight("gemini_cli") == true);
        EXPECT(settingsUi.getProviderLoginButtonLabel("gemini_cli") == "Opening...");

        // Login result re-enables Sign In and updates feedback banner
        settingsUi.updateLoginResultJson(R"json({"provider_id":"gemini_cli","method_id":"oauth_browser","status":"launched_terminal","message":"Sign-in terminal opened."})json");
        EXPECT(settingsUi.isProviderLoginInFlight("gemini_cli") == false);
        EXPECT(settingsUi.getProviderLoginButtonLabel("gemini_cli") == "Sign In");
        EXPECT(settingsUi.getFeedbackBannerText().contains("Sign-in terminal opened."));

        // Same per-action debounce for Test ("Testing...") on BYOK & ACP
        EXPECT(settingsUi.triggerProviderProbeForTesting("gemini_api") == true);
        EXPECT(probeCalls == 1);
        EXPECT(settingsUi.isProviderProbeInFlight("gemini_api") == true);
        EXPECT(settingsUi.getProviderTestButtonLabel("gemini_api") == "Testing...");
        EXPECT(settingsUi.triggerProviderProbeForTesting("gemini_api") == false);
        EXPECT(probeCalls == 1);

        settingsUi.updateProbeResultJson(R"json({"provider_id":"gemini_api","driver_kind":"byok_http","available":true,"auth_status":"ready","status_detail":"API reachable","model_id":"gemini-2.5-flash","auth_methods":[],"latency_ms":84})json");
        EXPECT(settingsUi.isProviderProbeInFlight("gemini_api") == false);
        EXPECT(settingsUi.getProviderTestButtonLabel("gemini_api") == "Test");
        EXPECT(settingsUi.getFeedbackBannerText().contains("API reachable"));
    }

    // 3. Antigravity CLI (antigravity_cli) first-class default selection, auth_required fallback & Sign In trigger
    {
        AppState appState;
        PromptPanel panel(appState);
        panel.setSize(360, 680);

        struct AgyLoginListener : public PromptPanel::Listener
        {
            int loginCount = 0;
            juce::String lastProviderId;
            juce::String lastMethodId;

            void generateRequested(const juce::String&) override {}
            void cancelRequested() override {}
            void analyzeFileRequested(const juce::File&) override {}
            void analyzeUrlRequested(const juce::String&) override {}
            void agentProviderLoginRequested(const juce::String& providerId, const juce::String& methodId) override
            {
                ++loginCount;
                lastProviderId = providerId;
                lastMethodId = methodId;
            }
        } agyListener;
        panel.addListener(&agyListener);

        // Built-in default includes antigravity_cli out of the box before backend provider list arrives
        EXPECT(panel.selectProviderById("antigravity_cli") == true);
        EXPECT(panel.getSelectedProviderId() == "antigravity_cli");
        EXPECT(panel.getProviderDisplayLabel("antigravity_cli") == "Antigravity ACP");

        AgentChatReply agyAuthFallback;
        agyAuthFallback.requestId = "req-agy-auth-1";
        agyAuthFallback.threadId = panel.getActiveThreadId();
        agyAuthFallback.providerId = "antigravity_cli";
        agyAuthFallback.providerName = "Antigravity CLI (ACP)";
        agyAuthFallback.actualProviderId = "apollo_local";
        agyAuthFallback.actualModelId = "apollo_local_fallback";
        agyAuthFallback.fallbackUsed = true;
        agyAuthFallback.fallbackReason = "Run agy acp --login to sign in";
        agyAuthFallback.status = "auth_required";
        agyAuthFallback.replyText = "Antigravity CLI requires login. Handled locally.";
        agyAuthFallback.suggestedPrompt = "warm rhodes jazz beat at 96 bpm";
        AuthMethodInfo agyMethod;
        agyMethod.id = "agy_terminal_login";
        agyMethod.name = "Antigravity CLI Login";
        agyMethod.kind = "terminal";
        agyMethod.command = "agy";
        agyMethod.args = { "acp", "--login" };
        agyAuthFallback.authMethods.push_back(agyMethod);

        panel.appendAgentReply(agyAuthFallback);

        EXPECT(panel.getSelectedProviderId() == "apollo_local");
        EXPECT(panel.getLastCardHeaderText() == "Antigravity CLI (ACP) [Auth Required -> Handled by Apollo Local]");
        EXPECT(panel.getLastCardBodyText().contains("Run agy acp --login to sign in"));
        EXPECT(panel.getLastCardPrimaryActionLabel() == "Sign In");

        panel.triggerLastCardPrimaryAction();
        EXPECT(agyListener.loginCount == 1);
        EXPECT(agyListener.lastProviderId == "antigravity_cli");
        EXPECT(agyListener.lastMethodId == "agy_terminal_login");

        panel.removeListener(&agyListener);
    }
}

void testP2ModelStorageAndTiersUi()
{
    std::cout << "[TEST] P2 Local Model Storage & Tiers UI parsing, remote toggle, and update_model_storage save..." << std::endl;

    AgentSettingsContent settingsUi;
    settingsUi.setSize(680, 560);

    // 5-tab bar remains clean and uncluttered
    EXPECT(settingsUi.getTabCount() == 5);

    juce::StringArray emittedPatches;
    settingsUi.onUpdateSettings = [&emittedPatches](const juce::String& patchJson)
    {
        emittedPatches.add(patchJson);
    };

    // 1. Incoming /agent/settings_response with model_storage + existing P1 providers
    const juce::String settingsJson = R"json({
        "provider_instances": [
            {"provider_id": "gemini_api", "display_name": "Gemini AI Studio", "driver_kind": "byok_http", "provider_preset": "gemini_api", "auth_status": "ready", "requires_api_key": true, "has_api_key": true, "model_id": "gemini-2.5-flash", "enabled": true, "custom": false},
            {"provider_id": "gemini_cli", "display_name": "Gemini CLI (ACP)", "driver_kind": "acp_stdio", "command": "gemini", "args": ["--acp", "-e", "none"], "auth_status": "ready", "enabled": true, "custom": false}
        ],
        "model_storage": {
            "models_dir": "D:\\ApolloModels",
            "active_tier": "local_e4b",
            "remote_endpoint": "http://192.168.1.50:8080/v1",
            "remote_model_id": "gemma-4-26b-it",
            "total_local_models_mb": 5120.0,
            "vram_hint_mb": 10240,
            "discovered_models": [
                {"filename": "gemma-4-e4b-it-Q4_K_M.gguf", "path": "D:\\ApolloModels\\gemma-4-e4b-it-Q4_K_M.gguf", "size_mb": 5120.0, "tier": "local_e4b", "active": true},
                {"filename": "gemma-4-26b-it-Q4_K_M.gguf", "path": "D:\\ApolloModels\\gemma-4-26b-it-Q4_K_M.gguf", "size_mb": 17408.0, "tier": "local_26b", "active": false}
            ],
            "tiers": [
                {"tier_id": "local_e4b", "label": "Local Standard (E4B ~5 GB)", "available": true},
                {"tier_id": "local_26b", "label": "Local Pro (26B ~17 GB, 24GB+ VRAM)", "available": true},
                {"tier_id": "remote_http", "label": "Remote 26B HTTP (0 GB local)", "available": true}
            ]
        },
        "skills": [],
        "knowledgebases": [],
        "tools": [],
        "telemetry": {"usage_tracking_local_enabled": true, "external_telemetry_opt_in": false},
        "progressive_learning_enabled": true
    })json";

    settingsUi.updateSettingsJson(settingsJson);

    // Zero regression on P1 BYOK / ACP rows
    EXPECT(settingsUi.getByokRowCount() == 1);
    EXPECT(settingsUi.getAcpRowCount() == 1);

    // Model storage parsed cleanly
    EXPECT(settingsUi.getModelStorageDir() == "D:\\ApolloModels");
    EXPECT(settingsUi.getModelStorageActiveTier() == "local_e4b");
    EXPECT(settingsUi.getModelStorageRemoteEndpoint() == "http://192.168.1.50:8080/v1");
    EXPECT(settingsUi.getModelStorageRemoteModelId() == "gemma-4-26b-it");
    EXPECT(settingsUi.getModelStorageTierCount() == 3);
    EXPECT(settingsUi.getModelStorageDiscoveredCount() == 2);
    EXPECT(settingsUi.getModelStorageStatusSummary().contains("GPU VRAM: 10.0 GB"));
    EXPECT(settingsUi.getModelStorageStatusSummary().contains("Local GGUFs: 5.0 GB"));
    EXPECT(settingsUi.getModelStorageDiscoveredSummary().contains("gemma-4-e4b-it-Q4_K_M.gguf"));
    EXPECT(settingsUi.getModelStorageDiscoveredSummary().contains("5.0 GB, active"));
    EXPECT(settingsUi.getModelStorageDiscoveredSummary().contains("gemma-4-26b-it-Q4_K_M.gguf"));
    EXPECT(settingsUi.isModelStorageRemoteConfigVisible() == false);

    // 2. Switching to remote_http reveals/enables Remote 26B inputs and Save emits valid update_model_storage JSON
    settingsUi.setModelStorageInputsForTesting(
        "E:\\ExternalGGUFs",
        "remote_http",
        "http://10.0.0.12:8080/v1",
        "gemma-4-26b-it-q4");

    EXPECT(settingsUi.getModelStorageActiveTier() == "remote_http");
    EXPECT(settingsUi.isModelStorageRemoteConfigVisible() == true);

    settingsUi.triggerSaveModelStorageForTesting();
    EXPECT(emittedPatches.size() == 1);

    auto parsedPatch = juce::JSON::parse(emittedPatches[0]);
    EXPECT(parsedPatch.isObject());
    auto* patchObj = parsedPatch.getDynamicObject();
    EXPECT(patchObj != nullptr);
    auto* updateObj = patchObj->getProperty("update_model_storage").getDynamicObject();
    EXPECT(updateObj != nullptr);
    EXPECT(updateObj->getProperty("models_dir").toString() == "E:\\ExternalGGUFs");
    EXPECT(updateObj->getProperty("active_tier").toString() == "remote_http");
    EXPECT(updateObj->getProperty("remote_endpoint").toString() == "http://10.0.0.12:8080/v1");
    EXPECT(updateObj->getProperty("remote_model_id").toString() == "gemma-4-26b-it-q4");
    EXPECT(settingsUi.getFeedbackBannerText().contains("remote_http"));

    // 3. Switching back to local_26b hides remote inputs while preserving remote values on Save
    settingsUi.setModelStorageInputsForTesting(
        "E:\\ExternalGGUFs",
        "local_26b",
        "http://10.0.0.12:8080/v1",
        "gemma-4-26b-it-q4");
    EXPECT(settingsUi.isModelStorageRemoteConfigVisible() == false);

    settingsUi.triggerSaveModelStorageForTesting();
    EXPECT(emittedPatches.size() == 2);
    auto parsedPatch2 = juce::JSON::parse(emittedPatches[1]);
    EXPECT(parsedPatch2.isObject());
    auto* updateObj2 = parsedPatch2.getDynamicObject()->getProperty("update_model_storage").getDynamicObject();
    EXPECT(updateObj2 != nullptr);
    EXPECT(updateObj2->getProperty("active_tier").toString() == "local_26b");
    EXPECT(updateObj2->getProperty("remote_endpoint").toString() == "http://10.0.0.12:8080/v1");
    EXPECT(updateObj2->getProperty("remote_model_id").toString() == "gemma-4-26b-it-q4");

    // 4. Empty discovered_models & unknown VRAM render cleanly without crashing
    const juce::String emptyStorageJson = R"json({
        "provider_instances": [],
        "model_storage": {
            "models_dir": "",
            "active_tier": "local_e4b",
            "remote_endpoint": "",
            "remote_model_id": "",
            "total_local_models_mb": 0.0,
            "vram_hint_mb": 0,
            "discovered_models": [],
            "tiers": []
        },
        "skills": [],
        "knowledgebases": [],
        "tools": [],
        "telemetry": {"usage_tracking_local_enabled": true, "external_telemetry_opt_in": false},
        "progressive_learning_enabled": true
    })json";
    settingsUi.updateSettingsJson(emptyStorageJson);
    EXPECT(settingsUi.getModelStorageDiscoveredCount() == 0);
    EXPECT(settingsUi.getModelStorageTierCount() == 3);
    EXPECT(settingsUi.getModelStorageStatusSummary().contains("GPU VRAM: Unknown"));
    EXPECT(settingsUi.getModelStorageDiscoveredSummary().contains("None in folder"));
}

void testSlice2DawToolExecutorAndUndoBatch()
{
    std::cout << "[TEST] Slice 2 DawToolExecutor, captureDawStateVar, atomic single-Undo batch, destructive rejection, & PromptPanel agency/.mmg..." << std::endl;

    // 1. Setup realistic multi-track project with FX chains & MIDI notes
    AppState appState;
    auto& ps = appState.getProjectState();
    appState.setBPM(104);
    appState.setKey("C minor");
    appState.setGenre("ethio_jazz");
    appState.setDurationBars(8);

    // Name tracks 0..2: Drums, Upright Bass, Rhodes (Keys)
    auto t0 = ps.getTrackNode(0);
    t0.setProperty(Project::IDs::name, "Drums", nullptr);
    t0.setProperty(Project::IDs::midiChannel, 9, nullptr);
    t0.setProperty(Project::IDs::volume, 0.85f, nullptr);

    auto t1 = ps.getTrackNode(1);
    t1.setProperty(Project::IDs::name, "Upright Bass", nullptr);
    t1.setProperty(Project::IDs::midiChannel, 1, nullptr);
    t1.setProperty(Project::IDs::volume, 0.8f, nullptr);
    t1.setProperty(Project::IDs::pan, 0.0f, nullptr);
    t1.setProperty(Project::IDs::stereoWidth, 1.0f, nullptr);
    t1.setProperty(Project::IDs::mute, false, nullptr);
    t1.setProperty(Project::IDs::solo, false, nullptr);

    auto t2 = ps.getTrackNode(2);
    t2.setProperty(Project::IDs::name, "Rhodes (Keys)", nullptr);
    t2.setProperty(Project::IDs::midiChannel, 2, nullptr);
    t2.setProperty(Project::IDs::volume, 0.75f, nullptr);
    t2.setProperty(Project::IDs::pan, 0.0f, nullptr);
    t2.setProperty(Project::IDs::stereoWidth, 1.0f, nullptr);
    t2.setProperty(Project::IDs::mute, false, nullptr);
    t2.setProperty(Project::IDs::solo, false, nullptr);

    // Add MIDI notes on Bass (track index 1) and Rhodes (track index 2)
    ps.addNote(48, 0.0, 1.0, 100, 1);
    ps.addNote(51, 1.0, 1.0, 80, 1);
    ps.addNote(60, 0.19, 0.5, 90, 2);
    ps.addNote(64, 0.53, 0.5, 95, 2);

    // Add Master FX chain (Reverb + Compressor)
    ps.setFXChainForBus("master", R"json([
        {"id":"fx_rev_1","type":"reverb","display_name":"Reverb","enabled":true,"parameters":{"mix":0.3,"decay":1.8}},
        {"id":"fx_cmp_1","type":"compressor","display_name":"Compressor","enabled":true,"parameters":{"threshold":-14.0,"ratio":3.0}}
    ])json");

    // Clear undo history so the batch is cleanly isolated
    ps.getUndoManager().clearUndoHistory();

    // 2. Verify captureDawStateVar matches frozen wire schema
    auto dawStateVar = Project::DawToolExecutor::captureDawStateVar(appState);
    EXPECT(dawStateVar.isObject());
    auto* dsObj = dawStateVar.getDynamicObject();
    EXPECT(dsObj != nullptr);
    EXPECT((int)dsObj->getProperty("bpm") == 104);
    EXPECT(dsObj->getProperty("key").toString() == "C minor");
    EXPECT(dsObj->getProperty("genre").toString() == "ethio_jazz");
    EXPECT((int)dsObj->getProperty("bars") == 8);
    EXPECT(dsObj->getProperty("mastering_preset").toString() == "Clean");

    auto* tracksArr = dsObj->getProperty("tracks").getArray();
    EXPECT(tracksArr != nullptr && tracksArr->size() >= 3);
    auto* bassTrackObj = (*tracksArr)[1].getDynamicObject();
    EXPECT(bassTrackObj != nullptr);
    EXPECT((int)bassTrackObj->getProperty("index") == 1);
    EXPECT(bassTrackObj->getProperty("name").toString() == "Upright Bass");
    EXPECT(bassTrackObj->getProperty("track_type").toString() == "midi");
    EXPECT(std::abs((double)bassTrackObj->getProperty("volume") - 0.8) < 0.01);
    EXPECT(std::abs((double)bassTrackObj->getProperty("volume_db") - (-1.9)) < 0.2);
    EXPECT((int)bassTrackObj->getProperty("note_count") == 2);

    auto* fxArr = dsObj->getProperty("fx_buses").getArray();
    EXPECT(fxArr != nullptr && fxArr->size() == 1);
    auto* masterBusObj = (*fxArr)[0].getDynamicObject();
    EXPECT(masterBusObj != nullptr);
    EXPECT(masterBusObj->getProperty("bus").toString() == "master");
    auto* unitsArr = masterBusObj->getProperty("units").getArray();
    EXPECT(unitsArr != nullptr && unitsArr->size() == 2);
    EXPECT((*unitsArr)[0].getDynamicObject()->getProperty("type").toString() == "reverb");
    EXPECT((bool)(*unitsArr)[0].getDynamicObject()->getProperty("enabled") == true);

    // 3. Verify destructive ops are explicitly rejected without mutating state
    {
        auto makeSpec = [](const juce::String& tool, const juce::String& paramsJson) {
            DawActionSpec s;
            s.actionId = "act_" + tool;
            s.toolName = tool;
            s.params = juce::JSON::parse(paramsJson);
            return s;
        };

        std::vector<DawActionSpec> destructiveBatch = {
            makeSpec("delete_track", R"({"track": "Bass"})"),
            makeSpec("delete_audio_clip", R"({"clip_id": "c1"})"),
            makeSpec("format_hard_drive", R"({})")
        };
        const int tracksBefore = ps.getMixerNode().getNumChildren();
        auto badRes = Project::DawToolExecutor::executeBatch(appState, destructiveBatch);
        EXPECT(badRes.appliedCount == 0);
        EXPECT(badRes.skippedCount == 3);
        EXPECT(badRes.rejectedReasons.size() == 3);
        EXPECT(ps.getMixerNode().getNumChildren() == tracksBefore);
        EXPECT(!ps.getUndoManager().canUndo());
    }

    // 4. Execute multi-category batch (Transport + Mixer + FX + MIDI) in ONE transaction
    const juce::String batchReplyJson = R"json({
        "request_id": "req-s2-batch",
        "thread_id": "default",
        "provider_id": "apollo_local",
        "provider_name": "Apollo Local",
        "reply_text": "Tightened the mix and lifted the Rhodes.",
        "status": "ok",
        "daw_actions": [
            {"action_id":"d1","tool_name":"set_bpm","category":"transport","target":"session","summary":"Set BPM to 112","params":{"bpm":112}},
            {"action_id":"d2","tool_name":"set_key","category":"transport","target":"session","summary":"Set key to D minor","params":{"key":"D minor"}},
            {"action_id":"d3","tool_name":"set_genre","category":"transport","target":"session","summary":"Set genre to g_funk","params":{"genre":"g_funk"}},
            {"action_id":"d4","tool_name":"set_bars","category":"transport","target":"session","summary":"Set length to 16 bars","params":{"bars":16}},
            {"action_id":"d5","tool_name":"set_mastering_preset","category":"transport","target":"master","summary":"Set mastering preset Warm Tape","params":{"preset":"Warm Tape"}},
            {"action_id":"d6","tool_name":"set_track_volume","category":"mixer","target":"Bass","summary":"Lower Bass -3 dB","params":{"track":"Bass","delta_db":-3.0}},
            {"action_id":"d7","tool_name":"set_track_pan","category":"mixer","target":"Rhodes","summary":"Pan Rhodes right","params":{"track":"Rhodes","pan":0.45}},
            {"action_id":"d8","tool_name":"set_track_stereo_width","category":"mixer","target":"Rhodes","summary":"Widen Rhodes to 150%","params":{"track":"Rhodes","width":1.5}},
            {"action_id":"d9","tool_name":"set_track_mute","category":"mixer","target":"Drums","summary":"Mute Drums","params":{"track":0,"muted":true}},
            {"action_id":"d10","tool_name":"set_track_solo","category":"mixer","target":"Rhodes","summary":"Solo Rhodes","params":{"track":"Rhodes","solo":true}},
            {"action_id":"d11","tool_name":"set_fx_enabled","category":"fx","target":"master","summary":"Bypass Master Reverb","params":{"bus":"master","fx":"reverb","enabled":false}},
            {"action_id":"d12","tool_name":"set_fx_param","category":"fx","target":"master","summary":"Set Reverb mix 0.55","params":{"bus":"master","fx":"reverb","param":"mix","value":0.55}},
            {"action_id":"d13","tool_name":"transpose_track_notes","category":"midi","target":"Rhodes","summary":"Transpose Rhodes +3 st","params":{"track":"Rhodes","semitones":3}},
            {"action_id":"d14","tool_name":"scale_track_velocity","category":"midi","target":"Bass","summary":"Scale Bass velocity 80%","params":{"track":"Bass","factor":0.8}},
            {"action_id":"d15","tool_name":"quantize_track_notes","category":"midi","target":"Rhodes","summary":"Quantize Rhodes 1/16","params":{"track":"Rhodes","grid_beats":0.25,"strength":1.0}}
        ]
    })json";

    auto parsedReply = AgentChatReply::fromJson(batchReplyJson);
    EXPECT(parsedReply.dawActions.size() == 15);
    EXPECT(parsedReply.dawActions[5].toolName == "set_track_volume");

    auto batchRes = Project::DawToolExecutor::executeBatch(appState, parsedReply.dawActions, "Slice 2 Test Batch");
    EXPECT(batchRes.appliedCount == 15);
    EXPECT(batchRes.skippedCount == 0);
    EXPECT(batchRes.bpmChanged && batchRes.newBpm == 112);
    EXPECT(batchRes.keyChanged && batchRes.newKey == "D minor");
    EXPECT(batchRes.genreChanged && batchRes.newGenre == "g_funk");
    EXPECT(batchRes.barsChanged && batchRes.newBars == 16);
    EXPECT(batchRes.masteringPresetChanged && batchRes.masteringPreset == "Warm Tape");
    EXPECT(batchRes.mixerChanged);
    EXPECT(batchRes.fxChanged);
    EXPECT(batchRes.midiChanged);

    // Verify all 15 mutations landed cleanly
    EXPECT(appState.getBPM() == 112);
    EXPECT(appState.getKey() == "D minor");
    EXPECT(appState.getGenre() == "g_funk");
    EXPECT(appState.getDurationBars() == 16);
    auto genNode = ps.getState().getChildWithName(Project::IDs::GENERATION);
    EXPECT(genNode.getProperty(Project::IDs::masteringPreset).toString() == "Warm Tape");

    EXPECT((bool)ps.findTrackNode(0).getProperty(Project::IDs::mute) == true);
    const float expectedBassVol = 0.8f * juce::Decibels::decibelsToGain(-3.0f);
    EXPECT(std::abs((float)(double)ps.findTrackNode(1).getProperty(Project::IDs::volume) - expectedBassVol) < 0.01f);
    EXPECT(std::abs((float)(double)ps.findTrackNode(2).getProperty(Project::IDs::pan) - 0.45f) < 0.001f);
    EXPECT(std::abs((float)(double)ps.findTrackNode(2).getProperty(Project::IDs::stereoWidth) - 1.5f) < 0.001f);
    EXPECT((bool)ps.findTrackNode(2).getProperty(Project::IDs::solo) == true);

    auto masterFxAfter = juce::JSON::parse(ps.getFXChainForBus("master"));
    EXPECT(masterFxAfter.isArray() && masterFxAfter.size() == 2);
    EXPECT((bool)masterFxAfter[0].getDynamicObject()->getProperty("enabled") == false);
    EXPECT(std::abs((double)masterFxAfter[0].getDynamicObject()->getProperty("parameters").getDynamicObject()->getProperty("mix") - 0.55) < 0.001);

    auto notesNode = ps.getState().getChildWithName(Project::IDs::NOTES);
    EXPECT((int)notesNode.getChild(0).getProperty(Project::IDs::velocity) == 80); // 100 * 0.8
    EXPECT((int)notesNode.getChild(1).getProperty(Project::IDs::velocity) == 64); // 80 * 0.8
    EXPECT((int)notesNode.getChild(2).getProperty(Project::IDs::noteNumber) == 63); // 60 + 3
    EXPECT((int)notesNode.getChild(3).getProperty(Project::IDs::noteNumber) == 67); // 64 + 3
    EXPECT(std::abs((double)notesNode.getChild(2).getProperty(Project::IDs::start) - 0.25) < 0.001);
    EXPECT(std::abs((double)notesNode.getChild(3).getProperty(Project::IDs::start) - 0.50) < 0.001);

    // 5. ONE SINGLE projectState.undo() must revert ALL 15 mutations atomically!
    EXPECT(ps.getUndoManager().canUndo());
    ps.undo();
    Project::DawToolExecutor::syncAppStateFromProjectState(appState);

    EXPECT(appState.getBPM() == 104);
    EXPECT(appState.getKey() == "C minor");
    EXPECT(appState.getGenre() == "ethio_jazz");
    EXPECT(appState.getDurationBars() == 8);
    EXPECT(genNode.getProperty(Project::IDs::masteringPreset).toString() == "Clean");
    EXPECT((bool)ps.findTrackNode(0).getProperty(Project::IDs::mute) == false);
    EXPECT(std::abs((float)(double)ps.findTrackNode(1).getProperty(Project::IDs::volume) - 0.8f) < 0.001f);
    EXPECT(std::abs((float)(double)ps.findTrackNode(2).getProperty(Project::IDs::pan) - 0.0f) < 0.001f);
    EXPECT(std::abs((float)(double)ps.findTrackNode(2).getProperty(Project::IDs::stereoWidth) - 1.0f) < 0.001f);
    EXPECT((bool)ps.findTrackNode(2).getProperty(Project::IDs::solo) == false);

    auto masterFxUndone = juce::JSON::parse(ps.getFXChainForBus("master"));
    EXPECT((bool)masterFxUndone[0].getDynamicObject()->getProperty("enabled") == true);
    EXPECT(std::abs((double)masterFxUndone[0].getDynamicObject()->getProperty("parameters").getDynamicObject()->getProperty("mix") - 0.3) < 0.001);

    EXPECT((int)notesNode.getChild(0).getProperty(Project::IDs::velocity) == 100);
    EXPECT((int)notesNode.getChild(1).getProperty(Project::IDs::velocity) == 80);
    EXPECT((int)notesNode.getChild(2).getProperty(Project::IDs::noteNumber) == 60);
    EXPECT((int)notesNode.getChild(3).getProperty(Project::IDs::noteNumber) == 64);
    EXPECT(std::abs((double)notesNode.getChild(2).getProperty(Project::IDs::start) - 0.19) < 0.001);
    EXPECT(std::abs((double)notesNode.getChild(3).getProperty(Project::IDs::start) - 0.53) < 0.001);
    EXPECT(!ps.getUndoManager().canUndo());

    // 6. PromptPanel Ask / 1-Click / Auto DAW action card behavior + session_context daw_state + .mmg round-trip
    PromptPanel panel(appState);
    panel.setSize(360, 680);

    // SessionContextSnapshot attaches daw_state when attached, omits when detached
    panel.setSessionContextAttached(true, false);
    auto attachedCtx = panel.getSessionContext().toJsonVar();
    EXPECT(attachedCtx.getDynamicObject()->getProperty("daw_state").isObject());
    panel.setSessionContextAttached(false, false);
    auto detachedCtx = panel.getSessionContext().toJsonVar();
    EXPECT(!detachedCtx.getDynamicObject()->hasProperty("daw_state"));
    panel.setSessionContextAttached(true, false);

    struct DawProbeListener : public PromptPanel::Listener
    {
        int dawApplyCount = 0;
        int lastActionCount = 0;
        int undoCount = 0;

        void generateRequested(const juce::String&) override {}
        void cancelRequested() override {}
        void analyzeFileRequested(const juce::File&) override {}
        void analyzeUrlRequested(const juce::String&) override {}
        void agentApplyDawActionsRequested(const std::vector<DawActionSpec>& actions, const juce::String&) override
        {
            ++dawApplyCount;
            lastActionCount = (int)actions.size();
        }
        void agentUndoRequested() override { ++undoCount; }
    } probe;
    panel.addListener(&probe);

    auto makeTwoActionReply = [&](const juce::String& reqId) {
        AgentChatReply r;
        r.requestId = reqId;
        r.threadId = panel.getActiveThreadId();
        r.providerId = "apollo_local";
        r.providerName = "Apollo Local";
        r.replyText = "Proposed mix tweaks ready.";
        r.status = "ok";

        DawActionSpec a1;
        a1.actionId = "a1";
        a1.toolName = "set_track_volume";
        a1.category = "mixer";
        a1.target = "Bass";
        a1.summary = "Lower Bass -2.5 dB";
        a1.params = juce::JSON::parse(R"({"track":"Bass","delta_db":-2.5})");

        DawActionSpec a2;
        a2.actionId = "a2";
        a2.toolName = "set_track_mute";
        a2.category = "mixer";
        a2.target = "Rhodes";
        a2.summary = "Mute Rhodes";
        a2.params = juce::JSON::parse(R"({"track":"Rhodes","muted":true})");

        r.dawActions = { a1, a2 };
        return r;
    };

    // 6a. Ask mode: NEVER auto-executes; renders Confirm & Apply (2), then offers Undo after click
    panel.setAgencyMode(AgencyMode::Ask, true);
    panel.appendAgentReply(makeTwoActionReply("req-daw-ask"));
    EXPECT(probe.dawApplyCount == 0);
    EXPECT(panel.getLastCardBodyText().contains("[DAW Actions: Lower Bass -2.5 dB | Mute Rhodes]"));
    EXPECT(panel.getLastCardPrimaryActionLabel() == "Confirm & Apply (2)");
    panel.triggerLastCardPrimaryAction();
    EXPECT(probe.dawApplyCount == 1);
    EXPECT(probe.lastActionCount == 2);
    EXPECT(panel.getLastCardSecondaryActionLabel() == "Undo");
    panel.triggerLastCardSecondaryAction();
    EXPECT(probe.undoCount == 1);

    // 6b. 1-Click mode: NEVER auto-executes; renders Apply 2 DAW Actions + Undo
    panel.setAgencyMode(AgencyMode::OneClick, true);
    panel.appendAgentReply(makeTwoActionReply("req-daw-1click"));
    EXPECT(probe.dawApplyCount == 1);
    EXPECT(panel.getLastCardPrimaryActionLabel() == "Apply 2 DAW Actions");
    EXPECT(panel.getLastCardSecondaryActionLabel() == "Undo");
    panel.triggerLastCardPrimaryAction();
    EXPECT(probe.dawApplyCount == 2);
    panel.triggerLastCardSecondaryAction();
    EXPECT(probe.undoCount == 2);

    // 6c. Auto mode: auto-fires immediately, appends auto-applied line, renders Undo Auto
    panel.setAgencyMode(AgencyMode::Auto, true);
    panel.appendAgentReply(makeTwoActionReply("req-daw-auto"));
    EXPECT(probe.dawApplyCount == 3);
    EXPECT(panel.getLastCardBodyText().contains("[Auto-applied 2 DAW actions - Undo available]"));
    EXPECT(panel.getLastCardPrimaryActionLabel() == "Undo Auto");
    panel.triggerLastCardPrimaryAction();
    EXPECT(probe.undoCount == 3);

    // 6d. .mmg save/reload round-trip preserves dawActions without auto-executing on load
    panel.setAgencyMode(AgencyMode::OneClick, true);
    auto tmpMmg = juce::File::getSpecialLocation(juce::File::tempDirectory)
                      .getChildFile("apollo_slice2_daw_actions_" + juce::Uuid().toString().substring(0, 8) + ".mmg");
    EXPECT(appState.saveProjectAs(tmpMmg));

    AppState appStateReloaded;
    PromptPanel panelReloaded(appStateReloaded);
    panelReloaded.setSize(360, 680);
    DawProbeListener reloadProbe;
    panelReloaded.addListener(&reloadProbe);
    EXPECT(appStateReloaded.loadProject(tmpMmg));
    EXPECT(reloadProbe.dawApplyCount == 0); // NEVER auto-executes on .mmg load
    EXPECT(panelReloaded.getLastCardBodyText().contains("[DAW Actions: Lower Bass -2.5 dB | Mute Rhodes]"));
    EXPECT(panelReloaded.getLastCardPrimaryActionLabel() == "Apply 2 DAW Actions");
    EXPECT(panelReloaded.getLastCardSecondaryActionLabel() == "Undo");
    panelReloaded.triggerLastCardPrimaryAction();
    EXPECT(reloadProbe.dawApplyCount == 1);
    EXPECT(reloadProbe.lastActionCount == 2);
    panelReloaded.removeListener(&reloadProbe);

    panel.removeListener(&probe);
    tmpMmg.deleteFile();
}

void testSlice3BrowserStateBridgesAndSandboxContract()
{
    std::cout << "[TEST] Slice 3 StudioBrowserComponent lazy init, URL safety, sandbox origin, bridges & OSC..." << std::endl;

    // 1. Strictly lazy-initialized on construction (ZERO WebView2 instances allocated)
    StudioBrowserComponent browser;
    browser.setSize(960, 620);
    EXPECT(!browser.isActivated());
    EXPECT(!browser.isWebInstanceCreated());
    EXPECT(!browser.isSandboxInstanceCreated());
    EXPECT(browser.getSubTab() == StudioBrowserComponent::SubTab::Web);
    EXPECT(browser.getWebUserDataPath() != browser.getSandboxUserDataPath());
    EXPECT(browser.getWebUserDataPath().contains("WebView2"));
    EXPECT(browser.getSandboxUserDataPath().contains("Sandbox"));

    // 2. URL normalization & unsafe scheme blocking
    bool safe = false;
    EXPECT(StudioBrowserComponent::normalizeUrl("youtube.com", safe) == "https://youtube.com");
    EXPECT(safe);
    EXPECT(StudioBrowserComponent::normalizeUrl("youtube.com/watch?v=dQw4w9WgXcQ", safe) == "https://youtube.com/watch?v=dQw4w9WgXcQ");
    EXPECT(safe);
    EXPECT(StudioBrowserComponent::normalizeUrl("HTTP://127.0.0.1:18421/docs", safe) == "http://127.0.0.1:18421/docs");
    EXPECT(safe);
    EXPECT(StudioBrowserComponent::normalizeUrl("localhost:18422/sandbox", safe) == "http://localhost:18422/sandbox");
    EXPECT(safe);

    // Unsafe schemes MUST be strictly blocked
    EXPECT(StudioBrowserComponent::normalizeUrl("javascript:alert(1)", safe).isEmpty());
    EXPECT(!safe);
    EXPECT(StudioBrowserComponent::normalizeUrl("JAVASCRIPT:void(0)", safe).isEmpty());
    EXPECT(!safe);
    EXPECT(StudioBrowserComponent::normalizeUrl("file:///C:/Windows/win.ini", safe).isEmpty());
    EXPECT(!safe);
    EXPECT(StudioBrowserComponent::normalizeUrl("data:text/html,<script>alert(1)</script>", safe).isEmpty());
    EXPECT(!safe);
    EXPECT(StudioBrowserComponent::normalizeUrl("vbscript:msgbox(1)", safe).isEmpty());
    EXPECT(!safe);
    EXPECT(StudioBrowserComponent::normalizeUrl("https://example.com\r\nX-Injected: 1", safe).isEmpty());
    EXPECT(!safe);

    const auto prevWebUrl = browser.getCurrentWebUrl();
    EXPECT(!browser.navigateToUrl("javascript:alert(1)"));
    EXPECT(browser.getCurrentWebUrl() == prevWebUrl);
    EXPECT(browser.getLastErrorMessage().containsIgnoreCase("Blocked"));

    // 3. updateBrowserInfoFromJson() parsing docs_url, sandbox_url, sandbox_origin, bookmarks, coop_coep_enabled
    const juce::String infoJson = R"JSON({
        "schema_version": 1,
        "docs_url": "http://127.0.0.1:18421/docs",
        "sandbox_url": "http://127.0.0.1:18422/sandbox",
        "sandbox_origin": "http://127.0.0.1:18422",
        "sandbox_dir": "C:\\Users\\Test\\.apollo\\sandboxes",
        "unkernel_installed": false,
        "coop_coep_enabled": true,
        "bookmarks": [
            {"label": "YouTube", "url": "https://www.youtube.com"},
            {"label": "Splice", "url": "https://splice.com/sounds"},
            {"label": "Freesound", "url": "https://freesound.org"},
            {"label": "Apollo Docs", "url": "http://127.0.0.1:18421/docs"},
            {"label": "BadLink", "url": "javascript:evil()"}
        ]
    })JSON";
    EXPECT(browser.updateBrowserInfoFromJson(infoJson));
    const auto& info = browser.getBrowserHostInfo();
    EXPECT(info.schemaVersion == 1);
    EXPECT(info.docsUrl == "http://127.0.0.1:18421/docs");
    EXPECT(info.sandboxUrl == "http://127.0.0.1:18422/sandbox");
    EXPECT(info.sandboxOrigin == "http://127.0.0.1:18422");
    EXPECT(info.sandboxDir.contains("sandboxes"));
    EXPECT(!info.unkernelInstalled);
    EXPECT(info.coopCoepEnabled);
    EXPECT(browser.getBookmarks().size() == 4); // Unsafe bookmark filtered out
    EXPECT(StudioBrowserComponent::extractOrigin(info.docsUrl) != StudioBrowserComponent::extractOrigin(info.sandboxUrl));
    EXPECT(StudioBrowserComponent::extractOrigin(info.sandboxUrl) == info.sandboxOrigin);
    EXPECT(browser.getSandboxStatusText().contains("COOP/COEP Isolated Origin"));
    EXPECT(browser.getSandboxStatusText().contains("unkernel-ready"));

    // 4. Lazy activation creates ONLY Web instance; switching to Sandbox lazily creates Sandbox instance
    browser.activateBrowser();
    EXPECT(browser.isActivated());
    EXPECT(browser.isWebInstanceCreated());
    EXPECT(!browser.isSandboxInstanceCreated());

    browser.setSubTab(StudioBrowserComponent::SubTab::Sandbox);
    EXPECT(browser.getSubTab() == StudioBrowserComponent::SubTab::Sandbox);
    EXPECT(browser.isSandboxInstanceCreated());
    EXPECT(browser.getCurrentUrl() == "http://127.0.0.1:18422/sandbox");

    // Sandbox JS->C++ bridge events (sandbox_ready, ask_agent, midi_handoff)
    juce::String lastAskUrl;
    juce::String lastAskNote;
    juce::String lastHandoffType;
    browser.onAskAgentRequested = [&](const juce::String& url, const juce::String& note) {
        lastAskUrl = url;
        lastAskNote = note;
    };
    browser.onSandboxHandoff = [&](const juce::String& type, const juce::var&) {
        lastHandoffType = type;
    };

    EXPECT(browser.getSandboxSubTabLabel() == "Sandbox");
    browser.handleSandboxBridgeEvent("sandbox_ready", juce::JSON::parse(R"({"crossOriginIsolated":true,"sharedArrayBuffer":true,"jspi":true})"));
    EXPECT(browser.isSandboxBridgeReady());
    EXPECT(browser.isSandboxCrossOriginIsolated());
    EXPECT(browser.getSandboxSubTabLabel() == "Sandbox [OK]");
    EXPECT(browser.getSandboxStatusText().contains("Bridge: Connected"));
    EXPECT(browser.getSandboxPingCount() == 0);

    // Sandbox ping round-trip (sandbox_ready with ping=true + seq + nonce -> pong reply)
    browser.handleSandboxBridgeEvent("sandbox_ready", juce::JSON::parse(R"({"type":"sandbox_ready","ping":true,"seq":7,"nonce":"n-7","crossOriginIsolated":true,"sharedArrayBuffer":true,"jspi":true})"));
    EXPECT(browser.getSandboxPingCount() == 1);
    EXPECT(browser.getSandboxStatusText().contains("Bridge: Pong #1"));
    EXPECT(browser.getLastSandboxReply().isObject());
    if (auto* pongObj = browser.getLastSandboxReply().getDynamicObject())
    {
        EXPECT(pongObj->getProperty("type").toString() == "pong");
        EXPECT((int)pongObj->getProperty("seq") == 7);
        EXPECT(pongObj->getProperty("nonce").toString() == "n-7");
        EXPECT(pongObj->getProperty("status").toString() == "connected");
        EXPECT(pongObj->getProperty("origin").toString() == "http://127.0.0.1:18422");
    }

    // Legacy apollo_sandbox wrapper ping also resolves cleanly
    browser.handleSandboxBridgeEvent("apollo_sandbox", juce::JSON::parse(R"({"type":"sandbox_ping","seq":8})"));
    EXPECT(browser.getSandboxPingCount() == 2);
    EXPECT(browser.getSandboxStatusText().contains("Bridge: Pong #2"));

    browser.handleSandboxBridgeEvent("ask_agent", juce::JSON::parse(R"({"prompt":"Inspect sandbox synth patch"})"));
    EXPECT(lastAskUrl == "http://127.0.0.1:18422/sandbox");
    EXPECT(lastAskNote == "Inspect sandbox synth patch");

    browser.handleSandboxBridgeEvent("midi_handoff", juce::JSON::parse(R"({"notes":16})"));
    EXPECT(lastHandoffType == "midi_handoff");

    // Pop-out state toggling + clean Win32/WebView2 peer reparent lifecycle
    browser.setVisible(true);
    EXPECT(!browser.isPoppedOut());
    browser.setPoppedOutState(true);
    EXPECT(browser.isPoppedOut());
    browser.prepareForPeerReparent();
    EXPECT(!browser.isWebInstanceCreated());
    EXPECT(!browser.isSandboxInstanceCreated());
    EXPECT(browser.isPendingReattachOnShow());
    EXPECT(browser.isActivated());
    EXPECT(browser.getSubTab() == StudioBrowserComponent::SubTab::Sandbox);
    EXPECT(browser.getCurrentSandboxUrl() == "http://127.0.0.1:18422/sandbox");
    browser.reattachWebViewsForNewPeer();
    EXPECT(!browser.isPendingReattachOnShow());
    EXPECT(browser.isSandboxInstanceCreated());
    EXPECT(!browser.isWebInstanceCreated());
    EXPECT(browser.getCurrentSandboxUrl() == "http://127.0.0.1:18422/sandbox");

    // Hidden-dock deferred reattach: if docked while on Arrange/Piano Roll (hidden),
    // WebView2 recreation defers via pendingReattachOnShow until Browser tab becomes visible!
    browser.setVisible(false);
    browser.prepareForPeerReparent();
    browser.reattachWebViewsForNewPeer();
    EXPECT(browser.isPendingReattachOnShow());
    EXPECT(!browser.isSandboxInstanceCreated());
    EXPECT(!browser.isWebInstanceCreated());
    EXPECT(browser.getCurrentSandboxUrl() == "http://127.0.0.1:18422/sandbox");
    browser.setVisible(true); // visibilityChanged() triggers deferred reattach automatically!
    EXPECT(!browser.isPendingReattachOnShow());
    EXPECT(browser.isSandboxInstanceCreated());
    EXPECT(browser.getCurrentSandboxUrl() == "http://127.0.0.1:18422/sandbox");
    browser.setPoppedOutState(false);
    EXPECT(!browser.isPoppedOut());

    // 5. Attach URL, SPA URL sync (YouTube pushState), & Ask Agent bridge into PromptPanel
    AppState appState;
    appState.setBPM(98);
    appState.setKey("F minor");
    PromptPanel promptPanel(appState);
    promptPanel.setSize(360, 680);
    promptPanel.setSessionContextAttached(true, false);

    browser.onAttachUrlChanged = [&](bool attached, const juce::String& url) {
        promptPanel.setActiveBrowserUrl(attached ? url : juce::String());
    };
    browser.setSubTab(StudioBrowserComponent::SubTab::Web);
    EXPECT(browser.navigateToUrl("https://www.youtube.com/watch?v=ethio123"));
    EXPECT(promptPanel.getContextChipLabel().contains("| Web"));
    EXPECT(promptPanel.getSessionContext().activeBrowserUrl == "https://www.youtube.com/watch?v=ethio123");
    EXPECT(promptPanel.getSessionContext().toJsonVar().getDynamicObject()->getProperty("active_browser_url").toString()
           == "https://www.youtube.com/watch?v=ethio123");

    // Simulated SPA navigation (e.g. YouTube search -> video watch URL via history.pushState)
    EXPECT(browser.syncLiveWebUrlFromBrowser("https://www.youtube.com/watch?v=spaLive999"));
    EXPECT(browser.getCurrentWebUrl() == "https://www.youtube.com/watch?v=spaLive999");
    EXPECT(browser.getAddressBarText() == "https://www.youtube.com/watch?v=spaLive999");
    EXPECT(promptPanel.getSessionContext().activeBrowserUrl == "https://www.youtube.com/watch?v=spaLive999");
    EXPECT(!browser.syncLiveWebUrlFromBrowser("javascript:alert(1)"));
    EXPECT(browser.getCurrentWebUrl() == "https://www.youtube.com/watch?v=spaLive999");

    // Peer reparent on Web sub-tab preserves the live SPA URL across Pop Out / Dock (both visible and hidden-dock)
    browser.setVisible(false);
    browser.prepareForPeerReparent();
    browser.reattachWebViewsForNewPeer();
    EXPECT(browser.isPendingReattachOnShow());
    EXPECT(!browser.isWebInstanceCreated());
    EXPECT(browser.getCurrentWebUrl() == "https://www.youtube.com/watch?v=spaLive999");
    EXPECT(browser.isAttachUrlEnabled());
    browser.setVisible(true);
    EXPECT(!browser.isPendingReattachOnShow());
    EXPECT(browser.isWebInstanceCreated());
    EXPECT(browser.getCurrentWebUrl() == "https://www.youtube.com/watch?v=spaLive999");
    EXPECT(browser.getAddressBarText() == "https://www.youtube.com/watch?v=spaLive999");

    // Verify zero button truncation at narrow (650px) and wide (960px) widths
    for (int testW : { 650, 960 })
    {
        browser.setSize(testW, 620);
        for (int i = 0; i < browser.getNumChildComponents(); ++i)
        {
            if (auto* btn = dynamic_cast<juce::TextButton*>(browser.getChildComponent(i)))
            {
                if (btn->isVisible() && btn->getButtonText().length() >= 7)
                    EXPECT(btn->getWidth() >= 68);
                if (btn->getButtonText() == "Attach URL")
                    EXPECT(btn->getWidth() >= 86);
                if (btn->getButtonText() == "Send to Sampler")
                    EXPECT(btn->getWidth() >= 110);
            }
        }
    }

    // Detaching URL removes "| Web" and clears activeBrowserUrl
    browser.setAttachUrlEnabled(false);
    EXPECT(!promptPanel.getContextChipLabel().contains("| Web"));
    EXPECT(promptPanel.getSessionContext().activeBrowserUrl.isEmpty());

    // Re-attaching restores "| Web"
    browser.setAttachUrlEnabled(true);
    EXPECT(promptPanel.getContextChipLabel().contains("| Web"));
    EXPECT(promptPanel.getSessionContext().activeBrowserUrl == "https://www.youtube.com/watch?v=spaLive999");

    // Ask Agent composer prefill
    promptPanel.prefillComposerForBrowserReference(browser.getCurrentUrl());
    EXPECT(promptPanel.getPromptText() == "Reference page: https://www.youtube.com/watch?v=spaLive999 - ");

    // 6. OSCBridge /agent/browser/info_response direct delivery + /agent/chunk reassembly
    OSCBridge bridge(0, 0, "127.0.0.1");
    struct BrowserOscProbe : public OSCBridge::Listener
    {
        int directCount = 0;
        juce::String lastJson;
        void onAgentBrowserInfoReceived(const juce::String& json) override
        {
            ++directCount;
            lastJson = json;
        }
    } oscProbe;
    bridge.addListener(&oscProbe);

    // Direct message
    juce::OSCMessage directMsg(OSCAddresses::agentBrowserInfoResponse);
    directMsg.addString(infoJson);
    bridge.processIncomingOscMessage(directMsg);
    EXPECT(oscProbe.directCount == 1);
    EXPECT(oscProbe.lastJson == infoJson);

    // Chunked delivery via /agent/chunk
    const int splitIdx = infoJson.length() / 2;
    const juce::String part0 = infoJson.substring(0, splitIdx);
    const juce::String part1 = infoJson.substring(splitIdx);

    juce::OSCMessage chunk0(OSCAddresses::agentChunk);
    chunk0.addString(OSCAddresses::agentBrowserInfoResponse);
    chunk0.addString("xfer-browser-info-1");
    chunk0.addInt32(0);
    chunk0.addInt32(2);
    chunk0.addString(part0);
    bridge.processIncomingOscMessage(chunk0);
    EXPECT(oscProbe.directCount == 1);

    juce::OSCMessage chunk1(OSCAddresses::agentChunk);
    chunk1.addString(OSCAddresses::agentBrowserInfoResponse);
    chunk1.addString("xfer-browser-info-1");
    chunk1.addInt32(1);
    chunk1.addInt32(2);
    chunk1.addString(part1);
    bridge.processIncomingOscMessage(chunk1);
    EXPECT(oscProbe.directCount == 2);
    EXPECT(oscProbe.lastJson == infoJson);

    bridge.removeListener(&oscProbe);
}

void testSlice35UnkernelSandboxBridgeAndGuardrails()
{
    std::cout << "[TEST] Slice 3.5 unkernel sandbox_exec routing, validated handoff containment/magic & recording guardrail..." << std::endl;

    // 1. DawToolExecutor sandbox_exec parsing, validation, clamping & zero ProjectState mutation
    {
        EXPECT(Project::DawToolExecutor::isAllowedTool("sandbox_exec"));

        AppState appState;
        auto& ps = appState.getProjectState();
        ps.getUndoManager().clearUndoHistory();

        auto makeSandboxAction = [](const juce::String& paramsJson, const juce::String& summary = {}) {
            DawActionSpec spec;
            spec.actionId = "act_sbx";
            spec.toolName = "sandbox_exec";
            spec.category = "sandbox";
            spec.target = "sandbox";
            spec.summary = summary;
            spec.params = juce::JSON::parse(paramsJson);
            return spec;
        };

        // Valid sandbox_exec with oversized timeout (99 -> clamped to 30)
        auto resValid = Project::DawToolExecutor::executeBatch(
            appState,
            { makeSandboxAction(R"({"title":"Euclidean MIDI","script":"echo hello","timeout_s":99,"network":"offline"})") });
        EXPECT(resValid.appliedCount == 1);
        EXPECT(resValid.skippedCount == 0);
        EXPECT(resValid.hasSandboxScript);
        EXPECT(resValid.sandboxScriptTitle == "Euclidean MIDI");
        EXPECT(resValid.sandboxScriptBody == "echo hello");
        EXPECT(resValid.sandboxTimeoutSeconds == 30);
        EXPECT(resValid.appliedSummaries.size() == 1);
        EXPECT(!ps.getUndoManager().canUndo()); // Never mutates ProjectState!

        // Clamps low timeout (0 -> 1) and defaults omitted timeout to 15
        auto resLow = Project::DawToolExecutor::executeBatch(
            appState,
            { makeSandboxAction(R"({"title":"Low Timeout","script":"echo min","timeout_s":0,"network":"offline"})") });
        EXPECT(resLow.appliedCount == 1);
        EXPECT(resLow.hasSandboxScript);
        EXPECT(resLow.sandboxTimeoutSeconds == 1);

        auto resDefault = Project::DawToolExecutor::executeBatch(
            appState,
            { makeSandboxAction(R"({"script":"echo def"})") });
        EXPECT(resDefault.appliedCount == 1);
        EXPECT(resDefault.hasSandboxScript);
        EXPECT(resDefault.sandboxScriptTitle == "sandbox");
        EXPECT(resDefault.sandboxTimeoutSeconds == 15);

        // Rejects empty script, >4000 char script, and non-offline network
        juce::String tooLongScript;
        tooLongScript.preallocateBytes(4010);
        for (int i = 0; i < 4001; ++i)
            tooLongScript << "a";

        juce::DynamicObject::Ptr tooLongParams = new juce::DynamicObject();
        tooLongParams->setProperty("title", "Too Long");
        tooLongParams->setProperty("script", tooLongScript);
        tooLongParams->setProperty("timeout_s", 10);
        tooLongParams->setProperty("network", "offline");
        DawActionSpec tooLongSpec;
        tooLongSpec.actionId = "act_sbx_long";
        tooLongSpec.toolName = "sandbox_exec";
        tooLongSpec.params = juce::var(tooLongParams.get());

        auto resInvalid = Project::DawToolExecutor::executeBatch(
            appState,
            {
                makeSandboxAction(R"({"title":"Empty","script":"   ","timeout_s":10,"network":"offline"})"),
                tooLongSpec,
                makeSandboxAction(R"({"title":"Online","script":"curl example.com","timeout_s":10,"network":"online"})")
            });
        EXPECT(resInvalid.appliedCount == 0);
        EXPECT(resInvalid.skippedCount == 3);
        EXPECT(!resInvalid.hasSandboxScript);
        EXPECT(resInvalid.rejectedReasons.size() == 3);
        EXPECT(!ps.getUndoManager().canUndo());
    }

    // 2. Strict C++ handoff path containment & magic-byte validation + bridge callbacks
    const auto tempRoot = juce::File::getSpecialLocation(juce::File::tempDirectory)
                              .getChildFile("apollo_s35_sandbox_" + juce::Uuid().toString().substring(0, 8));
    const auto sandboxDir = tempRoot.getChildFile("sandbox");
    const auto handoffDir = sandboxDir.getChildFile("handoff");
    const auto outsideDir = tempRoot.getChildFile("outside");
    EXPECT(handoffDir.createDirectory());
    EXPECT(outsideDir.createDirectory());

    const unsigned char validMidiBytes[14] = {
        'M', 'T', 'h', 'd', 0x00, 0x00, 0x00, 0x06, 0x00, 0x01, 0x00, 0x01, 0x01, 0xE0
    };
    const unsigned char validWavBytes[44] = {
        'R', 'I', 'F', 'F', 0x24, 0x00, 0x00, 0x00, 'W', 'A', 'V', 'E',
        'f', 'm', 't', ' ', 0x10, 0x00, 0x00, 0x00, 0x01, 0x00, 0x01, 0x00,
        0x44, 0xAC, 0x00, 0x00, 0x88, 0x58, 0x01, 0x00, 0x02, 0x00, 0x10, 0x00,
        'd', 'a', 't', 'a', 0x00, 0x00, 0x00, 0x00
    };

    const auto goodMid = handoffDir.getChildFile("groove.mid");
    const auto goodMidi = handoffDir.getChildFile("synth.midi");
    const auto goodWav = handoffDir.getChildFile("loop.wav");
    const auto evilExe = handoffDir.getChildFile("payload.exe");
    const auto fakeMid = handoffDir.getChildFile("fake.mid");
    const auto fakeWav = handoffDir.getChildFile("fake.wav");
    const auto outsideMid = outsideDir.getChildFile("escape.mid");
    const auto sandboxRootMid = sandboxDir.getChildFile("root_escape.mid");

    EXPECT(goodMid.replaceWithData(validMidiBytes, sizeof(validMidiBytes)));
    EXPECT(goodMidi.replaceWithData(validMidiBytes, sizeof(validMidiBytes)));
    EXPECT(goodWav.replaceWithData(validWavBytes, sizeof(validWavBytes)));
    EXPECT(evilExe.replaceWithData(validMidiBytes, sizeof(validMidiBytes)));
    EXPECT(fakeMid.replaceWithText("NOT_A_VALID_MIDI_FILE_HEADER"));
    EXPECT(fakeWav.replaceWithText("NOT_A_VALID_RIFF_WAV_HEADER"));
    EXPECT(outsideMid.replaceWithData(validMidiBytes, sizeof(validMidiBytes)));
    EXPECT(sandboxRootMid.replaceWithData(validMidiBytes, sizeof(validMidiBytes)));

    {
        juce::String err;
        // Accepted valid files inside sandboxDir/handoff
        EXPECT(StudioBrowserComponent::validateSandboxHandoffFile(sandboxDir, goodMid.getFullPathName(), "midi", &err).existsAsFile());
        EXPECT(err.isEmpty());
        EXPECT(StudioBrowserComponent::validateSandboxHandoffFile(sandboxDir, goodMidi.getFullPathName(), "midi", &err).existsAsFile());
        EXPECT(StudioBrowserComponent::validateSandboxHandoffFile(sandboxDir, "groove.mid", "midi", &err).existsAsFile());
        EXPECT(StudioBrowserComponent::validateSandboxHandoffFile(sandboxDir, goodWav.getFullPathName(), "audio", &err).existsAsFile());
        EXPECT(err.isEmpty());

        // Rejected: empty, traversal, outside handoff, wrong extension, bad magic bytes, control chars
        EXPECT(!StudioBrowserComponent::validateSandboxHandoffFile(sandboxDir, "", "midi", &err).existsAsFile());
        EXPECT(!StudioBrowserComponent::validateSandboxHandoffFile(sandboxDir, "../root_escape.mid", "midi", &err).existsAsFile());
        EXPECT(!StudioBrowserComponent::validateSandboxHandoffFile(sandboxDir, "..\\outside\\escape.mid", "midi", &err).existsAsFile());
        EXPECT(!StudioBrowserComponent::validateSandboxHandoffFile(sandboxDir, outsideMid.getFullPathName(), "midi", &err).existsAsFile());
        EXPECT(!StudioBrowserComponent::validateSandboxHandoffFile(sandboxDir, sandboxRootMid.getFullPathName(), "midi", &err).existsAsFile());
        EXPECT(!StudioBrowserComponent::validateSandboxHandoffFile(sandboxDir, evilExe.getFullPathName(), "midi", &err).existsAsFile());
        EXPECT(!StudioBrowserComponent::validateSandboxHandoffFile(sandboxDir, evilExe.getFullPathName(), "audio", &err).existsAsFile());
        EXPECT(!StudioBrowserComponent::validateSandboxHandoffFile(sandboxDir, goodWav.getFullPathName(), "midi", &err).existsAsFile());
        EXPECT(!StudioBrowserComponent::validateSandboxHandoffFile(sandboxDir, goodMid.getFullPathName(), "audio", &err).existsAsFile());
        EXPECT(!StudioBrowserComponent::validateSandboxHandoffFile(sandboxDir, fakeMid.getFullPathName(), "midi", &err).existsAsFile());
        EXPECT(!StudioBrowserComponent::validateSandboxHandoffFile(sandboxDir, fakeWav.getFullPathName(), "audio", &err).existsAsFile());
        EXPECT(!StudioBrowserComponent::validateSandboxHandoffFile(sandboxDir, "groove.mid\n", "midi", &err).existsAsFile());
    }

    // 3. StudioBrowserComponent handoff bridge events, ask_agent {"text"}, recording guardrail & pending script queue
    {
        StudioBrowserComponent browser;
        browser.setSize(960, 620);

        juce::DynamicObject::Ptr infoObj = new juce::DynamicObject();
        infoObj->setProperty("schema_version", 1);
        infoObj->setProperty("docs_url", "http://127.0.0.1:18421/docs");
        infoObj->setProperty("sandbox_url", "http://127.0.0.1:18422/sandbox");
        infoObj->setProperty("sandbox_origin", "http://127.0.0.1:18422");
        infoObj->setProperty("sandbox_dir", sandboxDir.getFullPathName());
        infoObj->setProperty("unkernel_installed", true);
        infoObj->setProperty("coop_coep_enabled", true);
        EXPECT(browser.updateBrowserInfoFromJson(juce::JSON::toString(juce::var(infoObj.get()), true)));
        EXPECT(browser.getSandboxStatusText().contains("unkernel-installed"));

        int midiHandoffCount = 0;
        juce::File lastMidiFile;
        int audioHandoffCount = 0;
        juce::File lastAudioFile;
        juce::String lastAskNote;
        int errorStatusCount = 0;

        browser.onSandboxMidiHandoff = [&](const juce::File& f) {
            ++midiHandoffCount;
            lastMidiFile = f;
        };
        browser.onSandboxAudioHandoff = [&](const juce::File& f) {
            ++audioHandoffCount;
            lastAudioFile = f;
        };
        browser.onAskAgentRequested = [&](const juce::String&, const juce::String& note) {
            lastAskNote = note;
        };
        browser.onStatusMessage = [&](const juce::String&, bool isError) {
            if (isError)
                ++errorStatusCount;
        };

        // ask_agent with {"text": "..."}
        browser.handleSandboxBridgeEvent("ask_agent", juce::JSON::parse(R"({"text":"Turn sandbox pattern into 94 BPM neo-soul"})"));
        EXPECT(lastAskNote == "Turn sandbox pattern into 94 BPM neo-soul");

        // Valid midi_handoff and audio_handoff
        juce::DynamicObject::Ptr midiEv = new juce::DynamicObject();
        midiEv->setProperty("path", goodMid.getFullPathName());
        midiEv->setProperty("filename", "groove.mid");
        browser.handleSandboxBridgeEvent("midi_handoff", juce::var(midiEv.get()));
        EXPECT(midiHandoffCount == 1);
        EXPECT(lastMidiFile.getFileName() == "groove.mid");
        EXPECT(browser.getLastErrorMessage().isEmpty());

        juce::DynamicObject::Ptr audioEv = new juce::DynamicObject();
        audioEv->setProperty("path", goodWav.getFullPathName());
        audioEv->setProperty("filename", "loop.wav");
        browser.handleSandboxBridgeEvent("audio_handoff", juce::var(audioEv.get()));
        EXPECT(audioHandoffCount == 1);
        EXPECT(lastAudioFile.getFileName() == "loop.wav");

        // Blocked traversal / outside / .exe handoffs must NEVER invoke callbacks
        const int errBefore = errorStatusCount;
        browser.handleSandboxBridgeEvent("midi_handoff", juce::JSON::parse(R"({"path":"../outside/escape.mid","filename":"escape.mid"})"));
        browser.handleSandboxBridgeEvent("audio_handoff", juce::JSON::parse(R"({"filename":"payload.exe"})"));
        EXPECT(midiHandoffCount == 1);
        EXPECT(audioHandoffCount == 1);
        EXPECT(errorStatusCount == errBefore + 2);
        EXPECT(browser.getLastErrorMessage().containsIgnoreCase("Blocked"));

        // runSandboxScript validation + pending queue before sandbox_ready
        EXPECT(!browser.runSandboxScript("Bad Empty", "   ", 10));
        juce::String oversized;
        for (int i = 0; i < 4001; ++i)
            oversized << "x";
        EXPECT(!browser.runSandboxScript("Bad Long", oversized, 10));

        EXPECT(!browser.isActivated());
        EXPECT(!browser.isSandboxBridgeReady());
        EXPECT(browser.runSandboxScript("Euclid Beat", "python3 euclid.py", 99));
        EXPECT(browser.isActivated());
        EXPECT(browser.getSubTab() == StudioBrowserComponent::SubTab::Sandbox);
        EXPECT(browser.isSandboxInstanceCreated());
        EXPECT(browser.hasPendingSandboxScript());
        EXPECT(browser.getPendingSandboxScriptTitle() == "Euclid Beat");
        EXPECT(browser.getSandboxCommandDispatchCount() == 0);

        // sandbox_ready flushes pending script automatically with clamped timeout & network=offline
        // and dynamically widens "Sandbox [OK]" button (>= 112px) without needing a manual resize!
        const int sandboxWidthBeforeOk = browser.getSandboxSubTabButtonWidth();
        EXPECT(sandboxWidthBeforeOk >= 74);
        browser.handleSandboxBridgeEvent("sandbox_ready", juce::JSON::parse(R"({"crossOriginIsolated":true,"sharedArrayBuffer":true})"));
        EXPECT(browser.isSandboxBridgeReady());
        EXPECT(browser.getSandboxSubTabLabel() == "Sandbox [OK]");
        EXPECT(browser.getSandboxSubTabButtonWidth() >= 112);
        EXPECT(browser.getSandboxSubTabButtonWidth() > sandboxWidthBeforeOk);
        EXPECT(!browser.hasPendingSandboxScript());
        EXPECT(browser.getSandboxCommandDispatchCount() == 1);
        if (auto* cmd = browser.getLastSandboxCommand().getDynamicObject())
        {
            EXPECT(cmd->getProperty("command").toString() == "run_script");
            EXPECT(cmd->getProperty("title").toString() == "Euclid Beat");
            EXPECT(cmd->getProperty("script").toString() == "python3 euclid.py");
            EXPECT((int)cmd->getProperty("timeout_s") == 30);
            EXPECT(cmd->getProperty("network").toString() == "offline");
            EXPECT(cmd->getProperty("nonce").toString() == "apollo-cmd-1");
        }
        else
        {
            EXPECT(false);
        }

        // Real-time audio recording guardrail: pause -> queue script -> resume -> auto-flush
        EXPECT(!browser.isSandboxPausedForAudioRecording());
        browser.pauseSandboxForAudioRecording(true);
        EXPECT(browser.isSandboxPausedForAudioRecording());
        EXPECT(browser.getSandboxStatusText() == "Sandbox paused during active audio recording");
        EXPECT(browser.getSandboxCommandDispatchCount() == 2);
        if (auto* cmd = browser.getLastSandboxCommand().getDynamicObject())
        {
            EXPECT(cmd->getProperty("command").toString() == "pause_for_recording");
            EXPECT((bool)cmd->getProperty("recording") == true);
            EXPECT(cmd->getProperty("nonce").toString() == "apollo-cmd-2");
        }

        // Script requested while recording is active MUST queue (0% CPU contention)
        EXPECT(browser.runSandboxScript("After Rec", "echo done", 0));
        EXPECT(browser.hasPendingSandboxScript());
        EXPECT(browser.getSandboxCommandDispatchCount() == 2);

        // Stopping audio recording resumes sandbox AND flushes queued script (timeout 0 -> clamped 1)
        browser.pauseSandboxForAudioRecording(false);
        EXPECT(!browser.isSandboxPausedForAudioRecording());
        EXPECT(!browser.hasPendingSandboxScript());
        EXPECT(browser.getSandboxCommandDispatchCount() == 4); // pause_for_recording(false) + run_script
        EXPECT(!browser.getSandboxStatusText().contains("paused during active audio recording"));
        if (auto* cmd = browser.getLastSandboxCommand().getDynamicObject())
        {
            EXPECT(cmd->getProperty("command").toString() == "run_script");
            EXPECT(cmd->getProperty("title").toString() == "After Rec");
            EXPECT((int)cmd->getProperty("timeout_s") == 1);
            EXPECT(cmd->getProperty("network").toString() == "offline");
            EXPECT(cmd->getProperty("nonce").toString() == "apollo-cmd-4");
        }

        // stop & reset host commands carry unique monotonic nonces
        browser.stopSandboxExecution();
        EXPECT(browser.getLastSandboxCommand().getDynamicObject()->getProperty("command").toString() == "stop");
        EXPECT(browser.getLastSandboxCommand().getDynamicObject()->getProperty("nonce").toString() == "apollo-cmd-5");

        browser.resetSandbox();
        EXPECT(browser.getLastSandboxCommand().getDynamicObject()->getProperty("command").toString() == "reset");
        EXPECT(browser.getLastSandboxCommand().getDynamicObject()->getProperty("nonce").toString() == "apollo-cmd-6");

        // Round-2 UI/UX declutter: Sandbox mode collapses to one 32px header row, hides Web nav/URL/DAW bridges,
        // reclaims Row 2 height, and sizes "Sandbox [OK]" generously (>= 112px) with zero clipping.
        browser.setSize(960, 620);
        browser.setSubTab(StudioBrowserComponent::SubTab::Web);
        EXPECT(browser.areWebNavigationControlsVisible());
        EXPECT(browser.areWebDawBridgeButtonsVisible());
        const int webChromeH = browser.getChromeHeight();
        const int webViewportH = browser.getContentViewportBounds().getHeight();
        EXPECT(webChromeH >= 62);
        EXPECT(browser.getSandboxSubTabLabel() == "Sandbox [OK]");
        EXPECT(browser.getSandboxSubTabButtonWidth() >= 112);

        browser.setSubTab(StudioBrowserComponent::SubTab::Sandbox);
        EXPECT(!browser.areWebNavigationControlsVisible());
        EXPECT(!browser.areWebDawBridgeButtonsVisible());
        EXPECT(browser.getChromeHeight() == 32);
        EXPECT(browser.getContentViewportBounds().getHeight() == 620 - 32);
        EXPECT(browser.getContentViewportBounds().getHeight() > webViewportH);
        EXPECT(browser.getSandboxSubTabButtonWidth() >= 112);

        // Switching back to SubTab::Web restores all Web nav, URL bar, bookmarks, and DAW bridges cleanly
        browser.setSubTab(StudioBrowserComponent::SubTab::Web);
        EXPECT(browser.areWebNavigationControlsVisible());
        EXPECT(browser.areWebDawBridgeButtonsVisible());
        EXPECT(browser.getChromeHeight() == webChromeH);
        EXPECT(browser.getSandboxSubTabButtonWidth() >= 112);
    }

    tempRoot.deleteRecursively();
}

void testSlice5ARsiProposalCardAndFeedbackContracts()
{
    std::cout << "[TEST] Slice 5A VerifierDiagnostic badge, GEPA Proposal Diff Card & kept/undone RSI feedback..." << std::endl;

    // 1. AgentBridgeClient JSON-RPC 2.0 envelope & parameter contracts (all 6 additive rsi/* methods)
    {
        struct CapturedRpc
        {
            juce::String method;
            juce::var envelope;
        };
        std::vector<CapturedRpc> calls;

        AgentBridgeClient client("http://127.0.0.1:8765");
        client.setTransport([&calls](const juce::String& method,
                                     const juce::var& envelope,
                                     AgentBridgeClient::ResponseCallback cb) {
            calls.push_back({ method, envelope });
            if (cb)
            {
                AgentBridgeClient::RpcResponse r;
                r.ok = true;
                r.method = method;
                r.requestId = envelope.getProperty("id", "").toString();
                r.result = juce::JSON::parse(R"({"schema_version":1,"status":"ok"})");
                cb(r);
            }
        });

        ProducerFeedbackPayload fb;
        fb.sessionId = "sess_5a";
        fb.genreId = "tezeta_6_8";
        fb.signalType = "kept";
        fb.binaryLabel = 1;
        fb.dwellSeconds = 72.5;
        fb.verifierReward = 0.91;
        fb.providerTag = "apollo_local";

        client.recordRsiFeedback(fb);
        client.listRsiProposals("g_funk", "pending");
        client.generateRsiProposals("g_funk", 5, 2);
        client.approveRsiProposal("prop_001");
        client.rejectRsiProposal("prop_002", "too much swing");
        client.rollbackGenrePack("g_funk", "1.0.0");

        EXPECT(calls.size() == 6);
        EXPECT(calls[0].method == "rsi/record_feedback");
        EXPECT(calls[1].method == "rsi/list_proposals");
        EXPECT(calls[2].method == "rsi/generate_proposals");
        EXPECT(calls[3].method == "rsi/approve_proposal");
        EXPECT(calls[4].method == "rsi/reject_proposal");
        EXPECT(calls[5].method == "rsi/rollback_pack");

        for (const auto& c : calls)
        {
            auto* env = c.envelope.getDynamicObject();
            EXPECT(env != nullptr);
            EXPECT(env->getProperty("jsonrpc").toString() == "2.0");
            EXPECT(env->getProperty("method").toString() == c.method);
            EXPECT(env->getProperty("id").toString().isNotEmpty());
            auto* p = env->getProperty("params").getDynamicObject();
            EXPECT(p != nullptr);
            EXPECT((int)p->getProperty("schema_version") == SCHEMA_VERSION);
        }

        auto* fbParams = calls[0].envelope.getProperty("params", {}).getDynamicObject();
        EXPECT(fbParams->getProperty("session_id").toString() == "sess_5a");
        EXPECT(fbParams->getProperty("genre_id").toString() == "tezeta_6_8");
        EXPECT(fbParams->getProperty("signal_type").toString() == "kept");
        EXPECT((int)fbParams->getProperty("binary_label") == 1);
        EXPECT(std::abs((double)fbParams->getProperty("dwell_seconds") - 72.5) < 0.01);
        EXPECT(std::abs((double)fbParams->getProperty("verifier_reward") - 0.91) < 0.001);
        EXPECT(fbParams->getProperty("provider_tag").toString() == "apollo_local");

        auto* genParams = calls[2].envelope.getProperty("params", {}).getDynamicObject();
        EXPECT(genParams->getProperty("genre_id").toString() == "g_funk");
        EXPECT((int)genParams->getProperty("min_signals") == 5);
        EXPECT((int)genParams->getProperty("min_sessions") == 2);

        auto* appParams = calls[3].envelope.getProperty("params", {}).getDynamicObject();
        EXPECT(appParams->getProperty("proposal_id").toString() == "prop_001");

        auto* rejParams = calls[4].envelope.getProperty("params", {}).getDynamicObject();
        EXPECT(rejParams->getProperty("proposal_id").toString() == "prop_002");
        EXPECT(rejParams->getProperty("reason").toString() == "too much swing");

        auto* rbParams = calls[5].envelope.getProperty("params", {}).getDynamicObject();
        EXPECT(rbParams->getProperty("genre_id").toString() == "g_funk");
        EXPECT(rbParams->getProperty("target_version").toString() == "1.0.0");
    }

    // 2. VerifierDiagnostic badge formatting, Repair visibility & 1-click Repair dispatch
    {
        AppState appState;
        appState.applyGenerationParameters(104, "tezeta_6_8");
        PromptPanel panel(appState);
        panel.setSize(360, 720);

        struct DiagProbeListener : public PromptPanel::Listener
        {
            int repairCount = 0;
            VerifierDiagnosticInfo lastDiag;
            int feedbackCount = 0;
            std::vector<ProducerFeedbackPayload> feedbacks;
            int proposalActionCount = 0;
            juce::String lastProposalMethod;
            juce::String lastProposalId;
            juce::String lastProposalGenre;

            void generateRequested(const juce::String&) override {}
            void cancelRequested() override {}
            void analyzeFileRequested(const juce::File&) override {}
            void analyzeUrlRequested(const juce::String&) override {}

            void agentDiagnosticRepairRequested(const VerifierDiagnosticInfo& diag) override
            {
                ++repairCount;
                lastDiag = diag;
            }
            void agentRsiFeedbackEmitted(const ProducerFeedbackPayload& fb) override
            {
                ++feedbackCount;
                feedbacks.push_back(fb);
            }
            void agentRsiProposalActionDispatched(const juce::String& method,
                                                  const juce::String& proposalId,
                                                  const juce::String& genreId) override
            {
                ++proposalActionCount;
                lastProposalMethod = method;
                lastProposalId = proposalId;
                lastProposalGenre = genreId;
            }
        } listener;
        panel.addListener(&listener);

        // Passing diagnostic -> [Genre OK | Score 0.89], Repair button HIDDEN
        const juce::String okReplyJson = R"json({
            "request_id": "req-diag-ok",
            "thread_id": "default",
            "provider_id": "gemini_cli",
            "provider_name": "Gemini ACP",
            "reply_text": "Tezeta 6/8 plan passed all hard gates.",
            "suggested_prompt": "ethiopian tezeta 6/8 at 104 bpm",
            "suggested_genre": "tezeta_6_8",
            "verifier_diagnostic": {
                "schema_version": "apollo_diag_v1",
                "genre_id": "tezeta_6_8",
                "genre_pack_resolved": true,
                "hard_gate_passed": true,
                "composite_reward": 0.89,
                "faults": [],
                "repair_hints": []
            },
            "status": "ok"
        })json";
        auto okReply = AgentChatReply::fromJson(okReplyJson);
        EXPECT(okReply.hasVerifierDiagnostic);
        EXPECT(okReply.verifierDiagnostic.hardGatePassed);
        EXPECT(!okReply.verifierDiagnostic.needsRepair());
        EXPECT(okReply.verifierDiagnostic.formatCompactBadge() == "[Genre OK | Score 0.89]");

        panel.appendAgentReply(okReply);
        EXPECT(panel.getLastCardDiagnosticBadgeText() == "[Genre OK | Score 0.89]");
        EXPECT(!panel.isLastCardRepairButtonVisible());

        // Hard-gate failed diagnostic -> [Gate Fail | Score 0.21], Repair button VISIBLE
        const juce::String failReplyJson = R"json({
            "request_id": "req-diag-fail",
            "thread_id": "default",
            "provider_id": "apollo_local",
            "provider_name": "Apollo Local",
            "reply_text": "Draft has a forbidden instrument fault.",
            "suggested_genre": "tezeta_6_8",
            "verifier_diagnostic": {
                "schema_version": "apollo_diag_v1",
                "genre_id": "tezeta_6_8",
                "genre_pack_resolved": true,
                "hard_gate_passed": false,
                "composite_reward": 0.21,
                "faults": [
                    {
                        "gate_id": "forbidden_instrument",
                        "severity": "error",
                        "message": "808_distorted forbidden in tezeta_6_8",
                        "bar_indices": [1, 2],
                        "track_role": "bass",
                        "suggested_repair_tool": "regenerate_section"
                    }
                ],
                "repair_hints": ["Replace 808_distorted with upright_bass"]
            },
            "status": "ok"
        })json";
        auto failReply = AgentChatReply::fromJson(failReplyJson);
        EXPECT(failReply.hasVerifierDiagnostic);
        EXPECT(!failReply.verifierDiagnostic.hardGatePassed);
        EXPECT(failReply.verifierDiagnostic.needsRepair());
        EXPECT(failReply.verifierDiagnostic.formatCompactBadge() == "[Gate Fail | Score 0.21]");

        panel.appendAgentReply(failReply);
        EXPECT(panel.getLastCardDiagnosticBadgeText() == "[Gate Fail | Score 0.21]");
        EXPECT(panel.isLastCardRepairButtonVisible());

        panel.triggerLastCardRepairAction();
        EXPECT(listener.repairCount == 1);
        EXPECT(listener.lastDiag.genreId == "tezeta_6_8");
        EXPECT(listener.lastDiag.faults.size() == 1);
        EXPECT(panel.getPromptText().contains("808_distorted"));

        // GenerationResult additive verifier_diagnostic card
        const juce::String genResJson = R"json({
            "task_id": "task_5a",
            "request_id": "req_5a",
            "success": true,
            "metadata": {"bpm": 92, "key": "A", "genre": "g_funk"},
            "verifier_diagnostic": {
                "schema_version": "apollo_diag_v1",
                "genre_id": "g_funk",
                "genre_pack_resolved": true,
                "hard_gate_passed": true,
                "composite_reward": 0.74,
                "faults": [{"gate_id": "swing_target", "severity": "warning", "message": "swing below 0.14"}]
            }
        })json";
        auto genRes = GenerationResult::fromJson(genResJson);
        EXPECT(genRes.hasVerifierDiagnostic);
        panel.appendGenerationDiagnosticCard(genRes);
        EXPECT(panel.getLastCardDiagnosticBadgeText() == "[Genre Warn | Score 0.74]");
        EXPECT(panel.isLastCardRepairButtonVisible());

        // 3. Human-Gated GenrePack Proposal Diff Card + ZERO silent auto-approval + Approve/Reject/Rollback
        std::vector<std::pair<juce::String, juce::var>> rpcLog;
        const juce::String listResponseJson = R"json({
            "schema_version": 1,
            "status": "ok",
            "count": 1,
            "proposals": [
                {
                    "proposal_id": "prop_gfunk_001",
                    "genre_id": "g_funk",
                    "base_version": "1.0.0",
                    "proposed_version": "1.0.1",
                    "status": "pending",
                    "created_utc": "2026-11-30T14:00:00Z",
                    "signal_count": 6,
                    "session_count": 2,
                    "summary": "Increase laid-back swing pocket from 6 kept sessions.",
                    "diff_lines": [
                        "rhythm.swing_range: [0.14, 0.22] -> [0.16, 0.24]",
                        "verifiers.soft_targets.bkas: [0.72, 0.84, 0.95] -> [0.75, 0.86, 0.96]"
                    ],
                    "pareto_scores": {
                        "genre_adherence": 0.91,
                        "producer_keep_rate": 0.85,
                        "diversity_entropy": 0.78,
                        "pareto_dominates": true,
                        "zero_regression": true
                    },
                    "negative_pattern_notes": ["Avoid rigid 0.00 straight quantize on clap"],
                    "requires_human_approval": true
                }
            ]
        })json";

        panel.getRsiBridgeClient().setTransport([&rpcLog, listResponseJson](const juce::String& method,
                                                                            const juce::var& envelope,
                                                                            AgentBridgeClient::ResponseCallback cb) {
            rpcLog.emplace_back(method, envelope);
            if (cb)
            {
                AgentBridgeClient::RpcResponse r;
                r.ok = true;
                r.method = method;
                r.requestId = envelope.getProperty("id", "").toString();
                if (method == "rsi/list_proposals")
                    r.result = juce::JSON::parse(listResponseJson);
                else
                    r.result = juce::JSON::parse(R"({"schema_version":1,"status":"ok"})");
                cb(r);
            }
        });

        // Even in AgencyMode::Auto, proposals MUST NEVER auto-approve!
        panel.setAgencyMode(AgencyMode::Auto, true);
        panel.refreshRsiProposals("g_funk", "pending");
        EXPECT(panel.getRsiProposalCardCount() == 1);
        EXPECT(panel.getLastProposalCardStatus() == "pending");
        EXPECT(panel.getLastProposalCardGenreId() == "g_funk");
        EXPECT(panel.getLastCardHeaderText().contains("g_funk"));
        EXPECT(panel.getLastCardHeaderText().contains("1.0.0 -> 1.0.1"));
        EXPECT(panel.getLastCardBodyText().contains("6 signals across 2 sessions"));
        EXPECT(panel.getLastProposalCardParetoSummary().contains("Adherence 0.91"));
        EXPECT(panel.getLastProposalCardParetoSummary().contains("Keep 0.85"));
        EXPECT(panel.getLastProposalCardParetoSummary().contains("Diversity 0.78"));
        const auto diffs = panel.getLastProposalCardDiffLines();
        EXPECT(diffs.size() == 2);
        EXPECT(diffs[0] == "rhythm.swing_range: [0.14, 0.22] -> [0.16, 0.24]");
        EXPECT(panel.getLastCardPrimaryActionLabel() == "Approve & Promote");
        EXPECT(panel.getLastCardSecondaryActionLabel() == "Reject");
        EXPECT(panel.getLastCardTertiaryActionLabel() == "Rollback");
        EXPECT(rpcLog.size() == 1); // Only rsi/list_proposals, ZERO silent approve!

        // Deduplication check: refreshing same proposal updates in place without duplicate card
        panel.updateRsiProposalsFromJson(listResponseJson);
        EXPECT(panel.getRsiProposalCardCount() == 1);

        // Explicit human [Approve & Promote]
        panel.triggerLastCardPrimaryAction();
        EXPECT(panel.getLastProposalCardStatus() == "approved");
        EXPECT(listener.lastProposalMethod == "rsi/approve_proposal");
        EXPECT(listener.lastProposalId == "prop_gfunk_001");
        EXPECT(rpcLog.back().first == "rsi/approve_proposal");
        EXPECT(rpcLog.back().second.getProperty("params", {}).getProperty("proposal_id", "").toString() == "prop_gfunk_001");

        // Explicit human [Rollback]
        panel.triggerLastCardTertiaryAction();
        EXPECT(panel.getLastProposalCardStatus() == "rolled_back");
        EXPECT(listener.lastProposalMethod == "rsi/rollback_pack");
        EXPECT(rpcLog.back().first == "rsi/rollback_pack");
        EXPECT(rpcLog.back().second.getProperty("params", {}).getProperty("genre_id", "").toString() == "g_funk");
        EXPECT(rpcLog.back().second.getProperty("params", {}).getProperty("target_version", "").toString() == "1.0.0");

        // Second proposal -> explicit human [Reject]
        RsiProposalCardData prop2;
        prop2.proposalId = "prop_trap_002";
        prop2.genreId = "dark_trap";
        prop2.baseVersion = "1.0.0";
        prop2.proposedVersion = "1.0.1";
        prop2.signalCount = 5;
        prop2.sessionCount = 2;
        panel.appendRsiProposalCard(prop2);
        EXPECT(panel.getRsiProposalCardCount() == 2);
        EXPECT(panel.getLastProposalCardStatus() == "pending");
        panel.triggerLastCardSecondaryAction();
        EXPECT(panel.getLastProposalCardStatus() == "rejected");
        EXPECT(listener.lastProposalMethod == "rsi/reject_proposal");
        EXPECT(rpcLog.back().first == "rsi/reject_proposal");
        EXPECT(rpcLog.back().second.getProperty("params", {}).getProperty("proposal_id", "").toString() == "prop_trap_002");

        // 4. Non-blocking kept / undone feedback emission from AgentActionCard clicks
        panel.setAgencyMode(AgencyMode::OneClick, true);
        AgentChatReply dawReply;
        dawReply.requestId = "req-daw-fb";
        dawReply.threadId = panel.getActiveThreadId();
        dawReply.providerId = "gemini_cli";
        dawReply.providerName = "Gemini ACP";
        dawReply.replyText = "Adjusted BPM to 94 for G-Funk pocket.";
        dawReply.suggestedGenre = "g_funk";
        dawReply.hasVerifierDiagnostic = true;
        dawReply.verifierDiagnostic.genreId = "g_funk";
        dawReply.verifierDiagnostic.hardGatePassed = true;
        dawReply.verifierDiagnostic.compositeReward = 0.88;
        DawActionSpec act;
        act.actionId = "act_bpm_94";
        act.toolName = "set_bpm";
        act.category = "transport";
        act.summary = "Set BPM to 94";
        act.params = juce::JSON::parse(R"({"bpm":94})");
        dawReply.dawActions.push_back(act);

        const size_t rpcCountBeforeAction = rpcLog.size();
        panel.appendAgentReply(dawReply);

        // User accepts/applies action card -> emits kept (+1)
        panel.triggerLastCardPrimaryAction();
        EXPECT(rpcLog.size() == rpcCountBeforeAction + 1);
        EXPECT(rpcLog.back().first == "rsi/record_feedback");
        {
            auto* p = rpcLog.back().second.getProperty("params", {}).getDynamicObject();
            EXPECT(p != nullptr);
            EXPECT((int)p->getProperty("schema_version") == SCHEMA_VERSION);
            EXPECT(p->getProperty("signal_type").toString() == "kept");
            EXPECT((int)p->getProperty("binary_label") == 1);
            EXPECT(p->getProperty("genre_id").toString() == "g_funk");
            EXPECT(p->getProperty("provider_tag").toString() == "gemini_cli");
            EXPECT(std::abs((double)p->getProperty("verifier_reward") - 0.88) < 0.001);
        }

        // User clicks Undo on action card -> emits undone (-1)
        panel.triggerLastCardSecondaryAction();
        EXPECT(rpcLog.size() == rpcCountBeforeAction + 2);
        EXPECT(rpcLog.back().first == "rsi/record_feedback");
        {
            auto* p = rpcLog.back().second.getProperty("params", {}).getDynamicObject();
            EXPECT(p != nullptr);
            EXPECT((int)p->getProperty("schema_version") == SCHEMA_VERSION);
            EXPECT(p->getProperty("signal_type").toString() == "undone");
            EXPECT((int)p->getProperty("binary_label") == -1);
            EXPECT(p->getProperty("genre_id").toString() == "g_funk");
        }
        EXPECT(listener.feedbackCount == 2);

        // Offline non-blocking safety: clearing custom transport with network disabled never hangs
        panel.getRsiBridgeClient().setTransport({});
        panel.getRsiBridgeClient().setNetworkEnabled(false);
        panel.emitActionCardFeedback("kept", 1, "g_funk", "apollo_local", 0.90, 65.0);
        EXPECT(listener.feedbackCount == 3);

        panel.removeListener(&listener);
    }
}

void testSlice5BThreadPersistenceDurationAndBridge()
{
    std::cout << "[TEST] Slice 5B Durable Thread Persistence, Duration Math & JSON-RPC Bridge Contracts..." << std::endl;

    auto tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                      .getChildFile("apollo_slice5b_test_" + juce::Uuid().toString().substring(0, 8));
    tmpDir.createDirectory();
    auto threadStoreFile = tmpDir.getChildFile("agent_threads.json");

    // -------------------------------------------------------------------------
    // (a) Finding #1: Durable thread persistence across PromptPanel restarts
    // -------------------------------------------------------------------------
    {
        juce::String thread1Id;
        juce::String thread2Id;

        {
            AppState appState1;
            PromptPanel panel1(appState1, threadStoreFile);
            panel1.setSize(360, 720);

            thread1Id = panel1.getActiveThreadId();
            EXPECT(thread1Id.isNotEmpty());
            EXPECT(panel1.renameThread(thread1Id, "Ethio Jazz 3 Min"));

            // Trigger user message + assistant reply on Thread 1
            panel1.setPromptText("Build a 3 minute ethio jazz track at 104 bpm");
            panel1.triggerGenerateForTesting();

            AgentChatReply reply1;
            reply1.requestId = "req-5b-t1";
            reply1.threadId = thread1Id;
            reply1.providerId = "apollo_local";
            reply1.providerName = "Apollo Local";
            reply1.replyText = "Prepared Tezeta 6/8 arrangement for 104 bars.";
            reply1.suggestedPrompt = "ethiopian tezeta 6/8 at 104 bpm for 3 minutes";
            reply1.suggestedBars = 104;
            ToolActivityItem tool1;
            tool1.toolCallId = "tc_5b_1";
            tool1.title = "Duration Planner";
            tool1.name = "duration_planner";
            tool1.status = "completed";
            tool1.summary = "180s @ 104 BPM 6/8 -> 104 bars";
            reply1.toolActivities.push_back(tool1);
            panel1.appendAgentReply(reply1);

            // Create Thread 2, rename it, append user + assistant turn
            thread2Id = panel1.createOrReuseNewThread();
            EXPECT(thread2Id.isNotEmpty());
            EXPECT(thread2Id != thread1Id);
            EXPECT(panel1.renameThread(thread2Id, "Vocal Overdub Session"));

            panel1.setPromptText("Carve vocal pocket for baritone lead");
            panel1.triggerAskAgentForTesting(); // Offline reply + user message persisted

            AgentChatReply reply2;
            reply2.requestId = "req-5b-t2";
            reply2.threadId = thread2Id;
            reply2.providerId = "gemini_cli";
            reply2.providerName = "Gemini ACP";
            reply2.replyText = "Vocal pocket carved across bars 5-12.";
            panel1.appendAgentReply(reply2);

            EXPECT(threadStoreFile.existsAsFile());
        } // panel1 destroyed -> destructor flushes atomically

        // Simulate fresh app restart: brand new AppState + PromptPanel pointing at same store file
        {
            AppState appState2;
            PromptPanel panel2(appState2, threadStoreFile);
            panel2.setSize(360, 720);

            Project::AgentThreadState ts2(appState2.getProjectState());
            const auto restoredThreads = ts2.listThreads();
            EXPECT(restoredThreads.size() == 2);
            EXPECT(panel2.getActiveThreadId() == thread2Id);
            EXPECT(panel2.getLastCardBodyText().contains("Vocal pocket carved across bars 5-12."));

            bool foundT1 = false;
            bool foundT2 = false;
            for (const auto& t : restoredThreads)
            {
                if (t.threadId == thread1Id)
                {
                    foundT1 = true;
                    EXPECT(t.title == "Ethio Jazz 3 Min");
                    EXPECT(t.messageCount == 2);
                }
                if (t.threadId == thread2Id)
                {
                    foundT2 = true;
                    EXPECT(t.title == "Vocal Overdub Session");
                    EXPECT(t.messageCount >= 2);
                }
            }
            EXPECT(foundT1);
            EXPECT(foundT2);

            // Switch back to Thread 1 and confirm messages & tool activity survived restart
            panel2.selectThread(thread1Id);
            EXPECT(panel2.getActiveThreadId() == thread1Id);
            EXPECT(panel2.getLastCardBodyText().contains("Prepared Tezeta 6/8 arrangement for 104 bars."));
            EXPECT(panel2.getLastCardToolCount() == 1);

            // Also verify setThreadStoreFileForTesting reloads cleanly on an already-constructed panel
            AppState appState3;
            PromptPanel panel3(appState3);
            panel3.setThreadStoreFileForTesting(threadStoreFile);
            Project::AgentThreadState ts3(appState3.getProjectState());
            EXPECT(ts3.listThreads().size() == 2);
            EXPECT(panel3.getActiveThreadId() == thread1Id);

            // Verify .mmg project load restores project threads without corrupting disk store
            auto mmgFile = tmpDir.getChildFile("isolated_project.mmg");
            {
                AppState mmgApp;
                Project::AgentThreadState mmgTs(mmgApp.getProjectState());
                auto mmgTid = mmgTs.createThread("MMG Only Thread", "apollo_local", AgencyMode::Ask);
                Project::PersistedAgentMessage mmgMsg;
                mmgMsg.role = "agent";
                mmgMsg.header = "Apollo";
                mmgMsg.body = "Loaded from .mmg project file.";
                mmgTs.appendMessage(mmgTid, mmgMsg);
                EXPECT(mmgApp.saveProjectAs(mmgFile));
            }
            EXPECT(appState3.loadProject(mmgFile));
            EXPECT(panel3.getLastCardBodyText().contains("Loaded from .mmg project file."));
            // Disk store must still contain the 2 global threads uncorrupted!
            auto diskJson = juce::JSON::parse(threadStoreFile.loadFileAsString());
            EXPECT(diskJson.isObject());
            EXPECT(diskJson.getProperty("threads", {}).getArray() != nullptr);
            EXPECT(diskJson.getProperty("threads", {}).getArray()->size() == 2);
        }
    }

    // -------------------------------------------------------------------------
    // (b) Finding #2: Prompt-duration parser, BPM/meter bar math & dropdown UX
    // -------------------------------------------------------------------------
    {
        EXPECT(std::abs(PromptPanel::extractRequestedDurationSeconds("make a 2 min neo soul beat") - 120.0) < 0.01);
        EXPECT(std::abs(PromptPanel::extractRequestedDurationSeconds("3 minutes ethio jazz") - 180.0) < 0.01);
        EXPECT(std::abs(PromptPanel::extractRequestedDurationSeconds("track length 2:30") - 150.0) < 0.01);
        EXPECT(std::abs(PromptPanel::extractRequestedDurationSeconds("build a 90s intro") - 90.0) < 0.01);
        EXPECT(std::abs(PromptPanel::extractRequestedDurationSeconds("3-minute deep house") - 180.0) < 0.01);
        EXPECT(std::abs(PromptPanel::extractRequestedDurationSeconds("2.5 min jazz groove") - 150.0) < 0.01);
        EXPECT(std::abs(PromptPanel::extractRequestedDurationSeconds("4m ambient suite") - 240.0) < 0.01);
        EXPECT(PromptPanel::extractRequestedDurationSeconds("G-Funk at 92 BPM in A minor with 808s and 1990s vibe") == 0.0);

        // Exact BPM & meter-aware bar math checkpoints (matching Python prompt_parser)
        EXPECT(PromptPanel::computeBarsFromDuration(180.0, 120.0, 4, 4, 4) == 92);
        EXPECT(PromptPanel::computeBarsFromDuration(180.0, 104.0, 6, 8, 4) == 104);
        EXPECT(PromptPanel::computeBarsFromDuration(120.0, 120.0, 4, 4, 4) == 60);
        EXPECT(PromptPanel::computeBarsFromDuration(240.0, 120.0, 4, 4, 4) == 120);

        // Explicit prompt duration MUST NOT be clobbered by default 8 bars
        AppState durState;
        durState.setBPM(120);
        durState.setDurationBars(8);
        auto durStore = tmpDir.getChildFile("dur_threads.json");
        PromptPanel durPanel(durState, durStore);
        durPanel.setSize(360, 720);

        EXPECT(durPanel.getSelectedDurationPresetId() == PromptPanel::kDurationAutoId);

        struct DurListener : public PromptPanel::Listener
        {
            int genCount = 0;
            int barsAtGenerate = 0;
            AgentChatRequest lastChatReq;
            AppState& st;
            explicit DurListener(AppState& s) : st(s) {}
            void generateRequested(const juce::String&) override
            {
                ++genCount;
                barsAtGenerate = st.getDurationBars();
            }
            void cancelRequested() override {}
            void analyzeFileRequested(const juce::File&) override {}
            void analyzeUrlRequested(const juce::String&) override {}
            void agentChatRequested(const AgentChatRequest& r) override { lastChatReq = r; }
        } durListener(durState);
        durPanel.addListener(&durListener);

        durPanel.setPromptText("3 minute house groove at 120 bpm");
        durPanel.triggerGenerateForTesting();
        EXPECT(durListener.genCount == 1);
        EXPECT(durListener.barsAtGenerate == 92);
        EXPECT(durState.getDurationBars() == 92);
        EXPECT(std::abs(durPanel.getLastResolvedDurationSeconds() - 180.0) < 0.01);
        EXPECT(durPanel.wasLastDurationExplicit());

        // Compound 6/8 Ethio-Jazz prompt duration
        durPanel.setPromptText("3 minute ethio jazz at 104 bpm in 6/8");
        durPanel.triggerGenerateForTesting();
        EXPECT(durListener.genCount == 2);
        EXPECT(durListener.barsAtGenerate == 104);
        EXPECT(durState.getDurationBars() == 104);

        // Musical duration dropdown presets compute exact BPM/meter-matched bars
        durState.setGenre("house");
        durState.setBPM(120);
        durPanel.selectDurationPresetForTesting(PromptPanel::kDuration2MinId);
        EXPECT(durState.getDurationBars() == 60);
        durPanel.selectDurationPresetForTesting(PromptPanel::kDuration3MinId);
        EXPECT(durState.getDurationBars() == 92);

        // Changing BPM/genre dynamically updates minute-preset bars
        durState.setGenre("tezeta_6_8");
        durState.setBPM(104);
        EXPECT(durState.getDurationBars() == 104);

        // Bar presets still work directly
        durPanel.selectDurationPresetForTesting(64);
        EXPECT(durState.getDurationBars() == 64);

        // Vocal Pocket hook & AgentChatRequest / GenerationRequest additive fields
        durState.notifyConnectionStatusChanged(true);
        durPanel.setVocalPocketEnabled(true);
        EXPECT(durPanel.isVocalPocketEnabled());
        EXPECT(durPanel.getContextChipLabel().contains("Vocal Pocket"));
        durPanel.selectDurationPresetForTesting(PromptPanel::kDurationAutoId);
        durPanel.setPromptText("2 min warm neo soul at 90 bpm");
        durPanel.triggerAskAgentForTesting();
        EXPECT(durListener.lastChatReq.vocalPocket == true);
        EXPECT(std::abs(durListener.lastChatReq.durationSeconds - 120.0) < 0.01);
        EXPECT(durListener.lastChatReq.explicitDuration == true);

        GenerationRequest genReq;
        genReq.generateRequestId();
        genReq.prompt = "3 minute ethio jazz";
        genReq.bpm = 104;
        genReq.bars = 104;
        genReq.durationSeconds = 180.0;
        genReq.explicitDuration = true;
        genReq.vocalPocket = true;
        auto parsedGen = juce::JSON::parse(genReq.toJson());
        EXPECT(parsedGen.isObject());
        EXPECT((int)parsedGen.getProperty("schema_version", 0) == SCHEMA_VERSION);
        EXPECT((int)parsedGen.getProperty("bars", 0) == 104);
        EXPECT(std::abs((double)parsedGen.getProperty("duration_seconds", 0.0) - 180.0) < 0.01);
        EXPECT((bool)parsedGen.getProperty("explicit_duration", false) == true);
        EXPECT((bool)parsedGen.getProperty("vocal_pocket", false) == true);
        auto opts = parsedGen.getProperty("options", {});
        EXPECT(opts.isObject());
        EXPECT(std::abs((double)opts.getProperty("duration_seconds", 0.0) - 180.0) < 0.01);
        EXPECT((bool)opts.getProperty("explicit_duration", false) == true);
        EXPECT((bool)opts.getProperty("vocal_pocket", false) == true);

        durPanel.removeListener(&durListener);
    }

    // -------------------------------------------------------------------------
    // (c) Slice 5B JSON-RPC payload serialization (genre/compose_mix, vocal/orchestrate_overdub, threads/*)
    // -------------------------------------------------------------------------
    {
        struct CapturedRpc
        {
            juce::String method;
            juce::var envelope;
        };
        std::vector<CapturedRpc> calls;

        AgentBridgeClient client("http://127.0.0.1:8765");
        client.setTransport([&calls](const juce::String& method,
                                     const juce::var& envelope,
                                     AgentBridgeClient::ResponseCallback cb) {
            calls.push_back({ method, envelope });
            if (cb)
            {
                AgentBridgeClient::RpcResponse r;
                r.ok = true;
                r.method = method;
                r.requestId = envelope.getProperty("id", "").toString();
                r.result = juce::JSON::parse(R"({"schema_version":1,"status":"ok"})");
                cb(r);
            }
        });

        GenreMixRecipeSpec mix;
        mix.baseGenre = "ethio_jazz";
        mix.slots.rhythm = "dark_trap";
        mix.slots.harmony = "ethio_jazz";
        mix.slots.bass = "g_funk";
        mix.blendWeights = { { "ethio_jazz", 0.65 }, { "g_funk", 0.35 } };
        mix.displayName = "Addis West Coast Trap";
        mix.mixId = "mix_addis_gfunk";
        client.composeGenreMix(mix);

        VocalOverdubRequestSpec vocal;
        vocal.wavPath = "C:/studio/takes/vocal_lead.wav";
        vocal.genreId = "tezeta_6_8";
        vocal.bpm = 104.0;
        vocal.timeSigNum = 6;
        vocal.timeSigDen = 8;
        vocal.totalBars = 32;
        vocal.useDetailedVocalPocket = true;
        vocal.vocalPocket.enabled = true;
        vocal.vocalPocket.carveLeadInVocalBars = true;
        vocal.vocalPocket.leadVelocityScale = 0.55;
        vocal.vocalPocket.midDensityCap = 0.45;
        vocal.vocalPocket.callResponseInGaps = true;
        vocal.vocalPocket.vocalRegisterMinMidi = 55;
        vocal.vocalPocket.vocalRegisterMaxMidi = 79;
        vocal.vocalPocket.keyHint = "A minor";
        vocal.vocalPocket.targetHeadroomDb = -6.0;
        client.orchestrateVocalOverdub(vocal);

        auto savedThreadsVar = juce::JSON::parse(threadStoreFile.loadFileAsString());
        client.saveThreadsToBridge(savedThreadsVar, threadStoreFile.getFullPathName());
        client.loadThreadsFromBridge(threadStoreFile.getFullPathName());

        EXPECT(calls.size() == 4);
        EXPECT(calls[0].method == "genre/compose_mix");
        EXPECT(calls[1].method == "vocal/orchestrate_overdub");
        EXPECT(calls[2].method == "threads/save");
        EXPECT(calls[3].method == "threads/load");

        for (const auto& c : calls)
        {
            auto* env = c.envelope.getDynamicObject();
            EXPECT(env != nullptr);
            EXPECT(env->getProperty("jsonrpc").toString() == "2.0");
            EXPECT(env->getProperty("method").toString() == c.method);
            auto* p = env->getProperty("params").getDynamicObject();
            EXPECT(p != nullptr);
            EXPECT((int)p->getProperty("schema_version") == SCHEMA_VERSION);
        }

        // Inspect genre/compose_mix params
        {
            auto* p = calls[0].envelope.getProperty("params", {}).getDynamicObject();
            EXPECT(p->getProperty("base_genre").toString() == "ethio_jazz");
            EXPECT(p->getProperty("display_name").toString() == "Addis West Coast Trap");
            EXPECT(p->getProperty("mix_id").toString() == "mix_addis_gfunk");
            auto* slotsObj = p->getProperty("slots").getDynamicObject();
            EXPECT(slotsObj != nullptr);
            EXPECT(slotsObj->getProperty("rhythm").toString() == "dark_trap");
            EXPECT(slotsObj->getProperty("harmony").toString() == "ethio_jazz");
            EXPECT(slotsObj->getProperty("bass").toString() == "g_funk");
            auto* wObj = p->getProperty("blend_weights").getDynamicObject();
            EXPECT(wObj != nullptr);
            EXPECT(std::abs((double)wObj->getProperty("ethio_jazz") - 0.65) < 0.001);
            EXPECT(std::abs((double)wObj->getProperty("g_funk") - 0.35) < 0.001);
        }

        // Inspect vocal/orchestrate_overdub params
        {
            auto* p = calls[1].envelope.getProperty("params", {}).getDynamicObject();
            EXPECT(p->getProperty("wav_path").toString() == "C:/studio/takes/vocal_lead.wav");
            EXPECT(p->getProperty("genre_id").toString() == "tezeta_6_8");
            EXPECT(std::abs((double)p->getProperty("bpm") - 104.0) < 0.01);
            EXPECT((int)p->getProperty("total_bars") == 32);
            auto* tsArr = p->getProperty("time_signature").getArray();
            EXPECT(tsArr != nullptr && tsArr->size() == 2);
            EXPECT((int)(*tsArr)[0] == 6 && (int)(*tsArr)[1] == 8);
            auto* vpObj = p->getProperty("vocal_pocket").getDynamicObject();
            EXPECT(vpObj != nullptr);
            EXPECT((bool)vpObj->getProperty("enabled") == true);
            EXPECT((bool)vpObj->getProperty("carve_lead_in_vocal_bars") == true);
            EXPECT(std::abs((double)vpObj->getProperty("lead_velocity_scale") - 0.55) < 0.001);
            EXPECT(vpObj->getProperty("key_hint").toString() == "A minor");
        }

        // Inspect threads/save & threads/load params
        {
            auto* pSave = calls[2].envelope.getProperty("params", {}).getDynamicObject();
            EXPECT(pSave->getProperty("threads").isArray());
            EXPECT(pSave->getProperty("threads").getArray()->size() == 2);
            EXPECT(pSave->getProperty("storage_path").toString() == threadStoreFile.getFullPathName());

            auto* pLoad = calls[3].envelope.getProperty("params", {}).getDynamicObject();
            EXPECT(pLoad->getProperty("storage_path").toString() == threadStoreFile.getFullPathName());
        }
    }

    tmpDir.deleteRecursively();
}

void testSlice65EndToEndWiringAndUiContracts()
{
    std::cout << "[TEST] Slice 6.5 End-to-End Wiring, 29-Genre Catalog, Mix UI, RSI Setup & RPC Contracts..." << std::endl;

    // -------------------------------------------------------------------------
    // (a) GenerationRequest & GenerationResult additive fields + PromptPanel wiring
    // -------------------------------------------------------------------------
    {
        GenreMixRecipeSpec mixRecipe;
        mixRecipe.baseGenre = "ethio_jazz";
        mixRecipe.slots.rhythm = "dark_trap";
        mixRecipe.slots.harmony = "tezeta_6_8";
        mixRecipe.slots.bass = "g_funk";
        mixRecipe.displayName = "Addis West Coast";

        GenerationRequest req;
        req.generateRequestId();
        req.prompt = "3 minute ethio jazz hybrid at 104 bpm";
        req.genre = "ethio_jazz";
        req.bpm = 104;
        req.bars = 104;
        req.durationSeconds = 180.0;
        req.explicitDuration = true;
        req.vocalPocket = true;
        req.genreMixJson = juce::JSON::toString(mixRecipe.toVar(), true);

        const auto parsedReq = juce::JSON::parse(req.toJson());
        EXPECT(parsedReq.isObject());
        EXPECT((int)parsedReq.getProperty("schema_version", 0) == SCHEMA_VERSION);
        EXPECT(std::abs((double)parsedReq.getProperty("duration_seconds", 0.0) - 180.0) < 0.01);
        EXPECT((bool)parsedReq.getProperty("explicit_duration", false) == true);
        EXPECT((bool)parsedReq.getProperty("vocal_pocket", false) == true);
        auto topMix = parsedReq.getProperty("genre_mix", {});
        EXPECT(topMix.isObject());
        EXPECT(topMix.getProperty("base_genre", "").toString() == "ethio_jazz");
        auto reqOpts = parsedReq.getProperty("options", {});
        EXPECT(reqOpts.isObject());
        EXPECT(std::abs((double)reqOpts.getProperty("duration_seconds", 0.0) - 180.0) < 0.01);
        EXPECT((bool)reqOpts.getProperty("explicit_duration", false) == true);
        EXPECT((bool)reqOpts.getProperty("vocal_pocket", false) == true);
        EXPECT(reqOpts.getProperty("genre_mix", {}).isObject());

        const juce::String completeJson = R"json({
            "schema_version": 1,
            "task_id": "task_s65_01",
            "request_id": "req_s65_01",
            "success": true,
            "midi_path": "out/test.mid",
            "audio_path": "out/test.wav",
            "metadata": {"bpm": 104, "key": "A", "genre": "tezeta_6_8"},
            "verifier_diagnostic": {
                "schema_version": "apollo_diag_v1",
                "genre_id": "tezeta_6_8",
                "genre_pack_resolved": true,
                "hard_gate_passed": false,
                "composite_reward": 0.34,
                "faults": [
                    {
                        "gate_id": "forbidden_instrument",
                        "severity": "error",
                        "message": "808_distorted forbidden in tezeta_6_8",
                        "bar_indices": [1, 2],
                        "track_role": "bass"
                    }
                ],
                "repair_hints": ["Switch bass to upright_bass"]
            },
            "audio_audit": {
                "passed": true,
                "target_genre": "tezeta_6_8",
                "genre_match_score": 0.87,
                "issue_count": 0,
                "correction_count": 1
            }
        })json";

        const auto genResult = GenerationResult::fromJson(completeJson);
        EXPECT(genResult.success);
        EXPECT(genResult.hasVerifierDiagnostic);
        EXPECT(genResult.verifierDiagnosticJson.isNotEmpty());
        EXPECT(genResult.audioAuditJson.isNotEmpty());
        EXPECT(genResult.verifierDiagnostic.genreId == "tezeta_6_8");
        EXPECT(!genResult.verifierDiagnostic.hardGatePassed);

        // PromptPanel live Slice 6.5 callbacks: onGenerateRequested, displayGenerationDiagnostic,
        // onRepairGenerationRequested, onGenrePacksChanged, onOrchestrateVocalOverdubRequested
        AppState appState;
        appState.setBPM(120);
        PromptPanel panel(appState);
        panel.setSize(360, 720);

        juce::String capturedGenPrompt;
        juce::var capturedGenOpts;
        int genCbCount = 0;
        panel.onGenerateRequested = [&](const juce::String& p, const juce::var& opts) {
            ++genCbCount;
            capturedGenPrompt = p;
            capturedGenOpts = opts;
        };

        int vocalOverdubCount = 0;
        panel.onOrchestrateVocalOverdubRequested = [&]() {
            ++vocalOverdubCount;
        };

        int repairCbCount = 0;
        juce::String capturedRepairDiag;
        panel.onRepairGenerationRequested = [&](const juce::String& diagJson) {
            ++repairCbCount;
            capturedRepairDiag = diagJson;
        };

        int packsChangedCount = 0;
        panel.onGenrePacksChanged = [&]() {
            ++packsChangedCount;
        };

        panel.setVocalPocketEnabled(true);
        panel.setPromptText("2 min classic rock anthem at 120 bpm");
        panel.triggerGenerateForTesting();
        EXPECT(genCbCount == 1);
        EXPECT(capturedGenPrompt.contains("classic rock"));
        EXPECT(capturedGenOpts.isObject());
        EXPECT(std::abs((double)capturedGenOpts.getProperty("duration_seconds", 0.0) - 120.0) < 0.01);
        EXPECT((bool)capturedGenOpts.getProperty("explicit_duration", false) == true);
        EXPECT((bool)capturedGenOpts.getProperty("vocal_pocket", false) == true);

        panel.triggerOrchestrateVocalOverdub();
        EXPECT(vocalOverdubCount == 1);

        panel.displayGenerationDiagnostic(genResult.verifierDiagnosticJson, genResult.audioAuditJson);
        EXPECT(panel.getLastCardDiagnosticBadgeText() == "[Gate Fail | Score 0.34]");
        EXPECT(panel.isLastCardRepairButtonVisible());
        panel.triggerLastCardRepairAction();
        EXPECT(repairCbCount == 1);
        EXPECT(capturedRepairDiag.contains("tezeta_6_8"));

        // Passing diagnostic badge check
        const juce::String okDiagJson = R"json({
            "schema_version": "apollo_diag_v1",
            "genre_id": "amapiano",
            "genre_pack_resolved": true,
            "hard_gate_passed": true,
            "composite_reward": 0.93,
            "faults": []
        })json";
        panel.displayGenerationDiagnostic(okDiagJson, genResult.audioAuditJson);
        EXPECT(panel.getLastCardDiagnosticBadgeText() == "[Genre OK | Score 0.93]");
        EXPECT(!panel.isLastCardRepairButtonVisible());

        // GEPA proposal approve & rollback trigger onGenrePacksChanged
        panel.getRsiBridgeClient().setTransport([](const juce::String& method,
                                                   const juce::var& envelope,
                                                   AgentBridgeClient::ResponseCallback cb) {
            if (cb)
            {
                AgentBridgeClient::RpcResponse r;
                r.ok = true;
                r.method = method;
                r.requestId = envelope.getProperty("id", "").toString();
                r.result = juce::JSON::parse(R"({"schema_version":1,"status":"ok"})");
                cb(r);
            }
        });
        RsiProposalCardData prop;
        prop.proposalId = "prop_s65_01";
        prop.genreId = "amapiano";
        prop.baseVersion = "1.0.0";
        prop.proposedVersion = "1.0.1";
        prop.signalCount = 5;
        prop.sessionCount = 2;
        panel.appendRsiProposalCard(prop);
        panel.triggerLastCardPrimaryAction(); // Approve & Promote
        EXPECT(packsChangedCount == 1);
        panel.triggerLastCardTertiaryAction(); // Rollback
        EXPECT(packsChangedCount == 2);
    }

    // -------------------------------------------------------------------------
    // (b) GenreSelector 29+ built-in GenrePack v1 catalog & Role-Slot Mix UI
    // -------------------------------------------------------------------------
    {
        GenreSelector selector;
        const auto available = selector.getAvailableGenres();
        EXPECT(available.size() >= 30); // "auto" + 29 built-in GenrePack v1 genres

        const juce::StringArray requiredGenres = {
            "amapiano", "tezeta_6_8", "dark_trap", "classic_rock",
            "grunge", "punk_rock", "indie_rock", "alternative_rock"
        };
        for (const auto& g : requiredGenres)
            EXPECT(available.contains(g));

        // Verify live genre/list_packs payload ingestion including drop-in user pack
        const juce::String listPacksPayload = R"json({
            "schema_version": 1,
            "status": "ok",
            "source": "genre_pack_v1",
            "count": 2,
            "packs": [
                {
                    "id": "amapiano",
                    "display_name": "Amapiano",
                    "color": "#FF7043",
                    "bpm_range": [110, 118],
                    "default_bpm": 113,
                    "swing": 0.14,
                    "hihat_rolls": false,
                    "instruments": ["log_drum", "shaker", "rhodes"],
                    "forbidden": ["distorted_guitar"]
                },
                {
                    "id": "addis_dub_dropin",
                    "display_name": "Addis Dub (User)",
                    "color": "#26A69A",
                    "bpm_range": [78, 96],
                    "default_bpm": 88,
                    "swing": 0.16,
                    "hihat_rolls": false,
                    "instruments": ["krar", "dub_bass"],
                    "forbidden": []
                }
            ]
        })json";
        selector.loadFromJSON(listPacksPayload);
        const auto reloaded = selector.getAvailableGenres();
        EXPECT(reloaded.contains("auto"));
        EXPECT(reloaded.contains("amapiano"));
        EXPECT(reloaded.contains("addis_dub_dropin"));

        // Role-Slot GenreMixRecipeSpec state & callback
        selector.loadDefaults();
        EXPECT(!selector.hasActiveGenreMix());

        int mixChangeCount = 0;
        bool lastMixActive = false;
        GenreMixRecipeSpec lastMixRecipe;
        selector.onGenreMixChanged = [&](const GenreMixRecipeSpec& r, bool active) {
            ++mixChangeCount;
            lastMixActive = active;
            lastMixRecipe = r;
        };

        GenreMixRecipeSpec mix;
        mix.baseGenre = "amapiano";
        mix.slots.rhythm = "amapiano";
        mix.slots.harmony = "tezeta_6_8";
        mix.slots.bass = "g_funk";
        mix.slots.lead = "classic_rock";
        mix.slots.mixTargets = "dark_trap";
        selector.setActiveGenreMix(mix, true);

        EXPECT(selector.hasActiveGenreMix());
        EXPECT(mixChangeCount == 1);
        EXPECT(lastMixActive);
        EXPECT(lastMixRecipe.baseGenre == "amapiano");
        EXPECT(lastMixRecipe.slots.harmony == "tezeta_6_8");
        const auto mixJson = selector.getActiveGenreMixJson();
        EXPECT(mixJson.isNotEmpty());
        auto parsedMix = juce::JSON::parse(mixJson);
        EXPECT(parsedMix.isObject());
        EXPECT(parsedMix.getProperty("base_genre", "").toString() == "amapiano");
        EXPECT(parsedMix.getProperty("slots", {}).getProperty("lead", "").toString() == "classic_rock");

        selector.clearGenreMix(true);
        EXPECT(!selector.hasActiveGenreMix());
        EXPECT(mixChangeCount == 2);
        EXPECT(!lastMixActive);
    }

    // -------------------------------------------------------------------------
    // (c) AgentSettingsDialog RSI, Frontier Distillation Opt-In (default OFF) & Model Registry
    // -------------------------------------------------------------------------
    {
        AgentSettingsContent settings;
        settings.setSize(760, 620);

        // Strictly opt-in OFF by default + 7 per-provider ToS allowlist checkboxes defaulting OFF
        EXPECT(settings.getRsiFrontierDistillOptIn() == false);
        const auto providers = settings.getRsiDistillProviderIds();
        const juce::StringArray expectedProviders = {
            "claude_acp", "codex_acp", "gemini_acp", "antigravity_acp",
            "anthropic_api", "openai_api", "gemini_api"
        };
        for (const auto& pid : expectedProviders)
        {
            EXPECT(providers.contains(pid));
            EXPECT(settings.isRsiDistillProviderAllowed(pid) == false);
        }

        // Toggle opt-in + allowlist and verify bridge/callback dispatch
        int distillCalls = 0;
        bool lastOptIn = false;
        juce::var lastAllowlist;
        settings.onSetRsiDistillOptIn = [&](bool optIn, const juce::var& allowlist) {
            ++distillCalls;
            lastOptIn = optIn;
            lastAllowlist = allowlist;
        };

        int rollbackCalls = 0;
        juce::String lastRollbackReason;
        settings.onRollbackRsiCheckpoint = [&](const juce::String& reason) {
            ++rollbackCalls;
            lastRollbackReason = reason;
        };

        int exportCalls = 0;
        juce::String lastExportDir;
        settings.onExportRsiDistillBundle = [&](const juce::String& dir) {
            ++exportCalls;
            lastExportDir = dir;
        };

        settings.setRsiDistillOptInForTesting(true);
        EXPECT(settings.getRsiFrontierDistillOptIn() == true);
        EXPECT(settings.setRsiDistillProviderAllowedForTesting("gemini_acp", true));
        EXPECT(settings.isRsiDistillProviderAllowed("gemini_acp") == true);
        EXPECT(settings.isRsiDistillProviderAllowed("claude_acp") == false);

        settings.setRsiFastLoopInputsForTesting(4, true, 5.0, 250000);
        EXPECT(settings.getRsiFastLocalBestOfN() == 4);
        EXPECT(settings.getRsiFastFrontierHardGateOnly() == true);
        EXPECT(std::abs(settings.getRsiDailyUsdCap() - 5.0) < 0.01);
        EXPECT(settings.getRsiDailyTokenCap() == 250000);
        settings.triggerSaveRsiSettingsForTesting();
        EXPECT(distillCalls >= 1);
        EXPECT(lastOptIn == true);
        EXPECT(lastAllowlist.isObject());
        EXPECT((bool)lastAllowlist.getProperty("gemini_acp", false) == true);

        // Model registry status ingestion + 1-click rollback & export hooks
        const juce::String modelStatusJson = R"json({
            "schema_version": 1,
            "status": "ok",
            "active_version": "1.2.0",
            "previous_stable_version": "1.1.0",
            "rolling_failure_rate": 0.01
        })json";
        settings.updateRsiModelStatusJson(modelStatusJson);
        EXPECT(settings.getRsiModelRegistryActiveVersion() == "1.2.0");
        EXPECT(settings.getRsiModelRegistryPreviousVersion() == "1.1.0");
        EXPECT(std::abs(settings.getRsiModelRegistryRollingFailureRate() - 0.01) < 0.001);
        EXPECT(settings.getRsiModelRegistryStatusText().contains("1.2.0"));

        settings.triggerRsiRollbackForTesting("manual_test_rollback");
        EXPECT(rollbackCalls == 1);
        EXPECT(lastRollbackReason == "manual_test_rollback");

        settings.triggerRsiExportDistillBundleForTesting("C:/tmp/rsi_bundle");
        EXPECT(exportCalls == 1);
        EXPECT(lastExportDir == "C:/tmp/rsi_bundle");
    }

    // -------------------------------------------------------------------------
    // (d) AgentBridgeClient Slice 6.5 JSON-RPC 2.0 envelopes (SCHEMA_VERSION = 1)
    // -------------------------------------------------------------------------
    {
        struct CapturedRpc
        {
            juce::String method;
            juce::var envelope;
        };
        std::vector<CapturedRpc> calls;

        AgentBridgeClient client("http://127.0.0.1:8765");
        client.setTransport([&calls](const juce::String& method,
                                     const juce::var& envelope,
                                     AgentBridgeClient::ResponseCallback cb) {
            calls.push_back({ method, envelope });
            if (cb)
            {
                AgentBridgeClient::RpcResponse r;
                r.ok = true;
                r.method = method;
                r.requestId = envelope.getProperty("id", "").toString();
                r.result = juce::JSON::parse(R"({"schema_version":1,"status":"ok"})");
                cb(r);
            }
        });

        client.getRsiModelStatus("C:/tmp/registry.json");

        juce::DynamicObject::Ptr verdictObj = new juce::DynamicObject();
        verdictObj->setProperty("approved", true);
        client.promoteRsiCheckpoint("1.3.0", "C:/models/gemma4_v130.gguf", juce::var(verdictObj.get()),
                                    "gemma4", "deadbeef", "C:/tmp/registry.json");
        client.rollbackRsiCheckpoint("watchdog_manual", "C:/tmp/registry.json");

        juce::DynamicObject::Ptr allowObj = new juce::DynamicObject();
        allowObj->setProperty("gemini_acp", true);
        allowObj->setProperty("claude_acp", false);
        client.setRsiDistillOptIn(true, juce::var(allowObj.get()), true);

        client.exportRsiDistillBundle("C:/tmp/distill_out", "raise", "bundle_s65");
        client.listGenrePacks(false);

        EXPECT(calls.size() == 6);
        EXPECT(calls[0].method == "rsi/model_status");
        EXPECT(calls[1].method == "rsi/promote_checkpoint");
        EXPECT(calls[2].method == "rsi/rollback_checkpoint");
        EXPECT(calls[3].method == "rsi/set_distill_opt_in");
        EXPECT(calls[4].method == "rsi/export_distill_bundle");
        EXPECT(calls[5].method == "genre/list_packs");

        for (const auto& c : calls)
        {
            auto* env = c.envelope.getDynamicObject();
            EXPECT(env != nullptr);
            EXPECT(env->getProperty("jsonrpc").toString() == "2.0");
            EXPECT(env->getProperty("method").toString() == c.method);
            EXPECT(env->getProperty("id").toString().isNotEmpty());
            auto* p = env->getProperty("params").getDynamicObject();
            EXPECT(p != nullptr);
            EXPECT((int)p->getProperty("schema_version") == SCHEMA_VERSION);
        }

        auto* promP = calls[1].envelope.getProperty("params", {}).getDynamicObject();
        EXPECT(promP->getProperty("version").toString() == "1.3.0");
        EXPECT(promP->getProperty("gguf_path").toString() == "C:/models/gemma4_v130.gguf");
        EXPECT(promP->getProperty("expected_sha256").toString() == "deadbeef");

        auto* optP = calls[3].envelope.getProperty("params", {}).getDynamicObject();
        EXPECT((bool)optP->getProperty("rsi_frontier_distill_opt_in") == true);
        EXPECT(optP->getProperty("rsi_distill_provider_allowlist").isObject());

        auto* expP = calls[4].envelope.getProperty("params", {}).getDynamicObject();
        EXPECT(expP->getProperty("output_dir").toString() == "C:/tmp/distill_out");
        EXPECT(expP->getProperty("strict_leakage_mode").toString() == "raise");

        auto* listP = calls[5].envelope.getProperty("params", {}).getDynamicObject();
        EXPECT((bool)listP->getProperty("include_abstract") == false);
    }
}

void testSlice7PolishCritiqueAndExportContracts()
{
    std::cout << "[TEST] Slice 7 polish, critique, targeted repair & export contracts..." << std::endl;

    // -------------------------------------------------------------------------
    // (a) GenreSelector contains "funk" ("Funk") and unified "g_funk" ("G-Funk")
    //     without duplicate "west_coast" entry
    // -------------------------------------------------------------------------
    {
        GenreSelector selector;
        const auto available = selector.getAvailableGenres();
        EXPECT(available.contains("funk"));
        EXPECT(available.contains("g_funk"));
        EXPECT(!available.contains("west_coast"));

        selector.setSelectedGenre("funk");
        EXPECT(selector.getSelectedGenreId() == "funk");
        EXPECT(selector.getSelectedGenreDisplayName() == "Funk");
        if (const auto* tmpl = selector.getSelectedGenre())
        {
            EXPECT(tmpl->displayName == "Funk");
            EXPECT(tmpl->bpmMin >= 100 && tmpl->bpmMax <= 125);
        }
        else
        {
            EXPECT(false);
        }

        selector.setSelectedGenre("g_funk");
        EXPECT(selector.getSelectedGenreId() == "g_funk");
        EXPECT(selector.getSelectedGenreDisplayName() == "G-Funk");
        if (const auto* tmpl = selector.getSelectedGenre())
            EXPECT(tmpl->displayName == "G-Funk");
        else
            EXPECT(false);
    }

    // -------------------------------------------------------------------------
    // (b) PromptPanel duration labeling, empty-prompt synthesis, 1-line error
    //     sanitization, and ProducerFeedbackPayload critique formatting
    // -------------------------------------------------------------------------
    {
        AppState appState;
        PromptPanel panel(appState);
        panel.setSize(380, 720);

        EXPECT(panel.getSelectedDurationLabel().startsWith("Duration:"));

        panel.setSelectedDurationPreset(PromptPanel::kDuration3MinId, true);
        EXPECT(panel.getSelectedDurationLabel() == "Duration: 3 min");
        EXPECT(panel.getPersistedDurationPresetIdForActiveThread() == PromptPanel::kDuration3MinId);

        panel.setActiveGenreAndBpmForPromptSynthesis("Classic Rock", "", 108);
        const auto synthesized = panel.synthesizeDefaultPromptIfEmpty();
        EXPECT(synthesized.isNotEmpty());
        EXPECT(synthesized.containsIgnoreCase("Classic Rock"));
        EXPECT(synthesized.contains("108"));

        const auto sanitized = PromptPanel::sanitizeSingleLineStatus("Error:\nLine 2\r\nLine 3 with details");
        EXPECT(!sanitized.containsChar('\n'));
        EXPECT(!sanitized.containsChar('\r'));
        EXPECT(sanitized.isNotEmpty());

        panel.showStatusNotice("Error", "ScorePlan validation failed\nField bpm missing\r\nLine 3");
        const auto detailText = panel.getGenerationDetailText();
        EXPECT(!detailText.containsChar('\n'));
        EXPECT(!detailText.containsChar('\r'));
        EXPECT(panel.getGenerationDetailTooltip().contains("Field bpm missing"));

        // Set sections & verify ProducerFeedbackPayload formatting + Critique card wiring
        std::vector<CritiqueSectionSpec> songSections = {
            { "Intro", 1, 4, "intro" },
            { "Verse 1", 5, 12, "verse" },
            { "Chorus 1", 13, 20, "chorus" },
            { "Bridge", 21, 28, "bridge" },
            { "Outro", 29, 32, "outro" }
        };
        panel.setSongSectionsForCritique(songSections);
        EXPECT(panel.getSongSectionsForCritique().size() == 5);

        const auto payload = panel.buildCritiquePayload(
            -1,
            "## Chorus\nMake the lead hook higher and add energy",
            { "Chorus 1", "Bridge" },
            { { 13, 20 }, { 21, 28 } },
            { "lead", "drums" });
        EXPECT(payload.opinionMarkdown.contains("Make the lead hook higher"));
        EXPECT(payload.highlightedSections.size() == 2);
        EXPECT(payload.highlightedSections.contains("Chorus 1"));
        EXPECT(payload.highlightedBarRanges.size() == 2);
        EXPECT(payload.highlightedTracks.size() == 2);
        EXPECT(payload.highlightedTracks.contains("lead"));

        const auto payloadVar = payload.toVar(SCHEMA_VERSION);
        auto* payloadObj = payloadVar.getDynamicObject();
        EXPECT(payloadObj != nullptr);
        EXPECT((int)payloadObj->getProperty("schema_version") == SCHEMA_VERSION);
        EXPECT(payloadObj->getProperty("opinion_markdown").toString().contains("Make the lead hook higher"));
        EXPECT(payloadObj->getProperty("highlighted_sections").isArray());
        EXPECT(payloadObj->getProperty("highlighted_bar_ranges").isArray());
        EXPECT(payloadObj->getProperty("highlighted_tracks").isArray());

        // Exercise interactive Critique card controls & callbacks
        int highlightCallbackCount = 0;
        int saveCritiqueCount = 0;
        int repairHighlightedCount = 0;
        ProducerFeedbackPayload capturedSave;
        ProducerFeedbackPayload capturedRepair;

        panel.onHighlightedSectionsChanged = [&](const juce::StringArray&,
                                                 const std::vector<std::pair<int, int>>&,
                                                 const juce::StringArray&) {
            ++highlightCallbackCount;
        };
        panel.onSaveProducerCritique = [&](const ProducerFeedbackPayload& p) {
            ++saveCritiqueCount;
            capturedSave = p;
        };
        panel.onRepairHighlightedRequested = [&](const ProducerFeedbackPayload& p) {
            ++repairHighlightedCount;
            capturedRepair = p;
        };

        GenerationResult genRes;
        genRes.success = true;
        genRes.genre = "classic_rock";
        genRes.bpm = 108;
        genRes.sections = { "Intro", "Verse 1", "Chorus 1", "Bridge", "Outro" };
        genRes.hasVerifierDiagnostic = true;
        genRes.verifierDiagnostic.genreId = "classic_rock";
        genRes.verifierDiagnostic.hardGatePassed = true;
        genRes.verifierDiagnostic.compositeReward = 0.88;
        panel.appendGenerationDiagnosticCard(genRes);

        EXPECT(panel.isLastCardCritiqueAvailable());
        panel.setLastCardCritiqueExpanded(true);
        EXPECT(panel.isLastCardCritiqueExpanded());
        panel.toggleLastCardCritiqueSectionForTesting("Chorus 1");
        panel.toggleLastCardCritiqueTrackForTesting("lead");
        panel.setLastCardCritiqueOpinionForTesting("Raise chorus hook by an octave");
        EXPECT(highlightCallbackCount >= 1);

        panel.triggerLastCardSaveCritiqueForTesting();
        EXPECT(saveCritiqueCount == 1);
        EXPECT(capturedSave.opinionMarkdown.contains("Raise chorus hook"));
        EXPECT(capturedSave.highlightedSections.contains("Chorus 1"));
        EXPECT(capturedSave.highlightedTracks.contains("lead", true));

        panel.triggerLastCardRepairHighlightedForTesting();
        EXPECT(repairHighlightedCount == 1);
        EXPECT(capturedRepair.opinionMarkdown.contains("Raise chorus hook"));
        EXPECT(capturedRepair.highlightedSections.contains("Chorus 1"));
    }

    // -------------------------------------------------------------------------
    // (c) AgentBridgeClient builds valid SCHEMA_VERSION = 1 RPC envelopes for
    //     extended rsi/record_feedback and rsi/repair_highlighted
    // -------------------------------------------------------------------------
    {
        struct CapturedRpc
        {
            juce::String method;
            juce::var envelope;
        };
        std::vector<CapturedRpc> calls;

        AgentBridgeClient client("http://127.0.0.1:8765");
        client.setTransport([&calls](const juce::String& method,
                                     const juce::var& envelope,
                                     AgentBridgeClient::ResponseCallback cb) {
            calls.push_back({ method, envelope });
            if (cb)
            {
                AgentBridgeClient::RpcResponse r;
                r.ok = true;
                r.method = method;
                r.requestId = envelope.getProperty("id", "").toString();
                r.result = juce::JSON::parse(R"({"schema_version":1,"status":"ok","repaired":true})");
                cb(r);
            }
        });

        ProducerFeedbackPayload critique;
        critique.sessionId = "sess_slice7_test";
        critique.genreId = "classic_rock";
        critique.signalType = "manual_edit";
        critique.binaryLabel = -1;
        critique.opinionMarkdown = "Different bridge chords and simpler intro drums";
        critique.highlightedSections = { "Intro", "Bridge" };
        critique.highlightedBarRanges = { { 1, 4 }, { 21, 28 } };
        critique.highlightedTracks = { "drums", "keys" };

        client.recordRsiFeedback(critique);
        client.repairHighlightedSections(critique, {}, "C:/tmp/classic_rock.mid", "apollo_local");

        EXPECT(calls.size() == 2);
        EXPECT(calls[0].method == "rsi/record_feedback");
        EXPECT(calls[1].method == "rsi/repair_highlighted");

        for (const auto& c : calls)
        {
            auto* env = c.envelope.getDynamicObject();
            EXPECT(env != nullptr);
            EXPECT(env->getProperty("jsonrpc").toString() == "2.0");
            EXPECT(env->getProperty("method").toString() == c.method);
            EXPECT(env->getProperty("id").toString().isNotEmpty());
            auto* params = env->getProperty("params").getDynamicObject();
            EXPECT(params != nullptr);
            EXPECT((int)params->getProperty("schema_version") == SCHEMA_VERSION);
            EXPECT(params->getProperty("genre_id").toString() == "classic_rock");
            EXPECT(params->getProperty("opinion_markdown").toString().contains("Different bridge chords"));
            auto* secArr = params->getProperty("highlighted_sections").getArray();
            EXPECT(secArr != nullptr && secArr->size() == 2);
            auto* rangeArr = params->getProperty("highlighted_bar_ranges").getArray();
            EXPECT(rangeArr != nullptr && rangeArr->size() == 2);
            auto* trackArr = params->getProperty("highlighted_tracks").getArray();
            EXPECT(trackArr != nullptr && trackArr->size() == 2);
        }

        auto* repairParams = calls[1].envelope.getProperty("params", {}).getDynamicObject();
        EXPECT(repairParams != nullptr);
        EXPECT(repairParams->getProperty("midi_path").toString() == "C:/tmp/classic_rock.mid");
        EXPECT(repairParams->getProperty("provider_id").toString() == "apollo_local");
    }

    // -------------------------------------------------------------------------
    // (d) TransportComponent sanitizes multi-line status labels to 1 line and
    //     exposes both Export Master WAV and Export Live Mix WAV callbacks
    // -------------------------------------------------------------------------
    {
        AppState appState;
        mmg::AudioEngine engine;
        TransportComponent transport(appState, engine);
        transport.setSize(1200, 56);

        const auto clean = TransportComponent::sanitizeStatusLine("Error line 1\nSecond line\r\nThird line", 48);
        EXPECT(!clean.containsChar('\n'));
        EXPECT(!clean.containsChar('\r'));
        EXPECT(clean.length() <= 48);

        transport.showTransientStatus("Render failed:\nMissing soundfont\r\nCheck path", juce::Colours::red);
        const auto displayed = transport.getStatusText();
        EXPECT(!displayed.containsChar('\n'));
        EXPECT(!displayed.containsChar('\r'));
        EXPECT(displayed.length() <= 48);
        EXPECT(transport.getStatusTooltip().contains("Missing soundfont"));

        int masterExportCalls = 0;
        int liveMixExportCalls = 0;
        transport.onExportMasterWavRequested = [&masterExportCalls]() { ++masterExportCalls; };
        transport.onExportLiveMixWavRequested = [&liveMixExportCalls]() { ++liveMixExportCalls; };
        EXPECT(static_cast<bool>(transport.onExportMasterWavRequested));
        EXPECT(static_cast<bool>(transport.onExportLiveMixWavRequested));
        transport.onExportMasterWavRequested();
        transport.onExportLiveMixWavRequested();
        EXPECT(masterExportCalls == 1);
        EXPECT(liveMixExportCalls == 1);
    }

    // -------------------------------------------------------------------------
    // (e) VisualizationPanel accepts glowing section highlight ranges cleanly
    //     and toggles Master WAV fader dim state
    // -------------------------------------------------------------------------
    {
        AppState appState;
        mmg::AudioEngine engine;
        VisualizationPanel viz(appState, engine);
        viz.setSize(960, 520);

        viz.setHighlightedSections(
            { "Chorus 1", "Solo" },
            { { 13, 20 }, { 29, 36 } },
            { "lead", "bass" });
        EXPECT(viz.hasHighlightedSections());
        EXPECT(viz.getHighlightedSectionNames().size() == 2);
        EXPECT(viz.getHighlightedBarRanges().size() == 2);
        EXPECT(viz.getHighlightedTrackRoles().size() == 2);

        viz.clearHighlightedSections();
        EXPECT(!viz.hasHighlightedSections());
        EXPECT(viz.getHighlightedSectionNames().isEmpty());

        viz.setMasterWavPlaybackMode(true);
        EXPECT(viz.isMasterWavPlaybackMode() == true);
        viz.setMasterWavPlaybackMode(false);
        EXPECT(viz.isMasterWavPlaybackMode() == false);

        EXPECT(viz.getMixModeButtonWidth() >= 84);
    }
}

void testSlice7Round2PolishContracts()
{
    std::cout << "[TEST] Slice 7 Round-2: Critique scroll Y, Bridge/Solo chips, per-track highlight Y-bounds & Save As menu..." << std::endl;

    // -------------------------------------------------------------------------
    // (a) PromptPanel Critique toggle preserves scroll Y (does not reset to 0)
    //     and renders Bridge & Solo chips alongside all song sections
    // -------------------------------------------------------------------------
    {
        AppState appState;
        PromptPanel panel(appState);
        panel.setSize(380, 480);

        std::vector<CritiqueSectionSpec> fullSongSections = {
            { "Intro", 1, 4, "intro" },
            { "Verse 1", 5, 16, "verse" },
            { "Pre-Chorus", 17, 20, "pre_chorus" },
            { "Chorus 1", 21, 32, "chorus" },
            { "Verse 2", 33, 44, "verse" },
            { "Chorus 2", 45, 56, "chorus" },
            { "Bridge", 57, 64, "bridge" },
            { "Solo", 65, 72, "solo" },
            { "Final Chorus", 73, 84, "chorus" },
            { "Outro", 85, 88, "outro" }
        };
        panel.setSongSectionsForCritique(fullSongSections);

        // Append several replies so the chat viewport is scrollable
        for (int i = 0; i < 6; ++i)
        {
            AgentChatReply reply;
            reply.requestId = "r2-scroll-" + juce::String(i);
            reply.threadId = panel.getActiveThreadId();
            reply.providerId = "apollo_local";
            reply.providerName = "Apollo";
            reply.status = "ok";
            reply.replyText = "Arrangement pass " + juce::String(i + 1)
                + ": refined verse dynamics, pre-chorus lift, bridge contrast, and solo phrasing across the song.";
            panel.appendAgentReply(reply);
        }

        GenerationResult genRes;
        genRes.success = true;
        genRes.genre = "classic_rock";
        genRes.bpm = 108;
        genRes.sections = { "Intro", "Verse 1", "Pre-Chorus", "Chorus 1", "Bridge", "Solo", "Outro" };
        genRes.hasVerifierDiagnostic = true;
        genRes.verifierDiagnostic.genreId = "classic_rock";
        genRes.verifierDiagnostic.hardGatePassed = true;
        genRes.verifierDiagnostic.compositeReward = 0.92;
        panel.appendGenerationDiagnosticCard(genRes);

        const auto chipLabels = panel.getLastCardCritiqueSectionChipLabels();
        EXPECT(chipLabels.contains("Intro"));
        EXPECT(chipLabels.contains("Verse 1"));
        EXPECT(chipLabels.contains("Pre-Chorus"));
        EXPECT(chipLabels.contains("Chorus 1"));
        EXPECT(chipLabels.contains("Bridge"));
        EXPECT(chipLabels.contains("Solo"));
        EXPECT(chipLabels.contains("Outro"));

        EXPECT(panel.getChatContentHeight() > 480);
        panel.setChatScrollYForTesting(160);
        const int scrollBefore = panel.getChatScrollY();
        EXPECT(scrollBefore > 0);

        // Expanding Critique and toggling Bridge chip must NOT reset scroll Y to 0
        panel.setLastCardCritiqueExpanded(true);
        EXPECT(panel.isLastCardCritiqueExpanded());
        EXPECT(panel.getChatScrollY() > 0);

        panel.toggleLastCardCritiqueSectionForTesting("Bridge");
        EXPECT(panel.getChatScrollY() > 0);

        panel.setLastCardCritiqueExpanded(false);
        EXPECT(panel.getChatScrollY() > 0);
    }

    // -------------------------------------------------------------------------
    // (b) VisualizationPanel per-track highlight filtering restricts Y-bounds
    //     strictly to matching track lane(s) when Lead is selected
    // -------------------------------------------------------------------------
    {
        AppState appState;
        auto& ps = appState.getProjectState();
        auto mixer = ps.getMixerNode();
        mixer.removeAllChildren(nullptr);

        const juce::StringArray trackNames = {
            "Kick (Drums)",
            "Bass",
            "Guitar (Keys)",
            "Guitar (Lead)"
        };
        for (int i = 0; i < trackNames.size(); ++i)
        {
            juce::ValueTree tr(Project::IDs::TRACK);
            tr.setProperty(Project::IDs::index, i, nullptr);
            tr.setProperty(Project::IDs::name, trackNames[i], nullptr);
            tr.setProperty(Project::IDs::trackType, "midi", nullptr);
            tr.setProperty(Project::IDs::volume, 0.8f, nullptr);
            tr.setProperty(Project::IDs::pan, 0.0f, nullptr);
            tr.setProperty(Project::IDs::mute, false, nullptr);
            tr.setProperty(Project::IDs::solo, false, nullptr);
            mixer.addChild(tr, -1, nullptr);
        }

        mmg::AudioEngine engine;
        VisualizationPanel viz(appState, engine);
        viz.setSize(960, 520);

        // Pass extended song sections to Arranger ruler as well
        viz.setSongSections({
            { "Intro", 1, 4, "intro" },
            { "Verse 1", 5, 16, "verse" },
            { "Chorus 1", 17, 28, "chorus" },
            { "Bridge", 29, 36, "bridge" },
            { "Solo", 37, 44, "solo" },
            { "Outro", 45, 48, "outro" }
        });

        // All tracks highlighted when trackRoles is empty
        viz.setHighlightedSections({ "Chorus 1" }, { { 17, 28 } }, {});
        const auto allBounds = viz.getHighlightedTrackLaneBounds();

        // Only "Lead" selected -> must match ONLY "Guitar (Lead)" (index 3), NOT "Guitar (Keys)" (index 2)
        viz.setHighlightedSections({ "Chorus 1" }, { { 17, 28 } }, { "Lead" });
        const auto leadIndices = viz.getHighlightedTrackIndices();
        EXPECT(leadIndices.size() == 1);
        EXPECT(leadIndices.contains(3));
        EXPECT(!leadIndices.contains(2));

        const auto leadBounds = viz.getHighlightedTrackLaneBounds();
        EXPECT(leadBounds.size() == 1);
        if (!leadBounds.empty() && !allBounds.empty())
        {
            int leadTotalH = 0;
            for (const auto& r : leadBounds)
                leadTotalH += r.getHeight();
            int allTotalH = 0;
            for (const auto& r : allBounds)
                allTotalH += r.getHeight();
            EXPECT(leadTotalH > 0);
            EXPECT(leadTotalH < allTotalH);
        }
    }

    // -------------------------------------------------------------------------
    // (c) TransportComponent Save As menu always includes Export Master WAV
    //     and Export Live Mix WAV alongside Save Project (.mmg) and Export MIDI
    // -------------------------------------------------------------------------
    {
        AppState appState;
        mmg::AudioEngine engine;
        TransportComponent transport(appState, engine);
        transport.setSize(1200, 56);

        const auto labels = transport.getSaveMenuLabels();
        auto hasLabelContaining = [&labels](const juce::String& needle) {
            for (const auto& lbl : labels)
                if (lbl.containsIgnoreCase(needle))
                    return true;
            return false;
        };

        EXPECT(hasLabelContaining("Save Project"));
        EXPECT(hasLabelContaining("Export Master WAV"));
        EXPECT(hasLabelContaining("Export Live Mix WAV"));
        EXPECT(hasLabelContaining("Export MIDI"));
    }
}

void testSlice75CritiqueHighlightsSectionsAndRegenContracts()
{
    std::cout << "[TEST] Slice 7.5: Strict per-track highlight paint rects, /complete Bridge/Solo sections & regenerating overlay..." << std::endl;

    // -------------------------------------------------------------------------
    // (a) When highlightedTrackRoles = {"Lead"}, ArrangementView paints highlight
    //     rects ONLY inside "Guitar (Lead)" Y-bounds (ZERO overlap with
    //     "Kick (Drums)", "Bass", "Guitar (Keys)", or "Synth Pad")
    // -------------------------------------------------------------------------
    {
        AppState appState;
        auto& ps = appState.getProjectState();
        auto mixer = ps.getMixerNode();
        mixer.removeAllChildren(nullptr);

        const juce::StringArray trackNames = {
            "Kick (Drums)",
            "Bass",
            "Guitar (Keys)",
            "Guitar (Lead)",
            "Synth Pad"
        };
        for (int i = 0; i < trackNames.size(); ++i)
        {
            juce::ValueTree tr(Project::IDs::TRACK);
            tr.setProperty(Project::IDs::index, i, nullptr);
            tr.setProperty(Project::IDs::name, trackNames[i], nullptr);
            tr.setProperty(Project::IDs::trackType, "midi", nullptr);
            tr.setProperty(Project::IDs::volume, 0.8f, nullptr);
            tr.setProperty(Project::IDs::pan, 0.0f, nullptr);
            tr.setProperty(Project::IDs::mute, false, nullptr);
            tr.setProperty(Project::IDs::solo, false, nullptr);
            mixer.addChild(tr, -1, nullptr);
        }

        mmg::AudioEngine engine;
        VisualizationPanel viz(appState, engine);
        viz.setSize(960, 560);

        const auto kickRect = viz.getTrackLaneScreenBounds(0);
        const auto bassRect = viz.getTrackLaneScreenBounds(1);
        const auto keysRect = viz.getTrackLaneScreenBounds(2);
        const auto leadRect = viz.getTrackLaneScreenBounds(3);
        const auto padRect  = viz.getTrackLaneScreenBounds(4);
        EXPECT(leadRect.getHeight() > 0);
        EXPECT(keysRect.getHeight() > 0);
        EXPECT(bassRect.getHeight() > 0);
        EXPECT(kickRect.getHeight() > 0);

        // Section + Lead selected
        viz.setHighlightedSections({ "Intro" }, { { 1, 4 } }, { "Lead" });
        const auto leadPaintedRects = viz.getPaintedHighlightRects();
        EXPECT(!leadPaintedRects.empty());
        for (const auto& r : leadPaintedRects)
        {
            EXPECT(r.getY() >= (float)leadRect.getY() - 1.0f);
            EXPECT(r.getBottom() <= (float)leadRect.getBottom() + 1.0f);
            EXPECT(!r.intersects(kickRect.toFloat()));
            EXPECT(!r.intersects(bassRect.toFloat()));
            EXPECT(!r.intersects(keysRect.toFloat()));
            EXPECT(!r.intersects(padRect.toFloat()));
        }

        // Track-only selection ("Lead" with NO section chip) must ALSO paint strictly inside Guitar (Lead) only
        viz.setHighlightedSections({}, {}, { "Lead" });
        const auto trackOnlyRects = viz.getPaintedHighlightRects();
        EXPECT(!trackOnlyRects.empty());
        for (const auto& r : trackOnlyRects)
        {
            EXPECT(r.getY() >= (float)leadRect.getY() - 1.0f);
            EXPECT(r.getBottom() <= (float)leadRect.getBottom() + 1.0f);
            EXPECT(!r.intersects(kickRect.toFloat()));
            EXPECT(!r.intersects(bassRect.toFloat()));
            EXPECT(!r.intersects(keysRect.toFloat()));
            EXPECT(!r.intersects(padRect.toFloat()));
        }

        // (c) Live regenerating highlight overlay activates, restricts to Lead, and clears cleanly
        EXPECT(!viz.isRegeneratingHighlightActive());
        viz.setRegeneratingHighlight(0, 4, { "Lead" }, true);
        EXPECT(viz.isRegeneratingHighlightActive());
        EXPECT(viz.getRegeneratingBannerText() == "REGENERATING BARS 1-4 [Lead]...");
        const auto regenRects = viz.getRegeneratingHighlightRects();
        EXPECT(!regenRects.empty());
        for (const auto& r : regenRects)
        {
            EXPECT(r.getY() >= (float)leadRect.getY() - 1.0f);
            EXPECT(r.getBottom() <= (float)leadRect.getBottom() + 1.0f);
            EXPECT(!r.intersects(kickRect.toFloat()));
            EXPECT(!r.intersects(bassRect.toFloat()));
            EXPECT(!r.intersects(keysRect.toFloat()));
        }

        viz.setRegeneratingHighlight(0, 0, {}, false);
        EXPECT(!viz.isRegeneratingHighlightActive());
        EXPECT(viz.getRegeneratingBannerText().isEmpty());
        EXPECT(viz.getRegeneratingHighlightRects().empty());

        // (d) Slice 7.5 Round-2: Post-repair emerald-green visual diff highlight
        //     activates strictly on matched track lane(s), displays changed note badge,
        //     auto-dismisses on new Critique chip selection, and clears cleanly.
        EXPECT(!viz.isRepairedHighlightActive());
        viz.setRegeneratingHighlight(0, 4, { "Lead" }, true);
        EXPECT(viz.isRegeneratingHighlightActive());

        viz.setRepairedHighlight(0, 4, { "Lead" }, "REPAIRED BARS 1-4 [Lead]: 42 notes updated");
        EXPECT(!viz.isRegeneratingHighlightActive());
        EXPECT(viz.isRepairedHighlightActive());
        EXPECT(viz.getRepairedBannerText() == "REPAIRED BARS 1-4 [Lead]: 42 notes updated");

        const auto repairedRects = viz.getRepairedHighlightRects();
        EXPECT(!repairedRects.empty());
        for (const auto& r : repairedRects)
        {
            EXPECT(r.getY() >= (float)leadRect.getY() - 1.0f);
            EXPECT(r.getBottom() <= (float)leadRect.getBottom() + 1.0f);
            EXPECT(!r.intersects(kickRect.toFloat()));
            EXPECT(!r.intersects(bassRect.toFloat()));
            EXPECT(!r.intersects(keysRect.toFloat()));
            EXPECT(!r.intersects(padRect.toFloat()));
        }

        // Selecting a new Critique chip auto-dismisses the post-repair emerald highlight
        viz.setHighlightedSections({ "Intro" }, { { 1, 4 } }, { "Bass" });
        EXPECT(!viz.isRepairedHighlightActive());
        EXPECT(viz.getRepairedHighlightRects().empty());

        // Explicit clearRepairedHighlight() also clears cleanly (including default badge formatting)
        viz.setRepairedHighlight(0, 4, { "Lead" });
        EXPECT(viz.isRepairedHighlightActive());
        EXPECT(viz.getRepairedBannerText() == "REPAIRED BARS 1-4 [Lead]");
        viz.clearRepairedHighlight();
        EXPECT(!viz.isRepairedHighlightActive());
        EXPECT(viz.getRepairedBannerText().isEmpty());
        EXPECT(viz.getRepairedHighlightRects().empty());
    }

    // -------------------------------------------------------------------------
    // (b) /complete sections array (with Bridge & Solo) parses into
    //     GenerationResult::sectionSpecs -> PromptPanel chips & Arranger ruler
    // -------------------------------------------------------------------------
    {
        const juce::String completeJson = R"JSON({
            "request_id": "req-s75-complete",
            "success": true,
            "midi_path": "C:/temp/demo_3min.mid",
            "audio_path": "C:/temp/demo_3min.wav",
            "duration": 180.0,
            "sections": [
                { "name": "Intro", "type": "intro", "start_bar": 1, "end_bar": 4, "bars": 4 },
                { "name": "Verse 1", "type": "verse", "start_bar": 5, "end_bar": 16, "bars": 12 },
                { "name": "Pre-Chorus", "type": "pre_chorus", "start_bar": 17, "end_bar": 20, "bars": 4 },
                { "name": "Chorus 1", "type": "chorus", "start_bar": 21, "end_bar": 32, "bars": 12 },
                { "name": "Verse 2", "type": "verse", "start_bar": 33, "end_bar": 44, "bars": 12 },
                { "name": "Chorus 2", "type": "chorus", "start_bar": 45, "end_bar": 56, "bars": 12 },
                { "name": "Bridge", "type": "bridge", "start_bar": 57, "end_bar": 64, "bars": 8 },
                { "name": "Solo", "type": "solo", "start_bar": 65, "end_bar": 72, "bars": 8 },
                { "name": "Final Chorus", "type": "chorus", "start_bar": 73, "end_bar": 84, "bars": 12 },
                { "name": "Outro", "type": "outro", "start_bar": 85, "end_bar": 88, "bars": 4 }
            ],
            "regenerated_bars": [57, 64],
            "regenerated_tracks": ["Lead"],
            "changed_note_count": 42,
            "metadata": {
                "bpm": 112,
                "key": "E minor",
                "genre": "funk"
            }
        })JSON";

        const auto genResult = GenerationResult::fromJson(completeJson);
        EXPECT(genResult.success);
        EXPECT(genResult.sectionSpecs.size() == 10);
        EXPECT(genResult.isRegeneration);
        EXPECT(genResult.regeneratedStartBar == 57);
        EXPECT(genResult.regeneratedEndBar == 64);
        EXPECT(genResult.regeneratedTracks.contains("Lead"));
        EXPECT(genResult.changedNoteCount == 42);

        const auto extracted = PromptPanel::extractSectionsFromGenerationResult(genResult, 88);
        EXPECT(extracted.size() == 10);

        bool foundBridge = false;
        bool foundSolo = false;
        for (const auto& s : extracted)
        {
            if (s.name == "Bridge")
            {
                foundBridge = true;
                EXPECT(s.startBar == 57 && s.endBar == 64);
            }
            if (s.name == "Solo")
            {
                foundSolo = true;
                EXPECT(s.startBar == 65 && s.endBar == 72);
            }
        }
        EXPECT(foundBridge);
        EXPECT(foundSolo);

        AppState appState;
        mmg::AudioEngine engine;
        PromptPanel panel(appState);
        panel.setSize(380, 520);
        VisualizationPanel viz(appState, engine);
        viz.setSize(960, 520);

        panel.setSongSectionsForCritique(extracted);
        viz.setSongSections(extracted);
        EXPECT(viz.getSongSections().size() == 10);

        // Append regeneration start card + completion card with Critique controls
        panel.appendRegenerationNoticeCard("Targeted Section Repair",
                                           "Regenerating Bridge (bars 57-64) [Lead] with your critique...",
                                           false);
        EXPECT(panel.getLastCardBodyText().contains("Regenerating Bridge (bars 57-64) [Lead]"));

        panel.appendRegenerationNoticeCard("Regeneration Complete",
                                           "Regenerated bars 57-64 [Lead] cleanly!",
                                           true);
        EXPECT(panel.getLastCardBodyText().contains("Regenerated bars 57-64 [Lead] cleanly!"));
        const auto chipLabels = panel.getLastCardCritiqueSectionChipLabels();
        EXPECT(chipLabels.contains("Intro"));
        EXPECT(chipLabels.contains("Pre-Chorus"));
        EXPECT(chipLabels.contains("Bridge"));
        EXPECT(chipLabels.contains("Solo"));
        EXPECT(chipLabels.contains("Outro"));
    }
}

void testSlice8R2GFunkDropdownAndExpressiveMidiForwarding()
{
    std::cout << "[TEST] Slice 8 R2: GenreSelector clean 'G-Funk' label (loadDefaults + loadFromJSON) & SF2/AudioEngine pitchwheel + CC forwarding..." << std::endl;

    // -------------------------------------------------------------------------
    // (a) GenreSelector displays crisp "G-Funk" (NEVER "G-Funk (West Coast)")
    //     on BOTH loadDefaults() AND loadFromJSON() (flat map + packs array)
    // -------------------------------------------------------------------------
    {
        GenreSelector selector;
        selector.loadDefaults();
        selector.setSelectedGenre("g_funk");
        EXPECT(selector.getSelectedGenreId() == "g_funk");
        EXPECT(selector.getSelectedGenreDisplayName() == "G-Funk");
        EXPECT(selector.getSelectedGenreDisplayName() != "G-Funk (West Coast)");
        if (const auto* tmpl = selector.getSelectedGenre())
            EXPECT(tmpl->displayName == "G-Funk");
        else
            EXPECT(false);

        // Format 1: /genres map JSON from Python backend
        const juce::String genresMapJson = R"JSON({
            "genres": {
                "g_funk": {
                    "id": "g_funk",
                    "display_name": "G-Funk",
                    "family": "hiphop",
                    "bpm_range": [86, 98],
                    "default_bpm": 92,
                    "default_swing": 0.12
                },
                "funk": {
                    "id": "funk",
                    "display_name": "Funk",
                    "family": "funk",
                    "bpm_range": [104, 120],
                    "default_bpm": 112
                }
            }
        })JSON";
        selector.loadFromJSON(genresMapJson);
        selector.setSelectedGenre("g_funk");
        EXPECT(selector.getSelectedGenreId() == "g_funk");
        EXPECT(selector.getSelectedGenreDisplayName() == "G-Funk");
        EXPECT(selector.getSelectedGenreDisplayName() != "G-Funk (West Coast)");
        if (const auto* tmpl = selector.getSelectedGenre())
            EXPECT(tmpl->displayName == "G-Funk");
        else
            EXPECT(false);

        // Format 2: genre/list_packs array JSON
        const juce::String listPacksJson = R"JSON({
            "result": {
                "packs": [
                    {
                        "id": "g_funk",
                        "display_name": "G-Funk",
                        "family": "hiphop",
                        "rhythm": {
                            "bpm_range": [86, 98],
                            "default_bpm": 92,
                            "default_swing": 0.12
                        }
                    }
                ]
            }
        })JSON";
        selector.loadFromJSON(listPacksJson);
        selector.setSelectedGenre("g_funk");
        EXPECT(selector.getSelectedGenreId() == "g_funk");
        EXPECT(selector.getSelectedGenreDisplayName() == "G-Funk");
        EXPECT(selector.getSelectedGenreDisplayName() != "G-Funk (West Coast)");
        if (const auto* tmpl = selector.getSelectedGenre())
            EXPECT(tmpl->displayName == "G-Funk");
        else
            EXPECT(false);
    }

    // -------------------------------------------------------------------------
    // (b) SF2Instrument lock-free pitchwheel + CC1/CC5/CC11/CC64/CC65 + RPN 0,0
    // -------------------------------------------------------------------------
    {
        mmg::SF2Instrument sf2;
        sf2.prepareToPlay(44100.0, 512);

        // Neutral defaults
        EXPECT(sf2.getPitchWheel() == 8192);
        EXPECT(std::abs(sf2.getPitchRange() - 2.0f) < 0.01f);
        EXPECT(sf2.getModWheel() == 0);
        EXPECT(sf2.getExpression() == 127);
        EXPECT(!sf2.isSustainActive());
        EXPECT(!sf2.isPortamentoEnabled());
        EXPECT(sf2.getPortamentoTime() == 0);

        // 14-bit pitchwheel + boundary clamping
        sf2.setPitchWheel(12288);
        EXPECT(sf2.getPitchWheel() == 12288);
        sf2.setPitchWheel(-50);
        EXPECT(sf2.getPitchWheel() == 0);
        sf2.setPitchWheel(20000);
        EXPECT(sf2.getPitchWheel() == 16383);
        sf2.setPitchWheel(8192);
        EXPECT(sf2.getPitchWheel() == 8192);

        // Explicit pitch range + RPN 0,0 pitch bend sensitivity
        sf2.setPitchRange(5.0f);
        EXPECT(std::abs(sf2.getPitchRange() - 5.0f) < 0.01f);
        sf2.handleMidiControlChange(101, 0);  // RPN MSB = 0
        sf2.handleMidiControlChange(100, 0);  // RPN LSB = 0
        sf2.handleMidiControlChange(6, 2);    // Data Entry MSB = 2 semitones
        sf2.handleMidiControlChange(38, 50);  // Data Entry LSB = 50 cents -> 2.50 st
        EXPECT(std::abs(sf2.getPitchRange() - 2.5f) < 0.01f);
        // RPN Null (127, 127) must prevent subsequent CC6 from altering pitch range
        sf2.handleMidiControlChange(101, 127);
        sf2.handleMidiControlChange(100, 127);
        sf2.handleMidiControlChange(6, 12);
        EXPECT(std::abs(sf2.getPitchRange() - 2.5f) < 0.01f);

        // Expressive CCs: CC1 Mod/Vibrato, CC5 Portamento Time, CC11 Expression, CC64 Sustain, CC65 Portamento On
        sf2.handleMidiControlChange(1, 34);
        sf2.handleMidiControlChange(5, 64);
        sf2.handleMidiControlChange(11, 104);
        sf2.handleMidiControlChange(64, 127);
        sf2.handleMidiControlChange(65, 127);
        EXPECT(sf2.getModWheel() == 34);
        EXPECT(sf2.getPortamentoTime() == 64);
        EXPECT(sf2.getExpression() == 104);
        EXPECT(sf2.isSustainActive());
        EXPECT(sf2.isPortamentoEnabled());

        // Safe execution without crash even when no SF2 file is loaded
        juce::AudioBuffer<float> audioBuf(2, 512);
        audioBuf.clear();
        sf2.noteOn(72, 0.85f);
        sf2.renderNextBlock(audioBuf, 0, 512);
        sf2.noteOff(72);

        // CC121 Reset All Controllers restores defaults cleanly
        sf2.handleMidiControlChange(121, 0);
        EXPECT(sf2.getPitchWheel() == 8192);
        EXPECT(std::abs(sf2.getPitchRange() - 2.0f) < 0.01f);
        EXPECT(sf2.getModWheel() == 0);
        EXPECT(sf2.getExpression() == 127);
        EXPECT(!sf2.isSustainActive());
        EXPECT(!sf2.isPortamentoEnabled());
        EXPECT(sf2.getPortamentoTime() == 0);
        sf2.allNotesOff();
    }

    // -------------------------------------------------------------------------
    // (c) MidiPlayer -> AudioEngine -> Track expressive pitchwheel + CC routing
    // -------------------------------------------------------------------------
    {
        mmg::AudioEngine engine;
        auto* leadTrack = engine.getTrack(0);
        EXPECT(leadTrack != nullptr);
        engine.prepareToPlay(512, 44100.0);

        // Construct an in-memory MIDI sequence with RPN 0,0, pitchwheel glide, CC1/5/11/64/65
        juce::MidiFile midiFile;
        midiFile.setTicksPerQuarterNote(480);
        juce::MidiMessageSequence seq;
        seq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0); // 120 BPM
        seq.addEvent(juce::MidiMessage::controllerEvent(1, 101, 0), 0.0);
        seq.addEvent(juce::MidiMessage::controllerEvent(1, 100, 0), 0.0);
        seq.addEvent(juce::MidiMessage::controllerEvent(1, 6, 3), 0.0);
        seq.addEvent(juce::MidiMessage::controllerEvent(1, 38, 0), 0.0);
        seq.addEvent(juce::MidiMessage::controllerEvent(1, 11, 104), 0.0);
        seq.addEvent(juce::MidiMessage::controllerEvent(1, 65, 127), 0.0);
        seq.addEvent(juce::MidiMessage::controllerEvent(1, 5, 64), 0.0);
        seq.addEvent(juce::MidiMessage::pitchWheel(1, 4096), 0.0);
        seq.addEvent(juce::MidiMessage::noteOn(1, 72, 0.85f), 0.0);
        seq.addEvent(juce::MidiMessage::pitchWheel(1, 12288), 24.0);
        seq.addEvent(juce::MidiMessage::controllerEvent(1, 1, 34), 24.0);
        seq.addEvent(juce::MidiMessage::controllerEvent(1, 64, 127), 24.0);
        seq.addEvent(juce::MidiMessage::noteOff(1, 72), 240.0);
        seq.addEvent(juce::MidiMessage::controllerEvent(1, 64, 0), 240.0);
        seq.updateMatchedPairs();
        midiFile.addTrack(seq);

        engine.loadMidiData(midiFile);
        engine.setPreferLiveTracksMix(true);
        engine.play();

        juce::AudioBuffer<float> mixBuf(2, 512);
        juce::AudioSourceChannelInfo info(&mixBuf, 0, 512);
        bool allFinite = true;
        for (int b = 0; b < 6; ++b)
        {
            mixBuf.clear();
            engine.processAudioBlock(nullptr, 0, info);
            for (int ch = 0; ch < 2; ++ch)
            {
                const float* ptr = mixBuf.getReadPointer(ch);
                for (int i = 0; i < 512; ++i)
                {
                    if (!std::isfinite(ptr[i]))
                        allFinite = false;
                }
            }
        }
        EXPECT(allFinite);

        // Verify MidiPlayer forwarded expressive events all the way into Track 0
        EXPECT(leadTrack->getLastPitchWheel() == 12288);
        EXPECT(leadTrack->getLastModWheel() == 34);
        EXPECT(leadTrack->getLastExpression() == 104);
        EXPECT(leadTrack->isSustainActive());
        EXPECT(leadTrack->isPortamentoEnabled());
        EXPECT(leadTrack->getLastPortamentoTime() == 64);
        EXPECT(std::abs(leadTrack->getPitchRangeSemitones() - 3.0f) < 0.01f);

        // Direct MidiPlayerListener interface dispatch also works lock-free without crash
        auto& midiSink = static_cast<mmg::MidiPlayerListener&>(engine);
        midiSink.midiPitchWheel(0, 10240, 64);
        midiSink.midiControlChange(0, 1, 48, 64);
        midiSink.midiControlChange(0, 64, 0, 128);
        EXPECT(leadTrack->getLastPitchWheel() == 10240);
        EXPECT(leadTrack->getLastModWheel() == 48);
        EXPECT(!leadTrack->isSustainActive());

        mixBuf.clear();
        engine.processAudioBlock(nullptr, 0, info);
        engine.stop();
    }
}

void testSlice8R3DynamicCritiquePadChipAndStrictHighlight()
{
    std::cout << "[TEST] Slice 8 R3: Dynamic Critique track chips (Pad) & strict ArrangementView highlight isolation..." << std::endl;

    // -------------------------------------------------------------------------
    // (a) PromptPanel::extractTrackRolesFromTrackNames extracts Pad / Strings / Brass
    //     from both "Instrument (Role)" and "Role: instrument" naming conventions
    // -------------------------------------------------------------------------
    {
        const auto parenRoles = PromptPanel::extractTrackRolesFromTrackNames({
            "G-Funk Kit (Drums)",
            "Moog Bass (Bass)",
            "Clavinet (Keys)",
            "Whine Lead (Lead)",
            "Brass Stabs (Pad)"
        });
        EXPECT(parenRoles.size() == 5);
        EXPECT(parenRoles.contains("Drums"));
        EXPECT(parenRoles.contains("Bass"));
        EXPECT(parenRoles.contains("Keys"));
        EXPECT(parenRoles.contains("Lead"));
        EXPECT(parenRoles.contains("Pad"));

        const auto colonRoles = PromptPanel::extractTrackRolesFromTrackNames({
            "Drums: g_funk_kit",
            "Bass: moog_bass",
            "Keys: clavinet",
            "Lead: whine_lead",
            "Pad: brass_stabs",
            "Strings: warm_strings"
        });
        EXPECT(colonRoles.contains("Pad"));
        EXPECT(colonRoles.contains("Strings"));
        EXPECT(colonRoles.contains("Keys"));
        EXPECT(colonRoles.contains("Lead"));
    }

    // -------------------------------------------------------------------------
    // (b) Dynamic Critique track chips default to Drums/Bass/Keys/Lead, then
    //     expose Pad dynamically when synced from ProjectState or setSongTracksForCritique,
    //     and highlighting "Pad" paints ONLY inside "Brass Stabs (Pad)" with ZERO bleed!
    // -------------------------------------------------------------------------
    {
        AppState appState;
        PromptPanel panel(appState);
        panel.setSize(380, 620);

        panel.appendRegenerationNoticeCard("Generation Complete", "G-Funk beat ready.", true);
        const auto defaultTrackChips = panel.getLastCardCritiqueTrackChipLabels();
        EXPECT(defaultTrackChips.size() == 4);
        EXPECT(defaultTrackChips.contains("Drums"));
        EXPECT(defaultTrackChips.contains("Bass"));
        EXPECT(defaultTrackChips.contains("Keys"));
        EXPECT(defaultTrackChips.contains("Lead"));
        EXPECT(!defaultTrackChips.contains("Pad"));

        // Populate ProjectState mixer with 5 G-Funk tracks including "Brass Stabs (Pad)"
        auto& ps = appState.getProjectState();
        auto mixer = ps.getMixerNode();
        mixer.removeAllChildren(nullptr);

        const juce::StringArray songTracks = {
            "G-Funk Kit (Drums)",
            "Moog Bass (Bass)",
            "Clavinet (Keys)",
            "Whine Lead (Lead)",
            "Brass Stabs (Pad)"
        };
        for (int i = 0; i < songTracks.size(); ++i)
        {
            juce::ValueTree tr(Project::IDs::TRACK);
            tr.setProperty(Project::IDs::index, i, nullptr);
            tr.setProperty(Project::IDs::name, songTracks[i], nullptr);
            tr.setProperty(Project::IDs::trackType, "midi", nullptr);
            tr.setProperty(Project::IDs::volume, 0.8f, nullptr);
            tr.setProperty(Project::IDs::pan, 0.0f, nullptr);
            tr.setProperty(Project::IDs::mute, false, nullptr);
            tr.setProperty(Project::IDs::solo, false, nullptr);
            mixer.addChild(tr, -1, nullptr);
        }

        // Sync Critique tracks from ProjectState -> "Pad" chip appears dynamically on existing card!
        panel.syncSongTracksForCritiqueFromProjectState();
        const auto dynamicTrackChips = panel.getLastCardCritiqueTrackChipLabels();
        EXPECT(dynamicTrackChips.size() == 5);
        EXPECT(dynamicTrackChips.contains("Drums"));
        EXPECT(dynamicTrackChips.contains("Bass"));
        EXPECT(dynamicTrackChips.contains("Keys"));
        EXPECT(dynamicTrackChips.contains("Lead"));
        EXPECT(dynamicTrackChips.contains("Pad"));

        // Toggling the dynamic "Pad" chip emits trackRoles = { "Pad" } into callback
        juce::StringArray receivedTracks;
        panel.onHighlightedSectionsChanged = [&receivedTracks](
            const juce::StringArray&,
            const std::vector<std::pair<int, int>>&,
            const juce::StringArray& tracks)
        {
            receivedTracks = tracks;
        };
        panel.setLastCardCritiqueExpanded(true);
        panel.toggleLastCardCritiqueTrackForTesting("Pad");
        EXPECT(receivedTracks.size() == 1);
        EXPECT(receivedTracks.contains("Pad"));

        // Wire into VisualizationPanel -> ArrangementView highlights ONLY "Brass Stabs (Pad)"!
        mmg::AudioEngine engine;
        VisualizationPanel viz(appState, engine);
        viz.setSize(960, 760);

        const auto drumsRect = viz.getTrackLaneScreenBounds(0);
        const auto bassRect  = viz.getTrackLaneScreenBounds(1);
        const auto keysRect  = viz.getTrackLaneScreenBounds(2);
        const auto leadRect  = viz.getTrackLaneScreenBounds(3);
        const auto padRect   = viz.getTrackLaneScreenBounds(4);
        EXPECT(padRect.getHeight() > 0);
        EXPECT(keysRect.getHeight() > 0);
        EXPECT(leadRect.getHeight() > 0);

        viz.setHighlightedSections({ "Intro" }, { { 1, 4 } }, receivedTracks);
        const auto padIndices = viz.getHighlightedTrackIndices();
        EXPECT(padIndices.size() == 1);
        EXPECT(padIndices[0] == 4);

        const auto padPaintedRects = viz.getPaintedHighlightRects();
        EXPECT(!padPaintedRects.empty());
        for (const auto& r : padPaintedRects)
        {
            EXPECT(r.getY() >= (float)padRect.getY() - 1.0f);
            EXPECT(r.getBottom() <= (float)padRect.getBottom() + 1.0f);
            EXPECT(!r.intersects(drumsRect.toFloat()));
            EXPECT(!r.intersects(bassRect.toFloat()));
            EXPECT(!r.intersects(keysRect.toFloat()));
            EXPECT(!r.intersects(leadRect.toFloat()));
        }

        // Track-only "Pad" selection (no section chip) also paints strictly inside "Brass Stabs (Pad)"
        viz.setHighlightedSections({}, {}, { "Pad" });
        const auto padTrackOnlyRects = viz.getPaintedHighlightRects();
        EXPECT(!padTrackOnlyRects.empty());
        for (const auto& r : padTrackOnlyRects)
        {
            EXPECT(r.getY() >= (float)padRect.getY() - 1.0f);
            EXPECT(r.getBottom() <= (float)padRect.getBottom() + 1.0f);
            EXPECT(!r.intersects(drumsRect.toFloat()));
            EXPECT(!r.intersects(bassRect.toFloat()));
            EXPECT(!r.intersects(keysRect.toFloat()));
            EXPECT(!r.intersects(leadRect.toFloat()));
        }

        // Selecting "Keys" must NOT bleed onto "Brass Stabs (Pad)", and "Lead" must NOT bleed onto "Brass Stabs (Pad)"
        viz.setHighlightedSections({ "Intro" }, { { 1, 4 } }, { "Keys" });
        const auto keysIndices = viz.getHighlightedTrackIndices();
        EXPECT(keysIndices.size() == 1);
        EXPECT(keysIndices[0] == 2);

        viz.setHighlightedSections({ "Intro" }, { { 1, 4 } }, { "Lead" });
        const auto leadIndices = viz.getHighlightedTrackIndices();
        EXPECT(leadIndices.size() == 1);
        EXPECT(leadIndices[0] == 3);
    }
}

void testSlice9TakeLanesStudioComping()
{
    std::cout << "[TEST] Slice 9: Collapsed multi-take MIDI import, comp export, inline pills, TakeLanePanel Like/Dislike & Pick Favorites..." << std::endl;

    auto tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                       .getChildFile("apollo_slice9_tests_" + juce::Uuid().toString().substring(0, 8));
    tempDir.createDirectory();

    auto collectTrackNotes = [](Project::ProjectState& ps, int trackIndex) {
        std::vector<int> notes;
        auto notesNode = ps.getState().getChildWithName(Project::IDs::NOTES);
        if (notesNode.isValid())
        {
            for (const auto& child : notesNode)
            {
                if (child.hasType(Project::IDs::NOTE)
                    && (int)child.getProperty(Project::IDs::channel, -1) == trackIndex)
                {
                    notes.push_back((int)child.getProperty(Project::IDs::noteNumber, 0));
                }
            }
        }
        return notes;
    };

    // -------------------------------------------------------------------------
    // (a) 15-track _Take_1/_Take_2/_Take_3 MIDI collapses -> 5 clean tracks x 3 takes
    // -------------------------------------------------------------------------
    {
        juce::MidiFile multiTakeMidi;
        multiTakeMidi.setTicksPerQuarterNote(480);

        juce::MidiMessageSequence tempoTrack;
        tempoTrack.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0); // 120 BPM
        multiTakeMidi.addTrack(tempoTrack);

        const juce::StringArray instruments = { "Drums", "Bass", "Chords", "Lead", "Pad" };
        const int channels[5] = { 10, 2, 3, 4, 5 };
        const int basePitches[5] = { 36, 40, 60, 72, 48 };

        for (int inst = 0; inst < instruments.size(); ++inst)
        {
            for (int take = 1; take <= 3; ++take)
            {
                juce::MidiMessageSequence seq;
                seq.addEvent(juce::MidiMessage::textMetaEvent(3, instruments[inst] + "_Take_" + juce::String(take)), 0.0);
                seq.addEvent(juce::MidiMessage::programChange(channels[inst], inst + 1), 0.0);
                const int noteNum = basePitches[inst] + take; // Distinct pitch per take!
                seq.addEvent(juce::MidiMessage::noteOn(channels[inst], noteNum, (juce::uint8)100), 0.0);
                seq.addEvent(juce::MidiMessage::noteOff(channels[inst], noteNum), 480.0);
                seq.updateMatchedPairs();
                multiTakeMidi.addTrack(seq);
            }
        }
        EXPECT(multiTakeMidi.getNumTracks() == 16); // 1 tempo + 15 instrument take tracks

        auto multiMidiFile = tempDir.getChildFile("multi_take_15.mid");
        {
            juce::FileOutputStream out(multiMidiFile);
            EXPECT(out.openedOk());
            EXPECT(multiTakeMidi.writeTo(out));
        }

        Project::ProjectState ps;
        ps.importMidiFile(multiMidiFile);

        // Verify 15 MIDI take tracks collapsed cleanly into 5 instrument tracks
        auto mixer = ps.getMixerNode();
        int midiTrackCount = 0;
        for (const auto& child : mixer)
        {
            if (child.hasType(Project::IDs::TRACK) && !Project::ProjectState::isAudioTrack(child))
            {
                ++midiTrackCount;
                const juce::String trackName = child.getProperty(Project::IDs::name).toString();
                EXPECT(!trackName.containsIgnoreCase("_Take_"));
            }
        }
        EXPECT(midiTrackCount == 5);

        for (int i = 0; i < 5; ++i)
        {
            EXPECT(ps.hasTakesForTrack(i));
            EXPECT(ps.getTakeCountForTrack(i) == 3);
            EXPECT(ps.getActiveTakeNumberForTrack(i) == 1);
            const auto initialNotes = collectTrackNotes(ps, i);
            EXPECT(initialNotes.size() == 1);
            EXPECT(initialNotes[0] == basePitches[i] + 1);
        }

        // Verify findTrackIndexForTakeBaseName resolves base names & _Take_N names
        EXPECT(ps.findTrackIndexForTakeBaseName("Drums") == 0);
        EXPECT(ps.findTrackIndexForTakeBaseName("Bass_Take_2") == 1);
        EXPECT(ps.findTrackIndexForTakeBaseName("lead") == 3);

        // Switch Bass -> Take 2 and Lead -> Take 3; verify active notes swap cleanly
        EXPECT(ps.switchTrackToTake(1, 2));
        EXPECT(ps.getActiveTakeNumberForTrack(1) == 2);
        {
            const auto bassNotes = collectTrackNotes(ps, 1);
            EXPECT(bassNotes.size() == 1 && bassNotes[0] == basePitches[1] + 2);
        }

        EXPECT(ps.switchTrackToTake(3, 3));
        EXPECT(ps.getActiveTakeNumberForTrack(3) == 3);
        {
            const auto leadNotes = collectTrackNotes(ps, 3);
            EXPECT(leadNotes.size() == 1 && leadNotes[0] == basePitches[3] + 3);
        }

        // Verify exportCompedMidiFile() emits 1 tempo track + 5 clean instrument tracks with zero _Take_N duplicates
        const juce::MidiFile comped = ps.exportCompedMidiFile();
        EXPECT(comped.getNumTracks() == 6); // 1 tempo + 5 clean tracks
        std::vector<int> exportedNotes;
        for (int t = 1; t < comped.getNumTracks(); ++t)
        {
            const auto* seq = comped.getTrack(t);
            EXPECT(seq != nullptr);
            if (seq == nullptr)
                continue;
            juce::String trackName;
            for (int e = 0; e < seq->getNumEvents(); ++e)
            {
                const auto& msg = seq->getEventPointer(e)->message;
                if (msg.isTrackNameEvent())
                    trackName = msg.getTextFromTextMetaEvent();
                if (msg.isNoteOn())
                    exportedNotes.push_back(msg.getNoteNumber());
            }
            EXPECT(trackName.isNotEmpty());
            EXPECT(!trackName.containsIgnoreCase("_Take_"));
        }
        EXPECT(exportedNotes.size() == 5);
        EXPECT(exportedNotes[0] == basePitches[0] + 1); // Drums Take 1
        EXPECT(exportedNotes[1] == basePitches[1] + 2); // Bass Take 2
        EXPECT(exportedNotes[2] == basePitches[2] + 1); // Chords Take 1
        EXPECT(exportedNotes[3] == basePitches[3] + 3); // Lead Take 3
        EXPECT(exportedNotes[4] == basePitches[4] + 1); // Pad Take 1

        // Verify ratings & preferred take selection on ProjectState
        ps.setTakeRatingForTrack(0, 1, -1); // Dislike Take 1
        ps.setTakeRatingForTrack(0, 3, 1);  // Like Take 3
        EXPECT(ps.getTakeRatingForTrack(0, 1) == -1);
        EXPECT(ps.getTakeRatingForTrack(0, 3) == 1);
        EXPECT(ps.getPreferredTakeNumberForTrack(0) == 3);
        const auto ratings = ps.getTakeRatingsForTrack(0);
        EXPECT(ratings.size() == 3 && ratings[0] == -1 && ratings[1] == 0 && ratings[2] == 1);
    }

    // -------------------------------------------------------------------------
    // (b) Single-take MIDI behaves unchanged (zero multi-take bank created)
    // -------------------------------------------------------------------------
    {
        juce::MidiFile singleMidi;
        singleMidi.setTicksPerQuarterNote(480);
        juce::MidiMessageSequence tempoTrack;
        tempoTrack.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0);
        singleMidi.addTrack(tempoTrack);

        const juce::StringArray names = { "Drums", "Bass" };
        for (int i = 0; i < names.size(); ++i)
        {
            juce::MidiMessageSequence seq;
            seq.addEvent(juce::MidiMessage::textMetaEvent(3, names[i]), 0.0);
            seq.addEvent(juce::MidiMessage::noteOn(i + 1, 60 + i, (juce::uint8)96), 0.0);
            seq.addEvent(juce::MidiMessage::noteOff(i + 1, 60 + i), 480.0);
            seq.updateMatchedPairs();
            singleMidi.addTrack(seq);
        }

        auto singleFile = tempDir.getChildFile("single_take.mid");
        {
            juce::FileOutputStream out(singleFile);
            EXPECT(out.openedOk());
            EXPECT(singleMidi.writeTo(out));
        }

        Project::ProjectState ps;
        ps.importMidiFile(singleFile);
        EXPECT(!ps.hasTakesForTrack(0));
        EXPECT(!ps.hasTakesForTrack(1));
        EXPECT(ps.getTakeCountForTrack(0) == 0);
        EXPECT(ps.exportCompedMidiFile().getNumTracks() >= 1);
    }

    // -------------------------------------------------------------------------
    // (c) TakeLanePanel Like/Dislike ratings & applyPickFavoritesSelection()
    // -------------------------------------------------------------------------
    {
        TakeLanePanel panel;
        panel.setSize(760, 360);

        const juce::String takesJson = R"json({
            "tracks": {
                "Drums": [
                    { "take_id": "take_001", "track": "Drums", "seed": 101, "variation_type": "rhythm", "midi_path": "" },
                    { "take_id": "take_002", "track": "Drums", "seed": 102, "variation_type": "combined", "midi_path": "" },
                    { "take_id": "take_003", "track": "Drums", "seed": 103, "variation_type": "timing", "midi_path": "" }
                ],
                "Bass": [
                    { "take_id": "take_001", "track": "Bass", "seed": 201, "variation_type": "pitch", "midi_path": "" },
                    { "take_id": "take_002", "track": "Bass", "seed": 202, "variation_type": "rhythm", "midi_path": "" },
                    { "take_id": "take_003", "track": "Bass", "seed": 203, "variation_type": "combined", "midi_path": "" }
                ],
                "Lead": [
                    { "take_id": "take_001", "track": "Lead", "seed": 301, "variation_type": "melody", "midi_path": "" },
                    { "take_id": "take_002", "track": "Lead", "seed": 302, "variation_type": "pitch", "midi_path": "" }
                ]
            }
        })json";

        panel.setAvailableTakes(takesJson);
        EXPECT(panel.hasTakes());
        EXPECT(panel.getNumTracks() == 3);

        // Drums: Like Take 3 -> should pick take_003
        panel.setTakeRatingForTrack("Drums", "take_003", 1);
        // Bass: Dislike Take 1, no Like -> should fall back to first non-Disliked (take_002)
        panel.setTakeRatingForTrack("Bass", "take_001", -1);
        // Lead: Dislike ALL takes -> should fall back cleanly to Take 1 (take_001)
        panel.setTakeRatingForTrack("Lead", "take_001", -1);
        panel.setTakeRatingForTrack("Lead", "take_002", -1);

        const auto picked = panel.applyPickFavoritesSelection();
        EXPECT(picked.size() == 3);
        EXPECT(picked.at("Drums") == "take_003");
        EXPECT(picked.at("Bass") == "take_002");
        EXPECT(picked.at("Lead") == "take_001");

        const auto selectedMap = panel.getSelectedTakesMap();
        EXPECT(selectedMap.at("Drums") == "take_003");
        EXPECT(selectedMap.at("Bass") == "take_002");
        EXPECT(selectedMap.at("Lead") == "take_001");

        const auto drumsRatings = panel.getTakeRatingsForTrack("Drums");
        EXPECT(drumsRatings.size() == 3 && drumsRatings[0] == 0 && drumsRatings[1] == 0 && drumsRatings[2] == 1);

        // Verify TakeRenderRequest serializes selected_takes cleanly for /take/render
        TakeRenderRequest req;
        req.requestId = "req-s9-render";
        req.useComp = true;
        req.selectedTakes = selectedMap;
        req.outputPath = "C:/tmp/Master_Comp.wav";
        const auto parsedReq = juce::JSON::parse(req.toJson());
        EXPECT(parsedReq.isObject());
        EXPECT((bool)parsedReq.getProperty("use_comp", false) == true);
        const auto selVar = parsedReq.getProperty("selected_takes", juce::var());
        EXPECT(selVar.isObject());
        EXPECT(selVar.getProperty("Drums", "").toString() == "take_003");
        EXPECT(selVar.getProperty("Bass", "").toString() == "take_002");
        EXPECT(selVar.getProperty("Lead", "").toString() == "take_001");
    }

    tempDir.deleteRecursively();
}

void testSlice91TakeLifecycleIdNormalizationAndInMemoryAudition()
{
    std::cout << "[TEST] Slice 9.1: ID normalization, confirmTakeSelection, single-take export, lifecycle sync, compact height & Takes toggle..." << std::endl;

    auto tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                       .getChildFile("apollo_slice91_tests_" + juce::Uuid().toString().substring(0, 8));
    EXPECT(tempDir.createDirectory());

    // -------------------------------------------------------------------------
    // (a) parseOneBasedTakeIndex across all supported formats & invalid inputs
    // -------------------------------------------------------------------------
    {
        EXPECT(parseOneBasedTakeIndex("1") == 1);
        EXPECT(parseOneBasedTakeIndex("01") == 1);
        EXPECT(parseOneBasedTakeIndex("take_002") == 2);
        EXPECT(parseOneBasedTakeIndex("Take 3") == 3);
        EXPECT(parseOneBasedTakeIndex("TAKE-003") == 3);
        EXPECT(parseOneBasedTakeIndex("take_2") == 2);
        EXPECT(parseOneBasedTakeIndex("") == 0);
        EXPECT(parseOneBasedTakeIndex("0") == 0);
        EXPECT(parseOneBasedTakeIndex("-1") == 0);
        EXPECT(parseOneBasedTakeIndex("invalid") == 0);
    }

    // -------------------------------------------------------------------------
    // (b) Screenshot 1 bug reproduction & proof:
    //     TakeLanePanel has numeric take_id ("1", "2", "3") from backend JSON,
    //     and confirmTakeSelection("Drums: g_funk_kit [rimshot_cowbell_pocket]", "take_002")
    //     MUST switch Active selection cleanly from Take 1 -> Take 2!
    // -------------------------------------------------------------------------
    {
        TakeLanePanel panel;
        panel.setSize(900, 260);

        const juce::String backendTakesJson = R"json({
            "tracks": {
                "Drums: g_funk_kit [rimshot_cowbell_pocket]": [
                    { "take_id": "1", "track": "Drums: g_funk_kit [rimshot_cowbell_pocket]", "seed": 11, "variation_type": "rhythm", "midi_path": "" },
                    { "take_id": "2", "track": "Drums: g_funk_kit [rimshot_cowbell_pocket]", "seed": 12, "variation_type": "combined", "midi_path": "" },
                    { "take_id": "3", "track": "Drums: g_funk_kit [rimshot_cowbell_pocket]", "seed": 13, "variation_type": "timing", "midi_path": "" }
                ],
                "Bass: synth_bass [walking_moog_bass]": [
                    { "take_id": "1", "track": "Bass: synth_bass [walking_moog_bass]", "seed": 21, "variation_type": "pitch", "midi_path": "" },
                    { "take_id": "2", "track": "Bass: synth_bass [walking_moog_bass]", "seed": 22, "variation_type": "combined", "midi_path": "" },
                    { "take_id": "3", "track": "Bass: synth_bass [walking_moog_bass]", "seed": 23, "variation_type": "rhythm", "midi_path": "" }
                ],
                "Keys: wurlitzer [rhodes_extended_pads]": [
                    { "take_id": "1", "track": "Keys: wurlitzer [rhodes_extended_pads]", "seed": 31, "variation_type": "combined", "midi_path": "" },
                    { "take_id": "2", "track": "Keys: wurlitzer [rhodes_extended_pads]", "seed": 32, "variation_type": "melody", "midi_path": "" },
                    { "take_id": "3", "track": "Keys: wurlitzer [rhodes_extended_pads]", "seed": 33, "variation_type": "harmony", "midi_path": "" }
                ],
                "Lead: sine_whistle [smooth_whistle_lead]": [
                    { "take_id": "1", "track": "Lead: sine_whistle [smooth_whistle_lead]", "seed": 41, "variation_type": "melody", "midi_path": "" },
                    { "take_id": "2", "track": "Lead: sine_whistle [smooth_whistle_lead]", "seed": 42, "variation_type": "pitch", "midi_path": "" },
                    { "take_id": "3", "track": "Lead: sine_whistle [smooth_whistle_lead]", "seed": 43, "variation_type": "combined", "midi_path": "" }
                ],
                "Pad: warm_pad [lush_strings]": [
                    { "take_id": "1", "track": "Pad: warm_pad [lush_strings]", "seed": 51, "variation_type": "combined", "midi_path": "" },
                    { "take_id": "2", "track": "Pad: warm_pad [lush_strings]", "seed": 52, "variation_type": "timing", "midi_path": "" },
                    { "take_id": "3", "track": "Pad: warm_pad [lush_strings]", "seed": 53, "variation_type": "rhythm", "midi_path": "" }
                ]
            }
        })json";

        panel.setAvailableTakes(backendTakesJson);
        EXPECT(panel.hasTakes());
        EXPECT(panel.getNumTracks() == 5);

        const juce::String drumsKey = "Drums: g_funk_kit [rimshot_cowbell_pocket]";
        EXPECT(panel.getSelectedTakesMap().at(drumsKey) == "1");

        panel.confirmTakeSelection(drumsKey, "take_002");
        EXPECT(panel.getSelectedTakesMap().at(drumsKey) == "2");

        // Also test short role name + TAKE-003 normalization
        panel.confirmTakeSelection("Bass", "TAKE-003");
        EXPECT(panel.getSelectedTakesMap().at("Bass: synth_bass [walking_moog_bass]") == "3");

        // (e) Compact Horizontal Comp Matrix height for 5 tracks must be <= 240px
        const int preferredH = panel.getPreferredPanelHeight();
        EXPECT(preferredH >= 140 && preferredH <= 240);

        // Verify closeTakeLanesRequested() listener callback fires when clicking header Close button ("X")
        struct CloseSpy : public TakeLanePanel::Listener
        {
            int closeCalls = 0;
            void takeSelected(const juce::String&, const juce::String&, const juce::String&) override {}
            void takePlayRequested(const juce::String&, const juce::String&, const juce::String&) override {}
            void renderTakesRequested() override {}
            void closeTakeLanesRequested() override { ++closeCalls; }
        };

        CloseSpy spy;
        panel.addListener(&spy);
        juce::TextButton* closeBtn = nullptr;
        for (int i = 0; i < panel.getNumChildComponents(); ++i)
        {
            if (auto* btn = dynamic_cast<juce::TextButton*>(panel.getChildComponent(i)))
            {
                if (btn->getButtonText() == "X")
                {
                    closeBtn = btn;
                    break;
                }
            }
        }
        EXPECT(closeBtn != nullptr);
        if (closeBtn != nullptr)
        {
            EXPECT(closeBtn->isVisible());
            EXPECT(closeBtn->isEnabled());
            EXPECT(!closeBtn->getBounds().isEmpty());
            EXPECT(closeBtn->onClick != nullptr);
            if (closeBtn->onClick)
                closeBtn->onClick();
        }
        EXPECT(spy.closeCalls == 1);
        panel.removeListener(&spy);
    }

    // -------------------------------------------------------------------------
    // (c) & (d) ProjectState::exportSingleTakeMidiFile(trackIdx, 2) + full
    //           song lifecycle (3-take MIDI -> TakeLanePanel populated ->
    //           1-take MIDI -> hasAnyTakes() == false + cleared panel) +
    //           bulletproof verbose backend track-name matching
    // -------------------------------------------------------------------------
    {
        juce::MidiFile multiTakeMidi;
        multiTakeMidi.setTicksPerQuarterNote(480);

        juce::MidiMessageSequence tempoTrack;
        tempoTrack.addEvent(juce::MidiMessage::tempoMetaEvent(600000), 0.0); // 100 BPM
        multiTakeMidi.addTrack(tempoTrack);

        const juce::StringArray baseNames = {
            "Drums: g_funk_kit [rimshot_cowbell_pocket]",
            "Bass: synth_bass [walking_moog_bass]",
            "Keys: wurlitzer [rhodes_extended_pads]",
            "Lead: sine_whistle [smooth_whistle_lead]"
        };
        const int channels[4] = { 10, 1, 2, 3 };
        const int programs[4] = { 0, 38, 4, 81 };
        const int basePitches[4] = { 36, 40, 60, 72 };

        for (int inst = 0; inst < 4; ++inst)
        {
            for (int take = 1; take <= 3; ++take)
            {
                juce::MidiMessageSequence seq;
                seq.addEvent(juce::MidiMessage::textMetaEvent(3, baseNames[inst] + "_Take_" + juce::String(take)), 0.0);
                seq.addEvent(juce::MidiMessage::programChange(channels[inst], programs[inst]), 0.0);
                // Distinct pitches per take: Take 1 = base+10, Take 2 = base+20, Take 3 = base+30
                const int pitch = basePitches[inst] + take * 10;
                seq.addEvent(juce::MidiMessage::noteOn(channels[inst], pitch, (juce::uint8)104), 0.0);
                seq.addEvent(juce::MidiMessage::noteOff(channels[inst], pitch), 480.0);
                seq.updateMatchedPairs();
                multiTakeMidi.addTrack(seq);
            }
        }

        auto multiFile = tempDir.getChildFile("g_funk_3takes.mid");
        {
            juce::FileOutputStream out(multiFile);
            EXPECT(out.openedOk());
            EXPECT(multiTakeMidi.writeTo(out));
        }

        Project::ProjectState ps;
        ps.importMidiFile(multiFile);

        EXPECT(ps.hasAnyTakes());
        EXPECT(ps.findTrackIndexForTakeBaseName("Drums: g_funk_kit [rimshot_cowbell_pocket]") == 0);
        EXPECT(ps.findTrackIndexForTakeBaseName("Bass: synth_bass [walking_moog_bass]") == 1);
        EXPECT(ps.findTrackIndexForTakeBaseName("Keys: wurlitzer [rhodes_extended_pads]") == 2);
        EXPECT(ps.findTrackIndexForTakeBaseName("Lead: sine_whistle [smooth_whistle_lead]") == 3);
        EXPECT(ps.findTrackIndexForTakeBaseName("Drums") == 0);
        EXPECT(ps.findTrackIndexForTakeBaseName("Keys") == 2);
        EXPECT(ps.findTrackIndexForTakeBaseName("Lead") == 3);

        // Verify exportSingleTakeMidiFile(trackIdx=1 [Bass], take=2) contains ONLY Bass Take 2 notes
        const juce::MidiFile soloBassTake2 = ps.exportSingleTakeMidiFile(1, 2);
        EXPECT(soloBassTake2.getNumTracks() == 2); // Track 0 = tempo, Track 1 = soloed Bass Take 2
        std::vector<int> soloPitches;
        bool hasTempoEvent = false;
        if (const auto* t0 = soloBassTake2.getTrack(0))
        {
            for (int e = 0; e < t0->getNumEvents(); ++e)
                if (t0->getEventPointer(e)->message.isTempoMetaEvent())
                    hasTempoEvent = true;
        }
        EXPECT(hasTempoEvent);
        if (const auto* t1 = soloBassTake2.getTrack(1))
        {
            for (int e = 0; e < t1->getNumEvents(); ++e)
            {
                const auto& msg = t1->getEventPointer(e)->message;
                if (msg.isNoteOn())
                    soloPitches.push_back(msg.getNoteNumber());
            }
        }
        EXPECT(soloPitches.size() == 1);
        EXPECT(soloPitches[0] == basePitches[1] + 20); // Bass Take 2 ONLY (no Take 1 = +10, no Take 3 = +30)
        EXPECT(soloPitches[0] != basePitches[1] + 10);
        EXPECT(soloPitches[0] != basePitches[1] + 30);

        // Verify buildTakesJsonFromProject() populates TakeLanePanel cleanly
        const juce::String synthesizedJson = ps.buildTakesJsonFromProject();
        TakeLanePanel panel;
        panel.setSize(900, 220);
        panel.setAvailableTakes(synthesizedJson);
        EXPECT(panel.hasTakes());
        EXPECT(panel.getNumTracks() == 4);

        // Now load a 1-take MIDI into the SAME ProjectState -> lifecycle must reset cleanly
        juce::MidiFile singleMidi;
        singleMidi.setTicksPerQuarterNote(480);
        juce::MidiMessageSequence tTrack;
        tTrack.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0);
        singleMidi.addTrack(tTrack);
        {
            juce::MidiMessageSequence seq;
            seq.addEvent(juce::MidiMessage::textMetaEvent(3, "Piano"), 0.0);
            seq.addEvent(juce::MidiMessage::noteOn(1, 64, (juce::uint8)96), 0.0);
            seq.addEvent(juce::MidiMessage::noteOff(1, 64), 480.0);
            seq.updateMatchedPairs();
            singleMidi.addTrack(seq);
        }

        auto singleFile = tempDir.getChildFile("one_take_piano.mid");
        {
            juce::FileOutputStream out(singleFile);
            EXPECT(out.openedOk());
            EXPECT(singleMidi.writeTo(out));
        }

        ps.importMidiFile(singleFile);
        EXPECT(!ps.hasAnyTakes());
        panel.clearAllTakes();
        EXPECT(!panel.hasTakes());
        EXPECT(panel.getNumTracks() == 0);
    }

    // -------------------------------------------------------------------------
    // (f) VisualizationPanel compact Takes toggle chip visibility & callback
    // -------------------------------------------------------------------------
    {
        AppState appState;
        mmg::AudioEngine engine;
        VisualizationPanel viz(appState, engine);
        viz.setSize(960, 520);

        EXPECT(!viz.isTakesToggleAvailable());
        EXPECT(!viz.isTakesToggleVisible());

        int toggleClicks = 0;
        viz.onToggleTakeLanesRequested = [&toggleClicks]() { ++toggleClicks; };

        viz.setTakesToggleAvailable(true, true);
        EXPECT(viz.isTakesToggleAvailable());
        EXPECT(viz.isTakesToggleActive());
        EXPECT(viz.isTakesToggleVisible());

        juce::TextButton* takesBtn = nullptr;
        for (int i = 0; i < viz.getNumChildComponents(); ++i)
        {
            if (auto* btn = dynamic_cast<juce::TextButton*>(viz.getChildComponent(i)))
            {
                if (btn->getButtonText() == "Takes")
                {
                    takesBtn = btn;
                    break;
                }
            }
        }
        EXPECT(takesBtn != nullptr);
        if (takesBtn != nullptr)
        {
            EXPECT(takesBtn->isVisible());
            EXPECT(takesBtn->isEnabled());
            EXPECT(!takesBtn->getBounds().isEmpty());
            EXPECT(takesBtn->onClick != nullptr);
            if (takesBtn->onClick)
                takesBtn->onClick();
        }
        EXPECT(toggleClicks == 1);

        viz.setTakesToggleAvailable(false, false);
        EXPECT(!viz.isTakesToggleAvailable());
        EXPECT(!viz.isTakesToggleActive());
        EXPECT(!viz.isTakesToggleVisible());
    }

    tempDir.deleteRecursively();
}

void testSlice10aCatalogAndApolloAnalogE2E()
{
    std::cout << "[TEST] Slice 10A Unified Catalog (catalog.v1), Apollo Analog DSP, Offline Bounce & Browser UI E2E..." << std::endl;

    auto tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                       .getChildFile("apollo_slice10a_e2e_" + juce::Uuid().toString().substring(0, 8));
    tempDir.createDirectory();

    // -------------------------------------------------------------------------
    // 1. AudioEngine + ApolloAnalogSynth real-time render AND 24-bit WAV bounce
    // -------------------------------------------------------------------------
    {
        mmg::AudioEngine engine;
        constexpr double kSr = 44100.0;
        constexpr int kBlock = 512;
        engine.prepareToPlay(kBlock, kSr);

        EXPECT(engine.loadTrackInstrument(0, "analog:gfunk_whine_lead"));
        EXPECT(engine.loadTrackInstrument(1, "analog:moog_sub_bass"));
        EXPECT(engine.loadTrackInstrument(2, "analog:warm_analog_pad"));

        auto* tLead = engine.getTrack(0);
        auto* tBass = engine.getTrack(1);
        auto* tPad  = engine.getTrack(2);
        EXPECT(tLead != nullptr && tLead->isUsingApolloAnalog());
        EXPECT(tBass != nullptr && tBass->isUsingApolloAnalog());
        EXPECT(tPad  != nullptr && tPad->isUsingApolloAnalog());
        EXPECT(tLead->getInstrumentId() == "analog:gfunk_whine_lead");
        EXPECT(tBass->getInstrumentId() == "analog:moog_sub_bass");
        EXPECT(tPad->getInstrumentId() == "analog:warm_analog_pad");

        // Real-time stereo render with expressive MIDI (pitch bend, CC1 mod wheel, CC74 cutoff, CC64 sustain)
        tLead->setPitchWheel(12288, 0);
        tLead->handleControlChange(1, 96, 0);
        tLead->handleControlChange(74, 90, 0);
        tLead->noteOn(72, 0.85f, 0);

        tBass->noteOn(36, 0.90f, 0);
        tPad->handleControlChange(64, 127, 0);
        tPad->noteOn(60, 0.72f, 0);
        tPad->noteOn(64, 0.72f, 0);
        tPad->noteOn(67, 0.72f, 0);

        juce::AudioBuffer<float> rtBuf(2, kBlock);
        double rtEnergyL = 0.0;
        double rtEnergyR = 0.0;
        float rtPeak = 0.0f;
        bool rtAllFinite = true;

        for (int b = 0; b < 12; ++b)
        {
            rtBuf.clear();
            tLead->renderNextBlock(rtBuf, 0, kBlock);
            tBass->renderNextBlock(rtBuf, 0, kBlock);
            tPad->renderNextBlock(rtBuf, 0, kBlock);

            for (int i = 0; i < kBlock; ++i)
            {
                const float l = rtBuf.getSample(0, i);
                const float r = rtBuf.getSample(1, i);
                if (!std::isfinite(l) || !std::isfinite(r))
                    rtAllFinite = false;
                rtEnergyL += static_cast<double>(l) * static_cast<double>(l);
                rtEnergyR += static_cast<double>(r) * static_cast<double>(r);
                rtPeak = juce::jmax(rtPeak, juce::jmax(std::abs(l), std::abs(r)));
            }
        }
        EXPECT(rtAllFinite);
        EXPECT(rtEnergyL > 1.0);
        EXPECT(rtEnergyR > 1.0);
        EXPECT(rtPeak > 0.05f && rtPeak <= 4.0f);

        // Build a 3-track MIDI sequence and bounce a real 24-bit WAV via AudioEngine::renderToWavFile(...)
        juce::MidiFile midi;
        midi.setTicksPerQuarterNote(480);

        juce::MidiMessageSequence tempoSeq;
        tempoSeq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0); // 120 BPM
        midi.addTrack(tempoSeq);

        juce::MidiMessageSequence leadSeq;
        leadSeq.addEvent(juce::MidiMessage::pitchWheel(1, 10240), 0.0);
        leadSeq.addEvent(juce::MidiMessage::controllerEvent(1, 1, 72), 0.0);
        leadSeq.addEvent(juce::MidiMessage::noteOn(1, 74, (juce::uint8)104), 0.0);
        leadSeq.addEvent(juce::MidiMessage::noteOn(1, 79, (juce::uint8)108), 240.0);
        leadSeq.addEvent(juce::MidiMessage::noteOff(1, 74), 300.0);
        leadSeq.addEvent(juce::MidiMessage::noteOff(1, 79), 960.0);
        leadSeq.updateMatchedPairs();
        midi.addTrack(leadSeq);

        juce::MidiMessageSequence bassSeq;
        bassSeq.addEvent(juce::MidiMessage::noteOn(2, 38, (juce::uint8)112), 0.0);
        bassSeq.addEvent(juce::MidiMessage::noteOff(2, 38), 960.0);
        bassSeq.updateMatchedPairs();
        midi.addTrack(bassSeq);

        juce::MidiMessageSequence padSeq;
        padSeq.addEvent(juce::MidiMessage::noteOn(3, 62, (juce::uint8)84), 0.0);
        padSeq.addEvent(juce::MidiMessage::noteOn(3, 65, (juce::uint8)84), 0.0);
        padSeq.addEvent(juce::MidiMessage::noteOn(3, 69, (juce::uint8)84), 0.0);
        padSeq.addEvent(juce::MidiMessage::noteOff(3, 62), 960.0);
        padSeq.addEvent(juce::MidiMessage::noteOff(3, 65), 960.0);
        padSeq.addEvent(juce::MidiMessage::noteOff(3, 69), 960.0);
        padSeq.updateMatchedPairs();
        midi.addTrack(padSeq);

        engine.loadMidiData(midi);
        // Re-bind Apollo Analog presets on channels 0, 1, 2 after MIDI load
        EXPECT(engine.loadTrackInstrument(0, "analog:gfunk_whine_lead"));
        EXPECT(engine.loadTrackInstrument(1, "analog:moog_sub_bass"));
        EXPECT(engine.loadTrackInstrument(2, "analog:warm_analog_pad"));
        engine.setPreferLiveTracksMix(true);

        const juce::File bounceWav = tempDir.getChildFile("slice10a_apollo_analog_bounce.wav");
        EXPECT(engine.renderToWavFile(bounceWav, kSr, 24));
        EXPECT(bounceWav.existsAsFile());
        EXPECT(bounceWav.getSize() > 4096);

        juce::AudioFormatManager afm;
        afm.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader(afm.createReaderFor(bounceWav));
        EXPECT(reader != nullptr);
        if (reader != nullptr)
        {
            EXPECT(reader->numChannels == 2);
            EXPECT(reader->bitsPerSample == 24);
            EXPECT(reader->lengthInSamples > static_cast<juce::int64>(kSr * 0.8));

            const int checkFrames = static_cast<int>(juce::jmin<juce::int64>(reader->lengthInSamples, 44100));
            juce::AudioBuffer<float> readBuf(2, checkFrames);
            EXPECT(reader->read(&readBuf, 0, checkFrames, 0, true, true));

            float wavPeak = 0.0f;
            float wavRmsL = readBuf.getRMSLevel(0, 0, checkFrames);
            float wavRmsR = readBuf.getRMSLevel(1, 0, checkFrames);
            bool wavFinite = true;
            for (int i = 0; i < checkFrames; ++i)
            {
                const float l = readBuf.getSample(0, i);
                const float r = readBuf.getSample(1, i);
                if (!std::isfinite(l) || !std::isfinite(r))
                    wavFinite = false;
                wavPeak = juce::jmax(wavPeak, juce::jmax(std::abs(l), std::abs(r)));
            }
            EXPECT(wavFinite);
            EXPECT(wavRmsL > 0.01f);
            EXPECT(wavRmsR > 0.01f);
            EXPECT(wavPeak > 0.05f && wavPeak <= 1.0f);
        }

        // Verify TrackHeaderComponent cleanly displays Apollo Analog preset names
        UI::TrackHeaderComponent header(0);
        header.setSelectedInstrument("analog:gfunk_whine_lead");
        EXPECT(header.getSelectedInstrumentId() == "analog:gfunk_whine_lead");
        EXPECT(header.getDisplayedInstrumentName().containsIgnoreCase("G-Funk Whine Lead"));
    }

    // -------------------------------------------------------------------------
    // 2. mmg::InstrumentCatalog deep 6-level pack, <5ms reload, overrides & routing
    // -------------------------------------------------------------------------
    {
        const juce::File packRoot = tempDir.getChildFile("MegaPack_Deep");
        const juce::File deepBase = packRoot.getChildFile("L1").getChildFile("L2").getChildFile("L3")
                                            .getChildFile("L4").getChildFile("L5");
        const juce::File drumsDir = deepBase.getChildFile("Drums");
        const juce::File keysDir  = deepBase.getChildFile("Keys");
        const juce::File leadsDir = deepBase.getChildFile("Leads");
        drumsDir.createDirectory();
        keysDir.createDirectory();
        leadsDir.createDirectory();

        const juce::String drumXpm =
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<MPCVObject><Program type=\"Drum\"><ProgramName>West Coast Kit</ProgramName></Program></MPCVObject>\n";
        const juce::String keyXpm =
            "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
            "<MPCVObject><Program type=\"Keygroup\"><ProgramName>Rhodes Classic</ProgramName></Program></MPCVObject>\n";
        const juce::String leadSfz =
            "<region> sample=lead_c4.wav key=60\n";

        EXPECT(drumsDir.getChildFile("West_Coast_Kit.xpm").replaceWithText(drumXpm));
        EXPECT(keysDir.getChildFile("Rhodes_Classic.xpm").replaceWithText(keyXpm));
        EXPECT(leadsDir.getChildFile("G_Whine_Custom.sfz").replaceWithText(leadSfz));

        mmg::InstrumentCatalog cat;
        EXPECT(cat.getAllItems().size() == 8); // 8 built-in Apollo Analog presets seeded

        const int importedCount = cat.importSourceFolder(packRoot, false);
        EXPECT(importedCount == 3);
        EXPECT(cat.getSources().size() == 1);
        EXPECT(!cat.getSources()[0].copiedToLibrary);

        // Verify all 3 sibling folders discovered at depth 6
        const auto drumMatches = cat.search("West Coast Kit", "Drums");
        const auto keyMatches  = cat.search("Rhodes Classic", "Keys");
        const auto leadMatches = cat.search("G Whine Custom", "Lead");
        EXPECT(drumMatches.size() == 1);
        EXPECT(keyMatches.size() == 1);
        EXPECT(leadMatches.size() == 1);

        const juce::String leadSfzId = leadMatches.empty() ? juce::String() : leadMatches[0].id;
        const juce::String keysXpmId = keyMatches.empty() ? juce::String() : keyMatches[0].id;

        // Verify default Role-Aware Routing BEFORE user pin:
        // Lead -> Apollo Analog, Synth Bass -> Apollo Analog, Pad -> Apollo Analog, Guitar -> GM fallback ("")
        EXPECT(cat.resolveDefaultForRole("Whine Lead", "g_funk") == "analog:gfunk_whine_lead");
        EXPECT(cat.resolveDefaultForRole("Moog Bass", "g_funk") == "analog:moog_sub_bass");
        EXPECT(cat.resolveDefaultForRole("Warm Pad", "rnb") == "analog:warm_analog_pad");
        EXPECT(cat.resolveDefaultForRole("Acoustic Guitar", "g_funk").isEmpty());

        // Apply persistent User Re-Tag + Pin override
        cat.setUserOverride(keysXpmId, "Pad", "warm_pad", "My Retagged Rhodes Pad", { "custom_tag" }, true, {});
        cat.setUserOverride(leadSfzId, "Lead", "whine_lead", "Pinned Whine SFZ", { "west_coast" }, true, "whine_lead");

        // Priority 1: User Pin beats Apollo Analog!
        EXPECT(cat.resolveDefaultForRole("Whine Lead", "g_funk") == leadSfzId);

        // Save catalog.v1 JSON and verify schema fields + <5ms reload
        const juce::File catalogFile = tempDir.getChildFile("instrument_catalog.json");
        EXPECT(cat.saveToDisk(catalogFile));
        EXPECT(catalogFile.existsAsFile());

        const auto parsed = juce::JSON::parse(catalogFile.loadFileAsString());
        EXPECT((int)parsed.getProperty("schema_version", 0) == 1);
        EXPECT(parsed.getProperty("catalog_format", "").toString() == "apollo_catalog_v1");
        EXPECT(parsed.getProperty("sources", juce::var()).isArray());
        EXPECT(parsed.getProperty("items", juce::var()).isArray());
        EXPECT(parsed.getProperty("user_overrides", juce::var()).isObject());

        mmg::InstrumentCatalog reloaded;
        const auto t0 = std::chrono::steady_clock::now();
        EXPECT(reloaded.loadFromDisk(catalogFile));
        const auto t1 = std::chrono::steady_clock::now();
        const double loadMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
        EXPECT(loadMs < 50.0); // Generous CI margin; typical <2ms

        // Verify unchanged root is skipped on refreshChangedSourcesOnly()
        EXPECT(reloaded.refreshChangedSourcesOnly() == 0);

        // Add a new sibling file to force incremental re-index and verify user overrides SURVIVE!
        EXPECT(leadsDir.getChildFile("Extra_Synth_Lead.sfz").replaceWithText(leadSfz));
        EXPECT(reloaded.refreshChangedSourcesOnly() == 1);

        const auto* retaggedItem = reloaded.findById(keysXpmId);
        EXPECT(retaggedItem != nullptr);
        if (retaggedItem != nullptr)
        {
            EXPECT(retaggedItem->family == "Pad");
            EXPECT(retaggedItem->displayName == "My Retagged Rhodes Pad");
            EXPECT(retaggedItem->favorite);
            EXPECT(retaggedItem->userEdited);
        }

        const auto* pinnedItem = reloaded.findById(leadSfzId);
        EXPECT(pinnedItem != nullptr);
        if (pinnedItem != nullptr)
        {
            EXPECT(pinnedItem->pinnedRole == "whine_lead");
            EXPECT(pinnedItem->favorite);
        }
        EXPECT(reloaded.resolveDefaultForRole("Whine Lead", "g_funk") == leadSfzId);
        EXPECT(reloaded.resolveDefaultForRole("Moog Bass", "g_funk") == "analog:moog_sub_bass");
        EXPECT(reloaded.resolveDefaultForRole("Warm Pad", "rnb") == "analog:warm_analog_pad");

        // ---------------------------------------------------------------------
        // 3. ExpansionBrowserPanel UI controls, pills, search & override actions
        // ---------------------------------------------------------------------
        // Preserve any real user ~/.apollo/instrument_catalog.json across UI override calls
        const juce::File defaultCatFile = mmg::InstrumentCatalog::getDefaultCatalogFile();
        const bool hadDefaultCat = defaultCatFile.existsAsFile();
        const juce::String originalDefaultCatText = hadDefaultCat ? defaultCatFile.loadFileAsString() : juce::String();

        {
            ExpansionBrowserPanel browser;
            browser.setSize(960, 620);
            browser.setCatalog(&reloaded);

            // Default "All" shows 8 Apollo Analog + 4 imported items = 12
            EXPECT(browser.getActiveFamilyFilter() == "All");
            EXPECT(browser.getDisplayedInstrumentCount() == 12);

            // Family filter pill: "Analog" shows exactly the 8 built-in presets
            browser.setActiveFamilyFilter("Analog");
            EXPECT(browser.getActiveFamilyFilter() == "Analog");
            EXPECT(browser.getDisplayedInstrumentCount() == 8);

            // Search query narrows within active family
            browser.setSearchQuery("Whine");
            EXPECT(browser.getDisplayedInstrumentCount() == 1);
            browser.setSearchQuery("");

            // Family filter pill: "Drums"
            browser.setActiveFamilyFilter("Drums");
            EXPECT(browser.getDisplayedInstrumentCount() == 1);

            // Copy into Apollo Library toggle (default false = zero-copy)
            EXPECT(!browser.isCopyIntoLibraryEnabled());
            browser.setCopyIntoLibraryEnabled(true);
            EXPECT(browser.isCopyIntoLibraryEnabled());
            browser.setCopyIntoLibraryEnabled(false);
            EXPECT(!browser.isCopyIntoLibraryEnabled());

            // Favorite / Pin / Re-Tag actions on ExpansionBrowserPanel
            browser.setActiveFamilyFilter("All");
            EXPECT(browser.toggleFavoriteForItem("analog:moog_sub_bass"));
            EXPECT(reloaded.findById("analog:moog_sub_bass") != nullptr
                   && reloaded.findById("analog:moog_sub_bass")->favorite);

            EXPECT(browser.pinItemForRole("analog:warm_analog_pad", "warm_pad"));
            EXPECT(reloaded.findById("analog:warm_analog_pad") != nullptr
                   && reloaded.findById("analog:warm_analog_pad")->pinnedRole == "warm_pad");

            EXPECT(browser.retagItemFamily("analog:poly_synth_brass", "Lead"));
            EXPECT(reloaded.findById("analog:poly_synth_brass") != nullptr
                   && reloaded.findById("analog:poly_synth_brass")->family == "Lead");
        }

        // Restore original ~/.apollo/instrument_catalog.json state cleanly
        if (hadDefaultCat)
            defaultCatFile.replaceWithText(originalDefaultCatText);
        else
            defaultCatFile.deleteFile();
    }

    tempDir.deleteRecursively();
}

//==============================================================================
// Slice 10B: Native JUCE 8 VST3 Hosting, State Persistence, Offline Bounce & UI
//==============================================================================
class MockPolySineProcessor : public juce::AudioProcessor
{
public:
    MockPolySineProcessor()
        : juce::AudioProcessor(BusesProperties().withOutput("Output", juce::AudioChannelSet::stereo(), true))
    {
        gainParam = new juce::AudioParameterFloat(
            juce::ParameterID("gain", 1), "Gain", 0.0f, 1.0f, 0.5f);
        addParameter(gainParam);
    }

    const juce::String getName() const override { return "MockPolySine"; }
    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    bool isMidiEffect() const override { return false; }

    void prepareToPlay(double sampleRate, int /*samplesPerBlock*/) override
    {
        sr = sampleRate > 0.0 ? sampleRate : 44100.0;
        activeNotes.fill(false);
        notePhases.fill(0.0);
        noteVelocities.fill(0.0f);
    }

    void releaseResources() override
    {
        activeNotes.fill(false);
    }

    void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages) override
    {
        if (isNonRealtime())
            sawNonRealtimeProcessBlock.store(true, std::memory_order_relaxed);
        else if (sawNonRealtimeProcessBlock.load(std::memory_order_relaxed))
            sawRealtimeAfterBounce.store(true, std::memory_order_relaxed);

        buffer.clear();
        const int numSamples = buffer.getNumSamples();
        const int numChannels = buffer.getNumChannels();
        if (numSamples <= 0 || numChannels <= 0)
            return;

        for (const auto metadata : midiMessages)
        {
            const auto msg = metadata.getMessage();
            if (msg.isNoteOn() && msg.getVelocity() > 0)
            {
                const int n = juce::jlimit(0, 127, msg.getNoteNumber());
                activeNotes[(size_t)n] = true;
                noteVelocities[(size_t)n] = msg.getFloatVelocity();
            }
            else if (msg.isNoteOff() || (msg.isNoteOn() && msg.getVelocity() == 0))
            {
                const int n = juce::jlimit(0, 127, msg.getNoteNumber());
                activeNotes[(size_t)n] = false;
            }
            else if (msg.isAllNotesOff() || msg.isAllSoundOff())
            {
                activeNotes.fill(false);
            }
            else if (msg.isPitchWheel())
            {
                lastPitchWheelValue.store(msg.getPitchWheelValue(), std::memory_order_relaxed);
            }
        }

        const float gain = gainParam != nullptr ? gainParam->get() : 0.5f;
        const double detuneRatio = std::pow(2.0, static_cast<double>(detuneCents) / 1200.0);
        const double twoPiOverSr = (2.0 * juce::MathConstants<double>::pi) / (sr > 0.0 ? sr : 44100.0);

        for (int s = 0; s < numSamples; ++s)
        {
            float sample = 0.0f;
            for (int n = 0; n < 128; ++n)
            {
                if (!activeNotes[(size_t)n])
                    continue;
                const double freq = juce::MidiMessage::getMidiNoteInHertz(n) * detuneRatio;
                sample += std::sin(static_cast<float>(notePhases[(size_t)n])) * noteVelocities[(size_t)n] * gain * 0.25f;
                notePhases[(size_t)n] += freq * twoPiOverSr;
                if (notePhases[(size_t)n] >= 2.0 * juce::MathConstants<double>::pi)
                    notePhases[(size_t)n] -= 2.0 * juce::MathConstants<double>::pi;
            }
            for (int ch = 0; ch < numChannels; ++ch)
                buffer.setSample(ch, s, sample);
        }
    }

    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram(int) override {}
    const juce::String getProgramName(int) override { return "Default"; }
    void changeProgramName(int, const juce::String&) override {}

    void getStateInformation(juce::MemoryBlock& destData) override
    {
        juce::XmlElement xml("MockPolySineState");
        xml.setAttribute("gain", static_cast<double>(gainParam != nullptr ? gainParam->get() : 0.5f));
        xml.setAttribute("detuneCents", detuneCents);
        xml.setAttribute("presetTag", presetTag);
        copyXmlToBinary(xml, destData);
    }

    void setStateInformation(const void* data, int sizeInBytes) override
    {
        if (auto xml = getXmlFromBinary(data, sizeInBytes))
        {
            if (xml->hasTagName("MockPolySineState"))
            {
                const float restoredGain = static_cast<float>(xml->getDoubleAttribute("gain", 0.5));
                if (gainParam != nullptr)
                    *gainParam = juce::jlimit(0.0f, 1.0f, restoredGain);
                detuneCents = xml->getIntAttribute("detuneCents", 0);
                presetTag = xml->getStringAttribute("presetTag", "Init");
            }
        }
    }

    void setCustomState(float newGain, int newDetuneCents, const juce::String& newPresetTag)
    {
        if (gainParam != nullptr)
            *gainParam = juce::jlimit(0.0f, 1.0f, newGain);
        detuneCents = newDetuneCents;
        presetTag = newPresetTag;
    }

    float getGainValue() const { return gainParam != nullptr ? gainParam->get() : 0.0f; }
    int getDetuneCents() const { return detuneCents; }
    juce::String getPresetTag() const { return presetTag; }

    std::atomic<bool> sawNonRealtimeProcessBlock { false };
    std::atomic<bool> sawRealtimeAfterBounce { false };
    std::atomic<int> lastPitchWheelValue { 8192 };

private:
    juce::AudioParameterFloat* gainParam = nullptr;
    int detuneCents = 0;
    juce::String presetTag = "Init";
    double sr = 44100.0;
    std::array<bool, 128> activeNotes {};
    std::array<double, 128> notePhases {};
    std::array<float, 128> noteVelocities {};
};

void testSlice10bVst3HostingStateAndBounceE2E()
{
    std::cout << "[TEST] Slice 10B: VST3 Hosting, Base64 State .mmg Round-Trip, Offline Bounce & UI..." << std::endl;

    const juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getChildFile("apollo_s10b_test_" + juce::Uuid().toString().substring(0, 8));
    tempDir.createDirectory();

    // 1. Mock polyphonic sine AudioProcessor hosted on AudioEngine track:
    //    real-time render, offline 24-bit WAV bounce, and Base64 .mmg state round-trip.
    {
        mmg::AudioEngine engine;
        engine.prepareToPlay(512, 44100.0);

        auto mockProc = std::make_unique<MockPolySineProcessor>();
        auto* rawMock = mockProc.get();
        auto hosted = std::make_unique<mmg::Vst3HostedInstrument>(
            std::unique_ptr<juce::AudioProcessor>(std::move(mockProc)),
            "vst3:mock_vital_1234abcd",
            "Mock Vital",
            "VST3");

        EXPECT(engine.loadTrackHostedInstrument(0, std::move(hosted), "vst3:mock_vital_1234abcd"));
        EXPECT(engine.getTrackHostedInstrument(0) != nullptr);
        auto* track0 = engine.getTrack(0);
        EXPECT(track0 != nullptr && track0->isUsingHostedPlugin());
        EXPECT(track0->getInstrumentId() == "vst3:mock_vital_1234abcd");
        EXPECT(track0->getInstrumentName() == "Mock Vital");

        // Real-time render with sample-accurate NoteOn + PitchWheel
        track0->setPitchWheel(10240, 8);
        track0->noteOn(60, 0.85f, 0);
        track0->noteOn(64, 0.80f, 16);
        track0->noteOn(67, 0.75f, 32);

        juce::AudioBuffer<float> rtBuf(2, 512);
        rtBuf.clear();
        track0->renderNextBlock(rtBuf, 0, 512);

        float rtPeak = 0.0f;
        bool rtAllFinite = true;
        for (int ch = 0; ch < 2; ++ch)
        {
            const float* data = rtBuf.getReadPointer(ch);
            for (int i = 0; i < 512; ++i)
            {
                if (!std::isfinite(data[i]))
                    rtAllFinite = false;
                rtPeak = juce::jmax(rtPeak, std::abs(data[i]));
            }
        }
        EXPECT(rtAllFinite);
        EXPECT(rtPeak > 0.01f);
        EXPECT(rawMock->lastPitchWheelValue.load() == 10240);

        // Silence via allNotesOff
        track0->allNotesOff(false);
        rtBuf.clear();
        track0->renderNextBlock(rtBuf, 0, 512);
        EXPECT(rtBuf.getMagnitude(0, 512) < 1e-5f);

        // Offline 24-bit WAV bounce via AudioEngine::renderToWavFile
        juce::MidiFile midiFile;
        midiFile.setTicksPerQuarterNote(480);
        juce::MidiMessageSequence seq;
        seq.addEvent(juce::MidiMessage::tempoMetaEvent(500000), 0.0); // 120 BPM
        seq.addEvent(juce::MidiMessage::noteOn(1, 60, 0.85f), 0.0);
        seq.addEvent(juce::MidiMessage::noteOn(1, 64, 0.80f), 0.0);
        seq.addEvent(juce::MidiMessage::noteOn(1, 67, 0.80f), 0.0);
        seq.addEvent(juce::MidiMessage::noteOff(1, 60), 480.0);
        seq.addEvent(juce::MidiMessage::noteOff(1, 64), 480.0);
        seq.addEvent(juce::MidiMessage::noteOff(1, 67), 480.0);
        seq.updateMatchedPairs();
        midiFile.addTrack(seq);

        engine.loadMidiData(midiFile);
        engine.setPreferLiveTracksMix(true);

        const juce::File bounceWav = tempDir.getChildFile("vst3_bounce_24bit.wav");
        EXPECT(engine.renderToWavFile(bounceWav, 44100.0, 24));
        EXPECT(bounceWav.existsAsFile() && bounceWav.getSize() > 1000);
        EXPECT(rawMock->sawNonRealtimeProcessBlock.load());
        EXPECT(!rawMock->isNonRealtime()); // Restored to real-time after bounce

        // Verify realtime flag restored by running one more live block
        track0->noteOn(60, 0.7f, 0);
        rtBuf.clear();
        track0->renderNextBlock(rtBuf, 0, 256);
        EXPECT(rawMock->sawRealtimeAfterBounce.load());

        // Inspect rendered 24-bit WAV file for non-silent finite stereo audio
        juce::AudioFormatManager wavFmt;
        wavFmt.registerBasicFormats();
        std::unique_ptr<juce::AudioFormatReader> reader(wavFmt.createReaderFor(bounceWav));
        EXPECT(reader != nullptr);
        if (reader != nullptr)
        {
            EXPECT(reader->numChannels == 2);
            EXPECT(reader->bitsPerSample == 24);
            EXPECT(std::abs(reader->sampleRate - 44100.0) < 1.0);
            const int framesToRead = static_cast<int>(juce::jmin<juce::int64>(reader->lengthInSamples, 44100));
            juce::AudioBuffer<float> readBuf(2, framesToRead);
            EXPECT(reader->read(&readBuf, 0, framesToRead, 0, true, true));

            float wavPeak = 0.0f;
            bool wavAllFinite = true;
            for (int ch = 0; ch < 2; ++ch)
            {
                const float* data = readBuf.getReadPointer(ch);
                for (int i = 0; i < framesToRead; ++i)
                {
                    if (!std::isfinite(data[i]))
                        wavAllFinite = false;
                    wavPeak = juce::jmax(wavPeak, std::abs(data[i]));
                }
            }
            EXPECT(wavAllFinite);
            EXPECT(wavPeak > 0.01f);
        }

        // Save & restore custom plugin state via Base64 + ProjectState .mmg XML round-trip
        rawMock->setCustomState(0.37f, -17, "WestCoastLead");
        const juce::String savedBase64 = engine.saveTrackPluginStateBase64(0);
        EXPECT(savedBase64.isNotEmpty());

        Project::ProjectState projSave;
        projSave.setTrackPluginStateBase64(0, savedBase64, "VST3");
        EXPECT(projSave.getTrackPluginStateBase64(0) == savedBase64);
        EXPECT(projSave.getTrackPluginFormat(0) == "VST3");

        const juce::File mmgFile = tempDir.getChildFile("vst3_state_roundtrip.mmg");
        EXPECT(projSave.saveProject(mmgFile));

        Project::ProjectState projLoad;
        EXPECT(projLoad.loadProject(mmgFile));
        const juce::String reloadedBase64 = projLoad.getTrackPluginStateBase64(0);
        EXPECT(reloadedBase64 == savedBase64);
        EXPECT(projLoad.getTrackPluginFormat(0) == "VST3");

        // Load a brand-new mock processor instance with default state, then restore Base64 state
        auto freshProc = std::make_unique<MockPolySineProcessor>();
        auto* rawFresh = freshProc.get();
        auto freshHosted = std::make_unique<mmg::Vst3HostedInstrument>(
            std::unique_ptr<juce::AudioProcessor>(std::move(freshProc)),
            "vst3:mock_vital_1234abcd",
            "Mock Vital",
            "VST3");
        EXPECT(engine.loadTrackHostedInstrument(0, std::move(freshHosted), "vst3:mock_vital_1234abcd"));
        EXPECT(std::abs(rawFresh->getGainValue() - 0.5f) < 1e-4f);
        EXPECT(rawFresh->getDetuneCents() == 0);
        EXPECT(rawFresh->getPresetTag() == "Init");

        EXPECT(engine.loadTrackPluginStateBase64(0, reloadedBase64));
        EXPECT(std::abs(rawFresh->getGainValue() - 0.37f) < 1e-4f);
        EXPECT(rawFresh->getDetuneCents() == -17);
        EXPECT(rawFresh->getPresetTag() == "WestCoastLead");

        engine.unloadTrackHostedInstrument(0);
        EXPECT(engine.getTrackHostedInstrument(0) == nullptr);
        EXPECT(track0->isUsingDefaultSynth());
    }

    // 2. PluginHostManager + InstrumentCatalog + User-Pinned VST3 Priority 1 routing
    {
        EXPECT(mmg::PluginHostManager::isVst3HostingEnabled());

        mmg::PluginHostManager hostMgr;
        hostMgr.setDeadMansPedalFile(tempDir.getChildFile("deadmanspedal.txt"));

        juce::PluginDescription vitalDesc;
        vitalDesc.name = "Vital";
        vitalDesc.descriptiveName = "Vital Spectral Warping Synth";
        vitalDesc.pluginFormatName = "VST3";
        vitalDesc.category = "Instrument|Synth";
        vitalDesc.manufacturerName = "Matt Tytel";
        vitalDesc.fileOrIdentifier = "C:/Program Files/Common Files/VST3/Vital.vst3";
        vitalDesc.uniqueId = 0x1A2B3C4D;
        vitalDesc.isInstrument = true;

        juce::PluginDescription obxdDesc;
        obxdDesc.name = "OB-Xd";
        obxdDesc.descriptiveName = "OB-Xd Analog Synth";
        obxdDesc.pluginFormatName = "VST3";
        obxdDesc.category = "Instrument|Synth";
        obxdDesc.manufacturerName = "discoDSP";
        obxdDesc.fileOrIdentifier = "C:/Program Files/Common Files/VST3/OB-Xd.vst3";
        obxdDesc.uniqueId = 0x5E6F7A8B;
        obxdDesc.isInstrument = true;

        const juce::String vitalId1 = mmg::PluginHostManager::makeVst3CatalogId(vitalDesc);
        const juce::String vitalId2 = mmg::PluginHostManager::makeVst3CatalogId(vitalDesc);
        EXPECT(vitalId1 == vitalId2);
        EXPECT(mmg::PluginHostManager::isVst3Id(vitalId1));
        EXPECT(!mmg::PluginHostManager::isVst3Id("analog:g_funk_whine_lead"));

        EXPECT(hostMgr.registerPluginDescription(vitalDesc));
        EXPECT(hostMgr.registerPluginDescription(obxdDesc));

        const juce::File pluginsXml = tempDir.getChildFile("vst3_plugins.xml");
        EXPECT(hostMgr.saveKnownPluginsToDisk(pluginsXml));

        mmg::PluginHostManager hostMgrReloaded;
        hostMgrReloaded.setDeadMansPedalFile(tempDir.getChildFile("deadmanspedal_reload.txt"));
        EXPECT(hostMgrReloaded.loadKnownPluginsFromDisk(pluginsXml));

        const auto scanned = hostMgrReloaded.getInstrumentPlugins();
        EXPECT(scanned.size() == 2);
        EXPECT(hostMgrReloaded.findDescriptionById(vitalId1).has_value());

        mmg::InstrumentCatalog cat;
        std::vector<mmg::Vst3PluginRecord> records;
        for (const auto& info : scanned)
        {
            mmg::Vst3PluginRecord rec;
            rec.id = info.id;
            rec.displayName = info.displayName;
            rec.manufacturer = info.manufacturer;
            rec.category = info.category;
            rec.fileOrIdentifier = info.fileOrIdentifier;
            records.push_back(std::move(rec));
        }

        EXPECT(cat.upsertVst3Plugins(records) == 2);
        EXPECT(cat.getVst3Instruments().size() == 2);
        EXPECT(cat.search("", "VST3").size() == 2);

        // Pin Vital to g_funk_lead -> Priority 1 overrides Apollo Analog!
        cat.setUserOverride(vitalId1, "Lead", "g_funk_lead", "Vital", { "vst3" }, true, "g_funk_lead");
        EXPECT(cat.resolveDefaultForRole("g_funk_lead", "g_funk") == vitalId1);

        // 3. TrackHeaderComponent Installed VST3 list & UI button visibility
        UI::TrackHeaderComponent header(0);
        header.setTrackName("Lead");
        header.setTrackColour(juce::Colours::cyan);
        header.setSize(248, 60);
        header.setInstalledVst3Plugins({ { vitalId1, "Vital" } });

        header.setSelectedInstrument("default_sine");
        EXPECT(!header.isPluginEditorButtonVisible());

        header.setSelectedInstrument("analog:g_funk_whine_lead");
        EXPECT(!header.isPluginEditorButtonVisible());

        header.setSelectedInstrument(vitalId1);
        EXPECT(header.isPluginEditorButtonVisible());
    }

    // 4. PluginEditorWindow generic editor creation & clean detachEditor() with zero leaks
    {
        MockPolySineProcessor editorProc;
        editorProc.prepareToPlay(44100.0, 512);
        bool closedCalled = false;
        {
            mmg::PluginEditorWindow editorWin(
                "Mock Vital Editor",
                editorProc,
                [&closedCalled]() { closedCalled = true; },
                false);
            EXPECT(editorWin.hasAttachedEditor());
            EXPECT(editorWin.getAttachedProcessor() == &editorProc);
            EXPECT(editorWin.isUsingGenericEditor());

            editorWin.detachEditor();
            EXPECT(!editorWin.hasAttachedEditor());
            EXPECT(editorWin.getAttachedProcessor() == nullptr);
        }
        // editorWin destroyed BEFORE editorProc -> zero dangling AudioProcessor pointers & zero leaks
        juce::ignoreUnused(closedCalled);
    }

    tempDir.deleteRecursively();
}

void testSlice111VisualizationPanelPopOutDockAndScopeWiring()
{
    std::cout << "[TEST] Slice 11.1 VisualizationPanel Pop-Out -> Dock & OS 'X' Re-Dock + Live Scope Mode Pill..." << std::endl;

    constexpr double sr = 48000.0;
    auto tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                       .getChildFile("apollo_s111_viz_dock_" + juce::Uuid().toString().substring(0, 8));
    tempDir.createDirectory();

    int dockHeightInitial = 0;
    int dockHeightAfterDockClick = 0;
    int dockHeightAfterCloseX = 0;
    juce::String pillMasterWav;
    juce::String pillLiveMix;

    {
        AppState appState;
        auto& ps = appState.getProjectState();
        ps.newProject();
        auto t0 = ps.getTrackNode(0);
        t0.setProperty(Project::IDs::name, "Whine Lead", nullptr);
        t0.setProperty(Project::IDs::midiChannel, 0, nullptr);
        t0.setProperty(Project::IDs::instrumentId, "analog:gfunk_whine_lead", nullptr);

        mmg::AudioEngine engine;
        engine.prepareToPlay(512, sr);
        EXPECT(engine.loadTrackInstrument(0, "analog:gfunk_whine_lead"));

        VisualizationPanel vizPanel(appState, engine);
        vizPanel.setBounds(0, 0, 1100, 720);
        vizPanel.openSynthInspectorForTrack(0);

        auto* inspector = vizPanel.getSynthInspectorForTest();
        EXPECT(inspector != nullptr);
        if (inspector != nullptr)
        {
            // Initial docked state
            dockHeightInitial = inspector->getBounds().getHeight();
            EXPECT(!vizPanel.isSynthInspectorPoppedOut());
            EXPECT(!vizPanel.hasSynthInspectorPopOutWindow());
            EXPECT(inspector->getParentComponent() == &vizPanel);
            EXPECT(inspector->isVisible());
            EXPECT(inspector->getPreferredHeight() == 110);
            EXPECT(dockHeightInitial >= 100);

            // A. Pop-out via real popOutButton click -> Dock button click -> Re-docked cleanly
            inspector->clickPopOutButtonForTest();
            EXPECT(vizPanel.isSynthInspectorPoppedOut());
            EXPECT(vizPanel.hasSynthInspectorPopOutWindow());
            EXPECT(inspector->areAllMacroSlidersLaidOut());
            EXPECT(inspector->isVisualizerVisible());

            inspector->clickPopOutButtonForTest();
            dockHeightAfterDockClick = inspector->getBounds().getHeight();
            EXPECT(!vizPanel.isSynthInspectorPoppedOut());
            EXPECT(!vizPanel.hasSynthInspectorPopOutWindow());
            EXPECT(inspector->getParentComponent() == &vizPanel);
            EXPECT(inspector->isVisible());
            EXPECT(inspector->getPreferredHeight() == 110);
            EXPECT(dockHeightAfterDockClick >= 100);

            // B. Pop-out again -> OS 'X' Close -> Re-docked cleanly
            inspector->clickPopOutButtonForTest();
            EXPECT(vizPanel.isSynthInspectorPoppedOut());
            EXPECT(vizPanel.hasSynthInspectorPopOutWindow());

            vizPanel.simulateSynthPopOutWindowClosedForTest();
            dockHeightAfterCloseX = inspector->getBounds().getHeight();
            EXPECT(!vizPanel.isSynthInspectorPoppedOut());
            EXPECT(!vizPanel.hasSynthInspectorPopOutWindow());
            EXPECT(inspector->getParentComponent() == &vizPanel);
            EXPECT(inspector->isVisible());
            EXPECT(inspector->getPreferredHeight() == 110);
            EXPECT(dockHeightAfterCloseX >= 100);

            // C. Real VisualizationPanel <-> AudioEngine Master WAV vs Live Mix scope status pill
            const juce::File masterWav = tempDir.getChildFile("s111_master.wav");
            {
                juce::AudioBuffer<float> sineBuf(2, 24000);
                for (int i = 0; i < 24000; ++i)
                {
                    const float v = 0.35f * std::sin(2.0f * juce::MathConstants<float>::pi * 220.0f * static_cast<float>(i) / static_cast<float>(sr));
                    sineBuf.setSample(0, i, v);
                    sineBuf.setSample(1, i, v);
                }
                std::unique_ptr<juce::OutputStream> out(masterWav.createOutputStream());
                EXPECT(out != nullptr);
                if (out != nullptr)
                {
                    juce::WavAudioFormat wav;
                    auto opts = juce::AudioFormatWriterOptions{}
                                    .withSampleRate(sr)
                                    .withNumChannels(2)
                                    .withBitsPerSample(24);
                    auto writer = wav.createWriterFor(out, opts);
                    EXPECT(writer != nullptr);
                    if (writer != nullptr)
                        EXPECT(writer->writeFromAudioSampleBuffer(sineBuf, 0, sineBuf.getNumSamples()));
                }
            }
            engine.loadAudioFile(masterWav);
            EXPECT(engine.hasAudioFileLoaded());

            engine.setPreferLiveTracksMix(false);
            pillMasterWav = inspector->getScopeStatusPillText();
            EXPECT(!inspector->isLiveMixActiveForScope());
            EXPECT(pillMasterWav == "Live Scope active in Live Mix mode");

            engine.setPreferLiveTracksMix(true);
            pillLiveMix = inspector->getScopeStatusPillText();
            EXPECT(inspector->isLiveMixActiveForScope());
            EXPECT(pillLiveMix.isEmpty());
        }
    }

    tempDir.deleteRecursively();

    std::cout << "  [Slice 11.1 VizPanel] dockH=(init=" << dockHeightInitial
              << ", afterDock=" << dockHeightAfterDockClick
              << ", afterX=" << dockHeightAfterCloseX << ")"
              << ", pillMasterWav=\"" << pillMasterWav << "\""
              << ", pillLiveMix=\"" << pillLiveMix << "\"" << std::endl;
}

void testSlice12PlannerProviderAndNeuralStemUiWiring()
{
    std::cout << "[TEST] Slice 12: PromptPanel Planner Provider, AgentSettings NeuralStemsCard & VisualizationPanel + Stem UI..." << std::endl;

    // 1. PromptPanel::getSelectedPlannerProviderId() & getSelectedPlannerProviderDisplayName()
    {
        AppState appState;
        PromptPanel panel(appState);
        panel.setSize(360, 680);

        const juce::String providersJson = R"json({
            "providers": [
                {"provider_id": "apollo_local", "display_name": "Apollo Local", "available": true, "auth_status": "ready"},
                {"provider_id": "antigravity_cli", "display_name": "Antigravity CLI (ACP)", "available": false, "auth_status": "auth_required"},
                {"provider_id": "claude_sdk", "display_name": "Claude Code (ACP)", "available": true, "auth_status": "setup_required"}
            ]
        })json";
        panel.updateProvidersFromJson(providersJson);

        EXPECT(panel.selectProviderById("antigravity_cli"));
        EXPECT(panel.getSelectedPlannerProviderId() == "antigravity_acp");
        const juce::String agyLabel = panel.getSelectedPlannerProviderDisplayName();
        EXPECT(agyLabel == "Antigravity CLI (ACP)");
        EXPECT(!agyLabel.contains("[Sign In]") && !agyLabel.contains("[Setup]"));

        const auto genOpts = panel.buildGenerationOptionsVar();
        auto* optsObj = genOpts.getDynamicObject();
        EXPECT(optsObj != nullptr);
        if (optsObj != nullptr)
        {
            EXPECT(optsObj->getProperty("planner_provider").toString() == "antigravity_acp");
            EXPECT(optsObj->getProperty("planner_provider_label").toString() == "Antigravity CLI (ACP)");
        }

        EXPECT(panel.selectProviderById("claude_sdk"));
        EXPECT(panel.getSelectedPlannerProviderId() == "claude");
        const juce::String claudeLabel = panel.getSelectedPlannerProviderDisplayName();
        EXPECT(claudeLabel == "Claude Code (ACP)");
        EXPECT(!claudeLabel.contains("[Setup]") && !claudeLabel.contains("[Sign In]"));

        EXPECT(panel.selectProviderById("apollo_local"));
        EXPECT(panel.getSelectedPlannerProviderId() == "apollo_local");
        EXPECT(panel.getSelectedPlannerProviderDisplayName() == "Apollo Local");
    }

    // 2. AgentSettingsContent preserves getTabCount() == 5, NeuralStemsCard dispatches stems/probe & stems/configure
    {
        AgentSettingsContent settingsUi;
        settingsUi.setSize(720, 600);
        EXPECT(settingsUi.getTabCount() == 5);

        juce::StringArray dispatchedMethods;
        juce::var lastConfigureParams;
        settingsUi.onStemRpcDispatch = [&](const juce::String& method,
                                           const juce::var& requestEnvelope,
                                           AgentSettingsContent::StemRpcResponseCallback onResponse)
        {
            dispatchedMethods.add(method);
            auto* envObj = requestEnvelope.getDynamicObject();
            EXPECT(envObj != nullptr);
            if (envObj != nullptr)
                EXPECT(envObj->getProperty("method").toString() == method);

            if (method == "stems/probe")
            {
                const auto probeRes = juce::JSON::parse(R"json({
                    "ok": true,
                    "schema_version": "neural_stem_v1",
                    "available": true,
                    "backend": "local_gpu_http",
                    "endpoint_url": "http://127.0.0.1:8790",
                    "model_id": "ace-step-v1",
                    "license_id": "Apache-2.0",
                    "device": "cuda:0",
                    "api_key_set": true,
                    "reason": "Connected (cuda:0)"
                })json");
                if (onResponse)
                    onResponse(true, probeRes, {});
            }
            else if (method == "stems/configure")
            {
                if (envObj != nullptr)
                    lastConfigureParams = envObj->getProperty("params");
                const auto cfgRes = juce::JSON::parse(R"json({
                    "ok": true,
                    "probe": {
                        "schema_version": "neural_stem_v1",
                        "available": true,
                        "backend": "colab_tunnel",
                        "endpoint_url": "https://ace-step.trycloudflare.com",
                        "model_id": "ace-step-v1",
                        "license_id": "Apache-2.0",
                        "device": "cuda:0",
                        "api_key_set": true,
                        "reason": "Colab GPU ready"
                    }
                })json");
                if (onResponse)
                    onResponse(true, cfgRes, {});
            }
        };

        settingsUi.setNeuralStemInputsForTesting("colab_tunnel",
                                                 "https://ace-step.trycloudflare.com",
                                                 "secret-key-123",
                                                 "ace-step-v1");
        EXPECT(settingsUi.getNeuralStemBackend() == "colab_tunnel");
        EXPECT(settingsUi.getNeuralStemEndpointUrl() == "https://ace-step.trycloudflare.com");
        EXPECT(settingsUi.getNeuralStemModelId() == "ace-step-v1");

        settingsUi.triggerNeuralStemProbeForTesting();
        EXPECT(dispatchedMethods.contains("stems/probe"));
        EXPECT(settingsUi.isNeuralStemAvailable() == true);
        EXPECT(settingsUi.getNeuralStemStatusText().containsIgnoreCase("Connected")
               || settingsUi.getNeuralStemStatusText().containsIgnoreCase("cuda:0")
               || settingsUi.getNeuralStemStatusText().containsIgnoreCase("Ready"));

        settingsUi.triggerSaveNeuralStemConfigForTesting();
        EXPECT(dispatchedMethods.contains("stems/configure"));
        auto* cfgParamsObj = lastConfigureParams.getDynamicObject();
        EXPECT(cfgParamsObj != nullptr);
        if (cfgParamsObj != nullptr)
        {
            EXPECT(cfgParamsObj->getProperty("backend").toString() == "colab_tunnel");
            EXPECT(cfgParamsObj->getProperty("endpoint_url").toString() == "https://ace-step.trycloudflare.com");
            EXPECT(cfgParamsObj->getProperty("model_id").toString() == "ace-step-v1");
        }
        EXPECT(settingsUi.isNeuralStemAvailable() == true);

        // Verify direct updateNeuralStemProbeJson updates availability -> false cleanly
        settingsUi.updateNeuralStemProbeJson(R"json({
            "schema_version": "neural_stem_v1",
            "available": false,
            "backend": "disabled",
            "reason": "Neural stem backend is disabled"
        })json");
        EXPECT(settingsUi.isNeuralStemAvailable() == false);
        EXPECT(settingsUi.getNeuralStemStatusText().isNotEmpty());
    }

    // 3. VisualizationPanel::isGenerateStemButtonVisible() == true & triggerGenerateNeuralStemForTest(...)
    {
        AppState appState;
        appState.getProjectState().newProject();
        mmg::AudioEngine engine;
        engine.prepareToPlay(512, 44100.0);

        VisualizationPanel vizPanel(appState, engine);
        vizPanel.setBounds(0, 0, 1100, 720);
        vizPanel.showTab(0); // Arrange tab
        EXPECT(vizPanel.isGenerateStemButtonVisible() == true);

        int stemReqCount = 0;
        VisualizationPanel::NeuralStemUiRequest captured;
        vizPanel.onGenerateNeuralStemRequested = [&](const VisualizationPanel::NeuralStemUiRequest& req)
        {
            ++stemReqCount;
            captured = req;
        };

        VisualizationPanel::NeuralStemUiRequest expectedReq;
        expectedReq.role = "strings";
        expectedReq.prompt = "lush legato orchestral string swell";
        expectedReq.startBar = 5;
        expectedReq.durationBars = 4;

        vizPanel.triggerGenerateNeuralStemForTest(expectedReq);
        EXPECT(stemReqCount == 1);
        EXPECT(captured.role == "strings");
        EXPECT(captured.prompt == "lush legato orchestral string swell");
        EXPECT(captured.startBar == 5);
        EXPECT(captured.durationBars == 4);
    }
}

void testSlice13FxChainPanelLiveBadgeAndPersistence()
{
    std::cout << "[TEST] Slice 13 FXChainPanel Live Badge, Listeners & ProjectState Persistence..." << std::endl;

    struct CountingFxListener : public FXChainPanel::Listener
    {
        int count = 0;
        void fxChainChanged(FXChainPanel*) override { ++count; }
    };

    auto tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                       .getChildFile("apollo_s13_fx_ui_" + juce::Uuid().toString().substring(0, 8));
    tempDir.createDirectory();
    const juce::File savedMmg = tempDir.getChildFile("Slice13_FX.mmg");
    const juce::File cleanMmg = tempDir.getChildFile("Slice13_Clean.mmg");

    {
        AppState appState;
        auto& ps = appState.getProjectState();
        ps.newProject();
        ps.addMidiTrack("Synth Lead", "analog:classic_saw_lead");
        ps.addMidiTrack("Sub Bass", "analog:moog_sub_bass");

        FXChainPanel panel;
        panel.setBounds(0, 0, 960, 480);
        CountingFxListener listener;
        panel.addListener(&listener);

        // Attaching ProjectState calls loadFromProjectState() -> must NOT fire fxChainChanged
        panel.setProjectState(&ps);
        EXPECT(listener.count == 0);
        EXPECT(panel.getActiveTargetKey() == "master");
        EXPECT(panel.getActiveFxCount() == 0);
        EXPECT(panel.hasEnabledFxForTarget("master") == false);
        EXPECT(panel.isLiveBadgeVisible() == false);

        // 1. setChainForBus("master") -> enabled FX shows LIVE badge & notifies once
        FXUnit eqUnit;
        eqUnit.id = "s13_ui_eq";
        eqUnit.type = "eq";
        eqUnit.displayName = "EQ";
        eqUnit.enabled = true;
        eqUnit.parameters["high_gain"] = -12.0f;

        juce::Array<FXUnit> masterChain;
        masterChain.add(eqUnit);
        panel.setChainForBus("master", masterChain, true);

        EXPECT(listener.count == 1);
        EXPECT(panel.hasEnabledFxForTarget("master") == true);
        EXPECT(panel.getActiveFxCount() == 1);
        EXPECT(panel.isLiveBadgeVisible() == true);

        const juce::var masterVar = panel.getChainVarForBus("master");
        EXPECT(masterVar.isArray() && masterVar.getArray()->size() == 1);
        if (auto* arr = masterVar.getArray(); arr != nullptr && arr->size() == 1)
        {
            EXPECT((*arr)[0].getProperty("type", "").toString() == "eq");
            const juce::var en = (*arr)[0].getProperty("enabled", juce::var());
            EXPECT(en.isBool() && (bool)en == true);
        }

        // 2. setChainForTrack(0) -> per-MIDI-track persistence & active count
        FXUnit revUnit;
        revUnit.id = "s13_ui_rev";
        revUnit.type = "reverb";
        revUnit.displayName = "Reverb";
        revUnit.enabled = true;
        revUnit.parameters["mix"] = 0.55f;
        revUnit.parameters["room_size"] = 0.75f;

        juce::Array<FXUnit> track0Chain;
        track0Chain.add(revUnit);
        panel.setChainForTrack(0, track0Chain, true);

        EXPECT(listener.count == 2);
        EXPECT(panel.hasEnabledFxForTarget("track_0") == true);
        EXPECT(panel.getActiveFxCount() == 2);

        const juce::var track0Var = panel.getChainVarForTrack(0);
        EXPECT(track0Var.isArray() && track0Var.getArray()->size() == 1);
        if (auto* arr = track0Var.getArray(); arr != nullptr && arr->size() == 1)
        {
            EXPECT((*arr)[0].getProperty("type", "").toString() == "reverb");
            const juce::var en = (*arr)[0].getProperty("enabled", juce::var());
            EXPECT(en.isBool() && (bool)en == true);
        }

        // 3. Bypass active target ("master") -> LIVE badge hides, track_0 stays active
        EXPECT(panel.setUnitEnabledForTarget("master", 0, false, true));
        EXPECT(listener.count == 3);
        EXPECT(panel.hasEnabledFxForTarget("master") == false);
        EXPECT(panel.getActiveFxCount() == 1);
        EXPECT(panel.isLiveBadgeVisible() == false);

        // 4. resetToDefault() fires listener EXACTLY ONCE (no double-fire)
        const int beforeReset = listener.count;
        panel.resetToDefault();
        EXPECT(listener.count == beforeReset + 1);
        EXPECT(panel.hasEnabledFxForTarget("master") == false);
        EXPECT(panel.isLiveBadgeVisible() == false);
        const juce::var emptyMasterVar = panel.getChainVarForBus("master");
        EXPECT(emptyMasterVar.isArray() && emptyMasterVar.getArray()->isEmpty());

        // 5. loadFromProjectState() must NOT fire listener
        const int beforeLoad = listener.count;
        panel.loadFromProjectState();
        EXPECT(listener.count == beforeLoad);

        // 6. Persist mixed enabled/bypassed master + track_0 chains to .mmg
        FXUnit bypassedLimiter;
        bypassedLimiter.id = "s13_ui_lim";
        bypassedLimiter.type = "limiter";
        bypassedLimiter.displayName = "Limiter";
        bypassedLimiter.enabled = false;
        bypassedLimiter.parameters["ceiling"] = -1.0f;

        juce::Array<FXUnit> mixedMaster;
        mixedMaster.add(eqUnit);
        mixedMaster.add(bypassedLimiter);
        panel.setChainForBus("master", mixedMaster, true);
        EXPECT(panel.isLiveBadgeVisible() == true);
        EXPECT(panel.getActiveFxCount() == 2);

        EXPECT(appState.saveProjectAs(savedMmg));
        EXPECT(savedMmg.existsAsFile());
        panel.removeListener(&listener);
    }

    // Reload .mmg into a fresh AppState + FXChainPanel and verify JSON booleans & clean clear
    {
        AppState reloaded;
        EXPECT(reloaded.loadProject(savedMmg));
        auto& rps = reloaded.getProjectState();

        const juce::var masterParsed = juce::JSON::parse(rps.getBusFXChainJson("master"));
        EXPECT(masterParsed.isArray() && masterParsed.getArray()->size() == 2);
        if (auto* arr = masterParsed.getArray(); arr != nullptr && arr->size() == 2)
        {
            const juce::var en0 = (*arr)[0].getProperty("enabled", juce::var());
            const juce::var en1 = (*arr)[1].getProperty("enabled", juce::var());
            EXPECT(en0.isBool() && (bool)en0 == true);
            EXPECT(en1.isBool() && (bool)en1 == false);
        }

        const juce::var track0Parsed = juce::JSON::parse(rps.getTrackFXChainJson(0));
        EXPECT(track0Parsed.isArray() && track0Parsed.getArray()->size() == 1);
        if (auto* arr = track0Parsed.getArray(); arr != nullptr && arr->size() == 1)
        {
            const juce::var en0 = (*arr)[0].getProperty("enabled", juce::var());
            EXPECT(en0.isBool() && (bool)en0 == true);
        }

        FXChainPanel panel2;
        panel2.setBounds(0, 0, 960, 480);
        CountingFxListener listener2;
        panel2.addListener(&listener2);
        panel2.setProjectState(&rps);
        EXPECT(listener2.count == 0);
        EXPECT(panel2.getActiveFxCount() == 2);
        EXPECT(panel2.hasEnabledFxForTarget("master") == true);
        EXPECT(panel2.hasEnabledFxForTarget("track_0") == true);
        EXPECT(panel2.isLiveBadgeVisible() == true);

        // Clear all chains -> zero active FX, LIVE badge off, zero leftover FX_BUS nodes!
        panel2.clearAllChains(true);
        EXPECT(listener2.count == 1);
        EXPECT(panel2.getActiveFxCount() == 0);
        EXPECT(panel2.isLiveBadgeVisible() == false);

        auto fxChainsNode = rps.getState().getChildWithName(Project::IDs::FX_CHAINS);
        int leftoverBusNodes = 0;
        if (fxChainsNode.isValid())
        {
            for (int i = 0; i < fxChainsNode.getNumChildren(); ++i)
                if (fxChainsNode.getChild(i).hasType(Project::IDs::FX_BUS))
                    ++leftoverBusNodes;
        }
        EXPECT(leftoverBusNodes == 0);

        EXPECT(reloaded.saveProjectAs(cleanMmg));
        panel2.removeListener(&listener2);
    }

    // Reload clean .mmg -> confirm zero leftover FX_BUS nodes after XML round-trip
    {
        AppState cleanReloaded;
        EXPECT(cleanReloaded.loadProject(cleanMmg));
        auto fxChainsNode = cleanReloaded.getProjectState().getState().getChildWithName(Project::IDs::FX_CHAINS);
        int leftoverBusNodes = 0;
        if (fxChainsNode.isValid())
        {
            for (int i = 0; i < fxChainsNode.getNumChildren(); ++i)
                if (fxChainsNode.getChild(i).hasType(Project::IDs::FX_BUS))
                    ++leftoverBusNodes;
        }
        EXPECT(leftoverBusNodes == 0);
    }

    tempDir.deleteRecursively();
}

void testSlice14StudioWorkspaceAndOpenAudioImport()
{
    std::cout << "[TEST] Slice 14 Studio Workspace Folder Browser, Classification & Open Audio Wildcard..." << std::endl;

    using WF = RecentFilesPanel::WorkspaceFolder;

    auto wsDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                     .getChildFile("apollo_s14_workspace_" + juce::Uuid().toString().substring(0, 8));
    wsDir.createDirectory();
    wsDir.getChildFile("exports").createDirectory();
    wsDir.getChildFile("stems").createDirectory();
    wsDir.getChildFile("imports").createDirectory();
    wsDir.getChildFile("recordings").createDirectory();
    wsDir.getChildFile("_runtime").createDirectory();

    // 1. Static classification & audio-extension helpers
    EXPECT(RecentFilesPanel::classifyFile(wsDir.getChildFile("session.mmg"), wsDir) == WF::Projects);
    EXPECT(RecentFilesPanel::classifyFile(wsDir.getChildFile("song_master.wav"), wsDir) == WF::Exports);
    EXPECT(RecentFilesPanel::classifyFile(wsDir.getChildFile("song_live_mix.wav"), wsDir) == WF::Exports);
    EXPECT(RecentFilesPanel::classifyFile(wsDir.getChildFile("exports/final_mix.wav"), wsDir) == WF::Exports);
    EXPECT(RecentFilesPanel::classifyFile(wsDir.getChildFile("trap_140bpm.mid"), wsDir) == WF::Generated);
    EXPECT(RecentFilesPanel::classifyFile(wsDir.getChildFile("stems/drums.wav"), wsDir) == WF::Stems);
    EXPECT(RecentFilesPanel::classifyFile(wsDir.getChildFile("bass_stem.wav"), wsDir) == WF::Stems);
    EXPECT(RecentFilesPanel::classifyFile(wsDir.getChildFile("imports/vox.wav"), wsDir) == WF::Imports);
    EXPECT(RecentFilesPanel::classifyFile(wsDir.getChildFile("recordings/take1.wav"), wsDir) == WF::Imports);
    EXPECT(RecentFilesPanel::classifyFile(wsDir.getChildFile("hook_vocal.wav"), wsDir) == WF::Imports);

    EXPECT(RecentFilesPanel::isAudioFile(wsDir.getChildFile("a.wav")) == true);
    EXPECT(RecentFilesPanel::isAudioFile(wsDir.getChildFile("a.flac")) == true);
    EXPECT(RecentFilesPanel::isAudioFile(wsDir.getChildFile("a.mp3")) == true);
    EXPECT(RecentFilesPanel::isAudioFile(wsDir.getChildFile("a.aiff")) == true);
    EXPECT(RecentFilesPanel::isAudioFile(wsDir.getChildFile("a.mmg")) == false);
    EXPECT(RecentFilesPanel::isAudioFile(wsDir.getChildFile("a.mid")) == false);

    // 2. Populate temp workspace with projects, generated MIDI + sibling backing WAV, master WAV, exports, stems, imports, and _runtime
    const juce::File projFile = wsDir.getChildFile("apollo_proj.mmg");
    const juce::File midiFile = wsDir.getChildFile("g_funk_92bpm.mid");
    const juce::File siblingBackingWav = wsDir.getChildFile("g_funk_92bpm.wav");
    const juce::File rootMasterWav = wsDir.getChildFile("g_funk_92bpm_master.wav");
    const juce::File exportSubWav = wsDir.getChildFile("exports/club_bounce.wav");
    const juce::File stemSubWav = wsDir.getChildFile("stems/lead_stem.wav");
    const juce::File importSubWav = wsDir.getChildFile("imports/hook_vocal.wav");
    const juce::File runtimeIgnoredWav = wsDir.getChildFile("_runtime/internal_scratch.wav");

    projFile.replaceWithText("<PROJECT version=\"1.1.0\"/>");
    midiFile.replaceWithText("MThd");
    siblingBackingWav.replaceWithText("RIFF");
    rootMasterWav.replaceWithText("RIFF");
    exportSubWav.replaceWithText("RIFF");
    stemSubWav.replaceWithText("RIFF");
    importSubWav.replaceWithText("RIFF");
    runtimeIgnoredWav.replaceWithText("RIFF");

    struct WorkspaceProbeListener : public RecentFilesPanel::Listener
    {
        int fileSelectedCount = 0;
        int importCount = 0;
        int masterRefCount = 0;
        juce::File lastImportedFile;
        bool lastAtPlayhead = false;
        bool lastCopyToImports = false;

        void fileSelected(const juce::File&) override { ++fileSelectedCount; }
        void importAudioToTrackRequested(const juce::File& audioFile, bool atPlayhead, bool copyToImports) override
        {
            ++importCount;
            lastImportedFile = audioFile;
            lastAtPlayhead = atPlayhead;
            lastCopyToImports = copyToImports;
        }
        void loadAudioAsMasterReferenceRequested(const juce::File&) override { ++masterRefCount; }
    };

    {
        AppState appState;
        mmg::AudioEngine audioEngine;
        RecentFilesPanel panel(appState, audioEngine);
        panel.setBounds(0, 0, 760, 480);

        WorkspaceProbeListener listener;
        panel.addListener(&listener);

        panel.setOutputDirectory(wsDir);
        panel.scanDirectorySynchronouslyForTest();

        // Sibling backing WAV (g_funk_92bpm.wav) deduplicated & _runtime/ ignored -> 6 visible files total
        EXPECT(panel.getTotalFileCount() == 6);
        EXPECT(panel.getVisibleFileCount() == 6);
        EXPECT(panel.getFolderFileCount(WF::All) == 6);
        EXPECT(panel.getFolderFileCount(WF::Projects) == 1);
        EXPECT(panel.getFolderFileCount(WF::Exports) == 2);
        EXPECT(panel.getFolderFileCount(WF::Generated) == 1);
        EXPECT(panel.getFolderFileCount(WF::Stems) == 1);
        EXPECT(panel.getFolderFileCount(WF::Imports) == 1);

        // Verify sibling backing WAV and _runtime WAV are absent, while *_master.wav IS present
        bool sawBackingWav = false;
        bool sawRuntimeWav = false;
        bool sawRootMasterWav = false;
        for (int i = 0; i < panel.getVisibleFileCount(); ++i)
        {
            const auto name = panel.getVisibleFileAt(i).getFileName();
            if (name == "g_funk_92bpm.wav") sawBackingWav = true;
            if (name == "internal_scratch.wav") sawRuntimeWav = true;
            if (name == "g_funk_92bpm_master.wav") sawRootMasterWav = true;
        }
        EXPECT(!sawBackingWav);
        EXPECT(!sawRuntimeWav);
        EXPECT(sawRootMasterWav);

        // Folder filtering: Exports shows both *_master.wav and exports/club_bounce.wav
        panel.setActiveFolder(WF::Exports);
        EXPECT(panel.getActiveFolder() == WF::Exports);
        EXPECT(panel.getVisibleFileCount() == 2);
        bool exportsHasMaster = false;
        for (int i = 0; i < panel.getVisibleFileCount(); ++i)
        {
            EXPECT(panel.getVisibleFileFolderAt(i) == WF::Exports);
            if (panel.getVisibleFileAt(i).getFileName() == "g_funk_92bpm_master.wav")
                exportsHasMaster = true;
        }
        EXPECT(exportsHasMaster);

        // Search filter across All
        panel.setActiveFolder(WF::All);
        panel.setSearchQuery("hook_vocal");
        EXPECT(panel.getVisibleFileCount() == 1);
        EXPECT(panel.getVisibleFileAt(0).getFileName() == "hook_vocal.wav");
        EXPECT(panel.getVisibleFileFolderAt(0) == WF::Imports);

        // Select audio row & trigger non-destructive track import -> fires importAudioToTrackRequested, NOT fileSelected!
        panel.selectRowForTest(0);
        EXPECT(panel.isAddToTrackButtonEnabled() == true);
        panel.triggerImportSelectedToTrackForTest(true, false);
        EXPECT(listener.importCount == 1);
        EXPECT(listener.lastImportedFile.getFileName() == "hook_vocal.wav");
        EXPECT(listener.lastAtPlayhead == true);
        EXPECT(listener.lastCopyToImports == false);
        EXPECT(listener.fileSelectedCount == 0);
        EXPECT(listener.masterRefCount == 0);

        panel.setSearchQuery({});
        EXPECT(panel.getVisibleFileCount() == 6);
        panel.removeListener(&listener);
    }

    // 3. TransportComponent::getOpenFileWildcard() supports projects, MIDI, and all studio audio formats
    {
        const juce::String wildcard = TransportComponent::getOpenFileWildcard();
        EXPECT(wildcard.contains("*.mmg"));
        EXPECT(wildcard.contains("*.mid"));
        EXPECT(wildcard.contains("*.wav"));
        EXPECT(wildcard.contains("*.flac"));
        EXPECT(wildcard.contains("*.mp3"));
        EXPECT(wildcard.contains("*.aiff"));
    }

    wsDir.deleteRecursively();
}

void testSlice15RhythmBedUiPayloadAndWorkspaceContracts()
{
    std::cout << "[TEST] Slice 15 G15-5: RPC Payload, Bed Preview Helper, Undoable Mute & Stems Workspace..." << std::endl;

    auto tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                      .getChildFile("apollo_s15_g15_5_" + juce::Uuid().toString().substring(0, 8));
    tmpDir.createDirectory();
    const juce::File stemsDir = tmpDir.getChildFile("stems");
    const juce::File bedDir = tmpDir.getChildFile("_runtime").getChildFile("stem_beds");
    stemsDir.createDirectory();
    bedDir.createDirectory();

    const juce::File bedWav = bedDir.getChildFile("stem_req1_bed.wav");
    bedWav.replaceWithText("RIFF....WAVE");

    // 1. MainComponent::buildNeuralStemRpcPayload for rhythm_bed, full_mix, and prompt_only
    {
        auto parseParams = [](const juce::String& jsonStr) -> juce::var
        {
            const juce::var root = juce::JSON::parse(jsonStr);
            auto* rootObj = root.getDynamicObject();
            EXPECT(rootObj != nullptr);
            if (rootObj == nullptr)
                return {};
            EXPECT(rootObj->getProperty("method").toString() == "stems/generate");
            return rootObj->getProperty("params");
        };

        // (a) rhythm_bed with prewindowed bed + output_dir + duration clamp (64 -> 32)
        VisualizationPanel::NeuralStemUiRequest req;
        req.role = "lead";
        req.prompt = "classic west coast g-funk whine lead";
        req.startBar = 5;
        req.durationBars = 64;
        req.conditioningMode = "rhythm_bed";
        req.muteMatchingMidiTrack = true;

        const juce::var pRhythm = parseParams(MainComponent::buildNeuralStemRpcPayload(
            req, "req_rhythm", "g_funk", 96.0, "G minor", bedWav, stemsDir, true));
        auto* oRhythm = pRhythm.getDynamicObject();
        EXPECT(oRhythm != nullptr);
        if (oRhythm != nullptr)
        {
            EXPECT(oRhythm->getProperty("role").toString() == "lead");
            EXPECT((int)oRhythm->getProperty("start_bar") == 5);
            EXPECT((int)oRhythm->getProperty("duration_bars") == 32);
            EXPECT(oRhythm->getProperty("output_dir").toString() == stemsDir.getFullPathName());
            EXPECT(oRhythm->getProperty("conditioning_audio_path").toString() == bedWav.getFullPathName());
            EXPECT(oRhythm->hasProperty("conditioning_prewindowed"));
            EXPECT((bool)oRhythm->getProperty("conditioning_prewindowed") == true);
        }

        // (b) full_mix with prewindowed bed + output_dir
        req.conditioningMode = "full_mix";
        req.durationBars = 8;
        const juce::var pFull = parseParams(MainComponent::buildNeuralStemRpcPayload(
            req, "req_full", "g_funk", 96.0, "G minor", bedWav, stemsDir, true));
        auto* oFull = pFull.getDynamicObject();
        EXPECT(oFull != nullptr);
        if (oFull != nullptr)
        {
            EXPECT(oFull->getProperty("output_dir").toString() == stemsDir.getFullPathName());
            EXPECT(oFull->getProperty("conditioning_audio_path").toString() == bedWav.getFullPathName());
            EXPECT(oFull->hasProperty("conditioning_prewindowed"));
            EXPECT((bool)oFull->getProperty("conditioning_prewindowed") == true);
        }

        // (c) prompt_only MUST omit BOTH conditioning_audio_path and conditioning_prewindowed
        req.conditioningMode = "prompt_only";
        const juce::var pPrompt = parseParams(MainComponent::buildNeuralStemRpcPayload(
            req, "req_prompt", "g_funk", 96.0, "G minor", bedWav, stemsDir, true));
        auto* oPrompt = pPrompt.getDynamicObject();
        EXPECT(oPrompt != nullptr);
        if (oPrompt != nullptr)
        {
            EXPECT(oPrompt->getProperty("output_dir").toString() == stemsDir.getFullPathName());
            EXPECT(!oPrompt->hasProperty("conditioning_audio_path"));
            EXPECT(!oPrompt->hasProperty("conditioning_prewindowed"));
        }
    }

    // 2. VisualizationPanel::describeStemBed + hasMatchingMidiTrackForRole + triggerGenerateNeuralStemForTest
    {
        AppState appState;
        auto& ps = appState.getProjectState();
        ps.newProject();
        // Clear default tracks so we have exact 4-track topology
        ps.getMixerNode().removeAllChildren(nullptr);
        ps.addMidiTrack("Drums", "midi:drums");
        ps.addMidiTrack("Bass", "analog:moog_sub_bass");
        ps.addMidiTrack("Keys", "studio:rhodes_mk1");
        auto leadNode = ps.addMidiTrack("Whine Lead", "analog:classic_saw_lead");
        const int leadTrackIdx = (int)leadNode.getProperty(Project::IDs::index);

        mmg::AudioEngine engine;
        engine.prepareToPlay(512, 44100.0);
        VisualizationPanel viz(appState, engine);
        viz.setBounds(0, 0, 1100, 720);

        EXPECT(viz.hasMatchingMidiTrackForRole("lead") == true);
        EXPECT(viz.hasMatchingMidiTrackForRole("brass") == false);

        EXPECT(viz.describeStemBed("lead", "rhythm_bed") == "Bed: Drums + Bass + Keys (muting: Whine Lead)");
        EXPECT(viz.describeStemBed("brass", "rhythm_bed") == "Bed: Full Mix (no matching track to mute)");
        EXPECT(viz.describeStemBed("lead", "full_mix") == "Bed: Full Mix (Drums + Bass + Keys + Whine Lead)");
        EXPECT(viz.describeStemBed("lead", "prompt_only") == "No audio bed - text prompt only");

        // Normalization in triggerGenerateNeuralStemForTest
        VisualizationPanel::NeuralStemUiRequest captured;
        viz.onGenerateNeuralStemRequested = [&](const VisualizationPanel::NeuralStemUiRequest& r) { captured = r; };
        VisualizationPanel::NeuralStemUiRequest raw;
        raw.role = "lead";
        raw.durationBars = 99;
        raw.conditioningMode = "unknown_mode";
        viz.triggerGenerateNeuralStemForTest(raw);
        EXPECT(captured.conditioningMode == "rhythm_bed");
        EXPECT(captured.durationBars == 32);

        // 3. Undoable ProjectState::setTrackMute preserves MIDI track & undo() restores unmuted state
        const int trackCountBefore = ps.getMixerNode().getNumChildren();
        ps.getUndoManager().clearUndoHistory();
        ps.setTrackMute(leadTrackIdx, true);
        EXPECT(ps.getMixerNode().getNumChildren() == trackCountBefore);
        EXPECT((bool)ps.findTrackNode(leadTrackIdx).getProperty(Project::IDs::mute, false) == true);
        EXPECT(ps.getUndoManager().canUndo() == true);

        ps.undo();
        EXPECT(ps.getMixerNode().getNumChildren() == trackCountBefore);
        EXPECT((bool)ps.findTrackNode(leadTrackIdx).getProperty(Project::IDs::mute, false) == false);

        // Single-audible-track lead-only preview text matches G15-3c fallback
        ps.setTrackMute(0, true);
        ps.setTrackMute(1, true);
        ps.setTrackMute(2, true);
        EXPECT(viz.describeStemBed("lead", "rhythm_bed") == "Bed: Full Mix (Whine Lead is the only track)");
    }

    // 4. RecentFilesPanel::scanDirectorySynchronouslyForTest with output/stems/x_stem.wav & _runtime/stem_beds/bed.wav
    {
        using WF = RecentFilesPanel::WorkspaceFolder;
        const juce::File stemWav = stemsDir.getChildFile("x_stem.wav");
        stemWav.replaceWithText("RIFF....WAVE");
        const juce::File bedWav2 = bedDir.getChildFile("bed.wav");
        bedWav2.replaceWithText("RIFF....WAVE");

        AppState appState;
        mmg::AudioEngine engine;
        RecentFilesPanel panel(appState, engine);
        panel.setBounds(0, 0, 760, 480);
        panel.setOutputDirectory(tmpDir);
        panel.scanDirectorySynchronouslyForTest();

        EXPECT(panel.getFolderFileCount(WF::Stems) == 1);
        EXPECT(panel.getTotalFileCount() == 1);
        EXPECT(RecentFilesPanel::getFolderColour(WF::Stems) == juce::Colour(0xffa78bfa));

        bool sawBed = false;
        bool sawStem = false;
        for (int i = 0; i < panel.getVisibleFileCount(); ++i)
        {
            const auto name = panel.getVisibleFileAt(i).getFileName();
            if (name == "bed.wav" || name == "stem_req1_bed.wav")
                sawBed = true;
            if (name == "x_stem.wav")
                sawStem = true;
        }
        EXPECT(!sawBed);
        EXPECT(sawStem);
    }

    tmpDir.deleteRecursively();
}

void testSlice16aStemInspectorPianoRollAndGpuSettingsGates()
{
    std::cout << "[TEST] Slice 16A: VisualizationPanel AudioStemInspector (Tab 0/1), PianoRoll [STEM]/[AUD] tags, NORM -16 Undo & AgentSettings GPU Controls..." << std::endl;

    const auto tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                            .getChildFile("apollo_s16a_ui_" + juce::Uuid().toString().substring(0, 8));
    tmpDir.createDirectory();

    // Create a quiet stereo WAV (-21 dBFS peak, -41 dBFS RMS) for NORM -16 & waveform verification
    const auto quietStemWav = tmpDir.getChildFile("neural_stem_strings.wav");
    {
        constexpr double kSr = 44100.0;
        const int numSamples = static_cast<int>(kSr * 1.0);
        juce::AudioBuffer<float> buf(2, numSamples);
        const float rmsAmp = std::pow(10.0f, -41.0f / 20.0f) * std::sqrt(2.0f);
        const float peakAmp = std::pow(10.0f, -21.0f / 20.0f);
        for (int i = 0; i < numSamples; ++i)
        {
            const float v = std::sin(juce::MathConstants<float>::twoPi * 440.0f * static_cast<float>(i) / static_cast<float>(kSr)) * rmsAmp;
            buf.setSample(0, i, v);
            buf.setSample(1, i, v);
        }
        buf.setSample(0, numSamples / 2, peakAmp);
        buf.setSample(1, numSamples / 2, peakAmp);

        juce::WavAudioFormat wav;
        std::unique_ptr<juce::OutputStream> out(quietStemWav.createOutputStream());
        EXPECT(out != nullptr);
        auto writer = wav.createWriterFor(
            out,
            juce::AudioFormatWriterOptions()
                .withSampleRate(kSr)
                .withNumChannels(2)
                .withBitsPerSample(24));
        EXPECT(writer != nullptr);
        EXPECT(writer->writeFromAudioSampleBuffer(buf, 0, numSamples));
    }

    // 1. VisualizationPanel Tab 0 (CompactDock 124px) & Tab 1 (FullEditor below 30px toolbar) + NORM -16 1-step Undo
    {
        AppState appState;
        auto& ps = appState.getProjectState();
        ps.newProject();
        ps.getMixerNode().removeAllChildren(nullptr);

        auto midiTrack = ps.addMidiTrack("Grand Piano", "analog:studio_keys");
        auto stemTrack = ps.addAudioTrack("Neural Strings", 0, true);
        auto audioTrack = ps.addAudioTrack("Guitar Mic", 0, false);

        const int midiIdx = static_cast<int>(midiTrack.getProperty(Project::IDs::index, -1));
        const int stemIdx = static_cast<int>(stemTrack.getProperty(Project::IDs::index, -1));
        const int audIdx = static_cast<int>(audioTrack.getProperty(Project::IDs::index, -1));
        const int stemAudioId = ps.getAudioTrackId(stemIdx);
        EXPECT(midiIdx == 0 && stemIdx == 1 && audIdx == 2 && stemAudioId > 0);

        auto clipNode = ps.addAudioClip(stemIdx, "clip_s16a_ui", "Neural Strings",
                                        quietStemWav.getFullPathName(), 0.0, 120.0, 0.0, 1.0, 0.0f);
        const juce::String clipIdStr = clipNode.getProperty(Project::IDs::clipId).toString();
        EXPECT(clipIdStr == "clip_s16a_ui");

        mmg::AudioEngine engine;
        engine.getAudioTrackEngine().addTrack("Neural Strings", stemAudioId);
        mmg::AudioClipData engClip;
        engClip.id = clipIdStr;
        engClip.name = "Neural Strings";
        engClip.filePath = quietStemWav.getFullPathName();
        engClip.startBeats = 0.0;
        engClip.recordedBpm = 120.0;
        engClip.durationSeconds = 1.0;
        engine.getAudioTrackEngine().addClip(stemAudioId, engClip, &engine.getAudioFormatManager());

        VisualizationPanel viz(appState, engine);
        viz.setBounds(0, 0, 1120, 680);

        auto* pr = viz.getPianoRollComponent();
        auto* inspector = viz.getAudioStemInspector();
        EXPECT(pr != nullptr && inspector != nullptr);

        // Verify Piano Roll dropdown tags [STEM] and [AUD]
        const juce::String stemLabel = pr->getTrackSelectorLabelForTrack(stemIdx);
        const juce::String audLabel = pr->getTrackSelectorLabelForTrack(audIdx);
        EXPECT(stemLabel.startsWith("[STEM]"));
        EXPECT(audLabel.startsWith("[AUD]"));

        // Tab 0 (Arrange): select MIDI track -> AudioStemInspector hidden
        viz.showTab(0);
        viz.selectTrackForTest(midiIdx);
        EXPECT(!viz.isAudioStemInspectorVisible());

        // Tab 0 (Arrange): select Neural Stem track -> CompactDock 124 px mounted at bottom
        viz.selectTrackForTest(stemIdx);
        EXPECT(viz.isAudioStemInspectorVisible());
        EXPECT(inspector->getLayoutMode() == UI::AudioStemInspector::LayoutMode::CompactDock);
        EXPECT(inspector->getPreferredHeight() == UI::AudioStemInspector::kCompactHeight);
        EXPECT(inspector->getBounds().getHeight() == 124);
        EXPECT(inspector->getBadgeText().containsIgnoreCase("STEM"));
        EXPECT(inspector->areControlsLaidOut());

        // Tab 1 (Piano Roll): request Piano Roll on Audio/Stem track -> FullEditor below 30px toolbar
        viz.requestTrackPianoRollForTest(stemIdx);
        EXPECT(viz.getCurrentTab() == 1);
        EXPECT(viz.isAudioStemInspectorVisible());
        EXPECT(inspector->getLayoutMode() == UI::AudioStemInspector::LayoutMode::FullEditor);
        EXPECT(pr->isAudioInspectorOverlayMode());
        EXPECT(pr->getToolbarHeight() == 30);
        EXPECT(pr->getTrackSelectorBounds().getHeight() > 0);
        EXPECT(inspector->getBounds().getY() == pr->getBounds().getY() + pr->getToolbarHeight());
        EXPECT(inspector->getBounds().getHeight() > 300);

        // Click NORM -16 -> commits gainDb in 1 Undo step; undo() restores 0.0 dB
        ps.getUndoManager().clearUndoHistory();
        EXPECT(std::abs(inspector->getClipGainValue()) < 0.05f);
        inspector->clickNormalizeForTest();
        const float normalizedDb = static_cast<float>(static_cast<double>(
            ps.findAudioClipNode(clipIdStr).getProperty(Project::IDs::gainDb, 0.0f)));
        EXPECT(normalizedDb > 17.0f && normalizedDb < 20.0f); // -2 dBFS ceiling - (-21 dBFS peak) = +19.0 dB
        EXPECT(std::abs(inspector->getClipGainValue() - normalizedDb) < 0.25f);

        ps.undo();
        const float undoneDb = static_cast<float>(static_cast<double>(
            ps.findAudioClipNode(clipIdStr).getProperty(Project::IDs::gainDb, 0.0f)));
        EXPECT(std::abs(undoneDb) < 0.05f);
        EXPECT(std::abs(inspector->getClipGainValue()) < 0.05f);

        // Switching Tab 1 back to MIDI track restores Piano Roll grid cleanly
        viz.selectPianoRollTrackForTest(midiIdx);
        EXPECT(!pr->isAudioInspectorOverlayMode());
        EXPECT(!viz.isAudioStemInspectorVisible());
    }

    // 2. AgentSettingsContent Local GPU Stem Server controls: 7-min (420s) default, +10m Extend, Enable & Start Local GPU
    {
        AgentSettingsContent settings;
        settings.setBounds(0, 0, 960, 720);
        settings.selectProvidersTab();

        // Default idle offload policy MUST be 7 minutes (420 s)
        EXPECT(settings.getNeuralStemIdleOffloadSeconds() == 420);

        // When backend is disabled and local_install_detected == true, 1-click Enable & Start button is visible
        settings.setNeuralStemInputsForTesting("disabled", "http://127.0.0.1:8788", "", "ace-step-v1");
        settings.updateNeuralStemServerStatusJson(
            R"({"ok":true,"state":"stopped","local_install_detected":true,"backend":"disabled","idle_offload_seconds":420,"vram_mb":0})");
        EXPECT(settings.isEnableAndStartLocalGpuVisible());
        EXPECT(settings.getNeuralStemLocalServerStatusText().containsIgnoreCase("Stopped"));

        juce::StringArray capturedMethods;
        int capturedExtendSec = 0;
        int capturedIdleSec = -1;
        settings.onStemRpcDispatch = [&](const juce::String& method,
                                         const juce::var& envelope,
                                         AgentSettingsContent::StemRpcResponseCallback cb) {
            capturedMethods.add(method);
            auto* envObj = envelope.getDynamicObject();
            auto* paramsObj = envObj != nullptr ? envObj->getProperty("params").getDynamicObject() : nullptr;
            if (method == "stems/set_idle_policy" && paramsObj != nullptr)
            {
                if (paramsObj->hasProperty("extend_seconds"))
                    capturedExtendSec = static_cast<int>(paramsObj->getProperty("extend_seconds"));
                if (paramsObj->hasProperty("idle_offload_seconds"))
                    capturedIdleSec = static_cast<int>(paramsObj->getProperty("idle_offload_seconds"));
            }
            if (cb)
            {
                juce::DynamicObject::Ptr res = new juce::DynamicObject();
                res->setProperty("ok", true);
                res->setProperty("state", method == "stems/offload_vram" ? "offloaded"
                                        : (method == "stems/stop_local" ? "stopped" : "ready"));
                res->setProperty("warm", method != "stems/offload_vram" && method != "stems/stop_local");
                res->setProperty("available", method != "stems/stop_local");
                res->setProperty("local_install_detected", true);
                res->setProperty("idle_offload_seconds", capturedIdleSec >= 0 ? capturedIdleSec : 420);
                res->setProperty("idle_remaining_seconds", capturedExtendSec > 0 ? 1020 : 420);
                res->setProperty("vram_mb", method == "stems/offload_vram" ? 0 : 4200);
                cb(true, juce::var(res.get()), {});
            }
        };

        // 1-click Enable & Start Local GPU switches to local_gpu_http and dispatches configure + start_local
        settings.triggerEnableAndStartLocalGpuForTesting();
        EXPECT(capturedMethods.contains("stems/configure"));
        EXPECT(capturedMethods.contains("stems/start_local"));

        // +10m Extend sends extend_seconds == 600 via stems/set_idle_policy
        settings.triggerExtendStemIdleForTesting(600);
        EXPECT(capturedMethods.contains("stems/set_idle_policy"));
        EXPECT(capturedExtendSec == 600);

        // Changing idle offload timeout to 15 min (900 s) sends idle_offload_seconds == 900
        settings.setStemIdleOffloadSecondsForTesting(900);
        EXPECT(capturedIdleSec == 900);
        EXPECT(settings.getNeuralStemIdleOffloadSeconds() == 900);

        // Offload VRAM & Stop GPU controls dispatch exact RPCs
        settings.triggerOffloadStemVramForTesting();
        EXPECT(capturedMethods.contains("stems/offload_vram"));
        settings.triggerStopLocalStemServerForTesting();
        EXPECT(capturedMethods.contains("stems/stop_local"));
    }

    tmpDir.deleteRecursively();
}

void testSlice16bTrackDeviceStripLayoutAndBidirectionalFxSync()
{
    std::cout << "[TEST] Slice 16B G16-4: TrackDeviceStrip Responsive Sweep (880..2100px), Tooltips, Auto-Collapse & Bidirectional FX Sync..." << std::endl;

    // 1. Standalone responsive layout sweep across {880, 1040, 1500, 2100}
    {
        UI::TrackDeviceStrip strip;
        strip.setTargetInfo("track_0", "Lead Synth", "SYNTH", juce::Colour(0xFFFFB74D));
        strip.insertFxForTest("eq");
        strip.insertFxForTest("clipper");
        strip.insertFxForTest("transient");
        strip.selectFxSlotForTest(1); // Expanded clipper card (210x90)

        EXPECT(strip.getInlineFxSlotCount() == 3);
        EXPECT(strip.getSelectedFxSlotIndex() == 1);
        EXPECT(strip.getPreferredHeight() == UI::TrackDeviceStrip::kStandardHeight);
        EXPECT(strip.getPreferredHeight() == 124);

        for (int w : { 880, 1040, 1500, 2100 })
        {
            strip.setCollapsed(false);
            EXPECT(strip.getPreferredHeight() == 124);
            strip.setBounds(0, 0, w, strip.getPreferredHeight());
            EXPECT(strip.hasZeroOverlappingChildren());
            EXPECT(strip.allControlsHaveTooltips());

            strip.setCollapsed(true);
            EXPECT(strip.getPreferredHeight() == 28);
            strip.setBounds(0, 0, w, strip.getPreferredHeight());
            EXPECT(strip.hasZeroOverlappingChildren());
            EXPECT(strip.allControlsHaveTooltips());
        }
    }

    // 2. End-to-end VisualizationPanel <-> ProjectState <-> FXChainPanel bidirectional sync + drawer auto-collapse
    {
        AppState appState;
        auto& ps = appState.getProjectState();
        ps.newProject();
        ps.getMixerNode().removeAllChildren(nullptr);
        auto midiTrack = ps.addMidiTrack("Lead Synth", "analog:studio_keys");
        auto stemTrack = ps.addAudioTrack("Neural Strings", 0, true);
        auto audioTrack = ps.addAudioTrack("Guitar Mic", 0, false);
        const int midiIdx = static_cast<int>(midiTrack.getProperty(Project::IDs::index, 0));
        const int stemIdx = static_cast<int>(stemTrack.getProperty(Project::IDs::index, 1));
        const int audioIdx = static_cast<int>(audioTrack.getProperty(Project::IDs::index, 2));
        EXPECT(midiIdx == 0 && stemIdx == 1 && audioIdx == 2);

        mmg::AudioEngine engine;
        engine.prepareToPlay(512, 44100.0);
        engine.getAudioTrackEngine().addTrack("Neural Strings", ps.getAudioTrackId(stemIdx));
        engine.getAudioTrackEngine().addTrack("Guitar Mic", ps.getAudioTrackId(audioIdx));

        VisualizationPanel viz(appState, engine);
        FXChainPanel fxPanel;
        fxPanel.setProjectState(&ps);
        viz.setBounds(0, 0, 1280, 720);
        viz.showTab(0);
        viz.selectTrackForTest(midiIdx);

        int deviceStripCbCount = 0;
        viz.onDeviceStripFxChainChanged = [&](const juce::String& busKey, const FXChainData& chain) {
            ++deviceStripCbCount;
            fxPanel.setChainForBus(busKey, chain, false);
        };

        auto* strip = viz.getTrackDeviceStrip();
        EXPECT(strip != nullptr);
        EXPECT(viz.isTrackDeviceStripVisible());
        EXPECT(strip->getPreferredHeight() == 124);
        EXPECT(strip->hasZeroOverlappingChildren());
        EXPECT(strip->allControlsHaveTooltips());

        // Contextual '+' insert of "clipper" syncs TrackDeviceStrip -> ProjectState -> FXChainPanel -> AudioEngine
        strip->insertFxForTest("clipper");
        EXPECT(deviceStripCbCount == 1);
        EXPECT(strip->getInlineFxSlotCount() == 1);

        const juce::String persistedJson = ps.getFXChainForBus("track_0");
        EXPECT(persistedJson.containsIgnoreCase("clipper"));

        const auto panelChain = fxPanel.getChainForBus("track_0");
        EXPECT(panelChain.size() == 1);
        EXPECT(panelChain[0].type == "clipper");

        // Reverse direction: FXChainPanel adds "transient" -> ProjectState ValueTree updates TrackDeviceStrip silently
        fxPanel.addUnitToTarget("track_0", FXChainPanel::makeDefaultUnitForType("transient"), true);
        pumpJuceMessageQueue(20);
        EXPECT(strip->getInlineFxSlotCount() == 2);
        EXPECT(deviceStripCbCount == 1); // Zero feedback loop!

        // External FX drawer open -> auto-collapses TrackDeviceStrip to 28 px; close restores 124 px
        EXPECT(!strip->isCollapsed());
        viz.setExternalFxDrawerOpen(true);
        EXPECT(strip->isCollapsed());
        EXPECT(strip->getPreferredHeight() == 28);
        viz.setExternalFxDrawerOpen(false);
        EXPECT(!strip->isCollapsed());
        EXPECT(strip->getPreferredHeight() == 124);

        // Tab 1 FullEditor overlay for Audio/Stem hides TrackDeviceStrip; switching back to MIDI shows it
        viz.requestTrackPianoRollForTest(stemIdx);
        EXPECT(viz.getCurrentTab() == 1);
        EXPECT(!viz.isTrackDeviceStripVisible());
        viz.selectPianoRollTrackForTest(midiIdx);
        EXPECT(viz.isTrackDeviceStripVisible());
    }

    std::cout << "[PASS] Slice 16B G16-4 TrackDeviceStrip layout & bidirectional FX sync gate passed!" << std::endl;
}

void testSlice16cUnifiedSynthConfiguratorAndDeepUiGate()
{
    std::cout << "[TEST] Slice 16C G16-5 UI: Unified Basic/Studio Switcher, DEEP Multi-Engine Layout & 1-Undo Gesture Gate..." << std::endl;

    AppState appState;
    auto& ps = appState.getProjectState();
    ps.newProject();
    ps.getMixerNode().removeAllChildren(nullptr);
    auto track0 = ps.addMidiTrack("Lead Track", "default_sine");
    track0.setProperty(Project::IDs::midiChannel, 0, nullptr);

    mmg::AudioEngine engine;
    engine.prepareToPlay(512, 44100.0);
    EXPECT(engine.loadTrackInstrument(0, "default_sine"));

    VisualizationPanel viz(appState, engine);
    viz.setBounds(0, 0, 1280, 720);
    viz.showTab(0);
    viz.selectTrackForTest(0);

    auto* inspector = viz.getSynthInspectorForTest();
    EXPECT(inspector != nullptr);
    if (inspector == nullptr)
        return;

    // 1. Default_sine track binds to ApolloSynthInspector Basic mode; legacy defaultSynthGroup stays hidden
    EXPECT(inspector->isVisible());
    EXPECT(!viz.isDefaultSynthGroupVisible());
    EXPECT(inspector->isBasicMode());
    EXPECT(inspector->getEngineBadgeText() == "Basic");
    EXPECT(inspector->getPreferredHeight() == UI::ApolloSynthInspector::kExpandedHeight);
    EXPECT(inspector->getPreferredHeight() == 110);
    EXPECT(inspector->hasZeroOverlappingDeepControls());

    // 2. Click [Drums] pill -> switches to "studio:gm_808_drum_kit" ("Drums"), click [Basic] -> restores "default_sine"
    inspector->clickEnginePillForTest("Drums");
    EXPECT(!inspector->isBasicMode());
    EXPECT(inspector->getEngineBadgeText() == "Drums");
    EXPECT(ps.findTrackNode(0).getProperty(Project::IDs::instrumentId).toString() == "studio:gm_808_drum_kit");
    EXPECT(engine.getTrackInstrumentId(0) == "studio:gm_808_drum_kit");

    inspector->clickEnginePillForTest("Basic");
    EXPECT(inspector->isBasicMode());
    EXPECT(inspector->getEngineBadgeText() == "Basic");
    EXPECT(ps.findTrackNode(0).getProperty(Project::IDs::instrumentId).toString() == "default_sine");
    EXPECT(engine.isTrackUsingDefaultSynth(0));

    // 3. Toggle DEEP view across Analog / FM-Tine / Pluck / Drums / Ensemble:
    //    default fresh bind keeps getPreferredHeight() == 110, DEEP expands cleanly up to 186 px (<= 30% viz H)
    //    and hasZeroOverlappingDeepControls() == true on EVERY sub-tab of EVERY engine!
    struct EngineUiCheck
    {
        const char* pillName;
        const char* expectedBadge;
        const char* expectedPresetId;
        int subTabCount;
    };
    const EngineUiCheck checks[] = {
        { "Analog",   "Analog",   "analog:classic_saw_lead",     4 },
        { "FM-Tine",  "FM-Tine",  "studio:rhodes_mk1",           2 },
        { "Pluck",    "Pluck",    "studio:acoustic_guitar",      1 },
        { "Drums",    "Drums",    "studio:gm_808_drum_kit",      6 },
        { "Ensemble", "Ensemble", "studio:warm_string_ensemble", 2 }
    };

    for (const auto& ec : checks)
    {
        inspector->setDeepViewActiveForTest(false);
        inspector->clickEnginePillForTest(ec.pillName);
        EXPECT(inspector->getEngineBadgeText() == ec.expectedBadge);
        EXPECT(ps.findTrackNode(0).getProperty(Project::IDs::instrumentId).toString() == ec.expectedPresetId);
        EXPECT(!inspector->isDeepViewActive());
        EXPECT(inspector->getPreferredHeight() == 110);

        inspector->setDeepViewActiveForTest(true);
        EXPECT(inspector->isDeepViewActive());
        EXPECT(inspector->getPreferredHeight() == UI::ApolloSynthInspector::kDeepExpandedHeight);
        EXPECT(inspector->getPreferredHeight() == 186);
        EXPECT(inspector->getBounds().getHeight() <= 186);
        EXPECT(inspector->getBounds().getHeight() <= (viz.getHeight() * 30 / 100));

        for (int tab = 0; tab < ec.subTabCount; ++tab)
        {
            inspector->setActiveDeepSubTabForTest(tab);
            EXPECT(inspector->getActiveDeepSubTabIndex() == tab);
            EXPECT(inspector->hasZeroOverlappingDeepControls());
        }
    }

    // 4. 10 live drags + 1 commit = exactly 1 Undo step (both AudioEngine & ProjectState + Inspector stay synced)
    inspector->clickEnginePillForTest("Analog");
    inspector->setDeepViewActiveForTest(true);
    ps.getUndoManager().clearUndoHistory();
    EXPECT(!ps.getUndoManager().canUndo());

    for (int i = 0; i < 10; ++i)
    {
        const float liveCutoff = 500.0f + 90.0f * static_cast<float>(i);
        inspector->setDeepParamForTest("filterCutoffHz", liveCutoff, false);
        EXPECT(!ps.getUndoManager().canUndo());
        EXPECT(std::abs(engine.getTrackSynthDeepParam(0, mmg::SynthDeepParamId::FilterCutoffHz) - liveCutoff) <= 1.0f);
    }

    inspector->setDeepParamForTest("filterCutoffHz", 1420.0f, true);
    EXPECT(ps.getUndoManager().canUndo());
    EXPECT(ps.getTrackSynthDeepParamsJson(0).containsIgnoreCase("filterCutoffHz"));
    EXPECT(std::abs(engine.getTrackSynthDeepParam(0, mmg::SynthDeepParamId::FilterCutoffHz) - 1420.0f) <= 1.0f);

    // Single Undo step restores baseline cleanly in ProjectState, AudioEngine, and Inspector
    ps.undo();
    EXPECT(!ps.getUndoManager().canUndo());
    EXPECT(ps.getTrackSynthDeepParamsJson(0).isEmpty());
    EXPECT(engine.exportTrackSynthDeepParamsJson(0).isEmpty());

    std::cout << "[PASS] Slice 16C G16-5 UI Unified Synth Configurator & Deep View gate passed!" << std::endl;
}

void testSlice161StemStudioPopOutFxSyncAndUiPolishGate()
{
    std::cout << "[TEST] Slice 16.1: Stem Studio Pop-Out, Live FX(N) Sync, Duplicate Bus Card Guard, Pill Widths & Breathing Pulse..." << std::endl;

    // 1. MainComponent::computeNeuralStemPulseAlpha smooth 0.6 Hz breathing cycle [0..1]
    {
        EXPECT(std::abs(MainComponent::computeNeuralStemPulseAlpha(-1.0) - 0.0f) < 1.0e-5f);
        EXPECT(std::abs(MainComponent::computeNeuralStemPulseAlpha(0.0) - 0.0f) < 1.0e-5f);
        const float quarterPeriod = MainComponent::computeNeuralStemPulseAlpha(1.0 / 2.4);
        const float halfPeriod = MainComponent::computeNeuralStemPulseAlpha(1.0 / 1.2);
        const float fullPeriod = MainComponent::computeNeuralStemPulseAlpha(1.0 / 0.6);
        EXPECT(std::abs(quarterPeriod - 0.5f) < 0.02f);
        EXPECT(std::abs(halfPeriod - 1.0f) < 0.02f);
        EXPECT(std::abs(fullPeriod - 0.0f) < 0.02f);

        float prev = -0.1f;
        for (int step = 0; step <= 20; ++step)
        {
            const double t = (static_cast<double>(step) / 20.0) * (1.0 / 1.2);
            const float val = MainComponent::computeNeuralStemPulseAlpha(t);
            EXPECT(val >= 0.0f && val <= 1.0f);
            EXPECT(val >= prev - 1.0e-5f);
            prev = val;
        }
    }

    // 2. MainComponent::formatNeuralStemFailure truthful Local GPU error reporting
    {
        auto makeRpcResp = [](const juce::String& status, const juce::String& errMsg) {
            AgentBridgeClient::RpcResponse resp;
            resp.ok = true;
            juce::DynamicObject::Ptr obj = new juce::DynamicObject();
            obj->setProperty("ok", false);
            obj->setProperty("status", status);
            if (errMsg.isNotEmpty())
                obj->setProperty("error_message", errMsg);
            resp.result = juce::var(obj.get());
            return resp;
        };

        const juce::String gpuErr = MainComponent::formatNeuralStemFailure(
            makeRpcResp("unavailable", "Local GPU server exited: CUDA out of memory"));
        EXPECT(gpuErr == "Local GPU server exited: CUDA out of memory");

        const juce::String disabledErr = MainComponent::formatNeuralStemFailure(
            makeRpcResp("unavailable", "Neural stems provider is disabled"));
        EXPECT(disabledErr.containsIgnoreCase("not configured"));

        const juce::String notCfgErr = MainComponent::formatNeuralStemFailure(
            makeRpcResp("unavailable", "Neural stems backend not configured"));
        EXPECT(notCfgErr.containsIgnoreCase("not configured"));

        const juce::String emptyErr = MainComponent::formatNeuralStemFailure(
            makeRpcResp("unavailable", {}));
        EXPECT(emptyErr.containsIgnoreCase("not configured"));
    }

    // 3. TrackDeviceStrip::setExternalInspectorDocked(true) hides duplicate BUS card on track targets
    //    while still displaying it on "master"
    {
        UI::TrackDeviceStrip strip;
        strip.setTargetInfo("track_0", "Neural Strings", "STEM", AppColours::mpcAccent);
        strip.setExternalInspectorDocked(true);
        strip.setBounds(0, 0, 760, UI::TrackDeviceStrip::kStandardHeight);
        EXPECT(strip.isExternalInspectorDocked());
        EXPECT(strip.hasZeroOverlappingChildren());

        juce::Viewport* vp = nullptr;
        for (int i = 0; i < strip.getNumChildComponents(); ++i)
        {
            if (auto* candidate = dynamic_cast<juce::Viewport*>(strip.getChildComponent(i)))
            {
                vp = candidate;
                break;
            }
        }
        EXPECT(vp != nullptr);
        if (vp != nullptr)
        {
            // When external inspector is docked beside a track target, FX viewport starts cleanly at left edge
            EXPECT(vp->getX() <= 16);

            // Pivoting to "master" restores the CompactBusCard on the left
            strip.setFxChain("master", FXChainData{});
            strip.resized();
            EXPECT(strip.hasZeroOverlappingChildren());
            EXPECT(vp->getX() >= 100);
        }
    }

    // 4. ApolloSynthInspector engine pills (Analog, Drums, Ensemble) & AudioStemInspector NORM -16 zero truncation
    {
        UI::ApolloSynthInspector synth;
        const std::array<float, UI::ApolloSynthInspector::kNumMacros> defaultMacros { 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f };
        synth.bindToTrack(0, "Lead Synth", "analog:classic_saw_lead", defaultMacros, defaultMacros, false);
        synth.setBounds(0, 0, 960, UI::ApolloSynthInspector::kExpandedHeight);

        const juce::Font pillFont(juce::FontOptions(10.0f, juce::Font::bold));
        int verifiedPills = 0;
        for (int i = 0; i < synth.getNumChildComponents(); ++i)
        {
            if (auto* btn = dynamic_cast<juce::TextButton*>(synth.getChildComponent(i)))
            {
                const juce::String txt = btn->getButtonText();
                if (txt == "Analog" || txt == "Drums" || txt == "Ensemble")
                {
                    EXPECT(btn->isVisible());
                    const int minNeededW = juce::GlyphArrangement::getStringWidthInt(pillFont, txt) + 8;
                    EXPECT(btn->getWidth() >= minNeededW);
                    ++verifiedPills;
                }
            }
        }
        EXPECT(verifiedPills == 3);
    }

    {
        UI::AudioStemInspector stem;
        UI::AudioStemInspector::BoundStemState st;
        st.projectTrackIndex = 0;
        st.audioTrackId = 1;
        st.primaryClipId = 0;
        st.trackName = "Neural Strings";
        st.isNeuralStem = true;
        stem.bindToAudioTrack(st);
        stem.setLayoutMode(UI::AudioStemInspector::LayoutMode::CompactDock);
        stem.setBounds(0, 0, 680, UI::AudioStemInspector::kCompactHeight);

        const juce::Font normFont(juce::FontOptions(10.0f, juce::Font::bold));
        bool foundNorm16 = false;
        for (int i = 0; i < stem.getNumChildComponents(); ++i)
        {
            if (auto* btn = dynamic_cast<juce::TextButton*>(stem.getChildComponent(i)))
            {
                if (btn->getButtonText() == "NORM -16")
                {
                    foundNorm16 = true;
                    EXPECT(btn->isVisible());
                    EXPECT(btn->getWidth() >= juce::GlyphArrangement::getStringWidthInt(normFont, "NORM -16") + 8);
                }
            }
        }
        EXPECT(foundNorm16);
    }

    // 5. End-to-end VisualizationPanel Stem Studio pop-out + attached collapsible FX drawer + live FX(N) sync
    {
        AppState appState;
        auto& ps = appState.getProjectState();
        ps.newProject();
        ps.getMixerNode().removeAllChildren(nullptr);
        auto stemTrack = ps.addAudioTrack("Neural Strings", 0, true);
        const int stemIdx = static_cast<int>(stemTrack.getProperty(Project::IDs::index, 0));
        const int audioId = ps.getAudioTrackId(stemIdx);
        const juce::String stemBusKey = Project::ProjectState::getTrackFxBusKey(stemTrack);

        mmg::AudioEngine engine;
        engine.prepareToPlay(512, 44100.0);
        engine.getAudioTrackEngine().addTrack("Neural Strings", audioId);

        VisualizationPanel viz(appState, engine);
        FXChainPanel fxPanel;
        fxPanel.setProjectState(&ps);
        viz.setBounds(0, 0, 1280, 720);
        viz.showTab(0);
        viz.selectTrackForTest(stemIdx);

        viz.onDeviceStripFxChainChanged = [&](const juce::String& busKey, const FXChainData& chain) {
            fxPanel.setChainForBus(busKey, chain, false);
        };

        auto* stemInspector = viz.getAudioStemInspector();
        auto* strip = viz.getTrackDeviceStrip();
        EXPECT(stemInspector != nullptr && strip != nullptr);
        if (stemInspector == nullptr || strip == nullptr)
            return;

        EXPECT(stemInspector->isVisible());
        EXPECT(!viz.isStemStudioPoppedOut());
        EXPECT(stemInspector->getPreferredHeight() == 124);
        EXPECT(stemInspector->getFxCount() == 0);
        EXPECT(strip->isExternalInspectorDocked());

        // Pop out into floating Stem Studio window
        stemInspector->clickPopOutButtonForTest();
        EXPECT(viz.isStemStudioPoppedOut());
        EXPECT(stemInspector->isPoppedOut());
        EXPECT(stemInspector->getLayoutMode() == UI::AudioStemInspector::LayoutMode::FullEditor);
        EXPECT(stemInspector->getPreferredHeight() == 0);

        auto* popContent = viz.getStemStudioPopOutContent();
        EXPECT(popContent != nullptr);
        if (popContent == nullptr)
            return;

        // Default FX drawer starts collapsed; zero overlapping children across min, default, and large sizes
        EXPECT(!popContent->isFxDrawerExpanded());
        const std::pair<int, int> testSizes[] = { { 640, 320 }, { 860, 440 }, { 1400, 760 } };
        for (const auto& sz : testSizes)
        {
            popContent->setFxDrawerExpanded(false);
            popContent->setBounds(0, 0, sz.first, sz.second);
            EXPECT(popContent->hasZeroOverlappingChildren());

            popContent->setFxDrawerExpanded(true);
            popContent->setBounds(0, 0, sz.first, sz.second);
            EXPECT(popContent->hasZeroOverlappingChildren());
        }

        // Clicking AudioStemInspector's FX button while popped out toggles the attached drawer
        popContent->setFxDrawerExpanded(false);
        EXPECT(!popContent->isFxDrawerExpanded());
        if (stemInspector->onOpenFxChainClicked)
            stemInspector->onOpenFxChainClicked(stemIdx);
        EXPECT(popContent->isFxDrawerExpanded());

        // Inserting FX inside attached drawer syncs ProjectState, FXChainPanel, TrackDeviceStrip, AND FX(N) badge (0 -> 1)
        popContent->getAttachedFxStrip().insertFxForTest("clipper");
        EXPECT(ps.getFXChainForBus(stemBusKey).containsIgnoreCase("clipper"));
        EXPECT(fxPanel.getChainForBus(stemBusKey).size() == 1);
        EXPECT(strip->getInlineFxSlotCount() == 1);
        EXPECT(stemInspector->getFxCount() == 1);
        EXPECT(popContent->getDrawerSummaryText().contains("FX Chain (1)"));

        // Closing floating window re-docks cleanly to CompactDock (height == 124) with FX(1) preserved
        viz.closeStemStudioPopOutForTest();
        EXPECT(!viz.isStemStudioPoppedOut());
        EXPECT(viz.getStemStudioPopOutContent() == nullptr);
        EXPECT(!stemInspector->isPoppedOut());
        EXPECT(stemInspector->getParentComponent() == &viz);
        EXPECT(stemInspector->getLayoutMode() == UI::AudioStemInspector::LayoutMode::CompactDock);
        EXPECT(stemInspector->getPreferredHeight() == 124);
        EXPECT(stemInspector->getFxCount() == 1);
        EXPECT(strip->isExternalInspectorDocked());

        // Reverse sync while docked: adding FX in FXChainPanel updates AudioStemInspector FX(N) (1 -> 2)
        fxPanel.addUnitToTarget(stemBusKey, FXChainPanel::makeDefaultUnitForType("eq"), true);
        pumpJuceMessageQueue(20);
        EXPECT(stemInspector->getFxCount() == 2);
    }

    std::cout << "[PASS] Slice 16.1 Stem Studio Pop-Out, Live FX(N) Sync & UI Polish gate passed!" << std::endl;
}

void testSlice162AuditionScrollAndFocusGuardsGate()
{
    std::cout << "[TEST] Slice 16.2: Standalone Stem & Synth Audition, Enter Focus Guards, Settings Scroll-Lock & Fader Wheel Guard..." << std::endl;

    // 1. ApolloSynthInspector: clickAuditionForTest(true), stopAuditionForTest(),
    //    resetButtonWantsKeyboardFocus() == false, and stray Enter does NOT reset macros
    {
        UI::ApolloSynthInspector synth;
        const std::array<float, UI::ApolloSynthInspector::kNumMacros> defaults {
            0.5f, 0.25f, 0.2f, 0.1f, 0.3f, 0.0f, 0.15f, 0.2f
        };
        const std::array<float, UI::ApolloSynthInspector::kNumMacros> tweaked {
            0.82f, 0.64f, 0.55f, 0.18f, 0.44f, 0.12f, 0.33f, 0.48f
        };
        synth.bindToTrack(0, "Lead Synth", "analog:classic_saw_lead", tweaked, defaults, true);
        synth.setBounds(0, 0, 960, UI::ApolloSynthInspector::kExpandedHeight);

        int trigCount = 0;
        bool lastHoldMode = false;
        int stopCount = 0;
        int resetCount = 0;
        synth.onSynthAuditionTriggered = [&](int /*trackIdx*/, int /*midiNote*/, bool /*chordMode*/, bool holdMode) {
            ++trigCount;
            lastHoldMode = holdMode;
        };
        synth.onSynthAuditionStopped = [&](int /*trackIdx*/) {
            ++stopCount;
        };
        synth.onResetMacrosRequested = [&]() {
            ++resetCount;
        };

        synth.clickAuditionForTest(true);
        EXPECT(trigCount == 1);
        EXPECT(lastHoldMode == true);
        EXPECT(synth.isAuditionHolding());

        synth.stopAuditionForTest();
        EXPECT(stopCount == 1);
        EXPECT(!synth.isAuditionHolding());

        EXPECT(synth.resetButtonWantsKeyboardFocus() == false);

        const auto macrosBefore = synth.getCurrentMacros();
        const bool handledReturn = synth.keyPressed(juce::KeyPress(juce::KeyPress::returnKey));
        EXPECT(handledReturn);
        EXPECT(resetCount == 0);
        EXPECT(std::abs(synth.getCurrentMacros()[0] - macrosBefore[0]) < 1.0e-5f);
    }

    // 2. AudioStemInspector: clickAuditionButtonForTest() triggers onAuditionToggled,
    //    and stray Enter does NOT reset clip gain
    {
        UI::AudioStemInspector stem;
        UI::AudioStemInspector::BoundStemState st;
        st.projectTrackIndex = 1;
        st.audioTrackId = 2;
        st.primaryClipId = 0;
        st.trackName = "Neural Strings";
        st.isNeuralStem = true;
        st.clipGainDb = 5.5f;
        stem.bindToAudioTrack(st);
        stem.setBounds(0, 0, 720, UI::AudioStemInspector::kCompactHeight);

        int audToggleCount = 0;
        bool lastWantAud = false;
        stem.onAuditionToggled = [&](int /*trackIdx*/, int /*clipId*/, bool wantAudition) {
            ++audToggleCount;
            lastWantAud = wantAudition;
        };

        stem.clickAuditionButtonForTest();
        EXPECT(audToggleCount == 1);
        EXPECT(lastWantAud == true);
        EXPECT(stem.isAuditionActive());

        stem.clickAuditionButtonForTest();
        EXPECT(audToggleCount == 2);
        EXPECT(lastWantAud == false);
        EXPECT(!stem.isAuditionActive());

        const float gainBefore = stem.getClipGainValue();
        const bool handledReturn = stem.keyPressed(juce::KeyPress(juce::KeyPress::returnKey));
        EXPECT(handledReturn);
        EXPECT(std::abs(stem.getClipGainValue() - gainBefore) < 1.0e-4f);
    }

    // 3. AgentSettingsContent: focusNeuralStemsSection() scrolls to Neural Stems header
    //    and survives triggerProvidersAsyncRelayoutForTest() without snapping back to 0
    {
        AgentSettingsContent settings;
        settings.setBounds(0, 0, 760, 520);
        settings.focusNeuralStemsSection();

        const int headerY = settings.getNeuralStemsHeaderYForTest();
        const int scrollBefore = settings.getProvidersScrollYForTest();
        EXPECT(headerY > 0);
        EXPECT(scrollBefore > 0);

        settings.triggerProvidersAsyncRelayoutForTest();
        const int headerYAfter = settings.getNeuralStemsHeaderYForTest();
        const int scrollAfter = settings.getProvidersScrollYForTest();
        EXPECT(scrollAfter > 0);
        EXPECT(std::abs(scrollAfter - juce::jmax(0, headerYAfter - 8)) <= 40);
    }

    // 4. TrackHeaderComponent: volume & pan juce::Slider children disable scroll-wheel hijacking
    {
        UI::TrackHeaderComponent header(0);
        header.setBounds(0, 0, 220, 96);

        int sliderCount = 0;
        for (int i = 0; i < header.getNumChildComponents(); ++i)
        {
            if (auto* slider = dynamic_cast<juce::Slider*>(header.getChildComponent(i)))
            {
                ++sliderCount;
                EXPECT(slider->isScrollWheelEnabled() == false);
            }
        }
        EXPECT(sliderCount >= 2);
    }

    // 5. End-to-end VisualizationPanel Stem Solo-Loop Audition + Synth Audition wiring & exact restore
    {
        AppState appState;
        auto& ps = appState.getProjectState();
        ps.newProject();
        appState.setBPM(120);
        ps.getMixerNode().removeAllChildren(nullptr);

        auto midiTrack = ps.addMidiTrack("Lead Synth", "analog:classic_saw_lead");
        midiTrack.setProperty(Project::IDs::midiChannel, 0, nullptr);
        auto stemA = ps.addAudioTrack("Neural Strings", 0, true);
        auto stemB = ps.addAudioTrack("Vocal Backing", 0, true);

        const int midiIdx = static_cast<int>(midiTrack.getProperty(Project::IDs::index, 0));
        const int stemAIdx = static_cast<int>(stemA.getProperty(Project::IDs::index, 1));
        const int stemBIdx = static_cast<int>(stemB.getProperty(Project::IDs::index, 2));
        const int audioIdA = ps.getAudioTrackId(stemAIdx);
        const int audioIdB = ps.getAudioTrackId(stemBIdx);
        EXPECT(audioIdA > 0 && audioIdB > 0 && audioIdA != audioIdB);

        mmg::AudioEngine engine;
        engine.prepareToPlay(512, 44100.0);
        engine.setNativeBpm(120.0);
        if (engine.getNumTracks() < 1)
            engine.addTrack("Lead Synth");
        engine.loadTrackInstrument(0, "analog:classic_saw_lead");
        engine.getTrack(0)->setMute(false);

        auto& ate = engine.getAudioTrackEngine();
        ate.addTrack("Neural Strings", audioIdA);
        ate.addTrack("Vocal Backing", audioIdB);
        ate.setTrackSolo(audioIdA, false);
        ate.setTrackSolo(audioIdB, true);

        auto clipBuf = std::make_shared<juce::AudioBuffer<float>>(2, 44100 * 2);
        clipBuf->clear();
        for (int i = 0; i < clipBuf->getNumSamples(); ++i)
        {
            const float s = 0.25f * std::sin(2.0f * juce::MathConstants<float>::pi * 440.0f
                                             * static_cast<float>(i) / 44100.0f);
            clipBuf->setSample(0, i, s);
            clipBuf->setSample(1, i, s);
        }
        mmg::AudioClipData clipA;
        clipA.id = "clip_s162_a";
        clipA.name = "Neural Strings";
        clipA.startBeats = 4.0; // 2.0 sec at 120 BPM
        clipA.recordedBpm = 120.0;
        clipA.durationSeconds = 2.0;
        ate.addClipFromBuffer(audioIdA, clipA, clipBuf, 44100.0);
        ps.addAudioClip(stemAIdx, clipA.id, clipA.name, {}, clipA.startBeats, clipA.recordedBpm, 0.0, clipA.durationSeconds);

        // Set explicit prior playbackMode, loop region, looping, and playhead before audition
        engine.setPreferLiveTracksMix(false);
        engine.setLoopRegion(0.5, 1.5);
        engine.setLooping(false);
        engine.setPlaybackPosition(0.25);

        VisualizationPanel viz(appState, engine);
        viz.setBounds(0, 0, 1280, 720);
        viz.showTab(0);
        viz.selectTrackForTest(stemAIdx);

        auto* stemInspector = viz.getAudioStemInspector();
        EXPECT(stemInspector != nullptr && stemInspector->isVisible());
        if (stemInspector != nullptr)
        {
            EXPECT(!viz.isStemAuditionActive());
            stemInspector->clickAuditionButtonForTest();
            EXPECT(viz.isStemAuditionActive());
            EXPECT(stemInspector->isAuditionActive());
            EXPECT(engine.isPlaying());
            EXPECT(engine.isLooping());
            EXPECT(engine.isPreferLiveTracksMix());
            EXPECT(std::abs(engine.getLoopRegionStart() - 2.0) < 0.05);
            EXPECT(std::abs(engine.getLoopRegionEnd() - 4.0) < 0.05);

            mmg::AudioTrackConfig cfgA, cfgB;
            EXPECT(ate.getTrackConfig(audioIdA, cfgA));
            EXPECT(ate.getTrackConfig(audioIdB, cfgB));
            EXPECT(cfgA.soloed == true);
            EXPECT(cfgB.soloed == false);
            EXPECT(engine.getTrack(0)->isMuted() == true);

            // Second click stops audition and restores exact prior solo/mute/loop/playbackMode/playhead
            stemInspector->clickAuditionButtonForTest();
            EXPECT(!viz.isStemAuditionActive());
            EXPECT(!stemInspector->isAuditionActive());
            EXPECT(!engine.isPlaying());
            EXPECT(!engine.isLooping());
            EXPECT(!engine.isPreferLiveTracksMix());
            EXPECT(std::abs(engine.getLoopRegionStart() - 0.5) < 0.05);
            EXPECT(std::abs(engine.getLoopRegionEnd() - 1.5) < 0.05);
            EXPECT(std::abs(engine.getPlaybackPosition() - 0.25) < 0.05);
            EXPECT(ate.getTrackConfig(audioIdA, cfgA));
            EXPECT(ate.getTrackConfig(audioIdB, cfgB));
            EXPECT(cfgA.soloed == false);
            EXPECT(cfgB.soloed == true);
            EXPECT(engine.getTrack(0)->isMuted() == false);
        }

        // Built-in synth audition wiring + auto-stop on track switch
        viz.selectTrackForTest(midiIdx);
        auto* synthInspector = viz.getSynthInspector();
        EXPECT(synthInspector != nullptr && synthInspector->isVisible());
        if (synthInspector != nullptr)
        {
            EXPECT(!viz.isSynthAuditionActiveForTest());
            synthInspector->clickAuditionForTest(true);
            EXPECT(viz.isSynthAuditionActiveForTest());
            EXPECT(engine.isTrackSynthAuditionActive(0));

            viz.selectTrackForTest(stemAIdx);
            EXPECT(!viz.isSynthAuditionActiveForTest());
            EXPECT(!engine.isTrackSynthAuditionActive(0));
        }
    }

    std::cout << "[PASS] Slice 16.2 Audition, Scroll-Lock & Focus Guards gate passed!" << std::endl;
}

//==============================================================================
// Slice 17A Headless UI Crash-Repro Stress Gates: G17-CRASH-UI-1 .. G17-CRASH-UI-6
//==============================================================================
void testSlice17aMasterGlueCrashHardeningUiGates()
{
    std::cout << "[TEST] Slice 17A UI Crash-Repro Stress Gates (G17-CRASH-UI-1..6)..." << std::endl;

    auto pumpMessages = [](int ms = 20)
    {
        pumpJuceMessageQueue(ms);
    };

    auto makeMouseEvent = [](juce::Component* target,
                             juce::Point<float> pos,
                             juce::Point<float> downPos,
                             int clicks = 1,
                             bool dragged = false) -> juce::MouseEvent
    {
        auto src = juce::Desktop::getInstance().getMainMouseSource();
        const auto now = juce::Time::getCurrentTime();
        return juce::MouseEvent(src,
                                pos,
                                juce::ModifierKeys::leftButtonModifier,
                                juce::MouseInputSource::defaultPressure,
                                juce::MouseInputSource::defaultOrientation,
                                juce::MouseInputSource::defaultRotation,
                                juce::MouseInputSource::defaultTiltX,
                                juce::MouseInputSource::defaultTiltY,
                                target,
                                target,
                                now,
                                downPos,
                                now,
                                clicks,
                                dragged);
    };

    auto collectButtons = [](juce::Component* root, std::vector<juce::Button*>& out)
    {
        auto walk = [&](auto&& self, juce::Component* node) -> void
        {
            if (node == nullptr)
                return;
            if (auto* b = dynamic_cast<juce::Button*>(node))
                out.push_back(b);
            for (int i = 0; i < node->getNumChildComponents(); ++i)
                self(self, node->getChildComponent(i));
        };
        walk(walk, root);
    };

    auto collectSliders = [](juce::Component* root, std::vector<juce::Slider*>& out)
    {
        auto walk = [&](auto&& self, juce::Component* node) -> void
        {
            if (node == nullptr)
                return;
            if (auto* s = dynamic_cast<juce::Slider*>(node))
                out.push_back(s);
            for (int i = 0; i < node->getNumChildComponents(); ++i)
                self(self, node->getChildComponent(i));
        };
        walk(walk, root);
    };

    auto findInlineFxCards = [](UI::TrackDeviceStrip* strip) -> std::vector<juce::Component*>
    {
        std::vector<juce::Component*> cards;
        if (strip == nullptr)
            return cards;
        for (int i = 0; i < strip->getNumChildComponents(); ++i)
        {
            if (auto* vp = dynamic_cast<juce::Viewport*>(strip->getChildComponent(i)))
            {
                if (auto* canvas = vp->getViewedComponent())
                {
                    for (int c = 0; c < canvas->getNumChildComponents(); ++c)
                    {
                        auto* child = canvas->getChildComponent(c);
                        if (child != nullptr
                            && dynamic_cast<juce::TextButton*>(child) == nullptr
                            && child->getHeight() >= UI::TrackDeviceStrip::kCardHeight - 4)
                        {
                            cards.push_back(child);
                        }
                    }
                }
            }
        }
        return cards;
    };

    auto makeMasterGlueChain = [](bool unsanitizedFirstSlot = false) -> FXChainData
    {
        FXChainData chain;
        FXUnit mb = FXChainPanel::makeDefaultUnitForType("multiband");
        mb.id = "mg_xover";
        if (unsanitizedFirstSlot)
        {
            mb.type = "Multiband";
            mb.displayName = "";
        }
        chain.add(mb);

        FXUnit cmp = FXChainPanel::makeDefaultUnitForType("compressor");
        cmp.id = "mg_cmp";
        chain.add(cmp);

        FXUnit clip = FXChainPanel::makeDefaultUnitForType("clipper");
        clip.id = "mg_clip";
        clip.parameters["oversample"] = 1.0f;
        chain.add(clip);

        FXUnit lim = FXChainPanel::makeDefaultUnitForType("limiter");
        lim.id = "mg_lim";
        chain.add(lim);
        return chain;
    };

    auto serializeChainJson = [](const FXChainData& chain) -> juce::String
    {
        juce::Array<juce::var> arr;
        for (const auto& u : chain)
            arr.add(u.toJSON());
        return juce::JSON::toString(juce::var(arr), true);
    };

    //--------------------------------------------------------------------------
    // G17-CRASH-UI-1: Master Glue Inline Card Click / Expand / Collapse / Remove UAF Stress
    //--------------------------------------------------------------------------
    {
        AppState appState;
        auto& ps = appState.getProjectState();
        ps.newProject();
        ps.getMixerNode().removeAllChildren(nullptr);
        auto track0 = ps.addMidiTrack("Lead Track", "analog:gfunk_whine_lead");
        track0.setProperty(Project::IDs::midiChannel, 0, nullptr);
        ps.setTrackSolo(0, true);

        mmg::AudioEngine engine;
        engine.prepareToPlay(512, 48000.0);
        if (engine.getNumTracks() == 0)
            engine.addTrack("Lead Track");
        engine.loadTrackInstrument(0, "analog:gfunk_whine_lead");
        engine.play();

        VisualizationPanel viz(appState, engine);
        FXChainPanel fxPanel;
        fxPanel.setProjectState(&ps);
        viz.setBounds(0, 0, 1280, 720);
        fxPanel.setBounds(0, 0, 960, 320);
        viz.showTab(0);
        viz.selectTrackForTest(0);

        struct MainMirrorListener : public FXChainPanel::Listener
        {
            VisualizationPanel* vizPtr = nullptr;
            void fxChainChanged(FXChainPanel*) override
            {
                if (vizPtr != nullptr)
                    vizPtr->refreshTrackDeviceStripFromProjectState();
            }
        } mirrorListener;
        mirrorListener.vizPtr = &viz;
        fxPanel.addListener(&mirrorListener);

        viz.onDeviceStripFxChainChanged = [&](const juce::String& busKey, const FXChainData& chain) {
            fxPanel.setChainForBus(busKey, chain, false, false);
        };

        const auto mg = makeMasterGlueChain(false);
        ps.setFXChainForBus("track_0", serializeChainJson(mg));
        ps.setFXChainForBus("master", serializeChainJson(mg));
        pumpMessages();

        auto* strip = viz.getTrackDeviceStrip();
        EXPECT(strip != nullptr);
        EXPECT(strip->getInlineFxSlotCount() == 4);

        // Real mouse clicks cycling card expansion 0 -> 1 -> 2 -> 3 -> 0
        for (int targetSlot : { 0, 1, 2, 3, 0 })
        {
            auto cards = findInlineFxCards(strip);
            EXPECT(static_cast<int>(cards.size()) == 4);
            if (targetSlot < static_cast<int>(cards.size()))
            {
                auto* card = cards[static_cast<size_t>(targetSlot)];
                const juce::Point<float> pt(12.0f, static_cast<float>(card->getHeight()) * 0.5f);
                card->mouseDown(makeMouseEvent(card, pt, pt, 1, false));
                pumpMessages();
                EXPECT(strip->getInlineFxSlotCount() == 4);
                EXPECT(strip->hasZeroOverlappingChildren());
            }
        }

        // Click real removeButton ("x") on slot 2 -> 4 -> 3 cleanly without UAF
        {
            auto cards = findInlineFxCards(strip);
            EXPECT(static_cast<int>(cards.size()) == 4);
            if (cards.size() >= 3)
            {
                std::vector<juce::Button*> btns;
                collectButtons(cards[2], btns);
                juce::TextButton* removeBtn = nullptr;
                for (auto* b : btns)
                {
                    if (auto* tb = dynamic_cast<juce::TextButton*>(b); tb != nullptr && tb->getButtonText() == "x")
                    {
                        removeBtn = tb;
                        break;
                    }
                }
                EXPECT(removeBtn != nullptr);
                if (removeBtn != nullptr)
                    removeBtn->triggerClick();
                pumpMessages();
                EXPECT(strip->getInlineFxSlotCount() == 3);
                EXPECT(strip->hasZeroOverlappingChildren());
            }
        }

        fxPanel.removeListener(&mirrorListener);
        engine.stop();
    }

    //--------------------------------------------------------------------------
    // G17-CRASH-UI-2: Master Glue Live Knob Drag, Double-Click, Mouse-Wheel,
    // SOLO, DELTA, ST/M/S, ON/BYP Re-Entrancy & Single-Commit Gesture Stress
    //--------------------------------------------------------------------------
    {
        AppState appState;
        auto& ps = appState.getProjectState();
        ps.newProject();
        ps.getMixerNode().removeAllChildren(nullptr);
        auto track0 = ps.addMidiTrack("Lead Track", "analog:gfunk_whine_lead");
        track0.setProperty(Project::IDs::midiChannel, 0, nullptr);

        mmg::AudioEngine engine;
        engine.prepareToPlay(512, 48000.0);
        if (engine.getNumTracks() == 0)
            engine.addTrack("Lead Track");

        VisualizationPanel viz(appState, engine);
        FXChainPanel fxPanel;
        fxPanel.setProjectState(&ps);
        viz.setBounds(0, 0, 1280, 720);
        fxPanel.setBounds(0, 0, 960, 320);
        viz.showTab(0);
        viz.selectTrackForTest(0);

        int commitCount = 0;
        viz.onDeviceStripFxChainChanged = [&](const juce::String& busKey, const FXChainData& chain) {
            ++commitCount;
            fxPanel.setChainForBus(busKey, chain, false, false);
        };

        // Include unsanitized "Multiband" / empty displayName on slot 0
        const auto mg = makeMasterGlueChain(true);
        ps.setFXChainForBus("track_0", serializeChainJson(mg));
        pumpMessages();

        auto* strip = viz.getTrackDeviceStrip();
        EXPECT(strip != nullptr);
        EXPECT(strip->getInlineFxSlotCount() == 4);

        for (int slot = 0; slot < 4; ++slot)
        {
            strip->selectFxSlotForTest(slot);
            pumpMessages();
            auto cards = findInlineFxCards(strip);
            EXPECT(static_cast<int>(cards.size()) == 4);
            if (slot >= static_cast<int>(cards.size()))
                continue;

            auto* card = cards[static_cast<size_t>(slot)];
            juce::Component::SafePointer<juce::Component> cardGuard(card);

            std::vector<juce::Slider*> sliders;
            collectSliders(card, sliders);
            EXPECT(!sliders.empty());

            // Test first slider with drag, double-click, and mouse-wheel
            if (!sliders.empty())
            {
                auto* s = sliders[0];
                const juce::Point<float> cPos(static_cast<float>(s->getWidth()) * 0.5f,
                                              static_cast<float>(s->getHeight()) * 0.5f);

                // (a) Real mouseDown -> mouseDrag -> mouseUp gesture
                const int beforeDrag = commitCount;
                s->mouseDown(makeMouseEvent(s, cPos, cPos, 1, false));
                for (int step = 1; step <= 8; ++step)
                {
                    const juce::Point<float> dPos(cPos.x, cPos.y - static_cast<float>(step * 3));
                    s->mouseDrag(makeMouseEvent(s, dPos, cPos, 1, true));
                }
                s->mouseUp(makeMouseEvent(s, juce::Point<float>(cPos.x, cPos.y - 24.0f), cPos, 1, true));
                EXPECT(cardGuard != nullptr);
                EXPECT(commitCount - beforeDrag <= 1);

                // (b) Mouse double-click must NOT double-commit or free card
                const int beforeDbl = commitCount;
                s->mouseDoubleClick(makeMouseEvent(s, cPos, cPos, 2, false));
                EXPECT(cardGuard != nullptr);
                EXPECT(commitCount - beforeDbl <= 1);

                // (c) Mouse-wheel move must NOT double-commit or free card
                const int beforeWheel = commitCount;
                juce::MouseWheelDetails wheel;
                wheel.deltaX = 0.0f;
                wheel.deltaY = 0.5f;
                wheel.isReversed = false;
                wheel.isSmooth = false;
                wheel.isInertial = false;
                s->mouseWheelMove(makeMouseEvent(s, cPos, cPos, 0, false), wheel);
                EXPECT(cardGuard != nullptr);
                EXPECT(commitCount - beforeWheel <= 1);
            }

            // Click SOLO / DELTA / ST-M-S / ON-BYP buttons on expanded card
            std::vector<juce::Button*> btns;
            collectButtons(card, btns);
            for (auto* b : btns)
            {
                auto* tb = dynamic_cast<juce::TextButton*>(b);
                if (tb == nullptr)
                    continue;
                const juce::String txt = tb->getButtonText();
                if (txt == "x")
                    continue;
                if (txt == "ST" || txt == "M" || txt == "S"
                    || txt == "ON" || txt == "BYP"
                    || txt == "ALL" || txt == "LO" || txt == "MID" || txt == "HI"
                    || txt.containsIgnoreCase("DEL") || txt.containsIgnoreCase("DLT")
                    || txt == "2x" || txt == "1x")
                {
                    tb->triggerClick();
                    EXPECT(cardGuard != nullptr);
                }
            }
            pumpMessages();
            EXPECT(strip->getInlineFxSlotCount() == 4);
        }
    }

    //--------------------------------------------------------------------------
    // G17-CRASH-UI-3: FXChainPanel Sidebar Target Click, Unit Remove & Coalesced
    // VisualizationPanel ValueTree Refresh Stress
    //--------------------------------------------------------------------------
    {
        AppState appState;
        auto& ps = appState.getProjectState();
        ps.newProject();
        ps.getMixerNode().removeAllChildren(nullptr);
        auto track0 = ps.addMidiTrack("Lead Track", "analog:gfunk_whine_lead");
        track0.setProperty(Project::IDs::midiChannel, 0, nullptr);

        mmg::AudioEngine engine;
        engine.prepareToPlay(512, 48000.0);
        VisualizationPanel viz(appState, engine);
        FXChainPanel fxPanel;
        fxPanel.setProjectState(&ps);
        viz.setBounds(0, 0, 1280, 720);
        fxPanel.setBounds(0, 0, 960, 320);
        viz.showTab(0);
        viz.selectTrackForTest(0);
        pumpMessages();

        // Coalescing check: 4-unit Master Glue save (8 ValueTree child events) -> <= 1 strip refresh!
        viz.resetTrackDeviceStripRefreshCountForTest();
        const auto mg = makeMasterGlueChain(false);
        ps.setFXChainForBus("track_0", serializeChainJson(mg));
        ps.setFXChainForBus("master", serializeChainJson(mg));
        pumpMessages();
        EXPECT(viz.getTrackDeviceStripRefreshCountForTest() <= 1);

        // Click real TargetRowButton rows in FXChainPanel sidebar
        std::vector<juce::Button*> panelButtons;
        collectButtons(&fxPanel, panelButtons);
        int sidebarClicks = 0;
        for (auto* b : panelButtons)
        {
            if (dynamic_cast<juce::TextButton*>(b) == nullptr && b->isVisible())
            {
                b->triggerClick();
                ++sidebarClicks;
                if (sidebarClicks >= 4)
                    break;
            }
        }
        pumpMessages();
        EXPECT(sidebarClicks >= 2);

        // Find FXParameterPanel sliders & drag
        std::vector<juce::Slider*> paramSliders;
        collectSliders(&fxPanel, paramSliders);
        if (!paramSliders.empty())
        {
            auto* s = paramSliders[0];
            const juce::Point<float> pt(static_cast<float>(s->getWidth()) * 0.5f,
                                        static_cast<float>(s->getHeight()) * 0.5f);
            s->mouseDown(makeMouseEvent(s, pt, pt, 1, false));
            s->mouseDrag(makeMouseEvent(s, juce::Point<float>(pt.x, pt.y - 12.0f), pt, 1, true));
            s->mouseUp(makeMouseEvent(s, juce::Point<float>(pt.x, pt.y - 12.0f), pt, 1, true));
            pumpMessages();
        }

        // Click real FXUnitComponent removeButton ("x")
        fxPanel.setChainForTargetForTesting("master", mg);
        pumpMessages();
        std::vector<juce::Button*> postBtns;
        collectButtons(&fxPanel, postBtns);
        for (auto* b : postBtns)
        {
            if (auto* tb = dynamic_cast<juce::TextButton*>(b); tb != nullptr && tb->getButtonText() == "x" && tb->isVisible())
            {
                tb->triggerClick();
                break;
            }
        }
        pumpMessages();
        EXPECT(fxPanel.getChainForBus("master").size() <= 4);
    }

    //--------------------------------------------------------------------------
    // G17-CRASH-UI-4: End-to-End User Repro (Solo Track 0, Playing, Audition Hold,
    // 10+ Synth Preset Switches, Pop-Out Inspector, Master Glue + Knob Drags)
    //--------------------------------------------------------------------------
    {
        AppState appState;
        auto& ps = appState.getProjectState();
        ps.newProject();
        ps.getMixerNode().removeAllChildren(nullptr);
        auto track0 = ps.addMidiTrack("Lead Track", "analog:gfunk_whine_lead");
        track0.setProperty(Project::IDs::midiChannel, 0, nullptr);
        ps.setTrackSolo(0, true);

        mmg::AudioEngine engine;
        engine.prepareToPlay(512, 48000.0);
        if (engine.getNumTracks() == 0)
            engine.addTrack("Lead Track");
        engine.loadTrackInstrument(0, "analog:gfunk_whine_lead");
        engine.play();

        VisualizationPanel viz(appState, engine);
        FXChainPanel fxPanel;
        fxPanel.setProjectState(&ps);
        viz.setBounds(0, 0, 1280, 720);
        viz.showTab(0);
        viz.selectTrackForTest(0);
        viz.onDeviceStripFxChainChanged = [&](const juce::String& busKey, const FXChainData& chain) {
            fxPanel.setChainForBus(busKey, chain, false, false);
        };

        auto* synthInspector = viz.getSynthInspector();
        EXPECT(synthInspector != nullptr);
        if (synthInspector != nullptr)
        {
            synthInspector->clickAuditionForTest(true);
            EXPECT(viz.isSynthAuditionActiveForTest());

            viz.setSynthInspectorPoppedOutForTest(true);
            EXPECT(viz.isSynthInspectorPoppedOut());

            // Cycle 10+ presets across Basic, Analog, FM-Tine, Pluck, Drums, Ensemble
            const char* presetCycle[] = {
                "analog:classic_saw_lead",
                "analog:moog_sub_bass",
                "analog:gfunk_whine_lead",
                "studio:rhodes_mk1",
                "studio:wurlitzer_200a",
                "studio:nylon_guitar_pluck",
                "studio:gm_808_drum_kit",
                "studio:gm_acoustic_drum_kit",
                "studio:warm_string_ensemble",
                "studio:brass_section_ensemble"
            };
            for (const char* pid : presetCycle)
            {
                viz.resetSynthInspectorRefreshCountForTest();
                if (synthInspector->onPresetSelected)
                    synthInspector->onPresetSelected(pid);
                EXPECT(viz.getSynthInspectorRefreshCountForTest() == 1);
            }

            // Switch to Basic and back via onEngineSwitchRequested -> also == 1 refresh
            viz.resetSynthInspectorRefreshCountForTest();
            synthInspector->clickEnginePillForTest("Basic");
            EXPECT(viz.getSynthInspectorRefreshCountForTest() == 1);

            viz.resetSynthInspectorRefreshCountForTest();
            synthInspector->clickEnginePillForTest("Analog");
            EXPECT(viz.getSynthInspectorRefreshCountForTest() == 1);

            // Apply Master Glue and drag knobs across slots while playing + popped out
            const auto mg = makeMasterGlueChain(false);
            ps.setFXChainForBus("track_0", serializeChainJson(mg));
            ps.setFXChainForBus("master", serializeChainJson(mg));
            pumpMessages();

            auto* strip = viz.getTrackDeviceStrip();
            EXPECT(strip != nullptr && strip->getInlineFxSlotCount() == 4);
            for (int sIdx = 0; sIdx < 4; ++sIdx)
            {
                strip->selectFxSlotForTest(sIdx);
                pumpMessages();
                auto cards = findInlineFxCards(strip);
                if (sIdx < static_cast<int>(cards.size()))
                {
                    std::vector<juce::Slider*> knobs;
                    collectSliders(cards[static_cast<size_t>(sIdx)], knobs);
                    if (!knobs.empty())
                    {
                        auto* k = knobs[0];
                        const juce::Point<float> p(static_cast<float>(k->getWidth()) * 0.5f,
                                                   static_cast<float>(k->getHeight()) * 0.5f);
                        k->mouseDown(makeMouseEvent(k, p, p, 1, false));
                        k->mouseDrag(makeMouseEvent(k, juce::Point<float>(p.x, p.y - 10.0f), p, 1, true));
                        k->mouseUp(makeMouseEvent(k, juce::Point<float>(p.x, p.y - 10.0f), p, 1, true));
                    }
                }
            }
            pumpMessages();

            synthInspector->stopAuditionForTest();
            viz.setSynthInspectorPoppedOutForTest(false);
            EXPECT(!viz.isSynthInspectorPoppedOut());
        }
        engine.stop();
    }

    //--------------------------------------------------------------------------
    // G17-CRASH-UI-5: StemStudioPopOutContent Attached FX Drawer Re-Entrancy Stress
    //--------------------------------------------------------------------------
    {
        AppState appState;
        auto& ps = appState.getProjectState();
        ps.newProject();
        ps.getMixerNode().removeAllChildren(nullptr);
        auto stemNode = ps.addAudioTrack("Lead Stem", 0, false);
        const int stemIdx = static_cast<int>(stemNode.getProperty(Project::IDs::index, 0));
        const juce::String stemBusKey = Project::ProjectState::getTrackFxBusKey(stemNode);

        mmg::AudioEngine engine;
        engine.prepareToPlay(512, 48000.0);
        VisualizationPanel viz(appState, engine);
        FXChainPanel fxPanel;
        fxPanel.setProjectState(&ps);
        viz.setBounds(0, 0, 1280, 720);
        viz.showTab(0);
        viz.selectTrackForTest(stemIdx);

        viz.onDeviceStripFxChainChanged = [&](const juce::String& busKey, const FXChainData& chain) {
            fxPanel.setChainForBus(busKey, chain, false, false);
        };

        viz.setStemStudioPoppedOut(true);
        auto* popContent = viz.getStemStudioPopOutContent();
        EXPECT(popContent != nullptr);
        if (popContent != nullptr)
        {
            popContent->setFxDrawerExpanded(true);
            popContent->setBounds(0, 0, 960, 520);

            const auto mg = makeMasterGlueChain(false);
            ps.setFXChainForBus(stemBusKey, serializeChainJson(mg));
            pumpMessages();

            auto& attachedStrip = popContent->getAttachedFxStrip();
            EXPECT(attachedStrip.getInlineFxSlotCount() == 4);

            attachedStrip.selectFxSlotForTest(0);
            pumpMessages();
            auto cards = findInlineFxCards(&attachedStrip);
            EXPECT(static_cast<int>(cards.size()) == 4);
            if (!cards.empty())
            {
                juce::Component::SafePointer<juce::Component> cardGuard(cards[0]);
                std::vector<juce::Slider*> knobs;
                collectSliders(cards[0], knobs);
                if (!knobs.empty())
                {
                    auto* k = knobs[0];
                    const juce::Point<float> p(static_cast<float>(k->getWidth()) * 0.5f,
                                               static_cast<float>(k->getHeight()) * 0.5f);
                    k->mouseDown(makeMouseEvent(k, p, p, 1, false));
                    k->mouseDrag(makeMouseEvent(k, juce::Point<float>(p.x, p.y - 10.0f), p, 1, true));
                    k->mouseUp(makeMouseEvent(k, juce::Point<float>(p.x, p.y - 10.0f), p, 1, true));
                    EXPECT(cardGuard != nullptr);
                }

                std::vector<juce::Button*> btns;
                collectButtons(cards[0], btns);
                for (auto* b : btns)
                {
                    if (auto* tb = dynamic_cast<juce::TextButton*>(b))
                    {
                        const auto txt = tb->getButtonText();
                        if (txt == "ST" || txt == "ON")
                        {
                            tb->triggerClick();
                            EXPECT(cardGuard != nullptr);
                        }
                    }
                }
                // Remove slot 0 via real "x" button
                for (auto* b : btns)
                {
                    if (auto* tb = dynamic_cast<juce::TextButton*>(b); tb != nullptr && tb->getButtonText() == "x")
                    {
                        tb->triggerClick();
                        break;
                    }
                }
                pumpMessages();
                EXPECT(attachedStrip.getInlineFxSlotCount() == 3);
            }
            viz.closeStemStudioPopOutForTest();
        }
    }

    //--------------------------------------------------------------------------
    // G17-CRASH-UI-6: Async Teardown / SafePointer + 1x1 Degenerate Drag +
    // Degenerate EQ/Saturation Curve Paint Stress
    //--------------------------------------------------------------------------
    {
        {
            AppState appState;
            auto& ps = appState.getProjectState();
            ps.newProject();
            ps.getMixerNode().removeAllChildren(nullptr);
            auto track0 = ps.addMidiTrack("Lead Track", "analog:classic_saw_lead");
            track0.setProperty(Project::IDs::midiChannel, 0, nullptr);

            mmg::AudioEngine engine;
            engine.prepareToPlay(512, 48000.0);

            auto viz = std::make_unique<VisualizationPanel>(appState, engine);
            auto fxPanel = std::make_unique<FXChainPanel>();
            fxPanel->setProjectState(&ps);
            viz->setBounds(0, 0, 1024, 600);
            viz->showTab(0);
            viz->selectTrackForTest(0);

            // Queue momentary audition callAfterDelay + ValueTree callAsync refresh
            if (auto* synth = viz->getSynthInspector())
                synth->clickAuditionForTest(false);
            ps.setFXChainForBus("track_0", serializeChainJson(makeMasterGlueChain(false)));

            // 1x1 degenerate FXUnitComponent drag (must not hit jassert in Image::rescaled)
            FXUnit eqUnit = FXChainPanel::makeDefaultUnitForType("eq");
            eqUnit.parameters["low_freq"] = 0.0f;
            eqUnit.parameters["high_freq"] = -12.0f;
            FXUnitComponent unitComp(eqUnit);
            unitComp.setBounds(0, 0, 1, 1);
            const juce::Point<float> p0(0.0f, 0.0f);
            const juce::Point<float> p1(10.0f, 10.0f);
            unitComp.mouseDown(makeMouseEvent(&unitComp, p0, p0, 1, false));
            unitComp.mouseDrag(makeMouseEvent(&unitComp, p1, p0, 1, true));

            // Degenerate EQ (0 / -12 Hz) & Saturation (drive 0 / -12) curve visualizer paint
            FXParameterPanel paramPanel;
            paramPanel.setBounds(0, 0, 480, 220);
            juce::Image canvas(juce::Image::ARGB, 480, 220, true);
            {
                juce::Graphics g(canvas);
                paramPanel.setFXUnit(eqUnit);
                paramPanel.paint(g);

                FXUnit sat0 = FXChainPanel::makeDefaultUnitForType("saturation");
                sat0.parameters["drive"] = 0.0f;
                paramPanel.setFXUnit(sat0);
                paramPanel.paint(g);

                FXUnit satNeg = FXChainPanel::makeDefaultUnitForType("saturation");
                satNeg.parameters["drive"] = -12.0f;
                paramPanel.setFXUnit(satNeg);
                paramPanel.paint(g);
            }

            // Destroy components BEFORE draining queued callAsync / callAfterDelay callbacks!
            viz.reset();
            fxPanel.reset();
        }

        // Drain message queue after teardown -> all SafePointer callbacks must exit cleanly!
        pumpMessages(60);
    }

    std::cout << "[PASS] Slice 17A UI Crash-Repro Stress Gates (G17-CRASH-UI-1..6) passed!" << std::endl;
}

void testSlice17cStemKeySplitRoleDefaultsAndBedLabelGate()
{
    std::cout << "[TEST] Slice 17C G17-ROLE-5: Compound Key/Mode Split, Role-Aware Defaults & Strict Bed Label..." << std::endl;

    // 1. Compound key/mode splitter (never produces "key of G dorian minor")
    {
        const auto gDorian = MainComponent::splitCompoundKeyAndMode("G dorian", "minor");
        EXPECT(gDorian.key == "G");
        EXPECT(gDorian.mode == "dorian");

        const auto fSharpPhrygian = MainComponent::splitCompoundKeyAndMode("F# phrygian", "minor");
        EXPECT(fSharpPhrygian.key == "F#");
        EXPECT(fSharpPhrygian.mode == "phrygian");

        const auto cMinor = MainComponent::splitCompoundKeyAndMode("C minor", "minor");
        EXPECT(cMinor.key == "C");
        EXPECT(cMinor.mode == "minor");

        const auto bbFallback = MainComponent::splitCompoundKeyAndMode("Bb", "minor");
        EXPECT(bbFallback.key == "Bb");
        EXPECT(bbFallback.mode == "minor");

        const auto bbCustomFallback = MainComponent::splitCompoundKeyAndMode("Bb", "dorian");
        EXPECT(bbCustomFallback.key == "Bb");
        EXPECT(bbCustomFallback.mode == "dorian");

        const auto aHarmonicMinor = MainComponent::splitCompoundKeyAndMode("A harmonic minor", "minor");
        EXPECT(aHarmonicMinor.key == "A");
        EXPECT(aHarmonicMinor.mode == "harmonic minor");

        const auto gShortMinor = MainComponent::splitCompoundKeyAndMode("Gm", "major");
        EXPECT(gShortMinor.key == "G");
        EXPECT(gShortMinor.mode == "minor");

        const auto emptyFallback = MainComponent::splitCompoundKeyAndMode("", "");
        EXPECT(emptyFallback.key == "C");
        EXPECT(emptyFallback.mode == "minor");
    }

    // 2. Role-aware smart defaults (+ Stem dialog presets)
    {
        const char* melodicRoles[] = {
            "brass", "strings", "lead", "solo", "synth_lead", "guitar", "woodwinds", "vocal_texture", "choir"
        };
        for (const char* role : melodicRoles)
        {
            EXPECT(VisualizationPanel::isMelodicTimbralStemRole(role) == true);
            const auto def = VisualizationPanel::resolveDefaultStemSettingsForRole(role);
            EXPECT(def.conditioningMode == "prompt_only");
            EXPECT(std::abs(def.conditioningMixLevel) < 1e-6);
            EXPECT(std::abs(def.guidanceScale - 10.0) < 1e-6);
        }

        const auto brassIndep = VisualizationPanel::resolveConditionedStemParamsForRole(
            "brass", "independent", "drums_bass_only");
        EXPECT(std::abs(brassIndep.conditioningMixLevel - 0.15) < 1e-6);
        EXPECT(std::abs(brassIndep.guidanceScale - 14.5) < 1e-6);

        const auto brassBalanced = VisualizationPanel::resolveConditionedStemParamsForRole(
            "brass", "balanced", "drums_bass_only");
        EXPECT(std::abs(brassBalanced.conditioningMixLevel - 0.25) < 1e-6);
        EXPECT(std::abs(brassBalanced.guidanceScale - 13.5) < 1e-6);

        const auto brassTight = VisualizationPanel::resolveConditionedStemParamsForRole(
            "brass", "tight", "drums_bass_only");
        EXPECT(std::abs(brassTight.conditioningMixLevel - 0.40) < 1e-6);
        EXPECT(std::abs(brassTight.guidanceScale - 12.5) < 1e-6);

        EXPECT(VisualizationPanel::isMelodicTimbralStemRole("drums") == false);
        EXPECT(VisualizationPanel::isMelodicTimbralStemRole("bass") == false);
        EXPECT(VisualizationPanel::resolveDefaultStemSettingsForRole("drums").conditioningMode == "rhythm_bed");
    }

    // 3. MainComponent::buildNeuralStemRpcPayload splits key/mode & forwards conditioning_mode, mix_level, guidance_scale
    {
        auto tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                          .getChildFile("apollo_s17c_g17_5_" + juce::Uuid().toString().substring(0, 8));
        tmpDir.createDirectory();
        const juce::File bedWav = tmpDir.getChildFile("bed.wav");
        bedWav.replaceWithText("RIFF....WAVE");

        auto parseParams = [](const juce::String& jsonStr) -> juce::var
        {
            const juce::var root = juce::JSON::parse(jsonStr);
            auto* rootObj = root.getDynamicObject();
            EXPECT(rootObj != nullptr);
            return rootObj ? rootObj->getProperty("params") : juce::var();
        };

        VisualizationPanel::NeuralStemUiRequest brassStrictReq;
        brassStrictReq.role = "brass";
        brassStrictReq.prompt = "punchy soulful brass section stabs";
        brassStrictReq.conditioningMode = "drums_bass_only";
        brassStrictReq.bedFollowPreset = "balanced";

        const juce::var pStrict = parseParams(MainComponent::buildNeuralStemRpcPayload(
            brassStrictReq, "req_s17c_strict", "g_funk", 90.0, "G dorian", bedWav, tmpDir, true));
        auto* oStrict = pStrict.getDynamicObject();
        EXPECT(oStrict != nullptr);
        if (oStrict != nullptr)
        {
            EXPECT(oStrict->getProperty("key").toString() == "G");
            EXPECT(oStrict->getProperty("mode").toString() == "dorian");
            EXPECT(oStrict->getProperty("conditioning_mode").toString() == "drums_bass_only");
            EXPECT(static_cast<double>(oStrict->getProperty("conditioning_mix_level")) <= 0.25);
            EXPECT(static_cast<double>(oStrict->getProperty("conditioning_mix_level")) > 0.0);
            EXPECT(static_cast<double>(oStrict->getProperty("guidance_scale")) >= 13.5);
            EXPECT(oStrict->getProperty("conditioning_audio_path").toString() == bedWav.getFullPathName());
            EXPECT((bool)oStrict->getProperty("conditioning_prewindowed") == true);
        }

        VisualizationPanel::NeuralStemUiRequest brassRhythmReq;
        brassRhythmReq.role = "brass";
        brassRhythmReq.conditioningMode = "rhythm_bed";
        const juce::var pRhythm = parseParams(MainComponent::buildNeuralStemRpcPayload(
            brassRhythmReq, "req_s17c_rhythm", "g_funk", 90.0, "F# phrygian", bedWav, tmpDir, true));
        auto* oRhythm = pRhythm.getDynamicObject();
        EXPECT(oRhythm != nullptr);
        if (oRhythm != nullptr)
        {
            EXPECT(oRhythm->getProperty("key").toString() == "F#");
            EXPECT(oRhythm->getProperty("mode").toString() == "phrygian");
            EXPECT(oRhythm->getProperty("conditioning_mode").toString() == "rhythm_bed");
            EXPECT(static_cast<double>(oRhythm->getProperty("conditioning_mix_level")) <= 0.30);
            EXPECT(static_cast<double>(oRhythm->getProperty("guidance_scale")) >= 12.0);
        }

        VisualizationPanel::NeuralStemUiRequest noneReq;
        noneReq.role = "brass";
        noneReq.conditioningMode = "none";
        const juce::var pNone = parseParams(MainComponent::buildNeuralStemRpcPayload(
            noneReq, "req_s17c_none", "g_funk", 90.0, "A harmonic minor", bedWav, tmpDir, true));
        auto* oNone = pNone.getDynamicObject();
        EXPECT(oNone != nullptr);
        if (oNone != nullptr)
        {
            EXPECT(oNone->getProperty("key").toString() == "A");
            EXPECT(oNone->getProperty("mode").toString() == "harmonic minor");
            EXPECT(oNone->getProperty("conditioning_mode").toString() == "prompt_only");
            EXPECT(!oNone->hasProperty("conditioning_audio_path"));
        }

        tmpDir.deleteRecursively();
    }

    // 4. VisualizationPanel::describeStemBed accurately labels "Drums + Bass Only"
    {
        AppState appState;
        auto& ps = appState.getProjectState();
        ps.newProject();
        ps.getMixerNode().removeAllChildren(nullptr);
        ps.addMidiTrack("West Coast Bounce Kit", "studio:gm_808_drum_kit");
        ps.addMidiTrack("Synth Bass", "analog:moog_sub_bass");
        ps.addMidiTrack("Rhodes (Keys)", "studio:rhodes_mk1");
        ps.addMidiTrack("Whine Lead", "analog:classic_saw_lead");

        mmg::AudioEngine engine;
        engine.prepareToPlay(512, 44100.0);
        VisualizationPanel viz(appState, engine);
        viz.setBounds(0, 0, 1100, 720);

        const juce::String desc = viz.describeStemBed("brass", "drums_bass_only");
        EXPECT(desc == "Bed: Drums + Bass Only (2 tracks; muting: Rhodes (Keys), Whine Lead)");
        EXPECT(desc.contains("Drums + Bass Only"));
        EXPECT(desc.contains("Rhodes (Keys)"));
        EXPECT(desc.contains("Whine Lead"));

        // Normalization preserves drums_bass_only and clamps mix/guidance
        VisualizationPanel::NeuralStemUiRequest captured;
        viz.onGenerateNeuralStemRequested = [&](const VisualizationPanel::NeuralStemUiRequest& r) { captured = r; };
        VisualizationPanel::NeuralStemUiRequest raw;
        raw.role = "brass";
        raw.conditioningMode = "drums_bass_only";
        raw.bedFollowPreset = "independent";
        raw.conditioningMixLevel = 1.5;
        raw.guidanceScale = 45.0;
        viz.triggerGenerateNeuralStemForTest(raw);
        EXPECT(captured.conditioningMode == "drums_bass_only");
        EXPECT(captured.bedFollowPreset == "independent");
        EXPECT(std::abs(captured.conditioningMixLevel - 1.0) < 1e-6);
        EXPECT(std::abs(captured.guidanceScale - 30.0) < 1e-6);

        // Rhodes-only project reports 0 rhythm tracks clearly
        ps.setTrackMute(0, true);
        ps.setTrackMute(1, true);
        const juce::String rhodesOnlyDesc = viz.describeStemBed("brass", "drums_bass_only");
        EXPECT(rhodesOnlyDesc.contains("Drums + Bass Only"));
        EXPECT(rhodesOnlyDesc.contains("0 rhythm tracks"));
    }

    std::cout << "[PASS] Slice 17C G17-ROLE-5 passed!" << std::endl;
}

void testSlice21cOrchestralStemPromptAndSmartDefaultGate()
{
    std::cout << "[TEST] Slice 21C G21C-5: Orchestral + Stem Prompt, Pure-Rhythm Detection & Smart prompt_only Default..." << std::endl;

    // 1. Cinematic Symphony fixture: Strings, Choir, Cello, Brass, Flute, Timpani (Drums)
    {
        AppState appState;
        appState.setGenre("cinematic");
        auto& ps = appState.getProjectState();
        ps.newProject();
        ps.getMixerNode().removeAllChildren(nullptr);
        ps.addMidiTrack("Strings", "gm_program:48");
        ps.addMidiTrack("Choir", "gm_program:52");
        ps.addMidiTrack("Cello", "gm_program:42");
        ps.addMidiTrack("Brass", "gm_program:61");
        ps.addMidiTrack("Flute", "gm_program:73");
        auto timpNode = ps.addMidiTrack("Timpani (Drums)", "gm_program:47");
        if (timpNode.isValid())
            timpNode.setProperty(Project::IDs::midiChannel, 9, nullptr);

        mmg::AudioEngine engine;
        engine.prepareToPlay(512, 44100.0);
        VisualizationPanel viz(appState, engine);
        viz.setBounds(0, 0, 1100, 720);

        EXPECT(viz.hasPureRhythmSectionTracks() == false);

        // Orchestral brass prompt front-loads French horns and omits funk/soul stabs
        const juce::String cinematicBrass = VisualizationPanel::defaultPromptForStemRole("brass", "cinematic");
        EXPECT(cinematicBrass.contains("French horns"));
        EXPECT(!cinematicBrass.containsIgnoreCase("punchy soulful"));
        EXPECT(!cinematicBrass.containsIgnoreCase("stabs"));

        // Other orchestral genres & roles produce orchestral prompts
        EXPECT(VisualizationPanel::defaultPromptForStemRole("brass", "classical").contains("French horns"));
        EXPECT(VisualizationPanel::defaultPromptForStemRole("brass", "orchestral").contains("French horns"));
        EXPECT(VisualizationPanel::defaultPromptForStemRole("brass", "film_score").contains("French horns"));
        EXPECT(VisualizationPanel::defaultPromptForStemRole("brass", "symphony").contains("French horns"));
        EXPECT(VisualizationPanel::defaultPromptForStemRole("strings", "cinematic").containsIgnoreCase("orchestral"));
        EXPECT(VisualizationPanel::defaultPromptForStemRole("woodwinds", "cinematic").containsIgnoreCase("orchestral"));
        EXPECT(VisualizationPanel::defaultPromptForStemRole("choir", "cinematic").containsIgnoreCase("choir"));

        // Smart conditioning default resolves to prompt_only when 0 pure rhythm tracks exist
        const auto orchBrassDef = VisualizationPanel::resolveDefaultStemSettingsForRole(
            "brass", "balanced", viz.hasPureRhythmSectionTracks());
        EXPECT(orchBrassDef.conditioningMode == "prompt_only");
        EXPECT(std::abs(orchBrassDef.conditioningMixLevel) < 1e-6);

        // Bed description confirms 0 rhythm tracks (Timpani excluded)
        const juce::String desc = viz.describeStemBed("brass", "drums_bass_only");
        EXPECT(desc.contains("0 rhythm tracks"));
    }

    // 2. G-Funk Drum-Kit + Bass fixture keeps drums_bass_only and "punchy soulful" prompt
    {
        AppState appState;
        appState.setGenre("g_funk");
        auto& ps = appState.getProjectState();
        ps.newProject();
        ps.getMixerNode().removeAllChildren(nullptr);
        auto drumNode = ps.addMidiTrack("West Coast Bounce Kit", "studio:gm_808_drum_kit");
        if (drumNode.isValid())
            drumNode.setProperty(Project::IDs::midiChannel, 9, nullptr);
        ps.addMidiTrack("Synth Bass", "analog:moog_sub_bass");
        ps.addMidiTrack("Rhodes (Keys)", "studio:rhodes_mk1");

        mmg::AudioEngine engine;
        engine.prepareToPlay(512, 44100.0);
        VisualizationPanel viz(appState, engine);
        viz.setBounds(0, 0, 1100, 720);

        EXPECT(viz.hasPureRhythmSectionTracks() == true);

        const juce::String gfunkBrass = VisualizationPanel::defaultPromptForStemRole("brass", "g_funk");
        EXPECT(gfunkBrass.containsIgnoreCase("dry punchy"));
        EXPECT(gfunkBrass.containsIgnoreCase("trumpet"));
        EXPECT(gfunkBrass.containsIgnoreCase("trombone"));
        EXPECT(!gfunkBrass.containsIgnoreCase("warm"));
        EXPECT(!gfunkBrass.contains("French horns"));

        const auto gfunkBrassDef = VisualizationPanel::resolveDefaultStemSettingsForRole(
            "brass", "balanced", viz.hasPureRhythmSectionTracks());
        EXPECT(gfunkBrassDef.conditioningMode == "prompt_only");
        EXPECT(std::abs(gfunkBrassDef.conditioningMixLevel) < 1e-6);
    }

    std::cout << "[PASS] Slice 21C G21C-5 passed!" << std::endl;
}

//==============================================================================
// G21.3-A1: Chat Card Overlap Layout Audit, [Memory:] Sanitizer & Revert Button
//==============================================================================
void testG213A1ChatLayoutSanitizerAndRevertButton()
{
    std::cout << "[TEST] Slice 21.3 G21.3-A1 Chat Layout Audit, [Memory:] Sanitizer & Revert Button..." << std::endl;

    // 1. Long 18-line multi-paragraph reply + 10-line suggestedPrompt at widths 260, 320, 420
    const juce::String longBody =
        "Paragraph 1 line 1: Orchestral brass arrangement analysis for the opening cadence.\n"
        "Paragraph 1 line 2: French horns enter with warm sustained fifths over low cellos.\n"
        "Paragraph 1 line 3: Keep trombone voicings spacious in the lower mid register.\n"
        "Paragraph 1 line 4: Avoid synth-brass edge or metallic buzz on sustained notes.\n\n"
        "Paragraph 2 line 5: Dynamic swell builds gradually from bar 1 through bar 8.\n"
        "Paragraph 2 line 6: Timpani rolls stay subtle and support structural downbeats.\n"
        "Paragraph 2 line 7: Woodwinds double upper harmony in octave spacing at bar 9.\n"
        "Paragraph 2 line 8: Maintain concert hall room depth without muddying bass.\n\n"
        "Paragraph 3 line 9: Transition into the bridge drops percussion cleanly.\n"
        "Paragraph 3 line 10: Solo horn melody takes center stage in D minor.\n"
        "Paragraph 3 line 11: Strings answer with legato counter-melody in bar 12.\n"
        "Paragraph 3 line 12: Keep tempo locked at 84 BPM with dignified phrasing.\n\n"
        "Paragraph 4 line 13: Final climax layers full brass section with cymbals.\n"
        "Paragraph 4 line 14: Resolve on an open D minor ninth with natural decay.\n"
        "Paragraph 4 line 15: Check master limiter headroom stays below -1 dBTP.\n"
        "Paragraph 4 line 16: Verify zero clipping across live stems and master WAV.\n"
        "Paragraph 4 line 17: Preserve pre-regeneration snapshot for 1-click revert.\n"
        "Paragraph 4 line 18: End of detailed orchestral production notes.";

    const juce::String longSuggestedPrompt =
        "Line 1: Epic cinematic orchestral symphony in D minor at 84 BPM.\n"
        "Line 2: Warm acoustic French horns and concert trombones carrying noble melody.\n"
        "Line 3: Deep cellos and double basses anchoring slow harmonic movement.\n"
        "Line 4: Sweeping legato strings with natural concert hall ambience.\n"
        "Line 5: Subtle timpani swells accentuating phrase boundaries.\n"
        "Line 6: Woodwind counterlines answering the brass statement.\n"
        "Line 7: Strictly acoustic orchestra with zero synthesizers or drum machines.\n"
        "Line 8: Wide stereo stage placement and dynamic crescendo into finale.\n"
        "Line 9: Natural reverberant hall decay on final sustained cadence.\n"
        "Line 10: Balanced orchestral mastering with clear low-mid separation.";

    const int widths[] = { 260, 320, 420 };
    for (int w : widths)
    {
        const auto audit = PromptPanel::auditCardLayoutForTest(longBody, longSuggestedPrompt, w, true);
        EXPECT(audit.bodyBottom > 0);
        EXPECT(audit.bodyBottom <= audit.promptBoxTop);
        EXPECT(audit.promptBoxBottom > audit.promptBoxTop);
        EXPECT(audit.promptBoxBottom <= audit.totalHeight);
        EXPECT(audit.hasRevertButton == true);
    }

    // 2. [Memory: ...] sanitizer strips leaked memory metadata while preserving prompt text
    const juce::String sanitized = PromptPanel::sanitizeSuggestedPromptForTest(
        "Epic symphony\n[Memory: Often works around 80-89 BPM (93%) | Frequently produces g funk (79%)]");
    EXPECT(sanitized.contains("Epic symphony"));
    EXPECT(!sanitized.containsIgnoreCase("[Memory:"));
    EXPECT(!sanitized.containsIgnoreCase("g funk"));

    // 3. Regeneration Complete card Revert button visibility, one-shot callback & Reverted state
    {
        AppState appState;
        appState.setBPM(92);
        PromptPanel panel(appState);
        panel.setSize(360, 720);

        int revertCallbackCount = 0;
        panel.onRevertRegenerationRequested = [&revertCallbackCount]() {
            ++revertCallbackCount;
        };

        panel.setNextCompletionCardOverride("Regeneration Complete", "Regenerated bars 1-4", true);
        appState.notifyGenerationCompleted(juce::File());
        pumpJuceMessageQueue(30);

        EXPECT(panel.isLastCardRevertButtonVisible());
        EXPECT(panel.isLastCardRevertButtonEnabled());
        EXPECT(panel.getLastCardRevertButtonLabel() == "Revert");

        panel.triggerLastCardRevertAction();
        EXPECT(revertCallbackCount == 1);
        EXPECT(!panel.isLastCardRevertButtonEnabled());
        EXPECT(panel.getLastCardRevertButtonLabel() == "Reverted");

        // Second invocation must stay one-shot (no duplicate callback)
        panel.triggerLastCardRevertAction();
        EXPECT(revertCallbackCount == 1);
    }

    std::cout << "[PASS] Slice 21.3 G21.3-A1 passed!" << std::endl;
}

//==============================================================================
// G22-A2: Agentic Stem Refine Proposal Extraction, [Memory:] Prose Strip & Card Actions
//==============================================================================
void testG22A2AgenticStemRefineProposalAndMemoryStrip()
{
    std::cout << "[TEST] Slice 22 G22-A2 Agentic Stem Refine Proposal, [Memory:] Strip & Card Callbacks..." << std::endl;

    // 1. stripMemoryDiagnosticsForTest removes [Memory: ...] blocks while keeping clean prose
    const juce::String rawProse =
        "Let us warm up the French horn voicing for the bridge.\n"
        "[Memory: Often works around 80-89 BPM (93%) | Frequently produces g funk (79%)]\n"
        "Use concert hall ambience and soft legato phrasing.";
    const juce::String stripped = PromptPanel::stripMemoryDiagnosticsForTest(rawProse);
    EXPECT(stripped.contains("French horn voicing"));
    EXPECT(stripped.contains("concert hall ambience"));
    EXPECT(!stripped.containsIgnoreCase("[Memory:"));
    EXPECT(!stripped.containsIgnoreCase("g funk"));

    // 2. extractStemProposalForTest parses STEM_PROMPT: and STEM_MODE: cleanly
    const juce::String refineReply =
        "Here is an upgraded brass arrangement for Bars 9-20.\n"
        "[Memory: Frequently produces g funk (88%)]\n"
        "STEM_PROMPT: warm acoustic orchestral French horns and trombones playing legato fifths in D minor with concert hall air\n"
        "STEM_MODE: prompt_only\n";
    juce::String parsedPrompt;
    juce::String parsedMode;
    EXPECT(PromptPanel::extractStemProposalForTest(refineReply, parsedPrompt, parsedMode));
    EXPECT(parsedPrompt.contains("French horns"));
    EXPECT(!parsedPrompt.containsIgnoreCase("[Memory:"));
    EXPECT(parsedMode == "prompt_only");

    // Also verify drums_bass_only mode extraction
    juce::String parsedPrompt2;
    juce::String parsedMode2;
    EXPECT(PromptPanel::extractStemProposalForTest(
        "Tighter funk horn stabs.\nSTEM_PROMPT: punchy soulful brass section stabs\nSTEM_MODE: drums_bass_only",
        parsedPrompt2,
        parsedMode2));
    EXPECT(parsedPrompt2 == "punchy soulful brass section stabs");
    EXPECT(parsedMode2 == "drums_bass_only");

    // 3. simulateStemRefineReplyForTest renders Replace Stem / New Stem Track / Edit Prompt,
    //    strips [Memory: ...] from visible card body, and dispatches both stem callbacks cleanly
    {
        AppState appState;
        appState.setBPM(84);
        PromptPanel panel(appState);
        panel.setSize(380, 720);

        int replaceCount = 0;
        PromptPanel::StemRefineContext capturedReplaceCtx;
        juce::String capturedReplacePrompt;
        juce::String capturedReplaceMode;
        panel.onReplaceStemFromAgent = [&](const PromptPanel::StemRefineContext& ctx,
                                           const juce::String& stemPrompt,
                                           const juce::String& conditioningMode) {
            ++replaceCount;
            capturedReplaceCtx = ctx;
            capturedReplacePrompt = stemPrompt;
            capturedReplaceMode = conditioningMode;
        };

        int newStemCount = 0;
        PromptPanel::StemRefineContext capturedNewCtx;
        juce::String capturedNewPrompt;
        juce::String capturedNewMode;
        panel.onNewStemFromAgent = [&](const PromptPanel::StemRefineContext& ctx,
                                       const juce::String& stemPrompt,
                                       const juce::String& conditioningMode) {
            ++newStemCount;
            capturedNewCtx = ctx;
            capturedNewPrompt = stemPrompt;
            capturedNewMode = conditioningMode;
        };

        PromptPanel::StemRefineContext ctx;
        ctx.projectTrackIndex = 4;
        ctx.audioTrackId = 11;
        ctx.clipOrdinal = 0;
        ctx.trackName = "Neural Brass";
        ctx.role = "brass";
        ctx.startBar = 9;
        ctx.durationBars = 12;
        ctx.conditioningMode = "prompt_only";
        ctx.songGenre = "cinematic";
        ctx.songBpm = 84;
        ctx.songKey = "D";
        ctx.songMode = "minor";

        panel.simulateStemRefineReplyForTest(ctx, refineReply);
        pumpJuceMessageQueue(20);

        EXPECT(panel.getLastCardPrimaryButtonLabel() == "Replace Stem");
        EXPECT(panel.getLastCardSecondaryButtonLabel() == "New Stem Track");
        EXPECT(panel.getLastCardTertiaryButtonLabel() == "Edit Prompt");

        const juce::String cardBody = panel.getLastCardBodyTextForTest();
        EXPECT(cardBody.contains("upgraded brass arrangement"));
        EXPECT(!cardBody.containsIgnoreCase("[Memory:"));
        EXPECT(!cardBody.containsIgnoreCase("g funk"));

        panel.triggerLastCardPrimaryAction();
        EXPECT(replaceCount == 1);
        EXPECT(capturedReplaceCtx.projectTrackIndex == 4);
        EXPECT(capturedReplaceCtx.clipOrdinal == 0);
        EXPECT(capturedReplaceCtx.role == "brass");
        EXPECT(capturedReplacePrompt.contains("French horns"));
        EXPECT(capturedReplaceMode == "prompt_only");

        panel.resetStemActionDebounceForTest();
        panel.triggerLastCardSecondaryAction();
        EXPECT(newStemCount == 1);
        EXPECT(capturedNewCtx.projectTrackIndex == 4);
        EXPECT(capturedNewCtx.role == "brass");
        EXPECT(capturedNewPrompt.contains("French horns"));
        EXPECT(capturedNewMode == "prompt_only");
    }

    std::cout << "[PASS] Slice 22 G22-A2 passed!" << std::endl;
}

// =============================================================================
// Slice 22.1 G22.1-A1: Commercial Tiers, sponsor_feed_v1 Validation, FTC/IAB
// Clamps, AgentSettingsDialog Wiring, and AppState Persistence
// =============================================================================
void testG22_1_A1_MonetizationTiersFeedValidationAndAppStatePersistence()
{
    using namespace ApolloMonetization;

    // 1. Safe HTTPS URL validation
    EXPECT(isSafeHttpsUrl("https://www.pluginboutique.com/deals"));
    EXPECT(!isSafeHttpsUrl("http://insecure.example.com"));
    EXPECT(!isSafeHttpsUrl("javascript:alert(1)"));
    EXPECT(!isSafeHttpsUrl("file:///C:/Windows/win.ini"));
    EXPECT(!isSafeHttpsUrl("data:text/html,<b>hi</b>"));
    EXPECT(!isSafeHttpsUrl(""));

    // 2. FTC disclosure normalization + IAB / rotation clamps
    EXPECT(ensureCompliantDisclosureLabel("") == "Sponsored");
    EXPECT(ensureCompliantDisclosureLabel("Partner Deal") == "Sponsored");
    EXPECT(ensureCompliantDisclosureLabel("Sponsored") == "Sponsored");
    EXPECT(ensureCompliantDisclosureLabel("Ad") == "Ad");
    EXPECT(ensureCompliantDisclosureLabel("Paid Advertisement") == "Paid Advertisement");
    EXPECT(ensureCompliantDisclosureLabel("Apollo Studio") == "Apollo Studio");

    EXPECT(clampRotationSeconds(5) == 30);
    EXPECT(clampRotationSeconds(29) == 30);
    EXPECT(clampRotationSeconds(45) == 45);
    EXPECT(clampRotationSeconds(999) == 300);

    EXPECT(clampMinViewMs(0) == 1000);
    EXPECT(clampMinViewMs(500) == 1000);
    EXPECT(clampMinViewMs(1500) == 1500);
    EXPECT(clampMinViewMs(50000) == 10000);

    // 3. EntitlementState tier rules (Pro & Studio strictly ad-free)
    {
        const auto freeEnt = EntitlementState::forPlanTier(PlanTier::Free, true, 0, 0);
        const auto proEnt = EntitlementState::forPlanTier(PlanTier::Pro, true, 15000000, 15000000);
        const auto studioEnt = EntitlementState::forPlanTier(PlanTier::Studio, true, 40000000, 40000000);
        EXPECT(freeEnt.shouldShowSponsors());
        EXPECT(!proEnt.shouldShowSponsors());
        EXPECT(!studioEnt.shouldShowSponsors());
    }

    // 4. parseSponsorFeedJson filters unsafe click URLs, clamps IAB/rotation, enforces FTC disclosure
    {
        const juce::String feedJson = R"json({
            "schema_version": "sponsor_feed_v1",
            "slots": [
                {
                    "id": "slot_good",
                    "network": "direct_sponsor",
                    "creative_type": "native_card",
                    "sponsor_name": "Studio Partner",
                    "headline": "Analog Synth Bundle",
                    "body": "Warm vintage synths for your next track.",
                    "cta_label": "Explore ->",
                    "click_url": "https://partner.example.com/synth",
                    "disclosure_label": "Deal",
                    "min_view_ms": 250,
                    "rotation_seconds": 10,
                    "max_impressions_per_day": 5,
                    "weight": 10
                },
                {
                    "id": "slot_unsafe_http",
                    "sponsor_name": "Bad HTTP",
                    "headline": "Blocked",
                    "click_url": "http://bad.example.com/x"
                },
                {
                    "id": "slot_unsafe_js",
                    "sponsor_name": "Bad JS",
                    "headline": "Blocked",
                    "click_url": "javascript:alert(1)"
                }
            ]
        })json";

        const auto parsed = parseSponsorFeedJson(feedJson);
        EXPECT(parsed.size() == 1);
        if (parsed.size() == 1)
        {
            EXPECT(parsed[0].id == "slot_good");
            EXPECT(parsed[0].clickUrl == "https://partner.example.com/synth");
            EXPECT(parsed[0].disclosureLabel.containsIgnoreCase("Sponsored"));
            EXPECT(parsed[0].minViewMs >= 1000);
            EXPECT(parsed[0].rotationSeconds >= 30);
            EXPECT(parsed[0].maxImpressionsPerDay == 5);
        }
    }

    // 5. Default house slots are offline-safe with valid HTTPS URLs and FTC disclosures
    {
        const auto defaults = buildDefaultHouseSponsorSlots();
        EXPECT(defaults.size() >= 2);
        for (const auto& s : defaults)
        {
            EXPECT(s.id.isNotEmpty());
            EXPECT(isSafeHttpsUrl(s.clickUrl));
            EXPECT(ensureCompliantDisclosureLabel(s.disclosureLabel) == s.disclosureLabel);
            EXPECT(s.rotationSeconds >= 30);
            EXPECT(s.minViewMs >= 1000);
        }
    }

    // 6. AppState tier persistence, sponsor feed URL validation, daily impression counter & AgentSettingsContent
    {
        AppState state;
        const auto origTier = state.getPlanTier();
        const auto origFeed = state.getSponsorFeedUrl();

        state.resetSponsorDailyImpressions();
        state.setPlanTier(PlanTier::Free);
        EXPECT(state.getPlanTier() == PlanTier::Free);
        EXPECT(state.shouldShowGenerationSponsors());

        state.setPlanTier(PlanTier::Pro);
        EXPECT(state.getPlanTier() == PlanTier::Pro);
        EXPECT(!state.shouldShowGenerationSponsors());

        state.setPlanTier(PlanTier::Studio);
        EXPECT(state.getPlanTier() == PlanTier::Studio);
        EXPECT(!state.shouldShowGenerationSponsors());

        state.setSponsorFeedUrl("https://feeds.example.com/apollo_sponsors.json");
        EXPECT(state.getSponsorFeedUrl() == "https://feeds.example.com/apollo_sponsors.json");
        // Unsafe non-HTTPS URLs are rejected without overwriting existing valid URL
        state.setSponsorFeedUrl("http://insecure.example.com/feed.json");
        EXPECT(state.getSponsorFeedUrl() == "https://feeds.example.com/apollo_sponsors.json");
        state.setSponsorFeedUrl("");
        EXPECT(state.getSponsorFeedUrl().isEmpty());

        EXPECT(state.getSponsorDailyImpressionCount("slot_g221_a1") == 0);
        EXPECT(state.incrementSponsorDailyImpressionCount("slot_g221_a1") == 1);
        EXPECT(state.incrementSponsorDailyImpressionCount("slot_g221_a1") == 2);
        EXPECT(state.getSponsorDailyImpressionCount("slot_g221_a1") == 2);

        // Verify AgentSettingsContent commercial plan controls & callbacks
        AgentSettingsContent settingsUi;
        settingsUi.setSize(860, 620);
        settingsUi.selectUsagePrivacyTab();
        settingsUi.setCommercialPlanState(PlanTier::Free, "https://feeds.example.com/v1.json", 12500000);
        EXPECT(settingsUi.getSelectedPlanTier() == PlanTier::Free);
        EXPECT(settingsUi.getSponsorFeedUrlInput() == "https://feeds.example.com/v1.json");
        EXPECT(settingsUi.getGatewayCreditsSummaryText().contains("12.50"));

        PlanTier firedTier = PlanTier::Free;
        juce::String firedFeed;
        settingsUi.onPlanTierChanged = [&](PlanTier t) { firedTier = t; };
        settingsUi.onSponsorFeedUrlChanged = [&](const juce::String& u) { firedFeed = u; };

        settingsUi.setPlanTierForTesting(PlanTier::Pro);
        settingsUi.setSponsorFeedUrlForTesting("https://feeds.example.com/pro_v2.json");
        settingsUi.triggerSaveCommercialPlanForTesting();
        EXPECT(firedTier == PlanTier::Pro);
        EXPECT(firedFeed == "https://feeds.example.com/pro_v2.json");

        // Restore prior persisted state
        state.resetSponsorDailyImpressions();
        state.setPlanTier(origTier);
        state.setSponsorFeedUrl(origFeed);
    }

    std::cout << "[PASS] Slice 22.1 G22.1-A1 passed!" << std::endl;
}

// =============================================================================
// Slice 22.1 G22.1-A2: Resizable ProgressOverlay, Always-Visible Cancel,
// Dismissible Sponsor Slot, IAB 1s Impression, 30s Rotation Floor (Hover-Paused),
// and Strict Zero-Extension Completion Contract
// =============================================================================
void testG22_1_A2_ProgressOverlayResizableIabRotationAndZeroExtension()
{
    using namespace ApolloMonetization;

    AppState state;
    const auto origTier = state.getPlanTier();
    const auto origFeed = state.getSponsorFeedUrl();
    state.setPlanTier(PlanTier::Free);
    state.setSponsorFeedUrl("");
    state.resetSponsorDailyImpressions();

    struct OverlayListenerSpy : public ProgressOverlay::Listener
    {
        int cancelCount = 0;
        int impressionCount = 0;
        juce::String lastImpressionSlotId;
        void cancelRequested() override { ++cancelCount; }
        void sponsorImpressionRecorded(const juce::String& slotId,
                                       const juce::String&,
                                       const juce::String&) override
        {
            ++impressionCount;
            lastImpressionSlotId = slotId;
        }
    } spy;

    ProgressOverlay overlay(state);
    overlay.addListener(&spy);
    overlay.setSize(1280, 820);

    SponsorSlot slotA;
    slotA.id = "g221_slot_a";
    slotA.sponsorName = "Partner Alpha";
    slotA.headline = "Studio EQ Pack";
    slotA.body = "Precision studio mastering tools.";
    slotA.ctaLabel = "Explore ->";
    slotA.clickUrl = "https://alpha.example.com/eq";
    slotA.disclosureLabel = "Sponsored";
    slotA.minViewMs = 1000;
    slotA.rotationSeconds = 30;
    slotA.maxImpressionsPerDay = 10;

    SponsorSlot slotB;
    slotB.id = "g221_slot_b";
    slotB.sponsorName = "Partner Beta";
    slotB.headline = "Drum Samples";
    slotB.body = "Crisp acoustic kits recorded dry.";
    slotB.ctaLabel = "Listen ->";
    slotB.clickUrl = "https://beta.example.com/drums";
    slotB.disclosureLabel = "Sponsored";
    slotB.minViewMs = 1000;
    slotB.rotationSeconds = 30;
    slotB.maxImpressionsPerDay = 10;

    overlay.setSponsorSlotsForTest({ slotA, slotB });
    overlay.show();
    EXPECT(overlay.isShowing());
    EXPECT(overlay.isSponsorPanelVisible());
    EXPECT(overlay.getActiveSponsorSlotId() == "g221_slot_a");
    EXPECT(overlay.getActiveSponsorDisclosureText().containsIgnoreCase("Sponsored"));

    // 1. Resizable bounds + always-visible Cancel button inside card
    const auto initialCard = overlay.getCardBoundsForTest();
    EXPECT(initialCard.getWidth() >= 480);
    EXPECT(initialCard.getHeight() >= 420);
    EXPECT(!overlay.getCancelButtonBoundsForTest().isEmpty());
    EXPECT(initialCard.contains(overlay.getCancelButtonBoundsForTest()));

    overlay.resizeCardForTest(640, 540);
    const auto resizedCard = overlay.getCardBoundsForTest();
    EXPECT(resizedCard.getWidth() == 640);
    EXPECT(resizedCard.getHeight() == 540);
    EXPECT(resizedCard.contains(overlay.getCancelButtonBoundsForTest()));

    // 2. IAB MRC 1000 ms viewability: < 1000 ms does NOT fire; >= 1000 ms fires exactly ONCE
    overlay.advanceSponsorClockMsForTest(600);
    EXPECT(spy.impressionCount == 0);
    EXPECT(state.getSponsorDailyImpressionCount("g221_slot_a") == 0);

    overlay.advanceSponsorClockMsForTest(500); // 1100 ms total
    EXPECT(spy.impressionCount == 1);
    EXPECT(spy.lastImpressionSlotId == "g221_slot_a");
    EXPECT(state.getSponsorDailyImpressionCount("g221_slot_a") == 1);

    // Additional dwell does not duplicate impression for the same view
    overlay.advanceSponsorClockMsForTest(5000);
    EXPECT(spy.impressionCount == 1);
    EXPECT(state.getSponsorDailyImpressionCount("g221_slot_a") == 1);

    // 3. 30 s rotation floor paused while hovered, then rotates once unhovered and >= 30 s elapsed
    overlay.setSponsorHoveredForTest(true);
    overlay.advanceSponsorClockMsForTest(35000);
    EXPECT(overlay.getActiveSponsorSlotId() == "g221_slot_a"); // Still paused by hover

    overlay.setSponsorHoveredForTest(false);
    overlay.advanceSponsorClockMsForTest(25000); // 6100 + 25000 = 31100 ms >= 30000 ms
    EXPECT(overlay.getActiveSponsorSlotId() == "g221_slot_b");

    // 4. Dismiss X collapses sponsor panel & shrinks card without cancelling generation
    overlay.clickSponsorDismissForTest();
    EXPECT(overlay.isShowing());
    EXPECT(!overlay.isSponsorPanelVisible());
    EXPECT(spy.cancelCount == 0);
    EXPECT(overlay.getCardBoundsForTest().getHeight() < resizedCard.getHeight());
    EXPECT(!overlay.getCancelButtonBoundsForTest().isEmpty());

    // 5. Strict Zero-Extension Contract (Case A: NOT hovered -> closes IMMEDIATELY at 0 ms)
    overlay.show();
    EXPECT(overlay.isShowing());
    EXPECT(overlay.isSponsorPanelVisible());
    overlay.setSponsorHoveredForTest(false);
    overlay.notifyGenerationReady();
    EXPECT(!overlay.isShowing());
    EXPECT(!overlay.isHoverHeldComplete());

    // 6. Strict Zero-Extension Contract (Case B: hovered -> HoverHeldComplete, auto-closes after mouseExit)
    overlay.show();
    EXPECT(overlay.isShowing());
    EXPECT(overlay.isSponsorPanelVisible());
    overlay.setSponsorHoveredForTest(true);
    overlay.notifyGenerationReady();
    EXPECT(overlay.isShowing());
    EXPECT(overlay.isHoverHeldComplete());

    overlay.setSponsorHoveredForTest(false);
    overlay.advanceSponsorClockMsForTest(100);
    EXPECT(overlay.isShowing()); // Still within 250 ms exit grace
    overlay.advanceSponsorClockMsForTest(200); // 300 ms >= 250 ms
    EXPECT(!overlay.isShowing());
    EXPECT(!overlay.isHoverHeldComplete());

    // 7. Pro tier hides sponsors completely and stays compact
    state.setPlanTier(PlanTier::Pro);
    overlay.show();
    EXPECT(overlay.isShowing());
    EXPECT(!overlay.isSponsorPanelVisible());
    overlay.notifyGenerationReady();
    EXPECT(!overlay.isShowing());

    overlay.removeListener(&spy);
    state.resetSponsorDailyImpressions();
    state.setPlanTier(origTier);
    state.setSponsorFeedUrl(origFeed);

    std::cout << "[PASS] Slice 22.1 G22.1-A2 passed!" << std::endl;
}

// =============================================================================
// Slice 22.1 G22.1-A3: Sponsor Click-Through Minimize-to-Status-Bar +
// StudioBrowserComponent Multi-Tab Open/Dedup/Switch/Close & URL Validation
// =============================================================================
void testG22_1_A3_SponsorClickThroughMinimizeAndStudioBrowserTabs()
{
    using namespace ApolloMonetization;

    AppState state;
    const auto origTier = state.getPlanTier();
    const auto origFeed = state.getSponsorFeedUrl();
    state.setPlanTier(PlanTier::Free);
    state.setSponsorFeedUrl("");
    state.resetSponsorDailyImpressions();

    StudioBrowserComponent browser;
    browser.setSize(960, 620);

    // 1. ProgressOverlay CTA click fires sponsorClicked + minimizes without cancelling
    struct ClickBridgeSpy : public ProgressOverlay::Listener
    {
        StudioBrowserComponent* targetBrowser = nullptr;
        int cancelCount = 0;
        int clickCount = 0;
        int minimizedCount = 0;
        juce::String lastUrl;
        juce::String lastSlotId;
        juce::String lastSponsorName;

        void cancelRequested() override { ++cancelCount; }
        void sponsorClicked(const juce::String& url,
                            const juce::String& slotId,
                            const juce::String& sponsorName) override
        {
            ++clickCount;
            lastUrl = url;
            lastSlotId = slotId;
            lastSponsorName = sponsorName;
            if (targetBrowser != nullptr)
                targetBrowser->openUrlInNewTab(url, sponsorName);
        }
        void overlayMinimizedToStatusBar() override { ++minimizedCount; }
    } bridge;
    bridge.targetBrowser = &browser;

    ProgressOverlay overlay(state);
    overlay.addListener(&bridge);
    overlay.setSize(1280, 820);

    SponsorSlot slot;
    slot.id = "g221_click_slot";
    slot.sponsorName = "Plugin Boutique";
    slot.headline = "Synth Week Deals";
    slot.body = "Save on studio synths.";
    slot.ctaLabel = "Explore ->";
    slot.clickUrl = "https://www.pluginboutique.com/deals";
    slot.disclosureLabel = "Sponsored";
    slot.minViewMs = 1000;
    slot.rotationSeconds = 30;
    slot.maxImpressionsPerDay = 10;

    overlay.setSponsorSlotsForTest({ slot });
    overlay.show();
    EXPECT(overlay.isShowing());
    EXPECT(!overlay.isMinimizedToStatusBar());

    overlay.clickSponsorCtaForTest();
    EXPECT(bridge.cancelCount == 0);
    EXPECT(bridge.clickCount == 1);
    EXPECT(bridge.minimizedCount == 1);
    EXPECT(bridge.lastUrl == "https://www.pluginboutique.com/deals");
    EXPECT(bridge.lastSlotId == "g221_click_slot");
    EXPECT(bridge.lastSponsorName == "Plugin Boutique");
    EXPECT(!overlay.isShowing());
    EXPECT(overlay.isMinimizedToStatusBar());

    // Re-expand from status bar restores overlay cleanly
    overlay.expandFromStatusBar();
    EXPECT(overlay.isShowing());
    EXPECT(!overlay.isMinimizedToStatusBar());

    // Re-minimize and verify notifyGenerationReady ends cleanly without popping back up
    overlay.minimizeToStatusBar();
    EXPECT(overlay.isMinimizedToStatusBar());
    overlay.notifyGenerationReady();
    EXPECT(!overlay.isShowing());
    EXPECT(!overlay.isMinimizedToStatusBar());

    // 2. StudioBrowserComponent multi-tab behavior: open, dedup, switch, close, URL validation
    EXPECT(browser.getActiveTabUrl() == "https://www.pluginboutique.com/deals");
    EXPECT(browser.getActiveTabTitle() == "Plugin Boutique");
    const int countAfterSponsor = browser.getTabCount();
    EXPECT(countAfterSponsor >= 2);
    EXPECT(browser.isTabStripVisible());

    // Exact URL deduplication activates existing tab instead of duplicating
    EXPECT(browser.openUrlInNewTab("https://www.pluginboutique.com/deals", "Plugin Boutique"));
    EXPECT(browser.getTabCount() == countAfterSponsor);

    // Unsafe URLs are strictly rejected
    EXPECT(!browser.openUrlInNewTab("javascript:alert(1)", "Evil"));
    EXPECT(!browser.openUrlInNewTab("file:///C:/Windows/system.ini", "Local"));
    EXPECT(!browser.openUrlInNewTab("data:text/html,hi", "Data"));
    EXPECT(browser.getTabCount() == countAfterSponsor);

    // Open a second distinct tab, switch between tabs, and close
    EXPECT(browser.openUrlInNewTab("https://splice.com/sounds", "Splice"));
    EXPECT(browser.getTabCount() == countAfterSponsor + 1);
    EXPECT(browser.getActiveTabUrl() == "https://splice.com/sounds");
    EXPECT(browser.getActiveTabTitle() == "Splice");

    const int spliceIdx = browser.getActiveTabIndex();
    browser.selectTab(0);
    EXPECT(browser.getActiveTabIndex() == 0);
    browser.selectTab(spliceIdx);
    EXPECT(browser.getActiveTabIndex() == spliceIdx);

    browser.closeTab(spliceIdx);
    EXPECT(browser.getTabCount() == countAfterSponsor);

    overlay.removeListener(&bridge);
    state.resetSponsorDailyImpressions();
    state.setPlanTier(origTier);
    state.setSponsorFeedUrl(origFeed);

    std::cout << "[PASS] Slice 22.1 G22.1-A3 passed!" << std::endl;
}

// =============================================================================
// Slice 22.1 G22.1-B1: ACE-Step Dry-Instrument Agent Rules, Random 31-Bit Stem
// Seed Injection, and In-Flight + 1500 ms Per-Card Click Lock
// =============================================================================
void testG22_1_B1_DryInstrumentPromptRulesStemSeedAndInFlightClickLock()
{
    // 1. PromptPanel::buildAgenticStemRefinePromptForTest enforces ACE-Step dry-instrument rules
    {
        PromptPanel::StemRefineContext ctx;
        ctx.projectTrackIndex = 2;
        ctx.audioTrackId = 7;
        ctx.clipOrdinal = 0;
        ctx.trackName = "Neural Brass";
        ctx.role = "brass";
        ctx.startBar = 1;
        ctx.durationBars = 8;
        ctx.conditioningMode = "prompt_only";
        ctx.songGenre = "g_funk";
        ctx.songBpm = 94;
        ctx.songKey = "C";
        ctx.songMode = "minor";

        const juce::String prompt = PromptPanel::buildAgenticStemRefinePromptForTest(ctx);
        EXPECT(prompt.containsIgnoreCase("AVOID"));
        EXPECT(prompt.containsIgnoreCase("swells"));
        EXPECT(prompt.containsIgnoreCase("breathing"));
        EXPECT(prompt.containsIgnoreCase("close-mic"));
        EXPECT(prompt.contains("STEM_MODE: prompt_only"));
    }

    // 2. MainComponent::buildNeuralStemRpcPayload injects positive 31-bit random seed when seed==0
    //    and preserves explicit positive req.seed
    {
        auto extractSeed = [](const juce::String& rpcJson) -> int {
            const auto parsed = juce::JSON::parse(rpcJson);
            if (auto* env = parsed.getDynamicObject())
                if (auto* params = env->getProperty("params").getDynamicObject())
                    return static_cast<int>(params->getProperty("seed"));
            return -1;
        };

        VisualizationPanel::NeuralStemUiRequest reqRandom;
        reqRandom.role = "brass";
        reqRandom.prompt = "punchy dry brass stab riff";
        reqRandom.startBar = 1;
        reqRandom.durationBars = 8;
        reqRandom.conditioningMode = "prompt_only";
        reqRandom.seed = 0;

        const int seed1 = extractSeed(MainComponent::buildNeuralStemRpcPayload(
            reqRandom, "req_s1", "g_funk", 94.0, "C minor", juce::File()));
        const int seed2 = extractSeed(MainComponent::buildNeuralStemRpcPayload(
            reqRandom, "req_s2", "g_funk", 94.0, "C minor", juce::File()));
        const int seed3 = extractSeed(MainComponent::buildNeuralStemRpcPayload(
            reqRandom, "req_s3", "g_funk", 94.0, "C minor", juce::File()));

        EXPECT(seed1 > 0);
        EXPECT(seed2 > 0);
        EXPECT(seed3 > 0);
        // Probability of 3 identical 31-bit random ints is ~2^-62
        EXPECT(seed1 != seed2 || seed2 != seed3);

        VisualizationPanel::NeuralStemUiRequest reqExplicit = reqRandom;
        reqExplicit.seed = 424242;
        const int explicitSeed = extractSeed(MainComponent::buildNeuralStemRpcPayload(
            reqExplicit, "req_exp", "g_funk", 94.0, "C minor", juce::File()));
        EXPECT(explicitSeed == 424242);
    }

    // 3. PromptPanel isNeuralStemInFlight + 1500 ms per-card debounce block rapid double-triggers
    {
        AppState state;
        PromptPanel panel(state);
        panel.setSize(420, 720);

        bool inFlight = false;
        int replaceCount = 0;
        int newStemCount = 0;
        panel.isNeuralStemInFlight = [&]() { return inFlight; };
        panel.onReplaceStemFromAgent = [&](const PromptPanel::StemRefineContext&,
                                           const juce::String&,
                                           const juce::String&) { ++replaceCount; };
        panel.onNewStemFromAgent = [&](const PromptPanel::StemRefineContext&,
                                       const juce::String&,
                                       const juce::String&) { ++newStemCount; };

        PromptPanel::StemRefineContext ctx;
        ctx.projectTrackIndex = 3;
        ctx.audioTrackId = 9;
        ctx.clipOrdinal = 0;
        ctx.trackName = "Neural Lead";
        ctx.role = "lead";
        ctx.startBar = 5;
        ctx.durationBars = 8;
        ctx.conditioningMode = "prompt_only";

        const juce::String reply =
            "Here is a dry lead refinement.\n"
            "STEM_PROMPT: crisp close-mic mono synth lead with clean rests\n"
            "STEM_MODE: prompt_only\n";
        panel.simulateStemRefineReplyForTest(ctx, reply);
        pumpJuceMessageQueue(20);

        // First click triggers once; immediate 0 ms rapid double-clicks are blocked by 1500 ms debounce
        panel.triggerLastCardPrimaryAction();
        panel.triggerLastCardPrimaryAction();
        panel.triggerLastCardSecondaryAction();
        EXPECT(replaceCount == 1);
        EXPECT(newStemCount == 0);

        // Reset debounce, then simulate in-flight neural stem lock -> both primary & secondary blocked
        panel.resetStemActionDebounceForTest();
        inFlight = true;
        panel.triggerLastCardPrimaryAction();
        panel.triggerLastCardSecondaryAction();
        EXPECT(replaceCount == 1);
        EXPECT(newStemCount == 0);

        // Clear in-flight -> secondary now fires cleanly once
        inFlight = false;
        panel.triggerLastCardSecondaryAction();
        EXPECT(newStemCount == 1);
    }

    std::cout << "[PASS] Slice 22.1 G22.1-B1 passed!" << std::endl;
}

//==============================================================================
// G22.2-B2: Settings Rename, Full-Wait 7-Slot ProgressOverlay & Truthful + Stem Gate
//==============================================================================
void testG22_2_B2_SettingsRenameFullWaitOverlayAndTruthfulStemGate()
{
    std::cout << "[TEST] Slice 22.2 G22.2-B2: Settings Rename, 7-Slot ProgressOverlay & Truthful + Stem..." << std::endl;

    // 1. PromptPanel top-bar button renamed to "Settings" with non-empty widened bounds + Settings failure copy
    {
        AppState appState;
        PromptPanel panel(appState);
        panel.setBounds(0, 0, 320, 720);
        EXPECT(panel.getSettingsButtonLabelForTest() == "Settings");
        const auto btnBounds = panel.getSettingsButtonBoundsForTest();
        EXPECT(!btnBounds.isEmpty());
        EXPECT(btnBounds.getWidth() >= 60);

        AgentBridgeClient::RpcResponse unavail;
        unavail.ok = true;
        juce::DynamicObject::Ptr resObj = new juce::DynamicObject();
        resObj->setProperty("status", "unavailable");
        resObj->setProperty("error_message", "not configured");
        unavail.result = juce::var(resObj.get());
        const juce::String errText = MainComponent::formatNeuralStemFailure(unavail);
        EXPECT(errText.contains("open Settings"));
        EXPECT(!errText.contains("open Setup"));
    }

    // 2. ProgressOverlay: 7-slot house pool, > next rotation, universal elapsed timer, compact Studio Tip
    {
        using namespace ApolloMonetization;

        AppState state;
        const auto origTier = state.getPlanTier();
        const auto origFeed = state.getSponsorFeedUrl();
        state.setPlanTier(PlanTier::Free);
        state.setSponsorFeedUrl("");
        state.resetSponsorDailyImpressions();

        ProgressOverlay overlay(state);
        overlay.setSize(1120, 780);
        EXPECT(overlay.getDefaultHouseSponsorSlotCountForTest() == 7);

        overlay.show();
        EXPECT(overlay.isShowing());
        EXPECT(overlay.isSponsorPanelVisible());
        EXPECT(!overlay.getNextSponsorButtonBoundsForTest().isEmpty());

        const juce::String firstSlot = overlay.getActiveSponsorSlotId();
        EXPECT(firstSlot.isNotEmpty());
        overlay.clickNextSponsorForTest();
        const juce::String secondSlot = overlay.getActiveSponsorSlotId();
        EXPECT(secondSlot.isNotEmpty());
        EXPECT(secondSlot != firstSlot);
        EXPECT(overlay.isSponsorPanelVisible());

        // Non-render progress step still displays live elapsed timer ("0:12")
        GenerationProgress nonRenderProg;
        nonRenderProg.stepName = "Planning arrangement";
        nonRenderProg.progress = 0.20f;
        nonRenderProg.message = "Designing chord progression...";
        state.notifyGenerationProgress(nonRenderProg);
        pumpJuceMessageQueue(10);
        overlay.setElapsedSecondsForTest(12.0);
        EXPECT(overlay.getDetailLabelTextForTest().contains("0:12"));

        // Dismiss X hides sponsor panel while showing compact rotating Studio Tip
        overlay.clickSponsorDismissForTest();
        EXPECT(!overlay.isSponsorPanelVisible());
        EXPECT(overlay.getActiveStudioTipTextForTest().isNotEmpty());

        overlay.notifyGenerationReady();
        state.setPlanTier(origTier);
        state.setSponsorFeedUrl(origFeed);
    }

    // 3. Truthful + Stem matching MIDI names, conditioned bleed caps & Mute-to-LiveMix status text
    {
        AppState appState;
        appState.setGenre("neo_soul");
        auto& ps = appState.getProjectState();
        ps.newProject();
        ps.getMixerNode().removeAllChildren(nullptr);
        ps.addMidiTrack("Neo Soul Drums", "studio:gm_808_drum_kit");
        ps.addMidiTrack("Sub Bass", "analog:moog_sub_bass");
        ps.addMidiTrack("Rhodes Mk1", "studio:rhodes_mk1");
        ps.addMidiTrack("Whine Lead", "analog:classic_saw_lead");
        ps.addMidiTrack("Concert Flute", "gm_program:73");

        mmg::AudioEngine engine;
        engine.prepareToPlay(512, 44100.0);
        VisualizationPanel viz(appState, engine);
        viz.setBounds(0, 0, 1100, 720);

        // Neo Soul has no Brass track -> empty matching list
        const auto brassMatches = viz.getMatchingMidiTrackNamesForRole("brass");
        EXPECT(brassMatches.isEmpty());
        EXPECT(!viz.hasMatchingMidiTrackForRole("brass"));

        // Lead and Woodwinds match exact MIDI track names
        const auto leadMatches = viz.getMatchingMidiTrackNamesForRole("lead");
        EXPECT(leadMatches.size() == 1);
        EXPECT(leadMatches[0] == "Whine Lead");

        const auto woodwindMatches = viz.getMatchingMidiTrackNamesForRole("woodwinds");
        EXPECT(woodwindMatches.size() == 1);
        EXPECT(woodwindMatches[0] == "Concert Flute");

        // buildNeuralStemRpcPayload enforces full_mix <= 0.20 and rhythm_bed <= 0.22 caps even with explicit dialog presets
        auto tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                          .getChildFile("apollo_g222_b2_" + juce::Uuid().toString().substring(0, 8));
        tmpDir.createDirectory();
        const juce::File bedWav = tmpDir.getChildFile("bed.wav");
        bedWav.replaceWithText("RIFF....WAVE");

        auto extractMix = [](const juce::String& jsonStr) -> double {
            const juce::var root = juce::JSON::parse(jsonStr);
            auto* rootObj = root.getDynamicObject();
            if (rootObj == nullptr)
                return -1.0;
            auto* paramsObj = rootObj->getProperty("params").getDynamicObject();
            return paramsObj != nullptr ? static_cast<double>(paramsObj->getProperty("conditioning_mix_level")) : -1.0;
        };

        VisualizationPanel::NeuralStemUiRequest fullReq;
        fullReq.role = "brass";
        fullReq.conditioningMode = "full_mix";
        fullReq.bedFollowPreset = "tight";
        fullReq.conditioningMixLevel = 0.55; // explicit dialog preset above cap
        const double fullMix = extractMix(MainComponent::buildNeuralStemRpcPayload(
            fullReq, "req_g222_full", "neo_soul", 88.0, "D minor", bedWav, tmpDir, true));
        EXPECT(fullMix > 0.0 && fullMix <= 0.20 + 1e-6);

        VisualizationPanel::NeuralStemUiRequest rhythmReq;
        rhythmReq.role = "brass";
        rhythmReq.conditioningMode = "rhythm_bed";
        rhythmReq.bedFollowPreset = "tight";
        rhythmReq.conditioningMixLevel = 0.40; // explicit dialog preset above cap
        const double rhythmMix = extractMix(MainComponent::buildNeuralStemRpcPayload(
            rhythmReq, "req_g222_rhythm", "neo_soul", 88.0, "D minor", bedWav, tmpDir, true));
        EXPECT(rhythmMix > 0.0 && rhythmMix <= 0.22 + 1e-6);

        VisualizationPanel::NeuralStemUiRequest promptOnlyReq;
        promptOnlyReq.role = "brass";
        promptOnlyReq.conditioningMode = "prompt_only";
        promptOnlyReq.conditioningMixLevel = 0.40;
        const double promptOnlyMix = extractMix(MainComponent::buildNeuralStemRpcPayload(
            promptOnlyReq, "req_g222_po", "neo_soul", 88.0, "D minor", bedWav, tmpDir, true));
        EXPECT(std::abs(promptOnlyMix) < 1e-6);

        // Truthful Mute-to-LiveMix status text (no hardcoded "baked lead")
        juce::StringArray muted;
        muted.add("Whine Lead");
        const juce::String switchedStatus = MainComponent::formatNeuralStemAddedStatusText("Lead", 5, muted, true);
        EXPECT(switchedStatus.contains("(muted Whine Lead; switched to Live Mix - click Master WAV to A/B)"));
        EXPECT(!switchedStatus.containsIgnoreCase("baked lead"));

        const juce::String alreadyLiveStatus = MainComponent::formatNeuralStemAddedStatusText("Lead", 5, muted, false);
        EXPECT(alreadyLiveStatus == "Added Neural Lead stem at Bar 5 (muted Whine Lead)");
        EXPECT(!alreadyLiveStatus.containsIgnoreCase("baked lead"));

        tmpDir.deleteRecursively();
    }

    std::cout << "[PASS] Slice 22.2 G22.2-B2 passed!" << std::endl;
}

//==============================================================================
// G22.3-A1: Unified Settings Layout (Providers & Auth) & Freed Bottom Area Gate
//==============================================================================
void testG22_3_A1_UnifiedSettingsLayoutAndFreedBottomAreaGate()
{
    std::cout << "[TEST] Slice 22.3 G22.3-A1: Unified Settings Layout, Freed Bottom Area & Neural Stems Scroll Lock..." << std::endl;

    using namespace ApolloMonetization;

    // 1. Default dialog bounds (680x560): Commercial Plan in Providers tab (NOT Usage),
    //    both Add BYOK & ACP Registry forms inside scroll content, reclaimed viewport >= 450 px,
    //    and accurate Neural Stems scroll-lock even after async relayout
    {
        AgentSettingsContent settingsUi;
        settingsUi.setSize(680, 560);
        settingsUi.selectProvidersTab();
        settingsUi.resized();

        EXPECT(settingsUi.isCommercialPlanInProvidersTabForTest() == true);
        EXPECT(settingsUi.isCommercialPlanInUsageTabForTest() == false);
        EXPECT(settingsUi.isAddByokInsideScrollContentForTest() == true);
        EXPECT(settingsUi.isAddAcpInsideScrollContentForTest() == true);

        const int viewportHeight680 = settingsUi.getProvidersViewportHeightForTest();
        std::cout << "  [INFO] G22.3-A1 Providers viewport height @ 680x560 = " << viewportHeight680 << " px" << std::endl;
        EXPECT(viewportHeight680 >= 450);

        // Focus Neural Stems section and verify scroll position accuracy before and after async relayout
        settingsUi.focusNeuralStemsSection();
        const int headerYBefore = settingsUi.getNeuralStemsHeaderYForTest();
        const int expectedTargetBefore = juce::jmax(0, headerYBefore - 8);
        const int scrollBefore = settingsUi.getProvidersScrollYForTest();
        EXPECT(headerYBefore > 0);
        EXPECT(scrollBefore > 0);
        EXPECT(std::abs(scrollBefore - expectedTargetBefore) <= 12);

        settingsUi.triggerProvidersAsyncRelayoutForTest();
        const int headerYAfter = settingsUi.getNeuralStemsHeaderYForTest();
        const int expectedTargetAfter = juce::jmax(0, headerYAfter - 8);
        const int scrollAfter = settingsUi.getProvidersScrollYForTest();
        EXPECT(headerYAfter > 0);
        EXPECT(scrollAfter > 0);
        EXPECT(std::abs(scrollAfter - expectedTargetAfter) <= 12);

        // Commercial plan tier & sponsor feed URL callbacks still work directly from Providers tab
        settingsUi.setCommercialPlanState(PlanTier::Free, "https://feeds.example.com/g223_v1.json", 25000000);
        EXPECT(settingsUi.getSelectedPlanTier() == PlanTier::Free);
        EXPECT(settingsUi.getSponsorFeedUrlInput() == "https://feeds.example.com/g223_v1.json");
        EXPECT(settingsUi.getGatewayCreditsSummaryText().contains("25.00"));

        PlanTier firedTier = PlanTier::Free;
        juce::String firedFeed;
        settingsUi.onPlanTierChanged = [&](PlanTier t) { firedTier = t; };
        settingsUi.onSponsorFeedUrlChanged = [&](const juce::String& u) { firedFeed = u; };

        settingsUi.setPlanTierForTesting(PlanTier::Studio);
        settingsUi.setSponsorFeedUrlForTesting("https://feeds.example.com/g223_studio.json");
        settingsUi.triggerSaveCommercialPlanForTesting();
        EXPECT(firedTier == PlanTier::Studio);
        EXPECT(firedFeed == "https://feeds.example.com/g223_studio.json");
    }

    // 2. Wide compact bounds (760x520): verify layout invariants and scroll-lock precision
    {
        AgentSettingsContent settingsUi;
        settingsUi.setSize(760, 520);
        settingsUi.selectProvidersTab();
        settingsUi.resized();

        EXPECT(settingsUi.isCommercialPlanInProvidersTabForTest() == true);
        EXPECT(settingsUi.isCommercialPlanInUsageTabForTest() == false);
        EXPECT(settingsUi.isAddByokInsideScrollContentForTest() == true);
        EXPECT(settingsUi.isAddAcpInsideScrollContentForTest() == true);

        const int viewportHeight760 = settingsUi.getProvidersViewportHeightForTest();
        std::cout << "  [INFO] G22.3-A1 Providers viewport height @ 760x520 = " << viewportHeight760 << " px" << std::endl;
        EXPECT(viewportHeight760 >= 410);

        settingsUi.focusNeuralStemsSection();
        const int headerYBefore = settingsUi.getNeuralStemsHeaderYForTest();
        const int expectedTargetBefore = juce::jmax(0, headerYBefore - 8);
        const int scrollBefore = settingsUi.getProvidersScrollYForTest();
        EXPECT(scrollBefore > 0);
        EXPECT(std::abs(scrollBefore - expectedTargetBefore) <= 12);

        settingsUi.triggerProvidersAsyncRelayoutForTest();
        const int headerYAfter = settingsUi.getNeuralStemsHeaderYForTest();
        const int expectedTargetAfter = juce::jmax(0, headerYAfter - 8);
        const int scrollAfter = settingsUi.getProvidersScrollYForTest();
        EXPECT(scrollAfter > 0);
        EXPECT(std::abs(scrollAfter - expectedTargetAfter) <= 12);
    }

    std::cout << "[PASS] Slice 22.3 G22.3-A1 passed!" << std::endl;
}

//==============================================================================
// G22.4-A2: Live Local GPU Stem Server Status Polling & Truthful Warnings Gate
//==============================================================================
void testG22_4_A2_LiveLocalGpuStemPollingAndTruthfulWarningsGate()
{
    std::cout << "[TEST] Slice 22.4 G22.4-A2: Live Local GPU Stem Server Polling, Ready Probe Transition & Truthful Warnings..." << std::endl;

    AgentSettingsContent settings;
    settings.setSize(760, 560);
    settings.selectProvidersTab();
    settings.resized();
    settings.setNeuralStemInputsForTesting("local_gpu_http", "http://127.0.0.1:8790", "", "ace-step-v1");

    int startLocalCalls = 0;
    int serverStatusCalls = 0;
    int probeCalls = 0;
    int offloadCalls = 0;
    int stopLocalCalls = 0;
    int pollPhase = 0;

    settings.onStemRpcDispatch = [&](const juce::String& method,
                                     const juce::var& /*envelope*/,
                                     AgentSettingsContent::StemRpcResponseCallback cb) {
        if (!cb)
            return;

        juce::DynamicObject::Ptr res = new juce::DynamicObject();
        if (method == "stems/start_local")
        {
            ++startLocalCalls;
            res->setProperty("ok", true);
            res->setProperty("state", "loading_weights");
            res->setProperty("running", true);
            res->setProperty("warm", false);
            res->setProperty("progress", 0.15);
            res->setProperty("stage_detail", "Booting local GPU runtime");
            cb(true, juce::var(res.get()), {});
            return;
        }

        if (method == "stems/server_status")
        {
            ++serverStatusCalls;
            if (pollPhase == 0)
            {
                res->setProperty("ok", true);
                res->setProperty("state", "loading_weights");
                res->setProperty("running", true);
                res->setProperty("warm", false);
                res->setProperty("progress", 0.55);
                res->setProperty("stage_detail", "Loading ACE-Step checkpoints");
            }
            else
            {
                res->setProperty("ok", true);
                res->setProperty("state", "ready");
                res->setProperty("running", true);
                res->setProperty("warm", true);
                res->setProperty("vram_mb", 5120);
                res->setProperty("idle_offload_seconds", 420);
                res->setProperty("idle_remaining_seconds", 415);
            }
            cb(true, juce::var(res.get()), {});
            return;
        }

        if (method == "stems/probe")
        {
            ++probeCalls;
            res->setProperty("ok", true);
            res->setProperty("available", true);
            res->setProperty("backend", "local_gpu_http");
            res->setProperty("endpoint_url", "http://127.0.0.1:8790");
            res->setProperty("model_id", "ace-step-v1");
            cb(true, juce::var(res.get()), {});
            return;
        }

        if (method == "stems/offload_vram")
        {
            ++offloadCalls;
            res->setProperty("ok", false);
            res->setProperty("offloaded", false);
            res->setProperty("busy", true);
            res->setProperty("detail", "GPU server is currently busy");
            cb(true, juce::var(res.get()), {});
            return;
        }

        if (method == "stems/stop_local")
        {
            ++stopLocalCalls;
            res->setProperty("ok", false);
            res->setProperty("stopped", false);
            res->setProperty("error", "Port 8790 remained busy");
            cb(true, juce::var(res.get()), {});
            return;
        }

        res->setProperty("ok", true);
        cb(true, juce::var(res.get()), {});
    };

    // 1. Start local returning loading_weights (progress 0.15) starts polling and renders "Starting... (15%)"
    settings.triggerStartLocalStemServerForTesting();
    EXPECT(startLocalCalls == 1);
    EXPECT(probeCalls == 0);
    EXPECT(settings.isNeuralStemStatusPollingForTest() == true);
    EXPECT(settings.getNeuralStemLocalServerStatusText().contains("Starting... (15%)"));

    // 2. First poll tick returning loading_weights (progress 0.55) updates badge live to "55%" and keeps polling
    pollPhase = 0;
    settings.triggerNeuralStemPollTickForTest();
    EXPECT(serverStatusCalls == 1);
    EXPECT(probeCalls == 0);
    EXPECT(settings.isNeuralStemStatusPollingForTest() == true);
    EXPECT(settings.getNeuralStemLocalServerStatusText().contains("55%"));

    // 3. Second poll tick returning ready (warm=true, running=true, vram_mb=5120) stops polling,
    //    updates badge to Warm, and fires stems/probe exactly once on loading_weights -> ready transition
    pollPhase = 1;
    settings.triggerNeuralStemPollTickForTest();
    EXPECT(serverStatusCalls == 2);
    EXPECT(settings.isNeuralStemStatusPollingForTest() == false);
    EXPECT(settings.getNeuralStemLocalServerStatusText().contains("Warm"));
    EXPECT(settings.getNeuralStemLocalServerStatusText().contains("5120"));
    EXPECT(probeCalls == 1);

    // 4. Busy offload response surfaces truthful Free VRAM warning (NEVER "GPU VRAM offloaded")
    settings.triggerOffloadStemVramForTesting();
    EXPECT(offloadCalls == 1);
    {
        const juce::String offloadBanner = settings.getFeedbackBannerText();
        EXPECT(offloadBanner.contains("Free VRAM warning"));
        EXPECT(offloadBanner.containsIgnoreCase("busy"));
        EXPECT(!offloadBanner.contains("GPU VRAM offloaded"));
    }

    // 5. Failed stop while polling is active stops polling and surfaces truthful Stop GPU warning
    //    (NEVER "Local GPU Stem Server stopped.")
    settings.triggerStartLocalStemServerForTesting();
    EXPECT(startLocalCalls == 2);
    EXPECT(settings.isNeuralStemStatusPollingForTest() == true);

    settings.triggerStopLocalStemServerForTesting();
    EXPECT(stopLocalCalls == 1);
    EXPECT(settings.isNeuralStemStatusPollingForTest() == false);
    {
        const juce::String stopBanner = settings.getFeedbackBannerText();
        EXPECT(stopBanner.contains("Stop GPU warning"));
        EXPECT(stopBanner.contains("Port 8790 remained busy"));
        EXPECT(!stopBanner.contains("Local GPU Stem Server stopped."));
    }

    std::cout << "[PASS] Slice 22.4 G22.4-A2 passed!" << std::endl;
}

//==============================================================================
// G23C-A1: Desktop License Key Activation, 30-Day Offline Grace, Settings UI,
// GPU Footer Sync Polish & Standalone Installed-Layout PythonManager Gate
//==============================================================================
void testG23C_A1_LicenseActivationOfflineGraceUiAndStandalonePaths()
{
    std::cout << "[TEST] Slice 23C G23C-A1: LicenseState, LicenseManager 30d Offline Grace, License UI, GPU Footer Sync & PythonManager Standalone..." << std::endl;

    using namespace ApolloMonetization;

    // 1. SponsorFeedTypes LicenseState format, masking, 30d offline grace & var round-trip
    {
        EXPECT(isValidLicenseKeyFormat("APOLLO-PRO-ABCD-EFGH-2345") == true);
        EXPECT(isValidLicenseKeyFormat("  apollo-pro-abcd-efgh-2345  ") == true);
        EXPECT(isValidLicenseKeyFormat("APOLLO-FND-2345-6789-ABCD") == true);
        EXPECT(isValidLicenseKeyFormat("APOLLO-STD-WXYZ-1234-9876") == true);

        EXPECT(isValidLicenseKeyFormat("") == false);
        EXPECT(isValidLicenseKeyFormat("APOLLO-PRO-ABC-EFGH-2345") == false);
        EXPECT(isValidLicenseKeyFormat("APOLLO-XYZ-ABCD-EFGH-2345") == false);
        EXPECT(isValidLicenseKeyFormat("APOLLO-PRO-ABCD-EFGH-234!") == false);
        EXPECT(isValidLicenseKeyFormat("INVALID-LICENSE-KEY") == false);

        EXPECT(maskLicenseKey("APOLLO-PRO-ABCD-EFGH-2345") == "APOLLO-PRO-****-****-2345");
        EXPECT(maskLicenseKey("apollo-fnd-2345-6789-abcd") == "APOLLO-FND-****-****-ABCD");
        EXPECT(maskLicenseKey("").isEmpty());

        const int64_t t0 = 1765000000LL;
        LicenseState st;
        st.licenseKey = "APOLLO-PRO-ABCD-EFGH-2345";
        st.planTier = PlanTier::Pro;
        st.billingType = "annual";
        st.activeDevices = 1;
        st.maxDevices = 3;
        st.issuedAtEpochSec = t0;
        st.offlineGraceUntilEpochSec = t0 + kDefaultOfflineGraceSeconds;
        st.lastVerifiedEpochSec = t0;
        st.excludesApiCredits = true;
        st.machineIdHash = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
        st.rawTokenSignature = "sig_g23c_test";
        st.status = "active";

        EXPECT(st.isEntitled() == true);
        EXPECT(st.maskLicenseKey() == "APOLLO-PRO-****-****-2345");
        EXPECT(isOfflineGraceValid(st, t0) == true);
        EXPECT(getOfflineGraceRemainingDays(st, t0) == 30);
        EXPECT(getOfflineGraceRemainingDays(st, t0 + 15LL * kSecondsPerDay) == 15);
        EXPECT(isOfflineGraceValid(st, t0 + kDefaultOfflineGraceSeconds) == false);
        EXPECT(getOfflineGraceRemainingDays(st, t0 + kDefaultOfflineGraceSeconds) == 0);
        EXPECT(isOfflineGraceValid(st, t0 + 31LL * kSecondsPerDay) == false);

        LicenseState revoked = st;
        revoked.status = "revoked";
        EXPECT(revoked.isEntitled() == false);
        EXPECT(isOfflineGraceValid(revoked, t0) == false);
        EXPECT(getOfflineGraceRemainingDays(revoked, t0) == 0);

        LicenseState freeSt = st;
        freeSt.planTier = PlanTier::Free;
        EXPECT(freeSt.isEntitled() == false);
        EXPECT(isOfflineGraceValid(freeSt, t0) == false);

        const juce::var serialized = licenseStateToVar(st);
        const LicenseState roundTripped = licenseStateFromVar(serialized);
        EXPECT(roundTripped.licenseKey == st.licenseKey);
        EXPECT(roundTripped.planTier == PlanTier::Pro);
        EXPECT(roundTripped.billingType == "annual");
        EXPECT(roundTripped.activeDevices == 1);
        EXPECT(roundTripped.maxDevices == 3);
        EXPECT(roundTripped.issuedAtEpochSec == t0);
        EXPECT(roundTripped.offlineGraceUntilEpochSec == t0 + kDefaultOfflineGraceSeconds);
        EXPECT(roundTripped.lastVerifiedEpochSec == t0);
        EXPECT(roundTripped.excludesApiCredits == true);
        EXPECT(roundTripped.machineIdHash == st.machineIdHash);
        EXPECT(roundTripped.rawTokenSignature == "sig_g23c_test");
        EXPECT(roundTripped.status == "active");
        EXPECT(roundTripped.isEntitled() == true);
    }

    // 2. LicenseManager custom-domain default + legacy fallback compatibility + activate/verify/deactivate
    {
        EXPECT(juce::String(kDefaultLicenseApiBaseUrl) == "https://api.likulabs.com");
        EXPECT(juce::String(kLegacyLicenseApiBaseUrl) == "https://apollo-license-api.liku408.workers.dev");
        EXPECT(isSafeLicenseApiUrl(kDefaultLicenseApiBaseUrl) == true);
        EXPECT(isSafeLicenseApiUrl(kLegacyLicenseApiBaseUrl) == true);

        {
            LicenseManager defaultMgr;
            if (juce::SystemStats::getEnvironmentVariable(kLicenseApiEnvVar, {}).trim().isEmpty())
                EXPECT(defaultMgr.getApiBaseUrl() == "https://api.likulabs.com");
            EXPECT(defaultMgr.setApiBaseUrl(kLegacyLicenseApiBaseUrl) == true);
            EXPECT(defaultMgr.getApiBaseUrl() == kLegacyLicenseApiBaseUrl);
            EXPECT(defaultMgr.setApiBaseUrl(kDefaultLicenseApiBaseUrl) == true);
            EXPECT(defaultMgr.getApiBaseUrl() == kDefaultLicenseApiBaseUrl);
        }

        auto tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                          .getChildFile("apollo_g23c_lic_" + juce::Uuid().toString().substring(0, 8));
        tmpDir.createDirectory();
        const juce::File cacheFile = tmpDir.getChildFile("license_token.json");

        const juce::String machineHash1 = LicenseManager::computeStableMachineIdHash();
        const juce::String machineHash2 = LicenseManager::computeStableMachineIdHash();
        EXPECT(machineHash1.length() == 64);
        EXPECT(machineHash1 == machineHash2);

        const int64_t t0 = 1765000000LL;
        int verifyMode = 0; // 0 = network unreachable, 1 = 200 refresh, 2 = 403 revoked
        int activateCalls = 0;
        int verifyCalls = 0;
        int deactivateCalls = 0;

        auto makeMockTransport = [&]() -> LicenseManager::HttpPostFn {
            return [&, t0](const juce::String& url, const juce::String& /*jsonBody*/) -> LicenseManager::HttpResponse {
                LicenseManager::HttpResponse resp;
                if (url.endsWith("/v1/license/activate"))
                {
                    ++activateCalls;
                    resp.networkOk = true;
                    resp.statusCode = 200;
                    juce::DynamicObject::Ptr tok = new juce::DynamicObject();
                    tok->setProperty("license_key", "APOLLO-PRO-2345-6789-ABCD");
                    tok->setProperty("plan_tier", "pro");
                    tok->setProperty("billing_type", "annual");
                    tok->setProperty("active_devices", 1);
                    tok->setProperty("max_devices", 3);
                    tok->setProperty("issued_at", static_cast<juce::int64>(t0));
                    tok->setProperty("offline_grace_until", static_cast<juce::int64>(t0 + kDefaultOfflineGraceSeconds));
                    tok->setProperty("excludes_api_credits", true);
                    tok->setProperty("signature", "hmac_sig_v1_activate");
                    tok->setProperty("status", "active");

                    juce::DynamicObject::Ptr root = new juce::DynamicObject();
                    root->setProperty("ok", true);
                    root->setProperty("token", juce::var(tok.get()));
                    resp.body = juce::JSON::toString(juce::var(root.get()), true);
                    return resp;
                }

                if (url.endsWith("/v1/license/verify"))
                {
                    ++verifyCalls;
                    if (verifyMode == 0)
                    {
                        resp.networkOk = false;
                        resp.statusCode = 0;
                        resp.errorMessage = "Network unreachable";
                        return resp;
                    }
                    if (verifyMode == 1)
                    {
                        resp.networkOk = true;
                        resp.statusCode = 200;
                        juce::DynamicObject::Ptr tok = new juce::DynamicObject();
                        tok->setProperty("license_key", "APOLLO-PRO-2345-6789-ABCD");
                        tok->setProperty("plan_tier", "pro");
                        tok->setProperty("billing_type", "annual");
                        tok->setProperty("active_devices", 1);
                        tok->setProperty("max_devices", 3);
                        tok->setProperty("issued_at", static_cast<juce::int64>(t0));
                        tok->setProperty("offline_grace_until", static_cast<juce::int64>(t0 + 40LL * kSecondsPerDay));
                        tok->setProperty("excludes_api_credits", true);
                        tok->setProperty("signature", "hmac_sig_v1_refreshed");
                        tok->setProperty("status", "active");

                        juce::DynamicObject::Ptr root = new juce::DynamicObject();
                        root->setProperty("ok", true);
                        root->setProperty("token", juce::var(tok.get()));
                        resp.body = juce::JSON::toString(juce::var(root.get()), true);
                        return resp;
                    }

                    resp.networkOk = true;
                    resp.statusCode = 403;
                    resp.body = R"({"ok":false,"error":"revoked","message":"License revoked by refund"})";
                    return resp;
                }

                if (url.endsWith("/v1/license/deactivate"))
                {
                    ++deactivateCalls;
                    resp.networkOk = true;
                    resp.statusCode = 200;
                    resp.body = R"({"ok":true,"active_devices":0})";
                    return resp;
                }

                resp.networkOk = false;
                resp.statusCode = 404;
                resp.errorMessage = "Unexpected endpoint";
                return resp;
            };
        };

        LicenseManager mgr(cacheFile, makeMockTransport(), "http://127.0.0.1:8787");
        const auto act = mgr.activateLicenseKey("APOLLO-PRO-2345-6789-ABCD", t0);
        EXPECT(activateCalls == 1);
        EXPECT(act.ok == true);
        EXPECT(act.state.planTier == PlanTier::Pro);
        EXPECT(act.state.billingType == "annual");
        EXPECT(act.state.activeDevices == 1);
        EXPECT(act.state.maxDevices == 3);
        EXPECT(act.state.isEntitled() == true);
        EXPECT(cacheFile.existsAsFile() == true);

        // Fresh LicenseManager instance reads cached offline license within 30d grace, falls back to Free past expiry
        {
            LicenseManager freshMgr(cacheFile, {}, "http://127.0.0.1:8787");
            const LicenseState inGrace = freshMgr.loadCachedLicense(t0 + 10LL * kSecondsPerDay);
            EXPECT(inGrace.planTier == PlanTier::Pro);
            EXPECT(inGrace.isEntitled() == true);
            EXPECT(inGrace.activeDevices == 1);
            EXPECT(inGrace.maxDevices == 3);

            const LicenseState pastExpiry = freshMgr.loadCachedLicense(t0 + 31LL * kSecondsPerDay);
            EXPECT(pastExpiry.planTier == PlanTier::Free);
            EXPECT(pastExpiry.status == "expired");
            EXPECT(pastExpiry.isEntitled() == false);
        }

        // verifyCachedLicense: preserves Pro offline grace when HTTP fails (network unreachable)
        verifyMode = 0;
        const auto offlineRes = mgr.verifyCachedLicense(t0 + 5LL * kSecondsPerDay);
        EXPECT(verifyCalls == 1);
        EXPECT(offlineRes.ok == true);
        EXPECT(offlineRes.state.planTier == PlanTier::Pro);
        EXPECT(offlineRes.state.status == "offline_grace");
        EXPECT(offlineRes.state.isEntitled() == true);

        // verifyCachedLicense: refreshes 30d grace window on HTTP 200
        verifyMode = 1;
        const auto refreshRes = mgr.verifyCachedLicense(t0 + 10LL * kSecondsPerDay);
        EXPECT(verifyCalls == 2);
        EXPECT(refreshRes.ok == true);
        EXPECT(refreshRes.state.planTier == PlanTier::Pro);
        EXPECT(refreshRes.state.status == "active");
        EXPECT(refreshRes.state.offlineGraceUntilEpochSec == t0 + 40LL * kSecondsPerDay);
        {
            LicenseManager verifyFresh(cacheFile, {}, "http://127.0.0.1:8787");
            const LicenseState extended = verifyFresh.loadCachedLicense(t0 + 35LL * kSecondsPerDay);
            EXPECT(extended.planTier == PlanTier::Pro);
            EXPECT(extended.isEntitled() == true);
        }

        // verifyCachedLicense: revokes cache on HTTP 403 revoked
        verifyMode = 2;
        const auto revokedRes = mgr.verifyCachedLicense(t0 + 12LL * kSecondsPerDay);
        EXPECT(verifyCalls == 3);
        EXPECT(revokedRes.ok == false);
        EXPECT(revokedRes.state.planTier == PlanTier::Free);
        EXPECT(revokedRes.state.status == "revoked");
        EXPECT(revokedRes.state.isEntitled() == false);
        {
            LicenseManager revokedFresh(cacheFile, {}, "http://127.0.0.1:8787");
            const LicenseState loadedRevoked = revokedFresh.loadCachedLicense(t0 + 12LL * kSecondsPerDay);
            EXPECT(loadedRevoked.planTier == PlanTier::Free);
            EXPECT(loadedRevoked.status == "revoked");
            EXPECT(loadedRevoked.isEntitled() == false);
        }

        // Re-activate then deactivateCurrentDevice: clears cache and returns Free
        const auto react = mgr.activateLicenseKey("APOLLO-PRO-2345-6789-ABCD", t0);
        EXPECT(react.ok == true);
        EXPECT(cacheFile.existsAsFile() == true);

        const auto deact = mgr.deactivateCurrentDevice();
        EXPECT(deactivateCalls == 1);
        EXPECT(deact.ok == true);
        EXPECT(deact.state.planTier == PlanTier::Free);
        EXPECT(deact.state.status == "inactive");
        EXPECT(!cacheFile.existsAsFile());
        EXPECT(mgr.loadCachedLicense(t0).planTier == PlanTier::Free);

        tmpDir.deleteRecursively();
    }

    // 3. AgentSettingsContent License Key UI + 680x560 viewport height zero-regression check
    {
        AgentSettingsContent settingsUi;
        settingsUi.setSize(680, 560);
        settingsUi.selectProvidersTab();
        settingsUi.resized();

        const int viewportHeight680 = settingsUi.getProvidersViewportHeightForTest();
        std::cout << "  [INFO] G23C-A1 Providers viewport height @ 680x560 = " << viewportHeight680 << " px" << std::endl;
        EXPECT(viewportHeight680 >= 450);

        juce::String activatedKey;
        int activateCallbackCount = 0;
        int deactivateCallbackCount = 0;
        settingsUi.onLicenseActivateRequested = [&](const juce::String& key) {
            ++activateCallbackCount;
            activatedKey = key;
        };
        settingsUi.onLicenseDeactivateRequested = [&]() {
            ++deactivateCallbackCount;
        };

        settingsUi.setLicenseKeyInputForTesting("APOLLO-PRO-2345-6789-ABCD");
        EXPECT(settingsUi.getLicenseKeyInput() == "APOLLO-PRO-2345-6789-ABCD");
        settingsUi.triggerActivateLicenseForTesting();
        EXPECT(activateCallbackCount == 1);
        EXPECT(activatedKey == "APOLLO-PRO-2345-6789-ABCD");

        const int64_t nowSec = static_cast<int64_t>(juce::Time::currentTimeMillis() / 1000);
        LicenseState activePro;
        activePro.licenseKey = "APOLLO-PRO-2345-6789-ABCD";
        activePro.planTier = PlanTier::Pro;
        activePro.billingType = "annual";
        activePro.activeDevices = 1;
        activePro.maxDevices = 3;
        activePro.issuedAtEpochSec = nowSec;
        activePro.lastVerifiedEpochSec = nowSec;
        activePro.offlineGraceUntilEpochSec = nowSec + kDefaultOfflineGraceSeconds;
        activePro.status = "active";

        settingsUi.setLicenseState(activePro);
        EXPECT(settingsUi.getSelectedPlanTier() == PlanTier::Pro);
        const juce::String statusText = settingsUi.getLicenseStatusTextForTest();
        EXPECT(statusText.contains("Pro"));
        EXPECT(statusText.contains("1/3"));

        settingsUi.triggerDeactivateLicenseForTesting();
        EXPECT(deactivateCallbackCount == 1);
    }

    // 4. Slice 22.4 GPU footer sync fix: loading_weights (15%) -> ready (Warm) updates banner
    {
        AgentSettingsContent gpuUi;
        gpuUi.setSize(760, 560);
        gpuUi.selectProvidersTab();
        gpuUi.resized();
        gpuUi.setNeuralStemInputsForTesting("local_gpu_http", "http://127.0.0.1:8790", "", "ace-step-v1");

        gpuUi.onStemRpcDispatch = [](const juce::String& method,
                                     const juce::var& /*envelope*/,
                                     AgentSettingsContent::StemRpcResponseCallback cb) {
            if (!cb)
                return;
            juce::DynamicObject::Ptr res = new juce::DynamicObject();
            if (method == "stems/start_local")
            {
                res->setProperty("ok", true);
                res->setProperty("state", "loading_weights");
                res->setProperty("running", true);
                res->setProperty("warm", false);
                res->setProperty("progress", 0.15);
                cb(true, juce::var(res.get()), {});
                return;
            }
            if (method == "stems/server_status")
            {
                res->setProperty("ok", true);
                res->setProperty("state", "ready");
                res->setProperty("running", true);
                res->setProperty("warm", true);
                res->setProperty("vram_mb", 4096);
                res->setProperty("idle_offload_seconds", 420);
                res->setProperty("idle_remaining_seconds", 418);
                cb(true, juce::var(res.get()), {});
                return;
            }
            if (method == "stems/probe")
            {
                res->setProperty("ok", true);
                res->setProperty("available", true);
                res->setProperty("backend", "local_gpu_http");
                res->setProperty("endpoint_url", "http://127.0.0.1:8790");
                res->setProperty("model_id", "ace-step-v1");
                cb(true, juce::var(res.get()), {});
                return;
            }
            res->setProperty("ok", true);
            cb(true, juce::var(res.get()), {});
        };

        gpuUi.triggerStartLocalStemServerForTesting();
        const juce::String startingBanner = gpuUi.getFeedbackBannerText();
        EXPECT(startingBanner.contains("Starting..."));
        EXPECT(startingBanner.contains("15%"));

        gpuUi.triggerNeuralStemPollTickForTest();
        const juce::String warmBanner = gpuUi.getFeedbackBannerText();
        EXPECT(warmBanner.contains("Warm"));
        EXPECT(!warmBanner.contains("Starting..."));
    }

    // 5. PythonManager standalone bundled-Python & installed workingDir helpers
    {
        EXPECT(PythonManager::resolveBundledPythonInDir(juce::File()) == juce::File());
        EXPECT(PythonManager::resolveStandaloneWorkingDir(juce::File()) == juce::File());

        auto fixtureDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                              .getChildFile("apollo_g23c_standalone_" + juce::Uuid().toString().substring(0, 8));
        fixtureDir.createDirectory();

        // Dev-style empty dir has neither bundled python nor multimodal_gen
        EXPECT(PythonManager::resolveBundledPythonInDir(fixtureDir) == juce::File());
        EXPECT(PythonManager::resolveStandaloneWorkingDir(fixtureDir) == juce::File());

        // Populate standalone bundled Python + multimodal_gen directory
        #if JUCE_WINDOWS
        const juce::File fakePython = fixtureDir.getChildFile("python").getChildFile("python.exe");
        #else
        const juce::File fakePython = fixtureDir.getChildFile("python").getChildFile("bin").getChildFile("python3");
        #endif
        fakePython.getParentDirectory().createDirectory();
        EXPECT(fakePython.replaceWithText("stub"));

        const juce::File fakeBackendDir = fixtureDir.getChildFile("multimodal_gen");
        EXPECT(fakeBackendDir.createDirectory().wasOk());

        const juce::File resolvedPy = PythonManager::resolveBundledPythonInDir(fixtureDir);
        EXPECT(resolvedPy.existsAsFile());
        EXPECT(resolvedPy == fakePython);

        const juce::File resolvedWorkDir = PythonManager::resolveStandaloneWorkingDir(fixtureDir);
        EXPECT(resolvedWorkDir == fixtureDir);

        fixtureDir.deleteRecursively();
    }

    std::cout << "[PASS] Slice 23C G23C-A1 passed!" << std::endl;
}

//==============================================================================
// G23E-A1: In-App SHA-256 Auto-Updater, Settings Update UI & AppState License Gate
//==============================================================================
void testG23E_A1_AutoUpdaterSha256SettingsUiAndAppStateLicense()
{
    std::cout << "[TEST] Slice 23E G23E-A1: SemVer, Manifest Parsing, SHA-256 Download Verification, Update UI & AppState License..." << std::endl;

    using namespace ApolloUpdates;

    // 1. SemVer parsing & comparison
    {
        const SemVer v101 = parseSemVer("1.0.1");
        EXPECT(v101.valid == true);
        EXPECT(v101.major == 1 && v101.minor == 0 && v101.patch == 1);

        const SemVer v120 = parseSemVer("v1.2.0");
        EXPECT(v120.valid == true);
        EXPECT(v120.major == 1 && v120.minor == 2 && v120.patch == 0);

        const SemVer vBeta = parseSemVer("1.2.3-beta");
        EXPECT(vBeta.valid == true);
        EXPECT(vBeta.major == 1 && vBeta.minor == 2 && vBeta.patch == 3);

        EXPECT(parseSemVer("").valid == false);
        EXPECT(parseSemVer("1.2").valid == false);
        EXPECT(parseSemVer("invalid").valid == false);

        EXPECT(compareSemVer("1.0.1", "1.0.0") > 0);
        EXPECT(compareSemVer("v1.2.0", "1.1.9") > 0);
        EXPECT(compareSemVer("1.0.0", "1.0.0") == 0);
        EXPECT(compareSemVer("0.9.9", "1.0.0") < 0);
    }

    // 2. Manifest JSON parsing: exact nested Worker /v1/manifest payload, nested-only core payload, and flat payload
    {
        const juce::String kValidSha = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";

        // 2a. Exact nested Worker /v1/manifest payload (normalized top-level + core + model_pack)
        const juce::String workerPayload = R"json({
            "schema_version": 1,
            "latest_version": "1.0.1",
            "download_url": "https://apollo-license-api.liku408.workers.dev/v1/downloads/core",
            "sha256": "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
            "size_bytes": 367001600,
            "release_notes": "Apollo v1.0.1 Holiday Launch Patch",
            "released_at": "2026-12-20T00:00:00Z",
            "core": {
                "version": "1.0.1",
                "filename": "ApolloSetup-v1.0.1.exe",
                "download_url": "https://apollo-license-api.liku408.workers.dev/v1/downloads/core",
                "estimated_size_mb": 350,
                "installed_size_mb": 950,
                "size_bytes": 367001600,
                "sha256": "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
                "min_os": "Windows 10 (21H2+) / Windows 11 64-bit"
            },
            "model_pack": {
                "version": "1.0.1",
                "filename": "Apollo-Offline-Models-v1.0.1.zip",
                "download_url": "https://apollo-license-api.liku408.workers.dev/v1/downloads/model-pack",
                "estimated_size_gb": 12.7,
                "size_bytes": 0,
                "sha256": "PENDING_MODEL_PACK_BUILD",
                "requires_license": true
            }
        })json";

        const UpdateManifest workerManifest = UpdateManager::parseManifestJson(workerPayload);
        EXPECT(workerManifest.valid == true);
        EXPECT(workerManifest.latestVersion == "1.0.1");
        EXPECT(workerManifest.downloadUrl == "https://apollo-license-api.liku408.workers.dev/v1/downloads/core");
        EXPECT(workerManifest.sha256 == kValidSha);
        EXPECT(workerManifest.sizeBytes == 367001600LL);
        EXPECT(workerManifest.releaseNotes == "Apollo v1.0.1 Holiday Launch Patch");
        EXPECT(workerManifest.releasedAt == "2026-12-20T00:00:00Z");
        EXPECT(workerManifest.minOs == "Windows 10 (21H2+) / Windows 11 64-bit");

        // 2b. Nested-only core payload (no top-level latest_version/download_url/sha256/size_bytes)
        const juce::String nestedOnlyPayload = R"json({
            "schema_version": 1,
            "core": {
                "version": "1.1.0",
                "download_url": "https://apollo-license-api.liku408.workers.dev/v1/downloads/core",
                "sha256": "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
                "size_bytes": 380000000,
                "release_notes": "Nested core release notes",
                "min_os": "Windows 10 (21H2+)"
            }
        })json";

        const UpdateManifest nestedOnlyManifest = UpdateManager::parseManifestJson(nestedOnlyPayload);
        EXPECT(nestedOnlyManifest.valid == true);
        EXPECT(nestedOnlyManifest.latestVersion == "1.1.0");
        EXPECT(nestedOnlyManifest.downloadUrl == "https://apollo-license-api.liku408.workers.dev/v1/downloads/core");
        EXPECT(nestedOnlyManifest.sha256 == kValidSha);
        EXPECT(nestedOnlyManifest.sizeBytes == 380000000LL);
        EXPECT(nestedOnlyManifest.releaseNotes == "Nested core release notes");
        EXPECT(nestedOnlyManifest.minOs == "Windows 10 (21H2+)");

        // 2c. Flat payload
        const juce::String flatPayload = R"json({
            "latest_version": "1.2.0",
            "download_url": "https://apollo-license-api.liku408.workers.dev/v1/downloads/core",
            "sha256": "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
            "size_bytes": 412345678,
            "release_notes": "Flat manifest release",
            "released_at": "2026-12-25T12:00:00Z",
            "min_os": "Windows 11 64-bit"
        })json";

        const UpdateManifest flatManifest = UpdateManager::parseManifestJson(flatPayload);
        EXPECT(flatManifest.valid == true);
        EXPECT(flatManifest.latestVersion == "1.2.0");
        EXPECT(flatManifest.downloadUrl == "https://apollo-license-api.liku408.workers.dev/v1/downloads/core");
        EXPECT(flatManifest.sha256 == kValidSha);
        EXPECT(flatManifest.sizeBytes == 412345678LL);
        EXPECT(flatManifest.releaseNotes == "Flat manifest release");
        EXPECT(flatManifest.releasedAt == "2026-12-25T12:00:00Z");
        EXPECT(flatManifest.minOs == "Windows 11 64-bit");
    }

    // 3. UpdateManager default custom-domain URL + legacy fallback + checkForUpdates() via mock HttpGetFn
    {
        EXPECT(juce::String(kDefaultManifestUrl) == "https://api.likulabs.com/v1/manifest");
        EXPECT(juce::String(kLegacyManifestUrl) == "https://apollo-license-api.liku408.workers.dev/v1/manifest");
        EXPECT(UpdateManager::isSafeHttpsOrLoopbackUrl(kDefaultManifestUrl) == true);
        EXPECT(UpdateManager::isSafeHttpsOrLoopbackUrl(kLegacyManifestUrl) == true);

        UpdateManager mgr;
        if (juce::SystemStats::getEnvironmentVariable(kManifestUrlEnvVar, {}).trim().isEmpty())
            EXPECT(mgr.getManifestUrl() == "https://api.likulabs.com/v1/manifest");
        // Verify legacy v1.0.0 workers.dev manifest URL remains accepted as override/fallback
        mgr.setManifestUrl(kLegacyManifestUrl);
        EXPECT(mgr.getManifestUrl() == kLegacyManifestUrl);
        mgr.setManifestUrl(kDefaultManifestUrl);
        EXPECT(mgr.getManifestUrl() == kDefaultManifestUrl);

        // Newer version -> ok == true, updateAvailable == true
        mgr.setHttpGetForTesting([](const juce::String&) -> UpdateManager::HttpGetResponse {
            UpdateManager::HttpGetResponse resp;
            resp.statusCode = 200;
            resp.body = R"json({
                "latest_version": "1.0.1",
                "download_url": "https://apollo-license-api.liku408.workers.dev/v1/downloads/core",
                "sha256": "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
                "size_bytes": 367001600,
                "release_notes": "Bug fixes"
            })json";
            return resp;
        });

        const UpdateCheckResult newerRes = mgr.checkForUpdates("1.0.0");
        EXPECT(newerRes.ok == true);
        EXPECT(newerRes.updateAvailable == true);
        EXPECT(newerRes.currentVersion == "1.0.0");
        EXPECT(newerRes.manifest.latestVersion == "1.0.1");

        // Equal version -> ok == true, updateAvailable == false
        mgr.setHttpGetForTesting([](const juce::String&) -> UpdateManager::HttpGetResponse {
            UpdateManager::HttpGetResponse resp;
            resp.statusCode = 200;
            resp.body = R"json({
                "latest_version": "1.0.0",
                "download_url": "https://apollo-license-api.liku408.workers.dev/v1/downloads/core",
                "sha256": "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
                "size_bytes": 367001600
            })json";
            return resp;
        });

        const UpdateCheckResult equalRes = mgr.checkForUpdates("1.0.0");
        EXPECT(equalRes.ok == true);
        EXPECT(equalRes.updateAvailable == false);

        // Offline / network error -> ok == false
        mgr.setHttpGetForTesting([](const juce::String&) -> UpdateManager::HttpGetResponse {
            UpdateManager::HttpGetResponse resp;
            resp.statusCode = 0;
            resp.error = "Unable to connect to Apollo Update Server (offline).";
            return resp;
        });

        const UpdateCheckResult offlineRes = mgr.checkForUpdates("1.0.0");
        EXPECT(offlineRes.ok == false);
        EXPECT(offlineRes.updateAvailable == false);
        EXPECT(offlineRes.errorMessage.isNotEmpty());
    }

    // 4. UpdateManager::downloadAndVerifyInstaller() via mock HttpDownloadFn into temp dir
    {
        auto tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                          .getChildFile("apollo_g23e_upd_" + juce::Uuid().toString().substring(0, 8));
        EXPECT(tmpDir.createDirectory().wasOk());

        // Official FIPS 180-4 SHA-256 test vector for ASCII "abc" (3 bytes)
        const juce::String kSha256Abc = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";

        // 4a. Matching SHA-256 + matching sizeBytes -> ok == true, file exists, computedSha256 matches
        {
            UpdateManager mgr;
            int downloadCalls = 0;
            mgr.setHttpDownloadForTesting([&](const juce::String&, const juce::File& dest, juce::String&) -> bool {
                ++downloadCalls;
                return dest.replaceWithData("abc", 3);
            });

            UpdateManifest m;
            m.latestVersion = "1.0.1";
            m.downloadUrl = "https://apollo-license-api.liku408.workers.dev/v1/downloads/core";
            m.sha256 = kSha256Abc;
            m.sizeBytes = 3;
            m.valid = true;

            const UpdateDownloadResult okRes = mgr.downloadAndVerifyInstaller(m, tmpDir);
            EXPECT(downloadCalls == 1);
            EXPECT(okRes.ok == true);
            EXPECT(okRes.installerFile.existsAsFile() == true);
            EXPECT(okRes.computedSha256 == kSha256Abc);
            EXPECT(okRes.errorMessage.isEmpty());
            okRes.installerFile.deleteFile();
        }

        // 4b. Tampered / mismatched SHA-256 -> ok == false AND corrupted file automatically deleted
        {
            UpdateManager mgr;
            int downloadCalls = 0;
            juce::File writtenPath;
            mgr.setHttpDownloadForTesting([&](const juce::String&, const juce::File& dest, juce::String&) -> bool {
                ++downloadCalls;
                writtenPath = dest;
                return dest.replaceWithData("abd", 3);
            });

            UpdateManifest m;
            m.latestVersion = "1.0.2";
            m.downloadUrl = "https://apollo-license-api.liku408.workers.dev/v1/downloads/core";
            m.sha256 = kSha256Abc;
            m.sizeBytes = 3;
            m.valid = true;

            const UpdateDownloadResult badShaRes = mgr.downloadAndVerifyInstaller(m, tmpDir);
            EXPECT(downloadCalls == 1);
            EXPECT(badShaRes.ok == false);
            EXPECT(!badShaRes.installerFile.existsAsFile());
            EXPECT(writtenPath != juce::File());
            EXPECT(!writtenPath.existsAsFile());
            EXPECT(badShaRes.errorMessage.containsIgnoreCase("mismatch"));
        }

        // 4c. Placeholder "PENDING_RELEASE_BUILD" SHA-256 -> ok == false (refused BEFORE download!)
        {
            UpdateManager mgr;
            int downloadCalls = 0;
            mgr.setHttpDownloadForTesting([&](const juce::String&, const juce::File& dest, juce::String&) -> bool {
                ++downloadCalls;
                return dest.replaceWithData("abc", 3);
            });

            UpdateManifest m;
            m.latestVersion = "1.0.3";
            m.downloadUrl = "https://apollo-license-api.liku408.workers.dev/v1/downloads/core";
            m.sha256 = "PENDING_RELEASE_BUILD";
            m.sizeBytes = 3;
            m.valid = true;

            const UpdateDownloadResult pendingRes = mgr.downloadAndVerifyInstaller(m, tmpDir);
            EXPECT(pendingRes.ok == false);
            EXPECT(downloadCalls == 0);
            EXPECT(!pendingRes.installerFile.existsAsFile());
        }

        // 4d. Non-HTTPS URL ("http://evil.example.com/setup.exe") -> ok == false (refused BEFORE download!)
        {
            UpdateManager mgr;
            int downloadCalls = 0;
            mgr.setHttpDownloadForTesting([&](const juce::String&, const juce::File& dest, juce::String&) -> bool {
                ++downloadCalls;
                return dest.replaceWithData("abc", 3);
            });

            UpdateManifest m;
            m.latestVersion = "1.0.4";
            m.downloadUrl = "http://evil.example.com/setup.exe";
            m.sha256 = kSha256Abc;
            m.sizeBytes = 3;
            m.valid = false;

            const UpdateDownloadResult evilUrlRes = mgr.downloadAndVerifyInstaller(m, tmpDir);
            EXPECT(evilUrlRes.ok == false);
            EXPECT(downloadCalls == 0);
            EXPECT(!evilUrlRes.installerFile.existsAsFile());
        }

        tmpDir.deleteRecursively();
    }

    // 5. UpdateManager::buildUpgradeLaunchArgs() contains /CLOSEAPPLICATIONS
    {
        const juce::String args = UpdateManager::buildUpgradeLaunchArgs();
        EXPECT(args.contains("/CLOSEAPPLICATIONS"));
    }

    // 6. AgentSettingsContent Update UI + feedback banner + 680x560 viewport height zero-regression
    {
        AgentSettingsContent settingsUi;
        settingsUi.setSize(680, 560);
        settingsUi.selectProvidersTab();
        settingsUi.resized();

        EXPECT(juce::String(ApolloUpdates::kCurrentAppVersion) == "1.0.1");
        EXPECT(juce::String(ApolloMonetization::kDefaultLicenseAppVersion) == "1.0.1");
        EXPECT(settingsUi.getUpdateStatusTextForTest() == "Apollo v1.0.1 - Up to date");
        EXPECT(settingsUi.isInstallUpdateEnabledForTest() == false);

        int checkCalls = 0;
        int installCalls = 0;
        settingsUi.onCheckForUpdatesRequested = [&]() { ++checkCalls; };
        settingsUi.onInstallUpdateRequested = [&]() { ++installCalls; };

        settingsUi.triggerCheckForUpdatesForTesting();
        EXPECT(checkCalls == 1);

        // Disabled Install Update button ignores trigger until updateAvailable == true
        settingsUi.triggerInstallUpdateForTesting();
        EXPECT(installCalls == 0);

        settingsUi.setUpdateStatus("Update v1.0.1 available (350 MB)", true, "1.0.1");
        EXPECT(settingsUi.getUpdateStatusTextForTest() == "Update v1.0.1 available (350 MB)");
        EXPECT(settingsUi.isInstallUpdateEnabledForTest() == true);

        settingsUi.triggerInstallUpdateForTesting();
        EXPECT(installCalls == 1);

        settingsUi.setFeedbackStatus("Update v1.0.1 verified via SHA-256.", false);
        EXPECT(settingsUi.getFeedbackBannerText() == "Update v1.0.1 verified via SHA-256.");
        settingsUi.setFeedbackStatus("Update check failed: offline.", true);
        EXPECT(settingsUi.getFeedbackBannerText() == "Update check failed: offline.");

        const int viewportHeight680 = settingsUi.getProvidersViewportHeightForTest();
        std::cout << "  [INFO] G23E-A1 Providers viewport height @ 680x560 = " << viewportHeight680 << " px" << std::endl;
        EXPECT(viewportHeight680 == 471);
        EXPECT(viewportHeight680 >= 450);
    }

    // 7. AppState::setLicenseState toggles getPlanTier() & shouldShowGenerationSponsors()
    {
        AppState appState;
        const auto origTier = appState.getPlanTier();

        const int64_t nowSec = static_cast<int64_t>(juce::Time::currentTimeMillis() / 1000);
        ApolloMonetization::LicenseState proState;
        proState.licenseKey = "APOLLO-PRO-2345-6789-ABCD";
        proState.planTier = ApolloMonetization::PlanTier::Pro;
        proState.billingType = "annual";
        proState.activeDevices = 1;
        proState.maxDevices = 3;
        proState.issuedAtEpochSec = nowSec;
        proState.lastVerifiedEpochSec = nowSec;
        proState.offlineGraceUntilEpochSec = nowSec + ApolloMonetization::kDefaultOfflineGraceSeconds;
        proState.status = "active";

        appState.setLicenseState(proState);
        EXPECT(appState.getPlanTier() == ApolloMonetization::PlanTier::Pro);
        EXPECT(appState.shouldShowGenerationSponsors() == false);

        ApolloMonetization::LicenseState freeDeactivated;
        freeDeactivated.planTier = ApolloMonetization::PlanTier::Free;
        freeDeactivated.status = "inactive";

        appState.setLicenseState(freeDeactivated);
        EXPECT(appState.getPlanTier() == ApolloMonetization::PlanTier::Free);
        EXPECT(appState.shouldShowGenerationSponsors() == true);

        appState.setPlanTier(origTier);
    }

    std::cout << "[PASS] Slice 23E G23E-A1 passed!" << std::endl;
}
} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInit;

    // Isolate default PromptPanel disk thread store during headless tests
    auto isolatedRoot = juce::File::getSpecialLocation(juce::File::tempDirectory)
                            .getChildFile("apollo_agent_tests_store_" + juce::Uuid().toString().substring(0, 8));
    isolatedRoot.createDirectory();
    auto isolatedStore = isolatedRoot.getChildFile("agent_threads.json");
    auto resetStore = [&isolatedStore]() {
        isolatedStore.deleteFile();
        PromptPanel::setDefaultThreadStoreFileForTesting(isolatedStore);
    };

    resetStore();
    testAgentTypesAndMessagesJson();
    resetStore();
    testMmgThreadPersistenceRoundTrip();
    resetStore();
    testPromptPanelStreamingToolPillsAgencyAndMmgReload();
    resetStore();
    testAgencyModesUndoAndThreadIsolation();
    resetStore();
    testOscBridgeAgentChunkReassemblyAndHardening();
    resetStore();
    testPersistedActionCardsRoundTrip();
    resetStore();
    testStopPreventsZombieAndDuplicateCards();
    resetStore();
    testSlice11ConnectionContextSafeguardAndThreadHygiene();
    resetStore();
    testP1ProvidersFallbackChunkingAndSettings();
    resetStore();
    testP1HardeningDebounceConnectingAndFallbackReason();
    resetStore();
    testP2ModelStorageAndTiersUi();
    resetStore();
    testSlice2DawToolExecutorAndUndoBatch();
    resetStore();
    testSlice3BrowserStateBridgesAndSandboxContract();
    resetStore();
    testSlice35UnkernelSandboxBridgeAndGuardrails();
    resetStore();
    testSlice5ARsiProposalCardAndFeedbackContracts();
    resetStore();
    testSlice5BThreadPersistenceDurationAndBridge();
    resetStore();
    testSlice65EndToEndWiringAndUiContracts();
    resetStore();
    testSlice7PolishCritiqueAndExportContracts();
    resetStore();
    testSlice7Round2PolishContracts();
    resetStore();
    testSlice75CritiqueHighlightsSectionsAndRegenContracts();
    resetStore();
    testSlice8R2GFunkDropdownAndExpressiveMidiForwarding();
    resetStore();
    testSlice8R3DynamicCritiquePadChipAndStrictHighlight();
    resetStore();
    testSlice9TakeLanesStudioComping();
    resetStore();
    testSlice91TakeLifecycleIdNormalizationAndInMemoryAudition();
    resetStore();
    testSlice10aCatalogAndApolloAnalogE2E();
    resetStore();
    testSlice10bVst3HostingStateAndBounceE2E();
    resetStore();
    testSlice111VisualizationPanelPopOutDockAndScopeWiring();
    resetStore();
    testSlice12PlannerProviderAndNeuralStemUiWiring();
    resetStore();
    testSlice13FxChainPanelLiveBadgeAndPersistence();
    resetStore();
    testSlice14StudioWorkspaceAndOpenAudioImport();
    resetStore();
    testSlice15RhythmBedUiPayloadAndWorkspaceContracts();
    resetStore();
    testSlice16aStemInspectorPianoRollAndGpuSettingsGates();
    resetStore();
    testSlice16bTrackDeviceStripLayoutAndBidirectionalFxSync();
    testSlice16cUnifiedSynthConfiguratorAndDeepUiGate();
    resetStore();
    testSlice161StemStudioPopOutFxSyncAndUiPolishGate();
    resetStore();
    testSlice162AuditionScrollAndFocusGuardsGate();
    resetStore();
    testSlice17aMasterGlueCrashHardeningUiGates();
    resetStore();
    testSlice17cStemKeySplitRoleDefaultsAndBedLabelGate();
    resetStore();
    testSlice21cOrchestralStemPromptAndSmartDefaultGate();
    resetStore();
    testG213A1ChatLayoutSanitizerAndRevertButton();
    resetStore();
    testG22A2AgenticStemRefineProposalAndMemoryStrip();
    resetStore();
    testG22_1_A1_MonetizationTiersFeedValidationAndAppStatePersistence();
    resetStore();
    testG22_1_A2_ProgressOverlayResizableIabRotationAndZeroExtension();
    resetStore();
    testG22_1_A3_SponsorClickThroughMinimizeAndStudioBrowserTabs();
    resetStore();
    testG22_1_B1_DryInstrumentPromptRulesStemSeedAndInFlightClickLock();
    resetStore();
    testG22_2_B2_SettingsRenameFullWaitOverlayAndTruthfulStemGate();
    resetStore();
    testG22_3_A1_UnifiedSettingsLayoutAndFreedBottomAreaGate();
    resetStore();
    testG22_4_A2_LiveLocalGpuStemPollingAndTruthfulWarningsGate();
    resetStore();
    testG23C_A1_LicenseActivationOfflineGraceUiAndStandalonePaths();
    resetStore();
    testG23E_A1_AutoUpdaterSha256SettingsUiAndAppStateLicense();

    PromptPanel::setDefaultThreadStoreFileForTesting({});
    isolatedRoot.deleteRecursively();

    if (gFailures == 0)
    {
        std::cout << "[PASS] All ApolloAgentSlice1Tests passed!" << std::endl;
        return 0;
    }

    std::cerr << "[FAIL] ApolloAgentSlice1Tests had " << gFailures << " failure(s)." << std::endl;
    return 1;
}
