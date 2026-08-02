/**
 * Trivial check to verify Catch2 compilation and test runner execution.
 */
#include <catch2/catch_test_macros.hpp>

TEST_CASE("Trivial test passes", "[trivial]") {
    REQUIRE(1 + 1 == 2);
}

#include <catch2/catch_session.hpp>
#include <juce_events/juce_events.h>

int main(int argc, char* argv[]) {
    juce::initialiseJuce_GUI();
    int result = Catch::Session().run(argc, argv);
    juce::shutdownJuce_GUI();
    return result;
}
