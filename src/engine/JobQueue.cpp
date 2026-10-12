/**
 * JobQueue.cpp — Async non-blocking Job Queue implementation (F17: The Patient Machine)
 */
#include "JobQueue.h"
#include <common/AppLogger.h>
#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <algorithm>
#include <iostream>
#include <future>

namespace MusiqueBox {

JobQueue& JobQueue::getSharedJobQueue() {
    static JobQueue sharedQueue;
    return sharedQueue;
}

JobQueue::JobQueue() {
    mWorkerThread = std::thread(&JobQueue::workerLoop, this, JobLane::Interactive);
    mBackgroundWorkerThread = std::thread(&JobQueue::workerLoop, this, JobLane::Background);
}

JobQueue::~JobQueue() {
    shutdown();
}

void JobQueue::shutdown() {
    if (mStopping.exchange(true)) {
        return; // Already shutting down
    }

    {
        std::lock_guard<std::mutex> lock(mMutex);
        // Cancel all queued or running jobs
        for (auto& job : mAllJobs) {
            if (job->status == JobStatus::Queued || job->status == JobStatus::Running) {
                job->status = JobStatus::Cancelled;
            }
        }
        mInteractiveQueue.clear();
        mBackgroundQueue.clear();
    }
    mCv.notify_all();

    joinWorker(mWorkerThread, JobLane::Interactive, "interactive");
    joinWorker(mBackgroundWorkerThread, JobLane::Background, "background");
}

void JobQueue::joinWorker(std::thread& worker, JobLane lane, const char* laneName) {
    if (!worker.joinable()) return;
    std::unique_lock<std::mutex> lock(mWorkerExitMutex);
    const bool exited = mWorkerExitCv.wait_for(lock, std::chrono::seconds(5), [this, lane] {
        return lane == JobLane::Background ? mBackgroundWorkerExited : mInteractiveWorkerExited;
    });
    lock.unlock();
    if (exited) { worker.join(); return; }
    writeGlobalAppLog("JobQueue", std::string("Shutdown timed out for ") + laneName + " lane; detaching it.");
    worker.detach();
}

std::string JobQueue::enqueue(const std::string& kind,
                             const std::string& title,
                             int costEstimateSec,
                             std::function<bool(std::function<bool()>, std::function<void(float)>, std::string&, std::string&)> workFn,
                             std::function<void(const Job&)> onComplete,
                             const std::string& payloadJson,
                             std::function<void(const Job&)> onCancel,
                             const ProjectJobContext& projectContext,
                             JobLane lane,
                             const std::string& deduplicationKey) {
    if (mStopping.load()) {
        return "";
    }

    auto job = std::make_shared<Job>();
    job->jobId = "job_" + std::to_string(mNextJobId.fetch_add(1));
    job->kind = kind;
    job->title = title;
    job->status = JobStatus::Queued;
    job->progress = 0.0f;
    job->costEstimateSec = costEstimateSec;
    job->createdAtMs = juce::Time::currentTimeMillis();
    job->payloadJson = payloadJson;
    job->workFn = workFn;
    job->onComplete = onComplete;
    job->onCancel = onCancel;
    job->projectContext = projectContext;
    job->lane = lane;
    job->deduplicationKey = deduplicationKey;

    {
        std::lock_guard<std::mutex> lock(mMutex);
        if (!deduplicationKey.empty()) {
            for (const auto& existing : mAllJobs) {
                if (existing->deduplicationKey == deduplicationKey
                    && (existing->status == JobStatus::Queued || existing->status == JobStatus::Running))
                    return existing->jobId;
            }
        }
        mAllJobs.push_back(job);
        (lane == JobLane::Background ? mBackgroundQueue : mInteractiveQueue).push_back(job);
    }

    mCv.notify_all();
    return job->jobId;
}

bool JobQueue::claimProjectCompletion(const std::string& jobId, const std::string& projectId,
                                      uint64_t sessionGeneration, uint64_t sourceRevision,
                                      const std::vector<std::string>& affectedIds,
                                      std::string& outReason) {
    std::lock_guard<std::mutex> lock(mMutex);
    for (auto& job : mAllJobs) {
        if (job->jobId != jobId) continue;
        const auto& c = job->projectContext;
        if (job->completionClaimed) { outReason = "result was already committed"; return false; }
        if (job->status != JobStatus::Done) { outReason = "job is not successfully complete"; return false; }
        if (!c.isProjectOperation() || c.projectId != projectId
            || c.sessionGeneration != sessionGeneration || c.sourceRevision != sourceRevision
            || c.affectedIds != affectedIds) {
            job->status = JobStatus::Stale;
            job->error = "Result retained but not applied: song, session, revision, or affected objects changed";
            outReason = job->error;
            return false;
        }
        job->completionClaimed = true;
        outReason.clear();
        return true;
    }
    outReason = "job is no longer observable";
    return false;
}

size_t JobQueue::invalidateProjectJobs(const std::string& projectId, uint64_t sessionGeneration,
                                       const std::string& reason) {
    std::vector<std::pair<std::function<void(const Job&)>, Job>> callbacks;
    size_t count = 0;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        for (auto& job : mAllJobs) {
            const auto& c = job->projectContext;
            if (!c.isProjectOperation() || c.projectId != projectId
                || c.sessionGeneration != sessionGeneration || job->completionClaimed) continue;
            if (job->status == JobStatus::Queued || job->status == JobStatus::Running
                || job->status == JobStatus::Unfinished) {
                job->status = JobStatus::Cancelled;
                job->error = reason;
                job->finishedAtMs = juce::Time::currentTimeMillis();
                if (job->onCancel) callbacks.emplace_back(job->onCancel, *job);
                ++count;
            } else if (job->status == JobStatus::Done) {
                job->status = JobStatus::Stale;
                job->error = reason;
                ++count;
            }
        }
    }
    for (auto& entry : callbacks) {
        auto callback = entry.first;
        auto snapshot = entry.second;
        if (juce::JUCEApplicationBase::getInstance() != nullptr)
            juce::MessageManager::callAsync([callback, snapshot]() { callback(snapshot); });
        else
            callback(snapshot);
    }
    return count;
}

