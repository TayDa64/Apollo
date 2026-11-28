#include "MixerComponent.h"
#include "../Theme/ColourScheme.h"
#include "../../Audio/AudioEngine.h"
#include <algorithm>
#include <vector>

namespace UI
{
    MixerComponent::MixerComponent()
    {
        scopeNoticeLabel.setFont(juce::Font(12.0f));
        scopeNoticeLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
        scopeNoticeLabel.setJustificationType(juce::Justification::centredLeft);
        scopeNoticeLabel.setText("Scope: Audio Track FX inserts & Tonal Balance EQ run LIVE; MIDI bus FX targets offline backend render.",
                                 juce::dontSendNotification);
        scopeNoticeLabel.setTooltip("Linear Audio Track FX inserts and Tonal Balance 6-band EQ run in real time and print into Export Mix WAV. Bus FX targets backend render parity.");
        addAndMakeVisible(scopeNoticeLabel);

        addAndMakeVisible(viewport);
        viewport.setViewedComponent(&container, false);
        viewport.setScrollBarsShown(true, true); // Allow both horizontal and vertical scrolling
        
        // Create master strip
        masterStrip = std::make_unique<ChannelStrip>("Master");
        addAndMakeVisible(*masterStrip);
    }

    MixerComponent::~MixerComponent()
    {
        stopTimer();
        
        if (projectState)
            projectState->removeStateListener(this);
    }

    void MixerComponent::paint(juce::Graphics& g)
    {
        g.fillAll(AppColours::background);

        // Top notice bar subtle divider
        g.setColour(AppColours::surface);
        g.fillRect(0, 0, getWidth(), 26);
        g.setColour(AppColours::border);
        g.drawHorizontalLine(26, 0.0f, (float)getWidth());
        
        // Draw separator line before master strip
        if (masterStrip)
        {
            auto masterBounds = masterStrip->getBounds();
            g.setColour(AppColours::border.brighter(0.2f));
            g.drawVerticalLine(masterBounds.getX() - 2, 26.0f, (float)getHeight());
        }
    }

    void MixerComponent::resized()
    {
        auto area = getLocalBounds();

        auto noticeArea = area.removeFromTop(26).reduced(10, 0);
        scopeNoticeLabel.setBounds(noticeArea);
        area.removeFromTop(4);
        
        // Reserve space for master strip on the right (88px + 2px separator)
        static constexpr int masterStripWidth = 90;
        auto masterArea = area.removeFromRight(masterStripWidth);
        masterArea.removeFromLeft(2); // separator gap
        if (masterStrip)
            masterStrip->setBounds(masterArea);
        
        // Channel strips viewport fills the rest
        viewport.setBounds(area);
        
        // Update container size
        if (strips.size() > 0)
        {
            int stripWidth = 86;
            int totalWidth = strips.size() * stripWidth;
            
            // Ensure minimum height for strips to be usable
            int minHeight = 300;
            int containerHeight = juce::jmax(minHeight, viewport.getHeight() - 16); // -16 for scrollbar
            
            container.setBounds(0, 0, totalWidth, containerHeight);
            
            // Layout strips
            for (int i = 0; i < strips.size(); ++i)
            {
                strips[i]->setBounds(i * stripWidth, 0, stripWidth, container.getHeight());
            }
        }
    }

    void MixerComponent::setTracks(const juce::StringArray& trackNames)
    {
        strips.clear();
        
        for (int i = 0; i < trackNames.size(); ++i)
        {
            auto* strip = new ChannelStrip(trackNames[i]);
            container.addAndMakeVisible(strip);
            strips.add(strip);
            
            // Selection & Audio Track Live FX shortcut
            strip->onSelectionChange = [this, i]() {
                selectTrack(i);
            };
            strip->onFxClicked = [this, i]() {
                selectTrack(i);
                if (onTrackFxRequested)
                    onTrackFxRequested(i);
            };
            
            if (projectState)
            {
                // Bind sliders to project state
                // Volume
                strip->getVolumeSlider().onValueChange = [this, i, strip]() {
                    projectState->setTrackVolume(i, (float)strip->getVolumeSlider().getValue());
                };
                
                // Pan
                strip->getPanSlider().onValueChange = [this, i, strip]() {
                    projectState->setTrackPan(i, (float)strip->getPanSlider().getValue());
                };
                
                // Mute
                strip->getMuteButton().onClick = [this, i, strip]() {
                    projectState->setTrackMute(i, strip->getMuteButton().getToggleState());
                };
                
                // Solo
                strip->getSoloButton().onClick = [this, i, strip]() {
                    projectState->setTrackSolo(i, strip->getSoloButton().getToggleState());
                };
                
                // Initialize from state
                updateStripFromState(i);
            }
        }
        
        // Restore selection or default to 0
        if (selectedTrackIndex >= strips.size()) selectedTrackIndex = 0;
        selectTrack(selectedTrackIndex);
        
        resized();
    }

