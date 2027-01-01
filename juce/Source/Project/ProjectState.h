/*
  ==============================================================================

    ProjectState.h
    
    Manages the project document state using juce::ValueTree and UndoManager.
    Handles persistence (.mmg files) and state modification.

  ==============================================================================
*/

#pragma once

#include <juce_core/juce_core.h>
#include <juce_data_structures/juce_data_structures.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include "../Audio/MpcPadSampler.h"
#include <array>
#include <map>
#include <vector>

namespace Project
{
    //==============================================================================
    // Data Model Constants
    namespace IDs
    {
        static const juce::Identifier PROJECT("PROJECT");
        static const juce::Identifier GENERATION("GENERATION");
        static const juce::Identifier MIXER("MIXER");
        static const juce::Identifier TRACK("TRACK");
        static const juce::Identifier INSTRUMENTS("INSTRUMENTS");
        static const juce::Identifier INSTRUMENT("INSTRUMENT");
        
        // FX Chain
        static const juce::Identifier FX_CHAINS("FX_CHAINS");
        static const juce::Identifier FX_BUS("FX_BUS");
        static const juce::Identifier FX_UNIT("FX_UNIT");
        static const juce::Identifier type("type");
        static const juce::Identifier displayName("displayName");
        static const juce::Identifier enabled("enabled");
        static const juce::Identifier parameters("parameters");
        
        // Note Data
        static const juce::Identifier NOTES("NOTES");
        static const juce::Identifier NOTE("NOTE");
        static const juce::Identifier noteNumber("n");
        static const juce::Identifier velocity("v");
        static const juce::Identifier start("s");
        static const juce::Identifier length("l");
        static const juce::Identifier channel("c");

        // Expressive MIDI Events (Slice 10C lossless persistence)
        static const juce::Identifier MIDI_EVENTS("MIDI_EVENTS");
        static const juce::Identifier MIDI_EVENT("MIDI_EVENT");
        static const juce::Identifier eventType("eventType");
        static const juce::Identifier controller("controller");
        static const juce::Identifier value("value");

        // Multi-Take Persistence (Slice 10C)
        static const juce::Identifier TAKES("TAKES");
        static const juce::Identifier TAKE_TRACK("TAKE_TRACK");
        static const juce::Identifier TAKE_ITEM("TAKE_ITEM");
        static const juce::Identifier trackIndex("trackIndex");
        static const juce::Identifier baseName("baseName");
        static const juce::Identifier takeNumber("takeNumber");
        static const juce::Identifier takeId("takeId");
        static const juce::Identifier originalTrackName("originalTrackName");
        static const juce::Identifier takeRating("takeRating");
        
        // Properties
        static const juce::Identifier version("version");
        static const juce::Identifier preferLiveMix("preferLiveMix");
        static const juce::Identifier bpm("bpm");
        static const juce::Identifier key("key");
        static const juce::Identifier genre("genre");
        static const juce::Identifier bars("bars");
        static const juce::Identifier masteringPreset("masteringPreset");
        static const juce::Identifier prompt("prompt");
        static const juce::Identifier midiPath("midiPath");
        static const juce::Identifier audioPath("audioPath");
        
        static const juce::Identifier index("index");
        static const juce::Identifier name("name");
        static const juce::Identifier volume("volume");
        static const juce::Identifier pan("pan");
        static const juce::Identifier stereoWidth("stereoWidth");
        static const juce::Identifier mute("mute");
        static const juce::Identifier solo("solo");

        // Studio Mixer Aux Sends, Aux Returns & Master Bus (Slice 20A)
        static const juce::Identifier sendA("sendA");
        static const juce::Identifier sendB("sendB");
        static const juce::Identifier returnALevel("returnALevel");
        static const juce::Identifier returnAMuted("returnAMuted");
        static const juce::Identifier returnBLevel("returnBLevel");
        static const juce::Identifier returnBMuted("returnBMuted");
        static const juce::Identifier masterVolume("masterVolume");
        static const juce::Identifier masterMuted("masterMuted");
        static const juce::Identifier mixerRevision("mixerRevision");

