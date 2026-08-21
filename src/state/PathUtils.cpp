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
            rootDir = juce::File::getCurrentWorkingDirectory();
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

juce::File resolveIpcDir(const ProjectState& project) {
    if (!project.sandboxProjectRoot.empty()) {
        juce::File sandbox(project.sandboxProjectRoot);
        if (sandbox.exists()) {
            return sandbox.getChildFile("mcp_ipc");
        }
    }
    if (!project.projectFilePath.empty()) {
        return juce::File(project.projectFilePath).getParentDirectory().getChildFile("mcp_ipc");
    }
    juce::File exeDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    juce::File curr = exeDir;
    while (curr.getParentDirectory() != curr) {
        if (curr.getChildFile("mcp_ipc").isDirectory() || curr.getChildFile("CMakeLists.txt").exists()) {
            return curr.getChildFile("mcp_ipc");
        }
        curr = curr.getParentDirectory();
    }
    return exeDir.getChildFile("mcp_ipc");
}

juce::File resolveAssetPath(const std::string& relOrAbsPath, const ProjectState& project) {
    juce::File f(relOrAbsPath);
    if (f.existsAsFile()) return f;
    if (!project.sandboxProjectRoot.empty()) {
        juce::File sb = juce::File(project.sandboxProjectRoot).getChildFile(relOrAbsPath);
        if (sb.existsAsFile()) return sb;
    }
    if (!project.projectFilePath.empty()) {
        juce::File pf = juce::File(project.projectFilePath).getParentDirectory().getChildFile(relOrAbsPath);
        if (pf.existsAsFile()) return pf;
    }
    juce::File exeDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    juce::File assetF = exeDir.getChildFile(relOrAbsPath);
    if (assetF.existsAsFile()) return assetF;
    return f;
}

} // namespace MusiqueBox
