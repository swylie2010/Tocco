/** Worker-only content fingerprints. Paths alone never prove source identity. */
#pragma once
#include <state/StateModels.h>
#include <juce_core/juce_core.h>
#include <map>
namespace MusiqueBox {
/**
 * R37 N19: file hashes kept for ONE preview job. A preview fingerprinted the song and the
 * candidate before and after rendering: four full reads of every recording, 21 s on a 3-minute
 * song for a 4-beat passage. With a memo each file is read once; a later look at the same file
 * reuses its hash only while its size and last-written time are unchanged. Keep still re-reads
 * every byte (validateCollaborationEvidence takes no memo).
 */
struct FingerprintMemo {
    struct Entry { juce::int64 size = -1; juce::int64 written = 0; std::string sha; };
    std::map<juce::String, Entry> files;
};

/** Input: the song; `memo` may be null (every byte read). Output: its fingerprint, or "" with `error`. */
std::string collaborationSourceFingerprint(const ProjectState& project, std::string& error,
                                           FingerprintMemo* memo = nullptr);
bool validateCollaborationEvidence(const ProjectState& project, const juce::var& evidence, std::string& error,
    const ProjectState* candidate = nullptr);
/** Cheap final Keep check, including after asynchronous hash verification finished. */
bool freshCollaborationObservation(const ProjectState&, const juce::var&, std::string& error);
/** True when plugin DSP/dependencies require a fresh, observation-based comparison. */
bool collaborationUsesPlugins(const ProjectState& project);
}
