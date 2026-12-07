#include "MSProcessor.h"

namespace Audio
{
    MSProcessor::MSProcessor()
        : ProcessorBase(BusesProperties().withInput("Input", juce::AudioChannelSet::stereo(), true)
                                         .withOutput("Output", juce::AudioChannelSet::stereo(), true))
    {
        smoothedWidth.reset(44100.0, smoothingTimeSeconds);
        smoothedWidth.setCurrentAndTargetValue(1.0f);

        smoothedMidGain.reset(44100.0, smoothingTimeSeconds);
        smoothedMidGain.setCurrentAndTargetValue(1.0f);

        smoothedSideGain.reset(44100.0, smoothingTimeSeconds);
        smoothedSideGain.setCurrentAndTargetValue(1.0f);
    }

    void MSProcessor::prepareToPlay(double sampleRate, int samplesPerBlock)
    {
        juce::ignoreUnused(samplesPerBlock);
        currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
        smoothedWidth.reset(currentSampleRate, smoothingTimeSeconds);
        smoothedMidGain.reset(currentSampleRate, smoothingTimeSeconds);
        smoothedSideGain.reset(currentSampleRate, smoothingTimeSeconds);
        cachedXoverHz = 0.0f;
        reset();
    }

    void MSProcessor::processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages)
    {
        juce::ignoreUnused(midiMessages);

        if (!enabled.load(std::memory_order_relaxed))
            return;

        if (buffer.getNumChannels() < 2)
            return;

        const int numSamples = buffer.getNumSamples();
        if (numSamples <= 0)
            return;

        const float desiredWidth = targetWidth.load(std::memory_order_relaxed);
        const float desiredMidLinear = juce::Decibels::decibelsToGain(midGainDb.load(std::memory_order_relaxed));
        const float desiredSideLinear = juce::Decibels::decibelsToGain(sideGainDb.load(std::memory_order_relaxed));
        const float curXover = xoverHz.load(std::memory_order_relaxed);

        smoothedWidth.setTargetValue(desiredWidth);
        smoothedMidGain.setTargetValue(desiredMidLinear);
        smoothedSideGain.setTargetValue(desiredSideLinear);

        const bool useBassMono = (curXover >= 40.0f);
        if (useBassMono && std::abs(curXover - cachedXoverHz) > 0.25f)
        {
            if (cachedXoverHz < 40.0f)
            {
                sideHpfStage1.reset();
                sideHpfStage2.reset();
            }
            sideHpfStage1.updateButterworthHpf(currentSampleRate, static_cast<double>(curXover));
            sideHpfStage2.updateButterworthHpf(currentSampleRate, static_cast<double>(curXover));
            cachedXoverHz = curXover;
        }
        else if (!useBassMono && cachedXoverHz >= 40.0f)
        {
            sideHpfStage1.reset();
            sideHpfStage2.reset();
            cachedXoverHz = 0.0f;
        }

        auto* leftChannel = buffer.getWritePointer(0);
        auto* rightChannel = buffer.getWritePointer(1);

        for (int i = 0; i < numSamples; ++i)
        {
            const float width = smoothedWidth.getNextValue();
            const float midGain = smoothedMidGain.getNextValue();
            const float sideGain = smoothedSideGain.getNextValue();

            const float left = leftChannel[i];
            const float right = rightChannel[i];

            const float mid = (left + right) * 0.5f;
            float side = (left - right) * 0.5f;

            if (useBassMono)
            {
                double s = static_cast<double>(side);
                s = sideHpfStage1.processSample(s);
                s = sideHpfStage2.processSample(s);
                side = static_cast<float>(s);
            }

            const float midProcessed = mid * midGain;
            const float sideProcessed = side * sideGain * width;

            leftChannel[i] = midProcessed + sideProcessed;
            rightChannel[i] = midProcessed - sideProcessed;
        }
    }

    void MSProcessor::reset()
    {
        smoothedWidth.setCurrentAndTargetValue(targetWidth.load(std::memory_order_relaxed));
        smoothedMidGain.setCurrentAndTargetValue(
            juce::Decibels::decibelsToGain(midGainDb.load(std::memory_order_relaxed)));
        smoothedSideGain.setCurrentAndTargetValue(
            juce::Decibels::decibelsToGain(sideGainDb.load(std::memory_order_relaxed)));

        sideHpfStage1.reset();
        sideHpfStage2.reset();
        const float curXover = xoverHz.load(std::memory_order_relaxed);
        if (curXover >= 40.0f)
        {
            sideHpfStage1.updateButterworthHpf(currentSampleRate, static_cast<double>(curXover));
            sideHpfStage2.updateButterworthHpf(currentSampleRate, static_cast<double>(curXover));
            cachedXoverHz = curXover;
        }
        else
        {
            cachedXoverHz = 0.0f;
        }
    }

    void MSProcessor::setWidth(float newWidth) noexcept
    {
        targetWidth.store(juce::jlimit(0.0f, 2.0f, newWidth), std::memory_order_relaxed);
    }

    void MSProcessor::setMidGain(float gainDb) noexcept
    {
        midGainDb.store(juce::jlimit(-12.0f, 12.0f, gainDb), std::memory_order_relaxed);
    }

    void MSProcessor::setSideGain(float gainDb) noexcept
    {
        sideGainDb.store(juce::jlimit(-12.0f, 12.0f, gainDb), std::memory_order_relaxed);
    }

    void MSProcessor::setXoverHz(float hz) noexcept
    {
        if (!std::isfinite(hz) || hz < 40.0f)
            xoverHz.store(0.0f, std::memory_order_relaxed);
        else
            xoverHz.store(juce::jlimit(40.0f, 500.0f, hz), std::memory_order_relaxed);
    }

    bool MSProcessor::setParameterByName(const juce::String& key, float value) noexcept
    {
        if (!std::isfinite(value))
            return false;
        if (key == "width")                               { setWidth(value);    return true; }
        if (key == "mid_gain" || key == "mid_gain_db")    { setMidGain(value);  return true; }
        if (key == "side_gain" || key == "side_gain_db")  { setSideGain(value); return true; }
        if (key == "xover_hz" || key == "bass_mono_hz")   { setXoverHz(value);  return true; }
        return false;
    }

    void MSProcessor::writeParametersToObject(juce::DynamicObject& obj) const
    {
        obj.setProperty("width",     static_cast<double>(targetWidth.load(std::memory_order_relaxed)));
        obj.setProperty("mid_gain",  static_cast<double>(midGainDb.load(std::memory_order_relaxed)));
        obj.setProperty("side_gain", static_cast<double>(sideGainDb.load(std::memory_order_relaxed)));
        obj.setProperty("xover_hz",  static_cast<double>(xoverHz.load(std::memory_order_relaxed)));
    }
}
