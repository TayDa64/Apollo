/*
  ==============================================================================

    LicenseManager.h

    Header-only C++17 manager for Apollo Desktop license key activation,
    30-day offline signed entitlement caching (~/.apollo/license_token.json),
    device seat management, and deterministic non-PII machine fingerprinting.

    Pure ASCII, zero external dependencies beyond juce_core + C++17 STL
    (no juce_cryptography link requirement across headless test targets).

  ==============================================================================
*/

#pragma once

#include <juce_core/juce_core.h>
#include "SponsorFeedTypes.h"
#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace ApolloMonetization
{

inline constexpr const char* kDefaultLicenseApiBaseUrl = "https://api.likulabs.com";
inline constexpr const char* kLegacyLicenseApiBaseUrl = "https://apollo-license-api.liku408.workers.dev";
inline constexpr const char* kLicenseApiEnvVar = "APOLLO_LICENSE_API_URL";
inline constexpr const char* kDefaultLicenseAppVersion = "1.0.1";

//==============================================================================
// Pure C++17 FIPS 180-4 SHA-256 (zero external module dependencies)
namespace detail
{

inline uint32_t sha256Rotr(uint32_t x, uint32_t n) noexcept
{
    return (x >> n) | (x << (32u - n));
}

inline juce::String sha256Hex(const std::string& input)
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

    std::array<uint32_t, 8> h = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };

    std::vector<uint8_t> buf;
    buf.reserve(input.size() + 72u);
    for (char ch : input)
        buf.push_back(static_cast<uint8_t>(static_cast<unsigned char>(ch)));

    const uint64_t bitLen = static_cast<uint64_t>(input.size()) * 8ULL;
    buf.push_back(0x80u);
    while ((buf.size() % 64u) != 56u)
        buf.push_back(0x00u);

    for (int shift = 56; shift >= 0; shift -= 8)
        buf.push_back(static_cast<uint8_t>((bitLen >> static_cast<unsigned int>(shift)) & 0xFFULL));

    std::array<uint32_t, 64> w {};
    for (size_t chunk = 0; chunk < buf.size(); chunk += 64u)
    {
        for (size_t i = 0; i < 16u; ++i)
        {
            const size_t idx = chunk + i * 4u;
            w[i] = (static_cast<uint32_t>(buf[idx]) << 24u)
                 | (static_cast<uint32_t>(buf[idx + 1u]) << 16u)
                 | (static_cast<uint32_t>(buf[idx + 2u]) << 8u)
                 | static_cast<uint32_t>(buf[idx + 3u]);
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

        uint32_t a = h[0];
        uint32_t b = h[1];
        uint32_t c = h[2];
        uint32_t d = h[3];
        uint32_t e = h[4];
        uint32_t f = h[5];
        uint32_t g = h[6];
        uint32_t hv = h[7];

        for (size_t i = 0; i < 64u; ++i)
        {
            const uint32_t S1 = sha256Rotr(e, 6u) ^ sha256Rotr(e, 11u) ^ sha256Rotr(e, 25u);
            const uint32_t ch = (e & f) ^ ((~e) & g);
            const uint32_t temp1 = hv + S1 + ch + kRoundConstants[i] + w[i];
            const uint32_t S0 = sha256Rotr(a, 2u) ^ sha256Rotr(a, 13u) ^ sha256Rotr(a, 22u);
            const uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const uint32_t temp2 = S0 + maj;

            hv = g;
            g = f;
            f = e;
            e = d + temp1;
            d = c;
            c = b;
            b = a;
            a = temp1 + temp2;
        }

        h[0] += a;
        h[1] += b;
        h[2] += c;
        h[3] += d;
        h[4] += e;
        h[5] += f;
        h[6] += g;
        h[7] += hv;
    }

    static constexpr char kHexDigits[] = "0123456789abcdef";
    char hexOut[65];
    for (size_t i = 0; i < 8u; ++i)
    {
        for (size_t nib = 0; nib < 8u; ++nib)
        {
            const uint32_t shift = static_cast<uint32_t>((7u - nib) * 4u);
            hexOut[i * 8u + nib] = kHexDigits[(h[i] >> shift) & 0x0Fu];
        }
    }
    hexOut[64] = '\0';
    return juce::String(hexOut);
}

inline juce::String stripTrailingSlashes(juce::String url)
{
    url = url.trim();
    while (url.endsWithChar('/'))
        url = url.dropLastCharacters(1);
    return url;
}

} // namespace detail

