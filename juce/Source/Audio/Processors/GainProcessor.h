#pragma once

#include "ProcessorBase.h"
#include <juce_dsp/juce_dsp.h>

#include <atomic>
#include <cmath>

namespace Audio
{
    class GainProcessor : public ProcessorBase
    {
    public:
        GainProcessor();
        ~GainProcessor() override = default;

        void prepareToPlay(double sampleRate, int samplesPerBlock) override;
        void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages) override;
        void reset() override;

        const juce::String getName() const override { return "Gain"; }

        // Lock-free parameter handling
        void setGainLinear(float newGain) noexcept;
        void setGainDecibels(float newGainDb) noexcept;
        float getGainLinear() const noexcept;

        bool setParameterByName(const juce::String& key, float value) noexcept override;
        void writeParametersToObject(juce::DynamicObject& obj) const override;

    private:
        juce::dsp::Gain<float> gain;
        juce::dsp::ProcessSpec spec {};
        std::atomic<float> gainLinear { 1.0f };
        std::atomic<bool> dirty { false };
        bool prepared = false;

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(GainProcessor)
    };
}
