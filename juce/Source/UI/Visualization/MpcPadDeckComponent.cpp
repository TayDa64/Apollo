/*
  ==============================================================================

    MpcPadDeckComponent.cpp

    Implementation of the Akai MPC-style 16-pad deck for the Piano Roll.

  ==============================================================================
*/

#include "MpcPadDeckComponent.h"
#include "../Theme/ColourScheme.h"
#include <cmath>

#if JUCE_WINDOWS
 #ifndef NOMINMAX
  #define NOMINMAX
 #endif
 #include <windows.h>
#endif

namespace
{
#if JUCE_WINDOWS
MpcPadDeckComponent* gActiveMpcPadDeckForHook = nullptr;
HHOOK gMpcNumpadKeyboardHook = nullptr;

bool isTextEditorFocused()
{
    for (auto* c = juce::Component::getCurrentlyFocusedComponent(); c != nullptr; c = c->getParentComponent())
    {
        if (dynamic_cast<juce::TextEditor*>(c) != nullptr)
            return true;
    }
    return false;
}
#endif

bool isSupportedAudioPath(const juce::String& path)
{
    const auto lower = path.toLowerCase();
    return lower.endsWith(".wav") || lower.endsWith(".aif") || lower.endsWith(".aiff")
        || lower.endsWith(".flac") || lower.endsWith(".ogg") || lower.endsWith(".mp3");
}

bool isXpmPath(const juce::String& path)
{
    return path.toLowerCase().endsWith(".xpm");
}

juce::String formatMidiNoteShort(int midiNote)
{
    return juce::MidiMessage::getMidiNoteName(juce::jlimit(0, 127, midiNote), true, true, 3)
         + "·" + juce::String(midiNote);
}

juce::String formatPadCode(int padIndex, int bankIndex = 0)
{
    static constexpr char kBankLetters[4] = { 'A', 'B', 'C', 'D' };
    const char bankChar = kBankLetters[juce::jlimit(0, 3, bankIndex)];
    return juce::String::charToString(bankChar) + juce::String(padIndex + 1).paddedLeft('0', 2);
}

juce::String formatBankLabel(int bankIndex)
{
    static constexpr const char* kBankLabels[4] = { "BANK A", "BANK B", "BANK C", "BANK D" };
    return kBankLabels[juce::jlimit(0, 3, bankIndex)];
}

juce::String formatKeyBadge(int keyCode)
{
    if (keyCode <= 0)
        return "--";
    if (keyCode >= juce::KeyPress::numberPad0 && keyCode <= juce::KeyPress::numberPad9)
        return "N" + juce::String(keyCode - juce::KeyPress::numberPad0);
    if (keyCode >= juce::KeyPress::F1Key && keyCode <= juce::KeyPress::F12Key)
        return "F" + juce::String(keyCode - juce::KeyPress::F1Key + 1);
    auto basic = mmg::MpcPadSampler::keyCodeToDisplayName(keyCode);
    if (basic.startsWithChar('#'))
        return juce::KeyPress(keyCode).getTextDescription().toUpperCase().substring(0, 4);
    return basic;
}

bool isReservedGlobalNavigationKey(const juce::KeyPress& key)
{
    return key.isKeyCode(juce::KeyPress::spaceKey)
        || key.isKeyCode(juce::KeyPress::escapeKey)
        || key.isKeyCode(juce::KeyPress::deleteKey)
        || key.isKeyCode(juce::KeyPress::backspaceKey)
        || key.isKeyCode(juce::KeyPress::returnKey)
        || key.isKeyCode(juce::KeyPress::tabKey)
        || key.isKeyCode(juce::KeyPress::leftKey)
        || key.isKeyCode(juce::KeyPress::rightKey)
        || key.isKeyCode(juce::KeyPress::upKey)
        || key.isKeyCode(juce::KeyPress::downKey)
        || key.isKeyCode(juce::KeyPress::homeKey)
        || key.isKeyCode(juce::KeyPress::endKey);
}
} // namespace

//==============================================================================
MpcPadDeckComponent::MpcPadDeckComponent(mmg::AudioEngine& engine, Project::ProjectState* state)
    : audioEngine(engine),
      projectState(state)
{
    setWantsKeyboardFocus(true);

    audioEngine.addListener(this);

    // Header: Load .XPM Kit button
    loadXpmButton.setTooltip("Load an Akai MPC .xpm Drum or Keygroup kit onto the 16 pads");
    loadXpmButton.setColour(juce::TextButton::buttonColourId, AppColours::primary.withAlpha(0.24f));
    loadXpmButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    loadXpmButton.onClick = [this] { browseAndLoadXpmKit(); };
    addAndMakeVisible(loadXpmButton);

    // Routing row: MIDI Input selector
    midiInputSelector.setTooltip("Select hardware MIDI pad/keyboard input routing");
    midiInputSelector.setColour(juce::ComboBox::backgroundColourId, AppColours::mpcControlBg);
    midiInputSelector.setColour(juce::ComboBox::textColourId, AppColours::textPrimary);
    midiInputSelector.setColour(juce::ComboBox::outlineColourId, AppColours::border);
    midiInputSelector.setColour(juce::ComboBox::arrowColourId, AppColours::textSecondary);
    midiInputSelector.onChange = [this]
    {
        const int id = midiInputSelector.getSelectedId();
        if (id == 1)
        {
            audioEngine.setSelectedMidiInputId({});
            setStatusText("MIDI In: All connected hardware devices");
        }
        else if (id == 2)
        {
            audioEngine.setSelectedMidiInputId("none");
            setStatusText("MIDI In: Disabled");
        }
        else if (id >= 10)
        {
            const int idx = id - 10;
            if (idx >= 0 && idx < cachedMidiDeviceIds.size())
            {
                audioEngine.setSelectedMidiInputId(cachedMidiDeviceIds[idx]);
                setStatusText("MIDI In: " + midiInputSelector.getText());
            }
        }
    };
    addAndMakeVisible(midiInputSelector);

    // Routing row: QWERTY / Full Level / Step Rec toggles
    qwertyToggle.setClickingTogglesState(true);
    qwertyToggle.setToggleState(qwertyEnabled, juce::dontSendNotification);
    qwertyToggle.setTooltip("Enable computer keyboard pad triggering (QWERTY 1234/QWER/ASDF/ZXCV + Ten-Key Numpad when NumLock is OFF)");
    qwertyToggle.onClick = [this]
    {
        qwertyEnabled = qwertyToggle.getToggleState();
        updateToggleStyles();
        setStatusText(qwertyEnabled
            ? (cachedNumLockOff ? "Pad Keys ON (QWERTY + Ten-Key Numpad active)" : "Pad Keys ON (QWERTY · turn NumLock OFF for 10-Key Pads)")
            : "Pad Keys OFF");
        repaint();
    };
    addAndMakeVisible(qwertyToggle);

    fullLevelToggle.setClickingTogglesState(true);
    fullLevelToggle.setToggleState(fullLevelEnabled, juce::dontSendNotification);
    fullLevelToggle.setTooltip("Full Level ON: consistent punchy hits (vel 115 / HW 127). OFF: vertical click position / pad pressure controls velocity");
    fullLevelToggle.onClick = [this]
    {
        fullLevelEnabled = fullLevelToggle.getToggleState();
        audioEngine.setMpcFullLevelEnabled(fullLevelEnabled);
        updateToggleStyles();
        syncHardwareLeds();
    };
    addAndMakeVisible(fullLevelToggle);

    stepRecToggle.setClickingTogglesState(true);
    stepRecToggle.setToggleState(stepRecordEnabled, juce::dontSendNotification);
    stepRecToggle.setTooltip("Record / stamp pad hits onto the active Piano Roll track at the playhead");
    stepRecToggle.onClick = [this]
    {
        stepRecordEnabled = stepRecToggle.getToggleState();
        audioEngine.setRecordingArmed(stepRecordEnabled);
        updateToggleStyles();
        syncHardwareLeds();
        setStatusText(stepRecordEnabled ? "Pad Rec ON: pad hits stamp notes into active track" : "Pad Rec OFF: audition only");
    };
    addAndMakeVisible(stepRecToggle);

    // Selected-pad inspector buttons
    loadSampleButton.setTooltip("Load a WAV/AIFF/FLAC/OGG/MP3 sample onto the selected pad");
    loadSampleButton.setColour(juce::TextButton::buttonColourId, AppColours::mpcControlRaised);
    loadSampleButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    loadSampleButton.onClick = [this] { browseAndLoadSampleForPad(selectedPadIndex); };
    addAndMakeVisible(loadSampleButton);

    keyLearnButton.setTooltip("Map a computer keyboard key to the selected pad");
    keyLearnButton.onClick = [this]
    {
        if (keyLearnPadIndex == selectedPadIndex)
            cancelKeyLearn();
        else
            beginKeyLearn(selectedPadIndex);
    };
    addAndMakeVisible(keyLearnButton);

    midiLearnButton.setTooltip("Map an incoming hardware MIDI pad/key note to the selected pad");
    midiLearnButton.onClick = [this]
    {
        if (midiLearnPadIndex == selectedPadIndex)
            cancelMidiLearn();
        else
            beginMidiLearn(selectedPadIndex);
    };
    addAndMakeVisible(midiLearnButton);

    clearPadButton.setTooltip("Reset selected pad back to the active track's instrument note");
    clearPadButton.setColour(juce::TextButton::buttonColourId, AppColours::mpcControlRaised);
    clearPadButton.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
    clearPadButton.onClick = [this]
    {
        auto& sampler = audioEngine.getMpcPadSampler();
        sampler.clearPadToTrackNote(selectedPadIndex);
        if (!sampler.hasAnyCustomSamples())
            audioEngine.setMpcPadPlaybackTrack(-1);
        savePadsToProjectState();
        syncInspectorFromSelectedPad();
        syncHardwareLeds();
        setStatusText("Reset " + formatPadCode(selectedPadIndex, activeBankIndex) + " to active track note");
        repaint();
    };
    addAndMakeVisible(clearPadButton);

    auto configureSlider = [](juce::Slider& s, double minV, double maxV, double step, const juce::String& suffix)
    {
        s.setSliderStyle(juce::Slider::LinearHorizontal);
        s.setTextBoxStyle(juce::Slider::TextBoxRight, false, 44, 16);
        s.setRange(minV, maxV, step);
        s.setTextValueSuffix(suffix);
        s.setColour(juce::Slider::trackColourId, AppColours::mpcAccent.withAlpha(0.75f));
        s.setColour(juce::Slider::thumbColourId, AppColours::textPrimary);
        s.setColour(juce::Slider::backgroundColourId, AppColours::mpcControlBg);
        s.setColour(juce::Slider::textBoxTextColourId, AppColours::textSecondary);
        s.setColour(juce::Slider::textBoxBackgroundColourId, AppColours::mpcControlBg);
        s.setColour(juce::Slider::textBoxOutlineColourId, AppColours::borderSubtle);
    };

    configureSlider(padVolumeSlider, 0.0, 150.0, 1.0, "%");
    padVolumeSlider.setTooltip("Selected pad output level");
    padVolumeSlider.onValueChange = [this]
    {
        if (updatingInspector) return;
        audioEngine.getMpcPadSampler().setPadVolume(selectedPadIndex, (float)(padVolumeSlider.getValue() / 100.0));
        savePadsToProjectState();
    };
    addAndMakeVisible(padVolumeSlider);

    configureSlider(padPanSlider, -100.0, 100.0, 1.0, "");
    padPanSlider.setTooltip("Selected pad stereo pan (-100 L .. 0 C .. +100 R)");
    padPanSlider.onValueChange = [this]
    {
        if (updatingInspector) return;
        audioEngine.getMpcPadSampler().setPadPan(selectedPadIndex, (float)(padPanSlider.getValue() / 100.0));
        savePadsToProjectState();
    };
    addAndMakeVisible(padPanSlider);

    configureSlider(padTuneSlider, -12.0, 12.0, 0.5, "st");
    padTuneSlider.setTooltip("Selected pad pitch tune in semitones");
    padTuneSlider.onValueChange = [this]
    {
        if (updatingInspector) return;
        audioEngine.getMpcPadSampler().setPadTuneSemitones(selectedPadIndex, (float)padTuneSlider.getValue());
        savePadsToProjectState();
    };
    addAndMakeVisible(padTuneSlider);

    audioEngine.setMpcFullLevelEnabled(fullLevelEnabled);
    audioEngine.setMpcPadBank(activeBankIndex);
    cachedNumLockOff = isNumLockOff();

    refreshMidiInputSelector();
    loadPadsFromProjectState();
    syncInspectorFromSelectedPad();
    updateToggleStyles();
    syncHardwareLeds(true);
    installNumpadKeyboardHook();

    startTimerHz(30);
}

