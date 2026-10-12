/*
 * test_r19_sitting2_tests_that_can_fail.cpp
 * ==============================================================================
 * R19 sitting 2 ("Tests that can fail"), as it stands after R26 sitting 2.
 *
 * WHAT R26 REMOVED, AND WHY. This file used to hold three test cases. The first
 * was the tautology sweep: it loaded every .cpp under tests/unit, EXCLUDED
 * ITSELF, and looked for two hardcoded strings -- the two tautologies round 27
 * happened to name -- asserting their count was zero. It detected the examples,
 * not the shape. The R26 spec (section 2) replaced it with a sweep that detects
 * seven shapes, `tools/check_tautologies.py`, proved by
 * tests/unit/test_r26s2_the_sweep.cpp against a red fixture per shape. That
 * sweep reads this file too; nothing is exempt.
 *
 * The third case created a directory and asserted it was a directory. It proved
 * nothing about log structure; check_proof.py does that job, and R24 gave it
 * forgeries. Removed.
 *
 * The remaining case lost one assertion: `REQUIRE(truncatedJson.find(...) ==
 * npos)` on a literal the test had written one line earlier. Removed; what is
 * left can fail if the serialiser drops a field.
 * ==============================================================================
 */

#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <juce_core/juce_core.h>

using namespace MusiqueBox;

TEST_CASE("R19 Sitting 2: Serializer completeness test detects missing fields", "[r19_sitting2]") {
    ProjectState state;
    state.bpm = 120.0;

    Track track;
    track.id = "trk_sweep_1";
    track.name = "Sweep Track";
    track.type = TrackType::Audio;

    Region region;
    region.id = "rgn_sweep_1";
    region.name = "Sweep Region";
    region.type = RegionType::Audio;
    region.serviceId = "svc_test_id";
    region.capabilityName = "test_cap";
    region.takesExpanded = true;

    track.regions.push_back(region);
    state.tracks.push_back(track);

    std::string jsonStr = serializeProject(state, 0.0, false);
    REQUIRE_FALSE(jsonStr.empty());

    // Verify key fields are explicitly present in serialized JSON output
    REQUIRE(jsonStr.find("svc_test_id") != std::string::npos);
    REQUIRE(jsonStr.find("test_cap") != std::string::npos);
    REQUIRE(jsonStr.find("takes_expanded") != std::string::npos);
}
