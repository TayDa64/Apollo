#pragma once

#include "ProcessorBase.h"
#include <juce_dsp/juce_dsp.h>

#include <atomic>
#include <cmath>

namespace Audio
{
    /**
     * 3-band EQ processor (Low shelf, 1 kHz Mid peak, High shelf).
     * Lock-free atomic parameter updates with zero audio-thread heap allocations.
     */
    class EQProcessor : public ProcessorBase
    {
    public:
        EQProcessor()
            : ProcessorBase(BusesProperties()
                .withInput("Input", juce::AudioChannelSet::stereo(), true)
                .withOutput("Output", juce::AudioChannelSet::stereo(), true))
        {
            updateFilters();
        }

        const juce::String getName() const override { return "EQ"; }

        void prepareToPlay(double sampleRate, int samplesPerBlock) override
        {
            juce::ignoreUnused(samplesPerBlock);
            currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
            lowShelf.reset();
            midPeak.reset();
            highShelf.reset();
            updateFilters();
            coeffsDirty.store(false, std::memory_order_release);
        }

        void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
        {
            if (!enabled.load(std::memory_order_relaxed))
                return;

            if (coeffsDirty.exchange(false, std::memory_order_acq_rel))
                updateFilters();

            const int numSamples = buffer.getNumSamples();
            const int numCh = juce::jmin(2, buffer.getNumChannels());
            if (numSamples <= 0 || numCh <= 0)
                return;

            for (int ch = 0; ch < numCh; ++ch)
            {
                float* data = buffer.getWritePointer(ch);
                for (int i = 0; i < numSamples; ++i)
                {
                    double x = static_cast<double>(data[i]);
                    x = lowShelf.processSample(ch, x);
                    x = midPeak.processSample(ch, x);
                    x = highShelf.processSample(ch, x);
                    data[i] = static_cast<float>(x);
                }
            }
        }

        void reset() override
        {
            lowShelf.reset();
            midPeak.reset();
            highShelf.reset();
        }

        // Parameters (lock-free, safe from UI or audio thread)
        void setLowGain(float gainDb) noexcept
        {
            lowGainDb.store(juce::jlimit(-12.0f, 12.0f, gainDb), std::memory_order_relaxed);
            coeffsDirty.store(true, std::memory_order_release);
        }

        void setMidGain(float gainDb) noexcept
        {
            midGainDb.store(juce::jlimit(-12.0f, 12.0f, gainDb), std::memory_order_relaxed);
            coeffsDirty.store(true, std::memory_order_release);
        }

        void setHighGain(float gainDb) noexcept
        {
            highGainDb.store(juce::jlimit(-12.0f, 12.0f, gainDb), std::memory_order_relaxed);
            coeffsDirty.store(true, std::memory_order_release);
        }

        void setLowFreq(float freqHz) noexcept
        {
            lowFreqHz.store(juce::jlimit(40.0f, 800.0f, freqHz), std::memory_order_relaxed);
            coeffsDirty.store(true, std::memory_order_release);
        }

        void setHighFreq(float freqHz) noexcept
        {
            highFreqHz.store(juce::jlimit(1200.0f, 16000.0f, freqHz), std::memory_order_relaxed);
            coeffsDirty.store(true, std::memory_order_release);
        }

        void setEnabled(bool e) noexcept { enabled.store(e, std::memory_order_relaxed); }
        bool isEnabled() const noexcept { return enabled.load(std::memory_order_relaxed); }

        bool setParameterByName(const juce::String& key, float value) noexcept override
        {
            if (!std::isfinite(value))
                return false;
            if (key == "low_gain")  { setLowGain(value);  return true; }
            if (key == "mid_gain")  { setMidGain(value);  return true; }
            if (key == "high_gain") { setHighGain(value); return true; }
            if (key == "low_freq")  { setLowFreq(value);  return true; }
            if (key == "high_freq") { setHighFreq(value); return true; }
            return false;
        }

        void writeParametersToObject(juce::DynamicObject& obj) const override
        {
            obj.setProperty("low_gain",  static_cast<double>(lowGainDb.load(std::memory_order_relaxed)));
            obj.setProperty("mid_gain",  static_cast<double>(midGainDb.load(std::memory_order_relaxed)));
            obj.setProperty("high_gain", static_cast<double>(highGainDb.load(std::memory_order_relaxed)));
            obj.setProperty("low_freq",  static_cast<double>(lowFreqHz.load(std::memory_order_relaxed)));
            obj.setProperty("high_freq", static_cast<double>(highFreqHz.load(std::memory_order_relaxed)));
        }

    private:
        struct StereoBiquad
        {
            double b0 = 1.0, b1 = 0.0, b2 = 0.0;
            double a1 = 0.0, a2 = 0.0;
            double z1[2] { 0.0, 0.0 };
            double z2[2] { 0.0, 0.0 };

            void reset() noexcept
            {
                z1[0] = z1[1] = 0.0;
                z2[0] = z2[1] = 0.0;
            }

            void setUnity() noexcept
            {
                b0 = 1.0; b1 = 0.0; b2 = 0.0;
                a1 = 0.0; a2 = 0.0;
            }

