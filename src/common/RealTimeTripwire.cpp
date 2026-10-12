/**
 * RealTimeTripwire.cpp — the seams, the ring, and the counters.
 *
 * See RealTimeTripwire.h for what this instrument is and why it looks like this.
 * The only thing worth repeating here is the constraint every line below obeys:
 * this code runs ON the audio thread, inside the violation it is reporting, so
 * it may not allocate, may not lock, and may not touch a file. That is why the
 * ring is a fixed array of PODs claimed with a compare-and-swap, and why nothing
 * here builds a string.
 */
#include "RealTimeTripwire.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <new>

#if defined(_MSC_VER) && defined(_DEBUG)
#include <crtdbg.h>
#endif

namespace MusiqueBox {

namespace {
/** Handed out one per thread, on first use. Starts at 1 so that zero can mean
    "no thread" in a record that was never filled in. */
std::atomic<std::uint64_t> gNextThreadId{1};
} // namespace

std::uint64_t rtCurrentThreadId() {
    thread_local std::uint64_t id = gNextThreadId.fetch_add(1, std::memory_order_relaxed);
    return id;
}

bool rtAllocationSeamCoversCHeap() {
#if TOCCO_RT_VERIFY_AVAILABLE && defined(_MSC_VER) && defined(_DEBUG)
    return true;   // the CRT allocation hook below is installed
#else
    return false;
#endif
}

} // namespace MusiqueBox

#if TOCCO_RT_VERIFY_AVAILABLE

