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
#endif

bool isTextEditorFocused() noexcept
{
    for (auto* c = juce::Component::getCurrentlyFocusedComponent(); c != nullptr; c = c->getParentComponent())
    {
        if (dynamic_cast<juce::TextEditor*>(c) != nullptr)
            return true;
    }
    return false;
}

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
         + ":" + juce::String(midiNote);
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
      projectState(state),
      zeroCopyAudioTrackEngine(&engine.getAudioTrackEngine()),
      activeAudioTrackIndex(juce::jlimit(0, 15, engine.getMpcPadMidiTrack()))
{
    setWantsKeyboardFocus(true);

    audioEngine.addListener(this);

    // Header: [Pads | Chop] view toggle + Load .XPM Kit button
    padsViewButton.setTooltip("Show 16-Pad Performance Deck");
    padsViewButton.onClick = [this] { setChopViewVisible(false); };
    addAndMakeVisible(padsViewButton);

    chopViewButton.setTooltip("Open Sample Chop Editor & Live Sampler (YouTube / App Loopback / Master Resample / Lazy Chop)");
    chopViewButton.onClick = [this]
    {
        if (chopEditor && chopEditor->isPoppedOut() && chopPopOutWindow)
            chopPopOutWindow->toFront(true);
        else
            setChopViewVisible(true);
    };
    addAndMakeVisible(chopViewButton);

    loadXpmButton.setTooltip("Save chopped pads as a reusable Kit/Instrument (.xpm), or load saved User Kits & MPC .xpm programs");
    loadXpmButton.setColour(juce::TextButton::buttonColourId, AppColours::primary.withAlpha(0.24f));
    loadXpmButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    loadXpmButton.onClick = [this] { showXpmKitMenu(); };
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
            ? (cachedNumLockOff ? "Pad Keys ON (QWERTY + Ten-Key Numpad active)" : "Pad Keys ON (QWERTY | turn NumLock OFF for 10-Key Pads)")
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
    stepRecToggle.setTooltip("Record: arm track recording (live Play + Rec, or step-record when stopped; works with Note Repeat)");
    stepRecToggle.onClick = [this]
    {
        const bool nextRec = stepRecToggle.getToggleState();
        setRecordOverdubState(nextRec, false,
            nextRec ? "Pad Rec ON: pad hits & Note Repeat record into active track"
                    : "Pad Rec OFF: audition only");
    };
    addAndMakeVisible(stepRecToggle);

    overdubToggle.setClickingTogglesState(true);
    overdubToggle.setToggleState(overdubEnabled, juce::dontSendNotification);
    overdubToggle.setTooltip("Overdub: layer new pad hits & Note Repeat rolls on top of existing notes (punch in/out live during playback)");
    overdubToggle.onClick = [this]
    {
        const bool nextOvr = overdubToggle.getToggleState();
        setRecordOverdubState(false, nextOvr,
            nextOvr ? "Overdub ON: layering new hits & Note Repeat over existing track notes"
                    : "Overdub OFF: playback continues");
    };
    addAndMakeVisible(overdubToggle);

    // Performance row: Note Repeat Latch, Division (1/4..1/64T), Swing (50%..75%), 16L Mode, Quantize (TC)
    noteRepeatToggle.setClickingTogglesState(true);
    noteRepeatToggle.setTooltip("Note Repeat Latch (hold pad to roll on grid; USB pad controllers: Shift+Note Repeat)");
    noteRepeatToggle.onClick = [this]
    {
        const bool latched = noteRepeatToggle.getToggleState();
        audioEngine.getMpcNoteRepeatEngine().setLatched(latched);
        if (!latched)
            audioEngine.getMpcNoteRepeatEngine().setHeld(false);
        cachedNoteRepeatActive = audioEngine.getMpcNoteRepeatEngine().isActive();
        updateToggleStyles();
        syncHardwareLeds();
        const auto divName = mmg::MpcNoteRepeatEngine::getDivisionDisplayName(audioEngine.getMpcNoteRepeatEngine().getDivision());
        setStatusText(latched ? ("Note Repeat Latch ON (" + divName + ")") : "Note Repeat OFF");
    };
    addAndMakeVisible(noteRepeatToggle);

    noteRepeatDivCombo.setTooltip("Note Repeat & Timing Correct grid division (1/4 .. 1/64T)");
    noteRepeatDivCombo.setColour(juce::ComboBox::backgroundColourId, AppColours::mpcControlBg);
    noteRepeatDivCombo.setColour(juce::ComboBox::textColourId, AppColours::textPrimary);
    noteRepeatDivCombo.setColour(juce::ComboBox::outlineColourId, AppColours::border);
    noteRepeatDivCombo.setColour(juce::ComboBox::arrowColourId, AppColours::textSecondary);
    for (int d = 0; d < static_cast<int>(mmg::MpcNoteRepeatDivision::Count); ++d)
        noteRepeatDivCombo.addItem(mmg::MpcNoteRepeatEngine::getDivisionDisplayName(static_cast<mmg::MpcNoteRepeatDivision>(d)), d + 1);
    noteRepeatDivCombo.setSelectedId(static_cast<int>(mmg::MpcNoteRepeatDivision::Sixteenth) + 1, juce::dontSendNotification);
    noteRepeatDivCombo.onChange = [this]
    {
        const int idx = juce::jlimit(0, static_cast<int>(mmg::MpcNoteRepeatDivision::Count) - 1,
                                     noteRepeatDivCombo.getSelectedId() - 1);
        cachedNoteRepeatDivIndex = idx;
        const auto div = static_cast<mmg::MpcNoteRepeatDivision>(idx);
        audioEngine.getMpcNoteRepeatEngine().setDivision(div);
        setStatusText("Repeat/TC Division: " + mmg::MpcNoteRepeatEngine::getDivisionDisplayName(div));
    };
    addAndMakeVisible(noteRepeatDivCombo);

    swingCombo.setTooltip("Groove Swing (50% = straight .. 75% = hard swing), shared by Note Repeat & Quantize");
    swingCombo.setColour(juce::ComboBox::backgroundColourId, AppColours::mpcControlBg);
    swingCombo.setColour(juce::ComboBox::textColourId, AppColours::textPrimary);
    swingCombo.setColour(juce::ComboBox::outlineColourId, AppColours::border);
    swingCombo.setColour(juce::ComboBox::arrowColourId, AppColours::textSecondary);
    static constexpr int kSwingPresets[] = { 50, 54, 58, 62, 66, 70, 75 };
    for (int i = 0; i < (int)(sizeof(kSwingPresets) / sizeof(kSwingPresets[0])); ++i)
        swingCombo.addItem("Sw " + juce::String(kSwingPresets[i]) + "%", kSwingPresets[i]);
    swingCombo.setSelectedId(50, juce::dontSendNotification);
    swingCombo.onChange = [this]
    {
        const int pct = juce::jlimit(50, 75, swingCombo.getSelectedId());
        audioEngine.getMpcNoteRepeatEngine().setSwingPercent((double)pct);
        setStatusText("Swing: " + juce::String(pct) + "%");
    };
    addAndMakeVisible(swingCombo);

    padMuteToggle.setClickingTogglesState(true);
    padMuteToggle.setTooltip("Live Pad Mute Mode (works with USB MIDI pad controllers, including Akai MPC-style hardware): tap pads to mute/unmute live (Shift+Click unmutes all)");
    padMuteToggle.onClick = [this]
    {
        if (juce::ModifierKeys::getCurrentModifiers().isShiftDown())
        {
            padMuteToggle.setToggleState(padMuteModeEnabled, juce::dontSendNotification);
            unmuteAllPads();
            return;
        }
        setPadMuteMode(padMuteToggle.getToggleState());
    };
    addAndMakeVisible(padMuteToggle);

    sixteenLevelModeButton.setTooltip("Toggle 16 Level (Shift+Click to cycle Velocity / Tune / Decay / Filter)");
    sixteenLevelModeButton.onClick = [this]
    {
        if (juce::ModifierKeys::getCurrentModifiers().isShiftDown())
        {
            const int next = (static_cast<int>(sixteenLevelMode) + 1) % 4;
            sixteenLevelMode = static_cast<mmg::MpcSixteenLevelMode>(next);
            if (!sixteenLevelEnabled)
            {
                sixteenLevelEnabled = true;
                sixteenLevelPadIndex = selectedPadIndex;
            }
            audioEngine.setMpcSixteenLevelMode(sixteenLevelMode);
            audioEngine.setMpcSixteenLevelState(sixteenLevelEnabled, sixteenLevelPadIndex);
        }
        else
        {
            sixteenLevelEnabled = !sixteenLevelEnabled;
            if (sixteenLevelEnabled)
                sixteenLevelPadIndex = selectedPadIndex;
            audioEngine.setMpcSixteenLevelMode(sixteenLevelMode);
            audioEngine.setMpcSixteenLevelState(sixteenLevelEnabled, sixteenLevelPadIndex);
        }
        updateToggleStyles();
        syncHardwareLeds();
        setStatusText(sixteenLevelEnabled
            ? ("16 Level ON (" + mmg::AkaiMpcController::getSixteenLevelModeName(sixteenLevelMode) + ") locked to "
               + formatPadCode(sixteenLevelPadIndex, activeBankIndex))
            : "16 Level OFF");
        repaint();
    };
    addAndMakeVisible(sixteenLevelModeButton);

    quantizeToggle.setClickingTogglesState(true);
    quantizeToggle.setTooltip("Timing Correct / Quantize (shares Division & Swing%; Shift+Click quantizes active track)");
    quantizeToggle.onClick = [this]
    {
        auto& nr = audioEngine.getMpcNoteRepeatEngine();
        if (juce::ModifierKeys::getCurrentModifiers().isShiftDown())
        {
            // Restore toggle state and quantize active track notes in one undoable batch
            quantizeToggle.setToggleState(nr.isQuantizeEnabled(), juce::dontSendNotification);
            listeners.call(&Listener::mpcQuantizeTrackRequested, nr.getDivision(), nr.getSwingPercent());
            setStatusText("Timing Correct applied (" + mmg::MpcNoteRepeatEngine::getDivisionDisplayName(nr.getDivision())
                          + " | Swing " + juce::String((int)std::round(nr.getSwingPercent())) + "%)");
            return;
        }
        const bool q = quantizeToggle.getToggleState();
        nr.setQuantizeEnabled(q);
        cachedQuantizeEnabled = q;
        updateToggleStyles();
        syncHardwareLeds();
        setStatusText(q
            ? ("Timing Correct ON (" + mmg::MpcNoteRepeatEngine::getDivisionDisplayName(nr.getDivision())
               + " | Swing " + juce::String((int)std::round(nr.getSwingPercent())) + "%)")
            : "Timing Correct OFF");
    };
    addAndMakeVisible(quantizeToggle);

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
        auto& sampler = getActivePadSampler();
        sampler.clearPadToTrackNote(selectedPadIndex);
        if (!sampler.hasAnyCustomSamples() && audioEngine.getMpcPadPlaybackTrack() == getActiveAudioMidiChannel())
            audioEngine.setMpcPadPlaybackTrack(-1);
        savePadsToProjectState();
        syncInspectorFromSelectedPad();
        syncHardwareLeds();
        setStatusText("Reset " + formatPadCode(selectedPadIndex, activeBankIndex) + " to active track note");
        repaint();
    };
    addAndMakeVisible(clearPadButton);

    // Selected-pad voice controls: Choke Group, Play Mode (1-Shot/Gate), Poly/Mono, Reverse
    padMuteGroupCombo.setTooltip("Choke / Mute Group: pads sharing the same group (G1..G8) cut each other off");
    padMuteGroupCombo.setColour(juce::ComboBox::backgroundColourId, AppColours::mpcControlBg);
    padMuteGroupCombo.setColour(juce::ComboBox::textColourId, AppColours::textPrimary);
    padMuteGroupCombo.setColour(juce::ComboBox::outlineColourId, AppColours::border);
    padMuteGroupCombo.setColour(juce::ComboBox::arrowColourId, AppColours::textSecondary);
    padMuteGroupCombo.addItem("Grp: Off", 1);
    for (int g = 1; g <= 8; ++g)
        padMuteGroupCombo.addItem("Choke G" + juce::String(g), 1 + g);
    padMuteGroupCombo.setSelectedId(1, juce::dontSendNotification);
    padMuteGroupCombo.onChange = [this]
    {
        if (updatingInspector) return;
        const int mg = juce::jmax(0, padMuteGroupCombo.getSelectedId() - 1);
        getActivePadSampler().setPadMuteGroup(selectedPadIndex, mg);
        savePadsToProjectState();
        setStatusText(formatPadCode(selectedPadIndex, activeBankIndex)
                      + (mg > 0 ? (" -> Choke Group G" + juce::String(mg)) : " -> Choke Group Off"));
        repaint();
    };
    addAndMakeVisible(padMuteGroupCombo);

    padPlayModeButton.setTooltip("Toggle Play Mode: Hold (Gate: plays while held up to slice end, stops on release) vs 1-Shot (plays full slice on tap)");
    padPlayModeButton.onClick = [this]
    {
        auto& sampler = getActivePadSampler();
        const auto cur = sampler.getPadConfig(selectedPadIndex).playMode;
        const auto next = (cur == mmg::MpcPadPlayMode::OneShot)
            ? mmg::MpcPadPlayMode::NoteOn
            : mmg::MpcPadPlayMode::OneShot;
        sampler.setPadPlayMode(selectedPadIndex, next);
        savePadsToProjectState();
        syncInspectorFromSelectedPad();
        setStatusText(formatPadCode(selectedPadIndex, activeBankIndex)
                      + (next == mmg::MpcPadPlayMode::NoteOn ? " -> Hold (Gate)" : " -> One-Shot"));
        repaint();
    };
    addAndMakeVisible(padPlayModeButton);

    padPolyModeButton.setTooltip("Toggle Polyphony: Poly (overlapping tails) vs Mono (self-chokes same pad)");
    padPolyModeButton.onClick = [this]
    {
        auto& sampler = getActivePadSampler();
        const auto cur = sampler.getPadConfig(selectedPadIndex).polyphonyMode;
        const auto next = (cur == mmg::MpcPadPolyphonyMode::Poly)
            ? mmg::MpcPadPolyphonyMode::Mono
            : mmg::MpcPadPolyphonyMode::Poly;
        sampler.setPadPolyphonyMode(selectedPadIndex, next);
        savePadsToProjectState();
        syncInspectorFromSelectedPad();
        setStatusText(formatPadCode(selectedPadIndex, activeBankIndex)
                      + (next == mmg::MpcPadPolyphonyMode::Mono ? " -> Mono (Self-Choke)" : " -> Poly"));
        repaint();
    };
    addAndMakeVisible(padPolyModeButton);

    padReverseButton.setClickingTogglesState(true);
    padReverseButton.setTooltip("Reverse sample playback on the selected pad");
    padReverseButton.onClick = [this]
    {
        auto& sampler = getActivePadSampler();
        const bool nextRev = padReverseButton.getToggleState();
        sampler.setPadReverse(selectedPadIndex, nextRev);
        savePadsToProjectState();
        syncInspectorFromSelectedPad();
        setStatusText(formatPadCode(selectedPadIndex, activeBankIndex)
                      + (nextRev ? " -> Reverse ON" : " -> Reverse OFF"));
        repaint();
    };
    addAndMakeVisible(padReverseButton);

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
        getActivePadSampler().setPadVolume(selectedPadIndex, (float)(padVolumeSlider.getValue() / 100.0));
        savePadsToProjectState();
    };
    addAndMakeVisible(padVolumeSlider);

    configureSlider(padPanSlider, -100.0, 100.0, 1.0, "");
    padPanSlider.setTooltip("Selected pad stereo pan (-100 L .. 0 C .. +100 R)");
    padPanSlider.onValueChange = [this]
    {
        if (updatingInspector) return;
        getActivePadSampler().setPadPan(selectedPadIndex, (float)(padPanSlider.getValue() / 100.0));
        savePadsToProjectState();
    };
    addAndMakeVisible(padPanSlider);

    configureSlider(padTuneSlider, -12.0, 12.0, 0.5, "st");
    padTuneSlider.setTooltip("Selected pad pitch tune in semitones");
    padTuneSlider.onValueChange = [this]
    {
        if (updatingInspector) return;
        getActivePadSampler().setPadTuneSemitones(selectedPadIndex, (float)padTuneSlider.getValue());
        savePadsToProjectState();
    };
    addAndMakeVisible(padTuneSlider);

    audioEngine.setMpcFullLevelEnabled(fullLevelEnabled);
    audioEngine.setMpcPadBank(activeBankIndex);
    cachedNumLockOff = isNumLockOff();

    // Embedded / Pop-Out Sample Chop Editor & Live Sampler
    chopEditor = std::make_unique<MpcSampleChopComponent>(audioEngine, projectState);
    chopEditor->setActiveAudioTrackIndex(activeAudioTrackIndex);
    chopEditor->onPopOutRequested = [this](bool popOut) { setChopPoppedOut(popOut); };
    chopEditor->onPrepareTrackForApply = [this](const juce::String& sampleName, bool createNewSampleTrack) -> int
    {
        int resolvedCh = -1;
        listeners.call([&](Listener& l)
        {
            const int ch = l.mpcPrepareTrackForChopApply(sampleName, createNewSampleTrack);
            if (ch >= 0)
                resolvedCh = ch;
        });
        chopTrackPreparedByHost = (resolvedCh >= 0);
        return resolvedCh;
    };
    chopEditor->onChopsApplied = [this](int /*assigned*/,
                                        const juce::String& sampleName,
                                        bool createNewSampleTrack,
                                        const juce::String& summary)
    {
        // Ensure pads are immediately auditionable (exit Pad Mute / Lazy Chop modes & switch to Pads when docked)
        if (padMuteModeEnabled)
            setPadMuteMode(false);
        audioEngine.setMpcLazyChopMode(false);

        const bool wasPrepared = chopTrackPreparedByHost;
        chopTrackPreparedByHost = false;

        // If host didn't already prepare/create the track in onPrepareTrackForApply, link/promote now
        if (!wasPrepared)
            listeners.call(&Listener::mpcChopsAppliedToTrack, sampleName, createNewSampleTrack);
        else if (sampleName.trim().isNotEmpty())
            updateActiveTrackKitMetadata(sampleName.trim(), {});

        savePadsToProjectState();
        syncInspectorFromSelectedPad();
        syncHardwareLeds(true);

        if (showingChopView && !(chopEditor != nullptr && chopEditor->isPoppedOut()))
            setChopViewVisible(false);

        if (isShowing())
            grabKeyboardFocus();

        setStatusText(summary + " - tap pads, QWERTY, or 10-Key to audition!");
        repaint();
    };
    chopEditor->onSaveKitRequested = [this](const juce::String& suggestedKitName)
    {
        browseAndExportXpmKit(suggestedKitName);
    };
    chopEditor->onLazyChopStateChanged = [this](bool /*active*/, int /*count*/)
    {
        syncHardwareLeds(true);
        repaint();
    };
    chopEditor->onStatusMessage = [this](const juce::String& msg) { setStatusText(msg); };
    addChildComponent(*chopEditor);

    refreshMidiInputSelector();
    loadPadsFromProjectState();
    syncInspectorFromSelectedPad();
    updateToggleStyles();
    syncHardwareLeds(true);
    installNumpadKeyboardHook();

    // Prevent deck toolbar/inspector buttons from stealing Spacebar/Enter from DAW transport
    for (auto* btn : { &padsViewButton, &chopViewButton, &loadXpmButton, &qwertyToggle, &fullLevelToggle,
                       &stepRecToggle, &overdubToggle, &noteRepeatToggle, &padMuteToggle,
                       &sixteenLevelModeButton, &quantizeToggle, &loadSampleButton, &keyLearnButton,
                       &midiLearnButton, &clearPadButton, &padPlayModeButton, &padPolyModeButton, &padReverseButton })
    {
        btn->setWantsKeyboardFocus(false);
    }
    for (auto* cb : { &midiInputSelector, &noteRepeatDivCombo, &swingCombo, &padMuteGroupCombo })
        cb->setWantsKeyboardFocus(false);

    startTimerHz(30);
}

