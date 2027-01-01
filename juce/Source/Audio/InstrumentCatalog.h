/*
  ==============================================================================

    InstrumentCatalog.h

    Unified Instant Instrument Catalog (catalog.v1) for Apollo.
    Shares ~/.apollo/instrument_catalog.json atomically with the Python backend.

    Features:
    - Always seeds the 8 built-in Apollo Analog factory presets
    - Hybrid Zero-Copy or Copy-Into-Library folder import
    - Arbitrary-depth recursive discovery for .xpm, .sfz, .sf2, multisamples,
      and audio one-shots
    - Deterministic breadcrumb/metadata classifier (<50ms)
    - Directory mtime + file-count fingerprinting for instant incremental refresh
    - Persistent user overrides (display name, family, role, tags, favorite, pin)
    - Role-aware default instrument routing (User Pin > Apollo Analog / Expansion > GM)

  ==============================================================================
*/

#pragma once

#include <juce_core/juce_core.h>
#include "HybridInstrument.h"
#include <map>
#include <vector>

namespace mmg
{

//==============================================================================
struct CatalogItem
{
    juce::String id;
    juce::String displayName;
    juce::String family;
    juce::String canonicalRole;
    juce::String packName;
    juce::String sourceType;
    juce::String path;
    juce::String pinnedRole;
    juce::StringArray tags;
    bool favorite = false;
    bool userEdited = false;
};

//==============================================================================
struct CatalogSource
{
    juce::String rootPath;
    juce::String packName;
    bool copiedToLibrary = false;
    juce::int64 dirMtimeNs = 0;
    int fileCount = 0;
};

//==============================================================================
struct CatalogUserOverride
{
    juce::String displayName;
    juce::String family;
    juce::String canonicalRole;
    juce::StringArray tags;
    bool favorite = false;
    juce::String pinnedRole;
};

//==============================================================================
struct CatalogClassification
{
    juce::String family;
    juce::String canonicalRole;
    juce::String displayName;
    juce::StringArray tags;
};

//==============================================================================
struct Vst3PluginRecord
{
    juce::String id;
    juce::String displayName;
    juce::String manufacturer;
    juce::String category;
    juce::String fileOrIdentifier;
};

//==============================================================================
class InstrumentCatalog
{
public:
    static constexpr int kSchemaVersion = 1;
    static constexpr const char* kCatalogFormat = "apollo_catalog_v1";

    InstrumentCatalog();
    ~InstrumentCatalog() = default;

    //==========================================================================
    // Standard Paths & Factory Metadata
    //==========================================================================

    /** Default shared catalog JSON path: ~/.apollo/instrument_catalog.json */
    static juce::File getDefaultCatalogFile();

    /** Default managed library folder: ~/.apollo/library */
    static juce::File getDefaultLibraryDir();

    /** Returns the 8 built-in Apollo Analog factory presets. */
    static std::vector<CatalogItem> getBuiltInAnalogPresets();

    /** Returns the 16 built-in Apollo Studio multi-engine presets (sourceType="apollo_studio"). */
    static std::vector<CatalogItem> getBuiltInStudioPresets();

    /** Finds a built-in Apollo Studio preset by exact ID (case-insensitive), or nullptr if not found. */
    static const CatalogItem* findBuiltInStudioPresetById(const juce::String& id);

    /** Returns the 8 built-in Apollo Hybrid multi-layer presets (sourceType="apollo_inst"). */
    static std::vector<CatalogItem> getBuiltInHybridPresets();

    /** Finds a built-in Apollo Hybrid preset by exact ID (case-insensitive), or nullptr if not found. */
    static const CatalogItem* findBuiltInHybridPresetById(const juce::String& id);

    /** Discovers and indexes user-created ~/.apollo/instruments/*.apollo_inst patches. */
    int refreshUserHybridInstruments(const juce::File& userDir = HybridInstrumentPatch::getDefaultInstrumentsDir());

    /** Upserts a saved user .apollo_inst patch into the catalog immediately. */
    bool registerUserHybridPatch(const HybridInstrumentPatch& patch, const juce::File& patchFile);

    /** Returns canonical family names in UI display order. */
    static juce::StringArray getCanonicalFamilies();

    /** Deterministic breadcrumb + filename + optional XPM Program type classifier. */
    static CatalogClassification classifyAsset(const juce::File& assetPath,
                                               const juce::File& rootFolder,
                                               const juce::String& xpmProgramType = {});

    //==========================================================================
    // Persistence (catalog.v1 JSON)
    //==========================================================================

    /** Loads catalog JSON from disk (<5ms), seeds built-in presets, applies overrides. */
    bool loadFromDisk(const juce::File& file = getDefaultCatalogFile());

    /** Atomically writes catalog JSON (temp file + replace) to disk. */
    bool saveToDisk(const juce::File& file = getDefaultCatalogFile()) const;

    /** Clears imported sources/overrides and re-seeds built-in presets. */
    void clear();

    //==========================================================================
    // Hybrid Import & Incremental Refresh
    //==========================================================================

    /**
        Imports a pack or sample folder into the catalog.
        Zero-Copy by default; when copyIntoLibrary is true, copies pack into
        libraryRoot / packName before indexing.
        Returns the number of catalog items indexed from this source folder.
    */
    int importSourceFolder(const juce::File& folder,
                           bool copyIntoLibrary = false,
                           const juce::File& libraryRoot = getDefaultLibraryDir());

