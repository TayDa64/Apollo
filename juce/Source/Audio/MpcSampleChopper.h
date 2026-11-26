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
};

} // namespace mmg
