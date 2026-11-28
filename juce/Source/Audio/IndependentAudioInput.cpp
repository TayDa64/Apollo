/*
  ==============================================================================

    IndependentAudioInput.cpp

    Implementation of Apollo's Independent Cross-Device / Cross-Sample-Rate
    Windows WASAPI Shared capture engine with lock-free SPSC ring buffer and
    Lagrange resampling.

  ==============================================================================
*/

#include "IndependentAudioInput.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <future>

#if JUCE_WINDOWS
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <windows.h>
  #include <mmdeviceapi.h>
  #include <audioclient.h>
  #include <mmreg.h>
  #include <ksmedia.h>
  #include <propsys.h>
  #if JUCE_ASIO
    #include <juce_audio_devices/native/asio/iasiodrv.h>
    #undef WINDOWS
  #endif
#endif

namespace mmg
{

namespace
{
#if JUCE_WINDOWS
// Inline PKEY_Device_FriendlyName to avoid extra propsys GUID library dependencies
static constexpr PROPERTYKEY kPkeyFriendlyName = {
    { 0xa45c254e, 0xdf1c, 0x4efd, { 0x80, 0x20, 0x67, 0xd1, 0x46, 0xa8, 0x50, 0xe0 } }, 14
};

juce::String readFriendlyName(IMMDevice* dev)
{
    if (dev == nullptr)
        return {};

    juce::String name;
    IPropertyStore* store = nullptr;
    if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &store)) && store != nullptr)
    {
        PROPVARIANT var;
        PropVariantInit(&var);
        if (SUCCEEDED(store->GetValue(kPkeyFriendlyName, &var))
            && var.vt == VT_LPWSTR && var.pwszVal != nullptr)
        {
            name = juce::String(var.pwszVal).trim();
        }
        PropVariantClear(&var);
        store->Release();
    }
    return name;
}

juce::String readDeviceId(IMMDevice* dev)
{
    if (dev == nullptr)
        return {};

    juce::String id;
    LPWSTR rawId = nullptr;
    if (SUCCEEDED(dev->GetId(&rawId)) && rawId != nullptr)
    {
        id = juce::String(rawId);
        CoTaskMemFree(rawId);
    }
    return id;
}

void parseWaveFormat(const WAVEFORMATEX* fmt,
                     double& outSampleRate,
                     int& outChannels,
                     int& outBitsPerSample,
                     bool& outIsFloat,
                     bool& outIsPcm)
{
    outSampleRate = 48000.0;
    outChannels = 0;
    outBitsPerSample = 0;
    outIsFloat = false;
    outIsPcm = false;

    if (fmt == nullptr)
        return;

    outSampleRate = static_cast<double>(fmt->nSamplesPerSec);
    outChannels = static_cast<int>(fmt->nChannels);
    outBitsPerSample = static_cast<int>(fmt->wBitsPerSample);

    if (fmt->wFormatTag == WAVE_FORMAT_IEEE_FLOAT)
    {
        outIsFloat = true;
    }
    else if (fmt->wFormatTag == WAVE_FORMAT_PCM)
    {
        outIsPcm = true;
    }
    else if (fmt->wFormatTag == WAVE_FORMAT_EXTENSIBLE && fmt->cbSize >= 22)
    {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(fmt);
        if (IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_IEEE_FLOAT))
            outIsFloat = true;
        else if (IsEqualGUID(ext->SubFormat, KSDATAFORMAT_SUBTYPE_PCM))
            outIsPcm = true;
    }
}
#endif

int computeTargetFillFrames(double inputSampleRate) noexcept
{
    const double sr = (inputSampleRate > 1000.0) ? inputSampleRate : 48000.0;
    return juce::jlimit(256, 4096, static_cast<int>(std::llround(sr * 0.020)));
}

int64_t steadyNowMs() noexcept
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

#if JUCE_WINDOWS && JUCE_ASIO
struct RegisteredAsioEntry
{
    juce::String subkeyName;
    juce::String description;
    juce::String clsidString;
};

std::mutex gActiveAsioRegistryMutex;
std::vector<CaptureDeviceInfo> gActiveAsioDevices;

void registerActiveAsioDevice(const CaptureDeviceInfo& info)
{
    std::lock_guard<std::mutex> lock(gActiveAsioRegistryMutex);
    for (auto& existing : gActiveAsioDevices)
    {
        if (existing.id.equalsIgnoreCase(info.id))
        {
            existing = info;
            return;
        }
    }
    gActiveAsioDevices.push_back(info);
}

void unregisterActiveAsioDevice(const juce::String& deviceId)
{
    std::lock_guard<std::mutex> lock(gActiveAsioRegistryMutex);
    gActiveAsioDevices.erase(
        std::remove_if(gActiveAsioDevices.begin(), gActiveAsioDevices.end(),
                       [&](const CaptureDeviceInfo& d) { return d.id.equalsIgnoreCase(deviceId); }),
        gActiveAsioDevices.end());
}

bool findActiveAsioDeviceById(const juce::String& deviceId, CaptureDeviceInfo& outInfo)
{
    std::lock_guard<std::mutex> lock(gActiveAsioRegistryMutex);
    for (const auto& d : gActiveAsioDevices)
    {
        if (d.id.equalsIgnoreCase(deviceId))
        {
            outInfo = d;
            return true;
        }
    }
    return false;
}

std::vector<RegisteredAsioEntry> readRegisteredWindowsAsioDrivers()
{
    std::vector<RegisteredAsioEntry> entries;
    HKEY asioRoot = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\ASIO", 0, KEY_READ, &asioRoot) != ERROR_SUCCESS
        || asioRoot == nullptr)
    {
        return entries;
    }

    DWORD index = 0;
    wchar_t subkeyBuf[256] {};
    while (true)
    {
        DWORD subkeyLen = 256;
        const LONG res = RegEnumKeyExW(asioRoot, index++, subkeyBuf, &subkeyLen,
                                       nullptr, nullptr, nullptr, nullptr);
        if (res != ERROR_SUCCESS)
            break;

        HKEY drvKey = nullptr;
        if (RegOpenKeyExW(asioRoot, subkeyBuf, 0, KEY_READ, &drvKey) != ERROR_SUCCESS || drvKey == nullptr)
            continue;

        auto readRegString = [&](const wchar_t* valueName) -> juce::String
        {
            wchar_t valBuf[512] {};
            DWORD valBytes = sizeof(valBuf) - sizeof(wchar_t);
            DWORD valType = 0;
            if (RegQueryValueExW(drvKey, valueName, nullptr, &valType,
                                 reinterpret_cast<LPBYTE>(valBuf), &valBytes) == ERROR_SUCCESS
                && (valType == REG_SZ || valType == REG_EXPAND_SZ))
            {
                return juce::String(valBuf).trim();
            }
            return {};
        };

        RegisteredAsioEntry entry;
        entry.subkeyName = juce::String(subkeyBuf).trim();
        entry.clsidString = readRegString(L"CLSID");
        entry.description = readRegString(L"Description");
        if (entry.description.isEmpty())
            entry.description = entry.subkeyName;

        RegCloseKey(drvKey);

        if (entry.clsidString.isNotEmpty())
            entries.push_back(std::move(entry));
    }

    RegCloseKey(asioRoot);
    return entries;
}

bool matchAsioEntry(const RegisteredAsioEntry& entry, const juce::String& target)
{
    const juce::String t = target.trim();
    if (t.isEmpty())
        return false;

    const juce::String canonicalId = "asio://" + entry.clsidString;
    if (t.equalsIgnoreCase(canonicalId) || t.equalsIgnoreCase(entry.clsidString))
        return true;
    if (t.equalsIgnoreCase(entry.subkeyName) || t.equalsIgnoreCase(entry.description))
        return true;
    return false;
}

void describeAsioSampleType(ASIOSampleType sampleType, int& outBits, bool& outIsFloat) noexcept
{
    outBits = 32;
    outIsFloat = false;
    switch (sampleType)
    {
        case ASIOSTInt16LSB:
        case ASIOSTInt16MSB:
        case ASIOSTInt32LSB16:
        case ASIOSTInt32MSB16:
            outBits = 16;
            break;
        case ASIOSTInt24LSB:
        case ASIOSTInt24MSB:
        case ASIOSTInt32LSB24:
        case ASIOSTInt32MSB24:
            outBits = 24;
            break;
        case ASIOSTFloat32LSB:
        case ASIOSTFloat32MSB:
            outBits = 32;
            outIsFloat = true;
            break;
        case ASIOSTFloat64LSB:
        case ASIOSTFloat64MSB:
            outBits = 64;
            outIsFloat = true;
            break;
        default:
            outBits = 32;
            break;
    }
}

inline uint16_t swap16(uint16_t v) noexcept
{
    return static_cast<uint16_t>((v >> 8) | (v << 8));
}

inline uint32_t swap32(uint32_t v) noexcept
{
    return ((v & 0x000000FFu) << 24)
         | ((v & 0x0000FF00u) << 8)
         | ((v & 0x00FF0000u) >> 8)
         | ((v & 0xFF000000u) >> 24);
}

inline uint64_t swap64(uint64_t v) noexcept
{
    return ((v & 0x00000000000000FFull) << 56)
         | ((v & 0x000000000000FF00ull) << 40)
         | ((v & 0x0000000000FF0000ull) << 24)
         | ((v & 0x00000000FF000000ull) << 8)
         | ((v & 0x000000FF00000000ull) >> 8)
         | ((v & 0x0000FF0000000000ull) >> 24)
         | ((v & 0x00FF000000000000ull) >> 40)
         | ((v & 0xFF00000000000000ull) >> 56);
}

