/*
  ==============================================================================

    Messages.h
    
    Data structures for OSC communication with Python backend.

  ==============================================================================
*/

#pragma once

#include <juce_core/juce_core.h>
#include <array>
#include <cmath>
#include <map>
#include <vector>
#include "../UI/Agent/AgentTypes.h"

//==============================================================================
/**
    Protocol version for OSC message compatibility.
    Increment when making breaking changes to message structure.
*/
static constexpr int SCHEMA_VERSION = 1;

//==============================================================================
/**
    Request to generate music from a text prompt.
*/
struct GenerationRequest
{
    juce::String requestId;         // UUID for request/response correlation
    int schemaVersion = SCHEMA_VERSION;
    juce::String prompt;
    juce::String genre;             // Genre ID from GenreSelector (e.g., "g_funk", "trap")
    int bpm = 0;                    // 0 = auto-detect
    int bars = 8;                   // Number of bars to generate
    double durationSeconds = 0.0;   // Optional requested song duration in seconds (> 0 to emit)
    bool explicitDuration = false;  // True when user/prompt explicitly chose duration/bars
    bool vocalPocket = false;       // Optional vocal-ready pocket carving mode
    juce::String genreMixJson;      // Optional serialized GenreMixRecipeV1 JSON object
    int numTakes = 1;               // Number of takes per track (1 = disabled)
    juce::String key;               // Empty = auto-detect
    juce::String mode;              // Optional scale mode (e.g., "minor", "major", "dorian")
    juce::String outputDir;
    juce::StringArray instrumentPaths;
    juce::String soundfontPath;
    juce::String referenceUrl;
    int referenceBpm = 0;           // Optional reference BPM hint (> 0 to emit)
    juce::String referenceKey;      // Optional reference key hint
    juce::String referenceGenre;    // Optional reference genre hint
    juce::String scorePlanJson;     // Optional serialized score_plan_v1 JSON object
    juce::String plannerProvider;   // Optional canonical planner provider ID (e.g. "antigravity_acp")
    juce::String plannerProviderLabel; // Optional clean UI label (e.g. "Antigravity CLI (ACP)")
    juce::var options;             // Optional Phase 5.2 per-request overrides
    bool renderAudio = true;
    bool exportStems = false;
    bool exportMpc = false;
    bool verbose = false;
    
    /**
        Generate a new unique request ID using UUID.
    */
    void generateRequestId()
    {
        requestId = juce::Uuid().toString();
    }
    
    juce::String toJson() const
    {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        
        obj->setProperty("request_id", requestId);
        obj->setProperty("schema_version", schemaVersion);
        obj->setProperty("prompt", prompt);
        obj->setProperty("genre", genre);
        obj->setProperty("bpm", bpm);
        obj->setProperty("bars", bars);
        if (durationSeconds > 0.0)
            obj->setProperty("duration_seconds", durationSeconds);
        if (explicitDuration)
            obj->setProperty("explicit_duration", true);
        if (vocalPocket)
            obj->setProperty("vocal_pocket", true);
        obj->setProperty("num_takes", numTakes);
        obj->setProperty("key", key);
        if (mode.isNotEmpty())
            obj->setProperty("mode", mode);
        obj->setProperty("output_dir", outputDir);
        obj->setProperty("soundfont", soundfontPath);
        obj->setProperty("reference_url", referenceUrl);
        if (referenceBpm > 0)
            obj->setProperty("reference_bpm", referenceBpm);
        if (referenceKey.isNotEmpty())
            obj->setProperty("reference_key", referenceKey);
        if (referenceGenre.isNotEmpty())
            obj->setProperty("reference_genre", referenceGenre);
        if (scorePlanJson.isNotEmpty())
        {
            auto parsedPlan = juce::JSON::parse(scorePlanJson);
            if (parsedPlan.isObject())
                obj->setProperty("score_plan", parsedPlan);
        }
        if (plannerProvider.trim().isNotEmpty())
            obj->setProperty("planner_provider", plannerProvider.trim());
        if (plannerProviderLabel.trim().isNotEmpty())
            obj->setProperty("planner_provider_label", plannerProviderLabel.trim());
        juce::var parsedGenreMix;
        bool hasValidGenreMix = false;
        if (genreMixJson.isNotEmpty())
        {
            parsedGenreMix = juce::JSON::parse(genreMixJson);
            if (parsedGenreMix.isObject())
            {
                hasValidGenreMix = true;
                obj->setProperty("genre_mix", parsedGenreMix);
            }
        }
        if (durationSeconds > 0.0 || explicitDuration || vocalPocket || hasValidGenreMix)
        {
            juce::DynamicObject::Ptr mergedOptions = new juce::DynamicObject();
            if (auto* existingOpts = options.getDynamicObject())
            {
                for (const auto& prop : existingOpts->getProperties())
                    mergedOptions->setProperty(prop.name, prop.value);
            }
            if (durationSeconds > 0.0)
                mergedOptions->setProperty("duration_seconds", durationSeconds);
            if (explicitDuration)
                mergedOptions->setProperty("explicit_duration", true);
            if (vocalPocket)
                mergedOptions->setProperty("vocal_pocket", true);
            if (hasValidGenreMix)
                mergedOptions->setProperty("genre_mix", parsedGenreMix);
            obj->setProperty("options", juce::var(mergedOptions.get()));
        }
        else if (options.isObject() || options.isArray())
        {
            obj->setProperty("options", options);
        }
        obj->setProperty("render_audio", renderAudio);
        obj->setProperty("export_stems", exportStems);
        obj->setProperty("export_mpc", exportMpc);
        obj->setProperty("verbose", verbose);
        
        juce::Array<juce::var> paths;
        for (const auto& path : instrumentPaths)
            paths.add(path);
        obj->setProperty("instruments", paths);
        
        return juce::JSON::toString(juce::var(obj.get()), true);
    }
};

