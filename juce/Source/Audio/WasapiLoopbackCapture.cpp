/*
  ==============================================================================

    WasapiLoopbackCapture.cpp

    Native Windows WASAPI loopback implementation for profiling external audio
    sources (Spotify, YouTube, browser, etc.) directly into Apollo.

  ==============================================================================
*/

#include "WasapiLoopbackCapture.h"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <vector>

#if JUCE_WINDOWS
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <windows.h>
  #include <mmdeviceapi.h>
  #include <audioclient.h>
  #include <mmreg.h>
  #include <ksmedia.h>
#endif

namespace Audio
{

WasapiLoopbackCapture::~WasapiLoopbackCapture()
{
    stop();
}

bool WasapiLoopbackCapture::isSupportedOnThisPlatform() noexcept
{
#if JUCE_WINDOWS
    return true;
#else
    return false;
#endif
}

juce::String WasapiLoopbackCapture::getStatusText() const
{
    std::lock_guard<std::mutex> lock(statusMutex);
    return statusText;
}

juce::String WasapiLoopbackCapture::getLastError() const
{
    std::lock_guard<std::mutex> lock(statusMutex);
    return lastError;
}

void WasapiLoopbackCapture::setStatus(const juce::String& status, const juce::String& error)
{
    std::lock_guard<std::mutex> lock(statusMutex);
    statusText = status;
    lastError = error;
}

bool WasapiLoopbackCapture::start(SampleCallback callback)
{
    stop();

    if (!callback)
    {
        setStatus("Error", "No sample callback provided");
        return false;
    }

#if !JUCE_WINDOWS
    setStatus("Unavailable", "System audio loopback is only supported on Windows.");
    return false;
#else
    stopRequested.store(false, std::memory_order_relaxed);
    running.store(true, std::memory_order_relaxed);
    setStatus("Starting system loopback...", {});

    captureThread = std::thread([this, cb = std::move(callback)]() mutable {
        captureThreadMain(std::move(cb));
    });
    return true;
#endif
}

void WasapiLoopbackCapture::stop()
{
    stopRequested.store(true, std::memory_order_relaxed);
    if (captureThread.joinable())
        captureThread.join();
    running.store(false, std::memory_order_relaxed);
    setStatus("Idle", {});
}

void WasapiLoopbackCapture::captureThreadMain(SampleCallback callback)
{
#if JUCE_WINDOWS
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool shouldUninitCom = SUCCEEDED(comHr);

    IMMDeviceEnumerator* enumerator = nullptr;
    IMMDevice* device = nullptr;
    IAudioClient* audioClient = nullptr;
    IAudioCaptureClient* captureClient = nullptr;
    WAVEFORMATEX* mixFormat = nullptr;
    bool clientStarted = false;

    auto cleanup = [&]() {
        if (clientStarted && audioClient != nullptr)
            audioClient->Stop();
        if (captureClient != nullptr)
        {
            captureClient->Release();
            captureClient = nullptr;
        }
        if (audioClient != nullptr)
        {
            audioClient->Release();
            audioClient = nullptr;
        }
        if (mixFormat != nullptr)
        {
            CoTaskMemFree(mixFormat);
            mixFormat = nullptr;
        }
        if (device != nullptr)
        {
            device->Release();
            device = nullptr;
        }
        if (enumerator != nullptr)
        {
            enumerator->Release();
            enumerator = nullptr;
        }
        if (shouldUninitCom)
            CoUninitialize();
        running.store(false, std::memory_order_relaxed);
    };

    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator),
                                  nullptr,
                                  CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator),
                                  reinterpret_cast<void**>(&enumerator));
    if (FAILED(hr) || enumerator == nullptr)
    {
        setStatus("Loopback unavailable", "Failed to create MMDeviceEnumerator.");
        cleanup();
        return;
    }

    hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
    if (FAILED(hr) || device == nullptr)
    {
        setStatus("No output device", "No active Windows playback endpoint found.");
        cleanup();
        return;
    }

    hr = device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&audioClient));
    if (FAILED(hr) || audioClient == nullptr)
    {
        setStatus("Loopback failed", "Could not activate WASAPI IAudioClient.");
        cleanup();
        return;
    }

    hr = audioClient->GetMixFormat(&mixFormat);
    if (FAILED(hr) || mixFormat == nullptr)
    {
        setStatus("Loopback failed", "Could not query WASAPI mix format.");
        cleanup();
        return;
    }

    // 100ms shared-mode loopback buffer
    const REFERENCE_TIME bufferDuration = 1000000; // 100 ms in 100ns units
    hr = audioClient->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                 AUDCLNT_STREAMFLAGS_LOOPBACK,
                                 bufferDuration,
                                 0,
                                 mixFormat,
                                 nullptr);
    if (FAILED(hr))
    {
        setStatus("Loopback failed", "WASAPI loopback Initialize() failed.");
        cleanup();
        return;
    }

    hr = audioClient->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&captureClient));
    if (FAILED(hr) || captureClient == nullptr)
    {
        setStatus("Loopback failed", "Could not acquire IAudioCaptureClient.");
        cleanup();
        return;
    }

    const double sampleRate = static_cast<double>(mixFormat->nSamplesPerSec);
    const int numChannels = std::max(1, static_cast<int>(mixFormat->nChannels));
    const int bitsPerSample = static_cast<int>(mixFormat->wBitsPerSample);

    bool isFloat = (mixFormat->wFormatTag == WAVE_FORMAT_IEEE_FLOAT);
    bool isPcm = (mixFormat->wFormatTag == WAVE_FORMAT_PCM);
    if (mixFormat->wFormatTag == WAVE_FORMAT_EXTENSIBLE && mixFormat->cbSize >= 22)
    {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(mixFormat);
        if (IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT))
            isFloat = true;
        else if (IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_PCM))
            isPcm = true;
    }

    if (!isFloat && !isPcm)
    {
        setStatus("Unsupported format", "Windows audio endpoint uses unsupported mix format.");
        cleanup();
        return;
    }

    hr = audioClient->Start();
    if (FAILED(hr))
    {
        setStatus("Loopback failed", "WASAPI audioClient->Start() failed.");
        cleanup();
        return;
    }

    clientStarted = true;
    capturedSampleRate.store(sampleRate, std::memory_order_relaxed);
    const juce::String srLabel = (std::abs(sampleRate - std::round(sampleRate / 1000.0) * 1000.0) < 1.0)
                                     ? juce::String(static_cast<int>(std::round(sampleRate / 1000.0)))
                                     : juce::String(sampleRate / 1000.0, 1);
    setStatus("System Audio (" + srLabel + " kHz)", {});

    std::vector<float> leftBuf;
    std::vector<float> rightBuf;
    leftBuf.reserve(4096);
    rightBuf.reserve(4096);

    while (!stopRequested.load(std::memory_order_relaxed))
    {
        UINT32 packetFrames = 0;
        hr = captureClient->GetNextPacketSize(&packetFrames);
        if (FAILED(hr))
        {
            setStatus("Device disconnected", "WASAPI audio endpoint changed or disconnected.");
            break;
        }

        if (packetFrames == 0)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(8));
            continue;
        }

        while (packetFrames > 0 && !stopRequested.load(std::memory_order_relaxed))
        {
            BYTE* data = nullptr;
            UINT32 numFrames = 0;
            DWORD flags = 0;
            hr = captureClient->GetBuffer(&data, &numFrames, &flags, nullptr, nullptr);
            if (FAILED(hr))
                break;

            if (numFrames > 0)
            {
                leftBuf.resize(numFrames);
                rightBuf.resize(numFrames);

                if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || data == nullptr)
                {
                    std::fill(leftBuf.begin(), leftBuf.end(), 0.0f);
                    std::fill(rightBuf.begin(), rightBuf.end(), 0.0f);
                }
                else if (isFloat && bitsPerSample == 32)
                {
                    const auto* src = reinterpret_cast<const float*>(data);
                    for (UINT32 f = 0; f < numFrames; ++f)
                    {
                        const float l = src[f * numChannels];
                        const float r = (numChannels > 1) ? src[f * numChannels + 1] : l;
                        leftBuf[f] = l;
                        rightBuf[f] = r;
                    }
                }
                else if (isPcm && bitsPerSample == 16)
                {
                    const auto* src = reinterpret_cast<const int16_t*>(data);
                    constexpr float scale = 1.0f / 32768.0f;
                    for (UINT32 f = 0; f < numFrames; ++f)
                    {
                        const float l = static_cast<float>(src[f * numChannels]) * scale;
                        const float r = (numChannels > 1)
                                            ? static_cast<float>(src[f * numChannels + 1]) * scale
                                            : l;
                        leftBuf[f] = l;
                        rightBuf[f] = r;
                    }
                }
                else if (isPcm && bitsPerSample == 32)
                {
                    const auto* src = reinterpret_cast<const int32_t*>(data);
                    constexpr float scale = 1.0f / 2147483648.0f;
                    for (UINT32 f = 0; f < numFrames; ++f)
                    {
                        const float l = static_cast<float>(src[f * numChannels]) * scale;
                        const float r = (numChannels > 1)
                                            ? static_cast<float>(src[f * numChannels + 1]) * scale
                                            : l;
                        leftBuf[f] = l;
                        rightBuf[f] = r;
                    }
                }
                else if (isPcm && bitsPerSample == 24)
                {
                    const int frameBytes = numChannels * 3;
                    auto read24 = [](const BYTE* p) -> float {
                        constexpr float kScale24 = 1.0f / 8388608.0f;
                        int32_t v = (static_cast<int32_t>(p[0]))
                                    | (static_cast<int32_t>(p[1]) << 8)
                                    | (static_cast<int32_t>(p[2]) << 16);
                        if ((v & 0x00800000) != 0)
                            v |= 0xFF000000;
                        return static_cast<float>(v) * kScale24;
                    };
                    for (UINT32 f = 0; f < numFrames; ++f)
                    {
                        const BYTE* framePtr = data + f * frameBytes;
                        leftBuf[f] = read24(framePtr);
                        rightBuf[f] = (numChannels > 1) ? read24(framePtr + 3) : leftBuf[f];
                    }
                }
                else
                {
                    std::fill(leftBuf.begin(), leftBuf.end(), 0.0f);
                    std::fill(rightBuf.begin(), rightBuf.end(), 0.0f);
                }

                callback(leftBuf.data(), rightBuf.data(), static_cast<int>(numFrames), sampleRate);
            }

            captureClient->ReleaseBuffer(numFrames);

            packetFrames = 0;
            if (FAILED(captureClient->GetNextPacketSize(&packetFrames)))
                break;
        }
    }

    cleanup();
#else
    juce::ignoreUnused(callback);
    running.store(false, std::memory_order_relaxed);
#endif
}

} // namespace Audio
