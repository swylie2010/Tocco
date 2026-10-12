#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <engine/AudioEngine.h>
#include <shadow/ShadowState.h>

#include "TestFixtures.h"

using namespace MusiqueBox;
using Catch::Approx;

TEST_CASE("F34 Sitting 3 - GATE 17 Refusals, ShadowState Serialization, and MCP Parity", "[f34][punch][sitting3][gate17]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack stack;

    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("ToccoTest_F34_Sitting3");
    if (tempDir.exists()) tempDir.deleteRecursively();
    tempDir.createDirectory();

    juce::File projFile = tempDir.getChildFile("test_gate17.tocco");
    project.projectFilePath = projFile.getFullPathName().toStdString();

    SECTION("1. Named Punch Refusals Verification") {
        // Refusal 1: Punch with no armed track
        project.punchEnabled = true;
        project.punchInBeat = 4.0;
        project.punchOutBeat = 8.0;

        ToggleRecordingCommand noArmedCmd(engine);
        bool res1 = noArmedCmd.execute(project);
        REQUIRE_FALSE(res1);
        REQUIRE(noArmedCmd.getErrorMsg().find("Refusal: No track is armed for recording") != std::string::npos);

        // Add armed track
        Track trk;
        trk.id = "trk_armed";
        trk.name = "Armed Track";
        trk.type = TrackType::Audio;
        trk.isArmed = true;
        project.tracks.push_back(trk);

        // Refusal 2: Punch range zero length
        project.punchInBeat = 4.0;
        project.punchOutBeat = 4.0;
        ToggleRecordingCommand zeroLenCmd(engine);
        bool res2 = zeroLenCmd.execute(project);
        REQUIRE_FALSE(res2);
        REQUIRE(zeroLenCmd.getErrorMsg().find("Refusal: Punch range has zero length") != std::string::npos);

        // Refusal 3: Punch range outside project bounds
        project.punchInBeat = -2.0;
        project.punchOutBeat = 4.0;
        ToggleRecordingCommand negBoundsCmd(engine);
        bool res3 = negBoundsCmd.execute(project);
        REQUIRE_FALSE(res3);
        REQUIRE(negBoundsCmd.getErrorMsg().find("Refusal: Punch range is outside project bounds") != std::string::npos);

        // Refusal 4: Punch on frozen track
        project.punchInBeat = 4.0;
        project.punchOutBeat = 8.0;
        project.tracks[0].isFrozen = true;
        ToggleRecordingCommand frozenCmd(engine);
        bool res4 = frozenCmd.execute(project);
        REQUIRE_FALSE(res4);
        REQUIRE(frozenCmd.getErrorMsg().find("Refusal: Cannot punch on frozen track") != std::string::npos);
    }

    SECTION("2. ShadowState Punch State Serialization Round-trip") {
        project.punchInBeat = 2.5;
        project.punchOutBeat = 10.5;
        project.punchEnabled = true;
        project.preRollBeats = 2.0;
        project.postRollBeats = 1.5;
        project.countInBars = 3;

        std::string jsonStr = serializeProject(project, 0.0, false);
        REQUIRE(!jsonStr.empty());

        ProjectState restoredProj;
        REQUIRE(deserializeProject(jsonStr, restoredProj));

        REQUIRE(restoredProj.punchInBeat == Approx(2.5));
        REQUIRE(restoredProj.punchOutBeat == Approx(10.5));
        REQUIRE(restoredProj.punchEnabled == true);
        REQUIRE(restoredProj.preRollBeats == Approx(2.0));
        REQUIRE(restoredProj.postRollBeats == Approx(1.5));
        REQUIRE(restoredProj.countInBars == 3);
    }

    SECTION("3. Punch Command Surface & Transport State Parity") {
        REQUIRE(stack.executeCommand(std::make_unique<SetPunchBoundsCommand>(engine, 4.0, 8.0), project));
        REQUIRE(project.punchInBeat == Approx(4.0));
        REQUIRE(project.punchOutBeat == Approx(8.0));

        REQUIRE(stack.executeCommand(std::make_unique<TogglePunchCommand>(engine, true), project));
        REQUIRE(project.punchEnabled == true);

        REQUIRE(stack.executeCommand(std::make_unique<SetPrePostRollCommand>(engine, 2.0, 2.0), project));
        REQUIRE(project.preRollBeats == Approx(2.0));
        REQUIRE(project.postRollBeats == Approx(2.0));

        REQUIRE(stack.executeCommand(std::make_unique<SetCountInBarsCommand>(engine, 2), project));
        REQUIRE(project.countInBars == 2);
    }

    tempDir.deleteRecursively();
}