    void MixerComponent::selectTrack(int index)
    {
        if (index < 0 || index >= strips.size()) return;
        
        selectedTrackIndex = index;
        
        for (int i = 0; i < strips.size(); ++i)
        {
            strips[i]->setSelected(i == selectedTrackIndex);
        }
        
        if (onTrackSelected)
            onTrackSelected(selectedTrackIndex);
    }

    void MixerComponent::bindToProject(Project::ProjectState& state)
    {
        if (projectState)
            projectState->removeStateListener(this);
            
        projectState = &state;
        projectState->addStateListener(this);
        
        // Re-bind existing strips
        for (int i = 0; i < strips.size(); ++i)
        {
            auto* strip = strips[i];
            
            strip->getVolumeSlider().onValueChange = [this, i, strip]() {
                projectState->setTrackVolume(i, (float)strip->getVolumeSlider().getValue());
            };
            
            strip->getPanSlider().onValueChange = [this, i, strip]() {
                projectState->setTrackPan(i, (float)strip->getPanSlider().getValue());
            };
            
            strip->getMuteButton().onClick = [this, i, strip]() {
                projectState->setTrackMute(i, strip->getMuteButton().getToggleState());
            };
            
            strip->getSoloButton().onClick = [this, i, strip]() {
                projectState->setTrackSolo(i, strip->getSoloButton().getToggleState());
            };
            
            updateStripFromState(i);
        }
    }

    void MixerComponent::updateStripFromState(int index)
    {
        if (!projectState || index < 0 || index >= strips.size()) return;
        
        auto trackNode = projectState->getTrackNode(index);
        if (trackNode.isValid())
        {
            auto* strip = strips[index];
            
            // Update UI without triggering callbacks
            juce::ScopedValueSetter<std::function<void()>> volGuard(strip->getVolumeSlider().onValueChange, nullptr);
            strip->getVolumeSlider().setValue(trackNode.getProperty(Project::IDs::volume, 0.8f));
            
            juce::ScopedValueSetter<std::function<void()>> panGuard(strip->getPanSlider().onValueChange, nullptr);
            strip->getPanSlider().setValue(trackNode.getProperty(Project::IDs::pan, 0.0f));
            
            juce::ScopedValueSetter<std::function<void()>> muteGuard(strip->getMuteButton().onClick, nullptr);
            strip->getMuteButton().setToggleState(trackNode.getProperty(Project::IDs::mute, false), juce::dontSendNotification);
            
            juce::ScopedValueSetter<std::function<void()>> soloGuard(strip->getSoloButton().onClick, nullptr);
            strip->getSoloButton().setToggleState(trackNode.getProperty(Project::IDs::solo, false), juce::dontSendNotification);
            
            strip->setName(trackNode.getProperty(Project::IDs::name));

            const bool isAudio = Project::ProjectState::isAudioTrack(trackNode);
            strip->setIsAudioTrack(isAudio);
            if (!isAudio)
            {
                juce::String instText = trackNode.getProperty(Project::IDs::midiInstrumentName).toString();
                if (instText.isEmpty())
                {
                    const auto instId = trackNode.getProperty(Project::IDs::instrumentId).toString();
                    if (instId == "mpc_pads")
                        instText = "Sample Pads";
                }
                strip->setInstrumentLabel(instText);
            }
            else
            {
                strip->setInstrumentLabel({});
            }
        }
    }

    void MixerComponent::scheduleTrackSyncFromProject()
    {
        if (projectState == nullptr || pendingTrackSync)
            return;

        pendingTrackSync = true;
        juce::Component::SafePointer<MixerComponent> safeThis(this);
        juce::MessageManager::callAsync([safeThis]() {
            if (safeThis == nullptr)
                return;
            safeThis->pendingTrackSync = false;
            if (safeThis->projectState == nullptr)
                return;
            std::vector<juce::ValueTree> tracks;
            auto mixerNode = safeThis->projectState->getMixerNode();
            for (const auto& child : mixerNode)
                if (child.hasType(Project::IDs::TRACK))
                    tracks.push_back(child);
            std::stable_sort(tracks.begin(), tracks.end(), [](const juce::ValueTree& a, const juce::ValueTree& b) {
                return (int)a.getProperty(Project::IDs::index, 0) < (int)b.getProperty(Project::IDs::index, 0);
            });
            juce::StringArray names;
            for (const auto& t : tracks)
                names.add(t.getProperty(Project::IDs::name).toString());
            if (!names.isEmpty())
                safeThis->setTracks(names);
        });
    }

    // ProjectState::Listener overrides
    void MixerComponent::valueTreePropertyChanged(juce::ValueTree& treeWhosePropertyHasChanged, const juce::Identifier& property)
    {
        juce::ignoreUnused(property);
        if (treeWhosePropertyHasChanged.hasType(Project::IDs::TRACK))
        {
            int index = treeWhosePropertyHasChanged.getProperty(Project::IDs::index);
            
            // We need to update on the message thread
            juce::Component::SafePointer<MixerComponent> safeThis(this);
            juce::MessageManager::callAsync([safeThis, index]() {
                if (safeThis != nullptr)
                    safeThis->updateStripFromState(index);
            });
        }
    }

