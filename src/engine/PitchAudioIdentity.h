/** F62 accepted pitch audio admission. Called by worker-side export/freeze before
 * audio is rendered. Missing or altered derived audio is unavailable; it never
 * silently falls back to the original recording or an older cached derivative.
 */
#pragma once
#include <state/StateModels.h>
#include <state/PathUtils.h>
#include <juce_cryptography/juce_cryptography.h>
namespace MusiqueBox {
/** Inspect an accepted take's pinned result hash. Empty means no refusal. Worker I/O. */
inline std::string pitchAudioRefusal(const ProjectState& project, const Take& take) {
    const auto metadata = juce::JSON::parse(juce::String(take.pitchProfileJson));
    const auto expected = metadata.getProperty("output_sha256", "").toString();
    if (expected.isEmpty()) return {};
    try {
        const auto file = resolveAssetPath(take.fileReference, project);
        if (!file.existsAsFile()) return "Pitch audio unavailable: accepted result file is missing for take '" + take.takeId + "'.";
        if (juce::SHA256(file).toHexString() != expected)
            return "Pitch audio unavailable: accepted result changed for take '" + take.takeId + "'.";
    } catch (const std::exception& error) { return std::string("Pitch audio unavailable: ") + error.what(); }
    return {};
}
}
