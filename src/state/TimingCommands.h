#pragma once
/* ---------------------------------------------------------------------------
   TimingCommands.h -- F48 stage 1: the only way a timing map changes.

   Every edit to a take's timing map -- from the GUI (stage 2) or from an agent
   over MCP (now) -- is one of the commands below, run through the UndoStack,
   so both doors run the identical code (CONVENTIONS section 2).

   THE SHAPE EVERY COMMAND SHARES (TimingMapEditCommand):
     1. find the region and the take (an unnamed take means the ACTIVE one; a
        region created in this session with no take stack gets "Take 1", the
        same migration a file load performs);
     2. copy that take's map and apply the edit to the COPY;
     3. ask validateTimingMap (TimingMap.h) about the copy;
     4. only if it passes, install the copy. A refusal changes nothing.
   In the app, undo and redo go through UndoStack, which stores a snapshot of the
   whole project before and after each command -- so anchors, take stack and
   active-take choice come back exactly, and a redone anchor keeps its id. The
   undo() below is the command's own path for a caller that runs it directly;
   it restores the same things.

   A refusal changes nothing, including the anchor id counter.
   --------------------------------------------------------------------------- */

#include <state/CommandVocabulary.h>
#include <common/ToccoAudioFormats.h>   // R37 N35: mp3 without its lead-in
#include <state/TimingMap.h>
#include <state/TimingQuantize.h>
#include <juce_audio_formats/juce_audio_formats.h>

namespace MusiqueBox {

/** The recording a map is made against, as the file's own header states it. */
struct TimingSourceIdentity {
    bool ok{false};
    int64_t lengthSamples{0};
    double sampleRate{0.0};
    std::string reason;
};

/**
 * Read a recording's length and rate from its header (no audio is decoded).
 * Message thread; a few milliseconds of file I/O, once, when a map is created.
 */
inline TimingSourceIdentity readTimingSourceIdentity(const std::string& fileReference, const ProjectState& project) {
    TimingSourceIdentity id;
    try {
        const juce::File file = resolveAssetPath(fileReference, project);
        juce::AudioFormatManager formats;
        MusiqueBox::registerToccoFormats(formats);
        std::unique_ptr<juce::AudioFormatReader> reader(formats.createReaderFor(file));
        if (reader == nullptr || reader->lengthInSamples <= 0 || reader->sampleRate <= 0.0) {
            id.reason = "The recording '" + fileReference + "' could not be opened, so timing edits cannot be made against it.";
            return id;
        }
        id.ok = true;
        id.lengthSamples = static_cast<int64_t>(reader->lengthInSamples);
        id.sampleRate = reader->sampleRate;
    } catch (const std::exception& e) {
        id.reason = std::string("Reading the recording failed: ") + e.what();
    }
    return id;
}

/** The region's frame, built from the project the same way the engine builds it. */
inline TimingRegionFrame timingFrameForRegion(const Region& region, const ProjectState& project) {
    const TempoMap* clock = nullptr;
    for (const auto& take : region.takes)
        if (take.takeId == region.activeTakeId) clock = &take.capturedTempoMap;
    return timingFrameFor(region.startBeat, region.lengthBeats, region.clipStartBeat, region.loopOriginalBpm,
                          region.loopEnabled, project.tempoMap, project.bpm, clock);
}

/** The frame a take's edits work in: the region's, ending where the take's map ends. */
inline TimingRegionFrame timingFrameForTake(const Region& region, const Take& take, const ProjectState& project) {
    return timingFrameWithMap(timingFrameFor(region.startBeat, region.lengthBeats, region.clipStartBeat,
        region.loopOriginalBpm, region.loopEnabled, project.tempoMap, project.bpm, &take.capturedTempoMap), take.timingMap);
}

/** An untouched capture's tempo boundaries are source pins, not timing edits. */
inline std::vector<TimingAnchor> captureTimingAnchors(const Take& take, const TimingRegionFrame& frame) {
    auto anchors = timingEdgeAnchors(frame);
    if (take.capturedTempoMap.events.empty()) return anchors;
    const auto& clock = take.capturedTempoMap;
    const double clip = clock.advanceSeconds(0, frame.sourceStartSeconds);
    for (const auto& e : clock.events) {
        const double seconds = clock.beatsToSeconds(e.startBeat);
        if (seconds > frame.sourceStartSeconds && seconds < frame.sourceEndSeconds)
            anchors.insert(anchors.end() - 1, {"capture-pin-" + std::to_string(anchors.size()), seconds, e.startBeat - clip, false});
    }
    return anchors;
}

/**
 * The frame after an edit: the region's length is the edited map's end edge. A map
 * that was just emptied (reset) gives the region back the length its recording lasts
 * at its own speed, so a region an edit had lengthened does not keep the extra beats.
 */
inline TimingRegionFrame timingFrameAfterEdit(TimingRegionFrame f, const TimingMap& before, const TimingMap& after,
                                              const Region& region, const ProjectState& project) {
    if (after.isActive()) {
        f.lengthBeats = after.anchors.back().targetOffsetBeats;
        f.sourceEndSeconds = after.anchors.back().sourceSeconds;
    } else if (before.isActive()) {
        const double span = before.anchors.back().sourceSeconds - before.anchors.front().sourceSeconds;
        const TempoMap* clock = nullptr;
        for (const auto& take : region.takes)
            if (take.takeId == region.activeTakeId) clock = &take.capturedTempoMap;
        f.lengthBeats = timingNaturalLengthBeats(region.startBeat, span, region.loopOriginalBpm,
            project.tempoMap, project.bpm, clock, region.clipStartBeat);
        f.sourceEndSeconds = before.anchors.back().sourceSeconds;
    }
    return f;
}

/** Refusal when an edit would change a region's length while ANOTHER of its takes has
    timing edits: those edits are anchored to the current length, and changing it under
    them would break them. "" when the change is safe. */
inline std::string timingLengthChangeRefusal(const Region& region, const Take& edited, double newLength) {
    if (std::abs(newLength - region.lengthBeats) <= kTimingEdgeTolerance) return {};
    for (const auto& t : region.takes) {
        if (t.takeId != edited.takeId && t.timingMap.isActive()) {
            return "This edit would change the region's length, and take '" + t.label + "' has timing edits made at "
                   "its current length. Reset that take's timing first.";
        }
    }
    return {};
}

/** Shared skeleton; subclasses implement only the edit itself (see file header). */
class TimingMapEditCommand : public DescriptiveCommand {
public:
    TimingMapEditCommand(std::string regionId, std::string takeId)
        : mRegionId(std::move(regionId)), mTakeId(std::move(takeId)) {}

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) return fail("Region with ID '" + mRegionId + "' does not exist.");
        if (region->type != RegionType::Audio) return fail("Timing edits apply to audio regions only.");
        mBeforeTakes = region->takes;
        mBeforeActiveTakeId = region->activeTakeId;
        mBeforeLengthBeats = region->lengthBeats;
        mBeforeAnchorCounter = project.nextTimingAnchorId;
        mMintedThisRun.clear();
        Take* take = resolveTake(*region);
        if (!take) return restoreAndFail(project, *region, "Take '" + mTakeId + "' does not exist in region '" + mRegionId + "'.");
        Take edited = *take;
        const TimingRegionFrame frame = timingFrameForTake(*region, *take, project);
        std::string reason;
        if (!applyTakeEdit(edited, *take, frame, project, reason)) return restoreAndFail(project, *region, reason);
        return installIfValid(project, *region, *take, std::move(edited), frame);
    }

    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) return false;
        region->takes = mBeforeTakes;
        region->activeTakeId = mBeforeActiveTakeId;
        region->lengthBeats = mBeforeLengthBeats;
        return true;
    }

    // Timing edits change audio only; MIDI never needs a resync for them.
    bool affectsMidiNotes() const override { return false; }

