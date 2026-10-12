/** F60's independent phrase oracle. GUI cases heap an engine/editor; the live
 * MIDI check processes fewer than 40 blocks. One hand-authored XML file is read.
 * Render cases generate one second of native audio; audition waits at most 5 s.
 * No device audio or export files are required by these cases.
 * Expected onsets/durations are specified in the milestone notes before code.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <ui/PianoRollEditor.h>
#include <ui/ScoreView.h>
#include <ui/MainComponent.h>
#include "TestFixtures.h"
#include "MessageDispatchProof.h"
#include <iostream>

using namespace MusiqueBox;
using Catch::Approx;

namespace {
/** Mouse coordinates are local to the actual public-facing canvas or lane. */
juce::MouseEvent noteMouse(juce::Component& component, float x, float y, int modifiers = juce::ModifierKeys::leftButtonModifier) {
    const auto now = juce::Time::getCurrentTime(); const juce::Point<float> point{x, y};
    return {juce::Desktop::getInstance().getMainMouseSource(), point, juce::ModifierKeys(modifiers),
        1, 0, 0, 0, 0, &component, &component, now, point, now, 1, false};
}
/** Build the overlapping two-note part of the published musical oracle. */
ProjectState phrase() {
    ProjectState p;
    Track t; t.id = "keys"; t.type = TrackType::Midi;
    Region r; r.id = "phrase"; r.type = RegionType::Midi; r.startBeat = 4; r.lengthBeats = 4;
    r.midiNotes = {{"A", 60, 0.13, 0.61, 0.5f}, {"B", 60, 0.47, 1.13, 0.75f}};
    for (int i = 0; i < 3; ++i)
        r.midiNotes.push_back({std::string(1, static_cast<char>('C' + i)), 64 + i,
            2.0 + i / 3.0, 1.0 / 3.0, 0.6f});
    r.controllerEvents = {{"down", 0.25, 0, 64, 127}, {"up", 1.75, 0, 64, 0},
                          {"bend", 2, 1, 0, 0.5f}, {"center", 3, 1, 0, 0}};
    t.regions.push_back(r); p.tracks.push_back(t); return p;
}
}

TEST_CASE("F60: selected onset quantize leaves lengths and other notes alone", "[f60][notes]") {
    auto p = phrase(); UndoStack undo;
    REQUIRE(undo.executeCommand(std::make_unique<QuantizeMidiRegionCommand>(
        "phrase", 0.25, 1.0f, 0.0f, false, std::vector<std::string>{"A"}), p));
    const auto& notes = p.tracks[0].regions[0].midiNotes;
    CHECK(notes[0].startBeat == Approx(0.25));
    CHECK(notes[0].lengthBeats == Approx(0.61));
    CHECK(notes[1].startBeat == Approx(0.47));
    CHECK(notes[1].lengthBeats == Approx(1.13));
    CHECK(notes[3].startBeat == Approx(7.0 / 3.0));
    REQUIRE(undo.undo(p));
    CHECK(p.tracks[0].regions[0].midiNotes[0].startBeat == Approx(0.13));
}

TEST_CASE("F60: transpose changes only selected IDs", "[f60][notes]") {
    auto p = phrase(); UndoStack undo;
    REQUIRE(undo.executeCommand(std::make_unique<TransposeMidiRegionCommand>(
        "phrase", 2, std::vector<std::string>{"A"}), p));
    CHECK(p.tracks[0].regions[0].midiNotes[0].pitch == 62);
    CHECK(p.tracks[0].regions[0].midiNotes[1].pitch == 60);
    REQUIRE(undo.undo(p));
    CHECK(p.tracks[0].regions[0].midiNotes[0].pitch == 60);
}

TEST_CASE("F60: requested end quantization uses the original performed end", "[f60][notes]") {
    auto p = phrase(); UndoStack undo;
    REQUIRE(undo.executeCommand(std::make_unique<QuantizeMidiRegionCommand>(
        "phrase", .25, 1.0f, 0.0f, true, std::vector<std::string>{"A"}), p));
    CHECK(p.tracks[0].regions[0].midiNotes[0].startBeat == Approx(.25));
    CHECK(p.tracks[0].regions[0].midiNotes[0].lengthBeats == Approx(.5));
    CHECK(p.tracks[0].regions[0].midiNotes[1].lengthBeats == Approx(1.13));
}

TEST_CASE("F60: piano roll buttons use selected notes and preserve duration", "[f60][gui]") {
    auto p = phrase(); UndoStack undo; auto engine = TestFixtures::makeEngine();
    PianoRollEditor editor(p, *engine, undo, [] {});
    editor.setSize(1280, 720); editor.setRegion("keys", "phrase");
    editor.getSelectedNoteIds() = {"A"};
    editor.buttonClicked(&editor.getQuantizeButton());
    CHECK(p.tracks[0].regions[0].midiNotes[0].startBeat == Approx(0.25));
    CHECK(p.tracks[0].regions[0].midiNotes[0].lengthBeats == Approx(0.61));
    CHECK(p.tracks[0].regions[0].midiNotes[1].startBeat == Approx(0.47));
    editor.buttonClicked(&editor.getTransposeUpButton());
    CHECK(p.tracks[0].regions[0].midiNotes[0].pitch == 61);
    CHECK(p.tracks[0].regions[0].midiNotes[1].pitch == 60);
}

