/**
 * NoteKeyReading.h -- what key and scale a take's own notes are in. Read-only.
 *
 * WHY (Hearing H1): on the first real song, `analyze_song` called the vocal C major at 0.66 while
 * its notes measured F minor pentatonic (N38). `analyze_song` reads the whole mixed sound and also
 * changes the song (it sets a reference track). An AI arranging for a singer needs the key of the
 * SINGER's notes, without touching the song.
 *
 * How the parts fit: `analyze_pitch` finds the notes (PitchAnalyzer). `readKeyFromNotes` weighs
 * each pitch class by how long it is sung, then gives two independent readings:
 *  - a best-fitting key and its runner-up (Krumhansl-Schmuckler profiles, the same ones
 *    SongAnalyzer uses), each with its fit, so a close call is visible as a close call;
 *  - the notes that carry 90% of the singing, and every scale in Tocco's catalogue whose notes
 *    are exactly that set. Several scales can share a set (F minor pentatonic = Ab major
 *    pentatonic); all of them are named, most-sung root first. Tocco does not pick for you.
 * It never says whether the singing is good; it says what was sung.
 */
#pragma once

#include <engine/PitchAnalyzer.h>
#include <engine/SongAnalyzer.h>
#include <theory/MusicTheory.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <string>
#include <vector>

namespace MusiqueBox {

struct KeyReading {
    bool known = false;                  // false: no confident notes to read
    std::string best, runnerUp;          // e.g. "F minor", "Ab major"
    double bestFit = 0, runnerUpFit = 0; // correlation, -1..1
    std::vector<std::string> coreNotes;  // notes carrying 90% of the sung time, most-sung first
    double coreShare = 0;                // the share of sung time they carry
    std::vector<std::string> scales;     // catalogue scales with exactly the core notes
    double sungSeconds = 0;
};

namespace keyreading {

/** Seconds sung on each pitch class (0 = C). Notes with no length are ignored. */
inline std::array<double, 12> timePerPitchClass(const std::vector<PitchNoteEvent>& notes) {
    std::array<double, 12> time{};
    for (const auto& n : notes)
        if (n.durationSec > 0 && std::isfinite(n.durationSec)) time[static_cast<size_t>(((n.targetPitch % 12) + 12) % 12)] += n.durationSec;
    return time;
}

/** Pearson correlation of `time` against `profile` rotated to `root`. */
inline double fit(const std::array<double, 12>& time, const double* profile, int root) {
    double mt = 0, mp = 0;
    for (int i = 0; i < 12; ++i) { mt += time[i] / 12; mp += profile[i] / 12; }
    double num = 0, dt = 0, dp = 0;
    for (int i = 0; i < 12; ++i) {
        const double t = time[static_cast<size_t>((i + root) % 12)] - mt, p = profile[i] - mp;
        num += t * p; dt += t * t; dp += p * p;
    }
    return dt > 0 && dp > 0 ? num / std::sqrt(dt * dp) : 0;
}

/** Fills best and runner-up keys over all 24 major and minor keys. */
inline void bestKeys(const std::array<double, 12>& time, KeyReading& out) {
    struct Candidate { double r; std::string name; };
    std::vector<Candidate> all;
    for (int root = 0; root < 12; ++root) {
        all.push_back({fit(time, SongAnalyzer::KrumhanslMajorProfile, root), std::string(SongAnalyzer::KeyNames[root]) + " major"});
        all.push_back({fit(time, SongAnalyzer::KrumhanslMinorProfile, root), std::string(SongAnalyzer::KeyNames[root]) + " minor"});
    }
    std::sort(all.begin(), all.end(), [](const Candidate& a, const Candidate& b) { return a.r > b.r; });
    out.best = all[0].name; out.bestFit = all[0].r;
    out.runnerUp = all[1].name; out.runnerUpFit = all[1].r;
}

/** The fewest pitch classes, most-sung first, that carry at least 90% of the sung time. */
inline std::vector<int> corePitchClasses(const std::array<double, 12>& time, double total, double& share) {
    std::vector<int> order(12);
    for (int i = 0; i < 12; ++i) order[static_cast<size_t>(i)] = i;
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) { return time[static_cast<size_t>(a)] > time[static_cast<size_t>(b)]; });
    std::vector<int> core; double carried = 0;
    for (int pc : order) {
        if (carried >= 0.9 * total || time[static_cast<size_t>(pc)] <= 0) break;
        core.push_back(pc); carried += time[static_cast<size_t>(pc)];
    }
    share = total > 0 ? carried / total : 0;
    return core;
}

