/*
  ==============================================================================

    ProjectState.cpp
    
    Manages the project document state using juce::ValueTree and UndoManager.

  ==============================================================================
*/

#include "ProjectState.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <set>

namespace Project
{
    namespace
    {
        juce::String gmProgramDisplayName(int program)
        {
            static const char* const names[] = {
                "Acoustic Grand Piano", "Bright Acoustic Piano", "Electric Grand Piano", "Honky-tonk Piano",
                "Electric Piano 1", "Electric Piano 2", "Harpsichord", "Clavinet",
                "Celesta", "Glockenspiel", "Music Box", "Vibraphone", "Marimba", "Xylophone", "Tubular Bells", "Dulcimer",
                "Drawbar Organ", "Percussive Organ", "Rock Organ", "Church Organ", "Reed Organ", "Accordion", "Harmonica", "Tango Accordion",
                "Acoustic Guitar Nylon", "Acoustic Guitar Steel", "Electric Guitar Jazz", "Electric Guitar Clean",
                "Electric Guitar Muted", "Overdriven Guitar", "Distortion Guitar", "Guitar Harmonics",
                "Acoustic Bass", "Electric Bass Finger", "Electric Bass Pick", "Fretless Bass", "Slap Bass 1", "Slap Bass 2", "Synth Bass 1", "Synth Bass 2",
                "Violin", "Viola", "Cello", "Contrabass", "Tremolo Strings", "Pizzicato Strings", "Orchestral Harp", "Timpani",
                "String Ensemble 1", "String Ensemble 2", "Synth Strings 1", "Synth Strings 2", "Choir Aahs", "Voice Oohs", "Synth Voice", "Orchestra Hit",
                "Trumpet", "Trombone", "Tuba", "Muted Trumpet", "French Horn", "Brass Section", "Synth Brass 1", "Synth Brass 2",
                "Soprano Sax", "Alto Sax", "Tenor Sax", "Baritone Sax", "Oboe", "English Horn", "Bassoon", "Clarinet",
                "Piccolo", "Flute", "Recorder", "Pan Flute", "Blown Bottle", "Shakuhachi", "Whistle", "Ocarina",
                "Lead 1 Square", "Lead 2 Sawtooth", "Lead 3 Calliope", "Lead 4 Chiff", "Lead 5 Charang", "Lead 6 Voice", "Lead 7 Fifths", "Lead 8 Bass+Lead",
                "Pad 1 New Age", "Pad 2 Warm", "Pad 3 Polysynth", "Pad 4 Choir", "Pad 5 Bowed", "Pad 6 Metallic", "Pad 7 Halo", "Pad 8 Sweep",
                "FX 1 Rain", "FX 2 Soundtrack", "FX 3 Crystal", "FX 4 Atmosphere", "FX 5 Brightness", "FX 6 Goblins", "FX 7 Echoes", "FX 8 Sci-fi",
                "Sitar", "Banjo", "Shamisen", "Koto", "Kalimba", "Bagpipe", "Fiddle", "Shanai",
                "Tinkle Bell", "Agogo", "Steel Drums", "Woodblock", "Taiko Drum", "Melodic Tom", "Synth Drum", "Reverse Cymbal",
                "Guitar Fret Noise", "Breath Noise", "Seashore", "Bird Tweet", "Telephone Ring", "Helicopter", "Applause", "Gunshot"
            };

            if (program >= 0 && program < (int)(sizeof(names) / sizeof(names[0])))
                return names[program];
            return "GM Program " + juce::String(program);
        }

        juce::String prettifyInstrumentToken(const juce::String& raw)
        {
            const auto trimmed = raw.trim();
            if (trimmed.isEmpty())
                return {};

            const auto lower = trimmed.toLowerCase();
            if (lower == "masenqo" || lower == "masinko") return "Masenqo";
            if (lower == "krar") return "Krar";
            if (lower == "washint") return "Washint";
            if (lower == "kebero") return "Kebero";
            if (lower == "begena") return "Begena";
            if (lower == "atamo") return "Atamo";
            if (lower == "rhodes") return "Rhodes";
            if (lower == "epiano" || lower == "e_piano") return "Electric Piano";
            if (lower == "808" || lower == "808_bass") return "808 Bass";
            if (lower == "synth_lead") return "Synth Lead";
            if (lower == "synth_bass") return "Synth Bass";

            auto tokens = juce::StringArray::fromTokens(trimmed.replaceCharacter('_', ' '), " ", "");
            juce::StringArray titled;
            for (const auto& tok : tokens)
            {
                if (tok.isEmpty())
                    continue;
                titled.add(tok.substring(0, 1).toUpperCase() + tok.substring(1));
            }
            return titled.joinIntoString(" ");
        }

        struct ImportedTrackIdentity
        {
            juce::String displayTrackName;
            juce::String instrumentDisplayName;
            juce::String instrumentId;
        };

        ImportedTrackIdentity parseImportedTrackIdentity(const juce::String& rawTrackName,
                                                         int firstProgram,
                                                         bool isDrumChannel)
        {
            ImportedTrackIdentity result;

            // Strip trailing bracketed cue/style tags like "[driving_raga_plucks]"
            juce::String cleaned = rawTrackName.trim();
            const int bracketPos = cleaned.indexOfChar('[');
            if (bracketPos > 0)
                cleaned = cleaned.substring(0, bracketPos).trim();

            juce::String role;
            juce::String namedInstrument;
            const int colonPos = cleaned.indexOfChar(':');
            if (colonPos > 0)
            {
                role = cleaned.substring(0, colonPos).trim();
                namedInstrument = prettifyInstrumentToken(cleaned.substring(colonPos + 1));
            }

            if (namedInstrument.isNotEmpty())
            {
                if (role.isNotEmpty() && !namedInstrument.equalsIgnoreCase(role))
                    result.displayTrackName = namedInstrument + " (" + role + ")";
                else
                    result.displayTrackName = namedInstrument;

                // Keep the true generated instrument identity (e.g. Masenqo, Krar, Washint, Kebero)
                // rather than misleading GM fallback names (e.g. Shanai / Tinkle Bell / Fiddle).
                result.instrumentDisplayName = namedInstrument;
                result.instrumentId = (firstProgram >= 0)
                    ? ("gm_program:" + juce::String(firstProgram))
                    : (isDrumChannel ? juce::String("gm_program:drums")
                                     : ("gm_program:" + namedInstrument.toLowerCase().replaceCharacter(' ', '_')));
                return result;
            }

            result.displayTrackName = cleaned.isNotEmpty() ? cleaned : rawTrackName;
            if (firstProgram >= 0)
            {
                result.instrumentDisplayName = gmProgramDisplayName(firstProgram);
                result.instrumentId = "gm_program:" + juce::String(firstProgram);
            }
            else if (isDrumChannel)
            {
                result.instrumentDisplayName = "Drums";
                result.instrumentId = "gm_program:drums";
            }
            return result;
        }

        // Detect case-insensitive "<BaseName>_Take_<digits>" suffix (1-based take number).
        bool parseTakeTrackSuffix(const juce::String& rawTrackName,
                                  juce::String& baseNameOut,
                                  int& takeNumberOut)
        {
            const auto trimmed = rawTrackName.trim();
            if (trimmed.length() < 8) // minimum "x_Take_1"
                return false;

            int digitStart = trimmed.length();
            while (digitStart > 0 && juce::CharacterFunctions::isDigit(trimmed[digitStart - 1]))
                --digitStart;

            if (digitStart == trimmed.length())
                return false;

            if (digitStart < 7) // at least 1 base char + 6 chars "_take_"
                return false;

            if (!trimmed.substring(digitStart - 6, digitStart).equalsIgnoreCase("_take_"))
                return false;

            const auto base = trimmed.substring(0, digitStart - 6).trim();
            if (base.isEmpty())
                return false;

            const int parsedTake = trimmed.substring(digitStart).getIntValue();
            if (parsedTake <= 0)
                return false;

            baseNameOut = base;
            takeNumberOut = parsedTake;
            return true;
        }

        bool isExpressiveControllerNumber(int cc)
        {
            switch (cc)
            {
                case 0:   // Bank Select MSB
                case 1:   // Modulation
                case 5:   // Portamento Time
                case 7:   // Channel Volume
                case 10:  // Pan
                case 11:  // Expression
                case 32:  // Bank Select LSB
                case 64:  // Sustain Pedal
                case 65:  // Portamento On/Off
                case 74:  // Brightness / Filter Cutoff
                    return true;
                default:
                    return false;
            }
        }

        bool isDrumTrackMetadata(const juce::String& name, const juce::String& instrumentId)
        {
            const auto instLower = instrumentId.trim().toLowerCase();
            if (instLower == "mpc_pads")
                return false;
            if (instLower == "gm_program:drums"
                || instLower == "midi:drums"
                || instLower == "drums"
                || instLower.contains("drum_kit")
                || instLower.contains("drumkit"))
            {
                return true;
            }

            const auto nameLower = name.trim().toLowerCase();
            if (nameLower.isEmpty() || nameLower.contains("steel drum"))
                return false;

            return nameLower == "drums"
                || nameLower == "drum"
                || nameLower.startsWith("drums ")
                || nameLower.startsWith("drums:")
                || nameLower.startsWith("drum ")
                || nameLower.startsWith("drum:")
                || nameLower.contains("(drums)")
                || nameLower.contains("(drum)")
                || nameLower.contains("drum kit")
                || nameLower.contains("drumkit");
        }

        bool isDrumTrackNodeForExport(const juce::ValueTree& trackNode)
        {
            const juce::String name = trackNode.getProperty(IDs::name).toString();
            const juce::String instId = trackNode.getProperty(IDs::instrumentId).toString();
            const juce::String midiInstName = trackNode.getProperty(IDs::midiInstrumentName).toString();
            if (isDrumTrackMetadata(name, instId) || isDrumTrackMetadata(midiInstName, {}))
                return true;
            // Preserve genuine GM Ch 10 drum tracks imported from an SMF even if unnamed
            if (trackNode.hasProperty(IDs::midiSourceTrackIndex)
                && trackNode.hasProperty(IDs::midiChannel)
                && (int)trackNode.getProperty(IDs::midiChannel) == 9)
            {
                return true;
            }
            return false;
        }

        struct ExpressiveMidiEventData
        {
            juce::String eventType; // "pitchWheel", "cc", "programChange"
            double startBeats = 0.0;
            int controller = 0;
            int value = 0;
        };

        struct StagedMidiEvent
        {
            int tick = 0;
            int priority = 0;
            size_t order = 0;
            juce::MidiMessage message;
        };

        void appendExpressiveEventToStaged(std::vector<StagedMidiEvent>& staged,
                                           size_t& orderCounter,
                                           const juce::ValueTree& evNode,
                                           int ch1Based)
        {
            const juce::String type = evNode.getProperty(IDs::eventType).toString();
            const double startBeats = juce::jmax(0.0, (double)evNode.getProperty(IDs::start, 0.0));
            const int tick = juce::jmax(0, (int)std::round(startBeats * 960.0));

            if (type == "cc")
            {
                const int cc = juce::jlimit(0, 127, (int)evNode.getProperty(IDs::controller, 0));
                const int val = juce::jlimit(0, 127, (int)evNode.getProperty(IDs::value, 0));
                const int prio = (cc == 0 || cc == 32) ? 1 : 3;
                staged.push_back({ tick, prio, orderCounter++, juce::MidiMessage::controllerEvent(ch1Based, cc, val) });
            }
            else if (type == "programChange")
            {
                const int prog = juce::jlimit(0, 127, (int)evNode.getProperty(IDs::value, 0));
                staged.push_back({ tick, 2, orderCounter++, juce::MidiMessage::programChange(ch1Based, prog) });
            }
            else if (type == "pitchWheel")
            {
                const int val = juce::jlimit(0, 16383, (int)evNode.getProperty(IDs::value, 8192));
                staged.push_back({ tick, 3, orderCounter++, juce::MidiMessage::pitchWheel(ch1Based, val) });
            }
        }

        void flushStagedToSequence(std::vector<StagedMidiEvent>& staged, juce::MidiMessageSequence& seq)
        {
            std::stable_sort(staged.begin(), staged.end(),
                [](const StagedMidiEvent& a, const StagedMidiEvent& b) {
                    if (a.tick != b.tick) return a.tick < b.tick;
                    if (a.priority != b.priority) return a.priority < b.priority;
                    return a.order < b.order;
                });

            for (const auto& item : staged)
                seq.addEvent(item.message, (double)item.tick);
        }

        std::map<int, int> buildExportTrackToMidiChannelMap(const juce::ValueTree& projectTree)
        {
            static constexpr int kMelodicChannels[15] = {
                0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 11, 12, 13, 14, 15
            };

            std::map<int, int> trackToMidiChannel;
            auto mixerNode = projectTree.getChildWithName(IDs::MIXER);
            if (!mixerNode.isValid())
                return trackToMidiChannel;

            std::vector<juce::ValueTree> midiTracks;
            for (const auto& child : mixerNode)
            {
                if (child.hasType(IDs::TRACK) && !ProjectState::isAudioTrack(child))
                    midiTracks.push_back(child);
            }
            std::stable_sort(midiTracks.begin(), midiTracks.end(),
                [](const juce::ValueTree& a, const juce::ValueTree& b) {
                    return (int)a.getProperty(IDs::index, 0) < (int)b.getProperty(IDs::index, 0);
                });

            std::array<bool, 16> used {};
            std::vector<juce::ValueTree> unassigned;

            // Pass 1: Lock in valid explicit MIDI channels (deferring non-drum tracks that fell on 9)
            for (const auto& child : midiTracks)
            {
                const int idx = (int)child.getProperty(IDs::index, -1);
                if (idx < 0)
                    continue;

                if (child.hasProperty(IDs::midiChannel))
                {
                    const int ch = juce::jlimit(0, 15, (int)child.getProperty(IDs::midiChannel));
                    if (ch == 9 && !isDrumTrackNodeForExport(child))
                    {
                        unassigned.push_back(child);
                        continue;
                    }
                    trackToMidiChannel[idx] = ch;
                    used[(size_t)ch] = true;
                }
                else
                {
                    unassigned.push_back(child);
                }
            }

            // Pass 2: Assign unassigned tracks, keeping drums on 9 and melodic tracks strictly != 9
            int melodicWrapIndex = 0;
            for (const auto& child : unassigned)
            {
                const int idx = (int)child.getProperty(IDs::index, -1);
                if (idx < 0)
                    continue;

                if (isDrumTrackNodeForExport(child))
                {
                    trackToMidiChannel[idx] = 9;
                    used[9] = true;
                    continue;
                }

                int chosen = -1;
                if (idx >= 0 && idx < 16 && idx != 9 && !used[(size_t)idx])
                {
                    chosen = idx;
                }
                else
                {
                    for (int c : kMelodicChannels)
                    {
                        if (!used[(size_t)c])
                        {
                            chosen = c;
                            break;
                        }
                    }
                }
                if (chosen < 0)
                    chosen = kMelodicChannels[melodicWrapIndex++ % 15];

                trackToMidiChannel[idx] = chosen;
                used[(size_t)chosen] = true;
            }

            return trackToMidiChannel;
        }
    }

    ProjectState::ProjectState()
        : projectTree(IDs::PROJECT), isDirty(false)
    {
        createDefaultProject();
        projectTree.addListener(this);
    }

    ProjectState::~ProjectState()
    {
        projectTree.removeListener(this);
    }

    void ProjectState::addStateListener(juce::ValueTree::Listener* listener)
    {
        if (listener == nullptr)
            return;

        externalStateListeners.addIfNotAlreadyThere(listener);
        projectTree.addListener(listener);
    }

    void ProjectState::removeStateListener(juce::ValueTree::Listener* listener)
    {
        if (listener == nullptr)
            return;

        externalStateListeners.removeFirstMatchingValue(listener);
        projectTree.removeListener(listener);
    }

    bool ProjectState::isAudioTrack(const juce::ValueTree& trackNode)
    {
        return trackNode.isValid()
            && trackNode.hasType(IDs::TRACK)
            && trackNode.getProperty(IDs::trackType).toString().equalsIgnoreCase("audio");
    }

    bool ProjectState::isTrackAudio(int trackIndex) const
    {
        auto mixerNode = projectTree.getChildWithName(IDs::MIXER);
        if (!mixerNode.isValid())
            return false;

        for (const auto& child : mixerNode)
        {
            if (child.hasType(IDs::TRACK) && (int)child.getProperty(IDs::index, -1) == trackIndex)
                return isAudioTrack(child);
        }
        return false;
    }

    int ProjectState::getAudioTrackId(int trackIndex) const
    {
        auto mixerNode = projectTree.getChildWithName(IDs::MIXER);
        if (!mixerNode.isValid())
            return -1;

        for (const auto& child : mixerNode)
        {
            if (child.hasType(IDs::TRACK) && (int)child.getProperty(IDs::index, -1) == trackIndex)
            {
                if (!isAudioTrack(child))
                    return -1;
                return (int)child.getProperty(IDs::audioTrackId, -1);
            }
        }
        return -1;
    }

    int ProjectState::getNextAudioTrackId() const
    {
        int maxId = 0;
        auto mixerNode = projectTree.getChildWithName(IDs::MIXER);
        if (mixerNode.isValid())
        {
            for (const auto& child : mixerNode)
            {
                if (isAudioTrack(child))
                    maxId = juce::jmax(maxId, (int)child.getProperty(IDs::audioTrackId, 0));
            }
        }
        return maxId + 1;
    }

    int ProjectState::allocateNextMelodicMidiChannel() const
    {
        static constexpr int kMelodicChannels[15] = {
            0, 1, 2, 3, 4, 5, 6, 7, 8, 10, 11, 12, 13, 14, 15
        };

        std::array<bool, 16> used {};
        int midiTrackCount = 0;
        auto mixerNode = projectTree.getChildWithName(IDs::MIXER);
        if (mixerNode.isValid())
        {
            for (const auto& child : mixerNode)
            {
                if (!child.hasType(IDs::TRACK) || isAudioTrack(child))
                    continue;

                ++midiTrackCount;
                int ch = -1;
                if (child.hasProperty(IDs::midiChannel))
                {
                    ch = juce::jlimit(0, 15, (int)child.getProperty(IDs::midiChannel));
                }
                else
                {
                    const int idx = (int)child.getProperty(IDs::index, -1);
                    if (idx >= 0 && idx < 16 && idx != 9)
                        ch = idx;
                }
                if (ch >= 0 && ch < 16)
                    used[(size_t)ch] = true;
            }
        }

        for (int c : kMelodicChannels)
        {
            if (!used[(size_t)c])
                return c;
        }

        return kMelodicChannels[midiTrackCount % 15];
    }

    void ProjectState::ensureMixerDefaults(juce::ValueTree& mixerNode)
    {
        if (!mixerNode.isValid() || !mixerNode.hasType(IDs::MIXER))
            return;

        if (!mixerNode.hasProperty(IDs::returnALevel))
            mixerNode.setProperty(IDs::returnALevel, 1.0f, nullptr);
        if (!mixerNode.hasProperty(IDs::returnAMuted))
            mixerNode.setProperty(IDs::returnAMuted, false, nullptr);
        if (!mixerNode.hasProperty(IDs::returnBLevel))
            mixerNode.setProperty(IDs::returnBLevel, 1.0f, nullptr);
        if (!mixerNode.hasProperty(IDs::returnBMuted))
            mixerNode.setProperty(IDs::returnBMuted, false, nullptr);
        if (!mixerNode.hasProperty(IDs::masterVolume))
            mixerNode.setProperty(IDs::masterVolume, 1.0f, nullptr);
        if (!mixerNode.hasProperty(IDs::masterMuted))
            mixerNode.setProperty(IDs::masterMuted, false, nullptr);
    }

    void ProjectState::ensureTrackDefaults(juce::ValueTree& trackNode)
    {
        if (!trackNode.isValid() || !trackNode.hasType(IDs::TRACK))
            return;

        if (!trackNode.hasProperty(IDs::trackType))
            trackNode.setProperty(IDs::trackType, "midi", nullptr);

        const bool audioTrack = isAudioTrack(trackNode);

        if (!trackNode.hasProperty(IDs::name))
            trackNode.setProperty(IDs::name,
                                  (audioTrack ? "Audio " : "Track ") + juce::String((int)trackNode.getProperty(IDs::index, 0) + 1),
                                  nullptr);
        if (!trackNode.hasProperty(IDs::volume))
            trackNode.setProperty(IDs::volume, 0.8f, nullptr);
        if (!trackNode.hasProperty(IDs::pan))
            trackNode.setProperty(IDs::pan, 0.0f, nullptr);
        if (!trackNode.hasProperty(IDs::stereoWidth))
            trackNode.setProperty(IDs::stereoWidth, 1.0f, nullptr);
        if (!trackNode.hasProperty(IDs::mute))
            trackNode.setProperty(IDs::mute, false, nullptr);
        if (!trackNode.hasProperty(IDs::solo))
            trackNode.setProperty(IDs::solo, false, nullptr);
        if (!trackNode.hasProperty(IDs::sendA))
            trackNode.setProperty(IDs::sendA, 0.0f, nullptr);
        if (!trackNode.hasProperty(IDs::sendB))
            trackNode.setProperty(IDs::sendB, 0.0f, nullptr);

        if (audioTrack)
        {
            if (!trackNode.hasProperty(IDs::audioTrackId) || (int)trackNode.getProperty(IDs::audioTrackId, 0) <= 0)
                trackNode.setProperty(IDs::audioTrackId, getNextAudioTrackId(), nullptr);
            if (!trackNode.hasProperty(IDs::inputChannel))
                trackNode.setProperty(IDs::inputChannel, 0, nullptr);
            if (!trackNode.hasProperty(IDs::stereoInput))
                trackNode.setProperty(IDs::stereoInput, false, nullptr);
            if (!trackNode.hasProperty(IDs::monitorMode))
                trackNode.setProperty(IDs::monitorMode, 1, nullptr); // 1 = Auto
            if (!trackNode.hasProperty(IDs::inputTrimDb))
                trackNode.setProperty(IDs::inputTrimDb, 0.0f, nullptr);
            if (!trackNode.hasProperty(IDs::gainTrimDb))
                trackNode.setProperty(IDs::gainTrimDb, 0.0f, nullptr);
            if (!trackNode.hasProperty(IDs::hpfMode))
                trackNode.setProperty(IDs::hpfMode, 0, nullptr); // 0 = Off
            if (!trackNode.hasProperty(IDs::hpfCutoffHz))
                trackNode.setProperty(IDs::hpfCutoffHz, 0.0f, nullptr); // 0 = legacy hpfMode
            if (!trackNode.hasProperty(IDs::lpfCutoffHz))
                trackNode.setProperty(IDs::lpfCutoffHz, 20000.0f, nullptr); // 20000 = bypass
            if (!trackNode.hasProperty(IDs::phaseInvert))
                trackNode.setProperty(IDs::phaseInvert, false, nullptr);
            if (!trackNode.hasProperty(IDs::armed))
                trackNode.setProperty(IDs::armed, false, nullptr);
            auto clipsNode = trackNode.getChildWithName(IDs::AUDIO_CLIPS);
            if (!clipsNode.isValid())
            {
                clipsNode = juce::ValueTree(IDs::AUDIO_CLIPS);
                trackNode.addChild(clipsNode, -1, nullptr);
            }
            for (int i = 0; i < clipsNode.getNumChildren(); ++i)
            {
                auto clipNode = clipsNode.getChild(i);
                if (!clipNode.hasType(IDs::AUDIO_CLIP))
                    continue;
                if (!clipNode.hasProperty(IDs::clipLoopEnabled))
                    clipNode.setProperty(IDs::clipLoopEnabled, false, nullptr);
                if (!clipNode.hasProperty(IDs::clipLoopStartFrac))
                    clipNode.setProperty(IDs::clipLoopStartFrac, 0.0f, nullptr);
                if (!clipNode.hasProperty(IDs::clipLoopEndFrac))
                    clipNode.setProperty(IDs::clipLoopEndFrac, 1.0f, nullptr);
                if (!clipNode.hasProperty(IDs::clipReverse))
                    clipNode.setProperty(IDs::clipReverse, false, nullptr);
            }
            return;
        }

        // Default instrument (MIDI tracks only)
        if (!trackNode.hasProperty(IDs::instrumentId))
            trackNode.setProperty(IDs::instrumentId, "default_sine", nullptr);

        // Default Synth parameter defaults
        if (!trackNode.hasProperty(IDs::defaultSynthWaveform))
            trackNode.setProperty(IDs::defaultSynthWaveform, 1, nullptr); // 1=Sine (matches UI combo ids)
        if (!trackNode.hasProperty(IDs::defaultSynthAttack))
            trackNode.setProperty(IDs::defaultSynthAttack, 0.001f, nullptr);
        if (!trackNode.hasProperty(IDs::defaultSynthDecay))
            trackNode.setProperty(IDs::defaultSynthDecay, 0.0f, nullptr);
        if (!trackNode.hasProperty(IDs::defaultSynthSustain))
            trackNode.setProperty(IDs::defaultSynthSustain, 1.0f, nullptr);
        if (!trackNode.hasProperty(IDs::defaultSynthRelease))
            trackNode.setProperty(IDs::defaultSynthRelease, 0.2f, nullptr);
        if (!trackNode.hasProperty(IDs::defaultSynthCutoff))
            trackNode.setProperty(IDs::defaultSynthCutoff, 16000.0f, nullptr);
        if (!trackNode.hasProperty(IDs::defaultSynthCutoffVelocityDelta))
            trackNode.setProperty(IDs::defaultSynthCutoffVelocityDelta, 0.0f, nullptr);
        if (!trackNode.hasProperty(IDs::defaultSynthLfoRate))
            trackNode.setProperty(IDs::defaultSynthLfoRate, 5.0f, nullptr);
        if (!trackNode.hasProperty(IDs::defaultSynthLfoDepth))
            trackNode.setProperty(IDs::defaultSynthLfoDepth, 0.0f, nullptr);
    }