void convertAsioChannelToFloat(const void* srcRaw,
                               float* dst,
                               int numSamples,
                               ASIOSampleType sampleType) noexcept
{
    if (srcRaw == nullptr || dst == nullptr || numSamples <= 0)
    {
        if (dst != nullptr && numSamples > 0)
            std::memset(dst, 0, static_cast<size_t>(numSamples) * sizeof(float));
        return;
    }

    switch (sampleType)
    {
        case ASIOSTInt32LSB:
        {
            const auto* s = static_cast<const int32_t*>(srcRaw);
            constexpr float kScale = 1.0f / 2147483648.0f;
            for (int i = 0; i < numSamples; ++i)
                dst[i] = static_cast<float>(s[i]) * kScale;
            break;
        }
        case ASIOSTInt32MSB:
        {
            const auto* s = static_cast<const uint32_t*>(srcRaw);
            constexpr float kScale = 1.0f / 2147483648.0f;
            for (int i = 0; i < numSamples; ++i)
                dst[i] = static_cast<float>(static_cast<int32_t>(swap32(s[i]))) * kScale;
            break;
        }
        case ASIOSTInt24LSB:
        {
            const auto* p = static_cast<const uint8_t*>(srcRaw);
            constexpr float kScale = 1.0f / 8388608.0f;
            for (int i = 0; i < numSamples; ++i)
            {
                const uint8_t* b = p + static_cast<size_t>(i) * 3u;
                int32_t v = static_cast<int32_t>(b[0])
                          | (static_cast<int32_t>(b[1]) << 8)
                          | (static_cast<int32_t>(b[2]) << 16);
                if ((v & 0x00800000) != 0)
                    v |= static_cast<int32_t>(0xFF000000u);
                dst[i] = static_cast<float>(v) * kScale;
            }
            break;
        }
        case ASIOSTInt24MSB:
        {
            const auto* p = static_cast<const uint8_t*>(srcRaw);
            constexpr float kScale = 1.0f / 8388608.0f;
            for (int i = 0; i < numSamples; ++i)
            {
                const uint8_t* b = p + static_cast<size_t>(i) * 3u;
                int32_t v = (static_cast<int32_t>(b[0]) << 16)
                          | (static_cast<int32_t>(b[1]) << 8)
                          | static_cast<int32_t>(b[2]);
                if ((v & 0x00800000) != 0)
                    v |= static_cast<int32_t>(0xFF000000u);
                dst[i] = static_cast<float>(v) * kScale;
            }
            break;
        }
        case ASIOSTInt16LSB:
        {
            const auto* s = static_cast<const int16_t*>(srcRaw);
            constexpr float kScale = 1.0f / 32768.0f;
            for (int i = 0; i < numSamples; ++i)
                dst[i] = static_cast<float>(s[i]) * kScale;
            break;
        }
        case ASIOSTInt16MSB:
        {
            const auto* s = static_cast<const uint16_t*>(srcRaw);
            constexpr float kScale = 1.0f / 32768.0f;
            for (int i = 0; i < numSamples; ++i)
                dst[i] = static_cast<float>(static_cast<int16_t>(swap16(s[i]))) * kScale;
            break;
        }
        case ASIOSTFloat32LSB:
        {
            std::memcpy(dst, srcRaw, static_cast<size_t>(numSamples) * sizeof(float));
            break;
        }
        case ASIOSTFloat32MSB:
        {
            const auto* s = static_cast<const uint32_t*>(srcRaw);
            for (int i = 0; i < numSamples; ++i)
            {
                const uint32_t u = swap32(s[i]);
                float f = 0.0f;
                std::memcpy(&f, &u, sizeof(float));
                dst[i] = f;
            }
            break;
        }
        case ASIOSTFloat64LSB:
        {
            const auto* s = static_cast<const double*>(srcRaw);
            for (int i = 0; i < numSamples; ++i)
                dst[i] = static_cast<float>(s[i]);
            break;
        }
        case ASIOSTFloat64MSB:
        {
            const auto* s = static_cast<const uint64_t*>(srcRaw);
            for (int i = 0; i < numSamples; ++i)
            {
                const uint64_t u = swap64(s[i]);
                double d = 0.0;
                std::memcpy(&d, &u, sizeof(double));
                dst[i] = static_cast<float>(d);
            }
            break;
        }
        case ASIOSTInt32LSB16:
        case ASIOSTInt32LSB18:
        case ASIOSTInt32LSB20:
        case ASIOSTInt32LSB24:
        {
            const int bits = (sampleType == ASIOSTInt32LSB16) ? 16
                           : (sampleType == ASIOSTInt32LSB18) ? 18
                           : (sampleType == ASIOSTInt32LSB20) ? 20 : 24;
            const float scale = 1.0f / static_cast<float>(1u << (bits - 1));
            const auto* s = static_cast<const int32_t*>(srcRaw);
            for (int i = 0; i < numSamples; ++i)
                dst[i] = static_cast<float>(s[i]) * scale;
            break;
        }
        case ASIOSTInt32MSB16:
        case ASIOSTInt32MSB18:
        case ASIOSTInt32MSB20:
        case ASIOSTInt32MSB24:
        {
            const int bits = (sampleType == ASIOSTInt32MSB16) ? 16
                           : (sampleType == ASIOSTInt32MSB18) ? 18
                           : (sampleType == ASIOSTInt32MSB20) ? 20 : 24;
            const float scale = 1.0f / static_cast<float>(1u << (bits - 1));
            const auto* s = static_cast<const uint32_t*>(srcRaw);
            for (int i = 0; i < numSamples; ++i)
                dst[i] = static_cast<float>(static_cast<int32_t>(swap32(s[i]))) * scale;
            break;
        }
        default:
            std::memset(dst, 0, static_cast<size_t>(numSamples) * sizeof(float));
            break;
    }
}

size_t asioSampleBytes(ASIOSampleType sampleType) noexcept
{
    switch (sampleType)
    {
        case ASIOSTInt16LSB:
        case ASIOSTInt16MSB:
            return 2;
        case ASIOSTInt24LSB:
        case ASIOSTInt24MSB:
            return 3;
        case ASIOSTFloat64LSB:
        case ASIOSTFloat64MSB:
            return 8;
        default:
            return 4;
    }
}
#endif

} // namespace

//==============================================================================
// SharedRingState
//==============================================================================

IndependentAudioInput::SharedRingState::SharedRingState()
{
    ringBuffer.setSize(kMaxChannels, kRingCapacityFrames, false, true, false);
    for (auto& p : channelPeaks)
        p.store(0.0f, std::memory_order_relaxed);
}

void IndependentAudioInput::SharedRingState::resetStream(double sampleRate,
                                                         int numCh,
                                                         const juce::String& deviceId,
                                                         const juce::String& deviceName,
                                                         int periodFrames,
                                                         bool synthetic,
                                                         bool asio,
                                                         const juce::StringArray& hwChannelNames)
{
    active.store(false, std::memory_order_release);
    waitForNoActiveConsumers(50);
    fifo.reset();
    ringBuffer.clear();

    const double safeSr = (sampleRate > 1000.0) ? sampleRate : 48000.0;
    const int safeCh = juce::jlimit(1, kMaxChannels, numCh);
    const int safePeriod = juce::jmax(64, periodFrames);

    nativeSampleRate.store(safeSr, std::memory_order_release);
    numChannels.store(safeCh, std::memory_order_release);
    wasapiPeriodFrames.store(safePeriod, std::memory_order_release);
    syntheticMode.store(synthetic, std::memory_order_release);
    asioMode.store(asio, std::memory_order_release);
    mutedForReset.store(false, std::memory_order_release);
    liveInputPeak.store(0.0f, std::memory_order_relaxed);
    liveInputRms.store(0.0f, std::memory_order_relaxed);
    for (auto& p : channelPeaks)
        p.store(0.0f, std::memory_order_relaxed);
    activePeakChannel.store(-1, std::memory_order_relaxed);
    underflowCount.store(0, std::memory_order_relaxed);
    overflowCount.store(0, std::memory_order_relaxed);

    {
        std::lock_guard<std::mutex> lock(infoMutex);
        activeDeviceId = deviceId;
        activeDeviceName = deviceName;
        hardwareChannelNames = hwChannelNames;
        lastError.clear();
    }

    streamGeneration.fetch_add(1, std::memory_order_acq_rel);
    active.store(true, std::memory_order_release);
}

int IndependentAudioInput::SharedRingState::pushPlanarFrames(const float* const* channelPtrs,
                                                             int numCh,
                                                             int numFrames) noexcept
{
    if (channelPtrs == nullptr || numCh <= 0 || numFrames <= 0)
        return 0;

    const int activeCh = juce::jlimit(1, kMaxChannels, juce::jmin(numCh, numChannels.load(std::memory_order_acquire)));

    // Compute live input peak (overall & per-channel) and RMS across active channels
    float peak = 0.0f;
    int bestCh = -1;
    double sumSq = 0.0;
    for (int ch = 0; ch < activeCh; ++ch)
    {
        const float* src = channelPtrs[ch];
        float chPeak = 0.0f;
        if (src != nullptr)
        {
            for (int i = 0; i < numFrames; ++i)
            {
                const float s = src[i];
                const float a = std::abs(s);
                if (a > chPeak)
                    chPeak = a;
                sumSq += static_cast<double>(s) * static_cast<double>(s);
            }
        }
        channelPeaks[static_cast<size_t>(ch)].store(chPeak, std::memory_order_relaxed);
        if (chPeak > peak)
        {
            peak = chPeak;
            bestCh = ch;
        }
    }
    for (int ch = activeCh; ch < kMaxChannels; ++ch)
        channelPeaks[static_cast<size_t>(ch)].store(0.0f, std::memory_order_relaxed);

    const float rms = static_cast<float>(std::sqrt(sumSq / static_cast<double>(juce::jmax(1, activeCh * numFrames))));
    liveInputPeak.store(peak, std::memory_order_relaxed);
    liveInputRms.store(rms, std::memory_order_relaxed);
    activePeakChannel.store((peak > 1e-5f) ? bestCh : -1, std::memory_order_relaxed);

    const int freeSpace = fifo.getFreeSpace();
    if (freeSpace < numFrames)
        overflowCount.fetch_add(1, std::memory_order_relaxed);

    const int toWrite = juce::jmin(numFrames, freeSpace);
    if (toWrite <= 0)
        return 0;

    // If producer burst exceeds free space, keep the newest frames rather than stale audio
    const int srcOffset = numFrames - toWrite;

    int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
    fifo.prepareToWrite(toWrite, start1, size1, start2, size2);

    for (int ch = 0; ch < activeCh; ++ch)
    {
        const float* src = channelPtrs[ch];
        float* dst = ringBuffer.getWritePointer(ch);
        if (src != nullptr)
        {
            if (size1 > 0)
                std::memcpy(dst + start1, src + srcOffset, static_cast<size_t>(size1) * sizeof(float));
            if (size2 > 0)
                std::memcpy(dst + start2, src + srcOffset + size1, static_cast<size_t>(size2) * sizeof(float));
        }
        else
        {
            if (size1 > 0)
                std::memset(dst + start1, 0, static_cast<size_t>(size1) * sizeof(float));
            if (size2 > 0)
                std::memset(dst + start2, 0, static_cast<size_t>(size2) * sizeof(float));
        }
    }

    fifo.finishedWrite(size1 + size2);
    return size1 + size2;
}

void IndependentAudioInput::SharedRingState::setError(const juce::String& err)
{
    std::lock_guard<std::mutex> lock(infoMutex);
    lastError = err;
}

juce::String IndependentAudioInput::SharedRingState::getError() const
{
    std::lock_guard<std::mutex> lock(infoMutex);
    return lastError;
}

void IndependentAudioInput::SharedRingState::clearLivePeaks() noexcept
{
    liveInputPeak.store(0.0f, std::memory_order_relaxed);
    liveInputRms.store(0.0f, std::memory_order_relaxed);
    for (auto& p : channelPeaks)
        p.store(0.0f, std::memory_order_relaxed);
    activePeakChannel.store(-1, std::memory_order_relaxed);
}

void IndependentAudioInput::SharedRingState::waitForNoActiveConsumers(int maxWaitMs) const noexcept
{
    const auto deadline = std::chrono::steady_clock::now()
                        + std::chrono::milliseconds(juce::jmax(1, maxWaitMs));
    while (activeConsumers.load(std::memory_order_acquire) > 0)
    {
        if (std::chrono::steady_clock::now() >= deadline)
            break;
        std::this_thread::yield();
    }
}

//==============================================================================
// CaptureSession (Bounded Shutdown Synchronization)
//==============================================================================

