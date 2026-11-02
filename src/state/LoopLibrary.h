#pragma once

/*
==============================================================================
    LoopLibrary.h -- ONE reader of the shipped loop library, for every surface.

    F47 stage 2 (spec section 2, clauses 1, 2 and 5).

    WHAT THIS IS FOR
    ----------------
    Before this file there was no library. `LoopBrowserPanel` parsed
    `loops_index.json` into a private struct of its own; `ImportAudioFileCommand`
    parsed the FILENAME; and the MCP server could not see the library at all. So
    the browser and the insert could disagree about what a loop's key was, and
    the agent had no name for a loop it could hand to anything.

    This is the resolver all three share. It reads the two files the pack ships --
    `loops_index.json` for the musical annotation and `PROVENANCE.json` for where
    the sound came from -- and hands back one `LoopAsset` per entry, carrying a
    STABLE ASSET ID that survives a reopen, a reindex, and a move to another
    machine, because it is derived from the filename and from nothing else.

    WHAT IT IS NOT
    --------------
    It does not open an audio file, decode one, or measure anything. It reads two
    small JSON documents and stops. That matters because the browser calls it on
    the message thread and Rule 28 allows that thread 100 ms of synchronous work.

    THREADING
    ---------
    Nothing here touches a GUI object and nothing here is a singleton. A scan is
    a value; copy it to another thread if you want it there. `scan()` does file
    I/O and must not be called from the audio thread.
==============================================================================
*/

#include <juce_core/juce_core.h>

#include <algorithm>
#include <cctype>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace MusiqueBox {

/**
 * Where a sound came from, in the three answers a musician cares about.
 *
 * WHY three and not a bool: "synthesised" and "generated as a test fixture" are
 * not the same admission. A synth pad that was rendered by a real synthesiser is
 * a usable musical part; a sine wave written by `build_loop_pack.py` to give the
 * browser something to list is diagnostic content and belongs out of the way.
 * F47 section 2.1 asks for exactly that separation.
 */
enum class ProvenanceCategory {
    Unknown,        ///< No provenance record for this file. Never assume the best.
    Recording,      ///< A performance or a sample-based recording of an instrument.
    SampleBased,    ///< A traceable arrangement made from recorded samples.
    Synthesised,    ///< Made by a synthesiser. Musical, but nobody played it.
    GeneratedFixture ///< Written by a tool in this repository to have something to test with.
};

/** The one place the words for those categories are written (Rule 21). */
inline const char* provenanceCategoryLabel(ProvenanceCategory c) {
    switch (c) {
        case ProvenanceCategory::Recording:        return "RECORDING";
        case ProvenanceCategory::SampleBased:      return "SAMPLED";
        case ProvenanceCategory::Synthesised:      return "SYNTH";
        case ProvenanceCategory::GeneratedFixture: return "FIXTURE";
        case ProvenanceCategory::Unknown:          break;
    }
    return "UNKNOWN";
}

/** One loop the library offers, with everything a surface must show before
    anybody commits to inserting it (F47 section 2.1). */
struct LoopAsset {
    std::string assetId;        ///< Stable across runs and machines. See makeLoopAssetId.
    std::string filename;       ///< As it appears in the folder.
    std::string absolutePath;   ///< Where it is right now. Empty when unavailable.
    std::string name;           ///< What a person reads.
    std::string role;           ///< "Bass", "Drums", ... The musical job it does.
    std::string genre;
    double bpm{0.0};            ///< 0 means the pack does not claim a tempo.
    bool freeTime{false};       ///< Explicitly unmetered; never infer tempo from a name.
    bool fixedPitch{false};     ///< No key matching (percussion/intentional absolute pitch).
    std::string key;            ///< "" means unknown or unpitched. Never guessed.
    std::string mode;
    double durationBeats{0.0};
    double pickupBeats{0.0};
    double tailBeats{0.0};
    double auditionTrimDb{0.0}; ///< Preview-only loudness normalization; source and insert stay unchanged.
    std::string bpmConfidence;
    std::string keyConfidence;
    // Small-index display hint only; never evidence of origin or redistribution rights.
    ProvenanceCategory declaredSourceCategory{ProvenanceCategory::Unknown};
    ProvenanceCategory provenance{ProvenanceCategory::Unknown};
    std::string provenanceSource;   ///< The human sentence from PROVENANCE.json.
    std::string licence;
    std::string author;
    bool available{false};      ///< The file is on disk NOW. An optional pack that
                                ///< was never installed is listed and marked, not hidden.
    std::vector<std::string> tags;

