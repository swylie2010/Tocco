/**
 * ControlWorkflows.h -- F51 stage 2: the controls a person uses, pressed for real
 * on a test song that is not theirs.
 * =============================================================================
 * "Check My Controls" used to press buttons on the song Sowily had open. This
 * runner never sees that song. It builds its OWN small song in a folder it owns
 * (known notes at known pitches, so every expectation can be written down
 * before anything is pressed), constructs a real MainComponent over it, and
 * drives production routes: named buttons, slider drags, menu commands, mouse
 * gestures on the arrangement, keystrokes and drops.
 *
 * Where it runs: in a separate Tocco process started with --verify-controls
 * (see ControlCheckProcess.h). A second MainComponent inside the live window's
 * process is NOT safe -- its destructor deletes the shared autosave, cancels
 * shared jobs and resets the default look-and-feel -- so the process boundary
 * is the isolation, not a promise in a comment.
 *
 * How a case is shaped: a named list of steps. A step either finishes now or
 * says "not yet" so the driver can let the message thread deliver a job's
 * callback (a named-version save is a job). The async driver ticks a Timer in
 * the child process; the blocking driver sleeps between polls for unit tests,
 * where JobQueue delivers callbacks on its worker thread instead. Every case
 * has a deadline (Rule 23).
 *
 * Negative counterparts: options.plantedCase names one case whose production
 * route is cut before it runs (a listener removed, a menu callback cleared, a
 * gesture aimed at the wrong place, a malformed asset). That case must then
 * FAIL, by its own name. The CLI switch for this exists only in Tocco_testing.
 *
 * Threading: message thread only. Rendering is synchronous per step, bounded
 * by the short fixture (a few seconds of audio per render).
 * =============================================================================
 */
#pragma once

#include <ui/ControlHarness.h>

#include <juce_gui_basics/juce_gui_basics.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace MusiqueBox {

class AudioEngine;
class MainComponent;
class UndoStack;
struct ProjectState;

/** What one run is allowed to touch and which cases it runs. */
struct ControlWorkflowOptions {
    /** An EMPTY folder the runner owns; the fixture song, recordings and saved copies go here. */
    juce::File workFolder;
    /** Run only this case (by its report name). Empty runs every case. */
    std::string onlyCase;
    /** Cut this case's production route first; the case must then fail by name. */
    std::string plantedCase;
};

/** One step of a case. Returns true when finished, false for "poll me again". */
using ControlWorkflowStep = std::function<bool()>;

class ControlWorkflowRunner {
public:
    explicit ControlWorkflowRunner(ControlWorkflowOptions options);
    ~ControlWorkflowRunner();

    /** Every case name, in run order, whether or not it will run. */
    static std::vector<std::string> caseNames();

    /** Runs every selected case to completion on the calling (message) thread,
        sleeping between polls. For unit tests, where job callbacks arrive on
        the worker thread. */
    ControlHarnessReport runBlocking();

    /** Starts the cases on a Timer and calls onDone once, on the message
        thread, with the report. For the child process. */
    void runAsync(std::function<void(ControlHarnessReport)> onDone);

    /** Implementation detail shared by the case definitions; public so the
        case table in the .cpp can name it without friending every lambda. */
    struct Impl;

private:
    std::unique_ptr<Impl> mImpl;
};

} // namespace MusiqueBox
