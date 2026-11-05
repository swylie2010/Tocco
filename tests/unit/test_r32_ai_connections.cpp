/*
 * test_r32_ai_connections.cpp -- "Connect an AI..." must connect, and must never damage.
 *
 * R32 Stage 3 item 12. The module edits OTHER programs' settings files, so most of these
 * tests are about what must stay exactly as it was: the person's other settings, a file
 * Tocco cannot read, and a "tocco" entry that points at some other program.
 * Every test works in a throwaway folder; the real PC's settings are never touched.
 */
#include <catch2/catch_test_macros.hpp>
#include <agent/AiConnections.h>

using namespace MusiqueBox;

namespace {

/** A throwaway home with the given apps' folders, removed again at the end. */
struct FakeHome {
    juce::File root;
    AiHome home;
    juce::File connector;
    std::vector<juce::StringArray> commandsRun;

    FakeHome() {
        root = juce::File::getSpecialLocation(juce::File::tempDirectory).getNonexistentChildFile("tocco_r32_ai", "");
        home.userProfile = root.getChildFile("Sowily's PC");   // an apostrophe, as real names have
        home.appData = home.userProfile.getChildFile("AppData/Roaming");
        home.appData.createDirectory();
        connector = home.userProfile.getChildFile("AppData/Local/Programs/Tocco/tocco-mcp.exe");
    }
    ~FakeHome() { root.deleteRecursively(); }

    AiApp app(const std::string& id) {
        for (const auto& a : knownAiApps(home)) if (a.id == id) return a;
        FAIL("no app " << id);
        return {};
    }
};

juce::var readJson(const juce::File& f) { return juce::JSON::parse(f.loadFileAsString()); }

} // namespace

TEST_CASE("R32 connect: a JSON app gets one tocco entry; its other settings survive; a backup is kept",
          "[r32][r32_ai_connections]") {
    FakeHome h;
    const AiApp desktop = h.app("claude-desktop");
    desktop.config.getParentDirectory().createDirectory();
    const juce::String original = R"({"preferences":{"theme":"dark"},"mcpServers":{"other":{"command":"other-ai-tool","args":["-v"]}}})";
    REQUIRE(desktop.config.replaceWithText(original));

    CHECK(aiAppPresent(desktop, h.home));
    const auto result = connectAiApp(desktop, h.connector, h.home);
    INFO(result.sentence);
    CHECK(result.ok);
    CHECK(aiLinkState(desktop, h.connector) == AiLinkState::Connected);
    const juce::var after = readJson(desktop.config);
    CHECK(after["preferences"]["theme"].toString() == "dark");
    CHECK(after["mcpServers"]["other"]["args"][0].toString() == "-v");
    CHECK(after["mcpServers"]["tocco"]["command"].toString() == h.connector.getFullPathName());
    CHECK(desktop.config.getSiblingFile("claude_desktop_config.json.before-tocco").loadFileAsString() == original);

    const auto removed = disconnectAiApp(desktop, h.connector, h.home);
    CHECK(removed.ok);
    CHECK(aiLinkState(desktop, h.connector) == AiLinkState::NotConnected);
    CHECK(readJson(desktop.config)["mcpServers"]["other"]["command"].toString() == "other-ai-tool");
}

TEST_CASE("R32 connect: a settings file Tocco cannot read is left byte for byte as it was",
          "[r32][r32_ai_connections]") {
    FakeHome h;
    const AiApp cursor = h.app("cursor");
    cursor.config.getParentDirectory().createDirectory();
    const juce::String broken = "{ \"mcpServers\": { // a comment Cursor allows but JSON does not\n";
    REQUIRE(cursor.config.replaceWithText(broken));
    juce::MemoryBlock before;   // the exact bytes on disk, whatever line endings the write used
    REQUIRE(cursor.config.loadFileAsData(before));

    CHECK(aiLinkState(cursor, h.connector) == AiLinkState::Unreadable);
    const auto result = connectAiApp(cursor, h.connector, h.home);
    INFO(result.sentence);
    CHECK_FALSE(result.ok);
    CHECK(juce::String(result.sentence).contains("left it unchanged"));
    juce::MemoryBlock after;
    REQUIRE(cursor.config.loadFileAsData(after));
    CHECK(after == before);   // byte for byte
    CHECK_FALSE(cursor.config.getSiblingFile("mcp.json.before-tocco").exists());
}

TEST_CASE("R32 connect: an old tocco entry (the Python bridge) is replaced; another program's is never removed",
          "[r32][r32_ai_connections]") {
    FakeHome h;
    const AiApp gemini = h.app("gemini");
    gemini.config.getParentDirectory().createDirectory();
    REQUIRE(gemini.config.replaceWithText(R"({"mcpServers":{"tocco":{"command":"python","args":["mcp_gui_bridge.py"]}}})"));

    CHECK(aiLinkState(gemini, h.connector) == AiLinkState::ConnectedElsewhere);
    // Disconnect refuses: that entry is not this Tocco's.
    const auto refused = disconnectAiApp(gemini, h.connector, h.home);
    CHECK_FALSE(refused.ok);
    CHECK(readJson(gemini.config)["mcpServers"]["tocco"]["command"].toString() == "python");
    // Connect replaces it: this is the upgrade from the 11-03 setup.
    CHECK(connectAiApp(gemini, h.connector, h.home).ok);
    const juce::var entry = readJson(gemini.config)["mcpServers"]["tocco"];
    CHECK(entry["command"].toString() == h.connector.getFullPathName());
    CHECK(entry["args"].size() == 0);
}

