/**
 * DialogControl -- lets an AI see and answer the pop-ups a person would see.
 *
 * WHY (R33 #3, the 0.1.1 stress test, and Sowily's own ask): a stray Tocco sat on its
 * "Restore Last Session" question. No tool could see it or answer it, so every AI call
 * waited behind it and Sowily had to click it himself. Sowily: an AI should be able to
 * close that or other dialogs when needed.
 *
 * What it can see: JUCE's own pop-ups (every AlertWindow Tocco shows, and any other modal
 * window) and Tocco's extra windows (dialogs opened from the menus). What it cannot: Windows'
 * own file pickers, which belong to Windows.
 *
 * What it will never do: throw away the person's unsaved work. Answering a dialog presses one
 * of the buttons the person would see -- nothing else -- so every choice it can make is one the
 * person could have made on that screen. All functions must run on the message thread.
 */
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <string>

namespace MusiqueBox {

/** Every open pop-up: id, title, kind ("question" / "window"), whether it blocks the window,
    and the buttons that can be pressed. Side effects: none. */
juce::var listOpenDialogs();

/**
 * Press `choice` (a button's text, any case) on dialog `dialogId`, or close it with
 * choice "close" (the same as pressing Escape or the window's X).
 * Output: true on success; `message` says what happened, or why not.
 */
bool answerOpenDialog(const std::string& dialogId, const std::string& choice, std::string& message);

/**
 * N15: one sentence naming the pop-ups that block the window, or "" when none does.
 * Why: with Tocco relaunched, a read answered [] while "Restore Last Session" waited, which
 * looked exactly like an empty song. Output: the sentence. Side effects: none.
 */
std::string blockingDialogNote();

/** Hearing H2: the property that marks a question only the person may answer. */
inline constexpr const char* kPersonOnlyDialog = "tocco_person_only";

/** Marks `dialog` as the person's alone: answerOpenDialog refuses every choice but "close".
    Why: a choice that spends the person's disk (a download) must be theirs (plan rule 4). */
void markPersonOnlyDialog(juce::Component& dialog);

/** True when `dialog` was marked person-only. Side effects: none. */
bool isPersonOnlyDialog(const juce::Component& dialog);

} // namespace MusiqueBox
