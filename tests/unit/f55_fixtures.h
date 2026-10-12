/*
==============================================================================
    F55 fixtures: pack files in memory, a temp install home, and an 8-bar song.

    The song is built here by hand -- chords C - Am - F - G twice on "Keys"
    (one four-note chord per bar) under an original melody on "Lead" -- and is
    the same music as the packs' demo_input.json, written independently of it.
    Hand-annotated facts (chord pitch classes per bar, the lowest melody note
    sounding at each beat) are what the tests compare the packs against.
==============================================================================
*/
#pragma once
#include <packs/StylePack.h>
#include <packs/StylePackStore.h>
#include <engine/LoopContentDetector.h>
#include <state/StateModels.h>
#include <shadow/ShadowState.h>
#include <juce_cryptography/juce_cryptography.h>
#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace F55Fixtures {
using namespace MusiqueBox;

inline juce::File shippedPacks() { return LoopContentDetector::assetsDirectory().getChildFile("packs"); }

inline PackFiles readFolder(const juce::File& folder) {
    PackFiles files;
    for (const auto& f : folder.findChildFiles(juce::File::findFiles, false)) {
        juce::MemoryBlock bytes; f.loadFileAsData(bytes);
        files[f.getFileName().toStdString()] = bytes;
    }
    return files;
}

inline juce::var packJson(const PackFiles& files) { return juce::JSON::parse(files.at("pack.json").toString()); }

inline void setPackJson(PackFiles& files, const juce::var& root) {
    const auto text = juce::JSON::toString(root, false);
    files["pack.json"] = juce::MemoryBlock(text.toRawUTF8(), text.getNumBytesAsUTF8());
}

inline std::string sha(const juce::MemoryBlock& b) { return juce::SHA256(b.getData(), b.getSize()).toHexString().toStdString(); }

/** Re-lists every non-pack.json file with its SHA-256, as an honest author would. */
inline void relist(PackFiles& files) {
    auto root = packJson(files);
    juce::DynamicObject::Ptr listed = new juce::DynamicObject();
    for (const auto& [name, bytes] : files) if (name != "pack.json") listed->setProperty(juce::Identifier(name), juce::String(sha(bytes)));
    root.getDynamicObject()->setProperty("files", juce::var(listed.get()));
    setPackJson(files, root);
}

inline bool anyProblemContains(const std::vector<std::string>& problems, const std::string& words) {
    return std::any_of(problems.begin(), problems.end(), [&](const std::string& p) { return p.find(words) != std::string::npos; });
}

inline void writeFolder(const juce::File& folder, const PackFiles& files) {
    folder.createDirectory();
    for (const auto& [name, bytes] : files) folder.getChildFile(name).replaceWithData(bytes.getData(), bytes.getSize());
}

/** A temp install home for the store; puts the store back on destruction. */
struct PackHome {
    juce::File root = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("ToccoF55_" + juce::Uuid().toString());
    juce::File installed = root.getChildFile("installed");
    PackHome() { installed.createDirectory(); StylePackStore::instance().setRootsForTests(shippedPacks(), installed); }
    ~PackHome() { StylePackStore::instance().setRootsForTests({}, {}); root.deleteRecursively(); }
    int leftovers() const {   // anything in the staging folder after a refused or finished install
        return installed.getChildFile(".staging").findChildFiles(juce::File::findFilesAndDirectories, true).size();
    }
};

// ---- the 8-bar song ---------------------------------------------------------------------

inline const std::vector<std::vector<int>>& chordPitches() {
    static const std::vector<std::vector<int>> c = {{48, 55, 60, 64}, {45, 52, 57, 60}, {41, 48, 53, 57}, {43, 50, 55, 59}};
    return c;
}
/** Pitch classes of the chord in each bar (hand-annotated: C, Am, F, G). */
inline std::set<int> chordClasses(int bar) {
    static const std::vector<std::set<int>> pcs = {{0, 4, 7}, {0, 4, 9}, {0, 5, 9}, {2, 7, 11}};
    return pcs[static_cast<size_t>(bar % 4)];
}

struct MelodyNote { int pitch; double start, length; };
inline const std::vector<MelodyNote>& melody() {
    static const std::vector<MelodyNote> m = [] {
        const std::vector<std::vector<MelodyNote>> bars = {
            {{76, 0, 1.5}, {74, 1.5, 0.5}, {72, 2, 2}}, {{69, 0, 1}, {72, 1, 1}, {76, 2, 2}},
            {{77, 0, 2}, {76, 2, 1}, {72, 3, 1}}, {{74, 0, 3}, {71, 3, 1}},
            {{79, 0, 1}, {76, 1, 1}, {72, 2, 2}}, {{76, 0, 1.5}, {74, 1.5, 0.5}, {72, 2, 1}, {69, 3, 1}},
            {{69, 0, 1}, {72, 1, 1}, {77, 2, 2}}, {{74, 0, 2}, {67, 2, 2}}};
        std::vector<MelodyNote> out;
        for (size_t b = 0; b < bars.size(); ++b) for (auto n : bars[b]) { n.start += 4.0 * static_cast<double>(b); out.push_back(n); }
        return out;
    }();
    return m;
}

/** The lowest melody pitch sounding anywhere in [start, end) -- the "stay below" line. */
inline int lowestMelodyIn(double start, double end) {
    int lowest = 128;
    for (const auto& m : melody()) if (m.start < end - 1e-9 && m.start + m.length > start + 1e-9) lowest = std::min(lowest, m.pitch);
    return lowest;
}

inline ProjectState grooveSong() {
    ProjectState song; song.projectId = "f55_groove"; song.bpm = 120;
    Track keys; keys.id = "trk_keys"; keys.name = "Keys";
    keys.synthWaveShape = 0; keys.synthAttack = 0.002f; keys.synthRelease = 0.01f; keys.synthSustain = 0.8f;
    Region chords; chords.id = "keys_8bars"; chords.name = "C Am F G x2"; chords.startBeat = 0; chords.lengthBeats = 32;
    for (int bar = 0; bar < 8; ++bar) {
        const auto& pitches = chordPitches()[static_cast<size_t>(bar % 4)];
        for (size_t v = 0; v < pitches.size(); ++v)
            chords.midiNotes.push_back({"k" + std::to_string(bar) + "_" + std::to_string(v), pitches[v], bar * 4.0, 4.0, 0.7f});
    }
    keys.regions.push_back(chords);
    Track lead; lead.id = "trk_lead"; lead.name = "Lead";
    Region line; line.id = "lead_8bars"; line.name = "Melody"; line.startBeat = 0; line.lengthBeats = 32;
    int i = 0;
    for (const auto& m : melody()) line.midiNotes.push_back({"m" + std::to_string(i++), m.pitch, m.start, m.length, 0.8f});
    lead.regions.push_back(line);
    song.tracks = {keys, lead};
    song.nextNoteId = 1000;
    ProjectState loaded; std::string error;
    deserializeProject(serializeProject(song, 0.0, false), loaded, &error);
    loaded.selection.clear();
    loaded.selection.selectedTrackIds = {"trk_keys", "trk_lead"};
    loaded.selection.selectedRegionIds = {"keys_8bars", "lead_8bars"};
    return loaded;
}

} // namespace F55Fixtures
