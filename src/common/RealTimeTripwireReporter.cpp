/**
 * RealTimeTripwireReporter.cpp — draining the ring, off the audio thread.
 *
 * See the header for why this exists. Everything here runs on a plain background
 * thread and is allowed to allocate, lock and write files, which is exactly why
 * it is here and not in the tripwire.
 */
#include "RealTimeTripwireReporter.h"
#include "AppPaths.h"

#include "RealTimeTripwire.h"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>

namespace MusiqueBox {

namespace {

/** One distinct fault: the identity a person would recognise, plus how often it
    happened. `site` is included in the key because the same allocation reached
    from two different scopes is two different bugs. */
struct FoldedFault {
    std::string kind;
    std::string what;
    std::string site;
    std::uint64_t count{0};
    std::size_t maxBytes{0};
};

struct ReporterState {
    std::mutex mutex;                              // guards `folded`
    std::map<std::string, FoldedFault> folded;     // keyed by kind|what|site

    /** The stop handshake. Rule 23 (CONVENTIONS §11): nothing in this repo may
        wait forever, and `std::thread::join` has no deadline. So the worker is
        detached at birth and the two sides agree through `finished` instead —
        which `stop()` waits on with a clock. */
    std::mutex waitMutex;
    std::condition_variable wake;
    std::atomic<bool> running{false};
    std::atomic<bool> stopRequested{false};
    std::atomic<bool> finished{false};
};

ReporterState& state() {
    static ReporterState s;
    return s;
}

std::string foldKey(const RtViolationRecord& r) {
    const char* kind = (r.kind != nullptr) ? r.kind : "?";
    const char* what = (r.what != nullptr) ? r.what : "?";
    const char* site = (r.site != nullptr) ? r.site : "?";
    return std::string(kind) + "|" + what + "|" + site;
}

/** Moves everything currently in the ring into the fold. Returns how many
    records it took, so the caller can tell a quiet moment from a busy one. */
int foldPendingRecords() {
    RtViolationRecord record;
    int taken = 0;
    while (rtDrainViolation(record)) {
        std::lock_guard<std::mutex> guard(state().mutex);
        auto& fault = state().folded[foldKey(record)];
        if (fault.count == 0) {
            fault.kind = (record.kind != nullptr) ? record.kind : "?";
            fault.what = (record.what != nullptr) ? record.what : "?";
            fault.site = (record.site != nullptr) ? record.site : "?";
        }
        ++fault.count;
        fault.maxBytes = std::max(fault.maxBytes, record.bytes);
        ++taken;
    }
    return taken;
}

/** The faults, worst first. Copied out under the lock so the formatting below
    happens without holding it. */
std::vector<FoldedFault> snapshotFaults() {
    std::vector<FoldedFault> faults;
    {
        std::lock_guard<std::mutex> guard(state().mutex);
        faults.reserve(state().folded.size());
        for (const auto& [key, fault] : state().folded) faults.push_back(fault);
    }
    std::sort(faults.begin(), faults.end(),
              [](const FoldedFault& a, const FoldedFault& b) { return a.count > b.count; });
    return faults;
}

std::string renderReport(const std::vector<FoldedFault>& faults) {
    std::ostringstream out;
    out << "Tocco real-time violation report -- "
        << juce::Time::getCurrentTime().toString(true, true).toStdString() << "\n";
    out << rtViolationCount() << " violation(s) in " << faults.size() << " distinct fault(s).";
    if (rtViolationsDropped() > 0) {
        out << " " << rtViolationsDropped()
            << " more arrived while the ring was full and were never recorded, so the"
               " counts below are a floor, not a total.";
    }
    out << "\n\n";
    for (const auto& fault : faults) {
        out << "  x" << fault.count << "  " << fault.kind << " (" << fault.what << ")";
        if (fault.maxBytes > 0) out << ", up to " << fault.maxBytes << " bytes";
        out << "\n         in " << fault.site << "\n";
    }
    return out.str();
}

/** Replaces the log rather than appending to it. There is exactly one report per
    run and it is a summary, so replacing is what keeps the file bounded — the
    629 MB append-only file this milestone found is the alternative. */
void writeReport() {
    const auto faults = snapshotFaults();
    if (faults.empty()) return;

    juce::File file = RealTimeTripwireReporter::logFile();
    try {
        file.getParentDirectory().createDirectory();
        const std::string text = renderReport(faults);
        if (file.existsAsFile() && file.getSize() > RealTimeTripwireReporter::kMaxLogBytes) {
            file.deleteFile();
        }
        file.replaceWithText(juce::String(text));
    } catch (const std::exception& ex) {
        // A tripwire that cannot write its report must not take the app with it.
        // The counters are still true and `summary()` still reads them.
        juce::Logger::writeToLog(juce::String("[tripwire] report not written: ") + ex.what());
    }
}

void drainLoop() {
    while (!state().stopRequested.load(std::memory_order_acquire)) {
        if (foldPendingRecords() > 0) writeReport();
        // Waits on the stop signal rather than sleeping through it, so shutting
        // down costs microseconds instead of a quarter of a second.
        std::unique_lock<std::mutex> lock(state().waitMutex);
        state().wake.wait_for(lock, std::chrono::milliseconds(250), [] {
            return state().stopRequested.load(std::memory_order_acquire);
        });
    }
    foldPendingRecords();
    writeReport();
    state().finished.store(true, std::memory_order_release);
    state().wake.notify_all();
}

} // namespace

void RealTimeTripwireReporter::start() {
    if (TOCCO_RT_VERIFY_AVAILABLE == 0) return;
    bool expected = false;
    if (!state().running.compare_exchange_strong(expected, true)) return;
    state().stopRequested.store(false, std::memory_order_release);
    state().finished.store(false, std::memory_order_release);
    // Detached on purpose: see ReporterState::waitMutex. The handshake below is
    // what shutdown actually waits on, and it has a deadline.
    std::thread(&drainLoop).detach();
}

void RealTimeTripwireReporter::stop() {
    if (!state().running.load()) return;
    state().stopRequested.store(true, std::memory_order_release);
    state().wake.notify_all();

    bool stoppedCleanly = false;
    {
        std::unique_lock<std::mutex> lock(state().waitMutex);
        // Two seconds is many times one drain-and-write. If the report is stuck
        // on a full or unreachable disk, Tocco still closes: a tripwire that can
        // hang the app it is protecting has become the problem it watches for.
        stoppedCleanly = state().wake.wait_for(lock, std::chrono::seconds(2), [] {
            return state().finished.load(std::memory_order_acquire);
        });
    }
    if (!stoppedCleanly) {
        juce::Logger::writeToLog("[tripwire] reporter did not stop within 2s; leaving it behind.");
    }
    state().running.store(false);
}

std::string RealTimeTripwireReporter::summary() {
    if (rtViolationCount() == 0) return {};
    const auto faults = snapshotFaults();
    std::ostringstream out;
    out << rtViolationCount() << " real-time violation(s)";
    if (!faults.empty()) {
        out << ", worst: " << faults.front().kind << " (" << faults.front().what
            << ") in " << faults.front().site << " x" << faults.front().count;
    }
    return out.str();
}

juce::File RealTimeTripwireReporter::logFile() {
    return toccoApplicationDataDirectory()
        .getChildFile("logs")
        .getChildFile("tripwire_report.txt");
}

} // namespace MusiqueBox
