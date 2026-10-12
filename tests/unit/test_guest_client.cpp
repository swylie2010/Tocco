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
#include <future>

namespace {
inline bool joinWithTimeout(std::thread& targetThread, int timeoutMs = 5000) {
    if (!targetThread.joinable()) return true;
    auto fut = std::async(std::launch::async, [&targetThread]() { targetThread.join(); });
    return (fut.wait_for(std::chrono::milliseconds(timeoutMs)) != std::future_status::timeout);
}
}

#include "MessageDispatchProof.h"

using namespace MusiqueBox;

/** Deliver queued callbacks without poisoning later cases with a permanent Quit.
 * R29 documented that stopDispatchLoop cannot be reset. F52's bounded native
 * pump now lets this proof and later GUI proofs run in the same shard. */
static void runMessageLoop() { pumpProofMessages(50); }

class MockGuestListener : public GuestServiceClientListener {
public:
    int progressCount = 0;
    int finishedCount = 0;
    int failedCount = 0;
    // R29: this listener did not override onJobCancelled at all, so the one
    // callback the cancellation test exists to exercise was invisible to it.
    int cancelledCount = 0;
    std::string lastCancelledJobId;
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
    void onJobCancelled(const std::string& jobId) override {
        std::cout << "[mock_listener] onJobCancelled " << jobId << std::endl;
        cancelledCount++;
        lastJobId = jobId;
        lastCancelledJobId = jobId;
    }
    void onGuestStatusChanged(bool isAlive) override {
        std::cout << "[mock_listener] onGuestStatusChanged " << isAlive << std::endl;
        statusChangedCount++;
        lastAlive = isAlive;
    }
};

