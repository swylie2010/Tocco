#include <catch2/catch_test_macros.hpp>
#include <engine/JobQueue.h>
#include <agent/GuestServiceClient.h>
#include <agent/ServiceRegistry.h>
#include <juce_core/juce_core.h>
#include <atomic>
#include <chrono>
#include <thread>

using namespace MusiqueBox;

namespace {
bool waitForStatus(JobQueue& queue, const std::string& id, JobStatus wanted) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    Job snapshot;
    while (std::chrono::steady_clock::now() < deadline) {
        if (queue.getJob(id, snapshot) && snapshot.status == wanted) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return false;
}

ProjectJobContext context(std::string project, uint64_t session, uint64_t revision) {
    ProjectJobContext result;
    result.projectId = std::move(project);
    result.sessionGeneration = session;
    result.sourceRevision = revision;
    result.affectedIds = { "track-a", "region-a" };
    result.outputGeneration = "generation-a";
    return result;
}
}

TEST_CASE("R28 project jobs reject cross-song, changed-revision, and duplicate commits",
          "[r28][job-ownership]") {
    JobQueue queue;
    const auto owner = context("song-a", 7, 41);
    const auto id = queue.enqueue("delayed_analysis", "Delayed analysis", 1,
        [](auto, auto, std::string&, std::string& result) { result = "analysis.json"; return true; },
        nullptr, "", nullptr, owner);
    REQUIRE(waitForStatus(queue, id, JobStatus::Done));

    std::string reason;
    SECTION("another song cannot claim A's result") {
        REQUIRE_FALSE(queue.claimProjectCompletion(id, "song-b", 8, 1, owner.affectedIds, reason));
        Job snapshot;
        REQUIRE(queue.getJob(id, snapshot));
        REQUIRE(snapshot.status == JobStatus::Stale);
        REQUIRE_FALSE(snapshot.completionClaimed);
    }
    SECTION("Undo revision cannot be laundered into acceptance") {
        REQUIRE_FALSE(queue.claimProjectCompletion(id, owner.projectId, owner.sessionGeneration,
                                                   owner.sourceRevision + 1, owner.affectedIds, reason));
    }
    SECTION("an accepted completion commits exactly once") {
        REQUIRE(queue.claimProjectCompletion(id, owner.projectId, owner.sessionGeneration,
                                             owner.sourceRevision, owner.affectedIds, reason));
        REQUIRE_FALSE(queue.claimProjectCompletion(id, owner.projectId, owner.sessionGeneration,
                                                   owner.sourceRevision, owner.affectedIds, reason));
        REQUIRE(reason.find("already") != std::string::npos);
    }
}

TEST_CASE("R28 loading B history retains and cancels A's detached worker",
          "[r28][job-ownership]") {
    JobQueue queue;
    std::atomic<bool> release{false};
    const auto owner = context("song-a", 3, 9);
    const auto id = queue.enqueue("delayed_separation", "Delayed separation", 1,
        [&release](auto cancelled, auto, std::string& error, std::string&) {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
            while (!release.load() && std::chrono::steady_clock::now() < deadline) {
                if (cancelled()) { error = "cancelled"; return false; }
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            }
            return !cancelled();
        }, nullptr, "", nullptr, owner);
    REQUIRE(waitForStatus(queue, id, JobStatus::Running));

    const auto sidecar = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getNonexistentChildFile("r28-b-history", ".json", false);
    {
        JobQueue history;
        REQUIRE(history.saveToFile(sidecar.getFullPathName().toStdString(), "song-b", "hash-b"));
    }
    std::string error;
    REQUIRE(queue.loadFromFile(sidecar.getFullPathName().toStdString(), error, "song-b", "hash-b"));
    Job visible;
    REQUIRE(queue.getJob(id, visible));
    REQUIRE(visible.status == JobStatus::Running);
    REQUIRE(queue.invalidateProjectJobs(owner.projectId, owner.sessionGeneration,
                                        "another song opened") == 1);
    REQUIRE(waitForStatus(queue, id, JobStatus::Cancelled));
    release = true;
    sidecar.deleteFile();
}

TEST_CASE("R28 cancel just before commit retains a stale result without a claim",
          "[r28][job-ownership]") {
    JobQueue queue;
    const auto owner = context("song-a", 1, 2);
    const auto id = queue.enqueue("analysis", "Analysis", 1,
        [](auto, auto, std::string&, std::string&) { return true; }, nullptr, "", nullptr, owner);
    REQUIRE(waitForStatus(queue, id, JobStatus::Done));
    REQUIRE(queue.invalidateProjectJobs(owner.projectId, owner.sessionGeneration,
                                        "cancelled before message-thread commit") == 1);
    std::string reason;
    REQUIRE_FALSE(queue.claimProjectCompletion(id, owner.projectId, owner.sessionGeneration,
                                               owner.sourceRevision, owner.affectedIds, reason));
    Job snapshot;
    REQUIRE(queue.getJob(id, snapshot));
    REQUIRE(snapshot.status == JobStatus::Stale);
    REQUIRE_FALSE(snapshot.completionClaimed);
}

TEST_CASE("R28 a crashed guest cannot leave its stubborn descendant writing",
          "[r28][guest-tree]") {
#if JUCE_WINDOWS
    auto& registry = ServiceRegistry::getInstance();
    registry.clearForTesting();
    juce::DynamicObject::Ptr manifest = new juce::DynamicObject();
    manifest->setProperty("service", "r28_stubborn_fixture");
    manifest->setProperty("name", "R28 stubborn child fixture");
    juce::Array<juce::var> capabilities;
    capabilities.add("spawn_stubborn_child");
    manifest->setProperty("capabilities", capabilities);
    manifest->setProperty("executable", "guest/stubborn_child_fixture.py");
    manifest->setProperty("protocol_version", "1.0");
    manifest->setProperty("timeout_ms", 5000);
    const auto source = juce::File::getCurrentWorkingDirectory().getChildFile("assets")
        .getChildFile("services").getChildFile("r28-stubborn-fixture.json");
    REQUIRE(registry.registerServiceFromJson(juce::var(manifest.get()), source));

    const auto temp = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getNonexistentChildFile("tocco-r28-tree", {}, true);
    REQUIRE(temp.createDirectory());
    const auto sentinel = temp.getChildFile("descendant-writes.bin");
    ProjectState project;
    project.sandboxProjectRoot = temp.getFullPathName().toStdString();
    GuestServiceClient client(project, "r28_stubborn_fixture", false);
    REQUIRE(client.startGuest());
    REQUIRE(client.waitForHandshake(5000));
    juce::DynamicObject::Ptr payload = new juce::DynamicObject();
    payload->setProperty("sentinel", sentinel.getFullPathName());
    REQUIRE_FALSE(client.submitCapabilityJob("r28_stubborn_fixture", "spawn_stubborn_child",
                                             "", 0.0, 1.0, juce::var(payload.get())).empty());

    const auto crashDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while ((!sentinel.existsAsFile() || client.isGuestAlive())
           && std::chrono::steady_clock::now() < crashDeadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    REQUIRE(sentinel.existsAsFile());
    REQUIRE_FALSE(client.isGuestAlive());
    const auto stoppedSize = sentinel.getSize();
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    REQUIRE(sentinel.getSize() == stoppedSize);
    client.stopGuest();
    temp.deleteRecursively();
#else
    SUCCEED("POSIX process-group lifecycle is exercised on its platform build");
#endif
}