struct IndependentAudioInput::CaptureSession
{
    std::atomic<bool> stopRequested { false };
    std::promise<void> exitedPromise;
    std::shared_future<void> exitedFuture;
   #if JUCE_WINDOWS
    HANDLE stopEvent = nullptr;
   #endif

    CaptureSession()
        : exitedFuture(exitedPromise.get_future().share())
    {
       #if JUCE_WINDOWS
        stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
       #endif
    }

    ~CaptureSession()
    {
       #if JUCE_WINDOWS
        if (stopEvent != nullptr)
        {
            CloseHandle(stopEvent);
            stopEvent = nullptr;
        }
       #endif
    }

    void requestStop() noexcept
    {
        stopRequested.store(true, std::memory_order_release);
       #if JUCE_WINDOWS
        if (stopEvent != nullptr)
            SetEvent(stopEvent);
       #endif
    }

    void signalExited() noexcept
    {
        try { exitedPromise.set_value(); } catch (...) {}
    }
};

//==============================================================================
// IndependentAudioInput Lifecycle
//==============================================================================

IndependentAudioInput::IndependentAudioInput()
    : state(std::make_shared<SharedRingState>())
{
    resampleInputScratch.setSize(kMaxChannels, kScratchInputFrames, false, true, false);
    for (auto& r : resamplers)
        r.reset();
}

IndependentAudioInput::~IndependentAudioInput()
{
    stop();
}

bool IndependentAudioInput::isSupportedOnThisPlatform() noexcept
{
#if JUCE_WINDOWS
    return true;
#else
    return false;
#endif
}

bool IndependentAudioInput::isLikelyBluetoothDeviceName(const juce::String& deviceName)
{
    if (deviceName.isEmpty())
        return false;

    const auto lower = deviceName.toLowerCase();
    return lower.contains("bluetooth")
        || lower.contains("hands-free")
        || lower.contains("ag audio")
        || lower.contains("hfp")
        || lower.contains("a2dp")
        || lower.contains("bthhfenum")
        || lower.contains("airpods")
        || lower.contains("galaxy buds")
        || lower.contains("pixel buds")
        || lower.contains("earbuds")
        || lower.contains("sony wh-")
        || lower.contains("sony wf-")
        || lower.contains("bose qc")
        || lower.contains("bose nc")
        || lower.contains("jabra")
        || lower.contains("headset (");
}

std::vector<CaptureDeviceInfo> IndependentAudioInput::enumerateWindowsCaptureDevices(
    int timeoutMs,
    const juce::StringArray& skipAsioDriverNames)
{
#if !JUCE_WINDOWS
    juce::ignoreUnused(timeoutMs, skipAsioDriverNames);
    return {};
#else
    const int safeTimeoutMs = juce::jlimit(200, 5000, timeoutMs);
    auto prom = std::make_shared<std::promise<std::vector<CaptureDeviceInfo>>>();
    auto fut = prom->get_future();

    std::thread worker([prom, skipAsioDriverNames]()
    {
        std::vector<CaptureDeviceInfo> devices;

        // 1. Enumerate active Windows WASAPI capture endpoints
        {
            const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
            const bool comInitHere = SUCCEEDED(comHr);

            IMMDeviceEnumerator* enumerator = nullptr;
            IMMDevice* defaultDev = nullptr;
            IMMDeviceCollection* collection = nullptr;

            do
            {
                HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                              __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator));
                if (FAILED(hr) || enumerator == nullptr)
                    break;

                juce::String defaultId;
                if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eCapture, eMultimedia, &defaultDev))
                    && defaultDev != nullptr)
                {
                    defaultId = readDeviceId(defaultDev);
                }

                hr = enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &collection);
                if (FAILED(hr) || collection == nullptr)
                    break;

                UINT count = 0;
                collection->GetCount(&count);
                devices.reserve(count + 4);

                for (UINT i = 0; i < count; ++i)
                {
                    IMMDevice* dev = nullptr;
                    if (FAILED(collection->Item(i, &dev)) || dev == nullptr)
                        continue;

                    CaptureDeviceInfo info;
                    info.id = readDeviceId(dev);
                    info.name = readFriendlyName(dev);
                    if (info.name.isEmpty())
                        info.name = "Windows Input " + juce::String(static_cast<int>(i + 1));
                    info.isDefault = (defaultId.isNotEmpty() && info.id == defaultId);
                    info.isBluetoothHint = isLikelyBluetoothDeviceName(info.name);
                    info.isAsio = false;

                    IAudioClient* client = nullptr;
                    if (SUCCEEDED(dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                                reinterpret_cast<void**>(&client))) && client != nullptr)
                    {
                        WAVEFORMATEX* mixFormat = nullptr;
                        if (SUCCEEDED(client->GetMixFormat(&mixFormat)) && mixFormat != nullptr)
                        {
                            bool isPcm = false;
                            parseWaveFormat(mixFormat,
                                            info.nativeSampleRate,
                                            info.numChannels,
                                            info.bitsPerSample,
                                            info.isFloat,
                                            isPcm);
                            CoTaskMemFree(mixFormat);
                        }
                        client->Release();
                    }

                    if (info.numChannels <= 0)
                        info.numChannels = 2;
                    if (info.nativeSampleRate <= 0.0)
                        info.nativeSampleRate = 48000.0;

                    devices.push_back(std::move(info));
                    dev->Release();
                }
            } while (false);

            if (collection != nullptr) collection->Release();
            if (defaultDev != nullptr) defaultDev->Release();
            if (enumerator != nullptr) enumerator->Release();
            if (comInitHere) CoUninitialize();
        }

       #if JUCE_ASIO
        // 2. Enumerate registered 64-bit Windows ASIO drivers purely via registry inspection
        //    (matching JUCE's own ASIO scanner). NEVER call CoCreateInstance / IASIO::init()
        //    during list enumeration — probing unrelated third-party ASIO drivers (e.g. Realtek
        //    ASIO or same-vendor Focusrite ASIO) while a WASAPI output stream is active can
        //    invalidate or stall the host's WASAPI render client!
        {
            const auto registeredAsio = readRegisteredWindowsAsioDrivers();
            for (const auto& entry : registeredAsio)
            {
                const juce::String canonicalId = "asio://" + entry.clsidString;

                // If currently streaming inside IndependentAudioInput, reuse its exact live metadata
                CaptureDeviceInfo activeCached;
                if (findActiveAsioDeviceById(canonicalId, activeCached))
                {
                    devices.push_back(std::move(activeCached));
                    continue;
                }

                // Skip any ASIO driver already opened by (or sharing hardware vendor with) the
                // active AudioDeviceManager output so users never collide on a single-client driver.
                bool skippedByHost = false;
                for (const auto& skipToken : skipAsioDriverNames)
                {
                    const juce::String tok = skipToken.trim();
                    if (tok.isEmpty())
                        continue;
                    if (tok.equalsIgnoreCase(entry.subkeyName)
                        || tok.equalsIgnoreCase(entry.description)
                        || (tok.length() >= 4
                            && (entry.subkeyName.containsIgnoreCase(tok)
                                || entry.description.containsIgnoreCase(tok))))
                    {
                        skippedByHost = true;
                        break;
                    }
                }
                if (skippedByHost)
                    continue;

                // Verify a matching-architecture COM InprocServer32 DLL actually exists on disk
                // (filters out stale/32-bit-only entries like RedNet PCIe with zero COM calls).
                bool serverDllExists = false;
                {
                    const juce::String inprocPath = "SOFTWARE\\Classes\\CLSID\\" + entry.clsidString + "\\InprocServer32";
                    HKEY inprocKey = nullptr;
                    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, inprocPath.toWideCharPointer(), 0, KEY_READ, &inprocKey) == ERROR_SUCCESS
                        && inprocKey != nullptr)
                    {
                        wchar_t dllBuf[1024] {};
                        DWORD dllBytes = sizeof(dllBuf) - sizeof(wchar_t);
                        DWORD valType = 0;
                        if (RegQueryValueExW(inprocKey, nullptr, nullptr, &valType,
                                             reinterpret_cast<LPBYTE>(dllBuf), &dllBytes) == ERROR_SUCCESS
                            && (valType == REG_SZ || valType == REG_EXPAND_SZ))
                        {
                            wchar_t expanded[1024] {};
                            const DWORD expLen = ExpandEnvironmentStringsW(dllBuf, expanded, 1024);
                            const juce::String dllStr = (expLen > 0 && expLen < 1024)
                                ? juce::String(expanded).trim().unquoted()
                                : juce::String(dllBuf).trim().unquoted();
                            serverDllExists = dllStr.isNotEmpty() && juce::File(dllStr).existsAsFile();
                        }
                        RegCloseKey(inprocKey);
                    }
                }
                if (!serverDllExists)
                    continue;

                CaptureDeviceInfo info;
                info.id = canonicalId;
                info.name = entry.description.isNotEmpty() ? entry.description : entry.subkeyName;
                info.nativeSampleRate = 0.0; // Queried cleanly on start() without probing during enumeration
                info.numChannels = 0;
                info.bitsPerSample = 32;
                info.isFloat = false;
                info.isDefault = false;
                info.isBluetoothHint = isLikelyBluetoothDeviceName(info.name);
                info.isAsio = true;
                devices.push_back(std::move(info));
            }
        }
       #endif

        std::sort(devices.begin(), devices.end(), [](const CaptureDeviceInfo& a, const CaptureDeviceInfo& b)
        {
            if (a.isBluetoothHint != b.isBluetoothHint)
                return a.isBluetoothHint < b.isBluetoothHint;
            if (a.isAsio != b.isAsio)
                return a.isAsio > b.isAsio;
            if (a.isDefault != b.isDefault)
                return a.isDefault > b.isDefault;
            return a.name.compareIgnoreCase(b.name) < 0;
        });

        try { prom->set_value(std::move(devices)); } catch (...) {}
    });

    if (fut.wait_for(std::chrono::milliseconds(safeTimeoutMs)) == std::future_status::ready)
    {
        worker.join();
        return fut.get();
    }

    worker.detach();
    return {};
#endif
}

#if JUCE_WINDOWS && JUCE_ASIO
struct AsioLiveContext
{
    IASIO* driver = nullptr;
    std::shared_ptr<IndependentAudioInput::SharedRingState> sharedState;
    ASIOCallbacks callbacks {};
    std::vector<ASIOBufferInfo> bufferInfos;
    std::vector<ASIOSampleType> inputSampleTypes;
    std::vector<ASIOSampleType> outputSampleTypes;
    int activeInputChannels = 0;
    int dummyOutputChannels = 0;
    int bufferSize = 256;
    bool supportsOutputReady = false;
    juce::AudioBuffer<float> planarScratch;
    float* planarPtrs[IndependentAudioInput::kMaxChannels] {};
    HANDLE wakeEvent = nullptr;
    std::atomic<bool> stopping { false };
    std::atomic<bool> resetRequested { false };
    std::atomic<bool> frozenBufferDetected { false };
    std::atomic<int> inCallback { 0 };
    std::atomic<uint64_t> callbackCount { 0 };
    std::atomic<int64_t> lastCallbackMs { 0 };
    uint64_t lastNonZeroHash = 0;
    int repeatedNonZeroCount = 0;
};

