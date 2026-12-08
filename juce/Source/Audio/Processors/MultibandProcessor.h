#pragma once

#include "ProcessorBase.h"

#include <atomic>
#include <cmath>

namespace Audio
{
    /**
     * 3-Band Phase-Aligned Linkwitz-Riley (LR4) Crossover Processor.
     *
     * Splits stereo audio into Low / Mid / High bands using 4th-order Linkwitz-Riley
     * filters (cascaded 2nd-order Butterworth pairs) at xover_low_hz and xover_high_hz,
     * PLUS a 2nd-order Butterworth All-Pass filter on the Low band at xover_high_hz
     * so Low_ap + Mid + High sums to exact 0.00 dB flat magnitude across 20 Hz..20 kHz.
     *
     * Supports per-band gain, per-band stereo width (0.0 = mono bass), band mute,
     * and band solo (0=All, 1=Low, 2=Mid, 3=High).
     *
     * Strictly zero audio-thread heap allocations (3 stereo band buffers pre-allocated
     * in prepareToPlay) and lock-free atomic controls.
     */
    class MultibandProcessor : public ProcessorBase
    {
    public:
        MultibandProcessor()
            : ProcessorBase(BusesProperties()
                .withInput("Input", juce::AudioChannelSet::stereo(), true)
                .withOutput("Output", juce::AudioChannelSet::stereo(), true))
        {
            updateCrossoverCoefficients(44100.0, 180.0, 3200.0);
        }

        const juce::String getName() const override { return "Multiband Crossover"; }

        void prepareToPlay(double sampleRate, int samplesPerBlock) override
        {
            currentSampleRate = (std::isfinite(sampleRate) && sampleRate >= 8000.0) ? sampleRate : 44100.0;
            preparedBlockSize = juce::jmax(64, samplesPerBlock > 0 ? samplesPerBlock : 512);

            bandLow.setSize(2, preparedBlockSize, false, true, false);
            bandMid.setSize(2, preparedBlockSize, false, true, false);
            bandHigh.setSize(2, preparedBlockSize, false, true, false);

            cachedLowHz = -1.0f;
            cachedHighHz = -1.0f;
            syncFilterCoefficientsIfNeeded();
            reset();
            prepared = true;
        }

        void reset() override
        {
            lpLow1.reset();
            lpLow2.reset();
            hpLow1.reset();
            hpLow2.reset();
            lpHigh1.reset();
            lpHigh2.reset();
            hpHigh1.reset();
            hpHigh2.reset();
            apLowAtHigh.reset();
            bandLow.clear();
            bandMid.clear();
            bandHigh.clear();
        }

