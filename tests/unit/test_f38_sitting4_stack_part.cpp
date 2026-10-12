#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <engine/AudioMeasurements.h>

using namespace MusiqueBox;

TEST_CASE("F38 Sitting 4: StackPartCommand macro action & service tagging", "[f38][f38_sitting4]") {
    ProjectState project;
    project.keyRoot = "C";
    project.keyScale = "major";

    Track track;
    track.id = "track_lead";
    track.name = "Lead Voice";
    track.type = TrackType::Midi;

    Region region;
    region.id = "region_lead";
    region.name = "Lead Phrase";
    region.type = RegionType::Midi;
    region.startBeat = 0.0;
    region.lengthBeats = 4.0;

    MidiNote n1{"n1", 60, 0.0, 2.0, 0.8f};
    MidiNote n2{"n2", 67, 2.0, 2.0, 0.8f};
    region.midiNotes = {n1, n2};

    track.regions.push_back(region);
    project.tracks.push_back(track);

    UndoStack stack;

    SECTION("StackPartCommand executes double take and shadow harmony with provenance service tags") {
        REQUIRE(stack.executeCommand(std::make_unique<StackPartCommand>("track_lead", "region_lead"), project));

        auto [t, r] = findRegion(project, "region_lead");
        REQUIRE(r != nullptr);

        REQUIRE(r->serviceId == "singing_voice");
        REQUIRE(r->capabilityName == "stack_part");
        REQUIRE_FALSE(r->takes.empty());

        REQUIRE(project.tracks.size() >= 2);
        Track* shadowTrack = nullptr;
        for (auto& trk : project.tracks) {
            if (trk.id != "track_lead") {
                shadowTrack = &trk;
                break;
            }
        }
        REQUIRE(shadowTrack != nullptr);
        REQUIRE_FALSE(shadowTrack->regions.empty());
        REQUIRE(shadowTrack->regions.front().serviceId == "singing_voice");
        REQUIRE(shadowTrack->regions.front().capabilityName == "stack_part");

        // F29's ears judge production output, not a hand-filled buffer. Render
        // the actual lead stack and its actual harmony track through the same
        // offline engine used by Listen/Verify Range.
        RenderRangeToBufferCommand leadRender(0.0, 4.0, 44100, "track_lead");
        RenderRangeToBufferCommand shadowRender(0.0, 4.0, 44100, shadowTrack->id);
        REQUIRE(leadRender.execute(project));
        REQUIRE(shadowRender.execute(project));
        const auto leadMetrics = AudioMeasurementCalculator::compute(
            leadRender.getBuffer(), leadRender.getSampleRate(), 4.0, "equal_temperament",
            nullptr, 262144, MeasurementStages::Level);
        const auto shadowMetrics = AudioMeasurementCalculator::compute(
            shadowRender.getBuffer(), shadowRender.getSampleRate(), 4.0, "equal_temperament",
            nullptr, 262144, MeasurementStages::Level);
        REQUIRE_FALSE(leadMetrics.silent);
        REQUIRE_FALSE(shadowMetrics.silent);
        // One shadow is set 6 dB below one lead performance; the rendered lead
        // target contains the original plus two decorrelated doubles (about
        // another 4 dB RMS), so the expected stack-to-shadow balance is -10 dB.
        const float shadowBalanceDb = shadowMetrics.rmsDbFS - leadMetrics.rmsDbFS;
        REQUIRE(shadowBalanceDb < -8.0f);
        REQUIRE(shadowBalanceDb > -12.0f);
        REQUIRE(shadowTrack->pan == -0.45f);
    }

    SECTION("Undo restores three pre-existing takes and their ids") {
        auto [trackPtr, regionPtr] = findRegion(project, "region_lead");
        Take one; one.takeId = "original_1";
        Take two; two.takeId = "original_2";
        Take three; three.takeId = "original_3";
        regionPtr->takes = {one, two, three};
        regionPtr->activeTakeId = "original_2";

        StackPartCommand cmd("track_lead", "region_lead");
        REQUIRE(cmd.execute(project));
        REQUIRE(cmd.undo(project));
        REQUIRE(project.tracks.size() == 1);
        REQUIRE(regionPtr->takes.size() == 3);
        REQUIRE(regionPtr->takes[0].takeId == "original_1");
        REQUIRE(regionPtr->takes[1].takeId == "original_2");
        REQUIRE(regionPtr->takes[2].takeId == "original_3");
    }
}
