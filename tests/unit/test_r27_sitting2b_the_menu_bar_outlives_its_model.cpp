/*
 * test_r27_sitting2b_the_menu_bar_outlives_its_model.cpp
 * =============================================================================
 * R27 sitting 2b -- a MainComponent that has shown its menu bar must be
 * destroyable without reading the menu bar's model after freeing it.
 *
 * WHAT THIS IS ABOUT
 *
 * juce::MenuBarComponent holds a RAW, non-owning pointer to its model and calls
 * removeListener on it from its own destructor. MainComponent.h declares
 * mMenuBarModel BEFORE mMenuBar precisely so that members, which destroy in
 * reverse declaration order, take the menu bar down first and the model second;
 * the comment beside those two members says so.
 *
 * MainComponent's destructor BODY then called mMenuBarModel.reset(). A
 * destructor body runs before any member is destroyed, so that one line undid
 * the ordering the declarations were arranged to provide: the model was freed,
 * then mMenuBar was destroyed, and ~MenuBarComponent read the freed object.
 *
 * WHY IT WAS NEVER SEEN UNTIL NOW
 *
 * Freed heap is usually still mapped and still readable, so the read usually
 * returns rubbish nobody looks at instead of faulting. It faults only once the
 * allocator has actually recycled or decommitted the page. Across a suite that
 * builds and tears down many MainComponents the chance accumulates, which is
 * why it presented as "the suite dies about one run in two, somewhere", and why
 * it was twice attributed to whichever test file had most recently been added.
 * R27 sitting 2b read it out of a minidump: the faulting thread is the MAIN
 * thread, and the stack is
 *
 *     MenuBarModel::removeListener            <- access violation
 *     MenuBarComponent::~MenuBarComponent
 *     MainComponent::~MainComponent
 *
 * -- no JobQueue, no worker thread, and nothing to do with the loop browser.
 *
 * WHY TWELVE DESTRUCTIONS, AND WHAT THIS CASE IS AND IS NOT
 *
 * The whole [r27] filter, which builds and destroys about ten MainComponents
 * along the way, crashed in 6 of 12 runs before the fix. Twelve destructions in
 * one case raise that: MEASURED at 6 of 8 runs of this case alone.
 *
 * It does NOT raise it to certainty, and the arithmetic that says it should is
 * wrong. Twelve destructions are not twelve independent coin tosses -- whether
 * the allocator recycles the freed page is a property of the process, so the
 * runs correlate and 2 of 8 still passed. This case is therefore a strong
 * detector, not a proof: it catches a regression roughly three times in four.
 *
 * The deterministic instrument for a use-after-free is AddressSanitizer, which
 * reports the read at the moment it happens instead of waiting for the page to
 * be unmapped. build-asan exists (run_tests.ps1) and this case is the obvious
 * thing to run in it. NOT DONE HERE, and not claimed: the fix below is proven
 * statistically, by run counts recorded in the sitting notes.
 *
 * Cost (Rule 28): builds and destroys twelve engines and twelve MainComponents.
 * That is the whole point of the case -- the defect lives in the destructor --
 * and the cost is reported in the sitting notes rather than hidden.
 * =============================================================================
 */

#include <catch2/catch_test_macros.hpp>

#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <ui/MainComponent.h>

#include "TestFixtures.h"

using namespace MusiqueBox;

TEST_CASE("R27 s2b: destroying a shown MainComponent does not read its menu bar model after freeing it",
          "[r27][r27_sitting2b][ui]")
{
    // Sizing a MainComponent shows the loop browser, and LoopBrowserPanel
    // resolves a loops folder and then PERSISTS it into the user's app data.
    // A test must not leave Sowily's Loops column pointing somewhere else.
    TestFixtures::ScopedSavedLoopsFolder restoreLoopsFolder;

    constexpr int kDestructions = 12;

    for (int i = 0; i < kDestructions; ++i) {
        INFO("destruction " << (i + 1) << " of " << kDestructions);

        ProjectState project;
        UndoStack undoStack(10);
        auto engineOwner = TestFixtures::makeEngine();
        AudioEngine& engine = *engineOwner;
        auto mainCompOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
        REQUIRE(mainCompOwner != nullptr);

        // Sizing is the real path onto the screen: it lays the menu bar out and
        // is what a running Tocco does before a person ever closes the window.
        mainCompOwner->setSize(1280, 720);

        // The subject of the test. Explicit rather than left to scope exit, so
        // that a reader can see that the destructor is the thing being run.
        mainCompOwner.reset();
    }

    SUCCEED("twelve shown MainComponents were destroyed without an access violation");
}
