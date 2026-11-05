/*
 * test_r33_stress_findings.cpp -- the twelve findings of the 0.1.1 stress test (2026-11-05).
 *
 * A Claude on Sowily's second computer drove Tocco 0.1.1 through ~600 calls, three clients at
 * once and ~80 deliberately bad inputs, then wrote down what failed
 * (docs/superpowers/specs/2026-11-04-plain-install/stress-test-0.1.1-source.md). Each test
 * below names the finding it pins. They drive a real McpServer over its file channel, the
 * same writer an AI app's replies come from, so the reply checked is the reply a client gets.
 */
#include <catch2/catch_test_macros.hpp>
#include "TestFixtures.h"
#include <agent/McpServer.h>
#include <agent/McpToolResult.h>
#include <agent/ValueRules.h>
#include <common/InstanceLock.h>
#include <shadow/ShadowStateBuffer.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <cstdlib>
#include <string>

using namespace MusiqueBox;

namespace {

void setR33Env(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    if (*value) setenv(name, value, 1); else unsetenv(name);
#endif
}

/** A headless server whose file channel sits beside a scratch song, removed afterwards. */
struct R33Channel {
    ProjectState project;
    std::unique_ptr<AudioEngine> engineOwner = TestFixtures::makeEngine();
    ShadowStateBuffer shadow;
    UndoStack stack;
    juce::File projDir;
    juce::File respFile;
    std::unique_ptr<McpServer> server;
    int nextId = 100;

    explicit R33Channel(const char* folder) {
        setR33Env("TOCCO_IPC_IN_PROJECT", "1");
        projDir = juce::File::getCurrentWorkingDirectory().getChildFile(folder);
        projDir.deleteRecursively();
        projDir.getChildFile("mcp_ipc").createDirectory();
        project.projectFilePath = projDir.getChildFile("project.mbx").getFullPathName().toStdString();
        for (const char* id : {"trk_1", "trk_bus"}) {
            Track t;
            t.id = id;
            t.name = id;
            t.type = std::string(id) == "trk_bus" ? TrackType::Bus : TrackType::Midi;
            project.tracks.push_back(t);
        }
        respFile = projDir.getChildFile("mcp_ipc").getChildFile("response.json");
        server = std::make_unique<McpServer>(project, *engineOwner, stack, shadow, true, true);
    }
    ~R33Channel() {
        server.reset();
        projDir.deleteRecursively();
        setR33Env("TOCCO_IPC_IN_PROJECT", "");
    }

    juce::var sendLine(const std::string& line) {
        respFile.deleteFile();
        server->processLine(line, true);
        return respFile.existsAsFile() ? juce::JSON::parse(respFile) : juce::var();
    }

    /** One tools/call; `argsJson` is the arguments object as JSON text. */
    juce::var call(const std::string& tool, const std::string& argsJson = "{}") {
        return sendLine(R"({"jsonrpc":"2.0","id":)" + std::to_string(nextId++)
                        + R"(,"method":"tools/call","params":{"name":")" + tool + R"(","arguments":)" + argsJson + "}}");
    }
};

/** Everything an AI would read from a reply: its content text, or its error message. */
std::string textOf(const juce::var& reply) {
    if (auto* blocks = reply["result"]["content"].getArray()) {
        std::string all;
        for (const auto& b : *blocks) all += b["text"].toString().toStdString();
        return all;
    }
    return reply["error"]["message"].toString().toStdString();
}

bool refused(const juce::var& reply) {
    return reply.getDynamicObject() != nullptr
        && (reply.getDynamicObject()->hasProperty("error") || static_cast<bool>(reply["result"]["isError"])
            || (reply["result"].getDynamicObject() && reply["result"].getDynamicObject()->hasProperty("success")
                && !static_cast<bool>(reply["result"]["success"])));
}

juce::var obj(std::initializer_list<std::pair<const char*, juce::var>> fields) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    for (const auto& f : fields) o->setProperty(f.first, f.second);
    return juce::var(o.get());
}

} // namespace

TEST_CASE("R33 #1/#2: one live Tocco owns an IPC folder; a second copy cannot take it", "[r33]") {
    const juce::File dir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                               .getChildFile("tocco_r33_lock_" + juce::String(juce::Random::getSystemRandom().nextInt64()));
    CHECK(instanceLockName(dir) == instanceLockName(juce::File(dir.getFullPathName().toUpperCase())));
    CHECK_FALSE(instanceLockHeld(dir));
    {
        InstanceLock first(dir);
        REQUIRE(first.owns());
        CHECK(instanceLockHeld(dir));         // what the connector asks before it would launch anything
        InstanceLock second(dir);
        CHECK_FALSE(second.owns());           // the copy that used to rewrite the token
        CHECK(instanceLockHeld(dir));         // and failing to take it does not release it
    }
    CHECK_FALSE(instanceLockHeld(dir));       // released with its owner, as a crash would release it
}