protected:
    /** Apply this command's edit to `map` (a copy of the kept map). Return false with a reason to refuse. */
    virtual bool applyEdit(TimingMap& map, const Take& take, const TimingRegionFrame& frame,
                           ProjectState& project, std::string& outReason) = 0;

    /**
     * Apply this command's edit to `edited`, a copy of the whole take. The default edits
     * the kept map and SETS ASIDE any proposal: a proposal was worked out from the map as
     * it was, so after an edit it would propose moving notes from places they no longer
     * are. The proposal, listen and alternative commands override this.
     */
    virtual bool applyTakeEdit(Take& edited, const Take& original, const TimingRegionFrame& frame,
                               ProjectState& project, std::string& outReason) {
        if (!applyEdit(edited.timingMap, original, frame, project, outReason)) return false;
        clearTimingProposal(edited);
        return true;
    }

    static void clearTimingProposal(Take& take) {
        take.proposedTimingMap = TimingMap{};
        take.timingProposalDescription.clear();
        if (take.timingListen == TimingListen::Proposed) take.timingListen = TimingListen::Edited;
    }

    /** Keep `map` among the take's earlier edits, dropping the oldest past the limit. */
    static void setAsideTimingMap(Take& take, const TimingMap& map) {
        if (!map.isActive()) return;
        take.timingAlternatives.push_back(map);
        constexpr size_t kMaxAlternatives = 8; // ProjectLimits::kMaxTimingAlternativesPerTake (ShadowState.h)
        while (take.timingAlternatives.size() > kMaxAlternatives) take.timingAlternatives.erase(take.timingAlternatives.begin());
    }

    /** Mint an id once; on redo hand back the same one. */
    std::string mintOnce(std::string& slot, ProjectState& project) {
        if (slot.empty()) {
            slot = "anc_" + std::to_string(project.nextTimingAnchorId++);
            mMintedThisRun.push_back(&slot);
        }
        return slot;
    }

    /** Start a map on an untouched take: its two pinned edges, and its recording's identity. */
    bool startMapIfEmpty(TimingMap& map, const Take& take, const TimingRegionFrame& frame,
                         ProjectState& project, std::string& outReason) {
        if (!map.anchors.empty()) return true;
        if (frame.looping) {
            outReason = validateTimingMap(TimingMap{0, 0, 0.0, timingEdgeAnchors(frame)}, frame, project.tempoMap, project.bpm).reason;
            return false;
        }
        if (!mIdentity.ok) mIdentity = readTimingSourceIdentity(take.fileReference, project);
        if (!mIdentity.ok) { outReason = mIdentity.reason; return false; }
        if (frame.sourceEndSeconds * mIdentity.sampleRate > static_cast<double>(mIdentity.lengthSamples) + 1.0) {
            outReason = "This region reaches past the end of its recording, so its edges cannot be anchored.";
            return false;
        }
        map.sourceLengthSamples = mIdentity.lengthSamples;
        map.sourceSampleRate = mIdentity.sampleRate;
        map.anchors = captureTimingAnchors(take, frame);
        map.anchors.front().id = mintOnce(mStartEdgeId, project);
        map.anchors.back().id = mintOnce(mEndEdgeId, project);
        return true;
    }

    /** Refuse edits to the edges by name: they are the region's own shape. */
    static bool isEdge(const TimingMap& map, int index) {
        return index == 0 || index + 1 == static_cast<int>(map.anchors.size());
    }

    bool fail(std::string message) { mErrorMsg = std::move(message); return false; }

    std::string mRegionId;
    std::string mTakeId;

private:
    Take* resolveTake(Region& region) {
        if (region.takes.empty()) {
            // The same migration deserializeRegion performs on load, so a region made
            // in this session and one read from a file hold their map in the same place.
            Take initial;
            initial.takeId = region.id + "_take_1";
            initial.label = "Take 1";
            initial.source = region.isGenerated ? TakeSource::Generated : TakeSource::Recorded;
            initial.fileReference = region.fileReference;
            region.takes.push_back(initial);
            region.activeTakeId = initial.takeId;
        }
        const std::string wanted = mTakeId.empty() ? region.activeTakeId : mTakeId;
        for (auto& t : region.takes) if (t.takeId == wanted) return &t;
        return nullptr;
    }

    /** A refusal changes NOTHING: not the take stack, and not the id counter -- an id
        minted for an anchor that was then refused is handed back and forgotten. */
    bool restoreAndFail(ProjectState& project, Region& region, std::string message) {
        region.takes = mBeforeTakes;
        region.activeTakeId = mBeforeActiveTakeId;
        project.nextTimingAnchorId = mBeforeAnchorCounter;
        for (auto* slot : mMintedThisRun) slot->clear();
        mMintedThisRun.clear();
        return fail(std::move(message));
    }

    /** Steps 3-4 of the file header: check the edited copy in the frame it produces --
        the region's length follows the map's end edge -- and only then install both. */
    bool installIfValid(ProjectState& project, Region& region, Take& take, Take edited, const TimingRegionFrame& frame) {
        const TimingRegionFrame after = timingFrameAfterEdit(frame, take.timingMap, edited.timingMap, region, project);
        if (auto refusal = timingLengthChangeRefusal(region, take, after.lengthBeats); !refusal.empty()) {
            return restoreAndFail(project, region, refusal);
        }
        if (auto check = validateTimingMap(edited.timingMap, after, project.tempoMap, project.bpm); !check.ok) {
            return restoreAndFail(project, region, check.reason);
        }
        if (!(after.lengthBeats > 0.0)) return restoreAndFail(project, region, "This edit would leave the region with no length.");
        if (auto check = validateProposal(edited, frame, region, project); !check.ok) return restoreAndFail(project, region, check.reason);
        if (!sameAnchors(edited.timingMap, take.timingMap)) edited.timingMap.revision = take.timingMap.revision + 1;
        take = std::move(edited);
        region.lengthBeats = after.lengthBeats;
        return true;
    }

    /** A proposal is checked in the frame IT would give the region, like any map. */
    static TimingCheck validateProposal(const Take& t, const TimingRegionFrame& frame, const Region& region, const ProjectState& project) {
        if (!t.proposedTimingMap.isActive()) return {};
        const TimingRegionFrame f = timingFrameAfterEdit(frame, TimingMap{}, t.proposedTimingMap, region, project);
        return validateTimingMap(t.proposedTimingMap, f, project.tempoMap, project.bpm);
    }

    static bool sameAnchors(const TimingMap& a, const TimingMap& b) {
        if (a.anchors.size() != b.anchors.size()) return false;
        for (size_t i = 0; i < a.anchors.size(); ++i) {
            const auto& x = a.anchors[i];
            const auto& y = b.anchors[i];
            if (x.id != y.id || x.sourceSeconds != y.sourceSeconds || x.targetOffsetBeats != y.targetOffsetBeats || x.pinned != y.pinned) return false;
        }
        return true;
    }

    std::vector<Take> mBeforeTakes;
    std::string mBeforeActiveTakeId;
    double mBeforeLengthBeats{0.0};
    int mBeforeAnchorCounter{1};
    std::vector<std::string*> mMintedThisRun;
    TimingSourceIdentity mIdentity;
    std::string mStartEdgeId, mEndEdgeId;
};

