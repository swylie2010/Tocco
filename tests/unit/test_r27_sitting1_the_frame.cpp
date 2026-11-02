/*
 * test_r27_sitting1_the_frame.cpp
 * =============================================================================
 * R27 sitting 1 -- nothing large lives on the stack.
 *
 * On 2026-09-02 the Release unit-test binary registered 595 cases and ran 286.
 * One TEST_CASE had an AudioEngine in each of two SECTIONs; MSVC gave each its
 * own slot in the one function frame, the frame came to 1,136,096 bytes, the
 * main thread's stack is 1,048,576, and the function died on its first
 * instruction. Catch2 printed an ordinary-looking summary and the 309 cases
 * registered behind it never ran.
 *
 * This file holds the three things that stop that happening again:
 *
 *   1. THE SIZES, PRINTED EVERY RUN, AND BOUNDED. The budgets are not there to
 *      freeze the engine. They are there so that the member that pushes it over
 *      is a red test with a number in it, and the session that adds the member
 *      decides on purpose whether to raise the budget or to heap the member.
 *      The budgets live here, in a proof file, so raising one is a visible edit.
 *   2. THE BINARY'S OWN FRAMES. Every function whose frame exceeds a page
 *      announces its size in its prologue (mov eax, N / call __chkstk / sub
 *      rsp, rax). tools/stack_frame_sweep.py reads them straight out of the
 *      image -- this executable's own image -- and refuses any frame the stack
 *      cannot hold. That is the fault of 2026-09-02 measured directly rather
 *      than inferred.
 *   3. THE GATE AND ITS FORGERIES (Rule 27). The red fixtures under
 *      tests/fixtures/stack_objects/before/ are the two real files VERBATIM as
 *      they stood before this sitting -- the one that killed the suite, and the
 *      one with twenty-five stack MainComponents. Each is read by
 *      tools/check_stack_objects.py through its real code path, one assertion
 *      per fixture, the refusal named.
 *
 * Cost (Rule 28): constructs one AudioEngine, on the heap, and calls nothing on
 * it but getBpm(). Runs four short python processes and scans this executable's
 * own bytes. It opens no project, renders no audio, and constructs no
 * MainComponent. Measured at well under five seconds; the suite duration before
 * and after this file is in the sitting notes.
 * =============================================================================
 */

#include <catch2/catch_test_macros.hpp>

#include <engine/AudioEngine.h>
#include <ui/MainComponent.h>
#include <juce_core/juce_core.h>

#include <array>
#include <cstdio>
#include <stdexcept>
#include <string>

#include "TestFixtures.h"

using namespace MusiqueBox;

namespace {

/** The main thread's stack, as the linker reserves it for the SHIPPED program.
    unit_tests links with /STACK:8388608 as headroom while the near-miss frames
    are still large, but the budget below is judged against the stack Tocco.exe
    actually runs on -- a test that only fits because the test binary was given
    eight megabytes is a test that has not been fixed. */
constexpr std::size_t kDefaultStackReserveBytes = 1048576;

/** Measured 2026-09-02 by running this test and reading the line it prints --
    sizeof(AudioEngine) = 564,960 and sizeof(MainComponent) = 40,632 -- each
    rounded up to the next 64 KB. Raising either of these is a decision, not a
    formality: see the decision of record in the R27 spec, §4. If the budget is
    raised twice in a row, the growth is the problem and the engine needs its own
    sitting.
    2026-10-20 (F69): TrackDsp replaced its single shared built-in effect instance
    with 8 independent SlotDsp slots per strip across 32 tracks + Master (so
    effects run in true slot order and two EQs/compressors on one strip never
    overwrite each other). Measured sizeof(AudioEngine) = 1,169,296 bytes (Release)
    and 1,181,584 bytes (Debug), rounded up to the next 64 KB (1,245,184 bytes). */
constexpr std::size_t kAudioEngineSizeBudgetBytes = 1245184; // 1216 KB; measured 1,169,296 Release / 1,181,584 Debug (F69 per-slot DSP)
constexpr std::size_t kMainComponentSizeBudgetBytes = 65536; //  64 KB; measured  40,632

struct ToolResult {
    int exitCode = -1;
    std::string output;

