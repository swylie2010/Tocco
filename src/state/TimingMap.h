#pragma once
/* ---------------------------------------------------------------------------
   TimingMap.h -- F48 stage 1: a nondestructive timing map for one take.

   WHAT IT IS. A recording is never edited. A timing map is a short list of
   ANCHORS, each saying "this moment in the recording (seconds into the file)
   should sound at this beat". Between two anchors the recording is stretched
   or squeezed evenly, so moving one late note onto the beat moves only the
   audio between its neighbours. Delete the map and the take plays exactly as
   it was recorded, because nothing about the file ever changed.

   HOW IT FITS. The map lives on a Take (StateModels.h), is saved by
   ShadowState.h, edited only through the timing commands in
   CommandVocabulary.h, and turned into audio by src/engine/TimingRenderer.*
   on the JobQueue. This header is pure arithmetic and rules: no files, no
   threads, no JUCE. That is deliberate -- the same rules must be asked by the
   command before it mutates anything, by the engine before it plays a map
   loaded from disk, and by the tests, and one function answers all three
   (Rule 21).

   TWO STORAGE CHOICES, AND WHY.
   - An anchor's beat is stored as an OFFSET from the region's start, not as an
     absolute project beat. Moving or pasting a region then carries its timing
     edits along with it, and no move/paste/nudge command has to remember to
     shift anchors. The spec's "target project beat" is always start + offset,
     and that is what every surface shows.
   - The first and last anchors are the region's own edges. A map that no
     longer matches the edges (the region was reshaped by something other than
     a timing command) is refused BY NAME and the take plays unedited -- it is
     never quietly re-fitted.

   THE END EDGE MOVES (stage 3, Sowily's ruling 2026-09-13). *"If you just
   adjust one part of the song specifically, then that is your intent: that one
   section ... If that makes the song 3 minutes 10 seconds, that's fine."* So a
   timing edit may make the region longer or shorter: the START edge is fixed,
   but the END edge follows the audio before it, and the region's length is
   always the end edge's beat. The part of the recording the region shows is
   read from the map's edges, not recomputed from the region's length. A person
   who wants the old behaviour -- everything squeezed to fit the old length --
   pins the end edge ("I'm not excluding somebody would").
   --------------------------------------------------------------------------- */

#include "TempoMap.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace MusiqueBox {

/** One pin between the recording and the timeline. */
struct TimingAnchor {
    std::string id;                 // stable, from ProjectState::nextTimingAnchorId
    double sourceSeconds{0.0};      // seconds into the recording FILE
    double targetOffsetBeats{0.0};  // beats after the region's start
    bool pinned{false};             // quantize (stage 3) must not move it
};

/** Which version of a take with timing edits plays (F48 s3's A/B). */
enum class TimingListen { Edited, Original, Proposed };

inline const char* timingListenName(TimingListen l) {
    return l == TimingListen::Original ? "original" : (l == TimingListen::Proposed ? "proposed" : "edited");
}

/** Reads a saved or requested name; false for anything else (never a silent default). */
inline bool parseTimingListen(const std::string& name, TimingListen& out) {
    if (name == "edited") out = TimingListen::Edited;
    else if (name == "original") out = TimingListen::Original;
    else if (name == "proposed") out = TimingListen::Proposed;
    else return false;
    return true;
}

/** Every timing edit on one take. Empty anchors = the take plays as recorded. */
struct TimingMap {
    // Bumped by every committed edit; undo restores the whole map, revision too.
    uint64_t revision{0};
    // The recording this map was made against. A file that decodes to a
    // different length or rate is a different recording, and its map is refused.
    int64_t sourceLengthSamples{0};
    double sourceSampleRate{0.0};
    std::vector<TimingAnchor> anchors;

    bool isActive() const { return anchors.size() >= 2; }
};

