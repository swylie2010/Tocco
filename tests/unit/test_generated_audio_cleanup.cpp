/** Options > "Generated audio cleanup" -- what it moves, what it must never move, and the two doors.
 *
 * WHY: the tick was saved and shown but did nothing, so every AI-made sound stayed on disk for
 * ever (2026-10-18). Turning it on is only safe if every way a sound can come back keeps it. Each
 * case below is one of the worst cases named to Sowily before it was built: a clip brought back by
 * Undo, a take kept to try later, another song sharing the folder, a move that fails. The expected
 * answers come from those situations, not from the code's own rules.
 *
 * Nothing here touches the real Recycle Bin: the runner refuses every move for the whole suite,
 * and the cases that need a move install a stand-in that moves the file into the case's own folder.
 * Cost: small WAV files in %TEMP%, removed at exit; one MainComponent and one McpServer.
 */
#include <catch2/catch_test_macros.hpp>
#include <agent/McpServer.h>
#include <engine/AudioEngine.h>
#include <shadow/ShadowStateBuffer.h>
#include <state/CommandVocabulary.h>
#include <state/GeneratedAudioCleanup.h>
#include <state/UndoStack.h>
#include <ui/MainComponent.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include "DeleteAtExit.h"
#include "TestFixtures.h"

using namespace MusiqueBox;

namespace {

const juce::Time kNow = juce::Time::getCurrentTime();

/** A song folder of its own, removed when the test program exits. */
juce::File freshFolder() {
    auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                   .getChildFile("tocco-f67-cleanup-" + juce::Uuid().toString());
    REQUIRE(dir.createDirectory());
    return TestTempDirs::deleteAtExit(dir);
}

/** A real (short, silent) WAV in `folder/.generated`, made `ageDays` ago. */
juce::File sound(const juce::File& folder, const std::string& name, double ageDays) {
    const auto file = folder.getChildFile(".generated").getChildFile(name);
    REQUIRE(file.getParentDirectory().createDirectory());
    {
        juce::AudioBuffer<float> silence(1, 4410);
        silence.clear();
        juce::WavAudioFormat wav;
        std::unique_ptr<juce::AudioFormatWriter> w(wav.createWriterFor(new juce::FileOutputStream(file), 44100, 1, 16, {}, 0));
        REQUIRE(w != nullptr);
        REQUIRE(w->writeFromAudioSampleBuffer(silence, 0, silence.getNumSamples()));
    }
    const auto made = kNow - juce::RelativeTime::days(ageDays);
    REQUIRE(file.setCreationTime(made));
    REQUIRE(file.setLastModificationTime(made));
    return file;
}

/** A saved song in `folder` with one audio clip playing `clip`. */
ProjectState songPlaying(const juce::File& folder, const juce::File& clip) {
    ProjectState song;
    song.projectFilePath = folder.getChildFile("song.tocco").getFullPathName().toStdString();
    Track track; track.id = "vox"; track.name = "Vocal"; track.type = TrackType::Audio;
    Region region; region.id = "r1"; region.type = RegionType::Audio; region.lengthBeats = 4.0;
    region.fileReference = ".generated/" + clip.getFileName().toStdString();
    Take take; take.takeId = "t1"; take.fileReference = region.fileReference;   // as a finished AI job lands it
    region.takes.push_back(take);
    region.activeTakeId = take.takeId;
    track.regions.push_back(region);
    song.tracks.push_back(track);
    return song;
}

/** A stand-in Recycle Bin: moves the file into `bin` and remembers its name. */
struct FakeBin {
    juce::File bin;
    juce::StringArray received;
    ScopedRecycleBinForTests use;
    explicit FakeBin(const juce::File& folder)
        : bin(folder.getChildFile("fake recycle bin")),
          use([this](const juce::File& f) {
              bin.createDirectory();
              received.add(f.getFileName());
              return f.moveFileTo(bin.getChildFile(f.getFileName()));
          }) {}
};

GeneratedAudioCleanupResult tidy(const ProjectState& song, const UndoStack& history,
                                 std::vector<std::string> otherSongs = {}, std::vector<std::string> jobs = {}) {
    return tidyGeneratedAudio({song, history, std::move(otherSongs), std::move(jobs), kNow});
}

} // namespace

