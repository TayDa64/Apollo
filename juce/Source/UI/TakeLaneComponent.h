/*
  ==============================================================================

    TakeLaneComponent.h

    UI component for displaying and managing take lanes in a compact
    Horizontal Comp Matrix (1 row per instrument, flex-equal take cards).
    Allows users to audition, rate (Like/Dislike), and comp different takes
    for each track in real time.

  ==============================================================================
*/

#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <map>
#include <vector>
#include "../Communication/Messages.h"
#include "Theme/LayoutConstants.h"

//==============================================================================
/**
    Extract a 1-based take index from any supported take ID format:
    "1", "01", "take_002", "take_2", "Take 3", "TAKE-003", etc.
    Returns 0 if no valid positive 1-based index can be parsed.
*/
int parseOneBasedTakeIndex(const juce::String& takeId);

//==============================================================================
/**
    User preference rating for a single take lane.
*/
enum class TakeRating
{
    None = 0,
    Liked = 1,
    Disliked = -1
};

//==============================================================================
/**
    Represents a single compact horizontal take card inside a track row.
    Shows Play/Stop audition toggle, active indicator dot, take label,
    optional compact variation pill (on wider cards), and mutually-exclusive
    Like/Dislike rating buttons. Clicking the card body selects it for comping.
*/
class TakeLaneItem : public juce::Component,
                     public juce::SettableTooltipClient
{
public:
    TakeLaneItem(const TakeLane& take, int displayNumber = 0);
    ~TakeLaneItem() override = default;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseEnter(const juce::MouseEvent& e) override;
    void mouseExit(const juce::MouseEvent& e) override;

    void setSelected(bool shouldBeSelected);
    bool isSelected() const { return selected; }

    void setPlaying(bool shouldBePlaying);
    bool isPlaying() const { return playing; }

    // Inline no-op shims retained strictly for backward compatibility
    // (track-level Mute/Solo lives on Arranger TrackHeaderComponent).
    void setMuted(bool) {}
    bool isMuted() const { return false; }

    void setSolo(bool) {}
    bool isSolo() const { return false; }

    void setRating(TakeRating newRating);
    TakeRating getRating() const { return rating; }

    // Compatibility shims for legacy Keep/Favorite callers
    void setKept(bool shouldBeKept)
    {
        if (shouldBeKept)
            setRating(TakeRating::Liked);
        else if (rating == TakeRating::Liked)
            setRating(TakeRating::None);
    }
    bool isKept() const { return rating == TakeRating::Liked; }

    void setFavorite(bool shouldBeFavorite)
    {
        if (shouldBeFavorite)
            setRating(TakeRating::Liked);
        else if (rating == TakeRating::Liked)
            setRating(TakeRating::None);
    }
    bool isFavorite() const { return rating == TakeRating::Liked; }

    int getDisplayNumber() const { return displayNumber; }
    juce::String getDisplayLabel() const { return displayLabel; }
    const TakeLane& getTakeLane() const { return takeLane; }

    std::function<void(const juce::String& takeId, const juce::String& midiPath)> onSelected;
    std::function<void(const juce::String& takeId, const juce::String& midiPath)> onPlayClicked;
    std::function<void()> onStopClicked;
    std::function<void(const juce::String& takeId, bool muted)> onMuteToggled;
    std::function<void(const juce::String& takeId, bool solo)> onSoloToggled;
    std::function<void(const juce::String& takeId, TakeRating rating)> onRatingChanged;

    // Compatibility callbacks (invoked alongside onRatingChanged when bound)
    std::function<void(const juce::String& takeId, bool kept)> onKeepToggled;
    std::function<void(const juce::String& takeId, bool favorite)> onFavoriteToggled;

private:
    TakeLane takeLane;
    int displayNumber = 0;
    juce::String displayLabel;
    juce::String variationLabel;
    juce::String compactVariationLabel;

    bool selected = false;
    bool hovered = false;
    bool playing = false;
    TakeRating rating = TakeRating::None;

    juce::TextButton playToggleButton { ">" };
    juce::TextButton likeButton { "+" };
    juce::TextButton dislikeButton { "-" };

    void handleRatingButtonClicked(TakeRating clickedRating);
    void updatePlayButtonVisuals();

    static juce::String formatTakeDisplayLabel(const TakeLane& take, int indexNumber);
    static juce::String formatVariationLabel(const juce::String& variationType);
    static juce::String formatCompactVariationLabel(const juce::String& variationType);
    static juce::String buildTakeTooltip(const TakeLane& take,
                                         const juce::String& takeLabel,
                                         const juce::String& variationText);

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TakeLaneItem)
};

