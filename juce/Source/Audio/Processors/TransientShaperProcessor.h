#pragma once

#include "ProcessorBase.h"

#include <atomic>
#include <cmath>

namespace Audio
{
    /**
     * Studio Transient Shaper with level-independent log-ratio 3-envelope
     * differential detector, sidechain HPF, 1.5 ms gain de-click smoother,
     * and optional external sidechain key hook (processBlockWithKey).
     *
     * Strictly zero audio-thread heap allocations and lock-free atomic controls.
     */
    class TransientShaperProcessor : public ProcessorBase
    {
    public:
        TransientShaperProcessor()
            : ProcessorBase(BusesProperties()
                .withInput("Input", juce::AudioChannelSet::stereo(), true)
                .withOutput("Output", juce::AudioChannelSet::stereo(), true))
        {
            updateTimeConstants();
        }

        const juce::String getName() const override { return "Transient Shaper"; }

        void prepareToPlay(double sampleRate, int samplesPerBlock) override
        {
            juce::ignoreUnused(samplesPerBlock);
            currentSampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
            updateTimeConstants();
            reset();
        }

        void reset() override
        {
            envPeak = 0.0f;
            envFast = 0.0f;
            envMed = 0.0f;
            envSlow = 0.0f;
            envRaw = 0.0f;
            smoothedGainDb = 0.0f;
            scHpfStage1.reset();
            scHpfStage2.reset();
            lastGainModDb.store(0.0f, std::memory_order_relaxed);
        }

        void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
        {
            processBlockWithKey(buffer, nullptr);
        }

        /** Zero-alloc processing with optional external sidechain key buffer.
            When keyBuf is nullptr, self-keys from buffer. */
        void processBlockWithKey(juce::AudioBuffer<float>& buffer,
                                 const juce::AudioBuffer<float>* keyBuf) noexcept
        {
            if (!enabled.load(std::memory_order_relaxed))
            {
                lastGainModDb.store(0.0f, std::memory_order_relaxed);
                return;
            }

            const int numSamples = buffer.getNumSamples();
            const int numCh = juce::jmin(2, buffer.getNumChannels());
            if (numSamples <= 0 || numCh <= 0)
                return;

            const float atkDb = attackDb.load(std::memory_order_relaxed);
            const float susDb = sustainDb.load(std::memory_order_relaxed);
            const float hpfHz = scHpfHz.load(std::memory_order_relaxed);
            const float sensMs = sensitivityMs.load(std::memory_order_relaxed);
            const float mixVal = mix.load(std::memory_order_relaxed);
            const float outDb = outputDb.load(std::memory_order_relaxed);

            if (std::abs(hpfHz - cachedHpfHz) > 0.25f)
            {
                cachedHpfHz = hpfHz;
                scHpfStage1.updateButterworthHpf(currentSampleRate, static_cast<double>(hpfHz));
                scHpfStage2.updateButterworthHpf(currentSampleRate, static_cast<double>(hpfHz));
            }
            if (std::abs(sensMs - cachedSensMs) > 0.05f)
            {
                cachedSensMs = sensMs;
                alphaMedAtk = timeConstantAlpha(static_cast<double>(sensMs) * 0.001, currentSampleRate);
            }

            const bool useScHpf = (hpfHz > 20.5f);
            const float outGain = juce::Decibels::decibelsToGain(outDb);
            const float dryMix = 1.0f - mixVal;

            const juce::AudioBuffer<float>& keySource = (keyBuf != nullptr
                                                         && keyBuf->getNumSamples() >= numSamples
                                                         && keyBuf->getNumChannels() > 0)
                ? *keyBuf
                : buffer;
            const int keyCh = juce::jmin(2, keySource.getNumChannels());
            const float* keyL = keySource.getReadPointer(0);
            const float* keyR = (keyCh >= 2) ? keySource.getReadPointer(1) : keyL;

            float* outL = buffer.getWritePointer(0);
            float* outR = (numCh >= 2) ? buffer.getWritePointer(1) : nullptr;

            float maxAbsModDb = 0.0f;
            float signedMaxModDb = 0.0f;

            for (int i = 0; i < numSamples; ++i)
            {
                const float rawL = keyL[i];
                const float rawR = keyR[i];
                const float dRaw = juce::jmax(std::abs(rawL), std::abs(rawR));

                float dSc = dRaw;
                if (useScHpf)
                {
                    const double hL = scHpfStage2.processSample(0, scHpfStage1.processSample(0, static_cast<double>(rawL)));
                    const double hR = scHpfStage2.processSample(1, scHpfStage1.processSample(1, static_cast<double>(rawR)));
                    dSc = juce::jmax(std::abs(static_cast<float>(hL)), std::abs(static_cast<float>(hR)));
                }

                // Unfiltered broadband reference envelope matched to envPeak time constants
                // so sidechain-to-broadband rejection works cleanly on sub-HPF bursts
                const float coeffRaw = (dRaw > envRaw) ? alphaPeakAtk : alphaPeakRel;
                envRaw += coeffRaw * (dRaw - envRaw);
                if (envRaw < kDenormalFloor) envRaw = 0.0f;

                // Pre-envelope peak detector flattens AC waveform ripple so steady-state tones
                // yield envFast == envMed == envSlow (~0 dB bias) while preserving sharp onsets.
                const float cPeak = (dSc > envPeak) ? alphaPeakAtk : alphaPeakRel;
                envPeak += cPeak * (dSc - envPeak);
                if (envPeak < kDenormalFloor) envPeak = 0.0f;

                // 1) envFast: 0.5 ms attack / 25 ms release
                const float cFast = (envPeak > envFast) ? alphaFastAtk : alphaFastRel;
                envFast += cFast * (envPeak - envFast);
                if (envFast < kDenormalFloor) envFast = 0.0f;

                // 2) envMed: sensitivity_ms attack / 25 ms release
                const float cMed = (envPeak > envMed) ? alphaMedAtk : alphaMedRel;
                envMed += cMed * (envPeak - envMed);
                if (envMed < kDenormalFloor) envMed = 0.0f;

                // 3) envSlow: 1.0 ms attack / 250 ms release (peak-hold reference for sustain tail)
                const float cSlow = (envPeak > envSlow) ? alphaSlowAtk : alphaSlowRel;
                envSlow += cSlow * (envPeak - envSlow);
                if (envSlow < kDenormalFloor) envSlow = 0.0f;

                // Level-independent log-ratio differential gates
                const float eps = useScHpf
                    ? juce::jmax(1e-5f, 0.15f * envRaw)
                    : 1e-5f;

                const float ratioAtkDb = 20.0f * std::log10((envFast + eps) / (envMed + eps));
                const float gateAtk = juce::jlimit(0.0f, 1.0f, ratioAtkDb / 12.0f);

                const float ratioSusDb = 20.0f * std::log10((envSlow + eps) / (envFast + eps));
                const float gateSusRaw = juce::jlimit(0.0f, 1.0f, ratioSusDb / 12.0f);
                const float gateSus = gateSusRaw * (1.0f - gateAtk);

                const float targetGainDb = juce::jlimit(-24.0f, 24.0f,
                                                        gateAtk * atkDb + gateSus * susDb);

                // 1.5 ms 1-pole de-click gain smoother
                smoothedGainDb += alphaGainSmooth * (targetGainDb - smoothedGainDb);
                if (std::abs(smoothedGainDb) < kDenormalFloor)
                    smoothedGainDb = 0.0f;

                const float absMod = std::abs(smoothedGainDb);
                if (absMod > maxAbsModDb)
                {
                    maxAbsModDb = absMod;
                    signedMaxModDb = smoothedGainDb;
                }

                const float modGain = std::pow(10.0f, smoothedGainDb * 0.05f);
                const float finalScale = (dryMix + mixVal * modGain) * outGain;

                outL[i] *= finalScale;
                if (outR != nullptr)
                    outR[i] *= finalScale;
            }

            lastGainModDb.store(signedMaxModDb, std::memory_order_relaxed);
        }