/** Pin a moment of the recording (seconds into the file) to a project beat. */
class AddTimingAnchorCommand : public TimingMapEditCommand {
public:
    AddTimingAnchorCommand(std::string regionId, std::string takeId, double sourceSeconds,
                           double targetBeat, bool pinned = false)
        : TimingMapEditCommand(std::move(regionId), std::move(takeId)),
          mSourceSeconds(sourceSeconds), mTargetBeat(targetBeat), mPinned(pinned) {}

    std::string getName() const override { return "Add Timing Anchor"; }
    std::string getCreatedId() const override { return mAnchorId; }

protected:
    bool applyEdit(TimingMap& map, const Take& take, const TimingRegionFrame& frame,
                   ProjectState& project, std::string& outReason) override {
        if (!std::isfinite(mSourceSeconds) || !std::isfinite(mTargetBeat)) {
            outReason = "A timing anchor needs finite numbers for its recording time and its beat.";
            return false;
        }
        if (!startMapIfEmpty(map, take, frame, project, outReason)) return false;
        if (mSourceSeconds <= frame.sourceStartSeconds || mSourceSeconds >= frame.sourceEndSeconds) {
            outReason = "Recording time " + TimingDetail::fmt(mSourceSeconds) + " s is not inside this region, which shows "
                        + TimingDetail::fmt(frame.sourceStartSeconds) + " s to " + TimingDetail::fmt(frame.sourceEndSeconds) + " s.";
            return false;
        }
        // Adding an anchor away from where it sounds follows the rule a drag does, never a
        // second, private one (TimingMap.h, insertTimingAnchorAt).
        insertTimingAnchorAt(map, {mintOnce(mAnchorId, project), mSourceSeconds, 0.0, mPinned}, mTargetBeat - frame.startBeat);
        return true;
    }

private:
    double mSourceSeconds, mTargetBeat;
    bool mPinned;
    std::string mAnchorId;
};

/** Move an anchor to a new project beat. The recording moment it holds stays the same.
    The anchor after it stays put; if that is the region's unpinned end, the end moves
    with it and the region's length changes (TimingMap.h, moveTimingAnchorOffset). */
class MoveTimingAnchorCommand : public TimingMapEditCommand {
public:
    MoveTimingAnchorCommand(std::string regionId, std::string takeId, std::string anchorId, double targetBeat)
        : TimingMapEditCommand(std::move(regionId), std::move(takeId)),
          mAnchorId(std::move(anchorId)), mTargetBeat(targetBeat) {}

    std::string getName() const override { return "Move Timing Anchor"; }

protected:
    bool applyEdit(TimingMap& map, const Take&, const TimingRegionFrame& frame,
                   ProjectState&, std::string& outReason) override {
        const int index = findTimingAnchor(map, mAnchorId);
        if (index < 0) { outReason = "Timing anchor '" + mAnchorId + "' does not exist on this take."; return false; }
        if (index == 0) { outReason = kStartRefusal; return false; }
        if (!std::isfinite(mTargetBeat)) { outReason = "A timing anchor's beat must be a finite number."; return false; }
        moveTimingAnchorOffset(map, static_cast<size_t>(index), mTargetBeat - frame.startBeat);
        return true;
    }

private:
    static constexpr const char* kStartRefusal =
        "The first timing anchor is the region's start; a timing edit does not move it. Move the region instead.";
    std::string mAnchorId;
    double mTargetBeat;
};

/** Remove an anchor; the audio between its neighbours is stretched evenly again. */
class RemoveTimingAnchorCommand : public TimingMapEditCommand {
public:
    RemoveTimingAnchorCommand(std::string regionId, std::string takeId, std::string anchorId)
        : TimingMapEditCommand(std::move(regionId), std::move(takeId)), mAnchorId(std::move(anchorId)) {}

    std::string getName() const override { return "Remove Timing Anchor"; }

protected:
    bool applyEdit(TimingMap& map, const Take&, const TimingRegionFrame&, ProjectState&, std::string& outReason) override {
        const int index = findTimingAnchor(map, mAnchorId);
        if (index < 0) { outReason = "Timing anchor '" + mAnchorId + "' does not exist on this take."; return false; }
        if (isEdge(map, index)) {
            outReason = "The first and last timing anchors are this region's own edges and cannot be removed; "
                        "reset the take's timing to remove every edit.";
            return false;
        }
        map.anchors.erase(map.anchors.begin() + index);
        return true;
    }

private:
    std::string mAnchorId;
};

/** Pin or unpin an anchor. A pinned anchor stays at its beat: quantize leaves it alone,
    and slowing a part before it does not push it later. Pinning the region's END keeps
    the region's length -- what comes after an edit is squeezed to fit instead. The
    START is always pinned. */
class SetTimingAnchorPinnedCommand : public TimingMapEditCommand {
public:
    SetTimingAnchorPinnedCommand(std::string regionId, std::string takeId, std::string anchorId, bool pinned)
        : TimingMapEditCommand(std::move(regionId), std::move(takeId)), mAnchorId(std::move(anchorId)), mPinned(pinned) {}