//==============================================================================
/**
    Request to regenerate a specific section of an existing project.
    Used for iterating on individual sections without regenerating the whole track.
*/
struct RegenerationRequest
{
    juce::String requestId;
    int schemaVersion = SCHEMA_VERSION;
    
    int startBar = 0;               // 0-indexed starting bar
    int endBar = 4;                 // 0-indexed ending bar (exclusive)
    juce::StringArray tracks;       // Empty = all tracks; otherwise specific track names
    juce::String seedStrategy = "new"; // "new" for fresh, "derived" to vary existing
    juce::String prompt;            // Optional override prompt for this section
    
    // Generation context
    int bpm = 0;
    juce::String key;
    juce::String mode;
    juce::String genre;

    // Optional Phase 5.2 per-request overrides (merged into options)
    juce::var extraOptions;
    
    void generateRequestId()
    {
        requestId = juce::Uuid().toString();
    }
    
    juce::String toJson() const
    {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        
        obj->setProperty("request_id", requestId);
        obj->setProperty("schema_version", schemaVersion);
        obj->setProperty("start_bar", startBar);
        obj->setProperty("end_bar", endBar);
        obj->setProperty("seed_strategy", seedStrategy);
        obj->setProperty("prompt", prompt);
        
        juce::Array<juce::var> trackList;
        for (const auto& track : tracks)
            trackList.add(track);
        obj->setProperty("tracks", trackList);
        
        // Options object for generation context
        juce::DynamicObject::Ptr options = new juce::DynamicObject();
        options->setProperty("bpm", bpm);
        options->setProperty("key", key);
        options->setProperty("mode", mode);
        options->setProperty("genre", genre);

        if (extraOptions.isObject())
        {
            if (auto* extra = extraOptions.getDynamicObject())
            {
                for (const auto& prop : extra->getProperties())
                    options->setProperty(prop.name, prop.value);
            }
        }
        obj->setProperty("options", juce::var(options.get()));
        
        return juce::JSON::toString(juce::var(obj.get()), true);
    }
};

//==============================================================================
/**
    Result of a generation request.
*/
struct GenerationResult
{
    juce::String taskId;
    juce::String requestId;         // Correlates with original request
    bool success = false;
    
    juce::String midiPath;
    juce::String audioPath;
    juce::String renderReportPath;
    juce::String rendererPath;
    juce::String pipelineStagesJson;
    juce::String trackProgramsJson;
    juce::StringArray stemPaths;
    juce::String mpcPath;
    
    // Metadata
    int bpm = 0;
    juce::String key;
    juce::String genre;
    juce::String orchestralStagePreset;
    juce::String orchestralStagePresetResolved;
    juce::StringArray sections;
    // Slice 7.5: Structured 1-based inclusive sections from /complete (preserves Bridge, Solo, bars)
    std::vector<CritiqueSectionSpec> sectionSpecs;
    // Slice 7.5: Optional targeted /regenerate completion metadata
    bool isRegeneration = false;
    int regeneratedStartBar = -1; // 1-based inclusive when > 0
    int regeneratedEndBar = -1;   // 1-based inclusive when > 0
    juce::StringArray regeneratedTracks;
    int changedNoteCount = 0;     // Count of notes updated in targeted /regenerate window
    
    // Stats
    float duration = 0.0f;
    int samplesGenerated = 0;
    
    // Instruments used (from backend)
    juce::var instrumentsUsed;

    // Additive InstrumentPatch metadata (bounded preview/default-synth subset source)
    juce::var instrumentPatches;

    // Additive Slice 5A/6.5 verifier diagnostic & audio audit payloads (optional, SCHEMA_VERSION = 1 compatible)
    bool hasVerifierDiagnostic = false;
    VerifierDiagnosticInfo verifierDiagnostic;
    juce::String verifierDiagnosticJson;
    juce::String audioAuditJson;

    // Additive Slice 11 AI Co-Producer synth macros & motif diagnostics payloads (optional, SCHEMA_VERSION = 1)
    juce::String synthMacrosJson;
    juce::String motifDiagnosticsJson;

    struct AiSynthMacroTrackSpec
    {
        int trackIndex = -1;
        juce::String trackName;
        juce::String trackRole;
        juce::String preset;
        juce::String source;
        std::array<bool, 8> hasMacro { false, false, false, false, false, false, false, false };
        std::array<float, 8> macros { 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f };
        juce::String macrosJson;
    };

