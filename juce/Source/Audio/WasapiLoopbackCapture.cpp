/*
  ==============================================================================

    WasapiLoopbackCapture.cpp

    Native Windows WASAPI loopback implementation for profiling & sampling
    external audio sources (YouTube in browser, Spotify, Apple Music, Tidal,
    and all desktop music applications) directly into Apollo.

    Supports both:
    - Classic default-endpoint WASAPI loopback (Windows 7+)
    - Per-application WASAPI Process Loopback (Windows 10 build 20348+ / Win 11)
      via ActivateAudioInterfaceAsync + AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK,
      with process-tree root resolution for multi-process browsers (Chrome/Edge/Brave).

  ==============================================================================
*/

#include "WasapiLoopbackCapture.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>
#include <unordered_map>
#include <vector>

#if JUCE_WINDOWS
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <windows.h>
  #include <mmdeviceapi.h>
  #include <audioclient.h>
  #include <audiopolicy.h>
  #include <mmreg.h>
  #include <ksmedia.h>
  #include <tlhelp32.h>
  #include <objidl.h>
  #if __has_include(<audioclientactivationparams.h>)
    #include <audioclientactivationparams.h>
  #endif

  #ifndef VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK
    #define VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK L"VAD\\Process_Loopback"
    enum PROCESS_LOOPBACK_MODE
    {
        PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE = 0,
        PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE = 1
    };
    struct AUDIOCLIENT_PROCESS_LOOPBACK_PARAMS
    {
        DWORD TargetProcessId;
        PROCESS_LOOPBACK_MODE ProcessLoopbackMode;
    };
    enum AUDIOCLIENT_ACTIVATION_TYPE
    {
        AUDIOCLIENT_ACTIVATION_TYPE_DEFAULT = 0,
        AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK = 1
    };
    struct AUDIOCLIENT_ACTIVATION_PARAMS
    {
        AUDIOCLIENT_ACTIVATION_TYPE ActivationType;
        union
        {
            AUDIOCLIENT_PROCESS_LOOPBACK_PARAMS ProcessLoopbackParams;
        };
    };
  #endif
#endif

