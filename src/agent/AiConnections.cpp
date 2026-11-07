/*
 * AiConnections.cpp -- see AiConnections.h for why this exists and the never-damage rule.
 *
 * HOW THE PIECES FIT
 *   knownAiApps()   the table of apps and where each keeps its settings
 *   aiLinkState()   reads (never writes) an app's settings to see what "tocco" points at
 *   connectAiApp() / disconnectAiApp()
 *                   route by AiConfigKind to one of three editors:
 *                     - JSON settings (Claude desktop, Cursor, Gemini, VS Code)
 *                     - Codex's TOML settings (text edit of only the [mcp_servers.tocco] block)
 *                     - Claude Code's own command (`claude mcp ...`), which owns its file
 *   Every editor goes through backUpOnce() and writeReplacing() before touching a file.
 */
#include "AiConnections.h"

namespace MusiqueBox {
namespace {

constexpr const char* kEntryName = "tocco";

// ---------------------------------------------------------------- safe file writing

/** Keep the person's original the first time Tocco changes this file. */
bool backUpOnce(const juce::File& file) {
    const juce::File backup = file.getSiblingFile(file.getFileName() + ".before-tocco");
    // N29: when an app had no file, Tocco's first Connect made one and rightly kept no copy. A second
    // Connect then copied that file as "the original", with Tocco already in it. A file naming this
    // connector has been through here, so it is not the person's original.
    if (file.loadFileAsString().contains("tocco-mcp")) return true;
    return !file.existsAsFile() || backup.existsAsFile() || file.copyFileTo(backup);
}

/** Write via a temporary file, then replace the original in one step. */
bool writeReplacing(const juce::File& file, const juce::String& text) {
    const juce::File tmp = file.getSiblingFile(file.getFileName() + ".tocco-tmp");
    if (!file.getParentDirectory().createDirectory() || !tmp.replaceWithText(text, false, false, "\n"))
        return false;
    if (tmp.moveFileTo(file)) return true;
    tmp.deleteFile();  // never leave a half-step behind
    return false;
}

/** Same path, compared the way Windows compares paths (case-insensitive, either slash). */
bool samePath(const juce::String& a, const juce::File& b) {
    const juce::String path = a.unquoted();
    // "python" or "npx" is a program name, not this connector's full path.
    return juce::File::isAbsolutePath(path) && juce::File(path) == b;
}

// ---------------------------------------------------------------- JSON settings

/** A real {...} object. JUCE's own isObject() also says yes to a [...] list, which then has no
    object inside it: writing to one crashed Tocco on a settings file shaped like that. */
bool isJsonObject(const juce::var& value) {
    return value.getDynamicObject() != nullptr;
}

/** Which top-level key holds the server list for this kind of JSON file. */
juce::Identifier jsonListKey(AiConfigKind kind) {
    return kind == AiConfigKind::JsonVsCodeServers ? juce::Identifier("servers") : juce::Identifier("mcpServers");
}

/** Read a JSON settings file. Output: false if it exists but is not a JSON object (leave it alone). */
bool readJsonSettings(const juce::File& file, juce::var& out) {
    if (!file.existsAsFile()) { out = juce::var(new juce::DynamicObject()); return true; }
    const juce::String text = file.loadFileAsString();
    if (text.trim().isEmpty()) { out = juce::var(new juce::DynamicObject()); return true; }
    return juce::JSON::parse(text, out).wasOk() && isJsonObject(out);
}

/** The arguments that ask the connector for a tool set. All is the connector's own default. */
juce::StringArray toolSetArgs(AiToolSet tools) {
    if (tools == AiToolSet::Doorway) return {"--tools", "doorway"};
    return tools == AiToolSet::Smaller ? juce::StringArray{"--tools", "smaller"} : juce::StringArray{};
}

/** The "tocco" entry an app should hold: the connector and its arguments. */
juce::var makeJsonEntry(AiConfigKind kind, const juce::File& connector, AiToolSet tools) {
    juce::DynamicObject::Ptr entry = new juce::DynamicObject();
    if (kind == AiConfigKind::JsonVsCodeServers) entry->setProperty("type", "stdio");
    entry->setProperty("command", connector.getFullPathName());
    juce::Array<juce::var> args;
    for (const auto& word : toolSetArgs(tools)) args.add(word);
    entry->setProperty("args", args);
    return juce::var(entry.get());
}

AiLinkState jsonLinkState(const AiApp& app, const juce::File& connector) {
    juce::var settings;
    if (!readJsonSettings(app.config, settings)) return AiLinkState::Unreadable;
    const juce::var entry = settings[jsonListKey(app.kind)][kEntryName];
    if (!isJsonObject(entry)) return AiLinkState::NotConnected;
    return samePath(entry["command"].toString(), connector) ? AiLinkState::Connected
                                                             : AiLinkState::ConnectedElsewhere;
}

/** Put (or with `remove`, take out) the "tocco" entry. Output: a plain-sentence failure in `why`. */
bool editJsonSettings(const AiApp& app, const juce::File& connector, bool remove, AiToolSet tools, std::string& why) {
    juce::var settings;
    if (!readJsonSettings(app.config, settings)) {
        why = app.config.getFullPathName().toStdString() + " could not be read, so Tocco left it unchanged.";
        return false;
    }
    juce::var list = settings[jsonListKey(app.kind)];
    if (!isJsonObject(list)) {
        if (remove) return true;  // nothing to take out
        if (!list.isVoid()) {     // the name is there but holds something else: not ours to replace
            why = app.config.getFullPathName().toStdString() + " has its server list in a form Tocco does not recognise, so Tocco left it unchanged.";
            return false;
        }
        list = juce::var(new juce::DynamicObject());
        settings.getDynamicObject()->setProperty(jsonListKey(app.kind), list);
    }
    if (remove) list.getDynamicObject()->removeProperty(kEntryName);
    else list.getDynamicObject()->setProperty(kEntryName, makeJsonEntry(app.kind, connector, tools));
    if (backUpOnce(app.config) && writeReplacing(app.config, juce::JSON::toString(settings))) return true;
    why = "Windows would not let Tocco save " + app.config.getFullPathName().toStdString() + ".";
    return false;
}

// ---------------------------------------------------------------- Codex TOML settings

/** TOML basic string: backslashes and quotes escaped, so any Windows path survives. */
juce::String tomlString(const juce::String& s) {
    return "\"" + s.replace("\\", "\\\\").replace("\"", "\\\"") + "\"";
}

/** The file's lines with the whole [mcp_servers.tocco] block taken out. `found` = command it had. */
juce::StringArray withoutCodexBlock(const juce::StringArray& lines, juce::String& found) {
    juce::StringArray kept;
    bool inBlock = false;
    for (const auto& line : lines) {
        const juce::String t = line.trim();
        // The block and its own sub-tables ([mcp_servers.tocco.env] ...) belong together.
        if (t.startsWith("[")) inBlock = (t == "[mcp_servers.tocco]" || t.startsWith("[mcp_servers.tocco."));
        if (!inBlock) { kept.add(line); continue; }
        if (t.startsWith("command")) found = t.fromFirstOccurrenceOf("=", false, false).trim()
                                                .unquoted().replace("\\\\", "\\");
    }
    return kept;
}

AiLinkState codexLinkState(const AiApp& app, const juce::File& connector) {
    juce::String found;
    juce::StringArray lines;
    lines.addLines(app.config.loadFileAsString());
    withoutCodexBlock(lines, found);
    if (found.isEmpty()) return AiLinkState::NotConnected;
    return samePath(found, connector) ? AiLinkState::Connected : AiLinkState::ConnectedElsewhere;
}

bool editCodexSettings(const AiApp& app, const juce::File& connector, bool remove, AiToolSet tools, std::string& why) {
    juce::String found;
    juce::StringArray lines;
    lines.addLines(app.config.loadFileAsString());
    juce::StringArray kept = withoutCodexBlock(lines, found);
    while (!kept.isEmpty() && kept[kept.size() - 1].trim().isEmpty()) kept.remove(kept.size() - 1);
    if (!remove) {
        kept.add("");
        kept.add("[mcp_servers.tocco]");
        kept.add("command = " + tomlString(connector.getFullPathName()));
        if (tools != AiToolSet::All)
            kept.add("args = [\"--tools\", \"" + toolSetArgs(tools)[1] + "\"]");
    }
    if (backUpOnce(app.config) && writeReplacing(app.config, kept.joinIntoString("\n") + "\n")) return true;
    why = "Windows would not let Tocco save " + app.config.getFullPathName().toStdString() + ".";
    return false;
}

// ---------------------------------------------------------------- Claude Code (its own command)

AiLinkState claudeCodeLinkState(const AiApp& app, const juce::File& connector) {
    // Read-only look at the file Claude Code keeps; changes go through its command.
    AiApp asJson = app;
    asJson.kind = AiConfigKind::JsonMcpServers;
    return jsonLinkState(asJson, connector);
}

bool editClaudeCode(const AiApp& app, const juce::File& connector, bool remove, AiToolSet tools, const AiHome& home, std::string& why) {
    if (!home.run || !home.claudeCli.existsAsFile()) {
        AiApp asJson = app;  // no command available: careful file edit instead
        asJson.kind = AiConfigKind::JsonMcpServers;
        return editJsonSettings(asJson, connector, remove, tools, why);
    }
    juce::String output;
    const juce::String cli = home.claudeCli.getFullPathName();
    // Replace whatever "tocco" pointed at before (on 11-03: the old Python bridge).
    if (claudeCodeLinkState(app, connector) != AiLinkState::NotConnected)
        home.run({cli, "mcp", "remove", "--scope", "user", kEntryName}, output);
    juce::StringArray add{cli, "mcp", "add", "--scope", "user", kEntryName, "--", connector.getFullPathName()};
    add.addArray(toolSetArgs(tools));
    if (remove || home.run(add, output)) return true;
    why = "Claude Code did not accept the connection: " + output.trim().toStdString();
    return false;
}

// ---------------------------------------------------------------- shared routing

bool editApp(const AiApp& app, const juce::File& connector, bool remove, AiToolSet tools, const AiHome& home, std::string& why) {
    switch (app.kind) {
        case AiConfigKind::ClaudeCodeCli: return editClaudeCode(app, connector, remove, tools, home, why);
        case AiConfigKind::CodexToml: return editCodexSettings(app, connector, remove, tools, why);
        default: return editJsonSettings(app, connector, remove, tools, why);
    }
}

/** The words the app's "tocco" entry passes to the connector, as JSON or TOML text. */
juce::String entryArgumentsText(const AiApp& app) {
    if (app.kind == AiConfigKind::CodexToml) {
        juce::StringArray lines;
        lines.addLines(app.config.loadFileAsString());
        bool inBlock = false;
        for (const auto& line : lines) {
            const juce::String t = line.trim();
            if (t.startsWith("[")) inBlock = t == "[mcp_servers.tocco]";
            if (inBlock && t.startsWith("args")) return t;
        }
        return {};
    }
    AiApp asJson = app;
    if (app.kind == AiConfigKind::ClaudeCodeCli) asJson.kind = AiConfigKind::JsonMcpServers;
    juce::var settings;
    if (!readJsonSettings(asJson.config, settings)) return {};
    return juce::JSON::toString(settings[jsonListKey(asJson.kind)][kEntryName]["args"], true);
}

AiConnectResult resultFor(const AiApp& app, bool ok, const std::string& sentence) {
    return AiConnectResult{app.name, ok, sentence};
}

// ---------------------------------------------------------------- apps the person added (R35)

constexpr const char* kOtherIdPrefix = "other-";
constexpr int kMaxOtherApps = 12;                  // the window is a list of rows, not a database
constexpr juce::int64 kMaxSettingsBytes = 4 << 20; // a settings file; anything larger is the wrong file

/** Tocco's own memory of the apps the person added, kept apart from the apps' settings. */
juce::File otherAppsFile(const AiHome& home) {
    return home.appData.getChildFile("Tocco/other-ai-apps.json");
}

/** The word stored for a list's shape. Words, not numbers, so a hand-edit cannot pick a wrong kind. */
const char* listWord(AiConfigKind kind) {
    return kind == AiConfigKind::JsonVsCodeServers ? "servers" : "mcpServers";
}

/** One remembered row, or false if it is damaged: this file can be edited by hand, so nothing is assumed. */
bool otherAppFromJson(const juce::var& row, AiApp& out) {
    const juce::String name = row["name"].toString(), path = row["config"].toString(), list = row["list"].toString();
    if (name.isEmpty() || !juce::File::isAbsolutePath(path)) return false;
    if (list != "mcpServers" && list != "servers") return false;
    out.id = kOtherIdPrefix + juce::String::toHexString(path.toLowerCase().hashCode64()).toStdString();
    out.name = name.toStdString();
    out.config = juce::File(path);
    out.kind = list == "servers" ? AiConfigKind::JsonVsCodeServers : AiConfigKind::JsonMcpServers;
    return true;
}

std::vector<AiApp> readOtherApps(const AiHome& home) {
    std::vector<AiApp> apps;
    const juce::var rows = juce::JSON::parse(otherAppsFile(home).loadFileAsString());
    if (const auto* array = rows.getArray())
        for (const auto& row : *array) {
            AiApp app;
            if (static_cast<int>(apps.size()) < kMaxOtherApps && otherAppFromJson(row, app)) apps.push_back(app);
        }
    return apps;
}

bool writeOtherApps(const AiHome& home, const std::vector<AiApp>& apps) {
    juce::Array<juce::var> rows;
    for (const auto& app : apps) {
        juce::DynamicObject::Ptr row = new juce::DynamicObject();
        row->setProperty("name", juce::String(app.name));
        row->setProperty("config", app.config.getFullPathName());
        row->setProperty("list", listWord(app.kind));
        rows.add(juce::var(row.get()));
    }
    return writeReplacing(otherAppsFile(home), juce::JSON::toString(juce::var(rows)));
}

/** A row's name from where the file lives: ".chatbox\mcp.json" becomes "chatbox (added by you)". */
std::string otherAppName(const juce::File& settings) {
    const juce::String folder = settings.getParentDirectory().getFileName().trimCharactersAtStart(".");
    const juce::String word = folder.isNotEmpty() ? folder : settings.getFileNameWithoutExtension();
    return (word.substring(0, 40) + " (added by you)").toStdString();
}

/**
 * Decide which MCP list a chosen file holds. Output: false with a sentence if it is not plainly
 * one. A guess here would write into a file that is not what it looked like, so the only blank
 * accepted is a truly empty file: any other file must already say it has a server list.
 */
bool detectListKind(const juce::File& settings, AiConfigKind& kind, std::string& why) {
    const std::string path = settings.getFullPathName().toStdString();
    if (!settings.existsAsFile()) { why = path + " could not be found."; return false; }
    if (!settings.hasFileExtension("json")) { why = "Tocco can only add a .json settings file, so it left " + path + " alone."; return false; }
    if (settings.getSize() > kMaxSettingsBytes) { why = path + " is too large to be a settings file, so Tocco left it alone."; return false; }
    juce::var json;
    if (!readJsonSettings(settings, json)) {
        why = path + " could not be read as JSON (it may hold comments), so Tocco left it alone. Try Copy the setup text instead.";
        return false;
    }
    kind = AiConfigKind::JsonMcpServers;
    if (isJsonObject(json[listWord(AiConfigKind::JsonMcpServers)])) return true;
    if (isJsonObject(json["servers"])) { kind = AiConfigKind::JsonVsCodeServers; return true; }
    if (json.getDynamicObject()->getProperties().isEmpty()) return true;
    why = path + " has no list of MCP servers, so it does not look like the right file. Tocco left it alone.";
    return false;
}

/** Take one added app out of the remembered list. Output: false if the list could not be saved. */
bool forgetOtherApp(const AiApp& app, const AiHome& home) {
    std::vector<AiApp> kept;
    for (const auto& other : readOtherApps(home)) if (other.id != app.id) kept.push_back(other);
    return writeOtherApps(home, kept);
}

/** After a clean disconnect, an added app leaves the list too; say so, or say why it could not. */
AiConnectResult leaveListIfAdded(const AiApp& app, const AiHome& home, AiConnectResult result) {
    if (!isOtherAiApp(app)) return result;
    result.sentence = forgetOtherApp(app, home) ? app.name + " no longer uses Tocco and has left this list."
                                                : app.name + " no longer uses Tocco, but Windows would not let Tocco update its list.";
    return result;
}

} // namespace

std::vector<AiApp> knownAiApps(const AiHome& home) {
    const juce::File& u = home.userProfile;
    const juce::File& a = home.appData;
    std::vector<AiApp> apps = {
        {"claude-code", "Claude Code", u.getChildFile(".claude.json"), AiConfigKind::ClaudeCodeCli},
        {"claude-desktop", "Claude (desktop app)", a.getChildFile("Claude/claude_desktop_config.json"), AiConfigKind::JsonMcpServers},
        {"codex", "Codex and ChatGPT (Codex mode)", u.getChildFile(".codex/config.toml"), AiConfigKind::CodexToml},
        {"cursor", "Cursor", u.getChildFile(".cursor/mcp.json"), AiConfigKind::JsonMcpServers},
        {"gemini", "Gemini CLI", u.getChildFile(".gemini/settings.json"), AiConfigKind::JsonMcpServers},
        {"vscode", "VS Code", a.getChildFile("Code/User/mcp.json"), AiConfigKind::JsonVsCodeServers},
        // R35: apps that run free local models, each with one published place for its MCP list.
        {"lm-studio", "LM Studio (local models)", u.getChildFile(".lmstudio/mcp.json"), AiConfigKind::JsonMcpServers},
        {"anythingllm", "AnythingLLM (local models)", a.getChildFile("anythingllm-desktop/storage/plugins/anythingllm_mcp_servers.json"), AiConfigKind::JsonMcpServers},
        {"qwen-code", "Qwen Code", u.getChildFile(".qwen/settings.json"), AiConfigKind::JsonMcpServers},
    };
    for (const auto& other : readOtherApps(home)) apps.push_back(other);
    return apps;
}

bool isOtherAiApp(const AiApp& app) {
    return juce::String(app.id).startsWith(kOtherIdPrefix);
}

AiConnectResult addOtherAiApp(const AiHome& home, const juce::File& settings) {
    const AiApp chosen{"", otherAppName(settings), settings, AiConfigKind::JsonMcpServers};
    for (const auto& app : knownAiApps(home))
        if (app.config == settings) return resultFor(chosen, false, app.name + " is already in the list.");
    std::vector<AiApp> others = readOtherApps(home);
    if (static_cast<int>(others.size()) >= kMaxOtherApps)
        return resultFor(chosen, false, "The list is full. Disconnect an app you added, then try again.");
    AiApp app = chosen;
    std::string why;
    if (!detectListKind(settings, app.kind, why)) return resultFor(chosen, false, why);
    others.push_back(app);
    if (!writeOtherApps(home, others)) return resultFor(chosen, false, "Windows would not let Tocco remember this app.");
    return resultFor(chosen, true, chosen.name + " is in the list. Its tick is on: press Connect to finish.");
}

bool aiAppPresent(const AiApp& app, const AiHome& home) {
    if (isOtherAiApp(app)) return true;  // the person pointed at it; a missing row could never be removed
    if (app.kind == AiConfigKind::ClaudeCodeCli) return home.claudeCli.existsAsFile() || app.config.existsAsFile();
    return app.config.getParentDirectory().isDirectory();  // the app made its own folder
}

AiLinkState aiLinkState(const AiApp& app, const juce::File& connector) {
    switch (app.kind) {
        case AiConfigKind::ClaudeCodeCli: return claudeCodeLinkState(app, connector);
        case AiConfigKind::CodexToml: return codexLinkState(app, connector);
        default: return jsonLinkState(app, connector);
    }
}

AiToolSet aiToolSetInUse(const AiApp& app) {
    const juce::String text = entryArgumentsText(app);
    if (text.contains("doorway")) return AiToolSet::Doorway;
    return text.contains("smaller") ? AiToolSet::Smaller : AiToolSet::All;
}

AiToolSet aiSuggestedToolSet(const AiApp&) {
    // N31, Sowily: connecting Tocco should cost nothing until Tocco is used. So every app starts on
    // the doorway, and All and Smaller stay one click away, because the choice is the point.
    return AiToolSet::Doorway;
}

AiConnectResult connectAiApp(const AiApp& app, const juce::File& connector, const AiHome& home, AiToolSet tools) {
    std::string why;
    if (aiLinkState(app, connector) == AiLinkState::Unreadable)
        return resultFor(app, false, app.name + ": its settings file could not be read, so Tocco left it unchanged.");
    if (!editApp(app, connector, false, tools, home, why)) return resultFor(app, false, app.name + ": " + why);
    if (aiLinkState(app, connector) != AiLinkState::Connected)  // read back: prove it, don't assume
        return resultFor(app, false, app.name + ": the change did not stick; nothing else was altered.");
    return resultFor(app, true, app.name + " can now use Tocco"
                                + (tools == AiToolSet::Smaller ? " with the smaller tool list"
                                   : tools == AiToolSet::Doorway ? " through its doorway list" : "")
                                + ". Start a new chat or session in it to see Tocco's tools.");
}

AiConnectResult disconnectAiApp(const AiApp& app, const juce::File& connector, const AiHome& home) {
    std::string why;
    const AiLinkState state = aiLinkState(app, connector);
    if (state == AiLinkState::NotConnected)
        return leaveListIfAdded(app, home, resultFor(app, true, app.name + " was not connected to Tocco."));
    if (state != AiLinkState::Connected)
        return resultFor(app, false, app.name + ": its \"tocco\" entry points at another program, so Tocco left it alone.");
    if (!editApp(app, connector, true, AiToolSet::All, home, why)) return resultFor(app, false, app.name + ": " + why);
    return leaveListIfAdded(app, home, resultFor(app, true, app.name + " no longer starts Tocco."));
}

std::vector<AiConnectResult> disconnectAllAiApps(const AiHome& home, const juce::File& connector) {
    std::vector<AiConnectResult> results;
    for (const auto& app : knownAiApps(home))
        if (aiLinkState(app, connector) == AiLinkState::Connected)   // only what points at THIS Tocco
            results.push_back(disconnectAiApp(app, connector, home));
    return results;
}

juce::String aiConnectionSnippet(const juce::File& connector, AiToolSet tools) {
    juce::DynamicObject::Ptr list = new juce::DynamicObject();
    list->setProperty(kEntryName, makeJsonEntry(AiConfigKind::JsonMcpServers, connector, tools));
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("mcpServers", juce::var(list.get()));
    return juce::JSON::toString(juce::var(root.get()));
}

AiHome realAiHome() {
    AiHome home;
    home.userProfile = juce::File::getSpecialLocation(juce::File::userHomeDirectory);
    home.appData = juce::File::getSpecialLocation(juce::File::userApplicationDataDirectory);
    // Claude Code's own installer puts it here; nothing is looked up on PATH.
    home.claudeCli = home.userProfile.getChildFile(".local/bin/claude.exe");
    home.run = [](const juce::StringArray& argv, juce::String& output) {
        // Rule 23: a command that hangs is stopped after 30 s, never waited on forever.
        juce::ChildProcess child;
        if (!child.start(argv, juce::ChildProcess::wantStdOut | juce::ChildProcess::wantStdErr)) return false;
        if (!child.waitForProcessToFinish(30000)) {
            child.kill();
            output = "it did not answer within 30 seconds";
            return false;
        }
        output = child.readAllProcessOutput();   // the process has ended: this returns at once
        return child.getExitCode() == 0;
    };
    return home;
}

} // namespace MusiqueBox
