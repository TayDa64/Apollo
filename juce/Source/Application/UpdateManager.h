/*
  ==============================================================================

    UpdateManager.h

    Header-only C++17 manager for Apollo Desktop in-app auto-updates:
    - SemVer parsing and comparison (e.g. "1.0.0", "v1.2.3", "1.2.3-beta")
    - Manifest JSON parsing (flat and nested web/worker /v1/manifest schema)
    - Strict HTTPS-only transport guard (allowing http://127.0.0.1[:port] for tests)
    - Streaming 64KB chunk pure C++17 FIPS 180-4 SHA-256 verification
      (zero extra JUCE module dependencies across headless test targets)
    - Safe installer download with exact size + SHA-256 enforcement and
      automatic cleanup of corrupted/mismatched files

    Pure ASCII, MSVC /W4 clean.

  ==============================================================================
*/

#pragma once

#include <juce_core/juce_core.h>
#include <array>
#include <cstdint>
#include <cstring>
#include <functional>
#include <utility>
#include <vector>

namespace ApolloUpdates
{

inline constexpr const char* kCurrentAppVersion = "1.0.0";
inline constexpr const char* kDefaultManifestUrl = "https://api.likulabs.com/v1/manifest";
inline constexpr const char* kLegacyManifestUrl = "https://apollo-license-api.liku408.workers.dev/v1/manifest";
inline constexpr const char* kManifestUrlEnvVar = "APOLLO_UPDATE_MANIFEST_URL";

//==============================================================================
// Pure C++17 streaming FIPS 180-4 SHA-256 (zero external module dependencies)
namespace detail
{

inline uint32_t sha256Rotr(uint32_t x, uint32_t n) noexcept
{
    return (x >> n) | (x << (32u - n));
}

class Sha256Hasher
{
public:
    Sha256Hasher() noexcept
    {
        reset();
    }

    void reset() noexcept
    {
        hashState = {
            0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
            0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
        };
        totalBytes = 0ULL;
        bufferLen = 0u;
    }

    void update(const uint8_t* data, size_t len) noexcept
    {
        if (data == nullptr || len == 0u)
            return;

        totalBytes += static_cast<uint64_t>(len);
        size_t offset = 0u;

        if (bufferLen > 0u)
        {
            const size_t toCopy = juce::jmin<size_t>(64u - bufferLen, len);
            std::memcpy(blockBuffer.data() + bufferLen, data, toCopy);
            bufferLen += toCopy;
            offset += toCopy;
            if (bufferLen == 64u)
            {
                processBlock(blockBuffer.data());
                bufferLen = 0u;
            }
        }

        while (offset + 64u <= len)
        {
            processBlock(data + offset);
            offset += 64u;
        }

        if (offset < len)
        {
            const size_t remaining = len - offset;
            std::memcpy(blockBuffer.data(), data + offset, remaining);
            bufferLen = remaining;
        }
    }