        // Instrument selection (UI-level id, e.g. "default_sine")
        static const juce::Identifier instrumentId("instrumentId");
        static const juce::Identifier midiProgram("midiProgram");
        static const juce::Identifier midiInstrumentName("midiInstrumentName");
        static const juce::Identifier midiSourceTrackIndex("midiSourceTrackIndex");
        static const juce::Identifier midiChannel("midiChannel");

        // Hosted plugin state persistence (Slice 10B VST3)
        static const juce::Identifier pluginStateBase64("pluginStateBase64");
        static const juce::Identifier pluginFormat("pluginFormat");

        // Multi-take track metadata (Slice 9)
        static const juce::Identifier activeTakeNumber("activeTakeNumber");
        static const juce::Identifier takeRatingsRevision("takeRatingsRevision");

        // Default Synth (per-track)
        static const juce::Identifier defaultSynthWaveform("defaultSynthWaveform");
        static const juce::Identifier defaultSynthAttack("defaultSynthAttack");
        static const juce::Identifier defaultSynthDecay("defaultSynthDecay");
        static const juce::Identifier defaultSynthSustain("defaultSynthSustain");
        static const juce::Identifier defaultSynthRelease("defaultSynthRelease");
        static const juce::Identifier defaultSynthCutoff("defaultSynthCutoff");
        static const juce::Identifier defaultSynthCutoffVelocityDelta("defaultSynthCutoffVelocityDelta");
        static const juce::Identifier defaultSynthLfoRate("defaultSynthLfoRate");
        static const juce::Identifier defaultSynthLfoDepth("defaultSynthLfoDepth");

        // Apollo Studio Synth Macros (Slice 10D-2; additive & optional - absent means preset default)
        static const juce::Identifier synthMacroTone("synthMacroTone");
        static const juce::Identifier synthMacroResonance("synthMacroResonance");
        static const juce::Identifier synthMacroDrive("synthMacroDrive");
        static const juce::Identifier synthMacroAttack("synthMacroAttack");
        static const juce::Identifier synthMacroRelease("synthMacroRelease");
        static const juce::Identifier synthMacroGlide("synthMacroGlide");
        static const juce::Identifier synthMacroBreath("synthMacroBreath");
        static const juce::Identifier synthMacroSpace("synthMacroSpace");
        static const juce::Identifier synthMacroSource("synthMacroSource");
        static const juce::Identifier synthMacroAiBaseline("synthMacroAiBaseline");
        static const juce::Identifier synthUserPresetId("synthUserPresetId");
        // Slice 16C: Optional sparse JSON for Apollo Studio Synth deep params & drum overrides
        // (absent/empty on unmodified and legacy tracks)
        static const juce::Identifier synthDeepParamsJson("synthDeepParamsJson");
        // Grand Instrument Configurator: Optional inline apollo_instrument_v1 JSON for custom hybrid tracks
        static const juce::Identifier hybridInstrumentJson("hybridInstrumentJson");
        
        // MPC 16-Pad Deck
        static const juce::Identifier MPC_PADS("MPC_PADS");
        static const juce::Identifier PAD("PAD");
        static const juce::Identifier mpcKitName("mpcKitName");
        static const juce::Identifier mpcKitPath("mpcKitPath");
        static const juce::Identifier playbackTrack("playbackTrack");
        static const juce::Identifier trackMuteMasks("trackMuteMasks");
        static const juce::Identifier midiNote("midiNote");
        static const juce::Identifier keyCode("keyCode");
        static const juce::Identifier sourceType("sourceType");
        static const juce::Identifier samplePath("samplePath");
        static const juce::Identifier rootNote("rootNote");
        static const juce::Identifier tune("tune");
        static const juce::Identifier muteGroup("muteGroup");
        static const juce::Identifier playMode("playMode");
        static const juce::Identifier polyphonyMode("polyphonyMode");
        static const juce::Identifier padMuted("padMuted");
        static const juce::Identifier reverse("reverse");
        static const juce::Identifier sliceStartSample("sliceStartSample");
        static const juce::Identifier sliceEndSample("sliceEndSample");
        static const juce::Identifier sampleStartFrac("sampleStartFrac");
        static const juce::Identifier sampleEndFrac("sampleEndFrac");
        static const juce::Identifier attackMs("attackMs");
        static const juce::Identifier decayMs("decayMs");
        static const juce::Identifier releaseMs("releaseMs");
        static const juce::Identifier filterCutoffHz("filterCutoffHz");
        static const juce::Identifier muteTarget0("muteTarget0");
        static const juce::Identifier muteTarget1("muteTarget1");
        static const juce::Identifier muteTarget2("muteTarget2");
        static const juce::Identifier muteTarget3("muteTarget3");

