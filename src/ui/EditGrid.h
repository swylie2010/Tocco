/**
 * EditGrid -- F59 stage 1. The one answer to "where does an edit land?" for the
 * arrange area: mouse drags snap to it and the arrow keys nudge by it.
 *
 * HOW IT FITS: MainComponent reads the Snap menu (mSnapCombo item ids 1-7) and
 * asks this file. Pure: no JUCE components, no project mutation.
 *
 * WHY IT EXISTS: before F59 the drag snap and the arrow-key nudge were two
 * separate guesses. Snap "Bar" was a hard-wired 4 beats (wrong in 3/4 and 6/8),
 * and the nudge only knew Bar/Beat/Quarter -- every finer grid AND Snap Off
 * nudged a whole beat. One function per question removes the second guess.
 */
#pragma once

#include <cmath>
#include <state/TempoMap.h>

namespace MusiqueBox {

/** The Snap menu, by its ComboBox item id (keep the numbers: saved UI state uses them). */
enum class SnapChoice { Bar = 1, Beat = 2, Quarter = 3, Eighth = 4, Sixteenth = 5, Triplet = 6, Off = 7 };

/** Converts a ComboBox id to a choice; anything unknown is Beat (the menu's default). */
inline SnapChoice snapChoiceFromId(int id) {
    return (id >= 1 && id <= 7) ? static_cast<SnapChoice>(id) : SnapChoice::Beat;
}

/** Where bar lines start and how long a bar is, at this beat, from the signature map. */
struct BarGrid { double originBeat{0.0}; double beatsPerBar{4.0}; };

inline BarGrid barGridAt(double beat, const TimeSignatureMap& map, int defaultNum, int defaultDen) {
    const auto sig = map.valueAtBeat(beat, defaultNum, defaultDen);
    // A signature change starts a bar (TimeSignatureMap::barAtBeat), so bars are
    // counted from the change, not from beat zero.
    const double origin = beat >= sig.startBeat ? sig.startBeat : 0.0;
    return { origin, beatsPerBarFor(sig.numerator, sig.denominator) };
}

/** Grid step in beats for the sub-bar choices; 0 for Bar (variable) and Off. */
inline double fixedStepBeats(SnapChoice choice) {
    switch (choice) {
        case SnapChoice::Beat:      return 1.0;
        case SnapChoice::Quarter:   return 0.25;
        case SnapChoice::Eighth:    return 0.125;
        case SnapChoice::Sixteenth: return 0.0625;
        case SnapChoice::Triplet:   return 1.0 / 3.0;
        case SnapChoice::Bar: case SnapChoice::Off: break;
    }
    return 0.0;
}

/**
 * Snaps a beat to the nearest grid line. Off returns the beat unchanged.
 * Inputs: beat, choice, signature map and the project's default signature.
 * Output: the snapped beat. Side effects: none.
 */
inline double snapToEditGrid(double beat, SnapChoice choice, const TimeSignatureMap& map,
                             int defaultNum, int defaultDen) {
    if (choice == SnapChoice::Off || !std::isfinite(beat)) return beat;
    if (choice == SnapChoice::Bar) {
        const auto grid = barGridAt(beat, map, defaultNum, defaultDen);
        return grid.originBeat + std::round((beat - grid.originBeat) / grid.beatsPerBar) * grid.beatsPerBar;
    }
    const double step = fixedStepBeats(choice);
    return std::round(beat / step) * step;
}

/** The nudge used when Snap is Off: the finest grid the menu offers (1/16 beat). */
inline constexpr double kSnapOffNudgeBeats = 0.0625;

/**
 * How far one arrow-key press moves the selection, in beats: one grid step.
 * Bar uses the bar length at `atBeat`; Off uses kSnapOffNudgeBeats.
 * Side effects: none.
 */
inline double nudgeStepBeats(SnapChoice choice, double atBeat, const TimeSignatureMap& map,
                             int defaultNum, int defaultDen) {
    if (choice == SnapChoice::Off) return kSnapOffNudgeBeats;
    if (choice == SnapChoice::Bar) return barGridAt(atBeat, map, defaultNum, defaultDen).beatsPerBar;
    return fixedStepBeats(choice);
}

} // namespace MusiqueBox