    juce::String finalizeHex()
    {
        const uint64_t totalBits = totalBytes * 8ULL;

        blockBuffer[bufferLen++] = 0x80u;
        if (bufferLen > 56u)
        {
            while (bufferLen < 64u)
                blockBuffer[bufferLen++] = 0x00u;
            processBlock(blockBuffer.data());
            bufferLen = 0u;
        }

        while (bufferLen < 56u)
            blockBuffer[bufferLen++] = 0x00u;

        for (size_t byteIdx = 0u; byteIdx < 8u; ++byteIdx)
        {
            const unsigned int shift = static_cast<unsigned int>((7u - byteIdx) * 8u);
            blockBuffer[56u + byteIdx] = static_cast<uint8_t>((totalBits >> shift) & 0xFFULL);
        }

        processBlock(blockBuffer.data());
        bufferLen = 0u;

        static constexpr char kHexDigits[] = "0123456789abcdef";
        char hexOut[65];
        for (size_t wordIdx = 0u; wordIdx < 8u; ++wordIdx)
        {
            for (size_t nibIdx = 0u; nibIdx < 8u; ++nibIdx)
            {
                const uint32_t shift = static_cast<uint32_t>((7u - nibIdx) * 4u);
                hexOut[wordIdx * 8u + nibIdx] = kHexDigits[(hashState[wordIdx] >> shift) & 0x0Fu];
            }
        }
        hexOut[64] = '\0';
        return juce::String(hexOut);
    }

private:
    void processBlock(const uint8_t block[64]) noexcept
    {
        static constexpr std::array<uint32_t, 64> kRoundConstants = {
            0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u,
            0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
            0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u,
            0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
            0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
            0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
            0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
            0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
            0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u,
            0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
            0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u,
            0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
            0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u,
            0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
            0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
            0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
        };

        std::array<uint32_t, 64> w {};
        for (size_t i = 0u; i < 16u; ++i)
        {
            const size_t idx = i * 4u;
            w[i] = (static_cast<uint32_t>(block[idx]) << 24u)
                 | (static_cast<uint32_t>(block[idx + 1u]) << 16u)
                 | (static_cast<uint32_t>(block[idx + 2u]) << 8u)
                 | static_cast<uint32_t>(block[idx + 3u]);
        }

        for (size_t i = 16u; i < 64u; ++i)
        {
            const uint32_t s0 = sha256Rotr(w[i - 15u], 7u)
                              ^ sha256Rotr(w[i - 15u], 18u)
                              ^ (w[i - 15u] >> 3u);
            const uint32_t s1 = sha256Rotr(w[i - 2u], 17u)
                              ^ sha256Rotr(w[i - 2u], 19u)
                              ^ (w[i - 2u] >> 10u);
            w[i] = w[i - 16u] + s0 + w[i - 7u] + s1;
        }

        uint32_t a = hashState[0];
        uint32_t b = hashState[1];
        uint32_t c = hashState[2];
        uint32_t d = hashState[3];
        uint32_t e = hashState[4];
        uint32_t f = hashState[5];
        uint32_t g = hashState[6];
        uint32_t hv = hashState[7];

        for (size_t i = 0u; i < 64u; ++i)
        {
            const uint32_t bigS1 = sha256Rotr(e, 6u) ^ sha256Rotr(e, 11u) ^ sha256Rotr(e, 25u);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t temp1 = hv + bigS1 + ch + kRoundConstants[i] + w[i];
            const uint32_t bigS0 = sha256Rotr(a, 2u) ^ sha256Rotr(a, 13u) ^ sha256Rotr(a, 22u);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t temp2 = bigS0 + maj;

            hv = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }

        hashState[0] += a;
        hashState[1] += b;
        hashState[2] += c;
        hashState[3] += d;
        hashState[4] += e;
        hashState[5] += f;
        hashState[6] += g;
        hashState[7] += hv;
    }