        void processBlock(juce::AudioBuffer<float>& buffer, juce::MidiBuffer&) override
        {
            if (!prepared || !enabled.load(std::memory_order_relaxed))
                return;

            const int totalSamples = buffer.getNumSamples();
            const int numCh = juce::jmin(2, buffer.getNumChannels());
            const int bandSamples = juce::jmin(bandLow.getNumSamples(),
                                               juce::jmin(bandMid.getNumSamples(), bandHigh.getNumSamples()));
            if (totalSamples <= 0 || numCh <= 0 || bandSamples <= 0
                || bandLow.getNumChannels() < numCh
                || bandMid.getNumChannels() < numCh
                || bandHigh.getNumChannels() < numCh)
                return;

            syncFilterCoefficientsIfNeeded();

            const int soloMode = juce::jlimit(0, 3, static_cast<int>(std::lround(
                bandSolo.load(std::memory_order_relaxed))));
            const bool loMuted = (lowMute.load(std::memory_order_relaxed) >= 0.5f)
                                 || (soloMode != 0 && soloMode != 1);
            const bool midMuted = (midMute.load(std::memory_order_relaxed) >= 0.5f)
                                  || (soloMode != 0 && soloMode != 2);
            const bool hiMuted = (highMute.load(std::memory_order_relaxed) >= 0.5f)
                                 || (soloMode != 0 && soloMode != 3);

            const float loGain = loMuted ? 0.0f : juce::Decibels::decibelsToGain(
                lowGainDb.load(std::memory_order_relaxed));
            const float midGain = midMuted ? 0.0f : juce::Decibels::decibelsToGain(
                midGainDb.load(std::memory_order_relaxed));
            const float hiGain = hiMuted ? 0.0f : juce::Decibels::decibelsToGain(
                highGainDb.load(std::memory_order_relaxed));

            const float loW = lowWidth.load(std::memory_order_relaxed);
            const float midW = midWidth.load(std::memory_order_relaxed);
            const float hiW = highWidth.load(std::memory_order_relaxed);

            const int maxChunk = juce::jmax(1, juce::jmin(preparedBlockSize, bandSamples));

            for (int offset = 0; offset < totalSamples; offset += maxChunk)
            {
                const int chunkLen = juce::jmin(maxChunk, totalSamples - offset);

                // Stage 1: LR4 split into pre-allocated bandLow, bandMid, bandHigh + AP2 phase align on Low
                for (int ch = 0; ch < numCh; ++ch)
                {
                    const float* src = buffer.getReadPointer(ch, offset);
                    float* loDst = bandLow.getWritePointer(ch);
                    float* midDst = bandMid.getWritePointer(ch);
                    float* hiDst = bandHigh.getWritePointer(ch);

                    for (int i = 0; i < chunkLen; ++i)
                    {
                        const double x = std::isfinite(src[i]) ? static_cast<double>(src[i]) : 0.0;

                        // Split 1 at xover_low_hz: Low_raw (LR4 LP) and MidHigh (LR4 HP)
                        const double loRaw = lpLow2.processSample(ch, lpLow1.processSample(ch, x));
                        const double midHigh = hpLow2.processSample(ch, hpLow1.processSample(ch, x));

                        // Split 2 at xover_high_hz: Mid (LR4 LP) and High (LR4 HP)
                        const double mid = lpHigh2.processSample(ch, lpHigh1.processSample(ch, midHigh));
                        const double hi = hpHigh2.processSample(ch, hpHigh1.processSample(ch, midHigh));

                        // Phase-align Low through 2nd-order Butterworth All-Pass at xover_high_hz
                        const double loAligned = apLowAtHigh.processSample(ch, loRaw);

                        loDst[i] = static_cast<float>(loAligned);
                        midDst[i] = static_cast<float>(mid);
                        hiDst[i] = static_cast<float>(hi);
                    }
                }

                // Stage 2: Per-band stereo width + gain + phase-aligned recombination
                if (numCh >= 2)
                {
                    const float* loL = bandLow.getReadPointer(0);
                    const float* loR = bandLow.getReadPointer(1);
                    const float* mdL = bandMid.getReadPointer(0);
                    const float* mdR = bandMid.getReadPointer(1);
                    const float* hiL = bandHigh.getReadPointer(0);
                    const float* hiR = bandHigh.getReadPointer(1);

                    float* dstL = buffer.getWritePointer(0, offset);
                    float* dstR = buffer.getWritePointer(1, offset);

                    for (int i = 0; i < chunkLen; ++i)
                    {
                        float outL = 0.0f;
                        float outR = 0.0f;

                        if (loGain > 0.0f)
                        {
                            const float m = 0.5f * (loL[i] + loR[i]);
                            const float s = 0.5f * (loL[i] - loR[i]) * loW;
                            outL += (m + s) * loGain;
                            outR += (m - s) * loGain;
                        }
                        if (midGain > 0.0f)
                        {
                            const float m = 0.5f * (mdL[i] + mdR[i]);
                            const float s = 0.5f * (mdL[i] - mdR[i]) * midW;
                            outL += (m + s) * midGain;
                            outR += (m - s) * midGain;
                        }
                        if (hiGain > 0.0f)
                        {
                            const float m = 0.5f * (hiL[i] + hiR[i]);
                            const float s = 0.5f * (hiL[i] - hiR[i]) * hiW;
                            outL += (m + s) * hiGain;
                            outR += (m - s) * hiGain;
                        }

                        dstL[i] = outL;
                        dstR[i] = outR;
                    }
                }
                else
                {
                    const float* lo0 = bandLow.getReadPointer(0);
                    const float* md0 = bandMid.getReadPointer(0);
                    const float* hi0 = bandHigh.getReadPointer(0);
                    float* dst0 = buffer.getWritePointer(0, offset);

                    for (int i = 0; i < chunkLen; ++i)
                    {
                        dst0[i] = lo0[i] * loGain + md0[i] * midGain + hi0[i] * hiGain;
                    }
                }
            }
        }

