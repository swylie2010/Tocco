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
#include <algorithm>
#include <optional>
#include <set>

namespace MusiqueBox {

namespace {

/** Which conversation proposals were accepted or undone: the small map an Undo side keeps
    instead of the whole conversation history (which the current song owns). */
juce::var collaborationStatuses(const ProjectState& project) {
    juce::var statuses(new juce::DynamicObject());
    const auto rows = collaborationHistory(project).getProperty("candidates", {});
    for (const auto& row : *rows.getArray()) {
        const auto status = row.getProperty("status", "").toString();
        if (status == "accepted" || status == "undone")
            statuses.getDynamicObject()->setProperty(row.getProperty("id", "").toString(), status);
    }
    return statuses;
}

/** F73: one side of an Undo entry -- a COPY of the song, not its JSON.
 *
 *  WHY. Until F73 every edit serialised the whole song to JSON before and after it
 *  (serialise, parse, print again: ~257 ms each for a 255-track, 1,000-region song,
 *  measured by test_f73_edit_cost.cpp), so a mute took half a second. Copying the
 *  same song takes about a third of a millisecond. JSON is now made only where it is
 *  needed: saving the history, and the locked-track check.
 *  The copy also restores EXACTLY; the JSON round trip "upgraded" older-shaped regions. */
struct MusicalState {
    std::shared_ptr<const ProjectState> song;  // conversation history cleared
    juce::var statuses;
    size_t bytes{0};                           // F73: approxSongBytes(*song)
};

/* F73: about how much memory one copy of a song holds -- what an Undo side costs.
   WHY. A side is a whole copy of the song (F73's Undo by copy), and the history keeps
   two per step: on the 64-track qualification song (~1,150 regions) that came to
   hundreds of MiB for 100 steps, kept even after the agent's New Project (which an
   agent can undo). The history now keeps itself under a byte budget, so it needs a size.
   HOW. The struct sizes plus what the big variable parts hold on the heap: regions,
   notes, controller events, takes and their timing, automation, plugin states and the
   long strings. Small fixed fields are inside sizeof. It errs LOW (strings of 15 bytes
   or fewer live inside their struct; some rarely-large fields are not walked), so the
   budget it guards is, if anything, a little more generous than it says. */
size_t heapBytes(const std::string& s) { return s.capacity() > 15 ? s.capacity() + 1 : 0; }

template <typename T>
size_t vectorBytes(const std::vector<T>& v) { return v.capacity() * sizeof(T); }

size_t notesBytes(const std::vector<MidiNote>& notes) {
    size_t total = vectorBytes(notes);
    for (const auto& note : notes) total += heapBytes(note.id) + heapBytes(note.lyric);
    return total;
}

size_t timingBytes(const TimingMap& map) { return vectorBytes(map.anchors); }

size_t takeBytes(const Take& take) {
    size_t total = notesBytes(take.midiNotes) + vectorBytes(take.controllerEvents)
                 + heapBytes(take.fileReference) + heapBytes(take.pitchProfileJson)
                 + timingBytes(take.timingMap) + timingBytes(take.proposedTimingMap)
                 + vectorBytes(take.timingAlternatives) + vectorBytes(take.capturedTempoMap.events);
    for (const auto& alternative : take.timingAlternatives) total += timingBytes(alternative);
    return total;
}

size_t regionBytes(const Region& region) {
    size_t total = notesBytes(region.midiNotes) + vectorBytes(region.controllerEvents)
                 + heapBytes(region.id) + heapBytes(region.name) + heapBytes(region.fileReference)
                 + heapBytes(region.lyrics) + heapBytes(region.singingRequestPayload)
                 + vectorBytes(region.takes);
    for (const auto& take : region.takes) total += takeBytes(take);
    return total;
}

size_t insertBytes(const InsertEffect& insert) {
    return heapBytes(insert.stateBase64) + heapBytes(insert.pluginPath)
         + insert.parameters.size() * 64 + vectorBytes(insert.pluginAssetPaths);
}

size_t lanesBytes(const std::vector<AutomationLane>& lanes) {
    size_t total = vectorBytes(lanes);
    for (const auto& lane : lanes) total += vectorBytes(lane.points);
    return total;
}

size_t approxSongBytes(const ProjectState& song) {
    size_t total = sizeof(ProjectState) + vectorBytes(song.tracks) + lanesBytes(song.masterAutomationLanes);
    for (const auto& insert : song.masterInserts) total += sizeof(InsertEffect) + insertBytes(insert);
    for (const auto& track : song.tracks) {
        total += vectorBytes(track.regions) + vectorBytes(track.inserts) + lanesBytes(track.automationLanes);
        for (const auto& region : track.regions) total += regionBytes(region);
        for (const auto& insert : track.inserts) total += insertBytes(insert);
    }
    return total;
}

MusicalState captureMusic(const ProjectState& project) {
    auto music = std::make_shared<ProjectState>(project);
    music->collaborationHistoryJson.clear();
    const size_t bytes = approxSongBytes(*music);
    return {std::move(music), collaborationStatuses(project), bytes};
}

/** The JSON form of one side: the song as a save writes it, with the statuses added.
    F73: the statuses go in as text before the closing brace. This used to parse the
    whole song back and print it again just to add one small property -- two more
    passes over ~2 MB for the biggest qualified song (~150 ms of ~257). */
std::string snapshotJson(const ProjectState& music, const juce::var& statuses) {
    std::string json = serializeProject(music, 0.0, false);
    // A history saved before the statuses existed has none, and keeps none.
    if (!statuses.isObject()) return json;
    const auto close = json.find_last_of('}');
    if (close == std::string::npos) return json;
    json.insert(close, ",\"_collaboration_statuses\":" + juce::JSON::toString(statuses, true).toStdString());
    return json;
}

/** The current song owns conversation history; duplicating it per edit wastes the Undo budget. */
std::string musicalSnapshot(const ProjectState& project) {
    const auto music = captureMusic(project);
    return snapshotJson(*music.song, music.statuses);
}

/** A tiny status map distinguishes Undo from eviction out of the 64-entry attribution window. */
void restoreConversationStatuses(const juce::var& statuses, const ProjectState& current, ProjectState& restored) {
    preserveCollaborationHistory(current, restored);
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
void logReleasedFiles(const Command& cmd, const ProjectState& project, const char* why);   // after SnapshotCommand

/** The audio files one song refers to, as it stores them (unresolved). */
void addSongRefs(const ProjectState& song, std::set<std::string>& refs) {
    for (const auto& track : song.tracks)
        for (const auto& region : track.regions) {
            if (region.type == RegionType::Audio) refs.insert(region.fileReference);
            for (const auto& take : region.takes) refs.insert(take.fileReference);
        }
}

} // namespace

class SnapshotCommand : public Command {
public:
    /** One side: a captured copy of the song (a live edit), or its JSON (read from a saved history). */
    struct Side {
        MusicalState music;
        std::string json;
        /** The JSON form: kept, or made from the copy (not cached -- that would double the memory). */
        std::string asJson() const { return music.song ? snapshotJson(*music.song, music.statuses) : json; }
        /** The song this side holds, parsed from the JSON when it was loaded from disk. */
        bool songInto(ProjectState& out) const {
            if (music.song) { out = *music.song; return true; }
            return deserializeProject(json, out);
        }
        juce::var statuses() const {
            return music.song ? music.statuses
                              : juce::JSON::parse(juce::String(json)).getProperty("_collaboration_statuses", {});
        }
        /** About what this side keeps in memory: its copy of the song, or its JSON. */
        size_t bytes() const { return music.song ? music.bytes : json.capacity(); }
    };