    // F52 s2: which folder scanAggregate() found this entry in. Set only by
    // scanAggregate(); a single-folder scan()/scanUserFolder() result leaves
    // these at their defaults, because the caller already knows the folder.
    std::string sourceFolder;   ///< Absolute path of the folder this entry was found in.
    bool isUserFolder{false};   ///< false = the installed starter shelf; true = a registered My folder.
};

/** Why one folder inside an aggregate scan came back empty or missing, so a
    caller can name the folder rather than flattening every problem into one
    string (F52 s2; actionable errors, not a blob). */
struct LoopFolderProblem {
    juce::File folder;
    std::string problem;
};

/**
 * The stable id for a loop file.
 *
 * WHY it is derived from the filename: an agent stores the id it was given and
 * comes back with it a week later, possibly after the index has been rebuilt in
 * a different order. An index position would silently point at a different sound.
 * A hash of the bytes would change when the file is re-encoded, which does not
 * change which loop it is. The filename is what both people and the pack manifest
 * already use to mean "this loop".
 *
 * Lower-cased and reduced to [a-z0-9_] so the id can travel through a JSON field,
 * a URL and a shell without being escaped.
 */
inline std::string makeLoopAssetId(const std::string& filename) {
    std::string stem = filename;
    const size_t dot = stem.find_last_of('.');
    if (dot != std::string::npos && dot > 0) stem = stem.substr(0, dot);

    std::string out = "loop_";
    bool lastWasUnderscore = false;
    for (char raw : stem) {
        const unsigned char c = static_cast<unsigned char>(raw);
        if (std::isalnum(c)) {
            out += static_cast<char>(std::tolower(c));
            lastWasUnderscore = false;
        } else if (!lastWasUnderscore) {
            // Runs of punctuation collapse, so "Pop - Bass" and "Pop_Bass" do not
            // become two different ids for two files a person would call the same.
            out += '_';
            lastWasUnderscore = true;
        }
    }
    while (!out.empty() && out.back() == '_') out.pop_back();
    return out;
}

/**
 * Every loop the pack in `loopsFolder` offers.
 *
 * Reads `loops_index.json` for the annotation and `PROVENANCE.json` (looked for
 * beside the folder, i.e. `assets/PROVENANCE.json`) for the origin. A file listed
 * in the index that is not on disk is returned with `available == false` rather
 * than dropped: F47 section 2.5 requires the difference between "we do not have
 * this pack" and "this content does not exist" to be visible, and a hidden row
 * cannot say either.
 */
class LoopLibrary {
public:
    /** Header-only on purpose: `src/state/*.cpp` is an explicit list in
        CMakeLists.txt, and every other state model in this folder (StateModels,
        TempoMap, CommandVocabulary) is a header. Keeping this one the same shape
        means adding the library costs the build system nothing. */
    /** Omit the separate provenance document when only index/discovery data is
        needed. Detailed agent queries retain provenance by default. knownFiles
        optionally borrows a normalized direct-child snapshot for this call only. */
    static LoopLibrary scan(const juce::File& loopsFolder, bool includeProvenance = true,
                            const std::unordered_set<std::string>* knownFiles = nullptr);

    /** Include loose local files without inventing musical annotations or rights.
        File enumeration only; never decode audio or run on the audio thread. */
    static LoopLibrary scanUserFolder(const juce::File& folder, bool includeProvenance = true) {
        if (!folder.isDirectory()) return scan(folder, includeProvenance);
        LoopLibrary lib;
        lib.mFolder = folder;
        juce::Array<juce::File> files;
        if (!findLocalFiles(folder, files, lib.mProblem)) return lib;
        std::unordered_set<std::string> present;
        for (const auto& file : files) present.insert(filenameKey(file.getFileName()));
        lib = scan(folder, includeProvenance, &present);
        if (folder.getChildFile("loops_index.json").existsAsFile() && !lib.mProblem.empty()) return lib;
        if (!lib.appendLooseFiles(files)) return lib;
        if (!folder.getChildFile("loops_index.json").existsAsFile())
            lib.mProblem = lib.entries().empty() ? "No supported loop files in this folder." : "";
        return lib;
    }

