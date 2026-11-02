/**
 * PatchControls.cpp -- see PatchControls.h. F67.
 *
 * The three things here are the ones that turn a control into sound: writing its targets,
 * compiling its recorded motion into lanes, and the one status sentence both surfaces show.
 * They live in a .cpp so a test can disable the real mapping (rebuild one file) and watch
 * the audible-contrast tests fail, which is how this milestone proves the mapping is real.
 */
#include <state/PatchControls.h>
#include <state/PatchControlGesture.h>

namespace MusiqueBox {

/** Let go (see PatchControlGesture.h). Defined here, not in the header, so the one place a
 *  PatchControlGestureCommand is made is a .cpp the reachability gate reads (check_landed). */
std::unique_ptr<Command> PatchControlGesture::end(const ProjectState& song, AudioEngine* engine, double beat, std::string& why) {
    if (!mActive) { why = "No control is being moved."; return nullptr; }
    why = staleness(song);
    const bool stale = !why.empty();
    if (mRecording && !stale) { mHeardX = mHandX; mHeardY = mHandY; keep(beat); }   // the last position is where the hand ended
    auto command = stale ? nullptr : std::make_unique<PatchControlGestureCommand>(engine, mTrackId, mControl.id, mHandX,
        mControl.kind == PatchControlKind::Pad ? std::optional<float>(mHandY) : std::nullopt, mMotionX, mMotionY);
    cancel();
    return command;
}

int applyPatchControl(Track& track, const PatchControl& control) {
    int written = 0;
    for (const auto& target : control.targets) {
        if (!patchTargetProblem(track, target).empty()) continue;
        auto slot = locateTarget(track, target.parameterId);
        const float value = std::clamp(applyControlCurve(target, controlPosition(control, target.axis)), slot.lo, slot.hi);
        if (slot.synthField != nullptr) *slot.synthField = value;
        else writeInsertParameter(*slot.effect, slot.param, value);
        ++written;
    }
    return written;
}

namespace {

constexpr double kLaneStepBeats = 1.0 / 32.0;   // a 32nd note: finer than any hand moves a knob
constexpr int kMaxCompiledPoints = 4096;         // = the most points a saved lane may hold

/** One target's lane, made by passing the control's recorded positions through its curve. */
AutomationLane compileTargetLane(const AutomationLane& controlLane, const PatchControl& control, const PatchControlTarget& target) {
    AutomationLane out{target.parameterId, {}};
    const double first = controlLane.points.front().beat, last = controlLane.points.back().beat;
    const double step = std::max(kLaneStepBeats, (last - first) / (kMaxCompiledPoints - 1));
    PatchControl at = control;
    auto targetValue = [&](double beat, automation::Side side) {
        (target.axis == 1 ? at.valueY : at.value) = controlLaneValueAt(controlLane, beat, side);
        return applyControlCurve(target, controlPosition(at, target.axis));
    };
    // F68: a recorded pass begins and ends with a step back to what was there before.
    // Sampling alone would lose both sides of a step, so each end keeps two points:
    // arriving (Before) and leaving (After). Two per beat is the most a lane may hold.
    out.points.push_back({"", first, targetValue(first, automation::Side::Before)});
    if (last <= first) {
        out.points.push_back({"", first, targetValue(first, automation::Side::After)});
        return out;
    }
    for (int i = 0; i < kMaxCompiledPoints - 2; ++i) {
        const double beat = std::min(last, first + i * step);
        const bool end = beat >= last;
        out.points.push_back({"", beat, targetValue(beat, end ? automation::Side::Before : automation::Side::After)});
        if (end) break;
    }
    out.points.push_back({"", last, targetValue(last, automation::Side::After)});
    return out;
}

const AutomationLane* motionLane(const Track& track, const PatchControl& control, int axis) {
    for (const auto& lane : track.automationLanes)
        if (lane.parameterId == patchControlLaneId(control, axis) && !lane.points.empty()) return &lane;
    return nullptr;
}

} // namespace

void appendPatchControlLanes(const Track& track, std::vector<AutomationLane>& lanes) {
    for (const auto& control : track.patchControls.controls)
        for (const auto& target : control.targets) {
            const AutomationLane* source = motionLane(track, control, target.axis);
            if (source == nullptr || !patchTargetProblem(track, target).empty()) continue;
            if (target.parameterId.rfind("synth:", 0) == 0 || trackHasLaneFor(track, target.parameterId)) continue;
            lanes.push_back(compileTargetLane(*source, control, target));
        }
}

std::string patchControlStatusLine(const Track& track, const PatchControl& control) {
    std::string missing;
    int usable = 0;
    bool byHand = false, automated = false;
    for (const auto& r : resolvePatchControl(track, control)) {
        if (!r.available) { if (missing.empty()) missing = r.reason; continue; }
        ++usable;
        byHand = byHand || !r.agrees;
        automated = automated || r.automated;
    }
    if (usable == 0) return "Unavailable: " + missing + ".";
    if (!missing.empty()) return "Partly unavailable: " + missing + ".";
    if (automated) return "Automated: a lane plays it during playback.";
    if (motionLane(track, control, 0) != nullptr || motionLane(track, control, 1) != nullptr)
        return "Plays its recorded movement during playback.";
    if (byHand) return "Set by hand. Moving it takes over again.";
    return control.purpose;
}

} // namespace MusiqueBox
