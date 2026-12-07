#pragma once

#include "ProcessorBase.h"
#include <juce_dsp/juce_dsp.h>

#include <atomic>
#include <cmath>

namespace Audio
{
    /**
     * Brick-wall limiter for master bus and insert slots.
     * Lock-free atomic parameter updates with zero audio-thread heap allocations.
     */
    class LimiterProcessor : public ProcessorBase
    {
    public:
        LimiterProcessor()
            : ProcessorBase(BusesProperties()
                .withInput("Input", juce::AudioChannelSet::stereo(), true)
                .withOutput("Output", juce::AudioChannelSet::stereo(), true))
        {
        }

        const juce::String getName() const override { return "Limiter"; }

        void prepareToPlay(double sampleRate, int samplesPerBlock) override
        {
            juce::dsp::ProcessSpec spec;
            spec.sampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
            spec.maximumBlockSize = static_cast<juce::uint32>(juce::jmax(1, samplesPerBlock));
            spec.numChannels = 2;

            limiter.prepare(spec);
            updateLimiter();
            dirty.store(false, std::memory_order_release);
        }

        void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
        {
            if (!enabled.load(std::memory_order_relaxed))
                return;

            if (dirty.exchange(false, std::memory_order_acq_rel))
                updateLimiter();

            juce::dsp::AudioBlock<float> block(buffer);
            juce::dsp::ProcessContextReplacing<float> context(block);
            limiter.process(context);
        }

        void reset() override
        {
            limiter.reset();
        }

        // Parameters (lock-free, safe from UI or audio thread)
        void setThreshold(float thresholdDb) noexcept
        {
            threshold.store(juce::jlimit(-20.0f, 0.0f, thresholdDb), std::memory_order_relaxed);
            dirty.store(true, std::memory_order_release);
        }

        void setRelease(float releaseMs) noexcept
        {
            release.store(juce::jlimit(1.0f, 500.0f, releaseMs), std::memory_order_relaxed);
            dirty.store(true, std::memory_order_release);
        }

        void setEnabled(bool e) noexcept { enabled.store(e, std::memory_order_relaxed); }
        bool isEnabled() const noexcept { return enabled.load(std::memory_order_relaxed); }

        bool setParameterByName(const juce::String& key, float value) noexcept override
        {
            if (!std::isfinite(value))
                return false;
            if (key == "ceiling" || key == "ceiling_db" || key == "threshold")
            {
                setThreshold(value);
                return true;
            }
            if (key == "release")
            {
                setRelease(value);
                return true;
            }
            return false;
        }

        void writeParametersToObject(juce::DynamicObject& obj) const override
        {
            const double ceilVal = static_cast<double>(threshold.load(std::memory_order_relaxed));
            if (obj.hasProperty("threshold") && !obj.hasProperty("ceiling"))
                obj.setProperty("threshold", ceilVal);
            else
                obj.setProperty("ceiling", ceilVal);
            obj.setProperty("release", static_cast<double>(release.load(std::memory_order_relaxed)));
        }

    private:
        void updateLimiter() noexcept
        {
            limiter.setThreshold(threshold.load(std::memory_order_relaxed));
            limiter.setRelease(release.load(std::memory_order_relaxed));
        }

        juce::dsp::Limiter<float> limiter;

        std::atomic<float> threshold { -1.0f };
        std::atomic<float> release { 100.0f };
        std::atomic<bool> enabled { true };
        std::atomic<bool> dirty { false };

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(LimiterProcessor)
    };
}
