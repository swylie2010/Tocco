#include "VersionCommands.h"

namespace MusiqueBox {
namespace {

std::mutex& restoreCommitMutex() { static std::mutex m; return m; }
std::map<std::string, RestoreCommitRecord>& restoreCommits()
{
    static std::map<std::string, RestoreCommitRecord> commits;
    return commits;
}

} // namespace

bool findRestoreCommit(const std::string& jobId, RestoreCommitRecord& out)
{
    std::lock_guard<std::mutex> lock(restoreCommitMutex());
    const auto it = restoreCommits().find(jobId);
    if (it == restoreCommits().end()) return false;
    out = it->second;
    return true;
}

RestoreCommitRecord commitPreparedRestore(UndoStack& stack, ProjectState& project, AudioEngine& engine,
                                          const Job& job, std::shared_ptr<const RestoreJobOutcome> outcome)
{
    RestoreCommitRecord record;
    if (job.status != JobStatus::Done || !outcome) {
        record.sentence = job.error.empty() ? "The restore did not finish (" + jobStatusToString(job.status) + "); the song was not changed."
                                            : job.error;
    } else if (stack.executeCommand(std::make_unique<RestoreVersionCommand>(outcome), project)) {
        engine.syncProjectGlobalState(project);
        syncEngineTracks(project, engine);
        syncEngineMidiNotes(project, engine);
        record.applied = true;
        record.sentence = stack.getLastResultMessage();
    } else {
        record.sentence = stack.getLastErrorMsg();
    }

    std::lock_guard<std::mutex> lock(restoreCommitMutex());
    auto& log = restoreCommits();
    if (log.size() > 50) log.erase(log.begin());  // bounded: an agent asks about recent jobs
    log[job.jobId] = record;
    return record;
}

} // namespace MusiqueBox
