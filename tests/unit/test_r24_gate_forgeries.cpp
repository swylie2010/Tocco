/**
 * R24 sitting 1 — Every gate ships with its forgery.
 *
 * WHY THIS FILE EXISTS
 * --------------------
 * Every gate this project owns has only ever been observed saying yes.
 * tests/unit/test_f30_gates.cpp is six std::system("python tools/check_*.py")
 * calls, each followed by REQUIRE(rc == 0), and it contains not one assertion
 * that a gate rejects anything. A gate you have only ever seen pass is
 * indistinguishable from exit(0). That is the exact evidential position that let
 * a milestone whose headline deliverable was never written be marked verified.
 *
 * So: ten forgeries, written against the code AS IT STOOD BEFORE R24, each one a
 * file on disk under tests/fixtures/gates/ that the real check reads through its
 * real code path.
 *
 * Sitting 1 wrote them and asserted each was ACCEPTED, which is a defect, and
 * saying so out loud was the point. Sitting 2 fixed the guards and inverted the
 * assertions to the rejections below, each naming the rule that refuses it. The
 * before-and-after transcript of every fixture is in this milestone's notes file,
 * and the expected verdict on both sides is written into each fixture's own
 * markdown, beside the fixture itself.
 *
 * Every expected message below comes from the rule the fixture violates, as
 * written in the R24 spec — not from whatever the script happens to print.
 *
 * Each forgery is its own SECTION with its own assertion. One aggregate "the
 * forgeries are rejected" assertion is forbidden: it hides a partial fix, which
 * is the failure mode this milestone is correcting.
 *
 * A green fixture sits beside each family of red ones. A check that refuses
 * everything is as useless as one that accepts everything, and harder to notice.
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
    everything it printed, so a test can assert WHICH rule refused — not merely
    that something did. A gate that refuses for the wrong reason is a gate that
    will pass the next forgery. */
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

const std::string kFixtures = "tests/fixtures/gates/";

std::string callerFixture(const std::string& dir, const std::string& commandClass)
{
    return "python tools/check_landed.py --check-command " + commandClass
         + " --src-root " + kFixtures + dir + "/src --allow-tests-dir";
}

std::string manifestFixture(const std::string& name)
{
    return "python tools/check_landed.py --check-manifest " + kFixtures + "manifests/" + name + ".md";
}

std::string rowFixture(const std::string& name, const std::string& logsDir)
{
    return "python tools/check_landed.py --check-row " + kFixtures + "rows/" + name + ".md"
         + " --logs-dir " + kFixtures + "logs/" + logsDir;
}

} // namespace

TEST_CASE("R24: the reachability gate refuses three commands that never run", "[r24_gates]")
{
    SECTION("forge_split_void_cast is refused: constructed but never executed")
    {
        // Round 27's shape: construction on one line, `(void)cmd;` on the next.
        // The old guard was per-line and sat behind a `continue`, so it never saw
        // the two lines together. Execution is now a property of a region.
        const auto r = runGate(callerFixture("split_void_cast", "ForgeSplitVoidCommand"));
        REQUIRE(r.refused());
        REQUIRE(r.says("constructed but never executed"));
    }

    SECTION("forge_unexecuted_declaration is refused: constructed but never executed")
    {
        // `FooCommand dummy(1,2);` and nothing else. The old caller regex had no
        // execution requirement of any kind; naming is not running.
        const auto r = runGate(callerFixture("unexecuted_declaration", "ForgeUnexecutedCommand"));
        REQUIRE(r.refused());
        REQUIRE(r.says("constructed but never executed"));
    }

    SECTION("forge_command_name_in_string_literal is refused: no executed caller")
    {
        // The class name occurs only inside a quoted string. Text the compiler
        // treats as data is not a call site.
        const auto r = runGate(callerFixture("name_in_string_literal", "ForgeStringLiteralCommand"));
        REQUIRE(r.refused());
        REQUIRE(r.says("no executed caller"));
    }

    SECTION("a real executed caller is accepted — and the acceptance names its line")
    {
        // A check that refuses everything is as useless as one that accepts
        // everything, and harder to notice. The message has to say what it
        // accepted, so the acceptance can be read and disputed.
        const auto r = runGate(callerFixture("accept_real_caller", "AcceptRealCallerCommand"));
        REQUIRE(r.accepted());
        REQUIRE(r.says("executed caller(s)"));
        REQUIRE(r.says("cmd.execute(mProject);"));
    }
}

