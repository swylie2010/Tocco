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

/** Which top-level key holds the server list for this kind of JSON file. */
juce::Identifier jsonListKey(AiConfigKind kind) {
    return kind == AiConfigKind::JsonVsCodeServers ? juce::Identifier("servers") : juce::Identifier("mcpServers");
}

/** Read a JSON settings file. Output: false if it exists but is not a JSON object (leave it alone). */
bool readJsonSettings(const juce::File& file, juce::var& out) {
    if (!file.existsAsFile()) { out = juce::var(new juce::DynamicObject()); return true; }
    const juce::String text = file.loadFileAsString();
    if (text.trim().isEmpty()) { out = juce::var(new juce::DynamicObject()); return true; }
    return juce::JSON::parse(text, out).wasOk() && out.isObject();
}

/** The "tocco" entry an app should hold: the connector, no arguments. */
juce::var makeJsonEntry(AiConfigKind kind, const juce::File& connector) {
    juce::DynamicObject::Ptr entry = new juce::DynamicObject();
    if (kind == AiConfigKind::JsonVsCodeServers) entry->setProperty("type", "stdio");
    entry->setProperty("command", connector.getFullPathName());
    entry->setProperty("args", juce::Array<juce::var>());
    return juce::var(entry.get());
}

AiLinkState jsonLinkState(const AiApp& app, const juce::File& connector) {
    juce::var settings;
    if (!readJsonSettings(app.config, settings)) return AiLinkState::Unreadable;
    const juce::var entry = settings[jsonListKey(app.kind)][kEntryName];
    if (!entry.isObject()) return AiLinkState::NotConnected;
    return samePath(entry["command"].toString(), connector) ? AiLinkState::Connected
                                                             : AiLinkState::ConnectedElsewhere;
}

