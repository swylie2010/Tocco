/**
 * SongFeel.cpp -- R39: reading a song's feel from its drums, and the person's word over it. See SongFeel.h.
 */
#include "state/SongFeel.h"
#include "state/StateModels.h"

#include <cmath>
#include <map>

namespace MusiqueBox {
namespace song_feel {

namespace {

constexpr int kMinBars = 4;              // fewer bars than this is too little to say how a song walks
constexpr double kAgreeShare = 0.75;     // three bars in four must agree, or the feel is "not known"
constexpr double kOnBeat = 0.1;          // a hit within a tenth of a beat of the beat counts as on it
constexpr float kStrong = 0.5f;          // ghost notes (soft snare between the beats) do not mark the walk

/** Rim (cross-stick: Tocco's "sparse" style plays it on 2 and 4), snare, clap and electric snare: the backbeat hits. */
bool isBackbeatPitch(int pitch) { return pitch >= 37 && pitch <= 40; }   // rim (cross-stick), snare, clap, electric snare

/** A track whose notes are drums: a Drummer track, or a MIDI track playing a drum kit sound. */
bool isDrumTrack(const Track& track) {
    if (track.type == TrackType::Drummer) return true;
    return track.type == TrackType::Midi && track.sfzPath.find("drum") != std::string::npos;
}

/** Which beats of each bar carry strong backbeat hits: bar number -> a set of beat numbers (0 = beat 1). */
std::map<long, unsigned> backbeatsByBar(const std::vector<DrumHit>& hits, int beatsPerBar) {
    std::map<long, unsigned> bars;
    for (const auto& h : hits) {
        if (!isBackbeatPitch(h.pitch) || h.velocity < kStrong || h.beat < 0) continue;
        const double nearest = std::round(h.beat);
        if (std::abs(h.beat - nearest) > kOnBeat) continue;   // between the beats: a ghost or a fill, not the walk
        const long bar = static_cast<long>(std::floor(nearest / beatsPerBar));
        const int inBar = static_cast<int>(nearest) - static_cast<int>(bar * beatsPerBar);
        bars[bar] |= 1u << inBar;
    }
    return bars;
}

} // namespace

bool isFeel(const std::string& word) { return word == kNormal || word == kHalfTime || word == kDoubleTime; }

std::string feelWords(const std::string& feel) {
    if (feel == kNormal) return "normal (backbeat on beats 2 and 4)";
    if (feel == kHalfTime) return "half-time (one big backbeat each bar, on beat 3)";
    if (feel == kDoubleTime) return "double-time (it walks twice as fast as the clock)";
    return "not known";
}

FeelReading readFromDrums(const std::vector<DrumHit>& hits, int beatsPerBar) {
    FeelReading r;
    if (beatsPerBar != 4) { r.why = "only songs in 4/4 are read so far"; return r; }
    if (hits.empty()) { r.why = "the song has no drum part yet"; return r; }
    int normal = 0, half = 0;
    for (const auto& [bar, beats] : backbeatsByBar(hits, beatsPerBar)) {
        const bool on24 = (beats & 0b1010u) != 0, on3 = (beats & 0b0100u) != 0;
        if (on24 == on3) continue;   // neither, or both (a snare on every beat): this bar says nothing about the walk
        ++r.barsRead;
        (on3 ? half : normal) += 1;
    }
    if (r.barsRead < kMinBars) { r.why = "the drums have too few bars with a clear backbeat (" + std::to_string(r.barsRead) + ")"; return r; }
    r.barsAgreeing = std::max(normal, half);
    if (r.barsAgreeing < kAgreeShare * r.barsRead) { r.why = "the drums mix both walks (" + std::to_string(half) + " half-time bars, " + std::to_string(normal) + " normal)"; return r; }
    r.feel = half > normal ? kHalfTime : kNormal;
    r.why = std::string("the snare lands on ") + (half > normal ? "beat 3" : "beats 2 and 4") + " in " + std::to_string(r.barsAgreeing)
          + " of " + std::to_string(r.barsRead) + " bars of drums";
    return r;
}

std::vector<DrumHit> drumHits(const ProjectState& project, const std::string& skipRegionId) {
    std::vector<DrumHit> out;
    for (const auto& track : project.tracks) {
        if (!isDrumTrack(track)) continue;
        for (const auto& region : track.regions) {
            if (region.type != RegionType::Midi || region.id == skipRegionId) continue;
            // A muted drum part is not heard, so it does not set the walk. The one exception is the written-down copy
            // of a stems folder's drums: its recording IS heard, and the muted notes are how Tocco reads it (R39).
            if (track.isMuted && region.serviceId != kStemsFolderService) continue;
            for (const auto& n : region.midiNotes)
                if (n.startBeat >= 0 && n.startBeat < region.lengthBeats)   // notes past the region's end are not heard
                    out.push_back({region.startBeat + n.startBeat, n.pitch, n.velocity});
        }
    }
    return out;
}

PartFeel partFeel(const ProjectState& project, const std::string& regionId) {
    PartFeel p;
    if (!project.timeSignatureMap.events.empty()) { p.reading.why = "the song changes time signature, which is not read yet"; }
    for (const auto& track : project.tracks)
        for (const auto& region : track.regions) {
            if (region.id != regionId) continue;
            p.isDrums = isDrumTrack(track) && region.type == RegionType::Midi;
            if (!p.isDrums) return p;
            std::vector<DrumHit> hits;
            for (const auto& n : region.midiNotes)
                if (n.startBeat >= 0 && n.startBeat < region.lengthBeats) hits.push_back({region.startBeat + n.startBeat, n.pitch, n.velocity});
            if (project.timeSignatureMap.events.empty()) p.reading = readFromDrums(hits, project.timeSignatureNumerator);
            return p;
        }
    return p;
}

SongFeel effectiveFeel(const ProjectState& project, const std::string& skipRegionId) {
    if (isFeel(project.songFeel)) return {project.songFeel, "person", "the person said so"};
    // R39 review: bars are counted from beat 0 in fours, so a song whose time signature changes would shift every later
    // bar and could read a normal backbeat as half-time. Said, never guessed.
    if (!project.timeSignatureMap.events.empty()) return {"", "", "the song changes time signature, which is not read yet"};
    const FeelReading r = readFromDrums(drumHits(project, skipRegionId), project.timeSignatureNumerator);
    return {r.feel, r.feel.empty() ? "" : "drums", r.why};
}

std::string feelLine(const ProjectState& project) {
    const SongFeel f = effectiveFeel(project);
    if (f.feel.empty())
        return "Feel: not known (" + f.why + "). Ask the person whether the song walks at its tempo or at half of it, "
               "then set_song_feel.";
    std::string s = "Feel: " + feelWords(f.feel) + (f.from == "person" ? ", the person's word." : ", read from the drums: " + f.why + ".");
    if (f.feel == kHalfTime) s += " New drummers start in the half_time style.";
    return s;
}

} // namespace song_feel
} // namespace MusiqueBox