TEST_CASE("R32 connect: VS Code's list is called servers and says stdio", "[r32][r32_ai_connections]") {
    FakeHome h;
    const AiApp vscode = h.app("vscode");
    vscode.config.getParentDirectory().createDirectory();   // no mcp.json yet: Tocco makes one
    CHECK(connectAiApp(vscode, h.connector, h.home).ok);
    const juce::var entry = readJson(vscode.config)["servers"]["tocco"];
    CHECK(entry["type"].toString() == "stdio");
    CHECK(entry["command"].toString() == h.connector.getFullPathName());
}

TEST_CASE("R32 connect: Codex's TOML keeps every other section; only the tocco block changes",
          "[r32][r32_ai_connections]") {
    FakeHome h;
    const AiApp codex = h.app("codex");
    codex.config.getParentDirectory().createDirectory();
    REQUIRE(codex.config.replaceWithText(
        "model = \"gpt-5\"\n\n[projects.'c:\\users\\x']\ntrust_level = \"trusted\"\n\n"
        "[mcp_servers.tocco]\ncommand = \"python\"\nargs = [\"bridge.py\"]\n\n[mcp_servers.tocco.env]\nA = \"1\"\n\n"
        "[mcp_servers.other]\ncommand = \"other.exe\"\n"));

    CHECK(connectAiApp(codex, h.connector, h.home).ok);
    const juce::String after = codex.config.loadFileAsString();
    INFO(after.toStdString());
    CHECK(after.contains("model = \"gpt-5\""));
    CHECK(after.contains("trust_level = \"trusted\""));
    CHECK(after.contains("[mcp_servers.other]\ncommand = \"other.exe\""));
    CHECK_FALSE(after.contains("bridge.py"));            // the old block went, sub-table too
    CHECK_FALSE(after.contains("[mcp_servers.tocco.env]"));
    CHECK(after.contains("Sowily's PC"));                  // the apostrophe survived the round trip
    CHECK(aiLinkState(codex, h.connector) == AiLinkState::Connected);
    CHECK(disconnectAiApp(codex, h.connector, h.home).ok);
    CHECK_FALSE(codex.config.loadFileAsString().contains("[mcp_servers.tocco]"));
    CHECK(codex.config.loadFileAsString().contains("[mcp_servers.other]"));
}

TEST_CASE("R32 connect: Claude Code is changed through its own command, never by editing its file",
          "[r32][r32_ai_connections]") {
    FakeHome h;
    const AiApp code = h.app("claude-code");
    const juce::String original = R"({"numStartups":42,"mcpServers":{}})";
    REQUIRE(code.config.replaceWithText(original));
    h.home.claudeCli = h.home.userProfile.getChildFile(".local/bin/claude.exe");
    REQUIRE(h.home.claudeCli.create().wasOk());
    // A fake `claude` that records what it was asked and then does what the real one does.
    h.home.run = [&h, code](const juce::StringArray& argv, juce::String&) {
        h.commandsRun.push_back(argv);
        if (argv.contains("add"))
            code.config.replaceWithText(R"({"numStartups":42,"mcpServers":{"tocco":{"type":"stdio","command":")"
                + h.connector.getFullPathName().replace("\\", "\\\\") + R"(","args":[]}}})");
        return true;
    };

    const auto result = connectAiApp(code, h.connector, h.home);
    INFO(result.sentence);
    CHECK(result.ok);
    REQUIRE(h.commandsRun.size() == 1);
    const juce::StringArray& argv = h.commandsRun[0];
    CHECK(argv.joinIntoString(" ").contains("mcp add --scope user tocco --"));
    CHECK(argv[argv.size() - 1] == h.connector.getFullPathName());
    CHECK_FALSE(code.config.getSiblingFile(".claude.json.before-tocco").exists());  // Tocco never wrote it
}

TEST_CASE("R32 connect: the copy-paste text is a standard MCP entry for this connector",
          "[r32][r32_ai_connections]") {
    FakeHome h;
    const juce::var parsed = juce::JSON::parse(aiConnectionSnippet(h.connector));
    CHECK(parsed["mcpServers"]["tocco"]["command"].toString() == h.connector.getFullPathName());
}

TEST_CASE("R32 uninstall: every app pointing at THIS Tocco is disconnected; others are left alone",
          "[r32][r32_ai_connections]") {
    FakeHome h;
    const AiApp desktop = h.app("claude-desktop");
    const AiApp gemini = h.app("gemini");
    const AiApp cursor = h.app("cursor");
    for (const auto* a : {&desktop, &gemini, &cursor}) a->config.getParentDirectory().createDirectory();
    REQUIRE(connectAiApp(desktop, h.connector, h.home).ok);
    REQUIRE(connectAiApp(gemini, h.connector, h.home).ok);
    // Someone's own "tocco" in Cursor points at a different program: an uninstall must not touch it.
    REQUIRE(cursor.config.replaceWithText(R"({"mcpServers":{"tocco":{"command":"other-ai-tool","args":[]}}})"));

    const auto results = disconnectAllAiApps(h.home, h.connector);
    CHECK(results.size() == 2);
    for (const auto& r : results) { INFO(r.sentence); CHECK(r.ok); }
    CHECK(aiLinkState(desktop, h.connector) == AiLinkState::NotConnected);
    CHECK(aiLinkState(gemini, h.connector) == AiLinkState::NotConnected);
    CHECK(aiLinkState(cursor, h.connector) == AiLinkState::ConnectedElsewhere);
    CHECK(disconnectAllAiApps(h.home, h.connector).empty());   // a second run finds nothing to do
}