//==============================================================================
/**
    Compact horizontal matrix row for a single instrument track.
    Left 152px column displays a role-colored accent bar and clean short track
    name (full raw name + active summary in tooltip). Right area lays out
    flex-equal side-by-side TakeLaneItem cards horizontally.
*/
class TrackTakeLaneContainer : public juce::Component,
                               public juce::SettableTooltipClient
{
public:
    static constexpr int rowHeight = 34;
    static constexpr int trackLabelWidth = 152;
    static constexpr int takeCardHeight = 28;
    static constexpr int takeCardGap = 6;

    TrackTakeLaneContainer(const juce::String& trackName);
    ~TrackTakeLaneContainer() override = default;

    void paint(juce::Graphics& g) override;
    void resized() override;

    void setTakes(const std::vector<TakeLane>& takes);
    void clearTakes();
    void clearPlayingState();

    void selectTake(const juce::String& takeId);
    juce::String getSelectedTakeId() const { return selectedTakeId; }

    void setTakeRating(const juce::String& takeId, TakeRating rating);
    std::vector<int> getTakeRatings() const;
    juce::String getTakeMidiPath(const juce::String& takeId) const;
    juce::String resolveTakeId(const juce::String& takeId) const;
    juce::String selectFavoriteOrFallback();
    juce::String selectFirstTake();

    int getNumTakes() const { return takeItems.size(); }
    int getPreferredHeight() const;

    const juce::String& getTrackName() const { return trackName; }

    static juce::String formatShortTrackName(const juce::String& rawTrackName);
    static juce::Colour getRoleAccentColour(const juce::String& rawTrackName);

    std::function<void(const juce::String& track, const juce::String& takeId, const juce::String& midiPath)> onTakeSelected;
    std::function<void(const juce::String& track, const juce::String& takeId, const juce::String& midiPath)> onPlayRequested;
    std::function<void(const juce::String& track)> onStopRequested;
    std::function<void(const juce::String& track, const juce::String& takeId, TakeRating rating)> onTakeRatingChanged;

private:
    juce::String trackName;
    juce::String roleLabel;
    juce::String detailLabel;
    juce::Colour roleAccentColour;
    juce::String selectedTakeId;
    juce::String playingTakeId;

    juce::OwnedArray<TakeLaneItem> takeItems;

    void handleTakeSelected(const juce::String& takeId, const juce::String& midiPath);
    void handlePlayRequested(const juce::String& takeId, const juce::String& midiPath);
    void handleStopRequested();
    void handleRatingChanged(const juce::String& takeId, TakeRating rating);
    void updateHeaderSummary();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TrackTakeLaneContainer)
};

//==============================================================================
/**
    Main take lane panel displaying all tracks in a compact Horizontal Comp Matrix.
    Supports live mix-and-match comping, Like/Dislike ratings, Pick Favorites,
    Reset, Save Comp export menu, tight preferred panel height, and close trigger.
*/
class TakeLanePanel : public juce::Component
{
public:
    //==============================================================================
    class Listener
    {
    public:
        virtual ~Listener() = default;

        /** Called when user selects a take for a track. */
        virtual void takeSelected(const juce::String& track, const juce::String& takeId, const juce::String& midiPath) = 0;

        /** Called when user requests playback of a specific take. */
        virtual void takePlayRequested(const juce::String& track, const juce::String& takeId, const juce::String& midiPath) = 0;

        /** Called when user requests stop of take playback. */
        virtual void takeStopRequested(const juce::String& track) { juce::ignoreUnused(track); }

        /** Called when user wants to render the selected takes. */
        virtual void renderTakesRequested() = 0;

        /** Called when user commits the current comp (clears revert buffer). */
        virtual void commitCompRequested() {}

        /** Called when user reverts/resets the comp back to Take 1 / original state. */
        virtual void revertCompRequested() {}

        /** Called when user rates a take (+1 = Liked, -1 = Disliked, 0 = None). */
        virtual void takeRatingChanged(const juce::String& track, const juce::String& takeId, int rating)
        {
            juce::ignoreUnused(track, takeId, rating);
        }

        /** Called when user clicks Pick Favorites (after selections are updated in panel). */
        virtual void pickFavoritesRequested() {}

        /** Called when user chooses Export Master WAV (Backend Rendered) from Save Comp menu. */
        virtual void saveCompMasterWavRequested() { renderTakesRequested(); }

