/**
 * AutomationCommands.h -- F68 s2: every edit to an automation lane.
 * =============================================================================
 * HOW THE PIECES FIT. A lane belongs to a "target": a track id, or the word
 * "master" for the master's own lanes (F39c stored them; until F68 nothing could
 * add a point to them). Every command here:
 *   1. finds the target's lanes and effects (lanesFor),
 *   2. checks the request against AutomationRules.h and refuses by name,
 *   3. edits, keeping equal-beat points in placing order (automation::sortPoints),
 *   4. undoes exactly what it did.
 * Writing a span (a recorded gesture, a paste) goes through ONE function,
 * writeSpan, which adds BOUNDARY POINTS: the lane's own value just before the
 * span and just after it, as steps. That is why a gesture or a paste changes the
 * music only where it was made -- before F68 the curve leading into a gesture
 * bent towards it from the previous point, and a first gesture on an empty lane
 * changed the WHOLE song, because a lane holds its first value before its first
 * point.
 *
 * Included at the end of CommandVocabulary.h (it uses findTrack and friends).
 * Thread use: message thread, through UndoStack.
 */
#pragma once

#include <state/AutomationResolver.h>
#include <state/AutomationRules.h>

namespace MusiqueBox {

/** Where a target's lanes and effects live. lanes == nullptr: no such target. */
struct AutomationTarget {
    std::vector<AutomationLane>* lanes{nullptr};
    const std::vector<InsertEffect>* inserts{nullptr};
    Track* track{nullptr};
};

inline AutomationTarget automationTargetFor(ProjectState& project, const std::string& targetId) {
    if (targetId == "master") return {&project.masterAutomationLanes, &project.masterInserts, nullptr};
    Track* track = findTrack(project, targetId);
    if (track == nullptr) return {};
    return {&track->automationLanes, &track->inserts, track};
}

inline std::string missingTargetSentence(ProjectState& project, const std::string& targetId) {
    return "Track with ID '" + targetId + "' does not exist. Available track IDs: "
         + getTrackIdsList(project) + ", or 'master' for the master's own lanes.";
}

inline AutomationLane* findLane(std::vector<AutomationLane>& lanes, const std::string& parameterId) {
    for (auto& lane : lanes) if (lane.parameterId == parameterId) return &lane;
    return nullptr;
}

/** The value a parameter has when no lane drives it -- what a lane's boundary returns to. */
inline float staticAutomationValue(const ProjectState& project, const AutomationTarget& target, const std::string& parameterId) {
    if (parameterId == "volume") return target.track ? target.track->volumeDb : project.masterVolumeDb;
    if (parameterId == "pan") return target.track ? target.track->pan : 0.0f;
    if (parameterId.rfind("control:", 0) == 0 && target.track) {
        const auto rest = parameterId.substr(8);
        const auto colon = rest.find(':');
        for (const auto& c : target.track->patchControls.controls)
            if (c.id == rest.substr(0, colon)) return colon != std::string::npos && rest.substr(colon + 1) == "y" ? c.valueY : c.value;
    }
    if (const auto* fx = automation::insertForLane(*target.inserts, parameterId)) {
        const auto found = fx->parameters.find(parameterId.substr(parameterId.find(':') + 1));
        if (found != fx->parameters.end()) return found->second;
    }
    return 0.0f;
}

/** Gives each new point an id, or records an explicit one so later ids never collide. */
inline void assignPointIds(ProjectState& project, std::vector<AutomationPoint>& points) {
    for (auto& p : points) {
        if (p.id.empty()) p.id = "ap_" + std::to_string(project.nextAutomationPointId++);
        else updateNextAutomationPointIdFromId(project, p.id);
    }
}

/**
 * The at-most-two-points-per-beat rule, kept by MERGING: where a beat holds more
 * than two points, keep the first (the value arriving there) and the last (the value
 * leaving), which are the only two the resolver ever plays -- so this never changes
 * the sound, it only removes points that were drawn but never heard. `points` must
 * be sorted in placing order. (F68 review 1, finding 1: a paste of a clip that
 * began with a step put three points on one beat.)
 */
inline void keepArrivingAndLeaving(std::vector<AutomationPoint>& points) {
    std::vector<AutomationPoint> kept;
    kept.reserve(points.size());
    for (size_t i = 0; i < points.size();) {
        size_t end = i + 1;
        while (end < points.size() && std::abs(points[end].beat - points[i].beat) < 1e-9) ++end;
        kept.push_back(points[i]);
        if (end - i >= 2) kept.push_back(points[end - 1]);
        i = end;
    }
    points = std::move(kept);
}

/**
 * Replaces [first, last] of the lane with `points` plus boundary steps back to the
 * lane's own value on each side. "" = done; otherwise why not (nothing changed).
 */
inline std::string writeSpan(ProjectState& project, AutomationTarget target, const std::string& parameterId,
                             std::vector<AutomationPoint> points) {
    if (points.empty()) return "Cannot write an empty span of automation.";
    for (const auto& p : points) {
        if (auto why = automation::checkBeat(nullptr, p.beat); !why.empty()) return why;
        if (auto why = automation::checkValue(*target.inserts, parameterId, p.value); !why.empty()) return why;
    }
    automation::sortPoints(points);
    AutomationLane* lane = findLane(*target.lanes, parameterId);
    const std::vector<AutomationPoint> old = lane ? lane->points : std::vector<AutomationPoint>{};
    const float fallback = staticAutomationValue(project, target, parameterId);
    const double first = points.front().beat, last = points.back().beat;
    std::vector<AutomationPoint> result;
    for (const auto& p : old) if (p.beat < first - 1e-9 || p.beat > last + 1e-9) result.push_back(p);
    const bool hasSpan = last > first;   // one moment alone is a single point, with no steps around it
    if (hasSpan) result.push_back({"", first, automation::valueAt(old, first, fallback, automation::Side::Before), "linear"});
    for (const auto& p : points) result.push_back(p);
    if (hasSpan) result.push_back({"", last, automation::valueAt(old, last, fallback, automation::Side::After), "linear"});
    automation::sortPoints(result);
    keepArrivingAndLeaving(result);   // a clip beginning or ending with a step meets the boundary step
    assignPointIds(project, result);
    if (!lane) { target.lanes->push_back({parameterId, {}}); lane = &target.lanes->back(); }
    lane->points = std::move(result);
    return {};
}

inline std::vector<AutomationPoint> thinAutomationPoints(const std::vector<AutomationPoint>& rawPoints, float epsilon = 0.001f) {
    if (rawPoints.size() <= 2) return rawPoints;
    std::vector<AutomationPoint> result{rawPoints.front()};
    for (size_t i = 1; i + 1 < rawPoints.size(); ++i) {
        const auto& prev = result.back();
        const auto& curr = rawPoints[i];
        const auto& next = rawPoints[i + 1];
        const double dtTotal = next.beat - prev.beat;
        if (std::abs(dtTotal) < 1e-9) continue;
        const double tRatio = (curr.beat - prev.beat) / dtTotal;
        const float interpolated = prev.value + static_cast<float>(tRatio * (next.value - prev.value));
        if (std::abs(curr.value - interpolated) > epsilon) result.push_back(curr);
    }
    result.push_back(rawPoints.back());
    return result;
}

/** Shared undo for the span writers: the target's whole lane list as it was. */
class LaneSnapshotCommand : public DescriptiveCommand {
protected:
    bool snapshot(ProjectState& project, const std::string& targetId) {
        auto target = automationTargetFor(project, targetId);
        if (!target.lanes) { mErrorMsg = missingTargetSentence(project, targetId); return false; }
        mBefore = *target.lanes;
        mNextIdBefore = project.nextAutomationPointId;
        return true;
    }
    bool restore(ProjectState& project, const std::string& targetId) {
        auto target = automationTargetFor(project, targetId);
        if (!target.lanes) return false;
        *target.lanes = mBefore;
        project.nextAutomationPointId = mNextIdBefore;
        return true;
    }
    std::vector<AutomationLane> mBefore;
    int mNextIdBefore{0};
};

// F19 + F68: a recorded pass of one control (Touch / Latch), committed as ONE Undo.
class WriteAutomationGestureCommand : public LaneSnapshotCommand {
public:
    WriteAutomationGestureCommand(std::string targetId, std::string parameterId, std::vector<AutomationPoint> points, float epsilon = 0.001f)
        : mTargetId(std::move(targetId)), mParameterId(std::move(parameterId)), mNewPoints(thinAutomationPoints(points, epsilon)) {}

