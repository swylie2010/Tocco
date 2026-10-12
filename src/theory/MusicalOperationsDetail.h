/**
 * MusicalOperationsDetail — small helpers shared by the three F54 operation
 * families (voicings, rhythm, tuning). Internal to src/theory; the GUI and the
 * agent adapter never include it. Pure functions only.
 */
#pragma once
#include <theory/MusicalOperations.h>
#include <cmath>
#include <string>

namespace MusiqueBox::OpDetail {

inline juce::var object() { return juce::var(new juce::DynamicObject()); }
inline void put(juce::var& v, const char* key, const juce::var& value) {
    v.getDynamicObject()->setProperty(key, value);
}
inline bool has(const juce::var& v, const char* key) {
    auto* o = v.getDynamicObject();
    return o != nullptr && o->hasProperty(key);
}

/**
 * Reads an optional number. Absent -> keeps `out`, returns true.
 * Present but not a finite number -> sets a sentence naming the field, returns false.
 * WHY: NaN and infinity must refuse by name before any option is built (spec, stage 1).
 */
inline bool readOptionalNumber(const juce::var& from, const char* key, double& out, std::string& error) {
    if (!has(from, key)) return true;
    const auto value = from.getProperty(key, {});
    const double n = value.isDouble() || value.isInt() || value.isInt64() || value.isBool()
        ? static_cast<double>(value) : std::nan("");
    if (!std::isfinite(n)) { error = std::string("'") + key + "' must be a finite number."; return false; }
    out = n; return true;
}

/** Same, but the field must be present. */
inline bool readRequiredNumber(const juce::var& from, const char* key, double& out, std::string& error) {
    if (!has(from, key)) { error = std::string("'") + key + "' is required."; return false; }
    return readOptionalNumber(from, key, out, error);
}

/** Reads a whole number in [lo, hi]; same refusal rules. */
inline bool readOptionalWhole(const juce::var& from, const char* key, int& out, int lo, int hi, std::string& error) {
    // Absent means "not declared": keep the caller's default (which may be a sentinel such
    // as -1 = "any") and do NOT range-check it -- only a value someone typed is checked.
    if (!has(from, key)) return true;
    double n = out;
    if (!readOptionalNumber(from, key, n, error)) return false;
    if (n != std::floor(n) || n < lo || n > hi) {
        error = std::string("'") + key + "' must be a whole number from " + std::to_string(lo)
              + " to " + std::to_string(hi) + ".";
        return false;
    }
    out = static_cast<int>(n); return true;
}

/** "C4", "F#3 +12.4 cents": what a person reads for a pitch. */
inline std::string pitchName(int pitch, double cents = 0.0) {
    static const char* names[] = {"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};
    std::string text = std::string(names[((pitch % 12) + 12) % 12]) + std::to_string(pitch / 12 - 1);
    if (std::abs(cents) >= 0.05) {
        text += (cents > 0 ? " +" : " ") + juce::String(cents, 1).toStdString() + " cents";
    }
    return text;
}

/** "beat 18.5" with no trailing zeros. */
inline std::string beatText(double beat) {
    return "beat " + juce::String(beat, 3).trimCharactersAtEnd("0").trimCharactersAtEnd(".").toStdString();
}

/** Deterministic tie-break: the same seed and value always give the same order. */
inline uint64_t seededOrder(uint32_t seed, uint64_t value) {
    uint64_t z = value + 0x9E3779B97F4A7C15ull * (static_cast<uint64_t>(seed) + 1ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

/** F50 operation: change an existing note. Beats are region-relative, as the command expects. */
inline juce::var updateEdit(const PassageNote& n, int pitch, double start, double length, double cents) {
    auto args = object();
    put(args, "note_id", juce::String(n.noteId));
    put(args, "pitch", pitch);
    put(args, "start_beat", start - n.regionStart);
    put(args, "length_beats", length);
    put(args, "velocity", static_cast<double>(n.velocity));
    put(args, "pitch_offset_cents", cents);
    auto op = object();
    put(op, "command_name", "update_midi_note"); put(op, "arguments", args);
    return op;
}

/** F50 operation: remove an existing note. */
inline juce::var deleteEdit(const PassageNote& n) {
    auto args = object(); put(args, "note_id", juce::String(n.noteId));
    auto op = object();
    put(op, "command_name", "delete_midi_note"); put(op, "arguments", args);
    return op;
}

/** F50 operation: add a note to an existing region (absolute beat in, relative out). */
inline juce::var addEdit(const PassageNote& like, int pitch, double start, double length, float velocity) {
    auto args = object();
    put(args, "region_id", juce::String(like.regionId));
    put(args, "pitch", pitch);
    put(args, "start_beat", start - like.regionStart);
    put(args, "length_beats", length);
    put(args, "velocity", static_cast<double>(velocity));
    put(args, "pitch_offset_cents", like.cents);
    auto op = object();
    put(op, "command_name", "add_midi_note"); put(op, "arguments", args);
    return op;
}

inline juce::Array<juce::var> toVarList(const std::vector<std::string>& lines) {
    juce::Array<juce::var> out;
    for (const auto& line : lines) out.add(juce::String(line));
    return out;
}

} // namespace MusiqueBox::OpDetail
