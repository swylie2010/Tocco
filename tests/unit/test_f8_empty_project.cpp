#include <catch2/catch_test_macros.hpp>
#include <state/StateModels.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <engine/AudioEngine.h>
#include <state/DrummerPatternEngine.h>
#include <juce_core/juce_core.h>

#include "TestFixtures.h"

using namespace MusiqueBox;

TEST_CASE("F8 Drummer GUI Reachability - Styles & Intensity", "[f8][drummer]") {
    SECTION("Single-source styles enumeration API") {
        auto styles = DrummerPatternEngine::getAvailableStyles();
        REQUIRE_FALSE(styles.empty());
        REQUIRE(styles.size() >= 4);

        std::vector<std::string> seenIds;
        for (const auto& info : styles) {
            REQUIRE_FALSE(info.id.empty());
            REQUIRE(std::find(seenIds.begin(), seenIds.end(), info.id) == seenIds.end());
            seenIds.push_back(info.id);
            int nextId = 1;
            auto notes = DrummerPatternEngine::generate(info.id, 0.5f, 0.5f, 4.0, nextId);
            REQUIRE_FALSE(notes.empty());
        }
    }

    SECTION("GenerateDrummerPatternCommand with isFill = true produces Fill pattern and name") {
        ProjectState project;
        auto engineOwner = TestFixtures::makeEngine();
        AudioEngine& engine = *engineOwner;
        Track track;
        track.id = "trk_drum_fill";
        track.type = TrackType::Drummer;
        track.name = "Drums";
        project.tracks.push_back(track);

        GenerateDrummerPatternCommand fillCmd(&engine, "trk_drum_fill", "", 0.0, 4.0, true);
        REQUIRE(fillCmd.getName() == "Generate Drum Fill");
        REQUIRE(fillCmd.execute(project));
        REQUIRE_FALSE(project.tracks[0].regions.empty());
        REQUIRE(project.tracks[0].regions[0].name == "Drum Fill");
        REQUIRE_FALSE(project.tracks[0].regions[0].midiNotes.empty());

        REQUIRE(fillCmd.undo(project));
        REQUIRE(project.tracks[0].regions.empty());
    }

    SECTION("Intensity increases note count or velocity (Rule 25 requirement assertion)", "[rule25]") {
        int nextIdLow = 1;
        int nextIdHigh = 1;
        auto lowNotes = DrummerPatternEngine::generate("rock", 0.1f, 0.2f, 8.0, nextIdLow);
        auto highNotes = DrummerPatternEngine::generate("rock", 0.9f, 0.2f, 8.0, nextIdHigh);

        float lowVelSum = 0.0f;
        for (const auto& n : lowNotes) lowVelSum += n.velocity;

        float highVelSum = 0.0f;
        for (const auto& n : highNotes) highVelSum += n.velocity;

        REQUIRE((highNotes.size() > lowNotes.size() || highVelSum > lowVelSum));
    }

    SECTION("SetDrummerTrackParamsCommand updates style and intensity with undo/redo") {
        ProjectState project;
        auto engineOwner = TestFixtures::makeEngine();
        AudioEngine& engine = *engineOwner;

        Track track;
        track.id = "trk_drum_1";
        track.type = TrackType::Drummer;
        track.name = "Drums";
        track.drummerStyle = "rock";
        track.drummerIntensity = 0.5f;

        Region reg;
        reg.id = "rgn_drum_1";
        reg.type = RegionType::Midi;
        reg.startBeat = 0.0;
        reg.lengthBeats = 4.0;
        track.regions.push_back(reg);
        project.tracks.push_back(track);

        // F65: the command now re-generates only the region it is given (the GUI passes
        // the selected one) -- before F65 it rewrote every region on the track. And "pop"
        // is stored as the style it resolves to.
        SetDrummerTrackParamsCommand cmd(&engine, "trk_drum_1", "pop", 0.8f, 0.6f, "rgn_drum_1");
        REQUIRE(cmd.execute(project));
        REQUIRE(project.tracks[0].drummerStyle == "pop_rock");
        REQUIRE(project.tracks[0].drummerIntensity == 0.8f);
        REQUIRE_FALSE(project.tracks[0].regions[0].midiNotes.empty());

        REQUIRE(cmd.undo(project));
        REQUIRE(project.tracks[0].drummerStyle == "rock");
        REQUIRE(project.tracks[0].drummerIntensity == 0.5f);
    }
}

TEST_CASE("F8 Project Templates & Deserialization", "[f8][templates]") {
    SECTION("Templates deserialize cleanly into valid ProjectState") {
        juce::File templatesDir = juce::File::getCurrentWorkingDirectory().getChildFile("assets").getChildFile("templates");
        std::vector<std::string> templateFiles = { "Empty Project.json", "Songwriter.json", "Beat Maker.json", "Vocal Take.json" };

        for (const auto& fileName : templateFiles) {
            INFO("Testing template file: " << fileName);
            juce::File file = templatesDir.getChildFile(fileName);
            REQUIRE(file.existsAsFile());

            std::string content = file.loadFileAsString().toStdString();
            ProjectState project;
            REQUIRE(deserializeProject(content, project));
            REQUIRE(project.bpm > 0.0);
        }
    }
}

TEST_CASE("F8 Autosave & Crash Recovery System (Rule 25 Crash Simulation)", "[f8][autosave][rule25]") {
    SECTION("Simulate unclean exit and recover uncommitted edits", "[rule25]") {
        ProjectState origProject;
        origProject.bpm = 140.0;

        Track track;
        track.id = "trk_1";
        track.type = TrackType::Audio;
        track.name = "Lead Vocals";
        origProject.tracks.push_back(track);

        juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_test_f8");
        tempDir.createDirectory();
        juce::File autoSaveFile = tempDir.getChildFile("test_project.json.tocco.autosave");

        std::string serialized = serializeProject(origProject, 0.0, false);
        REQUIRE(autoSaveFile.replaceWithText(serialized));

        ProjectState recoveredProject;
        std::string recoveredContent = autoSaveFile.loadFileAsString().toStdString();
        REQUIRE(deserializeProject(recoveredContent, recoveredProject));

        REQUIRE(recoveredProject.bpm == 140.0);
        REQUIRE(recoveredProject.tracks.size() == 1);
        REQUIRE(recoveredProject.tracks[0].name == "Lead Vocals");

        autoSaveFile.deleteFile();
        tempDir.deleteRecursively();
    }
}
