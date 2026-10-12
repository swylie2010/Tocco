#pragma once
/* ---------------------------------------------------------------------------
   F53 s4 -- the COMPACT resource/underrun status (spec: "Expose a compact
   resource/underrun status in existing diagnostics, with details on demand
   rather than a permanent technical dashboard").

   HOW IT FITS. ResourceReport is the full picture (Options > Memory and
   Resources, MCP get_resource_report). This module boils that picture down to
   one verdict: is anything about memory or dropouts worth a person's attention
   RIGHT NOW? The window's status bar shows the verdict only when it is "yes"
   (amber light + one short clause pointing at the details); the agent reads the
   same verdict in get_engine_status. Both doors ask the same process-wide watch,
   so they cannot disagree.

   WHY "RECENT" AND NOT "SINCE LAUNCH". The device's dropout count only ever
   grows. One dropout while Windows opened the sound card at startup would keep
   the light amber all day, and a light that is always amber teaches a person to
   ignore it. So dropouts (and blocks where the disk fell behind) count when they
   happened within the last minute; the lifetime total stays in the details.

   Not on the audio thread: called from the window's timer and the agent's
   command handler.
   --------------------------------------------------------------------------- */

#include <engine/ResourceReport.h>
#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace MusiqueBox {

/** Counts how much an ever-growing total rose within the last `windowMs`.
    The first sample is the starting point (nothing before it is "recent").
    A total that goes DOWN (the device was reopened and restarted its count)
    becomes the new starting point instead of a negative rise. */
class RecentRiseWatch {
public:
    explicit RecentRiseWatch(int64_t windowMs = 60000) : mWindowMs(windowMs) {}
    /** Record the total seen at `nowMs`. Negative totals mean "not reported"
        and are ignored. */
    void observe(int64_t total, int64_t nowMs);
    /** How much the total rose in the window ending at `nowMs`. */
    int64_t riseWithinWindow(int64_t nowMs) const;
private:
    int64_t mWindowMs;
    bool mHaveStart{false};
    int64_t mLastTotal{0};
    std::deque<std::pair<int64_t, int64_t>> mRises; // (when, how much)
};

/** The verdict. `line` is ALWAYS filled, healthy or not, so an agent never has
    to guess what an empty string means. */
struct ResourceHealth {
    bool needsAttention{false};
    std::vector<std::string> reasons; // short clauses, most urgent first; empty when healthy
    std::string line;                 // one sentence for a person or an agent
};

/** Judge one report. Pure: same inputs, same verdict. `recentDropouts` and
    `recentFellBehind` come from RecentRiseWatch. Unknown measurements never
    raise attention and are never claimed as fine either. */
ResourceHealth judgeResourceHealth(const ResourceReport& report, int64_t recentDropouts, int64_t recentFellBehind);

/** Process-wide: feed this report to the shared watches and judge it. The
    window and the agent both call this, so they always agree. Thread-safe. */
ResourceHealth observeAndJudgeResourceHealth(const ResourceReport& report, int64_t nowMs);

/** As judgeResourceHealth's verdict, for MCP. */
juce::var resourceHealthToVar(const ResourceHealth& health);

/** What the status bar appends when attention is needed ("" when healthy). */
std::string resourceHealthStatusClause(const ResourceHealth& health);

/** Tests only: forget what the shared watches have seen. */
void resetResourceHealthWatchesForTest();

} // namespace MusiqueBox