std::timed_mutex gAsioLiveSessionMutex;
std::atomic<AsioLiveContext*> gActiveAsioCtx { nullptr };

static void __cdecl apolloAsioBufferSwitch(long doubleBufferIndex, ASIOBool /*directProcess*/)
{
    auto* ctx = gActiveAsioCtx.load(std::memory_order_acquire);
    if (ctx == nullptr || ctx->stopping.load(std::memory_order_acquire))
        return;

    ctx->inCallback.fetch_add(1, std::memory_order_acq_rel);
    struct InCbGuard
    {
        std::atomic<int>& c;
        ~InCbGuard() noexcept { c.fetch_sub(1, std::memory_order_release); }
    } guard { ctx->inCallback };

    if (ctx->stopping.load(std::memory_order_acquire))
        return;

    ctx->callbackCount.fetch_add(1, std::memory_order_relaxed);
    ctx->lastCallbackMs.store(steadyNowMs(), std::memory_order_release);

    const int bufIdx = (doubleBufferIndex == 0) ? 0 : 1;
    const int nFrames = ctx->bufferSize;
    const int nIn = ctx->activeInputChannels;

    for (int ch = 0; ch < nIn; ++ch)
    {
        const void* rawSrc = ctx->bufferInfos[static_cast<size_t>(ch)].buffers[bufIdx];
        convertAsioChannelToFloat(rawSrc,
                                  ctx->planarPtrs[ch],
                                  nFrames,
                                  ctx->inputSampleTypes[static_cast<size_t>(ch)]);
        float* dst = ctx->planarPtrs[ch];
        for (int i = 0; i < nFrames; ++i)
        {
            const float s = dst[i];
            if (!std::isfinite(s))
                dst[i] = 0.0f;
            else if (s > 4.0f)
                dst[i] = 4.0f;
            else if (s < -4.0f)
                dst[i] = -4.0f;
        }
    }

    // Frozen-DMA guard: some Windows USB ASIO drivers keep firing bufferSwitch with the exact
    // same non-zero DMA chunk after USB-C unplug, producing loud buzzing/popping. Real mic
    // preamps always have thermal noise floor variation, so >= 12 consecutive bit-identical
    // non-zero buffers (~60-120 ms) indicate a stalled/unplugged USB interface.
    {
        uint64_t h = 14695981039346656037ull;
        float maxAbs = 0.0f;
        const int checkCh = juce::jmin(2, nIn);
        const int step = juce::jmax(1, nFrames / 16);
        for (int ch = 0; ch < checkCh; ++ch)
        {
            const float* p = ctx->planarPtrs[ch];
            for (int i = 0; i < nFrames; i += step)
            {
                const float s = p[i];
                const float a = std::abs(s);
                if (a > maxAbs)
                    maxAbs = a;
                uint32_t bits = 0;
                std::memcpy(&bits, &s, sizeof(bits));
                h ^= static_cast<uint64_t>(bits);
                h *= 1099511628211ull;
            }
        }
        if (maxAbs > 1e-4f)
        {
            if (h == ctx->lastNonZeroHash)
            {
                if (++ctx->repeatedNonZeroCount >= 12)
                {
                    ctx->frozenBufferDetected.store(true, std::memory_order_release);
                    if (ctx->sharedState)
                    {
                        ctx->sharedState->mutedForReset.store(true, std::memory_order_release);
                        ctx->sharedState->clearLivePeaks();
                    }
                    if (ctx->wakeEvent != nullptr)
                        SetEvent(ctx->wakeEvent);
                    if (ctx->supportsOutputReady && ctx->driver != nullptr)
                        ctx->driver->outputReady();
                    return;
                }
            }
            else
            {
                ctx->lastNonZeroHash = h;
                ctx->repeatedNonZeroCount = 0;
            }
        }
        else
        {
            ctx->repeatedNonZeroCount = 0;
        }
    }

    for (int outIdx = 0; outIdx < ctx->dummyOutputChannels; ++outIdx)
    {
        void* rawDst = ctx->bufferInfos[static_cast<size_t>(nIn + outIdx)].buffers[bufIdx];
        if (rawDst != nullptr)
        {
            const size_t bytes = static_cast<size_t>(nFrames)
                               * asioSampleBytes(ctx->outputSampleTypes[static_cast<size_t>(outIdx)]);
            std::memset(rawDst, 0, bytes);
        }
    }

    if (ctx->sharedState)
        ctx->sharedState->pushPlanarFrames(ctx->planarPtrs, nIn, nFrames);

    if (ctx->supportsOutputReady && ctx->driver != nullptr)
        ctx->driver->outputReady();
}

static void __cdecl apolloAsioSampleRateDidChange(ASIOSampleRate newRate)
{
    auto* ctx = gActiveAsioCtx.load(std::memory_order_acquire);
    if (ctx == nullptr || ctx->stopping.load(std::memory_order_acquire) || !ctx->sharedState)
        return;

    if (newRate > 1000.0)
    {
        ctx->sharedState->nativeSampleRate.store(static_cast<double>(newRate), std::memory_order_release);
        ctx->sharedState->streamGeneration.fetch_add(1, std::memory_order_acq_rel);
    }
}

static long __cdecl apolloAsioMessage(long selector, long value, void* /*message*/, double* /*opt*/)
{
    switch (selector)
    {
        case kAsioSelectorSupported:
            if (value == kAsioEngineVersion
                || value == kAsioResetRequest
                || value == kAsioBufferSizeChange
                || value == kAsioResyncRequest
                || value == kAsioLatenciesChanged
                || value == kAsioSupportsTimeInfo)
                return 1;
            return 0;
        case kAsioEngineVersion:
            return 2;
        case kAsioSupportsTimeInfo:
            return 1;
        case kAsioSupportsTimeCode:
            return 0;
        case kAsioResetRequest:
        case kAsioBufferSizeChange:
        {
            auto* ctx = gActiveAsioCtx.load(std::memory_order_acquire);
            if (ctx != nullptr && !ctx->stopping.load(std::memory_order_acquire))
            {
                ctx->resetRequested.store(true, std::memory_order_release);
                if (ctx->wakeEvent != nullptr)
                    SetEvent(ctx->wakeEvent);
            }
            return 1;
        }
        case kAsioResyncRequest:
        case kAsioLatenciesChanged:
            return 1;
        default:
            return 0;
    }
}

static ASIOTime* __cdecl apolloAsioBufferSwitchTimeInfo(ASIOTime* params,
                                                        long doubleBufferIndex,
                                                        ASIOBool directProcess)
{
    apolloAsioBufferSwitch(doubleBufferIndex, directProcess);
    return params;
}
#endif