TEST_CASE("R24: the manifest gate refuses a broken entry and an arrowless one", "[r24_gates]")
{
    SECTION("forge_exemption_sentence_beside_broken_entry is refused, naming the broken entry")
    {
        // The old code returned "Explicit exemption stated." before parsing a
        // single entry, so one sentence held even beside an entry that was
        // genuinely broken. The refusal must now name THAT entry — which is what
        // proves the exemption was deleted rather than narrowed.
        const auto r = runGate(manifestFixture("forge_exemption_sentence_beside_broken_entry"));
        REQUIRE(r.refused());
        REQUIRE(r.says("symbol 'A String That Is Not In That File R24FIXTURE' not found"));
        REQUIRE_FALSE(r.says("Explicit exemption stated"));
    }

    SECTION("forge_arrowless_entry is refused: unparseable entry")
    {
        // Numerator and denominator of the old parity check were the same
        // filter, so an entry with no arrow was invisible to both and parity
        // passed at 0 of 0. The denominator is now every list item.
        const auto r = runGate(manifestFixture("forge_arrowless_entry"));
        REQUIRE(r.refused());
        REQUIRE(r.says("unparseable entry"));
    }

    SECTION("a valid manifest is accepted, and says how many entries it verified")
    {
        const auto r = runGate(manifestFixture("accept_manifest_valid"));
        REQUIRE(r.accepted());
        REQUIRE(r.says("1 entry/entries verified"));
    }
}

TEST_CASE("R24: the runway row gate refuses a titled exemption and two unbacked counts", "[r24_gates]")
{
    // F76: these rows are checked against the maintainer's git history (their commit hashes)
    // and milestone notes, which a public copy of Tocco does not have. There every row is
    // refused for "commit does not exist", so the cases could prove nothing; skip, saying why.
    if (!std::filesystem::exists("RUNWAY.md"))
        SKIP("public copy: no maintainer records (RUNWAY.md, notes, history) for the row gate to check against");
    SECTION("forge_gate_in_title is refused: specifies no commit hash")
    {
        // A row claiming completion with no commit at all, waved through by the
        // old check because its title contained the word "Gate". F30's own spec
        // ordered this exemption deleted and it survived F30. What remains
        // exempts only a numbered human gate, whose proof is Sowily performing it.
        const auto r = runGate(rowFixture("forge_gate_in_title", "substring"));
        REQUIRE(r.refused());
        REQUIRE(r.says("specifies no commit hash"));
    }

    SECTION("forge_substring_assertion_count is refused: the summary reports a different number")
    {
        // A claim of 346 assertions satisfied, under the old substring match, by
        // a log containing only 1346. The number must now match a Catch2 summary
        // line in the log the row itself names.
        const auto r = runGate(rowFixture("forge_substring_assertion_count", "substring"));
        REQUIRE(r.refused());
        REQUIRE(r.says("summary reports 1346"));
    }

    SECTION("forge_unattested_suffix is refused: names no log")
    {
        // 97,493 assertions (unattested), against a directory holding no log
        // file of any kind. RUNWAY.md:89 — F30's own row — used this escape. An
        // unattested count is a claim without evidence, which is the thing this
        // gate exists to refuse, so the word now buys nothing.
        const auto r = runGate(rowFixture("forge_unattested_suffix", "no_log"));
        REQUIRE(r.refused());
        REQUIRE(r.says("names no log"));
    }

    SECTION("a row whose count is genuinely in the log is accepted — and must stay accepted")
    {
        const auto r = runGate(rowFixture("accept_row_valid", "substring"));
        REQUIRE(r.accepted());
    }

    SECTION("a feature ID before assertions is not mistaken for a numeric claim")
    {
        // F50's truthful row says "the same two F47 assertions" after its real
        // 158-assertion claim. The digits in a feature ID are not another count.
        const auto r = runGate(rowFixture("accept_feature_id_before_assertions", "substring"));
        REQUIRE(r.accepted());
    }
}

TEST_CASE("R24: a manifest in a notes file is read, and checked", "[r24_gates]")
{
    SECTION("forge_manifest_in_notes_file resolves, and its broken entry is refused")
    {
        // The old rule matched on `milestone_name.lower().split()[0]`, which for
        // `**F43 - Tocco Hears A Song**` is `**f43` — in no stem anywhere. Notes
        // resolved to None for essentially every row, so every manifest living in
        // a notes file rather than a spec went unread. Identity now comes from
        // the milestone ID with its markdown stripped.
        const auto r = runGate(
            "python tools/check_landed.py --resolve-notes \"**F43 - Tocco Hears A Song**\""
            " --notes-dir " + kFixtures + "notes_file/notes"
            " --spec docs/superpowers/specs/2026-08-25-tocco-f43-tocco-hears-a-song-spec.md");
        REQUIRE(r.refused());
        REQUIRE(r.says("2026-08-30-f43-sitting5-notes.md"));
        REQUIRE(r.says("symbol 'A String That Is Not In That File R24FIXTURE' not found"));
    }
}

