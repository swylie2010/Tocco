/**
 * OpenedSongTidy.h -- the one call both "open a song" routes make after the song is open.
 *
 * The person (File > Open, Recent) and the agent (open_project) reach the same tidy through
 * this, so what is kept and what is moved cannot differ between them. It gathers the two things
 * GeneratedAudioCleanup cannot know by itself -- the Recent list, and the output files of jobs
 * still running -- and hands them over. See state/GeneratedAudioCleanup.h for the rules.
 */
#pragma once
#include <state/GeneratedAudioCleanup.h>
#include <agent/GuestServiceClient.h>
#include <engine/AudioEngine.h>
#include <engine/JobQueue.h>

namespace MusiqueBox {

/** Full paths on the Recent list (recent_projects.txt holds one per line). */
inline std::vector<std::string> recentSongFiles() {
    juce::StringArray lines;
    AudioEngine::getAppDataDirectory().getChildFile("recent_projects.txt").readLines(lines);
    std::vector<std::string> paths;
    for (const auto& line : lines)
        if (line.trim().isNotEmpty()) paths.push_back(line.trim().toStdString());
    return paths;
}

/** Every output a job has named, finished or not: a finished one may not have landed yet. */
inline std::vector<std::string> jobOutputFiles(const JobQueue& queue) {
    std::vector<std::string> outputs;
    for (const auto& job : queue.listJobs())
        if (!job.resultRef.empty()) outputs.push_back(job.resultRef);
    if (auto* guest = GuestServiceClient::getActiveInstance())
        for (const auto& job : guest->getJobs())
            if (!job.audioFile.empty()) outputs.push_back(job.audioFile);
    return outputs;
}

/**
 * Tidies the just-opened song's generated audio. Returns the sentence to show ("" = nothing).
 * Side effects: may move files to the Recycle Bin; logs what it did (STORAGE_GC).
 */
inline std::string tidyGeneratedAudioOfOpenedSong(const ProjectState& song, const UndoStack& history, const JobQueue& queue) {
    GeneratedAudioCleanupRequest request{song, history, recentSongFiles(), jobOutputFiles(queue)};
    return tidyGeneratedAudio(request).message();
}

} // namespace MusiqueBox
