/** F59 stage 1: edit lock and freeze protect a track's arrangement equally for
 * every route, because both GUI and agent edits pass through UndoStack.
 * Fixture: two tracks at 120 BPM, each with one 4-beat MIDI region holding one
 * note, plus one volume automation point on the locked track. No engine, no files.
 * Expected results are hand-written: a refused edit leaves the song byte-equal
 * to its snapshot; mixer controls (volume, mute, name) stay editable.
 */
#include <catch2/catch_test_macros.hpp>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <shadow/ShadowState.h>
#include <state/RecordReadiness.h>

using namespace MusiqueBox;

namespace {
ProjectState twoTrackSong() {
    ProjectState song;
    for (const char* id : {"keys", "bass"}) {
        Track track; track.id = id; track.name = id; track.type = TrackType::Midi;
        Region region; region.id = std::string(id) + "_r"; region.type = RegionType::Midi;
        region.startBeat = 4.0; region.lengthBeats = 4.0;
        MidiNote note; note.id = std::string(id) + "_n"; note.pitch = 60; note.startBeat = 0.0;
        region.midiNotes.push_back(note);
        track.regions.push_back(region);
        song.tracks.push_back(track);
    }
    AutomationLane lane; lane.parameterId = "volume";
    AutomationPoint point; point.id = "ap_keys"; point.beat = 4.0; point.value = 0.5f;
    lane.points.push_back(point);
    song.tracks[0].automationLanes.push_back(lane);
    return song;
}

std::string snapshotOf(const ProjectState& song) { return serializeProject(song, 0.0, false); }

/** Runs one edit that must be refused and proves nothing changed. */
void requireRefused(UndoStack& stack, ProjectState& song, std::unique_ptr<Command> edit,
                    const std::string& expectedWord) {
    const auto before = snapshotOf(song);
    const auto undoDepth = stack.getUndoSize();
    REQUIRE_FALSE(stack.executeCommand(std::move(edit), song));
    REQUIRE(stack.getLastErrorMsg().find(expectedWord) != std::string::npos);
    REQUIRE(snapshotOf(song) == before);
    REQUIRE(stack.getUndoSize() == undoDepth);
}
} // namespace

TEST_CASE("F59 s1: a locked track refuses every arrangement edit route", "[f59s1][lock]") {
    auto song = twoTrackSong();
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackEditLockCommand>("keys", true), song));

    requireRefused(stack, song, std::make_unique<MoveRegionCommand>("keys_r", "keys", 8.0), "locked");
    requireRefused(stack, song, std::make_unique<SplitRegionCommand>("keys_r", 6.0), "locked");
    requireRefused(stack, song, std::make_unique<DeleteRegionsCommand>(std::vector<std::string>{"keys_r"}), "locked");
    MidiNote extra; extra.id = "n2"; extra.startBeat = 1.0;
    requireRefused(stack, song, std::make_unique<AddMidiNoteCommand>("keys_r", extra), "locked");
    requireRefused(stack, song, std::make_unique<AddAutomationPointCommand>("keys", "volume", 6.0, 0.2f), "locked");
    requireRefused(stack, song, std::make_unique<DeleteTrackCommand>("keys"), "locked");
    // Moving a region from an unlocked track ONTO the locked one is an edit of it too.
    requireRefused(stack, song, std::make_unique<MoveRegionCommand>("bass_r", "keys", 0.0), "locked");
}

TEST_CASE("F59 s1: lock leaves the mixer and the other tracks editable", "[f59s1][lock]") {
    auto song = twoTrackSong();
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackEditLockCommand>("keys", true), song));
    REQUIRE(stack.executeCommand(std::make_unique<SetVolumeCommand>("keys", -6.0f), song));
    REQUIRE(stack.executeCommand(std::make_unique<ToggleMuteCommand>("keys"), song));
    REQUIRE(stack.executeCommand(std::make_unique<RenameTrackCommand>("keys", "Piano"), song));
    REQUIRE(stack.executeCommand(std::make_unique<SplitRegionCommand>("bass_r", 6.0), song));
    REQUIRE(song.tracks[1].regions.size() == 2);
}

