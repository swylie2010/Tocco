/**
 * PatchControlGesture.h
 * F67 stage 1 + 3: one drag of a patch control, from the moment it is grabbed to the
 * moment it is let go.
 *
 * While the hand moves, the sound must follow -- but the song must not change: an
 * autosave, a Save or the agent reading the song halfway through a drag would otherwise
 * capture a half-finished move (the F59 rule for arrange drags). So each step applies the
 * control to a COPY of the song, and the caller syncs the engine from that copy. Letting go
 * produces ONE command for the real song (one Undo). Escape, or the instrument changing
 * underneath the drag, cancels: the caller re-syncs the engine from the real song.
 *
 * Smoothing: the heard position glides toward the hand with the control's smoothing_ms as
 * its time constant (after one time constant it has covered 63% of the way), stepped each
 * time move() is called -- by the mouse, and by the window's ~30 Hz timer so the glide
 * finishes when the hand stops. A control-signal glide, not per-sample engine smoothing.
 *
 * Recording: when the song is playing and the track's automation mode is not Read, the heard
 * positions are kept against the song's beat and written to the control's own lane on release
 * (the same gesture command, so still one Undo).
 *
 * Thread use: main thread only. Changes nothing outside itself; returns what to do.
 */
#pragma once
#include <cmath>
#include <memory>
#include <optional>
#include <state/CommandVocabulary.h>

namespace MusiqueBox {

/** Set a control and, if a gesture was recorded, its motion -- together, one Undo. */
class PatchControlGestureCommand : public DescriptiveCommand {
public:
    PatchControlGestureCommand(AudioEngine* engine, std::string trackId, std::string controlId, float x, std::optional<float> y,
                               std::vector<AutomationPoint> motionX, std::vector<AutomationPoint> motionY)
        : mSet(engine, trackId, controlId, x, y), mEngine(engine), mTrackId(std::move(trackId)), mControlId(std::move(controlId)),
          mMotionX(std::move(motionX)), mMotionY(std::move(motionY)) {}

    bool execute(ProjectState& project) override {
        if (!mSet.execute(project)) { mErrorMsg = mSet.getErrorMessage(); return false; }
        mResult = mSet.getResultMessage();
        recordMotion(project, 0, mMotionX);
        recordMotion(project, 1, mMotionY);
        return true;
    }

    bool undo(ProjectState& project) override { return mSet.undo(project); }   // mSet saved the whole track first
    std::string getName() const override { return "Move Patch Control"; }
    std::string getResultMessage() const override { return mResult; }
    bool affectsMidiNotes() const override { return false; }

private:
    /** Motion that cannot be recorded does not undo the move itself; the reason is said instead. */
    void recordMotion(ProjectState& project, int axis, const std::vector<AutomationPoint>& points) {
        if (points.size() < 2) return;
        WritePatchControlMotionCommand write(mEngine, mTrackId, mControlId, axis, points);
        mResult += write.execute(project) ? " " + write.getResultMessage() : " Motion not recorded: " + write.getErrorMessage();
    }

    SetPatchControlCommand mSet;
    AudioEngine* mEngine;
    std::string mTrackId, mControlId;
    std::vector<AutomationPoint> mMotionX, mMotionY;
    std::string mResult;
};

class PatchControlGesture {
public:
    /** Grab a control. Empty = started; otherwise why not (nothing changes either way). */
    std::string begin(const ProjectState& song, const std::string& trackId, const std::string& controlId,
                      bool recording, double beat, double nowMs) {
        cancel();
        const Track* track = findTrack(const_cast<ProjectState&>(song), trackId);
        const PatchControl* control = track ? findPatchControl(track->patchControls, controlId) : nullptr;
        if (control == nullptr) return "There is no control '" + controlId + "' on this track.";
        mActive = true;
        mTrackId = trackId;
        mControl = *control;
        mPatchName = track->patchControls.patchName;
        mMapRevision = track->patchControls.mapRevision;
        mHeardX = mHandX = control->value;
        mHeardY = mHandY = control->valueY;
        mRecording = recording;
        mLastMs = nowMs;
        if (recording) keep(beat);
        return {};
    }