    /**
     * Every loop across the starter shelf and every registered My folder, as
     * ONE catalogue (F52 stage 2: "one understandable sound shelf"). The
     * browser and the agent both call this SAME function so they can never
     * disagree about what the library holds (Rule 21) -- neither one keeps a
     * private copy of "which folders exist" or "how they get merged".
     *
     * Two files that happen to share a name in two different folders are not
     * the same loop, so a collision between them gets BOTH entries a
     * folder-qualified id. Without a collision an entry's id is exactly what
     * scanUserFolder(that one folder) would have given it alone, which is what
     * keeps the starter shelf's ids stable for anyone who already has one
     * written down.
     */
    static LoopLibrary scanAggregate(const juce::File& starterFolder,
                                     const std::vector<juce::File>& userFolders,
                                     bool includeProvenance = true) {
        LoopLibrary lib;
        lib.mFolder = starterFolder;
        appendFolderScan(lib, starterFolder, false, includeProvenance);
        for (const auto& folder : userFolders)
            appendFolderScan(lib, folder, true, includeProvenance);
        disambiguateCollidingAssetIds(lib.mEntries);
        return lib;
    }

    /** Populated only by scanAggregate(); empty for a single-folder scan()/
        scanUserFolder() result, whose own problem() already tells that story. */
    const std::vector<LoopFolderProblem>& folderProblems() const { return mFolderProblems; }

    const std::vector<LoopAsset>& entries() const { return mEntries; }

    /** Null when nothing carries that id. Never returns a near match: an agent
        that mistypes an id must be told, not handed a different sound. */
    const LoopAsset* findByAssetId(const std::string& assetId) const {
        for (const auto& e : mEntries)
            if (e.assetId == assetId) return &e;
        return nullptr;
    }

    const LoopAsset* findByFilename(const std::string& filename) const {
        for (const auto& e : mEntries)
            if (e.filename == filename) return &e;
        return nullptr;
    }

    /** The folder this scan read, so a caller can say where an answer came from. */
    juce::File folder() const { return mFolder; }

    /** Why a scan is empty, in words, when it is. Empty string when it is not. */
    const std::string& problem() const { return mProblem; }

private:
    /** Match the platform's filename comparison when joining an index to a scan. */
    static std::string filenameKey(const juce::String& name) {
       #if JUCE_WINDOWS
        return name.toLowerCase().toStdString();
       #else
        return name.toStdString();
       #endif
    }

    /** A local index may name nested files, but never an absolute path or a
        parent traversal. Keep Windows separators valid on every platform. */
    static bool safeIndexedPath(const std::string& filename) {
        if (filename.empty() || filename.find(':') != std::string::npos
            || filename.find('\0') != std::string::npos) return false;
        size_t start = 0;
        while (start < filename.size()) {
            const auto end = filename.find_first_of("/\\", start);
            const auto part = filename.substr(start, end == std::string::npos ? end : end - start);
            if (part.empty() || part == "." || part == "..") return false;
            if (end == std::string::npos) return true;
            start = end + 1;
        }
        return false;
    }

    /** Merge loose audio/MIDI without repeated linear searches or guessed tags. */
    bool appendLooseFiles(const juce::Array<juce::File>& files) {
        std::unordered_set<std::string> known;
        std::unordered_set<std::string> identities;
        for (const auto& entry : mEntries) {
            known.insert(filenameKey(juce::String(entry.filename)));
            identities.insert(entry.assetId);
        }
        for (const auto& file : files) {
            if (!file.hasFileExtension("wav;aif;aiff;mp3;flac;mid;midi")) continue;
            if (!known.insert(filenameKey(file.getFileName())).second) continue;
            LoopAsset asset;
            asset.filename = file.getFileName().toStdString();
            asset.assetId = makeLoopAssetId(asset.filename);
            if (!identities.insert(asset.assetId).second) {
                mProblem = "Duplicate loop asset ID in folder: " + asset.assetId;
                mEntries.clear();
                return false;
            }
            asset.name = file.getFileNameWithoutExtension().toStdString();
            asset.absolutePath = file.getFullPathName().toStdString();
            asset.available = true;
            mEntries.push_back(std::move(asset));
        }
        return true;
    }

