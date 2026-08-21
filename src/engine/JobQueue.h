/**
 * JobQueue.h — Async non-blocking Job Queue for Tocco DAW (F17: The Patient Machine)
 *
 * Decouples long-running operations (SVS vocal synthesis, offline stretch renders, stem exports)
 * from both the real-time audio thread and the GUI message thread.
 */
#pragma once

#include <string>
#include <vector>
#include <memory>
#include <functional>
#include <mutex>
#include <thread>
#include <queue>
#include <atomic>
#include <condition_variable>
#include <chrono>

namespace MusiqueBox {

enum class JobStatus {
    Queued,
    Running,
    Done,
    Failed,
    Cancelled
};

inline std::string jobStatusToString(JobStatus s) {
    switch (s) {
        case JobStatus::Queued:    return "queued";
        case JobStatus::Running:   return "running";
        case JobStatus::Done:      return "done";
        case JobStatus::Failed:    return "failed";
        case JobStatus::Cancelled: return "cancelled";
        default:                   return "unknown";
    }
}

struct Job {
    std::string jobId; // Monotonic counter ID: "job_1", "job_2", ...
    std::string kind;  // e.g. "svs_synthesis", "offline_stretch", "stem_export"
    std::string title; // Human-readable label
    JobStatus status{JobStatus::Queued};
    float progress{0.0f}; // 0.0 to 1.0
    int costEstimateSec{0}; // Estimated duration in seconds
    std::string resultRef; // Output file path, takeId, or JSON result reference
    std::string error;     // Error message if Failed
    
    // Work lambda: executed on worker thread. Receives a cancellation check callback.
    // Returns true on success, false on failure (setting error string).
    std::function<bool(std::function<bool() /* isCancelled */>, std::function<void(float) /* updateProgress */>, std::string& /* outError */, std::string& /* outResultRef */)> workFn;

    // Optional completion callback (marshaled to caller/message thread)
    std::function<void(const Job&)> onComplete;
};

class JobQueue {
public:
    JobQueue();
    ~JobQueue();

    // Prevent copy/move
    JobQueue(const JobQueue&) = delete;
    JobQueue& operator=(const JobQueue&) = delete;

    // Shared global JobQueue instance for application-wide background jobs
    static JobQueue& getSharedJobQueue();

    // Enqueue a new job, returns assigned jobId
    std::string enqueue(const std::string& kind,
                        const std::string& title,
                        int costEstimateSec,
                        std::function<bool(std::function<bool()>, std::function<void(float)>, std::string&, std::string&)> workFn,
                        std::function<void(const Job&)> onComplete = nullptr);

    // Cancel a job by ID (if queued or running)
    bool cancelJob(const std::string& jobId);

    // Get snapshot of a specific job
    bool getJob(const std::string& jobId, Job& outJobSnapshot) const;

    // Get snapshot of all jobs in chronological order
    std::vector<Job> listJobs() const;

    // Number of active (Queued or Running) jobs
    int getBusyCount() const;

    // Clear completed/cancelled/failed jobs from history
    void clearFinished();

    // Shutdown queue worker thread cleanly
    void shutdown();

private:
    void workerLoop();

    mutable std::mutex mMutex;
    std::condition_variable mCv;
    std::atomic<bool> mStopping{false};
    std::atomic<uint64_t> mNextJobId{1};

    std::vector<std::shared_ptr<Job>> mAllJobs;
    std::queue<std::shared_ptr<Job>> mQueue;
    std::shared_ptr<Job> mCurrentJob{nullptr};
    std::thread mWorkerThread;
};

} // namespace MusiqueBox