TEST_CASE("Cleanup: an old sound nothing points at goes to the Recycle Bin; the clip in the song stays", "[storage_cleanup]") {
    const auto folder = freshFolder();
    const auto inSong = sound(folder, "gjob_a1.wav", 10);
    const auto unused = sound(folder, "gjob_b2.wav", 10);
    const auto notOurs = sound(folder, "my vocal.wav", 10);   // not something the AI service wrote
    FakeBin bin(folder);
    UndoStack history;

    const auto result = tidy(songPlaying(folder, inSong), history);

    CHECK(bin.received == juce::StringArray("gjob_b2.wav"));
    CHECK_FALSE(unused.exists());
    CHECK(inSong.existsAsFile());
    CHECK(notOurs.existsAsFile());
    CHECK(result.keptBecauseInUse == 1);
    const auto message = juce::String(result.message());
    CHECK(message.startsWith("Moved 1 unused generated sound ("));
    CHECK(message.endsWith(") to the Recycle Bin."));
}

TEST_CASE("Cleanup: a sound made in the last three days is kept, used or not -- it may be a take kept for later", "[storage_cleanup]") {
    const auto folder = freshFolder();
    const auto inSong = sound(folder, "gjob_a1.wav", 10);
    const auto yesterday = sound(folder, "gjob_c3.wav", 1);
    const auto fourDaysAgo = sound(folder, "gjob_d4.wav", 4);
    FakeBin bin(folder);
    UndoStack history;

    tidy(songPlaying(folder, inSong), history);

    CHECK(yesterday.existsAsFile());
    CHECK(bin.received == juce::StringArray("gjob_d4.wav"));
}

TEST_CASE("Cleanup: a clip deleted and still in Undo keeps its sound; once Undo forgets it, it can go", "[storage_cleanup]") {
    const auto folder = freshFolder();
    const auto clip = sound(folder, "gjob_e5.wav", 10);
    auto song = songPlaying(folder, clip);
    UndoStack history;
    REQUIRE(history.executeCommand(std::make_unique<DeleteRegionCommand>("r1"), song));
    REQUIRE(song.tracks[0].regions.empty());   // the song itself no longer plays it
    FakeBin bin(folder);

    CHECK(tidy(song, history).checked);
    CHECK(clip.existsAsFile());                // Undo would bring the clip back: its sound must be there
    CHECK(bin.received.isEmpty());

    history.clear(&song);
    tidy(song, history);
    CHECK(bin.received == juce::StringArray("gjob_e5.wav"));
}

TEST_CASE("Cleanup: a sound named anywhere another song could bring it back from is kept", "[storage_cleanup]") {
    const auto folder = freshFolder();
    const auto inSong = sound(folder, "gjob_a1.wav", 10);
    const auto mentioned = sound(folder, "gjob_f6.wav", 10);
    const auto song = songPlaying(folder, inSong);
    const std::string mention = R"({"file_reference": "..\\Old Songs\\.generated\\GJOB_F6.wav"})";   // case and path differ: still the name
    UndoStack history;
    std::vector<std::string> recent;

    juce::File where;
    SECTION("another song in the same folder (they share .generated)") { where = folder.getChildFile("second song.tocco"); }
    SECTION("this song's saved Undo history") { where = folder.getChildFile("song.undo.json"); }
    SECTION("another song's job history") { where = folder.getChildFile("second song.jobs.json"); }
    SECTION("an autosave waiting to be recovered") { where = folder.getChildFile("song.tocco.autosave"); }
    SECTION("a backup copy") { where = folder.getChildFile(".backups").getChildFile("song_20260901_120000.tocco"); }
    SECTION("a saved version") { where = folder.getChildFile("song.tocco.versions").getChildFile("v0001").getChildFile("project.json"); }
    // F72 (cleanup review finding 10): the newer song of a save that was cut off.
    SECTION("a save that was cut off part-way") { where = folder.getChildFile(".song.tocco.save-1234").getChildFile("project.new"); }
    SECTION("a cut-off save's kept original") { where = folder.getChildFile(".song.tocco.save-1234").getChildFile("rollback").getChildFile("original.bak"); }
    SECTION("a song on the Recent list, in another folder") {
        const auto elsewhere = freshFolder().getChildFile("elsewhere.tocco");
        where = elsewhere;
        recent.push_back(elsewhere.getFullPathName().toStdString());
    }
    SECTION("a Recent song's own autosave, named as the app names it (<song>.tocco.tocco.autosave)") {
        const auto elsewhere = freshFolder().getChildFile("elsewhere.tocco");
        REQUIRE(elsewhere.replaceWithText("{}"));   // the song itself does not name it
        where = elsewhere.getSiblingFile("elsewhere.tocco.tocco.autosave");
        recent.push_back(elsewhere.getFullPathName().toStdString());
    }
    bool asUtf16 = false;
    SECTION("another song in the folder, saved as UTF-16 by some other tool") {
        where = folder.getChildFile("second song.tocco");
        asUtf16 = true;
    }
    REQUIRE(where.getParentDirectory().createDirectory());
    REQUIRE(where.replaceWithText(mention, asUtf16, asUtf16));   // UTF-16 with its byte-order mark
    FakeBin bin(folder);

    const auto result = tidy(song, history, recent);

    CHECK(result.checked);                  // it really looked -- kept for the reason, not skipped
    CHECK(result.keptBecauseInUse == 2);    // the song's own clip, and the one named elsewhere
    CHECK(mentioned.existsAsFile());
    CHECK(bin.received.isEmpty());
}

