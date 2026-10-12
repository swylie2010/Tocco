#pragma once
/* ---------------------------------------------------------------------------
   TimingQuantize.h -- F48 stage 3: move a take's notes toward a grid.

   WHAT IT IS. A take's timing anchors say where moments of the recording sound.
   Quantizing moves the chosen anchors toward the nearest line of a musical
   grid -- all the way (100%), halfway (50%), or not at all (0%) -- and, when a
   groove is given, toward that grid line plus the groove's own push or drag at
   that point in the bar. The result is a PROPOSED map: nothing is installed
   until a person (or agent) accepts it, so a quantize can be heard against the
   original first.

   THE RULES, ALL HERE (Rule 21).
   - Distances are in the song's BEATS, and so is the grid: a tempo change moves
     where a beat sounds, never where the grid lines are counted. That is what
     "resolved by the existing timeline service" asks: the song's own beats.
   - Every destination is worked out from the map AS IT WAS, before any anchor
     moves. Then the anchors are moved in order by moveTimingAnchorOffset
     (TimingMap.h), the same rule a drag follows -- so a note moved between two
     anchors leaves both alone, and the last note moves the region's end with it.
   - Region edges are never quantized (the start is fixed; the end is not a note).
     A pinned anchor is left where it is and named in the plan.
   - Swing delays every second line of a pair: 0% is straight, 100% puts the
     off-beat two thirds of the way through the pair (a triplet feel).
   Pure arithmetic: no files, no threads, no JUCE.
   --------------------------------------------------------------------------- */

#include "TimingMap.h"
#include <string>
#include <vector>

