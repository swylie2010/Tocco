#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#if JUCE_DEBUG
/**
 * RealTimeTripwire Mechanism Choice Comment (§3.7):
 * Intercepts real-time heap allocations and deletions during Debug runs via MSVC CRT allocation hooks
 * and global operator new/delete overrides. On violation when active on the current thread (and not
 * unwinding from an exception), invokes the registered gViolationHandler (or defaults to log + _exit(1)).
 * Release RT-safety verification remains on the safety-milestone list (A12-48).
 */
extern thread_local bool gRealTimeTripwireActive;

using TripwireViolationHandler = void(*)(const char* msg, std::size_t size);
void setTripwireViolationHandler(TripwireViolationHandler handler);
TripwireViolationHandler getTripwireViolationHandler();

struct ScopedRealTimeTripwire {
    ScopedRealTimeTripwire() {
        mPrevious = gRealTimeTripwireActive;
        gRealTimeTripwireActive = true;
    }
    ~ScopedRealTimeTripwire() {
        gRealTimeTripwireActive = mPrevious;
    }
private:
    bool mPrevious;
};

struct ScopedTripwireDisabler {
    ScopedTripwireDisabler() {
        mPrevious = gRealTimeTripwireActive;
        gRealTimeTripwireActive = false;
    }
    ~ScopedTripwireDisabler() {
        gRealTimeTripwireActive = mPrevious;
    }
private:
    bool mPrevious;
};
#else
using TripwireViolationHandler = void(*)(const char* msg, std::size_t size);
inline void setTripwireViolationHandler(TripwireViolationHandler) {}
inline TripwireViolationHandler getTripwireViolationHandler() { return nullptr; }

struct ScopedRealTimeTripwire {
    ScopedRealTimeTripwire() {}
    ~ScopedRealTimeTripwire() {}
};

struct ScopedTripwireDisabler {
    ScopedTripwireDisabler() {}
    ~ScopedTripwireDisabler() {}
};
#endif