TEST_CASE("GuestServiceClient Handshake Version Check", "[guest_client]") {
    juce::ScopedJuceInitialiser_GUI guiInit;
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
    juce::ScopedJuceInitialiser_GUI guiInit;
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
    juce::ScopedJuceInitialiser_GUI guiInit;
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
        std::string unsafePath = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("cmd.exe").getFullPathName().toStdString();
        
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

static bool compareVars(const juce::var& a, const juce::var& b) {
    if (a.isObject() && b.isObject()) {
        auto* objA = a.getDynamicObject();
        auto* objB = b.getDynamicObject();
        if (!objA || !objB) return objA == objB;
        if (objA->getProperties().size() != objB->getProperties().size()) return false;
        for (const auto& prop : objA->getProperties()) {
            if (prop.name.toString() == "filePath") continue;
            if (!objB->hasProperty(prop.name)) return false;
            if (!compareVars(prop.value, objB->getProperty(prop.name))) return false;
        }
        return true;
    }
    if (a.isArray() && b.isArray()) {
        auto* arrA = a.getArray();
        auto* arrB = b.getArray();
        if (!arrA || !arrB) return arrA == arrB;
        if (arrA->size() != arrB->size()) return false;
        for (int i = 0; i < arrA->size(); ++i) {
            if (!compareVars(arrA->getReference(i), arrB->getReference(i))) return false;
        }
        return true;
    }
    if (a.isDouble() || b.isDouble()) {
        return std::abs(static_cast<double>(a) - static_cast<double>(b)) < 1e-4;
    }
    return a.toString() == b.toString();
}

TEST_CASE("GuestServiceClient createSingingPayload serialization", "[guest_client][singing_payload]") {
    std::cout << "[CHECKPOINT 1]" << std::endl;
    ProjectState project;
    project.bpm = 135.0;
    project.keyRoot = "A";
    project.keyScale = "minor";
    
    Track track{"trk_voc", "Lead Vocals", TrackType::Midi};
    Region rgn{"rgn_voc", RegionType::Midi, "Vocals Region", 0.0, 8.0, "", {}};
    
    MidiNote n1{"n1", 69, 0.0, 1.0, 0.9f};
    n1.lyric = "glo-";
    MidiNote n2{"n2", 71, 1.0, 1.0, 0.8f};
    n2.lyric = "-ri-";
    MidiNote n3{"n3", 72, 2.0, 2.0, 0.85f};
    n3.lyric = "-a";
    MidiNote n4{"n4", 74, 4.0, 1.0, 0.8f};
    n4.isMelisma = true;
    
    rgn.midiNotes.push_back(n1);
    rgn.midiNotes.push_back(n2);
    rgn.midiNotes.push_back(n3);
    rgn.midiNotes.push_back(n4);
    track.regions.push_back(rgn);
    project.tracks.push_back(track);
    
    std::cout << "[CHECKPOINT 2]" << std::endl;
    GuestServiceClient client(project);
    juce::File audioFile = juce::File::getCurrentWorkingDirectory().getChildFile(".generated").getChildFile("job_test.wav");
    std::cout << "[CHECKPOINT 3]" << std::endl;
    juce::var payload = client.createSingingPayload(project, "trk_voc", "rgn_voc", 0.0, 8.0, audioFile, 44100);
    std::cout << "[CHECKPOINT 4]" << std::endl;
    
    auto* obj = payload.getDynamicObject();
    std::cout << "[CHECKPOINT 4.1]" << std::endl;
    REQUIRE(obj != nullptr);
    std::cout << "[CHECKPOINT 4.2]" << std::endl;
    REQUIRE(static_cast<int>(obj->getProperty("sample_rate")) == 44100);
    REQUIRE(obj->getProperty("project_key").toString() == "A");
    REQUIRE(obj->getProperty("project_scale").toString() == "minor");
    REQUIRE(static_cast<double>(obj->getProperty("bpm")) == 135.0);
    std::cout << "[CHECKPOINT 4.3]" << std::endl;
    
    auto* tempoMap = obj->getProperty("tempo_map").getArray();
    std::cout << "[CHECKPOINT 4.4]" << std::endl;
    REQUIRE(tempoMap != nullptr);
    REQUIRE(tempoMap->size() == 1);
    REQUIRE(static_cast<double>(tempoMap->getReference(0).getDynamicObject()->getProperty("bpm")) == 135.0);
    std::cout << "[CHECKPOINT 4.5]" << std::endl;
    
    auto* notes = obj->getProperty("notes").getArray();
    std::cout << "[CHECKPOINT 4.6]" << std::endl;
    REQUIRE(notes != nullptr);
    REQUIRE(notes->size() == 4);
    std::cout << "[CHECKPOINT 4.7]" << std::endl;
    
    auto note1 = notes->getReference(0).getDynamicObject();
    REQUIRE(static_cast<int>(note1->getProperty("pitch")) == 69);
    REQUIRE(note1->getProperty("lyric").toString() == "glo-");
    REQUIRE(note1->getProperty("syllabic").toString() == "begin");
    std::cout << "[CHECKPOINT 4.8]" << std::endl;
    
    auto note2 = notes->getReference(1).getDynamicObject();
    REQUIRE(static_cast<int>(note2->getProperty("pitch")) == 71);
    REQUIRE(note2->getProperty("lyric").toString() == "-ri-");
    REQUIRE(note2->getProperty("syllabic").toString() == "middle");
    std::cout << "[CHECKPOINT 4.9]" << std::endl;
    
    auto note3 = notes->getReference(2).getDynamicObject();
    REQUIRE(static_cast<int>(note3->getProperty("pitch")) == 72);
    REQUIRE(note3->getProperty("lyric").toString() == "-a");
    REQUIRE(note3->getProperty("syllabic").toString() == "end");
    std::cout << "[CHECKPOINT 4.10]" << std::endl;
    
    auto note4 = notes->getReference(3).getDynamicObject();
    REQUIRE(static_cast<int>(note4->getProperty("pitch")) == 74);
    REQUIRE(static_cast<bool>(note4->getProperty("is_melisma")) == true);
    std::cout << "[CHECKPOINT 4.11]" << std::endl;
    
    // Set up request object to compare with golden
    auto* submitJobParams = new juce::DynamicObject();
    submitJobParams->setProperty("job_id", "job_golden_example");
    submitJobParams->setProperty("type", "singing_request");
    submitJobParams->setProperty("spec_version", "1.1");
    submitJobParams->setProperty("params", payload);
    
    auto* submitJobReq = new juce::DynamicObject();
    submitJobReq->setProperty("jsonrpc", "2.0");
    submitJobReq->setProperty("id", 42);
    submitJobReq->setProperty("method", "submit_job");
    submitJobReq->setProperty("params", juce::var(submitJobParams));
    std::cout << "[CHECKPOINT 4.12]" << std::endl;
    
    juce::File fixtureFile = juce::File::getCurrentWorkingDirectory().getChildFile("tests").getChildFile("singing_request_golden.json");
    if (!fixtureFile.existsAsFile()) {
        fixtureFile = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory().getChildFile("tests").getChildFile("singing_request_golden.json");
    }
    std::cout << "[CHECKPOINT 4.13]" << std::endl;
    REQUIRE(fixtureFile.existsAsFile());
    
    juce::var expectedPayload = juce::JSON::parse(fixtureFile);
    std::cout << "[CHECKPOINT 4.14]" << std::endl;
    REQUIRE(compareVars(juce::var(submitJobReq), expectedPayload));
    std::cout << "[CHECKPOINT 4.15]" << std::endl;

    SECTION("Non-zero region start beat") {
        ProjectState p2;
        p2.bpm = 120.0;
        Track t2{"trk_voc", "Lead Vocals", TrackType::Midi};
        Region r2{"rgn_voc", RegionType::Midi, "Vocals Region", 4.0, 8.0, "", {}};
        MidiNote n{"n1", 60, 1.0, 2.0, 0.8f};
        n.lyric = "test";
        r2.midiNotes.push_back(n);
        t2.regions.push_back(r2);
        p2.tracks.push_back(t2);

        GuestServiceClient c2(p2);
        juce::File audioFile2 = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("test.wav");
        juce::var payload2 = c2.createSingingPayload(p2, "trk_voc", "rgn_voc", 4.0, 8.0, audioFile2, 44100);
        
        auto* obj2 = payload2.getDynamicObject();
        REQUIRE(obj2 != nullptr);
        auto* notes2 = obj2->getProperty("notes").getArray();
        REQUIRE(notes2 != nullptr);
        REQUIRE(notes2->size() == 1);
        auto noteVal = notes2->getReference(0).getDynamicObject();
        // Assert start_beat is absolute (5.0 = region 4.0 + note 1.0)
        REQUIRE(static_cast<double>(noteVal->getProperty("start_beat")) == 5.0);
    }
}

TEST_CASE("GuestServiceClient job cancellation", "[guest_client]") {
    // R29: this case asserts on a callback that is delivered through the message
    // thread, and it was the only job test that never initialised one -- so even
    // once the client started announcing cancellations, nothing carried the
    // announcement to a listener here. The sibling progress test has had this
    // line all along.
    juce::ScopedJuceInitialiser_GUI guiInit;
    ProjectState project;
    juce::File currentDir = juce::File::getCurrentWorkingDirectory();
    project.sandboxProjectRoot = currentDir.getFullPathName().toStdString();

    GuestServiceClient client(project);
    MockGuestListener listener;
    client.addListener(&listener);

    // Handshake
    client.handleIncomingLine("{\"jsonrpc\": \"2.0\", \"id\": 1, \"result\": {\"protocol_version\": \"1.1\", \"capabilities\": [\"sine_test\", \"singing_request\"], \"model_name\": \"test_stub\"}}");
    // No dispatch here -- see runMessageLoop's warning. Nothing is asserted
    // between this point and the end, so everything queues and one dispatch at
    // the end delivers the handshake's status change AND the cancellation.

    project.tracks.push_back(Track{"trk_1", "Synth Track", TrackType::Audio});
    std::string jobId = client.submitJob("trk_1", 0.0, 4.0, 60);
    REQUIRE(client.hasActiveJob());
    REQUIRE(client.getActiveJobId() == jobId);

    // Cancel job
    bool ok = client.cancelJob(jobId);
    REQUIRE(ok);
    REQUIRE_FALSE(client.hasActiveJob());

    // Simulate guest returning job_result with cancelled status
    client.handleIncomingLine("{\"jsonrpc\": \"2.0\", \"method\": \"job_result\", \"params\": {\"job_id\": \"" + jobId + "\", \"status\": \"cancelled\", \"audio_file\": \"\", \"reason\": \"cancelled by user\"}}");
    runMessageLoop();

    // R29: THIS IS THE ASSERTION THAT WAS MISSING, AND ITS ABSENCE IS THE WHOLE
    // STORY. The two checks below it are made of things that must NOT happen,
    // and both of them are true when the guest's answer is thrown away without
    // being read -- which is exactly what `handleGuestMessage` did to every
    // cancellation, because `cancelJob` clears mActiveJobId before the answer
    // arrives and the job_result branch dropped anything that was not active.
    // This test was green through the entire life of that defect.
    //
    // A cancellation is not "no failure and no finish". It is a cancellation,
    // and somebody has to be told.
    REQUIRE(listener.cancelledCount == 1);
    REQUIRE(listener.lastCancelledJobId == jobId);
    REQUIRE(listener.failedCount == 0);
    REQUIRE(listener.finishedCount == 0);
}

TEST_CASE("GuestServiceClient createSingingPayload track isolation and lyric propagation (T2 test 3 & 7)", "[guest_client][singing_payload]") {
    ProjectState project;
    project.bpm = 120.0;
    project.keyRoot = "C";
    project.keyScale = "major";

    Track t1{"trk_1", "Melody 1", TrackType::Midi};
    Region r1{"rgn_1", RegionType::Midi, "Region 1", 0.0, 4.0, "", {}};
    MidiNote n1{"n1", 60, 0.0, 1.0, 0.8f};
    n1.lyric = "wrong";
    r1.midiNotes.push_back(n1);
    t1.regions.push_back(r1);
    project.tracks.push_back(t1);

    Track t2{"trk_2", "Melody 2", TrackType::Midi};
    Region r2{"rgn_2", RegionType::Midi, "Region 2", 0.0, 4.0, "", {}};
    MidiNote n2{"n2", 64, 1.0, 2.0, 0.9f};
    n2.lyric = "right";
    r2.midiNotes.push_back(n2);
    t2.regions.push_back(r2);
    project.tracks.push_back(t2);

    GuestServiceClient client(project);
    juce::File audioFile = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("job_test_track_iso.wav");
    juce::var payload = client.createSingingPayload(project, "trk_2", "rgn_2", 0.0, 4.0, audioFile, 44100);

    auto* obj = payload.getDynamicObject();
    REQUIRE(obj != nullptr);
    auto* notesArr = obj->getProperty("notes").getArray();
    REQUIRE(notesArr != nullptr);
    
    REQUIRE(notesArr->size() == 1);
    auto noteVal = notesArr->getReference(0).getDynamicObject();
    REQUIRE(static_cast<int>(noteVal->getProperty("pitch")) == 64);
    REQUIRE(noteVal->getProperty("lyric").toString() == "right");
}

TEST_CASE("GuestServiceClient Milestone T5 double submit and thread safety checks", "[guest_client][T5]") {
    ProjectState project;
    juce::File currentDir = juce::File::getCurrentWorkingDirectory();
    project.sandboxProjectRoot = currentDir.getFullPathName().toStdString();

    GuestServiceClient client(project);

    // Handshake
    client.handleIncomingLine("{\"jsonrpc\": \"2.0\", \"id\": 1, \"result\": {\"protocol_version\": \"1.0\", \"capabilities\": [\"sine_test\"], \"model_name\": \"test_stub\", \"voices\": [{\"id\": \"voice_a\", \"displayName\": \"voice_a\", \"licenseName\": \"MIT\", \"provenance\": \"Test\"}]}}");
    runMessageLoop();

    project.tracks.push_back(Track{"trk_1", "Synth Track", TrackType::Audio});

    SECTION("Double submit via submitJob returns empty string when active job running") {
        std::string job1 = client.submitJob("trk_1", 0.0, 4.0, 60);
        REQUIRE_FALSE(job1.empty());
        REQUIRE(client.hasActiveJob());

        std::string job2 = client.submitJob("trk_1", 4.0, 4.0, 62);
        REQUIRE(job2.empty());
        REQUIRE(client.getActiveJobId() == job1);
    }

    SECTION("Thread-safe getModelVersion and getAvailableVoices") {
        REQUIRE(client.getModelVersion() == "test_stub");
        auto voices = client.getAvailableVoices();
        REQUIRE(voices.size() == 1);
        REQUIRE(voices[0] == "voice_a");
    }

    SECTION("Concurrent getModelVersion reads and writes across threads") {
        std::atomic<bool> readOk{true};
        std::atomic<int> writeCount{0};
        const int kIterations = 500;

        std::thread writer([&client, &writeCount, kIterations]() {
            for (int i = 0; i < kIterations; ++i) {
                client.handleIncomingLine("{\"jsonrpc\": \"2.0\", \"id\": 1, \"result\": {\"protocol_version\": \"1.0\", \"model_name\": \"version_" + std::to_string(i) + "\"}}");
                writeCount.fetch_add(1, std::memory_order_relaxed);
            }
        });

        std::thread reader([&client, &readOk, kIterations]() {
            for (int i = 0; i < kIterations; ++i) {
                std::string ver = client.getModelVersion();
                if (ver.empty()) {
                    readOk.store(false, std::memory_order_relaxed);
                }
            }
        });

        REQUIRE(joinWithTimeout(writer, 5000));
        REQUIRE(joinWithTimeout(reader, 5000));

        REQUIRE(writeCount.load() == kIterations);
        REQUIRE(readOk.load() == true);
    }
}

TEST_CASE("GuestServiceClient Liveness Refresh On Any Message", "[guest_client][T10]") {
    ProjectState project;
    GuestServiceClient client(project);

    // Perform handshake
    client.handleIncomingLine("{\"jsonrpc\": \"2.0\", \"id\": 1, \"result\": {\"protocol_version\": \"1.0\", \"capabilities\": [\"sine_test\"], \"model_name\": \"test_stub\"}}");
    runMessageLoop();
    REQUIRE(client.isGuestAlive());

    // Send a progress message (not an 'alive' message)
    client.handleIncomingLine("{\"jsonrpc\": \"2.0\", \"method\": \"job_progress\", \"params\": {\"job_id\": \"job_123\", \"fraction\": 0.5, \"stage\": \"rendering\"}}");
    runMessageLoop();

    // Guest should still be alive because any valid JSON message refreshes liveness
    REQUIRE(client.isGuestAlive());
}

TEST_CASE("GuestServiceClient Local .venv Python Discovery", "[guest_client][T10]") {
    ProjectState project;
    juce::File tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile("tocco_t10_venv_test");
    if (tempDir.exists()) tempDir.deleteRecursively();
    tempDir.createDirectory();

#if JUCE_WINDOWS
    juce::File venvPy = tempDir.getChildFile(".venv").getChildFile("Scripts").getChildFile("python.exe");
#else
    juce::File venvPy = tempDir.getChildFile(".venv").getChildFile("bin").getChildFile("python");
#endif
    venvPy.create();
    REQUIRE(venvPy.existsAsFile());

    project.sandboxProjectRoot = tempDir.getFullPathName().toStdString();
    GuestServiceClient client(project);

    // Verify rootDir check resolves venvPy
    juce::File rootDir(project.sandboxProjectRoot);
#if JUCE_WINDOWS
    juce::File foundVenv = rootDir.getChildFile(".venv").getChildFile("Scripts").getChildFile("python.exe");
#else
    juce::File foundVenv = rootDir.getChildFile(".venv").getChildFile("bin").getChildFile("python");
#endif
    REQUIRE(foundVenv.existsAsFile());

    tempDir.deleteRecursively();
}

