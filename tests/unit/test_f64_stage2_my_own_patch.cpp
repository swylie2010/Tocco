/** F64 stage 2 -- save a track's sound as my own patch, and use it again.
 *
 * WHY: Sowily shapes a sound (an instrument, its envelope, a chain of effects) and
 * wants it on the next song's track without rebuilding it. Spec F64 stage 2: "Save
 * custom instrument/channel-strip patches with dependencies, stable schema and
 * clear missing-file handling."
 *
 * Every case uses this test process's own app-data folder (the suite sets one),
 * and removes the patches it wrote. Cost: no audio; a few small files.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <engine/InstrumentAudition.h>
#include <state/CommandVocabulary.h>
#include <state/UserPatches.h>
#include <common/AppPaths.h>
#include <juce_core/juce_core.h>

using namespace MusiqueBox;

namespace {

/** Removes every patch a case saved, even when the case fails. */
struct CleanPatchFolder {
    CleanPatchFolder() { configureIsolatedTestDataRoot("f64_my_own_patch"); userPatchFolder().deleteRecursively(); }
    ~CleanPatchFolder() { userPatchFolder().deleteRecursively(); }
};

/** A song in the repository folder (so the shipped presets and sounds are found), one
 *  synth track carrying one effect a patch brought and one Sowily placed himself. */
ProjectState shapedSong() {
    ProjectState song;
    song.projectFilePath = juce::File::getCurrentWorkingDirectory().getChildFile("song.tocco").getFullPathName().toStdString();
    Track t; t.id = "keys"; t.name = "Keys"; t.type = TrackType::Midi;
    t.synthWaveShape = 3; t.synthAttack = 0.3f; t.synthDecay = 0.4f; t.synthSustain = 0.7f; t.synthRelease = 0.8f;
    t.patchTrimDb = -3.5f;
    InsertEffect eq; eq.id = "fx_1"; eq.type = EffectType::EQ; eq.ownerPatch = "Saw Lead"; eq.parameters["peak_gain"] = 3.0f;
    InsertEffect verb; verb.id = "fx_2"; verb.type = EffectType::Reverb; verb.parameters["wet_level"] = 0.25f;
    t.inserts = {eq, verb};
    Track other; other.id = "other"; other.name = "Other"; other.type = TrackType::Midi;
    song.tracks = {t, other};
    return song;
}

} // namespace

TEST_CASE("F64 my patch: a track's sound is saved with its envelope, effects and trim",
          "[f64][f64_my_patch]") {
    CleanPatchFolder clean;
    const auto song = shapedSong();
    const auto saved = saveTrackAsPatch(song.tracks[0], song, "My Wide Saw", false);
    INFO(saved.error);
    REQUIRE(saved.ok);
    CHECK(saved.presetKey == "user:my_wide_saw");
    CHECK(saved.message.find("2 effects") != std::string::npos);
    const juce::var doc = juce::JSON::parse(saved.file);
    CHECK(doc["schema"].toString() == "tocco.patch/1");
    CHECK(doc["type"].toString() == "synth");
    CHECK(double(doc["attack"]) == Catch::Approx(0.3));
    CHECK(double(doc["insertion_trim_db"]) == Catch::Approx(-3.5));
    REQUIRE(doc["inserts"].size() == 2);
    CHECK(doc["inserts"][1]["type"].toString() == "Reverb");   // order kept
}

TEST_CASE("F64 my patch: a saved patch goes on another track through the instrument command",
          "[f64][f64_my_patch]") {
    CleanPatchFolder clean;
    auto song = shapedSong();
    REQUIRE(saveTrackAsPatch(song.tracks[0], song, "My Wide Saw", false).ok);
    SetTrackInstrumentCommand use(nullptr, "other", "user:my_wide_saw");
    INFO(use.getErrorMessage());
    REQUIRE(use.execute(song));
    const auto& other = song.tracks[1];
    CHECK(other.synthWaveShape == 3);
    CHECK(other.synthRelease == Catch::Approx(0.8f));
    CHECK(other.patchTrimDb == Catch::Approx(-3.5f));
    REQUIRE(other.inserts.size() == 2);
    for (const auto& fx : other.inserts) CHECK(fx.ownerPatch == "My Wide Saw");   // the next switch replaces them
    CHECK(use.getResultMessage().find("My Wide Saw is on Other") != std::string::npos);
    REQUIRE(use.undo(song));
    CHECK(song.tracks[1].inserts.empty());
}

