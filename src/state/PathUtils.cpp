#include "PathUtils.h"
#include <common/AppPaths.h>
#include <common/SfzDependencies.h>
#include <cstdlib>
#include <unordered_set>

namespace MusiqueBox {

juce::File projectRootDir(const ProjectState& project) {
    if (!project.projectFilePath.empty()) {
        return juce::File(project.projectFilePath).getParentDirectory();
    }
    if (!project.sandboxProjectRoot.empty()) {
        return juce::File(project.sandboxProjectRoot);
    }
    // An unsaved project has no folder of its own yet, so the working directory is
    // the only place it can honestly call "here".
    return juce::File::getCurrentWorkingDirectory();
}

double getLastRegionEnd(const ProjectState& project) {
    double endBeat = 0.0;
    for (const auto& track : project.tracks)
        for (const auto& region : track.regions)
            endBeat = std::max(endBeat, region.startBeat + region.lengthBeats);
    return endBeat;
}

juce::File getProjectJobQueueFile(const ProjectState& project) {
    if (!project.projectFilePath.empty()) {
        juce::File projFile(project.projectFilePath);
        return projFile.getParentDirectory().getChildFile(projFile.getFileNameWithoutExtension().toStdString() + ".jobs.json");
    }
    juce::File appData = toccoApplicationDataDirectory();
    return appData.getChildFile("unsaved_jobs.json");
}

juce::File getProjectUndoHistoryFile(const ProjectState& project) {
    if (!project.projectFilePath.empty()) {
        juce::File projFile(project.projectFilePath);
        return projFile.getParentDirectory().getChildFile(projFile.getFileNameWithoutExtension().toStdString() + ".undo.json");
    }
    juce::File appData = toccoApplicationDataDirectory();
    return appData.getChildFile("unsaved_undo.json");
}

std::string getProjectJobQueueFile(const std::string& projectFilePath) {
    ProjectState p;
    p.projectFilePath = projectFilePath;
    return getProjectJobQueueFile(p).getFullPathName().toStdString();
}

std::string getProjectUndoHistoryFile(const std::string& projectFilePath) {
    ProjectState p;
    p.projectFilePath = projectFilePath;
    return getProjectUndoHistoryFile(p).getFullPathName().toStdString();
}

std::vector<juce::File> permittedExportRoots(const ProjectState& project) {
    std::vector<juce::File> roots;
    roots.push_back(projectRootDir(project));
    if (!project.sandboxProjectRoot.empty()) {
        roots.push_back(juce::File(project.sandboxProjectRoot));
    }
    roots.push_back(juce::File::getSpecialLocation(juce::File::userDocumentsDirectory));
    return roots;
}

std::string permittedExportRootsDescription() {
    return "the project root, the sandbox project root, or the user's Documents folder";
}

bool isDestinationPermitted(const juce::File& dest, const ProjectState& project) {
    if (dest == juce::File()) return false;
    for (const auto& root : permittedExportRoots(project)) {
        if (root == juce::File()) continue;
        // isAChildOf walks path COMPONENTS, so "C:\Docs-evil" is not inside "C:\Docs".
        if (dest == root || dest.isAChildOf(root)) return true;
    }
    return false;
}

bool resolveExportDestination(const std::string& argName,
                              const std::string& raw,
                              const ProjectState& project,
                              juce::File& outFolder,
                              std::string& outError) {
    if (raw.empty()) {
        outError = "Refused: '" + argName + "' is empty; a destination folder is required.";
        return false;
    }
    juce::File candidate = juce::File::isAbsolutePath(juce::String(raw))
        ? juce::File(juce::String(raw))
        : projectRootDir(project).getChildFile(juce::String(raw));

    if (!isDestinationPermitted(candidate, project)) {
        outError = "Refused: '" + argName + "' = '" + raw + "' resolves to '"
                 + candidate.getFullPathName().toStdString()
                 + "', which is outside the permitted roots (" + permittedExportRootsDescription() + ").";
        return false;
    }
    outFolder = candidate;
    return true;
}

bool isSafeFileName(const std::string& name) {
    if (name.empty() || name.length() > 200) return false;
    if (name.find('/') != std::string::npos || name.find('\\') != std::string::npos) return false;
    if (name.find(':') != std::string::npos) return false;   // drive letter or NTFS stream
    if (name.find("..") != std::string::npos) return false;
    if (name == "." ) return false;
    return true;
}

std::string fileNameRefusal(const std::string& argName, const std::string& value) {
    return "Refused: '" + argName + "' = '" + value
         + "' is not a file name. It must not contain a path separator, a drive letter or '..'.";
}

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

