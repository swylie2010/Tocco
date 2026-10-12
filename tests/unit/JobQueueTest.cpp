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

namespace {
/* F53 s4 (Q9): stands in for what a real job holds -- a stretch holds a whole decoded
   song file. The test keeps only a weak_ptr, so the memory is gone the moment the
   queue lets go of the job's functions. */
using Held = std::shared_ptr<std::vector<float>>;
using WorkFn = std::function<bool(std::function<bool()>, std::function<void(float)>, std::string&, std::string&)>;

WorkFn holdingWork(Held held, bool succeed) {
    return [held, succeed](std::function<bool()>, std::function<void(float)>, std::string& err, std::string&) {
        if (!succeed) err = "failed on purpose";
        return succeed;
    };
}

bool expiresWithin(const std::weak_ptr<std::vector<float>>& weak, int ms) {
    for (int waited = 0; waited < ms && !weak.expired(); waited += 10)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    return weak.expired();
}
} // namespace

TEST_CASE("JobQueue - an ended job lets go of what its work held (F53 s4 Q9)", "[engine][jobqueue][f53]") {
    JobQueue queue;

    SECTION("A job that finished") {
        auto work = std::make_shared<std::vector<float>>(1000);
        auto done = std::make_shared<std::vector<float>>(1000);
        std::weak_ptr<std::vector<float>> workWeak = work, doneWeak = done;
        auto id = queue.enqueue("q9_done", "Done job", 1, holdingWork(std::move(work), true),
                                [done](const Job&) {});
        done.reset();
        REQUIRE(expiresWithin(workWeak, 2000));
        REQUIRE(expiresWithin(doneWeak, 2000));
        Job snap;
        REQUIRE(queue.getJob(id, snap));
        REQUIRE(snap.status == JobStatus::Done); // still listed for the Jobs drawer
    }

    SECTION("A job that failed keeps its error") {
        auto work = std::make_shared<std::vector<float>>(1000);
        std::weak_ptr<std::vector<float>> workWeak = work;
        auto id = queue.enqueue("q9_fail", "Failed job", 1, holdingWork(std::move(work), false));
        REQUIRE(expiresWithin(workWeak, 2000));
        Job snap;
        REQUIRE(queue.getJob(id, snap));
        REQUIRE(snap.status == JobStatus::Failed);
        REQUIRE(snap.error == "failed on purpose");
    }

    SECTION("A job cancelled while it waited in line") {
        std::atomic<bool> release{false};
        queue.enqueue("q9_blocker", "Blocker", 1,
                      [&release](std::function<bool()>, std::function<void(float)>, std::string&, std::string&) {
                          while (!release.load()) std::this_thread::sleep_for(std::chrono::milliseconds(5));
                          return true;
                      });
        auto work = std::make_shared<std::vector<float>>(1000);
        std::weak_ptr<std::vector<float>> workWeak = work;
        auto id = queue.enqueue("q9_cancel", "Cancelled job", 1, holdingWork(std::move(work), true));
        REQUIRE(queue.cancelJob(id));
        release = true;
        REQUIRE(expiresWithin(workWeak, 2000));
    }
}
