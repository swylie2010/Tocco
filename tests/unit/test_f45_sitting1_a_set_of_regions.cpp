#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <engine/AudioEngine.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <ui/MainComponent.h>

#include "TestFixtures.h"

using namespace MusiqueBox;
using Catch::Approx;

namespace {
Region region(std::string id, double beat)
{
    Region result;
    result.id = std::move(id);
    result.type = RegionType::Midi;
    result.startBeat = beat;
    result.lengthBeats = 2.0;
    return result;
}

juce::MouseEvent mouseEvent(MainComponent& component, juce::Point<float> position,
                            juce::Point<float> original, juce::ModifierKeys modifiers)
{
    const auto source = juce::Desktop::getInstance().getMainMouseSource();
    const auto now = juce::Time::getCurrentTime();
    return {source, position, modifiers, 1.0f, 0, 0, 0, 0, &component, &component,
            now, original, now, 1, position != original};
}
}

TEST_CASE("F45 s1 batch movement is one atomic undoable edit", "[f45][f45_sitting1]")
{
    ProjectState project;
    Track first; first.id = "trk_1"; first.type = TrackType::Midi;
    first.regions = {region("rgn_1", 8.0), region("rgn_2", 12.0)};
    Track second; second.id = "trk_2"; second.type = TrackType::Midi;
    second.regions = {region("rgn_3", 20.0), region("rgn_unselected", 30.0)};
    project.tracks = {first, second};
    UndoStack undo;

    REQUIRE(undo.executeCommand(std::make_unique<BatchMoveRegionsCommand>(
        std::vector<BatchMoveRegionsCommand::RegionMove>{{"rgn_1", 4.0}, {"rgn_2", 4.0}, {"rgn_3", 4.0}}), project));
    REQUIRE(findRegion(project, "rgn_1").second->startBeat == Approx(12.0));
    REQUIRE(findRegion(project, "rgn_2").second->startBeat == Approx(16.0));
    REQUIRE(findRegion(project, "rgn_3").second->startBeat == Approx(24.0));
    REQUIRE(findRegion(project, "rgn_unselected").second->startBeat == Approx(30.0));
    REQUIRE(undo.undo(project));
    REQUIRE(findRegion(project, "rgn_1").second->startBeat == Approx(8.0));
    REQUIRE(findRegion(project, "rgn_3").second->startBeat == Approx(20.0));
}

TEST_CASE("F45 s1 refuses the whole selection before beat zero", "[f45][f45_sitting1]")
{
    ProjectState project;
    Track track; track.id = "trk_1"; track.type = TrackType::Midi;
    track.regions = {region("rgn_edge", 2.0), region("rgn_safe", 12.0)};
    project.tracks.push_back(track);
    BatchMoveRegionsCommand command({{"rgn_safe", -4.0}, {"rgn_edge", -4.0}});

    REQUIRE_FALSE(command.execute(project));
    REQUIRE(command.getErrorMessage().find("before beat zero") != std::string::npos);
    REQUIRE(command.getErrorMessage().find("nothing moved") != std::string::npos);
    REQUIRE(findRegion(project, "rgn_edge").second->startBeat == Approx(2.0));
    REQUIRE(findRegion(project, "rgn_safe").second->startBeat == Approx(12.0));
}

TEST_CASE("F45 s1 rubber-band selection drives the production nudge shortcut", "[f45][f45_sitting1][gui]")
{
    ProjectState project;
    Track first; first.id = "trk_1"; first.type = TrackType::Midi;
    first.regions = {region("rgn_1", 4.0), region("rgn_2", 8.0)};
    Track second; second.id = "trk_2"; second.type = TrackType::Midi;
    second.regions = {region("rgn_3", 6.0), region("rgn_outside", 24.0)};
    project.tracks = {first, second};
    auto engine = TestFixtures::makeEngine();
    UndoStack undo;
    auto main = TestFixtures::makeMainComponent(project, *engine, undo, {.width = 1280, .height = 720});
    const auto geometries = main->collectGeometries();
    const auto& firstTrack = geometries.at("trk_1");
    const auto& thirdRegion = geometries.at("rgn_3");
    const auto start = juce::Point<float>(geometries.at("rgn_1")[0] - 8.0f, firstTrack[1] + 2.0f);
    const auto finish = juce::Point<float>(geometries.at("rgn_2")[0] + geometries.at("rgn_2")[2] + 4.0f,
                                           thirdRegion[1] + thirdRegion[3] - 2.0f);
    main->mouseDown(mouseEvent(*main, start, start, juce::ModifierKeys::leftButtonModifier));
    main->mouseDrag(mouseEvent(*main, finish, start, juce::ModifierKeys::leftButtonModifier));
    main->mouseUp(mouseEvent(*main, finish, start, juce::ModifierKeys::noModifiers));

    REQUIRE(project.selection.selectedRegionIds.size() == 3);
    main->getSnapComboForTest().setSelectedId(1, juce::dontSendNotification);
    REQUIRE(main->keyPressed(juce::KeyPress(juce::KeyPress::rightKey)));
    REQUIRE(findRegion(project, "rgn_1").second->startBeat == Approx(8.0));
    REQUIRE(findRegion(project, "rgn_2").second->startBeat == Approx(12.0));
    REQUIRE(findRegion(project, "rgn_3").second->startBeat == Approx(10.0));
    REQUIRE(findRegion(project, "rgn_outside").second->startBeat == Approx(24.0));
    REQUIRE(undo.undo(project));
    REQUIRE(findRegion(project, "rgn_1").second->startBeat == Approx(4.0));
}
