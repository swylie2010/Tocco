/**
 * TimeConverter utility providing sample-accurate conversion between
 * musical beats, seconds, and sample indices.
 */
#pragma once
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cmath>
#include <juce_core/juce_core.h>
#include <common/LockFreeSnapshotHandler.h>
#include <common/RealTimeTripwire.h>
#include <common/TempoTable.h>
#include <state/TempoMap.h>

namespace MusiqueBox {

/** Kept as a name callers already use; the arithmetic itself lives in TempoMap.h
    so the bar counter and everyone who asks how long a bar is agree by
    construction rather than by both being edited on the same day. */
inline double calculateBeatsPerMeasure(int numerator, int denominator) {
    return beatsPerBarFor(numerator, denominator);
}

class TimeConverter {
public:
    TimeConverter(double sampleRate = 44100.0, double bpm = 120.0)
        : mSampleRate(44100.0), mBpm(120.0)
    {
        setSampleRate(sampleRate);
        setBpm(bpm);
    }

    void setSampleRate(double rate) {
        // Fallback invalid or uninitialized rates to 44100.0
        double validRate = (rate >= 8000.0) ? rate : 44100.0;
        mSampleRate.store(validRate, std::memory_order_relaxed);
    }

    void setBpm(double bpm) {
        // Clamp BPM to prevent calculation overflows or halts
        double clampedBpm = std::clamp(bpm, 10.0, 999.0);
        mBpm.store(clampedBpm, std::memory_order_relaxed);
        // Deliberately does NOT republish. This is called from
        // AudioEngine::processBlockInternal on every block, on the audio thread;
        // publishing here would allocate and sort there. See the note in
        // TempoTable.h -- the default tempo is not part of the table.
    }

    void setTempoMap(const TempoMap& map) {
        {
            RtCheckedLock<juce::SpinLock> lock(mLock, "TimeConverter SpinLock");
            mTempoMap = map;
            mTempoMap.sortEvents();
        }
        publishTempoTable();
    }

    void setTimeSignatureMap(const TimeSignatureMap& map) {
        {
            RtCheckedLock<juce::SpinLock> lock(mLock, "TimeConverter SpinLock");
            mTimeSigMap = map;
            mTimeSigMap.sortEvents();
        }
        publishTempoTable();
    }

    TempoMap getTempoMap() const {
        RtCheckedLock<juce::SpinLock> lock(mLock, "TimeConverter SpinLock");
        return mTempoMap;
    }

    TimeSignatureMap getTimeSignatureMap() const {
        RtCheckedLock<juce::SpinLock> lock(mLock, "TimeConverter SpinLock");
        return mTimeSigMap;
    }

    double getSampleRate() const { return mSampleRate.load(std::memory_order_relaxed); }
    double getBpm() const { return mBpm.load(std::memory_order_relaxed); }

    double getBpmAtBeat(double beat) const {
        RtCheckedLock<juce::SpinLock> lock(mLock, "TimeConverter SpinLock");
        return mTempoMap.getBpmAtBeat(beat, mBpm.load(std::memory_order_relaxed));
    }

    /** The audio path's version: two ints, no string, nothing to free.
        R25 sitting 2 -- `getTimeSignatureAtBeat` below returns an event whose
        `id` is a std::string, and constructing one on the audio thread allocates. */
    TimeSignatureValue timeSignatureValueAtBeat(double beat) const {
        RtCheckedLock<juce::SpinLock> lock(mLock, "TimeConverter SpinLock");
        return mTimeSigMap.valueAtBeat(beat);
    }

    TimeSignatureEvent getTimeSignatureAtBeat(double beat) const {
        RtCheckedLock<juce::SpinLock> lock(mLock, "TimeConverter SpinLock");
        return mTimeSigMap.getTimeSignatureAtBeat(beat);
    }

    double beatsToSecondsSpan(double startBeat, double endBeat) const {
        RtCheckedLock<juce::SpinLock> lock(mLock, "TimeConverter SpinLock");
        return mTempoMap.beatsToSecondsSpan(startBeat, endBeat, mBpm.load(std::memory_order_relaxed));
    }

