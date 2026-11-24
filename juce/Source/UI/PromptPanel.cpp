/*
  ==============================================================================

    PromptPanel.cpp
    
    Implementation of the full-vertical, collapsible Chat|Builder Producer
    Agent Rail.

  ==============================================================================
*/

#include "PromptPanel.h"
#include "Theme/ColourScheme.h"
#include "Theme/LayoutConstants.h"

//==============================================================================
// ChatMessageCard — compact, dark-themed card for User / Agent / Result turns
//==============================================================================
class PromptPanel::ChatMessageCard : public juce::Component
{
public:
    enum class Role { User, Agent, System, Welcome };

    ChatMessageCard(Role r, const juce::String& header, const juce::String& bodyText,
                    const juce::String& suggestedPromptText = {},
                    const juce::String& primaryActionText = {},
                    const juce::String& secondaryActionText = {})
        : role(r), headerText(header), body(bodyText), suggestedPrompt(suggestedPromptText)
    {
        if (primaryActionText.isNotEmpty())
        {
            primaryBtn = std::make_unique<juce::TextButton>(primaryActionText);
            primaryBtn->setColour(juce::TextButton::buttonColourId, AppColours::primary);
            primaryBtn->setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
            primaryBtn->onClick = [this]() { if (onPrimaryAction) onPrimaryAction(); };
            addAndMakeVisible(*primaryBtn);
        }
        if (secondaryActionText.isNotEmpty())
        {
            secondaryBtn = std::make_unique<juce::TextButton>(secondaryActionText);
            secondaryBtn->setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
            secondaryBtn->setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
            secondaryBtn->onClick = [this]() { if (onSecondaryAction) onSecondaryAction(); };
            addAndMakeVisible(*secondaryBtn);
        }
    }

    void addStarterChip(const juce::String& label, std::function<void()> onClickCb)
    {
        auto* btn = starterButtons.add(new juce::TextButton(label));
        btn->setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
        btn->setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
        btn->onClick = std::move(onClickCb);
        addAndMakeVisible(btn);
    }

    int getPreferredHeight(int width) const
    {
        const int innerW = juce::jmax(120, width - 22);
        const int bodyLines = estimateWrappedLines(body, innerW, 12.5f);
        int h = 10 + 18 + (bodyLines * 17) + 8;

        if (suggestedPrompt.isNotEmpty())
        {
            const int promptLines = estimateWrappedLines(suggestedPrompt, innerW - 14, 11.5f);
            h += 12 + (promptLines * 16) + 8;
        }
        if (primaryBtn != nullptr || secondaryBtn != nullptr)
            h += 30;
        if (!starterButtons.isEmpty())
            h += starterButtons.size() * 28 + 4;

        return juce::jmax(56, h);
    }

    void paint(juce::Graphics& g) override
    {
        auto bounds = getLocalBounds().toFloat().reduced(2.0f, 2.0f);

        juce::Colour bg = AppColours::surfaceAlt;
        juce::Colour border = AppColours::border;
        juce::Colour accent = AppColours::primary;

        if (role == Role::User)
        {
            bg = AppColours::primary.withAlpha(0.16f);
            border = AppColours::primary.withAlpha(0.45f);
            accent = AppColours::primaryLight;
        }
        else if (role == Role::System)
        {
            bg = AppColours::surface.brighter(0.05f);
            border = AppColours::success.withAlpha(0.45f);
            accent = AppColours::success;
        }
        else if (role == Role::Welcome)
        {
            bg = AppColours::surface.brighter(0.04f);
            border = AppColours::border;
            accent = AppColours::accent;
        }

        g.setColour(bg);
        g.fillRoundedRectangle(bounds, 7.0f);
        g.setColour(border);
        g.drawRoundedRectangle(bounds.reduced(0.5f), 7.0f, 1.0f);

        // Left vertical accent stripe
        g.setColour(accent);
        g.fillRoundedRectangle(bounds.getX() + 1.0f, bounds.getY() + 6.0f, 3.0f, bounds.getHeight() - 12.0f, 1.5f);

        auto textArea = getLocalBounds().reduced(12, 8);
        textArea.removeFromLeft(4);

        // Header badge
        g.setColour(accent);
        g.setFont(juce::Font(11.5f, juce::Font::bold));
        g.drawFittedText(headerText, textArea.removeFromTop(18), juce::Justification::centredLeft, 1);

        // Body text
        const int bodyLines = estimateWrappedLines(body, textArea.getWidth(), 12.5f);
        auto bodyArea = textArea.removeFromTop(bodyLines * 17 + 4);
        g.setColour(AppColours::textPrimary);
        g.setFont(juce::Font(12.5f));
        g.drawMultiLineText(body, bodyArea.getX(), bodyArea.getY() + 13, bodyArea.getWidth());

        // Optional suggested prompt preview box
        if (suggestedPrompt.isNotEmpty())
        {
            textArea.removeFromTop(4);
            const int promptLines = estimateWrappedLines(suggestedPrompt, textArea.getWidth() - 12, 11.5f);
            auto boxArea = textArea.removeFromTop(promptLines * 16 + 12);
            g.setColour(AppColours::background.withAlpha(0.75f));
            g.fillRoundedRectangle(boxArea.toFloat(), 5.0f);
            g.setColour(AppColours::border);
            g.drawRoundedRectangle(boxArea.toFloat().reduced(0.5f), 5.0f, 1.0f);
            g.setColour(AppColours::textSecondary);
            g.setFont(juce::Font(11.5f));
            g.drawMultiLineText(suggestedPrompt, boxArea.getX() + 7, boxArea.getY() + 14, boxArea.getWidth() - 14);
        }
    }

    void resized() override
    {
        auto area = getLocalBounds().reduced(12, 8);
        area.removeFromLeft(4);

        if (primaryBtn != nullptr || secondaryBtn != nullptr)
        {
            auto btnRow = area.removeFromBottom(26);
            if (primaryBtn != nullptr)
            {
                primaryBtn->setBounds(btnRow.removeFromLeft(112));
                btnRow.removeFromLeft(6);
            }
            if (secondaryBtn != nullptr)
            {
                secondaryBtn->setBounds(btnRow.removeFromLeft(112));
            }
        }

        if (!starterButtons.isEmpty())
        {
            auto chipStack = area.removeFromBottom(starterButtons.size() * 28);
            for (auto* btn : starterButtons)
            {
                btn->setBounds(chipStack.removeFromTop(24));
                chipStack.removeFromTop(4);
            }
        }
    }

    std::function<void()> onPrimaryAction;
    std::function<void()> onSecondaryAction;

private:
    static int estimateWrappedLines(const juce::String& text, int availWidth, float fontSize)
    {
        if (text.isEmpty() || availWidth <= 20)
            return 1;
        const float approxCharW = fontSize * 0.54f;
        const int charsPerLine = juce::jmax(12, (int)((float)availWidth / approxCharW));
        int totalLines = 0;
        auto paragraphs = juce::StringArray::fromLines(text);
        for (const auto& para : paragraphs)
        {
            if (para.isEmpty())
                totalLines += 1;
            else
                totalLines += juce::jmax(1, (para.length() + charsPerLine - 1) / charsPerLine);
        }
        return juce::jlimit(1, 14, totalLines);
    }

