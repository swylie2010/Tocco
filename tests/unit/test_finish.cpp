/**
 * test_finish.cpp — unit tests for the Metal UI Finish palette system.
 *
 * Verifies the five handoff palettes are complete and distinct, that the
 * name<->id round-trip used by settings persistence is lossless, and that
 * untrusted (unknown/corrupt) names are rejected instead of mis-parsed.
 * No GUI is created: Finish.h is pure data + colour math.
 */
#include <catch2/catch_test_macros.hpp>
#include <ui/Finish.h>

using namespace MusiqueBox;

TEST_CASE("All five finishes exist with distinct names and palettes", "[finish]") {
    const auto& finishes = allFinishes();
    REQUIRE(finishes.size() == 5);
    for (size_t i = 0; i < finishes.size(); ++i) {
        // A palette with any default-black slot would mean a typo'd row.
        REQUIRE(juce::String(finishes[i].name).isNotEmpty());
        REQUIRE(finishes[i].a != finishes[i].c);
        for (size_t j = i + 1; j < finishes.size(); ++j) {
            REQUIRE(juce::String(finishes[i].name) != juce::String(finishes[j].name));
            REQUIRE(finishes[i].a != finishes[j].a);
        }
    }
}

TEST_CASE("Finish name round-trips through the settings format", "[finish]") {
    // This is exactly what load/saveFinishSetting do: write finish().name,
    // read it back through finishIdFromName.
    for (size_t i = 0; i < allFinishes().size(); ++i) {
        auto id = static_cast<FinishId>(i);
        auto parsed = finishIdFromName(finishFor(id).name);
        REQUIRE(parsed.has_value());
        REQUIRE(*parsed == id);
    }
    // Parsing tolerates the whitespace a hand-edited file might carry.
    REQUIRE(finishIdFromName("  rose gold \n") == FinishId::RoseGold);
}

TEST_CASE("Unknown finish names are rejected, not guessed", "[finish]") {
    REQUIRE_FALSE(finishIdFromName("").has_value());
    REQUIRE_FALSE(finishIdFromName("Chrome").has_value());
    REQUIRE_FALSE(finishIdFromName("Steel; DROP TABLE").has_value());
}

TEST_CASE("Button derivation keeps the light-over-dark gradient shape", "[finish]") {
    // The metal read depends on stop 0 being the lightest and stop 2 the
    // darkest on light finishes; if a formula edit breaks that, buttons go
    // flat and every finish looks wrong at once.
    for (const auto& f : allFinishes()) {
        if (f.isDark) continue;
        REQUIRE(f.buttonStop(0).getBrightness() > f.buttonStop(2).getBrightness());
        REQUIRE(f.a.getBrightness() > f.c.getBrightness());
    }
}