    bool execute(ProjectState& project) override {
        if (!snapshot(project, mTargetId)) return false;
        mErrorMsg = writeSpan(project, automationTargetFor(project, mTargetId), mParameterId, mNewPoints);
        if (mErrorMsg.empty()) return true;
        restore(project, mTargetId);
        return false;
    }
    bool undo(ProjectState& project) override { return restore(project, mTargetId); }
    std::string getName() const override { return "Write Automation Gesture"; }

private:
    std::string mTargetId, mParameterId;
    std::vector<AutomationPoint> mNewPoints;
};

// F68: points copied from a lane, pasted so the first lands on `atBeat`. One Undo.
class PasteAutomationPointsCommand : public LaneSnapshotCommand {
public:
    PasteAutomationPointsCommand(std::string targetId, std::string parameterId, std::vector<AutomationPoint> points, double atBeat)
        : mTargetId(std::move(targetId)), mParameterId(std::move(parameterId)), mPoints(std::move(points)), mAtBeat(atBeat) {}

    bool execute(ProjectState& project) override {
        if (mPoints.empty()) { mErrorMsg = "There are no copied automation points to paste."; return false; }
        if (!snapshot(project, mTargetId)) return false;
        automation::sortPoints(mPoints);
        const double shift = mAtBeat - mPoints.front().beat;
        auto moved = mPoints;
        for (auto& p : moved) { p.beat += shift; p.id.clear(); }
        mErrorMsg = writeSpan(project, automationTargetFor(project, mTargetId), mParameterId, moved);
        if (mErrorMsg.empty()) return true;
        restore(project, mTargetId);
        return false;
    }
    bool undo(ProjectState& project) override { return restore(project, mTargetId); }
    std::string getName() const override { return "Paste Automation"; }
    std::string getResultMessage() const override { return "Pasted " + std::to_string(mPoints.size()) + " automation points."; }

private:
    std::string mTargetId, mParameterId;
    std::vector<AutomationPoint> mPoints;
    double mAtBeat;
};

class AddAutomationPointCommand : public LaneSnapshotCommand {
public:
    AddAutomationPointCommand(std::string targetId, std::string parameterId, double beat, float value, std::string id = "")
        : mTargetId(std::move(targetId)), mParameterId(std::move(parameterId)), mBeat(beat), mValue(value), mId(std::move(id)) {}