MpcPadDeckComponent::~MpcPadDeckComponent()
{
    stopTimer();
    finalizeAllRecordedHolds();
    removeNumpadKeyboardHook();
    cancelMidiLearn();
    audioEngine.setMpcPadMuteMode(false);
    audioEngine.setMpcLazyChopMode(false);
    if (chopEditor != nullptr)
        chopEditor->stopAllActivity();
    if (chopPopOutWindow != nullptr)
    {
        chopPopOutWindow->setVisible(false);
        chopPopOutWindow->clearContentComponent();
        chopPopOutWindow.reset();
    }
    audioEngine.removeListener(this);
}

//==============================================================================
void MpcPadDeckComponent::setProjectState(Project::ProjectState* state)
{
    projectState = state;
    if (chopEditor != nullptr)
        chopEditor->setProjectState(state);
    loadPadsFromProjectState();
    syncInspectorFromSelectedPad();
    repaint();
}

int MpcPadDeckComponent::getActiveAudioMidiChannel() const noexcept
{
    return juce::jlimit(0, 15, activeAudioTrackIndex);
}

mmg::MpcPadSampler& MpcPadDeckComponent::getActivePadSampler()
{
    return audioEngine.getMpcPadSamplerForTrack(getActiveAudioMidiChannel());
}

const mmg::MpcPadSampler& MpcPadDeckComponent::getActivePadSampler() const
{
    return audioEngine.getMpcPadSamplerForTrack(getActiveAudioMidiChannel());
}

void MpcPadDeckComponent::updateActiveTrackKitMetadata(const juce::String& kitName,
                                                       const juce::String& kitPath,
                                                       juce::UndoManager* undoManagerToUse)
{
    if (projectState == nullptr)
        return;
    if (projectState->isTrackAudio(activeProjectTrackIndex))
        return;

    auto trackNode = projectState->findTrackNode(activeProjectTrackIndex);
    if (!trackNode.isValid())
        return;

    const juce::String trimmedName = kitName.trim();
    if (trimmedName.isNotEmpty())
        trackNode.setProperty(Project::IDs::mpcKitName, trimmedName, undoManagerToUse);
    else if (trackNode.hasProperty(Project::IDs::mpcKitName))
        trackNode.removeProperty(Project::IDs::mpcKitName, undoManagerToUse);

    const juce::String trimmedPath = kitPath.trim();
    if (trimmedPath.isNotEmpty())
        trackNode.setProperty(Project::IDs::mpcKitPath, trimmedPath, undoManagerToUse);
    else if (trackNode.hasProperty(Project::IDs::mpcKitPath))
        trackNode.removeProperty(Project::IDs::mpcKitPath, undoManagerToUse);
}

void MpcPadDeckComponent::setActiveTrackContext(int projectTrackIndex,
                                                int audioTrackIndex,
                                                const juce::String& trackName)
{
    activeProjectTrackIndex = juce::jmax(0, projectTrackIndex);
    activeAudioTrackIndex = juce::jlimit(0, 15, audioTrackIndex);
    activeTrackName = trackName.isNotEmpty()
        ? trackName
        : ("Track " + juce::String(activeProjectTrackIndex + 1));

    audioEngine.setMpcPadMidiTrack(activeAudioTrackIndex);
    if (chopEditor != nullptr)
        chopEditor->setActiveAudioTrackIndex(activeAudioTrackIndex);
    syncInspectorFromSelectedPad();
    syncHardwareLeds(true);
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
        finalizeAllRecordedHolds();
        cancelKeyLearn();
        cancelMidiLearn();
        if (mouseHeldPadIndex >= 0)
        {
            const int p = mouseHeldPadIndex;
            mouseHeldPadIndex = -1;
            releasePadFromUI(p);
        }
        for (int i = 0; i < mmg::MpcPadSampler::numPads; ++i)
        {
            if (numpadPadHeld[(size_t)i])
            {
                numpadPadHeld[(size_t)i] = false;
                releasePadFromUI(i);
            }
            if (qwertyHeldKeyCodes[(size_t)i] != 0)
            {
                qwertyHeldKeyCodes[(size_t)i] = 0;
                releasePadFromUI(i);
            }
        }
    }
}