    SnapshotCommand(const std::string& name, MusicalState before, MusicalState after, bool replacesWholeSong)
        : mName(name), mBefore{std::move(before), {}}, mAfter{std::move(after), {}}, mReplacesWholeSong(replacesWholeSong) {}
    SnapshotCommand(const std::string& name, const std::string& jsonBefore, const std::string& jsonAfter)
        : mName(name), mBefore{{}, jsonBefore}, mAfter{{}, jsonAfter} {}
    bool replacesWholeSong() const override { return mReplacesWholeSong; }
    size_t approxMemoryBytes() const override { return mBefore.bytes() + mAfter.bytes(); }

    bool execute(ProjectState& project) override {
        return restoreSnapshot(mAfter, project);
    }

    bool undo(ProjectState& project) override {
        return restoreSnapshot(mBefore, project);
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
        for (const Side* side : {&mBefore, &mAfter}) {
            ProjectState state;
            if (!side->songInto(state)) continue;
            for (const auto& track : state.tracks) {
                for (const auto& region : track.regions) {
                    if (region.type == RegionType::Audio) add(region.fileReference);
                    for (const auto& take : region.takes) add(take.fileReference);
                }
            }
        }
    }

    std::string getJsonBefore() const { return mBefore.asJson(); }
    std::string getJsonAfter() const { return mAfter.asJson(); }
    const Side& before() const { return mBefore; }
    const Side& after() const { return mAfter; }

private:
    static bool restoreSnapshot(const Side& side, ProjectState& project) {
        ProjectState restored;
        if (!side.songInto(restored)) return false;
        // The load migration the JSON round trip used to apply on every Undo (F62 and F68 s2
        // tests pin it): a take-less region comes back with its payload as Take 1.
        // R33 #10: but never on a region that is take-less in the song being edited right now --
        // that region was never migrated, so giving it "Take 1" on Undo was a change nobody made
        // (Undo of add_notes on a fresh region produced a ghost take).
        std::set<std::string> stillTakeless;
        for (const auto& track : project.tracks)
            for (const auto& region : track.regions) if (region.takes.empty()) stillTakeless.insert(region.id);
        for (auto& track : restored.tracks)
            for (auto& region : track.regions)
                if (!stillTakeless.count(region.id)) materializeLegacyTake(region);
        // The open file, sandbox boundary and durable song identity belong to
        // the container being edited, not to an individual musical revision.
        // Restoring an older snapshot must not turn a saved song back into an
        // anonymous/unsaved project or make its relative media resolve elsewhere.
        restored.projectFilePath = project.projectFilePath;
        restored.sandboxProjectRoot = project.sandboxProjectRoot;
        if (!project.projectId.empty()) restored.projectId = project.projectId;
        restoreConversationStatuses(side.statuses(), project, restored);
        project = std::move(restored);
        return true;
    }

