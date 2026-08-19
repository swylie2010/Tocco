/**
 * JobQueueTest.cpp — Unit tests for JobQueue (F17: The Patient Machine)
 */
#include <catch2/catch_test_macros.hpp>
#include <engine/JobQueue.h>
#include <thread>
#include <chrono>

using namespace MusiqueBox;

TEST_CASE("JobQueue - Enqueue, Execution, and State Transitions", "[engine][jobqueue]") {
    JobQueue queue;

    SECTION("Successful Job Execution") {
        std::atomic<bool> executed{false};
        std::string jobId = queue.enqueue(
            "test_kind",
            "Test Job 1",
            2,
            [&executed](std::function<bool()> isCancelled, std::function<void(float)> updateProgress, std::string& outErr, std::string& outRes) {
                updateProgress(0.5f);
                if (isCancelled()) return false;
                outRes = "res_123";
                executed = true;
                return true;
            }
        );

        REQUIRE(!jobId.empty());
        REQUIRE(jobId == "job_1");

        // Wait for execution
        int retries = 50;
        while (retries-- > 0 && !executed.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        REQUIRE(executed.load());

        Job jobSnap;
        REQUIRE(queue.getJob("job_1", jobSnap));
        REQUIRE(jobSnap.status == JobStatus::Done);
        REQUIRE(jobSnap.progress == 1.0f);
        REQUIRE(jobSnap.resultRef == "res_123");
    }

    SECTION("Failing Job Execution") {
        std::string jobId = queue.enqueue(
            "test_fail",
            "Failing Job",
            1,
            [](std::function<bool()>, std::function<void(float)>, std::string& outErr, std::string&) {
                outErr = "Failed due to network timeout";
                return false;
            }
        );

        // Wait for worker to finish
        int retries = 50;
        Job jobSnap;
        while (retries-- > 0) {
            if (queue.getJob(jobId, jobSnap) && jobSnap.status == JobStatus::Failed) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }

        REQUIRE(jobSnap.status == JobStatus::Failed);
        REQUIRE(jobSnap.error == "Failed due to network timeout");
    }

    SECTION("Cancellation of Queued Job") {
        // Enqueue a long running job first
        std::atomic<bool> longJobStarted{false};
        std::string job1 = queue.enqueue(
            "slow_kind",
            "Slow Job",
            5,
            [&longJobStarted](std::function<bool()>, std::function<void(float)>, std::string&, std::string&) {
                longJobStarted = true;
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                return true;
            }
        );

        // Enqueue second job that we will cancel while in queue
        std::string job2 = queue.enqueue(
            "test_cancel",
            "Cancelled Job",
            1,
            [](std::function<bool()>, std::function<void(float)>, std::string&, std::string&) {
                return true;
            }
        );

        REQUIRE(queue.cancelJob(job2));

        Job snap2;
        REQUIRE(queue.getJob(job2, snap2));
        REQUIRE(snap2.status == JobStatus::Cancelled);
    }
}
