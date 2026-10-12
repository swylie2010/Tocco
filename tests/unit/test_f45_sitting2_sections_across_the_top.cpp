#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include <agent/McpServer.h>
#include <engine/AudioEngine.h>
#include <shadow/ShadowState.h>
#include <shadow/ShadowStateBuffer.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <ui/MainComponent.h>

#include "TestFixtures.h"

using namespace MusiqueBox;
using Catch::Approx;

namespace {
Region sectionRegion(std::string id, double beat)
{
    Region result; result.id = std::move(id); result.type = RegionType::Midi;
    result.startBeat = beat; result.lengthBeats = 2.0; return result;
}

juce::MouseEvent sectionMouseEvent(MainComponent& component, juce::Point<float> position,
                                   juce::Point<float> original, juce::ModifierKeys modifiers)
{
    const auto source = juce::Desktop::getInstance().getMainMouseSource();
    const auto now = juce::Time::getCurrentTime();
    return {source, position, modifiers, 1.0f, 0, 0, 0, 0, &component, &component,
            now, original, now, 1, position != original};
}
}

TEST_CASE("F45 s2 moves a section and all of its timeline content atomically", "[f45][f45_sitting2]")
{
    ProjectState project;
    project.sections.push_back({"section_1", "Verse", 8.0, 16.0});
    Track track; track.id = "trk_1"; track.type = TrackType::Midi;
    track.regions = {sectionRegion("before", 4.0), sectionRegion("inside", 12.0), sectionRegion("edge", 24.0)};
    track.automationLanes.push_back({"volume", {{"ap_1", 10.0, -12.0f, "linear"}, {"ap_2", 28.0, 0.0f, "linear"}}});
    project.tracks.push_back(track);
    project.tempoMap.events.push_back({"te_1", 16.0, 130.0, TempoCurveType::Step});
    project.songAnalysis.sectionMarkers.push_back({"marker_1", "Verse", 0.0, 20.0});
    UndoStack undo;

    REQUIRE(undo.executeCommand(std::make_unique<MoveSectionCommand>("section_1", 24.0), project));
    REQUIRE(project.sections.front().startBeat == Approx(24.0));
    REQUIRE(findRegion(project, "inside").second->startBeat == Approx(28.0));
    REQUIRE(findRegion(project, "before").second->startBeat == Approx(4.0));
    REQUIRE(findRegion(project, "edge").second->startBeat == Approx(24.0));
    REQUIRE(project.tracks.front().automationLanes.front().points.front().beat == Approx(26.0));
    REQUIRE(project.tempoMap.events.front().startBeat == Approx(32.0));
    REQUIRE(project.songAnalysis.sectionMarkers.front().beat == Approx(36.0));
    REQUIRE(undo.undo(project));
    REQUIRE(project.sections.front().startBeat == Approx(8.0));
    REQUIRE(findRegion(project, "inside").second->startBeat == Approx(12.0));
}

TEST_CASE("F45 s2 sections and the remembered delete choice survive save and reload", "[f45][f45_sitting2][serialization]")
{
    ProjectState project;
    project.sections = {{"section_7", "Intro", 0.0, 8.0}, {"section_8", "Verse", 8.0, 16.0}};
    project.nextSectionId = 9;
    project.sectionDeleteChoiceRemembered = true;
    project.deleteSectionContentsOnDelete = true;
    ProjectState restored;
    std::string error;
    REQUIRE(deserializeProject(serializeProject(project, 0.0, false), restored, &error));
    INFO(error);
    REQUIRE(restored.sections.size() == 2);
    REQUIRE(restored.sections[1].name == "Verse");
    REQUIRE(restored.sections[1].startBeat == Approx(8.0));
    REQUIRE(restored.sections[1].lengthBeats == Approx(16.0));
    REQUIRE(restored.nextSectionId == 9);
    REQUIRE(restored.sectionDeleteChoiceRemembered);
    REQUIRE(restored.deleteSectionContentsOnDelete);
}

TEST_CASE("F45 s2 detected markers become editable arrangement sections", "[f45][f45_sitting2]")
{
    ProjectState project;
    project.songAnalysis.hasAnalysis = true;
    project.songAnalysis.detectedBpm = 120.0;
    project.songAnalysis.sectionMarkers = {
        {"m1", "Intro", 0.0, 0.0}, {"m2", "Verse", 4.0, 8.0}, {"m3", "Chorus", 12.0, 24.0}};
    Track track; track.id = "trk_1"; track.regions.push_back(sectionRegion("long_song", 0.0));
    track.regions.front().lengthBeats = 40.0; project.tracks.push_back(track);
    AdoptAnalysisCommand command;
    REQUIRE(command.execute(project));
    REQUIRE(project.sections.size() == 3);
    REQUIRE(project.sections[0].startBeat == Approx(0.0));
    REQUIRE(project.sections[0].lengthBeats == Approx(8.0));
    REQUIRE(project.sections[1].lengthBeats == Approx(16.0));
    REQUIRE(project.sections[2].lengthBeats == Approx(16.0));
    REQUIRE(command.undo(project));
    REQUIRE(project.sections.empty());
}

TEST_CASE("F45 s2 dragging the production section strip creates one undoable span", "[f45][f45_sitting2][gui]")
{
    ProjectState project;
    auto engine = TestFixtures::makeEngine();
    UndoStack undo;
    auto main = TestFixtures::makeMainComponent(project, *engine, undo, {.width = 1280, .height = 720});
    const float y = main->getTopBarHeight() + 40.0f;
    const auto start = juce::Point<float>(350.0f, y); // beat 8 at the default transform
    const auto finish = juce::Point<float>(590.0f, y); // beat 24
    main->mouseDown(sectionMouseEvent(*main, start, start, juce::ModifierKeys::leftButtonModifier));
    main->mouseDrag(sectionMouseEvent(*main, finish, start, juce::ModifierKeys::leftButtonModifier));
    main->mouseUp(sectionMouseEvent(*main, finish, start, juce::ModifierKeys::noModifiers));

    REQUIRE(project.sections.size() == 1);
    REQUIRE(project.sections.front().startBeat == Approx(8.0));
    REQUIRE(project.sections.front().lengthBeats == Approx(16.0));
    REQUIRE(main->collectGeometries().contains(project.sections.front().id));
    REQUIRE(undo.undo(project));
    REQUIRE(project.sections.empty());
}

TEST_CASE("F45 s2 MCP publishes section and selection parity", "[f45][f45_sitting2][mcp]")
{
    ProjectState project;
    auto engine = TestFixtures::makeEngine();
    UndoStack undo;
    ShadowStateBuffer shadow;
    McpServer server(project, *engine, undo, shadow, true);
    REQUIRE_FALSE(server.getToolDescription("add_section").empty());
    REQUIRE_FALSE(server.getToolDescription("move_section").empty());
    REQUIRE_FALSE(server.getToolDescription("set_selection").empty());
    REQUIRE_FALSE(server.getToolDescription("batch_move_regions").empty());
    REQUIRE_FALSE(server.getToolDescription("set_automation_curve_shape").empty());
}
