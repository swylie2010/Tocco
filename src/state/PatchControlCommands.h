/**
 * PatchControlCommands.h
 * F67 stage 1 + 3: the commands that move, re-map and record a patch's controls.
 *
 * GUI and agent run exactly these (CONVENTIONS §2): the Patch Controls panel issues
 * SetPatchControlCommand when a knob/pad is let go; the agent's set_patch_control does
 * the same. Each command is one Undo step for everything it touched. Each saves the whole
 * track before it starts and puts it back on refusal or Undo, so a half-applied control
 * can never be left behind.
 *
 * Included at the end of CommandVocabulary.h (it needs findTrack, syncEngineTracks and
 * WriteAutomationGestureCommand). Thread use: main thread.
 */
#pragma once
#include <optional>
#include <state/PatchControls.h>

namespace MusiqueBox {

namespace patch_cmd {

/** The track a control lives on, or a refusal naming what is missing. */
inline Track* trackWithControl(ProjectState& project, const std::string& trackId, const std::string& controlId,
                               PatchControl*& control, std::string& error) {
    Track* track = findTrack(project, trackId);
    if (track == nullptr) { error = "Track '" + trackId + "' does not exist."; return nullptr; }
    control = findPatchControl(track->patchControls, controlId);
    if (control != nullptr) return track;
    std::string have;
    for (const auto& c : track->patchControls.controls) have += (have.empty() ? "" : ", ") + c.id;
    error = "Track '" + trackId + "' has no control '" + controlId + "'"
          + (have.empty() ? " (its instrument brought no controls)." : " (its controls: " + have + ").");
    return nullptr;
}

/** Re-send the track to the engine (no engine = a headless test of the state alone). */
inline bool syncEngine(ProjectState& project, AudioEngine* engine, std::string& error) {
    return engine == nullptr || syncEngineTracks(project, *engine, &error);
}

/** A number shown to a person: at most 3 significant decimals, no trailing zeros. */
inline std::string shortNumber(float v) {
    juce::String text(v, 3);
    while (text.containsChar('.') && (text.endsWithChar('0') || text.endsWithChar('.'))) text = text.dropLastCharacters(1);
    return text.toStdString();
}

/** "Tone at 70%: fx_3:peak_gain 2.4. Not moved: Room (its effect fx_5 is no longer on the track)." */
inline std::string describeControl(const Track& track, const PatchControl& control) {
    std::string moved, missing;
    for (const auto& r : resolvePatchControl(track, control)) {
        if (r.available) moved += (moved.empty() ? "" : ", ") + r.parameterId + " " + shortNumber(r.actual);
        else missing += (missing.empty() ? "" : "; ") + r.authored + " (" + r.reason + ")";
    }
    const int pct = static_cast<int>(std::lround(controlPosition(control, 0) * 100.0f));
    std::string line = control.label + (control.kind == PatchControlKind::Toggle ? (pct ? " on" : " off") : " at " + std::to_string(pct) + "%");
    if (control.kind == PatchControlKind::Pad)
        line += " / " + std::to_string(static_cast<int>(std::lround(controlPosition(control, 1) * 100.0f))) + "%";
    if (!moved.empty()) line += ": " + moved;
    if (!missing.empty()) line += ". Not moved: " + missing;
    return line + ".";
}

/** Why a control could not move anything, or empty when at least one target is usable. */
inline std::string movesNothing(const Track& track, const PatchControl& control) {
    std::string reasons;
    for (const auto& target : control.targets) {
        const auto why = patchTargetProblem(track, target);
        if (why.empty()) return {};
        reasons += (reasons.empty() ? "" : "; ") + target.authored + ": " + why;
    }
    return control.label + " moves nothing on this track -- " + reasons + ".";
}

} // namespace patch_cmd

/** Move a control to a position (pads: x and y). Writes every available target at once. */
class SetPatchControlCommand : public DescriptiveCommand {
public:
    SetPatchControlCommand(AudioEngine* engine, std::string trackId, std::string controlId, float x, std::optional<float> y = {})
        : mEngine(engine), mTrackId(std::move(trackId)), mControlId(std::move(controlId)), mX(x), mY(y) {}

    bool execute(ProjectState& project) override {
        PatchControl* control = nullptr;
        Track* track = patch_cmd::trackWithControl(project, mTrackId, mControlId, control, mErrorMsg);
        if (track == nullptr) return false;
        if (!std::isfinite(mX) || (mY && !std::isfinite(*mY))) { mErrorMsg = "A control position must be a number from 0 to 1."; return false; }
        if (mErrorMsg = patch_cmd::movesNothing(*track, *control); !mErrorMsg.empty()) return false;
        mOldTrack = *track;
        control->value = std::clamp(mX, 0.0f, 1.0f);
        if (mY) control->valueY = std::clamp(*mY, 0.0f, 1.0f);
        applyPatchControl(*track, *control);
        if (!patch_cmd::syncEngine(project, mEngine, mErrorMsg)) { *track = mOldTrack; return false; }
        mResult = patch_cmd::describeControl(*track, *control);
        return true;
    }

    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (track == nullptr) return false;
        *track = mOldTrack;
        std::string ignored;
        patch_cmd::syncEngine(project, mEngine, ignored);
        return true;
    }

