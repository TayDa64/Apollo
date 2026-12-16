#include "MixerComponent.h"
#include "../Theme/ColourScheme.h"
#include "../../Audio/AudioEngine.h"
#include <algorithm>
#include <vector>

namespace UI
{
    namespace
    {
        constexpr int kNoticeBarHeight = 26;
        constexpr int kTrackStripWidth = 90;
        constexpr int kReturnStripWidth = 74;
        constexpr int kMasterStripWidth = 108;
        constexpr int kSectionSeparatorWidth = 4;

        bool isMessageThreadAvailable() noexcept
        {
            auto* mm = juce::MessageManager::getInstanceWithoutCreating();
            return mm != nullptr && mm->isThisTheMessageThread();
        }
    }

    MixerComponent::MixerComponent()
    {
        scopeNoticeLabel.setFont(juce::Font(juce::FontOptions(11.5f)));
        scopeNoticeLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
        scopeNoticeLabel.setJustificationType(juce::Justification::centredLeft);
        scopeNoticeLabel.setMinimumHorizontalScale(0.75f);
        addAndMakeVisible(scopeNoticeLabel);

        masterWavModeButton.setClickingTogglesState(false);
        masterWavModeButton.setWantsKeyboardFocus(false);
        masterWavModeButton.setColour(juce::TextButton::buttonColourId, AppColours::surfaceAlt);
        masterWavModeButton.setColour(juce::TextButton::buttonOnColourId, AppColours::accent);
        masterWavModeButton.setColour(juce::TextButton::textColourOffId, AppColours::mpcAmber);
        masterWavModeButton.setColour(juce::TextButton::textColourOnId, juce::Colours::black);
        masterWavModeButton.onClick = [this]()
        {
            if (audioEngine != nullptr
                && (!audioEngine->hasAudioFileLoaded() || !audioEngine->hasMidiLoaded()))
            {
                return;
            }

            const bool nextPreferLiveMix = (audioEngine != nullptr)
                ? audioEngine->isUsingAudioFilePlayback()
                : masterWavPlaybackMode;

            if (onPlaybackModeToggled)
            {
                onPlaybackModeToggled(nextPreferLiveMix);
                return;
            }

            if (audioEngine != nullptr)
                audioEngine->setPreferLiveTracksMix(nextPreferLiveMix);
            setMasterWavPlaybackMode(!nextPreferLiveMix);
        };
        addAndMakeVisible(masterWavModeButton);

        addAndMakeVisible(viewport);
        viewport.setViewedComponent(&container, false);
        viewport.setScrollBarsShown(true, true);

        // Pinned right-hand Aux Return A (Reverb), Aux Return B (Delay), and Master bus strips
        returnAStrip = std::make_unique<ChannelStrip>("RET A: REV", ChannelStrip::StripRole::AuxReturn);
        returnAStrip->setAccentColour(AppColours::mpcAccent);
        addAndMakeVisible(*returnAStrip);

        returnBStrip = std::make_unique<ChannelStrip>("RET B: DLY", ChannelStrip::StripRole::AuxReturn);
        returnBStrip->setAccentColour(AppColours::mpcAmber);
        addAndMakeVisible(*returnBStrip);

        masterStrip = std::make_unique<MasterChannelStrip>();
        addAndMakeVisible(*masterStrip);

        bindReturnAndMasterCallbacks();
        setMasterWavPlaybackMode(false, true);
    }

    MixerComponent::~MixerComponent()
    {
        stopTimer();

        if (projectState != nullptr)
            projectState->removeStateListener(this);
    }

