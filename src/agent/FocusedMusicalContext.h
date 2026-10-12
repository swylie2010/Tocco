/**
 * FocusedMusicalContext projects only a selected musical span into a bounded
 * collaboration envelope. Detail references are tied to the song and selection.
 * It reads state on the message thread and never changes the song or Undo.
 */
#pragma once
#include <juce_core/juce_core.h>
#include <state/StateModels.h>
#include <state/UndoStack.h>

namespace MusiqueBox {

struct FocusedContextResult {
    juce::var data;
    std::string error;
    explicit operator bool() const { return error.empty(); }
};

/** Current musical and selection identities used by pages and proposals. */
std::string focusedSongRevision(const ProjectState& project);
std::string focusedSelectionRevision(const ProjectState& project);

/** Build the 8 KiB default envelope from selected regions or selected tracks. */
FocusedContextResult makeFocusedMusicalContext(const ProjectState& project,
    const UndoStack& history, const juce::var& arguments);

/** Expand one selected region's note detail; stale references refuse visibly. */
FocusedContextResult expandFocusedMusicalContext(const ProjectState& project,
    const juce::var& arguments);

} // namespace MusiqueBox
