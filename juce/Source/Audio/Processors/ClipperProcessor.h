#pragma once

#include "ProcessorBase.h"
#include <juce_dsp/juce_dsp.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>

namespace Audio
{
    /**
     * Studio Peak Clipper / Waveshaper with C1-continuous variable knee,
     * post-drive Delta audition mode, and optional 2x halfband oversampling.
     *
     * Strictly zero audio-thread heap allocations and lock-free atomic controls.
     */
    class ClipperProcessor : public ProcessorBase
    {
    public:
        ClipperProcessor()
            : ProcessorBase(BusesProperties()
                .withInput("Input", juce::AudioChannelSet::stereo(), true)
                .withOutput("Output", juce::AudioChannelSet::stereo(), true)),
              oversampler(2, 1, juce::dsp::Oversampling<float>::filterHalfBandPolyphaseIIR, true)
        {
        }

        const juce::String getName() const override { return "Clipper"; }

        void prepareToPlay(double sampleRate, int samplesPerBlock) override
        {
            currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
            preparedBlockSize = juce::jmax(64, samplesPerBlock > 0 ? samplesPerBlock : 512);

            oversampler.initProcessing(static_cast<size_t>(preparedBlockSize));
            oversampler.reset();
            osLatencySamples = juce::jlimit(0.0f, static_cast<float>(kDelayRingSize - 2),
                                            oversampler.getLatencyInSamples());

            dryScratch.setSize(2, preparedBlockSize, false, true, false);
            drivenScratch.setSize(2, preparedBlockSize, false, true, false);
            clearDelayRings();
            wasOversamplingActive = false;
            lastClipReductionDb.store(0.0f, std::memory_order_relaxed);
        }

        void reset() override
        {
            oversampler.reset();
            clearDelayRings();
            wasOversamplingActive = false;
            lastClipReductionDb.store(0.0f, std::memory_order_relaxed);
        }

