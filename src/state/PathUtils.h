#pragma once
#include <juce_core/juce_core.h>
#include <state/StateModels.h>

namespace MusiqueBox {

/**
 * Validates if a path is safe and resides within the sandbox root directory.
 * Reject UNC, traversal, and symlinks.
 *
 * @param pathString The input path to validate (absolute or relative)
 * @param project The active project state
 * @param resolvedFile Out-parameter populated with the resolved canonical File if safe
 * @param allowOutsideRoot If true, permits resolving absolute paths outside sandbox containment (but still checks UNC, traversal, symlinks)
 * @return true if the path is safe, false otherwise
 */
bool isPathSafe(const std::string& pathString, const ProjectState& project, juce::File& resolvedFile, bool allowOutsideRoot = false);

/**
 * Legacy compatibility wrapper for isPathSafe.
 */
bool isPathSafe(const std::string& pathString, const ProjectState& project);

} // namespace MusiqueBox
