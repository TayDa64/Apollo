/*
  ==============================================================================

    OSCBridge.h
    
    OSC communication bridge for Python backend.

  ==============================================================================
*/

#pragma once

#include <juce_osc/juce_osc.h>
#include <juce_core/juce_core.h>
#include <cstdint>
#include <functional>
#include <unordered_map>
#include <vector>
#include "Messages.h"

//==============================================================================
/**
    Connection state for the OSC bridge.
    Provides clear UI feedback about current status.
*/
enum class ConnectionState
{
    Disconnected,       // No connection established
    Connecting,         // Attempting to connect (waiting for pong)
    Connected,          // Server responded, ready for requests
    Generating,         // Generation in progress
    Canceling,          // Cancel requested, waiting for confirmation
    Error               // Connection error occurred
};

/**
    Convert ConnectionState to a user-friendly string for UI display.
*/
inline juce::String connectionStateToString(ConnectionState state)
{
    switch (state)
    {
        case ConnectionState::Disconnected: return "Disconnected";
        case ConnectionState::Connecting:   return "Connecting...";
        case ConnectionState::Connected:    return "Connected";
        case ConnectionState::Generating:   return "Generating...";
        case ConnectionState::Canceling:    return "Canceling...";
        case ConnectionState::Error:        return "Error";
        default:                            return "Unknown";
    }
}