TEST_CASE("R24: the Rule 20 authorship gate cannot be disabled by a typed field", "[r24_gates]")
{
    const std::string sameAuthor = "\"Sowily <s@example.com>\" \"Sowily <s@example.com>\"";

    SECTION("forge_self_declared_author is refused: a typed field is not evidence")
    {
        // Until sitting 4, check_countersign.py:117 turned the comparison off
        // entirely when the review document carried a `**Author:**` line — a
        // field the session seeking the signature writes itself. One line added
        // to your own review disabled Rule 20. The branch is deleted; what
        // decides is git.
        const auto r = runGate("python tools/check_countersign.py --check-authorship "
                               + kFixtures + "authorship/forge_self_declared_author.md " + sameAuthor);
        REQUIRE(r.refused());
        REQUIRE(r.says("Rule 20"));
    }

    SECTION("without that field, the same git author on both sides is refused")
    {
        // The rule does work — it is the escape hatch that is the defect. This
        // assertion is what makes that distinction visible rather than assumed.
        const auto r = runGate("python tools/check_countersign.py --check-authorship "
                               + kFixtures + "authorship/accept_independent_author.md " + sameAuthor);
        REQUIRE(r.refused());
        REQUIRE(r.says("Rule 20"));
    }

    SECTION("two different git authors are accepted — and must stay accepted")
    {
        const auto r = runGate("python tools/check_countersign.py --check-authorship "
                               + kFixtures + "authorship/accept_independent_author.md "
                               "\"Sowily <s@example.com>\" \"Reviewer <r@example.com>\"");
        REQUIRE(r.accepted());
    }
}

TEST_CASE("R24: the deadline gate can be seen to refuse an unbounded wait", "[r24_gates]")
{
    // check_deadlines.py has always run over a tree that contains no ERROR, so
    // it has only ever printed "0 error(s)". Pointing the real scanner at a
    // fixture tree is the first time it has been observed to refuse anything.

    SECTION("an infinite wait is refused, by rule name")
    {
        const auto r = runGate("python tools/check_deadlines.py --scan-root "
                               + kFixtures + "deadlines/red");
        REQUIRE(r.refused());
        REQUIRE(r.says("infinite-wait"));
        REQUIRE(r.says("Rule 23"));
    }

    SECTION("the same wait with a bound and a timeout branch is accepted")
    {
        const auto r = runGate("python tools/check_deadlines.py --scan-root "
                               + kFixtures + "deadlines/green");
        REQUIRE(r.accepted());
    }
}

TEST_CASE("R24: the current asset gate refuses silence and a pure tone", "[r24_gates]")
{
    SECTION("a silent file is refused, by rule name")
    {
        const auto r = runGate("python tools/check_assets.py --check-audio "
                               + kFixtures + "audio/forge_silent.wav");
        REQUIRE(r.refused());
        REQUIRE(r.says("silent"));
    }

    SECTION("forge_pure_tone_440hz is refused by the F31c detector")
    {
        // This is the file check_assets.py's OWN self-test generates and calls a
        // "pure tone contradiction fixture". main() would ship it: the flatness
        // proxy is min(1, zeroCrossingRate * 2), which for 440 Hz is 0.040,
        // four times the 0.01 cutoff. The self-test asserts `flatness > 0.05`
        // and the gate asserts `flatness < 0.01` — two different thresholds five
        // times apart, so "SELF-TEST PASSED" certifies nothing about what the
        // gate rejects. The cutoff bites only below 110.25 Hz.
        //
        // The detector itself belongs to F31c. R24's business is that the defect
        // is now written down as an assertion instead of a paragraph.
        const auto r = runGate("python tools/check_assets.py --check-audio "
                               + kFixtures + "audio/forge_pure_tone_440hz.wav");
        REQUIRE(r.refused());
        REQUIRE(r.says("synthesised"));
    }

    SECTION("a shipped loop receives the current readable detector verdict")
    {
        // 0.015 for Pop_Bass_100BPM_G.wav against 0.040 for a bare sine. The
        // threshold does not separate the two populations; it does not even
        // order them correctly. Handed to F31c.
        const auto r = runGate("python tools/check_assets.py --check-audio assets/loops/Pop_Bass_100BPM_G.wav");
        REQUIRE(r.accepted());
        REQUIRE(r.says("prominence"));
        REQUIRE(r.says("inharmonicity"));
    }
}

TEST_CASE("R24: the proof gate refuses a claim with nothing behind it", "[r24_gates]")
{
    // There is deliberately no green fixture for this check; the reason is
    // written down in tests/fixtures/gates/proof/README.md.

    SECTION("a notes file with no log citation at all is refused")
    {
        const auto r = runGate("python tools/check_proof.py "
                               + kFixtures + "proof/forge_notes_no_citations.md");
        REQUIRE(r.refused());
        REQUIRE(r.says("No logs/ citations found"));
    }

    SECTION("a notes file citing a log that does not exist is refused, by name")
    {
        const auto r = runGate("python tools/check_proof.py "
                               + kFixtures + "proof/forge_notes_cited_log_missing.md");
        REQUIRE(r.refused());
        REQUIRE(r.says("CITED BUT MISSING"));
    }
}
