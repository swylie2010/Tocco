/** F64 stage 2 -- a patch brings its own measured level, and its own envelope.
 *
 * WHY THE LEVEL: the shelf's recordings arrive at very different loudness (the
 * 2026-10-11 clips measured a 23 dB spread at the same fader), so trying one
 * instrument after another meant riding the fader every time. The corpus check
 * measures each patch and stores a trim in its file ("insertion_trim_db"). The trim
 * belongs to the PATCH, not to the musician: it is applied where the instrument
 * meets its effects, it never moves the track's fader, and the next instrument
 * change replaces it -- exactly like the effects a patch brings (stage 2).
 *
 * WHY THE ENVELOPE: a sampled patch used to keep whatever attack/release the
 * previous patch had left on the track, so choosing Grand Piano after Bright Pad
 * gave a piano that faded in over half a second. Choosing an instrument now sets
 * the envelope the patch declares, or Tocco's defaults when it declares none.
 *
 * Cost: three short offline renders of the built-in synth (< 1 s of audio each),
 * a temp folder with five tiny preset files.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <engine/OfflineRenderService.h>
#include <shadow/ShadowState.h>
#include <state/CommandVocabulary.h>
#include <juce_core/juce_core.h>

#include <cmath>

using namespace MusiqueBox;

namespace {

/** A throwaway project folder holding assets/presets/<stem>.json for each preset. */
struct LevelPresets {
    juce::File root = juce::File::getSpecialLocation(juce::File::tempDirectory)
                          .getNonexistentChildFile("f64_patch_level", "");
    LevelPresets() {
        const auto dir = root.getChildFile("assets/presets");
        REQUIRE(dir.createDirectory());
        write(dir, "quiet_test", R"({"name":"Quiet Test","type":"synth","wave_shape":0,"insertion_trim_db":-6.0})");
        write(dir, "plain_test", R"({"name":"Plain Test","type":"synth","wave_shape":0})");
        write(dir, "slow_pad_test", R"({"name":"Slow Pad Test","type":"synth","wave_shape":3,
            "attack":0.5,"decay":0.6,"sustain":0.85,"release":0.9})");
        write(dir, "sampled_test", R"({"name":"Sampled Test","type":"sfz",
            "sfz_path":"assets/sounds/not_here/instrument.sfz"})");
        write(dir, "loud_test", R"({"name":"Loud Test","type":"synth","insertion_trim_db":40})");
        write(dir, "word_test", R"({"name":"Word Test","type":"synth","insertion_trim_db":"loud"})");
    }
    ~LevelPresets() { root.deleteRecursively(); }
    static void write(const juce::File& dir, const char* stem, const char* json) {
        REQUIRE(dir.getChildFile(juce::String(stem) + ".json").replaceWithText(json));
    }
};

ProjectState songIn(const LevelPresets& folder) {
    ProjectState song; song.bpm = 120;
    song.projectFilePath = folder.root.getChildFile("song.tocco").getFullPathName().toStdString();
    Track t; t.id = "keys"; t.name = "Keys"; t.type = TrackType::Midi;
    song.tracks.push_back(t);
    return song;
}

bool choose(ProjectState& song, const std::string& preset, std::string* said = nullptr) {
    SetTrackInstrumentCommand cmd(nullptr, "keys", preset);
    const bool ok = cmd.execute(song);
    if (said) *said = ok ? cmd.getResultMessage() : cmd.getErrorMessage();
    return ok;
}

/** RMS of one held synth note on the track as it stands. */
double heardLevel(ProjectState song) {
    Region r; r.id = "r"; r.type = RegionType::Midi; r.lengthBeats = 2;
    r.midiNotes.push_back({"n", 69, 0.0, 1.5, 0.8f});
    song.tracks[0].regions = {r};
    OfflineRenderParams params; params.endBeat = 2.0; params.sampleRate = 44100;
    const auto out = OfflineRenderService::renderToBuffer(song, params);
    REQUIRE(out.success);
    return out.buffer.getRMSLevel(0, 4410, 17640);   // 0.1 - 0.5 s: the held body
}

} // namespace

