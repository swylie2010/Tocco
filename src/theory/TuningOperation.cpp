/**
 * TuningOperation.cpp — F54 family 3: map a step (degree) sequence through a
 * declared tuning to exact pitch.
 *
 * HOW IT WORKS, in plain words:
 *  - The caller declares a tuning: its period (e.g. 3:1), how many steps it has,
 *    optionally each step's size in cents, and the exact frequency of step 0.
 *    Or names a built-in: ed3_13 or one of assets/theory/tunings.json.
 *  - Each editable note, in time order, takes the next step from the list.
 *  - Step k sounds at reference x period^(k / steps) (equal steps) — written as
 *    the nearest MIDI key plus a cents offset, which every Tocco renderer plays.
 *  - A track that cannot play between piano keys (a hosted plugin instrument, a
 *    drum track) is REFUSED by name with the alternative named. Never rounded.
 *  - One option is returned: a mapping is arithmetic, not a matter of choice.
 */
#include <theory/MusicalOperations.h>
#include <theory/MusicalOperationsDetail.h>
#include <theory/MusicTheory.h>
#include <theory/TuningMath.h>

namespace MusiqueBox {
using namespace OpDetail;

namespace {
/** A built-in by key, at a reference frequency the caller must state. */
bool builtinTuning(const std::string& key, double referenceHz, TuningSystem& s, std::string& error) {
    if (key == "ed3_13") { s = thirteenEqualDivisionsOfThree(referenceHz); return validateTuningSystem(s, error); }
    for (const auto& t : getAvailableTunings()) {
        if (t.key != key) continue;
        s = TuningSystem{}; s.id = t.key; s.name = t.name;
        s.periodNumerator = 2; s.periodDenominator = 1;
        s.degreeCount = static_cast<int>(t.cents.size()); s.degreeCents = t.cents;
        s.referenceFrequencyHz = referenceHz;
        return validateTuningSystem(s, error);
    }
    error = "Unknown built-in tuning '" + key + "'. Known: ed3_13, equal_temperament, just_intonation_major, pythagorean, quarter_tone_24_edo.";
    return false;
}

bool readTuning(const OperationInput& in, TuningSystem& s, std::string& error) {
    const auto tuning = in.hardConstraints.getProperty("tuning", {});
    if (!tuning.isObject()) { error = "'tuning' is required: {system:{...}} or {builtin, reference_frequency_hz}."; return false; }
    if (has(tuning, "system")) {
        if (!tuningSystemFromVar(tuning.getProperty("system", {}), s, error)) return false;
    } else {
        double ref = 0.0;
        if (!readRequiredNumber(tuning, "reference_frequency_hz", ref, error)) return false;
        if (!builtinTuning(tuning.getProperty("builtin", "").toString().toStdString(), ref, s, error)) return false;
    }
    for (const auto& existing : in.songTunings)
        if (existing.id == s.id && !sameTuning(existing, s)) {
            error = "This song already declares tuning '" + s.id + "' differently; give the new one another id."; return false;
        }
    return true;
}

bool readWhole(const juce::var& value, int& out) {
    double n = 0.0;
    if (!readWholeField(value, n) || std::abs(n) > TuningLimits::kMaxDegreeMagnitude) return false;
    out = static_cast<int>(n); return true;
}

/** The step for each editable note: from `degrees`, or from `start_degree` + `intervals`. */
bool readDegrees(const OperationInput& in, size_t count, std::vector<int>& degrees, std::string& error) {
    const auto& c = in.hardConstraints;
    const auto* list = c.getProperty("degrees", {}).getArray();
    const auto* steps = c.getProperty("intervals", {}).getArray();
    if (!list && !steps) { error = "Give 'degrees' (one per note) or 'start_degree' with 'intervals'."; return false; }
    int value = 0;
    if (list) {
        for (const auto& d : *list) { if (!readWhole(d, value)) { error = "Every degree must be a whole number within 512."; return false; } degrees.push_back(value); }
    } else {
        if (!readWhole(c.getProperty("start_degree", 0), value)) { error = "'start_degree' must be a whole number within 512."; return false; }
        degrees.push_back(value);
        for (const auto& step : *steps) {
            int move = 0;
            if (!readWhole(step, move) || std::abs(value + move) > TuningLimits::kMaxDegreeMagnitude) { error = "Every interval must be whole and stay within degree 512."; return false; }
            value += move; degrees.push_back(value);
        }
    }
    if (degrees.size() != count) {
        error = std::to_string(degrees.size()) + " degrees were given for " + std::to_string(count) + " editable notes; they must match.";
        return false;
    }
    return true;
}

/** Refuses, by track name, any note whose sound cannot be placed between piano keys. */
bool checkCapability(const OperationInput& in, const std::vector<const PassageNote*>& notes, std::string& error) {
    for (const auto* n : notes) {
        const auto found = in.trackCanPlayCents.find(n->trackId);
        if (found != in.trackCanPlayCents.end() && found->second) continue;
        const auto name = in.trackNames.count(n->trackId) ? in.trackNames.at(n->trackId) : n->trackId;
        error = "Track '" + name + "' cannot sound pitches between piano keys (a plugin instrument or a drum track). "
                "Nothing was rounded. Alternative: switch that track to Tocco's built-in synth, then ask again.";
        return false;
    }
    return true;
}

juce::var describeTuning(const TuningSystem& s) {
    auto v = tuningSystemToVar(s);
    put(v, "period_cents", tuningPeriodCents(s));
    put(v, "period_text", juce::String(s.periodNumerator) + ":" + juce::String(s.periodDenominator));
    return v;
}

/** One note's mapping row; returns false if the step lands outside what a note can carry. */
bool mapOne(const TuningSystem& s, const PassageNote& n, int degree, OperationCandidate& c, juce::Array<juce::var>& rows,
            double& worstRoundTrip, std::string& error) {
    const double hz = tuningDegreeFrequency(s, degree);
    const auto key = pitchWithCentsForFrequency(hz);
    if (!key.inRange) {
        error = "Degree " + std::to_string(degree) + " sounds at " + juce::String(hz, 2).toStdString()
              + " Hz, outside what a note can carry (MIDI keys 0-127)."; return false;
    }
    auto edit = updateEdit(n, key.pitch, n.start, n.length, key.cents);
    auto args = edit.getProperty("arguments", {});   // shares the object: writing to it edits the edit
    put(args, "tuning_system_id", juce::String(s.id));
    put(args, "tuning_degree", degree);
    c.edits.add(edit);
    const double back = 440.0 * std::pow(2.0, (key.pitch - 69) / 12.0 + key.cents / 1200.0);
    worstRoundTrip = std::max(worstRoundTrip, std::abs(1200.0 * std::log2(back / hz)));
    auto row = object();
    put(row, "note_id", juce::String(n.noteId)); put(row, "degree", degree); put(row, "expected_hz", hz);
    put(row, "pitch", key.pitch); put(row, "cents", key.cents);
    rows.add(row);
    c.changed.push_back(n.noteId + ": " + pitchName(n.pitch, n.cents) + " -> step " + std::to_string(degree) + " of "
        + s.id + " = " + juce::String(hz, 3).toStdString() + " Hz (" + pitchName(key.pitch, key.cents) + ")");
    return true;
}

juce::var defineEdit(const TuningSystem& s) {
    auto op = object();
    put(op, "command_name", "define_tuning_system"); put(op, "arguments", tuningSystemToVar(s));
    return op;
}
} // namespace

OperationOutcome runTuningOperation(const OperationInput& in) {
    OperationOutcome out;
    out.requirements = {"tuning", "degrees", "intervals", "start_degree", "preserved_note_ids"};
    TuningSystem s;
    if (!readTuning(in, s, out.refusal)) return out;
    std::vector<const PassageNote*> notes;
    for (const auto& n : in.notes) if (n.editable && !n.preserved) notes.push_back(&n);
    if (notes.empty()) { out.refusal = "The selection has no editable notes to tune."; return out; }
    std::vector<int> degrees;
    if (!readDegrees(in, notes.size(), degrees, out.refusal) || !checkCapability(in, notes, out.refusal)) return out;
    if (notes.size() + 1 > static_cast<size_t>(kMaxOperationEdits)) { out.refusal = "At most 31 notes can be tuned in one option; select fewer."; return out; }
    OperationCandidate c; c.id = "A"; c.strategy = "exact_mapping";
    c.label = "Your notes, retuned to the steps you typed, in " + (s.name.empty() ? s.id : s.name);
    const bool declared = std::any_of(in.songTunings.begin(), in.songTunings.end(), [&](const auto& t) { return sameTuning(t, s); });
    if (!declared) c.edits.add(defineEdit(s));
    juce::Array<juce::var> rows; double worst = 0.0;
    for (size_t i = 0; i < notes.size(); ++i)
        if (!mapOne(s, *notes[i], degrees[i], c, rows, worst, out.refusal)) return out;
    c.fixed.push_back("Start, length and velocity of every note are unchanged.");
    for (const auto& n : in.notes) if (n.preserved) c.fixed.push_back("Preserved " + n.noteId + " at " + beatText(n.start));
    c.checks = object();
    put(c.checks, "tuning", describeTuning(s)); put(c.checks, "notes", rows);
    put(c.checks, "largest_round_trip_error_cents", worst);
    put(c.checks, "exact_pitch_representable", worst < 1e-6);
    put(c.checks, "every_track_can_play_cents", true);
    c.descriptors = object();
    put(c.descriptors, "note", "A declared mathematical tuning; it makes no claim to represent a musical tradition.");
    out.assumptions.push_back("Degrees are given to editable, unpreserved notes in time order (low to high within a chord).");
    out.candidates.push_back(std::move(c));
    return out;
}

} // namespace MusiqueBox
