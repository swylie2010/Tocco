/** Transactional project persistence shared by GUI and command entry points. */
#pragma once

#include <state/StateModels.h>
#include <juce_core/juce_core.h>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace MusiqueBox {

class UndoStack;
class JobQueue;

struct SaveProjectOptions {
    /** Optional deterministic test seam. Production leaves this empty. */
    std::function<bool(const juce::File&, const juce::File&, std::string&)> copyFile;
};

struct SaveProjectResult {
    bool success{false};
    std::string error;
    ProjectState savedProject;
    std::string projectId;
    std::string contentHash;
    std::vector<std::string> carriedRefs;
    bool jobHistorySaved{false};
    bool undoHistorySaved{false};
};

/**
 * F72 stage 1 test seam. A save names each step as it passes it: "staged" (everything written to
 * the hidden staging folder, nothing installed), then the last file installed: "media", "jobs",
 * "undo", "marker", "project". Only the test copy of Tocco installs an observer -- one that ends
 * the process at a chosen step, the way a crash or power cut would -- so an E2E can reopen the
 * song in a fresh process and prove what survives. The shipped app installs none.
 */
using SaveStepObserver = void (*)(const char* step);
void setSaveStepObserverForTests(SaveStepObserver observer);

std::string projectContentHash(const ProjectState& project);

/** A missing marker is accepted for legacy projects. If one is present it must
    describe the exact project identity and revision that was loaded. */
bool validateProjectCommit(const juce::File& projectFile,
                           const std::string& expectedProjectId,
                           const std::string& expectedContentHash,
                           std::string& error);

SaveProjectResult saveProjectTransaction(const ProjectState& sourceProject,
                                         const juce::File& destination,
                                         const UndoStack* undoStack,
                                         const JobQueue* jobQueue,
                                         const SaveProjectOptions* options = nullptr);

/**
 * F72 stage 1: the sentence an open says when a save of this song was cut off part-way (a crash,
 * a power cut, a killed process). Such a save leaves its hidden staging folder
 * ".<file name>.save-<id>" beside the song. The song that opens is the last COMPLETE save;
 * nothing from the cut-off save is mixed into it. The folder is kept, never deleted, and named
 * here so the person can look inside it. Inputs: the song file being opened. Output: "" when
 * there is no such folder. Side effects: none (reads the folder listing only).
 */
std::string unfinishedSaveSentence(const juce::File& projectFile);

/**
 * What quitting Tocco writes about the song that is open.
 *
 * A SAVED song: nothing. Its Undo and job files were written by its last save, bound to that
 * save's exact bytes, and they are the right ones whether the person saved or chose "Don't Save".
 * Until 2026-10-18 quitting overwrote them with copies carrying no song identity, so on reopen
 * they read as "belongs to a different song" and every saved song lost its Undo history at quit.
 * An UNSAVED song: its history goes to the app-data `unsaved_*.json` files, as before.
 * Inputs: the open song, its history and job queue. Output: one log sentence saying what was done.
 * Side effects: for an unsaved song only, writes the two app-data files.
 */
std::string saveHistoryOnQuit(const ProjectState& song, const UndoStack& history, const JobQueue& jobs);

} // namespace MusiqueBox
