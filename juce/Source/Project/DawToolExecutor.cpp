/*
  ==============================================================================

    DawToolExecutor.cpp

    Implementation of Slice 2 Direct DAW Tool Executor & Atomic Undo Engine.

  ==============================================================================
*/

#include "DawToolExecutor.h"
#include "../Audio/HybridInstrument.h"
#include "../Audio/InstrumentCatalog.h"
#include "../UI/Mixer/MixerFaderLaw.h"
#include <juce_audio_basics/juce_audio_basics.h>
#include <algorithm>
#include <cmath>
#include <vector>

namespace Project
{
    namespace
    {
        bool isPureDigits(const juce::String& s)
        {
            const auto t = s.trim();
            if (t.isEmpty())
                return false;
            for (int i = 0; i < t.length(); ++i)
            {
                if (!juce::CharacterFunctions::isDigit(t[i]))
                    return false;
            }
            return true;
        }

        double linearGainToDbRounded(float gain)
        {
            const double db = (gain <= 0.0001f)
                ? -60.0
                : juce::Decibels::gainToDecibels((double)gain, -60.0);
            return std::round(db * 10.0) / 10.0;
        }

        float dbToClampedLinearGain(float db)
        {
            const float clampedDb = juce::jlimit(UI::MixerFaderLaw::kMinGainDb, UI::MixerFaderLaw::kMaxGainDb, db);
            if (clampedDb <= -59.9f)
                return 0.0f;
            return juce::jlimit(0.0f, UI::MixerFaderLaw::kMaxLinearGain, juce::Decibels::decibelsToGain(clampedDb, -60.0f));
        }

        juce::String normalizeFxAlias(const juce::String& raw)
        {
            const auto s = raw.trim().toLowerCase();
            if (s == "comp") return "compressor";
            if (s == "rev") return "reverb";
            if (s == "sat" || s == "distortion") return "saturation";
            if (s == "lim") return "limiter";
            if (s == "equalizer") return "eq";
            return s;
        }

        std::vector<juce::ValueTree> getSortedTrackNodes(const juce::ValueTree& mixerNode)
        {
            std::vector<juce::ValueTree> tracks;
            if (!mixerNode.isValid())
                return tracks;

            for (int i = 0; i < mixerNode.getNumChildren(); ++i)
            {
                auto child = mixerNode.getChild(i);
                if (child.hasType(IDs::TRACK))
                    tracks.push_back(child);
            }
            std::stable_sort(tracks.begin(), tracks.end(),
                             [](const juce::ValueTree& a, const juce::ValueTree& b)
                             {
                                 return (int)a.getProperty(IDs::index, 0) < (int)b.getProperty(IDs::index, 0);
                             });
            return tracks;
        }

        juce::ValueTree resolveTrackNode(const juce::ValueTree& mixerNode, const juce::var& trackQueryVar, const juce::String& fallbackTarget)
        {
            if (!mixerNode.isValid())
                return {};

            auto tracks = getSortedTrackNodes(mixerNode);
            if (tracks.empty())
                return {};

            juce::var query = trackQueryVar;
            if (query.isVoid() || query.isUndefined() || query.toString().trim().isEmpty())
            {
                if (fallbackTarget.trim().isNotEmpty())
                    query = fallbackTarget.trim();
                else
                    return {};
            }

            // 1. Numeric index resolution (int / double / numeric string)
            if (query.isInt() || query.isInt64() || query.isDouble() || isPureDigits(query.toString()))
            {
                const int targetIdx = (int)query;
                for (const auto& t : tracks)
                {
                    if ((int)t.getProperty(IDs::index, -1) == targetIdx)
                        return t;
                }
                return {};
            }

            const juce::String nameQuery = query.toString().trim();
            if (nameQuery.isEmpty())
                return {};

            // 2. Exact case-insensitive match on track name
            for (const auto& t : tracks)
            {
                if (t.getProperty(IDs::name).toString().trim().equalsIgnoreCase(nameQuery))
                    return t;
            }

            // 3. Substring case-insensitive match on track name (e.g. "Rhodes" -> "Rhodes (Keys)", "Bass" -> "Upright Bass")
            for (const auto& t : tracks)
            {
                if (t.getProperty(IDs::name).toString().containsIgnoreCase(nameQuery))
                    return t;
            }

            // 4. Fallback match on midiInstrumentName or instrumentId
            for (const auto& t : tracks)
            {
                if (t.getProperty(IDs::midiInstrumentName).toString().containsIgnoreCase(nameQuery)
                    || t.getProperty(IDs::instrumentId).toString().containsIgnoreCase(nameQuery))
                {
                    return t;
                }
            }

            return {};
        }

        std::vector<juce::ValueTree> collectNotesForTrack(const juce::ValueTree& notesNode,
                                                          const juce::ValueTree& mixerNode,
                                                          const juce::ValueTree& trackNode)
        {
            std::vector<juce::ValueTree> matched;
            if (!notesNode.isValid() || !trackNode.isValid() || ProjectState::isAudioTrack(trackNode))
                return matched;

            const int trackIdx = (int)trackNode.getProperty(IDs::index, -1);
            const bool hasMidiCh = trackNode.hasProperty(IDs::midiChannel);
            const int midiCh = hasMidiCh ? (int)trackNode.getProperty(IDs::midiChannel, -1) : -1;

            // Primary: ProjectState stores 0-based track index in NOTE.c
            for (int i = 0; i < notesNode.getNumChildren(); ++i)
            {
                auto n = notesNode.getChild(i);
                if (n.hasType(IDs::NOTE) && (int)n.getProperty(IDs::channel, -1) == trackIdx)
                    matched.push_back(n);
            }

            if (!matched.empty())
                return matched;

            // Fallback: if track has explicit midiChannel != trackIdx and no notes were stored on trackIdx,
            // check whether notes were keyed by midiChannel directly (and not owned by another track's index).
            if (hasMidiCh && midiCh >= 0 && midiCh != trackIdx)
            {
                bool anotherTrackOwnsIndex = false;
                if (mixerNode.isValid())
                {
                    for (int i = 0; i < mixerNode.getNumChildren(); ++i)
                    {
                        auto other = mixerNode.getChild(i);
                        if (other.hasType(IDs::TRACK)
                            && !ProjectState::isAudioTrack(other)
                            && (int)other.getProperty(IDs::index, -1) == midiCh)
                        {
                            anotherTrackOwnsIndex = true;
                            break;
                        }
                    }
                }

                if (!anotherTrackOwnsIndex)
                {
                    for (int i = 0; i < notesNode.getNumChildren(); ++i)
                    {
                        auto n = notesNode.getChild(i);
                        if (n.hasType(IDs::NOTE) && (int)n.getProperty(IDs::channel, -1) == midiCh)
                            matched.push_back(n);
                    }
                }
            }

            return matched;
        }

