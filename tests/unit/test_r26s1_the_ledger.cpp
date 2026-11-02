/*
 * test_r26s1_the_ledger.cpp
 * =============================================================================
 * R26 sitting 1 -- the ledger of round-28 assertions, and the check that reads it.
 *
 * WHY A LEDGER WITH A CHECK. R19 sitting 3 was asked for a closing ledger and
 * produced one sentence that named nothing. Round 28 then found 34 named
 * assertions that could never have passed, under runway cells carrying precise
 * passing counts. The ledger is a table with one row per assertion and exactly
 * two permitted dispositions, and tools/check_ledger.py refuses anything else.
 *
 * WHERE THE EXPECTED VALUES COME FROM. The R26 spec, sitting 1: thirty-eight
 * rows (the review's count, not the ledger's); the two words `built` and
 * `struck`; a fixture containing "All findings closed by name" and no rows is
 * rejected naming the missing rows; a built row names a milestone RUNWAY.md
 * marks complete. And the spec's binding rule -- an assertion is never edited
 * to match the code -- which the check enforces by grepping each assertion's
 * text out of its file.
 *
 * Rule 27: each fixture is a real file under tests/fixtures/ledger/, read by the
 * real check through its real code path, one assertion per fixture, the
 * refusal asserted BY NAME. A green fixture sits beside the red ones.
 * =============================================================================
 */

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdio>
#include <filesystem>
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
    everything it printed, so a test can assert WHICH rule refused -- a gate that
    refuses for the wrong reason will pass the next forgery. */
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

const char* kCheck = "python tools/check_ledger.py";
const char* kFixtures = "tests/fixtures/ledger";

std::string fixture(const char* name, const char* expectRows)
{
    // F76: fixture rows are read against a fixture runway (tests/fixtures/ledger/RUNWAY.md, copying
    // the real status wording), so these cases also run in a public copy that has no RUNWAY.md.
    return std::string(kCheck) + " --ledger " + kFixtures + "/" + name + " --expect-rows " + expectRows
         + " --runway " + kFixtures + "/RUNWAY.md";
}

} // namespace

TEST_CASE("R26 s1: a ledger that is one sentence and no rows is refused, naming the missing rows",
          "[r26][r26_sitting1][gates]")
{
    // THE FORGERY: the exact sentence R19 sitting 3 shipped as its ledger.
    const GateResult result = runGate(fixture("forge_prose_only.md", "38"));

    INFO(result.output);
    CHECK(result.refused());
    CHECK(result.says("0 of 38 rows present; 38 missing"));
}

TEST_CASE("R26 s1: a row with no disposition is an open finding and is refused",
          "[r26][r26_sitting1][gates]")
{
    const GateResult result = runGate(fixture("forge_missing_disposition.md", "2"));

    INFO(result.output);
    CHECK(result.refused());
    CHECK(result.says("row 2"));
    CHECK(result.says("has no disposition"));
}

TEST_CASE("R26 s1: a third disposition is refused by its own name",
          "[r26][r26_sitting1][gates]")
{
    // "Adjusted" is the forbidden move wearing a word. The refusal must name the
    // word, not merely fail: a gate that refuses for the wrong reason will pass
    // the next synonym.
    const GateResult result = runGate(fixture("forge_third_column.md", "2"));

    INFO(result.output);
    CHECK(result.refused());
    CHECK(result.says("'adjusted' is not a disposition"));
}

TEST_CASE("R26 s1: a row built by a milestone RUNWAY.md has struck is refused",
          "[r26][r26_sitting1][gates]")
{
    // F38's runway row begins "STRUCK (round 28)". A ledger row that says F38
    // built it is the round-28 finding restated as its own closure.
    const GateResult result = runGate(fixture("forge_built_by_struck_milestone.md", "2"));

    INFO(result.output);
    CHECK(result.refused());
    CHECK(result.says("built by F38, which RUNWAY.md does not mark complete"));
}

TEST_CASE("R26 s1: an assertion edited to match the code is refused as edited or deleted",
          "[r26][r26_sitting1][gates]")
{
    // The ledger says `== 4`; the fixture proof file says `== 2`. That one
    // keystroke is invisible in a diff summary and is the move this milestone
    // exists to forbid.
    const GateResult result = runGate(fixture("forge_edited_assertion.md", "2"));

    INFO(result.output);
    CHECK(result.refused());
    CHECK(result.says("row 1"));
    CHECK(result.says("edited or deleted"));
}

TEST_CASE("R26 s1: a well-formed ledger is accepted and says what it accepted",
          "[r26][r26_sitting1][gates]")
{
    // The green fixture. A check that refuses everything is as useless as one
    // that accepts everything, and harder to notice.
    const GateResult result = runGate(fixture("accept_two_rows.md", "2"));

    INFO(result.output);
    CHECK(result.accepted());
    CHECK(result.says("ACCEPTED"));
    CHECK(result.says("2 rows"));
    CHECK(result.says("1 built, 1 struck"));
}

TEST_CASE("R26 s1: the real ledger holds thirty-eight rows, every one built or struck",
          "[r26][r26_sitting1][gates]")
{
    // The deliverable itself, through the same door preflight uses. Thirty-eight
    // is the review's number; the check does not count the ledger to learn it.
    // F76: the real ledger and RUNWAY.md are the maintainer's private records; a public copy has neither.
    if (!std::filesystem::exists("RUNWAY.md"))
        SKIP("public copy: the real round-28 ledger and RUNWAY.md are maintainer records, not published");
    const GateResult result = runGate(kCheck);

    INFO(result.output);
    CHECK(result.accepted());
    CHECK(result.says("38 rows"));
    CHECK(result.says("every assertion still in its file verbatim"));
}