//==============================================================================
// Strict HTTPS guard allowing http://127.0.0.1[:port] exclusively for local tests
inline bool isSafeLicenseApiUrl(const juce::String& url)
{
    if (isSafeHttpsUrl(url))
        return true;

    if (url.isEmpty())
        return false;

    const int len = url.length();
    for (int i = 0; i < len; ++i)
    {
        const auto ch = url[i];
        if (ch <= 0x20 || ch >= 0x7F)
            return false;
    }

    if (!url.startsWithIgnoreCase("http://"))
        return false;

    const juce::String rest = url.substring(7);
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
        if (portStr.isEmpty() || portStr.length() > 5)
            return false;
        for (int i = 0; i < portStr.length(); ++i)
        {
            if (portStr[i] < '0' || portStr[i] > '9')
                return false;
        }
        const int portVal = portStr.getIntValue();
        if (portVal <= 0 || portVal > 65535)
            return false;
    }

    return host == "127.0.0.1";
}

//==============================================================================
// Deterministic Non-PII Machine ID Hash (SHA-256 hex digest)
inline juce::String computeStableMachineIdHash()
{
    const juce::String uniqueId = juce::SystemStats::getUniqueDeviceID().trim();
    const juce::String computerName = juce::SystemStats::getComputerName().trim();
    const juce::String osName = juce::SystemStats::getOperatingSystemName().trim();
    const juce::String cpuModel = juce::SystemStats::getCpuModel().trim();

    juce::String canonical("apollo-machine-v1|");
    canonical << uniqueId << "|" << computerName << "|" << osName << "|" << cpuModel;
    return detail::sha256Hex(canonical.toStdString());
}

//==============================================================================
// HTTP Transport & Activation Result Models
struct HttpResponse
{
    bool networkOk = false;
    int statusCode = 0;
    juce::String body;
    juce::String errorMessage;
};

struct ActivationResult
{
    bool ok = false;
    LicenseState state;
    juce::String errorMessage;
};

using HttpPostFn = std::function<HttpResponse(const juce::String& url, const juce::String& jsonBody)>;

//==============================================================================
// LicenseManager
class LicenseManager
{
public:
    using HttpResponse = ApolloMonetization::HttpResponse;
    using ActivationResult = ApolloMonetization::ActivationResult;
    using HttpPostFn = ApolloMonetization::HttpPostFn;

    static juce::File getDefaultStorageFile()
    {
        return juce::File::getSpecialLocation(juce::File::userHomeDirectory)
            .getChildFile(".apollo")
            .getChildFile("license_token.json");
    }

    static juce::String computeStableMachineIdHash()
    {
        return ApolloMonetization::computeStableMachineIdHash();
    }

    static HttpResponse defaultHttpPost(const juce::String& urlStr, const juce::String& jsonBody)
    {
        HttpResponse resp;
        if (!isSafeLicenseApiUrl(urlStr))
        {
            resp.networkOk = false;
            resp.statusCode = 0;
            resp.errorMessage = "License API URL must use https:// (or 127.0.0.1 for local tests).";
            return resp;
        }

        juce::URL url(urlStr);
        url = url.withPOSTData(jsonBody);

        int statusCode = 0;
        auto options = juce::URL::InputStreamOptions(juce::URL::ParameterHandling::inPostData)
                           .withExtraHeaders("Content-Type: application/json\r\nAccept: application/json\r\n")
                           .withConnectionTimeoutMs(8000)
                           .withStatusCode(&statusCode);

        if (auto stream = url.createInputStream(options))
        {
            resp.networkOk = true;
            resp.statusCode = statusCode;
            resp.body = stream->readEntireStreamAsString();
        }
        else
        {
            resp.networkOk = false;
            resp.statusCode = statusCode;
            resp.errorMessage = "Unable to connect to Apollo License Server.";
        }
        return resp;
    }