    void MixerComponent::paint(juce::Graphics& g)
    {
        g.fillAll(AppColours::background);

        // Top notice bar
        g.setColour(AppColours::surface);
        g.fillRect(0, 0, getWidth(), kNoticeBarHeight);
        g.setColour(AppColours::border);
        g.drawHorizontalLine(kNoticeBarHeight, 0.0f, (float)getWidth());

        // Vertical section separators before Returns and before Master
        if (returnAStrip != nullptr && !returnAStrip->getBounds().isEmpty())
        {
            g.setColour(AppColours::border.brighter(0.20f));
            g.drawVerticalLine(returnAStrip->getX() - 2, (float)kNoticeBarHeight, (float)getHeight());
        }
        if (masterStrip != nullptr && !masterStrip->getBounds().isEmpty())
        {
            g.setColour(AppColours::border.brighter(0.30f));
            g.drawVerticalLine(masterStrip->getX() - 2, (float)kNoticeBarHeight, (float)getHeight());
        }
    }

    void MixerComponent::resized()
    {
        auto area = getLocalBounds();

        auto noticeArea = area.removeFromTop(kNoticeBarHeight).reduced(8, 3);
        const int pillW = juce::jmin(126, juce::jmax(92, noticeArea.getWidth() / 4));
        masterWavModeButton.setBounds(noticeArea.removeFromRight(pillW));
        noticeArea.removeFromRight(8);
        scopeNoticeLabel.setBounds(noticeArea);
        area.removeFromTop(4);

        // Pinned right-hand console section: [RET A: REV] [RET B: DLY] | [MASTER]
        if (masterStrip != nullptr)
        {
            auto masterArea = area.removeFromRight(kMasterStripWidth);
            masterStrip->setBounds(masterArea);
            area.removeFromRight(kSectionSeparatorWidth);
        }

        if (returnBStrip != nullptr)
        {
            auto retBArea = area.removeFromRight(kReturnStripWidth);
            returnBStrip->setBounds(retBArea);
        }

        if (returnAStrip != nullptr)
        {
            auto retAArea = area.removeFromRight(kReturnStripWidth);
            returnAStrip->setBounds(retAArea);
            area.removeFromRight(kSectionSeparatorWidth);
        }

        // Scrollable track channel strip viewport occupies remaining left area
        viewport.setBounds(area);

        const int totalWidth = juce::jmax(0, strips.size() * kTrackStripWidth);
        const bool needsHScroll = totalWidth > viewport.getWidth();
        const int scrollReserve = needsHScroll ? 12 : 0;
        const int containerHeight = juce::jmax(250, viewport.getHeight() - scrollReserve);

        container.setBounds(0, 0, totalWidth, containerHeight);

        for (int i = 0; i < strips.size(); ++i)
            strips[i]->setBounds(i * kTrackStripWidth, 0, kTrackStripWidth, containerHeight);
    }

    void MixerComponent::bindReturnAndMasterCallbacks()
    {
        if (returnAStrip != nullptr)
        {
            returnAStrip->onVolumeLinearChanged = [this](float linearGain)
            {
                if (projectState != nullptr)
                    projectState->setAuxReturnLevel(0, linearGain);
                if (audioEngine != nullptr)
                    audioEngine->setAuxReturnLevel(0, linearGain);
            };
            returnAStrip->getMuteButton().onClick = [this]()
            {
                const bool muted = returnAStrip->getMuteButton().getToggleState();
                if (projectState != nullptr)
                    projectState->setAuxReturnMuted(0, muted);
                if (audioEngine != nullptr)
                    audioEngine->setAuxReturnMuted(0, muted);
            };
        }

        if (returnBStrip != nullptr)
        {
            returnBStrip->onVolumeLinearChanged = [this](float linearGain)
            {
                if (projectState != nullptr)
                    projectState->setAuxReturnLevel(1, linearGain);
                if (audioEngine != nullptr)
                    audioEngine->setAuxReturnLevel(1, linearGain);
            };
            returnBStrip->getMuteButton().onClick = [this]()
            {
                const bool muted = returnBStrip->getMuteButton().getToggleState();
                if (projectState != nullptr)
                    projectState->setAuxReturnMuted(1, muted);
                if (audioEngine != nullptr)
                    audioEngine->setAuxReturnMuted(1, muted);
            };
        }

        if (masterStrip != nullptr)
        {
            masterStrip->onMasterVolumeLinearChanged = [this](float linearGain)
            {
                if (projectState != nullptr)
                    projectState->setMasterVolume(linearGain);
                if (audioEngine != nullptr)
                    audioEngine->setMasterVolume(linearGain);
            };
            masterStrip->onMasterMuteChanged = [this](bool muted)
            {
                if (projectState != nullptr)
                    projectState->setMasterMuted(muted);
                if (audioEngine != nullptr)
                    audioEngine->setMasterMuted(muted);
            };
        }
    }

