/*
  ==============================================================================

    PromptPanel.h
    
    Full-vertical, collapsible Producer Agent Rail supporting modular modes:
    - Chat mode: live-streaming conversational threads (persisted in .mmg),
      universal ACP provider selector, Agency Mode switcher (Ask | 1-Click | Auto),
      collapsible tool activity pills, toggleable session context chip, and
      modular Agent Settings/Usage/Memory dialog.
    - Builder mode: structured studio prompt form with clickable quick-tag chips.
    - Reserved modular ViewMode slot for Slice 3 internal Browser tab.

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <atomic>
#include <unordered_map>
#include "../Application/AppState.h"
#include "../Application/UpdateManager.h"
#include "../Communication/AgentBridgeClient.h"
#include "../Communication/Messages.h"
#include "../Project/AgentThreadState.h"
#include "Agent/AgentTypes.h"
#include "Agent/AgentSettingsDialog.h"
#include "PromptHistoryManager.h"

//==============================================================================
class PromptPanel  : public juce::Component,
                    public juce::FileDragAndDropTarget,
                    public PromptHistoryComponent::Listener,
                    private AppState::Listener
{
public:
    static constexpr int kCollapsedWidth = 34;

    // Slice 5B Duration selector preset IDs (bar presets use their bar count directly)
    static constexpr int kDurationAutoId = 1000;
    static constexpr int kDuration1MinId = 1060;
    static constexpr int kDuration2MinId = 1120;
    static constexpr int kDuration3MinId = 1180;
    static constexpr int kDuration4MinId = 1240;

    struct ResolvedDuration
    {
        int bars = 8;
        double durationSeconds = 0.0;
        bool explicitDuration = false;
    };

    //==============================================================================
    explicit PromptPanel(AppState& state, const juce::File& threadStoreOverride = {});
    ~PromptPanel() override;

    //==============================================================================
    void paint(juce::Graphics&) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& event) override;
    
    //==============================================================================
    /** Listener for prompt/agent panel events */
    class Listener
    {
    public:
        virtual ~Listener() = default;
        virtual void generateRequested(const juce::String& prompt) = 0;
        virtual void cancelRequested() = 0;
        virtual void analyzeFileRequested(const juce::File& file) = 0;
        virtual void analyzeUrlRequested(const juce::String& url) = 0;
        virtual void agentChatRequested(const AgentChatRequest& request) { juce::ignoreUnused(request); }
        virtual void agentCancelRequested(const juce::String& requestId) { juce::ignoreUnused(requestId); }
        virtual void agentSettingsGetRequested() {}
        virtual void agentSettingsUpdateRequested(const juce::String& patchJson) { juce::ignoreUnused(patchJson); }
        virtual void agentUsageGetRequested() {}
        virtual void agentUsageResetRequested(const juce::String& hostId) { juce::ignoreUnused(hostId); }
        virtual void agentMemoryGetRequested(const juce::String& projectId) { juce::ignoreUnused(projectId); }
        virtual void agentMemoryFeedbackRequested(const juce::String& feedbackJson) { juce::ignoreUnused(feedbackJson); }
        virtual void agentProviderProbeRequested(const juce::String& providerId) { juce::ignoreUnused(providerId); }
        virtual void agentProviderLoginRequested(const juce::String& providerId, const juce::String& methodId)
        {
            juce::ignoreUnused(providerId, methodId);
        }
        virtual void agentProviderKeySetRequested(const juce::String& providerId, const juce::String& apiKey)
        {
            juce::ignoreUnused(providerId, apiKey);
        }
        virtual void agentProviderKeyDeleteRequested(const juce::String& providerId) { juce::ignoreUnused(providerId); }
        virtual void agentRegistryGetRequested() {}
        virtual void agentApplyParametersRequested(int bpm, const juce::String& genre, bool undoable)
        {
            juce::ignoreUnused(bpm, genre, undoable);
        }
        virtual void agentApplyDawActionsRequested(const std::vector<DawActionSpec>& actions,
                                                   const juce::String& transactionName)
        {
            juce::ignoreUnused(actions, transactionName);
        }
        virtual void agentUndoRequested() {}
        virtual void agentDiagnosticRepairRequested(const VerifierDiagnosticInfo& diagnostic)
        {
            juce::ignoreUnused(diagnostic);
        }
        virtual void agentRsiFeedbackEmitted(const ProducerFeedbackPayload& feedback)
        {
            juce::ignoreUnused(feedback);
        }
        virtual void agentRsiProposalActionDispatched(const juce::String& method,
                                                      const juce::String& proposalId,
                                                      const juce::String& genreId)
        {
            juce::ignoreUnused(method, proposalId, genreId);
        }
        virtual void sidebarCollapseToggled(bool collapsed) { juce::ignoreUnused(collapsed); }
    };
    
    void addListener(Listener* listener);
    void removeListener(Listener* listener);
    
    /** Get the current prompt text */
    juce::String getPromptText() const;
    
    /** Get the current negative prompt text */
    juce::String getNegativePromptText() const;
    
    /** Get combined prompt (main + negative for Python backend) */
    juce::String getCombinedPrompt() const;
    
    /** Set the prompt text */
    void setPromptText(const juce::String& text);
    
    /** Append text to the current prompt */
    void appendToPrompt(const juce::String& text);
    
    /** Set the negative prompt text */
    void setNegativePromptText(const juce::String& text);
    
    /** Enable/disable the generate button */
    void setGenerateEnabled(bool enabled);

    /** Collapse/expand the full-vertical Agent Rail */
    void setCollapsed(bool shouldCollapse);
    bool isCollapsed() const { return collapsed; }

    /** Currently selected agent provider ID (e.g. "apollo_local", "claude_sdk") */
    juce::String getSelectedProviderId() const;
    bool selectProviderById(const juce::String& providerId);

    /** Slice 12: Canonical planner provider ID & clean UI label for Generate routing */
    juce::String getSelectedPlannerProviderId() const;
    juce::String getSelectedPlannerProviderDisplayName() const;

    /** Agency mode (Ask | 1-Click | Auto) */
    AgencyMode getAgencyMode() const { return agencyMode; }
    void setAgencyMode(AgencyMode mode, bool persist = true);

    /** Session context chip state */
    bool isSessionContextAttached() const { return sessionContext.attached; }
    void setSessionContextAttached(bool attached, bool persist = true);
    void setSessionContext(const SessionContextSnapshot& snapshot);
    void setActiveBrowserUrl(const juce::String& url);
    void prefillComposerForBrowserReference(const juce::String& url, const juce::String& promptSuffix = {});
    SessionContextSnapshot getSessionContext() const { return buildCurrentContextSnapshot(); }

    /** Thread & .mmg / durable local disk (~/.apollo/agent_threads.json) persistence control */
    juce::String getActiveThreadId() const { return activeThreadId; }
    void selectThread(const juce::String& threadId) { switchToThread(threadId); }
    juce::String createOrReuseNewThread();
    bool renameThread(const juce::String& threadId, const juce::String& newTitle);
    bool deleteCurrentThread();
    void reloadThreadsFromProjectState();

    static juce::File getDefaultThreadStoreFile();
    static void setDefaultThreadStoreFileForTesting(const juce::File& file);
    void setThreadStoreFileForTesting(const juce::File& file);
    juce::File getThreadStoreFile() const { return threadStoreFile; }
    juce::String saveAgentThreadsToJson() const;
    juce::var buildAgentThreadsJsonVar() const;
    bool loadAgentThreadsFromJson(const juce::String& jsonStr, bool persistToDisk = false);
    bool loadAgentThreadsFromVar(const juce::var& rootVar, bool persistToDisk = false);
    bool saveThreadsToDisk() const;
    bool loadThreadsFromDisk();

    /** Slice 5B: Accurate duration / BPM / meter helpers & prompt-duration respect */
    static int computeBarsFromDuration(double seconds,
                                       double bpm,
                                       int timeSigNum = 4,
                                       int timeSigDen = 4,
                                       int phraseUnit = 4,
                                       int minBars = 4,
                                       int maxBars = 256);
    static double extractRequestedDurationSeconds(const juce::String& prompt);
    static int extractRequestedBars(const juce::String& prompt);
    static int extractPromptBpm(const juce::String& prompt, int fallbackBpm);
    static std::pair<int, int> extractPromptTimeSignature(const juce::String& prompt,
                                                          const juce::String& genre = {});
    ResolvedDuration resolveDurationForPrompt(const juce::String& prompt) const;
    int getSelectedDurationPresetId() const { return barsPillCombo.getSelectedId(); }
    juce::String getSelectedDurationLabel() const { return barsPillCombo.getText(); }
    void setSelectedDurationPreset(int presetId, bool persist = true);
    int getPersistedDurationPresetIdForActiveThread() const;
    void selectDurationPresetForTesting(int presetId);
    double getLastResolvedDurationSeconds() const { return lastResolvedDurationSeconds; }
    bool wasLastDurationExplicit() const { return lastExplicitDuration; }

    /** Slice 7 (#5): Empty-prompt auto-synthesis from active studio genre, mix & BPM context */
    void setActiveGenreAndBpmForPromptSynthesis(const juce::String& genreName,
                                                const juce::String& activeMixLabel,
                                                int bpm);
    juce::String synthesizeDefaultPromptIfEmpty() const;

    /** Slice 7 (#6 & #7b): Critique sections, live Arranger highlighting & targeted repair callbacks */
    void setSongSectionsForCritique(const std::vector<CritiqueSectionSpec>& sections);
    const std::vector<CritiqueSectionSpec>& getSongSectionsForCritique() const { return critiqueSections; }
    void setSongTracksForCritique(const juce::StringArray& trackRoles);
    const juce::StringArray& getSongTracksForCritique() const { return critiqueTrackRoles; }
    void syncSongTracksForCritiqueFromProjectState();
    static juce::StringArray extractTrackRolesFromTrackNames(const juce::StringArray& trackNames);
    static std::vector<CritiqueSectionSpec> extractSectionsFromGenerationResult(const GenerationResult& result,
                                                                                int fallbackTotalBars = 64);
    void appendRegenerationNoticeCard(const juce::String& title,
                                      const juce::String& body,
                                      bool attachCritiqueControls = false);
    void setNextCompletionCardOverride(const juce::String& header,
                                       const juce::String& body,
                                       bool showRevertRegenButton = false);
    ProducerFeedbackPayload buildCritiquePayload(int binaryLabel,
                                                 const juce::String& opinionMarkdown,
                                                 const juce::StringArray& sectionNames,
                                                 const std::vector<std::pair<int, int>>& barRanges,
                                                 const juce::StringArray& trackRoles) const;

    std::function<void(const juce::StringArray& sectionNames,
                       const std::vector<std::pair<int, int>>& barRanges,
                       const juce::StringArray& trackRoles)> onHighlightedSectionsChanged;
    std::function<void(const ProducerFeedbackPayload& payload)> onSaveProducerCritique;
    std::function<void(const ProducerFeedbackPayload& payload)> onRepairHighlightedRequested;
    std::function<void()> onRevertRegenerationRequested;

    /** Slice 7 (#10): Sanitize multi-line status/error detail to a crisp single line */
    static juce::String sanitizeSingleLineStatus(const juce::String& raw, int maxChars = 64);

    /** Slice 22: Agentic Refine Stem context, callbacks, proposal extraction & headless test helpers */
    struct StemRefineContext
    {
        int projectTrackIndex = -1;
        int audioTrackId = -1;
        int clipOrdinal = -1;
        juce::String trackName;
        juce::String role;
        int startBar = 1;
        int durationBars = 16;
        float approxLufs = -120.0f;
        float peakDbfs = -120.0f;
        juce::String conditioningMode;
        juce::String songGenre;
        int songBpm = 0;
        juce::String songKey;
        juce::String songMode;
        juce::String songPrompt;
        juce::String songSectionsSummary;
        juce::String activeTracksSummary;
        juce::String userDirection;
    };

    std::function<void(const StemRefineContext& ctx, const juce::String& stemPrompt, const juce::String& conditioningMode)> onReplaceStemFromAgent;
    std::function<void(const StemRefineContext& ctx, const juce::String& stemPrompt, const juce::String& conditioningMode)> onNewStemFromAgent;
    std::function<bool()> isNeuralStemInFlight;

    void triggerAgenticStemRefine(const StemRefineContext& ctx);
    static juce::String buildAgenticStemRefinePromptForTest(const StemRefineContext& ctx);
    static bool extractStemProposal(const juce::String& reply, juce::String& outStemPrompt, juce::String& outMode);

    /** Strip any [Memory: ...] metadata block from visible prose or suggested prompts */
    static juce::String stripMemoryDiagnostics(const juce::String& raw);
    static juce::String stripMemoryDiagnosticsForTest(const juce::String& raw);
    static bool extractStemProposalForTest(const juce::String& reply, juce::String& outStemPrompt, juce::String& outMode);
    void simulateStemRefineReplyForTest(const StemRefineContext& ctx, const juce::String& reply);
    void resetStemActionDebounceForTest() { recentStemProposalClickMs.clear(); }
    static juce::String sanitizeSuggestedPrompt(const juce::String& raw);
    static juce::String sanitizeSuggestedPromptForTest(const juce::String& raw);

    struct ChatCardLayoutAudit
    {
        int bodyBottom = 0;
        int promptBoxTop = 0;
        int promptBoxBottom = 0;
        int totalHeight = 0;
        bool hasRevertButton = false;
    };

    static ChatCardLayoutAudit auditCardLayoutForTest(const juce::String& body,
                                                      const juce::String& suggestedPrompt,
                                                      int cardWidth,
                                                      bool withRevertButton = false);

    /** Slice 5B: Compact Vocal Pocket mode & additive bridge helpers */
    bool isVocalPocketEnabled() const { return vocalPocketEnabled; }
    void setVocalPocketEnabled(bool enabled);
    void setBridgeEndpointUrl(const juce::String& url) { rsiBridgeClient.setEndpointUrl(url); }
    juce::String getBridgeEndpointUrl() const { return rsiBridgeClient.getEndpointUrl(); }
    juce::var buildGenerationOptionsVar() const;
    void triggerOrchestrateVocalOverdub();
    void showStatusNotice(const juce::String& status, const juce::String& detail = {});
    juce::var requestComposeGenreMix(const GenreMixRecipeSpec& recipe,
                                     AgentBridgeClient::ResponseCallback onResponse = {});
    juce::var requestOrchestrateVocalOverdub(const VocalOverdubRequestSpec& request,
                                             AgentBridgeClient::ResponseCallback onResponse = {});
    juce::var syncThreadsToBridge(const juce::String& storagePath = {},
                                  AgentBridgeClient::ResponseCallback onResponse = {});
    juce::var syncThreadsFromBridge(const juce::String& storagePath = {},
                                    AgentBridgeClient::ResponseCallback onResponse = {});

    /** Push a live streaming chunk into the active chat card */
    void appendAgentStreamChunk(const AgentStreamChunk& chunk);

    /** Push an incoming finalized Agent Bridge reply into the conversation thread */
    void appendAgentReply(const AgentChatReply& reply);

    /** Push a reference audio analysis summary card into the conversation thread */
    void appendReferenceAnalysisCard(const juce::String& summary, const juce::String& promptHints);

    /** Push a generation result diagnostic card into the conversation thread (Slice 5A) */
    void appendGenerationDiagnosticCard(const GenerationResult& result);

    /** Display verifier diagnostic & optional audio audit badge on the active generation card (Slice 6.5) */
    void displayGenerationDiagnostic(const juce::String& verifierDiagnosticJson,
                                     const juce::String& audioAuditJson = {});

    /** Additive Slice 6.5 live wiring callbacks */
    std::function<void()> onGenrePacksChanged;
    std::function<void()> onOrchestrateVocalOverdubRequested;
    std::function<void(const juce::String& diagnosticJson)> onRepairGenerationRequested;
    std::function<void(const juce::String& prompt, const juce::var& options)> onGenerateRequested;

    /** Render or update human-gated GenrePack proposal diff cards from rsi/list_proposals JSON */
    void updateRsiProposalsFromJson(const juce::String& json);

    /** Render or update a single human-gated GenrePack proposal diff card (never auto-approved) */
    void appendRsiProposalCard(const RsiProposalCardData& proposal);

    /** Query pending GenrePack proposals via AgentBridgeClient::listRsiProposals */
    void refreshRsiProposals(const juce::String& genreId = {}, const juce::String& status = "pending");

    /** Emit non-blocking kept/undone ProducerFeedbackV1 payload via AgentBridgeClient */
    void emitActionCardFeedback(const juce::String& signalType,
                                int binaryLabel,
                                const juce::String& genreId = {},
                                const juce::String& providerTag = {},
                                double verifierReward = -1.0,
                                double dwellSeconds = 0.0);

    /** Access the additive Slice 5A JSON-RPC client (also injectable for headless tests) */
    AgentBridgeClient& getRsiBridgeClient() { return rsiBridgeClient; }

    /** Access the Slice 23E in-app update manager (also injectable for headless tests) */
    ApolloUpdates::UpdateManager& getUpdateManager() noexcept { return updateManager; }
    const ApolloUpdates::UpdateManager& getUpdateManager() const noexcept { return updateManager; }
    bool hasCachedAvailableUpdate() const noexcept { return hasAvailableUpdate; }
    juce::String getCachedUpdateStatusText() const { return cachedUpdateStatusText; }

    /** Update provider selector options from /agent/providers_response JSON */
    void updateProvidersFromJson(const juce::String& json);

    /** Update cached settings/usage/memory/registry/probe/login JSON and refresh open settings dialog */
    void updateAgentSettingsFromJson(const juce::String& json);
    void updateAgentUsageFromJson(const juce::String& json);
    void updateAgentMemoryFromJson(const juce::String& json);
    void updateAgentRegistryFromJson(const juce::String& json);
    void updateAgentProviderProbeFromJson(const juce::String& json);
    void updateAgentProviderLoginFromJson(const juce::String& json);

    /** Open the modular Agent Settings / Auth / Usage / Memory dialog */
    void openAgentSettingsDialog(bool focusProvidersTab = false);
    /** Slice 12: Open Agent Settings focused directly on the Neural Stems section */
    void openNeuralStemsSettingsDialog();

    /** Stop an active agent stream turn, finalizing the partial card and ignoring late chunks/replies */
    bool stopActiveAgentStream();

    /** Inspection helpers for unit testing and diagnostics */
    bool isBackendConnected() const { return isConnected; }
    juce::String getContextChipLabel() const { return contextChipButton.getButtonText(); }
    juce::String getContextChipTooltip() { return contextChipButton.getTooltip(); }
    int getChatCardCount() const { return chatCards.size(); }
    bool isAgentStreamActive() const { return isAgentStreaming; }
    juce::String getLastCardHeaderText() const;
    juce::String getLastCardBodyText() const;
    juce::String getLastCardBodyTextForTest() const;
    int getLastCardToolCount() const;
    bool isLastCardToolsExpanded() const;
    void toggleLastCardToolsExpanded();
    juce::String getLastCardPrimaryActionLabel() const;
    juce::String getLastCardSecondaryActionLabel() const;
    juce::String getLastCardTertiaryActionLabel() const;
    juce::String getLastCardPrimaryButtonLabel() const;
    juce::String getLastCardSecondaryButtonLabel() const;
    juce::String getLastCardTertiaryButtonLabel() const;
    void triggerLastCardPrimaryAction();
    void triggerLastCardSecondaryAction();
    void triggerLastCardTertiaryAction();
    juce::String getLastCardDiagnosticBadgeText() const;
    bool isLastCardRepairButtonVisible() const;
    void triggerLastCardRepairAction();
    bool isLastCardRevertButtonVisible() const;
    bool isLastCardRevertButtonEnabled() const;
    juce::String getLastCardRevertButtonLabel() const;
    void triggerLastCardRevertAction();
    int getRsiProposalCardCount() const;
    juce::String getLastProposalCardStatus() const;
    juce::String getLastProposalCardGenreId() const;
    juce::String getLastProposalCardParetoSummary() const;
    juce::StringArray getLastProposalCardDiffLines() const;
    juce::String getProviderDisplayLabel(const juce::String& providerId) const;
    juce::String getGenerationStatusText() const { return generationStatusLabel.getText(); }
    juce::String getGenerationDetailText() const { return generationDetailLabel.getText(); }
    juce::String getGenerationDetailTooltip() { return generationDetailLabel.getTooltip(); }
    juce::String getSettingsButtonLabelForTest() const { return settingsButton.getButtonText(); }
    juce::Rectangle<int> getSettingsButtonBoundsForTest() const { return settingsButton.getBounds(); }
    bool isLastCardCritiqueAvailable() const;
    bool isLastCardCritiqueExpanded() const;
    void setLastCardCritiqueExpanded(bool expanded);
    juce::StringArray getLastCardCritiqueSectionChipLabels() const;
    juce::StringArray getLastCardCritiqueTrackChipLabels() const;
    int getChatScrollY() const { return chatViewport.getViewPositionY(); }
    void setChatScrollYForTesting(int y) { chatViewport.setViewPosition(0, juce::jmax(0, y)); }
    int getChatContentHeight() const { return chatContainer.getHeight(); }
    void setLastCardCritiqueOpinionForTesting(const juce::String& markdown);
    void toggleLastCardCritiqueSectionForTesting(const juce::String& sectionName);
    void toggleLastCardCritiqueTrackForTesting(const juce::String& trackRole);
    void triggerLastCardSaveCritiqueForTesting();
    void triggerLastCardRepairHighlightedForTesting();
    void triggerAskAgentForTesting() { triggerAskAgent(); }
    void triggerGenerateForTesting() { triggerGenerate(); }
    
    /** Get the prompt history manager */
    PromptHistoryManager& getHistoryManager() { return historyManager; }
    
    //==============================================================================
    // PromptHistoryComponent::Listener
    void promptSelected(const PromptEntry& entry) override;
    
    //==============================================================================
    // FileDragAndDropTarget
    bool isInterestedInFileDrag(const juce::StringArray& files) override;
    void fileDragEnter(const juce::StringArray& files, int x, int y) override;
    void fileDragExit(const juce::StringArray& files) override;
    void filesDropped(const juce::StringArray& files, int x, int y) override;