MpcPadDeckComponent::~MpcPadDeckComponent()
{
    stopTimer();
    removeNumpadKeyboardHook();
    cancelMidiLearn();
    audioEngine.removeListener(this);
}

//==============================================================================
void MpcPadDeckComponent::setProjectState(Project::ProjectState* state)
{
    projectState = state;
    loadPadsFromProjectState();
    syncInspectorFromSelectedPad();
    repaint();
}

void MpcPadDeckComponent::setActiveTrackContext(int projectTrackIndex,
                                                int audioTrackIndex,
                                                const juce::String& trackName)
{
    activeProjectTrackIndex = juce::jmax(0, projectTrackIndex);
    activeAudioTrackIndex = juce::jmax(0, audioTrackIndex);
    activeTrackName = trackName.isNotEmpty()
        ? trackName
        : ("Track " + juce::String(activeProjectTrackIndex + 1));

    audioEngine.setMpcPadMidiTrack(activeAudioTrackIndex);
    repaint();
}

void MpcPadDeckComponent::setAvailableInstruments(
    const std::map<juce::String, std::vector<const mmg::InstrumentDefinition*>>& byCategory)
{
    availableInstruments = byCategory;
}

void MpcPadDeckComponent::setAdditionalInstrumentMenuItems(const std::vector<UI::InstrumentMenuItem>& items)
{
    additionalInstrumentMenuItems = items;
}

//==============================================================================
void MpcPadDeckComponent::visibilityChanged()
{
    if (!isVisible())
    {
        cancelKeyLearn();
        cancelMidiLearn();
    }
}

void MpcPadDeckComponent::loadPadsFromProjectState()
{
    auto& sampler = audioEngine.getMpcPadSampler();
    // Always reset to clean Bank A defaults first so projects without <MPC_PADS>
    // (or partial pad sets) never inherit stale samples from a previous project.
    sampler.resetAllPadsToDefaults();
    audioEngine.setMpcPadPlaybackTrack(-1);

    if (projectState == nullptr)
        return;

    auto root = projectState->getState();
    auto padsNode = root.getChildWithName(Project::IDs::MPC_PADS);
    if (!padsNode.isValid() || padsNode.getNumChildren() == 0)
        return;

    const int savedPlaybackTrack = (int)padsNode.getProperty(Project::IDs::playbackTrack, -1);

    for (const auto& child : padsNode)
    {
        if (!child.hasType(Project::IDs::PAD))
            continue;

        const int padIdx = (int)child.getProperty(Project::IDs::index, -1);
        if (padIdx < 0 || padIdx >= mmg::MpcPadSampler::numPads)
            continue;

        auto cfg = sampler.getPadConfig(padIdx);
        if (child.hasProperty(Project::IDs::name))
            cfg.name = child.getProperty(Project::IDs::name).toString();
        if (child.hasProperty(Project::IDs::midiNote))
            cfg.midiNote = (int)child.getProperty(Project::IDs::midiNote);
        if (child.hasProperty(Project::IDs::keyCode))
            cfg.keyCode = (int)child.getProperty(Project::IDs::keyCode);
        if (child.hasProperty(Project::IDs::volume))
            cfg.volume = (float)child.getProperty(Project::IDs::volume);
        if (child.hasProperty(Project::IDs::pan))
            cfg.pan = (float)child.getProperty(Project::IDs::pan);
        if (child.hasProperty(Project::IDs::tune))
            cfg.tuneSemitones = (float)child.getProperty(Project::IDs::tune);
        if (child.hasProperty(Project::IDs::rootNote))
            cfg.rootNote = (int)child.getProperty(Project::IDs::rootNote);
        else
            cfg.rootNote = cfg.midiNote;
        if (child.hasProperty(Project::IDs::muteGroup))
            cfg.muteGroup = (int)child.getProperty(Project::IDs::muteGroup);

        const int srcTypeInt = (int)child.getProperty(Project::IDs::sourceType, 0);
        const auto savedSourceType = static_cast<mmg::MpcPadSourceType>(juce::jlimit(0, 2, srcTypeInt));
        const auto savedSamplePath = child.getProperty(Project::IDs::samplePath).toString();
        const auto savedInstrumentId = child.getProperty(Project::IDs::instrumentId).toString();

        // Start in TrackNote mode; only promote to SampleFile/Instrument if decoding actually succeeds
        cfg.sourceType = mmg::MpcPadSourceType::TrackNote;
        cfg.samplePath.clear();
        cfg.instrumentId.clear();
        sampler.setPadConfig(padIdx, cfg);

        bool loadedAudio = false;
        if (savedSourceType == mmg::MpcPadSourceType::Instrument && savedInstrumentId.isNotEmpty())
        {
            loadedAudio = audioEngine.loadMpcPadInstrument(padIdx, savedInstrumentId);
            if (!loadedAudio && savedSamplePath.isNotEmpty())
            {
                juce::File f(savedSamplePath);
                if (f.existsAsFile())
                    loadedAudio = audioEngine.loadMpcPadSample(padIdx, f, cfg.name, cfg.rootNote);
            }
        }
        else if (savedSourceType == mmg::MpcPadSourceType::SampleFile && savedSamplePath.isNotEmpty())
        {
            juce::File f(savedSamplePath);
            if (f.existsAsFile())
                loadedAudio = audioEngine.loadMpcPadSample(padIdx, f, cfg.name, cfg.rootNote);
        }

        // Re-apply user tuning/volume/pan/rootNote/muteGroup/keyCode/name after sample load
        sampler.setPadVolume(padIdx, cfg.volume);
        sampler.setPadPan(padIdx, cfg.pan);
        sampler.setPadTuneSemitones(padIdx, cfg.tuneSemitones);
        sampler.setPadMidiNote(padIdx, cfg.midiNote);
        sampler.setPadRootNote(padIdx, cfg.rootNote);
        sampler.setPadMuteGroup(padIdx, cfg.muteGroup);
        sampler.setPadKeyCode(padIdx, cfg.keyCode);
        if (loadedAudio && cfg.name.isNotEmpty())
            sampler.setPadName(padIdx, cfg.name);
        else if (!loadedAudio && savedSourceType != mmg::MpcPadSourceType::TrackNote)
            sampler.setPadName(padIdx, mmg::MpcPadSampler::createDefaultPadConfig(padIdx).name);
    }

    if (sampler.hasAnyCustomSamples())
        audioEngine.setMpcPadPlaybackTrack(savedPlaybackTrack >= 0 ? savedPlaybackTrack : activeAudioTrackIndex);
    else
        audioEngine.setMpcPadPlaybackTrack(-1);

    syncHardwareLeds(true);
}

