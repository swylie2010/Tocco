/*
==============================================================================
    RemoteService.h -- F79 (Away from the Desk): paired companion control,
    performance gesture safety, scratch idea capture, and archive handoff.

    HOW IT FITS:
      1. Stage 1 (Paired Remote Controls):
         Starts disabled by default. Generates short-lived, single-use pairing
         invitations that require explicit confirmation at the desktop before a
         companion session becomes active. Supports session listing and instant
         revocation. Enforces a strict capability allowlist (transport, mix,
         armed recording via RecordReadiness, F67 patch controls, live MIDI
         keyboard, scratch capture staging, and archive handoff) and refuses
         shell, arbitrary file, plugin, or AI-provider requests by name.
      2. Stage 2 (Stable Control and Playable Performance):
         Validates project_id, session_id (SongSwitch), expected_revision
         (UndoStack version), and per-client monotonic sequence numbers.
         Replays duplicate packets idempotently, rejects out-of-order or stale
         revisions with structured conflict metadata, and immediately releases
         held MIDI notes and cancels incomplete mix/patch gestures on client
         disconnect, heartbeat timeout, project switch, or pairing revocation
         without stopping unrelated desktop playback.
      3. Stage 3 (Portable Scratch Capture and Archive Handoff):
         Stages companion scratch WAV captures with preserved audio and user
         notes into a quarantine inbox after MediaAdmission checks. Previews
         destination track and bar/beat, auditions through PreviewOwner without
         committing, and imports in one Undo step (ImportScratchCaptureCommand).
         Reconciles portable ProjectArchive handoffs, refusing silent overwrite
         of duplicate, older, or colliding transfers and offering explicit
         keep_both (versioned sibling import).

    THREADING:
      All song mutations and command dispatches run on the message/owner thread.
      The optional HTTP/LAN socket thread marshals requests through the service
      lock or message thread with bounded timeouts and never touches the audio
      thread directly.
==============================================================================
*/
#pragma once

#include <remote/RemoteModel.h>
#include <state/Command.h>
#include <engine/AudioEngine.h>
#include <state/UndoStack.h>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace MusiqueBox {

/**
 * Strict whole-string finite double parser (preempts F77/F78 partial-parse bugs).
 * Inputs: text string, inclusive bounds [minVal, maxVal], field label.
 * Outputs: true and parsed value in outValue when the entire trimmed string is a
 *          valid finite number in range; false and actionable error otherwise.
 */
bool parseStrictDouble(const std::string& text, double minVal, double maxVal,
                       const std::string& fieldLabel, double& outValue, std::string& outError);

/**
 * Strict whole-string integer parser.
 * Inputs: text string, inclusive bounds [minVal, maxVal], field label.
 * Outputs: true and parsed integer in outValue when valid; false and error otherwise.
 */
bool parseStrictInt(const std::string& text, int minVal, int maxVal,
                    const std::string& fieldLabel, int& outValue, std::string& outError);

/**
 * One-step undoable command that imports a staged scratch audio capture into
 * the current song (creating or using an Audio track, placing the region at the
 * previewed start beat, and optionally appending user notes to songNotes).
 */
class ImportScratchCaptureCommand : public DescriptiveCommand {
public:
    ImportScratchCaptureCommand(ScratchCaptureItem capture,
                                std::string targetTrackId,
                                double startBeat,
                                bool appendToSongNotes,
                                AudioEngine* engine = nullptr);

    bool execute(ProjectState& project) override;
    bool undo(ProjectState& project) override;
    std::string getName() const override { return "Import Scratch Capture"; }
    std::string getCreatedId() const override { return mCreatedRegionId; }
    std::string getResultMessage() const override { return mResultMsg; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return true; }

    const std::string& createdTrackId() const { return mResolvedTrackId; }
    const std::string& createdRegionId() const { return mCreatedRegionId; }

private:
    ScratchCaptureItem mCapture;
    std::string mTargetTrackId;
    double mStartBeat{0.0};
    bool mAppendToSongNotes{true};
    AudioEngine* mEngine{nullptr};

