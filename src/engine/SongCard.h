/**
 * SongCard.h -- everything Tocco can measure about a recorded vocal, on one short card (about 1.5 KB).
 *
 * WHY (R38, Claude2's 0.1.6 test, "What Tocco should do by itself"): learning one song cost Claude2
 * "hundreds of thousands of tokens" over many calls and hand-made scripts: tempo, felt beat, key,
 * range, where the voice rests, big moments. "As one compact song card of under 2 KB, with details on
 * request, the same facts would cost about 500 tokens." Sowily: "Tocco should be doing that for you and
 * only telling you it did that." So `read_song_card` runs the measurements once, in one job, and this
 * file writes what they found as a few plain lines. Every line names the tool that gives the detail.
 * Measured, never judged: no line says whether anything is good.
 *
 * Pure: the job (state/PitchTakeJobs.cpp) gathers the facts; this only writes them.
 */
#pragma once

#include <engine/DeliveryReading.h>
#include <engine/NoteKeyReading.h>
#include <engine/RecordingTempo.h>

#include <algorithm>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace MusiqueBox {

/** One moment worth naming on the card: a shape Tocco spotted (a leap, a sigh), at its time. */
struct CardMoment { double sec = 0; std::string what; };

struct SongCardFacts {
    std::string label;          // "\"Vox\" (region rgn_1, take take_1)"
    double seconds = 0;         // the take's length
    double songBpm = 120;       // the song's tempo now
    TempoReading tempo;
    KeyReading key;
    int lowestMidi = -1, highestMidi = -1;
    DeliveryReading delivery;
    std::vector<CardMoment> moments;
    std::string words;          // one line about words, already written ("" = not known)
    std::string feel;           // R39: one line about how the song walks, already written (song_feel::feelLine)
};

