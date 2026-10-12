/**
 * UndoStack implementation handling bounded command tracking and
 * safe transaction state rollbacks.
 */
#include <state/UndoStack.h>
#include <shadow/ShadowState.h>
#include <state/PathUtils.h>
#include <state/EditProtection.h>
#include <state/TranspositionAdmission.h>
#include <common/AppLogger.h>
#include <juce_core/juce_core.h>
#include <optional>
#include <set>

namespace MusiqueBox {

namespace {

/** The current song owns conversation history; duplicating it per edit wastes the Undo budget. */
std::string musicalSnapshot(const ProjectState& project) {
    auto music = project;
    music.collaborationHistoryJson.clear();
    auto snapshot = juce::JSON::parse(juce::String(serializeProject(music, 0.0, false)));
    juce::var statuses(new juce::DynamicObject());
    const auto rows = collaborationHistory(project).getProperty("candidates", {});
    for (const auto& row : *rows.getArray()) {
        const auto status = row.getProperty("status", "").toString();
        if (status == "accepted" || status == "undone")
            statuses.getDynamicObject()->setProperty(row.getProperty("id", "").toString(), status);
    }
    snapshot.getDynamicObject()->setProperty("_collaboration_statuses", statuses);
    return juce::JSON::toString(snapshot, true).toStdString();
}

/** A tiny status map distinguishes Undo from eviction out of the 64-entry attribution window. */
void restoreConversation(const std::string& json, const ProjectState& current, ProjectState& restored) {
    preserveCollaborationHistory(current, restored);
    const auto statuses = juce::JSON::parse(juce::String(json)).getProperty("_collaboration_statuses", {});
    if (!statuses.isObject()) return; // Older sidecars keep their existing attribution-based migration.
    auto root = collaborationHistory(restored);
    auto* rows = root.getDynamicObject()->getProperty("candidates").getArray();
    for (auto& row : *rows) {
        const auto status = row.getProperty("status", "").toString();
        if (status != "accepted" && status != "undone") continue;
        const auto desired = statuses.getProperty(row.getProperty("id", "").toString(), "undone").toString();
        if (status == desired) continue;
        const auto generation = static_cast<juce::int64>(root.getProperty("generation", 0)) + 1;
        root.getDynamicObject()->setProperty("generation", generation);
        row.getDynamicObject()->setProperty("generation", generation);
        row.getDynamicObject()->setProperty("status", desired);
        row.getDynamicObject()->setProperty("updated_at", juce::Time::getCurrentTime().toISO8601(true));
    }
    if (!rows->isEmpty() || !current.collaborationHistoryJson.empty())
        restored.collaborationHistoryJson = juce::JSON::toString(root, true).toStdString();
}

/**
 * R22 s3 rule 5. An undo entry that is dropped -- evicted past the depth limit,
 * or cleared by a load -- may be the last thing in the program that knows a file
 * exists. Naming those files AT THE MOMENT the entry is dropped is what lets a
 * garbage collector be trusted; without it the collector is guessing, and
 * guessing wrong costs Sowily a take he could otherwise have got back.
 */
void logReleasedFiles(const Command& cmd, const ProjectState& project, const char* why) {
    std::vector<std::string> files;
    cmd.collectReferencedFiles(files, project);
    std::set<std::string> unique(files.begin(), files.end());
    for (const auto& f : unique) {
        if (f.empty()) continue;
        writeGlobalAppLog("UNDO_RELEASE", std::string("released (") + why + "): " + f);
    }
}

} // namespace

class SnapshotCommand : public Command {
public:
    SnapshotCommand(const std::string& name, const std::string& jsonBefore, const std::string& jsonAfter,
                    bool replacesWholeSong = false)
        : mName(name), mJsonBefore(jsonBefore), mJsonAfter(jsonAfter), mReplacesWholeSong(replacesWholeSong) {}
    bool replacesWholeSong() const override { return mReplacesWholeSong; }

    bool execute(ProjectState& project) override {
        return restoreSnapshot(mJsonAfter, project);
    }