    bool mCreatedNewTrack{false};
    std::string mResolvedTrackId;
    std::string mCreatedRegionId;
    std::string mCopiedProjectMediaPath;
    std::string mPreviousSongNotes;
    std::vector<Track> mPreviousTracks;
    std::string mResultMsg;
};

/**
 * Command that reconciles a staged portable project archive handoff into a
 * destination directory, refusing silent overwrite when a duplicate, older,
 * open-song, or existing-folder conflict is present unless policy is keep_both.
 */
class ReconcileArchiveHandoffCommand : public DescriptiveCommand {
public:
    ReconcileArchiveHandoffCommand(ArchiveHandoffItem handoff,
                                   juce::File destinationParentFolder,
                                   std::string policy,
                                   std::string openProjectId,
                                   uint64_t openRevision,
                                   ArchiveHandoffItem* outReconciled = nullptr);

    bool execute(ProjectState& project) override;
    bool undo(ProjectState& project) override;
    std::string getName() const override { return "Reconcile Archive Handoff"; }
    std::string getCreatedId() const override { return mReconciledProjectFile; }
    std::string getResultMessage() const override { return mResultMsg; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }

    const ArchiveHandoffItem& reconciledItem() const { return mHandoff; }

private:
    ArchiveHandoffItem mHandoff;
    juce::File mDestinationParentFolder;
    std::string mPolicy;
    std::string mOpenProjectId;
    uint64_t mOpenRevision{0};
    ArchiveHandoffItem* mOutReconciled{nullptr};
    std::string mReconciledFolder;
    std::string mReconciledProjectFile;
    std::string mResultMsg;
};

/**
 * Central service managing paired remote control sessions, bounded command
 * execution, disconnect/note-off cleanup, scratch capture staging, and
 * portable project archive handoff.
 */
class RemoteService {
public:
    /** Process-wide shared instance used by RemotePanel and MCP tools. */
    static RemoteService& instance();

    /** Construct an isolated service rooted at `storageDir` (used by unit tests). */
    explicit RemoteService(juce::File storageDir = defaultStorageDirectory());
    ~RemoteService();

    static juce::File defaultStorageDirectory();
    const juce::File& storageDirectory() const { return mStorageDir; }

    // --- Clock & Test Seams ---
    int64_t nowMs() const;
    void setNowMsForTesting(std::optional<int64_t> fixedNowMs);
    void advanceClockForTesting(int64_t deltaMs);

    // --- Stage 1: Enablement, Pairing & Revocation ---
    /** Remote control starts disabled by default. Disabling revokes/cleans up active live gestures/notes. */
    void setEnabled(bool enabled, ProjectState* project = nullptr, AudioEngine* engine = nullptr);
    bool isEnabled() const;

    /** Generate a short-lived, single-use invitation. Requires remote control to be enabled. */
    juce::var createInvitation(const std::string& deviceHint = "",
                               int64_t ttlMs = RemoteLimits::kDefaultInvitationTtlMs);

    /** Companion submits a pairing request using the single-use invitation. Enters PendingConfirmation. */
    juce::var requestPairing(const std::string& invitationId,
                             const std::string& pairingCode,
                             const std::string& invitationSecret,
                             const std::string& clientLabel,
                             const std::string& platform);

    /** Desktop user explicitly confirms or rejects a pending pairing session. */
    juce::var confirmPairing(const std::string& sessionId, bool accept);

    /** The requesting device asks whether the desktop has confirmed. Once it has,
     *  the session token is handed over exactly once, and only to the holder of the
     *  poll secret that requestPairing returned to that device. */
    juce::var pollPairing(const std::string& sessionId, const std::string& pollSecret);

    /** Desktop revokes one session (by sessionId or sessionToken), releasing any held notes/gestures. */
    juce::var revokeSession(const std::string& sessionIdOrToken,
                            ProjectState* project = nullptr,
                            AudioEngine* engine = nullptr);

    /** Desktop revokes all sessions immediately. */
    juce::var revokeAllSessions(ProjectState* project = nullptr,
                                AudioEngine* engine = nullptr);

