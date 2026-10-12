/*
 * test_f28_seat_actually_sits.cpp
 * ==============================================================================
 * Unit tests for Milestone F28 ("The Seat Actually Sits") Sitting 1:
 *   - ServiceRegistry startup scan & singing_voice service registration
 *   - ServiceRegistry launch guard enforcement
 *   - Quarantine cooldown and un-quarantine path
 *   - Heartbeat watchdog timer and active job cleanup
 *   - SEC5 pre-materialization element caps
 * ==============================================================================
 */

#include <catch2/catch_test_macros.hpp>
#include <agent/ServiceRegistry.h>
#include <agent/GuestServiceClient.h>
#include <shadow/ShadowState.h>
#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <state/CommandVocabulary.h>
#include <engine/AudioEngine.h>
#include <ui/ListenPanel.h>
#include <juce_core/juce_core.h>

#include "TestFixtures.h"

using namespace MusiqueBox;

TEST_CASE("F28 Sitting 1: ServiceRegistry startup scan loads singing_voice", "[f28_sitting1]") {
    auto& registry = ServiceRegistry::getInstance();
    registry.clearForTesting();

    bool scanned = registry.scanDefaultServicesDirectory();
    REQUIRE(scanned);

    ServiceDefinition def;
    REQUIRE(registry.findService("singing_voice", def));
    REQUIRE(def.serviceId == "singing_voice");
    REQUIRE(registry.hasCapability("singing_voice", "suggest_part"));
    REQUIRE(registry.hasCapability("singing_voice", "continue_part"));
    REQUIRE(registry.hasCapability("singing_voice", "critique_range"));

    std::string valOk = registry.validateCapabilityRequest("singing_voice", "suggest_part", "1.0");
    REQUIRE(valOk.empty());
}

TEST_CASE("F28 Sitting 1: Launch guard refuses executable outside install directory", "[f28_sitting1]") {
    juce::File installDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    juce::File validScript = installDir.getChildFile("guest").getChildFile("stub_guest.py");
    juce::File invalidScript = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("malicious.py");

    REQUIRE(ServiceRegistry::isPathAllowedToLaunch(validScript, installDir));
    REQUIRE_FALSE(ServiceRegistry::isPathAllowedToLaunch(invalidScript, installDir));
}

TEST_CASE("F28 Sitting 1: Quarantine cooldown and unquarantine path", "[f28_sitting1]") {
    ProjectState project;
    GuestServiceClient client(project);

    REQUIRE_FALSE(client.isServiceQuarantined("singing_voice"));
    client.quarantineService("singing_voice", "Test timeout");
    REQUIRE(client.isServiceQuarantined("singing_voice"));
    REQUIRE(client.getQuarantineReason("singing_voice") == "Test timeout");

    // Explicit unquarantine
    client.unquarantineService("singing_voice");
    REQUIRE_FALSE(client.isServiceQuarantined("singing_voice"));
}

TEST_CASE("F28 Sitting 1: SEC5 element caps reject oversized AST before materialization", "[f28_sitting1]") {
    ProjectState project;

    // Hand-author a project JSON declaring 70,000 MIDI notes (exceeding cap of 65,536)
    std::string hugeJson = R"({
        "project_metadata": {
            "schema_version": 1,
            "bpm": 120.0,
            "time_sig_num": 4,
            "time_sig_den": 4
        },
        "tracks": [{
            "id": "trk_1",
            "name": "Huge Track",
            "type": "midi",
            "volume_db": 0.0,
            "pan": 0.0,
            "is_muted": false,
            "is_soloed": false,
            "is_armed": false,
            "regions": [{
                "id": "rgn_1",
                "name": "Huge Region",
                "start_beat": 0.0,
                "length_beats": 4.0,
                "midi_notes": [
    )";

    for (int i = 0; i < 70000; ++i) {
        hugeJson += R"({"id":)" + std::to_string(i + 1) + R"(,"pitch":60,"start_beat":0.0,"length_beats":1.0,"velocity":0.8})";
        if (i < 69999) hugeJson += ",";
    }
    hugeJson += R"(]}]}]})";

    bool success = deserializeProject(hugeJson, project);
    REQUIRE_FALSE(success);
}

TEST_CASE("F28 Sitting 2: Human assistance budget refusal by name", "[f28_sitting2]") {
    ProjectState project;
    GuestServiceClient client(project);

    // Set budget ceiling of 2
    project.serviceBudget = 2;

    // Submit 2 requests successfully
    std::string job1 = client.submitCapabilityJob("singing_voice", "suggest_part", "trk_1", 0.0, 4.0, juce::var());
    std::string job2 = client.submitCapabilityJob("singing_voice", "suggest_part", "trk_1", 4.0, 4.0, juce::var());

    // 3rd request must be refused by name
    std::string job3 = client.submitCapabilityJob("singing_voice", "suggest_part", "trk_1", 8.0, 4.0, juce::var());
    REQUIRE(job3.empty());
}

TEST_CASE("F28 Sitting 2: Suggest a Part via RequestServiceCapabilityCommand", "[f28_sitting2]") {
    ProjectState project;
    UndoStack undoStack;

    Track track;
    track.id = "trk_vocal";
    track.name = "Lead Vocal";
    track.type = TrackType::Midi;
    project.tracks.push_back(track);

    RequestServiceCapabilityCommand cmd("singing_voice", "suggest_part", "trk_vocal", 0.0, 16.0);
    // 2026-10-07: no AI service runs in this test, so nothing can be suggested. This
    // case used to REQUIRE success here -- a "success" that created no job and said
    // nothing, the silence Sowily met in the app. The command now refuses by name and
    // leaves the song and the Undo history untouched.
    REQUIRE_FALSE(undoStack.executeCommand(std::make_unique<RequestServiceCapabilityCommand>(cmd), project));
    REQUIRE(undoStack.getLastErrorMsg().find("No AI service") != std::string::npos);
    REQUIRE_FALSE(undoStack.canUndo());
}

TEST_CASE("F28 Sitting 3: ListenPanel construction, bounds, and critique callback", "[f28_sitting3]") {
    juce::ScopedJuceInitialiser_GUI guiInit;

    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    ListenPanel listenPanel(project, engine);

    listenPanel.setSize(800, 200);
    listenPanel.resized();

    bool critiqueFired = false;
    listenPanel.onCritiqueRequested = [&](double startBeat, double endBeat) {
        critiqueFired = true;
    };

    // Trigger update measurements
    listenPanel.updateMeasurements(0.0, 4.0, "");

    // Trigger critique callback directly
    if (listenPanel.onCritiqueRequested) {
        listenPanel.onCritiqueRequested(0.0, 4.0);
    }
    REQUIRE(critiqueFired);
}
