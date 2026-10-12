/**
 * RealtimeSelfTest.h — the audio safety check, doing the checking.
 *
 * R23 sitting 3, rules 1 and 2. What was here before was one sentence:
 *
 *     "Audio Safety Check: All real-time tripwires clean. No priority inversion
 *      or heap allocation detected on the audio path."
 *
 * returned by a command that rendered nothing, armed nothing and measured
 * nothing — and shown at its most confident in a Release build, where the
 * tripwire machinery it claimed to be reporting on is not compiled at all.
 *
 * This module runs real audio callbacks through a real AudioEngine and reports
 * what the tripwire recorded: how many callbacks, over what duration, and every
 * violation it saw, with the frames it saw them in.
 *
 * NOTE ON WHO ARMS THE TRIPWIRE. This module deliberately does NOT wrap its
 * loop in a `ScopedRealTimeTripwire`. `AudioEngine::processBlock` arms it, as it
 * does for every real callback, and that is the arming under test: an outer
 * scope of our own would keep this check passing even after the engine stopped
 * arming, which is exactly the failure Rule 27-A asks us to be able to produce.
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>
#include "common/RealTimeTripwire.h"

namespace MusiqueBox {

class AudioEngine;

struct RealtimeSelfTestResult {
    /** False in a build with no tripwire machinery. Everything below is then
        meaningless, and `describe` says so instead of reporting clean. */
    bool verificationCompiledIn{false};

    /** True only when callbacks were actually pushed through the engine. */
    bool ran{false};

    int callbacksRun{0};
    int blockSize{0};
    double durationMs{0.0};

    /** Every violation this run saw, including the ones past the listing cap. */
    int violationCount{0};

    /** How many of those are NOT in `violations` below, because the cap was hit.
        A report that lists 32 faults out of 4,000 must say so; a count that
        matches the list length would read as a total and would be a lie. */
    int violationsNotListed{0};

    std::vector<std::string> violations;

    /** Violations this process had already recorded BEFORE this check ran —
        during ordinary playback, on the real audio device, with nobody watching.
        R25 sitting 1 rule 3: in a shipped build the count is how the machine
        gets to say something happened. Zero is the answer Sowily wants. */
    std::uint64_t violationsBeforeThisCheck{0};

    /** Cycle passes that began with no writer ready and therefore recorded
        nothing, so far this session. R25 sitting 2 rule 4 chose to drop such a
        pass rather than open a WAV file inside the audio callback; that is the
        right trade only if the hole it leaves in Sowily's take is findable, and
        this is where he finds it. Zero is the ordinary answer. */
    int recordPassUnderruns{0};

    /** Plugin crashes reported off the audio thread this session. R25 sitting 3
        rule 1 moved the whole crash handler to the message thread, so a crashed
        plugin now leaves no trace on the callback at all — which means the only
        place Sowily can learn a plugin died under his song is a report like this
        one. Zero is the ordinary answer. */
    int pluginCrashes{0};

    /** Why nothing was measured, when nothing was. */
    std::string unavailableReason;
};

class RealtimeSelfTest {
public:
    /** Drives `callbacks` blocks through `engine`, which the caller has already
        prepared and synced, and reports what the tripwire recorded on THIS
        thread. Violations raised on any other thread are another thread's news
        and are not attributed to this run. */
    static RealtimeSelfTestResult run(AudioEngine& engine, int callbacks = 64, int blockSize = 512);

    /** The sentence Sowily reads. Pure: it states what the result contains and
        nothing else, so the "cannot verify" wording is provable without a
        Release build. */
    static std::string describe(const RealtimeSelfTestResult& result);

    /** The most violations one run will record. A genuinely broken audio path
        can allocate on every block; the check must report that, not drown in
        it. */
    static constexpr int kMaxRecordedViolations = 32;
};

} // namespace MusiqueBox