    static std::vector<AiSynthMacroTrackSpec> parseAiSynthMacros(const juce::String& synthMacrosPayload)
    {
        std::vector<AiSynthMacroTrackSpec> out;
        if (synthMacrosPayload.trim().isEmpty())
            return out;

        const auto parsed = juce::JSON::parse(synthMacrosPayload);
        auto* root = parsed.getDynamicObject();
        auto* tracksArr = root != nullptr ? root->getProperty("tracks").getArray() : nullptr;
        if (tracksArr == nullptr)
            return out;

        static constexpr const char* kMacroKeys[8] = {
            "tone", "resonance", "drive", "attack", "release", "glide", "breath", "space"
        };

        for (const auto& entryVar : *tracksArr)
        {
            auto* entry = entryVar.getDynamicObject();
            if (entry == nullptr)
                continue;

            AiSynthMacroTrackSpec spec;
            spec.preset = entry->getProperty("preset").toString().trim();
            spec.source = entry->getProperty("source").toString().trim();
            if (spec.preset.isEmpty())
                continue;

            if (auto* ref = entry->getProperty("track_ref").getDynamicObject())
            {
                if (ref->hasProperty("index"))
                    spec.trackIndex = static_cast<int>(ref->getProperty("index"));
                spec.trackName = ref->getProperty("name").toString().trim();
                spec.trackRole = ref->getProperty("role").toString().trim();
            }

            const auto macrosVar = entry->getProperty("macros");
            if (auto* mObj = macrosVar.getDynamicObject())
            {
                bool anyMacro = false;
                for (int i = 0; i < 8; ++i)
                {
                    if (!mObj->hasProperty(kMacroKeys[i]))
                        continue;
                    const float raw = static_cast<float>(static_cast<double>(mObj->getProperty(kMacroKeys[i])));
                    if (std::isfinite(raw))
                    {
                        spec.hasMacro[static_cast<size_t>(i)] = true;
                        spec.macros[static_cast<size_t>(i)] = juce::jlimit(0.0f, 1.0f, raw);
                        anyMacro = true;
                    }
                }
                if (anyMacro)
                    spec.macrosJson = juce::JSON::toString(macrosVar, true);
            }

            out.push_back(std::move(spec));
        }
        return out;
    }

    // Takes (for TakeLanePanel)
    juce::String takesJson;  // JSON array of take data
    
    // Error info
    int errorCode = 0;
    juce::String errorMessage;
    
