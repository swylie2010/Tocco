#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <state/CommandVocabulary.h>
#include <ui/ScoreView.h>
#include <juce_gui_basics/juce_gui_basics.h>

using namespace MusiqueBox;

TEST_CASE("F37 Sitting 1 — Notation Note ID Propagation", "[f37][sitting1]") {
    ProjectState project;
    Track track;
    track.id = "t1";
    track.name = "Lead Synthesizer";
    track.type = TrackType::Midi;

    Region region;
    region.id = "r1";
    region.type = RegionType::Midi;
    region.startBeat = 0.0;
    region.lengthBeats = 4.0;

    MidiNote note;
    note.id = "n_42";
    note.pitch = 60; // C4
    note.startBeat = 0.0;
    note.lengthBeats = 1.0;
    note.velocity = 0.8f;

    region.midiNotes.push_back(note);
    track.regions.push_back(region);
    project.tracks.push_back(track);

    std::string errorMsg;
    std::string xml = ExportMusicXmlCommand::generateMusicXml(project, "t1", errorMsg);
    
    REQUIRE(!xml.empty());
    REQUIRE(xml.find("id=\"n_42\"") != std::string::npos);
}

TEST_CASE("F37 Sitting 1 — ScoreView Mouse Drag Pitch & Undo (Rule 25 Proof)", "[f37][sitting1]") {
    juce::ScopedJuceInitialiser_GUI guiInit;

    ProjectState project;
    UndoStack undoStack;

    Track track;
    track.id = "t1";
    track.name = "Vocal Lead";
    track.type = TrackType::Midi;

    Region region;
    region.id = "r1";
    region.type = RegionType::Midi;
    region.startBeat = 0.0;
    region.lengthBeats = 4.0;

    MidiNote note;
    note.id = "n_100";
    note.pitch = 60; // C4
    note.startBeat = 0.0;
    note.lengthBeats = 1.0;
    note.velocity = 0.8f;

    region.midiNotes.push_back(note);
    track.regions.push_back(region);
    project.tracks.push_back(track);

    ScoreView scoreView(project, undoStack, nullptr);
    scoreView.setBounds(0, 0, 1000, 800);
    scoreView.refreshScore();

    // Verify initial note pitch is C4 (60)
    REQUIRE(project.tracks[0].regions[0].midiNotes[0].pitch == 60);

    // Select the note and drive production mouse handler
    scoreView.setSelectedNoteId("n_100");
    REQUIRE(project.selection.selectedNoteIds.size() == 1);
    REQUIRE(project.selection.selectedNoteIds[0] == "n_100");

    // Start on the rendered note: a click on empty paper correctly clears selection.
    const auto noteBounds = scoreView.getNoteComponentBounds("n_100");
    REQUIRE_FALSE(noteBounds.isEmpty());
    const auto startPos = noteBounds.getCentre();
    const auto dragPos = startPos.translated(0.0f, -16.0f);

    auto source = juce::Desktop::getInstance().getMainMouseSource();
    auto now = juce::Time::getCurrentTime();

    juce::MouseEvent downEvent(
        source, startPos, juce::ModifierKeys::leftButtonModifier, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f,
        &scoreView, &scoreView, now, startPos, now, 1, false);

    juce::MouseEvent dragEvent(
        source, dragPos, juce::ModifierKeys::leftButtonModifier, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f,
        &scoreView, &scoreView, now, startPos, now, 1, true);

    juce::MouseEvent upEvent(
        source, dragPos, juce::ModifierKeys(), 1.0f, 0.0f, 0.0f, 0.0f, 0.0f,
        &scoreView, &scoreView, now, startPos, now, 1, true);

    // Execute mouse gesture
    scoreView.mouseDown(downEvent);
    scoreView.mouseDrag(dragEvent);
    scoreView.mouseUp(upEvent);

    // Assert pitch updated to D4 (62)
    REQUIRE(project.tracks[0].regions[0].midiNotes[0].pitch == 62);

    // Assert one undo restores C4 (60)
    REQUIRE(undoStack.canUndo());
    undoStack.undo(project);
    REQUIRE(project.tracks[0].regions[0].midiNotes[0].pitch == 60);
}

TEST_CASE("F37 Sitting 1 — Notation Palette & Keyboard Shortcuts", "[f37][sitting1]") {
    juce::ScopedJuceInitialiser_GUI guiInit;

    ProjectState project;
    UndoStack undoStack;

    Track track;
    track.id = "t1";
    track.name = "Bass Synth";
    track.type = TrackType::Midi;

    Region region;
    region.id = "r1";
    region.type = RegionType::Midi;
    region.startBeat = 0.0;
    region.lengthBeats = 4.0;

    MidiNote note;
    note.id = "n_200";
    note.pitch = 48; // C3
    note.startBeat = 0.0;
    note.lengthBeats = 1.0;

    region.midiNotes.push_back(note);
    track.regions.push_back(region);
    project.tracks.push_back(track);

    ScoreView scoreView(project, undoStack, nullptr);
    scoreView.setBounds(0, 0, 1000, 800);
    scoreView.refreshScore();
    scoreView.setSelectedNoteId("n_200");

    // Test Key 'Up' (transpose +1 -> 49)
    bool handled = scoreView.keyPressed(juce::KeyPress(juce::KeyPress::upKey));
    REQUIRE(handled);
    REQUIRE(project.tracks[0].regions[0].midiNotes[0].pitch == 49);

    // Test Key '2' (change duration to 2.0 beats)
    handled = scoreView.keyPressed(juce::KeyPress('2'));
    REQUIRE(handled);
    REQUIRE(project.tracks[0].regions[0].midiNotes[0].lengthBeats == 2.0);

    // Test Key Delete (deletes note)
    handled = scoreView.keyPressed(juce::KeyPress(juce::KeyPress::deleteKey));
    REQUIRE(handled);
    REQUIRE(project.tracks[0].regions[0].midiNotes.empty());

    // Undo delete
    undoStack.undo(project);
    REQUIRE(project.tracks[0].regions[0].midiNotes.size() == 1);
}
