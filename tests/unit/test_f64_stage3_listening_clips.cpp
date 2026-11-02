// F64 stage 3 -- listening clips across the whole shelf, for Sowily's ears.
//
// HIDDEN ([.f64-shelf-clips]); never part of the suite. Writes WAVs outside the repo.
// Run: build/Release/unit_tests.exe "[.f64-shelf-clips]"
//
// WHICH PATCHES: two per family (spec: "at least two distinct patches per family ...
// including a sample selected independently of the patch author"):
//   * the AUTHOR'S pick -- named in tools/f64_content/listening_set.json, with why;
//   * an INDEPENDENT pick -- not chosen by anyone's taste: the family's patches are
//     sorted by a hash of their file name and the first one that is not the author's
//     pick is taken. The rule is fixed here, before anyone has heard a clip.
//
// WHAT EACH CLIP PLAYS (spec: "representative low/mid/high registers and both solo
// and ensemble uses"): a short line low in the patch's range, the same line in the
// middle, then high (solo use), then a held three-note chord in the middle (ensemble
// use). Played through the instrument menu's own command, so the patch's effects and
// measured trim are in it, at the default track (0 dB), NOT normalised -- the clips
// are heard at the level Tocco really plays them. A patch whose instrument does not
// load stops the run: a clip of silence must never be passed off as a sound.

#include <catch2/catch_test_macros.hpp>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_core/juce_core.h>

#include <algorithm>
#include <cstdio>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "engine/OfflineRenderService.h"
#include "state/CommandVocabulary.h"
#include "state/StateModels.h"

using namespace MusiqueBox;

namespace {

constexpr int kRate = 44100;

struct ShelfPatch { std::string stem, name, family; int lowKey{48}, highKey{84}; };

/** The playable range the corpus check measured (its report), so clips stay in it. */
std::map<std::string, std::pair<int, int>> measuredRanges() {
    std::map<std::string, std::pair<int, int>> out;
    const juce::var report = juce::JSON::parse(juce::File::getCurrentWorkingDirectory().getChildFile("tools/f64_content/corpus_report.json"));
    if (const auto* rows = report["patches"].getArray())
        for (const auto& r : *rows)
            out[r["file"].toString().upToLastOccurrenceOf(".json", false, false).toStdString()] =
                {int(r["range_probed"][0]), int(r["range_probed"][1])};
    return out;
}

std::map<std::string, std::vector<ShelfPatch>> patchesByFamily() {
    std::map<std::string, std::vector<ShelfPatch>> out;
    const auto ranges = measuredRanges();
    for (const auto& f : juce::File::getCurrentWorkingDirectory().getChildFile("assets/presets").findChildFiles(juce::File::findFiles, false, "*.json")) {
        const juce::var doc = juce::JSON::parse(f);
        const auto family = doc["family"].toString().toStdString();
        if (family.empty() || doc["type"].toString() == "vst") continue;
        ShelfPatch p{f.getFileNameWithoutExtension().toStdString(), doc["name"].toString().toStdString(), family};
        if (const auto it = ranges.find(p.stem); it != ranges.end()) std::tie(p.lowKey, p.highKey) = it->second;
        out[family].push_back(p);
    }
    return out;
}

/** The independent pick: sorted by a hash of the file name, first that is not the author's. */
ShelfPatch independentPick(std::vector<ShelfPatch> family, const std::string& authorStem) {
    std::sort(family.begin(), family.end(), [](const ShelfPatch& a, const ShelfPatch& b) {
        return juce::String(a.stem).hashCode64() < juce::String(b.stem).hashCode64();
    });
    for (const auto& p : family) if (p.stem != authorStem) return p;
    return family.front();
}

/** Low line, middle line, high line (solo), then a held chord in the middle (ensemble). */
std::vector<MidiNote> phraseFor(const ShelfPatch& p) {
    std::vector<MidiNote> notes;
    const int span = std::max(0, p.highKey - p.lowKey - 7);
    const int roots[] = {p.lowKey + span / 8, p.lowKey + span / 2, p.lowKey + span * 7 / 8};
    const int line[] = {0, 2, 4, 7};
    int n = 0;
    for (int part = 0; part < 3; ++part)
        for (int i = 0; i < 4; ++i)
            notes.push_back({"n" + std::to_string(n++), std::min(p.highKey, roots[part] + line[i]), part * 5.0 + i * 1.0, 0.9, 0.8f});
    for (int step : {0, 4, 7}) notes.push_back({"c" + std::to_string(n++), std::min(p.highKey, roots[1] + step), 15.0, 4.0, 0.8f});
    return notes;
}

void writeWav(const juce::AudioBuffer<float>& audio, const juce::File& file) {
    file.deleteFile();
    std::unique_ptr<juce::FileOutputStream> out(file.createOutputStream());
    REQUIRE(out != nullptr);
    juce::WavAudioFormat wav;
    std::unique_ptr<juce::AudioFormatWriter> writer(wav.createWriterFor(out.release(), kRate, 2, 16, {}, 0));
    REQUIRE(writer != nullptr);
    writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples());
}

