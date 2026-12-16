/*
  ==============================================================================

    ArrangementView.cpp
    
    Implementation of the upgraded DAW Arrangement View:
    - Top DAW editing toolbar (Snap/Grid, Loop brace, Bar-range Regenerate, View toggle, Zoom)
    - Song section markers + draggable Loop/Selection brace + Timeline ruler
    - Hybrid MIDI Clip Blocks with mini-note silhouettes + expandable inline Piano Roll
    - Live per-track peak meter updates and drag-reorder / duplicate / color sync

  ==============================================================================
*/

#include "ArrangementView.h"
#include "../Theme/ColourScheme.h"
#include "../Theme/ThemeManager.h"
#include <cmath>
#include <limits>
#include <map>

namespace UI
{

namespace
{
double getProjectGenerationBpmOrFallback(Project::ProjectState* state, double fallback = 120.0) noexcept
{
    if (state != nullptr)
    {
        const auto genNode = state->getState().getChildWithName(Project::IDs::GENERATION);
        if (genNode.isValid() && genNode.hasProperty(Project::IDs::bpm))
        {
            const double genBpm = (double)genNode.getProperty(Project::IDs::bpm, fallback);
            if (genBpm > 0.0)
                return juce::jlimit(30.0, 300.0, genBpm);
        }
    }
    return fallback;
}

std::vector<CritiqueSectionSpec> buildDefaultStudioSections(int totalBars)
{
    std::vector<CritiqueSectionSpec> sections;
    const int bars = juce::jmax(4, totalBars);
    if (bars <= 16)
    {
        sections.push_back({ "Intro", 1, juce::jmin(4, bars), "intro" });
        if (bars > 4)
            sections.push_back({ "Verse 1", 5, juce::jmin(8, bars), "verse" });
        if (bars > 8)
            sections.push_back({ "Chorus 1", 9, juce::jmin(12, bars), "chorus" });
        if (bars > 12)
            sections.push_back({ "Outro", 13, bars, "outro" });
        return sections;
    }

    if (bars <= 48)
    {
        const int introEnd = 4;
        const int outroStart = juce::jmax(introEnd + 4, bars - 3);
        const int bodyBars = juce::jmax(8, outroStart - 1 - introEnd);
        const int bridgeLen = (bars >= 24) ? 4 : 0;
        const int coreBars = juce::jmax(8, bodyBars - bridgeLen);
        const int v1 = juce::jmax(4, (coreBars / 3 / 4) * 4);
        const int c1 = juce::jmax(4, ((coreBars - v1) / 2 / 4) * 4);
        int cur = 1;
        sections.push_back({ "Intro", cur, introEnd, "intro" });
        cur = introEnd + 1;
        if (cur < outroStart)
        {
            const int e = juce::jmin(outroStart - 1, cur + v1 - 1);
            sections.push_back({ "Verse 1", cur, e, "verse" });
            cur = e + 1;
        }
        if (cur < outroStart)
        {
            const int e = juce::jmin(outroStart - 1, cur + c1 - 1);
            sections.push_back({ "Chorus 1", cur, e, "chorus" });
            cur = e + 1;
        }
        if (bridgeLen > 0 && cur < outroStart)
        {
            const int e = juce::jmin(outroStart - 1, cur + bridgeLen - 1);
            sections.push_back({ "Bridge", cur, e, "bridge" });
            cur = e + 1;
        }
        if (cur < outroStart)
        {
            sections.push_back({ "Chorus 2", cur, outroStart - 1, "chorus" });
        }
        if (outroStart <= bars)
            sections.push_back({ "Outro", outroStart, bars, "outro" });
        return sections;
    }

    const int introLen = 4;
    const int outroLen = 4;
    const int preLen = 4;
    const int bridgeLen = 8;
    const int soloLen = (bars >= 52) ? 8 : 0;
    const int remaining = juce::jmax(16, bars - introLen - outroLen - preLen - bridgeLen - soloLen);
    const int v1Len = juce::jmax(8, (remaining * 22 / 100 / 4) * 4);
    const int c1Len = juce::jmax(8, (remaining * 22 / 100 / 4) * 4);
    const int v2Len = juce::jmax(8, (remaining * 22 / 100 / 4) * 4);
    const int c2Len = juce::jmax(8, (remaining * 16 / 100 / 4) * 4);
    const int fcLen = juce::jmax(8, remaining - v1Len - c1Len - v2Len - c2Len);

    int cur = 1;
    auto pushSec = [&](const juce::String& name, int len, const juce::String& st) {
        if (len <= 0 || cur > bars)
            return;
        const int endBar = juce::jmin(bars, cur + len - 1);
        sections.push_back({ name, cur, endBar, st });
        cur = endBar + 1;
    };
    pushSec("Intro", introLen, "intro");
    pushSec("Verse 1", v1Len, "verse");
    pushSec("Pre-Chorus", preLen, "pre_chorus");
    pushSec("Chorus 1", c1Len, "chorus");
    pushSec("Verse 2", v2Len, "verse");
    pushSec("Chorus 2", c2Len, "chorus");
    pushSec("Bridge", bridgeLen, "bridge");
    if (soloLen > 0)
        pushSec("Solo", soloLen, "solo");
    pushSec("Final Chorus", fcLen, "chorus");
    if (cur <= bars)
        sections.push_back({ "Outro", cur, bars, "outro" });
    return sections;
}
} // namespace

//==============================================================================
// AudioWaveformPeakCache
//==============================================================================

const AudioWaveformPeakCache::PeakEnvelope* AudioWaveformPeakCache::getOrCompute(
    int audioTrackId,
    const juce::String& clipId,
    const juce::String& filePath,
    mmg::AudioEngine& engine)
{
    std::string key;
    if (filePath.isNotEmpty())
    {
        juce::File f(filePath);
        key = f.getFullPathName().toLowerCase().toStdString();
        if (f.existsAsFile())
            key += "|" + std::to_string(f.getSize()) + "|" + std::to_string(f.getLastModificationTime().toMilliseconds());
    }
    else if (clipId.isNotEmpty())
    {
        key = "clip:" + clipId.toStdString();
    }
    else
    {
        return nullptr;
    }

    if (auto it = cache.find(key); it != cache.end())
        return &it->second;

    PeakEnvelope env;
    mmg::AudioTrackEngine::DecodedClipView view;
    if (audioTrackId > 0 && engine.getAudioTrackEngine().getClipDecodedView(audioTrackId, clipId, view)
        && view.buffer && view.numSamples > 0 && view.sampleRate > 0.0)
    {
        env.sampleRate = view.sampleRate;
        env.durationSeconds = static_cast<double>(view.numSamples) / view.sampleRate;
        env.isStereo = (view.sourceChannels >= 2 && view.buffer->getNumChannels() >= 2);
        const int numBins = juce::jlimit(256, 8192, static_cast<int>(std::round(env.durationSeconds * 120.0)));
        env.ch0.resize((size_t)numBins, { 0.0f, 0.0f });
        if (env.isStereo)
            env.ch1.resize((size_t)numBins, { 0.0f, 0.0f });

        const float* p0 = view.buffer->getReadPointer(0);
        const float* p1 = env.isStereo ? view.buffer->getReadPointer(1) : nullptr;
        const double samplesPerBin = static_cast<double>(view.numSamples) / static_cast<double>(numBins);

        for (int b = 0; b < numBins; ++b)
        {
            const int s0 = juce::jlimit(0, view.numSamples - 1, static_cast<int>(std::floor(b * samplesPerBin)));
            const int s1 = juce::jlimit(s0 + 1, view.numSamples, static_cast<int>(std::ceil((b + 1) * samplesPerBin)));
            float mn0 = 0.0f, mx0 = 0.0f;
            float mn1 = 0.0f, mx1 = 0.0f;
            for (int i = s0; i < s1; ++i)
            {
                const float v0 = p0[i];
                if (v0 < mn0) mn0 = v0;
                if (v0 > mx0) mx0 = v0;
                if (p1 != nullptr)
                {
                    const float v1 = p1[i];
                    if (v1 < mn1) mn1 = v1;
                    if (v1 > mx1) mx1 = v1;
                }
            }
            env.ch0[(size_t)b] = { mn0, mx0 };
            if (env.isStereo)
                env.ch1[(size_t)b] = { mn1, mx1 };
        }
    }
    else if (filePath.isNotEmpty() && juce::File::isAbsolutePath(filePath))
    {
        juce::File file(filePath);
        if (file.existsAsFile())
        {
            std::unique_ptr<juce::AudioFormatReader> reader(engine.getAudioFormatManager().createReaderFor(file));
            if (reader != nullptr && reader->lengthInSamples > 0 && reader->sampleRate > 0.0)
            {
                env.sampleRate = reader->sampleRate;
                env.durationSeconds = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
                env.isStereo = (reader->numChannels >= 2);
                const int numBins = juce::jlimit(256, 4096, static_cast<int>(std::round(env.durationSeconds * 80.0)));
                env.ch0.resize((size_t)numBins, { 0.0f, 0.0f });
                if (env.isStereo)
                    env.ch1.resize((size_t)numBins, { 0.0f, 0.0f });

                const int64_t totalSamples = reader->lengthInSamples;
                const int chunkSamples = 32768;
                juce::AudioBuffer<float> chunk(env.isStereo ? 2 : 1, chunkSamples);
                const double binsPerSample = static_cast<double>(numBins) / static_cast<double>(totalSamples);

                for (int64_t pos = 0; pos < totalSamples; pos += chunkSamples)
                {
                    const int n = static_cast<int>(juce::jmin<int64_t>(chunkSamples, totalSamples - pos));
                    reader->read(&chunk, 0, n, pos, true, env.isStereo);
                    const float* p0 = chunk.getReadPointer(0);
                    const float* p1 = env.isStereo ? chunk.getReadPointer(1) : nullptr;
                    for (int i = 0; i < n; ++i)
                    {
                        const int b = juce::jlimit(0, numBins - 1, static_cast<int>((pos + i) * binsPerSample));
                        auto& r0 = env.ch0[(size_t)b];
                        if (p0[i] < r0.first) r0.first = p0[i];
                        if (p0[i] > r0.second) r0.second = p0[i];
                        if (p1 != nullptr)
                        {
                            auto& r1 = env.ch1[(size_t)b];
                            if (p1[i] < r1.first) r1.first = p1[i];
                            if (p1[i] > r1.second) r1.second = p1[i];
                        }
                    }
                }
            }
        }
    }

    if (env.ch0.empty())
        return nullptr;

    auto [it, _] = cache.emplace(std::move(key), std::move(env));
    return &it->second;
}

void AudioWaveformPeakCache::clear()
{
    cache.clear();
}

//==============================================================================
// TrackLaneContent - Hybrid MIDI Clip Blocks <-> Expandable Inline Piano Roll
//                    & Interactive Audio Waveform Clips + Expanded Audio Strip
//==============================================================================

TrackLaneContent::TrackLaneContent(int index, mmg::AudioEngine& engine, AudioWaveformPeakCache* peakCache)
    : trackIndex(index), audioEngine(engine), waveformCache(peakCache)
{
    setWantsKeyboardFocus(true);

    pianoRoll = std::make_unique<PianoRollComponent>(engine);
    pianoRoll->soloTrack(trackIndex);
    pianoRoll->setEmbeddedMode(true);
    pianoRoll->setMinimumDuration(600.0);
    pianoRoll->addListener(this);
    pianoRoll->setVisible(false);  // Collapsed by default: Hybrid MIDI Clip Blocks
    addChildComponent(*pianoRoll);

    setupAudioControlsStrip();
}

TrackLaneContent::~TrackLaneContent()
{
    if (pianoRoll)
        pianoRoll->removeListener(this);
}

void TrackLaneContent::setupAudioControlsStrip()
{
    trimLabel.setFont(juce::Font(11.0f, juce::Font::bold));
    trimLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    trimLabel.setJustificationType(juce::Justification::centredRight);
    addChildComponent(trimLabel);

    trimSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    trimSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 52, 20);
    trimSlider.setRange(-24.0, 24.0, 0.5);
    trimSlider.setValue(0.0, juce::dontSendNotification);
    trimSlider.setDoubleClickReturnValue(true, 0.0);
    trimSlider.setTextValueSuffix(" dB");
    trimSlider.setColour(juce::Slider::trackColourId, juce::Colour(0xFF2196F3));
    trimSlider.setColour(juce::Slider::thumbColourId, juce::Colour(0xFF90CAF9));
    trimSlider.setTooltip("Audio Track Input Trim (-24 to +24 dB, double-click to reset)");
    trimSlider.onValueChange = [this]() {
        if (syncingAudioControls || projectState == nullptr)
            return;
        projectState->setAudioTrackParam(trackIndex, Project::IDs::inputTrimDb, (float)trimSlider.getValue());
    };
    addChildComponent(trimSlider);

    hpfLabel.setFont(juce::Font(11.0f, juce::Font::bold));
    hpfLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    hpfLabel.setJustificationType(juce::Justification::centredRight);
    addChildComponent(hpfLabel);

    hpfCombo.addItem("Off", 1);
    hpfCombo.addItem("80 Hz", 2);
    hpfCombo.addItem("120 Hz", 3);
    hpfCombo.setSelectedId(1, juce::dontSendNotification);
    hpfCombo.setTooltip("2nd-Order Butterworth High-Pass Filter (Off / 80 Hz / 120 Hz)");
    hpfCombo.onChange = [this]() {
        if (syncingAudioControls || projectState == nullptr)
            return;
        const int mode = juce::jlimit(0, 2, hpfCombo.getSelectedId() - 1);
        projectState->setAudioTrackParam(trackIndex, Project::IDs::hpfMode, mode);
    };
    addChildComponent(hpfCombo);

    phaseButton.setClickingTogglesState(true);
    phaseButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    phaseButton.setColour(juce::TextButton::buttonOnColourId, AppColours::warning);
    phaseButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    phaseButton.setColour(juce::TextButton::textColourOnId, juce::Colours::black);
    phaseButton.setTooltip("Invert polarity / phase (180 deg)");
    phaseButton.onClick = [this]() {
        if (syncingAudioControls || projectState == nullptr)
            return;
        projectState->setAudioTrackParam(trackIndex, Project::IDs::phaseInvert, phaseButton.getToggleState());
    };
    addChildComponent(phaseButton);

    monitorLabel.setFont(juce::Font(11.0f, juce::Font::bold));
    monitorLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    monitorLabel.setJustificationType(juce::Justification::centredRight);
    addChildComponent(monitorLabel);

    monitorCombo.addItem("Off", 1);
    monitorCombo.addItem("Auto", 2);
    monitorCombo.addItem("In", 3);
    monitorCombo.setSelectedId(2, juce::dontSendNotification);
    monitorCombo.setTooltip("Input Monitor Mode (Off / Auto when armed & stopped or recording / Always In)");
    monitorCombo.onChange = [this]() {
        if (syncingAudioControls || projectState == nullptr)
            return;
        const int mode = juce::jlimit(0, 2, monitorCombo.getSelectedId() - 1);
        projectState->setAudioTrackParam(trackIndex, Project::IDs::monitorMode, mode);
        if (onMonitorModeChangedFromStrip)
            onMonitorModeChangedFromStrip(trackIndex, mode);
    };
    addChildComponent(monitorCombo);
}

void TrackLaneContent::syncAudioControlsFromProject()
{
    if (projectState == nullptr || trackType != TrackType::Audio)
        return;

    auto trackNode = projectState->findTrackNode(trackIndex);
    if (!trackNode.isValid())
        return;

    juce::ScopedValueSetter<bool> guard(syncingAudioControls, true);
    trimSlider.setValue((double)trackNode.getProperty(Project::IDs::inputTrimDb, 0.0f), juce::dontSendNotification);
    const int hpf = juce::jlimit(0, 2, (int)trackNode.getProperty(Project::IDs::hpfMode, 0));
    hpfCombo.setSelectedId(hpf + 1, juce::dontSendNotification);
    phaseButton.setToggleState((bool)trackNode.getProperty(Project::IDs::phaseInvert, false), juce::dontSendNotification);
    const int mon = juce::jlimit(0, 2, (int)trackNode.getProperty(Project::IDs::monitorMode, 1));
    monitorCombo.setSelectedId(mon + 1, juce::dontSendNotification);
}

void TrackLaneContent::layoutAudioControlsStrip()
{
    const bool showStrip = (expanded && trackType == TrackType::Audio);
    trimLabel.setVisible(showStrip);
    trimSlider.setVisible(showStrip);
    hpfLabel.setVisible(showStrip);
    hpfCombo.setVisible(showStrip);
    phaseButton.setVisible(showStrip);
    monitorLabel.setVisible(showStrip);
    monitorCombo.setVisible(showStrip);

    if (!showStrip)
        return;

    const int stripX = juce::jmax(0, viewportVisibleX);
    const int stripW = juce::jmin(getWidth() - stripX, juce::jmax(520, viewportVisibleW));
    auto strip = juce::Rectangle<int>(stripX, 0, stripW, kAudioControlsStripHeight).reduced(8, 6);

    trimLabel.setBounds(strip.removeFromLeft(34));
    strip.removeFromLeft(4);
    trimSlider.setBounds(strip.removeFromLeft(166));
    strip.removeFromLeft(12);
    hpfLabel.setBounds(strip.removeFromLeft(30));
    strip.removeFromLeft(4);
    hpfCombo.setBounds(strip.removeFromLeft(78));
    strip.removeFromLeft(12);
    phaseButton.setBounds(strip.removeFromLeft(68));
    strip.removeFromLeft(12);
    monitorLabel.setBounds(strip.removeFromLeft(48));
    strip.removeFromLeft(4);
    monitorCombo.setBounds(strip.removeFromLeft(76));
}

void TrackLaneContent::setViewportVisibleHorizontalRange(int viewX, int viewW)
{
    viewportVisibleX = juce::jmax(0, viewX);
    viewportVisibleW = juce::jmax(200, viewW);
    if (expanded && trackType == TrackType::Audio)
        layoutAudioControlsStrip();
}

void TrackLaneContent::setSelectedClipId(const juce::String& clipId)
{
    if (selectedClipId != clipId)
    {
        selectedClipId = clipId;
        repaint();
    }
}

void TrackLaneContent::setSelectedMidiClipId(const juce::String& clipId)
{
    if (selectedMidiClipId != clipId)
    {
        selectedMidiClipId = clipId;
        repaint();
    }
}

juce::Rectangle<float> TrackLaneContent::getMidiClipRectForData(const Project::MidiClipData& clip,
                                                                double deltaBeats) const
{
    const double bpm = (currentBPM > 0)
        ? static_cast<double>(currentBPM)
        : getProjectGenerationBpmOrFallback(projectState, 120.0);
    const double secondsPerBeat = 60.0 / juce::jmax(40.0, bpm);
    const float pixelsPerSecond = 100.0f * hZoom;
    const double sBeats = juce::jmax(0.0, clip.startBeats + deltaBeats);
    const double eBeats = juce::jmax(sBeats + 0.25, clip.endBeats + deltaBeats);
    const float x1 = static_cast<float>(sBeats * secondsPerBeat * pixelsPerSecond) + 1.0f;
    const float x2 = static_cast<float>(eBeats * secondsPerBeat * pixelsPerSecond) - 1.0f;
    return juce::Rectangle<float>(x1,
                                  5.0f,
                                  juce::jmax(18.0f, x2 - x1),
                                  juce::jmax(20.0f, static_cast<float>(getHeight()) - 11.0f));
}

TrackLaneContent::MidiClipHit TrackLaneContent::hitTestMidiClip(juce::Point<float> pos) const
{
    MidiClipHit hit;
    if (trackType == TrackType::Audio || expanded || projectState == nullptr)
        return hit;

    const auto clips = projectState->getMidiClipsForTrack(trackIndex);
    for (int i = static_cast<int>(clips.size()) - 1; i >= 0; --i)
    {
        const auto& clip = clips[static_cast<size_t>(i)];
        const double previewDelta = (isDraggingMidiClip && midiDragExceededDeadzone && clip.clipId == draggingMidiClipId)
            ? midiDragPreviewDeltaBeats
            : 0.0;
        const auto rect = getMidiClipRectForData(clip, previewDelta);
        if (rect.contains(pos))
        {
            hit.clipId = clip.clipId;
            hit.clip = clip;
            hit.rect = rect;
            hit.inHeader = (pos.y <= rect.getY() + 20.0f);
            return hit;
        }
    }
    return hit;
}

juce::Rectangle<float> TrackLaneContent::getMidiClipRectForTest(const juce::String& clipId) const
{
    if (projectState == nullptr || clipId.isEmpty())
        return {};
    const auto clips = projectState->getMidiClipsForTrack(trackIndex);
    for (const auto& c : clips)
    {
        if (c.clipId == clipId)
            return getMidiClipRectForData(c, 0.0);
    }
    return {};
}

juce::String TrackLaneContent::hitTestMidiClipIdForTest(juce::Point<float> pos) const
{
    return hitTestMidiClip(pos).clipId;
}

bool TrackLaneContent::simulateMidiClipHeaderDragForTest(const juce::String& clipId,
                                                         double deltaPixels,
                                                         bool altBypass)
{
    if (trackType == TrackType::Audio || expanded || projectState == nullptr || clipId.isEmpty())
        return false;

    const auto clips = projectState->getMidiClipsForTrack(trackIndex);
    const Project::MidiClipData* found = nullptr;
    for (const auto& c : clips)
    {
        if (c.clipId == clipId)
        {
            found = &c;
            break;
        }
    }
    if (found == nullptr)
        return false;

    setSelectedMidiClipId(clipId);
    if (onMidiClipSelected)
        onMidiClipSelected(trackIndex, clipId);

    if (std::abs(deltaPixels) < 3.0)
        return false;

    const float pixelsPerSecond = 100.0f * hZoom;
    if (pixelsPerSecond <= 0.0f)
        return false;

    const double bpm = (currentBPM > 0)
        ? static_cast<double>(currentBPM)
        : getProjectGenerationBpmOrFallback(projectState, 120.0);
    const double secPerBeat = 60.0 / juce::jmax(40.0, bpm);
    const double deltaBeats = (deltaPixels / static_cast<double>(pixelsPerSecond)) / secPerBeat;
    const double rawTargetStart = juce::jmax(0.0, found->startBeats + deltaBeats);
    const double targetStart = altBypass ? rawTargetStart : snapBeats(rawTargetStart);
    const double effectiveDelta = targetStart - found->startBeats;

    const bool moved = projectState->moveMidiClip(trackIndex, clipId, effectiveDelta);
    repaint();
    return moved;
}

bool TrackLaneContent::triggerMidiClipDoubleClickForTest(const juce::String& clipId)
{
    if (trackType == TrackType::Audio || expanded || projectState == nullptr || clipId.isEmpty())
        return false;

    const auto clips = projectState->getMidiClipsForTrack(trackIndex);
    for (const auto& c : clips)
    {
        if (c.clipId == clipId)
        {
            if (onMidiClipOpenInPianoRoll)
                onMidiClipOpenInPianoRoll(trackIndex, c.startBeats, c.endBeats);
            return true;
        }
    }
    return false;
}

void TrackLaneContent::setTrackIndex(int index)
{
    trackIndex = index;
    if (pianoRoll)
        pianoRoll->soloTrack(index);
    syncAudioControlsFromProject();
    repaint();
}

void TrackLaneContent::setTrackType(TrackType type)
{
    if (trackType != type)
    {
        trackType = type;
        if (pianoRoll)
            pianoRoll->setVisible(expanded && type != TrackType::Audio);
        syncAudioControlsFromProject();
        layoutAudioControlsStrip();
        repaint();
    }
}

namespace
{
void applyPlayableRangeForTrack(PianoRollComponent& roll,
                                const Project::ProjectState* state,
                                int trackIndex,
                                const juce::String& trackName)
{
    bool isDrums = false;
    juce::String hint = trackName.toLowerCase();

    if (state != nullptr && trackIndex >= 0)
    {
        auto trackNode = state->findTrackNode(trackIndex);
        if (trackNode.isValid())
        {
            if (trackNode.hasProperty(Project::IDs::midiChannel)
                && (int)trackNode.getProperty(Project::IDs::midiChannel) == 9)
                isDrums = true;

            hint << " " << trackNode.getProperty(Project::IDs::midiInstrumentName).toString().toLowerCase();
            hint << " " << trackNode.getProperty(Project::IDs::instrumentId).toString().toLowerCase();
        }
    }

    if (hint.contains("drum") || hint.contains("perc") || hint.contains("kit")
        || hint.contains("hihat") || hint.contains("snare") || hint.contains("kick"))
    {
        isDrums = true;
    }

    roll.setDrumMode(isDrums);
    if (isDrums)
        roll.setPlayableRange(35, 81);      // Full GM drum kit range (B0-A5)
    else if (hint.contains("bass") || hint.contains("808") || hint.contains("sub"))
        roll.setPlayableRange(24, 64);      // Full playable bass range (C1-E4)
    else if (hint.contains("guitar") || hint.contains("gtr"))
        roll.setPlayableRange(40, 88);      // Full playable guitar range (E2-E6)
    else
        roll.setPlayableRange(21, 108);     // Full 88-key range (A0-C8) - never truncates playable keys
}
} // namespace

void TrackLaneContent::setTrackAppearance(const juce::String& name, juce::Colour colour, bool isSelected)
{
    const bool nameChanged = (trackName != name);
    trackName = name;
    trackColour = colour;
    selected = isSelected;
    if (nameChanged && pianoRoll)
        applyPlayableRangeForTrack(*pianoRoll, projectState, trackIndex, trackName);
    repaint();
}

void TrackLaneContent::setBPM(int bpm)
{
    if (bpm > 0 && currentBPM != bpm)
    {
        currentBPM = bpm;
        repaint();
    }
}

void TrackLaneContent::setExpanded(bool shouldExpand)
{
    if (expanded == shouldExpand)
        return;

    expanded = shouldExpand;
    if (pianoRoll)
    {
        pianoRoll->setVisible(expanded && trackType != TrackType::Audio);
        if (expanded && trackType != TrackType::Audio)
        {
            pianoRoll->setHorizontalZoom(hZoom);
            applyPlayableRangeForTrack(*pianoRoll, projectState, trackIndex, trackName);
            // Reset vertical fit so PianoRollComponent::resized() fits cleanly to the
            // actual expanded height (216 px) once ArrangementView::updateLayout() runs.
            pianoRoll->resetInitialZoom();
            pianoRoll->setBounds(getLocalBounds());
            if (getHeight() >= 160)
                pianoRoll->fitVerticalToNotes();
        }
    }
    syncAudioControlsFromProject();
    layoutAudioControlsStrip();
    repaint();
}

