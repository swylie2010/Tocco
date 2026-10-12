/**
 * test_f40_sitting1_job_persistence.cpp
 *
 * Rule 25 Catch2 proof suite for Milestone F40 Sitting 1:
 * - Job Queue persistence to disk with schema versioning
 * - Unfinished job representation (no automatic resume)
 * - ResumeJobCommand and DiscardJobCommand execution
 * - Budget is never spent on work that did not run
 * - Per-project path helpers (getProjectJobQueueFile, getProjectUndoHistoryFile)
 * - Loud refusal on unsupported schema version
 * - Partial artifact safety via atomic write
 */
#include <catch2/catch_test_macros.hpp>
#include <engine/JobQueue.h>
#include <state/CommandVocabulary.h>
#include <state/StateModels.h>
#include <state/PathUtils.h>
#include <juce_core/juce_core.h>
#include <atomic>

using namespace MusiqueBox;

TEST_CASE("F40 Sitting 1: Job Queue persistence and unfinished recovery", "[f40] [f40_sitting1] [jobqueue]") {
    std::string tempDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                              .getChildFile("tocco_f40_tests_" + std::to_string(juce::Random::getSystemRandom().nextInt()))
                              .getFullPathName().toStdString();
    juce::File(tempDir).createDirectory();

    std::string queueFilePath = tempDir + "/test_queue.jobs.json";

    SECTION("Per-project path helpers resolution") {
        ProjectState p1;
        p1.projectFilePath = tempDir + "/MySong.json";
        REQUIRE(getProjectJobQueueFile(p1).getFullPathName().toStdString() == juce::File(tempDir).getChildFile("MySong.jobs.json").getFullPathName().toStdString());
        REQUIRE(getProjectUndoHistoryFile(p1).getFullPathName().toStdString() == juce::File(tempDir).getChildFile("MySong.undo.json").getFullPathName().toStdString());

        ProjectState pUnsaved;
        REQUIRE(getProjectJobQueueFile(pUnsaved).getFileName() == "unsaved_jobs.json");
        REQUIRE(getProjectUndoHistoryFile(pUnsaved).getFileName() == "unsaved_undo.json");

        REQUIRE(getProjectJobQueueFile(tempDir + "/MySong.json") == juce::File(tempDir).getChildFile("MySong.jobs.json").getFullPathName().toStdString());
        REQUIRE(getProjectUndoHistoryFile(tempDir + "/MySong.json") == juce::File(tempDir).getChildFile("MySong.undo.json").getFullPathName().toStdString());
    }

    SECTION("Enqueue jobs, save to disk, load in new queue instance, verify unfinished status") {
        JobQueue originalQueue;
        std::atomic<bool> holdJobs{true};

        std::string j1 = originalQueue.enqueue("svs_synthesis", "SVS Vocal Lead", 15,
            [](std::function<bool()>, std::function<void(float)>, std::string&, std::string& outRef) {
                outRef = "recorded_audio/take_lead.wav";
                return true;
            }, nullptr, "{\"voice\":\"lead_vocal\"}");

        std::string j2 = originalQueue.enqueue("offline_stretch", "BPM Stretch 120->140", 5,
            [&holdJobs](std::function<bool()>, std::function<void(float)>, std::string&, std::string&) {
                while (holdJobs.load()) {
                    juce::Thread::sleep(10);
                }
                return true;
            }, nullptr, "{\"ratio\":1.166}");

        std::string j3 = originalQueue.enqueue("stem_export", "Export Stems", 20,
            [&holdJobs](std::function<bool()>, std::function<void(float)>, std::string&, std::string&) {
                while (holdJobs.load()) {
                    juce::Thread::sleep(10);
                }
                return true;
            }, nullptr, "{\"format\":\"wav\"}");

        // Save queue to disk while j2/j3 are held unfinished
        REQUIRE(originalQueue.saveToFile(queueFilePath));

        // Release original queue workers
        holdJobs.store(false);

        JobQueue restoredQueue;
        std::string loadErr;
        REQUIRE(restoredQueue.loadFromFile(queueFilePath, loadErr));
        REQUIRE(loadErr.empty());

        // Unfinished jobs are counted in getBusyCount() so toggle doesn't read Jobs: 0
        REQUIRE(restoredQueue.getBusyCount() >= 1);

        auto unfinished = restoredQueue.getUnfinishedJobs();
        REQUIRE(unfinished.size() >= 1);

        bool foundUnfinished = false;
        for (const auto& job : unfinished) {
            if (job.jobId == j2 || job.jobId == j3 || job.kind == "offline_stretch" || job.kind == "stem_export") {
                foundUnfinished = true;
                REQUIRE(job.status == JobStatus::Unfinished);
            }
        }
        REQUIRE(foundUnfinished);
    }

    SECTION("ResumeJobCommand refuses un-rebuildable workFn without budget deduction") {
        JobQueue queue;
        std::atomic<bool> holdJobs{true};

        std::string jId = queue.enqueue("svs_synthesis", "Unfinished SVS Job", 10,
            [&holdJobs](std::function<bool()>, std::function<void(float)>, std::string&, std::string&) {
                while (holdJobs.load()) juce::Thread::sleep(10);
                return true;
            }, nullptr, "{\"test\":true}");

        REQUIRE(queue.saveToFile(queueFilePath));
        holdJobs.store(false);

        std::string err;
        REQUIRE(queue.loadFromFile(queueFilePath, err));

        auto unfinished = queue.getUnfinishedJobs();
        REQUIRE_FALSE(unfinished.empty());
        std::string targetJobId = unfinished.front().jobId;

        ProjectState project;
        project.serviceBudget = 50;

        // Resume job without workFn should fail BEFORE budget deduction
        ResumeJobCommand resumeCmd(targetJobId, &queue);
        REQUIRE_FALSE(resumeCmd.execute(project));
        REQUIRE(project.serviceBudget == 50); // Budget NOT deducted!
        REQUIRE(resumeCmd.getErrorMessage().find("work function cannot be restored") != std::string::npos);

        Job unrestoredJob;
        REQUIRE(queue.getJob(targetJobId, unrestoredJob));
        REQUIRE(unrestoredJob.status == JobStatus::Unfinished);
    }

    SECTION("ResumeJobCommand with valid workFn and DiscardJobCommand execution") {
        JobQueue queue;
        std::atomic<bool> holdJobs{true};

        std::string jId = queue.enqueue("svs_synthesis", "Unfinished SVS Job", 10,
            [&holdJobs](std::function<bool()>, std::function<void(float)>, std::string&, std::string&) {
                while (holdJobs.load()) juce::Thread::sleep(10);
                return true;
            }, nullptr, "{\"test\":true}");

        REQUIRE(queue.saveToFile(queueFilePath));
        holdJobs.store(false);

        std::string err;
        REQUIRE(queue.loadFromFile(queueFilePath, err));

        auto unfinished = queue.getUnfinishedJobs();
        REQUIRE_FALSE(unfinished.empty());
        std::string targetJobId = unfinished.front().jobId;

        // Supply valid workFn to resume
        auto validWorkFn = [](std::function<bool()>, std::function<void(float)>, std::string&, std::string&) {
            return true;
        };
        queue.resumeJob(targetJobId, validWorkFn);

        Job resumedJob;
        const auto resumeDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        do {
            REQUIRE(queue.getJob(targetJobId, resumedJob));
            if (resumedJob.status == JobStatus::Done || resumedJob.status == JobStatus::Failed)
                break;
            juce::Thread::sleep(1);
        } while (std::chrono::steady_clock::now() < resumeDeadline);
        REQUIRE(resumedJob.status == JobStatus::Done);

        // Discard job test
        holdJobs.store(true);
        std::string jDiscardId = queue.enqueue("stem_export", "Unfinished Stem Export", 8,
            [&holdJobs](std::function<bool()>, std::function<void(float)>, std::string&, std::string&) {
                while (holdJobs.load()) juce::Thread::sleep(10);
                return true;
            }, nullptr, "");
        REQUIRE(queue.saveToFile(queueFilePath));
        holdJobs.store(false);

        REQUIRE(queue.loadFromFile(queueFilePath, err));
        
        unfinished = queue.getUnfinishedJobs();
        std::string discardTargetId = "";
        for (const auto& job : unfinished) {
            if (job.kind == "stem_export") {
                discardTargetId = job.jobId;
                break;
            }
        }
        REQUIRE_FALSE(discardTargetId.empty());

        ProjectState project;
        project.serviceBudget = 50;
        DiscardJobCommand discardCmd(discardTargetId, &queue);
        REQUIRE(discardCmd.execute(project));

        Job discardedJob;
        REQUIRE(queue.getJob(discardTargetId, discardedJob));
        REQUIRE(discardedJob.status == JobStatus::Cancelled);
    }

    SECTION("Loud refusal on unsupported schema version") {
        auto* root = new juce::DynamicObject();
        root->setProperty("schema_version", 999);
        root->setProperty("jobs", juce::Array<juce::var>());

        juce::File badVersionFile(tempDir + "/bad_version.jobs.json");
        badVersionFile.replaceWithText(juce::JSON::toString(juce::var(root)));

        JobQueue queue;
        std::string loadErr;
        bool result = queue.loadFromFile(badVersionFile.getFullPathName().toStdString(), loadErr);
        REQUIRE_FALSE(result);
        REQUIRE(loadErr.find("cannot resume: unsupported schema version 999") != std::string::npos);
    }

    SECTION("Atomic file writing prevents partial artifacts on abort") {
        std::string targetPath = tempDir + "/render_output.wav";
        
        // Successful write
        bool success = writeJobFileAtomically(targetPath, [](const std::string& tempPath) {
            juce::File(tempPath).replaceWithText("complete audio data");
            return true;
        });
        REQUIRE(success);
        REQUIRE(juce::File(targetPath).existsAsFile());
        REQUIRE(juce::File(targetPath).loadFileAsString() == "complete audio data");

        // Aborted write
        std::string abortPath = tempDir + "/aborted_output.wav";
        bool failedWrite = writeJobFileAtomically(abortPath, [](const std::string& tempPath) {
            juce::File(tempPath).replaceWithText("partial audio data...");
            return false; // Simulate failure/abort
        });
        REQUIRE_FALSE(failedWrite);
        REQUIRE_FALSE(juce::File(abortPath).existsAsFile());
        REQUIRE_FALSE(juce::File(abortPath + ".tmp").existsAsFile());
    }

    juce::File(tempDir).deleteRecursively();
}
