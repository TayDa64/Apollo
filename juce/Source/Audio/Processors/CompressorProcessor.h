#pragma once

#include "ProcessorBase.h"
#include <juce_dsp/juce_dsp.h>

#include <atomic>
#include <cmath>

namespace Audio
{
    /**
     * Compressor processor with standard controls.
     * Lock-free atomic parameter updates with zero audio-thread heap allocations.
     */
    class CompressorProcessor : public ProcessorBase
    {
    public:
        CompressorProcessor()
            : ProcessorBase(BusesProperties()
                .withInput("Input", juce::AudioChannelSet::stereo(), true)
                .withOutput("Output", juce::AudioChannelSet::stereo(), true))
        {
        }

        const juce::String getName() const override { return "Compressor"; }

        void prepareToPlay(double sampleRate, int samplesPerBlock) override
        {
            juce::dsp::ProcessSpec spec;
            spec.sampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
            spec.maximumBlockSize = static_cast<juce::uint32>(juce::jmax(1, samplesPerBlock));
            spec.numChannels = 2;

            compressor.prepare(spec);
            updateCompressor();
            dirty.store(false, std::memory_order_release);
            prepared = true;
        }

        void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
        {
            if (!prepared || !enabled.load(std::memory_order_relaxed))
                return;

            const int numSamples = buffer.getNumSamples();
            const int numCh = juce::jmin(2, buffer.getNumChannels());
            if (numSamples <= 0 || numCh <= 0)
                return;

            if (dirty.exchange(false, std::memory_order_acq_rel))
                updateCompressor();

            for (int ch = 0; ch < numCh; ++ch)
            {
                float* data = buffer.getWritePointer(ch);
                for (int i = 0; i < numSamples; ++i)
                {
                    if (!std::isfinite(data[i]))
                        data[i] = 0.0f;
                }
            }

            auto block = juce::dsp::AudioBlock<float>(buffer).getSubsetChannelBlock(
                0, static_cast<size_t>(numCh));
            juce::dsp::ProcessContextReplacing<float> context(block);
            compressor.process(context);

            bool hadNonFinite = false;
            for (int ch = 0; ch < numCh; ++ch)
            {
                float* data = buffer.getWritePointer(ch);
                for (int i = 0; i < numSamples; ++i)
                {
                    if (!std::isfinite(data[i]))
                    {
                        data[i] = 0.0f;
                        hadNonFinite = true;
                    }
                }
            }
            if (hadNonFinite)
                compressor.reset();
        }

        void reset() override
        {
            if (prepared)
                compressor.reset();
        }

        // Parameters (lock-free, safe from UI or audio thread)
        void setThreshold(float thresholdDb) noexcept
        {
            threshold.store(juce::jlimit(-60.0f, 0.0f, thresholdDb), std::memory_order_relaxed);
            dirty.store(true, std::memory_order_release);
        }

        void setRatio(float r) noexcept
        {
            ratio.store(juce::jlimit(1.0f, 20.0f, r), std::memory_order_relaxed);
            dirty.store(true, std::memory_order_release);
        }

        void setAttack(float attackMs) noexcept
        {
            attack.store(juce::jlimit(0.1f, 100.0f, attackMs), std::memory_order_relaxed);
            dirty.store(true, std::memory_order_release);
        }

        void setRelease(float releaseMs) noexcept
        {
            release.store(juce::jlimit(10.0f, 1000.0f, releaseMs), std::memory_order_relaxed);
            dirty.store(true, std::memory_order_release);
        }

        void setEnabled(bool e) noexcept { enabled.store(e, std::memory_order_relaxed); }
        bool isEnabled() const noexcept { return enabled.load(std::memory_order_relaxed); }

        bool setParameterByName(const juce::String& key, float value) noexcept override
        {
            if (!std::isfinite(value))
                return false;
            if (key == "threshold") { setThreshold(value); return true; }
            if (key == "ratio")     { setRatio(value);     return true; }
            if (key == "attack")    { setAttack(value);    return true; }
            if (key == "release")   { setRelease(value);   return true; }
            return false;
        }

        void writeParametersToObject(juce::DynamicObject& obj) const override
        {
            obj.setProperty("threshold", static_cast<double>(threshold.load(std::memory_order_relaxed)));
            obj.setProperty("ratio",     static_cast<double>(ratio.load(std::memory_order_relaxed)));
            obj.setProperty("attack",    static_cast<double>(attack.load(std::memory_order_relaxed)));
            obj.setProperty("release",   static_cast<double>(release.load(std::memory_order_relaxed)));
        }

    private:
        void updateCompressor() noexcept
        {
            compressor.setThreshold(threshold.load(std::memory_order_relaxed));
            compressor.setRatio(ratio.load(std::memory_order_relaxed));
            compressor.setAttack(attack.load(std::memory_order_relaxed));
            compressor.setRelease(release.load(std::memory_order_relaxed));
        }

        juce::dsp::Compressor<float> compressor;
        bool prepared = false;

        std::atomic<float> threshold { -20.0f };
        std::atomic<float> ratio { 4.0f };
        std::atomic<float> attack { 10.0f };
        std::atomic<float> release { 100.0f };
        std::atomic<bool> enabled { true };
        std::atomic<bool> dirty { false };

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(CompressorProcessor)
    };
}