        void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
        {
            if (!enabled.load(std::memory_order_relaxed))
            {
                lastClipReductionDb.store(0.0f, std::memory_order_relaxed);
                return;
            }

            const int totalSamples = buffer.getNumSamples();
            const int numCh = juce::jmin(2, buffer.getNumChannels());
            if (totalSamples <= 0 || numCh <= 0)
                return;

            const float drvDb = driveDb.load(std::memory_order_relaxed);
            const float ceilDb = ceilingDb.load(std::memory_order_relaxed);
            const float kneeVal = knee.load(std::memory_order_relaxed);
            const float mixVal = mix.load(std::memory_order_relaxed);
            const float outDb = outputDb.load(std::memory_order_relaxed);
            const bool isDelta = delta.load(std::memory_order_relaxed) >= 0.5f;
            const bool useOs = (oversample.load(std::memory_order_relaxed) >= 0.5f)
                               && (preparedBlockSize > 0)
                               && (drivenScratch.getNumSamples() >= preparedBlockSize);

            const float driveGain = juce::Decibels::decibelsToGain(drvDb);
            const float ceilingLin = juce::jmax(1e-6f, juce::Decibels::decibelsToGain(ceilDb));
            const float outGain = juce::Decibels::decibelsToGain(outDb);
            const float dryMix = 1.0f - mixVal;

            if (useOs && !wasOversamplingActive)
            {
                oversampler.reset();
                clearDelayRings();
            }
            wasOversamplingActive = useOs;

            float peakReductionDb = 0.0f;

            if (!useOs)
            {
                for (int ch = 0; ch < numCh; ++ch)
                {
                    float* data = buffer.getWritePointer(ch);
                    for (int i = 0; i < totalSamples; ++i)
                    {
                        const float dry = data[i];
                        const float driven = dry * driveGain;
                        const float clipped = shapeSample(driven, ceilingLin, kneeVal);

                        const float absDriven = std::abs(driven);
                        const float absClipped = std::abs(clipped);
                        if (absDriven > absClipped && absDriven > 1e-6f)
                        {
                            const float redDb = 20.0f * std::log10(absDriven / juce::jmax(1e-6f, absClipped));
                            if (redDb > peakReductionDb)
                                peakReductionDb = redDb;
                        }

                        if (isDelta)
                        {
                            data[i] = (driven - clipped) * outGain;
                        }
                        else
                        {
                            const float wet = clipped * outGain;
                            data[i] = dry * dryMix + wet * mixVal;
                        }
                    }
                }
            }
            else
            {
                // Process in zero-alloc chunks up to preparedBlockSize
                const int maxChunk = juce::jmax(1, preparedBlockSize);
                const int delayInt = static_cast<int>(std::floor(osLatencySamples));
                const float delayFrac = osLatencySamples - static_cast<float>(delayInt);

                for (int offset = 0; offset < totalSamples; offset += maxChunk)
                {
                    const int chunkLen = juce::jmin(maxChunk, totalSamples - offset);

                    // Stage 1: prepare dry & driven scratch (always 2ch for stereo oversampler)
                    for (int ch = 0; ch < numCh; ++ch)
                    {
                        const float* src = buffer.getReadPointer(ch, offset);
                        float* dryDst = dryScratch.getWritePointer(ch);
                        float* drvDst = drivenScratch.getWritePointer(ch);
                        for (int i = 0; i < chunkLen; ++i)
                        {
                            dryDst[i] = src[i];
                            drvDst[i] = src[i] * driveGain;
                        }
                    }
                    if (numCh == 1)
                    {
                        dryScratch.copyFrom(1, 0, dryScratch, 0, 0, chunkLen);
                        drivenScratch.copyFrom(1, 0, drivenScratch, 0, 0, chunkLen);
                    }

                    // Stage 2: push driven samples into per-channel latency-alignment ring (for delta mode)
                    // and read latency-aligned driven values into dryScratch if in delta mode
                    if (isDelta)
                    {
                        for (int ch = 0; ch < numCh; ++ch)
                        {
                            const float* drvPtr = drivenScratch.getReadPointer(ch);
                            float* alignedDst = dryScratch.getWritePointer(ch);
                            auto& ring = delayRing[(size_t)ch];
                            int writeIdx = delayWriteIndex[(size_t)ch];
                            for (int i = 0; i < chunkLen; ++i)
                            {
                                ring[(size_t)writeIdx] = drvPtr[i];
                                const int idx0 = (writeIdx - delayInt) & kDelayRingMask;
                                const int idx1 = (writeIdx - delayInt - 1) & kDelayRingMask;
                                alignedDst[i] = ring[(size_t)idx0] * (1.0f - delayFrac)
                                              + ring[(size_t)idx1] * delayFrac;
                                writeIdx = (writeIdx + 1) & kDelayRingMask;
                            }
                            delayWriteIndex[(size_t)ch] = writeIdx;
                        }
                    }
                    else
                    {
                        // Keep ring updated so switching delta on mid-playback has valid history
                        for (int ch = 0; ch < numCh; ++ch)
                        {
                            const float* drvPtr = drivenScratch.getReadPointer(ch);
                            auto& ring = delayRing[(size_t)ch];
                            int writeIdx = delayWriteIndex[(size_t)ch];
                            for (int i = 0; i < chunkLen; ++i)
                            {
                                ring[(size_t)writeIdx] = drvPtr[i];
                                writeIdx = (writeIdx + 1) & kDelayRingMask;
                            }
                            delayWriteIndex[(size_t)ch] = writeIdx;
                        }
                    }

                    // Stage 3: 2x upsample -> C1 waveshape -> downsample in place on drivenScratch
                    juce::dsp::AudioBlock<float> baseBlock(drivenScratch);
                    auto subBlock = baseBlock.getSubBlock(0, static_cast<size_t>(chunkLen));
                    auto osBlock = oversampler.processSamplesUp(subBlock);
                    const size_t osSamples = osBlock.getNumSamples();
                    const size_t osChannels = osBlock.getNumChannels();
                    for (size_t ch = 0; ch < osChannels; ++ch)
                    {
                        float* osData = osBlock.getChannelPointer(ch);
                        for (size_t i = 0; i < osSamples; ++i)
                        {
                            const float d = osData[i];
                            const float c = shapeSample(d, ceilingLin, kneeVal);
                            const float absD = std::abs(d);
                            const float absC = std::abs(c);
                            if (absD > absC && absD > 1e-6f)
                            {
                                const float redDb = 20.0f * std::log10(absD / juce::jmax(1e-6f, absC));
                                if (redDb > peakReductionDb)
                                    peakReductionDb = redDb;
                            }
                            osData[i] = c;
                        }
                    }
                    oversampler.processSamplesDown(subBlock);

                    // Stage 4: write final output (guaranteed |y_c| <= ceilingLin)
                    for (int ch = 0; ch < numCh; ++ch)
                    {
                        float* dst = buffer.getWritePointer(ch, offset);
                        const float* clippedPtr = drivenScratch.getReadPointer(ch);
                        const float* auxPtr = dryScratch.getReadPointer(ch);
                        for (int i = 0; i < chunkLen; ++i)
                        {
                            const float clipped = juce::jlimit(-ceilingLin, ceilingLin, clippedPtr[i]);
                            if (isDelta)
                            {
                                dst[i] = (auxPtr[i] - clipped) * outGain;
                            }
                            else
                            {
                                const float wet = clipped * outGain;
                                dst[i] = auxPtr[i] * dryMix + wet * mixVal;
                            }
                        }
                    }
                }
            }

            lastClipReductionDb.store(peakReductionDb, std::memory_order_relaxed);
        }

