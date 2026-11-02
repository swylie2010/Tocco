#include <engine/ResourceReport.h>

#include <cmath>
#include <limits>
#include <sstream>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <psapi.h>
#pragma comment(lib, "psapi.lib")
#endif

namespace MusiqueBox {

ProcessMemory measureProcessMemory() {
    ProcessMemory out;
#if JUCE_WINDOWS
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        out.privateBytes = static_cast<uint64_t>(pmc.PrivateUsage);
        out.workingSet = static_cast<uint64_t>(pmc.WorkingSetSize);
        out.peakWorkingSet = static_cast<uint64_t>(pmc.PeakWorkingSetSize);
    } else {
        out.unavailableReason = "Windows did not report this process's memory (error "
            + std::to_string(GetLastError()) + ").";
    }
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        // ullAvailPageFile / ullTotalPageFile are the COMMIT figures (RAM plus page
        // file), which is what an allocation actually draws on.
        out.commitAvailable = static_cast<uint64_t>(ms.ullAvailPageFile);
        out.commitLimit = static_cast<uint64_t>(ms.ullTotalPageFile);
        out.physicalAvailable = static_cast<uint64_t>(ms.ullAvailPhys);
        out.physicalTotal = static_cast<uint64_t>(ms.ullTotalPhys);
    } else {
        if (!out.unavailableReason.empty()) out.unavailableReason += " ";
        out.unavailableReason += "Windows did not report free memory (error " + std::to_string(GetLastError()) + ").";
    }
    // F73: the C runtime allocates from the process heap; HeapSummary says how much of
    // what it has committed is in live use. Unknown (not 0) when Windows will not say.
    HEAP_SUMMARY heap{};
    heap.cb = sizeof(heap);
    if (HeapSummary(GetProcessHeap(), 0, &heap)) {
        out.heapAllocated = static_cast<uint64_t>(heap.cbAllocated);
        out.heapCommitted = static_cast<uint64_t>(heap.cbCommitted);
    }
#else
    out.unavailableReason = "Memory measurement is only implemented on Windows.";
#endif
    return out;
}

std::optional<uint64_t> estimateFloatBufferBytes(int64_t frames, int64_t channels) {
    if (frames < 0 || channels <= 0) return std::nullopt;
    const uint64_t f = static_cast<uint64_t>(frames);
    const uint64_t c = static_cast<uint64_t>(channels);
    constexpr uint64_t kMax = std::numeric_limits<uint64_t>::max();
    if (f != 0 && c > kMax / f) return std::nullopt;
    const uint64_t samples = f * c;
    if (samples > kMax / sizeof(float)) return std::nullopt;
    return samples * sizeof(float);
}

std::string formatBytesForPerson(uint64_t bytes) {
    char buf[32];
    if (bytes >= kGiB) std::snprintf(buf, sizeof(buf), "%.1f GB", static_cast<double>(bytes) / static_cast<double>(kGiB));
    else if (bytes >= kMiB) std::snprintf(buf, sizeof(buf), "%.0f MB", static_cast<double>(bytes) / static_cast<double>(kMiB));
    else std::snprintf(buf, sizeof(buf), "%.0f KB", static_cast<double>(bytes) / 1024.0);
    return buf;
}

namespace {

juce::var optBytes(const std::optional<uint64_t>& v) {
    return v ? juce::var(static_cast<juce::int64>(*v)) : juce::var();
}

std::string optForPerson(const std::optional<uint64_t>& v) {
    return v ? formatBytesForPerson(*v) : std::string("unknown");
}

/** F73: the callback timing for MCP. No blocks yet = the percentiles are null, never 0. */
juce::var callbackTimingToVar(const CallbackTimingSnapshot& c) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    const auto orNull = [](int64_t v) { return v < 0 ? juce::var() : juce::var(static_cast<juce::int64>(v)); };
    o->setProperty("blocks", static_cast<juce::int64>(c.blocks));
    o->setProperty("lateBlocks", static_cast<juce::int64>(c.lateBlocks));
    o->setProperty("gapBlocks", static_cast<juce::int64>(c.gapBlocks));
    o->setProperty("periodMicros", static_cast<juce::int64>(c.periodMicros));
    o->setProperty("durationP50Micros", orNull(c.durationP50Micros));
    o->setProperty("durationP95Micros", orNull(c.durationP95Micros));
    o->setProperty("durationP99Micros", orNull(c.durationP99Micros));
    o->setProperty("durationMaxMicros", static_cast<juce::int64>(c.durationMaxMicros));
    o->setProperty("longestIntervalMicros", static_cast<juce::int64>(c.longestIntervalMicros));
    o->setProperty("percentileResolutionMicros", static_cast<juce::int64>(c.bucketMicros));
    o->setProperty("means", "lateBlocks: Tocco took longer than the block lasts (its own fault); "
                            "gapBlocks: the next block came over twice the period after the last (device, Windows or Tocco)");
    return juce::var(o.get());
}