// The spec's supported minimums (F48 section 1.2). Outside them is a named refusal.
inline constexpr double kTimingMinSourceSpanSeconds = 0.010;
inline constexpr double kTimingMinLocalRatio = 0.5;
inline constexpr double kTimingMaxLocalRatio = 2.0;
// Edges are compared with this slack: they are recomputed from doubles.
inline constexpr double kTimingEdgeTolerance = 1.0e-6;

/** Where a region sits, in both domains, as the rules need to see it. */
struct TimingRegionFrame {
    double startBeat{0.0};
    double lengthBeats{0.0};
    double sourceStartSeconds{0.0};
    double sourceEndSeconds{0.0};
    bool looping{false};
};

/** The outcome of a rule check. `reason` is written for a person. */
struct TimingCheck {
    bool ok{true};
    std::string reason;
};

namespace TimingDetail {

inline std::string fmt(double v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.4f", v);
    return buf;
}

inline TimingCheck refuse(std::string reason) { return {false, std::move(reason)}; }

inline bool isFinite(const TimingAnchor& a) {
    return std::isfinite(a.sourceSeconds) && std::isfinite(a.targetOffsetBeats);
}

} // namespace TimingDetail

/**
 * Which part of its file a region plays, in seconds -- the same reading the
 * engine makes when it plays the region (AudioEngine::renderRegionSamples).
 *
 * A file stamped with its own tempo (`loopOriginalBpm`) is measured in ITS beats;
 * an unstamped file plays at its natural speed, so its window is the timeline
 * seconds the region covers. Inputs are plain numbers so this header needs no
 * Region type. Pure; no side effects.
 */
inline TimingRegionFrame timingFrameFor(double startBeat, double lengthBeats, double clipStartBeat,
                                        double loopOriginalBpm, bool loopEnabled,
                                        const TempoMap& tempo, double defaultBpm, const TempoMap* sourceClock = nullptr) {
    TimingRegionFrame f;
    f.startBeat = startBeat;
    f.lengthBeats = lengthBeats;
    f.looping = loopEnabled;
    if (sourceClock && !sourceClock->events.empty()) {
        f.sourceStartSeconds = sourceClock->beatsToSeconds(clipStartBeat, defaultBpm);
        f.sourceEndSeconds = sourceClock->beatsToSeconds(clipStartBeat + lengthBeats, defaultBpm);
        return f;
    }
    const bool stamped = loopOriginalBpm > 0.0;
    // A recording has ONE tempo of its own, so its beats are measured on a map with
    // a single event -- asked through the map like every other conversion, never
    // by hand (tools/check_bpm_arithmetic.py).
    TempoMap fileTempo;
    fileTempo.events.push_back({"file", 0.0, stamped ? loopOriginalBpm : tempo.getBpmAtBeat(startBeat, defaultBpm),
                                TempoCurveType::Step});
    f.sourceStartSeconds = fileTempo.beatsToSecondsSpan(0.0, clipStartBeat, defaultBpm);
    const double span = stamped ? fileTempo.beatsToSecondsSpan(0.0, lengthBeats, defaultBpm)
                                : tempo.beatsToSecondsSpan(startBeat, startBeat + lengthBeats, defaultBpm);
    f.sourceEndSeconds = f.sourceStartSeconds + span;
    return f;
}

/**
 * The frame as a take's timing map sees it. While the map is active, the part of the
 * file the region shows ENDS AT THE MAP'S END EDGE -- not where the region's length
 * would put it -- because a timing edit is allowed to lengthen or shorten the region
 * (file header). An inactive map leaves the frame as the region alone describes it.
 */
inline TimingRegionFrame timingFrameWithMap(TimingRegionFrame f, const TimingMap& map) {
    if (map.isActive()) f.sourceEndSeconds = map.anchors.back().sourceSeconds;
    return f;
}

/** The two edge anchors a new map starts with, ids left for the caller. The start
    is pinned for good; the end is not, so the audio before it can push it along. */
inline std::vector<TimingAnchor> timingEdgeAnchors(const TimingRegionFrame& f) {
    return {TimingAnchor{"", f.sourceStartSeconds, 0.0, true},
            TimingAnchor{"", f.sourceEndSeconds, f.lengthBeats, false}};
}

