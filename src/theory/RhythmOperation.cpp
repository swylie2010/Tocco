/**
 * RhythmOperation.cpp — F54 family 2: two rhythmic variants of the passage at a
 * declared density, pulse grid and swing, with protected accents untouched.
 *
 * HOW IT WORKS, in plain words:
 *  - Each unprotected note is placed on the nearest grid step. A step's weight
 *    comes from where it falls in the bar (downbeat > half bar > beat > half beat).
 *  - Target count = round(editable notes x density).
 *  - Variant "strong_pulses": thinning removes the notes on the WEAKEST steps;
 *    thickening splits the longest notes in two on the grid.
 *  - Variant "off_pulses": thinning removes the notes on the STRONGEST steps
 *    (what is left is syncopated — a difference, not an error); thickening adds a
 *    pickup one grid step before notes on strong steps.
 *  - Swing then delays every second grid step by swing x step.
 *  - F75 repair: two notes of one track that started at DIFFERENT times but snap to
 *    the same grid step would sound together (a one-note bass would suddenly play two
 *    notes at once). The one farther from that step is dropped instead, and the checks
 *    say how many were dropped. Notes that started together (a chord) are untouched.
 *  - Protected accents keep their exact time, pitch and length. Ties between
 *    equal choices are broken by the seed, so the same seed gives the same result.
 */
#include <theory/MusicalOperations.h>
#include <theory/MusicalOperationsDetail.h>
#include <algorithm>
#include <set>

