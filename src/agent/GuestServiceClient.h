#pragma once
#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <state/StateModels.h>
#include <map>
#include <string>
#include <vector>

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
};

class GuestServiceClientListener {
public:
    virtual ~GuestServiceClientListener() = default;
    virtual void onJobProgress(const std::string& jobId, float fraction, const std::string& stage) = 0;
    virtual void onJobFinished(const std::string& jobId, const std::string& audioFile, const std::string& trackId, double startBeat, double lengthBeats) = 0;
    virtual void onJobFailed(const std::string& jobId, const std::string& reason) = 0;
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
    
    // Spawns process and starts read thread
    bool startGuest();
    void stopGuest();

    // Job management
    std::string submitJob(const std::string& trackId, double startBeat, double lengthBeats, int pitch);
    bool cancelJob(const std::string& jobId);
    
    std::vector<GuestJob> getJobs() const;
    bool hasActiveJob() const;
    std::string getActiveJobId() const;

    void run() override; // Thread run loops stdout reading

    // Internal callback - must be public for timers, but should not be called by users
    void handleHeartbeat();
    
    // Public for unit testing
    void handleIncomingLine(const std::string& line);
    void notifyFinished(const std::string& jobId, const std::string& audioFile, const std::string& trackId, double startBeat, double lengthBeats);

private:
    void handleProcessExit();
    void writeToGuest(const juce::var& json);
    
    void notifyProgress(const std::string& jobId, float fraction, const std::string& stage);
    void notifyFailed(const std::string& jobId, const std::string& reason);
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
    std::atomic<juce::uint32> mLastHeartbeatTime{0};
    
    mutable juce::CriticalSection mJobMutex;
    std::map<std::string, GuestJob> mJobs;
    std::string mActiveJobId;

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
    
    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(GuestServiceClient)
};

} // namespace MusiqueBox