    std::array<uint32_t, 8> hashState {};
    uint64_t totalBytes = 0ULL;
    std::array<uint8_t, 64> blockBuffer {};
    size_t bufferLen = 0u;
};

inline bool parseNonNegativeDecimalPart(const juce::String& part, int& outValue) noexcept
{
    const int len = part.length();
    if (len <= 0 || len > 9)
        return false;

    int value = 0;
    for (int i = 0; i < len; ++i)
    {
        const auto ch = part[i];
        if (ch < '0' || ch > '9')
            return false;
        value = value * 10 + static_cast<int>(ch - '0');
    }

    outValue = value;
    return true;
}

inline bool isValidPortString(const juce::String& portStr) noexcept
{
    const int len = portStr.length();
    if (len <= 0 || len > 5)
        return false;

    int portVal = 0;
    for (int i = 0; i < len; ++i)
    {
        const auto ch = portStr[i];
        if (ch < '0' || ch > '9')
            return false;
        portVal = portVal * 10 + static_cast<int>(ch - '0');
    }

    return portVal > 0 && portVal <= 65535;
}

inline juce::String readTrimmedProperty(juce::DynamicObject* obj, const char* key)
{
    if (obj == nullptr || !obj->hasProperty(key))
        return {};
    const auto v = obj->getProperty(key);
    if (v.isVoid() || v.isUndefined())
        return {};
    return v.toString().trim();
}

inline int64_t readNonNegativeInt64Property(juce::DynamicObject* obj, const char* key)
{
    if (obj == nullptr || !obj->hasProperty(key))
        return 0;

    const auto v = obj->getProperty(key);
    if (v.isVoid() || v.isUndefined())
        return 0;

    int64_t parsed = 0;
    if (v.isInt64())
        parsed = static_cast<int64_t>(static_cast<juce::int64>(v));
    else if (v.isInt())
        parsed = static_cast<int64_t>(static_cast<int>(v));
    else if (v.isDouble())
        parsed = static_cast<int64_t>(static_cast<double>(v));
    else if (v.isString())
        parsed = static_cast<int64_t>(v.toString().trim().getLargeIntValue());

    return parsed > 0 ? parsed : 0;
}

inline juce::String sanitizeVersionForFilename(const juce::String& rawVersion)
{
    juce::String cleaned = rawVersion.trim();
    if (cleaned.startsWithIgnoreCase("v"))
        cleaned = cleaned.substring(1);

    juce::String safe;
    const int len = cleaned.length();
    for (int i = 0; i < len; ++i)
    {
        const auto ch = cleaned[i];
        const bool ok = (ch >= '0' && ch <= '9')
                     || (ch >= 'a' && ch <= 'z')
                     || (ch >= 'A' && ch <= 'Z')
                     || ch == '.'
                     || ch == '-'
                     || ch == '_';
        if (ok)
            safe += ch;
    }

    while (safe.contains(".."))
        safe = safe.replace("..", ".");
    safe = safe.trimCharactersAtStart("._-").trimCharactersAtEnd("._-");
    return safe.isNotEmpty() ? safe : juce::String("latest");
}

} // namespace detail

//==============================================================================
// Strict HTTPS guard allowing http://127.0.0.1[:port] exclusively for local tests
inline bool isSafeHttpsOrLoopbackUrl(const juce::String& url)
{
    if (url.isEmpty())
        return false;

    const int len = url.length();
    for (int i = 0; i < len; ++i)
    {
        const auto ch = url[i];
        if (ch <= 0x20 || ch >= 0x7F)
            return false;
    }

    const bool isHttps = url.startsWithIgnoreCase("https://");
    const bool isHttp = !isHttps && url.startsWithIgnoreCase("http://");
    if (!isHttps && !isHttp)
        return false;

    const juce::String rest = url.substring(isHttps ? 8 : 7);
    if (rest.isEmpty())
        return false;

    int authEnd = rest.length();
    for (int i = 0; i < rest.length(); ++i)
    {
        const auto ch = rest[i];
        if (ch == '/' || ch == '?' || ch == '#')
        {
            authEnd = i;
            break;
        }
    }

    const juce::String authority = rest.substring(0, authEnd);
    if (authority.isEmpty() || authority.containsChar('@') || authority.containsChar('\\'))
        return false;

    juce::String host = authority;
    const int colonIdx = authority.indexOfChar(':');
    if (colonIdx >= 0)
    {
        host = authority.substring(0, colonIdx);
        const juce::String portStr = authority.substring(colonIdx + 1);
        if (!detail::isValidPortString(portStr))
            return false;
    }

    if (isHttp)
        return host == "127.0.0.1";

    if (host.length() < 3 || host.startsWithChar('.') || host.endsWithChar('.') || host.contains(".."))
        return false;

    bool hasDot = false;
    for (int i = 0; i < host.length(); ++i)
    {
        const auto ch = host[i];
        const bool isAlphaNum = (ch >= 'a' && ch <= 'z')
                             || (ch >= 'A' && ch <= 'Z')
                             || (ch >= '0' && ch <= '9');
        if (ch == '.')
        {
            hasDot = true;
            continue;
        }
        if (!isAlphaNum && ch != '-')
            return false;
    }

    return hasDot;
}

//==============================================================================
// SemVer Model & Comparison
struct SemVer
{
    int major = 0;
    int minor = 0;
    int patch = 0;
    bool valid = false;
};

inline SemVer parseSemVer(const juce::String& raw)
{
    juce::String s = raw.trim();
    if (s.isEmpty())
        return {};

    if (s[0] == 'v' || s[0] == 'V')
        s = s.substring(1);

    int suffixIdx = s.length();
    const int dashIdx = s.indexOfChar('-');
    if (dashIdx >= 0 && dashIdx < suffixIdx)
        suffixIdx = dashIdx;
    const int plusIdx = s.indexOfChar('+');
    if (plusIdx >= 0 && plusIdx < suffixIdx)
        suffixIdx = plusIdx;

    const juce::String core = s.substring(0, suffixIdx);
    const int dot1 = core.indexOfChar('.');
    if (dot1 <= 0)
        return {};

    const int dot2 = core.indexOfChar(dot1 + 1, '.');
    if (dot2 <= dot1 + 1)
        return {};

    if (core.indexOfChar(dot2 + 1, '.') >= 0)
        return {};

    SemVer parsed;
    if (!detail::parseNonNegativeDecimalPart(core.substring(0, dot1), parsed.major))
        return {};
    if (!detail::parseNonNegativeDecimalPart(core.substring(dot1 + 1, dot2), parsed.minor))
        return {};
    if (!detail::parseNonNegativeDecimalPart(core.substring(dot2 + 1), parsed.patch))
        return {};

    parsed.valid = true;
    return parsed;
}

inline int compareSemVer(const juce::String& a, const juce::String& b)
{
    const SemVer va = parseSemVer(a);
    const SemVer vb = parseSemVer(b);

    if (!va.valid && !vb.valid)
        return 0;
    if (!va.valid)
        return -1;
    if (!vb.valid)
        return 1;

    if (va.major != vb.major)
        return (va.major < vb.major) ? -1 : 1;
    if (va.minor != vb.minor)
        return (va.minor < vb.minor) ? -1 : 1;
    if (va.patch != vb.patch)
        return (va.patch < vb.patch) ? -1 : 1;
    return 0;
}

//==============================================================================
// Update Manifest & Result Models
struct UpdateManifest
{
    juce::String latestVersion;
    juce::String downloadUrl;
    juce::String sha256;
    int64_t sizeBytes = 0;
    juce::String releaseNotes;
    juce::String releasedAt;
    juce::String minOs;
    bool valid = false;
};

struct UpdateCheckResult
{
    bool ok = false;
    bool updateAvailable = false;
    juce::String currentVersion;
    UpdateManifest manifest;
    juce::String errorMessage;
};

struct UpdateDownloadResult
{
    bool ok = false;
    juce::File installerFile;
    juce::String computedSha256;
    juce::String errorMessage;
};

//==============================================================================
// UpdateManager
class UpdateManager
{
public:
    struct HttpGetResponse
    {
        int statusCode = 0;
        juce::String body;
        juce::String error;
    };

