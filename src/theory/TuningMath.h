/**
 * TuningMath — the one place Tocco turns a declared tuning step into a sound.
 *
 * WHY THIS FILE EXISTS (F54): every renderer Tocco owns plays a note as
 * "MIDI pitch + cents". A declared tuning (for example 13 equal steps of a
 * 3:1 period) speaks in steps ("degree 9"). This header converts one into the
 * other, exactly, and validates a declared tuning before anything is changed.
 * It is pure arithmetic: no files, no locks, no allocation beyond the error
 * string, so the save/load path, the operation service and tests share it.
 *
 * Used by: shadow/ShadowState.h (load validation), theory/MusicalOperations
 * (the tuning operation) and the proposal validator. The GUI and MCP adapter
 * never do this arithmetic themselves.
 */
#pragma once
#include <juce_core/juce_core.h>
#include <state/StateModels.h>
#include <cmath>
#include <string>

namespace MusiqueBox {

/** Limits a declared tuning must stay inside. Shared by load and request checks. */
namespace TuningLimits {
    constexpr int kMaxDegreeCount = 96;      // 96 steps per period is far finer than any fixture
    constexpr int kMaxPeriodTerm = 1000;     // period written as small whole numbers, e.g. 3/1
    constexpr int kMaxSystemsPerSong = 16;
    constexpr int kMaxDegreeMagnitude = 512; // degree index range a request may name
    constexpr size_t kMaxIdLength = 64;
}

/** Size of one period in cents, e.g. 3:1 -> 1901.955 cents. Caller validated the terms. */
inline double tuningPeriodCents(const TuningSystem& system) {
    return 1200.0 * std::log2(static_cast<double>(system.periodNumerator)
                              / static_cast<double>(system.periodDenominator));
}

/** Floor division that rounds toward minus infinity, so degree -1 is in period -1. */
inline int floorDivide(int value, int divisor) {
    int q = value / divisor;
    if ((value % divisor != 0) && ((value < 0) != (divisor < 0))) --q;
    return q;
}

/** Cents of degree k above the reference frequency (degree 0). */
inline double tuningDegreeCents(const TuningSystem& system, int degree) {
    const double period = tuningPeriodCents(system);
    if (system.degreeCents.empty())
        return period * static_cast<double>(degree) / static_cast<double>(system.degreeCount);
    const int periods = floorDivide(degree, system.degreeCount);
    const int step = degree - periods * system.degreeCount;
    return periods * period + system.degreeCents[static_cast<size_t>(step)];
}

/** The frequency degree k sounds at, in Hz. */
inline double tuningDegreeFrequency(const TuningSystem& system, int degree) {
    return system.referenceFrequencyHz * std::pow(2.0, tuningDegreeCents(system, degree) / 1200.0);
}

/** A frequency as Tocco plays it: nearest MIDI key plus a signed cents offset. */
struct PitchWithCents {
    int pitch{60};
    double cents{0.0};
    bool inRange{false};   // false when the nearest key is outside MIDI 0..127
};

/** Converts Hz to nearest key + cents (|cents| <= 50) against A4 = 440 Hz. */
inline PitchWithCents pitchWithCentsForFrequency(double hz) {
    PitchWithCents out;
    if (!std::isfinite(hz) || hz <= 0.0) return out;
    const double midi = 69.0 + 12.0 * std::log2(hz / 440.0);
    const double nearest = std::round(midi);
    out.inRange = nearest >= 0.0 && nearest <= 127.0;
    out.pitch = static_cast<int>(nearest);
    out.cents = (midi - nearest) * 100.0;
    return out;
}

/** Checks the period and step table. Returns false with a sentence naming the fault. */
inline bool validateTuningShape(const TuningSystem& s, std::string& error) {
    if (s.periodNumerator <= 0 || s.periodDenominator <= 0
        || s.periodNumerator > TuningLimits::kMaxPeriodTerm
        || s.periodDenominator > TuningLimits::kMaxPeriodTerm
        || s.periodNumerator <= s.periodDenominator) {
        error = "Tuning '" + s.id + "' needs a period ratio above 1:1 written as whole numbers up to 1000.";
        return false;
    }
    if (s.degreeCount < 1 || s.degreeCount > TuningLimits::kMaxDegreeCount) {
        error = "Tuning '" + s.id + "' needs 1 to 96 steps per period.";
        return false;
    }
    return true;
}

/** Checks a written step table: one entry per step, rising, inside the period. */
inline bool validateTuningSteps(const TuningSystem& s, std::string& error) {
    if (s.degreeCents.empty()) return true;
    if (static_cast<int>(s.degreeCents.size()) != s.degreeCount) {
        error = "Tuning '" + s.id + "' lists " + std::to_string(s.degreeCents.size())
              + " step sizes for " + std::to_string(s.degreeCount) + " steps.";
        return false;
    }
    const double period = tuningPeriodCents(s);
    double previous = -1.0;
    for (double c : s.degreeCents) {
        if (!std::isfinite(c) || c < 0.0 || c >= period || c <= previous) {
            error = "Tuning '" + s.id + "' step sizes must be finite, rising and inside one period.";
            return false;
        }
        previous = c;
    }
    return true;
}

/** Whole validation, used by load, the proposal validator and the operation service. */
inline bool validateTuningSystem(const TuningSystem& s, std::string& error) {
    if (s.id.empty() || s.id.size() > TuningLimits::kMaxIdLength) {
        error = "A tuning needs an id of 1 to 64 characters."; return false;
    }
    if (!validateTuningShape(s, error) || !validateTuningSteps(s, error)) return false;
    if (!std::isfinite(s.referenceFrequencyHz) || s.referenceFrequencyHz < 8.0
        || s.referenceFrequencyHz > 12544.0) {
        error = "Tuning '" + s.id + "' needs a reference frequency between 8 Hz and 12544 Hz.";
        return false;
    }
    return true;
}

/** Finds a declared tuning on the song, or nullptr. */
inline const TuningSystem* findTuningSystem(const ProjectState& project, const std::string& id) {
    for (const auto& s : project.tuningSystems) if (s.id == id) return &s;
    return nullptr;
}

/** A declared tuning as the JSON every caller (MCP, proposal, GUI) exchanges. */
inline juce::var tuningSystemToVar(const TuningSystem& s) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("id", juce::String(s.id));
    o->setProperty("name", juce::String(s.name));
    juce::Array<juce::var> ratio; ratio.add(s.periodNumerator); ratio.add(s.periodDenominator);
    o->setProperty("period_ratio", ratio);
    o->setProperty("degree_count", s.degreeCount);
    juce::Array<juce::var> cents; for (double c : s.degreeCents) cents.add(c);
    o->setProperty("degree_cents", cents);
    o->setProperty("reference_frequency_hz", s.referenceFrequencyHz);
    o->setProperty("mapping_version", juce::String(s.mappingVersion));
    return juce::var(o.get());
}