juce::String IndependentAudioInput::start(const juce::String& deviceIdOrName, int timeoutMs)
{
    std::lock_guard<std::recursive_mutex> lifecycleLock(lifecycleMutex);
    stop();

#if !JUCE_WINDOWS
    juce::ignoreUnused(deviceIdOrName, timeoutMs);
    const juce::String err = "Independent WASAPI/ASIO audio input is only supported on Windows.";
    state->setError(err);
    return err;
#else
    const int safeTimeoutMs = juce::jlimit(250, 5000, timeoutMs);
    const juce::String targetTrimmed = deviceIdOrName.trim();

    // Check if target requests a native Windows ASIO capture driver
   #if JUCE_ASIO
    bool useAsioBackend = targetTrimmed.startsWithIgnoreCase("asio://");
    RegisteredAsioEntry matchedAsioEntry;
    if (targetTrimmed.isNotEmpty())
    {
        const auto registeredAsio = readRegisteredWindowsAsioDrivers();
        for (const auto& entry : registeredAsio)
        {
            if (matchAsioEntry(entry, targetTrimmed))
            {
                matchedAsioEntry = entry;
                useAsioBackend = true;
                break;
            }
        }
    }

    if (useAsioBackend)
    {
        auto session = std::make_shared<CaptureSession>();
        auto sharedState = state;
        auto startupProm = std::make_shared<std::promise<juce::String>>();
        auto startupFut = startupProm->get_future();

        activeSession = session;

        captureThread = std::thread([sharedState, session, startupProm, targetTrimmed, matchedAsioEntry]()
        {
            bool startupNotified = false;
            auto notifyStartup = [&](const juce::String& err)
            {
                if (!startupNotified)
                {
                    startupNotified = true;
                    if (err.isNotEmpty())
                        sharedState->setError(err);
                    try { startupProm->set_value(err); } catch (...) {}
                }
            };

            std::unique_lock<std::timed_mutex> asioLock(gAsioLiveSessionMutex, std::defer_lock);
            if (!asioLock.try_lock_for(std::chrono::milliseconds(500)))
            {
                notifyStartup("Another ASIO independent capture stream is already active.");
                session->signalExited();
                return;
            }

            const HRESULT staHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            const bool staInitHere = SUCCEEDED(staHr);

            HWND msgHwnd = CreateWindowExW(0, L"STATIC", L"ApolloAsioCaptureHost", 0,
                                           0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
            HANDLE wakeEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);

            IASIO* drv = nullptr;
            bool buffersCreated = false;
            bool started = false;
            juce::String resolvedId;
            juce::String resolvedName;
            CLSID clsid {};
            AsioLiveContext ctx;
            ctx.sharedState = sharedState;
            ctx.wakeEvent = wakeEvent;

            auto teardownAsioDriver = [&]()
            {
                ctx.stopping.store(true, std::memory_order_release);
                // Clear global context pointer BEFORE drv->stop() so no new ASIO callback
                // can acquire &ctx while teardown is in progress.
                if (gActiveAsioCtx.load(std::memory_order_acquire) == &ctx)
                    gActiveAsioCtx.store(nullptr, std::memory_order_release);

                if (started && drv != nullptr)
                    drv->stop();
                started = false;

                const auto cbDeadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
                while (ctx.inCallback.load(std::memory_order_acquire) > 0
                       && std::chrono::steady_clock::now() < cbDeadline)
                {
                    std::this_thread::yield();
                }

                if (buffersCreated && drv != nullptr)
                    drv->disposeBuffers();
                buffersCreated = false;

                if (drv != nullptr)
                {
                    drv->Release();
                    drv = nullptr;
                }
                ctx.driver = nullptr;
                ctx.bufferInfos.clear();
                ctx.inputSampleTypes.clear();
                ctx.outputSampleTypes.clear();
                ctx.activeInputChannels = 0;
                ctx.dummyOutputChannels = 0;
            };

            auto cleanupAsio = [&]()
            {
                sharedState->liveRunning.store(false, std::memory_order_release);
                sharedState->asioMode.store(false, std::memory_order_release);
                if (!sharedState->syntheticMode.load(std::memory_order_acquire))
                {
                    sharedState->active.store(false, std::memory_order_release);
                    sharedState->clearLivePeaks();
                }

                teardownAsioDriver();

                if (resolvedId.isNotEmpty())
                    unregisterActiveAsioDevice(resolvedId);

                if (wakeEvent != nullptr)
                {
                    CloseHandle(wakeEvent);
                    wakeEvent = nullptr;
                    ctx.wakeEvent = nullptr;
                }
                if (msgHwnd != nullptr)
                {
                    DestroyWindow(msgHwnd);
                    msgHwnd = nullptr;
                }
                if (staInitHere)
                    CoUninitialize();
                session->signalExited();
            };

            auto openAndStartAsio = [&](juce::String& outErr) -> bool
            {
                outErr.clear();
                ctx.stopping.store(false, std::memory_order_release);
                ctx.resetRequested.store(false, std::memory_order_release);
                ctx.frozenBufferDetected.store(false, std::memory_order_release);
                ctx.callbackCount.store(0, std::memory_order_relaxed);
                ctx.lastCallbackMs.store(steadyNowMs(), std::memory_order_release);
                ctx.lastNonZeroHash = 0;
                ctx.repeatedNonZeroCount = 0;

                HRESULT hr = CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER,
                                              clsid, reinterpret_cast<void**>(&drv));
                if (FAILED(hr) || drv == nullptr)
                {
                    outErr = "Could not load ASIO driver " + resolvedName
                           + " (hr=0x" + juce::String::toHexString(static_cast<int>(hr)) + ").";
                    return false;
                }

                if (drv->init(msgHwnd) != ASIOTrue)
                {
                    char errBuf[256] {};
                    drv->getErrorMessage(errBuf);
                    const juce::String drvErr = juce::String::fromUTF8(errBuf).trim();
                    outErr = "Could not initialize ASIO device " + resolvedName
                           + (drvErr.isNotEmpty() ? (": " + drvErr) : ". Make sure the device is connected and powered on.");
                    return false;
                }

                long numIn = 0, numOut = 0;
                if (drv->getChannels(&numIn, &numOut) != ASE_OK || numIn <= 0)
                {
                    outErr = "ASIO device " + resolvedName + " reports no active input channels.";
                    return false;
                }

                ASIOSampleRate sr = 0.0;
                drv->getSampleRate(&sr);
                if (sr <= 1000.0)
                {
                    if (drv->canSampleRate(48000.0) == ASE_OK)
                    {
                        drv->setSampleRate(48000.0);
                        sr = 48000.0;
                    }
                    else if (drv->canSampleRate(44100.0) == ASE_OK)
                    {
                        drv->setSampleRate(44100.0);
                        sr = 44100.0;
                    }
                    else
                    {
                        drv->getSampleRate(&sr);
                    }
                }
                if (sr <= 1000.0)
                {
                    outErr = "ASIO device " + resolvedName + " did not report a valid sample rate.";
                    return false;
                }

                long minSz = 64, maxSz = 4096, prefSz = 256, gran = 0;
                if (drv->getBufferSize(&minSz, &maxSz, &prefSz, &gran) != ASE_OK)
                {
                    minSz = 64; maxSz = 4096; prefSz = 256;
                }
                const int bufSize = juce::jlimit(32, 8192,
                    static_cast<int>(prefSz > 0 ? prefSz : juce::jlimit(minSz, maxSz, 256L)));

                const int activeCh = juce::jlimit(1, kMaxChannels, static_cast<int>(numIn));
                ctx.driver = drv;
                ctx.activeInputChannels = activeCh;
                ctx.dummyOutputChannels = 0;
                ctx.bufferSize = bufSize;
                ctx.inputSampleTypes.assign(static_cast<size_t>(activeCh), ASIOSTInt32LSB);

                juce::StringArray hwChannelNames;
                int firstBits = 32;
                bool firstIsFloat = false;
                for (int ch = 0; ch < activeCh; ++ch)
                {
                    ASIOChannelInfo ci {};
                    ci.channel = ch;
                    ci.isInput = ASIOTrue;
                    if (drv->getChannelInfo(&ci) == ASE_OK)
                    {
                        ctx.inputSampleTypes[static_cast<size_t>(ch)] = ci.type;
                        if (ch == 0)
                            describeAsioSampleType(ci.type, firstBits, firstIsFloat);
                        const juce::String nm = juce::String::fromUTF8(ci.name).trim();
                        hwChannelNames.add(nm.isNotEmpty() ? nm : ("In " + juce::String(ch + 1)));
                    }
                    else
                    {
                        hwChannelNames.add("In " + juce::String(ch + 1));
                    }
                }

                // Pre-allocate de-interleave scratch BEFORE creating ASIO buffers
                ctx.planarScratch.setSize(activeCh, bufSize, false, true, false);
                for (int ch = 0; ch < activeCh; ++ch)
                    ctx.planarPtrs[ch] = ctx.planarScratch.getWritePointer(ch);

                // Store ASIOCallbacks inside ctx (outlives drv->createBuffers..drv->disposeBuffers),
                // because ASIO drivers retain the raw ASIOCallbacks* pointer rather than copying it!
                ctx.callbacks.bufferSwitch = &apolloAsioBufferSwitch;
                ctx.callbacks.sampleRateDidChange = &apolloAsioSampleRateDidChange;
                ctx.callbacks.asioMessage = &apolloAsioMessage;
                ctx.callbacks.bufferSwitchTimeInfo = &apolloAsioBufferSwitchTimeInfo;

                // Prefer input-only ASIO buffers (verified on Portacapture X8 & Focusrite USB ASIO)
                ctx.bufferInfos.resize(static_cast<size_t>(activeCh));
                for (int ch = 0; ch < activeCh; ++ch)
                {
                    ctx.bufferInfos[static_cast<size_t>(ch)].isInput = ASIOTrue;
                    ctx.bufferInfos[static_cast<size_t>(ch)].channelNum = ch;
                    ctx.bufferInfos[static_cast<size_t>(ch)].buffers[0] = nullptr;
                    ctx.bufferInfos[static_cast<size_t>(ch)].buffers[1] = nullptr;
                }

                ASIOError cbErr = drv->createBuffers(ctx.bufferInfos.data(), activeCh, bufSize, &ctx.callbacks);
                if (cbErr != ASE_OK && numOut > 0)
                {
                    // Fallback for ASIO drivers that require at least 1 output buffer to start
                    const int dummyOut = juce::jlimit(1, 2, static_cast<int>(numOut));
                    ctx.dummyOutputChannels = dummyOut;
                    ctx.outputSampleTypes.assign(static_cast<size_t>(dummyOut), ASIOSTInt32LSB);
                    ctx.bufferInfos.resize(static_cast<size_t>(activeCh + dummyOut));
                    for (int o = 0; o < dummyOut; ++o)
                    {
                        ASIOChannelInfo oci {};
                        oci.channel = o;
                        oci.isInput = ASIOFalse;
                        if (drv->getChannelInfo(&oci) == ASE_OK)
                            ctx.outputSampleTypes[static_cast<size_t>(o)] = oci.type;

                        auto& bi = ctx.bufferInfos[static_cast<size_t>(activeCh + o)];
                        bi.isInput = ASIOFalse;
                        bi.channelNum = o;
                        bi.buffers[0] = nullptr;
                        bi.buffers[1] = nullptr;
                    }
                    cbErr = drv->createBuffers(ctx.bufferInfos.data(), activeCh + dummyOut, bufSize, &ctx.callbacks);
                }

                if (cbErr != ASE_OK)
                {
                    outErr = "ASIO createBuffers failed on " + resolvedName
                           + " (code=" + juce::String(static_cast<int>(cbErr)) + ").";
                    return false;
                }
                buffersCreated = true;
                ctx.supportsOutputReady = (drv->outputReady() == ASE_OK);

                // Register active ASIO metadata so concurrent UI enumeration never re-opens this driver
                CaptureDeviceInfo activeInfo;
                activeInfo.id = resolvedId;
                activeInfo.name = resolvedName;
                activeInfo.nativeSampleRate = sr;
                activeInfo.numChannels = activeCh;
                activeInfo.bitsPerSample = firstBits;
                activeInfo.isFloat = firstIsFloat;
                activeInfo.isDefault = false;
                activeInfo.isBluetoothHint = isLikelyBluetoothDeviceName(resolvedName);
                activeInfo.isAsio = true;
                activeInfo.channelNames = hwChannelNames;
                registerActiveAsioDevice(activeInfo);

                sharedState->resetStream(sr, activeCh, resolvedId, resolvedName, bufSize, false, true, hwChannelNames);
                gActiveAsioCtx.store(&ctx, std::memory_order_release);

                const ASIOError startErr = drv->start();
                if (startErr != ASE_OK)
                {
                    sharedState->active.store(false, std::memory_order_release);
                    outErr = "ASIO start failed on " + resolvedName
                           + " (code=" + juce::String(static_cast<int>(startErr)) + ").";
                    return false;
                }

                started = true;
                sharedState->liveRunning.store(true, std::memory_order_release);
                return true;
            };

            auto waitInterruptibleMs = [&](int ms) -> bool
            {
                if (session->stopRequested.load(std::memory_order_acquire))
                    return false;
                if (session->stopEvent != nullptr)
                {
                    const DWORD wr = MsgWaitForMultipleObjects(1, &session->stopEvent, FALSE,
                                                               static_cast<DWORD>(juce::jmax(1, ms)), QS_ALLINPUT);
                    if (wr == WAIT_OBJECT_0 || session->stopRequested.load(std::memory_order_acquire))
                        return false;
                    MSG msg {};
                    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
                    {
                        TranslateMessage(&msg);
                        DispatchMessageW(&msg);
                    }
                    return !session->stopRequested.load(std::memory_order_acquire);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(ms));
                return !session->stopRequested.load(std::memory_order_acquire);
            };

            do
            {
                juce::String clsidStr = matchedAsioEntry.clsidString;
                resolvedName = matchedAsioEntry.description.isNotEmpty()
                    ? matchedAsioEntry.description
                    : matchedAsioEntry.subkeyName;

                if (clsidStr.isEmpty() && targetTrimmed.startsWithIgnoreCase("asio://"))
                {
                    clsidStr = targetTrimmed.substring(7).trim();
                    if (resolvedName.isEmpty())
                        resolvedName = clsidStr;
                }

                if (clsidStr.isEmpty())
                {
                    notifyStartup("Selected Windows ASIO input driver not found: " + targetTrimmed);
                    break;
                }

                resolvedId = "asio://" + clsidStr;

                if (FAILED(CLSIDFromString(clsidStr.toWideCharPointer(), &clsid)))
                {
                    notifyStartup("Invalid ASIO driver CLSID for " + resolvedName + ".");
                    break;
                }

                juce::String openErr;
                if (!openAndStartAsio(openErr))
                {
                    notifyStartup(openErr.isNotEmpty() ? openErr : ("Independent ASIO capture failed on " + resolvedName));
                    break;
                }

                notifyStartup({});

                int64_t streamStartMs = steadyNowMs();
                bool attemptedStallRecovery = false;

                // Pump STA messages while waiting cleanly on stopEvent / ASIO reset wakeEvent
                while (!session->stopRequested.load(std::memory_order_acquire))
                {
                    HANDLE waits[2] {};
                    DWORD waitCount = 0;
                    if (session->stopEvent != nullptr)
                        waits[waitCount++] = session->stopEvent;
                    if (wakeEvent != nullptr)
                        waits[waitCount++] = wakeEvent;

                    if (waitCount > 0)
                    {
                        const DWORD wr = MsgWaitForMultipleObjects(waitCount, waits, FALSE, 25, QS_ALLINPUT);
                        if (wr == WAIT_OBJECT_0 && session->stopEvent != nullptr)
                            break;
                    }
                    else
                    {
                        std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    }

                    MSG msg {};
                    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
                    {
                        TranslateMessage(&msg);
                        DispatchMessageW(&msg);
                    }

                    if (session->stopRequested.load(std::memory_order_acquire))
                        break;

                    const int64_t nowMs = steadyNowMs();
                    const uint64_t cbCount = ctx.callbackCount.load(std::memory_order_relaxed);
                    const int64_t lastCbMs = ctx.lastCallbackMs.load(std::memory_order_acquire);
                    const int64_t sinceLastCb = nowMs - lastCbMs;
                    const bool frozenDma = ctx.frozenBufferDetected.exchange(false, std::memory_order_acq_rel);
                    const bool driverResetReq = ctx.resetRequested.exchange(false, std::memory_order_acq_rel);

                    if (sinceLastCb > 120 || frozenDma || driverResetReq)
                    {
                        sharedState->mutedForReset.store(true, std::memory_order_release);
                        sharedState->clearLivePeaks();
                    }
                    else if (cbCount > 0 && sharedState->mutedForReset.load(std::memory_order_acquire))
                    {
                        sharedState->mutedForReset.store(false, std::memory_order_release);
                    }

                    // Healthy ASIO callbacks arrive every 5-42 ms; >600 ms silence after streaming
                    // started (or >2500 ms before the very first callback) indicates USB disconnect/stall.
                    const bool stallDetected = (cbCount > 0 && sinceLastCb > 600)
                                            || (cbCount == 0 && (nowMs - streamStartMs) > 2500);

                    if (driverResetReq || stallDetected || frozenDma)
                    {
                        sharedState->mutedForReset.store(true, std::memory_order_release);
                        sharedState->clearLivePeaks();
                        sharedState->active.store(false, std::memory_order_release);
                        sharedState->waitForNoActiveConsumers(50);
                        sharedState->fifo.reset();

                        teardownAsioDriver();

                        // On physical USB unplug (stall or frozen DMA), stop cleanly right away without
                        // retry-spamming the unplugged driver (which causes audible pops). Only attempt
                        // automatic in-place reopen on an explicit driver reset / mode-switch request.
                        if (stallDetected || frozenDma || attemptedStallRecovery)
                        {
                            if (!session->stopRequested.load(std::memory_order_acquire))
                            {
                                sharedState->setError("ASIO input disconnected (" + resolvedName
                                                      + "). Reconnect device or choose another input in Audio Settings.");
                            }
                            break;
                        }

                        attemptedStallRecovery = true;
                        bool recovered = false;
                        juce::String reopenErr;
                        if (waitInterruptibleMs(250) && openAndStartAsio(reopenErr))
                        {
                            recovered = true;
                            streamStartMs = steadyNowMs();
                            attemptedStallRecovery = false;
                        }
                        else
                        {
                            teardownAsioDriver();
                        }

                        if (!recovered)
                        {
                            if (!session->stopRequested.load(std::memory_order_acquire))
                            {
                                sharedState->setError("ASIO input reset failed (" + resolvedName + ")"
                                                      + (reopenErr.isNotEmpty() ? (": " + reopenErr) : "."));
                            }
                            break;
                        }
                    }
                }
            } while (false);

            if (!startupNotified)
                notifyStartup("Independent ASIO capture failed to initialize.");

            cleanupAsio();
        });

        if (startupFut.wait_for(std::chrono::milliseconds(safeTimeoutMs)) == std::future_status::ready)
        {
            const juce::String err = startupFut.get();
            if (err.isNotEmpty())
            {
                stop();
                return err;
            }
            return {};
        }

        session->requestStop();
        if (captureThread.joinable())
            captureThread.detach();
        activeSession.reset();

        const juce::String timeoutErr = "Independent ASIO input '" + deviceIdOrName
            + "' did not respond within " + juce::String(safeTimeoutMs) + " ms.";
        state->setError(timeoutErr);
        return timeoutErr;
    }
   #endif

    auto session = std::make_shared<CaptureSession>();
    auto sharedState = state;
    auto startupProm = std::make_shared<std::promise<juce::String>>();
    auto startupFut = startupProm->get_future();

    activeSession = session;

    captureThread = std::thread([sharedState, session, startupProm, deviceIdOrName]()
    {
        bool startupNotified = false;
        auto notifyStartup = [&](const juce::String& err)
        {
            if (!startupNotified)
            {
                startupNotified = true;
                if (err.isNotEmpty())
                    sharedState->setError(err);
                try { startupProm->set_value(err); } catch (...) {}
            }
        };

        const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        const bool comInitHere = SUCCEEDED(comHr);

        IMMDeviceEnumerator* enumerator = nullptr;
        IMMDevice* captureDevice = nullptr;
        IAudioClient* audioClient = nullptr;
        IAudioCaptureClient* captureClient = nullptr;
        WAVEFORMATEX* mixFormat = nullptr;
        HANDLE audioEvent = nullptr;
        bool clientStarted = false;

        auto cleanup = [&]()
        {
            sharedState->liveRunning.store(false, std::memory_order_release);
            if (!sharedState->syntheticMode.load(std::memory_order_acquire))
            {
                sharedState->active.store(false, std::memory_order_release);
                sharedState->clearLivePeaks();
            }

            if (clientStarted && audioClient != nullptr)
                audioClient->Stop();
            if (captureClient != nullptr) { captureClient->Release(); captureClient = nullptr; }
            if (audioClient != nullptr)   { audioClient->Release();   audioClient = nullptr; }
            if (mixFormat != nullptr)     { CoTaskMemFree(mixFormat); mixFormat = nullptr; }
            if (captureDevice != nullptr) { captureDevice->Release(); captureDevice = nullptr; }
            if (enumerator != nullptr)    { enumerator->Release();    enumerator = nullptr; }
            if (audioEvent != nullptr)    { CloseHandle(audioEvent);  audioEvent = nullptr; }
            if (comInitHere)              CoUninitialize();
            session->signalExited();
        };

        do
        {
            HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                          __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&enumerator));
            if (FAILED(hr) || enumerator == nullptr)
            {
                notifyStartup("WASAPI device enumerator is unavailable.");
                break;
            }

            const juce::String target = deviceIdOrName.trim();
            if (target.isNotEmpty())
            {
                // 1. Exact endpoint ID lookup
                if (FAILED(enumerator->GetDevice(target.toWideCharPointer(), &captureDevice)))
                    captureDevice = nullptr;

                // 2. Friendly-name case-insensitive match across active capture endpoints
                if (captureDevice == nullptr)
                {
                    IMMDeviceCollection* col = nullptr;
                    if (SUCCEEDED(enumerator->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &col))
                        && col != nullptr)
                    {
                        UINT count = 0;
                        col->GetCount(&count);
                        for (UINT i = 0; i < count; ++i)
                        {
                            IMMDevice* dev = nullptr;
                            if (SUCCEEDED(col->Item(i, &dev)) && dev != nullptr)
                            {
                                const juce::String devName = readFriendlyName(dev);
                                const juce::String devId = readDeviceId(dev);
                                if (devId == target || devName.equalsIgnoreCase(target))
                                {
                                    captureDevice = dev;
                                    dev = nullptr;
                                }
                                if (dev != nullptr)
                                    dev->Release();
                                if (captureDevice != nullptr)
                                    break;
                            }
                        }
                        col->Release();
                    }
                }

                if (captureDevice == nullptr)
                {
                    notifyStartup("Selected Windows audio input device not found: " + target);
                    break;
                }
            }
            else
            {
                hr = enumerator->GetDefaultAudioEndpoint(eCapture, eMultimedia, &captureDevice);
                if (FAILED(hr) || captureDevice == nullptr)
                {
                    notifyStartup("No active Windows audio capture endpoint detected.");
                    break;
                }
            }

            const juce::String resolvedId = readDeviceId(captureDevice);
            juce::String resolvedName = readFriendlyName(captureDevice);
            if (resolvedName.isEmpty())
                resolvedName = target.isNotEmpty() ? target : juce::String("Windows Capture Device");

            hr = captureDevice->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                         reinterpret_cast<void**>(&audioClient));
            if (FAILED(hr) || audioClient == nullptr)
            {
                notifyStartup("Could not activate WASAPI capture client for " + resolvedName + ".");
                break;
            }

            // CRITICAL: Always query and use the capture endpoint's OWN native mix format.
            // Never force Apollo's output sample rate onto an independent capture interface.
            hr = audioClient->GetMixFormat(&mixFormat);
            if (FAILED(hr) || mixFormat == nullptr)
            {
                notifyStartup("Could not query native mix format for " + resolvedName + ".");
                break;
            }

            double sampleRate = 48000.0;
            int rawChannels = 0;
            int bitsPerSample = 0;
            bool isFloat = false;
            bool isPcm = false;
            parseWaveFormat(mixFormat, sampleRate, rawChannels, bitsPerSample, isFloat, isPcm);

            if (sampleRate <= 0.0 || rawChannels <= 0 || (!isFloat && !isPcm))
            {
                notifyStartup("Unsupported WASAPI capture format on " + resolvedName + ".");
                break;
            }

            REFERENCE_TIME defaultPeriod = 100000; // 10 ms fallback
            REFERENCE_TIME minPeriod = 30000;
            audioClient->GetDevicePeriod(&defaultPeriod, &minPeriod);
            if (defaultPeriod <= 0)
                defaultPeriod = 100000;

            const REFERENCE_TIME bufferDuration = std::max<REFERENCE_TIME>(defaultPeriod * 4, 400000); // >= 40 ms
            const int periodFrames = juce::jmax(
                64,
                static_cast<int>(std::llround((static_cast<double>(defaultPeriod) / 10000000.0) * sampleRate)));

            bool usingEventMode = false;
            audioEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
            if (audioEvent != nullptr)
            {
                hr = audioClient->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                             AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
                                             bufferDuration,
                                             0,
                                             mixFormat,
                                             nullptr);
                if (SUCCEEDED(hr))
                {
                    hr = audioClient->SetEventHandle(audioEvent);
                    if (SUCCEEDED(hr))
                        usingEventMode = true;
                }
            }

            if (!usingEventMode)
            {
                // Some virtual or USB audio drivers reject EVENTCALLBACK; re-activate and open in polling mode.
                audioClient->Release();
                audioClient = nullptr;
                hr = captureDevice->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                             reinterpret_cast<void**>(&audioClient));
                if (FAILED(hr) || audioClient == nullptr)
                {
                    notifyStartup("Could not re-activate WASAPI client for " + resolvedName + ".");
                    break;
                }

                hr = audioClient->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                             0,
                                             bufferDuration,
                                             0,
                                             mixFormat,
                                             nullptr);
                if (FAILED(hr))
                {
                    notifyStartup("WASAPI capture initialize failed on " + resolvedName
                                  + " (hr=0x" + juce::String::toHexString(static_cast<int>(hr)) + ").");
                    break;
                }
            }

            hr = audioClient->GetService(__uuidof(IAudioCaptureClient),
                                         reinterpret_cast<void**>(&captureClient));
            if (FAILED(hr) || captureClient == nullptr)
            {
                notifyStartup("Could not acquire WASAPI capture stream on " + resolvedName + ".");
                break;
            }

            const int activeChannels = juce::jlimit(1, kMaxChannels, rawChannels);
            sharedState->resetStream(sampleRate, activeChannels, resolvedId, resolvedName, periodFrames, false);

            hr = audioClient->Start();
            if (FAILED(hr))
            {
                sharedState->active.store(false, std::memory_order_release);
                notifyStartup("WASAPI capture start failed on " + resolvedName
                              + " (hr=0x" + juce::String::toHexString(static_cast<int>(hr)) + ").");
                break;
            }

            clientStarted = true;
            sharedState->liveRunning.store(true, std::memory_order_release);
            notifyStartup({});

            // Pre-allocate de-interleave planar scratch outside packet loop
            constexpr int kInitialPlanarFrames = 4096;
            juce::AudioBuffer<float> planarScratch(activeChannels, kInitialPlanarFrames);
            float* planarPtrs[kMaxChannels] {};
            for (int ch = 0; ch < activeChannels; ++ch)
                planarPtrs[ch] = planarScratch.getWritePointer(ch);

            int64_t lastPacketMs = steadyNowMs();
            while (!session->stopRequested.load(std::memory_order_acquire))
            {
                if (usingEventMode && audioEvent != nullptr && session->stopEvent != nullptr)
                {
                    HANDLE waits[2] = { session->stopEvent, audioEvent };
                    const DWORD waitRes = WaitForMultipleObjects(2, waits, FALSE, 20);
                    if (waitRes == WAIT_OBJECT_0)
                        break;
                }
                else
                {
                    UINT32 pending = 0;
                    hr = captureClient->GetNextPacketSize(&pending);
                    if (FAILED(hr))
                    {
                        sharedState->setError("Audio input device disconnected: " + resolvedName);
                        break;
                    }
                    if (pending == 0)
                    {
                        if (steadyNowMs() - lastPacketMs > 250)
                            sharedState->clearLivePeaks();
                        if (session->stopEvent != nullptr)
                        {
                            if (WaitForSingleObject(session->stopEvent, 4) == WAIT_OBJECT_0)
                                break;
                        }
                        else
                        {
                            std::this_thread::sleep_for(std::chrono::milliseconds(4));
                        }
                        continue;
                    }
                }

                UINT32 packetFrames = 0;
                hr = captureClient->GetNextPacketSize(&packetFrames);
                if (FAILED(hr))
                {
                    sharedState->setError("Audio input device disconnected: " + resolvedName);
                    break;
                }
                if (packetFrames == 0 && (steadyNowMs() - lastPacketMs) > 250)
                    sharedState->clearLivePeaks();

                bool deviceError = false;
                while (packetFrames > 0 && !session->stopRequested.load(std::memory_order_acquire))
                {
                    BYTE* data = nullptr;
                    UINT32 numFrames = 0;
                    DWORD flags = 0;
                    hr = captureClient->GetBuffer(&data, &numFrames, &flags, nullptr, nullptr);
                    if (FAILED(hr))
                    {
                        sharedState->setError("Audio input read error on " + resolvedName);
                        deviceError = true;
                        break;
                    }

                    if (numFrames > 0)
                    {
                        const int nFrames = static_cast<int>(numFrames);
                        if (planarScratch.getNumSamples() < nFrames)
                        {
                            planarScratch.setSize(activeChannels, nFrames, false, false, false);
                            for (int ch = 0; ch < activeChannels; ++ch)
                                planarPtrs[ch] = planarScratch.getWritePointer(ch);
                        }

                        if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0 || data == nullptr)
                        {
                            for (int ch = 0; ch < activeChannels; ++ch)
                                std::memset(planarPtrs[ch], 0, static_cast<size_t>(nFrames) * sizeof(float));
                        }
                        else if (isFloat && bitsPerSample == 32)
                        {
                            const auto* src = reinterpret_cast<const float*>(data);
                            for (int f = 0; f < nFrames; ++f)
                            {
                                const float* frame = src + static_cast<size_t>(f) * static_cast<size_t>(rawChannels);
                                for (int ch = 0; ch < activeChannels; ++ch)
                                    planarPtrs[ch][f] = frame[ch];
                            }
                        }
                        else if (isPcm && bitsPerSample == 16)
                        {
                            const auto* src = reinterpret_cast<const int16_t*>(data);
                            constexpr float kScale16 = 1.0f / 32768.0f;
                            for (int f = 0; f < nFrames; ++f)
                            {
                                const int16_t* frame = src + static_cast<size_t>(f) * static_cast<size_t>(rawChannels);
                                for (int ch = 0; ch < activeChannels; ++ch)
                                    planarPtrs[ch][f] = static_cast<float>(frame[ch]) * kScale16;
                            }
                        }
                        else if (isPcm && bitsPerSample == 32)
                        {
                            // Covers both 32-bit int PCM and 24-bit-in-32-bit MSB-aligned WASAPI containers
                            const auto* src = reinterpret_cast<const int32_t*>(data);
                            constexpr float kScale32 = 1.0f / 2147483648.0f;
                            for (int f = 0; f < nFrames; ++f)
                            {
                                const int32_t* frame = src + static_cast<size_t>(f) * static_cast<size_t>(rawChannels);
                                for (int ch = 0; ch < activeChannels; ++ch)
                                    planarPtrs[ch][f] = static_cast<float>(frame[ch]) * kScale32;
                            }
                        }
                        else if (isPcm && bitsPerSample == 24)
                        {
                            constexpr float kScale24 = 1.0f / 8388608.0f;
                            const size_t frameBytes = static_cast<size_t>(rawChannels) * 3u;
                            for (int f = 0; f < nFrames; ++f)
                            {
                                const BYTE* frame = data + static_cast<size_t>(f) * frameBytes;
                                for (int ch = 0; ch < activeChannels; ++ch)
                                {
                                    const BYTE* p = frame + static_cast<size_t>(ch) * 3u;
                                    int32_t v = (static_cast<int32_t>(p[0]))
                                              | (static_cast<int32_t>(p[1]) << 8)
                                              | (static_cast<int32_t>(p[2]) << 16);
                                    if ((v & 0x00800000) != 0)
                                        v |= static_cast<int32_t>(0xFF000000u);
                                    planarPtrs[ch][f] = static_cast<float>(v) * kScale24;
                                }
                            }
                        }
                        else
                        {
                            for (int ch = 0; ch < activeChannels; ++ch)
                                std::memset(planarPtrs[ch], 0, static_cast<size_t>(nFrames) * sizeof(float));
                        }

                        sharedState->pushPlanarFrames(planarPtrs, activeChannels, nFrames);
                        lastPacketMs = steadyNowMs();
                    }

                    captureClient->ReleaseBuffer(numFrames);

                    packetFrames = 0;
                    if (FAILED(captureClient->GetNextPacketSize(&packetFrames)))
                    {
                        sharedState->setError("Audio input device disconnected: " + resolvedName);
                        deviceError = true;
                        break;
                    }
                }

                if (deviceError)
                    break;
            }
        } while (false);

        if (!startupNotified)
            notifyStartup("Independent WASAPI capture failed to initialize.");

        cleanup();
    });

    if (startupFut.wait_for(std::chrono::milliseconds(safeTimeoutMs)) == std::future_status::ready)
    {
        const juce::String err = startupFut.get();
        if (err.isNotEmpty())
        {
            stop();
            return err;
        }
        return {};
    }

    // Driver stalled during Initialize/Start: signal stop & detach safely (sharedState/session keep memory alive)
    session->requestStop();
    if (captureThread.joinable())
        captureThread.detach();
    activeSession.reset();

    const juce::String timeoutErr = "Independent audio input '" + deviceIdOrName
        + "' did not respond within " + juce::String(safeTimeoutMs)
        + " ms (Windows capture driver stalled).";
    state->setError(timeoutErr);
    return timeoutErr;
