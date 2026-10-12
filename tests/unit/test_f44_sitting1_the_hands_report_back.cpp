#include <catch2/catch_test_macros.hpp>

#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <ui/AppMenuBarModel.h>
#include <ui/MainComponent.h>

#include "TestFixtures.h"

using namespace MusiqueBox;

TEST_CASE("F44 s1 presses a published control through JUCE by name", "[f44][gui][harness]")
{
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack(10);
    auto mainOwner = TestFixtures::makeMainComponent(
        project, engine, undoStack, {.detachAudioCallback = true, .width = 1280, .height = 720});

    REQUIRE_FALSE(engine.isPlaying());
    const auto result = mainOwner->pressControlByName(
        "play_btn", [&engine] { return engine.isPlaying(); });

    REQUIRE(result.status == ControlPressStatus::passed);
    REQUIRE(engine.isPlaying());
}

TEST_CASE("F44 s1 refuses a control absent from published geometry by name", "[f44][gui][harness]")
{
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack(10);
    auto mainOwner = TestFixtures::makeMainComponent(
        project, engine, undoStack, {.detachAudioCallback = true, .width = 1280, .height = 720});

    const auto result = mainOwner->pressControlByName(
        "play_btn_removed_from_geometry", [&engine] { return engine.isPlaying(); });

    REQUIRE(result.status == ControlPressStatus::unreachable);
    REQUIRE(result.detail.find("unreachable by name") != std::string::npos);
    REQUIRE_FALSE(engine.isPlaying());
}

TEST_CASE("F44 s1 cannot arm itself in a normal session", "[f44][gui][harness]")
{
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    UndoStack undoStack(10);
    auto mainOwner = TestFixtures::makeMainComponent(
        project, *engineOwner, undoStack, {.detachAudioCallback = true, .width = 1280, .height = 720});
    const bool prior = gIsHeadlessTesting;
    gIsHeadlessTesting = false;
    const auto result = mainOwner->pressControlByName(
        "play_btn", [&] { return engineOwner->isPlaying(); });
    gIsHeadlessTesting = prior;

    REQUIRE(result.status == ControlPressStatus::refused);
    REQUIRE_FALSE(engineOwner->isPlaying());
}

TEST_CASE("F44 s1 reports no effect when the production listener is detached", "[f44][gui][harness]")
{
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack(10);
    auto mainOwner = TestFixtures::makeMainComponent(
        project, engine, undoStack, {.detachAudioCallback = true, .width = 1280, .height = 720});

    mainOwner->getPlayButtonForTest().removeListener(mainOwner.get());
    const auto result = mainOwner->pressControlByName(
        "play_btn", [&engine] { return engine.isPlaying(); });

    REQUIRE(result.status == ControlPressStatus::noEffect);
    REQUIRE(result.detail.find("no effect") != std::string::npos);
    REQUIRE_FALSE(engine.isPlaying());
}

TEST_CASE("F44 s1 drags and types into a published control through JUCE", "[f44][gui][harness]")
{
    ProjectState project;
    project.bpm = 120.0;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack(10);
    auto mainOwner = TestFixtures::makeMainComponent(
        project, engine, undoStack, {.detachAudioCallback = true, .width = 1280, .height = 720});

    const auto drag = mainOwner->dragControlByName(
        "tempo_slider", {0.25f, 0.5f}, {0.75f, 0.5f},
        [&project] { return project.bpm != 120.0; });
    REQUIRE(drag.status == ControlPressStatus::passed);

    const double afterDrag = project.bpm;
    const auto key = mainOwner->sendKeyToControlByName(
        "tempo_slider", juce::KeyPress(juce::KeyPress::upKey),
        [&project, afterDrag] { return project.bpm > afterDrag; });
    REQUIRE(key.status == ControlPressStatus::passed);
}

TEST_CASE("F44 s1 selects a menu item only when command id and label agree", "[f44][gui][harness]")
{
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    AudioEngine& engine = *engineOwner;
    UndoStack undoStack(10);
    auto mainOwner = TestFixtures::makeMainComponent(
        project, engine, undoStack, {.detachAudioCallback = true, .width = 1280, .height = 720});

    const auto mismatch = mainOwner->selectMenuItemByCommand(
        AppMenuBarModel::kPlaybackPlay, "Record", [&engine] { return engine.isPlaying(); });
    REQUIRE(mismatch.status == ControlPressStatus::unreachable);
    REQUIRE_FALSE(engine.isPlaying());

    const auto selected = mainOwner->selectMenuItemByCommand(
        AppMenuBarModel::kPlaybackPlay, "Play", [&engine] { return engine.isPlaying(); });
    REQUIRE(selected.status == ControlPressStatus::passed);
    REQUIRE(engine.isPlaying());
}
