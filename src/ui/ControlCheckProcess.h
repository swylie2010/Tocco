/**
 * ControlCheckProcess.h -- F51 stage 2: run "Check My Controls" in a separate
 * Tocco process, so it physically cannot reach the song a person has open.
 * =============================================================================
 * The parent (the live window, or the MCP server) starts this same executable
 * with --verify-controls, waits with a deadline, and reads back a JSON report.
 * The child makes its own throwaway data folder and its own test song (see
 * ControlWorkflows.h); it never receives the open song's path.
 *
 * Every way the child can go wrong becomes a FAILED row that says which way:
 * could not start, ran past the deadline (and was killed), exited non-zero, or
 * wrote no readable report. A check that did not run is never an empty pass.
 *
 * Threading: runControlCheckInSeparateProcess blocks while it waits. Call it
 * from a background thread (the GUI does) or from the MCP request thread; it
 * touches no GUI or engine state.
 * =============================================================================
 */
#pragma once

#include <ui/ControlHarness.h>

#include <functional>
#include <string>

namespace MusiqueBox {

/** What the parent asks the child to do. */
struct ControlCheckRequest {
    /** The Tocco executable to start. Empty means "this program". */
    juce::File executable;
    /** Run one case by its report name; empty runs every case. */
    std::string onlyCase;
    /** Tocco_testing only: cut this case's production route (negative counterpart). */
    std::string plantedCase;
    /** Hard limit on the child's whole run (Rule 23). */
    int timeoutMs{10 * 60 * 1000};
};

/** Starts the child, waits (bounded), reads its report, removes its folder. Blocking. */
ControlHarnessReport runControlCheckInSeparateProcess(const ControlCheckRequest& request);

/** Writes a report as JSON beside nothing else; false when the file cannot be written. */
bool writeControlReportFile(const ControlHarnessReport& report, const juce::File& file);

/** Reads a report written by writeControlReportFile; error names why it could not. */
bool readControlReportFile(const juce::File& file, ControlHarnessReport& report, std::string& error);

/** The child's command-line switches, parsed. */
struct ControlCheckChildArgs {
    bool requested{false};
    juce::File reportFile;
    /** The child's own app-data folder, inside the run folder the parent deletes. */
    juce::File dataRoot;
    std::string onlyCase;
    std::string plantedCase;
};

/** Finds --verify-controls and its companions; requested=false when absent. */
ControlCheckChildArgs parseControlCheckChildArgs(const juce::StringArray& args);

/** Child side, FIRST thing in initialise: points this process's app data at
    args.dataRoot so nothing it writes lands in the person's Tocco folder. */
bool useControlCheckDataRoot(const ControlCheckChildArgs& args);

/** Child side: build the test song, run every case on a Timer, write the report,
    then call quit(exitCode) on the message thread. 0 = report written. */
void startControlCheckChild(const ControlCheckChildArgs& args, std::function<void(int)> quit);

/** True while a background check (menu or agent) is running. */
bool isControlCheckRunning();

/** The report shown while a check is still running: one pending line, never a pass. */
ControlHarnessReport controlCheckRunningReport();

/** Starts the separate-process check on its own thread (not the shared job queue,
    so a person's freezes and renders are not held up behind it). Stores the
    running report now and the finished report at the end; onFinished runs on
    the message thread. Returns false, starting nothing, if one is already running. */
bool startBackgroundControlCheck(ControlCheckRequest request,
                                 std::function<void(const ControlHarnessReport&)> onFinished);

} // namespace MusiqueBox
