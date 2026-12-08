#include "PanProcessor.h"

namespace Audio
{
    PanProcessor::PanProcessor()
        : ProcessorBase(BusesProperties().withInput("Input", juce::AudioChannelSet::stereo(), true)
                                         .withOutput("Output", juce::AudioChannelSet::stereo(), true))
    {
        smoothedPan.reset(44100.0, 0.05); // Default, updated in prepareToPlay
        smoothedPan.setCurrentAndTargetValue(0.0f);
    }

    void PanProcessor::prepareToPlay(double sampleRate, int samplesPerBlock)
    {
        juce::ignoreUnused(samplesPerBlock);
        smoothedPan.reset(sampleRate > 0.0 ? sampleRate : 44100.0, 0.05); // 50ms smoothing
        smoothedPan.setCurrentAndTargetValue(targetPan.load(std::memory_order_relaxed));
        dirty.store(false, std::memory_order_release);
        prepared = true;
    }

    void PanProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages)
    {
        juce::ignoreUnused(midiMessages);

        // Ensure stereo and prepared
        if (!prepared || buffer.getNumChannels() < 2 || buffer.getNumSamples() <= 0)
            return;

        if (dirty.exchange(false, std::memory_order_acq_rel))
            smoothedPan.setTargetValue(targetPan.load(std::memory_order_relaxed));

        const int numSamples = buffer.getNumSamples();
        auto* left = buffer.getWritePointer(0);
        auto* right = buffer.getWritePointer(1);

        for (int i = 0; i < numSamples; ++i)
        {
            const float pan = smoothedPan.getNextValue();

            // Constant power panning: pan in [-1, 1] -> normalized [0, 1]
            const float normPan = (pan + 1.0f) * 0.5f;

            const float gainL = std::cos(normPan * juce::MathConstants<float>::halfPi);
            const float gainR = std::sin(normPan * juce::MathConstants<float>::halfPi);

            left[i] *= gainL;
            right[i] *= gainR;
        }
    }

    void PanProcessor::reset()
    {
        smoothedPan.setCurrentAndTargetValue(targetPan.load(std::memory_order_relaxed));
        dirty.store(false, std::memory_order_release);
    }

    void PanProcessor::setPan(float newPan) noexcept
    {
        const float clamped = std::isfinite(newPan) ? juce::jlimit(-1.0f, 1.0f, newPan) : 0.0f;
        targetPan.store(clamped, std::memory_order_relaxed);
        dirty.store(true, std::memory_order_release);
    }

    bool PanProcessor::setParameterByName(const juce::String& key, float value) noexcept
    {
        if (!std::isfinite(value))
            return false;
        if (key == "pan")
        {
            setPan(value);
            return true;
        }
        return false;
    }

    void PanProcessor::writeParametersToObject(juce::DynamicObject& obj) const
    {
        obj.setProperty("pan", static_cast<double>(targetPan.load(std::memory_order_relaxed)));
    }
}
