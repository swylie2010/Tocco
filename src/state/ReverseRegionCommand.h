/** F61: one reversible state edit shared by the timing editor and agent.
 * The engine prepares audio separately; the command never rewrites a source.
 */
#pragma once
#include <state/CommandVocabulary.h>

namespace MusiqueBox {
class SetRegionReverseCommand : public DescriptiveCommand {
public:
    /** Set an explicit state (safe to retry); Undo restores the previous state. */
    SetRegionReverseCommand(std::string regionId, bool reversed)
        : mRegionId(std::move(regionId)), mReversed(reversed) {}
    std::string getName() const override { return "Set Region Reverse"; }
    bool affectsMidiNotes() const override { return false; }
    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) { mErrorMsg = "Reverse: region does not exist."; return false; }
        if (region->type != RegionType::Audio) { mErrorMsg = "Reverse requires an audio region."; return false; }
        if (track->editLocked) { mErrorMsg = "Reverse refused: the track is locked."; return false; }
        mBefore = region->reversed;
        region->reversed = mReversed;
        return true;
    }
    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) return false;
        region->reversed = mBefore;
        return true;
    }
private:
    std::string mRegionId;
    bool mReversed, mBefore{false};
};
/** Choose an existing stretcher preset; the original samples and anchors stay intact. */
class SetTimingWindowCommand : public DescriptiveCommand {
public:
    SetTimingWindowCommand(std::string regionId, bool shorter)
        : mRegionId(std::move(regionId)), mShorter(shorter) {}
    std::string getName() const override { return "Set Timing Window"; }
    bool affectsMidiNotes() const override { return false; }
    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region || region->type != RegionType::Audio) {
            mErrorMsg = "Timing window requires an audio region."; return false;
        }
        if (track->editLocked) { mErrorMsg = "Timing window refused: the track is locked."; return false; }
        mBefore = region->timingShortWindow;
        region->timingShortWindow = mShorter;
        return true;
    }
    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) return false;
        region->timingShortWindow = mBefore;
        return true;
    }
private:
    std::string mRegionId;
    bool mShorter, mBefore{false};
};
} // namespace MusiqueBox