TEST_CASE("F60: notation retains triplets overlapping voices and source timing", "[f60][notation]") {
    auto p = phrase();
    p.timeSignatureMap.events = {{"four", 0, 4, 4}, {"three", 8, 3, 4}};
    p.tracks[0].regions[0].lengthBeats = 8;
    p.tracks[0].regions[0].midiNotes.push_back({"tie", 67, 3.5, 2.0, 0.6f});
    std::string error;
    auto xml = juce::parseXML(ExportMusicXmlCommand::generateMusicXml(p, "keys", error));
    REQUIRE(error.empty()); REQUIRE(xml);
    auto* part = xml->getChildByName("part"); REQUIRE(part);
    int triplets = 0, ties = 0; bool three = false, overlap = false;
    for (auto* measure : part->getChildIterator()) {
        for (auto* node : measure->getChildIterator()) {
            overlap |= node->hasTagName("backup");
            if (auto* attrs = node->getChildByName("time"))
                three |= attrs->getChildByName("beats")->getAllSubText() == "3";
            if (node->getStringAttribute("id") == "C" || node->getStringAttribute("id") == "D"
                || node->getStringAttribute("id") == "E") {
                REQUIRE(node->getChildByName("duration"));
                CHECK(node->getChildByName("duration")->getAllSubText() == "8");
                REQUIRE(node->getChildByName("time-modification")); ++triplets;
            }
            if (node->getStringAttribute("id").startsWith("tie") && node->getChildByName("tie")) ++ties;
        }
    }
    CHECK(triplets == 3); CHECK(ties == 2); CHECK(three); CHECK(overlap);
    CHECK(p.tracks[0].regions[0].midiNotes[0].startBeat == Approx(0.13));
    CHECK(p.tracks[0].regions[0].midiNotes[1].lengthBeats == Approx(1.13));
}

TEST_CASE("F60: score edits target source IDs with the same Undo history", "[f60][notation][gui]") {
    auto p = phrase(); UndoStack undo;
    p.tracks[0].regions[0].midiNotes[1].pitchOffsetCents = 37.0;
    auto engine = TestFixtures::makeEngine(); PianoRollEditor piano(p, *engine, undo, [] {});
    piano.setSize(1280, 720); piano.setRegion("keys", "phrase"); auto& canvas = piano.getNoteCanvas();
    const auto emptyPitchPixel = canvas.createComponentSnapshot(canvas.getLocalBounds()).getPixelAt(45, 1326);
    ScoreView score(p, undo, [] {}); score.setSize(1280, 720); score.setVisible(true); score.refreshScore();
    const auto displayed = score.getNoteComponentBounds("B"); REQUIRE_FALSE(displayed.isEmpty());
    INFO("A bounds: " << score.getNoteComponentBounds("A").toString().toStdString());
    INFO("B bounds: " << displayed.toString().toStdString());
    score.mouseDown(noteMouse(score, displayed.getCentreX(), displayed.getCentreY()));
    score.mouseUp(noteMouse(score, displayed.getCentreX(), displayed.getCentreY(), 0));
    REQUIRE(score.getActiveSelectedNoteId() == "B");
    REQUIRE(score.keyPressed(juce::KeyPress(juce::KeyPress::upKey)));
    CHECK(p.tracks[0].regions[0].midiNotes[0].pitch == 60);
    CHECK(p.tracks[0].regions[0].midiNotes[1].pitch == 61);
    CHECK(p.tracks[0].regions[0].midiNotes[1].pitchOffsetCents == 37.0);
    const auto raisedCanvas = canvas.createComponentSnapshot(canvas.getLocalBounds());
    CHECK(raisedCanvas.getPixelAt(45, 1326).getBrightness() > emptyPitchPixel.getBrightness());
    const auto emptyDurationPixel = raisedCanvas.getPixelAt(170, 1326);
    REQUIRE(score.keyPressed(juce::KeyPress('2')));
    CHECK(p.tracks[0].regions[0].midiNotes[1].lengthBeats == 2.0);
    CHECK(p.tracks[0].regions[0].midiNotes[1].pitchOffsetCents == 37.0);
    CHECK(canvas.createComponentSnapshot(canvas.getLocalBounds()).getPixelAt(170, 1326).getBrightness()
        > emptyDurationPixel.getBrightness());
    REQUIRE(undo.undo(p));
    REQUIRE(undo.undo(p));
    CHECK(p.tracks[0].regions[0].midiNotes[1].pitch == 60);
}

