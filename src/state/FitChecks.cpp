/**
 * FitChecks.cpp -- see FitChecks.h. Every threshold is named here, once, with why it is what it is.
 */
#include <state/FitChecks.h>

#include <theory/MusicTheory.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <sstream>

namespace MusiqueBox {
namespace {

constexpr double kPushDb = 3.0;          // H4's own line: a phrase this much above the typical one "pushes"
constexpr double kBusierShare = 1.10;    // 10% more notes a beat is busier; less is the same, give or take a note
constexpr double kLouderVelocity = 0.05; // ...or played this much harder (velocity runs 0 to 1)
constexpr double kChangeShare = 0.25;    // a turn changes the part if its notes a beat move by a quarter or more,
constexpr double kChangeSemitones = 3.0; // ...or its register by a minor third or more,
constexpr double kChangeVelocity = 0.10; // ...or how hard it plays by a tenth or more
constexpr double kClashOverlap = 0.25;   // a half step heard together for a quarter beat or more is a clash
constexpr double kMinRest = 0.5;         // a gap shorter than half a beat is a breath inside the line, not a rest
constexpr size_t kClashesListed = 8;

struct Span { double from = 0, to = 0; };
using Spans = std::vector<Span>;

/** What the part does inside some spans: notes started a beat, how hard, how high. */
struct Busy { double beats = 0; int notes = 0; double velocity = 0, pitch = 0; double perBeat() const { return beats > 0 ? notes / beats : 0; } };

Busy busyIn(const std::vector<FitNote>& part, const Spans& spans) {
    Busy b;
    for (const auto& s : spans) b.beats += s.to - s.from;
    for (const auto& n : part)
        for (const auto& s : spans)
            if (n.start >= s.from && n.start < s.to) { ++b.notes; b.velocity += n.velocity; b.pitch += n.pitch; break; }
    if (b.notes > 0) { b.velocity /= b.notes; b.pitch /= b.notes; }
    return b;
}

/** The stretch where both the part and the voice play, or an empty span. */
Span bothPlay(const FitInput& in) {
    if (in.sung.empty() || in.part.empty()) return {};
    auto first = [](const std::vector<FitNote>& v) { double x = v.front().start; for (const auto& n : v) x = std::min(x, n.start); return x; };
    auto last = [](const std::vector<FitNote>& v) { double x = v.front().end; for (const auto& n : v) x = std::max(x, n.end); return x; };
    const Span s{std::max(first(in.sung), first(in.part)), std::min(last(in.sung), last(in.part))};
    return s.to > s.from ? s : Span{};
}

Spans clipped(const std::vector<FitPhrase>& phrases, const Span& range, bool pushedOnly) {
    Spans out;
    for (const auto& p : phrases) {
        if (pushedOnly && p.againstTypicalDb < kPushDb) continue;
        const Span s{std::max(p.start, range.from), std::min(p.end, range.to)};
        if (s.to > s.from) out.push_back(s);
    }
    return out;
}

/** `range` with `taken` cut out, keeping only pieces of at least `minimum` beats. */
Spans complement(const Span& range, Spans taken, double minimum) {
    std::sort(taken.begin(), taken.end(), [](const Span& a, const Span& b) { return a.from < b.from; });
    Spans out; double at = range.from;
    for (const auto& t : taken) { if (t.from - at >= minimum) out.push_back({at, t.from}); at = std::max(at, t.to); }
    if (range.to - at >= minimum) out.push_back({at, range.to});
    return out;
}

std::string num(double x) { std::ostringstream o; o << std::lround(x * 10) / 10.0; return o.str(); }
std::string twoPlaces(double x) { std::ostringstream o; o << std::lround(x * 100) / 100.0; return o.str(); }

std::string barBeat(double beat, int perBar) {
    const long whole = static_cast<long>(std::floor(std::max(0.0, beat) + 1e-6));
    perBar = std::max(1, perBar);
    return "bar " + std::to_string(whole / perBar + 1) + " beat " + std::to_string(whole % perBar + 1);
}

std::string described(const Busy& b) {
    if (b.notes == 0) return "no notes";
    return num(b.perBeat()) + " notes a beat around " + midiNoteToName(static_cast<int>(std::lround(b.pitch)))
         + " at velocity " + twoPlaces(b.velocity);
}

FitCheck roomCheck(const FitInput& in, const Span& range) {
    FitCheck c{"Room where the voice is busy (does the part play less while the voice sings than in its rests?)"};
    const auto singing = clipped(in.phrases, range, false);
    const auto rests = complement(range, singing, kMinRest);
    const auto sing = busyIn(in.part, singing), rest = busyIn(in.part, rests);
    if (sing.beats < 1 || rest.beats < 1) { c.measured = "The voice never rests for a beat where both play, so there is no rest to compare."; return c; }
    c.verdict = sing.perBeat() < rest.perBeat() ? FitVerdict::Holds : FitVerdict::DoesNotHold;   // the same everywhere makes no room
    c.measured = "The part starts " + num(sing.perBeat()) + " notes a beat while the voice sings (" + num(sing.beats)
               + " beats) and " + num(rest.perBeat()) + " a beat in its rests (" + num(rest.beats) + " beats).";
    return c;
}

/** Is the part busier (more notes a beat, or harder) in `at` than in `base`? */
bool busier(const Busy& at, const Busy& base) {
    const bool moreNotes = at.perBeat() > base.perBeat() && at.perBeat() >= base.perBeat() * kBusierShare;
    const bool harder = at.notes > 0 && (base.notes == 0 || at.velocity >= base.velocity + kLouderVelocity);
    return moreNotes || harder;
}

FitCheck pushCheck(const FitInput& in, const Span& range) {
    FitCheck c{"Busier where the voice pushes (does the part play more, or harder, in each phrase sung +3 dB or more?)"};
    const auto pushed = clipped(in.phrases, range, true);
    if (pushed.empty()) { c.measured = "No phrase pushes (+3 dB or more) where both play."; return c; }
    const auto base = busyIn(in.part, complement(range, pushed, 0));
    std::ostringstream out; bool all = true;
    for (const auto& p : in.phrases) {
        const Span s{std::max(p.start, range.from), std::min(p.end, range.to)};
        if (p.againstTypicalDb < kPushDb || s.to <= s.from) continue;
        const auto at = busyIn(in.part, {s});
        const bool yes = busier(at, base);
        all = all && yes;
        out << "The phrase at " << barBeat(s.from, in.beatsPerBar) << " (+" << num(p.againstTypicalDb) << " dB): "
            << described(at) << ", against " << described(base) << " elsewhere: " << (yes ? "busier" : "not busier") << ". ";
    }
    c.verdict = all ? FitVerdict::Holds : FitVerdict::DoesNotHold;
    c.measured = out.str();
    c.measured.pop_back();
    return c;
}

bool changes(const Busy& a, const Busy& b) {
    if ((a.notes == 0) != (b.notes == 0)) return true;
    if (a.notes == 0) return false;
    const double top = std::max(a.perBeat(), b.perBeat());
    return std::abs(a.perBeat() - b.perBeat()) >= kChangeShare * top || std::abs(a.pitch - b.pitch) >= kChangeSemitones
        || std::abs(a.velocity - b.velocity) >= kChangeVelocity;
}

FitCheck turnCheck(const FitInput& in, const Span& range) {
    FitCheck c{"A change at each turn the sheet names (does the part change from the bar before to the bar after?)"};
    const double bar = std::max(1, in.beatsPerBar);
    std::ostringstream out; bool any = false, all = true;
    for (const auto& t : in.turns) {
        if (t.beat - bar < range.from - 1e-9 || t.beat + bar > range.to + 1e-9) continue;   // needs a bar each side
        const auto before = busyIn(in.part, {{t.beat - bar, t.beat}}), after = busyIn(in.part, {{t.beat, t.beat + bar}});
        const bool yes = changes(before, after);
        any = true; all = all && yes;
        out << t.id << " (" << barBeat(t.beat, in.beatsPerBar) << ", \"" << t.text << "\"): the bar before, "
            << described(before) << "; the bar after, " << described(after) << ": " << (yes ? "it changes" : "nothing changes") << ". ";
    }
    if (!any) { c.measured = "The sheet names no turn on this recording with a bar of the part on each side."; return c; }
    c.verdict = all ? FitVerdict::Holds : FitVerdict::DoesNotHold;
    c.measured = out.str();
    c.measured.pop_back();
    return c;
}

FitCheck clashCheck(const FitInput& in, const Span& range) {
    FitCheck c{"No clash with the sung note (is the part ever a half step from the voice, heard together?)"};
    std::vector<std::string> found;
    for (const auto& p : in.part)
        for (const auto& s : in.sung) {
            const double from = std::max({p.start, s.start, range.from}), to = std::min({p.end, s.end, range.to});
            const int apart = std::abs(p.pitch - s.pitch) % 12;
            if (to - from < kClashOverlap || (apart != 1 && apart != 11)) continue;
            found.push_back(barBeat(from, in.beatsPerBar) + ", " + midiNoteToName(p.pitch) + " against the sung " + midiNoteToName(s.pitch));
        }
    c.verdict = found.empty() ? FitVerdict::Holds : FitVerdict::DoesNotHold;
    if (found.empty()) { c.measured = "No part note sounds a half step from the sung note."; return c; }
    c.measured = std::to_string(found.size()) + " found: ";
    for (size_t i = 0; i < std::min(found.size(), kClashesListed); ++i) c.measured += (i ? "; " : "") + found[i];
    c.measured += found.size() > kClashesListed ? "; and more." : ".";
    return c;
}

/** Which notes the part leans on, against the notes the voice sings (time-weighted, inside the stretch). */
std::string leansOn(const FitInput& in, const Span& range) {
    std::array<double, 12> sung{}, played{};
    auto add = [&range](std::array<double, 12>& to, const FitNote& n) {
        const double t = std::min(n.end, range.to) - std::max(n.start, range.from);
        if (t > 0) to[static_cast<size_t>((n.pitch % 12 + 12) % 12)] += t;
    };
    for (const auto& n : in.sung) add(sung, n);
    for (const auto& n : in.part) add(played, n);
    double total = 0, onVoice = 0; std::string voiceNotes, off;
    for (int pc = 0; pc < 12; ++pc) {
        const auto name = midiNoteToName(60 + pc).substr(0, midiNoteToName(60 + pc).size() - 1);
        total += played[static_cast<size_t>(pc)];
        if (sung[static_cast<size_t>(pc)] >= kClashOverlap) { onVoice += played[static_cast<size_t>(pc)]; voiceNotes += (voiceNotes.empty() ? "" : ", ") + name; }
        else if (played[static_cast<size_t>(pc)] > 0) off += (off.empty() ? "" : ", ") + name + " (" + num(played[static_cast<size_t>(pc)]) + " beats)";
    }
    if (total <= 0) return "";
    return "The part's notes: " + std::to_string(std::lround(100 * onVoice / total)) + "% of its time is on notes the voice sings ("
         + voiceNotes + ")" + (off.empty() ? "." : "; off them: " + off + ".") + " Not a check: a part can colour a line on purpose.\n";
}

std::string verdictWord(FitVerdict v) {
    return v == FitVerdict::Holds ? "holds" : v == FitVerdict::DoesNotHold ? "DOES NOT HOLD" : "not measured";
}

/**
 * R39: does a drum part walk the way the song does? Sowily: "maybe there can be some sort of after check, in case it
 * gets it wrong?" This is that check. It can fail: a 2-and-4 backbeat in a half-time song does not hold.
 */
FitCheck feelCheck(const FitInput& in) {
    FitCheck c{"The drums walk the way the song does", FitVerdict::NotMeasured, ""};
    if (!in.partIsDrums) { c.measured = "Not a drum part, so its walk is not read."; return c; }
    if (in.songFeel.empty()) { c.measured = "The song's feel is not known (" + in.songFeelWhy + "). Ask the person, then set_song_feel."; return c; }
    if (in.partFeel.empty()) { c.measured = "This part's own walk could not be read: " + in.partFeelWhy + "."; return c; }
    const std::string from = in.songFeelFrom == "person" ? "the person's word" : "the other drums";
    c.verdict = in.partFeel == in.songFeel ? FitVerdict::Holds : FitVerdict::DoesNotHold;
    c.measured = "The part walks " + in.partFeel + " (" + in.partFeelWhy + "); the song walks " + in.songFeel + " (" + from + ").";
    if (c.verdict == FitVerdict::DoesNotHold) c.measured += " Choose another drummer style, or, if the song's feel is wrong, set_song_feel.";
    return c;
}

} // namespace

std::vector<FitCheck> fitChecks(const FitInput& in) {
    const auto range = bothPlay(in);
    if (range.to <= range.from) {
        std::vector<FitCheck> none;
        for (const auto* q : {"Room where the voice is busy", "Busier where the voice pushes", "A change at each turn the sheet names",
                              "No clash with the sung note"})
            none.push_back({q, FitVerdict::NotMeasured, "The part and the voice never play at the same time."});
        none.push_back(feelCheck(in));   // the walk does not need the voice: it is measured all the same
        return none;
    }
    return {roomCheck(in, range), pushCheck(in, range), turnCheck(in, range), clashCheck(in, range), feelCheck(in)};
}

std::string fitCheckText(const FitInput& in) {
    std::ostringstream out;
    const auto range = bothPlay(in);
    out << "How the part " << in.partName << " fits the vocal " << in.vocalName;
    if (range.to > range.from)
        out << ", from " << barBeat(range.from, in.beatsPerBar) << " to " << barBeat(range.to, in.beatsPerBar) << " where both play";
    out << ". Measured, never graded: each check is a question, what was measured, and whether it holds. A part can "
        << "break one on purpose; whether that is right is for you and the person to say.\n";
    int n = 0;
    for (const auto& c : fitChecks(in)) out << ++n << ". " << c.question << ": " << verdictWord(c.verdict) << ". " << c.measured << "\n";
    if (range.to > range.from) out << leansOn(in, range);
    out << "Change the part and check again to see whether a check now holds.\n";
    return out.str();
}

} // namespace MusiqueBox