/** Rule: a map's first anchor is the region's start and its last is the region's end.
    The end's recording moment is the map's own (the region may have grown); it only
    has to lie inside the recording the map was made against. */
inline TimingCheck checkTimingEdges(const TimingMap& map, const TimingRegionFrame& f) {
    using namespace TimingDetail;
    const auto& first = map.anchors.front();
    const auto& last = map.anchors.back();
    const bool startOk = std::abs(first.sourceSeconds - f.sourceStartSeconds) <= kTimingEdgeTolerance
                         && std::abs(first.targetOffsetBeats) <= kTimingEdgeTolerance;
    const bool endOk = std::abs(last.targetOffsetBeats - f.lengthBeats) <= kTimingEdgeTolerance;
    if (!startOk || !endOk) {
        return refuse("The timing edits no longer match this region's edges (the region was reshaped "
                      "after they were made). The take plays unedited; reset its timing to start again.");
    }
    const double fileSeconds = map.sourceSampleRate > 0.0 ? map.sourceLengthSamples / map.sourceSampleRate : 0.0;
    if (fileSeconds > 0.0 && last.sourceSeconds > fileSeconds + kTimingEdgeTolerance) {
        return refuse("The timing edits reach " + fmt(last.sourceSeconds) + " s into a recording that is only "
                      + fmt(fileSeconds) + " s long. The take plays unedited.");
    }
    return {};
}

/**
 * How many beats a stretch of the recording lasts when it plays at its own speed from
 * `startBeat` -- the length a region returns to when its timing edits are reset.
 * A file stamped with its tempo counts in ITS beats (one-event map, never by hand:
 * tools/check_bpm_arithmetic.py); an unstamped file counts in the song's.
 */
inline double timingNaturalLengthBeats(double startBeat, double sourceSpanSeconds, double loopOriginalBpm,
                                       const TempoMap& tempo, double defaultBpm,
                                       const TempoMap* sourceClock = nullptr, double clipStartBeat = 0) {
    if (sourceClock && !sourceClock->events.empty())
        return sourceClock->beatsSpanForSeconds(clipStartBeat, sourceSpanSeconds, defaultBpm);
    if (loopOriginalBpm <= 0.0) return tempo.beatsSpanForSeconds(startBeat, sourceSpanSeconds, defaultBpm);
    TempoMap fileTempo;
    fileTempo.events.push_back({"file", 0.0, loopOriginalBpm, TempoCurveType::Step});
    return fileTempo.beatsSpanForSeconds(0.0, sourceSpanSeconds, defaultBpm);
}

/** Rule: strictly increasing in both domains, at least 10 ms of recording apart. */
inline TimingCheck checkTimingOrder(const TimingAnchor& a, const TimingAnchor& b) {
    using namespace TimingDetail;
    if (b.sourceSeconds <= a.sourceSeconds || b.targetOffsetBeats <= a.targetOffsetBeats) {
        return refuse("Timing anchors '" + a.id + "' and '" + b.id + "' would be reversed or on top of "
                      "each other (recording " + fmt(a.sourceSeconds) + " s -> " + fmt(b.sourceSeconds)
                      + " s, beat offset " + fmt(a.targetOffsetBeats) + " -> " + fmt(b.targetOffsetBeats)
                      + "). Anchors must stay in order in both the recording and the song.");
    }
    if (b.sourceSeconds - a.sourceSeconds < kTimingMinSourceSpanSeconds) {
        return refuse("Timing anchors '" + a.id + "' and '" + b.id + "' are "
                      + fmt((b.sourceSeconds - a.sourceSeconds) * 1000.0)
                      + " ms apart in the recording; the smallest supported gap is 10 ms.");
    }
    return {};
}

