/** Undoable song transposition edits shared by the lane and agent tools. */
#pragma once
#include <state/Command.h>
#include <state/TranspositionAdmission.h>
#include <juce_core/juce_core.h>

namespace MusiqueBox {
/** A freeze contains the previous song offset; require a deliberate unfreeze. */
inline bool hasFrozenPitchMaterial(const ProjectState& project) {
    return std::any_of(project.tracks.begin(), project.tracks.end(), [](const auto& track) { return track.isFrozen; });
}
/** One explanation for both controls and agent inspection. */
inline std::string transpositionDescription() {
    return "Song offsets apply to pitched MIDI and the selected audio take, including accepted pitch edits. "
           "Drummer and fixed-pitch tracks stay unchanged. MIDI sustains rearticulate at changes; audio transitions over 5 ms. "
           "Pedal-held and release tails keep their onset pitch. "
           "Offsets are 12-EDO semitones; declared tuning identities stay intact. Third-party instruments receive MIDI notes, "
           "but arbitrary tuning/cents support depends on the plugin. Project key labels do not transpose audio.";
}

class SetTranspositionEventCommand : public DescriptiveCommand {
public:
    /** Set an absolute offset at a beat, or remove that event. */
    SetTranspositionEventCommand(double beat, int semitones, bool remove = false)
        : mBeat(beat), mSemitones(semitones), mRemove(remove) {}
    bool execute(ProjectState& project) override {
        if (hasFrozenPitchMaterial(project)) { mErrorMsg = "Unfreeze tracks before changing song transposition."; return false; }
        if (!std::isfinite(mBeat) || mBeat < 0 || mSemitones < -24 || mSemitones > 24) {
            mErrorMsg = "Transposition needs a finite nonnegative beat and -24 to +24 semitones.";
            return false;
        }
        auto next = project.transpositionMap;
        auto found = std::find_if(next.events.begin(), next.events.end(),
            [this](const auto& event) { return event.startBeat == mBeat; });
        if (mRemove) {
            if (found == next.events.end()) { mErrorMsg = "No transposition event at that beat."; return false; }
            next.events.erase(found);
        } else if (found != next.events.end()) found->semitones = mSemitones;
        else next.events.push_back({"transpose_" + juce::Uuid().toString().toStdString(), mBeat, mSemitones});
        next.sortEvents();
        mErrorMsg = next.validate();
        if (mErrorMsg.empty()) mErrorMsg = transpositionExpansionError(project, next);
        if (!mErrorMsg.empty()) return false;
        mOld = project.transpositionMap;
        project.transpositionMap = std::move(next);
        return true;
    }
    bool undo(ProjectState& project) override { project.transpositionMap = mOld; return true; }
    std::string getName() const override { return mRemove ? "Delete Transposition Event" : "Set Transposition Event"; }
private:
    double mBeat;
    int mSemitones;
    bool mRemove;
    TranspositionMap mOld;
};

class SetTrackTransposeFollowCommand : public DescriptiveCommand {
public:
    SetTrackTransposeFollowCommand(std::string trackId, bool follow) : mId(std::move(trackId)), mFollow(follow) {}
    bool execute(ProjectState& project) override {
        for (auto& track : project.tracks) if (track.id == mId) {
            mOld = track.followProjectTranspose;
            track.followProjectTranspose = mFollow;
            mErrorMsg = transpositionExpansionError(project, project.transpositionMap);
            if (!mErrorMsg.empty()) { track.followProjectTranspose = mOld; return false; }
            return true;
        }
        mErrorMsg = "Track not found for transposition opt-out.";
        return false;
    }
    bool undo(ProjectState& project) override {
        for (auto& track : project.tracks) if (track.id == mId) {
            track.followProjectTranspose = mOld;
            return true;
        }
        return false;
    }
    std::string getName() const override { return "Follow Song Transposition"; }
private:
    std::string mId;
    bool mFollow, mOld{true};
};
} // namespace MusiqueBox