    using HttpGetFn = std::function<HttpGetResponse(const juce::String& url)>;
    using HttpDownloadFn = std::function<bool(const juce::String& url,
                                              const juce::File& destFile,
                                              juce::String& outError)>;

    UpdateManager()
        : manifestUrl(kDefaultManifestUrl)
    {
        const juce::String envUrl = juce::SystemStats::getEnvironmentVariable(kManifestUrlEnvVar, {}).trim();
        if (envUrl.isNotEmpty() && isSafeHttpsOrLoopbackUrl(envUrl))
            manifestUrl = envUrl;
    }

    void setManifestUrl(const juce::String& url)
    {
        const juce::String trimmed = url.trim();
        if (trimmed.isNotEmpty() && isSafeHttpsOrLoopbackUrl(trimmed))
            manifestUrl = trimmed;
    }

    juce::String getManifestUrl() const
    {
        return manifestUrl;
    }

    void setHttpGetForTesting(HttpGetFn fn)
    {
        httpGetFn = std::move(fn);
    }

    void setHttpDownloadForTesting(HttpDownloadFn fn)
    {
        httpDownloadFn = std::move(fn);
    }

    static bool isSafeHttpsOrLoopbackUrl(const juce::String& url)
    {
        return ApolloUpdates::isSafeHttpsOrLoopbackUrl(url);
    }