    juce::File rootDir = projectRootDir(project);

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

bool isValidIdentifier(const std::string& id) {
    if (id.empty() || id.length() > 64) return false;
    for (char c : id) {
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-')) {
            return false;
        }
    }
    return true;
}

bool ipcDirIsProjectLocal() {
    // WHY A FLAG AND NOT A GUESS (R21 s3): this used to decide by searching the
    // project's path for "test", "tmp" or "temp", so "Contest Song", "Greatest
    // Hits" and "Attempt 3" all matched, and the token that authenticates the
    // whole tool surface landed in the song's folder -- which may be inside
    // Dropbox or OneDrive. A harness that wants the IPC files beside the project
    // now has to say so.
    return std::getenv("TOCCO_IPC_IN_PROJECT") != nullptr;
}

juce::File resolveIpcDir(const ProjectState& project) {
    if (ipcDirIsProjectLocal()) {
        if (!project.sandboxProjectRoot.empty()) {
            return juce::File(project.sandboxProjectRoot).getChildFile("mcp_ipc");
        }
        if (!project.projectFilePath.empty()) {
            return juce::File(project.projectFilePath).getParentDirectory().getChildFile("mcp_ipc");
        }
    }
    return toccoApplicationDataDirectory().getChildFile("ipc");
}

juce::File resolveAssetPath(const std::string& relOrAbsPath, const ProjectState& project) {
    if (relOrAbsPath.empty()) return juce::File();
    
    juce::File resolved;
    if (juce::File::isAbsolutePath(relOrAbsPath)) {
        if (isPathSafe(relOrAbsPath, project, resolved, false)) {
            return resolved;
        }
        // Also allow assets directory inside executable folder
        juce::File execAssetsDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory().getChildFile("assets");
        juce::File f(relOrAbsPath);
        if (execAssetsDir.exists() && (f == execAssetsDir || f.isAChildOf(execAssetsDir)) && f.existsAsFile()) {
            return f;
        }
        // Refuse absolute paths outside project root / exec assets (R26-16)
        return juce::File();
    }

    // projectRootDir also defines the honest root for an unsaved project. The
    // former two-branch spelling omitted that case: ingestAsset stored a path
    // relative to the working directory, then this function could never resolve
    // the reference it had just minted.
    juce::File projectAsset = projectRootDir(project).getChildFile(relOrAbsPath);
    if (projectAsset.existsAsFile()
        && isPathSafe(projectAsset.getFullPathName().toStdString(), project, resolved, false)) {
        const auto ref = juce::String(relOrAbsPath).replaceCharacter('\\', '/');
        if (ref.startsWithIgnoreCase("assets/sounds/") && ref.endsWithIgnoreCase(".sfz")) {
            const auto installed = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
                .getParentDirectory().getChildFile(ref);
            if (installed.existsAsFile() && installed.hasIdenticalContentTo(projectAsset)) {
                std::vector<SfzSampleDependency> samples;
                std::string error;
                // An old Save As may have copied only the index to this exact
                // logical name. Do not let that incomplete alias shadow the
                // installed pack. A local pack with its own samples still wins.
                juce::File installedResolved;
                if (!collectSfzSampleDependencies(projectAsset, samples, error)
                    && isPathSafe(installed.getFullPathName().toStdString(), project,
                                  installedResolved, false))
                    return installedResolved;
            }
        }
        return resolved;
    }
    juce::File exeDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
    juce::File assetF = exeDir.getChildFile(relOrAbsPath);
    // Its three sibling branches all check isPathSafe; this one used to check
    // nothing, so "../../.." reached a file next to the executable (R21 s3).
    if (assetF.existsAsFile() && isPathSafe(assetF.getFullPathName().toStdString(), project, resolved, true)) {
        return resolved;
    }
    
    return juce::File();
}


// ============================================================================
// R22 sitting 1 -- a project owns its audio.
// ============================================================================

juce::File projectAudioDir(const ProjectState& project) {
    return projectRootDir(project).getChildFile("audio");
}

