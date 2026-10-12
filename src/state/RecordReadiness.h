/**
 * RecordReadiness -- the one answer to "may Record start, and what will it
 * capture?" (R30 stage 1, finding A30-01).
 *
 * HOW IT FITS: ToggleRecordingCommand asks recordRefusalReason() before it
 * creates a folder, a file or a writer. The GUI's Record button, the R key and
 * the agent's `toggle_record` all reach that command, so all three refuse the
 * same way with the same sentence. The GUI also asks it BEFORE offering the
 * Save dialog, so nobody is asked to save a song only to be told nothing was
 * armed. describeRecordTargets() names what is armed, for the recording
 * indicator and the "recording started" message.
 *
 * WHY IT EXISTS: until R30, pressing Record with nothing armed quietly armed the
 * selected audio track and started capturing the microphone. Recording must
 * only ever start on inputs somebody deliberately armed.
 *
 * Pure functions over ProjectState: no engine, no files, no side effects, so a
 * test can call them directly.
 */
#pragma once
#include <state/StateModels.h>
#include <string>
#include <vector>

namespace MusiqueBox {

/** One armed track and the input it will listen to. */
struct RecordTarget {
    std::string trackId;
    std::string trackName;
    std::string inputLabel;   // "input 2", "default input" or "MIDI"
};

/** Which input an armed track records from, in words a musician reads.
    Inputs: an armed track. Output: short label. Side effects: none. */
inline std::string recordInputLabel(const Track& track) {
    if (track.type != TrackType::Audio) return "MIDI";
    // -1 means "whatever the sound card's first input is"; saying "input 0"
    // would name a socket that no audio interface prints on its front panel.
    if (track.inputChannel < 0) return "default input";
    return "input " + std::to_string(track.inputChannel + 1);
}

/** Every track that is armed AND is a kind that can record.
    Inputs: the song. Output: targets in track order. Side effects: none.
    A Bus track can carry the armed flag in an old file but has no input, so it
    is not a target: counting it would let Record start with nothing to capture. */
inline std::vector<RecordTarget> armedRecordTargets(const ProjectState& project) {
    std::vector<RecordTarget> targets;
    for (const auto& track : project.tracks) {
        if (!track.isArmed || track.type == TrackType::Bus) continue;
        targets.push_back({ track.id, track.name, recordInputLabel(track) });
    }
    return targets;
}

/** "Vocals (input 1), Keys (MIDI)" -- or "" when nothing is armed.
    Inputs: targets. Output: one line. Side effects: none. */
inline std::string describeRecordTargets(const std::vector<RecordTarget>& targets) {
    std::string text;
    for (const auto& t : targets) {
        if (!text.empty()) text += ", ";
        text += (t.trackName.empty() ? t.trackId : t.trackName) + " (" + t.inputLabel + ")";
    }
    return text;
}

/** The sentence shown when Record may not start, or "" when it may.
    Inputs: the song. Output: a refusal a person can act on. Side effects: none.
    It says HOW to proceed, because "refused" alone sends someone hunting. */
inline std::string recordRefusalReason(const ProjectState& project) {
    if (armedRecordTargets(project).empty()) {
        // The arm control is the dot chip beside M and S on each track header.
        // Opens with the punch refusal's exact words (F34c): one sentence for
        // "nothing armed", whether or not punch is on.
        return "Refusal: No track is armed for recording. Click the dot (record arm) "
               "on the track you want to record into, then press Record.";
    }
    // F59: refused BEFORE a note is played. A take recorded onto a track that cannot
    // accept it would only be refused when it is added -- after the performance.
    for (const auto& track : project.tracks) {
        if (!track.isArmed) continue;
        const std::string name = track.name.empty() ? track.id : track.name;
        if (track.editLocked)
            return "Refusal: Track '" + name + "' is locked, so a take could not be added to it. Unlock it "
                   "(right-click the track name, Lock Edits) or arm another track, then press Record.";
        // Punch keeps its own long-standing sentence for this (punchRefusalReason).
        if (track.isFrozen && !project.punchEnabled)
            return "Refusal: Track '" + name + "' is frozen, so a take could not be added to it. Unfreeze it "
                   "or arm another track, then press Record.";
    }
    return {};
}

} // namespace MusiqueBox