    explicit LicenseManager(juce::File customStorageFile = {},
                            HttpPostFn customPostFn = {},
                            juce::String customApiBaseUrl = {})
        : storageFile(customStorageFile != juce::File() ? customStorageFile : getDefaultStorageFile()),
          httpPostFn(std::move(customPostFn)),
          apiBaseUrl(kDefaultLicenseApiBaseUrl)
    {
        const juce::String envUrl = detail::stripTrailingSlashes(
            juce::SystemStats::getEnvironmentVariable(kLicenseApiEnvVar, {}));
        if (envUrl.isNotEmpty() && isSafeLicenseApiUrl(envUrl))
            apiBaseUrl = envUrl;

        const juce::String argUrl = detail::stripTrailingSlashes(customApiBaseUrl);
        if (argUrl.isNotEmpty() && isSafeLicenseApiUrl(argUrl))
            apiBaseUrl = argUrl;
    }

    juce::String getApiBaseUrl() const { return apiBaseUrl; }

    bool setApiBaseUrl(const juce::String& url)
    {
        const juce::String cleaned = detail::stripTrailingSlashes(url);
        if (cleaned.isEmpty() || !isSafeLicenseApiUrl(cleaned))
            return false;
        apiBaseUrl = cleaned;
        return true;
    }

    juce::File getStorageFile() const { return storageFile; }

    void setStorageFile(const juce::File& file)
    {
        storageFile = (file != juce::File()) ? file : getDefaultStorageFile();
    }

    void setHttpPostTransport(HttpPostFn fn)
    {
        httpPostFn = std::move(fn);
    }

    juce::String getAppVersion() const { return appVersion; }

    void setAppVersion(const juce::String& version)
    {
        const auto trimmed = version.trim();
        if (trimmed.isNotEmpty())
            appVersion = trimmed;
    }

    juce::String getMachineIdHash() const
    {
        if (machineIdOverride.isNotEmpty())
            return machineIdOverride;
        return computeStableMachineIdHash();
    }

    void setMachineIdOverrideForTesting(const juce::String& overrideHash)
    {
        machineIdOverride = overrideHash.trim();
    }

    //==========================================================================
    // Cache Persistence & Offline Grace Evaluation
    LicenseState loadCachedLicense(int64_t nowEpochSec = 0) const
    {
        LicenseState raw;
        if (!loadRawCachedLicense(raw))
            return makeFreeState("inactive");

        const auto statusNorm = sanitizeLicenseStatus(raw.status);
        if (statusNorm == "revoked")
        {
            LicenseState revoked = makeFreeState("revoked");
            revoked.licenseKey = raw.licenseKey;
            revoked.lastVerifiedEpochSec = raw.lastVerifiedEpochSec;
            return revoked;
        }

        if (raw.planTier == PlanTier::Free)
            return makeFreeState("inactive");

        const int64_t now = resolveNowEpochSec(nowEpochSec);
        if (!isOfflineGraceValid(raw, now))
        {
            LicenseState expired = makeFreeState("expired");
            expired.licenseKey = raw.licenseKey;
            expired.issuedAtEpochSec = raw.issuedAtEpochSec;
            expired.offlineGraceUntilEpochSec = raw.offlineGraceUntilEpochSec;
            expired.lastVerifiedEpochSec = raw.lastVerifiedEpochSec;
            return expired;
        }

        if (statusNorm != "active" && statusNorm != "offline_grace")
            raw.status = "offline_grace";
        else
            raw.status = statusNorm;
        return raw;
    }

    bool saveCachedLicense(const LicenseState& state) const
    {
        if (storageFile == juce::File())
            return false;

        const juce::File parentDir = storageFile.getParentDirectory();
        if (parentDir != juce::File() && !parentDir.exists())
        {
            if (!parentDir.createDirectory().wasOk())
                return false;
        }

        const juce::String jsonText = juce::JSON::toString(licenseStateToVar(state), true);
        return storageFile.replaceWithText(jsonText);
    }

    bool clearCachedLicense() const
    {
        if (storageFile == juce::File() || !storageFile.existsAsFile())
            return true;
        return storageFile.deleteFile();
    }

