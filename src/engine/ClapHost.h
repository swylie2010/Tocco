/** F71: real CLAP discovery and JUCE adapter. Calls are main/scan-thread only;
 * returned instances provide allocation-free, bounded audio processing. */
#pragma once
#include <juce_audio_processors/juce_audio_processors.h>
namespace MusiqueBox {
/** Inspect actual factory descriptors; invalid binaries throw a useful error. */
void discoverClap(const juce::String&, juce::OwnedArray<juce::PluginDescription>&);
/** Construct the exact discovered plugin. Never substitutes another descriptor. */
std::unique_ptr<juce::AudioPluginInstance> loadClap(const juce::PluginDescription&);
/** Atomic latch; safe on audio. False for non-CLAP instances. */
bool clapProcessingFailed(const juce::AudioPluginInstance*) noexcept;
}
