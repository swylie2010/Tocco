/**
 * DeliveryReading.h -- how a vocal was sung: where it pushes, holds back, breaks, how it holds its
 * long notes, and where each phrase comes in against the beat. Read-only; never a grade.
 *
 * WHY (Hearing H4): the first real song's backing was *"not at all related to the vocals"*. Words
 * and notes say WHAT was sung; an arranger answers HOW it was sung -- a phrase pushed hard, a line
 * pulled back to almost nothing, a late entry. An AI cannot hear that, so Tocco measures the parts
 * of it that can be measured and says each one at its time. What a moment MEANS stays with the AI
 * and the person; Tocco only says what it measured and where.
 *
 * How the parts fit: the pitch job gives frames (pitch + confidence) and, on the same grid, the
 * loudness of each frame. `readDelivery` finds phrases (sound separated by quiet), gives each its
 * level against the take's typical phrase, finds breaks (pitch lost while the voice still sounds),
 * describes each long note (vibrato or straight), and, when the take's place in the song is known,
 * says where each phrase enters against the nearest half beat. `deliveryText` writes it as plain
 * lines an AI can quote to the person.
 */
#pragma once

#include <engine/PitchAnalyzer.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace MusiqueBox {

struct DeliveryMoment {
    double sec = 0;        // seconds into the take
    std::string what;      // what was measured, in words
    double breakMs = 0;    // R38 N40: a break's length; 0 for any other moment
};

struct DeliveryPhrase {
    double start = 0, end = 0;  // seconds into the take
    double levelDb = 0;         // average level of the phrase
    double againstTypicalDb = 0;// its level against the take's typical (median) phrase
    std::string entry;          // where it comes in against the beat, or "" when not measured
};

struct DeliveryReading {
    std::vector<DeliveryPhrase> phrases;
    std::vector<DeliveryMoment> moments;
    std::string timingNote;     // why entries were not measured, when they were not
    std::string barsNote;       // how bars were counted, when it matters
};

/** Where the take sits in the song. Both functions empty = timing against the beat is not measured. */
struct DeliveryClock {
    std::function<double(double)> beatAt;    // take seconds -> song beat
    std::function<double(double)> secondAt;  // song beat -> take seconds
    int beatsPerBar = 4;
    std::string whyUnknown;                  // said instead, when the clock is empty
    std::string barsNote;                    // e.g. meter changes not followed
};