    Role role;
    juce::String headerText;
    juce::String body;
    juce::String suggestedPrompt;
    std::unique_ptr<juce::TextButton> primaryBtn;
    std::unique_ptr<juce::TextButton> secondaryBtn;
    juce::OwnedArray<juce::TextButton> starterButtons;
};

//==============================================================================
// CollapseChevronButton — crisp vector double-chevron that never truncates
//==============================================================================
class PromptPanel::CollapseChevronButton : public juce::Button
{
public:
    CollapseChevronButton() : juce::Button("CollapseSidebar") {}

    void setPointingRight(bool right)
    {
        if (pointingRight != right)
        {
            pointingRight = right;
            repaint();
        }
    }

    void paintButton(juce::Graphics& g, bool shouldDrawButtonAsHighlighted, bool shouldDrawButtonAsDown) override
    {
        auto bounds = getLocalBounds().toFloat().reduced(0.5f);
        auto bg = shouldDrawButtonAsDown ? AppColours::buttonPressed
                : (shouldDrawButtonAsHighlighted ? AppColours::buttonHover : AppColours::surfaceAlt);
        g.setColour(bg);
        g.fillRoundedRectangle(bounds, 4.0f);
        g.setColour(AppColours::border);
        g.drawRoundedRectangle(bounds, 4.0f, 1.0f);

        const float cx = bounds.getCentreX();
        const float cy = bounds.getCentreY();
        const float dir = pointingRight ? 1.0f : -1.0f;

        auto drawChevron = [&](float offsetX)
        {
            juce::Path p;
            p.startNewSubPath(cx + offsetX - dir * 2.5f, cy - 4.0f);
            p.lineTo(cx + offsetX + dir * 2.0f, cy);
            p.lineTo(cx + offsetX - dir * 2.5f, cy + 4.0f);
            g.strokePath(p, juce::PathStrokeType(1.7f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
        };

        g.setColour(AppColours::textPrimary);
        drawChevron(-2.5f);
        drawChevron(2.5f);
    }

private:
    bool pointingRight = false;
};

//==============================================================================
// ComposerResizeHandle — horizontal drag splitter to resize the prompt input
//==============================================================================
class PromptPanel::ComposerResizeHandle : public juce::Component,
                                          public juce::SettableTooltipClient
{
public:
    ComposerResizeHandle()
    {
        setMouseCursor(juce::MouseCursor::UpDownResizeCursor);
        setTooltip("Drag up/down to resize prompt box (double-click to reset)");
    }

    void paint(juce::Graphics& g) override
    {
        const float cx = (float)getWidth() * 0.5f;
        const float cy = (float)getHeight() * 0.5f;

        g.setColour(dragging ? AppColours::primary.withAlpha(0.85f)
                             : (hovered ? AppColours::textSecondary.withAlpha(0.65f)
                                        : AppColours::border.withAlpha(0.55f)));
        g.fillRoundedRectangle(8.0f, cy - 0.75f, (float)getWidth() - 16.0f, 1.5f, 0.75f);

        // Center horizontal grip pill
        g.setColour(dragging ? AppColours::primaryLight
                             : (hovered ? AppColours::textPrimary
                                        : AppColours::textSecondary.withAlpha(0.7f)));
        g.fillRoundedRectangle(cx - 20.0f, cy - 2.0f, 40.0f, 4.0f, 2.0f);
    }

    void mouseEnter(const juce::MouseEvent&) override { hovered = true; repaint(); }
    void mouseExit(const juce::MouseEvent&) override { hovered = false; repaint(); }

    void mouseDown(const juce::MouseEvent& e) override
    {
        dragging = true;
        dragStartScreenY = e.getScreenY();
        if (onDragStarted)
            onDragStarted();
        repaint();
    }

    void mouseDrag(const juce::MouseEvent& e) override
    {
        // Dragging UP yields negative deltaY -> increase composer height
        if (onDragged)
            onDragged(dragStartScreenY - e.getScreenY());
    }

    void mouseUp(const juce::MouseEvent&) override
    {
        dragging = false;
        repaint();
    }

    void mouseDoubleClick(const juce::MouseEvent&) override
    {
        if (onResetRequested)
            onResetRequested();
    }

    std::function<void()> onDragStarted;
    std::function<void(int)> onDragged;
    std::function<void()> onResetRequested;

private:
    bool hovered = false;
    bool dragging = false;
    int dragStartScreenY = 0;
};

//==============================================================================
PromptPanel::PromptPanel(AppState& state)
    : appState(state)
{
    setupHeaderControls();
    setupChatThread();
    setupQuickTagChips();
    setupPromptInput();
    setupNegativePromptInput();
    setupGenreSelector();
    setupDurationControls();
    setupGenerateButton();
    setupHistoryButton();
    setupStatusPanel();

    setViewMode(ViewMode::Chat);
    addWelcomeCard();
    
    appState.addListener(this);
}

PromptPanel::~PromptPanel()
{
    appState.removeListener(this);
}

//==============================================================================
void PromptPanel::setupHeaderControls()
{
    modeCombo.addItem("Chat", 1);
    modeCombo.addItem("Builder", 2);
    modeCombo.setSelectedId(1, juce::dontSendNotification);
    modeCombo.setTooltip("Switch workspace mode (Chat Agent / Prompt Builder - extensible for future modes)");
    modeCombo.onChange = [this]() {
        const int id = modeCombo.getSelectedId();
        setViewMode(id == 2 ? ViewMode::Builder : ViewMode::Chat);
    };
    addAndMakeVisible(modeCombo);

    providerIds = { "apollo_local", "claude_sdk", "openai_codex", "gemini_cli" };
    providerCombo.addItem("Apollo Local", 1);
    providerCombo.addItem("Claude SDK", 2);
    providerCombo.addItem("Codex SDK", 3);
    providerCombo.addItem("Gemini SDK", 4);
    providerCombo.setSelectedId(1, juce::dontSendNotification);
    providerCombo.setTooltip("Select Producer Agent provider (Apollo Local active; frontier SDK slots ready for subscription sign-in)");
    providerCombo.onChange = [this]() { resized(); };
    addAndMakeVisible(providerCombo);

    clearChatButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    clearChatButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    clearChatButton.setTooltip("Start a fresh conversation thread");
    clearChatButton.onClick = [this]() { clearChatThread(); };
    addAndMakeVisible(clearChatButton);

    collapseButton = std::make_unique<CollapseChevronButton>();
    collapseButton->setPointingRight(false);
    collapseButton->setTooltip("Collapse / expand Agent sidebar");
    collapseButton->onClick = [this]() { setCollapsed(!collapsed); };
    addAndMakeVisible(*collapseButton);
}

void PromptPanel::setupChatThread()
{
    chatViewport.setViewedComponent(&chatContainer, false);
    chatViewport.setScrollBarsShown(true, false);
    addAndMakeVisible(chatViewport);

    composerResizeHandle = std::make_unique<ComposerResizeHandle>();
    {
        auto dragStartH = std::make_shared<int>(composerInputHeight);
        composerResizeHandle->onDragStarted = [this, dragStartH]() {
            *dragStartH = composerInputHeight;
        };
        composerResizeHandle->onDragged = [this, dragStartH](int deltaUp) {
            // Intelligently cap height so the Producer Agent card thread always keeps >= 110px scrollable access
            const int fixedChrome = 42 + 24 + 32 + 26 + 34 + (showExcludeInChat ? 32 : 0) + 110;
            const int maxH = juce::jmax(96, getHeight() - fixedChrome);
            const int clamped = juce::jlimit(54, maxH, *dragStartH + deltaUp);
            if (clamped != composerInputHeight)
            {
                composerInputHeight = clamped;
                resized();
            }
        };
        composerResizeHandle->onResetRequested = [this]() {
            composerInputHeight = 76;
            resized();
        };
    }
    addAndMakeVisible(*composerResizeHandle);
}

void PromptPanel::setupQuickTagChips()
{
    quickTagsLabel.setText("Quick Tags", juce::dontSendNotification);
    quickTagsLabel.setFont(juce::Font(11.5f, juce::Font::bold));
    quickTagsLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    addAndMakeVisible(quickTagsLabel);

    const juce::StringArray tags = {
        "warm analog", "dark moody", "swung pocket", "808 glide",
        "rhodes chords", "cinematic", "vinyl warmth", "sparse space"
    };
    for (const auto& tag : tags)
    {
        auto* btn = quickTagButtons.add(new juce::TextButton("+ " + tag));
        btn->setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
        btn->setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
        btn->onClick = [this, tag]() {
            appendToPrompt(tag + ",");
            promptInput.grabKeyboardFocus();
        };
        addAndMakeVisible(btn);
    }
}

void PromptPanel::setupPromptInput()
{
    promptLabel.setText("Prompt", juce::dontSendNotification);
    promptLabel.setFont(juce::Font(13.0f, juce::Font::bold));
    promptLabel.setColour(juce::Label::textColourId, AppColours::textPrimary);
    addAndMakeVisible(promptLabel);
    
    promptInput.setMultiLine(true);
    promptInput.setReturnKeyStartsNewLine(false);
    promptInput.setScrollbarsShown(true);
    promptInput.setPopupMenuEnabled(true);
    promptInput.setTextToShowWhenEmpty("Describe your track or ask the Producer Agent...",
                                       AppColours::textSecondary);
    promptInput.setFont(juce::Font(13.5f));
    
    promptInput.onReturnKey = [this] {
        if (isGenerating || promptInput.getText().trim().isEmpty())
            return;
        if (viewMode == ViewMode::Chat)
            triggerAskAgent();
        else
            triggerGenerate();
    };
    
    addAndMakeVisible(promptInput);
}

void PromptPanel::setupNegativePromptInput()
{
    negativePromptLabel.setText("Exclude (optional)", juce::dontSendNotification);
    negativePromptLabel.setFont(juce::Font(12.0f));
    negativePromptLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    addAndMakeVisible(negativePromptLabel);
    
    negativePromptInput.setMultiLine(false);
    negativePromptInput.setReturnKeyStartsNewLine(false);
    negativePromptInput.setScrollbarsShown(false);
    negativePromptInput.setPopupMenuEnabled(true);
    negativePromptInput.setTextToShowWhenEmpty("Exclude e.g. hi-hat rolls, 808, brass...",
                                               AppColours::textSecondary.withAlpha(0.75f));
    negativePromptInput.setFont(juce::Font(12.5f));
    negativePromptInput.setColour(juce::TextEditor::backgroundColourId,
                                  AppColours::surface.darker(0.15f));
    negativePromptInput.onReturnKey = [this] {
        if (!isGenerating && promptInput.getText().trim().isNotEmpty())
            triggerGenerate();
    };
    addAndMakeVisible(negativePromptInput);

    excludeToggleButton.setClickingTogglesState(true);
    excludeToggleButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    excludeToggleButton.setColour(juce::TextButton::buttonOnColourId, AppColours::primary.withAlpha(0.45f));
    excludeToggleButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    excludeToggleButton.setColour(juce::TextButton::textColourOnId, AppColours::textPrimary);
    excludeToggleButton.setTooltip("Show/hide Exclude (negative prompt) field");
    excludeToggleButton.onClick = [this]() {
        showExcludeInChat = excludeToggleButton.getToggleState();
        resized();
    };
    addAndMakeVisible(excludeToggleButton);
}

void PromptPanel::setupGenreSelector()
{
    genreLabel.setText("Genre", juce::dontSendNotification);
    genreLabel.setFont(juce::Font(12.0f));
    genreLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    genreLabel.setVisible(false);
    addChildComponent(genreLabel);
    
    genrePresets = {
        { "G-Funk",     "",    92 },
        { "Trap",       "",    140 },
        { "Boom Bap",   "",    90 },
        { "Lo-Fi",      "",    85 },
        { "Drill",      "",    140 },
        { "RnB",        "",    100 },
        { "Jazz Hop",   "",    88 },
        { "Custom",     "",    100 }
    };
    
    for (int i = 0; i < (int)genrePresets.size(); ++i)
        genreSelector.addItem(genrePresets[i].name, i + 1);
    genreSelector.setSelectedId(1);
    genreSelector.setVisible(false);
    addChildComponent(genreSelector);
}

void PromptPanel::setupDurationControls()
{
    durationLabel.setText("Duration", juce::dontSendNotification);
    durationLabel.setFont(juce::Font(12.0f));
    durationLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    addAndMakeVisible(durationLabel);
    
    durationSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    durationSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 60, 20);
    durationSlider.setRange(4, 32, 4);
    durationSlider.setValue(appState.getDurationBars(), juce::dontSendNotification);
    durationSlider.setTextValueSuffix(" bars");
    durationSlider.onValueChange = [this] {
        int bars = (int)durationSlider.getValue();
        appState.setDurationBars(bars);
        barsPillCombo.setSelectedId(bars, juce::dontSendNotification);
    };
    addAndMakeVisible(durationSlider);

    takesLabel.setText("Takes", juce::dontSendNotification);
    takesLabel.setFont(juce::Font(12.0f));
    takesLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    addAndMakeVisible(takesLabel);

    takesSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    takesSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 60, 20);
    takesSlider.setRange(1, 8, 1);
    takesSlider.setValue(appState.getNumTakes(), juce::dontSendNotification);
    takesSlider.setTextValueSuffix(" takes");
    takesSlider.onValueChange = [this] {
        int takes = (int)takesSlider.getValue();
        appState.setNumTakes(takes);
        takesPillCombo.setSelectedId(takes, juce::dontSendNotification);
    };
    addAndMakeVisible(takesSlider);

