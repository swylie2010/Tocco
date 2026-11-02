#pragma once
/* ---------------------------------------------------------------------------
   F73 stage 2 -- how long the window's message thread was too busy to answer.

   WHY THIS EXISTS. "Ordinary sessions must not become sluggish" (F73 spec). The
   mute timing F53 added measures one command; it cannot see the window freezing
   for half a second while 255 track lanes repaint, which is what a person feels.
   The window's own timer (MainComponent::timerCallback, 10 or 60 times a second)
   reports each tick here with the interval it was set to. A tick that arrives later
   than that interval means the thread was busy for the difference: nothing could be
   clicked, nothing redrawn.

   WHAT IT KEEPS. Since Tocco started: the longest stall, and how many stalls went
   over 100 ms and over 250 ms. Totals only grow, so a reader compares two
   readings (the qualification harness does) or reads the longest.

   THREADS. tick() on the message thread only; snapshot() from anywhere (atomics).
   --------------------------------------------------------------------------- */

#include <atomic>
#include <cstdint>

namespace MusiqueBox {

struct MessageThreadWatchSnapshot {
    int64_t ticks{0};
    int64_t longestStallMs{0};
    int64_t stallsOver100Ms{0};
    int64_t stallsOver250Ms{0};
};

class MessageThreadWatch {
public:
    /** The timer fired at `nowMs` (juce::Time::getMillisecondCounterHiRes); it was set
        to fire every `expectedMs`. */
    void tick(double nowMs, double expectedMs) noexcept {
        mTicks.fetch_add(1, std::memory_order_relaxed);
        const double previous = mLastTickMs;
        mLastTickMs = nowMs;
        if (previous <= 0.0) return;
        const auto stall = static_cast<int64_t>(nowMs - previous - expectedMs);
        if (stall <= 0) return;
        if (stall > mLongest.load(std::memory_order_relaxed)) mLongest.store(stall, std::memory_order_relaxed);
        if (stall > 100) mOver100.fetch_add(1, std::memory_order_relaxed);
        if (stall > 250) mOver250.fetch_add(1, std::memory_order_relaxed);
    }

    /** A pause that is not a stall (the timer was stopped on purpose). Message thread. */
    void restart() noexcept { mLastTickMs = 0.0; }

    MessageThreadWatchSnapshot snapshot() const noexcept {
        return {mTicks.load(std::memory_order_relaxed), mLongest.load(std::memory_order_relaxed),
                mOver100.load(std::memory_order_relaxed), mOver250.load(std::memory_order_relaxed)};
    }

    void resetForTest() noexcept {
        mTicks = 0; mLongest = 0; mOver100 = 0; mOver250 = 0; mLastTickMs = 0.0;
    }

private:
    double mLastTickMs{0.0};  // message thread only
    std::atomic<int64_t> mTicks{0}, mLongest{0}, mOver100{0}, mOver250{0};
};

/** The one watch the window feeds and the resource report reads. */
inline MessageThreadWatch& messageThreadWatch() {
    static MessageThreadWatch watch;
    return watch;
}

} // namespace MusiqueBox