std::string relativeAssetRef(const ProjectState& project, const juce::File& file) {
    if (file == juce::File()) return "";
    juce::File root = projectRootDir(project);
    if (root == juce::File()) return "";
    // isAChildOf walks path COMPONENTS, so a sibling folder whose name merely
    // begins with the project's name is not "inside the project".
    if (!file.isAChildOf(root)) return "";

    juce::String rel = file.getRelativePathFrom(root).replaceCharacter('\\', '/');
    if (rel.isEmpty() || rel.startsWith("..") || juce::File::isAbsolutePath(rel)) return "";
    return rel.toStdString();
}

std::string ingestAsset(const ProjectState& project, const juce::File& source, std::string& outError) {
    outError.clear();
    if (source == juce::File() || !source.existsAsFile()) {
        outError = "Cannot bring '" + source.getFullPathName().toStdString()
                 + "' into the project: that file does not exist.";
        return "";
    }

    // Already inside the project folder: reference it where it lies. Copying it
    // again would leave two copies of one sound in one project, and the second
    // would drift away from the first as soon as anything edited either.
    std::string here = relativeAssetRef(project, source);
    if (!here.empty()) return here;

    juce::File dir = projectAudioDir(project);
    if (!dir.isDirectory() && !dir.createDirectory()) {
        outError = "Cannot create the project's audio folder '"
                 + dir.getFullPathName().toStdString() + "'.";
        return "";
    }

    if (source.hasFileExtension(".sfz")) {
        std::vector<SfzSampleDependency> samples;
        if (!collectSfzSampleDependencies(source, samples, outError)) return "";
        const auto packageId = juce::Uuid().toString();
        const auto stage = dir.getChildFile(".sfz-ingest-" + packageId);
        const auto target = dir.getChildFile("sfz").getChildFile(
            source.getFileNameWithoutExtension() + "_" + packageId);
        if (!stage.createDirectory()) {
            outError = "Cannot stage SFZ instrument '" + source.getFileName().toStdString() + "'.";
            return "";
        }
        auto copyIntoStage = [&](const juce::File& from, const juce::String& relative) {
            const auto staged = stage.getChildFile(relative);
            return (staged.getParentDirectory().isDirectory()
                    || staged.getParentDirectory().createDirectory())
                && from.copyFileTo(staged) && staged.hasIdenticalContentTo(from);
        };
        bool copied = copyIntoStage(source, source.getFileName());
        for (const auto& sample : samples)
            copied = copied && copyIntoStage(sample.source, juce::String(sample.relativePath));
        if (!copied || (!target.getParentDirectory().isDirectory()
                        && !target.getParentDirectory().createDirectory())
            || !stage.moveFileTo(target)) {
            stage.deleteRecursively();
            outError = "Failed to bring SFZ index and samples into the project: '"
                + source.getFileName().toStdString() + "'.";
            return "";
        }
        return relativeAssetRef(project, target.getChildFile(source.getFileName()));
    }

    juce::File dest = dir.getChildFile(source.getFileName());
    // A name already taken by a DIFFERENT file gets a suffix. Overwriting would
    // silently replace one take with another that merely shares a filename --
    // "vocal.wav" is the commonest filename a person ever produces.
    for (int suffix = 2; suffix < 1000 && dest.existsAsFile() && !dest.hasIdenticalContentTo(source); ++suffix) {
        dest = dir.getChildFile(source.getFileNameWithoutExtension()
                                + "_" + juce::String(suffix)
                                + source.getFileExtension());
    }
    if (dest.existsAsFile() && !dest.hasIdenticalContentTo(source)) {
        outError = "Cannot bring '" + source.getFileName().toStdString()
                 + "' into the project: too many different files already carry that name.";
        return "";
    }
    if (!dest.existsAsFile() && !source.copyFileTo(dest)) {
        outError = "Failed to copy '" + source.getFullPathName().toStdString()
                 + "' into '" + dir.getFullPathName().toStdString() + "'.";
        return "";
    }

    std::string ref = relativeAssetRef(project, dest);
    if (ref.empty()) {
        outError = "Copied '" + source.getFileName().toStdString()
                 + "' into the project but could not express its location relative to '"
                 + projectRootDir(project).getFullPathName().toStdString() + "'.";
        return "";
    }
    return ref;
}


// ============================================================================
// R22 sitting 2 -- a missing file is a warning, not a funeral.
// ============================================================================

bool isRefShapeUnsafe(const std::string& storedRef) {
    juce::String r(storedRef);
    return r.contains("..") || r.startsWith("\\\\") || r.startsWith("//");
}

