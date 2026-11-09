/**
 * FitCheckWindow.h -- the person's door to the fit checks (Hearing H5d).
 *
 * WHY: both doors for every feature, and Tocco is the touchpoint: an AI checks its part with check_part_fit, and
 * the person sees exactly the same measurements for the same part, so they can hold the AI to them -- or decide a
 * check that does not hold is the point. It changes nothing in the song.
 *
 * How the parts fit: MainComponent opens it from "Check Fit Against a Recording..." on a MIDI region's right-click
 * menu, with the song's recordings to choose from and `startCheck` (enqueueFitCheck, state/PitchTakeJobs.h).
 */
#pragma once

#include <engine/JobQueue.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace juce { class Component; }

namespace MusiqueBox {

struct FitCheckWindowSetup {
    std::string title;                                         // the part, e.g. "\"Keys\", region m1"
    std::vector<std::pair<std::string, std::string>> recordings; // (region id, what the person sees)
    /** Starts checking against one recording; returns its job id, or "" with `error` set. */
    std::function<std::string(const std::string& recordingId, std::function<void(const Job&)>, std::string& error)> startCheck;
};

/** Opens the window. Message thread only; the window deletes itself when closed. */
void showFitCheckWindow(FitCheckWindowSetup setup);

/** The window's content with no window around it, for tests. */
std::unique_ptr<juce::Component> makeFitCheckPanel(FitCheckWindowSetup setup);

} // namespace MusiqueBox
