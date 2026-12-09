/*
  ==============================================================================

    MpcSampleCaptureEngine.cpp

    Implementation of live WASAPI App/System capture, Master Bus Resample,
    and background YouTube / URL sample grab for the MPC Sample Chop Editor.

  ==============================================================================
*/

#include "MpcSampleCaptureEngine.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <string_view>

#if JUCE_WINDOWS
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <windows.h>
#endif

namespace mmg
{

namespace
{

juce::String formatMmSs(double seconds)
{
    return MpcSampleCaptureEngine::formatTimestamp(seconds);
}

bool isAsciiDigitChar(char c) noexcept
{
    return c >= '0' && c <= '9';
}

char toAsciiLowerChar(char c) noexcept
{
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

bool parseNonNegDecimalSv(std::string_view sv, double& outVal, bool allowDecimal) noexcept
{
    if (sv.empty())
        return false;

    double intPart = 0.0;
    double fracPart = 0.0;
    double fracDiv = 1.0;
    bool seenDigit = false;
    bool seenDot = false;

    for (char c : sv)
    {
        if (isAsciiDigitChar(c))
        {
            seenDigit = true;
            const int d = c - '0';
            if (!seenDot)
            {
                intPart = intPart * 10.0 + static_cast<double>(d);
                if (intPart > 1e8)
                    return false;
            }
            else
            {
                fracDiv *= 10.0;
                fracPart += static_cast<double>(d) / fracDiv;
            }
        }
        else if (c == '.' && allowDecimal && !seenDot)
        {
            seenDot = true;
        }
        else
        {
            return false;
        }
    }

    if (!seenDigit)
        return false;

    outVal = intPart + fracPart;
    return std::isfinite(outVal) && outVal >= 0.0;
}

bool parseUrlTimestampValueSv(std::string_view raw, double& outSeconds) noexcept
{
    while (!raw.empty() && (raw.front() == ' ' || raw.front() == '\t'))
        raw.remove_prefix(1);
    while (!raw.empty() && (raw.back() == ' ' || raw.back() == '\t'))
        raw.remove_suffix(1);

    if (raw.empty() || raw.front() == '-' || raw.front() == '+')
        return false;

    // 1. Colon-separated format: M:SS, H:MM:SS, M:SS.d
    if (raw.find(':') != std::string_view::npos)
    {
        std::string_view parts[3];
        size_t count = 0;
        size_t pos = 0;
        while (pos <= raw.size())
        {
            if (count >= 3)
                return false;
            const size_t next = raw.find(':', pos);
            if (next == std::string_view::npos)
            {
                parts[count++] = raw.substr(pos);
                break;
            }
            parts[count++] = raw.substr(pos, next - pos);
            pos = next + 1;
        }

        if (count == 2)
        {
            double mins = 0.0, secs = 0.0;
            if (!parseNonNegDecimalSv(parts[0], mins, false) || !parseNonNegDecimalSv(parts[1], secs, true))
                return false;
            outSeconds = mins * 60.0 + secs;
            return std::isfinite(outSeconds) && outSeconds >= 0.0;
        }
        if (count == 3)
        {
            double hrs = 0.0, mins = 0.0, secs = 0.0;
            if (!parseNonNegDecimalSv(parts[0], hrs, false)
                || !parseNonNegDecimalSv(parts[1], mins, false)
                || !parseNonNegDecimalSv(parts[2], secs, true))
                return false;
            outSeconds = hrs * 3600.0 + mins * 60.0 + secs;
            return std::isfinite(outSeconds) && outSeconds >= 0.0;
        }
        return false;
    }

    // 2. Unit-suffixed format: 75s, 1m15s, 1h02m03s, 12.5s
    bool hasUnit = false;
    for (char c : raw)
    {
        const char lc = toAsciiLowerChar(c);
        if (lc == 'h' || lc == 'm' || lc == 's')
        {
            hasUnit = true;
            break;
        }
    }

    if (hasUnit)
    {
        double total = 0.0;
        bool seenH = false, seenM = false, seenS = false;
        size_t i = 0;
        while (i < raw.size())
        {
            const size_t numStart = i;
            while (i < raw.size() && (isAsciiDigitChar(raw[i]) || raw[i] == '.'))
                ++i;
            if (i == numStart || i >= raw.size())
                return false;

            const char unit = toAsciiLowerChar(raw[i]);
            ++i;

            double val = 0.0;
            const bool allowDec = (unit == 's');
            if (!parseNonNegDecimalSv(raw.substr(numStart, i - 1 - numStart), val, allowDec))
                return false;

            if (unit == 'h')
            {
                if (seenH || seenM || seenS)
                    return false;
                seenH = true;
                total += val * 3600.0;
            }
            else if (unit == 'm')
            {
                if (seenM || seenS)
                    return false;
                seenM = true;
                total += val * 60.0;
            }
            else if (unit == 's')
            {
                if (seenS)
                    return false;
                seenS = true;
                total += val;
            }
            else
            {
                return false;
            }
        }
        outSeconds = total;
        return std::isfinite(outSeconds) && outSeconds >= 0.0;
    }

    // 3. Plain numeric seconds: "75", "12.5"
    return parseNonNegDecimalSv(raw, outSeconds, true);
}

bool matchKeyIgnoreCaseSv(std::string_view key, const char* expected) noexcept
{
    size_t i = 0;
    while (expected[i] != '\0')
    {
        if (i >= key.size() || toAsciiLowerChar(key[i]) != expected[i])
            return false;
        ++i;
    }
    return i == key.size();
}

bool scanParamsForTimestampSv(std::string_view segment, double& outSeconds) noexcept
{
    size_t pos = 0;
    while (pos < segment.size())
    {
        size_t amp = segment.find('&', pos);
        if (amp == std::string_view::npos)
            amp = segment.size();

        const auto pair = segment.substr(pos, amp - pos);
        const size_t eq = pair.find('=');
        if (eq != std::string_view::npos)
        {
            const auto key = pair.substr(0, eq);
            const auto val = pair.substr(eq + 1);
            if (matchKeyIgnoreCaseSv(key, "t") || matchKeyIgnoreCaseSv(key, "start"))
            {
                double parsed = 0.0;
                if (parseUrlTimestampValueSv(val, parsed) && parsed >= 0.0 && parsed <= 86400.0 * 7.0)
                {
                    outSeconds = parsed;
                    return true;
                }
            }
        }

        pos = (amp < segment.size()) ? (amp + 1) : segment.size();
    }
    return false;
}

juce::File findFfmpegDirectory()
{
    // Search PATH first, then common Windows install folders
    const auto pathEnv = juce::SystemStats::getEnvironmentVariable("PATH", {});
    juce::StringArray dirs;
   #if JUCE_WINDOWS
    dirs.addTokens(pathEnv, ";", "\"");
    const juce::String exeName = "ffmpeg.exe";
   #else
    dirs.addTokens(pathEnv, ":", "\"");
    const juce::String exeName = "ffmpeg";
   #endif

    for (const auto& d : dirs)
    {
        const auto trimmed = d.trim();
        if (trimmed.isEmpty())
            continue;
        juce::File candidate = juce::File(trimmed).getChildFile(exeName);
        if (candidate.existsAsFile())
            return candidate.getParentDirectory();
    }

   #if JUCE_WINDOWS
    const auto home = juce::File::getSpecialLocation(juce::File::userHomeDirectory);
    const juce::File fallbacks[] = {
        home.getChildFile("ffmpeg/bin/ffmpeg.exe"),
        juce::File("C:/ffmpeg/bin/ffmpeg.exe"),
        juce::File("C:/Program Files/ffmpeg/bin/ffmpeg.exe")
    };
    for (const auto& f : fallbacks)
    {
        if (f.existsAsFile())
            return f.getParentDirectory();
    }
   #endif

    return {};
}

#if JUCE_WINDOWS
std::wstring quoteWindowsCommandArg(const juce::String& arg)
{
    const std::wstring w = arg.toWideCharPointer();
    if (!w.empty() && w.find_first_of(L" \t\n\v\"") == std::wstring::npos)
        return w;

    std::wstring out;
    out.push_back(L'"');
    size_t backslashes = 0;
    for (wchar_t ch : w)
    {
        if (ch == L'\\')
        {
            ++backslashes;
        }
        else if (ch == L'"')
        {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
            backslashes = 0;
        }
        else
        {
            if (backslashes > 0)
            {
                out.append(backslashes, L'\\');
                backslashes = 0;
            }
            out.push_back(ch);
        }
    }
    if (backslashes > 0)
        out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

bool runProcessWithStreamingDrain(const juce::StringArray& args,
                                  const std::atomic<bool>& cancelFlag,
                                  const std::function<void(const juce::String&)>& onOutputLine,
                                  juce::String& fullOutput,
                                  int& outExitCode)
{
    fullOutput.clear();
    outExitCode = -1;
    if (args.isEmpty())
        return false;

    std::wstring cmdLine;
    for (int i = 0; i < args.size(); ++i)
    {
        if (i > 0)
            cmdLine.push_back(L' ');
        cmdLine += quoteWindowsCommandArg(args[i]);
    }

    SECURITY_ATTRIBUTES sa {};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE hReadPipe = nullptr;
    HANDLE hWritePipe = nullptr;
    if (!CreatePipe(&hReadPipe, &hWritePipe, &sa, 0))
        return false;

    SetHandleInformation(hReadPipe, HANDLE_FLAG_INHERIT, 0);

    // Job object ensures terminating/closing kills BOTH yt-dlp/python AND grandchild ffmpeg.exe
    HANDLE hJob = CreateJobObjectW(nullptr, nullptr);
    if (hJob != nullptr)
    {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION info {};
        info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(hJob, JobObjectExtendedLimitInformation, &info, sizeof(info));
    }

    STARTUPINFOW si {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = hWritePipe;
    si.hStdError = hWritePipe;

    PROCESS_INFORMATION pi {};
    std::vector<wchar_t> mutableCmd(cmdLine.begin(), cmdLine.end());
    mutableCmd.push_back(L'\0');

    const DWORD createFlags = CREATE_NO_WINDOW | CREATE_SUSPENDED;
    const BOOL created = CreateProcessW(nullptr,
                                        mutableCmd.data(),
                                        nullptr,
                                        nullptr,
                                        TRUE,
                                        createFlags,
                                        nullptr,
                                        nullptr,
                                        &si,
                                        &pi);
    // Parent must close its write-end copy so ReadFile sees EOF when child & grandchildren exit
    CloseHandle(hWritePipe);
    hWritePipe = nullptr;

    if (!created)
    {
        CloseHandle(hReadPipe);
        if (hJob != nullptr)
            CloseHandle(hJob);
        return false;
    }

    if (hJob != nullptr)
        AssignProcessToJobObject(hJob, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    std::string rawAccum;
    std::string lineAccum;
    char readBuf[4096];

    auto drainAvailable = [&]()
    {
        for (;;)
        {
            DWORD avail = 0;
            if (!PeekNamedPipe(hReadPipe, nullptr, 0, nullptr, &avail, nullptr) || avail == 0)
                break;

            DWORD toRead = std::min<DWORD>(avail, static_cast<DWORD>(sizeof(readBuf)));
            DWORD bytesRead = 0;
            if (!ReadFile(hReadPipe, readBuf, toRead, &bytesRead, nullptr) || bytesRead == 0)
                break;

            // Cap retained log tail at 128 KB to bound memory even on chatty streams
            if (rawAccum.size() > 131072)
                rawAccum.erase(0, rawAccum.size() - 65536);
            rawAccum.append(readBuf, bytesRead);

            for (DWORD i = 0; i < bytesRead; ++i)
            {
                const char c = readBuf[i];
                if (c == '\n' || c == '\r')
                {
                    if (!lineAccum.empty())
                    {
                        if (onOutputLine)
                            onOutputLine(juce::String::fromUTF8(lineAccum.data(), (int)lineAccum.size()).trim());
                        lineAccum.clear();
                    }
                }
                else if (lineAccum.size() < 512)
                {
                    lineAccum.push_back(c);
                }
            }
        }
    };

    bool cancelled = false;
    for (;;)
    {
        drainAvailable();

        if (cancelFlag.load(std::memory_order_relaxed))
        {
            cancelled = true;
            if (hJob != nullptr)
                TerminateJobObject(hJob, 1);
            else
                TerminateProcess(pi.hProcess, 1);
            WaitForSingleObject(pi.hProcess, 1500);
            break;
        }

        const DWORD waitRes = WaitForSingleObject(pi.hProcess, 25);
        if (waitRes == WAIT_OBJECT_0)
        {
            drainAvailable();
            break;
        }
    }

    if (!lineAccum.empty() && !cancelled && onOutputLine)
        onOutputLine(juce::String::fromUTF8(lineAccum.data(), (int)lineAccum.size()).trim());

    DWORD dwExit = 1;
    if (GetExitCodeProcess(pi.hProcess, &dwExit))
        outExitCode = static_cast<int>(dwExit);

    CloseHandle(pi.hProcess);
    CloseHandle(hReadPipe);
    if (hJob != nullptr)
        CloseHandle(hJob);

    fullOutput = juce::String::fromUTF8(rawAccum.data(), (int)rawAccum.size());
    return true;
}
#endif

} // namespace

//==============================================================================
MpcSampleCaptureEngine::MpcSampleCaptureEngine()
{
    outputDirectory = resolveCapturedSamplesDirectory({});
}

MpcSampleCaptureEngine::~MpcSampleCaptureEngine()
{
    cancelAll();
}

//==============================================================================
// Pure Static Helpers
//==============================================================================

int64_t MpcSampleCaptureEngine::computeBarResampleSampleCount(int numBars, double bpm, double sampleRate) noexcept
{
    if (numBars <= 0 || bpm <= 0.0 || sampleRate <= 0.0)
        return 0;

    const double clampedBpm = juce::jlimit(20.0, 300.0, bpm);
    const double totalBeats = static_cast<double>(numBars) * 4.0;
    const double seconds = totalBeats * (60.0 / clampedBpm);
    const double cappedSeconds = juce::jmin(seconds, kMaxCaptureSeconds);
    return juce::jmax<int64_t>(1, (int64_t)std::llround(cappedSeconds * sampleRate));
}

bool MpcSampleCaptureEngine::isValidSampleUrl(const juce::String& url)
{
    const auto trimmed = url.trim();
    if (trimmed.length() < 10 || trimmed.length() > 2048)
        return false;

    const bool hasScheme = trimmed.startsWithIgnoreCase("https://")
                        || trimmed.startsWithIgnoreCase("http://");
    if (!hasScheme)
        return false;

    // Must have a host after scheme and contain zero whitespace or control characters
    const auto afterScheme = trimmed.fromFirstOccurrenceOf("://", false, false);
    if (afterScheme.isEmpty() || afterScheme.startsWithChar('/'))
        return false;

    for (int i = 0; i < trimmed.length(); ++i)
    {
        const auto ch = trimmed[i];
        if (ch <= 32 || ch == 127 || ch == '"' || ch == '\'' || ch == '`' || ch == ';' || ch == '|')
            return false;
    }

    return true;
}

double MpcSampleCaptureEngine::parseTimeToSeconds(const juce::String& text)
{
    const auto trimmed = text.trim();
    if (trimmed.isEmpty())
        return 0.0;

    juce::StringArray parts;
    parts.addTokens(trimmed, ":", {});
    if (parts.size() == 1)
        return juce::jmax(0.0, parts[0].getDoubleValue());
    if (parts.size() == 2)
        return juce::jmax(0.0, parts[0].getDoubleValue() * 60.0 + parts[1].getDoubleValue());
    if (parts.size() >= 3)
        return juce::jmax(0.0, parts[0].getDoubleValue() * 3600.0 + parts[1].getDoubleValue() * 60.0 + parts[2].getDoubleValue());

    return 0.0;
}

double MpcSampleCaptureEngine::extractUrlStartSeconds(const juce::String& url) noexcept
{
    const char* rawPtr = url.toRawUTF8();
    if (rawPtr == nullptr || *rawPtr == '\0')
        return 0.0;

    std::string_view sv(rawPtr);
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n'))
        sv.remove_prefix(1);
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n'))
        sv.remove_suffix(1);

    if (sv.empty())
        return 0.0;

    const size_t hashPos = sv.find('#');
    const auto beforeHash = (hashPos != std::string_view::npos) ? sv.substr(0, hashPos) : sv;
    const auto fragment = (hashPos != std::string_view::npos) ? sv.substr(hashPos + 1) : std::string_view {};

    // Check query string (?...) first
    const size_t qPos = beforeHash.find('?');
    if (qPos != std::string_view::npos)
    {
        double found = 0.0;
        if (scanParamsForTimestampSv(beforeHash.substr(qPos + 1), found))
            return found;
    }

    // Check fragment (#t=0:45 or #...&t=...)
    if (!fragment.empty())
    {
        double found = 0.0;
        if (scanParamsForTimestampSv(fragment, found))
            return found;
    }

    return 0.0;
}

juce::String MpcSampleCaptureEngine::formatTimestamp(double seconds)
{
    const double safeSec = (std::isfinite(seconds) && seconds > 0.0) ? seconds : 0.0;
    const int64_t tenthsTotal = static_cast<int64_t>(std::llround(safeSec * 10.0));
    const int64_t wholeSecs = tenthsTotal / 10;
    const int tenths = static_cast<int>(tenthsTotal % 10);

    const int64_t hours = wholeSecs / 3600;
    const int mins = static_cast<int>((wholeSecs % 3600) / 60);
    const int secs = static_cast<int>(wholeSecs % 60);

    juce::String out;
    if (hours > 0)
    {
        out << juce::String(hours) << ":"
            << juce::String(mins).paddedLeft('0', 2) << ":"
            << juce::String(secs).paddedLeft('0', 2);
    }
    else
    {
        out << juce::String(mins) << ":"
            << juce::String(secs).paddedLeft('0', 2);
    }

    if (tenths > 0)
        out << "." << juce::String(tenths);

    return out;
}

juce::String MpcSampleCaptureEngine::formatYtDlpSectionArg(double startSeconds, double durationSeconds)
{
    const double s = (std::isfinite(startSeconds) && startSeconds > 0.0) ? startSeconds : 0.0;
    const double rawDur = std::isfinite(durationSeconds) ? durationSeconds : 30.0;
    const double d = juce::jlimit(2.0, kMaxCaptureSeconds, rawDur);
    return "*" + formatTimestamp(s) + "-" + formatTimestamp(s + d);
}

std::shared_ptr<MpcPadSampleData> MpcSampleCaptureEngine::trimAudioFileToRange(
    const juce::File& wavFile,
    double startSec,
    double durSec,
    juce::AudioFormatManager& formatManager,
    juce::String* outError)
{
    auto fail = [&](const juce::String& msg) -> std::shared_ptr<MpcPadSampleData>
    {
        if (outError != nullptr)
            *outError = msg;
        return nullptr;
    };

    if (!wavFile.existsAsFile())
        return fail("Audio file to trim does not exist.");

    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(wavFile));
    if (reader == nullptr || reader->sampleRate <= 0.0 || reader->lengthInSamples <= 0)
        return fail("Could not open downloaded WAV for trimming.");

    const double sr = reader->sampleRate;
    const int64_t totalFrames = reader->lengthInSamples;
    const double safeStart = (std::isfinite(startSec) && startSec > 0.0) ? startSec : 0.0;
    const int64_t startFrame = juce::jmax<int64_t>(0, static_cast<int64_t>(std::llround(safeStart * sr)));
    if (startFrame >= totalFrames)
        return fail("Requested start timestamp exceeds downloaded audio duration.");

    const double safeDur = (std::isfinite(durSec) && durSec > 0.0) ? durSec : kMaxCaptureSeconds;
    const double clampedDur = juce::jlimit(0.05, kMaxCaptureSeconds, safeDur);
    const int64_t requestedFrames = juce::jmax<int64_t>(1, static_cast<int64_t>(std::llround(clampedDur * sr)));
    const int64_t maxFrames = static_cast<int64_t>(std::llround(kMaxCaptureSeconds * sr));
    const int64_t availFrames = totalFrames - startFrame;
    const int numFrames = static_cast<int>(juce::jmin<int64_t>(juce::jmin<int64_t>(requestedFrames, availFrames), maxFrames));
    if (numFrames <= 1)
        return fail("Trimmed audio section was empty.");

    auto data = std::make_shared<MpcPadSampleData>();
    data->sampleRate = sr;
    data->lengthInSamples = numFrames;
    data->sampleName = wavFile.getFileNameWithoutExtension();
    data->sourceFile = wavFile;
    data->buffer.setSize(2, numFrames + 4, false, true, false);

    const bool readOk = (reader->numChannels >= 2)
        ? reader->read(&data->buffer, 0, numFrames, startFrame, true, true)
        : reader->read(&data->buffer, 0, numFrames, startFrame, true, false);
    if (!readOk)
        return fail("Failed to read requested sample range from WAV.");

    if (reader->numChannels == 1)
        data->buffer.copyFrom(1, 0, data->buffer, 0, 0, numFrames);

    // Release file handle before rewriting WAV on Windows
    reader.reset();

    const juce::File tmpWav = wavFile.getSiblingFile(wavFile.getFileNameWithoutExtension() + "_trim_tmp.wav");
    if (writeSampleDataToWav(*data, tmpWav))
    {
        if (wavFile.existsAsFile())
            wavFile.deleteFile();
        if (!tmpWav.moveFileTo(wavFile))
        {
            tmpWav.deleteFile();
            if (!writeSampleDataToWav(*data, wavFile))
                return fail("Failed to rewrite trimmed 24-bit WAV file.");
        }
    }
    else
    {
        tmpWav.deleteFile();
        if (!writeSampleDataToWav(*data, wavFile))
            return fail("Failed to write trimmed 24-bit WAV file.");
    }

    if (outError != nullptr)
        outError->clear();
    return data;
}

juce::String MpcSampleCaptureEngine::sanitizeFileStem(const juce::String& label)
{
    juce::String out;
    const auto trimmed = label.trim();
    for (int i = 0; i < trimmed.length() && out.length() < 36; ++i)
    {
        const auto ch = trimmed[i];
        if (juce::CharacterFunctions::isLetterOrDigit(ch) || ch == '_' || ch == '-')
            out << ch;
        else if (ch == ' ' || ch == '.' || ch == '/' || ch == '\\')
        {
            if (out.isNotEmpty() && !out.endsWithChar('_'))
                out << '_';
        }
    }
    out = out.trimCharactersAtEnd("_");
    return out.isNotEmpty() ? out : juce::String("sampled_audio");
}

std::shared_ptr<MpcPadSampleData> MpcSampleCaptureEngine::buildSampleDataFromCaptured(
    const std::vector<float>& left,
    const std::vector<float>& right,
    double sampleRate,
    const juce::String& sampleName,
    bool trimLeadingSilence,
    float silenceThreshold)
{
    const size_t total = std::min(left.size(), right.size());
    if (total == 0 || sampleRate <= 0.0)
        return nullptr;

    size_t startIdx = 0;
    if (trimLeadingSilence && silenceThreshold > 0.0f)
    {
        const size_t prePad = static_cast<size_t>(std::max<int64_t>(0, (int64_t)std::llround(0.004 * sampleRate)));
        size_t firstAbove = total;
        for (size_t i = 0; i < total; ++i)
        {
            if (std::abs(left[i]) >= silenceThreshold || std::abs(right[i]) >= silenceThreshold)
            {
                firstAbove = i;
                break;
            }
        }
        if (firstAbove < total)
            startIdx = (firstAbove > prePad) ? (firstAbove - prePad) : 0;
    }

    const int maxSamples = (int)std::llround(kMaxCaptureSeconds * sampleRate);
    const int numSamples = juce::jmin(maxSamples, static_cast<int>(total - startIdx));
    if (numSamples <= 1)
        return nullptr;

    auto data = std::make_shared<MpcPadSampleData>();
    data->sampleRate = sampleRate;
    data->lengthInSamples = numSamples;
    data->sampleName = sampleName.isNotEmpty() ? sampleName : juce::String("Captured Sample");
    // Extra 4 guard samples matching MpcPadSampler::decodeSampleFile convention
    data->buffer.setSize(2, numSamples + 4, false, true, false);
    std::memcpy(data->buffer.getWritePointer(0), left.data() + startIdx, sizeof(float) * (size_t)numSamples);
    std::memcpy(data->buffer.getWritePointer(1), right.data() + startIdx, sizeof(float) * (size_t)numSamples);
    return data;
}

bool MpcSampleCaptureEngine::writeSampleDataToWav(const MpcPadSampleData& data, const juce::File& outputFile)
{
    if (data.lengthInSamples <= 0 || data.sampleRate <= 0.0 || outputFile == juce::File())
        return false;

    outputFile.getParentDirectory().createDirectory();
    if (outputFile.existsAsFile())
        outputFile.deleteFile();

    std::unique_ptr<juce::FileOutputStream> stream(outputFile.createOutputStream());
    if (stream == nullptr || !stream->openedOk())
        return false;

    juce::WavAudioFormat wavFormat;
    const unsigned int numCh = static_cast<unsigned int>(juce::jlimit(1, 2, data.buffer.getNumChannels()));
    std::unique_ptr<juce::AudioFormatWriter> writer(
        wavFormat.createWriterFor(stream.get(), data.sampleRate, numCh, 24, {}, 0));
    if (writer == nullptr)
        return false;

    stream.release(); // Owned by writer
    return writer->writeFromAudioSampleBuffer(data.buffer, 0, data.lengthInSamples);
}

juce::File MpcSampleCaptureEngine::resolveCapturedSamplesDirectory(const juce::File& projectFile)
{
    if (projectFile != juce::File() && projectFile.getParentDirectory().exists())
        return projectFile.getParentDirectory().getChildFile("samples").getChildFile("captured");

    return juce::File::getSpecialLocation(juce::File::userDocumentsDirectory)
        .getChildFile("Apollo")
        .getChildFile("CapturedSamples");
}

//==============================================================================
// Configuration
//==============================================================================

void MpcSampleCaptureEngine::setOutputDirectory(const juce::File& dir)
{
    std::lock_guard<std::mutex> lock(captureMutex);
    outputDirectory = (dir != juce::File()) ? dir : resolveCapturedSamplesDirectory({});
}

juce::File MpcSampleCaptureEngine::getOutputDirectory() const
{
    std::lock_guard<std::mutex> lock(captureMutex);
    return outputDirectory;
}

void MpcSampleCaptureEngine::setCompletionCallback(CompletionCallback cb)
{
    std::lock_guard<std::mutex> lock(callbackMutex);
    completionCallback = std::move(cb);
}

bool MpcSampleCaptureEngine::hasAutoStopReady() const noexcept
{
    if (autoStopTriggered.load(std::memory_order_relaxed))
        return true;

    const auto st = state.load(std::memory_order_relaxed);
    if (usingRealLoopback.load(std::memory_order_relaxed)
        && (st == MpcCaptureState::ArmedWaitingForAudio || st == MpcCaptureState::RecordingLoopback)
        && !loopbackCapture.isRunning())
    {
        return true;
    }
    return false;
}

double MpcSampleCaptureEngine::getCapturedSeconds() const noexcept
{
    const double sr = capturedSampleRateAtomic.load(std::memory_order_relaxed);
    if (sr <= 0.0)
        return 0.0;
    return static_cast<double>(capturedFrameCount.load(std::memory_order_relaxed)) / sr;
}

juce::String MpcSampleCaptureEngine::getStatusText() const
{
    std::lock_guard<std::mutex> lock(statusMutex);
    return statusText;
}

void MpcSampleCaptureEngine::setStatusText(const juce::String& text)
{
    std::lock_guard<std::mutex> lock(statusMutex);
    statusText = text;
}

//==============================================================================
// Internal Buffer Helpers
//==============================================================================

void MpcSampleCaptureEngine::resetBuffersLocked(double sampleRate,
                                                int64_t targetFrames,
                                                int64_t maxFrames,
                                                bool waitForThreshold,
                                                float threshold,
                                                bool reserveFullMax)
{
    activeSampleRate = (sampleRate > 0.0) ? sampleRate : 48000.0;
    capturedSampleRateAtomic.store(activeSampleRate, std::memory_order_relaxed);
    targetSampleCount = juce::jmax<int64_t>(0, targetFrames);
    maxSampleCount = (maxFrames > 0)
        ? maxFrames
        : (int64_t)std::llround(kMaxCaptureSeconds * activeSampleRate);
    if (targetSampleCount > 0)
        maxSampleCount = juce::jmin(maxSampleCount, targetSampleCount);

    armThresholdLinear = juce::jlimit(0.0005f, 0.5f, threshold);
    autoStopTriggered.store(false, std::memory_order_relaxed);
    capturedFrameCount.store(0, std::memory_order_relaxed);
    inputPeakLevel.store(0.0f, std::memory_order_relaxed);
    targetSeconds.store((targetSampleCount > 0) ? ((double)targetSampleCount / activeSampleRate) : 0.0,
                        std::memory_order_relaxed);

    capturedLeft.clear();
    capturedRight.clear();

    // For Master Resample (RT audio thread), pre-reserve full capacity up front (with headroom for
    // 44.1k->48k SR changes) so pushMasterAudioBlock performs ZERO heap allocations on the audio thread.
    size_t reserveFrames = 0;
    if (reserveFullMax)
    {
        const double reserveSr = juce::jmax(activeSampleRate, 48000.0);
        const int64_t headroomFrames = (activeMasterBars > 0 && activeMasterBpm > 0.0)
            ? computeBarResampleSampleCount(activeMasterBars, activeMasterBpm, reserveSr)
            : (int64_t)std::llround(kMaxCaptureSeconds * reserveSr);
        reserveFrames = static_cast<size_t>(std::max<int64_t>(maxSampleCount, headroomFrames));
    }
    else
    {
        reserveFrames = (targetSampleCount > 0)
            ? static_cast<size_t>(targetSampleCount)
            : static_cast<size_t>(std::min<int64_t>(maxSampleCount, (int64_t)std::llround(15.0 * activeSampleRate)));
    }
    capturedLeft.reserve(reserveFrames);
    capturedRight.reserve(reserveFrames);

    preRollCapacity = waitForThreshold
        ? juce::jmax(256, (int)std::llround(kPreRollSeconds * activeSampleRate))
        : 0;
    preRollLeft.assign((size_t)preRollCapacity, 0.0f);
    preRollRight.assign((size_t)preRollCapacity, 0.0f);
    preRollWritePos = 0;
    preRollValidCount = 0;
}

void MpcSampleCaptureEngine::appendToPreRollLocked(const float* left, const float* right, int numSamples)
{
    if (preRollCapacity <= 0 || numSamples <= 0)
        return;

    for (int i = 0; i < numSamples; ++i)
    {
        preRollLeft[(size_t)preRollWritePos] = left[i];
        preRollRight[(size_t)preRollWritePos] = (right != nullptr) ? right[i] : left[i];
        preRollWritePos = (preRollWritePos + 1) % preRollCapacity;
        if (preRollValidCount < preRollCapacity)
            ++preRollValidCount;
    }
}

void MpcSampleCaptureEngine::flushPreRollToCaptureLocked()
{
    if (preRollCapacity <= 0 || preRollValidCount <= 0)
        return;

    const int startIdx = (preRollWritePos - preRollValidCount + preRollCapacity) % preRollCapacity;
    for (int i = 0; i < preRollValidCount; ++i)
    {
        const int idx = (startIdx + i) % preRollCapacity;
        capturedLeft.push_back(preRollLeft[(size_t)idx]);
        capturedRight.push_back(preRollRight[(size_t)idx]);
    }
    preRollValidCount = 0;
    preRollWritePos = 0;
}

//==============================================================================
// Live Capture Entry Points
//==============================================================================

bool MpcSampleCaptureEngine::startAppOrSystemCapture(uint32_t targetPid,
                                                     const juce::String& sourceLabel,
                                                     bool waitForThreshold,
                                                     float thresholdLinear)
{
    cancelAll();

    if (!Audio::WasapiLoopbackCapture::isSupportedOnThisPlatform())
    {
        setStatusText("Live app/system audio sampling requires Windows WASAPI.");
        return false;
    }

    const juce::String cleanLabel = sourceLabel.isNotEmpty()
        ? sourceLabel
        : (targetPid > 0 ? juce::String("App Audio") : juce::String("System Audio"));

    {
        std::lock_guard<std::mutex> lock(captureMutex);
        activeSourceName = cleanLabel;
        activeMasterBars = 0;
        activeMasterBpm = 0.0;
        hintBpm = 0.0;
        trimSilenceOnFinish = !waitForThreshold;
        resetBuffersLocked(48000.0, 0, (int64_t)std::llround(kMaxCaptureSeconds * 48000.0),
                           waitForThreshold, thresholdLinear, false);
    }

    usingRealLoopback.store(true, std::memory_order_relaxed);
    state.store(waitForThreshold ? MpcCaptureState::ArmedWaitingForAudio : MpcCaptureState::RecordingLoopback,
                std::memory_order_relaxed);
    setStatusText(waitForThreshold
        ? ("Armed (" + cleanLabel + "): hit Play in app to auto-start...")
        : ("Sampling " + cleanLabel + "..."));

    auto sampleCb = [this](const float* l, const float* r, int n, double sr)
    {
        pushExternalAudioBlock(l, r, n, sr);
    };

    const bool started = loopbackCapture.startProcessLoopback(targetPid,
                                                              targetPid != 0,
                                                              cleanLabel,
                                                              std::move(sampleCb));
    if (!started)
    {
        usingRealLoopback.store(false, std::memory_order_relaxed);
        state.store(MpcCaptureState::Idle, std::memory_order_relaxed);
        setStatusText("Failed to start capture: " + loopbackCapture.getLastError());
        return false;
    }

    return true;
}

bool MpcSampleCaptureEngine::startMasterResample(int numBars,
                                                 double projectBpm,
                                                 double sampleRate,
                                                 const juce::String& sourcePrefix)
{
    cancelAll();

    const double sr = (sampleRate > 0.0) ? sampleRate : 44100.0;
    const double bpm = (projectBpm > 0.0) ? projectBpm : 120.0;
    const int64_t targetFrames = (numBars > 0) ? computeBarResampleSampleCount(numBars, bpm, sr) : 0;
    const int64_t maxFrames = (targetFrames > 0) ? targetFrames : (int64_t)std::llround(kMaxCaptureSeconds * sr);
    const juce::String cleanPrefix = sourcePrefix.trim().isNotEmpty() ? sourcePrefix.trim() : juce::String("Master_Resample");

    {
        std::lock_guard<std::mutex> lock(captureMutex);
        activeSourceName = (numBars > 0)
            ? (cleanPrefix + "_" + juce::String(numBars) + "Bars_" + juce::String((int)std::round(bpm)) + "BPM")
            : cleanPrefix;
        activeMasterBars = juce::jmax(0, numBars);
        activeMasterBpm = bpm;
        hintBpm = bpm;
        trimSilenceOnFinish = false; // Preserve exact bar alignment!
        resetBuffersLocked(sr, targetFrames, maxFrames, false, 0.0f, true);
    }

    usingRealLoopback.store(false, std::memory_order_relaxed);
    state.store(MpcCaptureState::RecordingMaster, std::memory_order_relaxed);
    const juce::String niceLabel = cleanPrefix.replaceCharacter('_', ' ');
    setStatusText(numBars > 0
        ? ("Recording " + niceLabel + " (" + juce::String(numBars) + " Bars @ " + juce::String((int)std::round(bpm)) + " BPM)...")
        : ("Recording " + niceLabel + "..."));
    return true;
}

void MpcSampleCaptureEngine::startSyntheticExternalCaptureForTesting(const juce::String& sourceLabel,
                                                                     bool waitForThreshold,
                                                                     float thresholdLinear,
                                                                     double maxSeconds)
{
    cancelAll();
    const double capped = juce::jlimit(0.05, kMaxCaptureSeconds, maxSeconds);
    {
        std::lock_guard<std::mutex> lock(captureMutex);
        activeSourceName = sourceLabel.isNotEmpty() ? sourceLabel : juce::String("SyntheticCapture");
        activeMasterBars = 0;
        activeMasterBpm = 0.0;
        hintBpm = 0.0;
        trimSilenceOnFinish = !waitForThreshold;
        resetBuffersLocked(48000.0, 0, (int64_t)std::llround(capped * 48000.0), waitForThreshold, thresholdLinear, false);
    }
    usingRealLoopback.store(false, std::memory_order_relaxed);
    state.store(waitForThreshold ? MpcCaptureState::ArmedWaitingForAudio : MpcCaptureState::RecordingLoopback,
                std::memory_order_relaxed);
}

void MpcSampleCaptureEngine::pushExternalAudioBlock(const float* left,
                                                    const float* right,
                                                    int numSamples,
                                                    double sampleRate)
{
    if (left == nullptr || numSamples <= 0)
        return;

    const auto curState = state.load(std::memory_order_relaxed);
    if (curState != MpcCaptureState::ArmedWaitingForAudio && curState != MpcCaptureState::RecordingLoopback)
        return;

    float blockPeak = 0.0f;
    for (int i = 0; i < numSamples; ++i)
    {
        const float l = std::abs(left[i]);
        const float r = (right != nullptr) ? std::abs(right[i]) : l;
        blockPeak = juce::jmax(blockPeak, juce::jmax(l, r));
    }
    const float prevPeak = inputPeakLevel.load(std::memory_order_relaxed);
    inputPeakLevel.store(juce::jmax(blockPeak, prevPeak * 0.75f), std::memory_order_relaxed);

    std::lock_guard<std::mutex> lock(captureMutex);

    // Sync actual loopback endpoint sample rate on first packet before any frames are recorded
    if (sampleRate > 0.0 && capturedLeft.empty() && std::abs(sampleRate - activeSampleRate) > 1.0)
    {
        const double maxSec = (activeSampleRate > 0.0) ? ((double)maxSampleCount / activeSampleRate) : kMaxCaptureSeconds;
        activeSampleRate = sampleRate;
        capturedSampleRateAtomic.store(sampleRate, std::memory_order_relaxed);
        maxSampleCount = juce::jmax<int64_t>(1, (int64_t)std::llround(maxSec * sampleRate));
        if (preRollCapacity > 0)
        {
            preRollCapacity = juce::jmax(256, (int)std::llround(kPreRollSeconds * sampleRate));
            preRollLeft.assign((size_t)preRollCapacity, 0.0f);
            preRollRight.assign((size_t)preRollCapacity, 0.0f);
            preRollWritePos = 0;
            preRollValidCount = 0;
        }
    }

    if (curState == MpcCaptureState::ArmedWaitingForAudio)
    {
        int triggerOffset = -1;
        for (int i = 0; i < numSamples; ++i)
        {
            const float l = std::abs(left[i]);
            const float r = (right != nullptr) ? std::abs(right[i]) : l;
            if (l >= armThresholdLinear || r >= armThresholdLinear)
            {
                triggerOffset = i;
                break;
            }
        }

        if (triggerOffset < 0)
        {
            appendToPreRollLocked(left, right, numSamples);
            return;
        }

        // Threshold crossed: append samples before trigger to pre-roll, flush pre-roll, then record remainder!
        if (triggerOffset > 0)
            appendToPreRollLocked(left, right, triggerOffset);
        flushPreRollToCaptureLocked();

        state.store(MpcCaptureState::RecordingLoopback, std::memory_order_relaxed);
        setStatusText("Recording " + activeSourceName + "...");

        const int rem = numSamples - triggerOffset;
        const int64_t spaceLeft = maxSampleCount - (int64_t)capturedLeft.size();
        const int toCopy = static_cast<int>(std::min<int64_t>((int64_t)rem, juce::jmax<int64_t>(0, spaceLeft)));
        for (int i = 0; i < toCopy; ++i)
        {
            const int srcIdx = triggerOffset + i;
            capturedLeft.push_back(left[srcIdx]);
            capturedRight.push_back((right != nullptr) ? right[srcIdx] : left[srcIdx]);
        }
        capturedFrameCount.store((int64_t)capturedLeft.size(), std::memory_order_relaxed);
        if ((int64_t)capturedLeft.size() >= maxSampleCount)
            autoStopTriggered.store(true, std::memory_order_relaxed);
        return;
    }

    // RecordingLoopback
    const int64_t spaceLeft = maxSampleCount - (int64_t)capturedLeft.size();
    if (spaceLeft <= 0)
    {
        autoStopTriggered.store(true, std::memory_order_relaxed);
        return;
    }

    const int toCopy = static_cast<int>(std::min<int64_t>((int64_t)numSamples, spaceLeft));
    capturedLeft.insert(capturedLeft.end(), left, left + toCopy);
    if (right != nullptr)
        capturedRight.insert(capturedRight.end(), right, right + toCopy);
    else
        capturedRight.insert(capturedRight.end(), left, left + toCopy);

    capturedFrameCount.store((int64_t)capturedLeft.size(), std::memory_order_relaxed);
    if ((int64_t)capturedLeft.size() >= maxSampleCount)
        autoStopTriggered.store(true, std::memory_order_relaxed);
}

void MpcSampleCaptureEngine::pushMasterAudioBlock(const float* left,
                                                  const float* right,
                                                  int numSamples,
                                                  double sampleRate)
{
    if (left == nullptr || numSamples <= 0)
        return;

    if (state.load(std::memory_order_relaxed) != MpcCaptureState::RecordingMaster)
        return;

    if (autoStopTriggered.load(std::memory_order_relaxed))
        return;

    float blockPeak = 0.0f;
    for (int i = 0; i < numSamples; ++i)
    {
        const float l = std::abs(left[i]);
        const float r = (right != nullptr) ? std::abs(right[i]) : l;
        blockPeak = juce::jmax(blockPeak, juce::jmax(l, r));
    }
    const float prevPeak = inputPeakLevel.load(std::memory_order_relaxed);
    inputPeakLevel.store(juce::jmax(blockPeak, prevPeak * 0.75f), std::memory_order_relaxed);

    // Non-blocking try_lock on audio thread!
    std::unique_lock<std::mutex> lock(captureMutex, std::try_to_lock);
    if (!lock.owns_lock())
        return;

    if (sampleRate > 0.0 && capturedLeft.empty() && std::abs(sampleRate - activeSampleRate) > 1.0)
    {
        activeSampleRate = sampleRate;
        capturedSampleRateAtomic.store(sampleRate, std::memory_order_relaxed);
        const int64_t capLimit = static_cast<int64_t>(std::min(capturedLeft.capacity(), capturedRight.capacity()));
        if (activeMasterBars > 0 && activeMasterBpm > 0.0)
        {
            targetSampleCount = computeBarResampleSampleCount(activeMasterBars, activeMasterBpm, sampleRate);
            maxSampleCount = (capLimit > 0) ? juce::jmin(targetSampleCount, capLimit) : targetSampleCount;
            targetSeconds.store((double)maxSampleCount / sampleRate, std::memory_order_relaxed);
        }
        else
        {
            const int64_t fullMax = (int64_t)std::llround(kMaxCaptureSeconds * sampleRate);
            maxSampleCount = (capLimit > 0) ? juce::jmin(fullMax, capLimit) : fullMax;
        }
    }

    const int64_t capLeft = static_cast<int64_t>(std::min(capturedLeft.capacity(), capturedRight.capacity()))
                          - static_cast<int64_t>(capturedLeft.size());
    const int64_t spaceLeft = std::min(maxSampleCount - (int64_t)capturedLeft.size(), capLeft);
    if (spaceLeft <= 0)
    {
        autoStopTriggered.store(true, std::memory_order_relaxed);
        return;
    }

    const int toCopy = static_cast<int>(std::min<int64_t>((int64_t)numSamples, spaceLeft));
    capturedLeft.insert(capturedLeft.end(), left, left + toCopy);
    if (right != nullptr)
        capturedRight.insert(capturedRight.end(), right, right + toCopy);
    else
        capturedRight.insert(capturedRight.end(), left, left + toCopy);

    capturedFrameCount.store((int64_t)capturedLeft.size(), std::memory_order_relaxed);
    if ((int64_t)capturedLeft.size() >= maxSampleCount
        || (int64_t)capturedLeft.size() >= (int64_t)std::min(capturedLeft.capacity(), capturedRight.capacity()))
        autoStopTriggered.store(true, std::memory_order_relaxed);
}

MpcCaptureResult MpcSampleCaptureEngine::finalizeCapturedAudioLocked(bool saveToDisk)
{
    MpcCaptureResult res;
    res.sourceName = activeSourceName;
    res.detectedOrHintBpm = hintBpm;

    if (capturedLeft.size() < 64)
    {
        res.success = false;
        res.errorMessage = "No audio was captured. Make sure the source app is playing audio.";
        return res;
    }

    auto data = buildSampleDataFromCaptured(capturedLeft,
                                            capturedRight,
                                            activeSampleRate,
                                            activeSourceName,
                                            trimSilenceOnFinish);
    if (data == nullptr)
    {
        res.success = false;
        res.errorMessage = "Captured audio buffer was empty or silent.";
        return res;
    }

    if (saveToDisk)
    {
        const auto dir = (outputDirectory != juce::File()) ? outputDirectory : resolveCapturedSamplesDirectory({});
        dir.createDirectory();
        const auto timestamp = juce::Time::getCurrentTime().formatted("%Y%m%d_%H%M%S");
        const auto fileName = sanitizeFileStem(activeSourceName) + "_" + timestamp + ".wav";
        juce::File outFile = dir.getNonexistentChildFile(fileName.upToLastOccurrenceOf(".wav", false, true), ".wav", false);

        if (writeSampleDataToWav(*data, outFile))
        {
            data->sourceFile = outFile;
            res.savedWavFile = outFile;
        }
    }

    res.sampleData = data;
    res.success = true;
    return res;
}

MpcCaptureResult MpcSampleCaptureEngine::stopCapture(bool discard)
{
    const auto prevState = state.exchange(MpcCaptureState::Idle, std::memory_order_relaxed);
    const bool wasRealLoopback = usingRealLoopback.exchange(false, std::memory_order_relaxed);
    autoStopTriggered.store(false, std::memory_order_relaxed);
    inputPeakLevel.store(0.0f, std::memory_order_relaxed);

    // Read any async WASAPI loopback error BEFORE stop() clears status/lastError
    const juce::String loopbackErr = wasRealLoopback ? loopbackCapture.getLastError() : juce::String();

    // Always join WASAPI capture thread OUTSIDE captureMutex so its final packet cannot deadlock
    loopbackCapture.stop();

    MpcCaptureResult res;
    if (prevState == MpcCaptureState::Idle || prevState == MpcCaptureState::DownloadingUrl)
        return res;

    {
        std::lock_guard<std::mutex> lock(captureMutex);
        if (!discard)
            res = finalizeCapturedAudioLocked(true);
        capturedLeft.clear();
        capturedRight.clear();
        preRollLeft.clear();
        preRollRight.clear();
        capturedFrameCount.store(0, std::memory_order_relaxed);
    }

    if (discard)
    {
        setStatusText("Capture cancelled");
        return res;
    }

    if (!res.success && loopbackErr.isNotEmpty())
        res.errorMessage = loopbackErr;

    if (res.success && res.sampleData != nullptr)
    {
        const double sec = (double)res.sampleData->lengthInSamples / juce::jmax(1.0, res.sampleData->sampleRate);
        setStatusText("Captured " + juce::String(sec, 2) + "s from " + res.sourceName);
    }
    else
    {
        setStatusText(res.errorMessage.isNotEmpty() ? res.errorMessage : juce::String("Capture stopped (no audio)"));
    }

    CompletionCallback cbCopy;
    {
        std::lock_guard<std::mutex> lock(callbackMutex);
        cbCopy = completionCallback;
    }
    if (cbCopy)
        cbCopy(res);

    return res;
}

//==============================================================================
// Background YouTube / URL Direct Sample Grab (yt-dlp + ffmpeg)
//==============================================================================

bool MpcSampleCaptureEngine::startYouTubeUrlGrab(const juce::String& url,
                                                 double startSeconds,
                                                 double durationSeconds,
                                                 const juce::String& pythonExecutablePath,
                                                 juce::AudioFormatManager& /*formatManager*/)
{
    cancelAll();

    const auto cleanUrl = url.trim();
    if (!isValidSampleUrl(cleanUrl))
    {
        setStatusText("Enter a valid https:// YouTube or audio URL.");
        return false;
    }

    const double clampedStart = juce::jmax(0.0, startSeconds);
    const double clampedDur = juce::jlimit(2.0, kMaxCaptureSeconds, durationSeconds);
    const auto targetDir = getOutputDirectory();
    targetDir.createDirectory();

    urlCancelRequested.store(false, std::memory_order_relaxed);
    state.store(MpcCaptureState::DownloadingUrl, std::memory_order_relaxed);
    setStatusText("Downloading YouTube / URL sample (" + formatMmSs(clampedStart)
                  + " - " + formatMmSs(clampedStart + clampedDur) + ")...");

    urlWorkerThread = std::thread([this, cleanUrl, clampedStart, clampedDur, pythonExecutablePath, targetDir]()
    {
        MpcCaptureResult result;
        result.sourceName = "YouTube_Sample";

        const auto timestamp = juce::Time::getCurrentTime().formatted("%Y%m%d_%H%M%S");
        const auto uniqueWav = targetDir.getNonexistentChildFile("yt_sample_" + timestamp, ".wav", false);
        const auto baseName = uniqueWav.getFileNameWithoutExtension();
        const juce::File outTemplate = targetDir.getChildFile(baseName + ".%(ext)s");
        const juce::File expectedWav = uniqueWav;

        const auto ffmpegDir = findFfmpegDirectory();
        const auto sectionArg = formatYtDlpSectionArg(clampedStart, clampedDur);

        auto onProgressLine = [this](const juce::String& line)
        {
            if (line.startsWith("[download]"))
            {
                if (line.contains("%"))
                    setStatusText("URL grab " + line.fromFirstOccurrenceOf("[download]", false, false).trim());
            }
            else if (line.startsWith("[ExtractAudio]"))
            {
                setStatusText("Converting downloaded audio to WAV...");
            }
        };

        auto runYtDlp = [&](bool useSection) -> std::pair<bool, juce::String>
        {
            juce::StringArray args;
            if (pythonExecutablePath.isNotEmpty() && juce::File(pythonExecutablePath).existsAsFile())
            {
                args.add(pythonExecutablePath);
                args.add("-X");
                args.add("utf8");
                args.add("-m");
                args.add("yt_dlp");
            }
            else
            {
                args.add("yt-dlp");
            }

            args.add("--no-playlist");
            args.add("--no-warnings");
            args.add("--newline");
            args.add("-f");
            args.add("bestaudio/best");
            args.add("--extract-audio");
            args.add("--audio-format");
            args.add("wav");
            args.add("--audio-quality");
            args.add("0");
            if (ffmpegDir.exists())
            {
                args.add("--ffmpeg-location");
                args.add(ffmpegDir.getFullPathName());
            }
            if (useSection)
            {
                args.add("--download-sections");
                args.add(sectionArg);
                if (clampedStart > 0.0 || clampedDur < kMaxCaptureSeconds)
                    args.add("--force-keyframes-at-cuts");
            }
            args.add("-o");
            args.add(outTemplate.getFullPathName());
            args.add(cleanUrl);

            juce::String outputText;
            int exitCode = -1;

           #if JUCE_WINDOWS
            if (!runProcessWithStreamingDrain(args, urlCancelRequested, onProgressLine, outputText, exitCode))
                return { false, "Could not launch yt-dlp (check Python .venv or PATH)." };
           #else
            juce::ChildProcess proc;
            if (!proc.start(args, juce::ChildProcess::wantStdOut | juce::ChildProcess::wantStdErr))
                return { false, "Could not launch yt-dlp (check Python .venv or PATH)." };

            char chunk[2048];
            while (proc.isRunning())
            {
                if (urlCancelRequested.load(std::memory_order_relaxed))
                {
                    proc.kill();
                    break;
                }
                const int n = proc.readProcessOutput(chunk, (int)sizeof(chunk));
                if (n > 0)
                    outputText += juce::String::fromUTF8(chunk, n);
                else
                    std::this_thread::sleep_for(std::chrono::milliseconds(25));
            }
            outputText += proc.readAllProcessOutput();
            exitCode = proc.getExitCode();
           #endif

            if (urlCancelRequested.load(std::memory_order_relaxed))
                return { false, "Download cancelled." };

            if (exitCode == 0 && expectedWav.existsAsFile() && expectedWav.getSize() > 128)
                return { true, {} };

            // Extract concise error tail
            juce::StringArray lines;
            lines.addLines(outputText);
            juce::String lastErr;
            for (int i = lines.size() - 1; i >= 0; --i)
            {
                const auto l = lines[i].trim();
                if (l.isNotEmpty())
                {
                    lastErr = l;
                    break;
                }
            }
            return { false, lastErr.isNotEmpty() ? lastErr : ("yt-dlp exited with code " + juce::String(exitCode)) };
        };

        auto [ok, errMsg] = runYtDlp(true);
        bool usedFallback = false;
        if (!ok && !urlCancelRequested.load(std::memory_order_relaxed))
        {
            // Fallback without --download-sections (some audio URLs/streams reject partial range cuts).
            // We will trim the downloaded WAV to [clampedStart, clampedStart + clampedDur] in C++ below.
            usedFallback = true;
            setStatusText("Retrying full audio grab + trimming to " + formatMmSs(clampedStart)
                          + " - " + formatMmSs(clampedStart + clampedDur) + "...");
            expectedWav.deleteFile();
            std::tie(ok, errMsg) = runYtDlp(false);
        }

        if (urlCancelRequested.load(std::memory_order_relaxed))
        {
            expectedWav.deleteFile();
            state.store(MpcCaptureState::Idle, std::memory_order_relaxed);
            setStatusText("URL sample grab cancelled");
            return;
        }

        if (ok && expectedWav.existsAsFile())
        {
            // Thread-local AudioFormatManager avoids any cross-thread race with AudioEngine
            juce::AudioFormatManager localFormatManager;
            localFormatManager.registerBasicFormats();

            bool needsTrim = usedFallback;
            if (!needsTrim)
            {
                if (std::unique_ptr<juce::AudioFormatReader> probeReader(localFormatManager.createReaderFor(expectedWav));
                    probeReader != nullptr && probeReader->sampleRate > 0.0 && probeReader->lengthInSamples > 0)
                {
                    const double fileSec = static_cast<double>(probeReader->lengthInSamples) / probeReader->sampleRate;
                    if (fileSec > clampedDur + 1.5)
                        needsTrim = true;
                }
            }

            juce::String trimError;
            std::shared_ptr<const MpcPadSampleData> decoded;
            if (needsTrim)
            {
                decoded = trimAudioFileToRange(expectedWav, clampedStart, clampedDur, localFormatManager, &trimError);
            }
            else
            {
                decoded = MpcPadSampler::decodeSampleFile(expectedWav, localFormatManager, kMaxCaptureSeconds);
            }

            if (decoded != nullptr && decoded->lengthInSamples > 0)
            {
                result.success = true;
                result.sampleData = decoded;
                result.savedWavFile = expectedWav;
                result.sourceName = expectedWav.getFileNameWithoutExtension();
                const double sec = (double)decoded->lengthInSamples / juce::jmax(1.0, decoded->sampleRate);
                setStatusText("Grabbed " + juce::String(sec, 2) + "s from URL -> ready to chop!");
            }
            else
            {
                result.success = false;
                result.errorMessage = trimError.isNotEmpty()
                    ? trimError
                    : juce::String("Downloaded file could not be decoded as WAV audio.");
                setStatusText(result.errorMessage);
            }
        }
        else
        {
            result.success = false;
            result.errorMessage = "URL grab failed: " + errMsg + " (Tip: use App Loopback to record live from Chrome/YouTube!)";
            setStatusText(result.errorMessage);
        }

        state.store(MpcCaptureState::Idle, std::memory_order_relaxed);

        CompletionCallback cbCopy;
        {
            std::lock_guard<std::mutex> lock(callbackMutex);
            cbCopy = completionCallback;
        }
        if (cbCopy)
            cbCopy(result);
    });

    return true;
}

void MpcSampleCaptureEngine::joinUrlThread()
{
    urlCancelRequested.store(true, std::memory_order_relaxed);
    if (urlWorkerThread.joinable())
        urlWorkerThread.join();
    urlCancelRequested.store(false, std::memory_order_relaxed);
}

void MpcSampleCaptureEngine::cancelAll()
{
    joinUrlThread();
    if (state.load(std::memory_order_relaxed) != MpcCaptureState::Idle || loopbackCapture.isRunning())
        stopCapture(true);
    else
        loopbackCapture.stop();
}

} // namespace mmg
