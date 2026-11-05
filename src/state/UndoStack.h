/**
 * UndoStack manages a bounded history of executed Commands, supporting
 * execution, undo, and redo cycles on the project state.
 */
#pragma once
#include <memory>
#include <vector>
#include <atomic>
#include <map>
#include <state/Command.h>

namespace MusiqueBox {

class UndoStack {
public:
    explicit UndoStack(size_t maxDepth = 100);
    ~UndoStack() = default;
    /** Completion callbacks test this token on the message thread before using this owner. */
    std::weak_ptr<int> lifetimeToken() const { return mLifetime; }

    // --- Execution ---
    bool executeCommand(std::unique_ptr<Command> cmd, ProjectState& project, std::string* outCreatedId = nullptr);
    bool executeDirect(std::unique_ptr<Command> cmd, ProjectState& project, std::string* outCreatedId = nullptr);
    std::string getLastErrorMsg() const { return mLastErrorMsg; }
    void setLastErrorMsg(const std::string& msg) { mLastErrorMsg = msg; }
    std::string getLastResultMessage() const { return mLastResultMessage; }
    void setLastResultMessage(const std::string& msg) { mLastResultMessage = msg; }
    
    // --- Cycle actions ---
    bool undo(ProjectState& project);
    bool redo(ProjectState& project);
    /**
     * Drops the whole history. Pass the project when you have it: R22 s3 rule 5
     * requires each file the dropped entries were holding to be named in the log
     * at the moment it is released, and resolving a reference needs the project.
     */
    void clear(const ProjectState* project = nullptr);

    void collectReferencedFiles(std::vector<std::string>& outFiles, const ProjectState& project) const;
    void collectReferencedAssets(std::vector<std::pair<std::string, std::string>>& outAssets,
                                 const ProjectState& project) const;

    // --- Persistence (F40 Sitting 2) ---
    bool saveToFile(const std::string& filePath, const ProjectState& currentProject,
                    const std::string& projectId = {}, const std::string& contentHash = {},
                    const std::map<std::string, std::string>* referenceRewrites = nullptr) const;
    bool loadFromFile(const std::string& filePath, ProjectState& currentProject, std::string& outError,
                      const std::string& expectedProjectId = {}, const std::string& expectedContentHash = {},
                      bool allowLegacyImport = false);

    // --- Status queries ---
    bool canUndo() const { return !mUndoHistory.empty(); }
    bool canRedo() const { return !mRedoHistory.empty(); }
    
    size_t getUndoSize() const { return mUndoHistory.size(); }
    size_t getRedoSize() const { return mRedoHistory.size(); }
    /** R33 #11: the names of up to `count` steps, the one Undo (or Redo) would act on first. */
    std::vector<std::string> recentUndoNames(size_t count) const { return newestNames(mUndoHistory, count); }
    std::vector<std::string> recentRedoNames(size_t count) const { return newestNames(mRedoHistory, count); }
    /** The most steps kept before the oldest is dropped (memory can drop them sooner). */
    size_t getMaxDepth() const { return mMaxDepth; }

    /** F73: about how much memory the Undo and Redo history holds (each step keeps two
        copies of the song), and the budget it is kept under: past it the oldest steps go,
        the newest always stays. 128 MiB is MY call: every step of an ordinary song fits
        (tens of KB a step), and the biggest qualified songs keep their last few dozen. */
    static constexpr size_t kDefaultMemoryBudgetBytes = 128u * 1024u * 1024u;
    size_t approxHistoryBytes() const;
    size_t memoryBudgetBytes() const { return mMemoryBudgetBytes; }
    void setMemoryBudgetBytes(size_t bytes) { mMemoryBudgetBytes = bytes; }   // tests
    
    // --- Dirty flag ---
    bool isDirty() const { return mIsDirty; }
    void clearDirty() { mIsDirty = false; }
    void setDirty() { mIsDirty = true; mVersion++; }

    bool isMidiNotesDirty() const { return mMidiNotesDirty; }
    void clearMidiNotesDirty() { mMidiNotesDirty = false; }
    void setMidiNotesDirty() { mMidiNotesDirty = true; }

    bool isTracksDirty() const { return mTracksDirty; }
    void clearTracksDirty() { mTracksDirty = false; }
    void setTracksDirty() { markTracksChanged(); }
    /**
     * R32: a count of track changes that only ever goes up. The tracks-dirty flag above
     * is a one-time signal that several readers consume (the agent route clears it after
     * syncing the engine), so the window, which also read it to rebuild track headers,
     * missed every change an AI made: on 2026-11-04 a second AI-added track got no header
     * and an AI-deleted track kept a ghost one. A reader that keeps its own "last seen"
     * value of this count can never be blinded by another reader.
     */
    uint64_t getTracksVersion() const { return mTracksVersion.load(std::memory_order_relaxed); }

    bool hasUnsavedChanges() const { return mHasUnsavedChanges; }
    void setHasUnsavedChanges(bool b) { mHasUnsavedChanges = b; }

    uint64_t getVersion() const { return mVersion.load(std::memory_order_relaxed); }
    void incrementVersion() { mVersion++; }
    std::string getCommandNameAt(size_t index) const {
        if (index < mUndoHistory.size()) {
            return mUndoHistory[index]->getName();
        }
        return "";
    }
    uint64_t getCommandVersionAt(size_t index) const {
        if (index < mUndoHistory.size()) {
            return mUndoHistory[index]->getVersionStamp();
        }
        return 0;
    }

private:
    static std::vector<std::string> newestNames(const std::vector<std::unique_ptr<Command>>& history, size_t count) {
        std::vector<std::string> names;
        for (auto it = history.rbegin(); it != history.rend() && names.size() < count; ++it)
            names.push_back(*it ? (*it)->getName() : std::string("(unknown step)"));
        return names;
    }
    bool refuseProtectedChange(const std::string& jsonBefore, const std::string& jsonAfter,
                               const std::string& action, ProjectState& exactBefore, ProjectState& project);
    bool wouldBreakProtection(Command& entry, const ProjectState& project, bool isUndo);
    void keepWithinMemoryBudget(const ProjectState& project);
    std::shared_ptr<int> mLifetime{std::make_shared<int>(0)};
    size_t mMaxDepth;
    size_t mMemoryBudgetBytes{kDefaultMemoryBudgetBytes};
    bool mBudgetReachedLogged{false};
    std::vector<std::unique_ptr<Command>> mUndoHistory;
    std::vector<std::unique_ptr<Command>> mRedoHistory;
    std::string mLastErrorMsg;
    std::string mLastResultMessage;
    bool mIsDirty{true}; // Default to dirty so it syncs at least once on startup
    bool mMidiNotesDirty{true};
    bool mTracksDirty{true};
    bool mHasUnsavedChanges{false};
    std::atomic<uint64_t> mVersion{1};
    std::atomic<uint64_t> mTracksVersion{1};
    /** Every "tracks changed" goes through here: the one-time flag AND the count. */
    void markTracksChanged() { mTracksDirty = true; mTracksVersion.fetch_add(1, std::memory_order_relaxed); }
};

} // namespace MusiqueBox