//==============================================================================
/**
    OSC communication bridge for connecting to Python backend.
    
    Handles:
    - Sending generation requests
    - Receiving progress updates
    - Connection management with timeout/retry
    - Request/response correlation via request_id
*/
class OSCBridge : public juce::OSCReceiver::Listener<juce::OSCReceiver::MessageLoopCallback>,
                  private juce::Timer
{
public:
    //==============================================================================
    /**
        Listener interface for OSC events.
    */
    class Listener
    {
    public:
        virtual ~Listener() = default;
        
        virtual void onConnectionStateChanged(ConnectionState newState) {}
        virtual void onConnectionStatusChanged(bool connected) {}  // Legacy, calls onConnectionStateChanged
        virtual void onProgress(float percent, const juce::String& step, const juce::String& message) {}
        virtual void onGenerationAcknowledged(const juce::String& requestId, const juce::String& taskId)
        {
            juce::ignoreUnused(requestId, taskId);
        }
        virtual void onGenerationComplete(const GenerationResult& result) {}
        virtual void onError(int code, const juce::String& message) {}
        virtual void onInstrumentsLoaded(const juce::String& json) {}
        virtual void onGenresReceived(const juce::String& json) { juce::ignoreUnused(json); }
        
        /** Called when server reports a schema version mismatch (non-fatal warning). */
        virtual void onSchemaVersionWarning(int clientVersion, int serverVersion, const juce::String& message) 
        { juce::ignoreUnused(clientVersion, serverVersion, message); }

        // Analyze callbacks
        virtual void onAnalyzeResultReceived(const AnalyzeResult& result) {}
        virtual void onAnalyzeError(int code, const juce::String& message) { juce::ignoreUnused(code, message); }
        
        // Expansion callbacks
        virtual void onExpansionListReceived(const juce::String& json) {}
        virtual void onExpansionInstrumentsReceived(const juce::String& json) {}
        virtual void onExpansionResolveReceived(const juce::String& json) {}
        
        // Take callbacks
        virtual void onTakesAvailable(const juce::String& json) {}
        virtual void onTakeSelected(const juce::String& track, const juce::String& takeId) {}
        virtual void onTakeRendered(const juce::String& track, const juce::String& outputPath) {}

        // Producer Agent Bridge callbacks
        virtual void onAgentStreamChunkReceived(const AgentStreamChunk& chunk) { juce::ignoreUnused(chunk); }
        virtual void onAgentReplyReceived(const AgentChatReply& reply) { juce::ignoreUnused(reply); }
        virtual void onAgentProvidersReceived(const juce::String& json) { juce::ignoreUnused(json); }
        virtual void onAgentSettingsReceived(const juce::String& json) { juce::ignoreUnused(json); }
        virtual void onAgentUsageReceived(const juce::String& json) { juce::ignoreUnused(json); }
        virtual void onAgentMemoryReceived(const juce::String& json) { juce::ignoreUnused(json); }
        virtual void onAgentProviderProbeReceived(const juce::String& json) { juce::ignoreUnused(json); }
        virtual void onAgentProviderLoginReceived(const juce::String& json) { juce::ignoreUnused(json); }
        virtual void onAgentRegistryReceived(const juce::String& json) { juce::ignoreUnused(json); }
        virtual void onAgentBrowserInfoReceived(const juce::String& json) { juce::ignoreUnused(json); }
    };
    
    //==============================================================================
    // Timeout and retry configuration
    static constexpr int PingTimeoutMs = 5000;          // 5 seconds to wait for pong
    static constexpr int PingIntervalMs = 3000;         // Ping every 3 seconds when connected
    static constexpr int MaxReconnectBackoffMs = 5000;  // Maximum backoff delay
    static constexpr int InitialReconnectDelayMs = 250; // Starting backoff delay
    static constexpr int RequestAckTimeoutMs = 5000;    // 5 seconds to wait for generation start ack
    static constexpr int ActivityTimeoutMs = 30000;     // 30 seconds of silence during generation = timeout
    
    //==============================================================================
    OSCBridge(int receivePort = 9001, int sendPort = 9000, 
              const juce::String& host = "127.0.0.1");
    ~OSCBridge() override;
    
    //==============================================================================
    // Connection management
    bool connect();
    void disconnect();
    bool isConnected() const { return connectionState == ConnectionState::Connected 
                                   || connectionState == ConnectionState::Generating; }
    
    ConnectionState getConnectionState() const { return connectionState; }
    juce::String getConnectionStateString() const { return connectionStateToString(connectionState); }
    
    /** Get the current request ID being processed (empty if none). */
    juce::String getCurrentRequestId() const { return currentRequestId; }
    
    //==============================================================================
    // Outgoing messages
    void sendGenerate(const GenerationRequest& request);
    void sendRegenerate(const RegenerationRequest& request);
    void sendControlsSet(const juce::var& overrides);
    void sendControlsClear(const juce::StringArray& keys = {});
    void sendAnalyzeFile(const juce::File& file, bool verbose = false);
    void sendAnalyzeUrl(const juce::String& url, bool verbose = false);
    void sendCancel(const juce::String& taskId = {});
    void sendPing();
    void sendShutdown();
    void sendGetInstruments(const juce::StringArray& paths, const juce::String& cacheDir = {});
    void sendGenresRequest();
    void sendFXChain(const juce::String& fxChainJson);  // Send FX chain for offline render parity
    
    // Expansion management
    void sendExpansionList();
    void sendExpansionInstruments(const juce::String& expansionId);
    void sendExpansionResolve(const juce::String& instrument, const juce::String& genre);
    void sendExpansionImport(const juce::String& path);
    void sendExpansionScan(const juce::String& directory);
    void sendExpansionEnable(const juce::String& expansionId, bool enabled);
    
    // Take management
    void sendSelectTake(const juce::String& track, const juce::String& takeId);
    void sendCompTakes(const TakeCompRequest& request);
    void sendRenderTake(const TakeRenderRequest& request);

    // Producer Agent Bridge
    void sendAgentChat(const AgentChatRequest& request);
    void sendAgentCancel(const juce::String& requestId);
    void sendAgentProvidersRequest();
    void sendAgentSettingsGet();
    void sendAgentSettingsUpdate(const juce::String& patchJson);
    void sendAgentUsageGet();
    void sendAgentUsageReset(const juce::String& hostId = {});
    void sendAgentMemoryGet(const juce::String& projectId = {});
    void sendAgentMemoryFeedback(const juce::String& feedbackJson);
    void sendAgentProviderProbe(const juce::String& providerId);
    void sendAgentProviderLogin(const juce::String& providerId, const juce::String& methodId = {});
    void sendAgentProviderKeySet(const juce::String& providerId, const juce::String& apiKey);
    void sendAgentProviderKeyDelete(const juce::String& providerId);
    void sendAgentRegistryGet();
    void sendAgentBrowserInfoGet();
    
    //==============================================================================
    // Listeners
    void addListener(Listener* listener);
    void removeListener(Listener* listener);

    /** Feed a constructed OSC message directly into the receive pipeline (headless tests/diagnostics). */
    void processIncomingOscMessage(const juce::OSCMessage& message) { oscMessageReceived(message); }

    /** Number of currently buffered partial /agent/chunk transfers (diagnostics/tests). */
    size_t getPendingAgentChunkTransferCount() const { return agentChunkAssembly.size(); }

    /** Override monotonic chunk eviction clock for deterministic stale-transfer tests. */
    void setChunkClockForTesting(std::function<int64_t()> clockFn) { chunkClockProvider = std::move(clockFn); }

    /** Bind only the UDP OSCReceiver on a local port without starting reconnect/ping timers (tests). */
    bool bindReceiverForTesting(int port) { return receiver.connect(port); }
    
private:
    //==============================================================================
    // Timer callback for ping/timeout handling
    void timerCallback() override;
    
    //==============================================================================
    // OSCReceiver::Listener
    void oscMessageReceived(const juce::OSCMessage& message) override;
    void oscBundleReceived(const juce::OSCBundle& bundle) override;
    
    //==============================================================================
    // Message handlers
    void handleProgress(const juce::OSCMessage& message);
    void handleComplete(const juce::OSCMessage& message);
    void handleError(const juce::OSCMessage& message);
    void handlePong(const juce::OSCMessage& message);
    void handleStatus(const juce::OSCMessage& message);
    void handleInstrumentsLoaded(const juce::OSCMessage& message);
    void handleGenresResponse(const juce::OSCMessage& message);

    // Analyze handlers
    void handleAnalyzeResult(const juce::OSCMessage& message);
    
    // Expansion handlers
    void handleExpansionList(const juce::OSCMessage& message);
    void handleExpansionInstruments(const juce::OSCMessage& message);
    void handleExpansionInstrumentsChunk(const juce::OSCMessage& message);
    void handleExpansionResolve(const juce::OSCMessage& message);
    
    // Take handlers
    void handleTakesAvailable(const juce::OSCMessage& message);
    void handleTakeSelected(const juce::OSCMessage& message);
    void handleTakeRendered(const juce::OSCMessage& message);

    // Producer Agent Bridge handlers
    void handleAgentStream(const juce::OSCMessage& message);
    void handleAgentReply(const juce::OSCMessage& message);
    void handleAgentProviders(const juce::OSCMessage& message);
    void handleAgentSettings(const juce::OSCMessage& message);
    void handleAgentUsage(const juce::OSCMessage& message);
    void handleAgentMemory(const juce::OSCMessage& message);
    void handleAgentProviderProbe(const juce::OSCMessage& message);
    void handleAgentProviderLogin(const juce::OSCMessage& message);
    void handleAgentRegistry(const juce::OSCMessage& message);
    void handleAgentBrowserInfo(const juce::OSCMessage& message);
    void handleAgentChunk(const juce::OSCMessage& message);
    void dispatchAgentJsonPayload(const juce::String& targetAddress, const juce::String& jsonStr);
    static bool isSupportedAgentChunkTarget(const juce::String& targetAddress);
    int64_t getChunkNowMs() const;
    
    //==============================================================================
    void sendMessage(const juce::String& address, const juce::String& jsonPayload = {});
    void setConnectionState(ConnectionState newState);
    void attemptReconnect();
    void resetReconnectBackoff();
    
    //==============================================================================
    juce::OSCReceiver receiver;
    juce::OSCSender sender;
    
    juce::String host;
    int sendPort;
    int receivePort;
    
    // Connection state machine
    ConnectionState connectionState = ConnectionState::Disconnected;
    bool connected = false;  // Legacy compatibility
    
    // Request tracking
    juce::String currentRequestId;
    juce::String currentAnalyzeRequestId;

    struct ChunkAssembly
    {
        int totalChunks = 0;
        int receivedChunks = 0;
        juce::StringArray chunks;
        std::vector<uint8_t> received;
        int64_t lastUpdatedMs = 0;
        uint64_t lastUpdatedSeq = 0;
    };

    std::unordered_map<std::string, ChunkAssembly> expansionInstrumentsChunkAssembly;
    std::unordered_map<std::string, ChunkAssembly> agentChunkAssembly;
    uint64_t chunkUpdateSequence = 0;
    std::function<int64_t()> chunkClockProvider;
    
    // Timing
    std::atomic<int64_t> lastPongTime { 0 };
    std::atomic<int64_t> lastPingSentTime { 0 };
    std::atomic<int64_t> lastMessageReceivedTime { 0 };
    std::atomic<int64_t> generationStartTime { 0 };
    bool isRequestAcknowledged = false;

    int reconnectDelayMs = InitialReconnectDelayMs;
    bool reconnectScheduled = false;
    
    juce::ListenerList<Listener> listeners;
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(OSCBridge)
};