        // Audio Tracks & Linear Audio Clips
        static const juce::Identifier trackType("trackType"); // "midi" | "audio"
        static const juce::Identifier audioTrackId("audioTrackId");
        static const juce::Identifier inputChannel("inputChannel");
        static const juce::Identifier stereoInput("stereoInput");
        static const juce::Identifier monitorMode("monitorMode");
        static const juce::Identifier inputTrimDb("inputTrimDb");
        static const juce::Identifier gainTrimDb("gainTrimDb");
        static const juce::Identifier hpfMode("hpfMode");
        static const juce::Identifier hpfCutoffHz("hpfCutoffHz");
        static const juce::Identifier lpfCutoffHz("lpfCutoffHz");
        static const juce::Identifier phaseInvert("phaseInvert");
        static const juce::Identifier armed("armed");

        static const juce::Identifier AUDIO_CLIPS("AUDIO_CLIPS");
        static const juce::Identifier AUDIO_CLIP("AUDIO_CLIP");
        static const juce::Identifier MIDI_CLIPS("MIDI_CLIPS");
        static const juce::Identifier MIDI_CLIP("MIDI_CLIP");
        static const juce::Identifier clipId("clipId");
        static const juce::Identifier startBeats("startBeats");
        static const juce::Identifier endBeats("endBeats");
        static const juce::Identifier recordedBpm("recordedBpm");
        static const juce::Identifier sourceOffsetSeconds("sourceOffsetSeconds");
        static const juce::Identifier durationSeconds("durationSeconds");
        static const juce::Identifier gainDb("gainDb");
        static const juce::Identifier fadeInSeconds("fadeInSeconds");
        static const juce::Identifier fadeOutSeconds("fadeOutSeconds");
        static const juce::Identifier clipMuted("clipMuted");
        static const juce::Identifier colour("colour");
        static const juce::Identifier clipLoopEnabled("loopEnabled");
        static const juce::Identifier clipLoopStartFrac("loopStartFrac");
        static const juce::Identifier clipLoopEndFrac("loopEndFrac");
        static const juce::Identifier clipReverse("reverse");

        static const juce::Identifier path("path");
        static const juce::Identifier id("id");
        static const juce::Identifier bus("bus");

        // Producer Agent Chat Threads & History (Slice 1 .mmg persistence)
        static const juce::Identifier AGENT_CHAT("AGENT_CHAT");
        static const juce::Identifier AGENT_THREAD("AGENT_THREAD");
        static const juce::Identifier AGENT_MESSAGE("AGENT_MESSAGE");
        static const juce::Identifier activeThreadId("activeThreadId");
        static const juce::Identifier threadId("threadId");
        static const juce::Identifier title("title");
        static const juce::Identifier providerId("providerId");
        static const juce::Identifier agencyMode("agencyMode");
        static const juce::Identifier attachContext("attachContext");
        static const juce::Identifier role("role");
        static const juce::Identifier body("body");
        static const juce::Identifier suggestedPrompt("suggestedPrompt");
        static const juce::Identifier updatedAt("updatedAt");
        static const juce::Identifier inputTokens("inputTokens");
        static const juce::Identifier outputTokens("outputTokens");
        static const juce::Identifier totalTokens("totalTokens");
        static const juce::Identifier tokensEstimated("tokensEstimated");
        static const juce::Identifier toolActivitiesJson("toolActivitiesJson");
        static const juce::Identifier actionCardsJson("actionCardsJson");
        static const juce::Identifier dawActionsJson("dawActionsJson");
    }

