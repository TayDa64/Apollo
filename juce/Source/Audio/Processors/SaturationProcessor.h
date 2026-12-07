#pragma once

#include "ProcessorBase.h"
#include <juce_dsp/juce_dsp.h>

#include <atomic>
#include <cmath>

namespace Audio
{
    /**
     * Saturation/Tape emulation processor using waveshaping.
     * Lock-free atomic parameter updates with zero audio-thread heap allocations.
     */
    class SaturationProcessor : public ProcessorBase
    {
    public:
        SaturationProcessor()
            : ProcessorBase(BusesProperties()
                .withInput("Input", juce::AudioChannelSet::stereo(), true)
                .withOutput("Output", juce::AudioChannelSet::stereo(), true))
        {
            waveshaper.functionToUse = [](float x)
            {
                return std::tanh(x);
            };
        }

        const juce::String getName() const override { return "Saturation"; }

        void prepareToPlay(double sampleRate, int samplesPerBlock) override
        {
            juce::dsp::ProcessSpec spec;
            spec.sampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
            spec.maximumBlockSize = static_cast<juce::uint32>(juce::jmax(1, samplesPerBlock));
            spec.numChannels = 2;

            waveshaper.prepare(spec);
        }

        void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
        {
            if (!enabled.load(std::memory_order_relaxed))
                return;

            const float curDrive = drive.load(std::memory_order_relaxed);
            if (curDrive <= 0.01f)
                return;

            const float curMix = mix.load(std::memory_order_relaxed);
            const auto curType = static_cast<SaturationType>(type.load(std::memory_order_relaxed));
            const float driveScale = 1.0f + curDrive * 10.0f;
            const float invComp = 1.0f / (1.0f + curDrive * 3.0f);
            const float dryMix = 1.0f - curMix;

            for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
            {
                auto* channelData = buffer.getWritePointer(channel);
                for (int sample = 0; sample < buffer.getNumSamples(); ++sample)
                {
                    const float input = channelData[sample];
                    const float driven = input * driveScale;

                    float saturated = 0.0f;
                    switch (curType)
                    {
                        case SaturationType::Tape:
                            saturated = tapeStyle(driven);
                            break;
                        case SaturationType::Tube:
                            saturated = tubeStyle(driven);
                            break;
                        case SaturationType::Hard:
                            saturated = hardClip(driven);
                            break;
                        default:
                            saturated = softClip(driven);
                            break;
                    }

                    const float compensated = saturated * invComp;
                    channelData[sample] = (input * dryMix) + (compensated * curMix);
                }
            }
        }

        enum class SaturationType
        {
            Soft,   // Tanh soft clipping
            Tape,   // Tape-style saturation
            Tube,   // Tube-style asymmetric
            Hard    // Hard clipping
        };

        // Parameters (lock-free, safe from UI or audio thread)
        void setDrive(float d) noexcept
        {
            drive.store(juce::jlimit(0.0f, 1.0f, d), std::memory_order_relaxed);
        }

        void setMix(float m) noexcept
        {
            mix.store(juce::jlimit(0.0f, 1.0f, m), std::memory_order_relaxed);
        }

        void setType(SaturationType t) noexcept
        {
            type.store(static_cast<int>(t), std::memory_order_relaxed);
        }

        void setEnabled(bool e) noexcept { enabled.store(e, std::memory_order_relaxed); }
        bool isEnabled() const noexcept { return enabled.load(std::memory_order_relaxed); }

        bool setParameterByName(const juce::String& key, float value) noexcept override
        {
            if (!std::isfinite(value))
                return false;
            if (key == "drive")
            {
                if (value > 1.0f)
                {
                    driveAsPercent.store(true, std::memory_order_relaxed);
                    setDrive(value / 100.0f);
                }
                else
                {
                    driveAsPercent.store(false, std::memory_order_relaxed);
                    setDrive(value);
                }
                return true;
            }
            if (key == "mix")
            {
                setMix(value);
                return true;
            }
            if (key == "type")
            {
                const int idx = juce::jlimit(0, 3, static_cast<int>(std::lround(value)));
                setType(static_cast<SaturationType>(idx));
                return true;
            }
            return false;
        }

        void writeParametersToObject(juce::DynamicObject& obj) const override
        {
            const float d = drive.load(std::memory_order_relaxed);
            const bool pct = driveAsPercent.load(std::memory_order_relaxed);
            obj.setProperty("drive", static_cast<double>(pct ? (d * 100.0f) : d));
            obj.setProperty("mix",   static_cast<double>(mix.load(std::memory_order_relaxed)));
        }

    private:
        static float softClip(float x) noexcept
        {
            return std::tanh(x);
        }

        static float tapeStyle(float x) noexcept
        {
            if (x > 0.0f)
                return 1.0f - std::exp(-x);
            else
                return -1.0f + std::exp(x);
        }

        static float tubeStyle(float x) noexcept
        {
            if (x >= 0.0f)
                return std::tanh(x * 1.2f);
            else
                return std::tanh(x * 0.8f);
        }

        static float hardClip(float x) noexcept
        {
            return juce::jlimit(-1.0f, 1.0f, x);
        }

        juce::dsp::WaveShaper<float> waveshaper;

        std::atomic<float> drive { 0.3f };
        std::atomic<float> mix { 0.5f };
        std::atomic<int> type { static_cast<int>(SaturationType::Tape) };
        std::atomic<bool> enabled { true };
        std::atomic<bool> driveAsPercent { false };

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SaturationProcessor)
    };
}