/** Put (or with `remove`, take out) the "tocco" entry. Output: a plain-sentence failure in `why`. */
bool editJsonSettings(const AiApp& app, const juce::File& connector, bool remove, std::string& why) {
    juce::var settings;
    if (!readJsonSettings(app.config, settings)) {
        why = app.config.getFullPathName().toStdString() + " could not be read, so Tocco left it unchanged.";
        return false;
    }
    juce::var list = settings[jsonListKey(app.kind)];
    if (!list.isObject()) {
        if (remove) return true;  // nothing to take out
        list = juce::var(new juce::DynamicObject());
        settings.getDynamicObject()->setProperty(jsonListKey(app.kind), list);
    }
    if (remove) list.getDynamicObject()->removeProperty(kEntryName);
    else list.getDynamicObject()->setProperty(kEntryName, makeJsonEntry(app.kind, connector));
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

bool editCodexSettings(const AiApp& app, const juce::File& connector, bool remove, std::string& why) {
    juce::String found;
    juce::StringArray lines;
    lines.addLines(app.config.loadFileAsString());
    juce::StringArray kept = withoutCodexBlock(lines, found);
    while (!kept.isEmpty() && kept[kept.size() - 1].trim().isEmpty()) kept.remove(kept.size() - 1);
    if (!remove) {
        kept.add("");
        kept.add("[mcp_servers.tocco]");
        kept.add("command = " + tomlString(connector.getFullPathName()));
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

bool editClaudeCode(const AiApp& app, const juce::File& connector, bool remove, const AiHome& home, std::string& why) {
    if (!home.run || !home.claudeCli.existsAsFile()) {
        AiApp asJson = app;  // no command available: careful file edit instead
        asJson.kind = AiConfigKind::JsonMcpServers;
        return editJsonSettings(asJson, connector, remove, why);
    }
    juce::String output;
    const juce::String cli = home.claudeCli.getFullPathName();
    // Replace whatever "tocco" pointed at before (on 11-03: the old Python bridge).
    if (claudeCodeLinkState(app, connector) != AiLinkState::NotConnected)
        home.run({cli, "mcp", "remove", "--scope", "user", kEntryName}, output);
    if (remove || home.run({cli, "mcp", "add", "--scope", "user", kEntryName, "--", connector.getFullPathName()}, output))
        return true;
    why = "Claude Code did not accept the connection: " + output.trim().toStdString();
    return false;
}

// ---------------------------------------------------------------- shared routing

bool editApp(const AiApp& app, const juce::File& connector, bool remove, const AiHome& home, std::string& why) {
    switch (app.kind) {
        case AiConfigKind::ClaudeCodeCli: return editClaudeCode(app, connector, remove, home, why);
        case AiConfigKind::CodexToml: return editCodexSettings(app, connector, remove, why);
        default: return editJsonSettings(app, connector, remove, why);
    }
}

AiConnectResult resultFor(const AiApp& app, bool ok, const std::string& sentence) {
    return AiConnectResult{app.name, ok, sentence};
}

} // namespace

std::vector<AiApp> knownAiApps(const AiHome& home) {
    const juce::File& u = home.userProfile;
    const juce::File& a = home.appData;
    return {
        {"claude-code", "Claude Code", u.getChildFile(".claude.json"), AiConfigKind::ClaudeCodeCli},
        {"claude-desktop", "Claude (desktop app)", a.getChildFile("Claude/claude_desktop_config.json"), AiConfigKind::JsonMcpServers},
        {"codex", "Codex and ChatGPT (Codex mode)", u.getChildFile(".codex/config.toml"), AiConfigKind::CodexToml},
        {"cursor", "Cursor", u.getChildFile(".cursor/mcp.json"), AiConfigKind::JsonMcpServers},
        {"gemini", "Gemini CLI", u.getChildFile(".gemini/settings.json"), AiConfigKind::JsonMcpServers},
        {"vscode", "VS Code", a.getChildFile("Code/User/mcp.json"), AiConfigKind::JsonVsCodeServers},
    };
}

bool aiAppPresent(const AiApp& app, const AiHome& home) {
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

AiConnectResult connectAiApp(const AiApp& app, const juce::File& connector, const AiHome& home) {
    std::string why;
    if (aiLinkState(app, connector) == AiLinkState::Unreadable)
        return resultFor(app, false, app.name + ": its settings file could not be read, so Tocco left it unchanged.");
    if (!editApp(app, connector, false, home, why)) return resultFor(app, false, app.name + ": " + why);
    if (aiLinkState(app, connector) != AiLinkState::Connected)  // read back: prove it, don't assume
        return resultFor(app, false, app.name + ": the change did not stick; nothing else was altered.");
    return resultFor(app, true, app.name + " can now use Tocco. Start a new chat or session in it to see Tocco's tools.");
}

AiConnectResult disconnectAiApp(const AiApp& app, const juce::File& connector, const AiHome& home) {
    std::string why;
    const AiLinkState state = aiLinkState(app, connector);
    if (state == AiLinkState::NotConnected) return resultFor(app, true, app.name + " was not connected to Tocco.");
    if (state != AiLinkState::Connected)
        return resultFor(app, false, app.name + ": its \"tocco\" entry points at another program, so Tocco left it alone.");
    if (!editApp(app, connector, true, home, why)) return resultFor(app, false, app.name + ": " + why);
    return resultFor(app, true, app.name + " no longer starts Tocco.");
}

std::vector<AiConnectResult> disconnectAllAiApps(const AiHome& home, const juce::File& connector) {
    std::vector<AiConnectResult> results;
    for (const auto& app : knownAiApps(home))
        if (aiLinkState(app, connector) == AiLinkState::Connected)   // only what points at THIS Tocco
            results.push_back(disconnectAiApp(app, connector, home));
    return results;
}

juce::String aiConnectionSnippet(const juce::File& connector) {
    juce::DynamicObject::Ptr list = new juce::DynamicObject();
    list->setProperty(kEntryName, makeJsonEntry(AiConfigKind::JsonMcpServers, connector));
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
