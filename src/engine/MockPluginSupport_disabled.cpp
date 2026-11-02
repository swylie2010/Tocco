/**
 * The production implementation of the mock-plugin seam: every entry point does
 * nothing. This file is linked into the shipped Tocco application INSTEAD of
 * MockPluginSupport_testing.cpp, which is why a released build contains no fake
 * plugins and no code capable of creating one.
 *
 * See MockPluginSupport.h for why the choice is made at link time.
 */
#include <engine/MockPluginSupport.h>

namespace MusiqueBox::MockPlugins {

bool enabled() { return false; }

void registerAll(juce::KnownPluginList& list) {
    juce::ignoreUnused(list);
}

std::unique_ptr<juce::AudioPluginInstance> create(const juce::PluginDescription& desc) {
    // Returning nullptr makes the engine fall through to real VST3 hosting, which
    // is the only correct behaviour when no fakes exist.
    juce::ignoreUnused(desc);
    return nullptr;
}

int lastProcessChannels(std::string_view name) {
    juce::ignoreUnused(name);
    return 0;
}

void setLastProcessChannels(std::string_view name, int channels) {
    juce::ignoreUnused(name, channels);
}

int lastProcessSamples(std::string_view name) {
    juce::ignoreUnused(name);
    return 0;
}

void setLastProcessSamples(std::string_view name, int samples) {
    juce::ignoreUnused(name, samples);
}

int getMockPluginLatency(std::string_view name) {
    juce::ignoreUnused(name);
    return 0;
}

void setMockPluginLatency(std::string_view name, int latencySamples) {
    juce::ignoreUnused(name, latencySamples);
}

int lastDestroyedOnMessageThread() { return -1; }
void resetLastDestroyed() {}

} // namespace MusiqueBox::MockPlugins
