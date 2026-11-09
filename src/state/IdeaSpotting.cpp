/**
 * IdeaSpotting.cpp -- see IdeaSpotting.h. The thresholds are named here, once, with why each is what it is.
 */
#include <state/IdeaSpotting.h>

#include <state/MusicalIdeas.h>
#include <theory/MusicTheory.h>

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <sstream>

namespace MusiqueBox {
namespace {

constexpr double kBlipSec = 0.08;        // shorter than this is a slide or a glitch between notes, not a sung note
constexpr double kJoinGapSec = 0.08;     // the same pitch again this soon is one held note the reader split
constexpr double kPhraseGapSec = 0.30;   // a quiet gap this long is a breath: a new phrase starts
constexpr double kSlurGapSec = 0.15;     // a sigh's two notes are joined (slurred), not separated
constexpr int kLeapSemitones = 7;        // a fifth or wider is a leap; anything smaller a singer steps or skips
constexpr double kLandingSec = 0.35;     // a leap that lands on a held note: the note that matters
constexpr double kScoopSec = 0.25;       // a shorter note on the way up, between the two, is a scoop into the leap
constexpr int kLamentNotes = 4;          // the lament's four falling notes
constexpr int kLamentSpan = 5;           // ...falling at least a fourth in all
constexpr double kQuietDb = 18;          // a note this far under the take's typical note is breath or bleed
constexpr int kMaxLeapSemitones = 19;    // an octave and a fifth: a wider jump inside one phrase is a misread note
constexpr int kStraySemitones = 7;       // a note a fifth below the bottom tenth of the line is a misread, not sung
constexpr size_t kFigureNotes = 5;       // a repeated figure is five notes (four could recur by chance in a song)...
constexpr int kFigureRepeats = 3;        // ...sung at least three times...
constexpr double kFigureWithinSec = 20;  // ...each within 20 s of the last, as a hook comes back (first real run, 11-08)

using Line = std::vector<PitchNoteEvent>;

double endOf(const PitchNoteEvent& n) { return n.startSec + n.durationSec; }

/** Blips dropped; a note followed at once by the same pitch is one note. Why: the reader splits a held note at
 *  a wobble, and that split must not read as a repeated note or break a shape. */
Line tidied(const Line& notes) {
    Line out;
    for (const auto& n : notes) {
        if (n.durationSec < kBlipSec || n.targetPitch <= 0) continue;
        if (!out.empty() && out.back().targetPitch == n.targetPitch && n.startSec - endOf(out.back()) <= kJoinGapSec) {
            out.back().durationSec = endOf(n) - out.back().startSec;
            continue;
        }
        out.push_back(n);
    }
    return out;
}

/** The line without notes far below where the voice sings. Why (first real run, 2026-11-08): the reader heard a
 *  breath or low rumble as notes two octaves down, which made "leaps" of 27 half steps no singer sang. */
Line withoutStrays(const Line& line) {
    if (line.size() < 10) return line;   // too few notes to say where the voice sits
    std::vector<int> pitches;
    for (const auto& n : line) pitches.push_back(n.targetPitch);
    std::nth_element(pitches.begin(), pitches.begin() + static_cast<long>(pitches.size() / 10), pitches.end());
    const int floor = pitches[pitches.size() / 10] - kStraySemitones;
    Line out;
    for (const auto& n : line) if (n.targetPitch >= floor) out.push_back(n);
    return out;
}

/** The line cut at breaths. */
std::vector<Line> phrasesOf(const Line& line) {
    std::vector<Line> out;
    for (const auto& n : line) {
        if (out.empty() || n.startSec - endOf(out.back().back()) > kPhraseGapSec) out.emplace_back();
        out.back().push_back(n);
    }
    return out;
}

std::string stepName(int semitones) {
    static const std::map<int, std::string> names{{1, "a half step"}, {2, "a whole step"}, {3, "a minor third"},
        {4, "a major third"}, {5, "a fourth"}, {6, "a tritone"}, {7, "a fifth"}, {8, "a minor sixth"},
        {9, "a major sixth"}, {10, "a minor seventh"}, {11, "a major seventh"}, {12, "an octave"}};
    const auto it = names.find(semitones);
    return it != names.end() ? it->second : "more than an octave (" + std::to_string(semitones) + " half steps)";
}

std::string seconds(double s) {
    std::ostringstream out; out << std::lround(s * 10) / 10.0 << " s"; return out.str();
}

/** Falling steps of one or two half steps in a row, at least four notes falling a fourth: the lament line. */
void lamentLines(const Line& p, std::vector<SpottedIdea>& out, std::set<size_t>& inLament) {
    for (size_t i = 0; i + 1 < p.size();) {
        size_t j = i;
        while (j + 1 < p.size()) { const int d = p[j].targetPitch - p[j + 1].targetPitch; if (d < 1 || d > 2) break; ++j; }
        const int span = p[i].targetPitch - p[j].targetPitch;
        if (static_cast<int>(j - i + 1) >= kLamentNotes && span >= kLamentSpan) {
            out.push_back({"lament_bass", p[i].startSec, "steps down " + std::to_string(j - i + 1) + " notes, "
                + midiNoteToName(p[i].targetPitch) + " to " + midiNoteToName(p[j].targetPitch) + " (" + stepName(span)
                + " in all), in the voice rather than the bass"});
            for (size_t k = i; k <= j; ++k) inLament.insert(k);
        }
        i = std::max(i + 1, j);
    }
}

/** The phrase's last note falls a half or whole step from the one it is slurred to: the sigh. */
void sighs(const Line& p, std::vector<SpottedIdea>& out, const std::set<size_t>& inLament) {
    if (p.size() < 2) return;
    const auto& a = p[p.size() - 2]; const auto& b = p.back();
    const int fall = a.targetPitch - b.targetPitch;
    if (fall < 1 || fall > 2 || b.startSec - endOf(a) > kSlurGapSec) return;
    if (inLament.count(p.size() - 1) && inLament.count(p.size() - 2)) return;   // the lament line already names it
    out.push_back({"sigh", a.startSec, "falls " + stepName(fall) + ", " + midiNoteToName(a.targetPitch) + " to "
        + midiNoteToName(b.targetPitch) + ", to end the phrase"});
}

/** Where the leap from note `i` lands: the next note, or the one after a scoop (a short note on the way up, between
 *  the two). Why: a voice slides into a high note, and the reader can hear the slide as a short note of its own. */
size_t landingAfter(const Line& p, size_t i) {
    if (i + 2 < p.size() && p[i + 1].durationSec < kScoopSec && p[i + 1].targetPitch > p[i].targetPitch
        && p[i + 1].targetPitch < p[i + 2].targetPitch) return i + 2;
    return i + 1;
}

/** A jump up of a fifth or more that lands on a held note: the leap on the key word. */
void leaps(const Line& p, std::vector<SpottedIdea>& out) {
    for (size_t i = 0; i + 1 < p.size(); ++i) {
        const size_t to = landingAfter(p, i);
        const int up = p[to].targetPitch - p[i].targetPitch;
        if (up < kLeapSemitones || up > kMaxLeapSemitones || p[to].durationSec < kLandingSec) continue;
        out.push_back({"leap_on_key_word", p[to].startSec, "leaps up " + stepName(up) + ", "
            + midiNoteToName(p[i].targetPitch) + " to " + midiNoteToName(p[to].targetPitch) + ", and holds it "
            + seconds(p[to].durationSec)});
        if (to == i + 2) ++i;   // the scoop note is part of this leap, not the start of another
    }
}

/** Every four-note stretch inside a phrase, by its steps (the figure, at any pitch), with where each starts. */
std::map<std::vector<int>, std::vector<std::pair<double, double>>> figuresOf(const std::vector<Line>& phrases) {
    std::map<std::vector<int>, std::vector<std::pair<double, double>>> at;
    for (const auto& p : phrases)
        for (size_t i = 0; i + kFigureNotes <= p.size(); ++i) {
            std::vector<int> steps;
            for (size_t k = i; k + 1 < i + kFigureNotes; ++k) steps.push_back(p[k + 1].targetPitch - p[k].targetPitch);
            if (std::all_of(steps.begin(), steps.end(), [](int s) { return s == 0; })) continue;   // one note again
            auto& list = at[steps];
            if (list.empty() || p[i].startSec >= list.back().second)                              // not overlapping
                list.push_back({p[i].startSec, endOf(p[i + kFigureNotes - 1])});
        }
    return at;
}

/** The first stretch of times where each comes within kFigureWithinSec of the one before and there are at least
 *  kFigureRepeats of them; empty if none. A figure heard at 0:30, 2:13 and 3:23 is chance, not a hook. */
std::vector<std::pair<double, double>> closeRun(const std::vector<std::pair<double, double>>& times) {
    std::vector<std::pair<double, double>> run;
    for (const auto& t : times) {
        if (!run.empty() && t.first - run.back().first > kFigureWithinSec) {
            if (static_cast<int>(run.size()) >= kFigureRepeats) return run;
            run.clear();
        }
        run.push_back(t);
    }
    return run;
}

/** A five-note figure sung three or more times close together, each named once at its first time. A longer repeated figure shows
 *  up as several overlapping five-note ones; only the first of those is named. */
void repeatedFigures(const std::vector<Line>& phrases, std::vector<SpottedIdea>& out) {
    std::vector<std::vector<std::pair<double, double>>> repeated;   // each figure's times, earliest figure first
    for (const auto& [steps, times] : figuresOf(phrases))
        if (const auto run = closeRun(times); static_cast<int>(run.size()) >= kFigureRepeats) repeated.push_back(run);
    std::sort(repeated.begin(), repeated.end(), [](const auto& a, const auto& b) { return a.front().first < b.front().first; });
    std::vector<std::pair<double, double>> named;
    for (const auto& times : repeated) {
        const bool overlaps = std::any_of(named.begin(), named.end(), [&](const auto& n) {
            return times.front().first < n.second && n.first < times.front().second; });
        if (overlaps) continue;
        named.push_back(times.front());
        std::ostringstream what;
        what << "a " << kFigureNotes << "-note figure sung " << times.size() << " times, at";
        for (size_t k = 0; k < times.size(); ++k) what << (k ? ", " : " ") << delivery::clock(times[k].first);
        out.push_back({"the_riff", times.front().first, what.str()});
    }
}

} // namespace

const std::vector<SpottingRule>& spottingRules() {
    static const std::vector<SpottingRule> rules{
        {"sigh", "the last note of a phrase falling a half or whole step from the note slurred into it"},
        {"leap_on_key_word", "a jump up of a fifth to an octave and a fifth inside a phrase, landing on a note held at least 0.35 s"},
        {"lament_bass", "four or more notes in a row each stepping down a half or whole step, a fourth or more in all "
                        "(the lament's falling line, sung)"},
        {"the_riff", "a five-note figure (the same steps, at any pitch) sung three or more times, each within 20 s of the last"}};
    return rules;
}

std::string spottingRuleFor(const std::string& ideaId) {
    for (const auto& r : spottingRules()) if (r.ideaId == ideaId) return r.shape;
    return {};
}

std::vector<PitchNoteEvent> audibleNotes(const std::vector<PitchNoteEvent>& notes, const std::vector<PitchFrame>& frames,
                                         const std::vector<float>& levelsDb, size_t& setAside) {
    setAside = 0;
    if (levelsDb.size() != frames.size() || frames.empty() || notes.empty()) return notes;
    std::vector<double> level;   // each note's average level over its frames
    size_t f = 0;
    for (const auto& n : notes) {
        while (f < frames.size() && frames[f].timeSec < n.startSec) ++f;
        double sum = 0; int count = 0;
        for (size_t k = f; k < frames.size() && frames[k].timeSec < endOf(n); ++k) { sum += levelsDb[k]; ++count; }
        level.push_back(count > 0 ? sum / count : -120.0);
    }
    auto sorted = level;
    std::nth_element(sorted.begin(), sorted.begin() + static_cast<long>(sorted.size() / 2), sorted.end());
    const double typical = sorted[sorted.size() / 2];
    std::vector<PitchNoteEvent> out;
    for (size_t i = 0; i < notes.size(); ++i)
        if (level[i] >= typical - kQuietDb) out.push_back(notes[i]); else ++setAside;
    return out;
}

std::vector<SpottedIdea> spotIdeas(const std::vector<PitchNoteEvent>& notes) {
    const auto phrases = phrasesOf(withoutStrays(tidied(notes)));
    std::vector<SpottedIdea> out;
    for (const auto& p : phrases) {
        std::set<size_t> inLament;
        lamentLines(p, out, inLament);
        sighs(p, out, inLament);
        leaps(p, out);
    }
    repeatedFigures(phrases, out);
    std::stable_sort(out.begin(), out.end(), [](const auto& a, const auto& b) { return a.sec < b.sec; });
    return out;
}

namespace {
const MusicalIdea* ideaCalled(const std::vector<MusicalIdea>& catalogue, const std::string& id) {
    for (const auto& i : catalogue) if (i.id == id) return &i;
    return nullptr;
}

/** " (bar 3 beat 2)" when the take's place in the song is known, else "". */
std::string barAndBeat(const DeliveryClock& clock, double sec) {
    if (!clock.beatAt) return {};
    const double beat = clock.beatAt(sec);
    if (beat < 0) return {};
    const int perBar = std::max(1, clock.beatsPerBar);
    const long whole = static_cast<long>(std::floor(beat + 1e-6));
    return " (bar " + std::to_string(whole / perBar + 1) + " beat " + std::to_string(whole % perBar + 1) + ")";
}
} // namespace

std::string spottedIdeasText(const std::vector<SpottedIdea>& spotted, const std::vector<MusicalIdea>& catalogue,
                             const DeliveryClock& clock, size_t noteCount, size_t setAside) {
    std::ostringstream out;
    out << "Musical ideas in this vocal's notes (" << noteCount << " notes read"
        << (setAside ? "; " + std::to_string(setAside) + " set aside as too quiet to be singing: breath, or sound bleeding "
                       "into the recording" : std::string()) << "). These are note shapes Tocco measured, "
        << "not meanings: what one means depends on the word sung there and on the song, so check the word at each "
        << "moment before leaning on it.\n";
    std::set<std::string> leftOut;
    size_t said = 0;
    for (const auto& s : spotted) {
        const auto* idea = ideaCalled(catalogue, s.ideaId);
        if (idea && idea->status == "wrong") { leftOut.insert(idea->name); continue; }
        out << delivery::clock(s.sec) << barAndBeat(clock, s.sec) << ": " << (idea ? idea->name : s.ideaId)
            << " [" << s.ideaId << "]: " << s.what << ".\n";
        ++said;
    }
    if (said == 0) out << "None of the shapes Tocco listens for was found.\n";
    for (const auto& name : leftOut) out << "Left out: " << name << ", because the person marked that idea wrong.\n";
    if (!clock.beatAt && !clock.whyUnknown.empty()) out << "Bars and beats: not given. " << clock.whyUnknown << "\n";
    out << "Tocco listens for " << spottingRules().size() << " shapes only:";
    for (const auto& r : spottingRules()) out << " " << r.ideaId << " (" << r.shape << ");";
    out << " anything else in the catalogue is for you to hear or ask about. read_musical_idea gives each idea in full.\n";
    return out.str();
}

} // namespace MusiqueBox
