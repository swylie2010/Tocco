/**
 * test_runner.cpp -- the Catch2 runner's main, and one smoke assertion.
 *
 * This file was test_trivial.cpp until R26 sitting 3. Its only assertion was
 * `1 + 1 == 2` -- a comparison of literals that could never fail (the sweep's
 * first shape) in a file that called nothing in src/ (the proof-file check's
 * first rule). What the file actually provides is main(): JUCE brought up
 * around the Catch2 session so tests that need a message manager have one.
 *
 * The smoke assertion now asks the program its version. If the runner runs and
 * the answer is empty, the test binary is linked against the wrong thing.
 */
#define CATCH_CONFIG_RUNNER
#include <catch2/catch_test_macros.hpp>
#include <common/Version.h>
#include <common/AppPaths.h>
#include <state/GeneratedAudioCleanup.h>

TEST_CASE("The runner runs, and the program it runs is Tocco", "[runner]") {
    REQUIRE_FALSE(MusiqueBox::getVersion().empty());
}

#include <catch2/catch_session.hpp>
#include <juce_events/juce_events.h>
#include <iostream>
#include "TestFixtures.h"
#include <common/LoaderErrorMode.h>
#if defined(_WIN32) && defined(_DEBUG)
#include <crtdbg.h>
#endif

int main(int argc, char* argv[]) {
    MusiqueBox::suppressLoaderErrorBoxes(); // F72: a bad plugin file must fail, not wait for a click
    MusiqueBox::configureIsolatedTestDataRoot("unit-tests");
    std::string dataRootError;
    if (!MusiqueBox::ensureToccoApplicationDataDirectory(dataRootError)) {
        std::cerr << "TEST ENVIRONMENT REFUSED: " << dataRootError << std::endl;
        return 3;
    }
#if defined(_WIN32) && defined(_DEBUG)
    int flags = _CrtSetDbgFlag(_CRTDBG_REPORT_FLAG);
    flags &= ~_CRTDBG_LEAK_CHECK_DF;
    _CrtSetDbgFlag(flags);
#endif
    juce::initialiseJuce_GUI();

    // R27 sitting 2b. The suite must not leave Sowily's saved loops folder
    // changed. Per-test guards cover the tests that call setLoopsFolder on
    // purpose, but they are not enough on their own: LoopBrowserPanel resolves a
    // default folder when it becomes visible and then PERSISTS it, so any GUI
    // test that sizes a MainComponent rewrites the setting without naming it.
    // One guard around the whole session catches every route, including routes
    // added later by tests nobody has written yet.
    int result;
    {
        MusiqueBox::TestFixtures::ScopedSavedLoopsFolder restoreLoopsFolderForWholeSuite;
        // 2026-10-18. Opening a song tidies its generated audio into the Recycle Bin. A test that
        // opens a song must never put Sowily's files there, so for the whole run every move is
        // refused (the file stays put); a test that checks a move installs its own stand-in.
        MusiqueBox::ScopedRecycleBinForTests noRealRecycleBinForWholeSuite([](const juce::File&) { return false; });
        result = Catch::Session().run(argc, argv);
    }

    juce::shutdownJuce_GUI();
    return result;
}