    void MixerComponent::valueTreeChildAdded(juce::ValueTree& /*parentTree*/, juce::ValueTree& childWhichHasBeenAdded)
    {
        if ((childWhichHasBeenAdded.hasType(Project::IDs::TRACK)
             || childWhichHasBeenAdded.hasType(Project::IDs::MIXER))
            && projectState != nullptr)
        {
            scheduleTrackSyncFromProject();
        }
    }

    void MixerComponent::valueTreeChildRemoved(juce::ValueTree& /*parentTree*/, juce::ValueTree& childWhichHasBeenRemoved, int /*indexFromWhichChildWasRemoved*/)
    {
        if (childWhichHasBeenRemoved.hasType(Project::IDs::TRACK) && projectState != nullptr)
            scheduleTrackSyncFromProject();
    }
    void MixerComponent::valueTreeChildOrderChanged(juce::ValueTree& parentTreeWhichHasChanged, int oldIndex, int newIndex) {}
    void MixerComponent::valueTreeParentChanged(juce::ValueTree& treeWhoseParentHasChanged) {}

    void MixerComponent::setAudioEngine(mmg::AudioEngine* engine)
    {
        audioEngine = engine;

        if (masterStrip && audioEngine != nullptr)
        {
            masterStrip->getVolumeSlider().setRange(0.0, 1.25, 0.01);
            masterStrip->getVolumeSlider().setDoubleClickReturnValue(true, 1.0);
            masterStrip->getVolumeSlider().setValue(audioEngine->getMasterGain(), juce::dontSendNotification);
            masterStrip->getVolumeSlider().onValueChange = [this]() {
                if (audioEngine != nullptr && masterStrip != nullptr)
                    audioEngine->setMasterGain((float)masterStrip->getVolumeSlider().getValue());
            };
            masterStrip->getMuteButton().setToggleState(audioEngine->isMasterMuted(), juce::dontSendNotification);
            masterStrip->getMuteButton().onClick = [this]() {
                if (audioEngine != nullptr && masterStrip != nullptr)
                    audioEngine->setMasterMuted(masterStrip->getMuteButton().getToggleState());
            };
        }
        
        if (audioEngine != nullptr)
            startTimerHz(30); // 30 Hz meter polling — matches industry standard
        else
            stopTimer();
    }

    void MixerComponent::timerCallback()
    {
        if (audioEngine == nullptr || !isShowing())
            return;
        
        // Check unified global solo state (MIDI tracks OR linear Audio Tracks)
        bool anySolo = audioEngine->getAudioTrackEngine().hasAnySoloedTrack();
        int numMidiTracks = audioEngine->getNumTracks();
        
        if (!anySolo)
        {
            for (int i = 0; i < numMidiTracks; ++i)
            {
                if (auto* track = audioEngine->getTrack(i))
                {
                    if (track->isSoloed())
                    {
                        anySolo = true;
                        break;
                    }
                }
            }
        }
        
        // Update per-track meters (route Audio Tracks to AudioTrackEngine, MIDI tracks to AudioEngine::Track)
        for (int i = 0; i < strips.size(); ++i)
        {
            if (projectState != nullptr && projectState->isTrackAudio(i))
            {
                const int audioTrackId = projectState->getAudioTrackId(i);
                float level = 0.0f;
                if (audioTrackId > 0)
                {
                    const auto meters = audioEngine->getAudioTrackEngine().getTrackMeters(audioTrackId);
                    mmg::AudioTrackConfig cfg;
                    const bool hasCfg = audioEngine->getAudioTrackEngine().getTrackConfig(audioTrackId, cfg);
                    const bool showLiveInput = hasCfg && (cfg.armed || cfg.monitorMode != mmg::AudioMonitorMode::Off);
                    const float rms = showLiveInput ? juce::jmax(meters.outputRms, meters.inputRms) : meters.outputRms;
                    const float peak = showLiveInput ? juce::jmax(meters.outputPeak, meters.inputPeak) : meters.outputPeak;
                    level = juce::jmax(rms, peak * 0.85f);
                }
                strips[i]->updateLevel(level);
                continue;
            }

            int midiCh = i;
            if (projectState != nullptr)
            {
                auto trackNode = projectState->findTrackNode(i);
                if (trackNode.isValid() && trackNode.hasProperty(Project::IDs::midiChannel))
                    midiCh = (int)trackNode.getProperty(Project::IDs::midiChannel);
            }

            if (auto* track = audioEngine->getTrack(midiCh))
            {
                float level = 0.0f;
                if (anySolo && !track->isSoloed())
                    level = 0.0f; // Muted by solo — show 0
                else
                    level = track->getRmsLevel();
                strips[i]->updateLevel(level);
            }
            else
            {
                strips[i]->updateLevel(0.0f);
            }
        }
        
        // Update master strip
        if (masterStrip)
            masterStrip->updateLevel(audioEngine->getMasterRmsLevel());
    }
}