namespace MusiqueBox {
using namespace OpDetail;

namespace {
struct RhythmParams {
    double grid{0.5}, density{1.0}, swing{0.0}, accentAt{2.0};
    std::set<std::string> protectedIds;
    std::string motion{"repeat"};   // R38 N52: what pitch an ADDED note takes: repeat, octave or root_fifth
};

/** One note as the variant sees it: on a grid step unless protected. */
struct Slot {
    const PassageNote* note{nullptr};    // the original; nullptr for an added note
    const PassageNote* like{nullptr};    // for an added note: whose pitch/region it copies
    bool isProtected{false}, removed{false};
    long long step{0};
    double length{0.0};
    float velocity{0.8f};
    int pitchShift{0};      // R38 N52: an added note's semitones from the note it copies
    bool collided{false};   // dropped because another note of its track already owns this step
};

bool near(double a, double b) { return std::abs(a - b) < 1e-6; }

int stepWeight(double beat, double beatsPerBar) {
    double pos = std::fmod(beat, beatsPerBar);
    if (pos < 0) pos += beatsPerBar;
    if (near(pos, 0.0) || near(pos, beatsPerBar)) return 4;
    if (near(pos, beatsPerBar / 2.0) && near(std::fmod(beatsPerBar, 2.0), 0.0) && beatsPerBar >= 4.0) return 3;
    if (near(pos, std::round(pos))) return 2;
    if (near(pos * 2.0, std::round(pos * 2.0))) return 1;
    return 0;
}

bool readProtected(const juce::var& c, RhythmParams& p, std::string& error) {
    if (!readOptionalNumber(c, "protect_velocity_at_least", p.accentAt, error)) return false;
    if (has(c, "protect_velocity_at_least") && (p.accentAt <= 0.0 || p.accentAt > 1.0)) {
        error = "'protect_velocity_at_least' must be above 0 and at most 1."; return false;
    }
    if (!has(c, "protected_note_ids")) return true;
    const auto* ids = c.getProperty("protected_note_ids", {}).getArray();
    if (!ids || ids->size() > kMaxPassageNotes) { error = "'protected_note_ids' must be a list of note ids."; return false; }
    for (const auto& id : *ids) p.protectedIds.insert(id.toString().toStdString());
    return true;
}

bool readParams(const OperationInput& in, RhythmParams& p, std::string& error) {
    const auto& c = in.hardConstraints;
    if (!readRequiredNumber(c, "pulse_grid", p.grid, error) || !readRequiredNumber(c, "density", p.density, error)
        || !readOptionalNumber(c, "swing", p.swing, error)) return false;
    if (p.grid < 1.0 / 32.0 || p.grid > 4.0) { error = "'pulse_grid' must be from 1/32 to 4 beats; an empty grid has no steps."; return false; }
    if ((in.endBeat - in.startBeat) / p.grid > 1024.0) { error = "The passage has more than 1024 grid steps; select less."; return false; }
    if (p.density < 0.25 || p.density > 2.0) { error = "'density' must be from 0.25 to 2."; return false; }
    if (p.swing < 0.0 || p.swing >= 0.5) { error = "'swing' must be from 0 up to (not including) 0.5 of a step."; return false; }
    if (has(c, "pitch_motion")) {
        p.motion = c.getProperty("pitch_motion", "").toString().toStdString();
        if (p.motion != "repeat" && p.motion != "octave" && p.motion != "root_fifth") {
            error = "'pitch_motion' must be repeat, octave or root_fifth (got '" + p.motion + "')."; return false;
        }
    }
    return readProtected(c, p, error);
}

double stepBeat(const OperationInput& in, const RhythmParams& p, long long step) {
    return in.startBeat + static_cast<double>(step) * p.grid;
}

double placedBeat(const OperationInput& in, const RhythmParams& p, const Slot& s) {
    if (s.isProtected) return s.note->start;
    return stepBeat(in, p, s.step) + ((s.step % 2 != 0) ? p.swing * p.grid : 0.0);
}

/** True when b snapped onto a step that a closer note of the same track, which began elsewhere, owns. */
bool losesStep(const OperationInput& in, const RhythmParams& p, const Slot& a, const Slot& b) {
    if (b.isProtected || a.removed || a.note->trackId != b.note->trackId || near(a.note->start, b.note->start)) return false;
    const double home = in.startBeat + static_cast<double>(b.step) * p.grid;
    // A protected accent keeps its exact time, so nothing else of its line may snap onto that time.
    if (a.isProtected) return near(a.note->start, home);
    if (a.step != b.step) return false;
    const double da = std::abs(a.note->start - home), db = std::abs(b.note->start - home);
    return da < db - 1e-9 || (near(da, db) && a.note->start < b.note->start);
}
void dropSnapCollisions(const OperationInput& in, const RhythmParams& p, std::vector<Slot>& slots) {
    for (auto& b : slots)
        for (const auto& a : slots)
            if (&a != &b && losesStep(in, p, a, b)) { b.removed = true; b.collided = true; break; }
}

std::vector<Slot> makeSlots(const OperationInput& in, const RhythmParams& p) {
    std::vector<Slot> slots;
    for (const auto& n : in.notes) {
        if (!n.editable) continue;
        Slot s; s.note = &n; s.length = n.length; s.velocity = n.velocity;
        s.isProtected = n.preserved || p.protectedIds.count(n.noteId) || n.velocity >= p.accentAt - 1e-9;
        s.step = std::llround((n.start - in.startBeat) / p.grid);
        slots.push_back(s);
    }
    dropSnapCollisions(in, p, slots);
    return slots;
}

int liveCount(const std::vector<Slot>& slots) {
    return static_cast<int>(std::count_if(slots.begin(), slots.end(), [](const Slot& s) { return !s.removed; }));
}

/** Indices of removable notes, weakest-first (strongFirst=false) or strongest-first. */
std::vector<size_t> removalOrder(const OperationInput& in, const RhythmParams& p,
                                 const std::vector<Slot>& slots, bool strongFirst) {
    std::vector<size_t> order;
    for (size_t i = 0; i < slots.size(); ++i) if (!slots[i].isProtected) order.push_back(i);
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        const int wa = stepWeight(stepBeat(in, p, slots[a].step), in.beatsPerBar);
        const int wb = stepWeight(stepBeat(in, p, slots[b].step), in.beatsPerBar);
        if (wa != wb) return strongFirst ? wa > wb : wa < wb;
        return seededOrder(in.seed, a) < seededOrder(in.seed, b);
    });
    return order;
}

