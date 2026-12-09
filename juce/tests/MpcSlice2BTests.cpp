/*
  ==============================================================================

    MpcSlice2BTests.cpp

    Comprehensive headless C++ verification suite for Round 2 Part 2, Slice 2B:
    1. MpcLazyChopSession & manual slice split/boundary editing geometry
    2. MpcPadSampler Chop Editor audition / preview voice & lock-free playhead
    3. AkaiMpcController Live Pad Mute Mode & Lazy Chop LED protocol states
    4. MpcSampleCaptureEngine: Master Resample bar math & exact auto-stop,
       Threshold Auto-Start + pre-roll preservation, leading silence trim,
       24-bit WAV persistence round-trip, URL validation & section formatting
    5. Windows WASAPI Process Loopback activation, app session enumeration,
       and bounded shutdown.

  ==============================================================================
*/

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include "Audio/AudioEngine.h"
#include "Audio/MpcPadSampler.h"
#include "Audio/MpcSampleChopper.h"
#include "Audio/MpcSampleCaptureEngine.h"
#include "Audio/AkaiMpcController.h"
#include "Audio/WasapiLoopbackCapture.h"
#include "UI/Browser/StudioBrowserComponent.h"
#include "UI/Visualization/MpcSampleChopComponent.h"

#include <atomic>
#include <chrono>
#include <cmath>
#include <iostream>
#include <memory>
#include <thread>
#include <vector>

#if JUCE_WINDOWS
  #include <windows.h>
#endif