    //==========================================================================
    // Network Lifecycle: Activate, Verify (30d grace refresh), Deactivate
    ActivationResult activateLicenseKey(const juce::String& key, int64_t nowEpochSec = 0)
    {
        const int64_t now = resolveNowEpochSec(nowEpochSec);
        const juce::String normKey = normalizeLicenseKey(key);
        if (!isValidLicenseKeyFormat(normKey))
        {
            return ActivationResult {
                false,
                loadCachedLicense(now),
                "Invalid license key format. Expected APOLLO-PRO-XXXX-XXXX-XXXX."
            };
        }

        const juce::String url = apiBaseUrl + "/v1/license/activate";
        if (!isSafeLicenseApiUrl(url))
        {
            return ActivationResult {
                false,
                loadCachedLicense(now),
                "License API URL must use https:// (or 127.0.0.1 for local tests)."
            };
        }

        const juce::String machineId = getMachineIdHash();
        const juce::String requestBody = buildLicenseRequestJson(normKey, machineId);
        const HttpResponse resp = performPost(url, requestBody);

        if (!resp.networkOk)
        {
            return ActivationResult {
                false,
                loadCachedLicense(now),
                resp.errorMessage.isNotEmpty()
                    ? resp.errorMessage
                    : juce::String("Unable to reach Apollo License Server.")
            };
        }

        const juce::var parsed = juce::JSON::parse(resp.body);
        auto* rootObj = parsed.getDynamicObject();

        if (resp.statusCode == 409)
        {
            const juce::String defaultMsg = buildDeviceLimitErrorMessage(rootObj);
            return ActivationResult {
                false,
                loadCachedLicense(now),
                extractErrorMessage(parsed, defaultMsg)
            };
        }

        if (resp.statusCode == 403)
        {
            return ActivationResult {
                false,
                loadCachedLicense(now),
                extractErrorMessage(parsed, "License key has been revoked or is inactive.")
            };
        }

        if (resp.statusCode < 200 || resp.statusCode >= 300)
        {
            return ActivationResult {
                false,
                loadCachedLicense(now),
                extractErrorMessage(parsed, "License activation failed (HTTP " + juce::String(resp.statusCode) + ").")
            };
        }

        if (rootObj == nullptr)
        {
            return ActivationResult {
                false,
                loadCachedLicense(now),
                "Invalid JSON response from Apollo License Server."
            };
        }

        if (rootObj->hasProperty("ok") && !static_cast<bool>(rootObj->getProperty("ok")))
        {
            return ActivationResult {
                false,
                loadCachedLicense(now),
                extractErrorMessage(parsed, "License activation was declined by server.")
            };
        }

        LicenseState state = licenseStateFromVar(parsed);
        if (state.licenseKey.isEmpty())
            state.licenseKey = normKey;
        if (state.machineIdHash.isEmpty())
            state.machineIdHash = machineId;
        if (state.issuedAtEpochSec <= 0)
            state.issuedAtEpochSec = now;
        if (state.lastVerifiedEpochSec <= 0)
            state.lastVerifiedEpochSec = now;
        if (state.offlineGraceUntilEpochSec <= 0)
            state.offlineGraceUntilEpochSec = now + kDefaultOfflineGraceSeconds;

        if (sanitizeLicenseStatus(state.status) == "revoked")
        {
            LicenseState revoked = makeFreeState("revoked");
            revoked.licenseKey = normKey;
            revoked.lastVerifiedEpochSec = now;
            return ActivationResult {
                false,
                revoked,
                extractErrorMessage(parsed, "License key has been revoked.")
            };
        }

        if (state.planTier == PlanTier::Free)
        {
            return ActivationResult {
                false,
                loadCachedLicense(now),
                extractErrorMessage(parsed, "License key does not grant a paid Apollo tier.")
            };
        }

        state.status = "active";
        if (state.activeDevices <= 0)
            state.activeDevices = 1;
        if (state.maxDevices <= 0)
            state.maxDevices = kDefaultMaxLicenseDevices;

        saveCachedLicense(state);
        return ActivationResult { true, state, {} };
    }

