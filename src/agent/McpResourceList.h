#pragma once
/*
 * McpResourceList.h -- the one place Tocco's MCP resource list is built.
 *
 * WHY THIS EXISTS (R39 / N56, 2026-11-12)
 *   Claude2 measured that opening Claude Desktop opened Tocco every time. AI apps ask
 *   "resources/list" on their own when they connect, and the connector (tocco-mcp.exe) could
 *   not answer it, so it opened the Tocco window just to read a list that never changes.
 *   Sowily: the MCP server matters "only when the user wants it, not every single time Claude
 *   is opened". The list is fixed (it names resources; it does not read them), so both the
 *   window (McpServer) and the connector build it here and can never disagree.
 *
 *   Reading a resource (resources/read) still goes to the window: that is the AI actually
 *   asking for something, and the window is the code that builds the content.
 */

#include <juce_core/juce_core.h>

namespace mcp_resources {

/** One entry of the list. Output: a {uri, name, description, mimeType} object. No side effects. */
inline juce::var makeEntry(const char* uri, const char* name, const char* description, const char* mimeType) {
    juce::DynamicObject::Ptr entry = new juce::DynamicObject();
    entry->setProperty("uri", uri);
    entry->setProperty("name", name);
    entry->setProperty("description", description);
    entry->setProperty("mimeType", mimeType);
    return juce::var(entry.get());
}

/** The `result` of resources/list: {resources: [...]}, the same nine every time. No side effects. */
inline juce::var makeResourcesListResult() {
    juce::Array<juce::var> list;
    list.add(makeEntry("tocco://project/shadow_state", "Project Shadow State",
        "The complete current project shadow state, including all tracks, regions, and playback parameters.", "application/json"));
    list.add(makeEntry("tocco://docs/command_reference", "Command Reference",
        "Documentation listing all available commands and schemas.", "text/markdown"));
    list.add(makeEntry("tocco://theory/scales", "Theory Scales",
        "A reference database of musical scales and their step intervals.", "application/json"));
    list.add(makeEntry("tocco://theory/operations", "Musical Operations Catalogue",
        "F54: the versioned catalogue of bounded musical operations Tocco can calculate.", "application/json"));
    list.add(makeEntry("tocco://packs/schema", "Style Pack Contract",
        "F55: tocco.style-pack.1 -- the operations, checks, measures and limits a pack may use.", "application/json"));
    list.add(makeEntry("tocco://theory/chords", "Theory Chords",
        "A reference database of musical chords and their semitone offsets.", "application/json"));
    list.add(makeEntry("tocco://theory/rhythms", "Theory Rhythms",
        "A reference database of standard rhythm patterns.", "application/json"));
    list.add(makeEntry("tocco://theory/tunings", "Theory Tunings",
        "A reference database of tuning systems and cents offsets.", "application/json"));
    list.add(makeEntry("tocco://docs/how_to_compose", "How to Compose Guide",
        "A guide for AI agents on how to compose music inside Tocco using MCP.", "text/markdown"));
    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    result->setProperty("resources", list);
    return juce::var(result.get());
}

/** The `result` of resources/templates/list: Tocco has no URI templates, so an empty list. */
inline juce::var makeResourceTemplatesListResult() {
    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    result->setProperty("resourceTemplates", juce::Array<juce::var>());
    return juce::var(result.get());
}

} // namespace mcp_resources