    /** Client disconnect notification; immediately releases held notes and cancels incomplete gestures. */
    juce::var disconnectSession(const std::string& sessionIdOrToken,
                                const std::string& reason,
                                ProjectState* project = nullptr,
                                AudioEngine* engine = nullptr);

    /** Sweep sessions whose heartbeat exceeded `timeoutMs`, releasing held notes and gestures. */
    int sweepExpiredSessions(ProjectState& project,
                             AudioEngine& engine,
                             int64_t timeoutMs = RemoteLimits::kDefaultHeartbeatTimeoutMs);

    /** Detect song switch (projectId or SongSwitch session) and clean up held notes/gestures. */
    void reconcileSongContext(ProjectState& project, AudioEngine& engine);

    /** Immediately release all held remote notes and incomplete gestures across all sessions (e.g. on song switch). */
    void cancelActiveGestures(AudioEngine& engine, ProjectState* project = nullptr);

    // --- Stage 1 & 2: Bounded Remote Command Dispatch ---
    /**
     * Validate and execute a bounded remote request JSON object.
     * Enforces enablement, forbidden-capability refusal, pairing/token status,
     * sequence ordering & duplicate idempotency, and revision/song-session match.
     */
    juce::var handleRemoteRequest(const juce::var& request,
                                  ProjectState& project,
                                  AudioEngine& engine,
                                  UndoStack& undoStack);

    /** Parse a bounded JSON string (<= 64 KB) and route to handleRemoteRequest. */
    juce::var handleRemoteJsonString(const std::string& jsonText,
                                     ProjectState& project,
                                     AudioEngine& engine,
                                     UndoStack& undoStack);

    /** Build a read-only status snapshot of pairing, sessions, inbox, and bounded song state. */
    juce::var getStatusSnapshot(const ProjectState& project,
                                const AudioEngine& engine,
                                const UndoStack& undoStack) const;

    // --- Stage 3: Scratch Idea Capture & Handoff ---
    /** Stage a WAV file from disk into the quarantine inbox with metadata and SHA-256 verification. */
    juce::var stageScratchCapture(const juce::File& sourceWavFile,
                                  const std::string& title,
                                  const std::string& userNotes,
                                  const std::string& deviceLabel,
                                  const std::string& platform = "companion_web",
                                  const std::string& musicalIntention = "",
                                  bool allowDuplicateKeepBoth = false);

    /** Stage in-memory WAV bytes (e.g. uploaded from companion client) into the quarantine inbox. */
    juce::var stageScratchCaptureBytes(const void* wavBytes,
                                       size_t wavSize,
                                       const std::string& title,
                                       const std::string& userNotes,
                                       const std::string& deviceLabel,
                                       const std::string& platform = "companion_web",
                                       const std::string& musicalIntention = "",
                                       const std::string& expectedSha256 = "",
                                       bool allowDuplicateKeepBoth = false);

    /** List all staged scratch captures in the quarantine inbox. */
    std::vector<ScratchCaptureItem> listScratchCaptures() const;

    /** Lookup a single staged scratch capture by ID. */
    bool getScratchCapture(const std::string& captureId, ScratchCaptureItem& outItem) const;

    /** Preview destination track, bar/beat placement, and song-note impact before importing. */
    ScratchDestinationPreview previewScratchDestination(const ProjectState& project,
                                                        const std::string& captureId,
                                                        const std::string& targetTrackId,
                                                        double startBeat,
                                                        bool appendToSongNotes) const;

    /** Audition a staged scratch capture through PreviewOwner without mutating the song. */
    bool auditionScratchCapture(const std::string& captureId,
                                PreviewOwner& previewOwner,
                                std::string& outError) const;

    /** Execute ImportScratchCaptureCommand through the Undo stack (or GUI executor) and update inbox status. */
    bool importScratchCapture(const std::string& captureId,
                              const std::string& targetTrackId,
                              double startBeat,
                              bool appendToSongNotes,
                              ProjectState& project,
                              AudioEngine& engine,
                              UndoStack& undoStack,
                              std::string& outError,
                              std::string* outCreatedId = nullptr,
                              std::function<bool(std::unique_ptr<Command>, std::string*)> customExecutor = {});