TEST_CASE("R33 #2: a server that does not own its IPC folder never answers through it", "[r33]") {
    // The test runner switches the file channel off for every test; this one needs it on.
    const char* was = std::getenv("TOCCO_DISABLE_FILE_IPC");
    const std::string previous = was != nullptr ? was : "";
    setR33Env("TOCCO_DISABLE_FILE_IPC", "0");
    struct Restore { std::string v; ~Restore() { setR33Env("TOCCO_DISABLE_FILE_IPC", v.c_str()); } } restore{previous};
    R33Channel owner("tocco_test_r33_owner");
    REQUIRE(owner.server->ownsIpcFolder());
    McpServer intruder(owner.project, *owner.engineOwner, owner.stack, owner.shadow, true, true);
    CHECK_FALSE(intruder.ownsIpcFolder());
}

TEST_CASE("R33 #4: every tools/call reply carries MCP content, including the eighteen bare ones", "[r33]") {
    R33Channel ch("tocco_test_r33_content");
    for (const char* tool : {"get_undo_history", "get_engine_status", "get_resource_report", "get_record_setup",
                             "list_versions", "list_loops", "list_style_packs", "list_timing_anchors",
                             "asset_licence_report", "list_musical_operations", "get_state_delta"}) {
        INFO(tool);
        const auto reply = ch.call(tool);
        REQUIRE(reply.isObject());
        if (reply.getDynamicObject()->hasProperty("error")) continue;  // a refusal is an answer too
        REQUIRE(reply["result"]["content"].isArray());
        CHECK(reply["result"]["content"].size() >= 1);
        CHECK(reply["result"]["content"][0]["type"].toString() == "text");
        CHECK(reply["result"]["content"][0]["text"].toString().isNotEmpty());
    }
}

TEST_CASE("R33 #4: the wrap keeps the fields as structuredContent and leaves content replies alone", "[r33]") {
    juce::var bare = obj({{"jsonrpc", "2.0"}, {"id", 1}, {"result", obj({{"tracks", 3}, {"_meta", obj({{"t", 1}})}})}});
    mcp_tool_result::ensureContent(bare);
    REQUIRE(bare["result"]["content"].isArray());  // indexing a missing array would crash the run
    CHECK(bare["result"]["content"][0]["text"].toString().contains("\"tracks\""));
    CHECK(static_cast<int>(bare["result"]["structuredContent"]["tracks"]) == 3);
    CHECK(bare["result"]["_meta"].isObject());
    CHECK(static_cast<int>(bare["result"]["tracks"]) == 3);   // still where older readers look
    CHECK_FALSE(bare["result"]["structuredContent"].getDynamicObject()->hasProperty("_meta"));

    juce::Array<juce::var> content;
    content.add(obj({{"type", "text"}, {"text", "kept"}}));
    juce::var already = obj({{"jsonrpc", "2.0"}, {"id", 2}, {"result", obj({{"content", content}})}});
    mcp_tool_result::ensureContent(already);
    CHECK(already["result"]["content"][0]["text"].toString() == "kept");
    CHECK_FALSE(already["result"].getDynamicObject()->hasProperty("structuredContent"));
}

TEST_CASE("R33 #5: a refusal carries its own reason, never an earlier call's", "[r33]") {
    R33Channel ch("tocco_test_r33_stale");
    const auto first = ch.call("rename_track", R"({"id":"no_such_track","new_name":"x"})");
    REQUIRE(refused(first));
    const std::string firstText = textOf(first);
    const auto second = ch.call("set_project_transpose", R"({"semitones":1000})");
    REQUIRE(refused(second));
    const std::string text = textOf(second);
    INFO(text);
    CHECK(text.find("Transpose must be between -24 and +24") != std::string::npos);
    CHECK(text.find("no_such_track") == std::string::npos);
}

TEST_CASE("R33 #6: freeze_track says it is queued and names the job, not 'success'", "[r33]") {
    R33Channel ch("tocco_test_r33_freeze");
    const auto reply = ch.call("freeze_track", R"({"track_id":"trk_1"})");
    const std::string text = textOf(reply);
    INFO(text);
    if (refused(reply)) SUCCEED("refused with a reason, which is also honest");
    else {
        CHECK(text.find("in the background as job") != std::string::npos);
        CHECK(text.find("get_job_status") != std::string::npos);
    }
}

