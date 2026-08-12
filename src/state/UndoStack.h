/**
 * UndoStack manages a bounded history of executed Commands, supporting
 * execution, undo, and redo cycles on the project state.
 */
#pragma once
#include <memory>
#include <vector>
#include <atomic>
#include <state/Command.h>

namespace MusiqueBox {

class UndoStack {
public:
    explicit UndoStack(size_t maxDepth = 100);
    ~UndoStack() = default;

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
    void clear();

    // --- Status queries ---
    bool canUndo() const { return !mUndoHistory.empty(); }
    bool canRedo() const { return !mRedoHistory.empty(); }
    
    size_t getUndoSize() const { return mUndoHistory.size(); }
    size_t getRedoSize() const { return mRedoHistory.size(); }
    
    // --- Dirty flag ---
    bool isDirty() const { return mIsDirty; }
    void clearDirty() { mIsDirty = false; }
    void setDirty() { mIsDirty = true; mVersion++; }

    bool isMidiNotesDirty() const { return mMidiNotesDirty; }
    void clearMidiNotesDirty() { mMidiNotesDirty = false; }
    void setMidiNotesDirty() { mMidiNotesDirty = true; }

    bool isTracksDirty() const { return mTracksDirty; }
    void clearTracksDirty() { mTracksDirty = false; }
    void setTracksDirty() { mTracksDirty = true; }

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
    size_t mMaxDepth;
    std::vector<std::unique_ptr<Command>> mUndoHistory;
    std::vector<std::unique_ptr<Command>> mRedoHistory;
    std::string mLastErrorMsg;
    std::string mLastResultMessage;
    bool mIsDirty{true}; // Default to dirty so it syncs at least once on startup
    bool mMidiNotesDirty{true};
    bool mTracksDirty{true};
    bool mHasUnsavedChanges{false};
    std::atomic<uint64_t> mVersion{1};
};

} // namespace MusiqueBox