namespace Audio
{

#if JUCE_WINDOWS
namespace
{

using ActivateAudioInterfaceAsyncFn = HRESULT (WINAPI*)(
    LPCWSTR deviceInterfacePath,
    REFIID riid,
    PROPVARIANT* activationParams,
    IActivateAudioInterfaceCompletionHandler* completionHandler,
    IActivateAudioInterfaceAsyncOperation** activationOperation);

ActivateAudioInterfaceAsyncFn getActivateAudioInterfaceAsyncFn() noexcept
{
    static ActivateAudioInterfaceAsyncFn fn = []() -> ActivateAudioInterfaceAsyncFn
    {
        if (HMODULE mod = LoadLibraryW(L"Mmdevapi.dll"))
            return reinterpret_cast<ActivateAudioInterfaceAsyncFn>(
                GetProcAddress(mod, "ActivateAudioInterfaceAsync"));
        return nullptr;
    }();
    return fn;
}

class ProcessLoopbackCompletionHandler final
    : public IActivateAudioInterfaceCompletionHandler
    , public IAgileObject
{
public:
    ProcessLoopbackCompletionHandler()
        : completedEvent(CreateEventW(nullptr, TRUE, FALSE, nullptr))
    {
    }

    ~ProcessLoopbackCompletionHandler()
    {
        if (audioClient != nullptr)
        {
            audioClient->Release();
            audioClient = nullptr;
        }
        if (completedEvent != nullptr)
        {
            CloseHandle(completedEvent);
            completedEvent = nullptr;
        }
    }

    // IUnknown
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppvObject) override
    {
        if (ppvObject == nullptr)
            return E_POINTER;
        *ppvObject = nullptr;

        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, __uuidof(IActivateAudioInterfaceCompletionHandler)))
        {
            *ppvObject = static_cast<IActivateAudioInterfaceCompletionHandler*>(this);
            AddRef();
            return S_OK;
        }
        if (IsEqualIID(riid, __uuidof(IAgileObject)))
        {
            *ppvObject = static_cast<IAgileObject*>(this);
            AddRef();
            return S_OK;
        }
        return E_NOINTERFACE;
    }

    ULONG STDMETHODCALLTYPE AddRef() override
    {
        return static_cast<ULONG>(refCount.fetch_add(1, std::memory_order_relaxed) + 1);
    }

    ULONG STDMETHODCALLTYPE Release() override
    {
        const ULONG next = static_cast<ULONG>(refCount.fetch_sub(1, std::memory_order_acq_rel) - 1);
        if (next == 0)
            delete this;
        return next;
    }

    // IActivateAudioInterfaceCompletionHandler
    HRESULT STDMETHODCALLTYPE ActivateCompleted(IActivateAudioInterfaceAsyncOperation* operation) override
    {
        HRESULT hrActivate = E_FAIL;
        IUnknown* activatedUnk = nullptr;
        if (operation != nullptr)
        {
            const HRESULT hrGet = operation->GetActivateResult(&hrActivate, &activatedUnk);
            if (SUCCEEDED(hrGet) && SUCCEEDED(hrActivate) && activatedUnk != nullptr)
            {
                IAudioClient* client = nullptr;
                const HRESULT hrQi = activatedUnk->QueryInterface(__uuidof(IAudioClient),
                                                                    reinterpret_cast<void**>(&client));
                if (SUCCEEDED(hrQi) && client != nullptr)
                {
                    audioClient = client;
                    activateResult = S_OK;
                }
                else
                {
                    activateResult = hrQi;
                }
            }
            else
            {
                activateResult = FAILED(hrGet) ? hrGet : hrActivate;
            }
        }
        if (activatedUnk != nullptr)
            activatedUnk->Release();

        if (completedEvent != nullptr)
            SetEvent(completedEvent);
        return S_OK;
    }

    bool waitForCompletion(DWORD timeoutMs) const noexcept
    {
        if (completedEvent == nullptr)
            return false;
        return WaitForSingleObject(completedEvent, timeoutMs) == WAIT_OBJECT_0;
    }

    IAudioClient* detachAudioClient() noexcept
    {
        IAudioClient* out = audioClient;
        audioClient = nullptr;
        return out;
    }

    HRESULT getActivateResult() const noexcept { return activateResult; }

private:
    std::atomic<LONG> refCount { 1 };
    HANDLE completedEvent = nullptr;
    IAudioClient* audioClient = nullptr;
    HRESULT activateResult = E_FAIL;
};

juce::String friendlyAppNameFromExe(const juce::String& exeName)
{
    const auto lower = exeName.toLowerCase();
    if (lower == "chrome.exe")        return "Google Chrome";
    if (lower == "msedge.exe")        return "Microsoft Edge";
    if (lower == "firefox.exe")       return "Firefox";
    if (lower == "brave.exe")         return "Brave Browser";
    if (lower == "opera.exe")         return "Opera";
    if (lower == "vivaldi.exe")       return "Vivaldi";
    if (lower == "arc.exe")           return "Arc Browser";
    if (lower == "zen.exe")           return "Zen Browser";
    if (lower == "spotify.exe")       return "Spotify";
    if (lower == "applemusic.exe")    return "Apple Music";
    if (lower == "itunes.exe")        return "iTunes";
    if (lower == "tidal.exe")         return "TIDAL";
    if (lower == "vlc.exe")           return "VLC Media Player";
    if (lower == "foobar2000.exe")    return "foobar2000";
    if (lower == "musicbee.exe")      return "MusicBee";
    if (lower == "mpv.exe")           return "mpv";
    if (lower == "soundcloud.exe")    return "SoundCloud";
    if (lower == "deezer.exe")        return "Deezer";
    if (lower == "music.ui.exe" || lower == "microsoft.media.player.exe")
        return "Windows Media Player";
    if (lower == "discord.exe")       return "Discord";
    if (lower == "youtube music.exe") return "YouTube Music";
    if (lower == "qobuz.exe")         return "Qobuz";
    if (lower == "amazon music.exe")  return "Amazon Music";

    auto stem = exeName.upToLastOccurrenceOf(".", false, false);
    if (stem.isEmpty())
        return exeName;
    return stem.substring(0, 1).toUpperCase() + stem.substring(1);
}

