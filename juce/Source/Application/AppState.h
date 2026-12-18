/*
  ==============================================================================

    AppState.h
    
    Global application state management with listener pattern.

  ==============================================================================
*/

#pragma once

#include <juce_core/juce_core.h>
#include <juce_graphics/juce_graphics.h>
#include <juce_data_structures/juce_data_structures.h>
#include "../Project/ProjectState.h"
#include "SponsorFeedTypes.h"
#include "LicenseManager.h"
#include <map>

//==============================================================================
// Progress update structure
struct GenerationProgress
{
    juce::String stepName;
    float progress = 0.0f;
    juce::String message;
};

//==============================================================================
// Current generation state
struct GenerationState
{
    juce::String prompt;
    int bpm = 90;
    juce::String key;
    juce::String genre;
    juce::File midiFile;
    juce::File audioFile;
};

//==============================================================================
/**
    Application state manager with listener pattern for UI updates.
*/
class AppState : private juce::ValueTree::Listener
{
public:
    //==============================================================================
    AppState();
    ~AppState() override;
    
    //==============================================================================
    /** Listener interface for state change notifications */
    class Listener
    {
    public:
        virtual ~Listener() = default;
        virtual void onNewProjectCreated() {}
        virtual void onProjectLoaded(const juce::File& file) { juce::ignoreUnused(file); }
        virtual void onGenerationStarted() {}
        virtual void onGenerationFinished() {}
        virtual void onProgressChanged(const GenerationProgress& progress) { juce::ignoreUnused(progress); }
        virtual void onGenerationProgress(const GenerationProgress& progress) { juce::ignoreUnused(progress); }
        virtual void onGenerationCompleted(const juce::File& outputFile) { juce::ignoreUnused(outputFile); }
        virtual void onGenerationError(const juce::String& error) { juce::ignoreUnused(error); }
        virtual void onConnectionStatusChanged(bool connected) { juce::ignoreUnused(connected); }
        virtual void onSessionContextChanged() {}
        virtual void onTransportBpmChanged(int newBpm) { juce::ignoreUnused(newBpm); }
    };
    
    void addListener(Listener* listener);
    void removeListener(Listener* listener);
    
    //==============================================================================
    // Notify listeners
    void notifyGenerationStarted() { listeners.call(&Listener::onGenerationStarted); }
    void notifyGenerationProgress(const GenerationProgress& p) { listeners.call(&Listener::onGenerationProgress, p); }
    void notifyGenerationCompleted(const juce::File& f);
    void notifyGenerationError(const juce::String& e) { listeners.call(&Listener::onGenerationError, e); }
    void notifyConnectionStatusChanged(bool c, Listener* excludeListener = nullptr)
    {
        serverConnected = c;
        if (excludeListener != nullptr)
            listeners.callExcluding(excludeListener, &Listener::onConnectionStatusChanged, c);
        else
            listeners.call(&Listener::onConnectionStatusChanged, c);
    }
    void notifySessionContextChanged() { listeners.call(&Listener::onSessionContextChanged); }
    void notifyTransportBpmChanged(int newBpm) { listeners.call(&Listener::onTransportBpmChanged, newBpm); }
    bool isServerConnected() const { return serverConnected; }
    
    //==============================================================================
    // Settings persistence
    void loadSettings();
    void saveSettings();
    
    //==============================================================================
    // Window bounds
    juce::Rectangle<int> getWindowBounds() const;
    void setWindowBounds(const juce::Rectangle<int>& bounds);
    
    //==============================================================================
    // Project management
    void newProject();
    bool loadProject(const juce::File& file);
    bool saveProject();
    bool saveProjectAs(const juce::File& file);
    
    bool hasUnsavedChanges() const { return unsavedChanges || projectState.hasUnsavedChanges(); }
    void markClean() { unsavedChanges = false; projectState.markClean(); }
    juce::File getCurrentProjectFile() const { return currentProjectFile; }
    juce::File getDefaultSaveDirectory() const;
    
    //==============================================================================
    // Recent files
    juce::StringArray getRecentFiles() const;
    void addRecentFile(const juce::File& file);
    void clearRecentFiles();
    
    //==============================================================================
    // Generation parameters
    juce::String getPrompt() const;
    void setPrompt(const juce::String& p);
    
    int getBPM() const;
    void setBPM(int b);
    
    juce::String getKey() const;
    void setKey(const juce::String& k);

    juce::String getGenre() const;
    void setGenre(const juce::String& g);
    void applyGenerationParameters(int bpm, const juce::String& genre);
    void syncGenerationFromProjectState();

    // Reference / generated BPM tracking for live tempo-change safeguard highlight
    int getReferenceBPM() const { return referenceBpm; }
    void setReferenceBPM(int bpm);
    void setBPMAndReference(int bpm);
    void clearReferenceBPM();
    bool hasGeneratedOrLoadedContent() const;
    bool isBpmDivergedFromReference() const;
    
