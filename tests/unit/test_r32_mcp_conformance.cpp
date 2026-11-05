/*
 * test_r32_mcp_conformance.cpp -- does Tocco speak MCP the way the strictest client expects?
 *
 * R32 ("Install It Like Anything Else", 2026-11-04). On a real install (2026-11-03) Claude
 * Code could not connect at all and ChatGPT never did. Hand-piped JSON had hidden every
 * cause, because a forgiving reader skips what a strict one refuses. Sowily's rule for this
 * work: "We don't want it to be the case where that AI has to do something special and
 * local to fix our mistakes." So these tests read Tocco's replies the strict way:
 *
 *  1. A reply carries only jsonrpc / id / result / error at its top (bug 1: an extra
 *     timing field there made Claude Code drop every message and time out).
 *  2. Every tool in tools/list is valid for the strictest common rules: a unique, plain
 *     name; a description; an object schema with a properties map; every array says
 *     what its items are (bug 2: three tools had an empty schema, and Claude Code then
 *     refused all 325).
 *  3. The handshake answers in the client's protocol version and introduces Tocco, and
 *     every tool the introduction names really exists.
 *  4. A notification ("I'm ready") gets no reply, and ping is answered.
 *
 * The tests drive a real McpServer over its file channel, the same writer the GUI bridge
 * reads, so the reply checked is the reply a client receives.
 */
#include <catch2/catch_test_macros.hpp>
#include "TestFixtures.h"
#include <agent/McpServer.h>
#include <agent/McpHandshake.h>
#include <shadow/ShadowStateBuffer.h>
#include <state/UndoStack.h>
#include <algorithm>
#include <cstdlib>
#include <regex>
#include <set>
#include <string>
#include <vector>

using namespace MusiqueBox;

namespace {

/** Sets (or, with an empty value, clears) one environment variable for this process. */
void setR32Env(const char* name, const char* value) {
#ifdef _WIN32
    _putenv_s(name, value);
#else
    if (*value) setenv(name, value, 1); else unsetenv(name);
#endif
}

/** Puts the IPC files beside a scratch project for one test, then removes both. */
struct R32Channel {
    ProjectState project;
    std::unique_ptr<AudioEngine> engineOwner = TestFixtures::makeEngine();
    ShadowStateBuffer shadow;
    UndoStack stack;
    juce::File projDir;
    juce::File respFile;
    std::unique_ptr<McpServer> server;

    explicit R32Channel(const char* folder) {
        setR32Env("TOCCO_IPC_IN_PROJECT", "1");
        projDir = juce::File::getCurrentWorkingDirectory().getChildFile(folder);
        projDir.deleteRecursively();
        projDir.getChildFile("mcp_ipc").createDirectory();
        project.projectFilePath = projDir.getChildFile("project.mbx").getFullPathName().toStdString();
        Track t;
        t.id = "trk_1";
        t.name = "Audio Track";
        t.type = TrackType::Audio;
        project.tracks.push_back(t);
        respFile = projDir.getChildFile("mcp_ipc").getChildFile("response.json");
        server = std::make_unique<McpServer>(project, *engineOwner, stack, shadow, true, true);
    }
    ~R32Channel() {
        server.reset();
        projDir.deleteRecursively();
        setR32Env("TOCCO_IPC_IN_PROJECT", "");
    }

