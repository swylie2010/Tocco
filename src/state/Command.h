/**
 * Base abstract Command class defining the interface for atomic,
 * undoable mutations of the MusiqueBox ProjectState.
 */
#pragma once
#include <string>
#include <state/StateModels.h>

namespace MusiqueBox {

class UndoStack;

class Command {
public:
    virtual ~Command() = default;

    /**
     * Executes the mutation against the project state.
     * Must return true if execution was successful and state changed.
     */
    virtual bool execute(ProjectState& project) = 0;

    /** An invited job records its Undo only when its result is accepted. */
    virtual bool defersMutation(const ProjectState&) const { return false; }
    virtual bool enqueueMutation(ProjectState&, UndoStack&) { return false; }

    /**
     * Reverts the mutation, restoring the exact state prior to execute().
     * Must return true if undo was successful.
     */
    virtual bool undo(ProjectState& project) = 0;

    /**
     * Returns a human-readable name of the command (for UI/Undo history).
     */
    virtual std::string getName() const = 0;

    /**
     * Returns the error message if execute() returned false.
     */
    virtual std::string getErrorMessage() const { return ""; }

    /**
     * Returns a status or result message if execute() returned true.
     */
    virtual std::string getResultMessage() const { return ""; }

    /**
     * Returns the ID of any state entity created by the command (e.g. track, region, note).
     */
    virtual std::string getCreatedId() const { return ""; }

    /**
     * F59: true for a command that swaps in a whole different song (New, Open,
     * Restore a Version). Such a command is not an edit OF the song in front of
     * you, so a track lock (EditProtection.h) does not apply to it. An AI
     * variation or proposal is an edit of the music and stays false.
     */
    virtual bool replacesWholeSong() const { return false; }

    /**
     * Returns true if executing this command should clear the undo stack.
     */
    virtual bool shouldClearUndoHistory() const { return false; }

    /**
     * F73: about how much memory this entry keeps while it sits in the Undo history
     * (an estimate that errs low; 0 = too small to count). UndoStack keeps the whole
     * history under a byte budget with it.
     */
    virtual size_t approxMemoryBytes() const { return 0; }

    /**
     * Returns true if this command affects MIDI notes (requiring MIDI engine sync).
     */
    virtual bool affectsMidiNotes() const { return true; }

    /**
     * Returns true if this command affects tracks, geometry, volume, pan, or DSP layout (requiring track sync).
     */
    virtual bool affectsTracks() const { return true; }

    /**
     * Collects all audio file references held by this command (for GC preservation).
     */
    virtual void collectReferencedFiles(std::vector<std::string>& /*outFiles*/, const ProjectState& /*project*/) const {}

    uint64_t getVersionStamp() const { return mVersionStamp; }
    void setVersionStamp(uint64_t stamp) { mVersionStamp = stamp; }

private:
    uint64_t mVersionStamp{0};
};

class DescriptiveCommand : public Command {
public:
    std::string getErrorMessage() const override { return mErrorMsg; }
protected:
    mutable std::string mErrorMsg;
};

} // namespace MusiqueBox
