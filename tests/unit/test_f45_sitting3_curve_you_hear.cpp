#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <engine/AudioEngine.h>
#include <shadow/ShadowState.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>

#include "TestFixtures.h"

using namespace MusiqueBox;
using Catch::Approx;

namespace {
AutomationLane ramp(std::string shape)
{
    return {"volume", {{"ap_1", 0.0, -100.0f, std::move(shape)},
                       {"ap_2", 4.0, 0.0f, "linear"}}};
}
}

TEST_CASE("F45 s3 curve shapes produce distinct engine values", "[f45][f45_sitting3][audio]")
{
    auto engine = TestFixtures::makeEngine();
    REQUIRE(engine->getInterpolatedAutomationValue({ramp("linear")}, "volume", 2.0, 0.0f)
            == Approx(-50.0f));
    REQUIRE(engine->getInterpolatedAutomationValue({ramp("exponential")}, "volume", 2.0, 0.0f)
            == Approx(-75.0f));
    REQUIRE(engine->getInterpolatedAutomationValue({ramp("scurve")}, "volume", 1.0, 0.0f)
            == Approx(-84.375f));

    const auto processed = parseAutomationLane(ramp("exponential"));
    REQUIRE(processed.points.front().curveShape == "exponential");
    REQUIRE(automationCurveProgress(processed.points.front().curveShape, 0.5) == Approx(0.25));
}

TEST_CASE("F45 s3 changes multiple curve segments in one undo step", "[f45][f45_sitting3]")
{
    ProjectState project;
    Track track; track.id = "trk_1"; track.type = TrackType::Audio;
    track.automationLanes.push_back({"volume", {{"ap_1", 0.0, -12.0f, "linear"},
                                                 {"ap_2", 4.0, -6.0f, "linear"},
                                                 {"ap_3", 8.0, 0.0f, "linear"}}});
    project.tracks.push_back(track);
    UndoStack undo;
    REQUIRE(undo.executeCommand(std::make_unique<SetAutomationCurveShapeCommand>(
        "trk_1", "volume", std::vector<std::string>{"ap_1", "ap_2"}, "exponential"), project));
    REQUIRE(project.tracks[0].automationLanes[0].points[0].curveShape == "exponential");
    REQUIRE(project.tracks[0].automationLanes[0].points[1].curveShape == "exponential");
    REQUIRE(undo.undo(project));
    REQUIRE(project.tracks[0].automationLanes[0].points[0].curveShape == "linear");
    REQUIRE(project.tracks[0].automationLanes[0].points[1].curveShape == "linear");
}

TEST_CASE("F45 s3 curve shapes survive exact project round-trip", "[f45][f45_sitting3][serialization]")
{
    ProjectState project;
    Track track; track.id = "trk_1"; track.automationLanes = {ramp("scurve")};
    project.tracks.push_back(track);
    ProjectState restored;
    REQUIRE(deserializeProject(serializeProject(project, 0.0, false), restored));
    REQUIRE(restored.tracks[0].automationLanes[0].points[0].curveShape == "scurve");
}