void MpcPadDeckComponent::savePadsToProjectState()
{
    if (projectState == nullptr)
        return;

    auto padsNode = projectState->getMpcPadsNode();
    if (!padsNode.isValid())
        return;

    padsNode.setProperty(Project::IDs::playbackTrack, audioEngine.getMpcPadPlaybackTrack(), nullptr);

    const auto& sampler = audioEngine.getMpcPadSampler();
    auto findOrCreatePadTree = [&padsNode](int padIndex) -> juce::ValueTree
    {
        for (int c = 0; c < padsNode.getNumChildren(); ++c)
        {
            auto child = padsNode.getChild(c);
            if (child.hasType(Project::IDs::PAD) && (int)child.getProperty(Project::IDs::index, -1) == padIndex)
                return child;
        }
        juce::ValueTree created(Project::IDs::PAD);
        created.setProperty(Project::IDs::index, padIndex, nullptr);
        padsNode.addChild(created, -1, nullptr);
        return created;
    };

    for (int i = 0; i < mmg::MpcPadSampler::numPads; ++i)
    {
        const auto cfg = sampler.getPadConfig(i);
        auto padTree = findOrCreatePadTree(i);
        padTree.setProperty(Project::IDs::index, i, nullptr);
        padTree.setProperty(Project::IDs::name, cfg.name, nullptr);
        padTree.setProperty(Project::IDs::midiNote, cfg.midiNote, nullptr);
        padTree.setProperty(Project::IDs::keyCode, cfg.keyCode, nullptr);
        padTree.setProperty(Project::IDs::sourceType, (int)cfg.sourceType, nullptr);
        padTree.setProperty(Project::IDs::samplePath, cfg.samplePath, nullptr);
        padTree.setProperty(Project::IDs::instrumentId, cfg.instrumentId, nullptr);
        padTree.setProperty(Project::IDs::rootNote, cfg.rootNote, nullptr);
        padTree.setProperty(Project::IDs::volume, cfg.volume, nullptr);
        padTree.setProperty(Project::IDs::pan, cfg.pan, nullptr);
        padTree.setProperty(Project::IDs::tune, cfg.tuneSemitones, nullptr);
        padTree.setProperty(Project::IDs::muteGroup, cfg.muteGroup, nullptr);
    }
}

//==============================================================================
void MpcPadDeckComponent::refreshMidiInputSelector()
{
    if (midiInputSelector.isPopupActive())
        return;

    const auto devices = audioEngine.getAvailableMidiInputDevices();
    juce::StringArray newIds;
    for (const auto& dev : devices)
        newIds.add(dev.identifier);

    const bool listChanged = (newIds != cachedMidiDeviceIds) || (midiInputSelector.getNumItems() == 0);
    if (!listChanged)
        return;

    cachedMidiDeviceIds = newIds;
    const auto selectedId = audioEngine.getSelectedMidiInputId();

    midiInputSelector.clear(juce::dontSendNotification);
    const juce::String allLabel = devices.isEmpty()
        ? "MIDI: All (No device)"
        : ("MIDI: All (" + juce::String(devices.size()) + ")");
    midiInputSelector.addItem(allLabel, 1);
    midiInputSelector.addItem("MIDI: Off", 2);

    if (!devices.isEmpty())
    {
        midiInputSelector.addSeparator();
        for (int i = 0; i < devices.size(); ++i)
            midiInputSelector.addItem(devices[i].name, 10 + i);
    }

    int targetComboId = 1;
    if (selectedId == "none")
    {
        targetComboId = 2;
    }
    else if (selectedId.isNotEmpty())
    {
        const int idx = cachedMidiDeviceIds.indexOf(selectedId);
        if (idx >= 0)
            targetComboId = 10 + idx;
    }
    midiInputSelector.setSelectedId(targetComboId, juce::dontSendNotification);
}

void MpcPadDeckComponent::syncInspectorFromSelectedPad()
{
    const auto cfg = audioEngine.getMpcPadSampler().getPadConfig(selectedPadIndex);
    updatingInspector = true;
    padVolumeSlider.setValue((double)cfg.volume * 100.0, juce::dontSendNotification);
    padPanSlider.setValue((double)cfg.pan * 100.0, juce::dontSendNotification);
    padTuneSlider.setValue((double)cfg.tuneSemitones, juce::dontSendNotification);
    updatingInspector = false;

    const bool hasCustom = audioEngine.getMpcPadSampler().hasCustomSample(selectedPadIndex);
    clearPadButton.setEnabled(hasCustom);
    updateToggleStyles();
}

void MpcPadDeckComponent::updateToggleStyles()
{
    auto stylePill = [](juce::TextButton& btn, bool active, juce::Colour accent)
    {
        btn.setToggleState(active, juce::dontSendNotification);
        btn.setColour(juce::TextButton::buttonColourId,
                      active ? accent.withAlpha(0.24f) : AppColours::mpcControlRaised);
        btn.setColour(juce::TextButton::buttonOnColourId,
                      active ? accent.withAlpha(0.30f) : AppColours::mpcControlRaised);
        btn.setColour(juce::TextButton::textColourOffId, AppColours::textSecondary);
        btn.setColour(juce::TextButton::textColourOnId, accent);
    };

    stylePill(qwertyToggle, qwertyEnabled, AppColours::mpcAccent);
    stylePill(fullLevelToggle, fullLevelEnabled, AppColours::mpcAmber);
    stylePill(stepRecToggle, stepRecordEnabled, AppColours::error);

    const bool learningKey = (keyLearnPadIndex == selectedPadIndex && keyLearnPadIndex >= 0);
    keyLearnButton.setButtonText(learningKey ? "Press Key..." : "Key Learn");
    keyLearnButton.setColour(juce::TextButton::buttonColourId,
                             learningKey ? AppColours::mpcAmber.withAlpha(0.32f) : AppColours::mpcControlRaised);
    keyLearnButton.setColour(juce::TextButton::textColourOffId,
                             learningKey ? AppColours::mpcAmber : AppColours::textPrimary);

    const bool learningMidi = (midiLearnPadIndex == selectedPadIndex && midiLearnPadIndex >= 0);
    midiLearnButton.setButtonText(learningMidi ? "Hit MIDI..." : "MIDI Learn");
    midiLearnButton.setColour(juce::TextButton::buttonColourId,
                              learningMidi ? AppColours::mpcAccent.withAlpha(0.32f) : AppColours::mpcControlRaised);
    midiLearnButton.setColour(juce::TextButton::textColourOffId,
                              learningMidi ? AppColours::mpcAccentStrong : AppColours::textPrimary);
}

void MpcPadDeckComponent::setStatusText(const juce::String& text)
{
    statusText = text;
    listeners.call(&Listener::mpcPadStatusMessage, text);
    repaint();
}

void MpcPadDeckComponent::syncHardwareLeds(bool forceFullRefresh)
{
    audioEngine.syncMpcHardwareLeds(selectedPadIndex, stepRecordEnabled, midiLearnPadIndex, forceFullRefresh);
}

bool MpcPadDeckComponent::isNumLockOff() const
{
#if JUCE_WINDOWS
    return (GetKeyState(VK_NUMLOCK) & 0x0001) == 0;
#else
    return false;
#endif
}

bool MpcPadDeckComponent::handleWindowsNumpadKeyEvent(unsigned int scanCode,
                                                      bool isExtended,
                                                      unsigned int virtualKey,
                                                      bool isKeyUp,
                                                      bool isAutoRepeat)
{
    if (!isShowing() || !qwertyEnabled || keyLearnPadIndex >= 0 || !isNumLockOff())
        return false;

    if (juce::Component::getCurrentlyModalComponent() != nullptr)
        return false;

#if JUCE_WINDOWS
    if (!juce::Process::isForegroundProcess() || isTextEditorFocused())
        return false;

    // Ensure the active Win32 window and keyboard focus actually belong to our top-level
    // JUCE window so native File Open dialogs, pop-out FX/Mixer windows, and popup menus
    // are NEVER hijacked by the thread-local numpad hook.
    auto* topLevel = getTopLevelComponent();
    if (topLevel == nullptr)
        return false;

    HWND topHwnd = static_cast<HWND>(topLevel->getWindowHandle());
    if (topHwnd == nullptr || GetActiveWindow() != topHwnd)
        return false;

    if (HWND focusedHwnd = GetFocus(); focusedHwnd != nullptr && focusedHwnd != topHwnd && !IsChild(topHwnd, focusedHwnd))
        return false;

    // Never hijack Ctrl/Alt/Win chords
    if ((GetKeyState(VK_CONTROL) & 0x8000) != 0
        || (GetKeyState(VK_MENU) & 0x8000) != 0
        || (GetKeyState(VK_LWIN) & 0x8000) != 0
        || (GetKeyState(VK_RWIN) & 0x8000) != 0)
    {
        return false;
    }
#endif

    const int padIdx = mmg::MpcPadSampler::findPadIndexForNumpadScanCode(scanCode, isExtended, virtualKey);
    if (padIdx < 0)
        return false;

    // Allow key-up through cleanly so Windows key tracking never gets stuck
    if (isKeyUp)
        return false;

    // Swallow OS auto-repeat silently to prevent machine-gun pad retriggers
    if (isAutoRepeat)
        return true;

    const float vel = fullLevelEnabled ? (115.0f / 127.0f) : (98.0f / 127.0f);
    triggerPadFromUI(padIdx, vel);
    return true;
}

#if JUCE_WINDOWS
static LRESULT CALLBACK mpcNumpadKeyboardHookProc(int nCode, WPARAM wParam, LPARAM lParam)
{
    if (nCode == HC_ACTION && gActiveMpcPadDeckForHook != nullptr)
    {
        const auto flags = static_cast<uintptr_t>(lParam);
        const bool isKeyUp = (flags & (uintptr_t(1) << 31)) != 0;
        const bool isAutoRepeat = (flags & (uintptr_t(1) << 30)) != 0;
        const bool isExtended = (flags & (uintptr_t(1) << 24)) != 0;
        const unsigned int scanCode = static_cast<unsigned int>((flags >> 16) & 0xFFu);
        const unsigned int vk = static_cast<unsigned int>(wParam & 0xFFFFu);

        if (gActiveMpcPadDeckForHook->handleWindowsNumpadKeyEvent(scanCode, isExtended, vk, isKeyUp, isAutoRepeat))
            return 1;
    }
    return CallNextHookEx(gMpcNumpadKeyboardHook, nCode, wParam, lParam);
}
#endif

