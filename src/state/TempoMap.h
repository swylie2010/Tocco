/**
 * TempoMap.h defines the tempo and time signature event structures, maps,
 * and sample-accurate conversion authority functions for MusiqueBox.
 */
#pragma once
#include <string>
#include <vector>
#include <algorithm>
#include <cmath>

namespace MusiqueBox {

enum class TempoCurveType {
    Step,
    LinearRamp
};

inline std::string tempoCurveTypeToString(TempoCurveType curve) {
    return curve == TempoCurveType::LinearRamp ? "linear_ramp" : "step";
}

inline TempoCurveType tempoCurveTypeFromString(const std::string& str) {
    if (str == "linear_ramp" || str == "linear") return TempoCurveType::LinearRamp;
    return TempoCurveType::Step;
}

struct TempoEvent {
    std::string id;
    double startBeat{0.0};
    double bpm{120.0};
    TempoCurveType curveType{TempoCurveType::Step};
};

struct TimeSignatureEvent {
    std::string id;
    double startBeat{0.0};
    int numerator{4};
    int denominator{4};
};

/**
 * A time signature without its identity: the two numbers, and nothing that owns
 * memory.
 *
 * R25 sitting 2. `TimeSignatureEvent` carries a `std::string id`, so returning
 * one by value constructs and destroys a string. The metronome did that twice a
 * block on the audio thread. The id is a thing the EDITOR needs, to know which
 * event a user clicked; the audio path only ever reads the numerator and the
 * denominator, and should not be handed something it has to free.
 */
struct TimeSignatureValue {
    int numerator{4};
    int denominator{4};
    /** Where the signature in force began. The metronome needs it to know which
        beat of the bar it is on; it is a double, so it costs nothing to carry. */
    double startBeat{0.0};
};

/** How many quarter-note beats one bar of this signature lasts.

    One definition, here, because two copies of it drift: 6/8 is three beats, not
    six, and a copy that forgot the denominator would draw bar lines in the wrong
    place while the metronome accented the right one. TimeConverter's
    calculateBeatsPerMeasure calls this. */
inline double beatsPerBarFor(int numerator, int denominator) {
    int num = (numerator > 0) ? numerator : 4;
    int den = (denominator > 0) ? denominator : 4;
    return static_cast<double>(num) * (4.0 / static_cast<double>(den));
}

/** Where a beat falls in the bar count a musician would read off the page. */
struct BarPosition {
    int bar{1};                 // bar 1 is the first bar, not bar 0
    double beatInBar{0.0};      // 0.0 is the downbeat
    int numerator{4};
    int denominator{4};
};

struct TimeSignatureMap {
    std::vector<TimeSignatureEvent> events;

    void sortEvents() {
        std::sort(events.begin(), events.end(), [](const TimeSignatureEvent& a, const TimeSignatureEvent& b) {
            if (a.startBeat != b.startBeat) return a.startBeat < b.startBeat;
            return a.id < b.id;
        });
    }

    /** The numbers only, allocating nothing. The one the audio path calls. */
    TimeSignatureValue valueAtBeat(double beat, int defaultNum = 4, int defaultDen = 4) const {
        if (events.empty()) return { defaultNum, defaultDen, 0.0 };
        if (beat < events.front().startBeat) {
            return { defaultNum, defaultDen, 0.0 };
        }
        for (int i = static_cast<int>(events.size()) - 1; i >= 0; --i) {
            const auto& e = events[static_cast<size_t>(i)];
            if (e.startBeat <= beat) return { e.numerator, e.denominator, e.startBeat };
        }
        const auto& f = events.front();
        return { f.numerator, f.denominator, f.startBeat };
    }

    /** Which bar a beat is in, counting through every signature change on the way.

        F32c s3. The GUI used to divide the beat by the project's ONE numerator --
        and the ruler divided it by a hardcoded 4 -- while the metronome had been
        asking this map since F32. The bar number on screen and the bar the
        accent fell on were two different answers to the same question.

        A signature change STARTS A BAR. If the previous signature had not
        finished its bar when the change arrives, that bar is short, which is what
        a score does and what every DAW does; the alternative is a bar line that
        drifts off the change for the rest of the song. */
    BarPosition barAtBeat(double beat, int defaultNum = 4, int defaultDen = 4) const {
        BarPosition pos;
        pos.numerator = defaultNum;
        pos.denominator = defaultDen;

        double cursor = 0.0;      // beat the signature in force began on
        int barsBefore = 0;       // whole bars before `cursor`
        for (const auto& e : events) {
            if (e.startBeat <= 0.0) {
                pos.numerator = e.numerator;
                pos.denominator = e.denominator;
                continue;
            }
            if (beat < e.startBeat) break;
            double per = beatsPerBarFor(pos.numerator, pos.denominator);
            if (per > 0.0) barsBefore += static_cast<int>(std::ceil((e.startBeat - cursor) / per - 1e-9));
            cursor = e.startBeat;
            pos.numerator = e.numerator;
            pos.denominator = e.denominator;
        }

        double per = beatsPerBarFor(pos.numerator, pos.denominator);
        double into = (beat > cursor) ? (beat - cursor) : 0.0;
        int barsIn = (per > 0.0) ? static_cast<int>(std::floor(into / per + 1e-9)) : 0;
        pos.bar = barsBefore + barsIn + 1;
        pos.beatInBar = into - static_cast<double>(barsIn) * per;
        return pos;
    }

