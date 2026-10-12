/*
 * test_f51_stage2_check_my_controls.cpp
 * =============================================================================
 * F51 stage 2 (spec §2): "Check My Controls" presses real controls on its own
 * test song and measures what they did.
 *
 * What these cases prove, and how each could fail:
 *   1. Every check passes on the fixture song, and the full run really executes
 *      at least 25 checks with at least 15 of them heard -- counted from rows
 *      that RAN, never from the case table (spec §2.1: a registered claim is not
 *      an executed test).
 *   2. Every check has a negative counterpart: its production route is cut (a
 *      listener removed, a menu callback cleared, a gesture aimed wrong, a
 *      malformed file) and that check must then FAIL, under its own name.
 *   3. The parent never reports a pass it did not receive: a test copy that
 *      cannot start, exits badly, or writes a forged/malformed report becomes
 *      a named failure.
 *
 * Cost (Rule 28): case 1 builds the fixture window 29 times and renders a few
 * seconds of audio per check; case 2 does it again, once per check. MainComponent
 * lives on the heap through the runner. Measured timings are recorded in the
 * stage notes.
 * =============================================================================
 */
#include <catch2/catch_test_macros.hpp>

#include <ui/ControlCheckProcess.h>
#include <ui/ControlHarnessCatalogue.generated.h>
#include <ui/ControlWorkflows.h>
#include <ui/JobTrayPanel.h>

#include <atomic>
#include <memory>

#include <juce_core/juce_core.h>

using namespace MusiqueBox;

namespace {
juce::File freshFolder(const juce::String& leaf)
{
    auto folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getChildFile("tocco_f51_stage2").getChildFile(leaf);
    folder.deleteRecursively();
    folder.createDirectory();
    return folder;
}

std::string rowText(const ControlHarnessReportEntry& e)
{
    return e.name + " | " + e.interaction + " | before: " + e.before + " | after: " + e.after
         + " | expected: " + e.expected + " | failure: " + e.failure;
}
} // namespace

TEST_CASE("F51 s2 every check passes on its own test song, and the run counts what it executed",
          "[f51][f51s2][control_check]")
{
    ControlWorkflowRunner runner({freshFolder("all"), {}, {}});
    const auto report = runner.runBlocking();

    size_t executedRows = 0;
    for (const auto& row : report.entries) {
        if (row.disposition != ControlEvidenceDisposition::Executed) continue;
        ++executedRows;
        INFO(rowText(row));
        CHECK(row.passed);
    }
    INFO(report.summaryLine());
    REQUIRE(executedRows == ControlWorkflowRunner::caseNames().size());
    REQUIRE(report.exercised() >= 25);
    REQUIRE(report.audibleExercised >= 15);
    REQUIRE(report.failed == 0);
    // Routes that need a person are listed, never counted as exercised or passed.
    REQUIRE(report.pendingManual == 7);
    REQUIRE(report.unsupported == 1);
    REQUIRE_FALSE(report.passed());
}

TEST_CASE("F51 s2 every check fails by its own name when its production route is cut",
          "[f51][f51s2][control_check][negative]")
{
    for (const auto& name : ControlWorkflowRunner::caseNames()) {
        DYNAMIC_SECTION("planted: " << name) {
            ControlWorkflowRunner runner({freshFolder("planted"), name, name});
            const auto report = runner.runBlocking();
            REQUIRE(report.entries.size() == 1);
            const auto& row = report.entries.front();
            INFO(rowText(row));
            REQUIRE(row.name == name);
            REQUIRE(row.disposition == ControlEvidenceDisposition::Executed);
            REQUIRE_FALSE(row.passed);
            REQUIRE_FALSE(row.failure.empty());
        }
    }
}

TEST_CASE("F51 s2 a report file is read back with counts recomputed, and a malformed one is refused",
          "[f51][f51s2][control_check][report_file]")
{
    const auto folder = freshFolder("report_file");
    const auto good = ControlHarness::makeReport({
        {"Track mute", "Clicked", "Peak -8 dBFS", "Silent", "Silent", true, true, {}},
        {"Export Audio", "Not pressed", "", "", "A person", false, false, "Needs a picker",
         ControlEvidenceDisposition::PendingManual}});
    const auto file = folder.getChildFile("report.json");
    REQUIRE(writeControlReportFile(good, file));

    ControlHarnessReport read;
    std::string error;
    REQUIRE(readControlReportFile(file, read, error));
    REQUIRE(read.audibleExercised == 1);
    REQUIRE(read.pendingManual == 1);
    REQUIRE(read.entries[1].name == "Export Audio");

    // Forgery: a row whose disposition is not one of the three words.
    file.replaceWithText(file.loadFileAsString().replace("pending_manual", "passed_by_decree"));
    REQUIRE_FALSE(readControlReportFile(file, read, error));
    REQUIRE(error == "the test copy's report has a malformed row");

    file.replaceWithText("{ not json");
    REQUIRE_FALSE(readControlReportFile(file, read, error));
    REQUIRE(error.rfind("the test copy's report could not be read", 0) == 0);
}

