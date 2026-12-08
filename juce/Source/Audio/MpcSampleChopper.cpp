/*
  ==============================================================================

    MpcSampleChopper.cpp

    Implementation of pure Akai MPC sample chopping DSP helpers.

  ==============================================================================
*/

#include "MpcSampleChopper.h"
#include <algorithm>
#include <cmath>
#include <limits>

namespace mmg
{

namespace
{
inline float monoSampleAt(const juce::AudioBuffer<float>& buffer, int numCh, int64_t idx) noexcept
{
    const int i = static_cast<int>(idx);
    if (numCh <= 1)
        return buffer.getSample(0, i);

    float sum = 0.0f;
    for (int ch = 0; ch < numCh; ++ch)
        sum += buffer.getSample(ch, i);
    return sum / (float)numCh;
}

inline void sanitizeWindowLoopFracs(float& startFrac, float& endFrac) noexcept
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

int64_t snapToZeroCrossingInRange(const juce::AudioBuffer<float>& buffer,
                                  int64_t sampleIndex,
                                  int maxSearchRadius,
                                  int64_t rangeStart,
                                  int64_t rangeEnd) noexcept
{
    const int numCh = buffer.getNumChannels();
    const int64_t bufLen = static_cast<int64_t>(buffer.getNumSamples());
    if (numCh <= 0 || bufLen <= 0)
        return juce::jmax<int64_t>(0, rangeStart);

    const int64_t loBound = juce::jlimit<int64_t>(0, bufLen - 1, rangeStart);
    const int64_t hiBound = juce::jlimit<int64_t>(loBound, bufLen - 1, rangeEnd - 1);
    const int64_t center = juce::jlimit(loBound, hiBound, sampleIndex);
    const int radius = juce::jmax(0, maxSearchRadius);
    if (radius == 0 || loBound >= hiBound)
        return center;

    const int64_t lo = juce::jmax(loBound, center - static_cast<int64_t>(radius));
    const int64_t hi = juce::jmin(hiBound, center + static_cast<int64_t>(radius));

    int64_t bestCrossIdx = -1;
    int64_t bestCrossDist = std::numeric_limits<int64_t>::max();
    float bestCrossMag = std::numeric_limits<float>::max();

    for (int64_t i = juce::jmax(loBound + 1, lo); i <= hi; ++i)
    {
        const float prev = monoSampleAt(buffer, numCh, i - 1);
        const float curr = monoSampleAt(buffer, numCh, i);

        const bool crosses = (prev < 0.0f && curr >= 0.0f)
                          || (prev > 0.0f && curr <= 0.0f)
                          || (prev == 0.0f && curr != 0.0f)
                          || (curr == 0.0f && prev != 0.0f);
        if (!crosses)
            continue;

        const int64_t candidate = (std::abs(prev) < std::abs(curr) && (i - 1) >= lo) ? (i - 1) : i;
        const int64_t dist = std::abs(candidate - center);
        const float mag = std::abs(monoSampleAt(buffer, numCh, candidate));

        if (dist < bestCrossDist || (dist == bestCrossDist && mag < bestCrossMag))
        {
            bestCrossDist = dist;
            bestCrossMag = mag;
            bestCrossIdx = candidate;
        }
    }

    if (bestCrossIdx >= 0)
        return bestCrossIdx;

    int64_t minMagIdx = center;
    float minMag = std::abs(monoSampleAt(buffer, numCh, center));
    bool anyNonZero = (minMag > 0.0f);

    for (int64_t i = lo; i <= hi; ++i)
    {
        const float m = std::abs(monoSampleAt(buffer, numCh, i));
        if (m > 0.0f)
            anyNonZero = true;
        if (m < minMag || (m == minMag && std::abs(i - center) < std::abs(minMagIdx - center)))
        {
            minMag = m;
            minMagIdx = i;
        }
    }

    return anyNonZero ? minMagIdx : center;
}

std::vector<MpcChopSlice> buildEqualWindowSlices(const juce::AudioBuffer<float>& buffer,
                                                 int64_t winStart,
                                                 int64_t winEnd,
                                                 int maxSlices,
                                                 bool canSnap)
{
    std::vector<MpcChopSlice> slices;
    const int64_t winLen = winEnd - winStart;
    if (winLen <= 0 || maxSlices <= 0)
        return slices;

    const int count = juce::jlimit(1, 64, maxSlices);
    const int effectiveCount = static_cast<int>(juce::jmin<int64_t>(static_cast<int64_t>(count), winLen));

    std::vector<int64_t> boundaries(static_cast<size_t>(effectiveCount) + 1, winStart);
    boundaries[0] = winStart;
    boundaries[static_cast<size_t>(effectiveCount)] = winEnd;

    constexpr int kWindowZeroCrossRadius = 256;
    for (int i = 1; i < effectiveCount; ++i)
    {
        int64_t b = winStart + static_cast<int64_t>(
            std::llround((static_cast<double>(i) * static_cast<double>(winLen)) / static_cast<double>(effectiveCount)));
        if (canSnap)
            b = snapToZeroCrossingInRange(buffer, b, kWindowZeroCrossRadius, winStart, winEnd);
        const int64_t minAllowed = boundaries[static_cast<size_t>(i - 1)] + 1;
        const int64_t maxAllowed = winEnd - static_cast<int64_t>(effectiveCount - i);
        boundaries[static_cast<size_t>(i)] = juce::jlimit(minAllowed, maxAllowed, b);
    }

    slices.reserve(static_cast<size_t>(effectiveCount));
    for (int i = 0; i < effectiveCount; ++i)
    {
        if (boundaries[static_cast<size_t>(i + 1)] > boundaries[static_cast<size_t>(i)])
            slices.push_back({ boundaries[static_cast<size_t>(i)], boundaries[static_cast<size_t>(i + 1)] });
    }
    return slices;
}
} // namespace

//==============================================================================
int64_t MpcSampleChopper::snapToZeroCrossing(const juce::AudioBuffer<float>& buffer,
                                             int64_t sampleIndex,
                                             int maxSearchRadius,
                                             int64_t validLength)
{
    const int numCh = buffer.getNumChannels();
    const int64_t bufLen = static_cast<int64_t>(buffer.getNumSamples());
    const int64_t effLen = (validLength >= 0) ? juce::jmin(bufLen, validLength) : bufLen;

    if (numCh <= 0 || effLen <= 0)
        return 0;

    const int64_t center = juce::jlimit<int64_t>(0, effLen - 1, sampleIndex);
    const int radius = juce::jmax(0, maxSearchRadius);
    if (radius == 0 || effLen <= 1)
        return center;

    const int64_t lo = juce::jmax<int64_t>(0, center - radius);
    const int64_t hi = juce::jmin<int64_t>(effLen - 1, center + radius);

    // 1. Prefer the closest true sign change (zero crossing) to center
    int64_t bestCrossIdx = -1;
    int64_t bestCrossDist = std::numeric_limits<int64_t>::max();
    float bestCrossMag = std::numeric_limits<float>::max();

    for (int64_t i = juce::jmax<int64_t>(1, lo); i <= hi; ++i)
    {
        const float prev = monoSampleAt(buffer, numCh, i - 1);
        const float curr = monoSampleAt(buffer, numCh, i);

        const bool crosses = (prev < 0.0f && curr >= 0.0f)
                          || (prev > 0.0f && curr <= 0.0f)
                          || (prev == 0.0f && curr != 0.0f)
                          || (curr == 0.0f && prev != 0.0f);
        if (!crosses)
            continue;

        // Pick whichever side of the straddling pair is closer to zero
        const int64_t candidate = (std::abs(prev) < std::abs(curr) && (i - 1) >= lo) ? (i - 1) : i;
        const int64_t dist = std::abs(candidate - center);
        const float mag = std::abs(monoSampleAt(buffer, numCh, candidate));

        if (dist < bestCrossDist || (dist == bestCrossDist && mag < bestCrossMag))
        {
            bestCrossDist = dist;
            bestCrossMag = mag;
            bestCrossIdx = candidate;
        }
    }

    if (bestCrossIdx >= 0)
        return bestCrossIdx;

    // 2. Fallback: if signal has DC offset or no sign change inside window, pick smallest magnitude
    int64_t minMagIdx = center;
    float minMag = std::abs(monoSampleAt(buffer, numCh, center));
    bool anyNonZero = (minMag > 0.0f);

    for (int64_t i = lo; i <= hi; ++i)
    {
        const float m = std::abs(monoSampleAt(buffer, numCh, i));
        if (m > 0.0f)
            anyNonZero = true;
        if (m < minMag || (m == minMag && std::abs(i - center) < std::abs(minMagIdx - center)))
        {
            minMag = m;
            minMagIdx = i;
        }
    }

    return anyNonZero ? minMagIdx : center;
}

//==============================================================================
std::vector<MpcChopSlice> MpcSampleChopper::chopByThreshold(const juce::AudioBuffer<float>& buffer,
                                                            double sampleRate,
                                                            int64_t lengthInSamples,
                                                            float sensitivity,
                                                            float minSliceMs,
                                                            int maxSlices,
                                                            bool snapZeroCrossings)
{
    std::vector<MpcChopSlice> slices;
    const int numCh = buffer.getNumChannels();
    const int64_t effLen = juce::jmin<int64_t>(lengthInSamples, (int64_t)buffer.getNumSamples());

    if (numCh <= 0 || effLen <= 1 || sampleRate <= 0.0 || maxSlices <= 0)
        return slices;

    const float clampedSens = juce::jlimit(0.0f, 1.0f, sensitivity);
    const int64_t minSliceSamples = juce::jmax<int64_t>(1, (int64_t)std::llround(juce::jmax(1.0f, minSliceMs) * 0.001 * sampleRate));

    // Compute short-window RMS envelope (2 ms window, 1 ms hop)
    const int hopSamples = juce::jmax(1, (int)std::round(0.001 * sampleRate));
    const int winSamples = juce::jmax(hopSamples, (int)std::round(0.002 * sampleRate));
    const int numFrames = (int)((effLen + hopSamples - 1) / hopSamples);
    if (numFrames <= 0)
        return slices;

    std::vector<float> env((size_t)numFrames, 0.0f);
    float globalPeak = 0.0f;

    for (int f = 0; f < numFrames; ++f)
    {
        const int64_t start = (int64_t)f * hopSamples;
        const int64_t end = juce::jmin(effLen, start + winSamples);
        float sumSq = 0.0f;
        float framePeak = 0.0f;
        const int64_t count = juce::jmax<int64_t>(1, end - start);
        for (int64_t s = start; s < end; ++s)
        {
            const float v = std::abs(monoSampleAt(buffer, numCh, s));
            sumSq += v * v;
            if (v > framePeak)
                framePeak = v;
        }
        const float rms = std::sqrt(sumSq / (float)count);
        // Blend RMS with peak so ultra-short sharp transients (impulses/rimshots) register clearly
        const float level = 0.65f * rms + 0.35f * framePeak;
        env[(size_t)f] = level;
        if (level > globalPeak)
            globalPeak = level;
    }

    if (globalPeak < 1.0e-5f)
        return slices;

    // Exponential sensitivity curve:
    // sens = 0.0 -> 0.75 * peak (strongest peaks only)
    // sens = 0.5 -> 0.15 * peak (balanced drum hits)
    // sens = 1.0 -> 0.03 * peak (soft ghost hits)
    const float threshold = globalPeak * (0.75f * std::pow(0.04f, clampedSens));
    const float rearmFloor = threshold * 0.45f;

    struct CandidateOnset
    {
        int64_t sample = 0;
        float strength = 0.0f;
    };
    std::vector<CandidateOnset> candidates;

    bool armed = true;
    int64_t lastOnsetSample = -minSliceSamples * 2;
    constexpr int kTrailingAvgFrames = 12; // 12 ms local envelope window filters out vocal vibrato/fundamental ripples

    for (int f = 0; f < numFrames; ++f)
    {
        const float curr = env[(size_t)f];

        if (!armed && curr < rearmFloor)
            armed = true;

        float trailingAvg = 0.0f;
        if (f > 0)
        {
            const int winStart = juce::jmax(0, f - kTrailingAvgFrames);
            float sum = 0.0f;
            for (int k = winStart; k < f; ++k)
                sum += env[(size_t)k];
            trailingAvg = sum / (float)(f - winStart);
        }

        // Sharp percussive attacks jump well above the 12 ms local envelope (>1.85x),
        // whereas sustained vocal vibrato stays near 1.0x-1.35x and won't be shredded into micro-slices.
        const bool risingJump = (f == 0 && curr >= threshold)
                             || (curr >= threshold && (armed || (trailingAvg > 1e-6f && curr > trailingAvg * 1.85f)));

        if (!risingJump)
            continue;

        const int64_t frameStart = (int64_t)f * hopSamples;
        if (frameStart - lastOnsetSample < minSliceSamples)
            continue;

        // Refine onset position: walk backward inside the window to find the leading attack edge
        const int64_t searchStart = juce::jmax<int64_t>(0, frameStart - hopSamples);
        const int64_t searchEnd = juce::jmin(effLen, frameStart + winSamples);
        float localPeak = 0.0f;
        for (int64_t s = searchStart; s < searchEnd; ++s)
            localPeak = juce::jmax(localPeak, std::abs(monoSampleAt(buffer, numCh, s)));

        const float edgeThresh = localPeak * 0.15f;
        int64_t refined = frameStart;
        for (int64_t s = searchStart; s < searchEnd; ++s)
        {
            if (std::abs(monoSampleAt(buffer, numCh, s)) >= edgeThresh)
            {
                refined = s;
                break;
            }
        }

        if (snapZeroCrossings && refined > 0)
            refined = snapToZeroCrossing(buffer, refined, kDefaultZeroCrossRadius, effLen);

        if (!candidates.empty() && refined <= candidates.back().sample)
            continue;

        if (refined - lastOnsetSample < minSliceSamples && !candidates.empty())
            continue;

        // Look ahead slightly for local strength ranking
        float strength = curr;
        const int lookAheadEnd = juce::jmin(numFrames, f + 4);
        for (int k = f; k < lookAheadEnd; ++k)
            strength = juce::jmax(strength, env[(size_t)k]);

        candidates.push_back({ refined, strength });
        lastOnsetSample = refined;
        armed = false;
    }

    if (candidates.empty())
        return slices;

    // If more onsets than maxSlices, keep the strongest maxSlices sorted chronologically
    if ((int)candidates.size() > maxSlices)
    {
        std::sort(candidates.begin(), candidates.end(),
                  [](const CandidateOnset& a, const CandidateOnset& b) {
                      return a.strength > b.strength;
                  });
        candidates.resize((size_t)maxSlices);
        std::sort(candidates.begin(), candidates.end(),
                  [](const CandidateOnset& a, const CandidateOnset& b) {
                      return a.sample < b.sample;
                  });
    }

    slices.reserve(candidates.size());
    for (size_t i = 0; i < candidates.size(); ++i)
    {
        const int64_t start = juce::jlimit<int64_t>(0, effLen - 1, candidates[i].sample);
        const int64_t end = (i + 1 < candidates.size())
            ? juce::jlimit<int64_t>(start + 1, effLen, candidates[i + 1].sample)
            : effLen;
        if (end > start)
            slices.push_back({ start, end });
    }

    return slices;
}

//==============================================================================
std::vector<MpcChopSlice> MpcSampleChopper::chopByRegions(int64_t lengthInSamples,
                                                          int numRegions,
                                                          const juce::AudioBuffer<float>* bufferForZeroSnap,
                                                          bool snapZeroCrossings)
{
    std::vector<MpcChopSlice> slices;
    if (lengthInSamples <= 0 || numRegions <= 0)
        return slices;

    const int count = juce::jlimit(1, 64, numRegions);
    const int effectiveCount = (int)juce::jmin<int64_t>((int64_t)count, lengthInSamples);

    std::vector<int64_t> boundaries((size_t)effectiveCount + 1, 0);
    boundaries[0] = 0;
    boundaries[(size_t)effectiveCount] = lengthInSamples;

    for (int i = 1; i < effectiveCount; ++i)
    {
        int64_t b = (int64_t)std::llround(((double)i * (double)lengthInSamples) / (double)effectiveCount);
        if (snapZeroCrossings && bufferForZeroSnap != nullptr)
            b = snapToZeroCrossing(*bufferForZeroSnap, b, kDefaultZeroCrossRadius, lengthInSamples);
        const int64_t minAllowed = boundaries[(size_t)i - 1] + 1;
        const int64_t maxAllowed = lengthInSamples - (effectiveCount - i);
        boundaries[(size_t)i] = juce::jlimit(minAllowed, maxAllowed, b);
    }

    slices.reserve((size_t)effectiveCount);
    for (int i = 0; i < effectiveCount; ++i)
    {
        if (boundaries[(size_t)i + 1] > boundaries[(size_t)i])
            slices.push_back({ boundaries[(size_t)i], boundaries[(size_t)i + 1] });
    }
    return slices;
}

//==============================================================================
std::vector<MpcChopSlice> MpcSampleChopper::chopByBpmGrid(int64_t lengthInSamples,
                                                          double sampleRate,
                                                          double sampleBpm,
                                                          double beatsPerSlice,
                                                          int maxSlices,
                                                          const juce::AudioBuffer<float>* bufferForZeroSnap,
                                                          bool snapZeroCrossings)
{
    std::vector<MpcChopSlice> slices;
    if (lengthInSamples <= 0 || sampleRate <= 0.0 || sampleBpm <= 0.0
        || beatsPerSlice <= 0.0 || maxSlices <= 0)
    {
        return slices;
    }

    const double samplesPerBeat = sampleRate * (60.0 / sampleBpm);
    const double sliceLenSamples = samplesPerBeat * beatsPerSlice;
    if (sliceLenSamples < 1.0)
        return slices;

    const int cappedMax = juce::jlimit(1, 64, maxSlices);
    int64_t prevEnd = 0;

    for (int i = 0; i < cappedMax; ++i)
    {
        const int64_t start = prevEnd;
        if (start >= lengthInSamples)
            break;

        int64_t rawEnd = (int64_t)std::llround((double)(i + 1) * sliceLenSamples);
        rawEnd = juce::jmin(lengthInSamples, rawEnd);

        if (rawEnd < lengthInSamples && snapZeroCrossings && bufferForZeroSnap != nullptr)
            rawEnd = snapToZeroCrossing(*bufferForZeroSnap, rawEnd, kDefaultZeroCrossRadius, lengthInSamples);

        const int64_t end = juce::jlimit<int64_t>(start + 1, lengthInSamples, rawEnd);
        slices.push_back({ start, end });
        prevEnd = end;
    }

    return slices;
}

//==============================================================================
float MpcSampleChopper::computeAutoRepitchSemitones(double projectBpm, double sampleBpm)
{
    if (projectBpm <= 0.0 || sampleBpm <= 0.0)
        return 0.0f;

    const double semitones = 12.0 * std::log2(projectBpm / sampleBpm);
    return (float)juce::jlimit(-36.0, 36.0, semitones);
}

//==============================================================================
int MpcSampleChopper::insertManualSplit(std::vector<MpcChopSlice>& slices,
                                        int64_t splitSample,
                                        int64_t lengthInSamples,
                                        int maxSlices,
                                        const juce::AudioBuffer<float>* bufferForZeroSnap,
                                        bool snapZeroCrossings)
{
    if (lengthInSamples <= 2 || maxSlices <= 0 || (int)slices.size() >= maxSlices)
        return -1;

    int64_t pos = juce::jlimit<int64_t>(1, lengthInSamples - 1, splitSample);
    if (snapZeroCrossings && bufferForZeroSnap != nullptr)
        pos = juce::jlimit<int64_t>(1, lengthInSamples - 1,
                                    snapToZeroCrossing(*bufferForZeroSnap, pos, kDefaultZeroCrossRadius, lengthInSamples));

    if (slices.empty())
    {
        slices.push_back({ 0, pos });
        if ((int)slices.size() < maxSlices && pos < lengthInSamples)
        {
            slices.push_back({ pos, lengthInSamples });
            return 1;
        }
        return 0;
    }

    // Find containing slice
    for (size_t i = 0; i < slices.size(); ++i)
    {
        if (pos > slices[i].startSample + 1 && pos < slices[i].endSample - 1)
        {
            const int64_t origEnd = slices[i].endSample;
            slices[i].endSample = pos;
            slices.insert(slices.begin() + (std::ptrdiff_t)(i + 1), MpcChopSlice { pos, origEnd });
            return (int)(i + 1);
        }
    }

    // Otherwise append if split lies in an uncovered tail after the last slice
    if (pos > slices.back().endSample && pos < lengthInSamples)
    {
        slices.push_back({ pos, lengthInSamples });
        return (int)slices.size() - 1;
    }

    return -1;
}

//==============================================================================
void MpcSampleChopper::moveSliceBoundary(std::vector<MpcChopSlice>& slices,
                                         int sliceIndex,
                                         bool moveStart,
                                         int64_t targetSample,
                                         int64_t lengthInSamples,
                                         bool linkAdjacent,
                                         const juce::AudioBuffer<float>* bufferForZeroSnap,
                                         bool snapZeroCrossings)
{
    if (lengthInSamples <= 1 || sliceIndex < 0 || sliceIndex >= (int)slices.size())
        return;

    int64_t pos = juce::jlimit<int64_t>(0, lengthInSamples, targetSample);
    if (snapZeroCrossings && bufferForZeroSnap != nullptr && pos > 0 && pos < lengthInSamples)
        pos = snapToZeroCrossing(*bufferForZeroSnap, pos, kDefaultZeroCrossRadius, lengthInSamples);

    auto& cur = slices[(size_t)sliceIndex];
    if (moveStart)
    {
        int64_t minStart = 0;
        if (linkAdjacent && sliceIndex > 0)
            minStart = slices[(size_t)(sliceIndex - 1)].startSample + 1;
        const int64_t maxStart = juce::jmax<int64_t>(minStart, cur.endSample - 1);
        const int64_t clamped = juce::jlimit(minStart, maxStart, pos);
        const int64_t oldStart = cur.startSample;
        cur.startSample = clamped;

        if (linkAdjacent && sliceIndex > 0 && slices[(size_t)(sliceIndex - 1)].endSample == oldStart)
            slices[(size_t)(sliceIndex - 1)].endSample = clamped;
    }
    else
    {
        int64_t maxEnd = lengthInSamples;
        if (linkAdjacent && sliceIndex + 1 < (int)slices.size())
            maxEnd = slices[(size_t)(sliceIndex + 1)].endSample - 1;
        const int64_t minEnd = juce::jmin<int64_t>(maxEnd, cur.startSample + 1);
        const int64_t clamped = juce::jlimit(minEnd, maxEnd, pos);
        const int64_t oldEnd = cur.endSample;
        cur.endSample = clamped;

        if (linkAdjacent && sliceIndex + 1 < (int)slices.size() && slices[(size_t)(sliceIndex + 1)].startSample == oldEnd)
            slices[(size_t)(sliceIndex + 1)].startSample = clamped;
    }
}

//==============================================================================
std::pair<int64_t, int64_t> MpcSampleChopper::computeClipChopWindow(double sampleRate,
                                                                    int64_t totalLengthSamples,
                                                                    const StemChopRequest& req) noexcept
{
    if (totalLengthSamples <= 0)
        return { 0, 0 };

    const double sr = (std::isfinite(sampleRate) && sampleRate > 0.0) ? sampleRate : 44100.0;
    const double safeSrcOffset = (std::isfinite(req.sourceOffsetSeconds) && req.sourceOffsetSeconds > 0.0)
        ? req.sourceOffsetSeconds
        : 0.0;

    const int64_t clipSrcStart = juce::jlimit<int64_t>(
        0, totalLengthSamples, static_cast<int64_t>(std::llround(safeSrcOffset * sr)));
    const int64_t maxAvail = juce::jmax<int64_t>(0, totalLengthSamples - clipSrcStart);
    if (maxAvail <= 0)
        return { clipSrcStart, clipSrcStart };

    if (req.useLoopRegion)
    {
        float sFrac = req.loopStartFrac;
        float eFrac = req.loopEndFrac;
        sanitizeWindowLoopFracs(sFrac, eFrac);

        const int64_t rawStart = clipSrcStart + static_cast<int64_t>(
            std::llround(static_cast<double>(sFrac) * static_cast<double>(maxAvail)));
        const int64_t rawEnd = clipSrcStart + static_cast<int64_t>(
            std::llround(static_cast<double>(eFrac) * static_cast<double>(maxAvail)));

        const int64_t winStart = juce::jlimit<int64_t>(clipSrcStart, totalLengthSamples - 1, rawStart);
        const int64_t winEnd = juce::jlimit<int64_t>(winStart + 1, totalLengthSamples, rawEnd);
        return { winStart, winEnd };
    }

    int64_t effectiveClipSamples = maxAvail;
    if (std::isfinite(req.clipDurationSeconds) && req.clipDurationSeconds > 0.0)
    {
        const int64_t reqClipSamples = static_cast<int64_t>(std::llround(req.clipDurationSeconds * sr));
        if (reqClipSamples > 0)
            effectiveClipSamples = juce::jmin(maxAvail, reqClipSamples);
    }

    const int64_t winStart = juce::jlimit<int64_t>(0, totalLengthSamples - 1, clipSrcStart);
    const int64_t winEnd = juce::jlimit<int64_t>(winStart + 1, totalLengthSamples, clipSrcStart + effectiveClipSamples);
    return { winStart, winEnd };
}

//==============================================================================
std::vector<MpcChopSlice> MpcSampleChopper::chopWindow(const juce::AudioBuffer<float>& buffer,
                                                       double sampleRate,
                                                       int64_t totalLengthSamples,
                                                       const StemChopRequest& req)
{
    std::vector<MpcChopSlice> slices;
    const int64_t bufLen = static_cast<int64_t>(buffer.getNumSamples());
    const int numCh = buffer.getNumChannels();
    const int64_t effTotal = (bufLen > 0)
        ? ((totalLengthSamples > 0) ? juce::jmin(totalLengthSamples, bufLen) : bufLen)
        : juce::jmax<int64_t>(0, totalLengthSamples);

    if (effTotal <= 0 || req.maxSlices <= 0)
        return slices;

    const double sr = (std::isfinite(sampleRate) && sampleRate > 0.0) ? sampleRate : 44100.0;
    const auto [winStart, winEnd] = computeClipChopWindow(sr, effTotal, req);
    const int64_t winLen = winEnd - winStart;
    if (winLen <= 0)
        return slices;

    const int cappedMax = juce::jlimit(1, 64, req.maxSlices);
    const bool canSnap = req.snapZeroCrossings && numCh > 0 && bufLen > 0;
    constexpr int kWindowZeroCrossRadius = 256;

    if (req.mode == StemChopMode::Equal16)
        return buildEqualWindowSlices(buffer, winStart, winEnd, cappedMax, canSnap);

    if (req.mode == StemChopMode::BarQuarter
        || req.mode == StemChopMode::BarHalf
        || req.mode == StemChopMode::BarFull)
    {
        const double beatsPerSlice = (req.mode == StemChopMode::BarQuarter) ? 1.0
                                   : (req.mode == StemChopMode::BarHalf)    ? 2.0
                                                                            : 4.0;
        const double bpm = (std::isfinite(req.projectBpm) && req.projectBpm > 0.0)
            ? juce::jlimit(20.0, 320.0, req.projectBpm)
            : 120.0;
        const double samplesPerBeat = sr * (60.0 / bpm);
        const double sliceLenSamples = samplesPerBeat * beatsPerSlice;
        if (sliceLenSamples < 1.0)
            return buildEqualWindowSlices(buffer, winStart, winEnd, cappedMax, canSnap);

        int64_t prevEnd = winStart;
        slices.reserve(static_cast<size_t>(cappedMax));
        for (int i = 0; i < cappedMax; ++i)
        {
            const int64_t start = prevEnd;
            if (start >= winEnd)
                break;

            int64_t rawEnd = winStart + static_cast<int64_t>(std::llround(static_cast<double>(i + 1) * sliceLenSamples));
            rawEnd = juce::jmin(winEnd, rawEnd);

            if (rawEnd < winEnd && canSnap)
                rawEnd = snapToZeroCrossingInRange(buffer, rawEnd, kWindowZeroCrossRadius, start + 1, winEnd);

            const int64_t end = juce::jlimit<int64_t>(start + 1, winEnd, rawEnd);
            slices.push_back({ start, end });
            prevEnd = end;
        }
        return slices;
    }

    // StemChopMode::Transient: scan [winStart, winEnd) directly with zero buffer copy
    if (numCh <= 0 || bufLen <= 0 || winLen <= 1)
        return buildEqualWindowSlices(buffer, winStart, winEnd, cappedMax, canSnap);

    const float clampedSens = std::isfinite(req.transientSensitivity)
        ? juce::jlimit(0.0f, 1.0f, req.transientSensitivity)
        : 0.55f;
    const float safeMinSliceMs = (std::isfinite(req.minSliceMs) && req.minSliceMs >= 1.0f)
        ? req.minSliceMs
        : 60.0f;
    const int64_t minSliceSamples = juce::jmax<int64_t>(
        1, static_cast<int64_t>(std::llround(static_cast<double>(safeMinSliceMs) * 0.001 * sr)));

    const int hopSamples = juce::jmax(1, static_cast<int>(std::round(0.001 * sr)));
    const int winSamples = juce::jmax(hopSamples, static_cast<int>(std::round(0.002 * sr)));
    const int numFrames = static_cast<int>((winLen + hopSamples - 1) / hopSamples);
    if (numFrames <= 0)
        return buildEqualWindowSlices(buffer, winStart, winEnd, cappedMax, canSnap);

    std::vector<float> env(static_cast<size_t>(numFrames), 0.0f);
    float globalPeak = 0.0f;

    for (int f = 0; f < numFrames; ++f)
    {
        const int64_t frameBegin = winStart + static_cast<int64_t>(f) * hopSamples;
        const int64_t frameFinish = juce::jmin(winEnd, frameBegin + winSamples);
        float sumSq = 0.0f;
        float framePeak = 0.0f;
        const int64_t count = juce::jmax<int64_t>(1, frameFinish - frameBegin);
        for (int64_t s = frameBegin; s < frameFinish; ++s)
        {
            const float v = std::abs(monoSampleAt(buffer, numCh, s));
            sumSq += v * v;
            if (v > framePeak)
                framePeak = v;
        }
        const float rms = std::sqrt(sumSq / static_cast<float>(count));
        const float level = 0.65f * rms + 0.35f * framePeak;
        env[static_cast<size_t>(f)] = level;
        if (level > globalPeak)
            globalPeak = level;
    }

    if (globalPeak < 1.0e-5f)
        return buildEqualWindowSlices(buffer, winStart, winEnd, cappedMax, canSnap);

    const float threshold = globalPeak * (0.75f * std::pow(0.04f, clampedSens));
    const float rearmFloor = threshold * 0.45f;

    struct CandidateOnset
    {
        int64_t sample = 0;
        float strength = 0.0f;
    };
    std::vector<CandidateOnset> candidates;

    bool armed = true;
    int64_t lastOnsetSample = winStart - minSliceSamples * 2;
    constexpr int kTrailingAvgFrames = 12;

    for (int f = 0; f < numFrames; ++f)
    {
        const float curr = env[static_cast<size_t>(f)];

        if (!armed && curr < rearmFloor)
            armed = true;

        float trailingAvg = 0.0f;
        if (f > 0)
        {
            const int trailStart = juce::jmax(0, f - kTrailingAvgFrames);
            float sum = 0.0f;
            for (int k = trailStart; k < f; ++k)
                sum += env[static_cast<size_t>(k)];
            trailingAvg = sum / static_cast<float>(f - trailStart);
        }

        const bool risingJump = (f == 0 && curr >= threshold)
                             || (curr >= threshold && (armed || (trailingAvg > 1e-6f && curr > trailingAvg * 1.85f)));
        if (!risingJump)
            continue;

        const int64_t frameStart = winStart + static_cast<int64_t>(f) * hopSamples;
        if (frameStart - lastOnsetSample < minSliceSamples)
            continue;

        const int64_t searchStart = juce::jmax(winStart, frameStart - hopSamples);
        const int64_t searchEnd = juce::jmin(winEnd, frameStart + winSamples);
        float localPeak = 0.0f;
        for (int64_t s = searchStart; s < searchEnd; ++s)
            localPeak = juce::jmax(localPeak, std::abs(monoSampleAt(buffer, numCh, s)));

        const float edgeThresh = localPeak * 0.15f;
        int64_t refined = frameStart;
        for (int64_t s = searchStart; s < searchEnd; ++s)
        {
            if (std::abs(monoSampleAt(buffer, numCh, s)) >= edgeThresh)
            {
                refined = s;
                break;
            }
        }

        if (canSnap && refined > winStart)
            refined = snapToZeroCrossingInRange(buffer, refined, kWindowZeroCrossRadius, winStart, winEnd);

        refined = juce::jlimit<int64_t>(winStart, winEnd - 1, refined);

        if (!candidates.empty() && refined <= candidates.back().sample)
            continue;

        if (!candidates.empty() && (refined - lastOnsetSample) < minSliceSamples)
            continue;

        float strength = curr;
        const int lookAheadEnd = juce::jmin(numFrames, f + 4);
        for (int k = f; k < lookAheadEnd; ++k)
            strength = juce::jmax(strength, env[static_cast<size_t>(k)]);

        candidates.push_back({ refined, strength });
        lastOnsetSample = refined;
        armed = false;
    }

    if (candidates.size() < 2)
        return buildEqualWindowSlices(buffer, winStart, winEnd, cappedMax, canSnap);

    if (static_cast<int>(candidates.size()) > cappedMax)
    {
        std::sort(candidates.begin(), candidates.end(),
                  [](const CandidateOnset& a, const CandidateOnset& b) {
                      return a.strength > b.strength;
                  });
        candidates.resize(static_cast<size_t>(cappedMax));
        std::sort(candidates.begin(), candidates.end(),
                  [](const CandidateOnset& a, const CandidateOnset& b) {
                      return a.sample < b.sample;
                  });
    }

    slices.reserve(candidates.size());
    for (size_t i = 0; i < candidates.size(); ++i)
    {
        const int64_t start = juce::jlimit<int64_t>(winStart, winEnd - 1, candidates[i].sample);
        const int64_t end = (i + 1 < candidates.size())
            ? juce::jlimit<int64_t>(start + 1, winEnd, candidates[i + 1].sample)
            : winEnd;
        if (end > start)
            slices.push_back({ start, end });
    }

    if (slices.size() < 2)
        return buildEqualWindowSlices(buffer, winStart, winEnd, cappedMax, canSnap);

    return slices;
}

//==============================================================================
void MpcLazyChopSession::reset(int64_t totalLengthSamples,
                               double sampleRate,
                               int maxSlices,
                               float minSliceMs)
{
    totalLength = juce::jmax<int64_t>(0, totalLengthSamples);
    maxSlicesLimit = juce::jlimit(1, 64, maxSlices);
    const double sr = (sampleRate > 0.0) ? sampleRate : 44100.0;
    minSpacingSamples = juce::jmax<int64_t>(1, (int64_t)std::llround(juce::jmax(1.0f, minSliceMs) * 0.001 * sr));
    markers.clear();
    active = (totalLength > 1);
}

bool MpcLazyChopSession::recordTap(int64_t playheadSample,
                                   const juce::AudioBuffer<float>* bufferForZeroSnap,
                                   bool snapZeroCrossings)
{
    if (!active || totalLength <= 1 || (int)markers.size() >= maxSlicesLimit)
        return false;

    int64_t pos = juce::jlimit<int64_t>(0, totalLength - 1, playheadSample);
    if (snapZeroCrossings && bufferForZeroSnap != nullptr && pos > 0)
        pos = MpcSampleChopper::snapToZeroCrossing(*bufferForZeroSnap, pos,
                                                   MpcSampleChopper::kDefaultZeroCrossRadius, totalLength);

    if (!markers.empty())
    {
        if (pos <= markers.back() || (pos - markers.back()) < minSpacingSamples)
            return false;
    }

    markers.push_back(pos);
    return true;
}

bool MpcLazyChopSession::undoLastTap()
{
    if (markers.empty())
        return false;
    markers.pop_back();
    return true;
}

std::vector<MpcChopSlice> MpcLazyChopSession::buildSlices() const
{
    std::vector<MpcChopSlice> result;
    if (markers.empty() || totalLength <= 1)
        return result;

    result.reserve(markers.size());
    for (size_t i = 0; i < markers.size(); ++i)
    {
        const int64_t start = juce::jlimit<int64_t>(0, totalLength - 1, markers[i]);
        const int64_t end = (i + 1 < markers.size())
            ? juce::jlimit<int64_t>(start + 1, totalLength, markers[i + 1])
            : totalLength;
        if (end > start)
            result.push_back({ start, end });
    }
    return result;
}

} // namespace mmg