TEST_CASE("F64 my patch: what cannot be saved is refused by name, and nothing is written",
          "[f64][f64_my_patch]") {
    CleanPatchFolder clean;
    auto song = shapedSong();
    CHECK(saveTrackAsPatch(song.tracks[0], song, "   ", false).error == "Give the patch a name.");
    CHECK(saveTrackAsPatch(song.tracks[0], song, "Grand Piano", false).error.find("shipped instrument") != std::string::npos);
    REQUIRE(saveTrackAsPatch(song.tracks[0], song, "Mine", false).ok);
    CHECK(saveTrackAsPatch(song.tracks[0], song, "mine", false).error.find("already have a patch") != std::string::npos);
    CHECK(saveTrackAsPatch(song.tracks[0], song, "mine", true).ok);                       // Replace, when asked
    InsertEffect plugin; plugin.id = "fx_9"; plugin.type = EffectType::VstPlugin; plugin.pluginName = "Fancy Verb";
    song.tracks[0].inserts.push_back(plugin);
    CHECK(saveTrackAsPatch(song.tracks[0], song, "With Plugin", false).error.find("'Fancy Verb' is an external plugin effect") != std::string::npos);
    Track audio; audio.id = "vox"; audio.type = TrackType::Audio;
    CHECK_FALSE(saveTrackAsPatch(audio, song, "Voice", false).ok);
    Track lost = shapedSong().tracks[1]; lost.sfzPath = "assets/sounds/not_here/gone.sfz";
    const auto missing = saveTrackAsPatch(lost, song, "Lost Sound", false);
    CHECK(missing.error.find("'assets/sounds/not_here/gone.sfz' is missing") != std::string::npos);
    CHECK(userPatchFiles().size() == 1);   // only "Mine" was ever written
}

TEST_CASE("F64 my patch: a sampled sound lists every file it needs",
          "[f64][f64_my_patch]") {
    CleanPatchFolder clean;
    auto song = shapedSong();
    song.tracks[0].sfzPath = "assets/sounds/harp/ConcertHarp-small-20200702.sfz";
    if (!resolveAssetPath(song.tracks[0].sfzPath, song).existsAsFile()) { WARN("harp not installed"); return; }
    const auto saved = saveTrackAsPatch(song.tracks[0], song, "Harp Room", false);
    INFO(saved.error);
    REQUIRE(saved.ok);
    const juce::var doc = juce::JSON::parse(saved.file);
    REQUIRE(doc["dependencies"].size() > 10);
    CHECK(doc["dependencies"][0].toString() == "assets/sounds/harp/ConcertHarp-small-20200702.sfz");
    for (const auto& path : *doc["dependencies"].getArray())
        CHECK(resolveAssetPath(path.toString().toStdString(), song).existsAsFile());
}

TEST_CASE("F64 my patch: a key can only ever name a file inside the patch folder",
          "[f64][f64_my_patch]") {
    CHECK(userPatchFileForKey("user:my_wide_saw") == userPatchFolder().getChildFile("my_wide_saw.json"));
    CHECK(userPatchFileForKey("user:../../evil") == juce::File());
    CHECK(userPatchFileForKey("user:Has Spaces") == juce::File());
    CHECK(userPatchFileForKey("piano_grand") == juce::File());
    CHECK(userPatchStem("My Bright Keys!") == "my_bright_keys");
}

TEST_CASE("F64 my patch: the catalogue lists saved patches under My Patches, and says when files are gone",
          "[f64][f64_my_patch]") {
    CleanPatchFolder clean;
    auto song = shapedSong();
    REQUIRE(saveTrackAsPatch(song.tracks[0], song, "My Wide Saw", false).ok);
    // Searched, because a saved patch sorts after the ~115 shipped ones (past one page).
    auto mine = instrumentAuditionCatalog(0, 100, "my wide saw", "");
    const auto rows = *mine["items"].getArray();
    REQUIRE(rows.size() == 1);
    CHECK(rows[0]["preset"].toString() == "user:my_wide_saw");
    CHECK(rows[0]["category"].toString() == "My Patches");
    // Its instrument file disappears after saving (a moved sound folder, a deleted pack).
    juce::var doc = juce::JSON::parse(userPatchFileForKey("user:my_wide_saw"));
    doc.getDynamicObject()->setProperty("type", "sfz");
    doc.getDynamicObject()->setProperty("sfz_path", "assets/sounds/not_here/gone.sfz");
    REQUIRE(userPatchFileForKey("user:my_wide_saw").replaceWithText(juce::JSON::toString(doc)));
    mine = instrumentAuditionCatalog(0, 100, "my wide saw", "");
    REQUIRE(mine["items"].size() == 1);
    CHECK_FALSE(bool(mine["items"][0]["available"]));
    CHECK(mine["items"][0]["unavailable_reason"].toString().isNotEmpty());
}
