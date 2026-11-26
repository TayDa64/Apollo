/*
  ==============================================================================

    TonalBalanceAnalyzer.cpp

    Implementation of the Tonal Balance Control 3-inspired DSP engine, genre
    target curves, target blender, enhanced metering, and reference profiling.

  ==============================================================================
*/

#include "TonalBalanceAnalyzer.h"
#include <algorithm>
#include <cmath>

namespace Audio
{

namespace
{
constexpr double kPi = 3.14159265358979323846;

// ISO 31-band 1/3-octave center frequencies (Hz)
constexpr std::array<float, TonalTargetCurve::numFineBands> kIsoFineFreqs {{
    20.0f, 25.0f, 31.5f, 40.0f, 50.0f, 63.0f, 80.0f, 100.0f, 125.0f, 160.0f,
    200.0f, 250.0f, 315.0f, 400.0f, 500.0f, 630.0f, 800.0f, 1000.0f, 1250.0f, 1600.0f,
    2000.0f, 2500.0f, 3150.0f, 4000.0f, 5000.0f, 6300.0f, 8000.0f, 10000.0f, 12500.0f, 16000.0f,
    20000.0f
}};

// 4 TBC Broad Band boundaries: Low (20-250), Low-Mid (250-2k), High-Mid (2k-8k), High (8k-20k)
constexpr std::array<float, TonalTargetCurve::numBroadBands + 1> kBroadEdges {{
    20.0f, 250.0f, 2000.0f, 8000.0f, 20000.0f
}};

TonalTargetCurve makeCurve(const juce::String& id,
                           const juce::String& name,
                           const juce::String& category,
                           const std::array<float, TonalTargetCurve::numFineBands>& centerDb,
                           float lowTolDb,
                           float midTolDb,
                           float highTolDb,
                           float targetLowCrestDb)
{
    TonalTargetCurve c;
    c.id = id;
    c.name = name;
    c.category = category;
    c.isCustom = false;
    c.targetLowEndCrestDb = targetLowCrestDb;

    // Normalize centerDb around mean of mid bands (indices 6..25, 80 Hz..6.3 kHz)
    double mean = 0.0;
    for (int i = 6; i <= 25; ++i)
        mean += centerDb[static_cast<size_t>(i)];
    mean /= 20.0;

    for (int i = 0; i < TonalTargetCurve::numFineBands; ++i)
    {
        const float f = kIsoFineFreqs[static_cast<size_t>(i)];
        float tol = midTolDb;
        if (f < 250.0f)
            tol = lowTolDb;
        else if (f > 6000.0f)
            tol = highTolDb;

        const float val = centerDb[static_cast<size_t>(i)] - static_cast<float>(mean);
        c.centerDb[static_cast<size_t>(i)] = val;
        c.minDb[static_cast<size_t>(i)] = val - tol;
        c.maxDb[static_cast<size_t>(i)] = val + tol;
    }

    c.recomputeBroadBandsFromFine();
    return c;
}

float interpolateFineCurveAtFreq(const std::array<float, TonalTargetCurve::numFineBands>& curveDb,
                                 float freqHz)
{
    if (freqHz <= kIsoFineFreqs.front())
        return curveDb.front();
    if (freqHz >= kIsoFineFreqs.back())
        return curveDb.back();

    for (size_t i = 0; i + 1 < kIsoFineFreqs.size(); ++i)
    {
        if (freqHz >= kIsoFineFreqs[i] && freqHz <= kIsoFineFreqs[i + 1])
        {
            const float logF = std::log2(freqHz);
            const float log0 = std::log2(kIsoFineFreqs[i]);
            const float log1 = std::log2(kIsoFineFreqs[i + 1]);
            const float t = (log1 > log0) ? ((logF - log0) / (log1 - log0)) : 0.0f;
            return curveDb[i] + t * (curveDb[i + 1] - curveDb[i]);
        }
    }
    return 0.0f;
}
} // namespace

//==============================================================================
// TonalTargetCurve
//==============================================================================
void TonalTargetCurve::recomputeBroadBandsFromFine()
{
    for (int b = 0; b < numBroadBands; ++b)
    {
        const float lo = kBroadEdges[static_cast<size_t>(b)];
        const float hi = kBroadEdges[static_cast<size_t>(b + 1)];
        double sumC = 0.0, sumMin = 0.0, sumMax = 0.0;
        int count = 0;

        for (int i = 0; i < numFineBands; ++i)
        {
            const float f = kIsoFineFreqs[static_cast<size_t>(i)];
            const bool inBand = (b == numBroadBands - 1) ? (f >= lo && f <= hi) : (f >= lo && f < hi);
            if (inBand)
            {
                sumC += centerDb[static_cast<size_t>(i)];
                sumMin += minDb[static_cast<size_t>(i)];
                sumMax += maxDb[static_cast<size_t>(i)];
                ++count;
            }
        }

        if (count > 0)
        {
            broadCenterDb[static_cast<size_t>(b)] = static_cast<float>(sumC / count);
            broadMinDb[static_cast<size_t>(b)] = static_cast<float>(sumMin / count);
            broadMaxDb[static_cast<size_t>(b)] = static_cast<float>(sumMax / count);
        }
    }
}

juce::var TonalTargetCurve::toJson() const
{
    auto* obj = new juce::DynamicObject();
    obj->setProperty("schema_version", 1);
    obj->setProperty("id", id);
    obj->setProperty("name", name);
    obj->setProperty("category", category);
    obj->setProperty("is_custom", isCustom);
    obj->setProperty("target_low_end_crest_db", targetLowEndCrestDb);

    auto makeArray = [](const std::array<float, numFineBands>& arr) {
        juce::Array<juce::var> v;
        v.ensureStorageAllocated(numFineBands);
        for (float x : arr)
            v.add(static_cast<double>(x));
        return juce::var(v);
    };

    obj->setProperty("center_db", makeArray(centerDb));
    obj->setProperty("min_db", makeArray(minDb));
    obj->setProperty("max_db", makeArray(maxDb));
    return juce::var(obj);
}

bool TonalTargetCurve::fromJson(const juce::var& json, TonalTargetCurve& outCurve)
{
    auto* obj = json.getDynamicObject();
    if (obj == nullptr)
        return false;

    auto* cArr = obj->getProperty("center_db").getArray();
    auto* minArr = obj->getProperty("min_db").getArray();
    auto* maxArr = obj->getProperty("max_db").getArray();
    if (cArr == nullptr || minArr == nullptr || maxArr == nullptr)
        return false;
    if (cArr->size() != numFineBands || minArr->size() != numFineBands || maxArr->size() != numFineBands)
        return false;

    TonalTargetCurve parsed;
    parsed.id = obj->getProperty("id").toString().trim();
    parsed.name = obj->getProperty("name").toString().trim();
    parsed.category = obj->getProperty("category").toString().trim();
    parsed.isCustom = static_cast<bool>(obj->getProperty("is_custom"));
    parsed.targetLowEndCrestDb = static_cast<float>(obj->getProperty("target_low_end_crest_db"));
    if (parsed.targetLowEndCrestDb <= 1.0f || parsed.targetLowEndCrestDb > 24.0f)
        parsed.targetLowEndCrestDb = 11.0f;

    if (parsed.name.isEmpty())
        return false;
    if (parsed.id.isEmpty())
        parsed.id = "custom_" + parsed.name.toLowerCase().retainCharacters("abcdefghijklmnopqrstuvwxyz0123456789_");

    for (int i = 0; i < numFineBands; ++i)
    {
        const auto& cVar = (*cArr)[i];
        const auto& minVar = (*minArr)[i];
        const auto& maxVar = (*maxArr)[i];
        if ((!cVar.isDouble() && !cVar.isInt() && !cVar.isInt64())
            || (!minVar.isDouble() && !minVar.isInt() && !minVar.isInt64())
            || (!maxVar.isDouble() && !maxVar.isInt() && !maxVar.isInt64()))
            return false;

        const float cVal = static_cast<float>(static_cast<double>(cVar));
        const float loVal = static_cast<float>(static_cast<double>(minVar));
        const float hiVal = static_cast<float>(static_cast<double>(maxVar));
        if (!std::isfinite(cVal) || !std::isfinite(loVal) || !std::isfinite(hiVal))
            return false;

        const float clampedCenter = juce::jlimit(-40.0f, 40.0f, cVal);
        const float clampedMin = juce::jlimit(-50.0f, clampedCenter, std::min(loVal, hiVal));
        const float clampedMax = juce::jlimit(clampedCenter, 50.0f, std::max(loVal, hiVal));

        parsed.centerDb[static_cast<size_t>(i)] = clampedCenter;
        parsed.minDb[static_cast<size_t>(i)] = clampedMin;
        parsed.maxDb[static_cast<size_t>(i)] = clampedMax;
    }
    parsed.recomputeBroadBandsFromFine();
    outCurve = std::move(parsed);
    return true;
}

//==============================================================================
// TonalTargetLibrary
//==============================================================================
const std::array<float, TonalTargetCurve::numFineBands>& TonalTargetLibrary::getFineBandFrequencies()
{
    return kIsoFineFreqs;
}

const std::array<float, TonalTargetCurve::numBroadBands + 1>& TonalTargetLibrary::getBroadBandEdgesHz()
{
    return kBroadEdges;
}

const char* TonalTargetLibrary::getBroadBandLabel(int index)
{
    switch (index)
    {
        case 0: return "Low";
        case 1: return "Low-Mid";
        case 2: return "High-Mid";
        case 3: return "High";
        default: return "";
    }
}

std::vector<TonalTargetCurve> TonalTargetLibrary::createBuiltInCurves()
{
    // Tilt-compensated (pink-noise-flat) mastering reference curves across 31 ISO 1/3-octave bands:
    //  20,  25, 31.5, 40,  50,  63,  80, 100, 125, 160,
    // 200, 250, 315, 400, 500, 630, 800, 1k, 1.25k, 1.6k,
    //  2k, 2.5k, 3.15k, 4k, 5k, 6.3k, 8k, 10k, 12.5k, 16k, 20k
    std::vector<TonalTargetCurve> curves;
    curves.reserve(9);

    // 1. Modern (Balanced Commercial Reference)
    curves.push_back(makeCurve("modern", "Modern", "Reference", {{
        -5.5f, -3.5f, -1.5f,  0.5f,  1.8f,  2.2f,  2.0f,  1.5f,  1.0f,  0.5f,
         0.0f, -0.4f, -0.6f, -0.5f, -0.3f, -0.1f,  0.0f,  0.2f,  0.3f,  0.4f,
         0.4f,  0.3f,  0.2f,  0.0f, -0.3f, -0.6f, -1.0f, -1.6f, -2.5f, -4.0f, -6.5f
    }}, 3.2f, 2.5f, 3.4f, 10.5f));

    // 2. Hip-Hop / Trap (Deep 35-80Hz sub, clean low-mids, crisp hi-hat air)
    curves.push_back(makeCurve("hip_hop", "Hip-Hop / Trap", "Urban", {{
        -3.0f, -0.5f,  2.2f,  4.2f,  5.0f,  4.6f,  3.6f,  2.4f,  1.2f,  0.0f,
        -0.8f, -1.5f, -1.8f, -1.6f, -1.2f, -0.8f, -0.5f, -0.2f,  0.0f,  0.3f,
         0.5f,  0.6f,  0.5f,  0.4f,  0.2f,  0.2f,  0.0f, -0.4f, -1.2f, -2.6f, -5.0f
    }}, 3.5f, 2.6f, 3.5f, 9.0f));

    // 3. R&B / Neo-Soul (Warm low end, lush vocal body, silky high end)
    curves.push_back(makeCurve("rnb_soul", "R&B / Neo-Soul", "Urban", {{
        -4.5f, -2.0f,  0.5f,  2.4f,  3.2f,  3.3f,  2.8f,  2.2f,  1.6f,  1.0f,
         0.4f,  0.0f, -0.2f, -0.2f,  0.0f,  0.2f,  0.3f,  0.4f,  0.5f,  0.4f,
         0.2f,  0.0f, -0.3f, -0.6f, -1.0f, -1.4f, -1.8f, -2.4f, -3.4f, -5.0f, -7.5f
    }}, 3.2f, 2.5f, 3.4f, 10.0f));

    // 4. Bass Heavy / EDM (Club sub-extension, scooped 350-500Hz, glossy presence)
    curves.push_back(makeCurve("bass_heavy", "Bass Heavy / EDM", "Electronic", {{
        -2.5f,  0.5f,  3.0f,  4.8f,  5.5f,  5.2f,  4.2f,  3.0f,  1.6f,  0.2f,
        -1.0f, -1.8f, -2.2f, -2.0f, -1.5f, -1.0f, -0.5f,  0.0f,  0.4f,  0.7f,
         0.9f,  1.0f,  0.9f,  0.8f,  0.6f,  0.4f,  0.0f, -0.5f, -1.4f, -3.0f, -5.5f
    }}, 3.6f, 2.7f, 3.6f, 8.5f));

    // 5. Pop / Radio (Tight low end, forward 1.5-4kHz vocal focus, bright sheen)
    curves.push_back(makeCurve("pop", "Pop / Radio", "Pop", {{
        -6.0f, -3.8f, -1.5f,  0.6f,  1.8f,  2.3f,  2.0f,  1.5f,  0.8f,  0.2f,
        -0.4f, -0.8f, -1.0f, -0.8f, -0.4f,  0.0f,  0.4f,  0.8f,  1.1f,  1.3f,
         1.3f,  1.2f,  1.0f,  0.8f,  0.5f,  0.3f,  0.0f, -0.5f, -1.3f, -2.8f, -5.2f
    }}, 3.0f, 2.4f, 3.2f, 10.2f));

    // 6. Rock / Indie (Punchy 80-160Hz, dense guitars/snare 800Hz-3kHz, natural top)
    curves.push_back(makeCurve("rock", "Rock / Indie", "Band", {{
        -8.0f, -6.0f, -3.5f, -1.2f,  0.5f,  1.6f,  2.2f,  2.3f,  2.0f,  1.4f,
         0.8f,  0.3f,  0.0f,  0.0f,  0.2f,  0.5f,  0.8f,  1.0f,  1.1f,  1.1f,
         1.0f,  0.8f,  0.5f,  0.2f, -0.2f, -0.7f, -1.3f, -2.2f, -3.5f, -5.4f, -8.0f
    }}, 3.2f, 2.5f, 3.5f, 11.5f));

    // 7. Jazz / Acoustic (Organic low-mids, relaxed sub, natural acoustic air)
    curves.push_back(makeCurve("jazz", "Jazz / Acoustic", "Acoustic", {{
        -9.5f, -7.5f, -5.0f, -2.5f, -0.8f,  0.6f,  1.4f,  1.8f,  1.9f,  1.7f,
         1.4f,  1.0f,  0.8f,  0.7f,  0.6f,  0.5f,  0.4f,  0.3f,  0.2f,  0.0f,
        -0.3f, -0.6f, -1.0f, -1.5f, -2.0f, -2.6f, -3.2f, -4.0f, -5.2f, -7.0f, -9.5f
    }}, 3.4f, 2.8f, 3.8f, 14.0f));

    // 8. Orchestral / Classical (Rich mid-body, wide dynamic headroom, smooth extremes)
    curves.push_back(makeCurve("orchestral", "Orchestral", "Acoustic", {{
       -10.5f, -8.5f, -6.0f, -3.5f, -1.5f,  0.0f,  0.8f,  1.4f,  1.8f,  1.9f,
         1.8f,  1.6f,  1.3f,  1.1f,  1.0f,  0.9f,  0.7f,  0.5f,  0.2f, -0.1f,
        -0.5f, -0.9f, -1.4f, -2.0f, -2.7f, -3.5f, -4.3f, -5.4f, -6.8f, -8.6f,-11.0f
    }}, 3.8f, 3.0f, 4.2f, 15.0f));

    // 9. Lo-Fi / Chill (Warm 100-400Hz tape body, gentle vintage top roll-off)
    curves.push_back(makeCurve("lofi", "Lo-Fi / Chill", "Chill", {{
        -6.5f, -4.2f, -1.8f,  0.5f,  2.0f,  2.8f,  3.0f,  2.8f,  2.4f,  2.0f,
         1.6f,  1.2f,  0.9f,  0.6f,  0.4f,  0.2f,  0.0f, -0.3f, -0.6f, -1.0f,
        -1.5f, -2.0f, -2.6f, -3.4f, -4.2f, -5.2f, -6.2f, -7.4f, -8.8f,-10.5f,-12.5f
    }}, 3.4f, 2.8f, 4.0f, 11.2f));

    return curves;
}

TonalTargetCurve TonalTargetLibrary::blendCurves(const TonalTargetCurve& a,
                                                 const TonalTargetCurve& b,
                                                 float mix01)
{
    const float t = juce::jlimit(0.0f, 1.0f, mix01);
    if (t <= 0.0001f)
        return a;
    if (t >= 0.9999f)
        return b;

    TonalTargetCurve out;
    out.id = a.id + "_blend_" + b.id;
    out.name = a.name + " <-> " + b.name;
    out.category = "Blended";
    out.isCustom = a.isCustom || b.isCustom;
    out.targetLowEndCrestDb = a.targetLowEndCrestDb + t * (b.targetLowEndCrestDb - a.targetLowEndCrestDb);

    for (size_t i = 0; i < TonalTargetCurve::numFineBands; ++i)
    {
        out.centerDb[i] = a.centerDb[i] + t * (b.centerDb[i] - a.centerDb[i]);
        out.minDb[i] = a.minDb[i] + t * (b.minDb[i] - a.minDb[i]);
        out.maxDb[i] = a.maxDb[i] + t * (b.maxDb[i] - a.maxDb[i]);
    }
    for (size_t i = 0; i < TonalTargetCurve::numBroadBands; ++i)
    {
        out.broadCenterDb[i] = a.broadCenterDb[i] + t * (b.broadCenterDb[i] - a.broadCenterDb[i]);
        out.broadMinDb[i] = a.broadMinDb[i] + t * (b.broadMinDb[i] - a.broadMinDb[i]);
        out.broadMaxDb[i] = a.broadMaxDb[i] + t * (b.broadMaxDb[i] - a.broadMaxDb[i]);
    }
    return out;
}

juce::String TonalTargetLibrary::matchGenreCurveId(const juce::String& genreName)
{
    const auto g = genreName.toLowerCase().trim();
    if (g.isEmpty())
        return "modern";

    if (g.contains("lofi") || g.contains("lo-fi") || g.contains("chill") || g.contains("ambient"))
        return "lofi";
    if (g.contains("rnb") || g.contains("r&b") || g.contains("soul") || g.contains("gospel") || g.contains("afro"))
        return "rnb_soul";
    if (g.contains("trap") || g.contains("hip") || g.contains("boom") || g.contains("drill") || g.contains("rap") || g.contains("g_funk") || g.contains("gfunk"))
        return "hip_hop";
    if (g.contains("edm") || g.contains("house") || g.contains("techno") || g.contains("dubstep") || g.contains("dnb") || g.contains("electronic") || g.contains("bass"))
        return "bass_heavy";
    if (g.contains("jazz") || g.contains("acoustic") || g.contains("folk") || g.contains("ethio") || g.contains("bossa"))
        return "jazz";
    if (g.contains("orch") || g.contains("cinematic") || g.contains("classical") || g.contains("film") || g.contains("symph"))
        return "orchestral";
    if (g.contains("rock") || g.contains("indie") || g.contains("metal") || g.contains("punk"))
        return "rock";
    if (g.contains("pop") || g.contains("synthwave") || g.contains("disco") || g.contains("funk"))
        return "pop";

    return "modern";
}

bool TonalTargetLibrary::saveCustomCurve(const TonalTargetCurve& curve, const juce::File& directory)
{
    if (!directory.createDirectory())
        return false;

    auto safeFileName = curve.name.toLowerCase().retainCharacters("abcdefghijklmnopqrstuvwxyz0123456789_- ");
    safeFileName = safeFileName.trim().replaceCharacter(' ', '_');
    if (safeFileName.isEmpty())
        safeFileName = "custom_curve";

    auto destFile = directory.getChildFile(safeFileName + ".json");
    const auto jsonText = juce::JSON::toString(curve.toJson(), true);
    return destFile.replaceWithText(jsonText);
}

std::vector<TonalTargetCurve> TonalTargetLibrary::loadCustomCurves(const juce::File& directory)
{
    std::vector<TonalTargetCurve> result;
    if (!directory.isDirectory())
        return result;

    for (const auto& entry : juce::RangedDirectoryIterator(directory, false, "*.json", juce::File::findFiles))
    {
        const auto file = entry.getFile();
        auto parsed = juce::JSON::parse(file);
        TonalTargetCurve curve;
        if (TonalTargetCurve::fromJson(parsed, curve))
        {
            curve.isCustom = true;
            if (curve.category.isEmpty())
                curve.category = "Custom";
            result.push_back(std::move(curve));
        }
    }

    std::sort(result.begin(), result.end(), [](const TonalTargetCurve& a, const TonalTargetCurve& b) {
        return a.name.compareIgnoreCase(b.name) < 0;
    });
    return result;
}

//==============================================================================
// TonalBalanceAnalyzer
//==============================================================================
TonalBalanceAnalyzer::TonalBalanceAnalyzer()
    : fifoLeft(static_cast<size_t>(ringCapacity), 0.0f),
      fifoRight(static_cast<size_t>(ringCapacity), 0.0f)
{
    reset();
}

void TonalBalanceAnalyzer::discardPendingSamples()
{
    const int ready = fifo.getNumReady();
    if (ready > 0)
    {
        int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
        fifo.prepareToRead(ready, start1, size1, start2, size2);
        fifo.finishedRead(size1 + size2);
    }
    stagedSamples = 0;
}

void TonalBalanceAnalyzer::reset()
{
    // Lock-free consumer-side drain (safe even if audio/WASAPI thread is pushing concurrently)
    discardPendingSamples();
    windowLeft.fill(0.0f);
    windowRight.fill(0.0f);

    resetAverage();

    classicSpectrum01.fill(0.0f);
    classicPeakHold01.fill(0.0f);
    classicPeakCountdown.fill(0);
    lowPassZ1 = 0.0;
    lowPassZ2 = 0.0;
    dynSumSqFull = 0.0;
    dynPeakFull = 0.0;
    dynSumSqLow = 0.0;
    dynPeakLow = 0.0;
    dynSampleCount = 0;
    metrics = EnhancedMixMetrics {};
    capturingReference = false;
    captureFramesAccumulated = 0;
    idlePollStreak = 0;
}

void TonalBalanceAnalyzer::resetAverage()
{
    avgFinePower.fill(0.0);
    fineCurveRelativeDb.fill(0.0f);
    broadCurveRelativeDb.fill(0.0f);
    infiniteFrameCount = 0;
    hasActiveSpectrum = false;
    silentFrameStreak = 0;
}

void TonalBalanceAnalyzer::setAveragingMode(AveragingMode mode)
{
    if (averagingMode != mode)
    {
        averagingMode = mode;
        if (mode == AveragingMode::Infinite)
            infiniteFrameCount = 0;
    }
}

void TonalBalanceAnalyzer::pushStereoSamples(const float* left,
                                             const float* right,
                                             int numSamples,
                                             double sampleRate)
{
    if (left == nullptr || numSamples <= 0)
        return;

    if (sampleRate > 8000.0)
        incomingSampleRate.store(sampleRate, std::memory_order_relaxed);

    const float* rPtr = (right != nullptr) ? right : left;
    const int toWrite = std::min(numSamples, fifo.getFreeSpace());
    if (toWrite <= 0)
        return;

    int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
    fifo.prepareToWrite(toWrite, start1, size1, start2, size2);

    if (size1 > 0)
    {
        std::copy(left, left + size1, fifoLeft.begin() + start1);
        std::copy(rPtr, rPtr + size1, fifoRight.begin() + start1);
    }
    if (size2 > 0)
    {
        std::copy(left + size1, left + size1 + size2, fifoLeft.begin() + start2);
        std::copy(rPtr + size1, rPtr + size1 + size2, fifoRight.begin() + start2);
    }

    fifo.finishedWrite(size1 + size2);
}

void TonalBalanceAnalyzer::updateLowEndFilterCoeffs(double sr)
{
    if (std::abs(sr - lowPassSampleRate) < 1.0)
        return;

    lowPassSampleRate = sr;
    // 2nd-order Butterworth Low-Pass at 250 Hz for Low-End Crest Factor
    const double f0 = 250.0;
    const double w0 = 2.0 * kPi * f0 / sr;
    const double cosW0 = std::cos(w0);
    const double sinW0 = std::sin(w0);
    const double alpha = sinW0 / std::sqrt(2.0);
    const double a0 = 1.0 + alpha;
    const double invA0 = 1.0 / a0;

    lpB0 = ((1.0 - cosW0) * 0.5) * invA0;
    lpB1 = (1.0 - cosW0) * invA0;
    lpB2 = ((1.0 - cosW0) * 0.5) * invA0;
    lpA1 = (-2.0 * cosW0) * invA0;
    lpA2 = (1.0 - alpha) * invA0;
    lowPassZ1 = 0.0;
    lowPassZ2 = 0.0;
}

void TonalBalanceAnalyzer::updateTimeDomainDynamics(const float* left, const float* right, int count)
{
    updateLowEndFilterCoeffs(currentSampleRate);
    const int targetWindowSamples = std::max(1024, static_cast<int>(currentSampleRate * 0.30)); // 300ms short-term

    for (int i = 0; i < count; ++i)
    {
        const double mono = 0.5 * (static_cast<double>(left[i]) + static_cast<double>(right[i]));
        const double absFull = std::max(std::abs(static_cast<double>(left[i])),
                                        std::abs(static_cast<double>(right[i])));
        dynSumSqFull += 0.5 * (static_cast<double>(left[i]) * left[i] + static_cast<double>(right[i]) * right[i]);
        if (absFull > dynPeakFull)
            dynPeakFull = absFull;

        // Low-pass filter (Direct Form II Transposed)
        const double y = lpB0 * mono + lowPassZ1;
        lowPassZ1 = lpB1 * mono - lpA1 * y + lowPassZ2;
        lowPassZ2 = lpB2 * mono - lpA2 * y;
        if (std::abs(lowPassZ1) < 1.0e-20) lowPassZ1 = 0.0;
        if (std::abs(lowPassZ2) < 1.0e-20) lowPassZ2 = 0.0;

        dynSumSqLow += y * y;
        const double absLow = std::abs(y);
        if (absLow > dynPeakLow)
            dynPeakLow = absLow;

        ++dynSampleCount;
        if (dynSampleCount >= targetWindowSamples)
        {
            const double rmsFull = std::sqrt(dynSumSqFull / dynSampleCount);
            const double rmsLow = std::sqrt(dynSumSqLow / dynSampleCount);

            if (rmsFull > 1.0e-4)
            {
                const float rawCrest = juce::jlimit(0.0f, 24.0f, static_cast<float>(20.0 * std::log10(std::max(dynPeakFull, rmsFull) / rmsFull)));
                const float smooth = 0.28f;
                metrics.crestFactorDb = metrics.hasSignal
                                            ? (metrics.crestFactorDb + smooth * (rawCrest - metrics.crestFactorDb))
                                            : rawCrest;
                metrics.shortTermPeakDb = static_cast<float>(20.0 * std::log10(std::max(1.0e-6, dynPeakFull)));
                metrics.inputRmsDb = static_cast<float>(20.0 * std::log10(rmsFull));

                // Map 4 dB (dense/brickwalled) .. 18 dB (punchy/dynamic) -> 0..1
                metrics.punchToDensity01 = juce::jlimit(0.0f, 1.0f, (metrics.crestFactorDb - 4.0f) / 14.0f);
            }

            if (rmsLow > 1.0e-4)
            {
                const float rawLowCrest = juce::jlimit(0.0f, 24.0f, static_cast<float>(20.0 * std::log10(std::max(dynPeakLow, rmsLow) / rmsLow)));
                const float smooth = 0.25f;
                metrics.lowEndCrestDb = metrics.hasSignal
                                            ? (metrics.lowEndCrestDb + smooth * (rawLowCrest - metrics.lowEndCrestDb))
                                            : rawLowCrest;
            }

            dynSumSqFull = 0.0;
            dynPeakFull = 0.0;
            dynSumSqLow = 0.0;
            dynPeakLow = 0.0;
            dynSampleCount = 0;
        }
    }
}

bool TonalBalanceAnalyzer::processPendingSamples()
{
    const double sr = incomingSampleRate.load(std::memory_order_relaxed);
    if (sr > 8000.0)
        currentSampleRate = sr;

    int available = fifo.getNumReady();
    if (available <= 0)
    {
        // Under Windows WASAPI loopback, pausing Spotify/YouTube stops packets completely.
        // Clear hasSignal after ~0.8s (24 ticks @ 30 Hz) so Enhanced Meters don't freeze stale.
        ++idlePollStreak;
        if (idlePollStreak >= 24)
        {
            metrics.hasSignal = false;
            metrics.inputRmsDb = -90.0f;
        }

        // Decay classic display bars gently when idle
        for (int i = 0; i < classicBands; ++i)
        {
            classicSpectrum01[static_cast<size_t>(i)] *= 0.90f;
            if (classicSpectrum01[static_cast<size_t>(i)] < 0.002f)
                classicSpectrum01[static_cast<size_t>(i)] = 0.0f;

            if (classicPeakCountdown[static_cast<size_t>(i)] > 0)
                --classicPeakCountdown[static_cast<size_t>(i)];
            else
            {
                classicPeakHold01[static_cast<size_t>(i)] *= 0.95f;
                if (classicPeakHold01[static_cast<size_t>(i)] < 0.002f)
                    classicPeakHold01[static_cast<size_t>(i)] = 0.0f;
            }
        }
        return false;
    }

    idlePollStreak = 0;

    bool analyzedAny = false;
    std::array<float, 2048> tempL {};
    std::array<float, 2048> tempR {};

    // Process up to 16384 samples per tick so UI stays responsive even after long pauses
    int remainingBudget = std::min(available, 16384);
    while (remainingBudget > 0)
    {
        const int chunk = std::min({ remainingBudget, static_cast<int>(tempL.size()), fifo.getNumReady() });
        if (chunk <= 0)
            break;

        int start1 = 0, size1 = 0, start2 = 0, size2 = 0;
        fifo.prepareToRead(chunk, start1, size1, start2, size2);
        if (size1 > 0)
        {
            std::copy(fifoLeft.begin() + start1, fifoLeft.begin() + start1 + size1, tempL.begin());
            std::copy(fifoRight.begin() + start1, fifoRight.begin() + start1 + size1, tempR.begin());
        }
        if (size2 > 0)
        {
            std::copy(fifoLeft.begin() + start2, fifoLeft.begin() + start2 + size2, tempL.begin() + size1);
            std::copy(fifoRight.begin() + start2, fifoRight.begin() + start2 + size2, tempR.begin() + size1);
        }
        fifo.finishedRead(size1 + size2);

        const int readCount = size1 + size2;
        remainingBudget -= readCount;

        updateTimeDomainDynamics(tempL.data(), tempR.data(), readCount);

        int offset = 0;
        while (offset < readCount)
        {
            const int needed = fftSize - stagedSamples;
            const int take = std::min(needed, readCount - offset);
            std::copy(tempL.begin() + offset, tempL.begin() + offset + take, windowLeft.begin() + stagedSamples);
            std::copy(tempR.begin() + offset, tempR.begin() + offset + take, windowRight.begin() + stagedSamples);
            stagedSamples += take;
            offset += take;

            if (stagedSamples >= fftSize)
            {
                analyzeCurrentFrame();
                analyzedAny = true;

                // 50% overlap shift
                std::move(windowLeft.begin() + hopSize, windowLeft.end(), windowLeft.begin());
                std::move(windowRight.begin() + hopSize, windowRight.end(), windowRight.begin());
                stagedSamples = fftSize - hopSize;
            }
        }
    }

    return analyzedAny;
}

void TonalBalanceAnalyzer::computeFineAndBroadBands(
    std::array<float, TonalTargetCurve::numFineBands>& outFineRawDb,
    std::array<float, TonalTargetCurve::numBroadBands>& outBroadWidth,
    std::array<float, TonalTargetCurve::numBroadBands>& outBroadCorr,
    float& outOverallWidth,
    float& outOverallCorr,
    float& outVocalBandMidPower,
    float& outTotalPower)
{
    const int numBins = fftSize / 2;
    const double binHz = currentSampleRate / static_cast<double>(fftSize);
    // Normalization factor for Hann window + FFT length
    const double normScale = 2.0 / static_cast<double>(fftSize);
    const double normPowerScale = normScale * normScale;

    // 1. Compute 31 ISO 1/3-octave band powers (pink-noise-tilt-compensated: +3 dB/oct anchored at 1 kHz)
    constexpr double thirdOctHalfRatio = 1.122462048309373; // 2^(1/6)
    for (int b = 0; b < TonalTargetCurve::numFineBands; ++b)
    {
        const double fc = static_cast<double>(kIsoFineFreqs[static_cast<size_t>(b)]);
        const double fLo = fc / thirdOctHalfRatio;
        const double fHi = fc * thirdOctHalfRatio;

        int binLo = std::max(1, static_cast<int>(std::floor(fLo / binHz)));
        int binHi = std::min(numBins - 1, static_cast<int>(std::ceil(fHi / binHz)));
        if (binHi < binLo)
            binHi = binLo;

        double bandPower = 0.0;
        for (int k = binLo; k <= binHi; ++k)
        {
            const double reL = fftBufL[static_cast<size_t>(2 * k)];
            const double imL = fftBufL[static_cast<size_t>(2 * k + 1)];
            const double reR = fftBufR[static_cast<size_t>(2 * k)];
            const double imR = fftBufR[static_cast<size_t>(2 * k + 1)];
            const double pL = (reL * reL + imL * imL) * normPowerScale;
            const double pR = (reR * reR + imR * imR) * normPowerScale;
            bandPower += 0.5 * (pL + pR);
        }

        // Band integration naturally sums proportional to bandwidth (~+3 dB/oct for white noise,
        // 0 dB/oct FLAT for pink noise!). Scale average power per bin by the exact fractional bin
        // width (including <1 bin at 20..40 Hz) so sub-bass is never artificially boosted.
        const double expectedBins = std::max(1.0e-6, (fHi - fLo) / binHz);
        const double actualBins = static_cast<double>(binHi - binLo + 1);
        bandPower *= (expectedBins / actualBins);

        const double db = 10.0 * std::log10(std::max(1.0e-12, bandPower));
        outFineRawDb[static_cast<size_t>(b)] = static_cast<float>(db);
    }

    // 2. Spectral Stereo Width & Correlation across 4 Broad Bands + Vocal Formant Power
    std::array<double, TonalTargetCurve::numBroadBands> sumMidP {};
    std::array<double, TonalTargetCurve::numBroadBands> sumSideP {};
    std::array<double, TonalTargetCurve::numBroadBands> sumLP {};
    std::array<double, TonalTargetCurve::numBroadBands> sumRP {};
    std::array<double, TonalTargetCurve::numBroadBands> sumCrossLR {};

    double totMidP = 0.0, totSideP = 0.0, totLP = 0.0, totRP = 0.0, totCrossLR = 0.0;
    double vocalMidPower = 0.0;
    double totalPower = 0.0;

    for (int k = 1; k < numBins; ++k)
    {
        const double freq = static_cast<double>(k) * binHz;
        if (freq < 20.0 || freq > 20000.0)
            continue;

        const double reL = fftBufL[static_cast<size_t>(2 * k)];
        const double imL = fftBufL[static_cast<size_t>(2 * k + 1)];
        const double reR = fftBufR[static_cast<size_t>(2 * k)];
        const double imR = fftBufR[static_cast<size_t>(2 * k + 1)];

        const double reM = 0.5 * (reL + reR);
        const double imM = 0.5 * (imL + imR);
        const double reS = 0.5 * (reL - reR);
        const double imS = 0.5 * (imL - imR);

        const double pL = (reL * reL + imL * imL) * normPowerScale;
        const double pR = (reR * reR + imR * imR) * normPowerScale;
        const double pM = (reM * reM + imM * imM) * normPowerScale;
        const double pS = (reS * reS + imS * imS) * normPowerScale;
        const double cross = (reL * reR + imL * imR) * normPowerScale; // Re(L * conj(R))

        totMidP += pM;
        totSideP += pS;
        totLP += pL;
        totRP += pR;
        totCrossLR += cross;
        totalPower += 0.5 * (pL + pR);

        // Vocal formant weighting (center-panned Mid energy in 300 Hz .. 3500 Hz,
        // with gentle emphasis on 900 Hz .. 3000 Hz vocal intelligibility pocket)
        if (freq >= 300.0 && freq <= 3500.0)
        {
            const double weight = (freq >= 900.0 && freq <= 3000.0) ? 1.35 : 0.85;
            vocalMidPower += pM * weight;
        }

        int broadIdx = 3;
        if (freq < 250.0) broadIdx = 0;
        else if (freq < 2000.0) broadIdx = 1;
        else if (freq < 8000.0) broadIdx = 2;

        sumMidP[static_cast<size_t>(broadIdx)] += pM;
        sumSideP[static_cast<size_t>(broadIdx)] += pS;
        sumLP[static_cast<size_t>(broadIdx)] += pL;
        sumRP[static_cast<size_t>(broadIdx)] += pR;
        sumCrossLR[static_cast<size_t>(broadIdx)] += cross;
    }

    for (int b = 0; b < TonalTargetCurve::numBroadBands; ++b)
    {
        const double msTot = sumMidP[static_cast<size_t>(b)] + sumSideP[static_cast<size_t>(b)];
        if (msTot > 1.0e-11)
        {
            // Side / (Mid + Side) * 2.0 maps uncorrelated stereo (Side==Mid) to 1.0, mono to 0.0
            const double rawWidth = std::sqrt(sumSideP[static_cast<size_t>(b)] / msTot) * 1.41421356;
            outBroadWidth[static_cast<size_t>(b)] = juce::jlimit(0.0f, 1.0f, static_cast<float>(rawWidth));
        }
        else
        {
            outBroadWidth[static_cast<size_t>(b)] = 0.0f;
        }

        const double denom = std::sqrt(sumLP[static_cast<size_t>(b)] * sumRP[static_cast<size_t>(b)]);
        outBroadCorr[static_cast<size_t>(b)] = (denom > 1.0e-11)
            ? juce::jlimit(-1.0f, 1.0f, static_cast<float>(sumCrossLR[static_cast<size_t>(b)] / denom))
            : 1.0f;
    }

    const double totMS = totMidP + totSideP;
    outOverallWidth = (totMS > 1.0e-11)
        ? juce::jlimit(0.0f, 1.0f, static_cast<float>(std::sqrt(totSideP / totMS) * 1.41421356))
        : 0.0f;
    const double totDenom = std::sqrt(totLP * totRP);
    outOverallCorr = (totDenom > 1.0e-11)
        ? juce::jlimit(-1.0f, 1.0f, static_cast<float>(totCrossLR / totDenom))
        : 1.0f;
    outVocalBandMidPower = static_cast<float>(vocalMidPower);
    outTotalPower = static_cast<float>(totalPower);

    // 3. Classic 64-band log spectrum (0..1) for Classic view / subtle backdrop
    const float logMin = std::log10(20.0f);
    const float logMax = std::log10(20000.0f);
    for (int band = 0; band < classicBands; ++band)
    {
        const float f0 = std::pow(10.0f, logMin + (static_cast<float>(band) / classicBands) * (logMax - logMin));
        const float f1 = std::pow(10.0f, logMin + (static_cast<float>(band + 1) / classicBands) * (logMax - logMin));
        int b0 = juce::jlimit(1, numBins - 1, static_cast<int>(f0 / binHz));
        int b1 = juce::jlimit(b0, numBins - 1, static_cast<int>(f1 / binHz));

        float peakMag = 0.0f;
        for (int k = b0; k <= b1; ++k)
        {
            const float reL = fftBufL[static_cast<size_t>(2 * k)];
            const float imL = fftBufL[static_cast<size_t>(2 * k + 1)];
            const float reR = fftBufR[static_cast<size_t>(2 * k)];
            const float imR = fftBufR[static_cast<size_t>(2 * k + 1)];
            const float mag = std::sqrt(0.5f * (reL * reL + imL * imL + reR * reR + imR * imR)) * static_cast<float>(normScale);
            if (mag > peakMag)
                peakMag = mag;
        }

        const float db = juce::Decibels::gainToDecibels(peakMag, -72.0f);
        const float norm01 = juce::jlimit(0.0f, 1.0f, juce::jmap(db, -66.0f, -2.0f, 0.0f, 1.0f));
        auto& cur = classicSpectrum01[static_cast<size_t>(band)];
        cur = (norm01 > cur) ? (0.45f * cur + 0.55f * norm01) : (0.86f * cur + 0.14f * norm01);

        if (norm01 >= classicPeakHold01[static_cast<size_t>(band)])
        {
            classicPeakHold01[static_cast<size_t>(band)] = norm01;
            classicPeakCountdown[static_cast<size_t>(band)] = 28;
        }
        else if (classicPeakCountdown[static_cast<size_t>(band)] > 0)
        {
            --classicPeakCountdown[static_cast<size_t>(band)];
        }
        else
        {
            classicPeakHold01[static_cast<size_t>(band)] *= 0.96f;
        }
    }
}

void TonalBalanceAnalyzer::analyzeCurrentFrame()
{
    // Compute frame RMS first for clean silence gating (so pauses don't corrupt target average!)
    double sumSq = 0.0;
    for (int i = 0; i < fftSize; ++i)
        sumSq += 0.5 * (static_cast<double>(windowLeft[static_cast<size_t>(i)]) * windowLeft[static_cast<size_t>(i)]
                        + static_cast<double>(windowRight[static_cast<size_t>(i)]) * windowRight[static_cast<size_t>(i)]);
    const double frameRms = std::sqrt(sumSq / fftSize);
    const float frameRmsDb = static_cast<float>(20.0 * std::log10(std::max(1.0e-6, frameRms)));
    metrics.inputRmsDb = frameRmsDb;

    if (frameRmsDb < -64.0f)
    {
        ++silentFrameStreak;
        if (silentFrameStreak > 12)
            metrics.hasSignal = false;
        return;
    }

    silentFrameStreak = 0;
    metrics.hasSignal = true;

    // Prepare complex-interleaved buffers for real-only forward FFT (performRealOnlyForwardTransform)
    fftBufL.fill(0.0f);
    fftBufR.fill(0.0f);
    std::copy(windowLeft.begin(), windowLeft.end(), fftBufL.begin());
    std::copy(windowRight.begin(), windowRight.end(), fftBufR.begin());

    hannWindow.multiplyWithWindowingTable(fftBufL.data(), fftSize);
    hannWindow.multiplyWithWindowingTable(fftBufR.data(), fftSize);

    fft.performRealOnlyForwardTransform(fftBufL.data(), true);
    fft.performRealOnlyForwardTransform(fftBufR.data(), true);

    std::array<float, TonalTargetCurve::numFineBands> frameFineDb {};
    std::array<float, TonalTargetCurve::numBroadBands> frameBroadWidth {};
    std::array<float, TonalTargetCurve::numBroadBands> frameBroadCorr {};
    float frameOverallWidth = 0.0f;
    float frameOverallCorr = 1.0f;
    float vocalMidPower = 0.0f;
    float totalPower = 0.0f;

    computeFineAndBroadBands(frameFineDb,
                             frameBroadWidth,
                             frameBroadCorr,
                             frameOverallWidth,
                             frameOverallCorr,
                             vocalMidPower,
                             totalPower);

    // Determine averaging alpha based on hop duration (~46ms at 44.1kHz)
    const double hopSeconds = static_cast<double>(hopSize) / std::max(8000.0, currentSampleRate);
    double timeConstantSec = 2.0;
    switch (averagingMode)
    {
        case AveragingMode::RealTime: timeConstantSec = 0.35; break;
        case AveragingMode::Short2s:  timeConstantSec = 2.0;  break;
        case AveragingMode::Medium5s: timeConstantSec = 5.0;  break;
        case AveragingMode::Long10s:  timeConstantSec = 10.0; break;
        case AveragingMode::Infinite: timeConstantSec = 0.0;  break;
    }

    const double expAlpha = (timeConstantSec > 0.0) ? (1.0 - std::exp(-hopSeconds / timeConstantSec)) : 0.0;

    if (!hasActiveSpectrum)
    {
        for (int i = 0; i < TonalTargetCurve::numFineBands; ++i)
            avgFinePower[static_cast<size_t>(i)] = std::pow(10.0, static_cast<double>(frameFineDb[static_cast<size_t>(i)]) / 10.0);
        infiniteFrameCount = 1;
        hasActiveSpectrum = true;
    }
    else if (averagingMode == AveragingMode::Infinite)
    {
        ++infiniteFrameCount;
        const double invN = 1.0 / static_cast<double>(infiniteFrameCount);
        for (int i = 0; i < TonalTargetCurve::numFineBands; ++i)
        {
            const double p = std::pow(10.0, static_cast<double>(frameFineDb[static_cast<size_t>(i)]) / 10.0);
            avgFinePower[static_cast<size_t>(i)] += (p - avgFinePower[static_cast<size_t>(i)]) * invN;
        }
    }
    else
    {
        for (int i = 0; i < TonalTargetCurve::numFineBands; ++i)
        {
            const double p = std::pow(10.0, static_cast<double>(frameFineDb[static_cast<size_t>(i)]) / 10.0);
            avgFinePower[static_cast<size_t>(i)] += (p - avgFinePower[static_cast<size_t>(i)]) * expAlpha;
        }
    }

    // Convert averaged power to dB and mean-center around mid reference (indices 6..25, 80Hz..6.3kHz)
    std::array<float, TonalTargetCurve::numFineBands> avgDb {};
    double midMeanDb = 0.0;
    for (int i = 0; i < TonalTargetCurve::numFineBands; ++i)
    {
        avgDb[static_cast<size_t>(i)] = static_cast<float>(10.0 * std::log10(std::max(1.0e-12, avgFinePower[static_cast<size_t>(i)])));
        if (i >= 6 && i <= 25)
            midMeanDb += avgDb[static_cast<size_t>(i)];
    }
    midMeanDb /= 20.0;

    for (int i = 0; i < TonalTargetCurve::numFineBands; ++i)
        fineCurveRelativeDb[static_cast<size_t>(i)] = avgDb[static_cast<size_t>(i)] - static_cast<float>(midMeanDb);

    // Recompute 4 broad bands from relative fine curve
    for (int b = 0; b < TonalTargetCurve::numBroadBands; ++b)
    {
        const float lo = kBroadEdges[static_cast<size_t>(b)];
        const float hi = kBroadEdges[static_cast<size_t>(b + 1)];
        double sum = 0.0;
        int count = 0;
        for (int i = 0; i < TonalTargetCurve::numFineBands; ++i)
        {
            const float f = kIsoFineFreqs[static_cast<size_t>(i)];
            const bool inBand = (b == TonalTargetCurve::numBroadBands - 1) ? (f >= lo && f <= hi) : (f >= lo && f < hi);
            if (inBand)
            {
                sum += fineCurveRelativeDb[static_cast<size_t>(i)];
                ++count;
            }
        }
        broadCurveRelativeDb[static_cast<size_t>(b)] = (count > 0) ? static_cast<float>(sum / count) : 0.0f;
    }

    // Update Enhanced Metering (smoothed for clean readability)
    const float meterAlpha = 0.22f;
    metrics.overallWidth01 += meterAlpha * (frameOverallWidth - metrics.overallWidth01);
    metrics.phaseCorrelation += meterAlpha * (frameOverallCorr - metrics.phaseCorrelation);
    for (int b = 0; b < TonalTargetCurve::numBroadBands; ++b)
    {
        metrics.bandWidth01[static_cast<size_t>(b)] += meterAlpha * (frameBroadWidth[static_cast<size_t>(b)] - metrics.bandWidth01[static_cast<size_t>(b)]);
        metrics.bandCorrelation[static_cast<size_t>(b)] += meterAlpha * (frameBroadCorr[static_cast<size_t>(b)] - metrics.bandCorrelation[static_cast<size_t>(b)]);
    }

    // Vocal Balance: Mid-channel vocal-formant prominence vs total mix + optional direct vocal stem RMS
    float dspVocalBalanceDb = 0.0f;
    if (totalPower > 1.0e-10f)
    {
        // For balanced pink-like commercial mixes, weighted Mid 300Hz-3.5kHz / Total sits around -4.5 dB
        const float ratioDb = 10.0f * std::log10(std::max(1.0e-10f, vocalMidPower / totalPower));
        dspVocalBalanceDb = juce::jlimit(-12.0f, 12.0f, ratioDb + 4.5f);
    }

    const float directVocalRms = directVocalTrackRms.load(std::memory_order_relaxed);
    if (directVocalRms > 0.002f && frameRms > 0.002)
    {
        // Blend direct vocal track RMS ratio (ideal vocal stem sits ~-6 dB to -2 dB below master RMS)
        const float stemDeltaDb = juce::jlimit(-12.0f, 12.0f,
            static_cast<float>(20.0 * std::log10(directVocalRms / frameRms)) + 4.0f);
        const float blended = 0.65f * stemDeltaDb + 0.35f * dspVocalBalanceDb;
        metrics.vocalBalanceDb += meterAlpha * (blended - metrics.vocalBalanceDb);
        metrics.usingDirectVocalStem = true;
    }
    else
    {
        metrics.vocalBalanceDb += meterAlpha * (dspVocalBalanceDb - metrics.vocalBalanceDb);
        metrics.usingDirectVocalStem = false;
    }
    metrics.vocalProminenceNormalized = juce::jlimit(0.0f, 1.0f, (metrics.vocalBalanceDb + 12.0f) / 24.0f);

    // Reference capture accumulation
    if (capturingReference)
    {
        // Mean-center this individual frame before accumulating so level changes don't distort variance
        double fMidMean = 0.0;
        for (int i = 6; i <= 25; ++i)
            fMidMean += frameFineDb[static_cast<size_t>(i)];
        fMidMean /= 20.0;

        for (int i = 0; i < TonalTargetCurve::numFineBands; ++i)
        {
            const double rel = static_cast<double>(frameFineDb[static_cast<size_t>(i)]) - fMidMean;
            captureSumDb[static_cast<size_t>(i)] += rel;
            captureSumSqDb[static_cast<size_t>(i)] += rel * rel;
        }
        captureLowEndCrestSum += static_cast<double>(metrics.lowEndCrestDb);
        ++captureFramesAccumulated;
    }
}

//==============================================================================
// Reference Capture & Offline Profiling
//==============================================================================
void TonalBalanceAnalyzer::beginReferenceCapture()
{
    capturingReference = true;
    captureSumDb.fill(0.0);
    captureSumSqDb.fill(0.0);
    captureLowEndCrestSum = 0.0;
    captureFramesAccumulated = 0;
}

void TonalBalanceAnalyzer::cancelReferenceCapture()
{
    capturingReference = false;
    captureFramesAccumulated = 0;
}

bool TonalBalanceAnalyzer::finishReferenceCapture(const juce::String& curveName,
                                                  TonalTargetCurve& outCurve)
{
    capturingReference = false;
    if (captureFramesAccumulated < 3)
        return false;

    TonalTargetCurve curve;
    curve.name = curveName.trim().isNotEmpty() ? curveName.trim() : "Custom Reference";
    curve.id = "custom_" + curve.name.toLowerCase().retainCharacters("abcdefghijklmnopqrstuvwxyz0123456789_")
               + "_" + juce::String(juce::Time::currentTimeMillis() % 100000);
    curve.category = "Custom";
    curve.isCustom = true;
    curve.targetLowEndCrestDb = juce::jlimit(6.0f, 18.0f,
        static_cast<float>(captureLowEndCrestSum / captureFramesAccumulated));

    const double invN = 1.0 / static_cast<double>(captureFramesAccumulated);
    for (int i = 0; i < TonalTargetCurve::numFineBands; ++i)
    {
        const double mean = captureSumDb[static_cast<size_t>(i)] * invN;
        const double variance = std::max(0.0, captureSumSqDb[static_cast<size_t>(i)] * invN - mean * mean);
        const double stdDev = std::sqrt(variance);
        const float tol = juce::jlimit(2.2f, 4.5f, static_cast<float>(std::max(2.5, stdDev * 1.15)));

        curve.centerDb[static_cast<size_t>(i)] = static_cast<float>(mean);
        curve.minDb[static_cast<size_t>(i)] = static_cast<float>(mean - tol);
        curve.maxDb[static_cast<size_t>(i)] = static_cast<float>(mean + tol);
    }
    curve.recomputeBroadBandsFromFine();
    outCurve = std::move(curve);
    return true;
}

bool TonalBalanceAnalyzer::profileAudioBuffer(const juce::AudioBuffer<float>& buffer,
                                              double sampleRate,
                                              const juce::String& curveName,
                                              TonalTargetCurve& outCurve)
{
    if (buffer.getNumSamples() < fftSize || buffer.getNumChannels() <= 0 || sampleRate <= 8000.0)
        return false;

    TonalBalanceAnalyzer analyzer;
    analyzer.setAveragingMode(AveragingMode::Infinite);
    analyzer.beginReferenceCapture();

    const int totalSamples = buffer.getNumSamples();
    const float* left = buffer.getReadPointer(0);
    const float* right = (buffer.getNumChannels() > 1) ? buffer.getReadPointer(1) : left;

    constexpr int blockSize = 4096;
    for (int pos = 0; pos < totalSamples; pos += blockSize)
    {
        const int count = std::min(blockSize, totalSamples - pos);
        analyzer.pushStereoSamples(left + pos, right + pos, count, sampleRate);
        analyzer.processPendingSamples();
    }

    return analyzer.finishReferenceCapture(curveName, outCurve);
}

bool TonalBalanceAnalyzer::profileAudioFile(const juce::File& audioFile,
                                            const juce::String& curveName,
                                            TonalTargetCurve& outCurve,
                                            juce::String* errorMessage)
{
    if (!audioFile.existsAsFile())
    {
        if (errorMessage != nullptr) *errorMessage = "Audio file does not exist.";
        return false;
    }

    juce::AudioFormatManager formatManager;
    formatManager.registerBasicFormats();

    std::unique_ptr<juce::AudioFormatReader> reader(formatManager.createReaderFor(audioFile));
    if (reader == nullptr)
    {
        if (errorMessage != nullptr) *errorMessage = "Unsupported or unreadable audio format.";
        return false;
    }

    TonalBalanceAnalyzer analyzer;
    analyzer.setAveragingMode(AveragingMode::Infinite);
    analyzer.beginReferenceCapture();

    // Stream in chunks (cap at 10 minutes so huge files still profile in <1s)
    const int64_t maxSamples = std::min<int64_t>(reader->lengthInSamples, static_cast<int64_t>(reader->sampleRate * 600.0));
    constexpr int chunkSize = 8192;
    juce::AudioBuffer<float> chunkBuf(std::max(1, static_cast<int>(reader->numChannels)), chunkSize);

    for (int64_t pos = 0; pos < maxSamples; pos += chunkSize)
    {
        const int toRead = static_cast<int>(std::min<int64_t>(chunkSize, maxSamples - pos));
        if (!reader->read(&chunkBuf, 0, toRead, pos, true, true))
            break;

        const float* left = chunkBuf.getReadPointer(0);
        const float* right = (chunkBuf.getNumChannels() > 1) ? chunkBuf.getReadPointer(1) : left;
        analyzer.pushStereoSamples(left, right, toRead, reader->sampleRate);
        analyzer.processPendingSamples();
    }

    const juce::String resolvedName = curveName.trim().isNotEmpty()
                                          ? curveName.trim()
                                          : audioFile.getFileNameWithoutExtension();
    if (!analyzer.finishReferenceCapture(resolvedName, outCurve))
    {
        if (errorMessage != nullptr) *errorMessage = "Audio file was too short or too quiet to profile.";
        return false;
    }
    return true;
}

//==============================================================================
std::array<float, 6> TonalBalanceAnalyzer::computeSuggestedEQGains(
    const std::array<float, TonalTargetCurve::numFineBands>& liveCurveDb,
    const TonalTargetCurve& targetCurve,
    const std::array<float, 6>& bandFrequenciesHz,
    float maxCorrectionDb)
{
    std::array<float, 6> gains {};
    const float limit = juce::jlimit(0.5f, 6.0f, maxCorrectionDb);

    for (size_t i = 0; i < 6; ++i)
    {
        const float f = bandFrequenciesHz[i];
        const float liveDb = interpolateFineCurveAtFreq(liveCurveDb, f);
        const float tgtMin = interpolateFineCurveAtFreq(targetCurve.minDb, f);
        const float tgtMax = interpolateFineCurveAtFreq(targetCurve.maxDb, f);
        const float tgtCenter = interpolateFineCurveAtFreq(targetCurve.centerDb, f);

        // If already comfortably inside target corridor, apply only a very gentle 25% nudge;
        // if outside corridor, correct 65% of the delta toward target center, clamped to +/- limit.
        float delta = tgtCenter - liveDb;
        const bool outOfBounds = (liveDb < tgtMin || liveDb > tgtMax);
        const float strength = outOfBounds ? 0.65f : 0.25f;
        gains[i] = juce::jlimit(-limit, limit, delta * strength);
    }

    return gains;
}

} // namespace Audio