    std::string getName() const override { return mPinned ? "Pin Timing Anchor" : "Unpin Timing Anchor"; }
    bool affectsTracks() const override { return false; } // a pin changes no sound

protected:
    bool applyEdit(TimingMap& map, const Take&, const TimingRegionFrame&, ProjectState&, std::string& outReason) override {
        const int index = findTimingAnchor(map, mAnchorId);
        if (index < 0) { outReason = "Timing anchor '" + mAnchorId + "' does not exist on this take."; return false; }
        if (index == 0 && !mPinned) { outReason = "A region's start is always pinned."; return false; }
        map.anchors[static_cast<size_t>(index)].pinned = mPinned;
        return true;
    }

private:
    std::string mAnchorId;
    bool mPinned;
};

/**
 * Slow down or speed up ONE PART of a take -- Sowily's Suno case, 2026-09-13: a song
 * rushes one section, and he wants that section slower and the rest left alone.
 *
 * The part runs from `startBeat` to `endBeat` (project beats, where they sound now).
 * Anchors are placed at both ends where the audio sounds (or an existing anchor within
 * 10 ms of recording is used), then the part plays at `speed` times its current speed
 * and everything after it moves to make room (TimingMap.h, scaleTimingSpan). One undo
 * step. Refused by name: a speed outside 0.5-2 per press, a part with a pinned anchor
 * inside it or pinned at its end, a part outside the region.
 */
class SetTimingPartSpeedCommand : public TimingMapEditCommand {
public:
    SetTimingPartSpeedCommand(std::string regionId, std::string takeId, double startBeat, double endBeat, double speed)
        : TimingMapEditCommand(std::move(regionId), std::move(takeId)),
          mStartBeat(startBeat), mEndBeat(endBeat), mSpeed(speed) {}

    std::string getName() const override { return mSpeed < 1.0 ? "Slow Down Part" : "Speed Up Part"; }

protected:
    bool applyEdit(TimingMap& map, const Take& take, const TimingRegionFrame& frame,
                   ProjectState& project, std::string& outReason) override {
        if (!checkRequest(frame, outReason)) return false;
        if (!startMapIfEmpty(map, take, frame, project, outReason)) return false;
        const int ia = anchorAtOffset(map, mStartBeat - frame.startBeat, mStartId, project);
        const int ib = anchorAtOffset(map, mEndBeat - frame.startBeat, mEndId, project);
        if (ib <= ia) { outReason = "This part is too short to change: its ends are less than 10 ms of recording apart."; return false; }
        for (int k = ia + 1; k <= ib; ++k) {
            if (!map.anchors[static_cast<size_t>(k)].pinned) continue;
            outReason = "Anchor '" + map.anchors[static_cast<size_t>(k)].id + "' inside this part is pinned, so the part "
                        "cannot change length. Unpin it first.";
            return false;
        }
        scaleTimingSpan(map, static_cast<size_t>(ia), static_cast<size_t>(ib), mSpeed);
        return true;
    }

private:
    bool checkRequest(const TimingRegionFrame& frame, std::string& outReason) const {
        if (!std::isfinite(mStartBeat) || !std::isfinite(mEndBeat) || !std::isfinite(mSpeed)) {
            outReason = "A part's start, end and speed must be finite numbers.";
        } else if (mSpeed < kTimingMinLocalRatio || mSpeed > kTimingMaxLocalRatio) {
            outReason = "A part's speed can change by 0.5x to 2x at a time; " + TimingDetail::fmt(mSpeed) + "x was asked.";
        } else if (mStartBeat < frame.startBeat - kTimingEdgeTolerance || mEndBeat > frame.startBeat + frame.lengthBeats + kTimingEdgeTolerance
                   || mEndBeat <= mStartBeat) {
            outReason = "The part from beat " + TimingDetail::fmt(mStartBeat) + " to " + TimingDetail::fmt(mEndBeat)
                        + " is not inside this region, which runs from beat " + TimingDetail::fmt(frame.startBeat) + " to "
                        + TimingDetail::fmt(frame.startBeat + frame.lengthBeats) + ".";
        }
        return outReason.empty();
    }

    /** The anchor at this beat offset: an existing one within 10 ms of recording, or a new
        unpinned one placed where that moment sounds now (which changes no sound). */
    int anchorAtOffset(TimingMap& map, double offset, std::string& idSlot, ProjectState& project) {
        const double source = TimingDetail::sourceSecondsForOffset(map, offset);
        for (size_t i = 0; i < map.anchors.size(); ++i) {
            if (std::abs(map.anchors[i].sourceSeconds - source) < kTimingMinSourceSpanSeconds) return static_cast<int>(i);
        }
        return static_cast<int>(insertTimingAnchorAt(map, {mintOnce(idSlot, project), source, 0.0, false}, offset));
    }

    double mStartBeat, mEndBeat, mSpeed;
    std::string mStartId, mEndId;
};

/** Remove every timing edit from a take: it plays exactly as recorded again. */
class ResetTimingCommand : public TimingMapEditCommand {
public:
    ResetTimingCommand(std::string regionId, std::string takeId)
        : TimingMapEditCommand(std::move(regionId), std::move(takeId)) {}

    std::string getName() const override { return "Reset Timing"; }

protected:
    bool applyEdit(TimingMap& map, const Take&, const TimingRegionFrame&, ProjectState&, std::string& outReason) override {
        if (map.anchors.empty()) {
            outReason = "This take has no timing edits to reset.";
            return false;
        }
        map.anchors.clear();
        map.sourceLengthSamples = 0;
        map.sourceSampleRate = 0.0;
        return true;
    }

    /** Stage 3: the edits are set aside, not thrown away -- Restore brings them back. */
    bool applyTakeEdit(Take& edited, const Take& original, const TimingRegionFrame& frame,
                       ProjectState& project, std::string& outReason) override {
        if (!applyEdit(edited.timingMap, original, frame, project, outReason)) return false;
        setAsideTimingMap(edited, original.timingMap);
        clearTimingProposal(edited);
        edited.timingListen = TimingListen::Edited;
        return true;
    }
};

/** How a grid is said to a person: "1/4-beat grid". One wording (Rule 21). */
inline std::string timingGridName(double stepBeats) {
    const double inverse = 1.0 / stepBeats;
    if (std::abs(stepBeats - 1.0) < 1e-9) return "1-beat grid";
    if (std::abs(inverse - std::round(inverse)) < 1e-6) return "1/" + std::to_string(std::llround(inverse)) + "-beat grid";
    return TimingDetail::fmt(stepBeats) + "-beat grid";
}

/** The sentence a proposal carries: what made it and what it moves (Rule 21 -- the
    editor shows it, the agent's list_timing_anchors returns it). */