/** Every 12-tone catalogue scale, at every root, whose notes are exactly `core`. Most-sung root first. */
inline std::vector<std::string> scalesWithNotes(const std::vector<int>& core) {
    std::array<bool, 12> want{};
    for (int pc : core) want[static_cast<size_t>(pc)] = true;
    std::vector<std::string> named;
    for (int pc : core) {                                   // core is most-sung first, so roots are too
        for (const auto& [key, def] : getLoadedScalesMap()) {
            bool twelveTone = !def.intervals.empty();       // microtonal scales are not 12-tone sets
            for (double c : def.cents) twelveTone = twelveTone && std::abs(c - 100 * std::round(c / 100)) < 1;
            if (!twelveTone || def.intervals.size() != core.size()) continue;
            std::array<bool, 12> has{};
            for (int iv : def.intervals) has[static_cast<size_t>(((pc + iv) % 12 + 12) % 12)] = true;
            if (has == want) named.push_back(std::string(SongAnalyzer::KeyNames[pc]) + " " + def.name);
        }
    }
    return named;
}

} // namespace keyreading

/** Input: a take's notes. Output: the reading (see the top of this file). Side effects: none. */
inline KeyReading readKeyFromNotes(const std::vector<PitchNoteEvent>& notes) {
    KeyReading out;
    const auto time = keyreading::timePerPitchClass(notes);
    for (double t : time) out.sungSeconds += t;
    if (out.sungSeconds <= 0) return out;
    out.known = true;
    keyreading::bestKeys(time, out);
    const auto core = keyreading::corePitchClasses(time, out.sungSeconds, out.coreShare);
    for (int pc : core) out.coreNotes.push_back(SongAnalyzer::KeyNames[pc]);
    out.scales = keyreading::scalesWithNotes(core);
    return out;
}

/** The reading as JSON for `analyze_pitch`'s answer. Side effects: none. */
inline juce::var keyReadingToVar(const KeyReading& k) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();   // owned from the start (rule R21 s3)
    o->setProperty("known", k.known);
    o->setProperty("measured_from", "this take's own notes, weighted by how long each is sung");
    if (!k.known) {
        o->setProperty("note", "No confident notes were found, so no key can be read from this take.");
        return juce::var(o.get());
    }
    juce::Array<juce::var> core, scales;
    for (const auto& n : k.coreNotes) core.add(juce::String(n));
    for (const auto& s : k.scales) scales.add(juce::String(s));
    o->setProperty("best_key", juce::String(k.best));
    o->setProperty("best_fit", k.bestFit);
    o->setProperty("runner_up", juce::String(k.runnerUp));
    o->setProperty("runner_up_fit", k.runnerUpFit);
    o->setProperty("core_notes", core);
    o->setProperty("core_share", k.coreShare);
    o->setProperty("scales_with_exactly_these_notes", scales);
    o->setProperty("sung_seconds", k.sungSeconds);
    o->setProperty("note", "Fits run -1 to 1; a runner-up close to the best is a close call. Several scales can share the "
                           "same notes; they are all listed, most-sung root first. This reads the singer's notes, not "
                           "the whole mix, and it does not change the song.");
    return juce::var(o.get());
}

} // namespace MusiqueBox
