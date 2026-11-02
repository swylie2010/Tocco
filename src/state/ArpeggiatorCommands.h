/**
 * ArpeggiatorCommands.h
 * F67 stage 2: turning a track's arpeggiator on/off or changing it, and Capture as MIDI.
 *
 * The Arpeggiator block in the sidebar and the agent's set_arpeggiator /
 * capture_arpeggio run these same commands (CONVENTIONS §2). Changing the arpeggiator
 * never edits a note: the written chords stay as they are and the engine plays their
 * arpeggio (ArpeggiatorExpand.h). Capture is the one deliberate exception, and even it
 * adds a take instead of replacing one -- the chords stay one click away.
 *
 * Included at the end of CommandVocabulary.h. Thread use: main thread.
 */
#pragma once
#include <optional>
#include <state/ArpeggiatorExpand.h>
#include <state/TakeWindows.h>

namespace MusiqueBox {

/** The parts of an arpeggiator to change; anything left empty stays as it is. */
struct ArpeggiatorChange {
    std::optional<bool> enabled;
    std::optional<ArpMode> mode;
    std::optional<ArpRate> rate;
    std::optional<int> octaves;
    std::optional<float> gate;
    std::optional<bool> latch;
};

namespace arp_cmd {

inline ArpeggiatorSettings applyChange(ArpeggiatorSettings s, const ArpeggiatorChange& c) {
    if (c.enabled) s.enabled = *c.enabled;
    if (c.mode) s.mode = *c.mode;
    if (c.rate) s.rate = *c.rate;
    if (c.octaves) s.octaves = *c.octaves;
    if (c.gate) s.gate = *c.gate;
    if (c.latch) s.latch = *c.latch;
    return s;
}

/** "up, 1/8, 1 octave, gate 50%, latch" -- the words the status line and take label use. */
inline std::string describe(const ArpeggiatorSettings& s) {
    std::string text = std::string(arpModeName(s.mode)) + ", " + arpRateName(s.rate) + ", "
                     + std::to_string(s.octaves) + (s.octaves == 1 ? " octave" : " octaves")
                     + ", gate " + std::to_string(static_cast<int>(std::lround(s.gate * 100.0f))) + "%";
    return s.latch ? text + ", latch" : text;
}

/** Send the track (live settings) and the notes (the expansion) to the engine. */
inline bool syncEngine(ProjectState& project, AudioEngine* engine, std::string& error) {
    if (engine == nullptr) return true;
    if (!syncEngineTracks(project, *engine, &error)) return false;
    syncEngineMidiNotes(project, *engine);
    return true;
}

} // namespace arp_cmd

/** Turn a MIDI track's arpeggiator on or off, or change how it plays. One Undo. */
class SetArpeggiatorCommand : public DescriptiveCommand {
public:
    SetArpeggiatorCommand(AudioEngine* engine, std::string trackId, ArpeggiatorChange change)
        : mEngine(engine), mTrackId(std::move(trackId)), mChange(change) {}

    bool execute(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (track == nullptr || track->type != TrackType::Midi) {
            mErrorMsg = "Track '" + mTrackId + "' is not a MIDI track; only a MIDI track has an arpeggiator.";
            return false;
        }
        const auto next = arp_cmd::applyChange(track->arpeggiator, mChange);
        if (auto why = arpSettingsProblem(next); !why.empty()) { mErrorMsg = "Arpeggiator not changed: " + why + "."; return false; }
        mOld = track->arpeggiator;
        track->arpeggiator = next;
        if (!arp_cmd::syncEngine(project, mEngine, mErrorMsg)) { track->arpeggiator = mOld; return false; }
        mResult = next.enabled ? "Arpeggiator on: " + arp_cmd::describe(next) + ". The written notes are unchanged."
                               : "Arpeggiator off: the notes play as written.";
        return true;
    }

    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (track == nullptr) return false;
        track->arpeggiator = mOld;
        std::string ignored;
        arp_cmd::syncEngine(project, mEngine, ignored);
        return true;
    }