    ActivationResult verifyCachedLicense(int64_t nowEpochSec = 0)
    {
        const int64_t now = resolveNowEpochSec(nowEpochSec);
        LicenseState rawCached;
        if (!loadRawCachedLicense(rawCached) || rawCached.licenseKey.isEmpty())
        {
            return ActivationResult {
                false,
                makeFreeState("inactive"),
                "No cached license key found."
            };
        }

        if (sanitizeLicenseStatus(rawCached.status) == "revoked")
        {
            LicenseState revoked = makeFreeState("revoked");
            revoked.licenseKey = rawCached.licenseKey;
            revoked.lastVerifiedEpochSec = rawCached.lastVerifiedEpochSec;
            return ActivationResult {
                false,
                revoked,
                "Cached license has been revoked."
            };
        }

        const juce::String url = apiBaseUrl + "/v1/license/verify";
        if (!isSafeLicenseApiUrl(url))
        {
            return handleOfflineVerifyFallback(rawCached, now,
                                               "License API URL must use https:// (or 127.0.0.1 for local tests).");
        }

        const juce::String machineId = rawCached.machineIdHash.isNotEmpty()
            ? rawCached.machineIdHash
            : getMachineIdHash();
        const juce::String requestBody = buildLicenseRequestJson(rawCached.licenseKey, machineId);
        const HttpResponse resp = performPost(url, requestBody);

        if (!resp.networkOk || resp.statusCode == 0 || resp.statusCode >= 500)
        {
            const juce::String netErr = resp.errorMessage.isNotEmpty()
                ? resp.errorMessage
                : juce::String("Apollo License Server unreachable.");
            return handleOfflineVerifyFallback(rawCached, now, netErr);
        }

        const juce::var parsed = juce::JSON::parse(resp.body);
        auto* rootObj = parsed.getDynamicObject();

        const bool responseMarksRevoked = (resp.statusCode == 403)
            || isRevokedResponsePayload(rootObj);

        if (responseMarksRevoked)
        {
            LicenseState revoked = makeFreeState("revoked");
            revoked.licenseKey = rawCached.licenseKey;
            revoked.machineIdHash = machineId;
            revoked.lastVerifiedEpochSec = now;
            saveCachedLicense(revoked);
            return ActivationResult {
                false,
                revoked,
                extractErrorMessage(parsed, "License has been revoked.")
            };
        }

        if (resp.statusCode < 200 || resp.statusCode >= 300 || rootObj == nullptr)
        {
            return handleOfflineVerifyFallback(
                rawCached,
                now,
                extractErrorMessage(parsed, "License verification failed (HTTP " + juce::String(resp.statusCode) + ")."));
        }

        if (rootObj->hasProperty("ok") && !static_cast<bool>(rootObj->getProperty("ok")))
        {
            return ActivationResult {
                false,
                loadCachedLicense(now),
                extractErrorMessage(parsed, "License verification was declined.")
            };
        }

        LicenseState refreshed = licenseStateFromVar(parsed);
        const bool hasExplicitTier = objectOrNestedHasProperty(rootObj, "plan_tier");
        const bool hasExplicitBilling = objectOrNestedHasProperty(rootObj, "billing_type");
        const bool hasExplicitActiveDevices = objectOrNestedHasProperty(rootObj, "active_devices");
        const bool hasExplicitMaxDevices = objectOrNestedHasProperty(rootObj, "max_devices");
        const bool hasExplicitExcludes = objectOrNestedHasProperty(rootObj, "excludes_api_credits");
        const bool hasExplicitSignature = objectOrNestedHasProperty(rootObj, "signature")
                                       || objectOrNestedHasProperty(rootObj, "raw_token_signature");

        if (refreshed.licenseKey.isEmpty())
            refreshed.licenseKey = rawCached.licenseKey;
        if (!hasExplicitTier)
            refreshed.planTier = rawCached.planTier;
        if (!hasExplicitBilling)
            refreshed.billingType = rawCached.billingType;
        if (!hasExplicitActiveDevices)
            refreshed.activeDevices = rawCached.activeDevices;
        if (!hasExplicitMaxDevices)
            refreshed.maxDevices = rawCached.maxDevices;
        if (!hasExplicitExcludes)
            refreshed.excludesApiCredits = rawCached.excludesApiCredits;
        if (!hasExplicitSignature)
            refreshed.rawTokenSignature = rawCached.rawTokenSignature;
        if (refreshed.machineIdHash.isEmpty())
            refreshed.machineIdHash = machineId;
        if (refreshed.issuedAtEpochSec <= 0)
            refreshed.issuedAtEpochSec = (rawCached.issuedAtEpochSec > 0) ? rawCached.issuedAtEpochSec : now;

        refreshed.lastVerifiedEpochSec = now;
        if (refreshed.offlineGraceUntilEpochSec <= now)
            refreshed.offlineGraceUntilEpochSec = now + kDefaultOfflineGraceSeconds;

        if (refreshed.planTier == PlanTier::Free)
        {
            refreshed.status = "inactive";
            saveCachedLicense(refreshed);
            return ActivationResult {
                false,
                refreshed,
                extractErrorMessage(parsed, "License is no longer active.")
            };
        }

        refreshed.status = "active";
        saveCachedLicense(refreshed);
        return ActivationResult { true, refreshed, {} };
    }

