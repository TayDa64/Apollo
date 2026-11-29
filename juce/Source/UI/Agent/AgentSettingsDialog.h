/*
  ==============================================================================

    AgentSettingsDialog.h

    Modular 4-tab native JUCE settings window for Apollo Producer Agent:
    1. Skills & KB      — enable/disable/add studio skills & knowledgebases
    2. Tools & ACP      — per-tool permission policies & universal ACP hosts
    3. Usage & Privacy  — per-ACP-host token breakdown & telemetry opt-in guard
    4. Memory           — inspect/add/forget progressive learning memories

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

    std::function<void(const juce::String& patchJson)> onUpdateSettings;
    std::function<void(const juce::String& hostId)> onResetUsage;
    std::function<void(const juce::String& feedbackJson)> onMemoryFeedback;
    std::function<void()> onRefreshRequested;

private:
    class SkillsKbTab;
    class ToolsAcpTab;
    class UsagePrivacyTab;
    class MemoryTab;

    juce::TabbedComponent tabs { juce::TabbedButtonBar::TabsAtTop };
    SkillsKbTab* skillsKbTab = nullptr;
    ToolsAcpTab* toolsAcpTab = nullptr;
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