void MpcPadDeckComponent::installNumpadKeyboardHook()
{
#if JUCE_WINDOWS
    if (winKeyboardHookHandle != nullptr)
        return;

    gActiveMpcPadDeckForHook = this;
    HHOOK hook = SetWindowsHookExW(WH_KEYBOARD, &mpcNumpadKeyboardHookProc, nullptr, GetCurrentThreadId());
    gMpcNumpadKeyboardHook = hook;
    winKeyboardHookHandle = (void*)hook;
#endif
}

void MpcPadDeckComponent::removeNumpadKeyboardHook()
{
#if JUCE_WINDOWS
    if (winKeyboardHookHandle != nullptr)
    {
        UnhookWindowsHookEx((HHOOK)winKeyboardHookHandle);
        if (gMpcNumpadKeyboardHook == (HHOOK)winKeyboardHookHandle)
            gMpcNumpadKeyboardHook = nullptr;
        winKeyboardHookHandle = nullptr;
    }
    if (gActiveMpcPadDeckForHook == this)
        gActiveMpcPadDeckForHook = nullptr;
#endif
}

//==============================================================================
void MpcPadDeckComponent::beginKeyLearn(int padIndex)
{
    cancelMidiLearn();
    selectPad(padIndex);
    keyLearnPadIndex = padIndex;
    grabKeyboardFocus();
    updateToggleStyles();
    setStatusText("Key Learn " + formatPadCode(padIndex) + ": press any key (Esc cancels)");
    repaint();
}

void MpcPadDeckComponent::cancelKeyLearn()
{
    if (keyLearnPadIndex < 0)
        return;
    keyLearnPadIndex = -1;
    updateToggleStyles();
    setStatusText("Key Learn cancelled");
    repaint();
}

void MpcPadDeckComponent::beginMidiLearn(int padIndex)
{
    cancelKeyLearn();
    selectPad(padIndex);
    midiLearnPadIndex = padIndex;
    audioEngine.setMidiLearnActive(true);
    updateToggleStyles();
    syncHardwareLeds();
    setStatusText("MIDI Learn " + formatPadCode(padIndex, activeBankIndex) + ": hit a hardware MIDI pad/key (Esc cancels)");
    repaint();
}

void MpcPadDeckComponent::cancelMidiLearn()
{
    if (midiLearnPadIndex < 0)
        return;
    midiLearnPadIndex = -1;
    audioEngine.setMidiLearnActive(false);
    updateToggleStyles();
    syncHardwareLeds();
    setStatusText("MIDI Learn cancelled");
    repaint();
}

//==============================================================================
void MpcPadDeckComponent::selectPad(int padIndex)
{
    const int clamped = juce::jlimit(0, mmg::MpcPadSampler::numPads - 1, padIndex);
    if (selectedPadIndex == clamped)
        return;

    selectedPadIndex = clamped;
    syncInspectorFromSelectedPad();
    syncHardwareLeds();
    repaint();
}

void MpcPadDeckComponent::triggerPadFromUI(int padIndex, float velocity)
{
    if (padIndex < 0 || padIndex >= mmg::MpcPadSampler::numPads)
        return;

    const int sourcePad = sixteenLevelEnabled ? sixteenLevelPadIndex : padIndex;
    const float effectiveVel = sixteenLevelEnabled
        ? mmg::AkaiMpcController::computeSixteenLevelVelocity(padIndex)
        : juce::jlimit(0.1f, 1.0f, velocity);

    if (!sixteenLevelEnabled)
        selectPad(padIndex);
    padFlash[(size_t)padIndex] = juce::jlimit(0.45f, 1.0f, effectiveVel);
    uiTriggeredLedFlash[(size_t)padIndex] = true;

    audioEngine.triggerMpcPad(padIndex, effectiveVel, activeAudioTrackIndex);

    if (stepRecordEnabled)
    {
        const auto cfg = audioEngine.getMpcPadSampler().getPadConfig(sourcePad);
        const int bankOffset = mmg::AkaiMpcController::bankIndexToTransposeSemitones(activeBankIndex);
        const int recordedNote = audioEngine.getMpcPadSampler().hasCustomSample(sourcePad)
            ? cfg.midiNote
            : juce::jlimit(0, 127, cfg.midiNote + bankOffset);
        const int midiVel = juce::jlimit(1, 127, (int)std::round(effectiveVel * 127.0f));
        listeners.call(&Listener::mpcPadNoteRecorded, recordedNote, midiVel);
    }

    repaint();
}

//==============================================================================
bool MpcPadDeckComponent::handleKeyPress(const juce::KeyPress& key)
{
    if (!isShowing())
        return false;

    if (keyLearnPadIndex >= 0)
    {
        if (key.isKeyCode(juce::KeyPress::escapeKey))
        {
            cancelKeyLearn();
            return true;
        }
        if (key.getModifiers().isCommandDown() || key.getModifiers().isAltDown()
            || isReservedGlobalNavigationKey(key))
        {
            return false;
        }

        const int code = key.getKeyCode();
        if (code > 0)
        {
            const int targetPad = keyLearnPadIndex;
            audioEngine.getMpcPadSampler().setPadKeyCode(targetPad, code);
            keyLearnPadIndex = -1;
            savePadsToProjectState();
            updateToggleStyles();
            setStatusText("Mapped " + formatPadCode(targetPad) + " -> ["
                          + formatKeyBadge(code) + "]");
            repaint();
            return true;
        }
        return true;
    }

    if (midiLearnPadIndex >= 0 && key.isKeyCode(juce::KeyPress::escapeKey))
    {
        cancelMidiLearn();
        return true;
    }

    if (!qwertyEnabled || key.getModifiers().isCommandDown() || key.getModifiers().isAltDown())
        return false;

    if (isReservedGlobalNavigationKey(key))
        return false;

    const int padIdx = audioEngine.getMpcPadSampler().findPadIndexForKeyCode(key.getKeyCode());
    if (padIdx < 0)
        return false;

    const float vel = fullLevelEnabled ? (115.0f / 127.0f) : (98.0f / 127.0f);
    triggerPadFromUI(padIdx, vel);
    return true;
}

bool MpcPadDeckComponent::keyPressed(const juce::KeyPress& key)
{
    return handleKeyPress(key);
}

//==============================================================================
void MpcPadDeckComponent::hardwareMidiNoteReceived(int noteNumber, float velocity, bool isNoteOn)
{
    if (!isNoteOn)
        return;

    if (midiLearnPadIndex >= 0)
    {
        if (!isShowing())
        {
            cancelMidiLearn();
            return;
        }
        const int targetPad = midiLearnPadIndex;
        audioEngine.getMpcPadSampler().setPadMidiNote(targetPad, noteNumber);
        midiLearnPadIndex = -1;
        audioEngine.setMidiLearnActive(false);
        savePadsToProjectState();
        syncInspectorFromSelectedPad();

        // Audition & flash the newly learned pad
        padFlash[(size_t)targetPad] = 1.0f;
        uiTriggeredLedFlash[(size_t)targetPad] = true;
        syncHardwareLeds();
        audioEngine.triggerMpcPad(targetPad, juce::jlimit(0.25f, 1.0f, velocity), activeAudioTrackIndex);
        setStatusText("MIDI Learned " + formatPadCode(targetPad, activeBankIndex) + " -> " + formatMidiNoteShort(noteNumber));
        repaint();
        return;
    }

    const int padIdx = audioEngine.getMpcPadSampler().findPadIndexForMidiNote(noteNumber);
    if (padIdx >= 0)
    {
        padFlash[(size_t)padIdx] = juce::jlimit(0.45f, 1.0f, velocity);
        repaint();
    }

    if (stepRecordEnabled)
    {
        const int midiVel = juce::jlimit(1, 127, (int)std::round(juce::jlimit(0.1f, 1.0f, velocity) * 127.0f));
        listeners.call(&Listener::mpcPadNoteRecorded, noteNumber, midiVel);
    }
}

void MpcPadDeckComponent::mpcHardwarePadTriggered(int padIndex,
                                                  int resolvedMidiNote,
                                                  float velocity,
                                                  bool isNoteOn)
{
    if (padIndex < 0 || padIndex >= mmg::MpcPadSampler::numPads)
        return;

    if (!isNoteOn)
        return;

    if (!sixteenLevelEnabled)
        selectPad(padIndex);
    padFlash[(size_t)padIndex] = juce::jlimit(0.45f, 1.0f, velocity);
    uiTriggeredLedFlash[(size_t)padIndex] = false;

    if (stepRecordEnabled)
    {
        const int midiVel = juce::jlimit(1, 127, (int)std::round(juce::jlimit(0.05f, 1.0f, velocity) * 127.0f));
        listeners.call(&Listener::mpcPadNoteRecorded, resolvedMidiNote, midiVel);
    }

    repaint(padGridBounds);
}

