#pragma once
/* ---------------------------------------------------------------------------
   F53 s4 -- Room for the Song: fault injection for "the allocation failed".

   WHY THIS EXISTS. The F53 spec asks for fault-injection results, and one of its
   named faults is an allocation failure. Tocco's admission door refuses what it
   can see will not fit, but Windows can still say no after the door said yes
   (another program took the memory in between). Two places then catch
   std::bad_alloc and say so in a sentence: loading a song file whole, and setting
   up a read-ahead window for a streamed file. Until now nothing had ever made
   either allocation fail, so those sentences were never proven to reach anyone.

   HOW IT WORKS. A process-wide count of allocations to refuse. Each guarded place
   calls failInjectedAllocation() just before it allocates: while the count is
   above zero it takes one off and throws std::bad_alloc -- the same exception a
   real failure throws, caught by the same code.

   SHIPPING. Nothing in the app ever sets the count; only tests do, through
   ScopedAllocationFaults, which puts it back to zero when the test ends. At zero
   the check is one relaxed atomic read.
   --------------------------------------------------------------------------- */

#include <atomic>
#include <new>

namespace MusiqueBox {

inline std::atomic<int>& injectedAllocationFaults() {
    static std::atomic<int> count{0};
    return count;
}

/** Throws std::bad_alloc if a test asked for an allocation to fail. */
inline void failInjectedAllocation() {
    auto& count = injectedAllocationFaults();
    int left = count.load(std::memory_order_relaxed);
    while (left > 0) {
        if (count.compare_exchange_weak(left, left - 1, std::memory_order_relaxed)) throw std::bad_alloc();
    }
}

/** Tests only: refuse the next `n` guarded allocations, and clear it afterwards. */
struct ScopedAllocationFaults {
    explicit ScopedAllocationFaults(int n) { injectedAllocationFaults().store(n); }
    ~ScopedAllocationFaults() { injectedAllocationFaults().store(0); }
    ScopedAllocationFaults(const ScopedAllocationFaults&) = delete;
    ScopedAllocationFaults& operator=(const ScopedAllocationFaults&) = delete;
};

} // namespace MusiqueBox