    double beatsToSeconds(double beats) const {
        RtCheckedLock<juce::SpinLock> lock(mLock, "TimeConverter SpinLock");
        return mTempoMap.beatsToSeconds(beats, mBpm.load(std::memory_order_relaxed));
    }

    double secondsToBeats(double seconds) const {
        RtCheckedLock<juce::SpinLock> lock(mLock, "TimeConverter SpinLock");
        return mTempoMap.secondsToBeats(seconds, mBpm.load(std::memory_order_relaxed));
    }

    int64_t beatsToSamples(double beats) const {
        return static_cast<int64_t>(std::round(beatsToSeconds(beats) * mSampleRate.load(std::memory_order_relaxed)));
    }

    /** The beat reached after `seconds` more of playback, having started at
        `fromBeat`. Negative seconds walk backwards along the same map, which is
        how a recorded pass is moved earlier to pay back input latency without
        leaving the map to do it.

        Why this exists (R20 s1, generalised by F32c s1): with a tempo map, "how
        many beats is half a second" has no answer that does not say where you
        are. The deleted `samplesToBeats` answered it from beat 0, so a transport
        that advanced with it played the whole song at the tempo of bar 1 and
        ignored every tempo change after it. Every movement of a position along
        the timeline goes through here.

        Beats before 0 are the count-in, which is before the tempo map begins;
        that pre-roll runs at the tempo in force at beat 0, and any part of the
        move that lands past 0 is spent on the map. */
    double advanceSeconds(double fromBeat, double seconds) const {
        RtCheckedLock<juce::SpinLock> lock(mLock, "TimeConverter SpinLock");
        return mTempoMap.advanceSeconds(fromBeat, seconds, mBpm.load(std::memory_order_relaxed));
    }

    /** The beat reached after `samples` more samples, starting at `fromBeat`.
        A negative count walks backwards; zero stays put. */
    double advanceBeats(double fromBeat, int64_t samples) const {
        const double sr = mSampleRate.load(std::memory_order_relaxed);
        if (sr <= 0.0 || samples == 0) return fromBeat;
        return advanceSeconds(fromBeat, static_cast<double>(samples) / sr);
    }

    int64_t secondsToSamples(double seconds) const {
        return static_cast<int64_t>(std::round(seconds * mSampleRate.load(std::memory_order_relaxed)));
    }

    double samplesToSeconds(int64_t samples) const {
        return static_cast<double>(samples) / mSampleRate.load(std::memory_order_relaxed);
    }

    /**
     * The tempo data as the audio thread may read it: an immutable table adopted
     * for the length of one block. No lock, because there is nothing to lock --
     * the table cannot change while it is held.
     *
     * WHY A SEPARATE TYPE rather than making the ordinary accessors lock-free.
     * The two callers have genuinely different contracts. The editor needs the
     * value that is true NOW, the instant after a drag changed it. The audio
     * thread needs a value that will not be reclaimed underneath it, and would
     * rather be one block stale than wait. Pretending one function could serve
     * both is what put a SpinLock on the audio path in the first place.
     *
     * It is also a guard rail. The ordinary accessors still take the lock, and
     * that lock is routed through `RtCheckedLock`, so an audio-path call site
     * that was missed does not quietly keep working -- it reports itself by name.
     */
    class AudioTempoView {
    public:
        AudioTempoView(const TempoTable* table, double sampleRate, double defaultBpm)
            : mTable(table), mSampleRate(sampleRate), mDefaultBpm(defaultBpm) {}

        /** False before anything has been published. Every accessor below still
            answers -- with plain constant-tempo arithmetic -- so no caller has to
            branch on it. */
        bool hasTable() const { return mTable != nullptr; }

        double bpmAtBeat(double beat) const {
            return mTable != nullptr ? mTable->bpmAtBeat(beat, mDefaultBpm) : mDefaultBpm;
        }