    void ProjectState::createDefaultProject()
    {
        trackTakesByIndex.clear();
        projectTree.removeAllChildren(&undoManager);
        projectTree.removeAllProperties(&undoManager);
        
        projectTree.setProperty(IDs::version, "1.1.0", &undoManager);
        projectTree.setProperty(IDs::preferLiveMix, false, &undoManager);
        
        // Create Generation Node
        juce::ValueTree genNode(IDs::GENERATION);
        projectTree.addChild(genNode, -1, &undoManager);
        
        // Create Mixer Node
        juce::ValueTree mixerNode(IDs::MIXER);
        ensureMixerDefaults(mixerNode);
        projectTree.addChild(mixerNode, -1, &undoManager);
        
        // Create 4 default tracks
        for (int i = 0; i < 4; ++i)
        {
            juce::ValueTree trackNode(IDs::TRACK);
            trackNode.setProperty(IDs::index, i, nullptr);
            trackNode.setProperty(IDs::midiChannel, i, nullptr);
            ensureTrackDefaults(trackNode);
            mixerNode.addChild(trackNode, -1, &undoManager);
        }
        
        // Create Instruments Node
        juce::ValueTree instNode(IDs::INSTRUMENTS);
        projectTree.addChild(instNode, -1, &undoManager);
        
        // Create Notes Node (under Generation for now, or root?)
        // Let's put it at root for easier access, representing the "Arrangement"
        juce::ValueTree notesNode(IDs::NOTES);
        projectTree.addChild(notesNode, -1, &undoManager);

        // Create Expressive MIDI Events Node
        juce::ValueTree midiEventsNode(IDs::MIDI_EVENTS);
        projectTree.addChild(midiEventsNode, -1, &undoManager);
        
        // Create FX Chains Node
        juce::ValueTree fxChainsNode(IDs::FX_CHAINS);
        projectTree.addChild(fxChainsNode, -1, &undoManager);
        
        undoManager.clearUndoHistory();
        currentFile = juce::File();

        if (mixerNode.isValid())
            mixerNode.sendPropertyChangeMessage(IDs::mixerRevision);
    }

    void ProjectState::newProject()
    {
        createDefaultProject();
        isDirty = false;
    }

    bool ProjectState::loadProject(const juce::File& file)
    {
        auto xml = juce::parseXML(file);
        if (xml != nullptr && xml->hasTagName(IDs::PROJECT))
        {
            auto newTree = juce::ValueTree::fromXml(*xml);
            if (newTree.isValid())
            {
                // Detach external listeners from old tree, then reattach to the new tree.
                for (auto* l : externalStateListeners)
                    projectTree.removeListener(l);

                projectTree.removeListener(this);
                projectTree = newTree;
                projectTree.addListener(this);

                for (auto* l : externalStateListeners)
                    projectTree.addListener(l);

                // Ensure any newly-added properties exist for older projects
                auto mixerNode = projectTree.getChildWithName(IDs::MIXER);
                if (mixerNode.isValid())
                {
                    ensureMixerDefaults(mixerNode);
                    for (auto child : mixerNode)
                        if (child.hasType(IDs::TRACK))
                            ensureTrackDefaults(child);
                }

                // One-time migration: some older sessions stored note "channel" as 1-based track number
                // (Track 1 => 1) instead of our 0-based track index. Detect and fix safely.
                static const juce::Identifier legacyFixedId("legacyTrackChannelsFixed");
                if (! (bool) projectTree.getProperty(legacyFixedId, false))
                {
                    auto notesNode = projectTree.getChildWithName(IDs::NOTES);
                    auto mixerNode = projectTree.getChildWithName(IDs::MIXER);

                    int trackCount = 0;
                    if (mixerNode.isValid())
                    {
                        for (const auto& child : mixerNode)
                        {
                            if (child.hasType(IDs::TRACK) && !isAudioTrack(child))
                            {
                                int idx = (int)child.getProperty(IDs::index);
                                trackCount = juce::jmax(trackCount, idx + 1);
                            }
                        }
                    }

                    if (notesNode.isValid() && notesNode.getNumChildren() > 0 && trackCount > 0)
                    {
                        bool hasZero = false;
                        int minCh = 999;
                        int maxCh = -999;

                        for (const auto& note : notesNode)
                        {
                            if (!note.hasType(IDs::NOTE))
                                continue;
                            int ch = (int)note.getProperty(IDs::channel);
                            if (ch == 0) hasZero = true;
                            minCh = juce::jmin(minCh, ch);
                            maxCh = juce::jmax(maxCh, ch);
                        }

                        // Heuristic: if there are notes, none are on channel 0, and all channels are within 1..trackCount,
                        // treat it as legacy 1-based and shift down.
                        if (!hasZero && minCh >= 1 && maxCh <= trackCount)
                        {
                            for (int i = 0; i < notesNode.getNumChildren(); ++i)
                            {
                                auto note = notesNode.getChild(i);
                                if (!note.hasType(IDs::NOTE))
                                    continue;
                                int ch = (int)note.getProperty(IDs::channel);
                                note.setProperty(IDs::channel, juce::jmax(0, ch - 1), nullptr);
                            }
                            projectTree.setProperty(legacyFixedId, true, nullptr);
                        }
                    }
                }

                undoManager.clearUndoHistory();
                loadTakesFromValueTree();
                currentFile = file;
                if (mixerNode.isValid())
                    mixerNode.sendPropertyChangeMessage(IDs::mixerRevision);
                isDirty = false;
                return true;
            }
        }
        return false;
    }

    void ProjectState::syncTakesToValueTree()
    {
        auto existingTakes = projectTree.getChildWithName(IDs::TAKES);
        if (trackTakesByIndex.empty())
        {
            if (existingTakes.isValid())
                projectTree.removeChild(existingTakes, nullptr);
            return;
        }

        if (existingTakes.isValid())
            projectTree.removeChild(existingTakes, nullptr);

        juce::ValueTree takesNode(IDs::TAKES);
        for (const auto& [trackIdx, col] : trackTakesByIndex)
        {
            if (col.takes.empty())
                continue;

            juce::ValueTree takeTrackNode(IDs::TAKE_TRACK);
            takeTrackNode.setProperty(IDs::trackIndex, trackIdx, nullptr);
            takeTrackNode.setProperty(IDs::baseName, col.baseTrackName, nullptr);
            takeTrackNode.setProperty(IDs::displayName, col.displayTrackName, nullptr);
            takeTrackNode.setProperty(IDs::activeTakeNumber, col.activeTakeNumber, nullptr);

            for (const auto& take : col.takes)
            {
                juce::ValueTree takeItemNode(IDs::TAKE_ITEM);
                takeItemNode.setProperty(IDs::takeNumber, take.takeNumber, nullptr);
                takeItemNode.setProperty(IDs::takeId, take.takeId, nullptr);
                takeItemNode.setProperty(IDs::originalTrackName, take.originalTrackName, nullptr);
                takeItemNode.setProperty(IDs::midiSourceTrackIndex, take.midiSourceTrackIndex, nullptr);
                takeItemNode.setProperty(IDs::midiChannel, take.midiChannel, nullptr);
                takeItemNode.setProperty(IDs::midiProgram, take.midiProgram, nullptr);
                takeItemNode.setProperty(IDs::takeRating, take.rating, nullptr);

                for (const auto& nd : take.notes)
                {
                    juce::ValueTree noteNode(IDs::NOTE);
                    noteNode.setProperty(IDs::noteNumber, nd.noteNumber, nullptr);
                    noteNode.setProperty(IDs::start, nd.startBeats, nullptr);
                    noteNode.setProperty(IDs::length, nd.lengthBeats, nullptr);
                    noteNode.setProperty(IDs::velocity, nd.velocity, nullptr);
                    takeItemNode.addChild(noteNode, -1, nullptr);
                }

                takeTrackNode.addChild(takeItemNode, -1, nullptr);
            }

            takesNode.addChild(takeTrackNode, -1, nullptr);
        }

        if (takesNode.getNumChildren() > 0)
            projectTree.addChild(takesNode, -1, nullptr);
    }

    void ProjectState::loadTakesFromValueTree()
    {
        trackTakesByIndex.clear();

        auto takesNode = projectTree.getChildWithName(IDs::TAKES);
        if (!takesNode.isValid())
            return;

        for (const auto& takeTrackNode : takesNode)
        {
            if (!takeTrackNode.hasType(IDs::TAKE_TRACK))
                continue;

            const int trackIdx = (int)takeTrackNode.getProperty(IDs::trackIndex, -1);
            if (trackIdx < 0)
                continue;

            TrackTakeCollection col;
            col.baseTrackName = takeTrackNode.getProperty(IDs::baseName).toString();
            col.displayTrackName = takeTrackNode.getProperty(IDs::displayName).toString();
            if (col.displayTrackName.isEmpty())
            {
                if (auto trackNode = findTrackNode(trackIdx); trackNode.isValid())
                    col.displayTrackName = trackNode.getProperty(IDs::name).toString();
                if (col.displayTrackName.isEmpty())
                    col.displayTrackName = col.baseTrackName;
            }
            col.activeTakeNumber = (int)takeTrackNode.getProperty(IDs::activeTakeNumber, 1);

            for (const auto& takeItemNode : takeTrackNode)
            {
                if (!takeItemNode.hasType(IDs::TAKE_ITEM))
                    continue;

                TrackTakeData td;
                td.takeNumber = juce::jmax(1, (int)takeItemNode.getProperty(IDs::takeNumber, 1));
                td.takeId = takeItemNode.getProperty(IDs::takeId).toString();
                if (td.takeId.isEmpty())
                    td.takeId = "take_" + juce::String(td.takeNumber).paddedLeft('0', 3);
                td.originalTrackName = takeItemNode.getProperty(IDs::originalTrackName).toString();
                td.midiSourceTrackIndex = (int)takeItemNode.getProperty(IDs::midiSourceTrackIndex, -1);
                td.midiChannel = (int)takeItemNode.getProperty(IDs::midiChannel, -1);
                td.midiProgram = (int)takeItemNode.getProperty(IDs::midiProgram, -1);
                const int rawRating = (int)takeItemNode.getProperty(IDs::takeRating, 0);
                td.rating = (rawRating > 0) ? 1 : ((rawRating < 0) ? -1 : 0);

                for (const auto& noteNode : takeItemNode)
                {
                    if (!noteNode.hasType(IDs::NOTE))
                        continue;

                    TakeNoteData nd;
                    nd.noteNumber = (int)noteNode.getProperty(IDs::noteNumber, 60);
                    nd.startBeats = (double)noteNode.getProperty(IDs::start, 0.0);
                    nd.lengthBeats = juce::jmax(0.0, (double)noteNode.getProperty(IDs::length, 0.25));
                    nd.velocity = (int)noteNode.getProperty(IDs::velocity, 100);
                    td.notes.push_back(nd);
                }

                col.takes.push_back(std::move(td));
            }

            if (col.takes.empty())
                continue;

            std::stable_sort(col.takes.begin(), col.takes.end(),
                [](const TrackTakeData& a, const TrackTakeData& b) {
                    return a.takeNumber < b.takeNumber;
                });

            bool activeFound = false;
            for (const auto& tk : col.takes)
            {
                if (tk.takeNumber == col.activeTakeNumber)
                {
                    activeFound = true;
                    break;
                }
            }
            if (!activeFound)
                col.activeTakeNumber = col.takes.front().takeNumber;

            trackTakesByIndex[trackIdx] = std::move(col);
        }
    }

    bool ProjectState::saveProject(const juce::File& file)
    {
        syncTakesToValueTree();

        if (auto xml = projectTree.createXml())
        {
            if (xml->writeTo(file))
            {
                currentFile = file;
                isDirty = false;
                return true;
            }
        }
        return false;
    }

    int ProjectState::collectAndCopy(const juce::File& projectFile)
    {
        auto projectDir = projectFile.getParentDirectory();
        auto baseName = projectFile.getFileNameWithoutExtension();
        auto filesDir = projectDir.getChildFile(baseName + "_files");
        
        // Create subfolder structure
        auto midiDir = filesDir.getChildFile("midi");
        auto audioDir = filesDir.getChildFile("audio");
        auto instrumentsDir = filesDir.getChildFile("instruments");
        auto soundfontsDir = filesDir.getChildFile("soundfonts");
        
        midiDir.createDirectory();
        audioDir.createDirectory();
        instrumentsDir.createDirectory();
        soundfontsDir.createDirectory();
        
        int filesCopied = 0;
        
        // Helper: copy a file to a destination directory and return the relative path
        auto copyAndRelativize = [&](const juce::String& absPath, const juce::File& destDir) -> juce::String
        {
            if (absPath.isEmpty()) return absPath;
            
            juce::File srcFile(absPath);
            if (!srcFile.existsAsFile()) return absPath; // Leave unchanged if missing
            
            auto destFile = destDir.getChildFile(srcFile.getFileName());
            
            // Skip if already collected (same file)
            if (destFile.existsAsFile() && destFile.getSize() == srcFile.getSize())
            {
                ++filesCopied;
                return destFile.getRelativePathFrom(projectDir);
            }
            
            if (srcFile.copyFileTo(destFile))
            {
                ++filesCopied;
                return destFile.getRelativePathFrom(projectDir);
            }
            
            return absPath; // Copy failed - leave original
        };
        
        // Collect GENERATION midiPath and audioPath
        auto genNode = projectTree.getChildWithName(IDs::GENERATION);
        if (genNode.isValid())
        {
            juce::String mp = genNode.getProperty(IDs::midiPath).toString();
            if (mp.isNotEmpty())
            {
                // Resolve if relative
                juce::File midiFile = juce::File::isAbsolutePath(mp) ? juce::File(mp) : projectDir.getChildFile(mp);
                if (midiFile.existsAsFile())
                    genNode.setProperty(IDs::midiPath, copyAndRelativize(midiFile.getFullPathName(), midiDir), nullptr);
            }
            
            juce::String ap = genNode.getProperty(IDs::audioPath).toString();
            if (ap.isNotEmpty())
            {
                juce::File audioFile = juce::File::isAbsolutePath(ap) ? juce::File(ap) : projectDir.getChildFile(ap);
                if (audioFile.existsAsFile())
                    genNode.setProperty(IDs::audioPath, copyAndRelativize(audioFile.getFullPathName(), audioDir), nullptr);
            }
        }
        
        // Collect TRACK instrument paths and Audio Track AUDIO_CLIP files
        auto mixerNode = projectTree.getChildWithName(IDs::MIXER);
        if (mixerNode.isValid())
        {
            auto recordingsDir = audioDir.getChildFile("recordings");
            bool recordingsDirCreated = false;
            std::map<juce::String, juce::String> collectedClipCanonToRel;
            std::map<juce::String, juce::String> clipDestNameToCanon;

            auto makeClipCanonKey = [](const juce::File& f) -> juce::String
            {
                auto target = f.isSymbolicLink() ? f.getLinkedTarget() : f;
                auto p = target.getFullPathName().replaceCharacter('\\', '/');
               #if JUCE_WINDOWS || JUCE_MAC
                p = p.toLowerCase();
               #endif
                return p;
            };

            const juce::File prevProjDir = (currentFile != juce::File())
                ? currentFile.getParentDirectory()
                : projectDir;

            for (auto child : mixerNode)
            {
                if (!child.hasType(IDs::TRACK)) continue;

                if (isAudioTrack(child))
                {
                    auto clipsNode = child.getChildWithName(IDs::AUDIO_CLIPS);
                    if (clipsNode.isValid())
                    {
                        for (auto clipNode : clipsNode)
                        {
                            if (!clipNode.hasType(IDs::AUDIO_CLIP))
                                continue;

                            const juce::String clipPathStr = clipNode.getProperty(IDs::path).toString().trim();
                            if (clipPathStr.isEmpty())
                                continue;

                            juce::File srcFile;
                            if (juce::File::isAbsolutePath(clipPathStr))
                            {
                                srcFile = juce::File(clipPathStr);
                            }
                            else
                            {
                                srcFile = projectDir.getChildFile(clipPathStr);
                                if (!srcFile.existsAsFile() && prevProjDir != projectDir)
                                    srcFile = prevProjDir.getChildFile(clipPathStr);
                            }

                            if (!srcFile.existsAsFile())
                                continue;

                            const juce::String canonKey = makeClipCanonKey(srcFile);
                            if (auto it = collectedClipCanonToRel.find(canonKey); it != collectedClipCanonToRel.end())
                            {
                                clipNode.setProperty(IDs::path, it->second, nullptr);
                                continue;
                            }

                            if (!recordingsDirCreated)
                            {
                                recordingsDir.createDirectory();
                                recordingsDirCreated = true;
                            }

                            const juce::String baseStem = srcFile.getFileNameWithoutExtension();
                            const juce::String ext = srcFile.getFileExtension();
                            juce::File destFile = recordingsDir.getChildFile(srcFile.getFileName());
                            int suffix = 1;
                            while (true)
                            {
                                const juce::String destKey = destFile.getFileName().toLowerCase();
                                auto usedIt = clipDestNameToCanon.find(destKey);
                                if (usedIt == clipDestNameToCanon.end() || usedIt->second == canonKey)
                                    break;
                                destFile = recordingsDir.getChildFile(baseStem + "_" + juce::String(suffix++) + ext);
                            }

                            bool ok = false;
                            if (makeClipCanonKey(destFile) == canonKey)
                            {
                                ok = true;
                            }
                            else if (srcFile.copyFileTo(destFile))
                            {
                                ok = true;
                                ++filesCopied;
                            }

                            if (ok)
                            {
                                const juce::String relPath = destFile.getRelativePathFrom(projectDir).replaceCharacter('\\', '/');
                                collectedClipCanonToRel.emplace(canonKey, relPath);
                                clipDestNameToCanon.emplace(destFile.getFileName().toLowerCase(), canonKey);
                                clipNode.setProperty(IDs::path, relPath, nullptr);
                            }
                        }
                    }
                    continue;
                }
                
                juce::String pathStr = child.getProperty(IDs::path).toString();
                if (pathStr.isNotEmpty())
                {
                    juce::File srcFile = juce::File::isAbsolutePath(pathStr) ? juce::File(pathStr) : projectDir.getChildFile(pathStr);
                    
                    // Route to appropriate subfolder based on extension
                    auto ext = srcFile.getFileExtension().toLowerCase();
                    juce::File destDir = instrumentsDir;
                    if (ext == ".sf2" || ext == ".sfz")
                        destDir = soundfontsDir;
                    
                    child.setProperty(IDs::path, copyAndRelativize(srcFile.getFullPathName(), destDir), nullptr);
                }
            }
        }
        
        // Collect INSTRUMENT paths
        auto instsNode = projectTree.getChildWithName(IDs::INSTRUMENTS);
        if (instsNode.isValid())
        {
            for (auto child : instsNode)
            {
                if (!child.hasType(IDs::INSTRUMENT)) continue;
                
                juce::String pathStr = child.getProperty(IDs::path).toString();
                if (pathStr.isNotEmpty())
                {
                    juce::File srcFile = juce::File::isAbsolutePath(pathStr) ? juce::File(pathStr) : projectDir.getChildFile(pathStr);
                    
                    auto ext = srcFile.getFileExtension().toLowerCase();
                    juce::File destDir = instrumentsDir;
                    if (ext == ".sf2" || ext == ".sfz")
                        destDir = soundfontsDir;
                    
                    child.setProperty(IDs::path, copyAndRelativize(srcFile.getFullPathName(), destDir), nullptr);
                }
            }
        }

        // Collect unique MPC_PADS sample files from EVERY <MIXER>/<TRACK>/<MPC_PADS> child
        // AND root <MPC_PADS> into <project>_files/audio/samples/, deduplicating across all tracks.
        {
            auto samplesDir = audioDir.getChildFile("samples");
            bool samplesDirCreated = false;
            std::map<juce::String, juce::String> collectedCanonicalToRel;
            std::map<juce::String, juce::String> destNameToCanonical;

            auto makeCanonKey = [](const juce::File& f) -> juce::String
            {
                auto target = f.isSymbolicLink() ? f.getLinkedTarget() : f;
                auto p = target.getFullPathName().replaceCharacter('\\', '/');
               #if JUCE_WINDOWS || JUCE_MAC
                p = p.toLowerCase();
               #endif
                return p;
            };

            const juce::File prevProjectDir = (currentFile != juce::File())
                ? currentFile.getParentDirectory()
                : projectDir;

            auto collectFromMpcPadsNode = [&](juce::ValueTree padsNode)
            {
                if (!padsNode.isValid())
                    return;

                for (auto child : padsNode)
                {
                    if (!child.hasType(IDs::PAD))
                        continue;

                    const juce::String samplePathStr = child.getProperty(IDs::samplePath).toString().trim();
                    if (samplePathStr.isEmpty())
                        continue;

                    juce::File srcFile;
                    if (juce::File::isAbsolutePath(samplePathStr))
                    {
                        srcFile = juce::File(samplePathStr);
                    }
                    else
                    {
                        srcFile = projectDir.getChildFile(samplePathStr);
                        if (!srcFile.existsAsFile() && prevProjectDir != projectDir)
                            srcFile = prevProjectDir.getChildFile(samplePathStr);
                    }

                    if (!srcFile.existsAsFile())
                        continue;

                    const juce::String canonKey = makeCanonKey(srcFile);
                    if (auto it = collectedCanonicalToRel.find(canonKey); it != collectedCanonicalToRel.end())
                    {
                        child.setProperty(IDs::samplePath, it->second, nullptr);
                        continue;
                    }

                    if (!samplesDirCreated)
                    {
                        samplesDir.createDirectory();
                        samplesDirCreated = true;
                    }

                    // Resolve destination filename without clobbering a distinct file of the same leaf name
                    const juce::String baseStem = srcFile.getFileNameWithoutExtension();
                    const juce::String ext = srcFile.getFileExtension();
                    juce::File destFile = samplesDir.getChildFile(srcFile.getFileName());
                    int suffix = 1;
                    while (true)
                    {
                        const juce::String destKey = destFile.getFileName().toLowerCase();
                        auto usedIt = destNameToCanonical.find(destKey);
                        if (usedIt == destNameToCanonical.end() || usedIt->second == canonKey)
                            break;
                        destFile = samplesDir.getChildFile(baseStem + "_" + juce::String(suffix++) + ext);
                    }

                    bool ok = false;
                    if (makeCanonKey(destFile) == canonKey)
                    {
                        ok = true;
                    }
                    else if (srcFile.copyFileTo(destFile))
                    {
                        ok = true;
                        ++filesCopied;
                    }

                    if (ok)
                    {
                        const juce::String relPath = destFile.getRelativePathFrom(projectDir).replaceCharacter('\\', '/');
                        collectedCanonicalToRel.emplace(canonKey, relPath);
                        destNameToCanonical.emplace(destFile.getFileName().toLowerCase(), canonKey);
                        child.setProperty(IDs::samplePath, relPath, nullptr);
                    }
                }
            };

            // 1. Per-track <MIXER>/<TRACK>/<MPC_PADS> children
            auto mixerForPads = projectTree.getChildWithName(IDs::MIXER);
            if (mixerForPads.isValid())
            {
                for (auto trackChild : mixerForPads)
                {
                    if (!trackChild.hasType(IDs::TRACK))
                        continue;
                    auto trackPads = trackChild.getChildWithName(IDs::MPC_PADS);
                    if (trackPads.isValid())
                        collectFromMpcPadsNode(trackPads);
                }
            }

            // 2. Root <MPC_PADS> mirror / legacy node
            auto mpcPadsNode = projectTree.getChildWithName(IDs::MPC_PADS);
            if (mpcPadsNode.isValid())
                collectFromMpcPadsNode(mpcPadsNode);
        }
        
        DBG("ProjectState::collectAndCopy - Collected " << filesCopied << " files into " << filesDir.getFullPathName());
        return filesCopied;
    }

    //==============================================================================
    // Accessors & Modifiers

    void ProjectState::setGenerationData(const juce::String& prompt, int bpm, const juce::String& key, const juce::String& genre)
    {
        auto genNode = projectTree.getChildWithName(IDs::GENERATION);
        if (genNode.isValid())
        {
            undoManager.beginNewTransaction("Update Generation Data");
            genNode.setProperty(IDs::prompt, prompt, &undoManager);
            genNode.setProperty(IDs::bpm, bpm, &undoManager);
            genNode.setProperty(IDs::key, key, &undoManager);
            genNode.setProperty(IDs::genre, genre, &undoManager);
        }
    }

    void ProjectState::setGeneratedFiles(const juce::String& midiPath, const juce::String& audioPath)
    {
        auto genNode = projectTree.getChildWithName(IDs::GENERATION);
        if (genNode.isValid())
        {
            undoManager.beginNewTransaction("Update Generated Files");
            genNode.setProperty(IDs::midiPath, midiPath, &undoManager);
            genNode.setProperty(IDs::audioPath, audioPath, &undoManager);
        }
    }

