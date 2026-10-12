/** Bound the additional playback data made by song pitch changes before edits
 * or loaded projects publish it. These conservative limits run on the state
 * thread; they do not allocate notes, decode audio, or touch the audio thread.
 */
#pragma once
#include <state/StateModels.h>

namespace MusiqueBox {
/** Initial-only maps cannot multiply playback events. */
inline bool hasInteriorPitchEvents(const TranspositionMap& map) {
    return std::any_of(map.events.begin(), map.events.end(), [](const auto& event) { return event.startBeat > 0; });
}

/** Count possible changes strictly inside a region's half-open source span. */
inline size_t interiorPitchEvents(const TranspositionMap& map, const Region& region) {
    const auto first = std::upper_bound(map.events.begin(), map.events.end(), region.startBeat,
        [](double beat, const auto& event) { return beat < event.startBeat; });
    const auto last = std::lower_bound(first, map.events.end(), region.startBeat + region.lengthBeats,
        [](const auto& event, double beat) { return event.startBeat < beat; });
    return static_cast<size_t>(last - first);
}

/** Include simultaneous generated MIDI takes, which have their own engine lane. */
inline double pitchPlaybackNotes(const Region& region, double cycles) {
    double count = region.midiNotes.size() * cycles;
    for (const auto& take : region.takes)
        if (take.source == TakeSource::Generated && std::abs(take.pan) > 0.0001f) count += take.midiNotes.size();
    return count;
}

/** Captured clocks require per-cycle output plans even without pitch events. */
inline bool songHasCapturedClocks(const ProjectState& project) {
    for (const auto& track : project.tracks) for (const auto& region : track.regions)
        for (const auto& take : region.takes) if (!take.capturedTempoMap.events.empty()) return true;
    return false;
}

/** Count selected and simultaneous captured sources before expanding a repeat. */
inline std::string capturedCycleExpansionError(const ProjectState& project) {
    double total = 0;
    for (const auto& track : project.tracks) for (const auto& region : track.regions) {
        if (!region.loopEnabled) continue;
        size_t sources = 0;
        for (const auto& take : region.takes)
            if (!take.capturedTempoMap.events.empty() && (take.takeId == region.activeTakeId
                || (take.source == TakeSource::Generated && std::abs(take.pan) > .0001f))) ++sources;
        if (sources == 0) continue;
        const double cycles = std::ceil(region.lengthBeats / (region.loopLengthBeats > 0 ? region.loopLengthBeats : region.lengthBeats));
        if (!std::isfinite(cycles) || cycles < 1 || cycles > 4096)
            return "Captured tempo clocks exceed 4096 audio cycles per region.";
        total += sources * cycles;
        if (total > 65536) return "Captured tempo clocks exceed 65536 audio passages.";
    }
    return {};
}

/** An override permits a map command to validate its candidate without mutation. */
inline std::string transpositionExpansionError(const ProjectState& project, const TranspositionMap& map) {
    const auto captureError = capturedCycleExpansionError(project);
    if (!captureError.empty()) return captureError;
    if (!hasInteriorPitchEvents(map)) return {};
    double midi = 0, audio = 0;
    for (const auto& track : project.tracks) {
        if (!track.followProjectTranspose || track.type == TrackType::Drummer || track.isFrozen) continue;
        for (const auto& region : track.regions) {
            const auto changes = interiorPitchEvents(map, region);
            if (changes == 0) continue;
            const double cycles = region.loopEnabled && region.loopLengthBeats > 0
                ? std::ceil(region.lengthBeats / region.loopLengthBeats) : 1;
            if (!std::isfinite(cycles) || cycles < 1) return "Song transposition has an invalid repetition count.";
            if (region.type == RegionType::Midi) midi += pitchPlaybackNotes(region, cycles) * (changes + 1.0);
            else if (region.loopEnabled) {
                if (cycles > 4096) return "Song transposition exceeds 4096 audio cycles per region.";
                audio += cycles;
            }
            if (midi > 1000000 || audio > 65536)
                return "Song transposition exceeds 1000000 projected MIDI notes or 65536 audio passages.";
        }
    }
    return {};
}
} // namespace MusiqueBox