        //==============================================================================
        // Lock-Free Parameter Setters / Getters
        //==============================================================================
        void setXoverLowHz(float hz) noexcept    { xoverLowHz.store(juce::jlimit(60.0f, 600.0f, hz), std::memory_order_relaxed); }
        float getXoverLowHz() const noexcept     { return xoverLowHz.load(std::memory_order_relaxed); }

        void setXoverHighHz(float hz) noexcept   { xoverHighHz.store(juce::jlimit(1200.0f, 10000.0f, hz), std::memory_order_relaxed); }
        float getXoverHighHz() const noexcept    { return xoverHighHz.load(std::memory_order_relaxed); }

        void setLowGainDb(float db) noexcept     { lowGainDb.store(juce::jlimit(-60.0f, 12.0f, db), std::memory_order_relaxed); }
        float getLowGainDb() const noexcept      { return lowGainDb.load(std::memory_order_relaxed); }

        void setMidGainDb(float db) noexcept     { midGainDb.store(juce::jlimit(-60.0f, 12.0f, db), std::memory_order_relaxed); }
        float getMidGainDb() const noexcept      { return midGainDb.load(std::memory_order_relaxed); }

        void setHighGainDb(float db) noexcept    { highGainDb.store(juce::jlimit(-60.0f, 12.0f, db), std::memory_order_relaxed); }
        float getHighGainDb() const noexcept     { return highGainDb.load(std::memory_order_relaxed); }

        void setLowWidth(float w) noexcept       { lowWidth.store(juce::jlimit(0.0f, 2.0f, w), std::memory_order_relaxed); }
        float getLowWidth() const noexcept       { return lowWidth.load(std::memory_order_relaxed); }

        void setMidWidth(float w) noexcept       { midWidth.store(juce::jlimit(0.0f, 2.0f, w), std::memory_order_relaxed); }
        float getMidWidth() const noexcept       { return midWidth.load(std::memory_order_relaxed); }

        void setHighWidth(float w) noexcept      { highWidth.store(juce::jlimit(0.0f, 2.0f, w), std::memory_order_relaxed); }
        float getHighWidth() const noexcept      { return highWidth.load(std::memory_order_relaxed); }

        void setBandSolo(int solo) noexcept      { bandSolo.store(static_cast<float>(juce::jlimit(0, 3, solo)), std::memory_order_relaxed); }
        int getBandSolo() const noexcept         { return juce::jlimit(0, 3, static_cast<int>(std::lround(bandSolo.load(std::memory_order_relaxed)))); }

        void setLowMute(bool m) noexcept         { lowMute.store(m ? 1.0f : 0.0f, std::memory_order_relaxed); }
        void setMidMute(bool m) noexcept         { midMute.store(m ? 1.0f : 0.0f, std::memory_order_relaxed); }
        void setHighMute(bool m) noexcept        { highMute.store(m ? 1.0f : 0.0f, std::memory_order_relaxed); }

        void setEnabled(bool e) noexcept         { enabled.store(e, std::memory_order_relaxed); }
        bool isEnabled() const noexcept          { return enabled.load(std::memory_order_relaxed); }

        //==============================================================================
        // Live Atomic Parameter Interface
        //==============================================================================
        bool setParameterByName(const juce::String& key, float value) noexcept override
        {
            if (!std::isfinite(value))
                return false;
            if (key == "xover_low_hz" || key == "xo1_hz")    { setXoverLowHz(value);  return true; }
            if (key == "xover_high_hz" || key == "xo2_hz")   { setXoverHighHz(value); return true; }
            if (key == "low_gain_db" || key == "low_gain")   { setLowGainDb(value);   return true; }
            if (key == "mid_gain_db" || key == "mid_gain")   { setMidGainDb(value);   return true; }
            if (key == "high_gain_db" || key == "high_gain") { setHighGainDb(value);  return true; }
            if (key == "low_width")                          { setLowWidth(value);    return true; }
            if (key == "mid_width")                          { setMidWidth(value);    return true; }
            if (key == "high_width")                         { setHighWidth(value);   return true; }
            if (key == "band_solo" || key == "solo")
            {
                setBandSolo(static_cast<int>(std::lround(value)));
                return true;
            }
            if (key == "low_mute")  { setLowMute(value >= 0.5f);  return true; }
            if (key == "mid_mute")  { setMidMute(value >= 0.5f);  return true; }
            if (key == "high_mute") { setHighMute(value >= 0.5f); return true; }
            return false;
        }