    static bool isValidSha256Hex(const juce::String& hex)
    {
        if (hex.length() != 64)
            return false;

        for (int i = 0; i < 64; ++i)
        {
            const auto ch = hex[i];
            const bool isDigit = (ch >= '0' && ch <= '9');
            const bool isLower = (ch >= 'a' && ch <= 'f');
            const bool isUpper = (ch >= 'A' && ch <= 'F');
            if (!isDigit && !isLower && !isUpper)
                return false;
        }
        return true;
    }

    static juce::String computeFileSha256Hex(const juce::File& file)
    {
        if (file == juce::File() || !file.existsAsFile())
            return {};

        juce::FileInputStream stream(file);
        if (!stream.openedOk())
            return {};

        detail::Sha256Hasher hasher;
        std::vector<uint8_t> chunk(65536u);
        while (!stream.isExhausted())
        {
            const int bytesRead = stream.read(chunk.data(), static_cast<int>(chunk.size()));
            if (bytesRead <= 0)
                break;
            hasher.update(chunk.data(), static_cast<size_t>(bytesRead));
        }

        return hasher.finalizeHex();
    }

    static UpdateManifest parseManifestJson(const juce::String& jsonText)
    {
        UpdateManifest manifest;
        if (jsonText.trim().isEmpty())
            return manifest;

        const juce::var parsed = juce::JSON::parse(jsonText);
        auto* root = parsed.getDynamicObject();
        if (root == nullptr)
            return manifest;

        auto* coreObj = root->getProperty("core").getDynamicObject();

        manifest.latestVersion = detail::readTrimmedProperty(root, "latest_version");
        if (manifest.latestVersion.isEmpty())
            manifest.latestVersion = detail::readTrimmedProperty(coreObj, "version");
        if (manifest.latestVersion.isEmpty())
            manifest.latestVersion = detail::readTrimmedProperty(root, "version");

        manifest.downloadUrl = detail::readTrimmedProperty(root, "download_url");
        if (manifest.downloadUrl.isEmpty())
            manifest.downloadUrl = detail::readTrimmedProperty(coreObj, "download_url");

        const juce::String rootSha = detail::readTrimmedProperty(root, "sha256");
        const juce::String coreSha = detail::readTrimmedProperty(coreObj, "sha256");
        if (isValidSha256Hex(rootSha))
            manifest.sha256 = rootSha;
        else if (isValidSha256Hex(coreSha))
            manifest.sha256 = coreSha;
        else
            manifest.sha256 = rootSha.isNotEmpty() ? rootSha : coreSha;

        const int64_t rootSize = detail::readNonNegativeInt64Property(root, "size_bytes");
        const int64_t coreSize = detail::readNonNegativeInt64Property(coreObj, "size_bytes");
        manifest.sizeBytes = (rootSize > 0) ? rootSize : coreSize;

        manifest.releaseNotes = detail::readTrimmedProperty(root, "release_notes");
        if (manifest.releaseNotes.isEmpty())
            manifest.releaseNotes = detail::readTrimmedProperty(coreObj, "release_notes");

        manifest.releasedAt = detail::readTrimmedProperty(root, "released_at");
        if (manifest.releasedAt.isEmpty())
            manifest.releasedAt = detail::readTrimmedProperty(coreObj, "released_at");

        manifest.minOs = detail::readTrimmedProperty(root, "min_os");
        if (manifest.minOs.isEmpty())
            manifest.minOs = detail::readTrimmedProperty(coreObj, "min_os");

        manifest.valid = parseSemVer(manifest.latestVersion).valid
                      && isSafeHttpsOrLoopbackUrl(manifest.downloadUrl);
        return manifest;
    }

