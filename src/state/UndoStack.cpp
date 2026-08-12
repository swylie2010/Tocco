/**
 * UndoStack implementation handling bounded command tracking and
 * safe transaction state rollbacks.
 */
#include <state/UndoStack.h>

namespace MusiqueBox {

UndoStack::UndoStack(size_t maxDepth) : mMaxDepth(maxDepth) {}

bool UndoStack::executeCommand(std::unique_ptr<Command> cmd, ProjectState& project, std::string* outCreatedId) {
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
        if (cmd->shouldClearUndoHistory()) {
            clear();
            mIsDirty = true;
            return true;
        }
        mRedoHistory.clear(); // Executing new actions invalidates redo path
        
        mIsDirty = true;
        mVersion++;
        cmd->setVersionStamp(mVersion);
        mUndoHistory.push_back(std::move(cmd));

        // Enforce maximum buffer depth limit
        if (mUndoHistory.size() > mMaxDepth) {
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

void UndoStack::clear() {
    mUndoHistory.clear();
    mRedoHistory.clear();
    mIsDirty = true;
    mVersion++;
    mMidiNotesDirty = true;
    mTracksDirty = true;
    mHasUnsavedChanges = false;
}

} // namespace MusiqueBox