    // --- Stage 3: Portable Project Archive Handoff & Reconciliation ---
    /** Package the current project as a self-contained handoff archive via ProjectArchive. */
    bool exportProjectArchiveForHandoff(const ProjectState& project,
                                        const juce::File& destinationRoot,
                                        const std::string& archiveName,
                                        const std::string& deviceLabel,
                                        uint64_t currentVersion,
                                        ArchiveHandoffItem& outItem,
                                        std::string& outError);

    /** Stage/inspect an incoming project archive folder and classify any duplicate/older/open-song conflicts. */
    bool stageIncomingArchiveHandoff(const juce::File& archiveFolder,
                                     const std::string& deviceLabel,
                                     uint64_t sourceVersion,
                                     const ProjectState& openProject,
                                     uint64_t openVersion,
                                     const juce::File& targetParentFolder,
                                     ArchiveHandoffItem& outItem,
                                     std::string& outError);

    /** List staged archive handoff items. */
    std::vector<ArchiveHandoffItem> listArchiveHandoffs() const;

    /** Reconcile a staged archive handoff using policy ("keep_both" / "versioned_import" vs "overwrite"). */
    bool reconcileArchiveHandoff(const std::string& handoffId,
                                 const juce::File& destinationParentFolder,
                                 const std::string& policy,
                                 ProjectState& openProject,
                                 uint64_t openVersion,
                                 UndoStack& undoStack,
                                 ArchiveHandoffItem& outItem,
                                 std::string& outError,
                                 std::function<bool(std::unique_ptr<Command>, std::string*)> customExecutor = {});

    // --- Embedded Companion HTTP/LAN Endpoint ---
    /** Bind live context pointers so the embedded HTTP server can dispatch bounded requests. */
    void bindContext(ProjectState* project, AudioEngine* engine, UndoStack* undoStack);

    /** Start the local/LAN HTTP companion server on `port` (0 = ephemeral port). Requires enabled = true. */
    bool startEndpoint(int port = 0, const std::string& bindAddress = "127.0.0.1", std::string* outError = nullptr);

    /** Stop the local/LAN HTTP companion server within a bounded deadline. */
    void stopEndpoint();

    bool isEndpointRunning() const;
    int endpointPort() const;
    std::string endpointBindAddress() const;
    std::vector<std::string> endpointUrls() const;

private:
    class HttpServerThread;
    friend class HttpServerThread;

    void releaseSessionPerformanceStateLocked(RemoteSession& session,
                                              ProjectState* project,
                                              AudioEngine* engine,
                                              const std::string& reason);

    juce::var dispatchAuthenticatedActionLocked(RemoteSession& session,
                                                const std::string& action,
                                                const juce::var& request,
                                                ProjectState& project,
                                                AudioEngine& engine,
                                                UndoStack& undoStack);

    juce::var buildBoundedSongStateVarLocked(const ProjectState& project,
                                             const AudioEngine& engine,
                                             const UndoStack& undoStack) const;

    void saveInboxStateLocked() const;
    void loadInboxStateLocked();

    mutable std::mutex mMutex;
    juce::File mStorageDir;
    bool mEnabled{false};
    std::optional<int64_t> mFixedNowMs;
    std::string mLastSeenProjectId;
    uint64_t mLastSeenSongSession{0};

    std::map<std::string, RemoteInvitation> mInvitations;
    std::map<std::string, RemoteSession> mSessionsById;
    std::map<std::string, std::string> mSessionIdByToken;
    std::vector<ScratchCaptureItem> mScratchInbox;
    std::vector<ArchiveHandoffItem> mArchiveInbox;

    ProjectState* mBoundProject{nullptr};
    AudioEngine* mBoundEngine{nullptr};
    UndoStack* mBoundUndoStack{nullptr};

    std::unique_ptr<HttpServerThread> mHttpServer;
    int mEndpointPort{0};
    std::string mEndpointBindAddress{"127.0.0.1"};
};

} // namespace MusiqueBox
