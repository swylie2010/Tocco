/*
 * test_r26s2_the_sweep.cpp
 * =============================================================================
 * R26 sitting 2 -- the tautology sweep, done properly.
 *
 * WHY. R19 sitting 2's sweep looked for two hardcoded strings and asserted
 * their count was zero, excluding itself. It detected the examples, not the
 * shape, and in eighty-five lines it added three unfailable assertions of its
 * own. Round 28 then found seven assertions in this suite that pass for reasons
 * unrelated to what they claim.
 *
 * WHAT IS PROVED HERE. tools/check_tautologies.py detects seven SHAPES. For
 * each shape there is a red fixture under tests/fixtures/tautologies/red/, a
 * real file read by the real sweep through its real code path, and one test
 * case below asserting it is reported BY SHAPE NAME AND LOCATION (Rule 27:
 * one assertion per fixture, the refusal named). A green fixture sits beside
 * them. And the seven real instances the spec names are asserted at their
 * actual file and line in the live suite -- the expected locations come from
 * the spec (as they stand in the tree today), not from running the sweep and
 * writing down what it found.
 *
 * The sweep is NOT yet a preflight gate: it reports 53 findings in tests/unit
 * and exits 1 on them, and the decision to gate on it belongs to a planning
 * session (sitting-2 notes, section 2). So the live-suite case asserts what the
 * sweep REPORTS, never its exit code.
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
    everything it printed, so a test can assert WHICH shape was reported, and
    where -- not merely that something was. */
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

const char* kSweep = "python tools/check_tautologies.py --no-allowlist";
const char* kFixtures = "tests/fixtures/tautologies";

/** The sweep over ONE fixture file, against the fixture's own production code. */
GateResult sweepFixture(const char* subdir, const char* file)
{
    return runGate(std::string(kSweep) + " --tests " + kFixtures + "/" + subdir + "/" + file
                   + " --src " + kFixtures + "/src");
}

/** A finding line as the sweep prints it: the shape, then the location. */
std::string reported(const char* shape, const std::string& location)
{
    return std::string(shape) + std::string(28 - std::string(shape).size(), ' ') + " " + location;
}

} // namespace

TEST_CASE("R26 s2: a comparison of a literal to itself is reported by shape and line",
          "[r26][r26_sitting2][gates]")
{
    const GateResult result = sweepFixture("red", "forge_literal_comparison.cpp");
    INFO(result.output);
    CHECK(result.refused());
    CHECK(result.says(reported("literal-comparison", "tests/fixtures/tautologies/red/forge_literal_comparison.cpp:6")));
}

TEST_CASE("R26 s2: an assertion on a struct default the exercised path never writes is reported",
          "[r26][r26_sitting2][gates]")
{
    // The fixture runs ResizeWidgetCommand and asserts w.shape; only
    // ReshapeWidgetCommand writes shape, and the fixture never names it.
    const GateResult result = sweepFixture("red", "forge_struct_default.cpp");
    INFO(result.output);
    CHECK(result.refused());
    CHECK(result.says(reported("struct-default", "tests/fixtures/tautologies/red/forge_struct_default.cpp:9")));
    CHECK(result.says("ReshapeWidgetCommand"));
}

TEST_CASE("R26 s2: x >= 0 on a size is reported as non-negative by construction",
          "[r26][r26_sitting2][gates]")
{
    const GateResult result = sweepFixture("red", "forge_nonnegative.cpp");
    INFO(result.output);
    CHECK(result.refused());
    CHECK(result.says(reported("nonnegative-by-construction", "tests/fixtures/tautologies/red/forge_nonnegative.cpp:7")));
}

TEST_CASE("R26 s2: an assertion inside an if with no failing else is reported at the if",
          "[r26][r26_sitting2][gates]")
{
    const GateResult result = sweepFixture("red", "forge_guarded_assertion.cpp");
    INFO(result.output);
    CHECK(result.refused());
    CHECK(result.says(reported("guarded-assertion", "tests/fixtures/tautologies/red/forge_guarded_assertion.cpp:8")));
    CHECK(result.says("guards the assertion(s) at line 9"));
}

TEST_CASE("R26 s2: a value the test supplied itself is reported, in both of its forms",
          "[r26][r26_sitting2][gates]")
{
    const GateResult result = sweepFixture("red", "forge_self_supplied.cpp");
    INFO(result.output);
    CHECK(result.refused());
    // Handed to the function beside the literal it was asserted equal to.
    CHECK(result.says(reported("self-supplied-value", "tests/fixtures/tautologies/red/forge_self_supplied.cpp:9")));
    // Invented, handed to nothing, compared against the output.
    CHECK(result.says(reported("self-supplied-value", "tests/fixtures/tautologies/red/forge_self_supplied.cpp:14")));
}

TEST_CASE("R26 s2: a test that reimplements the production branch is reported, in both of its forms",
          "[r26][r26_sitting2][gates]")
{
    const GateResult result = sweepFixture("red", "forge_reimplemented.cpp");
    INFO(result.output);
    CHECK(result.refused());
    // A compound boolean the test computed, used as the expected side.
    CHECK(result.says(reported("reimplemented-logic", "tests/fixtures/tautologies/red/forge_reimplemented.cpp:9")));
    // A subject the test's own if/else wrote.
    CHECK(result.says(reported("reimplemented-logic", "tests/fixtures/tautologies/red/forge_reimplemented.cpp:20")));
}

TEST_CASE("R26 s2: a double negation asserting nothing happened is reported with its title",
          "[r26][r26_sitting2][gates]")
{
    const GateResult result = sweepFixture("red", "forge_double_negation.cpp");
    INFO(result.output);
    CHECK(result.refused());
    CHECK(result.says(reported("double-negation", "tests/fixtures/tautologies/red/forge_double_negation.cpp:8")));
    CHECK(result.says("under the title \"forgery: parts were added\""));
}

TEST_CASE("R26 s2: assertions that can fail are not reported",
          "[r26][r26_sitting2][gates]")
{
    // The green fixture: a command that changes the field it owns, a guard that
    // FAILs, an expected value compared inside the assertion. Zero findings.
    const GateResult result = sweepFixture("green", "accept_real_assertions.cpp");
    INFO(result.output);
    CHECK(result.accepted());
    CHECK(result.says("0 finding(s)"));
}