void thin(const OperationInput& in, const RhythmParams& p, std::vector<Slot>& slots, int target, bool strongFirst) {
    for (size_t i : removalOrder(in, p, slots, strongFirst)) {
        if (liveCount(slots) <= target) break;
        slots[i].removed = true;
    }
}

bool stepTaken(const OperationInput& in, const RhythmParams& p, const std::vector<Slot>& slots,
               const PassageNote& like, long long step) {
    for (const auto& s : slots) {
        const auto* src = s.note ? s.note : s.like;
        if (s.removed || src->trackId != like.trackId) continue;
        // A protected note keeps its own time, so its step is taken only if it sits exactly on it.
        if (s.isProtected ? near(s.note->start, stepBeat(in, p, step)) : s.step == step) return true;
    }
    return false;
}

/** strong_pulses thickening: split the longest unprotected notes in two, on the grid. */
/**
 * R38 N52: the pitch an added note takes. Claude2: at density 2 every added note repeated its source
 * (C2 C2 C2...), a pulse but never a bass line. "octave" answers a note an octave up (and a pickup leads
 * in from an octave up); "root_fifth" answers with the fifth above (and a pickup comes from the fifth
 * below, the usual way a bass walks into a root). "repeat" is the old behaviour and the default.
 */
int motionShift(const RhythmParams& p, bool pickup) {
    if (p.motion == "octave") return 12;
    if (p.motion == "root_fifth") return pickup ? -5 : 7;
    return 0;
}

void splitLongest(const OperationInput& in, const RhythmParams& p, std::vector<Slot>& slots, int target) {
    std::vector<size_t> order;
    for (size_t i = 0; i < slots.size(); ++i) if (!slots[i].isProtected && slots[i].length >= 2.0 * p.grid - 1e-9) order.push_back(i);
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
        if (!near(slots[a].length, slots[b].length)) return slots[a].length > slots[b].length;
        return seededOrder(in.seed, a) < seededOrder(in.seed, b);
    });
    for (size_t i : order) {
        if (liveCount(slots) >= target) break;
        const long long half = static_cast<long long>(std::floor(slots[i].length / p.grid + 1e-9)) / 2;
        Slot added; added.like = slots[i].note; added.step = slots[i].step + half;
        added.length = slots[i].length - static_cast<double>(half) * p.grid;
        added.velocity = slots[i].velocity;
        added.pitchShift = motionShift(p, false);
        slots[i].length = static_cast<double>(half) * p.grid;
        slots.push_back(added);
    }
}

/** off_pulses thickening: a pickup one step before notes on strong steps, where the step is free. */
void addPickups(const OperationInput& in, const RhythmParams& p, std::vector<Slot>& slots, int target) {
    const auto order = removalOrder(in, p, slots, true);
    for (size_t i : order) {
        if (liveCount(slots) >= target) break;
        const auto& src = *slots[i].note;
        const long long step = slots[i].step - 1;
        const double beat = stepBeat(in, p, step);
        if (beat < in.startBeat - 1e-9 || beat < src.regionStart - 1e-9 || stepTaken(in, p, slots, src, step)) continue;
        Slot added; added.like = &src; added.step = step; added.length = p.grid;
        added.velocity = static_cast<float>(src.velocity * 0.8);
        added.pitchShift = motionShift(p, true);
        slots.push_back(added);
    }
}

/** Shortens a note that would run past the passage or its region. Returns false if it cannot fit. */
bool fitLength(const OperationInput& in, const PassageNote& src, double start, double& length) {
    const double limit = std::min(in.endBeat, src.regionStart + src.regionLength);
    if (start < src.regionStart - 1e-9 || start < in.startBeat - 1e-9 || start >= limit) return false;
    length = std::min(length, limit - start);
    return length > 1e-6;
}