TEST_CASE("F60: changing the displayed note changes rendered pitch and duration", "[f60][notation][gui][render]") {
    auto p = phrase(); auto& track = p.tracks[0]; track.synthRelease = .01f;
    track.regions[0].startBeat = 0; track.regions[0].midiNotes = {{"heard", 60, 0, 1, .8f}};
    track.regions[0].controllerEvents.clear(); // This check isolates note duration from pedal sustain.
    UndoStack undo; ScoreView score(p, undo, [] {}); score.setSize(1280, 720); score.setSelectedNoteId("heard");
    REQUIRE(score.keyPressed(juce::KeyPress(juce::KeyPress::upKey)));
    OfflineRenderParams params; params.sampleRate = 48000; params.endBeat = 1.5;
    auto raised = OfflineRenderService::renderToBuffer(p, params); INFO(raised.errorMessage); REQUIRE(raised.success);
    REQUIRE(raised.buffer.getMagnitude(4800, 12000) > .0001f);
    const auto* samples = raised.buffer.getReadPointer(0); int crossings = 0;
    for (int i = 4801; i < 16800; ++i) if (samples[i - 1] <= 0 && samples[i] > 0) ++crossings;
    // C-sharp 4 is 277.18 Hz: about 69 positive crossings in this quarter-second.
    CHECK(crossings >= 68); CHECK(crossings <= 71);
    REQUIRE(score.keyPressed(juce::KeyPress('8')));
    CHECK(p.tracks[0].regions[0].midiNotes[0].lengthBeats == .5);
    auto shortened = OfflineRenderService::renderToBuffer(p, params); REQUIRE(shortened.success);
    CHECK(shortened.buffer.getMagnitude(18000, 512) < .00001f);
    REQUIRE(undo.undo(p)); CHECK(p.tracks[0].regions[0].midiNotes[0].lengthBeats == 1);
}

TEST_CASE("F60: keyboard copy paste creates new IDs and one reversible edit", "[f60][gui]") {
    auto p = phrase(); UndoStack undo; auto engine = TestFixtures::makeEngine();
    PianoRollEditor editor(p, *engine, undo, [] {}); editor.setRegion("keys", "phrase");
    editor.getSelectedNoteIds() = {"A"};
    REQUIRE(editor.keyPressed(juce::KeyPress('C', juce::ModifierKeys::ctrlModifier, 0)));
    REQUIRE(editor.keyPressed(juce::KeyPress('V', juce::ModifierKeys::ctrlModifier, 0)));
    REQUIRE(p.tracks[0].regions[0].midiNotes.size() == 6);
    CHECK(p.tracks[0].regions[0].midiNotes.back().id != "A");
    CHECK(p.tracks[0].regions[0].midiNotes.back().lengthBeats == Approx(0.61));
    REQUIRE(undo.undo(p));
    CHECK(p.tracks[0].regions[0].midiNotes.size() == 5);
}

TEST_CASE("F60: stale selected ID refuses the entire command", "[f60][notes]") {
    auto p = phrase(); UndoStack undo;
    REQUIRE_FALSE(undo.executeCommand(std::make_unique<TransposeMidiRegionCommand>(
        "phrase", 2, std::vector<std::string>{"A", "missing"}), p));
    CHECK(p.tracks[0].regions[0].midiNotes[0].pitch == 60);
    CHECK(undo.getLastErrorMsg().find("missing") != std::string::npos);
    CHECK_FALSE(undo.canUndo());
}

TEST_CASE("F60: real note drag previews without changing the saved performance", "[f60][gui]") {
    auto p = phrase(); UndoStack undo; auto engine = TestFixtures::makeEngine();
    PianoRollEditor editor(p, *engine, undo, [] {}); editor.setSize(1280, 720); editor.setRegion("keys", "phrase");
    auto& canvas = editor.getNoteCanvas();
    canvas.mouseDown(noteMouse(canvas, 20, 1346));
    canvas.mouseDrag(noteMouse(canvas, 40, 1326));
    CHECK(p.tracks[0].regions[0].midiNotes[0].startBeat == Approx(.13));
    CHECK(p.tracks[0].regions[0].midiNotes[0].pitch == 60);
    canvas.mouseUp(noteMouse(canvas, 40, 1326, 0));
    CHECK(p.tracks[0].regions[0].midiNotes[0].startBeat == Approx(.5));
    CHECK(p.tracks[0].regions[0].midiNotes[0].pitch == 61);
    CHECK(p.tracks[0].regions[0].midiNotes[0].lengthBeats == Approx(.61));
    CHECK(p.tracks[0].regions[0].midiNotes[1].startBeat == Approx(.47));
    REQUIRE(undo.undo(p));
    CHECK(p.tracks[0].regions[0].midiNotes[0].startBeat == Approx(.13));
}