#endif
}

void IndependentAudioInput::stop()
{
    std::lock_guard<std::recursive_mutex> lifecycleLock(lifecycleMutex);
    if (activeSession)
    {
        auto session = activeSession;
        session->requestStop();
        if (captureThread.joinable())
        {
            if (session->exitedFuture.wait_for(std::chrono::milliseconds(kDefaultStopTimeoutMs))
                == std::future_status::ready)
            {
                captureThread.join();
            }
            else
            {
                // Bounded teardown: never stall app exit on a wedged Windows capture driver
                captureThread.detach();
            }
        }
        activeSession.reset();
    }
    else if (captureThread.joinable())
    {
        captureThread.join();
    }

    state->liveRunning.store(false, std::memory_order_release);
    state->syntheticMode.store(false, std::memory_order_release);
    state->asioMode.store(false, std::memory_order_release);
    state->active.store(false, std::memory_order_release);
    state->waitForNoActiveConsumers(50);
    state->clearLivePeaks();
    state->fifo.reset();
}

bool IndependentAudioInput::isRunning() const noexcept
{
    return state->liveRunning.load(std::memory_order_acquire);
}

bool IndependentAudioInput::isActive() const noexcept
{
    return state->active.load(std::memory_order_acquire);
}

bool IndependentAudioInput::isUsingAsio() const noexcept
{
    return state->active.load(std::memory_order_acquire)
        && state->asioMode.load(std::memory_order_acquire);
}

