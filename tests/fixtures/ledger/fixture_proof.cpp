// Fixture proof file for tests/unit/test_r26s1_the_ledger.cpp. Never compiled.
// The two assertions below are what the fixture ledgers point at; the forgery
// forge_edited_assertion.md names a third that is not here.
#include <catch2/catch_test_macros.hpp>

TEST_CASE("fixture: two assertions the ledger can name", "[fixture]") {
    int masterInserts = 2;
    REQUIRE(masterInserts == 2);
    REQUIRE_FALSE(masterInserts == 3);
}