TEST_CASE("F60: velocity gesture commits once and preserves cents", "[f60][gui]") {
    auto p = phrase(); p.tracks[0].regions[0].midiNotes[0].pitchOffsetCents = 37;
    UndoStack undo; auto engine = TestFixtures::makeEngine();
    PianoRollEditor editor(p, *engine, undo, [] {}); editor.setSize(1280, 720); editor.setRegion("keys", "phrase");
    auto& lane = editor.getControllerLane(); const auto y = lane.getHeight() * .1f;
    lane.mouseDown(noteMouse(lane, 10.4f, y)); lane.mouseDrag(noteMouse(lane, 10.4f, y));
    CHECK(p.tracks[0].regions[0].midiNotes[0].velocity == Approx(.5));
    lane.mouseUp(noteMouse(lane, 10.4f, y, 0));
    CHECK(p.tracks[0].regions[0].midiNotes[0].velocity == Approx(.9));
    CHECK(p.tracks[0].regions[0].midiNotes[0].pitchOffsetCents == 37);
    CHECK(p.tracks[0].regions[0].midiNotes[1].velocity == Approx(.75));
    REQUIRE(undo.undo(p)); CHECK(p.tracks[0].regions[0].midiNotes[0].velocity == Approx(.5));
}

TEST_CASE("F60: resize and controller gestures preserve unrelated events", "[f60][gui]") {
    auto p = phrase(); UndoStack undo; auto engine = TestFixtures::makeEngine();
    PianoRollEditor editor(p, *engine, undo, [] {}); editor.setSize(1280, 720); editor.setRegion("keys", "phrase");
    // Give A its own visible row so its right edge cannot be covered by B.
    p.tracks[0].regions[0].midiNotes[0].pitch = 61;
    auto& canvas = editor.getNoteCanvas();
    canvas.mouseDown(noteMouse(canvas, 57, 1326)); canvas.mouseDrag(noteMouse(canvas, 77, 1326));
    CHECK(p.tracks[0].regions[0].midiNotes[0].lengthBeats == Approx(.61));
    canvas.mouseUp(noteMouse(canvas, 77, 1326, 0));
    CHECK(p.tracks[0].regions[0].midiNotes[0].lengthBeats == Approx(.75));
    CHECK(p.tracks[0].regions[0].midiNotes[1].lengthBeats == Approx(1.13));
    REQUIRE(undo.undo(p));
    auto& lane = editor.getControllerLane();
    editor.getLaneSelector().setSelectedId(2, juce::sendNotificationSync);
    lane.mouseDown(noteMouse(lane, 20, 0)); lane.mouseDrag(noteMouse(lane, 40, lane.getHeight() * .5f));
    CHECK(p.tracks[0].regions[0].controllerEvents[0].beat == Approx(.25));
    lane.mouseUp(noteMouse(lane, 40, lane.getHeight() * .5f, 0));
    CHECK(p.tracks[0].regions[0].controllerEvents[0].beat == Approx(.5));
    CHECK(p.tracks[0].regions[0].controllerEvents[0].value == Approx(63.5));
    CHECK(p.tracks[0].regions[0].controllerEvents[1].beat == Approx(1.75));
    REQUIRE(undo.undo(p));
    editor.getLaneSelector().setSelectedId(3, juce::sendNotificationSync);
    lane.mouseDown(noteMouse(lane, 160, lane.getHeight() * .25f));
    lane.mouseDrag(noteMouse(lane, 180, lane.getHeight() * .5f));
    CHECK(p.tracks[0].regions[0].controllerEvents[2].value == Approx(.5));
    lane.mouseUp(noteMouse(lane, 180, lane.getHeight() * .5f, 0));
    CHECK(p.tracks[0].regions[0].controllerEvents[2].value == Approx(0));
    CHECK(p.tracks[0].regions[0].controllerEvents[2].beat == Approx(2.25));
}

TEST_CASE("F59 followup: split keyboard route gives feedback at both window sizes", "[f59repair][gui]") {
    for (const auto size : {juce::Point<int>{1280, 720}, juce::Point<int>{1920, 1080}}) {
        auto p = phrase(); UndoStack undo; auto engine = TestFixtures::makeEngine();
        auto ui = TestFixtures::makeMainComponent(p, *engine, undo);
        ui->getDeviceManager().removeAudioCallback(ui.get()); ui->setVisible(true); ui->setSize(size.x, size.y);
        float x = 0;
        for (int candidate = 0; candidate < size.x; ++candidate)
            if (std::abs(ui->getBeatForX(static_cast<float>(candidate)) - 5) < 0.03) { x = static_cast<float>(candidate); break; }
        REQUIRE(x > 0);
        const juce::Point<float> position{x, ui->trackRowCentreYForTest(0)};
        const auto now = juce::Time::getCurrentTime();
        auto source = juce::Desktop::getInstance().getMainMouseSource();
        ui->mouseDown({source, position, juce::ModifierKeys::leftButtonModifier, 1, 0, 0, 0, 0, ui.get(), ui.get(), now, position, now, 1, false});
        ui->mouseUp({source, position, juce::ModifierKeys::noModifiers, 1, 0, 0, 0, 0, ui.get(), ui.get(), now, position, now, 1, false});
        p.tracks[0].editLocked = true; engine->setPlayheadBeats(6);
        REQUIRE(ui->keyPressed(juce::KeyPress('T', juce::ModifierKeys::ctrlModifier, 0)));
        CHECK(ui->getFlashMessage().containsIgnoreCase("locked"));
        CHECK(p.tracks[0].regions.size() == 1);
        p.tracks[0].editLocked = false;
        REQUIRE(ui->keyPressed(juce::KeyPress('T', juce::ModifierKeys::ctrlModifier, 0)));
        CHECK(p.tracks[0].regions.size() == 2);
        REQUIRE(undo.undo(p)); CHECK(p.tracks[0].regions.size() == 1);
    }
}

