/**
 * F30 gate mechanics — amended by R24 sitting 4.
 *
 * WHAT THIS FILE USED TO BE
 * -------------------------
 * Six `std::system("python tools/check_*.py")` calls, each followed by
 * `REQUIRE(rc == 0)`, and not one assertion that a gate rejects anything. Round 28
 * named it as the whole of F30's test evidence, and it is the reason a milestone
 * whose headline deliverable was never written could be marked verified: a gate you
 * have only ever seen pass is indistinguishable from `exit(0)`.
 *
 * The refusals now live in test_r24_gate_forgeries.cpp — ten forgeries on disk,
 * each refused by name — and Rule 27-A lives in test_r24_sitting3_rule27a.cpp.
 * What is left here is the other half, which is still worth asserting: the gates
 * are green on this tree, right now. Both halves are needed. Neither is enough.
 *
 * ONE ASSERTION WAS REMOVED RATHER THAN FIXED
 * -------------------------------------------
 * `REQUIRE(std::system("python tools/check_countersign.py HEAD") == 0)` asserted
 * that HEAD is countersigned. HEAD is essentially never countersigned: a
 * countersignature is granted by a review of a finished milestone, so this asserted
 * something that is false for every commit in the middle of every milestone, and it
 * has been red for as long as anyone has actually run the suite.
 *
 * What replaces it is `--self-check`, which asks the question that IS true on every
 * commit: does the Rule 20 gate still refuse a forged signature? The authorisation
 * question is asked by tools/tag.ps1 at the moment a tag is created, which is the
 * moment it means something.
 */

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <string>

namespace {

int runGate(const std::string& command)
{
    return std::system(command.c_str());
}

} // namespace

TEST_CASE("F30/R24: the runway gate is green on this tree", "[f30_sitting1]")
{
    SECTION("its own synthetic fixtures still fail the way they are meant to")
    {
        REQUIRE(runGate("python tools/check_landed.py --self-test") == 0);
    }

    SECTION("every completed runway row passes")
    {
        REQUIRE(runGate("python tools/check_landed.py") == 0);
    }
}

TEST_CASE("F30/R24: the proof and Rule 20 gates are green on this tree", "[f30_sitting2]")
{
    SECTION("the proof gate still refuses a claim with nothing behind it")
    {
        // NOT `check_proof.py` with no arguments. That checks the NEWEST notes
        // file, which is the notes file of the milestone currently being written
        // — and a milestone's proof section cannot be complete until its proof
        // run has happened, which is after the suite it is part of. Asserting it
        // here asserts that nobody is working, and turns every in-progress
        // milestone into a red suite. Same structural error as the assertion two
        // blocks down that HEAD is countersigned.
        //
        // Rule 19 is enforced where it can be true: preflight reports it on every
        // build, and tools/tag.ps1 refuses to create a tag while it is red. What
        // is asserted here is that the gate still says no when it should.
        REQUIRE(runGate("python tools/check_proof.py "
                        "tests/fixtures/gates/proof/forge_notes_no_citations.md") != 0);
        REQUIRE(runGate("python tools/check_proof.py "
                        "tests/fixtures/gates/proof/forge_notes_cited_log_missing.md") != 0);
    }

    SECTION("the Rule 20 gate still refuses a self-declared author")
    {
        // Not "HEAD is countersigned" — see the file header for why that assertion
        // was removed rather than repaired.
        REQUIRE(runGate("python tools/check_countersign.py --self-check") == 0);
    }
}

TEST_CASE("F30/R24: the asset and deadline gates are green on this tree", "[f30_sitting3]")
{
    SECTION("shipped assets do not contradict their metadata")
    {
        REQUIRE(runGate("python tools/check_assets.py") == 0);
    }

    SECTION("nothing in the tree waits forever")
    {
        REQUIRE(runGate("python tools/check_deadlines.py") == 0);
    }

    SECTION("no landed milestone claims a door that does not exist")
    {
        // Rule 27-A's free half. The rebuild half is exercised deliberately; see
        // tools/check_doors.py --help for the measurement that decided that.
        REQUIRE(runGate("python tools/check_doors.py --strict") == 0);
    }
}
