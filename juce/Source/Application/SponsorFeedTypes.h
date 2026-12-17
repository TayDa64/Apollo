/*
  ==============================================================================

    SponsorFeedTypes.h

    Header-only C++17 data model and compliance/security helpers for
    Apollo's 3-tier commercial entitlement (`entitlement_v1`) and
    generation-wait sponsor feed (`sponsor_feed_v1`).

    Pure ASCII, zero external dependencies beyond juce_core.

  ==============================================================================
*/

#pragma once

#include <juce_core/juce_core.h>
#include <cstdint>
#include <vector>

namespace ApolloMonetization
{

//==============================================================================
// Commercial Plan Tiers (Local + ACP + BYOK always supported on all tiers)
enum class PlanTier
{
    Free = 0,
    Pro = 1,
    Studio = 2
};

inline juce::String planTierToString(PlanTier tier)
{
    switch (tier)
    {
        case PlanTier::Pro:    return "pro";
        case PlanTier::Studio: return "studio";
        case PlanTier::Free:
        default:               return "free";
    }
}

inline PlanTier planTierFromString(const juce::String& raw)
{
    const auto norm = raw.trim().toLowerCase();
    if (norm == "pro")
        return PlanTier::Pro;
    if (norm == "studio")
        return PlanTier::Studio;
    return PlanTier::Free;
}

inline juce::String planTierDisplayName(PlanTier tier)
{
    switch (tier)
    {
        case PlanTier::Pro:    return "Pro (Ad-Free)";
        case PlanTier::Studio: return "Studio (Ad-Free + Apollo API Credits)";
        case PlanTier::Free:
        default:               return "Free (Local/ACP/BYOK + Sponsors)";
    }
}

//==============================================================================
// entitlement_v1 State Model
struct EntitlementState
{
    PlanTier planTier = PlanTier::Free;
    bool sponsorsEnabled = true; // Forced false when planTier == Pro || Studio
    int64_t creditsBalanceMicroUsd = 0;
    int64_t monthlyGrantMicroUsd = 0;
    juce::StringArray enabledGatewayProviders { "openai", "anthropic", "xai", "google" };
    bool allowByokOverride = true;

    void normalize() noexcept
    {
        if (planTier == PlanTier::Pro || planTier == PlanTier::Studio)
            sponsorsEnabled = false;
        if (creditsBalanceMicroUsd < 0)
            creditsBalanceMicroUsd = 0;
        if (monthlyGrantMicroUsd < 0)
            monthlyGrantMicroUsd = 0;
    }

    bool shouldShowSponsors() const noexcept
    {
        return planTier == PlanTier::Free && sponsorsEnabled;
    }