namespace MusiqueBox {

thread_local bool gRealTimeTripwireActive = false;

namespace {

/** The function that armed this thread's innermost scope. Read only when an
    allocation violation has to be attributed to something. */
thread_local const char* gArmedSite = "<not armed>";

/** True while this thread is inside `rtReportViolation`. The reporting path is
    itself code, and a handler is someone else's code; without this a handler
    that allocates would report a violation that reports a violation forever. */
thread_local bool gReporting = false;

/** Sized so that one badly behaved audio block cannot lose the first fault it
    committed while filling the ring with the two hundredth. A power of two so the
    index wrap is a mask. */
constexpr std::uint64_t kRingSize = 512;

struct Slot {
    RtViolationRecord record{};
    /** Zero when empty; otherwise the claimed ticket plus one, published last so
        a consumer never reads a half-written record. */
    std::atomic<std::uint64_t> stamp{0};
};

Slot gRing[kRingSize];
std::atomic<std::uint64_t> gClaimed{0};   // next ticket a producer may take
std::atomic<std::uint64_t> gDrained{0};   // next ticket the consumer will read
std::atomic<std::uint64_t> gTotal{0};
std::atomic<std::uint64_t> gDropped{0};
std::atomic<RtViolationHandler> gHandler{nullptr};

/** Claims one ring slot, or reports that the ring is full.
 *
 *  Side effect: advances the shared ticket counter on success. A plain
 *  `fetch_add` would be shorter and wrong — a producer that took a ticket and
 *  then found the ring full would leave a hole the consumer waits on forever.
 *  Returns false and counts a drop instead. */
bool claimSlot(std::uint64_t& ticket) {
    ticket = gClaimed.load(std::memory_order_relaxed);
    for (;;) {
        if (ticket - gDrained.load(std::memory_order_acquire) >= kRingSize) {
            gDropped.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        if (gClaimed.compare_exchange_weak(ticket, ticket + 1,
                                           std::memory_order_acq_rel,
                                           std::memory_order_relaxed)) {
            return true;
        }
    }
}

/** Fills the claimed slot and publishes it. Publishing is the stamp store, and
    it is last, which is the whole reason a consumer may read without a lock. */
void publish(std::uint64_t ticket, const char* kind, const char* what,
             const char* site, std::size_t bytes) {
    Slot& slot = gRing[ticket % kRingSize];
    slot.record.kind = kind;
    slot.record.what = what;
    slot.record.site = site;
    slot.record.bytes = bytes;
    slot.record.threadId = rtCurrentThreadId();
    slot.record.sequence = ticket;
    slot.stamp.store(ticket + 1, std::memory_order_release);
}

/** What happens when a violation has nobody listening.
 *
 *  In a test build this ends the process. R25 exists because the previous answer
 *  — append to a file — let 292,000 violations pass unnoticed, and a suite that
 *  can pass over a real-time violation is a suite that cannot be used to prove
 *  the audio thread is clean. In a shipped build there is nothing to end: the
 *  count stands, and the "Check audio safety" door reports it. */
void handleUnwatchedViolation(const RtViolationRecord& record) {
#ifdef TOCCO_TESTING
    std::fprintf(stderr,
                 "\nFATAL: real-time violation on the audio thread: %s (%s) in %s, %zu bytes.\n"
                 "No violation handler was registered, so this cannot be logged and forgotten.\n",
                 record.kind != nullptr ? record.kind : "?",
                 record.what != nullptr ? record.what : "?",
                 record.site != nullptr ? record.site : "?",
                 record.bytes);
    std::fflush(stderr);
    std::abort();
#else
    (void)record;
#endif
}

} // namespace

void rtReportViolation(const char* kind, const char* what, const char* site, std::size_t bytes) {
    // A violation raised while reporting a violation belongs to the instrument,
    // not to the program under test. Counting it would be honest; recursing into
    // it would not terminate.
    if (gReporting) return;
    gReporting = true;

    // Rule 5 of the milestone: SAVE and restore. The old code set this false and
    // walked away, so the second allocation in a block was invisible.
    const bool wasActive = gRealTimeTripwireActive;
    gRealTimeTripwireActive = false;

    gTotal.fetch_add(1, std::memory_order_relaxed);

    RtViolationRecord copy{kind, what, site, bytes, rtCurrentThreadId(), 0};
    std::uint64_t ticket = 0;
    if (claimSlot(ticket)) {
        publish(ticket, kind, what, site, bytes);
        copy.sequence = ticket;
    }

    if (auto handler = gHandler.load(std::memory_order_relaxed); handler != nullptr) {
        handler(copy);
    } else {
        handleUnwatchedViolation(copy);
    }

    gRealTimeTripwireActive = wasActive;
    gReporting = false;
}

void rtSetViolationHandler(RtViolationHandler handler) {
    gHandler.store(handler, std::memory_order_relaxed);
}

RtViolationHandler rtGetViolationHandler() {
    return gHandler.load(std::memory_order_relaxed);
}

bool rtDrainViolation(RtViolationRecord& out) {
    const std::uint64_t ticket = gDrained.load(std::memory_order_relaxed);
    Slot& slot = gRing[ticket % kRingSize];
    if (slot.stamp.load(std::memory_order_acquire) != ticket + 1) {
        return false;
    }
    out = slot.record;
    slot.stamp.store(0, std::memory_order_relaxed);
    gDrained.store(ticket + 1, std::memory_order_release);
    return true;
}

std::uint64_t rtViolationCount() { return gTotal.load(std::memory_order_relaxed); }
std::uint64_t rtViolationsDropped() { return gDropped.load(std::memory_order_relaxed); }

void rtResetViolations() {
    RtViolationRecord discard;
    while (rtDrainViolation(discard)) {}
    gTotal.store(0, std::memory_order_relaxed);
    gDropped.store(0, std::memory_order_relaxed);
}

ScopedRealTimeTripwire::ScopedRealTimeTripwire(const std::source_location location)
    : mPreviousActive(gRealTimeTripwireActive), mPreviousSite(gArmedSite) {
    gArmedSite = location.function_name();
    gRealTimeTripwireActive = true;
}

ScopedRealTimeTripwire::~ScopedRealTimeTripwire() {
    gRealTimeTripwireActive = mPreviousActive;
    gArmedSite = mPreviousSite;
}

RtFileOperation::RtFileOperation(const char* what, const std::source_location location) {
    if (gRealTimeTripwireActive) {
        rtReportViolation(RtViolationKind::kFileIo, what, location.function_name(), 0);
    }
}

void rtNoteLockAcquisition(const char* what, const char* site) {
    if (gRealTimeTripwireActive) {
        rtReportViolation(RtViolationKind::kLock, what, site, 0);
    }
}

/**
 * Reports one allocation, then keeps the thread disarmed for the length of the
 * allocation itself.
 *
 * The suppression is not an optimisation. On MSVC debug heaps the CRT allocation
 * hook ALSO watches the `malloc` that `operator new` is about to make, so without
 * this every `new` on the audio thread would be reported twice: once as
 * "operator new" and once as "malloc". The old code hid the same double-report by
 * clearing the armed flag and never putting it back, which cost it every
 * violation after the first.
 *
 * Side effects: may push a record and call the violation handler; disarms the
 * calling thread until this object is destroyed.
 */
struct AllocationReport {
    AllocationReport(const char* what, std::size_t bytes) : mWasActive(gRealTimeTripwireActive) {
        if (mWasActive && std::uncaught_exceptions() == 0) {
            rtReportViolation(RtViolationKind::kAllocation, what, gArmedSite, bytes);
        }
        gRealTimeTripwireActive = false;
    }
    ~AllocationReport() { gRealTimeTripwireActive = mWasActive; }