inline std::string timingQuantizeDescription(const std::string& toward, double strength, double swing, const TimingQuantizePlan& plan) {
    char head[160];
    std::snprintf(head, sizeof(head), "Quantize toward the %s at %.0f%% strength, swing %.0f%%: %zu anchor%s move%s",
                  toward.c_str(), strength * 100.0, swing * 100.0, plan.movedIds.size(),
                  plan.movedIds.size() == 1 ? "" : "s", plan.movedIds.size() == 1 ? "s" : "");
    std::string text = head;
    if (!plan.pinnedIds.empty()) {
        text += "; pinned, left in place:";
        for (const auto& id : plan.pinnedIds) text += " " + id;
    }
    return text + ".";
}

/**
 * Propose a quantize: the chosen anchors (none named = all but the edges) travel
 * `strength` of the way toward the nearest line of the grid. Nothing is kept yet --
 * the take holds the proposal and starts PLAYING it, so it can be heard against the
 * original and the kept edits (spec §3.1: "default is a preview"). Accept keeps it.
 * A proposal whose anchors would land out of order is refused whole, by name.
 */
class ProposeTimingQuantizeCommand : public TimingMapEditCommand {
public:
    ProposeTimingQuantizeCommand(std::string regionId, std::string takeId, std::vector<std::string> anchorIds,
                                 TimingGrid grid, double strength)
        : TimingMapEditCommand(std::move(regionId), std::move(takeId)),
          mIds(std::move(anchorIds)), mGrid(grid), mStrength(strength) {}

    std::string getName() const override { return "Propose Quantize"; }

protected:
    bool applyEdit(TimingMap&, const Take&, const TimingRegionFrame&, ProjectState&, std::string&) override { return true; }

    bool applyTakeEdit(Take& edited, const Take&, const TimingRegionFrame& frame, ProjectState&, std::string& outReason) override {
        outReason = TimingQuantizeDetail::checkNumbers(mGrid.stepBeats, mGrid.swing, mStrength);
        if (!outReason.empty()) return false;
        const TimingGrid grid = mGrid;
        const auto plan = planTimingQuantize(edited.timingMap, frame.startBeat, mIds, mStrength,
                                             [&grid](double beat) { return timingGridLineNear(beat, grid); });
        if (!plan.refusal.empty()) { outReason = plan.refusal; return false; }
        edited.proposedTimingMap = plan.proposed;
        edited.timingProposalDescription = timingQuantizeDescription(timingGridName(mGrid.stepBeats), mStrength, mGrid.swing, plan);
        edited.timingListen = TimingListen::Proposed;
        return true;
    }

    std::vector<std::string> mIds;
    TimingGrid mGrid;
    double mStrength;
};

/**
 * The onsets a groove is taken from, in project beats inside [startBeat, endBeat):
 * a MIDI region's note starts, or -- for an audio region, which has no notes -- the
 * recording moments given (normally its clear transients), placed where they SOUND
 * through that take's timing edits. False with a reason when there is nothing to read.
 */
inline bool timingGrooveOnsets(const ProjectState& project, const Region& ref, double startBeat, double endBeat,
                               const std::vector<double>& audioSourceSeconds, std::vector<double>& out, std::string& reason) {
    auto keep = [&](double beat) { if (beat >= startBeat && beat < endBeat) out.push_back(beat); };
    if (ref.type == RegionType::Midi) {
        for (const auto& n : ref.midiNotes) keep(ref.startBeat + n.startBeat);
    } else {
        if (audioSourceSeconds.empty()) { reason = "An audio track's groove is read from its transients; detect them first."; return false; }
        const Take* take = nullptr;
        for (const auto& t : ref.takes) if (t.takeId == ref.activeTakeId) take = &t;
        const TimingRegionFrame f = take ? timingFrameForTake(ref, *take, project) : timingFrameForRegion(ref, project);
        TimingMap map = take ? take->timingMap : TimingMap{};
        if (!map.isActive()) map.anchors = take ? captureTimingAnchors(*take, f) : timingEdgeAnchors(f);
        for (double s : audioSourceSeconds) {
            const double off = timingOffsetBeatsForSource(map, s);
            if (std::isfinite(off)) keep(f.startBeat + off);
        }
    }
    std::sort(out.begin(), out.end());
    if (out.size() < 2) {
        reason = "Only " + std::to_string(out.size()) + " onset" + (out.size() == 1 ? " lies" : "s lie")
                 + " in that range; a groove needs at least two to say anything about feel.";
        return false;
    }
    return true;
}

/**
 * Keep a groove taken from part of another track (spec §3.3): how early or late its
 * onsets sat against a grid, per position in the bar. Reads the reference; never
 * changes it. Creates `grv_N`; one undo step.
 */
class CreateTimingGrooveCommand : public DescriptiveCommand {
public:
    CreateTimingGrooveCommand(std::string regionId, double startBeat, double endBeat, double stepBeats,
                              std::vector<double> audioSourceSeconds = {})
        : mRegionId(std::move(regionId)), mStart(startBeat), mEnd(endBeat), mStep(stepBeats), mSources(std::move(audioSourceSeconds)) {}

    std::string getName() const override { return "Take Groove"; }
    std::string getCreatedId() const override { return mGrooveId; }
    bool affectsTracks() const override { return false; } // a groove plays nothing until it is applied
    bool affectsMidiNotes() const override { return false; }

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) { mErrorMsg = "Region with ID '" + mRegionId + "' does not exist."; return false; }
        if (!(mStep > 0.0) || !std::isfinite(mStart) || !std::isfinite(mEnd) || mEnd <= mStart) {
            mErrorMsg = "A groove needs a range that ends after it starts and a grid step longer than zero beats.";
            return false;
        }
        std::vector<double> onsets;
        if (!timingGrooveOnsets(project, *region, mStart, mEnd, mSources, onsets, mErrorMsg)) return false;
        mBeforeCounter = project.nextTimingGrooveId;
        // Minted once; a redo hands back the same id and still moves the counter past it.
        if (mGrooveId.empty()) mIdNumber = project.nextTimingGrooveId;
        mGrooveId = "grv_" + std::to_string(mIdNumber);
        project.nextTimingGrooveId = std::max(project.nextTimingGrooveId, mIdNumber + 1);
        project.timingGrooves.push_back(makeGroove(project, *track, onsets));
        return true;
    }

    bool undo(ProjectState& project) override {
        auto& g = project.timingGrooves;
        g.erase(std::remove_if(g.begin(), g.end(), [&](const TimingGroove& x) { return x.id == mGrooveId; }), g.end());
        project.nextTimingGrooveId = mBeforeCounter;
        return true;
    }

