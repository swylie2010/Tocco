#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <state/DrummerCharacterRegistry.h>
#include <state/DrummerPatternEngine.h>
#include <state/UndoStack.h>
#include <set>
#include <numeric>
#include <cmath>

using namespace MusiqueBox;

TEST_CASE("F39 Sitting 1: Drummer Characters & Micro-timing", "[f39][f39_sitting1]") {
    // Force loading default characters
    auto& registry = DrummerCharacterRegistry::getInstance();
    registry.loadDefaultCharacters();
    auto characters = registry.getAllCharacters();

    REQUIRE(characters.size() >= 8);

    SECTION("All 8 shipped characters generate statistically distinct onset/velocity/swing metrics") {
        struct FeatureVector {
            std::string id;
            float onsetDensity; // notes per beat
            float velVariance;  // variance of velocity
            float swingRatio;   // average offbeat position fraction
        };

        std::vector<FeatureVector> features;

        for (const auto& ch : characters) {
            int noteId = 1;
            auto notes = DrummerPatternEngine::generate(ch.id, 0.7f, 0.5f, 32.0, noteId, false);
            REQUIRE_FALSE(notes.empty());

            float onsetDensity = static_cast<float>(notes.size()) / 32.0f;

            // Velocity variance
            float meanVel = 0.0f;
            for (const auto& n : notes) meanVel += n.velocity;
            meanVel /= notes.size();

            float varVel = 0.0f;
            for (const auto& n : notes) {
                float diff = n.velocity - meanVel;
                varVel += diff * diff;
            }
            varVel /= notes.size();

            // Swing ratio: offbeat average subBeat position
            float offbeatSum = 0.0f;
            int offbeatCount = 0;
            for (const auto& n : notes) {
                double sub = std::fmod(n.startBeat, 1.0);
                if (sub > 0.4 && sub < 0.8) {
                    offbeatSum += static_cast<float>(sub);
                    offbeatCount++;
                }
            }
            float avgSwingSubBeat = offbeatCount > 0 ? (offbeatSum / offbeatCount) : 0.5f;

            features.push_back({ch.id, onsetDensity, varVel, avgSwingSubBeat});
        }

        // Verify no two characters have identical (onsetDensity, velVariance, swingRatio) vectors
        for (size_t i = 0; i < features.size(); ++i) {
            for (size_t j = i + 1; j < features.size(); ++j) {
                bool diffDensity = std::abs(features[i].onsetDensity - features[j].onsetDensity) > 0.01f;
                bool diffVar = std::abs(features[i].velVariance - features[j].velVariance) > 0.0001f;
                bool diffSwing = std::abs(features[i].swingRatio - features[j].swingRatio) > 0.005f;
                
                REQUIRE((diffDensity || diffVar || diffSwing));
            }
        }
    }

    SECTION("Swing at 60% produces offbeats at computed position beat + 0.60") {
        // F65: swing is now a direction on the recipe, applied to a style's off-beat
        // eighths; the old free function went with the hard-coded bars. Same promise.
        DrummerRecipe r;
        r.styleId = "swung_acoustic";
        r.swing = 0.60f;
        r.complexity = 1.0f;
        r.fills = 0.0f;
        int noteId = 1;
        const auto notes = DrummerPatternEngine::generate(r, 4.0, 4, noteId).notes;
        bool sawOffbeat = false;
        for (const auto& n : notes) {
            const double sub = std::fmod(n.startBeat, 1.0);
            if (sub < 0.01) continue;
            if (std::abs(sub - (0.5 + 0.60 * (2.0 / 3.0 - 0.5))) < 1e-4) sawOffbeat = true;   // 0.5 + 0.1 = 0.6
        }
        REQUIRE(sawOffbeat);
    }

    SECTION("SetDrummerCharacterCommand & GenerateDrummerPatternCommand with followTrack") {
        ProjectState project;

        Track guitarTrack;
        guitarTrack.id = "track_guitar";
        guitarTrack.name = "Rhythm Guitar";

        Region r;
        r.id = "reg_g1";
        r.startBeat = 0.0;
        r.lengthBeats = 16.0;
        
        // Syncopated guitar chords at beats 0.0, 1.25, 2.5, 3.75
        MidiNote n1; n1.startBeat = 0.0; guitarTrack.regions.push_back(r);
        guitarTrack.regions[0].midiNotes.push_back({ "n1", 60, 0.0, 0.5, 0.8f });
        guitarTrack.regions[0].midiNotes.push_back({ "n2", 60, 1.25, 0.5, 0.8f });
        guitarTrack.regions[0].midiNotes.push_back({ "n3", 60, 2.5, 0.5, 0.8f });
        // F65 s2: the follower refuses fewer than four hits as "too few to follow"
        // rather than guessing, so the same figure is played again in bar 2.
        guitarTrack.regions[0].midiNotes.push_back({ "n4", 60, 4.0, 0.5, 0.8f });
        guitarTrack.regions[0].midiNotes.push_back({ "n5", 60, 5.25, 0.5, 0.8f });
        guitarTrack.regions[0].midiNotes.push_back({ "n6", 60, 6.5, 0.5, 0.8f });

        Track drumTrack;
        drumTrack.id = "track_drums";
        drumTrack.name = "Drummer";
        drumTrack.type = TrackType::Drummer;

        project.tracks.push_back(guitarTrack);
        project.tracks.push_back(drumTrack);

        UndoStack stack;

        REQUIRE(stack.executeCommand(std::make_unique<SetDrummerCharacterCommand>("track_drums", "elvin_jazz", "track_guitar"), project));

        auto* dt = findTrack(project, "track_drums");
        REQUIRE(dt != nullptr);
        // F65: retired persona ids are stored as the style that replaced them
        // (assets/drummers/swung_acoustic.json lists elvin_jazz under "replaces").
        REQUIRE(dt->drummerStyle == "swung_acoustic");
        REQUIRE(dt->drummerFollowTrackId == "track_guitar");

        REQUIRE(stack.executeCommand(std::make_unique<GenerateDrummerPatternCommand>("track_drums", "elvin_jazz", 16.0, "track_guitar"), project));

        dt = findTrack(project, "track_drums");
        REQUIRE_FALSE(dt->regions.empty());

        // Check that kick/snare accent hit has snapped to guitar onset at 1.25 or 2.5
        bool foundAlignedHit = false;
        for (const auto& note : dt->regions[0].midiNotes) {
            if ((note.pitch == 36 || note.pitch == 38) && (std::abs(note.startBeat - 1.25) < 1e-3 || std::abs(note.startBeat - 2.5) < 1e-3)) {
                foundAlignedHit = true;
                break;
            }
        }
        REQUIRE(foundAlignedHit);
    }
}