/** Rule: between two anchors the audio is stretched by no more than 2x either way. */
inline TimingCheck checkTimingRatio(const TimingAnchor& a, const TimingAnchor& b,
                                    const TimingRegionFrame& f, const TempoMap& tempo, double defaultBpm) {
    using namespace TimingDetail;
    const double targetSec = tempo.beatsToSecondsSpan(f.startBeat + a.targetOffsetBeats,
                                                      f.startBeat + b.targetOffsetBeats, defaultBpm);
    const double ratio = targetSec / (b.sourceSeconds - a.sourceSeconds);
    if (ratio >= kTimingMinLocalRatio - 1e-9 && ratio <= kTimingMaxLocalRatio + 1e-9) return {};
    return refuse("Between timing anchors '" + a.id + "' and '" + b.id + "' the recording would play "
                  + fmt(1.0 / ratio) + "x its own speed; the supported range is 0.5x to 2x.");
}

/**
 * Every rule a timing map must satisfy, asked in one place (Rule 21).
 *
 * Called by each timing command on a COPY before anything is mutated, and by the
 * engine before it plays a map (a map can be loaded from a file, or be left
 * behind by a tempo change that pushed a stretch past 2x). An empty map is valid.
 */
inline TimingCheck validateTimingMap(const TimingMap& map, const TimingRegionFrame& f,
                                     const TempoMap& tempo, double defaultBpm) {
    using namespace TimingDetail;
    if (map.anchors.empty()) return {};
    if (f.looping) {
        return refuse("Timing edits are not available on a looping region: it repeats its file rather "
                      "than showing one performance. Turn looping off first.");
    }
    if (map.anchors.size() == 1) return refuse("A timing map needs both region edges as anchors.");
    for (const auto& a : map.anchors) {
        if (!isFinite(a)) return refuse("Timing anchor '" + a.id + "' holds a number that is not finite.");
    }
    if (auto edges = checkTimingEdges(map, f); !edges.ok) return edges;
    for (size_t i = 0; i + 1 < map.anchors.size(); ++i) {
        if (auto order = checkTimingOrder(map.anchors[i], map.anchors[i + 1]); !order.ok) return order;
        if (auto r = checkTimingRatio(map.anchors[i], map.anchors[i + 1], f, tempo, defaultBpm); !r.ok) return r;
    }
    return {};
}

/** Index of the anchor with this id, or -1. */
inline int findTimingAnchor(const TimingMap& map, const std::string& anchorId) {
    for (size_t i = 0; i < map.anchors.size(); ++i) {
        if (map.anchors[i].id == anchorId) return static_cast<int>(i);
    }
    return -1;
}

/**
 * The beat offset at which a moment of the recording sounds, or NaN outside the map.
 * Linear in beats between anchors: a performance follows the song's beats, so a
 * tempo change between two anchors bends the audio the way it bends the grid.
 */
inline double timingOffsetBeatsForSource(const TimingMap& map, double sourceSeconds) {
    for (size_t i = 0; i + 1 < map.anchors.size(); ++i) {
        const auto& a = map.anchors[i];
        const auto& b = map.anchors[i + 1];
        if (sourceSeconds < a.sourceSeconds || sourceSeconds > b.sourceSeconds) continue;
        const double t = (sourceSeconds - a.sourceSeconds) / (b.sourceSeconds - a.sourceSeconds);
        return a.targetOffsetBeats + t * (b.targetOffsetBeats - a.targetOffsetBeats);
    }
    return std::nan("");
}

/** One piece of the render plan: this run of source samples fills this run of output. */
struct TimingSegment {
    int64_t inStart{0};
    int64_t inSamples{0};
    int64_t outStart{0};
    int64_t outSamples{0};
};