    static GenerationResult fromJson(const juce::String& jsonStr)
    {
        GenerationResult result;
        
        auto json = juce::JSON::parse(jsonStr);
        if (!json.isObject())
            return result;
        
        auto* obj = json.getDynamicObject();
        if (!obj)
            return result;
        
        result.taskId = obj->getProperty("task_id").toString();
        result.requestId = obj->getProperty("request_id").toString();
        result.success = obj->getProperty("success");
        
        result.midiPath = obj->getProperty("midi_path").toString();
        result.audioPath = obj->getProperty("audio_path").toString();
        result.renderReportPath = obj->getProperty("render_report_path").toString();
        result.rendererPath = obj->getProperty("renderer_path").toString();
        if (auto stages = obj->getProperty("pipeline_stages"); stages.isObject() || stages.isArray())
            result.pipelineStagesJson = juce::JSON::toString(stages, true);
        if (auto programs = obj->getProperty("track_programs"); programs.isObject() || programs.isArray())
            result.trackProgramsJson = juce::JSON::toString(programs, true);
        result.mpcPath = obj->getProperty("mpc_path").toString();
        
        if (auto stems = obj->getProperty("stems_path"); stems.isArray())
        {
            for (int i = 0; i < stems.size(); ++i)
                result.stemPaths.add(stems[i].toString());
        }
        else if (stems.isString())
        {
            auto stemsStr = stems.toString();
            if (stemsStr.isNotEmpty())
                result.stemPaths.add(stemsStr);
        }
        
        auto parseSectionsIntoResult = [&result](const juce::var& sectionsVar)
        {
            if (!sectionsVar.isArray())
                return;
            auto* arr = sectionsVar.getArray();
            if (arr == nullptr || arr->isEmpty())
                return;

            std::map<juce::String, int> seenCounts;
            int cursorBar = 1;
            for (const auto& item : *arr)
            {
                CritiqueSectionSpec spec;
                if (auto* sec = item.getDynamicObject())
                {
                    spec.name = sec->getProperty("name").toString().trim();
                    spec.sectionType = sec->getProperty("section_type").toString().trim();
                    if (spec.sectionType.isEmpty())
                        spec.sectionType = sec->getProperty("type").toString().trim();
                    if (spec.name.isEmpty())
                        spec.name = spec.sectionType.isNotEmpty()
                            ? spec.sectionType
                            : ("Section " + juce::String((int)result.sectionSpecs.size() + 1));

                    const int bars = sec->hasProperty("bars") ? juce::jmax(1, (int)sec->getProperty("bars")) : 0;
                    if (sec->hasProperty("start_bar") && sec->hasProperty("end_bar"))
                    {
                        const int s = (int)sec->getProperty("start_bar");
                        const int e = (int)sec->getProperty("end_bar");
                        if (s <= 0)
                        {
                            spec.startBar = s + 1;
                            spec.endBar = juce::jmax(spec.startBar, e);
                        }
                        else
                        {
                            spec.startBar = s;
                            spec.endBar = juce::jmax(spec.startBar, e);
                        }
                        cursorBar = spec.endBar + 1;
                    }
                    else
                    {
                        const int span = (bars > 0) ? bars : 4;
                        spec.startBar = cursorBar;
                        spec.endBar = cursorBar + span - 1;
                        cursorBar = spec.endBar + 1;
                    }
                }
                else if (item.isString())
                {
                    spec.name = item.toString().trim();
                    if (spec.name.isEmpty())
                        continue;
                    spec.sectionType = spec.name.toLowerCase().replaceCharacter(' ', '_');
                    spec.startBar = cursorBar;
                    spec.endBar = cursorBar + 3;
                    cursorBar = spec.endBar + 1;
                }
                else
                {
                    continue;
                }

                // Disambiguate duplicate bare names (e.g. "Verse" -> "Verse 2") while keeping numbered names intact
                const auto nameKey = spec.name.toLowerCase();
                const int countSoFar = ++seenCounts[nameKey];
                if (countSoFar > 1 && !spec.name.containsAnyOf("0123456789"))
                    spec.name = spec.name + " " + juce::String(countSoFar);

                result.sectionSpecs.push_back(spec);
                result.sections.add(spec.name);
            }
        };

        // Top-level sections array (Slice 7.5 canonical /complete field)
        parseSectionsIntoResult(obj->getProperty("sections"));

        // Metadata
        if (auto metadata = obj->getProperty("metadata"); metadata.isObject())
        {
            auto* metaObj = metadata.getDynamicObject();
            if (metaObj)
            {
                result.bpm = metaObj->getProperty("bpm");
                result.key = metaObj->getProperty("key").toString();
                result.genre = metaObj->getProperty("genre").toString();
                result.orchestralStagePreset = metaObj->getProperty("orchestral_stage_preset").toString();
                result.orchestralStagePresetResolved = metaObj->getProperty("orchestral_stage_preset_resolved").toString();
                
                if (result.sectionSpecs.empty())
                    parseSectionsIntoResult(metaObj->getProperty("sections"));
                if (result.sectionSpecs.empty())
                {
                    if (auto plan = metaObj->getProperty("score_plan"); auto* planObj = plan.getDynamicObject())
                        parseSectionsIntoResult(planObj->getProperty("sections"));
                }
            }
        }
        if (result.sectionSpecs.empty())
        {
            if (auto plan = obj->getProperty("score_plan"); auto* planObj = plan.getDynamicObject())
                parseSectionsIntoResult(planObj->getProperty("sections"));
        }

        // Optional targeted /regenerate completion metadata (top-level or inside metadata)
        auto parseRegenMeta = [&result](const juce::DynamicObject* srcObj)
        {
            if (srcObj == nullptr)
                return;
            if ((bool)srcObj->getProperty("regenerated") || (bool)srcObj->getProperty("is_regeneration"))
                result.isRegeneration = true;
            if (result.regeneratedStartBar < 0)
            {
                auto barsVar = srcObj->getProperty("regenerated_bars");
                if (auto* pairArr = barsVar.getArray(); pairArr != nullptr && pairArr->size() >= 2)
                {
                    const int s = (int)(*pairArr)[0];
                    const int e = (int)(*pairArr)[1];
                    result.regeneratedStartBar = (s <= 0) ? (s + 1) : s;
                    result.regeneratedEndBar = juce::jmax(result.regeneratedStartBar, e);
                    result.isRegeneration = true;
                }
                else if (auto* barObj = barsVar.getDynamicObject())
                {
                    if (barObj->hasProperty("start_bar") && barObj->hasProperty("end_bar"))
                    {
                        const int s = (int)barObj->getProperty("start_bar");
                        const int e = (int)barObj->getProperty("end_bar");
                        result.regeneratedStartBar = (s <= 0) ? (s + 1) : s;
                        result.regeneratedEndBar = juce::jmax(result.regeneratedStartBar, e);
                        result.isRegeneration = true;
                    }
                }
            }
            if (result.regeneratedTracks.isEmpty())
            {
                if (auto* trArr = srcObj->getProperty("regenerated_tracks").getArray())
                {
                    for (const auto& tr : *trArr)
                    {
                        const auto t = tr.toString().trim();
                        if (t.isNotEmpty())
                            result.regeneratedTracks.addIfNotAlreadyThere(t);
                    }
                    if (!result.regeneratedTracks.isEmpty())
                        result.isRegeneration = true;
                }
            }
            if (result.changedNoteCount <= 0 && srcObj->hasProperty("changed_note_count"))
            {
                const int cnt = (int)srcObj->getProperty("changed_note_count");
                if (cnt > 0)
                {
                    result.changedNoteCount = cnt;
                    result.isRegeneration = true;
                }
            }
        };
        parseRegenMeta(obj);
        if (auto metadata = obj->getProperty("metadata"); metadata.isObject())
            parseRegenMeta(metadata.getDynamicObject());
        
        result.duration = obj->getProperty("duration");
        result.samplesGenerated = obj->getProperty("samples_generated");
        result.errorCode = obj->getProperty("error_code");
        result.errorMessage = obj->getProperty("error_message").toString();

        if (auto instruments = obj->getProperty("instruments_used"); instruments.isArray())
            result.instrumentsUsed = instruments;

        if (auto patches = obj->getProperty("instrument_patches"); patches.isArray())
            result.instrumentPatches = patches;

        auto extractVerifierDiagnostic = [&result](const juce::var& diagVar)
        {
            if (diagVar.isObject())
            {
                result.hasVerifierDiagnostic = true;
                result.verifierDiagnostic = VerifierDiagnosticInfo::fromVar(diagVar);
                result.verifierDiagnosticJson = juce::JSON::toString(diagVar, true);
            }
            else if (diagVar.isString())
            {
                const auto diagStr = diagVar.toString().trim();
                if (diagStr.isNotEmpty())
                {
                    result.verifierDiagnosticJson = diagStr;
                    auto parsedDiag = juce::JSON::parse(diagStr);
                    if (parsedDiag.isObject())
                    {
                        result.hasVerifierDiagnostic = true;
                        result.verifierDiagnostic = VerifierDiagnosticInfo::fromVar(parsedDiag);
                    }
                }
            }
        };

        auto extractAudioAudit = [&result](const juce::var& auditVar)
        {
            if (auditVar.isObject() || auditVar.isArray())
            {
                result.audioAuditJson = juce::JSON::toString(auditVar, true);
            }
            else if (auditVar.isString())
            {
                const auto auditStr = auditVar.toString().trim();
                if (auditStr.isNotEmpty())
                    result.audioAuditJson = auditStr;
            }
        };

        auto extractJsonPayload = [](const juce::var& val, juce::String& target)
        {
            if (val.isObject() || val.isArray())
            {
                target = juce::JSON::toString(val, true);
            }
            else if (val.isString())
            {
                const auto s = val.toString().trim();
                if (s.isNotEmpty())
                    target = s;
            }
        };

        extractVerifierDiagnostic(obj->getProperty("verifier_diagnostic"));
        extractAudioAudit(obj->getProperty("audio_audit"));
        extractJsonPayload(obj->getProperty("synth_macros"), result.synthMacrosJson);
        extractJsonPayload(obj->getProperty("motif_diagnostics"), result.motifDiagnosticsJson);

        if (auto metadata = obj->getProperty("metadata"); metadata.isObject())
        {
            if (auto* metaObj = metadata.getDynamicObject())
            {
                if (result.verifierDiagnosticJson.isEmpty())
                    extractVerifierDiagnostic(metaObj->getProperty("verifier_diagnostic"));
                if (result.audioAuditJson.isEmpty())
                    extractAudioAudit(metaObj->getProperty("audio_audit"));
                if (result.synthMacrosJson.isEmpty())
                    extractJsonPayload(metaObj->getProperty("synth_macros"), result.synthMacrosJson);
                if (result.motifDiagnosticsJson.isEmpty())
                    extractJsonPayload(metaObj->getProperty("motif_diagnostics"), result.motifDiagnosticsJson);
            }
        }
        
        // Extract takes array as JSON string for TakeLanePanel
        if (auto takesArr = obj->getProperty("takes"); takesArr.isArray())
        {
            // Build a JSON object with "tracks" key for TakeLanePanel format
            juce::DynamicObject::Ptr tracksObj = new juce::DynamicObject();
            
            // Group takes by track name
            for (int i = 0; i < takesArr.size(); ++i)
            {
                if (auto* takeObj = takesArr[i].getDynamicObject())
                {
                    juce::String trackName = takeObj->getProperty("track").toString();
                    
                    // Get or create array for this track
                    auto existingArr = tracksObj->getProperty(trackName);
                    juce::Array<juce::var> trackTakes;
                    if (existingArr.isArray())
                    {
                        for (int j = 0; j < existingArr.size(); ++j)
                            trackTakes.add(existingArr[j]);
                    }
                    trackTakes.add(takesArr[i]);
                    tracksObj->setProperty(trackName, trackTakes);
                }
            }
            
            juce::DynamicObject::Ptr rootObj = new juce::DynamicObject();
            rootObj->setProperty("tracks", juce::var(tracksObj.get()));
            result.takesJson = juce::JSON::toString(juce::var(rootObj.get()), true);
        }
        
        return result;
    }
};