    bool accepted() const { return exitCode == 0; }
    bool refused() const { return exitCode != 0; }
    bool says(const std::string& fragment) const { return output.find(fragment) != std::string::npos; }
};

/** Runs a tool from the repository root and captures its exit code and
    everything it printed, so a test can assert WHICH rule refused, and where. */
ToolResult runTool(const std::string& command)
{
    ToolResult result;
    const std::string redirected = command + " 2>&1";

#if defined(_WIN32)
    FILE* pipe = _popen(redirected.c_str(), "r");
#else
    FILE* pipe = popen(redirected.c_str(), "r");
#endif
    if (pipe == nullptr)
        return result;

    std::array<char, 512> buffer{};
    while (std::fgets(buffer.data(), static_cast<int>(buffer.size()), pipe) != nullptr)
        result.output += buffer.data();

#if defined(_WIN32)
    result.exitCode = _pclose(pipe);
#else
    result.exitCode = pclose(pipe);
#endif
    return result;
}

const char* kCheck = "python tools/check_stack_objects.py";
const char* kFixtures = "tests/fixtures/stack_objects";

ToolResult checkFixture(const char* subdir, const char* file)
{
    return runTool(std::string(kCheck) + " --tests " + kFixtures + "/" + subdir + "/" + file);
}

} // namespace

TEST_CASE("R27 s1: the engine and the main component report their size, and it is bounded",
          "[r27][r27_sitting1][stack]")
{
    const std::size_t engineBytes = sizeof(AudioEngine);
    const std::size_t componentBytes = sizeof(MainComponent);

    // Printed every run, green or red: the number is the point, not the verdict.
    UNSCOPED_INFO("sizeof(AudioEngine)   = " << engineBytes << " bytes ("
                  << (100.0 * static_cast<double>(engineBytes) / kDefaultStackReserveBytes)
                  << "% of a " << kDefaultStackReserveBytes << "-byte stack)");
    UNSCOPED_INFO("sizeof(MainComponent) = " << componentBytes << " bytes ("
                  << (100.0 * static_cast<double>(componentBytes) / kDefaultStackReserveBytes)
                  << "% of a " << kDefaultStackReserveBytes << "-byte stack)");
    std::printf("[R27 s1] sizeof(AudioEngine) = %zu bytes; sizeof(MainComponent) = %zu bytes; "
                "budgets %zu and %zu\n",
                engineBytes, componentBytes,
                kAudioEngineSizeBudgetBytes, kMainComponentSizeBudgetBytes);

    CHECK(engineBytes < kAudioEngineSizeBudgetBytes);
    CHECK(componentBytes < kMainComponentSizeBudgetBytes);

    // Why the budget is not "make it fit": two of these in one frame come to
    // 1,129,920 bytes against a 1,048,576-byte stack, so an engine small enough
    // for a test to put two on the stack would have to lose half its size. That
    // is not the deal. The deal is that no test puts one there at all -- which
    // is what tools/check_stack_objects.py and the sweep below actually prove.
    UNSCOPED_INFO("two of these in one frame = " << (2 * engineBytes) << " bytes against a "
                  << kDefaultStackReserveBytes << "-byte stack");
}

TEST_CASE("R27 s1: the fixture hands back a working engine that is not on the stack",
          "[r27][r27_sitting1][stack]")
{
    auto engineOwner = TestFixtures::makeEngine();
    REQUIRE(engineOwner != nullptr);
    AudioEngine& engine = *engineOwner;
    CHECK(engine.getBpm() > 0.0);
}

TEST_CASE("R27 s1: a log listener does not outlive the scope that installed it, even on a throw",
          "[r27][r27_sitting1][stack]")
{
    // The requirement, in the domain: a test that fails must not damage the tests
    // after it. Three cases installed a global log listener capturing a local
    // string by reference and cleared it on the LAST line -- which a failing
    // REQUIRE skips, because it throws. The listener then wrote into a destroyed
    // local every time anything logged, which is the access violation that
    // stopped the Release suite at case 339 on 2026-09-02, in a different test
    // each run. TestFixtures::ScopedGlobalLogListener cannot be skipped.
    int callsWhileInstalled = 0;
    int callsAfterTheThrow = 0;

    try {
        TestFixtures::ScopedGlobalLogListener guard(
            [&callsWhileInstalled](const std::string&, const std::string&) { ++callsWhileInstalled; });
        writeGlobalAppLog("R27", "inside the scope");
        throw std::runtime_error("what a failing REQUIRE does");
    } catch (const std::runtime_error&) {
        // The listener's captures die here, with the frame that held them.
    }

    // Rebind so the count is observable: if the guard had leaked, the FIRST
    // listener would still be installed and this one would never be called.
    {
        TestFixtures::ScopedGlobalLogListener probe(
            [&callsAfterTheThrow](const std::string&, const std::string&) { ++callsAfterTheThrow; });
        writeGlobalAppLog("R27", "after the throw");
    }

    CHECK(callsWhileInstalled == 1);
    CHECK(callsAfterTheThrow == 1);
}

