/**
 * MelodyTurnOperation.cpp — F76's worked example of a native musical operation:
 * "Turn the tune". It is also the template developer/EXTENDING.md walks through.
 *
 * WHAT IT DOES, in plain words: takes one line of melody and offers it turned
 *   - upside down: every step up becomes the same step down (and down becomes
 *     up), mirrored around a note you choose (by default its first note);
 *   - backwards: the same pitches in reverse order, on the SAME rhythm;
 *   - backwards and upside down: both at once.
 * These are the old composer's mirror moves (inversion, retrograde, retrograde
 * inversion). They are exact arithmetic, so every option can say precisely what
 * changed and prove it: steps mirrored, order reversed, rhythm untouched.
 *
 * WHAT IT IS NOT: a judge of which turn sounds better. A turned line can leave
 * the key or sit awkwardly; that is for ears, and the option says so.
 *
 * Note on "backwards": a strict retrograde also reverses the rhythm. This keeps
 * the rhythm and reverses only the pitches, so the line still fits the song's
 * groove. The option's descriptor states that, rather than borrowing the name.
 *
 * Pure function of OperationInput: no song, no files, no threads.
 */
#include <theory/MusicalOperations.h>
#include <theory/MusicalOperationsDetail.h>
#include <theory/OperationFamily.h>
#include <algorithm>
#include <cmath>

