/** Region preparation shared by inserted playback and library audition.
 * Computes beat-boundary segments off the audio thread. No file I/O or live
 * state access; callers supply an immutable tempo snapshot and source window.
 */
#pragma once
#include <state/TempoMap.h>
#include <utility>

namespace MusiqueBox {
/** Each pair is input/output frames at the source file rate. */
struct RegionStretchPlan {
    std::vector<std::pair<int, int>> segments;
    double seconds{0.0}, ratio{1.0};
    /** Equal total duration does not mean equal interior beat positions.
     * Include every exact input/output span in the offline cache identity. */
    std::string cacheIdentity() const {
        std::string key;
        for (const auto& segment : segments)
            key += ":" + std::to_string(segment.first) + "," + std::to_string(segment.second);
        return key;
    }
    /** A native single segment does not enter the vocoder. */
    bool isNative(double semitones) const {
        return !segments.empty() && std::abs(semitones) < 1e-4
            && std::all_of(segments.begin(), segments.end(), [](const auto& s) { return s.first == s.second; });
    }
};
/** Locate only map boundaries inside this region, retaining its endpoints. */
inline std::vector<double> regionStretchBeats(const TempoMap& map, double start, double length) {
    std::vector<double> beats{start, start + length};
    for (const auto& event : map.events)
        if (event.startBeat > start && event.startBeat < start + length) beats.push_back(event.startBeat);
    std::sort(beats.begin(), beats.end());
    beats.erase(std::unique(beats.begin(), beats.end()), beats.end());
    return beats;
}
/** Preserve the region's source window while mapping every section to its time.
 * Empty segments mean invalid/oversized preparation; never cast an unbounded
 * duration to int. The 500-million-frame ceiling matches the region stretcher.
 */
inline RegionStretchPlan planRegionStretch(const TempoMap& map, double bpm, double start,
    double length, double rate, int inputFrames) {
    RegionStretchPlan plan;
    if (!std::isfinite(start + length + rate) || length <= 0 || rate <= 0 || inputFrames <= 0) return plan;
    plan.seconds = map.beatsToSecondsSpan(start, start + length, bpm);
    if (!std::isfinite(plan.seconds) || plan.seconds <= 0 || plan.seconds * rate > 500000000.0) return plan;
    plan.ratio = (inputFrames / rate) / plan.seconds;
    const auto beats = regionStretchBeats(map, start, length);
    int used = 0;
    for (size_t i = 0; i + 1 < beats.size(); ++i) {
        const auto seconds = map.beatsToSecondsSpan(beats[i], beats[i + 1], bpm);
        if (!std::isfinite(seconds) || seconds < 0 || seconds * rate > 500000000.0) return {};
        const int input = i + 2 == beats.size() ? inputFrames - used
            : int(std::round((beats[i + 1] - beats[i]) / length * inputFrames));
        plan.segments.emplace_back(std::max(0, input), int(std::round(seconds * rate)));
        used += input;
    }
    return plan;
}

/** Union the file and song boundary offsets, retaining the region's endpoints. */
inline bool rampInSpan(const TempoMap& map, double start, double length) {
    for (size_t i = 0; i + 1 < map.events.size(); ++i)
        if (map.events[i].curveType == TempoCurveType::LinearRamp && map.events[i].startBeat < start + length
            && map.events[i + 1].startBeat > start) return true;
    return false;
}

/** Quarter-beat ramp spans avoid mistaking equal total time for equal clocks. */
inline std::vector<double> capturedStretchBeats(const TempoMap& destination, double start, double length,
    const TempoMap& source, double clip) {
    auto beats = regionStretchBeats(destination, start, length);
    for (const auto& e : source.events)
        if (e.startBeat > clip && e.startBeat < clip + length) beats.push_back(start + e.startBeat - clip);
    if (rampInSpan(destination, start, length) || rampInSpan(source, clip, length)) {
        const double count = std::ceil(length * 4);
        if (!std::isfinite(count) || count + beats.size() > 65536) return {};
        for (size_t i = 1; i < static_cast<size_t>(count); ++i) beats.push_back(start + i * 0.25);
    }
    std::sort(beats.begin(), beats.end());
    beats.erase(std::unique(beats.begin(), beats.end()), beats.end());
    return beats;
}

/** A recorded file has its own clock; arrangement changes only the output clock. */
inline RegionStretchPlan planCapturedStretch(const TempoMap& destination, double bpm, double start,
    double length, const TempoMap& source, double clip, double rate, int inputFrames) {
    RegionStretchPlan plan;
    if (!std::isfinite(start + length + clip + rate) || length <= 0 || rate <= 0 || inputFrames <= 0) return plan;
    plan.seconds = destination.beatsToSecondsSpan(start, start + length, bpm);
    if (!std::isfinite(plan.seconds) || plan.seconds <= 0 || plan.seconds * rate > 500000000) return {};
    plan.ratio = (inputFrames / rate) / plan.seconds;
    const auto beats = capturedStretchBeats(destination, start, length, source, clip);
    const double sourceZero = source.beatsToSeconds(clip, bpm);
    int usedIn = 0, usedOut = 0;
    for (size_t i = 1; i < beats.size(); ++i) {
        const double inTime = source.beatsToSeconds(clip + beats[i] - start, bpm) - sourceZero;
        const double outTime = destination.beatsToSecondsSpan(start, beats[i], bpm);
        if (!std::isfinite(inTime + outTime) || inTime * rate > 500000000) return {};
        const int inEnd = i + 1 == beats.size() ? inputFrames : std::clamp(int(std::round(inTime * rate)), usedIn, inputFrames);
        const int outEnd = int(std::round(outTime * rate));
        plan.segments.emplace_back(inEnd - usedIn, outEnd - usedOut);
        usedIn = inEnd; usedOut = outEnd;
    }
    return plan;
}
} // namespace MusiqueBox