    //==============================================================================
    // Multi-take note storage (Slice 9 collapsed 1-track-per-instrument model)
    struct TakeNoteData
    {
        int noteNumber = 60;
        double startBeats = 0.0;
        double lengthBeats = 0.25;
        int velocity = 100;
    };

    struct TrackTakeData
    {
        int takeNumber = 1;                  // 1-based take number
        juce::String takeId;                 // e.g. "take_001"
        juce::String originalTrackName;      // e.g. "Bass_Take_1"
        std::vector<TakeNoteData> notes;     // notes belonging to this take
        int rating = 0;                      // 0 = None, 1 = Liked, -1 = Disliked
        int midiSourceTrackIndex = -1;       // original MIDI track index
        int midiChannel = -1;                // 0..15 if detected
        int midiProgram = -1;                // 0..127 if detected
    };

    struct TrackTakeCollection
    {
        juce::String baseTrackName;          // raw <BaseName> before _Take_N
        juce::String displayTrackName;       // display name in MIXER
        int activeTakeNumber = 1;            // 1-based active take number
        std::vector<TrackTakeData> takes;    // sorted ascending by takeNumber
    };

    // Non-destructive MIDI Clip Region descriptor (Slice 19B)
    struct MidiClipData
    {
        juce::String clipId;
        juce::String name;
        double startBeats = 0.0;
        double endBeats = 0.0;
        bool muted = false;
        juce::uint32 colour = 0;
        bool isSynthesized = false;
    };

    //==============================================================================
    class ProjectState : public juce::ValueTree::Listener
    {
    public:
        ProjectState();
        ~ProjectState() override;

        //==============================================================================
        // File Management
        void newProject();
        bool loadProject(const juce::File& file);
        bool saveProject(const juce::File& file);
        
        /**
         * Collect all referenced files (audio, MIDI, instruments) into a subfolder
         * next to the project file, and update paths to be relative.
         * Creates: <projectName>_files/{midi,audio,instruments,soundfonts}/
         * @param projectFile The .mmg project file
         * @returns Number of files successfully collected
         */
        int collectAndCopy(const juce::File& projectFile);
        
        juce::File getCurrentFile() const { return currentFile; }
        bool hasUnsavedChanges() const { return isDirty; }

        //==============================================================================
        // Undo/Redo
        juce::UndoManager& getUndoManager() { return undoManager; }
        void undo() { undoManager.undo(); }
        void redo() { undoManager.redo(); }
        
        //==============================================================================
        // Accessors
        juce::ValueTree& getState() { return projectTree; }

        //==============================================================================
        // Listener management
        // Use these instead of getState().addListener/removeListener so listeners survive
        // loadProject() swapping the underlying ValueTree.
        void addStateListener(juce::ValueTree::Listener* listener);
        void removeStateListener(juce::ValueTree::Listener* listener);
        
        // Generation Data
        void setGenerationData(const juce::String& prompt, int bpm, const juce::String& key, const juce::String& genre);
        void setGeneratedFiles(const juce::String& midiPath, const juce::String& audioPath);
        void setGenerationBpm(double bpm, bool recordUndo = false);
        double getGenerationBpm(double fallbackBpm = 120.0) const noexcept;

        // Playback Mode Persistence (Slice 10C)
        void setPreferLiveMix(bool preferLive);
        bool getPreferLiveMix() const;
        
        // Mixer Data
        static constexpr float kMaxLinearGain = 3.9810717f; // +12.0 dB
        void setTrackVolume(int trackIndex, float volume);
        void setTrackPan(int trackIndex, float pan);
        void setTrackMute(int trackIndex, bool mute);
        void setTrackSolo(int trackIndex, bool solo);
        void setTrackStereoWidth(int trackIndex, float width);