    /** The hand moved (or the timer ticked: no new position). Returns the preview song to sync
     *  the engine from, or nullptr when nothing can be previewed (inactive, or the instrument
     *  changed underneath -- then staleReason() says so and the caller should cancel). */
    const ProjectState* move(const ProjectState& song, std::optional<float> handX, std::optional<float> handY, double beat, double nowMs) {
        if (!mActive) return nullptr;
        if (handX) mHandX = std::clamp(*handX, 0.0f, 1.0f);
        if (handY) mHandY = std::clamp(*handY, 0.0f, 1.0f);
        glide(nowMs);
        if (!(mStale = staleness(song)).empty()) return nullptr;
        if (mRecording) keep(beat);
        mPreview = song;   // a fresh copy each step: an agent edit mid-drag is never lost from the preview
        Track* track = findTrack(mPreview, mTrackId);
        PatchControl* control = findPatchControl(track->patchControls, mControl.id);
        control->value = mHeardX;
        control->valueY = mHeardY;
        applyPatchControl(*track, *control);
        return &mPreview;
    }

    /** Let go: the one command for the real song, or nullptr with `why` when it must not commit. */
    std::unique_ptr<Command> end(const ProjectState& song, AudioEngine* engine, double beat, std::string& why);   // PatchControls.cpp

    void cancel() { mActive = false; mMotionX.clear(); mMotionY.clear(); mPreview = ProjectState{}; mStale.clear(); }
    bool active() const { return mActive; }
    float heardX() const { return mHeardX; }
    float heardY() const { return mHeardY; }
    const std::string& staleReason() const { return mStale; }
    const std::string& controlId() const { return mControl.id; }

private:
    /** One step of the glide toward the hand: 1 - e^(-dt/tau) of the remaining way. */
    void glide(double nowMs) {
        const double dt = std::max(0.0, nowMs - mLastMs);
        mLastMs = nowMs;
        const double tau = mControl.smoothingMs;
        const float share = tau <= 0.0 ? 1.0f : static_cast<float>(1.0 - std::exp(-dt / tau));
        mHeardX += (mHandX - mHeardX) * share;
        mHeardY += (mHandY - mHeardY) * share;
    }

    /** Why the drag can no longer be applied (the track, its patch or its map changed), or "". */
    std::string staleness(const ProjectState& song) const {
        const Track* track = findTrack(const_cast<ProjectState&>(song), mTrackId);
        if (track == nullptr) return "The track was removed while the control was being moved; nothing was changed.";
        if (track->patchControls.patchName != mPatchName || track->patchControls.mapRevision != mMapRevision
            || findPatchControl(track->patchControls, mControl.id) == nullptr)
            return "The instrument or its controls changed while " + mControl.label + " was being moved; nothing was changed.";
        return {};
    }

    void keep(double beat) {
        if (!mMotionX.empty() && beat <= mMotionX.back().beat + 1e-4) return;   // one position per moment of the song
        if (mMotionX.size() >= static_cast<size_t>(ProjectLimits::kMaxAutomationPointsPerLane) - 1) return;
        mMotionX.push_back({"", beat, mHeardX});
        if (mControl.kind == PatchControlKind::Pad) mMotionY.push_back({"", beat, mHeardY});
    }

    bool mActive{false};
    bool mRecording{false};
    std::string mTrackId, mPatchName, mStale;
    int mMapRevision{0};
    PatchControl mControl;
    float mHandX{0.5f}, mHandY{0.5f}, mHeardX{0.5f}, mHeardY{0.5f};
    double mLastMs{0.0};
    std::vector<AutomationPoint> mMotionX, mMotionY;
    ProjectState mPreview;
};

} // namespace MusiqueBox
