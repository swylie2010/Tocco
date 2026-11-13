#pragma once
/*
 * McpToolSets.h -- how much of Tocco an AI is shown at the start of a conversation.
 *
 * WHY THIS EXISTS (R36, 2026-11-06)
 *   Tocco's whole tool list is 328 tools, about 42,000 tokens, sent before an AI hears a word.
 *   A large cloud model holds that easily; a small local model may run out of memory before it
 *   starts. Sowily: "allow the tool choice to be a choice. I don't want to lock people into
 *   something today that by tomorrow is unnecessary."
 *
 * SO NOTHING HERE TAKES A TOOL AWAY
 *   - The set is a per-app choice in Connect an AI, and "all" stays the default.
 *   - The smaller set changes only what is LISTED. Every tool still works if called by name.
 *   - A listed find_tools hands over any other tool's definition, so a smaller-set AI can reach
 *     all of Tocco a piece at a time.
 *   - When models outgrow this, people change one choice and this file can simply go.
 *
 * Header-only and free of the app, because tocco-mcp.exe uses it too. The tests check that every
 * name here exists, that the introduction's tools are all included, and what the list costs.
 */

#include <agent/McpHandshake.h>
#include <juce_core/juce_core.h>
#include <algorithm>
#include <array>
#include <string_view>
#include <vector>