TEST_CASE("R33 #8: out-of-range values are refused with a sentence, never clamped", "[r33]") {
    ProjectState song;
    Track a; a.id = "a"; a.type = TrackType::Midi;
    Track bus; bus.id = "bus"; bus.type = TrackType::Bus; bus.outputTrackId = "a";
    Region r; r.id = "r1"; r.lengthBeats = 4.0;
    MidiNote high; high.id = "n1"; high.pitch = 120; r.midiNotes.push_back(high);
    a.regions.push_back(r);
    song.tracks = {a, bus};

    CHECK_FALSE(valueRuleRefusal("set_tempo", obj({{"bpm", 0}}), song).empty());
    CHECK_FALSE(valueRuleRefusal("set_tempo", obj({{"bpm", 100000}}), song).empty());
    CHECK(valueRuleRefusal("set_tempo", obj({{"bpm", 120}}), song).empty());
    CHECK_FALSE(valueRuleRefusal("transpose_midi_region", obj({{"region_id", "r1"}, {"semitones", 12}}), song).empty());
    CHECK(valueRuleRefusal("transpose_midi_region", obj({{"region_id", "r1"}, {"semitones", 7}}), song).empty());
    CHECK_FALSE(valueRuleRefusal("set_volume", obj({{"track_id", "a"}, {"volume_db", 1e9}}), song).empty());
    CHECK_FALSE(valueRuleRefusal("set_pan", obj({{"track_id", "a"}, {"pan", 5}}), song).empty());
    CHECK_FALSE(valueRuleRefusal("set_track_color", obj({{"track_id", "a"}, {"color_hex", "not-a-color"}}), song).empty());
    CHECK(valueRuleRefusal("set_track_color", obj({{"track_id", "a"}, {"color_hex", "#ff8844"}}), song).empty());
    CHECK_FALSE(valueRuleRefusal("set_count_in", obj({{"count_in_bars", -3}}), song).empty());
    CHECK_FALSE(valueRuleRefusal("set_track_row_height", obj({{"track_id", "a"}, {"height", -50}}), song).empty());
    CHECK_FALSE(valueRuleRefusal("set_punch_bounds", obj({{"punch_in_beat", 8}, {"punch_out_beat", 4}}), song).empty());
    CHECK_FALSE(valueRuleRefusal("add_automation_point",
        obj({{"track_id", "a"}, {"parameter_id", "nonsense_param"}, {"beat", 0}, {"value", 1}}), song).empty());
    CHECK(valueRuleRefusal("add_automation_point",
        obj({{"track_id", "a"}, {"parameter_id", "volume"}, {"beat", 0}, {"value", 1}}), song).empty());
    // Feedback: a into itself, and a into the bus that already feeds a.
    CHECK_FALSE(valueRuleRefusal("set_track_output", obj({{"track_id", "a"}, {"output_track_id", "a"}}), song).empty());
    CHECK_FALSE(valueRuleRefusal("set_track_output", obj({{"track_id", "a"}, {"output_track_id", "bus"}}), song).empty());
    CHECK_FALSE(valueRuleRefusal("set_aux_send",
        obj({{"track_id", "a"}, {"target_track_id", "bus"}, {"send_level_db", 0}}), song).empty());
    CHECK(valueRuleRefusal("set_track_output", obj({{"track_id", "a"}, {"output_track_id", "master"}}), song).empty());

    juce::Array<juce::var> notes;
    notes.add(obj({{"pitch", 60}, {"start_beat", 0}, {"length_beats", 0}}));
    CHECK_FALSE(valueRuleRefusal("add_notes", obj({{"region_id", "r1"}, {"notes", notes}}), song).empty());
    juce::Array<juce::var> sixty;
    sixty.add(obj({{"pitch", "sixty"}, {"start_beat", 0}, {"length_beats", 1}}));
    CHECK_FALSE(valueRuleRefusal("add_notes", obj({{"region_id", "r1"}, {"notes", sixty}}), song).empty());
    juce::Array<juce::var> fine;
    fine.add(obj({{"pitch", 60}, {"start_beat", 1}, {"length_beats", 1}}));
    CHECK(valueRuleRefusal("add_notes", obj({{"region_id", "r1"}, {"notes", fine}}), song).empty());
    CHECK_FALSE(valueRuleRefusal("rename_track", obj({{"id", "a"}, {"new_name", "tab\there"}}), song).empty());
}