bool JobQueue::cancelJob(const std::string& jobId) {
    Job snapshot;
    std::function<void(const Job&)> onCancel;
    {
        std::lock_guard<std::mutex> lock(mMutex);
        for (auto& job : mAllJobs) {
            if (job->jobId != jobId) continue;
            if (job->status != JobStatus::Queued && job->status != JobStatus::Running
                && job->status != JobStatus::Unfinished) {
                return false;
            }
            job->status = JobStatus::Cancelled;
            job->finishedAtMs = juce::Time::currentTimeMillis();
            snapshot = *job;
            onCancel = job->onCancel;
            break;
        }
    }
    if (snapshot.jobId.empty()) return false;
    if (onCancel) {
        if (juce::JUCEApplicationBase::getInstance() != nullptr) {
            juce::MessageManager::callAsync([onCancel, snapshot]() { onCancel(snapshot); });
        } else {
            onCancel(snapshot);
        }
    }
    return true;
}

bool JobQueue::getJob(const std::string& jobId, Job& outJobSnapshot) const {
    std::lock_guard<std::mutex> lock(mMutex);

    for (const auto& job : mAllJobs) {
        if (job->jobId == jobId) {
            outJobSnapshot = *job;
            return true;
        }
    }
    return false;
}

std::vector<Job> JobQueue::listJobs() const {
    std::lock_guard<std::mutex> lock(mMutex);

    std::vector<Job> snapshots;
    snapshots.reserve(mAllJobs.size());
    for (const auto& job : mAllJobs) {
        snapshots.push_back(*job);
    }
    return snapshots;
}

int JobQueue::getBusyCount() const {
    std::lock_guard<std::mutex> lock(mMutex);

    int count = 0;
    for (const auto& job : mAllJobs) {
        if (job->status == JobStatus::Queued || job->status == JobStatus::Running ||
            job->status == JobStatus::Unfinished) {
            count++;
        }
    }
    return count;
}

void JobQueue::clearFinished() {
    std::lock_guard<std::mutex> lock(mMutex);

    mAllJobs.erase(
        std::remove_if(mAllJobs.begin(), mAllJobs.end(), [](const std::shared_ptr<Job>& job) {
            return job->status == JobStatus::Done ||
                   job->status == JobStatus::Failed ||
                   job->status == JobStatus::Cancelled ||
                   job->status == JobStatus::Stale;
        }),
        mAllJobs.end()
    );
}

// --- F40 PERSISTENCE & UNFINISHED JOBS ---