        TimeSignatureValue timeSignatureValueAtBeat(double beat) const {
            return mTable != nullptr ? mTable->timeSignatureValueAtBeat(beat) : TimeSignatureValue{};
        }

        double beatsToSeconds(double beats) const {
            return mTable != nullptr ? mTable->beatsToSeconds(beats, mDefaultBpm)
                                     : beats * (60.0 / mDefaultBpm);
        }

        double secondsToBeats(double seconds) const {
            return mTable != nullptr ? mTable->secondsToBeats(seconds, mDefaultBpm)
                                     : seconds * (mDefaultBpm / 60.0);
        }

        double beatsToSecondsSpan(double startBeat, double endBeat) const {
            if (endBeat <= startBeat) return 0.0;
            return mTable != nullptr ? mTable->beatsToSecondsSpan(startBeat, endBeat, mDefaultBpm)
                                     : (endBeat - startBeat) * (60.0 / mDefaultBpm);
        }

        /** The beat reached after `seconds` more, starting at `fromBeat`. Same
            rule as `TimeConverter::advanceSeconds`, count-in included: beats
            before 0 run at the tempo in force at beat 0, and a negative amount
            walks backwards along the same map. */
        double advanceSeconds(double fromBeat, double seconds) const {
            const double from = (fromBeat >= 0.0) ? beatsToSeconds(fromBeat)
                                                  : fromBeat * (60.0 / bpmAtBeat(0.0));
            const double target = from + seconds;
            if (target >= 0.0) return secondsToBeats(target);
            return target * (bpmAtBeat(0.0) / 60.0);
        }

        /** The beat reached after `samples` more samples, starting at `fromBeat`. */
        double advanceBeats(double fromBeat, int64_t samples) const {
            if (mSampleRate <= 0.0 || samples == 0) return fromBeat;
            return advanceSeconds(fromBeat, static_cast<double>(samples) / mSampleRate);
        }

        int64_t beatsToSamples(double beats) const {
            return static_cast<int64_t>(std::round(beatsToSeconds(beats) * mSampleRate));
        }

    private:
        const TempoTable* mTable;
        double mSampleRate;
        double mDefaultBpm;
    };

    /** AUDIO THREAD, once at the top of a block. Takes whatever the message
        thread has published since the last block, so everything the block reads
        afterwards comes from one table and the tempo cannot change mid-block. */
    void adoptTempoForBlock() { mTables.updateAndGet(); }

    /** AUDIO THREAD. The table adopted for this block. */
    AudioTempoView audioView() const {
        const TempoTable* table = mTables.get();
        if (table == nullptr) {
            // The very first block, before adoptTempoForBlock has ever run.
            // Adopting here is safe for the same reason it is safe there: only
            // the audio thread calls this.
            table = const_cast<LockFreeSnapshotHandler<TempoTable>&>(mTables).updateAndGet();
        }
        return AudioTempoView(table, getSampleRate(), getBpm());
    }

    /** MESSAGE THREAD. Rebuilds the immutable table from the master copies and
        publishes it. The sort and the integration happen HERE, off the audio
        thread -- which is the point: setTempoMap used to do both under the lock
        the audio thread was spinning on, on every tick of a tempo-node drag. */
    void publishTempoTable() {
        auto* table = new TempoTable();
        {
            RtCheckedLock<juce::SpinLock> lock(mLock, "TimeConverter SpinLock");
            table->tempo = mTempoMap;
            table->timeSig = mTimeSigMap;
        }
        table->build();
        mTables.publish(table);
    }

private:
    std::atomic<double> mSampleRate;
    std::atomic<double> mBpm;
    mutable juce::SpinLock mLock;
    TempoMap mTempoMap;
    TimeSignatureMap mTimeSigMap;

    /** The published tempo tables: written by the message thread, adopted by the
        audio thread, reclaimed by the message thread. R25 sitting 2 rule 5. */
    LockFreeSnapshotHandler<TempoTable> mTables;
};

} // namespace MusiqueBox
