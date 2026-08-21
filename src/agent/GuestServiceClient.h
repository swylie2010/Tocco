#pragma once
#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <state/StateModels.h>
#include <map>
#include <string>
#include <vector>
#include <memory>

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

    GuestServiceClient(ProjectState& project);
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
    std::string submitJob(const std::string& trackId, double startBeat, double lengthBeats, int pitch, const std::string& voice = "", const std::string& sourceMidiTrackId = "", const std::string& sourceMidiRegionId = "");
    std::string submitRegenerateJob(const std::string& regenerateRegionId, const std::string& trackId, double startBeat, double lengthBeats, const std::string& voice, const std::string& payloadJson);
    bool cancelJob(const std::string& jobId);
    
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
    std::atomic<int> mNextJsonRpcId{2};
    std::map<int, std::pair<std::string, std::string>> mPendingRpcRequests;

    std::vector<std::string> mAvailableVoices;
    std::vector<GuestVoice> mVoicesWithMetadata;
    std::string mModelVersion;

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
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(GuestServiceClient)
};

} // namespace MusiqueBox