namespace TimingDetail {

/** Beats (offsets) at which the plan must cut: every anchor and every tempo event inside. */
inline std::vector<double> timingCutOffsets(const TimingMap& map, const TimingRegionFrame& f, const TempoMap& tempo) {
    std::vector<double> cuts;
    for (const auto& a : map.anchors) cuts.push_back(a.targetOffsetBeats);
    for (const auto& ev : tempo.events) {
        const double off = ev.startBeat - f.startBeat;
        if (off > 0.0 && off < f.lengthBeats) cuts.push_back(off);
    }
    std::sort(cuts.begin(), cuts.end());
    cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
    return cuts;
}

/** Source seconds at a beat offset -- the inverse of timingOffsetBeatsForSource. */
inline double sourceSecondsForOffset(const TimingMap& map, double offset) {
    for (size_t i = 0; i + 1 < map.anchors.size(); ++i) {
        const auto& a = map.anchors[i];
        const auto& b = map.anchors[i + 1];
        if (offset > b.targetOffsetBeats && i + 2 < map.anchors.size()) continue;
        const double t = (offset - a.targetOffsetBeats) / (b.targetOffsetBeats - a.targetOffsetBeats);
        return a.sourceSeconds + t * (b.sourceSeconds - a.sourceSeconds);
    }
    return map.anchors.empty() ? 0.0 : map.anchors.back().sourceSeconds;
}

} // namespace TimingDetail

/**
 * Move anchor `i` to a new beat offset, the way a drag, a nudge or a quantize moves it.
 *
 * The audio between it and the anchor before it is re-spread. What happens AFTER it
 * depends on what comes next: another anchor stays where it is (the stretch between
 * them absorbs the move -- a note fixed between two neighbours leaves both alone); but
 * when the next anchor is the region's END edge and that edge is not pinned, the end
 * moves by the same amount, so the rest of the take keeps its own speed and the region
 * grows or shrinks (Sowily, 2026-09-13: nothing is squeezed to fit). Moving the end edge
 * itself stretches only the last part. Callers refuse the START edge by name.
 * Pure; the caller checks the result with validateTimingMap.
 */
inline void moveTimingAnchorOffset(TimingMap& map, size_t i, double newOffset) {
    const double delta = newOffset - map.anchors[i].targetOffsetBeats;
    map.anchors[i].targetOffsetBeats = newOffset;
    const size_t last = map.anchors.size() - 1;
    // The end edge rides along only when it is the very next anchor: a later anchor
    // would otherwise be jumped over and left behind, out of order.
    if (i + 1 == last && !map.anchors[last].pinned) map.anchors[last].targetOffsetBeats += delta;
}

/**
 * Add an anchor for a moment of the recording and move it to `targetOffset`: placed first
 * where that moment sounds now, then moved by moveTimingAnchorOffset, so an added anchor
 * follows exactly the rule a dragged one does. Returns its index. The map must be active
 * and the moment inside it. Pure.
 */
inline size_t insertTimingAnchorAt(TimingMap& map, TimingAnchor anchor, double targetOffset) {
    anchor.targetOffsetBeats = timingOffsetBeatsForSource(map, anchor.sourceSeconds);
    auto at = std::upper_bound(map.anchors.begin(), map.anchors.end(), anchor,
                               [](const TimingAnchor& a, const TimingAnchor& b) { return a.sourceSeconds < b.sourceSeconds; });
    const auto index = static_cast<size_t>(map.anchors.insert(at, anchor) - map.anchors.begin());
    moveTimingAnchorOffset(map, index, targetOffset);
    return index;
}

/**
 * Make the part of the take between anchors `ia` and `ib` play at `speed` times the
 * speed it plays now (0.95 = five percent slower, 1.05 = five percent faster).
 *
 * This is "slow that one part down": anchors inside the part spread with it, and every
 * anchor after it moves later (or earlier) by the change in the part's length, so what
 * follows keeps its own speed -- up to the first PINNED anchor, which stays at its beat
 * while the stretch before it absorbs the change, or through to the end edge, which
 * moves unless it is pinned. Pure; the caller refuses a pinned anchor inside the part
 * and checks the result with validateTimingMap.
 */
