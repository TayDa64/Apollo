/*
  ==============================================================================

    AgentSettingsDialog.h

    Modular 5-tab native JUCE settings window for Apollo Producer Agent:
    1. Providers & Auth - Apollo Plan/Credits/Sponsors, BYOK API keys (OS Credential Manager),
                          ACP CLI hosts, Local Models, Neural Stems, Add BYOK & ACP Registry
    2. Skills & KB      - enable/disable/add studio skills & knowledgebases
    3. Tools            - per-tool permission policies
    4. Usage & Privacy  - per-ACP-host token breakdown & telemetry opt-in guard
    5. Memory           - inspect/add/forget progressive learning memories

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "../../Application/SponsorFeedTypes.h"
#include <cstdint>
#include <functional>

class AgentBridgeClient;

class AgentSettingsContent : public juce::Component
{
public:
    AgentSettingsContent();
    ~AgentSettingsContent() override = default;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void visibilityChanged() override;

    void updateSettingsJson(const juce::String& json);
    void updateUsageJson(const juce::String& json);
    void updateMemoryJson(const juce::String& json);
    void updateRegistryJson(const juce::String& json);
    void updateProbeResultJson(const juce::String& json);
    void updateLoginResultJson(const juce::String& json);
    void updateRsiModelStatusJson(const juce::String& json);

    /** Optional direct JSON-RPC client for RSI model registry / distillation controls. */
    void setAgentBridgeClient(AgentBridgeClient* client) { bridgeClient = client; }
    AgentBridgeClient* getAgentBridgeClient() const { return bridgeClient; }

    void selectProvidersTab();
    void selectUsagePrivacyTab();
    void focusNeuralStemsSection();

    // Slice 22.1: Commercial Plan Tier, Apollo API Credits & Sponsor Feed controls
    void setCommercialPlanState(ApolloMonetization::PlanTier tier,
                                const juce::String& sponsorFeedUrl,
                                int64_t creditsBalanceMicroUsd = 0);
    ApolloMonetization::PlanTier getSelectedPlanTier() const;
    juce::String getSponsorFeedUrlInput() const;
    juce::String getGatewayCreditsSummaryText() const;
    void setPlanTierForTesting(ApolloMonetization::PlanTier tier);
    void setSponsorFeedUrlForTesting(const juce::String& url);
    void triggerSaveCommercialPlanForTesting();

    // Slice 23C: Desktop License Key activation & offline entitlement UI controls
    void setLicenseState(const ApolloMonetization::LicenseState& state);
    juce::String getLicenseKeyInput() const;
    juce::String getLicenseStatusTextForTest() const;
    void setLicenseKeyInputForTesting(const juce::String& key);
    void triggerActivateLicenseForTesting();
    void triggerDeactivateLicenseForTesting();

    // Slice 23E: In-App SHA-256 Auto-Update UI controls & live feedback helper
    void setUpdateStatus(const juce::String& statusText,
                         bool updateAvailable,
                         const juce::String& latestVersion = {});
    void setFeedbackStatus(const juce::String& message, bool isError = false);
    juce::String getUpdateStatusTextForTest() const;
    bool isInstallUpdateEnabledForTest() const;
    void triggerCheckForUpdatesForTesting();
    void triggerInstallUpdateForTesting();

    // Slice 16.2: Providers scroll-lock headless test helpers
    int getProvidersScrollYForTest() const;
    int getNeuralStemsHeaderYForTest() const;
    void triggerProvidersAsyncRelayoutForTest();

    // Slice 22.3: Unified Settings Layout headless test helpers (G22.3-A1)
    int getProvidersViewportHeightForTest() const;
    bool isAddByokInsideScrollContentForTest() const;
    bool isAddAcpInsideScrollContentForTest() const;
    bool isCommercialPlanInProvidersTabForTest() const;
    bool isCommercialPlanInUsageTabForTest() const;

    // Slice 12: Neural Stems configuration & JSON-RPC probe/configure helpers
    using StemRpcResponseCallback = std::function<void(bool ok, const juce::var& result, const juce::String& errorMessage)>;
    using StemRpcDispatchCallback = std::function<void(const juce::String& method,
                                                       const juce::var& requestEnvelope,
                                                       StemRpcResponseCallback onResponse)>;
    void probeNeuralStems();
    void saveNeuralStemConfig();
    void updateNeuralStemProbeJson(const juce::String& json);
    juce::String getNeuralStemBackend() const;
    juce::String getNeuralStemEndpointUrl() const;
    juce::String getNeuralStemModelId() const;
    juce::String getNeuralStemStatusText() const;
    bool isNeuralStemAvailable() const;
    void setNeuralStemInputsForTesting(const juce::String& backend,
                                       const juce::String& endpointUrl,
                                       const juce::String& apiKey,
                                       const juce::String& modelId);
    void triggerNeuralStemProbeForTesting();
    void triggerSaveNeuralStemConfigForTesting();

    // Slice 16A: Local GPU Stem Server lifecycle & VRAM idle policy controls/testing helpers
    void refreshNeuralStemServerStatus();
    void updateNeuralStemServerStatusJson(const juce::String& json);
    juce::String getNeuralStemLocalServerStatusText() const;
    int getNeuralStemIdleOffloadSeconds() const;
    bool isEnableAndStartLocalGpuVisible() const;
    void triggerStartLocalStemServerForTesting();
    void triggerOffloadStemVramForTesting();
    void triggerStopLocalStemServerForTesting();
    void triggerExtendStemIdleForTesting(int extendSeconds = 600);
    void setStemIdleOffloadSecondsForTesting(int seconds);
    void triggerEnableAndStartLocalGpuForTesting();

    // Slice 22.4B: Live local GPU server status polling headless test helpers
    bool isNeuralStemStatusPollingForTest() const;
    void triggerNeuralStemPollTickForTest();

    // Inspection helpers for unit testing and diagnostics
    int getTabCount() const { return tabs.getNumTabs(); }
    int getByokRowCount() const;
    int getAcpRowCount() const;
    int getRegistryEntryCount() const;
    juce::String getFeedbackBannerText() const;
    bool triggerProviderLoginForTesting(const juce::String& providerId);
    bool triggerProviderProbeForTesting(const juce::String& providerId);
    bool isProviderLoginInFlight(const juce::String& providerId) const;
    bool isProviderProbeInFlight(const juce::String& providerId) const;
    juce::String getProviderLoginButtonLabel(const juce::String& providerId) const;
    juce::String getProviderTestButtonLabel(const juce::String& providerId) const;

    // Model Storage & Tiers inspection/testing helpers (P2)
    juce::String getModelStorageDir() const;
    juce::String getModelStorageActiveTier() const;
    juce::String getModelStorageRemoteEndpoint() const;
    juce::String getModelStorageRemoteModelId() const;
    juce::String getModelStorageStatusSummary() const;
    juce::String getModelStorageDiscoveredSummary() const;
    int getModelStorageDiscoveredCount() const;
    int getModelStorageTierCount() const;
    bool isModelStorageRemoteConfigVisible() const;
    void setModelStorageInputsForTesting(const juce::String& modelsDir,
                                         const juce::String& activeTier,
                                         const juce::String& remoteEndpoint,
                                         const juce::String& remoteModelId);
    void triggerSaveModelStorageForTesting();

    // RSI & Local Models inspection/testing helpers (Slice 6.5)
    int getRsiFastLocalBestOfN() const;
    bool getRsiFastFrontierHardGateOnly() const;
    double getRsiDailyUsdCap() const;
    int getRsiDailyTokenCap() const;
    bool getRsiFrontierDistillOptIn() const;
    bool isRsiDistillProviderAllowed(const juce::String& providerId) const;
    juce::StringArray getRsiDistillProviderIds() const;
    juce::String getRsiModelRegistryActiveVersion() const;
    juce::String getRsiModelRegistryPreviousVersion() const;
    double getRsiModelRegistryRollingFailureRate() const;
    juce::String getRsiModelRegistryStatusText() const;
    void setRsiDistillOptInForTesting(bool optIn);
    bool setRsiDistillProviderAllowedForTesting(const juce::String& providerId, bool allowed);
    void setRsiFastLoopInputsForTesting(int bestOfN,
                                        bool hardGateOnly,
                                        double dailyUsdCap,
                                        int dailyTokenCap);
    void triggerSaveRsiSettingsForTesting();
    void triggerRsiRollbackForTesting(const juce::String& reason = "manual");
    void triggerRsiExportDistillBundleForTesting(const juce::String& outputDir = {});

    std::function<void(const juce::String& patchJson)> onUpdateSettings;
    std::function<void(const juce::String& hostId)> onResetUsage;
    std::function<void(const juce::String& feedbackJson)> onMemoryFeedback;
    std::function<void()> onRefreshRequested;
    std::function<void(const juce::String& providerId)> onProbeProvider;
    std::function<void(const juce::String& providerId, const juce::String& methodId)> onLoginProvider;
    std::function<void(const juce::String& providerId, const juce::String& apiKey)> onSetProviderKey;
    std::function<void(const juce::String& providerId)> onDeleteProviderKey;
    std::function<void()> onRegistryGetRequested;
    std::function<void()> onRefreshRsiModelStatus;
    std::function<void(const juce::String& reason)> onRollbackRsiCheckpoint;
    std::function<void(bool optIn, const juce::var& providerAllowlist)> onSetRsiDistillOptIn;
    std::function<void(const juce::String& outputDir)> onExportRsiDistillBundle;
    StemRpcDispatchCallback onStemRpcDispatch;
    std::function<void(const juce::String& probeJson)> onNeuralStemProbeUpdated;
    std::function<void(const juce::String& backend,
                       const juce::String& endpointUrl,
                       const juce::String& modelId)> onNeuralStemConfigSaved;
    std::function<void(ApolloMonetization::PlanTier tier)> onPlanTierChanged;
    std::function<void(const juce::String& feedUrl)> onSponsorFeedUrlChanged;
    std::function<void(const juce::String& licenseKey)> onLicenseActivateRequested;
    std::function<void()> onLicenseDeactivateRequested;
    std::function<void()> onCheckForUpdatesRequested;
    std::function<void()> onInstallUpdateRequested;

private:
    class ProvidersAuthTab;
    class SkillsKbTab;
    class ToolsTab;
    class UsagePrivacyTab;
    class MemoryTab;

    AgentBridgeClient* bridgeClient = nullptr;
    bool autoStemProbeTriggered = false;

    juce::TabbedComponent tabs { juce::TabbedButtonBar::TabsAtTop };
    ProvidersAuthTab* providersAuthTab = nullptr;
    SkillsKbTab* skillsKbTab = nullptr;
    ToolsTab* toolsTab = nullptr;
    UsagePrivacyTab* usagePrivacyTab = nullptr;
    MemoryTab* memoryTab = nullptr;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AgentSettingsContent)
};

class AgentSettingsDialogWindow : public juce::DialogWindow
{
public:
    AgentSettingsDialogWindow();
    ~AgentSettingsDialogWindow() override = default;

    void closeButtonPressed() override;
    AgentSettingsContent& getContent() { return *content; }

    std::function<void()> onClosed;

private:
    AgentSettingsContent* content = nullptr;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AgentSettingsDialogWindow)
};
