/*
==============================================================================
    F50 stage 2: one invited note edit versus a manual concurrent edit.
    Resource cost: in-memory ProjectState copies and JSON only; no engine,
    files, plugin scan, service call, audio render or message loop. Suite
    duration before/after is recorded in the stage notes.
==============================================================================
*/
#include <catch2/catch_test_macros.hpp>
#include <agent/CollaborationProposals.h>
#include <agent/FocusedMusicalContext.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <shadow/ShadowState.h>
using namespace MusiqueBox;

namespace {
struct WorkspaceGuard {
    WorkspaceGuard() { CollaborationWorkspace::instance().clearForTests(); }
    ~WorkspaceGuard() { CollaborationWorkspace::instance().clearForTests(); }
};
ProjectState chorusSong() {
    ProjectState song; song.projectId = "song_collaboration";
    Track melody; melody.id = "trk_chorus"; melody.name = "Melody";
    Region chorus; chorus.id = "chorus"; chorus.startBeat = 16; chorus.lengthBeats = 8;
    chorus.midiNotes.push_back({"note_chorus", 60, 2.0, 2.0});
    melody.regions.push_back(chorus);
    Track verse; verse.id = "trk_verse"; verse.name = "Verse";
    Region earlier; earlier.id = "verse"; earlier.startBeat = 0; earlier.lengthBeats = 8;
    earlier.midiNotes.push_back({"note_verse", 60, 2.0, 2.0});
    verse.regions.push_back(earlier);
    song.tracks = {melody, verse};
    song.selection.selectedRegionIds = {"chorus"};
    song.selection.selectedTrackIds = {"trk_chorus"};
    return song;
}
juce::var operation(const char* commandName, const juce::var& args) {
    juce::var op(new juce::DynamicObject());
    op.getDynamicObject()->setProperty("command_name", commandName);
    op.getDynamicObject()->setProperty("arguments", args);
    return op;
}
juce::var noteEdit(const char* id, int pitch) {
    juce::var args(new juce::DynamicObject());
    args.getDynamicObject()->setProperty("note_id", id);
    args.getDynamicObject()->setProperty("pitch", pitch);
    args.getDynamicObject()->setProperty("start_beat", 2.0);
    args.getDynamicObject()->setProperty("length_beats", 2.0);
    args.getDynamicObject()->setProperty("velocity", 0.8);
    return operation("update_midi_note", args);
}
juce::var proposal(const ProjectState& song, const juce::var& op) {
    juce::var data(new juce::DynamicObject()); juce::Array<juce::var> operations; operations.add(op);
    data.getDynamicObject()->setProperty("author", "fixture collaborator");
    data.getDynamicObject()->setProperty("source_revision", juce::String(focusedSongRevision(song)));
    data.getDynamicObject()->setProperty("selection_revision", juce::String(focusedSelectionRevision(song)));
    data.getDynamicObject()->setProperty("concern", "Chorus does not lift");
    data.getDynamicObject()->setProperty("explanation", "Try E4 instead of C4");
    data.getDynamicObject()->setProperty("expected_effect", "Higher melodic peak");
    data.getDynamicObject()->setProperty("range_start_beat", 16.0);
    data.getDynamicObject()->setProperty("range_end_beat", 24.0);
    data.getDynamicObject()->setProperty("operations", operations);
    return data;
}
}

TEST_CASE("F50 stage 2: proposal is isolated, stale manual edit wins, one Undo restores accept", "[f50]") {
    WorkspaceGuard guard; auto song = chorusSong(); UndoStack history;
    auto& workspace = CollaborationWorkspace::instance();
    const auto offered = workspace.submit(song, proposal(song, noteEdit("note_chorus", 64)));
    REQUIRE(offered);
    const auto id = offered.data.getProperty("proposal_id", "").toString().toStdString();
    REQUIRE(findNote(song, "note_chorus").note->pitch == 60);
    REQUIRE(history.getUndoSize() == 0);
    REQUIRE(history.executeCommand(std::make_unique<UpdateMidiNoteCommand>(
        "note_chorus", 62, 2.0, 2.0, 0.8f), song));
    REQUIRE_FALSE(workspace.accept(id, song, history));
    REQUIRE(findNote(song, "note_chorus").note->pitch == 62);
    REQUIRE(history.getUndoSize() == 1);
    REQUIRE(history.undo(song));
    REQUIRE(findNote(song, "note_chorus").note->pitch == 60);
    const auto fresh = workspace.submit(song, proposal(song, noteEdit("note_chorus", 64)));
    REQUIRE(fresh);
    const auto freshId = fresh.data.getProperty("proposal_id", "").toString().toStdString();
    REQUIRE(workspace.accept(freshId, song, history));
    REQUIRE(findNote(song, "note_chorus").note->pitch == 64);
    REQUIRE(song.collaborationDecisions.size() == 1);
    REQUIRE(song.collaborationDecisions[0].affectedIds == std::vector<std::string>{"note_chorus"});
    REQUIRE(history.undo(song));
    REQUIRE(findNote(song, "note_chorus").note->pitch == 60);
    REQUIRE(song.collaborationDecisions.empty());
    REQUIRE(history.redo(song));
    REQUIRE(findNote(song, "note_chorus").note->pitch == 64);
    ProjectState reopened;
    REQUIRE(deserializeProject(serializeProject(song, 0.0, false), reopened));
    REQUIRE(findNote(reopened, "note_chorus").note->pitch == 64);
    REQUIRE(reopened.collaborationDecisions.size() == 1);
}

TEST_CASE("F50 stage 2: off-range verse and undisclosed track-wide gain refuse", "[f50]") {
    WorkspaceGuard guard; auto song = chorusSong(); auto& workspace = CollaborationWorkspace::instance();
    REQUIRE_FALSE(workspace.submit(song, proposal(song, noteEdit("note_verse", 64))));
    juce::var gain(new juce::DynamicObject());
    gain.getDynamicObject()->setProperty("track_id", "trk_chorus");
    gain.getDynamicObject()->setProperty("volume_db", -6.0);
    auto data = proposal(song, operation("set_volume", gain));
    REQUIRE_FALSE(workspace.submit(song, data));
    data.getDynamicObject()->setProperty("allow_expanded_scope", true);
    const auto offered = workspace.submit(song, data);
    REQUIRE(offered);
    REQUIRE(song.tracks[0].volumeDb == 0.0f);
    REQUIRE(offered.data.getProperty("expanded_scope", "").toString() == "selected_tracks_whole_song");
}