    /**
        Checks mtime + file-count fingerprints for all registered sources.
        Skips unchanged roots completely; re-indexes only modified roots and
        re-applies user overrides.
        Returns the number of source roots that were re-indexed.
    */
    int refreshChangedSourcesOnly();

    //==========================================================================
    // Native VST3 Plugin Integration
    //==========================================================================

    /**
        Replaces stale sourceType == "vst3" entries with the freshly scanned
        VST3 instrument list while preserving all user_overrides (Favorite,
        Pin-to-Role, Re-Tag) on matching IDs.
        Returns the number of VST3 instruments stored in the catalog.
    */
    int upsertVst3Plugins(const std::vector<Vst3PluginRecord>& plugins);

    //==========================================================================
    // Persistent User Overrides
    //==========================================================================

    /** Saves and immediately applies a persistent user override for an item. */
    void setUserOverride(const juce::String& instrumentId,
                         const juce::String& family,
                         const juce::String& canonicalRole,
                         const juce::String& displayName,
                         const juce::StringArray& tags,
                         bool favorite,
                         const juce::String& pinnedRole);

    /** Removes any user override for the given instrument ID. */
    void clearUserOverride(const juce::String& instrumentId);

    //==========================================================================
    // Query & Role-Aware Default Routing
    //==========================================================================

    /** Searches items by query text and optional family filter ("", "All", "Analog", "Studio", "VST3", or family). */
    std::vector<CatalogItem> search(const juce::String& query,
                                    const juce::String& familyFilter = {}) const;

    /** Returns all items matching a family ("All", "Analog", "VST3", or canonical family name). */
    std::vector<CatalogItem> getItemsByFamily(const juce::String& family) const;

    /** Returns all catalog items with sourceType == "vst3". */
    std::vector<CatalogItem> getVst3Instruments() const;

    /** Finds an item by exact ID, or nullptr if not present. */
    const CatalogItem* findById(const juce::String& id) const;

    /**
        Returns true when the catalog item is playable on disk right now:
        - apollo_analog / apollo_studio / vst3: always true
        - xpm: file exists and XML has >= 1 active <Layer> whose <SampleFile>
          or <SampleName> resolves to an existing audio file (checking XPM dir,
          Samples/ subfolder, or parent dir)
        - sfz: file exists and has >= 1 sample= opcode resolving to an existing
          audio file relative to the SFZ dir (honoring default_path=)
        - sf2 / audio / multisample_folder: path exists on disk and is non-empty
    */
    static bool isItemPlayable(const CatalogItem& item);

    /**
        Resolves the best default instrument ID for a track role/name and optional genre:
        Priority 1: User-pinned item matching role/family
        Priority 2: Curated Apollo Analog preset for Synth Lead / Synth Bass / Pad / Synth Brass,
                    or indexed Expansion/SFZ for Drums / Keys (with strict sub-role conflict guard)
        Priority 3: Empty string (caller falls back to GM SF2)
        When requirePlayable is true, candidates where !isItemPlayable(item) are skipped.
    */
    juce::String resolveDefaultForRole(const juce::String& roleOrTrackName,
                                       const juce::String& genre = {},
                                       bool requirePlayable = false) const;

    //==========================================================================
    // Read-Only Accessors
    //==========================================================================

    const std::vector<CatalogItem>& getAllItems() const { return items; }
    const std::vector<CatalogSource>& getSources() const { return sources; }
    const std::map<juce::String, CatalogUserOverride>& getUserOverrides() const { return userOverrides; }
    double getUpdatedAt() const { return updatedAt; }

private:
    struct DirFingerprint
    {
        juce::int64 maxMtimeNs = 0;
        int fileCount = 0;
    };

    void ensureBuiltInPresetsSeeded();
    void applyAllUserOverrides();
    void applyOverrideToItem(CatalogItem& item, const CatalogUserOverride& ov) const;
    void rebuildIndex();

    int indexSourceRootInPlace(const juce::File& effectiveRoot,
                               const juce::String& packName,
                               bool copiedToLibrary);

    static bool shouldSkipDir(const juce::String& dirName);
    static bool isAudioExtension(const juce::File& file);
    static bool isNoteNamedAudioStem(const juce::String& stem);
    static juce::String normalizePathKey(const juce::String& pathStr);
    static juce::String toForwardSlashPath(const juce::File& file);
    static juce::String sanitizeSlug(const juce::String& text);
    static juce::String makeStableItemId(const juce::String& sourceType,
                                         const juce::String& packName,
                                         const juce::String& relativePath);
    static juce::String readXpmProgramTypeFast(const juce::File& xpmFile);
    static DirFingerprint computeDirectoryFingerprint(const juce::File& rootDir, int maxDepth = 16);
    static bool copyDirectoryRecursive(const juce::File& srcDir, const juce::File& dstDir, int depth = 0);
    static juce::String cleanDisplayNameFromRaw(const juce::String& rawName);
    static juce::String normalizeFamilyName(const juce::String& family);
    static CatalogClassification classifyVst3Plugin(const Vst3PluginRecord& plugin);

    std::vector<CatalogSource> sources;
    std::vector<CatalogItem> items;
    std::map<juce::String, CatalogUserOverride> userOverrides;
    std::map<juce::String, size_t> itemIndexById;
    double updatedAt = 0.0;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(InstrumentCatalog)
};

} // namespace mmg
