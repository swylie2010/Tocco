#include "PathUtils.h"

namespace MusiqueBox {

bool isPathSafe(const std::string& pathString, const ProjectState& project, juce::File& resolvedFile, bool allowOutsideRoot) {
    juce::String path(pathString);
    if (path.isEmpty()) return false;

    // 1. Reject UNC paths (starting with \\ or //)
    if (path.startsWith("\\\\") || path.startsWith("//")) {
        return false;
    }

    // 2. Reject explicit parent-directory token
    if (path.contains("..")) {
        return false;
    }

    juce::File rootDir;
    if (!project.projectFilePath.empty()) {
        rootDir = juce::File(project.projectFilePath).getParentDirectory();
    } else {
        if (!project.sandboxProjectRoot.empty()) {
            rootDir = juce::File(project.sandboxProjectRoot);
        } else {
            rootDir = juce::File::getSpecialLocation(juce::File::userDocumentsDirectory).getChildFile("Tocco");
        }
    }

    // Ensure root directory exists
    if (!rootDir.exists()) {
        rootDir.createDirectory();
    }

    juce::File targetFile;
    if (juce::File::isAbsolutePath(pathString)) {
        targetFile = juce::File(pathString);
        if (!allowOutsideRoot) {
            juce::File execAssetsDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory().getChildFile("assets");
            bool isExecAsset = execAssetsDir.exists() && (targetFile == execAssetsDir || targetFile.isAChildOf(execAssetsDir));
            if (targetFile != rootDir && !targetFile.isAChildOf(rootDir) && !isExecAsset) {
                return false;
            }
        }
    } else {
        targetFile = rootDir.getChildFile(pathString);
        // Relative paths must reside within the rootDir
        if (targetFile != rootDir && !targetFile.isAChildOf(rootDir)) {
            return false;
        }
    }

    // Symlink guard: walk from targetFile up to rootDir (or filesystem root if allowed outside)
    juce::File walk = targetFile;
    while (walk != juce::File() && walk.getFullPathName().isNotEmpty()) {
        if (!allowOutsideRoot && walk == rootDir) {
            break;
        }
        if (walk.isSymbolicLink()) {
            return false;
        }
        juce::File parent = walk.getParentDirectory();
        if (parent == walk) {
            break;
        }
        walk = parent;
    }

    resolvedFile = targetFile;
    return true;
}

bool isPathSafe(const std::string& pathString, const ProjectState& project) {
    juce::File resolved;
    return isPathSafe(pathString, project, resolved, false);
}

} // namespace MusiqueBox