//==============================================================================
/**
    Progress update from generation.
*/
struct ProgressUpdate
{
    juce::String requestId;         // Correlates with original request
    juce::String step;
    float percent = 0.0f;
    juce::String message;
    
    static ProgressUpdate fromJson(const juce::String& jsonStr)
    {
        ProgressUpdate update;
        
        auto json = juce::JSON::parse(jsonStr);
        if (auto* obj = json.getDynamicObject())
        {
            update.requestId = obj->getProperty("request_id").toString();
            update.step = obj->getProperty("step").toString();
            update.percent = obj->getProperty("percent");
            update.message = obj->getProperty("message").toString();
        }
        
        return update;
    }
};

//==============================================================================
/**
    Error response from server.
*/
struct ErrorResponse
{
    juce::String requestId;         // Correlates with original request
    int code = 0;
    juce::String message;
    bool recoverable = true;
    
    static ErrorResponse fromJson(const juce::String& jsonStr)
    {
        ErrorResponse error;
        
        auto json = juce::JSON::parse(jsonStr);
        if (auto* obj = json.getDynamicObject())
        {
            error.requestId = obj->getProperty("request_id").toString();
            error.code = obj->getProperty("code");
            error.message = obj->getProperty("message").toString();
            error.recoverable = obj->getProperty("recoverable");
        }
        
        return error;
    }
};

//==============================================================================
/**
    Request to analyze an audio reference (local file path or URL).

    This is used by the /analyze endpoint.
*/
struct AnalyzeRequest
{
    juce::String requestId;         // UUID for request/response correlation
    int schemaVersion = SCHEMA_VERSION;
    juce::String path;              // Local file path (optional)
    juce::String url;               // URL (optional)
    bool verbose = false;

    void generateRequestId()
    {
        requestId = juce::Uuid().toString();
    }

    juce::String toJson() const
    {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();

        obj->setProperty("request_id", requestId);
        obj->setProperty("schema_version", schemaVersion);
        obj->setProperty("path", path);
        obj->setProperty("url", url);
        obj->setProperty("verbose", verbose);

        return juce::JSON::toString(juce::var(obj.get()), true);
    }
};

//==============================================================================
/**
    Result from /analyze.

    The full analysis is returned in JSON; this struct extracts common fields
    for quick UI display.
*/
struct AnalyzeResult
{
    juce::String requestId;
    bool success = false;