    void ProjectState::setGenerationBpm(double bpm, bool recordUndo)
    {
        const double safeBpm = (std::isfinite(bpm) && bpm > 0.0) ? bpm : 120.0;
        const double clampedBpm = juce::jlimit(30.0, 300.0, safeBpm);
        juce::UndoManager* um = recordUndo ? &undoManager : nullptr;

        auto genNode = projectTree.getChildWithName(IDs::GENERATION);
        if (!genNode.isValid())
        {
            genNode = juce::ValueTree(IDs::GENERATION);
            projectTree.addChild(genNode, -1, um);
        }

        if (recordUndo)
            undoManager.beginNewTransaction("Update BPM");

        genNode.setProperty(IDs::bpm, clampedBpm, um);
    }

    double ProjectState::getGenerationBpm(double fallbackBpm) const noexcept
    {
        const double safeFallback = juce::jlimit(30.0, 300.0,
            (std::isfinite(fallbackBpm) && fallbackBpm > 0.0) ? fallbackBpm : 120.0);

        const auto genNode = projectTree.getChildWithName(IDs::GENERATION);
        if (genNode.isValid() && genNode.hasProperty(IDs::bpm))
        {
            const double storedBpm = (double)genNode.getProperty(IDs::bpm);
            if (std::isfinite(storedBpm) && storedBpm > 20.0 && storedBpm <= 320.0)
                return storedBpm;
        }

        return safeFallback;
    }

    void ProjectState::setPreferLiveMix(bool preferLive)
    {
        projectTree.setProperty(IDs::preferLiveMix, preferLive, nullptr);
    }

    bool ProjectState::getPreferLiveMix() const
    {
        return (bool)projectTree.getProperty(IDs::preferLiveMix, false);
    }

    juce::ValueTree ProjectState::getMixerNode()
    {
        return projectTree.getChildWithName(IDs::MIXER);
    }

    juce::ValueTree ProjectState::findTrackNode(int index) const
    {
        auto mixerNode = projectTree.getChildWithName(IDs::MIXER);
        if (!mixerNode.isValid()) return {};

        for (auto child : mixerNode)
        {
            if (child.hasType(IDs::TRACK) && (int)child.getProperty(IDs::index, -1) == index)
                return child;
        }
        return {};
    }

    juce::ValueTree ProjectState::getTrackNode(int index)
    {
        auto mixerNode = getMixerNode();
        if (!mixerNode.isValid()) return {};

        // Find track with index
        for (auto child : mixerNode)
        {
            if (child.hasType(IDs::TRACK) && (int)child.getProperty(IDs::index) == index)
                return child;
        }

        // Create if not exists
        juce::ValueTree trackNode(IDs::TRACK);
        trackNode.setProperty(IDs::index, index, nullptr);
        ensureTrackDefaults(trackNode);
        mixerNode.addChild(trackNode, -1, &undoManager);
        return trackNode;
    }
    
    juce::ValueTree ProjectState::getInstrumentsNode()
    {
        auto node = projectTree.getChildWithName(IDs::INSTRUMENTS);
        if (!node.isValid())
        {
            node = juce::ValueTree(IDs::INSTRUMENTS);
            projectTree.addChild(node, -1, &undoManager);
        }
        return node;
    }
    
    juce::ValueTree ProjectState::getFXChainsNode()
    {
        auto node = projectTree.getChildWithName(IDs::FX_CHAINS);
        if (!node.isValid())
        {
            node = juce::ValueTree(IDs::FX_CHAINS);
            projectTree.addChild(node, -1, &undoManager);
        }
        return node;
    }

    juce::ValueTree ProjectState::getMpcPadsNode()
    {
        auto node = projectTree.getChildWithName(IDs::MPC_PADS);
        if (!node.isValid())
        {
            node = juce::ValueTree(IDs::MPC_PADS);
            projectTree.addChild(node, -1, nullptr);
        }
        return node;
    }

    juce::ValueTree ProjectState::getAgentChatNode()
    {
        auto node = projectTree.getChildWithName(IDs::AGENT_CHAT);
        if (!node.isValid())
        {
            node = juce::ValueTree(IDs::AGENT_CHAT);
            projectTree.addChild(node, -1, nullptr);
        }
        return node;
    }

    void ProjectState::setTrackVolume(int trackIndex, float volume)
    {
        auto track = getTrackNode(trackIndex);
        if (track.isValid())
        {
            // Don't start a new transaction for continuous updates like sliders, 
            // usually handled by the UI calling beginNewTransaction on mouse down.
            // For now, we'll just set it.
            track.setProperty(IDs::volume, juce::jlimit(0.0f, kMaxLinearGain, volume), &undoManager);
        }
    }

    void ProjectState::setTrackPan(int trackIndex, float pan)
    {
        auto track = getTrackNode(trackIndex);
        if (track.isValid())
            track.setProperty(IDs::pan, pan, &undoManager);
    }

    void ProjectState::setTrackMute(int trackIndex, bool mute)
    {
        auto track = getTrackNode(trackIndex);
        if (track.isValid())
        {
            undoManager.beginNewTransaction("Toggle Mute");
            track.setProperty(IDs::mute, mute, &undoManager);
        }
    }

    void ProjectState::setTrackSolo(int trackIndex, bool solo)
    {
        auto track = getTrackNode(trackIndex);
        if (track.isValid())
        {
            undoManager.beginNewTransaction("Toggle Solo");
            track.setProperty(IDs::solo, solo, &undoManager);
        }
    }

    void ProjectState::setTrackStereoWidth(int trackIndex, float width)
    {
        auto mixer = getMixerNode();
        auto track = mixer.getChildWithProperty(IDs::index, trackIndex);
        if (track.isValid())
        {
            track.setProperty(IDs::stereoWidth, juce::jlimit(0.0f, 2.0f, width), &undoManager);
        }
    }

    void ProjectState::setTrackAuxSend(int trackIdx, int busIdx, float level)
    {
        if (busIdx != 0 && busIdx != 1)
            return;

        auto track = getTrackNode(trackIdx);
        if (track.isValid())
        {
            const auto& propId = (busIdx == 0) ? IDs::sendA : IDs::sendB;
            track.setProperty(propId, juce::jlimit(0.0f, 1.0f, level), &undoManager);
        }
    }

    float ProjectState::getTrackAuxSend(int trackIdx, int busIdx) const
    {
        if (busIdx != 0 && busIdx != 1)
            return 0.0f;

        auto track = findTrackNode(trackIdx);
        if (!track.isValid())
            return 0.0f;

        const auto& propId = (busIdx == 0) ? IDs::sendA : IDs::sendB;
        return juce::jlimit(0.0f, 1.0f, static_cast<float>(static_cast<double>(track.getProperty(propId, 0.0))));
    }

    void ProjectState::setAuxReturnLevel(int busIdx, float linearGain)
    {
        if (busIdx != 0 && busIdx != 1)
            return;

        auto mixer = getMixerNode();
        if (mixer.isValid())
        {
            const auto& propId = (busIdx == 0) ? IDs::returnALevel : IDs::returnBLevel;
            mixer.setProperty(propId, juce::jlimit(0.0f, kMaxLinearGain, linearGain), &undoManager);
        }
    }

    float ProjectState::getAuxReturnLevel(int busIdx) const
    {
        if (busIdx != 0 && busIdx != 1)
            return 1.0f;

        auto mixer = projectTree.getChildWithName(IDs::MIXER);
        if (!mixer.isValid())
            return 1.0f;

        const auto& propId = (busIdx == 0) ? IDs::returnALevel : IDs::returnBLevel;
        return juce::jlimit(0.0f, kMaxLinearGain, static_cast<float>(static_cast<double>(mixer.getProperty(propId, 1.0))));
    }

    void ProjectState::setAuxReturnMuted(int busIdx, bool muted)
    {
        if (busIdx != 0 && busIdx != 1)
            return;

        auto mixer = getMixerNode();
        if (mixer.isValid())
        {
            undoManager.beginNewTransaction("Toggle Aux Return Mute");
            const auto& propId = (busIdx == 0) ? IDs::returnAMuted : IDs::returnBMuted;
            mixer.setProperty(propId, muted, &undoManager);
        }
    }

    bool ProjectState::isAuxReturnMuted(int busIdx) const
    {
        if (busIdx != 0 && busIdx != 1)
            return false;

        auto mixer = projectTree.getChildWithName(IDs::MIXER);
        if (!mixer.isValid())
            return false;

        const auto& propId = (busIdx == 0) ? IDs::returnAMuted : IDs::returnBMuted;
        return static_cast<bool>(mixer.getProperty(propId, false));
    }

    void ProjectState::setMasterVolume(float linearGain)
    {
        auto mixer = getMixerNode();
        if (mixer.isValid())
            mixer.setProperty(IDs::masterVolume, juce::jlimit(0.0f, kMaxLinearGain, linearGain), &undoManager);
    }

    float ProjectState::getMasterVolume() const
    {
        auto mixer = projectTree.getChildWithName(IDs::MIXER);
        if (!mixer.isValid())
            return 1.0f;

        return juce::jlimit(0.0f, kMaxLinearGain, static_cast<float>(static_cast<double>(mixer.getProperty(IDs::masterVolume, 1.0))));
    }

    void ProjectState::setMasterMuted(bool muted)
    {
        auto mixer = getMixerNode();
        if (mixer.isValid())
        {
            undoManager.beginNewTransaction("Toggle Master Mute");
            mixer.setProperty(IDs::masterMuted, muted, &undoManager);
        }
    }

    bool ProjectState::isMasterMuted() const
    {
        auto mixer = projectTree.getChildWithName(IDs::MIXER);
        if (!mixer.isValid())
            return false;

        return static_cast<bool>(mixer.getProperty(IDs::masterMuted, false));
    }

    //==============================================================================
    // Linear Audio Tracks & Audio Clips CRUD (UndoManager-backed)
    juce::ValueTree ProjectState::addMidiTrack(const juce::String& name,
                                               const juce::String& instrumentId,
                                               bool beginTransaction)
    {
        auto mixerNode = getMixerNode();
        if (!mixerNode.isValid())
        {
            mixerNode = juce::ValueTree(IDs::MIXER);
            projectTree.addChild(mixerNode, -1, &undoManager);
        }

        int nextTrackIndex = 0;
        for (const auto& child : mixerNode)
        {
            if (child.hasType(IDs::TRACK))
                nextTrackIndex = juce::jmax(nextTrackIndex, (int)child.getProperty(IDs::index, -1) + 1);
        }

        juce::ValueTree trackNode(IDs::TRACK);
        trackNode.setProperty(IDs::index, nextTrackIndex, nullptr);
        trackNode.setProperty(IDs::trackType, "midi", nullptr);
        const juce::String effectiveName = name.isNotEmpty() ? name : ("Track " + juce::String(nextTrackIndex + 1));
        trackNode.setProperty(IDs::name, effectiveName, nullptr);
        if (instrumentId.isNotEmpty())
            trackNode.setProperty(IDs::instrumentId, instrumentId, nullptr);
        const int assignedMidiChannel = isDrumTrackMetadata(effectiveName, instrumentId)
            ? 9
            : allocateNextMelodicMidiChannel();
        trackNode.setProperty(IDs::midiChannel, assignedMidiChannel, nullptr);
        ensureTrackDefaults(trackNode);

        if (beginTransaction)
            undoManager.beginNewTransaction("Add MIDI Track");
        mixerNode.addChild(trackNode, -1, &undoManager);
        return trackNode;
    }

    namespace
    {
        void writePadPropertiesToTree(juce::ValueTree& padTree,
                                      int padIndex,
                                      const mmg::MpcPadConfig& cfg,
                                      juce::UndoManager* um)
        {
            padTree.setProperty(IDs::index, padIndex, um);
            padTree.setProperty(IDs::name, cfg.name, um);
            padTree.setProperty(IDs::midiNote, cfg.midiNote, um);
            padTree.setProperty(IDs::keyCode, cfg.keyCode, um);
            padTree.setProperty(IDs::sourceType, (int)cfg.sourceType, um);
            padTree.setProperty(IDs::samplePath, cfg.samplePath, um);
            padTree.setProperty(IDs::instrumentId, cfg.instrumentId, um);
            padTree.setProperty(IDs::rootNote, cfg.rootNote, um);
            padTree.setProperty(IDs::volume, cfg.volume, um);
            padTree.setProperty(IDs::pan, cfg.pan, um);
            padTree.setProperty(IDs::tune, cfg.tuneSemitones, um);
            padTree.setProperty(IDs::muteGroup, cfg.muteGroup, um);
            padTree.setProperty(IDs::playMode, (int)cfg.playMode, um);
            padTree.setProperty(IDs::polyphonyMode, (int)cfg.polyphonyMode, um);
            padTree.setProperty(IDs::padMuted, cfg.padMuted, um);
            padTree.setProperty(IDs::reverse, cfg.reverse, um);
            padTree.setProperty(IDs::sliceStartSample, (juce::int64)cfg.sliceStartSample, um);
            padTree.setProperty(IDs::sliceEndSample, (juce::int64)cfg.sliceEndSample, um);
            padTree.setProperty(IDs::sampleStartFrac, cfg.sampleStartFrac, um);
            padTree.setProperty(IDs::sampleEndFrac, cfg.sampleEndFrac, um);
            padTree.setProperty(IDs::attackMs, cfg.attackMs, um);
            padTree.setProperty(IDs::decayMs, cfg.decayMs, um);
            padTree.setProperty(IDs::releaseMs, cfg.releaseMs, um);
            padTree.setProperty(IDs::filterCutoffHz, cfg.filterCutoffHz, um);
            padTree.setProperty(IDs::muteTarget0, cfg.muteTargets[0], um);
            padTree.setProperty(IDs::muteTarget1, cfg.muteTargets[1], um);
            padTree.setProperty(IDs::muteTarget2, cfg.muteTargets[2], um);
            padTree.setProperty(IDs::muteTarget3, cfg.muteTargets[3], um);

            const float clampedGainDb = std::isfinite(cfg.gainDb)
                ? juce::jlimit(-24.0f, 24.0f, cfg.gainDb)
                : 0.0f;
            if (std::abs(clampedGainDb) > 1.0e-4f)
                padTree.setProperty(IDs::gainDb, clampedGainDb, um);
            else if (padTree.hasProperty(IDs::gainDb))
                padTree.removeProperty(IDs::gainDb, um);
        }

        void writeMpcPadsArrayToNode(juce::ValueTree& padsNode,
                                     const std::array<mmg::MpcPadConfig, 16>& padConfigs,
                                     juce::UndoManager* um)
        {
            for (int i = 0; i < 16; ++i)
            {
                juce::ValueTree existingPad;
                for (int c = 0; c < padsNode.getNumChildren(); ++c)
                {
                    auto child = padsNode.getChild(c);
                    if (child.hasType(IDs::PAD) && (int)child.getProperty(IDs::index, -1) == i)
                    {
                        existingPad = child;
                        break;
                    }
                }

                if (existingPad.isValid())
                {
                    writePadPropertiesToTree(existingPad, i, padConfigs[(size_t)i], um);
                }
                else
                {
                    juce::ValueTree created(IDs::PAD);
                    writePadPropertiesToTree(created, i, padConfigs[(size_t)i], nullptr);
                    padsNode.addChild(created, -1, um);
                }
            }
        }
    } // namespace

    void ProjectState::saveTrackMpcPads(int projectTrackIndex,
                                        const std::array<mmg::MpcPadConfig, 16>& padConfigs,
                                        const juce::String& kitName,
                                        const juce::String& kitPath,
                                        juce::UndoManager* um)
    {
        auto trackNode = findTrackNode(projectTrackIndex);
        if (!trackNode.isValid())
            return;

        const juce::String trimmedName = kitName.trim();
        if (trimmedName.isNotEmpty())
            trackNode.setProperty(IDs::mpcKitName, trimmedName, um);
        else if (trackNode.hasProperty(IDs::mpcKitName))
            trackNode.removeProperty(IDs::mpcKitName, um);

        const juce::String trimmedPath = kitPath.trim();
        if (trimmedPath.isNotEmpty())
            trackNode.setProperty(IDs::mpcKitPath, trimmedPath, um);
        else if (trackNode.hasProperty(IDs::mpcKitPath))
            trackNode.removeProperty(IDs::mpcKitPath, um);

        auto trackPadsNode = trackNode.getChildWithName(IDs::MPC_PADS);
        if (!trackPadsNode.isValid())
        {
            trackPadsNode = juce::ValueTree(IDs::MPC_PADS);
            writeMpcPadsArrayToNode(trackPadsNode, padConfigs, nullptr);
            trackNode.addChild(trackPadsNode, -1, um);
        }
        else
        {
            writeMpcPadsArrayToNode(trackPadsNode, padConfigs, um);
        }
    }

    bool ProjectState::commitMpcChopToPadsTransaction(const std::array<mmg::MpcPadConfig, 16>& padConfigs,
                                                      int playbackTrackAudioChannel,
                                                      const juce::String& trackMuteMasksCsv,
                                                      bool createNewSampleTrack,
                                                      const juce::String& sampleTrackName,
                                                      int& outProjectTrackIdx,
                                                      int& outAudioMidiChannel,
                                                      const juce::String& kitName,
                                                      const juce::String& kitPath)
    {
        const int requestedProjectTrackIdx = outProjectTrackIdx;
        outProjectTrackIdx = -1;
        outAudioMidiChannel = playbackTrackAudioChannel;

        undoManager.beginNewTransaction("Chop Stem to 16 Pads");

        juce::ValueTree targetTrackNode;
        if (createNewSampleTrack)
        {
            const juce::String resolvedTrackName = sampleTrackName.trim().isNotEmpty()
                ? sampleTrackName.trim()
                : juce::String("Sample: Chop");
            targetTrackNode = addMidiTrack(resolvedTrackName, "mpc_pads", false);
            if (!targetTrackNode.isValid())
                return false;

            outProjectTrackIdx = (int)targetTrackNode.getProperty(IDs::index, -1);
            outAudioMidiChannel = (int)targetTrackNode.getProperty(IDs::midiChannel, -1);
            if (outAudioMidiChannel < 0 || outAudioMidiChannel == 9)
            {
                outAudioMidiChannel = allocateNextMelodicMidiChannel();
                targetTrackNode.setProperty(IDs::midiChannel, outAudioMidiChannel, &undoManager);
            }
        }
        else
        {
            if (requestedProjectTrackIdx >= 0)
                targetTrackNode = findTrackNode(requestedProjectTrackIdx);

            if (!targetTrackNode.isValid() && playbackTrackAudioChannel >= 0)
            {
                auto mixerNode = getMixerNode();
                if (mixerNode.isValid())
                {
                    juce::ValueTree fallbackMatch;
                    for (auto child : mixerNode)
                    {
                        if (!child.hasType(IDs::TRACK) || isAudioTrack(child))
                            continue;
                        if ((int)child.getProperty(IDs::midiChannel, -1) == playbackTrackAudioChannel)
                        {
                            if (child.getProperty(IDs::instrumentId).toString().equalsIgnoreCase("mpc_pads"))
                            {
                                targetTrackNode = child;
                                break;
                            }
                            if (!fallbackMatch.isValid())
                                fallbackMatch = child;
                        }
                    }
                    if (!targetTrackNode.isValid())
                        targetTrackNode = fallbackMatch;
                }
            }

            if (targetTrackNode.isValid())
                outProjectTrackIdx = (int)targetTrackNode.getProperty(IDs::index, -1);
        }

        const int effectivePlaybackTrack = (createNewSampleTrack && playbackTrackAudioChannel < 0)
            ? outAudioMidiChannel
            : playbackTrackAudioChannel;

        // Resolve kit display name (prefer explicit kitName; otherwise strip "Sample: " prefix from track name)
        juce::String effectiveKitName = kitName.trim();
        if (effectiveKitName.isEmpty() && sampleTrackName.trim().isNotEmpty())
        {
            effectiveKitName = sampleTrackName.trim();
            if (effectiveKitName.startsWithIgnoreCase("Sample:"))
                effectiveKitName = effectiveKitName.substring(7).trim();
        }
        const juce::String effectiveKitPath = kitPath.trim();

        // Store per-track <MPC_PADS> + kit metadata directly on the target <MIXER>/<TRACK> node
        if (targetTrackNode.isValid())
        {
            if (effectiveKitName.isNotEmpty())
                targetTrackNode.setProperty(IDs::mpcKitName, effectiveKitName, &undoManager);
            if (effectiveKitPath.isNotEmpty())
                targetTrackNode.setProperty(IDs::mpcKitPath, effectiveKitPath, &undoManager);

            auto trackPadsNode = targetTrackNode.getChildWithName(IDs::MPC_PADS);
            if (!trackPadsNode.isValid())
            {
                trackPadsNode = juce::ValueTree(IDs::MPC_PADS);
                writeMpcPadsArrayToNode(trackPadsNode, padConfigs, nullptr);
                targetTrackNode.addChild(trackPadsNode, -1, &undoManager);
            }
            else
            {
                writeMpcPadsArrayToNode(trackPadsNode, padConfigs, &undoManager);
            }
        }

        // Keep root <MPC_PADS> updated with trackMuteMasks + active-track mirror (1-step Undo/Redo & legacy compat)
        auto padsNode = projectTree.getChildWithName(IDs::MPC_PADS);
        if (!padsNode.isValid())
        {
            padsNode = juce::ValueTree(IDs::MPC_PADS);
            projectTree.addChild(padsNode, -1, &undoManager);
        }

        padsNode.setProperty(IDs::playbackTrack, effectivePlaybackTrack, &undoManager);
        if (trackMuteMasksCsv.isNotEmpty() || padsNode.hasProperty(IDs::trackMuteMasks))
            padsNode.setProperty(IDs::trackMuteMasks, trackMuteMasksCsv, &undoManager);

        writeMpcPadsArrayToNode(padsNode, padConfigs, &undoManager);

        return true;
    }

    juce::ValueTree ProjectState::addAudioTrack(const juce::String& name,
                                                int inputChannelIndex,
                                                bool stereoInput)
    {
        auto mixerNode = getMixerNode();
        if (!mixerNode.isValid())
        {
            mixerNode = juce::ValueTree(IDs::MIXER);
            projectTree.addChild(mixerNode, -1, &undoManager);
        }

        int nextTrackIndex = 0;
        int audioCount = 0;
        for (const auto& child : mixerNode)
        {
            if (child.hasType(IDs::TRACK))
            {
                nextTrackIndex = juce::jmax(nextTrackIndex, (int)child.getProperty(IDs::index, -1) + 1);
                if (isAudioTrack(child))
                    ++audioCount;
            }
        }

        const int newAudioId = getNextAudioTrackId();
        juce::ValueTree trackNode(IDs::TRACK);
        trackNode.setProperty(IDs::index, nextTrackIndex, nullptr);
        trackNode.setProperty(IDs::trackType, "audio", nullptr);
        trackNode.setProperty(IDs::audioTrackId, newAudioId, nullptr);
        trackNode.setProperty(IDs::name, name.isNotEmpty() ? name : ("Audio " + juce::String(audioCount + 1)), nullptr);
        trackNode.setProperty(IDs::inputChannel, juce::jmax(0, inputChannelIndex), nullptr);
        trackNode.setProperty(IDs::stereoInput, stereoInput, nullptr);
        ensureTrackDefaults(trackNode);

        undoManager.beginNewTransaction("Add Audio Track");
        mixerNode.addChild(trackNode, -1, &undoManager);
        return trackNode;
    }

    bool ProjectState::removeTrack(int trackIndex)
    {
        auto mixerNode = getMixerNode();
        if (!mixerNode.isValid())
            return false;

        int totalTracks = 0;
        juce::ValueTree targetTrack;
        for (const auto& child : mixerNode)
        {
            if (child.hasType(IDs::TRACK))
            {
                ++totalTracks;
                if ((int)child.getProperty(IDs::index, -1) == trackIndex)
                    targetTrack = child;
            }
        }

        if (!targetTrack.isValid() || totalTracks <= 1)
            return false;

        const bool removedIsAudio = isAudioTrack(targetTrack);
        undoManager.beginNewTransaction(removedIsAudio ? "Delete Audio Track" : "Delete Track");

        // Clean up MIDI notes belonging to removed MIDI track & shift notes on higher indices
        auto notesNode = projectTree.getChildWithName(IDs::NOTES);
        if (notesNode.isValid())
        {
            for (int i = notesNode.getNumChildren() - 1; i >= 0; --i)
            {
                auto n = notesNode.getChild(i);
                if (!n.hasType(IDs::NOTE))
                    continue;
                const int ch = (int)n.getProperty(IDs::channel, 0);
                if (!removedIsAudio && ch == trackIndex)
                    notesNode.removeChild(i, &undoManager);
                else if (ch > trackIndex)
                    n.setProperty(IDs::channel, ch - 1, &undoManager);
            }
        }

        // Clean up expressive MIDI events belonging to removed MIDI track & shift higher indices
        auto midiEventsNode = projectTree.getChildWithName(IDs::MIDI_EVENTS);
        if (midiEventsNode.isValid())
        {
            for (int i = midiEventsNode.getNumChildren() - 1; i >= 0; --i)
            {
                auto ev = midiEventsNode.getChild(i);
                if (!ev.hasType(IDs::MIDI_EVENT))
                    continue;
                const int ch = (int)ev.getProperty(IDs::channel, 0);
                if (!removedIsAudio && ch == trackIndex)
                    midiEventsNode.removeChild(i, &undoManager);
                else if (ch > trackIndex)
                    ev.setProperty(IDs::channel, ch - 1, &undoManager);
            }
        }

        mixerNode.removeChild(targetTrack, &undoManager);

        // Re-index remaining tracks with index > trackIndex
        for (int i = 0; i < mixerNode.getNumChildren(); ++i)
        {
            auto child = mixerNode.getChild(i);
            if (!child.hasType(IDs::TRACK))
                continue;
            const int idx = (int)child.getProperty(IDs::index, -1);
            if (idx > trackIndex)
                child.setProperty(IDs::index, idx - 1, &undoManager);
        }

        // Keep multi-take storage aligned with re-indexed tracks
        if (!trackTakesByIndex.empty())
        {
            std::map<int, TrackTakeCollection> shiftedTakes;
            for (auto& [idx, col] : trackTakesByIndex)
            {
                if (idx == trackIndex)
                    continue;
                shiftedTakes[idx > trackIndex ? (idx - 1) : idx] = std::move(col);
            }
            trackTakesByIndex = std::move(shiftedTakes);
        }

        return true;
    }