    std::string mName;
    Side mBefore;
    Side mAfter;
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
    mIsDirty = true; mMidiNotesDirty = true; markTracksChanged();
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
    // F73: an entry restores a COPY now, not a re-loaded JSON, so the candidate is put in
    // the loaded form too -- the two sides are compared as the same kind of thing.
    ProjectState loadedCandidate;
    if (!deserializeProject(musicalSnapshot(candidate), loadedCandidate)) loadedCandidate = candidate;
    const auto refusal = protectedEditRefusal(musicalSnapshot(loadedNow), musicalSnapshot(loadedCandidate),
                                              std::string(isUndo ? "Undo " : "Redo ") + entry.getName());
    if (refusal.empty()) return false;
    mLastErrorMsg = refusal;
    return true;
}

bool UndoStack::executeCommand(std::unique_ptr<Command> cmd, ProjectState& project, std::string* outCreatedId) {
    mLastResultMessage.clear();
    mLastErrorMsg.clear();  // R33 #5: a failure must carry its own reason, never the last one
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
    MusicalState before = captureMusic(project);   // F73: a copy, ~0.3 ms, not JSON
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
            mIsDirty = true; mMidiNotesDirty = true; markTracksChanged(); ++mVersion;
            mLastErrorMsg = pitchError;
            return false;
        }
        MusicalState after = captureMusic(project);
        // The locked-track check compares the songs in their saved form, so only a song
        // with a locked or frozen track pays for the JSON.
        if (guardProtected && refuseProtectedChange(snapshotJson(*before.song, before.statuses),
                                                    snapshotJson(*after.song, after.statuses),
                                                    cmdName, *exactBefore, project)) return false;
        mLastResultMessage = cmd->getResultMessage();
        if (outCreatedId) {
            *outCreatedId = cmd->getCreatedId();
        }
        if (cmd->affectsMidiNotes()) mMidiNotesDirty = true;
        if (cmd->affectsTracks()) markTracksChanged();
        if (cmd->shouldClearUndoHistory()) {
            clear(&project);
            mIsDirty = true;
            return true;
        }
        mRedoHistory.clear(); // Executing new actions invalidates redo path
        
        mIsDirty = true;
        mVersion++;
        
        auto snapCmd = std::make_unique<SnapshotCommand>(cmdName, std::move(before), std::move(after), cmd->replacesWholeSong());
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
        keepWithinMemoryBudget(project);
        mHasUnsavedChanges = true;
        return true;
    }
    mLastErrorMsg = cmd->getErrorMessage();
    return false;
}