        // Studio Mixer Aux Sends, Aux Returns & Master Bus (Slice 20A, UndoManager-backed)
        void setTrackAuxSend(int trackIdx, int busIdx, float level);
        float getTrackAuxSend(int trackIdx, int busIdx) const;
        void setAuxReturnLevel(int busIdx, float linearGain);
        float getAuxReturnLevel(int busIdx) const;
        void setAuxReturnMuted(int busIdx, bool muted);
        bool isAuxReturnMuted(int busIdx) const;
        void setMasterVolume(float linearGain);
        float getMasterVolume() const;
        void setMasterMuted(bool muted);
        bool isMasterMuted() const;

        // Linear Audio Tracks & Audio Clips (with UndoManager support)
        static bool isAudioTrack(const juce::ValueTree& trackNode);
        bool isTrackAudio(int trackIndex) const;
        int getAudioTrackId(int trackIndex) const;
        int getNextAudioTrackId() const;
        int allocateNextMelodicMidiChannel() const;

        juce::ValueTree addMidiTrack(const juce::String& name = {},
                                     const juce::String& instrumentId = "default_sine",
                                     bool beginTransaction = true);
        bool commitMpcChopToPadsTransaction(const std::array<mmg::MpcPadConfig, 16>& padConfigs,
                                            int playbackTrackAudioChannel,
                                            const juce::String& trackMuteMasksCsv,
                                            bool createNewSampleTrack,
                                            const juce::String& sampleTrackName,
                                            int& outProjectTrackIdx,
                                            int& outAudioMidiChannel,
                                            const juce::String& kitName = {},
                                            const juce::String& kitPath = {});
        void saveTrackMpcPads(int projectTrackIndex,
                              const std::array<mmg::MpcPadConfig, 16>& padConfigs,
                              const juce::String& kitName,
                              const juce::String& kitPath,
                              juce::UndoManager* um = nullptr);
        juce::ValueTree addAudioTrack(const juce::String& name = {},
                                      int inputChannelIndex = 0,
                                      bool stereoInput = false);
        bool removeTrack(int trackIndex);
        juce::ValueTree getAudioTrackNodeByAudioId(int audioTrackId) const;
        juce::ValueTree getAudioClipsNode(juce::ValueTree trackNode);
        juce::ValueTree findAudioClipNode(const juce::String& clipId) const;

        juce::ValueTree addAudioClip(int trackIndex,
                                     const juce::String& clipId,
                                     const juce::String& name,
                                     const juce::String& filePath,
                                     double startBeats,
                                     double recordedBpm,
                                     double sourceOffsetSeconds,
                                     double durationSeconds,
                                     float gainDb = 0.0f,
                                     double fadeInSeconds = 0.0,
                                     double fadeOutSeconds = 0.0,
                                     bool clipMuted = false,
                                     uint32_t colour = 0xff2ec4b6u,
                                     bool beginTransaction = true);
        bool moveAudioClip(const juce::String& clipId, double newStartBeats, int newTrackIndex = -1);
        bool trimAudioClip(const juce::String& clipId,
                           double newStartBeats,
                           double newSourceOffsetSeconds,
                           double newDurationSeconds);
        bool splitAudioClip(const juce::String& clipId, double splitBeat, double songBpm);
        juce::ValueTree duplicateAudioClip(const juce::String& clipId, double newStartBeats);
        bool setAudioClipFades(const juce::String& clipId, double fadeInSeconds, double fadeOutSeconds);
        bool setAudioClipGain(const juce::String& clipId, float gainDb);
        bool setAudioClipMuted(const juce::String& clipId, bool muted);
        bool deleteAudioClip(const juce::String& clipId);
        bool setAudioTrackParam(int trackIndex, const juce::Identifier& property, const juce::var& value);