bool JobQueue::saveToFile(const std::string& filePath, const std::string& projectId,
                          const std::string& contentHash,
                          const std::map<std::string, std::string>* referenceRewrites) const {
    std::lock_guard<std::mutex> lock(mMutex);

    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("schema_version", 2);
    root->setProperty("project_id", juce::String(projectId));
    root->setProperty("project_content_hash", juce::String(contentHash));
    root->setProperty("next_job_id", static_cast<juce::int64>(mNextJobId.load()));

    juce::Array<juce::var> jobsArr;
    for (const auto& job : mAllJobs) {
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("job_id", juce::String(job->jobId));
        obj->setProperty("kind", juce::String(job->kind));
        obj->setProperty("title", juce::String(job->title));

        // Queued or Running jobs at save time are marked unfinished for recovery
        std::string statusStr = (job->status == JobStatus::Queued || job->status == JobStatus::Running)
                                ? "unfinished"
                                : jobStatusToString(job->status);
        obj->setProperty("status", juce::String(statusStr));
        obj->setProperty("progress", job->progress);
        obj->setProperty("cost_estimate_sec", job->costEstimateSec);
        std::string resultRef = job->resultRef;
        if (referenceRewrites) {
            if (const auto it = referenceRewrites->find(resultRef); it != referenceRewrites->end()) resultRef = it->second;
        }
        obj->setProperty("result_ref", juce::String(resultRef));
        obj->setProperty("error", juce::String(job->error));
        obj->setProperty("created_at_ms", static_cast<juce::int64>(job->createdAtMs));
        obj->setProperty("finished_at_ms", static_cast<juce::int64>(job->finishedAtMs));
        obj->setProperty("payload_json", juce::String(job->payloadJson));
        obj->setProperty("project_id", juce::String(job->projectContext.projectId));
        obj->setProperty("session_generation", static_cast<juce::int64>(job->projectContext.sessionGeneration));
        obj->setProperty("source_revision", static_cast<juce::int64>(job->projectContext.sourceRevision));
        obj->setProperty("output_generation", juce::String(job->projectContext.outputGeneration));
        juce::Array<juce::var> affectedIds;
        for (const auto& id : job->projectContext.affectedIds) affectedIds.add(juce::String(id));
        obj->setProperty("affected_ids", affectedIds);
        obj->setProperty("completion_claimed", job->completionClaimed);
        jobsArr.add(juce::var(obj.get()));
    }
    root->setProperty("jobs", jobsArr);

    juce::String jsonStr = juce::JSON::toString(juce::var(root.get()));
    juce::File targetFile(filePath);
    targetFile.getParentDirectory().createDirectory();

    juce::TemporaryFile tempFile(targetFile);
    if (tempFile.getFile().replaceWithText(jsonStr)) {
        return tempFile.overwriteTargetFileWithTemporary();
    }
    return false;
}

