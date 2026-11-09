/**
 * RecordingWordsWindow.h -- the person's door to a recording's words (Hearing H2, part 2).
 *
 * WHY: Sowily's standing rule is both doors for every feature. An AI reads words with hear_words and
 * puts agreed words in with set_recording_words; this window gives a person the same two things
 * without any AI: "Read the Words" runs the same speech reader, and "Put In" writes the words into
 * the song as one undoable step. What the reader heard arrives with its doubtful words marked (?),
 * so the person corrects them before anything goes in. Nothing goes in by itself.
 *
 * How the parts fit: MainComponent opens it from "Words..." on an audio region's right-click menu and
 * hands it two actions: `startReading` (enqueueWordsReading, state/WordsReading.h) and `putIn` (runs
 * SetRecordingWordsCommand through the undo stack). The window decides only the source line's door:
 * typed by the person, or read by the reader and corrected by the person.
 */
#pragma once

#include <engine/JobQueue.h>

#include <functional>
#include <memory>
#include <string>

namespace juce { class Component; }

namespace MusiqueBox {

struct RecordingWordsWindowSetup {
    std::string regionId, title;           // title: e.g. "\"Vocal\", region r1"
    std::string takeId;                    // the active take, for the source line
    std::string words, source;             // what the recording holds now
    /** Starts a reading; returns its job id, or "" with `error` set. */
    std::function<std::string(std::function<void(const Job&)>, std::string& error)> startReading;
    /** Puts the words in; returns "" when done, or why not. */
    std::function<std::string(const std::string& words, const std::string& source)> putIn;
};

/** Opens the Words window for one recording. Runs on the message thread; the window deletes itself when closed. */
void showRecordingWordsWindow(RecordingWordsWindowSetup setup);

/** The window's content on its own, with no window around it: the same panel the window shows, for tests. */
std::unique_ptr<juce::Component> makeRecordingWordsPanel(RecordingWordsWindowSetup setup);

} // namespace MusiqueBox
