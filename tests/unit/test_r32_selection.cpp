/*
 * test_r32_selection.cpp -- R32 bug 3: a deleted track must leave the selection.
 *
 * Found on 2026-11-03 on a real install, through MCP (add_track -> set_selection ->
 * delete_track -> get_shadow_state still listed the dead id) and in the GUI (a deleted
 * track stayed selected even after a new one was added). An AI that reads the selection
 * then works on something that no longer exists. Also: set_selection given both track_id
 * and track_ids stored the same id twice.
 */
#include <catch2/catch_test_macros.hpp>
#include "TestFixtures.h"
#include <agent/McpServer.h>
#include <shadow/ShadowStateBuffer.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>

using namespace MusiqueBox;

namespace {

/** A song with one MIDI track holding a region, a note and an automation point -- all selected. */
ProjectState songWithSelectedTrack() {
    ProjectState project;
    Track t;
    t.id = "trk_repro";
    t.name = "Repro";
    t.type = TrackType::Midi;
    Region r;
    r.id = "rgn_repro";
    MidiNote n;
    n.id = "note_repro";
    r.midiNotes.push_back(n);
    t.regions.push_back(r);
    AutomationLane lane;
    lane.parameterId = "volume";
    lane.points.push_back(AutomationPoint{"ap_repro", 0.0, 0.5f, "linear"});
    t.automationLanes.push_back(lane);
    project.tracks.push_back(t);
    Track keep;
    keep.id = "trk_keep";
    project.tracks.push_back(keep);
    project.selection.selectedTrackIds = {"trk_repro", "trk_keep"};
    project.selection.selectedRegionIds = {"rgn_repro"};
    project.selection.selectedNoteIds = {"note_repro"};
    project.selection.selectedAutomationPointIds = {"ap_repro"};
    return project;
}

bool contains(const std::vector<std::string>& ids, const std::string& id) {
    return std::find(ids.begin(), ids.end(), id) != ids.end();
}

} // namespace

TEST_CASE("R32 bug 3: deleting a track removes it, its regions, notes and points from the selection",
          "[r32][r32_selection]") {
    ProjectState project = songWithSelectedTrack();
    UndoStack stack;
    REQUIRE(stack.executeCommand(std::make_unique<DeleteTrackCommand>("trk_repro"), project));
    const auto& sel = project.selection;
    CHECK_FALSE(contains(sel.selectedTrackIds, "trk_repro"));
    CHECK(contains(sel.selectedTrackIds, "trk_keep"));        // another track's selection is untouched
    CHECK(sel.selectedRegionIds.empty());
    CHECK(sel.selectedNoteIds.empty());
    CHECK(sel.selectedAutomationPointIds.empty());

    // Undo brings the track back with the selection it had; Redo removes both again.
    REQUIRE(stack.undo(project));
    CHECK(contains(project.selection.selectedTrackIds, "trk_repro"));
    CHECK(contains(project.selection.selectedRegionIds, "rgn_repro"));
    REQUIRE(stack.redo(project));
    CHECK_FALSE(contains(project.selection.selectedTrackIds, "trk_repro"));
    CHECK(project.selection.selectedRegionIds.empty());
}

TEST_CASE("R32 bug 3: the 2026-11-03 MCP sequence leaves no dead id selected, and no id twice",
          "[r32][r32_selection]") {
#ifdef _WIN32
    _putenv_s("TOCCO_IPC_IN_PROJECT", "1");
#else
    setenv("TOCCO_IPC_IN_PROJECT", "1", 1);
#endif
    const juce::File projDir = juce::File::getCurrentWorkingDirectory().getChildFile("tocco_test_r32_selection");
    projDir.deleteRecursively();
    projDir.getChildFile("mcp_ipc").createDirectory();
    ProjectState project;
    project.projectFilePath = projDir.getChildFile("project.mbx").getFullPathName().toStdString();
    auto engineOwner = TestFixtures::makeEngine();
    ShadowStateBuffer shadow;
    UndoStack stack;
    {
        McpServer server(project, *engineOwner, stack, shadow, true, true);
        const juce::File resp = projDir.getChildFile("mcp_ipc").getChildFile("response.json");
        // Exactly what the AI sent on the second computer, as dispatch_command calls.
        auto send = [&](const juce::String& command, const juce::String& args) {
            resp.deleteFile();
            server.processLine(("{\"jsonrpc\":\"2.0\",\"id\":\"s\",\"method\":\"tools/call\",\"params\":{\"name\":\"dispatch_command\","
                                "\"arguments\":{\"command_name\":\"" + command + "\",\"arguments\":" + args + "}}}").toStdString(), true);
            return juce::JSON::parse(resp);
        };
        send("add_track", R"({"type":"midi","id":"trk_repro"})");
        send("set_selection", R"({"track_id":"trk_repro","track_ids":["trk_repro"]})");
        CHECK(project.selection.selectedTrackIds == std::vector<std::string>{"trk_repro"});   // once, not twice
        const auto deleted = send("delete_track", R"({"id":"trk_repro","confirm":true})");
        INFO(juce::JSON::toString(deleted).toStdString());
        CHECK(project.tracks.empty());
        CHECK(project.selection.selectedTrackIds.empty());
    }
    projDir.deleteRecursively();
#ifdef _WIN32
    _putenv_s("TOCCO_IPC_IN_PROJECT", "");
#else
    unsetenv("TOCCO_IPC_IN_PROJECT");
#endif
}