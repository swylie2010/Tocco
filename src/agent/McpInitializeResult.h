#pragma once
/*
 * McpInitializeResult.h -- the one place the answer to MCP `initialize` is built.
 *
 * R32: two programs answer an AI's first message -- the Tocco window (McpServer) and the
 * connector tocco-mcp.exe, which answers at once even before a window is open. If each
 * built its own answer they would drift apart and an AI would meet two different Toccos.
 * Both call makeInitializeResult(), so they cannot.
 */

#include <agent/McpHandshake.h>
#include <common/Version.h>
#include <juce_core/juce_core.h>

namespace mcp_handshake {

/** The name an MCP client shows for Tocco: just "Tocco" (R32 Stage 1; was "ToccoPairStudio"). */
inline constexpr const char* kServerName = "Tocco";

/**
 * Build the `result` object of an initialize reply.
 * Input: the protocol version the client asked for (may be empty).
 * Output: protocolVersion (negotiated), capabilities, serverInfo, instructions. No side effects.
 */
inline juce::var makeInitializeResult(const juce::String& requestedVersion) {
    juce::DynamicObject::Ptr capabilities = new juce::DynamicObject();
    capabilities->setProperty("tools", juce::var(new juce::DynamicObject()));
    capabilities->setProperty("resources", juce::var(new juce::DynamicObject()));

    juce::DynamicObject::Ptr serverInfo = new juce::DynamicObject();
    serverInfo->setProperty("name", kServerName);
    serverInfo->setProperty("version", juce::String(MusiqueBox::getVersion()));

    juce::DynamicObject::Ptr result = new juce::DynamicObject();
    result->setProperty("protocolVersion",
        juce::String(negotiateProtocolVersion(requestedVersion.toStdString())));
    result->setProperty("capabilities", juce::var(capabilities.get()));
    result->setProperty("serverInfo", juce::var(serverInfo.get()));
    result->setProperty("instructions", juce::String(kInstructions));
    return juce::var(result.get());
}

} // namespace mcp_handshake