    // Compact pills for Chat composer (re-fit pill widths whenever selection changes)
    for (int b : { 4, 8, 12, 16, 24, 32 })
        barsPillCombo.addItem(juce::String(b) + " bars", b);
    barsPillCombo.setSelectedId(juce::jlimit(4, 32, appState.getDurationBars()), juce::dontSendNotification);
    barsPillCombo.setTooltip("Generation length in bars");
    barsPillCombo.onChange = [this]() {
        int bars = barsPillCombo.getSelectedId();
        if (bars > 0)
        {
            appState.setDurationBars(bars);
            durationSlider.setValue(bars, juce::dontSendNotification);
            resized();
        }
    };
    addAndMakeVisible(barsPillCombo);

    for (int t = 1; t <= 8; ++t)
        takesPillCombo.addItem(juce::String(t) + (t == 1 ? " take" : " takes"), t);
    takesPillCombo.setSelectedId(juce::jlimit(1, 8, appState.getNumTakes()), juce::dontSendNotification);
    takesPillCombo.setTooltip("Number of comping takes per track");
    takesPillCombo.onChange = [this]() {
        int takes = takesPillCombo.getSelectedId();
        if (takes > 0)
        {
            appState.setNumTakes(takes);
            takesSlider.setValue(takes, juce::dontSendNotification);
            resized();
        }
    };
    addAndMakeVisible(takesPillCombo);
    
