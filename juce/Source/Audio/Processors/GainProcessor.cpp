#include "GainProcessor.h"

namespace Audio
{
    GainProcessor::GainProcessor()
        : ProcessorBase(BusesProperties().withInput("Input", juce::AudioChannelSet::stereo(), true)
                                         .withOutput("Output", juce::AudioChannelSet::stereo(), true))
    {
        gain.setGainLinear(1.0f);
    }

    void GainProcessor::prepareToPlay(double sampleRate, int samplesPerBlock)
    {
        spec.sampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
        spec.maximumBlockSize = static_cast<juce::uint32>(juce::jmax(1, samplesPerBlock));
        spec.numChannels = static_cast<juce::uint32>(juce::jmax(1, getTotalNumOutputChannels()));

        gain.prepare(spec);
        gain.setRampDurationSeconds(0.05); // Smooth parameter changes
        gain.setGainLinear(gainLinear.load(std::memory_order_relaxed));
        dirty.store(false, std::memory_order_release);
        prepared = true;
    }

    void GainProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages)
    {
        juce::ignoreUnused(midiMessages);

        if (!prepared || buffer.getNumSamples() <= 0 || buffer.getNumChannels() <= 0)
            return;

        if (dirty.exchange(false, std::memory_order_acq_rel))
            gain.setGainLinear(gainLinear.load(std::memory_order_relaxed));

        juce::dsp::AudioBlock<float> block(buffer);
        juce::dsp::ProcessContextReplacing<float> context(block);
        gain.process(context);
    }

    void GainProcessor::reset()
    {
        gain.setGainLinear(gainLinear.load(std::memory_order_relaxed));
        dirty.store(false, std::memory_order_release);
        if (prepared)
            gain.reset();
    }

    void GainProcessor::setGainLinear(float newGain) noexcept
    {
        const float clamped = std::isfinite(newGain) ? juce::jlimit(0.0f, 16.0f, newGain) : 1.0f;
        gainLinear.store(clamped, std::memory_order_relaxed);
        dirty.store(true, std::memory_order_release);
    }

    void GainProcessor::setGainDecibels(float newGainDb) noexcept
    {
        const float clampedDb = std::isfinite(newGainDb) ? juce::jlimit(-100.0f, 24.0f, newGainDb) : 0.0f;
        const float lin = juce::Decibels::decibelsToGain(clampedDb, -100.0f);
        gainLinear.store(lin, std::memory_order_relaxed);
        dirty.store(true, std::memory_order_release);
    }

    float GainProcessor::getGainLinear() const noexcept
    {
        return gainLinear.load(std::memory_order_relaxed);
    }

    bool GainProcessor::setParameterByName(const juce::String& key, float value) noexcept
    {
        if (!std::isfinite(value))
            return false;
        if (key == "gain_linear")
        {
            setGainLinear(juce::jlimit(0.0f, 4.0f, value));
            return true;
        }
        if (key == "gain_db" || key == "gain")
        {
            setGainDecibels(juce::jlimit(-60.0f, 24.0f, value));
            return true;
        }
        return false;
    }

    void GainProcessor::writeParametersToObject(juce::DynamicObject& obj) const
    {
        const float lin = gainLinear.load(std::memory_order_relaxed);
        const double db = static_cast<double>(juce::Decibels::gainToDecibels(lin, -60.0f));
        if (obj.hasProperty("gain_linear"))
            obj.setProperty("gain_linear", static_cast<double>(lin));
        else if (obj.hasProperty("gain_db"))
            obj.setProperty("gain_db", db);
        else
            obj.setProperty("gain", db);
    }
}
