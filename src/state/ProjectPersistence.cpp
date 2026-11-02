#include "ProjectPersistence.h"

#include <engine/JobQueue.h>
#include <shadow/ShadowState.h>
#include <state/PathUtils.h>
#include <state/UndoStack.h>
#include <common/SfzDependencies.h>
#include <juce_cryptography/juce_cryptography.h>
#include <algorithm>
#include <filesystem>
#include <set>

namespace MusiqueBox {
namespace {

struct StagedCopy {
    juce::File staged;
    juce::File target;
};

struct InstalledFile {
    juce::File target;
    juce::File rollbackCopy;
    bool hadOriginal{false};
};

bool writeTextFile(const juce::File& file, const std::string& text, std::string& error)
{
    if (!file.getParentDirectory().isDirectory() && !file.getParentDirectory().createDirectory()) {
        error = "Cannot create staging folder '" + file.getParentDirectory().getFullPathName().toStdString() + "'.";
        return false;
    }
    auto stream = std::unique_ptr<juce::FileOutputStream>(file.createOutputStream());
    if (!stream || !stream->openedOk() || !stream->write(text.data(), text.size())) {
        error = "Failed to write staged file '" + file.getFullPathName().toStdString() + "'.";
        return false;
    }
    stream->flush();
    // The stream buffers 16 KiB, so a small file's write "succeeds" into memory; the disk's
    // answer arrives only with the flush. Without this check a failed write was installed.
    if (stream->getStatus().failed()) {
        error = "Failed to write staged file '" + file.getFullPathName().toStdString() + "': "
            + stream->getStatus().getErrorMessage().toStdString();
        return false;
    }
    return true;
}

/** Puts `from` at `to` in one step, replacing whatever is there, so `to` is never absent
 *  (std::filesystem::rename replaces an existing file; on Windows it is MoveFileEx). */
bool replaceFileInOneStep(const juce::File& from, const juce::File& to)
{
    std::error_code ec;
    std::filesystem::rename(std::filesystem::path(from.getFullPathName().toWideCharPointer()),
                            std::filesystem::path(to.getFullPathName().toWideCharPointer()), ec);
    return !ec;
}

std::string portableRefFor(const std::string& storedRef, const juce::File& source)
{
    if (!storedRef.empty() && !juce::File::isAbsolutePath(storedRef) && !isRefShapeUnsafe(storedRef))
        return juce::String(storedRef).replaceCharacter('\\', '/').toStdString();
    return "audio/" + source.getFileName().toStdString();
}

bool isInstalledSoundPack(const std::string& storedRef, const juce::File& resolved)
{
    const juce::String ref = juce::String(storedRef).replaceCharacter('\\', '/');
    if (!ref.startsWithIgnoreCase("assets/sounds/") || !ref.endsWithIgnoreCase(".sfz"))
        return false;
    const auto executableRoot = juce::File::getSpecialLocation(juce::File::currentExecutableFile)
        .getParentDirectory();
    const auto installed = executableRoot.getChildFile(ref);
    // Unit/dev launches can resolve the checkout's `assets/sounds` before the
    // copied executable assets. It is the same shipped index in that case.
    // A song folder with its own index at this spelling must still be media.
    const auto checkout = juce::File::getCurrentWorkingDirectory().getChildFile(ref);
    return installed.existsAsFile()
        && (installed == resolved
            || (checkout == resolved && installed.hasIdenticalContentTo(resolved)));
}

juce::File uniqueCollisionTarget(const juce::File& wanted, const std::set<std::string>& reserved)
{
    for (int suffix = 2; suffix < 10000; ++suffix) {
        const auto candidate = wanted.getSiblingFile(wanted.getFileNameWithoutExtension()
            + "_" + juce::String(suffix) + wanted.getFileExtension());
        if (!candidate.exists()
            && reserved.find(candidate.getFullPathName().toStdString()) == reserved.end()) return candidate;
    }
    return {};
}

bool defaultCopy(const juce::File& source, const juce::File& destination, std::string& error)
{
    if (!source.copyFileTo(destination)) {
        error = "Failed to copy '" + source.getFullPathName().toStdString() + "'.";
        return false;
    }
    return true;
}

bool createProjectBackup(const juce::File& file)
{
    if (!file.existsAsFile()) return true;
    const auto backupDir = file.getParentDirectory().getChildFile(".backups");
    if (backupDir.isSymbolicLink() || (!backupDir.isDirectory() && !backupDir.createDirectory())) return false;
    auto backup = backupDir.getNonexistentChildFile(file.getFileNameWithoutExtension()
        + "_" + juce::Time::getCurrentTime().formatted("%Y%m%d_%H%M%S"), file.getFileExtension(), false);
    if (backup.isSymbolicLink() || !file.copyFileTo(backup)) return false;

    juce::Array<juce::File> backups;
    backupDir.findChildFiles(backups, juce::File::findFiles, false,
                             file.getFileNameWithoutExtension() + "_*" + file.getFileExtension());
    if (backups.size() > 20) {
        std::sort(backups.begin(), backups.end(), [](const juce::File& a, const juce::File& b) {
            return a.getLastModificationTime() < b.getLastModificationTime();
        });
        for (int i = 0; i < backups.size() - 20; ++i) backups.getReference(i).deleteFile();
    }
    return true;
}

bool writeEmptyUndoFile(const juce::File& file, const std::string& projectId,
                        const std::string& contentHash, std::string& error)
{
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("schema_version", 2);
    root->setProperty("max_depth", 100);
    root->setProperty("project_id", juce::String(projectId));
    root->setProperty("project_content_hash", juce::String(contentHash));
    root->setProperty("undo_history", juce::Array<juce::var>{});
    root->setProperty("redo_history", juce::Array<juce::var>{});
    return writeTextFile(file, juce::JSON::toString(juce::var(root.get())).toStdString(), error);
}

bool installOne(const StagedCopy& copy, const juce::File& rollbackRoot,
                std::vector<InstalledFile>& installed, std::string& error)
{
    if (!copy.target.getParentDirectory().isDirectory() && !copy.target.getParentDirectory().createDirectory()) {
        error = "Cannot create destination folder '" + copy.target.getParentDirectory().getFullPathName().toStdString() + "'.";
        return false;
    }
    InstalledFile record;
    record.target = copy.target;
    record.hadOriginal = copy.target.existsAsFile();
    if (record.hadOriginal) {
        // A COPY, not a move: the existing file stays at its path until the new one replaces
        // it in one step. Moving it aside first left the song briefly absent on every save.
        record.rollbackCopy = rollbackRoot.getNonexistentChildFile("original", ".bak", false);
        record.rollbackCopy.getParentDirectory().createDirectory();
        if (!copy.target.copyFileTo(record.rollbackCopy) || !record.rollbackCopy.hasIdenticalContentTo(copy.target)) {
            error = "Cannot preserve existing destination file '" + copy.target.getFullPathName().toStdString() + "'.";
            return false;
        }
    }
    bool moved = replaceFileInOneStep(copy.staged, copy.target);
    if (!moved && !record.hadOriginal) {
        // Nothing to replace, so a copy (for example across drives) cannot cost an original.
        moved = copy.staged.copyFileTo(copy.target);
        if (moved) copy.staged.deleteFile();
    }
    if (!moved) {
        // The original was never moved, so there is nothing to put back.
        error = "Failed to install staged file '" + copy.target.getFullPathName().toStdString() + "'.";
        return false;
    }
    installed.push_back(std::move(record));
    return true;
}

/**
 * F72: the extra sentence for a path past Windows' old 260-character limit. Tocco declares itself
 * long-path aware, but Windows honours that only when long paths are turned on for the computer;
 * where they are off, this says why the folder could not be made and what to do. "" otherwise.
 */
std::string longPathHint(const juce::File& file)
{
    if (file.getFullPathName().length() < 260) return {};
    return " The path is " + std::to_string(file.getFullPathName().length())
        + " characters long; Windows allows that only when 'long paths' are turned on for this computer."
          " Choose a shorter folder, or ask whoever looks after this computer to turn long paths on.";
}

/** F72 stage 1: who is told each named step of a save. Empty in the shipped app. */
SaveStepObserver& saveStepObserver()
{
    static SaveStepObserver observer = nullptr;
    return observer;
}

void reachedSaveStep(const char* step)
{
    if (auto observer = saveStepObserver()) observer(step);
}

/** The crash-test name of an install, by its position: media first, then the four fixed files. */
const char* installStepName(size_t index, size_t mediaCount)
{
    static const char* fixed[] = {"jobs", "undo", "marker", "project"};
    return index < mediaCount ? "media" : fixed[std::min<size_t>(index - mediaCount, 3)];
}

/**
 * Puts every installed file back as it was. False when an original could not be put back:
 * its only copy is then in the staging folder, which the caller must keep. (A new file that
 * cannot be removed is left behind untidily; that loses nothing.)
 */
bool rollbackInstalled(std::vector<InstalledFile>& installed)
{
    bool originalsRestored = true;
    for (auto it = installed.rbegin(); it != installed.rend(); ++it) {
        if (it->hadOriginal) {
            if (!replaceFileInOneStep(it->rollbackCopy, it->target)) originalsRestored = false;
        } else if (it->target.existsAsFile()) {
            it->target.deleteFile();
        }
    }
    return originalsRestored;
}

} // namespace

void setSaveStepObserverForTests(SaveStepObserver observer)
{
    saveStepObserver() = observer;
}

std::string projectContentHash(const ProjectState& project)
{
    const auto json = serializeProject(project, 0.0, false);
    return juce::SHA256(json.data(), json.size()).toHexString().toStdString();
}

bool validateProjectCommit(const juce::File& projectFile,
                           const std::string& expectedProjectId,
                           const std::string& expectedContentHash,
                           std::string& error)
{
    const auto marker = projectFile.getSiblingFile(projectFile.getFileName() + ".commit.json");
    if (!marker.existsAsFile()) {
        error.clear();
        return true;
    }
    constexpr juce::int64 kMaxCommitBytes = 1024ll * 1024ll;
    if (marker.getSize() > kMaxCommitBytes) {
        error = "Project save marker exceeds the 1 MiB safety limit";
        return false;
    }
    const auto parsed = juce::JSON::parse(marker.loadFileAsString());
    const auto* object = parsed.getDynamicObject();
    if (!object || static_cast<int>(object->getProperty("schema_version")) != 1) {
        error = "Project save marker is malformed";
        return false;
    }
    const auto storedId = object->getProperty("project_id").toString().toStdString();
    const auto storedHash = object->getProperty("project_content_hash").toString().toStdString();
    if (storedId != expectedProjectId || storedHash != expectedContentHash) {
        error = "Incomplete project save detected: the transaction marker belongs to a different song or revision";
        return false;
    }
    error.clear();
    return true;
}

SaveProjectResult saveProjectTransaction(const ProjectState& sourceProject,
                                         const juce::File& destination,
                                         const UndoStack* undoStack,
                                         const JobQueue* jobQueue,
                                         const SaveProjectOptions* options)
{
    SaveProjectResult result;
    result.savedProject = sourceProject;
    if (destination == juce::File() || destination.getFileName().isEmpty()) {
        result.error = "A project destination is required.";
        return result;
    }
    if (destination.isSymbolicLink() || destination.getParentDirectory().isSymbolicLink()) {
        result.error = "Security Violation: project destination is a symbolic link.";
        return result;
    }
    const auto destinationRoot = destination.getParentDirectory();
    if (!destinationRoot.isDirectory() && !destinationRoot.createDirectory()) {
        result.error = "Cannot create project folder '" + destinationRoot.getFullPathName().toStdString() + "'."
            + longPathHint(destination);
        return result;
    }

    const auto stagingRoot = destinationRoot.getChildFile("." + destination.getFileName()
        + ".save-" + juce::Uuid().toString());
    if (!stagingRoot.createDirectory()) {
        result.error = "Cannot create transaction staging folder '" + stagingRoot.getFullPathName().toStdString() + "'.";
        return result;
    }

    auto fail = [&](const std::string& message) {
        result.error = message;
        stagingRoot.deleteRecursively();
        return result;
    };

    ProjectState stagedProject = sourceProject;
    stagedProject.projectFilePath = destination.getFullPathName().toStdString();
    if (stagedProject.projectId.empty()) stagedProject.projectId = juce::Uuid().toString().toStdString();

    std::vector<StagedCopy> mediaCopies;
    std::map<std::string, std::string> referenceRewrites;
    std::set<std::string> scheduledTargets;
    const auto copyFn = options && options->copyFile ? options->copyFile : defaultCopy;

    auto scheduleAsset = [&](const std::string& oldRef, const juce::File& source,
                             std::string& newRef, std::string& error) -> bool {
        if (const auto known = referenceRewrites.find(oldRef); known != referenceRewrites.end()) {
            newRef = known->second;
            return true;
        }
        std::string wantedRef = portableRefFor(oldRef, source);
        juce::File target = destinationRoot.getChildFile(wantedRef);
        if (target == source || (target.existsAsFile() && target.hasIdenticalContentTo(source))) {
            newRef = wantedRef;
            referenceRewrites[oldRef] = newRef;
            return true;
        }
        if (target.exists() || scheduledTargets.find(target.getFullPathName().toStdString()) != scheduledTargets.end()) {
            target = uniqueCollisionTarget(target, scheduledTargets);
            if (target == juce::File()) {
                error = "Could not allocate a unique destination name for '" + source.getFileName().toStdString() + "'.";
                return false;
            }
            wantedRef = target.getRelativePathFrom(destinationRoot).replaceCharacter('\\', '/').toStdString();
        }
        scheduledTargets.insert(target.getFullPathName().toStdString());
        const auto stagedMedia = stagingRoot.getChildFile("media").getChildFile(wantedRef);
        if (!stagedMedia.getParentDirectory().isDirectory() && !stagedMedia.getParentDirectory().createDirectory()) {
            error = "Cannot stage media folder for '" + source.getFileName().toStdString() + "'.";
            return false;
        }
        if (!copyFn(source, stagedMedia, error)) {
            if (error.empty()) error = "Failed to copy '" + source.getFullPathName().toStdString() + "'.";
            return false;
        }
        if (!stagedMedia.existsAsFile() || !stagedMedia.hasIdenticalContentTo(source)) {
            error = "Copied media failed identity verification: '" + source.getFullPathName().toStdString() + "'.";
            return false;
        }
        mediaCopies.push_back({stagedMedia, target});
        newRef = wantedRef;
        referenceRewrites[oldRef] = newRef;
        result.carriedRefs.push_back(newRef);
        return true;
    };

    std::map<std::string, std::string> sfzRewrites;
    auto scheduleSfz = [&](const std::string& oldRef, const juce::File& source,
                           std::string& newRef, std::string& error) -> bool {
        if (const auto known = sfzRewrites.find(oldRef); known != sfzRewrites.end()) {
            newRef = known->second;
            return true;
        }
        std::vector<SfzSampleDependency> samples;
        if (!collectSfzSampleDependencies(source, samples, error)) return false;
        const auto here = relativeAssetRef(stagedProject, source);
        if (projectRootDir(sourceProject) == destinationRoot && !here.empty()) {
            newRef = here;
            sfzRewrites[oldRef] = newRef;
            return true;
        }
        const auto packageRoot = "audio/sfz/" + source.getFileNameWithoutExtension().toStdString()
            + "_" + juce::Uuid().toString().toStdString() + "/";
        const auto wantedIndex = packageRoot + source.getFileName().toStdString();
        if (!scheduleAsset(wantedIndex, source, newRef, error) || newRef != wantedIndex) {
            if (error.empty()) error = "Could not reserve the SFZ instrument package without a name collision.";
            return false;
        }
        for (const auto& sample : samples) {
            const auto wantedSample = packageRoot + sample.relativePath;
            std::string carried;
            if (!scheduleAsset(wantedSample, sample.source, carried, error) || carried != wantedSample) {
                if (error.empty()) error = "Could not carry SFZ sample '" + sample.relativePath + "'.";
                return false;
            }
        }
        sfzRewrites[oldRef] = newRef;
        referenceRewrites[oldRef] = newRef;
        return true;
    };

    std::string assetError;
    bool assetsOk = true;
    forEachAssetRef(stagedProject, [&](std::string& ref, const AssetRefSite& site) {
        if (!assetsOk || ref.empty()) return;
        const auto source = resolveAssetPath(ref, sourceProject);
        if (source == juce::File()) {
            // A project with offline media must still be saveable: refusing the
            // save would also discard its MIDI, edits and the reference needed
            // for a later relink. Preserve the unresolved spelling verbatim;
            // LoadProjectCommand will name it as offline on reopen.
            return;
        }
        if (site.kind == AssetRefKind::SfzInstrument && isInstalledSoundPack(ref, source)) {
            // The index names samples beside it in the installed pack. Copying
            // just the index into a song steals resolution from the real pack
            // and leaves every sample behind. Keep the installed logical name.
            return;
        }
        std::string newRef;
        assetsOk = site.kind == AssetRefKind::SfzInstrument
            ? scheduleSfz(ref, source, newRef, assetError)
            : scheduleAsset(ref, source, newRef, assetError);
        if (assetsOk) ref = newRef;
    });
    if (!assetsOk) return fail(assetError);

    if (undoStack) {
        std::vector<std::pair<std::string, std::string>> historyAssets;
        undoStack->collectReferencedAssets(historyAssets, sourceProject);
        for (const auto& [ref, path] : historyAssets) {
            std::string rewritten;
            const auto source = juce::File(path);
            if (source.hasFileExtension(".sfz") && isInstalledSoundPack(ref, source)) continue;
            const bool copied = source.hasFileExtension(".sfz")
                ? scheduleSfz(ref, source, rewritten, assetError)
                : scheduleAsset(ref, source, rewritten, assetError);
            if (!copied) return fail(assetError);
        }
    }
    if (jobQueue) {
        for (const auto& job : jobQueue->listJobs()) {
            if (job.resultRef.empty()) continue;
            const auto source = resolveAssetPath(job.resultRef, sourceProject);
            if (source == juce::File()) continue; // result ids and JSON are not media paths
            std::string rewritten;
            const bool copied = source.hasFileExtension(".sfz")
                ? scheduleSfz(job.resultRef, source, rewritten, assetError)
                : scheduleAsset(job.resultRef, source, rewritten, assetError);
            if (!copied) return fail(assetError);
        }
    }

    const std::string projectJson = serializeProject(stagedProject, 0.0, false);
    result.projectId = stagedProject.projectId;
    result.contentHash = juce::SHA256(projectJson.data(), projectJson.size()).toHexString().toStdString();
    const auto stagedProjectFile = stagingRoot.getChildFile("project.new");
    if (!writeTextFile(stagedProjectFile, projectJson, assetError)) return fail(assetError);

    const auto stagedJobs = stagingRoot.getChildFile("jobs.new");
    const auto* jobsToSave = jobQueue ? jobQueue : &JobQueue::getSharedJobQueue();
    if (!jobsToSave->saveToFile(stagedJobs.getFullPathName().toStdString(),
                                result.projectId, result.contentHash, &referenceRewrites)) {
        return fail("Failed to stage project job history.");
    }
    result.jobHistorySaved = true;

    const auto stagedUndo = stagingRoot.getChildFile("undo.new");
    const bool undoSaved = undoStack
        ? undoStack->saveToFile(stagedUndo.getFullPathName().toStdString(), stagedProject,
                                result.projectId, result.contentHash, &referenceRewrites)
        : writeEmptyUndoFile(stagedUndo, result.projectId, result.contentHash, assetError);
    if (!undoSaved) {
        return fail("Failed to stage project undo history.");
    }
    result.undoHistorySaved = true;

    juce::DynamicObject::Ptr commit = new juce::DynamicObject();
    commit->setProperty("schema_version", 1);
    commit->setProperty("project_id", juce::String(result.projectId));
    commit->setProperty("project_content_hash", juce::String(result.contentHash));
    commit->setProperty("project_file", destination.getFileName());
    commit->setProperty("jobs_file", juce::File(getProjectJobQueueFile(destination.getFullPathName().toStdString())).getFileName());
    commit->setProperty("undo_file", juce::File(getProjectUndoHistoryFile(destination.getFullPathName().toStdString())).getFileName());
    const auto stagedCommit = stagingRoot.getChildFile("commit.new");
    if (!writeTextFile(stagedCommit, juce::JSON::toString(juce::var(commit.get())).toStdString(), assetError))
        return fail(assetError);

    if (destination.existsAsFile()) {
        if (!createProjectBackup(destination)) return fail("Failed to create a safety backup of the existing project '"
            + destination.getFullPathName().toStdString() + "'.");
    }

    std::vector<StagedCopy> installs = mediaCopies;
    installs.push_back({stagedJobs, juce::File(getProjectJobQueueFile(destination.getFullPathName().toStdString()))});
    installs.push_back({stagedUndo, juce::File(getProjectUndoHistoryFile(destination.getFullPathName().toStdString()))});
    installs.push_back({stagedCommit, destination.getSiblingFile(destination.getFileName() + ".commit.json")});
    installs.push_back({stagedProjectFile, destination}); // main project commits last

    std::vector<InstalledFile> installed;
    const auto rollbackRoot = stagingRoot.getChildFile("rollback");
    reachedSaveStep("staged");
    for (size_t i = 0; i < installs.size(); ++i) {
        if (!installOne(installs[i], rollbackRoot, installed, assetError)) {
            if (rollbackInstalled(installed)) return fail(assetError);
            // Not fail(): it deletes the staging folder, which now holds the only copies.
            result.error = assetError + " Some files could not be put back as they were before this save;"
                " their previous versions are kept in '" + rollbackRoot.getFullPathName().toStdString() + "'.";
            return result;
        }
        // Only the LAST media file names the "media" step, so the cut lands after all of them.
        if (i + 1 >= mediaCopies.size())
            reachedSaveStep(installStepName(i, mediaCopies.size()));
    }

    stagingRoot.deleteRecursively();
    result.savedProject = std::move(stagedProject);
    result.success = true;
    result.error.clear();
    return result;
}

std::string unfinishedSaveSentence(const juce::File& projectFile)
{
    juce::Array<juce::File> leftovers;
    projectFile.getParentDirectory().findChildFiles(leftovers, juce::File::findDirectories,
                                                    false, "." + projectFile.getFileName() + ".save-*");
    if (leftovers.isEmpty()) return {};
    std::sort(leftovers.begin(), leftovers.end(), [](const juce::File& a, const juce::File& b) {
        return a.getCreationTime() > b.getCreationTime();
    });
    const auto& newest = leftovers.getReference(0);
    // The song file is installed last; once it has left the staging folder, that save finished.
    if (!newest.getChildFile("project.new").existsAsFile())
        return "A save of this song finished but was cut off while tidying up; nothing was lost. Its leftover working folder is '"
            + newest.getFullPathName().toStdString() + "'.";
    return "A save of this song was cut off part-way (started " + newest.getCreationTime().toString(true, true).toStdString()
        + ") and was not used: the song opened as it was last completely saved. What that save had written is kept in '"
        + newest.getFullPathName().toStdString() + "'"
        + (leftovers.size() > 1 ? " (" + std::to_string(leftovers.size()) + " such folders in all)." : ".");
}

std::string saveHistoryOnQuit(const ProjectState& song, const UndoStack& history, const JobQueue& jobs)
{
    if (!song.projectFilePath.empty()) {
        // The last save already wrote these, bound to the file; edits since were not saved, so
        // their history must not replace the history that matches the file.
        return "Quit: kept the Undo and job history saved with " + song.projectFilePath;
    }
    const bool jobsOk = jobs.saveToFile(getProjectJobQueueFile(song).getFullPathName().toStdString());
    const bool undoOk = history.saveToFile(getProjectUndoHistoryFile(song).getFullPathName().toStdString(), song);
    return std::string("Quit: unsaved song's history written to app data")
        + (jobsOk && undoOk ? "" : " (one file could not be written)");
}

} // namespace MusiqueBox