    ActivationResult deactivateCurrentDevice()
    {
        LicenseState rawCached;
        const bool hadCached = loadRawCachedLicense(rawCached) && rawCached.licenseKey.isNotEmpty();
        const LicenseState freeState = makeFreeState("inactive");

        if (!hadCached)
        {
            clearCachedLicense();
            return ActivationResult { true, freeState, {} };
        }

        const juce::String url = apiBaseUrl + "/v1/license/deactivate";
        if (!isSafeLicenseApiUrl(url))
        {
            clearCachedLicense();
            return ActivationResult {
                false,
                freeState,
                "License API URL must use https:// (or 127.0.0.1 for local tests)."
            };
        }

        const juce::String machineId = rawCached.machineIdHash.isNotEmpty()
            ? rawCached.machineIdHash
            : getMachineIdHash();
        const juce::String requestBody = buildLicenseRequestJson(rawCached.licenseKey, machineId);
        const HttpResponse resp = performPost(url, requestBody);

        // Always clear local cache so this PC cleanly returns to Apollo Free
        clearCachedLicense();

        if (!resp.networkOk)
        {
            return ActivationResult {
                false,
                freeState,
                resp.errorMessage.isNotEmpty()
                    ? resp.errorMessage
                    : juce::String("Local license cleared, but server could not be reached to release seat.")
            };
        }

        if (resp.statusCode < 200 || resp.statusCode >= 300)
        {
            const juce::var parsed = juce::JSON::parse(resp.body);
            return ActivationResult {
                false,
                freeState,
                extractErrorMessage(parsed, "Local license cleared, but deactivate returned HTTP " + juce::String(resp.statusCode) + ".")
            };
        }

        return ActivationResult { true, freeState, {} };
    }

private:
    static int64_t resolveNowEpochSec(int64_t nowEpochSec) noexcept
    {
        if (nowEpochSec > 0)
            return nowEpochSec;
        return static_cast<int64_t>(juce::Time::currentTimeMillis() / 1000);
    }

    static LicenseState makeFreeState(const juce::String& statusValue)
    {
        LicenseState s;
        s.planTier = PlanTier::Free;
        s.billingType = "free";
        s.activeDevices = 0;
        s.maxDevices = kDefaultMaxLicenseDevices;
        s.excludesApiCredits = true;
        s.status = sanitizeLicenseStatus(statusValue);
        return s;
    }

    bool loadRawCachedLicense(LicenseState& outState) const
    {
        if (storageFile == juce::File() || !storageFile.existsAsFile())
            return false;

        const juce::String rawText = storageFile.loadFileAsString();
        if (rawText.trim().isEmpty())
            return false;

        const juce::var parsed = juce::JSON::parse(rawText);
        if (!parsed.isObject())
            return false;

        outState = licenseStateFromVar(parsed);
        return true;
    }

    juce::String buildLicenseRequestJson(const juce::String& licenseKey, const juce::String& machineId) const
    {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("license_key", normalizeLicenseKey(licenseKey));
        obj->setProperty("machine_id", machineId);
        obj->setProperty("app_version", appVersion);
        return juce::JSON::toString(juce::var(obj.get()), true);
    }

