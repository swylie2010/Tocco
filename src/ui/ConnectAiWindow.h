#pragma once
/*
 * ConnectAiWindow.h -- Options > Connect an AI...
 *
 * R32 (Sowily, 2026-11-04: "we need to build something that can help an AI connect into
 * Tocco fluidly"). One window, one purpose: tick the AI apps on this PC that should be able
 * to use Tocco and press Connect. The work is AiConnections (agent/AiConnections.h); this
 * window only shows it, runs it off the window thread (Claude Code's own command can take a
 * few seconds) and says, one sentence per app, what happened.
 */
#include <agent/AiConnections.h>
#include <juce_gui_basics/juce_gui_basics.h>
#include <memory>

namespace MusiqueBox {

/** Opens the Connect an AI window (non-modal; closing it never undoes anything). */
void openConnectAiWindow();

/** The window's contents, built against any folders. Tests paint this; real use goes above. */
std::unique_ptr<juce::Component> makeConnectAiPanel(const AiHome& home, const juce::File& connector);

} // namespace MusiqueBox