    void MixerComponent::bindStripCallbacks(int index, ChannelStrip* strip)
    {
        if (strip == nullptr)
            return;

        strip->onSelectionChange = [this, index]()
        {
            selectTrack(index);
        };

        strip->onFxClicked = [this, index]()
        {
            selectTrack(index);
            if (onTrackFxRequested)
                onTrackFxRequested(index);
        };

        strip->onVolumeLinearChanged = [this, index](float linearGain)
        {
            if (projectState != nullptr)
                projectState->setTrackVolume(index, linearGain);
            pushTrackIndexToAudioEngine(index);
        };

        strip->onSendChanged = [this, index](int busIndex, float level)
        {
            if (projectState != nullptr)
                projectState->setTrackAuxSend(index, busIndex, level);
            pushTrackIndexToAudioEngine(index);
        };

        strip->getPanSlider().onValueChange = [this, index, strip]()
        {
            if (projectState != nullptr)
                projectState->setTrackPan(index, (float)strip->getPanSlider().getValue());
            pushTrackIndexToAudioEngine(index);
        };

        strip->getWidthSlider().onValueChange = [this, index, strip]()
        {
            if (projectState != nullptr)
                projectState->setTrackStereoWidth(index, (float)strip->getWidthSlider().getValue());
        };

        strip->getMuteButton().onClick = [this, index, strip]()
        {
            if (projectState != nullptr)
                projectState->setTrackMute(index, strip->getMuteButton().getToggleState());
            pushTrackIndexToAudioEngine(index);
        };

        strip->getSoloButton().onClick = [this, index, strip]()
        {
            if (projectState != nullptr)
                projectState->setTrackSolo(index, strip->getSoloButton().getToggleState());
            pushTrackIndexToAudioEngine(index);
        };
    }

    void MixerComponent::setTracks(const juce::StringArray& trackNames)
    {
        strips.clear();

        for (int i = 0; i < trackNames.size(); ++i)
        {
            auto* strip = new ChannelStrip(trackNames[i], ChannelStrip::StripRole::Track);
            container.addAndMakeVisible(strip);
            strips.add(strip);

            bindStripCallbacks(i, strip);

            if (projectState != nullptr)
                updateStripFromState(i);
            else
                strip->setMasterWavBypassed(masterWavPlaybackMode && !strip->isAudioTrack());
        }

        if (selectedTrackIndex >= strips.size())
            selectedTrackIndex = 0;
        if (strips.size() > 0)
            selectTrack(selectedTrackIndex);

        updateReturnsAndMasterFromState();
        resized();
    }

    void MixerComponent::syncTracksFromProjectNow()
    {
        if (projectState == nullptr)
            return;

        std::vector<juce::ValueTree> tracks;
        auto mixerNode = projectState->getMixerNode();
        for (const auto& child : mixerNode)
            if (child.hasType(Project::IDs::TRACK))
                tracks.push_back(child);

        std::stable_sort(tracks.begin(), tracks.end(), [](const juce::ValueTree& a, const juce::ValueTree& b)
        {
            return (int)a.getProperty(Project::IDs::index, 0) < (int)b.getProperty(Project::IDs::index, 0);
        });

        juce::StringArray names;
        for (const auto& t : tracks)
            names.add(t.getProperty(Project::IDs::name).toString());

        setTracks(names);
        syncAuxAndMasterToAudioEngine();
        syncAllTrackSendsToAudioEngine();
    }