        juce::ValueTree resolveFxBusNode(const juce::ValueTree& fxChainsNode,
                                         const juce::ValueTree& mixerNode,
                                         const juce::String& rawBusQuery)
        {
            if (!fxChainsNode.isValid())
                return {};

            const juce::String query = rawBusQuery.trim().isNotEmpty() ? rawBusQuery.trim() : juce::String("master");

            // 1. Direct case-insensitive match on FX_BUS.bus
            for (int i = 0; i < fxChainsNode.getNumChildren(); ++i)
            {
                auto bus = fxChainsNode.getChild(i);
                if (bus.hasType(IDs::FX_BUS) && bus.getProperty(IDs::bus).toString().trim().equalsIgnoreCase(query))
                    return bus;
            }

            // 2. Resolve query as a track name/index and map to its FX bus key (track_<idx> or audio_track_<id>)
            auto trackNode = resolveTrackNode(mixerNode, juce::var(query), {});
            if (trackNode.isValid())
            {
                const juce::String primaryKey = ProjectState::getTrackFxBusKey(trackNode);
                const juce::String legacyKey = "track_" + juce::String(juce::jmax(0, (int)trackNode.getProperty(IDs::index, 0)));
                for (int i = 0; i < fxChainsNode.getNumChildren(); ++i)
                {
                    auto bus = fxChainsNode.getChild(i);
                    if (!bus.hasType(IDs::FX_BUS))
                        continue;
                    const auto bName = bus.getProperty(IDs::bus).toString().trim();
                    if (bName.equalsIgnoreCase(primaryKey) || bName.equalsIgnoreCase(legacyKey))
                        return bus;
                }
            }

            return {};
        }

        juce::ValueTree resolveFxUnitNode(const juce::ValueTree& busNode, const juce::String& fxQuery)
        {
            if (!busNode.isValid() || fxQuery.trim().isEmpty())
                return {};

            const juce::String normQuery = normalizeFxAlias(fxQuery);

            // 1. Exact match on type or displayName
            for (int i = 0; i < busNode.getNumChildren(); ++i)
            {
                auto unit = busNode.getChild(i);
                if (!unit.hasType(IDs::FX_UNIT))
                    continue;
                const auto uType = normalizeFxAlias(unit.getProperty(IDs::type).toString());
                const auto uName = unit.getProperty(IDs::displayName).toString().trim().toLowerCase();
                if (uType == normQuery || uName == normQuery)
                    return unit;
            }

            // 2. Substring match on type or displayName
            for (int i = 0; i < busNode.getNumChildren(); ++i)
            {
                auto unit = busNode.getChild(i);
                if (!unit.hasType(IDs::FX_UNIT))
                    continue;
                const auto uType = normalizeFxAlias(unit.getProperty(IDs::type).toString());
                const auto uName = unit.getProperty(IDs::displayName).toString().trim().toLowerCase();
                if (uType.contains(normQuery) || uName.contains(normQuery))
                    return unit;
            }

            return {};
        }
    } // namespace

    //==============================================================================
    bool DawToolExecutor::isDestructiveTool(const juce::String& toolName)
    {
        const auto norm = toolName.trim().toLowerCase();
        return norm == "delete_track"
            || norm == "remove_track"
            || norm == "delete_audio_clip"
            || norm == "delete_clip"
            || norm == "clear_notes"
            || norm == "clear_project"
            || norm == "delete_notes"
            || norm == "delete_project"
            || norm == "delete_file";
    }

    bool DawToolExecutor::isAllowedTool(const juce::String& toolName)
    {
        const auto norm = toolName.trim().toLowerCase();
        return norm == "set_bpm"
            || norm == "set_key"
            || norm == "set_genre"
            || norm == "set_bars"
            || norm == "set_mastering_preset"
            || norm == "set_track_volume"
            || norm == "set_track_pan"
            || norm == "set_track_stereo_width"
            || norm == "set_track_mute"
            || norm == "set_track_solo"
            || norm == "set_fx_enabled"
            || norm == "set_fx_param"
            || norm == "transpose_track_notes"
            || norm == "scale_track_velocity"
            || norm == "quantize_track_notes"
            || norm == "create_hybrid_instrument"
            || norm == "tweak_hybrid_instrument"
            || norm == "assign_hybrid_instrument"
            || norm == "sandbox_exec";
    }

