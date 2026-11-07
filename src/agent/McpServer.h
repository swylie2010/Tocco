/**
 * McpServer manages the Model Context Protocol (MCP) JSON-RPC 2.0 stdio loop,
 * mapping incoming LLM tool calls to authoritative project mutations.
 */
#pragma once
#include <juce_core/juce_core.h>
#include <functional>
#include <state/StateModels.h>
#include <engine/AudioEngine.h>
#include <state/UndoStack.h>
#include <shadow/ShadowStateBuffer.h>

#include <agent/GuestServiceClient.h>

#include <engine/JobQueue.h>
#include <agent/McpInitializeResult.h>
#include <common/InstanceLock.h>

namespace MusiqueBox {

struct TimingEditorTarget; // state/TimingCommands.h
struct LoopAsset;          // state/LoopLibrary.h
class LoopLibrary;         // state/LoopLibrary.h

static constexpr const char* kServerName = mcp_handshake::kServerName;  // R32: one name, shared with tocco-mcp.exe

inline std::string formatJobFailure(const std::string& jobId, const std::string& reason, const std::string& detail) {
    if (detail.empty()) {
        return "Job " + jobId + " failed: " + reason;
    }
    return "Job " + jobId + " failed: " + reason + " (" + detail + ")";
}

class HeadlessAudioThread : public juce::Thread {
public:
    explicit HeadlessAudioThread(AudioEngine& engine)
        : juce::Thread("HeadlessAudioThread"), mEngine(engine) {}
    ~HeadlessAudioThread() override { stopThread(1000); }
    void run() override {
        juce::AudioBuffer<float> inBuf(2, 512);
        juce::AudioBuffer<float> outBuf(2, 512);
        juce::MidiBuffer midiBuf;
        while (!threadShouldExit()) {
            if (mEngine.isPlaying() || mEngine.isRecording()) {
                inBuf.clear();
                outBuf.clear();
                midiBuf.clear();
                mEngine.processBlock(inBuf, outBuf, midiBuf);
                juce::Thread::sleep(10);
            } else {
                juce::Thread::sleep(20);
            }
        }
    }
private:
    AudioEngine& mEngine;
};

class McpServer : public juce::Thread, public GuestServiceClientListener {
public:
    McpServer(ProjectState& project, AudioEngine& engine, UndoStack& undoStack, ShadowStateBuffer& shadowBuffer, bool isHeadless = false, bool enableFileIpcExplicit = false);
    ~McpServer() override;

    /**
     * Runs the blocking stdio loop. Reads JSON-RPC packets from stdin
     * and dispatches responses to stdout.
     */
    void run() override;

    /** Starts the request loop and, when this copy owns the IPC folder, the heartbeat. */
    void startServer();
    /** False when another live Tocco already owns this IPC folder (R33 #2): this copy then
        never writes the token or the heartbeat, so it cannot take the AI's calls away. */
    bool ownsIpcFolder() const { return mIpcLock != nullptr && mIpcLock->owns(); }

    /** F59 s1: runs on the message thread just before an undoable agent edit, so
        the GUI can put back a half-finished mouse drag first. A drag mutates the
        live song while the hand moves; an agent edit on top of it would be undone
        by the drag's own restore on release. Unset in headless mode. */
    std::function<void()> onBeforeAgentEdit;
    void stopServer();
    void processLine(const std::string& line, bool isFileIpc = false);

    /** Published tool prose is part of the contract: tests use this accessor to
        verify an operation is described honestly without scraping source text. */
    std::string getToolDescription(const std::string& toolName) const;
    static juce::var currentControlReportData();

    /**
     * Bounded message thread wait (Rule 23). Computes a wall-clock deadline
     * before looping and logs a structured timeout if expired.
     */
    bool waitForMessageThread(juce::WaitableEvent& done, int timeoutMs, const char* whatFor);