    void MixerComponent::setMasterWavPlaybackMode(bool isMasterWav)
    {
        const bool canToggle = (audioEngine == nullptr)
            ? true
            : (audioEngine->hasAudioFileLoaded() && audioEngine->hasMidiLoaded());
        setMasterWavPlaybackMode(isMasterWav, canToggle);
    }

    void MixerComponent::setMasterWavPlaybackMode(bool isMasterWav, bool canToggle)
    {
        masterWavPlaybackMode = isMasterWav;

        masterWavModeButton.setEnabled(canToggle);
        masterWavModeButton.setToggleState(!isMasterWav, juce::dontSendNotification);
        masterWavModeButton.setButtonText(isMasterWav ? "Master WAV (Ref)" : "Live Mix");
        masterWavModeButton.setTooltip(isMasterWav
            ? "Master WAV reference active - MIDI track faders & Aux sends are bypassed. Click to switch to Live Mix or move any MIDI fader/send."
            : "Live Mix active - real-time per-track faders, stereo meters, Aux Sends & Master. Click to A/B Master WAV reference.");

        if (isMasterWav)
        {
            scopeNoticeLabel.setText(
                "Master WAV reference active - move any MIDI fader/send or click Live Mix for per-track mixing",
                juce::dontSendNotification);
            scopeNoticeLabel.setColour(juce::Label::textColourId, AppColours::mpcAmber);
            scopeNoticeLabel.setTooltip(
                "Master WAV reference is playing. Audio Tracks, Aux Returns & Master stay live; move any MIDI fader/send or click Live Mix for per-track mixing.");
        }
        else
        {
            scopeNoticeLabel.setText(
                "Live Mix active - real-time per-track faders, stereo meters, Aux Sends & Master",
                juce::dontSendNotification);
            scopeNoticeLabel.setColour(juce::Label::textColourId, AppColours::textSecondary);
            scopeNoticeLabel.setTooltip(
                "All track faders (-inf..+12 dB), Aux Send A/B Reverb & Delay buses, Audio Track FX inserts, and Master bus run live and print to Export Mix WAV.");
        }

        for (auto* strip : strips)
            if (strip != nullptr)
                strip->setMasterWavBypassed(masterWavPlaybackMode && !strip->isAudioTrack());

        repaint();
    }

    void MixerComponent::selectTrack(int index)
    {
        if (index < 0 || index >= strips.size())
            return;

        selectedTrackIndex = index;

        for (int i = 0; i < strips.size(); ++i)
            strips[i]->setSelected(i == selectedTrackIndex);

        if (onTrackSelected)
            onTrackSelected(selectedTrackIndex);
    }

    void MixerComponent::bindToProject(Project::ProjectState& state)
    {
        if (projectState != nullptr)
            projectState->removeStateListener(this);

        projectState = &state;
        projectState->addStateListener(this);

        syncTracksFromProjectNow();
    }

