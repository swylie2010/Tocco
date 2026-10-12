/**
 * TakePlacement -- where a finished audio take sits on the song's timeline
 * (F57 stage 2).
 *
 * WHY IT EXISTS: sound reaches the input later than the moment it was played
 * against, by the device's input + output latency plus any calibrated manual
 * offset. A take is therefore moved EARLIER by that much. Two things went wrong
 * before F57:
 *  - a take that would move before beat 0 was clamped to beat 0, so a take
 *    recorded from the top of the song kept its whole delay and played late;
 *  - the move and the take's length were converted to beats at the song's one
 *    BPM, ignoring a tempo map.
 * Here the late head of such a take is trimmed instead (the region starts
 * playing its file a little way in), and every seconds-to-beats question is
 * asked of the tempo map from where the take actually sits.
 *
 * HOW IT FITS: CommitRecordingCommand calls placeRecordedTake() for each new
 * take. The engine has already moved the take earlier by its plugins' own
 * latency (F36) -- `recordStartBeat` arrives with that applied and may even be
 * below 0. Pure: no engine, no files, no side effects.
 */
#pragma once
#include <state/StateModels.h>
#include <state/TempoMap.h>
#include <algorithm>

namespace MusiqueBox {

struct TakePlacement {
    double startBeat{0.0};       // where the region begins on the timeline
    double lengthBeats{0.5};     // how much of the timeline it covers
    double clipStartBeat{0.0};   // how far into the file playback begins, in the
                                 // region's own beats (loopOriginalBpm = song BPM)
    double trimmedSeconds{0.0};  // file head skipped because it fell before beat 0
};

/** Pin both ends so a cropped ramp retains its original slope. */
inline TempoMap capturedTempoClock(const ProjectState& project, double start, double seconds) {
    TempoMap clock;
    const auto& map = project.tempoMap;
    const double end = map.advanceSeconds(start, seconds, project.bpm);
    auto curveAt = [&map](double beat) {
        TempoCurveType curve = TempoCurveType::Step;
        for (const auto& e : map.events) { if (e.startBeat > beat) break; curve = e.curveType; }
        return curve;
    };
    clock.events.push_back({"capture-start", 0, map.getBpmAtBeat(start, project.bpm), curveAt(start)});
    for (const auto& e : map.events)
        if (e.startBeat > start && e.startBeat < end)
            clock.events.push_back({e.id, e.startBeat - start, e.bpm, e.curveType});
    clock.events.push_back({"capture-end", end - start, map.getBpmAtBeat(end, project.bpm), TempoCurveType::Step});
    if (std::all_of(clock.events.begin(), clock.events.end(), [&project](const auto& e) { return e.bpm == project.bpm; }))
        return {};
    return clock;
}

/** Places one take. Inputs: the song (tempo map + BPM), the beat the take's
    first sample belongs to before device/manual compensation, the file's
    length in seconds, and the compensation in seconds (may be negative when a
    manual offset says the take is EARLY). Output: the placement. */
inline TakePlacement placeRecordedTake(const ProjectState& project, double recordStartBeat,
                                       double fileSeconds, double latencySeconds) {
    const double bpm = project.bpm > 0.0 ? project.bpm : 120.0;
    const auto& map = project.tempoMap;
    TakePlacement p;
    double start = map.advanceSeconds(recordStartBeat, -latencySeconds, bpm);
    if (start < 0.0) {
        // Before beat 0 the song runs at its opening tempo (advanceSeconds' own
        // rule), so this is exactly the stretch of file that has no place.
        p.trimmedSeconds = std::min(fileSeconds, map.secondsBeforeZero(start, bpm));
        start = 0.0;
    }
    p.startBeat = start;
    p.clipStartBeat = p.trimmedSeconds * bpm / 60.0;
    const double shownSeconds = fileSeconds - p.trimmedSeconds;
    p.lengthBeats = shownSeconds > 0.0 ? map.advanceSeconds(start, shownSeconds, bpm) - start : 0.5;
    if (p.lengthBeats <= 0.0) p.lengthBeats = 0.5;
    return p;
}

} // namespace MusiqueBox
