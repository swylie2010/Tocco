#pragma once
#include <set>
#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <state/StateModels.h>
#include <engine/JobQueue.h>
#include <map>
#include <string>
#include <vector>
#include <memory>
#include <thread>

namespace MusiqueBox {

struct GuestJob {
    std::string jobId;
    std::string type;
    std::string trackId;
    double startBeat{0.0};
    double lengthBeats{4.0};
    float progress{0.0f};
    std::string status; // "queued", "running", "ok", "cancelled", "error"
    std::string audioFile;
    std::string errorReason;
    double latencySeconds{0.0};
    std::string voice;
    std::string modelVersion;
    std::string singingRequestPayload;
    std::string sourceMidiTrackId;
    std::string sourceMidiRegionId;
    std::string regenerateRegionId;
    double requestBpm{120.0};
    bool imported{false};
    std::string projectId;
    uint64_t sessionGeneration{0};
    uint64_t sourceRevision{0};
    std::vector<std::string> affectedIds;
    std::string outputGeneration;
};

class GuestServiceClientListener {
public:
    virtual ~GuestServiceClientListener() = default;
    virtual void onJobProgress(const std::string& jobId, float fraction, const std::string& stage) = 0;
    virtual void onJobFinished(const std::string& jobId, const std::string& audioFile, const std::string& trackId, double startBeat, double lengthBeats) = 0;
    virtual void onJobFailed(const std::string& jobId, const std::string& reason) = 0;
    virtual void onJobCancelled(const std::string& jobId) {}
    virtual void onGuestStatusChanged(bool isAlive) = 0;
};

class GuestServiceClient : public juce::Thread {
public:
    static GuestServiceClient* getActiveInstance();

    explicit GuestServiceClient(ProjectState& project,
                                std::string serviceId = {},
                                bool registerAsActiveInstance = true);
    ~GuestServiceClient() override;

    void addListener(GuestServiceClientListener* listener);
    void removeListener(GuestServiceClientListener* listener);

    bool isGuestAlive() const;
    bool isHandshakeCompleted() const { return mHandshakeCompleted.load(); }
    bool waitForHandshake(int maxTimeoutMs = 5000);
    
    // Spawns process and starts read thread
    bool startGuest();
    void stopGuest();

    // Job management
    std::string submitJob(const std::string& trackId, double startBeat, double lengthBeats, int pitch, const std::string& voice = "", const std::string& sourceMidiTrackId = "", const std::string& sourceMidiRegionId = "", const ProjectJobContext& context = {});
    std::string submitRegenerateJob(const std::string& regenerateRegionId, const std::string& trackId, double startBeat, double lengthBeats, const std::string& voice, const std::string& payloadJson, const ProjectJobContext& context = {});
    std::string submitCapabilityJob(const std::string& serviceId, const std::string& capabilityName, const std::string& trackId, double startBeat, double lengthBeats, const juce::var& payload);
    bool cancelJob(const std::string& jobId);

    /**
     * R36 (0.1.3 retest N2): while one of these is alive, a failure raised on this thread goes
     * back to the caller as reason() instead of to the listeners. An AI's tool call must get its
     * answer as a sentence, not put a blocking pop-up in front of the musician.
     */
    class QuietFailures {
    public:
        explicit QuietFailures(GuestServiceClient& client);
        ~QuietFailures();
        std::string reason() const;
    private:
        GuestServiceClient& mClient;
    };

    /** Remember that an AI started this job, so a later failure is not a blocking pop-up. */
    void markAgentJob(const std::string& jobId);
    bool isAgentJob(const std::string& jobId) const;
    bool markJobImported(const std::string& jobId);
    bool claimJobImport(const std::string& jobId, const ProjectJobContext& current,
                        std::string& outReason);
    
    // F27 Service capability & quarantine inspection
    std::vector<std::string> getGuestCapabilities() const;
    bool isServiceQuarantined(const std::string& serviceId);
    void quarantineService(const std::string& serviceId, const std::string& reason);
    void unquarantineService(const std::string& serviceId);
    std::string getQuarantineReason(const std::string& serviceId) const;
    