juce::AudioBuffer<float> renderClip(const ShelfPatch& p) {
    ProjectState song; song.bpm = 120;
    song.projectFilePath = juce::File::getCurrentWorkingDirectory().getChildFile("song.tocco").getFullPathName().toStdString();
    Track t; t.id = "clip"; t.name = p.name; t.type = TrackType::Midi; song.tracks = {t};
    SetTrackInstrumentCommand choose(nullptr, "clip", p.stem);
    INFO(p.stem << ": " << choose.getErrorMessage());
    REQUIRE(choose.execute(song));
    Region r; r.id = "r"; r.type = RegionType::Midi; r.lengthBeats = 24; r.midiNotes = phraseFor(p);
    song.tracks[0].regions = {r};
    OfflineRenderParams params; params.endBeat = 24.0; params.sampleRate = kRate;
    auto out = OfflineRenderService::renderToBuffer(song, params);
    REQUIRE(out.success);
    INFO(p.stem << ": " << (out.instrumentWarnings.empty() ? "" : out.instrumentWarnings.front()));
    REQUIRE(out.instrumentWarnings.empty());
    return std::move(out.buffer);
}

} // namespace

TEST_CASE("F64 shelf listening clips: two patches per family", "[.f64-shelf-clips]") {
    const auto setFile = juce::File::getCurrentWorkingDirectory().getChildFile("tools/f64_content/listening_set.json");
    const juce::var authorPicks = juce::JSON::parse(setFile);
    REQUIRE(authorPicks["author_picks"].isObject());
    const auto outDir = juce::File::getSpecialLocation(juce::File::userHomeDirectory)
        .getChildFile("OneDrive/Desktop/Tocco F64 - the whole shelf");
    REQUIRE(outDir.createDirectory());
    int n = 0;
    for (const auto& [family, patches] : patchesByFamily()) {
        const auto author = authorPicks["author_picks"][juce::Identifier(family)].toString().toStdString();
        const auto authorPatch = std::find_if(patches.begin(), patches.end(), [&](const ShelfPatch& p) { return p.stem == author; });
        INFO("listening_set.json names '" << author << "' for " << family << ", which is not on the shelf");
        REQUIRE(authorPatch != patches.end());
        for (const auto& [who, p] : {std::make_pair("author pick", *authorPatch), std::make_pair("independent pick", independentPick(patches, author))}) {
            const auto name = juce::String(++n).paddedLeft('0', 2) + " " + juce::String(family) + " - " + p.name + " (" + who + ").wav";
            writeWav(renderClip(p), outDir.getChildFile(name.replaceCharacters("/\\:", "---")));
            std::printf("[F64 shelf clips] %s\n", name.toRawUTF8());
        }
    }
    std::printf("[F64 shelf clips] %d clips in %s\n", n, outDir.getFullPathName().toRawUTF8());
}