    void MixerComponent::updateStripFromState(int index)
    {
        if (projectState == nullptr || index < 0 || index >= strips.size())
            return;

        auto trackNode = projectState->findTrackNode(index);
        if (!trackNode.isValid())
            return;

        auto* strip = strips[index];

        // Volume (logarithmic dB taper via MixerFaderLaw, preserving linear gain losslessly)
        const float linearVol = (float)trackNode.getProperty(Project::IDs::volume, 0.8f);
        strip->setVolumeLinear(linearVol, juce::dontSendNotification);

        // Pan & Width
        {
            juce::ScopedValueSetter<std::function<void()>> panGuard(strip->getPanSlider().onValueChange, nullptr);
            strip->getPanSlider().setValue((double)trackNode.getProperty(Project::IDs::pan, 0.0f), juce::dontSendNotification);
        }
        {
            juce::ScopedValueSetter<std::function<void()>> widthGuard(strip->getWidthSlider().onValueChange, nullptr);
            strip->getWidthSlider().setValue((double)trackNode.getProperty(Project::IDs::stereoWidth, 1.0f), juce::dontSendNotification);
        }

        // Aux Sends A (REV) & B (DLY)
        strip->setSendLevel(0, (float)trackNode.getProperty(Project::IDs::sendA, 0.0f), juce::dontSendNotification);
        strip->setSendLevel(1, (float)trackNode.getProperty(Project::IDs::sendB, 0.0f), juce::dontSendNotification);

        // Mute & Solo
        {
            juce::ScopedValueSetter<std::function<void()>> muteGuard(strip->getMuteButton().onClick, nullptr);
            strip->getMuteButton().setToggleState((bool)trackNode.getProperty(Project::IDs::mute, false), juce::dontSendNotification);
        }
        {
            juce::ScopedValueSetter<std::function<void()>> soloGuard(strip->getSoloButton().onClick, nullptr);
            strip->getSoloButton().setToggleState((bool)trackNode.getProperty(Project::IDs::solo, false), juce::dontSendNotification);
        }

        strip->setName(trackNode.getProperty(Project::IDs::name).toString());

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

        strip->setMasterWavBypassed(masterWavPlaybackMode && !isAudio);
    }

    void MixerComponent::updateReturnsAndMasterFromState()
    {
        if (projectState != nullptr)
        {
            if (returnAStrip != nullptr)
            {
                returnAStrip->setVolumeLinear(projectState->getAuxReturnLevel(0), juce::dontSendNotification);
                juce::ScopedValueSetter<std::function<void()>> guard(returnAStrip->getMuteButton().onClick, nullptr);
                returnAStrip->getMuteButton().setToggleState(projectState->isAuxReturnMuted(0), juce::dontSendNotification);
            }
            if (returnBStrip != nullptr)
            {
                returnBStrip->setVolumeLinear(projectState->getAuxReturnLevel(1), juce::dontSendNotification);
                juce::ScopedValueSetter<std::function<void()>> guard(returnBStrip->getMuteButton().onClick, nullptr);
                returnBStrip->getMuteButton().setToggleState(projectState->isAuxReturnMuted(1), juce::dontSendNotification);
            }
            if (masterStrip != nullptr)
            {
                masterStrip->setMasterVolumeLinear(projectState->getMasterVolume(), juce::dontSendNotification);
                masterStrip->setMasterMuted(projectState->isMasterMuted(), juce::dontSendNotification);
            }
            return;
        }

        if (audioEngine != nullptr)
        {
            if (returnAStrip != nullptr)
            {
                returnAStrip->setVolumeLinear(audioEngine->getAuxReturnLevel(0), juce::dontSendNotification);
                juce::ScopedValueSetter<std::function<void()>> guard(returnAStrip->getMuteButton().onClick, nullptr);
                returnAStrip->getMuteButton().setToggleState(audioEngine->isAuxReturnMuted(0), juce::dontSendNotification);
            }
            if (returnBStrip != nullptr)
            {
                returnBStrip->setVolumeLinear(audioEngine->getAuxReturnLevel(1), juce::dontSendNotification);
                juce::ScopedValueSetter<std::function<void()>> guard(returnBStrip->getMuteButton().onClick, nullptr);
                returnBStrip->getMuteButton().setToggleState(audioEngine->isAuxReturnMuted(1), juce::dontSendNotification);
            }
            if (masterStrip != nullptr)
            {
                masterStrip->setMasterVolumeLinear(audioEngine->getMasterVolume(), juce::dontSendNotification);
                masterStrip->setMasterMuted(audioEngine->isMasterMuted(), juce::dontSendNotification);
            }
        }
    }