            void setLowShelf(double sr, double freqHz, double q, double gainLinear) noexcept
            {
                if (std::abs(gainLinear - 1.0) < 1e-6)
                {
                    setUnity();
                    return;
                }
                const double A = std::sqrt(juce::jmax(1e-6, gainLinear));
                const double omega = (2.0 * juce::MathConstants<double>::pi * freqHz) / sr;
                const double cosW = std::cos(omega);
                const double sinW = std::sin(omega);
                const double aminus1 = A - 1.0;
                const double aplus1 = A + 1.0;
                const double beta = std::sqrt(A) / q;

                const double rawB0 = A * (aplus1 - aminus1 * cosW + beta * sinW);
                const double rawB1 = 2.0 * A * (aminus1 - aplus1 * cosW);
                const double rawB2 = A * (aplus1 - aminus1 * cosW - beta * sinW);
                const double rawA0 = aplus1 + aminus1 * cosW + beta * sinW;
                const double rawA1 = -2.0 * (aminus1 + aplus1 * cosW);
                const double rawA2 = aplus1 + aminus1 * cosW - beta * sinW;
                const double invA0 = 1.0 / rawA0;

                b0 = rawB0 * invA0;
                b1 = rawB1 * invA0;
                b2 = rawB2 * invA0;
                a1 = rawA1 * invA0;
                a2 = rawA2 * invA0;
            }

            void setPeak(double sr, double freqHz, double q, double gainLinear) noexcept
            {
                if (std::abs(gainLinear - 1.0) < 1e-6)
                {
                    setUnity();
                    return;
                }
                const double A = std::sqrt(juce::jmax(1e-6, gainLinear));
                const double omega = (2.0 * juce::MathConstants<double>::pi * freqHz) / sr;
                const double cosW = std::cos(omega);
                const double sinW = std::sin(omega);
                const double alpha = sinW / (2.0 * q);

                const double rawB0 = 1.0 + alpha * A;
                const double rawB1 = -2.0 * cosW;
                const double rawB2 = 1.0 - alpha * A;
                const double rawA0 = 1.0 + alpha / A;
                const double rawA1 = -2.0 * cosW;
                const double rawA2 = 1.0 - alpha / A;
                const double invA0 = 1.0 / rawA0;

                b0 = rawB0 * invA0;
                b1 = rawB1 * invA0;
                b2 = rawB2 * invA0;
                a1 = rawA1 * invA0;
                a2 = rawA2 * invA0;
            }

            void setHighShelf(double sr, double freqHz, double q, double gainLinear) noexcept
            {
                if (std::abs(gainLinear - 1.0) < 1e-6)
                {
                    setUnity();
                    return;
                }
                const double A = std::sqrt(juce::jmax(1e-6, gainLinear));
                const double omega = (2.0 * juce::MathConstants<double>::pi * freqHz) / sr;
                const double cosW = std::cos(omega);
                const double sinW = std::sin(omega);
                const double aminus1 = A - 1.0;
                const double aplus1 = A + 1.0;
                const double beta = std::sqrt(A) / q;

                const double rawB0 = A * (aplus1 + aminus1 * cosW + beta * sinW);
                const double rawB1 = -2.0 * A * (aminus1 + aplus1 * cosW);
                const double rawB2 = A * (aplus1 + aminus1 * cosW - beta * sinW);
                const double rawA0 = aplus1 - aminus1 * cosW + beta * sinW;
                const double rawA1 = 2.0 * (aminus1 - aplus1 * cosW);
                const double rawA2 = aplus1 - aminus1 * cosW - beta * sinW;
                const double invA0 = 1.0 / rawA0;

                b0 = rawB0 * invA0;
                b1 = rawB1 * invA0;
                b2 = rawB2 * invA0;
                a1 = rawA1 * invA0;
                a2 = rawA2 * invA0;
            }

            inline double processSample(int ch, double x) noexcept
            {
                const double y = b0 * x + z1[ch];
                double nextZ1 = b1 * x - a1 * y + z2[ch];
                double nextZ2 = b2 * x - a2 * y;
                if (std::abs(nextZ1) < 1e-18) nextZ1 = 0.0;
                if (std::abs(nextZ2) < 1e-18) nextZ2 = 0.0;
                z1[ch] = nextZ1;
                z2[ch] = nextZ2;
                return y;
            }
        };

        void updateFilters() noexcept
        {
            if (currentSampleRate <= 0.0)
                return;

            const double nyquistGuard = currentSampleRate * 0.45;
            const double safeLowFreq = juce::jlimit(30.0, nyquistGuard,
                static_cast<double>(lowFreqHz.load(std::memory_order_relaxed)));
            const double safeHighFreq = juce::jlimit(200.0, nyquistGuard,
                static_cast<double>(highFreqHz.load(std::memory_order_relaxed)));
            const double safeMidFreq = juce::jlimit(100.0, nyquistGuard, 1000.0);

            lowShelf.setLowShelf(currentSampleRate, safeLowFreq, 0.7071067811865475,
                juce::Decibels::decibelsToGain(static_cast<double>(lowGainDb.load(std::memory_order_relaxed))));
            midPeak.setPeak(currentSampleRate, safeMidFreq, 1.0,
                juce::Decibels::decibelsToGain(static_cast<double>(midGainDb.load(std::memory_order_relaxed))));
            highShelf.setHighShelf(currentSampleRate, safeHighFreq, 0.7071067811865475,
                juce::Decibels::decibelsToGain(static_cast<double>(highGainDb.load(std::memory_order_relaxed))));
        }

        StereoBiquad lowShelf;
        StereoBiquad midPeak;
        StereoBiquad highShelf;

        double currentSampleRate = 44100.0;
        std::atomic<float> lowFreqHz { 200.0f };
        std::atomic<float> highFreqHz { 5000.0f };
        std::atomic<float> lowGainDb { 0.0f };
        std::atomic<float> midGainDb { 0.0f };
        std::atomic<float> highGainDb { 0.0f };
        std::atomic<bool> enabled { true };
        std::atomic<bool> coeffsDirty { false };

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(EQProcessor)
    };
}
