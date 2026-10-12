/**
 * PackRecipe — F55: runs a style pack's recipe on a passage with Tocco's own
 * operations, and runs a pack's declared demonstration (the validator's part 2).
 *
 * runStylePackOperation (declared in MusicalOperations.h) is the entry point the
 * shared musical-options service uses for `apply_style_pack`. This header adds what
 * the pack store and the tests need beside it. Pure functions: no files, no song.
 */
#pragma once
#include <theory/MusicalOperations.h>
#include <packs/StylePack.h>
#include <string>
#include <vector>

namespace MusiqueBox {

/** One note as a recipe step sees it: absolute beats, no ids. */
struct RecipeNote {
    int pitch{60};
    double start{0.0}, length{1.0}, cents{0.0};
    float velocity{0.8f};
};

/** "pitch@start+length:velocity" lines, sorted, hashed: what a demonstration pins. */
std::string recipeNotesSha256(const std::vector<RecipeNote>& notes);

/** The notes inside one `replace_region_notes` edit list, converted back to absolute beats. */
std::vector<RecipeNote> notesFromReplaceEdits(const juce::Array<juce::var>& edits, const OperationInput& in);

struct PackDemoAlternative {
    std::string alternativeId, error;
    int notes{0};
    std::string notesSha256;
    std::vector<RecipeNote> result;
};

struct PackDemoRun {
    std::vector<PackDemoAlternative> alternatives;
    std::vector<std::string> problems;    // mismatches against demonstration.expected, in sentences
    bool ok() const { return problems.empty(); }
};

/** Builds the operation input a pack's demonstration describes (tracks demo_<role>). */
bool demonstrationInput(const StylePack& pack, OperationInput& out, std::string& error);

/** Runs every alternative with default choices and the pack's seed; compares to `expected`. */
PackDemoRun runPackDemonstration(const StylePack& pack);

} // namespace MusiqueBox