void MpcPadDeckComponent::mpcHardwareActionReceived(mmg::MpcHardwareAction action,
                                                    int value,
                                                    bool isPressed)
{
    using Action = mmg::MpcHardwareAction;

    if (action == Action::Shift || action == Action::NoteRepeat)
    {
        syncHardwareLeds();
        return;
    }

    if (!isPressed)
        return;

    switch (action)
    {
        case Action::FullLevel:
        {
            fullLevelEnabled = !fullLevelEnabled;
            audioEngine.setMpcFullLevelEnabled(fullLevelEnabled);
            updateToggleStyles();
            syncHardwareLeds();
            setStatusText(fullLevelEnabled ? "MPC Full Level: ON (127)" : "MPC Full Level: OFF (Velocity sensitive)");
            break;
        }
        case Action::SixteenLevel:
        {
            sixteenLevelEnabled = !sixteenLevelEnabled;
            if (sixteenLevelEnabled)
                sixteenLevelPadIndex = selectedPadIndex;
            audioEngine.setMpcSixteenLevelState(sixteenLevelEnabled, sixteenLevelPadIndex);
            syncHardwareLeds();
            if (sixteenLevelEnabled)
            {
                const auto lockedCfg = audioEngine.getMpcPadSampler().getPadConfig(sixteenLevelPadIndex);
                setStatusText("MPC 16 Level ON: " + formatPadCode(sixteenLevelPadIndex, activeBankIndex)
                              + " (" + lockedCfg.name + ") velocity ramp across 16 pads");
            }
            else
            {
                setStatusText("MPC 16 Level OFF: normal 16-pad kit mode");
            }
            repaint();
            break;
        }
        case Action::BankA:
        case Action::BankB:
        case Action::BankC:
        case Action::BankD:
        {
            activeBankIndex = (action == Action::BankA) ? 0
                            : (action == Action::BankB) ? 1
                            : (action == Action::BankC) ? 2 : 3;
            audioEngine.setMpcPadBank(activeBankIndex);
            syncHardwareLeds();
            const int st = mmg::AkaiMpcController::bankIndexToTransposeSemitones(activeBankIndex);
            const juce::String stText = (st == 0) ? "0 st" : ((st > 0 ? "+" : "") + juce::String(st) + " st");
            setStatusText("MPC " + formatBankLabel(activeBankIndex) + " (" + stText + ")");
            repaint();
            break;
        }
        case Action::ProgramSelect:
        {
            if (audioEngine.isMpcShiftHeld())
            {
                browseAndLoadXpmKit();
            }
            else
            {
                activeBankIndex = (activeBankIndex + 1) % 4;
                audioEngine.setMpcPadBank(activeBankIndex);
                syncHardwareLeds();
                const int st = mmg::AkaiMpcController::bankIndexToTransposeSemitones(activeBankIndex);
                const juce::String stText = (st == 0) ? "0 st" : ((st > 0 ? "+" : "") + juce::String(st) + " st");
                setStatusText("MPC " + formatBankLabel(activeBankIndex) + " (" + stText + ")");
                repaint();
            }
            break;
        }
        case Action::Record:
        case Action::Overdub:
        {
            stepRecordEnabled = !stepRecordEnabled;
            audioEngine.setRecordingArmed(stepRecordEnabled);
            updateToggleStyles();
            syncHardwareLeds();
            setStatusText(stepRecordEnabled ? "MPC Rec ON: pad hits stamp into active track" : "MPC Rec OFF");
            break;
        }
        case Action::Erase:
        {
            if (audioEngine.isMpcShiftHeld())
            {
                audioEngine.stopAllLiveNotes();
                setStatusText("MPC Shift+Erase: All Notes Off");
            }
            else
            {
                auto& sampler = audioEngine.getMpcPadSampler();
                sampler.clearPadToTrackNote(selectedPadIndex);
                if (!sampler.hasAnyCustomSamples())
                    audioEngine.setMpcPadPlaybackTrack(-1);
                savePadsToProjectState();
                syncInspectorFromSelectedPad();
                syncHardwareLeds();
                setStatusText("MPC Erase: Reset " + formatPadCode(selectedPadIndex, activeBankIndex) + " to track note");
                repaint();
            }
            break;
        }
        case Action::Browse:
        {
            if (audioEngine.isMpcShiftHeld())
                browseAndLoadXpmKit();
            break;
        }
        case Action::Locate:
            setStatusText("MPC Locate: Playhead reset to 0.00s");
            break;
        case Action::Play:
            setStatusText("MPC Play / Pause");
            break;
        case Action::PlayStart:
            setStatusText("MPC Play From Start");
            break;
        case Action::Stop:
            setStatusText("MPC Stop");
            break;
        case Action::UnmappedButton:
            setStatusText("MPC Control Button #" + juce::String(value) + " (hardware control)");
            break;
        default:
            break;
    }
}

void MpcPadDeckComponent::mpcHardwareConnectionChanged(bool connected, const juce::String& deviceName)
{
    if (connected)
    {
        syncHardwareLeds(true);
        setStatusText("Akai MPC Connected: " + deviceName + " (LEDs active)");
    }
    else
    {
        setStatusText("Akai MPC LED output disconnected");
    }
    repaint();
}

void MpcPadDeckComponent::timerCallback()
{
    bool needsRepaint = false;
    for (int i = 0; i < mmg::MpcPadSampler::numPads; ++i)
    {
        float& f = padFlash[(size_t)i];
        if (f > 0.01f)
        {
            f *= 0.80f;
            if (f < 0.15f && uiTriggeredLedFlash[(size_t)i])
            {
                uiTriggeredLedFlash[(size_t)i] = false;
                audioEngine.flashMpcHardwarePad(i, 0.0f, false);
            }
            if (f < 0.02f)
                f = 0.0f;
            needsRepaint = true;
        }
    }

    const bool nowNumLockOff = isNumLockOff();
    if (nowNumLockOff != cachedNumLockOff)
    {
        cachedNumLockOff = nowNumLockOff;
        if (isShowing() && qwertyEnabled)
        {
            setStatusText(cachedNumLockOff
                ? "NumLock OFF: Ten-Key Numpad 16-Pad Mode ACTIVE (QWERTY keys still active)"
                : "NumLock ON: Ten-Key Numpad restored to numeric input");
        }
        repaint();
    }

    if (++midiRefreshTickCounter >= 45) // ~1.5s hot-plug MIDI device poll
    {
        midiRefreshTickCounter = 0;
        audioEngine.refreshMidiInputDevices();
        if (isShowing())
            refreshMidiInputSelector();
    }

    if (needsRepaint)
        repaint(padGridBounds);
}

//==============================================================================
int MpcPadDeckComponent::getPadIndexAt(juce::Point<int> point) const
{
    for (int i = 0; i < mmg::MpcPadSampler::numPads; ++i)
    {
        if (padBounds[(size_t)i].contains(point))
            return i;
    }
    return -1;
}

void MpcPadDeckComponent::mouseDown(const juce::MouseEvent& event)
{
    grabKeyboardFocus();
    const int padIdx = getPadIndexAt(event.getPosition());
    if (padIdx < 0)
        return;

    if (event.mods.isRightButtonDown())
    {
        selectPad(padIdx);
        showPadContextMenu(padIdx, event.getScreenPosition());
        return;
    }

    if (event.mods.isLeftButtonDown())
    {
        float vel = 115.0f / 127.0f;
        if (!fullLevelEnabled)
        {
            const auto r = padBounds[(size_t)padIdx];
            const float relY = (r.getHeight() > 0)
                ? juce::jlimit(0.0f, 1.0f, (float)(event.y - r.getY()) / (float)r.getHeight())
                : 0.5f;
            // Higher on pad = harder hit (authentic drum-pad feel)
            vel = juce::jmap(1.0f - relY, 0.35f, 1.0f);
        }
        triggerPadFromUI(padIdx, vel);
    }
}

void MpcPadDeckComponent::mouseMove(const juce::MouseEvent& event)
{
    const int nextHover = getPadIndexAt(event.getPosition());
    if (nextHover != hoveredPadIndex)
    {
        hoveredPadIndex = nextHover;
        repaint(padGridBounds);
    }
}

void MpcPadDeckComponent::mouseExit(const juce::MouseEvent&)
{
    if (hoveredPadIndex >= 0)
    {
        hoveredPadIndex = -1;
        repaint(padGridBounds);
    }
}