    /** Sends one line and returns the reply Tocco wrote, or a void var if it wrote none. */
    juce::var send(const std::string& line) {
        respFile.deleteFile();
        server->processLine(line, true);
        return respFile.existsAsFile() ? juce::JSON::parse(respFile) : juce::var();
    }
};

/** Names of the top-level keys of a reply, for a readable failure message. */
std::string keysOf(const juce::var& v) {
    std::string out;
    if (auto* o = v.getDynamicObject())
        for (const auto& p : o->getProperties()) out += p.name.toString().toStdString() + " ";
    return out;
}

/** JSON-RPC 2.0: a reply has jsonrpc, id, and exactly one of result / error -- nothing else. */
void requireStrictEnvelope(const juce::var& reply, const char* what) {
    INFO(what << " reply keys: " << keysOf(reply));
    auto* root = reply.getDynamicObject();
    REQUIRE(root != nullptr);
    for (const auto& p : root->getProperties()) {
        const auto key = p.name.toString();
        CHECK((key == "jsonrpc" || key == "id" || key == "result" || key == "error"));
    }
    CHECK(root->getProperty("jsonrpc").toString() == "2.0");
    CHECK(root->hasProperty("id"));
    CHECK(root->hasProperty("result") != root->hasProperty("error"));
}

/**
 * Walks one JSON Schema and records anything the strictest common clients refuse.
 * A nested object may be free-form; the TOP of an input schema must name its properties.
 */
void collectSchemaProblems(const std::string& path, const juce::var& schema, bool top,
                           std::vector<std::string>& problems) {
    auto* s = schema.getDynamicObject();
    if (s == nullptr) { problems.push_back(path + ": schema is not an object"); return; }
    const auto type = s->getProperty("type").toString();
    if (type == "object") {
        auto* props = s->getProperty("properties").getDynamicObject();
        if (top && props == nullptr) problems.push_back(path + ": object schema without a properties map");
        if (props != nullptr)
            for (const auto& p : props->getProperties())
                collectSchemaProblems(path + "." + p.name.toString().toStdString(), p.value, false, problems);
        if (auto* req = s->getProperty("required").getArray())
            for (const auto& r : *req)
                if (props == nullptr || !props->hasProperty(juce::Identifier(r.toString())))
                    problems.push_back(path + ": required names a missing property " + r.toString().toStdString());
    } else if (type == "array") {
        if (!s->hasProperty("items")) problems.push_back(path + ": array without items");
        else collectSchemaProblems(path + "[]", s->getProperty("items"), false, problems);
    } else if (type.isEmpty() && !s->hasProperty("enum") && !s->hasProperty("anyOf")
               && !s->hasProperty("oneOf") && !s->hasProperty("allOf")) {
        problems.push_back(path + ": no type");
    } else if (top) {
        problems.push_back(path + ": input schema type is \"" + type.toStdString() + "\", must be \"object\"");
    }
}

const char* kInit = R"({"jsonrpc":"2.0","id":1,"method":"initialize","params":{"protocolVersion":"2025-06-18","capabilities":{},"clientInfo":{"name":"r32","version":"0"}}})";
const char* kToolsList = R"({"jsonrpc":"2.0","id":3,"method":"tools/list","params":{}})";

} // namespace

TEST_CASE("R32: every MCP reply carries only the JSON-RPC envelope; timing rides in result._meta",
          "[r32][mcp_conformance]") {
    R32Channel ch("tocco_test_r32_envelope");
    struct Probe { const char* what; std::string line; };
    const std::vector<Probe> probes = {
        {"initialize", kInit},
        {"ping", R"({"jsonrpc":"2.0","id":2,"method":"ping"})"},
        {"tools/list", kToolsList},
        {"tools/call", R"({"jsonrpc":"2.0","id":4,"method":"tools/call","params":{"name":"dispatch_command","arguments":{"command_name":"toggle_mute","arguments":{"track_id":"trk_1"}}}})"},
        {"resources/list", R"({"jsonrpc":"2.0","id":5,"method":"resources/list","params":{}})"},
        {"unknown method", R"({"jsonrpc":"2.0","id":6,"method":"no/such/method","params":{}})"},
    };
    for (const auto& probe : probes) {
        const auto reply = ch.send(probe.line);
        requireStrictEnvelope(reply, probe.what);
    }
    // The handling time is still there for the qualification tools, in MCP's own place.
    const auto call = ch.send(probes[3].line);
    INFO(juce::JSON::toString(call, true).toStdString());
    CHECK(call["result"]["_meta"].hasProperty("tocco_handled_ms"));
    const auto missing = ch.send(probes[5].line);
    CHECK(missing["error"]["code"].toString() == "-32601");
    CHECK(missing["error"]["data"].hasProperty("tocco_handled_ms"));
}

TEST_CASE("R32: every tool in tools/list passes the strictest common client rules",
          "[r32][mcp_conformance]") {
    R32Channel ch("tocco_test_r32_tools");
    const auto reply = ch.send(kToolsList);
    requireStrictEnvelope(reply, "tools/list");
    const auto* tools = reply["result"]["tools"].getArray();
    REQUIRE(tools != nullptr);
    REQUIRE(tools->size() > 0);   // zero would mean the walk below checked nothing

    // OpenAI's function-name rule is the strictest of the common clients.
    const std::regex plainName("^[a-zA-Z0-9_-]{1,64}$");
    std::set<std::string> seen;
    std::vector<std::string> problems;
    for (const auto& tool : *tools) {
        const auto name = tool["name"].toString().toStdString();
        if (!std::regex_match(name, plainName)) problems.push_back(name + ": name is not plain");
        if (!seen.insert(name).second) problems.push_back(name + ": listed twice");
        if (tool["description"].toString().trim().isEmpty()) problems.push_back(name + ": no description");
        collectSchemaProblems(name, tool["inputSchema"], true, problems);
    }
    std::string all;
    for (const auto& p : problems) all += p + "\n";
    INFO(problems.size() << " problem(s):\n" << all);
    CHECK(problems.empty());
}