    std::string getName() const override { return "Move Patch Control"; }
    std::string getResultMessage() const override { return mResult; }
    bool affectsMidiNotes() const override { return false; }

private:
    AudioEngine* mEngine;
    std::string mTrackId, mControlId;
    float mX;
    std::optional<float> mY;
    Track mOldTrack;
    std::string mResult;
};

/** One change to a track's control map. Versioned: each accepted edit adds 1 to mapRevision. */
struct PatchControlMapEdit {
    std::string action;        // set_target | remove_target | add_control | remove_control | relabel
    std::string label, purpose, kind, xLabel, yLabel;
    std::string parameterId;   // "fx_12:peak_gain" or "synth:attack"
    int axis{0};
    float minValue{0.0f}, maxValue{1.0f};
    std::string curve{"linear"};
    std::optional<float> smoothingMs;
};

namespace patch_cmd {

/** Add or replace (same parameter) a target on a control; refuses a target that cannot be used. */
inline std::string setTarget(Track& track, PatchControl& control, const PatchControlMapEdit& edit) {
    PatchControlTarget target;
    target.parameterId = edit.parameterId;
    target.authored = edit.parameterId;
    target.axis = edit.axis;
    target.minValue = edit.minValue;
    target.maxValue = edit.maxValue;
    target.curve = edit.curve;
    if (auto why = patchTargetProblem(track, target); !why.empty()) return edit.parameterId + " cannot be a target: " + why + ".";
    if (static_cast<int>(control.targets.size()) >= PatchControlLimits::kMaxTargetsPerControl
        && std::none_of(control.targets.begin(), control.targets.end(), [&](const auto& t) { return t.parameterId == edit.parameterId; }))
        return control.label + " already moves 8 parameters, the most one control may.";
    for (auto& t : control.targets)
        if (t.parameterId == edit.parameterId) { t = target; return {}; }
    control.targets.push_back(target);
    return {};
}

inline std::string removeTarget(PatchControl& control, const std::string& parameterId) {
    const auto before = control.targets.size();
    control.targets.erase(std::remove_if(control.targets.begin(), control.targets.end(),
        [&](const PatchControlTarget& t) { return t.parameterId == parameterId || (t.parameterId.empty() && t.authored == parameterId); }),
        control.targets.end());
    return control.targets.size() == before ? control.label + " does not move " + parameterId + "." : std::string{};
}

/** A new, empty control (it moves nothing until a target is set). */
inline std::string addControl(PatchControlSet& set, const std::string& id, const PatchControlMapEdit& edit) {
    if (findPatchControl(set, id) != nullptr) return "There is already a control called '" + id + "'.";
    if (static_cast<int>(set.controls.size()) >= PatchControlLimits::kMaxControlsPerSet) return "A track may have at most 16 controls.";
    PatchControl control;
    control.id = id;
    control.label = edit.label.empty() ? id : edit.label;
    control.purpose = edit.purpose;
    if (!edit.kind.empty() && !parsePatchControlKind(edit.kind, control.kind)) return "kind must be knob, toggle or pad.";
    control.xLabel = edit.xLabel;
    control.yLabel = edit.yLabel;
    set.controls.push_back(control);
    return {};
}

inline void relabel(PatchControl& control, const PatchControlMapEdit& edit) {
    if (!edit.label.empty()) control.label = edit.label;
    if (!edit.purpose.empty()) control.purpose = edit.purpose;
    if (!edit.xLabel.empty()) control.xLabel = edit.xLabel;
    if (!edit.yLabel.empty()) control.yLabel = edit.yLabel;
    if (edit.smoothingMs) control.smoothingMs = std::clamp(*edit.smoothingMs, PatchControlLimits::kMinSmoothingMs, PatchControlLimits::kMaxSmoothingMs);
}

/** Carry out one edit on the track's set. Empty = done; otherwise the refusal. */
inline std::string applyMapEdit(Track& track, const std::string& controlId, const PatchControlMapEdit& edit) {
    auto& set = track.patchControls;
    if (edit.action == "add_control") return addControl(set, controlId, edit);
    PatchControl* control = findPatchControl(set, controlId);
    if (control == nullptr) return "Track '" + track.id + "' has no control '" + controlId + "'.";
    if (edit.action == "set_target") return setTarget(track, *control, edit);
    if (edit.action == "remove_target") return removeTarget(*control, edit.parameterId);
    if (edit.action == "relabel") { relabel(*control, edit); return {}; }
    if (edit.action == "remove_control") {
        set.controls.erase(std::remove_if(set.controls.begin(), set.controls.end(), [&](const PatchControl& c) { return c.id == controlId; }), set.controls.end());
        return {};
    }
    return "Unknown map edit '" + edit.action + "' (set_target, remove_target, add_control, remove_control, relabel).";
}

} // namespace patch_cmd

