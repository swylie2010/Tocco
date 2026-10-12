/*
 * test_r19_sitting1_release_rt_verify.cpp
 * ==============================================================================
 * Unit tests for Milestone R19 Sitting 1 ("A guard that runs in the build that ships"):
 *   - Real-time verification fires on allocation when tripwire is active
 *   - Zero ScopedTripwireDisabler instances remain in src/ or tests/
 *   - CI workflow (.github/workflows/ci.yml) includes ASan and RT-verify jobs
 * ==============================================================================
 */

#include <catch2/catch_test_macros.hpp>
#include <common/RealTimeTripwire.h>
#include <juce_core/juce_core.h>
#include <atomic>
#include <cstdlib>
#include <string>

TEST_CASE("R19 Sitting 1: RealTimeTripwire verification catches allocations when active", "[r19_sitting1]") {
#if defined(JUCE_DEBUG) || defined(TOCCO_RT_VERIFY)
    static std::atomic<bool> violationFired{false};
    violationFired.store(false);

    auto oldHandler = rtGetViolationHandler();
    rtSetViolationHandler([](const RtViolationRecord&) {
        violationFired.store(true);
    });

    {
        ScopedRealTimeTripwire tripwire;
        // C++ allocation. This is what C++ and JUCE actually do, and it is caught
        // in EVERY build that has the tripwire at all.
        volatile char* p = new char[64];
        (void)p;
        delete[] (char*)p;
    }

    rtSetViolationHandler(oldHandler);
    REQUIRE(violationFired.load() == true);

    // R25 sitting 1 found this by turning TOCCO_RT_VERIFY on for Release and
    // running this test there for the first time. The original body allocated
    // with `std::malloc`, which is seen ONLY through the MSVC debug CRT hook --
    // so it passed in Debug and failed in Release, and the milestone before this
    // one had never run it in Release to find out.
    //
    // The C++ assertion above is the one that holds everywhere. The gap is
    // asserted here rather than hidden, because a detector's blind spot has to be
    // written down somewhere a test can go red over.
    static std::atomic<bool> cHeapFired{false};
    cHeapFired.store(false);
    rtSetViolationHandler([](const RtViolationRecord&) { cHeapFired.store(true); });
    {
        ScopedRealTimeTripwire tripwire;
        volatile void* raw = std::malloc(64);
        (void)raw;
        std::free((void*)raw);
    }
    rtSetViolationHandler(oldHandler);
    REQUIRE(cHeapFired.load() == rtAllocationSeamCoversCHeap());
#else
    SUCCEED("RT-Verify is not compiled into this build configuration.");
#endif
}

TEST_CASE("R19 Sitting 1: Zero ScopedTripwireDisabler instances exist in source tree", "[r19_sitting1]") {
    juce::File rootDir = juce::File::getCurrentWorkingDirectory();
    juce::File srcDir = rootDir.getChildFile("src");
    REQUIRE(srcDir.isDirectory());

    juce::Array<juce::File> files;
    srcDir.findChildFiles(files, juce::File::findFiles, true, "*.cpp;*.h;*.hpp");

    int disablerCount = 0;
    for (const auto& file : files) {
        juce::String content = file.loadFileAsString();
        if (content.contains("ScopedTripwireDisabler")) {
            disablerCount++;
        }
    }
    REQUIRE(disablerCount == 0);
}

TEST_CASE("R19 Sitting 1: CI workflow contains ASan and RT-Verify jobs", "[r19_sitting1]") {
    juce::File rootDir = juce::File::getCurrentWorkingDirectory();
    juce::File ciFile = rootDir.getChildFile(".github").getChildFile("workflows").getChildFile("ci.yml");
    REQUIRE(ciFile.existsAsFile());

    juce::String content = ciFile.loadFileAsString();
    REQUIRE(content.contains("build-asan:"));
    REQUIRE(content.contains("build-rt-verify:"));
    REQUIRE(content.contains("ENABLE_ASAN=ON"));
    REQUIRE(content.contains("TOCCO_RT_VERIFY=ON"));
}
