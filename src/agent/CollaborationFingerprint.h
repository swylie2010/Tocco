/** Worker-only content fingerprints. Paths alone never prove source identity. */
#pragma once
#include <state/StateModels.h>
#include <juce_core/juce_core.h>
namespace MusiqueBox {
std::string collaborationSourceFingerprint(const ProjectState& project, std::string& error);
bool validateCollaborationEvidence(const ProjectState& project, const juce::var& evidence, std::string& error);
}
