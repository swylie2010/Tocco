/**
 * OperationFamily — the ONE place a musical operation is registered (F76 stage 2).
 *
 * WHAT IT IS: each family of musical operation (voicings, rhythm, tuning, style
 * pack, turn the tune ...) describes itself once, in one MusicalOperationFamily
 * value: its name, what it is for in plain words, the catalogue entry agents
 * read, the Help paragraph people read, the questions the Explore window asks,
 * how its checks read as sentences, which tracks it may edit, and the function
 * that calculates it.
 *
 * WHY: before F76 a new operation had to be added by hand in seven places
 * (catalogue list, Help text, the known-name check, the dispatcher, the refusal
 * sentence, the MCP tool description and the Explore window). Missing one gave
 * an operation that agents could call and people could not see, or the reverse.
 * Now every surface reads this list, so adding one entry reaches all of them.
 *
 * HOW TO ADD ONE: developer/EXTENDING.md walks through it. In short: write a
 * pure `run` function in its own .cpp under src/theory/, describe it with a
 * MusicalOperationFamily, add that family to registeredFamilies() in
 * MusicalOperations.cpp and the .cpp to TOCCO_CORE_SOURCES in CMakeLists.txt.
 *
 * Message thread or tests only. Nothing here touches the song or the audio thread.
 */
#pragma once
#include <theory/MusicalOperations.h>
#include <string>
#include <vector>

namespace MusiqueBox {

/** One named answer in the Explore window, and the hard_constraints value it stands for.
    A void value means "not declared": the field is left out and the operation's default applies. */
struct OperationChoiceWords {
    std::string words;
    juce::var value;
};

/** One question the Explore window asks; the chosen answer is written to hard_constraints[field]. */
struct OperationQuestion {
    std::string field, question;
    std::vector<OperationChoiceWords> choices;   // the first is selected when the window opens
};

/** How one calculated check reads in the Explore window, e.g. {"rhythm_kept", "Rhythm left exactly as it was"}.
    A true/false check reads "<sentence>: Yes/No"; any other value reads "<sentence>: <value>". */
struct OperationCheckWords {
    std::string key, sentence;
};

struct MusicalOperationFamily {
    std::string name;            // the catalogue/MCP name, e.g. "propose_melody_turns"
    std::string menuLabel;       // Explore window menu, e.g. "Turn the tune (upside down, backwards)"
    std::string purpose;         // one plain sentence under the menu: what it is for
    std::string helpParagraph;   // Help > Musical operations
    juce::var (*catalogueEntry)() = nullptr;
    OperationOutcome (*run)(const OperationInput&) = nullptr;
    // Empty: the Explore window draws its own controls for this family (the four F54/F55
    // families). Non-empty: the window asks exactly these questions, nothing else to wire.
    std::vector<OperationQuestion> questions;
    std::vector<OperationCheckWords> checkWords;
    std::string onlyRole;          // "": any track role but "fixed"; "harmony": harmony-role tracks only
    bool editsDrummerTracks{false};
};

/** Every registered family, in Explore-menu order. The F54/F55 families keep ids 1-4. */
const std::vector<MusicalOperationFamily>& musicalOperationFamilies();
/** The family with this catalogue name, or nullptr. */
const MusicalOperationFamily* findMusicalOperationFamily(const std::string& name);
/** "a, b, c or d": every registered name, for refusals and the MCP description. */
std::string musicalOperationNamesText();

/** F76 example family (theory/MelodyTurnOperation.cpp). */
const MusicalOperationFamily& melodyTurnFamily();

} // namespace MusiqueBox
