/*
  ==============================================================================

    DawToolExecutor.h

    Slice 2 Direct DAW Tool Executor & Atomic Undo Batch Engine.
    - Captures compact live DAW state snapshots (`daw_state`) from AppState /
      ProjectState (transport, mixer tracks, MIDI note counts, FX buses).
    - Executes validated Tier 1 (Transport, Mixer, FX) and Safe Tier 2 (MIDI
      transpose, velocity scale, quantize) action batches inside a single
      juce::UndoManager transaction so one Ctrl+Z / Undo reverts the entire
      batch atomically.
    - Explicitly rejects destructive operations (delete_track, delete_audio_clip,
      etc.) and clamps all numeric parameters to safe studio bounds.

  ==============================================================================
*/

#pragma once

#include <juce_core/juce_core.h>
#include <juce_data_structures/juce_data_structures.h>
#include <vector>
#include "../Application/AppState.h"
#include "../UI/Agent/AgentTypes.h"

namespace Project
{
    struct DawBatchResult
    {
        int appliedCount = 0;
        int skippedCount = 0;
        juce::StringArray appliedSummaries;
        juce::StringArray rejectedReasons;

        bool bpmChanged = false;
        int newBpm = 0;
        bool keyChanged = false;
        juce::String newKey;
        bool genreChanged = false;
        juce::String newGenre;
        bool barsChanged = false;
        int newBars = 0;
        bool mixerChanged = false;
        bool midiChanged = false;
        bool fxChanged = false;
        bool instrumentChanged = false;
        juce::String lastHybridPatchId;
        bool masteringPresetChanged = false;
        juce::String masteringPreset;

        bool hasSandboxScript = false;
        juce::String sandboxScriptTitle;
        juce::String sandboxScriptBody;
        int sandboxTimeoutSeconds = 15;
    };

    class DawToolExecutor
    {
    public:
        static constexpr int kMaxActionsPerBatch = 16;

        /** Returns true iff toolName is in the Tier 1 + Safe Tier 2 allowlist. */
        static bool isAllowedTool(const juce::String& toolName);

        /** Returns true if toolName is a known destructive operation that must always be rejected. */
        static bool isDestructiveTool(const juce::String& toolName);

        /** Capture structured `daw_state` snapshot for SessionContextSnapshot. */
        static juce::var captureDawStateVar(const AppState& appState);

        /** Execute a batch of DAW actions inside a single atomic UndoManager transaction. */
        static DawBatchResult executeBatch(AppState& appState,
                                           const std::vector<DawActionSpec>& actions,
                                           const juce::String& transactionName = "Apollo Agent DAW Actions");

        /** Synchronize AppState in-memory fields (BPM, key, genre, bars) from ProjectState without creating undo steps. */
        static void syncAppStateFromProjectState(AppState& appState);

        /** Format compact pure-ASCII summary line for PromptPanel chat cards. */
        static juce::String formatActionsSummaryLine(const std::vector<DawActionSpec>& actions);
    };
}