private:
    TimingGroove makeGroove(const ProjectState& project, const Track& track, const std::vector<double>& onsets) const {
        const BarPosition pos = project.timeSignatureMap.barAtBeat(mStart, project.timeSignatureNumerator, project.timeSignatureDenominator);
        const double barBeats = project.timeSignatureMap.beatForBar(pos.bar + 1, project.timeSignatureNumerator, project.timeSignatureDenominator)
                                - project.timeSignatureMap.beatForBar(pos.bar, project.timeSignatureNumerator, project.timeSignatureDenominator);
        const int cycle = std::max(1, static_cast<int>(std::llround(barBeats / mStep)));
        TimingGroove g;
        g.id = mGrooveId;
        g.name = track.name + ", beats " + TimingDetail::fmt(mStart) + " to " + TimingDetail::fmt(mEnd);
        g.sourceTrackId = track.id;
        g.sourceRegionId = mRegionId;
        g.startBeat = mStart;
        g.endBeat = mEnd;
        g.onsetCount = static_cast<int>(onsets.size());
        g.shape = extractTimingGroove(onsets, mStep, cycle);
        return g;
    }

    std::string mRegionId;
    double mStart, mEnd, mStep;
    std::vector<double> mSources;
    std::string mGrooveId;
    int mIdNumber{0};
    int mBeforeCounter{1};
};

/** Propose moving a take's anchors toward a kept groove (grid line + that position's
    push or drag), exactly as a grid quantize is proposed: heard first, kept by Accept.
    The reference track is only read. */
class ProposeTimingGrooveCommand : public ProposeTimingQuantizeCommand {
public:
    ProposeTimingGrooveCommand(std::string regionId, std::string takeId, std::vector<std::string> anchorIds,
                               std::string grooveId, double strength)
        : ProposeTimingQuantizeCommand(std::move(regionId), std::move(takeId), std::move(anchorIds), TimingGrid{}, strength),
          mGrooveId(std::move(grooveId)) {}

    std::string getName() const override { return "Propose Groove"; }

protected:
    bool applyTakeEdit(Take& edited, const Take&, const TimingRegionFrame& frame, ProjectState& project, std::string& outReason) override {
        const TimingGroove* groove = nullptr;
        for (const auto& g : project.timingGrooves) if (g.id == mGrooveId) groove = &g;
        if (groove == nullptr) { outReason = "Groove '" + mGrooveId + "' does not exist in this project."; return false; }
        outReason = TimingQuantizeDetail::checkNumbers(groove->shape.stepBeats, 0.0, mStrength);
        if (!outReason.empty()) return false;
        const TimingGrooveShape shape = groove->shape;
        const auto plan = planTimingQuantize(edited.timingMap, frame.startBeat, mIds, mStrength,
                                             [&shape](double beat) { return timingGrooveLineNear(beat, shape); });
        if (!plan.refusal.empty()) { outReason = plan.refusal; return false; }
        edited.proposedTimingMap = plan.proposed;
        edited.timingProposalDescription = timingQuantizeDescription("groove from " + groove->name + " (" + std::to_string(groove->onsetCount)
                                                                     + " onsets)", mStrength, 0.0, plan)
                                           + " Applied to this take from beat " + TimingDetail::fmt(frame.startBeat) + " to "
                                           + TimingDetail::fmt(frame.startBeat + frame.lengthBeats) + ".";
        edited.timingListen = TimingListen::Proposed;
        return true;
    }

private:
    std::string mGrooveId;
};

/** Choose which version of a take plays: its kept edits, the recording as recorded, or
    the proposal waiting to be accepted -- the A/B of spec §3.4. The choice is saved. */
class SetTimingListenCommand : public TimingMapEditCommand {
public:
    SetTimingListenCommand(std::string regionId, std::string takeId, TimingListen listen)
        : TimingMapEditCommand(std::move(regionId), std::move(takeId)), mListen(listen) {}

    std::string getName() const override { return std::string("Listen to ") + timingListenName(mListen) + " timing"; }

protected:
    bool applyEdit(TimingMap&, const Take&, const TimingRegionFrame&, ProjectState&, std::string&) override { return true; }

    bool applyTakeEdit(Take& edited, const Take&, const TimingRegionFrame&, ProjectState&, std::string& outReason) override {
        if (mListen == TimingListen::Proposed && !edited.proposedTimingMap.isActive()) {
            outReason = "There is no proposal to listen to. Propose a quantize first.";
            return false;
        }
        if (mListen != TimingListen::Proposed && !edited.timingMap.isActive() && !edited.proposedTimingMap.isActive()) {
            outReason = "This take has no timing edits, so it already plays exactly as recorded.";
            return false;
        }
        edited.timingListen = mListen;
        return true;
    }

private:
    TimingListen mListen;
};

/** Keep the proposal: it becomes the take's timing edits, in ONE undo step. The edits it
    replaces are set aside among the take's earlier edits, never lost. */
class AcceptTimingProposalCommand : public TimingMapEditCommand {
public:
    using TimingMapEditCommand::TimingMapEditCommand;
    std::string getName() const override { return "Accept Quantize"; }

protected:
    bool applyEdit(TimingMap&, const Take&, const TimingRegionFrame&, ProjectState&, std::string&) override { return true; }

    bool applyTakeEdit(Take& edited, const Take& original, const TimingRegionFrame&, ProjectState&, std::string& outReason) override {
        if (!edited.proposedTimingMap.isActive()) { outReason = "There is no proposal to accept."; return false; }
        const TimingMap proposal = edited.proposedTimingMap;
        setAsideTimingMap(edited, original.timingMap);
        edited.timingMap = proposal;
        clearTimingProposal(edited);
        edited.timingListen = TimingListen::Edited;
        return true;
    }
};

/** Throw the proposal away; the kept edits play again. */
class DiscardTimingProposalCommand : public TimingMapEditCommand {
public:
    using TimingMapEditCommand::TimingMapEditCommand;
    std::string getName() const override { return "Discard Quantize"; }

protected:
    bool applyEdit(TimingMap&, const Take&, const TimingRegionFrame&, ProjectState&, std::string&) override { return true; }

    bool applyTakeEdit(Take& edited, const Take&, const TimingRegionFrame&, ProjectState&, std::string& outReason) override {
        if (!edited.proposedTimingMap.isActive()) { outReason = "There is no proposal to discard."; return false; }
        clearTimingProposal(edited);
        edited.timingListen = TimingListen::Edited;
        return true;
    }
};

/** Bring back earlier edits (index 0 = oldest kept). The edits in place now take their
    slot, so restoring twice gets back to where it started. */
class RestoreTimingAlternativeCommand : public TimingMapEditCommand {
public:
    RestoreTimingAlternativeCommand(std::string regionId, std::string takeId, int index)
        : TimingMapEditCommand(std::move(regionId), std::move(takeId)), mIndex(index) {}