    bool undo(ProjectState& project) override {
        return restoreSnapshot(mJsonBefore, project);
    }

    std::string getName() const override { return mName; }

    void collectReferencedFiles(std::vector<std::string>& outFiles, const ProjectState& project) const override {
        // R22 s1 rule 3: stored references are relative to the project folder, so
        // they have to be resolved before they can be compared with a file on
        // disk. A reference that will not resolve is still a reference, so it is
        // reported as it stands rather than dropped -- treating it as absent is
        // exactly the "delete on uncertainty" that s3 rule 5 forbids.
        auto add = [&outFiles, &project](const std::string& ref) {
            if (ref.empty()) return;
            juce::File f = resolveAssetPath(ref, project);
            outFiles.push_back(f == juce::File() ? ref : f.getFullPathName().toStdString());
        };
        ProjectState stateBefore;
        if (deserializeProject(mJsonBefore, stateBefore)) {
            for (const auto& track : stateBefore.tracks) {
                for (const auto& region : track.regions) {
                    if (region.type == RegionType::Audio) add(region.fileReference);
                    for (const auto& take : region.takes) add(take.fileReference);
                }
            }
        }
        ProjectState stateAfter;
        if (deserializeProject(mJsonAfter, stateAfter)) {
            for (const auto& track : stateAfter.tracks) {
                for (const auto& region : track.regions) {
                    if (region.type == RegionType::Audio) add(region.fileReference);
                    for (const auto& take : region.takes) add(take.fileReference);
                }
            }
        }
    }

    std::string getJsonBefore() const { return mJsonBefore; }
    std::string getJsonAfter() const { return mJsonAfter; }

private:
    static bool restoreSnapshot(const std::string& json, ProjectState& project) {
        ProjectState restored;
        if (!deserializeProject(json, restored)) return false;
        // The open file, sandbox boundary and durable song identity belong to
        // the container being edited, not to an individual musical revision.
        // Restoring an older snapshot must not turn a saved song back into an
        // anonymous/unsaved project or make its relative media resolve elsewhere.
        restored.projectFilePath = project.projectFilePath;
        restored.sandboxProjectRoot = project.sandboxProjectRoot;
        if (!project.projectId.empty()) restored.projectId = project.projectId;
        restoreConversation(json, project, restored);
        project = std::move(restored);
        return true;
    }

