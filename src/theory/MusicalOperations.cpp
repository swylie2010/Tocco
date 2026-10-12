/**
 * MusicalOperations.cpp — the versioned catalogue and the one dispatcher.
 * The three families live in VoicingOperation.cpp, RhythmOperation.cpp and
 * TuningOperation.cpp. See MusicalOperations.h for what this module is.
 */
#include <theory/MusicalOperations.h>
#include <theory/MusicalOperationsDetail.h>

namespace MusiqueBox {
using namespace OpDetail;

namespace {
juce::var field(const char* name, const char* meaning) {
    auto row = object(); put(row, "name", name); put(row, "meaning", meaning); return row;
}
juce::var commonInputs() {
    juce::Array<juce::var> rows;
    rows.add(field("source_revision", "song revision from get_selected_musical_context; stale refuses"));
    rows.add(field("selection_revision", "selection revision from the same context; stale refuses"));
    rows.add(field("start_beat/end_beat", "required only when tracks, not regions, are selected"));
    rows.add(field("track_roles", "optional {track_id: harmony|melody|bass|rhythm|fixed}; fixed is never edited"));
    rows.add(field("preserved_note_ids", "notes that must not change"));
    rows.add(field("intention", "the request in words; recorded, never interpreted as a rule"));
    rows.add(field("hard_constraints", "enforced invariants, listed per operation"));
    rows.add(field("preferences", "recorded and returned; never enforced"));
    rows.add(field("seed", "whole number 0..4294967295; same seed + same song = same options"));
    rows.add(field("max_results", "1..3"));
    return rows;
}
juce::var operation(const char* name, const char* purpose, std::initializer_list<juce::var> constraints,
                    const char* results) {
    auto row = object();
    put(row, "name", name); put(row, "version", 1); put(row, "purpose", purpose);
    juce::Array<juce::var> list; for (const auto& c : constraints) list.add(c);
    put(row, "hard_constraints", list); put(row, "results", results);
    return row;
}
juce::var voicingEntry() {
    return operation("propose_voicings",
        "Two or three re-voicings of the chords already in the passage (or a supplied harmony).",
        {field("harmony", "optional chord symbols, one per chord in time order, e.g. [\"C\",\"Am\"]"),
         field("register_low/register_high", "MIDI note limits for every voice; span at most 48"),
         field("max_voice_movement", "largest move of any one voice between neighbouring chords, semitones"),
         field("keep_bass_pitch_class", "default true: the lowest voice keeps its pitch class"),
         field("keep_top_voice", "default false: the highest voice keeps its exact pitch")},
        "strategies close_position, open_position, register_shift; checks: register, total and largest voice movement, harmony kept");
}
juce::var rhythmEntry() {
    return operation("propose_rhythm_variants",
        "Two rhythmic variants of the passage at a declared density, pulse grid and swing.",
        {field("pulse_grid", "required, beats per grid step, 1/32..4 (0.5 = eighth notes)"),
         field("density", "required, onset count after / before, 0.25..2"),
         field("swing", "0..0.49 of a grid step, applied to every second step; default 0"),
         field("protected_note_ids / protect_velocity_at_least", "accents that keep their exact time, pitch and length")},
        "variants strong_pulses and off_pulses; checks: onset count, onset beats, protected accents kept, on grid");
}
juce::var tuningEntry() {
    return operation("map_tuning_degrees",
        "Maps a step sequence through a declared tuning to exact pitch; one option.",
        {field("tuning", "{system:{id,name,period_ratio:[n,d],degree_count,degree_cents?,reference_frequency_hz}} or {builtin:ed3_13|equal_temperament|just_intonation_major|pythagorean, reference_frequency_hz}"),
         field("degrees", "one whole number per editable note in time order, |k| <= 512"),
         field("intervals + start_degree", "alternative to degrees: steps between notes")},
        "checks: expected Hz per note, MIDI key + cents, exact round trip; refuses tracks that cannot play cents");
}
juce::var stylePackEntry() {
    return operation("apply_style_pack",
        "F55: plays an installed style pack's alternatives (each a recipe of Tocco operations) on the passage.",
        {field("pack_id", "required: an installed pack, from list_style_packs"),
         field("parameters", "optional {parameter id: choice id}; unspecified ones use the pack's default"),
         field("track_roles", "common input; which track is the part the pack edits (e.g. harmony) and which it only listens to")},
        "one option per pack alternative (1-3); each is one replace_region_notes edit per region, with the pack's "
        "declared checks, the facts measured, and a generator record (pack id, version, SHA-256, seed, choices)");
}
} // namespace

juce::var musicalOperationCatalogue() {
    auto root = object();
    put(root, "catalogue_version", kMusicalOperationCatalogueVersion);
    put(root, "common_inputs", commonInputs());
    juce::Array<juce::var> ops; ops.add(voicingEntry()); ops.add(rhythmEntry()); ops.add(tuningEntry()); ops.add(stylePackEntry());
    put(root, "operations", ops);
    put(root, "result_shape", "operation, operation_version, result_id, candidates[{candidate_id,label,edits,"
        "changed,fixed,checks,descriptors}], assumptions, unsupported, requirements_enforced, novelty");
    put(root, "novelty", "not assessed: no reference set or method is declared");
    put(root, "limits", "envelope <= 8 KiB; edits per option <= 32 (a style pack's replace_region_notes edit holds up to 512 notes); "
        "page detail with read_musical_option_detail");
    put(root, "keeping", "submit_musical_option turns one option into an F50 proposal: hear Original/Option, then Keep or Reject");
    return root;
}

std::string musicalOperationCatalogueText() {
    return std::string("Musical operations (catalogue ") + kMusicalOperationCatalogueVersion + ")\n\n"
        "Select a passage, then Region menu > Explore musical options. Tocco calculates; you listen and decide.\n\n"
        "1. Voicings - two or three new voicings of the passage's chords. You may fix the lowest and highest "
        "note, the largest move of any voice, the bass pitch class and the top voice.\n\n"
        "2. Rhythm - two variants at a density you choose (0.25 = a quarter of the notes, 2 = twice as many), "
        "on a pulse grid you choose, with optional swing. Accents you protect keep their exact time.\n\n"
        "3. Tuning - maps steps (degrees) through a declared tuning, for example 13 equal steps of a 3:1 "
        "period, to exact pitch. Tracks that cannot play between piano keys are refused, never rounded.\n\n"
        "4. Style pack - a musical style written as data by anyone (a 'flava pack'): pick a pack and its "
        "choices; it re-plays the chords part with Tocco's own operations and checks the result. "
        "Options > Style Packs installs, checks and removes packs.\n\n"
        "Every option lists exactly which notes change and which stay fixed, plus calculated checks. "
        "No option is scored as better or 'correct', and none is called novel or common.\n"
        "Options go to Review Musical Options: hear Original and Option, then Keep (one Undo) or Reject.";
}

bool isKnownMusicalOperation(const std::string& name) {
    return name == "propose_voicings" || name == "propose_rhythm_variants" || name == "map_tuning_degrees"
        || name == "apply_style_pack";
}

OperationOutcome runMusicalOperation(const OperationInput& input) {
    OperationOutcome refused;
    if (!isKnownMusicalOperation(input.operation)) {
        refused.refusal = "Unsupported musical operation '" + input.operation
            + "'. Known: propose_voicings, propose_rhythm_variants, map_tuning_degrees, apply_style_pack.";
        return refused;
    }
    if (input.maxResults < 1 || input.maxResults > 3) { refused.refusal = "'max_results' must be 1, 2 or 3."; return refused; }
    if (!std::isfinite(input.startBeat) || !std::isfinite(input.endBeat) || input.startBeat < 0.0
        || input.endBeat <= input.startBeat) {
        refused.refusal = "The passage needs a finite beat range with end after start."; return refused;
    }
    if (input.hardConstraints.isVoid() == false && !input.hardConstraints.isObject()) {
        refused.refusal = "'hard_constraints' must be an object."; return refused;
    }
    if (input.operation == "propose_voicings") return runVoicingOperation(input);
    if (input.operation == "propose_rhythm_variants") return runRhythmOperation(input);
    if (input.operation == "apply_style_pack") return runStylePackOperation(input);
    return runTuningOperation(input);
}

} // namespace MusiqueBox
