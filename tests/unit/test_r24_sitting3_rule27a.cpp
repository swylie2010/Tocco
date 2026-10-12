/**
 * R24 sitting 3 — Rule 27-A, actually.
 *
 * Rule 27-A was F30's headline deliverable and F30 never wrote a line of it.
 * `grep -rn "27-A|rebuild|scratch" tools/*.py` returned nothing.
 *
 * What it asks for is the one reachability question that cannot be answered by
 * reading text: take the door away, rebuild, and see whether the test notices. A
 * test that passes with its door removed is a test that does not test the door.
 *
 * WHY THE FIVE DOORS ARE IN A FIXTURE AND NOT ASSERTED AGAINST THE LIVE TREE
 * --------------------------------------------------------------------------
 * The spec's §3 proof names five entries this check must report by name —
 * "Relink", "Re-enable plugin", "Tap Tempo", "Transpose Project", "Count-in" —
 * as doors that were never installed.
 *
 * By the time this sitting ran, that list was already wrong in both directions.
 * R22 built "Relink" the day after the spec was written, and sitting 4 of this
 * same milestone strikes the other four from their manifests, because §4.6 orders
 * exactly that: an entry naming a door that exists nowhere is struck with a
 * written reason, not repointed at another file.
 *
 * So an assertion against the live tree would have gone red the moment R24 did its
 * own job. A test that says "the project still has this defect" is a test of the
 * census, not of the rule, and it teaches the next session to edit the number.
 *
 * The five names are kept — in a fixture manifest on disk, swept by the real
 * check through the real code path. What is asserted against the live tree is the
 * property that has to hold from now on: no landed milestone claims a door that
 * does not exist.
 */

#include <catch2/catch_test_macros.hpp>

#include <array>
#include <cstdio>
#include <string>

namespace {

std::string runDoorCheck(const std::string& extraArgs = "")
{
    const std::string cmd = "python tools/check_doors.py " + extraArgs + " 2>&1";
    std::string out;
#if defined(_WIN32)
    FILE* pipe = _popen(cmd.c_str(), "r");
#else
    FILE* pipe = popen(cmd.c_str(), "r");
#endif
    if (pipe == nullptr)
        return out;

    std::array<char, 512> buffer{};
    while (std::fgets(buffer.data(), static_cast<int>(buffer.size()), pipe) != nullptr)
        out += buffer.data();

#if defined(_WIN32)
    _pclose(pipe);
#else
    pclose(pipe);
#endif
    return out;
}

bool mentions(const std::string& haystack, const std::string& needle)
{
    return haystack.find(needle) != std::string::npos;
}

const std::string kDoorFixtures = "--manifest-dir tests/fixtures/gates/doors";

} // namespace

TEST_CASE("R24 s3: the check names a door that was never installed", "[r24_sitting3]")
{
    const std::string report = runDoorCheck(kDoorFixtures);
    REQUIRE_FALSE(report.empty());

    SECTION("it names each dead door individually, with the file it was claimed against")
    {
        // Not a count. A count tells a builder that something is wrong; a name
        // tells them which line to open.
        // F32c s3 removed the fifth entry from the fixture -- "Transpose Project"
        // -- because that door got built, and a forgery that has come true is not
        // a forgery. The fixture's README carries the reasoning.
        REQUIRE(mentions(report, "\"Tap Tempo\" -> SetTempoFromTapCommand"));
        REQUIRE(mentions(report, "\"Re-enable plugin\" -> ClearPluginQuarantineCommand"));
        REQUIRE(mentions(report, "\"tempo lane\" -> AddTempoEventCommand"));
    }

    SECTION("it says WHY each one is dead, in the terms of the rule")
    {
        // "is in no line of <file>" is the requirement restated: a manifest entry
        // names a door a person can open, and a string that is in no line of the
        // file is not a door.
        REQUIRE(mentions(report, "is in no line of 'src/ui/MainComponent.cpp'"));
        REQUIRE(mentions(report, "never put in"));
    }

    SECTION("a door that IS installed is not reported dead")
    {
        // "Relink Missing Audio..." is in the fixture beside the five, and R22
        // built it. A check that reports everything is a check nobody reads.
        REQUIRE_FALSE(mentions(report, "\"Relink Missing Audio...\" ->"));
        REQUIRE_FALSE(mentions(report, "\"Count-in\" -> SetCountInCommand"));
        REQUIRE(mentions(report, "sample size 0 of 1 installed door(s)"));
    }
}

