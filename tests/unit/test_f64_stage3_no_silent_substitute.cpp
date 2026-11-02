/** F64 stage 3 -- a broken instrument is never quietly replaced by another sound.
 *
 * WHY (found 2026-10-12, F64 notes section 6): both FSBS electric guitars were too
 * big for the player's memory budget. The load failed, the track played Tocco's
 * fallback synth instead, and the offline render still said "success" -- two
 * "guitar" listening clips were byte-identical fallback synth. Only a log line knew.
 * The same happened to any key outside a sampled instrument's recorded range: it
 * played a sine wave. Spec F64 stage 3: "Broken SFZ references, deleted optional
 * packs and failed preview jobs cannot substitute another sound silently."
 *
 * So: a track whose instrument file cannot be loaded plays NOTHING, the render says
 * why (OfflineRenderResult::instrumentWarnings), and a preview of such a patch fails
 * with that reason. A key no recording answers is silent, as on any sampler.
 *
 * Also here: the shelf's instruments resolve to the same files from a song saved
 * somewhere else entirely (archive reopen / new install: the installed copy next to
 * the program), byte for byte.
 *
 * Cost: three short offline renders, a temp folder, one small pack written under
 * assets/sounds and removed again; one pass over the shipped preset texts.
 */
#include <catch2/catch_test_macros.hpp>
#include <engine/InstrumentAudition.h>
#include <engine/OfflineRenderService.h>
#include <state/PathUtils.h>
#include <state/StateModels.h>
#include <juce_core/juce_core.h>

using namespace MusiqueBox;

namespace {

/** A pack whose .sfz names a recording that is not there: it cannot load. Written
 *  under assets/sounds (where a preview may read from) and removed afterwards. */
/** Where a preview reads instruments from: the installed copy beside the program when
 *  there is one (as InstrumentAudition does), else the working folder. */
juce::File previewRoot() {
    const auto installed = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    return installed.getChildFile("assets/presets").isDirectory() ? installed : juce::File::getCurrentWorkingDirectory();
}

struct BrokenPack {
    juce::File root;
    juce::File folder, sfz, preset;
    explicit BrokenPack(juce::File where = juce::File::getCurrentWorkingDirectory())
        : root(where), folder(where.getChildFile("assets/sounds/zz_f64_broken_pack_test")),
          sfz(folder.getChildFile("Broken.sfz")), preset(where.getChildFile("assets/presets/zz_f64_broken_test.json")) {
        REQUIRE(folder.createDirectory());
        REQUIRE(sfz.replaceWithText("//+ Name: Broken Test Pack\n<region> sample=not_recorded.wav lokey=0 hikey=127 pitch_keycenter=60\n"));
        REQUIRE(preset.replaceWithText(R"({"name":"Broken Test Patch","type":"sfz","sfz_path":"assets/sounds/zz_f64_broken_pack_test/Broken.sfz"})"));
    }
    ~BrokenPack() { folder.deleteRecursively(); preset.deleteFile(); }
};

ProjectState songPlaying(const std::string& sfzPath, int key) {
    ProjectState song; song.bpm = 120;
    song.projectFilePath = juce::File::getCurrentWorkingDirectory().getChildFile("song.tocco").getFullPathName().toStdString();
    Track t; t.id = "keys"; t.name = "Keys"; t.type = TrackType::Midi; t.synthWaveShape = 4; t.sfzPath = sfzPath;
    Region r; r.id = "r"; r.type = RegionType::Midi; r.lengthBeats = 4;
    r.midiNotes.push_back({"n", key, 0.0, 2.0, 0.9f});
    t.regions = {r}; song.tracks = {t};
    return song;
}

OfflineRenderResult render(const ProjectState& song) {
    OfflineRenderParams params; params.endBeat = 4.0; params.sampleRate = 44100;
    return OfflineRenderService::renderToBuffer(song, params);
}

} // namespace

TEST_CASE("F64 no substitute: an instrument that cannot load plays nothing, and the render says why",
          "[f64][f64_no_substitute]") {
    BrokenPack pack;
    const auto result = render(songPlaying("assets/sounds/zz_f64_broken_pack_test/Broken.sfz", 60));
    REQUIRE(result.success);                                 // the rest of a song still renders
    CHECK(result.buffer.getMagnitude(0, result.buffer.getNumSamples()) == 0.0f);   // no stand-in synth
    REQUIRE(result.instrumentWarnings.size() == 1);
    CHECK(result.instrumentWarnings[0].find("Broken.sfz") != std::string::npos);
}

TEST_CASE("F64 no substitute: a key no recording answers is silent, not a sine wave",
          "[f64][f64_no_substitute]") {
    // The concert harp's recordings start at key 24 (read from its file by the corpus
    // check); key 5 is far below anything it has.
    const std::string harp = "assets/sounds/harp/ConcertHarp-small-20200702.sfz";
    ProjectState none;
    if (!resolveAssetPath(harp, none).existsAsFile()) { WARN("harp not installed"); return; }
    const auto low = render(songPlaying(harp, 5));
    REQUIRE(low.success);
    CHECK(low.instrumentWarnings.empty());
    CHECK(low.buffer.getMagnitude(0, low.buffer.getNumSamples()) == 0.0f);
    const auto mid = render(songPlaying(harp, 60));   // the same render path DOES make sound
    CHECK(mid.buffer.getMagnitude(0, mid.buffer.getNumSamples()) > 0.01f);
}

TEST_CASE("F64 no substitute: a preview of a patch whose instrument cannot load fails, naming it",
          "[f64][f64_no_substitute]") {
    BrokenPack pack(previewRoot());
    const auto preview = renderInstrumentAudition("zz_f64_broken_test", 44100, false);
    CHECK_FALSE(preview.ok);
    INFO(preview.error);
    CHECK(preview.error.find("not_recorded.wav") != std::string::npos);   // names the file to find
    CHECK(preview.audio == nullptr);
}

TEST_CASE("F64 relocation: every shelf instrument resolves to the same file from a song saved elsewhere",
          "[f64][f64_no_substitute]") {
    // A song reopened from an archive in another folder has no assets/ beside it, so
    // Tocco finds the instrument next to the program (the installed copy). That copy
    // must be the same file the shelf was measured with -- not a stale or different one.
    const auto installed = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    if (!installed.getChildFile("assets/presets").isDirectory()) { WARN("no installed assets beside the test program"); return; }
    ProjectState elsewhere;
    elsewhere.projectFilePath = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getChildFile("f64-relocated/song.tocco").getFullPathName().toStdString();
    int checked = 0;
    for (const auto& f : juce::File::getCurrentWorkingDirectory().getChildFile("assets/presets").findChildFiles(juce::File::findFiles, false, "*.json")) {
        const juce::var doc = juce::JSON::parse(f);
        if (doc["type"].toString() != "sfz") continue;
        const auto rel = doc["sfz_path"].toString().toStdString();
        const auto here = juce::File::getCurrentWorkingDirectory().getChildFile(rel);
        const auto there = resolveAssetPath(rel, elsewhere);
        INFO(f.getFileName() << ": " << rel << " -> " << there.getFullPathName());
        REQUIRE(there.existsAsFile());
        CHECK(there.isAChildOf(installed.getChildFile("assets")));
        CHECK(there.loadFileAsString() == here.loadFileAsString());   // same instrument text, so the same samples
        ++checked;
    }
    CHECK(checked >= 80);
}
