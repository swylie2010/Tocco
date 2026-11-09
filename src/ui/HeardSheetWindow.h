/**
 * HeardSheetWindow.h -- the person's door to the What I Heard sheet (Hearing H3).
 *
 * WHY: an AI writes what it heard (what the song is about, its mood, where it turns), each point at a
 * moment of a recording. This window is where the person sees every point, changes the words, removes a
 * point, or adds their own. A point the person changes becomes theirs: the window says what the AI had
 * written, and an AI can no longer change it. Both read the same sheet; that is the touchpoint.
 *
 * How the parts fit: MainComponent opens it from File > What I Heard... and hands it `current` (the sheet
 * and the song's recordings, read fresh) and `save` (one EditHeardSheetCommand through the undo stack,
 * after checking an added point's moment against its recording). All changes made before Save go in as
 * one step that Edit > Undo takes back.
 */
#pragma once

#include <state/HeardSheet.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace juce { class Component; }

namespace MusiqueBox {

/** A recording a point can be tied to: its region id and a name a person recognises. */
struct HeardRecording { std::string regionId, name; };

struct HeardSheetWindowSetup {
    /** The sheet and the recordings as they are now. */
    std::function<std::pair<std::vector<HeardPoint>, std::vector<HeardRecording>>()> current;
    /** Applies the person's edit; returns "" when done, or why not. */
    std::function<std::string(std::vector<NewHeardPoint>, std::vector<HeardChange>)> save;
};

/** Opens the What I Heard window. Runs on the message thread; the window deletes itself when closed. */
void showHeardSheetWindow(HeardSheetWindowSetup setup);

/** The window's content on its own, with no window around it, for tests. */
std::unique_ptr<juce::Component> makeHeardSheetPanel(HeardSheetWindowSetup setup);

} // namespace MusiqueBox