TEST_CASE("R32: the handshake answers in the client's protocol version and introduces Tocco truthfully",
          "[r32][mcp_conformance]") {
    // The choice itself: echo a version Tocco speaks, else offer the newest.
    CHECK(mcp_handshake::negotiateProtocolVersion("2025-06-18") == "2025-06-18");
    CHECK(mcp_handshake::negotiateProtocolVersion("2024-11-05") == "2024-11-05");
    CHECK(mcp_handshake::negotiateProtocolVersion("1999-01-01") == "2025-11-25");
    CHECK(mcp_handshake::negotiateProtocolVersion("") == "2025-11-25");

    R32Channel ch("tocco_test_r32_handshake");
    const auto init = ch.send(kInit);
    requireStrictEnvelope(init, "initialize");
    CHECK(init["result"]["protocolVersion"].toString() == "2025-06-18");
    const auto instructions = init["result"]["instructions"].toString();
    CHECK(instructions.contains("get_selected_musical_context"));

    // Every tool the introduction names must be one the AI can actually call; a rename
    // anywhere in Tocco turns this red instead of leaving the introduction pointing at nothing.
    const auto list = ch.send(kToolsList);
    std::set<std::string> names;
    if (auto* tools = list["result"]["tools"].getArray())
        for (const auto& t : *tools) names.insert(t["name"].toString().toStdString());
    for (auto named : mcp_handshake::kToolsNamedInInstructions) {
        INFO("instructions name " << named);
        CHECK(instructions.contains(juce::String(std::string(named))));
        CHECK(names.count(std::string(named)) == 1);
    }
}

TEST_CASE("R32: a notification gets no reply and ping is answered", "[r32][mcp_conformance]") {
    R32Channel ch("tocco_test_r32_notification");
    ch.send(kInit);
    const auto silent = ch.send(R"({"jsonrpc":"2.0","method":"notifications/initialized"})");
    INFO("reply to a notification: " << juce::JSON::toString(silent).toStdString());
    CHECK(silent.isVoid());
    const auto ping = ch.send(R"({"jsonrpc":"2.0","id":"p1","method":"ping"})");
    requireStrictEnvelope(ping, "ping");
    CHECK(ping["id"].toString() == "p1");
    CHECK(ping.getDynamicObject()->hasProperty("result"));
}

namespace {

/** Writes one request into a connection folder the way tocco-mcp.exe does: aside, then moved. */
void writeConnectionRequest(const juce::File& folder, const juce::String& json) {
    folder.createDirectory();
    const juce::File tmp = folder.getChildFile("request.json.tmp");
    REQUIRE(tmp.replaceWithText(json));
    REQUIRE(tmp.moveFileTo(folder.getChildFile("request.json")));
}

/** Waits up to `ms` for a reply file; returns its parsed contents (void if none came). */
juce::var awaitReply(const juce::File& folder, int ms) {
    const juce::File resp = folder.getChildFile("response.json");
    for (int waited = 0; waited < ms; waited += 20) {
        if (resp.existsAsFile()) {
            const juce::var parsed = juce::JSON::parse(resp);
            if (parsed.isObject()) return parsed;
        }
        juce::Thread::sleep(20);
    }
    return {};
}

} // namespace