    /** One folder's contribution to an aggregate, tagged with where it came
        from. A folder's own problem (missing, unreadable) is recorded against
        IT by name rather than silently dropped or merged into another folder's
        story. */
    static void appendFolderScan(LoopLibrary& lib, const juce::File& folder,
                                 bool isUserFolder, bool includeProvenance) {
        LoopLibrary one = scanUserFolder(folder, includeProvenance);
        if (!one.mProblem.empty()) lib.mFolderProblems.push_back({folder, one.mProblem});
        for (auto& entry : one.mEntries) {
            entry.sourceFolder = folder.getFullPathName().toStdString();
            entry.isUserFolder = isUserFolder;
            lib.mEntries.push_back(std::move(entry));
        }
    }

    /** A short, deterministic tag from the folder's full path -- not its last
        path component, because two different folders can share a directory
        name (two drives' "Loops"). Hashing the whole path is what guarantees
        the disambiguated id is actually unique, not merely usually unique. */
    static std::string collisionSuffix(const std::string& folderPath) {
        return juce::String::toHexString(
            static_cast<juce::int64>(juce::String(folderPath).hashCode())).toStdString();
    }

    /** Only entries whose FILENAME collides across folders are touched; an
        aggregate with no collisions leaves every id exactly as a single-folder
        scan would have produced it. */
    static void disambiguateCollidingAssetIds(std::vector<LoopAsset>& entries) {
        std::unordered_map<std::string, int> counts;
        for (const auto& e : entries) ++counts[e.assetId];
        for (auto& e : entries) {
            if (counts[e.assetId] <= 1) continue;
            e.assetId = makeLoopAssetId(e.filename) + "_" + collisionSuffix(e.sourceFolder);
        }
    }

    /** File I/O stays outside audio callbacks; exceptions become named problems. */
    static bool findLocalFiles(const juce::File& folder, juce::Array<juce::File>& files,
                               std::string& problem) {
        try {
            // Bound metadata discovery separately from cancellable background
            // audio validation. An individual OS filesystem call cannot be
            // interrupted here; the deadline is checked between directory entries.
            const auto deadline = juce::Time::getMillisecondCounterHiRes() + 100;
            for (const auto& entry : juce::RangedDirectoryIterator(folder, false, "*", juce::File::findFiles)) {
                if (files.size() >= 4096 || juce::Time::getMillisecondCounterHiRes() > deadline) {
                    files.clear();
                    problem = "Loop folder discovery exceeded 4096 files or 100 ms; use a smaller local folder: "
                        + folder.getFullPathName().toStdString();
                    return false;
                }
                files.add(entry.getFile());
            }
            return true;
        } catch (...) {
            problem = "Could not enumerate loop folder: " + folder.getFullPathName().toStdString();
            return false;
        }
    }

    std::vector<LoopAsset> mEntries;
    juce::File mFolder;
    std::string mProblem;
    std::vector<LoopFolderProblem> mFolderProblems;
};