        // Slice 16A: Pre-fader audio track trim, continuous HPF/LPF & non-destructive Looplet persistence
        void setAudioTrackGainTrimDb(int trackIndex, float trimDb, bool useUndo = true);
        float getAudioTrackGainTrimDb(int trackIndex) const;
        void setAudioTrackFilterCutoffs(int trackIndex, float hpfHz, float lpfHz, bool useUndo = true);
        float getAudioTrackHpfCutoffHz(int trackIndex) const;
        float getAudioTrackLpfCutoffHz(int trackIndex) const;
        void setAudioClipLooplet(int trackIndex,
                                 int clipId,
                                 bool loopEnabled,
                                 float loopStartFrac,
                                 float loopEndFrac,
                                 bool reverse,
                                 bool useUndo = true);
        void setAudioClipLooplet(int trackIndex,
                                 const juce::String& clipId,
                                 bool loopEnabled,
                                 float loopStartFrac,
                                 float loopEndFrac,
                                 bool reverse,
                                 bool useUndo = true);
        bool setAudioClipLooplet(const juce::String& clipId,
                                 bool loopEnabled,
                                 float loopStartFrac,
                                 float loopEndFrac,
                                 bool reverse,
                                 bool useUndo = true);
        bool getAudioClipLooplet(int trackIndex,
                                 int clipId,
                                 bool& outLoopEnabled,
                                 float& outLoopStartFrac,
                                 float& outLoopEndFrac,
                                 bool& outReverse) const;
        bool getAudioClipLooplet(const juce::String& clipId,
                                 bool& outLoopEnabled,
                                 float& outLoopStartFrac,
                                 float& outLoopEndFrac,
                                 bool& outReverse) const;
        
        // Instrument Data
        void setInstrument(int trackIndex, const juce::String& name, const juce::String& path);

        // Hosted Plugin State Persistence (Slice 10B VST3)
        void setTrackPluginStateBase64(int trackIndex,
                                       const juce::String& base64State,
                                       const juce::String& pluginFormat = "VST3");
        juce::String getTrackPluginStateBase64(int trackIndex) const;
        juce::String getTrackPluginFormat(int trackIndex) const;
        void clearTrackPluginState(int trackIndex);

        // Apollo Studio Synth Macro Persistence (Slice 10D-2; absent property = preset default)
        static const std::array<juce::Identifier, 8>& getSynthMacroPropertyIds();
        static bool isSynthMacroProperty(const juce::Identifier& property);
        void setTrackSynthMacro(int trackIndex, int macroIndex, float value01, bool useUndo = true);
        bool hasTrackSynthMacro(int trackIndex, int macroIndex) const;
        float getTrackSynthMacro(int trackIndex, int macroIndex, float defaultValue) const;
        void clearTrackSynthMacros(int trackIndex, bool useUndo = true);
        bool hasAnyTrackSynthMacros(int trackIndex) const;

        // Apollo Studio Synth Deep Params & Default Synth Undoable Persistence (Slice 16C)
        void setTrackSynthDeepParamsJson(int trackIndex, const juce::String& jsonStr, bool useUndo = true);
        juce::String getTrackSynthDeepParamsJson(int trackIndex) const;
        void setTrackHybridInstrumentJson(int trackIndex, const juce::String& jsonStr, bool useUndo = true);
        juce::String getTrackHybridInstrumentJson(int trackIndex) const;
        void setTrackDefaultSynthControl(int trackIndex, const juce::Identifier& propId, const juce::var& val, bool useUndo = true);

        //==============================================================================
        // MIDI Clip Regions (Slice 19B; non-destructive regions over flat <NOTES>)
        juce::ValueTree getMidiClipsNode(juce::ValueTree trackNode,
                                         bool createIfMissing = true,
                                         juce::UndoManager* um = nullptr);
        juce::ValueTree findMidiClipNode(int trackIndex, const juce::String& clipId) const;
        std::vector<MidiClipData> getMidiClipsForTrack(int trackIndex) const;
        static bool doesNoteBelongToMidiClip(const juce::ValueTree& noteNode,
                                             const MidiClipData& targetClip,
                                             const std::vector<MidiClipData>& allTrackClips);
        bool isNoteMutedByMidiClip(int trackIndex,
                                   double noteStartBeats,
                                   const juce::String& noteClipId = {}) const;