bool UndoStack::executeDirect(std::unique_ptr<Command> cmd, ProjectState& project, std::string* outCreatedId) {
    mLastResultMessage.clear();
    mLastErrorMsg.clear();  // R33 #5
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
        if (cmd->affectsTracks()) markTracksChanged();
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
    if (cmd->affectsTracks()) markTracksChanged();
    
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
    if (cmd->affectsTracks()) markTracksChanged();
    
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

size_t UndoStack::approxHistoryBytes() const {
    size_t total = 0;
    for (const auto* history : {&mUndoHistory, &mRedoHistory})
        for (const auto& cmd : *history)
            if (cmd) total += cmd->approxMemoryBytes();
    return total;
}

/** F73: drops the OLDEST Undo steps while the whole history (Undo and Redo) is over
    mMemoryBudgetBytes. Always keeps the newest step, so the last edit can be undone
    whatever the song's size. Side effects: logs each dropped step's released files
    (R22 s3 rule 5) and one line saying how many steps the budget dropped. */
void UndoStack::keepWithinMemoryBudget(const ProjectState& project) {
    size_t total = approxHistoryBytes();
    size_t dropped = 0;
    while (total > mMemoryBudgetBytes && mUndoHistory.size() > 1) {
        const auto& oldest = mUndoHistory.front();
        if (oldest) {
            total -= std::min(total, oldest->approxMemoryBytes());
            logReleasedFiles(*oldest, project, "undo memory budget");
        }
        mUndoHistory.erase(mUndoHistory.begin());
        ++dropped;
    }
    // Said once per history: past the budget every edit drops a step, and a line per edit
    // is how the app log once reached 20 MB.
    if (dropped > 0 && !mBudgetReachedLogged) {
        mBudgetReachedLogged = true;
        writeGlobalAppLog("UNDO_BUDGET", "dropped the oldest " + std::to_string(dropped)
            + " Undo step(s): the history keeps about " + std::to_string(total / (1024 * 1024))
            + " MiB in " + std::to_string(mUndoHistory.size()) + " step(s) (budget "
            + std::to_string(mMemoryBudgetBytes / (1024 * 1024)) + " MiB); older steps go as new ones come");
    }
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
    mBudgetReachedLogged = false;
    mIsDirty = true;
    mVersion++;
    mMidiNotesDirty = true;
    markTracksChanged();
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
    auto collectSnapshot = [&](const SnapshotCommand::Side& side) {
        ProjectState snapshot;
        if (!side.songInto(snapshot)) return;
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
                collectSnapshot(snapshot->before());
                collectSnapshot(snapshot->after());
            }
        }
    };
    visit(mUndoHistory);
    visit(mRedoHistory);
}

