#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <state/EffectMetadata.h>
#include <state/UndoStack.h>
#include <engine/AudioEngine.h>
#include <shadow/ShadowState.h>

#include "TestFixtures.h"

using namespace MusiqueBox;

TEST_CASE("F5 Sitting 2 - Rule 25 Domain Parameter Validation & Rejection", "[f5][effect_metadata]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack;

    Track track;
    track.id = "trk_1";
    track.name = "Lead Track";
    track.type = TrackType::Audio;

    InsertEffect eqFx{"eq_1", EffectType::EQ, {{"hp_freq", 80.0f}, {"hp_q", 0.707f}, {"peak_freq", 1000.0f}, {"peak_q", 1.0f}, {"peak_gain", 0.0f}}};
    InsertEffect compFx{"comp_1", EffectType::Compressor, {{"threshold", -12.0f}, {"ratio", 4.0f}}};
    track.inserts.push_back(eqFx);
    track.inserts.push_back(compFx);
    project.tracks.push_back(track);

    SECTION("Rule 25: Valid Parameter Change & Single Command Execution") {
        // Musician requirement: Changing EQ peak_freq to 2500 Hz updates exact parameter value
        SetInsertEffectParameterCommand cmd(engine, "trk_1", "eq_1", "peak_freq", 2500.0f);
        REQUIRE(cmd.execute(project));
        REQUIRE(project.tracks[0].inserts[0].parameters["peak_freq"] == 2500.0f);

        // Undo restores previous 1000.0 Hz
        REQUIRE(cmd.undo(project));
        REQUIRE(project.tracks[0].inserts[0].parameters["peak_freq"] == 1000.0f);
    }

    SECTION("Rule 25: Out of Range Parameter Rejection (Q=0 and Ratio < 1.0)") {
        // Musician requirement: Filter Q of 0.0 must be rejected to prevent NaN/division by zero in DSP
        SetInsertEffectParameterCommand badQCmd(engine, "trk_1", "eq_1", "hp_q", 0.0f);
        REQUIRE_FALSE(badQCmd.execute(project));
        REQUIRE(badQCmd.getErrorMessage().find("out of valid range") != std::string::npos);

        // Musician requirement: Compressor ratio below 1.0 (e.g. 0.5) must be rejected
        SetInsertEffectParameterCommand badRatioCmd(engine, "trk_1", "comp_1", "ratio", 0.5f);
        REQUIRE_FALSE(badRatioCmd.execute(project));
        REQUIRE(badRatioCmd.getErrorMessage().find("out of valid range") != std::string::npos);
    }

    SECTION("Save and Reopen Persistence of Insert Parameters") {
        SetInsertEffectParameterCommand cmd(engine, "trk_1", "comp_1", "threshold", -24.0f);
        REQUIRE(cmd.execute(project));

        std::string jsonStr = serializeProject(project, 0.0, false);

        ProjectState restoredProject;
        REQUIRE(deserializeProject(jsonStr, restoredProject));
        REQUIRE(restoredProject.tracks.size() == 1);
        REQUIRE(restoredProject.tracks[0].inserts.size() == 2);
        REQUIRE(restoredProject.tracks[0].inserts[1].parameters["threshold"] == -24.0f);
    }

    SECTION("Milestone R11 Sitting 3 Rule 25 Test (a): Production param peak_q=0 rejection") {
        // Requirement: set_insert_effect_parameter with production name peak_q = 0 is rejected with user-visible error
        SetInsertEffectParameterCommand peakQCmd(engine, "trk_1", "eq_1", "peak_q", 0.0f);
        REQUIRE_FALSE(peakQCmd.execute(project));
        REQUIRE(peakQCmd.getErrorMessage().find("out of valid range") != std::string::npos);

        // Reject unknown parameter name
        SetInsertEffectParameterCommand unknownParamCmd(engine, "trk_1", "eq_1", "non_existent_param", 1.0f);
        REQUIRE_FALSE(unknownParamCmd.execute(project));
        REQUIRE(unknownParamCmd.getErrorMessage().find("Unknown parameter") != std::string::npos);
    }

    SECTION("Milestone R11 Sitting 3 Rule 25 Test (b): Insert parameter update via command alters project state") {
        SetInsertEffectParameterCommand setLowGainCmd(engine, "trk_1", "eq_1", "peak_gain", -24.0f);
        REQUIRE(setLowGainCmd.execute(project));
        REQUIRE(project.tracks[0].inserts[0].parameters["peak_gain"] == -24.0f);

        SetInsertEffectParameterCommand setHighGainCmd(engine, "trk_1", "eq_1", "peak_gain", 24.0f);
        REQUIRE(setHighGainCmd.execute(project));
        REQUIRE(project.tracks[0].inserts[0].parameters["peak_gain"] == 24.0f);
    }
}