bool JobQueue::loadFromFile(const std::string& filePath, std::string& outError,
                            const std::string& expectedProjectId, const std::string& expectedContentHash,
                            bool allowLegacyImport) {
    juce::File file(filePath);
    if (!file.existsAsFile()) {
        outError = "File does not exist: " + filePath;
        return false;
    }

    constexpr juce::int64 kMaxSidecarBytes = 64ll * 1024ll * 1024ll;
    if (file.getSize() > kMaxSidecarBytes) {
        outError = "Job history exceeds the 64 MiB safety limit";
        return false;
    }
    juce::String jsonText = file.loadFileAsString();
    auto parsed = juce::JSON::parse(jsonText);
    if (parsed.isVoid() || !parsed.isObject()) {
        outError = "Invalid JSON format in job queue file";
        return false;
    }

    auto* root = parsed.getDynamicObject();
    if (!root || !root->hasProperty("schema_version")) {
        outError = "cannot resume: missing schema version";
        return false;
    }

    int version = static_cast<int>(root->getProperty("schema_version"));
    if (version != 1 && version != 2) {
        outError = "cannot resume: unsupported schema version " + std::to_string(version);
        return false;
    }

    if (version == 1 && (!expectedProjectId.empty() || !expectedContentHash.empty()) && !allowLegacyImport) {
        outError = "Legacy job history has no song identity; choose Import History or Ignore History explicitly";
        return false;
    }
    if (version == 2) {
        const auto storedId = root->getProperty("project_id").toString().toStdString();
        const auto storedHash = root->getProperty("project_content_hash").toString().toStdString();
        if (!expectedProjectId.empty() && storedId != expectedProjectId) {
            outError = "Job history belongs to a different song";
            return false;
        }
        if (!expectedContentHash.empty() && storedHash != expectedContentHash) {
            outError = "Job history belongs to a different saved revision";
            return false;
        }
    }

    auto* jobsArr = root->getProperty("jobs").getArray();
    if (!jobsArr) {
        outError = "jobs is not an array";
        return false;
    }
    constexpr int kMaxPersistedJobs = 10000;
    if (jobsArr->size() > kMaxPersistedJobs) {
        outError = "Job history exceeds the 10000-job safety limit";
        return false;
    }

    std::vector<std::shared_ptr<Job>> loadedJobs;
    loadedJobs.reserve(static_cast<size_t>(jobsArr->size()));
    for (int i = 0; i < jobsArr->size(); ++i) {
        auto* obj = jobsArr->getReference(i).getDynamicObject();
        if (!obj || !obj->hasProperty("job_id") || !obj->hasProperty("kind") || !obj->hasProperty("status")) {
            outError = "Job history contains an invalid job object";
            return false;
        }
        auto job = std::make_shared<Job>();
        job->jobId = obj->getProperty("job_id").toString().toStdString();
        job->kind = obj->getProperty("kind").toString().toStdString();
        job->title = obj->getProperty("title").toString().toStdString();
        const std::string statusStr = obj->getProperty("status").toString().toStdString();
        if (job->jobId.empty() || job->kind.empty()
            || (statusStr != "queued" && statusStr != "running" && statusStr != "done"
                && statusStr != "failed" && statusStr != "cancelled" && statusStr != "unfinished"
                && statusStr != "stale")) {
            outError = "Job history contains invalid required values";
            return false;
        }
        job->status = stringToJobStatus(statusStr);
        job->progress = static_cast<float>(obj->getProperty("progress"));
        job->costEstimateSec = static_cast<int>(obj->getProperty("cost_estimate_sec"));
        job->resultRef = obj->getProperty("result_ref").toString().toStdString();
        job->error = obj->getProperty("error").toString().toStdString();
        job->createdAtMs = static_cast<int64_t>(obj->getProperty("created_at_ms"));
        job->finishedAtMs = static_cast<int64_t>(obj->getProperty("finished_at_ms"));
        job->payloadJson = obj->hasProperty("payload_json") ? obj->getProperty("payload_json").toString().toStdString() : "";
        job->projectContext.projectId = obj->hasProperty("project_id") ? obj->getProperty("project_id").toString().toStdString() : "";
        job->projectContext.sessionGeneration = obj->hasProperty("session_generation") ? static_cast<uint64_t>(static_cast<juce::int64>(obj->getProperty("session_generation"))) : 0;
        job->projectContext.sourceRevision = obj->hasProperty("source_revision") ? static_cast<uint64_t>(static_cast<juce::int64>(obj->getProperty("source_revision"))) : 0;
        job->projectContext.outputGeneration = obj->hasProperty("output_generation") ? obj->getProperty("output_generation").toString().toStdString() : "";
        if (auto* affected = obj->getProperty("affected_ids").getArray())
            for (const auto& id : *affected) job->projectContext.affectedIds.push_back(id.toString().toStdString());
        job->completionClaimed = obj->hasProperty("completion_claimed") && static_cast<bool>(obj->getProperty("completion_claimed"));
        loadedJobs.push_back(std::move(job));
    }

    std::lock_guard<std::mutex> lock(mMutex);
    auto liveInteractiveJob = mCurrentInteractiveJob;
    auto liveBackgroundJob = mCurrentBackgroundJob;
    mAllJobs.clear();
    mInteractiveQueue.clear();
    mBackgroundQueue.clear();

    if (root->hasProperty("next_job_id")) {
        uint64_t nextId = static_cast<uint64_t>(static_cast<juce::int64>(root->getProperty("next_job_id")));
        mNextJobId.store(std::max<uint64_t>(mNextJobId.load(), nextId));
    }

    mAllJobs = std::move(loadedJobs); // unfinished jobs are deliberately not queued
    for (auto liveJob : { liveInteractiveJob, liveBackgroundJob }) {
        if (liveJob && std::none_of(mAllJobs.begin(), mAllJobs.end(),
                [&liveJob](const auto& job) { return job->jobId == liveJob->jobId; }))
            mAllJobs.push_back(std::move(liveJob));
    }
    outError.clear();
    return true;
}