        //==============================================================================
        // Lock-Free Parameter Setters / Getters
        //==============================================================================
        void setAttackDb(float db) noexcept        { attackDb.store(juce::jlimit(-18.0f, 18.0f, db), std::memory_order_relaxed); }
        float getAttackDb() const noexcept         { return attackDb.load(std::memory_order_relaxed); }

        void setSustainDb(float db) noexcept       { sustainDb.store(juce::jlimit(-18.0f, 18.0f, db), std::memory_order_relaxed); }
        float getSustainDb() const noexcept        { return sustainDb.load(std::memory_order_relaxed); }

        void setSidechainHpfHz(float hz) noexcept  { scHpfHz.store(juce::jlimit(20.0f, 500.0f, hz), std::memory_order_relaxed); }
        float getSidechainHpfHz() const noexcept   { return scHpfHz.load(std::memory_order_relaxed); }

        void setSensitivityMs(float ms) noexcept   { sensitivityMs.store(juce::jlimit(1.0f, 30.0f, ms), std::memory_order_relaxed); }
        float getSensitivityMs() const noexcept    { return sensitivityMs.load(std::memory_order_relaxed); }

        void setMix(float m) noexcept              { mix.store(juce::jlimit(0.0f, 1.0f, m), std::memory_order_relaxed); }
        float getMix() const noexcept              { return mix.load(std::memory_order_relaxed); }

        void setOutputDb(float db) noexcept        { outputDb.store(juce::jlimit(-12.0f, 12.0f, db), std::memory_order_relaxed); }
        float getOutputDb() const noexcept         { return outputDb.load(std::memory_order_relaxed); }

        void setEnabled(bool e) noexcept           { enabled.store(e, std::memory_order_relaxed); }
        bool isEnabled() const noexcept            { return enabled.load(std::memory_order_relaxed); }