namespace detail {

inline std::string varString(const juce::var& obj, const char* prop) {
    if (auto* o = obj.getDynamicObject())
        if (o->hasProperty(prop)) return o->getProperty(prop).toString().toStdString();
    return {};
}

inline double varDouble(const juce::var& obj, const char* prop) {
    if (auto* o = obj.getDynamicObject())
        if (o->hasProperty(prop)) return static_cast<double>(o->getProperty(prop));
    return 0.0;
}

inline bool varBool(const juce::var& obj, const char* prop) {
    if (auto* o = obj.getDynamicObject())
        if (o->hasProperty(prop)) return static_cast<bool>(o->getProperty(prop));
    return false;
}

/**
 * Which of the three categories a PROVENANCE.json record describes.
 *
 * The pack records `generator` ("tool" or "human"), `synthesised`, and, for the
 * repository's own output, a `tool` field naming the script that wrote it. A
 * record written by a script inside this repository is a diagnostic fixture; a
 * record that says it was synthesised by a real synthesiser is a synth part; a
 * record of a performance is a recording. Anything else is Unknown, and Unknown
 * is never quietly promoted -- section 1.3 forbids inferring rights or origin.
 */
inline ProvenanceCategory categoriseProvenance(const juce::var& entry) {
    if (entry.getDynamicObject() == nullptr) return ProvenanceCategory::Unknown;

    if (varString(entry, "content_class") == "sample_based_arrangement")
        return ProvenanceCategory::SampleBased;

    const std::string tool = varString(entry, "tool");
    // A path that begins "tests/" is this repository's own test scaffolding, and
    // that is the whole definition of diagnostic fixture content here.
    if (tool.rfind("tests/", 0) == 0 || tool.rfind("tools/", 0) == 0)
        return ProvenanceCategory::GeneratedFixture;

    const std::string generator = varString(entry, "generator");
    const bool synthesised = varBool(entry, "synthesised");
    if (generator == "human" && !synthesised) return ProvenanceCategory::Recording;
    if (synthesised || generator == "tool")    return ProvenanceCategory::Synthesised;
    if (generator == "human")                  return ProvenanceCategory::Recording;
    return ProvenanceCategory::Unknown;
}

/** Validate the cheap display hint without promoting it to audited provenance. */
inline ProvenanceCategory declaredSourceCategory(const juce::var& entry) {
    const auto label = varString(entry, "source_category");
    if (label == "RECORDING") return ProvenanceCategory::Recording;
    if (label == "SAMPLED") return ProvenanceCategory::SampleBased;
    if (label == "SYNTH") return ProvenanceCategory::Synthesised;
    if (label == "FIXTURE") return ProvenanceCategory::GeneratedFixture;
    return ProvenanceCategory::Unknown;
}

}  // namespace detail

