/*
  ==============================================================================

    AgentSettingsDialog.h

    Modular 5-tab native JUCE settings window for Apollo Producer Agent:
    1. Providers & Auth - BYOK HTTP keys (OS Credential Manager), ACP CLI hosts,
                          Zed-style ACP Registry, live probe & sign-in feedback
    2. Skills & KB      - enable/disable/add studio skills & knowledgebases
    3. Tools            - per-tool permission policies
    4. Usage & Privacy  - per-ACP-host token breakdown & telemetry opt-in guard
    5. Memory           - inspect/add/forget progressive learning memories

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>

class AgentSettingsContent : public juce::Component
{
public:
    AgentSettingsContent();
    ~AgentSettingsContent() override = default;

    void paint(juce::Graphics& g) override;
    void resized() override;

    void updateSettingsJson(const juce::String& json);
    void updateUsageJson(const juce::String& json);
    void updateMemoryJson(const juce::String& json);
    void updateRegistryJson(const juce::String& json);
    void updateProbeResultJson(const juce::String& json);
    void updateLoginResultJson(const juce::String& json);

    void selectProvidersTab();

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

    std::function<void(const juce::String& patchJson)> onUpdateSettings;
    std::function<void(const juce::String& hostId)> onResetUsage;
    std::function<void(const juce::String& feedbackJson)> onMemoryFeedback;
    std::function<void()> onRefreshRequested;
    std::function<void(const juce::String& providerId)> onProbeProvider;
    std::function<void(const juce::String& providerId, const juce::String& methodId)> onLoginProvider;
    std::function<void(const juce::String& providerId, const juce::String& apiKey)> onSetProviderKey;
    std::function<void(const juce::String& providerId)> onDeleteProviderKey;
    std::function<void()> onRegistryGetRequested;

private:
    class ProvidersAuthTab;
    class SkillsKbTab;
    class ToolsTab;
    class UsagePrivacyTab;
    class MemoryTab;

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
