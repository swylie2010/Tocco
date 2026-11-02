#include "SongSwitch.h"

#include <agent/CollaborationProposals.h>
#include <agent/MusicalOptions.h>
#include <agent/GuestServiceClient.h>
#include <engine/AudioEngine.h>
#include <engine/JobQueue.h>
#include <remote/RemoteService.h>

#include <atomic>

namespace MusiqueBox {

namespace {
// Atomic only so a worker may READ it safely; it is changed on one thread.
std::atomic<uint64_t> s_songSession{1};
} // namespace

uint64_t currentSongSession() {
    return s_songSession.load();
}

void retireSongBeingLeft(const std::string& leavingProjectId, AudioEngine& engine, const std::string& reason) {
    // The old song's clock must not select a frame in the newly opened movie.
    // An explicitly restored session position is applied later by the GUI.
    engine.setRecording(false);
    engine.setPlaying(false);
    engine.setPlayheadBeats(0.0);
    const uint64_t leaving = s_songSession.load();
    // An unsaved song has no id; its jobs carry none, and the session check alone
    // keeps their results out of the next song.
    if (!leavingProjectId.empty()) {
        JobQueue::getSharedJobQueue().invalidateProjectJobs(leavingProjectId, leaving, reason);
        if (auto* client = GuestServiceClient::getActiveInstance()) {
            for (const auto& job : client->getJobs())
                if (job.projectId == leavingProjectId && job.sessionGeneration == leaving
                    && (job.status == "queued" || job.status == "running"))
                    client->cancelJob(job.jobId);
        }
    }
    CollaborationWorkspace::instance().clearForProject(leavingProjectId, JobQueue::getSharedJobQueue());
    MusicalOptionStore::instance().clearForProject(leavingProjectId);   // F54: options belong to their song
    s_songSession.store(leaving + 1);
    engine.previews().stopAll();   // R30 s2: an audition belongs to the song it was started in
    RemoteService::instance().cancelActiveGestures(engine);   // F79: held notes/gestures do not cross song switches
}

} // namespace MusiqueBox
