/*
 * ToccoMcpMain.cpp -- tocco-mcp.exe, the program an AI app starts to reach Tocco.
 *
 * WHY THIS EXISTS (R32, 2026-11-04)
 *   On Sowily's second computer (2026-11-03) Claude needed a hand-made workaround and ChatGPT
 *   never connected. The old connector was a Python script: it needed Python on the machine
 *   (and picked up an unrelated app's Python from PATH), and it refused even the AI's first
 *   "hello" unless the Tocco window was already open and visible. Sowily's rule: "The MCP
 *   should be accessible and usable at the earliest moment", and no AI should have to do
 *   "something special and local to fix our mistakes".
 *
 * WHAT IT DOES
 *   - Speaks MCP over stdin/stdout, one JSON message per line, as every AI app expects.
 *   - Answers `initialize`, `ping` and `tools/list` itself, at once, window or no window:
 *     the hello comes from the same builder the window uses (McpInitializeResult.h) and the
 *     tool list from tools-catalogue.json, which the build wrote from the real window code
 *     and checked against strict-client rules.
 *   - Also answers `resources/list` and `resources/templates/list` itself (R39 / N56): AI
 *     apps ask these on their own at start-up, and opening Tocco for them popped the window
 *     up every time Claude Desktop started.
 *   - Only a tool call or a resource read (the AI really asking for something) goes to the
 *     Tocco window through this connection's own folder (ConnectorChannel). If no window is
 *     open it opens Tocco -- the Tocco.exe beside this file, never one found on PATH -- and
 *     waits for it. Any other method goes to an open window, or gets "Method not found" at
 *     once; it never opens one.
 *   - `tocco-mcp.exe --check` walks the whole connection and prints each step in plain words.
 *
 *   Nothing here guesses from the machine: Tocco is found beside this program, the data
 *   folder by the same function the window uses (AppPaths).
 */
#include "ConnectorChannel.h"
#include <common/InstanceLock.h>

#include <agent/AiConnections.h>
#include <agent/McpToolSets.h>
#include <agent/McpInitializeResult.h>
#include <agent/McpResourceList.h>
#include <agent/McpToolResult.h>
#include <common/AppPaths.h>
#include <common/Version.h>

#include <iostream>
#include <string>
#include <thread>
#include <chrono>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

using namespace MusiqueBox;

