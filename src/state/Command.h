/**
 * Base abstract Command class defining the interface for atomic,
 * undoable mutations of the MusiqueBox ProjectState.
 */
#pragma once
#include <string>
#include <state/StateModels.h>

namespace MusiqueBox {

class Command {
public:
    virtual ~Command() = default;

    /**
     * Executes the mutation against the project state.
     * Must return true if execution was successful and state changed.
     */
    virtual bool execute(ProjectState& project) = 0;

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
     * Returns true if executing this command should clear the undo stack.
     */
    virtual bool shouldClearUndoHistory() const { return false; }

    /**
     * Returns true if this command affects MIDI notes (requiring MIDI engine sync).
     */
    virtual bool affectsMidiNotes() const { return true; }

    /**
     * Returns true if this command affects tracks, geometry, volume, pan, or DSP layout (requiring track sync).
     */
    virtual bool affectsTracks() const { return true; }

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