std::vector<Job> JobQueue::getUnfinishedJobs() const {
    std::lock_guard<std::mutex> lock(mMutex);
    std::vector<Job> unfinished;
    for (const auto& job : mAllJobs) {
        if (job->status == JobStatus::Unfinished) {
            unfinished.push_back(*job);
        }
    }
    return unfinished;
}

bool JobQueue::resumeJob(const std::string& jobId, std::function<bool(std::function<bool()>, std::function<void(float)>, std::string&, std::string&)> workFn) {
    std::lock_guard<std::mutex> lock(mMutex);
    for (auto& job : mAllJobs) {
        if (job->jobId == jobId && job->status == JobStatus::Unfinished) {
            job->status = JobStatus::Queued;
            if (workFn) {
                job->workFn = workFn;
            }
            (job->lane == JobLane::Background ? mBackgroundQueue : mInteractiveQueue).push_back(job);
            mCv.notify_all();
            return true;
        }
    }
    return false;
}

bool JobQueue::discardUnfinishedJob(const std::string& jobId) {
    std::lock_guard<std::mutex> lock(mMutex);
    for (auto& job : mAllJobs) {
        if (job->jobId == jobId && job->status == JobStatus::Unfinished) {
            job->status = JobStatus::Cancelled;
            return true;
        }
    }
    return false;
}

namespace {
/* F53 s4 (Q9): a job that has ENDED (done, failed, cancelled) never runs again -- only
   an Unfinished job is resumed, and that path never comes through here. But the job
   stays in the list for the Jobs drawer and the agent, and it used to keep its work,
   completion and cancel functions with it, and everything THEY hold: a tempo stretch
   holds the whole decoded song file, a freeze the song and its render. The
   qualification run closed its song and Tocco still held 1.5 GB. Letting go of them
   here returns that memory; the job's status, error and result stay for whoever reads
   the list. Call with mMutex held. */
void releaseWorkLocked(Job& job) {
    job.workFn = nullptr;
    job.onComplete = nullptr;
    job.onCancel = nullptr;
}

/* F53 s3: the job this worker thread is running right now, so code deep inside the
   job (the admission door) can say "waiting for memory" or see a Cancel without a
   handle threaded through every workFn. Set only for the span of workFn. */
struct ActiveJobOnThisThread {
    JobQueue* queue{nullptr};
    std::shared_ptr<Job> job;
};
thread_local ActiveJobOnThisThread tActiveJob;

/** Sets tActiveJob for one workFn call and clears it however the call ends. */
struct ActiveJobScope {
    ActiveJobScope(JobQueue* queue, std::shared_ptr<Job> job) { tActiveJob = {queue, std::move(job)}; }
    ~ActiveJobScope() { tActiveJob = {}; }
};
} // namespace

bool JobQueue::onJobWorker() {
    return tActiveJob.queue != nullptr && tActiveJob.job != nullptr;
}

bool JobQueue::noteCurrentJobWaiting(const std::string& what) {
    if (!onJobWorker()) return false;
    std::lock_guard<std::mutex> lock(tActiveJob.queue->mMutex);
    tActiveJob.job->waitingFor = what;
    return true;
}

bool JobQueue::currentJobShouldStop() {
    if (!onJobWorker()) return false;
    if (tActiveJob.queue->mStopping.load()) return true;
    std::lock_guard<std::mutex> lock(tActiveJob.queue->mMutex);
    return tActiveJob.job->status == JobStatus::Cancelled;
}