    // Convenience fields
    float bpm = 0.0f;
    float bpmConfidence = 0.0f;
    juce::String key;
    juce::String mode;
    float keyConfidence = 0.0f;
    juce::String estimatedGenre;
    float genreConfidence = 0.0f;
    juce::String promptHints;
    juce::StringArray styleTags;

    // Full JSON for advanced UI usage
    juce::String rawJson;

    static AnalyzeResult fromJson(const juce::String& jsonStr)
    {
        AnalyzeResult result;
        result.rawJson = jsonStr;

        auto json = juce::JSON::parse(jsonStr);
        if (!json.isObject())
            return result;

        auto* obj = json.getDynamicObject();
        if (!obj)
            return result;

        result.requestId = obj->getProperty("request_id").toString();
        result.success = obj->getProperty("success");
        result.promptHints = obj->getProperty("prompt_hints").toString();

        if (auto analysis = obj->getProperty("analysis"); analysis.isObject())
        {
            auto* a = analysis.getDynamicObject();
            if (a)
            {
                result.bpm = (float) a->getProperty("bpm");
                result.bpmConfidence = (float) a->getProperty("bpm_confidence");
                result.key = a->getProperty("key").toString();
                result.mode = a->getProperty("mode").toString();
                result.keyConfidence = (float) a->getProperty("key_confidence");
                result.estimatedGenre = a->getProperty("estimated_genre").toString();
                result.genreConfidence = (float) a->getProperty("genre_confidence");

                if (auto tags = a->getProperty("style_tags"); tags.isArray())
                {
                    for (int i = 0; i < tags.size(); ++i)
                        result.styleTags.add(tags[i].toString());
                }
            }
        }

        return result;
    }
};

//==============================================================================
/**
    Represents a single take lane for a track.
*/
struct TakeLane
{
    juce::String takeId;
    juce::String track;             // Track name (e.g., "drums", "bass")
    int seed = 0;
    juce::String variationType;     // "rhythm", "pitch", "timing", "combined", etc.
    juce::String midiPath;          // Path to take MIDI file
    
    static TakeLane fromJson(const juce::var& json)
    {
        TakeLane lane;
        if (auto* obj = json.getDynamicObject())
        {
            lane.takeId = obj->getProperty("take_id").toString();
            lane.track = obj->getProperty("track").toString();
            lane.seed = obj->getProperty("seed");
            lane.variationType = obj->getProperty("variation_type").toString();
            lane.midiPath = obj->getProperty("midi_path").toString();
        }
        return lane;
    }
};

//==============================================================================
/**
    Request to select a specific take for a track.
*/
struct TakeSelectRequest
{
    juce::String requestId;
    juce::String track;
    juce::String takeId;
    
    void generateRequestId()
    {
        requestId = juce::Uuid().toString();
    }
    
    juce::String toJson() const
    {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("request_id", requestId);
        obj->setProperty("track", track);
        obj->setProperty("take_id", takeId);
        return juce::JSON::toString(juce::var(obj.get()), true);
    }
};

//==============================================================================
/**
    Represents a comp region (bar range mapped to a take).
*/
struct CompRegion
{
    int startBar = 0;
    int endBar = 4;
    juce::String takeId;
    
    juce::var toJson() const
    {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("start_bar", startBar);
        obj->setProperty("end_bar", endBar);
        obj->setProperty("take_id", takeId);
        return juce::var(obj.get());
    }
};

//==============================================================================
/**
    Request to composite takes across bar regions.
*/
struct TakeCompRequest
{
    juce::String requestId;
    juce::String track;
    std::vector<CompRegion> regions;
    
    void generateRequestId()
    {
        requestId = juce::Uuid().toString();
    }
    
    juce::String toJson() const
    {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("request_id", requestId);
        obj->setProperty("track", track);
        
        juce::Array<juce::var> regionsArray;
        for (const auto& region : regions)
            regionsArray.add(region.toJson());
        obj->setProperty("regions", regionsArray);
        
        return juce::JSON::toString(juce::var(obj.get()), true);
    }
};

//==============================================================================
/**
    Request to render a specific take or comp to audio.
*/
struct TakeRenderRequest
{
    juce::String requestId;
    juce::String track;
    juce::String takeId;
    bool useComp = false;           // If true, render the comp instead
    std::map<juce::String, juce::String> selectedTakes; // Optional track -> take_id map for comp render
    juce::String outputPath;
    
    void generateRequestId()
    {
        requestId = juce::Uuid().toString();
    }
    
    juce::String toJson() const
    {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("request_id", requestId);
        obj->setProperty("track", track);
        obj->setProperty("take_id", takeId);
        obj->setProperty("use_comp", useComp);
        if (!selectedTakes.empty())
        {
            juce::DynamicObject::Ptr takesObj = new juce::DynamicObject();
            for (const auto& kv : selectedTakes)
            {
                const auto trackKey = kv.first.trim();
                const auto takeVal = kv.second.trim();
                if (trackKey.isNotEmpty() && takeVal.isNotEmpty())
                    takesObj->setProperty(trackKey, takeVal);
            }
            if (!takesObj->getProperties().isEmpty())
                obj->setProperty("selected_takes", juce::var(takesObj.get()));
        }
        obj->setProperty("output_path", outputPath);
        return juce::JSON::toString(juce::var(obj.get()), true);
    }
};

