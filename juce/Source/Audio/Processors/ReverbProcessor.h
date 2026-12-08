#pragma once

#include "ProcessorBase.h"
#include <juce_dsp/juce_dsp.h>

#include <atomic>
#include <cmath>

namespace Audio
{
    /**
     * Stereo reverb processor using JUCE's built-in reverb.
     * Lock-free atomic parameter updates preserve live tails without resetting DSP state.
     */
    class ReverbProcessor : public ProcessorBase
    {
    public:
        ReverbProcessor()
            : ProcessorBase(BusesProperties()
                .withInput("Input", juce::AudioChannelSet::stereo(), true)
                .withOutput("Output", juce::AudioChannelSet::stereo(), true))
        {
            updateReverb();
        }

        const juce::String getName() const override { return "Reverb"; }

        void prepareToPlay(double sampleRate, int samplesPerBlock) override
        {
            juce::dsp::ProcessSpec spec;
            spec.sampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
            spec.maximumBlockSize = static_cast<juce::uint32>(juce::jmax(1, samplesPerBlock));
            spec.numChannels = 2;

            reverb.prepare(spec);
            updateReverb();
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
                updateReverb();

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
            reverb.process(context);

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
                reverb.reset();
        }

        void reset() override
        {
            if (prepared)
                reverb.reset();
        }

        // Parameters (lock-free, safe from UI or audio thread)
        void setRoomSize(float size) noexcept
        {
            roomSize.store(juce::jlimit(0.0f, 1.0f, size), std::memory_order_relaxed);
            hasExplicitRoomSize.store(true, std::memory_order_relaxed);
            dirty.store(true, std::memory_order_release);
        }

        void setDecaySeconds(float decaySeconds) noexcept
        {
            decaySec.store(juce::jlimit(0.2f, 10.0f, decaySeconds), std::memory_order_relaxed);
            hasExplicitDecay.store(true, std::memory_order_relaxed);
            dirty.store(true, std::memory_order_release);
        }

        void setDamping(float d) noexcept
        {
            damping.store(juce::jlimit(0.0f, 1.0f, d), std::memory_order_relaxed);
            dirty.store(true, std::memory_order_release);
        }

        void setWetLevel(float wet) noexcept
        {
            wetLevel.store(juce::jlimit(0.0f, 1.0f, wet), std::memory_order_relaxed);
            useMixMode.store(false, std::memory_order_relaxed);
            dirty.store(true, std::memory_order_release);
        }

        void setDryLevel(float dry) noexcept
        {
            dryLevel.store(juce::jlimit(0.0f, 1.0f, dry), std::memory_order_relaxed);
            useMixMode.store(false, std::memory_order_relaxed);
            dirty.store(true, std::memory_order_release);
        }

        void setMix(float mix) noexcept
        {
            const float m = juce::jlimit(0.0f, 1.0f, mix);
            mixLevel.store(m, std::memory_order_relaxed);
            wetLevel.store(m, std::memory_order_relaxed);
            dryLevel.store(1.0f - m * 0.5f, std::memory_order_relaxed);
            useMixMode.store(true, std::memory_order_relaxed);
            dirty.store(true, std::memory_order_release);
        }

        void setWidth(float w) noexcept
        {
            width.store(juce::jlimit(0.0f, 1.0f, w), std::memory_order_relaxed);
            dirty.store(true, std::memory_order_release);
        }

        void setEnabled(bool e) noexcept { enabled.store(e, std::memory_order_relaxed); }
        bool isEnabled() const noexcept { return enabled.load(std::memory_order_relaxed); }

        bool setParameterByName(const juce::String& key, float value) noexcept override
        {
            if (!std::isfinite(value))
                return false;
            if (key == "room_size") { setRoomSize(value);     return true; }
            if (key == "decay")     { setDecaySeconds(value); return true; }
            if (key == "damping")   { setDamping(value);      return true; }
            if (key == "wet")       { setWetLevel(value);     return true; }
            if (key == "dry")       { setDryLevel(value);     return true; }
            if (key == "mix")       { setMix(value);          return true; }
            if (key == "width")     { setWidth(value);        return true; }
            return false;
        }

        void writeParametersToObject(juce::DynamicObject& obj) const override
        {
            if (hasExplicitRoomSize.load(std::memory_order_relaxed) || obj.hasProperty("room_size"))
                obj.setProperty("room_size", static_cast<double>(roomSize.load(std::memory_order_relaxed)));
            if (hasExplicitDecay.load(std::memory_order_relaxed) || obj.hasProperty("decay"))
                obj.setProperty("decay", static_cast<double>(decaySec.load(std::memory_order_relaxed)));
            obj.setProperty("damping", static_cast<double>(damping.load(std::memory_order_relaxed)));
            if (useMixMode.load(std::memory_order_relaxed))
            {
                obj.setProperty("mix", static_cast<double>(mixLevel.load(std::memory_order_relaxed)));
            }
            else
            {
                obj.setProperty("wet", static_cast<double>(wetLevel.load(std::memory_order_relaxed)));
                obj.setProperty("dry", static_cast<double>(dryLevel.load(std::memory_order_relaxed)));
            }
            obj.setProperty("width", static_cast<double>(width.load(std::memory_order_relaxed)));
        }

    private:
        void updateReverb() noexcept
        {
            float effectiveRoomSize = roomSize.load(std::memory_order_relaxed);
            if (hasExplicitDecay.load(std::memory_order_relaxed))
            {
                const float decayNorm = juce::jlimit(0.05f, 0.98f,
                    (decaySec.load(std::memory_order_relaxed) - 0.1f) / 6.0f);
                effectiveRoomSize = hasExplicitRoomSize.load(std::memory_order_relaxed)
                    ? juce::jlimit(0.05f, 0.98f, 0.5f * effectiveRoomSize + 0.5f * decayNorm)
                    : decayNorm;
            }

            juce::Reverb::Parameters params;
            params.roomSize = effectiveRoomSize;
            params.damping = damping.load(std::memory_order_relaxed);
            params.wetLevel = wetLevel.load(std::memory_order_relaxed);
            params.dryLevel = dryLevel.load(std::memory_order_relaxed);
            params.width = width.load(std::memory_order_relaxed);
            params.freezeMode = 0.0f;
            reverb.setParameters(params);
        }

        juce::dsp::Reverb reverb;
        bool prepared = false;

        std::atomic<float> roomSize { 0.5f };
        std::atomic<float> decaySec { 2.2f };
        std::atomic<bool> hasExplicitRoomSize { false };
        std::atomic<bool> hasExplicitDecay { false };
        std::atomic<float> damping { 0.5f };
        std::atomic<float> wetLevel { 0.3f };
        std::atomic<float> dryLevel { 0.7f };
        std::atomic<float> mixLevel { 0.28f };
        std::atomic<bool> useMixMode { false };
        std::atomic<float> width { 1.0f };
        std::atomic<bool> enabled { true };
        std::atomic<bool> dirty { false };

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ReverbProcessor)
    };
}
