#include <catch2/catch_test_macros.hpp>
#include <ui/TempoLaneComponent.h>
#include <state/UndoStack.h>
#include <state/CommandVocabulary.h>
#include <engine/AudioEngine.h>
#include <fstream>
#include <string>

#include "TestFixtures.h"

using namespace MusiqueBox;

static juce::MouseEvent createMockMouseEvent(float x, float y, juce::ModifierKeys mods = juce::ModifierKeys(), int clickCount = 1, juce::Component* comp = nullptr) {
    auto source = juce::Desktop::getInstance().getMainMouseSource();
    return juce::MouseEvent(source,
                            juce::Point<float>(x, y),
                            mods,
                            1.0f,
                            0.0f, 0.0f,
                            0.0f, 0.0f,
                            comp, comp,
                            juce::Time::getCurrentTime(),
                            juce::Point<float>(x, y),
                            juce::Time::getCurrentTime(),
                            clickCount, false);
}

TEST_CASE("F32 Sitting 3 - Tempo Lane GUI Mouse Interactions", "[f32][gui]") {
    ProjectState project;
    project.tempoMap.events.push_back({"te_0", 0.0, 120.0, TempoCurveType::Step});
    UndoStack undoStack;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    TimelineTransform transform;
    transform.timelineStartX = 0.0f;
    transform.pixelsPerBeat = 50.0f; // 50px per beat

    TempoLaneComponent tempoLane(project, undoStack, engine, transform);
    tempoLane.setBounds(0, 0, 1000, 40);

    // Initial state: 1 default event at beat 0
    REQUIRE(project.tempoMap.events.size() == 1);
    REQUIRE(project.tempoMap.events[0].startBeat == 0.0);
    REQUIRE(project.tempoMap.events[0].bpm == 120.0);

    // 1. Double click on empty area (x=200, y=20) -> AddTempoEventCommand at beat 4.0
    tempoLane.mouseDown(createMockMouseEvent(200.0f, 20.0f, juce::ModifierKeys(), 2, &tempoLane));
    REQUIRE(project.tempoMap.events.size() == 2);
    REQUIRE(project.tempoMap.events[1].startBeat == 4.0);

    std::string addedId = project.tempoMap.events[1].id;

    // 2. Drag the added node (x=200, y=20 -> x=300, y=10)
    tempoLane.mouseDown(createMockMouseEvent(200.0f, 20.0f, juce::ModifierKeys::leftButtonModifier, 1, &tempoLane));
    tempoLane.mouseDrag(createMockMouseEvent(300.0f, 10.0f, juce::ModifierKeys::leftButtonModifier, 1, &tempoLane));
    tempoLane.mouseUp(createMockMouseEvent(300.0f, 10.0f, juce::ModifierKeys::leftButtonModifier, 1, &tempoLane));

    // Beat should now be 6.0 (300px / 50px_per_beat)
    REQUIRE(project.tempoMap.events[1].startBeat == 6.0);

    // 3. Double click on existing node to toggle curve to LinearRamp
    tempoLane.mouseDown(createMockMouseEvent(300.0f, 10.0f, juce::ModifierKeys(), 2, &tempoLane));
    REQUIRE(project.tempoMap.events[1].curveType == TempoCurveType::LinearRamp);

    // 4. Right click on a node OPENS A MENU and destroys nothing.
    //
    //    CHANGED BY F32c SITTING 2, deliberately, and this is the record of it.
    //    Until then a right-click deleted the tempo change under the cursor
    //    outright, with no menu, no label and no confirmation -- the whole
    //    component held one piece of text, " (Ramp)". The assertion below used to
    //    read `events.size() == 1` here, and it was pinning that behaviour.
    //    It now pins the opposite: a right-click leaves the song alone.
    tempoLane.mouseDown(createMockMouseEvent(300.0f, 10.0f, juce::ModifierKeys::rightButtonModifier, 1, &tempoLane));
    REQUIRE(project.tempoMap.events.size() == 2);

    // 5. Deleting is still reachable, still one click away, and still undoable --
    //    now through a row with words on it.
    REQUIRE(tempoLane.performMenuAction(TempoLaneComponent::kDeleteTempoChange, 1, 0.0, 0.0));
    REQUIRE(project.tempoMap.events.size() == 1);

    REQUIRE(undoStack.undo(project));
    REQUIRE(project.tempoMap.events.size() == 2);
}

TEST_CASE("F32 Sitting 3 - Time Signature Events & Project Transpose", "[f32][transpose][time_sig]") {
    ProjectState project;
    UndoStack undoStack;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;

    // 1. Time signature command
    SetTimeSignatureEventCommand setSigCmd(8.0, 3, 4);
    REQUIRE(setSigCmd.execute(project));
    REQUIRE(project.timeSignatureMap.getTimeSignatureAtBeat(10.0).numerator == 3);
    REQUIRE(setSigCmd.undo(project));
    REQUIRE(project.timeSignatureMap.getTimeSignatureAtBeat(10.0).numerator == 4);

    // 2. Project Transpose Command
    SetProjectTransposeCommand setTransposeCmd(+3);
    REQUIRE(setTransposeCmd.execute(project));
    REQUIRE(project.projectTranspose == 3);
    engine.syncProjectGlobalState(project);
    REQUIRE(engine.getProjectTranspose() == 3);

    REQUIRE(setTransposeCmd.undo(project));
    REQUIRE(project.projectTranspose == 0);
    engine.syncProjectGlobalState(project);
    REQUIRE(engine.getProjectTranspose() == 0);
}

TEST_CASE("F32 Sitting 3 - Apology String Removal Verification", "[f32][apology]") {
    std::ifstream file("src/state/CommandVocabulary.h");
    REQUIRE(file.is_open());
    std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    REQUIRE(content.find("Tocco currently plays one tempo; timing will drift") == std::string::npos);
}
