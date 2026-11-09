/**
 * IdeasHeardWindow.h -- the person's door to the musical ideas Tocco hears in a recording (Hearing H5b).
 *
 * WHY: Sowily's standing rule is both doors for every feature, and Tocco is the touchpoint where the person and
 * the AI see the same thing. An AI asks with spot_musical_ideas; this window asks the same job and shows the
 * same words: each sigh, leap, lament line and repeated figure at its time. It changes nothing in the song.
 *
 * How the parts fit: MainComponent opens it from "Musical Ideas Heard..." on an audio region's right-click menu
 * and hands it `startListening` (enqueueIdeaSpotting, state/PitchTakeJobs.h) and `openCatalogue` (File > Musical
 * Ideas..., where the person can read, correct or mark wrong any idea named here).
 */
#pragma once

#include <engine/JobQueue.h>

#include <functional>
#include <memory>
#include <string>

namespace juce { class Component; }

namespace MusiqueBox {

struct IdeasHeardWindowSetup {
    std::string title;   // e.g. "\"Vocal\", region r1"
    /** Starts listening; returns its job id, or "" with `error` set. */
    std::function<std::string(std::function<void(const Job&)>, std::string& error)> startListening;
    /** Opens the catalogue of musical ideas. */
    std::function<void()> openCatalogue;
};

/** Opens the window for one recording. Message thread only; the window deletes itself when closed. */
void showIdeasHeardWindow(IdeasHeardWindowSetup setup);

/** The window's content with no window around it, for tests. */
std::unique_ptr<juce::Component> makeIdeasHeardPanel(IdeasHeardWindowSetup setup);

} // namespace MusiqueBox
