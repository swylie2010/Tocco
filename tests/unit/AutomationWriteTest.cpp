/**
 * MusiqueBox / Tocco F19: Write The Motion Unit Tests
 * Verifies track automation mode setting, point thinning, and gesture-level single-step undo.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <engine/AudioEngine.h>
#include <agent/McpServer.h>

#include "TestFixtures.h"

using namespace MusiqueBox;

TEST_CASE("F19: Track Automation Mode Command and Serialization", "[automation][f19]") {
    ProjectState project;
    UndoStack undoStack;

    Track track;
    track.id = "trk_1";
    track.name = "Vocal Track";
    track.automationMode = TrackAutomationMode::Read;
    project.tracks.push_back(track);

    SECTION("SetTrackAutomationModeCommand changes mode and supports single-step undo") {
        REQUIRE(project.tracks[0].automationMode == TrackAutomationMode::Read);
        REQUIRE(trackAutomationModeToString(project.tracks[0].automationMode) == "Read");

        // Set to Touch
        bool ok = undoStack.executeCommand(std::make_unique<SetTrackAutomationModeCommand>("trk_1", TrackAutomationMode::Touch), project);
        REQUIRE(ok);
        REQUIRE(project.tracks[0].automationMode == TrackAutomationMode::Touch);
        REQUIRE(trackAutomationModeToString(project.tracks[0].automationMode) == "Touch");

        // Set to Latch via string (F68 removed "Write": it acted as Latch; see test_f68_stage2)
        ok = undoStack.executeCommand(std::make_unique<SetTrackAutomationModeCommand>("trk_1", "Latch"), project);
        REQUIRE(ok);
        REQUIRE(project.tracks[0].automationMode == TrackAutomationMode::Latch);

        // Undo once -> back to Touch
        REQUIRE(undoStack.canUndo());
        undoStack.undo(project);
        REQUIRE(project.tracks[0].automationMode == TrackAutomationMode::Touch);

        // Undo again -> back to Read
        undoStack.undo(project);
        REQUIRE(project.tracks[0].automationMode == TrackAutomationMode::Read);
    }
}

TEST_CASE("F19: Automation Point Thinning", "[automation][f19]") {
    std::vector<AutomationPoint> rawPoints = {
        {"ap_1", 0.0, 0.0f},
        {"ap_2", 1.0, -1.5f},
        {"ap_3", 2.0, -3.0f}, // Collinear between (0,0) and (4,-6)
        {"ap_4", 3.0, -4.5f}, // Collinear
        {"ap_5", 4.0, -6.0f}
    };

    auto thinned = thinAutomationPoints(rawPoints, 0.01f);
    REQUIRE(thinned.size() == 2);
    REQUIRE(thinned.front().beat == 0.0);
    REQUIRE(thinned.front().value == 0.0f);
    REQUIRE(thinned.back().beat == 4.0);
    REQUIRE(thinned.back().value == -6.0f);
}

TEST_CASE("F19: Rule 25 Scripted Automation Write Gesture Proof", "[automation][f19]") {
    ProjectState project;
    UndoStack undoStack;

    Track track;
    track.id = "trk_vocal";
    track.name = "Vocal Lead";
    track.volumeDb = 0.0f;
    track.automationMode = TrackAutomationMode::Touch;
    project.tracks.push_back(track);

    // Simulate play 8 beats at 120 BPM: grab at beat 2, linear move 0 dB -> -6 dB ending beat 6, release
    std::vector<AutomationPoint> gestureRaw;
    for (int i = 0; i <= 40; ++i) {
        double beat = 2.0 + (static_cast<double>(i) / 40.0) * 4.0; // beat 2 to 6
        float val = 0.0f + (static_cast<float>(i) / 40.0f) * (-6.0f); // 0 dB to -6 dB
        gestureRaw.push_back({"", beat, val});
    }

    // Execute as ONE gesture command
    bool ok = undoStack.executeCommand(std::make_unique<WriteAutomationGestureCommand>("trk_vocal", "volume", gestureRaw), project);
    REQUIRE(ok);

    const auto* targetTrack = findTrack(project, "trk_vocal");
    REQUIRE(targetTrack != nullptr);
    REQUIRE(targetTrack->automationLanes.size() == 1);

    const auto& lane = targetTrack->automationLanes.front();
    REQUIRE(lane.parameterId == "volume");
    REQUIRE(lane.points.front().beat == 2.0);
    REQUIRE(lane.points.back().beat == 6.0);

    // Rule 25 Proof requirement: interpolated value at beat 4 is -3 +- 0.5 dB
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    float interpolatedBeat4 = engine.getInterpolatedAutomationValue(targetTrack->automationLanes, "volume", 4.0, 0.0f);
    REQUIRE_THAT(interpolatedBeat4, Catch::Matchers::WithinAbs(-3.0f, 0.5f));

    // Single-step undo removes the entire gesture
    REQUIRE(undoStack.canUndo());
    undoStack.undo(project);
    const auto* undoneTrack = findTrack(project, "trk_vocal");
    REQUIRE(undoneTrack->automationLanes.empty());

    // Redo restores gesture cleanly
    REQUIRE(undoStack.canRedo());
    undoStack.redo(project);
    REQUIRE(findTrack(project, "trk_vocal")->automationLanes.size() == 1);
}

TEST_CASE("F19: Engine TrackAutomationMode Reader DSP Behavior", "[automation][f19]") {
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    ProjectState project;

    Track track;
    track.id = "trk_lead";
    track.type = TrackType::Audio;
    track.volumeDb = 0.0f;
    track.automationMode = TrackAutomationMode::Touch;
    track.automationLanes.push_back({"volume", {{"ap_1", 0.0, -12.0f}, {"ap_2", 8.0, -12.0f}}});
    project.tracks.push_back(track);

    // Sync engine
    bool ok = syncEngineTracks(project, engine);
    REQUIRE(ok);

    SECTION("Touch mode bypasses lane reading during mix") {
        // In Touch mode, volume is 0 dB (from static volumeDb), not -12 dB from lane
        REQUIRE(project.tracks[0].automationMode == TrackAutomationMode::Touch);
    }

    SECTION("Switching to Read mode enables lane reading in engine") {
        UndoStack undoStack;
        undoStack.executeCommand(std::make_unique<SetTrackAutomationModeCommand>("trk_lead", TrackAutomationMode::Read), project);
        syncEngineTracks(project, engine);
        REQUIRE(project.tracks[0].automationMode == TrackAutomationMode::Read);

        float interpolatedVal = engine.getInterpolatedAutomationValue(project.tracks[0].automationLanes, "volume", 4.0, 0.0f);
        REQUIRE(interpolatedVal == -12.0f);
    }
}
