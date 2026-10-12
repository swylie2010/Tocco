#pragma once

/**
 * RealTimeTripwireReporter.h — the thread that reads what the audio thread wrote.
 *
 * The tripwire records a violation into a lock-free ring and returns; it does no
 * work on the thread it is watching. Somebody else has to do the work, and this
 * is that somebody: one background thread that drains the ring, folds identical
 * faults together, and writes a bounded summary to disk.
 *
 * WHY IT FOLDS AND WHY IT IS BOUNDED. An allocation on the audio path happens
 * once per block — about 86 times a second at 512 samples and 44.1 kHz. The
 * previous design wrote one entry, with a full stack backtrace, per occurrence.
 * On Sowily's machine that file had reached 629 MB and 292,000 entries, and no
 * human had ever read a line of it. A fault repeated 200,000 times is one fault
 * with a big number beside it, which is the shape a person can act on, and the
 * shape this writes.
 *
 * ONE OWNER. `start()` is called once by the application; the reporter is the
 * only drainer of the ring. A self-test installs its own handler instead of
 * draining, so the two never compete for the same record.
 */

#include <cstdint>
#include <string>

namespace juce { class File; }

namespace MusiqueBox {

class RealTimeTripwireReporter {
public:
    /** Begins draining. Does nothing, twice, if already running or if this build
        has no tripwire machinery. Safe to call before any audio starts. */
    static void start();

    /** Stops the thread and writes whatever is still folded up. Called on the way
        out; safe if `start` never ran. */
    static void stop();

    /** The one-line summary a person would want: how many faults, how many
        distinct, and the worst one. Empty when there have been none. Reads the
        counters, not the file, so it is honest even if the disk is full. */
    static std::string summary();

    /** Where the summary is written. Exposed so a test can assert the file is
        bounded rather than guessing the path. */
    static juce::File logFile();

    /** Above this the log is replaced rather than appended to. A tripwire log
        that fills a disk is a bug of the same family as the one it reports. */
    static constexpr std::int64_t kMaxLogBytes = 2 * 1024 * 1024;
};

} // namespace MusiqueBox
