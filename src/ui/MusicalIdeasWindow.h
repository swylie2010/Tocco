/**
 * MusicalIdeasWindow.h -- the person's door to the catalogue of musical ideas (Hearing H5a).
 *
 * WHY: the catalogue is only worth something if the person's judgement is in it (Sowily: *"We mine them for your
 * gold"*). Here the person looks ideas up by meaning, as an AI does, reads each in full, corrects it, marks it
 * checked or wrong, and adds their own. An AI reads the same file the moment it is saved; an idea marked wrong is
 * left out of every AI lookup.
 *
 * How the parts fit: the window reads and saves through state/MusicalIdeas.h (loadMusicalIdeas, saveMusicalIdea),
 * the same functions the MCP tools use. It holds no copy of its own between saves.
 */
#pragma once

#include <memory>

namespace juce { class Component; }

namespace MusiqueBox {

/** Opens File > Musical Ideas. Runs on the message thread; the window deletes itself when closed. */
void showMusicalIdeasWindow();

/** The window's content on its own, for tests. */
std::unique_ptr<juce::Component> makeMusicalIdeasPanel();

} // namespace MusiqueBox
