#include "engine/RealtimeSelfTest.h"
#include "engine/AudioEngine.h"

#include <juce_core/juce_core.h>
#include <juce_audio_basics/juce_audio_basics.h>
#include <algorithm>
#include <atomic>
#include <thread>
#include <utility>
#include <cstdint>

namespace MusiqueBox {

namespace {

/** Where a violation lands while a self-test is running.
 *
 *  Preallocated on purpose. This is written by the handler, which runs ON the
 *  thread that violated, inside the violation -- so it may not allocate, may not
 *  lock and may not touch a file. A `std::vector<std::string>` here, which is
 *  what R23 wrote, allocates on the audio thread to report that something
 *  allocated on the audio thread. Strings are built afterwards, on the thread
 *  that asked for the check, from records that are pure PODs.
 *
 *  `active` publishes the owner before any writer can read it, so there is no
 *  lock. A violation on any other thread is another thread's news and is ignored
 *  rather than attributed to this run.
 */
struct ViolationRecorder {
    std::atomic<bool> active{false};
    std::uint64_t owner{0};
    std::atomic<int> stored{0};
    RtViolationRecord entries[RealtimeSelfTest::kMaxRecordedViolations]{};
};

ViolationRecorder& recorder() {
    static ViolationRecorder r;
    return r;
}

void onViolation(const RtViolationRecord& record) {
    auto& r = recorder();
    if (!r.active.load(std::memory_order_acquire)) return;
    if (record.threadId != r.owner) return;
    const int slot = r.stored.fetch_add(1, std::memory_order_relaxed);
    if (slot >= RealtimeSelfTest::kMaxRecordedViolations) return;
    r.entries[slot] = record;
}

/** One recorded fault as a sentence. Runs after the callbacks are done, on the
    thread that asked for the check, where allocating is allowed again. */
std::string describeRecord(const RtViolationRecord& record) {
    std::string text = (record.kind != nullptr) ? record.kind : "unknown violation";
    if (record.what != nullptr) text += " (" + std::string(record.what) + ")";
    if (record.bytes > 0) text += ", " + std::to_string(record.bytes) + " bytes";
    text += " in " + std::string((record.site != nullptr) ? record.site : "<unknown site>");
    return text;
}

/** Installs the recorder for the length of one run and puts back whatever
    handler was there before, so a self-test never leaves the program listening
    to it. */
struct ScopedRecorder {
    ScopedRecorder() {
        mPrevious = rtGetViolationHandler();
        auto& r = recorder();
        r.stored.store(0, std::memory_order_relaxed);
        r.owner = rtCurrentThreadId();
        r.active.store(true, std::memory_order_release);
        rtSetViolationHandler(&onViolation);
    }
    ~ScopedRecorder() {
        recorder().active.store(false, std::memory_order_release);
        rtSetViolationHandler(mPrevious);
    }