bool isKnownBrowserOrMusicAppExe(const juce::String& exeName)
{
    const auto lower = exeName.toLowerCase();
    return lower == "chrome.exe"
        || lower == "msedge.exe"
        || lower == "firefox.exe"
        || lower == "brave.exe"
        || lower == "opera.exe"
        || lower == "vivaldi.exe"
        || lower == "arc.exe"
        || lower == "zen.exe"
        || lower == "spotify.exe"
        || lower == "applemusic.exe"
        || lower == "itunes.exe"
        || lower == "tidal.exe"
        || lower == "youtube music.exe"
        || lower == "soundcloud.exe"
        || lower == "deezer.exe"
        || lower == "vlc.exe"
        || lower == "foobar2000.exe"
        || lower == "musicbee.exe"
        || lower == "mpv.exe"
        || lower == "qobuz.exe"
        || lower == "amazon music.exe"
        || lower == "music.ui.exe"
        || lower == "microsoft.media.player.exe";
}

juce::String queryProcessExeName(DWORD pid)
{
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (hProc == nullptr)
        return {};

    wchar_t pathBuf[MAX_PATH * 2] = {};
    DWORD size = static_cast<DWORD>(std::size(pathBuf));
    juce::String result;
    if (QueryFullProcessImageNameW(hProc, 0, pathBuf, &size) && size > 0)
    {
        juce::File exeFile(juce::String(pathBuf, static_cast<size_t>(size)));
        result = exeFile.getFileName();
    }
    CloseHandle(hProc);
    return result;
}

struct ProcessNode
{
    DWORD parentPid = 0;
    juce::String exeName;
};

std::unordered_map<DWORD, ProcessNode> buildProcessTreeMap()
{
    std::unordered_map<DWORD, ProcessNode> map;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return map;

    PROCESSENTRY32W pe {};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe))
    {
        do
        {
            map[pe.th32ProcessID] = { pe.th32ParentProcessID, juce::String(pe.szExeFile) };
        }
        while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return map;
}

// Walk up to the topmost ancestor process sharing the exact same executable name
// (crucial for Chrome/Edge/Brave/Spotify where audio runs in a child utility process).
DWORD resolveRootPidForSameExe(DWORD pid, const std::unordered_map<DWORD, ProcessNode>& procMap)
{
    auto it = procMap.find(pid);
    if (it == procMap.end())
        return pid;

    const auto targetExeLower = it->second.exeName.toLowerCase();
    DWORD current = pid;
    for (int depth = 0; depth < 12; ++depth)
    {
        auto curIt = procMap.find(current);
        if (curIt == procMap.end())
            break;
        const DWORD parent = curIt->second.parentPid;
        if (parent == 0 || parent == current)
            break;
        auto parentIt = procMap.find(parent);
        if (parentIt == procMap.end())
            break;
        if (parentIt->second.exeName.toLowerCase() != targetExeLower)
            break;
        current = parent;
    }
    return current;
}

struct WindowTitleCollector
{
    std::unordered_map<DWORD, juce::String> titlesByPid;
};

BOOL CALLBACK enumWindowsForTitlesProc(HWND hwnd, LPARAM lParam)
{
    if (!IsWindowVisible(hwnd) || GetWindow(hwnd, GW_OWNER) != nullptr)
        return TRUE;

    const int len = GetWindowTextLengthW(hwnd);
    if (len <= 0)
        return TRUE;

    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0)
        return TRUE;

    auto* collector = reinterpret_cast<WindowTitleCollector*>(lParam);
    if (collector->titlesByPid.find(pid) != collector->titlesByPid.end())
        return TRUE;

    std::wstring buf(static_cast<size_t>(len) + 1, L'\0');
    const int copied = GetWindowTextW(hwnd, buf.data(), len + 1);
    if (copied > 0)
    {
        auto title = juce::String(buf.data(), static_cast<size_t>(copied)).trim();
        if (title.isNotEmpty())
            collector->titlesByPid.emplace(pid, std::move(title));
    }
    return TRUE;
}