inline void scaleTimingSpan(TimingMap& map, size_t ia, size_t ib, double speed) {
    const double a = map.anchors[ia].targetOffsetBeats;
    const double oldLength = map.anchors[ib].targetOffsetBeats - a;
    const double delta = oldLength / speed - oldLength;
    for (size_t k = ia + 1; k <= ib; ++k) {
        map.anchors[k].targetOffsetBeats = a + (map.anchors[k].targetOffsetBeats - a) / speed;
    }
    for (size_t k = ib + 1; k < map.anchors.size(); ++k) {
        if (map.anchors[k].pinned) break;
        map.anchors[k].targetOffsetBeats += delta;
    }
}

/**
 * How fast the part between two beat offsets plays, as a fraction of the recording's own
 * speed at the song's tempo there (1.0 = as recorded, 0.8 = twenty percent slower).
 * Seconds of recording per second of song. NaN when the part is empty.
 */
inline double timingPartSpeed(const TimingMap& map, const TimingRegionFrame& f, double a, double b,
                              const TempoMap& tempo, double defaultBpm) {
    const double songSeconds = tempo.beatsToSecondsSpan(f.startBeat + a, f.startBeat + b, defaultBpm);
    if (!(songSeconds > 0.0) || !map.isActive()) return std::nan("");
    return (TimingDetail::sourceSecondsForOffset(map, b) - TimingDetail::sourceSecondsForOffset(map, a)) / songSeconds;
}

/**
 * The render plan for a valid map, in samples at the FILE's rate.
 *
 * Output sample 0 is the region's first sample on the timeline. Every boundary is
 * rounded ONCE from its exact position (never by summing rounded lengths), so a
 * moment of the recording lands on the output sample its target beat names, to
 * the sample, however many pieces came before it. Pure; allocates the vector.
 */
inline std::vector<TimingSegment> buildTimingSegments(const TimingMap& map, const TimingRegionFrame& f,
                                                     const TempoMap& tempo, double defaultBpm, double fileRate) {
    std::vector<TimingSegment> plan;
    if (!map.isActive() || fileRate <= 0.0) return plan;
    const auto cuts = TimingDetail::timingCutOffsets(map, f, tempo);
    auto inAt = [&](double off) { return std::llround(TimingDetail::sourceSecondsForOffset(map, off) * fileRate); };
    auto outAt = [&](double off) {
        return std::llround(tempo.beatsToSecondsSpan(f.startBeat, f.startBeat + off, defaultBpm) * fileRate);
    };
    for (size_t i = 0; i + 1 < cuts.size(); ++i) {
        const int64_t in0 = inAt(cuts[i]), in1 = inAt(cuts[i + 1]);
        const int64_t out0 = outAt(cuts[i]), out1 = outAt(cuts[i + 1]);
        if (out1 > out0 && in1 > in0) plan.push_back({in0, in1 - in0, out0, out1 - out0});
    }
    return plan;
}

/**
 * A short, stable fingerprint of everything that changes the rendered audio,
 * for the render cache key. The tempo map has no revision counter anywhere in
 * Tocco, so its EVENTS are fingerprinted instead -- a counter can be forgotten,
 * the events cannot be out of date. FNV-1a over the numbers' bytes.
 */
inline uint64_t timingFingerprint(const TimingMap& map, const TempoMap& tempo, double startBeat, double defaultBpm) {
    uint64_t h = 1469598103934665603ULL;
    auto mix = [&h](const void* p, size_t n) {
        const auto* bytes = static_cast<const unsigned char*>(p);
        for (size_t i = 0; i < n; ++i) { h ^= bytes[i]; h *= 1099511628211ULL; }
    };
    for (const auto& a : map.anchors) {
        mix(&a.sourceSeconds, sizeof(double));
        mix(&a.targetOffsetBeats, sizeof(double));
    }
    for (const auto& ev : tempo.events) {
        mix(&ev.startBeat, sizeof(double));
        mix(&ev.bpm, sizeof(double));
        const int curve = static_cast<int>(ev.curveType);
        mix(&curve, sizeof(int));
    }
    mix(&startBeat, sizeof(double));
    mix(&defaultBpm, sizeof(double));
    return h;
}

} // namespace MusiqueBox