    //==============================================================================
    juce::var DawToolExecutor::captureDawStateVar(const AppState& appState)
    {
        auto& ps = const_cast<AppState&>(appState).getProjectState();
        const auto root = ps.getState();
        const auto genNode = root.getChildWithName(IDs::GENERATION);
        const auto mixerNode = root.getChildWithName(IDs::MIXER);
        const auto notesNode = root.getChildWithName(IDs::NOTES);
        const auto fxChainsNode = root.getChildWithName(IDs::FX_CHAINS);

        juce::DynamicObject::Ptr out = new juce::DynamicObject();

        int bpm = appState.getBPM();
        if ((bpm < 40 || bpm > 240) && genNode.isValid() && genNode.hasProperty(IDs::bpm))
            bpm = (int)genNode.getProperty(IDs::bpm, 90);
        juce::String key = appState.getKey().trim();
        if (key.isEmpty() && genNode.isValid())
            key = genNode.getProperty(IDs::key).toString().trim();
        juce::String genre = appState.getGenre().trim();
        if (genre.isEmpty() && genNode.isValid())
            genre = genNode.getProperty(IDs::genre).toString().trim();
        int bars = appState.getDurationBars();
        if (genNode.isValid() && genNode.hasProperty(IDs::bars))
        {
            const int storedBars = (int)genNode.getProperty(IDs::bars, bars);
            if (storedBars >= 4 && storedBars <= 32)
                bars = storedBars;
        }
        juce::String masteringPreset = "Clean";
        if (genNode.isValid() && genNode.hasProperty(IDs::masteringPreset))
        {
            const auto storedPreset = genNode.getProperty(IDs::masteringPreset).toString().trim();
            if (storedPreset.isNotEmpty())
                masteringPreset = storedPreset;
        }

        out->setProperty("bpm", bpm);
        out->setProperty("key", key);
        out->setProperty("genre", genre);
        out->setProperty("bars", bars);
        out->setProperty("mastering_preset", masteringPreset);

        // Tracks
        juce::Array<juce::var> tracksArr;
        auto sortedTracks = getSortedTrackNodes(mixerNode);
        for (const auto& t : sortedTracks)
        {
            const int idx = (int)t.getProperty(IDs::index, 0);
            const bool isAudio = ProjectState::isAudioTrack(t);
            const float vol = (float)(double)t.getProperty(IDs::volume, 0.8);
            const float pan = (float)(double)t.getProperty(IDs::pan, 0.0);
            const float width = (float)(double)t.getProperty(IDs::stereoWidth, 1.0);
            const bool muted = (bool)t.getProperty(IDs::mute, false);
            const bool soloed = (bool)t.getProperty(IDs::solo, false);
            const int midiCh = isAudio
                ? -1
                : (t.hasProperty(IDs::midiChannel) ? (int)t.getProperty(IDs::midiChannel, idx) : idx);
            const int noteCount = isAudio ? 0 : (int)collectNotesForTrack(notesNode, mixerNode, t).size();

            juce::DynamicObject::Ptr tObj = new juce::DynamicObject();
            tObj->setProperty("index", idx);
            tObj->setProperty("name", t.getProperty(IDs::name).toString());
            tObj->setProperty("track_type", isAudio ? juce::String("audio") : juce::String("midi"));
            tObj->setProperty("volume", std::round((double)vol * 1000.0) / 1000.0);
            tObj->setProperty("volume_db", linearGainToDbRounded(vol));
            tObj->setProperty("pan", std::round((double)pan * 1000.0) / 1000.0);
            tObj->setProperty("stereo_width", std::round((double)width * 1000.0) / 1000.0);
            tObj->setProperty("mute", muted);
            tObj->setProperty("solo", soloed);
            tObj->setProperty("midi_channel", midiCh);
            tObj->setProperty("note_count", noteCount);
            tracksArr.add(juce::var(tObj.get()));
        }
        out->setProperty("tracks", tracksArr);

        // FX Buses
        juce::Array<juce::var> fxBusesArr;
        if (fxChainsNode.isValid())
        {
            for (int i = 0; i < fxChainsNode.getNumChildren(); ++i)
            {
                auto bus = fxChainsNode.getChild(i);
                if (!bus.hasType(IDs::FX_BUS))
                    continue;

                juce::Array<juce::var> unitsArr;
                for (int u = 0; u < bus.getNumChildren(); ++u)
                {
                    auto unit = bus.getChild(u);
                    if (!unit.hasType(IDs::FX_UNIT))
                        continue;

                    juce::DynamicObject::Ptr uObj = new juce::DynamicObject();
                    uObj->setProperty("type", unit.getProperty(IDs::type).toString());
                    uObj->setProperty("display_name", unit.getProperty(IDs::displayName).toString());
                    uObj->setProperty("enabled", (bool)unit.getProperty(IDs::enabled, true));
                    unitsArr.add(juce::var(uObj.get()));
                }

                juce::DynamicObject::Ptr busObj = new juce::DynamicObject();
                busObj->setProperty("bus", bus.getProperty(IDs::bus).toString());
                busObj->setProperty("units", unitsArr);
                fxBusesArr.add(juce::var(busObj.get()));
            }
        }
        out->setProperty("fx_buses", fxBusesArr);

        return juce::var(out.get());
    }

    //==============================================================================
    void DawToolExecutor::syncAppStateFromProjectState(AppState& appState)
    {
        appState.syncGenerationFromProjectState();
        auto genNode = appState.getProjectState().getState().getChildWithName(IDs::GENERATION);
        if (genNode.isValid() && genNode.hasProperty(IDs::bars))
        {
            const int storedBars = (int)genNode.getProperty(IDs::bars, appState.getDurationBars());
            if (storedBars >= 4 && storedBars <= 32 && storedBars != appState.getDurationBars())
                appState.setDurationBars(storedBars);
        }
    }

    //==============================================================================
    juce::String DawToolExecutor::formatActionsSummaryLine(const std::vector<DawActionSpec>& actions)
    {
        if (actions.empty())
            return {};

        juce::StringArray items;
        const int maxDisplay = juce::jmin(6, (int)actions.size());
        for (int i = 0; i < maxDisplay; ++i)
        {
            const auto& a = actions[(size_t)i];
            if (a.summary.trim().isNotEmpty())
            {
                items.add(a.summary.trim());
            }
            else
            {
                juce::String item = a.toolName;
                if (a.target.trim().isNotEmpty())
                    item += " (" + a.target.trim() + ")";
                items.add(item);
            }
        }
        if ((int)actions.size() > maxDisplay)
            items.add("+" + juce::String((int)actions.size() - maxDisplay) + " more");

        return "[DAW Actions: " + items.joinIntoString(" | ") + "]";
    }