    static EntitlementState forPlanTier(PlanTier tier,
                                        bool sponsorsEnabledOnFree = true,
                                        int64_t creditsBalanceMicro = 0,
                                        int64_t monthlyGrantMicro = 0)
    {
        EntitlementState state;
        state.planTier = tier;
        state.sponsorsEnabled = (tier == PlanTier::Free) ? sponsorsEnabledOnFree : false;
        state.creditsBalanceMicroUsd = creditsBalanceMicro;
        state.monthlyGrantMicroUsd = monthlyGrantMicro;
        state.normalize();
        return state;
    }
};

//==============================================================================
// Slice 23C: Desktop License Key & 30-Day Offline Signed Entitlement State

inline constexpr int64_t kSecondsPerDay = 86400LL;
inline constexpr int64_t kDefaultOfflineGraceSeconds = 30LL * kSecondsPerDay;
inline constexpr int kDefaultMaxLicenseDevices = 3;

inline juce::String normalizeLicenseKey(const juce::String& rawKey)
{
    return rawKey.trim().toUpperCase();
}

inline bool isValidLicenseKeyFormat(const juce::String& rawKey)
{
    const juce::String norm = normalizeLicenseKey(rawKey);
    // Exact format: APOLLO-(PRO|FND|STD)-[A-Z0-9]{4}-[A-Z0-9]{4}-[A-Z0-9]{4}
    if (norm.length() != 25)
        return false;

    if (!norm.startsWith("APOLLO-"))
        return false;

    const juce::String tierCode = norm.substring(7, 10);
    if (tierCode != "PRO" && tierCode != "FND" && tierCode != "STD")
        return false;

    if (norm[10] != '-' || norm[15] != '-' || norm[20] != '-')
        return false;

    const int groupStarts[3] = { 11, 16, 21 };
    for (int g = 0; g < 3; ++g)
    {
        const int startIdx = groupStarts[g];
        for (int i = 0; i < 4; ++i)
        {
            const auto ch = norm[startIdx + i];
            const bool isUpperAlpha = (ch >= 'A' && ch <= 'Z');
            const bool isDigit = (ch >= '0' && ch <= '9');
            if (!isUpperAlpha && !isDigit)
                return false;
        }
    }

    return true;
}

inline juce::String maskLicenseKey(const juce::String& rawKey)
{
    const juce::String norm = normalizeLicenseKey(rawKey);
    if (norm.isEmpty())
        return {};

    if (isValidLicenseKeyFormat(norm))
        return norm.substring(0, 11) + "****-****-" + norm.substring(21, 25);

    juce::StringArray parts;
    parts.addTokens(norm, "-", "");
    if (parts.size() >= 4)
    {
        juce::String masked = parts[0] + "-" + parts[1];
        for (int i = 2; i < parts.size() - 1; ++i)
            masked << "-****";
        masked << "-" << parts[parts.size() - 1];
        return masked;
    }

    if (norm.length() > 4)
        return "****" + norm.substring(norm.length() - 4);

    return "****";
}

inline juce::String sanitizeBillingType(const juce::String& raw)
{
    const auto norm = raw.trim().toLowerCase();
    if (norm == "monthly")
        return "monthly";
    if (norm == "annual" || norm == "yearly")
        return "annual";
    if (norm == "lifetime_v1" || norm == "lifetime" || norm == "founder_lifetime")
        return "lifetime_v1";
    return "free";
}

inline juce::String billingTypeDisplayName(const juce::String& billingType)
{
    const auto norm = sanitizeBillingType(billingType);
    if (norm == "monthly")
        return "Monthly";
    if (norm == "annual")
        return "Annual";
    if (norm == "lifetime_v1")
        return "Founder Lifetime";
    return "Free";
}

inline juce::String sanitizeLicenseStatus(const juce::String& raw)
{
    const auto norm = raw.trim().toLowerCase();
    if (norm == "active")
        return "active";
    if (norm == "offline_grace")
        return "offline_grace";
    if (norm == "expired")
        return "expired";
    if (norm == "revoked" || norm == "canceled" || norm == "cancelled")
        return "revoked";
    return "inactive";
}

struct LicenseState
{
    juce::String licenseKey;
    PlanTier planTier = PlanTier::Free;
    juce::String billingType = "free"; // "free" | "monthly" | "annual" | "lifetime_v1"
    int activeDevices = 0;
    int maxDevices = kDefaultMaxLicenseDevices;
    int64_t issuedAtEpochSec = 0;
    int64_t offlineGraceUntilEpochSec = 0;
    int64_t lastVerifiedEpochSec = 0;
    bool excludesApiCredits = true;
    juce::String machineIdHash;
    juce::String rawTokenSignature;
    juce::String status = "inactive";  // "active" | "offline_grace" | "expired" | "revoked" | "inactive"

    juce::String maskLicenseKey() const
    {
        return ApolloMonetization::maskLicenseKey(licenseKey);
    }

