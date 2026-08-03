/**
 * test_guest_client.cpp — unit tests for GuestServiceClient.
 *
 * Verifies SVS subprocess protocol, version check, job progression,
 * and sandbox path safety enforcement.
 */
#include <catch2/catch_test_macros.hpp>
#include <agent/GuestServiceClient.h>
#include <state/StateModels.h>
#include <state/PathUtils.h>
#include <iostream>

using namespace MusiqueBox;

static void runMessageLoop() {
    juce::MessageManager::getInstance()->callAsync([]() {
        juce::MessageManager::getInstance()->stopDispatchLoop();
    });
    juce::MessageManager::getInstance()->runDispatchLoop();
    juce::MessageManager::deleteInstance();
}

class MockGuestListener : public GuestServiceClientListener {
public:
    int progressCount = 0;
    int finishedCount = 0;
    int failedCount = 0;
    int statusChangedCount = 0;
    bool lastAlive = false;
    std::string lastJobId;
    std::string lastAudioFile;
    std::string lastTrackId;
    std::string lastFailedReason;
    float lastFraction = 0.0f;
    std::string lastStage;

    void onJobProgress(const std::string& jobId, float fraction, const std::string& stage) override {
        std::cout << "[mock_listener] onJobProgress " << jobId << " " << fraction << std::endl;
        progressCount++;
        lastJobId = jobId;
        lastFraction = fraction;
        lastStage = stage;
    }
    void onJobFinished(const std::string& jobId, const std::string& audioFile, const std::string& trackId, double startBeat, double lengthBeats) override {
        std::cout << "[mock_listener] onJobFinished " << jobId << " " << audioFile << std::endl;
        finishedCount++;
        lastJobId = jobId;
        lastAudioFile = audioFile;
        lastTrackId = trackId;
    }
    void onJobFailed(const std::string& jobId, const std::string& reason) override {
        std::cout << "[mock_listener] onJobFailed " << jobId << " " << reason << std::endl;
        failedCount++;
        lastJobId = jobId;
        lastFailedReason = reason;
    }
    void onGuestStatusChanged(bool isAlive) override {
        std::cout << "[mock_listener] onGuestStatusChanged " << isAlive << std::endl;
        statusChangedCount++;
        lastAlive = isAlive;
    }
};

TEST_CASE("GuestServiceClient Handshake Version Check", "[guest_client]") {
    ProjectState project;
    GuestServiceClient client(project);
    MockGuestListener listener;
    client.addListener(&listener);

    SECTION("Valid 1.0 version handshake") {
        client.handleIncomingLine("{\"jsonrpc\": \"2.0\", \"id\": 1, \"result\": {\"protocol_version\": \"1.0\", \"capabilities\": [\"sine_test\"], \"model_name\": \"test_stub\"}}");
        runMessageLoop();
        REQUIRE(client.isGuestAlive());
        REQUIRE(listener.statusChangedCount > 0);
        REQUIRE(listener.lastAlive == true);
    }

    SECTION("Invalid 2.0 version handshake causes termination") {
        client.handleIncomingLine("{\"jsonrpc\": \"2.0\", \"id\": 1, \"result\": {\"protocol_version\": \"2.0\", \"capabilities\": [\"sine_test\"], \"model_name\": \"test_stub\"}}");
        runMessageLoop();
        REQUIRE_FALSE(client.isGuestAlive());
        REQUIRE(listener.failedCount > 0);
        REQUIRE(listener.lastFailedReason == "Protocol version mismatch");
    }

    client.removeListener(&listener);
}