void MpcPadDeckComponent::loadPadsFromProjectState()
{
    // Always reset all 16 per-track samplers to clean Bank A defaults first so projects
    // without <MPC_PADS> (or partial pad sets) never inherit stale samples from a previous project.
    audioEngine.resetAllMpcPadSamplersToDefaults();
    audioEngine.clearAllMpcTrackPadMutes();
    audioEngine.setMpcPadPlaybackTrack(-1);

    if (projectState == nullptr)
    {
        syncInspectorFromSelectedPad();
        syncHardwareLeds(true);
        return;
    }

    auto root = projectState->getState();
    auto rootPadsNode = root.getChildWithName(Project::IDs::MPC_PADS);
    const int savedPlaybackTrack = rootPadsNode.isValid()
        ? (int)rootPadsNode.getProperty(Project::IDs::playbackTrack, -1)
        : -1;
    const bool hasTrackMuteMasks = rootPadsNode.isValid()
        && rootPadsNode.hasProperty(Project::IDs::trackMuteMasks);
    if (hasTrackMuteMasks)
    {
        juce::StringArray maskTokens;
        maskTokens.addTokens(rootPadsNode.getProperty(Project::IDs::trackMuteMasks).toString(), ",", "");
        for (int t = 0; t < juce::jmin(16, maskTokens.size()); ++t)
            audioEngine.setMpcTrackPadMuteMask(t, static_cast<uint16_t>(maskTokens[t].trim().getIntValue() & 0xFFFF));
    }
    const juce::File projectFile = projectState->getCurrentFile();
    const juce::File projectDir = (projectFile != juce::File()) ? projectFile.getParentDirectory() : juce::File();

    // Shared canonical-path decoded cache across ALL tracks so chopped pads sharing one WAV
    // decode once zero-copy, checking already-decoded AudioTrackEngine clips BEFORE hitting disk.
    std::map<juce::String, std::shared_ptr<const mmg::MpcPadSampleData>> decodedCache;
    auto resolvePathToFile = [&](const juce::String& trimmed) -> juce::File
    {
        if (juce::File::isAbsolutePath(trimmed))
            return juce::File(trimmed);
        if (projectDir.exists())
            return projectDir.getChildFile(trimmed);
        return juce::File::getCurrentWorkingDirectory().getChildFile(trimmed);
    };

    auto lookupZeroCopyFromAudioTrackEngine = [&](const juce::String& trimmedPath,
                                                  const juce::File& resolvedFile,
                                                  const juce::String& cacheKey)
        -> std::shared_ptr<const mmg::MpcPadSampleData>
    {
        if (zeroCopyAudioTrackEngine == nullptr)
            return nullptr;

        const auto trackIds = zeroCopyAudioTrackEngine->getTrackIds();
        for (int tid : trackIds)
        {
            const auto clips = zeroCopyAudioTrackEngine->getTrackClips(tid);
            for (const auto& clip : clips)
            {
                const auto clipRaw = clip.filePath.trim();
                if (clipRaw.isEmpty())
                    continue;

                const juce::File clipFile = resolvePathToFile(clipRaw);
                const auto clipKey = mmg::MpcPadSampler::makeCanonicalSampleCacheKey(clipFile);
                const bool keyMatch = cacheKey.isNotEmpty() && clipKey == cacheKey;
                const bool rawMatch = (clipRaw == trimmedPath);
                if (!keyMatch && !rawMatch)
                    continue;

                mmg::AudioTrackEngine::DecodedClipView view;
                if (zeroCopyAudioTrackEngine->getClipDecodedView(tid, clip.id, view)
                    && view.buffer != nullptr
                    && view.numSamples > 0
                    && view.sampleRate > 0.0)
                {
                    const juce::String sampleName = resolvedFile.getFileNameWithoutExtension().isNotEmpty()
                        ? resolvedFile.getFileNameWithoutExtension()
                        : (clip.name.isNotEmpty() ? clip.name : juce::String("Stem"));
                    const juce::File srcFile = (resolvedFile != juce::File()) ? resolvedFile : clipFile;
                    return mmg::MpcPadSampler::wrapSharedAudioBuffer(view.buffer,
                                                                     view.sampleRate,
                                                                     sampleName,
                                                                     srcFile);
                }
            }
        }
        return nullptr;
    };

    auto resolveAndDecodeCached = [&](const juce::String& rawPath) -> std::pair<juce::File, std::shared_ptr<const mmg::MpcPadSampleData>>
    {
        const auto trimmed = rawPath.trim();
        if (trimmed.isEmpty())
            return {};

        const juce::File resolvedFile = resolvePathToFile(trimmed);
        const auto cacheKey = mmg::MpcPadSampler::makeCanonicalSampleCacheKey(resolvedFile);
        if (cacheKey.isNotEmpty())
        {
            if (auto it = decodedCache.find(cacheKey); it != decodedCache.end())
                return { resolvedFile, it->second };
        }

        if (auto zeroCopy = lookupZeroCopyFromAudioTrackEngine(trimmed, resolvedFile, cacheKey))
        {
            if (cacheKey.isNotEmpty())
                decodedCache.emplace(cacheKey, zeroCopy);
            return { resolvedFile, zeroCopy };
        }

        if (!resolvedFile.existsAsFile())
            return { resolvedFile, nullptr };

        auto decoded = mmg::MpcPadSampler::decodeSampleFile(resolvedFile,
                                                            audioEngine.getAudioFormatManager(),
                                                            mmg::MpcPadSampler::kMaxChopSourceSeconds);
        if (cacheKey.isNotEmpty())
            decodedCache.emplace(cacheKey, decoded);
        return { resolvedFile, decoded };
    };

    auto hydratePadsNodeIntoTrack = [&](const juce::ValueTree& padsNode, int targetAudioCh) -> bool
    {
        const int ch = juce::jlimit(0, 15, targetAudioCh);
        auto& sampler = audioEngine.getMpcPadSamplerForTrack(ch);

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
            if (child.hasProperty(Project::IDs::gainDb))
                cfg.gainDb = juce::jlimit(-24.0f, 24.0f, (float)child.getProperty(Project::IDs::gainDb));
            else
                cfg.gainDb = 0.0f;
            if (child.hasProperty(Project::IDs::rootNote))
                cfg.rootNote = (int)child.getProperty(Project::IDs::rootNote);
            else
                cfg.rootNote = cfg.midiNote;
            if (child.hasProperty(Project::IDs::muteGroup))
                cfg.muteGroup = (int)child.getProperty(Project::IDs::muteGroup);
            if (child.hasProperty(Project::IDs::playMode))
                cfg.playMode = static_cast<mmg::MpcPadPlayMode>(juce::jlimit(0, 1, (int)child.getProperty(Project::IDs::playMode)));
            if (child.hasProperty(Project::IDs::polyphonyMode))
                cfg.polyphonyMode = static_cast<mmg::MpcPadPolyphonyMode>(juce::jlimit(0, 1, (int)child.getProperty(Project::IDs::polyphonyMode)));
            if (child.hasProperty(Project::IDs::padMuted))
                cfg.padMuted = (bool)child.getProperty(Project::IDs::padMuted);
            if (child.hasProperty(Project::IDs::reverse))
                cfg.reverse = (bool)child.getProperty(Project::IDs::reverse);
            if (child.hasProperty(Project::IDs::sliceStartSample))
                cfg.sliceStartSample = (int64_t)(juce::int64)child.getProperty(Project::IDs::sliceStartSample);
            if (child.hasProperty(Project::IDs::sliceEndSample))
                cfg.sliceEndSample = (int64_t)(juce::int64)child.getProperty(Project::IDs::sliceEndSample);
            if (child.hasProperty(Project::IDs::sampleStartFrac))
                cfg.sampleStartFrac = (float)child.getProperty(Project::IDs::sampleStartFrac);
            if (child.hasProperty(Project::IDs::sampleEndFrac))
                cfg.sampleEndFrac = (float)child.getProperty(Project::IDs::sampleEndFrac);
            if (child.hasProperty(Project::IDs::attackMs))
                cfg.attackMs = (float)child.getProperty(Project::IDs::attackMs);
            if (child.hasProperty(Project::IDs::decayMs))
                cfg.decayMs = (float)child.getProperty(Project::IDs::decayMs);
            if (child.hasProperty(Project::IDs::releaseMs))
                cfg.releaseMs = (float)child.getProperty(Project::IDs::releaseMs);
            if (child.hasProperty(Project::IDs::filterCutoffHz))
                cfg.filterCutoffHz = (float)child.getProperty(Project::IDs::filterCutoffHz);
            if (child.hasProperty(Project::IDs::muteTarget0))
                cfg.muteTargets[0] = (int)child.getProperty(Project::IDs::muteTarget0);
            if (child.hasProperty(Project::IDs::muteTarget1))
                cfg.muteTargets[1] = (int)child.getProperty(Project::IDs::muteTarget1);
            if (child.hasProperty(Project::IDs::muteTarget2))
                cfg.muteTargets[2] = (int)child.getProperty(Project::IDs::muteTarget2);
            if (child.hasProperty(Project::IDs::muteTarget3))
                cfg.muteTargets[3] = (int)child.getProperty(Project::IDs::muteTarget3);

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
                loadedAudio = audioEngine.loadMpcPadInstrumentForTrack(ch, padIdx, savedInstrumentId);
                if (!loadedAudio && savedSamplePath.isNotEmpty())
                {
                    auto [f, decoded] = resolveAndDecodeCached(savedSamplePath);
                    if (decoded != nullptr)
                        loadedAudio = audioEngine.loadMpcPadSharedSampleForTrack(ch, padIdx, std::move(decoded),
                                                                                 cfg.sliceStartSample, cfg.sliceEndSample,
                                                                                 cfg.name, cfg.rootNote);
                }
            }
            else if (savedSourceType == mmg::MpcPadSourceType::SampleFile && savedSamplePath.isNotEmpty())
            {
                auto [f, decoded] = resolveAndDecodeCached(savedSamplePath);
                if (decoded != nullptr)
                    loadedAudio = audioEngine.loadMpcPadSharedSampleForTrack(ch, padIdx, std::move(decoded),
                                                                             cfg.sliceStartSample, cfg.sliceEndSample,
                                                                             cfg.name, cfg.rootNote);
            }

            // Re-apply user parameters after sample load
            sampler.setPadVolume(padIdx, cfg.volume);
            sampler.setPadPan(padIdx, cfg.pan);
            sampler.setPadTuneSemitones(padIdx, cfg.tuneSemitones);
            sampler.setPadGainDb(padIdx, cfg.gainDb);
            sampler.setPadMidiNote(padIdx, cfg.midiNote);
            sampler.setPadRootNote(padIdx, cfg.rootNote);
            sampler.setPadMuteGroup(padIdx, cfg.muteGroup);
            sampler.setPadMuteTargets(padIdx, cfg.muteTargets);
            sampler.setPadPlayMode(padIdx, cfg.playMode);
            sampler.setPadPolyphonyMode(padIdx, cfg.polyphonyMode);
            // Keep per-track mutes authoritative in AudioEngine (migrate legacy padMuted if trackMuteMasks absent)
            sampler.setPadMuted(padIdx, false);
            if (!hasTrackMuteMasks && cfg.padMuted)
                audioEngine.setMpcPadMutedForTrack(ch, padIdx, true);
            sampler.setPadReverse(padIdx, cfg.reverse);
            sampler.setPadEnvelope(padIdx, cfg.attackMs, cfg.decayMs, cfg.releaseMs);
            sampler.setPadFilterCutoffHz(padIdx, cfg.filterCutoffHz);
            if (cfg.sliceEndSample > cfg.sliceStartSample && cfg.sliceEndSample > 0)
                sampler.setPadSliceBounds(padIdx, cfg.sliceStartSample, cfg.sliceEndSample);
            else if (cfg.sampleStartFrac > 0.0f || cfg.sampleEndFrac < 1.0f)
                sampler.setPadSliceFractions(padIdx, cfg.sampleStartFrac, cfg.sampleEndFrac);
            sampler.setPadKeyCode(padIdx, cfg.keyCode);

            if (loadedAudio && cfg.name.isNotEmpty())
                sampler.setPadName(padIdx, cfg.name);
            else if (!loadedAudio && savedSourceType != mmg::MpcPadSourceType::TrackNote)
                sampler.setPadName(padIdx, mmg::MpcPadSampler::createDefaultPadConfig(padIdx).name);
        }

        return sampler.hasAnyCustomSamples();
    };

    bool anyTrackHadPadsNode = false;
    int firstLoadedTrackCh = -1;
    int firstMpcTrackCh = -1;

    if (auto mixerNode = projectState->getMixerNode(); mixerNode.isValid())
    {
        for (const auto& trackNode : mixerNode)
        {
            if (!trackNode.hasType(Project::IDs::TRACK) || Project::ProjectState::isAudioTrack(trackNode))
                continue;

            const int idx = (int)trackNode.getProperty(Project::IDs::index, -1);
            const int trackAudioCh = trackNode.hasProperty(Project::IDs::midiChannel)
                ? juce::jlimit(0, 15, (int)trackNode.getProperty(Project::IDs::midiChannel))
                : juce::jlimit(0, 15, juce::jmax(0, idx));

            if (firstMpcTrackCh < 0
                && trackNode.getProperty(Project::IDs::instrumentId).toString().equalsIgnoreCase("mpc_pads"))
            {
                firstMpcTrackCh = trackAudioCh;
            }

            auto trackPadsNode = trackNode.getChildWithName(Project::IDs::MPC_PADS);
            if (trackPadsNode.isValid() && trackPadsNode.getNumChildren() > 0)
            {
                anyTrackHadPadsNode = true;
                if (hydratePadsNodeIntoTrack(trackPadsNode, trackAudioCh) && firstLoadedTrackCh < 0)
                    firstLoadedTrackCh = trackAudioCh;
            }
        }
    }

    // Legacy fallback: if NO <TRACK> has a child <MPC_PADS> and root <MPC_PADS> exists
    if (!anyTrackHadPadsNode && rootPadsNode.isValid() && rootPadsNode.getNumChildren() > 0)
    {
        const int fallbackCh = (savedPlaybackTrack >= 0 && savedPlaybackTrack < 16)
            ? savedPlaybackTrack
            : (firstMpcTrackCh >= 0 ? firstMpcTrackCh : getActiveAudioMidiChannel());
        if (hydratePadsNodeIntoTrack(rootPadsNode, fallbackCh) && firstLoadedTrackCh < 0)
            firstLoadedTrackCh = fallbackCh;
    }

    int resolvedPlaybackTrack = -1;
    if (savedPlaybackTrack >= 0 && savedPlaybackTrack < 16
        && audioEngine.getMpcPadSamplerForTrack(savedPlaybackTrack).hasAnyCustomSamples())
    {
        resolvedPlaybackTrack = savedPlaybackTrack;
    }
    else if (firstLoadedTrackCh >= 0)
    {
        resolvedPlaybackTrack = firstLoadedTrackCh;
    }

    audioEngine.setMpcPadPlaybackTrack(resolvedPlaybackTrack);

    // Ensure legacy callers (e.g. engine.getMpcPadSampler() immediately after loadPadsFromProjectState())
    // resolve to a loaded track kit whenever the currently selected MIDI channel has no kit.
    if (resolvedPlaybackTrack >= 0)
    {
        const int curMidiTrack = juce::jlimit(0, 15, audioEngine.getMpcPadMidiTrack());
        if (!audioEngine.getMpcPadSamplerForTrack(curMidiTrack).hasAnyCustomSamples())
        {
            audioEngine.setMpcPadMidiTrack(resolvedPlaybackTrack);
            activeAudioTrackIndex = resolvedPlaybackTrack;
        }
    }

    syncInspectorFromSelectedPad();
    syncHardwareLeds(true);
}

void MpcPadDeckComponent::savePadsToProjectState()
{
    savePadsToProjectState(nullptr);
}

void MpcPadDeckComponent::savePadsToProjectState(juce::UndoManager* undoManagerToUse)
{
    if (projectState == nullptr)
        return;

    const int activeCh = getActiveAudioMidiChannel();
    const auto& sampler = getActivePadSampler();

    // 1. Persist active track's per-track <TRACK>/<MPC_PADS> (preserving mpcKitName & mpcKitPath)
    if (!projectState->isTrackAudio(activeProjectTrackIndex))
    {
        auto trackNode = projectState->findTrackNode(activeProjectTrackIndex);
        if (trackNode.isValid())
        {
            std::array<mmg::MpcPadConfig, mmg::MpcPadSampler::numPads> padConfigs {};
            for (int i = 0; i < mmg::MpcPadSampler::numPads; ++i)
                padConfigs[(size_t)i] = sampler.getPadConfig(i);

            const juce::String existingKitName = trackNode.getProperty(Project::IDs::mpcKitName).toString();
            const juce::String existingKitPath = trackNode.getProperty(Project::IDs::mpcKitPath).toString();
            projectState->saveTrackMpcPads(activeProjectTrackIndex,
                                           padConfigs,
                                           existingKitName,
                                           existingKitPath,
                                           undoManagerToUse);
        }
    }

    // 2. Keep root <MPC_PADS> updated (playbackTrack, trackMuteMasks, active-track mirror)
    auto root = projectState->getState();
    auto padsNode = root.getChildWithName(Project::IDs::MPC_PADS);
    if (!padsNode.isValid())
    {
        if (undoManagerToUse != nullptr)
        {
            padsNode = juce::ValueTree(Project::IDs::MPC_PADS);
            root.addChild(padsNode, -1, undoManagerToUse);
        }
        else
        {
            padsNode = projectState->getMpcPadsNode();
        }
    }
    if (!padsNode.isValid())
        return;

    const int playbackTrackToSave = sampler.hasAnyCustomSamples()
        ? activeCh
        : audioEngine.getMpcPadPlaybackTrack();
    padsNode.setProperty(Project::IDs::playbackTrack, playbackTrackToSave, undoManagerToUse);
    juce::StringArray maskTokens;
    for (int t = 0; t < 16; ++t)
        maskTokens.add(juce::String((int)audioEngine.getMpcTrackPadMuteMask(t)));
    padsNode.setProperty(Project::IDs::trackMuteMasks, maskTokens.joinIntoString(","), undoManagerToUse);

    auto findOrCreatePadTree = [&padsNode, undoManagerToUse](int padIndex) -> juce::ValueTree
    {
        for (int c = 0; c < padsNode.getNumChildren(); ++c)
        {
            auto child = padsNode.getChild(c);
            if (child.hasType(Project::IDs::PAD) && (int)child.getProperty(Project::IDs::index, -1) == padIndex)
                return child;
        }
        juce::ValueTree created(Project::IDs::PAD);
        created.setProperty(Project::IDs::index, padIndex, nullptr);
        padsNode.addChild(created, -1, undoManagerToUse);
        return created;
    };

    for (int i = 0; i < mmg::MpcPadSampler::numPads; ++i)
    {
        const auto cfg = sampler.getPadConfig(i);
        auto padTree = findOrCreatePadTree(i);
        padTree.setProperty(Project::IDs::index, i, undoManagerToUse);
        padTree.setProperty(Project::IDs::name, cfg.name, undoManagerToUse);
        padTree.setProperty(Project::IDs::midiNote, cfg.midiNote, undoManagerToUse);
        padTree.setProperty(Project::IDs::keyCode, cfg.keyCode, undoManagerToUse);
        padTree.setProperty(Project::IDs::sourceType, (int)cfg.sourceType, undoManagerToUse);
        padTree.setProperty(Project::IDs::samplePath, cfg.samplePath, undoManagerToUse);
        padTree.setProperty(Project::IDs::instrumentId, cfg.instrumentId, undoManagerToUse);
        padTree.setProperty(Project::IDs::rootNote, cfg.rootNote, undoManagerToUse);
        padTree.setProperty(Project::IDs::volume, cfg.volume, undoManagerToUse);
        padTree.setProperty(Project::IDs::pan, cfg.pan, undoManagerToUse);
        padTree.setProperty(Project::IDs::tune, cfg.tuneSemitones, undoManagerToUse);
        if (std::abs(cfg.gainDb) > 1e-4f || padTree.hasProperty(Project::IDs::gainDb))
            padTree.setProperty(Project::IDs::gainDb, cfg.gainDb, undoManagerToUse);
        padTree.setProperty(Project::IDs::muteGroup, cfg.muteGroup, undoManagerToUse);
        padTree.setProperty(Project::IDs::playMode, (int)cfg.playMode, undoManagerToUse);
        padTree.setProperty(Project::IDs::polyphonyMode, (int)cfg.polyphonyMode, undoManagerToUse);
        padTree.setProperty(Project::IDs::padMuted, audioEngine.isMpcPadMutedForTrack(activeAudioTrackIndex, i), undoManagerToUse);
        padTree.setProperty(Project::IDs::reverse, cfg.reverse, undoManagerToUse);
        padTree.setProperty(Project::IDs::sliceStartSample, (juce::int64)cfg.sliceStartSample, undoManagerToUse);
        padTree.setProperty(Project::IDs::sliceEndSample, (juce::int64)cfg.sliceEndSample, undoManagerToUse);
        padTree.setProperty(Project::IDs::sampleStartFrac, cfg.sampleStartFrac, undoManagerToUse);
        padTree.setProperty(Project::IDs::sampleEndFrac, cfg.sampleEndFrac, undoManagerToUse);
        padTree.setProperty(Project::IDs::attackMs, cfg.attackMs, undoManagerToUse);
        padTree.setProperty(Project::IDs::decayMs, cfg.decayMs, undoManagerToUse);
        padTree.setProperty(Project::IDs::releaseMs, cfg.releaseMs, undoManagerToUse);
        padTree.setProperty(Project::IDs::filterCutoffHz, cfg.filterCutoffHz, undoManagerToUse);
        padTree.setProperty(Project::IDs::muteTarget0, cfg.muteTargets[0], undoManagerToUse);
        padTree.setProperty(Project::IDs::muteTarget1, cfg.muteTargets[1], undoManagerToUse);
        padTree.setProperty(Project::IDs::muteTarget2, cfg.muteTargets[2], undoManagerToUse);
        padTree.setProperty(Project::IDs::muteTarget3, cfg.muteTargets[3], undoManagerToUse);
    }
}

