/**
 * ValueRules -- refuse out-of-range values with a sentence instead of storing or clamping them.
 *
 * WHY (R33 #8, the 0.1.1 stress test): an AI sent tempo 0, -120, "fast" and 100000; Tocco
 * answered "success" and quietly stored 10 or 999. Pitch "sixty" became note 0, volume
 * 1e9 dB was accepted, a bus could be routed into itself (feedback). A tool that says
 * "success" over a value it changed teaches the AI the wrong thing and hides the mistake
 * from the person. Each rule here names the field, the allowed range and what was asked.
 *
 * One function, called by the dispatcher after the schema check and before the handler,
 * so every door (MCP, file IPC, tests) gets the same refusals. Pure apart from reading the
 * song; it never changes anything.
 */
#pragma once

#include <juce_core/juce_core.h>
#include <state/StateModels.h>
#include <string>

namespace MusiqueBox {

/**
 * Inputs: the tool's name, its (already type-checked) arguments, the current song.
 * Output: an empty string when the values are acceptable, else the refusal sentence.
 */
std::string valueRuleRefusal(const std::string& tool, const juce::var& args, const ProjectState& song);

} // namespace MusiqueBox
