#pragma once
/** Where a new section goes. Pure arithmetic over the song's sections: no files, no state changed.
 *
 * N27 (2026-11-06): Track > Add Section dropped a new section on top of whatever was at the
 * playhead. It hid the Verse 1 label, a second use stacked an exact copy, and Sowily saw no change
 * at all, so he reported the feature as not working. A section now goes in the first free space
 * at or after the playhead, and shrinks to fit a gap rather than overlap the next section.
 */
#include <state/StateModels.h>
#include <algorithm>
#include <vector>

namespace MusiqueBox {

struct SectionSpot {
    double startBeat{0.0};
    double lengthBeats{0.0};
};

/** Finds free space for a section.
 *  @param sections     the song's sections, in any order
 *  @param wantedBeat   where the person asked for it (the playhead)
 *  @param wantedLength how long it would like to be
 *  @return the spot; lengthBeats is never above wantedLength and is at least 0.25, the shortest
 *          section Add Section accepts. A gap shorter than that is skipped. */
inline SectionSpot findSectionSpot(std::vector<ArrangementSection> sections, double wantedBeat, double wantedLength) {
    constexpr double kShortestSection = 0.25;
    std::sort(sections.begin(), sections.end(),
              [](const ArrangementSection& a, const ArrangementSection& b) { return a.startBeat < b.startBeat; });
    double start = std::max(0.0, wantedBeat);
    for (const auto& section : sections) {
        const double end = section.startBeat + section.lengthBeats;
        if (end <= start) continue;                                // wholly behind us
        if (section.startBeat - start >= kShortestSection)         // room before this one
            return {start, std::min(wantedLength, section.startBeat - start)};
        start = end;                                               // inside or touching: step past it
    }
    return {start, wantedLength};
}

} // namespace MusiqueBox
