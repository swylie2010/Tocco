#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <engine/AudioMeasurements.h>
#include <atomic>
#include <chrono>
#include <thread>

using namespace MusiqueBox;

TEST_CASE("F38 Sitting 2: DoubleTakeCommand reproducibility and take stack generation", "[f38][f38_sitting2]") {
    ProjectState project;

    Track track;
    track.id = "track_lead";
    track.name = "Lead Vocal";

    Region region;
    region.id = "region_lead";
    region.name = "Verse 1";
    region.type = RegionType::Midi;
    region.startBeat = 0.0;
    region.lengthBeats = 4.0;

    MidiNote n1{"n1", 60, 0.0, 1.0, 0.8f};
    MidiNote n2{"n2", 64, 1.0, 1.0, 0.8f};
    MidiNote n3{"n3", 67, 2.0, 2.0, 0.8f};
    region.midiNotes = {n1, n2, n3};

    track.regions.push_back(region);
    project.tracks.push_back(track);

    UndoStack stack;

    SECTION("Fixed seed double take execution is 100% reproducible") {
        DoubleTakeCommand cmd1("region_lead", 0.05f, 9999);
        REQUIRE(cmd1.execute(project));

        std::string payload1_run1 = cmd1.getPayload1Json();
        std::string payload2_run1 = cmd1.getPayload2Json();

        REQUIRE(cmd1.undo(project));

        DoubleTakeCommand cmd2("region_lead", 0.05f, 9999);
        REQUIRE(cmd2.execute(project));

        std::string payload1_run2 = cmd2.getPayload1Json();
        std::string payload2_run2 = cmd2.getPayload2Json();

        REQUIRE(payload1_run1 == payload1_run2);
        REQUIRE(payload2_run1 == payload2_run2);

        REQUIRE(payload1_run1 != payload2_run1);
    }

    SECTION("DoubleTakeCommand populates region take stack with hard-panned take lanes") {
        DoubleTakeCommand cmd("region_lead", 0.05f, 1234);
        REQUIRE(cmd.execute(project));

        auto [t, r] = findRegion(project, "region_lead");
        REQUIRE(r != nullptr);

        REQUIRE(r->takes.size() >= 3);
        REQUIRE(r->takesExpanded == true);

        const auto& take1 = r->takes[1];
        const auto& take2 = r->takes[2];

        REQUIRE(take1.label.find("Double L") != std::string::npos);
        REQUIRE(take2.label.find("Double R") != std::string::npos);

        REQUIRE(take1.midiNotes.size() == 3);
        REQUIRE(take2.midiNotes.size() == 3);

        REQUIRE(take1.midiNotes[0].startBeat != take2.midiNotes[0].startBeat);
        REQUIRE(take1.pan == -1.0f);
        REQUIRE(take2.pan == 1.0f);

        // 0.05 seconds at any tempo-map position is the promised onset spread.
        const double measuredSpreadSec = project.tempoMap.beatsToSecondsSpan(
            take1.midiNotes[0].startBeat, take2.midiNotes[0].startBeat, project.bpm);
        REQUIRE(measuredSpreadSec == Catch::Approx(0.05).margin(0.0001));

        Job job;
        REQUIRE(JobQueue::getSharedJobQueue().getJob(cmd.getJobId(), job));
        REQUIRE(job.title == "Double Take — two generated performances");
        REQUIRE(job.costEstimateSec == 2);

        // Production proof: remove the centred source performance, shorten the
        // two generated notes, and render through OfflineRenderService. The first
        // sounding window must be left-only; the 50 ms-delayed window right-only.
        r->midiNotes.clear();
        r->takes[1].midiNotes.resize(1);
        r->takes[2].midiNotes.resize(1);
        r->takes[1].midiNotes[0].lengthBeats = 0.01;
        r->takes[2].midiNotes[0].lengthBeats = 0.01;
        t->synthAttack = 0.001f;
        t->synthRelease = 0.001f;
        RenderRangeToBufferCommand render(0.0, 0.4, 44100);
        REQUIRE(render.execute(project));
        const auto& rendered = render.getBuffer();
        const float earlyLeft = rendered.getMagnitude(0, 64, 1000);
        const float earlyRight = rendered.getMagnitude(1, 64, 1000);
        const float lateLeft = rendered.getMagnitude(0, 2300, 1000);
        const float lateRight = rendered.getMagnitude(1, 2300, 1000);
        REQUIRE(earlyLeft > 0.001f);
        REQUIRE(earlyRight < earlyLeft * 0.01f);
        REQUIRE(lateRight > 0.001f);
        REQUIRE(lateLeft < lateRight * 0.01f);

        const auto measured = AudioMeasurementCalculator::compute(rendered, render.getSampleRate());
        REQUIRE_FALSE(measured.silent);
    }

    SECTION("Pre-existing takes survive execute and exact undo") {
        auto [trackPtr, regionPtr] = findRegion(project, "region_lead");
        Take originalA; originalA.takeId = "human_1"; originalA.label = "Human 1";
        Take originalB; originalB.takeId = "human_2"; originalB.label = "Human 2";
        regionPtr->takes = {originalA, originalB};
        regionPtr->activeTakeId = "human_2";

        DoubleTakeCommand cmd("region_lead", 0.05f, 9999);
        REQUIRE(cmd.execute(project));
        REQUIRE(regionPtr->takes.size() == 4);
        REQUIRE(cmd.undo(project));
        REQUIRE(regionPtr->takes.size() == 2);
        REQUIRE(regionPtr->takes[0].takeId == "human_1");
        REQUIRE(regionPtr->takes[1].takeId == "human_2");
        REQUIRE(regionPtr->activeTakeId == "human_2");
    }

    SECTION("Budget refusal is named before any take or job is created") {
        project.serviceBudget = 1;
        const auto jobsBefore = JobQueue::getSharedJobQueue().listJobs().size();
        DoubleTakeCommand cmd("region_lead", 0.05f, 9999);
        REQUIRE_FALSE(cmd.execute(project));
        REQUIRE(cmd.getErrorMessage().find("requires 2 generation credits") != std::string::npos);
        auto [trackPtr, regionPtr] = findRegion(project, "region_lead");
        REQUIRE(regionPtr->takes.empty());
        REQUIRE(JobQueue::getSharedJobQueue().listJobs().size() == jobsBefore);
    }

    SECTION("Cancelling a queued double take restores the region byte-for-byte") {
        JobQueue queue;
        std::atomic<bool> blockerStarted{false};
        std::atomic<bool> releaseBlocker{false};
        queue.enqueue("fixture_blocker", "Fixture blocker", 0,
            [&blockerStarted, &releaseBlocker](std::function<bool()> cancelled,
                                               std::function<void(float)>, std::string&, std::string&) {
                blockerStarted.store(true);
                // Hold the one worker until released, by a clock, not a yield
                // count: a count runs out in microseconds on a busy machine and
                // lets the queued double take start before it can be cancelled.
                const auto holdUntil = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                while (!releaseBlocker.load() && !cancelled() && std::chrono::steady_clock::now() < holdUntil) {
                    std::this_thread::yield();
                }
                return !cancelled();
            });
        // Same reason: give the worker thread real time to start (flaked 1 in 5
        // alone, 2026-09-16, when this was 10,000 yields).
        const auto startBy = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!blockerStarted.load() && std::chrono::steady_clock::now() < startBy) std::this_thread::yield();
        REQUIRE(blockerStarted.load());

        auto [trackPtr, regionPtr] = findRegion(project, "region_lead");
        Take original; original.takeId = "human_original"; original.label = "Human Original";
        regionPtr->takes = {original};
        regionPtr->activeTakeId = original.takeId;
        regionPtr->takesExpanded = false;

        DoubleTakeCommand cmd("region_lead", 0.05f, 9999, &queue);
        REQUIRE(cmd.execute(project));
        REQUIRE(regionPtr->takes.size() == 3);
        REQUIRE(queue.cancelJob(cmd.getJobId()));
        REQUIRE(regionPtr->takes.size() == 1);
        REQUIRE(regionPtr->takes.front().takeId == "human_original");
        REQUIRE(regionPtr->activeTakeId == "human_original");
        REQUIRE_FALSE(regionPtr->takesExpanded);
        releaseBlocker.store(true);
        queue.shutdown();
    }
}