namespace songcard {

inline std::string fixed1(double v) { std::ostringstream o; o << std::fixed << std::setprecision(1) << v; return o.str(); }
/** A number with `places` decimals: the adopt command gets the measurement's own precision (review, 2026-11-11). */
inline std::string fixedN(double v, int places) { std::ostringstream o; o << std::fixed << std::setprecision(places) << v; return o.str(); }

inline std::string noteName(int midi) {
    static const char* names[] = {"C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B"};
    return midi < 0 ? "?" : std::string(names[midi % 12]) + std::to_string(midi / 12 - 1);
}

/** The tempo line: the measured tempo and what to do about the song's tempo, or why it is not known. */
inline std::string tempoLine(const SongCardFacts& f) {
    if (!f.tempo.known) return "Tempo: not measured steadily (" + f.tempo.why + "). Bar numbers use the song's "
                               + fixed1(f.songBpm) + " BPM, which may not be the recording's.";
    if (!f.tempo.steady && f.tempo.perMinuteBpm.size() > 1) {
        // R38, first real vocal: it rose 132.0 to 135.1. One tempo cannot hold such a song, so no lock is suggested.
        const auto [lo, hi] = std::minmax_element(f.tempo.perMinuteBpm.begin(), f.tempo.perMinuteBpm.end());
        return "Tempo: about " + fixed1(f.tempo.bpm) + " BPM overall, but it changes speed (minute by minute " + fixed1(*lo)
               + " to " + fixed1(*hi) + "), so no one tempo fits the whole song and bar numbers drift against it.";
    }
    std::string s = "Tempo: about " + fixed1(f.tempo.bpm) + " BPM" + (f.tempo.steady ? ", steady" : ", NOT steady");
    if (f.tempo.otherBpm > 0) s += " (or " + fixed1(f.tempo.otherBpm) + ": " + (f.tempo.otherBpm < f.tempo.bpm ? "half" : "double")
                                  + " time; which is felt is the person's call)";
    if (!f.tempo.steady)
        s += ". Too little of it to tell whether one tempo holds, so no lock is suggested.";
    else if (std::abs(f.tempo.bpm - f.songBpm) > 0.25)
        s += ". The song is at " + fixed1(f.songBpm) + " BPM, so bar numbers do not follow this recording yet: ask the "
             "person, then adopt_recording_tempo bpm=" + fixedN(f.tempo.bpm, 2) + " first_beat_sec="
             + fixedN(f.tempo.firstBeatSec, 3) + ".";
    else s += ", the song's tempo.";
    return s;
}

/** The key and range line. */
inline std::string keyLine(const SongCardFacts& f) {
    if (!f.key.known) return "Key: no confident notes to read.";
    std::string s = "Key of the sung notes: " + f.key.best + " (runner-up " + f.key.runnerUp + "); core notes";
    for (const auto& n : f.key.coreNotes) s += " " + n;
    s += ". Range " + noteName(f.lowestMidi) + " to " + noteName(f.highestMidi) + " (the rarest 2% at each end left out).";
    return s;
}

/** Where the voice rests long enough for an instrument to answer (gaps between phrases of a beat or more). */
inline std::string restsLine(const SongCardFacts& f) {
    const double beat = f.tempo.known ? 60.0 / f.tempo.bpm : 0.5;   // the recording's own beat when known
    int count = 0; double longest = 0, at = 0;
    const auto& p = f.delivery.phrases;
    for (size_t i = 1; i < p.size(); ++i) {
        const double gap = p[i].start - p[i - 1].end;
        if (gap < beat) continue;
        ++count;
        if (gap > longest) { longest = gap; at = p[i - 1].end; }
    }
    std::string s = "Phrases: " + std::to_string(p.size()) + "; the voice rests " + std::to_string(count) + " time(s) for a beat or more";
    if (count > 0) s += ", longest " + fixed1(longest) + " s at " + delivery::clock(at);
    return s + " (hear_delivery: each phrase, level, breaks, entries).";
}

/** Where the singing pushes or holds back most (the loudest and quietest phrase against the take's typical one). */
inline std::string levelLine(const SongCardFacts& f) {
    const auto& p = f.delivery.phrases;
    if (p.size() < 2) return "";
    const auto loud = std::max_element(p.begin(), p.end(), [](const auto& a, const auto& b) { return a.againstTypicalDb < b.againstTypicalDb; });
    const auto soft = std::min_element(p.begin(), p.end(), [](const auto& a, const auto& b) { return a.againstTypicalDb < b.againstTypicalDb; });
    return "Pushes most at " + delivery::clock(loud->start) + " (" + fixed1(loud->againstTypicalDb) + " dB); holds back most at "
           + delivery::clock(soft->start) + " (" + fixed1(soft->againstTypicalDb) + " dB).";
}

/** Up to five spotted moments, in time order. */
inline std::string momentsLine(const SongCardFacts& f) {
    if (f.moments.empty()) return "Big moments: none spotted (spot_musical_ideas).";
    std::string s = "Big moments:";
    for (size_t i = 0; i < f.moments.size() && i < 5; ++i)
        s += std::string(i ? ";" : "") + " " + delivery::clock(f.moments[i].sec) + " " + f.moments[i].what;
    if (f.moments.size() > 5) s += "; and " + std::to_string(f.moments.size() - 5) + " more";
    return s + " (spot_musical_ideas: all, with the notes).";
}

} // namespace songcard

/** Input: the facts. Output: the card as plain lines. Side effects: none. */
inline std::string songCardText(const SongCardFacts& f) {
    std::ostringstream out;
    out << "Song card: " << f.label << ", " << delivery::clock(f.seconds) << " long. Measured by Tocco (no AI); "
           "nothing here changes the song.\n"
        << "- " << songcard::tempoLine(f) << "\n";
    if (!f.feel.empty()) out << "- " << f.feel << "\n";
    out << "- " << songcard::keyLine(f) << "\n"
        << "- " << songcard::restsLine(f) << "\n";
    if (const auto level = songcard::levelLine(f); !level.empty()) out << "- " << level << "\n";
    out << "- " << songcard::momentsLine(f) << "\n";
    if (!f.words.empty()) out << "- " << f.words << "\n";
    out << "Meaning is not measured: write what you hear on the What I Heard sheet and let the person correct it. "
           "After writing a part, check_part_fit.\n";
    return out.str();
}

} // namespace MusiqueBox