        /** Called when user chooses Export Live Mix WAV from Save Comp menu. */
        virtual void saveCompLiveMixWavRequested() {}

        /** Called when user chooses Export Comped MIDI (.mid) from Save Comp menu. */
        virtual void saveCompMidiRequested() {}

        /** Called when user chooses Save Project (.mmg) from Save Comp menu. */
        virtual void saveCompProjectRequested() { commitCompRequested(); }

        /** Called when user clicks the header Close (X) button to hide Take Lanes. */
        virtual void closeTakeLanesRequested() {}
    };

    //==============================================================================
    TakeLanePanel();
    ~TakeLanePanel() override;

    void paint(juce::Graphics& g) override;
    void resized() override;

    //==============================================================================
    /**
        Populate the panel with available takes from generation result.

        @param takesJson JSON string with track->takes mapping:
               {"drums": [{take_id, seed, variation_type, midi_path}, ...], "bass": [...]}
    */
    void setAvailableTakes(const juce::String& takesJson);

    /** Clear all takes (e.g., when starting a new generation). */
    void clearAllTakes();

    /** Update selection for a track (e.g., from server confirmation). */
    void confirmTakeSelection(const juce::String& track, const juce::String& takeId);

    /** Select a take for a track (optionally notifying listeners). */
    void setSelectedTakeForTrack(const juce::String& track, const juce::String& takeId, bool notifyListeners = false);

    /** Sync a take rating (+1 = Liked, -1 = Disliked, 0 = None) without re-firing listeners. */
    void setTakeRatingForTrack(const juce::String& track, const juce::String& takeId, int rating);

    /** Return current track -> selected takeId mapping across all loaded tracks. */
    std::map<juce::String, juce::String> getSelectedTakesMap() const;

    /**
        Auto-select each track's Liked take (falling back to first non-Disliked take,
        then Take 1) visually in the panel and return the resulting track -> takeId map.
    */
    std::map<juce::String, juce::String> applyPickFavoritesSelection();

    /** Return rating per take (+1, 0, -1) in display order for a track. */
    std::vector<int> getTakeRatingsForTrack(const juce::String& track) const;

    /** Return MIDI path for a specific track/takeId pair (empty if not found). */
    juce::String getTakeMidiPath(const juce::String& track, const juce::String& takeId) const;

    /** Check if there are any takes available. */
    bool hasTakes() const { return !trackContainers.isEmpty(); }

    /** Get number of tracks with takes. */
    int getNumTracks() const { return trackContainers.size(); }

    /** Return tight preferred drawer height for the current number of track rows. */
    int getPreferredPanelHeight() const;

    /** Update the local workflow status shown inside the compact panel header. */
    void setStatusMessage(const juce::String& text, juce::Colour colour = juce::Colours::grey);

    //==============================================================================
    void addListener(Listener* listener);
    void removeListener(Listener* listener);

private:
    class StatusPill : public juce::Component,
                       public juce::SettableTooltipClient
    {
    public:
        void setStatus(const juce::String& newText, juce::Colour newColour);
        void paint(juce::Graphics& g) override;

    private:
        juce::String text;
        juce::Colour colour { 0xFFA6A6B2 };
    };

    juce::Label titleLabel;
    StatusPill statusPill;
    juce::TextButton pickFavoritesButton { "Pick Favorites" };
    juce::TextButton resetButton { "Reset" };
    juce::TextButton saveCompButton { "Save Comp..." };
    juce::TextButton closeButton { "X" };
    juce::Label emptyLabel;

    juce::OwnedArray<TrackTakeLaneContainer> trackContainers;
    juce::Viewport viewport;
    juce::Component containerHolder;

    juce::ListenerList<Listener> listeners;

    static constexpr int headerHeight = 32;
    static constexpr int trackRowSpacing = 3;
    static constexpr int contentPaddingH = 8;
    static constexpr int contentPaddingV = 6;

    TrackTakeLaneContainer* findTrackContainer(const juce::String& track) const;
    void handleTrackTakeSelected(const juce::String& track, const juce::String& takeId, const juce::String& midiPath);
    void handlePlayRequested(const juce::String& track, const juce::String& takeId, const juce::String& midiPath);
    void handleStopRequested(const juce::String& track);
    void handleTrackTakeRatingChanged(const juce::String& track, const juce::String& takeId, TakeRating rating);
    void handlePickFavoritesClicked();
    void handleResetClicked();
    void handleSaveCompClicked();
    void handleCloseClicked();
    void updateLayout();

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TakeLanePanel)
};
