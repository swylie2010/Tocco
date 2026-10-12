/** F61 domain oracles: stereo source windows, selected timing scope and history.
 * No device, file or GUI work in these initial cases; buffers hold 12 samples.
 * Expected arrays are hand-written musical-window outcomes, not index formulas.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <engine/SourceWindowTransform.h>
#include <engine/AudioStretcher.h>
#include <state/ReverseRegionCommand.h>
#include <state/TimingCommands.h>
#include <shadow/ShadowState.h>

using namespace MusiqueBox;
using Catch::Approx;

TEST_CASE("F61: reverse only the selected stereo window and reverse twice exactly", "[f61]") {
    juce::AudioBuffer<float> source(2, 6);
    const float left[]{9, 1, 2, 3, 4, 8}, right[]{7, -1, -2, -3, -4, 6};
    source.copyFrom(0, 0, left, 6); source.copyFrom(1, 0, right, 6);
    auto reversed = AudioStretcher::stretchAndTransposeBufferForRegionSegmented(source, 48000, {{4,4}}, 0, 1, true);
    REQUIRE(reversed); REQUIRE(reversed->getNumSamples() == 4);
    const float expectedLeft[]{4,3,2,1}, expectedRight[]{-4,-3,-2,-1};
    for (int i = 0; i < 4; ++i) {
        CHECK(reversed->getSample(0,i) == expectedLeft[i]);
        CHECK(reversed->getSample(1,i) == expectedRight[i]);
    }
    auto restored = reversedSourceWindow(*reversed, 0, 4);
    REQUIRE(restored);
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < 4; ++i) CHECK(restored->getSample(c,i) == source.getSample(c,i+1));
    CHECK(source.getSample(0,0) == 9); CHECK(source.getSample(1,5) == 6);
    CHECK_FALSE(reversedSourceWindow(source, 5, 2));
    CHECK_FALSE(reversedSourceWindow(source, -1, 3));
}

TEST_CASE("F61: quantize selected last note leaves every outside anchor fixed", "[f61]") {
    TimingMap map{0,96000,48000,{{"start",0,0,true},{"first",0.5,1,false},
        {"last-note",1.55,3.1,false},{"end",2,4,false}}};
    const auto plan = planTimingQuantize(map, 8, {"last-note"}, 0.5,
        [](double beat) { return timingGridLineNear(beat, TimingGrid{1,0}); });
    REQUIRE(plan.refusal.empty());
    CHECK(plan.proposed.anchors[2].targetOffsetBeats == Approx(3.05));
    CHECK(plan.proposed.anchors[0].targetOffsetBeats == 0);
    CHECK(plan.proposed.anchors[1].targetOffsetBeats == 1);
    CHECK(plan.proposed.anchors[3].targetOffsetBeats == 4);
    CHECK(map.anchors[2].targetOffsetBeats == 3.1);
}

TEST_CASE("F61: reverse is shared undoable persistent audio state", "[f61]") {
    ProjectState project; Track track; track.id = "track"; track.type = TrackType::Audio;
    Region region; region.id = "region"; region.type = RegionType::Audio;
    region.clipStartBeat = 2; region.lengthBeats = 4; region.fileReference = "source.wav";
    track.regions.push_back(region); project.tracks.push_back(track);
    SetRegionReverseCommand reverse("region", true);
    REQUIRE(reverse.execute(project)); CHECK(project.tracks[0].regions[0].reversed);
    ProjectState reopened; std::string error;
    REQUIRE(deserializeProject(serializeProject(project,0,false),reopened,&error));
    CHECK(reopened.tracks[0].regions[0].reversed);
    CHECK(reopened.tracks[0].regions[0].clipStartBeat == 2);
    REQUIRE(reverse.undo(project)); CHECK_FALSE(project.tracks[0].regions[0].reversed);
    project.tracks[0].editLocked = true;
    CHECK_FALSE(reverse.execute(project)); CHECK_FALSE(project.tracks[0].regions[0].reversed);
}