juce::var messageThreadToVar(const MessageThreadWatchSnapshot& m) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("ticks", static_cast<juce::int64>(m.ticks));
    o->setProperty("longestStallMs", m.ticks > 0 ? juce::var(static_cast<juce::int64>(m.longestStallMs)) : juce::var());
    o->setProperty("stallsOver100Ms", static_cast<juce::int64>(m.stallsOver100Ms));
    o->setProperty("stallsOver250Ms", static_cast<juce::int64>(m.stallsOver250Ms));
    return juce::var(o.get());
}

} // namespace

juce::var resourceReportToVar(const ResourceReport& r) {
    juce::DynamicObject::Ptr process = new juce::DynamicObject();
    process->setProperty("privateBytes", optBytes(r.process.privateBytes));
    process->setProperty("workingSet", optBytes(r.process.workingSet));
    process->setProperty("peakWorkingSet", optBytes(r.process.peakWorkingSet));
    process->setProperty("commitAvailable", optBytes(r.process.commitAvailable));
    process->setProperty("commitLimit", optBytes(r.process.commitLimit));
    process->setProperty("physicalAvailable", optBytes(r.process.physicalAvailable));
    process->setProperty("physicalTotal", optBytes(r.process.physicalTotal));
    process->setProperty("heapAllocatedBytes", optBytes(r.process.heapAllocated));   // F73
    process->setProperty("heapCommittedBytes", optBytes(r.process.heapCommitted));
    process->setProperty("unavailableReason", juce::String(r.process.unavailableReason));

    juce::DynamicObject::Ptr engine = new juce::DynamicObject();
    engine->setProperty("decodedMediaBytes", static_cast<juce::int64>(r.engine.decodedMediaBytes));
    engine->setProperty("decodedFiles", static_cast<int>(r.engine.decodedFiles));
    engine->setProperty("regionsReferencingMedia", static_cast<int>(r.engine.regionsReferencingMedia));
    engine->setProperty("derivedCacheBytes", static_cast<juce::int64>(r.engine.derivedCacheBytes));
    engine->setProperty("derivedCacheEntries", static_cast<int>(r.engine.derivedCacheEntries));
    engine->setProperty("derivedCacheBudget", static_cast<juce::int64>(r.engine.derivedCacheBudget));
    engine->setProperty("heldAfterEvictionBytes", static_cast<juce::int64>(r.engine.heldAfterEvictionBytes));
    engine->setProperty("derivedOnDiskBytes", static_cast<juce::int64>(r.engine.derivedOnDiskBytes));
    engine->setProperty("derivedOnDiskEntries", static_cast<int>(r.engine.derivedOnDiskEntries));
    engine->setProperty("diskStretchRegions", static_cast<int>(r.engine.diskStretchRegions));
    engine->setProperty("diskRenderFailures", static_cast<int>(r.engine.diskRenderFailures));
    engine->setProperty("lastDiskRenderFailure", juce::String(r.engine.lastDiskRenderFailure));
    engine->setProperty("retiredSnapshotsPending", static_cast<int>(r.engine.retiredSnapshotsPending));
    engine->setProperty("leakedSnapshots", r.engine.leakedSnapshots);
    engine->setProperty("mediaRefusals", static_cast<int>(r.engine.mediaRefusals));
    engine->setProperty("lastRefusal", juce::String(r.engine.lastRefusal));
    engine->setProperty("streamedFiles", static_cast<int>(r.engine.streamedFiles));
    engine->setProperty("streamingRegions", static_cast<int>(r.engine.streamingRegions));
    engine->setProperty("streamWindowBytes", static_cast<juce::int64>(r.engine.streamWindowBytes));
    engine->setProperty("waveformOverviewBytes", static_cast<juce::int64>(r.engine.waveformOverviewBytes));
    engine->setProperty("streamFellBehindBlocks", static_cast<juce::int64>(r.engine.streamFellBehind));
    engine->setProperty("streamJumpWaitBlocks", static_cast<juce::int64>(r.engine.streamJumpWaits));
    engine->setProperty("streamFailures", static_cast<int>(r.engine.streamFailures));
    engine->setProperty("lastStreamFailure", juce::String(r.engine.lastStreamFailure));

    juce::DynamicObject::Ptr budget = new juce::DynamicObject();
    budget->setProperty("decodedMediaBytes", static_cast<juce::int64>(r.budget.decodedMediaBytes));
    budget->setProperty("derivedCacheBytes", static_cast<juce::int64>(r.budget.derivedCacheBytes));
    budget->setProperty("offlineWorkingBytes", static_cast<juce::int64>(r.budget.offlineWorkingBytes));
    budget->setProperty("processPrivateBytes", static_cast<juce::int64>(r.budget.processPrivateBytes));
    budget->setProperty("commitReserveBytes", static_cast<juce::int64>(r.budget.commitReserveBytes));

    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("process", juce::var(process.get()));
    root->setProperty("engine", juce::var(engine.get()));
    root->setProperty("budget", juce::var(budget.get()));
    root->setProperty("sampleRate", r.sampleRate);
    root->setProperty("blockSize", r.blockSize);
    root->setProperty("underruns", r.underruns < 0 ? juce::var() : juce::var(static_cast<juce::int64>(r.underruns)));
    root->setProperty("underrunsCount", r.deviceDropoutCountMeans.empty() ? juce::var() : juce::var(juce::String(r.deviceDropoutCountMeans)));
    engine->setProperty("preparedStrips", static_cast<int>(r.engine.preparedStrips));
    engine->setProperty("loadedInstruments", static_cast<int>(r.engine.loadedInstruments));
    engine->setProperty("instrumentBytes", static_cast<juce::int64>(r.engine.instrumentBytes));
    root->setProperty("callback", callbackTimingToVar(r.callback));
    root->setProperty("messageThread", messageThreadToVar(r.messageThread));
    root->setProperty("summary", juce::String(resourceReportForPerson(r)));
    return juce::var(root.get());
}