void TrackLaneContent::setProjectState(Project::ProjectState* state)
{
    projectState = state;
    if (pianoRoll && state)
    {
        pianoRoll->setProjectState(state);
        pianoRoll->resetInitialZoom();
        pianoRoll->setHorizontalZoom(hZoom);
        applyPlayableRangeForTrack(*pianoRoll, projectState, trackIndex, trackName);
        pianoRoll->fitVerticalToNotes();
    }
    syncAudioControlsFromProject();
    repaint();
}

void TrackLaneContent::setHorizontalZoom(float zoom)
{
    hZoom = zoom;
    if (pianoRoll)
        pianoRoll->setHorizontalZoom(zoom);
    repaint();
}

void TrackLaneContent::setScrollX(double scroll)
{
    scrollPosX = scroll;
    if (pianoRoll)
        pianoRoll->setScrollX(scroll);
    repaint();
}

void TrackLaneContent::pianoRollHorizontalZoomRequested(float newZoom)
{
    if (onZoomRequested)
        onZoomRequested(newZoom);
}

double TrackLaneContent::snapBeats(double rawBeats) const
{
    if (snapDivisionPerBar <= 0)
        return juce::jmax(0.0, rawBeats);
    const double stepBeats = 4.0 / static_cast<double>(snapDivisionPerBar);
    return juce::jmax(0.0, std::round(rawBeats / stepBeats) * stepBeats);
}

juce::Rectangle<float> TrackLaneContent::getAudioClipArea() const
{
    const float topPad = (expanded && trackType == TrackType::Audio)
        ? static_cast<float>(kAudioControlsStripHeight + 4)
        : 5.0f;
    const float h = juce::jmax(20.0f, static_cast<float>(getHeight()) - topPad - 6.0f);
    return juce::Rectangle<float>(0.0f, topPad, static_cast<float>(getWidth()), h);
}

juce::Rectangle<float> TrackLaneContent::getClipRectForData(const mmg::AudioClipData& clip) const
{
    const double bpm = juce::jmax(40.0, (double)currentBPM);
    const double secPerBeat = 60.0 / bpm;
    const float pixelsPerSecond = 100.0f * hZoom;
    const auto area = getAudioClipArea();

    const float x1 = static_cast<float>(clip.startBeats * secPerBeat * pixelsPerSecond);
    const float w = juce::jmax(16.0f, static_cast<float>(clip.durationSeconds * pixelsPerSecond));
    return juce::Rectangle<float>(x1, area.getY(), w, area.getHeight());
}

std::vector<mmg::AudioClipData> TrackLaneContent::collectAudioClipsFromProject() const
{
    std::vector<mmg::AudioClipData> clips;
    if (projectState == nullptr)
        return clips;

    auto trackNode = projectState->findTrackNode(trackIndex);
    if (!Project::ProjectState::isAudioTrack(trackNode))
        return clips;

    auto clipsNode = trackNode.getChildWithName(Project::IDs::AUDIO_CLIPS);
    if (!clipsNode.isValid())
        return clips;

    auto projectFile = projectState->getCurrentFile();
    auto projectDir = projectFile.existsAsFile() ? projectFile.getParentDirectory() : juce::File();

    clips.reserve((size_t)clipsNode.getNumChildren());
    for (int i = 0; i < clipsNode.getNumChildren(); ++i)
    {
        auto c = clipsNode.getChild(i);
        if (!c.hasType(Project::IDs::AUDIO_CLIP))
            continue;

        mmg::AudioClipData d;
        d.id = c.getProperty(Project::IDs::clipId).toString();
        d.name = c.getProperty(Project::IDs::name).toString();
        juce::String p = c.getProperty(Project::IDs::path).toString();
        if (p.isNotEmpty() && !juce::File::isAbsolutePath(p) && projectDir.isDirectory())
            p = projectDir.getChildFile(p).getFullPathName();
        d.filePath = p;
        d.startBeats = (double)c.getProperty(Project::IDs::startBeats, 0.0);
        d.recordedBpm = (double)c.getProperty(Project::IDs::recordedBpm, 120.0);
        d.sourceOffsetSeconds = (double)c.getProperty(Project::IDs::sourceOffsetSeconds, 0.0);
        d.durationSeconds = (double)c.getProperty(Project::IDs::durationSeconds, 0.0);
        d.gainDb = (float)(double)c.getProperty(Project::IDs::gainDb, 0.0f);
        d.fadeInSeconds = (double)c.getProperty(Project::IDs::fadeInSeconds, 0.0);
        d.fadeOutSeconds = (double)c.getProperty(Project::IDs::fadeOutSeconds, 0.0);
        d.muted = (bool)c.getProperty(Project::IDs::clipMuted, false);
        d.colour = static_cast<uint32_t>((juce::int64)c.getProperty(Project::IDs::colour, (juce::int64)0xff2ec4b6u));
        clips.push_back(std::move(d));
    }

    return clips;
}

double TrackLaneContent::getMaxSourceDurationForClip(const mmg::AudioClipData& clip) const
{
    if (waveformCache != nullptr && projectState != nullptr)
    {
        const int audioTrackId = projectState->getAudioTrackId(trackIndex);
        if (const auto* env = waveformCache->getOrCompute(audioTrackId, clip.id, clip.filePath, audioEngine))
        {
            if (env->durationSeconds > 0.0)
                return env->durationSeconds;
        }
    }
    return clip.sourceOffsetSeconds + clip.durationSeconds;
}

TrackLaneContent::AudioClipHit TrackLaneContent::hitTestAudioClip(juce::Point<float> pos) const
{
    AudioClipHit result;
    if (trackType != TrackType::Audio || projectState == nullptr)
        return result;

    const float pixelsPerSecond = 100.0f * hZoom;
    auto clips = collectAudioClipsFromProject();

    // Reverse iterate so topmost painted clip wins on overlap
    for (int i = (int)clips.size() - 1; i >= 0; --i)
    {
        const auto& clip = (activeDragMode != ClipDragMode::None && clips[(size_t)i].id == draggingClipId)
            ? dragPreviewClip
            : clips[(size_t)i];
        const auto r = getClipRectForData(clip);
        if (!r.expanded(4.0f, 0.0f).contains(pos))
            continue;

        const float bodyTop = r.getY() + 18.0f;
        const float fadeInX = r.getX() + static_cast<float>(clip.fadeInSeconds * pixelsPerSecond);
        const float fadeOutX = r.getRight() - static_cast<float>(clip.fadeOutSeconds * pixelsPerSecond);

        // Top-left Fade-In handle (near bodyTop at fadeInX or top-left corner)
        const bool nearFadeInCorner = (pos.y >= r.getY() && pos.y <= bodyTop + 12.0f)
            && (std::abs(pos.x - fadeInX) <= 8.0f || (clip.fadeInSeconds <= 0.01 && pos.x >= r.getX() - 2.0f && pos.x <= r.getX() + 12.0f));
        const bool nearFadeOutCorner = (pos.y >= r.getY() && pos.y <= bodyTop + 12.0f)
            && (std::abs(pos.x - fadeOutX) <= 8.0f || (clip.fadeOutSeconds <= 0.01 && pos.x >= r.getRight() - 12.0f && pos.x <= r.getRight() + 2.0f));

        result.clipId = clip.id;
        result.clip = clip;
        result.rect = r;

        if (nearFadeInCorner && r.getWidth() >= 28.0f)
            result.mode = ClipDragMode::FadeIn;
        else if (nearFadeOutCorner && r.getWidth() >= 28.0f)
            result.mode = ClipDragMode::FadeOut;
        else if (std::abs(pos.x - r.getX()) <= 7.0f)
            result.mode = ClipDragMode::TrimLeft;
        else if (std::abs(pos.x - r.getRight()) <= 7.0f)
            result.mode = ClipDragMode::TrimRight;
        else if (r.contains(pos))
            result.mode = ClipDragMode::Move;
        else
            continue;

        return result;
    }

    return result;
}

void TrackLaneContent::mouseMove(const juce::MouseEvent& event)
{
    if (trackType != TrackType::Audio)
    {
        if (!expanded)
        {
            const auto hit = hitTestMidiClip(event.position);
            if (hit.clipId.isNotEmpty() && hit.inHeader)
                setMouseCursor(juce::MouseCursor::DraggingHandCursor);
            else if (hit.clipId.isNotEmpty())
                setMouseCursor(juce::MouseCursor::PointingHandCursor);
            else
                setMouseCursor(juce::MouseCursor::NormalCursor);
        }
        else
        {
            setMouseCursor(juce::MouseCursor::NormalCursor);
        }
        return;
    }

    const auto hit = hitTestAudioClip(event.position);
    switch (hit.mode)
    {
        case ClipDragMode::TrimLeft:
        case ClipDragMode::TrimRight:
            setMouseCursor(juce::MouseCursor::LeftRightResizeCursor);
            break;
        case ClipDragMode::FadeIn:
        case ClipDragMode::FadeOut:
            setMouseCursor(juce::MouseCursor::PointingHandCursor);
            break;
        case ClipDragMode::Move:
            setMouseCursor(juce::MouseCursor::DraggingHandCursor);
            break;
        case ClipDragMode::None:
        default:
            setMouseCursor(juce::MouseCursor::NormalCursor);
            break;
    }
}

void TrackLaneContent::mouseDown(const juce::MouseEvent& event)
{
    if (onTrackClicked)
        onTrackClicked(trackIndex);

    if (trackType != TrackType::Audio)
    {
        if (expanded)
            return;

        grabKeyboardFocus();
        const auto hit = hitTestMidiClip(event.position);

        if (event.mods.isPopupMenu())
        {
            if (hit.clipId.isNotEmpty())
            {
                setSelectedMidiClipId(hit.clipId);
                if (onMidiClipSelected)
                    onMidiClipSelected(trackIndex, hit.clipId);
                showMidiClipContextMenu(hit.clip, event);
            }
            return;
        }

        if (event.mods.isLeftButtonDown())
        {
            if (hit.clipId.isNotEmpty())
            {
                setSelectedMidiClipId(hit.clipId);
                if (onMidiClipSelected)
                    onMidiClipSelected(trackIndex, hit.clipId);

                if (hit.inHeader)
                {
                    isDraggingMidiClip = true;
                    midiDragExceededDeadzone = false;
                    draggingMidiClipId = hit.clipId;
                    midiDragStartClip = hit.clip;
                    midiDragStartMouseX = static_cast<double>(event.position.x);
                    midiDragPreviewDeltaBeats = 0.0;
                }
            }
            else
            {
                setSelectedMidiClipId({});
                if (onMidiClipSelected)
                    onMidiClipSelected(trackIndex, {});
            }
        }
        return;
    }

    grabKeyboardFocus();
    const auto hit = hitTestAudioClip(event.position);

    if (event.mods.isPopupMenu())
    {
        if (hit.mode != ClipDragMode::None)
        {
            setSelectedClipId(hit.clipId);
            if (onAudioClipSelected)
                onAudioClipSelected(trackIndex, hit.clipId);
            showAudioClipContextMenu(hit.clip, event);
        }
        else
        {
            const float pixelsPerSecond = 100.0f * hZoom;
            const double secPerBeat = 60.0 / juce::jmax(40.0, (double)currentBPM);
            const double rawBeat = (pixelsPerSecond > 0.0f)
                ? (static_cast<double>(event.position.x) / static_cast<double>(pixelsPerSecond)) / secPerBeat
                : 0.0;
            showEmptyAudioLaneContextMenu(snapBeats(rawBeat), event);
        }
        return;
    }

    if (event.mods.isLeftButtonDown())
    {
        if (hit.mode != ClipDragMode::None)
        {
            setSelectedClipId(hit.clipId);
            if (onAudioClipSelected)
                onAudioClipSelected(trackIndex, hit.clipId);

            activeDragMode = hit.mode;
            draggingClipId = hit.clipId;
            dragStartClip = hit.clip;
            dragPreviewClip = hit.clip;
            dragStartMouseX = event.position.x;
            dragMaxSourceDurationSec = getMaxSourceDurationForClip(hit.clip);
            dragModifiedClip = false;
        }
        else
        {
            setSelectedClipId({});
            if (onAudioClipSelected)
                onAudioClipSelected(trackIndex, {});
        }
    }
}

void TrackLaneContent::mouseDrag(const juce::MouseEvent& event)
{
    if (trackType != TrackType::Audio)
    {
        if (!isDraggingMidiClip)
            return;

        const double deltaX = static_cast<double>(event.position.x) - midiDragStartMouseX;
        if (!midiDragExceededDeadzone && std::abs(deltaX) < 3.0)
            return;

        midiDragExceededDeadzone = true;

        const float pixelsPerSecond = 100.0f * hZoom;
        if (pixelsPerSecond <= 0.0f)
            return;

        const double bpm = (currentBPM > 0)
            ? static_cast<double>(currentBPM)
            : getProjectGenerationBpmOrFallback(projectState, 120.0);
        const double secPerBeat = 60.0 / juce::jmax(40.0, bpm);
        const double deltaBeats = (deltaX / static_cast<double>(pixelsPerSecond)) / secPerBeat;
        const double rawTargetStart = juce::jmax(0.0, midiDragStartClip.startBeats + deltaBeats);
        const double targetStart = event.mods.isAltDown() ? rawTargetStart : snapBeats(rawTargetStart);
        midiDragPreviewDeltaBeats = targetStart - midiDragStartClip.startBeats;
        repaint();
        return;
    }

    if (activeDragMode == ClipDragMode::None)
        return;

    const float pixelsPerSecond = 100.0f * hZoom;
    if (pixelsPerSecond <= 0.0f)
        return;

    const double bpm = juce::jmax(40.0, (double)currentBPM);
    const double secPerBeat = 60.0 / bpm;
    const double deltaX = static_cast<double>(event.position.x) - dragStartMouseX;
    const double deltaSec = deltaX / static_cast<double>(pixelsPerSecond);
    const double deltaBeats = deltaSec / secPerBeat;

    dragPreviewClip = dragStartClip;

    if (activeDragMode == ClipDragMode::Move)
    {
        const double rawStartBeats = juce::jmax(0.0, dragStartClip.startBeats + deltaBeats);
        dragPreviewClip.startBeats = event.mods.isAltDown() ? rawStartBeats : snapBeats(rawStartBeats);
    }
    else if (activeDragMode == ClipDragMode::TrimLeft)
    {
        const double rawTargetBeat = juce::jmax(0.0, dragStartClip.startBeats + deltaBeats);
        const double targetBeat = event.mods.isAltDown() ? rawTargetBeat : snapBeats(rawTargetBeat);
        mmg::AudioClipMath::trimLeftEdge(dragPreviewClip, targetBeat, bpm, dragMaxSourceDurationSec);
    }
    else if (activeDragMode == ClipDragMode::TrimRight)
    {
        double targetDurSec = juce::jmax(mmg::AudioClipMath::kDefaultMinClipDurationSeconds,
                                         dragStartClip.durationSeconds + deltaSec);
        if (!event.mods.isAltDown() && snapDivisionPerBar > 0)
        {
            const double rawEndBeat = dragStartClip.startBeats + targetDurSec / secPerBeat;
            const double snappedEndBeat = snapBeats(rawEndBeat);
            if (snappedEndBeat > dragStartClip.startBeats)
                targetDurSec = (snappedEndBeat - dragStartClip.startBeats) * secPerBeat;
        }
        mmg::AudioClipMath::trimRightEdge(dragPreviewClip, targetDurSec, dragMaxSourceDurationSec);
    }
    else if (activeDragMode == ClipDragMode::FadeIn)
    {
        dragPreviewClip.fadeInSeconds = juce::jmax(0.0, dragStartClip.fadeInSeconds + deltaSec);
        mmg::AudioClipMath::clampFades(dragPreviewClip.durationSeconds,
                                       dragPreviewClip.fadeInSeconds,
                                       dragPreviewClip.fadeOutSeconds,
                                       true);
    }
    else if (activeDragMode == ClipDragMode::FadeOut)
    {
        dragPreviewClip.fadeOutSeconds = juce::jmax(0.0, dragStartClip.fadeOutSeconds - deltaSec);
        mmg::AudioClipMath::clampFades(dragPreviewClip.durationSeconds,
                                       dragPreviewClip.fadeInSeconds,
                                       dragPreviewClip.fadeOutSeconds,
                                       false);
    }

    dragModifiedClip = true;
    repaint();
}

void TrackLaneContent::mouseUp(const juce::MouseEvent&)
{
    if (isDraggingMidiClip)
    {
        const bool shouldCommit = midiDragExceededDeadzone && std::abs(midiDragPreviewDeltaBeats) > 1e-6;
        const juce::String cid = draggingMidiClipId;
        const double delta = midiDragPreviewDeltaBeats;

        isDraggingMidiClip = false;
        midiDragExceededDeadzone = false;
        draggingMidiClipId.clear();
        midiDragPreviewDeltaBeats = 0.0;

        if (shouldCommit && projectState != nullptr && cid.isNotEmpty())
            projectState->moveMidiClip(trackIndex, cid, delta);

        repaint();
        return;
    }

    if (activeDragMode == ClipDragMode::None)
        return;

    const auto mode = activeDragMode;
    const auto clipId = draggingClipId;
    const auto finalClip = dragPreviewClip;
    const bool changed = dragModifiedClip;

    activeDragMode = ClipDragMode::None;
    draggingClipId.clear();
    dragModifiedClip = false;

    if (changed && projectState != nullptr && clipId.isNotEmpty())
    {
        if (mode == ClipDragMode::Move)
        {
            if (std::abs(finalClip.startBeats - dragStartClip.startBeats) > 1e-6)
                projectState->moveAudioClip(clipId, finalClip.startBeats, -1);
        }
        else if (mode == ClipDragMode::TrimLeft || mode == ClipDragMode::TrimRight)
        {
            if (std::abs(finalClip.startBeats - dragStartClip.startBeats) > 1e-6
                || std::abs(finalClip.sourceOffsetSeconds - dragStartClip.sourceOffsetSeconds) > 1e-6
                || std::abs(finalClip.durationSeconds - dragStartClip.durationSeconds) > 1e-6)
            {
                projectState->trimAudioClip(clipId,
                                            finalClip.startBeats,
                                            finalClip.sourceOffsetSeconds,
                                            finalClip.durationSeconds);
            }
        }
        else if (mode == ClipDragMode::FadeIn || mode == ClipDragMode::FadeOut)
        {
            if (std::abs(finalClip.fadeInSeconds - dragStartClip.fadeInSeconds) > 1e-6
                || std::abs(finalClip.fadeOutSeconds - dragStartClip.fadeOutSeconds) > 1e-6)
            {
                projectState->setAudioClipFades(clipId, finalClip.fadeInSeconds, finalClip.fadeOutSeconds);
            }
        }
    }

    repaint();
}

bool TrackLaneContent::duplicateSelectedMidiClip()
{
    if (trackType == TrackType::Audio || selectedMidiClipId.isEmpty() || projectState == nullptr)
        return false;

    const juce::String newId = projectState->duplicateMidiClip(trackIndex, selectedMidiClipId);
    if (newId.isEmpty())
        return false;

    setSelectedMidiClipId(newId);
    if (onMidiClipSelected)
        onMidiClipSelected(trackIndex, newId);
    repaint();
    return true;
}

bool TrackLaneContent::splitSelectedMidiClipAtPlayhead()
{
    if (trackType == TrackType::Audio || selectedMidiClipId.isEmpty() || projectState == nullptr)
        return false;

    const double bpm = (currentBPM > 0)
        ? static_cast<double>(currentBPM)
        : getProjectGenerationBpmOrFallback(projectState, 120.0);
    const double playheadBeat = juce::jmax(0.0, playheadPositionSeconds) * (juce::jmax(40.0, bpm) / 60.0);
    const juce::String rightId = projectState->splitMidiClipAtBeat(trackIndex, selectedMidiClipId, playheadBeat);
    if (rightId.isEmpty())
        return false;

    setSelectedMidiClipId(rightId);
    if (onMidiClipSelected)
        onMidiClipSelected(trackIndex, rightId);
    repaint();
    return true;
}

bool TrackLaneContent::deleteSelectedMidiClip()
{
    if (trackType == TrackType::Audio || selectedMidiClipId.isEmpty() || projectState == nullptr)
        return false;

    const auto toDelete = selectedMidiClipId;
    selectedMidiClipId.clear();
    if (onMidiClipSelected)
        onMidiClipSelected(trackIndex, {});
    const bool deleted = projectState->deleteMidiClip(trackIndex, toDelete);
    repaint();
    return deleted;
}

bool TrackLaneContent::keyPressed(const juce::KeyPress& key)
{
    if (trackType == TrackType::Audio && selectedClipId.isNotEmpty() && projectState != nullptr)
    {
        if (key.isKeyCode(juce::KeyPress::deleteKey) || key.isKeyCode(juce::KeyPress::backspaceKey))
        {
            const auto toDelete = selectedClipId;
            selectedClipId.clear();
            if (onAudioClipSelected)
                onAudioClipSelected(trackIndex, {});
            projectState->deleteAudioClip(toDelete);
            repaint();
            return true;
        }
    }
    if (trackType != TrackType::Audio && !expanded && selectedMidiClipId.isNotEmpty() && projectState != nullptr)
    {
        const auto mods = key.getModifiers();
        const int code = key.getKeyCode();
        if (mods.isCommandDown() && !mods.isShiftDown() && !mods.isAltDown() && (code == 'D' || code == 'd'))
            return duplicateSelectedMidiClip();
        if (key.isKeyCode(juce::KeyPress::deleteKey) || key.isKeyCode(juce::KeyPress::backspaceKey))
            return deleteSelectedMidiClip();
        if (!mods.isAnyModifierKeyDown() && (code == 'S' || code == 's'))
            return splitSelectedMidiClipAtPlayhead();
    }
    return false;
}

void TrackLaneContent::showMidiClipContextMenu(const Project::MidiClipData& clip, const juce::MouseEvent& event)
{
    if (projectState == nullptr)
        return;

    const double bpm = (currentBPM > 0)
        ? static_cast<double>(currentBPM)
        : getProjectGenerationBpmOrFallback(projectState, 120.0);
    const double playheadBeat = juce::jmax(0.0, playheadPositionSeconds) * (juce::jmax(40.0, bpm) / 60.0);
    const bool canSplit = (playheadBeat > clip.startBeats + 0.0625 && playheadBeat < clip.endBeats - 0.0625);

    juce::PopupMenu menu;
    menu.addItem(1, "Duplicate (Ctrl+D)");
    menu.addItem(2, "Split at Playhead", canSplit);
    menu.addItem(3, clip.muted ? "Unmute Clip" : "Mute Clip");
    menu.addItem(4, "Rename Clip...");
    menu.addItem(5, "Open in Piano Roll");
    menu.addSeparator();
    menu.addItem(6, "Delete Clip");

    juce::Component::SafePointer<TrackLaneContent> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea(
        juce::Rectangle<int>(event.getScreenX(), event.getScreenY(), 1, 1)),
        [safeThis, clip, playheadBeat](int result) {
            if (safeThis == nullptr || safeThis->projectState == nullptr || result <= 0)
                return;

            if (result == 1)
            {
                const juce::String newId = safeThis->projectState->duplicateMidiClip(safeThis->trackIndex, clip.clipId);
                if (newId.isNotEmpty())
                {
                    safeThis->setSelectedMidiClipId(newId);
                    if (safeThis->onMidiClipSelected)
                        safeThis->onMidiClipSelected(safeThis->trackIndex, newId);
                }
            }
            else if (result == 2)
            {
                const juce::String rightId = safeThis->projectState->splitMidiClipAtBeat(safeThis->trackIndex, clip.clipId, playheadBeat);
                if (rightId.isNotEmpty())
                {
                    safeThis->setSelectedMidiClipId(rightId);
                    if (safeThis->onMidiClipSelected)
                        safeThis->onMidiClipSelected(safeThis->trackIndex, rightId);
                }
            }
            else if (result == 3)
            {
                safeThis->projectState->setMidiClipMuted(safeThis->trackIndex, clip.clipId, !clip.muted);
            }
            else if (result == 4)
            {
                safeThis->showRenameMidiClipDialog(clip);
            }
            else if (result == 5)
            {
                if (safeThis->onMidiClipOpenInPianoRoll)
                    safeThis->onMidiClipOpenInPianoRoll(safeThis->trackIndex, clip.startBeats, clip.endBeats);
            }
            else if (result == 6)
            {
                if (safeThis->selectedMidiClipId == clip.clipId)
                {
                    safeThis->selectedMidiClipId.clear();
                    if (safeThis->onMidiClipSelected)
                        safeThis->onMidiClipSelected(safeThis->trackIndex, {});
                }
                safeThis->projectState->deleteMidiClip(safeThis->trackIndex, clip.clipId);
            }
            safeThis->repaint();
        });
}

void TrackLaneContent::showRenameMidiClipDialog(const Project::MidiClipData& clip)
{
    auto* dialog = new juce::AlertWindow("Rename MIDI Clip",
        "Enter new clip name:",
        juce::MessageBoxIconType::NoIcon,
        this);
    dialog->addTextEditor("name", clip.name, "Name:");
    dialog->addButton("Rename", 1, juce::KeyPress(juce::KeyPress::returnKey));
    dialog->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));

    juce::Component::SafePointer<TrackLaneContent> safeThis(this);
    const juce::String cid = clip.clipId;
    dialog->enterModalState(true, juce::ModalCallbackFunction::create(
        [safeThis, dialog, cid](int result) {
            if (result == 1 && safeThis != nullptr && safeThis->projectState != nullptr)
            {
                const juce::String newName = dialog->getTextEditorContents("name").trim();
                if (newName.isNotEmpty())
                {
                    safeThis->projectState->renameMidiClip(safeThis->trackIndex, cid, newName);
                    safeThis->repaint();
                }
            }
        }), true);
}

