#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <juce_graphics/juce_graphics.h>
#include <juce_data_structures/juce_data_structures.h>
#include <juce_events/juce_events.h>
#include "ChannelStrip.h"
#include "MasterChannelStrip.h"
#include "../../Project/ProjectState.h"

// Forward declaration
namespace mmg { class AudioEngine; }

namespace UI
{
    class MixerComponent : public juce::Component,
                           public juce::Timer,
                           public Project::ProjectState::Listener
    {
    public:
        MixerComponent();
        ~MixerComponent() override;

        void paint(juce::Graphics& g) override;
        void resized() override;

        /**
         * Rebuild the mixer UI based on track list.
         */
        void setTracks(const juce::StringArray& trackNames);

        /**
         * Synchronously rebuild track strips & return/master bindings from the bound ProjectState.
         */
        void syncTracksFromProjectNow();

        /**
         * Bind to project state for persistence and undo/redo.
         */
        void bindToProject(Project::ProjectState& state);

        /**
         * Set the AudioEngine reference for level metering and real-time Aux/Master sync.
         * Starts a 30 Hz timer to poll stereo track, Aux return, and Master RMS/peak levels.
         */
        void setAudioEngine(mmg::AudioEngine* engine);

        // Timer callback for 30 Hz stereo level metering
        void timerCallback() override;

        // ProjectState::Listener overrides
        void valueTreePropertyChanged(juce::ValueTree& treeWhosePropertyHasChanged, const juce::Identifier& property) override;
        void valueTreeChildAdded(juce::ValueTree& parentTree, juce::ValueTree& childWhichHasBeenAdded) override;
        void valueTreeChildRemoved(juce::ValueTree& parentTree, juce::ValueTree& childWhichHasBeenRemoved, int indexFromWhichChildWasRemoved) override;
        void valueTreeChildOrderChanged(juce::ValueTree& parentTreeWhichHasChanged, int oldIndex, int newIndex) override;
        void valueTreeParentChanged(juce::ValueTree& treeWhoseParentHasChanged) override;

        // Selection & callbacks
        int getSelectedTrackIndex() const noexcept { return selectedTrackIndex; }
        std::function<void(int)> onTrackSelected;
        std::function<void(int)> onTrackFxRequested;

        // Playback mode awareness (Master WAV reference vs Live Mix)
        void setMasterWavPlaybackMode(bool isMasterWav);
        void setMasterWavPlaybackMode(bool isMasterWav, bool canToggle);
        bool isMasterWavPlaybackMode() const noexcept { return masterWavPlaybackMode; }
        juce::TextButton& getMasterWavModeButton() noexcept { return masterWavModeButton; }
        const juce::TextButton& getMasterWavModeButton() const noexcept { return masterWavModeButton; }
        juce::String getHeaderNoticeText() const { return scopeNoticeLabel.getText(); }
        std::function<void(bool preferLiveMix)> onPlaybackModeToggled;

        // Accessors & headless test hooks (G20A-06)
        int getTrackStripCount() const noexcept { return strips.size(); }
        ChannelStrip* getTrackStrip(int index) noexcept
        {
            return (index >= 0 && index < strips.size()) ? strips[index] : nullptr;
        }
        const ChannelStrip* getTrackStrip(int index) const noexcept
        {
            return (index >= 0 && index < strips.size()) ? strips[index] : nullptr;
        }
        ChannelStrip* getReturnStrip(int busIndex) noexcept
        {
            if (busIndex == 0) return returnAStrip.get();
            if (busIndex == 1) return returnBStrip.get();
            return nullptr;
        }
        const ChannelStrip* getReturnStrip(int busIndex) const noexcept
        {
            if (busIndex == 0) return returnAStrip.get();
            if (busIndex == 1) return returnBStrip.get();
            return nullptr;
        }
        MasterChannelStrip* getMasterStrip() noexcept { return masterStrip.get(); }
        const MasterChannelStrip* getMasterStrip() const noexcept { return masterStrip.get(); }

        /** Run a single deterministic stereo meter poll (even when headless / not showing). */
        void triggerMeterPollForTest(float dtSeconds = 1.0f / 30.0f);

    private:
        juce::Label scopeNoticeLabel;
        juce::TextButton masterWavModeButton { "Live Mix" };
        bool masterWavPlaybackMode = false;
        juce::OwnedArray<ChannelStrip> strips;
        juce::Viewport viewport;
        juce::Component container;

        // Pinned right-hand console section (outside scrollable track viewport)
        std::unique_ptr<ChannelStrip> returnAStrip;
        std::unique_ptr<ChannelStrip> returnBStrip;
        std::unique_ptr<MasterChannelStrip> masterStrip;

        Project::ProjectState* projectState = nullptr;
        mmg::AudioEngine* audioEngine = nullptr;
        int selectedTrackIndex = 0;
        bool pendingTrackSync = false;

        void bindStripCallbacks(int index, ChannelStrip* strip);
        void bindReturnAndMasterCallbacks();
        void scheduleTrackSyncFromProject();
        void updateStripFromState(int index);
        void updateReturnsAndMasterFromState();
        void pushTrackNodeToAudioEngine(const juce::ValueTree& trackNode);
        void pushTrackIndexToAudioEngine(int index);
        void syncAuxAndMasterToAudioEngine();
        void syncAllTrackSendsToAudioEngine();
        void pollMeters(float dtSeconds);
        void selectTrack(int index);

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MixerComponent)
    };
}
