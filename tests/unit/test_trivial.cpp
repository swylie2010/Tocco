/**
 * Trivial check to verify Catch2 compilation and test runner execution.
 */
#define CATCH_CONFIG_RUNNER
#include <catch2/catch_test_macros.hpp>

TEST_CASE("Trivial test passes", "[trivial]") {
    REQUIRE(1 + 1 == 2);
}

#include <catch2/catch_session.hpp>
#include <juce_events/juce_events.h>
#if defined(_WIN32) && defined(_DEBUG)
#include <crtdbg.h>
#endif

int main(int argc, char* argv[]) {
#if defined(_WIN32) && defined(_DEBUG)
    int flags = _CrtSetDbgFlag(_CRTDBG_REPORT_FLAG);
    flags &= ~_CRTDBG_LEAK_CHECK_DF;
    _CrtSetDbgFlag(flags);
#endif
    juce::initialiseJuce_GUI();
    int result = Catch::Session().run(argc, argv);
    juce::shutdownJuce_GUI();
    return result;
}