    UpdateCheckResult checkForUpdates(const juce::String& currentVersion = kCurrentAppVersion) const
    {
        UpdateCheckResult result;
        const juce::String trimmedCurrent = currentVersion.trim();
        result.currentVersion = trimmedCurrent.isNotEmpty()
            ? trimmedCurrent
            : juce::String(kCurrentAppVersion);

        if (!isSafeHttpsOrLoopbackUrl(manifestUrl))
        {
            result.errorMessage = "Update manifest URL must use https:// (or 127.0.0.1 for local tests).";
            return result;
        }

        const HttpGetResponse resp = httpGetFn
            ? httpGetFn(manifestUrl)
            : defaultHttpGet(manifestUrl);

        if (resp.statusCode < 200 || resp.statusCode >= 300)
        {
            result.errorMessage = resp.error.isNotEmpty()
                ? resp.error
                : juce::String("Update manifest request failed (HTTP " + juce::String(resp.statusCode) + ").");
            return result;
        }

        const UpdateManifest parsedManifest = parseManifestJson(resp.body);
        if (!parsedManifest.valid)
        {
            result.errorMessage = "Invalid update manifest received from server.";
            return result;
        }

        result.manifest = parsedManifest;
        result.ok = true;

        const SemVer curVer = parseSemVer(result.currentVersion);
        const SemVer latVer = parseSemVer(parsedManifest.latestVersion);
        result.updateAvailable = curVer.valid
                              && latVer.valid
                              && (compareSemVer(result.currentVersion, parsedManifest.latestVersion) < 0)
                              && isValidSha256Hex(parsedManifest.sha256);
        return result;
    }

    UpdateDownloadResult downloadAndVerifyInstaller(const UpdateManifest& manifest,
                                                    const juce::File& targetDir = {}) const
    {
        UpdateDownloadResult result;

        const juce::String downloadUrl = manifest.downloadUrl.trim();
        if (!isSafeHttpsOrLoopbackUrl(downloadUrl))
        {
            result.errorMessage = "Installer download URL must use https:// (or 127.0.0.1 for local tests).";
            return result;
        }

        const juce::String expectedSha = manifest.sha256.trim().toLowerCase();
        if (!isValidSha256Hex(expectedSha))
        {
            result.errorMessage = "Update manifest has missing, invalid, or pending SHA-256 checksum.";
            return result;
        }

        const juce::File dir = (targetDir != juce::File())
            ? targetDir
            : juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("ApolloUpdates");

        if (!dir.exists() && !dir.createDirectory().wasOk())
        {
            result.errorMessage = "Unable to create update download directory: " + dir.getFullPathName();
            return result;
        }

        const juce::String safeVer = detail::sanitizeVersionForFilename(manifest.latestVersion);
        const juce::File destFile = dir.getChildFile("ApolloSetup-v" + safeVer + ".exe");
        if (destFile.existsAsFile())
            destFile.deleteFile();

        juce::String downloadErr;
        const bool downloaded = httpDownloadFn
            ? httpDownloadFn(downloadUrl, destFile, downloadErr)
            : defaultHttpDownload(downloadUrl, destFile, downloadErr);

        if (!downloaded || !destFile.existsAsFile())
        {
            if (destFile.existsAsFile())
                destFile.deleteFile();
            result.errorMessage = downloadErr.isNotEmpty()
                ? downloadErr
                : juce::String("Failed to download Apollo update installer.");
            return result;
        }

        const int64_t actualSize = static_cast<int64_t>(destFile.getSize());
        if (manifest.sizeBytes > 0 && actualSize != manifest.sizeBytes)
        {
            destFile.deleteFile();
            result.errorMessage = "Installer size mismatch (expected "
                + juce::String(manifest.sizeBytes) + " bytes, got "
                + juce::String(actualSize) + " bytes). Deleted corrupted file.";
            return result;
        }

        const juce::String computed = computeFileSha256Hex(destFile).toLowerCase();
        result.computedSha256 = computed;
        if (!isValidSha256Hex(computed) || computed != expectedSha)
        {
            destFile.deleteFile();
            result.errorMessage = "Installer SHA-256 checksum mismatch (expected "
                + expectedSha + ", computed " + computed + "). Deleted corrupted file.";
            return result;
        }

        result.ok = true;
        result.installerFile = destFile;
        return result;
    }