    bool execute(ProjectState& project) override {
        if (!snapshot(project, mTargetId)) return false;
        auto target = automationTargetFor(project, mTargetId);
        AutomationLane* lane = findLane(*target.lanes, mParameterId);
        mErrorMsg = automation::checkValue(*target.inserts, mParameterId, mValue);
        if (mErrorMsg.empty()) mErrorMsg = automation::checkBeat(lane, mBeat);
        if (mErrorMsg.empty() && lane && !mId.empty())
            for (const auto& p : lane->points) if (p.id == mId) mErrorMsg = "Automation point with ID '" + mId + "' already exists.";
        if (!mErrorMsg.empty()) return false;
        std::vector<AutomationPoint> one{{mId, mBeat, mValue, "linear"}};
        assignPointIds(project, one);
        mId = one.front().id;
        if (!lane) { target.lanes->push_back({mParameterId, {}}); lane = &target.lanes->back(); }
        lane->points.push_back(one.front());
        automation::sortPoints(lane->points);
        return true;
    }
    bool undo(ProjectState& project) override { return restore(project, mTargetId); }
    std::string getName() const override { return "Add Automation Point"; }
    std::string getCreatedId() const override { return mId; }

private:
    std::string mTargetId, mParameterId;
    double mBeat;
    float mValue;
    std::string mId;
};

class MoveAutomationPointCommand : public LaneSnapshotCommand {
public:
    MoveAutomationPointCommand(std::string targetId, std::string parameterId, std::string pointId, double newBeat, float newValue)
        : mTargetId(std::move(targetId)), mParameterId(std::move(parameterId)), mPointId(std::move(pointId)), mNewBeat(newBeat), mNewValue(newValue) {}