    void updateGuiSentinel();
    /** One heartbeat: the alive file, plus the token if it went missing. */
    void beatOnce();
    /** Whether this kind of server answers through the IPC folder at all. */
    static bool fileIpcWanted(bool headless, bool explicitlyEnabled);
    void sweepIpcLitter();

    /**
     * Which channel is this thread answering on?
     *
     * A request arrives either on stdin or in mcp_ipc/request.json, and the reply
     * has to go back the same way. That fact is held in a thread_local, which is
     * correct right up until a tool hops to the message thread to touch project
     * state -- the new thread's copy is false, so the reply is written to stdout
     * and the file-IPC client waits forever for a response.json that never comes.
     *
     * Seven tools did exactly that: get_midi_notes, get_engine_status,
     * get_undo_history, get_state_delta, analyze_audio_file, generate_audio_stub
     * and regenerate_vocal_take. Every one of them hung any agent driving the
     * running GUI, with no error, no log line, and a perfectly healthy app --
     * found 2026-09-01 by Sowily asking for a four-track song and the session
     * waiting 120 s for a note count.
     *
     * carryFileIpcContext() wraps work that will run on ANOTHER thread so it
     * inherits this thread's answer. Anything handed to callAsync() while
     * answering a request must go through it.
     */
    static bool isProcessingFileIpc();
    static std::function<void()> carryFileIpcContext(std::function<void()> work);

    /** Sets the calling thread's channel for the lifetime of the scope. */
    struct ScopedFileIpcContext {
        bool prev;
        explicit ScopedFileIpcContext(bool isFileIpc);
        ~ScopedFileIpcContext();
    };

private:
    void sendResponse(const juce::var& responseObj, const std::string& projectFilePath = "");
    void sendNotification(const juce::var& notificationObj);
    void sendErrorResponse(const juce::var& reqId, int errorCode, const std::string& message, const std::string& projectFilePath = "");

    // --- File channel (R32 bug 5: one folder per AI connection, plus the shared one) ---
    void serveIpcRequestFile(const juce::File& reqFile);
    void serveConnectionRequests();
    void sweepAbandonedConnectionFolders();

    // --- JSON-RPC Handlers ---
    void handleInitialize(const juce::var& reqId, const juce::var& params);
    void handleToolsList(const juce::var& reqId);
    void handleToolsCall(const juce::var& reqId, const juce::var& params);
    void handleResourcesList(const juce::var& reqId);
    void handleResourcesRead(const juce::var& reqId, const juce::var& params);
    std::string generateCommandReference() const;
    std::string generateCompositionGuide() const;