        float getLastGainModDb() const noexcept    { return lastGainModDb.load(std::memory_order_relaxed); }

        //==============================================================================
        // Live Atomic Parameter Interface
        //==============================================================================
        bool setParameterByName(const juce::String& key, float value) noexcept override
        {
            if (!std::isfinite(value))
                return false;
            if (key == "attack_db" || key == "attack")   { setAttackDb(value);       return true; }
            if (key == "sustain_db" || key == "sustain") { setSustainDb(value);      return true; }
            if (key == "sc_hpf_hz")                      { setSidechainHpfHz(value); return true; }
            if (key == "sensitivity_ms")                 { setSensitivityMs(value);  return true; }
            if (key == "mix")                            { setMix(value);            return true; }
            if (key == "output_db" || key == "output")   { setOutputDb(value);       return true; }
            return false;
        }

        void writeParametersToObject(juce::DynamicObject& obj) const override
        {
            obj.setProperty("attack_db",      static_cast<double>(attackDb.load(std::memory_order_relaxed)));
            obj.setProperty("sustain_db",     static_cast<double>(sustainDb.load(std::memory_order_relaxed)));
            obj.setProperty("sc_hpf_hz",      static_cast<double>(scHpfHz.load(std::memory_order_relaxed)));
            obj.setProperty("sensitivity_ms", static_cast<double>(sensitivityMs.load(std::memory_order_relaxed)));
            obj.setProperty("mix",            static_cast<double>(mix.load(std::memory_order_relaxed)));
            obj.setProperty("output_db",      static_cast<double>(outputDb.load(std::memory_order_relaxed)));
        }

        std::atomic<float> lastGainModDb { 0.0f };

    private:
        static constexpr float kDenormalFloor = 1e-15f;

        struct SidechainHpf2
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

        static inline float timeConstantAlpha(double tauSeconds, double sr) noexcept
        {
            const double safeSr = sr > 0.0 ? sr : 44100.0;
            const double safeTau = juce::jmax(1e-5, tauSeconds);
            return static_cast<float>(1.0 - std::exp(-1.0 / (safeTau * safeSr)));
        }

        void updateTimeConstants() noexcept
        {
            alphaPeakAtk    = timeConstantAlpha(0.0002, currentSampleRate); // 0.2 ms
            alphaPeakRel    = timeConstantAlpha(0.015,  currentSampleRate); // 15 ms ripple flattener
            alphaFastAtk    = timeConstantAlpha(0.0005, currentSampleRate); // 0.5 ms
            alphaFastRel    = timeConstantAlpha(0.025,  currentSampleRate); // 25 ms
            cachedSensMs    = sensitivityMs.load(std::memory_order_relaxed);
            alphaMedAtk     = timeConstantAlpha(static_cast<double>(cachedSensMs) * 0.001, currentSampleRate);
            alphaMedRel     = timeConstantAlpha(0.025,  currentSampleRate); // 25 ms
            alphaSlowAtk    = timeConstantAlpha(0.001,  currentSampleRate); // 1.0 ms
            alphaSlowRel    = timeConstantAlpha(0.250,  currentSampleRate); // 250 ms
            alphaRawAtk     = timeConstantAlpha(0.001,  currentSampleRate); // 1.0 ms
            alphaGainSmooth = timeConstantAlpha(0.0015, currentSampleRate); // 1.5 ms de-click

            cachedHpfHz = scHpfHz.load(std::memory_order_relaxed);
            scHpfStage1.updateButterworthHpf(currentSampleRate, static_cast<double>(cachedHpfHz));
            scHpfStage2.updateButterworthHpf(currentSampleRate, static_cast<double>(cachedHpfHz));
        }

        SidechainHpf2 scHpfStage1;
        SidechainHpf2 scHpfStage2;
        double currentSampleRate = 44100.0;
        float cachedHpfHz = 20.0f;
        float cachedSensMs = 15.0f;

        float alphaPeakAtk = 0.1f;
        float alphaPeakRel = 0.0015f;
        float alphaFastAtk = 0.04f;
        float alphaFastRel = 0.001f;
        float alphaMedAtk = 0.0015f;
        float alphaMedRel = 0.001f;
        float alphaSlowAtk = 0.02f;
        float alphaSlowRel = 0.0001f;
        float alphaRawAtk = 0.02f;
        float alphaGainSmooth = 0.015f;

        float envPeak = 0.0f;
        float envFast = 0.0f;
        float envMed = 0.0f;
        float envSlow = 0.0f;
        float envRaw = 0.0f;
        float smoothedGainDb = 0.0f;

        std::atomic<float> attackDb { 0.0f };
        std::atomic<float> sustainDb { 0.0f };
        std::atomic<float> scHpfHz { 20.0f };
        std::atomic<float> sensitivityMs { 15.0f };
        std::atomic<float> mix { 1.0f };
        std::atomic<float> outputDb { 0.0f };
        std::atomic<bool> enabled { true };

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TransientShaperProcessor)
    };
}
