/**
 * JobQueue.cpp — Async non-blocking Job Queue implementation (F17: The Patient Machine)
 */
#include "JobQueue.h"
#include <juce_events/juce_events.h>
#include <algorithm>
#include <iostream>

namespace MusiqueBox {

JobQueue& JobQueue::getSharedJobQueue() {
    static JobQueue sharedQueue;
    return sharedQueue;
}

JobQueue::JobQueue() {
    mWorkerThread = std::thread(&JobQueue::workerLoop, this);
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
        while (!mQueue.empty()) {
            mQueue.pop();
        }
    }
    mCv.notify_all();

    if (mWorkerThread.joinable()) {
        mWorkerThread.join();
    }
}

std::string JobQueue::enqueue(const std::string& kind,
                             const std::string& title,
                             int costEstimateSec,
                             std::function<bool(std::function<bool()>, std::function<void(float)>, std::string&, std::string&)> workFn,
                             std::function<void(const Job&)> onComplete) {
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
    job->workFn = workFn;
    job->onComplete = onComplete;

    {
        std::lock_guard<std::mutex> lock(mMutex);
        mAllJobs.push_back(job);
        mQueue.push(job);
    }

    mCv.notify_one();
    return job->jobId;
}

bool JobQueue::cancelJob(const std::string& jobId) {
    std::lock_guard<std::mutex> lock(mMutex);

    for (auto& job : mAllJobs) {
        if (job->jobId == jobId) {
            if (job->status == JobStatus::Queued) {
                job->status = JobStatus::Cancelled;
                // Note: It will be popped and skipped in workerLoop
                return true;
            } else if (job->status == JobStatus::Running) {
                // Mark cancelled so workFn isCancelled check returns true
                job->status = JobStatus::Cancelled;
                return true;
            }
            return false; // Already done/failed/cancelled
        }
    }
    return false;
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
        if (job->status == JobStatus::Queued || job->status == JobStatus::Running) {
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
                   job->status == JobStatus::Cancelled;
        }),
        mAllJobs.end()
    );
}

void JobQueue::workerLoop() {
    while (!mStopping.load()) {
        std::shared_ptr<Job> currentJob = nullptr;

        {
            std::unique_lock<std::mutex> lock(mMutex);
            mCv.wait(lock, [this]() {
                return mStopping.load() || !mQueue.empty();
            });

            if (mStopping.load()) {
                break;
            }

            if (!mQueue.empty()) {
                currentJob = mQueue.front();
                mQueue.pop();
                mCurrentJob = currentJob;
            }
        }

        if (!currentJob) {
            continue;
        }

        // If job was cancelled while queued, skip execution
        {
            std::lock_guard<std::mutex> lock(mMutex);
            if (currentJob->status == JobStatus::Cancelled) {
                mCurrentJob = nullptr;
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
                success = currentJob->workFn(isCancelled, updateProgress, outError, outResultRef);
            } catch (const std::exception& ex) {
                outError = std::string("Unhandled exception: ") + ex.what();
                success = false;
            } catch (...) {
                outError = "Unknown exception in worker job execution";
                success = false;
            }
        } else {
            success = true; // No-op job
        }

        // Update final job state
        Job copyForCallback;
        {
            std::lock_guard<std::mutex> lock(mMutex);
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
            mCurrentJob = nullptr;
        }

        if (copyForCallback.onComplete) {
            auto cb = copyForCallback.onComplete;
            if (auto* mm = juce::MessageManager::getInstanceWithoutCreating()) {
                mm->callAsync([cb, copyForCallback]() {
                    try {
                        cb(copyForCallback);
                    } catch (...) {}
                });
            } else {
                try {
                    cb(copyForCallback);
                } catch (...) {}
            }
        }
    }
}

} // namespace MusiqueBox