    void MixerComponent::pushTrackNodeToAudioEngine(const juce::ValueTree& trackNode)
    {
        if (audioEngine == nullptr || !trackNode.isValid())
            return;

        const float vol = (float)trackNode.getProperty(Project::IDs::volume, 0.8f);
        const float pan = (float)trackNode.getProperty(Project::IDs::pan, 0.0f);
        const bool mute = (bool)trackNode.getProperty(Project::IDs::mute, false);
        const bool solo = (bool)trackNode.getProperty(Project::IDs::solo, false);
        const float sendA = (float)trackNode.getProperty(Project::IDs::sendA, 0.0f);
        const float sendB = (float)trackNode.getProperty(Project::IDs::sendB, 0.0f);

        if (Project::ProjectState::isAudioTrack(trackNode))
        {
            const int audioTrackId = (int)trackNode.getProperty(Project::IDs::audioTrackId, -1);
            if (audioTrackId > 0)
            {
                auto& ate = audioEngine->getAudioTrackEngine();
                ate.setTrackVolume(audioTrackId, vol);
                ate.setTrackPan(audioTrackId, pan);
                ate.setTrackMute(audioTrackId, mute);
                ate.setTrackSolo(audioTrackId, solo);
                ate.setTrackAuxSend(audioTrackId, 0, sendA);
                ate.setTrackAuxSend(audioTrackId, 1, sendB);
            }
            return;
        }

        const int trackIdx = (int)trackNode.getProperty(Project::IDs::index, 0);
        const int midiCh = trackNode.hasProperty(Project::IDs::midiChannel)
            ? (int)trackNode.getProperty(Project::IDs::midiChannel)
            : trackIdx;

        if (auto* track = audioEngine->getTrack(midiCh))
        {
            track->setVolume(vol);
            track->setPan(pan);
            track->setMute(mute);
            track->setSolo(solo);
            track->setAuxSendLevel(0, sendA);
            track->setAuxSendLevel(1, sendB);
        }
    }

    void MixerComponent::pushTrackIndexToAudioEngine(int index)
    {
        if (projectState == nullptr || audioEngine == nullptr)
            return;
        auto trackNode = projectState->findTrackNode(index);
        if (trackNode.isValid())
            pushTrackNodeToAudioEngine(trackNode);
    }

    void MixerComponent::syncAuxAndMasterToAudioEngine()
    {
        if (projectState == nullptr || audioEngine == nullptr)
            return;

        audioEngine->setAuxReturnLevel(0, projectState->getAuxReturnLevel(0));
        audioEngine->setAuxReturnMuted(0, projectState->isAuxReturnMuted(0));
        audioEngine->setAuxReturnLevel(1, projectState->getAuxReturnLevel(1));
        audioEngine->setAuxReturnMuted(1, projectState->isAuxReturnMuted(1));
        audioEngine->setMasterVolume(projectState->getMasterVolume());
        audioEngine->setMasterMuted(projectState->isMasterMuted());
    }

    void MixerComponent::syncAllTrackSendsToAudioEngine()
    {
        if (projectState == nullptr || audioEngine == nullptr)
            return;

        auto mixerNode = projectState->getMixerNode();
        for (const auto& child : mixerNode)
        {
            if (!child.hasType(Project::IDs::TRACK))
                continue;

            const float sendA = (float)child.getProperty(Project::IDs::sendA, 0.0f);
            const float sendB = (float)child.getProperty(Project::IDs::sendB, 0.0f);

            if (Project::ProjectState::isAudioTrack(child))
            {
                const int audioTrackId = (int)child.getProperty(Project::IDs::audioTrackId, -1);
                if (audioTrackId > 0)
                {
                    audioEngine->getAudioTrackEngine().setTrackAuxSend(audioTrackId, 0, sendA);
                    audioEngine->getAudioTrackEngine().setTrackAuxSend(audioTrackId, 1, sendB);
                }
            }
            else
            {
                const int trackIdx = (int)child.getProperty(Project::IDs::index, 0);
                const int midiCh = child.hasProperty(Project::IDs::midiChannel)
                    ? (int)child.getProperty(Project::IDs::midiChannel)
                    : trackIdx;
                audioEngine->setTrackAuxSend(midiCh, 0, sendA);
                audioEngine->setTrackAuxSend(midiCh, 1, sendB);
            }
        }
    }