    std::string getName() const override { return "Set Arpeggiator"; }
    std::string getResultMessage() const override { return mResult; }

private:
    AudioEngine* mEngine;
    std::string mTrackId;
    ArpeggiatorChange mChange;
    ArpeggiatorSettings mOld;
    std::string mResult;
};

namespace arp_cmd {

/** The captured arpeggio as a take: notes in the region's own time, with fresh ids. */
inline Take captureTake(ProjectState& project, const Region& region, const ArpExpansion& arp, const ArpeggiatorSettings& s) {
    Take take;
    do { take.takeId = "take_" + std::to_string(project.nextTakeId++); } while (takeById(region, take.takeId));
    take.label = "Arpeggio (" + describe(s) + ")";
    take.source = TakeSource::Generated;
    take.createdAtMs = juce::Time::currentTimeMillis();
    take.arpCaptured = true;
    take.capturedLengthBeats = region.lengthBeats;
    for (const auto& n : arp.notes) {
        MidiNote note;
        note.id = "n_" + std::to_string(project.nextNoteId++);
        note.pitch = n.pitch;
        note.startBeat = n.start - region.startBeat;
        note.lengthBeats = n.end - n.start;
        note.velocity = n.velocity;
        note.pitchOffsetCents = n.cents;
        take.midiNotes.push_back(note);
    }
    return take;
}

/** The region on an arpeggiated MIDI track, or a refusal saying what is missing. */
inline std::string captureRefusal(const Track* track, const Region* region) {
    if (region == nullptr) return "That region does not exist.";
    if (region->type != RegionType::Midi || track->type != TrackType::Midi) return "Only a MIDI region on a MIDI track can be captured.";
    if (!track->arpeggiator.enabled) return "The arpeggiator on '" + track->name + "' is off, so there is no arpeggio to capture.";
    if (regionIsCapturedArpeggio(*region)) return "This region already plays a captured arpeggio.";
    return {};
}

} // namespace arp_cmd

/** Capture as MIDI: the arpeggio one region plays becomes a new take you can edit note by
 *  note. The written chords stay as the earlier take; this take is never arpeggiated again. */
class CaptureArpeggioCommand : public DescriptiveCommand {
public:
    CaptureArpeggioCommand(AudioEngine* engine, std::string regionId) : mEngine(engine), mRegionId(std::move(regionId)) {}

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (mErrorMsg = arp_cmd::captureRefusal(track, region); !mErrorMsg.empty()) return false;
        const auto arp = expandRegionArpeggio(*region, track->arpeggiator);
        if (arp.notes.empty()) { mErrorMsg = "Region '" + mRegionId + "' has no held notes for the arpeggiator to play."; return false; }
        mTrackId = track->id;
        mOldTrack = *track;
        keepEditsInActiveTake(*region);
        retainOriginalTake(*region, "Chords");
        region->takes.push_back(arp_cmd::captureTake(project, *region, arp, track->arpeggiator));
        mCreatedTakeId = region->takes.back().takeId;
        const bool wasLooping = region->loopEnabled;
        region->loopEnabled = false;   // the capture already holds every repeat
        applyTakeWindow(*region, region->takes.back(), 0.0);
        if (!arp_cmd::syncEngine(project, mEngine, mErrorMsg)) { *track = mOldTrack; return false; }
        mResult = "Captured " + std::to_string(arp.notes.size()) + " arpeggio notes as a new take; the chords are kept as the take before it."
                + (wasLooping ? " The region's loop was turned off because the take holds every repeat." : "")
                + (arp.truncated ? " Stopped at 65536 notes, the most a region may hold." : "");
        return true;
    }

    bool undo(ProjectState& project) override {
        Track* track = findTrack(project, mTrackId);
        if (track == nullptr) return false;
        *track = mOldTrack;
        std::string ignored;
        arp_cmd::syncEngine(project, mEngine, ignored);
        return true;
    }

    std::string getName() const override { return "Capture Arpeggio"; }
    std::string getResultMessage() const override { return mResult; }
    std::string getCreatedId() const override { return mCreatedTakeId; }

private:
    AudioEngine* mEngine;
    std::string mRegionId, mTrackId, mCreatedTakeId, mResult;
    Track mOldTrack;
};

} // namespace MusiqueBox