    durationValueLabel.setVisible(false);
}

void PromptPanel::setupGenerateButton()
{
    askAgentButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    askAgentButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    askAgentButton.setTooltip("Send to Producer Agent for orchestration advice, prompt refinement, or draft creation (Enter)");
    askAgentButton.onClick = [this]() { triggerAskAgent(); };
    addAndMakeVisible(askAgentButton);

    generateButton.setColour(juce::TextButton::buttonColourId, AppColours::primary);
    generateButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    generateButton.setButtonText("Generate");
    generateButton.onClick = [this] { triggerGenerate(); };
    generateButton.setEnabled(true);
    generateButton.setVisible(true);
    addAndMakeVisible(generateButton);
    
    cancelButton.setColour(juce::TextButton::buttonColourId, AppColours::error);
    cancelButton.onClick = [this] {
        listeners.call(&PromptPanel::Listener::cancelRequested);
    };
    cancelButton.setVisible(false);
    addChildComponent(cancelButton);
    
    analyzeButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    analyzeButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    analyzeButton.setTooltip("Analyze a reference audio file or URL to extract BPM, key, and prompt hints");
    analyzeButton.onClick = [this] {
        juce::PopupMenu menu;
        menu.addItem(1, "Analyze Local File...");
        menu.addItem(2, "Analyze URL...");
        menu.addSeparator();
        menu.addItem(3, "Tip: Drag & drop audio anywhere on this panel", false, false);
        
        juce::Component::SafePointer<PromptPanel> safeThis(this);
        menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&analyzeButton),
            [safeThis](int result) {
                if (safeThis == nullptr)
                    return;
                if (result == 1)
                {
                    auto chooser = std::make_shared<juce::FileChooser>(
                        "Select Audio File to Analyze",
                        juce::File::getSpecialLocation(juce::File::userMusicDirectory),
                        "*.wav;*.mp3;*.flac;*.aiff;*.ogg;*.m4a;*.mid;*.midi");
                    
                    chooser->launchAsync(juce::FileBrowserComponent::openMode
                                         | juce::FileBrowserComponent::canSelectFiles,
                        [safeThis, chooser](const juce::FileChooser& fc) {
                            if (safeThis == nullptr)
                                return;
                            auto file = fc.getResult();
                            if (file.existsAsFile())
                                safeThis->listeners.call(&PromptPanel::Listener::analyzeFileRequested, file);
                        });
                }
                else if (result == 2)
                {
                    safeThis->showAnalyzeUrlDialog();
                }
            });
    };
    addAndMakeVisible(analyzeButton);
}

void PromptPanel::setupHistoryButton()
{
    historyButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    historyButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    historyButton.setTooltip("Show recent prompts (favorites and history)");
    historyButton.onClick = [this] { showHistoryPopup(); };
    addAndMakeVisible(historyButton);
}

void PromptPanel::setupStatusPanel()
{
    generationStatusLabel.setText("Generation: Idle", juce::dontSendNotification);
    generationStatusLabel.setFont(juce::Font(11.5f, juce::Font::bold));
    generationStatusLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    addAndMakeVisible(generationStatusLabel);

    generationDetailLabel.setText("Ready", juce::dontSendNotification);
    generationDetailLabel.setFont(juce::Font(11.5f));
    generationDetailLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    addAndMakeVisible(generationDetailLabel);
}

//==============================================================================
void PromptPanel::setViewMode(ViewMode newMode)
{
    viewMode = newMode;
    modeCombo.setSelectedId(viewMode == ViewMode::Builder ? 2 : 1, juce::dontSendNotification);
    resized();
    repaint();
}

void PromptPanel::setCollapsed(bool shouldCollapse)
{
    if (collapsed == shouldCollapse)
        return;

    collapsed = shouldCollapse;
    if (collapseButton != nullptr)
    {
        collapseButton->setPointingRight(collapsed);
        collapseButton->setTooltip(collapsed ? "Expand Agent sidebar" : "Collapse Agent sidebar");
    }

    listeners.call(&PromptPanel::Listener::sidebarCollapseToggled, collapsed);
    resized();
    repaint();
}

juce::String PromptPanel::getSelectedProviderId() const
{
    const int idx = providerCombo.getSelectedItemIndex();
    if (idx >= 0 && idx < providerIds.size())
        return providerIds[idx];
    return "apollo_local";
}

void PromptPanel::updateProvidersFromJson(const juce::String& json)
{
    auto parsed = juce::JSON::parse(json);
    auto* obj = parsed.getDynamicObject();
    if (obj == nullptr)
        return;

    auto* arr = obj->getProperty("providers").getArray();
    if (arr == nullptr || arr->isEmpty())
        return;

    const juce::String previousId = getSelectedProviderId();
    providerCombo.clear(juce::dontSendNotification);
    providerIds.clear();

    int selectedIndex = 0;
    for (int i = 0; i < arr->size(); ++i)
    {
        if (auto* p = (*arr)[i].getDynamicObject())
        {
            const juce::String id = p->getProperty("provider_id").toString();
            const juce::String name = p->getProperty("display_name").toString();
            const bool avail = (bool)p->getProperty("available");
            if (id.isEmpty())
                continue;

            providerIds.add(id);
            juce::String label = name.isNotEmpty() ? name : id;
            if (!avail && id != "apollo_local")
                label += " (Sign in)";
            providerCombo.addItem(label, providerIds.size());
            if (id == previousId)
                selectedIndex = providerIds.size() - 1;
        }
    }

    if (providerIds.size() > 0)
        providerCombo.setSelectedItemIndex(selectedIndex, juce::dontSendNotification);

    resized();
}

//==============================================================================
void PromptPanel::triggerGenerate(const juce::String& promptOverride)
{
    if (isGenerating)
        return;

    juce::String mainPrompt = promptOverride.trim().isNotEmpty()
        ? promptOverride.trim()
        : promptInput.getText().trim();

    if (mainPrompt.isEmpty())
        return;

    if (promptOverride.trim().isNotEmpty())
        promptInput.setText(mainPrompt, false);

    lastActivePrompt = mainPrompt;
    juce::String finalPrompt = getCombinedPrompt();

    historyManager.addPrompt(mainPrompt, "", appState.getBPM(), appState.getKey());
    appState.setPrompt(finalPrompt);

    if (viewMode == ViewMode::Chat)
        addUserCard("Generate: " + mainPrompt);

    listeners.call(&PromptPanel::Listener::generateRequested, finalPrompt);
}