    std::string mName;
    std::string mJsonBefore;
    std::string mJsonAfter;
    bool mReplacesWholeSong{false}; // F59: Undo/Redo of New/Open/Restore is not a lockable edit
};

UndoStack::UndoStack(size_t maxDepth) : mMaxDepth(maxDepth) {}

/**
 * F59 s1. Called after an edit ran, with the snapshots taken around it. When the
 * edit changed a locked or frozen track, the song is put back exactly as it was
 * and the reason becomes the error. Returns true when it refused.
 * Side effects: may restore `project`; marks the song for an engine resync.
 */
bool UndoStack::refuseProtectedChange(const std::string& jsonBefore, const std::string& jsonAfter,
                                      const std::string& action, ProjectState& exactBefore, ProjectState& project) {
    const auto refusal = protectedEditRefusal(jsonBefore, jsonAfter, action);
    if (refusal.empty()) return false;
    project = std::move(exactBefore);
    // The command already ran on the live song, so whatever it told the engine
    // to rebuild must be rebuilt again from the restored song.
    mIsDirty = true; mMidiNotesDirty = true; mTracksDirty = true;
    mVersion++;
    mLastErrorMsg = refusal;
    return true;
}

/**
 * F59 s1. Undo and Redo are edits too: replay the entry on a COPY of the song
 * and refuse when that copy would change a locked or frozen track. The entry is
 * left in place, so unlocking and pressing Undo again still works.
 * Side effects: sets the last error when it refuses; never changes `project`.
 */
bool UndoStack::wouldBreakProtection(Command& entry, const ProjectState& project, bool isUndo) {
    if (entry.replacesWholeSong() || !songHasProtectedTracks(project)) return false;
    // Undo entries are snapshots, and loading a snapshot upgrades older-shaped regions
    // (a take-less region gains its "Take 1"). Compare the song in that same loaded
    // form, so an upgrade is never mistaken for an edit of a protected track.
    ProjectState loadedNow;
    if (!deserializeProject(musicalSnapshot(project), loadedNow)) loadedNow = project;
    ProjectState candidate = project;
    const bool replayed = isUndo ? entry.undo(candidate) : entry.execute(candidate);
    if (!replayed) return false; // the ordinary path reports its own failure
    const auto refusal = protectedEditRefusal(musicalSnapshot(loadedNow), musicalSnapshot(candidate),
                                              std::string(isUndo ? "Undo " : "Redo ") + entry.getName());
    if (refusal.empty()) return false;
    mLastErrorMsg = refusal;
    return true;
}

bool UndoStack::executeCommand(std::unique_ptr<Command> cmd, ProjectState& project, std::string* outCreatedId) {
    mLastResultMessage.clear();
    if (!cmd) {
        mLastErrorMsg = "Command object is null.";
        return false;
    }
    
    if (cmd->defersMutation(project)) {
        const bool queued = cmd->enqueueMutation(project, *this);
        mLastErrorMsg = cmd->getErrorMessage();
        mLastResultMessage = cmd->getResultMessage();
        if (outCreatedId) *outCreatedId = cmd->getCreatedId();
        return queued;
    }
    std::string jsonBefore = musicalSnapshot(project);
    std::string cmdName = cmd->getName();
    // F59: read protection BEFORE the edit, and keep an exact copy to put back. (Restoring
    // from the JSON snapshot is not exact: loading upgrades older-shaped regions.)
    const bool guardProtected = !cmd->replacesWholeSong() && songHasProtectedTracks(project);
    const bool guardPitchExpansion = hasInteriorPitchEvents(project.transpositionMap) || songHasCapturedClocks(project);
    std::optional<ProjectState> exactBefore;
    if (guardProtected || guardPitchExpansion) exactBefore = project;

    if (cmd->execute(project)) {
        const auto pitchError = transpositionExpansionError(project, project.transpositionMap);
        if (!pitchError.empty() && exactBefore) {
            project = std::move(*exactBefore);
            mIsDirty = true; mMidiNotesDirty = true; mTracksDirty = true; ++mVersion;
            mLastErrorMsg = pitchError;
            return false;
        }
        std::string jsonAfter = musicalSnapshot(project);
        if (guardProtected && refuseProtectedChange(jsonBefore, jsonAfter, cmdName, *exactBefore, project)) return false;
        mLastResultMessage = cmd->getResultMessage();
        if (outCreatedId) {
            *outCreatedId = cmd->getCreatedId();
        }
        if (cmd->affectsMidiNotes()) mMidiNotesDirty = true;
        if (cmd->affectsTracks()) mTracksDirty = true;
        if (cmd->shouldClearUndoHistory()) {
            clear(&project);
            mIsDirty = true;
            return true;
        }
        mRedoHistory.clear(); // Executing new actions invalidates redo path
        
        mIsDirty = true;
        mVersion++;
        
        auto snapCmd = std::make_unique<SnapshotCommand>(cmdName, jsonBefore, jsonAfter, cmd->replacesWholeSong());
        snapCmd->setVersionStamp(mVersion);
        mUndoHistory.push_back(std::move(snapCmd));

        // Enforce maximum buffer depth limit. R22 s3 rule 5: say which files the
        // dropped entry was the last holder of, before it is gone.
        if (mUndoHistory.size() > mMaxDepth) {
            if (mUndoHistory.front()) {
                logReleasedFiles(*mUndoHistory.front(), project, "undo depth limit");
            }
            mUndoHistory.erase(mUndoHistory.begin());
        }
        mHasUnsavedChanges = true;
        return true;
    }
    mLastErrorMsg = cmd->getErrorMessage();
    return false;
}

bool UndoStack::executeDirect(std::unique_ptr<Command> cmd, ProjectState& project, std::string* outCreatedId) {
    mLastResultMessage.clear();
    if (!cmd) {
        mLastErrorMsg = "Command object is null.";
        return false;
    }
    if (cmd->execute(project)) {
        mLastResultMessage = cmd->getResultMessage();
        if (outCreatedId) {
            *outCreatedId = cmd->getCreatedId();
        }
        if (cmd->affectsMidiNotes()) mMidiNotesDirty = true;
        if (cmd->affectsTracks()) mTracksDirty = true;
        mIsDirty = true;
        mVersion++;
        cmd->setVersionStamp(mVersion);
        return true;
    }
    mLastErrorMsg = cmd->getErrorMessage();
    return false;
}

bool UndoStack::undo(ProjectState& project) {
    if (!canUndo()) {
        return false;
    }
    
    if (wouldBreakProtection(*mUndoHistory.back(), project, true)) return false;
    auto cmd = std::move(mUndoHistory.back());
    mUndoHistory.pop_back();
    
    if (cmd->affectsMidiNotes()) mMidiNotesDirty = true;
    if (cmd->affectsTracks()) mTracksDirty = true;
    
    if (cmd->undo(project)) {
        mRedoHistory.push_back(std::move(cmd));
        mIsDirty = true;
        mVersion++;
        mHasUnsavedChanges = true;
        return true;
    }
    mIsDirty = true;
    mVersion++;
    return false;
}

bool UndoStack::redo(ProjectState& project) {
    if (!canRedo()) {
        return false;
    }
    
    if (wouldBreakProtection(*mRedoHistory.back(), project, false)) return false;
    auto cmd = std::move(mRedoHistory.back());
    mRedoHistory.pop_back();
    
    if (cmd->affectsMidiNotes()) mMidiNotesDirty = true;
    if (cmd->affectsTracks()) mTracksDirty = true;
    
    if (cmd->execute(project)) {
        mIsDirty = true;
        mVersion++;
        cmd->setVersionStamp(mVersion);
        mUndoHistory.push_back(std::move(cmd));
        mHasUnsavedChanges = true;
        return true;
    }
    mIsDirty = true;
    mVersion++;
    return false;
}

void UndoStack::clear(const ProjectState* project) {
    // R22 s3 rule 5: clearing the history drops every entry at once, so every
    // file those entries were holding is released at once. Say so.
    if (project != nullptr) {
        for (const auto& cmd : mUndoHistory) {
            if (cmd) logReleasedFiles(*cmd, *project, "undo history cleared");
        }
        for (const auto& cmd : mRedoHistory) {
            if (cmd) logReleasedFiles(*cmd, *project, "redo history cleared");
        }
    }
    mUndoHistory.clear();
    mRedoHistory.clear();
    mIsDirty = true;
    mVersion++;
    mMidiNotesDirty = true;
    mTracksDirty = true;
    mHasUnsavedChanges = false;
}

void UndoStack::collectReferencedFiles(std::vector<std::string>& outFiles, const ProjectState& project) const {
    for (const auto& cmd : mUndoHistory) {
        if (cmd) cmd->collectReferencedFiles(outFiles, project);
    }
    for (const auto& cmd : mRedoHistory) {
        if (cmd) cmd->collectReferencedFiles(outFiles, project);
    }
}

void UndoStack::collectReferencedAssets(std::vector<std::pair<std::string, std::string>>& outAssets,
                                        const ProjectState& project) const {
    auto collectSnapshot = [&](const std::string& json) {
        ProjectState snapshot;
        if (!deserializeProject(json, snapshot)) return;
        snapshot.projectFilePath = project.projectFilePath;
        snapshot.sandboxProjectRoot = project.sandboxProjectRoot;
        forEachAssetRef(snapshot, [&](const std::string& ref, const AssetRefSite&) {
            if (ref.empty()) return;
            const auto resolved = resolveAssetPath(ref, snapshot);
            if (resolved != juce::File()) outAssets.push_back({ref, resolved.getFullPathName().toStdString()});
        });
    };
    auto visit = [&](const auto& history) {
        for (const auto& cmd : history) {
            if (const auto* snapshot = dynamic_cast<const SnapshotCommand*>(cmd.get())) {
                collectSnapshot(snapshot->getJsonBefore());
                collectSnapshot(snapshot->getJsonAfter());
            }
        }
    };
    visit(mUndoHistory);
    visit(mRedoHistory);
}

bool UndoStack::saveToFile(const std::string& filePath, const ProjectState& currentProject,
                           const std::string& projectId, const std::string& contentHash,
                           const std::map<std::string, std::string>* referenceRewrites) const {
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("schema_version", 2);
    root->setProperty("max_depth", static_cast<int>(mMaxDepth));
    root->setProperty("project_id", juce::String(projectId));
    root->setProperty("project_content_hash", juce::String(contentHash));

    auto rewrittenSnapshot = [&](const std::string& json) {
        ProjectState snapshot;
        if (!deserializeProject(json, snapshot)) return json;
        snapshot.projectId = projectId;
        if (referenceRewrites) {
            forEachAssetRef(snapshot, [&](std::string& ref, const AssetRefSite&) {
                if (const auto it = referenceRewrites->find(ref); it != referenceRewrites->end()) ref = it->second;
            });
        }
        auto rewritten = juce::JSON::parse(juce::String(serializeProject(snapshot, 0.0, false)));
        const auto statuses = juce::JSON::parse(juce::String(json)).getProperty("_collaboration_statuses", {});
        if (statuses.isObject()) rewritten.getDynamicObject()->setProperty("_collaboration_statuses", statuses);
        return juce::JSON::toString(rewritten, true).toStdString();
    };

    juce::Array<juce::var> undoArr;
    for (const auto& cmd : mUndoHistory) {
        if (!cmd) continue;
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("name", juce::String(cmd->getName()));
        
        auto* snapCmd = dynamic_cast<const SnapshotCommand*>(cmd.get());
        if (snapCmd) {
            obj->setProperty("json_before", juce::String(rewrittenSnapshot(snapCmd->getJsonBefore())));
            obj->setProperty("json_after", juce::String(rewrittenSnapshot(snapCmd->getJsonAfter())));
        } else {
            std::string stateJson = musicalSnapshot(currentProject);
            obj->setProperty("json_before", juce::String(stateJson));
            obj->setProperty("json_after", juce::String(stateJson));
        }
        undoArr.add(juce::var(obj.get()));
    }
    root->setProperty("undo_history", undoArr);

    juce::Array<juce::var> redoArr;
    for (const auto& cmd : mRedoHistory) {
        if (!cmd) continue;
        juce::DynamicObject::Ptr obj = new juce::DynamicObject();
        obj->setProperty("name", juce::String(cmd->getName()));
        auto* snapCmd = dynamic_cast<const SnapshotCommand*>(cmd.get());
        if (snapCmd) {
            obj->setProperty("json_before", juce::String(rewrittenSnapshot(snapCmd->getJsonBefore())));
            obj->setProperty("json_after", juce::String(rewrittenSnapshot(snapCmd->getJsonAfter())));
        } else {
            std::string stateJson = musicalSnapshot(currentProject);
            obj->setProperty("json_before", juce::String(stateJson));
            obj->setProperty("json_after", juce::String(stateJson));
        }
        redoArr.add(juce::var(obj.get()));
    }
    root->setProperty("redo_history", redoArr);

    juce::String jsonStr = juce::JSON::toString(juce::var(root.get()));
    juce::File targetFile(filePath);
    targetFile.getParentDirectory().createDirectory();

    juce::TemporaryFile tempFile(targetFile);
    if (tempFile.getFile().replaceWithText(jsonStr)) {
        return tempFile.overwriteTargetFileWithTemporary();
    }
    return false;
}

bool UndoStack::loadFromFile(const std::string& filePath, ProjectState& project, std::string& outError,
                             const std::string& expectedProjectId, const std::string& expectedContentHash,
                             bool allowLegacyImport) {
    juce::File file(filePath);
    if (!file.existsAsFile()) {
        outError = "File does not exist: " + filePath;
        return false;
    }

    constexpr juce::int64 kMaxSidecarBytes = 64ll * 1024ll * 1024ll;
    if (file.getSize() > kMaxSidecarBytes) {
        outError = "Undo history exceeds the 64 MiB safety limit";
        return false;
    }
    juce::String text = file.loadFileAsString();
    auto parsed = juce::JSON::parse(text);
    if (parsed.isVoid() || !parsed.isObject()) {
        outError = "Invalid JSON format in undo stack file";
        return false;
    }

    auto* root = parsed.getDynamicObject();
    if (!root || !root->hasProperty("schema_version")) {
        outError = "cannot resume: missing schema version";
        return false;
    }

    int version = static_cast<int>(root->getProperty("schema_version"));
    if (version != 1 && version != 2) {
        outError = "cannot resume: unsupported schema version " + std::to_string(version);
        return false;
    }

    if (version == 1 && (!expectedProjectId.empty() || !expectedContentHash.empty()) && !allowLegacyImport) {
        outError = "Legacy undo history has no song identity; choose Import History or Ignore History explicitly";
        return false;
    }
    if (version == 2) {
        const auto storedId = root->getProperty("project_id").toString().toStdString();
        const auto storedHash = root->getProperty("project_content_hash").toString().toStdString();
        if (!expectedProjectId.empty() && storedId != expectedProjectId) {
            outError = "Undo history belongs to a different song";
            return false;
        }
        if (!expectedContentHash.empty() && storedHash != expectedContentHash) {
            outError = "Undo history belongs to a different saved revision";
            return false;
        }
    }

    std::vector<std::unique_ptr<Command>> loadedUndo;
    std::vector<std::unique_ptr<Command>> loadedRedo;
    auto validateArray = [&](const juce::Identifier& property,
                             std::vector<std::unique_ptr<Command>>& destination) -> bool {
        auto* arr = root->getProperty(property).getArray();
        if (!arr) {
            outError = property.toString().toStdString() + " is not an array";
            return false;
        }
        if (arr->size() > static_cast<int>(mMaxDepth)) {
            outError = property.toString().toStdString() + " exceeds the configured history depth";
            return false;
        }
        destination.reserve(static_cast<size_t>(arr->size()));
        for (int i = 0; i < arr->size(); ++i) {
            auto* obj = arr->getReference(i).getDynamicObject();
            if (!obj || !obj->hasProperty("name") || !obj->hasProperty("json_before") || !obj->hasProperty("json_after")) {
                outError = property.toString().toStdString() + " contains an invalid snapshot object";
                return false;
            }
            std::string name = obj->getProperty("name").toString().toStdString();
            std::string jsonBefore = obj->getProperty("json_before").toString().toStdString();
            std::string jsonAfter = obj->getProperty("json_after").toString().toStdString();
            ProjectState beforeState, afterState;
            std::string beforeError, afterError;
            if (name.empty() || !deserializeProject(jsonBefore, beforeState, &beforeError)
                             || !deserializeProject(jsonAfter, afterState, &afterError)) {
                outError = property.toString().toStdString() + " contains an invalid project snapshot";
                return false;
            }
            destination.push_back(std::make_unique<SnapshotCommand>(name, jsonBefore, jsonAfter));
        }
        return true;
    };

    if (!validateArray("undo_history", loadedUndo) || !validateArray("redo_history", loadedRedo)) return false;

    mUndoHistory = std::move(loadedUndo);
    mRedoHistory = std::move(loadedRedo);
    mIsDirty = true;
    mMidiNotesDirty = true;
    mTracksDirty = true;
    mHasUnsavedChanges = false;
    ++mVersion;
    (void)project;
    outError.clear();
    return true;
}

} // namespace MusiqueBox