std::string resourceReportForPerson(const ResourceReport& r) {
    std::ostringstream s;
    s << "Tocco is using " << optForPerson(r.process.privateBytes) << " of memory";
    if (r.process.privateBytes && *r.process.privateBytes > r.budget.processPrivateBytes)
        s << " -- more than the " << formatBytesForPerson(r.budget.processPrivateBytes) << " a normal song should need";
    s << ".\n";
    // "0 KB (0 files, used by 1 region)" read as "your song has no audio" when every
    // file was streamed (seen on Sowily's live app, 2026-09-28). Say each kind only
    // when there is some of it, and say how many regions use the streamed ones.
    const auto plural = [](size_t n, const char* one, const char* many) {
        return std::to_string(n) + " " + (n == 1 ? one : many);
    };
    const size_t streamedRegions = r.engine.streamingRegions;
    const size_t decodedRegions = r.engine.regionsReferencingMedia >= streamedRegions
        ? r.engine.regionsReferencingMedia - streamedRegions : 0;
    if (r.engine.decodedFiles > 0 || r.engine.streamedFiles == 0) {
        s << "Your song's audio files loaded into memory: " << formatBytesForPerson(r.engine.decodedMediaBytes)
          << " (" << plural(r.engine.decodedFiles, "file", "files")
          << ", used by " << plural(decodedRegions, "region", "regions") << ").\n";
    }
    if (r.engine.streamedFiles > 0) {
        s << "Long files played straight from disk: " << plural(r.engine.streamedFiles, "file", "files")
          << ", used by " << plural(streamedRegions, "region", "regions") << ", using "
          << formatBytesForPerson(r.engine.streamWindowBytes + r.engine.waveformOverviewBytes)
          << " for read-ahead and waveforms instead of loading them whole.\n";
    }
    if (r.engine.streamFellBehind > 0) {
        // A block is about 11 ms at 48 kHz with 512-sample blocks; say it in time.
        const double ms = r.sampleRate > 0.0 && r.blockSize > 0
            ? 1000.0 * static_cast<double>(r.engine.streamFellBehind) * r.blockSize / r.sampleRate : 0.0;
        s << "The disk fell behind playback " << (r.engine.streamFellBehind == 1 ? "once" : "several times")
          << ", leaving about " << static_cast<int64_t>(std::llround(ms)) << " ms of silence.\n";
    }
    if (r.engine.streamFailures > 0) s << r.engine.lastStreamFailure << "\n";
    s << "Tempo-fitted and timing-edited copies: " << formatBytesForPerson(r.engine.derivedCacheBytes)
      << " of " << formatBytesForPerson(r.engine.derivedCacheBudget) << " allowed.\n";
    if (r.engine.heldAfterEvictionBytes > 0)
        s << formatBytesForPerson(r.engine.heldAfterEvictionBytes)
          << " is waiting to be freed until playback lets go of it.\n";
    if (r.engine.derivedOnDiskEntries > 0)
        s << "Tempo-fitted copies kept on disk instead of in memory: "
          << formatBytesForPerson(r.engine.derivedOnDiskBytes) << " ("
          << plural(r.engine.derivedOnDiskEntries, "copy", "copies") << "), deleted when the song closes.\n";
    if (r.engine.diskRenderFailures > 0) s << r.engine.lastDiskRenderFailure << "\n";
    s << "Free on this computer: " << optForPerson(r.process.commitAvailable) << ".\n";
    if (r.engine.mediaRefusals > 0) s << r.engine.lastRefusal << "\n";
    if (r.underruns == 1) s << "The audio device dropped out once.\n";
    else if (r.underruns > 1) s << "The audio device dropped out " << r.underruns << " times.\n";
    // F73: Tocco's own lateness, which the device count above does not include on Windows Audio.
    if (r.callback.lateBlocks > 0)
        s << "Tocco was too slow to fill the sound " << r.callback.lateBlocks << " time"
          << (r.callback.lateBlocks == 1 ? "" : "s") << " since it started (slowest block "
          << (r.callback.durationMaxMicros + 500) / 1000 << " ms, against " << (r.callback.periodMicros + 500) / 1000
          << " ms of sound per block). A larger block size in Options > Audio Settings gives it more time.\n";
    if (!r.process.unavailableReason.empty()) s << r.process.unavailableReason << "\n";
    return s.str();
}

} // namespace MusiqueBox
