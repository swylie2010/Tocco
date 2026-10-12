/**
 * PreviewText.h -- what the one preview output says about itself, in words and as data.
 * The status bar and the agent's get_engine_status both read THESE, so a person and an agent are told the same
 * thing about the same sound (R30 s2, A30-04: "expose the active source and stopping state to GUI and MCP").
 */
#pragma once

#include <engine/PreviewOwner.h>

#include <juce_core/juce_core.h>

#include <string>

namespace MusiqueBox {

/** One plain sentence about a sound that is NOT the song. Empty when nothing is being auditioned. */
inline std::string previewSentence(const PreviewState& state) {
    if (state.kind == PreviewKind::None) return {};
    return std::string("Hearing a preview, not the song (") + previewKindName(state.kind) + "): " + state.label
         + ". Press Stop to silence it.";
}

/** The same state as data for an agent. `active` false means silence; `stopping` is true only mid-stop. */
inline juce::var previewStateToVar(const PreviewState& state) {
    juce::DynamicObject::Ptr o = new juce::DynamicObject();
    o->setProperty("active", state.kind != PreviewKind::None);
    o->setProperty("kind", juce::String(previewKindName(state.kind)));
    o->setProperty("label", juce::String(state.label));
    o->setProperty("token", static_cast<juce::int64>(state.token));
    o->setProperty("stopping", state.stopping);
    o->setProperty("sentence", juce::String(previewSentence(state)));
    return juce::var(o.get());
}

} // namespace MusiqueBox
