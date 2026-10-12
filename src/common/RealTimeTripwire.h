#pragma once

/**
 * RealTimeTripwire.h — the instrument that watches the audio thread.
 *
 * THE RULE IT ENFORCES. On the audio callback a program must not allocate, must
 * not take a lock, and must not touch the filesystem. Each of those can block for
 * an unbounded time, and the audio thread has one block's worth of time. When it
 * misses, the speakers click.
 *
 * WHAT THIS FILE DOES, EXACTLY.
 *   - `ScopedRealTimeTripwire` arms the current thread for the length of a scope.
 *     `AudioEngine::processBlock` and the device callback each open one.
 *   - While a thread is armed, three seams report a violation:
 *       * allocation  — global `operator new`/`delete` and, on MSVC debug heaps,
 *                       the CRT allocation hook;
 *       * lock        — anything taken through `RtCheckedLock`;
 *       * file I/O    — anything announced by `RtFileOperation`.
 *   - A violation is written as a fixed-size POD into a wait-free ring
 *     (`rtDrainViolation`) and counted (`rtViolationCount`). Nothing is
 *     allocated, locked, or written to disk on the thread that violated.
 *   - A registered handler (`rtSetViolationHandler`) sees each record. It runs on
 *     the offending thread and is therefore held to the same rule. With no
 *     handler registered, a TOCCO_TESTING build aborts, because R25 exists
 *     because a violation could be logged and forgotten.
 *
 * WHAT IT DOES NOT DO. It takes no stack backtrace. A backtrace costs a symbol
 * lookup and a heap allocation, which is the very thing being policed; and a
 * backtrace taken later, on the thread that drains the ring, names the drainer.
 * So a record carries a `site` string instead — see `RtViolationRecord::site`
 * for what that names for each class, and what it honestly cannot name.
 *
 * HISTORY WORTH KEEPING (R25 sitting 1). What was here before claimed in its own
 * comment to "log + `_exit(1)`" and did neither: it appended to a file from the
 * audio thread — `createDirectory`, an `ofstream`, and `getStackBacktrace`, all
 * three forbidden — and cleared the armed flag without restoring it, so only the
 * first violation in a block was ever seen. That log had reached 629 MB and
 * 292,000 entries on Sowily's machine and had never been read by anyone.
 */

#include <juce_audio_basics/juce_audio_basics.h>

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <source_location>

/**
 * Whether this build can observe a real-time violation at all.
 *
 * R23 sitting 3, rule 2. The condition below used to be spelled out at each
 * `#if`, so code that wanted to ASK the question had to restate it and could
 * drift from it. A check that cannot fail must say so rather than report clean,
 * and it can only say so if it can read this.
 */
#if defined(JUCE_DEBUG) || defined(TOCCO_RT_VERIFY)
  #define TOCCO_RT_VERIFY_AVAILABLE 1
#else
  #define TOCCO_RT_VERIFY_AVAILABLE 0
#endif

namespace MusiqueBox {

/** The three things forbidden on the audio thread, spelled the one way they are
    spelled everywhere — in a record, in the self-test's sentence, in a test's
    expected value. A second spelling anywhere is a bug. */
namespace RtViolationKind {
inline constexpr const char* kAllocation = "allocation";
inline constexpr const char* kLock       = "lock";
inline constexpr const char* kFileIo     = "file I/O";
}

/**
 * One violation, as it crosses from the offending thread to whoever reports it.
 *
 * Trivially copyable on purpose: it is written into a preallocated ring by a
 * thread that may not allocate. Every string member points at a literal with
 * static storage duration, so a record stays readable after the thread that
 * produced it is gone.
 */
struct RtViolationRecord {
    /** One of `RtViolationKind::*`. */
    const char* kind{nullptr};

    /** The specific operation: "operator new", "std::lock_guard", "file open".
        Narrower than `kind`, and free to grow without changing an expectation
        written against `kind`. */
    const char* what{nullptr};