TEST_CASE("F60: live sustain and panic release native voices", "[f60][midi]") {
    auto p = phrase(); p.tracks[0].isArmed = true; p.tracks[0].regions.clear();
    p.tracks[0].synthRelease = 0.01f;
    auto engine = TestFixtures::makeEngine(); engine->prepareToPlay(48000, 256);
    REQUIRE(syncEngineTracks(p, *engine));
    juce::AudioBuffer<float> input(2, 256), output(2, 256); input.clear();
    auto send = [&](juce::MidiMessage message) {
        juce::MidiBuffer midi; midi.addEvent(message, 0); engine->processBlock(input, output, midi);
    };
    send(juce::MidiMessage::noteOn(1, 60, 0.8f));
    send(juce::MidiMessage::controllerEvent(1, 64, 127));
    send(juce::MidiMessage::noteOff(1, 60));
    for (int i = 0; i < 12; ++i) { juce::MidiBuffer midi; engine->processBlock(input, output, midi); }
    CHECK(engine->isPitchActive(60));
    send(juce::MidiMessage::controllerEvent(1, 64, 0));
    for (int i = 0; i < 12; ++i) { juce::MidiBuffer midi; engine->processBlock(input, output, midi); }
    CHECK_FALSE(engine->isPitchActive(60));
    send(juce::MidiMessage::noteOn(1, 62, 0.8f));
    send(juce::MidiMessage::allNotesOff(1));
    for (int i = 0; i < 12; ++i) { juce::MidiBuffer midi; engine->processBlock(input, output, midi); }
    CHECK_FALSE(engine->isPitchActive(62));
}

TEST_CASE("F59 followup: keyboard edits still target the scrolled track at both sizes", "[f59repair][gui]") {
    for (const auto size : {juce::Point<int>{1280, 720}, juce::Point<int>{1920, 1080}}) {
        auto p = phrase(); const auto pattern = p.tracks.front(); p.tracks.clear();
        for (int i = 0; i < 18; ++i) {
            auto track = pattern; track.id = "track" + std::to_string(i); track.name = "Piano " + std::to_string(i + 1);
            track.rowHeight = 80; track.regions[0].id = "region" + std::to_string(i);
            for (auto& note : track.regions[0].midiNotes) note.id += track.id;
            p.tracks.push_back(track);
        }
        UndoStack undo; auto engine = TestFixtures::makeEngine(); auto ui = TestFixtures::makeMainComponent(p, *engine, undo);
        ui->getDeviceManager().removeAudioCallback(ui.get()); ui->setVisible(true); ui->setSize(size.x, size.y);
        const auto beforeY = ui->trackRowCentreYForTest(8);
        juce::MouseWheelDetails wheel{}; wheel.deltaY = -8;
        ui->mouseWheelMove(noteMouse(*ui, 600, 350, 0), wheel);
        const auto y = ui->trackRowCentreYForTest(8);
        CHECK(y < beforeY); REQUIRE(y > 150); REQUIRE(y < size.y - 100);
        float x = 0;
        for (int candidate = 0; candidate < size.x; ++candidate)
            if (std::abs(ui->getBeatForX(static_cast<float>(candidate)) - 5) < .03) { x = static_cast<float>(candidate); break; }
        REQUIRE(x > 0); ui->mouseDown(noteMouse(*ui, x, y)); ui->mouseUp(noteMouse(*ui, x, y, 0));
        REQUIRE(ui->keyPressed(juce::KeyPress(juce::KeyPress::rightKey)));
        CHECK(p.tracks[8].regions[0].startBeat > 4);
        CHECK(p.tracks[7].regions[0].startBeat == 4); CHECK(p.tracks[9].regions[0].startBeat == 4);
        REQUIRE(undo.undo(p)); CHECK(p.tracks[8].regions[0].startBeat == 4);
        auto output = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp/f60-ui-" + juce::Uuid().toString());
        REQUIRE(output.createDirectory()); auto stream = output.getChildFile("arrange.png").createOutputStream(); REQUIRE(stream);
        REQUIRE(juce::PNGImageFormat().writeImageToStream(ui->createComponentSnapshot(ui->getLocalBounds()), *stream));
        std::cout << "F60 arrangement inspection: " << output.getFullPathName() << "\n";
    }
}