    juce::ValueTree ProjectState::getAudioTrackNodeByAudioId(int audioTrackId) const
    {
        auto mixerNode = projectTree.getChildWithName(IDs::MIXER);
        if (!mixerNode.isValid())
            return {};

        for (const auto& child : mixerNode)
        {
            if (isAudioTrack(child) && (int)child.getProperty(IDs::audioTrackId, -1) == audioTrackId)
                return child;
        }
        return {};
    }

    juce::ValueTree ProjectState::getAudioClipsNode(juce::ValueTree trackNode)
    {
        if (!isAudioTrack(trackNode))
            return {};

        auto clipsNode = trackNode.getChildWithName(IDs::AUDIO_CLIPS);
        if (!clipsNode.isValid())
        {
            clipsNode = juce::ValueTree(IDs::AUDIO_CLIPS);
            trackNode.addChild(clipsNode, -1, nullptr);
        }
        return clipsNode;
    }

    juce::ValueTree ProjectState::findAudioClipNode(const juce::String& clipId) const
    {
        if (clipId.isEmpty())
            return {};

        auto mixerNode = projectTree.getChildWithName(IDs::MIXER);
        if (!mixerNode.isValid())
            return {};

        for (const auto& track : mixerNode)
        {
            if (!isAudioTrack(track))
                continue;
            auto clipsNode = track.getChildWithName(IDs::AUDIO_CLIPS);
            if (!clipsNode.isValid())
                continue;
            for (const auto& clip : clipsNode)
            {
                if (clip.hasType(IDs::AUDIO_CLIP) && clip.getProperty(IDs::clipId).toString() == clipId)
                    return clip;
            }
        }
        return {};
    }

    juce::ValueTree ProjectState::addAudioClip(int trackIndex,
                                               const juce::String& clipId,
                                               const juce::String& name,
                                               const juce::String& filePath,
                                               double startBeats,
                                               double recordedBpm,
                                               double sourceOffsetSeconds,
                                               double durationSeconds,
                                               float gainDb,
                                               double fadeInSeconds,
                                               double fadeOutSeconds,
                                               bool clipMuted,
                                               uint32_t colour,
                                               bool beginTransaction)
    {
        auto trackNode = findTrackNode(trackIndex);
        if (!isAudioTrack(trackNode))
            return {};

        auto clipsNode = getAudioClipsNode(trackNode);
        if (!clipsNode.isValid())
            return {};

        const juce::String effectiveId = clipId.isNotEmpty() ? clipId : juce::Uuid().toString();
        juce::ValueTree clipNode(IDs::AUDIO_CLIP);
        clipNode.setProperty(IDs::clipId, effectiveId, nullptr);
        clipNode.setProperty(IDs::name, name, nullptr);
        clipNode.setProperty(IDs::path, filePath, nullptr);
        clipNode.setProperty(IDs::startBeats, juce::jmax(0.0, startBeats), nullptr);
        clipNode.setProperty(IDs::recordedBpm, recordedBpm > 0.0 ? recordedBpm : 120.0, nullptr);
        clipNode.setProperty(IDs::sourceOffsetSeconds, juce::jmax(0.0, sourceOffsetSeconds), nullptr);
        clipNode.setProperty(IDs::durationSeconds, juce::jmax(0.0, durationSeconds), nullptr);
        clipNode.setProperty(IDs::gainDb, juce::jlimit(-60.0f, 24.0f, gainDb), nullptr);
        clipNode.setProperty(IDs::fadeInSeconds, juce::jmax(0.0, fadeInSeconds), nullptr);
        clipNode.setProperty(IDs::fadeOutSeconds, juce::jmax(0.0, fadeOutSeconds), nullptr);
        clipNode.setProperty(IDs::clipMuted, clipMuted, nullptr);
        clipNode.setProperty(IDs::colour, static_cast<juce::int64>(colour), nullptr);
        clipNode.setProperty(IDs::clipLoopEnabled, false, nullptr);
        clipNode.setProperty(IDs::clipLoopStartFrac, 0.0f, nullptr);
        clipNode.setProperty(IDs::clipLoopEndFrac, 1.0f, nullptr);
        clipNode.setProperty(IDs::clipReverse, false, nullptr);

        if (beginTransaction)
            undoManager.beginNewTransaction("Add Audio Clip");
        clipsNode.addChild(clipNode, -1, &undoManager);
        return clipNode;
    }

    bool ProjectState::moveAudioClip(const juce::String& clipId, double newStartBeats, int newTrackIndex)
    {
        auto clipNode = findAudioClipNode(clipId);
        if (!clipNode.isValid())
            return false;

        juce::ValueTree dstClips;
        auto curParentClips = clipNode.getParent();
        if (newTrackIndex >= 0)
        {
            auto dstTrack = findTrackNode(newTrackIndex);
            if (!isAudioTrack(dstTrack))
                return false;
            dstClips = getAudioClipsNode(dstTrack);
            if (!dstClips.isValid())
                return false;
        }

        undoManager.beginNewTransaction("Move Audio Clip");
        clipNode.setProperty(IDs::startBeats, juce::jmax(0.0, newStartBeats), &undoManager);

        if (dstClips.isValid() && dstClips != curParentClips)
        {
            auto copy = clipNode.createCopy();
            curParentClips.removeChild(clipNode, &undoManager);
            dstClips.addChild(copy, -1, &undoManager);
        }
        return true;
    }

    bool ProjectState::trimAudioClip(const juce::String& clipId,
                                     double newStartBeats,
                                     double newSourceOffsetSeconds,
                                     double newDurationSeconds)
    {
        auto clipNode = findAudioClipNode(clipId);
        if (!clipNode.isValid())
            return false;

        const double safeDur = juce::jmax(0.0, newDurationSeconds);
        double fadeIn = juce::jlimit(0.0, safeDur, (double)clipNode.getProperty(IDs::fadeInSeconds, 0.0));
        double fadeOut = juce::jlimit(0.0, safeDur, (double)clipNode.getProperty(IDs::fadeOutSeconds, 0.0));
        if (fadeIn + fadeOut > safeDur)
            fadeOut = juce::jmax(0.0, safeDur - fadeIn);

        undoManager.beginNewTransaction("Trim Audio Clip");
        clipNode.setProperty(IDs::startBeats, juce::jmax(0.0, newStartBeats), &undoManager);
        clipNode.setProperty(IDs::sourceOffsetSeconds, juce::jmax(0.0, newSourceOffsetSeconds), &undoManager);
        clipNode.setProperty(IDs::durationSeconds, safeDur, &undoManager);
        clipNode.setProperty(IDs::fadeInSeconds, fadeIn, &undoManager);
        clipNode.setProperty(IDs::fadeOutSeconds, fadeOut, &undoManager);
        return true;
    }

    bool ProjectState::splitAudioClip(const juce::String& clipId, double splitBeat, double songBpm)
    {
        auto clipNode = findAudioClipNode(clipId);
        if (!clipNode.isValid())
            return false;

        auto clipsParent = clipNode.getParent();
        if (!clipsParent.isValid())
            return false;

        const double safeBpm = juce::jlimit(20.0, 320.0, songBpm > 0.0 ? songBpm : 120.0);
        const double secPerBeat = 60.0 / safeBpm;
        const double startBeats = (double)clipNode.getProperty(IDs::startBeats, 0.0);
        const double srcOffset = juce::jmax(0.0, (double)clipNode.getProperty(IDs::sourceOffsetSeconds, 0.0));
        const double duration = juce::jmax(0.0, (double)clipNode.getProperty(IDs::durationSeconds, 0.0));
        constexpr double minDur = 0.05;

        const double splitOffsetSec = (splitBeat - startBeats) * secPerBeat;
        const double rightDurSec = duration - splitOffsetSec;
        if (splitOffsetSec < minDur || rightDurSec < minDur)
            return false;

        const double leftFadeIn = juce::jlimit(0.0, splitOffsetSec, (double)clipNode.getProperty(IDs::fadeInSeconds, 0.0));
        const double rightFadeOut = juce::jlimit(0.0, rightDurSec, (double)clipNode.getProperty(IDs::fadeOutSeconds, 0.0));

        auto rightNode = clipNode.createCopy();
        rightNode.setProperty(IDs::clipId, juce::Uuid().toString(), nullptr);
        rightNode.setProperty(IDs::startBeats, splitBeat, nullptr);
        rightNode.setProperty(IDs::sourceOffsetSeconds, srcOffset + splitOffsetSec, nullptr);
        rightNode.setProperty(IDs::durationSeconds, rightDurSec, nullptr);
        rightNode.setProperty(IDs::fadeInSeconds, 0.0, nullptr);
        rightNode.setProperty(IDs::fadeOutSeconds, rightFadeOut, nullptr);

        undoManager.beginNewTransaction("Split Audio Clip");
        clipNode.setProperty(IDs::durationSeconds, splitOffsetSec, &undoManager);
        clipNode.setProperty(IDs::fadeInSeconds, leftFadeIn, &undoManager);
        clipNode.setProperty(IDs::fadeOutSeconds, 0.0, &undoManager);
        clipsParent.addChild(rightNode, -1, &undoManager);
        return true;
    }

    juce::ValueTree ProjectState::duplicateAudioClip(const juce::String& clipId, double newStartBeats)
    {
        auto clipNode = findAudioClipNode(clipId);
        if (!clipNode.isValid())
            return {};

        auto clipsParent = clipNode.getParent();
        if (!clipsParent.isValid())
            return {};

        auto dup = clipNode.createCopy();
        dup.setProperty(IDs::clipId, juce::Uuid().toString(), nullptr);
        dup.setProperty(IDs::startBeats, juce::jmax(0.0, newStartBeats), nullptr);

        undoManager.beginNewTransaction("Duplicate Audio Clip");
        clipsParent.addChild(dup, -1, &undoManager);
        return dup;
    }

    bool ProjectState::setAudioClipFades(const juce::String& clipId, double fadeInSeconds, double fadeOutSeconds)
    {
        auto clipNode = findAudioClipNode(clipId);
        if (!clipNode.isValid())
            return false;

        const double dur = juce::jmax(0.0, (double)clipNode.getProperty(IDs::durationSeconds, 0.0));
        double fi = juce::jmax(0.0, fadeInSeconds);
        double fo = juce::jmax(0.0, fadeOutSeconds);
        if (dur > 0.0)
        {
            fi = juce::jmin(fi, dur);
            fo = juce::jmin(fo, dur);
            if (fi + fo > dur)
                fo = juce::jmax(0.0, dur - fi);
        }

        undoManager.beginNewTransaction("Set Audio Clip Fades");
        clipNode.setProperty(IDs::fadeInSeconds, fi, &undoManager);
        clipNode.setProperty(IDs::fadeOutSeconds, fo, &undoManager);
        return true;
    }

    bool ProjectState::setAudioClipGain(const juce::String& clipId, float gainDb)
    {
        auto clipNode = findAudioClipNode(clipId);
        if (!clipNode.isValid())
            return false;

        undoManager.beginNewTransaction("Set Audio Clip Gain");
        clipNode.setProperty(IDs::gainDb, juce::jlimit(-60.0f, 24.0f, gainDb), &undoManager);
        return true;
    }

    bool ProjectState::setAudioClipMuted(const juce::String& clipId, bool muted)
    {
        auto clipNode = findAudioClipNode(clipId);
        if (!clipNode.isValid())
            return false;

        undoManager.beginNewTransaction("Toggle Audio Clip Mute");
        clipNode.setProperty(IDs::clipMuted, muted, &undoManager);
        return true;
    }

    bool ProjectState::deleteAudioClip(const juce::String& clipId)
    {
        auto clipNode = findAudioClipNode(clipId);
        if (!clipNode.isValid())
            return false;

        auto parent = clipNode.getParent();
        if (!parent.isValid())
            return false;

        undoManager.beginNewTransaction("Delete Audio Clip");
        parent.removeChild(clipNode, &undoManager);
        return true;
    }

    bool ProjectState::setAudioTrackParam(int trackIndex, const juce::Identifier& property, const juce::var& value)
    {
        auto mixerNode = getMixerNode();
        if (!mixerNode.isValid())
            return false;

        for (auto child : mixerNode)
        {
            if (isAudioTrack(child) && (int)child.getProperty(IDs::index, -1) == trackIndex)
            {
                undoManager.beginNewTransaction("Update Audio Track Parameter");
                child.setProperty(property, value, &undoManager);
                return true;
            }
        }
        return false;
    }

    namespace
    {
        inline float sanitizeAudioTrackGainTrimDb(float trimDb) noexcept
        {
            return std::isfinite(trimDb) ? juce::jlimit(-24.0f, 24.0f, trimDb) : 0.0f;
        }

        inline float sanitizeAudioTrackHpfHz(float hz) noexcept
        {
            if (!std::isfinite(hz) || hz <= 0.0f)
                return 0.0f;
            return juce::jlimit(20.0f, 2000.0f, hz);
        }

        inline float sanitizeAudioTrackLpfHz(float hz) noexcept
        {
            if (!std::isfinite(hz))
                return 20000.0f;
            return juce::jlimit(400.0f, 20000.0f, hz);
        }

        inline void sanitizeAudioClipLoopletFracs(float& startFrac, float& endFrac) noexcept
        {
            startFrac = std::isfinite(startFrac) ? juce::jlimit(0.0f, 0.99f, startFrac) : 0.0f;
            endFrac = std::isfinite(endFrac) ? juce::jlimit(0.01f, 1.0f, endFrac) : 1.0f;
            if (endFrac <= startFrac + 0.005f)
            {
                endFrac = juce::jmin(1.0f, startFrac + 0.01f);
                if (endFrac <= startFrac + 0.005f)
                {
                    startFrac = 0.0f;
                    endFrac = 1.0f;
                }
            }
        }

        juce::ValueTree findClipNodeOnAudioTrack(const juce::ValueTree& trackNode, const juce::String& clipId)
        {
            if (!ProjectState::isAudioTrack(trackNode) || clipId.isEmpty())
                return {};
            auto clipsNode = trackNode.getChildWithName(IDs::AUDIO_CLIPS);
            if (!clipsNode.isValid())
                return {};
            for (const auto& clip : clipsNode)
            {
                if (clip.hasType(IDs::AUDIO_CLIP) && clip.getProperty(IDs::clipId).toString() == clipId)
                    return clip;
            }
            return {};
        }

        juce::ValueTree findClipNodeOnAudioTrackByIntId(const juce::ValueTree& trackNode, int clipId)
        {
            if (!ProjectState::isAudioTrack(trackNode) || clipId < 0)
                return {};
            auto clipsNode = trackNode.getChildWithName(IDs::AUDIO_CLIPS);
            if (!clipsNode.isValid())
                return {};
            const juce::String idStr(clipId);
            for (const auto& clip : clipsNode)
            {
                if (clip.hasType(IDs::AUDIO_CLIP) && clip.getProperty(IDs::clipId).toString() == idStr)
                    return clip;
            }
            int audioClipIdx = 0;
            for (int i = 0; i < clipsNode.getNumChildren(); ++i)
            {
                auto clip = clipsNode.getChild(i);
                if (!clip.hasType(IDs::AUDIO_CLIP))
                    continue;
                if (audioClipIdx == clipId)
                    return clip;
                ++audioClipIdx;
            }
            return {};
        }
    }

    void ProjectState::setAudioTrackGainTrimDb(int trackIndex, float trimDb, bool useUndo)
    {
        auto track = findTrackNode(trackIndex);
        if (!isAudioTrack(track))
            return;

        const float clamped = sanitizeAudioTrackGainTrimDb(trimDb);
        juce::UndoManager* um = useUndo ? &undoManager : nullptr;
        if (useUndo)
            undoManager.beginNewTransaction("Set Audio Track Gain Trim");
        track.setProperty(IDs::gainTrimDb, clamped, um);
    }

    float ProjectState::getAudioTrackGainTrimDb(int trackIndex) const
    {
        auto track = findTrackNode(trackIndex);
        if (!isAudioTrack(track) || !track.hasProperty(IDs::gainTrimDb))
            return 0.0f;
        const float val = static_cast<float>(static_cast<double>(track.getProperty(IDs::gainTrimDb, 0.0f)));
        return sanitizeAudioTrackGainTrimDb(val);
    }

    void ProjectState::setAudioTrackFilterCutoffs(int trackIndex, float hpfHz, float lpfHz, bool useUndo)
    {
        auto track = findTrackNode(trackIndex);
        if (!isAudioTrack(track))
            return;

        const float safeHpf = sanitizeAudioTrackHpfHz(hpfHz);
        const float safeLpf = sanitizeAudioTrackLpfHz(lpfHz);
        juce::UndoManager* um = useUndo ? &undoManager : nullptr;
        if (useUndo)
            undoManager.beginNewTransaction("Set Audio Track Filter Cutoffs");
        track.setProperty(IDs::hpfCutoffHz, safeHpf, um);
        track.setProperty(IDs::lpfCutoffHz, safeLpf, um);
    }

    float ProjectState::getAudioTrackHpfCutoffHz(int trackIndex) const
    {
        auto track = findTrackNode(trackIndex);
        if (!isAudioTrack(track) || !track.hasProperty(IDs::hpfCutoffHz))
            return 0.0f;
        const float val = static_cast<float>(static_cast<double>(track.getProperty(IDs::hpfCutoffHz, 0.0f)));
        return sanitizeAudioTrackHpfHz(val);
    }

    float ProjectState::getAudioTrackLpfCutoffHz(int trackIndex) const
    {
        auto track = findTrackNode(trackIndex);
        if (!isAudioTrack(track) || !track.hasProperty(IDs::lpfCutoffHz))
            return 20000.0f;
        const float val = static_cast<float>(static_cast<double>(track.getProperty(IDs::lpfCutoffHz, 20000.0f)));
        return sanitizeAudioTrackLpfHz(val);
    }

    void ProjectState::setAudioClipLooplet(int trackIndex,
                                           int clipId,
                                           bool loopEnabled,
                                           float loopStartFrac,
                                           float loopEndFrac,
                                           bool reverse,
                                           bool useUndo)
    {
        auto track = findTrackNode(trackIndex);
        auto clipNode = findClipNodeOnAudioTrackByIntId(track, clipId);
        if (!clipNode.isValid())
            return;

        sanitizeAudioClipLoopletFracs(loopStartFrac, loopEndFrac);
        juce::UndoManager* um = useUndo ? &undoManager : nullptr;
        if (useUndo)
            undoManager.beginNewTransaction("Set Audio Clip Looplet");
        clipNode.setProperty(IDs::clipLoopEnabled, loopEnabled, um);
        clipNode.setProperty(IDs::clipLoopStartFrac, loopStartFrac, um);
        clipNode.setProperty(IDs::clipLoopEndFrac, loopEndFrac, um);
        clipNode.setProperty(IDs::clipReverse, reverse, um);
    }

    void ProjectState::setAudioClipLooplet(int trackIndex,
                                           const juce::String& clipId,
                                           bool loopEnabled,
                                           float loopStartFrac,
                                           float loopEndFrac,
                                           bool reverse,
                                           bool useUndo)
    {
        auto track = findTrackNode(trackIndex);
        auto clipNode = findClipNodeOnAudioTrack(track, clipId);
        if (!clipNode.isValid())
            clipNode = findAudioClipNode(clipId);
        if (!clipNode.isValid())
            return;

        sanitizeAudioClipLoopletFracs(loopStartFrac, loopEndFrac);
        juce::UndoManager* um = useUndo ? &undoManager : nullptr;
        if (useUndo)
            undoManager.beginNewTransaction("Set Audio Clip Looplet");
        clipNode.setProperty(IDs::clipLoopEnabled, loopEnabled, um);
        clipNode.setProperty(IDs::clipLoopStartFrac, loopStartFrac, um);
        clipNode.setProperty(IDs::clipLoopEndFrac, loopEndFrac, um);
        clipNode.setProperty(IDs::clipReverse, reverse, um);
    }

    bool ProjectState::setAudioClipLooplet(const juce::String& clipId,
                                           bool loopEnabled,
                                           float loopStartFrac,
                                           float loopEndFrac,
                                           bool reverse,
                                           bool useUndo)
    {
        auto clipNode = findAudioClipNode(clipId);
        if (!clipNode.isValid())
            return false;

        sanitizeAudioClipLoopletFracs(loopStartFrac, loopEndFrac);
        juce::UndoManager* um = useUndo ? &undoManager : nullptr;
        if (useUndo)
            undoManager.beginNewTransaction("Set Audio Clip Looplet");
        clipNode.setProperty(IDs::clipLoopEnabled, loopEnabled, um);
        clipNode.setProperty(IDs::clipLoopStartFrac, loopStartFrac, um);
        clipNode.setProperty(IDs::clipLoopEndFrac, loopEndFrac, um);
        clipNode.setProperty(IDs::clipReverse, reverse, um);
        return true;
    }

    bool ProjectState::getAudioClipLooplet(int trackIndex,
                                           int clipId,
                                           bool& outLoopEnabled,
                                           float& outLoopStartFrac,
                                           float& outLoopEndFrac,
                                           bool& outReverse) const
    {
        outLoopEnabled = false;
        outLoopStartFrac = 0.0f;
        outLoopEndFrac = 1.0f;
        outReverse = false;

        auto track = findTrackNode(trackIndex);
        auto clipNode = findClipNodeOnAudioTrackByIntId(track, clipId);
        if (!clipNode.isValid())
            return false;

        outLoopEnabled = (bool)clipNode.getProperty(IDs::clipLoopEnabled, false);
        outLoopStartFrac = static_cast<float>(static_cast<double>(clipNode.getProperty(IDs::clipLoopStartFrac, 0.0f)));
        outLoopEndFrac = static_cast<float>(static_cast<double>(clipNode.getProperty(IDs::clipLoopEndFrac, 1.0f)));
        sanitizeAudioClipLoopletFracs(outLoopStartFrac, outLoopEndFrac);
        outReverse = (bool)clipNode.getProperty(IDs::clipReverse, false);
        return true;
    }

    bool ProjectState::getAudioClipLooplet(const juce::String& clipId,
                                           bool& outLoopEnabled,
                                           float& outLoopStartFrac,
                                           float& outLoopEndFrac,
                                           bool& outReverse) const
    {
        outLoopEnabled = false;
        outLoopStartFrac = 0.0f;
        outLoopEndFrac = 1.0f;
        outReverse = false;

        auto clipNode = findAudioClipNode(clipId);
        if (!clipNode.isValid())
            return false;

        outLoopEnabled = (bool)clipNode.getProperty(IDs::clipLoopEnabled, false);
        outLoopStartFrac = static_cast<float>(static_cast<double>(clipNode.getProperty(IDs::clipLoopStartFrac, 0.0f)));
        outLoopEndFrac = static_cast<float>(static_cast<double>(clipNode.getProperty(IDs::clipLoopEndFrac, 1.0f)));
        sanitizeAudioClipLoopletFracs(outLoopStartFrac, outLoopEndFrac);
        outReverse = (bool)clipNode.getProperty(IDs::clipReverse, false);
        return true;
    }
    
    void ProjectState::setInstrument(int trackIndex, const juce::String& name, const juce::String& path)
    {
        auto instsNode = projectTree.getChildWithName(IDs::INSTRUMENTS);
        if (!instsNode.isValid()) return;
        
        // Find or create instrument node for this track
        juce::ValueTree instNode;
        for (auto child : instsNode)
        {
            if (child.hasType(IDs::INSTRUMENT) && (int)child.getProperty(IDs::index) == trackIndex)
            {
                instNode = child;
                break;
            }
        }
        
        if (!instNode.isValid())
        {
            instNode = juce::ValueTree(IDs::INSTRUMENT);
            instNode.setProperty(IDs::index, trackIndex, nullptr);
            instsNode.addChild(instNode, -1, &undoManager);
        }
        
        undoManager.beginNewTransaction("Change Instrument");
        instNode.setProperty(IDs::name, name, &undoManager);
        instNode.setProperty(IDs::path, path, &undoManager);
    }

    //==============================================================================
    // Hosted Plugin State Persistence (Slice 10B VST3)
    void ProjectState::setTrackPluginStateBase64(int trackIndex,
                                                 const juce::String& base64State,
                                                 const juce::String& pluginFormat)
    {
        if (trackIndex < 0)
            return;

        auto track = getTrackNode(trackIndex);
        if (!track.isValid())
            return;

        const juce::String effectiveFormat = pluginFormat.trim().isNotEmpty()
            ? pluginFormat.trim()
            : juce::String("VST3");

        track.setProperty(IDs::pluginStateBase64, base64State, nullptr);
        track.setProperty(IDs::pluginFormat, effectiveFormat, nullptr);
    }