void TrackLaneContent::showAudioClipContextMenu(const mmg::AudioClipData& clip, const juce::MouseEvent& event)
{
    if (projectState == nullptr)
        return;

    const double bpm = juce::jmax(40.0, (double)currentBPM);
    const double playheadBeat = juce::jmax(0.0, playheadPositionSeconds) * (bpm / 60.0);
    const auto splitCheck = mmg::AudioClipMath::splitAtBeat(clip, playheadBeat, bpm);

    juce::PopupMenu gainMenu;
    const float gainPresets[] = { 12.0f, 6.0f, 3.0f, 0.0f, -3.0f, -6.0f, -12.0f };
    for (int i = 0; i < 7; ++i)
    {
        const float gVal = gainPresets[i];
        juce::String label = (gVal > 0.0f ? "+" : "") + juce::String(gVal, 0) + " dB";
        if (std::abs(gVal) < 0.01f)
            label = "0 dB (Unity)";
        gainMenu.addItem(100 + i, label, true, std::abs(clip.gainDb - gVal) < 0.25f);
    }
    gainMenu.addSeparator();
    gainMenu.addItem(199, "Custom Gain (" + juce::String(clip.gainDb, 1) + " dB)...");

    juce::PopupMenu menu;
    menu.addItem(1, "Split at Playhead", splitCheck.valid);
    menu.addSubMenu("Clip Gain (-12..+12 dB)", gainMenu);
    menu.addItem(2, "Reset Fades", clip.fadeInSeconds > 0.001 || clip.fadeOutSeconds > 0.001);
    menu.addItem(3, clip.muted ? "Unmute Clip" : "Mute Clip");
    menu.addItem(4, "Duplicate Clip");
    menu.addSeparator();
    menu.addItem(5, "Delete Clip");

    juce::Component::SafePointer<TrackLaneContent> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea(
        juce::Rectangle<int>(event.getScreenX(), event.getScreenY(), 1, 1)),
        [safeThis, clip, playheadBeat, bpm](int result) {
            if (safeThis == nullptr || safeThis->projectState == nullptr || result <= 0)
                return;

            if (result == 1)
            {
                safeThis->projectState->splitAudioClip(clip.id, playheadBeat, bpm);
            }
            else if (result == 2)
            {
                safeThis->projectState->setAudioClipFades(clip.id, 0.0, 0.0);
            }
            else if (result == 3)
            {
                safeThis->projectState->setAudioClipMuted(clip.id, !clip.muted);
            }
            else if (result == 4)
            {
                const double secPerBeat = 60.0 / bpm;
                const double nextBeat = clip.startBeats + (clip.durationSeconds / secPerBeat);
                safeThis->projectState->duplicateAudioClip(clip.id, nextBeat);
            }
            else if (result == 5)
            {
                safeThis->projectState->deleteAudioClip(clip.id);
                if (safeThis->selectedClipId == clip.id)
                {
                    safeThis->selectedClipId.clear();
                    if (safeThis->onAudioClipSelected)
                        safeThis->onAudioClipSelected(safeThis->trackIndex, {});
                }
            }
            else if (result >= 100 && result < 107)
            {
                static constexpr float presets[] = { 12.0f, 6.0f, 3.0f, 0.0f, -3.0f, -6.0f, -12.0f };
                safeThis->projectState->setAudioClipGain(clip.id, presets[result - 100]);
            }
            else if (result == 199)
            {
                safeThis->showCustomClipGainDialog(clip);
            }
            safeThis->repaint();
        });
}

void TrackLaneContent::showCustomClipGainDialog(const mmg::AudioClipData& clip)
{
    auto* dialog = new juce::AlertWindow("Clip Gain",
        "Enter clip gain in dB (-12.0 to +12.0):",
        juce::MessageBoxIconType::NoIcon,
        this);
    dialog->addTextEditor("gain", juce::String(clip.gainDb, 1), "Gain (dB):");
    dialog->addButton("Apply", 1, juce::KeyPress(juce::KeyPress::returnKey));
    dialog->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));

    juce::Component::SafePointer<TrackLaneContent> safeThis(this);
    const juce::String clipId = clip.id;
    dialog->enterModalState(true, juce::ModalCallbackFunction::create(
        [safeThis, dialog, clipId](int result) {
            if (result == 1 && safeThis != nullptr && safeThis->projectState != nullptr)
            {
                const float db = juce::jlimit(-12.0f, 12.0f, dialog->getTextEditorContents("gain").getFloatValue());
                safeThis->projectState->setAudioClipGain(clipId, db);
                safeThis->repaint();
            }
        }), true);
}

void TrackLaneContent::showEmptyAudioLaneContextMenu(double clickedBeat, const juce::MouseEvent& event)
{
    juce::PopupMenu menu;
    menu.addItem(1, "Import Audio File...");
    menu.addItem(2, expanded ? "Collapse Audio Controls" : "Expand Audio Controls (Trim / HPF / Phase)");
    menu.addSeparator();
    menu.addItem(3, "Delete Audio Track");

    juce::Component::SafePointer<TrackLaneContent> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea(
        juce::Rectangle<int>(event.getScreenX(), event.getScreenY(), 1, 1)),
        [safeThis, clickedBeat](int result) {
            if (safeThis == nullptr || result <= 0)
                return;
            if (result == 1 && safeThis->onImportAudioAtBeatRequested)
                safeThis->onImportAudioAtBeatRequested(safeThis->trackIndex, clickedBeat);
            else if (result == 2 && safeThis->onClipDoubleClicked)
                safeThis->onClipDoubleClicked(safeThis->trackIndex);
            else if (result == 3 && safeThis->onDeleteAudioTrackRequested)
                safeThis->onDeleteAudioTrackRequested(safeThis->trackIndex);
        });
}

void TrackLaneContent::mouseDoubleClick(const juce::MouseEvent& event)
{
    if (trackType == TrackType::Audio && expanded && event.position.y < (float)kAudioControlsStripHeight)
        return;

    if (trackType != TrackType::Audio && !expanded)
    {
        isDraggingMidiClip = false;
        midiDragExceededDeadzone = false;
        draggingMidiClipId.clear();
        midiDragPreviewDeltaBeats = 0.0;

        const auto hit = hitTestMidiClip(event.position);
        if (hit.clipId.isNotEmpty() && onMidiClipOpenInPianoRoll)
        {
            onMidiClipOpenInPianoRoll(trackIndex, hit.clip.startBeats, hit.clip.endBeats);
            return;
        }
    }

    if (onClipDoubleClicked)
        onClipDoubleClicked(trackIndex);
}

void TrackLaneContent::mouseEnter(const juce::MouseEvent&)
{
    hovered = true;
    if (!expanded || trackType == TrackType::Audio)
        repaint();
}

void TrackLaneContent::mouseExit(const juce::MouseEvent&)
{
    hovered = false;
    setMouseCursor(juce::MouseCursor::NormalCursor);
    if (!expanded || trackType == TrackType::Audio)
        repaint();
}

void TrackLaneContent::paint(juce::Graphics& g)
{
    auto bgColour = AppColours::background;
    if (selected)
        bgColour = bgColour.interpolatedWith(trackType == TrackType::Audio ? juce::Colour(0xFF2196F3) : AppColours::primary, 0.06f);
    else if (trackIndex % 2 == 1)
        bgColour = bgColour.brighter(0.025f);

    g.fillAll(bgColour);

    if (trackType == TrackType::Audio)
    {
        if (expanded)
        {
            g.setColour(AppColours::surface.darker(0.08f));
            g.fillRect(0, 0, getWidth(), kAudioControlsStripHeight);
            g.setColour(juce::Colour(0xFF2196F3).withAlpha(0.32f));
            g.drawHorizontalLine(kAudioControlsStripHeight - 1, 0.0f, (float)getWidth());
        }
        paintAudioClips(g);
    }
    else if (!expanded)
    {
        paintHybridClips(g);
    }

    // Subtle lane bottom divider
    g.setColour(AppColours::border.withAlpha(0.6f));
    g.drawHorizontalLine(getHeight() - 1, 0.0f, (float)getWidth());
}

void TrackLaneContent::paintAudioClips(juce::Graphics& g)
{
    if (projectState == nullptr)
        return;

    const double bpm = juce::jmax(40.0, (double)currentBPM);
    const double secPerBeat = 60.0 / bpm;
    const float pixelsPerSecond = 100.0f * hZoom;
    const auto clipBoundsVis = g.getClipBounds();
    const int audioTrackId = projectState->getAudioTrackId(trackIndex);

    auto clips = collectAudioClipsFromProject();
    auto liveSnaps = audioEngine.getAudioTrackEngine().getLiveRecordingSnapshots();
    bool hasLiveSnapForTrack = false;
    for (const auto& s : liveSnaps)
        if (s.trackId == audioTrackId)
            hasLiveSnapForTrack = true;

    if (clips.empty() && !hasLiveSnapForTrack)
    {
        const auto area = getAudioClipArea();
        g.setColour(AppColours::textDisabled.withAlpha(0.65f));
        g.setFont(juce::Font(11.5f));
        g.drawText("Empty Audio lane - drag & drop audio here, right-click to import, or arm [R] & press Rec",
                   viewportVisibleX + 12,
                   (int)area.getY(),
                   560,
                   (int)area.getHeight(),
                   juce::Justification::centredLeft);
        return;
    }

    for (const auto& rawClip : clips)
    {
        const auto& clip = (activeDragMode != ClipDragMode::None && rawClip.id == draggingClipId)
            ? dragPreviewClip
            : rawClip;
        const auto clipRect = getClipRectForData(clip);
        if (clipRect.getRight() < (float)clipBoundsVis.getX() - 12.0f
            || clipRect.getX() > (float)clipBoundsVis.getRight() + 12.0f)
        {
            continue;
        }

        const bool isClipSelected = (clip.id == selectedClipId);
        const juce::Colour baseCol = clip.muted
            ? juce::Colour(0xFF607D8B)
            : juce::Colour(clip.colour != 0u ? clip.colour : 0xFF2196F3u);

        // Clip body background
        g.setColour(baseCol.withAlpha(clip.muted ? 0.12f : (isClipSelected ? 0.28f : 0.19f)));
        g.fillRoundedRectangle(clipRect, 5.0f);

        // Header bar (18 px)
        auto headerRect = clipRect.withHeight(18.0f);
        g.setColour(baseCol.withAlpha(clip.muted ? 0.40f : (isClipSelected ? 0.92f : 0.72f)));
        g.fillRoundedRectangle(headerRect, 4.0f);

        juce::String title = clip.name.isNotEmpty() ? clip.name : "Audio Clip";
        if (clip.muted)
            title += " [MUTE]";
        if (std::abs(clip.gainDb) >= 0.1f)
            title += (clip.gainDb > 0.0f ? " (+" : " (") + juce::String(clip.gainDb, 1) + " dB)";

        g.setColour(juce::Colours::white);
        g.setFont(juce::Font(10.5f, juce::Font::bold));
        g.drawFittedText(title, headerRect.toNearestInt().reduced(6, 0),
                         juce::Justification::centredLeft, 1);

        // Waveform body area
        auto waveArea = clipRect.withTrimmedTop(19.0f).reduced(1.0f, 2.0f);
        if (waveArea.getHeight() >= 10.0f && waveArea.getWidth() >= 4.0f)
        {
            juce::Graphics::ScopedSaveState clipState(g);
            g.reduceClipRegion(waveArea.toNearestInt());

            const auto* env = (waveformCache != nullptr)
                ? waveformCache->getOrCompute(audioTrackId, clip.id, clip.filePath, audioEngine)
                : nullptr;

            const float visualGain = juce::jlimit(0.15f, 3.0f, juce::Decibels::decibelsToGain(clip.gainDb));
            const juce::Colour waveCol = clip.muted
                ? juce::Colours::lightgrey.withAlpha(0.45f)
                : baseCol.brighter(0.55f).withAlpha(0.92f);

            auto drawChannelWaveform = [&](const std::vector<std::pair<float, float>>& bins,
                                           juce::Rectangle<float> chRect,
                                           double totalAssetSec)
            {
                if (bins.empty() || totalAssetSec <= 0.0)
                    return;

                const float centerY = chRect.getCentreY();
                const float halfH = chRect.getHeight() * 0.46f;

                // Subtle center line
                g.setColour(waveCol.withAlpha(0.20f));
                g.drawHorizontalLine((int)centerY, chRect.getX(), chRect.getRight());

                const int visX0 = juce::jmax((int)std::floor(chRect.getX()), clipBoundsVis.getX());
                const int visX1 = juce::jmin((int)std::ceil(chRect.getRight()), clipBoundsVis.getRight());
                const double binsPerSec = static_cast<double>(bins.size()) / totalAssetSec;

                g.setColour(waveCol);
                for (int px = visX0; px < visX1; ++px)
                {
                    const double relSec0 = (static_cast<double>(px) - chRect.getX()) / static_cast<double>(pixelsPerSecond);
                    const double relSec1 = (static_cast<double>(px + 1) - chRect.getX()) / static_cast<double>(pixelsPerSecond);
                    const double srcSec0 = clip.sourceOffsetSeconds + relSec0;
                    const double srcSec1 = clip.sourceOffsetSeconds + relSec1;

                    const int b0 = juce::jlimit(0, (int)bins.size() - 1, (int)std::floor(srcSec0 * binsPerSec));
                    const int b1 = juce::jlimit(b0, (int)bins.size() - 1, (int)std::ceil(srcSec1 * binsPerSec));

                    float mn = 0.0f, mx = 0.0f;
                    for (int b = b0; b <= b1; ++b)
                    {
                        mn = juce::jmin(mn, bins[(size_t)b].first);
                        mx = juce::jmax(mx, bins[(size_t)b].second);
                    }

                    const float yTop = centerY - juce::jlimit(0.0f, 1.0f, mx * visualGain) * halfH;
                    const float yBot = centerY - juce::jlimit(-1.0f, 0.0f, mn * visualGain) * halfH;
                    g.fillRect((float)px, yTop, 1.0f, juce::jmax(1.0f, yBot - yTop));
                }
            };

            if (env != nullptr && env->durationSeconds > 0.0)
            {
                if (env->isStereo && !env->ch1.empty() && waveArea.getHeight() >= 28.0f)
                {
                    auto topHalf = waveArea.withHeight(waveArea.getHeight() * 0.5f).reduced(0.0f, 1.0f);
                    auto botHalf = waveArea.withTrimmedTop(waveArea.getHeight() * 0.5f).reduced(0.0f, 1.0f);
                    drawChannelWaveform(env->ch0, topHalf, env->durationSeconds);
                    drawChannelWaveform(env->ch1, botHalf, env->durationSeconds);
                }
                else
                {
                    drawChannelWaveform(env->ch0, waveArea, env->durationSeconds);
                }
            }
            else
            {
                // Graceful placeholder center line if file is offline/unreadable
                g.setColour(waveCol.withAlpha(0.35f));
                g.drawHorizontalLine((int)waveArea.getCentreY(), waveArea.getX(), waveArea.getRight());
            }

            // Fade-In curve overlay
            if (clip.fadeInSeconds > 0.002)
            {
                const float fadeW = juce::jmin(waveArea.getWidth(), static_cast<float>(clip.fadeInSeconds * pixelsPerSecond));
                juce::Path fadeShade;
                fadeShade.startNewSubPath(waveArea.getX(), waveArea.getY());
                fadeShade.lineTo(waveArea.getX() + fadeW, waveArea.getY());
                fadeShade.lineTo(waveArea.getX(), waveArea.getBottom());
                fadeShade.closeSubPath();
                g.setColour(juce::Colours::black.withAlpha(0.38f));
                g.fillPath(fadeShade);

                g.setColour(juce::Colours::white.withAlpha(0.85f));
                g.drawLine(waveArea.getX(), waveArea.getBottom(), waveArea.getX() + fadeW, waveArea.getY(), 1.5f);
            }

            // Fade-Out curve overlay
            if (clip.fadeOutSeconds > 0.002)
            {
                const float fadeW = juce::jmin(waveArea.getWidth(), static_cast<float>(clip.fadeOutSeconds * pixelsPerSecond));
                juce::Path fadeShade;
                fadeShade.startNewSubPath(waveArea.getRight() - fadeW, waveArea.getY());
                fadeShade.lineTo(waveArea.getRight(), waveArea.getY());
                fadeShade.lineTo(waveArea.getRight(), waveArea.getBottom());
                fadeShade.closeSubPath();
                g.setColour(juce::Colours::black.withAlpha(0.38f));
                g.fillPath(fadeShade);

                g.setColour(juce::Colours::white.withAlpha(0.85f));
                g.drawLine(waveArea.getRight() - fadeW, waveArea.getY(), waveArea.getRight(), waveArea.getBottom(), 1.5f);
            }

            // Corner fade handles (visible when hovered or selected)
            if ((hovered || isClipSelected) && clipRect.getWidth() >= 32.0f)
            {
                const float fiX = juce::jlimit(waveArea.getX(), waveArea.getRight() - 6.0f,
                                               waveArea.getX() + static_cast<float>(clip.fadeInSeconds * pixelsPerSecond));
                const float foX = juce::jlimit(waveArea.getX() + 6.0f, waveArea.getRight(),
                                               waveArea.getRight() - static_cast<float>(clip.fadeOutSeconds * pixelsPerSecond));

                g.setColour(juce::Colours::white.withAlpha(0.9f));
                g.fillEllipse(fiX - 3.5f, waveArea.getY() + 1.0f, 7.0f, 7.0f);
                g.fillEllipse(foX - 3.5f, waveArea.getY() + 1.0f, 7.0f, 7.0f);
            }
        }

        // Outer border
        g.setColour(isClipSelected ? juce::Colours::white : baseCol.withAlpha(0.65f));
        g.drawRoundedRectangle(clipRect.reduced(0.5f), 5.0f, isClipSelected ? 1.8f : 1.0f);
    }

    // Live growing red recording waveform overlay
    for (const auto& snap : liveSnaps)
    {
        if (snap.trackId != audioTrackId)
            continue;

        const auto area = getAudioClipArea();
        const float rx1 = static_cast<float>(snap.startBeats * secPerBeat * pixelsPerSecond);
        const float rw = juce::jmax(18.0f, static_cast<float>(snap.durationSeconds * pixelsPerSecond));
        const juce::Rectangle<float> recRect(rx1, area.getY(), rw, area.getHeight());

        const juce::Colour recCol(0xFFE63946);
        g.setColour(recCol.withAlpha(0.28f));
        g.fillRoundedRectangle(recRect, 5.0f);

        auto headerRect = recRect.withHeight(18.0f);
        g.setColour(recCol.withAlpha(0.92f));
        g.fillRoundedRectangle(headerRect, 4.0f);
        g.setColour(juce::Colours::white);
        g.setFont(juce::Font(10.5f, juce::Font::bold));
        g.drawFittedText("REC " + juce::String(snap.durationSeconds, 1) + "s",
                         headerRect.toNearestInt().reduced(6, 0),
                         juce::Justification::centredLeft, 1);

        auto waveArea = recRect.withTrimmedTop(19.0f).reduced(1.0f, 2.0f);
        if (!snap.peakEnvelope.empty() && waveArea.getWidth() > 4.0f && waveArea.getHeight() > 8.0f)
        {
            juce::Graphics::ScopedSaveState clipState(g);
            g.reduceClipRegion(waveArea.toNearestInt());

            const float centerY = waveArea.getCentreY();
            const float halfH = waveArea.getHeight() * 0.45f;
            const int numPeaks = (int)snap.peakEnvelope.size();
            const float barW = waveArea.getWidth() / static_cast<float>(juce::jmax(1, numPeaks));

            g.setColour(juce::Colour(0xFFFF8A80));
            for (int i = 0; i < numPeaks; ++i)
            {
                const float amp = juce::jlimit(0.03f, 1.0f, snap.peakEnvelope[(size_t)i]);
                const float x = waveArea.getX() + static_cast<float>(i) * barW;
                const float h = amp * halfH * 2.0f;
                g.fillRect(x, centerY - h * 0.5f, juce::jmax(1.0f, barW), h);
            }
        }

        g.setColour(recCol.brighter(0.25f));
        g.drawRoundedRectangle(recRect.reduced(0.5f), 5.0f, 1.6f);
    }
}

void TrackLaneContent::paintHybridClips(juce::Graphics& g)
{
    if (projectState == nullptr)
        return;

    const auto clips = projectState->getMidiClipsForTrack(trackIndex);
    if (clips.empty())
    {
        g.setColour(AppColours::textDisabled.withAlpha(0.6f));
        g.setFont(juce::Font(juce::FontOptions(11.5f)));
        g.drawText("Empty MIDI lane - double-click to open Piano Roll",
                   12, 0, 320, getHeight(), juce::Justification::centredLeft);
        return;
    }

    const double bpm = (currentBPM > 0)
        ? static_cast<double>(currentBPM)
        : getProjectGenerationBpmOrFallback(projectState, 120.0);
    const double secondsPerBeat = 60.0 / juce::jmax(40.0, bpm);
    const float pixelsPerSecond = 100.0f * hZoom;

    // Collect notes belonging to this track and bucket them by owning MIDI clip
    std::map<juce::String, std::vector<MiniNote>> notesByClipId;
    int minPitch = 127;
    int maxPitch = 0;

    auto notesNode = projectState->getState().getChildWithName(Project::IDs::NOTES);
    if (notesNode.isValid())
    {
        for (int i = 0; i < notesNode.getNumChildren(); ++i)
        {
            const auto n = notesNode.getChild(i);
            if (!n.hasType(Project::IDs::NOTE))
                continue;
            if (static_cast<int>(n.getProperty(Project::IDs::channel, 0)) != trackIndex)
                continue;

            MiniNote mn;
            mn.startBeats = static_cast<double>(n.getProperty(Project::IDs::start, 0.0));
            mn.lengthBeats = juce::jmax(0.125, static_cast<double>(n.getProperty(Project::IDs::length, 0.25)));
            mn.pitch = static_cast<int>(n.getProperty(Project::IDs::noteNumber, 60));

            minPitch = juce::jmin(minPitch, mn.pitch);
            maxPitch = juce::jmax(maxPitch, mn.pitch);

            for (const auto& c : clips)
            {
                if (Project::ProjectState::doesNoteBelongToMidiClip(n, c, clips))
                {
                    notesByClipId[c.clipId].push_back(mn);
                    break;
                }
            }
        }
    }

    if (minPitch > maxPitch)
    {
        minPitch = 48;
        maxPitch = 72;
    }

    const int pitchSpan = juce::jmax(12, maxPitch - minPitch + 4);
    const auto clipBoundsVis = g.getClipBounds();

    for (const auto& clip : clips)
    {
        const bool isBeingDragged = (isDraggingMidiClip && midiDragExceededDeadzone && clip.clipId == draggingMidiClipId);
        const double previewDelta = isBeingDragged ? midiDragPreviewDeltaBeats : 0.0;
        const auto clipRect = getMidiClipRectForData(clip, previewDelta);

        if (clipRect.getRight() < static_cast<float>(clipBoundsVis.getX()) - 12.0f
            || clipRect.getX() > static_cast<float>(clipBoundsVis.getRight()) + 12.0f)
        {
            continue;
        }

        const bool isClipSelected = (clip.clipId == selectedMidiClipId);
        const juce::Colour baseCol = clip.muted
            ? juce::Colour(0xFF607D8B)
            : (clip.colour != 0u ? juce::Colour(clip.colour) : trackColour);

        // Clip body (Audio-Clip visual parity)
        g.setColour(baseCol.withAlpha(clip.muted ? 0.12f : (isClipSelected ? 0.28f : (selected ? 0.22f : (hovered ? 0.19f : 0.15f)))));
        g.fillRoundedRectangle(clipRect, 5.0f);

        // Header bar (18 px)
        auto headerRect = clipRect.withHeight(18.0f);
        g.setColour(baseCol.withAlpha(clip.muted ? 0.40f : (isClipSelected ? 0.92f : (selected ? 0.85f : 0.68f))));
        g.fillRoundedRectangle(headerRect, 4.0f);

        juce::String clipTitle = clip.name.isNotEmpty()
            ? clip.name
            : (trackName.isNotEmpty() ? trackName : juce::String("MIDI Clip"));
        if (clip.muted)
            clipTitle += " [MUTE]";

        g.setColour(juce::Colours::white);
        g.setFont(juce::Font(juce::FontOptions(10.5f, juce::Font::bold)));
        g.drawFittedText(clipTitle, headerRect.toNearestInt().reduced(6, 0),
                         juce::Justification::centredLeft, 1);

        // Mini piano-roll note silhouettes inside clip body
        auto noteArea = clipRect.withTrimmedTop(21.0f).reduced(3.0f, 3.0f);
        if (noteArea.getHeight() >= 8.0f)
        {
            if (auto it = notesByClipId.find(clip.clipId); it != notesByClipId.end() && !it->second.empty())
            {
                g.setColour(clip.muted
                    ? juce::Colours::lightgrey.withAlpha(0.38f)
                    : baseCol.brighter(0.45f).withAlpha(0.92f));
                const float noteH = juce::jlimit(2.0f, 5.5f, noteArea.getHeight() / static_cast<float>(juce::jmin(18, pitchSpan)));
                for (const auto& mn : it->second)
                {
                    const double effStart = juce::jmax(0.0, mn.startBeats + previewDelta);
                    const float nx1 = static_cast<float>(effStart * secondsPerBeat * pixelsPerSecond);
                    const float nx2 = static_cast<float>((effStart + mn.lengthBeats) * secondsPerBeat * pixelsPerSecond);
                    const float clampedX1 = juce::jmax(noteArea.getX(), nx1);
                    const float clampedW = juce::jmax(2.5f, juce::jmin(noteArea.getRight(), nx2) - clampedX1);
                    if (clampedX1 >= noteArea.getRight())
                        continue;

                    const float normPitch = static_cast<float>(mn.pitch - minPitch) / static_cast<float>(pitchSpan);
                    const float ny = noteArea.getBottom() - noteH - normPitch * (noteArea.getHeight() - noteH);
                    g.fillRoundedRectangle(clampedX1, ny, clampedW, noteH, 1.0f);
                }
            }
        }

        // Outer border (1.8f white selection border matching Audio Clips)
        g.setColour(isClipSelected ? juce::Colours::white : (selected ? baseCol.brighter(0.2f) : baseCol.withAlpha(0.55f)));
        g.drawRoundedRectangle(clipRect.reduced(0.5f), 5.0f, isClipSelected ? 1.8f : (selected ? 1.4f : 1.0f));
    }
}

void TrackLaneContent::resized()
{
    if (pianoRoll && expanded && trackType != TrackType::Audio)
    {
        pianoRoll->setBounds(getLocalBounds());
        pianoRoll->setHorizontalZoom(hZoom);
    }
    if (trackType == TrackType::Audio)
    {
        layoutAudioControlsStrip();
    }
}


