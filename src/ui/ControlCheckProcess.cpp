/**
 * ControlCheckProcess.cpp -- see ControlCheckProcess.h.
 *
 * Parent side: start the child with no pipes (a child that fills a pipe nobody
 * reads blocks forever -- CONVENTIONS §5), wait in short slices against a hard
 * deadline, read the report file, delete the folder this run created.
 * Child side: point this process's app data at a folder inside that run folder
 * BEFORE anything reads it, build nothing but the runner, write the report.
 */
#include <ui/ControlCheckProcess.h>

#include <ui/ControlWorkflows.h>

#include <common/AppPaths.h>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <thread>

namespace MusiqueBox {
namespace {

constexpr const char* kVerifySwitch = "--verify-controls";
// Same variable AppPaths.cpp reads; setting it here, before the data root is
// first used, is what keeps the child's recent-files list and autosaves out of
// the person's real Tocco folder.
constexpr const char* kDataRootVariable = "TOCCO_APP_DATA_ROOT";

ControlHarnessReport failedRun(const std::string& why)
{
    return ControlHarness::makeReport({{"Check My Controls", "Ran the checks in a separate test copy of Tocco",
        "Your song is not touched", "No report", "The test copy finishes and writes its report",
        false, false, why, ControlEvidenceDisposition::Executed}});
}

juce::var entryToVar(const ControlHarnessReportEntry& e)
{
    juce::DynamicObject::Ptr row = new juce::DynamicObject();
    row->setProperty("name", juce::String(e.name));
    row->setProperty("interaction", juce::String(e.interaction));
    row->setProperty("before", juce::String(e.before));
    row->setProperty("after", juce::String(e.after));
    row->setProperty("expected", juce::String(e.expected));
    row->setProperty("audible", e.audible);
    row->setProperty("passed", e.passed);
    row->setProperty("failure", juce::String(e.failure));
    row->setProperty("disposition", e.disposition == ControlEvidenceDisposition::PendingManual ? "pending_manual"
        : e.disposition == ControlEvidenceDisposition::Unsupported ? "unsupported" : "executed");
    return juce::var(row.get());
}

bool varToEntry(const juce::var& v, ControlHarnessReportEntry& e)
{
    auto* row = v.getDynamicObject();
    if (row == nullptr || !row->hasProperty("name") || !row->hasProperty("passed")) return false;
    const auto text = [row](const char* key) { return row->getProperty(key).toString().toStdString(); };
    e = {text("name"), text("interaction"), text("before"), text("after"), text("expected"),
         static_cast<bool>(row->getProperty("audible")), static_cast<bool>(row->getProperty("passed")),
         text("failure"), ControlEvidenceDisposition::Executed};
    const auto disposition = text("disposition");
    if (disposition == "pending_manual") e.disposition = ControlEvidenceDisposition::PendingManual;
    else if (disposition == "unsupported") e.disposition = ControlEvidenceDisposition::Unsupported;
    else if (disposition != "executed") return false;
    return true;
}

juce::File newRunFolder()
{
    // Short: every character here is one less a saved version can use (see ControlWorkflows.cpp).
    const auto leaf = juce::String::toHexString(juce::Random::getSystemRandom().nextInt()).paddedLeft('0', 8);
    return juce::File::getSpecialLocation(juce::File::tempDirectory)
        .getChildFile("ToccoControlCheck").getChildFile(leaf);
}

juce::StringArray childArguments(const ControlCheckRequest& request, const juce::File& runFolder)
{
    const auto exe = request.executable == juce::File()
        ? juce::File::getSpecialLocation(juce::File::currentExecutableFile) : request.executable;
    juce::StringArray args{exe.getFullPathName(), kVerifySwitch,
        "--report", runFolder.getChildFile("report.json").getFullPathName(),
        "--data-root", runFolder.getChildFile("appdata").getFullPathName()};
    if (!request.onlyCase.empty()) { args.add("--only"); args.add(juce::String(request.onlyCase)); }
    if (!request.plantedCase.empty()) { args.add("--plant"); args.add(juce::String(request.plantedCase)); }
    return args;
}

/** Waits in slices so a deadline (and nothing else) ends the wait. */
std::string waitForChild(juce::ChildProcess& child, int timeoutMs)
{
    const auto deadline = juce::Time::getMillisecondCounterHiRes() + timeoutMs;
    while (child.isRunning()) {
        if (juce::Time::getMillisecondCounterHiRes() >= deadline) {
            child.kill();
            return "the test copy ran past " + std::to_string(timeoutMs / 1000) + " s and was stopped";
        }
        child.waitForProcessToFinish(250);
    }
    const auto code = child.getExitCode();
    return code == 0 ? std::string() : "the test copy exited with code " + std::to_string(code);
}

} // namespace

ControlHarnessReport runControlCheckInSeparateProcess(const ControlCheckRequest& request)
{
    const auto runFolder = newRunFolder();
    if (!runFolder.createDirectory())
        return failedRun("could not create " + runFolder.getFullPathName().toStdString());
    juce::ChildProcess child;
    ControlHarnessReport report;
    // No stream flags: nothing reads the child's output, so it must not be piped.
    if (!child.start(childArguments(request, runFolder), 0)) {
        report = failedRun("could not start the test copy of Tocco");
    } else {
        const auto exited = waitForChild(child, request.timeoutMs);
        std::string readError;
        if (!readControlReportFile(runFolder.getChildFile("report.json"), report, readError))
            report = failedRun(exited.empty() ? readError : exited + "; " + readError);
        else if (!exited.empty())
            report = failedRun(exited + " after writing a report");
    }
    runFolder.deleteRecursively();
    return report;
}

bool writeControlReportFile(const ControlHarnessReport& report, const juce::File& file)
{
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("schema", 1);
    root->setProperty("summary", juce::String(report.summaryLine()));
    juce::Array<juce::var> rows;
    for (const auto& entry : report.entries) rows.add(entryToVar(entry));
    root->setProperty("entries", rows);
    try {
        return file.replaceWithText(juce::JSON::toString(juce::var(root.get())));
    } catch (...) {
        return false;
    }
}

bool readControlReportFile(const juce::File& file, ControlHarnessReport& report, std::string& error)
{
    if (!file.existsAsFile()) { error = "the test copy wrote no report"; return false; }
    juce::var parsed;
    const auto result = juce::JSON::parse(file.loadFileAsString(), parsed);
    auto* root = parsed.getDynamicObject();
    const auto* rows = root ? root->getProperty("entries").getArray() : nullptr;
    if (result.failed() || rows == nullptr || static_cast<int>(root->getProperty("schema")) != 1) {
        error = "the test copy's report could not be read: " + result.getErrorMessage().toStdString();
        return false;
    }
    std::vector<ControlHarnessReportEntry> entries;
    for (const auto& row : *rows) {
        ControlHarnessReportEntry entry;
        if (!varToEntry(row, entry)) { error = "the test copy's report has a malformed row"; return false; }
        entries.push_back(std::move(entry));
    }
    // Counts are recomputed here, never trusted from the file.
    report = ControlHarness::makeReport(std::move(entries));
    return true;
}

ControlCheckChildArgs parseControlCheckChildArgs(const juce::StringArray& args)
{
    ControlCheckChildArgs parsed;
    parsed.requested = args.contains(kVerifySwitch);
    const auto after = [&args](const char* name) {
        const int i = args.indexOf(name);
        return i >= 0 && i + 1 < args.size() ? args[i + 1].unquoted() : juce::String();
    };
    if (after("--report").isNotEmpty()) parsed.reportFile = juce::File(after("--report"));
    if (after("--data-root").isNotEmpty()) parsed.dataRoot = juce::File(after("--data-root"));
    parsed.onlyCase = after("--only").toStdString();
    parsed.plantedCase = after("--plant").toStdString();
    return parsed;
}

bool useControlCheckDataRoot(const ControlCheckChildArgs& args)
{
    if (args.dataRoot == juce::File() || !args.dataRoot.createDirectory()) return false;
    const auto path = args.dataRoot.getFullPathName().toStdString();
#if JUCE_WINDOWS
    return _putenv_s(kDataRootVariable, path.c_str()) == 0;
#else
    return setenv(kDataRootVariable, path.c_str(), 1) == 0;
#endif
}

void startControlCheckChild(const ControlCheckChildArgs& args, std::function<void(int)> quit)
{
    if (args.reportFile == juce::File() || !args.reportFile.getParentDirectory().createDirectory()) {
        if (quit) quit(2);
        return;
    }
    // An empty loop library of its own. Measured 2026-09-16: pointed at a real
    // library, every one of the 29 test windows queued a 128-file loop check on
    // the ONE shared job worker, and the named-version save waited behind them
    // past its deadline. The loop-drop check uses its own file, not the library.
    //
    // F52 s2: the browser now aggregates the starter shelf with every registered
    // My folder (LoopFolderRegistry), so isolating this child means overriding
    // WHICH FOLDER IS THE STARTER SHELF for its process, not the old single
    // "remembered folder" setting -- this child's data root is fresh, so it has
    // no registered My folders to also suppress.
    const auto emptyLoops = args.reportFile.getParentDirectory().getChildFile("empty_loop_library");
    emptyLoops.createDirectory();
    toccoApplicationDataDirectory().getChildFile("starter_loop_folder_override.txt")
        .replaceWithText(emptyLoops.getFullPathName());
    ControlWorkflowOptions options;
    options.workFolder = args.reportFile.getParentDirectory().getChildFile("s");
    options.workFolder.createDirectory();
    options.onlyCase = args.onlyCase;
    options.plantedCase = args.plantedCase;
    // Lives until the process ends; the Timer inside it drives every case.
    static std::unique_ptr<ControlWorkflowRunner> runner;
    runner = std::make_unique<ControlWorkflowRunner>(options);
    const auto reportFile = args.reportFile;
    runner->runAsync([reportFile, quit](ControlHarnessReport report) {
        const bool written = writeControlReportFile(report, reportFile);
        if (quit) quit(written ? 0 : 3);
    });
}

// ---------------------------------------------------------------------------
// One background check at a time, shared by the menu and the agent.
// ---------------------------------------------------------------------------

namespace {
std::atomic<bool> checkRunning{false};
}

bool isControlCheckRunning() { return checkRunning.load(); }

ControlHarnessReport controlCheckRunningReport()
{
    return ControlHarness::makeReport({{"Check My Controls", "Running in a separate test copy of Tocco",
        "Your song is not touched", "Still running", "The report replaces this line when the test copy finishes",
        false, false, "Still running -- this usually takes a minute or two.", ControlEvidenceDisposition::PendingManual}});
}

bool startBackgroundControlCheck(ControlCheckRequest request,
                                 std::function<void(const ControlHarnessReport&)> onFinished)
{
    if (checkRunning.exchange(true)) return false;
    ControlHarness::storeReport(controlCheckRunningReport());
    std::thread([request, onFinished] {
        auto report = runControlCheckInSeparateProcess(request);
        ControlHarness::storeReport(report);
        checkRunning.store(false);
        if (!onFinished) return;
        if (auto* mm = juce::MessageManager::getInstanceWithoutCreating())
            mm->callAsync([onFinished, report] { onFinished(report); });
        else
            onFinished(report);
    }).detach();
    return true;
}

ControlHarnessReport RunControlHarnessCommand::execute()
{
    const auto names = ControlWorkflowRunner::caseNames();
    if (!mOnlyCase.empty() && std::find(names.begin(), names.end(), mOnlyCase) == names.end()) {
        std::string list;
        for (const auto& name : names) list += (list.empty() ? "" : ", ") + name;
        return failedRun("There is no check named \"" + mOnlyCase + "\". The checks are: " + list);
    }
    ControlCheckRequest request;
    request.onlyCase = mOnlyCase;
    const bool started = startBackgroundControlCheck(request, mOnFinished);
    auto report = controlCheckRunningReport();
    report.entries.front().failure = std::string("Checking controls in a separate test copy of Tocco. Your song is not touched. ")
        + (started ? report.entries.front().failure : "A check is already running -- its report replaces this when it finishes.");
    ControlHarness::storeReport(report);
    return report;
}

} // namespace MusiqueBox
