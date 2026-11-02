/**
 * ArpeggiatorExpand.h
 * F67 stage 2: the arpeggio a region's written chords make, as notes on the timeline.
 *
 * This is the ONE function that decides what an arpeggiated region plays. Play (through
 * syncEngineMidiNotes), offline render and export (same sync) and Capture as MIDI all
 * call it, so what you hear, what you export and what you capture cannot disagree.
 * The live arpeggiator in the engine follows the same step rules on keys being held.
 *
 * The rules (plan §2.8), in one place:
 *   - steps sit on the song's beat grid, one every `rate` beats, counted from beat 0;
 *   - a key counts as held at a step when it went down no later than a quarter-step after
 *     the step and comes up more than a quarter-step after it;
 *   - a phrase starts when the held set goes from empty to not-empty; its step counter
 *     starts at 0 there, so playing from anywhere gives the same notes;
 *   - sustain pedal (CC64 >= 64) keeps keys held until the pedal comes up;
 *   - latch keeps the last chord after all keys are up, until the next key or the window end;
 *   - nothing is played outside the window (the region), and at most 65536 notes.
 * Thread use: main thread (it allocates).
 */
#pragma once
#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>
#include <state/ArpeggiatorModel.h>
#include <state/StateModels.h>

namespace MusiqueBox {

/** A written note, in absolute song beats. */
struct ArpInputNote {
    int pitch{60};
    double start{0.0};
    double end{0.0};
    float velocity{0.8f};
    float cents{0.0f};
};

/** A note the arpeggio plays, in absolute song beats. */
struct ArpOutputNote {
    int pitch{60};
    double start{0.0};
    double end{0.0};
    float velocity{0.8f};
    float cents{0.0f};
};

struct ArpExpansion {
    std::vector<ArpOutputNote> notes;
    int ignoredKeys{0};      // most keys over 16 held at one step (they were left out)
    bool truncated{false};   // the 65536-note ceiling was reached
};

namespace arp_expand_detail {

constexpr double kTiny = 1e-9;

/** Lengthen each note whose key comes up while the sustain pedal is down, to the pedal's lift. */
inline void applySustain(std::vector<ArpInputNote>& notes, const std::vector<std::pair<double, double>>& pedalDown) {
    for (auto& n : notes)
        for (const auto& [down, up] : pedalDown)
            if (n.end >= down - kTiny && n.end < up) n.end = std::max(n.end, up);
}

/** Walks the written keys forward in time, step by step, and answers "what is held now?". */
struct KeyWalker {
    const std::vector<ArpInputNote>& notes;   // sorted by start
    double eps;                               // a quarter-step
    bool latch;
    std::vector<size_t> active;               // keys down (indices); keys that came up are dropped once
    size_t started{0};
    ArpHeldSet latched;

    bool allStarted() const { return started >= notes.size(); }
    double nextStart() const { return notes[started].start; }