//==============================================================================
// LanesCanvasComponent - paints section bands aligned with TrackListComponent
//==============================================================================

void ArrangementView::LanesCanvasComponent::paint(juce::Graphics& g)
{
    g.fillAll(AppColours::background);

    auto drawSectionBand = [&](int y, const juce::String& title, juce::Colour col)
    {
        g.setColour(juce::Colour(0xFF1A1A1A));
        g.fillRect(0, y, getWidth(), sectionHeaderHeight);
        g.setColour(col.withAlpha(0.28f));
        g.drawHorizontalLine(y + sectionHeaderHeight - 1, 0.0f, (float)getWidth());
        g.setColour(col.withAlpha(0.45f));
        g.setFont(juce::Font(9.0f, juce::Font::bold));
        g.drawText(title, 8, y, 160, sectionHeaderHeight, juce::Justification::centredLeft);
    };

    if (sectionLayout.hasMidi)
        drawSectionBand(sectionLayout.midiHeaderY, "MIDI TRACKS", juce::Colour(0xFF00D4AA));
    if (sectionLayout.hasAudio)
        drawSectionBand(sectionLayout.audioHeaderY, "AUDIO TRACKS", juce::Colour(0xFF2196F3));
}

//==============================================================================
// ArrangementView
//==============================================================================

ArrangementView::ArrangementView(mmg::AudioEngine& engine)
    : audioEngine(engine)
{
    setWantsKeyboardFocus(true);
    setupToolbar();

    // Track list on left
    trackList.setInputChannelNamesProvider([this]() {
        return audioEngine.getAvailableInputChannelNames();
    });
    trackList.addListener(this);
    addAndMakeVisible(trackList);
    
    // Lanes viewport
    lanesContent.onBackgroundClicked = [this]() {
        if (repairedHighlightActive)
            clearRepairedHighlight();
    };
    lanesViewport.setViewedComponent(&lanesContent, false);
    lanesViewport.setScrollBarsShown(true, true);
    lanesViewport.onVisibleAreaChanged = [this](const juce::Rectangle<int>& newVisibleArea) {
        if (isSyncingScroll)
            return;
        isSyncingScroll = true;
        trackList.getViewport().setViewPosition(0, newVisibleArea.getY());
        syncScrollFromViewport();
        isSyncingScroll = false;
    };
    addAndMakeVisible(lanesViewport);
    
    // Synchronize scrollbars (single authoritative vertical scrollbar on right lanesViewport)
    lanesViewport.getVerticalScrollBar().addListener(this);
    lanesViewport.getHorizontalScrollBar().addListener(this);
    
    // Listen to AudioEngine for playhead & live meter updates
    audioEngine.addListener(this);
    playheadPosition = audioEngine.getPlaybackPosition();
    startTimerHz(30);

    syncTrackLanes();
    updateRangeReadout();
    updateMixModeButtonState();
}

ArrangementView::~ArrangementView()
{
    stopTimer();
    audioEngine.removeListener(this);

    lanesViewport.onVisibleAreaChanged = nullptr;
    lanesViewport.getVerticalScrollBar().removeListener(this);
    lanesViewport.getHorizontalScrollBar().removeListener(this);
    
    if (projectState)
        projectState->removeStateListener(this);
    
    trackList.removeListener(this);
}

void ArrangementView::setupToolbar()
{
    snapLabel.setFont(juce::Font(11.5f, juce::Font::bold));
    snapLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
    snapLabel.setJustificationType(juce::Justification::centredRight);
    addAndMakeVisible(snapLabel);

    snapCombo.addItem("Off", 1);
    snapCombo.addItem("1 Bar", 2);
    snapCombo.addItem("1/2", 3);
    snapCombo.addItem("1/4", 4);
    snapCombo.addItem("1/8", 5);
    snapCombo.addItem("1/16", 6);
    snapCombo.setSelectedId(4, juce::dontSendNotification);
    snapCombo.setTooltip("Grid snap resolution for ruler scrubbing and bar-range selection");
    snapCombo.onChange = [this]() {
        switch (snapCombo.getSelectedId())
        {
            case 1: snapDivisionPerBar = 0;  break;
            case 2: snapDivisionPerBar = 1;  break;
            case 3: snapDivisionPerBar = 2;  break;
            case 4: snapDivisionPerBar = 4;  break;
            case 5: snapDivisionPerBar = 8;  break;
            case 6: snapDivisionPerBar = 16; break;
            default: snapDivisionPerBar = 4; break;
        }
        for (auto* lane : trackLanes)
            lane->setSnapDivisionPerBar(snapDivisionPerBar);
        repaint();
    };
    addAndMakeVisible(snapCombo);

    loopRangeButton.setClickingTogglesState(true);
    updateLoopRangeButtonAppearance();
    loopRangeButton.setTooltip("Toggle playback loop brace (drag top strip of ruler to adjust bar range)");
    loopRangeButton.onClick = [this]() {
        loopRangeEnabled = loopRangeButton.getToggleState();
        hasCustomLoopRange = hasCustomLoopRange || loopRangeEnabled;
        syncLoopRegionToEngine(loopRangeEnabled);
        audioEngine.setLooping(loopRangeEnabled);
        repaint();
    };
    addAndMakeVisible(loopRangeButton);

    rangeReadoutLabel.setFont(juce::Font(11.5f, juce::Font::bold));
    rangeReadoutLabel.setColour(juce::Label::textColourId, AppColours::primaryLight);
    rangeReadoutLabel.setJustificationType(juce::Justification::centred);
    rangeReadoutLabel.setTooltip("Active bar range for Loop & Regenerate (drag top strip of ruler to select bars; double-click ruler to move playhead)");
    addAndMakeVisible(rangeReadoutLabel);

    regenerateRangeButton.setColour(juce::TextButton::buttonColourId, AppColours::primary);
    regenerateRangeButton.setColour(juce::TextButton::textColourOffId, juce::Colours::white);
    regenerateRangeButton.setTooltip("Regenerate the selected bar range through the backend (/regenerate)");
    regenerateRangeButton.onClick = [this]() {
        juce::StringArray targetTracks;
        if (focusedTrackIndex >= 0)
        {
            if (auto* h = trackList.getTrackHeader(focusedTrackIndex))
                targetTracks.add(h->getTrackName());
        }
        const int sBar = juce::jmin(selectionStartBar, selectionEndBar);
        const int eBar = juce::jmax(sBar + 1, juce::jmax(selectionStartBar, selectionEndBar));
        listeners.call([&](Listener& l) {
            l.arrangementRegenerateRequested(sBar, eBar, targetTracks);
        });
    };
    addAndMakeVisible(regenerateRangeButton);

    mixModeButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    mixModeButton.setColour(juce::TextButton::buttonOnColourId, AppColours::accent);
    mixModeButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    mixModeButton.setColour(juce::TextButton::textColourOnId, juce::Colours::black);
    mixModeButton.setTooltip("Toggle between Mastered WAV render and Live Multi-Track Mix (Vol/Pan/M/S active in Live Mix)");
    mixModeButton.onClick = [this]() {
        if (!audioEngine.hasAudioFileLoaded() || !audioEngine.hasMidiLoaded())
            return;

        const bool nextLive = audioEngine.isUsingAudioFilePlayback();
        if (onPlaybackModeToggled)
        {
            onPlaybackModeToggled(nextLive);
            return;
        }

        audioEngine.setPreferLiveTracksMix(nextLive);
        setMasterWavPlaybackMode(!nextLive);
        updateMixModeButtonState();
    };
    addAndMakeVisible(mixModeButton);

    followPlayheadButton.setClickingTogglesState(true);
    followPlayheadButton.setToggleState(true, juce::dontSendNotification);
    followPlayheadButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    followPlayheadButton.setColour(juce::TextButton::buttonOnColourId, AppColours::primary);
    followPlayheadButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    followPlayheadButton.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
    followPlayheadButton.setTooltip("Auto-scroll timeline viewport to follow playhead during playback");
    followPlayheadButton.onClick = [this]() {
        followPlayhead = followPlayheadButton.getToggleState();
    };
    addAndMakeVisible(followPlayheadButton);

    viewModeButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    viewModeButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    viewModeButton.setTooltip("Toggle all tracks between Hybrid Clip Blocks and Expanded Inline Piano Roll");
    viewModeButton.onClick = [this]() {
        allExpanded = !allExpanded;
        viewModeButton.setButtonText(allExpanded ? "Clips View" : "Expand All");
        trackList.setAllTracksExpanded(allExpanded);
    };
    addAndMakeVisible(viewModeButton);

    for (auto* btn : { &zoomOutButton, &zoomFitButton, &zoomInButton })
    {
        btn->setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
        btn->setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
        addAndMakeVisible(*btn);
    }
    zoomOutButton.setTooltip("Zoom out timeline");
    zoomFitButton.setTooltip("Fit entire arrangement in view");
    zoomInButton.setTooltip("Zoom in timeline");

    zoomOutButton.onClick = [this]() { setHorizontalZoom(hZoom * 0.8f); };
    zoomFitButton.onClick = [this]() { zoomToShowFullSong(); };
    zoomInButton.onClick  = [this]() { setHorizontalZoom(hZoom * 1.25f); };
}

//==============================================================================
void ArrangementView::setProjectState(Project::ProjectState* state)
{
    if (projectState == state && projectState != nullptr)
    {
        refreshFromProjectState();
        return;
    }

    if (projectState)
        projectState->removeStateListener(this);
    
    projectState = state;
    
    if (projectState)
    {
        projectState->addStateListener(this);
        for (auto* lane : trackLanes)
            lane->setProjectState(projectState);
        refreshFromProjectState();
    }
}

void ArrangementView::refreshFromProjectState()
{
    if (!projectState)
        return;

    // Pick up newly imported native song BPM before syncing lanes and fitting song zoom
    if (auto genNode = projectState->getState().getChildWithName(Project::IDs::GENERATION);
        genNode.isValid() && genNode.hasProperty(Project::IDs::bpm))
    {
        const int importedBpm = juce::jlimit(40, 240, (int)std::round((double)genNode.getProperty(Project::IDs::bpm)));
        if (importedBpm >= 40 && importedBpm <= 240)
            currentBPM = importedBpm;
    }

    trackList.bindToProject(*projectState);
    syncTrackLanes();

    for (auto* lane : trackLanes)
        lane->setBPM(currentBPM);

    syncLaneAppearances();
    refreshTrackTakeBadges();
    hasCustomLoopRange = false;
    updateMixModeButtonState();
    zoomToShowFullSong();
}

void ArrangementView::refreshTrackTakeBadges()
{
    trackList.refreshTrackTakeBadges();
}

void ArrangementView::zoomToShowFullSong()
{
    if (!projectState)
        return;
    
    double maxTime = 0.0;
    const double bpm = (currentBPM > 0)
        ? (double)currentBPM
        : getProjectGenerationBpmOrFallback(projectState, 120.0);
    const double secondsPerBeat = 60.0 / juce::jmax(40.0, bpm);

    auto notesNode = projectState->getState().getChildWithName(Project::IDs::NOTES);
    if (notesNode.isValid())
    {
        for (int i = 0; i < notesNode.getNumChildren(); ++i)
        {
            auto noteNode = notesNode.getChild(i);
            double startBeats = noteNode.getProperty(Project::IDs::start);
            double lengthBeats = noteNode.getProperty(Project::IDs::length);
            double endTime = (startBeats + lengthBeats) * secondsPerBeat;
            maxTime = juce::jmax(maxTime, endTime);
        }
    }

    // Also scan linear Audio Clips and explicit MIDI Clips so project bounds fit properly
    auto mixerNode = projectState->getMixerNode();
    if (mixerNode.isValid())
    {
        for (const auto& trackNode : mixerNode)
        {
            if (Project::ProjectState::isAudioTrack(trackNode))
            {
                auto clipsNode = trackNode.getChildWithName(Project::IDs::AUDIO_CLIPS);
                if (!clipsNode.isValid())
                    continue;
                for (const auto& clipNode : clipsNode)
                {
                    if (!clipNode.hasType(Project::IDs::AUDIO_CLIP))
                        continue;
                    const double startBeats = (double)clipNode.getProperty(Project::IDs::startBeats, 0.0);
                    const double durSec = (double)clipNode.getProperty(Project::IDs::durationSeconds, 0.0);
                    const double endTime = startBeats * secondsPerBeat + durSec;
                    maxTime = juce::jmax(maxTime, endTime);
                }
            }
            else if (trackNode.hasType(Project::IDs::TRACK))
            {
                auto midiClipsNode = trackNode.getChildWithName(Project::IDs::MIDI_CLIPS);
                if (!midiClipsNode.isValid())
                    continue;
                for (const auto& clipNode : midiClipsNode)
                {
                    if (!clipNode.hasType(Project::IDs::MIDI_CLIP))
                        continue;
                    const double endBeats = (double)clipNode.getProperty(Project::IDs::endBeats, 0.0);
                    maxTime = juce::jmax(maxTime, endBeats * secondsPerBeat);
                }
            }
        }
    }
    
    maxTime = juce::jmax(maxTime * 1.12, 16.0);
    int viewportWidth = lanesViewport.getWidth() - 20;
    if (viewportWidth > 0 && maxTime > 0)
    {
        float pixelsPerSecond = (float)viewportWidth / (float)maxTime;
        float newZoom = pixelsPerSecond / 100.0f;
        setHorizontalZoom(juce::jlimit(0.15f, 3.0f, newZoom));
    }
}

void ArrangementView::setBPM(int bpm)
{
    currentBPM = juce::jlimit(40, 240, bpm);
    for (auto* lane : trackLanes)
        lane->setBPM(currentBPM);
    if (hasCustomLoopRange || loopRangeEnabled)
        syncLoopRegionToEngine(false);
    repaint();
}

void ArrangementView::setHorizontalZoom(float zoom)
{
    hZoom = juce::jlimit(0.1f, 10.0f, zoom);
    for (auto* lane : trackLanes)
        lane->setHorizontalZoom(hZoom);
    updateLanesLayout();
    repaint();
}

//==============================================================================
void ArrangementView::paint(juce::Graphics& g)
{
    g.fillAll(AppColours::background);

    // Top DAW toolbar surface
    auto toolbarBounds = getLocalBounds().removeFromTop(toolbarHeight);
    g.setColour(AppColours::surface);
    g.fillRect(toolbarBounds);
    g.setColour(AppColours::border);
    g.drawHorizontalLine(toolbarHeight - 1, 0.0f, (float)getWidth());
    
    // Timeline ruler directly below toolbar
    auto rulerBounds = getLocalBounds().withTrimmedTop(toolbarHeight).removeFromTop(rulerHeight);
    auto headerCorner = rulerBounds.removeFromLeft(trackListWidth);
    g.setColour(AppColours::surface.darker(0.12f));
    g.fillRect(headerCorner);
    g.setColour(AppColours::border);
    g.drawHorizontalLine(headerCorner.getBottom() - 1, (float)headerCorner.getX(), (float)headerCorner.getRight());
    g.drawVerticalLine(headerCorner.getRight() - 1, (float)headerCorner.getY(), (float)headerCorner.getBottom());

    g.setColour(AppColours::textSecondary);
    g.setFont(juce::Font(11.0f, juce::Font::bold));
    g.drawText("TRACKS", headerCorner.reduced(10, 0), juce::Justification::centredLeft);

    drawTimelineRuler(g, rulerBounds);
    
    if (hasFocusedTrack())
    {
        auto* header = trackList.getTrackHeader(focusedTrackIndex);
        juce::String focusLabel = "FOCUSED: " + (header ? header->getTrackName() : "Track " + juce::String(focusedTrackIndex + 1))
                                + " (Right-click to exit)";
        g.setColour(AppColours::accent);
        g.setFont(juce::Font(11.0f, juce::Font::bold));
        g.drawText(focusLabel, rulerBounds.reduced(10, 0), juce::Justification::centredRight);
    }
}

void ArrangementView::resized()
{
    auto bounds = getLocalBounds();

    // Top DAW Editing Toolbar (36 px)
    auto toolbar = bounds.removeFromTop(toolbarHeight).reduced(8, 5);
    snapLabel.setBounds(toolbar.removeFromLeft(34));
    toolbar.removeFromLeft(4);
    snapCombo.setBounds(toolbar.removeFromLeft(66));
    toolbar.removeFromLeft(6);
    loopRangeButton.setBounds(toolbar.removeFromLeft(48));
    toolbar.removeFromLeft(5);
    rangeReadoutLabel.setBounds(toolbar.removeFromLeft(70));
    toolbar.removeFromLeft(5);
    regenerateRangeButton.setBounds(toolbar.removeFromLeft(86));

    zoomInButton.setBounds(toolbar.removeFromRight(26));
    toolbar.removeFromRight(3);
    zoomFitButton.setBounds(toolbar.removeFromRight(34));
    toolbar.removeFromRight(3);
    zoomOutButton.setBounds(toolbar.removeFromRight(26));
    toolbar.removeFromRight(6);
    viewModeButton.setBounds(toolbar.removeFromRight(78));
    toolbar.removeFromRight(6);
    followPlayheadButton.setBounds(toolbar.removeFromRight(52));
    toolbar.removeFromRight(6);
    mixModeButton.setBounds(toolbar.removeFromRight(108));

    // Timeline ruler space
    bounds.removeFromTop(rulerHeight);
    
    // Track list on left
    trackList.setBounds(bounds.removeFromLeft(trackListWidth));
    
    // Lanes viewport takes remaining area
    lanesViewport.setBounds(bounds);
    updateLanesLayout();
}

void ArrangementView::mouseWheelMove(const juce::MouseEvent& event, const juce::MouseWheelDetails& wheel)
{
    if (event.mods.isCtrlDown() || event.mods.isCommandDown())
    {
        float zoomFactor = wheel.deltaY > 0 ? 1.15f : 0.87f;
        setHorizontalZoom(hZoom * zoomFactor);
        return;
    }

    const auto posInView = event.getEventRelativeTo(this).getPosition();
    const bool overTrackList = (event.originalComponent == &trackList)
        || trackList.isParentOf(event.originalComponent)
        || trackList.getBounds().contains(posInView);

    if (overTrackList && !event.mods.isShiftDown() && std::abs(wheel.deltaY) >= std::abs(wheel.deltaX))
    {
        const int maxScrollY = juce::jmax(0, lanesContent.getHeight() - lanesViewport.getMaximumVisibleHeight());
        if (maxScrollY > 0 && wheel.deltaY != 0.0f)
        {
            const float scaled = wheel.deltaY * 224.0f;
            const int deltaPx = juce::roundToInt(scaled < 0.0f ? juce::jmin(scaled, -1.0f)
                                                               : juce::jmax(scaled,  1.0f));
            const int newY = juce::jlimit(0, maxScrollY, lanesViewport.getViewPositionY() - deltaPx);
            lanesViewport.setViewPosition(lanesViewport.getViewPositionX(), newY);
        }
        return;
    }

    lanesViewport.useMouseWheelMoveIfNeeded(event.getEventRelativeTo(&lanesViewport), wheel);
}

double ArrangementView::snapTimeSeconds(double rawSeconds) const
{
    if (snapDivisionPerBar <= 0 || currentBPM <= 0)
        return juce::jmax(0.0, rawSeconds);

    const double secondsPerBar = (60.0 / (double)currentBPM) * 4.0;
    const double step = secondsPerBar / (double)snapDivisionPerBar;
    return juce::jmax(0.0, std::round(rawSeconds / step) * step);
}

int ArrangementView::barIndexFromRulerX(float x) const
{
    const float pixelsPerSecond = 100.0f * hZoom;
    if (pixelsPerSecond <= 0.0f || currentBPM <= 0)
        return 0;

    const double secondsPerBar = (60.0 / (double)currentBPM) * 4.0;
    const double timeSec = ((double)(x - (float)trackListWidth) + (double)lanesViewport.getViewPositionX()) / (double)pixelsPerSecond;
    return juce::jmax(0, (int)std::floor(timeSec / secondsPerBar));
}

void ArrangementView::mouseDown(const juce::MouseEvent& event)
{
    if (repairedHighlightActive)
        clearRepairedHighlight();

    if (event.mods.isPopupMenu())
    {
        showContextMenu(event);
        return;
    }

    const int rulerTop = toolbarHeight;
    const int rulerBottom = toolbarHeight + rulerHeight;
    if (event.mods.isLeftButtonDown() && event.y >= rulerTop && event.y <= rulerBottom && event.x >= trackListWidth)
    {
        // Top 16px of ruler (section/loop strip) or Shift-click sets bar range for Loop & Regenerate
        if (event.y < rulerTop + 16 || event.mods.isShiftDown())
        {
            if (event.getNumberOfClicks() <= 1)
            {
                preDragSelectionStartBar = selectionStartBar;
                preDragSelectionEndBar = selectionEndBar;
                preDragHasCustomLoopRange = hasCustomLoopRange;
                capturedPreDragSelection = true;
            }
            isDraggingRange = true;
            hasCustomLoopRange = true;
            rangeDragAnchorBar = barIndexFromRulerX(event.position.x);
            selectionStartBar = rangeDragAnchorBar;
            selectionEndBar = rangeDragAnchorBar + 1;
            updateRangeReadout();
            syncLoopRegionToEngine(false);
            repaint();
        }
        else
        {
            capturedPreDragSelection = false;
            // Playhead is activated via double-click in the timeline ruler, or by grabbing
            // directly on the playhead handle itself to scrub smoothly.
            const double pixelsPerSecond = 100.0 * (double)hZoom;
            const double playheadScreenX = (double)trackListWidth
                                         + playheadPosition * pixelsPerSecond
                                         - (double)lanesViewport.getViewPositionX();
            if (std::abs((double)event.position.x - playheadScreenX) <= 12.0)
            {
                isScrubbingPlayhead = true;
                seekFromRulerX(event.position.x);
            }
        }
    }
}

void ArrangementView::mouseDoubleClick(const juce::MouseEvent& event)
{
    const int rulerTop = toolbarHeight;
    const int rulerBottom = toolbarHeight + rulerHeight;
    if (event.mods.isLeftButtonDown()
        && event.y >= rulerTop && event.y <= rulerBottom
        && event.x >= trackListWidth)
    {
        // Double-click in the timeline ruler activates/moves the playhead to that position.
        // If the first click landed in the top 16px loop strip, restore the previous bar
        // range so double-clicking to move the playhead never destroys a highlighted chorus.
        isDraggingRange = false;
        if (capturedPreDragSelection)
        {
            selectionStartBar = preDragSelectionStartBar;
            selectionEndBar = preDragSelectionEndBar;
            hasCustomLoopRange = preDragHasCustomLoopRange;
            capturedPreDragSelection = false;
            updateRangeReadout();
            syncLoopRegionToEngine(false);
        }
        seekFromRulerX(event.position.x);
        repaint();
    }
}

void ArrangementView::mouseDrag(const juce::MouseEvent& event)
{
    if (isDraggingRange)
    {
        const int curBar = barIndexFromRulerX(event.position.x);
        selectionStartBar = juce::jmin(rangeDragAnchorBar, curBar);
        selectionEndBar = juce::jmax(rangeDragAnchorBar, curBar) + 1;
        updateRangeReadout();
        syncLoopRegionToEngine(false);
        repaint();
    }
    else if (isScrubbingPlayhead)
    {
        seekFromRulerX(event.position.x);
    }
}

void ArrangementView::mouseUp(const juce::MouseEvent&)
{
    if (isDraggingRange)
    {
        isDraggingRange = false;
        syncLoopRegionToEngine(loopRangeEnabled);
        repaint();
    }
    if (isScrubbingPlayhead)
    {
        isScrubbingPlayhead = false;
        repaint();
    }
}

void ArrangementView::updateRangeReadout()
{
    const int s = juce::jmin(selectionStartBar, selectionEndBar) + 1;
    const int e = juce::jmax(selectionStartBar, selectionEndBar);
    rangeReadoutLabel.setText("Bars " + juce::String(s) + "-" + juce::String(juce::jmax(s, e)),
                              juce::dontSendNotification);
}

void ArrangementView::updateLoopRangeButtonAppearance()
{
    loopRangeButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
    loopRangeButton.setColour(juce::TextButton::buttonOnColourId, AppColours::primary);
    loopRangeButton.setColour(juce::TextButton::textColourOffId, AppColours::textPrimary);
    loopRangeButton.setColour(juce::TextButton::textColourOnId, juce::Colours::white);
    loopRangeButton.repaint();
}

void ArrangementView::setLoopBarRangeFromExternal(int startBar0Inclusive, int endBar0Exclusive, bool enableLoop)
{
    const int maxSafeBars = juce::jmax(estimateSongBars(), 1024);
    const int clampedStart = juce::jlimit(0, maxSafeBars - 1, startBar0Inclusive);
    const int clampedEnd = juce::jlimit(clampedStart + 1, maxSafeBars, endBar0Exclusive);

    isDraggingRange = false;
    capturedPreDragSelection = false;
    selectionStartBar = clampedStart;
    selectionEndBar = clampedEnd;
    hasCustomLoopRange = true;
    loopRangeEnabled = enableLoop;

    updateRangeReadout();
    loopRangeButton.setToggleState(loopRangeEnabled, juce::dontSendNotification);
    updateLoopRangeButtonAppearance();
    repaint();
}

void ArrangementView::clearExternalLoopState()
{
    loopRangeEnabled = false;
    hasCustomLoopRange = false;
    loopRangeButton.setToggleState(false, juce::dontSendNotification);
    updateLoopRangeButtonAppearance();
    repaint();
}

void ArrangementView::syncLoopRegionToEngine(bool snapPlayheadIfOutside)
{
    if (currentBPM <= 0)
        return;

    const int sBar = juce::jmin(selectionStartBar, selectionEndBar);
    const int eBar = juce::jmax(sBar + 1, juce::jmax(selectionStartBar, selectionEndBar));
    const double secondsPerBar = (60.0 / (double)currentBPM) * 4.0;
    const double loopStartSec = (double)sBar * secondsPerBar;
    const double loopEndSec = (double)eBar * secondsPerBar;

    if (hasCustomLoopRange || loopRangeEnabled)
        audioEngine.setLoopRegion(loopStartSec, loopEndSec);
    else
        audioEngine.setLoopRegion(-1.0, -1.0);

    if (snapPlayheadIfOutside)
    {
        const double curPos = audioEngine.getPlaybackPosition();
        if (curPos < loopStartSec - 0.01 || curPos >= loopEndSec - 0.01)
        {
            playheadPosition = loopStartSec;
            audioEngine.setPlaybackPosition(loopStartSec);
        }
    }
}