namespace delivery {

inline bool voiced(const PitchFrame& f) { return f.f0Hz > 0.0f && f.confidence >= 0.65f; }

/** Energy average of dB values: loud moments count as loud, as the ear hears them. */
inline double energyMeanDb(const std::vector<float>& db, size_t from, size_t to) {
    double sum = 0; size_t n = 0;
    for (size_t k = from; k < to && k < db.size(); ++k) { sum += std::pow(10.0, db[k] / 10.0); ++n; }
    return n ? 10.0 * std::log10(std::max(1e-12, sum / static_cast<double>(n))) : -120.0;
}

/** The level a frame must pass to count as sound: 35 dB under the take's loud parts, never under -60 dB. */
inline float soundFloor(std::vector<float> db) {
    if (db.empty()) return -60.0f;
    std::nth_element(db.begin(), db.begin() + static_cast<long>(db.size() * 95 / 100), db.end());
    return std::max(-60.0f, db[db.size() * 95 / 100] - 35.0f);
}

/** Runs of sound, joined across gaps shorter than 0.3 s; runs under 0.25 s are dropped. Frame indices. */
inline std::vector<std::pair<size_t, size_t>> phraseSpans(const std::vector<float>& db, double hopSec) {
    const float floor = soundFloor(db);
    const size_t join = static_cast<size_t>(0.3 / hopSec), shortest = static_cast<size_t>(0.25 / hopSec);
    std::vector<std::pair<size_t, size_t>> spans;
    for (size_t k = 0; k < db.size(); ++k) {
        if (db[k] <= floor) continue;
        if (!spans.empty() && k - spans.back().second <= join) spans.back().second = k + 1;
        else spans.push_back({k, k + 1});
    }
    spans.erase(std::remove_if(spans.begin(), spans.end(), [&](auto& s) { return s.second - s.first < shortest; }), spans.end());
    return spans;
}

/** "1:07.4" for seconds, rounded to the nearest tenth (0.99 s is "0:01.0", not "0:00.9"). */
inline std::string clock(double sec) {
    const long tenths = std::lround(std::max(0.0, sec) * 10);
    const long whole = tenths / 10;
    std::ostringstream out;
    out << whole / 60 << ":" << (whole % 60 < 10 ? "0" : "") << whole % 60 << "." << tenths % 10;
    return out.str();
}

/** Where a phrase starting at `sec` comes in against the nearest half beat, in words. */
inline std::string entryAgainstBeat(double sec, const DeliveryClock& clock) {
    const double beat = clock.beatAt(sec), grid = std::round(beat * 2.0) / 2.0;
    const double ms = (sec - clock.secondAt(grid)) * 1000.0;
    const int bar = static_cast<int>(std::floor(grid / clock.beatsPerBar)) + 1;
    const double beatInBar = grid - (bar - 1) * clock.beatsPerBar + 1;
    std::ostringstream where;
    where << "bar " << bar << " beat " << beatInBar;
    if (std::abs(ms) < 20) return "comes in on " + where.str() + " (within 20 ms)";
    std::ostringstream out;
    out << "comes in " << static_cast<int>(std::lround(std::abs(ms))) << " ms " << (ms > 0 ? "after " : "before ") << where.str();
    return out.str();
}

/** Short losses of pitch inside a phrase while its level stays up: a break, rasp or breathy sound. */
inline void findBreaks(const std::vector<PitchFrame>& frames, const std::vector<float>& db, const DeliveryPhrase& p,
                       size_t from, size_t to, double hopSec, std::vector<DeliveryMoment>& out) {
    const size_t least = static_cast<size_t>(std::ceil(0.035 / hopSec)), most = static_cast<size_t>(0.3 / hopSec);
    size_t k = from;
    while (k < to) {
        if (voiced(frames[k])) { ++k; continue; }
        const size_t gap = k;
        while (k < to && !voiced(frames[k])) ++k;
        const bool inside = gap > from && k < to, sized = k - gap >= least && k - gap <= most;
        if (inside && sized && energyMeanDb(db, gap, k) >= p.levelDb - 12) {
            std::ostringstream what;
            what << "the pitch drops out for " << static_cast<int>(std::lround((k - gap) * hopSec * 1000))
                 << " ms while the voice keeps sounding (a break, rasp or breathy sound)";
            out.push_back({frames[gap].timeSec, what.str(), (k - gap) * hopSec * 1000});
        }
    }
}

/** How a note of 0.6 s or more is held: vibrato (how wide, how fast) or straight. */
inline void describeLongNote(const std::vector<PitchFrame>& frames, const PitchNoteEvent& note, std::vector<DeliveryMoment>& out) {
    if (note.durationSec < 0.6) return;
    std::vector<double> cents;
    for (const auto& f : frames)
        if (f.timeSec >= note.startSec + 0.1 && f.timeSec < note.startSec + note.durationSec - 0.05 && voiced(f))
            cents.push_back(1200.0 * std::log2(f.f0Hz / note.medianF0Hz));
    if (cents.size() < 8) return;
    std::vector<double> sorted = cents;
    std::sort(sorted.begin(), sorted.end());
    const double width = (sorted[sorted.size() * 95 / 100] - sorted[sorted.size() * 5 / 100]) / 2;
    int swings = 0;
    for (size_t k = 1; k < cents.size(); ++k) if ((cents[k - 1] < 0) != (cents[k] < 0)) ++swings;
    const double rate = swings / 2.0 / (note.durationSec - 0.15);
    std::ostringstream what;
    what << "a long note (" << std::lround(note.durationSec * 10) / 10.0 << " s) ";
    if (width >= 15 && rate >= 3 && rate <= 9)
        what << "with vibrato about " << std::lround(width) << " cents each way, " << std::lround(rate * 10) / 10.0 << " swings a second";
    else
        what << "held straight (it moves about " << std::lround(width) << " cents each way)";
    out.push_back({note.startSec, what.str()});
}

} // namespace delivery

/**
 * Input: the pitch frames and each frame's level (dB, same grid), the frame step in seconds, the
 * notes, and where the take sits in the song. Output: the reading. Side effects: none.
 */
inline DeliveryReading readDelivery(const std::vector<PitchFrame>& frames, const std::vector<float>& levelsDb,
                                    double hopSec, const std::vector<PitchNoteEvent>& notes, const DeliveryClock& clock) {
    DeliveryReading out;
    if (frames.empty() || frames.size() != levelsDb.size() || hopSec <= 0) return out;
    const auto spans = delivery::phraseSpans(levelsDb, hopSec);
    std::vector<double> levels;
    for (const auto& [from, to] : spans) levels.push_back(delivery::energyMeanDb(levelsDb, from, to));
    std::vector<double> sorted = levels;
    std::sort(sorted.begin(), sorted.end());
    const double typical = sorted.empty() ? 0 : sorted[sorted.size() / 2];
    const bool timed = clock.beatAt && clock.secondAt;
    out.timingNote = timed ? "" : clock.whyUnknown.empty() ? "Where this take sits in the song is not known." : clock.whyUnknown;
    out.barsNote = timed ? clock.barsNote : "";
    for (size_t s = 0; s < spans.size(); ++s) {
        DeliveryPhrase p{frames[spans[s].first].timeSec, frames[spans[s].second - 1].timeSec + hopSec, levels[s], levels[s] - typical, ""};
        if (timed) p.entry = delivery::entryAgainstBeat(p.start, clock);
        delivery::findBreaks(frames, levelsDb, p, spans[s].first, spans[s].second, hopSec, out.moments);
        out.phrases.push_back(p);
    }
    for (const auto& note : notes) delivery::describeLongNote(frames, note, out.moments);
    std::sort(out.moments.begin(), out.moments.end(), [](const auto& a, const auto& b) { return a.sec < b.sec; });
    return out;
}