void describeOriginal(const OperationInput& in, const RhythmParams& p, const Slot& s, OperationCandidate& c) {
    const auto& n = *s.note;
    if (s.isProtected) return;
    if (s.removed) {
        c.edits.add(deleteEdit(n));
        c.changed.push_back("Removed " + pitchName(n.pitch, n.cents) + " at " + beatText(n.start)); return;
    }
    double start = placedBeat(in, p, s), length = s.length;
    if (!fitLength(in, n, start, length)) { start = n.start; length = n.length; }
    if (near(start, n.start) && near(length, n.length)) return;
    c.edits.add(updateEdit(n, n.pitch, start, length, n.cents));
    c.changed.push_back("Moved " + pitchName(n.pitch, n.cents) + " from " + beatText(n.start) + " to "
        + beatText(start) + (near(length, n.length) ? "" : ", length " + juce::String(length, 3).toStdString() + " beats"));
}

void describeAdded(const OperationInput& in, const RhythmParams& p, const Slot& s, OperationCandidate& c) {
    double start = placedBeat(in, p, s), length = s.length;
    if (!fitLength(in, *s.like, start, length)) return;
    // A shift that would leave the MIDI range repeats the note instead of being clamped to a wrong one.
    const int shifted = s.like->pitch + s.pitchShift;
    const int pitch = shifted >= 0 && shifted <= 127 ? shifted : s.like->pitch;
    c.edits.add(addEdit(*s.like, pitch, start, length, s.velocity));
    c.changed.push_back("Added " + pitchName(pitch, s.like->cents) + " at " + beatText(start));
}

/** The onset beats of every note after the edit, including fixed tracks' notes. */
std::vector<double> onsetsAfter(const OperationInput& in, const RhythmParams& p, const std::vector<Slot>& slots) {
    std::vector<double> beats;
    for (const auto& n : in.notes) if (!n.editable) beats.push_back(n.start);
    for (const auto& s : slots) {
        if (s.removed) continue;
        const auto& src = s.note ? *s.note : *s.like;
        double start = placedBeat(in, p, s), length = s.length;
        if (!fitLength(in, src, start, length)) { if (!s.note) continue; start = s.note->start; }
        beats.push_back(start);
    }
    std::sort(beats.begin(), beats.end());
    return beats;
}

bool onGrid(const OperationInput& in, const RhythmParams& p, double beat) {
    const double r = (beat - in.startBeat) / p.grid;
    const double whole = std::floor(r + 1e-9), frac = r - whole;
    const bool odd = static_cast<long long>(whole) % 2 != 0;
    return near(frac, 0.0) || near(frac, 1.0) || (odd && near(frac, p.swing));
}

juce::var rhythmChecks(const OperationInput& in, const RhythmParams& p, const std::vector<Slot>& slots, int target) {
    auto checks = object();
    int protectedCount = 0, editable = 0; bool grid = true;
    for (const auto& s : slots) {
        if (s.note) ++editable;
        if (s.isProtected) { ++protectedCount; continue; }
        if (!s.removed) grid = grid && onGrid(in, p, placedBeat(in, p, s));
    }
    const auto onsets = onsetsAfter(in, p, slots);
    juce::Array<juce::var> listed;
    for (size_t i = 0; i < onsets.size() && i < 64; ++i) listed.add(onsets[i]);
    put(checks, "onset_count_before", static_cast<int>(in.notes.size()));
    put(checks, "onset_count_after", static_cast<int>(onsets.size()));
    put(checks, "editable_notes_before", editable);
    put(checks, "target_editable_notes", target);
    put(checks, "editable_notes_after", liveCount(slots));
    put(checks, "density_target_met", liveCount(slots) == target);
    put(checks, "protected_accents", protectedCount);
    put(checks, "unprotected_notes_on_grid", grid);
    put(checks, "onsets_after_beats", listed);
    put(checks, "dropped_to_avoid_stacking", static_cast<int>(std::count_if(slots.begin(), slots.end(),
        [](const Slot& s) { return s.collided; })));
    put(checks, "pulse_grid_beats", p.grid); put(checks, "swing", p.swing); put(checks, "density_requested", p.density);
    return checks;
}