void ArrangementView::setMasterWavPlaybackMode(bool isMasterWav)
{
    const bool hasAudio = audioEngine.hasAudioFileLoaded();
    const bool hasMidi = audioEngine.hasMidiLoaded();
    const bool canToggle = hasAudio && hasMidi;
    const juce::String label = isMasterWav ? "Master WAV" : "Live Mix";
    const juce::String tooltip = isMasterWav
        ? "Master WAV reference active - MIDI track faders & Aux sends are bypassed. Click to switch to Live Mix or move any MIDI fader/send."
        : "Live Mix active - real-time per-track faders, stereo meters, Aux Sends & Master. Click to A/B Master WAV reference.";

    const bool changed = (masterWavPlaybackMode != isMasterWav)
        || (mixModeButton.isEnabled() != canToggle)
        || (mixModeButton.getToggleState() != !isMasterWav)
        || (mixModeButton.getButtonText() != label)
        || (mixModeButton.getTooltip() != tooltip);

    masterWavPlaybackMode = isMasterWav;
    trackList.setMasterWavPlaybackMode(isMasterWav);
    mixModeButton.setEnabled(canToggle);
    mixModeButton.setToggleState(!isMasterWav, juce::dontSendNotification);
    mixModeButton.setButtonText(label);
    mixModeButton.setTooltip(tooltip);
    if (changed)
        repaint();
}

bool ArrangementView::isLeftTrackListVerticalScrollBarShown() const noexcept
{
    auto& leftVp = const_cast<TrackListComponent&>(trackList).getViewport();
    return leftVp.isVerticalScrollBarShown() || leftVp.getVerticalScrollBar().isVisible();
}

bool ArrangementView::isRightLanesVerticalScrollBarVisibleForTest() const noexcept
{
    return const_cast<SyncedViewport&>(lanesViewport).getVerticalScrollBar().isVisible();
}

int ArrangementView::getHeaderToLaneYDeltaForTrackForTest(int projectTrackIndex) const
{
    const auto* header = trackList.getTrackHeader(projectTrackIndex);
    const TrackLaneContent* lane = (projectTrackIndex >= 0 && projectTrackIndex < trackLanes.size())
        ? trackLanes[projectTrackIndex]
        : nullptr;
    if (header == nullptr || lane == nullptr)
        return std::numeric_limits<int>::min();

    const int headerY = getLocalPoint(header, juce::Point<int>(0, 0)).getY();
    const int laneY = getLocalPoint(lane, juce::Point<int>(0, 0)).getY();
    return headerY - laneY;
}

int ArrangementView::getTrackListScrollYForTest() const noexcept
{
    return trackList.getViewport().getViewPositionY();
}

int ArrangementView::getLanesScrollYForTest() const noexcept
{
    return lanesViewport.getViewPositionY();
}

void ArrangementView::setLanesScrollYForTest(int y)
{
    const int maxScrollY = juce::jmax(0, lanesContent.getHeight() - lanesViewport.getMaximumVisibleHeight());
    const int targetY = juce::jlimit(0, maxScrollY, y);
    lanesViewport.setViewPosition(lanesViewport.getViewPositionX(), targetY);
    isSyncingScroll = true;
    trackList.getViewport().setViewPosition(0, lanesViewport.getViewPositionY());
    isSyncingScroll = false;
}

void ArrangementView::scrollLanesVerticallyToBottomForTest()
{
    const int maxScrollY = juce::jmax(0, lanesContent.getHeight() - lanesViewport.getMaximumVisibleHeight());
    lanesViewport.setViewPosition(lanesViewport.getViewPositionX(), maxScrollY);
    isSyncingScroll = true;
    trackList.getViewport().setViewPosition(0, lanesViewport.getViewPositionY());
    isSyncingScroll = false;
}

void ArrangementView::setHighlightedSections(const juce::StringArray& sectionNames,
                                             const std::vector<std::pair<int, int>>& barRanges,
                                             const juce::StringArray& trackRoles)
{
    highlightedSectionNames = sectionNames;
    highlightedBarRanges = barRanges;
    highlightedTrackRoles = trackRoles;
    if (!sectionNames.isEmpty() || !barRanges.empty() || !trackRoles.isEmpty())
    {
        repairedHighlightActive = false;
        repairedTracks.clear();
        repairedBadgeText.clear();
    }
    repaint();
}

void ArrangementView::clearHighlightedSections()
{
    highlightedSectionNames.clear();
    highlightedBarRanges.clear();
    highlightedTrackRoles.clear();
    repaint();
}

void ArrangementView::setSongSections(const std::vector<CritiqueSectionSpec>& sections)
{
    songSections = sections;
    repaint();
}

bool ArrangementView::doesTrackMatchRoleList(const juce::String& trackName, const juce::StringArray& roles)
{
    if (roles.isEmpty())
        return true;

    const auto lowerName = trackName.trim().toLowerCase();

    // Check explicit parenthesized role tag first, e.g. "Guitar (Lead)", "Guitar (Keys)",
    // "Kick (Drums)", "Brass Stabs (Pad)". Also support explicit "Role: instrument" prefix
    // (e.g. "Pad: brass_stabs", "Keys: clavinet", "Lead: whine_lead").
    // When a track declares an explicit role tag, match strictly against that role so
    // "Brass Stabs (Pad)" matches "Pad" ONLY and never false-matches "Keys" or "Lead".
    juce::String explicitRoleTag;
    const int openParen = lowerName.lastIndexOfChar('(');
    const int closeParen = lowerName.lastIndexOfChar(')');
    if (openParen >= 0 && closeParen > openParen + 1)
    {
        explicitRoleTag = lowerName.substring(openParen + 1, closeParen).trim();
    }
    else
    {
        const int colonPos = lowerName.indexOfChar(':');
        if (colonPos > 0 && colonPos <= 16)
        {
            const auto candidate = lowerName.substring(0, colonPos).trim();
            if (candidate == "drums" || candidate == "drum" || candidate == "percussion"
                || candidate == "bass" || candidate == "keys" || candidate == "key"
                || candidate == "harmony" || candidate == "chords"
                || candidate == "lead" || candidate == "melody"
                || candidate == "pad" || candidate == "pads"
                || candidate == "strings" || candidate == "string"
                || candidate == "brass" || candidate == "horns"
                || candidate == "guitar" || candidate == "gtr"
                || candidate == "vocals" || candidate == "vocal" || candidate == "vox")
            {
                explicitRoleTag = candidate;
            }
        }
    }

    auto roleMatchesToken = [](const juce::String& role, const juce::String& haystack, bool strictRoleTag) -> bool {
        if (haystack == role)
            return true;
        if (role == "drums" || role == "drum" || role == "percussion")
        {
            return haystack.contains("drum") || haystack.contains("perc") || haystack.contains("kit")
                || haystack.contains("kick") || haystack.contains("snare") || haystack.contains("hat");
        }
        if (role == "bass")
        {
            return haystack.contains("bass") || haystack.contains("808") || haystack.contains("sub");
        }
        if (role == "pad" || role == "pads")
        {
            return haystack.contains("pad")
                || (!strictRoleTag && (haystack.contains("atmos") || haystack.contains("texture")));
        }
        if (role == "strings" || role == "string")
        {
            return haystack.contains("string") || haystack.contains("violin")
                || haystack.contains("cello") || haystack.contains("viola");
        }
        if (role == "brass" || role == "horns")
        {
            return haystack.contains("brass") || haystack.contains("horn")
                || haystack.contains("trumpet") || haystack.contains("trombone");
        }
        if (role == "guitar" || role == "gtr")
        {
            return haystack.contains("guitar") || haystack.contains("gtr");
        }
        if (role == "vocals" || role == "vocal" || role == "vox")
        {
            return haystack.contains("vocal") || haystack.contains("vox")
                || haystack.contains("voice") || haystack.contains("choir") || haystack.contains("sing");
        }
        if (role == "keys" || role == "key")
        {
            if (haystack.contains("pad"))
                return false;
            return haystack.contains("key") || haystack.contains("piano") || haystack.contains("rhodes")
                || haystack.contains("wurl") || haystack.contains("organ") || haystack.contains("clav")
                || haystack.contains("chord") || haystack.contains("harm") || haystack.contains("rhythm");
        }
        if (role == "harmony" || role == "chords")
        {
            return haystack.contains("key") || haystack.contains("piano") || haystack.contains("rhodes")
                || haystack.contains("wurl") || haystack.contains("organ") || haystack.contains("clav")
                || haystack.contains("pad") || haystack.contains("chord") || haystack.contains("harm")
                || haystack.contains("rhythm") || haystack.contains("string");
        }
        if (role == "lead" || role == "melody")
        {
            if (haystack.contains("pad"))
                return false;
            if (haystack.contains("lead") || haystack.contains("melod") || haystack.contains("solo")
                || haystack.contains("vocal") || haystack.contains("sax") || haystack.contains("flute")
                || haystack.contains("horn") || haystack.contains("brass"))
            {
                return true;
            }
            if (haystack.contains("synth"))
            {
                // Avoid false-matching "Synth Pad" / "Synth Bass" / "Synth Keys" as Lead
                if (!haystack.contains("pad") && !haystack.contains("bass")
                    && !haystack.contains("key") && !haystack.contains("chord"))
                    return true;
            }
            if (!strictRoleTag && (haystack.contains("guitar") || haystack.contains("gtr")))
            {
                // Bare guitar without keys/rhythm/chord/bass marker maps to Lead
                if (!haystack.contains("key") && !haystack.contains("rhythm")
                    && !haystack.contains("chord") && !haystack.contains("bass"))
                    return true;
            }
            return false;
        }
        return haystack.contains(role);
    };

    for (const auto& roleRaw : roles)
    {
        const auto role = roleRaw.trim().toLowerCase();
        if (role.isEmpty())
            continue;
        if (explicitRoleTag.isNotEmpty())
        {
            if (roleMatchesToken(role, explicitRoleTag, true))
                return true;
        }
        else
        {
            if (roleMatchesToken(role, lowerName, false))
                return true;
        }
    }
    return false;
}

bool ArrangementView::doesTrackMatchHighlightedRoles(const juce::String& trackName) const
{
    return doesTrackMatchRoleList(trackName, highlightedTrackRoles);
}

void ArrangementView::setRegeneratingHighlight(int startBar, int endBar, const juce::StringArray& tracks, bool active)
{
    regeneratingHighlightActive = active;
    if (active)
    {
        const int s = juce::jmax(0, startBar);
        const int e = juce::jmax(s + 1, endBar);
        regeneratingStartBar = s;
        regeneratingEndBar = e;
        regeneratingTracks = tracks;
        regeneratingPulsePhase = 0.0f;
        repairedHighlightActive = false;
        repairedTracks.clear();
        repairedBadgeText.clear();
    }
    else
    {
        regeneratingTracks.clear();
        regeneratingPulsePhase = 0.0f;
    }
    repaint();
}

void ArrangementView::clearRegeneratingHighlight()
{
    setRegeneratingHighlight(0, 0, {}, false);
}

juce::String ArrangementView::getRegeneratingBannerText() const
{
    if (!regeneratingHighlightActive)
        return {};
    juce::String text = "REGENERATING BARS "
        + juce::String(regeneratingStartBar + 1) + "-" + juce::String(regeneratingEndBar);
    if (!regeneratingTracks.isEmpty())
        text << " [" << regeneratingTracks.joinIntoString(", ") << "]";
    text << "...";
    return text;
}

void ArrangementView::setRepairedHighlight(int startBar,
                                           int endBar,
                                           const juce::StringArray& tracks,
                                           const juce::String& badgeText)
{
    const int s = juce::jmax(0, startBar);
    const int e = juce::jmax(s + 1, endBar);
    regeneratingHighlightActive = false;
    regeneratingTracks.clear();
    regeneratingPulsePhase = 0.0f;

    repairedHighlightActive = true;
    repairedStartBar = s;
    repairedEndBar = e;
    repairedTracks = tracks;
    repairedBadgeText = badgeText.trim();
    repaint();
}

void ArrangementView::clearRepairedHighlight()
{
    if (!repairedHighlightActive && repairedTracks.isEmpty() && repairedBadgeText.isEmpty())
        return;
    repairedHighlightActive = false;
    repairedTracks.clear();
    repairedBadgeText.clear();
    repaint();
}

juce::String ArrangementView::getRepairedBannerText() const
{
    if (!repairedHighlightActive)
        return {};
    if (repairedBadgeText.isNotEmpty())
        return repairedBadgeText;
    juce::String text = "REPAIRED BARS "
        + juce::String(repairedStartBar + 1) + "-" + juce::String(repairedEndBar);
    if (!repairedTracks.isEmpty())
        text << " [" << repairedTracks.joinIntoString(", ") << "]";
    return text;
}

std::vector<juce::Rectangle<float>> ArrangementView::computeActiveHighlightRects() const
{
    std::vector<juce::Rectangle<float>> rects;
    if (highlightedBarRanges.empty() && highlightedTrackRoles.isEmpty())
        return rects;

    auto gridArea = getLocalBounds().withTrimmedTop(toolbarHeight);
    gridArea.removeFromLeft(trackListWidth);
    const int rulerBottom = toolbarHeight + rulerHeight;
    const int lanesBottom = juce::jmin(gridArea.getBottom(),
                                       lanesViewport.getHeight() > 0 ? lanesViewport.getBottom() : gridArea.getBottom());
    if (gridArea.getWidth() <= 0 || lanesBottom <= rulerBottom)
        return rects;

    const double secondsPerBeat = 60.0 / juce::jmax(40.0, (double)currentBPM);
    const double secondsPerBar = secondsPerBeat * 4.0;
    const float pixelsPerSecond = 100.0f * hZoom;
    const int viewportScrollX = lanesViewport.getViewPositionX();
    const int scrollY = lanesViewport.getViewPositionY();

    // Effective bar ranges: if user selected ONLY track chip(s) without a section chip,
    // highlight across the full song bars strictly inside the matched track lane(s).
    std::vector<std::pair<int, int>> effectiveRanges = highlightedBarRanges;
    if (effectiveRanges.empty() && !highlightedTrackRoles.isEmpty())
        effectiveRanges.emplace_back(1, juce::jmax(4, estimateSongBars()));

    const bool filterTracks = !highlightedTrackRoles.isEmpty();

    std::vector<std::pair<float, float>> targetYBands;
    if (filterTracks)
    {
        // Strict per-track filtering: collect ONLY visible matched track lane Y-bounds.
        // ZERO fallback to unselected tracks or full-height strips!
        for (int i = 0; i < trackLanes.size(); ++i)
        {
            auto* header = const_cast<TrackListComponent&>(trackList).getTrackHeader(i);
            const juce::String tName = header != nullptr ? header->getTrackName() : ("Track " + juce::String(i + 1));
            if (trackLanes[i]->isVisible() && doesTrackMatchHighlightedRoles(tName))
            {
                const auto lb = trackLanes[i]->getBounds();
                const float sy = (float)(rulerBottom + lb.getY() - scrollY);
                const float ey = sy + (float)lb.getHeight();
                const float clippedTop = juce::jmax((float)rulerBottom, sy);
                const float clippedBot = juce::jmin((float)lanesBottom, ey);
                if (clippedBot > clippedTop)
                    targetYBands.emplace_back(clippedTop, clippedBot);
            }
        }
    }
    else
    {
        // Section-only highlight (no track filter): span across visible track lanes without bleeding into void below.
        float minY = (float)lanesBottom;
        float maxY = (float)rulerBottom;
        bool anyVisibleLane = false;
        for (int i = 0; i < trackLanes.size(); ++i)
        {
            if (trackLanes[i]->isVisible() && trackLanes[i]->getHeight() > 0)
            {
                const auto lb = trackLanes[i]->getBounds();
                const float sy = (float)(rulerBottom + lb.getY() - scrollY);
                const float ey = sy + (float)lb.getHeight();
                minY = juce::jmin(minY, sy);
                maxY = juce::jmax(maxY, ey);
                anyVisibleLane = true;
            }
        }
        if (anyVisibleLane)
        {
            const float clippedTop = juce::jmax((float)rulerBottom, minY);
            const float clippedBot = juce::jmin((float)lanesBottom, maxY);
            if (clippedBot > clippedTop)
                targetYBands.emplace_back(clippedTop, clippedBot);
        }
        else
        {
            targetYBands.emplace_back((float)rulerBottom, (float)lanesBottom);
        }
    }

    for (const auto& r : effectiveRanges)
    {
        const int zeroStart = (r.first >= 1) ? (r.first - 1) : juce::jmax(0, r.first);
        const int zeroEndExcl = juce::jmax(zeroStart + 1, r.second);
        const float rawX1 = (float)gridArea.getX() + (float)((double)zeroStart * secondsPerBar * pixelsPerSecond) - (float)viewportScrollX;
        const float rawX2 = (float)gridArea.getX() + (float)((double)zeroEndExcl * secondsPerBar * pixelsPerSecond) - (float)viewportScrollX;
        if (rawX2 <= (float)gridArea.getX() || rawX1 >= (float)gridArea.getRight())
            continue;

        const float x1 = juce::jmax((float)gridArea.getX(), rawX1);
        const float x2 = juce::jmin((float)gridArea.getRight(), rawX2);
        const float bandW = juce::jmax(4.0f, x2 - x1);

        for (const auto& [yTop, yBot] : targetYBands)
            rects.emplace_back(x1, yTop, bandW, yBot - yTop);
    }

    return rects;
}

std::vector<juce::Rectangle<float>> ArrangementView::computeTargetedRangeHighlightRects(
    int startBar,
    int endBar,
    const juce::StringArray& targetTracks) const
{
    std::vector<juce::Rectangle<float>> rects;

    auto gridArea = getLocalBounds().withTrimmedTop(toolbarHeight);
    gridArea.removeFromLeft(trackListWidth);
    const int rulerBottom = toolbarHeight + rulerHeight;
    const int lanesBottom = juce::jmin(gridArea.getBottom(),
                                       lanesViewport.getHeight() > 0 ? lanesViewport.getBottom() : gridArea.getBottom());
    if (gridArea.getWidth() <= 0 || lanesBottom <= rulerBottom)
        return rects;

    const double secondsPerBeat = 60.0 / juce::jmax(40.0, (double)currentBPM);
    const double secondsPerBar = secondsPerBeat * 4.0;
    const float pixelsPerSecond = 100.0f * hZoom;
    const int viewportScrollX = lanesViewport.getViewPositionX();
    const int scrollY = lanesViewport.getViewPositionY();

    const int s0 = juce::jmax(0, startBar);
    const int e0 = juce::jmax(s0 + 1, endBar);
    const float rawX1 = (float)gridArea.getX() + (float)((double)s0 * secondsPerBar * pixelsPerSecond) - (float)viewportScrollX;
    const float rawX2 = (float)gridArea.getX() + (float)((double)e0 * secondsPerBar * pixelsPerSecond) - (float)viewportScrollX;
    if (rawX2 <= (float)gridArea.getX() || rawX1 >= (float)gridArea.getRight())
        return rects;

    const float x1 = juce::jmax((float)gridArea.getX(), rawX1);
    const float x2 = juce::jmin((float)gridArea.getRight(), rawX2);
    const float bandW = juce::jmax(8.0f, x2 - x1);

    const bool filterTracks = !targetTracks.isEmpty();
    if (filterTracks)
    {
        for (int i = 0; i < trackLanes.size(); ++i)
        {
            auto* header = const_cast<TrackListComponent&>(trackList).getTrackHeader(i);
            const juce::String tName = header != nullptr ? header->getTrackName() : ("Track " + juce::String(i + 1));
            if (trackLanes[i]->isVisible() && doesTrackMatchRoleList(tName, targetTracks))
            {
                const auto lb = trackLanes[i]->getBounds();
                const float sy = juce::jmax((float)rulerBottom, (float)(rulerBottom + lb.getY() - scrollY));
                const float ey = juce::jmin((float)lanesBottom, (float)(rulerBottom + lb.getBottom() - scrollY));
                if (ey > sy)
                    rects.emplace_back(x1, sy, bandW, ey - sy);
            }
        }
    }

    if (rects.empty() && !filterTracks)
    {
        float minY = (float)lanesBottom;
        float maxY = (float)rulerBottom;
        bool anyLane = false;
        for (int i = 0; i < trackLanes.size(); ++i)
        {
            if (trackLanes[i]->isVisible() && trackLanes[i]->getHeight() > 0)
            {
                const auto lb = trackLanes[i]->getBounds();
                minY = juce::jmin(minY, (float)(rulerBottom + lb.getY() - scrollY));
                maxY = juce::jmax(maxY, (float)(rulerBottom + lb.getBottom() - scrollY));
                anyLane = true;
            }
        }
        const float top = anyLane ? juce::jmax((float)rulerBottom, minY) : (float)rulerBottom;
        const float bot = anyLane ? juce::jmin((float)lanesBottom, maxY) : (float)lanesBottom;
        if (bot > top)
            rects.emplace_back(x1, top, bandW, bot - top);
    }

    return rects;
}

std::vector<juce::Rectangle<float>> ArrangementView::computeRegeneratingHighlightRects() const
{
    if (!regeneratingHighlightActive)
        return {};
    return computeTargetedRangeHighlightRects(regeneratingStartBar, regeneratingEndBar, regeneratingTracks);
}

std::vector<juce::Rectangle<float>> ArrangementView::computeRepairedHighlightRects() const
{
    if (!repairedHighlightActive)
        return {};
    return computeTargetedRangeHighlightRects(repairedStartBar, repairedEndBar, repairedTracks);
}

juce::Array<int> ArrangementView::getHighlightedTrackIndices() const
{
    juce::Array<int> indices;
    const int count = juce::jmax(trackLanes.size(), trackList.getTrackCount());
    for (int i = 0; i < count; ++i)
    {
        auto* header = const_cast<TrackListComponent&>(trackList).getTrackHeader(i);
        const juce::String tName = header != nullptr ? header->getTrackName() : ("Track " + juce::String(i + 1));
        if (doesTrackMatchHighlightedRoles(tName))
            indices.add(i);
    }
    return indices;
}

std::vector<juce::Rectangle<int>> ArrangementView::getHighlightedTrackLaneBounds() const
{
    std::vector<juce::Rectangle<int>> out;
    const int rulerBottom = toolbarHeight + rulerHeight;
    const int scrollY = lanesViewport.getViewPositionY();
    const int gridX = trackListWidth;
    const int gridW = juce::jmax(0, getWidth() - trackListWidth);
    const auto layout = trackList.computeVerticalLayout();

    for (const auto& entry : layout.tracks)
    {
        const int idx = entry.trackIndex;
        auto* header = const_cast<TrackListComponent&>(trackList).getTrackHeader(idx);
        const juce::String tName = header != nullptr ? header->getTrackName() : ("Track " + juce::String(idx + 1));
        if (doesTrackMatchHighlightedRoles(tName))
        {
            int laneY = entry.y;
            int laneH = entry.height;
            if (idx >= 0 && idx < trackLanes.size() && trackLanes[idx]->getHeight() > 0)
            {
                laneY = trackLanes[idx]->getY();
                laneH = trackLanes[idx]->getHeight();
            }
            out.emplace_back(gridX, rulerBottom + laneY - scrollY, gridW, laneH);
        }
    }
    return out;
}

void ArrangementView::updateMixModeButtonState()
{
    const bool hasAudio = audioEngine.hasAudioFileLoaded();
    const bool hasMidi = audioEngine.hasMidiLoaded();

    bool nextIsMasterWav = false;
    bool nextCanToggle = false;
    juce::String nextTooltip;

    if (hasAudio && hasMidi)
    {
        nextIsMasterWav = audioEngine.isUsingAudioFilePlayback();
        nextCanToggle = true;
        nextTooltip = nextIsMasterWav
            ? "Master WAV reference active - MIDI track faders & Aux sends are bypassed. Click to switch to Live Mix or move any MIDI fader/send."
            : "Live Mix active - real-time per-track faders, stereo meters, Aux Sends & Master. Click to A/B Master WAV reference.";
    }
    else if (hasAudio)
    {
        nextIsMasterWav = true;
        nextCanToggle = false;
        nextTooltip = "Master WAV reference active - MIDI track faders & Aux sends are bypassed (no MIDI loaded to switch to Live Mix).";
    }
    else if (hasMidi)
    {
        nextIsMasterWav = false;
        nextCanToggle = false;
        nextTooltip = "Live Mix active - real-time per-track faders, stereo meters, Aux Sends & Master.";
    }
    else
    {
        nextIsMasterWav = false;
        nextCanToggle = false;
        nextTooltip = "Live Mix active - real-time per-track faders, stereo meters, Aux Sends & Master.";
    }

    const juce::String nextLabel = nextIsMasterWav ? "Master WAV" : "Live Mix";
    const bool nextToggle = !nextIsMasterWav;

    if (mixModeButton.isEnabled() != nextCanToggle)
        mixModeButton.setEnabled(nextCanToggle);
    if (mixModeButton.getToggleState() != nextToggle)
        mixModeButton.setToggleState(nextToggle, juce::dontSendNotification);
    if (mixModeButton.getButtonText() != nextLabel)
        mixModeButton.setButtonText(nextLabel);
    if (mixModeButton.getTooltip() != nextTooltip)
        mixModeButton.setTooltip(nextTooltip);

    if (masterWavPlaybackMode != nextIsMasterWav)
    {
        masterWavPlaybackMode = nextIsMasterWav;
        trackList.setMasterWavPlaybackMode(masterWavPlaybackMode);
        repaint();
    }
}

void ArrangementView::seekFromRulerX(float x)
{
    const float pixelsPerSecond = 100.0f * hZoom;
    if (pixelsPerSecond <= 0.0f)
        return;

    const int viewportScrollX = lanesViewport.getViewPositionX();
    double timeSeconds = ((double)(x - (float)trackListWidth) + (double)viewportScrollX) / (double)pixelsPerSecond;
    timeSeconds = snapTimeSeconds(timeSeconds);

    const double totalDuration = audioEngine.getTotalDuration();
    if (totalDuration > 0.0)
        timeSeconds = juce::jmin(timeSeconds, totalDuration);

    playheadPosition = timeSeconds;
    for (auto* lane : trackLanes)
        lane->setPlayheadPositionSeconds(playheadPosition);
    audioEngine.setPlaybackPosition(timeSeconds);
    repaint();
}