void PromptPanel::triggerAskAgent()
{
    const juce::String message = promptInput.getText().trim();
    if (message.isEmpty())
        return;

    addUserCard(message);
    promptInput.clear();

    AgentChatRequest req;
    req.generateRequestId();
    req.providerId = getSelectedProviderId();
    req.mode = lastActivePrompt.isNotEmpty() ? "refine" : "chat";
    req.message = message;
    req.activePrompt = lastActivePrompt;
    req.negativePrompt = negativePromptInput.getText().trim();
    req.bpm = appState.getBPM();
    req.key = appState.getKey();
    req.bars = appState.getDurationBars();
    req.numTakes = appState.getNumTakes();

    if (!isConnected)
    {
        // Local offline response so Chat still works smoothly even before server connects
        AgentChatReply offlineReply;
        offlineReply.providerId = req.providerId;
        offlineReply.providerName = "Apollo Local (Offline)";
        offlineReply.replyText = "Backend is currently offline. Prepared your prompt draft below - start or reconnect the server, then click Generate This.";
        offlineReply.suggestedPrompt = lastActivePrompt.isNotEmpty()
            ? (lastActivePrompt + ", " + message)
            : message;
        offlineReply.suggestedAction = "generate";
        appendAgentReply(offlineReply);
        return;
    }

    listeners.call(&PromptPanel::Listener::agentChatRequested, req);
}

void PromptPanel::addUserCard(const juce::String& text)
{
    auto* card = chatCards.add(new ChatMessageCard(ChatMessageCard::Role::User, "You", text));
    chatContainer.addAndMakeVisible(card);
    layoutChatCards(true);
}

void PromptPanel::addSystemCard(const juce::String& title, const juce::String& body,
                                const juce::String& actionPrompt, const juce::String& actionLabel)
{
    auto* card = chatCards.add(new ChatMessageCard(
        ChatMessageCard::Role::System,
        title,
        body,
        actionPrompt,
        actionLabel.isNotEmpty() ? actionLabel : (actionPrompt.isNotEmpty() ? "New Variation" : ""),
        actionPrompt.isNotEmpty() ? "Use in Composer" : ""));

    if (actionPrompt.isNotEmpty())
    {
        card->onPrimaryAction = [this, actionPrompt]() { triggerGenerate(actionPrompt); };
        card->onSecondaryAction = [this, actionPrompt]() {
            promptInput.setText(actionPrompt, false);
            promptInput.grabKeyboardFocus();
        };
    }

    chatContainer.addAndMakeVisible(card);
    layoutChatCards(true);
}

void PromptPanel::addWelcomeCard()
{
    auto* card = chatCards.add(new ChatMessageCard(
        ChatMessageCard::Role::Welcome,
        "Apollo Producer Agent",
        "Ask for arrangement ideas, refine your active track, or drop a reference audio file. Pick a starter below or type below:"));

    struct Starter { const char* label; const char* prompt; };
    const Starter starters[] = {
        { "Ethiopian Jazz (104 BPM)", "ethiopian tezeta jazz groove with krar, washint flute, masenqo, and warm upright bass at 104 bpm" },
        { "West Coast G-Funk (92 BPM)", "laid back west coast g-funk beat at 92 bpm with moog sine lead, rhodes chords, and deep synth bass" },
        { "Dark Atmospheric Trap (140 BPM)", "dark atmospheric trap beat at 140 bpm with 808 glides, crisp hats, and eerie bell melody" }
    };

    for (const auto& s : starters)
    {
        juce::String promptStr(s.prompt);
        card->addStarterChip(s.label, [this, promptStr]() {
            promptInput.setText(promptStr, false);
            lastActivePrompt = promptStr;
            triggerGenerate(promptStr);
        });
    }

    chatContainer.addAndMakeVisible(card);
    layoutChatCards(false);
}

void PromptPanel::clearChatThread()
{
    chatCards.clear();
    lastActivePrompt.clear();
    addWelcomeCard();
    layoutChatCards(false);
}

void PromptPanel::appendAgentReply(const AgentChatReply& reply)
{
    juce::Component::SafePointer<PromptPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis, reply]() {
        if (safeThis == nullptr)
            return;

        juce::String header = reply.providerName.isNotEmpty() ? reply.providerName : "Apollo Agent";
        if (reply.status == "auth_required")
            header += " [Sign-in Required]";

        juce::String body = reply.replyText;
        if (!reply.toolNotes.isEmpty())
            body << "\n(" << reply.toolNotes.joinIntoString(" | ") << ")";

        if (reply.suggestedNegativePrompt.isNotEmpty())
            safeThis->negativePromptInput.setText(reply.suggestedNegativePrompt, false);

        if (reply.suggestedBars >= 4 && reply.suggestedBars <= 32)
        {
            safeThis->appState.setDurationBars(reply.suggestedBars);
            safeThis->durationSlider.setValue(reply.suggestedBars, juce::dontSendNotification);
            safeThis->barsPillCombo.setSelectedId(reply.suggestedBars, juce::dontSendNotification);
        }

        if (reply.suggestedPrompt.isNotEmpty())
            safeThis->lastActivePrompt = reply.suggestedPrompt;

        const bool hasPrompt = reply.suggestedPrompt.isNotEmpty();
        auto* card = safeThis->chatCards.add(new ChatMessageCard(
            ChatMessageCard::Role::Agent,
            header,
            body,
            reply.suggestedPrompt,
            hasPrompt ? "Generate This" : "",
            hasPrompt ? "Edit Prompt" : ""));

        if (hasPrompt)
        {
            const juce::String promptCopy = reply.suggestedPrompt;
            card->onPrimaryAction = [safeThis, promptCopy]() {
                if (safeThis != nullptr)
                    safeThis->triggerGenerate(promptCopy);
            };
            card->onSecondaryAction = [safeThis, promptCopy]() {
                if (safeThis != nullptr)
                {
                    safeThis->promptInput.setText(promptCopy, false);
                    safeThis->promptInput.grabKeyboardFocus();
                }
            };
        }

        safeThis->chatContainer.addAndMakeVisible(card);
        safeThis->layoutChatCards(true);
    });
}

void PromptPanel::appendReferenceAnalysisCard(const juce::String& summary, const juce::String& promptHints)
{
    juce::Component::SafePointer<PromptPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis, summary, promptHints]() {
        if (safeThis == nullptr)
            return;
        safeThis->addSystemCard("Reference Analysis", summary, promptHints, "Generate From Hints");
    });
}

void PromptPanel::layoutChatCards(bool scrollToBottom)
{
    const int viewW = juce::jmax(160, chatViewport.getWidth() - 10);
    int y = 4;
    for (auto* card : chatCards)
    {
        const int h = card->getPreferredHeight(viewW);
        card->setBounds(2, y, viewW - 4, h);
        y += h + 6;
    }

    const int contentH = juce::jmax(chatViewport.getHeight(), y + 4);
    chatContainer.setBounds(0, 0, viewW, contentH);

    if (scrollToBottom && contentH > chatViewport.getHeight())
        chatViewport.setViewPosition(0, contentH - chatViewport.getHeight());
}