void MpcPadDeckComponent::showPadsViewAndRefresh(const juce::String& statusSummary)
{
    cancelKeyLearn();
    cancelMidiLearn();

    if (chopEditor != nullptr && chopEditor->isLazyChopActive())
        chopEditor->stopLazyChop(true);
    audioEngine.setMpcLazyChopMode(false);

    if (padMuteModeEnabled)
        setPadMuteMode(false);

    setChopViewVisible(false);
    syncInspectorFromSelectedPad();
    updateToggleStyles();
    syncHardwareLeds(true);

    for (int i = 0; i < mmg::MpcPadSampler::numPads; ++i)
    {
        if (getActivePadSampler().hasCustomSample(i))
            padFlash[(size_t)i] = juce::jmax(padFlash[(size_t)i], 0.65f);
    }

    if (statusSummary.isNotEmpty())
        setStatusText(statusSummary);

    if (isShowing())
        grabKeyboardFocus();

    repaint();
}

void MpcPadDeckComponent::showChopView()
{
    if (chopEditor == nullptr)
        return;

    if (padMuteModeEnabled)
        setPadMuteMode(false);

    if (chopEditor->isPoppedOut() && chopPopOutWindow != nullptr)
        chopPopOutWindow->toFront(true);
    else
        setChopViewVisible(true);
}

void MpcPadDeckComponent::openChopViewWithSharedSample(std::shared_ptr<const mmg::MpcPadSampleData> sample,
                                                       const std::vector<mmg::MpcChopSlice>& slices,
                                                       double hintBpm,
                                                       const juce::String& statusSummary)
{
    if (chopEditor == nullptr)
        return;

    if (padMuteModeEnabled)
        setPadMuteMode(false);

    chopEditor->loadSharedSampleWithSlices(std::move(sample), slices, hintBpm, statusSummary);

    if (chopEditor->isPoppedOut() && chopPopOutWindow != nullptr)
        chopPopOutWindow->toFront(true);
    else
        setChopViewVisible(true);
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
    const auto& sampler = getActivePadSampler();
    const auto cfg = sampler.getPadConfig(selectedPadIndex);
    updatingInspector = true;
    padVolumeSlider.setValue((double)cfg.volume * 100.0, juce::dontSendNotification);
    padPanSlider.setValue((double)cfg.pan * 100.0, juce::dontSendNotification);
    padTuneSlider.setValue((double)cfg.tuneSemitones, juce::dontSendNotification);

    const int mg = juce::jlimit(0, 32, cfg.muteGroup);
    if (mg > 8 && padMuteGroupCombo.indexOfItemId(1 + mg) < 0)
        padMuteGroupCombo.addItem("Choke G" + juce::String(mg), 1 + mg);
    padMuteGroupCombo.setSelectedId(1 + mg, juce::dontSendNotification);

    const bool isGated = (cfg.playMode == mmg::MpcPadPlayMode::NoteOn);
    padPlayModeButton.setButtonText(isGated ? "Hold" : "1-Shot");
    const bool isMono = (cfg.polyphonyMode == mmg::MpcPadPolyphonyMode::Mono);
    padPolyModeButton.setButtonText(isMono ? "Mono" : "Poly");
    padReverseButton.setToggleState(cfg.reverse, juce::dontSendNotification);
    updatingInspector = false;

    const bool hasCustom = sampler.hasCustomSample(selectedPadIndex);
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

    stylePill(padsViewButton, !showingChopView || (chopEditor && chopEditor->isPoppedOut()), AppColours::mpcAccent);
    stylePill(chopViewButton, showingChopView || (chopEditor && chopEditor->isPoppedOut()), AppColours::mpcAmber);
    stylePill(qwertyToggle, qwertyEnabled, AppColours::mpcAccent);
    stylePill(fullLevelToggle, fullLevelEnabled, AppColours::mpcAmber);
    stylePill(stepRecToggle, stepRecordEnabled, AppColours::error);
    stylePill(overdubToggle, overdubEnabled, AppColours::mpcAmber);
    stylePill(padMuteToggle, padMuteModeEnabled, AppColours::error);
    const bool nrActive = audioEngine.getMpcNoteRepeatEngine().isActive();
    const bool qEnabled = audioEngine.getMpcNoteRepeatEngine().isQuantizeEnabled();
    noteRepeatToggle.setToggleState(nrActive, juce::dontSendNotification);
    quantizeToggle.setToggleState(qEnabled, juce::dontSendNotification);
    stylePill(noteRepeatToggle, nrActive, AppColours::mpcAccent);
    stylePill(quantizeToggle, qEnabled, AppColours::success);

    static constexpr const char* kShort16Labels[4] = { "16L:V", "16L:T", "16L:D", "16L:F" };
    const int mIdx = juce::jlimit(0, 3, static_cast<int>(sixteenLevelMode));
    sixteenLevelModeButton.setButtonText(sixteenLevelEnabled ? kShort16Labels[mIdx] : "16L");
    stylePill(sixteenLevelModeButton, sixteenLevelEnabled, AppColours::secondary);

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

    const auto selCfg = getActivePadSampler().getPadConfig(selectedPadIndex);
    stylePill(padPlayModeButton, selCfg.playMode == mmg::MpcPadPlayMode::NoteOn, AppColours::mpcAccent);
    stylePill(padPolyModeButton, selCfg.polyphonyMode == mmg::MpcPadPolyphonyMode::Mono, AppColours::mpcAmber);
    stylePill(padReverseButton, selCfg.reverse, AppColours::secondary);
}

void MpcPadDeckComponent::setStatusText(const juce::String& text)
{
    statusText = text;
    listeners.call(&Listener::mpcPadStatusMessage, text);
    repaint();
}

void MpcPadDeckComponent::setRecordOverdubState(bool recActive, bool ovrActive, const juce::String& statusMsg)
{
    const bool nextRec = recActive;
    const bool nextOvr = ovrActive && !recActive;
    const bool willBeArmed = nextRec || nextOvr;
    if (!willBeArmed)
        finalizeAllRecordedHolds();

    stepRecordEnabled = nextRec;
    overdubEnabled = nextOvr;
    audioEngine.setRecordingArmed(willBeArmed);
    updateToggleStyles();
    syncHardwareLeds();
    if (statusMsg.isNotEmpty())
        setStatusText(statusMsg);
    listeners.call(&Listener::mpcPadRecordOverdubStateChanged, activeProjectTrackIndex, stepRecordEnabled, overdubEnabled);
}

void MpcPadDeckComponent::transportStateChanged(mmg::AudioEngine::TransportState newState)
{
    if (newState == mmg::AudioEngine::TransportState::Stopped)
        finalizeAllRecordedHolds();
    syncHardwareLeds();
}

void MpcPadDeckComponent::setChopViewVisible(bool showChop)
{
    if (chopEditor != nullptr && chopEditor->isPoppedOut())
    {
        showingChopView = false;
        if (showChop && chopPopOutWindow != nullptr)
            chopPopOutWindow->toFront(true);
    }
    else
    {
        showingChopView = showChop;
    }

    const bool showPadControls = !showingChopView;
    juce::Component* const padControls[] = {
        &midiInputSelector, &qwertyToggle, &fullLevelToggle,
        &stepRecToggle, &overdubToggle, &noteRepeatToggle, &noteRepeatDivCombo, &swingCombo,
        &padMuteToggle, &sixteenLevelModeButton, &quantizeToggle,
        &loadSampleButton, &keyLearnButton, &midiLearnButton, &clearPadButton,
        &padMuteGroupCombo, &padPlayModeButton, &padPolyModeButton, &padReverseButton,
        &padVolumeSlider, &padPanSlider, &padTuneSlider
    };
    for (auto* c : padControls)
        c->setVisible(showPadControls);

    if (chopEditor != nullptr && !chopEditor->isPoppedOut())
        chopEditor->setVisible(showingChopView);

    if (!showingChopView && isShowing())
        grabKeyboardFocus();

    updateToggleStyles();
    resized();
    repaint();
}

void MpcPadDeckComponent::setChopPoppedOut(bool popOut)
{
    if (chopEditor == nullptr)
        return;

    if (popOut)
    {
        if (chopEditor->isPoppedOut())
        {
            if (chopPopOutWindow != nullptr)
                chopPopOutWindow->toFront(true);
            return;
        }

        removeChildComponent(chopEditor.get());
        chopEditor->setPoppedOutState(true);

        if (chopPopOutWindow == nullptr)
        {
            chopPopOutWindow = std::make_unique<FloatingToolWindow>(
                "Apollo - Sample Chop Editor & Live Sampler",
                AppColours::surfaceSunken,
                chopEditor.get());
            chopPopOutWindow->onWindowClosed = [this]
            {
                setChopPoppedOut(false);
            };
            chopPopOutWindow->onKeyPressed = [this](const juce::KeyPress& key)
            {
                if (chopEditor != nullptr
                    && (key == juce::KeyPress::deleteKey || key == juce::KeyPress::backspaceKey))
                {
                    if (chopEditor->deleteSelectedSlice())
                        return true;
                }
                return handleKeyPress(key);
            };
            chopPopOutWindow->onKeyStateChanged = [this](bool)
            {
                releaseAnyReleasedQwertyKeys();
                return false;
            };
        }
        else
        {
            chopPopOutWindow->setContentNonOwned(chopEditor.get(), false);
        }

        chopEditor->setVisible(true);
        chopPopOutWindow->present(960, 580, this);
        // Switch docked deck back to 16 Pads so both Pads and big Waveform are visible side by side!
        setChopViewVisible(false);
    }
    else
    {
        if (!chopEditor->isPoppedOut())
            return;

        if (chopPopOutWindow != nullptr)
        {
            chopPopOutWindow->setVisible(false);
            chopPopOutWindow->clearContentComponent();
        }

        chopEditor->setPoppedOutState(false);
        addChildComponent(*chopEditor);
        setChopViewVisible(true);
    }
}

void MpcPadDeckComponent::openPadSampleInChopEditor(int padIndex)
{
    if (chopEditor == nullptr)
        return;

    auto sampleData = getActivePadSampler().getPadSampleData(padIndex);
    if (sampleData != nullptr)
        chopEditor->loadSharedSample(sampleData, 0.0, "Editing " + formatPadCode(padIndex, activeBankIndex) + " (" + sampleData->sampleName + ")");

    if (chopEditor->isPoppedOut() && chopPopOutWindow != nullptr)
        chopPopOutWindow->toFront(true);
    else
        setChopViewVisible(true);
}

bool MpcPadDeckComponent::hasAnyMutedPads() const
{
    for (int i = 0; i < mmg::MpcPadSampler::numPads; ++i)
        if (audioEngine.isMpcPadMutedForTrack(activeAudioTrackIndex, i))
            return true;
    return false;
}

void MpcPadDeckComponent::setPadMuteMode(bool enabled)
{
    padMuteModeEnabled = enabled;
    audioEngine.setMpcPadMuteMode(enabled);
    updateToggleStyles();
    syncHardwareLeds(true);
    setStatusText(enabled
        ? ("PAD MUTE MODE ON (" + activeTrackName + "): tap any pad to mute/unmute live (Green=Live, Red=Muted)")
        : "Pad Mute Mode OFF: normal pad performance");
    repaint();
}

void MpcPadDeckComponent::unmuteAllPads()
{
    audioEngine.setMpcTrackPadMuteMask(activeAudioTrackIndex, 0);
    auto& sampler = getActivePadSampler();
    for (int i = 0; i < mmg::MpcPadSampler::numPads; ++i)
        sampler.setPadMuted(i, false);
    savePadsToProjectState();
    syncHardwareLeds(true);
    setStatusText("All 16 pads unmuted on " + activeTrackName);
    repaint();
}

void MpcPadDeckComponent::releaseAnyReleasedQwertyKeys()
{
    for (int i = 0; i < mmg::MpcPadSampler::numPads; ++i)
    {
        const int keyCode = qwertyHeldKeyCodes[(size_t)i];
        if (keyCode != 0 && !juce::KeyPress::isKeyCurrentlyDown(keyCode))
        {
            qwertyHeldKeyCodes[(size_t)i] = 0;
            releasePadFromUI(i);
        }
    }
}

double MpcPadDeckComponent::computeCompensatedLiveBeat() const
{
    return juce::jmax(0.0, audioEngine.getLiveRecordBeatPosition());
}

double MpcPadDeckComponent::getStepRecordAnchorBeatFromHost() const
{
    double anchor = -1.0;
    const_cast<juce::ListenerList<Listener>&>(listeners).call([&anchor](Listener& l)
    {
        const double v = l.mpcPadRequestStepRecordAnchorBeat();
        if (v >= 0.0)
            anchor = v;
    });
    if (anchor >= 0.0)
        return anchor;

    const double bpm = juce::jmax(30.0, audioEngine.getNativeBpm());
    return juce::jmax(0.0, audioEngine.getPlaybackPosition() * (bpm / 60.0));
}

double MpcPadDeckComponent::getGridStepBeatsFromHost() const
{
    double step = 0.25;
    const_cast<juce::ListenerList<Listener>&>(listeners).call([&step](Listener& l)
    {
        const double v = l.mpcPadRequestGridStepBeats();
        if (v > 0.0)
            step = v;
    });
    return juce::jmax(1.0 / 32.0, step);
}

