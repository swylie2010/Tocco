/** Quitting Tocco and opening the song again keeps its Undo history.
 *
 * WHY: until 2026-10-18 quitting rewrote the song's `.undo.json` and `.jobs.json` without the
 * song's identity, so the next open read them as "belongs to a different song" and dropped them:
 * every saved song came back with nothing to undo. Found by the review of the generated-audio
 * cleanup (finding 1), which skips a song whose history did not read back.
 *
 * Each case is a real session: save, maybe edit, quit (the same call the app's shutdown makes),
 * then open the song in a fresh window with a fresh, empty history -- as a new launch would.
 * Cost: one small song folder in %TEMP%, removed at exit; two MainComponents per case.
 */
#include <catch2/catch_test_macros.hpp>
#include <engine/AudioEngine.h>
#include <engine/JobQueue.h>
#include <state/CommandVocabulary.h>
#include <state/ProjectPersistence.h>
#include <state/UndoStack.h>
#include <ui/MainComponent.h>
#include "DeleteAtExit.h"
#include "TestFixtures.h"

using namespace MusiqueBox;

namespace {

/** A saved song with two edits in its history (two tracks added). */
juce::File savedSongWithTwoEdits(ProjectState& song, UndoStack& history, AudioEngine& engine) {
    auto dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                   .getChildFile("tocco-quit-undo-" + juce::Uuid().toString());
    REQUIRE(dir.createDirectory());
    TestTempDirs::deleteAtExit(dir);
    const auto file = dir.getChildFile("song.tocco");
    song.projectFilePath = file.getFullPathName().toStdString();
    REQUIRE(history.executeCommand(std::make_unique<AddTrackCommand>("drums", "Drums", TrackType::Midi), song));
    REQUIRE(history.executeCommand(std::make_unique<AddTrackCommand>("bass", "Bass", TrackType::Midi), song));
    auto ui = TestFixtures::makeMainComponent(song, engine, history);
    REQUIRE(ui->saveProjectTo(file));
    return file;
}

} // namespace

TEST_CASE("Quit: a saved song, quit and opened again, still has its Undo history", "[r28_reopen][quit_undo]") {
    ProjectState song;
    UndoStack history;
    auto engine = TestFixtures::makeEngine();
    const auto file = savedSongWithTwoEdits(song, history, *engine);

    saveHistoryOnQuit(song, history, JobQueue::getSharedJobQueue());

    ProjectState reopened;
    UndoStack freshHistory;
    auto ui = TestFixtures::makeMainComponent(reopened, *engine, freshHistory);
    REQUIRE(ui->loadProjectFromFile(file));
    INFO("status after reopen: " << ui->getStatusText());
    CHECK_FALSE(ui->getStatusText().contains("different song"));
    CHECK(freshHistory.getUndoSize() == 2);
}

TEST_CASE("Quit: after \"Don't Save\", the song opens as saved, with the Undo history saved with it", "[r28_reopen][quit_undo]") {
    ProjectState song;
    UndoStack history;
    auto engine = TestFixtures::makeEngine();
    const auto file = savedSongWithTwoEdits(song, history, *engine);
    // An edit made after the save, then quit choosing "Don't Save".
    REQUIRE(history.executeCommand(std::make_unique<AddTrackCommand>("keys", "Keys", TrackType::Midi), song));
    REQUIRE(history.hasUnsavedChanges());

    saveHistoryOnQuit(song, history, JobQueue::getSharedJobQueue());

    ProjectState reopened;
    UndoStack freshHistory;
    auto ui = TestFixtures::makeMainComponent(reopened, *engine, freshHistory);
    REQUIRE(ui->loadProjectFromFile(file));
    INFO("status after reopen: " << ui->getStatusText());
    CHECK_FALSE(ui->getStatusText().contains("different song"));
    CHECK(reopened.tracks.size() == 2);       // the unsaved third track is not there
    CHECK(freshHistory.getUndoSize() == 2);   // and nothing in Undo refers to it
}
