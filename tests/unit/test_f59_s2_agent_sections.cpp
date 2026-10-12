/** F59 stage 2, agent door: the same section edits through McpServer's own
 * tools/call entry point. Fixture: three 4-beat sections A [0,4) B [4,8)
 * C [8,12), each with one MIDI region whose note names it (60, 62, 64), plus a
 * region "pad" on another track running across the B/C edge.
 * Expected (hand-written): preview names pad as crossing and changes nothing;
 * reorder with the default policy refuses and names Pad; with
 * split_at_boundaries the order becomes A C B; duplicate_section inserts a copy
 * of C after it (A C C' B, B now at 12); an unknown crossing_policy is refused.
 */
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <agent/McpServer.h>
#include <shadow/ShadowState.h>
#include <shadow/ShadowStateBuffer.h>
#include <state/CommandVocabulary.h>
#include "TestFixtures.h"

using namespace MusiqueBox;
using Catch::Approx;

namespace {
ProjectState threeSections() {
    ProjectState song;
    Track keys; keys.id = "keys"; keys.name = "Keys"; keys.type = TrackType::Midi;
    Track pads; pads.id = "pads"; pads.name = "Pads"; pads.type = TrackType::Midi;
    const std::vector<std::tuple<std::string, double, int>> rows = {{"A", 0.0, 60}, {"B", 4.0, 62}, {"C", 8.0, 64}};
    for (const auto& [name, start, pitch] : rows) {
        song.sections.push_back({name, name, start, 4.0});
        Region r; r.id = "rgn_" + name; r.type = RegionType::Midi; r.startBeat = start; r.lengthBeats = 4.0;
        MidiNote n; n.id = "n_" + name; n.pitch = pitch; r.midiNotes.push_back(n);
        keys.regions.push_back(r);
    }
    Region pad; pad.id = "pad"; pad.name = "Pad"; pad.type = RegionType::Midi; pad.startBeat = 6.0; pad.lengthBeats = 4.0;
    pads.regions.push_back(pad);
    song.tracks = {keys, pads};
    song.nextSectionId = 1; song.nextRegionId = 100;
    return song;
}

std::string call(const std::string& tool, const std::string& argsJson) {
    return R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":{"name":")" + tool + R"(","arguments":)"
        + argsJson + "}}";
}

int pitchAt(const ProjectState& song, double start) {
    for (const auto& r : song.tracks[0].regions)
        if (std::abs(r.startBeat - start) < 1e-9 && !r.midiNotes.empty()) return r.midiNotes.front().pitch;
    return -1;
}
} // namespace

TEST_CASE("F59 s2: agent section tools reach the same commands", "[f59s2][agent][mcp]") {
    auto song = threeSections();
    auto engine = TestFixtures::makeEngine();
    UndoStack undo;
    ShadowStateBuffer shadow;
    McpServer server(song, *engine, undo, shadow, true);
    const auto before = serializeProject(song, 0.0, false);

    server.processLine(call("preview_section_edit", R"({"section_id":"C","action":"reorder","before_section_id":"B"})"));
    const auto preview = juce::JSON::parse(juce::String(undo.getLastResultMessage()));
    CHECK(static_cast<bool>(preview.getProperty("needs_crossing_policy", false)));
    REQUIRE(preview.getProperty("crossing_regions", {}).isArray());
    CHECK(preview.getProperty("crossing_regions", {})[0].toString() == "pad");
    CHECK(serializeProject(song, 0.0, false) == before); // a preview changes nothing

    server.processLine(call("reorder_section", R"({"section_id":"C","before_section_id":"B"})"));
    CHECK(undo.getLastErrorMsg().find("'Pad (Pads)'") != std::string::npos);
    CHECK(serializeProject(song, 0.0, false) == before);

    server.processLine(call("reorder_section", R"({"section_id":"C","before_section_id":"B","crossing_policy":"bogus"})"));
    CHECK(undo.getLastErrorMsg().find("'bogus'") != std::string::npos);

    server.processLine(call("reorder_section",
        R"({"section_id":"C","before_section_id":"B","crossing_policy":"split_at_boundaries"})"));
    CHECK(pitchAt(song, 0.0) == 60);
    CHECK(pitchAt(song, 4.0) == 64); // C now second
    CHECK(pitchAt(song, 8.0) == 62); // B now third

    server.processLine(call("duplicate_section", R"({"section_id":"C"})"));
    CHECK(pitchAt(song, 4.0) == 64);
    CHECK(pitchAt(song, 8.0) == 64); // the inserted copy
    CHECK(pitchAt(song, 12.0) == 62); // B pushed later by one section
    REQUIRE(song.sections.size() == 4);
}
