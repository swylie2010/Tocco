/** F61: prepare a reversed source window before any timing or pitch transform.
 * Worker/offline only: allocates a derivative, never changes the recording.
 * Sample zero is the selected window's last sample, independently per channel.
 */
#pragma once
#include <juce_audio_basics/juce_audio_basics.h>
#include <algorithm>
#include <memory>

namespace MusiqueBox {
/** Invalid windows fail atomically; callers retain their original source. */
inline std::shared_ptr<juce::AudioBuffer<float>> reversedSourceWindow(
    const juce::AudioBuffer<float>& source, int start, int frames) {
    if (start < 0 || frames <= 0 || start > source.getNumSamples()
        || frames > source.getNumSamples() - start || source.getNumChannels() <= 0) return {};
    auto result = std::make_shared<juce::AudioBuffer<float>>(source.getNumChannels(), frames);
    for (int c = 0; c < source.getNumChannels(); ++c)
        std::reverse_copy(source.getReadPointer(c, start), source.getReadPointer(c, start) + frames,
                          result->getWritePointer(c));
    return result;
}
} // namespace MusiqueBox
