#pragma once
/* ---------------------------------------------------------------------------
   F73 stage 2 -- how long the audio callback takes, and how regularly it comes.

   WHY THIS EXISTS. F53 reported "0 dropouts" from the sound device's own count.
   On Windows (WASAPI) JUCE's count is of INPUT discontinuities only: with no
   input device it is "unknown", and a playback block the engine finished late is
   counted by nothing at all (juce_WASAPI_windows.cpp, getXRunCount). So Tocco
   could not say whether IT was ever late. This records, for every block the
   device asks for:
     - DURATION: how long Tocco's own processing took. A block that took longer
       than the time it covers (its PERIOD = samples / sample rate) is LATE: the
       device ran out of sound unless its own buffer hid it. Late blocks are
       product-caused by definition.
     - INTERVAL: the time since the previous block started. A gap over twice the
       period means the device or Windows was late to ask (or Tocco was late
       before it): reported separately, never merged with lateness.
   The device's own count stays in the report beside these, labelled for what it
   counts. Three numbers, three causes.

   AUDIO-THREAD RULES. recordBlock() is called once per device block: it reads
   the high-resolution clock, does integer arithmetic and relaxed atomic stores.
   No allocation, no lock, no I/O. Readers (message thread, agent) take a
   snapshot of the atomics; a snapshot taken mid-block can be off by one block,
   which is noise in counts of thousands.

   PERCENTILES. Durations go into fixed 50-microsecond buckets (0 to 20 ms, then
   one overflow bucket), so the p95 reported is the upper edge of its bucket:
   true to within 50 us, and said so in the report.
   --------------------------------------------------------------------------- */

#include <array>
#include <atomic>
#include <cstdint>
#include <juce_core/juce_core.h>

namespace MusiqueBox {

struct CallbackTimingSnapshot {
    int64_t blocks{0};
    int64_t lateBlocks{0};          // duration > period
    int64_t gapBlocks{0};           // interval > 2 x period
    int64_t durationMaxMicros{0};
    int64_t durationP50Micros{-1};  // -1 = no blocks yet
    int64_t durationP95Micros{-1};
    int64_t durationP99Micros{-1};
    int64_t longestIntervalMicros{0};
    int64_t periodMicros{0};        // of the most recent block
    int64_t bucketMicros{0};        // the percentile resolution
};

class CallbackTiming {
public:
    static constexpr int64_t kBucketMicros = 50;
    static constexpr int kBuckets = 400;   // 0..20 ms, then the overflow bucket

    /** Call at the very start of a device block; returns the tick to hand to recordBlock. */
    static int64_t now() noexcept { return juce::Time::getHighResolutionTicks(); }

    /** One finished block. `startTicks` is now() taken at its start. Audio thread only. */
    void recordBlock(int64_t startTicks, int numSamples, double sampleRate) noexcept {
        const int64_t end = now();
        const int64_t durationUs = ticksToMicros(end - startTicks);
        const int64_t periodUs = sampleRate > 0.0
            ? static_cast<int64_t>(1.0e6 * static_cast<double>(numSamples) / sampleRate) : 0;
        mPeriodMicros.store(periodUs, std::memory_order_relaxed);
        mBlocks.fetch_add(1, std::memory_order_relaxed);
        if (periodUs > 0 && durationUs > periodUs) mLate.fetch_add(1, std::memory_order_relaxed);
        raiseTo(mDurationMax, durationUs);
        mBuckets[static_cast<size_t>(bucketFor(durationUs))].fetch_add(1, std::memory_order_relaxed);
        const int64_t previous = mLastStart.exchange(startTicks, std::memory_order_relaxed);
        if (previous != 0) recordInterval(ticksToMicros(startTicks - previous), periodUs);
    }

    /** Forget everything (a new device, or a test starting clean). Not on the audio thread. */
    void reset() noexcept {
        mBlocks.store(0); mLate.store(0); mGaps.store(0); mDurationMax.store(0);
        mLongestInterval.store(0); mLastStart.store(0); mPeriodMicros.store(0);
        for (auto& b : mBuckets) b.store(0, std::memory_order_relaxed);
    }

    /** The interval clock restarts: the next block's gap is not measured (a device
        that was stopped on purpose did not "gap"). Safe from any thread. */
    void restartIntervalClock() noexcept { mLastStart.store(0, std::memory_order_relaxed); }

    CallbackTimingSnapshot snapshot() const noexcept {
        CallbackTimingSnapshot s;
        s.blocks = mBlocks.load(std::memory_order_relaxed);
        s.lateBlocks = mLate.load(std::memory_order_relaxed);
        s.gapBlocks = mGaps.load(std::memory_order_relaxed);
        s.durationMaxMicros = mDurationMax.load(std::memory_order_relaxed);
        s.longestIntervalMicros = mLongestInterval.load(std::memory_order_relaxed);
        s.periodMicros = mPeriodMicros.load(std::memory_order_relaxed);
        s.bucketMicros = kBucketMicros;
        std::array<int64_t, kBuckets + 1> counts{};
        int64_t total = 0;
        for (size_t i = 0; i < counts.size(); ++i) total += (counts[i] = mBuckets[i].load(std::memory_order_relaxed));
        s.durationP50Micros = percentile(counts, total, 0.50);
        s.durationP95Micros = percentile(counts, total, 0.95);
        s.durationP99Micros = percentile(counts, total, 0.99);
        return s;
    }

private:
    // Not a function-local static: its first use would take the C++ runtime's init lock on the audio thread.
    int64_t ticksToMicros(int64_t ticks) const noexcept {
        return static_cast<int64_t>(static_cast<double>(ticks) * mMicrosPerTick);
    }
    static int bucketFor(int64_t micros) noexcept {
        if (micros < 0) return 0;
        const int64_t b = micros / kBucketMicros;
        return b >= kBuckets ? kBuckets : static_cast<int>(b);
    }
    static void raiseTo(std::atomic<int64_t>& target, int64_t value) noexcept {
        int64_t seen = target.load(std::memory_order_relaxed);
        while (value > seen && !target.compare_exchange_weak(seen, value, std::memory_order_relaxed)) {}
    }
    void recordInterval(int64_t intervalUs, int64_t periodUs) noexcept {
        raiseTo(mLongestInterval, intervalUs);
        if (periodUs > 0 && intervalUs > 2 * periodUs) mGaps.fetch_add(1, std::memory_order_relaxed);
    }
    /** Upper edge of the bucket holding the q-th block (overflow = the measured maximum). */
    int64_t percentile(const std::array<int64_t, kBuckets + 1>& counts, int64_t total, double q) const noexcept {
        if (total <= 0) return -1;
        const int64_t rank = static_cast<int64_t>(q * static_cast<double>(total - 1)) + 1;
        int64_t seen = 0;
        for (size_t i = 0; i < counts.size(); ++i) {
            seen += counts[i];
            if (seen >= rank)
                return i == kBuckets ? mDurationMax.load(std::memory_order_relaxed)
                                     : static_cast<int64_t>(i + 1) * kBucketMicros;
        }
        return mDurationMax.load(std::memory_order_relaxed);
    }

    const double mMicrosPerTick{1.0e6 / static_cast<double>(juce::Time::getHighResolutionTicksPerSecond())};
    std::atomic<int64_t> mBlocks{0}, mLate{0}, mGaps{0}, mDurationMax{0};
    std::atomic<int64_t> mLongestInterval{0}, mLastStart{0}, mPeriodMicros{0};
    std::array<std::atomic<int64_t>, kBuckets + 1> mBuckets{};
};

} // namespace MusiqueBox
