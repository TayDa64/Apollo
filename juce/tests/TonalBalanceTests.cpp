/*
  ==============================================================================

    TonalBalanceTests.cpp

    Headless C++ DSP & unit tests for Apollo Round 2 Part 1, Slice 3:
    - Genre target curves, Target Blender, JSON persistence
    - 6-band Parametric + Dynamic EQ (static bell/shelf + dynamic cut/boost/selectivity)
    - Enhanced Metering (Vocal Balance, Dynamics/Crest Factor, 4-band Stereo Width)
    - Live Reference Capture, Offline Audio File Profiling, Auto-Match EQ
    - Native Windows WASAPI Loopback start/stop lifecycle safety

  ==============================================================================
*/

#include <juce_core/juce_core.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include "Audio/Processors/TonalBalanceEQProcessor.h"
#include "Audio/TonalBalanceAnalyzer.h"
#include "Audio/WasapiLoopbackCapture.h"

#include <chrono>
#include <cmath>
#include <iostream>
#include <random>
#include <thread>

namespace
{
constexpr double kTwoPi = 6.28318530717958647692;

int gFailures = 0;

void expect(bool cond, const char* msg)
{
    if (!cond)
    {
        std::cerr << "[FAIL] " << msg << "\n";
        ++gFailures;
    }
}

void fillSine(juce::AudioBuffer<float>& buf, double sr, double freqHz, float ampL, float ampR, double phaseOffsetR = 0.0)
{
    const int n = buf.getNumSamples();
    auto* l = buf.getWritePointer(0);
    auto* r = (buf.getNumChannels() > 1) ? buf.getWritePointer(1) : nullptr;
    for (int i = 0; i < n; ++i)
    {
        const double ph = kTwoPi * freqHz * static_cast<double>(i) / sr;
        l[i] = ampL * static_cast<float>(std::sin(ph));
        if (r != nullptr)
            r[i] = ampR * static_cast<float>(std::sin(ph + phaseOffsetR));
    }
}

float measureRmsDb(const juce::AudioBuffer<float>& buf, int startSample, int numSamples)
{
    double sumSq = 0.0;
    const int chs = buf.getNumChannels();
    for (int ch = 0; ch < chs; ++ch)
    {
        const float* p = buf.getReadPointer(ch, startSample);
        for (int i = 0; i < numSamples; ++i)
            sumSq += static_cast<double>(p[i]) * p[i];
    }
    const double rms = std::sqrt(sumSq / std::max(1, numSamples * chs));
    return static_cast<float>(20.0 * std::log10(std::max(1.0e-7, rms)));
}

void testTargetLibraryAndBlender()
{
    const auto curves = Audio::TonalTargetLibrary::createBuiltInCurves();
    expect(curves.size() >= 9, "Built-in library has at least 9 genre curves");

    const Audio::TonalTargetCurve* hipHop = nullptr;
    const Audio::TonalTargetCurve* jazz = nullptr;
    const Audio::TonalTargetCurve* pop = nullptr;
    const Audio::TonalTargetCurve* lofi = nullptr;

    for (const auto& c : curves)
    {
        expect(c.id.isNotEmpty() && c.name.isNotEmpty(), "Curve has non-empty id & name");
        for (int i = 0; i < Audio::TonalTargetCurve::numFineBands; ++i)
        {
            expect(std::isfinite(c.centerDb[static_cast<size_t>(i)]), "Fine centerDb is finite");
            expect(c.minDb[static_cast<size_t>(i)] < c.centerDb[static_cast<size_t>(i)], "Fine minDb < centerDb");
            expect(c.maxDb[static_cast<size_t>(i)] > c.centerDb[static_cast<size_t>(i)], "Fine maxDb > centerDb");
        }
        for (int b = 0; b < Audio::TonalTargetCurve::numBroadBands; ++b)
        {
            expect(c.broadMinDb[static_cast<size_t>(b)] < c.broadCenterDb[static_cast<size_t>(b)], "Broad minDb < centerDb");
            expect(c.broadMaxDb[static_cast<size_t>(b)] > c.broadCenterDb[static_cast<size_t>(b)], "Broad maxDb > centerDb");
        }
        if (c.id == "hip_hop") hipHop = &c;
        if (c.id == "jazz") jazz = &c;
        if (c.id == "pop") pop = &c;
        if (c.id == "lofi") lofi = &c;
    }

    expect(hipHop != nullptr && jazz != nullptr && pop != nullptr && lofi != nullptr,
           "Expected built-in curves present");

    if (hipHop && jazz)
    {
        // Band 4 = 50 Hz sub-bass
        expect(hipHop->centerDb[4] > jazz->centerDb[4] + 2.0f,
               "Hip-Hop/Trap has stronger 50 Hz sub-bass target than Jazz/Acoustic");
        expect(hipHop->targetLowEndCrestDb < jazz->targetLowEndCrestDb,
               "Hip-Hop/Trap has tighter low-end crest target than Jazz");
    }
    if (pop && lofi)
    {
        // Band 28 = 12.5 kHz air
        expect(pop->centerDb[28] > lofi->centerDb[28] + 3.0f,
               "Pop/Radio has brighter 12.5 kHz air than Lo-Fi/Chill");
    }

    // Genre matching
    expect(Audio::TonalTargetLibrary::matchGenreCurveId("trap_soul") == "rnb_soul", "trap_soul -> rnb_soul");
    expect(Audio::TonalTargetLibrary::matchGenreCurveId("boom_bap") == "hip_hop", "boom_bap -> hip_hop");
    expect(Audio::TonalTargetLibrary::matchGenreCurveId("lofi_beats") == "lofi", "lofi_beats -> lofi");
    expect(Audio::TonalTargetLibrary::matchGenreCurveId("cinematic_orchestral") == "orchestral", "cinematic -> orchestral");
    expect(Audio::TonalTargetLibrary::matchGenreCurveId("") == "modern", "empty genre -> modern");

    // Target Blender exact interpolation & clamping
    if (hipHop && jazz)
    {
        const auto b0 = Audio::TonalTargetLibrary::blendCurves(*hipHop, *jazz, 0.0f);
        const auto b1 = Audio::TonalTargetLibrary::blendCurves(*hipHop, *jazz, 1.0f);
        const auto bMid = Audio::TonalTargetLibrary::blendCurves(*hipHop, *jazz, 0.5f);
        const auto bClampLow = Audio::TonalTargetLibrary::blendCurves(*hipHop, *jazz, -0.5f);
        const auto bClampHigh = Audio::TonalTargetLibrary::blendCurves(*hipHop, *jazz, 1.8f);

        for (size_t i = 0; i < Audio::TonalTargetCurve::numFineBands; ++i)
        {
            expect(std::abs(b0.centerDb[i] - hipHop->centerDb[i]) < 1.0e-4f, "Blend 0% == A");
            expect(std::abs(b1.centerDb[i] - jazz->centerDb[i]) < 1.0e-4f, "Blend 100% == B");
            expect(std::abs(bMid.centerDb[i] - 0.5f * (hipHop->centerDb[i] + jazz->centerDb[i])) < 1.0e-4f,
                   "Blend 50% == midpoint(A, B)");
            expect(std::abs(bClampLow.centerDb[i] - hipHop->centerDb[i]) < 1.0e-4f, "Blend clamped <0 == A");
            expect(std::abs(bClampHigh.centerDb[i] - jazz->centerDb[i]) < 1.0e-4f, "Blend clamped >1 == B");
        }
    }

    // Custom JSON round-trip persistence
    const auto tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                             .getChildFile("apollo_tonal_test_" + juce::String(juce::Time::currentTimeMillis()));
    Audio::TonalTargetCurve custom = curves[0];
    custom.id = "custom_unit_ref";
    custom.name = "Unit Test Ref";
    custom.isCustom = true;
    custom.centerDb[10] += 1.75f;
    custom.recomputeBroadBandsFromFine();

    expect(Audio::TonalTargetLibrary::saveCustomCurve(custom, tempDir), "saveCustomCurve succeeds");
    const auto loaded = Audio::TonalTargetLibrary::loadCustomCurves(tempDir);
    expect(loaded.size() == 1, "loadCustomCurves finds saved JSON");
    if (!loaded.empty())
    {
        expect(loaded[0].name == "Unit Test Ref", "Loaded curve preserves name");
        expect(loaded[0].isCustom, "Loaded curve marked custom");
        expect(std::abs(loaded[0].centerDb[10] - custom.centerDb[10]) < 1.0e-3f,
               "Loaded curve preserves 31-band float values");
    }
    tempDir.deleteRecursively();
}

void testParametricAndDynamicEQ()
{
    constexpr double sr = 48000.0;
    constexpr int numSamples = 24000; // 0.5s

    Audio::TonalBalanceEQProcessor eq;
    eq.prepare(sr, 512);

    // 1. Static Bell Boost (+6 dB at 1 kHz, Q=1.5)
    eq.setBandFrequency(2, 1000.0f);
    eq.setBandGain(2, 6.0f);
    eq.setBandQ(2, 1.5f);

    const float magAt1k = eq.getMagnitudeResponseDb(1000.0f, false);
    const float magAt100 = eq.getMagnitudeResponseDb(100.0f, false);
    expect(std::abs(magAt1k - 6.0f) < 0.25f, "Bell +6 dB analytic magnitude at 1 kHz matches +6 dB");
    expect(std::abs(magAt100) < 0.35f, "Bell +6 dB at 1 kHz leaves 100 Hz near 0 dB");

    juce::AudioBuffer<float> buf1k(2, numSamples);
    fillSine(buf1k, sr, 1000.0, 0.25f, 0.25f);
    const float inRmsDb = measureRmsDb(buf1k, 4096, numSamples - 4096);
    for (int pos = 0; pos < numSamples; pos += 512)
        eq.processBlock(buf1k, pos, std::min(512, numSamples - pos));
    const float outRmsDb = measureRmsDb(buf1k, 4096, numSamples - 4096);
    expect(std::abs((outRmsDb - inRmsDb) - 6.0f) < 0.45f,
           "Bell +6 dB processed 1 kHz sine RMS gain is +6 dB");

    // 2. Bypass check (bit-exact passthrough)
    eq.setBypassed(true);
    juce::AudioBuffer<float> bypassBuf(2, 1024);
    fillSine(bypassBuf, sr, 1000.0, 0.4f, 0.4f);
    juce::AudioBuffer<float> refCopy(bypassBuf);
    eq.processBlock(bypassBuf, 0, 1024);
    float maxDiff = 0.0f;
    for (int i = 0; i < 1024; ++i)
        maxDiff = std::max(maxDiff, std::abs(bypassBuf.getSample(0, i) - refCopy.getSample(0, i)));
    expect(maxDiff == 0.0f, "Bypassed EQ passes signal bit-identically");

    // 3. Dynamic EQ Cut (frequency-dependent gain control)
    eq.setBypassed(false);
    eq.resetAllBands();
    eq.prepare(sr, 512);
    eq.setBandType(2, Audio::TonalBalanceEQProcessor::FilterType::Bell);
    eq.setBandFrequency(2, 1000.0f);
    eq.setBandGain(2, 0.0f);
    eq.setBandQ(2, 1.5f);
    eq.setBandDynamicEnabled(2, true);
    eq.setBandThresholdDb(2, -20.0f);
    eq.setBandDynamicRangeDb(2, -6.0f);
    eq.setBandAttackMs(2, 8.0f);
    eq.setBandReleaseMs(2, 60.0f);

    // 3a. Quiet 1 kHz sine (-36 dBFS, below -20 dB threshold) -> no cut
    juce::AudioBuffer<float> quiet1k(2, numSamples);
    fillSine(quiet1k, sr, 1000.0, 0.015f, 0.015f);
    for (int pos = 0; pos < numSamples; pos += 512)
        eq.processBlock(quiet1k, pos, std::min(512, numSamples - pos));
    expect(std::abs(eq.getCurrentDynamicGainDb(2)) < 0.35f,
           "Dynamic EQ stays inactive below threshold");

    // 3b. Loud 1 kHz sine (-6 dBFS, above -20 dB threshold) -> engages dynamic cut
    eq.reset();
    juce::AudioBuffer<float> loud1k(2, numSamples);
    fillSine(loud1k, sr, 1000.0, 0.5f, 0.5f);
    const float loudInDb = measureRmsDb(loud1k, 8192, numSamples - 8192);
    for (int pos = 0; pos < numSamples; pos += 512)
        eq.processBlock(loud1k, pos, std::min(512, numSamples - pos));
    const float loudOutDb = measureRmsDb(loud1k, 8192, numSamples - 8192);
    expect(eq.getCurrentDynamicGainDb(2) < -3.0f,
           "Dynamic EQ reports strong negative dynamic gain above threshold");
    expect((loudOutDb - loudInDb) < -3.0f,
           "Dynamic EQ actually attenuates loud 1 kHz audio");

    // 3c. Frequency selectivity: loud 100 Hz sine must NOT trigger 1 kHz dynamic band
    eq.reset();
    juce::AudioBuffer<float> loud100(2, numSamples);
    fillSine(loud100, sr, 100.0, 0.5f, 0.5f);
    for (int pos = 0; pos < numSamples; pos += 512)
        eq.processBlock(loud100, pos, std::min(512, numSamples - pos));
    expect(std::abs(eq.getCurrentDynamicGainDb(2)) < 0.5f,
           "1 kHz Dynamic EQ ignores loud out-of-band 100 Hz signal");

    // 3d. Dynamic Boost (+6 dB range)
    eq.reset();
    eq.setBandDynamicRangeDb(2, 6.0f);
    juce::AudioBuffer<float> boost1k(2, numSamples);
    fillSine(boost1k, sr, 1000.0, 0.5f, 0.5f);
    const float boostInDb = measureRmsDb(boost1k, 8192, numSamples - 8192);
    for (int pos = 0; pos < numSamples; pos += 512)
        eq.processBlock(boost1k, pos, std::min(512, numSamples - pos));
    const float boostOutDb = measureRmsDb(boost1k, 8192, numSamples - 8192);
    expect(eq.getCurrentDynamicGainDb(2) > 3.0f,
           "Dynamic EQ supports positive dynamic boost above threshold");
    expect((boostOutDb - boostInDb) > 3.0f,
           "Dynamic EQ boosts audio when dynamicRangeDb is positive");

    // 4. Edge-case safety (zero samples, extreme params, no NaNs)
    juce::AudioBuffer<float> edgeBuf(2, 256);
    edgeBuf.clear();
    eq.processBlock(edgeBuf, 0, 0);
    eq.setBandFrequency(0, 20.0f);
    eq.setBandFrequency(5, 20000.0f);
    eq.setBandQ(0, 0.3f);
    eq.setBandQ(5, 10.0f);
    fillSine(edgeBuf, sr, 440.0, 0.5f, 0.5f);
    eq.processBlock(edgeBuf, 0, 256);
    bool allFinite = true;
    for (int i = 0; i < 256; ++i)
        if (!std::isfinite(edgeBuf.getSample(0, i)) || !std::isfinite(edgeBuf.getSample(1, i)))
            allFinite = false;
    expect(allFinite, "EQ output stays finite under extreme boundary parameters");
}

void testEnhancedMetering()
{
    constexpr double sr = 48000.0;
    constexpr int totalSamples = 48000; // 1.0s

    auto feedBuffer = [](Audio::TonalBalanceAnalyzer& an, const juce::AudioBuffer<float>& buf, double sampleRate) {
        const float* l = buf.getReadPointer(0);
        const float* r = buf.getReadPointer(1);
        for (int pos = 0; pos < buf.getNumSamples(); pos += 1024)
        {
            const int n = std::min(1024, buf.getNumSamples() - pos);
            an.pushStereoSamples(l + pos, r + pos, n, sampleRate);
            an.processPendingSamples();
        }
    };

    // 1. Stereo Width & Phase Correlation: Pure Mono vs Anti-Phase vs Frequency-Selective Stereo
    {
        Audio::TonalBalanceAnalyzer an;
        juce::AudioBuffer<float> mono(2, totalSamples);
        fillSine(mono, sr, 1000.0, 0.4f, 0.4f, 0.0);
        feedBuffer(an, mono, sr);
        expect(an.getMetrics().hasSignal, "Analyzer detects signal");
        expect(an.getMetrics().overallWidth01 < 0.05f, "Pure mono has near-0% stereo width");
        expect(an.getMetrics().phaseCorrelation > 0.95f, "Pure mono has +1.0 phase correlation");
    }

    {
        Audio::TonalBalanceAnalyzer an;
        juce::AudioBuffer<float> anti(2, totalSamples);
        fillSine(anti, sr, 1000.0, 0.4f, -0.4f, 0.0);
        feedBuffer(an, anti, sr);
        expect(an.getMetrics().phaseCorrelation < -0.90f, "Anti-phase signal reports negative phase correlation");
        expect(an.getMetrics().overallWidth01 > 0.90f, "Anti-phase signal reports ultra-wide side energy");
    }

    {
        // Mono 80 Hz sub + 90-degree quadrature wide 6 kHz high
        Audio::TonalBalanceAnalyzer an;
        juce::AudioBuffer<float> split(2, totalSamples);
        auto* l = split.getWritePointer(0);
        auto* r = split.getWritePointer(1);
        for (int i = 0; i < totalSamples; ++i)
        {
            const double t = static_cast<double>(i) / sr;
            const float lowMono = 0.35f * static_cast<float>(std::sin(kTwoPi * 80.0 * t));
            const float hiL = 0.25f * static_cast<float>(std::sin(kTwoPi * 6000.0 * t));
            const float hiR = 0.25f * static_cast<float>(std::cos(kTwoPi * 6000.0 * t)); // 90 deg stereo
            l[i] = lowMono + hiL;
            r[i] = lowMono + hiR;
        }
        feedBuffer(an, split, sr);
        expect(an.getMetrics().bandWidth01[0] < 0.12f, "Mono 80 Hz keeps Low band stereo width narrow");
        expect(an.getMetrics().bandWidth01[2] > 0.65f, "Quadrature 6 kHz gives wide High-Mid stereo width");
    }

    // 2. Dynamics Meter: Dense square wave vs Punchy impulsive bursts
    {
        Audio::TonalBalanceAnalyzer denseAn;
        juce::AudioBuffer<float> denseBuf(2, totalSamples);
        for (int i = 0; i < totalSamples; ++i)
        {
            const float s = (std::sin(kTwoPi * 120.0 * static_cast<double>(i) / sr) >= 0.0) ? 0.5f : -0.5f;
            denseBuf.setSample(0, i, s);
            denseBuf.setSample(1, i, s);
        }
        feedBuffer(denseAn, denseBuf, sr);

        Audio::TonalBalanceAnalyzer punchyAn;
        juce::AudioBuffer<float> punchyBuf(2, totalSamples);
        punchyBuf.clear();
        for (int i = 0; i < totalSamples; ++i)
        {
            // Sharp decaying percussive hit every 6000 samples (8 hits/sec)
            const int local = i % 6000;
            const float env = std::exp(-static_cast<float>(local) / 350.0f);
            const float s = 0.85f * env * static_cast<float>(std::sin(kTwoPi * 120.0 * static_cast<double>(i) / sr));
            punchyBuf.setSample(0, i, s);
            punchyBuf.setSample(1, i, s);
        }
        feedBuffer(punchyAn, punchyBuf, sr);

        expect(denseAn.getMetrics().crestFactorDb < 4.0f, "Brickwalled square wave has very low crest factor (<4 dB)");
        expect(punchyAn.getMetrics().crestFactorDb > denseAn.getMetrics().crestFactorDb + 6.0f,
               "Punchy transient mix has significantly higher crest factor than dense square wave");
        expect(punchyAn.getMetrics().punchToDensity01 > denseAn.getMetrics().punchToDensity01 + 0.35f,
               "Dynamics meter clearly separates punchy vs dense mixes");
    }

    // 3. Vocal Balance Meter (Formant DSP + Direct Vocal Stem blend)
    {
        Audio::TonalBalanceAnalyzer voxAn;
        juce::AudioBuffer<float> voxBuf(2, totalSamples);
        fillSine(voxBuf, sr, 1500.0, 0.35f, 0.35f);
        feedBuffer(voxAn, voxBuf, sr);

        Audio::TonalBalanceAnalyzer bassAn;
        juce::AudioBuffer<float> bassBuf(2, totalSamples);
        fillSine(bassBuf, sr, 70.0, 0.35f, 0.35f);
        feedBuffer(bassAn, bassBuf, sr);

        expect(voxAn.getMetrics().vocalBalanceDb > bassAn.getMetrics().vocalBalanceDb + 5.0f,
               "Vocal-formant 1.5 kHz Mid energy reads much higher Vocal Balance than 70 Hz sub-bass");

        // Direct vocal track RMS override blend
        Audio::TonalBalanceAnalyzer stemAn;
        stemAn.setDirectVocalTrackRms(0.28f);
        feedBuffer(stemAn, bassBuf, sr);
        expect(stemAn.getMetrics().usingDirectVocalStem, "Direct vocal stem RMS activates STEM+DSP mode");
        expect(stemAn.getMetrics().vocalBalanceDb > bassAn.getMetrics().vocalBalanceDb + 3.0f,
               "Strong direct vocal stem RMS lifts Vocal Balance reading");
    }
}

void testReferenceCaptureProfilingAndAutoMatch()
{
    constexpr double sr = 44100.0;
    constexpr int totalSamples = 44100; // 1.0s

    // 1. Live capture fails cleanly on silence
    {
        Audio::TonalBalanceAnalyzer an;
        an.beginReferenceCapture();
        juce::AudioBuffer<float> silent(2, 16384);
        silent.clear();
        an.pushStereoSamples(silent.getReadPointer(0), silent.getReadPointer(1), 16384, sr);
        an.processPendingSamples();
        Audio::TonalTargetCurve out;
        expect(!an.finishReferenceCapture("Empty", out), "Reference capture rejects silence cleanly");
    }

    // 2. Offline profileAudioBuffer & profileAudioFile (WAV round-trip)
    juce::AudioBuffer<float> pinkLike(2, totalSamples);
    std::mt19937 rng(42);
    std::uniform_real_distribution<float> dist(-0.35f, 0.35f);
    float b0 = 0, b1 = 0, b2 = 0;
    for (int i = 0; i < totalSamples; ++i)
    {
        const float white = dist(rng);
        b0 = 0.997f * b0 + white * 0.029f;
        b1 = 0.985f * b1 + white * 0.032f;
        b2 = 0.950f * b2 + white * 0.048f;
        const float pink = juce::jlimit(-0.9f, 0.9f, (b0 + b1 + b2 + white * 0.05f) * 2.5f);
        pinkLike.setSample(0, i, pink);
        pinkLike.setSample(1, i, pink);
    }

    Audio::TonalTargetCurve profiledBuf;
    expect(Audio::TonalBalanceAnalyzer::profileAudioBuffer(pinkLike, sr, "Pink Buffer Ref", profiledBuf),
           "profileAudioBuffer succeeds on 1s broadband audio");
    expect(profiledBuf.isCustom && profiledBuf.name == "Pink Buffer Ref", "Profiled curve metadata valid");

    // Write temp WAV and run profileAudioFile
    const auto tempWav = juce::File::getSpecialLocation(juce::File::tempDirectory)
                             .getChildFile("apollo_ref_test_" + juce::String(juce::Time::currentTimeMillis()) + ".wav");
    {
        juce::WavAudioFormat wavFormat;
        if (auto outStream = std::unique_ptr<juce::FileOutputStream>(tempWav.createOutputStream()))
        {
            if (auto writer = std::unique_ptr<juce::AudioFormatWriter>(
                    wavFormat.createWriterFor(outStream.get(), sr, 2, 16, {}, 0)))
            {
                outStream.release();
                writer->writeFromAudioSampleBuffer(pinkLike, 0, pinkLike.getNumSamples());
            }
        }
    }

    Audio::TonalTargetCurve profiledFile;
    juce::String errMsg;
    expect(Audio::TonalBalanceAnalyzer::profileAudioFile(tempWav, "Temp WAV Ref", profiledFile, &errMsg),
           "profileAudioFile succeeds on WAV reference file");
    tempWav.deleteFile();

    // 3. Auto-Match EQ suggestions
    const auto builtIns = Audio::TonalTargetLibrary::createBuiltInCurves();
    const auto& modern = builtIns[0];
    auto skewedLive = modern.centerDb;
    // Make low end too quiet (-6 dB) and high end too bright (+6 dB)
    for (int i = 0; i < 10; ++i) skewedLive[static_cast<size_t>(i)] -= 6.0f;
    for (int i = 24; i < 31; ++i) skewedLive[static_cast<size_t>(i)] += 6.0f;

    const std::array<float, 6> eqFreqs {{ 80.0f, 250.0f, 800.0f, 2500.0f, 6000.0f, 12000.0f }};
    const auto gains = Audio::TonalBalanceAnalyzer::computeSuggestedEQGains(skewedLive, modern, eqFreqs, 3.5f);
    expect(gains[0] > 2.0f && gains[0] <= 3.5f, "Auto-Match boosts deficient 80 Hz band safely within +/-3.5 dB");
    expect(gains[5] < -2.0f && gains[5] >= -3.5f, "Auto-Match cuts excessive 12 kHz band safely within +/-3.5 dB");
}

void testWasapiLoopbackLifecycle()
{
    Audio::WasapiLoopbackCapture capture;
    if (!Audio::WasapiLoopbackCapture::isSupportedOnThisPlatform())
        return;

    std::atomic<int> callbacksSeen { 0 };
    const auto t0 = std::chrono::steady_clock::now();
    const bool started = capture.start([&callbacksSeen](const float*, const float*, int n, double) {
        if (n > 0)
            callbacksSeen.fetch_add(1, std::memory_order_relaxed);
    });
    expect(started, "WASAPI loopback start() returns true on Windows");
    std::this_thread::sleep_for(std::chrono::milliseconds(120));
    capture.stop();
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();

    expect(!capture.isRunning(), "WASAPI loopback is not running after stop()");
    expect(elapsedMs < 2000, "WASAPI loopback start+stop completes cleanly without hanging");
}

void testReviewRegressionCases()
{
    constexpr double sr = 48000.0;
    constexpr int numSamples = 24000;

    // 1. Dynamic EQ detects anti-phase wide stereo (no mono-sum cancellation!)
    {
        Audio::TonalBalanceEQProcessor eq;
        eq.prepare(sr, 512);
        eq.setBandType(2, Audio::TonalBalanceEQProcessor::FilterType::Bell);
        eq.setBandFrequency(2, 1000.0f);
        eq.setBandGain(2, 0.0f);
        eq.setBandQ(2, 1.5f);
        eq.setBandDynamicEnabled(2, true);
        eq.setBandThresholdDb(2, -20.0f);
        eq.setBandDynamicRangeDb(2, -6.0f);
        eq.setBandAttackMs(2, 8.0f);
        eq.setBandReleaseMs(2, 60.0f);

        juce::AudioBuffer<float> anti1k(2, numSamples);
        fillSine(anti1k, sr, 1000.0, 0.5f, -0.5f);
        for (int pos = 0; pos < numSamples; pos += 512)
            eq.processBlock(anti1k, pos, std::min(512, numSamples - pos));

        expect(eq.getCurrentDynamicGainDb(2) < -3.0f,
               "Dynamic EQ engages cleanly on loud anti-phase wide stereo signal");

        // 2. Dynamic readback clears immediately when toggled off / bypassed even without processBlock
        eq.setBandDynamicEnabled(2, false);
        expect(std::abs(eq.getCurrentDynamicGainDb(2)) < 1.0e-5f,
               "Disabling Dynamic EQ clears currentDynamicGainDb immediately while stopped");

        // 3. Bypass preview response (ignoreBypass=true preserves static curve while ignoreBypass=false returns 0 dB)
        eq.setBandGain(2, 5.0f);
        eq.setBypassed(true);
        expect(std::abs(eq.getMagnitudeResponseDb(1000.0f, false, false)) < 1.0e-4f,
               "Bypassed getMagnitudeResponseDb(ignoreBypass=false) returns 0 dB");
        expect(std::abs(eq.getMagnitudeResponseDb(1000.0f, false, true) - 5.0f) < 0.25f,
               "Bypassed getMagnitudeResponseDb(ignoreBypass=true) preserves static +5 dB preview");
    }

    // 4. Dynamic LowShelf uses LowPass detector so 40 Hz sub-bass triggers 100 Hz LowShelf
    {
        Audio::TonalBalanceEQProcessor eq;
        eq.prepare(sr, 512);
        eq.setBandType(0, Audio::TonalBalanceEQProcessor::FilterType::LowShelf);
        eq.setBandFrequency(0, 100.0f);
        eq.setBandGain(0, 0.0f);
        eq.setBandDynamicEnabled(0, true);
        eq.setBandThresholdDb(0, -20.0f);
        eq.setBandDynamicRangeDb(0, -6.0f);
        eq.setBandAttackMs(0, 8.0f);

        juce::AudioBuffer<float> sub40(2, numSamples);
        fillSine(sub40, sr, 40.0, 0.5f, 0.5f);
        for (int pos = 0; pos < numSamples; pos += 512)
            eq.processBlock(sub40, pos, std::min(512, numSamples - pos));

        expect(eq.getCurrentDynamicGainDb(0) < -3.0f,
               "Dynamic LowShelf at 100 Hz senses 40 Hz sub-bass via LPF sidechain");
    }

    // 5. Classic 64-band view sees anti-phase stereo & idle polls clear hasSignal (WASAPI pause fix)
    {
        Audio::TonalBalanceAnalyzer an;
        juce::AudioBuffer<float> anti(2, 48000);
        fillSine(anti, sr, 1000.0, 0.4f, -0.4f);
        for (int pos = 0; pos < 48000; pos += 1024)
        {
            const int n = std::min(1024, 48000 - pos);
            an.pushStereoSamples(anti.getReadPointer(0) + pos, anti.getReadPointer(1) + pos, n, sr);
            an.processPendingSamples();
        }

        float maxClassic = 0.0f;
        for (float v : an.getClassicSpectrum01())
            maxClassic = std::max(maxClassic, v);
        expect(maxClassic > 0.5f, "Classic 64-band spectrum detects anti-phase stereo energy");
        expect(an.getMetrics().hasSignal, "hasSignal is true during active playback");

        // Simulate WASAPI loopback pause (zero packets arriving for 30 UI ticks)
        for (int t = 0; t < 30; ++t)
            an.processPendingSamples();
        expect(!an.getMetrics().hasSignal, "Idle polling clears hasSignal after WASAPI playback pause");
    }

    // 6. Sub-bass 1/3-octave fractional bin normalization: white noise must slope ~+3 dB/oct, NOT spike at 20 Hz
    {
        Audio::TonalBalanceAnalyzer an;
        an.setAveragingMode(Audio::TonalBalanceAnalyzer::AveragingMode::Infinite);
        std::mt19937 rng(12345);
        std::uniform_real_distribution<float> whiteDist(-0.35f, 0.35f);
        juce::AudioBuffer<float> whiteBuf(2, 96000); // 2.0s at 48kHz
        for (int i = 0; i < whiteBuf.getNumSamples(); ++i)
        {
            const float s = whiteDist(rng);
            whiteBuf.setSample(0, i, s);
            whiteBuf.setSample(1, i, s);
        }
        for (int pos = 0; pos < whiteBuf.getNumSamples(); pos += 2048)
        {
            const int n = std::min(2048, whiteBuf.getNumSamples() - pos);
            an.pushStereoSamples(whiteBuf.getReadPointer(0) + pos, whiteBuf.getReadPointer(1) + pos, n, sr);
            an.processPendingSamples();
        }
        const auto& fine = an.getFineCurveDb();
        // Band 0 = 20 Hz, Band 6 = 80 Hz (2 octaves higher => white noise should be ~+6 dB higher at 80 Hz than 20 Hz)
        expect(fine[6] > fine[0] + 3.5f,
               "Sub-bass fractional bin normalization prevents artificial 20 Hz boost on white noise");
    }

    // 7. Malformed JSON validation in TonalTargetCurve::fromJson
    {
        Audio::TonalTargetCurve badOut;
        auto* obj = new juce::DynamicObject();
        obj->setProperty("name", "Bad");
        juce::Array<juce::var> badArr;
        for (int i = 0; i < Audio::TonalTargetCurve::numFineBands; ++i)
            badArr.add("not_a_number");
        obj->setProperty("center_db", badArr);
        obj->setProperty("min_db", badArr);
        obj->setProperty("max_db", badArr);
        expect(!Audio::TonalTargetCurve::fromJson(juce::var(obj), badOut),
               "fromJson rejects non-numeric band arrays");
    }

    // 8. Lock-free concurrent producer + consumer reset/discard stress test
    {
        Audio::TonalBalanceAnalyzer an;
        std::atomic<bool> stopFlag { false };
        std::thread producer([&]() {
            std::array<float, 512> buf;
            buf.fill(0.1f);
            while (!stopFlag.load(std::memory_order_relaxed))
                an.pushStereoSamples(buf.data(), buf.data(), 512, sr);
        });
        for (int iter = 0; iter < 100; ++iter)
        {
            an.processPendingSamples();
            if (iter % 10 == 0)
                an.reset();
            else
                an.discardPendingSamples();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        stopFlag.store(true, std::memory_order_relaxed);
        producer.join();
        expect(true, "Concurrent pushStereoSamples + reset/discardPendingSamples completes cleanly");
    }
}
} // namespace

int main()
{
    testTargetLibraryAndBlender();
    testParametricAndDynamicEQ();
    testEnhancedMetering();
    testReferenceCaptureProfilingAndAutoMatch();
    testWasapiLoopbackLifecycle();
    testReviewRegressionCases();

    if (gFailures > 0)
    {
        std::cerr << "TONAL BALANCE TESTS FAILED: " << gFailures << " failure(s)\n";
        return 1;
    }

    std::cout << "ALL TONAL BALANCE SUITE TESTS PASSED\n";
    return 0;
}
