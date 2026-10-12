/*
 * test_r26s3_tests_that_touch_the_program.cpp
 * =============================================================================
 * R26 sitting 3 -- tests that touch the program.
 *
 * Three structural rules, one check (tools/check_proof_files.py), run by
 * preflight on every build and test:
 *   1. a proof file invokes at least one production symbol -- a call or a
 *      construction, not a header it includes;
 *   2. no test #includes a .cpp file;
 *   3. no test hardcodes an absolute path.
 *
 * The red fixtures under tests/fixtures/proof_files/before/ are the four real
 * files VERBATIM as they stood before this sitting -- the file that ran six
 * python scripts and called nothing in src/, the file that compiled all of
 * McpServer.cpp into the test binary, and the two F29 files with this
 * machine's paths typed into them. Each is read by the real check through its
 * real code path, one assertion per fixture, the refusal named (Rule 27). A
 * green fixture sits beside them, and the live suite after the fixes is the
 * other green case.
 * =============================================================================
 */

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdio>
#include <string>

namespace {

struct GateResult {
    int exitCode = -1;
    std::string output;

    bool accepted() const { return exitCode == 0; }
    bool refused() const { return exitCode != 0; }
    bool says(const std::string& fragment) const { return output.find(fragment) != std::string::npos; }
};

/** Runs a gate command from the repository root and captures its exit code and
    everything it printed, so a test can assert WHICH rule refused, and where. */
GateResult runGate(const std::string& command)
{
    GateResult result;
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

const char* kCheck = "python tools/check_proof_files.py";
const char* kFixtures = "tests/fixtures/proof_files";

GateResult checkFixture(const char* subdir, const char* file)
{
    return runGate(std::string(kCheck) + " --tests " + kFixtures + "/" + subdir + "/" + file);
}

} // namespace

TEST_CASE("R26 s3: a proof file that calls nothing in src/ is refused, naming the file",
          "[r26][r26_sitting3][gates]")
{
    // test_f30_gates.cpp as it stood: six std::system("python ...") calls and
    // nothing else -- the whole test evidence for a milestone about C++ reachability.
    const GateResult result = checkFixture("before", "test_f30_gates.cpp");
    INFO(result.output);
    CHECK(result.refused());
    CHECK(result.says("test_f30_gates.cpp: invokes no production symbol"));
}

TEST_CASE("R26 s3: a test that includes a .cpp file is refused, naming the file and line",
          "[r26][r26_sitting3][gates]")
{
    const GateResult result = checkFixture("before", "test_r19_sitting3_residue.cpp");
    INFO(result.output);
    CHECK(result.refused());
    CHECK(result.says("test_r19_sitting3_residue.cpp:13: includes a .cpp file (agent/McpServer.cpp)"));
}

TEST_CASE("R26 s3: an absolute path in a test is refused, naming the file and line (F29 s1)",
          "[r26][r26_sitting3][gates]")
{
    const GateResult result = checkFixture("before", "test_f29_sitting1_ears_that_hear_in_tune.cpp");
    INFO(result.output);
    CHECK(result.refused());
    CHECK(result.says("test_f29_sitting1_ears_that_hear_in_tune.cpp:73: hardcodes an absolute path"));
}

TEST_CASE("R26 s3: an absolute path inside a vacuous if is refused, naming the file and line (F29 s3)",
          "[r26][r26_sitting3][gates]")
{
    // The spec cites this as :68; the file had grown above it by the time of
    // this sitting, and the fixture is the file as it actually stood.
    const GateResult result = checkFixture("before", "test_f29_sitting3_ears_that_hear_in_tune.cpp");
    INFO(result.output);
    CHECK(result.refused());
    CHECK(result.says("test_f29_sitting3_ears_that_hear_in_tune.cpp:77: hardcodes an absolute path"));
}

TEST_CASE("R26 s3: a proof file that constructs a production type and resolves from the root is accepted",
          "[r26][r26_sitting3][gates]")
{
    const GateResult result = checkFixture("green", "accept_touches_the_program.cpp");
    INFO(result.output);
    CHECK(result.accepted());
    CHECK(result.says("ACCEPTED 1 file(s)"));
}

TEST_CASE("R26 s3: the live suite calls something in src/, includes no .cpp, and hardcodes no absolute path",
          "[r26][r26_sitting3][gates]")
{
    // The whole of tests/unit, this file included, through the same door
    // preflight uses.
    const GateResult result = runGate(kCheck);
    INFO(result.output);
    CHECK(result.accepted());
    // The sentence gained "(or declares nothing but hidden cases)" in R27 sitting 3,
    // when rule 1 got its one exemption. Pinned whole rather than shortened: the point
    // of pinning it is that the gate cannot quietly change what it says it checked.
    CHECK(result.says("every one calls something in src/ (or declares nothing but hidden cases), "
                      "includes no .cpp, and hardcodes no absolute path"));
}