//==============================================================================
void PromptPanel::showHistoryPopup()
{
    juce::PopupMenu menu;
    auto prompts = historyManager.getRecentPrompts(15);
    
    if (prompts.empty())
    {
        menu.addItem(-1, "(No prompt history)", false, false);
    }
    else
    {
        auto favorites = historyManager.getFavorites();
        if (!favorites.empty())
        {
            menu.addSectionHeader("Favorites");
            for (int i = 0; i < (int)favorites.size() && i < 5; i++)
            {
                juce::String displayText = favorites[i].prompt;
                if (displayText.length() > 48)
                    displayText = displayText.substring(0, 45) + "...";
                menu.addItem(100 + i, "* " + displayText);
            }
            menu.addSeparator();
        }
        
        menu.addSectionHeader("Recent Prompts");
        for (int i = 0; i < (int)prompts.size(); i++)
        {
            juce::String displayText = prompts[i].prompt;
            if (displayText.length() > 48)
                displayText = displayText.substring(0, 45) + "...";
            if (prompts[i].bpm > 0)
                displayText += " (" + juce::String(prompts[i].bpm) + " BPM)";
            menu.addItem(200 + i, displayText);
        }
        
        menu.addSeparator();
        menu.addItem(999, "Clear History");
    }
    
    juce::Component::SafePointer<PromptPanel> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&historyButton),
        [safeThis, prompts](int result) {
            if (safeThis == nullptr || result <= 0)
                return;
            if (result == 999)
            {
                safeThis->historyManager.clearHistory();
            }
            else if (result >= 100 && result < 200)
            {
                auto favorites = safeThis->historyManager.getFavorites();
                int idx = result - 100;
                if (idx >= 0 && idx < (int)favorites.size())
                    safeThis->promptSelected(favorites[idx]);
            }
            else if (result >= 200 && result < 999)
            {
                int idx = result - 200;
                if (idx >= 0 && idx < (int)prompts.size())
                    safeThis->promptSelected(prompts[idx]);
            }
        });
}

//==============================================================================
void PromptPanel::paint(juce::Graphics& g)
{
    g.setColour(AppColours::surface);
    g.fillRoundedRectangle(getLocalBounds().toFloat(), 8.0f);
    
    if (isDragOver)
    {
        g.setColour(AppColours::accent);
        g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(1.5f), 8.0f, 3.0f);
        g.setColour(AppColours::accent.withAlpha(0.12f));
        g.fillRoundedRectangle(getLocalBounds().toFloat().reduced(2.0f), 8.0f);
        g.setColour(AppColours::accent);
        g.setFont(juce::Font(15.0f, juce::Font::bold));
        g.drawText("Drop audio file to analyze", getLocalBounds(), juce::Justification::centred);
        return;
    }

    g.setColour(AppColours::border);
    g.drawRoundedRectangle(getLocalBounds().toFloat().reduced(0.5f), 8.0f, 1.0f);

    if (collapsed)
    {
        // Vertical label on minimized rail
        g.saveState();
        const float cx = (float)getWidth() * 0.5f;
        const float cy = (float)getHeight() * 0.5f + 16.0f;
        g.addTransform(juce::AffineTransform::rotation(-juce::MathConstants<float>::halfPi, cx, cy));
        g.setColour(AppColours::textSecondary);
        g.setFont(juce::Font(12.0f, juce::Font::bold));
        g.drawText("APOLLO AGENT", (int)(cx - 70.0f), (int)(cy - 10.0f), 140, 20, juce::Justification::centred);
        g.restoreState();
        return;
    }

    // Header separator
    g.setColour(AppColours::border.withAlpha(0.75f));
    g.drawHorizontalLine(42, 8.0f, (float)getWidth() - 8.0f);
}

void PromptPanel::mouseDown(const juce::MouseEvent& event)
{
    juce::ignoreUnused(event);
    if (collapsed)
        setCollapsed(false);
}