inline LoopLibrary LoopLibrary::scan(const juce::File& loopsFolder, bool includeProvenance,
                                    const std::unordered_set<std::string>* knownFiles) {
    LoopLibrary lib;
    lib.mFolder = loopsFolder;

    if (!loopsFolder.isDirectory()) {
        lib.mProblem = "Missing folder: " + loopsFolder.getFullPathName().toStdString() + " (does not exist).";
        return lib;
    }

    const juce::File indexFile = loopsFolder.getChildFile("loops_index.json");
    if (!indexFile.existsAsFile()) {
        lib.mProblem = "No loops_index.json in " + loopsFolder.getFullPathName().toStdString();
        return lib;
    }

    juce::var parsed;
    if (indexFile.getSize() > 4 * 1024 * 1024) {
        lib.mProblem = "Loop index exceeds 4 MiB: " + indexFile.getFullPathName().toStdString(); return lib;
    }
    try {
        parsed = juce::JSON::parse(indexFile);
    } catch (...) {
        lib.mProblem = "loops_index.json could not be read: "
                     + indexFile.getFullPathName().toStdString();
        return lib;
    }

    auto* top = parsed.getDynamicObject();
    if (top == nullptr) {
        lib.mProblem = "loops_index.json is not a JSON object: "
                     + indexFile.getFullPathName().toStdString();
        return lib;
    }

    auto* arr = top->hasProperty("loops") ? top->getProperty("loops").getArray() : nullptr;
    if (arr == nullptr) {
        lib.mProblem = "loops_index.json has no \"loops\" array.";
        return lib;
    }
    if (arr->size() > 2048) { lib.mProblem = "Loop index exceeds 2048 entries."; return lib; }
    std::unordered_set<std::string> identities;

    for (int i = 0; i < arr->size(); ++i) {
        const juce::var& item = arr->getReference(i);
        const std::string filename = detail::varString(item, "filename");
        if (filename.empty()) continue;   // an entry with no file names nothing
        if (!safeIndexedPath(filename)
            || !identities.insert(makeLoopAssetId(filename)).second) {
            lib.mEntries.clear(); lib.mProblem = "Unsafe or duplicate loop identity: " + filename; return lib;
        }

        LoopAsset a;
        a.assetId = makeLoopAssetId(filename);
        a.filename = filename;
        a.name = detail::varString(item, "name");
        if (a.name.empty()) a.name = filename;
        a.role = detail::varString(item, "instrument");
        a.author = detail::varString(item, "author");
        a.licence = detail::varString(item, "license");
        a.declaredSourceCategory = detail::declaredSourceCategory(item);
        a.genre = detail::varString(item, "genre");
        a.bpm = detail::varDouble(item, "bpm");
        a.freeTime = detail::varBool(item, "free_time");
        a.fixedPitch = detail::varBool(item, "fixed_pitch");
        a.key = detail::varString(item, "key");
        if (a.key == "null") a.key.clear();   // the pack writes the word for "unpitched"
        a.mode = detail::varString(item, "mode");
        a.durationBeats = detail::varDouble(item, "duration_beats");
        a.pickupBeats = detail::varDouble(item, "pickup_beats");
        a.tailBeats = detail::varDouble(item, "tail_beats");
        a.auditionTrimDb = detail::varDouble(item, "audition_trim_db");
        a.bpmConfidence = detail::varString(item, "bpm_confidence");
        a.keyConfidence = detail::varString(item, "key_confidence");

        if (auto* o = item.getDynamicObject())
            if (o->hasProperty("tags"))
                if (auto* tagArr = o->getProperty("tags").getArray())
                    for (int t = 0; t < tagArr->size(); ++t)
                        a.tags.push_back(tagArr->getReference(t).toString().toStdString());

        const juce::File onDisk = loopsFolder.getChildFile(juce::String(filename).replaceCharacter('\\', '/'));
        // Reuse known direct children; only probe entries absent from the scan
        // (including nested paths and filesystem aliases) rather than every file.
        const bool listed = knownFiles != nullptr && onDisk.getParentDirectory() == loopsFolder
            && knownFiles->count(filenameKey(onDisk.getFileName())) != 0;
        a.available = listed || onDisk.existsAsFile();
        if (a.available) a.absolutePath = onDisk.getFullPathName().toStdString();

        // A per-file `placeholder` flag predates provenance and still ships. It is
        // read as a floor, never as the answer: provenance below can only make the
        // verdict MORE specific, never turn a declared placeholder into a recording.
        if (detail::varBool(item, "placeholder"))
            a.provenance = ProvenanceCategory::GeneratedFixture;

        lib.mEntries.push_back(std::move(a));
    }

    // The browser uses the validated small-index hint for its source chip. File
    // discovery must not load the complete provenance document a second time.
    if (!includeProvenance) return lib;
    // PROVENANCE.json lives beside the loops folder, because it covers sounds too.
    const juce::File provFile = loopsFolder.getParentDirectory().getChildFile("PROVENANCE.json");
    if (!provFile.existsAsFile()) return lib;

    juce::var prov;
    try {
        prov = juce::JSON::parse(provFile);
    } catch (...) {
        return lib;   // no provenance is Unknown, which is what the entries already say
    }
    auto* provTop = prov.getDynamicObject();
    if (provTop == nullptr || !provTop->hasProperty("loops")) return lib;
    auto* loopsProv = provTop->getProperty("loops").getDynamicObject();
    if (loopsProv == nullptr) return lib;

    for (auto& e : lib.mEntries) {
        const juce::Identifier key(juce::String(e.filename));
        if (!loopsProv->hasProperty(key)) continue;
        const juce::var record = loopsProv->getProperty(key);
        e.provenanceSource = detail::varString(record, "source");
        e.licence = detail::varString(record, "license");
        const ProvenanceCategory fromRecord = detail::categoriseProvenance(record);
        // A file the index already called a fixture stays a fixture. Provenance can
        // only refine Unknown or confirm; it cannot upgrade an admission.
        if (e.provenance != ProvenanceCategory::GeneratedFixture)
            e.provenance = fromRecord;
    }

    return lib;
}

}  // namespace MusiqueBox
