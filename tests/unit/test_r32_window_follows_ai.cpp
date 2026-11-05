/*
 * test_r32_window_follows_ai.cpp -- the window must show what the AI changed, at once.
 *
 * Sowily, 2026-11-04: "the app is the touchpoint between human and ai ... a space where we
 * can both see and understand the changes we make." On his second computer the same day:
 *   - after two add_track calls back to back, the second track's header stayed blank until
 *     he clicked in that space (its notes were visible the whole time);
 *   - after "Restore Last Session" he saw an empty track that the AI's list_tracks never had.
 * These tests drive the real MainComponent off screen, change the song the way the agent
 * does (commands on the undo stack, then the window's own timer tick), and check the left
 * column has exactly one drawn header per real track -- no missing tile, no ghost tile.
 */
#include <catch2/catch_test_macros.hpp>
#include "TestFixtures.h"
#include <engine/AudioEngine.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <ui/MainComponent.h>
#include <ui/TrackHeaderComponent.h>
#include <agent/McpServer.h>
#include <shadow/ShadowStateBuffer.h>
#include <set>

using namespace MusiqueBox;

namespace {

/** How many distinct colours a tile's own pixels hold: a blank tile is one flat colour. */
int distinctColours(juce::Component& tile) {
    const juce::Image img = tile.createComponentSnapshot(tile.getLocalBounds(), true, 1.0f);
    std::set<juce::uint32> seen;
    for (int y = 0; y < img.getHeight(); y += 2)
        for (int x = 0; x < img.getWidth(); x += 2) seen.insert(img.getPixelAt(x, y).getARGB());
    return static_cast<int>(seen.size());
}

/** Every real track has a sized, visible tile carrying its id; no extra tiles exist. */
void requireOneHeaderPerTrack(MainComponent& ui, const ProjectState& project) {
    for (size_t i = 0; i < project.tracks.size(); ++i) {
        auto* tile = ui.trackHeaderTileForTest(static_cast<int>(i));
        INFO("track " << i << " (" << project.tracks[i].id << ")");
        REQUIRE(tile != nullptr);
        CHECK(tile->trackId() == project.tracks[i].id);
        CHECK(tile->isVisible());
        CHECK(tile->getHeight() > 0);
        CHECK(tile->getWidth() > 0);
        CHECK(distinctColours(*tile) > 3);   // something is drawn: name, buttons, meter
    }
    CHECK(ui.trackHeaderTileForTest(static_cast<int>(project.tracks.size())) == nullptr);   // no ghost
}

std::unique_ptr<MainComponent> openWindow(ProjectState& project, AudioEngine& engine, UndoStack& undo) {
    auto ui = TestFixtures::makeMainComponent(project, engine, undo);
    ui->setVisible(true);
    ui->setSize(1280, 720);
    ui->resized();
    ui->timerCallback();
    return ui;
}

} // namespace

TEST_CASE("R32: two tracks an AI adds back to back both get a drawn header on the next tick",
          "[r32][r32_window][gui]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    UndoStack undo;
    auto ui = openWindow(project, *engineOwner, undo);

    // Exactly what add_track does for the agent, twice, with no tick in between.
    REQUIRE(undo.executeCommand(std::make_unique<AddTrackCommand>("trk_piano", "Piano", TrackType::Midi), project));
    REQUIRE(undo.executeCommand(std::make_unique<AddTrackCommand>("trk_melody", "Melody", TrackType::Midi), project));
    ui->timerCallback();
    requireOneHeaderPerTrack(*ui, project);
}

TEST_CASE("R32: reopening a song with fewer tracks leaves no ghost header", "[r32][r32_window][gui]") {
    const juce::File dir = juce::File::getCurrentWorkingDirectory().getChildFile("tocco_test_r32_window");
    dir.deleteRecursively();
    dir.createDirectory();
    const juce::File emptySong = dir.getChildFile("empty.tocco");
    {
        ProjectState empty;
        UndoStack emptyHistory;
        SaveProjectCommand save(emptySong.getFullPathName().toStdString(), &emptyHistory);
        REQUIRE(save.execute(empty));
    }

    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    UndoStack undo;
    auto ui = openWindow(project, *engineOwner, undo);
    REQUIRE(undo.executeCommand(std::make_unique<AddTrackCommand>("trk_1", "Old", TrackType::Midi), project));
    ui->timerCallback();
    REQUIRE(ui->trackHeaderTileForTest(0) != nullptr);

    // What "Restore Last Session" does: open the saved file into this window.
    REQUIRE(ui->loadProjectFromFile(emptySong));
    ui->timerCallback();
    INFO("tracks in the song after reopening: " << project.tracks.size());
    requireOneHeaderPerTrack(*ui, project);
    ui.reset();
    dir.deleteRecursively();
}

namespace {

/** The agent's real route into the song: McpServer.processLine over the file channel. */
struct AgentRoute {
    juce::File dir;
    ShadowStateBuffer shadow;
    std::unique_ptr<McpServer> server;
    AgentRoute(ProjectState& project, AudioEngine& engine, UndoStack& undo, const char* folder) {
#ifdef _WIN32
        _putenv_s("TOCCO_IPC_IN_PROJECT", "1");
#endif
        dir = juce::File::getCurrentWorkingDirectory().getChildFile(folder);
        dir.deleteRecursively();
        dir.getChildFile("mcp_ipc").createDirectory();
        project.projectFilePath = dir.getChildFile("song.tocco").getFullPathName().toStdString();
        server = std::make_unique<McpServer>(project, engine, undo, shadow, true, true);
    }
    ~AgentRoute() {
        server.reset();
        dir.deleteRecursively();
#ifdef _WIN32
        _putenv_s("TOCCO_IPC_IN_PROJECT", "");
#endif
    }
    void command(const juce::String& name, const juce::String& args) {
        server->processLine(("{\"jsonrpc\":\"2.0\",\"id\":\"w\",\"method\":\"tools/call\",\"params\":{\"name\":\"dispatch_command\","
                             "\"arguments\":{\"command_name\":\"" + name + "\",\"arguments\":" + args + "}}}").toStdString(), true);
    }
};

} // namespace

TEST_CASE("R32: tracks an AI adds through Tocco's agent route all get headers (11-04, second computer)",
          "[r32][r32_window][gui]") {
    ProjectState project;
    auto engineOwner = TestFixtures::makeEngine();
    UndoStack undo;
    auto ui = openWindow(project, *engineOwner, undo);
    AgentRoute agent(project, *engineOwner, undo, "tocco_test_r32_window_agent");

    agent.command("add_track", R"({"type":"midi","id":"trk_piano","name":"Piano"})");
    ui->timerCallback();   // the window may tick between the two calls ...
    agent.command("add_track", R"({"type":"midi","id":"trk_melody","name":"Melody"})");
    ui->timerCallback();   // ... and must still build the second header
    REQUIRE(project.tracks.size() == 2);
    requireOneHeaderPerTrack(*ui, project);

    // A track the AI deletes must not leave a ghost header the AI cannot see.
    agent.command("delete_track", R"({"id":"trk_piano","confirm":true})");
    ui->timerCallback();
    REQUIRE(project.tracks.size() == 1);
    requireOneHeaderPerTrack(*ui, project);
}