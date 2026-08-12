#pragma once
#include <juce_audio_basics/juce_audio_basics.h>
#include <vector>
#include <algorithm>
#include <cmath>

namespace MusiqueBox {

struct TempoEventInfo {
    double tick;
    double bpm;
};

/**
 * Collects all valid tempo events from a MIDI file without sorting.
 * Ignores tempo events where secondsPerQuarter <= 0.0 (malformed).
 */
inline std::vector<TempoEventInfo> collectAllTempos(const juce::MidiFile& mf) {
    std::vector<TempoEventInfo> tempos;
    for (int i = 0; i < mf.getNumTracks(); ++i) {
        const auto* seq = mf.getTrack(i);
        if (!seq) continue;
        for (int j = 0; j < seq->getNumEvents(); ++j) {
            auto* holder = seq->getEventPointer(j);
            const auto& m = holder->message;
            if (!m.isTempoMetaEvent()) continue;
            double secondsPerQuarter = m.getTempoSecondsPerQuarterNote();
            if (secondsPerQuarter <= 0.0) continue;
            tempos.push_back({ m.getTimeStamp(), 60.0 / secondsPerQuarter });
        }
    }
    return tempos;
}

/**
 * Scans a JUCE MidiFile for all distinct tempo events, sorted by tick.
 * Deduplicates ticks where the last event at any given tick wins.
 */
inline std::vector<TempoEventInfo> scanMidiTempos(const juce::MidiFile& mf) {
    auto tempos = collectAllTempos(mf);
    std::stable_sort(tempos.begin(), tempos.end(), [](const TempoEventInfo& a, const TempoEventInfo& b) {
        return a.tick < b.tick;
    });
    std::vector<TempoEventInfo> uniqueTickTempos;
    for (const auto& t : tempos) {
        auto it = std::find_if(uniqueTickTempos.begin(), uniqueTickTempos.end(), [&](const TempoEventInfo& ut) {
            return std::abs(ut.tick - t.tick) < 1e-5;
        });
        if (it == uniqueTickTempos.end()) {
            uniqueTickTempos.push_back(t);
        } else {
            it->bpm = t.bpm;
        }
    }
    std::vector<TempoEventInfo> distinctTempos;
    for (const auto& t : uniqueTickTempos) {
        if (distinctTempos.empty() || std::abs(distinctTempos.back().bpm - t.bpm) > 0.01) {
            distinctTempos.push_back(t);
        }
    }
    return distinctTempos;
}

} // namespace MusiqueBox
