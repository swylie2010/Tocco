/**
 * McpServer manages the Model Context Protocol (MCP) JSON-RPC 2.0 stdio loop,
 * mapping incoming LLM tool calls to authoritative project mutations.
 */
#pragma once
#include <juce_core/juce_core.h>
#include <state/StateModels.h>
#include <engine/AudioEngine.h>
#include <state/UndoStack.h>
#include <shadow/ShadowStateBuffer.h>

#include <agent/GuestServiceClient.h>

#include <engine/JobQueue.h>

namespace MusiqueBox {

static constexpr const char* kServerName = "ToccoPairStudio";

inline std::string formatJobFailure(const std::string& jobId, const std::string& reason, const std::string& detail) {
    if (detail.empty()) {
        return "Job " + jobId + " failed: " + reason;
    }
    return "Job " + jobId + " failed: " + reason + " (" + detail + ")";
}

class McpServer : public juce::Thread, public GuestServiceClientListener {
public:
    McpServer(ProjectState& project, AudioEngine& engine, UndoStack& undoStack, ShadowStateBuffer& shadowBuffer, bool isHeadless = false, bool enableFileIpcExplicit = false);
    ~McpServer() override;

    /**
     * Runs the blocking stdio loop. Reads JSON-RPC packets from stdin
     * and dispatches responses to stdout.
     */
    void run() override;

    void startServer() { startThread(); }
    void stopServer();
    void processLine(const std::string& line);
    std::atomic<bool> mLastIpcRequestWasFile{false};

    /**
     * Bounded message thread wait (Rule 23). Computes a wall-clock deadline
     * before looping and logs a structured timeout if expired.
     */
    bool waitForMessageThread(juce::WaitableEvent& done, int timeoutMs, const char* whatFor);

    void updateGuiSentinel();
    void sweepIpcLitter();

private:
    void sendResponse(const juce::var& responseObj, const std::string& projectFilePath = "");
    void sendNotification(const juce::var& notificationObj);
    void sendErrorResponse(const juce::var& reqId, int errorCode, const std::string& message, const std::string& projectFilePath = "");

    // --- JSON-RPC Handlers ---
    void handleInitialize(const juce::var& reqId);
    void handleToolsList(const juce::var& reqId);
    void handleToolsCall(const juce::var& reqId, const juce::var& params);
    void handleResourcesList(const juce::var& reqId);
    void handleResourcesRead(const juce::var& reqId, const juce::var& params);
    std::string generateCommandReference() const;
    std::string generateCompositionGuide() const;

    // --- Tool Execution Backends ---
    void executeGetShadowState(const juce::var& reqId);
    void executeDispatchCommand(const juce::var& reqId, const std::string& cmdName, const juce::var& args);
    void executeGetEngineStatus(const juce::var& reqId);
    void executeGetGuiStatus(const juce::var& reqId);
    void executeGetMidiNotes(const juce::var& reqId, const juce::var& params);
    void executeGetUndoHistory(const juce::var& reqId);
    void executeAnalyzeAudioFile(const juce::var& reqId, const juce::var& params);
    void executeGenerateAudioStub(const juce::var& reqId, const juce::var& params);
    void executeRegenerateVocalTake(const juce::var& reqId, const juce::var& params);
    void executeGetJobStatus(const juce::var& reqId, const juce::var& params);
    void executeListJobs(const juce::var& reqId);
    void executeGetJob(const juce::var& reqId, const juce::var& params);
    void executeCancelJob(const juce::var& reqId, const juce::var& params);
    void injectResponseMeta(juce::DynamicObject* result);
    bool parseAndExecute(const std::string& cmdName, const juce::var& args);

    struct CommandInfo {
        std::string name;
        std::string description;
        bool isUndoable;
        juce::var inputSchema;
        std::function<bool(const juce::var& args, ProjectState& proj, AudioEngine& eng, UndoStack& stack, std::string& outCreatedId)> handler;
    };
    std::vector<CommandInfo> mRegistry;
    void initializeRegistry();

    std::string serializeProjectStateSafe(std::string* outProjectPath = nullptr);
    bool validateAndCleanArgs(const CommandInfo& cmd, const juce::var& inputArgs, juce::var& cleanedArgs, std::string& errorReason);

    // --- State References ---
    juce::File getAssetsDir() const;
    ProjectState& mProject;
    AudioEngine& mEngine;
    UndoStack& mUndoStack;
    ShadowStateBuffer& mShadowBuffer;
    JobQueue mJobQueue;
    JobQueue& getJobQueue() { return mJobQueue; }
    bool mIsHeadless;
    bool mEnableFileIpcExplicit{false};

    uint64_t mLastSerializedVersion{0};
    std::string mCachedShadowState;
    std::string mSessionToken;
    std::string mStartedAtIso;
    juce::File mIpcDir;
    std::shared_ptr<std::atomic<bool>> mAliveToken;

    void executeGetStateDelta(const juce::var& reqId, const juce::var& params);

    // GuestServiceClientListener overrides
    void onJobProgress(const std::string& jobId, float fraction, const std::string& stage) override {}
    void onJobFinished(const std::string& jobId, const std::string& audioFile, const std::string& trackId, double startBeat, double lengthBeats) override;
    void onJobFailed(const std::string& jobId, const std::string& reason) override;
    void onGuestStatusChanged(bool isAlive) override;

    // --- Stdout Hardening ---
    int mOriginalStdoutFd = -1;
    int mPrivateStdoutFd = -1;
    std::streambuf* mOldCoutBuffer = nullptr;
    mutable std::mutex mResponseMutex;
};

} // namespace MusiqueBox