    /** The beat a bar begins on -- the inverse of barAtBeat. Bar 1 is beat 0. */
    double beatForBar(int bar, int defaultNum = 4, int defaultDen = 4) const {
        if (bar <= 1) return 0.0;
        int barsWanted = bar - 1;   // how many whole bars to walk past
        double cursor = 0.0;
        int num = defaultNum, den = defaultDen;
        for (const auto& e : events) {
            if (e.startBeat <= 0.0) { num = e.numerator; den = e.denominator; continue; }
            double per = beatsPerBarFor(num, den);
            int barsHere = (per > 0.0) ? static_cast<int>(std::ceil((e.startBeat - cursor) / per - 1e-9)) : 0;
            if (barsWanted < barsHere) return cursor + static_cast<double>(barsWanted) * per;
            barsWanted -= barsHere;
            cursor = e.startBeat;
            num = e.numerator; den = e.denominator;
        }
        return cursor + static_cast<double>(barsWanted) * beatsPerBarFor(num, den);
    }

    TimeSignatureEvent getTimeSignatureAtBeat(double beat, int defaultNum = 4, int defaultDen = 4) const {
        if (events.empty()) return {"default", 0.0, defaultNum, defaultDen};
        if (beat < events.front().startBeat) return {"default", 0.0, defaultNum, defaultDen};
        for (int i = static_cast<int>(events.size()) - 1; i >= 0; --i) {
            if (events[static_cast<size_t>(i)].startBeat <= beat) return events[static_cast<size_t>(i)];
        }
        return events.front();
    }
};

namespace Detail {

inline double rampSegmentSeconds(double segStart, double segEnd, double b0, double b1, double m0, double m1) {
    double span = b1 - b0;
    if (span <= 1e-9) return (segEnd - segStart) * (60.0 / m0);
    double bpmStart = m0 + ((segStart - b0) / span) * (m1 - m0);
    double bpmEnd = m0 + ((segEnd - b0) / span) * (m1 - m0);
    double k = (m1 - m0) / span;
    if (std::abs(k) < 1e-9) return (segEnd - segStart) * (60.0 / m0);
    return (60.0 / k) * std::log(bpmEnd / bpmStart);
}

inline double rampBeatForSeconds(double remainingSec, double currentBeat, double b0, double b1, double m0, double m1) {
    double span = b1 - b0;
    if (span <= 1e-9) return currentBeat + remainingSec * (m0 / 60.0);
    double startBpm = m0 + ((currentBeat - b0) / span) * (m1 - m0);
    double k = (m1 - m0) / span;
    if (std::abs(k) < 1e-9) return currentBeat + remainingSec * (startBpm / 60.0);
    double bpmAtTarget = startBpm * std::exp(k * remainingSec / 60.0);
    return currentBeat + (bpmAtTarget - startBpm) / k;
}

} // namespace Detail

struct TempoMap {
    std::vector<TempoEvent> events;

    void sortEvents() {
        std::sort(events.begin(), events.end(), [](const TempoEvent& a, const TempoEvent& b) {
            if (a.startBeat != b.startBeat) return a.startBeat < b.startBeat;
            return a.id < b.id;
        });
    }

    double getBpmAtBeat(double beat, double defaultBpm = 120.0) const {
        if (events.empty()) return defaultBpm > 0.0 ? defaultBpm : 120.0;
        if (beat < events.front().startBeat) return events.front().bpm;
        for (size_t i = 0; i < events.size(); ++i) {
            if (i + 1 == events.size() || beat < events[i + 1].startBeat) {
                const auto& curr = events[i];
                if (curr.curveType == TempoCurveType::LinearRamp && i + 1 < events.size()) {
                    const auto& next = events[i + 1];
                    double span = next.startBeat - curr.startBeat;
                    if (span > 1e-9) return curr.bpm + ((beat - curr.startBeat) / span) * (next.bpm - curr.bpm);
                }
                return curr.bpm;
            }
        }
        return events.back().bpm;
    }

