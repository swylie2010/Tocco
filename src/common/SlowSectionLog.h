#pragma once
/* ---------------------------------------------------------------------------
   F73 -- a diagnostic: which part of the window's message thread is slow.

   WHY THIS EXISTS. With a 255-track song an agent's `seek`, which does almost
   nothing, waited ~290 ms inside Tocco (probe 4, commands.csv tocco_ms): the
   message thread was busy with something else. There is no profiler on this
   machine, so the window's own sections time themselves.

   OFF unless the environment variable TOCCO_PROFILE_MESSAGE_THREAD is set when
   Tocco starts; then any marked section that takes longer than 20 ms writes one
   line to the app log ("[SLOW] <section> 37 ms"). Costs two clock reads when on,
   one cached flag test when off. Message thread only (it is where the marks are).
   --------------------------------------------------------------------------- */

#include <common/AppLogger.h>
#include <cstdlib>
#include <string>
#include <juce_core/juce_core.h>

namespace MusiqueBox {

inline bool slowSectionLogOn() {
    static const bool on = std::getenv("TOCCO_PROFILE_MESSAGE_THREAD") != nullptr;
    return on;
}

class ScopedSlowSection {
public:
    explicit ScopedSlowSection(const char* name)
        : mName(name), mStart(slowSectionLogOn() ? juce::Time::getMillisecondCounterHiRes() : 0.0) {}
    ~ScopedSlowSection() {
        if (mStart <= 0.0) return;
        const double ms = juce::Time::getMillisecondCounterHiRes() - mStart;
        if (ms > 20.0) writeGlobalAppLog("SLOW", std::string(mName) + " " + std::to_string(static_cast<int>(ms)) + " ms");
    }
    ScopedSlowSection(const ScopedSlowSection&) = delete;
    ScopedSlowSection& operator=(const ScopedSlowSection&) = delete;
private:
    const char* mName;
    double mStart;
};

} // namespace MusiqueBox