TEST_CASE("Cleanup: a sound restored from the Recycle Bin by hand is never sent back", "[storage_cleanup]") {
    // A restored file keeps its old date, so the age rule alone would move it again at the next open.
    const auto folder = freshFolder();
    const auto inSong = sound(folder, "gjob_a1.wav", 10);
    const auto unused = sound(folder, "gjob_b2.wav", 10);
    const auto song = songPlaying(folder, inSong);
    UndoStack history;
    FakeBin bin(folder);
    tidy(song, history);
    REQUIRE(bin.received == juce::StringArray("gjob_b2.wav"));
    REQUIRE(bin.bin.getChildFile("gjob_b2.wav").moveFileTo(unused));   // the person restores it

    const auto again = tidy(song, history);

    CHECK(unused.existsAsFile());
    CHECK(again.checked);
    CHECK(bin.received.size() == 1);
    CHECK(again.message().empty());
}

TEST_CASE("Cleanup: a sound a job is still making or has just made is kept", "[storage_cleanup]") {
    const auto folder = freshFolder();
    const auto inSong = sound(folder, "gjob_a1.wav", 10);
    const auto beingMade = sound(folder, "gjob_ab12.wav", 10);
    FakeBin bin(folder);
    UndoStack history;

    const auto result = tidy(songPlaying(folder, inSong), history, {}, {R"({"output": "elsewhere/.generated/gjob_ab12.wav", "progress": 0.5})"});

    CHECK(result.checked);
    CHECK(beingMade.existsAsFile());
    CHECK(bin.received.isEmpty());
}

TEST_CASE("Cleanup: with the tick off -- in this song or any song in the folder -- nothing moves", "[storage_cleanup]") {
    const auto folder = freshFolder();
    const auto inSong = sound(folder, "gjob_a1.wav", 10);
    const auto unused = sound(folder, "gjob_b2.wav", 10);
    auto song = songPlaying(folder, inSong);
    FakeBin bin(folder);
    UndoStack history;

    SECTION("this song") { song.enableStorageCleanup = false; }
    SECTION("another song in the folder, as Tocco saves it") {
        REQUIRE(folder.getChildFile("other.tocco").replaceWithText("{\n  \"meta\": {\n    \"enable_storage_cleanup\": false\n  }\n}"));
    }
    const auto result = tidy(song, history);

    CHECK(unused.existsAsFile());
    CHECK(bin.received.isEmpty());
    CHECK_FALSE(result.checked);
    CHECK(juce::String(result.skippedBecause).contains("turned off"));
    CHECK(result.message().empty());
}

TEST_CASE("Cleanup: a song never saved has no folder of its own, so nothing is tidied", "[storage_cleanup]") {
    const auto folder = freshFolder();
    const auto unused = sound(folder, "gjob_b2.wav", 10);
    ProjectState song;   // no projectFilePath
    FakeBin bin(folder);
    UndoStack history;

    const auto result = tidy(song, history);

    CHECK(unused.existsAsFile());
    CHECK_FALSE(result.checked);
}

TEST_CASE("Cleanup: a sound the Recycle Bin will not take stays exactly where it was, and the person is told", "[storage_cleanup]") {
    const auto folder = freshFolder();
    const auto inSong = sound(folder, "gjob_a1.wav", 10);
    const auto unused = sound(folder, "gjob_b2.wav", 10);
    UndoStack history;
    const auto song = songPlaying(folder, inSong);
    GeneratedAudioCleanupResult result;
    {
        ScopedRecycleBinForTests refuses([](const juce::File&) { return false; });
        result = tidy(song, history);
    }

    CHECK(unused.existsAsFile());
    CHECK(result.moved.isEmpty());
    CHECK(result.couldNotMove.size() == 1);
    CHECK(result.message() == "1 unused generated sound could not be moved and stayed where it was.");

    // A refusal is not a move: the next open, with a bin that works, still tidies it (review R2-1).
    FakeBin bin(folder);
    tidy(song, history);
    CHECK(bin.received == juce::StringArray("gjob_b2.wav"));
}

TEST_CASE("Cleanup: the real Recycle Bin move refuses a network path rather than risk a permanent delete", "[storage_cleanup]") {
    // Windows deletes outright where there is no Recycle Bin. The refusal comes before the file is touched.
    CHECK_FALSE(moveToRecycleBin(juce::File(R"(\\tocco-no-such-server\share\.generated\gjob_1.wav)")));
}