namespace MusiqueBox {

/** A musical grid in song beats. `swing` and `strength` are fractions, 0..1. */
struct TimingGrid {
    double stepBeats{0.25};   // 1 = quarter notes, 0.5 = eighths, 0.25 = sixteenths
    double swing{0.0};
};

/** A reusable feel: how far, in beats, onsets sat from each grid position of a cycle.
    `offsets[i]` belongs to grid line i of the cycle; NaN = the reference had no onset there. */
struct TimingGrooveShape {
    double stepBeats{0.25};
    int cycleSteps{16};
    std::vector<double> offsets;
};

/** A groove kept in the project: the feel, and where it was taken from -- so a person can
    see which part of which track it came from (spec §3.3), and the agent can name it. */
struct TimingGroove {
    std::string id;              // "grv_N" from ProjectState::nextTimingGrooveId
    std::string name;            // "Drums, beats 0-16"
    std::string sourceTrackId;
    std::string sourceRegionId;
    double startBeat{0.0};       // the reference range, project beats
    double endBeat{0.0};
    int onsetCount{0};
    TimingGrooveShape shape;
};

/**
 * Take a groove from onsets (project beats) inside a reference range: for each grid line
 * of a `cycleSteps`-long cycle, the average distance the onsets nearest it sat from it.
 * A cycle position with no onset holds NaN, so applying the groove leaves that line
 * plain rather than inventing a push nobody played. Pure.
 */
inline TimingGrooveShape extractTimingGroove(const std::vector<double>& onsetBeats, double stepBeats, int cycleSteps) {
    TimingGrooveShape shape;
    shape.stepBeats = stepBeats;
    shape.cycleSteps = cycleSteps;
    std::vector<double> sums(static_cast<size_t>(cycleSteps), 0.0);
    std::vector<int> counts(static_cast<size_t>(cycleSteps), 0);
    for (double beat : onsetBeats) {
        const long long index = std::llround(beat / stepBeats);
        const auto slot = static_cast<size_t>(((index % cycleSteps) + cycleSteps) % cycleSteps);
        sums[slot] += beat - static_cast<double>(index) * stepBeats;
        ++counts[slot];
    }
    shape.offsets.resize(static_cast<size_t>(cycleSteps));
    for (size_t i = 0; i < sums.size(); ++i) shape.offsets[i] = counts[i] > 0 ? sums[i] / counts[i] : std::nan("");
    return shape;
}

/** What a quantize would do, for the preview and the refusal sentence. */
struct TimingQuantizePlan {
    TimingMap proposed;
    std::vector<std::string> movedIds;
    std::vector<std::string> pinnedIds;   // chosen, but pinned: left where they are
    std::string refusal;                  // non-empty: nothing to propose, and why
};

/** The nearest line of a (possibly swung) grid to `beat`. Pure. */
inline double timingGridLineNear(double beat, const TimingGrid& grid) {
    const double pair = 2.0 * grid.stepBeats;
    const double base = std::floor(beat / pair) * pair;
    // The off-beat of each pair moves later by up to a third of a step: 100% = two thirds of the pair.
    const double offBeat = base + grid.stepBeats * (1.0 + grid.swing / 3.0);
    double best = base;
    for (double line : {offBeat, base + pair}) {
        if (std::abs(line - beat) < std::abs(best - beat)) best = line;
    }
    return best;
}

/** Where a groove puts the grid line nearest `beat`: the line plus the groove's offset
    at that position of its cycle, or the plain line where the groove has none. Pure. */
inline double timingGrooveLineNear(double beat, const TimingGrooveShape& groove) {
    const double line = std::round(beat / groove.stepBeats) * groove.stepBeats;
    if (groove.cycleSteps <= 0 || groove.offsets.empty()) return line;
    const long long index = std::llround(line / groove.stepBeats);
    const long long cycle = static_cast<long long>(groove.offsets.size());
    const double offset = groove.offsets[static_cast<size_t>(((index % cycle) + cycle) % cycle)];
    return std::isfinite(offset) ? line + offset : line;
}

namespace TimingQuantizeDetail {

inline bool chosen(const std::vector<std::string>& ids, const std::string& id) {
    return ids.empty() || std::find(ids.begin(), ids.end(), id) != ids.end();
}

/** A refusal for numbers a quantize cannot use; "" when they are fine. */
inline std::string checkNumbers(double stepBeats, double swing, double strength) {
    if (!std::isfinite(stepBeats) || stepBeats <= 0.0) return "A quantize grid needs a step longer than zero beats.";
    if (!std::isfinite(swing) || swing < 0.0 || swing > 1.0) return "Swing must be between 0% and 100%.";
    if (!std::isfinite(strength) || strength < 0.0 || strength > 1.0) return "Strength must be between 0% and 100%.";
    return {};
}

} // namespace TimingQuantizeDetail

/**
 * Plan a quantize of the anchors named in `ids` (empty = every anchor that is not an
 * edge). `lineFor(absoluteBeat)` names the destination line -- a grid's or a groove's.
 * Each chosen, unpinned anchor travels `strength` of the way to its line in beats;
 * destinations are taken from the map before anything moves, then applied in order.
 * The plan's map is NOT yet validated: the command asks validateTimingMap. Pure.
 */
template <typename LineFor>
inline TimingQuantizePlan planTimingQuantize(const TimingMap& map, double regionStartBeat, const std::vector<std::string>& ids,
                                             double strength, LineFor lineFor) {
    TimingQuantizePlan plan;
    plan.proposed = map;
    if (!map.isActive()) { plan.refusal = "This take has no anchors to quantize. Anchor its notes first."; return plan; }
    std::vector<std::pair<size_t, double>> moves;
    for (size_t i = 1; i + 1 < map.anchors.size(); ++i) {
        const auto& a = map.anchors[i];
        if (!TimingQuantizeDetail::chosen(ids, a.id)) continue;
        if (a.pinned) { plan.pinnedIds.push_back(a.id); continue; }
        const double here = regionStartBeat + a.targetOffsetBeats;
        const double travel = strength * (lineFor(here) - here);
        moves.push_back({i, a.targetOffsetBeats + travel});
        // Counted only when it really travels: an anchor already on its line is not "moved"
        // (the first snapshot said "3 anchors move" over a proposal that moved one).
        if (std::abs(travel) > 1e-9) plan.movedIds.push_back(a.id);
    }
    if (moves.empty()) {
        plan.refusal = plan.pinnedIds.empty() ? "None of the chosen anchors can be quantized (region edges never are)."
                                              : "Every chosen anchor is pinned, so quantize leaves them all where they are.";
        return plan;
    }
    // Quantize changes only the chosen anchors. Unlike a free drag, it must not
    // pull the unselected region end along with its final interior anchor.
    for (const auto& [index, offset] : moves) plan.proposed.anchors[index].targetOffsetBeats = offset;
    return plan;
}

} // namespace MusiqueBox