    /** The function the violation is attributed to.
        For a lock or a file operation this is the function that called the seam:
        exact. For an allocation it is the function that ARMED the enclosing
        `ScopedRealTimeTripwire`, because a global `operator new` cannot see its
        own caller without a backtrace, and a backtrace is forbidden here. So for
        an allocation this names the scope, not the line — which is the truth, and
        is why the field is called `site` rather than `function`. */
    const char* site{nullptr};

    /** Bytes requested, when the operation had a size. Zero otherwise. */
    std::size_t bytes{0};

    /** Which thread violated. Tocco's own small integer, not an OS id: taking one
        costs nothing and needs no allocation. Lets a self-test ignore violations
        that belong to another thread's run. */
    std::uint64_t threadId{0};

    /** Monotonic across the whole process, so a consumer can tell "the same fault
        again" from "a fault I have already read". */
    std::uint64_t sequence{0};
};

/** A handler runs ON the offending thread, inside the violation it is reporting.
    It is therefore bound by the same rule as the code it is watching: no
    allocation, no lock, no file I/O. The tripwire disarms the thread for the
    duration of the call so that a handler which breaks that rule produces a
    misleading silence rather than an infinite recursion. */
using RtViolationHandler = void (*)(const RtViolationRecord& record);

/** This thread's id in the tripwire's own numbering. Stable for the thread's
    lifetime, assigned on first use, never zero. */
std::uint64_t rtCurrentThreadId();

/**
 * Whether the allocation seam also sees the C heap — `malloc`, `realloc`, `free`
 * — or only C++ `new` and `delete`.
 *
 * FALSE IN A RELEASE BUILD, and that is not a bug that can be fixed here. Seeing
 * the C heap on MSVC needs `_CrtSetAllocHook`, which exists only in a build
 * linked against the debug CRT. A Release build with `TOCCO_RT_VERIFY` sees every
 * `new` and `delete` — which is what C++ and JUCE actually use — and is blind to a
 * bare `malloc`.
 *
 * This is public because anything that says "clean" must be able to read it. A
 * check that reports no violations without naming what it cannot see is the
 * failure R25 exists to end, one level down.
 */
bool rtAllocationSeamCoversCHeap();

#if TOCCO_RT_VERIFY_AVAILABLE

/** True while the calling thread is inside an armed scope. */
extern thread_local bool gRealTimeTripwireActive;

void rtSetViolationHandler(RtViolationHandler handler);
RtViolationHandler rtGetViolationHandler();

/** Takes the oldest unread violation. False when there is none.
    Safe to call from any single consumer thread. */
bool rtDrainViolation(RtViolationRecord& out);

/** Every violation this process has recorded, whether or not anyone drained it.
    This is the number the "Check audio safety" door reports in a build that has
    no other way to speak. */
std::uint64_t rtViolationCount();

/** Violations that arrived while the ring was full and were therefore never
    recorded. A non-zero value means the report below is incomplete, and the
    report must say so rather than read as a total. */
std::uint64_t rtViolationsDropped();

/** Empties the ring and zeroes both counters. For tests, so one test's faults
    cannot be counted by the next. */
void rtResetViolations();

/** Reports a violation of `kind`/`what` attributed to `site`. Public because the
    lock and file seams below live in headers; not meant to be called directly. */
void rtReportViolation(const char* kind, const char* what, const char* site, std::size_t bytes);

/**
 * Arms the current thread for the length of this scope.
 *
 * The site defaults to the function that opened the scope, which is what an
 * allocation violation inside it will be attributed to. Nested scopes restore the
 * previous arming and the previous site on the way out, so a helper that arms
 * does not leave the caller disarmed.
 */
struct ScopedRealTimeTripwire {
    explicit ScopedRealTimeTripwire(const std::source_location location = std::source_location::current());
    ~ScopedRealTimeTripwire();