//==============================================================================
void MpcPadDeckComponent::showPadContextMenu(int padIndex, juce::Point<int> screenPos)
{
    juce::PopupMenu menu;
    const auto cfg = audioEngine.getMpcPadSampler().getPadConfig(padIndex);

    menu.addSectionHeader(formatPadCode(padIndex) + " · " + cfg.name + " (" + formatMidiNoteShort(cfg.midiNote) + ")");
    menu.addItem(1, "Load Audio Sample (.wav/.aif/.flac)...");
    menu.addItem(2, "Load MPC Kit (.xpm)...");

    // Instrument assignment submenu (expansions + library items)
    juce::PopupMenu instMenu;
    std::vector<std::pair<juce::String, juce::String>> menuIdToInst; // (id, displayName)
    int nextInstItemId = 1000;

    for (const auto& [category, instList] : availableInstruments)
    {
        if (instList.empty())
            continue;

        juce::PopupMenu catMenu;
        for (const auto* def : instList)
        {
            if (def == nullptr)
                continue;
            const int itemId = nextInstItemId++;
            menuIdToInst.emplace_back(def->id, def->name);
            catMenu.addItem(itemId, def->name + " (" + def->expansionName + ")");
        }
        instMenu.addSubMenu(category.substring(0, 1).toUpperCase() + category.substring(1), catMenu);
    }

    if (!additionalInstrumentMenuItems.empty())
    {
        std::map<juce::String, std::vector<const UI::InstrumentMenuItem*>> byLibCategory;
        for (const auto& item : additionalInstrumentMenuItems)
        {
            if (item.id.isEmpty() || item.id == "default_sine")
                continue;
            const auto cat = item.category.isNotEmpty() ? item.category : juce::String("Other");
            byLibCategory[cat].push_back(&item);
        }

        if (!byLibCategory.empty())
        {
            juce::PopupMenu libRootMenu;
            for (const auto& [catName, items] : byLibCategory)
            {
                juce::PopupMenu catSub;
                const int maxPerCat = 40;
                int shown = 0;
                for (const auto* item : items)
                {
                    if (shown >= maxPerCat)
                        break;
                    const int itemId = nextInstItemId++;
                    const auto label = item->name.isNotEmpty() ? item->name : item->id;
                    menuIdToInst.emplace_back(item->id, label);
                    catSub.addItem(itemId, item->collection.isNotEmpty()
                                       ? (label + " (" + item->collection + ")")
                                       : label);
                    ++shown;
                }
                if (catSub.getNumItems() > 0)
                    libRootMenu.addSubMenu(catName.substring(0, 1).toUpperCase() + catName.substring(1), catSub);
            }
            if (libRootMenu.getNumItems() > 0)
                instMenu.addSubMenu("Library Samples & Instruments", libRootMenu);
        }
    }

    if (instMenu.getNumItems() > 0)
        menu.addSubMenu("Assign Instrument to Pad", instMenu);

    menu.addSeparator();
    menu.addItem(10, "Key Learn (Map Computer Key)...");
    menu.addItem(11, "MIDI Learn (Map Hardware Note)...");

    // Quick MIDI Note adjustment submenu
    juce::PopupMenu noteMenu;
    noteMenu.addItem(20, "Octave Down (-12)");
    noteMenu.addItem(21, "Semitone Down (-1)");
    noteMenu.addItem(22, "Semitone Up (+1)");
    noteMenu.addItem(23, "Octave Up (+12)");
    noteMenu.addSeparator();
    for (int n = 36; n <= 51; ++n)
    {
        const bool isCurrent = (cfg.midiNote == n);
        noteMenu.addItem(100 + n, formatMidiNoteShort(n), true, isCurrent);
    }
    menu.addSubMenu("Set MIDI Note (" + formatMidiNoteShort(cfg.midiNote) + ")", noteMenu);

    menu.addSeparator();
    menu.addItem(30, "Reset Pad to Track Note", audioEngine.getMpcPadSampler().hasCustomSample(padIndex));
    menu.addItem(31, "Reset All 16 Pads to Defaults");

    juce::Component::SafePointer<MpcPadDeckComponent> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea({ screenPos.x, screenPos.y, 1, 1 }),
                       [safeThis, padIndex, menuIdToInst](int chosen)
                       {
                           if (safeThis == nullptr || chosen <= 0)
                               return;

                           auto& sampler = safeThis->audioEngine.getMpcPadSampler();
                           const auto currentCfg = sampler.getPadConfig(padIndex);

                           if (chosen == 1)
                               safeThis->browseAndLoadSampleForPad(padIndex);
                           else if (chosen == 2)
                               safeThis->browseAndLoadXpmKit();
                           else if (chosen == 10)
                               safeThis->beginKeyLearn(padIndex);
                           else if (chosen == 11)
                               safeThis->beginMidiLearn(padIndex);
                           else if (chosen == 20)
                           {
                               sampler.setPadMidiNote(padIndex, currentCfg.midiNote - 12);
                               safeThis->savePadsToProjectState();
                               safeThis->syncInspectorFromSelectedPad();
                               safeThis->repaint();
                           }
                           else if (chosen == 21)
                           {
                               sampler.setPadMidiNote(padIndex, currentCfg.midiNote - 1);
                               safeThis->savePadsToProjectState();
                               safeThis->syncInspectorFromSelectedPad();
                               safeThis->repaint();
                           }
                           else if (chosen == 22)
                           {
                               sampler.setPadMidiNote(padIndex, currentCfg.midiNote + 1);
                               safeThis->savePadsToProjectState();
                               safeThis->syncInspectorFromSelectedPad();
                               safeThis->repaint();
                           }
                           else if (chosen == 23)
                           {
                               sampler.setPadMidiNote(padIndex, currentCfg.midiNote + 12);
                               safeThis->savePadsToProjectState();
                               safeThis->syncInspectorFromSelectedPad();
                               safeThis->repaint();
                           }
                           else if (chosen >= 100 && chosen <= 227)
                           {
                               sampler.setPadMidiNote(padIndex, chosen - 100);
                               safeThis->savePadsToProjectState();
                               safeThis->syncInspectorFromSelectedPad();
                               safeThis->repaint();
                           }
                           else if (chosen == 30)
                           {
                               sampler.clearPadToTrackNote(padIndex);
                               if (!sampler.hasAnyCustomSamples())
                                   safeThis->audioEngine.setMpcPadPlaybackTrack(-1);
                               safeThis->savePadsToProjectState();
                               safeThis->syncInspectorFromSelectedPad();
                               safeThis->syncHardwareLeds();
                               safeThis->setStatusText("Reset " + formatPadCode(padIndex, safeThis->activeBankIndex) + " to track note");
                               safeThis->repaint();
                           }
                           else if (chosen == 31)
                           {
                               sampler.resetAllPadsToDefaults();
                               safeThis->audioEngine.setMpcPadPlaybackTrack(-1);
                               safeThis->savePadsToProjectState();
                               safeThis->syncInspectorFromSelectedPad();
                               safeThis->syncHardwareLeds(true);
                               safeThis->setStatusText("Reset all 16 pads to Bank A defaults");
                               safeThis->repaint();
                           }
                           else if (chosen >= 1000)
                           {
                               const size_t idx = (size_t)(chosen - 1000);
                               if (idx < menuIdToInst.size())
                               {
                                   safeThis->loadCatalogInstrumentForPad(padIndex,
                                                                         menuIdToInst[idx].first,
                                                                         menuIdToInst[idx].second);
                               }
                           }
                       });
}

//==============================================================================
void MpcPadDeckComponent::browseAndLoadSampleForPad(int padIndex)
{
    activeFileChooser = std::make_unique<juce::FileChooser>(
        "Select Audio Sample for Pad " + formatPadCode(padIndex),
        juce::File::getSpecialLocation(juce::File::userHomeDirectory),
        "*.wav;*.aif;*.aiff;*.flac;*.ogg;*.mp3");

    juce::Component::SafePointer<MpcPadDeckComponent> safeThis(this);
    activeFileChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                   [safeThis, padIndex](const juce::FileChooser& chooser)
                                   {
                                       if (safeThis == nullptr)
                                           return;
                                       auto file = chooser.getResult();
                                       if (file.existsAsFile())
                                           safeThis->loadSampleFileForPad(padIndex, file);
                                   });
}

void MpcPadDeckComponent::browseAndLoadXpmKit()
{
    activeFileChooser = std::make_unique<juce::FileChooser>(
        "Load Akai MPC Program (.xpm)",
        juce::File::getSpecialLocation(juce::File::userHomeDirectory),
        "*.xpm");

    juce::Component::SafePointer<MpcPadDeckComponent> safeThis(this);
    activeFileChooser->launchAsync(juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
                                   [safeThis](const juce::FileChooser& chooser)
                                   {
                                       if (safeThis == nullptr)
                                           return;
                                       auto file = chooser.getResult();
                                       if (file.existsAsFile())
                                           safeThis->loadXpmKitFile(file);
                                   });
}

void MpcPadDeckComponent::loadSampleFileForPad(int padIndex, const juce::File& file)
{
    if (audioEngine.loadMpcPadSample(padIndex, file))
    {
        audioEngine.setMpcPadPlaybackTrack(activeAudioTrackIndex);
        savePadsToProjectState();
        selectPad(padIndex);
        syncInspectorFromSelectedPad();
        syncHardwareLeds();
        padFlash[(size_t)padIndex] = 1.0f;
        uiTriggeredLedFlash[(size_t)padIndex] = true;
        audioEngine.triggerMpcPad(padIndex, 0.9f, activeAudioTrackIndex);
        setStatusText("Loaded " + file.getFileName() + " -> " + formatPadCode(padIndex, activeBankIndex));
    }
    else
    {
        setStatusText("Failed to decode sample: " + file.getFileName());
    }
    repaint();
}

void MpcPadDeckComponent::loadCatalogInstrumentForPad(int padIndex,
                                                      const juce::String& instrumentId,
                                                      const juce::String& displayName)
{
    // Library items may encode direct audio files as "sample:<fullPath>"
    if (instrumentId.startsWith("sample:"))
    {
        juce::File f(instrumentId.substring(7));
        if (f.existsAsFile())
        {
            if (audioEngine.loadMpcPadSample(padIndex, f, displayName))
            {
                audioEngine.setMpcPadPlaybackTrack(activeAudioTrackIndex);
                savePadsToProjectState();
                selectPad(padIndex);
                syncInspectorFromSelectedPad();
                syncHardwareLeds();
                padFlash[(size_t)padIndex] = 1.0f;
                uiTriggeredLedFlash[(size_t)padIndex] = true;
                audioEngine.triggerMpcPad(padIndex, 0.9f, activeAudioTrackIndex);
                setStatusText("Assigned " + displayName + " -> " + formatPadCode(padIndex, activeBankIndex));
                repaint();
                return;
            }
        }
    }

    if (audioEngine.loadMpcPadInstrument(padIndex, instrumentId))
    {
        audioEngine.setMpcPadPlaybackTrack(activeAudioTrackIndex);
        savePadsToProjectState();
        selectPad(padIndex);
        syncInspectorFromSelectedPad();
        syncHardwareLeds();
        padFlash[(size_t)padIndex] = 1.0f;
        uiTriggeredLedFlash[(size_t)padIndex] = true;
        audioEngine.triggerMpcPad(padIndex, 0.9f, activeAudioTrackIndex);
        setStatusText("Assigned " + displayName + " -> " + formatPadCode(padIndex, activeBankIndex));
    }
    else
    {
        setStatusText("Could not load instrument sample for " + displayName);
    }
    repaint();
}

void MpcPadDeckComponent::loadXpmKitFile(const juce::File& xpmFile)
{
    const auto res = audioEngine.loadMpcPadXpmKit(xpmFile);
    if (res.success)
    {
        audioEngine.setMpcPadPlaybackTrack(activeAudioTrackIndex);
        savePadsToProjectState();
        syncInspectorFromSelectedPad();
        syncHardwareLeds(true);
        for (int i = 0; i < mmg::MpcPadSampler::numPads; ++i)
        {
            if (audioEngine.getMpcPadSampler().hasCustomSample(i))
                padFlash[(size_t)i] = 0.75f;
        }
        juce::String msg = "Loaded XPM: " + res.programName + " (" + juce::String(res.padsLoaded) + " pads)";
        if (res.missingSamples > 0)
            msg += " · " + juce::String(res.missingSamples) + " missing";
        setStatusText(msg);
    }
    else
    {
        setStatusText("XPM load failed: " + res.errorMessage);
    }
    repaint();
}