TEST_CASE("R27 s1: no function in this binary needs more stack than the shipped program has",
          "[r27][r27_sitting1][stack]")
{
    // Judged against 1,048,576 -- the stack Tocco.exe runs on -- NOT against this
    // binary's own reserve. unit_tests links with /STACK:8388608, so a frame that
    // only fits because of that headroom would pass a test of its own reserve and
    // still be a defect. The headroom is a margin, not the fix.
    const juce::File self = juce::File::getSpecialLocation(juce::File::currentExecutableFile);
    REQUIRE(self.existsAsFile());

    const ToolResult result = runTool("python tools/stack_frame_sweep.py \""
                                      + self.getFullPathName().toStdString()
                                      + "\" --limit-bytes "
                                      + std::to_string(kDefaultStackReserveBytes));
    UNSCOPED_INFO(result.output);
    CHECK(result.accepted());
    CHECK(result.says("stack_frame_sweep: ACCEPTED"));
}

TEST_CASE("R27 s1: the file that killed the suite is refused, naming the type, file and line",
          "[r27][r27_sitting1][gates]")
{
    // tests/unit/test_stretch_f3b.cpp verbatim as it stood: the TEST_CASE at
    // line 41 with an AudioEngine in each of two SECTIONs, whose one frame came
    // to 1,136,096 bytes on a 1,048,576-byte stack.
    const ToolResult result = checkFixture("before", "test_stretch_f3b.cpp");
    INFO(result.output);
    CHECK(result.refused());
    CHECK(result.says("AudioEngine on the stack at "
                      "tests/fixtures/stack_objects/before/test_stretch_f3b.cpp:56"));
}

TEST_CASE("R27 s1: a stack MainComponent is refused, naming the type, file and line",
          "[r27][r27_sitting1][gates]")
{
    // tests/unit/test_layout_geometry.cpp verbatim: twenty-five stack
    // MainComponents, each on top of a stack AudioEngine in the same frame.
    const ToolResult result = checkFixture("before", "test_layout_geometry.cpp");
    INFO(result.output);
    CHECK(result.refused());
    CHECK(result.says("MainComponent on the stack at "
                      "tests/fixtures/stack_objects/before/test_layout_geometry.cpp:61"));
}

TEST_CASE("R27 s1: a namespace-qualified stack engine is refused, naming type, file and line",
          "[r27][r27_sitting1][gates]")
{
    // The spelling the first version of the check could not see. Twenty-eight
    // sites wrote `MusiqueBox::AudioEngine engine;`, and the whole migration ran
    // past every one of them -- including this file's 1,147,008-byte frame, the
    // largest in the binary, which the sweep then found still sitting there. A
    // gate that only sees one spelling of the thing it forbids is not a gate.
    const ToolResult result = checkFixture("before", "test_level_meters.cpp");
    INFO(result.output);
    CHECK(result.refused());
    CHECK(result.says("AudioEngine on the stack at "
                      "tests/fixtures/stack_objects/before/test_level_meters.cpp:10"));
}

TEST_CASE("R27 s1: the heaped form, with a reference and a pointer beside it, is accepted",
          "[r27][r27_sitting1][gates]")
{
    const ToolResult result = checkFixture("green", "accept_heaped_engine.cpp");
    INFO(result.output);
    CHECK(result.accepted());
    CHECK(result.says("ACCEPTED 1 file(s)"));
}

TEST_CASE("R27 s1: the live tests declare no AudioEngine or MainComponent at block scope",
          "[r27][r27_sitting1][gates]")
{
    // The whole of tests/, this file included, through the same door preflight uses.
    const ToolResult result = runTool(kCheck);
    INFO(result.output);
    CHECK(result.accepted());
    CHECK(result.says("no AudioEngine or MainComponent is declared at block scope"));
}