        juce::ValueTree addMidiClip(int trackIndex,
                                    const juce::String& clipId,
                                    const juce::String& name,
                                    double startBeats,
                                    double endBeats,
                                    bool clipMuted = false,
                                    juce::uint32 colour = 0,
                                    bool beginTransaction = true);
        bool moveMidiClip(int trackIndex, const juce::String& clipId, double deltaBeats);
        juce::String duplicateMidiClip(int trackIndex, const juce::String& clipId);
        juce::String splitMidiClipAtBeat(int trackIndex, const juce::String& clipId, double splitBeat);
        bool setMidiClipMuted(int trackIndex, const juce::String& clipId, bool muted);
        bool renameMidiClip(int trackIndex, const juce::String& clipId, const juce::String& newName);
        bool deleteMidiClip(int trackIndex, const juce::String& clipId);

        //==============================================================================
        // Note Editing
        void clearNotes();
        void addNote(int noteNum, double startBeats, double lengthBeats, int velocity, int channel);
        void deleteNote(const juce::ValueTree& noteNode);
        void deleteNotes(const juce::Array<juce::ValueTree>& noteNodes);  // Batch delete
        void moveNote(juce::ValueTree& noteNode, double newStart, int newNoteNum);
        void resizeNote(juce::ValueTree& noteNode, double newLength);
        void setNoteVelocity(juce::ValueTree& noteNode, int newVelocity);

        // Expressive MIDI Events (Slice 10C)
        juce::ValueTree getMidiEventsNode();
        void clearMidiEvents();
        void addMidiEvent(const juce::String& eventType, double startBeats, int trackIndex, int controller, int value);

        // Track-scoped Note Utilities (for take comping)
        juce::ValueTree copyNotesForTrack(int trackIndex) const;
        void restoreNotesForTrack(int trackIndex, const juce::ValueTree& snapshot);
        bool replaceNotesForTrackFromMidiFile(int trackIndex, const juce::File& midiFile);

        // Collapsed 1-Track-Per-Instrument Multi-Take API (Slice 9 / 9.1)
        bool hasAnyTakes() const;
        bool hasTakesForTrack(int trackIndex) const;
        int getTakeCountForTrack(int trackIndex) const;
        int getActiveTakeNumberForTrack(int trackIndex) const;
        bool switchTrackToTake(int trackIndex, int oneBasedTakeNumber);
        void setTakeRatingForTrack(int trackIndex, int oneBasedTakeNumber, int rating);
        int getTakeRatingForTrack(int trackIndex, int oneBasedTakeNumber) const;
        int getPreferredTakeNumberForTrack(int trackIndex) const;
        std::vector<int> getTakeRatingsForTrack(int trackIndex) const;
        juce::String getTakeIdForTrack(int trackIndex, int oneBasedTakeNumber) const;
        juce::String getTakeBaseNameForTrack(int trackIndex) const;
        const TrackTakeCollection* getTrackTakeCollection(int trackIndex) const;
        int findTrackIndexForTakeBaseName(const juce::String& trackNameOrBaseName) const;
        juce::String buildTakesJsonFromProject() const;
        
        // Import/Export
        void importMidiFile(const juce::File& midiFile);
        juce::MidiFile exportToMidiFile() const;
        juce::MidiFile exportCompedMidiFile() const;
        juce::MidiFile exportSingleTakeMidiFile(int trackIndex, int oneBasedTakeNumber) const;

        void markClean() { isDirty = false; }
        
        // Debug: last import stats
        juce::String getLastImportStats() const { return lastImportStats; }

        juce::ValueTree getMixerNode();
        juce::ValueTree findTrackNode(int index) const;
        juce::ValueTree getTrackNode(int index);
        juce::ValueTree getInstrumentsNode();
        juce::ValueTree getFXChainsNode();
        juce::ValueTree getMpcPadsNode();
        juce::ValueTree getAgentChatNode();
        
        //==============================================================================
        // FX Chain Management
        /**
         * Set the FX chain for a specific bus or track key.
         * @param busName "master", "drums", "bass", "melodic", "track_<idx>", or "audio_track_<audioTrackId>"
         * @param chainJSON JSON array of FX units
         */
        void setFXChainForBus(const juce::String& busName, const juce::String& chainJSON);
        