TEST_CASE("R32 bug 5: two AI connections each get their own reply, in their own folder",
          "[r32][mcp_conformance][r32_connections]") {
    // The server's loop serves the file channel only when it is not switched off; another
    // test may have left it off. Switch it on for this test, and put back what was there.
    const char* wasDisabled = std::getenv("TOCCO_DISABLE_FILE_IPC");
    const std::string previous = wasDisabled ? wasDisabled : "";
    setR32Env("TOCCO_DISABLE_FILE_IPC", "0");
    struct Restore { std::string v; ~Restore() { setR32Env("TOCCO_DISABLE_FILE_IPC", v.c_str()); } } restore{previous};
    R32Channel ch("tocco_test_r32_connections");
    const juce::File ipc = ch.projDir.getChildFile("mcp_ipc");
    ch.server->startThread();
    // The window publishes its token when its loop starts; every request must carry it.
    const juce::File tokenFile = ipc.getChildFile("token");
    for (int waited = 0; !tokenFile.existsAsFile() && waited < 5000; waited += 20) juce::Thread::sleep(20);
    REQUIRE(tokenFile.existsAsFile());
    const juce::String token = tokenFile.loadFileAsString().trim();

    const juce::File alpha = ipc.getChildFile("conn").getChildFile("alpha01");
    const juce::File beta = ipc.getChildFile("conn").getChildFile("beta02");
    const juce::File unsafe = ipc.getChildFile("conn").getChildFile("bad.name");
    // Both requests are waiting at the same moment, as when two Claude sessions start together.
    writeConnectionRequest(alpha, R"({"jsonrpc":"2.0","id":"a1","method":"ping","token":")" + token + "\"}");
    writeConnectionRequest(beta, R"({"jsonrpc":"2.0","id":"b1","method":"tools/list","params":{},"token":")" + token + "\"}");
    writeConnectionRequest(unsafe, R"({"jsonrpc":"2.0","id":"x1","method":"ping","token":")" + token + "\"}");

    const juce::var a = awaitReply(alpha, 5000);
    const juce::var b = awaitReply(beta, 5000);
    INFO("alpha: " << juce::JSON::toString(a).toStdString().substr(0, 200));
    INFO("beta: " << juce::JSON::toString(b).toStdString().substr(0, 200));
    CHECK(a["id"].toString() == "a1");                 // alpha got ITS answer ...
    const bool alphaHasResult = a.getDynamicObject() != nullptr && a.getDynamicObject()->hasProperty("result");
    CHECK(alphaHasResult);
    CHECK(b["id"].toString() == "b1");                 // ... and beta got its own
    CHECK(b["result"]["tools"].size() > 0);
    CHECK_FALSE(ipc.getChildFile("response.json").existsAsFile());  // nothing leaked into the shared folder
    // A folder whose name could climb out of ipc/conn is never served.
    CHECK(unsafe.getChildFile("request.json").existsAsFile());
    CHECK_FALSE(unsafe.getChildFile("response.json").existsAsFile());

    // The shared channel older connectors use still works beside the new folders.
    writeConnectionRequest(ipc, R"({"jsonrpc":"2.0","id":"s1","method":"ping","token":")" + token + "\"}");
    const juce::var shared = awaitReply(ipc, 5000);
    CHECK(shared["id"].toString() == "s1");
    ch.server->stopThread(5000);
}

TEST_CASE("R32: the tool list saved beside the app is exactly the live list",
          "[r32][mcp_conformance]") {
    // tocco-mcp.exe answers tools/list from this file while the window is closed; a stale
    // copy would offer an AI tools that are gone, or hide new ones. Written by the build
    // (Tocco's POST_BUILD step, tools/write_tool_catalogue.py) into the folder of the exe.
    const juce::File saved = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
        .getSiblingFile("tools-catalogue.json");
    INFO("expected the build to have written " << saved.getFullPathName().toStdString()
         << " -- build the Tocco target, which writes and checks it");
    REQUIRE(saved.existsAsFile());
    const juce::var savedTools = juce::JSON::parse(saved)["tools"];

    R32Channel ch("tocco_test_r32_catalogue");
    const juce::var liveTools = ch.send(kToolsList)["result"]["tools"];
    REQUIRE(liveTools.isArray());
    REQUIRE(savedTools.isArray());
    CHECK(savedTools.size() == liveTools.size());
    for (int i = 0; i < std::min(savedTools.size(), liveTools.size()); ++i) {
        INFO("tool " << i << ": " << liveTools[i]["name"].toString().toStdString());
        CHECK(juce::JSON::toString(savedTools[i], true) == juce::JSON::toString(liveTools[i], true));
    }
}
TEST_CASE("R32 retest: a command that creates something names the new id in its text",
          "[r32][mcp_conformance]") {
    R32Channel ch("tocco_test_r32_created_id");
    const auto reply = ch.send(R"({"jsonrpc":"2.0","id":7,"method":"tools/call","params":{"name":"dispatch_command","arguments":{"command_name":"add_track","arguments":{"type":"midi","id":"trk_named","name":"Named"}}}})");
    const juce::String text = reply["result"]["content"][0]["text"].toString();
    INFO(text.toStdString());
    CHECK(text.contains("trk_named"));
}