void ArrangementView::scrollViewportToPlayhead(bool alignLeftWhenBehind)
{
    if (!followPlayhead)
        return;

    if (playheadPosition <= 0.01)
    {
        isSyncingScroll = true;
        lanesViewport.setViewPosition(0, lanesViewport.getViewPositionY());
        syncScrollFromViewport();
        isSyncingScroll = false;
        return;
    }

    const int viewW = lanesViewport.getWidth();
    if (viewW <= 48)
        return;

    const double pixelsPerSecond = 100.0 * (double)juce::jmax(0.1f, hZoom);
    const double playheadContentX = playheadPosition * pixelsPerSecond;
    const int viewX = lanesViewport.getViewPositionX();

    if (playheadContentX < (double)viewX + 8.0)
    {
        const int targetX = alignLeftWhenBehind
            ? juce::jmax(0, (int)std::round(playheadContentX))
            : juce::jmax(0, (int)std::round(playheadContentX - (double)viewW * 0.16));
        isSyncingScroll = true;
        lanesViewport.setViewPosition(targetX, lanesViewport.getViewPositionY());
        syncScrollFromViewport();
        isSyncingScroll = false;
    }
    else if (playheadContentX > (double)viewX + (double)viewW * 0.82)
    {
        const int targetX = juce::jmax(0, (int)std::round(playheadContentX - (double)viewW * 0.16));
        isSyncingScroll = true;
        lanesViewport.setViewPosition(targetX, lanesViewport.getViewPositionY());
        syncScrollFromViewport();
        isSyncingScroll = false;
    }
}

void ArrangementView::transportStateChanged(mmg::AudioEngine::TransportState newState)
{
    juce::Component::SafePointer<ArrangementView> safeThis(this);
    juce::MessageManager::callAsync([safeThis, newState]() {
        if (safeThis == nullptr)
            return;
        if (newState == mmg::AudioEngine::TransportState::Stopped)
        {
            safeThis->playheadPosition = 0.0;
            for (auto* lane : safeThis->trackLanes)
                lane->setPlayheadPositionSeconds(0.0);
            safeThis->scrollViewportToPlayhead(true);
        }
        else
        {
            safeThis->playheadPosition = safeThis->audioEngine.getPlaybackPosition();
            for (auto* lane : safeThis->trackLanes)
                lane->setPlayheadPositionSeconds(safeThis->playheadPosition);
            if (newState == mmg::AudioEngine::TransportState::Playing
                || newState == mmg::AudioEngine::TransportState::Starting)
            {
                safeThis->scrollViewportToPlayhead(safeThis->playheadPosition <= 0.01);
            }
        }
        safeThis->updateTrackMeters();
        safeThis->repaint();
    });
}

void ArrangementView::playbackPositionChanged(double positionSeconds)
{
    juce::Component::SafePointer<ArrangementView> safeThis(this);
    juce::MessageManager::callAsync([safeThis, positionSeconds]() {
        if (safeThis == nullptr)
            return;
        safeThis->playheadPosition = positionSeconds;
        for (auto* lane : safeThis->trackLanes)
            lane->setPlayheadPositionSeconds(positionSeconds);
        if (!safeThis->isScrubbingPlayhead)
            safeThis->scrollViewportToPlayhead(positionSeconds <= 0.01);
        safeThis->repaint();
    });
}

void ArrangementView::updateTrackMeters()
{
    const int count = trackList.getTrackCount();
    const bool playing = audioEngine.isPlaying();

    bool anySolo = audioEngine.getAudioTrackEngine().hasAnySoloedTrack();
    if (!anySolo)
    {
        for (int i = 0; i < count; ++i)
            if (auto* h = trackList.getTrackHeader(i))
                if (h->isSoloed())
                    anySolo = true;
    }

    // 1. Always update Audio Track live meters from AudioTrackEngine (even when stopped if Armed or Monitor != Off!)
    for (int i = 0; i < count; ++i)
    {
        auto* h = trackList.getTrackHeader(i);
        if (h == nullptr || h->getTrackType() != TrackType::Audio)
            continue;

        const int audioTrackId = (projectState != nullptr) ? projectState->getAudioTrackId(i) : -1;
        if (audioTrackId > 0)
        {
            const auto meters = audioEngine.getAudioTrackEngine().getTrackMeters(audioTrackId);
            const bool showInput = (h->isArmed() || h->getMonitorMode() != 0);
            const float rms = showInput ? juce::jmax(meters.outputRms, meters.inputRms) : meters.outputRms;
            const float peak = showInput ? juce::jmax(meters.outputPeak, meters.inputPeak) : meters.outputPeak;
            h->setMeterLevels(rms, peak);
        }
        else
        {
            h->setMeterLevels(0.0f, 0.0f);
        }
    }

    // 2. MIDI track meters (active during Live Mix playback only; zeroed in Master WAV mode for Mixer parity)
    if (!playing || masterWavPlaybackMode || audioEngine.isUsingAudioFilePlayback() || projectState == nullptr || currentBPM <= 0)
    {
        for (int i = 0; i < count; ++i)
            if (auto* h = trackList.getTrackHeader(i))
                if (h->getTrackType() != TrackType::Audio)
                    h->setMeterLevels(0.0f, 0.0f);
        return;
    }

    const double currentBeat = playheadPosition * ((double)currentBPM / 60.0);
    std::vector<float> peaks((size_t)juce::jmax(1, count), 0.0f);

    auto notesNode = projectState->getState().getChildWithName(Project::IDs::NOTES);
    if (notesNode.isValid())
    {
        for (int i = 0; i < notesNode.getNumChildren(); ++i)
        {
            auto n = notesNode.getChild(i);
            if (!n.hasType(Project::IDs::NOTE))
                continue;
            const double s = (double)n.getProperty(Project::IDs::start, 0.0);
            const double l = (double)n.getProperty(Project::IDs::length, 0.25);
            if (currentBeat >= s && currentBeat <= s + l)
            {
                const int ch = (int)n.getProperty(Project::IDs::channel, 0);
                if (ch >= 0 && ch < count)
                {
                    const juce::String noteClipId = n.getProperty(Project::IDs::clipId).toString();
                    if (projectState->isNoteMutedByMidiClip(ch, s, noteClipId))
                        continue;
                    const float vel = juce::jlimit(0.15f, 1.0f, (float)(int)n.getProperty(Project::IDs::velocity, 96) / 127.0f);
                    const float decay = (float)juce::jlimit(0.35, 1.0, 1.0 - (currentBeat - s) / juce::jmax(0.25, l) * 0.55);
                    peaks[(size_t)ch] = juce::jmax(peaks[(size_t)ch], vel * decay);
                }
            }
        }
    }

    for (int i = 0; i < count; ++i)
    {
        if (auto* h = trackList.getTrackHeader(i))
        {
            if (h->getTrackType() == TrackType::Audio)
                continue;
            const bool audible = !h->isMuted() && (!anySolo || h->isSoloed());
            h->setMeterLevel(audible ? (peaks[(size_t)i] * h->getVolume()) : 0.0f);
        }
    }
}

void ArrangementView::timerCallback()
{
    if (!isShowing())
        return;

    // Keep Loop pill and Master WAV / Live Mix pill synced with AudioEngine state
    const bool engineLooping = audioEngine.isLooping();
    if (loopRangeEnabled != engineLooping)
    {
        loopRangeEnabled = engineLooping;
        loopRangeButton.setToggleState(loopRangeEnabled, juce::dontSendNotification);
        if (loopRangeEnabled && hasCustomLoopRange)
            syncLoopRegionToEngine(audioEngine.isPlaying());
        repaint();
    }
    updateMixModeButtonState();

    // Always update Audio Track meters at 30 Hz (live even when stopped if Armed or Monitor != Off)
    updateTrackMeters();

    // Slice 7.5: Animate live regenerating highlight overlay pulse while /regenerate is active
    if (regeneratingHighlightActive)
    {
        regeneratingPulsePhase += 0.14f;
        if (regeneratingPulsePhase > juce::MathConstants<float>::twoPi)
            regeneratingPulsePhase -= juce::MathConstants<float>::twoPi;
        repaint();
    }

    // Keep playhead position synced into Audio lanes (for Split at Playhead)
    const double currentEnginePos = audioEngine.getPlaybackPosition();
    if (!audioEngine.isPlaying() && !isScrubbingPlayhead && std::abs(currentEnginePos - playheadPosition) > 0.01)
    {
        playheadPosition = currentEnginePos;
        for (auto* lane : trackLanes)
            lane->setPlayheadPositionSeconds(playheadPosition);
        if (playheadPosition <= 0.01)
            scrollViewportToPlayhead(true);
        repaint();
    }

    // Live growing red recording waveform repaint at 30 Hz
    if (audioEngine.isAudioRecording())
    {
        for (auto* lane : trackLanes)
            if (lane->getTrackType() == TrackType::Audio)
                lane->repaint();
    }

    if (audioEngine.isPlaying() && !isScrubbingPlayhead)
    {
        double pos = currentEnginePos;

        // Enforce active Loop brace range (both start and end bounds)
        if (loopRangeEnabled && hasCustomLoopRange && currentBPM > 0 && !audioEngine.isAudioRecording())
        {
            const int sBar = juce::jmin(selectionStartBar, selectionEndBar);
            const int eBar = juce::jmax(sBar + 1, juce::jmax(selectionStartBar, selectionEndBar));
            const double secondsPerBar = (60.0 / (double)currentBPM) * 4.0;
            const double loopStartSec = (double)sBar * secondsPerBar;
            const double loopEndSec = (double)eBar * secondsPerBar;
            if (pos < loopStartSec - 0.02 || pos >= loopEndSec)
            {
                pos = loopStartSec;
                playheadPosition = loopStartSec;
                audioEngine.setPlaybackPosition(loopStartSec);
            }
        }

        if (std::abs(pos - playheadPosition) > 0.005)
        {
            playheadPosition = pos;
            for (auto* lane : trackLanes)
                lane->setPlayheadPositionSeconds(playheadPosition);

            // Playhead auto-follow: keep playhead smoothly visible in the Arrange viewport & ruler
            scrollViewportToPlayhead(playheadPosition <= 0.01);

            repaint();
        }
    }
}

int ArrangementView::resolveTrackIndexAtArrangementY(int arrangementY) const
{
    if (arrangementY <= toolbarHeight + rulerHeight)
        return -1;

    const int contentY = arrangementY - (toolbarHeight + rulerHeight) + lanesViewport.getViewPositionY();
    if (focusedTrackIndex >= 0 && focusedTrackIndex < trackLanes.size())
        return focusedTrackIndex;

    const auto layout = trackList.computeVerticalLayout();
    for (const auto& entry : layout.tracks)
    {
        if (contentY >= entry.y && contentY < entry.y + entry.height)
            return entry.trackIndex;
    }
    return -1;
}

double ArrangementView::beatFromArrangementX(float arrangementX) const
{
    const float pixelsPerSecond = 100.0f * hZoom;
    if (pixelsPerSecond <= 0.0f || currentBPM <= 0)
        return 0.0;
    const double rawSec = ((double)(arrangementX - (float)trackListWidth)
                          + (double)lanesViewport.getViewPositionX()) / (double)pixelsPerSecond;
    const double snappedSec = snapTimeSeconds(juce::jmax(0.0, rawSec));
    return snappedSec * ((double)currentBPM / 60.0);
}

bool ArrangementView::isSupportedAudioFile(const juce::File& file)
{
    if (!file.existsAsFile())
        return false;
    const auto ext = file.getFileExtension().toLowerCase();
    return ext == ".wav" || ext == ".wave" || ext == ".aif" || ext == ".aiff"
        || ext == ".flac" || ext == ".mp3" || ext == ".ogg";
}

bool ArrangementView::isInterestedInFileDrag(const juce::StringArray& files)
{
    for (const auto& f : files)
        if (isSupportedAudioFile(juce::File(f)))
            return true;
    return false;
}

void ArrangementView::fileDragEnter(const juce::StringArray& files, int x, int y)
{
    fileDragActive = isInterestedInFileDrag(files);
    fileDragMouseX = x;
    fileDragMouseY = y;
    const int hitTrack = resolveTrackIndexAtArrangementY(y);
    if (hitTrack >= 0 && projectState != nullptr && projectState->isTrackAudio(hitTrack))
        fileDragTargetTrackIndex = hitTrack;
    else
        fileDragTargetTrackIndex = -1;
    repaint();
}

void ArrangementView::fileDragMove(const juce::StringArray&, int x, int y)
{
    fileDragMouseX = x;
    fileDragMouseY = y;
    const int hitTrack = resolveTrackIndexAtArrangementY(y);
    if (hitTrack >= 0 && projectState != nullptr && projectState->isTrackAudio(hitTrack))
        fileDragTargetTrackIndex = hitTrack;
    else
        fileDragTargetTrackIndex = -1;
    repaint();
}

void ArrangementView::fileDragExit(const juce::StringArray&)
{
    fileDragActive = false;
    fileDragTargetTrackIndex = -1;
    repaint();
}

void ArrangementView::filesDropped(const juce::StringArray& files, int x, int y)
{
    fileDragActive = false;
    if (projectState == nullptr)
    {
        repaint();
        return;
    }

    juce::Array<juce::File> audioFiles;
    for (const auto& p : files)
    {
        juce::File f(p);
        if (isSupportedAudioFile(f))
            audioFiles.add(f);
    }
    if (audioFiles.isEmpty())
    {
        repaint();
        return;
    }

    int targetTrackIdx = resolveTrackIndexAtArrangementY(y);
    if (targetTrackIdx < 0 || !projectState->isTrackAudio(targetTrackIdx))
    {
        // Auto-create an Audio Track (Mono or Stereo based on first dropped file's channel count)
        bool stereo = false;
        if (auto r = std::unique_ptr<juce::AudioFormatReader>(audioEngine.getAudioFormatManager().createReaderFor(audioFiles[0])))
            stereo = (r->numChannels >= 2);
        auto node = projectState->addAudioTrack(audioFiles[0].getFileNameWithoutExtension().substring(0, 24), 0, stereo);
        if (!node.isValid())
        {
            repaint();
            return;
        }
        targetTrackIdx = (int)node.getProperty(Project::IDs::index, -1);
        trackList.bindToProject(*projectState);
        syncTrackLanes();
    }

    double dropBeat = (x >= trackListWidth) ? beatFromArrangementX((float)x)
                                            : (playheadPosition * ((double)juce::jmax(40, currentBPM) / 60.0));
    const double secPerBeat = 60.0 / (double)juce::jmax(40, currentBPM);

    int importedCount = 0;
    for (const auto& f : audioFiles)
    {
        if (importAudioFileDirect(targetTrackIdx, f, dropBeat))
        {
            ++importedCount;
            if (auto r = std::unique_ptr<juce::AudioFormatReader>(audioEngine.getAudioFormatManager().createReaderFor(f)))
            {
                if (r->sampleRate > 0.0 && r->lengthInSamples > 0)
                    dropBeat += ((double)r->lengthInSamples / r->sampleRate) / secPerBeat;
            }
        }
    }

    if (importedCount > 0)
    {
        trackList.selectTrack(targetTrackIdx);
        listeners.call(&ArrangementView::Listener::arrangementStatusMessage,
                       "Imported " + juce::String(importedCount) + " audio file" + (importedCount > 1 ? "s" : "") + " onto Audio Track",
                       false);
    }

    fileDragTargetTrackIndex = -1;
    repaint();
}

bool ArrangementView::importAudioFileDirect(int trackIndex, const juce::File& audioFile, double targetBeat)
{
    if (projectState == nullptr || !isSupportedAudioFile(audioFile))
        return false;

    if (!projectState->isTrackAudio(trackIndex))
        return false;

    std::unique_ptr<juce::AudioFormatReader> reader(audioEngine.getAudioFormatManager().createReaderFor(audioFile));
    if (reader == nullptr || reader->sampleRate <= 0.0 || reader->lengthInSamples <= 0)
    {
        listeners.call(&ArrangementView::Listener::arrangementStatusMessage,
                       "Could not decode audio file: " + audioFile.getFileName(),
                       true);
        return false;
    }

    const double durationSec = static_cast<double>(reader->lengthInSamples) / reader->sampleRate;
    const double bpm = (double)juce::jmax(40, currentBPM);
    const double startBeat = (targetBeat >= 0.0)
        ? targetBeat
        : (juce::jmax(0.0, playheadPosition) * (bpm / 60.0));

    auto clipNode = projectState->addAudioClip(
        trackIndex,
        {},
        audioFile.getFileNameWithoutExtension(),
        audioFile.getFullPathName(),
        startBeat,
        bpm,
        0.0,
        durationSec,
        0.0f,
        0.0,
        0.0,
        false,
        0xFF2196F3u);

    if (clipNode.isValid())
    {
        selectedAudioClipId = clipNode.getProperty(Project::IDs::clipId).toString();
        selectedMidiClipId.clear();
        selectedMidiClipTrackIndex = -1;
        for (auto* l : trackLanes)
            l->setSelectedMidiClipId({});
        if (trackIndex >= 0 && trackIndex < trackLanes.size())
        {
            trackLanes[trackIndex]->setSelectedClipId(selectedAudioClipId);
            trackLanes[trackIndex]->repaint();
        }
        repaint();
        return true;
    }
    return false;
}

void ArrangementView::importAudioFileToTrack(int trackIndex, double targetBeat)
{
    if (projectState == nullptr || !projectState->isTrackAudio(trackIndex))
        return;

    importAudioChooser = std::make_unique<juce::FileChooser>(
        "Import Audio File...",
        juce::File::getSpecialLocation(juce::File::userMusicDirectory),
        "*.wav;*.wave;*.aif;*.aiff;*.flac;*.mp3;*.ogg");

    juce::Component::SafePointer<ArrangementView> safeThis(this);
    importAudioChooser->launchAsync(
        juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectFiles,
        [safeThis, trackIndex, targetBeat](const juce::FileChooser& fc) {
            if (safeThis == nullptr)
                return;
            auto file = fc.getResult();
            if (file.existsAsFile())
            {
                if (safeThis->importAudioFileDirect(trackIndex, file, targetBeat))
                {
                    safeThis->listeners.call(&ArrangementView::Listener::arrangementStatusMessage,
                                             "Imported audio clip: " + file.getFileName(),
                                             false);
                }
            }
        });
}

bool ArrangementView::deleteSelectedAudioClip()
{
    if (projectState == nullptr || selectedAudioClipId.isEmpty())
        return false;

    const auto clipId = selectedAudioClipId;
    if (projectState->deleteAudioClip(clipId))
    {
        selectedAudioClipId.clear();
        for (auto* lane : trackLanes)
            lane->setSelectedClipId({});
        repaint();
        return true;
    }
    return false;
}

bool ArrangementView::duplicateSelectedMidiClip()
{
    if (projectState == nullptr || selectedMidiClipId.isEmpty() || selectedMidiClipTrackIndex < 0)
        return false;

    const juce::String newId = projectState->duplicateMidiClip(selectedMidiClipTrackIndex, selectedMidiClipId);
    if (newId.isEmpty())
        return false;

    selectedMidiClipId = newId;
    for (int i = 0; i < trackLanes.size(); ++i)
        trackLanes[i]->setSelectedMidiClipId(i == selectedMidiClipTrackIndex ? newId : juce::String());
    repaint();
    return true;
}

bool ArrangementView::splitSelectedMidiClipAtPlayhead()
{
    if (projectState == nullptr || selectedMidiClipId.isEmpty() || selectedMidiClipTrackIndex < 0)
        return false;

    const double bpm = (currentBPM > 0)
        ? static_cast<double>(currentBPM)
        : getProjectGenerationBpmOrFallback(projectState, 120.0);
    const double playheadBeat = juce::jmax(0.0, playheadPosition) * (juce::jmax(40.0, bpm) / 60.0);
    const juce::String rightId = projectState->splitMidiClipAtBeat(selectedMidiClipTrackIndex, selectedMidiClipId, playheadBeat);
    if (rightId.isEmpty())
        return false;

    selectedMidiClipId = rightId;
    for (int i = 0; i < trackLanes.size(); ++i)
        trackLanes[i]->setSelectedMidiClipId(i == selectedMidiClipTrackIndex ? rightId : juce::String());
    repaint();
    return true;
}

bool ArrangementView::deleteSelectedMidiClip()
{
    if (projectState == nullptr || selectedMidiClipId.isEmpty() || selectedMidiClipTrackIndex < 0)
        return false;

    const int trackIdx = selectedMidiClipTrackIndex;
    const auto clipId = selectedMidiClipId;
    if (projectState->deleteMidiClip(trackIdx, clipId))
    {
        selectedMidiClipId.clear();
        selectedMidiClipTrackIndex = -1;
        for (auto* lane : trackLanes)
            lane->setSelectedMidiClipId({});
        repaint();
        return true;
    }
    return false;
}

bool ArrangementView::selectMidiClipForTest(int trackIndex, const juce::String& clipId)
{
    if (trackIndex < 0 || trackIndex >= trackLanes.size() || projectState == nullptr)
        return false;

    if (clipId.isEmpty())
    {
        selectedMidiClipId.clear();
        selectedMidiClipTrackIndex = -1;
        for (auto* lane : trackLanes)
            lane->setSelectedMidiClipId({});
        return true;
    }

    const auto clips = projectState->getMidiClipsForTrack(trackIndex);
    bool exists = false;
    for (const auto& c : clips)
    {
        if (c.clipId == clipId)
        {
            exists = true;
            break;
        }
    }
    if (!exists)
        return false;

    selectedAudioClipId.clear();
    for (auto* lane : trackLanes)
        lane->setSelectedClipId({});

    selectedMidiClipTrackIndex = trackIndex;
    selectedMidiClipId = clipId;
    for (int i = 0; i < trackLanes.size(); ++i)
        trackLanes[i]->setSelectedMidiClipId(i == trackIndex ? clipId : juce::String());
    repaint();
    return true;
}

juce::String ArrangementView::triggerMidiClipDuplicateForTest()
{
    if (!duplicateSelectedMidiClip())
        return {};
    return selectedMidiClipId;
}

juce::String ArrangementView::triggerMidiClipSplitAtBeatForTest(int trackIndex,
                                                                const juce::String& clipId,
                                                                double splitBeat)
{
    if (projectState == nullptr || trackIndex < 0 || clipId.isEmpty())
        return {};

    const juce::String rightId = projectState->splitMidiClipAtBeat(trackIndex, clipId, splitBeat);
    if (rightId.isNotEmpty())
        selectMidiClipForTest(trackIndex, rightId);
    return rightId;
}

bool ArrangementView::triggerMidiClipDoubleClickForTest(int trackIndex, const juce::String& clipId)
{
    if (trackIndex < 0 || trackIndex >= trackLanes.size())
        return false;
    return trackLanes[trackIndex]->triggerMidiClipDoubleClickForTest(clipId);
}

bool ArrangementView::simulateMidiClipHeaderDragForTest(int trackIndex,
                                                        const juce::String& clipId,
                                                        double deltaPixels,
                                                        bool altBypass)
{
    if (trackIndex < 0 || trackIndex >= trackLanes.size())
        return false;
    return trackLanes[trackIndex]->simulateMidiClipHeaderDragForTest(clipId, deltaPixels, altBypass);
}

void ArrangementView::setSnapDivisionPerBarForTest(int divPerBar)
{
    snapDivisionPerBar = juce::jmax(0, divPerBar);
    int comboId = 4;
    switch (snapDivisionPerBar)
    {
        case 0:  comboId = 1; break;
        case 1:  comboId = 2; break;
        case 2:  comboId = 3; break;
        case 4:  comboId = 4; break;
        case 8:  comboId = 5; break;
        case 16: comboId = 6; break;
        default: comboId = 4; break;
    }
    snapCombo.setSelectedId(comboId, juce::dontSendNotification);
    for (auto* lane : trackLanes)
        lane->setSnapDivisionPerBar(snapDivisionPerBar);
    repaint();
}

bool ArrangementView::keyPressed(const juce::KeyPress& key)
{
    if ((key.isKeyCode(juce::KeyPress::deleteKey) || key.isKeyCode(juce::KeyPress::backspaceKey))
        && selectedAudioClipId.isNotEmpty())
    {
        return deleteSelectedAudioClip();
    }
    if (selectedMidiClipId.isNotEmpty() && selectedMidiClipTrackIndex >= 0)
    {
        const auto mods = key.getModifiers();
        const int code = key.getKeyCode();
        if (mods.isCommandDown() && !mods.isShiftDown() && !mods.isAltDown() && (code == 'D' || code == 'd'))
            return duplicateSelectedMidiClip();
        if (key.isKeyCode(juce::KeyPress::deleteKey) || key.isKeyCode(juce::KeyPress::backspaceKey))
            return deleteSelectedMidiClip();
        if (!mods.isAnyModifierKeyDown() && (code == 'S' || code == 's'))
            return splitSelectedMidiClipAtPlayhead();
    }
    return false;
}

void ArrangementView::ensureAudioInputForTrackWithFeedback(int trackIndex, bool forceRetry)
{
    int reqChannels = 1;
    if (projectState != nullptr)
    {
        auto trackNode = projectState->findTrackNode(trackIndex);
        if (trackNode.isValid())
        {
            const int ch = juce::jmax(0, (int)trackNode.getProperty(Project::IDs::inputChannel, 0));
            const bool stereo = (bool)trackNode.getProperty(Project::IDs::stereoInput, false);
            reqChannels = ch + (stereo ? 2 : 1);
        }
    }

    const juce::String err = audioEngine.ensureAudioInputOpen(reqChannels, forceRetry);
    if (err.isNotEmpty())
    {
        listeners.call(&ArrangementView::Listener::arrangementStatusMessage, err, true);
    }
    else
    {
        trackList.refreshAudioInputOptions();
        const auto inName = audioEngine.getActiveInputDeviceName();
        juce::String msg = "Audio input ready";
        if (inName.isNotEmpty())
            msg += ": " + inName;
        msg += " (" + juce::String(audioEngine.getRoundTripLatencyMs(), 1) + " ms round-trip)";
        listeners.call(&ArrangementView::Listener::arrangementStatusMessage, msg, false);
    }
}

void ArrangementView::audioDeviceChanged()
{
    trackList.refreshAudioInputOptions();
}