        /**
         * Get the FX chain for a specific bus or track key.
         * @param busName "master", "drums", "bass", "melodic", "track_<idx>", or "audio_track_<audioTrackId>"
         * @return JSON string of the FX chain array
         */
        juce::String getFXChainForBus(const juce::String& busName) const;

        /** Slice 13 typed alias for getFXChainForBus(). */
        juce::String getBusFXChainJson(const juce::String& bus) const;

        /** Stable FX bus key for a MIDI/Arrange track ("track_<projectTrackIndex>"). */
        static juce::String getMidiTrackFxBusKey(int projectTrackIndex)
        {
            return "track_" + juce::String(juce::jmax(0, projectTrackIndex));
        }

        /** Get persisted FX chain JSON for a MIDI/Arrange track ("track_<projectTrackIndex>"). */
        juce::String getTrackFXChainJson(int projectTrackIndex) const;

        /** Persist FX chain JSON for a MIDI/Arrange track ("track_<projectTrackIndex>"). */
        void setTrackFXChainJson(int projectTrackIndex, const juce::String& chainJson);

        /** Stable FX bus key for a linear Audio Track ("audio_track_<audioTrackId>"), immune to
            positional track re-indexing on MIDI import or earlier-track deletion. */
        static juce::String getAudioTrackFxBusKey(int audioTrackId)
        {
            return "audio_track_" + juce::String(audioTrackId);
        }

        /** Resolve the FX bus key for a MIXER TRACK ValueTree node. */
        static juce::String getTrackFxBusKey(const juce::ValueTree& trackNode)
        {
            if (isAudioTrack(trackNode))
            {
                const int audioId = (int)trackNode.getProperty(IDs::audioTrackId, -1);
                if (audioId > 0)
                    return getAudioTrackFxBusKey(audioId);
            }
            const int trackIdx = (int)trackNode.getProperty(IDs::index, 0);
            return getMidiTrackFxBusKey(trackIdx);
        }

        /** Look up the persisted FX chain for an Audio Track using its stable audioTrackId,
            with transparent backward-compatible fallback to legacy positional "track_<trackIdx>". */
        juce::String getAudioTrackFXChain(int audioTrackId, int legacyTrackIndex = -1) const;
        
        /**
         * Get all FX chains as a single JSON object.
         * Includes keys master, drums, bass, melodic, plus optional tracks and audio_tracks maps when non-empty.
         */
        juce::String getAllFXChainsJSON() const;

        //==============================================================================
        // ValueTree::Listener overrides
        void valueTreePropertyChanged(juce::ValueTree& treeWhosePropertyHasChanged, const juce::Identifier& property) override;
        void valueTreeChildAdded(juce::ValueTree& parentTree, juce::ValueTree& childWhichHasBeenAdded) override;
        void valueTreeChildRemoved(juce::ValueTree& parentTree, juce::ValueTree& childWhichHasBeenRemoved, int indexFromWhichChildWasRemoved) override;
        void valueTreeChildOrderChanged(juce::ValueTree& parentTreeWhichHasChanged, int oldIndex, int newIndex) override;
        void valueTreeParentChanged(juce::ValueTree& treeWhoseParentHasChanged) override;

    private:
        juce::ValueTree projectTree;
        juce::UndoManager undoManager;
        juce::File currentFile;
        juce::String lastImportStats;  // Debug: stores last import result
        bool isDirty = false;

        juce::Array<juce::ValueTree::Listener*> externalStateListeners;
        std::map<int, TrackTakeCollection> trackTakesByIndex;

        void createDefaultProject();
        void ensureMixerDefaults(juce::ValueTree& mixerNode);
        void ensureTrackDefaults(juce::ValueTree& trackNode);
        void syncTakesToValueTree();
        void loadTakesFromValueTree();
        bool materializeMidiClipsIfSynthesized(int trackIndex,
                                               const juce::String& targetClipId,
                                               juce::UndoManager* um);
        
        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ProjectState)
    };
}