TEST_CASE("Cleanup: opening a saved song from the window tidies it and says so in the status bar", "[storage_cleanup][gui]") {
    const auto folder = freshFolder();
    const auto inSong = sound(folder, "gjob_a1.wav", 10);
    auto song = songPlaying(folder, inSong);
    const juce::File songFile(song.projectFilePath);
    UndoStack history;
    auto engine = TestFixtures::makeEngine();
    auto ui = TestFixtures::makeMainComponent(song, *engine, history);
    REQUIRE(ui->saveProjectTo(songFile));                     // the person's own Save
    const auto unused = sound(folder, "gjob_b2.wav", 10);   // after the save: nothing has ever named it
    FakeBin bin(folder);

    REQUIRE(ui->loadProjectFromFile(songFile));
    INFO("status: " << ui->getStatusText());

    CHECK(bin.received == juce::StringArray("gjob_b2.wav"));
    CHECK(inSong.existsAsFile());
    CHECK(ui->getStatusText().startsWith("Moved 1 unused generated sound ("));
}

TEST_CASE("Cleanup: the agent opening a song (load_project) runs the same tidy", "[storage_cleanup][mcp]") {
    const auto folder = freshFolder();
    const auto inSong = sound(folder, "gjob_a1.wav", 10);
    auto saved = songPlaying(folder, inSong);
    UndoStack savedHistory;
    SaveProjectCommand save(saved.projectFilePath, &savedHistory);
    REQUIRE(save.execute(saved));
    const auto unused = sound(folder, "gjob_b2.wav", 10);

    ProjectState song;
    song.sandboxProjectRoot = folder.getFullPathName().toStdString();
    UndoStack stack;
    auto engine = TestFixtures::makeEngine();
    ShadowStateBuffer shadow;
    McpServer server(song, *engine, stack, shadow, true);
    FakeBin bin(folder);

    server.processLine(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":"load_project","arguments":{"path":)"
                       + juce::JSON::toString(juce::var(saved.projectFilePath)).toStdString() + "}}}");

    REQUIRE(song.tracks.size() == 1);   // the song really opened
    CHECK(bin.received == juce::StringArray("gjob_b2.wav"));
    CHECK(inSong.existsAsFile());
}

TEST_CASE("Cleanup (hidden, run by hand): the real Recycle Bin takes one small file from a local drive", "[.recycle-bin-real]") {
    // Puts ONE 9 KB file named gjob_<hex>.wav in the Recycle Bin of the person running it.
    const auto folder = freshFolder();
    const auto file = sound(folder, "gjob_0ddba11.wav", 10);
    CHECK(moveToRecycleBin(file));
    CHECK_FALSE(file.exists());
}

TEST_CASE("Reopen: a song with an AI clip, saved and reopened, is not called an unfinished save and keeps its Undo", "[storage_cleanup][r28_reopen]") {
    // Found 2026-10-18 building the cleanup: an AI clip lands with no take, loading adds "Take 1",
    // and the reopen check compared hashes of different text -- so the save looked unfinished, the
    // Undo history was not restored, and (correctly, given that) the cleanup never ran.
    const auto folder = freshFolder();
    const auto clip = sound(folder, "gjob_c0ffee.wav", 10);
    ProjectState song;
    song.projectFilePath = folder.getChildFile("song.tocco").getFullPathName().toStdString();
    UndoStack history;
    REQUIRE(history.executeCommand(std::make_unique<AddTrackCommand>("vox", "Vocal", TrackType::Audio), song));
    REQUIRE(history.executeCommand(std::make_unique<ImportAudioFileCommand>("vox", clip.getFullPathName().toStdString(), 0.0, "", 0.0, "", true), song));
    REQUIRE(song.tracks[0].regions.at(0).takes.empty());   // the shape a finished AI job lands in
    auto engine = TestFixtures::makeEngine();
    auto ui = TestFixtures::makeMainComponent(song, *engine, history);
    REQUIRE(ui->saveProjectTo(juce::File(song.projectFilePath)));
    const auto unused = sound(folder, "gjob_b2.wav", 10);
    FakeBin bin(folder);

    REQUIRE(ui->loadProjectFromFile(juce::File(song.projectFilePath)));

    INFO("status after reopen: " << ui->getStatusText());
    CHECK_FALSE(ui->getStatusText().contains("Incomplete project save"));
    CHECK(history.getUndoSize() == 2);                       // add the track, land the clip
    CHECK(bin.received == juce::StringArray("gjob_b2.wav"));
    CHECK(clip.existsAsFile());
}