namespace {

/** R22 s3 rule 5 (comment above the declaration), F73: only the files the CURRENT song no
    longer refers to are named -- the song still holds the rest, so dropping this entry
    releases nothing of theirs. References are compared as the song stores them first
    (cheap), and only the leftovers are resolved and logged. Until F73 every file the entry
    referred to was resolved and logged on every eviction: with 255 files and a full
    history that was ~200 ms and 255 log lines on EVERY edit (probe 5). */
void logReleasedFiles(const Command& cmd, const ProjectState& project, const char* why) {
    const auto* snap = dynamic_cast<const SnapshotCommand*>(&cmd);
    if (snap == nullptr) {   // not a song snapshot: name what it says it holds, as before
        std::vector<std::string> files;
        cmd.collectReferencedFiles(files, project);
        for (const auto& f : std::set<std::string>(files.begin(), files.end()))
            if (!f.empty()) writeGlobalAppLog("UNDO_RELEASE", std::string("released (") + why + "): " + f);
        return;
    }
    std::set<std::string> kept, dropped;
    addSongRefs(project, kept);
    for (const auto* side : {&snap->before(), &snap->after()}) {
        ProjectState s;
        if (side->songInto(s)) addSongRefs(s, dropped);
    }
    for (const auto& ref : dropped) {
        if (ref.empty() || kept.count(ref) != 0) continue;
        // R22 s1 rule 3: a reference that will not resolve is still a reference -- name it as it stands.
        const juce::File f = resolveAssetPath(ref, project);
        writeGlobalAppLog("UNDO_RELEASE", std::string("released (") + why + "): "
                          + (f == juce::File() ? ref : f.getFullPathName().toStdString()));
    }
}

/** F73: the most Undo history one save writes. A history is two whole songs per step:
    for a 255-track, 1,000-region song that is ~4 MB a step, so 100 steps were ~400 MB
    -- over a minute of the window frozen at every save, and a file the loader refuses
    (its limit is 64 MiB). The newest steps that fit are kept; for an ordinary song
    (tens of KB a step) all 100 fit, as before. 8 MiB is MY call: the biggest song
    qualified keeps its last step or two and its save stays well under a second;
    a 24 MiB first try took 5 s (test_f73_edit_cost.cpp). */
constexpr size_t kPersistedHistoryBytes = 8u * 1024u * 1024u;

/** One side as saved: this song's id, its files' new names (Save As, archive), its statuses. */
std::string savedSide(const SnapshotCommand::Side& side, const std::string& projectId,
                      const std::map<std::string, std::string>* rewrites) {
    ProjectState snapshot;
    if (!side.songInto(snapshot)) return side.json;
    snapshot.projectId = projectId;
    if (rewrites) {
        forEachAssetRef(snapshot, [&](std::string& ref, const AssetRefSite&) {
            if (const auto it = rewrites->find(ref); it != rewrites->end()) ref = it->second;
        });
    }
    return snapshotJson(snapshot, side.statuses());
}

/** One history entry as saved; `bytes` = the size of its two songs. */
juce::var savedEntry(const Command& cmd, const ProjectState& current, const std::string& projectId,
                     const std::map<std::string, std::string>* rewrites, size_t& bytes) {
    juce::DynamicObject::Ptr obj = new juce::DynamicObject();
    obj->setProperty("name", juce::String(cmd.getName()));
    std::string before, after;
    if (const auto* snap = dynamic_cast<const SnapshotCommand*>(&cmd)) {
        before = savedSide(snap->before(), projectId, rewrites);
        after = savedSide(snap->after(), projectId, rewrites);
    } else {
        before = after = musicalSnapshot(current);
    }
    bytes = before.size() + after.size();
    obj->setProperty("json_before", juce::String(before));
    obj->setProperty("json_after", juce::String(after));
    return juce::var(obj.get());
}

/** The entries nearest the present (the back of the list) first, until `budgetLeft` is
    spent; returned in their original order. `omitted` = how many older ones did not fit. */
juce::Array<juce::var> savedHistory(const std::vector<std::unique_ptr<Command>>& history, const ProjectState& current,
                                    const std::string& projectId, const std::map<std::string, std::string>* rewrites,
                                    size_t& budgetLeft, int& omitted) {
    std::vector<juce::var> newestFirst;
    omitted = 0;
    size_t lastBytes = 0; // a step costs about what the one after it did: stop BEFORE writing one that won't fit
    for (auto it = history.rbegin(); it != history.rend(); ++it) {
        if (!*it) continue;
        size_t bytes = 0;
        if (lastBytes > budgetLeft) { omitted = static_cast<int>(std::distance(it, history.rend())); break; }
        auto entry = savedEntry(**it, current, projectId, rewrites, bytes);
        if (bytes > budgetLeft) { omitted = static_cast<int>(std::distance(it, history.rend())); break; }
        budgetLeft -= bytes;
        lastBytes = bytes;
        newestFirst.push_back(std::move(entry));
    }
    juce::Array<juce::var> inOrder;
    for (auto it = newestFirst.rbegin(); it != newestFirst.rend(); ++it) inOrder.add(*it);
    return inOrder;
}

} // namespace

bool UndoStack::saveToFile(const std::string& filePath, const ProjectState& currentProject,
                           const std::string& projectId, const std::string& contentHash,
                           const std::map<std::string, std::string>* referenceRewrites) const {
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("schema_version", 2);
    root->setProperty("max_depth", static_cast<int>(mMaxDepth));
    root->setProperty("project_id", juce::String(projectId));
    root->setProperty("project_content_hash", juce::String(contentHash));

    // F73: newest first, until the budget is spent (see kPersistedHistoryBytes).
    size_t budgetLeft = kPersistedHistoryBytes;
    int omittedUndo = 0, omittedRedo = 0;
    root->setProperty("undo_history", savedHistory(mUndoHistory, currentProject, projectId, referenceRewrites, budgetLeft, omittedUndo));
    root->setProperty("redo_history", savedHistory(mRedoHistory, currentProject, projectId, referenceRewrites, budgetLeft, omittedRedo));
    if (omittedUndo + omittedRedo > 0) {
        root->setProperty("omitted_undo_entries", omittedUndo);
        root->setProperty("omitted_redo_entries", omittedRedo);
        writeGlobalAppLog("UNDO_SAVE", "kept the newest " + std::to_string(mUndoHistory.size() - static_cast<size_t>(omittedUndo))
            + " Undo steps in the saved history; " + std::to_string(omittedUndo) + " older Undo and "
            + std::to_string(omittedRedo) + " Redo steps were not saved (the song is large; budget "
            + std::to_string(kPersistedHistoryBytes / (1024 * 1024)) + " MiB).");
    }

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
    markTracksChanged();
    mHasUnsavedChanges = false;
    ++mVersion;
    (void)project;
    outError.clear();
    return true;
}

} // namespace MusiqueBox