//==============================================================================
/**
    Producer Agent Chat request & response payloads (additive on SCHEMA_VERSION = 1).
*/
struct AgentChatRequest
{
    juce::String requestId;
    int schemaVersion = SCHEMA_VERSION;
    juce::String threadId = "default";
    juce::String projectId;
    juce::String providerId = "apollo_local";
    juce::String mode = "chat";  // "chat" | "refine"
    AgencyMode agencyMode = AgencyMode::OneClick;
    juce::String message;
    juce::String activePrompt;
    juce::String negativePrompt;
    juce::String genre;
    int bpm = 0;
    juce::String key;
    int bars = 8;
    double durationSeconds = 0.0;
    bool explicitDuration = false;
    bool vocalPocket = false;
    int numTakes = 1;
    bool stream = true;
    SessionContextSnapshot sessionContext;
    juce::Array<juce::var> history;

    void generateRequestId()
    {
        requestId = juce::Uuid().toString();
    }

    juce::String toJson() const
    {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("request_id", requestId);
        obj->setProperty("schema_version", schemaVersion);
        obj->setProperty("thread_id", threadId.isNotEmpty() ? threadId : juce::String("default"));
        if (projectId.isNotEmpty())
            obj->setProperty("project_id", projectId);
        obj->setProperty("provider_id", providerId);
        obj->setProperty("mode", mode);
        obj->setProperty("agency_mode", agencyModeToWireString(agencyMode));
        obj->setProperty("message", message);
        obj->setProperty("active_prompt", activePrompt);
        obj->setProperty("negative_prompt", negativePrompt);
        obj->setProperty("genre", genre);
        obj->setProperty("bpm", bpm);
        obj->setProperty("key", key);
        obj->setProperty("bars", bars);
        if (durationSeconds > 0.0)
            obj->setProperty("duration_seconds", durationSeconds);
        if (explicitDuration)
            obj->setProperty("explicit_duration", true);
        if (vocalPocket)
            obj->setProperty("vocal_pocket", true);
        obj->setProperty("num_takes", numTakes);
        obj->setProperty("stream", stream);
        obj->setProperty("session_context", sessionContext.toJsonVar());
        if (!history.isEmpty())
            obj->setProperty("history", history);
        return juce::JSON::toString(juce::var(obj.get()), true);
    }
};

struct AgentChatReply
{
    juce::String requestId;
    juce::String threadId = "default";
    juce::String providerId;
    juce::String providerName;
    AgencyMode agencyMode = AgencyMode::OneClick;
    juce::String replyText;
    juce::String suggestedPrompt;
    juce::String suggestedNegativePrompt;
    juce::String suggestedAction;
    juce::String suggestedGenre;
    int suggestedBpm = 0;
    int suggestedBars = 0;
    juce::StringArray toolNotes;
    std::vector<ToolActivityItem> toolActivities;
    std::vector<AgentActionCardData> actionCards;
    std::vector<DawActionSpec> dawActions;
    bool hasUsage = false;
    TokenUsageInfo usage;
    juce::StringArray memoryApplied;
    bool streamed = false;
    juce::String status = "ok";
    juce::String actualProviderId;
    juce::String actualModelId;
    bool fallbackUsed = false;
    juce::String fallbackReason;
    std::vector<AuthMethodInfo> authMethods;
    bool hasVerifierDiagnostic = false;
    VerifierDiagnosticInfo verifierDiagnostic;
    std::vector<RsiProposalCardData> rsiProposals;

    static AgentChatReply fromJson(const juce::String& jsonString)
    {
        AgentChatReply r;
        auto parsed = juce::JSON::parse(jsonString);
        if (auto* obj = parsed.getDynamicObject())
        {
            r.requestId = obj->getProperty("request_id").toString();
            r.threadId = obj->getProperty("thread_id").toString();
            if (r.threadId.isEmpty())
                r.threadId = "default";
            r.providerId = obj->getProperty("provider_id").toString();
            r.providerName = obj->getProperty("provider_name").toString();
            r.agencyMode = agencyModeFromWireString(obj->getProperty("agency_mode").toString());
            r.replyText = obj->getProperty("reply_text").toString();
            r.suggestedPrompt = obj->getProperty("suggested_prompt").toString();
            r.suggestedNegativePrompt = obj->getProperty("suggested_negative_prompt").toString();
            r.suggestedAction = obj->getProperty("suggested_action").toString();
            r.suggestedGenre = obj->getProperty("suggested_genre").toString();
            r.suggestedBpm = (int)obj->getProperty("suggested_bpm");
            r.suggestedBars = (int)obj->getProperty("suggested_bars");
            r.streamed = (bool)obj->getProperty("streamed");
            r.status = obj->getProperty("status").toString();
            r.actualProviderId = obj->getProperty("actual_provider_id").toString();
            r.actualModelId = obj->getProperty("actual_model_id").toString();
            r.fallbackUsed = (bool)obj->getProperty("fallback_used");
            r.fallbackReason = obj->getProperty("fallback_reason").toString();
            if (auto* arr = obj->getProperty("tool_notes").getArray())
            {
                for (const auto& item : *arr)
                    r.toolNotes.add(item.toString());
            }
            if (auto* actArr = obj->getProperty("tool_activities").getArray())
            {
                for (const auto& item : *actArr)
                    r.toolActivities.push_back(ToolActivityItem::fromVar(item));
            }
            if (auto* cardArr = obj->getProperty("action_cards").getArray())
            {
                for (const auto& item : *cardArr)
                    r.actionCards.push_back(AgentActionCardData::fromVar(item));
            }
            if (auto* dawArr = obj->getProperty("daw_actions").getArray())
            {
                for (const auto& item : *dawArr)
                    r.dawActions.push_back(DawActionSpec::fromVar(item));
            }
            if (auto usageVar = obj->getProperty("usage"); usageVar.isObject())
            {
                r.hasUsage = true;
                r.usage = TokenUsageInfo::fromVar(usageVar);
            }
            if (auto* memArr = obj->getProperty("memory_applied").getArray())
            {
                for (const auto& item : *memArr)
                    r.memoryApplied.add(item.toString());
            }
            if (auto* authArr = obj->getProperty("auth_methods").getArray())
            {
                for (const auto& item : *authArr)
                    r.authMethods.push_back(AuthMethodInfo::fromVar(item));
            }
            if (auto diagVar = obj->getProperty("verifier_diagnostic"); diagVar.isObject())
            {
                r.hasVerifierDiagnostic = true;
                r.verifierDiagnostic = VerifierDiagnosticInfo::fromVar(diagVar);
            }
            if (auto* propArr = obj->getProperty("rsi_proposals").getArray())
            {
                for (const auto& item : *propArr)
                    r.rsiProposals.push_back(RsiProposalCardData::fromVar(item));
            }
        }
        return r;
    }
};

