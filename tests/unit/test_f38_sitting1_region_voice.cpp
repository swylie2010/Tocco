#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <agent/GuestServiceClient.h>
#include <state/VoiceResolver.h>

using namespace MusiqueBox;

TEST_CASE("F38 Sitting 1: SetRegionVoiceCommand & voice override resolution", "[f38][f38_sitting1]") {
    ProjectState project;
    project.defaultVoiceId = "default_voice";

    Track track;
    track.id = "track_1";
    track.name = "Lead Vocals";
    track.voiceId = "vocal_soprano";

    Region region;
    region.id = "region_1";
    region.name = "Chorus Lead";
    region.type = RegionType::Midi;
    region.startBeat = 0.0;
    region.lengthBeats = 8.0;

    Region second = region;
    second.id = "region_2";
    second.startBeat = 8.0;
    Region third = region;
    third.id = "region_3";
    third.startBeat = 16.0;
    track.regions = {region, second, third};
    project.tracks.push_back(track);

    Track audioTarget;
    audioTarget.id = "audio_target";
    audioTarget.name = "Rendered Vocals";
    audioTarget.type = TrackType::Audio;
    audioTarget.voiceId = "wrong_audio_track_voice";
    project.tracks.push_back(audioTarget);

    UndoStack stack;

    SECTION("SetRegionVoiceCommand sets and undoes region voice override") {
        REQUIRE(stack.executeCommand(std::make_unique<SetRegionVoiceCommand>("region_1", "vocal_alto"), project));

        auto [t, r] = findRegion(project, "region_1");
        REQUIRE(r != nullptr);
        REQUIRE(r->voiceId == "vocal_alto");

        REQUIRE(stack.undo(project));
        auto [t2, r2] = findRegion(project, "region_1");
        REQUIRE(r2 != nullptr);
        REQUIRE(r2->voiceId == "");
    }

    SECTION("Effective voice resolution prioritizes region voice override over track voice") {
        GuestServiceClient client(project);

        GuestVoice v1; v1.id = "vocal_soprano"; v1.isVerified = true;
        GuestVoice v2; v2.id = "vocal_alto"; v2.isVerified = true;
        GuestVoice v3; v3.id = "vocal_tenor"; v3.isVerified = true;
        client.setVoicesWithMetadata({v1, v2, v3});

        std::string jobId1 = client.submitJob("audio_target", 0.0, 8.0, 60, "", "track_1", "region_1");
        auto jobs1 = client.getJobs();
        REQUIRE_FALSE(jobs1.empty());
        REQUIRE(jobs1.back().voice == "vocal_soprano");

        client.cancelJob(jobId1);

        REQUIRE(stack.executeCommand(std::make_unique<SetRegionVoiceCommand>("region_2", "vocal_tenor"), project));

        std::string jobId2 = client.submitJob("audio_target", 8.0, 8.0, 60, "", "track_1", "region_2");
        auto jobs2 = client.getJobs();
        jobs2.erase(std::remove_if(jobs2.begin(), jobs2.end(), [&](const GuestJob& job) {
            return job.jobId != jobId2;
        }), jobs2.end());
        REQUIRE_FALSE(jobs2.empty());
        REQUIRE(jobs2.back().voice == "vocal_tenor");
    }

    SECTION("The selected third region changes and its neighbours do not") {
        REQUIRE(stack.executeCommand(std::make_unique<SetRegionVoiceCommand>("region_3", "vocal_bass"), project));
        REQUIRE(project.tracks[0].regions[0].voiceId.empty());
        REQUIRE(project.tracks[0].regions[1].voiceId.empty());
        REQUIRE(project.tracks[0].regions[2].voiceId == "vocal_bass");
    }

    SECTION("The one resolver owns every fallback and explicit override") {
        REQUIRE(resolveEffectiveVoice(project, "audio_target", "region_2", "vocal_alto", {"guest_first"}) == "vocal_alto");
        REQUIRE(resolveEffectiveVoice(project, "audio_target", "region_2", "", {"guest_first"}) == "vocal_soprano");
        project.tracks[0].voiceId.clear();
        project.tracks[1].voiceId.clear();
        project.defaultVoiceId.clear();
        REQUIRE(resolveEffectiveVoice(project, "audio_target", "region_2", "", {"guest_first"}) == "guest_first");
    }
}