        void writeParametersToObject(juce::DynamicObject& obj) const override
        {
            const double xlo = static_cast<double>(xoverLowHz.load(std::memory_order_relaxed));
            const double xhi = static_cast<double>(xoverHighHz.load(std::memory_order_relaxed));
            obj.setProperty("xover_low_hz",  xlo);
            obj.setProperty("xover_high_hz", xhi);
            if (obj.hasProperty("xo1_hz")) obj.setProperty("xo1_hz", xlo);
            if (obj.hasProperty("xo2_hz")) obj.setProperty("xo2_hz", xhi);

            obj.setProperty("low_gain_db",   static_cast<double>(lowGainDb.load(std::memory_order_relaxed)));
            obj.setProperty("mid_gain_db",   static_cast<double>(midGainDb.load(std::memory_order_relaxed)));
            obj.setProperty("high_gain_db",  static_cast<double>(highGainDb.load(std::memory_order_relaxed)));
            obj.setProperty("low_width",     static_cast<double>(lowWidth.load(std::memory_order_relaxed)));
            obj.setProperty("mid_width",     static_cast<double>(midWidth.load(std::memory_order_relaxed)));
            obj.setProperty("high_width",    static_cast<double>(highWidth.load(std::memory_order_relaxed)));
            obj.setProperty("band_solo",     static_cast<double>(getBandSolo()));

            if (lowMute.load(std::memory_order_relaxed) >= 0.5f || obj.hasProperty("low_mute"))
                obj.setProperty("low_mute", lowMute.load(std::memory_order_relaxed) >= 0.5f ? 1.0 : 0.0);
            if (midMute.load(std::memory_order_relaxed) >= 0.5f || obj.hasProperty("mid_mute"))
                obj.setProperty("mid_mute", midMute.load(std::memory_order_relaxed) >= 0.5f ? 1.0 : 0.0);
            if (highMute.load(std::memory_order_relaxed) >= 0.5f || obj.hasProperty("high_mute"))
                obj.setProperty("high_mute", highMute.load(std::memory_order_relaxed) >= 0.5f ? 1.0 : 0.0);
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

            void setButterworthLP2(double sr, double fc) noexcept
            {
                const double k = std::tan(juce::MathConstants<double>::pi * fc / sr);
                const double k2 = k * k;
                const double sqrt2K = 1.4142135623730950488 * k;
                const double invD = 1.0 / (1.0 + sqrt2K + k2);

                b0 = k2 * invD;
                b1 = 2.0 * k2 * invD;
                b2 = k2 * invD;
                a1 = 2.0 * (k2 - 1.0) * invD;
                a2 = (1.0 - sqrt2K + k2) * invD;
            }

            void setButterworthHP2(double sr, double fc) noexcept
            {
                const double k = std::tan(juce::MathConstants<double>::pi * fc / sr);
                const double k2 = k * k;
                const double sqrt2K = 1.4142135623730950488 * k;
                const double invD = 1.0 / (1.0 + sqrt2K + k2);

                b0 = invD;
                b1 = -2.0 * invD;
                b2 = invD;
                a1 = 2.0 * (k2 - 1.0) * invD;
                a2 = (1.0 - sqrt2K + k2) * invD;
            }

            void setButterworthAP2(double sr, double fc) noexcept
            {
                const double k = std::tan(juce::MathConstants<double>::pi * fc / sr);
                const double k2 = k * k;
                const double sqrt2K = 1.4142135623730950488 * k;
                const double invD = 1.0 / (1.0 + sqrt2K + k2);

                b0 = (1.0 - sqrt2K + k2) * invD;
                b1 = 2.0 * (k2 - 1.0) * invD;
                b2 = 1.0;
                a1 = b1;
                a2 = b0;
            }

            inline double processSample(int ch, double x) noexcept
            {
                if (!std::isfinite(x))
                    x = 0.0;
                const double y = b0 * x + z1[ch];
                double nextZ1 = b1 * x - a1 * y + z2[ch];
                double nextZ2 = b2 * x - a2 * y;
                if (!std::isfinite(y) || !std::isfinite(nextZ1) || !std::isfinite(nextZ2))
                {
                    z1[ch] = 0.0;
                    z2[ch] = 0.0;
                    return 0.0;
                }
                if (std::abs(nextZ1) < 1e-18) nextZ1 = 0.0;
                if (std::abs(nextZ2) < 1e-18) nextZ2 = 0.0;
                z1[ch] = nextZ1;
                z2[ch] = nextZ2;
                return y;
            }
        };