TEST_CASE("F64 patch level: a patch's measured trim arrives with it and leaves with it",
          "[f64][f64_patch_level]") {
    LevelPresets folder; auto song = songIn(folder);
    REQUIRE(song.tracks[0].patchTrimDb == 0.0f);
    REQUIRE(choose(song, "quiet_test"));
    CHECK(song.tracks[0].patchTrimDb == Catch::Approx(-6.0f));
    CHECK(song.tracks[0].volumeDb == 0.0f);      // the musician's fader is not the patch's
    REQUIRE(choose(song, "plain_test"));          // a patch with no trim of its own
    CHECK(song.tracks[0].patchTrimDb == 0.0f);
}

TEST_CASE("F64 patch level: one Undo puts the previous patch's trim back",
          "[f64][f64_patch_level]") {
    LevelPresets folder; auto song = songIn(folder);
    REQUIRE(choose(song, "quiet_test"));
    REQUIRE(song.tracks[0].patchTrimDb == Catch::Approx(-6.0f));
    SetTrackInstrumentCommand toPlain(nullptr, "keys", "plain_test");
    REQUIRE(toPlain.execute(song));
    REQUIRE(song.tracks[0].patchTrimDb == 0.0f);
    REQUIRE(toPlain.undo(song));
    CHECK(song.tracks[0].patchTrimDb == Catch::Approx(-6.0f));
}

TEST_CASE("F64 patch level: the trim is heard, and the fader is untouched",
          "[f64][f64_patch_level]") {
    LevelPresets folder; auto song = songIn(folder);
    REQUIRE(choose(song, "plain_test"));
    const double plain = heardLevel(song);
    REQUIRE(plain > 0.001);
    REQUIRE(choose(song, "quiet_test"));
    const double quiet = heardLevel(song);
    INFO("plain " << plain << ", with a -6 dB trim " << quiet);
    CHECK(quiet / plain == Catch::Approx(0.5012).margin(0.02));   // -6 dB = x0.5012
}

TEST_CASE("F64 patch level: a trim out of range, or not a number, refuses the patch",
          "[f64][f64_patch_level]") {
    LevelPresets folder; auto song = songIn(folder);
    REQUIRE(choose(song, "quiet_test"));
    for (const char* bad : {"loud_test", "word_test"}) {
        std::string said;
        CHECK_FALSE(choose(song, bad, &said));
        INFO(said);
        CHECK(said.find("insertion_trim_db") != std::string::npos);   // names the field to fix
        CHECK(song.tracks[0].patchTrimDb == Catch::Approx(-6.0f));    // nothing changed
    }
}

TEST_CASE("F64 patch level: the trim survives saving and reopening the song",
          "[f64][f64_patch_level]") {
    LevelPresets folder; auto song = songIn(folder);
    REQUIRE(choose(song, "quiet_test"));
    const Track reopened = deserializeTrack(serializeTrack(song.tracks[0], {}, song));
    CHECK(reopened.patchTrimDb == Catch::Approx(-6.0f));
    // A song saved before F64 has NO patch_trim_db at all: it plays as it always did.
    juce::var saved = serializeTrack(song.tracks[0], {}, song);
    saved.getDynamicObject()->removeProperty("patch_trim_db");
    REQUIRE_FALSE(saved.hasProperty("patch_trim_db"));
    CHECK(deserializeTrack(saved).patchTrimDb == 0.0f);
    // A damaged value is not trusted into anyone's speakers.
    saved.getDynamicObject()->setProperty("patch_trim_db", 40.0);
    CHECK(deserializeTrack(saved).patchTrimDb == 0.0f);
}

TEST_CASE("F64 patch envelope: a sampled patch does not inherit the previous patch's slow attack",
          "[f64][f64_patch_level]") {
    LevelPresets folder; auto song = songIn(folder);
    REQUIRE(choose(song, "slow_pad_test"));
    REQUIRE(song.tracks[0].synthAttack == Catch::Approx(0.5f));
    REQUIRE(choose(song, "sampled_test"));
    const Track defaults;
    CHECK(song.tracks[0].synthAttack == defaults.synthAttack);
    CHECK(song.tracks[0].synthDecay == defaults.synthDecay);
    CHECK(song.tracks[0].synthSustain == defaults.synthSustain);
    CHECK(song.tracks[0].synthRelease == defaults.synthRelease);
}