void MpcPadDeckComponent::beginRecordedHoldForPad(int padIndex, int sourcePad, int resolvedNote, int midiVel)
{
    if (padIndex < 0 || padIndex >= mmg::MpcPadSampler::numPads)
        return;

    const auto& sampler = getActivePadSampler();
    const auto srcCfg = (sourcePad >= 0 && sourcePad < mmg::MpcPadSampler::numPads)
        ? sampler.getPadConfig(sourcePad)
        : mmg::MpcPadConfig{};

    // Finish any currently held pad note that this pad chokes (shared Choke/Mute Group or Mute Target)
    // BEFORE capturing startBeat so Piano Roll notes end cleanly at the exact choke instant!
    for (int other = 0; other < mmg::MpcPadSampler::numPads; ++other)
    {
        if (other == padIndex || !activeRecordedPadHolds[(size_t)other].active)
            continue;
        const int otherSrc = activeRecordedPadHolds[(size_t)other].sourcePadIndex;
        if (otherSrc < 0 || otherSrc >= mmg::MpcPadSampler::numPads)
            continue;
        const bool sameGroup = (srcCfg.muteGroup > 0 && sampler.getPadConfig(otherSrc).muteGroup == srcCfg.muteGroup);
        bool targeted = false;
        for (int mt : srcCfg.muteTargets)
        {
            if (mt == otherSrc)
            {
                targeted = true;
                break;
            }
        }
        if (sameGroup || targeted)
            finishRecordedHoldForPad(other);
    }

    auto& hold = activeRecordedPadHolds[(size_t)padIndex];
    if (hold.active)
        finishRecordedHoldForPad(padIndex);

    const double bpm = juce::jmax(30.0, audioEngine.getNativeBpm());
    const double rate = juce::jmax(0.25, audioEngine.getPlaybackRateRatio());
    const double effectiveBpm = bpm * rate;
    const bool playing = audioEngine.isPlaying();
    auto& nr = audioEngine.getMpcNoteRepeatEngine();

    double startBeat = 0.0;
    if (playing)
    {
        const double rawBeat = computeCompensatedLiveBeat();
        startBeat = nr.isQuantizeEnabled()
            ? mmg::MpcNoteRepeatEngine::quantizeBeatWithSwing(rawBeat, nr.getDivision(), nr.getSwingPercent())
            : rawBeat;
    }
    else
    {
        startBeat = getStepRecordAnchorBeatFromHost();
    }

    double maxSliceBeats = 0.0;
    bool isGated = true;
    if (sourcePad >= 0 && sourcePad < mmg::MpcPadSampler::numPads)
    {
        if (sampler.hasCustomSample(sourcePad))
        {
            const double sliceSec = sampler.getPadSliceDurationSeconds(sourcePad);
            if (sliceSec > 0.0)
                maxSliceBeats = sliceSec * (effectiveBpm / 60.0);
            isGated = (srcCfg.playMode == mmg::MpcPadPlayMode::NoteOn);
        }
    }

    hold.active = true;
    hold.midiNote = juce::jlimit(0, 127, resolvedNote);
    hold.velocity = juce::jlimit(1, 127, midiVel);
    hold.sourcePadIndex = sourcePad;
    hold.startBeat = juce::jmax(0.0, startBeat);
    hold.pressWallSeconds = juce::Time::getMillisecondCounterHiRes() * 0.001;
    hold.maxDurationBeats = maxSliceBeats;
    hold.isGatedPlayMode = isGated;
    hold.startedWhilePlaying = playing;

    updateLiveRecordedHoldPreviews();
}

void MpcPadDeckComponent::finishRecordedHoldForPad(int padIndex)
{
    if (padIndex < 0 || padIndex >= mmg::MpcPadSampler::numPads)
        return;

    auto& hold = activeRecordedPadHolds[(size_t)padIndex];
    if (!hold.active)
        return;

    const double bpm = juce::jmax(30.0, audioEngine.getNativeBpm());
    const double rate = juce::jmax(0.25, audioEngine.getPlaybackRateRatio());
    const double nowWall = juce::Time::getMillisecondCounterHiRes() * 0.001;
    double rawHeldBeats = juce::jmax(0.0, (nowWall - hold.pressWallSeconds) * ((bpm * rate) / 60.0));

    if (hold.startedWhilePlaying && audioEngine.isPlaying())
    {
        const double curBeat = computeCompensatedLiveBeat();
        if (curBeat >= hold.startBeat)
            rawHeldBeats = curBeat - hold.startBeat;
    }

    const double stepBeats = getGridStepBeatsFromHost();
    const double finalBeats = mmg::MpcPadSampler::computeHeldRecordedDurationBeats(
        rawHeldBeats,
        stepBeats,
        hold.maxDurationBeats,
        hold.isGatedPlayMode);

    const int noteNum = hold.midiNote;
    const int vel = hold.velocity;
    const double startB = hold.startBeat;
    const bool advanceStopped = !hold.startedWhilePlaying;

    hold.active = false;
    updateLiveRecordedHoldPreviews();

    listeners.call(&Listener::mpcPadHeldNoteCommitted, noteNum, vel, startB, finalBeats, advanceStopped);
}

void MpcPadDeckComponent::beginRecordedHoldForExternalMidi(int midiNote, int midiVel)
{
    const int clampedNote = juce::jlimit(0, 127, midiNote);
    if (auto it = activeRecordedExternalMidiHolds.find(clampedNote); it != activeRecordedExternalMidiHolds.end() && it->second.active)
        finishRecordedHoldForExternalMidi(clampedNote);

    const double bpm = juce::jmax(30.0, audioEngine.getNativeBpm());
    const double rate = juce::jmax(0.25, audioEngine.getPlaybackRateRatio());
    const double effectiveBpm = bpm * rate;
    const bool playing = audioEngine.isPlaying();
    auto& nr = audioEngine.getMpcNoteRepeatEngine();

    double startBeat = 0.0;
    if (playing)
    {
        const double rawBeat = computeCompensatedLiveBeat();
        startBeat = nr.isQuantizeEnabled()
            ? mmg::MpcNoteRepeatEngine::quantizeBeatWithSwing(rawBeat, nr.getDivision(), nr.getSwingPercent())
            : rawBeat;
    }
    else
    {
        startBeat = getStepRecordAnchorBeatFromHost();
    }

    const auto& sampler = getActivePadSampler();
    const int kitTrack = audioEngine.getMpcPadPlaybackTrack();
    const bool sampleOnlyTrack = audioEngine.isTrackMpcSampleOnly(activeAudioTrackIndex);
    const int mappedPad = (sampleOnlyTrack || sampler.hasAnyCustomSamples() || (kitTrack >= 0 && kitTrack == activeAudioTrackIndex))
        ? sampler.findPadIndexForMidiNote(clampedNote)
        : -1;

    double maxSliceBeats = 0.0;
    bool isGated = true;
    if (mappedPad >= 0 && sampler.hasCustomSample(mappedPad))
    {
        const double sliceSec = sampler.getPadSliceDurationSeconds(mappedPad);
        if (sliceSec > 0.0)
            maxSliceBeats = sliceSec * (effectiveBpm / 60.0);
        isGated = (sampler.getPadConfig(mappedPad).playMode == mmg::MpcPadPlayMode::NoteOn);
    }

    ActiveRecordedHold hold;
    hold.active = true;
    hold.midiNote = clampedNote;
    hold.velocity = juce::jlimit(1, 127, midiVel);
    hold.sourcePadIndex = mappedPad;
    hold.startBeat = juce::jmax(0.0, startBeat);
    hold.pressWallSeconds = juce::Time::getMillisecondCounterHiRes() * 0.001;
    hold.maxDurationBeats = maxSliceBeats;
    hold.isGatedPlayMode = isGated;
    hold.startedWhilePlaying = playing;

    activeRecordedExternalMidiHolds[clampedNote] = hold;
    updateLiveRecordedHoldPreviews();
}

void MpcPadDeckComponent::finishRecordedHoldForExternalMidi(int midiNote)
{
    const int clampedNote = juce::jlimit(0, 127, midiNote);
    auto it = activeRecordedExternalMidiHolds.find(clampedNote);
    if (it == activeRecordedExternalMidiHolds.end() || !it->second.active)
        return;

    const auto hold = it->second;
    activeRecordedExternalMidiHolds.erase(it);

    const double bpm = juce::jmax(30.0, audioEngine.getNativeBpm());
    const double rate = juce::jmax(0.25, audioEngine.getPlaybackRateRatio());
    const double nowWall = juce::Time::getMillisecondCounterHiRes() * 0.001;
    double rawHeldBeats = juce::jmax(0.0, (nowWall - hold.pressWallSeconds) * ((bpm * rate) / 60.0));

    if (hold.startedWhilePlaying && audioEngine.isPlaying())
    {
        const double curBeat = computeCompensatedLiveBeat();
        if (curBeat >= hold.startBeat)
            rawHeldBeats = curBeat - hold.startBeat;
    }

    const double stepBeats = getGridStepBeatsFromHost();
    const double finalBeats = mmg::MpcPadSampler::computeHeldRecordedDurationBeats(
        rawHeldBeats,
        stepBeats,
        hold.maxDurationBeats,
        hold.isGatedPlayMode);

    updateLiveRecordedHoldPreviews();
    listeners.call(&Listener::mpcPadHeldNoteCommitted,
                   hold.midiNote,
                   hold.velocity,
                   hold.startBeat,
                   finalBeats,
                   !hold.startedWhilePlaying);
}

void MpcPadDeckComponent::finalizeAllRecordedHolds()
{
    for (int i = 0; i < mmg::MpcPadSampler::numPads; ++i)
    {
        if (activeRecordedPadHolds[(size_t)i].active)
            finishRecordedHoldForPad(i);
    }

    while (!activeRecordedExternalMidiHolds.empty())
        finishRecordedHoldForExternalMidi(activeRecordedExternalMidiHolds.begin()->first);

    if (hadLiveHoldPreviews)
    {
        hadLiveHoldPreviews = false;
        listeners.call(&Listener::mpcPadLiveHoldPreviewsChanged, std::vector<LiveRecordedHoldPreview>{});
    }
}

void MpcPadDeckComponent::updateLiveRecordedHoldPreviews()
{
    std::vector<LiveRecordedHoldPreview> previews;
    const double bpm = juce::jmax(30.0, audioEngine.getNativeBpm());
    const double rate = juce::jmax(0.25, audioEngine.getPlaybackRateRatio());
    const double nowWall = juce::Time::getMillisecondCounterHiRes() * 0.001;
    const bool playing = audioEngine.isPlaying();
    const double curBeat = playing ? computeCompensatedLiveBeat() : 0.0;
    const double stepBeats = getGridStepBeatsFromHost();

    std::vector<int> padsToAutoFinish;
    std::vector<int> extNotesToAutoFinish;

    auto collectHold = [&](const ActiveRecordedHold& h, int padOrNoteKey, bool isPad)
    {
        if (!h.active)
            return;

        // If transport stopped or looped backward mid-hold, finalize cleanly!
        if (h.startedWhilePlaying && (!playing || curBeat + 0.05 < h.startBeat))
        {
            if (isPad) padsToAutoFinish.push_back(padOrNoteKey);
            else extNotesToAutoFinish.push_back(padOrNoteKey);
            return;
        }

        double heldBeats = (h.startedWhilePlaying && playing && curBeat >= h.startBeat)
            ? (curBeat - h.startBeat)
            : juce::jmax(0.0, (nowWall - h.pressWallSeconds) * ((bpm * rate) / 60.0));

        const double visLen = mmg::MpcPadSampler::computeHeldRecordedDurationBeats(
            heldBeats,
            stepBeats,
            h.maxDurationBeats,
            h.isGatedPlayMode);
        previews.push_back({ h.midiNote, h.startBeat, visLen });
    };

    for (int i = 0; i < mmg::MpcPadSampler::numPads; ++i)
        collectHold(activeRecordedPadHolds[(size_t)i], i, true);
    for (const auto& [noteNum, hold] : activeRecordedExternalMidiHolds)
        collectHold(hold, noteNum, false);

    for (int p : padsToAutoFinish)
        finishRecordedHoldForPad(p);
    for (int n : extNotesToAutoFinish)
        finishRecordedHoldForExternalMidi(n);

    if (!previews.empty() || hadLiveHoldPreviews)
    {
        hadLiveHoldPreviews = !previews.empty();
        listeners.call(&Listener::mpcPadLiveHoldPreviewsChanged, previews);
    }
}

void MpcPadDeckComponent::syncHardwareLeds(bool forceFullRefresh)
{
    const bool lazyActive = (chopEditor != nullptr && chopEditor->isLazyChopActive());
    const int lazyAssigned = (chopEditor != nullptr) ? chopEditor->getLazyChopAssignedCount() : 0;
    const int targetPadForLeds = lazyActive
        ? juce::jlimit(0, mmg::MpcPadSampler::numPads - 1, lazyAssigned)
        : selectedPadIndex;
    audioEngine.syncMpcHardwareLeds(targetPadForLeds,
                                    stepRecordEnabled,
                                    midiLearnPadIndex,
                                    forceFullRefresh,
                                    overdubEnabled,
                                    lazyAssigned);
}

bool MpcPadDeckComponent::isNumLockOff() const
{
#if JUCE_WINDOWS
    return (GetKeyState(VK_NUMLOCK) & 0x0001) == 0;
#else
    return false;
#endif
}

void MpcPadDeckComponent::setArrangeSampleTrackActive(bool active) noexcept
{
    arrangeSampleTrackActive = active;
}

bool MpcPadDeckComponent::canAcceptKeyboardPadInput() const noexcept
{
    if (!qwertyEnabled || isTextEditorFocused())
        return false;

    return isShowing()
        || (chopPopOutWindow != nullptr && chopPopOutWindow->isVisible())
        || audioEngine.isRecordingArmed()
        || arrangeSampleTrackActive;
}

bool MpcPadDeckComponent::triggerTenKeyPadForTest(int padIndex, bool isPressed)
{
    if (padIndex < 0 || padIndex >= mmg::MpcPadSampler::numPads)
        return false;

    if (!isPressed)
    {
        if (!numpadPadHeld[(size_t)padIndex])
            return false;
        numpadPadHeld[(size_t)padIndex] = false;
        releasePadFromUI(padIndex);
        return true;
    }

    if (!canAcceptKeyboardPadInput() || keyLearnPadIndex >= 0)
        return false;

    if (numpadPadHeld[(size_t)padIndex])
        return true;

    numpadPadHeld[(size_t)padIndex] = true;
    const float vel = fullLevelEnabled ? (115.0f / 127.0f) : (98.0f / 127.0f);
    triggerPadFromUI(padIndex, vel, false);
    return true;
}