    int getDurationBars() const;
    void setDurationBars(int bars);

    int getNumTakes() const;
    void setNumTakes(int takes);
    
    bool isGenerating() const;
    void setGenerating(bool g);
    
    juce::File getOutputFile() const;
    void setOutputFile(const juce::File& f);
    juce::File getGeneratedMidiFile() const;
    juce::File getGeneratedAudioFile() const;
    void setGeneratedFiles(const juce::File& midiFile, const juce::File& audioFile);
    void setGeneratedMidiFile(const juce::File& midiFile);
    
    //==============================================================================
    // Progress management
    void setProgress(const GenerationProgress& progress);
    GenerationProgress getProgress() const;
    
    //==============================================================================
    // Path settings
    juce::String getLastInstrumentPath() const;
    void setLastInstrumentPath(const juce::String& path);
    
    juce::String getLastOutputPath() const;
    void setLastOutputPath(const juce::String& path);
    
    //==============================================================================
    // Server settings
    int getServerPort() const;
    void setServerPort(int port);

    //==============================================================================
    // Commercial Plan Tier, Entitlements & Generation Sponsor Settings (Slice 22.1)
    ApolloMonetization::PlanTier getPlanTier() const;
    void setPlanTier(ApolloMonetization::PlanTier tier);
    ApolloMonetization::EntitlementState getEntitlementState() const;
    bool shouldShowGenerationSponsors() const;

    juce::String getSponsorFeedUrl() const;
    void setSponsorFeedUrl(const juce::String& url);

    int getSponsorDailyImpressionCount(const juce::String& slotId) const;
    int incrementSponsorDailyImpressionCount(const juce::String& slotId);
    void resetSponsorDailyImpressions();

    // Desktop License Manager & Cached Entitlement State (Slice 23E)
    ApolloMonetization::LicenseManager& getLicenseManager() noexcept { return licenseManager; }
    const ApolloMonetization::LicenseManager& getLicenseManager() const noexcept { return licenseManager; }
    ApolloMonetization::LicenseState getLicenseState() const { return cachedLicenseState; }
    void setLicenseState(const ApolloMonetization::LicenseState& state);

    //==============================================================================
    // Project State Access
    Project::ProjectState& getProjectState() { return projectState; }
    
    //==============================================================================
    // Pending Reference Management (from analysis)
    void setPendingReference(const juce::String& url, int bpm, const juce::String& key, const juce::String& genre);
    void clearPendingReference();
    juce::String getPendingReferenceUrl() const { return pendingReferenceUrl; }
    int getLastAnalysisBpm() const { return lastAnalysisBpm; }
    juce::String getLastAnalysisKey() const { return lastAnalysisKey; }
    juce::String getLastAnalysisGenre() const { return lastAnalysisGenre; }
    bool hasAnalyzedReference() const { return pendingReferenceUrl.isNotEmpty(); }
    
private:
    //==============================================================================
    juce::ListenerList<Listener> listeners;
    std::unique_ptr<juce::PropertiesFile> settings;
    
    // Project state
    Project::ProjectState projectState;
    juce::File currentProjectFile;
    bool unsavedChanges = false;
    
    // Current generation
    GenerationState currentGeneration;
    int durationBars = 8;
    int numTakes = 1;
    bool generating = false;
    bool serverConnected = false;
    bool hasGeneratedContent = false;
    int referenceBpm = 0;
    GenerationProgress currentProgress;
    
    // Pending reference from analysis
    juce::String pendingReferenceUrl;
    juce::String lastAnalysisKey;
    int lastAnalysisBpm = 0;
    juce::String lastAnalysisGenre;

    // Commercial tier & sponsor daily impression tracking (Slice 22.1)
    ApolloMonetization::PlanTier cachedPlanTier = ApolloMonetization::PlanTier::Free;
    juce::String cachedSponsorFeedUrl;
    mutable juce::String sponsorImpressionDateKey;
    mutable std::map<juce::String, int> sponsorDailyImpressionCounts;

    // Desktop license manager & cached signed entitlement state (Slice 23E)
    ApolloMonetization::LicenseManager licenseManager;
    ApolloMonetization::LicenseState cachedLicenseState;

    static juce::String getTodayDateKey();
    void loadSponsorDailyImpressionsFromSettings() const;
    void persistSponsorDailyImpressionsToSettings();
    
    //==============================================================================
    // ValueTree::Listener (reactive context sync on track / audio-clip mutations)
    void valueTreePropertyChanged(juce::ValueTree& tree, const juce::Identifier& property) override;
    void valueTreeChildAdded(juce::ValueTree& parent, juce::ValueTree& child) override;
    void valueTreeChildRemoved(juce::ValueTree& parent, juce::ValueTree& child, int index) override;
    void valueTreeChildOrderChanged(juce::ValueTree&, int, int) override {}
    void valueTreeParentChanged(juce::ValueTree&) override {}

    //==============================================================================
    juce::File getSettingsFile() const;
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(AppState)
};