namespace mcp_tool_sets {

/** A small model's start: make a song, hear it, fix it, mix it, save it, and ask for help. */
inline constexpr std::array<std::string_view, 56> kSmallerSet{
    // Reading the song, cheaply
    "get_selected_musical_context", "set_selection", "get_state_delta", "get_shadow_state",
    "list_tracks", "get_midi_notes", "get_gui_status", "search_help",
    // Writing music
    "add_track", "create_midi_region", "add_notes", "update_midi_note", "delete_midi_notes",
    "list_instrument_presets", "set_track_instrument", "generate_drummer_pattern", "add_section",
    // Options the person hears before they keep them
    "request_musical_options", "list_musical_operations", "submit_musical_option",
    "render_musical_proposal", "accept_musical_proposal", "reject_musical_proposal",
    // Arranging and mixing
    "rename_track", "delete_track", "move_region", "duplicate_region", "delete_region",
    "set_volume", "set_pan", "toggle_mute", "add_insert_effect", "remove_insert_effect",
    // Song settings and playing
    "set_tempo", "set_time_signature", "set_project_key", "read_song_feel", "set_song_feel", "play", "stop", "seek", "undo", "redo",
    // Hearing, saving and sharing
    "listen", "what_can_you_hear", "what_can_you_play", "read_song_card", "check_part_fit", "new_project", "load_project", "save_project", "render_to_file", "export_stems",
    // Long jobs and pop-ups
    "get_job", "list_dialogs", "answer_dialog"};

inline constexpr const char* kFindTools = "find_tools";

/* N31 (2026-11-06). Sowily did not know a connected app could spend about 42,000 tokens on Tocco's
 * list in conversations that never touch Tocco, and asked that this never happen. So the doorway
 * lists two tools: find_tools, and run_tool, which runs any other tool by name. An app may refuse
 * to call a tool it was not shown, and run_tool does not depend on the answer to that. */
inline constexpr const char* kRunTool = "run_tool";

/** What a doorway AI is told, added to the normal introduction. */
inline constexpr const char* kDoorwayNote =
    "\n\nYou have Tocco's doorway list, so Tocco costs almost nothing until it is used. Call find_tools with "
    "words for what you want to do; it returns matching tools and their arguments. Then call run_tool with "
    "that tool's name and its arguments. Every Tocco tool works this way.";

/** What a smaller-set AI is told, added to the normal introduction. */
inline constexpr const char* kSmallerSetNote =
    "\n\nYou have Tocco's smaller tool list, chosen to save memory. Tocco has many more tools and all of them "
    "work: find_tools describes any of them by topic (for example \"automation\" or \"sidechain\"), and you can "
    "then call the one you need by name.";

/** The largest number of definitions one find_tools answer holds, so it stays cheap to read. */
inline constexpr int kMaxFound = 8;

inline bool isInSmallerSet(const juce::String& name) {
    return std::find(kSmallerSet.begin(), kSmallerSet.end(), name.toStdString()) != kSmallerSet.end();
}

/** The definition of find_tools itself, in the same shape as every other tool. */
inline juce::var findToolsDefinition() {
    juce::DynamicObject::Ptr query = new juce::DynamicObject();
    query->setProperty("type", "string");
    query->setProperty("description", "Words for what you want to do, for example \"tempo ramp\".");
    juce::DynamicObject::Ptr properties = new juce::DynamicObject();
    properties->setProperty("query", juce::var(query.get()));
    juce::DynamicObject::Ptr schema = new juce::DynamicObject();
    schema->setProperty("type", "object");
    schema->setProperty("properties", juce::var(properties.get()));
    schema->setProperty("required", juce::Array<juce::var>{"query"});
    juce::DynamicObject::Ptr tool = new juce::DynamicObject();
    tool->setProperty("name", kFindTools);
    tool->setProperty("description", "Find any of Tocco's other tools by topic. Returns their full definitions; "
                                     "call one by name afterwards.");
    tool->setProperty("inputSchema", juce::var(schema.get()));
    return juce::var(tool.get());
}

/** The definition of run_tool, in the same shape as every other tool. */
inline juce::var runToolDefinition() {
    juce::DynamicObject::Ptr name = new juce::DynamicObject();
    name->setProperty("type", "string");
    name->setProperty("description", "The tool's exact name, from find_tools.");
    juce::DynamicObject::Ptr arguments = new juce::DynamicObject();
    arguments->setProperty("type", "object");
    arguments->setProperty("description", "That tool's arguments.");
    juce::DynamicObject::Ptr properties = new juce::DynamicObject();
    properties->setProperty("name", juce::var(name.get()));
    properties->setProperty("arguments", juce::var(arguments.get()));
    juce::DynamicObject::Ptr schema = new juce::DynamicObject();
    schema->setProperty("type", "object");
    schema->setProperty("properties", juce::var(properties.get()));
    schema->setProperty("required", juce::Array<juce::var>{"name"});
    juce::DynamicObject::Ptr tool = new juce::DynamicObject();
    tool->setProperty("name", kRunTool);
    tool->setProperty("description", "Run any Tocco tool by name. Use find_tools first to learn its arguments.");
    tool->setProperty("inputSchema", juce::var(schema.get()));
    return juce::var(tool.get());
}

/** The doorway's whole list: two tools. No input, because it does not depend on the full list. */
inline juce::var doorwayToolsList() {
    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    result->setProperty("tools", juce::Array<juce::var>{findToolsDefinition(), runToolDefinition()});
    return juce::var(result.get());
}

/**
 * Turn a run_tool call into the call it stands for.
 * Input: a tools/call message for run_tool. Output: a new message for the named tool, with the
 * same id; the input is not changed. A missing name stays empty, and the caller refuses it.
 */
inline juce::var unwrapRunTool(const juce::var& msg) {
    juce::DynamicObject::Ptr params = new juce::DynamicObject();
    params->setProperty("name", msg["params"]["arguments"]["name"]);
    const juce::var inner = msg["params"]["arguments"]["arguments"];
    params->setProperty("arguments", inner.isObject() ? inner : juce::var(new juce::DynamicObject()));
    juce::DynamicObject::Ptr call = new juce::DynamicObject();
    call->setProperty("jsonrpc", "2.0");
    call->setProperty("id", msg["id"]);
    call->setProperty("method", "tools/call");
    call->setProperty("params", juce::var(params.get()));
    return juce::var(call.get());
}

/**
 * Cut a tools/list result down to the smaller set.
 * Input: a `result` object holding "tools". Output: a new result; the input is not changed.
 * An input with no tools list is returned as it is: an error stays an error.
 */
inline juce::var smallerToolsList(const juce::var& fullResult) {
    const auto* tools = fullResult["tools"].getArray();
    if (tools == nullptr) return fullResult;
    juce::Array<juce::var> kept;
    for (const auto& tool : *tools)
        if (isInSmallerSet(tool["name"].toString())) kept.add(tool);
    kept.add(findToolsDefinition());
    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    result->setProperty("tools", kept);
    return juce::var(result.get());
}

/** How well one tool matches: a word in its name counts for more than one in its description. */
inline int matchScore(const juce::var& tool, const juce::StringArray& words) {
    const juce::String name = tool["name"].toString().toLowerCase();
    const juce::String description = tool["description"].toString().toLowerCase();
    int score = 0;
    for (const auto& word : words)
        score += (name.contains(word) ? 3 : 0) + (description.contains(word) ? 1 : 0);
    return score;
}

/**
 * The best tools for a topic, best first, at most kMaxFound.
 * Input: the whole tool list, and the words asked for (case does not matter).
 * Output: their full definitions. No side effects.
 */
inline juce::Array<juce::var> findTools(const juce::var& allTools, const juce::String& query) {
    juce::StringArray words;
    words.addTokens(query.toLowerCase(), " ,;", "\"");
    // Words of one or two letters ("a", "to") appear in nearly every description, so they say nothing.
    for (int i = words.size() - 1; i >= 0; --i) if (words[i].length() < 3) words.remove(i);
    std::vector<std::pair<int, int>> ranked;   // score, then position: equal scores keep list order
    const auto* tools = allTools.getArray();
    for (int i = 0; tools != nullptr && i < tools->size(); ++i)
        if (const int score = matchScore((*tools)[i], words); score > 0) ranked.emplace_back(-score, i);
    std::sort(ranked.begin(), ranked.end());
    juce::Array<juce::var> found;
    for (size_t i = 0; i < ranked.size() && i < static_cast<size_t>(kMaxFound); ++i)
        found.add((*tools)[ranked[i].second]);
    return found;
}

} // namespace mcp_tool_sets