//==============================================================================
// Audio-Thread Lock-Free Pull & Resampling
//==============================================================================

int IndependentAudioInput::pullResampledBlock(juce::AudioBuffer<float>& dest,
                                              int numSamples,
                                              double destSampleRate) noexcept
{
    if (numSamples <= 0 || destSampleRate <= 0.0)
        return 0;

    if (!state->active.load(std::memory_order_acquire))
        return 0;

    // Lock-free consumer handshake so stop() / resetStream() never call fifo.reset()
    // concurrently with an in-flight audio callback reading from the SPSC ring.
    state->activeConsumers.fetch_add(1, std::memory_order_acq_rel);
    struct ConsumerGuard
    {
        std::atomic<int>& count;
        ~ConsumerGuard() noexcept { count.fetch_sub(1, std::memory_order_release); }
    } consumerGuard { state->activeConsumers };

    if (!state->active.load(std::memory_order_acquire))
        return 0;

    const int activeCh = juce::jlimit(0, kMaxChannels, state->numChannels.load(std::memory_order_acquire));
    const double inSR = state->nativeSampleRate.load(std::memory_order_acquire);
    const int outCh = juce::jmin(activeCh, dest.getNumChannels());
    const int outSamples = juce::jmin(numSamples, dest.getNumSamples());

    if (outCh <= 0 || outSamples <= 0 || inSR <= 1000.0)
        return 0;

    // Reset consumer interpolators if producer opened a fresh stream generation
    const uint64_t gen = state->streamGeneration.load(std::memory_order_acquire);
    if (gen != consumerGeneration)
    {
        for (auto& r : resamplers)
            r.reset();
        consumerPrimed = false;
        consumerGeneration = gen;
    }

    auto fadeOutToSilence = [&]() noexcept
    {
        const int fadeLen = juce::jmin(64, outSamples);
        for (int ch = 0; ch < outCh; ++ch)
        {
            float* dst = dest.getWritePointer(ch);
            const float startVal = consumerWasAudible ? consumerLastSamples[static_cast<size_t>(ch)] : 0.0f;
            if (std::abs(startVal) > 1e-6f && fadeLen > 0)
            {
                const float invLen = 1.0f / static_cast<float>(fadeLen);
                for (int i = 0; i < fadeLen; ++i)
                    dst[i] = startVal * (1.0f - static_cast<float>(i + 1) * invLen);
                if (fadeLen < outSamples)
                    juce::FloatVectorOperations::clear(dst + fadeLen, outSamples - fadeLen);
            }
            else
            {
                juce::FloatVectorOperations::clear(dst, outSamples);
            }
            consumerLastSamples[static_cast<size_t>(ch)] = 0.0f;
        }
        consumerWasAudible = false;
    };

    if (state->mutedForReset.load(std::memory_order_acquire))
    {
        consumerPrimed = false;
        fadeOutToSilence();
        return outCh;
    }

    const double baseRatio = inSR / destSampleRate;
    const int blockInFrames = static_cast<int>(std::ceil(static_cast<double>(outSamples) * baseRatio)) + 64;
    const int targetFill = juce::jlimit(256, kRingCapacityFrames / 8,
                                        juce::jmax(computeTargetFillFrames(inSR), blockInFrames));

    int avail = state->fifo.getNumReady();

    // Overflow guard: if capture gets far ahead (> 4x target fill), drop oldest frames cleanly
    const int overflowThreshold = juce::jmin(kRingCapacityFrames - 1024, targetFill * 4);
    if (avail > overflowThreshold)
    {
        const int dropFrames = avail - targetFill * 2;
        if (dropFrames > 0)
        {
            state->fifo.finishedRead(dropFrames);
            state->overflowCount.fetch_add(1, std::memory_order_relaxed);
            avail = state->fifo.getNumReady();
        }
    }

    // Gentle clock-drift servo (+/-0.2% max trim outside a +/-35% deadband around targetFill)
    double speedRatio = baseRatio;
    const double fillError = static_cast<double>(avail - targetFill);
    const double deadband = static_cast<double>(targetFill) * 0.35;
    if (std::abs(fillError) > deadband)
    {
        const double excessErr = (fillError > 0.0) ? (fillError - deadband) : (fillError + deadband);
        const double normErr = juce::jlimit(-1.0, 1.0, excessErr / static_cast<double>(targetFill * 2));
        speedRatio = baseRatio * (1.0 + normErr * 0.002);
    }

    const int maxNeeded = static_cast<int>(std::ceil(static_cast<double>(outSamples) * speedRatio)) + 8;

    // Startup / post-underflow prime gate: wait until at least half target fill and one full block are buffered
    if (!consumerPrimed)
    {
        const int primeThreshold = juce::jmin(kRingCapacityFrames / 4, juce::jmax(targetFill / 2, maxNeeded));
        if (avail < primeThreshold)
        {
            fadeOutToSilence();
            return outCh;
        }
        consumerPrimed = true;
    }

    // Complete underflow guard: ramp smoothly to silence (no hard-step pop) and re-prime
    if (avail <= 0)
    {
        state->underflowCount.fetch_add(1, std::memory_order_relaxed);
        consumerPrimed = false;
        fadeOutToSilence();
        return outCh;
    }

    const int toStage = juce::jmin(avail, juce::jmin(kScratchInputFrames, maxNeeded));

    int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
    state->fifo.prepareToRead(toStage, start1, size1, start2, size2);
    const int staged = size1 + size2;

    if (staged <= 0)
    {
        state->underflowCount.fetch_add(1, std::memory_order_relaxed);
        consumerPrimed = false;
        fadeOutToSilence();
        return outCh;
    }

    // Stage contiguous per-channel slice into pre-allocated scratch (zero allocs)
    for (int ch = 0; ch < outCh; ++ch)
    {
        const float* ringPtr = state->ringBuffer.getReadPointer(ch);
        float* scratchPtr = resampleInputScratch.getWritePointer(ch);
        if (size1 > 0)
            std::memcpy(scratchPtr, ringPtr + start1, static_cast<size_t>(size1) * sizeof(float));
        if (size2 > 0)
            std::memcpy(scratchPtr + size1, ringPtr + start2, static_cast<size_t>(size2) * sizeof(float));
    }

    // Step all channels in lockstep using channel 0's exact consumed count
    int consumed = 0;
    for (int ch = 0; ch < outCh; ++ch)
    {
        const int chUsed = resamplers[static_cast<size_t>(ch)].process(
            speedRatio,
            resampleInputScratch.getReadPointer(ch),
            dest.getWritePointer(ch),
            outSamples,
            staged,
            0);
        if (ch == 0)
            consumed = chUsed;
    }

    // Smooth 64-sample fade-in whenever resuming from silence/underflow to prevent pops
    if (!consumerWasAudible)
    {
        const int fadeLen = juce::jmin(64, outSamples);
        const float invLen = 1.0f / static_cast<float>(juce::jmax(1, fadeLen));
        for (int ch = 0; ch < outCh; ++ch)
        {
            float* dst = dest.getWritePointer(ch);
            for (int i = 0; i < fadeLen; ++i)
                dst[i] *= static_cast<float>(i + 1) * invLen;
        }
    }

    for (int ch = 0; ch < outCh; ++ch)
        consumerLastSamples[static_cast<size_t>(ch)] = dest.getSample(ch, outSamples - 1);
    consumerWasAudible = true;

    consumed = juce::jlimit(0, staged, consumed);
    state->fifo.finishedRead(consumed);

    // If we ran dry mid-block, record underflow and re-prime cleanly on next block
    if (staged < maxNeeded && state->fifo.getNumReady() == 0)
    {
        state->underflowCount.fetch_add(1, std::memory_order_relaxed);
        consumerPrimed = false;
    }

    return outCh;
}

