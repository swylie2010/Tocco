/** F67 -- the person's route: the Sound Controls block in the window's sidebar.
 *
 * WHY: a command an agent can run but no person can reach is not a feature (F33c's lesson,
 * and Sowily's "a feature he can't see is a defect"). These tests drive the SAME objects a
 * click reaches -- the knob, the pad, the switch, the arpeggiator choices and Capture as
 * MIDI -- inside a real MainComponent, and check the song changed exactly as the agent's
 * tool would change it, with one Undo per gesture.
 *
 * Cost: constructs one MainComponent per case (no size given, so the loop browser does not
 * scan); no audio rendered; no files written.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <engine/AudioEngine.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <ui/MainComponent.h>
#include "TestFixtures.h"

using namespace MusiqueBox;
using Catch::Approx;

namespace {

struct Window {
    ProjectState song;
    UndoStack undo{50};
    std::unique_ptr<AudioEngine> engine{TestFixtures::makeEngine()};
    std::unique_ptr<MainComponent> ui;

    explicit Window(const std::string& patch) {
        song.projectFilePath = juce::File::getCurrentWorkingDirectory().getChildFile("f67_gui.tocco").getFullPathName().toStdString();
        REQUIRE(undo.executeCommand(std::make_unique<AddTrackCommand>("keys", "Keys", TrackType::Midi), song));
        REQUIRE(undo.executeCommand(std::make_unique<SetTrackInstrumentCommand>(nullptr, "keys", patch), song));
        Region r; r.id = "r1"; r.type = RegionType::Midi; r.lengthBeats = 4.0;
        r.midiNotes = {{"a", 60, 0.0, 2.0, 0.8f}, {"b", 64, 0.0, 2.0, 0.8f}};
        findTrack(song, "keys")->regions = {r};
        ui = TestFixtures::makeMainComponent(song, *engine, undo);
        ui->setActiveTrackForTest("keys");
    }
    SoundControlsBlock& block() { return ui->soundControlsForTest(); }
    Track& keys() { return *findTrack(song, "keys"); }
};

} // namespace

TEST_CASE("F67 GUI: a MIDI track offers its patch's controls by name, with what each one does", "[f67][f67_gui][gui]") {
    Window w("piano_felt");
    // The sidebar shows one button (it does not scroll); the block opens in its own window.
    REQUIRE(w.ui->soundControlsButtonForTest().isVisible());
    CHECK(w.ui->soundControlsButtonForTest().getButtonText() == "Sound controls (2)  |  Arpeggiator");
    CHECK(w.block().headingForTest() == "Sound controls: Felt Piano");
    REQUIRE(w.block().knobForTest("felt") != nullptr);
    REQUIRE(w.block().knobForTest("room") != nullptr);
    CHECK(w.block().statusForTest("felt") == "Soft and dark felt, or more of the hammer");
}

TEST_CASE("F67 GUI: the sidebar button opens the controls in their own window, named for the track", "[f67][f67_gui][gui]") {
    Window w("piano_felt");
    auto& button = w.ui->soundControlsButtonForTest();
    REQUIRE(button.onClick);
    button.onClick();   // what a click runs (triggerClick posts it; these tests have no message loop)
    auto* window = dynamic_cast<juce::DialogWindow*>(w.block().getTopLevelComponent());
    REQUIRE(window != nullptr);   // the block now lives in a window of its own, not in the sidebar
    CHECK(window->getName() == "Sound controls: Keys");
    CHECK(window->isVisible());
    CHECK_FALSE(window->isCurrentlyModal());   // keys and Play still reach the song while it is open
    button.onClick();   // a second click shows the same window, never a second one
    CHECK(dynamic_cast<juce::DialogWindow*>(w.block().getTopLevelComponent()) == window);
}

TEST_CASE("F67 GUI: Escape pressed inside the controls window cancels a drag", "[f67][f67_gui][gui]") {
    // When the window has focus the key reaches the block, not MainComponent.
    Window w("piano_felt");
    auto* knob = w.block().knobForTest("room");
    REQUIRE(knob != nullptr);
    const auto before = w.undo.getUndoSize();
    knob->onDragStart();
    knob->setValue(1.0, juce::sendNotificationSync);
    CHECK(w.block().keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)));
    knob->onDragEnd();
    CHECK(findPatchControl(w.keys().patchControls, "room")->value == Approx(0.45f).margin(1e-4));
    CHECK(w.undo.getUndoSize() == before);
    CHECK_FALSE(w.block().keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)));   // no drag: not consumed
}

TEST_CASE("F67 GUI: turning a knob and letting go is one Undo step, the same as the agent's set_patch_control", "[f67][f67_gui][gui]") {
    Window w("piano_felt");
    auto* knob = w.block().knobForTest("felt");
    REQUIRE(knob != nullptr);
    const auto before = w.undo.getUndoSize();
    knob->onDragStart();
    knob->setValue(0.9, juce::sendNotificationSync);   // the drag
    CHECK(findPatchControl(w.keys().patchControls, "felt")->value == Approx(0.5f));   // the song is untouched mid-drag
    knob->onDragEnd();
    CHECK(findPatchControl(w.keys().patchControls, "felt")->value == Approx(0.9f));
    CHECK(w.undo.getUndoSize() == before + 1);
    REQUIRE(w.undo.undo(w.song));
    CHECK(findPatchControl(w.keys().patchControls, "felt")->value == Approx(0.5f));
}

TEST_CASE("F67 GUI: dragging the pad sets both of its sounds at once", "[f67][f67_gui][gui]") {
    Window w("piano_concert_hall");
    auto* pad = w.block().padForTest("hall");
    REQUIRE(pad != nullptr);
    pad->onGrab();
    pad->onMove(0.2f, 0.9f);
    pad->onLetGo(0.25f, 1.0f);
    const auto* hall = findPatchControl(w.keys().patchControls, "hall");
    CHECK(hall->value == Approx(0.25f));
    CHECK(hall->valueY == Approx(1.0f));
}

TEST_CASE("F67 GUI: a switch turns its effect on and off", "[f67][f67_gui][gui]") {
    Window w("eg_clean_chorus");
    auto* toggle = w.block().switchForTest("chorus");
    REQUIRE(toggle != nullptr);
    CHECK(toggle->getToggleState());
    toggle->setToggleState(false, juce::dontSendNotification);
    toggle->onClick();
    const auto r = resolvePatchControl(w.keys(), *findPatchControl(w.keys().patchControls, "chorus"));
    CHECK(r[0].actual == Approx(1.0f));   // the chorus is bypassed
}

TEST_CASE("F67 GUI: the arpeggiator block turns it on with named choices and Capture as MIDI makes the take", "[f67][f67_gui][gui]") {
    Window w("saw_lead");
    w.song.selection.selectedRegionIds = {"r1"};
    w.ui->setActiveTrackForTest("keys");
    CHECK_FALSE(w.block().captureForTest().isEnabled());   // off: nothing to capture yet
    w.block().arpOnForTest().setToggleState(true, juce::dontSendNotification);
    w.block().arpOnForTest().onClick();
    REQUIRE(w.keys().arpeggiator.enabled);
    w.block().rateForTest().setSelectedId(3, juce::sendNotificationSync);   // "1/16 notes"
    CHECK(w.keys().arpeggiator.rate == ArpRate::Sixteenth);
    w.block().gateForTest().setSelectedId(4, juce::sendNotificationSync);   // "Legato (100%)"
    CHECK(w.keys().arpeggiator.gate == Approx(1.0f));
    CHECK(w.keys().regions[0].midiNotes.size() == 2);                       // the chord itself never changes
    REQUIRE(w.block().captureForTest().isEnabled());
    w.block().captureForTest().onClick();
    CHECK(w.keys().regions[0].takes.size() == 2);
    CHECK(w.keys().regions[0].midiNotes.size() == 8);   // 2 beats of 1/16 notes over the held chord
}

TEST_CASE("F67 GUI: Escape in the middle of a drag cancels it and changes nothing", "[f67][f67_gui][gui]") {
    Window w("piano_felt");
    auto* knob = w.block().knobForTest("room");
    REQUIRE(knob != nullptr);
    const auto before = w.undo.getUndoSize();
    knob->onDragStart();
    knob->setValue(1.0, juce::sendNotificationSync);
    CHECK(w.ui->keyPressed(juce::KeyPress(juce::KeyPress::escapeKey)));
    knob->onDragEnd();   // the mouse comes up after Escape: nothing more happens
    CHECK(findPatchControl(w.keys().patchControls, "room")->value == Approx(0.45f).margin(1e-4));
    CHECK(w.undo.getUndoSize() == before);
}
