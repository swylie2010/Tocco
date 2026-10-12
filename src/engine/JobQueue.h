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
#include <deque>
#include <atomic>
#include <condition_variable>
#include <chrono>
#include <map>

namespace MusiqueBox {

enum class JobStatus {
    Queued,
    Running,
    Done,
    Failed,
    Cancelled,
    Unfinished,
    Stale
};

inline std::string jobStatusToString(JobStatus s) {
    switch (s) {
        case JobStatus::Queued:    return "queued";
        case JobStatus::Running:   return "running";
        case JobStatus::Done:      return "done";
        case JobStatus::Failed:    return "failed";
        case JobStatus::Cancelled: return "cancelled";
        case JobStatus::Unfinished: return "unfinished";
        case JobStatus::Stale:      return "stale";
        default:                   return "unknown";
    }
}

inline JobStatus stringToJobStatus(const std::string& str) {
    if (str == "queued") return JobStatus::Queued;
    if (str == "running") return JobStatus::Running;
    if (str == "done") return JobStatus::Done;
    if (str == "failed") return JobStatus::Failed;
    if (str == "cancelled") return JobStatus::Cancelled;
    if (str == "unfinished") return JobStatus::Unfinished;
    if (str == "stale") return JobStatus::Stale;
    return JobStatus::Queued;
}

struct ProjectJobContext {
    std::string projectId;
    uint64_t sessionGeneration{0};
    uint64_t sourceRevision{0};
    std::vector<std::string> affectedIds;
    std::string outputGeneration;
    bool isProjectOperation() const { return !projectId.empty(); }
};

/** Interactive work must never wait behind a library crawl. Background has one
    bounded worker of its own; callers cannot create a thread per file. */
enum class JobLane { Interactive, Background };

struct Job {
    std::string jobId; // Monotonic counter ID: "job_1", "job_2", ...
    std::string kind;  // e.g. "svs_synthesis", "offline_stretch", "stem_export"
    std::string title; // Human-readable label
    JobStatus status{JobStatus::Queued};
    float progress{0.0f}; // 0.0 to 1.0
    int costEstimateSec{0}; // Estimated duration in seconds
    std::string resultRef; // Output file path, takeId, or JSON result reference
    std::string error;     // Error message if Failed
    int64_t createdAtMs{0};
    int64_t finishedAtMs{0};
    std::string payloadJson; // Execution parameters/context
    ProjectJobContext projectContext;
    bool completionClaimed{false};
    JobLane lane{JobLane::Interactive};
    std::string deduplicationKey;
    /** F53 s3: while a running job is paused for room (memory), what it is waiting
        for, in words; "" when it is not waiting. The Jobs drawer and the agent read
        this same field, so the person and the agent are told the same thing. */
    std::string waitingFor;

    // Work lambda: executed on worker thread. Receives a cancellation check callback.
    // Returns true on success, false on failure (setting error string).
    std::function<bool(std::function<bool() /* isCancelled */>, std::function<void(float) /* updateProgress */>, std::string& /* outError */, std::string& /* outResultRef */)> workFn;

    // Optional completion callback (marshaled to caller/message thread)
    std::function<void(const Job&)> onComplete;
    // Optional cancellation hook. In the app it is marshalled to the message
    // thread; headless tests run it directly after the queue lock is released.
    std::function<void(const Job&)> onCancel;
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

