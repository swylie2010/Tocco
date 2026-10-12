#pragma once
#include <juce_core/juce_core.h>
#include <string>

/**
 * JsonLimits.h — the one place that says how big and how deep a piece of JSON
 * may be before Tocco refuses to parse it.
 *
 * WHY THIS FILE EXISTS (R21 s2): the size and depth caps were written for the
 * IPC surface and lived inside McpServer.cpp, so the one path a human being
 * opens a downloaded file through — deserializeProject — had neither. Both
 * surfaces now call the same function, which means a change to the caps is a
 * change everywhere, and neither surface can quietly fall behind the other
 * (Rule 21).
 *
 * The scan is a single pass over the text and allocates nothing, so it can run
 * BEFORE juce::JSON::parse rather than after — which is the whole point: a cap
 * checked after the parse has already paid for the memory it was meant to save.
 */
namespace MusiqueBox {
namespace JsonLimits {

/** Largest document either surface will parse. Matches the IPC cap since F43. */
constexpr int64_t kMaxBytes = 10 * 1024 * 1024;

/** Deepest nesting either surface will parse; deeper input is a stack attack, not a song. */
constexpr int kMaxDepth = 64;

/**
 * Largest number of structural nodes (objects, arrays, and the elements inside
 * them) a document may declare. A 10 MB file can hold over three million
 * two-byte elements, and parsing those into juce::DynamicObject costs hundreds
 * of megabytes — so the byte cap alone does not bound memory. This does.
 *
 * The number is generous for real songs: the largest project the element caps
 * allow — 65,536 notes in a region, eight nodes each — is roughly half of it,
 * and a file that reached a million nodes of real content would be past the
 * byte cap first.
 */
constexpr int64_t kMaxNodes = 1000000;

/**
 * Single-pass scan of raw JSON text for the three limits above.
 *
 * @param text     The raw document, not yet parsed.
 * @param outError Populated with a refusal naming which limit was exceeded.
 * @return true when the text is within every limit and may be handed to a parser.
 *
 * Allocates nothing and parses nothing: it only counts braces, brackets and
 * commas, skipping anything inside a string literal.
 */
inline bool isWithinLimits(const juce::String& text, std::string& outError) {
    if (static_cast<int64_t>(text.getNumBytesAsUTF8()) > kMaxBytes) {
        outError = "Refused: document is larger than the " + std::to_string(kMaxBytes / (1024 * 1024))
                 + " MB limit.";
        return false;
    }

    int depth = 0;
    int64_t nodes = 0;
    bool inString = false;
    bool escaped = false;
    auto p = text.getCharPointer();
    while (!p.isEmpty()) {
        const auto c = *p;
        if (inString) {
            if (escaped)            escaped = false;
            else if (c == '\\')     escaped = true;
            else if (c == '"')      inString = false;
        } else if (c == '"') {
            inString = true;
        } else if (c == '{' || c == '[') {
            ++depth;
            ++nodes;
            if (depth > kMaxDepth) {
                outError = "Refused: JSON nesting depth is deeper than the limit of " + std::to_string(kMaxDepth) + ".";
                return false;
            }
        } else if (c == '}' || c == ']') {
            --depth;
        } else if (c == ',') {
            // Every comma outside a string separates one more element that a parser
            // would have to allocate, so commas are counted as nodes too.
            ++nodes;
        }
        if (nodes > kMaxNodes) {
            outError = "Refused: document declares more than the limit of " + std::to_string(kMaxNodes)
                     + " JSON elements.";
            return false;
        }
        ++p;
    }
    return true;
}

/** Depth-only convenience for callers that have already bounded size themselves. */
inline bool isDepthSafe(const juce::String& text, int maxDepth = kMaxDepth) {
    int depth = 0;
    bool inString = false;
    bool escaped = false;
    auto p = text.getCharPointer();
    while (!p.isEmpty()) {
        const auto c = *p;
        if (inString) {
            if (escaped)            escaped = false;
            else if (c == '\\')     escaped = true;
            else if (c == '"')      inString = false;
        } else if (c == '"') {
            inString = true;
        } else if (c == '{' || c == '[') {
            if (++depth > maxDepth) return false;
        } else if (c == '}' || c == ']') {
            --depth;
        }
        ++p;
    }
    return true;
}

} // namespace JsonLimits
} // namespace MusiqueBox