    ScopedRealTimeTripwire(const ScopedRealTimeTripwire&) = delete;
    ScopedRealTimeTripwire& operator=(const ScopedRealTimeTripwire&) = delete;

private:
    bool mPreviousActive;
    const char* mPreviousSite;
};

/** Announces a filesystem operation before it happens, so the tripwire can see
    it. Placed at the head of any function that touches the disk on a path
    reachable from the audio callback. Costs one predictable branch when the
    thread is not armed. */
struct RtFileOperation {
    explicit RtFileOperation(const char* what = "file operation",
                             const std::source_location location = std::source_location::current());
};

/** Announces a lock acquisition. Reports BEFORE the lock is taken, because a
    lock that blocks forever must still be named. */
void rtNoteLockAcquisition(const char* what, const char* site);

#else // The build cannot observe violations at all: every seam becomes nothing.

inline void rtSetViolationHandler(RtViolationHandler) {}
inline RtViolationHandler rtGetViolationHandler() { return nullptr; }
inline bool rtDrainViolation(RtViolationRecord&) { return false; }
inline std::uint64_t rtViolationCount() { return 0; }
inline std::uint64_t rtViolationsDropped() { return 0; }
inline void rtResetViolations() {}
inline void rtReportViolation(const char*, const char*, const char*, std::size_t) {}
inline void rtNoteLockAcquisition(const char*, const char*) {}

struct ScopedRealTimeTripwire {
    explicit ScopedRealTimeTripwire(const std::source_location = std::source_location::current()) {}
};

struct RtFileOperation {
    explicit RtFileOperation(const char* = "file operation",
                             const std::source_location = std::source_location::current()) {}
};

#endif

/** Maps a lock type onto the scoped-lock type that takes it. Specialised rather
    than assumed, because JUCE spells it `ScopedLockType` and the standard library
    does not spell it at all. */
template <typename LockType>
struct RtScopedLockFor { using type = typename LockType::ScopedLockType; };

template <> struct RtScopedLockFor<std::mutex> { using type = std::lock_guard<std::mutex>; };
template <> struct RtScopedLockFor<std::recursive_mutex> { using type = std::lock_guard<std::recursive_mutex>; };

/**
 * The one way a lock is taken on any path the audio thread can reach.
 *
 * Reports the acquisition first and takes the lock second, so a lock that never
 * comes back is still named by the record. Everything else about it behaves like
 * the scoped lock it wraps.
 */
template <typename LockType>
class RtCheckedLock {
public:
    explicit RtCheckedLock(LockType& lock,
                           const char* what = "scoped lock",
                           const std::source_location location = std::source_location::current())
        : mHeld((rtNoteLockAcquisition(what, location.function_name()), lock)) {}

    RtCheckedLock(const RtCheckedLock&) = delete;
    RtCheckedLock& operator=(const RtCheckedLock&) = delete;

private:
    typename RtScopedLockFor<LockType>::type mHeld;
};

} // namespace MusiqueBox

// R19 sitting 1 and everything before it spelled these unqualified. Kept visible
// at global scope so this rewrite is a change of mechanism, not a rename sweep.
using MusiqueBox::RtViolationRecord;
using MusiqueBox::RtViolationHandler;
using MusiqueBox::ScopedRealTimeTripwire;
using MusiqueBox::RtFileOperation;
using MusiqueBox::rtSetViolationHandler;
using MusiqueBox::rtGetViolationHandler;
using MusiqueBox::rtDrainViolation;
using MusiqueBox::rtViolationCount;
using MusiqueBox::rtViolationsDropped;
using MusiqueBox::rtResetViolations;
using MusiqueBox::rtCurrentThreadId;
using MusiqueBox::rtAllocationSeamCoversCHeap;
using MusiqueBox::RtCheckedLock;
using MusiqueBox::rtNoteLockAcquisition;
#if TOCCO_RT_VERIFY_AVAILABLE
using MusiqueBox::gRealTimeTripwireActive;
#endif
