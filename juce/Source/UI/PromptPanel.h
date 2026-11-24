/*
  ==============================================================================

    PromptPanel.h
    
    Full-vertical, collapsible Producer Agent Rail supporting dual modes:
    - Chat mode: conversational thread with provider selector, orchestration
      cards, clickable Generate/Refine actions, and compact bottom composer.
    - Builder mode: structured studio prompt form with clickable quick-tag chips.
    Supports drag-and-drop audio file analysis and prompt history with favorites.

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include "../Application/AppState.h"
#include "../Communication/Messages.h"
#include "PromptHistoryManager.h"

//==============================================================================
class PromptPanel  : public juce::Component,
                    public juce::FileDragAndDropTarget,
                    public PromptHistoryComponent::Listener,
                    private AppState::Listener
{
public:
    static constexpr int kCollapsedWidth = 34;

    //==============================================================================
    PromptPanel(AppState& state);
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

    /** Push an incoming Agent Bridge reply into the conversation thread */
    void appendAgentReply(const AgentChatReply& reply);

    /** Push a reference audio analysis summary card into the conversation thread */
    void appendReferenceAnalysisCard(const juce::String& summary, const juce::String& promptHints);

    /** Update provider selector options from /agent/providers_response JSON */
    void updateProvidersFromJson(const juce::String& json);
    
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
    void updateGenrePresets();
    void showHistoryPopup();
    void updateGenerationStatus(const juce::String& status, const juce::String& detail = {});
    void setViewMode(ViewMode newMode);
    void triggerGenerate(const juce::String& promptOverride = {});
    void triggerAskAgent();
    void addUserCard(const juce::String& text);
    void addSystemCard(const juce::String& title, const juce::String& body,
                       const juce::String& actionPrompt = {}, const juce::String& actionLabel = {});
    void addWelcomeCard();
    void clearChatThread();
    void layoutChatCards(bool scrollToBottom = false);
    
    // AppState::Listener
    void onGenerationStarted() override;
    void onGenerationProgress(const GenerationProgress& progress) override;
    void onGenerationCompleted(const juce::File& outputFile) override;
    void onGenerationError(const juce::String& error) override;
    void onConnectionStatusChanged(bool connected) override;
    
    //==============================================================================
    AppState& appState;
    juce::ListenerList<Listener> listeners;

    // Top Agent Rail header controls
    juce::ComboBox modeCombo;
    juce::ComboBox providerCombo;
    juce::TextButton clearChatButton{ "New" };
    std::unique_ptr<CollapseChevronButton> collapseButton;
    juce::StringArray providerIds;
    ViewMode viewMode = ViewMode::Chat;
    bool collapsed = false;
    bool showExcludeInChat = false;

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
    int composerInputHeight = 76;  // User-draggable height (always preserves scrollable chat thread)
    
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