bool MpcPadDeckComponent::handleWindowsNumpadKeyEvent(unsigned int scanCode,
                                                      bool isExtended,
                                                      unsigned int virtualKey,
                                                      bool isKeyUp,
                                                      bool isAutoRepeat)
{
    const int padIdx = mmg::MpcPadSampler::findPadIndexForNumpadScanCode(scanCode, isExtended, virtualKey);

    // Always release a numpad pad that we triggered, even if NumLock/modifier/focus changed mid-hold,
    // while returning false so Windows key tracking never gets stuck.
    if (isKeyUp)
    {
        if (padIdx >= 0 && padIdx < mmg::MpcPadSampler::numPads && numpadPadHeld[(size_t)padIdx])
        {
            numpadPadHeld[(size_t)padIdx] = false;
            releasePadFromUI(padIdx);
        }
        return false;
    }

    if (padIdx < 0 || !canAcceptKeyboardPadInput() || keyLearnPadIndex >= 0 || !isNumLockOff())
        return false;

    if (juce::Component::getCurrentlyModalComponent() != nullptr)
        return false;

#if JUCE_WINDOWS
    if (!juce::Process::isForegroundProcess() || isTextEditorFocused())
        return false;

    // Ensure the active Win32 window and keyboard focus belong to our top-level JUCE window
    // (or the popped-out Sample Chop Editor window during Lazy Chop), so native File Open
    // dialogs, other pop-out FX/Mixer windows, and popup menus are NEVER hijacked.
    auto* topLevel = getTopLevelComponent();
    if (topLevel == nullptr)
        return false;

    HWND topHwnd = static_cast<HWND>(topLevel->getWindowHandle());
    HWND popOutHwnd = (chopPopOutWindow != nullptr && chopPopOutWindow->isVisible())
        ? static_cast<HWND>(chopPopOutWindow->getWindowHandle())
        : nullptr;
    HWND activeHwnd = GetActiveWindow();
    const bool inMain = (topHwnd != nullptr && activeHwnd == topHwnd);
    const bool inChopPopOut = (popOutHwnd != nullptr && activeHwnd == popOutHwnd);
    if (!inMain && !inChopPopOut)
        return false;

    HWND expectedRoot = inChopPopOut ? popOutHwnd : topHwnd;
    if (HWND focusedHwnd = GetFocus(); focusedHwnd != nullptr && focusedHwnd != expectedRoot && !IsChild(expectedRoot, focusedHwnd))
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

    // Swallow OS auto-repeat silently to prevent machine-gun pad retriggers
    if (isAutoRepeat)
        return true;

    numpadPadHeld[(size_t)padIdx] = true;
    const float vel = fullLevelEnabled ? (115.0f / 127.0f) : (98.0f / 127.0f);
    triggerPadFromUI(padIdx, vel, false);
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

void MpcPadDeckComponent::triggerPadFromUI(int padIndex, float velocity, bool autoReleaseTrackNote)
{
    if (padIndex < 0 || padIndex >= mmg::MpcPadSampler::numPads)
        return;

    // Priority 1: Lazy Chop active -> pad taps drop slice markers live!
    if (chopEditor != nullptr && chopEditor->isLazyChopActive())
    {
        chopEditor->handleLazyChopPadTap(padIndex);
        padFlash[(size_t)padIndex] = 1.0f;
        repaint();
        return;
    }

    // Priority 2: Live Pad Mute mode -> pad taps toggle per-track mute instead of triggering/recording
    if (padMuteModeEnabled)
    {
        const bool nextMuted = !audioEngine.isMpcPadMutedForTrack(activeAudioTrackIndex, padIndex);
        audioEngine.setMpcPadMutedForTrack(activeAudioTrackIndex, padIndex, nextMuted);
        if (nextMuted)
            finishRecordedHoldForPad(padIndex);
        savePadsToProjectState();
        syncHardwareLeds(true);
        setStatusText("Pad Mute (" + activeTrackName + "): " + formatPadCode(padIndex, activeBankIndex) + (nextMuted ? " MUTED" : " LIVE"));
        repaint();
        return;
    }

    int sourcePad = padIndex;
    int resolvedNote = 36;
    float effectiveVel = 0.9f;
    mmg::MpcVoiceOverride voiceOverride;
    bool useSixteenVel = false;
    audioEngine.resolveMpcPadPerformanceParams(padIndex,
                                               velocity,
                                               sourcePad,
                                               resolvedNote,
                                               effectiveVel,
                                               voiceOverride,
                                               useSixteenVel);

    if (!sixteenLevelEnabled)
        selectPad(padIndex);

    if (audioEngine.isMpcPadMutedForTrack(activeAudioTrackIndex, sourcePad))
    {
        repaint();
        return;
    }

    padFlash[(size_t)padIndex] = juce::jlimit(0.45f, 1.0f, effectiveVel);
    uiTriggeredLedFlash[(size_t)padIndex] = true;

    audioEngine.triggerMpcPad(padIndex, velocity, activeAudioTrackIndex, autoReleaseTrackNote);

    // When Note Repeat is active, the lock-free audio-thread FIFO records sample-accurate
    // repeat events (avoiding duplicate stamping here). Otherwise track Hold-to-Release duration!
    auto& nr = audioEngine.getMpcNoteRepeatEngine();
    if (isRecordingOrOverdubbing() && !nr.isActive())
    {
        const int midiVel = juce::jlimit(1, 127, (int)std::round(effectiveVel * 127.0f));
        beginRecordedHoldForPad(padIndex, sourcePad, resolvedNote, midiVel);
    }

    repaint();
}

void MpcPadDeckComponent::releasePadFromUI(int padIndex)
{
    if (padIndex < 0 || padIndex >= mmg::MpcPadSampler::numPads)
        return;

    uiTriggeredLedFlash[(size_t)padIndex] = false;
    audioEngine.releaseMpcPad(padIndex, activeAudioTrackIndex);
    finishRecordedHoldForPad(padIndex);
}

//==============================================================================
bool MpcPadDeckComponent::handleKeyPress(const juce::KeyPress& key)
{
    if (isTextEditorFocused())
        return false;

    if (keyLearnPadIndex >= 0)
    {
        if (!isShowing())
            return false;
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
            getActivePadSampler().setPadKeyCode(targetPad, code);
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
        if (!isShowing())
            return false;
        cancelMidiLearn();
        return true;
    }

    if (!canAcceptKeyboardPadInput() || key.getModifiers().isCommandDown() || key.getModifiers().isAltDown())
        return false;

    if (isReservedGlobalNavigationKey(key))
        return false;

    const int padIdx = getActivePadSampler().findPadIndexForKeyCode(key.getKeyCode());
    if (padIdx < 0)
        return false;

    // Ignore OS key-repeat while already held so Note Repeat rolls & Gate envelopes stay smooth
    if (qwertyHeldKeyCodes[(size_t)padIdx] != 0)
        return true;

    qwertyHeldKeyCodes[(size_t)padIdx] = key.getKeyCode();
    const float vel = fullLevelEnabled ? (115.0f / 127.0f) : (98.0f / 127.0f);
    triggerPadFromUI(padIdx, vel, false);
    return true;
}

bool MpcPadDeckComponent::keyPressed(const juce::KeyPress& key)
{
    return handleKeyPress(key);
}

bool MpcPadDeckComponent::keyStateChanged(bool /*isKeyDown*/)
{
    releaseAnyReleasedQwertyKeys();
    return false;
}

//==============================================================================
void MpcPadDeckComponent::hardwareMidiNoteReceived(int noteNumber, float velocity, bool isNoteOn)
{
    if (!isNoteOn)
    {
        finishRecordedHoldForExternalMidi(noteNumber);
        return;
    }

    if (midiLearnPadIndex >= 0)
    {
        if (!isShowing())
        {
            cancelMidiLearn();
            return;
        }
        const int targetPad = midiLearnPadIndex;
        getActivePadSampler().setPadMidiNote(targetPad, noteNumber);
        midiLearnPadIndex = -1;
        audioEngine.setMidiLearnActive(false);
        savePadsToProjectState();
        syncInspectorFromSelectedPad();

        // Audition & flash the newly learned pad
        padFlash[(size_t)targetPad] = 1.0f;
        uiTriggeredLedFlash[(size_t)targetPad] = true;
        syncHardwareLeds();
        audioEngine.triggerMpcPad(targetPad, juce::jlimit(0.25f, 1.0f, velocity), activeAudioTrackIndex, true);
        setStatusText("MIDI Learned " + formatPadCode(targetPad, activeBankIndex) + " -> " + formatMidiNoteShort(noteNumber));
        repaint();
        return;
    }

    const bool canHandleExternalMidi = isShowing()
        || (chopPopOutWindow != nullptr && chopPopOutWindow->isVisible())
        || audioEngine.isRecordingArmed()
        || arrangeSampleTrackActive
        || isRecordingOrOverdubbing();
    if (!canHandleExternalMidi)
        return;

    const int padIdx = getActivePadSampler().findPadIndexForMidiNote(noteNumber);
    if (padIdx >= 0)
    {
        padFlash[(size_t)padIdx] = juce::jlimit(0.45f, 1.0f, velocity);
        if (isShowing())
            repaint();
    }

    if (isRecordingOrOverdubbing())
    {
        const int midiVel = juce::jlimit(1, 127, (int)std::round(juce::jlimit(0.1f, 1.0f, velocity) * 127.0f));
        beginRecordedHoldForExternalMidi(noteNumber, midiVel);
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
    {
        finishRecordedHoldForPad(padIndex);
        return;
    }

    if (!sixteenLevelEnabled)
        selectPad(padIndex);
    padFlash[(size_t)padIndex] = juce::jlimit(0.45f, 1.0f, velocity);
    uiTriggeredLedFlash[(size_t)padIndex] = false;

    auto& nr = audioEngine.getMpcNoteRepeatEngine();
    if (isRecordingOrOverdubbing() && !nr.isActive())
    {
        const int sourcePad = sixteenLevelEnabled
            ? juce::jlimit(0, mmg::MpcPadSampler::numPads - 1, sixteenLevelPadIndex)
            : padIndex;
        const int midiVel = juce::jlimit(1, 127, (int)std::round(juce::jlimit(0.05f, 1.0f, velocity) * 127.0f));
        beginRecordedHoldForPad(padIndex, sourcePad, resolvedMidiNote, midiVel);
    }

    repaint(padGridBounds);
}

void MpcPadDeckComponent::mpcHardwareActionReceived(mmg::MpcHardwareAction action,
                                                    int value,
                                                    bool isPressed)
{
    using Action = mmg::MpcHardwareAction;

    if (action == Action::Shift)
    {
        syncHardwareLeds();
        return;
    }

    if (action == Action::NoteRepeat)
    {
        auto& nr = audioEngine.getMpcNoteRepeatEngine();
        cachedNoteRepeatActive = nr.isActive();
        updateToggleStyles();
        syncHardwareLeds();
        const auto divName = mmg::MpcNoteRepeatEngine::getDivisionDisplayName(nr.getDivision());
        if (nr.isLatched())
            setStatusText("Pad Note Repeat LATCH ON (" + divName + " | Sw " + juce::String((int)std::round(nr.getSwingPercent())) + "%)");
        else if (nr.isHeld())
            setStatusText("Pad Note Repeat HELD (" + divName + ")");
        else
            setStatusText("Pad Note Repeat OFF");
        return;
    }

    if (action == Action::TouchStripValue)
    {
        auto& nr = audioEngine.getMpcNoteRepeatEngine();
        if (nr.isActive())
        {
            const auto div = nr.getDivision();
            const int idx = static_cast<int>(div);
            if (idx != cachedNoteRepeatDivIndex)
            {
                cachedNoteRepeatDivIndex = idx;
                noteRepeatDivCombo.setSelectedId(idx + 1, juce::dontSendNotification);
            }
            setStatusText("Pad Touch Strip -> Repeat " + mmg::MpcNoteRepeatEngine::getDivisionDisplayName(div));
        }
        return;
    }

    if (action == Action::TouchStripTouch)
        return;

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
            setStatusText(fullLevelEnabled ? "Pad Full Level: ON (127)" : "Pad Full Level: OFF (Velocity / Aftertouch)");
            break;
        }
        case Action::SixteenLevel:
        {
            if (audioEngine.isMpcShiftHeld())
            {
                const int nextMode = (static_cast<int>(sixteenLevelMode) + 1) % 4;
                sixteenLevelMode = static_cast<mmg::MpcSixteenLevelMode>(nextMode);
                if (!sixteenLevelEnabled)
                {
                    sixteenLevelEnabled = true;
                    sixteenLevelPadIndex = selectedPadIndex;
                }
            }
            else
            {
                sixteenLevelEnabled = !sixteenLevelEnabled;
                if (sixteenLevelEnabled)
                    sixteenLevelPadIndex = selectedPadIndex;
            }
            audioEngine.setMpcSixteenLevelMode(sixteenLevelMode);
            audioEngine.setMpcSixteenLevelState(sixteenLevelEnabled, sixteenLevelPadIndex);
            updateToggleStyles();
            syncHardwareLeds();
            if (sixteenLevelEnabled)
            {
                const auto lockedCfg = getActivePadSampler().getPadConfig(sixteenLevelPadIndex);
                setStatusText("Pad 16 Level ON (" + mmg::AkaiMpcController::getSixteenLevelModeName(sixteenLevelMode)
                              + "): " + formatPadCode(sixteenLevelPadIndex, activeBankIndex) + " (" + lockedCfg.name + ")");
            }
            else
            {
                setStatusText("Pad 16 Level OFF: normal 16-pad kit mode");
            }
            repaint();
            break;
        }
        case Action::Quantize:
        {
            auto& nr = audioEngine.getMpcNoteRepeatEngine();
            if (audioEngine.isMpcShiftHeld())
            {
                listeners.call(&Listener::mpcQuantizeTrackRequested, nr.getDivision(), nr.getSwingPercent());
                setStatusText("Pad Timing Correct applied (" + mmg::MpcNoteRepeatEngine::getDivisionDisplayName(nr.getDivision())
                              + " | Sw " + juce::String((int)std::round(nr.getSwingPercent())) + "%)");
            }
            else
            {
                const bool nextQ = !nr.isQuantizeEnabled();
                nr.setQuantizeEnabled(nextQ);
                cachedQuantizeEnabled = nextQ;
                updateToggleStyles();
                syncHardwareLeds();
                setStatusText(nextQ
                    ? ("Pad Timing Correct ON (" + mmg::MpcNoteRepeatEngine::getDivisionDisplayName(nr.getDivision())
                       + " | Sw " + juce::String((int)std::round(nr.getSwingPercent())) + "%)")
                    : "Pad Timing Correct OFF");
            }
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
            setStatusText("Pad " + formatBankLabel(activeBankIndex) + " (" + stText + ")");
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
                setStatusText("Pad " + formatBankLabel(activeBankIndex) + " (" + stText + ")");
                repaint();
            }
            break;
        }
        case Action::Record:
        {
            const bool nextRec = !stepRecordEnabled;
            setRecordOverdubState(nextRec, false,
                nextRec ? "Pad Rec ON: pad hits & Note Repeat record into active track"
                        : "Pad Rec OFF");
            break;
        }
        case Action::Overdub:
        {
            const bool nextOvr = !overdubEnabled;
            setRecordOverdubState(false, nextOvr,
                nextOvr ? "Pad Overdub ON: layering new hits & Note Repeat over existing track"
                        : "Pad Overdub OFF");
            break;
        }
        case Action::Erase:
        {
            if (audioEngine.isMpcShiftHeld())
            {
                audioEngine.stopAllLiveNotes();
                setStatusText("Pad Shift+Erase: All Notes Off");
            }
            else
            {
                auto& sampler = getActivePadSampler();
                sampler.clearPadToTrackNote(selectedPadIndex);
                if (!sampler.hasAnyCustomSamples() && audioEngine.getMpcPadPlaybackTrack() == getActiveAudioMidiChannel())
                    audioEngine.setMpcPadPlaybackTrack(-1);
                savePadsToProjectState();
                syncInspectorFromSelectedPad();
                syncHardwareLeds();
                setStatusText("Pad Erase: Reset " + formatPadCode(selectedPadIndex, activeBankIndex) + " to track note");
                repaint();
            }
            break;
        }
        case Action::PadMute:
        {
            if (audioEngine.isMpcShiftHeld())
            {
                // AudioEngine authoritatively unmuted all pads if any were muted (value != 0)
                if (value != 0)
                {
                    savePadsToProjectState();
                    syncHardwareLeds(true);
                    setStatusText("All 16 pads unmuted");
                    repaint();
                }
            }
            else
            {
                // Authoritative state already toggled in AudioEngine::handleIncomingMidiMessage
                setPadMuteMode(audioEngine.isMpcPadMuteMode());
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
            setStatusText("Pad Locate: Playhead reset to 0.00s");
            break;
        case Action::Play:
            setStatusText("Pad Play / Pause");
            break;
        case Action::PlayStart:
            setStatusText("Pad Play From Start");
            break;
        case Action::Stop:
            setStatusText("Pad Stop");
            break;
        case Action::UnmappedButton:
            setStatusText("Pad Control Button #" + juce::String(value) + " (hardware control)");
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

void MpcPadDeckComponent::mpcPadMuteToggled(int padIndex, bool isMuted)
{
    if (padIndex < 0 || padIndex >= mmg::MpcPadSampler::numPads)
        return;
    if (isMuted)
        finishRecordedHoldForPad(padIndex);
    savePadsToProjectState();
    syncHardwareLeds(true);
    setStatusText("Pad Mute: " + formatPadCode(padIndex, activeBankIndex) + (isMuted ? " MUTED" : " LIVE"));
    repaint();
}

void MpcPadDeckComponent::mpcLazyChopPadTapped(int padIndex)
{
    if (chopEditor != nullptr)
        chopEditor->handleLazyChopPadTap(padIndex);
}

void MpcPadDeckComponent::timerCallback()
{
    bool needsRepaint = false;
    releaseAnyReleasedQwertyKeys();
    updateLiveRecordedHoldPreviews();
    auto& nr = audioEngine.getMpcNoteRepeatEngine();

    // Drain sample-accurate Note Repeat recorded events from lock-free audio-thread FIFO
    if (nr.getNumPendingRecordedEvents() > 0)
    {
        std::vector<mmg::MpcRecordedNoteEvent> batch;
        if (nr.drainRecordedEvents(batch) > 0)
            listeners.call(&Listener::mpcPadNotesBatchRecorded, batch, false);
    }

    // Consume audio-thread Note Repeat visual flash pulses & sync hardware state changes
    for (int i = 0; i < mmg::MpcPadSampler::numPads; ++i)
    {
        const float repVel = nr.consumeRepeatFlashVelocity(i);
        if (repVel > 0.01f)
        {
            padFlash[(size_t)i] = juce::jlimit(0.45f, 1.0f, repVel);
            uiTriggeredLedFlash[(size_t)i] = true;
            audioEngine.flashMpcHardwarePad(i, repVel, true);
            needsRepaint = true;
        }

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

    const int liveDiv = static_cast<int>(nr.getDivision());
    const bool liveNrActive = nr.isActive();
    const bool liveQuantize = nr.isQuantizeEnabled();
    if (liveDiv != cachedNoteRepeatDivIndex)
    {
        cachedNoteRepeatDivIndex = liveDiv;
        noteRepeatDivCombo.setSelectedId(liveDiv + 1, juce::dontSendNotification);
    }
    if (liveNrActive != cachedNoteRepeatActive || liveQuantize != cachedQuantizeEnabled)
    {
        cachedNoteRepeatActive = liveNrActive;
        cachedQuantizeEnabled = liveQuantize;
        updateToggleStyles();
    }

    const bool nowNumLockOff = isNumLockOff();
    if (nowNumLockOff != cachedNumLockOff)
    {
        cachedNumLockOff = nowNumLockOff;
        if (canAcceptKeyboardPadInput())
        {
            setStatusText(cachedNumLockOff
                ? "NumLock OFF: Ten-Key Numpad 16-Pad Mode ACTIVE (QWERTY keys still active)"
                : "NumLock ON: Ten-Key Numpad restored to numeric input");
        }
        if (isShowing())
            repaint();
    }

    if (++midiRefreshTickCounter >= 45) // ~1.5s hot-plug MIDI device poll
    {
        midiRefreshTickCounter = 0;
        audioEngine.refreshMidiInputDevices();
        if (isShowing())
            refreshMidiInputSelector();
    }

    if (needsRepaint && isShowing())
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
    if (showingChopView)
        return;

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
        if (mouseHeldPadIndex >= 0 && mouseHeldPadIndex != padIdx)
            releasePadFromUI(mouseHeldPadIndex);
        mouseHeldPadIndex = padIdx;
        triggerPadFromUI(padIdx, vel, false);
    }
}

void MpcPadDeckComponent::mouseUp(const juce::MouseEvent&)
{
    if (mouseHeldPadIndex >= 0)
    {
        const int releasedPad = mouseHeldPadIndex;
        mouseHeldPadIndex = -1;
        releasePadFromUI(releasedPad);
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
    const auto& activeSampler = getActivePadSampler();
    const auto cfg = activeSampler.getPadConfig(padIndex);

    menu.addSectionHeader(formatPadCode(padIndex) + " | " + cfg.name + " (" + formatMidiNoteShort(cfg.midiNote) + ")");
    menu.addItem(1, "Load Audio Sample (.wav/.aif/.flac)...");
    menu.addItem(4, activeSampler.hasCustomSample(padIndex)
                    ? "Edit / Chop Sample in Chop Editor..."
                    : "Open Sample Chop Editor & Live Sampler...");
    menu.addItem(2, "Load Pad Kit (.xpm)...");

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

    // Pad Playback & Choke Settings
    juce::PopupMenu modeMenu;
    modeMenu.addItem(40, "Play Mode: One-Shot", true, cfg.playMode == mmg::MpcPadPlayMode::OneShot);
    modeMenu.addItem(41, "Play Mode: Note-On (Gated)", true, cfg.playMode == mmg::MpcPadPlayMode::NoteOn);
    modeMenu.addSeparator();
    modeMenu.addItem(42, "Polyphony: Poly", true, cfg.polyphonyMode == mmg::MpcPadPolyphonyMode::Poly);
    modeMenu.addItem(43, "Polyphony: Mono (Self-Choke)", true, cfg.polyphonyMode == mmg::MpcPadPolyphonyMode::Mono);
    modeMenu.addSeparator();
    modeMenu.addItem(44, "Reverse Playback", true, cfg.reverse);
    modeMenu.addItem(45, "Mute Pad (" + activeTrackName + ")", true, audioEngine.isMpcPadMutedForTrack(activeAudioTrackIndex, padIndex));
    menu.addSubMenu("Pad Playback Mode", modeMenu);

    juce::PopupMenu mgMenu;
    mgMenu.addItem(300, "Off", true, cfg.muteGroup == 0);
    for (int g = 1; g <= 16; ++g)
        mgMenu.addItem(300 + g, "Group " + juce::String(g), true, cfg.muteGroup == g);
    menu.addSubMenu("Mute Group (" + (cfg.muteGroup > 0 ? ("Grp " + juce::String(cfg.muteGroup)) : juce::String("Off")) + ")", mgMenu);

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
    menu.addItem(3, "Export Pad Kit (.xpm)...", activeSampler.hasAnyCustomSamples());
    menu.addItem(30, "Reset Pad to Track Note", activeSampler.hasCustomSample(padIndex));
    menu.addItem(31, "Reset All 16 Pads to Defaults");

    juce::Component::SafePointer<MpcPadDeckComponent> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea({ screenPos.x, screenPos.y, 1, 1 }),
                       [safeThis, padIndex, menuIdToInst](int chosen)
                       {
                           if (safeThis == nullptr || chosen <= 0)
                               return;

                           auto& sampler = safeThis->getActivePadSampler();
                           const auto currentCfg = sampler.getPadConfig(padIndex);

                           if (chosen == 1)
                               safeThis->browseAndLoadSampleForPad(padIndex);
                           else if (chosen == 4)
                               safeThis->openPadSampleInChopEditor(padIndex);
                           else if (chosen == 2)
                               safeThis->browseAndLoadXpmKit();
                           else if (chosen == 3)
                               safeThis->browseAndExportXpmKit();
                           else if (chosen == 10)
                               safeThis->beginKeyLearn(padIndex);
                           else if (chosen == 11)
                               safeThis->beginMidiLearn(padIndex);
                           else if (chosen == 40 || chosen == 41)
                           {
                               sampler.setPadPlayMode(padIndex, chosen == 40 ? mmg::MpcPadPlayMode::OneShot : mmg::MpcPadPlayMode::NoteOn);
                               safeThis->savePadsToProjectState();
                               safeThis->syncInspectorFromSelectedPad();
                               safeThis->setStatusText(formatPadCode(padIndex, safeThis->activeBankIndex) + (chosen == 40 ? " -> One-Shot" : " -> Note-On (Gated)"));
                               safeThis->repaint();
                           }
                           else if (chosen == 42 || chosen == 43)
                           {
                               sampler.setPadPolyphonyMode(padIndex, chosen == 42 ? mmg::MpcPadPolyphonyMode::Poly : mmg::MpcPadPolyphonyMode::Mono);
                               safeThis->savePadsToProjectState();
                               safeThis->syncInspectorFromSelectedPad();
                               safeThis->setStatusText(formatPadCode(padIndex, safeThis->activeBankIndex) + (chosen == 42 ? " -> Poly" : " -> Mono"));
                               safeThis->repaint();
                           }
                           else if (chosen == 44)
                           {
                               sampler.setPadReverse(padIndex, !currentCfg.reverse);
                               safeThis->savePadsToProjectState();
                               safeThis->syncInspectorFromSelectedPad();
                               safeThis->setStatusText(formatPadCode(padIndex, safeThis->activeBankIndex) + (!currentCfg.reverse ? " -> Reverse ON" : " -> Reverse OFF"));
                               safeThis->repaint();
                           }
                           else if (chosen == 45)
                           {
                               const bool nextMuted = !safeThis->audioEngine.isMpcPadMutedForTrack(safeThis->activeAudioTrackIndex, padIndex);
                               safeThis->audioEngine.setMpcPadMutedForTrack(safeThis->activeAudioTrackIndex, padIndex, nextMuted);
                               if (nextMuted)
                                   safeThis->finishRecordedHoldForPad(padIndex);
                               safeThis->savePadsToProjectState();
                               safeThis->syncHardwareLeds();
                               safeThis->setStatusText(formatPadCode(padIndex, safeThis->activeBankIndex) + (nextMuted ? " -> Muted" : " -> Unmuted") + " (" + safeThis->activeTrackName + ")");
                               safeThis->repaint();
                           }
                           else if (chosen >= 300 && chosen <= 332)
                           {
                               const int mg = chosen - 300;
                               sampler.setPadMuteGroup(padIndex, mg);
                               safeThis->savePadsToProjectState();
                               safeThis->syncInspectorFromSelectedPad();
                               safeThis->setStatusText(formatPadCode(padIndex, safeThis->activeBankIndex)
                                                       + (mg > 0 ? (" -> Choke Group G" + juce::String(mg)) : " -> Choke Group Off"));
                               safeThis->repaint();
                           }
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
                               if (!sampler.hasAnyCustomSamples()
                                   && safeThis->audioEngine.getMpcPadPlaybackTrack() == safeThis->getActiveAudioMidiChannel())
                               {
                                   safeThis->audioEngine.setMpcPadPlaybackTrack(-1);
                               }
                               safeThis->savePadsToProjectState();
                               safeThis->syncInspectorFromSelectedPad();
                               safeThis->syncHardwareLeds();
                               safeThis->setStatusText("Reset " + formatPadCode(padIndex, safeThis->activeBankIndex) + " to track note");
                               safeThis->repaint();
                           }
                           else if (chosen == 31)
                           {
                               sampler.resetAllPadsToDefaults();
                               if (safeThis->audioEngine.getMpcPadPlaybackTrack() == safeThis->getActiveAudioMidiChannel())
                                   safeThis->audioEngine.setMpcPadPlaybackTrack(-1);
                               safeThis->updateActiveTrackKitMetadata({}, {});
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

void MpcPadDeckComponent::showXpmKitMenu()
{
    juce::PopupMenu menu;
    const bool hasSamples = getActivePadSampler().hasAnyCustomSamples();
    menu.addItem(1, "Save Current Pads as Reusable Kit / Instrument (.xpm)...", hasSamples);
    menu.addItem(2, "Load Pad Kit / Instrument (.xpm)...");

    const auto savedKits = mmg::MpcPadSampler::scanSavedUserKits();
    if (!savedKits.empty())
    {
        menu.addSeparator();
        juce::PopupMenu userKitsMenu;
        for (size_t i = 0; i < savedKits.size(); ++i)
            userKitsMenu.addItem(100 + (int)i, savedKits[i].getFileNameWithoutExtension());
        menu.addSubMenu("Saved User Kits (" + juce::String((int)savedKits.size()) + ")", userKitsMenu);
    }

    menu.addSeparator();
    menu.addItem(3, "Open User Kits Folder");

    juce::Component::SafePointer<MpcPadDeckComponent> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&loadXpmButton),
                       [safeThis, savedKits](int chosen)
                       {
                           if (safeThis == nullptr || chosen <= 0)
                               return;

                           if (chosen == 1)
                           {
                               safeThis->browseAndExportXpmKit();
                           }
                           else if (chosen == 2)
                           {
                               safeThis->browseAndLoadXpmKit();
                           }
                           else if (chosen == 3)
                           {
                               auto dir = mmg::MpcPadSampler::getDefaultUserKitsDirectory();
                               dir.createDirectory();
                               dir.revealToUser();
                           }
                           else if (chosen >= 100)
                           {
                               const size_t idx = (size_t)(chosen - 100);
                               if (idx < savedKits.size())
                                   safeThis->loadXpmKitFile(savedKits[idx]);
                           }
                       });
}

void MpcPadDeckComponent::browseAndLoadXpmKit()
{
    auto startDir = mmg::MpcPadSampler::getDefaultUserKitsDirectory();
    if (!startDir.isDirectory())
        startDir = juce::File::getSpecialLocation(juce::File::userHomeDirectory);

    activeFileChooser = std::make_unique<juce::FileChooser>(
        "Load Pad Kit Program (.xpm)",
        startDir,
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

void MpcPadDeckComponent::browseAndExportXpmKit(const juce::String& suggestedKitName)
{
    auto kitsRoot = mmg::MpcPadSampler::getDefaultUserKitsDirectory();
    kitsRoot.createDirectory();

    juce::String baseStem = suggestedKitName.trim();
    if (baseStem.isEmpty())
    {
        const auto pad0 = getActivePadSampler().getPadConfig(0);
        baseStem = pad0.name.upToLastOccurrenceOf(" #", false, false).trim();
    }
    baseStem = mmg::MpcSampleCaptureEngine::sanitizeFileStem(baseStem.isNotEmpty() ? baseStem : juce::String("apollo_chop_kit"));

    auto defaultFile = kitsRoot.getChildFile(baseStem).getChildFile(baseStem + ".xpm");
    const auto preCreatedDir = defaultFile.getParentDirectory();
    const bool createdSubdirNow = !preCreatedDir.isDirectory();
    if (createdSubdirNow)
        preCreatedDir.createDirectory();

    activeFileChooser = std::make_unique<juce::FileChooser>(
        "Save Reusable Sample Kit / Instrument (.xpm + bundled WAV)",
        defaultFile,
        "*.xpm");

    juce::Component::SafePointer<MpcPadDeckComponent> safeThis(this);
    activeFileChooser->launchAsync(juce::FileBrowserComponent::saveMode
                                       | juce::FileBrowserComponent::canSelectFiles
                                       | juce::FileBrowserComponent::warnAboutOverwriting,
                                   [safeThis, preCreatedDir, createdSubdirNow](const juce::FileChooser& chooser)
                                   {
                                       auto cleanupUnusedSubdir = [&]()
                                       {
                                           if (createdSubdirNow && preCreatedDir.isDirectory()
                                               && preCreatedDir.getNumberOfChildFiles(juce::File::findFilesAndDirectories) == 0)
                                           {
                                               preCreatedDir.deleteFile();
                                           }
                                       };

                                       if (safeThis == nullptr)
                                       {
                                           cleanupUnusedSubdir();
                                           return;
                                       }
                                       auto file = chooser.getResult();
                                       if (file == juce::File())
                                       {
                                           cleanupUnusedSubdir();
                                           return;
                                       }
                                       if (!file.hasFileExtension(".xpm"))
                                           file = file.withFileExtension(".xpm");
                                       const bool ok = safeThis->getActivePadSampler().exportXpmKit(file, file.getFileNameWithoutExtension(), true);
                                       cleanupUnusedSubdir();
                                       if (ok)
                                       {
                                           safeThis->updateActiveTrackKitMetadata(file.getFileNameWithoutExtension(),
                                                                                  file.getFullPathName());
                                           safeThis->savePadsToProjectState();
                                       }
                                       safeThis->setStatusText(ok
                                           ? ("Saved Kit Instrument: " + file.getFileNameWithoutExtension() + " (recall anytime from Track Dropdown -> Saved Sample Kits!)")
                                           : ("Failed to save XPM: " + file.getFileName()));
                                   });
}

void MpcPadDeckComponent::loadSampleFileForPad(int padIndex, const juce::File& file)
{
    const int targetCh = getActiveAudioMidiChannel();
    if (audioEngine.loadMpcPadSampleForTrack(targetCh, padIndex, file))
    {
        audioEngine.setMpcPadPlaybackTrack(targetCh);
        savePadsToProjectState();
        selectPad(padIndex);
        syncInspectorFromSelectedPad();
        syncHardwareLeds();
        padFlash[(size_t)padIndex] = 1.0f;
        uiTriggeredLedFlash[(size_t)padIndex] = true;
        audioEngine.triggerMpcPad(padIndex, 0.9f, targetCh);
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
    const int targetCh = getActiveAudioMidiChannel();
    // Library items may encode direct audio files as "sample:<fullPath>"
    if (instrumentId.startsWith("sample:"))
    {
        juce::File f(instrumentId.substring(7));
        if (f.existsAsFile())
        {
            if (audioEngine.loadMpcPadSampleForTrack(targetCh, padIndex, f, displayName))
            {
                audioEngine.setMpcPadPlaybackTrack(targetCh);
                savePadsToProjectState();
                selectPad(padIndex);
                syncInspectorFromSelectedPad();
                syncHardwareLeds();
                padFlash[(size_t)padIndex] = 1.0f;
                uiTriggeredLedFlash[(size_t)padIndex] = true;
                audioEngine.triggerMpcPad(padIndex, 0.9f, targetCh);
                setStatusText("Assigned " + displayName + " -> " + formatPadCode(padIndex, activeBankIndex));
                repaint();
                return;
            }
        }
    }

    if (audioEngine.loadMpcPadInstrumentForTrack(targetCh, padIndex, instrumentId))
    {
        audioEngine.setMpcPadPlaybackTrack(targetCh);
        savePadsToProjectState();
        selectPad(padIndex);
        syncInspectorFromSelectedPad();
        syncHardwareLeds();
        padFlash[(size_t)padIndex] = 1.0f;
        uiTriggeredLedFlash[(size_t)padIndex] = true;
        audioEngine.triggerMpcPad(padIndex, 0.9f, targetCh);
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
    // If currently focused track is an Audio track, ask host to allocate a new Sample Track FIRST
    // so we load the XPM kit directly into the new track's sampler without touching any prior kit.
    int targetCh = getActiveAudioMidiChannel();
    bool hostPrepared = false;
    if (projectState != nullptr && projectState->isTrackAudio(activeProjectTrackIndex))
    {
        int preparedCh = -1;
        listeners.call([&](Listener& l)
        {
            const int ch = l.mpcPrepareTrackForChopApply(xpmFile.getFileNameWithoutExtension(), true);
            if (ch >= 0)
                preparedCh = ch;
        });
        if (preparedCh >= 0)
        {
            targetCh = juce::jlimit(0, 15, preparedCh);
            hostPrepared = true;
        }
    }

    const auto res = audioEngine.loadMpcPadXpmKitForTrack(targetCh, xpmFile);
    if (res.success)
    {
        if (padMuteModeEnabled)
            setPadMuteMode(false);
        audioEngine.setMpcPadPlaybackTrack(targetCh);
        if (!hostPrepared)
            listeners.call(&Listener::mpcChopsAppliedToTrack, res.programName, false);
        const juce::String kitName = res.programName.trim().isNotEmpty()
            ? res.programName.trim()
            : xpmFile.getFileNameWithoutExtension().trim();
        updateActiveTrackKitMetadata(kitName, xpmFile.getFullPathName());
        savePadsToProjectState();
        syncInspectorFromSelectedPad();
        syncHardwareLeds(true);
        if (showingChopView && !(chopEditor != nullptr && chopEditor->isPoppedOut()))
            setChopViewVisible(false);
        if (isShowing())
            grabKeyboardFocus();
        const auto& activeSampler = getActivePadSampler();
        for (int i = 0; i < mmg::MpcPadSampler::numPads; ++i)
        {
            if (activeSampler.hasCustomSample(i))
                padFlash[(size_t)i] = 0.75f;
        }
        juce::String msg = "Loaded XPM: " + kitName + " (" + juce::String(res.padsLoaded) + " pads)";
        if (res.missingSamples > 0)
            msg += " | " + juce::String(res.missingSamples) + " missing";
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

    // Header row (title painted left, [Pads | Chop] + XPM right)
    auto headerRow = area.removeFromTop(24);
    loadXpmButton.setBounds(headerRow.removeFromRight(42).reduced(0, 1));
    headerRow.removeFromRight(3);
    chopViewButton.setBounds(headerRow.removeFromRight(44).reduced(0, 1));
    headerRow.removeFromRight(2);
    padsViewButton.setBounds(headerRow.removeFromRight(44).reduced(0, 1));
    area.removeFromTop(5);

    // If Chop view is active (docked), give the entire body below the header to MpcSampleChopComponent!
    if (showingChopView && chopEditor != nullptr && !chopEditor->isPoppedOut())
    {
        padGridBounds = {};
        inspectorBounds = {};
        for (auto& pb : padBounds)
            pb = {};
        chopEditor->setBounds(area);
        return;
    }

    // Routing row (MIDI In selector + Keys / Full / Rec / Ovr pills)
    auto routeRow = area.removeFromTop(24);
    overdubToggle.setBounds(routeRow.removeFromRight(34).reduced(1, 1));
    stepRecToggle.setBounds(routeRow.removeFromRight(34).reduced(1, 1));
    fullLevelToggle.setBounds(routeRow.removeFromRight(34).reduced(1, 1));
    qwertyToggle.setBounds(routeRow.removeFromRight(38).reduced(1, 1));
    routeRow.removeFromRight(4);
    midiInputSelector.setBounds(routeRow.reduced(0, 1));
    area.removeFromTop(4);

    // Performance row (Note Repeat, Division, Swing, Pad Mute, 16L Mode, Timing Correct)
    auto perfRow = area.removeFromTop(22);
    noteRepeatToggle.setBounds(perfRow.removeFromLeft(30).reduced(1, 1));
    perfRow.removeFromLeft(2);
    quantizeToggle.setBounds(perfRow.removeFromRight(28).reduced(1, 1));
    perfRow.removeFromRight(2);
    sixteenLevelModeButton.setBounds(perfRow.removeFromRight(42).reduced(1, 1));
    perfRow.removeFromRight(2);
    padMuteToggle.setBounds(perfRow.removeFromRight(38).reduced(1, 1));
    perfRow.removeFromRight(3);
    const int divW = juce::jmax(48, (perfRow.getWidth() - 2) / 2);
    noteRepeatDivCombo.setBounds(perfRow.removeFromLeft(divW).reduced(0, 1));
    perfRow.removeFromLeft(2);
    swingCombo.setBounds(perfRow.reduced(0, 1));
    area.removeFromTop(5);

    // Bottom selected-pad inspector (fixed height with comfortable breathing room)
    const int inspectorH = 146;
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

    insp.removeFromTop(4);
    auto voiceRow = insp.removeFromTop(20);
    const int grpW = juce::jmax(76, (voiceRow.getWidth() - 9) * 34 / 100);
    padMuteGroupCombo.setBounds(voiceRow.removeFromLeft(grpW));
    voiceRow.removeFromLeft(3);
    const int pillW = (voiceRow.getWidth() - 6) / 3;
    padPlayModeButton.setBounds(voiceRow.removeFromLeft(pillW));
    voiceRow.removeFromLeft(3);
    padPolyModeButton.setBounds(voiceRow.removeFromLeft(pillW));
    voiceRow.removeFromLeft(3);
    padReverseButton.setBounds(voiceRow);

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
    headerArea.removeFromRight(138); // Leave clean room for [Pads | Chop] + XPM buttons
    g.setColour(AppColours::textPrimary);
    g.setFont(juce::Font(juce::FontOptions(12.0f, juce::Font::bold)));
    g.drawText(showingChopView ? "SAMPLE CHOP" : "16-PAD DECK",
               headerArea.removeFromLeft(showingChopView ? 90 : 88),
               juce::Justification::centredLeft, false);

    if (!showingChopView)
    {
        auto bankBadge = headerArea.removeFromLeft(46).reduced(0, 3);
        g.setColour(AppColours::mpcAccent.withAlpha(0.18f));
        g.fillRoundedRectangle(bankBadge.toFloat(), 4.0f);
        g.setColour(AppColours::mpcAccent.withAlpha(0.75f));
        g.drawRoundedRectangle(bankBadge.toFloat(), 4.0f, 1.0f);
        g.setColour(AppColours::mpcAccentStrong);
        g.setFont(juce::Font(juce::FontOptions(8.8f, juce::Font::bold)));
        g.drawText(formatBankLabel(activeBankIndex), bankBadge, juce::Justification::centred, false);

        if (padMuteModeEnabled && headerArea.getWidth() >= 40)
        {
            headerArea.removeFromLeft(4);
            auto muteBadge = headerArea.removeFromLeft(40).reduced(0, 3);
            g.setColour(AppColours::error.withAlpha(0.28f));
            g.fillRoundedRectangle(muteBadge.toFloat(), 4.0f);
            g.setColour(AppColours::error);
            g.drawRoundedRectangle(muteBadge.toFloat(), 4.0f, 1.0f);
            g.setFont(juce::Font(juce::FontOptions(8.2f, juce::Font::bold)));
            g.drawText("MUTE", muteBadge, juce::Justification::centred, false);
        }
    }

    if (showingChopView && chopEditor != nullptr && !chopEditor->isPoppedOut())
        return;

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
    const auto& sampler = getActivePadSampler();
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

        const bool padMutedOnActiveTrack = audioEngine.isMpcPadMutedForTrack(activeAudioTrackIndex, i);

        // Rubberized pad body with live hit glow (or Live Pad Mute emerald/crimson status)
        juce::Colour padFill = AppColours::mpcControlRaised;
        if (padMuteModeEnabled)
        {
            ledColour = padMutedOnActiveTrack ? AppColours::error : AppColours::success;
            padFill = padMutedOnActiveTrack
                ? AppColours::surfaceSunken.interpolatedWith(AppColours::error, 0.16f)
                : AppColours::mpcControlRaised.interpolatedWith(AppColours::success, 0.18f);
        }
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

        // Bottom row inside pad: MIDI note (or 16-Level readout) left + Source/Mute tag right
        auto bottomRow = inner.removeFromBottom(12);
        const int bankOffset = mmg::AkaiMpcController::bankIndexToTransposeSemitones(activeBankIndex);
        const int displayNote = hasAudio
            ? cfg.midiNote
            : juce::jlimit(0, 127, cfg.midiNote + bankOffset);

        juce::String bottomLeftText;
        if (isMidiLearning)
        {
            bottomLeftText = "MIDI?";
        }
        else if (sixteenLevelEnabled)
        {
            switch (sixteenLevelMode)
            {
                case mmg::MpcSixteenLevelMode::Velocity:
                    bottomLeftText = "VEL " + juce::String((int)std::round(mmg::AkaiMpcController::computeSixteenLevelVelocity(i) * 127.0f));
                    break;
                case mmg::MpcSixteenLevelMode::Tune:
                {
                    const int st = (int)std::round(mmg::AkaiMpcController::computeSixteenLevelTuneSemitones(i));
                    bottomLeftText = (st >= 0 ? "+" : "") + juce::String(st) + "st";
                    break;
                }
                case mmg::MpcSixteenLevelMode::Decay:
                    bottomLeftText = juce::String((int)std::round(mmg::AkaiMpcController::computeSixteenLevelDecayMs(i))) + "ms";
                    break;
                case mmg::MpcSixteenLevelMode::Filter:
                {
                    const float hz = mmg::AkaiMpcController::computeSixteenLevelFilterCutoffHz(i);
                    bottomLeftText = (hz >= 1000.0f)
                        ? (juce::String(hz / 1000.0f, 1) + "k")
                        : (juce::String((int)std::round(hz)) + "Hz");
                    break;
                }
            }
        }
        else
        {
            bottomLeftText = formatMidiNoteShort(displayNote);
        }

        if (padMutedOnActiveTrack)
        {
            sourceTag = "MUTE";
            ledColour = AppColours::error.withAlpha(0.75f);
        }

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
        g.setColour(padMutedOnActiveTrack
                        ? AppColours::textDisabled
                        : (flash > 0.35f ? juce::Colours::white : AppColours::textPrimary));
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

        juce::String headerInfo = formatPadCode(selectedPadIndex, activeBankIndex) + " | " + selCfg.name
                                + "  (" + formatMidiNoteShort(selDisplayNote) + ")";
        g.setColour(AppColours::textPrimary);
        g.setFont(juce::Font(juce::FontOptions(11.0f, juce::Font::bold)));
        g.drawText(headerInfo, titleLine.removeFromLeft(titleLine.getWidth() - 74), juce::Justification::centredLeft, true);

        g.setColour(AppColours::textSecondary);
        g.setFont(juce::Font(juce::FontOptions(9.5f)));
        g.drawText(activeTrackName, titleLine, juce::Justification::centredRight, true);

        // Slider labels (aligned with resized() positions)
        insp.removeFromTop(22 + 4 + 20 + 4 + 5);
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
