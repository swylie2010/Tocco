/**
 * StylePackStore — F55: where style packs live, and the only code that installs
 * or removes one.
 *
 * Two homes: packs that ship with Tocco (read-only, `assets/packs/<folder>/`) and
 * packs a person installs (`<app data>/StylePacks/<id>@<version>/`).
 *
 * Installing (from a folder or a .zip) reads the files into memory under hard
 * limits, runs the whole validator (schema, hashes, executable payloads, recipe
 * graph, dependencies and cycles, sounds Tocco has, the pack's own demonstration),
 * writes the files into `StylePacks/.staging/`, re-reads them, and only then
 * renames the folder into place. A refused install leaves nothing behind.
 *
 * Removing deletes only an installed pack's folder. Songs keep every note kept
 * from it and the record of which pack/version/hash made them.
 *
 * Threading: message thread only (small files, no audio-thread contact).
 */
#pragma once
#include <packs/StylePack.h>
#include <memory>
#include <string>
#include <vector>

namespace MusiqueBox {

struct PackStoreResult {
    juce::var data;
    std::string error;
    std::vector<std::string> problems;   // every validator finding, for authors
    explicit operator bool() const { return error.empty(); }
};

class StylePackStore {
public:
    static StylePackStore& instance();

    /** Re-reads both homes. A pack that no longer validates is listed in loadProblems(), not used. */
    void refresh();
    std::vector<const StylePack*> all();
    const StylePack* find(const std::string& id);
    const std::vector<std::string>& loadProblems() { ensureLoaded(); return mLoadProblems; }

    /** Runs every check without installing. */
    PackStoreResult check(const juce::File& source);
    PackStoreResult install(const juce::File& source);
    PackStoreResult remove(const std::string& id);

    /** One pack as JSON: identity, licence, sounds, roles, parameters, alternatives, guidance (as data). */
    static juce::var describe(const StylePack& pack, bool withGuidance);

    juce::File shippedRoot() const;
    juce::File installRoot() const;
    /** Tests point both homes at their own folders. Empty File = the normal place. */
    void setRootsForTests(const juce::File& shipped, const juce::File& installed);
    std::vector<std::string> knownSounds() const;

private:
    void ensureLoaded() { if (!mLoaded) refresh(); }
    PackStoreResult validateFiles(const PackFiles& files, std::unique_ptr<StylePack>& out);
    bool dependencyProblems(const StylePack& pack, std::vector<std::string>& problems);

    std::vector<std::unique_ptr<StylePack>> mPacks;
    std::vector<std::string> mLoadProblems;
    juce::File mShippedOverride, mInstalledOverride;
    bool mLoaded{false};
};

/** Reads a pack folder or .zip under the install limits (no size, count, ratio, path or link surprises). */
bool readPackSource(const juce::File& source, PackFiles& files, std::string& error);

} // namespace MusiqueBox