namespace delivery {
constexpr size_t kBreaksShown = 3;   // R38 N40: breaks named per phrase in the short reading

/** One line for a phrase's breaks: the longest few, at their times. */
inline std::string breaksLine(std::vector<DeliveryMoment> breaks) {
    std::stable_sort(breaks.begin(), breaks.end(), [](const auto& a, const auto& b) { return a.breakMs > b.breakMs; });
    if (breaks.size() > kBreaksShown) breaks.resize(kBreaksShown);
    std::sort(breaks.begin(), breaks.end(), [](const auto& a, const auto& b) { return a.sec < b.sec; });
    std::ostringstream out;
    out << (breaks.size() == 1 ? std::string("at ") : "longest " + std::to_string(breaks.size()) + ": ");
    for (size_t i = 0; i < breaks.size(); ++i)
        out << (i ? ", " : "") << clock(breaks[i].sec) << " for " << std::lround(breaks[i].breakMs) << " ms";
    return out.str();
}

/** A phrase's moments: each long note on its own line, the breaks counted on one line (or all, if asked). */
inline void phraseMoments(std::ostringstream& out, const std::vector<DeliveryMoment>& moments, bool allBreaks,
                          bool& anyCut) {
    std::vector<DeliveryMoment> breaks;
    for (const auto& m : moments) {
        if (m.breakMs > 0 && !allBreaks) { breaks.push_back(m); continue; }
        out << "  " << clock(m.sec) << " " << m.what << ".\n";
    }
    if (breaks.empty()) return;
    anyCut = anyCut || breaks.size() > kBreaksShown;
    out << "  " << breaks.size() << (breaks.size() == 1 ? " break" : " breaks")
        << " (the pitch drops out while the voice keeps sounding: a break, rasp or breathy sound), "
        << breaksLine(breaks) << ".\n";
}
} // namespace delivery

/**
 * The reading as plain lines, phrase by phrase, each moment under its phrase. Breaks are counted per phrase
 * with the longest three named (R38 N40: on a real 4:39 vocal, 373 one-line breaks were 93% of a 41 KB reply);
 * `allBreaks` lists every one on its own line. Side effects: none.
 */
inline std::string deliveryText(const DeliveryReading& r, bool allBreaks = false) {
    std::ostringstream out;
    out << "How this take was sung, phrase by phrase. Measured, not judged: what a moment means is for you and "
           "the person. Levels are against this take's typical phrase.\n";
    if (!r.timingNote.empty()) out << "Entries against the beat: not measured. " << r.timingNote << "\n";
    else out << "Entries are measured from where the sound starts, against the nearest half beat.\n";
    if (!r.barsNote.empty()) out << r.barsNote << "\n";
    if (r.phrases.empty()) out << "No phrases found: the take is silent or too quiet to read.\n";
    size_t m = 0;
    bool anyCut = false;
    for (size_t i = 0; i < r.phrases.size(); ++i) {
        const auto& p = r.phrases[i];
        const double d = p.againstTypicalDb;
        out << "\nPhrase " << i + 1 << ", " << delivery::clock(p.start) << " to " << delivery::clock(p.end) << ": "
            << (d >= 3 ? "pushes, " : d <= -3 ? "holds back, " : "at its usual level, ")
            << (d >= 0 ? "+" : "") << std::lround(d * 10) / 10.0 << " dB";
        if (!p.entry.empty()) out << "; " << p.entry;
        out << ".\n";
        std::vector<DeliveryMoment> inPhrase;
        for (; m < r.moments.size() && r.moments[m].sec < p.end; ++m)
            if (r.moments[m].sec >= p.start) inPhrase.push_back(r.moments[m]);
        delivery::phraseMoments(out, inPhrase, allBreaks, anyCut);
    }
    if (anyCut) out << "\nOnly the longest " << delivery::kBreaksShown << " breaks of a phrase are named; "
                       "hear_delivery with breaks=all lists every one.\n";
    return out.str();
}

} // namespace MusiqueBox