TEST_CASE("F60: rendered sustain and all-notes-off follow the live controller contract", "[f60][midi][render]") {
    auto p = phrase(); auto& track = p.tracks[0]; track.synthRelease = .01f;
    auto& region = track.regions[0]; region.startBeat = 0; region.lengthBeats = 2;
    region.midiNotes = {{"held", 60, 0, .05, .8f}, {"panic", 64, .75, 1, .8f}};
    region.controllerEvents = {{"down", 0, 0, 64, 127}, {"up", .5, 0, 64, 0}, {"off", 1, 0, 123, 0}};
    OfflineRenderParams params; params.sampleRate = 48000; params.endBeat = 2;
    auto result = OfflineRenderService::renderToBuffer(p, params);
    INFO(result.errorMessage); REQUIRE(result.success);
    // At 120 BPM these independently chosen sample windows are 0.2, 0.65,
    // 0.85 and 1.4 beats: held, released, second note, panic silence.
    CHECK(result.buffer.getMagnitude(4800, 512) > .0001f);
    CHECK(result.buffer.getMagnitude(15600, 512) < .00001f);
    CHECK(result.buffer.getMagnitude(20400, 512) > .0001f);
    CHECK(result.buffer.getMagnitude(33600, 512) < .00001f);
}

TEST_CASE("F60: explicit edit audition stops when its editor closes", "[f60][gui][audition]") {
    auto p = phrase(); UndoStack undo; auto engine = TestFixtures::makeEngine();
    engine->previews().prepare(48000, 256);
    PianoRollEditor editor(p, *engine, undo, [] {}); editor.setSize(1280, 720);
    editor.setVisible(true); editor.setRegion("keys", "phrase"); editor.getSelectedNoteIds() = {"A"};
    editor.buttonClicked(&editor.getTransposeUpButton());
    CHECK(engine->previews().state().kind == PreviewKind::None);
    juce::ToggleButton* toggle = nullptr;
    for (auto* child : editor.getChildren())
        if (auto* candidate = dynamic_cast<juce::ToggleButton*>(child))
            if (candidate->getButtonText() == "Hear edits") toggle = candidate;
    REQUIRE(toggle); REQUIRE_FALSE(toggle->getToggleState());
    toggle->setToggleState(true, juce::sendNotificationSync);
    editor.buttonClicked(&editor.getTransposeUpButton());
    const auto deadline = juce::Time::getMillisecondCounterHiRes() + 5000;
    while (engine->previews().state().kind == PreviewKind::None && juce::Time::getMillisecondCounterHiRes() < deadline)
        pumpProofMessages(10);
    REQUIRE(engine->previews().state().kind == PreviewKind::Instrument);
    editor.setVisible(false);
    CHECK(engine->previews().state().kind == PreviewKind::None);
    pumpProofMessages(30);
    CHECK(engine->previews().state().kind == PreviewKind::None);
}

TEST_CASE("F60: score projection agrees with independently authored MusicXML", "[f60][notation]") {
    auto p = phrase(); auto& r = p.tracks[0].regions[0]; r.startBeat = 0; r.lengthBeats = 7;
    r.midiNotes = {{"n_dotted", 60, 0, 1.5, .6f}, {"n_triplet1", 64, 1.5, 1.0/3, .6f},
        {"n_triplet2", 65, 1.5+1.0/3, 1.0/3, .6f}, {"n_triplet3", 67, 1.5+2.0/3, 1.0/3, .6f},
        {"n_tie", 69, 3, 2, .6f}};
    p.timeSignatureMap.events = {{"a", 0, 4, 4}, {"b", 4, 3, 4}};
    std::string error;
    auto actual = juce::parseXML(ExportMusicXmlCommand::generateMusicXml(p, "keys", error));
    auto oracle = juce::parseXML(juce::File::getCurrentWorkingDirectory()
        .getChildFile("tests/fixtures/f60/independent-phrase.musicxml"));
    REQUIRE(actual); REQUIRE(oracle);
    auto* actualPart = actual->getChildByName("part");
    auto* expectedPart = oracle->getChildByName("part");
    CHECK(actualPart->getNumChildElements() == expectedPart->getNumChildElements());
    for (auto* expectedBar : expectedPart->getChildWithTagNameIterator("measure")) {
        auto* actualBar = actualPart->getChildByAttribute("number", expectedBar->getStringAttribute("number")); REQUIRE(actualBar);
        std::vector<juce::XmlElement*> actualNotes, expectedNotes;
        for (auto* n : actualBar->getChildWithTagNameIterator("note")) actualNotes.push_back(n);
        for (auto* n : expectedBar->getChildWithTagNameIterator("note")) expectedNotes.push_back(n);
        REQUIRE(actualNotes.size() == expectedNotes.size());
        for (size_t i = 0; i < expectedNotes.size(); ++i) {
            for (const auto* tag : {"duration", "pitch", "type", "dot", "rest", "time-modification"}) {
                auto* found = actualNotes[i]->getChildByName(tag); auto* expected = expectedNotes[i]->getChildByName(tag);
                REQUIRE((found != nullptr) == (expected != nullptr));
                if (expected) CHECK(found->getAllSubText() == expected->getAllSubText());
            }
            auto* tie = expectedNotes[i]->getChildByName("tie");
            REQUIRE((actualNotes[i]->getChildByName("tie") != nullptr) == (tie != nullptr));
            if (tie) CHECK(actualNotes[i]->getChildByName("tie")->getStringAttribute("type") == tie->getStringAttribute("type"));
            auto* expectedNotation = expectedNotes[i]->getChildByName("notations");
            if (expectedNotation) for (auto* mark : expectedNotation->getChildIterator()) {
                auto* notation = actualNotes[i]->getChildByName("notations"); REQUIRE(notation);
                auto* found = notation->getChildByName(mark->getTagName()); REQUIRE(found);
                CHECK(found->getStringAttribute("type") == mark->getStringAttribute("type"));
            }
        }
    }
}