TEST_CASE("F59 s1: freeze refuses content edits with its own sentence", "[f59s1][lock]") {
    auto song = twoTrackSong();
    song.tracks[0].isFrozen = true;
    UndoStack stack;
    requireRefused(stack, song, std::make_unique<SplitRegionCommand>("keys_r", 6.0), "frozen");
    MidiNote extra; extra.id = "n2"; extra.startBeat = 1.0;
    requireRefused(stack, song, std::make_unique<AddMidiNoteCommand>("keys_r", extra), "frozen");
    // Freeze and lock are different promises: the frozen sentence never says "locked".
    auto [track, region] = findRegion(song, "keys_r");
    REQUIRE(track->editLocked == false);
    REQUIRE(stack.executeCommand(std::make_unique<SetVolumeCommand>("keys", -3.0f), song));
}

TEST_CASE("F59 s1: Undo and Redo cannot reach past a lock", "[f59s1][lock]") {
    auto song = twoTrackSong();
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<SplitRegionCommand>("keys_r", 6.0), song));
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackEditLockCommand>("keys", true), song));
    // Undoing the lock itself changes only the flag, so it is allowed both ways.
    REQUIRE(stack.undo(song));
    REQUIRE_FALSE(song.tracks[0].editLocked);
    REQUIRE(stack.redo(song));
    REQUIRE(song.tracks[0].editLocked);
    // A song reopened with a lock already on, whose newest history entry is a
    // content edit on that track: Undo must refuse and keep the entry.
    ProjectState locked = twoTrackSong();
    UndoStack fresh;
    REQUIRE(fresh.executeCommand(std::make_unique<SplitRegionCommand>("bass_r", 6.0), locked));
    locked.tracks[1].editLocked = true;             // locked by a reopened file, say
    const auto before = snapshotOf(locked);
    REQUIRE_FALSE(fresh.undo(locked));
    REQUIRE(fresh.getLastErrorMsg().find("locked") != std::string::npos);
    REQUIRE(snapshotOf(locked) == before);
    REQUIRE(fresh.canUndo());                        // the entry is kept, not lost
    locked.tracks[1].editLocked = false;
    REQUIRE(fresh.undo(locked));
    REQUIRE(locked.tracks[1].regions.size() == 1);
}

TEST_CASE("F59 s1: the lock is saved, reopened and undoable", "[f59s1][lock]") {
    auto song = twoTrackSong();
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackEditLockCommand>("bass", true), song));
    ProjectState reopened;
    REQUIRE(deserializeProject(snapshotOf(song), reopened));
    REQUIRE(reopened.tracks[1].editLocked);
    REQUIRE_FALSE(reopened.tracks[0].editLocked);
    REQUIRE(stack.undo(song));
    REQUIRE_FALSE(song.tracks[1].editLocked);
    REQUIRE_FALSE(stack.executeCommand(std::make_unique<SetTrackEditLockCommand>("nope", true), song));
    REQUIRE(stack.getLastErrorMsg().find("nope") != std::string::npos);
}

TEST_CASE("F59 s1: a lock never traps the user in the song", "[f59s1][lock]") {
    // New, Open and Restore a Version swap in a whole song; they are not edits OF
    // the locked track, so the lock must not refuse them (or their Undo/Redo).
    auto song = twoTrackSong();
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackEditLockCommand>("keys", true), song));
    REQUIRE(stack.executeCommand(std::make_unique<NewProjectCommand>(), song));
    REQUIRE(song.tracks.empty());
    REQUIRE(stack.undo(song));                    // back to the song with the locked track
    REQUIRE(song.tracks.size() == 2);
    REQUIRE(song.tracks[0].editLocked);
    REQUIRE(stack.redo(song));                    // and forward to the empty song again
    REQUIRE(song.tracks.empty());
}

TEST_CASE("F59 s1: a performance is never recorded onto a track that cannot keep it", "[f59s1][lock]") {
    // Refused before Record starts, not when the finished take is added.
    auto song = twoTrackSong();
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<SetTrackEditLockCommand>("keys", true), song));
    REQUIRE_FALSE(stack.executeCommand(std::make_unique<ArmTrackCommand>("keys", true), song));
    CHECK(stack.getLastErrorMsg().find("locked") != std::string::npos);

    song.tracks[0].isArmed = true;                     // armed first, locked afterwards
    CHECK(recordRefusalReason(song).find("is locked") != std::string::npos);
    song.tracks[0].editLocked = false;
    CHECK(recordRefusalReason(song).empty());
    song.tracks[0].isFrozen = true;                    // a frozen track plays its render instead
    CHECK(recordRefusalReason(song).find("is frozen") != std::string::npos);
}