    static juce::String buildUpgradeLaunchArgs()
    {
        return "/SP- /CLOSEAPPLICATIONS /RESTARTAPPLICATIONS";
    }

private:
    static HttpGetResponse defaultHttpGet(const juce::String& urlStr)
    {
        HttpGetResponse resp;
        if (!isSafeHttpsOrLoopbackUrl(urlStr))
        {
            resp.statusCode = 0;
            resp.error = "Update manifest URL must use https:// (or 127.0.0.1 for local tests).";
            return resp;
        }

        int statusCode = 0;
        const juce::URL url(urlStr);
        auto options = juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress)
                           .withExtraHeaders("Accept: application/json\r\nUser-Agent: ApolloDesktop/"
                                             + juce::String(kCurrentAppVersion) + "\r\n")
                           .withConnectionTimeoutMs(8000)
                           .withNumRedirectsToFollow(5)
                           .withStatusCode(&statusCode);

        if (auto stream = url.createInputStream(options))
        {
            resp.statusCode = statusCode;
            resp.body = stream->readEntireStreamAsString();
            if (statusCode < 200 || statusCode >= 300)
                resp.error = "Update manifest server returned HTTP " + juce::String(statusCode) + ".";
        }
        else
        {
            resp.statusCode = statusCode;
            resp.error = "Unable to connect to Apollo Update Server.";
        }
        return resp;
    }

    static bool defaultHttpDownload(const juce::String& urlStr,
                                    const juce::File& destFile,
                                    juce::String& outError)
    {
        if (!isSafeHttpsOrLoopbackUrl(urlStr))
        {
            outError = "Installer download URL must use https:// (or 127.0.0.1 for local tests).";
            return false;
        }

        const juce::File parentDir = destFile.getParentDirectory();
        if (parentDir != juce::File() && !parentDir.exists())
        {
            if (!parentDir.createDirectory().wasOk())
            {
                outError = "Unable to create parent directory for installer download.";
                return false;
            }
        }

        int statusCode = 0;
        const juce::URL url(urlStr);
        auto options = juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inAddress)
                           .withExtraHeaders("User-Agent: ApolloDesktop/"
                                             + juce::String(kCurrentAppVersion) + "\r\n")
                           .withConnectionTimeoutMs(15000)
                           .withNumRedirectsToFollow(5)
                           .withStatusCode(&statusCode);

        auto inStream = url.createInputStream(options);
        if (inStream == nullptr)
        {
            outError = "Unable to connect to Apollo installer download endpoint.";
            return false;
        }

        if (statusCode < 200 || statusCode >= 300)
        {
            outError = "Installer download failed (HTTP " + juce::String(statusCode) + ").";
            return false;
        }

        if (destFile.existsAsFile())
            destFile.deleteFile();

        juce::FileOutputStream outStream(destFile);
        if (!outStream.openedOk())
        {
            outError = "Unable to open destination file for installer download.";
            return false;
        }

        std::vector<uint8_t> chunk(65536u);
        while (!inStream->isExhausted())
        {
            const int bytesRead = inStream->read(chunk.data(), static_cast<int>(chunk.size()));
            if (bytesRead <= 0)
                break;
            if (!outStream.write(chunk.data(), static_cast<size_t>(bytesRead)))
            {
                outError = "Failed while writing downloaded installer bytes to disk.";
                return false;
            }
        }

        outStream.flush();
        return true;
    }

    juce::String manifestUrl;
    HttpGetFn httpGetFn;
    HttpDownloadFn httpDownloadFn;
};

} // namespace ApolloUpdates
