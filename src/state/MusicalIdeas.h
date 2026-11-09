/**
 * MusicalIdeas.h -- the catalogue of musical ideas (Hearing H5a): the "hat" an AI puts on to draw on centuries of
 * music actively, instead of reaching for its first idea.
 *
 * WHY (Sowily, 2026-11-08): *"Can't we just create a database of musical ideas, key, and discussion about it and
 * filter that into something smaller?"* ... *"we don't need to change your weights, we just need to draw from them,
 * actively. We mine them for your gold."* Each entry is an ingredient that persists and gets reshuffled (a sigh, a
 * lament bass, a lift into the chorus): what it is, how it looks in notes, what it has meant, where it shows up, and
 * where that knowledge came from. Ideas, never recipes; never a protected song's melody or words.
 *
 * How the parts fit: 30 starter entries are built in (drafted by Claude from memory, all "unchecked"). The person's
 * edits and additions, and an AI's additions, live in one small file in Tocco's data folder
 * (`musical-ideas.json`); an entry there replaces the built-in one with the same id. Every reader loads that file
 * fresh, so the window and every AI always see the same catalogue. Entries the person marks "wrong" are left out of
 * lookups. AI tools: find_musical_ideas, read_musical_idea, add_musical_idea. Person: File > Musical Ideas...
 */
#pragma once

#include <juce_core/juce_core.h>

#include <string>
#include <vector>

namespace MusiqueBox {

struct MusicalIdea {
    std::string id;            // "sigh" for a built-in entry; "mine_N" for one added later
    std::string name;          // plain words first, the scholar's word in brackets
    std::string what;          // what it is, for someone who does not read music
    std::string notes;         // how it looks in notes
    std::string meant;         // what it has meant
    std::string setAgainst;    // what it usually answers or contrasts with
    std::string examples;      // songs and moments by name and year only
    std::string source;        // a citable source, or "" (then it is from an AI's memory)
    std::string addedBy;       // "Claude (starter)", "the person" or "an AI"
    std::string status;        // "unchecked", "checked" or "wrong" (the person's word)
    std::string fromCorrection;// H5c: set by Tocco when an AI proposed it from the person's correction on a
                               // What I Heard sheet: which point, what they wrote. "" otherwise
};

constexpr size_t kMaxMusicalIdeas = 2000;
constexpr size_t kMaxIdeaFieldChars = 1500;

/** The 30 built-in entries (MusicalIdeasStarter.cpp), all unchecked. */
const std::vector<MusicalIdea>& starterMusicalIdeas();

/** The file the person's and AIs' entries live in (Tocco's data folder, never a song). */
juce::File musicalIdeasFile();

/** The whole catalogue: built-in entries, with the file's entries replacing or adding to them. "" error when read
 *  cleanly; otherwise why the file could not be read (the built-in entries are still returned). */
std::vector<MusicalIdea> loadMusicalIdeas(std::string& error);

/** "" when `idea` may be stored; otherwise why not. Needs a name, a description and its notes. */
std::string musicalIdeaProblem(const MusicalIdea& idea);

/** Saves one entry (new or changed) into the file. New entries get the next "mine_N" id, written into `idea`.
 *  Refuses, and writes nothing, if the file exists but cannot be read: a damaged file is never overwritten.
 *  Output: "" when saved, or why not. */
std::string saveMusicalIdea(MusicalIdea& idea);

/** The entries best matching `query`, best first. An empty query returns every entry. Entries the person marked
 *  wrong are left out unless `includeWrong` (the person's own window shows them, so they can be un-marked). */
std::vector<MusicalIdea> findMusicalIdeas(const std::vector<MusicalIdea>& all, const std::string& query, size_t limit,
                                          bool includeWrong = false);

/** One entry as plain text, every field named, its source status said plainly. */
std::string musicalIdeaText(const MusicalIdea& idea);

/** A lookup's answer as plain text for an AI: the matches, one short block each, and how to use them. */
std::string musicalIdeasLookupText(const std::vector<MusicalIdea>& found, const std::string& query, size_t total);

} // namespace MusiqueBox
