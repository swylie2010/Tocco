#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <state/StalenessEvaluator.h>

using namespace MusiqueBox;

TEST_CASE("F38 Sitting 3: AddShadowVoiceCommand diatonic harmony & stale tracking", "[f38][f38_sitting3]") {
    ProjectState project;
    project.keyRoot = "C";
    project.keyScale = "major";

    Track leadTrack;
    leadTrack.id = "track_lead_voice";
    leadTrack.name = "Lead";
    leadTrack.voiceId = "vocal_lead";

    Region leadRegion;
    leadRegion.id = "region_lead_melody";
    leadRegion.name = "Melody C Major";
    leadRegion.type = RegionType::Midi;
    leadRegion.startBeat = 0.0;
    leadRegion.lengthBeats = 8.0;

    std::vector<MidiNote> melodyNotes = {
        {"n1", 60, 0.0, 1.0, 0.8f}, // C4
        {"n2", 62, 1.0, 1.0, 0.8f}, // D4
        {"n3", 64, 2.0, 1.0, 0.8f}, // E4
        {"n4", 65, 3.0, 1.0, 0.8f}, // F4
        {"n5", 67, 4.0, 1.0, 0.8f}, // G4
        {"n6", 69, 5.0, 1.0, 0.8f}, // A4
        {"n7", 71, 6.0, 1.0, 0.8f}  // B4
    };
    leadRegion.midiNotes = melodyNotes;
    leadTrack.regions.push_back(leadRegion);
    project.tracks.push_back(leadTrack);

    UndoStack stack;

    SECTION("Diatonic third harmony calculation produces theory-correct pitch sequence") {
        std::string shadowTrackId;
        REQUIRE(stack.executeCommand(std::make_unique<AddShadowVoiceCommand>("track_lead_voice", "third", 2), project, &shadowTrackId));
        REQUIRE_FALSE(shadowTrackId.empty());

        Track* shadowTrack = findTrack(project, shadowTrackId);
        REQUIRE(shadowTrack != nullptr);
        REQUIRE(shadowTrack->regions.size() == 1);

        const auto& shadowRegion = shadowTrack->regions.front();
        REQUIRE(shadowRegion.sourceMidiTrackId == "track_lead_voice");
        REQUIRE(shadowRegion.sourceMidiRegionId == "region_lead_melody");
        REQUIRE(shadowRegion.midiNotes.size() == 7);

        std::vector<int> expectedThirds = {64, 65, 67, 69, 71, 72, 74};

        for (size_t i = 0; i < shadowRegion.midiNotes.size(); ++i) {
            REQUIRE(shadowRegion.midiNotes[i].pitch == expectedThirds[i]);
        }
    }

    SECTION("Modifying lead track marks shadow stale without automatic auto-regeneration") {
        std::string shadowTrackId;
        REQUIRE(stack.executeCommand(std::make_unique<AddShadowVoiceCommand>("track_lead_voice", "third", 2), project, &shadowTrackId));
        Track* shadowTrack = findTrack(project, shadowTrackId);
        REQUIRE(shadowTrack != nullptr);

        size_t initialShadowNotesCount = shadowTrack->regions.front().midiNotes.size();

        Track* leadTrackPtr = findTrack(project, "track_lead_voice");
        REQUIRE(leadTrackPtr != nullptr);
        leadTrackPtr->regions.front().midiNotes.push_back({"n_extra", 72, 7.0, 1.0, 0.8f}); // C5

        state::StalenessResult res = state::evaluateStaleness(project, shadowTrack->regions.front());
        REQUIRE(res.isStale == true);

        REQUIRE(shadowTrack->regions.front().midiNotes.size() == initialShadowNotesCount);
    }

    SECTION("Natural minor and major produce different hand-derived thirds") {
        project.keyScale = "natural_minor";
        project.tracks[0].regions[0].midiNotes.resize(5);
        std::string shadowTrackId;
        REQUIRE(stack.executeCommand(std::make_unique<AddShadowVoiceCommand>("track_lead_voice", "third", 2), project, &shadowTrackId));
        const auto* shadowTrack = findTrack(project, shadowTrackId);
        REQUIRE(shadowTrack != nullptr);
        const std::vector<int> expectedMinorThirds{63, 65, 67, 68, 70};
        for (size_t i = 0; i < expectedMinorThirds.size(); ++i) {
            REQUIRE(shadowTrack->regions[0].midiNotes[i].pitch == expectedMinorThirds[i]);
        }
    }

    SECTION("Two requested shadows have unique ids and different harmony content") {
        AddShadowVoiceCommand cmd("track_lead_voice", "third", 2, 2);
        REQUIRE(cmd.execute(project));
        REQUIRE(cmd.getCreatedTrackIds().size() == 2);
        REQUIRE(cmd.getCreatedTrackIds()[0] != cmd.getCreatedTrackIds()[1]);
        const auto* third = findTrack(project, cmd.getCreatedTrackIds()[0]);
        const auto* fifth = findTrack(project, cmd.getCreatedTrackIds()[1]);
        REQUIRE(third != nullptr);
        REQUIRE(fifth != nullptr);
        REQUIRE(third->regions[0].midiNotes[0].pitch == 64);
        REQUIRE(fifth->regions[0].midiNotes[0].pitch == 67);
    }
}