    void MixerComponent::scheduleTrackSyncFromProject()
    {
        if (projectState == nullptr || pendingTrackSync)
            return;

        pendingTrackSync = true;
        juce::Component::SafePointer<MixerComponent> safeThis(this);
        juce::MessageManager::callAsync([safeThis]()
        {
            if (safeThis == nullptr)
                return;
            safeThis->pendingTrackSync = false;
            safeThis->syncTracksFromProjectNow();
        });
    }

    // ProjectState::Listener overrides
    void MixerComponent::valueTreePropertyChanged(juce::ValueTree& treeWhosePropertyHasChanged, const juce::Identifier& property)
    {
        if (treeWhosePropertyHasChanged.hasType(Project::IDs::MIXER))
        {
            if (property == Project::IDs::mixerRevision)
            {
                syncAuxAndMasterToAudioEngine();
                syncAllTrackSendsToAudioEngine();
                if (isMessageThreadAvailable())
                    updateReturnsAndMasterFromState();
                scheduleTrackSyncFromProject();
                return;
            }

            if (property == Project::IDs::returnALevel
                || property == Project::IDs::returnAMuted
                || property == Project::IDs::returnBLevel
                || property == Project::IDs::returnBMuted
                || property == Project::IDs::masterVolume
                || property == Project::IDs::masterMuted)
            {
                syncAuxAndMasterToAudioEngine();
                if (isMessageThreadAvailable())
                {
                    updateReturnsAndMasterFromState();
                }
                else
                {
                    juce::Component::SafePointer<MixerComponent> safeThis(this);
                    juce::MessageManager::callAsync([safeThis]()
                    {
                        if (safeThis != nullptr)
                            safeThis->updateReturnsAndMasterFromState();
                    });
                }
            }
            return;
        }

        if (treeWhosePropertyHasChanged.hasType(Project::IDs::TRACK))
        {
            if (property == Project::IDs::volume
                || property == Project::IDs::pan
                || property == Project::IDs::mute
                || property == Project::IDs::solo
                || property == Project::IDs::sendA
                || property == Project::IDs::sendB)
            {
                pushTrackNodeToAudioEngine(treeWhosePropertyHasChanged);
            }

            const int index = (int)treeWhosePropertyHasChanged.getProperty(Project::IDs::index, -1);
            if (isMessageThreadAvailable())
            {
                updateStripFromState(index);
            }
            else
            {
                juce::Component::SafePointer<MixerComponent> safeThis(this);
                juce::MessageManager::callAsync([safeThis, index]()
                {
                    if (safeThis != nullptr)
                        safeThis->updateStripFromState(index);
                });
            }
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

    void MixerComponent::valueTreeChildOrderChanged(juce::ValueTree& /*parentTreeWhichHasChanged*/, int /*oldIndex*/, int /*newIndex*/) {}
    void MixerComponent::valueTreeParentChanged(juce::ValueTree& /*treeWhoseParentHasChanged*/) {}

    void MixerComponent::setAudioEngine(mmg::AudioEngine* engine)
    {
        audioEngine = engine;

        if (audioEngine != nullptr)
        {
            if (projectState != nullptr)
            {
                syncAuxAndMasterToAudioEngine();
                syncAllTrackSendsToAudioEngine();
            }
            updateReturnsAndMasterFromState();
            setMasterWavPlaybackMode(audioEngine->isUsingAudioFilePlayback());
            startTimerHz(30); // 30 Hz stereo meter polling
        }
        else
        {
            stopTimer();
        }
    }

    void MixerComponent::timerCallback()
    {
        if (audioEngine == nullptr || !isShowing())
            return;

        pollMeters(1.0f / 30.0f);
    }

    void MixerComponent::triggerMeterPollForTest(float dtSeconds)
    {
        if (audioEngine == nullptr)
            return;

        pollMeters(dtSeconds);
    }

    void MixerComponent::pollMeters(float dtSeconds)
    {
        if (audioEngine == nullptr)
            return;

        const bool usingAudioFile = audioEngine->isUsingAudioFilePlayback();
        const bool canToggle = audioEngine->hasAudioFileLoaded() && audioEngine->hasMidiLoaded();
        if (usingAudioFile != masterWavPlaybackMode || masterWavModeButton.isEnabled() != canToggle)
            setMasterWavPlaybackMode(usingAudioFile, canToggle);

        // Check unified global solo state (MIDI/Sample tracks OR linear Audio Tracks)
        bool anySolo = audioEngine->getAudioTrackEngine().hasAnySoloedTrack();
        const int numMidiTracks = audioEngine->getNumTracks();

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

        // Update per-track stereo meters (Audio Tracks -> AudioTrackEngine, MIDI/Sample -> AudioEngine::Track)
        for (int i = 0; i < strips.size(); ++i)
        {
            if (projectState != nullptr && projectState->isTrackAudio(i))
            {
                const int audioTrackId = projectState->getAudioTrackId(i);
                mmg::StereoMeterLevels stereo;
                if (audioTrackId > 0)
                {
                    const auto meters = audioEngine->getAudioTrackEngine().getTrackMeters(audioTrackId);
                    mmg::AudioTrackConfig cfg;
                    const bool hasCfg = audioEngine->getAudioTrackEngine().getTrackConfig(audioTrackId, cfg);
                    const bool showLiveInput = hasCfg && (cfg.armed || cfg.monitorMode != mmg::AudioMonitorMode::Off);
                    stereo.rmsL  = showLiveInput ? juce::jmax(meters.outputRmsL,  meters.inputRmsL)  : meters.outputRmsL;
                    stereo.rmsR  = showLiveInput ? juce::jmax(meters.outputRmsR,  meters.inputRmsR)  : meters.outputRmsR;
                    stereo.peakL = showLiveInput ? juce::jmax(meters.outputPeakL, meters.inputPeakL) : meters.outputPeakL;
                    stereo.peakR = showLiveInput ? juce::jmax(meters.outputPeakR, meters.inputPeakR) : meters.outputPeakR;
                }
                strips[i]->updateStereoLevels(stereo);
                strips[i]->stepMeterBallistics(dtSeconds);
                continue;
            }

            int midiCh = i;
            if (projectState != nullptr)
            {
                auto trackNode = projectState->findTrackNode(i);
                if (trackNode.isValid() && trackNode.hasProperty(Project::IDs::midiChannel))
                    midiCh = (int)trackNode.getProperty(Project::IDs::midiChannel);
            }

            if (usingAudioFile)
            {
                strips[i]->updateStereoLevels(mmg::StereoMeterLevels {});
            }
            else if (auto* track = audioEngine->getTrack(midiCh))
            {
                const mmg::StereoMeterLevels stereo = (anySolo && !track->isSoloed())
                    ? mmg::StereoMeterLevels {}
                    : track->getStereoLevels();
                strips[i]->updateStereoLevels(stereo);
            }
            else
            {
                strips[i]->updateStereoLevels(mmg::StereoMeterLevels {});
            }
            strips[i]->stepMeterBallistics(dtSeconds);
        }

        // Update Aux Return A (Reverb) & Return B (Delay) stereo meters
        if (returnAStrip != nullptr)
        {
            returnAStrip->updateStereoLevels(audioEngine->getAuxReturnStereoLevels(0));
            returnAStrip->stepMeterBallistics(dtSeconds);
        }
        if (returnBStrip != nullptr)
        {
            returnBStrip->updateStereoLevels(audioEngine->getAuxReturnStereoLevels(1));
            returnBStrip->stepMeterBallistics(dtSeconds);
        }

        // Update Master bus stereo meter & peak readout
        if (masterStrip != nullptr)
        {
            masterStrip->updateStereoLevels(audioEngine->getMasterStereoLevels());
            masterStrip->stepMeterBallistics(dtSeconds);
        }
    }
}