TEST_CASE("GuestServiceClient Job Progress Tracking", "[guest_client]") {
    ProjectState project;
    juce::File currentDir = juce::File::getCurrentWorkingDirectory();
    project.sandboxProjectRoot = currentDir.getFullPathName().toStdString();
    
    std::cout << "[test] Sandbox project root: " << project.sandboxProjectRoot << std::endl;

    GuestServiceClient client(project);
    MockGuestListener listener;
    client.addListener(&listener);

    // Queue simulated handshake response
    client.handleIncomingLine("{\"jsonrpc\": \"2.0\", \"id\": 1, \"result\": {\"protocol_version\": \"1.0\", \"capabilities\": [\"sine_test\"], \"model_name\": \"test_stub\"}}");

    // Submit job (synchronous)
    project.tracks.push_back(Track{"trk_1", "Synth Track", TrackType::Audio});
    std::string jobId = client.submitJob("trk_1", 4.0, 4.0, 69);
    std::cout << "[test] Submitted job ID: " << jobId << std::endl;
    REQUIRE_FALSE(jobId.empty());
    REQUIRE(client.hasActiveJob());
    REQUIRE(client.getActiveJobId() == jobId);

    // Queue progress notification
    std::string progressLine = "{\"jsonrpc\": \"2.0\", \"method\": \"job_progress\", \"params\": {\"job_id\": \"" + jobId + "\", \"fraction\": 0.5, \"stage\": \"rendering\"}}";
    std::cout << "[test] Queueing progress line: " << progressLine << std::endl;
    client.handleIncomingLine(progressLine);

    // Run message loop once to dispatch all queued callbacks
    runMessageLoop();

    REQUIRE(client.isGuestAlive());
    REQUIRE(listener.progressCount > 0);
    REQUIRE(listener.lastJobId == jobId);
    REQUIRE(listener.lastFraction == 0.5f);
    REQUIRE(listener.lastStage == "rendering");

    client.removeListener(&listener);
}

TEST_CASE("GuestServiceClient Sandbox Path Safety Enforcement", "[guest_client]") {
    ProjectState project;
    juce::File currentDir = juce::File::getCurrentWorkingDirectory();
    project.projectFilePath = currentDir.getChildFile("project.mbx").getFullPathName().toStdString();
    project.sandboxProjectRoot = currentDir.getFullPathName().toStdString();

    std::cout << "[test] projectFilePath: " << project.projectFilePath << std::endl;
    std::cout << "[test] sandboxProjectRoot: " << project.sandboxProjectRoot << std::endl;

    GuestServiceClient client(project);
    MockGuestListener listener;
    client.addListener(&listener);

    // Queue handshake response
    client.handleIncomingLine("{\"jsonrpc\": \"2.0\", \"id\": 1, \"result\": {\"protocol_version\": \"1.0\", \"capabilities\": [\"sine_test\"], \"model_name\": \"test_stub\"}}");

    // Submit job (synchronous)
    project.tracks.push_back(Track{"trk_1", "Audio Track", TrackType::Audio});
    std::string jobId = client.submitJob("trk_1", 4.0, 4.0, 69);
    REQUIRE_FALSE(jobId.empty());

    juce::File genDir = currentDir.getChildFile(".generated");
    if (!genDir.exists()) {
        genDir.createDirectory();
    }

    SECTION("Safe file path works") {
        std::string safePath = "<project-root>/.generated/" + jobId + ".wav";
        juce::File touchedFile = genDir.getChildFile(jobId + ".wav");
        touchedFile.create();
        
        std::cout << "[test] Safe file check: notifyFinished safePath: " << safePath << std::endl;
        client.notifyFinished(jobId, safePath, "trk_1", 4.0, 4.0);
        
        runMessageLoop();

        REQUIRE(client.isGuestAlive());
        REQUIRE(listener.finishedCount == 1);
        REQUIRE(listener.lastTrackId == "trk_1");
        
        touchedFile.deleteFile();
    }

    SECTION("Unsafe file path outside .generated sandbox is rejected") {
        std::string unsafePath = "C:/Windows/System32/cmd.exe";
        
        std::cout << "[test] Unsafe file check: notifyFinished unsafePath: " << unsafePath << std::endl;
        client.notifyFinished(jobId, unsafePath, "trk_1", 4.0, 4.0);
        
        runMessageLoop();

        REQUIRE(listener.finishedCount == 0);
        REQUIRE(listener.failedCount == 1);
        REQUIRE(listener.lastFailedReason == "sandbox violation");
        REQUIRE_FALSE(client.isGuestAlive());
    }

    client.removeListener(&listener);
}