    juce::String ProjectState::getTrackPluginStateBase64(int trackIndex) const
    {
        auto track = findTrackNode(trackIndex);
        if (!track.isValid())
            return {};
        return track.getProperty(IDs::pluginStateBase64).toString();
    }

    juce::String ProjectState::getTrackPluginFormat(int trackIndex) const
    {
        auto track = findTrackNode(trackIndex);
        if (!track.isValid())
            return {};
        return track.getProperty(IDs::pluginFormat).toString();
    }

    void ProjectState::clearTrackPluginState(int trackIndex)
    {
        auto track = findTrackNode(trackIndex);
        if (!track.isValid())
            return;
        track.removeProperty(IDs::pluginStateBase64, nullptr);
        track.removeProperty(IDs::pluginFormat, nullptr);
    }

    //==============================================================================
    // Apollo Studio Synth Macro Persistence (Slice 10D-2; absent property = preset default)
    const std::array<juce::Identifier, 8>& ProjectState::getSynthMacroPropertyIds()
    {
        static const std::array<juce::Identifier, 8> kMacroIds = {
            IDs::synthMacroTone,
            IDs::synthMacroResonance,
            IDs::synthMacroDrive,
            IDs::synthMacroAttack,
            IDs::synthMacroRelease,
            IDs::synthMacroGlide,
            IDs::synthMacroBreath,
            IDs::synthMacroSpace
        };
        return kMacroIds;
    }

    bool ProjectState::isSynthMacroProperty(const juce::Identifier& property)
    {
        for (const auto& id : getSynthMacroPropertyIds())
        {
            if (property == id)
                return true;
        }
        return property == IDs::synthMacroSource
            || property == IDs::synthMacroAiBaseline
            || property == IDs::synthUserPresetId;
    }

    void ProjectState::setTrackSynthMacro(int trackIndex, int macroIndex, float value01, bool useUndo)
    {
        if (trackIndex < 0 || macroIndex < 0 || macroIndex >= 8)
            return;

        auto track = getTrackNode(trackIndex);
        if (!track.isValid() || isAudioTrack(track))
            return;

        const float sanitized = std::isfinite(value01) ? juce::jlimit(0.0f, 1.0f, value01) : 0.5f;
        const auto& propId = getSynthMacroPropertyIds()[(size_t)macroIndex];

        juce::UndoManager* um = useUndo ? &undoManager : nullptr;
        if (useUndo)
            undoManager.beginNewTransaction("Set Synth Macro");

        track.setProperty(propId, sanitized, um);
        if (!track.hasProperty(IDs::synthMacroSource)
            || track.getProperty(IDs::synthMacroSource).toString().trim().isEmpty())
        {
            track.setProperty(IDs::synthMacroSource, "user", um);
        }
    }

    bool ProjectState::hasTrackSynthMacro(int trackIndex, int macroIndex) const
    {
        if (trackIndex < 0 || macroIndex < 0 || macroIndex >= 8)
            return false;

        auto track = findTrackNode(trackIndex);
        if (!track.isValid() || isAudioTrack(track))
            return false;

        return track.hasProperty(getSynthMacroPropertyIds()[(size_t)macroIndex]);
    }

    float ProjectState::getTrackSynthMacro(int trackIndex, int macroIndex, float defaultValue) const
    {
        if (trackIndex < 0 || macroIndex < 0 || macroIndex >= 8)
            return defaultValue;

        auto track = findTrackNode(trackIndex);
        if (!track.isValid() || isAudioTrack(track))
            return defaultValue;

        const auto& propId = getSynthMacroPropertyIds()[(size_t)macroIndex];
        if (!track.hasProperty(propId))
            return defaultValue;

        const float val = static_cast<float>(static_cast<double>(track.getProperty(propId)));
        if (!std::isfinite(val))
            return defaultValue;

        return juce::jlimit(0.0f, 1.0f, val);
    }

    void ProjectState::clearTrackSynthMacros(int trackIndex, bool useUndo)
    {
        auto track = findTrackNode(trackIndex);
        if (!track.isValid() || isAudioTrack(track))
            return;

        bool anyPresent = track.hasProperty(IDs::synthMacroSource)
            || track.hasProperty(IDs::synthUserPresetId);
        if (!anyPresent)
        {
            for (const auto& propId : getSynthMacroPropertyIds())
            {
                if (track.hasProperty(propId))
                {
                    anyPresent = true;
                    break;
                }
            }
        }
        if (!anyPresent)
            return;

        juce::UndoManager* um = useUndo ? &undoManager : nullptr;
        if (useUndo)
            undoManager.beginNewTransaction("Reset Synth Macros");

        for (const auto& propId : getSynthMacroPropertyIds())
        {
            if (track.hasProperty(propId))
                track.removeProperty(propId, um);
        }
        if (track.hasProperty(IDs::synthMacroSource))
            track.removeProperty(IDs::synthMacroSource, um);
        if (track.hasProperty(IDs::synthUserPresetId))
            track.removeProperty(IDs::synthUserPresetId, um);
    }

    bool ProjectState::hasAnyTrackSynthMacros(int trackIndex) const
    {
        auto track = findTrackNode(trackIndex);
        if (!track.isValid() || isAudioTrack(track))
            return false;

        for (const auto& propId : getSynthMacroPropertyIds())
        {
            if (track.hasProperty(propId))
                return true;
        }
        return false;
    }

    void ProjectState::setTrackSynthDeepParamsJson(int trackIndex, const juce::String& jsonStr, bool useUndo)
    {
        if (trackIndex < 0)
            return;

        const juce::String trimmed = jsonStr.trim();
        auto track = trimmed.isEmpty() ? findTrackNode(trackIndex) : getTrackNode(trackIndex);
        if (!track.isValid() || isAudioTrack(track))
            return;

        juce::UndoManager* um = useUndo ? &undoManager : nullptr;

        if (trimmed.isEmpty())
        {
            if (!track.hasProperty(IDs::synthDeepParamsJson))
                return;

            if (useUndo)
                undoManager.beginNewTransaction("Reset Synth Deep Params");
            track.removeProperty(IDs::synthDeepParamsJson, um);
            return;
        }

        if (track.hasProperty(IDs::synthDeepParamsJson)
            && track.getProperty(IDs::synthDeepParamsJson).toString() == trimmed)
        {
            return;
        }

        if (useUndo)
            undoManager.beginNewTransaction("Set Synth Deep Params");
        track.setProperty(IDs::synthDeepParamsJson, trimmed, um);
    }

    juce::String ProjectState::getTrackSynthDeepParamsJson(int trackIndex) const
    {
        if (trackIndex < 0)
            return {};

        auto track = findTrackNode(trackIndex);
        if (!track.isValid() || isAudioTrack(track) || !track.hasProperty(IDs::synthDeepParamsJson))
            return {};

        return track.getProperty(IDs::synthDeepParamsJson).toString();
    }

    void ProjectState::setTrackHybridInstrumentJson(int trackIndex, const juce::String& jsonStr, bool useUndo)
    {
        if (trackIndex < 0)
            return;

        const juce::String trimmed = jsonStr.trim();
        auto track = trimmed.isEmpty() ? findTrackNode(trackIndex) : getTrackNode(trackIndex);
        if (!track.isValid() || isAudioTrack(track))
            return;

        juce::UndoManager* um = useUndo ? &undoManager : nullptr;

        if (trimmed.isEmpty())
        {
            if (!track.hasProperty(IDs::hybridInstrumentJson))
                return;

            if (useUndo)
                undoManager.beginNewTransaction("Clear Hybrid Instrument");
            track.removeProperty(IDs::hybridInstrumentJson, um);
            return;
        }

        if (track.hasProperty(IDs::hybridInstrumentJson)
            && track.getProperty(IDs::hybridInstrumentJson).toString() == trimmed)
        {
            return;
        }

        if (useUndo)
            undoManager.beginNewTransaction("Update Hybrid Instrument");
        track.setProperty(IDs::hybridInstrumentJson, trimmed, um);
    }

    juce::String ProjectState::getTrackHybridInstrumentJson(int trackIndex) const
    {
        if (trackIndex < 0)
            return {};

        auto track = findTrackNode(trackIndex);
        if (!track.isValid() || isAudioTrack(track) || !track.hasProperty(IDs::hybridInstrumentJson))
            return {};

        return track.getProperty(IDs::hybridInstrumentJson).toString();
    }

    void ProjectState::setTrackDefaultSynthControl(int trackIndex,
                                                   const juce::Identifier& propId,
                                                   const juce::var& val,
                                                   bool useUndo)
    {
        if (trackIndex < 0)
            return;

        const bool isAllowedProp =
               propId == IDs::defaultSynthWaveform
            || propId == IDs::defaultSynthAttack
            || propId == IDs::defaultSynthDecay
            || propId == IDs::defaultSynthSustain
            || propId == IDs::defaultSynthRelease
            || propId == IDs::defaultSynthCutoff
            || propId == IDs::defaultSynthCutoffVelocityDelta
            || propId == IDs::defaultSynthLfoRate
            || propId == IDs::defaultSynthLfoDepth;
        if (!isAllowedProp)
            return;

        auto track = getTrackNode(trackIndex);
        if (!track.isValid() || isAudioTrack(track))
            return;

        if (track.hasProperty(propId) && track.getProperty(propId) == val)
            return;

        juce::UndoManager* um = useUndo ? &undoManager : nullptr;
        if (useUndo)
            undoManager.beginNewTransaction("Set Default Synth Parameter");
        track.setProperty(propId, val, um);
    }

    //==============================================================================
    // MIDI Clip Regions (Slice 19B)
    namespace
    {
        juce::String resolveOwnerClipIdForNote(const juce::ValueTree& noteNode,
                                               const std::vector<MidiClipData>& allTrackClips)
        {
            if (!noteNode.hasType(IDs::NOTE) || allTrackClips.empty())
                return {};

            const juce::String taggedId = noteNode.getProperty(IDs::clipId).toString();
            if (taggedId.isNotEmpty())
            {
                for (const auto& clip : allTrackClips)
                {
                    if (clip.clipId == taggedId)
                        return taggedId;
                }
            }

            const double noteStart = static_cast<double>(noteNode.getProperty(IDs::start, 0.0));
            constexpr double kEps = 1e-6;

            // Explicit clips take precedence over synthesized clips; topmost (last) wins on overlap.
            for (int pass = 0; pass < 2; ++pass)
            {
                const bool wantSynth = (pass == 1);
                for (int i = static_cast<int>(allTrackClips.size()) - 1; i >= 0; --i)
                {
                    const auto& clip = allTrackClips[static_cast<size_t>(i)];
                    if (clip.isSynthesized != wantSynth)
                        continue;
                    if (noteStart >= clip.startBeats - kEps && noteStart < clip.endBeats - kEps)
                        return clip.clipId;
                }
            }

            return {};
        }

        juce::String makeDefaultMidiClipName(const juce::ValueTree& trackNode, int trackIndex, int ordinalOneBased)
        {
            juce::String trackName = trackNode.isValid()
                ? trackNode.getProperty(IDs::name).toString().trim()
                : juce::String();
            if (trackName.isEmpty())
                trackName = "Track " + juce::String(trackIndex + 1);
            return trackName + " " + juce::String(juce::jmax(1, ordinalOneBased));
        }
    }

    juce::ValueTree ProjectState::getMidiClipsNode(juce::ValueTree trackNode,
                                                   bool createIfMissing,
                                                   juce::UndoManager* um)
    {
        if (!trackNode.isValid() || isAudioTrack(trackNode))
            return {};

        auto clipsNode = trackNode.getChildWithName(IDs::MIDI_CLIPS);
        if (!clipsNode.isValid() && createIfMissing)
        {
            clipsNode = juce::ValueTree(IDs::MIDI_CLIPS);
            trackNode.addChild(clipsNode, -1, um);
        }
        return clipsNode;
    }

    juce::ValueTree ProjectState::findMidiClipNode(int trackIndex, const juce::String& clipId) const
    {
        if (trackIndex < 0 || clipId.isEmpty())
            return {};

        auto trackNode = findTrackNode(trackIndex);
        if (!trackNode.isValid() || isAudioTrack(trackNode))
            return {};

        auto clipsNode = trackNode.getChildWithName(IDs::MIDI_CLIPS);
        if (!clipsNode.isValid())
            return {};

        for (const auto& clip : clipsNode)
        {
            if (clip.hasType(IDs::MIDI_CLIP) && clip.getProperty(IDs::clipId).toString() == clipId)
                return clip;
        }
        return {};
    }

    std::vector<MidiClipData> ProjectState::getMidiClipsForTrack(int trackIndex) const
    {
        std::vector<MidiClipData> result;
        if (trackIndex < 0)
            return result;

        auto trackNode = findTrackNode(trackIndex);
        if (!trackNode.isValid() || isAudioTrack(trackNode))
            return result;

        std::vector<MidiClipData> explicitClips;
        if (auto clipsNode = trackNode.getChildWithName(IDs::MIDI_CLIPS); clipsNode.isValid())
        {
            explicitClips.reserve(static_cast<size_t>(clipsNode.getNumChildren()));
            for (const auto& c : clipsNode)
            {
                if (!c.hasType(IDs::MIDI_CLIP))
                    continue;
                MidiClipData d;
                d.clipId = c.getProperty(IDs::clipId).toString();
                if (d.clipId.isEmpty())
                    continue;
                d.name = c.getProperty(IDs::name).toString();
                d.startBeats = juce::jmax(0.0, static_cast<double>(c.getProperty(IDs::startBeats, 0.0)));
                d.endBeats = juce::jmax(d.startBeats + 0.25, static_cast<double>(c.getProperty(IDs::endBeats, d.startBeats + 16.0)));
                d.muted = static_cast<bool>(c.getProperty(IDs::clipMuted, false));
                d.colour = static_cast<juce::uint32>(static_cast<juce::int64>(c.getProperty(IDs::colour, static_cast<juce::int64>(0))));
                d.isSynthesized = false;
                explicitClips.push_back(std::move(d));
            }
        }

        result = explicitClips;

        auto notesNode = projectTree.getChildWithName(IDs::NOTES);
        if (!notesNode.isValid())
            return result;

        // Collect orphan notes (notes not owned by any explicit clip)
        std::vector<double> orphanStarts;
        for (int i = 0; i < notesNode.getNumChildren(); ++i)
        {
            const auto note = notesNode.getChild(i);
            if (!note.hasType(IDs::NOTE))
                continue;
            if (static_cast<int>(note.getProperty(IDs::channel, -1)) != trackIndex)
                continue;

            if (!explicitClips.empty() && resolveOwnerClipIdForNote(note, explicitClips).isNotEmpty())
                continue;

            orphanStarts.push_back(juce::jmax(0.0, static_cast<double>(note.getProperty(IDs::start, 0.0))));
        }

        if (orphanStarts.empty())
            return result;

        struct SynthSpan
        {
            int blockStartBar = 0;
            double startBeats = 0.0;
            double endBeats = 16.0;
        };
        std::vector<SynthSpan> synthSpans;

        for (double noteStart : orphanStarts)
        {
            const int barIdx = juce::jmax(0, static_cast<int>(std::floor(noteStart / 4.0)));
            const int blockStartBar = (barIdx / 4) * 4;
            const double blockStart = static_cast<double>(blockStartBar) * 4.0;
            const double blockEnd = blockStart + 16.0;

            std::vector<std::pair<double, double>> gaps;
            gaps.emplace_back(blockStart, blockEnd);

            for (const auto& ec : explicitClips)
            {
                if (ec.endBeats <= blockStart + 1e-6 || ec.startBeats >= blockEnd - 1e-6)
                    continue;
                std::vector<std::pair<double, double>> nextGaps;
                for (const auto& g : gaps)
                {
                    if (ec.endBeats <= g.first + 1e-6 || ec.startBeats >= g.second - 1e-6)
                    {
                        nextGaps.push_back(g);
                    }
                    else
                    {
                        if (ec.startBeats > g.first + 1e-6)
                            nextGaps.emplace_back(g.first, ec.startBeats);
                        if (ec.endBeats < g.second - 1e-6)
                            nextGaps.emplace_back(ec.endBeats, g.second);
                    }
                }
                gaps = std::move(nextGaps);
            }

            double chosenStart = blockStart;
            double chosenEnd = blockEnd;
            bool matchedGap = false;
            for (const auto& g : gaps)
            {
                if (noteStart >= g.first - 1e-6 && noteStart < g.second - 1e-6)
                {
                    chosenStart = g.first;
                    chosenEnd = juce::jmax(g.first + 0.25, g.second);
                    matchedGap = true;
                    break;
                }
            }
            if (!matchedGap)
                continue;

            bool alreadyPresent = false;
            for (const auto& existing : synthSpans)
            {
                if (std::abs(existing.startBeats - chosenStart) < 1e-6
                    && std::abs(existing.endBeats - chosenEnd) < 1e-6)
                {
                    alreadyPresent = true;
                    break;
                }
            }
            if (!alreadyPresent)
                synthSpans.push_back({ blockStartBar, chosenStart, chosenEnd });
        }

        std::sort(synthSpans.begin(), synthSpans.end(), [](const SynthSpan& a, const SynthSpan& b) {
            if (std::abs(a.startBeats - b.startBeats) > 1e-6)
                return a.startBeats < b.startBeats;
            return a.endBeats < b.endBeats;
        });

        std::map<int, int> countPerStartBar;
        for (const auto& sp : synthSpans)
        {
            const int subIdx = countPerStartBar[sp.blockStartBar]++;
            MidiClipData synth;
            synth.clipId = "synth_" + juce::String(trackIndex) + "_" + juce::String(sp.blockStartBar);
            if (subIdx > 0)
                synth.clipId += "_" + juce::String(subIdx);
            synth.name = makeDefaultMidiClipName(trackNode, trackIndex, (sp.blockStartBar / 4) + 1);
            synth.startBeats = sp.startBeats;
            synth.endBeats = sp.endBeats;
            synth.muted = false;
            synth.colour = 0;
            synth.isSynthesized = true;
            result.push_back(std::move(synth));
        }

        return result;
    }

    bool ProjectState::doesNoteBelongToMidiClip(const juce::ValueTree& noteNode,
                                                const MidiClipData& targetClip,
                                                const std::vector<MidiClipData>& allTrackClips)
    {
        if (targetClip.clipId.isEmpty())
            return false;
        return resolveOwnerClipIdForNote(noteNode, allTrackClips) == targetClip.clipId;
    }

    bool ProjectState::isNoteMutedByMidiClip(int trackIndex,
                                             double noteStartBeats,
                                             const juce::String& noteClipId) const
    {
        if (trackIndex < 0)
            return false;

        auto trackNode = findTrackNode(trackIndex);
        if (!trackNode.isValid() || isAudioTrack(trackNode))
            return false;

        auto clipsNode = trackNode.getChildWithName(IDs::MIDI_CLIPS);
        if (!clipsNode.isValid() || clipsNode.getNumChildren() == 0)
            return false;

        // O(1)-style fast-path: if no clip on this track is muted, return false immediately
        bool anyMuted = false;
        for (int i = 0; i < clipsNode.getNumChildren(); ++i)
        {
            const auto c = clipsNode.getChild(i);
            if (c.hasType(IDs::MIDI_CLIP) && static_cast<bool>(c.getProperty(IDs::clipMuted, false)))
            {
                anyMuted = true;
                break;
            }
        }
        if (!anyMuted)
            return false;

        if (noteClipId.isNotEmpty())
        {
            for (int i = 0; i < clipsNode.getNumChildren(); ++i)
            {
                const auto c = clipsNode.getChild(i);
                if (c.hasType(IDs::MIDI_CLIP) && c.getProperty(IDs::clipId).toString() == noteClipId)
                    return static_cast<bool>(c.getProperty(IDs::clipMuted, false));
            }
        }

        constexpr double kEps = 1e-6;
        for (int i = clipsNode.getNumChildren() - 1; i >= 0; --i)
        {
            const auto c = clipsNode.getChild(i);
            if (!c.hasType(IDs::MIDI_CLIP))
                continue;
            const double s = static_cast<double>(c.getProperty(IDs::startBeats, 0.0));
            const double e = static_cast<double>(c.getProperty(IDs::endBeats, s));
            if (noteStartBeats >= s - kEps && noteStartBeats < e - kEps)
                return static_cast<bool>(c.getProperty(IDs::clipMuted, false));
        }

        return false;
    }

    bool ProjectState::materializeMidiClipsIfSynthesized(int trackIndex,
                                                         const juce::String& targetClipId,
                                                         juce::UndoManager* um)
    {
        if (trackIndex < 0 || targetClipId.isEmpty())
            return false;

        if (findMidiClipNode(trackIndex, targetClipId).isValid())
            return true;

        auto trackNode = findTrackNode(trackIndex);
        if (!trackNode.isValid() || isAudioTrack(trackNode))
            return false;

        const auto allClips = getMidiClipsForTrack(trackIndex);
        bool targetIsSynthesized = false;
        for (const auto& c : allClips)
        {
            if (c.isSynthesized && c.clipId == targetClipId)
            {
                targetIsSynthesized = true;
                break;
            }
        }
        if (!targetIsSynthesized)
            return false;

        auto clipsNode = getMidiClipsNode(trackNode, true, um);
        if (!clipsNode.isValid())
            return false;

        for (const auto& c : allClips)
        {
            if (!c.isSynthesized)
                continue;
            juce::ValueTree clipNode(IDs::MIDI_CLIP);
            clipNode.setProperty(IDs::clipId, c.clipId, nullptr);
            clipNode.setProperty(IDs::name, c.name, nullptr);
            clipNode.setProperty(IDs::startBeats, c.startBeats, nullptr);
            clipNode.setProperty(IDs::endBeats, c.endBeats, nullptr);
            clipNode.setProperty(IDs::clipMuted, c.muted, nullptr);
            clipNode.setProperty(IDs::colour, static_cast<juce::int64>(c.colour), nullptr);
            clipsNode.addChild(clipNode, -1, um);
        }

        return findMidiClipNode(trackIndex, targetClipId).isValid();
    }

    juce::ValueTree ProjectState::addMidiClip(int trackIndex,
                                              const juce::String& clipId,
                                              const juce::String& name,
                                              double startBeats,
                                              double endBeats,
                                              bool clipMuted,
                                              juce::uint32 colour,
                                              bool beginTransaction)
    {
        auto trackNode = findTrackNode(trackIndex);
        if (!trackNode.isValid() || isAudioTrack(trackNode))
            return {};

        const double safeStart = juce::jmax(0.0, startBeats);
        const double safeEnd = juce::jmax(safeStart + 0.25, endBeats);
        const juce::String effectiveId = clipId.isNotEmpty() ? clipId : juce::Uuid().toString();

        if (beginTransaction)
            undoManager.beginNewTransaction("Add MIDI Clip");

        auto clipsNode = getMidiClipsNode(trackNode, true, &undoManager);
        if (!clipsNode.isValid())
            return {};

        const juce::String effectiveName = name.trim().isNotEmpty()
            ? name.trim()
            : makeDefaultMidiClipName(trackNode, trackIndex, clipsNode.getNumChildren() + 1);

        juce::ValueTree clipNode(IDs::MIDI_CLIP);
        clipNode.setProperty(IDs::clipId, effectiveId, nullptr);
        clipNode.setProperty(IDs::name, effectiveName, nullptr);
        clipNode.setProperty(IDs::startBeats, safeStart, nullptr);
        clipNode.setProperty(IDs::endBeats, safeEnd, nullptr);
        clipNode.setProperty(IDs::clipMuted, clipMuted, nullptr);
        clipNode.setProperty(IDs::colour, static_cast<juce::int64>(colour), nullptr);

        clipsNode.addChild(clipNode, -1, &undoManager);
        return clipNode;
    }

    bool ProjectState::moveMidiClip(int trackIndex, const juce::String& clipId, double deltaBeats)
    {
        if (trackIndex < 0 || clipId.isEmpty())
            return false;

        const auto allClips = getMidiClipsForTrack(trackIndex);
        const MidiClipData* targetClip = nullptr;
        for (const auto& c : allClips)
        {
            if (c.clipId == clipId)
            {
                targetClip = &c;
                break;
            }
        }
        if (targetClip == nullptr)
            return false;

        auto notesNode = projectTree.getChildWithName(IDs::NOTES);
        std::vector<juce::ValueTree> ownedNotes;
        std::vector<std::pair<juce::ValueTree, juce::String>> otherUntaggedNotes;

        if (notesNode.isValid())
        {
            for (int i = 0; i < notesNode.getNumChildren(); ++i)
            {
                auto note = notesNode.getChild(i);
                if (!note.hasType(IDs::NOTE))
                    continue;
                if (static_cast<int>(note.getProperty(IDs::channel, -1)) != trackIndex)
                    continue;

                const juce::String ownerId = resolveOwnerClipIdForNote(note, allClips);
                if (ownerId == clipId)
                {
                    ownedNotes.push_back(note);
                }
                else if (ownerId.isEmpty() == false && note.getProperty(IDs::clipId).toString().isEmpty())
                {
                    otherUntaggedNotes.emplace_back(note, ownerId);
                }
            }
        }

        double effectiveDelta = deltaBeats;
        effectiveDelta = juce::jmax(effectiveDelta, -targetClip->startBeats);
        for (const auto& note : ownedNotes)
        {
            const double ns = static_cast<double>(note.getProperty(IDs::start, 0.0));
            effectiveDelta = juce::jmax(effectiveDelta, -ns);
        }

        if (std::abs(effectiveDelta) < 1e-6)
            return false;

        const double newStart = juce::jmax(0.0, targetClip->startBeats + effectiveDelta);
        const double newEnd = juce::jmax(newStart + 0.25, targetClip->endBeats + effectiveDelta);

        undoManager.beginNewTransaction("Move MIDI Clip");

        if (!materializeMidiClipsIfSynthesized(trackIndex, clipId, &undoManager))
            return false;

        auto clipNode = findMidiClipNode(trackIndex, clipId);
        if (!clipNode.isValid())
            return false;

        // Lock ownership of untagged notes belonging to other clips so overlapping moves never steal them.
        for (auto& [otherNote, ownerId] : otherUntaggedNotes)
        {
            if (findMidiClipNode(trackIndex, ownerId).isValid())
                otherNote.setProperty(IDs::clipId, ownerId, &undoManager);
        }

        clipNode.setProperty(IDs::startBeats, newStart, &undoManager);
        clipNode.setProperty(IDs::endBeats, newEnd, &undoManager);

        for (auto& note : ownedNotes)
        {
            const double oldStart = static_cast<double>(note.getProperty(IDs::start, 0.0));
            note.setProperty(IDs::start, juce::jmax(0.0, oldStart + effectiveDelta), &undoManager);
            note.setProperty(IDs::clipId, clipId, &undoManager);
        }

        return true;
    }