OperationCandidate buildVariant(const OperationInput& in, const RhythmParams& p, bool strong, int target) {
    auto slots = makeSlots(in, p);
    const int before = liveCount(slots);
    if (target < before) thin(in, p, slots, target, !strong);
    else if (target > before) { if (strong) splitLongest(in, p, slots, target); else addPickups(in, p, slots, target); }
    OperationCandidate c;
    c.strategy = strong ? "strong_pulses" : "off_pulses";
    c.label = strong ? "On the beat: keeps the notes on the main beats. Usually steadier and simpler."
                     : "Between the beats: keeps the in-between notes. Usually bouncier (syncopated).";
    for (const auto& s : slots) { if (s.note) describeOriginal(in, p, s, c); else describeAdded(in, p, s, c); }
    for (const auto& s : slots) if (s.isProtected)
        c.fixed.push_back("Protected " + pitchName(s.note->pitch, s.note->cents) + " at " + beatText(s.note->start));
    c.checks = rhythmChecks(in, p, slots, target);
    // Calculated from the edit list itself, not assumed from how it was built.
    bool kept = true;
    for (const auto& edit : c.edits) {
        const auto id = edit.getProperty("arguments", {}).getProperty("note_id", "").toString().toStdString();
        for (const auto& s : slots) if (s.isProtected && s.note->noteId == id) kept = false;
    }
    put(c.checks, "protected_accents_kept", kept);
    c.descriptors = object();
    put(c.descriptors, "note", "Syncopation and density are described, not judged.");
    return c;
}
} // namespace

OperationOutcome runRhythmOperation(const OperationInput& in) {
    OperationOutcome out;
    RhythmParams p;
    out.requirements = {"pulse_grid", "density", "swing", "pitch_motion", "protected_note_ids", "protect_velocity_at_least", "preserved_note_ids"};
    if (!readParams(in, p, out.refusal)) return out;
    const auto editable = std::count_if(in.notes.begin(), in.notes.end(), [](const auto& n) { return n.editable; });
    if (editable == 0) { out.refusal = "The selection has no notes on an editable track."; return out; }
    const int target = static_cast<int>(std::lround(static_cast<double>(editable) * p.density));
    if (!has(in.hardConstraints, "protect_velocity_at_least") && !has(in.hardConstraints, "protected_note_ids"))
        out.assumptions.push_back("No accents were protected; only preserved notes keep their exact time.");
    out.assumptions.push_back("Bars are counted from beat 0 at " + juce::String(in.beatsPerBar, 2).toStdString() + " beats per bar.");
    for (bool strong : {true, false}) {
        if (static_cast<int>(out.candidates.size()) >= std::min(2, in.maxResults)) break;
        auto c = buildVariant(in, p, strong, target);
        if (c.edits.size() > in.editCeiling) {
            out.refusal = "This variant needs " + std::to_string(c.edits.size()) + " note changes; a review holds at most 32. Select a shorter passage."; return out;
        }
        const bool same = !out.candidates.empty() && juce::JSON::toString(out.candidates[0].edits) == juce::JSON::toString(c.edits);
        if (!in.keepIdentityCandidates && (c.edits.isEmpty() || same)) { out.unsupported.push_back(c.strategy + " made no change, or the same change as option A; omitted."); continue; }
        c.id = std::string(1, static_cast<char>('A' + out.candidates.size()));
        out.candidates.push_back(std::move(c));
    }
    if (out.candidates.empty()) out.refusal = "No rhythmic variant differs from the original with these settings.";
    return out;
}

} // namespace MusiqueBox