void ArrangementView::showContextMenu(const juce::MouseEvent& event)
{
    juce::PopupMenu menu;
    int clickedTrackIndex = -1;
    auto localPos = event.position;
    
    if (localPos.x > trackListWidth && localPos.y > toolbarHeight + rulerHeight)
    {
        clickedTrackIndex = resolveTrackIndexAtArrangementY((int)localPos.y);
    }
    
    if (clickedTrackIndex >= 0)
    {
        auto* header = trackList.getTrackHeader(clickedTrackIndex);
        const bool isAudio = (header != nullptr && header->getTrackType() == TrackType::Audio);
        juce::String trackName = header ? header->getTrackName() : "Track " + juce::String(clickedTrackIndex + 1);
        
        if (focusedTrackIndex == clickedTrackIndex)
            menu.addItem(1, "Exit Focus View");
        else
            menu.addItem(2, "Focus: " + trackName);
        
        menu.addSeparator();
        if (isAudio)
        {
            menu.addItem(30, "Import Audio File...");
            menu.addItem(3, (header && header->isExpanded()) ? "Collapse Audio Controls" : "Expand Audio Controls (Trim / HPF / Phase)");
            menu.addSeparator();
            menu.addItem(6, "Delete Audio Track", trackList.getTrackCount() > 1);
        }
        else
        {
            menu.addItem(3, (header && header->isExpanded()) ? "Collapse to Clips" : "Expand Inline Piano Roll");
            menu.addItem(7, "Open in Full Piano Roll");
            menu.addItem(8, "Duplicate Track");
            menu.addSeparator();
            menu.addItem(20, "Regenerate Track (" + rangeReadoutLabel.getText() + ")");
            menu.addItem(21, "Regenerate All Tracks (" + rangeReadoutLabel.getText() + ")");
            menu.addSeparator();
            menu.addItem(6, "Delete Track", trackList.getTrackCount() > 1);
        }
    }
    else if (hasFocusedTrack())
    {
        menu.addItem(1, "Exit Focus View");
    }
    
    menu.addSeparator();
    menu.addItem(10, "Zoom to Fit");
    menu.addItem(11, "Reset Zoom (100%)");
    
    const double clickedBeat = beatFromArrangementX(localPos.x);
    juce::Component::SafePointer<ArrangementView> safeThis(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetScreenArea(
        juce::Rectangle<int>(event.getScreenX(), event.getScreenY(), 1, 1)),
        [safeThis, clickedTrackIndex, clickedBeat](int result) {
            if (safeThis == nullptr || result <= 0)
                return;
            switch (result)
            {
                case 1: safeThis->clearFocusedTrack(); break;
                case 2: safeThis->setFocusedTrack(clickedTrackIndex); break;
                case 3:
                    if (auto* h = safeThis->trackList.getTrackHeader(clickedTrackIndex))
                    {
                        h->setExpanded(!h->isExpanded());
                        safeThis->trackExpandedChanged(clickedTrackIndex, h->isExpanded());
                    }
                    break;
                case 6:
                    if (clickedTrackIndex >= 0)
                    {
                        if (safeThis->focusedTrackIndex == clickedTrackIndex)
                            safeThis->clearFocusedTrack();
                        else if (safeThis->focusedTrackIndex > clickedTrackIndex)
                            safeThis->focusedTrackIndex--;
                        safeThis->trackList.removeTrack(clickedTrackIndex);
                    }
                    break;
                case 7:
                    if (clickedTrackIndex >= 0)
                        safeThis->trackOpenPianoRollRequested(clickedTrackIndex);
                    break;
                case 8:
                    if (clickedTrackIndex >= 0)
                        safeThis->trackList.duplicateTrack(clickedTrackIndex);
                    break;
                case 10: safeThis->zoomToShowFullSong(); break;
                case 11: safeThis->setHorizontalZoom(1.0f); break;
                case 20:
                    if (clickedTrackIndex >= 0)
                    {
                        juce::StringArray tracks;
                        if (auto* h = safeThis->trackList.getTrackHeader(clickedTrackIndex))
                            tracks.add(h->getTrackName());
                        else
                            tracks.add("Track " + juce::String(clickedTrackIndex + 1));
                        safeThis->listeners.call([&](Listener& l) {
                            l.arrangementRegenerateRequested(safeThis->selectionStartBar, safeThis->selectionEndBar, tracks);
                        });
                    }
                    break;
                case 21:
                {
                    juce::StringArray emptyTracks;
                    safeThis->listeners.call([&](Listener& l) {
                        l.arrangementRegenerateRequested(safeThis->selectionStartBar, safeThis->selectionEndBar, emptyTracks);
                    });
                    break;
                }
                case 30:
                    if (clickedTrackIndex >= 0)
                        safeThis->importAudioFileToTrack(clickedTrackIndex, clickedBeat);
                    break;
                default: break;
            }
        });
}

void ArrangementView::setFocusedTrack(int trackIndex)
{
    if (focusedTrackIndex == trackIndex)
        return;
    focusedTrackIndex = trackIndex;
    if (focusedTrackIndex >= 0)
        trackList.selectTrack(focusedTrackIndex);
    updateLanesLayout();
    repaint();
}

//==============================================================================
void ArrangementView::trackSelectionChanged(int trackIndex)
{
    if (repairedHighlightActive)
        clearRepairedHighlight();
    listeners.call(&ArrangementView::Listener::arrangementTrackSelected, trackIndex);
    syncLaneAppearances();
}

void ArrangementView::trackCountChanged(int)
{
    syncTrackLanes();
}

void ArrangementView::trackExpandedChanged(int trackIndex, bool expanded)
{
    if (trackIndex >= 0 && trackIndex < trackLanes.size())
        trackLanes[trackIndex]->setExpanded(expanded);
    trackList.resized();
    updateLanesLayout();
    repaint();
}

void ArrangementView::trackOpenPianoRollRequested(int trackIndex)
{
    listeners.call(&ArrangementView::Listener::arrangementTrackPianoRollRequested, trackIndex);
}

void ArrangementView::trackOrderChanged(int fromIndex, int toIndex)
{
    if (fromIndex >= 0 && fromIndex < trackLanes.size()
        && toIndex >= 0 && toIndex < trackLanes.size())
    {
        trackLanes.move(fromIndex, toIndex);
        for (int i = 0; i < trackLanes.size(); ++i)
            trackLanes[i]->setTrackIndex(i);
        syncLaneAppearances();
        updateLanesLayout();
        repaint();
    }
}

void ArrangementView::trackColourChanged(int trackIndex, juce::Colour)
{
    juce::ignoreUnused(trackIndex);
    syncLaneAppearances();
}

void ArrangementView::trackInstrumentSelected(int trackIndex, const juce::String& instrumentId)
{
    listeners.call(&ArrangementView::Listener::arrangementTrackInstrumentSelected, trackIndex, instrumentId);
}

void ArrangementView::trackLoadSF2Requested(int trackIndex)
{
    listeners.call(&ArrangementView::Listener::arrangementTrackLoadSF2Requested, trackIndex);
}

void ArrangementView::trackLoadSFZRequested(int trackIndex)
{
    listeners.call(&ArrangementView::Listener::arrangementTrackLoadSFZRequested, trackIndex);
}

void ArrangementView::trackArmChanged(int trackIndex, bool armed)
{
    bool isAudio = false;
    if (projectState != nullptr)
        isAudio = projectState->isTrackAudio(trackIndex);
    else if (auto* header = trackList.getTrackHeader(trackIndex))
        isAudio = (header->getTrackType() == TrackType::Audio);

    if (isAudio)
    {
        if (armed)
            ensureAudioInputForTrackWithFeedback(trackIndex, false);
        return;
    }

    // MIDI / Sample Pad track: never probe WASAPI audio input; forward to MIDI record listener
    listeners.call(&ArrangementView::Listener::arrangementMidiTrackRecordArmChanged, trackIndex, armed);
}

void ArrangementView::trackOverdubChanged(int trackIndex, bool overdub)
{
    listeners.call(&ArrangementView::Listener::arrangementTrackOverdubChanged, trackIndex, overdub);
}

void ArrangementView::setMidiTrackRecordOverdubState(int activeProjectTrackIndex, bool recArmed, bool overdubArmed)
{
    trackList.setMidiTrackRecordOverdubState(activeProjectTrackIndex, recArmed, overdubArmed);
}

void ArrangementView::trackMonitorModeChanged(int trackIndex, int monitorMode)
{
    if (trackIndex >= 0 && trackIndex < trackLanes.size())
        trackLanes[trackIndex]->syncAudioControlsFromProject();
    // Open hardware audio input whenever Monitor is switched to Auto (1) or In (2)
    // so live input metering & headphone monitoring activate immediately.
    if (monitorMode != 0)
        ensureAudioInputForTrackWithFeedback(trackIndex, false);
}

void ArrangementView::trackAudioInputChanged(int trackIndex, int /*inputChannelIndex*/, bool /*isStereo*/, bool forceRetry)
{
    ensureAudioInputForTrackWithFeedback(trackIndex, forceRetry);
}

void ArrangementView::trackImportAudioRequested(int trackIndex)
{
    importAudioFileToTrack(trackIndex, -1.0);
}

void ArrangementView::trackOpenFxChainRequested(int trackIndex)
{
    listeners.call(&ArrangementView::Listener::arrangementTrackOpenFxChainRequested, trackIndex);
}

void ArrangementView::trackOpenPluginEditorRequested(int trackIndex)
{
    if (onTrackOpenPluginEditorRequested)
        onTrackOpenPluginEditorRequested(trackIndex);
    listeners.call(&ArrangementView::Listener::arrangementTrackOpenPluginEditorRequested, trackIndex);
}

void ArrangementView::trackOpenSynthInspectorRequested(int trackIndex)
{
    trackList.selectTrack(trackIndex);
    if (onTrackOpenSynthInspectorRequested)
        onTrackOpenSynthInspectorRequested(trackIndex);
    listeners.call(&ArrangementView::Listener::arrangementTrackOpenSynthInspectorRequested, trackIndex);
}

void ArrangementView::trackTakePillClicked(int trackIndex, int oneBasedTakeNumber)
{
    if (onTrackTakePillClicked)
        onTrackTakePillClicked(trackIndex, oneBasedTakeNumber);
    listeners.call(&ArrangementView::Listener::arrangementTrackTakePillClicked, trackIndex, oneBasedTakeNumber);
}

//==============================================================================
void ArrangementView::valueTreePropertyChanged(juce::ValueTree& tree, const juce::Identifier& property)
{
    if (tree.hasType(Project::IDs::TRACK))
    {
        if (property == Project::IDs::name || property == Project::IDs::trackType)
            syncLaneAppearances();
        else if (property == Project::IDs::inputTrimDb
                 || property == Project::IDs::hpfMode
                 || property == Project::IDs::phaseInvert
                 || property == Project::IDs::monitorMode)
        {
            const int idx = (int)tree.getProperty(Project::IDs::index, -1);
            if (idx >= 0 && idx < trackLanes.size())
                trackLanes[idx]->syncAudioControlsFromProject();
        }
        else if (property == Project::IDs::activeTakeNumber
                 || property == Project::IDs::takeRatingsRevision)
        {
            refreshTrackTakeBadges();
            const int idx = (int)tree.getProperty(Project::IDs::index, -1);
            if (idx >= 0 && idx < trackLanes.size())
                trackLanes[idx]->repaint();
        }
    }
    else if (tree.hasType(Project::IDs::AUDIO_CLIP))
    {
        for (auto* lane : trackLanes)
            if (lane->getTrackType() == TrackType::Audio)
                lane->repaint();
        repaint();
    }
    else if (tree.hasType(Project::IDs::MIDI_CLIP) || tree.hasType(Project::IDs::MIDI_CLIPS))
    {
        for (auto* lane : trackLanes)
            if (lane->getTrackType() != TrackType::Audio)
                lane->repaint();
        repaint();
    }
    else if (tree.hasType(Project::IDs::NOTE))
    {
        repaint();
    }
}

void ArrangementView::valueTreeChildAdded(juce::ValueTree&, juce::ValueTree& child)
{
    if (child.hasType(Project::IDs::NOTES) && projectState)
    {
        // Atomic bulk import (MIXER already swapped immediately before NOTES):
        // rebuild headers, lanes, mix button, and song zoom in one single pass.
        refreshFromProjectState();
    }
    else if (child.hasType(Project::IDs::TRACK) && projectState)
    {
        trackList.bindToProject(*projectState);
        syncTrackLanes();
    }
    else if (child.hasType(Project::IDs::AUDIO_CLIP))
    {
        for (auto* lane : trackLanes)
            if (lane->getTrackType() == TrackType::Audio)
                lane->repaint();
        repaint();
    }
    else if (child.hasType(Project::IDs::MIDI_CLIP) || child.hasType(Project::IDs::MIDI_CLIPS))
    {
        for (auto* lane : trackLanes)
            if (lane->getTrackType() != TrackType::Audio)
                lane->repaint();
        repaint();
    }
    else if (child.hasType(Project::IDs::NOTE))
    {
        for (auto* lane : trackLanes)
            lane->repaint();
    }
}

void ArrangementView::valueTreeChildRemoved(juce::ValueTree&, juce::ValueTree& child, int)
{
    if (child.hasType(Project::IDs::TRACK) && projectState)
    {
        trackList.bindToProject(*projectState);
        syncTrackLanes();
    }
    else if (child.hasType(Project::IDs::AUDIO_CLIP))
    {
        const juce::String removedId = child.getProperty(Project::IDs::clipId).toString();
        if (removedId.isNotEmpty() && selectedAudioClipId == removedId)
            selectedAudioClipId.clear();
        for (auto* lane : trackLanes)
            if (lane->getTrackType() == TrackType::Audio)
                lane->repaint();
        repaint();
    }
    else if (child.hasType(Project::IDs::MIDI_CLIP) || child.hasType(Project::IDs::MIDI_CLIPS))
    {
        if (child.hasType(Project::IDs::MIDI_CLIPS))
        {
            selectedMidiClipId.clear();
            selectedMidiClipTrackIndex = -1;
            for (auto* lane : trackLanes)
                lane->setSelectedMidiClipId({});
        }
        else
        {
            const juce::String removedId = child.getProperty(Project::IDs::clipId).toString();
            if (removedId.isNotEmpty() && selectedMidiClipId == removedId)
            {
                selectedMidiClipId.clear();
                selectedMidiClipTrackIndex = -1;
                for (auto* lane : trackLanes)
                    lane->setSelectedMidiClipId({});
            }
        }
        for (auto* lane : trackLanes)
            if (lane->getTrackType() != TrackType::Audio)
                lane->repaint();
        repaint();
    }
    else if (child.hasType(Project::IDs::NOTE))
    {
        for (auto* lane : trackLanes)
            lane->repaint();
    }
}

//==============================================================================
void ArrangementView::scrollBarMoved(juce::ScrollBar* scrollBar, double /*newRangeStart*/)
{
    if (isSyncingScroll)
        return;
    
    isSyncingScroll = true;
    if (scrollBar == &lanesViewport.getVerticalScrollBar())
    {
        trackList.getViewport().setViewPosition(0, lanesViewport.getViewPositionY());
    }
    else if (scrollBar == &lanesViewport.getHorizontalScrollBar())
    {
        syncScrollFromViewport();
    }
    isSyncingScroll = false;
    repaint();
}

void ArrangementView::syncScrollFromViewport()
{
    float pixelsPerSecond = 100.0f * hZoom;
    const int viewX = lanesViewport.getViewPositionX();
    const int viewW = lanesViewport.getWidth();
    scrollX = viewX / pixelsPerSecond;
    for (auto* lane : trackLanes)
    {
        if (lane != nullptr)
        {
            lane->setViewportVisibleHorizontalRange(viewX, viewW);
            if (lane->isExpanded() || lane->getTrackType() == TrackType::Audio)
                lane->repaint();
        }
    }
    repaint();
}

//==============================================================================
void ArrangementView::syncTrackLanes()
{
    int trackCount = trackList.getTrackCount();
    while (trackLanes.size() > trackCount)
        trackLanes.removeLast();
    
    while (trackLanes.size() < trackCount)
    {
        int laneIndex = trackLanes.size();
        auto* lane = trackLanes.add(new TrackLaneContent(laneIndex, audioEngine, &waveformPeakCache));
        lane->onZoomRequested = [this](float newZoom) { setHorizontalZoom(newZoom); };
        lane->onTrackClicked = [this](int idx) {
            if (repairedHighlightActive)
                clearRepairedHighlight();
            trackList.selectTrack(idx);
        };
        lane->onClipDoubleClicked = [this](int idx) {
            if (auto* header = trackList.getTrackHeader(idx))
            {
                header->setExpanded(!header->isExpanded());
                trackExpandedChanged(idx, header->isExpanded());
            }
        };
        lane->onAudioClipSelected = [this](int idx, const juce::String& clipId) {
            selectedAudioClipId = clipId;
            if (clipId.isNotEmpty())
            {
                selectedMidiClipId.clear();
                selectedMidiClipTrackIndex = -1;
                for (auto* l : trackLanes)
                    l->setSelectedMidiClipId({});
            }
            for (int j = 0; j < trackLanes.size(); ++j)
                if (j != idx)
                    trackLanes[j]->setSelectedClipId({});
        };
        lane->onMidiClipSelected = [this](int idx, const juce::String& clipId) {
            selectedMidiClipId = clipId;
            selectedMidiClipTrackIndex = clipId.isNotEmpty() ? idx : -1;
            if (clipId.isNotEmpty())
            {
                selectedAudioClipId.clear();
                for (auto* l : trackLanes)
                    l->setSelectedClipId({});
            }
            for (int j = 0; j < trackLanes.size(); ++j)
                if (j != idx)
                    trackLanes[j]->setSelectedMidiClipId({});
        };
        lane->onMidiClipOpenInPianoRoll = [this](int idx, double startBeats, double endBeats) {
            listeners.call(&ArrangementView::Listener::arrangementMidiClipPianoRollRequested,
                           idx, startBeats, endBeats);
        };
        lane->onImportAudioAtBeatRequested = [this](int idx, double beat) {
            importAudioFileToTrack(idx, beat);
        };
        lane->onDeleteAudioTrackRequested = [this](int idx) {
            if (trackList.getTrackCount() > 1)
                trackList.removeTrack(idx);
        };
        lane->onMonitorModeChangedFromStrip = [this](int idx, int monMode) {
            trackMonitorModeChanged(idx, monMode);
        };
        if (projectState)
            lane->setProjectState(projectState);
        lane->setBPM(currentBPM);
        lane->setSnapDivisionPerBar(snapDivisionPerBar);
        lane->setPlayheadPositionSeconds(playheadPosition);
        lane->setHorizontalZoom(hZoom);
        lane->setViewportVisibleHorizontalRange(lanesViewport.getViewPositionX(), lanesViewport.getWidth());
        lanesContent.addAndMakeVisible(lane);
    }
    
    syncLaneAppearances();
    updateLanesLayout();
}

void ArrangementView::syncLaneAppearances()
{
    const int selIdx = trackList.getSelectedTrackIndex();
    for (int i = 0; i < trackLanes.size(); ++i)
    {
        if (auto* h = trackList.getTrackHeader(i))
        {
            trackLanes[i]->setTrackIndex(i);
            trackLanes[i]->setTrackType(h->getTrackType());
            trackLanes[i]->setExpanded(h->isExpanded());
            trackLanes[i]->setTrackAppearance(h->getTrackName(), h->getTrackColour(), i == selIdx);
            trackLanes[i]->syncAudioControlsFromProject();
        }
    }
}

void ArrangementView::updateLanesLayout()
{
    const float totalDuration = 600.0f;
    const float pixelsPerSecond = 100.0f * hZoom;
    const int contentWidth = juce::jmax(juce::jmax(1000, lanesViewport.getWidth()), (int)(totalDuration * pixelsPerSecond));
    const int viewportHeight = lanesViewport.getHeight();
    const int viewX = lanesViewport.getViewPositionX();
    const int viewW = lanesViewport.getWidth();
    
    if (focusedTrackIndex >= 0 && focusedTrackIndex < trackLanes.size())
    {
        lanesContent.sectionLayout = {};
        const int focusedHeight = juce::jmax(220, viewportHeight / 2);
        for (int i = 0; i < trackLanes.size(); ++i)
        {
            if (i == focusedTrackIndex)
            {
                trackLanes[i]->setVisible(true);
                trackLanes[i]->setExpanded(true);
                trackLanes[i]->setViewportVisibleHorizontalRange(viewX, viewW);
                trackLanes[i]->setBounds(0, 0, contentWidth, focusedHeight);
            }
            else
            {
                trackLanes[i]->setVisible(false);
            }
        }
        trackList.setBottomScrollPadding(0);
        lanesContent.setSize(contentWidth, focusedHeight);
    }
    else
    {
        const auto layout = trackList.computeVerticalLayout();
        lanesContent.sectionLayout = layout;
        lanesContent.sectionHeaderHeight = trackList.getSectionHeaderHeight();

        for (const auto& entry : layout.tracks)
        {
            if (entry.trackIndex >= 0 && entry.trackIndex < trackLanes.size())
            {
                auto* lane = trackLanes[entry.trackIndex];
                lane->setVisible(true);
                lane->setViewportVisibleHorizontalRange(viewX, viewW);
                lane->setBounds(0, entry.y, contentWidth, entry.height);
            }
        }

        {
            juce::ScopedValueSetter<bool> scrollGuard(isSyncingScroll, true);

            // Size lanesContent once to resolve horizontal scrollbar visibility before measuring visible height.
            const int initialRightVisibleH = lanesViewport.getMaximumVisibleHeight();
            lanesContent.setSize(contentWidth, juce::jmax(layout.totalHeight, initialRightVisibleH));

            // Symmetric bottom scroll padding ensures leftMaxScrollY == rightMaxScrollY identically
            // across all track counts, window heights, H-scrollbar states, and expanded/collapsed lanes.
            for (int pass = 0; pass < 2; ++pass)
            {
                const int leftVisibleH = trackList.getViewport().getMaximumVisibleHeight();
                const int rightVisibleH = lanesViewport.getMaximumVisibleHeight();
                int padLeft = 0;
                int padRight = 0;
                if (leftVisibleH > 0 && rightVisibleH > 0)
                {
                    padLeft = juce::jmax(0, leftVisibleH - rightVisibleH);
                    padRight = juce::jmax(0, rightVisibleH - leftVisibleH);
                }

                trackList.setBottomScrollPadding(padLeft);
                lanesContent.setSize(contentWidth, juce::jmax(layout.totalHeight + padRight, rightVisibleH));

                if (lanesViewport.getMaximumVisibleHeight() == rightVisibleH)
                    break;
            }

            // Lock left header viewport Y to right lanes viewport Y and refresh horizontal visible range.
            trackList.getViewport().setViewPosition(0, lanesViewport.getViewPositionY());
            syncScrollFromViewport();
        }
        lanesContent.repaint();
    }
}

int ArrangementView::estimateSongBars() const
{
    int highestBar = 8;
    if (projectState != nullptr)
    {
        auto notesNode = projectState->getState().getChildWithName(Project::IDs::NOTES);
        if (notesNode.isValid())
        {
            for (int i = 0; i < notesNode.getNumChildren(); ++i)
            {
                auto n = notesNode.getChild(i);
                if (!n.hasType(Project::IDs::NOTE)) continue;
                const double endBeat = (double)n.getProperty(Project::IDs::start, 0.0)
                                     + (double)n.getProperty(Project::IDs::length, 0.25);
                highestBar = juce::jmax(highestBar, (int)std::ceil(endBeat / 4.0));
            }
        }

        // Also scan Audio Clip and explicit MIDI Clip end times
        const double bpm = (currentBPM > 0)
            ? (double)currentBPM
            : getProjectGenerationBpmOrFallback(projectState, 120.0);
        auto mixerNode = projectState->getMixerNode();
        if (mixerNode.isValid())
        {
            for (const auto& trackNode : mixerNode)
            {
                if (Project::ProjectState::isAudioTrack(trackNode))
                {
                    auto clipsNode = trackNode.getChildWithName(Project::IDs::AUDIO_CLIPS);
                    if (!clipsNode.isValid())
                        continue;
                    for (const auto& clipNode : clipsNode)
                    {
                        if (!clipNode.hasType(Project::IDs::AUDIO_CLIP))
                            continue;
                        const double startBeats = (double)clipNode.getProperty(Project::IDs::startBeats, 0.0);
                        const double durSec = (double)clipNode.getProperty(Project::IDs::durationSeconds, 0.0);
                        const double endBeat = startBeats + durSec * (juce::jmax(40.0, bpm) / 60.0);
                        highestBar = juce::jmax(highestBar, (int)std::ceil(endBeat / 4.0));
                    }
                }
                else if (trackNode.hasType(Project::IDs::TRACK))
                {
                    auto midiClipsNode = trackNode.getChildWithName(Project::IDs::MIDI_CLIPS);
                    if (!midiClipsNode.isValid())
                        continue;
                    for (const auto& clipNode : midiClipsNode)
                    {
                        if (!clipNode.hasType(Project::IDs::MIDI_CLIP))
                            continue;
                        const double endBeat = (double)clipNode.getProperty(Project::IDs::endBeats, 0.0);
                        highestBar = juce::jmax(highestBar, (int)std::ceil(endBeat / 4.0));
                    }
                }
            }
        }
    }
    return juce::jmax(8, ((highestBar + 3) / 4) * 4);
}