    bool isEntitled() const
    {
        const auto s = sanitizeLicenseStatus(status);
        return planTier != PlanTier::Free && (s == "active" || s == "offline_grace");
    }
};

inline bool isOfflineGraceValid(const LicenseState& state, int64_t nowEpochSec)
{
    if (state.planTier == PlanTier::Free)
        return false;
    if (sanitizeLicenseStatus(state.status) == "revoked")
        return false;
    if (state.offlineGraceUntilEpochSec <= 0)
        return false;
    return state.offlineGraceUntilEpochSec > nowEpochSec;
}

inline int getOfflineGraceRemainingDays(const LicenseState& state, int64_t nowEpochSec)
{
    if (!isOfflineGraceValid(state, nowEpochSec))
        return 0;

    const int64_t remainingSec = state.offlineGraceUntilEpochSec - nowEpochSec;
    const int64_t days = (remainingSec + kSecondsPerDay - 1) / kSecondsPerDay;
    return static_cast<int>(juce::jlimit<int64_t>(0, 36500, days));
}

inline int64_t parseLicenseEpochSecFromVar(const juce::var& v)
{
    if (v.isVoid() || v.isUndefined())
        return 0;
    if (v.isInt64())
        return static_cast<int64_t>(static_cast<juce::int64>(v));
    if (v.isInt())
        return static_cast<int64_t>(static_cast<int>(v));
    if (v.isDouble())
        return static_cast<int64_t>(static_cast<double>(v));
    if (v.isString())
    {
        const auto s = v.toString().trim();
        if (s.isEmpty())
            return 0;
        if (s.containsChar('T') || s.containsChar('-'))
        {
            const auto parsedTime = juce::Time::fromISO8601(s);
            const auto ms = parsedTime.toMilliseconds();
            return ms > 0 ? static_cast<int64_t>(ms / 1000) : 0;
        }
        return static_cast<int64_t>(s.getLargeIntValue());
    }
    return 0;
}

inline juce::var licenseStateToVar(const LicenseState& state)
{
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("schema_version", 1);
    obj->setProperty("contract", "entitlement_v1");
    obj->setProperty("license_key", state.licenseKey);
    obj->setProperty("plan_tier", planTierToString(state.planTier));
    obj->setProperty("billing_type", sanitizeBillingType(state.billingType));
    obj->setProperty("active_devices", juce::jmax(0, state.activeDevices));
    obj->setProperty("max_devices", juce::jmax(1, state.maxDevices));
    obj->setProperty("issued_at", static_cast<juce::int64>(state.issuedAtEpochSec));
    obj->setProperty("offline_grace_until", static_cast<juce::int64>(state.offlineGraceUntilEpochSec));
    obj->setProperty("last_verified_at", static_cast<juce::int64>(state.lastVerifiedEpochSec));
    obj->setProperty("excludes_api_credits", state.excludesApiCredits);
    obj->setProperty("machine_id", state.machineIdHash);
    obj->setProperty("signature", state.rawTokenSignature);
    obj->setProperty("status", sanitizeLicenseStatus(state.status));
    return juce::var(obj.get());
}

inline LicenseState licenseStateFromVar(const juce::var& v)
{
    LicenseState state;
    auto* root = v.getDynamicObject();
    if (root == nullptr)
        return state;

    juce::DynamicObject* src = root;
    if (!root->hasProperty("plan_tier") && !root->hasProperty("license_key"))
    {
        if (auto* tokenObj = root->getProperty("token").getDynamicObject())
            src = tokenObj;
        else if (auto* entObj = root->getProperty("entitlement").getDynamicObject())
            src = entObj;
        else if (auto* licObj = root->getProperty("license").getDynamicObject())
            src = licObj;
    }

    auto getProp = [src, root](const char* primaryKey, const char* fallbackKey = nullptr) -> juce::var {
        if (src != nullptr && src->hasProperty(primaryKey))
            return src->getProperty(primaryKey);
        if (fallbackKey != nullptr && src != nullptr && src->hasProperty(fallbackKey))
            return src->getProperty(fallbackKey);
        if (root != src && root->hasProperty(primaryKey))
            return root->getProperty(primaryKey);
        if (fallbackKey != nullptr && root != src && root->hasProperty(fallbackKey))
            return root->getProperty(fallbackKey);
        return {};
    };

    auto hasProp = [src, root](const char* primaryKey, const char* fallbackKey = nullptr) -> bool {
        if (src != nullptr && src->hasProperty(primaryKey))
            return true;
        if (fallbackKey != nullptr && src != nullptr && src->hasProperty(fallbackKey))
            return true;
        if (root != src && root->hasProperty(primaryKey))
            return true;
        if (fallbackKey != nullptr && root != src && root->hasProperty(fallbackKey))
            return true;
        return false;
    };

    const juce::String rawKey = getProp("license_key").toString().trim();
    if (rawKey.isNotEmpty())
        state.licenseKey = normalizeLicenseKey(rawKey);

    if (hasProp("plan_tier"))
        state.planTier = planTierFromString(getProp("plan_tier").toString());

    if (hasProp("billing_type"))
        state.billingType = sanitizeBillingType(getProp("billing_type").toString());

    if (hasProp("active_devices"))
        state.activeDevices = juce::jmax(0, static_cast<int>(getProp("active_devices")));

    if (hasProp("max_devices"))
    {
        const int parsedMax = static_cast<int>(getProp("max_devices"));
        if (parsedMax > 0)
            state.maxDevices = parsedMax;
    }

    if (hasProp("issued_at", "issued_at_epoch_sec"))
        state.issuedAtEpochSec = parseLicenseEpochSecFromVar(getProp("issued_at", "issued_at_epoch_sec"));

    if (hasProp("offline_grace_until", "offline_grace_until_epoch_sec"))
        state.offlineGraceUntilEpochSec = parseLicenseEpochSecFromVar(
            getProp("offline_grace_until", "offline_grace_until_epoch_sec"));

    if (hasProp("last_verified_at", "last_verified_epoch_sec"))
        state.lastVerifiedEpochSec = parseLicenseEpochSecFromVar(
            getProp("last_verified_at", "last_verified_epoch_sec"));

    if (hasProp("excludes_api_credits"))
        state.excludesApiCredits = static_cast<bool>(getProp("excludes_api_credits"));

    if (hasProp("machine_id", "machine_id_hash"))
        state.machineIdHash = getProp("machine_id", "machine_id_hash").toString().trim();

    if (hasProp("signature", "raw_token_signature"))
        state.rawTokenSignature = getProp("signature", "raw_token_signature").toString().trim();

    if (hasProp("status"))
        state.status = sanitizeLicenseStatus(getProp("status").toString());
    else if (state.planTier != PlanTier::Free && state.offlineGraceUntilEpochSec > 0)
        state.status = "active";
    else
        state.status = "inactive";

    return state;
}

//==============================================================================
// sponsor_feed_v1 Slot Model
struct SponsorSlot
{
    juce::String id;
    juce::String network = "direct";          // "direct" | "carbon" | "ethicalads" | "house"
    juce::String creativeType = "native_card"; // "native_card" | "webview_html"
    juce::String sponsorName;
    juce::String headline;
    juce::String body;
    juce::String ctaLabel;
    juce::String clickUrl;
    juce::String imageUrl;
    juce::String htmlSnippet;                 // Optional, only for allowlisted webview_html
    juce::String impressionBeaconUrl;
    juce::String disclosureLabel = "Sponsored";
    int minViewMs = 1000;                     // IAB MRC floor: >= 1000 ms
    int rotationSeconds = 30;                 // Conventional refresh floor: >= 30 s
    int maxImpressionsPerDay = 6;
    int weight = 100;
};

//==============================================================================
// Compliance, Viewability, Rotation & URL Safety Helpers

inline constexpr int kMinRotationSecondsFloor = 30;
inline constexpr int kMaxRotationSecondsCap = 300;
inline constexpr int kMinViewabilityMsFloor = 1000;
inline constexpr int kMaxViewabilityMsCap = 10000;
inline constexpr int kDefaultMaxImpressionsPerDay = 6;
inline constexpr int kDefaultHouseMaxImpressionsPerDay = 24;

inline int clampRotationSeconds(int rawSec) noexcept
{
    if (rawSec < kMinRotationSecondsFloor)
        return kMinRotationSecondsFloor;
    if (rawSec > kMaxRotationSecondsCap)
        return kMaxRotationSecondsCap;
    return rawSec;
}

inline int clampMinViewMs(int rawMs) noexcept
{
    if (rawMs < kMinViewabilityMsFloor)
        return kMinViewabilityMsFloor;
    if (rawMs > kMaxViewabilityMsCap)
        return kMaxViewabilityMsCap;
    return rawMs;
}

inline juce::String ensureCompliantDisclosureLabel(const juce::String& raw)
{
    const auto trimmed = raw.trim();
    if (trimmed.isEmpty())
        return "Sponsored";

    const auto lower = trimmed.toLowerCase();
    if (lower == "sponsored")
        return "Sponsored";
    if (lower == "ad")
        return "Ad";
    if (lower == "paid advertisement")
        return "Paid Advertisement";
    if (lower == "sponsored - apollo may earn a commission")
        return "Sponsored - Apollo may earn a commission";
    if (lower == "apollo studio")
        return "Apollo Studio";

    // Ambiguous or non-FTC-compliant labels ("Partner", "Affiliate", "Promo", etc.)
    return "Sponsored";
}

inline bool isSafeHttpsUrl(const juce::String& url)
{
    if (url.isEmpty())
        return false;

    // Reject whitespace, control chars, and non-ASCII bytes anywhere in the URL
    const int len = url.length();
    for (int i = 0; i < len; ++i)
    {
        const auto ch = url[i];
        if (ch <= 0x20 || ch >= 0x7F)
            return false;
    }

    if (!url.startsWithIgnoreCase("https://"))
        return false;

    const juce::String rest = url.substring(8);
    if (rest.isEmpty())
        return false;

    // Extract authority up to first '/', '?', or '#'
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

    // Split optional :port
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

inline juce::String extractHttpsHostLower(const juce::String& url)
{
    if (!isSafeHttpsUrl(url))
        return {};
    const juce::String rest = url.substring(8);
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
    juce::String authority = rest.substring(0, authEnd);
    const int colonIdx = authority.indexOfChar(':');
    if (colonIdx >= 0)
        authority = authority.substring(0, colonIdx);
    return authority.toLowerCase();
}

inline bool isHostInAllowlist(const juce::String& hostLower, const juce::StringArray& allowlist)
{
    if (allowlist.isEmpty())
        return true;
    if (hostLower.isEmpty())
        return false;

    for (const auto& entryRaw : allowlist)
    {
        const auto allowed = entryRaw.trim().toLowerCase();
        if (allowed.isEmpty())
            continue;
        if (hostLower == allowed || hostLower.endsWith("." + allowed))
            return true;
    }
    return false;
}

inline juce::String sanitizeNetworkName(const juce::String& rawNetwork, const juce::String& rawTier)
{
    const auto net = rawNetwork.trim().toLowerCase();
    if (net == "direct" || net == "carbon" || net == "ethicalads" || net == "house")
        return net;

    const auto tier = rawTier.trim().toLowerCase();
    if (tier == "house")
        return "house";
    if (tier == "free_network")
        return "ethicalads";
    return "direct";
}

inline bool containsUnsafeHtmlMarkers(const juce::String& html)
{
    const auto lower = html.toLowerCase();
    return lower.contains("<script")
        || lower.contains("javascript:")
        || lower.contains("onerror=")
        || lower.contains("onload=")
        || lower.contains("<iframe")
        || lower.contains("<object")
        || lower.contains("<embed");
}

//==============================================================================
// sponsor_feed_v1 JSON Parser
inline std::vector<SponsorSlot> parseSponsorFeedJson(const juce::String& jsonText)
{
    std::vector<SponsorSlot> result;
    if (jsonText.trim().isEmpty())
        return result;

    const auto parsed = juce::JSON::parse(jsonText);
    auto* root = parsed.getDynamicObject();
    if (root == nullptr)
        return result;

    if (root->getProperty("schema_version").toString().trim() != "sponsor_feed_v1")
        return result;

    juce::StringArray allowedClickHosts;
    if (auto* hostArr = root->getProperty("allowed_click_hosts").getArray())
    {
        for (const auto& item : *hostArr)
        {
            const auto h = item.toString().trim().toLowerCase();
            if (h.isNotEmpty())
                allowedClickHosts.add(h);
        }
    }

    auto* slotsArr = root->getProperty("slots").getArray();
    if (slotsArr == nullptr)
        return result;

    const int maxSlots = 32;
    int parsedCount = 0;
    for (const auto& item : *slotsArr)
    {
        if (parsedCount >= maxSlots)
            break;

        auto* obj = item.getDynamicObject();
        if (obj == nullptr)
            continue;

        const juce::String id = obj->getProperty("id").toString().trim();
        const juce::String sponsorName = obj->getProperty("sponsor_name").toString().trim();
        const juce::String headline = obj->getProperty("headline").toString().trim();
        const juce::String clickUrl = obj->getProperty("click_url").toString().trim();

        if (id.isEmpty() || sponsorName.isEmpty() || headline.isEmpty())
            continue;

        if (!isSafeHttpsUrl(clickUrl))
            continue;

        if (!isHostInAllowlist(extractHttpsHostLower(clickUrl), allowedClickHosts))
            continue;

        SponsorSlot slot;
        slot.id = id;
        slot.network = sanitizeNetworkName(
            obj->getProperty("network").toString(),
            obj->getProperty("tier").toString());

        const auto rawCreative = obj->getProperty("creative_type").toString().trim().toLowerCase();
        slot.creativeType = (rawCreative == "webview_html") ? "webview_html" : "native_card";

        slot.sponsorName = sponsorName;
        slot.headline = headline;
        slot.body = obj->getProperty("body").toString().trim();
        slot.ctaLabel = obj->getProperty("cta_label").toString().trim();
        if (slot.ctaLabel.isEmpty())
            slot.ctaLabel = "Explore";

        slot.clickUrl = clickUrl;

        const juce::String rawImage = obj->getProperty("image_url").toString().trim();
        if (rawImage.isNotEmpty() && isSafeHttpsUrl(rawImage))
            slot.imageUrl = rawImage;

        const juce::String rawBeacon = obj->getProperty("impression_beacon_url").toString().trim();
        if (rawBeacon.isNotEmpty() && isSafeHttpsUrl(rawBeacon))
            slot.impressionBeaconUrl = rawBeacon;

        if (slot.creativeType == "webview_html")
        {
            const juce::String rawHtml = obj->getProperty("html_snippet").toString().trim();
            if (rawHtml.isNotEmpty() && !containsUnsafeHtmlMarkers(rawHtml))
            {
                slot.htmlSnippet = rawHtml;
            }
            else
            {
                slot.htmlSnippet = {};
                slot.creativeType = "native_card";
            }
        }

        slot.disclosureLabel = ensureCompliantDisclosureLabel(
            obj->getProperty("disclosure_label").toString());

        const int rawMinView = obj->hasProperty("min_view_ms")
            ? (int)obj->getProperty("min_view_ms")
            : kMinViewabilityMsFloor;
        slot.minViewMs = clampMinViewMs(rawMinView);

        const int rawRotation = obj->hasProperty("rotation_seconds")
            ? (int)obj->getProperty("rotation_seconds")
            : kMinRotationSecondsFloor;
        slot.rotationSeconds = clampRotationSeconds(rawRotation);

        const int defaultMaxImp = (slot.network == "house")
            ? kDefaultHouseMaxImpressionsPerDay
            : kDefaultMaxImpressionsPerDay;
        const int rawMaxImp = obj->hasProperty("max_impressions_per_day")
            ? (int)obj->getProperty("max_impressions_per_day")
            : defaultMaxImp;
        slot.maxImpressionsPerDay = juce::jlimit(1, 50, rawMaxImp);

        int rawWeight = 100;
        if (obj->hasProperty("weight"))
            rawWeight = (int)obj->getProperty("weight");
        else if (obj->hasProperty("priority"))
            rawWeight = (int)obj->getProperty("priority");
        slot.weight = juce::jlimit(1, 1000, rawWeight);

        result.push_back(std::move(slot));
        ++parsedCount;
    }

    return result;
}

//==============================================================================
// Curated Offline-Safe Music-Creator Fallback Slots (7 distinct 30s cards = 3.5 min coverage)
inline std::vector<SponsorSlot> buildDefaultHouseSponsorSlots()
{
    std::vector<SponsorSlot> slots;
    slots.reserve(7);

    {
        SponsorSlot s;
        s.id = "house_plugin_boutique";
        s.network = "house";
        s.creativeType = "native_card";
        s.sponsorName = "Plugin Boutique";
        s.headline = "Explore VST3 Synths, Mix Tools & Studio Deals";
        s.body = "Discover curated mixing plugins, virtual instruments, and producer bundles ready for your DAW.";
        s.ctaLabel = "Browse Plugins ->";
        s.clickUrl = "https://www.pluginboutique.com/?utm_source=apollo_desktop&utm_medium=sponsor_card&utm_campaign=house_plugin_boutique";
        s.disclosureLabel = "Sponsored";
        s.minViewMs = kMinViewabilityMsFloor;
        s.rotationSeconds = kMinRotationSecondsFloor;
        s.maxImpressionsPerDay = kDefaultHouseMaxImpressionsPerDay;
        s.weight = 100;
        slots.push_back(std::move(s));
    }

    {
        SponsorSlot s;
        s.id = "house_splice";
        s.network = "house";
        s.creativeType = "native_card";
        s.sponsorName = "Splice";
        s.headline = "Royalty-Free Drums, Loops & Vocal One-Shots";
        s.body = "Layer studio-recorded samples and percussion textures alongside your Apollo MIDI and stems.";
        s.ctaLabel = "Explore Sounds ->";
        s.clickUrl = "https://splice.com/?utm_source=apollo_desktop&utm_medium=sponsor_card&utm_campaign=house_splice";
        s.disclosureLabel = "Sponsored";
        s.minViewMs = kMinViewabilityMsFloor;
        s.rotationSeconds = kMinRotationSecondsFloor;
        s.maxImpressionsPerDay = kDefaultHouseMaxImpressionsPerDay;
        s.weight = 100;
        slots.push_back(std::move(s));
    }

    {
        SponsorSlot s;
        s.id = "house_sweetwater";
        s.network = "house";
        s.creativeType = "native_card";
        s.sponsorName = "Sweetwater";
        s.headline = "Studio Monitors, Audio Interfaces & MIDI Controllers";
        s.body = "Upgrade your monitoring chain and tactile hardware with dedicated pro-audio support.";
        s.ctaLabel = "Shop Studio Gear ->";
        s.clickUrl = "https://www.sweetwater.com/?utm_source=apollo_desktop&utm_medium=sponsor_card&utm_campaign=house_sweetwater";
        s.disclosureLabel = "Sponsored";
        s.minViewMs = kMinViewabilityMsFloor;
        s.rotationSeconds = kMinRotationSecondsFloor;
        s.maxImpressionsPerDay = kDefaultHouseMaxImpressionsPerDay;
        s.weight = 100;
        slots.push_back(std::move(s));
    }

    {
        SponsorSlot s;
        s.id = "house_native_instruments";
        s.network = "house";
        s.creativeType = "native_card";
        s.sponsorName = "Native Instruments";
        s.headline = "Komplete Instruments, Expansions & Kontrol Keyboards";
        s.body = "Expand your palette with flagship sampled acoustic ensembles, analog synths, and studio effects.";
        s.ctaLabel = "Explore Komplete ->";
        s.clickUrl = "https://www.native-instruments.com/?utm_source=apollo_desktop&utm_medium=sponsor_card&utm_campaign=house_native_instruments";
        s.disclosureLabel = "Sponsored";
        s.minViewMs = kMinViewabilityMsFloor;
        s.rotationSeconds = kMinRotationSecondsFloor;
        s.maxImpressionsPerDay = kDefaultHouseMaxImpressionsPerDay;
        s.weight = 100;
        slots.push_back(std::move(s));
    }

    {
        SponsorSlot s;
        s.id = "house_distrokid";
        s.network = "house";
        s.creativeType = "native_card";
        s.sponsorName = "DistroKid";
        s.headline = "Release Your Apollo Tracks to Spotify & Apple Music";
        s.body = "Upload finished masters to major streaming platforms quickly while keeping 100% of your royalties.";
        s.ctaLabel = "Distribute Music ->";
        s.clickUrl = "https://distrokid.com/?utm_source=apollo_desktop&utm_medium=sponsor_card&utm_campaign=house_distrokid";
        s.disclosureLabel = "Sponsored";
        s.minViewMs = kMinViewabilityMsFloor;
        s.rotationSeconds = kMinRotationSecondsFloor;
        s.maxImpressionsPerDay = kDefaultHouseMaxImpressionsPerDay;
        s.weight = 100;
        slots.push_back(std::move(s));
    }

    {
        SponsorSlot s;
        s.id = "house_landr";
        s.network = "house";
        s.creativeType = "native_card";
        s.sponsorName = "LANDR";
        s.headline = "Instant Mastering, Samples & Studio Collaboration";
        s.body = "Polish your stereo mixes for streaming loudness and reference your bounced Apollo stems in seconds.";
        s.ctaLabel = "Explore LANDR ->";
        s.clickUrl = "https://www.landr.com/?utm_source=apollo_desktop&utm_medium=sponsor_card&utm_campaign=house_landr";
        s.disclosureLabel = "Sponsored";
        s.minViewMs = kMinViewabilityMsFloor;
        s.rotationSeconds = kMinRotationSecondsFloor;
        s.maxImpressionsPerDay = kDefaultHouseMaxImpressionsPerDay;
        s.weight = 100;
        slots.push_back(std::move(s));
    }

    {
        SponsorSlot s;
        s.id = "house_apollo_studio_credits";
        s.network = "house";
        s.creativeType = "native_card";
        s.sponsorName = "Apollo Studio";
        s.headline = "Go Ad-Free + Unlock Unified Apollo API Credits";
        s.body = "Switch to Apollo Pro or Studio for zero sponsors and metered routing across OpenAI, Anthropic, xAI, and Google.";
        s.ctaLabel = "View Apollo Plans ->";
        s.clickUrl = "https://apollo.audio/studio?utm_source=apollo_desktop&utm_medium=sponsor_card&utm_campaign=house_apollo_studio_credits";
        s.disclosureLabel = "Apollo Studio";
        s.minViewMs = kMinViewabilityMsFloor;
        s.rotationSeconds = kMinRotationSecondsFloor;
        s.maxImpressionsPerDay = kDefaultHouseMaxImpressionsPerDay;
        s.weight = 100;
        slots.push_back(std::move(s));
    }

    return slots;
}

} // namespace ApolloMonetization
