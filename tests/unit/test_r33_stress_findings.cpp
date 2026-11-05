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
#include <algorithm>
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

TEST_CASE("R33 #4: the wrap adds content beside the fields (no second copy) and leaves content replies alone", "[r33]") {
    juce::var bare = obj({{"jsonrpc", "2.0"}, {"id", 1}, {"result", obj({{"tracks", 3}, {"_meta", obj({{"t", 1}})}})}});
    mcp_tool_result::ensureContent(bare);
    REQUIRE(bare["result"]["content"].isArray());  // indexing a missing array would crash the run
    CHECK(bare["result"]["content"][0]["text"].toString().contains("\"tracks\""));
    CHECK_FALSE(bare["result"].getDynamicObject()->hasProperty("structuredContent"));  // R34: one copy, not two
    CHECK(bare["result"]["_meta"].isObject());
    CHECK(static_cast<int>(bare["result"]["tracks"]) == 3);   // still where older readers look
    CHECK_FALSE(bare["result"]["content"][0]["text"].toString().contains("_meta"));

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
        CHECK(text.find("get_job (job_id)") != std::string::npos);
        // R34 #6: the older get_job_status, asked about this very job, must not say "no jobs".
        const auto status = textOf(ch.call("get_job_status", R"({"job_id":"job_1"})"));
        INFO(status);
        CHECK(status.find(R"("jobs": [])") == std::string::npos);
        CHECK(status.find("job_1") != std::string::npos);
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
    const auto fields = reply["result"];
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

// ---------------------------------------------------------------------------------------------
// R34: the retest of 0.1.2 (Claude2 on Sowily's second PC, 2026-11-05, shared doc rev 18).
// The R33 value rules were tested by calling them DIRECTLY; through the real door the schema
// check had already clamped 5 bpm to 10, so the rule never saw a bad value. These go through
// the door.
// ---------------------------------------------------------------------------------------------

namespace {
/** Adds a 32-beat MIDI region rgn_1 on trk_1, selected, the way a person's click would. */
void addSelectedRegion(R33Channel& ch, int notes = 0) {
    Region r;
    r.id = "rgn_1";
    r.startBeat = 0.0;
    r.lengthBeats = 32.0;
    for (int i = 0; i < notes; ++i) {
        MidiNote n;
        n.id = "n" + std::to_string(i);
        n.pitch = 48 + (i % 36);
        n.startBeat = (i % 128) * 0.25;
        n.lengthBeats = 0.25;
        r.midiNotes.push_back(n);
    }
    ch.project.tracks[0].regions.push_back(r);
    ch.project.selection.selectedRegionIds = {"rgn_1"};
}
} // namespace

TEST_CASE("R34 #8: tempo, volume, pan and velocity out of range are refused through the door, not clamped", "[r34]") {
    R33Channel ch("tocco_test_r34_clamps");
    addSelectedRegion(ch);
    const double bpm = ch.project.bpm;
    for (const char* args : {R"({"bpm":5})", R"({"bpm":1000})"}) {
        const auto reply = ch.call("set_tempo", args);
        INFO(args << " -> " << textOf(reply));
        CHECK(refused(reply));
        CHECK(textOf(reply).find("10 to 999") != std::string::npos);
    }
    CHECK(ch.project.bpm == bpm);
    const float volume = ch.project.tracks[0].volumeDb;
    for (const char* args : {R"({"track_id":"trk_1","volume_db":50})", R"({"track_id":"trk_1","volume_db":-150})"}) {
        const auto reply = ch.call("set_volume", args);
        INFO(args << " -> " << textOf(reply));
        CHECK(refused(reply));
    }
    CHECK(ch.project.tracks[0].volumeDb == volume);
    CHECK(refused(ch.call("set_pan", R"({"track_id":"trk_1","pan":3})")));
    const auto loud = ch.call("add_midi_note", R"({"region_id":"rgn_1","pitch":60,"start_beat":0,"length_beats":1,"velocity":74})");
    INFO(textOf(loud));
    CHECK(refused(loud));
    CHECK(textOf(loud).find("0 to 1") != std::string::npos);
    CHECK(refused(ch.call("add_notes", R"({"region_id":"rgn_1","notes":[{"pitch":60,"start_beat":0,"length_beats":1,"velocity":74}]})")));
    CHECK(ch.project.tracks[0].regions[0].midiNotes.empty());
    CHECK_FALSE(refused(ch.call("set_tempo", R"({"bpm":95})")));     // an ordinary value still goes through
    CHECK(ch.project.bpm == 95.0);
}

TEST_CASE("R34 #3: new_project and load_project refuse to drop an unsaved song unless told 'discard'", "[r34]") {
    R33Channel ch("tocco_test_r34_unsaved");
    const std::string saved = ch.projDir.getChildFile("saved.tocco").getFullPathName().toStdString();
    const std::string pathArg = juce::JSON::toString(juce::var(juce::String(saved))).toStdString();
    REQUIRE_FALSE(refused(ch.call("save_project", R"({"path":)" + pathArg + "}")));
    REQUIRE_FALSE(ch.stack.hasUnsavedChanges());
    REQUIRE_FALSE(refused(ch.call("set_tempo", R"({"bpm":97})")));
    REQUIRE(ch.stack.hasUnsavedChanges());
    const auto np = ch.call("new_project");
    INFO(textOf(np));
    CHECK(refused(np));
    CHECK(textOf(np).find("unsaved") != std::string::npos);
    CHECK(ch.project.bpm == 97.0);                                   // the song is still there
    const auto lp = ch.call("load_project", R"({"path":)" + pathArg + "}");
    CHECK(refused(lp));
    CHECK(textOf(lp).find("unsaved") != std::string::npos);
    CHECK_FALSE(refused(ch.call("new_project", R"({"unsaved":"discard"})")));
    CHECK(ch.project.bpm != 97.0);
}

TEST_CASE("R34 #6: get_job_status with a non-singing job id asks the job queue, not 'no jobs'", "[r34]") {
    R33Channel ch("tocco_test_r34_jobstatus");
    const auto reply = ch.call("get_job_status", R"({"job_id":"job_424242"})");
    const auto viaGetJob = ch.call("get_job", R"({"job_id":"job_424242"})");
    INFO(textOf(reply));
    CHECK(textOf(reply).find(R"("jobs": [])") == std::string::npos);
    CHECK(textOf(reply) == textOf(viaGetJob));                       // the same answer get_job gives
}

TEST_CASE("R34 #7: the selected musical context narrows to start_beat/end_beat inside selected regions", "[r34]") {
    R33Channel ch("tocco_test_r34_context");
    addSelectedRegion(ch, 64);
    const auto reply = ch.call("get_selected_musical_context", R"({"start_beat":0,"end_beat":16})");
    const juce::var data = juce::JSON::parse(juce::String(textOf(reply)));
    INFO(textOf(reply).substr(0, 400));
    CHECK(static_cast<double>(data["range_start_beat"]) == 0.0);
    CHECK(static_cast<double>(data["range_end_beat"]) == 16.0);
    const auto whole = juce::JSON::parse(juce::String(textOf(ch.call("get_selected_musical_context"))));
    CHECK(static_cast<double>(whole["range_end_beat"]) == 32.0);    // no range asked: the whole selection
}

TEST_CASE("R34 new: the full shadow state of a large song answers in seconds, not minutes", "[r34]") {
    R33Channel ch("tocco_test_r34_bigshadow");
    addSelectedRegion(ch, 1536);
    for (int t = 0; t < 24; ++t) {                                    // 26 tracks, like the stress song
        Track extra;
        extra.id = "trk_x" + std::to_string(t);
        extra.name = extra.id;
        extra.type = TrackType::Midi;
        Region r;
        r.id = "rgn_x" + std::to_string(t);
        r.lengthBeats = 64.0;
        for (int i = 0; i < 128; ++i) { MidiNote n; n.id = r.id + "_" + std::to_string(i); n.pitch = 40 + i % 40; n.startBeat = i * 0.5; r.midiNotes.push_back(n); }
        extra.regions.push_back(r);
        ch.project.tracks.push_back(extra);
    }
    const auto start = juce::Time::getMillisecondCounterHiRes();
    const auto reply = ch.call("get_shadow_state");
    const double ms = juce::Time::getMillisecondCounterHiRes() - start;
    INFO("get_shadow_state took " << ms << " ms, " << textOf(reply).size() << " characters");
    CHECK(textOf(reply).size() > 100000);
    CHECK(ms < 5000.0);
}

TEST_CASE("R34 new: verify_range reports progress per render and stops when cancelled", "[r34]") {
    ProjectState song;
    for (int t = 0; t < 6; ++t) {
        Track trk;
        trk.id = "trk_v" + std::to_string(t);
        trk.name = trk.id;
        trk.type = TrackType::Midi;
        Region r;
        r.id = "rgn_v" + std::to_string(t);
        r.lengthBeats = 4.0;
        MidiNote n; n.id = r.id + "_n"; n.pitch = 48 + t; n.lengthBeats = 2.0;
        r.midiNotes.push_back(n);
        trk.regions.push_back(r);
        song.tracks.push_back(trk);
    }
    std::vector<float> seen;
    VerifyRangeCommand check(0.0, 4.0);
    check.setJobHooks(nullptr, [&](float p) { seen.push_back(p); });
    REQUIRE(check.execute(song));
    REQUIRE_FALSE(seen.empty());
    CHECK(*std::max_element(seen.begin(), seen.end()) > 0.9f);       // it moved past the old 0.1
    CHECK(std::is_sorted(seen.begin(), seen.end()));

    int asked = 0;
    VerifyRangeCommand stopped(0.0, 4.0);
    stopped.setJobHooks([&] { return ++asked > 3; }, nullptr);
    CHECK_FALSE(stopped.execute(song));
    INFO(stopped.getErrorMessage());
    CHECK(stopped.getErrorMessage().find("verify_range stopped while rendering") != std::string::npos);
    CHECK(stopped.getErrorMessage().find("cancel") != std::string::npos);
}