    std::string getName() const override { return "Restore Earlier Timing"; }

protected:
    bool applyEdit(TimingMap&, const Take&, const TimingRegionFrame&, ProjectState&, std::string&) override { return true; }

    bool applyTakeEdit(Take& edited, const Take&, const TimingRegionFrame&, ProjectState&, std::string& outReason) override {
        if (mIndex < 0 || mIndex >= static_cast<int>(edited.timingAlternatives.size())) {
            outReason = "This take keeps " + std::to_string(edited.timingAlternatives.size()) + " earlier timing edits; there is no number "
                        + std::to_string(mIndex) + ".";
            return false;
        }
        const auto slot = edited.timingAlternatives.begin() + mIndex;
        const TimingMap restored = *slot;
        if (edited.timingMap.isActive()) *slot = edited.timingMap;
        else edited.timingAlternatives.erase(slot);
        edited.timingMap = restored;
        clearTimingProposal(edited);
        edited.timingListen = TimingListen::Edited;
        return true;
    }

private:
    int mIndex;
};

/**
 * Anchor several moments of the recording WHERE THEY SOUND NOW -- typically the clear
 * transients the detector found -- so they can be quantized. Changes no sound. A moment
 * within 10 ms of an existing anchor is skipped (it already has one). One undo step.
 * Detection never does this by itself (stage 2); a person's button or an agent's call does.
 */
class AddTimingAnchorsInPlaceCommand : public TimingMapEditCommand {
public:
    AddTimingAnchorsInPlaceCommand(std::string regionId, std::string takeId, std::vector<double> sourceSeconds)
        : TimingMapEditCommand(std::move(regionId), std::move(takeId)), mSources(std::move(sourceSeconds)),
          mIds(mSources.size()) {}

    std::string getName() const override { return "Anchor Notes Where They Sound"; }
    std::string getCreatedId() const override { return std::to_string(mAdded); }

protected:
    bool applyEdit(TimingMap& map, const Take& take, const TimingRegionFrame& frame,
                   ProjectState& project, std::string& outReason) override {
        if (mSources.empty()) { outReason = "No recording moments were given to anchor."; return false; }
        if (!startMapIfEmpty(map, take, frame, project, outReason)) return false;
        mAdded = 0;
        for (size_t i = 0; i < mSources.size(); ++i) {
            const double s = mSources[i];
            if (!std::isfinite(s) || s <= frame.sourceStartSeconds || s >= frame.sourceEndSeconds) continue;
            const bool taken = std::any_of(map.anchors.begin(), map.anchors.end(),
                                           [s](const TimingAnchor& a) { return std::abs(a.sourceSeconds - s) < kTimingMinSourceSpanSeconds; });
            if (taken) continue;
            insertTimingAnchorAt(map, {mintOnce(mIds[i], project), s, 0.0, false}, timingOffsetBeatsForSource(map, s));
            ++mAdded;
        }
        if (mAdded == 0) outReason = "Every moment given already has an anchor, or lies outside this region.";
        return mAdded > 0;
    }

private:
    std::vector<double> mSources;
    std::vector<std::string> mIds;   // sized once, so the addresses mintOnce keeps stay valid
    int mAdded{0};
};

/** What a take's timing edits are, and whether they are playing -- the one
    description every surface reads (Rule 21): the MCP tool now, the editor pane in
    stage 2. Read-only: no undo entry, no dirty flag. */
struct TimingReport {
    bool ok{false};
    std::string error;
    juce::var json;
};

inline const char* timingStatusLabel(StretchStatus status) {
    switch (status) {
        case StretchStatus::Pending: return "preparing";
        case StretchStatus::Ready: return "playing";
        case StretchStatus::Failed: return "refused";
        default: return "none";
    }
}

/** The short tag a region's label carries while its playing take has timing edits,
    so a person can SEE that the take is not playing as recorded -- and whether the
    edit is still being prepared or was refused. "" when there are no edits. */
inline std::string timingBadgeText(bool hasTimingEdits, StretchStatus status) {
    if (!hasTimingEdits) return {};
    if (status == StretchStatus::Pending) return "[timing: preparing]";
    if (status == StretchStatus::Failed) return "[timing: refused]";
    return "[timing edited]";
}

/** A project beat as a musician reads it: "bar 3, beat 2.50" (beats counted from 1),
    through the time-signature map so a 3/4 or 6/8 bar is counted correctly. */
inline std::string timingBarBeatText(const ProjectState& project, double beat) {
    const BarPosition pos = project.timeSignatureMap.barAtBeat(beat, project.timeSignatureNumerator,
                                                               project.timeSignatureDenominator);
    char buf[64];
    std::snprintf(buf, sizeof(buf), "bar %d, beat %.2f", pos.bar, pos.beatInBar + 1.0);
    return buf;
}

/** The one readout of an anchor (Rule 21): the Timing editor shows it and the agent's
    list_timing_anchors returns it. Source time and target beat, side by side. */
inline std::string timingAnchorReadout(const ProjectState& project, const TimingMap& map, size_t i, double startBeat) {
    const auto& a = map.anchors[i];
    const bool start = i == 0;
    const bool end = i + 1 == map.anchors.size();
    char nums[96];
    std::snprintf(nums, sizeof(nums), "recording %.3f s -> project beat %.3f (", a.sourceSeconds, startBeat + a.targetOffsetBeats);
    const char* role = start ? "Region start " : (end ? "Region end " : "Anchor ");
    const char* note = start ? ", fixed"
                     : end ? (a.pinned ? ", pinned: the region keeps its length" : ", moves when the audio before it is slowed or sped up")
                           : (a.pinned ? ", pinned" : "");
    return std::string(role) + a.id + ": " + nums + timingBarBeatText(project, startBeat + a.targetOffsetBeats) + ")" + note;
}

/** The one sentence about a selected part (Rule 21): the Timing editor shows it and the
    agent's set_timing_part_speed returns it. Where the part sounds, and how fast it plays. */
inline std::string timingPartReadout(const ProjectState& project, const TimingMap& map, const TimingRegionFrame& f,
                                     double a, double b) {
    char buf[200];
    std::snprintf(buf, sizeof(buf), "Selected part: project beat %.3f to %.3f (%s to %s), ", f.startBeat + a, f.startBeat + b,
                  timingBarBeatText(project, f.startBeat + a).c_str(), timingBarBeatText(project, f.startBeat + b).c_str());
    const double speed = timingPartSpeed(map, f, a, b, project.tempoMap, project.bpm);
    char pct[120];
    if (std::isfinite(speed)) std::snprintf(pct, sizeof(pct), "playing at %.0f%% of the recording's speed.", speed * 100.0);
    else std::snprintf(pct, sizeof(pct), "playing as recorded.");
    return std::string(buf) + pct;
}

