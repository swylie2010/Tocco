/** Worker-only content fingerprints. Paths alone never prove source identity. */
#pragma once
#include <state/StateModels.h>
#include <juce_core/juce_core.h>
namespace MusiqueBox {
std::string collaborationSourceFingerprint(const ProjectState& project, std::string& error);
bool validateCollaborationEvidence(const ProjectState& project, const juce::var& evidence, std::string& error,
    const ProjectState* candidate = nullptr);
/** Cheap final Keep check, including after asynchronous hash verification finished. */
bool freshCollaborationObservation(const ProjectState&, const juce::var&, std::string& error);
/** True when plugin DSP/dependencies require a fresh, observation-based comparison. */
bool collaborationUsesPlugins(const ProjectState& project);
}