namespace {

constexpr int kOpenToccoWaitMs = 60000;   // a cold start reads the sound library index
constexpr int kReplyWaitMs = 120000;      // offline renders and plugin scans can be slow
constexpr int kNotOpenErrorCode = -32001; // JSON-RPC "server error" range

/** This program's own folder: Tocco.exe and tools-catalogue.json sit beside it. */
juce::File installFolder() {
    return juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
}

/** The folder the window watches; `--ipc-dir <path>` overrides it for tests. */
juce::File ipcFolder(const juce::StringArray& args) {
    const int at = args.indexOf("--ipc-dir");
    if (at >= 0 && at + 1 < args.size()) return juce::File(args[at + 1]);
    return toccoApplicationDataDirectory().getChildFile("ipc");
}

/** One JSON-RPC reply object, as every reply must be shaped: jsonrpc, id, result. */
juce::var makeResult(const juce::var& id, const juce::var& result) {
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", id);
    root->setProperty("result", result);
    return juce::var(root.get());
}

/** One JSON-RPC error reply. `message` is a plain sentence a person could act on. */
juce::var makeError(const juce::var& id, int code, const std::string& message) {
    juce::DynamicObject::Ptr error = new juce::DynamicObject();
    error->setProperty("code", code);
    error->setProperty("message", juce::String(message));
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("jsonrpc", "2.0");
    root->setProperty("id", id);
    root->setProperty("error", juce::var(error.get()));
    return juce::var(root.get());
}

/** The tool list the build saved beside this program, or void if it is missing or damaged. */
juce::var loadCatalogue() {
    const juce::var parsed = juce::JSON::parse(installFolder().getChildFile("tools-catalogue.json"));
    return parsed["tools"].isArray() ? parsed : juce::var();
}

/** Wait (bounded) for a Tocco that is open or opening to publish its token. Output: true when ready. */
bool waitForWindow(ConnectorChannel& channel, std::string& why) {
    for (int waited = 0; waited < kOpenToccoWaitMs; waited += 250) {
        if (channel.windowAlive(why)) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    why = "Tocco is open but did not become ready within 60 seconds.";
    return false;
}

/**
 * Make sure a Tocco window is answering, opening one if needed.
 * Output: true when ready; `why` holds a plain sentence when not. Side effect: may start Tocco.
 */
bool ensureWindow(ConnectorChannel& channel, std::string& why) {
    if (channel.windowAlive(why)) return true;
    if (instanceLockHeld(channel.ipcDir())) return waitForWindow(channel, why);  // R33 #1: never a second copy
    const juce::File tocco = installFolder().getChildFile("Tocco.exe");
    if (!tocco.existsAsFile()) {
        why = "Tocco is not open, and Tocco.exe was not found beside tocco-mcp.exe in "
            + installFolder().getFullPathName().toStdString() + ". Reinstall Tocco.";
        return false;
    }
    if (!tocco.startAsProcess()) {
        why = "Tocco is not open, and Windows would not start " + tocco.getFullPathName().toStdString() + ".";
        return false;
    }
    return waitForWindow(channel, why);
}

/** Pass one request to the window (opening it if needed). Output: the window's reply or an error. */
juce::var relayToWindow(ConnectorChannel& channel, const juce::var& msg) {
    std::string why;
    if (!ensureWindow(channel, why)) return makeError(msg["id"], kNotOpenErrorCode, why);
    juce::var reply = channel.relay(msg, kReplyWaitMs, why);
    if (reply.isVoid()) return makeError(msg["id"], kNotOpenErrorCode, why);
    // R33 #4: whatever the window built, an AI app gets MCP's content array.
    if (msg["method"].toString() == "tools/call") mcp_tool_result::ensureContent(reply);
    return reply;
}

/** tools/list: the live window's own answer when it is open, else the saved catalogue. */
juce::var answerToolsList(ConnectorChannel& channel, const juce::var& msg) {
    std::string why;
    if (channel.windowAlive(why)) return relayToWindow(channel, msg);
    const juce::var catalogue = loadCatalogue();
    if (!catalogue.isVoid()) return makeResult(msg["id"], catalogue);
    return relayToWindow(channel, msg);  // no saved list: the only way left is to open Tocco
}

/** The same list, cut down: only what is LISTED shrinks, and any tool still works by name. */
juce::var answerSmallerToolsList(ConnectorChannel& channel, const juce::var& msg) {
    const juce::var reply = answerToolsList(channel, msg);
    const juce::var result = reply["result"];
    return result.getDynamicObject() != nullptr ? makeResult(msg["id"], mcp_tool_sets::smallerToolsList(result)) : reply;
}

/** find_tools: answered here from the saved list, so it works even while Tocco is closed. */
juce::var answerFindTools(const juce::var& msg) {
    const juce::var catalogue = loadCatalogue();
    if (catalogue.isVoid()) return makeError(msg["id"], kNotOpenErrorCode, "The saved tool list is missing; reinstall Tocco.");
    const auto found = mcp_tool_sets::findTools(catalogue["tools"], msg["params"]["arguments"]["query"].toString());
    juce::DynamicObject::Ptr text = new juce::DynamicObject();
    text->setProperty("type", "text");
    text->setProperty("text", found.isEmpty() ? juce::String("No tool matches those words. Try a simpler one.")
                                              : juce::JSON::toString(juce::var(found), true));
    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    result->setProperty("content", juce::Array<juce::var>{juce::var(text.get())});
    return makeResult(msg["id"], juce::var(result.get()));
}

/** Which list this connection shows. Only the listing differs; every tool works in all three. */
enum class ListChoice { All, Smaller, Doorway };

/** Reads --tools. Anything but an exact word means the full list: a typo must never hide tools. */
ListChoice listChoiceFrom(const juce::StringArray& args) {
    const int at = args.indexOf("--tools");
    if (at >= 0 && args[at + 1] == "smaller") return ListChoice::Smaller;
    if (at >= 0 && args[at + 1] == "doorway") return ListChoice::Doorway;
    return ListChoice::All;
}

/** The introduction, telling an AI on a shorter list that the rest exists and how to reach it. */
juce::var answerInitialize(const juce::var& msg, ListChoice list) {
    juce::var hello = mcp_handshake::makeInitializeResult(msg["params"]["protocolVersion"].toString());
    const juce::String note = list == ListChoice::Smaller ? mcp_tool_sets::kSmallerSetNote
                            : list == ListChoice::Doorway ? mcp_tool_sets::kDoorwayNote : "";
    if (note.isNotEmpty())
        hello.getDynamicObject()->setProperty("instructions", hello["instructions"].toString() + note);
    return makeResult(msg["id"], hello);
}

/** tools/list for this connection. */
juce::var answerList(ConnectorChannel& channel, const juce::var& msg, ListChoice list) {
    if (list == ListChoice::Doorway) return makeResult(msg["id"], mcp_tool_sets::doorwayToolsList());
    return list == ListChoice::Smaller ? answerSmallerToolsList(channel, msg) : answerToolsList(channel, msg);
}

/** run_tool: stands in for the named tool, so find_tools answers here and the rest go to Tocco. */
juce::var answerRunTool(ConnectorChannel& channel, const juce::var& msg) {
    const juce::var call = mcp_tool_sets::unwrapRunTool(msg);
    const juce::String name = call["params"]["name"].toString();
    if (name.isEmpty() || name == mcp_tool_sets::kRunTool)
        return makeError(msg["id"], -32602, "run_tool needs the name of another tool; find_tools lists them.");
    return name == mcp_tool_sets::kFindTools ? answerFindTools(call) : relayToWindow(channel, call);
}

/**
 * R39 / N56: the ONLY requests that may open Tocco. Everything an AI app asks on its own
 * when it starts (lists, probes, a method from a newer protocol such as server/discover)
 * must never pop the window up. This is an allow list on purpose: a block list let every
 * new or unknown method open Tocco, which is how Claude Desktop opened it at every start.
 */
bool needsTheSong(const juce::String& method) {
    return method == "tools/call" || method == "resources/read";
}

/**
 * A request that does not need the song: the open window answers it if there is one,
 * otherwise "Method not found" at once. Output: the reply. Never starts Tocco.
 */
juce::var answerWithoutOpening(ConnectorChannel& channel, const juce::var& msg) {
    std::string why;
    if (channel.windowAlive(why)) return relayToWindow(channel, msg);
    return makeError(msg["id"], -32601, "Method not found");
}

/** Route one incoming message. Output: the reply to write, or void for none (notifications). */
juce::var handleMessage(ConnectorChannel& channel, const juce::var& msg, ListChoice list) {
    const juce::String method = msg["method"].toString();
    const bool isNotification = !msg.getDynamicObject()->hasProperty("id");
    if (isNotification) {
        std::string why;
        if (channel.windowAlive(why)) channel.post(msg);  // nobody to tell otherwise; harmless
        return {};
    }
    if (method == "initialize") return answerInitialize(msg, list);
    if (method == "ping") return makeResult(msg["id"], juce::var(new juce::DynamicObject()));
    if (method == "tools/list") return answerList(channel, msg, list);
    if (method == "tools/call" && msg["params"]["name"].toString() == mcp_tool_sets::kFindTools) return answerFindTools(msg);
    if (method == "tools/call" && msg["params"]["name"].toString() == mcp_tool_sets::kRunTool) return answerRunTool(channel, msg);
    if (method == "resources/list") return makeResult(msg["id"], mcp_resources::makeResourcesListResult());
    if (method == "resources/templates/list") return makeResult(msg["id"], mcp_resources::makeResourceTemplatesListResult());
    if (needsTheSong(method)) return relayToWindow(channel, msg);
    return answerWithoutOpening(channel, msg);
}

/** Write one reply as a single line, which is how MCP over stdio frames messages. */
void emit(const juce::var& reply) {
    std::cout << juce::JSON::toString(reply, true).toStdString() << '\n';
    std::cout.flush();
}

/** The stdio loop: one JSON message per line until the AI app closes the pipe. */
int serve(const juce::StringArray& args) {
    ConnectorChannel channel(ipcFolder(args));
    const ListChoice list = listChoiceFrom(args);
    std::string line;
    while (std::getline(std::cin, line)) {
        if (juce::String(line).trim().isEmpty()) continue;
        juce::String text = juce::String::fromUTF8(line.c_str());
        const bool carriedNul = mcp_tool_result::neutraliseEscapedNul(text);  // R33 #9
        const juce::var msg = juce::JSON::parse(text);
        if (!msg.isObject()) { emit(makeError(juce::var(), -32700, "Parse error: that line was not a JSON object.")); continue; }
        if (carriedNul && msg.getDynamicObject()->hasProperty("id")) {
            emit(makeError(msg["id"], -32602, mcp_tool_result::kNulRefusal));
            continue;
        }
        const juce::var reply = handleMessage(channel, msg, list);
        if (!reply.isVoid()) emit(reply);
    }
    return 0;
}

/** One line of --check output: a tick or a cross, then a plain sentence. */
void say(bool ok, const std::string& sentence) {
    std::cout << (ok ? "  OK    " : "  FAIL  ") << sentence << '\n';
}

/** --check, part 1: the pieces on disk. Output: false if a later step cannot work. */
bool checkInstall() {
    const juce::File tocco = installFolder().getChildFile("Tocco.exe");
    say(tocco.existsAsFile(), "Tocco program: " + tocco.getFullPathName().toStdString());
    const juce::var catalogue = loadCatalogue();
    const int saved = catalogue.isVoid() ? 0 : catalogue["tools"].size();
    say(saved > 0, saved > 0 ? "Saved tool list: " + std::to_string(saved) + " tools, answered even while Tocco is closed."
                             : "Saved tool list tools-catalogue.json is missing or damaged; reinstall Tocco.");
    const juce::var hello = mcp_handshake::makeInitializeResult("2025-06-18");
    say(hello["instructions"].toString().isNotEmpty(), "Introduction for the AI: ready ("
        + std::to_string(hello["instructions"].toString().length()) + " characters).");
    return tocco.existsAsFile();
}

/** --check, part 2: a real round trip through the window (opening it if needed). */
bool checkWindow(ConnectorChannel& channel) {
    std::string why;
    const bool wasOpen = channel.windowAlive(why);
    const auto started = juce::Time::getMillisecondCounter();
    const bool ready = ensureWindow(channel, why);
    const auto took = (juce::Time::getMillisecondCounter() - started) / 1000.0;
    say(ready, ready ? (wasOpen ? "Tocco window: already open." : "Tocco window: opened it, ready after "
                        + juce::String(took, 1).toStdString() + " s.") : "Tocco window: " + why);
    if (!ready) return false;
    juce::DynamicObject::Ptr ask = new juce::DynamicObject();
    ask->setProperty("jsonrpc", "2.0");
    ask->setProperty("id", "tocco-mcp-check");
    ask->setProperty("method", "tools/list");
    const juce::var reply = channel.relay(juce::var(ask.get()), kReplyWaitMs, why);
    const int live = reply["result"]["tools"].size();
    say(live > 0, live > 0 ? "Tocco answered through this connection: " + std::to_string(live) + " tools."
                           : "Tocco did not answer through this connection: " + why);
    return live > 0;
}

/** --check: run every step, print each, exit 0 only if an AI could connect and work. */
int runCheck(const juce::StringArray& args) {
    std::cout << "Checking the connection an AI app uses to reach Tocco " << getVersion() << ":\n";
    const bool installed = checkInstall();
    ConnectorChannel channel(ipcFolder(args));
    const bool works = installed && checkWindow(channel);
    std::cout << (works ? "Everything works. An AI app that starts tocco-mcp.exe can use Tocco.\n"
                        : "Something above needs fixing before an AI app can use Tocco.\n");
    return works ? 0 : 1;
}

/**
 * --disconnect-all: run by the uninstaller (R32). Removes the "tocco" entry from every AI app
 * whose entry starts THIS program, then exits 0 whatever happened -- an uninstall must never
 * stop half way because an AI app's settings could not be changed.
 */
int disconnectAll() {
    const auto results = disconnectAllAiApps(realAiHome(), juce::File::getSpecialLocation(juce::File::currentExecutableFile));
    if (results.empty()) std::cout << "No AI app was connected to this Tocco.\n";
    for (const auto& r : results) std::cout << r.sentence << '\n';
    return 0;
}

} // namespace

int main(int argc, char* argv[]) {
#ifdef _WIN32
    // Byte-exact lines: no "\r\n" translation on the pipe the AI app reads.
    _setmode(_fileno(stdout), _O_BINARY);
    _setmode(_fileno(stdin), _O_BINARY);
#endif
    juce::StringArray args;
    for (int i = 1; i < argc; ++i) args.add(juce::String::fromUTF8(argv[i]));
    if (args.contains("--version")) { std::cout << "tocco-mcp " << getVersion() << '\n'; return 0; }
    if (args.contains("--check")) return runCheck(args);
    if (args.contains("--disconnect-all")) return disconnectAll();
    return serve(args);
}