    juce::String ProjectState::duplicateMidiClip(int trackIndex, const juce::String& clipId)
    {
        if (trackIndex < 0 || clipId.isEmpty())
            return {};

        const auto allClips = getMidiClipsForTrack(trackIndex);
        const MidiClipData* targetClip = nullptr;
        for (const auto& c : allClips)
        {
            if (c.clipId == clipId)
            {
                targetClip = &c;
                break;
            }
        }
        if (targetClip == nullptr)
            return {};

        auto notesNode = projectTree.getChildWithName(IDs::NOTES);
        std::vector<juce::ValueTree> ownedNotes;
        std::vector<std::pair<juce::ValueTree, juce::String>> otherUntaggedNotes;

        if (notesNode.isValid())
        {
            for (int i = 0; i < notesNode.getNumChildren(); ++i)
            {
                auto note = notesNode.getChild(i);
                if (!note.hasType(IDs::NOTE))
                    continue;
                if (static_cast<int>(note.getProperty(IDs::channel, -1)) != trackIndex)
                    continue;

                const juce::String ownerId = resolveOwnerClipIdForNote(note, allClips);
                if (ownerId == clipId)
                    ownedNotes.push_back(note);
                else if (ownerId.isNotEmpty() && note.getProperty(IDs::clipId).toString().isEmpty())
                    otherUntaggedNotes.emplace_back(note, ownerId);
            }
        }

        const double clipLen = juce::jmax(0.25, targetClip->endBeats - targetClip->startBeats);
        const double newStart = targetClip->endBeats;
        const double newEnd = newStart + clipLen;
        const juce::String newClipId = juce::Uuid().toString();

        undoManager.beginNewTransaction("Duplicate MIDI Clip");

        if (!materializeMidiClipsIfSynthesized(trackIndex, clipId, &undoManager))
            return {};

        auto srcClipNode = findMidiClipNode(trackIndex, clipId);
        if (!srcClipNode.isValid() || !srcClipNode.getParent().isValid())
            return {};

        for (auto& [otherNote, ownerId] : otherUntaggedNotes)
        {
            if (findMidiClipNode(trackIndex, ownerId).isValid())
                otherNote.setProperty(IDs::clipId, ownerId, &undoManager);
        }

        auto dupClip = srcClipNode.createCopy();
        dupClip.setProperty(IDs::clipId, newClipId, nullptr);
        dupClip.setProperty(IDs::startBeats, newStart, nullptr);
        dupClip.setProperty(IDs::endBeats, newEnd, nullptr);
        srcClipNode.getParent().addChild(dupClip, -1, &undoManager);

        if (notesNode.isValid())
        {
            for (auto& srcNote : ownedNotes)
            {
                if (srcNote.getProperty(IDs::clipId).toString() != clipId)
                    srcNote.setProperty(IDs::clipId, clipId, &undoManager);

                auto noteCopy = srcNote.createCopy();
                const double oldStart = static_cast<double>(srcNote.getProperty(IDs::start, 0.0));
                noteCopy.setProperty(IDs::start, juce::jmax(0.0, oldStart + clipLen), nullptr);
                noteCopy.setProperty(IDs::clipId, newClipId, nullptr);
                notesNode.addChild(noteCopy, -1, &undoManager);
            }
        }

        return newClipId;
    }

    juce::String ProjectState::splitMidiClipAtBeat(int trackIndex, const juce::String& clipId, double splitBeat)
    {
        if (trackIndex < 0 || clipId.isEmpty())
            return {};

        const auto allClips = getMidiClipsForTrack(trackIndex);
        const MidiClipData* targetClip = nullptr;
        for (const auto& c : allClips)
        {
            if (c.clipId == clipId)
            {
                targetClip = &c;
                break;
            }
        }
        if (targetClip == nullptr)
            return {};

        constexpr double kMinSplitMarginBeats = 0.0625;
        if (splitBeat <= targetClip->startBeats + kMinSplitMarginBeats
            || splitBeat >= targetClip->endBeats - kMinSplitMarginBeats)
        {
            return {};
        }

        auto notesNode = projectTree.getChildWithName(IDs::NOTES);
        std::vector<juce::ValueTree> ownedNotes;
        if (notesNode.isValid())
        {
            for (int i = 0; i < notesNode.getNumChildren(); ++i)
            {
                auto note = notesNode.getChild(i);
                if (!note.hasType(IDs::NOTE))
                    continue;
                if (static_cast<int>(note.getProperty(IDs::channel, -1)) != trackIndex)
                    continue;
                if (resolveOwnerClipIdForNote(note, allClips) == clipId)
                    ownedNotes.push_back(note);
            }
        }

        const juce::String rightClipId = juce::Uuid().toString();

        undoManager.beginNewTransaction("Split MIDI Clip");

        if (!materializeMidiClipsIfSynthesized(trackIndex, clipId, &undoManager))
            return {};

        auto leftClipNode = findMidiClipNode(trackIndex, clipId);
        if (!leftClipNode.isValid() || !leftClipNode.getParent().isValid())
            return {};

        auto clipsParent = leftClipNode.getParent();
        const int leftIdx = clipsParent.indexOf(leftClipNode);

        auto rightClipNode = leftClipNode.createCopy();
        rightClipNode.setProperty(IDs::clipId, rightClipId, nullptr);
        rightClipNode.setProperty(IDs::startBeats, splitBeat, nullptr);
        rightClipNode.setProperty(IDs::endBeats, targetClip->endBeats, nullptr);

        leftClipNode.setProperty(IDs::endBeats, splitBeat, &undoManager);
        clipsParent.addChild(rightClipNode, (leftIdx >= 0 ? leftIdx + 1 : -1), &undoManager);

        constexpr double kEps = 1e-6;
        constexpr double kMinSplitTailBeats = 0.03125;

        if (notesNode.isValid())
        {
            for (auto& note : ownedNotes)
            {
                const double ns = static_cast<double>(note.getProperty(IDs::start, 0.0));
                const double nl = juce::jmax(0.0, static_cast<double>(note.getProperty(IDs::length, 0.25)));
                const double ne = ns + nl;

                if (ns >= splitBeat - kEps)
                {
                    note.setProperty(IDs::clipId, rightClipId, &undoManager);
                }
                else if (ne <= splitBeat + kEps)
                {
                    note.setProperty(IDs::clipId, clipId, &undoManager);
                }
                else
                {
                    // Note crosses splitBeat: trim left half and emit right continuation if long enough
                    note.setProperty(IDs::length, juce::jmax(kMinSplitTailBeats, splitBeat - ns), &undoManager);
                    note.setProperty(IDs::clipId, clipId, &undoManager);

                    const double rightLen = ne - splitBeat;
                    if (rightLen >= kMinSplitTailBeats)
                    {
                        auto rightNote = note.createCopy();
                        rightNote.setProperty(IDs::start, splitBeat, nullptr);
                        rightNote.setProperty(IDs::length, rightLen, nullptr);
                        rightNote.setProperty(IDs::clipId, rightClipId, nullptr);
                        notesNode.addChild(rightNote, -1, &undoManager);
                    }
                }
            }
        }

        return rightClipId;
    }

    bool ProjectState::setMidiClipMuted(int trackIndex, const juce::String& clipId, bool muted)
    {
        if (trackIndex < 0 || clipId.isEmpty())
            return false;

        const auto allClips = getMidiClipsForTrack(trackIndex);
        const MidiClipData* targetClip = nullptr;
        for (const auto& c : allClips)
        {
            if (c.clipId == clipId)
            {
                targetClip = &c;
                break;
            }
        }
        if (targetClip == nullptr)
            return false;

        if (targetClip->muted == muted)
            return true;

        undoManager.beginNewTransaction(muted ? "Mute MIDI Clip" : "Unmute MIDI Clip");

        if (!materializeMidiClipsIfSynthesized(trackIndex, clipId, &undoManager))
            return false;

        auto clipNode = findMidiClipNode(trackIndex, clipId);
        if (!clipNode.isValid())
            return false;

        clipNode.setProperty(IDs::clipMuted, muted, &undoManager);
        return true;
    }

    bool ProjectState::renameMidiClip(int trackIndex, const juce::String& clipId, const juce::String& newName)
    {
        const juce::String trimmed = newName.trim();
        if (trackIndex < 0 || clipId.isEmpty() || trimmed.isEmpty())
            return false;

        const auto allClips = getMidiClipsForTrack(trackIndex);
        bool found = false;
        for (const auto& c : allClips)
        {
            if (c.clipId == clipId)
            {
                found = true;
                break;
            }
        }
        if (!found)
            return false;

        undoManager.beginNewTransaction("Rename MIDI Clip");

        if (!materializeMidiClipsIfSynthesized(trackIndex, clipId, &undoManager))
            return false;

        auto clipNode = findMidiClipNode(trackIndex, clipId);
        if (!clipNode.isValid())
            return false;

        clipNode.setProperty(IDs::name, trimmed, &undoManager);
        return true;
    }

    bool ProjectState::deleteMidiClip(int trackIndex, const juce::String& clipId)
    {
        if (trackIndex < 0 || clipId.isEmpty())
            return false;

        const auto allClips = getMidiClipsForTrack(trackIndex);
        bool found = false;
        for (const auto& c : allClips)
        {
            if (c.clipId == clipId)
            {
                found = true;
                break;
            }
        }
        if (!found)
            return false;

        auto notesNode = projectTree.getChildWithName(IDs::NOTES);
        std::vector<juce::ValueTree> ownedNotes;
        if (notesNode.isValid())
        {
            for (int i = 0; i < notesNode.getNumChildren(); ++i)
            {
                auto note = notesNode.getChild(i);
                if (!note.hasType(IDs::NOTE))
                    continue;
                if (static_cast<int>(note.getProperty(IDs::channel, -1)) != trackIndex)
                    continue;
                if (resolveOwnerClipIdForNote(note, allClips) == clipId)
                    ownedNotes.push_back(note);
            }
        }

        undoManager.beginNewTransaction("Delete MIDI Clip");

        if (!materializeMidiClipsIfSynthesized(trackIndex, clipId, &undoManager))
            return false;

        auto clipNode = findMidiClipNode(trackIndex, clipId);
        if (!clipNode.isValid() || !clipNode.getParent().isValid())
            return false;

        if (notesNode.isValid())
        {
            for (int i = static_cast<int>(ownedNotes.size()) - 1; i >= 0; --i)
            {
                const auto& note = ownedNotes[static_cast<size_t>(i)];
                if (note.isValid() && note.isAChildOf(notesNode))
                    notesNode.removeChild(note, &undoManager);
            }
        }

        clipNode.getParent().removeChild(clipNode, &undoManager);
        return true;
    }

    //==============================================================================
    // Note Editing
    void ProjectState::clearNotes()
    {
        trackTakesByIndex.clear();
        if (auto takesNode = projectTree.getChildWithName(IDs::TAKES); takesNode.isValid())
            projectTree.removeChild(takesNode, nullptr);

        auto notesNode = projectTree.getChildWithName(IDs::NOTES);
        auto midiEventsNode = projectTree.getChildWithName(IDs::MIDI_EVENTS);
        auto mixerNode = projectTree.getChildWithName(IDs::MIXER);
        bool hasMidiClips = false;
        if (mixerNode.isValid())
        {
            for (const auto& tr : mixerNode)
            {
                if (tr.hasType(IDs::TRACK) && !isAudioTrack(tr) && tr.getChildWithName(IDs::MIDI_CLIPS).isValid())
                {
                    hasMidiClips = true;
                    break;
                }
            }
        }
        if (notesNode.isValid() || midiEventsNode.isValid() || hasMidiClips)
        {
            undoManager.beginNewTransaction("Clear Notes");
            if (notesNode.isValid())
                notesNode.removeAllChildren(&undoManager);
            if (midiEventsNode.isValid())
                midiEventsNode.removeAllChildren(&undoManager);
            if (hasMidiClips && mixerNode.isValid())
            {
                for (auto tr : mixerNode)
                {
                    if (tr.hasType(IDs::TRACK) && !isAudioTrack(tr))
                    {
                        if (auto mc = tr.getChildWithName(IDs::MIDI_CLIPS); mc.isValid())
                            tr.removeChild(mc, &undoManager);
                    }
                }
            }
        }
    }

    juce::ValueTree ProjectState::getMidiEventsNode()
    {
        auto node = projectTree.getChildWithName(IDs::MIDI_EVENTS);
        if (!node.isValid())
        {
            node = juce::ValueTree(IDs::MIDI_EVENTS);
            projectTree.addChild(node, -1, nullptr);
        }
        return node;
    }

    void ProjectState::clearMidiEvents()
    {
        auto node = projectTree.getChildWithName(IDs::MIDI_EVENTS);
        if (node.isValid())
            node.removeAllChildren(nullptr);
    }

    void ProjectState::addMidiEvent(const juce::String& eventType,
                                    double startBeats,
                                    int trackIndex,
                                    int controller,
                                    int value)
    {
        auto midiEventsNode = getMidiEventsNode();
        if (!midiEventsNode.isValid())
            return;

        juce::ValueTree ev(IDs::MIDI_EVENT);
        ev.setProperty(IDs::eventType, eventType, nullptr);
        ev.setProperty(IDs::start, juce::jmax(0.0, startBeats), nullptr);
        ev.setProperty(IDs::channel, trackIndex, nullptr);
        ev.setProperty(IDs::controller, controller, nullptr);
        ev.setProperty(IDs::value, value, nullptr);
        midiEventsNode.addChild(ev, -1, nullptr);
    }

    void ProjectState::addNote(int noteNum, double startBeats, double lengthBeats, int velocity, int channel)
    {
        auto notesNode = projectTree.getChildWithName(IDs::NOTES);
        if (notesNode.isValid())
        {
            juce::ValueTree note(IDs::NOTE);
            note.setProperty(IDs::noteNumber, noteNum, nullptr);
            note.setProperty(IDs::start, startBeats, nullptr);
            note.setProperty(IDs::length, lengthBeats, nullptr);
            note.setProperty(IDs::velocity, velocity, nullptr);
            note.setProperty(IDs::channel, channel, nullptr);
            
            // Don't start a transaction here, usually called in batch or by UI that started one
            notesNode.addChild(note, -1, &undoManager);
        }
        else
        {
            DBG("ERROR: addNote called but NOTES node is invalid!");
        }
    }

    void ProjectState::deleteNote(const juce::ValueTree& noteNode)
    {
        auto notesNode = projectTree.getChildWithName(IDs::NOTES);
        if (notesNode.isValid() && noteNode.isAChildOf(notesNode))
        {
            notesNode.removeChild(noteNode, &undoManager);
        }
    }

    void ProjectState::deleteNotes(const juce::Array<juce::ValueTree>& noteNodes)
    {
        auto notesNode = projectTree.getChildWithName(IDs::NOTES);
        if (!notesNode.isValid()) return;
        
        // Delete in reverse order to avoid index shifting issues
        for (int i = noteNodes.size() - 1; i >= 0; --i)
        {
            const auto& noteNode = noteNodes[i];
            if (noteNode.isValid() && noteNode.isAChildOf(notesNode))
            {
                notesNode.removeChild(noteNode, &undoManager);
            }
        }
    }

    void ProjectState::moveNote(juce::ValueTree& noteNode, double newStart, int newNoteNum)
    {
        if (noteNode.isValid())
        {
            noteNode.setProperty(IDs::start, newStart, &undoManager);
            noteNode.setProperty(IDs::noteNumber, newNoteNum, &undoManager);

            // Slice 19B: If a note tagged with a MIDI clipId is moved outside its clip span
            // in the Piano Roll, clear its stale clipId so it cleanly re-binds at its new beat.
            if (noteNode.hasProperty(IDs::clipId))
            {
                const juce::String taggedClipId = noteNode.getProperty(IDs::clipId).toString();
                const int trackIdx = static_cast<int>(noteNode.getProperty(IDs::channel, -1));
                auto clipNode = findMidiClipNode(trackIdx, taggedClipId);
                if (!clipNode.isValid())
                {
                    noteNode.removeProperty(IDs::clipId, &undoManager);
                }
                else
                {
                    const double cStart = static_cast<double>(clipNode.getProperty(IDs::startBeats, 0.0));
                    const double cEnd = static_cast<double>(clipNode.getProperty(IDs::endBeats, cStart));
                    if (newStart < cStart - 1e-6 || newStart >= cEnd - 1e-6)
                        noteNode.removeProperty(IDs::clipId, &undoManager);
                }
            }
        }
    }

    void ProjectState::resizeNote(juce::ValueTree& noteNode, double newLength)
    {
        if (noteNode.isValid())
        {
            noteNode.setProperty(IDs::length, newLength, &undoManager);
        }
    }

    void ProjectState::setNoteVelocity(juce::ValueTree& noteNode, int newVelocity)
    {
        if (noteNode.isValid())
        {
            noteNode.setProperty(IDs::velocity, newVelocity, &undoManager);
        }
    }

    juce::ValueTree ProjectState::copyNotesForTrack(int trackIndex) const
    {
        juce::ValueTree snapshot("NOTES_SNAPSHOT");

        auto notesNode = projectTree.getChildWithName(IDs::NOTES);
        if (!notesNode.isValid())
            return snapshot;

        for (const auto& note : notesNode)
        {
            if (note.hasType(IDs::NOTE) && (int)note.getProperty(IDs::channel) == trackIndex)
                snapshot.addChild(note.createCopy(), -1, nullptr);
        }

        return snapshot;
    }

    void ProjectState::restoreNotesForTrack(int trackIndex, const juce::ValueTree& snapshot)
    {
        auto notesNode = projectTree.getChildWithName(IDs::NOTES);
        if (!notesNode.isValid())
            return;

        undoManager.beginNewTransaction("Revert Take Comp");

        for (int i = notesNode.getNumChildren() - 1; i >= 0; --i)
        {
            auto child = notesNode.getChild(i);
            if (child.hasType(IDs::NOTE) && (int)child.getProperty(IDs::channel) == trackIndex)
                notesNode.removeChild(i, &undoManager);
        }

        for (int i = 0; i < snapshot.getNumChildren(); ++i)
        {
            auto child = snapshot.getChild(i);
            if (child.hasType(IDs::NOTE))
                notesNode.addChild(child.createCopy(), -1, &undoManager);
        }
    }

    bool ProjectState::replaceNotesForTrackFromMidiFile(int trackIndex, const juce::File& midiFile)
    {
        juce::MidiFile midi;
        juce::FileInputStream stream(midiFile);

        if (!(stream.openedOk() && midi.readFrom(stream)))
        {
            lastImportStats = "FAILED to read take MIDI";
            return false;
        }

        int timeFormat = midi.getTimeFormat();
        double ticksPerBeat = (timeFormat > 0) ? (double)timeFormat : 960.0;

        auto notesNode = projectTree.getChildWithName(IDs::NOTES);
        if (!notesNode.isValid())
        {
            lastImportStats = "FAILED: NOTES node missing";
            return false;
        }

        undoManager.beginNewTransaction("Apply Take Comp");

        // Clear existing notes for this track/channel only.
        for (int i = notesNode.getNumChildren() - 1; i >= 0; --i)
        {
            auto child = notesNode.getChild(i);
            if (child.hasType(IDs::NOTE) && (int)child.getProperty(IDs::channel) == trackIndex)
                notesNode.removeChild(i, &undoManager);
        }

        int totalNotesAdded = 0;

        for (int t = 0; t < midi.getNumTracks(); ++t)
        {
            const auto* track = midi.getTrack(t);
            juce::MidiMessageSequence seq;
            seq.addSequence(*track, 0.0, 0.0, 1e10);
            seq.updateMatchedPairs();

            for (int i = 0; i < seq.getNumEvents(); ++i)
            {
                auto* ev = seq.getEventPointer(i);
                if (ev->message.isNoteOn())
                {
                    double start = ev->message.getTimeStamp() / ticksPerBeat;
                    double length = 0.25;
                    if (auto* noteOff = ev->noteOffObject)
                        length = (noteOff->message.getTimeStamp() - ev->message.getTimeStamp()) / ticksPerBeat;

                    addNote(
                        ev->message.getNoteNumber(),
                        start,
                        juce::jmax(0.0, length),
                        ev->message.getVelocity(),
                        trackIndex
                    );
                    totalNotesAdded++;
                }
            }
        }

        lastImportStats = "Applied take comp: " + juce::String(totalNotesAdded) + " notes to track " + juce::String(trackIndex);
        return true;
    }

    //==============================================================================
    // Collapsed 1-Track-Per-Instrument Multi-Take API (Slice 9 / 9.1)

    bool ProjectState::hasAnyTakes() const
    {
        for (const auto& [idx, col] : trackTakesByIndex)
        {
            juce::ignoreUnused(idx);
            if (col.takes.size() > 1)
                return true;
        }
        return false;
    }

    bool ProjectState::hasTakesForTrack(int trackIndex) const
    {
        return getTakeCountForTrack(trackIndex) > 1;
    }

    int ProjectState::getTakeCountForTrack(int trackIndex) const
    {
        auto it = trackTakesByIndex.find(trackIndex);
        if (it == trackTakesByIndex.end())
            return 0;
        return static_cast<int>(it->second.takes.size());
    }

    int ProjectState::getActiveTakeNumberForTrack(int trackIndex) const
    {
        auto it = trackTakesByIndex.find(trackIndex);
        if (it == trackTakesByIndex.end() || it->second.takes.empty())
            return 0;
        return it->second.activeTakeNumber;
    }

    bool ProjectState::switchTrackToTake(int trackIndex, int oneBasedTakeNumber)
    {
        auto it = trackTakesByIndex.find(trackIndex);
        if (it == trackTakesByIndex.end() || it->second.takes.empty())
            return false;

        auto& collection = it->second;
        const TrackTakeData* targetTake = nullptr;
        for (const auto& take : collection.takes)
        {
            if (take.takeNumber == oneBasedTakeNumber)
            {
                targetTake = &take;
                break;
            }
        }
        if (targetTake == nullptr)
            return false;

        auto notesNode = projectTree.getChildWithName(IDs::NOTES);
        if (!notesNode.isValid())
            return false;

        collection.activeTakeNumber = targetTake->takeNumber;

        undoManager.beginNewTransaction("Switch Track Take");

        // Remove existing active notes for this track only
        for (int i = notesNode.getNumChildren() - 1; i >= 0; --i)
        {
            auto child = notesNode.getChild(i);
            if (child.hasType(IDs::NOTE) && (int)child.getProperty(IDs::channel, -1) == trackIndex)
                notesNode.removeChild(i, &undoManager);
        }

        // Insert target take's notes for this track
        for (const auto& n : targetTake->notes)
        {
            juce::ValueTree note(IDs::NOTE);
            note.setProperty(IDs::noteNumber, n.noteNumber, nullptr);
            note.setProperty(IDs::start, n.startBeats, nullptr);
            note.setProperty(IDs::length, n.lengthBeats, nullptr);
            note.setProperty(IDs::velocity, n.velocity, nullptr);
            note.setProperty(IDs::channel, trackIndex, nullptr);
            notesNode.addChild(note, -1, &undoManager);
        }

        // Update track metadata property so listeners (e.g. ArrangementView take badges) refresh cleanly
        if (auto trackNode = findTrackNode(trackIndex); trackNode.isValid())
        {
            if (targetTake->midiSourceTrackIndex >= 0)
                trackNode.setProperty(IDs::midiSourceTrackIndex, targetTake->midiSourceTrackIndex, nullptr);
            trackNode.setProperty(IDs::activeTakeNumber, targetTake->takeNumber, nullptr);
        }

        return true;
    }

    void ProjectState::setTakeRatingForTrack(int trackIndex, int oneBasedTakeNumber, int rating)
    {
        auto it = trackTakesByIndex.find(trackIndex);
        if (it == trackTakesByIndex.end())
            return;

        const int normalizedRating = (rating > 0) ? 1 : ((rating < 0) ? -1 : 0);
        for (auto& take : it->second.takes)
        {
            if (take.takeNumber == oneBasedTakeNumber)
            {
                if (take.rating == normalizedRating)
                    return;
                take.rating = normalizedRating;
                if (auto trackNode = findTrackNode(trackIndex); trackNode.isValid())
                {
                    const int rev = (int)trackNode.getProperty(IDs::takeRatingsRevision, 0);
                    trackNode.setProperty(IDs::takeRatingsRevision, rev + 1, nullptr);
                }
                return;
            }
        }
    }

