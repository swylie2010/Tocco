/*
 * TestFixtures.h
 * =============================================================================
 * R27 sitting 1 -- nothing large lives on the stack.
 *
 * One AudioEngine is roughly 560 KB. The main thread's stack is 1,048,576
 * bytes. A test that writes
 *
 *     AudioEngine engine;
 *
 * has therefore spent more than half of the process's stack before it does
 * anything, and a TEST_CASE with two of them in two SECTIONs needs 1,136,096
 * bytes in one frame -- more than the stack -- so it dies on its first
 * instruction and every case registered behind it silently never runs. That is
 * what happened on 2026-09-02: 595 registered, 286 run, nothing said so.
 *
 * The program itself never does this: src/app/main.cpp:151 heap-allocates its
 * engine. Tests now do the same, through here. Declaring the owner and a
 * reference beside it keeps every existing `engine.` and `mainComp.` call site
 * exactly as it was.
 *
 *     auto engineOwner = TestFixtures::makeEngine();
 *     AudioEngine& engine = *engineOwner;
 *
 * This header forward-declares only, so including it costs no compile time and
 * pulls in neither AudioEngine.h nor MainComponent.h. The types must be
 * complete where the unique_ptr is destroyed, which is the test file that was
 * already including them.
 *
 * tools/check_stack_objects.py refuses the stack form (CONVENTIONS.md §15,
 * Rule 28).
 * =============================================================================
 */

#pragma once

#include <common/AppLogger.h>

#include <memory>
#include <string>

namespace MusiqueBox {

class AudioEngine;
class MainComponent;
struct ProjectState;
class UndoStack;

namespace TestFixtures {

/** A heap AudioEngine, prepared exactly as `AudioEngine engine;` left it --
    default-constructed, nothing called on it. Whatever the test did next, it
    still does next. */
std::unique_ptr<AudioEngine> makeEngine();

/** What a test wants done to a MainComponent before it gets it.

    detachAudioCallback: MainComponent adds itself to the device manager in its
    constructor. Under gIsHeadlessTesting the manager is initialised with zero
    channels, so no audio thread ever calls it -- but roughly a third of the
    GUI tests removed the callback by hand anyway, and it is the correct state
    for a component nobody is going to hear. It is done here so it is written
    once.

    width/height: zero means "do not size it", which is what most tests want.
    Sizing a MainComponent runs resized(), which makes the loop browser visible,
    which today scans and pitch-analyses 129 files on the message thread -- the
    hundred seconds per case that R27 sitting 2 removes. Do not add a size to a
    test that did not ask for one. */
struct MainComponentOptions {
    bool detachAudioCallback = true;
    int width = 0;
    int height = 0;
};

/** A heap MainComponent over the caller's project, engine and undo stack. The
    caller still owns all three, and they must outlive the returned component --
    which they do, because a unique_ptr declared after them is destroyed before
    them. */
std::unique_ptr<MainComponent> makeMainComponent(ProjectState& project,
                                                 AudioEngine& engine,
                                                 UndoStack& undoStack,
                                                 MainComponentOptions options = {});

/** Installs a global log listener and takes it back down when the scope ends,
    however it ends.

    Three tests wrote

        std::string capturedLogs;
        setGlobalLogListener([&capturedLogs](...) { capturedLogs += ...; });
        ...
        REQUIRE(capturedLogs.find("...") != std::string::npos);   // <- fails
        setGlobalLogListener(nullptr);                            // <- never runs

    A failing REQUIRE throws, so the last line is skipped, the listener outlives
    the string it captured by reference, and the next line any engine logs writes
    into a destroyed local. That is the access violation that stopped the Release
    suite at case 339 on 2026-09-02 -- in a DIFFERENT test each run, because it
    depends on who logs first afterwards.

    A listener installed through this guard cannot outlive what it captured. */
class ScopedGlobalLogListener {
public:
    explicit ScopedGlobalLogListener(GlobalLogListener listener);
    ~ScopedGlobalLogListener();

    ScopedGlobalLogListener(const ScopedGlobalLogListener&) = delete;
    ScopedGlobalLogListener& operator=(const ScopedGlobalLogListener&) = delete;
};

/** Puts the user's saved loops folder back the way the test found it.

    `LoopBrowserPanel::setLoopsFolder` writes the chosen folder into
    `%APPDATA%/Tocco/loop_folder.txt`, which is Sowily's real setting, not a test
    fixture. Six tests call it with a temporary directory and none of them put it
    back, so after any suite run his Loops column pointed at
    `%TEMP%\tocco_f24_sitting2_test` -- an empty folder -- until he set it again
    by hand. Found on 2026-09-03 by R27 sitting 2b, whose timing case asserts the
    resolved folder holds at least a hundred files and therefore read the damage
    out loud instead of passing on an empty folder in no time at all.

    F52 s2: also backs up/restores `loop_user_folders.json`, the registered "My
    folders" list `LoopFolderRegistry`/`LoopBrowserPanel::setLoopsFolder` write --
    the same real setting under a different filename, and the same reason to
    protect it.

    Declare one before calling setLoopsFolder. It restores on the way out however
    the scope ends, including through a throwing REQUIRE. */
class ScopedSavedLoopsFolder {
public:
    ScopedSavedLoopsFolder();
    ~ScopedSavedLoopsFolder();

    ScopedSavedLoopsFolder(const ScopedSavedLoopsFolder&) = delete;
    ScopedSavedLoopsFolder& operator=(const ScopedSavedLoopsFolder&) = delete;

private:
    bool mExisted{false};
    // std::string, not juce::String: this header forward-declares only and must
    // not drag JUCE into every test that includes it.
    std::string mPrevious;
    bool mRegistryExisted{false};
    std::string mRegistryPrevious;
};

/** Points `LoopFolderRegistry::starterFolder()` at a folder the test controls,
    for the scope of the test, restoring whatever was there (or removing the
    override entirely) on the way out.

    F52 stage 1 shipped a real, non-empty starter pack beside the test binary
    (`unit_tests` shares `Tocco`'s output directory and its copied `assets/`),
    so any test asserting an EMPTY or a KNOWN-SIZE aggregate needs a starter
    shelf it controls rather than the real one. The same file this sets is what
    `ControlCheckProcess` writes in its own isolated data root, so this is not
    a second mechanism -- it is the test-side door onto the one that exists. */
class ScopedStarterLoopsFolderOverride {
public:
    explicit ScopedStarterLoopsFolderOverride(const std::string& folderPath);
    ~ScopedStarterLoopsFolderOverride();

    ScopedStarterLoopsFolderOverride(const ScopedStarterLoopsFolderOverride&) = delete;
    ScopedStarterLoopsFolderOverride& operator=(const ScopedStarterLoopsFolderOverride&) = delete;

private:
    bool mExisted{false};
    std::string mPrevious;
};

} // namespace TestFixtures
} // namespace MusiqueBox
