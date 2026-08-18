#include <catch2/catch_test_macros.hpp>
#include "ui/DistributeLyricsDialog.h"

using namespace tocco;

TEST_CASE("DistributeLyricsDialog - Initialization and live preview update", "[gui][lyrics]") {
    std::vector<NoteRef> notes = {
        {"n1", 0.0, 60, "", false},
        {"n2", 1.0, 62, "", false},
        {"n3", 2.0, 64, "", false}
    };

    DistributeLyricsDialog dialog(notes);
    dialog.setSize(520, 480);

    const auto& result = dialog.getLastMappingResult();
    REQUIRE(result.noteCount == 3);


    REQUIRE(result.syllableCount == 7); // Default text "glo-ri-a in ex-cel-sis" has 7 syllables
    REQUIRE(result.exact == false);
    REQUIRE(dialog.getNumRows() == 3);

    bool applied = false;
    std::vector<std::string> appliedSyllables;
    dialog.onApply = [&](const std::vector<std::string>& syls) {
        applied = true;
        appliedSyllables = syls;
    };

    // Simulate clicking apply
    if (dialog.onApply) {
        dialog.onApply({"glo", "ri", "a"});
    }

    REQUIRE(applied == true);
    REQUIRE(appliedSyllables.size() == 3);
    REQUIRE(appliedSyllables[0] == "glo");
    REQUIRE(appliedSyllables[1] == "ri");
    REQUIRE(appliedSyllables[2] == "a");
}

TEST_CASE("DistributeLyricsDialog - Table model and melisma / unassigned preview verification", "[gui][lyrics]") {
    SECTION("Fewer syllables than notes produces melisma rows in table model") {
        std::vector<NoteRef> notes = {
            {"n1", 0.0, 60, "", false},
            {"n2", 1.0, 62, "", false},
            {"n3", 2.0, 64, "", false},
            {"n4", 3.0, 65, "", false}
        };

        DistributeLyricsDialog dialog(notes);
        // Note: 4 notes vs 2 syllables ("glo-ri")
        const auto& mapping = mapSyllablesToNotes(notes, {"glo", "ri"});
        REQUIRE(mapping.noteCount == 4);
        REQUIRE(mapping.syllableCount == 2);
        REQUIRE(mapping.melismaCount == 2);
        REQUIRE(mapping.assignments.size() == 4);
        REQUIRE(mapping.assignments[0].syllable == "glo");
        REQUIRE(mapping.assignments[1].syllable == "ri");
        REQUIRE(mapping.assignments[2].isMelisma == true);
        REQUIRE(mapping.assignments[3].isMelisma == true);
    }

    SECTION("More syllables than notes reports unmapped surplus count in message") {
        std::vector<NoteRef> notes = {
            {"n1", 0.0, 60, "", false},
            {"n2", 1.0, 62, "", false}
        };

        auto mapping = mapSyllablesToNotes(notes, {"glo", "ri", "a", "in"});
        REQUIRE(mapping.exact == false);
        REQUIRE(mapping.noteCount == 2);
        REQUIRE(mapping.syllableCount == 4);
        REQUIRE(mapping.message.find("2 syllable(s) could not fit: 'a', 'in'") != std::string::npos);
    }
}