        void syncFilterCoefficientsIfNeeded() noexcept
        {
            const float lo = xoverLowHz.load(std::memory_order_relaxed);
            const float hi = xoverHighHz.load(std::memory_order_relaxed);
            if (std::abs(lo - cachedLowHz) > 0.25f || std::abs(hi - cachedHighHz) > 0.25f)
            {
                cachedLowHz = lo;
                cachedHighHz = hi;
                updateCrossoverCoefficients(currentSampleRate,
                                            static_cast<double>(lo),
                                            static_cast<double>(hi));
            }
        }

        void updateCrossoverCoefficients(double sr, double lowHz, double highHz) noexcept
        {
            const double safeSr = (std::isfinite(sr) && sr >= 8000.0) ? sr : 44100.0;
            const double nyquistGuard = safeSr * 0.45;
            const double f1Lo = 60.0;
            const double f1Hi = juce::jmax(f1Lo, juce::jmin(600.0, nyquistGuard * 0.5));
            const double f1 = juce::jlimit(f1Lo, f1Hi, std::isfinite(lowHz) ? lowHz : 180.0);
            const double f2Hi = juce::jmax(f1 * 1.1, juce::jmin(10000.0, nyquistGuard));
            const double f2Lo = juce::jmin(f2Hi, juce::jmax(1200.0, f1 * 1.5));
            const double f2 = juce::jlimit(f2Lo, f2Hi, std::isfinite(highHz) ? highHz : 3200.0);

            lpLow1.setButterworthLP2(safeSr, f1);
            lpLow2.setButterworthLP2(safeSr, f1);
            hpLow1.setButterworthHP2(safeSr, f1);
            hpLow2.setButterworthHP2(safeSr, f1);

            lpHigh1.setButterworthLP2(safeSr, f2);
            lpHigh2.setButterworthLP2(safeSr, f2);
            hpHigh1.setButterworthHP2(safeSr, f2);
            hpHigh2.setButterworthHP2(safeSr, f2);

            apLowAtHigh.setButterworthAP2(safeSr, f2);
        }

        StereoBiquad lpLow1, lpLow2;
        StereoBiquad hpLow1, hpLow2;
        StereoBiquad lpHigh1, lpHigh2;
        StereoBiquad hpHigh1, hpHigh2;
        StereoBiquad apLowAtHigh;

        juce::AudioBuffer<float> bandLow;
        juce::AudioBuffer<float> bandMid;
        juce::AudioBuffer<float> bandHigh;

        double currentSampleRate = 44100.0;
        int preparedBlockSize = 512;
        bool prepared = false;
        float cachedLowHz = 180.0f;
        float cachedHighHz = 3200.0f;

        std::atomic<float> xoverLowHz { 180.0f };
        std::atomic<float> xoverHighHz { 3200.0f };
        std::atomic<float> lowGainDb { 0.0f };
        std::atomic<float> midGainDb { 0.0f };
        std::atomic<float> highGainDb { 0.0f };
        std::atomic<float> lowWidth { 1.0f };
        std::atomic<float> midWidth { 1.0f };
        std::atomic<float> highWidth { 1.0f };
        std::atomic<float> bandSolo { 0.0f };
        std::atomic<float> lowMute { 0.0f };
        std::atomic<float> midMute { 0.0f };
        std::atomic<float> highMute { 0.0f };
        std::atomic<bool> enabled { true };

        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(MultibandProcessor)
    };
}
