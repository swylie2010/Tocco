/**
 * MusicalOperations — the native "instrument" a person or a connected
 * intelligence plays (F54 stage 1).
 *
 * WHAT IT IS: a small, versioned catalogue of bounded musical moves, and the
 * arithmetic that carries them out. The F54 families:
 *   1. propose_voicings          — 2-3 re-voicings of the passage's chords under
 *                                  register and voice-leading limits;
 *   2. propose_rhythm_variants   — 2 rhythmic variants with an explicit density,
 *                                  pulse grid, swing and protected accents;
 *   3. map_tuning_degrees        — a step sequence mapped through a declared tuning
 *                                  to exact pitch (MIDI key + cents).
 * F55 added apply_style_pack and F76 propose_melody_turns. Every family is
 * registered once, in theory/OperationFamily.h's list (MusicalOperations.cpp).
 *
 * WHAT IT IS NOT: a composer, a critic or a model. It never decides what sounds
 * good; it calculates what a request asks for and reports the facts (checks)
 * beside each option. Hard constraints are the user's own invariants, never a
 * cultural rule. Nothing here changes the song: the output is a list of edits
 * that the F50 proposal path validates and, only on Keep, applies.
 *
 * WHO CALLS IT: agent/MusicalOptions (which gathers the passage from the live
 * song for both the GUI panel and the MCP tools). Pure functions; no files,
 * no threads, no song mutation. Message thread or a test, never audio thread.
 */
#pragma once
#include <juce_core/juce_core.h>
#include <state/StateModels.h>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace MusiqueBox {

struct StylePack;   // packs/StylePack.h -- F55, read-only to every operation

/** Bumped whenever an operation's inputs, outputs or meaning change. */
inline constexpr const char* kMusicalOperationCatalogueVersion = "f76.catalogue.1";   // F76 added propose_melody_turns
inline constexpr int kMaxOperationEdits = 32;      // the F50 review ceiling, kept, not raised
inline constexpr int kMaxPassageNotes = 512;

/** One note of the selected passage, as every operation sees it. */
struct PassageNote {
    std::string noteId, regionId, trackId;
    double regionStart{0.0};   // absolute beat where its region starts
    double regionLength{0.0};
    double start{0.0};         // absolute beat (quarter notes)
    double length{1.0};
    int pitch{60};
    double cents{0.0};
    float velocity{0.8f};
    bool editable{true};       // false: its track's role or position puts it out of reach
    bool preserved{false};     // named by the caller as must-not-change
};

/** F55: a selected MIDI region, so a recipe can place notes where none were before. */
struct PassageRegion {
    std::string id, trackId;
    double start{0.0}, length{0.0};   // absolute beats
};

/** Everything an operation is allowed to read. Built by agent/MusicalOptions. */
struct OperationInput {
    std::string operation;
    double startBeat{0.0}, endBeat{0.0};
    std::vector<PassageNote> notes;          // sorted by start, then pitch
    std::vector<PassageRegion> regions;      // F55: the selected MIDI regions the passage touches
    juce::var hardConstraints, preferences;
    std::string intention;
    uint32_t seed{0};
    int maxResults{3};
    double beatsPerBar{4.0};                 // quarter-note beats in one bar at the range start
    int meterNumerator{4}, meterDenominator{4};   // the song's meter at the range start
    std::map<std::string, bool> trackCanPlayCents;
    std::map<std::string, std::string> trackNames;
    std::vector<TuningSystem> songTunings;   // tunings the song already declares
    // F55: a style pack chains the families above inside one recipe. Inside a recipe the
    // F50 32-edit ceiling does not apply (the recipe's result reaches review as one
    // replace_region_notes operation per region), and a voicing equal to the original is a
    // legitimate "no change" step rather than an option to drop.
    int editCeiling{kMaxOperationEdits};
    bool keepIdentityCandidates{false};
    std::map<std::string, std::string> trackRoles;      // track id -> harmony|melody|bass|rhythm|fixed
    const StylePack* stylePack{nullptr};                // apply_style_pack only
    std::map<std::string, std::string> packChoices;     // parameter id -> choice id
};

/** One option: concrete edits plus the facts calculated about them. */
struct OperationCandidate {
    std::string id, label, strategy;
    juce::Array<juce::var> edits;            // F50 operations: command_name + arguments
    std::vector<std::string> changed, fixed; // plain sentences, concrete notes and beats
    juce::var checks;                        // calculated facts (requirements and measures)
    juce::var descriptors;                   // explanatory only; never enforced, never a score
    juce::var generator;                     // F55: what made it (pack id/version/hash...); void otherwise
};

struct OperationOutcome {
    std::vector<OperationCandidate> candidates;
    std::vector<std::string> assumptions, unsupported, requirements;
    std::string refusal;                     // non-empty: refused before any option existed
    explicit operator bool() const { return refusal.empty(); }
};

/** The compact, versioned catalogue (JSON) published to MCP and Help. */
juce::var musicalOperationCatalogue();
/** The same catalogue as plain sentences for the Help surface. */
std::string musicalOperationCatalogueText();
bool isKnownMusicalOperation(const std::string& name);

/** Runs one operation. Refuses by name (invalid, non-finite, unsupported) before producing anything. */
OperationOutcome runMusicalOperation(const OperationInput& input);

/** The three families, exposed for focused tests. Each assumes a validated common input. */
OperationOutcome runVoicingOperation(const OperationInput& input);
OperationOutcome runRhythmOperation(const OperationInput& input);
OperationOutcome runTuningOperation(const OperationInput& input);
/** F55: runs a style pack's alternatives (theory/PackRecipe.cpp). */
OperationOutcome runStylePackOperation(const OperationInput& input);
/** F76: turns one melody line upside down, backwards or both (theory/MelodyTurnOperation.cpp). */
OperationOutcome runMelodyTurnOperation(const OperationInput& input);

} // namespace MusiqueBox