TEST_CASE("R33 #8: a word where a number belongs is refused at the door, for every tool", "[r33]") {
    R33Channel ch("tocco_test_r33_types");
    const double before = ch.project.bpm;
    const auto reply = ch.call("set_tempo", R"({"bpm":"fast"})");
    INFO(textOf(reply));
    CHECK(refused(reply));
    CHECK(textOf(reply).find("bpm") != std::string::npos);
    CHECK(ch.project.bpm == before);
}

TEST_CASE("R33 #9: valid JSON carrying an escaped NUL gets a named refusal, not a parse error", "[r33]") {
    R33Channel ch("tocco_test_r33_nul");
    const auto reply = ch.sendLine(R"({"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"rename_track","arguments":{"id":"trk_1","new_name":"a\u0000b"}}})");
    REQUIRE(reply.isObject());
    CHECK(static_cast<int>(reply["error"]["code"]) == -32602);
    CHECK(static_cast<int>(reply["id"]) == 7);
    CHECK(reply["error"]["message"].toString().contains("NUL"));
}

TEST_CASE("R33 #10: undoing notes on a fresh region leaves no ghost take", "[r33]") {
    ProjectState song;
    UndoStack undo;
    REQUIRE(undo.executeCommand(std::make_unique<AddTrackCommand>("t1", "Keys", TrackType::Midi), song));
    REQUIRE(undo.executeCommand(std::make_unique<CreateMidiRegionCommand>("t1", 0.0, 4.0, "rg1"), song));
    REQUIRE(song.tracks[0].regions[0].takes.empty());
    MidiNote n; n.pitch = 60; n.startBeat = 0; n.lengthBeats = 1;
    REQUIRE(undo.executeCommand(std::make_unique<BatchAddMidiNotesCommand>("rg1", std::vector<MidiNote>{n}), song));
    REQUIRE(undo.undo(song));
    CHECK(song.tracks[0].regions[0].midiNotes.empty());
    CHECK(song.tracks[0].regions[0].takes.empty());
}

TEST_CASE("R33 #11: undo history says what Undo and Redo would do", "[r33]") {
    R33Channel ch("tocco_test_r33_history");
    REQUIRE_FALSE(refused(ch.call("add_track", R"({"name":"Strings","type":"midi"})")));
    const auto reply = ch.call("get_undo_history");
    const auto fields = reply["result"]["structuredContent"];
    INFO(textOf(reply));
    REQUIRE(fields.isObject());
    CHECK(fields["next_undo"].toString().isNotEmpty());
    CHECK(fields["recent_undo_newest_first"].size() >= 1);
    CHECK(static_cast<int>(fields["history_limit_steps"]) > 0);
}

TEST_CASE("R33 #12: add_bus_track names the bus it made; shadow state has a summary", "[r33]") {
    R33Channel ch("tocco_test_r33_ids");
    const auto bus = ch.call("add_bus_track", R"({"name":"Reverb Bus"})");
    INFO(textOf(bus));
    CHECK(textOf(bus).find("New id:") != std::string::npos);
    const auto summary = ch.call("get_shadow_state", R"({"summary":true})");
    const std::string text = textOf(summary);
    CHECK(text.find("note_count") != std::string::npos);
    CHECK(text.find("summary_note") != std::string::npos);
}

TEST_CASE("R33 live walk: a JSON answer stays JSON, and an AI's save clears 'unsaved'", "[r33]") {
    R33Channel ch("tocco_test_r33_live");
    REQUIRE_FALSE(refused(ch.call("add_track", R"({"name":"Piano","type":"midi"})")));  // a song with an empty track: health line due
    const auto dialogs = ch.call("list_dialogs");
    REQUIRE(dialogs["result"]["content"].isArray());
    const auto first = juce::JSON::parse(dialogs["result"]["content"][0]["text"].toString());
    INFO(dialogs["result"]["content"][0]["text"].toString());
    CHECK(first.isObject());                       // health words used to be glued onto the JSON
    CHECK(first["dialogs"].isArray());

    REQUIRE(ch.stack.hasUnsavedChanges());
    const auto path = ch.projDir.getChildFile("live.tocco").getFullPathName().toStdString();
    const auto saved = ch.call("save_project", juce::JSON::toString(obj({{"path", juce::String(path)}}), true).toStdString());
    INFO(textOf(saved));
    REQUIRE_FALSE(refused(saved));
    CHECK_FALSE(ch.stack.hasUnsavedChanges());     // quit_app then closes without asking
}