    /** Enqueue a new job, returns assigned jobId.
     *
     * LIFETIME RULE FOR BOTH LAMBDAS (R27 sitting 2b, learned the expensive way).
     * `workFn` and `onComplete` run on a worker thread, later, and `onComplete`
     * is additionally COPIED on that worker thread (`copyForCallback = *currentJob`
     * in workerLoop). So neither may capture:
     *
     *   - `this`, or any raw pointer or reference to an object the caller owns.
     *     GenerateVariationCommand::execute captured `this` to read one string,
     *     returned immediately, and was destroyed before the worker got there:
     *     an access violation inside std::string::assign, about one run in two,
     *     blamed twice on whichever test file happened to be added last.
     *   - a `juce::Component::SafePointer` or any other `juce::WeakReference`.
     *     JUCE permits those to be touched only on the message thread, and the
     *     Job copy above touches them on the worker.
     *
     * Capture by VALUE, or hold a `std::weak_ptr` to a token and re-acquire the
     * owner on the message thread -- see LoopBrowserPanel::preloadAssetValidationCache
     * for that pattern written out.
     */
    std::string enqueue(const std::string& kind,
                        const std::string& title,
                        int costEstimateSec,
                        std::function<bool(std::function<bool()>, std::function<void(float)>, std::string&, std::string&)> workFn,
                        std::function<void(const Job&)> onComplete = nullptr,
                        const std::string& payloadJson = "",
                        std::function<void(const Job&)> onCancel = nullptr,
                        const ProjectJobContext& projectContext = {},
                        JobLane lane = JobLane::Interactive,
                        const std::string& deduplicationKey = "");

    // Cancel a job by ID (if queued or running)
    bool cancelJob(const std::string& jobId);

    // Get snapshot of a specific job
    bool getJob(const std::string& jobId, Job& outJobSnapshot) const;

    // Get snapshot of all jobs in chronological order
    std::vector<Job> listJobs() const;


    // Number of active (Queued, Running, or Unfinished) jobs
    int getBusyCount() const;

    // Clear completed/cancelled/failed jobs from history
    void clearFinished();
    bool claimProjectCompletion(const std::string& jobId, const std::string& projectId,
                                uint64_t sessionGeneration, uint64_t sourceRevision,
                                const std::vector<std::string>& affectedIds,
                                std::string& outReason);
    size_t invalidateProjectJobs(const std::string& projectId, uint64_t sessionGeneration,
                                 const std::string& reason);

    // F40 Persistence & Unfinished Jobs
    bool saveToFile(const std::string& filePath, const std::string& projectId = {},
                    const std::string& contentHash = {},
                    const std::map<std::string, std::string>* referenceRewrites = nullptr) const;
    bool loadFromFile(const std::string& filePath, std::string& outError,
                      const std::string& expectedProjectId = {}, const std::string& expectedContentHash = {},
                      bool allowLegacyImport = false);
    std::vector<Job> getUnfinishedJobs() const;
    bool resumeJob(const std::string& jobId, std::function<bool(std::function<bool()>, std::function<void(float)>, std::string&, std::string&)> workFn = nullptr);
    bool discardUnfinishedJob(const std::string& jobId);
    // Shutdown queue worker thread cleanly
    void shutdown();

    /* F53 s3 -- a job that must wait (for memory) says so from INSIDE its work.
       These read the job running on the CALLING thread, so code deep inside a job
       (the admission door) can use them without every workFn passing a handle
       down. Off a job worker there is no job: they do nothing and return false. */
    /** Set (or with "" clear) what the job on this thread is waiting for. */
    static bool noteCurrentJobWaiting(const std::string& what);
    /** True when the job on this thread was cancelled or its queue is stopping. */
    static bool currentJobShouldStop();
    /** True when the calling thread is running a job's work. */
    static bool onJobWorker();

private:
    void workerLoop(JobLane lane);
    void joinWorker(std::thread& worker, JobLane lane, const char* laneName);

    mutable std::mutex mMutex;
    std::condition_variable mCv;
    std::atomic<bool> mStopping{false};
    std::atomic<uint64_t> mNextJobId{1};

    std::vector<std::shared_ptr<Job>> mAllJobs;
    std::deque<std::shared_ptr<Job>> mInteractiveQueue;
    std::deque<std::shared_ptr<Job>> mBackgroundQueue;
    std::shared_ptr<Job> mCurrentInteractiveJob{nullptr};
    std::shared_ptr<Job> mCurrentBackgroundJob{nullptr};
    std::thread mWorkerThread;
    std::thread mBackgroundWorkerThread;
    std::mutex mWorkerExitMutex;
    std::condition_variable mWorkerExitCv;
    bool mInteractiveWorkerExited{false};
    bool mBackgroundWorkerExited{false};
};

} // namespace MusiqueBox
