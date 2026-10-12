/** Song transposition is an absolute 12-EDO semitone offset from source material.
 * Events own [start, next start); the scalar is the legacy value before events.
 * These helpers allocate only on the state thread, never during playback.
 */
#pragma once
#include <algorithm>
#include <cmath>
#include <string>
#include <set>
#include <vector>

namespace MusiqueBox {
struct TranspositionEvent {
    std::string id;
    double startBeat{0};
    int semitones{0};
};

struct TranspositionMap {
    static constexpr size_t maxEvents = 4096;
    std::vector<TranspositionEvent> events;

    /** Return the absolute offset at a beat, without allocation. */
    int valueAtBeat(double beat, int initial = 0) const {
        const auto next = std::upper_bound(events.begin(), events.end(), beat,
            [](double value, const auto& event) { return value < event.startBeat; });
        return next == events.begin() ? initial : std::prev(next)->semitones;
    }

    /** Canonical order is required by the allocation-free lookup. */
    void sortEvents() {
        std::sort(events.begin(), events.end(), [](const auto& a, const auto& b) {
            return a.startBeat != b.startBeat ? a.startBeat < b.startBeat : a.id < b.id;
        });
    }

    /** Validate untrusted input before publishing or changing any project state. */
    std::string validate() const {
        if (events.size() > maxEvents) return "Transposition supports at most 4096 events.";
        std::set<std::string> ids;
        std::set<double> beats;
        for (const auto& event : events) {
            if (event.id.empty() || event.id.size() > 128 || !std::isfinite(event.startBeat)
                || event.startBeat < 0 || event.semitones < -24 || event.semitones > 24)
                return "Transposition needs an ID, a finite nonnegative beat and -24 to +24 semitones.";
            if (!ids.insert(event.id).second || !beats.insert(event.startBeat).second)
                return "Transposition events must have unique IDs and beats.";
        }
        return {};
    }
};
} // namespace MusiqueBox
