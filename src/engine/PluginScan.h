/** F71 scanner jobs own only value inputs. All plugin code runs in deadline-bound
 * helper processes; only the engine's main thread publishes discovered records. */
#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
#include <functional>
namespace MusiqueBox {
/** Return XML plus named failures. Cancellation never publishes a partial scan. */
bool scanPluginCandidates(const juce::StringArray& roots, bool folders,
    const juce::StringArray& excluded, const juce::File& executable,
    std::function<bool()> cancelled, std::string& error, std::string& result);
}