//==============================================================================
// Metadata, Latency & Metering
//==============================================================================

double IndependentAudioInput::getNativeSampleRate() const noexcept
{
    return state->nativeSampleRate.load(std::memory_order_acquire);
}

int IndependentAudioInput::getNumChannels() const noexcept
{
    return state->numChannels.load(std::memory_order_acquire);
}

int IndependentAudioInput::getWasapiPeriodFrames() const noexcept
{
    return state->wasapiPeriodFrames.load(std::memory_order_acquire);
}

int IndependentAudioInput::getEstimatedInputLatencySamples(double destSampleRate) const noexcept
{
    if (!state->active.load(std::memory_order_acquire))
        return 0;

    const double inSR = state->nativeSampleRate.load(std::memory_order_acquire);
    const double outSR = (destSampleRate > 1000.0) ? destSampleRate : inSR;
    if (inSR <= 1000.0 || outSR <= 1000.0)
        return 0;

    const int periodFrames = state->wasapiPeriodFrames.load(std::memory_order_acquire);
    const int targetFill = computeTargetFillFrames(inSR);
    const double totalInFrames = static_cast<double>(periodFrames + targetFill);
    return juce::jmax(0, static_cast<int>(std::llround(totalInFrames * (outSR / inSR))));
}

juce::String IndependentAudioInput::getActiveDeviceId() const
{
    std::lock_guard<std::mutex> lock(state->infoMutex);
    return state->activeDeviceId;
}

juce::String IndependentAudioInput::getActiveDeviceName() const
{
    std::lock_guard<std::mutex> lock(state->infoMutex);
    return state->activeDeviceName;
}

juce::String IndependentAudioInput::getLastError() const
{
    return state->getError();
}

void IndependentAudioInput::clearLastError()
{
    state->setError({});
}

juce::StringArray IndependentAudioInput::getChannelNames() const
{
    juce::StringArray names;
    const int n = getNumChannels();
    if (n <= 0 || !isActive())
        return names;

    {
        std::lock_guard<std::mutex> lock(state->infoMutex);
        if (state->hardwareChannelNames.size() >= n)
        {
            for (int ch = 0; ch < n; ++ch)
                names.add(state->hardwareChannelNames[ch]);
            return names;
        }
    }

    const juce::String devName = getActiveDeviceName();
    juce::String prefix = "Input";
    if (devName.isNotEmpty())
    {
        const int paren = devName.indexOfChar('(');
        prefix = (paren > 0) ? devName.substring(0, paren).trim() : devName.trim();
        if (prefix.length() > 10)
            prefix = prefix.substring(0, 10).trim();
        if (prefix.isEmpty())
            prefix = "Input";
    }

    for (int ch = 0; ch < n; ++ch)
        names.add(prefix + " " + juce::String(ch + 1));

    return names;
}

float IndependentAudioInput::getLiveInputPeak() const noexcept
{
    return state->liveInputPeak.load(std::memory_order_relaxed);
}

float IndependentAudioInput::getLiveInputRms() const noexcept
{
    return state->liveInputRms.load(std::memory_order_relaxed);
}

float IndependentAudioInput::getChannelPeak(int channelIndex) const noexcept
{
    if (channelIndex < 0 || channelIndex >= kMaxChannels)
        return 0.0f;
    return state->channelPeaks[static_cast<size_t>(channelIndex)].load(std::memory_order_relaxed);
}

int IndependentAudioInput::getActivePeakChannelIndex() const noexcept
{
    return state->activePeakChannel.load(std::memory_order_relaxed);
}

uint64_t IndependentAudioInput::getUnderflowCount() const noexcept
{
    return state->underflowCount.load(std::memory_order_relaxed);
}

uint64_t IndependentAudioInput::getOverflowCount() const noexcept
{
    return state->overflowCount.load(std::memory_order_relaxed);
}

int IndependentAudioInput::getRingAvailableFrames() const noexcept
{
    return state->fifo.getNumReady();
}

//==============================================================================
// Headless Synthetic Test API
//==============================================================================

void IndependentAudioInput::prepareForSyntheticInput(double sourceSampleRate,
                                                     int numChannels,
                                                     const juce::String& deviceName,
                                                     int simulatedPeriodFrames)
{
    std::lock_guard<std::recursive_mutex> lifecycleLock(lifecycleMutex);
    stop();
    state->resetStream(sourceSampleRate,
                       numChannels,
                       "synthetic://" + deviceName,
                       deviceName,
                       simulatedPeriodFrames,
                       true);
}

int IndependentAudioInput::pushSyntheticSamples(const juce::AudioBuffer<float>& source,
                                                int startSample,
                                                int numSamples) noexcept
{
    if (!state->active.load(std::memory_order_acquire)
        || source.getNumChannels() <= 0
        || startSample < 0
        || numSamples <= 0
        || startSample + numSamples > source.getNumSamples())
    {
        return 0;
    }

    const int nCh = juce::jmin(kMaxChannels, source.getNumChannels());
    const float* ptrs[kMaxChannels] {};
    for (int ch = 0; ch < nCh; ++ch)
        ptrs[ch] = source.getReadPointer(ch, startSample);

    return state->pushPlanarFrames(ptrs, nCh, numSamples);
}

void IndependentAudioInput::stopSyntheticInput()
{
    stop();
}

} // namespace mmg