TEST_CASE("R24 s3: the sample is stated, not merely taken", "[r24_sitting3]")
{
    const std::string report = runDoorCheck();

    SECTION("every run prints its sample size, its population and its seed")
    {
        // A sample nobody can audit is a sample nobody can trust — including the
        // runs where the size is zero, which must say so rather than stay quiet
        // and let a reader assume rebuilds happened.
        REQUIRE(mentions(report, "DOOR REMOVAL: sample size"));
        REQUIRE(mentions(report, "installed door(s), seeded by HEAD"));
    }

    SECTION("it reads every manifest in the project, not only the rows the runway checks")
    {
        // check_landed.py examines only rows claiming completion. A door claimed
        // by a milestone that was later struck is exactly the door nobody is
        // watching, so this sweep ignores status entirely.
        REQUIRE(mentions(report, "manifest entr(ies) across"));
        REQUIRE(mentions(report, "document(s)"));
    }
}

TEST_CASE("R24 s3: no landed milestone claims a door that does not exist", "[r24_sitting3]")
{
    // The live-tree assertion, and the one that has to keep holding. Seventeen
    // entries failed this when the check was first run; sitting 4 corrected seven
    // and struck ten. If this goes red, a milestone has claimed a door again.
    const std::string report = runDoorCheck();

    SECTION("the broken-promise list is empty")
    {
        REQUIRE(mentions(report, "CLAIMED BY A MILESTONE THAT HAS LANDED (0)"));
    }

    SECTION("a promise not yet made is reported apart from a promise broken")
    {
        // Specs for unstarted work describe doors that do not exist yet. That is
        // what a spec is for. Reporting the two together would bury the findings
        // that matter under the whole remaining runway.
        REQUIRE(mentions(report, "NOT YET BUILT"));
    }
}

TEST_CASE("R24 s3: a door a later sitting builds is not a broken promise, and is not hidden either",
          "[r24_sitting3]")
{
    // F39c sitting 1 added the bucket this case forges, because two gates in
    // this project disagreed about the word "landed": check_landed.py reads
    // PARTIAL and asks nothing of a row carrying it, while check_doors.py asked
    // every door of a milestone that had landed in any degree. So the FIRST
    // sitting of a three-sitting milestone was made to owe the doors its own
    // spec defers to sittings 2 and 3, and the count the case above pins at zero
    // went to two the moment that sitting landed.
    //
    // The fixture holds TWO entries that are dead in exactly the same way -- the
    // same missing file, the same absent symbol. They differ in one thing: one
    // carries a *(sitting 2)* marker. The runway beside them says the milestone
    // has landed. So the check has to sort them apart on the marker alone, and
    // both directions of getting it wrong fail here: read the marker as "ignore
    // this entry" and the second section goes red, ignore the marker and the
    // first does.
    const std::string report = runDoorCheck(
        "--manifest-dir tests/fixtures/gates/sittings "
        "--runway tests/fixtures/gates/sittings/fixture_runway.md");
    REQUIRE_FALSE(report.empty());

    SECTION("the unmarked one is still a broken promise, alone")
    {
        REQUIRE(mentions(report, "CLAIMED BY A MILESTONE THAT HAS LANDED (1)"));
        REQUIRE(mentions(report, "\"Door That Nobody Built\" -> OpenNothingCommand"));
    }

    SECTION("the marked one is reported apart, by name, with the sitting that owes it")
    {
        // By name and not merely counted. A deferred promise that is only a
        // number is a promise nobody will come back for, which is the failure
        // this bucket would otherwise introduce.
        REQUIRE(mentions(report, "OWED BY A LATER SITTING (1)"));
        REQUIRE(mentions(report, "sitting 2: \"Door A Later Sitting Builds\" -> OpenLaterCommand"));
    }

    SECTION("the marker defers the entry, it does not excuse the milestone")
    {
        // Both entries belong to the same landed milestone in the same file. If
        // the marker were read as an exemption for the row rather than for the
        // line, the unmarked door would have been let off too.
        REQUIRE_FALSE(mentions(report, "CLAIMED BY A MILESTONE THAT HAS LANDED (0)"));
        REQUIRE(mentions(report, "NOT YET BUILT (0)"));
    }
}