    //==============================================================================
    DawBatchResult DawToolExecutor::executeBatch(AppState& appState,
                                                 const std::vector<DawActionSpec>& actions,
                                                 const juce::String& transactionName)
    {
        DawBatchResult result;
        if (actions.empty())
            return result;

        auto& ps = appState.getProjectState();
        auto& undo = ps.getUndoManager();
        auto& root = ps.getState();

        auto genNode = root.getChildWithName(IDs::GENERATION);
        if (!genNode.isValid())
        {
            genNode = juce::ValueTree(IDs::GENERATION);
            root.addChild(genNode, -1, nullptr);
        }

        // Seed baseline GENERATION properties non-undoably BEFORE starting the batch
        // transaction so a single Undo always reverts cleanly back to the exact pre-batch state.
        if (!genNode.hasProperty(IDs::bpm))
            genNode.setProperty(IDs::bpm, appState.getBPM(), nullptr);
        if (!genNode.hasProperty(IDs::key))
            genNode.setProperty(IDs::key, appState.getKey(), nullptr);
        if (!genNode.hasProperty(IDs::genre))
            genNode.setProperty(IDs::genre, appState.getGenre(), nullptr);
        if (!genNode.hasProperty(IDs::bars))
            genNode.setProperty(IDs::bars, appState.getDurationBars(), nullptr);
        if (!genNode.hasProperty(IDs::masteringPreset))
            genNode.setProperty(IDs::masteringPreset, juce::String("Clean"), nullptr);

        auto mixerNode = ps.getMixerNode();
        auto notesNode = root.getChildWithName(IDs::NOTES);
        auto fxChainsNode = root.getChildWithName(IDs::FX_CHAINS);

        bool transactionStarted = false;
        auto ensureTransaction = [&]()
        {
            if (!transactionStarted)
            {
                undo.beginNewTransaction(transactionName.isNotEmpty()
                                         ? transactionName
                                         : juce::String("Apollo Agent DAW Actions"));
                transactionStarted = true;
            }
        };

        for (size_t idx = 0; idx < actions.size(); ++idx)
        {
            const auto& action = actions[idx];
            if ((int)idx >= kMaxActionsPerBatch)
            {
                ++result.skippedCount;
                result.rejectedReasons.add("Batch limit (16) exceeded for " + action.toolName);
                continue;
            }

            const juce::String tool = action.toolName.trim().toLowerCase();
            if (isDestructiveTool(tool))
            {
                ++result.skippedCount;
                result.rejectedReasons.add("Rejected destructive tool: " + tool);
                continue;
            }
            if (!isAllowedTool(tool))
            {
                ++result.skippedCount;
                result.rejectedReasons.add("Rejected unsupported tool: " + tool);
                continue;
            }

            auto* params = action.params.getDynamicObject();
            if (params == nullptr)
            {
                ++result.skippedCount;
                result.rejectedReasons.add("Missing params object for " + tool);
                continue;
            }

            //------------------------------------------------------------------
            // Slice 3.5 Isolated Sandbox Execution (never mutates ProjectState)
            //------------------------------------------------------------------
            if (tool == "sandbox_exec")
            {
                const juce::String scriptBody = params->getProperty("script").toString();
                if (scriptBody.trim().isEmpty())
                {
                    ++result.skippedCount;
                    result.rejectedReasons.add("sandbox_exec missing or empty script");
                    continue;
                }
                if (scriptBody.length() > 4000)
                {
                    ++result.skippedCount;
                    result.rejectedReasons.add("sandbox_exec script exceeds 4000 char limit");
                    continue;
                }

                if (params->hasProperty("network"))
                {
                    const auto netPolicy = params->getProperty("network").toString().trim().toLowerCase();
                    if (netPolicy.isNotEmpty() && netPolicy != "offline")
                    {
                        ++result.skippedCount;
                        result.rejectedReasons.add("sandbox_exec enforces offline network policy");
                        continue;
                    }
                }

                int timeoutS = 15;
                if (params->hasProperty("timeout_s"))
                {
                    const double rawTimeout = (double)params->getProperty("timeout_s");
                    if (std::isfinite(rawTimeout))
                        timeoutS = juce::jlimit(1, 30, (int)std::round(rawTimeout));
                }

                juce::String title = params->getProperty("title").toString().trim().substring(0, 120);
                if (title.isEmpty())
                    title = action.target.trim().substring(0, 120);
                if (title.isEmpty())
                    title = "Sandbox Script";

                result.hasSandboxScript = true;
                result.sandboxScriptTitle = title;
                result.sandboxScriptBody = scriptBody;
                result.sandboxTimeoutSeconds = timeoutS;
                ++result.appliedCount;
                result.appliedSummaries.add(action.summary.isNotEmpty()
                                            ? action.summary
                                            : ("Run sandbox script: " + title));
                continue;
            }

            //------------------------------------------------------------------
            // Transport / Global (Tier 1)
            //------------------------------------------------------------------
            if (tool == "set_bpm")
            {
                if (!params->hasProperty("bpm"))
                {
                    ++result.skippedCount;
                    result.rejectedReasons.add("set_bpm missing bpm");
                    continue;
                }
                const int bpm = juce::jlimit(40, 240, (int)std::round((double)params->getProperty("bpm")));
                ensureTransaction();
                genNode.setProperty(IDs::bpm, bpm, &undo);
                result.bpmChanged = true;
                result.newBpm = bpm;
                ++result.appliedCount;
                result.appliedSummaries.add(action.summary.isNotEmpty()
                                            ? action.summary
                                            : ("Set BPM to " + juce::String(bpm)));
                continue;
            }

            if (tool == "set_key")
            {
                const juce::String keyStr = params->getProperty("key").toString().trim().substring(0, 32);
                if (keyStr.isEmpty())
                {
                    ++result.skippedCount;
                    result.rejectedReasons.add("set_key missing key");
                    continue;
                }
                ensureTransaction();
                genNode.setProperty(IDs::key, keyStr, &undo);
                result.keyChanged = true;
                result.newKey = keyStr;
                ++result.appliedCount;
                result.appliedSummaries.add(action.summary.isNotEmpty()
                                            ? action.summary
                                            : ("Set key to " + keyStr));
                continue;
            }

            if (tool == "set_genre")
            {
                const juce::String genreStr = params->getProperty("genre").toString().trim().substring(0, 48);
                if (genreStr.isEmpty())
                {
                    ++result.skippedCount;
                    result.rejectedReasons.add("set_genre missing genre");
                    continue;
                }
                ensureTransaction();
                genNode.setProperty(IDs::genre, genreStr, &undo);
                result.genreChanged = true;
                result.newGenre = genreStr;
                ++result.appliedCount;
                result.appliedSummaries.add(action.summary.isNotEmpty()
                                            ? action.summary
                                            : ("Set genre to " + genreStr));
                continue;
            }

            if (tool == "set_bars")
            {
                if (!params->hasProperty("bars"))
                {
                    ++result.skippedCount;
                    result.rejectedReasons.add("set_bars missing bars");
                    continue;
                }
                const int barsVal = juce::jlimit(4, 32, (int)std::round((double)params->getProperty("bars")));
                ensureTransaction();
                genNode.setProperty(IDs::bars, barsVal, &undo);
                result.barsChanged = true;
                result.newBars = barsVal;
                ++result.appliedCount;
                result.appliedSummaries.add(action.summary.isNotEmpty()
                                            ? action.summary
                                            : ("Set length to " + juce::String(barsVal) + " bars"));
                continue;
            }

            if (tool == "set_mastering_preset")
            {
                const juce::String presetStr = params->getProperty("preset").toString().trim().substring(0, 64);
                if (presetStr.isEmpty())
                {
                    ++result.skippedCount;
                    result.rejectedReasons.add("set_mastering_preset missing preset");
                    continue;
                }
                ensureTransaction();
                genNode.setProperty(IDs::masteringPreset, presetStr, &undo);
                result.masteringPresetChanged = true;
                result.masteringPreset = presetStr;
                ++result.appliedCount;
                result.appliedSummaries.add(action.summary.isNotEmpty()
                                            ? action.summary
                                            : ("Set mastering preset to " + presetStr));
                continue;
            }

            //------------------------------------------------------------------
            // Mixer (Tier 1)
            //------------------------------------------------------------------
            if (tool == "set_track_volume"
                || tool == "set_track_pan"
                || tool == "set_track_stereo_width"
                || tool == "set_track_mute"
                || tool == "set_track_solo")
            {
                auto trackNode = resolveTrackNode(mixerNode, params->getProperty("track"), action.target);
                if (!trackNode.isValid())
                {
                    ++result.skippedCount;
                    result.rejectedReasons.add(tool + ": track not found (" + params->getProperty("track").toString() + ")");
                    continue;
                }

                const juce::String trackName = trackNode.getProperty(IDs::name).toString();

                if (tool == "set_track_volume")
                {
                    float newVol = (float)(double)trackNode.getProperty(IDs::volume, 0.8);
                    bool hasValidParam = false;
                    if (params->hasProperty("volume_db"))
                    {
                        newVol = dbToClampedLinearGain((float)(double)params->getProperty("volume_db"));
                        hasValidParam = true;
                    }
                    else if (params->hasProperty("delta_db"))
                    {
                        const float deltaDb = juce::jlimit(-24.0f, 12.0f, (float)(double)params->getProperty("delta_db"));
                        const float baseVol = (newVol > 0.0001f)
                            ? newVol
                            : juce::Decibels::decibelsToGain(-60.0f);
                        newVol = juce::jlimit(0.0f, Project::ProjectState::kMaxLinearGain, baseVol * juce::Decibels::decibelsToGain(deltaDb));
                        hasValidParam = true;
                    }
                    else if (params->hasProperty("volume"))
                    {
                        newVol = juce::jlimit(0.0f, Project::ProjectState::kMaxLinearGain, (float)(double)params->getProperty("volume"));
                        hasValidParam = true;
                    }

                    if (!hasValidParam)
                    {
                        ++result.skippedCount;
                        result.rejectedReasons.add("set_track_volume missing volume_db, delta_db, or volume");
                        continue;
                    }

                    ensureTransaction();
                    trackNode.setProperty(IDs::volume, newVol, &undo);
                    result.mixerChanged = true;
                    ++result.appliedCount;
                    result.appliedSummaries.add(action.summary.isNotEmpty()
                                                ? action.summary
                                                : ("Set " + trackName + " volume to "
                                                   + juce::String(linearGainToDbRounded(newVol), 1) + " dB"));
                    continue;
                }

                if (tool == "set_track_pan")
                {
                    if (!params->hasProperty("pan"))
                    {
                        ++result.skippedCount;
                        result.rejectedReasons.add("set_track_pan missing pan");
                        continue;
                    }
                    const float pan = juce::jlimit(-1.0f, 1.0f, (float)(double)params->getProperty("pan"));
                    ensureTransaction();
                    trackNode.setProperty(IDs::pan, pan, &undo);
                    result.mixerChanged = true;
                    ++result.appliedCount;
                    result.appliedSummaries.add(action.summary.isNotEmpty()
                                                ? action.summary
                                                : ("Set " + trackName + " pan to " + juce::String(pan, 2)));
                    continue;
                }

                if (tool == "set_track_stereo_width")
                {
                    if (!params->hasProperty("width"))
                    {
                        ++result.skippedCount;
                        result.rejectedReasons.add("set_track_stereo_width missing width");
                        continue;
                    }
                    const float width = juce::jlimit(0.0f, 2.0f, (float)(double)params->getProperty("width"));
                    ensureTransaction();
                    trackNode.setProperty(IDs::stereoWidth, width, &undo);
                    result.mixerChanged = true;
                    ++result.appliedCount;
                    result.appliedSummaries.add(action.summary.isNotEmpty()
                                                ? action.summary
                                                : ("Set " + trackName + " stereo width to "
                                                   + juce::String((int)std::round(width * 100.0f)) + "%"));
                    continue;
                }

                if (tool == "set_track_mute")
                {
                    const bool hasMuted = params->hasProperty("muted") || params->hasProperty("mute");
                    if (!hasMuted)
                    {
                        ++result.skippedCount;
                        result.rejectedReasons.add("set_track_mute missing muted");
                        continue;
                    }
                    const bool muted = params->hasProperty("muted")
                        ? (bool)params->getProperty("muted")
                        : (bool)params->getProperty("mute");
                    ensureTransaction();
                    trackNode.setProperty(IDs::mute, muted, &undo);
                    result.mixerChanged = true;
                    ++result.appliedCount;
                    result.appliedSummaries.add(action.summary.isNotEmpty()
                                                ? action.summary
                                                : ((muted ? juce::String("Mute ") : juce::String("Unmute ")) + trackName));
                    continue;
                }

                if (tool == "set_track_solo")
                {
                    const bool hasSolo = params->hasProperty("solo") || params->hasProperty("soloed");
                    if (!hasSolo)
                    {
                        ++result.skippedCount;
                        result.rejectedReasons.add("set_track_solo missing solo");
                        continue;
                    }
                    const bool solo = params->hasProperty("solo")
                        ? (bool)params->getProperty("solo")
                        : (bool)params->getProperty("soloed");
                    ensureTransaction();
                    trackNode.setProperty(IDs::solo, solo, &undo);
                    result.mixerChanged = true;
                    ++result.appliedCount;
                    result.appliedSummaries.add(action.summary.isNotEmpty()
                                                ? action.summary
                                                : ((solo ? juce::String("Solo ") : juce::String("Unsolo ")) + trackName));
                    continue;
                }
            }

            //------------------------------------------------------------------
            // FX Chains (Tier 1)
            //------------------------------------------------------------------
            if (tool == "set_fx_enabled" || tool == "set_fx_param")
            {
                const juce::String busQuery = params->getProperty("bus").toString().trim().isNotEmpty()
                    ? params->getProperty("bus").toString().trim()
                    : (action.target.trim().isNotEmpty() ? action.target.trim() : juce::String("master"));
                const juce::String fxQuery = params->getProperty("fx").toString().trim();

                auto busNode = resolveFxBusNode(fxChainsNode, mixerNode, busQuery);
                if (!busNode.isValid())
                {
                    ++result.skippedCount;
                    result.rejectedReasons.add(tool + ": FX bus not found (" + busQuery + ")");
                    continue;
                }

                auto unitNode = resolveFxUnitNode(busNode, fxQuery);
                if (!unitNode.isValid())
                {
                    ++result.skippedCount;
                    result.rejectedReasons.add(tool + ": FX unit not found (" + fxQuery + " on " + busQuery + ")");
                    continue;
                }

                const juce::String unitName = unitNode.getProperty(IDs::displayName).toString().isNotEmpty()
                    ? unitNode.getProperty(IDs::displayName).toString()
                    : unitNode.getProperty(IDs::type).toString();

                if (tool == "set_fx_enabled")
                {
                    if (!params->hasProperty("enabled"))
                    {
                        ++result.skippedCount;
                        result.rejectedReasons.add("set_fx_enabled missing enabled");
                        continue;
                    }
                    const bool enabled = (bool)params->getProperty("enabled");
                    ensureTransaction();
                    unitNode.setProperty(IDs::enabled, enabled, &undo);
                    result.fxChanged = true;
                    ++result.appliedCount;
                    result.appliedSummaries.add(action.summary.isNotEmpty()
                                                ? action.summary
                                                : ((enabled ? juce::String("Enable ") : juce::String("Bypass "))
                                                   + unitName + " on " + busNode.getProperty(IDs::bus).toString()));
                    continue;
                }

                if (tool == "set_fx_param")
                {
                    const juce::String paramKey = params->getProperty("param").toString().trim();
                    if (paramKey.isEmpty() || !params->hasProperty("value"))
                    {
                        ++result.skippedCount;
                        result.rejectedReasons.add("set_fx_param missing param or value");
                        continue;
                    }

                    const double rawVal = (double)params->getProperty("value");
                    if (!std::isfinite(rawVal))
                    {
                        ++result.skippedCount;
                        result.rejectedReasons.add("set_fx_param non-finite value");
                        continue;
                    }

                    juce::var parsedParams = juce::JSON::parse(unitNode.getProperty(IDs::parameters).toString());
                    juce::DynamicObject::Ptr paramsObj = parsedParams.getDynamicObject();
                    if (paramsObj == nullptr)
                        paramsObj = new juce::DynamicObject();

                    // Match existing key case-insensitively to avoid duplicate keys
                    juce::Identifier targetKey(paramKey);
                    for (const auto& prop : paramsObj->getProperties())
                    {
                        if (prop.name.toString().equalsIgnoreCase(paramKey))
                        {
                            targetKey = prop.name;
                            break;
                        }
                    }
                    paramsObj->setProperty(targetKey, rawVal);

                    ensureTransaction();
                    unitNode.setProperty(IDs::parameters, juce::JSON::toString(juce::var(paramsObj.get()), true), &undo);
                    result.fxChanged = true;
                    ++result.appliedCount;
                    result.appliedSummaries.add(action.summary.isNotEmpty()
                                                ? action.summary
                                                : ("Set " + unitName + " " + targetKey.toString()
                                                   + " = " + juce::String(rawVal, 2)));
                    continue;
                }
            }

            //------------------------------------------------------------------
            // Safe Tier 2 MIDI Operations
            //------------------------------------------------------------------
            if (tool == "transpose_track_notes"
                || tool == "scale_track_velocity"
                || tool == "quantize_track_notes")
            {
                auto trackNode = resolveTrackNode(mixerNode, params->getProperty("track"), action.target);
                if (!trackNode.isValid())
                {
                    ++result.skippedCount;
                    result.rejectedReasons.add(tool + ": track not found (" + params->getProperty("track").toString() + ")");
                    continue;
                }
                if (ProjectState::isAudioTrack(trackNode))
                {
                    ++result.skippedCount;
                    result.rejectedReasons.add(tool + ": target track is an audio track");
                    continue;
                }

                auto notes = collectNotesForTrack(notesNode, mixerNode, trackNode);
                if (notes.empty())
                {
                    ++result.skippedCount;
                    result.rejectedReasons.add(tool + ": no MIDI notes on track " + trackNode.getProperty(IDs::name).toString());
                    continue;
                }

                const juce::String trackName = trackNode.getProperty(IDs::name).toString();

                if (tool == "transpose_track_notes")
                {
                    if (!params->hasProperty("semitones"))
                    {
                        ++result.skippedCount;
                        result.rejectedReasons.add("transpose_track_notes missing semitones");
                        continue;
                    }
                    const int semitones = juce::jlimit(-24, 24, (int)std::round((double)params->getProperty("semitones")));
                    ensureTransaction();
                    for (auto& note : notes)
                    {
                        const int oldPitch = (int)note.getProperty(IDs::noteNumber, 60);
                        const int newPitch = juce::jlimit(0, 127, oldPitch + semitones);
                        note.setProperty(IDs::noteNumber, newPitch, &undo);
                    }
                    result.midiChanged = true;
                    ++result.appliedCount;
                    result.appliedSummaries.add(action.summary.isNotEmpty()
                                                ? action.summary
                                                : ("Transpose " + trackName + " "
                                                   + (semitones >= 0 ? "+" : "") + juce::String(semitones) + " st"));
                    continue;
                }

                if (tool == "scale_track_velocity")
                {
                    const bool hasFactor = params->hasProperty("factor");
                    const bool hasDelta = params->hasProperty("delta");
                    if (!hasFactor && !hasDelta)
                    {
                        ++result.skippedCount;
                        result.rejectedReasons.add("scale_track_velocity missing factor or delta");
                        continue;
                    }

                    const double factor = hasFactor
                        ? juce::jlimit(0.1, 2.0, (double)params->getProperty("factor"))
                        : 1.0;
                    const int delta = hasDelta
                        ? juce::jlimit(-64, 64, (int)std::round((double)params->getProperty("delta")))
                        : 0;

                    ensureTransaction();
                    for (auto& note : notes)
                    {
                        const int oldVel = (int)note.getProperty(IDs::velocity, 100);
                        int newVel = oldVel;
                        if (hasFactor)
                            newVel = (int)std::round((double)oldVel * factor);
                        else
                            newVel = oldVel + delta;
                        newVel = juce::jlimit(1, 127, newVel);
                        note.setProperty(IDs::velocity, newVel, &undo);
                    }
                    result.midiChanged = true;
                    ++result.appliedCount;
                    result.appliedSummaries.add(action.summary.isNotEmpty()
                                                ? action.summary
                                                : ("Adjust " + trackName + " velocity"));
                    continue;
                }

                if (tool == "quantize_track_notes")
                {
                    const double gridBeats = params->hasProperty("grid_beats")
                        ? juce::jlimit(0.0625, 2.0, (double)params->getProperty("grid_beats"))
                        : 0.25;
                    const double strength = params->hasProperty("strength")
                        ? juce::jlimit(0.0, 1.0, (double)params->getProperty("strength"))
                        : 1.0;

                    ensureTransaction();
                    for (auto& note : notes)
                    {
                        const double oldStart = (double)note.getProperty(IDs::start, 0.0);
                        const double snapped = std::round(oldStart / gridBeats) * gridBeats;
                        const double newStart = juce::jmax(0.0, oldStart + (snapped - oldStart) * strength);
                        note.setProperty(IDs::start, newStart, &undo);
                    }
                    result.midiChanged = true;
                    ++result.appliedCount;
                    result.appliedSummaries.add(action.summary.isNotEmpty()
                                                ? action.summary
                                                : ("Quantize " + trackName + " to " + juce::String(gridBeats, 3) + " beats"));
                    continue;
                }
            }

            //------------------------------------------------------------------
            // Grand Hybrid Instrument Tools (create / tweak / assign .apollo_inst)
            //------------------------------------------------------------------
            if (tool == "create_hybrid_instrument"
                || tool == "tweak_hybrid_instrument"
                || tool == "assign_hybrid_instrument")
            {
                auto applyPatchTweaks = [](mmg::HybridInstrumentPatch& patch, const juce::DynamicObject* pObj)
                {
                    if (pObj == nullptr)
                        return;
                    if (pObj->hasProperty("description"))
                        patch.description = pObj->getProperty("description").toString().substring(0, 240);
                    if (pObj->hasProperty("master_gain_db"))
                        patch.masterGainDb = static_cast<float>(static_cast<double>(pObj->getProperty("master_gain_db")));

                    if (auto* artObj = pObj->getProperty("articulation").getDynamicObject())
                    {
                        if (artObj->hasProperty("legato_mode"))
                            patch.articulation.legatoMode = mmg::HybridInstrumentPatch::legatoModeFromString(artObj->getProperty("legato_mode").toString());
                        if (artObj->hasProperty("portamento_ms"))
                            patch.articulation.portamentoMs = static_cast<float>(static_cast<double>(artObj->getProperty("portamento_ms")));
                        if (artObj->hasProperty("retrigger_on_legato"))
                            patch.articulation.retriggerOnLegato = static_cast<bool>(artObj->getProperty("retrigger_on_legato"));
                        if (artObj->hasProperty("vibrato_rate_hz"))
                            patch.articulation.vibratoRateHz = static_cast<float>(static_cast<double>(artObj->getProperty("vibrato_rate_hz")));
                        if (artObj->hasProperty("vibrato_depth_cents"))
                            patch.articulation.vibratoDepthCents = static_cast<float>(static_cast<double>(artObj->getProperty("vibrato_depth_cents")));
                        if (artObj->hasProperty("vibrato_delay_ms"))
                            patch.articulation.vibratoDelayMs = static_cast<float>(static_cast<double>(artObj->getProperty("vibrato_delay_ms")));
                        if (artObj->hasProperty("vibrato_mod_wheel_depth_cents"))
                            patch.articulation.vibratoModWheelDepthCents = static_cast<float>(static_cast<double>(artObj->getProperty("vibrato_mod_wheel_depth_cents")));
                        if (artObj->hasProperty("release_noise_type"))
                            patch.articulation.releaseNoiseType = mmg::HybridInstrumentPatch::releaseNoiseTypeFromString(artObj->getProperty("release_noise_type").toString());
                        if (artObj->hasProperty("release_noise_level"))
                            patch.articulation.releaseNoiseLevel = static_cast<float>(static_cast<double>(artObj->getProperty("release_noise_level")));
                        if (artObj->hasProperty("release_noise_tone"))
                            patch.articulation.releaseNoiseTone = static_cast<float>(static_cast<double>(artObj->getProperty("release_noise_tone")));
                        if (artObj->hasProperty("round_robin_depth"))
                            patch.articulation.roundRobinDepth = static_cast<float>(static_cast<double>(artObj->getProperty("round_robin_depth")));
                        if (artObj->hasProperty("round_robin_pitch_cents"))
                            patch.articulation.roundRobinPitchCents = static_cast<float>(static_cast<double>(artObj->getProperty("round_robin_pitch_cents")));
                        if (artObj->hasProperty("round_robin_brightness_pct"))
                            patch.articulation.roundRobinBrightnessPct = static_cast<float>(static_cast<double>(artObj->getProperty("round_robin_brightness_pct")));
                        if (artObj->hasProperty("round_robin_level_db"))
                            patch.articulation.roundRobinLevelDb = static_cast<float>(static_cast<double>(artObj->getProperty("round_robin_level_db")));
                    }

                    if (auto* bodyObj = pObj->getProperty("body_resonator").getDynamicObject())
                    {
                        if (bodyObj->hasProperty("preset"))
                        {
                            const auto preset = mmg::HybridInstrumentPatch::bodyPresetFromString(bodyObj->getProperty("preset").toString());
                            const float mix = bodyObj->hasProperty("mix")
                                ? static_cast<float>(static_cast<double>(bodyObj->getProperty("mix")))
                                : (patch.bodyResonator.mix > 0.05f ? patch.bodyResonator.mix : 0.42f);
                            patch.bodyResonator = mmg::BodyResonatorSpec::fromPreset(preset, mix);
                        }
                        if (bodyObj->hasProperty("mix"))
                            patch.bodyResonator.mix = static_cast<float>(static_cast<double>(bodyObj->getProperty("mix")));
                    }

                    if (auto* tweaksArr = pObj->getProperty("layer_tweaks").getArray())
                    {
                        for (const auto& tVar : *tweaksArr)
                        {
                            if (auto* tObj = tVar.getDynamicObject())
                            {
                                const int idx = static_cast<int>(tObj->getProperty("layer_index"));
                                if (idx < 0 || idx >= static_cast<int>(patch.layers.size()))
                                    continue;
                                auto& layer = patch.layers[static_cast<size_t>(idx)];
                                if (tObj->hasProperty("enabled"))          layer.enabled = static_cast<bool>(tObj->getProperty("enabled"));
                                if (tObj->hasProperty("level_db"))         layer.levelDb = static_cast<float>(static_cast<double>(tObj->getProperty("level_db")));
                                if (tObj->hasProperty("pan"))              layer.pan = static_cast<float>(static_cast<double>(tObj->getProperty("pan")));
                                if (tObj->hasProperty("detune_cents"))     layer.detuneCents = static_cast<float>(static_cast<double>(tObj->getProperty("detune_cents")));
                                if (tObj->hasProperty("filter_cutoff_hz")) layer.filterCutoffHz = static_cast<float>(static_cast<double>(tObj->getProperty("filter_cutoff_hz")));
                                if (tObj->hasProperty("filter_resonance")) layer.filterResonance = static_cast<float>(static_cast<double>(tObj->getProperty("filter_resonance")));
                            }
                        }
                    }

                    patch.clampToValidBounds();
                };

                if (tool == "assign_hybrid_instrument")
                {
                    auto trackNode = resolveTrackNode(mixerNode, params->getProperty("track"), action.target);
                    if (!trackNode.isValid() || ProjectState::isAudioTrack(trackNode))
                    {
                        ++result.skippedCount;
                        result.rejectedReasons.add("assign_hybrid_instrument: valid MIDI track not found");
                        continue;
                    }
                    const juce::String patchId = params->getProperty("patch_id").toString().trim();
                    auto resolved = mmg::HybridInstrumentPatch::resolveById(patchId);
                    if (!resolved.has_value())
                    {
                        ++result.skippedCount;
                        result.rejectedReasons.add("assign_hybrid_instrument: unknown patch_id (" + patchId + ")");
                        continue;
                    }

                    ensureTransaction();
                    trackNode.setProperty(IDs::midiInstrumentName, resolved->displayName, &undo);
                    trackNode.setProperty(IDs::instrumentId, resolved->id, &undo);
                    trackNode.setProperty(IDs::hybridInstrumentJson, resolved->toJsonString(false), &undo);
                    result.instrumentChanged = true;
                    result.lastHybridPatchId = resolved->id;
                    ++result.appliedCount;
                    result.appliedSummaries.add(action.summary.isNotEmpty()
                                                ? action.summary
                                                : ("Assign " + resolved->displayName + " to " + trackNode.getProperty(IDs::name).toString()));
                    continue;
                }

                if (tool == "create_hybrid_instrument")
                {
                    mmg::HybridInstrumentPatch patch;
                    const juce::String baseId = params->getProperty("base_template").toString().trim();
                    if (auto base = mmg::HybridInstrumentPatch::resolveById(baseId))
                    {
                        patch = *base;
                    }
                    else
                    {
                        const auto bank = mmg::HybridInstrumentPatch::getBuiltInFactoryPatches();
                        patch = bank.empty() ? mmg::HybridInstrumentPatch() : bank.front();
                    }

                    const juce::String dispName = params->getProperty("display_name").toString().trim();
                    if (dispName.isNotEmpty())
                        patch.displayName = dispName.substring(0, 80);
                    const juce::String family = params->getProperty("family").toString().trim();
                    if (family.isNotEmpty())
                        patch.family = family;
                    patch.id = "user_inst:" + mmg::HybridInstrumentPatch::slugify(patch.displayName);
                    patch.author = "Apollo Producer Agent";

                    if (auto* lArr = params->getProperty("layers").getArray())
                    {
                        if (!lArr->isEmpty())
                        {
                            patch.layers.clear();
                            const int n = juce::jmin(mmg::HybridInstrumentPatch::kMaxLayers, lArr->size());
                            for (int i = 0; i < n; ++i)
                                patch.layers.push_back(mmg::HybridLayerSpec::fromJsonVar(lArr->getReference(i), i));
                        }
                    }

                    applyPatchTweaks(patch, params);

                    const bool saveDisk = !params->hasProperty("save_to_disk")
                        || static_cast<bool>(params->getProperty("save_to_disk"));
                    if (saveDisk)
                    {
                        const auto outFile = mmg::HybridInstrumentPatch::getDefaultInstrumentsDir()
                            .getChildFile(mmg::HybridInstrumentPatch::slugify(patch.displayName) + ".apollo_inst");
                        mmg::HybridInstrumentPatch::saveToFile(patch, outFile);
                    }

                    auto trackNode = resolveTrackNode(mixerNode, params->getProperty("track"), action.target);
                    if (trackNode.isValid() && !ProjectState::isAudioTrack(trackNode))
                    {
                        ensureTransaction();
                        trackNode.setProperty(IDs::midiInstrumentName, patch.displayName, &undo);
                        trackNode.setProperty(IDs::instrumentId, patch.id, &undo);
                        trackNode.setProperty(IDs::hybridInstrumentJson, patch.toJsonString(false), &undo);
                    }

                    result.instrumentChanged = true;
                    result.lastHybridPatchId = patch.id;
                    ++result.appliedCount;
                    result.appliedSummaries.add(action.summary.isNotEmpty()
                                                ? action.summary
                                                : ("Create hybrid instrument " + patch.displayName + " (" + patch.id + ")"));
                    continue;
                }

                if (tool == "tweak_hybrid_instrument")
                {
                    auto trackNode = resolveTrackNode(mixerNode, params->getProperty("track"), action.target);
                    if (!trackNode.isValid() || ProjectState::isAudioTrack(trackNode))
                    {
                        ++result.skippedCount;
                        result.rejectedReasons.add("tweak_hybrid_instrument: valid MIDI track not found");
                        continue;
                    }

                    std::optional<mmg::HybridInstrumentPatch> patch;
                    const juce::String existingJson = trackNode.getProperty(IDs::hybridInstrumentJson).toString().trim();
                    if (existingJson.isNotEmpty())
                        patch = mmg::HybridInstrumentPatch::fromJsonString(existingJson);
                    if (!patch.has_value())
                    {
                        const juce::String instId = trackNode.getProperty(IDs::instrumentId).toString().trim();
                        if (mmg::HybridInstrumentPatch::isHybridInstrumentId(instId))
                            patch = mmg::HybridInstrumentPatch::resolveById(instId);
                    }
                    if (!patch.has_value())
                    {
                        const auto bank = mmg::HybridInstrumentPatch::getBuiltInFactoryPatches();
                        patch = bank.empty() ? mmg::HybridInstrumentPatch() : bank.front();
                    }

                    applyPatchTweaks(*patch, params);

                    ensureTransaction();
                    trackNode.setProperty(IDs::midiInstrumentName, patch->displayName, &undo);
                    trackNode.setProperty(IDs::instrumentId, patch->id, &undo);
                    trackNode.setProperty(IDs::hybridInstrumentJson, patch->toJsonString(false), &undo);
                    result.instrumentChanged = true;
                    result.lastHybridPatchId = patch->id;
                    ++result.appliedCount;
                    result.appliedSummaries.add(action.summary.isNotEmpty()
                                                ? action.summary
                                                : ("Tweak hybrid instrument on " + trackNode.getProperty(IDs::name).toString()));
                    continue;
                }
            }
        }

        if (result.appliedCount > 0)
        {
            syncAppStateFromProjectState(appState);
            appState.notifySessionContextChanged();
        }

        return result;
    }
}