    /** The keys held at step time t (quarter-step rule), first-pressed first, at most 16;
     *  with latch, the last chord when no key is down. `ignored` = most keys left out. */
    ArpHeldSet heldAt(double t, int& ignored) {
        while (started < notes.size() && notes[started].start <= t + eps + kTiny) active.push_back(started++);
        active.erase(std::remove_if(active.begin(), active.end(),
            [&](size_t i) { return notes[i].end <= t + eps + kTiny; }), active.end());
        ArpHeldSet held;
        int over = 0;
        for (size_t i : active)
            if (!held.hold(notes[i].pitch, notes[i].velocity, notes[i].start, notes[i].cents)) ++over;
        ignored = std::max(ignored, over);
        if (held.count > 0) latched = held;
        else if (latch) held = latched;
        return held;
    }
};

/** The first grid index at or after `beat - eps` (the earliest step a key at `beat` can join). */
inline long long firstStepFor(double beat, double rate, double eps) {
    return static_cast<long long>(std::ceil((beat - eps) / rate - kTiny));
}

} // namespace arp_expand_detail

/** The note one step plays, cut at the gate and at the window's end. */
inline ArpOutputNote arpStepNote(const ArpHeldSet& held, const ArpeggiatorSettings& s, long long k, double t, double windowEnd) {
    ArpSequence seq{};
    const int len = buildArpSequence(held, s.mode, s.octaves, seq);
    const auto& step = seq[static_cast<size_t>(k % len)];
    return {step.pitch, t, std::min(t + s.gate * arpRateBeats(s.rate), windowEnd), step.velocity, step.cents};
}

/**
 * Expand written notes into the arpeggio.
 * Input: the notes (absolute beats, any order), sustain-pedal-down spans, settings, and the
 * window [windowStart, windowEnd) the arpeggio may sound in (the region). Settings must be
 * valid (arpSettingsProblem empty). Output: the notes to play, in time order.
 */
inline ArpExpansion expandArpeggio(std::vector<ArpInputNote> notes, const std::vector<std::pair<double, double>>& pedalDown,
                                   const ArpeggiatorSettings& s, double windowStart, double windowEnd) {
    using namespace arp_expand_detail;
    ArpExpansion out;
    if (notes.empty() || !arpSettingsProblem(s).empty()) return out;
    applySustain(notes, pedalDown);
    std::sort(notes.begin(), notes.end(), [](const ArpInputNote& a, const ArpInputNote& b) {
        return a.start != b.start ? a.start < b.start : a.pitch < b.pitch; });
    const double rate = arpRateBeats(s.rate);
    KeyWalker keys{notes, rate / 4.0, s.latch};
    long long k = -1;   // -1 = no phrase playing
    for (long long g = firstStepFor(notes.front().start, rate, keys.eps);; ++g) {
        const double t = static_cast<double>(g) * rate;
        if (t >= windowEnd - kTiny) break;
        const ArpHeldSet held = keys.heldAt(t, out.ignoredKeys);
        if (held.count == 0) {   // silence: the phrase ends; jump to where the next key can join
            k = -1;
            if (keys.allStarted()) break;
            g = std::max(g + 1, firstStepFor(keys.nextStart(), rate, keys.eps)) - 1;   // always forward
            continue;
        }
        if (t < windowStart - kTiny) continue;   // a step before the region: not the phrase's first
        k = k < 0 ? 0 : k + 1;
        if (out.notes.size() >= static_cast<size_t>(ArpLimits::kMaxGeneratedPerRegion)) { out.truncated = true; break; }
        out.notes.push_back(arpStepNote(held, s, k, t, windowEnd));
    }
    return out;
}

namespace arp_expand_detail {

/** The region's notes for one pass (offset = where this repeat of a loop starts). */
inline void collectPassNotes(const Region& region, double offset, std::vector<ArpInputNote>& notes) {
    for (const auto& n : region.midiNotes) {
        const double s = offset + n.startBeat;
        if (s < 0.0 || s >= region.lengthBeats) continue;
        const double e = std::min(region.lengthBeats, s + n.lengthBeats);
        if (e > s) notes.push_back({n.pitch, region.startBeat + s, region.startBeat + e, n.velocity,
                                    static_cast<float>(n.pitchOffsetCents)});
    }
}

/** Sustain pedal down/up moments (in region beats) -> pedal-down spans in absolute beats. */
inline void pedalSpans(std::vector<std::pair<double, bool>> events, const Region& region,
                       std::vector<std::pair<double, double>>& pedalDown) {
    std::stable_sort(events.begin(), events.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    double downAt = -1.0;
    for (const auto& [beat, down] : events) {
        if (down && downAt < 0.0) downAt = beat;
        else if (!down && downAt >= 0.0) { pedalDown.push_back({region.startBeat + downAt, region.startBeat + beat}); downAt = -1.0; }
    }
    if (downAt >= 0.0) pedalDown.push_back({region.startBeat + downAt, region.startBeat + region.lengthBeats});
}

} // namespace arp_expand_detail

/**
 * The notes and pedal a MIDI region plays, in absolute beats -- the same window and loop
 * rules syncEngineMidiNotes uses for an ordinary region (start inside the region, end cut
 * at its end, repeated across it when looping). Output appended to `notes` / `pedalDown`.
 */
inline void collectRegionArpInput(const Region& region, std::vector<ArpInputNote>& notes,
                                  std::vector<std::pair<double, double>>& pedalDown) {
    const double loopLen = region.loopLengthBeats > 0.0 ? region.loopLengthBeats : region.lengthBeats;
    const bool looping = region.loopEnabled && loopLen > 0.0;
    std::vector<std::pair<double, bool>> pedal;   // (beat in region, down?)
    for (double offset = 0.0; offset == 0.0 || offset < region.lengthBeats - 1e-4; offset += loopLen) {
        arp_expand_detail::collectPassNotes(region, offset, notes);
        for (const auto& c : region.controllerEvents)
            if (c.type == 0 && c.num == 64 && offset + c.beat >= 0.0 && offset + c.beat <= region.lengthBeats)
                pedal.push_back({offset + c.beat, c.value >= 64.0f});
        if (!looping) break;
    }
    arp_expand_detail::pedalSpans(std::move(pedal), region, pedalDown);
}

/** True when the region's heard take is an arpeggio already captured (it plays as written). */
inline bool regionIsCapturedArpeggio(const Region& region) {
    for (const auto& take : region.takes)
        if (take.takeId == region.activeTakeId) return take.arpCaptured;
    return false;
}

/** The arpeggio one region of an arpeggiated track plays (absolute beats). */
inline ArpExpansion expandRegionArpeggio(const Region& region, const ArpeggiatorSettings& s) {
    std::vector<ArpInputNote> notes;
    std::vector<std::pair<double, double>> pedalDown;
    collectRegionArpInput(region, notes, pedalDown);
    return expandArpeggio(std::move(notes), pedalDown, s, region.startBeat, region.startBeat + region.lengthBeats);
}

} // namespace MusiqueBox