inline juce::var describeTimingAnchor(const ProjectState& project, const TimingMap& map, size_t i, double startBeat) {
    const auto& a = map.anchors[i];
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("id", juce::String(a.id));
    o->setProperty("source_seconds", a.sourceSeconds);
    o->setProperty("target_beat", startBeat + a.targetOffsetBeats);
    o->setProperty("pinned", a.pinned);
    o->setProperty("is_region_edge", i == 0 || i + 1 == map.anchors.size());
    o->setProperty("readout", juce::String(timingAnchorReadout(project, map, i, startBeat)));
    return juce::var(o.get());
}

/** Which recording, and which part of it, a take's timing editor works on --
    resolved once so the editor and the agent's detect_transients agree. */
struct TimingEditorTarget {
    bool ok{false};
    std::string error;
    std::string trackId;
    std::string regionId;
    std::string regionName;
    std::string takeId;
    std::string takeLabel;
    std::string filePath; // absolute
    TimingRegionFrame frame;
};

inline TimingEditorTarget resolveTimingEditorTarget(const ProjectState& project, const std::string& regionId,
                                                    const std::string& takeId) {
    TimingEditorTarget t;
    for (const auto& track : project.tracks) for (const auto& region : track.regions) {
        if (region.id != regionId) continue;
        if (region.type != RegionType::Audio) { t.error = "Timing edits apply to audio regions only."; return t; }
        const std::string wanted = takeId.empty() ? region.activeTakeId : takeId;
        const Take* take = nullptr;
        for (const auto& tk : region.takes) if (tk.takeId == wanted) take = &tk;
        if (take == nullptr && !region.takes.empty()) { t.error = "Take '" + wanted + "' does not exist in region '" + regionId + "'."; return t; }
        const std::string file = take ? take->fileReference : region.fileReference;
        if (file.empty()) { t.error = "This region has no recording to work on."; return t; }
        t.trackId = track.id; t.regionId = region.id; t.regionName = region.name;
        t.takeId = take ? take->takeId : std::string(); t.takeLabel = take ? take->label : std::string("Take 1");
        t.filePath = resolveAssetPath(file, project).getFullPathName().toStdString();
        t.frame = take ? timingFrameForTake(region, *take, project) : timingFrameForRegion(region, project);
        t.ok = true;
        return t;
    }
    t.error = "Region with ID '" + regionId + "' does not exist.";
    return t;
}

/** Which version plays, said for a person -- the editor's line and the agent's `listen_sentence` (Rule 21). */
inline std::string timingVersionSentence(const Take& take) {
    const std::string earlier = take.timingAlternatives.empty() ? std::string()
        : " " + std::to_string(take.timingAlternatives.size()) + " earlier version" + (take.timingAlternatives.size() == 1 ? "" : "s") + " kept.";
    if (take.proposedTimingMap.isActive()) {
        const char* playing = take.timingListen == TimingListen::Proposed ? "Playing the PROPOSAL"
                            : (take.timingListen == TimingListen::Original ? "Playing the ORIGINAL recording" : "Playing your kept edits");
        return std::string(playing) + ". " + take.timingProposalDescription + earlier;
    }
    if (take.timingListen == TimingListen::Original && take.timingMap.isActive()) return "Playing the ORIGINAL recording; your edits are kept." + earlier;
    return earlier.empty() ? std::string() : earlier.substr(1);
}

/** The proposal, listen choice and earlier versions, added to a timing report. */
inline void describeTimingVersions(juce::DynamicObject& o, const ProjectState& project, const Take& take, double startBeat) {
    o.setProperty("listen", juce::String(timingListenName(take.timingListen)));
    o.setProperty("listen_sentence", juce::String(timingVersionSentence(take)));
    o.setProperty("has_proposal", take.proposedTimingMap.isActive());
    o.setProperty("proposal_description", juce::String(take.timingProposalDescription));
    juce::Array<juce::var> proposed;
    for (size_t i = 0; i < take.proposedTimingMap.anchors.size(); ++i)
        proposed.add(describeTimingAnchor(project, take.proposedTimingMap, i, startBeat));
    o.setProperty("proposed_anchors", proposed);
    o.setProperty("earlier_versions", static_cast<int>(take.timingAlternatives.size()));
}

inline TimingReport describeTiming(const ProjectState& project, const AudioEngine* engine,
                                   const std::string& regionId, const std::string& takeId) {
    TimingReport report;
    for (const auto& track : project.tracks) for (const auto& region : track.regions) {
        if (region.id != regionId) continue;
        const std::string wanted = takeId.empty() ? region.activeTakeId : takeId;
        const Take* take = nullptr;
        for (const auto& t : region.takes) if (t.takeId == wanted) take = &t;
        if (take == nullptr && !region.takes.empty()) { report.error = "Take '" + wanted + "' does not exist in region '" + regionId + "'."; return report; }
        static const Take kUntouched;
        const TimingMap& map = take ? take->timingMap : kUntouched.timingMap;
        juce::DynamicObject::Ptr o = new juce::DynamicObject();
        o->setProperty("region_id", juce::String(regionId));
        o->setProperty("take_id", juce::String(take ? take->takeId : std::string()));
        o->setProperty("has_timing_edits", map.isActive());
        o->setProperty("revision", static_cast<juce::int64>(map.revision));
        juce::Array<juce::var> anchors;
        for (size_t i = 0; i < map.anchors.size(); ++i) anchors.add(describeTimingAnchor(project, map, i, region.startBeat));
        o->setProperty("anchors", anchors);
        const Take& t = take ? *take : kUntouched;
        describeTimingVersions(*o, project, t, region.startBeat);
        const bool playsThisTake = take == nullptr || take->takeId == region.activeTakeId;
        const StretchStatus st = (engine && playsThisTake) ? engine->getRegionTimingStatus(regionId) : StretchStatus::None;
        o->setProperty("status", juce::String(timingStatusLabel(st)));
        o->setProperty("message", juce::String(engine && playsThisTake ? engine->getRegionTimingMessage(regionId) : std::string()));
        const auto playback = engine && playsThisTake ? engine->getRegionPlaybackReadout(regionId, region.reversed)
            : AudioEngine::RegionPlaybackReadout{StretchStatus::None, "unavailable", "This take is not the active playback source."};
        o->setProperty("reverse_requested", region.reversed);
        o->setProperty("playback_status", juce::String(timingStatusLabel(playback.status)));
        o->setProperty("playback_preview", juce::String(playback.preview));
        o->setProperty("playback_message", juce::String(playback.message));
        report.ok = true;
        report.json = juce::var(o.get());
        return report;
    }
    report.error = "Region with ID '" + regionId + "' does not exist.";
    return report;
}

} // namespace MusiqueBox