    static juce::var createSingingPayload(const ProjectState& project, const std::string& trackId, const std::string& regionId, double startBeat, double lengthBeats, const juce::File& audioFile, int sampleRate = 44100);
    static std::pair<int, int> countTruncatedNotes(const Region& midiRegion, double startBeat, double lengthBeats);
    
    std::vector<GuestJob> getJobs() const;
    bool hasActiveJob() const;
    std::string getActiveJobId() const;
    std::vector<std::string> getAvailableVoices() const;
    std::vector<GuestVoice> getVoicesWithMetadata() const;
    void setVoicesWithMetadata(const std::vector<GuestVoice>& voices);
    std::string getModelVersion() const;

    void run() override; // Thread run loops stdout reading

    // Internal callback - must be public for timers, but should not be called by users
    void handleHeartbeat();
    
    // Public for unit testing
    void handleIncomingLine(const std::string& line);
    void notifyFinished(const std::string& jobId, const std::string& audioFile, const std::string& trackId, double startBeat, double lengthBeats);

private:
    void joinSpawnThreadWithDeadline();
    void handleProcessExit();
    bool writeToGuest(const juce::var& json);
    
    void notifyProgress(const std::string& jobId, float fraction, const std::string& stage);
    void notifyFailed(const std::string& jobId, const std::string& reason);
    void notifyCancelled(const std::string& jobId);
    void notifyStatusChanged(bool isAlive);

    ProjectState& mProject;
    
    // Subprocess handles (Windows specific, with basic fallback/placeholders)
#if JUCE_WINDOWS
    void* mChildStd_IN_Wr{nullptr};
    void* mChildStd_OUT_Rd{nullptr};
    void* mProcessHandle{nullptr};
    void* mThreadHandle{nullptr};
    void* mJobObjectHandle{nullptr};
#else
    int mChildStd_IN_Wr{-1};
    int mChildStd_OUT_Rd{-1};
    int mChildPid{-1};
#endif

    std::atomic<bool> mGuestIsAlive{false};
    std::atomic<bool> mHandshakeCompleted{false};
    std::atomic<juce::uint32> mLastHeartbeatTime{0};
    std::atomic<int> mGuestGeneration{0};
    std::atomic<int> mLastExitCode{-1};
    
    mutable std::mutex mLifecycleMutex;
    mutable juce::CriticalSection mJobMutex;
    std::map<std::string, GuestJob> mJobs;
    std::string mActiveJobId;
    mutable juce::CriticalSection mQuietLock;
    juce::Thread::ThreadID mQuietThread{nullptr};
    std::string mQuietReason;
    std::set<std::string> mAgentJobs;
    std::atomic<int> mNextJsonRpcId{2};
    std::map<int, std::pair<std::string, std::string>> mPendingRpcRequests;

    std::vector<std::string> mAvailableVoices;
    std::vector<GuestVoice> mVoicesWithMetadata;
    std::string mModelVersion;
    // Empty selects the original singing guest.  A non-empty id resolves the
    // executable from ServiceRegistry, so heavyweight capabilities occupy the
    // same protocol socket without being hard-coded into the host.
    std::string mServiceId;
    bool mRegisteredAsActiveInstance{true};

    std::vector<std::string> mGuestCapabilities;
    std::map<std::string, bool> mQuarantinedServices;
    std::map<std::string, std::string> mQuarantineReasons;
    std::map<std::string, juce::int64> mQuarantineTimestamps;

    juce::ListenerList<GuestServiceClientListener> mListeners;
    
    // Heartbeat monitoring timer
    class HeartbeatChecker : public juce::Timer {
    public:
        HeartbeatChecker(GuestServiceClient& client) : mClient(client) {}
        void timerCallback() override { mClient.handleHeartbeat(); }
    private:
        GuestServiceClient& mClient;
    };
    std::unique_ptr<HeartbeatChecker> mHeartbeatChecker;
    std::shared_ptr<std::atomic<bool>> mAliveToken;
    std::mutex mSpawnMutex;
    std::thread mSpawnThread;
    std::atomic<bool> mSpawnRunning{false};
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(GuestServiceClient)
};

} // namespace MusiqueBox
