/**
 * AutomationResolver.h -- F68 s2: the ONE answer to "what value does this lane
 * hold at this beat?"
 * =============================================================================
 * WHY ONE. Before F68 the same interpolation was written six times: twice in the
 * engine, once more as the engine's cursor walk, once in section edits, once for
 * F67's recorded control motion, and the GUI asked the engine a fourth way. Six
 * copies can disagree -- and the spec promises that what the fader shows, what
 * the agent is told, and what the speakers play are the SAME number. They are
 * now, because they all call this file.
 *
 * THE RULES (also in MANUAL.md, "Automation"):
 *   - Before the first point the lane holds the first point's value; after the
 *     last point, the last point's value.
 *   - Between two points the value follows the EARLIER point's curve
 *     (linear, exponential = slow start, S-curve) from its value to the next.
 *   - Two points may share a beat: that is a STEP. The first is the value the
 *     music arrives with, the second the value it leaves with. At exactly that
 *     beat the lane already holds the second ("after"); `Side::Before` asks for
 *     the first (the limit from the left), which is what an audio block that
 *     ENDS on the step needs. A third point on the same beat is refused by the add/move
 *     commands (see AutomationRules.h); a paste or recorded span that
 *     would make one keeps only the arriving and leaving points (writeSpan),
 *     so a step is never ambiguous.
 *
 * Points must be sorted by beat, equal beats in the order they were placed.
 * EVERY sort of a lane goes through sortPoints below: the commands, load
 * (ArrangementCanonicalization.h) and section edits (SectionEdits.h). A sort
 * that breaks ties by id reverses a step whose ids cross a digit ("ap_10"
 * sorts before "ap_9" as text).
 *
 * Audio thread: allocation-free, lock-free. Templated on the container so the
 * engine's processed lanes and the song's lanes share the code with no copy.
 */
#pragma once

#include "StateModels.h"

#include <algorithm>
#include <iterator>

namespace MusiqueBox::automation {

/** Which side of a step to read when the beat lands exactly on one. */
enum class Side { Before, After };

/** The curve between point `a` and point `b` at `beat` (a.beat <= beat <= b.beat). */
inline float between(const AutomationPoint& a, const AutomationPoint& b, double beat) {
    const double span = b.beat - a.beat;
    if (span <= 0.0) return b.value;   // the two sides of a step: the later one is the answer here
    const double t = automationCurveProgress(a.curveShape, (beat - a.beat) / span);
    return a.value + static_cast<float>(t) * (b.value - a.value);
}

/** The lane's value at `beat`; `fallback` when the lane has no points.
    Side::After (the default) reads a step's departing value at its own beat. */
template <class Points>
float valueAt(const Points& points, double beat, float fallback, Side side = Side::After) {
    if (points.empty()) return fallback;
    const auto byBeat = [](const AutomationPoint& p, double b) { return p.beat < b; };
    const auto beforeBeat = [](double b, const AutomationPoint& p) { return b < p.beat; };
    // After: the first point strictly later than `beat`. Before: the first at or after it.
    const auto hi = side == Side::After
        ? std::upper_bound(points.begin(), points.end(), beat, beforeBeat)
        : std::lower_bound(points.begin(), points.end(), beat, byBeat);
    if (hi == points.begin()) return points.front().value;
    if (hi == points.end()) return points.back().value;
    if (side == Side::Before && hi->beat == beat) return hi->value;   // arriving at a point
    return between(*std::prev(hi), *hi, beat);
}

/** The beat of the first point strictly after `beat`, or `limit` if none comes
    before `limit`. Lets an audio block split its ramp exactly at each point. */
template <class Points>
double nextPointBeat(const Points& points, double beat, double limit) {
    const auto hi = std::upper_bound(points.begin(), points.end(), beat,
        [](double b, const AutomationPoint& p) { return b < p.beat; });
    return (hi != points.end() && hi->beat < limit) ? hi->beat : limit;
}

/** Sort points by beat, keeping the placing order of points on the same beat. */
inline void sortPoints(std::vector<AutomationPoint>& points) {
    std::stable_sort(points.begin(), points.end(),
        [](const AutomationPoint& a, const AutomationPoint& b) { return a.beat < b.beat; });
}

} // namespace MusiqueBox::automation