void PromptPanel::resized()
{
    auto bounds = getLocalBounds();

    if (collapsed)
    {
        // Hide everything except the expand chevron at top of the 34px rail
        for (int i = 0; i < getNumChildComponents(); ++i)
            getChildComponent(i)->setVisible(false);

        if (collapseButton != nullptr)
        {
            collapseButton->setVisible(true);
            collapseButton->setBounds(bounds.reduced(3, 6).removeFromTop(28));
        }
        return;
    }

    auto fitComboWidth = [](const juce::ComboBox& box, int minW, int maxW) -> int {
        const juce::String text = box.getText();
        const int measured = juce::Font(13.0f).getStringWidth(text) + 32;
        return juce::jlimit(minW, juce::jmax(minW, maxW), measured);
    };

    // Top Header Bar (42 px): content-fitted [Mode v] [Provider v]   ...   [New] [<<]
    auto header = bounds.removeFromTop(42).reduced(8, 7);
    if (collapseButton != nullptr)
    {
        collapseButton->setVisible(true);
        collapseButton->setBounds(header.removeFromRight(28));
        header.removeFromRight(4);
    }

    modeCombo.setVisible(true);
    providerCombo.setVisible(true);
    clearChatButton.setVisible(viewMode == ViewMode::Chat);

    if (viewMode == ViewMode::Chat)
    {
        clearChatButton.setBounds(header.removeFromRight(44));
        header.removeFromRight(6);
    }

    const int modeW = fitComboWidth(modeCombo, 64, juce::jmin(110, header.getWidth() / 2));
    modeCombo.setBounds(header.removeFromLeft(modeW));
    header.removeFromLeft(6);

    const int providerW = fitComboWidth(providerCombo, 84, header.getWidth());
    providerCombo.setBounds(header.removeFromLeft(providerW));

    auto body = bounds.reduced(10, 8);

    // Status row anchored at bottom in both modes
    auto statusRow = body.removeFromBottom(20);
    generationStatusLabel.setVisible(true);
    generationDetailLabel.setVisible(true);
    generationStatusLabel.setBounds(statusRow.removeFromLeft(116));
    generationDetailLabel.setBounds(statusRow);
    body.removeFromBottom(4);

    const bool isChat = (viewMode == ViewMode::Chat);

    // Toggle visibility of mode-specific components
    chatViewport.setVisible(isChat);
    if (composerResizeHandle != nullptr)
        composerResizeHandle->setVisible(isChat);
    barsPillCombo.setVisible(isChat);
    takesPillCombo.setVisible(isChat);
    excludeToggleButton.setVisible(isChat);
    askAgentButton.setVisible(isChat);

    promptLabel.setVisible(!isChat);
    durationLabel.setVisible(!isChat);
    durationSlider.setVisible(!isChat);
    takesLabel.setVisible(!isChat);
    takesSlider.setVisible(!isChat);
    quickTagsLabel.setVisible(!isChat);
    for (auto* btn : quickTagButtons)
        btn->setVisible(!isChat);

    promptInput.setVisible(true);
    analyzeButton.setVisible(true);
    historyButton.setVisible(true);
    generateButton.setVisible(!isGenerating);
    cancelButton.setVisible(isGenerating);

    if (isChat)
    {
        // Primary Action Row: [Ask Agent] [Generate / Cancel]
        auto actionRow = body.removeFromBottom(32);
        const int askW = juce::jmax(88, (actionRow.getWidth() - 6) * 42 / 100);
        askAgentButton.setButtonText("Ask Agent");
        askAgentButton.setBounds(actionRow.removeFromLeft(askW));
        actionRow.removeFromLeft(6);
        generateButton.setBounds(actionRow);
        cancelButton.setBounds(actionRow);

        body.removeFromBottom(6);

        // Measure toolbar needs so we know exact remaining space for intelligent composer clamp
        const int barsW = fitComboWidth(barsPillCombo, 68, 96);
        const int takesW = fitComboWidth(takesPillCombo, 68, 96);
        const int exclW = 62;
        const int histW = 58;
        const int analyzeW = 64;
        const int singleRowNeeded = barsW + 4 + takesW + 10 + exclW + 4 + histW + 4 + analyzeW;
        const bool singleToolbarRow = (body.getWidth() >= singleRowNeeded);
        const int toolbarTotalH = singleToolbarRow ? 26 : (26 + 5 + 26);
        const int excludeH = showExcludeInChat ? 32 : 0;
        const int handleH = 12;

        // Intelligently clamp composer input height so chatViewport always keeps >= 110px
        const int maxInputH = juce::jmax(54, body.getHeight() - toolbarTotalH - excludeH - handleH - 12 - 110);
        const int inputH = juce::jlimit(54, maxInputH, composerInputHeight);

        promptInput.setBounds(body.removeFromBottom(inputH));
        body.removeFromBottom(6);

        if (showExcludeInChat)
        {
            negativePromptLabel.setVisible(false);
            negativePromptInput.setVisible(true);
            negativePromptInput.setBounds(body.removeFromBottom(26));
            body.removeFromBottom(6);
        }
        else
        {
            negativePromptLabel.setVisible(false);
            negativePromptInput.setVisible(false);
        }

        // Compact pills on left; [Exclude] [History] [Analyze] aligned cleanly together
        if (singleToolbarRow)
        {
            auto toolbarRow = body.removeFromBottom(26);
            barsPillCombo.setBounds(toolbarRow.removeFromLeft(barsW));
            toolbarRow.removeFromLeft(4);
            takesPillCombo.setBounds(toolbarRow.removeFromLeft(takesW));

            analyzeButton.setBounds(toolbarRow.removeFromRight(analyzeW));
            toolbarRow.removeFromRight(4);
            historyButton.setBounds(toolbarRow.removeFromRight(histW));
            toolbarRow.removeFromRight(4);
            excludeToggleButton.setBounds(toolbarRow.removeFromRight(exclW));
        }
        else
        {
            auto toolsRow = body.removeFromBottom(26);
            const int gap = 4;
            const int thirdTools = (toolsRow.getWidth() - gap * 2) / 3;
            excludeToggleButton.setBounds(toolsRow.removeFromLeft(thirdTools));
            toolsRow.removeFromLeft(gap);
            historyButton.setBounds(toolsRow.removeFromLeft(thirdTools));
            toolsRow.removeFromLeft(gap);
            analyzeButton.setBounds(toolsRow);
            body.removeFromBottom(5);

            auto pillRow = body.removeFromBottom(26);
            barsPillCombo.setBounds(pillRow.removeFromLeft(barsW));
            pillRow.removeFromLeft(4);
            takesPillCombo.setBounds(pillRow.removeFromLeft(takesW));
        }

        body.removeFromBottom(2);

        // Horizontal drag splitter above composer dock
        if (composerResizeHandle != nullptr)
            composerResizeHandle->setBounds(body.removeFromBottom(handleH));

        body.removeFromBottom(2);

        // Chat thread fills all remaining vertical space (always >= 110px scrollable)
        chatViewport.setBounds(body);
        layoutChatCards(false);
    }
    else
    {
        // Builder mode — structured studio form
        negativePromptLabel.setVisible(true);
        negativePromptInput.setVisible(true);

        promptLabel.setBounds(body.removeFromTop(20));
        body.removeFromTop(4);

        const int reserved = 18 + 26 + 26 + 26 + 18 + 54 + 68 + 56;
        const int promptH = juce::jmax(64, body.getHeight() - reserved);
        promptInput.setBounds(body.removeFromTop(promptH));
        body.removeFromTop(8);

        // Quick-tag studio chips (2 rows x 2 columns — readable at any width)
        quickTagsLabel.setBounds(body.removeFromTop(18));
        body.removeFromTop(4);
        auto chipArea = body.removeFromTop(54);
        const int cols = 2;
        const int chipH = 24;
        const int chipGap = 4;
        const int chipW = (chipArea.getWidth() - chipGap) / cols;
        for (int i = 0; i < quickTagButtons.size() && i < 4; ++i)
        {
            int r = i / cols;
            int c = i % cols;
            quickTagButtons[i]->setBounds(chipArea.getX() + c * (chipW + chipGap),
                                          chipArea.getY() + r * (chipH + chipGap),
                                          chipW, chipH);
        }
        for (int i = 4; i < quickTagButtons.size(); ++i)
            quickTagButtons[i]->setVisible(false);

        body.removeFromTop(8);

        negativePromptLabel.setBounds(body.removeFromTop(18));
        body.removeFromTop(2);
        negativePromptInput.setBounds(body.removeFromTop(26));
        body.removeFromTop(8);

        auto durRow = body.removeFromTop(26);
        durationLabel.setBounds(durRow.removeFromLeft(62));
        durationSlider.setBounds(durRow);
        body.removeFromTop(6);

        auto takesRow = body.removeFromTop(26);
        takesLabel.setBounds(takesRow.removeFromLeft(62));
        takesSlider.setBounds(takesRow);
        body.removeFromTop(10);

        // Full-width Generate/Cancel above History | Analyze so labels never clip
        auto primaryRow = body.removeFromTop(32);
        generateButton.setBounds(primaryRow);
        cancelButton.setBounds(primaryRow);
        body.removeFromTop(6);

        auto auxRow = body.removeFromTop(26);
        const int halfAux = (auxRow.getWidth() - 6) / 2;
        historyButton.setBounds(auxRow.removeFromLeft(halfAux));
        auxRow.removeFromLeft(6);
        analyzeButton.setBounds(auxRow);
    }
}

//==============================================================================
juce::String PromptPanel::getPromptText() const
{
    return promptInput.getText();
}

juce::String PromptPanel::getNegativePromptText() const
{
    return negativePromptInput.getText();
}

juce::String PromptPanel::getCombinedPrompt() const
{
    juce::String combined = promptInput.getText().trim();
    if (combined.isEmpty())
        combined = lastActivePrompt;

    juce::String negative = negativePromptInput.getText().trim();
    if (negative.isNotEmpty())
        combined += " negative prompt: " + negative;
    
    return combined;
}

void PromptPanel::setPromptText(const juce::String& text)
{
    promptInput.setText(text);
    if (text.trim().isNotEmpty())
        lastActivePrompt = text.trim();
}

void PromptPanel::appendToPrompt(const juce::String& text)
{
    juce::String current = promptInput.getText();
    if (current.isNotEmpty() && !current.endsWithChar(' '))
        current += " ";
    promptInput.setText(current + text);
}

void PromptPanel::setNegativePromptText(const juce::String& text)
{
    negativePromptInput.setText(text);
}

void PromptPanel::setGenerateEnabled(bool enabled)
{
    generateButton.setEnabled(enabled && isConnected && !isGenerating);
}

//==============================================================================
void PromptPanel::promptSelected(const PromptEntry& entry)
{
    setPromptText(entry.prompt);
    if (entry.bpm > 0)
        appState.setBPM(entry.bpm);
    if (entry.key.isNotEmpty())
        appState.setKey(entry.key);
}