std::string assetWarningText(const AssetWarning& w) {
    std::string where = w.trackName.empty() ? std::string("the project") : ("track '" + w.trackName + "'");
    if (!w.regionName.empty()) where += ", region '" + w.regionName + "'";
    std::string name = juce::File(juce::String(w.reference)).getFileName().toStdString();
    if (name.empty()) name = w.reference;
    // Naming the file is the point: "an asset is missing" is not something Sowily
    // can act on, and "vocal_take_3.wav" is (R22 s2 rule 2).
    return where + ": '" + name + "' " + w.reason + " (stored as '" + w.reference + "').";
}

std::string assetWarningSummary(const std::vector<AssetWarning>& warnings) {
    if (warnings.empty()) return "";
    std::string out = std::to_string(warnings.size())
                    + (warnings.size() == 1 ? " audio file could not be found. "
                                            : " audio files could not be found. ")
                    + "The rest of the song loaded. Use File > Relink Missing Audio... to point at them.";
    for (const auto& w : warnings) {
        out += "\n  " + assetWarningText(w);
    }
    return out;
}

const std::string& AssetPathMemo::fullPath(const std::string& ref) {
    auto it = mPaths.find(ref);
    if (it == mPaths.end()) {
        it = mPaths.emplace(ref, resolveAssetPath(ref, mProject).getFullPathName().toStdString()).first;
    }
    return it->second;
}


std::vector<AssetWarning> collectUnresolvedAssets(const ProjectState& project) {
    std::vector<AssetWarning> out;
    // One missing FILE is one warning, however many places point at it: an audio
    // region and the take it was minted with share a reference, and reporting the
    // same absent vocal twice makes the count Sowily reads wrong.
    // F53 s4: and each reference is looked up on disk ONCE. Only missing ones used
    // to be remembered, so a FOUND file was looked up again for every region on it:
    // 100 regions over 10 files cost ~20 ms on every agent command (this runs in
    // each command's health line). The answer depends only on the reference and the
    // project, so asking again could never change it.
    std::unordered_set<std::string> checked;
    forEachAssetRef(project, [&](const std::string& ref, const AssetRefSite& site) {
        if (ref.empty() || !checked.insert(ref).second) return;
        if (isRefShapeUnsafe(ref)) {
            out.push_back(AssetWarning{site.trackName, site.regionName, ref,
                                       "was refused: that path leaves the project folder"});
            return;
        }
        if (resolveAssetPath(ref, project) == juce::File()) {
            out.push_back(AssetWarning{site.trackName, site.regionName, ref,
                                       "is missing from the project folder"});
        }
    });
    return out;
}


bool isIngestableAssetKind(const juce::File& file) {
    const juce::String ext = file.getFileExtension().toLowerCase();
    // Exactly the formats juce::AudioFormatManager::registerBasicFormats gives
    // this program, plus the two instrument/score kinds a track can reference.
    return ext == ".wav" || ext == ".aiff" || ext == ".aif" || ext == ".flac"
        || ext == ".ogg" || ext == ".mp3"  || ext == ".wma" || ext == ".m4a"
        || ext == ".mp4" || ext == ".sfz" || ext == ".mid"  || ext == ".midi";
}


std::string projectHealthLine(const ProjectState& project) {
    std::vector<std::string> notes;

    int emptyTracks = 0;
    for (const auto& t : project.tracks) {
        // A bus carries other tracks' audio and is SUPPOSED to hold no regions;
        // calling it empty would be crying wolf on the one shape that is fine.
        if (t.type == TrackType::Bus) continue;
        if (t.regions.empty()) ++emptyTracks;
    }
    if (emptyTracks > 0) {
        notes.push_back(std::to_string(project.tracks.size()) + " tracks, "
                      + std::to_string(emptyTracks)
                      + (emptyTracks == 1 ? " with nothing on it" : " with nothing on them"));
    }

    const size_t missing = collectUnresolvedAssets(project).size();
    if (missing > 0) {
        notes.push_back(std::to_string(missing)
                      + (missing == 1 ? " audio file cannot be found" : " audio files cannot be found"));
    }

    if (notes.empty()) return "";
    std::string out = "Worth checking: " + notes[0];
    for (size_t i = 1; i < notes.size(); ++i) out += "; " + notes[i];
    return out + ".";
}

} // namespace MusiqueBox
