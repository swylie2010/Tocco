/*
 * accept_heaped_engine.cpp -- R27 sitting 1, the green fixture for
 * tools/check_stack_objects.py.
 *
 * The same two objects the red fixtures beside this one put on the stack, in
 * the form the rule asks for: owned by a unique_ptr from tests/unit/TestFixtures.h,
 * with a reference of the same name bound to it, so every call site downstream
 * reads exactly as it did before. A reference and a pointer are four and eight
 * bytes of frame; the objects themselves are on the heap, where the program has
 * always put its own (src/app/main.cpp:151).
 *
 * This file is a fixture, not a test. It is never compiled -- it is read by the
 * check, through the check's real code path, the way a test file is.
 */

#include <catch2/catch_test_macros.hpp>

#include <engine/AudioEngine.h>
#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <ui/MainComponent.h>

#include "TestFixtures.h"

using namespace MusiqueBox;

TEST_CASE("A test that heaps what it cannot afford to place on the stack", "[fixture]")
{
    ProjectState project;
    UndoStack undoStack(10);

    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    engine.prepareToPlay(44100.0, 512);
    REQUIRE(engine.getBpm() > 0.0);

    auto mainCompOwner = TestFixtures::makeMainComponent(project, engine, undoStack);
    MainComponent& mainComp = *mainCompOwner;
    mainComp.buttonClicked(&mainComp.getAddTrackButton());
    REQUIRE(project.tracks.size() == 1);

    // A pointer and a reference to the same types are not declarations of them.
    AudioEngine* enginePtr = &engine;
    std::unique_ptr<AudioEngine> second;
    REQUIRE(enginePtr == engineOwner.get());
    REQUIRE(second == nullptr);
}