/** Reads a whole number field; false (with no partial write) if absent, non-finite or fractional. */
inline bool readWholeField(const juce::var& v, double& out) {
    if (!(v.isInt() || v.isInt64() || v.isDouble())) return false;
    const double n = static_cast<double>(v);
    if (!std::isfinite(n) || n != std::floor(n)) return false;
    out = n; return true;
}

/** Parses and validates a declared tuning. Refuses by name; never fills in a missing reference. */
inline bool tuningSystemFromVar(const juce::var& v, TuningSystem& s, std::string& error) {
    auto* o = v.getDynamicObject();
    if (o == nullptr) { error = "A tuning must be an object."; return false; }
    s.id = o->getProperty("id").toString().toStdString();
    s.name = o->getProperty("name").toString().toStdString().substr(0, 128);
    const auto* ratio = o->getProperty("period_ratio").getArray();
    double num = 0, den = 0, count = 0;
    if (!ratio || ratio->size() != 2 || !readWholeField(ratio->getReference(0), num)
        || !readWholeField(ratio->getReference(1), den) || !readWholeField(o->getProperty("degree_count"), count)
        || std::abs(num) > 1e6 || std::abs(den) > 1e6 || std::abs(count) > 1e6) {
        error = "Tuning '" + s.id + "' needs period_ratio [whole, whole] and a whole degree_count."; return false;
    }
    s.periodNumerator = static_cast<int>(num); s.periodDenominator = static_cast<int>(den);
    s.degreeCount = static_cast<int>(count);
    s.degreeCents.clear();
    if (const auto* cents = o->getProperty("degree_cents").getArray()) {
        if (cents->size() > TuningLimits::kMaxDegreeCount) { error = "Tuning '" + s.id + "' lists too many steps."; return false; }
        for (const auto& c : *cents) s.degreeCents.push_back((c.isInt() || c.isInt64() || c.isDouble()) ? static_cast<double>(c) : std::nan(""));
    }
    const auto ref = o->getProperty("reference_frequency_hz");
    s.referenceFrequencyHz = (ref.isInt() || ref.isInt64() || ref.isDouble()) ? static_cast<double>(ref) : std::nan("");
    s.mappingVersion = "f54.tuning.1";
    return validateTuningSystem(s, error);
}

/** True when two declarations mean exactly the same pitches. */
inline bool sameTuning(const TuningSystem& a, const TuningSystem& b) {
    return a.id == b.id && a.periodNumerator == b.periodNumerator && a.periodDenominator == b.periodDenominator
        && a.degreeCount == b.degreeCount && a.degreeCents == b.degreeCents
        && a.referenceFrequencyHz == b.referenceFrequencyHz;
}

/**
 * True when a note still sounds the step it names. A note can be moved by any
 * later edit; readers check this instead of trusting a stale label.
 */
inline bool noteSoundsItsTuningStep(const ProjectState& project, const MidiNote& note) {
    const auto* system = findTuningSystem(project, note.tuningSystemId);
    if (system == nullptr) return false;
    const double hz = 440.0 * std::pow(2.0, (note.pitch - 69) / 12.0 + note.pitchOffsetCents / 1200.0);
    return std::abs(1200.0 * std::log2(hz / tuningDegreeFrequency(*system, note.tuningDegree))) < 0.01;
}

/**
 * The 13-ED3 system the F54 fixture uses: 13 equal steps of a 3:1 period.
 * A defined mathematical tuning. It makes no claim to represent any musical tradition.
 */
inline TuningSystem thirteenEqualDivisionsOfThree(double referenceHz) {
    TuningSystem s;
    s.id = "ed3_13"; s.name = "13 equal divisions of 3:1 (13-ED3)";
    s.periodNumerator = 3; s.periodDenominator = 1; s.degreeCount = 13;
    s.referenceFrequencyHz = referenceHz;
    return s;
}

} // namespace MusiqueBox
