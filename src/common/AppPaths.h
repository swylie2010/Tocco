/**
 * AppPaths.h -- one policy for Tocco's per-user writable data.
 *
 * Production resolves to the normal operating-system application-data folder.
 * Test processes may inject TOCCO_APP_DATA_ROOT so settings, caches, logs, IPC,
 * session state, and unsaved media never touch the musician's live profile.
 */
#pragma once

#include <juce_core/juce_core.h>
#include <string>

namespace MusiqueBox {

/** Resolves the Tocco application-data root without creating it. */
juce::File toccoApplicationDataDirectory();

/** Creates and write-probes the resolved root, returning a readable refusal. */
bool ensureToccoApplicationDataDirectory(std::string& outError);

/** True when TOCCO_APP_DATA_ROOT, rather than the production profile, is active. */
bool hasToccoApplicationDataOverride();

/** Gives a test process its own root unless its harness already supplied one. */
juce::File configureIsolatedTestDataRoot(const std::string& label);

} // namespace MusiqueBox