/** Change which parameters a control moves (or its words). Refuses any edit that would make
 *  two controls move one parameter; after an edit the control is re-applied so you hear it. */
class EditPatchControlMapCommand : public DescriptiveCommand {
public:
    EditPatchControlMapCommand(AudioEngine* engine, std::string trackId, std::string controlId, PatchControlMapEdit edit)
        : mEngine(engine), mTrackId(std::move(trackId)), mControlId(std::move(controlId)), mEdit(std::move(edit)) {}

    bool execute(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (track == nullptr) { mErrorMsg = "Track '" + mTrackId + "' does not exist."; return false; }
        if (mControlId.empty()) { mErrorMsg = "Name the control (control_id)."; return false; }
        mOldTrack = *track;
        mErrorMsg = patch_cmd::applyMapEdit(*track, mControlId, mEdit);
        if (mErrorMsg.empty()) mErrorMsg = patchControlMapConflict(track->patchControls);
        if (!mErrorMsg.empty()) { *track = mOldTrack; return false; }
        ++track->patchControls.mapRevision;
        if (const auto* control = findPatchControl(track->patchControls, mControlId)) applyPatchControl(*track, *control);
        if (!patch_cmd::syncEngine(project, mEngine, mErrorMsg)) { *track = mOldTrack; return false; }
        return true;
    }

    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (track == nullptr) return false;
        *track = mOldTrack;
        std::string ignored;
        patch_cmd::syncEngine(project, mEngine, ignored);
        return true;
    }

    std::string getName() const override { return "Edit Control Map"; }
    std::string getResultMessage() const override {
        return "Control map revision " + std::to_string(mOldTrack.patchControls.mapRevision + 1) + ": " + mEdit.action + " on " + mControlId + ".";
    }
    bool affectsMidiNotes() const override { return false; }

private:
    AudioEngine* mEngine;
    std::string mTrackId, mControlId;
    PatchControlMapEdit mEdit;
    Track mOldTrack;
};

/** F67 s3: record a control's motion (positions over time) onto its own lane. The engine
 *  plays it through every target that has no hand-drawn lane of its own. */
class WritePatchControlMotionCommand : public DescriptiveCommand {
public:
    WritePatchControlMotionCommand(AudioEngine* engine, std::string trackId, std::string controlId, int axis, std::vector<AutomationPoint> points)
        : mEngine(engine), mTrackId(std::move(trackId)), mControlId(std::move(controlId)), mAxis(axis), mPoints(std::move(points)) {}

    bool execute(ProjectState& project) override {
        PatchControl* control = nullptr;
        Track* track = patch_cmd::trackWithControl(project, mTrackId, mControlId, control, mErrorMsg);
        if (track == nullptr || !admissible(*track, *control)) return false;
        mOldTrack = *track;
        const std::string lane = patchControlLaneId(*control, mAxis);
        WriteAutomationGestureCommand write(mTrackId, lane, mPoints, 0.0005f);
        if (!write.execute(project)) { mErrorMsg = write.getErrorMessage(); *track = mOldTrack; return false; }
        if (!patch_cmd::syncEngine(project, mEngine, mErrorMsg)) { *track = mOldTrack; return false; }
        mResult = "Recorded " + std::to_string(mPoints.size()) + " positions of " + control->label + " on lane " + lane + ".";
        return true;
    }

    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (track == nullptr) return false;
        *track = mOldTrack;
        std::string ignored;
        patch_cmd::syncEngine(project, mEngine, ignored);
        return true;
    }

    std::string getName() const override { return "Record Control Motion"; }
    std::string getResultMessage() const override { return mResult; }
    bool affectsMidiNotes() const override { return false; }

private:
    /** Positions must be 0..1 at real beats; the control must have a target the engine can follow. */
    bool admissible(const Track& track, const PatchControl& control) {
        if (mAxis != 0 && !(mAxis == 1 && control.kind == PatchControlKind::Pad)) { mErrorMsg = control.label + " has no up-down axis."; return false; }
        if (mPoints.empty() || static_cast<int>(mPoints.size()) > ProjectLimits::kMaxAutomationPointsPerLane) {
            mErrorMsg = "Recorded motion needs 1 to 4096 positions."; return false;
        }
        for (const auto& p : mPoints)
            if (!std::isfinite(p.beat) || p.beat < 0.0 || !std::isfinite(p.value) || p.value < 0.0f || p.value > 1.0f) {
                mErrorMsg = "Each recorded position needs a beat of 0 or later and a value from 0 to 1."; return false;
            }
        for (const auto& t : control.targets)
            if (t.axis == mAxis && patchTargetProblem(track, t).empty() && t.parameterId.rfind("synth:", 0) != 0) return true;
        mErrorMsg = control.label + " has no target that can follow recorded motion (the synth envelope cannot be automated, and unavailable targets move nothing).";
        return false;
    }

    AudioEngine* mEngine;
    std::string mTrackId, mControlId;
    int mAxis;
    std::vector<AutomationPoint> mPoints;
    Track mOldTrack;
    std::string mResult;
};

} // namespace MusiqueBox
