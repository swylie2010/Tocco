#pragma once
/* ---------------------------------------------------------------------------
   F53 -- Room for the Song. What Tocco is holding in memory, and how much room
   the machine has left.

   WHY THIS EXISTS. Tocco decodes every audio file a song uses into RAM, and the
   stretched copies it makes when tempo changes are kept too. Nobody could see
   either number, so "Tocco is slow on big songs" could not be told apart from
   "the compiler ate the RAM" (the September 10 runtime-memory note). This module
   answers one question in one place, for the menu and the agent alike: what does
   the running Tocco process hold, what is it for, and how close is the budget?

   RULES IT KEEPS.
   - A measurement the operating system refused to give is UNAVAILABLE, never 0.
     (preflight once printed "Only 0 GB RAM free" from a failed query.)
   - Bytes held by a buffer that has left the cache but is still playing are
     reported as HELD, not reclaimed -- they are not free until the audio thread
     lets go of the snapshot that uses them.
   - Nothing here runs on the audio thread.
   --------------------------------------------------------------------------- */

#include <cstdint>
#include <optional>
#include <string>
#include <juce_core/juce_core.h>
#include <engine/CallbackTiming.h>
#include <engine/MessageThreadWatch.h>

namespace MusiqueBox {

constexpr uint64_t kMiB = 1024ull * 1024ull;
constexpr uint64_t kGiB = 1024ull * kMiB;

/** The F53 supported envelope for the bundled engine. These are the spec's
    acceptance budgets, not measurements. */
struct ResourceBudget {
    uint64_t decodedMediaBytes{768 * kMiB};
    uint64_t derivedCacheBytes{256 * kMiB};
    uint64_t offlineWorkingBytes{512 * kMiB};
    uint64_t processPrivateBytes{2 * kGiB};
    /** Commit the machine must keep free after a decode. Below it Tocco refuses
        to load more audio instead of pushing Windows into swap or a crash. */
    uint64_t commitReserveBytes{1 * kGiB};
};

/** What Windows says about this process and the machine. Each field is empty
    when the query failed -- that is "unknown", and it is never shown as zero. */
struct ProcessMemory {
    std::optional<uint64_t> privateBytes;
    std::optional<uint64_t> workingSet;
    std::optional<uint64_t> peakWorkingSet;
    std::optional<uint64_t> commitAvailable;
    std::optional<uint64_t> commitLimit;
    std::optional<uint64_t> physicalAvailable;
    std::optional<uint64_t> physicalTotal;
    // F73: the process heap, as Windows sums it (HeapSummary): what the program's live
    // allocations hold, and what the heap has committed for them. Committed minus allocated
    // is memory freed by the program but kept by the heap for reuse -- still "private bytes".
    std::optional<uint64_t> heapAllocated;
    std::optional<uint64_t> heapCommitted;
    std::string unavailableReason; // "" when everything was measured
};

/** Ask the operating system. Cheap (two syscalls); message or worker thread. */
ProcessMemory measureProcessMemory();

/** Bytes a decoded float buffer of this shape would take, or empty when the shape
    is nonsense (negative, zero channels) or the product would overflow 64 bits.
    Called BEFORE allocating, so a hostile header is refused by arithmetic. */
std::optional<uint64_t> estimateFloatBufferBytes(int64_t frames, int64_t channels);

/** What the engine itself holds. Filled by AudioEngine::getMemoryCounters(). */
struct EngineMemoryCounters {
    uint64_t decodedMediaBytes{0};   // unique decoded files the song plays
    size_t decodedFiles{0};
    size_t regionsReferencingMedia{0};
    uint64_t derivedCacheBytes{0};   // stretched / timing renders in the cache
    size_t derivedCacheEntries{0};
    uint64_t derivedCacheBudget{0};
    uint64_t heldAfterEvictionBytes{0}; // left the cache, still pinned by a snapshot
    size_t retiredSnapshotsPending{0};
    int leakedSnapshots{0};
    size_t mediaRefusals{0};         // files not playing, each with its sentence (memory, damage, network path)
    std::string lastRefusal;         // the sentence for the latest one, "" if none
    // F53 s2: long files played from disk through read-ahead windows.
    size_t streamedFiles{0};
    size_t streamingRegions{0};      // one window each
    uint64_t streamWindowBytes{0};
    uint64_t waveformOverviewBytes{0};
    int64_t streamFellBehind{0};     // silent blocks: the disk fell behind playback
    int64_t streamJumpWaits{0};      // silent blocks: a jump waited for its window
    size_t streamFailures{0};
    std::string lastStreamFailure;
    // F53 s4: finished tempo stretches kept on disk (DiskRender) instead of in memory.
    uint64_t derivedOnDiskBytes{0};
    size_t derivedOnDiskEntries{0};
    size_t diskStretchRegions{0};    // regions playing one, each through its own window
    size_t diskRenderFailures{0};    // stretches kept in memory because the disk refused them
    std::string lastDiskRenderFailure;
    // F73: strips whose buffers exist (a strip costs memory only once a track uses it).
    size_t preparedStrips{0};
    // F73: strips holding a loaded sampled instrument (a closed song's are let go).
    size_t loadedInstruments{0};
    // F73: the sampled instruments' recordings, each counted once however many tracks
    // play it. Part of the decoded-audio budget: whole decodes get what they leave.
    uint64_t instrumentBytes{0};
};

struct ResourceReport {
    ProcessMemory process;
    EngineMemoryCounters engine;
    ResourceBudget budget;
    double sampleRate{0.0};
    int blockSize{0};
    int64_t underruns{-1}; // -1 = this device does not report them
    // F73: what `underruns` counts on this driver, in words ("" = no device was asked).
    std::string deviceDropoutCountMeans;
    // F73: Tocco's own timing of the device callback, and of the window's message thread.
    CallbackTimingSnapshot callback;
    MessageThreadWatchSnapshot messageThread;
};

/** Structured form for MCP. Unavailable measurements are JSON null. */
juce::var resourceReportToVar(const ResourceReport& report);
/** Plain sentences for a person, largest thing first. */
std::string resourceReportForPerson(const ResourceReport& report);
/** "1.2 GB", "340 MB", "12 KB". */
std::string formatBytesForPerson(uint64_t bytes);

} // namespace MusiqueBox