//==============================================================================
// FileDragAndDropTarget
bool MpcPadDeckComponent::isInterestedInFileDrag(const juce::StringArray& files)
{
    for (const auto& f : files)
    {
        if (isSupportedAudioPath(f) || isXpmPath(f))
            return true;
    }
    return false;
}

void MpcPadDeckComponent::fileDragEnter(const juce::StringArray& files, int x, int y)
{
    isFileDragOver = true;
    fileDragIsXpm = false;
    for (const auto& f : files)
    {
        if (isXpmPath(f))
        {
            fileDragIsXpm = true;
            break;
        }
    }
    fileDragHoverPad = getPadIndexAt({ x, y });
    repaint();
}

void MpcPadDeckComponent::fileDragMove(const juce::StringArray&, int x, int y)
{
    const int nextPad = getPadIndexAt({ x, y });
    if (nextPad != fileDragHoverPad)
    {
        fileDragHoverPad = nextPad;
        repaint(padGridBounds);
    }
}

void MpcPadDeckComponent::fileDragExit(const juce::StringArray&)
{
    isFileDragOver = false;
    fileDragIsXpm = false;
    fileDragHoverPad = -1;
    repaint();
}

void MpcPadDeckComponent::filesDropped(const juce::StringArray& files, int x, int y)
{
    isFileDragOver = false;
    fileDragIsXpm = false;
    fileDragHoverPad = -1;

    int targetPad = getPadIndexAt({ x, y });
    if (targetPad < 0)
        targetPad = selectedPadIndex;

    for (const auto& path : files)
    {
        juce::File f(path);
        if (!f.existsAsFile())
            continue;

        if (isXpmPath(path))
        {
            loadXpmKitFile(f);
            return;
        }
        if (isSupportedAudioPath(path))
        {
            loadSampleFileForPad(targetPad, f);
            // If user dropped multiple WAVs at once, populate consecutive pads cleanly!
            targetPad = (targetPad + 1) % mmg::MpcPadSampler::numPads;
        }
    }
    repaint();
}

//==============================================================================
void MpcPadDeckComponent::resized()
{
    auto area = getLocalBounds().reduced(8, 6);

    // Header row (title painted left, Load .XPM button right)
    auto headerRow = area.removeFromTop(24);
    loadXpmButton.setBounds(headerRow.removeFromRight(76).reduced(0, 1));
    area.removeFromTop(5);

    // Routing row (MIDI In selector + Keys / Full / Rec pills)
    auto routeRow = area.removeFromTop(24);
    stepRecToggle.setBounds(routeRow.removeFromRight(36).reduced(1, 1));
    fullLevelToggle.setBounds(routeRow.removeFromRight(38).reduced(1, 1));
    qwertyToggle.setBounds(routeRow.removeFromRight(42).reduced(1, 1));
    routeRow.removeFromRight(4);
    midiInputSelector.setBounds(routeRow.reduced(0, 1));
    area.removeFromTop(6);

    // Bottom selected-pad inspector (fixed height with comfortable breathing room)
    const int inspectorH = 122;
    inspectorBounds = area.removeFromBottom(inspectorH);
    area.removeFromBottom(6);

    // Remaining area -> 4x4 Akai MPC Pad Grid
    padGridBounds = area;
    const int gap = 5;
    const int cellW = juce::jmax(32, (padGridBounds.getWidth() - gap * 3) / 4);
    const int cellH = juce::jmax(32, (padGridBounds.getHeight() - gap * 3) / 4);
    const int totalGridW = cellW * 4 + gap * 3;
    const int totalGridH = cellH * 4 + gap * 3;
    const int startX = padGridBounds.getX() + (padGridBounds.getWidth() - totalGridW) / 2;
    const int startY = padGridBounds.getY() + (padGridBounds.getHeight() - totalGridH) / 2;

    // Authentic Akai MPC Bank A layout: Pad 1 (index 0) at bottom-left -> Pad 16 (index 15) at top-right
    for (int i = 0; i < mmg::MpcPadSampler::numPads; ++i)
    {
        const int col = i % 4;
        const int rowFromTop = 3 - (i / 4);
        padBounds[(size_t)i] = juce::Rectangle<int>(
            startX + col * (cellW + gap),
            startY + rowFromTop * (cellH + gap),
            cellW,
            cellH
        );
    }

    // Inspector internal layout
    auto insp = inspectorBounds.reduced(6, 5);
    insp.removeFromTop(18); // Selected pad title line (painted in paint())
    insp.removeFromTop(4);

    auto actionRow = insp.removeFromTop(22);
    const int btnW = (actionRow.getWidth() - 9) / 4;
    loadSampleButton.setBounds(actionRow.removeFromLeft(btnW));
    actionRow.removeFromLeft(3);
    keyLearnButton.setBounds(actionRow.removeFromLeft(btnW));
    actionRow.removeFromLeft(3);
    midiLearnButton.setBounds(actionRow.removeFromLeft(btnW));
    actionRow.removeFromLeft(3);
    clearPadButton.setBounds(actionRow);

    insp.removeFromTop(5);

    // Compact 3-row or 2-row sliders: Vol + Pan on row 1, Tune on row 2
    auto sliderRow1 = insp.removeFromTop(18);
    const int halfW = (sliderRow1.getWidth() - 6) / 2;
    auto volArea = sliderRow1.removeFromLeft(halfW);
    sliderRow1.removeFromLeft(6);
    auto panArea = sliderRow1;
    padVolumeSlider.setBounds(volArea.withTrimmedLeft(24));
    padPanSlider.setBounds(panArea.withTrimmedLeft(24));

    insp.removeFromTop(4);
    auto sliderRow2 = insp.removeFromTop(18);
    padTuneSlider.setBounds(sliderRow2.withTrimmedLeft(32));
}