        //==============================================================================
        // C1-Continuous Variable-Knee Shaping Function (pure, static, testable)
        //==============================================================================
        static inline float shapeSample(float driven, float ceilingLin, float kneeVal) noexcept
        {
            const float u = driven / ceilingLin;
            const float absU = std::abs(u);
            const float k = juce::jlimit(0.0f, 1.0f, kneeVal);
            const float t = 1.0f - 0.5f * k; // [0.5, 1.0]

            // Bit-exact linear transparency below knee threshold
            if (absU <= t)
                return driven;

            const float sign = (u >= 0.0f) ? 1.0f : -1.0f;

            // Hard clip when knee < 1e-4
            if (k < 1e-4f)
                return sign * ceilingLin;

            // Smooth C1 tanh transition strictly bounded by |y_c| <= ceilingLin
            const float w = 1.0f - t; // 0.5 * k >= 5e-5
            const float shaped = t + w * std::tanh((absU - t) / w);
            return sign * ceilingLin * juce::jmin(1.0f, shaped);
        }

        //==============================================================================
        // Lock-Free Parameter Setters / Getters
        //==============================================================================
        void setDriveDb(float db) noexcept       { driveDb.store(juce::jlimit(0.0f, 24.0f, db), std::memory_order_relaxed); }
        float getDriveDb() const noexcept        { return driveDb.load(std::memory_order_relaxed); }

        void setCeilingDb(float db) noexcept     { ceilingDb.store(juce::jlimit(-18.0f, 0.0f, db), std::memory_order_relaxed); }
        float getCeilingDb() const noexcept      { return ceilingDb.load(std::memory_order_relaxed); }

        void setKnee(float k) noexcept           { knee.store(juce::jlimit(0.0f, 1.0f, k), std::memory_order_relaxed); }
        float getKnee() const noexcept           { return knee.load(std::memory_order_relaxed); }

        void setMix(float m) noexcept            { mix.store(juce::jlimit(0.0f, 1.0f, m), std::memory_order_relaxed); }
        float getMix() const noexcept            { return mix.load(std::memory_order_relaxed); }

        void setOutputDb(float db) noexcept      { outputDb.store(juce::jlimit(-12.0f, 12.0f, db), std::memory_order_relaxed); }
        float getOutputDb() const noexcept       { return outputDb.load(std::memory_order_relaxed); }