TEST_CASE("F60: notation shows chromatic accidentals and cancelling naturals", "[f60][notation]") {
    auto p = phrase(); auto& region = p.tracks[0].regions[0]; region.startBeat = 0;
    region.midiNotes = {{"sharp", 61, 0, 1, .6f}, {"natural", 60, 1, 1, .6f}, {"f", 65, 2, 1, .6f}};
    std::string error; auto xml = juce::parseXML(ExportMusicXmlCommand::generateMusicXml(p, "keys", error));
    REQUIRE(xml); auto* bar = xml->getChildByName("part")->getChildByName("measure");
    REQUIRE(bar->getChildByAttribute("id", "sharp")->getChildByName("accidental"));
    REQUIRE(bar->getChildByAttribute("id", "natural")->getChildByName("accidental"));
    CHECK(bar->getChildByAttribute("id", "sharp")->getChildByName("accidental")->getAllSubText() == "sharp");
    CHECK(bar->getChildByAttribute("id", "natural")->getChildByName("accidental")->getAllSubText() == "natural");
    p.keyRoot = "G";
    xml = juce::parseXML(ExportMusicXmlCommand::generateMusicXml(p, "keys", error)); REQUIRE(xml);
    bar = xml->getChildByName("part")->getChildByName("measure");
    CHECK(bar->getChildByName("attributes")->getChildByName("key")->getChildByName("fifths")->getAllSubText() == "1");
    REQUIRE(bar->getChildByAttribute("id", "f")->getChildByName("accidental"));
    CHECK(bar->getChildByAttribute("id", "f")->getChildByName("accidental")->getAllSubText() == "natural");
}

TEST_CASE("F60: same-time controller order keeps the final pedal value", "[f60][midi][render]") {
    auto p = phrase(); auto& track = p.tracks[0]; track.synthRelease = .01f;
    auto& region = track.regions[0]; region.startBeat = 0;
    region.midiNotes = {{"held", 60, 0, .05, .8f}}; region.controllerEvents.clear();
    for (int i = 0; i < 64; ++i)
        region.controllerEvents.push_back({"cc" + std::to_string(i), 0, 0, 64, i == 63 ? 127.0f : 0.0f});
    OfflineRenderParams params; params.sampleRate = 48000; params.endBeat = 1;
    auto result = OfflineRenderService::renderToBuffer(p, params); REQUIRE(result.success);
    // The final source event is pedal down, so the short note is still sounding.
    CHECK(result.buffer.getMagnitude(4800, 512) > .0001f);
}

TEST_CASE("F60: existing source IDs containing the fragment delimiter remain clickable", "[f60][notation][gui]") {
    auto p = phrase(); p.tracks[0].regions[0].startBeat = 0;
    // A whole note has no stem: hit bounds must include the referenced notehead glyph.
    p.tracks[0].regions[0].midiNotes = {{"one__score_saved", 60, 0, 4, .6f}};
    UndoStack undo; ScoreView score(p, undo, [] {}); score.setSize(1280, 720); score.setVisible(true); score.refreshScore();
    const auto bounds = score.getNoteComponentBounds("one__score_saved"); REQUIRE_FALSE(bounds.isEmpty());
    score.mouseDown(noteMouse(score, bounds.getCentreX(), bounds.getCentreY()));
    REQUIRE(score.getActiveSelectedNoteId() == "one__score_saved");
    REQUIRE(score.keyPressed(juce::KeyPress(juce::KeyPress::upKey)));
    CHECK(p.tracks[0].regions[0].midiNotes[0].pitch == 61);
}

namespace {
/** Collect continuation identities while independently requiring every XML note ID to be unique. */
std::vector<std::string> collisionContinuationIds(const ProjectState& project) {
    std::string error; const auto xml = juce::parseXML(ExportMusicXmlCommand::generateMusicXml(project, "keys", error));
    INFO(error); REQUIRE(xml); auto* part = xml->getChildByName("part"); REQUIRE(part);
    std::vector<std::string> all, continuations;
    for (auto* measure : part->getChildIterator()) for (auto* note : measure->getChildIterator()) {
        const auto id = note->getStringAttribute("id").toStdString(); if (id.empty()) continue;
        INFO("Duplicate score ID: " << id);
        REQUIRE(std::find(all.begin(), all.end(), id) == all.end()); all.push_back(id);
        const int bar = measure->getIntAttribute("number");
        if (bar == 2 || bar == 9) continuations.push_back(id);
    }
    REQUIRE(all.size() == 17); REQUIRE(continuations.size() == 2);
    return continuations;
}
}