namespace MusiqueBox {
using namespace OpDetail;

namespace {
struct TurnRequest {
    std::string axis = "first_note";          // first_note | middle | lowest | highest
    std::vector<std::string> turns{"upside_down", "backwards", "backwards_upside_down"};
    int registerLow = 0, registerHigh = 127;
    bool registerDeclared = false;
};

bool readAxis(const juce::var& c, TurnRequest& r, std::string& error) {
    if (!has(c, "axis")) return true;
    r.axis = c.getProperty("axis", "").toString().toStdString();
    if (r.axis == "first_note" || r.axis == "middle" || r.axis == "lowest" || r.axis == "highest") return true;
    error = "'axis' must be first_note, middle, lowest or highest; '" + r.axis + "' is none of them.";
    return false;
}

bool readTurns(const juce::var& c, TurnRequest& r, std::string& error) {
    if (!has(c, "turns")) return true;
    const auto* list = c.getProperty("turns", {}).getArray();
    if (list == nullptr || list->isEmpty()) { error = "'turns' must be a list such as [\"upside_down\", \"backwards\"]."; return false; }
    r.turns.clear();
    for (const auto& t : *list) {
        const auto name = t.toString().toStdString();
        if (name != "upside_down" && name != "backwards" && name != "backwards_upside_down") {
            error = "Unknown turn '" + name + "'. Known: upside_down, backwards, backwards_upside_down."; return false;
        }
        if (std::find(r.turns.begin(), r.turns.end(), name) == r.turns.end()) r.turns.push_back(name);
    }
    return true;
}

bool readRequest(const juce::var& c, TurnRequest& r, std::string& error) {
    if (!readAxis(c, r, error) || !readTurns(c, r, error)) return false;
    r.registerDeclared = has(c, "register_low") || has(c, "register_high");
    if (!readOptionalWhole(c, "register_low", r.registerLow, 0, 127, error)
        || !readOptionalWhole(c, "register_high", r.registerHigh, 0, 127, error)) return false;
    if (r.registerLow > r.registerHigh) { error = "'register_low' must not be above 'register_high'."; return false; }
    return true;
}

/** The line to turn: editable, unpreserved notes in time order, one at a time, on piano keys, one track. */
bool gatherLine(const OperationInput& in, std::vector<const PassageNote*>& line, std::string& error) {
    for (const auto& n : in.notes) if (n.editable && !n.preserved) line.push_back(&n);
    if (line.size() < 2) { error = "Turn the tune needs at least two editable notes of melody in the selection."; return false; }
    if (line.size() > static_cast<size_t>(kMaxOperationEdits)) {
        error = "At most " + std::to_string(kMaxOperationEdits) + " notes can be turned in one option; select fewer."; return false;
    }
    for (size_t i = 0; i < line.size(); ++i) {
        if (line[i]->trackId != line[0]->trackId) { error = "Turn the tune turns one track's melody; the selection has notes on two tracks."; return false; }
        if (std::abs(line[i]->cents) >= 0.05) { error = "Note " + line[i]->noteId + " sits between piano keys (a tuning); turn the tune works on piano-key notes."; return false; }
        if (i > 0 && std::abs(line[i]->start - line[i - 1]->start) < 1e-9) {
            error = "Turn the tune turns one line, one note at a time, but " + beatText(line[i]->start)
                  + " starts two notes together. Select a melody, or give a chords track the role 'fixed'.";
            return false;
        }
    }
    return true;
}

/** The mirror is p' = 2a - p; `twiceAxis` = 2a, kept whole so "middle" of an odd range stays exact. */
int twiceAxis(const std::vector<const PassageNote*>& line, const std::string& axis) {
    int low = 127, high = 0;
    for (const auto* n : line) { low = std::min(low, n->pitch); high = std::max(high, n->pitch); }
    if (axis == "lowest") return 2 * low;
    if (axis == "highest") return 2 * high;
    if (axis == "middle") return low + high;
    return 2 * line.front()->pitch;
}

std::vector<int> turnedPitches(const std::vector<const PassageNote*>& line, const std::string& turn, int axis2) {
    std::vector<int> out;
    for (size_t i = 0; i < line.size(); ++i) {
        const auto* source = turn == "upside_down" ? line[i] : line[line.size() - 1 - i];
        out.push_back(turn == "backwards" ? source->pitch : axis2 - source->pitch);
    }
    return out;
}

/** Recomputed from the result, not assumed: each step between neighbours is the negative of the source's. */
bool intervalsMirrored(const std::vector<const PassageNote*>& line, const std::vector<int>& out, bool reversed) {
    for (size_t i = 1; i < line.size(); ++i) {
        const int before = reversed ? line[line.size() - i - 1]->pitch - line[line.size() - i]->pitch
                                    : line[i]->pitch - line[i - 1]->pitch;
        if (out[i] - out[i - 1] != -before) return false;
    }
    return true;
}

bool orderReversed(const std::vector<const PassageNote*>& line, const std::vector<int>& out, int axis2, bool mirrored) {
    for (size_t i = 0; i < line.size(); ++i) {
        const int source = line[line.size() - 1 - i]->pitch;
        if (out[i] != (mirrored ? axis2 - source : source)) return false;
    }
    return true;
}

const char* turnLabel(const std::string& turn) {
    if (turn == "upside_down") return "Upside down: every step up becomes the same step down";
    if (turn == "backwards") return "Backwards: the same notes in reverse order, on the same rhythm";
    return "Backwards and upside down: reversed, then mirrored";
}

/** Read back from the edits themselves: every edited note keeps its own start, length and velocity. */
bool rhythmKept(const OperationCandidate& c, const std::vector<const PassageNote*>& line) {
    for (const auto& edit : c.edits) {
        const auto args = edit.getProperty("arguments", {});
        const auto id = args.getProperty("note_id", "").toString().toStdString();
        const auto found = std::find_if(line.begin(), line.end(), [&id](const PassageNote* n) { return n->noteId == id; });
        if (found == line.end()) return false;
        const auto* n = *found;
        if (std::abs(static_cast<double>(args.getProperty("start_beat", -1.0)) + n->regionStart - n->start) > 1e-9
            || std::abs(static_cast<double>(args.getProperty("length_beats", -1.0)) - n->length) > 1e-9
            || std::abs(static_cast<double>(args.getProperty("velocity", -1.0)) - n->velocity) > 1e-6) return false;
    }
    return true;
}

void addChecks(OperationCandidate& c, const std::vector<const PassageNote*>& line, const std::vector<int>& out,
               const std::string& turn, int axis2, const TurnRequest& r) {
    const auto [low, high] = std::minmax_element(out.begin(), out.end());
    c.checks = object();
    put(c.checks, "notes_turned", static_cast<int>(c.edits.size()));
    put(c.checks, "rhythm_kept", rhythmKept(c, line));
    if (turn != "backwards") put(c.checks, "intervals_mirrored", intervalsMirrored(line, out, turn != "upside_down"));
    if (turn != "upside_down") put(c.checks, "pitch_order_reversed", orderReversed(line, out, axis2, turn != "backwards"));
    put(c.checks, "axis_pitch", axis2 / 2.0);
    put(c.checks, "register_low_observed", *low); put(c.checks, "register_high_observed", *high);
    if (r.registerDeclared) put(c.checks, "within_register", *low >= r.registerLow && *high <= r.registerHigh);
}

/** One option, or a sentence in `unsupported` saying why that turn is not offered. */
bool buildTurn(const std::vector<const PassageNote*>& line, const std::string& turn, int axis2, const TurnRequest& r,
               OperationCandidate& c, std::string& notOffered) {
    const auto out = turnedPitches(line, turn, axis2);
    const auto [low, high] = std::minmax_element(out.begin(), out.end());
    if (*low < r.registerLow || *high > r.registerHigh) {
        notOffered = std::string(turnLabel(turn)) + ": not offered, it would reach " + pitchName(*low) + " to " + pitchName(*high)
                   + ", outside " + pitchName(r.registerLow) + " to " + pitchName(r.registerHigh) + ".";
        return false;
    }
    for (size_t i = 0; i < line.size(); ++i) {
        if (out[i] == line[i]->pitch) continue;
        // Pass the note's own cents, never 0.0: an operation copied from this one that does not
        // refuse tuned notes would otherwise silently retune them (F76 fresh-developer finding 7).
        c.edits.add(updateEdit(*line[i], out[i], line[i]->start, line[i]->length, line[i]->cents));
        c.changed.push_back(line[i]->noteId + ": " + pitchName(line[i]->pitch) + " -> " + pitchName(out[i]) + " at " + beatText(line[i]->start));
    }
    if (c.edits.isEmpty()) { notOffered = std::string(turnLabel(turn)) + ": not offered, it comes out the same as the original."; return false; }
    c.strategy = turn; c.label = turnLabel(turn);
    c.fixed.push_back("Every note keeps its start, its length and its loudness: the rhythm does not change.");
    addChecks(c, line, out, turn, axis2, r);
    c.descriptors = object();
    const auto axisText = axis2 % 2 == 0 ? pitchName(axis2 / 2) : "halfway between " + pitchName(axis2 / 2) + " and " + pitchName(axis2 / 2 + 1);
    put(c.descriptors, "mirror", turn == "backwards" ? juce::String("none") : juce::String("around " + axisText));
    put(c.descriptors, "note", "Mirrored by semitones, so a turned line may leave the key. Only the pitches move; "
        "a strict retrograde would reverse the rhythm too.");
    return true;
}

juce::var melodyTurnEntry() {
    auto row = object();
    auto field = [](const char* name, const char* meaning) { auto f = object(); put(f, "name", name); put(f, "meaning", meaning); return f; };
    put(row, "name", "propose_melody_turns"); put(row, "version", 1);
    put(row, "purpose", "F76: one melody line turned upside down (inversion), backwards (pitch retrograde, same rhythm) or both.");
    juce::Array<juce::var> constraints;
    constraints.add(field("axis", "first_note (default), middle, lowest or highest: the note the upside-down turns mirror around"));
    constraints.add(field("turns", "optional subset of [upside_down, backwards, backwards_upside_down]; default all three"));
    constraints.add(field("register_low/register_high", "optional MIDI limits 0..127; a turn that would leave them is not offered"));
    put(row, "hard_constraints", constraints);
    put(row, "results", "one option per turn; checks: notes_turned, rhythm_kept, intervals_mirrored, pitch_order_reversed, "
        "axis_pitch, register observed/within; refuses chords, tuned notes, two tracks, fewer than 2 or more than 32 notes");
    return row;
}
} // namespace

OperationOutcome runMelodyTurnOperation(const OperationInput& in) {
    OperationOutcome out;
    out.requirements = {"axis", "turns", "register_low", "register_high", "preserved_note_ids"};
    TurnRequest request; std::vector<const PassageNote*> line;
    if (!readRequest(in.hardConstraints, request, out.refusal) || !gatherLine(in, line, out.refusal)) return out;
    const int axis2 = twiceAxis(line, request.axis);
    const char ids[] = {'A', 'B', 'C'};
    for (const auto& turn : request.turns) {
        if (static_cast<int>(out.candidates.size()) >= in.maxResults) break;
        OperationCandidate c; std::string notOffered;
        if (!buildTurn(line, turn, axis2, request, c, notOffered)) { out.unsupported.push_back(notOffered); continue; }
        c.id = std::string(1, ids[out.candidates.size()]);
        out.candidates.push_back(std::move(c));
    }
    for (const auto& n : in.notes) if (n.preserved) out.assumptions.push_back("Preserved " + n.noteId + " stays exactly as it is.");
    if (out.candidates.empty()) out.refusal = "No turn could be offered: " + (out.unsupported.empty() ? std::string("none was asked for.") : out.unsupported.front());
    return out;
}

const MusicalOperationFamily& melodyTurnFamily() {
    static const MusicalOperationFamily family = [] {
        MusicalOperationFamily f;
        f.name = "propose_melody_turns";
        f.menuLabel = "Turn the tune (upside down, backwards)";
        f.purpose = "Your melody turned upside down or played backwards, on the same rhythm. "
                    "Try it when a tune needs an answer, a variation or a bridge that still sounds like itself.";
        f.helpParagraph = "Turn the tune - one melody line turned upside down (every step up becomes the same step down), "
                          "backwards (the same notes in reverse order, on the same rhythm) or both. You choose the note it "
                          "mirrors around. Chords and notes between piano keys are refused, never guessed.";
        f.catalogueEntry = melodyTurnEntry;
        f.run = runMelodyTurnOperation;
        f.onlyRole = "melody";
        f.questions = {
            {"axis", "Turn upside down around", {{"Its first note (starts where it did)", juce::var("first_note")},
                                                 {"The middle of its range (stays in the same range)", juce::var("middle")},
                                                 {"Its lowest note (goes lower)", juce::var("lowest")},
                                                 {"Its highest note (goes higher)", juce::var("highest")}}},
            {"turns", "Which turns to try", {{"All three", juce::var()},
                                              {"Upside down only", juce::var(juce::Array<juce::var>{"upside_down"})},
                                              {"Backwards only", juce::var(juce::Array<juce::var>{"backwards"})},
                                              {"Backwards and upside down only", juce::var(juce::Array<juce::var>{"backwards_upside_down"})}}}};
        f.checkWords = {{"notes_turned", "Notes that change"},
                        {"rhythm_kept", "Rhythm left exactly as it was"},
                        {"intervals_mirrored", "Every step between notes mirrored (up becomes down)"},
                        {"pitch_order_reversed", "Notes play in reverse order"}};
        return f;
    }();
    return family;
}

} // namespace MusiqueBox
