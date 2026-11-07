#pragma once
/*
 * AiConnections.h -- "Connect an AI...": find the AI apps on this PC and tell each one how
 * to reach Tocco, or forget it again.
 *
 * WHY THIS EXISTS (R32 Stage 3 item 12, 2026-11-04)
 *   Sowily: "we need to build something that can help an AI connect into Tocco fluidly."
 *   On his second computer an AI had to edit settings by hand, and ChatGPT never managed it.
 *   Each AI app keeps a list of the programs it may start ("MCP servers") in its own
 *   settings. This module adds one entry, named "tocco", pointing at tocco-mcp.exe beside
 *   the installed Tocco -- and can take it out again.
 *
 * THE RULE: MAY MISS, NEVER DAMAGE. These are other programs' settings files.
 *   - A file that cannot be read as what it should be is left exactly as it is, and the
 *     result says so in one sentence. It is never "repaired" or overwritten.
 *   - The first time Tocco changes a file, a copy is kept beside it ("<name>.before-tocco").
 *   - Every write goes to a temporary file first and replaces the original in one step.
 *   - Only the "tocco" entry is ever touched. Disconnect removes it only if it still points
 *     at THIS Tocco's connector, so a person's own setup is never removed by mistake.
 *   - Where the app has its own command for this (Claude Code: `claude mcp add`), that is
 *     used instead of editing its file, because the app rewrites that file itself.
 *
 * Everything takes an AiHome (the folders and command runner to use), so tests run against
 * throwaway folders and never the real PC's settings.
 */

#include <juce_core/juce_core.h>
#include <functional>
#include <string>
#include <vector>

namespace MusiqueBox {

/** Runs one program with arguments; returns false if it could not run or exited non-zero. */
using AiCommandRunner = std::function<bool(const juce::StringArray& argv, juce::String& output)>;

/** Where to look. Real use: the person's folders and a real process runner. Tests: temp folders. */
struct AiHome {
    juce::File userProfile;   // %USERPROFILE%
    juce::File appData;       // %APPDATA% (Roaming)
    juce::File claudeCli;     // claude.exe if found, else empty
    AiCommandRunner run;      // may be empty: then no command is ever run
};

/** How an app stores its list of MCP servers. */
enum class AiConfigKind {
    ClaudeCodeCli,     // `claude mcp add/remove --scope user`, read back from ~/.claude.json
    JsonMcpServers,    // { "mcpServers": { "tocco": { "command": ..., "args": [] } } }
    JsonVsCodeServers, // { "servers": { "tocco": { "type": "stdio", "command": ..., "args": [] } } }
    CodexToml          // [mcp_servers.tocco] command = "..."
};

struct AiApp {
    std::string id;           // stable key, e.g. "claude-desktop"
    std::string name;         // what the person sees, e.g. "Claude (desktop app)"
    juce::File config;        // the settings file this app reads
    AiConfigKind kind;
};

enum class AiLinkState { NotConnected, Connected, ConnectedElsewhere, Unreadable };

/**
 * R36: how many of Tocco's tools an app's AI is shown at the start. Sowily: "allow the tool choice
 * to be a choice." Smaller changes only what is listed, never what works (agent/McpToolSets.h).
 */
// N31: Doorway lists two tools and reaches all of them; it is what Connect suggests.
enum class AiToolSet { All, Smaller, Doorway };

struct AiConnectResult {
    std::string appName;
    bool ok = false;
    std::string sentence;     // one plain sentence for the person, success or not
};

/**
 * Every app Tocco can connect: the ones it ships knowing, then the ones the person added.
 * Reads Tocco's remembered list; a damaged row in it is skipped. Changes nothing.
 */
std::vector<AiApp> knownAiApps(const AiHome& home);

/**
 * R35 (2026-11-06): add an app Tocco has never heard of, from the settings file the person
 * chose. Sowily: home users and people in Asia may have "local free models they want to connect."
 * Input: a file the person picked, so it is treated as untrusted: only a JSON file that plainly
 * holds an MCP list (or is empty) is accepted. Output: one plain sentence either way.
 * Side effect: remembers the app in %APPDATA%\Tocco\other-ai-apps.json. The chosen file itself
 * is NOT changed here; that only happens when the person presses Connect.
 */
AiConnectResult addOtherAiApp(const AiHome& home, const juce::File& settings);

/** Was this row added by the person, rather than shipped with Tocco? */
bool isOtherAiApp(const AiApp& app);

/** Is this app on the PC? (its settings folder exists, or for Claude Code its command). */
bool aiAppPresent(const AiApp& app, const AiHome& home);

/** Does the app's "tocco" entry point at this connector, another program, or nothing? */
AiLinkState aiLinkState(const AiApp& app, const juce::File& connector);

/** Add or update the app's "tocco" entry so it starts `connector`, showing `tools`. */
AiConnectResult connectAiApp(const AiApp& app, const juce::File& connector, const AiHome& home,
                             AiToolSet tools = AiToolSet::All);

/** The tool set the app's "tocco" entry asks for now. Read only. */
AiToolSet aiToolSetInUse(const AiApp& app);

/** What a not-yet-connected app should start with: Smaller for apps that run local models. */
AiToolSet aiSuggestedToolSet(const AiApp& app);

/**
 * Remove the app's "tocco" entry, only if it points at `connector`.
 * An app the person added also leaves Tocco's list, since that is the only way to remove a row.
 */
AiConnectResult disconnectAiApp(const AiApp& app, const juce::File& connector, const AiHome& home);

/**
 * Uninstall (R32, 2026-11-04): take "tocco" out of every app whose entry points at THIS
 * connector, so no AI app keeps trying to start a program that is gone. Apps pointing
 * elsewhere, or whose settings cannot be read, are left exactly as they are.
 * Output: one result per app that WAS connected (empty when none were).
 */
std::vector<AiConnectResult> disconnectAllAiApps(const AiHome& home, const juce::File& connector);

/** The real folders of the person running Tocco, and a real command runner. */
AiHome realAiHome();

/** The exact text to paste into an app Tocco does not know: a standard MCP server entry. */
juce::String aiConnectionSnippet(const juce::File& connector, AiToolSet tools = AiToolSet::All);

} // namespace MusiqueBox