    bool execute(ProjectState& project) override {
        if (!snapshot(project, mTargetId)) return false;
        auto target = automationTargetFor(project, mTargetId);
        AutomationLane* lane = findLane(*target.lanes, mParameterId);
        if (!lane) { mErrorMsg = "Automation lane '" + mParameterId + "' does not exist on '" + mTargetId + "'."; return false; }
        auto point = std::find_if(lane->points.begin(), lane->points.end(), [&](const AutomationPoint& p) { return p.id == mPointId; });
        if (point == lane->points.end()) { mErrorMsg = "Automation point with ID '" + mPointId + "' does not exist in lane '" + mParameterId + "'."; return false; }
        mErrorMsg = automation::checkValue(*target.inserts, mParameterId, mNewValue);
        if (mErrorMsg.empty()) mErrorMsg = automation::checkBeat(lane, mNewBeat, mPointId);
        if (!mErrorMsg.empty()) return false;
        point->beat = mNewBeat;
        point->value = mNewValue;
        automation::sortPoints(lane->points);
        return true;
    }
    bool undo(ProjectState& project) override { return restore(project, mTargetId); }
    std::string getName() const override { return "Move Automation Point"; }

private:
    std::string mTargetId, mParameterId, mPointId;
    double mNewBeat;
    float mNewValue;
};

/** Deletes one or several points of one lane as ONE Undo (the Delete key on a selection). */
class DeleteAutomationPointsCommand : public LaneSnapshotCommand {
public:
    DeleteAutomationPointsCommand(std::string targetId, std::string parameterId, std::vector<std::string> pointIds)
        : mTargetId(std::move(targetId)), mParameterId(std::move(parameterId)), mPointIds(std::move(pointIds)) {}

    bool execute(ProjectState& project) override {
        if (!snapshot(project, mTargetId)) return false;
        AutomationLane* lane = findLane(*automationTargetFor(project, mTargetId).lanes, mParameterId);
        if (!lane) { mErrorMsg = "Automation lane '" + mParameterId + "' does not exist on '" + mTargetId + "'."; return false; }
        for (const auto& id : mPointIds) {
            auto found = std::find_if(lane->points.begin(), lane->points.end(), [&](const AutomationPoint& p) { return p.id == id; });
            if (found == lane->points.end()) { restore(project, mTargetId); mErrorMsg = "Automation point with ID '" + id + "' does not exist in lane '" + mParameterId + "'."; return false; }
            lane->points.erase(found);
        }
        return true;
    }
    bool undo(ProjectState& project) override { return restore(project, mTargetId); }
    std::string getName() const override { return mPointIds.size() == 1 ? "Delete Automation Point" : "Delete Automation Points"; }

private:
    std::string mTargetId, mParameterId;
    std::vector<std::string> mPointIds;
};

/** The old one-point door, kept for every caller that names one point. */
class DeleteAutomationPointCommand : public DeleteAutomationPointsCommand {
public:
    DeleteAutomationPointCommand(std::string targetId, std::string parameterId, std::string pointId)
        : DeleteAutomationPointsCommand(std::move(targetId), std::move(parameterId), {std::move(pointId)}) {}
};

// F19 + F68: Read, Touch or Latch. "Write" is refused (AutomationRules.h says why).
class SetTrackAutomationModeCommand : public DescriptiveCommand {
public:
    SetTrackAutomationModeCommand(std::string trackId, TrackAutomationMode mode)
        : mTrackId(std::move(trackId)), mNewMode(mode), mValid(true) {}
    SetTrackAutomationModeCommand(std::string trackId, const std::string& modeWord)
        : mTrackId(std::move(trackId)), mWord(modeWord) {
        if (auto mode = automation::supportedMode(modeWord)) { mNewMode = *mode; mValid = true; }
    }

    bool execute(ProjectState& project) override {
        if (!mValid) { mErrorMsg = "'" + mWord + "' is not an automation mode. " + automation::kSupportedModesSentence; return false; }
        auto* track = findTrack(project, mTrackId);
        if (!track) { mErrorMsg = "Track with ID '" + mTrackId + "' does not exist."; return false; }
        mPreviousMode = track->automationMode;
        track->automationMode = mNewMode;
        return true;
    }
    bool undo(ProjectState& project) override {
        auto* track = findTrack(project, mTrackId);
        if (!track) return false;
        track->automationMode = mPreviousMode;
        return true;
    }
    std::string getName() const override { return "Set Track Automation Mode"; }

private:
    std::string mTrackId, mWord;
    TrackAutomationMode mNewMode{TrackAutomationMode::Read};
    TrackAutomationMode mPreviousMode{TrackAutomationMode::Read};
    bool mValid{false};
};

} // namespace MusiqueBox
