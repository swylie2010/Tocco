/**
 * SpeechReaderInstall.h -- the question that installs a speech reader, by the person's choice only.
 *
 * WHY (Hearing H2, plan rule 4): reading words needs a speech model of 78 MB to 1.5 GB. Spending
 * that much of the person's disk and internet is their choice. Both doors reach this one question:
 * the person opens it from Help > Install Speech Reader; an AI opens it with
 * ask_to_install_speech_reader. It is marked person-only, so answer_dialog can close it but cannot
 * press an install button.
 *
 * How the parts fit: `showSpeechReaderInstall` builds the question from the catalogue in
 * state/WordsReading.h (each size said in words, and what it is good for), and on a choice starts
 * the install job, which checks the download's SHA-256 before using it.
 */
#pragma once

#include <string>

namespace MusiqueBox {

/** Opens the question in Tocco's window. `askedBy` is "" for the person, or who asked (an AI).
 *  Output: "" when shown, or why not (no window to ask in). Runs on the message thread. */
std::string showSpeechReaderInstall(const std::string& askedBy);

} // namespace MusiqueBox
