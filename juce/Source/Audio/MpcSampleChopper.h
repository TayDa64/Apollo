/*
  ==============================================================================

    MpcSampleChopper.h

    Pure, unit-testable DSP helpers for Akai MPC-style sample chopping:
    - Zero-crossing snap (+/- 128 samples)
    - Threshold transient / onset auto-chop (sensitivity + min-slice-ms debounce)
    - Equal regions division (4 / 8 / 16 / 32)
    - BPM-grid slicing + classic MPC Auto-Repitch (12 * log2(projectBpm / sampleBpm))

  ==============================================================================
*/

#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include <cstdint>
#include <utility>
#include <vector>

namespace mmg
{

//==============================================================================
struct MpcChopSlice
{
    int64_t startSample = 0;
    int64_t endSample = 0;
};

//==============================================================================
enum class StemChopMode
{
    Equal16 = 0,
    Transient = 1,
    BarQuarter = 2,
    BarHalf = 3,
    BarFull = 4
};

//==============================================================================
struct StemChopRequest
{
    StemChopMode mode = StemChopMode::Equal16;
    bool useLoopRegion = false;
    float loopStartFrac = 0.0f;
    float loopEndFrac = 1.0f;
    double sourceOffsetSeconds = 0.0;
    double clipDurationSeconds = 0.0;
    double projectBpm = 120.0;
    float transientSensitivity = 0.55f;
    float minSliceMs = 60.0f;
    int maxSlices = 16;
    bool snapZeroCrossings = true;
};

//==============================================================================
class MpcSampleChopper
{
public:
    static constexpr int kDefaultZeroCrossRadius = 128;

    /** Snap sampleIndex to the nearest zero-crossing within +/- maxSearchRadius samples.
        If validLength > 0, bounds are clamped to [0, min(validLength, buffer.getNumSamples()) - 1]. */
    static int64_t snapToZeroCrossing(const juce::AudioBuffer<float>& buffer,
                                      int64_t sampleIndex,
                                      int maxSearchRadius = kDefaultZeroCrossRadius,
                                      int64_t validLength = -1);

    /** Auto-chop by transient/onset detection.
        @param sensitivity       0.0 (only strongest peaks) .. 1.0 (sensitive to soft hits)
        @param minSliceMs        Minimum debounce spacing between consecutive slices in milliseconds
        @param maxSlices         Maximum number of slices to emit (e.g. 16 or 32)
        @param snapZeroCrossings Snap each detected onset to nearest zero-crossing (+/- 128 samples) */
    static std::vector<MpcChopSlice> chopByThreshold(const juce::AudioBuffer<float>& buffer,
                                                     double sampleRate,
                                                     int64_t lengthInSamples,
                                                     float sensitivity = 0.5f,
                                                     float minSliceMs = 60.0f,
                                                     int maxSlices = 16,
                                                     bool snapZeroCrossings = true);

    /** Divide [0, lengthInSamples] into numRegions equal slices (e.g. 4, 8, 16, 32). */
    static std::vector<MpcChopSlice> chopByRegions(int64_t lengthInSamples,
                                                   int numRegions,
                                                   const juce::AudioBuffer<float>* bufferForZeroSnap = nullptr,
                                                   bool snapZeroCrossings = false);

    /** Slice along a musical BPM grid at beatsPerSlice intervals (e.g. 0.5, 1.0, 2.0, 4.0 beats). */
    static std::vector<MpcChopSlice> chopByBpmGrid(int64_t lengthInSamples,
                                                   double sampleRate,
                                                   double sampleBpm,
                                                   double beatsPerSlice = 1.0,
                                                   int maxSlices = 16,
                                                   const juce::AudioBuffer<float>* bufferForZeroSnap = nullptr,
                                                   bool snapZeroCrossings = false);

    /** Classic Akai MPC Auto-Repitch pitch shift in semitones: 12 * log2(projectBpm / sampleBpm). */
    static float computeAutoRepitchSemitones(double projectBpm, double sampleBpm);

    /** Insert a manual split point inside an existing slice list (or seed a first slice if empty).
        Returns the index of the newly created slice, or -1 if ignored (at capacity or too close). */
    static int insertManualSplit(std::vector<MpcChopSlice>& slices,
                                 int64_t splitSample,
                                 int64_t lengthInSamples,
                                 int maxSlices = 16,
                                 const juce::AudioBuffer<float>* bufferForZeroSnap = nullptr,
                                 bool snapZeroCrossings = true);

    /** Move a slice start or end boundary safely within [0, lengthInSamples], optionally keeping
        adjacent slices contiguous when linkAdjacent is true. */
    static void moveSliceBoundary(std::vector<MpcChopSlice>& slices,
                                  int sliceIndex,
                                  bool moveStart,
                                  int64_t targetSample,
                                  int64_t lengthInSamples,
                                  bool linkAdjacent = true,
                                  const juce::AudioBuffer<float>* bufferForZeroSnap = nullptr,
                                  bool snapZeroCrossings = true);

    /** Compute the exact [winStart, winEnd) source sample window for a clip chop request,
        matching AudioTrackEngine::renderClipToBuffer (Full Clip vs Active Loop). */
    static std::pair<int64_t, int64_t> computeClipChopWindow(double sampleRate,
                                                             int64_t totalLengthSamples,
                                                             const StemChopRequest& req) noexcept;

    /** Chop a clip window [winStart, winEnd) directly in absolute buffer coordinates
        with zero buffer copy (Equal16, Transient with Equal16 fallback, or BPM bar-locked). */
    static std::vector<MpcChopSlice> chopWindow(const juce::AudioBuffer<float>& buffer,
                                                double sampleRate,
                                                int64_t totalLengthSamples,
                                                const StemChopRequest& req);
};

//==============================================================================
/** Stateful, pure-C++ helper for Akai MPC Lazy Chop live pad-tap slicing. */
class MpcLazyChopSession
{
public:
    void reset(int64_t totalLengthSamples,
               double sampleRate,
               int maxSlices = 16,
               float minSliceMs = 25.0f);

    void stop() noexcept { active = false; }
    bool isActive() const noexcept { return active; }

    /** Drop a slice start marker at playheadSample (snapped to zero-crossing if enabled).
        Returns true if a new slice marker was accepted. */
    bool recordTap(int64_t playheadSample,
                   const juce::AudioBuffer<float>* bufferForZeroSnap = nullptr,
                   bool snapZeroCrossings = true);

    /** Remove the most recently dropped marker. Returns true if one was removed. */
    bool undoLastTap();

    int getNumDroppedSlices() const noexcept { return (int)markers.size(); }
    int getMaxSlices() const noexcept { return maxSlicesLimit; }
    const std::vector<int64_t>& getMarkers() const noexcept { return markers; }

    /** Convert dropped markers into contiguous [start, end) slices spanning up to totalLength. */
    std::vector<MpcChopSlice> buildSlices() const;

private:
    bool active = false;
    int64_t totalLength = 0;
    int64_t minSpacingSamples = 1;
    int maxSlicesLimit = 16;
    std::vector<int64_t> markers;
};

} // namespace mmg
