#pragma once

#include <juce_audio_basics/juce_audio_basics.h>

#if JUCE_DEBUG
extern thread_local bool gRealTimeTripwireActive;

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
#else
struct ScopedRealTimeTripwire {
    ScopedRealTimeTripwire() {}
    ~ScopedRealTimeTripwire() {}
};
#endif