namespace
{
int gFailures = 0;

void expect(bool condition, const char* expr, int line)
{
    if (!condition)
    {
        std::cerr << "[FAIL] Line " << line << ": " << expr << std::endl;
        ++gFailures;
    }
}

#define EXPECT(cond) expect((cond), #cond, __LINE__)
#define EXPECT_NEAR(a, b, eps) expect(std::abs((double)(a) - (double)(b)) <= (double)(eps), #a " ~= " #b, __LINE__)

std::shared_ptr<mmg::MpcPadSampleData> makeSineSample(int numSamples, double freqHz, double sr = 44100.0)
{
    auto d = std::make_shared<mmg::MpcPadSampleData>();
    d->sampleRate = sr;
    d->lengthInSamples = numSamples;
    d->sampleName = "TestSine";
    d->buffer.setSize(2, numSamples + 4, false, true, false);
    const double inc = juce::MathConstants<double>::twoPi * freqHz / sr;
    for (int i = 0; i < numSamples; ++i)
    {
        const float v = (float)std::sin(inc * (double)i);
        d->buffer.setSample(0, i, v);
        d->buffer.setSample(1, i, v);
    }
    return d;
}

//==============================================================================
void testLazyChopAndManualSliceEditing()
{
    using namespace mmg;

    const double sr = 44100.0;
    const int64_t totalLen = 88200; // 2.0 seconds
    auto sine = makeSineSample((int)totalLen, 220.0, sr);

    // 1. Lazy Chop session: tap dropping, debounce, zero-cross snap, undo, cap at 16
    MpcLazyChopSession session;
    session.reset(totalLen, sr, 16, 25.0f);
    EXPECT(session.isActive());
    EXPECT(session.getNumDroppedSlices() == 0);

    EXPECT(session.recordTap(0, &sine->buffer, true));
    // Double-bounce within 25ms (~1102 samples) must be rejected
    EXPECT(!session.recordTap(400, &sine->buffer, true));
    EXPECT(session.getNumDroppedSlices() == 1);

    // Valid taps spaced > 25ms apart
    EXPECT(session.recordTap(11025, &sine->buffer, true));
    EXPECT(session.recordTap(22050, &sine->buffer, true));
    EXPECT(session.recordTap(44100, &sine->buffer, true));
    EXPECT(session.getNumDroppedSlices() == 4);

    // Undo last tap
    EXPECT(session.undoLastTap());
    EXPECT(session.getNumDroppedSlices() == 3);

    auto built = session.buildSlices();
    EXPECT(built.size() == 3);
    EXPECT(built[0].startSample == 0);
    EXPECT(built[0].endSample == built[1].startSample);
    EXPECT(built[1].endSample == built[2].startSample);
    EXPECT(built[2].endSample == totalLen);

    // Zero-crossing check: snapped slice boundaries should sit very close to 0 amplitude
    const float valAtB1 = std::abs(sine->buffer.getSample(0, (int)built[1].startSample));
    EXPECT(valAtB1 < 0.08f);

    // Cap at 16 slices
    MpcLazyChopSession capSession;
    capSession.reset(totalLen, sr, 16, 10.0f);
    for (int i = 0; i < 20; ++i)
    {
        const bool ok = capSession.recordTap((int64_t)i * 4000, nullptr, false);
        EXPECT(ok == (i < 16));
    }
    EXPECT(capSession.getNumDroppedSlices() == 16);
    EXPECT(capSession.buildSlices().size() == 16);

    // 2. Manual split insertion
    std::vector<MpcChopSlice> manual;
    const int idx1 = MpcSampleChopper::insertManualSplit(manual, 20000, totalLen, 16, nullptr, false);
    EXPECT(idx1 == 1);
    EXPECT(manual.size() == 2);
    EXPECT(manual[0].startSample == 0 && manual[0].endSample == 20000);
    EXPECT(manual[1].startSample == 20000 && manual[1].endSample == totalLen);

    const int idx2 = MpcSampleChopper::insertManualSplit(manual, 50000, totalLen, 16, nullptr, false);
    EXPECT(idx2 == 2);
    EXPECT(manual.size() == 3);
    EXPECT(manual[1].endSample == 50000 && manual[2].startSample == 50000);

    // 3. Move boundary: linked vs unlinked
    MpcSampleChopper::moveSliceBoundary(manual, 1, true, 25000, totalLen, true, nullptr, false);
    EXPECT(manual[1].startSample == 25000);
    EXPECT(manual[0].endSample == 25000); // Contiguous neighbor updated

    MpcSampleChopper::moveSliceBoundary(manual, 1, true, 27000, totalLen, false, nullptr, false);
    EXPECT(manual[1].startSample == 27000);
    EXPECT(manual[0].endSample == 25000); // Independent when linkAdjacent=false

    // Clamping: cannot cross endSample
    MpcSampleChopper::moveSliceBoundary(manual, 1, true, 999999, totalLen, false, nullptr, false);
    EXPECT(manual[1].startSample == manual[1].endSample - 1);
}

//==============================================================================
void testChopPreviewVoiceAndPlayhead()
{
    using namespace mmg;

    auto sample = makeSineSample(8000, 440.0, 48000.0);
    MpcPadSampler sampler;
    sampler.prepareToPlay(48000.0, 512);

    EXPECT(!sampler.isChopPreviewPlaying());
    sampler.startChopPreview(sample, 1000, 3000, false, 1.0f);
    EXPECT(sampler.isChopPreviewPlaying());
    EXPECT(sampler.getChopPreviewSamplePosition() == 1000);

    juce::AudioBuffer<float> out(2, 1500);
    out.clear();
    sampler.renderNextBlock(out, 0, 1000);
    EXPECT(sampler.isChopPreviewPlaying());
    EXPECT_NEAR(sampler.getChopPreviewSamplePosition(), 2000, 2);
    EXPECT(out.getRMSLevel(0, 100, 800) > 0.3f);

    // Render past end (3000): should finish cleanly without looping
    out.clear();
    sampler.renderNextBlock(out, 0, 1500);
    EXPECT(!sampler.isChopPreviewPlaying());

    // Looping preview stays active and wraps around [1000, 2000)
    sampler.startChopPreview(sample, 1000, 2000, true, 0.8f);
    out.clear();
    sampler.renderNextBlock(out, 0, 1500);
    EXPECT(sampler.isChopPreviewPlaying());
    EXPECT(sampler.getChopPreviewSamplePosition() >= 1000 && sampler.getChopPreviewSamplePosition() <= 2000);

    sampler.stopChopPreview();
    EXPECT(!sampler.isChopPreviewPlaying());
}

//==============================================================================
void testPadMuteAndLazyChopHardwareLeds()
{
    using namespace mmg;

    MpcLedSurfaceState state;
    state.selectedPadIndex = 0;
    state.padMuted[2] = true;
    state.padMuted[5] = true;

    // Normal mode: Pad Mute button LED is dim
    EXPECT(AkaiMpcController::computeRestingButtonLedForState(AkaiMpcController::kBtnPadMute, state)
           == AkaiMpcController::kDualLedColor2Dim);

    // Pad Mute mode ON: button LED lights solid red, unmuted pads bright green, muted pads dim red
    state.isPadMuteMode = true;
    EXPECT(AkaiMpcController::computeRestingButtonLedForState(AkaiMpcController::kBtnPadMute, state)
           == AkaiMpcController::kDualLedColor1Full);

    const auto livePad = AkaiMpcController::computeRestingPadRgb(1, state);
    const auto mutedPad = AkaiMpcController::computeRestingPadRgb(2, state);
    EXPECT(livePad.g > 90 && livePad.g > livePad.r * 3);
    EXPECT(mutedPad.r > mutedPad.g * 3 && mutedPad.g < 16);
    EXPECT(livePad != mutedPad);

    // Lazy Chop mode ON: assigned pads cyan, next target amber-white, unassigned dim
    state.isPadMuteMode = false;
    state.isLazyChopMode = true;
    state.selectedPadIndex = 3;
    state.padLazyChopAssigned[0] = true;
    state.padLazyChopAssigned[1] = true;
    state.padLazyChopAssigned[2] = true;

    const auto assignedRgb = AkaiMpcController::computeRestingPadRgb(0, state);
    const auto nextRgb = AkaiMpcController::computeRestingPadRgb(3, state);
    const auto idleRgb = AkaiMpcController::computeRestingPadRgb(8, state);
    EXPECT(assignedRgb.b > 100 && assignedRgb.g > 100);
    EXPECT(nextRgb.r > 100 && nextRgb.g > 70);
    EXPECT(idleRgb.r < 30 && idleRgb.g < 30 && idleRgb.b < 30);
}

//==============================================================================
void testCaptureEngineMasterResampleThresholdAndUrlHelpers()
{
    using namespace mmg;

    // 1. Exact bar resample math
    EXPECT(MpcSampleCaptureEngine::computeBarResampleSampleCount(2, 120.0, 48000.0) == 192000); // 4.0s * 48k
    EXPECT(MpcSampleCaptureEngine::computeBarResampleSampleCount(4, 120.0, 44100.0) == 352800); // 8.0s * 44.1k
    EXPECT(MpcSampleCaptureEngine::computeBarResampleSampleCount(8, 120.0, 48000.0) == 768000); // 16.0s * 48k
    EXPECT(MpcSampleCaptureEngine::computeBarResampleSampleCount(0, 120.0, 48000.0) == 0);
    EXPECT(MpcSampleCaptureEngine::computeBarResampleSampleCount(4, 0.0, 48000.0) == 0);
    // Safety cap at 120s even for ultra-slow BPM + many bars
    EXPECT(MpcSampleCaptureEngine::computeBarResampleSampleCount(64, 40.0, 48000.0)
           == (int64_t)std::llround(MpcSampleCaptureEngine::kMaxCaptureSeconds * 48000.0));

    // 2. URL validation & yt-dlp section formatting (including YouTube query params with '&')
    EXPECT(MpcSampleCaptureEngine::isValidSampleUrl("https://www.youtube.com/watch?v=dQw4w9WgXcQ"));
    EXPECT(MpcSampleCaptureEngine::isValidSampleUrl("https://www.youtube.com/watch?v=dQw4w9WgXcQ&t=45s"));
    EXPECT(MpcSampleCaptureEngine::isValidSampleUrl("https://youtu.be/abc123XYZ_-"));
    EXPECT(MpcSampleCaptureEngine::isValidSampleUrl("http://soundcloud.com/artist/track"));
    EXPECT(!MpcSampleCaptureEngine::isValidSampleUrl(""));
    EXPECT(!MpcSampleCaptureEngine::isValidSampleUrl("file:///C:/Windows/win.ini"));
    EXPECT(!MpcSampleCaptureEngine::isValidSampleUrl("https://youtube.com/watch?v=1;calc.exe"));
    EXPECT(!MpcSampleCaptureEngine::isValidSampleUrl("https://youtube.com/watch?v=1 | cmd"));
    EXPECT(!MpcSampleCaptureEngine::isValidSampleUrl("https://youtube.com/watch?v=1\"foo"));

    EXPECT_NEAR(MpcSampleCaptureEngine::parseTimeToSeconds("0:30"), 30.0, 1e-6);
    EXPECT_NEAR(MpcSampleCaptureEngine::parseTimeToSeconds("1:15"), 75.0, 1e-6);
    EXPECT_NEAR(MpcSampleCaptureEngine::parseTimeToSeconds("45"), 45.0, 1e-6);
    EXPECT(MpcSampleCaptureEngine::formatYtDlpSectionArg(30.0, 60.0) == "*0:30-1:30");

    // 3. Master Resample live streaming + auto-stop + WAV round-trip
    const juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                   .getChildFile("apollo_slice2b_test_captures");
    tempDir.deleteRecursively();
    tempDir.createDirectory();

    MpcSampleCaptureEngine engine;
    engine.setOutputDirectory(tempDir);

    // 2 bars @ 240 BPM @ 10000 Hz = 2.0s = 20000 frames (fast deterministic test!)
    EXPECT(engine.startMasterResample(2, 240.0, 10000.0));
    EXPECT(engine.getState() == MpcCaptureState::RecordingMaster);

    std::vector<float> blockL(512, 0.0f);
    std::vector<float> blockR(512, 0.0f);
    for (int i = 0; i < 512; ++i)
    {
        blockL[(size_t)i] = 0.5f * std::sin(0.1f * (float)i);
        blockR[(size_t)i] = 0.4f * std::cos(0.1f * (float)i);
    }

    for (int b = 0; b < 45; ++b)
        engine.pushMasterAudioBlock(blockL.data(), blockR.data(), 512, 10000.0);

    EXPECT(engine.hasAutoStopReady());
    auto masterRes = engine.stopCapture(false);
    EXPECT(masterRes.success);
    EXPECT(masterRes.sampleData != nullptr);
    EXPECT(masterRes.sampleData->lengthInSamples == 20000);
    EXPECT_NEAR(masterRes.detectedOrHintBpm, 240.0, 1e-3);
    EXPECT(masterRes.savedWavFile.existsAsFile());

    // Decode saved WAV back through MpcPadSampler::decodeSampleFile
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    auto reloaded = MpcPadSampler::decodeSampleFile(masterRes.savedWavFile, fm);
    EXPECT(reloaded != nullptr);
    EXPECT(reloaded->lengthInSamples == 20000);
    EXPECT(reloaded->buffer.getRMSLevel(0, 0, 20000) > 0.25f);

    // 4. Threshold Auto-Start + Pre-Roll preservation
    engine.startSyntheticExternalCaptureForTesting("Spotify", true, 0.2f, 5.0);
    EXPECT(engine.getState() == MpcCaptureState::ArmedWaitingForAudio);

    std::vector<float> quiet(512, 0.01f); // Below 0.2f threshold (goes into pre-roll)
    engine.pushExternalAudioBlock(quiet.data(), quiet.data(), 512, 48000.0);
    EXPECT(engine.getState() == MpcCaptureState::ArmedWaitingForAudio);

    // Triggering burst above 0.2f
    std::vector<float> loud(512, 0.6f);
    engine.pushExternalAudioBlock(loud.data(), loud.data(), 512, 48000.0);
    EXPECT(engine.getState() == MpcCaptureState::RecordingLoopback);

    auto appRes = engine.stopCapture(false);
    EXPECT(appRes.success);
    EXPECT(appRes.sampleData != nullptr);
    // Must contain BOTH the 512 pre-roll samples AND the 512 loud samples = 1024 frames!
    EXPECT(appRes.sampleData->lengthInSamples == 1024);
    EXPECT_NEAR(appRes.sampleData->buffer.getSample(0, 10), 0.01f, 1e-4);
    EXPECT_NEAR(appRes.sampleData->buffer.getSample(0, 600), 0.6f, 1e-4);

    // 5. Auto-trim leading silence helper
    std::vector<float> paddedL(4000, 0.0f);
    std::vector<float> paddedR(4000, 0.0f);
    for (size_t i = 2000; i < 4000; ++i)
    {
        paddedL[i] = 0.5f;
        paddedR[i] = 0.5f;
    }
    auto trimmed = MpcSampleCaptureEngine::buildSampleDataFromCaptured(paddedL, paddedR, 48000.0, "Trimmed", true, 0.01f);
    EXPECT(trimmed != nullptr);
    // 4 ms pre-pad at 48 kHz = 192 samples -> trimmed length ~ 2192 (much shorter than 4000)
    EXPECT(trimmed->lengthInSamples > 2000 && trimmed->lengthInSamples < 2400);

    // 6. Master Resample dynamic sample-rate change recomputes exact bar target without RT realloc
    EXPECT(engine.startMasterResample(2, 240.0, 10000.0)); // Initially 2.0s @ 10k = 20000
    for (int b = 0; b < 55; ++b)
        engine.pushMasterAudioBlock(blockL.data(), blockR.data(), 512, 12000.0); // Actual SR = 12k -> 24000 frames
    EXPECT(engine.hasAutoStopReady());
    auto srChangedRes = engine.stopCapture(false);
    EXPECT(srChangedRes.success);
    EXPECT(srChangedRes.sampleData != nullptr);
    EXPECT(srChangedRes.sampleData->lengthInSamples == 24000);
    EXPECT_NEAR(srChangedRes.sampleData->sampleRate, 12000.0, 1.0);

    tempDir.deleteRecursively();
}

//==============================================================================
void testEndToEndUrlSampleGrabWithStreamingPipeDrain()
{
#if JUCE_WINDOWS
    using namespace mmg;

    // Locate repo .venv Python (relative to build/ApolloMpcSlice2BTests_artefacts/Release)
    auto exeDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    auto repoRoot = exeDir.getParentDirectory().getParentDirectory().getParentDirectory().getParentDirectory();
    auto venvPy = repoRoot.getChildFile(".venv/Scripts/python.exe");
    if (!venvPy.existsAsFile())
    {
        std::cout << "[URL_GRAB] Skipping end-to-end yt-dlp test (.venv Python not found at "
                  << venvPy.getFullPathName() << ")" << std::endl;
        return;
    }

    const juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                   .getChildFile("apollo_slice2b_url_grab_test");
    tempDir.deleteRecursively();
    tempDir.createDirectory();
    const juce::File outDir = tempDir.getChildFile("out");
    outDir.createDirectory();
    const juce::File portFile = tempDir.getChildFile("port.txt");
    const juce::File serverScript = tempDir.getChildFile("serve_audio.py");

    // Local HTTP test server serving a generated 10s 440Hz stereo WAV (no network needed)
    const juce::String pyCode =
        "import http.server, socketserver, wave, struct, math, os, sys\n"
        "d = sys.argv[1]\n"
        "wav_path = os.path.join(d, 'test_loop.wav')\n"
        "sr = 44100\n"
        "with wave.open(wav_path, 'wb') as wf:\n"
        "    wf.setnchannels(2); wf.setsampwidth(2); wf.setframerate(sr)\n"
        "    buf = bytearray()\n"
        "    for i in range(sr * 10):\n"
        "        v = int(14000 * math.sin(2.0 * math.pi * 440.0 * i / sr))\n"
        "        buf += struct.pack('<hh', v, v)\n"
        "    wf.writeframes(buf)\n"
        "class H(http.server.SimpleHTTPRequestHandler):\n"
        "    def __init__(self, *a, **kw): super().__init__(*a, directory=d, **kw)\n"
        "    def log_message(self, *a): pass\n"
        "srv = socketserver.TCPServer(('127.0.0.1', 0), H)\n"
        "with open(os.path.join(d, 'port.txt'), 'w') as f: f.write(str(srv.server_address[1]))\n"
        "srv.serve_forever()\n";
    serverScript.replaceWithText(pyCode);

    juce::ChildProcess serverProc;
    juce::StringArray serverArgs { venvPy.getFullPathName(), serverScript.getFullPathName(), tempDir.getFullPathName() };
    EXPECT(serverProc.start(serverArgs, 0));

    int port = 0;
    for (int i = 0; i < 80; ++i)
    {
        if (portFile.existsAsFile())
        {
            port = portFile.loadFileAsString().trim().getIntValue();
            if (port > 0)
                break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    EXPECT(port > 0);

    if (port > 0)
    {
        MpcSampleCaptureEngine engine;
        engine.setOutputDirectory(outDir);

        std::atomic<bool> done { false };
        MpcCaptureResult captured;
        engine.setCompletionCallback([&](MpcCaptureResult r)
        {
            captured = std::move(r);
            done.store(true, std::memory_order_release);
        });

        juce::AudioFormatManager fm;
        fm.registerBasicFormats();
        const juce::String url = "http://127.0.0.1:" + juce::String(port) + "/test_loop.wav";
        EXPECT(engine.startYouTubeUrlGrab(url, 1.0, 5.0, venvPy.getFullPathName(), fm));

        for (int i = 0; i < 300 && !done.load(std::memory_order_acquire); ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(50));

        EXPECT(done.load(std::memory_order_acquire));
        EXPECT(captured.success);
        EXPECT(captured.sampleData != nullptr);
        if (captured.sampleData != nullptr)
        {
            const double sec = (double)captured.sampleData->lengthInSamples / juce::jmax(1.0, captured.sampleData->sampleRate);
            EXPECT(sec >= 4.0 && sec <= 10.5);
            EXPECT(captured.sampleData->buffer.getRMSLevel(0, 0, captured.sampleData->lengthInSamples) > 0.2f);
            std::cout << "[URL_GRAB] End-to-end yt-dlp + ffmpeg grab succeeded: "
                      << sec << "s (" << captured.savedWavFile.getFileName() << ")" << std::endl;
        }

        // Verify clean bounded cancellation mid-flight
        done.store(false);
        EXPECT(engine.startYouTubeUrlGrab(url, 0.0, 8.0, venvPy.getFullPathName(), fm));
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        const auto t0 = std::chrono::steady_clock::now();
        engine.cancelAll();
        const auto cancelMs = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0).count();
        EXPECT(!engine.isBusy());
        EXPECT(cancelMs < 2500);
        std::cout << "[URL_GRAB] Mid-flight cancelAll completed in " << cancelMs << " ms" << std::endl;
    }

    serverProc.kill();
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    tempDir.deleteRecursively();
#endif
}

//==============================================================================
void testWindowsWasapiProcessLoopbackAndEnumeration()
{
#if JUCE_WINDOWS
    EXPECT(Audio::WasapiLoopbackCapture::isSupportedOnThisPlatform());
    EXPECT(Audio::WasapiLoopbackCapture::isProcessLoopbackSupported());

    // Enumerate desktop audio apps cleanly (must never include our own test process PID)
    const uint32_t selfPid = static_cast<uint32_t>(GetCurrentProcessId());
    const auto apps = Audio::WasapiLoopbackCapture::enumerateAudioApps();
    for (const auto& app : apps)
    {
        EXPECT(app.processId != 0);
        EXPECT(app.processId != selfPid);
        EXPECT(app.displayLabel.isNotEmpty());
    }

    // 1. Process loopback EXCLUDING self PID
    Audio::WasapiLoopbackCapture cap;
    std::atomic<int> callbacks { 0 };
    const bool started = cap.startProcessLoopback(selfPid, false, "System Excl. Self",
        [&callbacks](const float*, const float*, int n, double sr)
        {
            if (n > 0 && sr > 0.0)
                callbacks.fetch_add(1, std::memory_order_relaxed);
        });
    EXPECT(started);

    std::this_thread::sleep_for(std::chrono::milliseconds(140));
    const auto statusWhileRunning = cap.getStatusText();
    const auto t0 = std::chrono::steady_clock::now();
    cap.stop();
    const auto stopMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t0).count();

    EXPECT(!cap.isRunning());
    EXPECT(stopMs < 1000);

    // 2. Process loopback INCLUDING a real target process tree (PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE)
    STARTUPINFOW si {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi {};
    wchar_t cmd[] = L"cmd.exe /c ping -n 4 127.0.0.1 >nul";
    const BOOL childOk = CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    EXPECT(childOk != FALSE);
    juce::String includeStatus;
    if (childOk)
    {
        Audio::WasapiLoopbackCapture includeCap;
        EXPECT(includeCap.startProcessLoopback(static_cast<uint32_t>(pi.dwProcessId), true, "TargetApp",
            [](const float*, const float*, int, double) {}));
        std::this_thread::sleep_for(std::chrono::milliseconds(160));
        includeStatus = includeCap.getStatusText();
        EXPECT(includeCap.isRunning());
        EXPECT(includeStatus.contains("TargetApp"));
        EXPECT(includeStatus.contains("kHz"));
        includeCap.stop();
        EXPECT(!includeCap.isRunning());

        TerminateProcess(pi.hProcess, 0);
        WaitForSingleObject(pi.hProcess, 1000);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }

    // 3. Async WASAPI failure detection: invalid PID must trigger hasAutoStopReady() instead of hanging Armed forever
    mmg::MpcSampleCaptureEngine failEngine;
    EXPECT(failEngine.startAppOrSystemCapture(0xFFFFFFFEu, "InvalidApp", true));
    bool detectedFail = false;
    for (int i = 0; i < 40; ++i)
    {
        if (failEngine.hasAutoStopReady())
        {
            detectedFail = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    EXPECT(detectedFail);
    auto failRes = failEngine.stopCapture(false);
    EXPECT(!failRes.success);
    EXPECT(failRes.errorMessage.isNotEmpty());

    std::cout << "[WASAPI] Process loopback exclude=\"" << statusWhileRunning
              << "\" include=\"" << includeStatus
              << "\" apps=" << apps.size() << " stopMs=" << stopMs << std::endl;
#endif
}

//==============================================================================
void testApplyChopsAuditionHoldDurationMuteAndUserKitsRoundTrip()
{
    using namespace mmg;

    const double sr = 48000.0;
    const int totalLen = 96000; // 2.0 seconds
    auto sample = makeSineSample(totalLen, 330.0, sr);

    const juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                   .getChildFile("apollo_slice2b_userkits_test");
    tempDir.deleteRecursively();
    tempDir.createDirectory();

    const juce::File wavFile = tempDir.getChildFile("yt_source_loop.wav");
    EXPECT(MpcSampleCaptureEngine::writeSampleDataToWav(*sample, wavFile));
    sample->sourceFile = wavFile;
    sample->sampleName = "yt_source_loop";

    MpcPadSampler sampler;
    sampler.prepareToPlay(sr, 512);

    // 1. Pre-mute pad 0 and zero its volume, then applyChopsToPads() -> MUST unmute & restore audible volume!
    sampler.setPadMuted(0, true);
    sampler.setPadVolume(0, 0.0f);
    EXPECT(sampler.isPadMuted(0));

    auto slices = MpcSampleChopper::chopByRegions(totalLen, 4, &sample->buffer, false);
    EXPECT(slices.size() == 4);

    const int assigned = sampler.applyChopsToPads(sample, slices, 0, 1, 0.0f, MpcPadPlayMode::NoteOn);
    EXPECT(assigned == 4);
    EXPECT(!sampler.isPadMuted(0));
    EXPECT(sampler.getPadConfig(0).volume > 0.5f);
    EXPECT(sampler.getPadConfig(0).playMode == MpcPadPlayMode::NoteOn);

    // Immediate audition via triggerPad() produces real audio without arming record, and releasePad() gates it off!
    EXPECT(sampler.triggerPad(0, 0.9f));
    juce::AudioBuffer<float> buf(2, 2048);
    buf.clear();
    sampler.renderNextBlock(buf, 0, 2048);
    EXPECT(buf.getRMSLevel(0, 200, 1600) > 0.25f);

    sampler.releasePad(0);
    // Render past 25ms release (~1200 samples @ 48kHz) -> voice must fade to silence
    buf.clear();
    sampler.renderNextBlock(buf, 0, 2048);
    buf.clear();
    sampler.renderNextBlock(buf, 0, 1024);
    EXPECT(buf.getRMSLevel(0, 0, 1024) < 0.001f);
    EXPECT(sampler.getActiveVoiceCount() == 0);

    // 2. Slice duration calculation (including +12st octave repitch halving duration)
    EXPECT_NEAR(sampler.getPadSliceDurationSeconds(0), 0.5, 0.01);
    sampler.setPadTuneSemitones(0, 12.0f);
    EXPECT_NEAR(sampler.getPadSliceDurationSeconds(0), 0.25, 0.01);
    sampler.setPadTuneSemitones(0, 0.0f);

    // 3. Hold-to-Release recorded duration math
    // Gated / Hold mode: short tap floors at 1/32, mid hold preserves exact length, long hold caps at slice end
    EXPECT_NEAR(MpcPadSampler::computeHeldRecordedDurationBeats(0.01, 0.25, 4.0, true), 1.0 / 32.0, 1e-6);
    EXPECT_NEAR(MpcPadSampler::computeHeldRecordedDurationBeats(1.75, 0.25, 4.0, true), 1.75, 1e-6);
    EXPECT_NEAR(MpcPadSampler::computeHeldRecordedDurationBeats(9.50, 0.25, 4.0, true), 4.0, 1e-6);
    // TrackNote (unlimited maxSliceBeats = 0.0) holds freely
    EXPECT_NEAR(MpcPadSampler::computeHeldRecordedDurationBeats(6.25, 0.25, 0.0, true), 6.25, 1e-6);
    // One-Shot mode: quick tap records minBeats step; hold extends up to slice end
    EXPECT_NEAR(MpcPadSampler::computeHeldRecordedDurationBeats(0.05, 0.25, 4.0, false), 0.25, 1e-6);
    EXPECT_NEAR(MpcPadSampler::computeHeldRecordedDurationBeats(2.50, 0.25, 4.0, false), 2.50, 1e-6);
    EXPECT_NEAR(MpcPadSampler::computeHeldRecordedDurationBeats(7.00, 0.25, 4.0, false), 4.0, 1e-6);

    // 4. isMidiNoteMuted prevents Default Sine fallback on muted pads (including shared MIDI notes!)
    const int pad0Note = sampler.getPadConfig(0).midiNote;
    EXPECT(!sampler.isMidiNoteMuted(pad0Note));
    sampler.setPadMuted(0, true);
    EXPECT(sampler.isMidiNoteMuted(pad0Note));
    EXPECT(!sampler.triggerByMidiNote(pad0Note, 1.0f));
    // If another unmuted custom-sample pad shares the same MIDI note, isMidiNoteMuted returns false so it can still play
    sampler.setPadMidiNote(1, pad0Note);
    EXPECT(!sampler.isMidiNoteMuted(pad0Note));
    // Once both pads on that MIDI note are muted, isMidiNoteMuted returns true -> blocks Default Sine!
    sampler.setPadMuted(1, true);
    EXPECT(sampler.isMidiNoteMuted(pad0Note));
    // Restore clean state before XPM export
    sampler.setPadMuted(0, false);
    sampler.setPadMuted(1, false);
    sampler.setPadMidiNote(1, 38);

    // 5. Save Chopped Kit as reusable User Kit (.xpm + bundled WAV) & scan/reload round-trip!
    const juce::File userKitsDir = tempDir.getChildFile("UserKits");
    const juce::File kitXpm = userKitsDir.getChildFile("MyYouTubeChops").getChildFile("MyYouTubeChops.xpm");
    EXPECT(sampler.exportXpmKit(kitXpm, "MyYouTubeChops", true));
    EXPECT(kitXpm.existsAsFile());

    const auto scanned = MpcPadSampler::scanSavedUserKits(userKitsDir);
    EXPECT(scanned.size() == 1);
    EXPECT(scanned[0].getFileNameWithoutExtension() == "MyYouTubeChops");

    // Delete original source WAV to prove the saved User Kit is 100% self-contained and will NEVER disappear!
    EXPECT(wavFile.deleteFile());
    EXPECT(!wavFile.existsAsFile());

    MpcPadSampler reloadedSampler;
    reloadedSampler.prepareToPlay(sr, 512);
    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    const auto loadRes = reloadedSampler.loadXpmKit(scanned[0], fm);
    EXPECT(loadRes.success);
    EXPECT(loadRes.padsLoaded == 4);
    EXPECT(loadRes.missingSamples == 0);
    EXPECT(reloadedSampler.getPadConfig(0).playMode == MpcPadPlayMode::NoteOn);
    EXPECT(reloadedSampler.getPadConfig(0).muteGroup == 1);
    EXPECT(reloadedSampler.getPadConfig(0).sliceStartSample == slices[0].startSample);
    EXPECT(reloadedSampler.getPadConfig(0).sliceEndSample == slices[0].endSample);
    EXPECT(reloadedSampler.getPadConfig(3).sliceStartSample == slices[3].startSample);
    EXPECT(reloadedSampler.getPadConfig(3).sliceEndSample == slices[3].endSample);
    // Zero-copy shared buffer across all 4 reloaded chops
    EXPECT(reloadedSampler.getPadSampleData(0).get() == reloadedSampler.getPadSampleData(3).get());

    // Reloaded kit auditions cleanly
    EXPECT(reloadedSampler.triggerPad(2, 0.9f));
    buf.clear();
    reloadedSampler.renderNextBlock(buf, 0, 2048);
    EXPECT(buf.getRMSLevel(0, 200, 1600) > 0.25f);

    // 6. Replacing a 16-slice kit with a 4-slice kit from A01 must clear stale trailing pads (A05..A16)
    //    while preserving user QWERTY key bindings!
    auto oldLoop = makeSineSample(totalLen, 660.0, sr);
    oldLoop->sampleName = "OldSixteenSlice";
    auto sixteenSlices = MpcSampleChopper::chopByRegions(totalLen, 16, &oldLoop->buffer, false);
    EXPECT(sampler.applyChopsToPads(oldLoop, sixteenSlices, 0, 1, 0.0f, MpcPadPlayMode::NoteOn) == 16);
    EXPECT(sampler.hasCustomSample(15));
    const int savedKeyPad5 = sampler.getPadConfig(5).keyCode;
    EXPECT(sampler.applyChopsToPads(sample, slices, 0, 1, 0.0f, MpcPadPlayMode::NoteOn) == 4);
    EXPECT(sampler.hasCustomSample(3));
    EXPECT(!sampler.hasCustomSample(4));
    EXPECT(!sampler.hasCustomSample(15));
    EXPECT(sampler.getPadConfig(5).keyCode == savedKeyPad5);

    // 7. In-memory-only sample (no source WAV on disk) MUST still serialize a self-contained WAV during exportXpmKit(..., true)
    auto memOnly = makeSineSample(48000, 520.0, sr);
    memOnly->sampleName = "InMemoryCapture";
    memOnly->sourceFile = juce::File(); // Intentionally no file on disk
    auto memSlices = MpcSampleChopper::chopByRegions(48000, 2, &memOnly->buffer, false);
    MpcPadSampler memSampler;
    memSampler.prepareToPlay(sr, 512);
    EXPECT(memSampler.applyChopsToPads(memOnly, memSlices, 0, 1, 0.0f, MpcPadPlayMode::NoteOn) == 2);
    const juce::File memKitXpm = userKitsDir.getChildFile("MemOnlyKit").getChildFile("MemOnlyKit.xpm");
    EXPECT(memSampler.exportXpmKit(memKitXpm, "MemOnlyKit", true));
    EXPECT(memKitXpm.existsAsFile());

    MpcPadSampler memReloaded;
    memReloaded.prepareToPlay(sr, 512);
    const auto memLoadRes = memReloaded.loadXpmKit(memKitXpm, fm);
    EXPECT(memLoadRes.success);
    EXPECT(memLoadRes.padsLoaded == 2);
    EXPECT(memLoadRes.missingSamples == 0);
    EXPECT(memReloaded.triggerPad(0, 0.9f));
    buf.clear();
    memReloaded.renderNextBlock(buf, 0, 2048);
    EXPECT(buf.getRMSLevel(0, 200, 1600) > 0.25f);

    tempDir.deleteRecursively();
}

//==============================================================================
void testAudioEngineSampleTrackPadMuteAuditionAndHoldDsp()
{
    using namespace mmg;

    const double sr = 48000.0;
    const int blockSize = 512;

    AudioEngine engine;
    engine.prepareToPlay(blockSize, sr);

    auto renderRms = [&](int numBlocks) -> float
    {
        juce::AudioBuffer<float> buf(2, blockSize);
        juce::AudioSourceChannelInfo info(&buf, 0, blockSize);
        float maxRms = 0.0f;
        for (int b = 0; b < numBlocks; ++b)
        {
            buf.clear();
            engine.getNextAudioBlock(info);
            maxRms = juce::jmax(maxRms, buf.getRMSLevel(0, 0, blockSize));
        }
        return maxRms;
    };

    // Load 4 chopped Hold-mode slices onto A01..A04
    auto sample = makeSineSample(96000, 440.0, sr);
    sample->sampleName = "EngineChopTest";
    auto slices = MpcSampleChopper::chopByRegions(96000, 4, &sample->buffer, false);
    EXPECT(engine.getMpcPadSampler().applyChopsToPads(sample, slices, 0, 1, 0.0f, MpcPadPlayMode::NoteOn) == 4);

    // 1. Auditioning with transport STOPPED and recordingArmed == false MUST produce real audio
    //    even on Mono + Choke-Group G1 chopped pads (regression: triggerMpcPad must NEVER choke itself!),
    //    cross-pad Choke G1 cuts Pad 0 cleanly when Pad 1 hits, and releaseMpcPad() gates Hold mode off!
    EXPECT(!engine.isPlaying());
    EXPECT(!engine.isRecordingArmed());
    engine.triggerMpcPad(0, 0.9f, 0, false);
    EXPECT(renderRms(4) > 0.15f);
    EXPECT(engine.getMpcPadSampler().getActiveVoiceCount() == 1);

    // Hit Pad 1 (also Choke G1, Mono): must choke Pad 0 AND still play Pad 1 at full volume!
    engine.triggerMpcPad(1, 0.9f, 0, false);
    EXPECT(renderRms(4) > 0.15f);
    EXPECT(engine.getMpcPadSampler().getActiveVoiceCount() == 1);

    engine.releaseMpcPad(1, 0);
    (void)renderRms(6); // Let 25ms release complete (~1200 samples < 3072)
    EXPECT(renderRms(2) < 0.001f);
    EXPECT(engine.getMpcPadSampler().getActiveVoiceCount() == 0);

    // 2. AudioEngine::loadTrackInstrument(ch, "mpc_pads") MUST enable MpcSampleTrack & return true
    //    (prevents Regenerate / syncTrackAudioFromProjectState() from reverting to Default Sine!)
    EXPECT(engine.loadTrackInstrument(1, "mpc_pads"));
    EXPECT(engine.isTrackMpcSampleOnly(1));
    engine.setMpcPadPlaybackTrack(1);
    engine.setMpcPadMidiTrack(1);

    // 3. Unmapped MIDI note on MPC Sample Track -> EXACT ZERO Default Sine bleed!
    MidiPlayerListener& midiSink = engine;
    midiSink.midiNoteOn(1, 72, 0.95f); // Note 72 has no pad mapped
    EXPECT(renderRms(4) == 0.0f);
    midiSink.midiNoteOff(1, 72);

    // 4. Sequenced Hold-mode note on Sample Track plays while held and stops on midiNoteOff
    const int pad0Note = engine.getMpcPadSampler().getPadConfig(0).midiNote;
    midiSink.midiNoteOn(1, pad0Note, 0.9f);
    EXPECT(renderRms(4) > 0.15f);
    midiSink.midiNoteOff(1, pad0Note);
    (void)renderRms(6);
    EXPECT(renderRms(2) < 0.001f);

    // 5. Per-Track Pad Mute on Sample Track (Track 1) -> EXACT ZERO Default Sine bleed,
    //    AND assigning the same chopped samples to Track 3 (index 2) MUST preserve Track 1's Pad Mute
    //    while Track 3 plays unmuted!
    engine.setMpcPadMuted(0, true); // Mutes Pad 0 on active Track 1
    midiSink.midiNoteOn(1, pad0Note, 0.95f);
    EXPECT(renderRms(4) == 0.0f);
    engine.playNote(1, pad0Note, 0.95f, 0.1f);
    EXPECT(renderRms(4) == 0.0f);
    engine.playNote(1, 72, 0.95f, 0.1f);
    EXPECT(renderRms(4) == 0.0f);

    // Assign same chopped sample to Track 3 (index 2)
    EXPECT(engine.loadTrackInstrument(2, "mpc_pads"));
    engine.setMpcPadMidiTrack(2);
    engine.setMpcPadPlaybackTrack(2);
    EXPECT(engine.getMpcPadSampler().applyChopsToPads(sample, slices, 0, 1, 0.0f, MpcPadPlayMode::NoteOn) == 4);

    // Track 1 MUST still have Pad 0 muted; Track 3 MUST be unmuted and audible!
    EXPECT(engine.isMpcPadMutedForTrack(1, 0));
    EXPECT(!engine.isMpcPadMutedForTrack(2, 0));
    midiSink.midiNoteOn(1, pad0Note, 0.95f);
    EXPECT(renderRms(4) == 0.0f);
    midiSink.midiNoteOn(2, pad0Note, 0.95f);
    EXPECT(renderRms(4) > 0.15f);
    midiSink.midiNoteOff(2, pad0Note);
    (void)renderRms(6);

    // 6. Pad Mute on a Default Sine track (channel 0, NOT promoted to mpc_pads) when kitTrack == 0 ->
    //    MUST NOT fall through to Default Sine!
    EXPECT(!engine.isTrackMpcSampleOnly(0));
    engine.setMpcPadPlaybackTrack(0);
    engine.setMpcPadMidiTrack(0);
    engine.setMpcPadMuted(0, true); // Mute Pad 0 on Track 0
    midiSink.midiNoteOn(0, pad0Note, 0.95f);
    EXPECT(renderRms(4) == 0.0f);
    engine.playNote(0, pad0Note, 0.95f, 0.1f);
    EXPECT(renderRms(4) == 0.0f);

    // 7. TrackNote Pad Mute when kitTrack == -1 (no custom WAV kit bound) on active track ->
    //    MUST suppress sequenced TrackNote AND immediately choke ringing TrackNote when muted live!
    engine.setMpcPadMuted(0, false);
    engine.getMpcPadSampler().clearAllCustomSamples();
    engine.setMpcPadPlaybackTrack(-1);
    engine.setMpcPadMidiTrack(0);

    // Trigger TrackNote synth on channel 0 -> must sound
    midiSink.midiNoteOn(0, pad0Note, 0.9f);
    EXPECT(renderRms(4) > 0.02f);
    // Mute Pad 0 live -> must immediately choke the ringing TrackNote synth!
    engine.setMpcPadMuted(0, true);
    (void)renderRms(24); // Allow default synth release envelope to finish
    EXPECT(renderRms(2) < 0.001f);
    // Subsequent sequenced note for muted Pad 0 on channel 0 -> EXACT ZERO!
    midiSink.midiNoteOn(0, pad0Note, 0.95f);
    EXPECT(renderRms(4) == 0.0f);

    engine.stopAllLiveNotes();
}

//==============================================================================
// Slice 18C Gates: G18C-1, G18C-2, G18C-3, G18C-5
//==============================================================================

double estimateZeroCrossingFreqHz(const juce::AudioBuffer<float>& buf, int numSamples, double sr)
{
    if (numSamples < 64 || sr <= 0.0 || buf.getNumChannels() < 1)
        return 0.0;
    const float* ch = buf.getReadPointer(0);
    const int startIdx = numSamples / 10;
    const int endIdx = (numSamples * 9) / 10;
    int crossings = 0;
    for (int i = startIdx + 1; i < endIdx; ++i)
    {
        if (ch[i - 1] <= 0.0f && ch[i] > 0.0f)
            ++crossings;
    }
    const double elapsedSec = static_cast<double>(endIdx - startIdx) / sr;
    return (elapsedSec > 0.0) ? (static_cast<double>(crossings) / elapsedSec) : 0.0;
}

void testSlice18C_G1_UrlTimestampAndSectionFormatting()
{
    using namespace mmg;

    // 1. URL timestamp extraction across all supported formats
    EXPECT_NEAR(MpcSampleCaptureEngine::extractUrlStartSeconds("https://www.youtube.com/watch?v=dQw4w9WgXcQ&t=75"), 75.0, 1e-6);
    EXPECT_NEAR(MpcSampleCaptureEngine::extractUrlStartSeconds("https://youtu.be/dQw4w9WgXcQ?t=75"), 75.0, 1e-6);
    EXPECT_NEAR(MpcSampleCaptureEngine::extractUrlStartSeconds("https://www.youtube.com/watch?v=dQw4w9WgXcQ&t=1m15s"), 75.0, 1e-6);
    EXPECT_NEAR(MpcSampleCaptureEngine::extractUrlStartSeconds("https://www.youtube.com/watch?v=dQw4w9WgXcQ&t=1h02m03s"), 3723.0, 1e-6);
    EXPECT_NEAR(MpcSampleCaptureEngine::extractUrlStartSeconds("https://www.youtube.com/shorts/Fna_LG8sMNQ?t=12"), 12.0, 1e-6);
    EXPECT_NEAR(MpcSampleCaptureEngine::extractUrlStartSeconds("https://youtu.be/abc123?start=24"), 24.0, 1e-6);
    EXPECT_NEAR(MpcSampleCaptureEngine::extractUrlStartSeconds("https://www.youtube.com/watch?v=x#t=0:45"), 45.0, 1e-6);
    EXPECT_NEAR(MpcSampleCaptureEngine::extractUrlStartSeconds("https://www.youtube.com/watch?v=x&t=12.5s"), 12.5, 1e-6);

    // Reject invalid / negative / missing timestamp strings
    EXPECT_NEAR(MpcSampleCaptureEngine::extractUrlStartSeconds(""), 0.0, 1e-6);
    EXPECT_NEAR(MpcSampleCaptureEngine::extractUrlStartSeconds("not_a_url"), 0.0, 1e-6);
    EXPECT_NEAR(MpcSampleCaptureEngine::extractUrlStartSeconds("https://www.youtube.com/watch?v=x"), 0.0, 1e-6);
    EXPECT_NEAR(MpcSampleCaptureEngine::extractUrlStartSeconds("https://youtu.be/x?t=-10"), 0.0, 1e-6);
    EXPECT_NEAR(MpcSampleCaptureEngine::extractUrlStartSeconds("https://youtu.be/x?t=abc"), 0.0, 1e-6);
    EXPECT_NEAR(MpcSampleCaptureEngine::extractUrlStartSeconds("https://youtu.be/x?t=12xyz"), 0.0, 1e-6);
    EXPECT_NEAR(MpcSampleCaptureEngine::extractUrlStartSeconds("https://youtu.be/x?start=-5"), 0.0, 1e-6);

    // 2. Section arg formatting: fractional seconds, >= 1h H:MM:SS, and 2.0s minimum duration
    EXPECT(MpcSampleCaptureEngine::formatYtDlpSectionArg(12.5, 4.5) == "*0:12.5-0:17");
    EXPECT(MpcSampleCaptureEngine::formatYtDlpSectionArg(3910.0, 30.0) == "*1:05:10-1:05:40");
    EXPECT(MpcSampleCaptureEngine::formatYtDlpSectionArg(10.0, 0.5) == "*0:10-0:12");
    EXPECT(MpcSampleCaptureEngine::formatYtDlpSectionArg(30.0, 60.0) == "*0:30-1:30");

    std::cout << "[G18C-1] URL timestamp & section formatting checks passed" << std::endl;
}

void testSlice18C_G2_AccurateSectionGrabAndFallbackTrim()
{
    using namespace mmg;

    const juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                                   .getChildFile("apollo_slice18c_g2_test");
    tempDir.deleteRecursively();
    tempDir.createDirectory();

    // Generate 10.0s stereo two-tone WAV: 220 Hz in [0..3s), 880 Hz in [3..10s]
    const double sr = 44100.0;
    const int totalSamples = static_cast<int>(sr * 10.0);
    const int splitSample = static_cast<int>(sr * 3.0);
    auto twoTone = std::make_shared<MpcPadSampleData>();
    twoTone->sampleRate = sr;
    twoTone->lengthInSamples = totalSamples;
    twoTone->sampleName = "two_tone_10s";
    twoTone->buffer.setSize(2, totalSamples + 4, false, true, false);
    for (int i = 0; i < totalSamples; ++i)
    {
        const double freq = (i < splitSample) ? 220.0 : 880.0;
        const float v = 0.55f * static_cast<float>(std::sin(juce::MathConstants<double>::twoPi * freq * (double)i / sr));
        twoTone->buffer.setSample(0, i, v);
        twoTone->buffer.setSample(1, i, v);
    }

    // Part A: Pure C++ fallback trim helper (trimAudioFileToRange)
    const juce::File trimWav = tempDir.getChildFile("fallback_source.wav");
    EXPECT(MpcSampleCaptureEngine::writeSampleDataToWav(*twoTone, trimWav));

    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    juce::String trimErr;
    auto trimmed = MpcSampleCaptureEngine::trimAudioFileToRange(trimWav, 4.0, 3.0, fm, &trimErr);
    EXPECT(trimmed != nullptr);
    EXPECT(trimErr.isEmpty());
    if (trimmed != nullptr)
    {
        const double trimmedSec = static_cast<double>(trimmed->lengthInSamples) / juce::jmax(1.0, trimmed->sampleRate);
        EXPECT_NEAR(trimmedSec, 3.0, 0.15);
        const double freqHz = estimateZeroCrossingFreqHz(trimmed->buffer, trimmed->lengthInSamples, trimmed->sampleRate);
        EXPECT_NEAR(freqHz, 880.0, 45.0);

        // Verify rewritten WAV on disk is ALSO accurately trimmed to 3.0s @ 880 Hz
        auto diskReloaded = MpcPadSampler::decodeSampleFile(trimWav, fm, MpcSampleCaptureEngine::kMaxCaptureSeconds);
        EXPECT(diskReloaded != nullptr);
        if (diskReloaded != nullptr)
        {
            const double diskSec = static_cast<double>(diskReloaded->lengthInSamples) / juce::jmax(1.0, diskReloaded->sampleRate);
            EXPECT_NEAR(diskSec, 3.0, 0.15);
            const double diskFreqHz = estimateZeroCrossingFreqHz(diskReloaded->buffer, diskReloaded->lengthInSamples, diskReloaded->sampleRate);
            EXPECT_NEAR(diskFreqHz, 880.0, 45.0);
        }
    }

    // Out-of-bounds start time must cleanly fail with diagnostic error
    juce::String oobErr;
    auto oobRes = MpcSampleCaptureEngine::trimAudioFileToRange(trimWav, 15.0, 3.0, fm, &oobErr);
    EXPECT(oobRes == nullptr);
    EXPECT(oobErr.isNotEmpty());

#if JUCE_WINDOWS
    // Part B: End-to-end startYouTubeUrlGrab against local HTTP 10s two-tone WAV requesting [4.0s, +3.0s]
    auto exeDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    auto repoRoot = exeDir.getParentDirectory().getParentDirectory().getParentDirectory().getParentDirectory();
    auto venvPy = repoRoot.getChildFile(".venv/Scripts/python.exe");
    if (venvPy.existsAsFile())
    {
        const juce::File serveDir = tempDir.getChildFile("http");
        serveDir.createDirectory();
        const juce::File outDir = tempDir.getChildFile("out");
        outDir.createDirectory();
        const juce::File servedWav = serveDir.getChildFile("two_tone.wav");
        EXPECT(MpcSampleCaptureEngine::writeSampleDataToWav(*twoTone, servedWav));

        const juce::File portFile = serveDir.getChildFile("port.txt");
        const juce::File serverScript = serveDir.getChildFile("serve.py");
        const juce::String pyCode =
            "import http.server, os, sys\n"
            "d = sys.argv[1]\n"
            "wav_path = os.path.join(d, 'two_tone.wav')\n"
            "class H(http.server.BaseHTTPRequestHandler):\n"
            "    protocol_version = 'HTTP/1.1'\n"
            "    def do_HEAD(self):\n"
            "        sz = os.path.getsize(wav_path)\n"
            "        self.send_response(200)\n"
            "        self.send_header('Content-Type', 'audio/wav')\n"
            "        self.send_header('Content-Length', str(sz))\n"
            "        self.send_header('Accept-Ranges', 'bytes')\n"
            "        self.send_header('Connection', 'close')\n"
            "        self.end_headers()\n"
            "    def do_GET(self):\n"
            "        sz = os.path.getsize(wav_path)\n"
            "        rng = self.headers.get('Range')\n"
            "        start, end, status = 0, sz - 1, 200\n"
            "        if rng and rng.startswith('bytes='):\n"
            "            parts = rng[6:].split(',')[0].split('-')\n"
            "            if parts[0]: start = int(parts[0])\n"
            "            if len(parts) > 1 and parts[1]: end = min(sz - 1, int(parts[1]))\n"
            "            status = 206\n"
            "        length = max(0, end - start + 1)\n"
            "        self.send_response(status)\n"
            "        self.send_header('Content-Type', 'audio/wav')\n"
            "        self.send_header('Accept-Ranges', 'bytes')\n"
            "        if status == 206:\n"
            "            self.send_header('Content-Range', f'bytes {start}-{end}/{sz}')\n"
            "        self.send_header('Content-Length', str(length))\n"
            "        self.send_header('Connection', 'close')\n"
            "        self.end_headers()\n"
            "        with open(wav_path, 'rb') as f:\n"
            "            f.seek(start)\n"
            "            rem = length\n"
            "            while rem > 0:\n"
            "                chunk = f.read(min(65536, rem))\n"
            "                if not chunk: break\n"
            "                try: self.wfile.write(chunk)\n"
            "                except OSError: break\n"
            "                rem -= len(chunk)\n"
            "    def log_message(self, *a): pass\n"
            "srv = http.server.ThreadingHTTPServer(('127.0.0.1', 0), H)\n"
            "with open(os.path.join(d, 'port.txt'), 'w') as f: f.write(str(srv.server_address[1]))\n"
            "srv.serve_forever()\n";
        serverScript.replaceWithText(pyCode);

        juce::ChildProcess serverProc;
        juce::StringArray serverArgs { venvPy.getFullPathName(), serverScript.getFullPathName(), serveDir.getFullPathName() };
        EXPECT(serverProc.start(serverArgs, 0));

        int port = 0;
        for (int i = 0; i < 80; ++i)
        {
            if (portFile.existsAsFile())
            {
                port = portFile.loadFileAsString().trim().getIntValue();
                if (port > 0)
                    break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        EXPECT(port > 0);

        if (port > 0)
        {
            MpcSampleCaptureEngine engine;
            engine.setOutputDirectory(outDir);

            std::atomic<bool> done { false };
            MpcCaptureResult captured;
            engine.setCompletionCallback([&](MpcCaptureResult r)
            {
                captured = std::move(r);
                done.store(true, std::memory_order_release);
            });

            const juce::String url = "http://127.0.0.1:" + juce::String(port) + "/two_tone.wav";
            EXPECT(engine.startYouTubeUrlGrab(url, 4.0, 3.0, venvPy.getFullPathName(), fm));

            for (int i = 0; i < 300 && !done.load(std::memory_order_acquire); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(50));

            EXPECT(done.load(std::memory_order_acquire));
            EXPECT(captured.success);
            EXPECT(captured.sampleData != nullptr);
            if (captured.sampleData != nullptr)
            {
                const double sec = static_cast<double>(captured.sampleData->lengthInSamples)
                                 / juce::jmax(1.0, captured.sampleData->sampleRate);
                EXPECT_NEAR(sec, 3.0, 0.25);
                const double freqHz = estimateZeroCrossingFreqHz(captured.sampleData->buffer,
                                                                 captured.sampleData->lengthInSamples,
                                                                 captured.sampleData->sampleRate);
                EXPECT_NEAR(freqHz, 880.0, 60.0);
                std::cout << "[G18C-2] E2E local HTTP section grab: " << sec << "s @ " << freqHz << " Hz" << std::endl;
            }
        }

        serverProc.kill();
        std::this_thread::sleep_for(std::chrono::milliseconds(80));
    }
#endif

    tempDir.deleteRecursively();
}

void testSlice18C_G3_BrowserMediaProbeAndInOutSelection()
{
    StudioBrowserComponent browser;
    browser.setSize(960, 640);
    browser.resized();

    // In/Out mark buttons visible on Web, hidden on Sandbox
    EXPECT(browser.areSamplerMarkButtonsVisible());
    browser.setSubTab(StudioBrowserComponent::SubTab::Sandbox);
    EXPECT(!browser.areSamplerMarkButtonsVisible());
    browser.setSubTab(StudioBrowserComponent::SubTab::Web);
    EXPECT(browser.areSamplerMarkButtonsVisible());

    StudioBrowserComponent::SamplerCaptureSelection lastSel;
    juce::String lastLegacyUrl;
    int selCount = 0;
    int legacyCount = 0;
    browser.onSendSelectionToSamplerRequested = [&](const StudioBrowserComponent::SamplerCaptureSelection& s)
    {
        lastSel = s;
        ++selCount;
    };
    browser.onSendToSamplerRequested = [&](const juce::String& url)
    {
        lastLegacyUrl = url;
        ++legacyCount;
    };

    // (a) Live playback time at 12.4s of a 25.0s YouTube Short -> start=12.4, dur=12.6 (capped to remaining)
    browser.injectMediaProbeJsonForTest(
        R"({"href":"https://www.youtube.com/shorts/Fna_LG8sMNQ","hasVideo":true,"currentTime":12.4,"duration":25.0,"paused":false})");
    browser.triggerSendToSamplerForTest();
    EXPECT(selCount == 1);
    EXPECT(legacyCount == 1);
    EXPECT(lastSel.url == "https://www.youtube.com/shorts/Fna_LG8sMNQ");
    EXPECT(lastLegacyUrl == lastSel.url);
    EXPECT_NEAR(lastSel.startSeconds, 12.4, 0.1);
    EXPECT_NEAR(lastSel.durationSeconds, 12.6, 0.1);
    EXPECT(lastSel.hasExplicitStart);
    EXPECT_NEAR(lastSel.videoDurationSeconds, 25.0, 0.1);

    // (b) Mark In @ 5.0s + Mark Out @ 13.0s -> emits [5.0, 8.0]
    browser.injectMediaProbeJsonForTest(
        R"({"href":"https://www.youtube.com/shorts/Fna_LG8sMNQ","hasVideo":true,"currentTime":5.0,"duration":25.0,"paused":false})");
    browser.triggerMarkInForTest();
    EXPECT(browser.hasMarkedInPoint());
    EXPECT(browser.getMarkInButtonText() == "In 0:05");

    browser.injectMediaProbeJsonForTest(
        R"({"href":"https://www.youtube.com/shorts/Fna_LG8sMNQ","hasVideo":true,"currentTime":13.0,"duration":25.0,"paused":false})");
    browser.triggerMarkOutForTest();
    EXPECT(browser.hasMarkedOutPoint());
    EXPECT(browser.getMarkOutButtonText() == "Out 0:13");

    browser.triggerSendToSamplerForTest();
    EXPECT(selCount == 2);
    EXPECT_NEAR(lastSel.startSeconds, 5.0, 0.05);
    EXPECT_NEAR(lastSel.durationSeconds, 8.0, 0.05);
    EXPECT(lastSel.hasExplicitStart && lastSel.hasExplicitDuration);

    // (c) Navigating to a new Shorts URL auto-clears In/Out marks
    browser.injectMediaProbeJsonForTest(
        R"({"href":"https://www.youtube.com/shorts/NEXT_SHORT_42","hasVideo":true,"currentTime":0.2,"duration":18.0,"paused":false})");
    EXPECT(!browser.hasMarkedInPoint());
    EXPECT(!browser.hasMarkedOutPoint());
    EXPECT(browser.getMarkInButtonText() == "In");
    EXPECT(browser.getMarkOutButtonText() == "Out");
    const auto nextShortSel = browser.resolveCurrentSamplerSelection();
    EXPECT(nextShortSel.url == "https://www.youtube.com/shorts/NEXT_SHORT_42");
    EXPECT_NEAR(nextShortSel.startSeconds, 0.0, 0.05);
    EXPECT_NEAR(nextShortSel.durationSeconds, 18.0, 0.05);

    // (d) Non-video page falls back to URL ?t= / &t= query param
    browser.injectMediaProbeJsonForTest(
        R"({"href":"https://www.youtube.com/watch?v=abc123XYZ&t=1m15s","hasVideo":false,"currentTime":0.0,"duration":0.0,"paused":true})");
    const auto urlParamSel = browser.resolveCurrentSamplerSelection();
    EXPECT_NEAR(urlParamSel.startSeconds, 75.0, 0.05);
    EXPECT_NEAR(urlParamSel.durationSeconds, 30.0, 0.05);
    EXPECT(urlParamSel.hasExplicitStart);

    std::cout << "[G18C-3] Browser media probe & In/Out selection resolution passed" << std::endl;
}

void testSlice18C_G5_ChopComponentLayoutZeroClipAndOverlap()
{
    mmg::AudioEngine engine;
    MpcSampleChopComponent chop(engine, nullptr);

    int syncClicks = 0;
    chop.onRequestBrowserSync = [&]() { ++syncClicks; };

    chop.prefillYouTubeSection("https://www.youtube.com/shorts/Fna_LG8sMNQ", 12.4, 8.0, 25.0);
    EXPECT(chop.getActiveCaptureTab() == MpcSampleChopComponent::CaptureTab::YouTubeUrl);
    EXPECT(chop.getYouTubeUrlText() == "https://www.youtube.com/shorts/Fna_LG8sMNQ");
    EXPECT(chop.getYouTubeStartText() == "0:12.4");
    EXPECT(chop.getYouTubeEndText() == "0:20.4");
    EXPECT_NEAR(chop.getYouTubeDurationSeconds(), 8.0, 0.1);

    chop.triggerYouTubeSyncButtonForTest();
    EXPECT(syncClicks == 1);

    // Verify zero text clipping (including "1 Whole", "Del Slice", "No-Click", "Discard") &
    // zero pairwise overlap across docked narrow (268/310/350px) and wide (640/900px) widths
    const int widths[] = { 268, 310, 350, 640, 900 };
    for (int w : widths)
    {
        chop.setBounds(0, 0, w, 460);
        chop.resized();
        EXPECT(chop.hasCleanYouTubeAndWaveBarLayoutForTest());
    }

    std::cout << "[G18C-5] Chop Editor zero-clipping & zero-overlap layout gate passed (268..900px)" << std::endl;
}

} // namespace

int main()
{
    juce::ScopedJuceInitialiser_GUI juceInit;

    testLazyChopAndManualSliceEditing();
    testChopPreviewVoiceAndPlayhead();
    testPadMuteAndLazyChopHardwareLeds();
    testCaptureEngineMasterResampleThresholdAndUrlHelpers();
    testEndToEndUrlSampleGrabWithStreamingPipeDrain();
    testWindowsWasapiProcessLoopbackAndEnumeration();
    testApplyChopsAuditionHoldDurationMuteAndUserKitsRoundTrip();
    testAudioEngineSampleTrackPadMuteAuditionAndHoldDsp();
    testSlice18C_G1_UrlTimestampAndSectionFormatting();
    testSlice18C_G2_AccurateSectionGrabAndFallbackTrim();
    testSlice18C_G3_BrowserMediaProbeAndInOutSelection();
    testSlice18C_G5_ChopComponentLayoutZeroClipAndOverlap();

    if (gFailures > 0)
    {
        std::cerr << gFailures << " SLICE 2B TEST(S) FAILED!" << std::endl;
        return 1;
    }

    std::cout << "ALL SLICE 2B SAMPLE CHOP / LAZY CHOP / PAD MUTE / LIVE SAMPLING TESTS PASSED" << std::endl;
    return 0;
}
