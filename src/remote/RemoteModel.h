/*
==============================================================================
    RemoteModel.h -- F79 (Away from the Desk): paired companion state,
    bounded control envelopes, scratch idea captures, and archive handoff items.

    HOW IT FITS:
      RemoteModel.h     plain data structures for pairing, sessions, scratch
                        captures, destination previews, and archive handoffs
      RemoteService.h   the single service door shared by the desktop Remote
                        window, the MCP agent surface, and the companion endpoint
      RemotePanel.h     the desktop window (View > Remote & Companion...)

    WHY NOT IN ProjectState:
      Pairing tokens, active network sockets, and quarantine staging inboxes are
      machine-local state, not musical song document fields. Keeping them in
      AppData (via RemoteService) preserves ProjectState's 71-field serializer
      contract while binding every remote action to the open song's projectId,
      sessionId (SongSwitch), and UndoStack revision.

    THREADING:
      Value types only; owned and synchronized by RemoteService off the audio
      thread. Never touched from AudioEngine::processBlock.
==============================================================================
*/
#pragma once

#include <juce_core/juce_core.h>
#include <state/StateModels.h>
#include <state/PatchControlGesture.h>

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace MusiqueBox {

/** Hard byte and duration bounds for F79 remote control and handoff payloads. */
namespace RemoteLimits {
    constexpr size_t kMaxControlJsonBytes = 64 * 1024;
    constexpr size_t kMaxScratchMetadataBytes = 64 * 1024;
    constexpr size_t kMaxUserNoteBytes = 16 * 1024;
    constexpr int64_t kMaxScratchWavBytes = 24 * 1024 * 1024;
    constexpr double kMaxScratchDurationSeconds = 120.0;
    constexpr int64_t kDefaultInvitationTtlMs = 5 * 60 * 1000;
    constexpr int64_t kDefaultHeartbeatTimeoutMs = 5000;
    constexpr size_t kMaxCachedSequenceReplies = 64;
    constexpr size_t kMaxStagingItems = 128;
}

/** Lifecycle status of a companion pairing session. */
enum class RemoteSessionStatus {
    PendingConfirmation,
    Active,
    Revoked,
    Rejected,
    Expired
};

/** Plain string label for a session status. */
inline const char* remoteSessionStatusToString(RemoteSessionStatus status) {
    switch (status) {
        case RemoteSessionStatus::PendingConfirmation: return "pending_confirmation";
        case RemoteSessionStatus::Active:              return "active";
        case RemoteSessionStatus::Revoked:             return "revoked";
        case RemoteSessionStatus::Rejected:            return "rejected";
        case RemoteSessionStatus::Expired:             return "expired";
    }
    return "expired";
}

/**
 * A short-lived, single-use pairing invitation created at the desktop.
 * Consumed at most once when a companion requests pairing; requires explicit
 * desktop confirmation before issuing an active session.
 */
struct RemoteInvitation {
    std::string invitationId;
    std::string pairingCode;        // 6-digit human code, e.g. "482-915"
    std::string invitationSecret;   // 128-bit single-use token
    std::string deviceHint;
    int64_t createdAtMs{0};
    int64_t expiresAtMs{0};
    bool consumed{false};
    std::string consumedBySessionId;
};

/**
 * In-flight remote mix strip gesture (volume or pan drag).
 * Live values preview on the engine while held; releasing commits one command,
 * and a disconnect or project switch cancels and restores the song's value.
 */
struct RemoteMixGesture {
    std::string trackId;
    std::string parameterId;        // "volume" or "pan"
    float initialValue{0.0f};
    float currentValue{0.0f};
    uint64_t startedRevision{0};
    std::string startedProjectId;
    uint64_t startedSongSession{0};
    bool active{false};
};

/**
 * One paired or pending companion client session.
 * Tracks monotonic sequence numbers, idempotent replay cache, held MIDI notes,
 * and active mix/patch gestures so disconnect or revocation cleans up safely.
 */
struct RemoteSession {
    std::string sessionId;
    std::string sessionToken;
    /** Known only to the device that asked to pair; it collects the token with it
     *  once the desktop confirms (POST /api/v1/pair/poll). */
    std::string pollSecret;
    bool tokenDelivered{false};
    std::string invitationId;
    std::string clientLabel;
    std::string platform;           // e.g. "ios_web", "android_web", "tablet_web"
    RemoteSessionStatus status{RemoteSessionStatus::PendingConfirmation};
    int64_t createdAtMs{0};
    int64_t lastSeenMs{0};
    uint64_t lastSequence{0};
    std::string boundProjectId;
    uint64_t boundSongSession{0};
    bool connected{false};

    /** Held MIDI notes as (channel 1..16, pitch 0..127) plus target trackId. */
    struct HeldNote {
        std::string trackId;
        int trackMeterIndex{-1};
        int channel{1};
        int pitch{60};
        bool operator<(const HeldNote& other) const {
            if (trackId != other.trackId) return trackId < other.trackId;
            if (channel != other.channel) return channel < other.channel;
            return pitch < other.pitch;
        }
    };
    std::set<HeldNote> heldNotes;

    std::optional<RemoteMixGesture> activeMixGesture;
    std::shared_ptr<PatchControlGesture> activePatchGesture;
    std::string activePatchGestureTrackId;
    uint64_t activePatchGestureRevision{0};

    /** Bounded replay caches for duplicate packet idempotency. */
    std::map<uint64_t, juce::var> sequenceReplies;
    std::map<uint64_t, std::string> sequenceActions;
    std::map<std::string, juce::var> requestIdReplies;
};

/**
 * A staged scratch audio capture sent from a companion device to the desktop
 * quarantine inbox. Never mutates the open song until explicitly imported.
 */
struct ScratchCaptureItem {
    std::string captureId;
    std::string title;
    std::string deviceLabel;
    std::string platform;
    std::string createdAtIso;
    int sampleRate{44100};
    int channels{1};
    int64_t numFrames{0};
    double durationSeconds{0.0};
    std::string sha256;
    std::string wavFilePath;
    std::string userNotes;
    std::string musicalIntention;   // optional situated musical question/note (F75/F72)
    std::string duplicateOfCaptureId;
    std::string importedTrackId;
    std::string importedRegionId;
    double importedAtBeat{-1.0};
};

/**
 * Preview of where a staged scratch capture will land in the current song
 * before the musician clicks Import Scratch Idea.
 */
struct ScratchDestinationPreview {
    std::string captureId;
    bool valid{false};
    std::string refusalReason;
    std::string destinationTrackId;
    std::string destinationTrackName;
    bool createsNewTrack{false};
    double destinationStartBeat{0.0};
    double destinationEndBeat{0.0};
    double durationSeconds{0.0};
    int destinationBar{1};
    double destinationBeatInBar{0.0};
    bool willAppendSongNotes{false};
    size_t resultingSongNotesBytes{0};
    std::string summarySentence;
};

/**
 * A portable project archive handoff staged for desktop inspection and
 * explicit reconciliation (never silently overwriting an existing or open song).
 */
struct ArchiveHandoffItem {
    std::string handoffId;
    std::string archiveFolderPath;
    std::string projectFilePath;
    std::string projectId;
    std::string projectTitle;
    std::string sourceRevision;
    uint64_t sourceVersionNumber{0};
    std::string archiveSha256;
    std::string exportedAtIso;
    std::string deviceLabel;
    int assetCountCopied{0};
    int versionCountCopied{0};
    std::vector<std::string> selfContainmentProblems;
    std::string conflictKind{"none"};   // "none", "duplicate_transfer", "older_or_divergent_transfer", "open_project_collision", "destination_exists"
    std::string conflictSentence;
    std::string reconciledProjectFilePath;
    std::string preservedExistingPath;
};

} // namespace MusiqueBox