//==============================================================================
void MpcPadDeckComponent::paint(juce::Graphics& g)
{
    // Recessed hardware deck background
    g.fillAll(AppColours::surfaceSunken);

    // Left vertical separator between Piano Roll and MPC Deck
    g.setColour(AppColours::border);
    g.drawVerticalLine(0, 0.0f, (float)getHeight());

    // Header title + dynamic Bank badge + NumLock-OFF 10-Key & Akai MPC HW status pills
    auto headerArea = getLocalBounds().reduced(8, 6).removeFromTop(24);
    headerArea.removeFromRight(80); // Leave clean room for Load .XPM button
    g.setColour(AppColours::textPrimary);
    g.setFont(juce::Font(juce::FontOptions(12.0f, juce::Font::bold)));
    g.drawText("MPC 16 PADS", headerArea.removeFromLeft(84), juce::Justification::centredLeft, false);

    auto bankBadge = headerArea.removeFromLeft(48).reduced(0, 3);
    g.setColour(AppColours::mpcAccent.withAlpha(0.18f));
    g.fillRoundedRectangle(bankBadge.toFloat(), 4.0f);
    g.setColour(AppColours::mpcAccent.withAlpha(0.75f));
    g.drawRoundedRectangle(bankBadge.toFloat(), 4.0f, 1.0f);
    g.setColour(AppColours::mpcAccentStrong);
    g.setFont(juce::Font(juce::FontOptions(9.0f, juce::Font::bold)));
    g.drawText(formatBankLabel(activeBankIndex), bankBadge, juce::Justification::centred, false);

    if (cachedNumLockOff && qwertyEnabled && headerArea.getWidth() >= 36)
    {
        headerArea.removeFromLeft(4);
        auto numBadge = headerArea.removeFromLeft(34).reduced(0, 3);
        g.setColour(AppColours::mpcAmber.withAlpha(0.22f));
        g.fillRoundedRectangle(numBadge.toFloat(), 4.0f);
        g.setColour(AppColours::mpcAmber.withAlpha(0.85f));
        g.drawRoundedRectangle(numBadge.toFloat(), 4.0f, 1.0f);
        g.setColour(AppColours::mpcAmber);
        g.setFont(juce::Font(juce::FontOptions(8.5f, juce::Font::bold)));
        g.drawText("10K", numBadge, juce::Justification::centred, false);
    }

    if (sixteenLevelEnabled && headerArea.getWidth() >= 36)
    {
        headerArea.removeFromLeft(4);
        auto lvlBadge = headerArea.removeFromLeft(34).reduced(0, 3);
        g.setColour(AppColours::secondary.withAlpha(0.24f));
        g.fillRoundedRectangle(lvlBadge.toFloat(), 4.0f);
        g.setColour(AppColours::secondary.withAlpha(0.88f));
        g.drawRoundedRectangle(lvlBadge.toFloat(), 4.0f, 1.0f);
        g.setColour(AppColours::secondary);
        g.setFont(juce::Font(juce::FontOptions(8.5f, juce::Font::bold)));
        g.drawText("16L", lvlBadge, juce::Justification::centred, false);
    }

    if (audioEngine.isMpcHardwareConnected() && headerArea.getWidth() >= 38)
    {
        headerArea.removeFromLeft(4);
        auto hwBadge = headerArea.removeFromLeft(36).reduced(0, 3);
        g.setColour(AppColours::success.withAlpha(0.22f));
        g.fillRoundedRectangle(hwBadge.toFloat(), 4.0f);
        g.setColour(AppColours::success.withAlpha(0.85f));
        g.drawRoundedRectangle(hwBadge.toFloat(), 4.0f, 1.0f);
        g.setColour(AppColours::success);
        g.setFont(juce::Font(juce::FontOptions(8.5f, juce::Font::bold)));
        g.drawText("MPC", hwBadge, juce::Justification::centred, false);
    }

    // Draw 16 tactile Akai MPC pads
    const auto& sampler = audioEngine.getMpcPadSampler();
    for (int i = 0; i < mmg::MpcPadSampler::numPads; ++i)
    {
        const auto bounds = padBounds[(size_t)i];
        if (bounds.isEmpty())
            continue;

        const auto cfg = sampler.getPadConfig(i);
        const bool isSelected = (i == selectedPadIndex);
        const bool isHovered = (i == hoveredPadIndex);
        const bool isKeyLearning = (i == keyLearnPadIndex);
        const bool isMidiLearning = (i == midiLearnPadIndex);
        const bool isDropTarget = isFileDragOver && (fileDragIsXpm || fileDragHoverPad == i);
        const float flash = padFlash[(size_t)i];

        const bool hasAudio = sampler.hasCustomSample(i);
        juce::Colour ledColour = AppColours::mpcAmber;
        juce::String sourceTag = "TRK";
        if (hasAudio && cfg.sourceType == mmg::MpcPadSourceType::SampleFile)
        {
            ledColour = AppColours::mpcAccent;
            sourceTag = "WAV";
        }
        else if (hasAudio && cfg.sourceType == mmg::MpcPadSourceType::Instrument)
        {
            ledColour = AppColours::secondary;
            sourceTag = "INST";
        }

        // Rubberized pad body with live hit glow
        juce::Colour padFill = AppColours::mpcControlRaised;
        if (isHovered)
            padFill = padFill.brighter(0.08f);
        if (flash > 0.01f)
            padFill = padFill.interpolatedWith(ledColour, 0.55f * flash);

        auto r = bounds.toFloat();
        g.setColour(padFill);
        g.fillRoundedRectangle(r, 6.0f);

        // Top hardware LED strip
        auto ledRect = juce::Rectangle<float>(r.getX() + 5.0f, r.getY() + 4.0f, r.getWidth() - 10.0f, 3.0f);
        g.setColour(ledColour.withAlpha(0.55f + 0.45f * flash));
        g.fillRoundedRectangle(ledRect, 1.5f);

        // Border highlight (Drop > Learn > Selected > Hover > Default)
        juce::Colour borderCol = AppColours::mpcControlBorder;
        float borderThickness = 1.0f;
        if (isDropTarget)
        {
            borderCol = AppColours::mpcAccentStrong;
            borderThickness = 2.0f;
        }
        else if (isKeyLearning)
        {
            borderCol = AppColours::mpcAmber;
            borderThickness = 2.0f;
        }
        else if (isMidiLearning)
        {
            borderCol = AppColours::mpcAccentStrong;
            borderThickness = 2.0f;
        }
        else if (isSelected)
        {
            borderCol = ledColour;
            borderThickness = 1.6f;
        }
        else if (flash > 0.05f)
        {
            borderCol = ledColour.brighter(0.25f);
            borderThickness = 1.5f;
        }

        g.setColour(borderCol);
        g.drawRoundedRectangle(r.reduced(0.5f), 6.0f, borderThickness);

        // Top row inside pad: Pad code (A01) left + QWERTY key pill (+ optional 10-Key pill when NumLock OFF) right
        auto inner = bounds.reduced(5, 9);
        auto topRow = inner.removeFromTop(14);

        g.setColour(AppColours::textSecondary.withAlpha(0.85f));
        g.setFont(juce::Font(juce::FontOptions(9.0f, juce::Font::bold)));
        g.drawText(formatPadCode(i, activeBankIndex), topRow.removeFromLeft(24), juce::Justification::centredLeft, false);

        const auto keyLabel = isKeyLearning ? juce::String("?") : formatKeyBadge(cfg.keyCode);
        auto keyPill = topRow.removeFromRight(juce::jlimit(16, 26, keyLabel.length() * 6 + 7));
        g.setColour(isKeyLearning
                        ? AppColours::mpcAmber.withAlpha(0.35f)
                        : (qwertyEnabled ? AppColours::mpcControlBg.withAlpha(0.90f) : AppColours::mpcControlBg.withAlpha(0.45f)));
        g.fillRoundedRectangle(keyPill.toFloat(), 3.0f);
        g.setColour(isKeyLearning
                        ? AppColours::mpcAmber
                        : (qwertyEnabled ? AppColours::textPrimary.withAlpha(0.92f) : AppColours::textDisabled));
        g.setFont(juce::Font(juce::FontOptions(8.5f, juce::Font::bold)));
        g.drawText(keyLabel, keyPill, juce::Justification::centred, false);

        if (cachedNumLockOff && qwertyEnabled && !isKeyLearning && topRow.getWidth() >= 18)
        {
            topRow.removeFromRight(2);
            const auto npLabel = mmg::MpcPadSampler::getNumpadKeyBadgeForPad(i);
            const int npW = juce::jmin(topRow.getWidth(), juce::jlimit(16, 26, npLabel.length() * 6 + 6));
            auto npPill = topRow.removeFromRight(npW);
            g.setColour(AppColours::mpcAmber.withAlpha(0.24f));
            g.fillRoundedRectangle(npPill.toFloat(), 3.0f);
            g.setColour(AppColours::mpcAmber);
            g.setFont(juce::Font(juce::FontOptions(8.0f, juce::Font::bold)));
            g.drawText(npLabel, npPill, juce::Justification::centred, false);
        }

        // Bottom row inside pad: MIDI note (transposed for Bank B/C/D TrackNote pads) left + Source tag right
        auto bottomRow = inner.removeFromBottom(12);
        const int bankOffset = mmg::AkaiMpcController::bankIndexToTransposeSemitones(activeBankIndex);
        const int displayNote = hasAudio
            ? cfg.midiNote
            : juce::jlimit(0, 127, cfg.midiNote + bankOffset);
        const juce::String bottomLeftText = isMidiLearning
            ? juce::String("MIDI?")
            : (sixteenLevelEnabled
                ? ("VEL " + juce::String((int)std::round(mmg::AkaiMpcController::computeSixteenLevelVelocity(i) * 127.0f)))
                : formatMidiNoteShort(displayNote));
        g.setColour(isMidiLearning ? AppColours::mpcAccentStrong : AppColours::textSecondary.withAlpha(0.75f));
        g.setFont(juce::Font(juce::FontOptions(8.5f, isMidiLearning ? juce::Font::bold : juce::Font::plain)));
        g.drawText(bottomLeftText,
                   bottomRow.removeFromLeft(juce::jmax(28, bottomRow.getWidth() - 26)),
                   juce::Justification::centredLeft,
                   true);

        g.setColour(ledColour.withAlpha(0.90f));
        g.setFont(juce::Font(juce::FontOptions(8.0f, juce::Font::bold)));
        g.drawText(sourceTag, bottomRow, juce::Justification::centredRight, false);

        // Center pad name
        g.setColour(flash > 0.35f ? juce::Colours::white : AppColours::textPrimary);
        g.setFont(juce::Font(juce::FontOptions(10.5f, juce::Font::bold)));
        g.drawText(cfg.name, inner, juce::Justification::centred, true);
    }

    // Selected-pad inspector card
    if (!inspectorBounds.isEmpty())
    {
        g.setColour(AppColours::surface);
        g.fillRoundedRectangle(inspectorBounds.toFloat(), 6.0f);
        g.setColour(AppColours::border);
        g.drawRoundedRectangle(inspectorBounds.toFloat().reduced(0.5f), 6.0f, 1.0f);

        auto insp = inspectorBounds.reduced(6, 5);
        auto titleLine = insp.removeFromTop(18);
        const auto selCfg = sampler.getPadConfig(selectedPadIndex);
        const int selBankOffset = mmg::AkaiMpcController::bankIndexToTransposeSemitones(activeBankIndex);
        const int selDisplayNote = sampler.hasCustomSample(selectedPadIndex)
            ? selCfg.midiNote
            : juce::jlimit(0, 127, selCfg.midiNote + selBankOffset);

        juce::String headerInfo = formatPadCode(selectedPadIndex, activeBankIndex) + " · " + selCfg.name
                                + "  (" + formatMidiNoteShort(selDisplayNote) + ")";
        g.setColour(AppColours::textPrimary);
        g.setFont(juce::Font(juce::FontOptions(11.0f, juce::Font::bold)));
        g.drawText(headerInfo, titleLine.removeFromLeft(titleLine.getWidth() - 74), juce::Justification::centredLeft, true);

        g.setColour(AppColours::textSecondary);
        g.setFont(juce::Font(juce::FontOptions(9.5f)));
        g.drawText(activeTrackName, titleLine, juce::Justification::centredRight, true);

        // Slider labels (aligned with resized() positions)
        insp.removeFromTop(22 + 4 + 5);
        auto sliderRow1 = insp.removeFromTop(18);
        const int halfW = (sliderRow1.getWidth() - 6) / 2;
        auto volLbl = sliderRow1.removeFromLeft(halfW).removeFromLeft(24);
        sliderRow1.removeFromLeft(6);
        auto panLbl = sliderRow1.removeFromLeft(24);

        g.setColour(AppColours::textSecondary);
        g.setFont(juce::Font(juce::FontOptions(9.5f)));
        g.drawText("Vol", volLbl, juce::Justification::centredLeft, false);
        g.drawText("Pan", panLbl, juce::Justification::centredLeft, false);

        insp.removeFromTop(4);
        auto sliderRow2 = insp.removeFromTop(18);
        g.drawText("Tune", sliderRow2.removeFromLeft(32), juce::Justification::centredLeft, false);

        // Footer status readout
        insp.removeFromTop(3);
        const bool isLearning = (keyLearnPadIndex >= 0 || midiLearnPadIndex >= 0);
        g.setColour(isLearning ? AppColours::mpcAmber : AppColours::textSecondary.withAlpha(0.80f));
        g.setFont(juce::Font(juce::FontOptions(9.5f, isLearning ? juce::Font::bold : juce::Font::plain)));
        g.drawText(statusText, insp, juce::Justification::centredLeft, true);
    }
}
