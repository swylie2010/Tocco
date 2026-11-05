/**
 * McpToolResult -- every answer to an MCP `tools/call` carries `content`.
 *
 * WHY (R33 #4, the 0.1.1 stress test): 18 tools answered with a bare result object, e.g.
 * {"result":{"tracks":[...]}}. MCP says a tool result is {"content":[...]}; Claude Code
 * showed those 18 as "completed with no output", which made the whole Keep/Reject musical
 * loop invisible to an AI. This one function is applied at the two places every reply
 * passes: the window's sendResponse (for tool calls) and the connector, which knows the
 * method of every request it relays. The original object is kept as `structuredContent`,
 * so a client that reads structured results still gets the fields themselves.
 *
 * Header-only and juce_core-only so the connector (tocco-mcp.exe) can share it.
 */
#pragma once

#include <juce_core/juce_core.h>

namespace MusiqueBox::mcp_tool_result {

/** True when `result` already has the content array MCP requires. */
inline bool hasContent(const juce::var& result) {
    return result.getDynamicObject() != nullptr && result["content"].isArray();
}

/** R33 #12: some replies used Windows line ends inside their text and some did not. One
    shape for every text block: plain LF. Side effect: rewrites result.content[*].text. */
inline void normaliseLineEnds(juce::var& result) {
    if (auto* blocks = result["content"].getArray())
        for (auto& block : *blocks)
            if (auto* b = block.getDynamicObject())
                if (b->getProperty("type").toString() == "text")
                    b->setProperty("text", b->getProperty("text").toString().replace(juce::String::charToString(static_cast<juce::juce_wchar>(13)) + juce::String::charToString(static_cast<juce::juce_wchar>(10)), juce::String::charToString(static_cast<juce::juce_wchar>(10))));
}

/**
 * Give a tools/call reply a `content` array if it has none.
 * Input/output: the whole JSON-RPC reply (an error reply, or one with content, is left alone).
 * Side effect: adds result.content = [{type:"text", text:<the result as JSON>}] and
 * result.structuredContent = <the original fields>; the original fields stay where they were.
 */
inline void ensureContent(juce::var& reply) {
    auto* root = reply.getDynamicObject();
    if (root == nullptr) return;
    juce::var result = root->getProperty("result");
    auto* fields = result.getDynamicObject();
    if (fields == nullptr) return;
    if (hasContent(result)) { normaliseLineEnds(result); return; }
    juce::DynamicObject::Ptr structured = new juce::DynamicObject();
    for (const auto& prop : fields->getProperties())
        if (prop.name.toString() != "_meta") structured->setProperty(prop.name, prop.value);
    juce::DynamicObject::Ptr block = new juce::DynamicObject();
    block->setProperty("type", "text");
    block->setProperty("text", juce::JSON::toString(juce::var(structured.get()), true));
    juce::Array<juce::var> content;
    content.add(juce::var(block.get()));
    // Added BESIDE the original fields, never instead of them: scripts and older clients read
    // result.<field> directly, and MCP clients ignore fields they do not know.
    fields->setProperty("content", content);
    fields->setProperty("structuredContent", juce::var(structured.get()));
}

/**
 * R33 #9: JSON may carry a NUL character as the six-character escape \u0000, but Tocco's
 * strings end at a NUL, so the parser saw a broken message and answered "Parse error"
 * (-32700) to valid JSON. This swaps each escaped NUL for \u2400 (the visible "NUL"
 * symbol) so the message parses and can be refused by name.
 * Input/output: the raw line. Output: true if one was found.
 */
inline bool neutraliseEscapedNul(juce::String& line) {
    const juce::String nulEscape = juce::String::charToString('\\') + "u0000";
    if (!line.containsIgnoreCase(nulEscape)) return false;
    juce::String out;
    bool found = false;
    for (int i = 0; i < line.length(); ++i) {
        const auto c = line[i];
        if (c == '\\' && i + 1 < line.length()) {
            if ((line[i + 1] == 'u' || line[i + 1] == 'U') && line.substring(i + 2, i + 6) == "0000") {
                out << juce::String::charToString('\\') << "u2400"; i += 5; found = true; continue;
            }
            out << juce::String::charToString(c) << juce::String::charToString(line[i + 1]); ++i; continue;
        }
        out << juce::String::charToString(c);
    }
    line = out;
    return found;
}

/** The sentence an AI gets back when its request carried a NUL character. */
inline const char* const kNulRefusal =
    "A text value contains a NUL character (the escape backslash-u0000). Tocco does not accept "
    "NUL in names or any other text; remove it and send the request again.";

} // namespace MusiqueBox::mcp_tool_result