    HttpResponse performPost(const juce::String& url, const juce::String& jsonBody) const
    {
        if (!isSafeLicenseApiUrl(url))
        {
            HttpResponse rejected;
            rejected.networkOk = false;
            rejected.statusCode = 0;
            rejected.errorMessage = "License API URL must use https:// (or 127.0.0.1 for local tests).";
            return rejected;
        }

        if (httpPostFn)
            return httpPostFn(url, jsonBody);

        return defaultHttpPost(url, jsonBody);
    }

    static bool objectOrNestedHasProperty(juce::DynamicObject* root, const char* key)
    {
        if (root == nullptr)
            return false;
        if (root->hasProperty(key))
            return true;
        if (auto* tokenObj = root->getProperty("token").getDynamicObject())
            if (tokenObj->hasProperty(key))
                return true;
        if (auto* entObj = root->getProperty("entitlement").getDynamicObject())
            if (entObj->hasProperty(key))
                return true;
        if (auto* licObj = root->getProperty("license").getDynamicObject())
            if (licObj->hasProperty(key))
                return true;
        return false;
    }

    static bool isRevokedResponsePayload(juce::DynamicObject* root)
    {
        if (root == nullptr)
            return false;

        auto isRevokedWord = [](const juce::String& raw) -> bool {
            const auto norm = raw.trim().toLowerCase();
            return norm == "revoked"
                || norm == "license_revoked"
                || norm == "canceled"
                || norm == "cancelled";
        };

        if (root->hasProperty("status") && isRevokedWord(root->getProperty("status").toString()))
            return true;
        if (root->hasProperty("error") && isRevokedWord(root->getProperty("error").toString()))
            return true;
        if (root->hasProperty("code") && isRevokedWord(root->getProperty("code").toString()))
            return true;
        if (auto* tokenObj = root->getProperty("token").getDynamicObject())
        {
            if (tokenObj->hasProperty("status") && isRevokedWord(tokenObj->getProperty("status").toString()))
                return true;
        }
        return false;
    }

    static juce::String extractErrorMessage(const juce::var& parsed, const juce::String& fallback)
    {
        if (auto* obj = parsed.getDynamicObject())
        {
            const char* keys[3] = { "message", "error", "detail" };
            for (const char* k : keys)
            {
                if (obj->hasProperty(k))
                {
                    const auto text = obj->getProperty(k).toString().trim();
                    if (text.isNotEmpty())
                        return text;
                }
            }
        }
        return fallback;
    }

    static juce::String buildDeviceLimitErrorMessage(juce::DynamicObject* obj)
    {
        int active = 0;
        int maxDev = kDefaultMaxLicenseDevices;
        if (obj != nullptr)
        {
            if (obj->hasProperty("active_devices"))
                active = juce::jmax(0, static_cast<int>(obj->getProperty("active_devices")));
            if (obj->hasProperty("max_devices"))
            {
                const int m = static_cast<int>(obj->getProperty("max_devices"));
                if (m > 0)
                    maxDev = m;
            }
        }
        if (active > 0)
        {
            return "Device seat limit reached (" + juce::String(active) + "/" + juce::String(maxDev)
                + "). Deactivate another PC first.";
        }
        return "Device seat limit reached. Deactivate another PC first.";
    }

    ActivationResult handleOfflineVerifyFallback(const LicenseState& rawCached,
                                                 int64_t now,
                                                 const juce::String& reason) const
    {
        if (isOfflineGraceValid(rawCached, now))
        {
            LicenseState graceState = rawCached;
            graceState.status = "offline_grace";
            return ActivationResult { true, graceState, reason };
        }

        LicenseState expired = makeFreeState("expired");
        expired.licenseKey = rawCached.licenseKey;
        expired.issuedAtEpochSec = rawCached.issuedAtEpochSec;
        expired.offlineGraceUntilEpochSec = rawCached.offlineGraceUntilEpochSec;
        expired.lastVerifiedEpochSec = rawCached.lastVerifiedEpochSec;
        return ActivationResult {
            false,
            expired,
            "Offline grace period expired; internet connection required to verify license."
        };
    }

    juce::File storageFile;
    HttpPostFn httpPostFn;
    juce::String apiBaseUrl;
    juce::String appVersion { kDefaultLicenseAppVersion };
    juce::String machineIdOverride;
};

} // namespace ApolloMonetization
