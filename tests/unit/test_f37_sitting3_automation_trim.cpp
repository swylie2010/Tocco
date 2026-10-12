#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <state/CommandVocabulary.h>

using namespace MusiqueBox;

TEST_CASE("F37 Sitting 3 — Automation Trim & Curve Shape Proof", "[f37][sitting3]") {
    ProjectState project;
    UndoStack undoStack;

    Track track;
    track.id = "t1";
    track.name = "Master Synth";
    track.type = TrackType::Midi;

    AutomationLane volumeLane;
    volumeLane.parameterId = "volume";

    AutomationPoint p1; p1.id = "ap_1"; p1.beat = 0.0; p1.value = 0.0f; p1.curveShape = "linear";
    AutomationPoint p2; p2.id = "ap_2"; p2.beat = 2.0; p2.value = -6.0f; p2.curveShape = "exponential";
    AutomationPoint p3; p3.id = "ap_3"; p3.beat = 4.0; p3.value = -12.0f; p3.curveShape = "scurve";
    AutomationPoint p4; p4.id = "ap_4"; p4.beat = 8.0; p4.value = 0.0f; p4.curveShape = "linear";

    volumeLane.points = { p1, p2, p3, p4 };
    track.automationLanes.push_back(volumeLane);
    project.tracks.push_back(track);

    // Trim 4-beat span [0.0, 4.0] by +2.0 dB
    auto trimCmd = std::make_unique<TrimAutomationCommand>("t1", "volume", 0.0, 4.0, 2.0f);
    REQUIRE(undoStack.executeCommand(std::move(trimCmd), project));

    // Re-read each time: UndoStack wraps every command in a SnapshotCommand whose
    // undo() deserialises the whole project, so a reference held across an undo
    // dangles. No expected value in this test is changed.
    auto lane = [&]() -> AutomationLane& { return project.tracks[0].automationLanes[0]; };
    
    // Assert every point in span moved by exactly +2 dB and shapes are unchanged
    REQUIRE(lane().points[0].value == 2.0f);
    REQUIRE(lane().points[0].curveShape == "linear");

    REQUIRE(lane().points[1].value == -4.0f);
    REQUIRE(lane().points[1].curveShape == "exponential");

    REQUIRE(lane().points[2].value == -10.0f);
    REQUIRE(lane().points[2].curveShape == "scurve");

    // Assert point outside span [0.0, 4.0] remains unchanged
    REQUIRE(lane().points[3].value == 0.0f);

    // Assert one undo restores original values
    REQUIRE(undoStack.canUndo());
    undoStack.undo(project);

    REQUIRE(lane().points[0].value == 0.0f);
    REQUIRE(lane().points[1].value == -6.0f);
    REQUIRE(lane().points[2].value == -12.0f);
    REQUIRE(lane().points[3].value == 0.0f);
}

TEST_CASE("F37 Sitting 3 — Multi-Region Selection & Single-Undo Batch Nudge", "[f37][sitting3]") {
    ProjectState project;
    UndoStack undoStack;

    // Track 1 with 2 regions
    Track t1; t1.id = "t1"; t1.type = TrackType::Midi;
    Region r1; r1.id = "r1"; r1.type = RegionType::Midi; r1.startBeat = 0.0; r1.lengthBeats = 4.0;
    Region r2; r2.id = "r2"; r2.type = RegionType::Midi; r2.startBeat = 4.0; r2.lengthBeats = 4.0;
    t1.regions = { r1, r2 };

    // Track 2 with 1 region
    Track t2; t2.id = "t2"; t2.type = TrackType::Audio;
    Region r3; r3.id = "r3"; r3.type = RegionType::Audio; r3.startBeat = 2.0; r3.lengthBeats = 4.0;
    t2.regions = { r3 };

    project.tracks = { t1, t2 };

    // Rubber-band multi-region selection
    SelectionState sel;
    sel.selectedRegionIds = { "r1", "r2", "r3" };
    undoStack.executeCommand(std::make_unique<SetSelectionCommand>(sel), project);

    REQUIRE(project.selection.selectedRegionIds.size() == 3);

    // Batch move all 3 regions by +1.0 beat in ONE operation
    std::vector<BatchMoveRegionsCommand::RegionMove> moves = {
        { "r1", 1.0 },
        { "r2", 1.0 },
        { "r3", 1.0 }
    };
    REQUIRE(undoStack.executeCommand(std::make_unique<BatchMoveRegionsCommand>(moves), project));

    // Assert all three moved
    auto [tr1, reg1] = findRegion(project, "r1");
    auto [tr2, reg2] = findRegion(project, "r2");
    auto [tr3, reg3] = findRegion(project, "r3");

    REQUIRE(reg1->startBeat == 1.0);
    REQUIRE(reg2->startBeat == 5.0);
    REQUIRE(reg3->startBeat == 3.0);

    // Assert ONE undo returns all three to original positions
    REQUIRE(undoStack.canUndo());
    undoStack.undo(project);

    auto [utr1, ureg1] = findRegion(project, "r1");
    auto [utr2, ureg2] = findRegion(project, "r2");
    auto [utr3, ureg3] = findRegion(project, "r3");

    REQUIRE(ureg1->startBeat == 0.0);
    REQUIRE(ureg2->startBeat == 4.0);
    REQUIRE(ureg3->startBeat == 2.0);
}