    double beatsToSecondsSpan(double startBeat, double endBeat, double defaultBpm = 120.0) const {
        if (endBeat <= startBeat) return 0.0;
        if (events.empty()) return (endBeat - startBeat) * (60.0 / (defaultBpm > 0.0 ? defaultBpm : 120.0));
        
        double totalSec = 0.0;
        double b0 = startBeat, b1 = endBeat;
        if (b0 < events.front().startBeat) {
            double segEnd = std::min(b1, events.front().startBeat);
            totalSec += (segEnd - b0) * (60.0 / events.front().bpm);
            b0 = segEnd;
        }
        if (b0 >= b1) return totalSec;

        for (size_t i = 0; i < events.size(); ++i) {
            double evStart = events[i].startBeat;
            double evEnd = (i + 1 < events.size()) ? events[i + 1].startBeat : 1e12;
            if (b1 <= evStart || b0 >= evEnd) continue;
            
            double segStart = std::max(b0, evStart);
            double segEnd = std::min(b1, evEnd);
            if (segEnd <= segStart) continue;

            const auto& curr = events[i];
            if (curr.curveType == TempoCurveType::LinearRamp && i + 1 < events.size()) {
                totalSec += Detail::rampSegmentSeconds(segStart, segEnd, curr.startBeat, events[i + 1].startBeat, curr.bpm, events[i + 1].bpm);
            } else {
                totalSec += (segEnd - segStart) * (60.0 / curr.bpm);
            }
        }
        return totalSec;
    }

    double beatsToSeconds(double targetBeat, double defaultBpm = 120.0) const {
        return beatsToSecondsSpan(0.0, targetBeat, defaultBpm);
    }

    double secondsToBeats(double seconds, double defaultBpm = 120.0) const {
        if (seconds <= 0.0) return 0.0;
        if (events.empty()) return seconds * ((defaultBpm > 0.0 ? defaultBpm : 120.0) / 60.0);

        double rem = seconds;
        double curBeat = 0.0;
        if (events.front().startBeat > 0.0) {
            double timeToFirst = events.front().startBeat * (60.0 / events.front().bpm);
            if (rem <= timeToFirst) return rem * (events.front().bpm / 60.0);
            rem -= timeToFirst;
            curBeat = events.front().startBeat;
        }

        for (size_t i = 0; i < events.size(); ++i) {
            double evStart = events[i].startBeat;
            double evEnd = (i + 1 < events.size()) ? events[i + 1].startBeat : 1e12;
            if (curBeat < evStart) curBeat = evStart;

            const auto& curr = events[i];
            bool isRamp = (curr.curveType == TempoCurveType::LinearRamp && i + 1 < events.size());
            double segSec = isRamp ? Detail::rampSegmentSeconds(curBeat, evEnd, curr.startBeat, events[i + 1].startBeat, curr.bpm, events[i + 1].bpm)
                                   : (evEnd - curBeat) * (60.0 / curr.bpm);

            if (rem <= segSec) {
                return isRamp ? Detail::rampBeatForSeconds(rem, curBeat, curr.startBeat, events[i + 1].startBeat, curr.bpm, events[i + 1].bpm)
                              : curBeat + rem * (curr.bpm / 60.0);
            }
            rem -= segSec;
            curBeat = evEnd;
        }
        return curBeat + rem * (events.back().bpm / 60.0);
    }

    /** The beat reached after `seconds` more of playback, starting at `fromBeat`.
        A negative `seconds` walks backwards along the same map, which is what a
        latency compensation or a clip length measured in seconds actually needs.

        This is the one place the "move a position by an amount of time" question
        is answered; TimeConverter::advanceSeconds is this function under its
        lock. Beats before 0 are the count-in, before the map begins, and run at
        the tempo in force at beat 0.

        Precondition: `events` is sorted -- the state keeps it so, and every
        command that touches it calls sortEvents(). */
    /** F57 s2: seconds from `beat` up to beat 0 when `beat` is before the song
        (a count-in, or a take compensated earlier than the first beat), at the
        tempo in force at beat 0 -- the same rule as advanceSeconds below.
        0 for a beat at or after 0. */
    double secondsBeforeZero(double beat, double defaultBpm = 120.0) const {
        return beat < 0.0 ? -beat * (60.0 / getBpmAtBeat(0.0, defaultBpm)) : 0.0;
    }

    double advanceSeconds(double fromBeat, double seconds, double defaultBpm = 120.0) const {
        double zeroBpm = getBpmAtBeat(0.0, defaultBpm);
        double from = (fromBeat >= 0.0) ? beatsToSeconds(fromBeat, defaultBpm)
                                        : fromBeat * (60.0 / zeroBpm);
        double target = from + seconds;
        if (target >= 0.0) return secondsToBeats(target, defaultBpm);
        return target * (zeroBpm / 60.0);
    }

    /** How many beats long a stretch of `seconds` is, laid down from `fromBeat`.
        A four-second clip is not a fixed number of beats: where it starts decides. */
    double beatsSpanForSeconds(double fromBeat, double seconds, double defaultBpm = 120.0) const {
        return advanceSeconds(fromBeat, seconds, defaultBpm) - fromBeat;
    }

    double beatsToSamples(double beat, double sampleRate, double defaultBpm = 120.0) const {
        return beatsToSeconds(beat, defaultBpm) * sampleRate;
    }

    double samplesToBeats(double samples, double sampleRate, double defaultBpm = 120.0) const {
        if (sampleRate <= 0.0) return 0.0;
        return secondsToBeats(samples / sampleRate, defaultBpm);
    }
};

} // namespace MusiqueBox