        void setDelta(bool d) noexcept           { delta.store(d ? 1.0f : 0.0f, std::memory_order_relaxed); }
        bool isDeltaEnabled() const noexcept     { return delta.load(std::memory_order_relaxed) >= 0.5f; }

        void setOversample(bool os2x) noexcept   { oversample.store(os2x ? 1.0f : 0.0f, std::memory_order_relaxed); }
        bool isOversampleEnabled() const noexcept { return oversample.load(std::memory_order_relaxed) >= 0.5f; }

        void setEnabled(bool e) noexcept         { enabled.store(e, std::memory_order_relaxed); }
        bool isEnabled() const noexcept          { return enabled.load(std::memory_order_relaxed); }

        float getLastClipReductionDb() const noexcept { return lastClipReductionDb.load(std::memory_order_relaxed); }

        //==============================================================================
        // Live Atomic Parameter Interface
        //==============================================================================
        bool setParameterByName(const juce::String& key, float value) noexcept override
        {
            if (!std::isfinite(value))
                return false;
            if (key == "drive_db" || key == "drive")        { setDriveDb(value);            return true; }
            if (key == "ceiling_db" || key == "ceiling")    { setCeilingDb(value);          return true; }
            if (key == "knee")                              { setKnee(value);               return true; }
            if (key == "mix")                               { setMix(value);                return true; }
            if (key == "output_db" || key == "output")      { setOutputDb(value);           return true; }
            if (key == "delta" || key == "delta_mode")      { setDelta(value >= 0.5f);      return true; }
            if (key == "oversample")                        { setOversample(value >= 0.5f); return true; }
            return false;
        }

        void writeParametersToObject(juce::DynamicObject& obj) const override
        {
            obj.setProperty("drive_db",   static_cast<double>(driveDb.load(std::memory_order_relaxed)));
            obj.setProperty("ceiling_db", static_cast<double>(ceilingDb.load(std::memory_order_relaxed)));
            obj.setProperty("knee",       static_cast<double>(knee.load(std::memory_order_relaxed)));
            obj.setProperty("mix",        static_cast<double>(mix.load(std::memory_order_relaxed)));
            obj.setProperty("output_db",  static_cast<double>(outputDb.load(std::memory_order_relaxed)));
            const double deltaVal = delta.load(std::memory_order_relaxed) >= 0.5f ? 1.0 : 0.0;
            obj.setProperty("delta", deltaVal);
            if (obj.hasProperty("delta_mode"))
                obj.setProperty("delta_mode", deltaVal);
            obj.setProperty("oversample", oversample.load(std::memory_order_relaxed) >= 0.5f ? 1.0 : 0.0);
        }

        std::atomic<float> lastClipReductionDb { 0.0f };

    private:
        static constexpr int kDelayRingSize = 64;
        static constexpr int kDelayRingMask = kDelayRingSize - 1;

        void clearDelayRings() noexcept
        {
            for (auto& ring : delayRing)
                ring.fill(0.0f);
            delayWriteIndex = { 0, 0 };
        }

        juce::dsp::Oversampling<float> oversampler;
        juce::AudioBuffer<float> dryScratch;
        juce::AudioBuffer<float> drivenScratch;
        std::array<std::array<float, kDelayRingSize>, 2> delayRing {};
        std::array<int, 2> delayWriteIndex { 0, 0 };

        double currentSampleRate = 44100.0;
        int preparedBlockSize = 512;
        float osLatencySamples = 0.0f;
        bool wasOversamplingActive = false;

        std::atomic<float> driveDb { 0.0f };
        std::atomic<float> ceilingDb { -0.3f };
        std::atomic<float> knee { 0.35f };
        std::atomic<float> mix { 1.0f };
        std::atomic<float> outputDb { 0.0f };
        std::atomic<float> delta { 0.0f };
        std::atomic<float> oversample { 0.0f };
        std::atomic<bool> enabled { true };

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ClipperProcessor)
    };
}