HRESULT activateProcessLoopbackAudioClient(DWORD targetPid,
                                           bool includeTree,
                                           IAudioClient** outClient)
{
    if (outClient == nullptr)
        return E_POINTER;
    *outClient = nullptr;

    auto activateFn = getActivateAudioInterfaceAsyncFn();
    if (activateFn == nullptr)
        return E_NOTIMPL;

    AUDIOCLIENT_ACTIVATION_PARAMS params {};
    params.ActivationType = AUDIOCLIENT_ACTIVATION_TYPE_PROCESS_LOOPBACK;
    params.ProcessLoopbackParams.TargetProcessId = targetPid;
    params.ProcessLoopbackParams.ProcessLoopbackMode = includeTree
        ? PROCESS_LOOPBACK_MODE_INCLUDE_TARGET_PROCESS_TREE
        : PROCESS_LOOPBACK_MODE_EXCLUDE_TARGET_PROCESS_TREE;

    PROPVARIANT activateParams {};
    activateParams.vt = VT_BLOB;
    activateParams.blob.cbSize = sizeof(params);
    activateParams.blob.pBlobData = reinterpret_cast<BYTE*>(&params);

    auto* handler = new ProcessLoopbackCompletionHandler();
    IActivateAudioInterfaceAsyncOperation* asyncOp = nullptr;

    HRESULT hr = activateFn(VIRTUAL_AUDIO_DEVICE_PROCESS_LOOPBACK,
                            __uuidof(IAudioClient),
                            &activateParams,
                            handler,
                            &asyncOp);
    if (FAILED(hr))
    {
        handler->Release();
        return hr;
    }

    const bool finished = handler->waitForCompletion(2500);
    if (asyncOp != nullptr)
        asyncOp->Release();

    if (!finished)
    {
        handler->Release();
        return HRESULT_FROM_WIN32(ERROR_TIMEOUT);
    }

    hr = handler->getActivateResult();
    if (SUCCEEDED(hr))
        *outClient = handler->detachAudioClient();

    handler->Release();
    return (*outClient != nullptr) ? S_OK : (FAILED(hr) ? hr : E_FAIL);
}

} // namespace
#endif

//==============================================================================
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

bool WasapiLoopbackCapture::isProcessLoopbackSupported() noexcept
{
#if JUCE_WINDOWS
    return getActivateAudioInterfaceAsyncFn() != nullptr;
#else
    return false;
#endif
}

