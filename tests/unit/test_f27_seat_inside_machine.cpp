/*
 * test_f27_seat_inside_machine.cpp
 * ==============================================================================
 * Unit tests for Milestone F27 ("The Seat Inside The Machine"):
 *   Sitting 1: Socket Generalization & Data Service Registry
 *   Sitting 2: Musical Capabilities & Proposal Architecture (suggest_part, continue_part, critique_range)
 *   Sitting 3: Job Tray Visibility, Deadlines, Quarantine, and Service Budget
 * ==============================================================================
 */

#include <catch2/catch_test_macros.hpp>
#include <agent/ServiceRegistry.h>
#include <agent/GuestServiceClient.h>
#include <agent/McpServer.h>
#include <state/CommandVocabulary.h>
#include <state/StateModels.h>

using namespace MusiqueBox;

TEST_CASE("F27 Sitting 1: ServiceRegistry loads json and validates capabilities", "[f27_sitting1]") {
    auto& registry = ServiceRegistry::getInstance();
    registry.clearForTesting();

    juce::var jsonVar = juce::JSON::parse(
        R"({
            "service": "test_synth",
            "name": "Test Synthesizer Service",
            "capabilities": ["suggest_part", "continue_part"],
            "executable": "guest/test_synth.py",
            "protocol_version": "1.0",
            "timeout_ms": 15000,
            "license": "MIT"
        })"
    );

    REQUIRE(registry.registerServiceFromJson(jsonVar));
    REQUIRE(registry.hasCapability("test_synth", "suggest_part"));
    REQUIRE(registry.hasCapability("test_synth", "continue_part"));
    REQUIRE_FALSE(registry.hasCapability("test_synth", "sing_midi"));

    // Capability validation checks
    std::string okVal = registry.validateCapabilityRequest("test_synth", "suggest_part", "1.0");
    REQUIRE(okVal.empty());

    std::string missingCapVal = registry.validateCapabilityRequest("test_synth", "critique_range", "1.0");
    REQUIRE(missingCapVal.find("Capability refusal: service 'test_synth' does not declare capability 'critique_range'") != std::string::npos);

    std::string unknownServiceVal = registry.validateCapabilityRequest("unknown_svc", "suggest_part", "1.0");
    REQUIRE(unknownServiceVal.find("Capability refusal: service 'unknown_svc' is not registered") != std::string::npos);

    std::string versionMismatchVal = registry.validateCapabilityRequest("test_synth", "suggest_part", "2.0");
    REQUIRE(versionMismatchVal.find("protocol version mismatch") != std::string::npos);
}

TEST_CASE("F27 Sitting 1: P4 s3 launch security path validation", "[f27_sitting1]") {
    // A hypothetical install directory under the temp folder: the guard compares
    // path components, so nothing here has to exist and nothing is machine-specific.
    const juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory);
    juce::File installDir = tempDir.getChildFile("Tocco");
    juce::File validExec = installDir.getChildFile("guest").getChildFile("singing_voice.py");
    juce::File invalidExec = tempDir.getChildFile("malicious.py");

    REQUIRE(ServiceRegistry::isPathAllowedToLaunch(validExec, installDir));
    REQUIRE_FALSE(ServiceRegistry::isPathAllowedToLaunch(invalidExec, installDir));
}

TEST_CASE("F27 Sitting 2: AcceptProposalCommand and SetServiceBudgetCommand", "[f27_sitting2]") {
    ProjectState project;
    UndoStack undoStack;

    Track track;
    track.id = "trk_1";
    track.name = "Vocal Track";
    track.type = TrackType::Midi;

    Region region;
    region.id = "rgn_prop_1";
    region.name = "Proposed Vocal Part";
    region.startBeat = 0.0;
    region.lengthBeats = 4.0;
    region.gain = 0.0f; // muted proposal
    region.isGenerated = true;
    region.serviceId = "singing_voice";
    region.capabilityName = "suggest_part";

    track.regions.push_back(region);
    project.tracks.push_back(track);

    // Test AcceptProposalCommand
    AcceptProposalCommand acceptCmd("trk_1", "rgn_prop_1");
    REQUIRE(undoStack.executeCommand(std::make_unique<AcceptProposalCommand>(acceptCmd), project));

    // Verify unmuted / committed
    REQUIRE(project.tracks[0].regions[0].gain == 1.0f);
    REQUIRE_FALSE(project.tracks[0].regions[0].isGenerated);

    // Test Undo
    REQUIRE(undoStack.undo(project));
    REQUIRE(project.tracks[0].regions[0].gain == 0.0f);
    REQUIRE(project.tracks[0].regions[0].isGenerated);

    // Test SetServiceBudgetCommand
    REQUIRE(project.serviceBudget == 10);
    SetServiceBudgetCommand budgetCmd(25);
    REQUIRE(undoStack.executeCommand(std::make_unique<SetServiceBudgetCommand>(budgetCmd), project));
    REQUIRE(project.serviceBudget == 25);

    REQUIRE(undoStack.undo(project));
    REQUIRE(project.serviceBudget == 10);
}

TEST_CASE("F27 Sitting 3: GuestServiceClient quarantine management", "[f27_sitting3]") {
    ProjectState project;
    GuestServiceClient client(project);

    REQUIRE_FALSE(client.isServiceQuarantined("bad_service"));
    client.quarantineService("bad_service", "3 consecutive protocol violations");
    REQUIRE(client.isServiceQuarantined("bad_service"));
    REQUIRE(client.getQuarantineReason("bad_service") == "3 consecutive protocol violations");

    // Submitting job to quarantined service should fail immediately
    std::string jobId = client.submitCapabilityJob("bad_service", "suggest_part", "trk_1", 0.0, 4.0, juce::var());
    REQUIRE(jobId.empty());
}
