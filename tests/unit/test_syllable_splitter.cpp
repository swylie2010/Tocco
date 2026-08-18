#include <catch2/catch_test_macros.hpp>
#include "state/SyllableSplitter.h"

using namespace tocco;

TEST_CASE("SyllableSplitter - Explicit hyphens override rule-based splits", "[lyrics]") {
    std::string text = "glo-ri-a in ex-cel-sis";
    auto res = SyllableSplitter::splitTextToSyllables(text);
    
    REQUIRE(res.size() == 7);
    REQUIRE(res[0] == "glo");
    REQUIRE(res[1] == "ri");
    REQUIRE(res[2] == "a");
    REQUIRE(res[3] == "in");
    REQUIRE(res[4] == "ex");
    REQUIRE(res[5] == "cel");
    REQUIRE(res[6] == "sis");
}

TEST_CASE("SyllableSplitter - Rule-based splits for unhyphenated text", "[lyrics]") {
    std::string text = "letter newborn";
    auto res = SyllableSplitter::splitTextToSyllables(text);
    
    REQUIRE(res.size() >= 2);
    REQUIRE(res[0] == "let");
    REQUIRE(res[1] == "ter");
}

TEST_CASE("SyllableSplitter - Empty input returns empty vector", "[lyrics]") {
    auto res = SyllableSplitter::splitTextToSyllables("");
    REQUIRE(res.empty());
}
