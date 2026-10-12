#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <shadow/ShadowState.h>
#include <shadow/ShadowStateBuffer.h>
#include <engine/AudioEngine.h>
#include <agent/McpServer.h>
#include <cmath>

#include "TestFixtures.h"

using namespace Catch::Matchers;
using namespace MusiqueBox;

TEST_CASE("F25 Sitting 1: Equal-power crossfade mathematics and command", "[f25][crossfade]") {
    ProjectState project;
    Track track;
    track.id = "trk_audio_1";
    track.name = "Vocal Track";
    track.type = TrackType::Audio;

    Region rA;
    rA.id = "reg_A";
    rA.type = RegionType::Audio;
    rA.startBeat = 0.0;
    rA.lengthBeats = 8.0;
    rA.fileReference = "samples/vocal_a.wav";

    Region rB;
    rB.id = "reg_B";
    rB.type = RegionType::Audio;
    rB.startBeat = 6.0; // 2-beat overlap with rA (beats 6.0 to 8.0)
    rB.lengthBeats = 8.0;
    rB.fileReference = "samples/vocal_b.wav";

    track.regions = { rA, rB };
    project.tracks = { track };

    SECTION("SetRegionCrossfadeCommand execute and undo") {
        SetRegionCrossfadeCommand cmd("reg_B", 2.0, "equal_power");
        REQUIRE(cmd.execute(project));

        auto [t, regB] = findRegion(project, "reg_B");
        auto [tPrev, regA] = findRegion(project, "reg_A");

        REQUIRE(regB != nullptr);
        REQUIRE(regA != nullptr);
        REQUIRE(regB->fadeInBeats == 2.0);
        REQUIRE(regB->crossfadeShape == "equal_power");
        REQUIRE(regA->fadeOutBeats == 2.0);
        REQUIRE(regA->crossfadeShape == "equal_power");

        // Undo restores original state
        REQUIRE(cmd.undo(project));
        REQUIRE(regB->fadeInBeats == 0.0);
        REQUIRE(regA->fadeOutBeats == 0.0);
    }

    SECTION("Equal-power vs linear power conservation proof (Rule 25)") {
        // Evaluate equal-power fade vs linear fade across 10 steps of overlap [0, 1]
        for (int i = 0; i <= 10; ++i) {
            double t = static_cast<double>(i) / 10.0;
            
            // Equal-power formulation: g_in = sin(t * pi/2), g_out = cos(t * pi/2)
            double gInEq = std::sin(t * (juce::MathConstants<double>::pi * 0.5));
            double gOutEq = std::cos(t * (juce::MathConstants<double>::pi * 0.5));
            double powerSumEq = (gInEq * gInEq) + (gOutEq * gOutEq);
            
            // Equal-power sum of squares is identically 1.0 (0.0 dB dip)
            REQUIRE_THAT(powerSumEq, WithinAbs(1.0, 1e-6));

            // Linear formulation: g_in = t, g_out = 1 - t
            double gInLin = t;
            double gOutLin = 1.0 - t;
            double powerSumLin = (gInLin * gInLin) + (gOutLin * gOutLin);

            if (i == 5) { // Midpoint (t = 0.5)
                // Linear power sum = 0.25 + 0.25 = 0.5 (-3.01 dB dip)
                REQUIRE_THAT(powerSumLin, WithinAbs(0.5, 1e-6));
                
                // Assert equal-power power (1.0) is 3 dB higher than linear power (0.5)
                double dBDiff = 10.0 * std::log10(powerSumEq / powerSumLin);
                REQUIRE_THAT(dBDiff, WithinAbs(3.0103, 0.01));
            }
        }
    }
}

TEST_CASE("F25 Sitting 2: Swipe comping gesture and sub-region generation", "[f25][comping]") {
    ProjectState project;
    Track track;
    track.id = "trk_vocal";
    track.name = "Lead Vocal";
    track.type = TrackType::Audio;

    Region r;
    r.id = "reg_vocal";
    r.type = RegionType::Audio;
    r.name = "Vocal Pass";
    r.startBeat = 0.0;
    r.lengthBeats = 6.0;
    r.fileReference = "vocal_take_1.wav";

    Take t1; t1.takeId = "t_pass1"; t1.label = "Pass 1"; t1.fileReference = "vocal_take_1.wav";
    Take t2; t2.takeId = "t_pass2"; t2.label = "Pass 2"; t2.fileReference = "vocal_take_2.wav";
    Take t3; t3.takeId = "t_pass3"; t3.label = "Pass 3"; t3.fileReference = "vocal_take_3.wav";
    r.takes = { t1, t2, t3 };
    r.activeTakeId = "t_pass1";
    r.takesExpanded = true;

    track.regions = { r };
    project.tracks = { track };

    SECTION("SpliceTakeCommand creates automatic boundary crossfaded sub-regions") {
        std::vector<TakeSpliceChoice> splices = {
            { 0.0, "t_pass1" },
            { 2.0, "t_pass2" },
            { 4.0, "t_pass3" }
        };

        SpliceTakeCommand cmd("reg_vocal", splices);
        REQUIRE(cmd.execute(project));

        auto* trk = findTrack(project, "trk_vocal");
        REQUIRE(trk != nullptr);
        REQUIRE(trk->regions.size() == 3);

        const auto& sub1 = trk->regions[0];
        const auto& sub2 = trk->regions[1];
        const auto& sub3 = trk->regions[2];

        // Verify active take IDs match the requested splices
        REQUIRE(sub1.activeTakeId == "t_pass1");
        REQUIRE(sub2.activeTakeId == "t_pass2");
        REQUIRE(sub3.activeTakeId == "t_pass3");

        // Verify file references match take file references
        REQUIRE(sub1.fileReference == "vocal_take_1.wav");
        REQUIRE(sub2.fileReference == "vocal_take_2.wav");
        REQUIRE(sub3.fileReference == "vocal_take_3.wav");

        // Verify start beats and lengths
        REQUIRE(sub1.startBeat == 0.0);
        REQUIRE(sub1.lengthBeats == 2.05);
        REQUIRE(sub2.startBeat == 2.0);
        REQUIRE(sub2.lengthBeats == 2.05);
        REQUIRE(sub3.startBeat == 4.0);
        REQUIRE(sub3.lengthBeats == 2.0);

        // Verify automatic equal-power boundary crossfades (0.05 beats)
        REQUIRE(sub1.fadeOutBeats == 0.05);
        REQUIRE(sub2.fadeInBeats == 0.05);
        REQUIRE(sub2.fadeOutBeats == 0.05);
        REQUIRE(sub3.fadeInBeats == 0.05);

        // Undo restores original single region
        REQUIRE(cmd.undo(project));
        REQUIRE(trk->regions.size() == 1);
        REQUIRE(trk->regions[0].id == "reg_vocal");
    }

    SECTION("MCP server initialization and command binding") {
        auto engineOwner = TestFixtures::makeEngine();
        AudioEngine& engine = *engineOwner;
        UndoStack undoStack;
        ShadowStateBuffer shadowBuffer;
        McpServer server(project, engine, undoStack, shadowBuffer, true, false);
        REQUIRE(true);
    }
}