TEST_CASE("F51 s2 a test copy that cannot start or writes no report is a named failure, never a pass",
          "[f51][f51s2][control_check][process]")
{
    ControlCheckRequest missing;
    missing.executable = freshFolder("process").getChildFile("no_such_tocco.exe");
    missing.timeoutMs = 20000;
    const auto notStarted = runControlCheckInSeparateProcess(missing);
    REQUIRE(notStarted.failed == 1);
    REQUIRE(notStarted.entries.front().failure == "could not start the test copy of Tocco");

    // A real program that ignores the switches and writes nothing.
    ControlCheckRequest wrongProgram;
    wrongProgram.executable = juce::File::getSpecialLocation(juce::File::windowsSystemDirectory).getChildFile("where.exe");
    wrongProgram.timeoutMs = 20000;
    const auto noReport = runControlCheckInSeparateProcess(wrongProgram);
    REQUIRE(noReport.failed == 1);
    REQUIRE_FALSE(noReport.passed());
    REQUIRE(noReport.entries.front().failure.find("the test copy wrote no report") != std::string::npos);
}

TEST_CASE("F51 s2 the child switches are parsed, and a check nobody asked for is not run",
          "[f51][f51s2][control_check][args]")
{
    const auto run = freshFolder("args");
    const auto parsed = parseControlCheckChildArgs({"--verify-controls",
        "--report", run.getChildFile("report.json").getFullPathName(),
        "--data-root", run.getChildFile("appdata").getFullPathName(),
        "--only", "Track mute", "--plant", "Track mute"});
    REQUIRE(parsed.requested);
    REQUIRE(parsed.reportFile.getFileName() == "report.json");
    REQUIRE(parsed.dataRoot.getFileName() == "appdata");
    REQUIRE(parsed.onlyCase == "Track mute");
    REQUIRE(parsed.plantedCase == "Track mute");
    REQUIRE_FALSE(parseControlCheckChildArgs({run.getChildFile("mine.tocco").getFullPathName()}).requested);

    ControlWorkflowRunner none({freshFolder("none"), "No such check", {}});
    const auto report = none.runBlocking();
    REQUIRE(report.exercised() == 0);
    REQUIRE(report.entries.empty());
}

TEST_CASE("F51 s2 the report leads with one plain sentence and keeps the old notes off the screen",
          "[f51][f51s2][control_check][report_text]")
{
    // Sowily, 2026-09-16, reading the old report: "its a long list" -- the answer
    // (0 failed) was the fifth number on a line led by "264 known", above every
    // carried-over note (250 that day). The first line must now be the answer itself.
    const ControlHarnessReportEntry heard{"Track mute", "Clicked", "Peak -8 dBFS", "Silent", "Silent", true, true, {}};
    const ControlHarnessReportEntry seen{"Metronome", "Clicked", "Click off", "Click on", "On", false, true, {}};
    const ControlHarnessReportEntry picker{"Export Audio", "Not pressed", "", "", "A person", false, false,
                                           "Starts with a file picker", ControlEvidenceDisposition::PendingManual};
    const auto allGood = ControlHarness::makeReport({heard, seen, picker}).plainText();
    REQUIRE(allGood.substr(0, allGood.find('\n')) == "All 2 checks passed (1 by listening to the sound).");
    REQUIRE(allGood.find("1 thing(s) need a person or hardware") != std::string::npos);
    REQUIRE(allGood.find(GeneratedControlCatalogue::honestLimits.front()) == std::string::npos);
    REQUIRE(allGood.find(std::to_string(GeneratedControlCatalogue::honestLimits.size()) + " more notes") != std::string::npos);

    auto broken = seen;
    broken.passed = false;
    broken.failure = "control pressed, but had no effect: metronome_btn";
    const auto bad = ControlHarness::makeReport({heard, broken, picker}).plainText();
    REQUIRE(bad.substr(0, bad.find('\n')) == "1 of 2 checks FAILED. They are listed first.");
    REQUIRE(bad.find("FAIL Metronome") < bad.find("PASS Track mute"));
    REQUIRE(bad.find("What happened: control pressed, but had no effect") != std::string::npos);
    REQUIRE(bad.find("PASS Track mute") < bad.find("PENDING Export Audio"));
}

TEST_CASE("F51 s2 the Jobs drawer lists waiting and running work first, then finished work newest first",
          "[f51][f51s2][jobs_drawer]")
{
    JobQueue queue;
    const auto quick = [](std::function<bool()>, std::function<void(float)>, std::string&, std::string&) { return true; };
    std::vector<std::string> finished;
    for (int i = 0; i < 5; ++i) finished.push_back(queue.enqueue("old", "Old " + std::to_string(i), 1, quick));
    auto release = std::make_shared<std::atomic<bool>>(false);
    auto holding = std::make_shared<std::atomic<bool>>(false);
    const auto running = queue.enqueue("hold", "Running", 1,
        [release, holding](std::function<bool()>, std::function<void(float)>, std::string&, std::string&) {
            holding->store(true);
            const auto until = juce::Time::currentTimeMillis() + 10000;
            while (!release->load() && juce::Time::currentTimeMillis() < until) juce::Thread::sleep(2);
            return true;
        });
    const auto until = juce::Time::currentTimeMillis() + 10000;
    while (!holding->load() && juce::Time::currentTimeMillis() < until) juce::Thread::sleep(2);
    REQUIRE(holding->load());
    const auto waiting = queue.enqueue("export_audio", "Export Audio", 1, quick);

    const auto listed = jobsForDrawer(queue);
    release->store(true);
    queue.shutdown();

    REQUIRE(listed.size() == 7);
    CHECK(listed[0].jobId == running);
    CHECK(listed[1].jobId == waiting);
    CHECK(listed[2].jobId == finished[4]);  // newest finished work next
    CHECK(listed[6].jobId == finished[0]);
}
