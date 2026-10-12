#pragma once

/**
 * TempoTable.h — the tempo map as the audio thread is allowed to see it.
 *
 * THE PROBLEM THIS SOLVES (R25 sitting 2, rule 5). `TimeConverter` held its tempo
 * map behind a `juce::SpinLock` and five accessors took that lock from
 * `processBlock` — about eleven times per block on a real song. Meanwhile
 * `setTempoMap` copied AND SORTED a vector of events holding `std::string` ids
 * under the same lock, and it is called from `TempoLaneComponent::mouseDrag`, on
 * every drag tick. Dragging a tempo node spun the audio thread on a sorting
 * allocator.
 *
 * THE MECHANISM. A `TempoTable` is built once, on the message thread, and never
 * modified afterwards. It is published to the audio thread through the project's
 * existing `LockFreeSnapshotHandler`, which the audio thread adopts once per
 * block. Reading immutable data needs no lock at all, so the accessors here take
 * none. A drag rebuilds and republishes; the audio thread picks it up on its next
 * block and never waits for it.
 *
 * WHAT IS PRECOMPUTED AND WHY. `TempoMap::beatsToSeconds` integrated the whole
 * map from beat 0 on every call, which is O(n) per call and got called eight
 * times a block. `secondsAtEvent` holds the running total at each tempo event, so
 * a lookup is a binary search plus one segment. `secondsToBeats` inverts the same
 * column the same way.
 *
 * WHAT IS DELIBERATELY NOT REWRITTEN. The per-segment arithmetic is the existing
 * `TempoMap`/`Detail` code, called on data this table owns. Reimplementing the
 * ramp integration would have risked a numeric difference in a part of the
 * program whose whole job is that two clocks agree, to buy nothing: the lock was
 * the defect, not the formula.
 */

#include <state/TempoMap.h>

#include <algorithm>
#include <cstddef>
#include <vector>

namespace MusiqueBox {

struct TempoTable {
    /** Sorted on construction and const thereafter. */
    TempoMap tempo;
    TimeSignatureMap timeSig;

    /** Seconds from beat 0 to `tempo.events[i].startBeat`. Same length as
        `tempo.events`. Empty when the map is. */
    std::vector<double> secondsAtEvent;

    /* NOTE, and it is the reason this struct has no `defaultBpm` member.
     *
     * The project BPM is the tempo used when the map has nothing to say -- and
     * `TempoMap::beatsToSecondsSpan` consults it ONLY when there are no events at
     * all, in which case there is nothing to precompute either. So the default
     * tempo never touches the column below, and does not need to be baked in.
     *
     * That is not a detail. `AudioEngine::processBlockInternal` latches the
     * pending BPM into the converter on EVERY BLOCK, on the audio thread. A
     * `defaultBpm` member would make every one of those a rebuild-and-publish:
     * a `new`, two vector copies and a sort, on the audio callback. The first
     * draft of this file did exactly that, and the lock seam caught it -- 11,088
     * allocations per thousand blocks, attributed to `publishTempoTable`. The
     * BPM stays an atomic scalar and is passed in at read time.
     */

    /** Sorts and integrates. Call once, on the message thread, before publishing;
        never again. Side effect: reorders `tempo.events` and `timeSig.events`. */
    void build() {
        tempo.sortEvents();
        timeSig.sortEvents();
        secondsAtEvent.clear();
        if (tempo.events.empty()) return;
        secondsAtEvent.assign(tempo.events.size(), 0.0);
        double accumulated = 0.0;
        for (std::size_t i = 0; i < tempo.events.size(); ++i) {
            const double from = (i == 0) ? 0.0 : tempo.events[i - 1].startBeat;
            // Any default would do here: with events present, the span function
            // never reads it. 120 is passed for the sake of a defined argument.
            accumulated += tempo.beatsToSecondsSpan(from, tempo.events[i].startBeat, 120.0);
            secondsAtEvent[i] = accumulated;
        }
    }

    /** The last event starting at or before `beat`. Binary search: the map may be
        long, and this is on the audio path. Undefined for an empty map -- callers
        below check first. */
    std::size_t indexAtOrBefore(double beat) const {
        std::size_t low = 0;
        std::size_t high = tempo.events.size();
        while (low + 1 < high) {
            const std::size_t mid = low + (high - low) / 2;
            if (tempo.events[mid].startBeat <= beat) low = mid; else high = mid;
        }
        return low;
    }

    /** Seconds from the start of segment `i` to `beat`, which must lie in it.
        The same arithmetic `TempoMap::beatsToSecondsSpan` does for one segment. */
    double secondsWithinSegment(std::size_t i, double beat) const {
        const auto& current = tempo.events[i];
        const bool isRamp = (current.curveType == TempoCurveType::LinearRamp
                             && i + 1 < tempo.events.size());
        if (isRamp) {
            const auto& next = tempo.events[i + 1];
            return Detail::rampSegmentSeconds(current.startBeat, beat, current.startBeat,
                                              next.startBeat, current.bpm, next.bpm);
        }
        return (beat - current.startBeat) * (60.0 / current.bpm);
    }

    double beatsToSeconds(double beat, double defaultBpm) const {
        if (tempo.events.empty()) return tempo.beatsToSeconds(beat, defaultBpm);
        // Before the first event the old code used the first event's tempo; that
        // case is rare and cheap, so it goes through the original path unchanged.
        if (beat <= tempo.events.front().startBeat) {
            return tempo.beatsToSecondsSpan(0.0, beat, defaultBpm);
        }
        const std::size_t i = indexAtOrBefore(beat);
        return secondsAtEvent[i] + secondsWithinSegment(i, beat);
    }

    double secondsToBeats(double seconds, double defaultBpm) const {
        if (tempo.events.empty() || seconds <= 0.0) {
            return tempo.secondsToBeats(seconds, defaultBpm);
        }
        // Everything before the first event, and anything the column cannot
        // bracket, falls back to the original walk rather than being approximated.
        if (secondsAtEvent.empty() || seconds <= secondsAtEvent.front()) {
            return tempo.secondsToBeats(seconds, defaultBpm);
        }
        std::size_t low = 0;
        std::size_t high = secondsAtEvent.size();
        while (low + 1 < high) {
            const std::size_t mid = low + (high - low) / 2;
            if (secondsAtEvent[mid] <= seconds) low = mid; else high = mid;
        }
        const double remaining = seconds - secondsAtEvent[low];
        const auto& current = tempo.events[low];
        const bool isRamp = (current.curveType == TempoCurveType::LinearRamp
                             && low + 1 < tempo.events.size());
        if (isRamp) {
            const auto& next = tempo.events[low + 1];
            return Detail::rampBeatForSeconds(remaining, current.startBeat, current.startBeat,
                                              next.startBeat, current.bpm, next.bpm);
        }
        return current.startBeat + remaining * (current.bpm / 60.0);
    }

    double beatsToSecondsSpan(double startBeat, double endBeat, double defaultBpm) const {
        if (endBeat <= startBeat) return 0.0;
        // Absolute song seconds clamp at zero; a count-in span must not.
        if (startBeat < 0.0) return tempo.beatsToSecondsSpan(startBeat, endBeat, defaultBpm);
        return beatsToSeconds(endBeat, defaultBpm) - beatsToSeconds(startBeat, defaultBpm);
    }

    double bpmAtBeat(double beat, double defaultBpm) const {
        return tempo.getBpmAtBeat(beat, defaultBpm);
    }

    TimeSignatureValue timeSignatureValueAtBeat(double beat) const {
        return timeSig.valueAtBeat(beat);
    }
};

} // namespace MusiqueBox
