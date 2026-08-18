#include <catch2/catch_test_macros.hpp>
#include "state/LyricMapper.h"

using namespace tocco;

TEST_CASE("LyricMapper - Exact match mapping", "[lyrics]") {
    std::vector<NoteRef> notes = {
        {"n1", 0.0, 60, "", false},
        {"n2", 1.0, 62, "", false},
        {"n3", 2.0, 64, "", false}
    };
    std::vector<std::string> syllables = {"glo", "ri", "a"};

    auto res = mapSyllablesToNotes(notes, syllables);
    REQUIRE(res.exact == true);
    REQUIRE(res.syllableCount == 3);
    REQUIRE(res.noteCount == 3);
    REQUIRE(res.melismaCount == 0);
    REQUIRE(res.assignments.size() == 3);

    REQUIRE(res.assignments[0].noteId == "n1");
    REQUIRE(res.assignments[0].syllable == "glo");
    REQUIRE(res.assignments[0].isMelisma == false);

    REQUIRE(res.assignments[1].noteId == "n2");
    REQUIRE(res.assignments[1].syllable == "ri");
    REQUIRE(res.assignments[1].isMelisma == false);

    REQUIRE(res.assignments[2].noteId == "n3");
    REQUIRE(res.assignments[2].syllable == "a");
    REQUIRE(res.assignments[2].isMelisma == false);
}

TEST_CASE("LyricMapper - Fewer syllables (melisma marks)", "[lyrics]") {
    std::vector<NoteRef> notes = {
        {"n1", 0.0, 60, "", false},
        {"n2", 1.0, 62, "", false},
        {"n3", 2.0, 64, "", false},
        {"n4", 3.0, 65, "", false}
    };
    std::vector<std::string> syllables = {"glo", "ri", "a"};

    auto res = mapSyllablesToNotes(notes, syllables);
    REQUIRE(res.exact == true);
    REQUIRE(res.syllableCount == 3);
    REQUIRE(res.noteCount == 4);
    REQUIRE(res.melismaCount == 1);
    REQUIRE(res.assignments.size() == 4);

    REQUIRE(res.assignments[3].noteId == "n4");
    REQUIRE(res.assignments[3].syllable == "");
    REQUIRE(res.assignments[3].isMelisma == true);
}

TEST_CASE("LyricMapper - More syllables than notes (structured error)", "[lyrics]") {
    std::vector<NoteRef> notes = {
        {"n1", 0.0, 60, "", false},
        {"n2", 1.0, 62, "", false}
    };
    std::vector<std::string> syllables = {"glo", "ri", "a", "in"};

    auto res = mapSyllablesToNotes(notes, syllables);
    REQUIRE(res.exact == false);
    REQUIRE(res.syllableCount == 4);
    REQUIRE(res.noteCount == 2);
    REQUIRE(res.message.find("2 syllable(s) could not fit: 'a', 'in'") != std::string::npos);
}

TEST_CASE("LyricMapper - Empty text / empty region", "[lyrics]") {
    std::vector<NoteRef> notes = {{"n1", 0.0, 60, "", false}};
    std::vector<std::string> emptySyllables;
    std::vector<NoteRef> emptyNotes;

    auto res1 = mapSyllablesToNotes(notes, emptySyllables);
    REQUIRE(res1.exact == false);
    REQUIRE(res1.message == "Cannot map lyrics: syllable list is empty.");

    auto res2 = mapSyllablesToNotes(emptyNotes, {"glo"});
    REQUIRE(res2.exact == false);
    REQUIRE(res2.message == "Cannot map lyrics: region contains no notes.");
}

TEST_CASE("LyricMapper - Simultaneous onset chord tie-breaking determinism", "[lyrics]") {
    // Unsorted chord notes on beat 0.0
    std::vector<NoteRef> notes = {
        {"n_top", 0.0, 67, "", false},
        {"n_bottom", 0.0, 60, "", false},
        {"n_mid", 0.0, 64, "", false}
    };
    std::vector<std::string> syllables = {"do", "mi", "sol"};

    auto res1 = mapSyllablesToNotes(notes, syllables);
    auto res2 = mapSyllablesToNotes(notes, syllables);

    REQUIRE(res1.assignments.size() == 3);
    REQUIRE(res1.assignments[0].noteId == "n_bottom");
    REQUIRE(res1.assignments[0].syllable == "do");
    REQUIRE(res1.assignments[1].noteId == "n_mid");
    REQUIRE(res1.assignments[1].syllable == "mi");
    REQUIRE(res1.assignments[2].noteId == "n_top");
    REQUIRE(res1.assignments[2].syllable == "sol");

    // Deterministic check
    REQUIRE(res1.assignments[0].noteId == res2.assignments[0].noteId);
    REQUIRE(res1.assignments[1].noteId == res2.assignments[1].noteId);
    REQUIRE(res1.assignments[2].noteId == res2.assignments[2].noteId);
}

TEST_CASE("LyricMapper - Hyphenated text parsing", "[lyrics]") {
    std::string text = "glo-ri-a in ex-cel-sis";
    auto syllables = parseHyphenatedSyllables(text);

    REQUIRE(syllables.size() == 7);
    REQUIRE(syllables[0] == "glo");
    REQUIRE(syllables[1] == "ri");
    REQUIRE(syllables[2] == "a");
    REQUIRE(syllables[3] == "in");
    REQUIRE(syllables[4] == "ex");
    REQUIRE(syllables[5] == "cel");
    REQUIRE(syllables[6] == "sis");
}
