#pragma once

#include "ProcessorBase.h"
#include <juce_dsp/juce_dsp.h>

#include <atomic>
#include <cmath>

namespace Audio
{
    /**
     * Stereo delay processor with feedback.
     * Lock-free atomic parameter updates preserve live delay tails.
     */
    class DelayProcessor : public ProcessorBase
    {
    public:
        DelayProcessor()
            : ProcessorBase(BusesProperties()
                .withInput("Input", juce::AudioChannelSet::stereo(), true)
                .withOutput("Output", juce::AudioChannelSet::stereo(), true))
        {
        }

        const juce::String getName() const override { return "Delay"; }

        void prepareToPlay(double sampleRate, int samplesPerBlock) override
        {
            currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;

            juce::dsp::ProcessSpec spec;
            spec.sampleRate = currentSampleRate;
            spec.maximumBlockSize = static_cast<juce::uint32>(juce::jmax(1, samplesPerBlock));
            spec.numChannels = 2;

            // Max 2 seconds of delay
            delayLine.setMaximumDelayInSamples(static_cast<int>(currentSampleRate * 2.0));
            delayLine.prepare(spec);

            updateDelay();
            delayDirty.store(false, std::memory_order_release);
            prepared = true;
        }

        void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
        {
            if (!prepared || !enabled.load(std::memory_order_relaxed))
                return;

            const auto numSamples = buffer.getNumSamples();
            const auto numChannels = juce::jmin(2, buffer.getNumChannels());
            if (numSamples <= 0 || numChannels <= 0)
                return;

            if (delayDirty.exchange(false, std::memory_order_acq_rel))
                updateDelay();

            const float curFeedback = feedback.load(std::memory_order_relaxed);
            const float curWet = wetLevel.load(std::memory_order_relaxed);
            const float curDry = dryLevel.load(std::memory_order_relaxed);

            for (int sample = 0; sample < numSamples; ++sample)
            {
                for (int channel = 0; channel < numChannels; ++channel)
                {
                    const float rawInput = buffer.getSample(channel, sample);
                    const float inputSample = std::isfinite(rawInput) ? rawInput : 0.0f;
                    const float rawDelayed = delayLine.popSample(channel);
                    const float delayedSample = std::isfinite(rawDelayed) ? rawDelayed : 0.0f;

                    const float feedSample = inputSample + (delayedSample * curFeedback);
                    delayLine.pushSample(channel, std::isfinite(feedSample) ? feedSample : 0.0f);

                    const float outputSample = (inputSample * curDry) + (delayedSample * curWet);
                    buffer.setSample(channel, sample, std::isfinite(outputSample) ? outputSample : 0.0f);
                }
            }
        }

        void reset() override
        {
            if (prepared)
                delayLine.reset();
        }

        // Parameters (lock-free, safe from UI or audio thread)
        void setDelayTime(float timeMs) noexcept
        {
            delayTimeMs.store(juce::jlimit(1.0f, 2000.0f, timeMs), std::memory_order_relaxed);
            delayDirty.store(true, std::memory_order_release);
        }

        void setFeedback(float fb) noexcept
        {
            feedback.store(juce::jlimit(0.0f, 0.95f, fb), std::memory_order_relaxed);
        }

        void setWetLevel(float wet) noexcept
        {
            wetLevel.store(juce::jlimit(0.0f, 1.0f, wet), std::memory_order_relaxed);
            useMixMode.store(false, std::memory_order_relaxed);
        }

        void setDryLevel(float dry) noexcept
        {
            dryLevel.store(juce::jlimit(0.0f, 1.0f, dry), std::memory_order_relaxed);
            useMixMode.store(false, std::memory_order_relaxed);
        }

        void setMix(float mix) noexcept
        {
            const float m = juce::jlimit(0.0f, 1.0f, mix);
            mixLevel.store(m, std::memory_order_relaxed);
            wetLevel.store(m, std::memory_order_relaxed);
            dryLevel.store(1.0f - m * 0.5f, std::memory_order_relaxed);
            useMixMode.store(true, std::memory_order_relaxed);
        }

        void setEnabled(bool e) noexcept { enabled.store(e, std::memory_order_relaxed); }
        bool isEnabled() const noexcept { return enabled.load(std::memory_order_relaxed); }

        bool setParameterByName(const juce::String& key, float value) noexcept override
        {
            if (!std::isfinite(value))
                return false;
            if (key == "time_ms" || key == "time" || key == "delay_time")
            {
                setDelayTime(value);
                return true;
            }
            if (key == "feedback") { setFeedback(value); return true; }
            if (key == "wet")      { setWetLevel(value); return true; }
            if (key == "dry")      { setDryLevel(value); return true; }
            if (key == "mix")      { setMix(value);      return true; }
            return false;
        }

        void writeParametersToObject(juce::DynamicObject& obj) const override
        {
            const double tMs = static_cast<double>(delayTimeMs.load(std::memory_order_relaxed));
            if (obj.hasProperty("time") && !obj.hasProperty("time_ms"))
                obj.setProperty("time", tMs);
            else if (obj.hasProperty("delay_time") && !obj.hasProperty("time_ms"))
                obj.setProperty("delay_time", tMs);
            else
                obj.setProperty("time_ms", tMs);

            obj.setProperty("feedback", static_cast<double>(feedback.load(std::memory_order_relaxed)));
            if (useMixMode.load(std::memory_order_relaxed))
            {
                obj.setProperty("mix", static_cast<double>(mixLevel.load(std::memory_order_relaxed)));
            }
            else
            {
                obj.setProperty("wet", static_cast<double>(wetLevel.load(std::memory_order_relaxed)));
                obj.setProperty("dry", static_cast<double>(dryLevel.load(std::memory_order_relaxed)));
            }
        }

    private:
        void updateDelay() noexcept
        {
            if (currentSampleRate > 0.0)
            {
                const float ms = delayTimeMs.load(std::memory_order_relaxed);
                const float maxDelay = static_cast<float>(juce::jmax(1, delayLine.getMaximumDelayInSamples() - 1));
                const float delaySamples = juce::jlimit(1.0f, maxDelay,
                    static_cast<float>((static_cast<double>(ms) / 1000.0) * currentSampleRate));
                delayLine.setDelay(delaySamples);
            }
        }

        juce::dsp::DelayLine<float, juce::dsp::DelayLineInterpolationTypes::Linear> delayLine { 96000 };

        double currentSampleRate = 44100.0;
        bool prepared = false;
        std::atomic<float> delayTimeMs { 250.0f };
        std::atomic<float> feedback { 0.3f };
        std::atomic<float> wetLevel { 0.3f };
        std::atomic<float> dryLevel { 1.0f };
        std::atomic<float> mixLevel { 0.3f };
        std::atomic<bool> useMixMode { false };
        std::atomic<bool> enabled { true };
        std::atomic<bool> delayDirty { false };

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(DelayProcessor)
    };
}