    int ProjectState::getTakeRatingForTrack(int trackIndex, int oneBasedTakeNumber) const
    {
        auto it = trackTakesByIndex.find(trackIndex);
        if (it == trackTakesByIndex.end())
            return 0;

        for (const auto& take : it->second.takes)
        {
            if (take.takeNumber == oneBasedTakeNumber)
                return take.rating;
        }
        return 0;
    }

    int ProjectState::getPreferredTakeNumberForTrack(int trackIndex) const
    {
        auto it = trackTakesByIndex.find(trackIndex);
        if (it == trackTakesByIndex.end() || it->second.takes.empty())
            return 0;

        const auto& collection = it->second;

        // 1. First Liked take in ascending take order
        for (const auto& take : collection.takes)
        {
            if (take.rating > 0)
                return take.takeNumber;
        }

        // 2. Active take if not Disliked
        for (const auto& take : collection.takes)
        {
            if (take.takeNumber == collection.activeTakeNumber && take.rating >= 0)
                return take.takeNumber;
        }

        // 3. First non-Disliked take
        for (const auto& take : collection.takes)
        {
            if (take.rating >= 0)
                return take.takeNumber;
        }

        // 4. Fallback to take 1 (or first stored take)
        return collection.takes.front().takeNumber > 0 ? collection.takes.front().takeNumber : 1;
    }

    std::vector<int> ProjectState::getTakeRatingsForTrack(int trackIndex) const
    {
        std::vector<int> ratings;
        auto it = trackTakesByIndex.find(trackIndex);
        if (it == trackTakesByIndex.end())
            return ratings;

        ratings.reserve(it->second.takes.size());
        for (const auto& take : it->second.takes)
            ratings.push_back(take.rating);
        return ratings;
    }

    juce::String ProjectState::getTakeIdForTrack(int trackIndex, int oneBasedTakeNumber) const
    {
        auto it = trackTakesByIndex.find(trackIndex);
        if (it == trackTakesByIndex.end())
            return {};

        for (const auto& take : it->second.takes)
        {
            if (take.takeNumber == oneBasedTakeNumber)
                return take.takeId;
        }
        return {};
    }

    juce::String ProjectState::getTakeBaseNameForTrack(int trackIndex) const
    {
        auto it = trackTakesByIndex.find(trackIndex);
        if (it == trackTakesByIndex.end())
            return {};
        return it->second.baseTrackName;
    }

    const TrackTakeCollection* ProjectState::getTrackTakeCollection(int trackIndex) const
    {
        auto it = trackTakesByIndex.find(trackIndex);
        if (it == trackTakesByIndex.end())
            return nullptr;
        return &it->second;
    }

    int ProjectState::findTrackIndexForTakeBaseName(const juce::String& trackNameOrBaseName) const
    {
        const auto needle = trackNameOrBaseName.trim();
        if (needle.isEmpty())
            return -1;

        juce::String normalizedNeedle = needle;
        int ignoredTakeNum = 0;
        if (parseTakeTrackSuffix(needle, normalizedNeedle, ignoredTakeNum))
            normalizedNeedle = normalizedNeedle.trim();

        auto stripBrackets = [](const juce::String& s) -> juce::String
        {
            juce::String out;
            int depth = 0;
            for (int i = 0; i < s.length(); ++i)
            {
                const auto ch = s[i];
                if (ch == '[') { ++depth; continue; }
                if (ch == ']') { if (depth > 0) --depth; continue; }
                if (depth == 0) out << ch;
            }
            return out.trim();
        };

        auto extractRolePrefix = [](const juce::String& s) -> juce::String
        {
            const int colon = s.indexOfChar(':');
            juce::String head = (colon > 0) ? s.substring(0, colon) : s;
            const int bracket = head.indexOfChar('[');
            if (bracket > 0)
                head = head.substring(0, bracket);
            const int paren = head.indexOfChar('(');
            if (paren > 0)
                head = head.substring(0, paren);
            return head.trim().toLowerCase();
        };

        auto canonicalRole = [](const juce::String& role) -> juce::String
        {
            if (role == "drum" || role == "drums" || role == "perc" || role == "percussion" || role == "kit")
                return "drums";
            if (role == "bass" || role == "808" || role == "sub")
                return "bass";
            if (role == "keys" || role == "key" || role == "chords" || role == "chord" || role == "piano" || role == "rhodes" || role == "wurlitzer")
                return "keys";
            if (role == "lead" || role == "melody" || role == "synth" || role == "whistle")
                return "lead";
            if (role == "pad" || role == "pads" || role == "strings" || role == "atmos")
                return "pad";
            return role;
        };

        const auto needleNoBrackets = stripBrackets(normalizedNeedle);
        const auto lowerNeedle = normalizedNeedle.toLowerCase();
        const auto lowerNeedleNoBrackets = needleNoBrackets.toLowerCase();
        const auto needleRole = extractRolePrefix(normalizedNeedle);
        const auto needleCanonicalRole = canonicalRole(needleRole);

        // 1. Exact case-insensitive match on take collection base or display name (raw or bracket-stripped)
        for (const auto& [idx, col] : trackTakesByIndex)
        {
            if (col.baseTrackName.equalsIgnoreCase(normalizedNeedle)
                || col.displayTrackName.equalsIgnoreCase(normalizedNeedle))
                return idx;

            if (needleNoBrackets.isNotEmpty()
                && (stripBrackets(col.baseTrackName).equalsIgnoreCase(needleNoBrackets)
                    || stripBrackets(col.displayTrackName).equalsIgnoreCase(needleNoBrackets)))
                return idx;
        }

        // 2. Exact match against MIXER track display name
        auto mixerNode = projectTree.getChildWithName(IDs::MIXER);
        if (mixerNode.isValid())
        {
            for (const auto& child : mixerNode)
            {
                if (!child.hasType(IDs::TRACK) || isAudioTrack(child))
                    continue;
                const auto trackName = child.getProperty(IDs::name).toString().trim();
                if (trackName.equalsIgnoreCase(normalizedNeedle)
                    || (needleNoBrackets.isNotEmpty() && stripBrackets(trackName).equalsIgnoreCase(needleNoBrackets)))
                    return (int)child.getProperty(IDs::index, -1);
            }
        }

        // 3. Colon-prefix role match against stored take collections
        if (needleRole.isNotEmpty())
        {
            for (const auto& [idx, col] : trackTakesByIndex)
            {
                const auto baseRole = extractRolePrefix(col.baseTrackName);
                const auto dispRole = extractRolePrefix(col.displayTrackName);
                if (baseRole == needleRole || dispRole == needleRole)
                    return idx;
            }
            for (const auto& [idx, col] : trackTakesByIndex)
            {
                const auto baseCanon = canonicalRole(extractRolePrefix(col.baseTrackName));
                const auto dispCanon = canonicalRole(extractRolePrefix(col.displayTrackName));
                if (needleCanonicalRole.isNotEmpty()
                    && (baseCanon == needleCanonicalRole || dispCanon == needleCanonicalRole))
                    return idx;
            }
        }

        // 4. Bidirectional case-insensitive substring fallback against stored take collections
        for (const auto& [idx, col] : trackTakesByIndex)
        {
            const auto lowerBase = col.baseTrackName.trim().toLowerCase();
            const auto lowerDisp = col.displayTrackName.trim().toLowerCase();
            if (lowerBase.isNotEmpty()
                && (lowerBase.contains(lowerNeedle) || lowerNeedle.contains(lowerBase)
                    || (lowerNeedleNoBrackets.isNotEmpty() && (lowerBase.contains(lowerNeedleNoBrackets) || lowerNeedleNoBrackets.contains(lowerBase)))))
                return idx;
            if (lowerDisp.isNotEmpty()
                && (lowerDisp.contains(lowerNeedle) || lowerNeedle.contains(lowerDisp)
                    || (lowerNeedleNoBrackets.isNotEmpty() && (lowerDisp.contains(lowerNeedleNoBrackets) || lowerNeedleNoBrackets.contains(lowerDisp)))))
                return idx;
        }

        return -1;
    }

    juce::String ProjectState::buildTakesJsonFromProject() const
    {
        juce::DynamicObject::Ptr rootObj = new juce::DynamicObject();
        juce::DynamicObject::Ptr tracksObj = new juce::DynamicObject();

        for (const auto& [idx, col] : trackTakesByIndex)
        {
            if (col.takes.size() <= 1)
                continue;

            juce::String trackKey = col.baseTrackName.trim();
            if (trackKey.isEmpty())
                trackKey = col.displayTrackName.trim();
            if (trackKey.isEmpty())
                trackKey = "Track " + juce::String(idx + 1);

            juce::Array<juce::var> takesArr;
            for (const auto& take : col.takes)
            {
                juce::DynamicObject::Ptr takeObj = new juce::DynamicObject();
                const int num = take.takeNumber > 0 ? take.takeNumber : (takesArr.size() + 1);
                takeObj->setProperty("take_id", juce::String(num));
                takeObj->setProperty("track", trackKey);
                takeObj->setProperty("variation_type", "combined");
                takeObj->setProperty("seed", 0);
                takeObj->setProperty("midi_path", juce::String());
                takeObj->setProperty("is_active", take.takeNumber == col.activeTakeNumber);
                takesArr.add(juce::var(takeObj.get()));
            }

            tracksObj->setProperty(trackKey, takesArr);
        }

        rootObj->setProperty("tracks", juce::var(tracksObj.get()));
        return juce::JSON::toString(juce::var(rootObj.get()), true);
    }

    void ProjectState::importMidiFile(const juce::File& midiFile)
    {
        juce::MidiFile midi;
        juce::FileInputStream stream(midiFile);
        
        if (stream.openedOk() && midi.readFrom(stream))
        {
            int timeFormat = midi.getTimeFormat();
            double ticksPerBeat = (timeFormat > 0) ? (double)timeFormat : 960.0;

            // Preserve the MIDI file's native tempo so exportToMidiFile() round-trips BPM cleanly
            double importedBpm = 0.0;
            for (int t = 0; t < midi.getNumTracks() && importedBpm <= 0.0; ++t)
            {
                if (const auto* track = midi.getTrack(t))
                {
                    for (int i = 0; i < track->getNumEvents(); ++i)
                    {
                        const auto& msg = track->getEventPointer(i)->message;
                        if (msg.isTempoMetaEvent())
                        {
                            const double spqn = msg.getTempoSecondsPerQuarterNote();
                            if (spqn > 0.0)
                            {
                                importedBpm = 60.0 / spqn;
                                break;
                            }
                        }
                    }
                }
            }
            if (importedBpm > 0.0)
                setGenerationBpm(importedBpm, false);

            // Build replacement MIXER and NOTES subtrees off-tree so ValueTree listeners
            // fire once per subtree swap instead of O(N) per-note/per-track callbacks.
            // Preserve existing linear Audio Tracks (and their AUDIO_CLIPS) across MIDI imports!
            juce::ValueTree newMixer(IDs::MIXER);
            juce::Array<juce::ValueTree> preservedAudioTracks;
            auto oldMixer = getMixerNode();
            if (oldMixer.isValid())
            {
                newMixer.copyPropertiesFrom(oldMixer, nullptr);
                for (int i = 0; i < oldMixer.getNumChildren(); ++i)
                {
                    auto child = oldMixer.getChild(i);
                    if (!child.hasType(IDs::TRACK))
                        newMixer.addChild(child.createCopy(), -1, nullptr);
                    else if (isAudioTrack(child))
                        preservedAudioTracks.add(child.createCopy());
                }
            }

            struct ParsedMidiTrack
            {
                int sourceTrackIndex = -1;
                juce::String rawTrackName;
                juce::String baseName;
                bool isTakeTrack = false;
                int takeNumber = 0;
                int firstProgram = -1;
                int firstMidiChannel = -1;
                bool isDrumChannel = false;
                std::vector<TakeNoteData> notes;
                std::vector<ExpressiveMidiEventData> expressiveEvents;
            };

            struct ImportTrackGroup
            {
                bool isMultiTakeGroup = false;
                juce::String baseName;
                std::vector<ParsedMidiTrack> entries;
            };

            std::vector<ImportTrackGroup> groups;
            std::map<juce::String, size_t> takeGroupIndexByLowerBase;

            // Pass 1: Parse note-bearing musical tracks and group sibling "<BaseName>_Take_<N>"
            // tracks into ONE collapsed instrument track per base instrument.
            for (int t = 0; t < midi.getNumTracks(); ++t)
            {
                const auto* track = midi.getTrack(t);
                if (track == nullptr)
                    continue;

                juce::MidiMessageSequence seq;
                // IMPORTANT: Use a large end time to include ALL events, not just time 0!
                seq.addSequence(*track, 0.0, 0.0, 1e10);
                seq.updateMatchedPairs();
                
                // Extract track name
                juce::String trackName = "Track " + juce::String(t + 1);
                for (int i = 0; i < track->getNumEvents(); ++i)
                {
                    const auto& msg = track->getEventPointer(i)->message;
                    if (msg.isTrackNameEvent())
                    {
                        trackName = msg.getTextFromTextMetaEvent();
                        if (trackName.isNotEmpty()) break;
                    }
                }

                ParsedMidiTrack parsed;
                parsed.sourceTrackIndex = t;
                parsed.rawTrackName = trackName;

                for (int i = 0; i < seq.getNumEvents(); ++i)
                {
                    auto* ev = seq.getEventPointer(i);
                    const double evStartBeats = juce::jmax(0.0, ev->message.getTimeStamp() / ticksPerBeat);

                    if (ev->message.isProgramChange())
                    {
                        const int prog = juce::jlimit(0, 127, ev->message.getProgramChangeNumber());
                        if (parsed.firstProgram < 0)
                        {
                            parsed.firstProgram = prog;
                            if (evStartBeats > 1e-6)
                                parsed.expressiveEvents.push_back({ "programChange", evStartBeats, 0, prog });
                        }
                        else
                        {
                            parsed.expressiveEvents.push_back({ "programChange", evStartBeats, 0, prog });
                        }
                    }
                    else if (ev->message.isPitchWheel())
                    {
                        const int pw = juce::jlimit(0, 16383, ev->message.getPitchWheelValue());
                        parsed.expressiveEvents.push_back({ "pitchWheel", evStartBeats, 0, pw });
                    }
                    else if (ev->message.isController())
                    {
                        const int cc = ev->message.getControllerNumber();
                        if (isExpressiveControllerNumber(cc))
                        {
                            const int val = juce::jlimit(0, 127, ev->message.getControllerValue());
                            parsed.expressiveEvents.push_back({ "cc", evStartBeats, cc, val });
                        }
                    }

                    if (ev->message.isNoteOn())
                    {
                        if (parsed.firstMidiChannel < 0)
                            parsed.firstMidiChannel = juce::jlimit(0, 15, ev->message.getChannel() - 1);
                        if (ev->message.getChannel() == 10)
                            parsed.isDrumChannel = true;

                        double start = evStartBeats;
                        double length = 0.25; // Default
                        if (auto* noteOff = ev->noteOffObject)
                            length = (noteOff->message.getTimeStamp() - ev->message.getTimeStamp()) / ticksPerBeat;

                        TakeNoteData nd;
                        nd.noteNumber = ev->message.getNoteNumber();
                        nd.startBeats = start;
                        nd.lengthBeats = juce::jmax(0.0, length);
                        nd.velocity = ev->message.getVelocity();
                        parsed.notes.push_back(nd);
                    }
                }

                if (parsed.notes.empty())
                    continue;

                juce::String parsedBaseName;
                int parsedTakeNumber = 0;
                if (parseTakeTrackSuffix(trackName, parsedBaseName, parsedTakeNumber))
                {
                    parsed.isTakeTrack = true;
                    parsed.baseName = parsedBaseName;
                    parsed.takeNumber = parsedTakeNumber;

                    const juce::String lowerBaseKey = parsedBaseName.toLowerCase();
                    auto existingIt = takeGroupIndexByLowerBase.find(lowerBaseKey);
                    if (existingIt != takeGroupIndexByLowerBase.end())
                    {
                        groups[existingIt->second].entries.push_back(std::move(parsed));
                    }
                    else
                    {
                        ImportTrackGroup grp;
                        grp.isMultiTakeGroup = true;
                        grp.baseName = parsedBaseName;
                        grp.entries.push_back(std::move(parsed));
                        takeGroupIndexByLowerBase[lowerBaseKey] = groups.size();
                        groups.push_back(std::move(grp));
                    }
                }
                else
                {
                    ImportTrackGroup grp;
                    grp.isMultiTakeGroup = false;
                    grp.baseName = trackName;
                    grp.entries.push_back(std::move(parsed));
                    groups.push_back(std::move(grp));
                }
            }

            // Pass 2: Build clean 1-track-per-instrument MIXER, active NOTES, MIDI_EVENTS, and take storage
            juce::ValueTree newNotes(IDs::NOTES);
            juce::ValueTree newMidiEvents(IDs::MIDI_EVENTS);
            std::map<int, TrackTakeCollection> newTrackTakesByIndex;
            int totalNotesAdded = 0;
            int displayTrackIndex = 0;
            int collapsedTakeTrackCount = 0;

            auto appendExpressiveEventsForTrack = [&](const std::vector<ExpressiveMidiEventData>& events, int trackIdx)
            {
                for (const auto& evData : events)
                {
                    juce::ValueTree evNode(IDs::MIDI_EVENT);
                    evNode.setProperty(IDs::eventType, evData.eventType, nullptr);
                    evNode.setProperty(IDs::start, evData.startBeats, nullptr);
                    evNode.setProperty(IDs::channel, trackIdx, nullptr);
                    evNode.setProperty(IDs::controller, evData.controller, nullptr);
                    evNode.setProperty(IDs::value, evData.value, nullptr);
                    newMidiEvents.addChild(evNode, -1, nullptr);
                }
            };

            for (auto& grp : groups)
            {
                if (grp.entries.empty())
                    continue;

                if (!grp.isMultiTakeGroup)
                {
                    // Single-take track: 100% identical to legacy import behavior
                    const auto& src = grp.entries.front();
                    const auto identity = parseImportedTrackIdentity(src.rawTrackName, src.firstProgram, src.isDrumChannel);

                    juce::ValueTree trackNode(IDs::TRACK);
                    trackNode.setProperty(IDs::index, displayTrackIndex, nullptr);
                    ensureTrackDefaults(trackNode);
                    trackNode.setProperty(IDs::name, identity.displayTrackName, nullptr);
                    trackNode.setProperty(IDs::midiSourceTrackIndex, src.sourceTrackIndex, nullptr);
                    if (src.firstMidiChannel >= 0)
                        trackNode.setProperty(IDs::midiChannel, src.firstMidiChannel, nullptr);
                    if (src.firstProgram >= 0)
                        trackNode.setProperty(IDs::midiProgram, src.firstProgram, nullptr);
                    if (identity.instrumentDisplayName.isNotEmpty())
                        trackNode.setProperty(IDs::midiInstrumentName, identity.instrumentDisplayName, nullptr);
                    if (identity.instrumentId.isNotEmpty())
                        trackNode.setProperty(IDs::instrumentId, identity.instrumentId, nullptr);
                    newMixer.addChild(trackNode, -1, nullptr);

                    for (const auto& nd : src.notes)
                    {
                        juce::ValueTree note(IDs::NOTE);
                        note.setProperty(IDs::noteNumber, nd.noteNumber, nullptr);
                        note.setProperty(IDs::start, nd.startBeats, nullptr);
                        note.setProperty(IDs::length, nd.lengthBeats, nullptr);
                        note.setProperty(IDs::velocity, nd.velocity, nullptr);
                        note.setProperty(IDs::channel, displayTrackIndex, nullptr);
                        newNotes.addChild(note, -1, nullptr);
                        totalNotesAdded++;
                    }
                    appendExpressiveEventsForTrack(src.expressiveEvents, displayTrackIndex);
                }
                else
                {
                    // Multi-take sibling group: sort takes 1..N, load Take 1 as initial active notes
                    std::stable_sort(grp.entries.begin(), grp.entries.end(),
                        [](const ParsedMidiTrack& a, const ParsedMidiTrack& b) {
                            return a.takeNumber < b.takeNumber;
                        });

                    // Deduplicate any duplicate takeNumber while keeping ascending order
                    std::vector<ParsedMidiTrack> uniqueTakes;
                    uniqueTakes.reserve(grp.entries.size());
                    for (auto& entry : grp.entries)
                    {
                        if (!uniqueTakes.empty() && uniqueTakes.back().takeNumber == entry.takeNumber)
                            uniqueTakes.back() = std::move(entry);
                        else
                            uniqueTakes.push_back(std::move(entry));
                    }

                    const ParsedMidiTrack* initialTake = &uniqueTakes.front();
                    for (const auto& tk : uniqueTakes)
                    {
                        if (tk.takeNumber == 1)
                        {
                            initialTake = &tk;
                            break;
                        }
                    }

                    const auto identity = parseImportedTrackIdentity(
                        grp.baseName, initialTake->firstProgram, initialTake->isDrumChannel);

                    juce::ValueTree trackNode(IDs::TRACK);
                    trackNode.setProperty(IDs::index, displayTrackIndex, nullptr);
                    ensureTrackDefaults(trackNode);
                    trackNode.setProperty(IDs::name, identity.displayTrackName, nullptr);
                    trackNode.setProperty(IDs::midiSourceTrackIndex, initialTake->sourceTrackIndex, nullptr);
                    trackNode.setProperty(IDs::activeTakeNumber, initialTake->takeNumber, nullptr);
                    if (initialTake->firstMidiChannel >= 0)
                        trackNode.setProperty(IDs::midiChannel, initialTake->firstMidiChannel, nullptr);
                    if (initialTake->firstProgram >= 0)
                        trackNode.setProperty(IDs::midiProgram, initialTake->firstProgram, nullptr);
                    if (identity.instrumentDisplayName.isNotEmpty())
                        trackNode.setProperty(IDs::midiInstrumentName, identity.instrumentDisplayName, nullptr);
                    if (identity.instrumentId.isNotEmpty())
                        trackNode.setProperty(IDs::instrumentId, identity.instrumentId, nullptr);
                    newMixer.addChild(trackNode, -1, nullptr);

                    for (const auto& nd : initialTake->notes)
                    {
                        juce::ValueTree note(IDs::NOTE);
                        note.setProperty(IDs::noteNumber, nd.noteNumber, nullptr);
                        note.setProperty(IDs::start, nd.startBeats, nullptr);
                        note.setProperty(IDs::length, nd.lengthBeats, nullptr);
                        note.setProperty(IDs::velocity, nd.velocity, nullptr);
                        note.setProperty(IDs::channel, displayTrackIndex, nullptr);
                        newNotes.addChild(note, -1, nullptr);
                        totalNotesAdded++;
                    }
                    appendExpressiveEventsForTrack(initialTake->expressiveEvents, displayTrackIndex);

                    TrackTakeCollection collection;
                    collection.baseTrackName = grp.baseName;
                    collection.displayTrackName = identity.displayTrackName;
                    collection.activeTakeNumber = initialTake->takeNumber;
                    collection.takes.reserve(uniqueTakes.size());
                    for (auto& tk : uniqueTakes)
                    {
                        TrackTakeData td;
                        td.takeNumber = tk.takeNumber;
                        td.takeId = "take_" + juce::String(tk.takeNumber).paddedLeft('0', 3);
                        td.originalTrackName = tk.rawTrackName;
                        td.notes = std::move(tk.notes);
                        td.rating = 0;
                        td.midiSourceTrackIndex = tk.sourceTrackIndex;
                        td.midiChannel = tk.firstMidiChannel;
                        td.midiProgram = tk.firstProgram;
                        collection.takes.push_back(std::move(td));
                    }
                    newTrackTakesByIndex[displayTrackIndex] = std::move(collection);
                    ++collapsedTakeTrackCount;
                }

                ++displayTrackIndex;
            }

            // Re-append preserved linear Audio Tracks after imported MIDI tracks with sequential indices
            for (auto& audioTrack : preservedAudioTracks)
            {
                audioTrack.setProperty(IDs::index, displayTrackIndex++, nullptr);
                ensureTrackDefaults(audioTrack);
                newMixer.addChild(audioTrack, -1, nullptr);
            }

            // Publish new take map BEFORE swapping MIXER/NOTES/MIDI_EVENTS so ValueTree listeners see updated takes immediately
            trackTakesByIndex = std::move(newTrackTakesByIndex);
            if (auto oldTakes = projectTree.getChildWithName(IDs::TAKES); oldTakes.isValid())
                projectTree.removeChild(oldTakes, nullptr);

            // Atomically swap MIXER first (so tracks are present when NOTES arrives), then NOTES and MIDI_EVENTS.
            const int mixerIdx = oldMixer.isValid() ? projectTree.indexOf(oldMixer) : -1;
            if (oldMixer.isValid())
                projectTree.removeChild(oldMixer, nullptr);
            projectTree.addChild(newMixer, mixerIdx, nullptr);

            auto oldNotes = projectTree.getChildWithName(IDs::NOTES);
            const int notesIdx = oldNotes.isValid() ? projectTree.indexOf(oldNotes) : -1;
            if (oldNotes.isValid())
                projectTree.removeChild(oldNotes, nullptr);
            projectTree.addChild(newNotes, notesIdx, nullptr);

            auto oldMidiEvents = projectTree.getChildWithName(IDs::MIDI_EVENTS);
            const int midiEventsIdx = oldMidiEvents.isValid() ? projectTree.indexOf(oldMidiEvents) : -1;
            if (oldMidiEvents.isValid())
                projectTree.removeChild(oldMidiEvents, nullptr);
            projectTree.addChild(newMidiEvents, midiEventsIdx, nullptr);

            undoManager.clearUndoHistory();
            isDirty = false;
            
            // Store stats for debug display
            lastImportStats = "Imported " + juce::String(totalNotesAdded) + " notes from " +
                             juce::String(displayTrackIndex) + " musical tracks";
            if (collapsedTakeTrackCount > 0)
                lastImportStats += " (" + juce::String(collapsedTakeTrackCount) + " multi-take tracks collapsed)";
        }
        else
        {
            lastImportStats = "FAILED to read MIDI";
        }
    }