void ArrangementView::drawTimelineRuler(juce::Graphics& g, juce::Rectangle<int> bounds)
{
    g.setColour(AppColours::surface);
    g.fillRect(bounds);

    auto sectionStrip = bounds.removeFromTop(16);
    g.setColour(AppColours::surface.darker(0.14f));
    g.fillRect(sectionStrip);
    g.setColour(AppColours::border.withAlpha(0.75f));
    g.drawHorizontalLine(sectionStrip.getBottom() - 1, (float)sectionStrip.getX(), (float)sectionStrip.getRight());
    g.drawHorizontalLine(bounds.getBottom() - 1, (float)bounds.getX(), (float)bounds.getRight());
    
    const double secondsPerBeat = 60.0 / juce::jmax(40.0, (double)currentBPM);
    const double secondsPerBar = secondsPerBeat * 4.0;
    const float pixelsPerSecond = 100.0f * hZoom;
    const int viewportScrollX = lanesViewport.getViewPositionX();

    // Draw song section pills in top 16px strip
    {
        juce::Graphics::ScopedSaveState clip(g);
        g.reduceClipRegion(sectionStrip);

        std::vector<CritiqueSectionSpec> rulerSections = songSections;
        if (rulerSections.empty())
            rulerSections = buildDefaultStudioSections(estimateSongBars());

        for (const auto& sec : rulerSections)
        {
            const int zeroStart = (sec.startBar >= 1) ? (sec.startBar - 1) : juce::jmax(0, sec.startBar);
            const int zeroEndExcl = juce::jmax(zeroStart + 1, sec.endBar);
            const float sx = (float)sectionStrip.getX() + (float)((double)zeroStart * secondsPerBar * pixelsPerSecond) - (float)viewportScrollX;
            const float sw = (float)((double)(zeroEndExcl - zeroStart) * secondsPerBar * pixelsPerSecond);
            if (sx + sw < sectionStrip.getX() || sx > sectionStrip.getRight())
                continue;

            auto pill = juce::Rectangle<float>(sx + 1.0f, (float)sectionStrip.getY() + 1.0f, juce::jmax(18.0f, sw - 2.0f), 13.0f);
            g.setColour(AppColours::surfaceAlt);
            g.fillRoundedRectangle(pill, 3.0f);
            g.setColour(AppColours::textSecondary);
            g.setFont(juce::Font(9.5f, juce::Font::bold));
            g.drawFittedText(sec.name, pill.toNearestInt().reduced(4, 0),
                             juce::Justification::centredLeft, 1);
        }

        // Draw active Loop / Selection Brace on top strip
        const int sBar = juce::jmin(selectionStartBar, selectionEndBar);
        const int eBar = juce::jmax(sBar + 1, juce::jmax(selectionStartBar, selectionEndBar));
        const float lx1 = (float)sectionStrip.getX() + (float)((double)sBar * secondsPerBar * pixelsPerSecond) - (float)viewportScrollX;
        const float lx2 = (float)sectionStrip.getX() + (float)((double)eBar * secondsPerBar * pixelsPerSecond) - (float)viewportScrollX;
        if (lx2 > sectionStrip.getX() && lx1 < sectionStrip.getRight())
        {
            auto brace = juce::Rectangle<float>(lx1, (float)sectionStrip.getY() + 1.0f, juce::jmax(6.0f, lx2 - lx1), 13.0f);
            const auto braceCol = loopRangeEnabled ? AppColours::primary : AppColours::accent;
            g.setColour(braceCol.withAlpha(loopRangeEnabled ? 0.55f : 0.30f));
            g.fillRoundedRectangle(brace, 3.0f);
            g.setColour(braceCol);
            g.drawRoundedRectangle(brace, 3.0f, 1.3f);
        }

        // Slice 7 (#6): Glowing critique section pills on timeline ruler
        if (!highlightedBarRanges.empty())
        {
            const juce::Colour glowCol = AppColours::mpcAmber;
            for (size_t idx = 0; idx < highlightedBarRanges.size(); ++idx)
            {
                const auto& r = highlightedBarRanges[idx];
                const int zeroStart = (r.first >= 1) ? (r.first - 1) : juce::jmax(0, r.first);
                const int zeroEndExcl = (r.first >= 1)
                    ? juce::jmax(zeroStart + 1, r.second)
                    : juce::jmax(zeroStart + 1, r.second);
                const float hx1 = (float)sectionStrip.getX() + (float)((double)zeroStart * secondsPerBar * pixelsPerSecond) - (float)viewportScrollX;
                const float hx2 = (float)sectionStrip.getX() + (float)((double)zeroEndExcl * secondsPerBar * pixelsPerSecond) - (float)viewportScrollX;
                if (hx2 <= (float)sectionStrip.getX() || hx1 >= (float)sectionStrip.getRight())
                    continue;

                auto hPill = juce::Rectangle<float>(hx1, (float)sectionStrip.getY() + 0.5f, juce::jmax(10.0f, hx2 - hx1), 14.0f);
                g.setColour(glowCol.withAlpha(0.36f));
                g.fillRoundedRectangle(hPill, 3.0f);
                g.setColour(glowCol.brighter(0.25f));
                g.drawRoundedRectangle(hPill, 3.0f, 1.5f);

                if ((int)idx < highlightedSectionNames.size() && highlightedSectionNames[(int)idx].isNotEmpty())
                {
                    g.setColour(juce::Colours::white);
                    g.setFont(juce::Font(9.5f, juce::Font::bold));
                    g.drawFittedText(highlightedSectionNames[(int)idx], hPill.toNearestInt().reduced(4, 0),
                                     juce::Justification::centredLeft, 1);
                }
            }
        }
        // Slice 7.5: Pulsing regenerating pill on timeline ruler while /regenerate runs
        if (regeneratingHighlightActive)
        {
            const float pulse = 0.5f + 0.5f * std::sin(regeneratingPulsePhase);
            const int s0 = juce::jmax(0, regeneratingStartBar);
            const int e0 = juce::jmax(s0 + 1, regeneratingEndBar);
            const float rx1 = (float)sectionStrip.getX() + (float)((double)s0 * secondsPerBar * pixelsPerSecond) - (float)viewportScrollX;
            const float rx2 = (float)sectionStrip.getX() + (float)((double)e0 * secondsPerBar * pixelsPerSecond) - (float)viewportScrollX;
            if (rx2 > (float)sectionStrip.getX() && rx1 < (float)sectionStrip.getRight())
            {
                const juce::Colour regenCol = AppColours::mpcAccent.interpolatedWith(AppColours::mpcAmber, pulse);
                auto rPill = juce::Rectangle<float>(rx1, (float)sectionStrip.getY() + 0.5f, juce::jmax(20.0f, rx2 - rx1), 14.0f);
                g.setColour(regenCol.withAlpha(0.45f + 0.25f * pulse));
                g.fillRoundedRectangle(rPill, 3.0f);
                g.setColour(regenCol.brighter(0.35f));
                g.drawRoundedRectangle(rPill, 3.0f, 1.8f);
                g.setColour(juce::Colours::white);
                g.setFont(juce::Font(9.0f, juce::Font::bold));
                g.drawFittedText("REGEN " + juce::String(s0 + 1) + "-" + juce::String(e0),
                                 rPill.toNearestInt().reduced(3, 0),
                                 juce::Justification::centredLeft, 1);
            }
        }
        // Slice 7.5 Round-2: Post-repair emerald-green pill on timeline ruler
        if (repairedHighlightActive && !regeneratingHighlightActive)
        {
            const int s0 = juce::jmax(0, repairedStartBar);
            const int e0 = juce::jmax(s0 + 1, repairedEndBar);
            const float rx1 = (float)sectionStrip.getX() + (float)((double)s0 * secondsPerBar * pixelsPerSecond) - (float)viewportScrollX;
            const float rx2 = (float)sectionStrip.getX() + (float)((double)e0 * secondsPerBar * pixelsPerSecond) - (float)viewportScrollX;
            if (rx2 > (float)sectionStrip.getX() && rx1 < (float)sectionStrip.getRight())
            {
                const juce::Colour emeraldCol(0xFF10B981);
                auto rPill = juce::Rectangle<float>(rx1, (float)sectionStrip.getY() + 0.5f, juce::jmax(22.0f, rx2 - rx1), 14.0f);
                g.setColour(emeraldCol.withAlpha(0.45f));
                g.fillRoundedRectangle(rPill, 3.0f);
                g.setColour(emeraldCol.brighter(0.35f));
                g.drawRoundedRectangle(rPill, 3.0f, 1.6f);
                g.setColour(juce::Colours::white);
                g.setFont(juce::Font(9.0f, juce::Font::bold));
                g.drawFittedText("REPAIRED " + juce::String(s0 + 1) + "-" + juce::String(e0),
                                 rPill.toNearestInt().reduced(3, 0),
                                 juce::Justification::centredLeft, 1);
            }
        }
    }

    // Draw 1-indexed Bar numbers in bottom 20px strip
    g.setFont(juce::Font(11.0f, juce::Font::bold));
    for (double time = 0.0; time < 600.0; time += secondsPerBar)
    {
        float x = bounds.getX() + (float)(time * pixelsPerSecond) - viewportScrollX;
        if (x < bounds.getX() - 40 || x > bounds.getRight() + 40)
            continue;
        
        int bar, beat, tick;
        timeToBarBeat(time, bar, beat, tick);
        g.setColour(AppColours::textPrimary);
        g.drawText(juce::String(bar + 1), (int)x + 4, bounds.getY(), 36, bounds.getHeight(),
                   juce::Justification::centredLeft);
    }
}

void ArrangementView::paintOverChildren(juce::Graphics& g)
{
    const double secondsPerBeat = 60.0 / juce::jmax(40.0, (double)currentBPM);
    const double secondsPerBar = secondsPerBeat * 4.0;
    const float pixelsPerSecond = 100.0f * hZoom;
    const int viewportScrollX = lanesViewport.getViewPositionX();

    auto chooseGridDivisionsPerBeat = [](float pixelsPerBeat) {
        if (pixelsPerBeat >= 140.0f) return 4;
        if (pixelsPerBeat >= 80.0f)  return 2;
        return 1;
    };
    const float pixelsPerBeat = (float)(secondsPerBeat * pixelsPerSecond);
    const int gridDiv = chooseGridDivisionsPerBeat(pixelsPerBeat);
    const double stepSeconds = secondsPerBeat / (double)gridDiv;
    
    auto gridArea = getLocalBounds().withTrimmedTop(toolbarHeight);
    gridArea.removeFromLeft(trackListWidth);
    const int rulerTop = toolbarHeight;
    const int rulerBottom = toolbarHeight + rulerHeight;
    const int visibleLanesBottom = (lanesViewport.getMaximumVisibleHeight() > 0)
        ? (lanesViewport.getY() + lanesViewport.getMaximumVisibleHeight())
        : gridArea.getBottom();
    const int lanesBottom = juce::jmin(gridArea.getBottom(), visibleLanesBottom);

    // Shaded Loop / Regenerate bar-range overlay across lanes
    {
        juce::Graphics::ScopedSaveState clipState(g);
        g.reduceClipRegion(gridArea.withTop(rulerBottom).withBottom(juce::jmax(rulerBottom, lanesBottom)));
        if (loopRangeEnabled || hasCustomLoopRange)
        {
            const int sBar = juce::jmin(selectionStartBar, selectionEndBar);
            const int eBar = juce::jmax(sBar + 1, juce::jmax(selectionStartBar, selectionEndBar));
            const float rx1 = (float)gridArea.getX() + (float)((double)sBar * secondsPerBar * pixelsPerSecond) - (float)viewportScrollX;
            const float rx2 = (float)gridArea.getX() + (float)((double)eBar * secondsPerBar * pixelsPerSecond) - (float)viewportScrollX;
            if (rx2 > gridArea.getX() && rx1 < gridArea.getRight())
            {
                const auto rangeCol = loopRangeEnabled ? AppColours::primary : AppColours::accent;
                g.setColour(rangeCol.withAlpha(loopRangeEnabled ? 0.08f : 0.04f));
                g.fillRect(rx1, (float)rulerBottom, rx2 - rx1, (float)(lanesBottom - rulerBottom));
                g.setColour(rangeCol.withAlpha(0.45f));
                g.drawVerticalLine((int)rx1, (float)rulerBottom, (float)lanesBottom);
                g.drawVerticalLine((int)rx2, (float)rulerBottom, (float)lanesBottom);
            }
        }

        // Slice 7.5: Strict per-track highlight filtering with ZERO unselected-track opacity bleed.
        // Uses computeActiveHighlightRects() as single source of truth so matched track lanes
        // glow crisply with bright border + accent bar + badge directly on the lane (no need to click into a track).
        const auto activeHighlightRects = computeActiveHighlightRects();
        if (!activeHighlightRects.empty())
        {
            const juce::Colour glowAmber = AppColours::mpcAmber;
            const juce::Colour glowCyan = AppColours::mpcAccent;
            const bool filterTracks = !highlightedTrackRoles.isEmpty();

            juce::String tagText;
            if (filterTracks)
            {
                tagText = highlightedTrackRoles.joinIntoString(", ").toUpperCase();
                if (!highlightedSectionNames.isEmpty())
                    tagText << " | " << highlightedSectionNames.joinIntoString(", ");
            }

            for (const auto& cell : activeHighlightRects)
            {
                if (filterTracks)
                {
                    // Strictly inside matching track lane Y-bounds ONLY (zero vertical bleed across unselected tracks)
                    g.setColour(glowAmber.withAlpha(0.28f));
                    g.fillRoundedRectangle(cell.reduced(0.5f), 3.0f);
                    g.setColour(glowCyan.withAlpha(0.12f));
                    g.fillRoundedRectangle(cell.reduced(2.5f), 2.5f);
                    g.setColour(glowAmber.brighter(0.35f).withAlpha(0.95f));
                    g.drawRoundedRectangle(cell.reduced(1.0f), 3.0f, 2.2f);

                    // Bright left-edge indicator bar inside the matched track lane
                    const float barW = juce::jmin(4.0f, cell.getWidth());
                    g.setColour(glowCyan.brighter(0.30f).withAlpha(0.95f));
                    g.fillRect(cell.getX() + 1.0f, cell.getY() + 1.0f, barW, juce::jmax(1.0f, cell.getHeight() - 2.0f));

                    // Compact high-contrast role/section badge so highlighted track is unmistakable at a glance
                    if (tagText.isNotEmpty() && cell.getWidth() >= 48.0f && cell.getHeight() >= 20.0f)
                    {
                        const float pillW = juce::jmin(cell.getWidth() - 12.0f, juce::jmax(52.0f, (float)tagText.length() * 6.5f + 14.0f));
                        juce::Rectangle<float> badge(cell.getX() + 8.0f, cell.getY() + 3.0f, pillW, 15.0f);
                        g.setColour(juce::Colour(0xE011161F));
                        g.fillRoundedRectangle(badge, 3.5f);
                        g.setColour(glowAmber.brighter(0.35f));
                        g.drawRoundedRectangle(badge, 3.5f, 1.0f);
                        g.setColour(juce::Colours::white);
                        g.setFont(juce::Font(9.5f, juce::Font::bold));
                        g.drawFittedText(tagText, badge.toNearestInt().reduced(4, 0),
                                         juce::Justification::centredLeft, 1);
                    }
                }
                else
                {
                    // Section-only highlight (no specific track selected) -> span visible track lanes cleanly
                    g.setColour(glowAmber.withAlpha(0.16f));
                    g.fillRect(cell);
                    g.setColour(glowAmber.brighter(0.28f).withAlpha(0.88f));
                    g.drawLine(cell.getX(), cell.getY(), cell.getX(), cell.getBottom(), 2.0f);
                    g.drawLine(cell.getRight(), cell.getY(), cell.getRight(), cell.getBottom(), 2.0f);
                    g.drawHorizontalLine((int)cell.getY(), cell.getX(), cell.getRight());
                    g.drawHorizontalLine((int)cell.getBottom() - 1, cell.getX(), cell.getRight());
                }
            }
        }

        // Slice 7.5: Live targeted /regenerate overlay ("REGENERATING BARS X-Y [Tracks]...")
        if (regeneratingHighlightActive)
        {
            const auto regenRects = computeRegeneratingHighlightRects();
            const float pulse = 0.5f + 0.5f * std::sin(regeneratingPulsePhase);
            const juce::Colour regenCyan = AppColours::mpcAccent;
            const juce::Colour regenAmber = AppColours::mpcAmber;
            const juce::Colour borderCol = regenCyan.interpolatedWith(regenAmber, pulse).brighter(0.25f);

            for (const auto& rc : regenRects)
            {
                g.setColour(regenCyan.withAlpha(0.20f + 0.10f * pulse));
                g.fillRoundedRectangle(rc.reduced(0.5f), 4.0f);
                g.setColour(regenAmber.withAlpha(0.12f + 0.08f * (1.0f - pulse)));
                g.fillRoundedRectangle(rc.reduced(3.0f), 3.0f);
                g.setColour(borderCol.withAlpha(0.96f));
                g.drawRoundedRectangle(rc.reduced(1.0f), 4.0f, 2.5f);
            }

            const juce::String bannerText = getRegeneratingBannerText();
            if (bannerText.isNotEmpty())
            {
                const float anchorX = !regenRects.empty()
                    ? regenRects.front().getX() + 8.0f
                    : (float)gridArea.getX() + 12.0f;
                const float anchorY = !regenRects.empty()
                    ? juce::jmax((float)rulerBottom + 4.0f, regenRects.front().getY() + 4.0f)
                    : (float)rulerBottom + 8.0f;
                const float desiredW = juce::jmin((float)gridArea.getWidth() - 16.0f,
                                                  juce::jmax(180.0f, (float)bannerText.length() * 7.2f + 24.0f));
                const float clampedX = juce::jlimit((float)gridArea.getX() + 6.0f,
                                                    juce::jmax((float)gridArea.getX() + 6.0f, (float)gridArea.getRight() - desiredW - 6.0f),
                                                    anchorX);
                juce::Rectangle<float> pill(clampedX, anchorY, desiredW, 22.0f);
                g.setColour(juce::Colour(0xF00E1520));
                g.fillRoundedRectangle(pill, 5.0f);
                g.setColour(borderCol);
                g.drawRoundedRectangle(pill, 5.0f, 1.8f);
                g.setColour(juce::Colours::white);
                g.setFont(juce::Font(11.0f, juce::Font::bold));
                g.drawFittedText(bannerText, pill.toNearestInt().reduced(8, 0),
                                 juce::Justification::centred, 1);
            }
        }

        // Slice 7.5 Round-2: Post-repair emerald-green visual diff confirmation highlight
        if (repairedHighlightActive && !regeneratingHighlightActive)
        {
            const auto repRects = computeRepairedHighlightRects();
            const juce::Colour emeraldCol(0xFF10B981);
            const juce::Colour emeraldBright = emeraldCol.brighter(0.35f);

            for (const auto& rc : repRects)
            {
                g.setColour(emeraldCol.withAlpha(0.24f));
                g.fillRoundedRectangle(rc.reduced(0.5f), 4.0f);
                g.setColour(emeraldBright.withAlpha(0.11f));
                g.fillRoundedRectangle(rc.reduced(3.0f), 3.0f);
                g.setColour(emeraldBright.withAlpha(0.95f));
                g.drawRoundedRectangle(rc.reduced(1.0f), 4.0f, 2.2f);

                // Bright emerald left-edge bar inside matched lane(s)
                const float barW = juce::jmin(4.0f, rc.getWidth());
                g.setColour(emeraldBright);
                g.fillRect(rc.getX() + 1.0f, rc.getY() + 1.0f, barW, juce::jmax(1.0f, rc.getHeight() - 2.0f));
            }

            const juce::String bannerText = getRepairedBannerText();
            if (bannerText.isNotEmpty())
            {
                const float anchorX = !repRects.empty()
                    ? repRects.front().getX() + 8.0f
                    : (float)gridArea.getX() + 12.0f;
                const float anchorY = !repRects.empty()
                    ? juce::jmax((float)rulerBottom + 4.0f, repRects.front().getY() + 4.0f)
                    : (float)rulerBottom + 8.0f;
                const float desiredW = juce::jmin((float)gridArea.getWidth() - 16.0f,
                                                  juce::jmax(180.0f, (float)bannerText.length() * 7.0f + 24.0f));
                const float clampedX = juce::jlimit((float)gridArea.getX() + 6.0f,
                                                    juce::jmax((float)gridArea.getX() + 6.0f, (float)gridArea.getRight() - desiredW - 6.0f),
                                                    anchorX);
                juce::Rectangle<float> pill(clampedX, anchorY, desiredW, 22.0f);
                g.setColour(juce::Colour(0xF00B1C16));
                g.fillRoundedRectangle(pill, 5.0f);
                g.setColour(emeraldBright);
                g.drawRoundedRectangle(pill, 5.0f, 1.8f);
                g.setColour(juce::Colours::white);
                g.setFont(juce::Font(11.0f, juce::Font::bold));
                g.drawFittedText(bannerText, pill.toNearestInt().reduced(8, 0),
                                 juce::Justification::centred, 1);
            }
        }
    }
    
    // Unified bar/beat grid lines
    for (double time = 0.0; time < 600.0; time += stepSeconds)
    {
        float x = gridArea.getX() + (float)(time * pixelsPerSecond) - viewportScrollX;
        if (x < gridArea.getX() - 2 || x > gridArea.getRight() + 2)
            continue;
        
        const double beats = time / secondsPerBeat;
        const int subIndex = (int)std::llround(beats * (double)gridDiv);
        const bool isBar = (subIndex % (gridDiv * 4)) == 0;
        const bool isBeat = (subIndex % gridDiv) == 0;
        
        if (isBar)
        {
            g.setColour(AppColours::border.withAlpha(0.65f));
            g.drawLine(x, (float)(rulerTop + 16), x, (float)lanesBottom, 1.3f);
        }
        else if (isBeat)
        {
            g.setColour(AppColours::border.withAlpha(0.24f));
            g.drawVerticalLine((int)x, (float)rulerBottom, (float)lanesBottom);
            g.setColour(AppColours::textSecondary.withAlpha(0.35f));
            g.drawVerticalLine((int)x, (float)(rulerBottom - 5), (float)rulerBottom);
        }
        else
        {
            g.setColour(AppColours::border.withAlpha(0.11f));
            g.drawVerticalLine((int)x, (float)rulerBottom, (float)lanesBottom);
        }
    }

    // Playhead cap in ruler + full-height vertical playhead line
    {
        const float playheadX = (float)gridArea.getX() + (float)(playheadPosition * pixelsPerSecond) - (float)viewportScrollX;
        if (playheadX >= (float)gridArea.getX() - 8.0f && playheadX <= (float)gridArea.getRight() + 8.0f)
        {
            juce::Graphics::ScopedSaveState clipState(g);
            g.reduceClipRegion(gridArea);

            const auto accent = AppColours::primaryLight;
            g.setColour(accent);
            g.drawLine(playheadX, (float)(rulerTop + 18), playheadX, (float)lanesBottom, 2.0f);

            juce::Path handle;
            handle.startNewSubPath(playheadX - 6.5f, (float)(rulerTop + 16));
            handle.lineTo(playheadX + 6.5f, (float)(rulerTop + 16));
            handle.lineTo(playheadX + 6.5f, (float)(rulerTop + 23));
            handle.lineTo(playheadX, (float)(rulerTop + 30));
            handle.lineTo(playheadX - 6.5f, (float)(rulerTop + 23));
            handle.closeSubPath();

            g.setColour(accent);
            g.fillPath(handle);
            g.setColour(juce::Colours::white.withAlpha(0.9f));
            g.strokePath(handle, juce::PathStrokeType(1.0f));

            if (isScrubbingPlayhead)
            {
                const int secs = juce::jmax(0, (int)playheadPosition);
                const juce::String pill = juce::String(secs / 60) + ":" + juce::String(secs % 60).paddedLeft('0', 2);
                const int pillW = 44;
                const int pillH = 16;
                int pillX = (int)playheadX + 10;
                if (pillX + pillW > gridArea.getRight() - 4)
                    pillX = (int)playheadX - pillW - 10;
                juce::Rectangle<int> pillRect(pillX, rulerTop + 18, pillW, pillH);
                g.setColour(AppColours::surfaceAlt);
                g.fillRoundedRectangle(pillRect.toFloat(), 4.0f);
                g.setColour(accent);
                g.drawRoundedRectangle(pillRect.toFloat(), 4.0f, 1.0f);
                g.setColour(AppColours::textPrimary);
                g.setFont(10.5f);
                g.drawText(pill, pillRect, juce::Justification::centred);
            }
        }
    }

    // External audio file drag-and-drop visual overlay
    if (fileDragActive)
    {
        juce::Graphics::ScopedSaveState clipState(g);
        g.reduceClipRegion(gridArea.withTop(rulerBottom).withBottom(juce::jmax(rulerBottom, lanesBottom)));
        const juce::Colour dropCol(0xFF2196F3);

        if (fileDragTargetTrackIndex >= 0 && fileDragTargetTrackIndex < trackLanes.size())
        {
            const auto laneBounds = trackLanes[fileDragTargetTrackIndex]->getBounds();
            const int screenY = rulerBottom + laneBounds.getY() - lanesViewport.getViewPositionY();
            juce::Rectangle<int> hl(gridArea.getX(), screenY, gridArea.getWidth(), laneBounds.getHeight());
            g.setColour(dropCol.withAlpha(0.18f));
            g.fillRect(hl);
            g.setColour(dropCol);
            g.drawRect(hl, 2);
        }
        else
        {
            const int bottomH = 44;
            juce::Rectangle<int> dropBanner(gridArea.getX() + 12,
                                            juce::jmax(rulerBottom + 12, lanesBottom - bottomH - 12),
                                            gridArea.getWidth() - 24,
                                            bottomH);
            g.setColour(dropCol.withAlpha(0.22f));
            g.fillRoundedRectangle(dropBanner.toFloat(), 6.0f);
            g.setColour(dropCol);
            g.drawRoundedRectangle(dropBanner.toFloat(), 6.0f, 2.0f);
            g.setColour(juce::Colours::white);
            g.setFont(juce::Font(13.0f, juce::Font::bold));
            g.drawText("+ Drop Audio File to Create New Audio Track", dropBanner, juce::Justification::centred);
        }

        // Vertical snapped insertion line
        if (fileDragMouseX >= gridArea.getX())
        {
            const double dropBeat = beatFromArrangementX((float)fileDragMouseX);
            const float dropX = (float)gridArea.getX()
                + (float)(dropBeat * secondsPerBeat * pixelsPerSecond) - (float)viewportScrollX;
            g.setColour(dropCol.brighter(0.3f));
            g.drawLine(dropX, (float)rulerBottom, dropX, (float)lanesBottom, 2.0f);
        }
    }
}

//==============================================================================
void ArrangementView::timeToBarBeat(double timeSeconds, int& bar, int& beat, int& tick) const
{
    if (currentBPM <= 0)
    {
        bar = 0; beat = 0; tick = 0;
        return;
    }
    const double secondsPerBeat = 60.0 / (double)currentBPM;
    const double beatsTotal = juce::jmax(0.0, timeSeconds) / secondsPerBeat;
    const int totalTicks = (int)std::floor(beatsTotal * 480.0 + 1.0e-6);
    const int beatsInt = totalTicks / 480;
    bar = beatsInt / 4;
    beat = beatsInt % 4;
    tick = totalTicks % 480;
}

juce::String ArrangementView::formatBarBeat(double timeSeconds) const
{
    int bar, beat, tick;
    timeToBarBeat(timeSeconds, bar, beat, tick);
    return juce::String(bar + 1) + "." + juce::String(beat + 1) + "." + juce::String(tick).paddedLeft('0', 3);
}

} // namespace UI