std::vector<WasapiAudioAppInfo> WasapiLoopbackCapture::enumerateAudioApps()
{
    std::vector<WasapiAudioAppInfo> apps;
#if JUCE_WINDOWS
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool shouldUninitCom = SUCCEEDED(comHr);

    IMMDeviceEnumerator* enumerator = nullptr;
    IMMDevice* device = nullptr;
    IAudioSessionManager2* sessionMgr = nullptr;
    IAudioSessionEnumerator* sessionEnum = nullptr;

    auto cleanup = [&]()
    {
        if (sessionEnum != nullptr) sessionEnum->Release();
        if (sessionMgr != nullptr)  sessionMgr->Release();
        if (device != nullptr)      device->Release();
        if (enumerator != nullptr)  enumerator->Release();
        if (shouldUninitCom)        CoUninitialize();
    };

    int count = 0;
    HRESULT hr = CoCreateInstance(__uuidof(MMDeviceEnumerator),
                                  nullptr,
                                  CLSCTX_ALL,
                                  __uuidof(IMMDeviceEnumerator),
                                  reinterpret_cast<void**>(&enumerator));
    if (SUCCEEDED(hr) && enumerator != nullptr)
    {
        hr = enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device);
        if (SUCCEEDED(hr) && device != nullptr)
        {
            hr = device->Activate(__uuidof(IAudioSessionManager2),
                                  CLSCTX_ALL,
                                  nullptr,
                                  reinterpret_cast<void**>(&sessionMgr));
            if (SUCCEEDED(hr) && sessionMgr != nullptr)
            {
                hr = sessionMgr->GetSessionEnumerator(&sessionEnum);
                if (SUCCEEDED(hr) && sessionEnum != nullptr)
                {
                    if (FAILED(sessionEnum->GetCount(&count)) || count < 0)
                        count = 0;
                }
            }
        }
    }

    const DWORD selfPid = GetCurrentProcessId();
    const auto procMap = buildProcessTreeMap();
    WindowTitleCollector titleCollector;
    EnumWindows(&enumWindowsForTitlesProc, reinterpret_cast<LPARAM>(&titleCollector));

    std::map<DWORD, WasapiAudioAppInfo> byRootPid;

    for (int i = 0; sessionEnum != nullptr && i < count; ++i)
    {
        IAudioSessionControl* ctrl = nullptr;
        if (FAILED(sessionEnum->GetSession(i, &ctrl)) || ctrl == nullptr)
            continue;

        AudioSessionState sessionState = AudioSessionStateInactive;
        ctrl->GetState(&sessionState);
        if (sessionState == AudioSessionStateExpired)
        {
            ctrl->Release();
            continue;
        }

        IAudioSessionControl2* ctrl2 = nullptr;
        if (SUCCEEDED(ctrl->QueryInterface(__uuidof(IAudioSessionControl2), reinterpret_cast<void**>(&ctrl2)))
            && ctrl2 != nullptr)
        {
            DWORD rawPid = 0;
            if (SUCCEEDED(ctrl2->GetProcessId(&rawPid)) && rawPid != 0 && rawPid != selfPid)
            {
                const DWORD rootPid = resolveRootPidForSameExe(rawPid, procMap);
                if (rootPid != selfPid)
                {
                    juce::String exeName;
                    if (auto it = procMap.find(rootPid); it != procMap.end())
                        exeName = it->second.exeName;
                    if (exeName.isEmpty())
                        exeName = queryProcessExeName(rootPid);
                    if (exeName.isEmpty())
                        exeName = queryProcessExeName(rawPid);

                    if (exeName.isNotEmpty()
                        && !exeName.equalsIgnoreCase("Apollo.exe")
                        && !exeName.equalsIgnoreCase("svchost.exe"))
                    {
                        const bool isActive = (sessionState == AudioSessionStateActive);
                        auto existing = byRootPid.find(rootPid);
                        if (existing != byRootPid.end())
                        {
                            existing->second.isActive = existing->second.isActive || isActive;
                        }
                        else
                        {
                            WasapiAudioAppInfo info;
                            info.processId = static_cast<uint32_t>(rootPid);
                            info.processName = exeName;
                            info.isActive = isActive;

                            const auto friendly = friendlyAppNameFromExe(exeName);
                            juce::String winTitle;
                            if (auto tit = titleCollector.titlesByPid.find(rootPid); tit != titleCollector.titlesByPid.end())
                                winTitle = tit->second;
                            else if (auto tit2 = titleCollector.titlesByPid.find(rawPid); tit2 != titleCollector.titlesByPid.end())
                                winTitle = tit2->second;

                            if (winTitle.isNotEmpty() && !winTitle.equalsIgnoreCase(friendly))
                            {
                                // Trim redundant trailing " - Google Chrome" / " - Microsoft Edge"
                                const auto suffix = " - " + friendly;
                                if (winTitle.endsWithIgnoreCase(suffix))
                                    winTitle = winTitle.dropLastCharacters(suffix.length()).trim();
                                if (winTitle.length() > 38)
                                    winTitle = winTitle.substring(0, 35) + "...";
                                info.displayLabel = friendly + " — " + winTitle;
                            }
                            else
                            {
                                info.displayLabel = friendly;
                            }

                            byRootPid.emplace(rootPid, std::move(info));
                        }
                    }
                }
            }
            ctrl2->Release();
        }
        ctrl->Release();
    }

    // Also include running browsers & music apps that have a visible window even if
    // paused (before they open an active WASAPI session), so users can Arm & press Play!
    for (const auto& [winPid, winTitle] : titleCollector.titlesByPid)
    {
        if (winPid == 0 || winPid == selfPid)
            continue;
        const DWORD rootPid = resolveRootPidForSameExe(winPid, procMap);
        if (rootPid == selfPid || byRootPid.find(rootPid) != byRootPid.end())
            continue;

        juce::String exeName;
        if (auto it = procMap.find(rootPid); it != procMap.end())
            exeName = it->second.exeName;
        if (exeName.isEmpty())
            exeName = queryProcessExeName(rootPid);

        if (!isKnownBrowserOrMusicAppExe(exeName))
            continue;

        WasapiAudioAppInfo info;
        info.processId = static_cast<uint32_t>(rootPid);
        info.processName = exeName;
        info.isActive = false;

        const auto friendly = friendlyAppNameFromExe(exeName);
        juce::String trimmedTitle = winTitle;
        const auto suffix = " - " + friendly;
        if (trimmedTitle.endsWithIgnoreCase(suffix))
            trimmedTitle = trimmedTitle.dropLastCharacters(suffix.length()).trim();
        if (trimmedTitle.length() > 38)
            trimmedTitle = trimmedTitle.substring(0, 35) + "...";

        info.displayLabel = (trimmedTitle.isNotEmpty() && !trimmedTitle.equalsIgnoreCase(friendly))
            ? (friendly + " — " + trimmedTitle)
            : friendly;
        byRootPid.emplace(rootPid, std::move(info));
    }

    apps.reserve(byRootPid.size());
    for (auto& kv : byRootPid)
        apps.push_back(std::move(kv.second));

    // Sort active audio sessions first, then alphabetically
    std::sort(apps.begin(), apps.end(), [](const WasapiAudioAppInfo& a, const WasapiAudioAppInfo& b)
    {
        if (a.isActive != b.isActive)
            return a.isActive > b.isActive;
        return a.displayLabel.compareIgnoreCase(b.displayLabel) < 0;
    });

    cleanup();
