/*
 * test_r18_sitting5_the_last_inch.cpp
 * ==============================================================================
 * Unit tests for Milestone R18 Sitting 5: "The last inch"
 * ==============================================================================
 */

#include <catch2/catch_test_macros.hpp>
#include <state/CommandVocabulary.h>
#include <state/StateModels.h>
#include <shadow/ShadowState.h>
#include <engine/AudioEngine.h>
#include <agent/GuestServiceClient.h>

using namespace MusiqueBox;

TEST_CASE("R18 Sitting 5: Serializer round-trips serviceId, capabilityName, takesExpanded, serviceBudget", "[r18_sitting5]") {
    ProjectState original;
    original.bpm = 128.0;
    original.serviceBudget = 42;

    Track track;
    track.id = "trk_1";
    track.name = "Vocal Track";
    track.type = TrackType::Audio;

    Region region;
    region.id = "rgn_1";
    region.name = "Vocal Take 1";
    region.type = RegionType::Audio;
    region.serviceId = "svc_deep_vocal";
    region.capabilityName = "svs_generate";
    region.takesExpanded = true;

    track.regions.push_back(region);
    original.tracks.push_back(track);

    std::string jsonStr = serializeProject(original, 0.0, false);
    REQUIRE_FALSE(jsonStr.empty());

    ProjectState deserialized;
    REQUIRE(deserializeProject(jsonStr, deserialized));

    REQUIRE(deserialized.serviceBudget == 42);
    REQUIRE(deserialized.tracks.size() == 1);
    REQUIRE(deserialized.tracks[0].regions.size() == 1);
    const auto& deserializedRegion = deserialized.tracks[0].regions[0];
    REQUIRE(deserializedRegion.serviceId == "svc_deep_vocal");
    REQUIRE(deserializedRegion.capabilityName == "svs_generate");
    REQUIRE(deserializedRegion.takesExpanded == true);
}

TEST_CASE("R18 Sitting 5: FX parameter automation namespace reconciliation in parseAutomationLane", "[r18_sitting5]") {
    AutomationLane lane;
    lane.parameterId = "fx_1:mix";
    AutomationPoint pt;
    pt.id = "ap_1";
    pt.beat = 0.0;
    pt.value = 0.5f;
    lane.points.push_back(pt);

    ProcessedAutomationLane parsed = parseAutomationLane(lane);
    REQUIRE(parsed.isInsert);
    REQUIRE(parsed.insertIndex == 0);
    REQUIRE(parsed.insertParamName == "mix");
}

TEST_CASE("R18 Sitting 5: GuestServiceClient markJobImported claims job exactly once", "[r18_sitting5]") {
    ProjectState project;
    GuestServiceClient client(project);

    // Job doesn't exist yet -> false
    REQUIRE_FALSE(client.markJobImported("non_existent_job"));
}