//==============================================================================
void PromptPanel::onGenerationStarted()
{
    juce::Component::SafePointer<PromptPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis] {
        if (safeThis == nullptr)
            return;
        safeThis->isGenerating = true;
        safeThis->hasAck = false;
        safeThis->generateButton.setVisible(false);
        safeThis->cancelButton.setVisible(!safeThis->collapsed);
        safeThis->promptInput.setEnabled(false);
        safeThis->negativePromptInput.setEnabled(false);
        safeThis->durationSlider.setEnabled(false);
        safeThis->barsPillCombo.setEnabled(false);
        safeThis->takesPillCombo.setEnabled(false);
        safeThis->askAgentButton.setEnabled(false);
        safeThis->updateGenerationStatus("Generating", "Waiting for backend...");
    });
}

void PromptPanel::onGenerationProgress(const GenerationProgress& progress)
{
    lastProgress = progress;
    if (!hasAck)
    {
        hasAck = true;
        updateGenerationStatus("Active", progress.message.isNotEmpty() ? progress.message : "Generation started");
        return;
    }

    juce::String detail = progress.stepName;
    if (progress.progress > 0.0f)
        detail += " (" + juce::String((int)(progress.progress * 100.0f)) + "%)";
    if (progress.message.isNotEmpty())
        detail += " - " + progress.message;
    updateGenerationStatus("Generating", detail);
}

void PromptPanel::onGenerationCompleted(const juce::File& outputFile)
{
    juce::Component::SafePointer<PromptPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis, outputFile] {
        if (safeThis == nullptr)
            return;
        safeThis->isGenerating = false;
        juce::String detail = outputFile.existsAsFile()
            ? ("Saved: " + outputFile.getFileName())
            : "Generation finished";
        safeThis->updateGenerationStatus("Complete", detail);
        
        safeThis->generateButton.setVisible(!safeThis->collapsed);
        safeThis->generateButton.setEnabled(true);
        safeThis->generateButton.setButtonText(safeThis->isConnected ? "Generate" : "Generate (Offline)");
        safeThis->cancelButton.setVisible(false);
        
        safeThis->promptInput.setEnabled(true);
        safeThis->negativePromptInput.setEnabled(true);
        safeThis->durationSlider.setEnabled(true);
        safeThis->barsPillCombo.setEnabled(true);
        safeThis->takesPillCombo.setEnabled(true);
        safeThis->askAgentButton.setEnabled(true);

        if (safeThis->viewMode == ViewMode::Chat)
        {
            safeThis->addSystemCard("Generation Complete",
                                    detail + "\nType a follow-up to refine, or generate another variation.",
                                    safeThis->lastActivePrompt,
                                    "New Variation");
        }
        safeThis->repaint();
    });
}

void PromptPanel::onGenerationError(const juce::String& error)
{
    juce::Component::SafePointer<PromptPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis, error] {
        if (safeThis == nullptr)
            return;
        safeThis->isGenerating = false;
        juce::String detail = error.isNotEmpty() ? error : "Generation failed or cancelled";
        safeThis->updateGenerationStatus("Error", detail);
        
        safeThis->generateButton.setVisible(!safeThis->collapsed);
        safeThis->generateButton.setEnabled(true);
        safeThis->generateButton.setButtonText(safeThis->isConnected ? "Generate" : "Generate (Offline)");
        safeThis->cancelButton.setVisible(false);
        
        safeThis->promptInput.setEnabled(true);
        safeThis->negativePromptInput.setEnabled(true);
        safeThis->durationSlider.setEnabled(true);
        safeThis->barsPillCombo.setEnabled(true);
        safeThis->takesPillCombo.setEnabled(true);
        safeThis->askAgentButton.setEnabled(true);
        safeThis->repaint();
    });
}

void PromptPanel::onConnectionStatusChanged(bool connected)
{
    juce::Component::SafePointer<PromptPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis, connected] {
        if (safeThis == nullptr)
            return;
        safeThis->isConnected = connected;
        safeThis->generateButton.setEnabled(!safeThis->isGenerating);
        safeThis->generateButton.setButtonText(connected ? "Generate" : "Generate (Offline)");
        if (!connected && !safeThis->isGenerating)
            safeThis->updateGenerationStatus("Offline", "Server not connected");
        else if (connected && !safeThis->isGenerating)
            safeThis->updateGenerationStatus("Ready", "Connected to backend");
    });
}

void PromptPanel::updateGenerationStatus(const juce::String& status, const juce::String& detail)
{
    juce::Component::SafePointer<PromptPanel> safeThis(this);
    juce::MessageManager::callAsync([safeThis, status, detail] {
        if (safeThis == nullptr)
            return;
        safeThis->generationStatusLabel.setText("Status: " + status, juce::dontSendNotification);
        safeThis->generationDetailLabel.setText(detail.isNotEmpty() ? detail : " ", juce::dontSendNotification);
        if (status == "Error")
            safeThis->generationStatusLabel.setColour(juce::Label::textColourId, AppColours::error);
        else if (status == "Complete" || status == "Ready")
            safeThis->generationStatusLabel.setColour(juce::Label::textColourId, AppColours::success);
        else
            safeThis->generationStatusLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    });
}

//==============================================================================
void PromptPanel::addListener(Listener* listener)
{
    listeners.add(listener);
}

void PromptPanel::removeListener(Listener* listener)
{
    listeners.remove(listener);
}

//==============================================================================
bool PromptPanel::isInterestedInFileDrag(const juce::StringArray& files)
{
    for (const auto& path : files)
    {
        if (isAudioFile(juce::File(path)))
            return true;
    }
    return false;
}

void PromptPanel::fileDragEnter(const juce::StringArray&, int, int)
{
    isDragOver = true;
    repaint();
}

void PromptPanel::fileDragExit(const juce::StringArray&)
{
    isDragOver = false;
    repaint();
}

void PromptPanel::filesDropped(const juce::StringArray& files, int, int)
{
    isDragOver = false;
    repaint();
    
    for (const auto& path : files)
    {
        juce::File file(path);
        if (isAudioFile(file) && file.existsAsFile())
        {
            listeners.call(&PromptPanel::Listener::analyzeFileRequested, file);
            break;
        }
    }
}

bool PromptPanel::isAudioFile(const juce::File& file) const
{
    auto ext = file.getFileExtension().toLowerCase();
    return ext == ".wav" || ext == ".mp3" || ext == ".flac"
        || ext == ".aiff" || ext == ".aif" || ext == ".ogg"
        || ext == ".m4a" || ext == ".mid" || ext == ".midi";
}

void PromptPanel::showAnalyzeUrlDialog()
{
    auto* dialog = new juce::AlertWindow("Analyze URL",
        "Enter a URL to analyze (YouTube, SoundCloud, etc.)",
        juce::MessageBoxIconType::QuestionIcon,
        this);
    
    dialog->addTextEditor("url", "", "URL:");
    dialog->addButton("Analyze", 1, juce::KeyPress(juce::KeyPress::returnKey));
    dialog->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    
    juce::Component::SafePointer<PromptPanel> safeThis(this);
    dialog->enterModalState(true, juce::ModalCallbackFunction::create(
        [safeThis, dialog](int result) {
            if (safeThis != nullptr && result == 1)
            {
                auto url = dialog->getTextEditorContents("url").trim();
                if (url.isNotEmpty())
                    safeThis->listeners.call(&PromptPanel::Listener::analyzeUrlRequested, url);
            }
            delete dialog;
        }), true);
}