    juce::MidiFile ProjectState::exportToMidiFile() const
    {
        juce::MidiFile midi;
        midi.setTicksPerQuarterNote(960);
        
        juce::MidiMessageSequence seq;
        std::vector<StagedMidiEvent> staged;
        size_t orderCounter = 0;

        // Emit native song tempo so Live Mix edits never snap back to 120 BPM
        const double exportBpm = getGenerationBpm(120.0);
        const int microsecondsPerQuarterNote = juce::jmax(1, (int)std::round(60000000.0 / exportBpm));
        staged.push_back({ 0, 0, orderCounter++, juce::MidiMessage::tempoMetaEvent(microsecondsPerQuarterNote) });

        // Map compact project trackIndex -> actual 0-based MIDI channel (never mapping melodic tracks to GM Drum Ch 9)
        const std::map<int, int> trackToMidiChannel = buildExportTrackToMidiChannelMap(projectTree);

        auto resolveMidiCh0 = [&](int trackIndex) -> int
        {
            if (auto it = trackToMidiChannel.find(trackIndex); it != trackToMidiChannel.end())
                return it->second;
            int fallback = juce::jlimit(0, 15, juce::jmax(0, trackIndex));
            if (fallback == 9)
                fallback = 10;
            return fallback;
        };

        // Gather expressive MIDI events and record any tick-0 program changes to avoid duplicate emission
        std::map<int, int> tickZeroProgramEventByTrack;
        auto midiEventsNode = projectTree.getChildWithName(IDs::MIDI_EVENTS);
        if (midiEventsNode.isValid())
        {
            for (const auto& evNode : midiEventsNode)
            {
                if (!evNode.hasType(IDs::MIDI_EVENT))
                    continue;
                const int trackIndex = (int)evNode.getProperty(IDs::channel, -1);
                if (trackIndex < 0 || isTrackAudio(trackIndex))
                    continue;

                const int ch = juce::jlimit(1, 16, resolveMidiCh0(trackIndex) + 1);
                if (evNode.getProperty(IDs::eventType).toString() == "programChange")
                {
                    const int tick = juce::jmax(0, (int)std::round(juce::jmax(0.0, (double)evNode.getProperty(IDs::start, 0.0)) * 960.0));
                    if (tick == 0)
                        tickZeroProgramEventByTrack[trackIndex] = juce::jlimit(0, 127, (int)evNode.getProperty(IDs::value, 0));
                }
                appendExpressiveEventToStaged(staged, orderCounter, evNode, ch);
            }
        }

        // Emit initial GM program changes at tick 0 (priority 2, strictly after Bank Select CC0/CC32 and before notes)
        auto mixerNode = projectTree.getChildWithName(IDs::MIXER);
        if (mixerNode.isValid())
        {
            for (const auto& child : mixerNode)
            {
                if (!child.hasType(IDs::TRACK) || isAudioTrack(child))
                    continue;
                const int idx = (int)child.getProperty(IDs::index, -1);
                if (idx < 0)
                    continue;
                const int midiCh0 = resolveMidiCh0(idx);

                if (child.hasProperty(IDs::midiProgram))
                {
                    const int prog = juce::jlimit(0, 127, (int)child.getProperty(IDs::midiProgram));
                    auto tzIt = tickZeroProgramEventByTrack.find(idx);
                    if (tzIt == tickZeroProgramEventByTrack.end() || tzIt->second != prog)
                        staged.push_back({ 0, 2, orderCounter++, juce::MidiMessage::programChange(midiCh0 + 1, prog) });
                }
            }
        }
        
        auto notesNode = projectTree.getChildWithName(IDs::NOTES);
        if (notesNode.isValid())
        {
            for (const auto& note : notesNode)
            {
                if (note.hasType(IDs::NOTE))
                {
                    int noteNum = note.getProperty(IDs::noteNumber);
                    double start = note.getProperty(IDs::start);
                    double length = note.getProperty(IDs::length);
                    int vel = note.getProperty(IDs::velocity);
                    int trackIndex = (int)note.getProperty(IDs::channel);
                    const juce::String noteClipId = note.getProperty(IDs::clipId).toString();
                    if (isNoteMutedByMidiClip(trackIndex, start, noteClipId))
                        continue;
                    const int midiCh0 = resolveMidiCh0(trackIndex);
                    int ch = juce::jlimit(1, 16, midiCh0 + 1);
                    
                    int startTicks = juce::jmax(0, (int)std::round(start * 960.0));
                    int endTicks = juce::jmax(startTicks, (int)std::round((start + length) * 960.0));
                    
                    staged.push_back({ startTicks, 5, orderCounter++, juce::MidiMessage::noteOn(ch, noteNum, (juce::uint8)vel) });
                    staged.push_back({ endTicks, 4, orderCounter++, juce::MidiMessage::noteOff(ch, noteNum) });
                }
            }
        }
        
        flushStagedToSequence(staged, seq);
        midi.addTrack(seq);
        
        return midi;
    }

    juce::MidiFile ProjectState::exportCompedMidiFile() const
    {
        if (trackTakesByIndex.empty())
            return exportToMidiFile();

        juce::MidiFile midi;
        midi.setTicksPerQuarterNote(960);

        // Track 0: tempo meta track
        const double exportBpm = getGenerationBpm(120.0);
        const int microsecondsPerQuarterNote = juce::jmax(1, (int)std::round(60000000.0 / exportBpm));
        juce::MidiMessageSequence tempoSeq;
        tempoSeq.addEvent(juce::MidiMessage::tempoMetaEvent(microsecondsPerQuarterNote), 0.0);
        midi.addTrack(tempoSeq);

        // Bucket active NOTES by track index
        std::map<int, std::vector<TakeNoteData>> notesByTrack;
        auto notesNode = projectTree.getChildWithName(IDs::NOTES);
        if (notesNode.isValid())
        {
            for (const auto& note : notesNode)
            {
                if (!note.hasType(IDs::NOTE))
                    continue;
                TakeNoteData nd;
                nd.noteNumber = (int)note.getProperty(IDs::noteNumber);
                nd.startBeats = (double)note.getProperty(IDs::start);
                nd.lengthBeats = juce::jmax(0.0, (double)note.getProperty(IDs::length));
                nd.velocity = (int)note.getProperty(IDs::velocity);
                const int trackIndex = (int)note.getProperty(IDs::channel);
                const juce::String noteClipId = note.getProperty(IDs::clipId).toString();
                if (isNoteMutedByMidiClip(trackIndex, nd.startBeats, noteClipId))
                    continue;
                notesByTrack[trackIndex].push_back(nd);
            }
        }

        // Bucket expressive MIDI_EVENTS by track index
        std::map<int, std::vector<juce::ValueTree>> midiEventsByTrack;
        auto midiEventsNode = projectTree.getChildWithName(IDs::MIDI_EVENTS);
        if (midiEventsNode.isValid())
        {
            for (const auto& evNode : midiEventsNode)
            {
                if (!evNode.hasType(IDs::MIDI_EVENT))
                    continue;
                const int trackIndex = (int)evNode.getProperty(IDs::channel, -1);
                if (trackIndex >= 0)
                    midiEventsByTrack[trackIndex].push_back(evNode);
            }
        }

        const std::map<int, int> trackToMidiChannel = buildExportTrackToMidiChannelMap(projectTree);

        // Collect MIDI tracks from MIXER ordered by track index
        std::vector<juce::ValueTree> midiTracks;
        auto mixerNode = projectTree.getChildWithName(IDs::MIXER);
        if (mixerNode.isValid())
        {
            for (const auto& child : mixerNode)
            {
                if (child.hasType(IDs::TRACK) && !isAudioTrack(child))
                    midiTracks.push_back(child);
            }
        }
        std::stable_sort(midiTracks.begin(), midiTracks.end(),
            [](const juce::ValueTree& a, const juce::ValueTree& b) {
                return (int)a.getProperty(IDs::index, 0) < (int)b.getProperty(IDs::index, 0);
            });

        // Emit ONE clean named MIDI track per instrument (active comped notes + expressive MIDI events)
        for (const auto& trackNode : midiTracks)
        {
            const int idx = (int)trackNode.getProperty(IDs::index, -1);
            if (idx < 0)
                continue;

            auto notesIt = notesByTrack.find(idx);
            if (notesIt == notesByTrack.end() || notesIt->second.empty())
                continue;

            auto chIt = trackToMidiChannel.find(idx);
            int midiCh0 = (chIt != trackToMidiChannel.end()) ? chIt->second : juce::jlimit(0, 15, idx);
            if (midiCh0 == 9 && !isDrumTrackNodeForExport(trackNode))
                midiCh0 = 10;
            const int ch = juce::jlimit(1, 16, midiCh0 + 1);

            juce::String cleanName = trackNode.getProperty(IDs::name).toString().trim();
            juce::String strippedBase;
            int ignoredTake = 0;
            if (parseTakeTrackSuffix(cleanName, strippedBase, ignoredTake))
                cleanName = strippedBase;
            if (cleanName.isEmpty())
                cleanName = "Track " + juce::String(idx + 1);

            std::vector<StagedMidiEvent> staged;
            size_t orderCounter = 0;
            staged.push_back({ 0, 0, orderCounter++, juce::MidiMessage::textMetaEvent(3, cleanName) });

            int tickZeroProgramEvent = -1;
            if (auto evIt = midiEventsByTrack.find(idx); evIt != midiEventsByTrack.end())
            {
                for (const auto& evNode : evIt->second)
                {
                    if (evNode.getProperty(IDs::eventType).toString() == "programChange")
                    {
                        const int tick = juce::jmax(0, (int)std::round(juce::jmax(0.0, (double)evNode.getProperty(IDs::start, 0.0)) * 960.0));
                        if (tick == 0)
                            tickZeroProgramEvent = juce::jlimit(0, 127, (int)evNode.getProperty(IDs::value, 0));
                    }
                    appendExpressiveEventToStaged(staged, orderCounter, evNode, ch);
                }
            }

            if (trackNode.hasProperty(IDs::midiProgram))
            {
                const int prog = juce::jlimit(0, 127, (int)trackNode.getProperty(IDs::midiProgram));
                if (tickZeroProgramEvent != prog)
                    staged.push_back({ 0, 2, orderCounter++, juce::MidiMessage::programChange(ch, prog) });
            }

            for (const auto& nd : notesIt->second)
            {
                const int startTicks = juce::jmax(0, (int)std::round(nd.startBeats * 960.0));
                const int endTicks = juce::jmax(startTicks, (int)std::round((nd.startBeats + nd.lengthBeats) * 960.0));
                staged.push_back({ startTicks, 5, orderCounter++, juce::MidiMessage::noteOn(ch, nd.noteNumber, (juce::uint8)nd.velocity) });
                staged.push_back({ endTicks, 4, orderCounter++, juce::MidiMessage::noteOff(ch, nd.noteNumber) });
            }

            juce::MidiMessageSequence trackSeq;
            flushStagedToSequence(staged, trackSeq);
            midi.addTrack(trackSeq);
        }

        return midi;
    }

    juce::MidiFile ProjectState::exportSingleTakeMidiFile(int trackIndex, int oneBasedTakeNumber) const
    {
        juce::MidiFile midi;
        auto it = trackTakesByIndex.find(trackIndex);
        if (it == trackTakesByIndex.end() || it->second.takes.empty())
            return midi;

        const auto& collection = it->second;
        const TrackTakeData* targetTake = nullptr;
        for (const auto& take : collection.takes)
        {
            if (take.takeNumber == oneBasedTakeNumber)
            {
                targetTake = &take;
                break;
            }
        }
        if (targetTake == nullptr)
            return midi;

        midi.setTicksPerQuarterNote(960);

        // Track 0: native song tempo meta track
        const double exportBpm = getGenerationBpm(120.0);
        const int microsecondsPerQuarterNote = juce::jmax(1, (int)std::round(60000000.0 / exportBpm));
        juce::MidiMessageSequence tempoSeq;
        tempoSeq.addEvent(juce::MidiMessage::tempoMetaEvent(microsecondsPerQuarterNote), 0.0);
        midi.addTrack(tempoSeq);

        // Resolve MIDI channel & program from targetTake with fallback to MIXER track node
        auto trackNode = findTrackNode(trackIndex);
        int midiCh0 = targetTake->midiChannel;
        if (midiCh0 < 0 && trackNode.isValid() && trackNode.hasProperty(IDs::midiChannel))
            midiCh0 = (int)trackNode.getProperty(IDs::midiChannel);
        if (midiCh0 < 0)
            midiCh0 = trackIndex;
        const int ch = juce::jlimit(1, 16, juce::jlimit(0, 15, midiCh0) + 1);

        int midiProg = targetTake->midiProgram;
        if (midiProg < 0 && trackNode.isValid() && trackNode.hasProperty(IDs::midiProgram))
            midiProg = (int)trackNode.getProperty(IDs::midiProgram);

        juce::String cleanName = collection.displayTrackName.trim();
        if (cleanName.isEmpty())
            cleanName = collection.baseTrackName.trim();
        if (cleanName.isEmpty())
            cleanName = "Track " + juce::String(trackIndex + 1);

        juce::MidiMessageSequence trackSeq;
        trackSeq.addEvent(juce::MidiMessage::textMetaEvent(3, cleanName), 0.0);
        if (midiProg >= 0)
            trackSeq.addEvent(juce::MidiMessage::programChange(ch, juce::jlimit(0, 127, midiProg)), 0.0);

        for (const auto& nd : targetTake->notes)
        {
            if (isNoteMutedByMidiClip(trackIndex, nd.startBeats))
                continue;
            const int startTicks = juce::jmax(0, (int)std::round(nd.startBeats * 960.0));
            const int endTicks = juce::jmax(startTicks + 1, (int)std::round((nd.startBeats + nd.lengthBeats) * 960.0));
            const auto vel = (juce::uint8)juce::jlimit(1, 127, nd.velocity);
            trackSeq.addEvent(juce::MidiMessage::noteOn(ch, juce::jlimit(0, 127, nd.noteNumber), vel), startTicks);
            trackSeq.addEvent(juce::MidiMessage::noteOff(ch, juce::jlimit(0, 127, nd.noteNumber)), endTicks);
        }

        trackSeq.sort();
        trackSeq.updateMatchedPairs();
        midi.addTrack(trackSeq);
        return midi;
    }

    //==============================================================================
    // FX Chain Management
    void ProjectState::setFXChainForBus(const juce::String& busName, const juce::String& chainJSON)
    {
        const juce::String trimmedBus = busName.trim();
        if (trimmedBus.isEmpty())
            return;

        // Canonicalize incoming JSON array so comparisons and XML round-trips are deterministic
        juce::Array<juce::var> canonicalIncoming;
        auto parsed = juce::JSON::parse(chainJSON);
        if (auto* chainArray = parsed.getArray())
        {
            for (const auto& fxVar : *chainArray)
            {
                auto* srcObj = fxVar.getDynamicObject();
                if (srcObj == nullptr)
                    continue;

                auto* fxObj = new juce::DynamicObject();
                juce::String unitId = srcObj->getProperty("id").toString();
                if (unitId.isEmpty())
                    unitId = juce::Uuid().toString();
                const juce::String unitType = srcObj->getProperty("type").toString();
                const juce::String displayNameStr = srcObj->hasProperty("display_name")
                    ? srcObj->getProperty("display_name").toString()
                    : srcObj->getProperty("displayName").toString();
                const bool enabledFlag = srcObj->hasProperty("enabled")
                    ? (bool)srcObj->getProperty("enabled")
                    : true;

                fxObj->setProperty("id", unitId);
                fxObj->setProperty("type", unitType);
                fxObj->setProperty("display_name", displayNameStr);
                fxObj->setProperty("enabled", enabledFlag);

                auto* paramsCopy = new juce::DynamicObject();
                if (auto* paramsObj = srcObj->getProperty("parameters").getDynamicObject())
                {
                    for (const auto& prop : paramsObj->getProperties())
                        paramsCopy->setProperty(prop.name, prop.value);
                }
                fxObj->setProperty("parameters", juce::var(paramsCopy));
                canonicalIncoming.add(juce::var(fxObj));
            }
        }

        // Avoid redundant undo transactions & ValueTree churn when the bus chain is unchanged
        const juce::String normalizedIncoming = juce::JSON::toString(juce::var(canonicalIncoming), true);
        const juce::String normalizedCurrent  = juce::JSON::toString(juce::JSON::parse(getFXChainForBus(trimmedBus)), true);
        if (normalizedIncoming == normalizedCurrent)
            return;

        auto fxChainsNode = getFXChainsNode();
        if (!fxChainsNode.isValid())
            return;

        // Find existing bus node if present
        juce::ValueTree busNode;
        for (auto child : fxChainsNode)
        {
            if (child.hasType(IDs::FX_BUS) && child.getProperty(IDs::bus).toString() == trimmedBus)
            {
                busNode = child;
                break;
            }
        }

        // Clearing to an empty chain removes the FX_BUS node so clean projects stay 100% fixture-compatible
        if (canonicalIncoming.isEmpty())
        {
            if (busNode.isValid())
            {
                undoManager.beginNewTransaction("Update FX Chain");
                fxChainsNode.removeChild(busNode, &undoManager);
            }
            return;
        }

        undoManager.beginNewTransaction("Update FX Chain");

        if (!busNode.isValid())
        {
            busNode = juce::ValueTree(IDs::FX_BUS);
            busNode.setProperty(IDs::bus, trimmedBus, nullptr);
            fxChainsNode.addChild(busNode, -1, &undoManager);
        }

        // Replace existing FX units
        busNode.removeAllChildren(&undoManager);

        for (const auto& fxVar : canonicalIncoming)
        {
            juce::ValueTree fxNode(IDs::FX_UNIT);
            fxNode.setProperty(IDs::id, fxVar.getProperty("id", "").toString(), nullptr);
            fxNode.setProperty(IDs::type, fxVar.getProperty("type", "").toString(), nullptr);
            fxNode.setProperty(IDs::displayName, fxVar.getProperty("display_name", "").toString(), nullptr);
            fxNode.setProperty(IDs::enabled, (bool)fxVar.getProperty("enabled", true), nullptr);

            // Store parameters as compact single-line JSON string for lossless XML attribute round-trips
            if (auto* paramsObj = fxVar.getProperty("parameters", juce::var()).getDynamicObject())
                fxNode.setProperty(IDs::parameters, juce::JSON::toString(juce::var(paramsObj), true), nullptr);

            busNode.addChild(fxNode, -1, &undoManager);
        }
    }

    juce::String ProjectState::getBusFXChainJson(const juce::String& bus) const
    {
        return getFXChainForBus(bus);
    }

    juce::String ProjectState::getTrackFXChainJson(int projectTrackIndex) const
    {
        if (projectTrackIndex < 0)
            return "[]";
        return getFXChainForBus(getMidiTrackFxBusKey(projectTrackIndex));
    }

    void ProjectState::setTrackFXChainJson(int projectTrackIndex, const juce::String& chainJson)
    {
        if (projectTrackIndex < 0)
            return;
        setFXChainForBus(getMidiTrackFxBusKey(projectTrackIndex), chainJson);
    }

    juce::String ProjectState::getAudioTrackFXChain(int audioTrackId, int legacyTrackIndex) const
    {
        if (audioTrackId > 0)
        {
            const juce::String stableJson = getFXChainForBus(getAudioTrackFxBusKey(audioTrackId));
            auto parsed = juce::JSON::parse(stableJson);
            if (auto* arr = parsed.getArray(); arr != nullptr && !arr->isEmpty())
                return stableJson;
        }
        if (legacyTrackIndex >= 0)
            return getFXChainForBus("track_" + juce::String(legacyTrackIndex));
        return "[]";
    }
    
    juce::String ProjectState::getFXChainForBus(const juce::String& busName) const
    {
        const juce::String trimmedBus = busName.trim();
        if (trimmedBus.isEmpty())
            return "[]";

        auto fxChainsNode = projectTree.getChildWithName(IDs::FX_CHAINS);
        if (!fxChainsNode.isValid()) return "[]";
        
        // Find bus node
        for (const auto& child : fxChainsNode)
        {
            if (child.hasType(IDs::FX_BUS) && child.getProperty(IDs::bus).toString() == trimmedBus)
            {
                juce::Array<juce::var> chainArray;
                
                for (const auto& fxNode : child)
                {
                    if (fxNode.hasType(IDs::FX_UNIT))
                    {
                        auto* fxObj = new juce::DynamicObject();
                        fxObj->setProperty("id", fxNode.getProperty(IDs::id).toString());
                        fxObj->setProperty("type", fxNode.getProperty(IDs::type).toString());
                        fxObj->setProperty("display_name", fxNode.getProperty(IDs::displayName).toString());
                        // Explicitly coerce to bool so XML reload ("0"/"1") always serializes as JSON boolean
                        fxObj->setProperty("enabled", (bool)fxNode.getProperty(IDs::enabled, true));
                        
                        // Parse parameters back from JSON string (always emit an object for schema consistency)
                        juce::String paramsStr = fxNode.getProperty(IDs::parameters).toString();
                        juce::var parsedParams = paramsStr.isNotEmpty() ? juce::JSON::parse(paramsStr) : juce::var();
                        if (parsedParams.getDynamicObject() != nullptr)
                            fxObj->setProperty("parameters", parsedParams);
                        else
                            fxObj->setProperty("parameters", juce::var(new juce::DynamicObject()));
                        
                        chainArray.add(juce::var(fxObj));
                    }
                }
                
                return juce::JSON::toString(juce::var(chainArray));
            }
        }
        
        return "[]";
    }
    
    juce::String ProjectState::getAllFXChainsJSON() const
    {
        auto* root = new juce::DynamicObject();
        
        root->setProperty("master", juce::JSON::parse(getFXChainForBus("master")));
        root->setProperty("drums", juce::JSON::parse(getFXChainForBus("drums")));
        root->setProperty("bass", juce::JSON::parse(getFXChainForBus("bass")));
        root->setProperty("melodic", juce::JSON::parse(getFXChainForBus("melodic")));

        auto fxChainsNode = projectTree.getChildWithName(IDs::FX_CHAINS);
        if (fxChainsNode.isValid())
        {
            auto* tracksObj = new juce::DynamicObject();
            auto* audioTracksObj = new juce::DynamicObject();
            bool hasTrackChains = false;
            bool hasAudioTrackChains = false;

            for (const auto& child : fxChainsNode)
            {
                if (!child.hasType(IDs::FX_BUS))
                    continue;
                const juce::String key = child.getProperty(IDs::bus).toString();
                if (key.startsWith("audio_track_"))
                {
                    auto parsed = juce::JSON::parse(getFXChainForBus(key));
                    if (auto* arr = parsed.getArray(); arr != nullptr && !arr->isEmpty())
                    {
                        audioTracksObj->setProperty(juce::Identifier(key.fromFirstOccurrenceOf("audio_track_", false, false)), parsed);
                        hasAudioTrackChains = true;
                    }
                }
                else if (key.startsWith("track_"))
                {
                    auto parsed = juce::JSON::parse(getFXChainForBus(key));
                    if (auto* arr = parsed.getArray(); arr != nullptr && !arr->isEmpty())
                    {
                        tracksObj->setProperty(juce::Identifier(key.fromFirstOccurrenceOf("track_", false, false)), parsed);
                        hasTrackChains = true;
                    }
                }
            }

            if (hasTrackChains)
                root->setProperty("tracks", juce::var(tracksObj));
            else
                delete tracksObj;

            if (hasAudioTrackChains)
                root->setProperty("audio_tracks", juce::var(audioTracksObj));
            else
                delete audioTracksObj;
        }
        
        return juce::JSON::toString(juce::var(root));
    }

    //==============================================================================
    // ValueTree::Listener overrides
    void ProjectState::valueTreePropertyChanged(juce::ValueTree& treeWhosePropertyHasChanged, const juce::Identifier& property)
    {
        juce::ignoreUnused(treeWhosePropertyHasChanged);
        if (property == IDs::mixerRevision)
            return;

        isDirty = true;
        DBG("Property changed: " << property.toString());
    }

    void ProjectState::valueTreeChildAdded(juce::ValueTree& parentTree, juce::ValueTree& childWhichHasBeenAdded) { isDirty = true; }
    void ProjectState::valueTreeChildRemoved(juce::ValueTree& parentTree, juce::ValueTree& childWhichHasBeenRemoved, int indexFromWhichChildWasRemoved) { isDirty = true; }
    void ProjectState::valueTreeChildOrderChanged(juce::ValueTree& parentTreeWhichHasChanged, int oldIndex, int newIndex) { isDirty = true; }
    void ProjectState::valueTreeParentChanged(juce::ValueTree& treeWhoseParentHasChanged) { isDirty = true; }
}