//==============================================================================
/**
    OSC address constants (must match Python backend).
*/
namespace OSCAddresses
{
    // Client -> Server
    static constexpr const char* generate = "/generate";
    static constexpr const char* regenerate = "/regenerate";
    static constexpr const char* controlsSet = "/controls/set";
    static constexpr const char* controlsClear = "/controls/clear";
    static constexpr const char* cancel = "/cancel";
    static constexpr const char* analyze = "/analyze";
    static constexpr const char* fxChain = "/fx_chain";   // Send FX chain for render parity
    static constexpr const char* getInstruments = "/instruments";
    static constexpr const char* genres = "/genres";
    static constexpr const char* ping = "/ping";
    static constexpr const char* shutdown = "/shutdown";
    
    // Take management (Client -> Server)
    static constexpr const char* selectTake = "/take/select";
    static constexpr const char* compTakes = "/take/comp";
    static constexpr const char* renderTake = "/take/render";
    
    // Expansion management (Client -> Server)
    static constexpr const char* expansionList = "/expansion/list";
    static constexpr const char* expansionInstruments = "/expansion/instruments";
    static constexpr const char* expansionResolve = "/expansion/resolve";
    static constexpr const char* expansionImport = "/expansion/import";
    static constexpr const char* expansionScan = "/expansion/scan";
    static constexpr const char* expansionEnable = "/expansion/enable";

    // Producer Agent Bridge (Client -> Server)
    static constexpr const char* agentChat = "/agent/chat";
    static constexpr const char* agentCancel = "/agent/cancel";
    static constexpr const char* agentProviders = "/agent/providers";
    static constexpr const char* agentSettingsGet = "/agent/settings/get";
    static constexpr const char* agentSettingsUpdate = "/agent/settings/update";
    static constexpr const char* agentUsageGet = "/agent/usage/get";
    static constexpr const char* agentUsageReset = "/agent/usage/reset";
    static constexpr const char* agentMemoryGet = "/agent/memory/get";
    static constexpr const char* agentMemoryFeedback = "/agent/memory/feedback";
    static constexpr const char* agentProviderProbe = "/agent/provider/probe";
    static constexpr const char* agentProviderLogin = "/agent/provider/login";
    static constexpr const char* agentProviderKeySet = "/agent/provider/key_set";
    static constexpr const char* agentProviderKeyDelete = "/agent/provider/key_delete";
    static constexpr const char* agentRegistryGet = "/agent/registry/get";
    static constexpr const char* agentBrowserInfo = "/agent/browser/info";
    
    // Server -> Client
    static constexpr const char* progress = "/progress";
    static constexpr const char* complete = "/complete";
    static constexpr const char* analyzeResult = "/analyze_result";
    static constexpr const char* error = "/error";
    static constexpr const char* pong = "/pong";
    static constexpr const char* status = "/status";
    static constexpr const char* instrumentsLoaded = "/instruments_loaded";
    static constexpr const char* genresLoaded = "/genres_loaded";
    static constexpr const char* genresResponse = "/genres_response";
    
    // Take responses (Server -> Client)
    static constexpr const char* takesAvailable = "/takes/available";
    static constexpr const char* takeSelected = "/take/selected";
    static constexpr const char* takeRendered = "/take/rendered";
    
    // Expansion responses (Server -> Client)
    static constexpr const char* expansionListResponse = "/expansion/list_response";
    static constexpr const char* expansionInstrumentsResponse = "/expansion/instruments_response";
    static constexpr const char* expansionInstrumentsChunk = "/expansion/instruments_chunk";
    static constexpr const char* expansionResolveResponse = "/expansion/resolve_response";

    // Producer Agent Bridge responses (Server -> Client)
    static constexpr const char* agentStream = "/agent/stream";
    static constexpr const char* agentReply = "/agent/reply";
    static constexpr const char* agentProvidersResponse = "/agent/providers_response";
    static constexpr const char* agentSettingsResponse = "/agent/settings_response";
    static constexpr const char* agentUsageResponse = "/agent/usage_response";
    static constexpr const char* agentMemoryResponse = "/agent/memory_response";
    static constexpr const char* agentProviderProbeResponse = "/agent/provider/probe_response";
    static constexpr const char* agentProviderLoginResponse = "/agent/provider/login_response";
    static constexpr const char* agentRegistryResponse = "/agent/registry_response";
    static constexpr const char* agentBrowserInfoResponse = "/agent/browser/info_response";
    static constexpr const char* agentChunk = "/agent/chunk";
}