void JobQueue::workerLoop(JobLane lane) {
    auto& queue = lane == JobLane::Background ? mBackgroundQueue : mInteractiveQueue;
    auto& current = lane == JobLane::Background ? mCurrentBackgroundJob : mCurrentInteractiveJob;
    while (!mStopping.load()) {
        std::shared_ptr<Job> currentJob = nullptr;

        {
            std::unique_lock<std::mutex> lock(mMutex);
            mCv.wait(lock, [this, lane]() {
                const auto& waiting = lane == JobLane::Background ? mBackgroundQueue : mInteractiveQueue;
                return mStopping.load() || !waiting.empty();
            });

            if (mStopping.load()) {
                break;
            }

            if (!queue.empty()) {
                currentJob = queue.front();
                queue.pop_front();
                current = currentJob;
            }
        }

        if (!currentJob) {
            continue;
        }

        // If job was cancelled while queued, skip execution
        {
            std::lock_guard<std::mutex> lock(mMutex);
            if (currentJob->status == JobStatus::Cancelled) {
                releaseWorkLocked(*currentJob); // it will never run; drop what it holds
                current = nullptr;
                continue;
            }
            currentJob->status = JobStatus::Running;
        }

        // Setup callbacks for workFn
        auto isCancelled = [this, currentJob]() -> bool {
            if (mStopping.load()) return true;
            std::lock_guard<std::mutex> lock(mMutex);
            return currentJob->status == JobStatus::Cancelled;
        };

        auto updateProgress = [this, currentJob](float p) {
            std::lock_guard<std::mutex> lock(mMutex);
            if (currentJob->status == JobStatus::Running) {
                currentJob->progress = std::clamp(p, 0.0f, 1.0f);
            }
        };

        std::string outError;
        std::string outResultRef;
        bool success = false;

        if (currentJob->workFn) {
            try {
                ActiveJobScope active(this, currentJob);
                success = currentJob->workFn(isCancelled, updateProgress, outError, outResultRef);
            } catch (const std::bad_alloc&) {
                // F53 s4: Windows refused memory mid-job (the admission door cannot see
                // another program take it in between). Say it in words a person can act
                // on -- "Unhandled exception: bad allocation" told them nothing.
                outError = "Tocco ran out of memory during \"" + currentJob->title
                         + "\" and stopped it. Close other programs and try again.";
                success = false;
            } catch (const std::exception& ex) {
                outError = std::string("Unhandled exception: ") + ex.what();
                success = false;
            } catch (...) {
                outError = "Unknown exception in worker job execution";
                success = false;
            }
        } else {
            outError = "Cannot run job of kind '" + currentJob->kind + "': work function cannot be restored";
            success = false;
        }

        // Update final job state
        Job copyForCallback;
        {
            std::lock_guard<std::mutex> lock(mMutex);
            currentJob->finishedAtMs = juce::Time::currentTimeMillis();
            currentJob->waitingFor.clear(); // a finished job waits for nothing
            if (currentJob->status == JobStatus::Cancelled) {
                // Stay cancelled
            } else if (success) {
                currentJob->status = JobStatus::Done;
                currentJob->progress = 1.0f;
                currentJob->resultRef = outResultRef;
            } else {
                currentJob->status = JobStatus::Failed;
                currentJob->error = outError;
            }
            copyForCallback = *currentJob;
            copyForCallback.workFn = nullptr; // the callback needs the result, not the work
            releaseWorkLocked(*currentJob);
            current = nullptr;
        }

        if (copyForCallback.onComplete) {
            auto cb = copyForCallback.onComplete;
            if (juce::JUCEApplicationBase::getInstance() != nullptr) {
                // Application running with active dispatch loop: route via callAsync onto message thread.
                juce::MessageManager::callAsync([cb, copyForCallback]() {
                    try {
                        cb(copyForCallback);
                    } catch (const std::exception& e) {
                        writeGlobalAppLog("JobQueue", "Completion callback for job '" + copyForCallback.jobId
                                          + "' threw: " + e.what());
                    } catch (...) {
                        writeGlobalAppLog("JobQueue", "Completion callback for job '" + copyForCallback.jobId
                                          + "' threw an unknown exception.");
                    }
                });
            } else {
                // Headless unit test environment: invoke directly on current thread.
                try {
                    cb(copyForCallback);
                } catch (const std::exception& e) {
                    writeGlobalAppLog("JobQueue", "Completion callback for job '" + copyForCallback.jobId
                                      + "' threw: " + e.what());
                } catch (...) {
                    writeGlobalAppLog("JobQueue", "Completion callback for job '" + copyForCallback.jobId
                                      + "' threw an unknown exception.");
                }
            }
        }
    }
    {
        std::lock_guard<std::mutex> lock(mWorkerExitMutex);
        (lane == JobLane::Background ? mBackgroundWorkerExited : mInteractiveWorkerExited) = true;
    }
    mWorkerExitCv.notify_all();
}

} // namespace MusiqueBox