    /** What was recorded, and how many were seen but not kept. */
    std::vector<std::string> take(int& overflow) const {
        auto& r = recorder();
        const int seen = r.stored.load(std::memory_order_relaxed);
        const int kept = std::min(seen, RealtimeSelfTest::kMaxRecordedViolations);
        overflow = seen - kept;
        std::vector<std::string> out;
        out.reserve(static_cast<size_t>(kept));
        for (int i = 0; i < kept; ++i) out.push_back(describeRecord(r.entries[i]));
        return out;
    }

private:
    RtViolationHandler mPrevious{nullptr};
};

std::string oneDecimal(double v) { return juce::String(v, 1).toStdString(); }

} // namespace

RealtimeSelfTestResult RealtimeSelfTest::run(AudioEngine& engine, int callbacks, int blockSize) {
    RealtimeSelfTestResult result;
    result.verificationCompiledIn = (TOCCO_RT_VERIFY_AVAILABLE != 0);
    result.blockSize = blockSize;
    if (!result.verificationCompiledIn) {
        result.unavailableReason = "real-time verification is not compiled into this build";
        return result;
    }
    if (callbacks <= 0 || blockSize <= 0) {
        result.unavailableReason = "the self test was asked for " + std::to_string(callbacks) +
                                   " callbacks of " + std::to_string(blockSize) + " samples";
        return result;
    }

    // Read before the recorder is installed, so this counts what happened during
    // real playback rather than what this check is about to provoke.
    result.violationsBeforeThisCheck = rtViolationCount();
    result.recordPassUnderruns = engine.getRecordPassUnderrunCount();
    result.pluginCrashes = engine.getPluginCrashReportCount();

    ScopedRecorder recording;
    juce::AudioBuffer<float> input(2, blockSize);
    juce::AudioBuffer<float> output(2, blockSize);
    juce::MidiBuffer midi;
    input.clear();

    double startMs = juce::Time::getMillisecondCounterHiRes();
    for (int i = 0; i < callbacks; ++i) {
        output.clear();
        midi.clear();
        engine.processBlock(input, output, midi);
        ++result.callbacksRun;
    }
    result.durationMs = juce::Time::getMillisecondCounterHiRes() - startMs;

    int overflow = 0;
    result.violations = recording.take(overflow);
    result.violationCount = static_cast<int>(result.violations.size()) + overflow;
    result.violationsNotListed = overflow;
    result.ran = true;
    return result;
}

std::string RealtimeSelfTest::describe(const RealtimeSelfTestResult& result) {
    if (!result.verificationCompiledIn) {
        // Deliberately says nothing about the state of the audio path. Absence of
        // evidence is not a clean bill of health, and this build has no evidence.
        return "Audio Safety Check: real-time verification is not compiled into this build, "
               "so nothing was measured. This build cannot detect a heap allocation or a lock "
               "on the audio path. Run a Debug build (or one built with TOCCO_RT_VERIFY) to "
               "have this checked.";
    }
    if (!result.ran) {
        return "Audio Safety Check: nothing was measured -- " + result.unavailableReason + ".";
    }

    std::string ran = "Audio Safety Check: ran " + std::to_string(result.callbacksRun) +
                      " audio callbacks of " + std::to_string(result.blockSize) +
                      " samples through the engine in " + oneDecimal(result.durationMs) + " ms. ";
    // The history sentence rides on both the clean and the dirty report. A check
    // that renders 64 clean callbacks says nothing about the four hours of
    // playback before it, and must not be read as if it did.
    std::string history;
    if (result.violationsBeforeThisCheck > 0) {
        history = " Separately, " + std::to_string(result.violationsBeforeThisCheck) +
                  " real-time violation(s) were recorded earlier in this session, before this "
                  "check ran.";
    }
    // A lost pass is not a tripwire violation -- it is the engine obeying the
    // rule and paying for it. It rides on both reports for the same reason the
    // history sentence does: a clean tripwire says nothing about a take with a
    // hole in it, and Sowily has no other way to be told.
    if (result.recordPassUnderruns > 0) {
        history += " Also, " + std::to_string(result.recordPassUnderruns) +
                   " cycle recording pass(es) began with no writer ready this session and "
                   "recorded nothing; those passes are missing from the take.";
    }
    // Same reasoning, one milestone later: the crash handler no longer says
    // anything on the audio thread, so this report is where a dead plugin surfaces.
    if (result.pluginCrashes > 0) {
        history += " Also, " + std::to_string(result.pluginCrashes) +
                   " plugin crash(es) were reported from the audio thread this session; "
                   "those plugins were bypassed and quarantined, and plugin_errors.log names them.";
    }

    // What this build is BLIND to rides on the clean report, always. A Release
    // build cannot see a bare `malloc`, and a clean sentence that does not say so
    // is the same shape of lie as the "all tripwires clean" line R23 deleted.
    const std::string blindSpot =
        rtAllocationSeamCoversCHeap()
            ? std::string{}
            : std::string(" This build watches C++ `new` and `delete`; it cannot see a bare "
                          "`malloc` or `free`, so those would not have been counted.");

    if (result.violations.empty()) {
        return ran + "The tripwire recorded no allocation, no lock and no file operation "
                     "on the audio path." + blindSpot + history;
    }

    std::string report = ran + "The tripwire recorded " + std::to_string(result.violationCount) +
                         " real-time violation(s)";
    if (result.violationsNotListed > 0) {
        // Naming the gap rather than letting the list read as the total: the
        // difference between "32 faults" and "32 of 4,096 faults" is the whole
        // difference between a report and a reassurance.
        report += ", of which " + std::to_string(result.violationsNotListed) +
                  " are not listed below because the recorder holds " +
                  std::to_string(RealtimeSelfTest::kMaxRecordedViolations);
    }
    report += ":";
    // One allocation on the audio path happens once per block, so the same line
    // arrives dozens of times. Sowily is owed the distinct faults, with how often
    // each happened -- not the same sentence thirty-two times.
    std::vector<std::pair<std::string, int>> distinct;
    for (const auto& v : result.violations) {
        auto it = std::find_if(distinct.begin(), distinct.end(),
                               [&v](const auto& d) { return d.first == v; });
        if (it == distinct.end()) distinct.emplace_back(v, 1);
        else ++it->second;
    }
    for (const auto& [text, count] : distinct) {
        report += "\n  - " + text;
        if (count > 1) report += "  (x" + std::to_string(count) + ")";
    }
    return report + blindSpot + history;
}

} // namespace MusiqueBox