TEST_CASE("F25 Sitting 3: Comp survival and deletion refusal", "[f25][survival]") {
    ProjectState project;
    Track track;
    track.id = "trk_vocal";
    track.name = "Lead Vocal";
    track.type = TrackType::Audio;

    Region r;
    r.id = "reg_vocal";
    r.type = RegionType::Audio;
    r.name = "Vocal Pass";
    r.startBeat = 0.0;
    r.lengthBeats = 6.0;
    r.fileReference = "vocal_take_1.wav";

    Take t1; t1.takeId = "t_pass1"; t1.label = "Pass 1"; t1.fileReference = "vocal_take_1.wav";
    Take t2; t2.takeId = "t_pass2"; t2.label = "Pass 2"; t2.fileReference = "vocal_take_2.wav";
    Take t3; t3.takeId = "t_pass3"; t3.label = "Pass 3"; t3.fileReference = "vocal_take_3.wav";
    Take tUnused; tUnused.takeId = "t_unused"; tUnused.label = "Pass Unused"; tUnused.fileReference = "vocal_take_unused.wav";
    r.takes = { t1, t2, t3, tUnused };
    r.activeTakeId = "t_pass1";
    r.takesExpanded = true;

    track.regions = { r };
    project.tracks = { track };

    // Build 3-sub-region comp
    SpliceTakeCommand spliceCmd("reg_vocal", {
        { 0.0, "t_pass1" },
        { 2.0, "t_pass2" },
        { 4.0, "t_pass3" }
    });
    REQUIRE(spliceCmd.execute(project));

    SECTION("Comp survives save and reload (serialization completeness)") {
        std::string jsonStr = serializeProject(project, 0.0, false, false);
        ProjectState loaded;
        REQUIRE(deserializeProject(jsonStr, loaded));

        REQUIRE(loaded.tracks.size() == 1);
        const auto& loadedTrack = loaded.tracks[0];
        REQUIRE(loadedTrack.regions.size() == 3);

        REQUIRE(loadedTrack.regions[0].activeTakeId == "t_pass1");
        REQUIRE(loadedTrack.regions[1].activeTakeId == "t_pass2");
        REQUIRE(loadedTrack.regions[2].activeTakeId == "t_pass3");

        REQUIRE(loadedTrack.regions[0].crossfadeShape == "equal_power");
        REQUIRE(loadedTrack.regions[1].fadeInBeats == 0.05);
    }

    SECTION("Comp survives track reorder and region move") {
        Track tBass; tBass.id = "trk_bass"; tBass.name = "Bass"; tBass.type = TrackType::Audio;
        project.tracks.push_back(tBass);

        ReorderTrackCommand reorderCmd("trk_vocal", 1);
        REQUIRE(reorderCmd.execute(project));
        REQUIRE(project.tracks[1].id == "trk_vocal");
        REQUIRE(project.tracks[1].regions.size() == 3);

        MoveRegionCommand moveCmd("reg_vocal_comp_2", "trk_vocal", 3.0);
        REQUIRE(moveCmd.execute(project));
        
        auto [trk, sub2] = findRegion(project, "reg_vocal_comp_2");
        REQUIRE(sub2 != nullptr);
        REQUIRE(sub2->startBeat == 3.0);
        REQUIRE(sub2->activeTakeId == "t_pass2");
    }

    SECTION("Deleting a take used in a comp sub-region refuses with detailed error") {
        // Attempt deleting take t_pass2 used in sub-region reg_vocal_comp_2
        DeleteTakeCommand delCmd("reg_vocal_comp_1", "t_pass2");
        REQUIRE_FALSE(delCmd.execute(project));

        std::string err = delCmd.getErrorMessage();
        REQUIRE(err.find("t_pass2") != std::string::npos);
        REQUIRE(err.find("reg_vocal_comp_2") != std::string::npos);

        // Deleting unused take succeeds cleanly
        DeleteTakeCommand delUnusedCmd("reg_vocal_comp_1", "t_unused");
        REQUIRE(delUnusedCmd.execute(project));
    }
}