    // --- Tool Execution Backends ---
    void executeGetShadowState(const juce::var& reqId, const juce::var& params = {});
    void executeFocusedContext(const juce::var& reqId, const juce::var& args, bool expand);
    /** F54: list/request/detail/submit musical options through the shared service. */
    void executeMusicalOptionsTool(const juce::var& reqId, const juce::var& args, const std::string& action);
    void executeCollaborationTool(const juce::var& reqId, const juce::var& args,
                                  const std::string& action);
    void executeDispatchCommand(const juce::var& reqId, const std::string& cmdName, const juce::var& args);
    void executeGetEngineStatus(const juce::var& reqId);
    void executeGetResourceReport(const juce::var& reqId);
    void executeGetRecordSetup(const juce::var& reqId);   // F57 s1
    void executeGetTunerReading(const juce::var& reqId, const juce::var& params);   // F57 s1
    /** F57 s1: points the tuner tap at `channel` and waits (max 1 s) for one
        fresh window, copied into `window`. Turns the tap off after when
        `switchOffAfter`. Returns false if no audio arrived. Agent thread. */
    bool listenForTunerWindow(int channel, bool switchOffAfter, std::vector<float>& window);
    /** Wraps `result` (an object) in a JSON-RPC reply and sends it. */
    void sendResultObject(const juce::var& reqId, const juce::var& result);
    void executeGetGuiStatus(const juce::var& reqId);
    void executeGetMidiNotes(const juce::var& reqId, const juce::var& params);
    void executeGetUndoHistory(const juce::var& reqId);
    void executeAnalyzeAudioFile(const juce::var& reqId, const juce::var& params);
    void executeGenerateAudioStub(const juce::var& reqId, const juce::var& params);
    void executeRegenerateVocalTake(const juce::var& reqId, const juce::var& params);
    void executeGetJobStatus(const juce::var& reqId, const juce::var& params);
    void executeListJobs(const juce::var& reqId, const juce::var& args);
    void executeGetJob(const juce::var& reqId, const juce::var& params);
    void executeCancelJob(const juce::var& reqId, const juce::var& params);
    void executeAssetLicenceReport(const juce::var& reqId);
    void executeVerifyLoopPack(const juce::var& reqId);
    /** F47 s2 clause 5: the loop library, as compact rows with stable asset ids.
        Before this the agent could not see the library at all -- it could import a
        loop only by typing a path it had no way to discover.

        F52 s2: with no explicit `folder` argument this reads the SAME aggregate
        (starter shelf + every registered My folder) the browser shows, through
        LoopLibrary::scanAggregate -- one catalogue, not a second copy of "which
        folders exist" (Rule 21). An explicit `folder` argument still inspects
        exactly that one folder, unchanged from before. */
    void executeListLoops(const juce::var& reqId, const juce::var& args);
    void executeSetLoopFavorite(const juce::var& reqId, const juce::var& args);
    juce::var buildLoopRow(const LoopAsset& asset) const;
    juce::var buildListLoopsResult(const LoopLibrary& library, bool includeFixtures,
                                   int offset, int limit, const juce::String& view, const juce::String& query = {}) const;
    juce::var listLoopsForExplicitFolder(const juce::File& folder, bool includeFixtures,
                                         int offset, int limit, const juce::String& view, const juce::String& query = {}) const;
    juce::var listLoopsAggregate(bool includeFixtures, int offset, int limit, const juce::String& view, const juce::String& query = {}) const;
    void executeListTimingAnchors(const juce::var& reqId, const juce::var& args);
    void executeDetectTransients(const juce::var& reqId, const juce::var& args);
    void sendDetectTransientsQueued(const juce::var& reqId, const TimingEditorTarget& target,
                                    const std::string& jobId, double sensitivity);
    void executeControlHarnessTool(const juce::var& reqId, const juce::String& controlKey);
    void executeGetControlReport(const juce::var& reqId);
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
    /** F68: compare_freeze as a bounded job (see McpServer.cpp). */
    bool queueFreezeComparison(const juce::var& args, ProjectState& proj, AudioEngine& eng, std::string& outResult);
    /** F48 s3: quantize, listen, accept/discard, restore, anchor-in-place and groove tools. */
    void registerTimingQuantizeTools();
    void registerTimingProposalTools();

    std::string serializeProjectStateSafe(std::string* outProjectPath = nullptr);
    bool validateAndCleanArgs(const CommandInfo& cmd, const juce::var& inputArgs, juce::var& cleanedArgs, std::string& errorReason);

    // --- State References ---
    juce::File getAssetsDir() const;
    ProjectState& mProject;
    AudioEngine& mEngine;
    UndoStack& mUndoStack;
    ShadowStateBuffer& mShadowBuffer;
    JobQueue& getJobQueue() { return JobQueue::getSharedJobQueue(); }
    bool mIsHeadless;
    bool mEnableFileIpcExplicit{false};
    std::unique_ptr<HeadlessAudioThread> mHeadlessAudioThread;

    uint64_t mLastSerializedVersion{0};
    std::string mCachedShadowState;
    std::string mLastPluginScanSnapshot;
    std::string mSessionToken;
    std::string mStartedAtIso;
    juce::File mIpcDir;
    std::unique_ptr<InstanceLock> mIpcLock;
    std::unique_ptr<juce::Thread> mHeartbeatThread;  // R33 #1: a busy request loop can't stall it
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