private:
    enum class ViewMode { Chat, Builder };

    class ChatMessageCard;
    class CollapseChevronButton;
    class ComposerResizeHandle;

    //==============================================================================
    void setupHeaderControls();
    void setupChatThread();
    void setupQuickTagChips();
    void setupPromptInput();
    void setupNegativePromptInput();
    void setupGenreSelector();
    void setupDurationControls();
    void setupGenerateButton();
    void setupHistoryButton();
    void setupStatusPanel();
    void showHistoryPopup();
    void showThreadsPopup();
    void updateContextChipAppearance();
    void updateGenerationStatus(const juce::String& status, const juce::String& detail = {});
    void setViewMode(ViewMode newMode);
    void triggerGenerate(const juce::String& promptOverride = {});
    void triggerAskAgent();
    void addUserCard(const juce::String& text, bool persistToProject = true);
    void addSystemCard(const juce::String& title, const juce::String& body,
                       const juce::String& actionPrompt = {}, const juce::String& actionLabel = {},
                       bool persistToProject = false);
    void addWelcomeCard();
    void clearChatThread();
    void switchToThread(const juce::String& threadId);
    void renderPersistedThread(const juce::String& threadId);
    void persistThreadsAfterMutation();
    void syncDurationControlsFromBars(int bars);
    double getPresetDurationSeconds(int presetId) const;
    void applySelectedDurationPreset(int presetId, bool persist = true);
    void persistDurationPresetToActiveThread(int presetId, double durationSec);
    void restoreDurationPresetForThread(const juce::String& threadId);
    std::vector<CritiqueSectionSpec> getEffectiveCritiqueSections() const;
    void wireCritiqueControlsOnCard(ChatMessageCard* card, const juce::String& genreId);
    void applyStreamChunkOnMessageThread(const AgentStreamChunk& chunk);
    void applyAgentReplyOnMessageThread(const AgentChatReply& reply);
    void layoutChatCards(bool scrollToBottom = false, ChatMessageCard* ensureVisibleCard = nullptr);
    ChatMessageCard* findStreamingCard(const juce::String& requestId) const;
    ChatMessageCard* findProposalCard(const juce::String& proposalId) const;
    void applyRsiProposalCardOnMessageThread(const RsiProposalCardData& proposal);
    void wireProposalCardActions(ChatMessageCard* card, const RsiProposalCardData& proposal);
    void applyGenerationDiagnosticOnMessageThread(const juce::String& verifierDiagnosticJson,
                                                  const juce::String& audioAuditJson);
    static juce::String formatAudioAuditSummary(const juce::String& audioAuditJson);
    void cancelActiveStreamIfNeeded();
    void recordCancelledStreamRequest(const juce::String& requestId);
    bool isStreamRequestCancelled(const juce::String& requestId) const;
    void updateAskButtonStreamingStyle();
    void triggerSilentStartupUpdateCheck();
    void triggerSilentStartupLicenseVerify();
    juce::String resolveProviderDisplayName(const juce::String& providerId) const;
    SessionContextSnapshot buildCurrentContextSnapshot() const;
    
    // AppState::Listener
    void onNewProjectCreated() override;
    void onProjectLoaded(const juce::File& file) override;
    void onGenerationStarted() override;
    void onGenerationProgress(const GenerationProgress& progress) override;
    void onGenerationCompleted(const juce::File& outputFile) override;
    void onGenerationError(const juce::String& error) override;
    void onConnectionStatusChanged(bool connected) override;
    void onSessionContextChanged() override;
    void onTransportBpmChanged(int newBpm) override;
    
    //==============================================================================
    AppState& appState;
    juce::ListenerList<Listener> listeners;

    // Top Agent Rail header controls
    juce::ComboBox modeCombo;
    juce::ComboBox providerCombo;
    juce::ComboBox agencyCombo;
    juce::TextButton threadsButton{ "Threads" };
    juce::TextButton settingsButton{ "Settings" };
    std::unique_ptr<CollapseChevronButton> collapseButton;
    juce::StringArray providerIds;
    std::unordered_map<std::string, juce::String> providerBaseNames;
    juce::String pendingProviderId;
    juce::String lastSelectedProviderId { "apollo_local" };
    juce::String lastSelectedProviderLabel { "Apollo Local" };
    ViewMode viewMode = ViewMode::Chat;
    AgencyMode agencyMode = AgencyMode::OneClick;
    bool collapsed = false;
    bool showExcludeInChat = false;

    // Thread & live streaming state
    static constexpr int kMaxCancelledStreamIds = 16;
    juce::String activeThreadId { "default" };
    juce::String activeStreamRequestId;
    juce::StringArray cancelledStreamRequestIds;
    bool isAgentStreaming = false;
    SessionContextSnapshot sessionContext;

    // Slice 22: Agentic Refine Stem request tracking
    std::unordered_map<std::string, StemRefineContext> pendingStemRefineContexts;
    StemRefineContext activeStemRefineCtx;
    bool hasActiveStemRefineCtx = false;

    // Durable local thread store (~/.apollo/agent_threads.json)
    juce::File threadStoreFile;
    bool threadStoreDirty = false;
    bool threadsLoadedFromProjectFile = false;

    // Slice 5B duration & vocal pocket state
    bool durationExplicitlySelected = false;
    double selectedDurationSeconds = 0.0;
    double lastResolvedDurationSeconds = 0.0;
    bool lastExplicitDuration = false;
    bool vocalPocketEnabled = false;

    // Slice 7 (#5 & #6): Empty-prompt studio synthesis & critique section state
    juce::String activeSynthesisGenreName;
    juce::String activeSynthesisMixLabel;
    int activeSynthesisBpm = 0;
    std::vector<CritiqueSectionSpec> critiqueSections;
    juce::StringArray critiqueTrackRoles;
    juce::StringArray getEffectiveCritiqueTrackRoles() const;

    // Toggleable auto-attached Session Context chip
    juce::TextButton contextChipButton;

    // Cached JSON for Settings / Auth / Usage / Memory dialog
    juce::String lastSettingsJson;
    juce::String lastUsageJson;
    juce::String lastMemoryJson;
    juce::String lastRegistryJson;
    juce::String lastProbeJson;
    juce::String lastLoginJson;
    juce::String lastRsiModelStatusJson;
    std::unordered_map<std::string, int64_t> recentCardLoginClickMs;
    static constexpr int64_t kStemProposalDebounceMs = 1500;
    std::unordered_map<const ChatMessageCard*, int64_t> recentStemProposalClickMs;
    std::unique_ptr<AgentSettingsDialogWindow> settingsWindow;

    // Slice 23E: In-app auto-updater & async license activation state
    ApolloUpdates::UpdateManager updateManager;
    ApolloUpdates::UpdateManifest cachedAvailableUpdate;
    bool hasAvailableUpdate = false;
    juce::String cachedUpdateStatusText { "Apollo v1.0.0 - Up to date" };
    std::atomic<bool> licenseOpInFlight { false };
    std::atomic<bool> updateOpInFlight { false };

    // Chat thread viewport
    juce::Viewport chatViewport;
    juce::Component chatContainer;
    juce::OwnedArray<ChatMessageCard> chatCards;
    juce::String lastActivePrompt;

    // Quick-tag studio chips (Builder mode)
    juce::Label quickTagsLabel;
    juce::OwnedArray<juce::TextButton> quickTagButtons;

    // Compact composer pills (Chat mode)
    juce::ComboBox barsPillCombo;
    juce::ComboBox takesPillCombo;
    juce::TextButton excludeToggleButton{ "Exclude" };
    juce::TextButton askAgentButton{ "Ask" };
    std::unique_ptr<ComposerResizeHandle> composerResizeHandle;
    int composerInputHeight = 76;
    
    // Prompt input (main/positive prompt)
    juce::TextEditor promptInput;
    juce::Label promptLabel;
    
    // Negative prompt input (exclusions)
    juce::TextEditor negativePromptInput;
    juce::Label negativePromptLabel;
    
    // Genre selector (legacy hidden internal list)
    juce::ComboBox genreSelector;
    juce::Label genreLabel;
    
    // Duration control (Builder mode sliders, synced with Chat pills)
    juce::Slider durationSlider;
    juce::Label durationLabel;
    juce::Label durationValueLabel;

    // Takes control
    juce::Slider takesSlider;
    juce::Label takesLabel;
    
    // Generate button
    juce::TextButton generateButton{ "Generate" };
    juce::TextButton cancelButton{ "Cancel" };
    
    // Analyze Reference button
    juce::TextButton analyzeButton{ "Analyze" };
    
    // History button and popup
    juce::TextButton historyButton{ "History" };
    PromptHistoryManager historyManager;

    // Generation status panel
    juce::Label generationStatusLabel;
    juce::Label generationDetailLabel;
    
    // Drag-drop state
    bool isDragOver = false;
    
    // State
    bool isGenerating = false;
    bool isConnected = false;
    bool hasAck = false;
    GenerationProgress lastProgress;
    AgentBridgeClient rsiBridgeClient;
    juce::String pendingCompletionCardTitle;
    juce::String pendingCompletionCardBody;
    bool pendingCompletionCardShowRevert = false;
    
    // Genre presets
    struct GenrePreset
    {
        juce::String name;
        juce::String promptSuffix;
        int defaultBPM;
    };
    std::vector<GenrePreset> genrePresets;
    
    // Helper to check if file is supported audio
    bool isAudioFile(const juce::File& file) const;
    
    // Show URL input dialog
    void showAnalyzeUrlDialog();
    
    //==============================================================================
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PromptPanel)
};
