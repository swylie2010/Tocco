/**
 * MockPluginSupport declares the seam between the audio engine and the fake
 * plugins ("Mock EQ", "Mock Synth", "Mock Bomb", "Mock Crash" ...) that the unit
 * and E2E suites drive in place of real VST3s.
 *
 * HOW THE PIECES FIT TOGETHER
 * Two implementations of this header exist, and an executable links exactly one:
 *   - MockPluginSupport_disabled.cpp -- every call is a no-op. Linked into the
 *     shipped Tocco application, so no mock code reaches a user.
 *   - MockPluginSupport_testing.cpp  -- the real fakes. Linked into unit_tests
 *     and Tocco_testing.
 *
 * WHY IT IS A LINK-TIME SEAM RATHER THAN #ifdef
 * The mock code used to sit inside AudioEngine.cpp behind TOCCO_TESTING. That
 * forced the whole core library to be compiled twice, once per variant, which
 * tripled CI time (38 -> 111 minutes). With the choice moved to link time the
 * core library is built ONCE and the two executables differ by one small object
 * file. The shipped binary is just as free of mock code as before -- verify with
 * `grep -a -c "Mock Bomb" Tocco.exe`, which must report zero.
 */
#pragma once

#include <juce_audio_processors/juce_audio_processors.h>
#include <memory>
#include <string_view>

namespace MusiqueBox::MockPlugins {

/** True only in builds that linked the testing implementation.
    Used by the engine to decide whether to scrub stale mock entries out of a
    user's saved plugin list -- a production build must remove any that a
    previous testing build left behind in scanned_plugins.xml. */
bool enabled();

/** Adds the fake plugin descriptions to a scanned-plugin list.
    Side effects: mutates the list. Does nothing in the shipped build. */
void registerAll(juce::KnownPluginList& list);

/** Creates a fake plugin instance for a mock description.
    Returns nullptr for any real plugin, and always in the shipped build, so the
    caller falls through to the normal VST3 hosting path. */
std::unique_ptr<juce::AudioPluginInstance> create(const juce::PluginDescription& desc);

/** Channel counts observed by the multi-bus fakes, so tests can assert on what
    the host actually handed the plugin. Returns 0 in the shipped build. */
int lastProcessChannels(std::string_view name);
void setLastProcessChannels(std::string_view name, int channels);

int lastProcessSamples(std::string_view name);
void setLastProcessSamples(std::string_view name, int samples);

int getMockPluginLatency(std::string_view name);
void setMockPluginLatency(std::string_view name, int latencySamples);

/** F73: where the most recently destroyed fake plugin was destroyed -- 1 on the message
    thread, 0 on another thread, -1 none since the last reset (and always in the shipped
    build). A real VST3 must be destroyed on the message thread; see AudioEngine.cpp
    deleteHostedPluginOnMessageThread. */
int lastDestroyedOnMessageThread();
void resetLastDestroyed();

} // namespace MusiqueBox::MockPlugins
