/**
 * test_f43_sitting3_arrangement_proposals.cpp — Rule 25 Proof Suite for F43 Sitting 3
 *
 * Tests "Something like this" arrangement proposals (ProposeArrangementCommand),
 * neighbourhood structural parameters, melodic non-reproduction hard spec boundary,
 * muted non-destructive region proposals, AcceptProposalCommand unmutes, and
 * ProjectState / SongCard provenance record serialization.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <state/CommandVocabulary.h>
#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <state/SongCard.h>
#include <engine/SongAnalyzer.h>
#include <engine/AudioEngine.h>
#include <agent/McpServer.h>
#include <algorithm>
#include <string>
#include <vector>

using namespace MusiqueBox;

TEST_CASE("F43 Sitting 3: ProposeArrangementCommand 'Something Like This'", "[f43][f43_sitting3]") {
    ProjectState project;
    UndoStack undoStack;

    SongAnalysisData analysis;
    analysis.hasAnalysis = true;
    analysis.sourceFilePath = "test_reference_track.wav";
    analysis.detectedBpm = 135.0;
    analysis.detectedKeyRoot = "G";
    analysis.detectedKeyMode = "major";

    SectionMarker s1{"sec_1", "Intro", 0.0, 0.0};
    SectionMarker s2{"sec_2", "Verse", 16.0, 16.0};
    SectionMarker s3{"sec_3", "Chorus", 48.0, 48.0};
    analysis.sectionMarkers = { s1, s2, s3 };

    auto cmd = std::make_unique<ProposeArrangementCommand>(
        analysis, 0.05, "tests/fixtures/f43c/genres_95.json");
    bool ok = undoStack.executeCommand(std::move(cmd), project);

    REQUIRE(ok);
    REQUIRE(project.tracks.size() == 3);
    REQUIRE(project.derivedFromSource == "test_reference_track.wav");
    REQUIRE(project.derivationType == "something_like_this");
    REQUIRE_FALSE(project.derivationTimestamp.empty());

    // Verify all proposed regions are muted (gain == 0.0f) and marked as generated proposals
    for (const auto& trk : project.tracks) {
        REQUIRE_FALSE(trk.regions.empty());
        for (const auto& reg : trk.regions) {
            REQUIRE(reg.gain == 0.0f);
            REQUIRE(reg.isGenerated);
            REQUIRE(reg.serviceId == "propose_arrangement");
            REQUIRE(reg.capabilityName == "something_like_this");
        }
    }

    // Verify undo restores previous state
    undoStack.undo(project);
    REQUIRE(project.tracks.empty());
    REQUIRE(project.derivedFromSource.empty());
}

// STRUCK BY F43c: the old "melodic non-reproduction" case invented a local
// sourceMelodyPitches vector that ProposeArrangementCommand never received.
// Therefore no implementation could copy that melody and the assertion could
// never fail. The command proposes accompaniment from measured corpus profiles;
// it makes no claim to compare audio against a MIDI melody it was not given.
// F43C_STRUCK_MELODY_PROOF: the command has no source-melody input, so the old
// overlap assertion could not observe production behaviour and is retired.

TEST_CASE("F43 Sitting 3: SongCard Provenance Serialization", "[f43][f43_sitting3]") {
    ProjectState project;
    UndoStack undoStack;

    SongAnalysisData analysis;
    analysis.hasAnalysis = true;
    analysis.sourceFilePath = "acoustic_demo.wav";
    analysis.detectedBpm = 110.0;

    auto cmd = std::make_unique<ProposeArrangementCommand>(
        analysis, 0.0, "tests/fixtures/f43c/genres_95.json");
    undoStack.executeCommand(std::move(cmd), project);

    AudioMeasurements meas;
    meas.durationSeconds = 120.0;
    meas.durationBeats = 240.0;
    meas.peakDbFS = -3.0f;
    meas.rmsDbFS = -15.0f;

    SongCard card = SongCard::createFromProject(project, meas, "Derived Song Test");
    REQUIRE(card.derivedFromSource == "acoustic_demo.wav");
    REQUIRE(card.derivationType == "something_like_this");
    REQUIRE_FALSE(card.derivationTimestamp.empty());

    std::string md = card.toMarkdownString();
    REQUIRE(md.find("acoustic_demo.wav") != std::string::npos);
    REQUIRE(md.find("something_like_this") != std::string::npos);

    std::string json = card.toJsonString();
    REQUIRE(json.find("derived_from_source") != std::string::npos);
    REQUIRE(json.find("acoustic_demo.wav") != std::string::npos);
}

TEST_CASE("F43 Sitting 3: AcceptProposalCommand Unmutes Proposed Region", "[f43][f43_sitting3]") {
    ProjectState project;
    UndoStack undoStack;

    auto cmd = std::make_unique<ProposeArrangementCommand>(
        "", 0.05, "tests/fixtures/f43c/genres_95.json");
    undoStack.executeCommand(std::move(cmd), project);

    REQUIRE_FALSE(project.tracks.empty());
    std::string trackId = project.tracks[0].id;
    std::string regionId = project.tracks[0].regions[0].id;

    REQUIRE(project.tracks[0].regions[0].gain == 0.0f);
    REQUIRE(project.tracks[0].regions[0].isGenerated);

    // Accept proposal unmutes region to 1.0f and clears isGenerated flag
    auto acceptCmd = std::make_unique<AcceptProposalCommand>(trackId, regionId);
    bool accepted = undoStack.executeCommand(std::move(acceptCmd), project);

    REQUIRE(accepted);
    REQUIRE(project.tracks[0].regions[0].gain == 1.0f);
    REQUIRE_FALSE(project.tracks[0].regions[0].isGenerated);

    // Undo accept restores proposal mute state
    undoStack.undo(project);
    REQUIRE(project.tracks[0].regions[0].gain == 0.0f);
    REQUIRE(project.tracks[0].regions[0].isGenerated);
}
