#pragma once

#include "ProcessorBase.h"

#include <atomic>
#include <cmath>

namespace Audio
{
    /**
     * MSProcessor - Mid/Side Stereo Processing with Bass-Mono Crossover
     *
     * Professional M/S encoding/decoding with stereo width control and optional
     * Butterworth bass-mono high-pass filter on the Side channel below xover_hz.
     *
     * Signal flow:
     *   Input L/R -> Encode to M/S -> Optional Side HPF (xover_hz) -> Apply Mid/Side Gain & Width -> Decode to L/R
     *
     * Parameters:
     *   - width: 0.0 (mono) to 2.0 (extra wide), default 1.0
     *   - mid_gain: -12dB to +12dB, default 0dB
     *   - side_gain: -12dB to +12dB, default 0dB
     *   - xover_hz: 0 (<40 = off) or 40..500 Hz bass-mono Side HPF, default 0
     */
    class MSProcessor : public ProcessorBase
    {
    public:
        MSProcessor();
        ~MSProcessor() override = default;

        void prepareToPlay(double sampleRate, int samplesPerBlock) override;
        void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midiMessages) override;
        void reset() override;

        const juce::String getName() const override { return "M/S Processor"; }

        /**
         * Set stereo width.
         * @param newWidth 0.0 (mono) to 2.0 (extra wide)
         */
        void setWidth(float newWidth) noexcept;
        float getWidth() const noexcept { return targetWidth.load(std::memory_order_relaxed); }

        /**
         * Set mid channel gain.
         * @param gainDb -12dB to +12dB
         */
        void setMidGain(float gainDb) noexcept;
        float getMidGain() const noexcept { return midGainDb.load(std::memory_order_relaxed); }

        /**
         * Set side channel gain.
         * @param gainDb -12dB to +12dB
         */
        void setSideGain(float gainDb) noexcept;
        float getSideGain() const noexcept { return sideGainDb.load(std::memory_order_relaxed); }

        /**
         * Set bass-mono crossover frequency on the Side channel.
         * Values < 40 Hz disable the crossover (stored as 0.0f).
         * @param hz 0 (off) or 40..500 Hz
         */
        void setXoverHz(float hz) noexcept;
        float getXoverHz() const noexcept { return xoverHz.load(std::memory_order_relaxed); }

        void setEnabled(bool e) noexcept { enabled.store(e, std::memory_order_relaxed); }
        bool isEnabled() const noexcept { return enabled.load(std::memory_order_relaxed); }

        bool setParameterByName(const juce::String& key, float value) noexcept override;
        void writeParametersToObject(juce::DynamicObject& obj) const override;

    private:
        struct SideBiquadHpf
        {
            double b0 = 1.0, b1 = 0.0, b2 = 0.0;
            double a1 = 0.0, a2 = 0.0;
            double z1 = 0.0, z2 = 0.0;

            void reset() noexcept
            {
                z1 = 0.0;
                z2 = 0.0;
            }

            void updateButterworthHpf(double sr, double cutoffHz) noexcept
            {
                const double safeSr = sr > 0.0 ? sr : 44100.0;
                const double fc = juce::jlimit(20.0, safeSr * 0.45, cutoffHz);
                const double k = std::tan(juce::MathConstants<double>::pi * fc / safeSr);
                const double k2 = k * k;
                const double sqrt2K = 1.4142135623730950488 * k;
                const double invNorm = 1.0 / (1.0 + sqrt2K + k2);

                b0 = invNorm;
                b1 = -2.0 * invNorm;
                b2 = invNorm;
                a1 = 2.0 * (k2 - 1.0) * invNorm;
                a2 = (1.0 - sqrt2K + k2) * invNorm;
            }

            inline double processSample(double x) noexcept
            {
                const double y = b0 * x + z1;
                double nextZ1 = b1 * x - a1 * y + z2;
                double nextZ2 = b2 * x - a2 * y;
                if (std::abs(nextZ1) < 1e-18) nextZ1 = 0.0;
                if (std::abs(nextZ2) < 1e-18) nextZ2 = 0.0;
                z1 = nextZ1;
                z2 = nextZ2;
                return y;
            }
        };

        // Lock-free atomic target parameter values
        std::atomic<float> targetWidth { 1.0f };
        std::atomic<float> midGainDb { 0.0f };
        std::atomic<float> sideGainDb { 0.0f };
        std::atomic<float> xoverHz { 0.0f };
        std::atomic<bool> enabled { true };

        // Audio-thread-only state
        double currentSampleRate = 44100.0;
        float cachedXoverHz = 0.0f;
        SideBiquadHpf sideHpfStage1;
        SideBiquadHpf sideHpfStage2;

        // Smoothed values for click-free parameter changes (audio-thread only)
        juce::LinearSmoothedValue<float> smoothedWidth;
        juce::LinearSmoothedValue<float> smoothedMidGain;
        juce::LinearSmoothedValue<float> smoothedSideGain;

        static constexpr double smoothingTimeSeconds = 0.02; // 20ms

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MSProcessor)
    };
}
