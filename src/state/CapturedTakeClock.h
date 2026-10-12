/** File-beat positions remain stable through timeline moves and tempo edits. */
#pragma once
#include <state/StateModels.h>

namespace MusiqueBox {
inline bool hasNativeCapturedTake(const Region& region) {
    for (const auto& take : region.takes)
        if (take.takeId == region.activeTakeId) return !take.capturedTempoMap.events.empty();
    return false;
}

inline double nativeSourceFrameAtBeat(const ProjectState& project, const Region& region,
                                     double beat, double rate, double sourceBpm) {
    double relative = std::max(0.0, beat - region.startBeat);
    if (region.loopEnabled && region.loopLengthBeats > 0) {
        const double cycle = std::floor(relative / region.loopLengthBeats);
        relative -= cycle * region.loopLengthBeats;
    }
    for (const auto& take : region.takes)
        if (take.takeId == region.activeTakeId && !take.capturedTempoMap.events.empty())
            return take.capturedTempoMap.beatsToSeconds(region.clipStartBeat + relative, sourceBpm) * rate;
    return TempoMap{}.beatsToSeconds(region.clipStartBeat + relative, project.bpm) * rate;
}
} // namespace MusiqueBox
