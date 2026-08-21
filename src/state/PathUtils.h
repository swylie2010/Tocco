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

/**
 * Resolves the mcp_ipc working directory for project IPC files.
 */
juce::File resolveIpcDir(const ProjectState& project);

/**
 * Resolves the recorded_audio directory for project audio files.
 */
inline juce::File resolveAudioDir(const ProjectState& project) {
    juce::File recordedDir;
    if (!project.projectFilePath.empty()) {
        recordedDir = juce::File(project.projectFilePath).getParentDirectory().getChildFile("recorded_audio");
    } else if (!project.sandboxProjectRoot.empty()) {
        recordedDir = juce::File(project.sandboxProjectRoot).getChildFile("recorded_audio");
    } else {
        recordedDir = juce::File::getCurrentWorkingDirectory().getChildFile("recorded_audio");
    }
    if (!recordedDir.exists()) {
        recordedDir.createDirectory();
    }
    return recordedDir;
}

/**
 * Resolves a relative or absolute asset path against project sandbox / working directory.
 */
juce::File resolveAssetPath(const std::string& relOrAbsPath, const ProjectState& project);

} // namespace MusiqueBox
