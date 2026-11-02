#pragma once
#include <common/AppPaths.h>
#include <juce_core/juce_core.h>
#include <state/StateModels.h>
#include <string>
#include <unordered_map>
#include <vector>

namespace MusiqueBox {

/**
 * The one definition of "this project's folder on disk".
 *
 * WHY: three different functions used to work this out for themselves, so a
 * project with no file path meant three different roots depending on who asked.
 * Everything that needs the project root now asks here.
 */
juce::File projectRootDir(const ProjectState& project);

/** The end beat of the last region, or zero when the project has no regions. */
double getLastRegionEnd(const ProjectState& project);

/**
 * Resolves the job queue persistence file for a project.
 * If project.projectFilePath is set, writes beside the project file (<project_dir>/<name>.jobs.json).
 * Otherwise, uses a session-scoped file in app data directory (<appdata>/Tocco/unsaved_jobs.json).
 */
juce::File getProjectJobQueueFile(const ProjectState& project);
std::string getProjectJobQueueFile(const std::string& projectFilePath);

/**
 * Resolves the undo history persistence file for a project.
 * If project.projectFilePath is set, writes beside the project file (<project_dir>/<name>.undo.json).
 * Otherwise, uses a session-scoped file in app data directory (<appdata>/Tocco/unsaved_undo.json).
 */
juce::File getProjectUndoHistoryFile(const ProjectState& project);
std::string getProjectUndoHistoryFile(const std::string& projectFilePath);

/**
 * The folders a Tocco export, archive or handoff is allowed to be written into:
 * the project's own folder, the sandbox project root, and the user's Documents.
 *
 * WHY: an agent that has been handed a tool call must not be able to choose any
 * folder on the disk. The list is short and stated, so a refusal can name it.
 */
std::vector<juce::File> permittedExportRoots(const ProjectState& project);

/** The permitted roots as one sentence, for a refusal a person or an agent reads. */
std::string permittedExportRootsDescription();

/**
 * True when dest is one of the permitted roots or lives inside one.
 * Compares path COMPONENTS (juce::File::isAChildOf), never string prefixes, so a
 * sibling folder whose name merely begins with a permitted one is rejected.
 */
bool isDestinationPermitted(const juce::File& dest, const ProjectState& project);

/**
 * Resolves a destination-folder argument to an absolute folder inside the permitted
 * roots. This is the ONLY containment check for export destinations (Rule 21): the
 * MCP argument validator and every service entry point call it.
 *
 * @param argName    Name of the argument being validated, quoted back in refusals.
 * @param raw        The requested folder, absolute or relative to the project root.
 * @param project    The active project, which supplies the permitted roots.
 * @param outFolder  Populated with the resolved folder when the call returns true.
 * @param outError   Populated with a refusal naming the argument, the value and the roots.
 * @return true when the destination is permitted; false otherwise.
 */
bool resolveExportDestination(const std::string& argName,
                              const std::string& raw,
                              const ProjectState& project,
                              juce::File& outFolder,
                              std::string& outError);

/**
 * True when name is a bare file name: not empty, no path separator, no drive
 * letter, no ".." component, and short enough to be a real file name.
 */
bool isSafeFileName(const std::string& name);

/** Refusal message for a filename argument that is not a bare file name. */
std::string fileNameRefusal(const std::string& argName, const std::string& value);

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
 * Validates if an identifier matches pattern [A-Za-z0-9_-]{1,64}.
 */
bool isValidIdentifier(const std::string& id);

/**
 * True when this run has explicitly asked for its IPC files to live beside the
 * project, via the TOCCO_IPC_IN_PROJECT environment variable. Test harnesses set
 * it; nothing else should.
 */
bool ipcDirIsProjectLocal();

/**
 * Resolves the mcp_ipc working directory for project IPC files. It is the
 * per-user application data directory unless ipcDirIsProjectLocal() says otherwise.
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
    } else if (hasToccoApplicationDataOverride()) {
        recordedDir = toccoApplicationDataDirectory().getChildFile("media").getChildFile("recorded_audio");
    } else {
        recordedDir = juce::File::getCurrentWorkingDirectory().getChildFile("recorded_audio");
    }
    if (!recordedDir.exists()) {
        recordedDir.createDirectory();
    }
    return recordedDir;
}

/**
 * <project>/audio -- the one folder a project's own audio lives in.
 *
 * WHY (R22 s1 rule 1): a project is a FOLDER. If a region points at
 * Downloads/vocal_take_3.wav then tidying Downloads costs Sowily the whole song,
 * and copying the folder to another machine costs him every sound in it.
 * Everything a project depends on lives underneath the project folder.
 *
 * This does not create the folder; ingestAsset() does, at the moment something
 * is actually being put into it.
 */
juce::File projectAudioDir(const ProjectState& project);

/**
 * The relative form of a file that already lives inside the project folder.
 * Returns "" when the file is somewhere else (or when there is no file).
 *
 * Separators are always '/', because the reference is written into a project
 * file that is meant to be copied to another machine, and juce::File::getChildFile
 * accepts '/' on every platform this ships to.
 */
std::string relativeAssetRef(const ProjectState& project, const juce::File& file);

/**
 * The ONE way an asset enters a project (R22 s1 rule 4), and the only function
 * that decides where an asset lives. Returns the reference to STORE, which is
 * always relative to the project folder.
 *
 * A file that is already inside the project folder is referenced where it lies.
 * Anything else is copied into <project>/audio/ first. A name already taken by a
 * DIFFERENT file gets a numeric suffix rather than overwriting it.
 *
 * @param outError  Populated, naming the file, when the answer is "".
 * @return The relative reference to store, or "" if the asset could not be ingested.
 */
std::string ingestAsset(const ProjectState& project, const juce::File& source, std::string& outError);

/**
 * One unresolvable asset reference, and where in the song it lives.
 *
 * WHY (R22 s2): loading a project used to abort on the first reference it could
 * not resolve, so one vocal that moved cost Sowily the arrangement, the tempo map
 * and the mixes as well. A missing file is now one of these.
 */
struct AssetWarning {
    std::string trackName;
    std::string regionName;   // empty for a track-level asset (SFZ, freeze) or the reference track
    std::string reference;    // the reference exactly as it was stored
    std::string reason;       // "missing", "unsafe", or a copy failure in words
};

/**
 * The one wording of a missing-asset warning (Rule 21). The GUI alert, the MCP
 * load result and the relink dialog all state it with this, so the three cannot
 * drift apart.
 */
std::string assetWarningText(const AssetWarning& w);

/** The same, for a whole load: a count line followed by one line per warning. */
std::string assetWarningSummary(const std::vector<AssetWarning>& warnings);

/**
 * True when a stored reference's SHAPE can never be safely resolved -- a parent
 * traversal or a UNC path. Such a reference is refused for that reference alone;
 * it never costs the project (R22 s2 rule 1).
 */
bool isRefShapeUnsafe(const std::string& storedRef);

/**
 * True when this file is one of the kinds Tocco actually plays or loads as an
 * instrument.
 *
 * WHY (R22 s2): a project file is untrusted input, and the legacy migration
 * copies files it names into the project folder -- a folder Sowily later archives
 * and shares. This is the line between "bring my vocal in" and "copy my password
 * store somewhere it will be sent to someone." It is a check on the KIND of file,
 * not on where it lives, because R18 and R22 both require audio to be brought in
 * from outside the project.
 */
bool isIngestableAssetKind(const juce::File& file);

/** Which kind of stored reference a visited site is. */
enum class AssetRefKind { Region, Take, SfzInstrument, FrozenRender, ReferenceTrack, Movie };

/** Where in the song a visited reference lives, in words a person can read. */
struct AssetRefSite {
    AssetRefKind kind{AssetRefKind::Region};
    size_t trackIndex{0};
    size_t regionIndex{0};
    size_t takeIndex{0};
    std::string trackName;
    std::string regionName;   // empty for a track-level or project-level asset
};

/**
 * Visits EVERY stored asset reference in a project, in one place.
 *
 * WHY: rule 2 of R22 s1 lists five fields, and before this milestone each of the
 * five was walked separately by whoever needed it -- the archiver walked one, the
 * loader walked three, the garbage collector walked two, and each of them missed
 * a different pair. A new reference field added to the state is now visited by
 * everything at once, or by nothing at all, which is a failure a reader can see.
 *
 * The project type is a template parameter so a const project hands the callback
 * a const std::string& and cannot be edited by accident.
 */
template <typename ProjectT, typename Fn>
void forEachAssetRef(ProjectT& project, Fn&& fn) {
    for (size_t ti = 0; ti < project.tracks.size(); ++ti) {
        auto& t = project.tracks[ti];
        fn(t.sfzPath, AssetRefSite{AssetRefKind::SfzInstrument, ti, 0, 0, t.name, std::string()});
        fn(t.frozenFileReference, AssetRefSite{AssetRefKind::FrozenRender, ti, 0, 0, t.name, std::string()});
        for (size_t ri = 0; ri < t.regions.size(); ++ri) {
            auto& r = t.regions[ri];
            if (r.type == RegionType::Audio) {
                fn(r.fileReference, AssetRefSite{AssetRefKind::Region, ti, ri, 0, t.name, r.name});
            }
            for (size_t ki = 0; ki < r.takes.size(); ++ki) {
                fn(r.takes[ki].fileReference, AssetRefSite{AssetRefKind::Take, ti, ri, ki, t.name, r.name});
            }
        }
    }
    fn(project.movie.path, AssetRefSite{AssetRefKind::Movie, 0, 0, 0, {}, {}});
    fn(project.referenceTrackPath,
       AssetRefSite{AssetRefKind::ReferenceTrack, 0, 0, 0, std::string(), std::string()});
}

/**
 * Every reference in this project that cannot be turned into a file on disk.
 * Rule 21: the load result, the relink command and the GUI list all ask this.
 */
std::vector<AssetWarning> collectUnresolvedAssets(const ProjectState& project);

/**
 * One line describing anything WRONG with the project right now, or "" when
 * there is nothing to say.
 *
 * WHY THIS EXISTS, and why it is not a sentence in a tool description
 * (STRUCTURE, NOT INSTRUCTION): an agent driving Tocco reports the commands it
 * SENT, not the state that resulted. `add_track` is trivial and always succeeds;
 * the command that FILLS the track is the one that fails. So agents build
 * "four-track songs" in which one track is an empty shell, and say nothing,
 * because nothing made them look. Sowily has watched more than one agent do it.
 *
 * A tool description asking an agent to double-check is unverifiable and gets
 * ignored under pressure. This instead puts the answer in the RESULT of every
 * command that changes the song, so a caller cannot receive "success" without
 * also receiving "2 tracks (1 empty); 1 audio file missing". It is silent when
 * the project is healthy, because a guard that talks when nothing is wrong is
 * one people learn to skip.
 */
std::string projectHealthLine(const ProjectState& project);

/**
 * Resolves a relative or absolute asset path against project sandbox / working directory.
 */
juce::File resolveAssetPath(const std::string& relOrAbsPath, const ProjectState& project);

/**
 * resolveAssetPath's full path, looked up on disk once per reference.
 *
 * WHY THIS EXISTS (F53 s4): syncEngineTracks resolved every region's file
 * again, one disk lookup per region -- 105 lookups, ~10 ms of a ~12 ms sync,
 * for a song of 100 regions over 15 files -- after EVERY edit, from the window
 * as much as from an agent. One memo lives for one sync, so the answer is the
 * one resolveAssetPath gives at that moment, never a stale one.
 */
class AssetPathMemo {
public:
    explicit AssetPathMemo(const ProjectState& project) : mProject(project) {}
    /** Same string as resolveAssetPath(ref, project).getFullPathName(). */
    const std::string& fullPath(const std::string& ref);
private:
    const ProjectState& mProject;
    std::unordered_map<std::string, std::string> mPaths;
};

/**
 * Atomically writes to a destination file path using a temporary file.
 * Returns true if successful and destination file exists.
 */
inline bool writeJobFileAtomically(const std::string& destPath, std::function<bool(const std::string& tempPath)> writeFn) {
    juce::File destFile(destPath);
    destFile.getParentDirectory().createDirectory();
    std::string tempPath = destPath + ".tmp_" + std::to_string(juce::Random::getSystemRandom().nextInt64());
    juce::File tempFile(tempPath);
    
    bool ok = writeFn(tempPath);
    if (ok && tempFile.existsAsFile()) {
        if (destFile.existsAsFile()) {
            destFile.deleteFile();
        }
        return tempFile.moveFileTo(destFile);
    } else {
        if (tempFile.existsAsFile()) {
            tempFile.deleteFile();
        }
        return false;
    }
}

} // namespace MusiqueBox