TEST_CASE("F60: tied fragments cannot collide with source IDs or select a neighboring note", "[f60][notation][gui][f60_id_collision]") {
    auto p = phrase(); auto& region = p.tracks[0].regions[0]; region.startBeat = 0; region.lengthBeats = 60;
    region.controllerEvents.clear();
    region.midiNotes = {{"held", 60, 0, 60, .6f}, {"held__score_96", 64, .5, .25, .5f},
        {"held__score_96_", 67, 1, .25, .5f}};
    const auto continuations = collisionContinuationIds(p); UndoStack undo;
    ScoreView score(p, undo, [] {}); score.setSize(1280, 720); score.setVisible(true); score.refreshScore();
    for (const auto& id : continuations) {
        const auto bounds = score.getNoteComponentBounds(id); REQUIRE_FALSE(bounds.isEmpty());
        score.mouseDown(noteMouse(score, bounds.getCentreX(), bounds.getCentreY()));
        score.mouseUp(noteMouse(score, bounds.getCentreX(), bounds.getCentreY(), 0));
        REQUIRE(score.getActiveSelectedNoteId() == "held");
        if (id == continuations.back()) {
            auto output = juce::File::getCurrentWorkingDirectory().getChildFile("tests/temp/f60-score-id-" + juce::Uuid().toString());
            REQUIRE(output.createDirectory()); auto stream = output.getChildFile("score.png").createOutputStream(); REQUIRE(stream);
            REQUIRE(juce::PNGImageFormat().writeImageToStream(score.createComponentSnapshot(score.getLocalBounds(), true, 2.0f), *stream));
            std::cout << "F60 tied selection inspection: " << output.getFullPathName() << "\n";
        }
        REQUIRE(score.keyPressed(juce::KeyPress(juce::KeyPress::upKey)));
        CHECK(p.tracks[0].regions[0].midiNotes[0].pitch == 61);
        CHECK(p.tracks[0].regions[0].midiNotes[0].lengthBeats == 60);
        CHECK(p.tracks[0].regions[0].midiNotes[1].pitch == 64);
        CHECK(p.tracks[0].regions[0].midiNotes[2].pitch == 67);
        REQUIRE(undo.undo(p)); score.refreshScore();
    }
}

TEST_CASE("F60: same-block native panic follows onset in live and scheduled playback", "[f60][midi][render][reviewrepair]") {
    // 120 BPM: beat .005 is sample 120 (2.5 ms), within the first block.
    // The 5 ms panic release must be silent by sample 4800 (100 ms).
    for (const int controller : {120, 123}) {
        INFO(controller);
        auto p = phrase(); auto& track = p.tracks[0]; track.synthRelease = .01f;
        auto& region = track.regions[0]; region.startBeat = 0; region.lengthBeats = 2;
        region.midiNotes = {{"on", 60, 0, 1, .8f}};
        region.controllerEvents = {{"panic", .005, 0, controller, 0}};
        OfflineRenderParams params; params.sampleRate = 48000; params.endBeat = 2;
        auto result = OfflineRenderService::renderToBuffer(p, params);
        INFO(result.errorMessage); REQUIRE(result.success);
        CHECK(result.buffer.getMagnitude(0, 120) > .00001f);
        CHECK(result.buffer.getMagnitude(4800, 512) < .0001f);

        track.isArmed = true; track.regions.clear();
        auto engine = TestFixtures::makeEngine(); engine->prepareToPlay(48000, 256);
        REQUIRE(syncEngineTracks(p, *engine));
        juce::AudioBuffer<float> input(2, 256), output(2, 256); input.clear();
        juce::MidiBuffer midi;
        midi.addEvent(juce::MidiMessage::noteOn(1, 60, .8f), 0);
        midi.addEvent(juce::MidiMessage::controllerEvent(1, controller, 0), 120);
        engine->processBlock(input, output, midi);
        CHECK(output.getMagnitude(0, 120) > .00001f);
        for (int i = 0; i < 20; ++i) {
            juce::MidiBuffer empty; engine->processBlock(input, output, empty);
        }
        CHECK(output.getMagnitude(0, 256) < .0001f);
        CHECK_FALSE(engine->isPitchActive(60));
    }
}

TEST_CASE("F60: score admission reason is visible and clears after recovery", "[f60][notation][gui][reviewrepair]") {
    auto p = phrase(); auto& region = p.tracks[0].regions[0];
    region.startBeat = 0; region.midiNotes.clear();
    for (int i = 0; i < 17; ++i)
        region.midiNotes.push_back({"voice" + std::to_string(i), 48 + i, 0, 1, .6f});
    UndoStack undo; ScoreView score(p, undo, [] {});
    score.setSize(1280, 720); score.setVisible(true); score.refreshScore();
    auto showsReason = [&] {
        for (auto* child : score.getChildren())
            if (auto* label = dynamic_cast<juce::Label*>(child))
                if (label->isVisible() && label->getText().contains("16 overlapping voices")) return true;
        return false;
    };
    REQUIRE(showsReason());
    region.midiNotes.resize(1); score.refreshScore();
    CHECK_FALSE(showsReason());
    CHECK_FALSE(score.getNoteComponentBounds("voice0").isEmpty());
}
