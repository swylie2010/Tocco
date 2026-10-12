#pragma once

/**
 * RtViolationCapture.h — collecting tripwire violations inside a test, without
 * committing one.
 *
 * The violation handler runs ON the offending thread, inside the violation it is
 * reporting, so it is bound by the same rule as the code it watches: no
 * allocation, no lock, no file I/O. That rules out the obvious
 * `std::vector<std::string>`. Records land in a preallocated array of PODs; the
 * strings are built afterwards, on the thread that asked.
 *
 * It also has to exist at all: in a `TOCCO_TESTING` build a violation with no
 * handler registered aborts the process. That is correct — R25 exists because a
 * violation could be logged and forgotten — and it means any test that means to
 * provoke one must install a handler first.
 *
 * Shared by the R25 tests rather than copied into each: two copies of a
 * measuring instrument drift, and then two tests disagree about what happened.
 */

#include <common/RealTimeTripwire.h>

#include <algorithm>
#include <atomic>
#include <string>
#include <vector>

namespace ToccoTest {

/** Distinct faults kept, not raw records.
 *
 *  FOUND THE HARD WAY, R25 sitting 2. The first version kept the first 64
 *  records. A fault that happens eleven times a block filled all 64 slots inside
 *  six blocks, and the pass-writer file creation that fires once every two
 *  hundred blocks -- a far more serious fault -- was never recorded at all. An
 *  instrument that a common fault can blind to a rare one is not an instrument.
 *
 *  So a record is folded into its identity on arrival: same class, same
 *  operation, same site, one entry with a count. Sixty-four DISTINCT faults is
 *  more than any audio path should be able to produce. */
inline constexpr int kRtCaptureDistinct = 64;

struct RtFoldedViolation {
    RtViolationRecord record{};
    int count{0};
};

inline RtFoldedViolation gRtFolded[kRtCaptureDistinct];
inline std::atomic<int> gRtDistinct{0};
inline std::atomic<int> gRtSeen{0};
inline std::atomic<int> gRtUnfoldable{0};
inline std::atomic<bool> gRtAllThreads{false};
inline std::atomic<std::uint64_t> gRtOwnerThread{0};

/** The identity of a fault: the three static strings, compared by pointer.
    They are literals, so two reports of the same fault carry the same pointers,
    and a pointer compare needs no allocation -- which matters, because this runs
    on the thread that just violated. */
inline bool sameFault(const RtViolationRecord& a, const RtViolationRecord& b) {
    return a.kind == b.kind && a.what == b.what && a.site == b.site;
}

inline void rtCaptureHandler(const RtViolationRecord& record) {
    if (!gRtAllThreads.load(std::memory_order_relaxed)
        && record.threadId != gRtOwnerThread.load(std::memory_order_relaxed)) {
        return;
    }
    gRtSeen.fetch_add(1, std::memory_order_relaxed);

    const int known = gRtDistinct.load(std::memory_order_relaxed);
    for (int i = 0; i < known && i < kRtCaptureDistinct; ++i) {
        if (sameFault(gRtFolded[i].record, record)) {
            ++gRtFolded[i].count;
            return;
        }
    }
    if (known >= kRtCaptureDistinct) {
        gRtUnfoldable.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    gRtFolded[known].record = record;
    gRtFolded[known].count = 1;
    gRtDistinct.store(known + 1, std::memory_order_relaxed);
}

/**
 * Installs the capture for one test and puts back whatever was listening before.
 *
 * `allThreads` decides whose violations count. The default is this thread only,
 * which is what a single-threaded render loop wants. A test that deliberately
 * runs a second thread against the engine sets it true, because a violation on
 * that thread is exactly what it is looking for.
 */
class RtCapture {
public:
    explicit RtCapture(bool allThreads = false) {
        mPrevious = rtGetViolationHandler();
        gRtSeen.store(0, std::memory_order_relaxed);
        gRtDistinct.store(0, std::memory_order_relaxed);
        gRtUnfoldable.store(0, std::memory_order_relaxed);
        gRtOwnerThread.store(rtCurrentThreadId(), std::memory_order_relaxed);
        gRtAllThreads.store(allThreads, std::memory_order_relaxed);
        rtSetViolationHandler(&rtCaptureHandler);
    }

    ~RtCapture() { rtSetViolationHandler(mPrevious); }

    RtCapture(const RtCapture&) = delete;
    RtCapture& operator=(const RtCapture&) = delete;

    /** Every violation seen, folded or not. This is the number the rule is about:
        the rule says none, not "few kinds". */
    int count() const { return gRtSeen.load(std::memory_order_relaxed); }

    /** How many different faults were committed. */
    int distinct() const { return std::min(gRtDistinct.load(std::memory_order_relaxed), kRtCaptureDistinct); }

    /** Violations whose fault did not fit the table. Non-zero means the listing
        is incomplete AS A LIST OF KINDS, which is a much louder problem than
        running out of room for repeats. */
    int kindsNotListed() const { return gRtUnfoldable.load(std::memory_order_relaxed); }

    /** One entry per DISTINCT fault, not one per occurrence. A test asking "how
        many allocations" wants `countOfKind`; a test asking "which faults" wants
        this. Conflating them is how a folded repeat reads as a single event. */
    std::vector<RtViolationRecord> records() const {
        std::vector<RtViolationRecord> out;
        for (const auto& entry : folded()) out.push_back(entry.record);
        return out;
    }

    /** How many violations of one class happened, repeats included. */
    int countOfKind(const char* kind) const {
        int total = 0;
        for (const auto& entry : folded()) {
            if (entry.record.kind != nullptr && kind != nullptr
                && std::string(entry.record.kind) == kind) {
                total += entry.count;
            }
        }
        return total;
    }

    std::vector<RtFoldedViolation> folded() const {
        return std::vector<RtFoldedViolation>(gRtFolded, gRtFolded + distinct());
    }

    /** Every distinct fault, worst first, as the sentence a failing test prints. */
    std::string describe() const {
        if (count() == 0) return "no real-time violations";
        auto entries = folded();
        std::sort(entries.begin(), entries.end(),
                  [](const RtFoldedViolation& a, const RtFoldedViolation& b) { return a.count > b.count; });
        std::string out = std::to_string(count()) + " violation(s) in "
                        + std::to_string(distinct()) + " distinct fault(s)";
        if (kindsNotListed() > 0) {
            out += " (" + std::to_string(kindsNotListed()) + " more of OTHER kinds not listed)";
        }
        out += ":";
        for (const auto& entry : entries) {
            out += static_cast<char>(10);
            out += "  x" + std::to_string(entry.count) + "  "
                 + (entry.record.kind != nullptr ? entry.record.kind : "?") + " ("
                 + (entry.record.what != nullptr ? entry.record.what : "?") + ") in "
                 + (entry.record.site != nullptr ? entry.record.site : "?");
        }
        return out;
    }

private:
    RtViolationHandler mPrevious{nullptr};
};

} // namespace ToccoTest