#endif
    return apps;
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
        captureThreadMain(CaptureMode::DefaultEndpoint, 0, "System Audio", std::move(cb));
    });
    return true;
#endif
}

bool WasapiLoopbackCapture::startProcessLoopback(uint32_t targetPid,
                                                 bool includeProcessTree,
                                                 const juce::String& sourceLabel,
                                                 SampleCallback callback)
{
    stop();

    if (!callback)
    {
        setStatus("Error", "No sample callback provided");
        return false;
    }

#if !JUCE_WINDOWS
    juce::ignoreUnused(targetPid, includeProcessTree, sourceLabel);
    setStatus("Unavailable", "Application audio loopback is only supported on Windows.");
    return false;
#else
    if (includeProcessTree && targetPid == 0)
    {
        setStatus("Error", "Invalid application process ID.");
        return false;
    }

    const uint32_t effectivePid = (targetPid != 0) ? targetPid : static_cast<uint32_t>(GetCurrentProcessId());
    const CaptureMode mode = includeProcessTree ? CaptureMode::ProcessIncludeTree : CaptureMode::ProcessExcludeTree;
    const juce::String label = sourceLabel.isNotEmpty()
        ? sourceLabel
        : (includeProcessTree ? ("App PID " + juce::String((int)effectivePid)) : juce::String("System Audio (Excl. Apollo)"));

    stopRequested.store(false, std::memory_order_relaxed);
    running.store(true, std::memory_order_relaxed);
    setStatus("Starting " + label + "...", {});

    captureThread = std::thread([this, mode, effectivePid, label, cb = std::move(callback)]() mutable {
        captureThreadMain(mode, effectivePid, label, std::move(cb));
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

void WasapiLoopbackCapture::captureThreadMain(CaptureMode mode,
                                              uint32_t targetPid,
                                              juce::String sourceLabel,
                                              SampleCallback callback)
{
#if JUCE_WINDOWS
    const HRESULT comHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool shouldUninitCom = SUCCEEDED(comHr);

    IMMDeviceEnumerator* enumerator = nullptr;
    IMMDevice* device = nullptr;
    IAudioClient* audioClient = nullptr;
    IAudioCaptureClient* captureClient = nullptr;
    WAVEFORMATEX* mixFormat = nullptr;
    WAVEFORMATEX processFormat {};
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

    const WAVEFORMATEX* activeFormat = nullptr;
    bool usingProcessLoopback = false;

    if (mode == CaptureMode::ProcessIncludeTree || mode == CaptureMode::ProcessExcludeTree)
    {
        const bool includeTree = (mode == CaptureMode::ProcessIncludeTree);
        if (includeTree)
        {
            // Verify target process is still alive before activating Process Loopback;
            // Windows 11 ActivateAudioInterfaceAsync otherwise succeeds on dead/invalid PIDs
            // and silently streams zeros forever.
            HANDLE hTarget = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, static_cast<DWORD>(targetPid));
            bool targetDead = false;
            if (hTarget != nullptr)
            {
                DWORD exitCode = 0;
                if (GetExitCodeProcess(hTarget, &exitCode) && exitCode != STILL_ACTIVE)
                    targetDead = true;
                CloseHandle(hTarget);
            }
            else if (GetLastError() != ERROR_ACCESS_DENIED)
            {
                targetDead = true;
            }

            if (targetDead)
            {
                setStatus("App not running", "Selected application is no longer running — click Scan to refresh.");
                cleanup();
                return;
            }
        }

        HRESULT hrProc = activateProcessLoopbackAudioClient(static_cast<DWORD>(targetPid), includeTree, &audioClient);
        if (SUCCEEDED(hrProc) && audioClient != nullptr)
        {
            // Process loopback clients do NOT implement GetMixFormat(); initialize with explicit stereo format cascade.
            struct CandidateFmt { DWORD sr; WORD bits; WORD tag; };
            const CandidateFmt candidates[] = {
                { 48000, 32, WAVE_FORMAT_IEEE_FLOAT },
                { 48000, 16, WAVE_FORMAT_PCM },
                { 44100, 32, WAVE_FORMAT_IEEE_FLOAT },
                { 44100, 16, WAVE_FORMAT_PCM }
            };

            HRESULT initHr = E_FAIL;
            const REFERENCE_TIME bufferDuration = 1000000; // 100 ms
            for (const auto& c : candidates)
            {
                std::memset(&processFormat, 0, sizeof(processFormat));
                processFormat.wFormatTag = c.tag;
                processFormat.nChannels = 2;
                processFormat.nSamplesPerSec = c.sr;
                processFormat.wBitsPerSample = c.bits;
                processFormat.nBlockAlign = static_cast<WORD>(processFormat.nChannels * (processFormat.wBitsPerSample / 8));
                processFormat.nAvgBytesPerSec = processFormat.nSamplesPerSec * processFormat.nBlockAlign;
                processFormat.cbSize = 0;

                initHr = audioClient->Initialize(AUDCLNT_SHAREMODE_SHARED,
                                                 AUDCLNT_STREAMFLAGS_LOOPBACK,
                                                 bufferDuration,
                                                 0,
                                                 &processFormat,
                                                 nullptr);
                if (SUCCEEDED(initHr))
                {
                    activeFormat = &processFormat;
                    usingProcessLoopback = true;
                    break;
                }
            }

            if (!usingProcessLoopback)
            {
                audioClient->Release();
                audioClient = nullptr;
                hrProc = initHr;
            }
        }

        if (!usingProcessLoopback)
        {
            if (includeTree)
            {
                setStatus("App loopback failed", "Could not attach to selected application (requires Windows 10 20348+ / Windows 11).");
                cleanup();
                return;
            }
            // Exclude-self mode falls back seamlessly to classic default-endpoint loopback
            sourceLabel = "System Audio";
        }
    }

    if (!usingProcessLoopback)
    {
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
        activeFormat = mixFormat;
    }

    HRESULT hr = audioClient->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&captureClient));
    if (FAILED(hr) || captureClient == nullptr)
    {
        setStatus("Loopback failed", "Could not acquire IAudioCaptureClient.");
        cleanup();
        return;
    }

    const double sampleRate = static_cast<double>(activeFormat->nSamplesPerSec);
    const int numChannels = std::max(1, static_cast<int>(activeFormat->nChannels));
    const int bitsPerSample = static_cast<int>(activeFormat->wBitsPerSample);

    bool isFloat = (activeFormat->wFormatTag == WAVE_FORMAT_IEEE_FLOAT);
    bool isPcm = (activeFormat->wFormatTag == WAVE_FORMAT_PCM);
    if (activeFormat->wFormatTag == WAVE_FORMAT_EXTENSIBLE && activeFormat->cbSize >= 22)
    {
        const auto* ext = reinterpret_cast<const WAVEFORMATEXTENSIBLE*>(activeFormat);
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
    setStatus(sourceLabel + " (" + srLabel + " kHz)", {});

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
    juce::ignoreUnused(mode, targetPid, sourceLabel, callback);
    running.store(false, std::memory_order_relaxed);
#endif
}

} // namespace Audio