    AllocationReport(const AllocationReport&) = delete;
    AllocationReport& operator=(const AllocationReport&) = delete;

private:
    const bool mWasActive;
};

} // namespace MusiqueBox

#if defined(_MSC_VER) && defined(_DEBUG)
/** The MSVC debug heap routes `malloc` and friends past `operator new`, so
    without this hook a C allocation on the audio thread is invisible. */
static int TripwireCrtAllocHook(int allocType, void*, size_t nSize, int nBlockUse,
                                long, const unsigned char*, int) {
    if (nBlockUse == _CRT_BLOCK) return 1;
    if (std::uncaught_exceptions() > 0) return 1;
    if (!MusiqueBox::gRealTimeTripwireActive) return 1;

    const char* what = (allocType == _HOOK_ALLOC)   ? "malloc"
                     : (allocType == _HOOK_REALLOC) ? "realloc"
                     : (allocType == _HOOK_FREE)    ? "free"
                                                    : nullptr;
    if (what != nullptr) {
        MusiqueBox::rtReportViolation(MusiqueBox::RtViolationKind::kAllocation, what,
                                      "<C heap; see the enclosing armed scope>", nSize);
    }
    return 1;
}

/** Installs the hook once, before main. Also points the CRT's own reports at
    stderr, which is where a test run can see them. */
struct TripwireCrtHookInstaller {
    TripwireCrtHookInstaller() {
        _CrtSetReportMode(_CRT_WARN, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(_CRT_WARN, _CRTDBG_FILE_STDERR);
        _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
        _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
        _CrtSetAllocHook(TripwireCrtAllocHook);
    }
};

static TripwireCrtHookInstaller gTripwireInstaller;
#endif

void* operator new(std::size_t size) {
    MusiqueBox::AllocationReport report("operator new", size);
    void* p = std::malloc(size);
    if (p == nullptr) throw std::bad_alloc();
    return p;
}

void* operator new[](std::size_t size) {
    MusiqueBox::AllocationReport report("operator new[]", size);
    void* p = std::malloc(size);
    if (p == nullptr) throw std::bad_alloc();
    return p;
}

void operator delete(void* p) noexcept {
    MusiqueBox::AllocationReport report("operator delete", 0);
    std::free(p);
}

void operator delete[](void* p) noexcept {
    MusiqueBox::AllocationReport report("operator delete[]", 0);
    std::free(p);
}

void operator delete(void* p, std::size_t size) noexcept {
    MusiqueBox::AllocationReport report("operator delete", size);
    std::free(p);
}

void operator delete[](void* p, std::size_t size) noexcept {
    MusiqueBox::AllocationReport report("operator delete[]", size);
    std::free(p);
}

#endif // TOCCO_RT_VERIFY_AVAILABLE
