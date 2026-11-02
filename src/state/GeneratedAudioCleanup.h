/**
 * GeneratedAudioCleanup.h -- what the Options tick "Generated audio cleanup" actually does.
 *
 * THE PROBLEM. Every sound the AI makes is written to `<song folder>/.generated/gjob_<id>.wav` and
 * placed in the song. Delete that clip and the file stays on disk for ever. Before 2026-10-18
 * the tick was saved with the song and shown in the menu, but nothing read it.
 *
 * WHAT IT DOES. When a saved song is OPENED -- before anything in it has been touched -- generated
 * sounds in its folder's `.generated` that nothing can bring back are moved to the Windows
 * Recycle Bin (never deleted outright), and the person is told how many and how big.
 *
 * WHY AT OPEN AND NOT AT CLOSE. At open, the song in memory, its Undo history and the files on
 * disk are the same thing, so "nothing points at it" can be checked against files alone. At close,
 * Undo also holds edits made since, and only three command types report the files they hold
 * (Command::collectReferencedFiles). A note on screen at open is also one the person can read;
 * one written while the app quits is not.
 *
 * WHAT COUNTS AS "STILL POINTED AT" -- any one of these keeps a file:
 *  - this song: a clip, a take, a frozen track, the reference track;
 *  - this song's Undo/Redo, in memory;
 *  - a sound still being made (a job's output file);
 *  - its NAME written anywhere in another song in the same folder (they share `.generated`), in
 *    any song's Undo or job file there, in `.backups`, in a saved version, in an autosave, or in a
 *    song on the Recent list and that song's own Undo/job/autosave files. A plain text search, on
 *    purpose: it does not depend on understanding every format, only on the name being there.
 * And a file must also be at least kGeneratedAudioKeepDays old, so a take made this week but not
 * yet used is never touched; and it must never have been moved before -- every moved name is
 * written to `.generated/.moved-to-recycle-bin.txt` first, so a sound restored from the Recycle
 * Bin by hand is never sent back (it keeps its old date, so the age rule alone would).
 *
 * WHEN IT DOES NOTHING AT ALL (and says why in the log): the tick is off in this song or in any
 * song found in the folder; the song was never saved; a file that might mention a sound cannot be
 * read or is too big to read; or there are too many files to check. "I could not prove it is
 * unused" always means "keep it".
 */
#pragma once
#include <juce_core/juce_core.h>
#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <functional>
#include <string>
#include <vector>

namespace MusiqueBox {

/** A generated sound younger than this is never moved: it may be a take kept to try later. */
constexpr int kGeneratedAudioKeepDays = 3;

/** Moves one file to the Recycle Bin; true only if it went there. Never deletes. */
using RecycleBinMove = std::function<bool(const juce::File&)>;

/**
 * The real move. Refuses (returns false, file untouched) anywhere Windows would delete instead of
 * recycling: a network, removable or subst drive; a drive whose bin is set to "remove files
 * immediately" (or a policy that turns bins off); an online-only OneDrive file; a file over 1 GB.
 * Not on Windows: always refuses.
 */
bool moveToRecycleBin(const juce::File& file);

/**
 * Tests only: send every move to `move` instead of the real Recycle Bin for as long as this object
 * lives, so a test run never fills the person's Recycle Bin. Production code never makes one.
 */
class ScopedRecycleBinForTests {
public:
    explicit ScopedRecycleBinForTests(RecycleBinMove move);
    ~ScopedRecycleBinForTests();
private:
    RecycleBinMove mPrevious;
};

/** What a tidy looked at and did. */
struct GeneratedAudioCleanupResult {
    bool checked = false;                 // false: nothing was moved or looked at; skippedBecause says why
    std::string skippedBecause;
    juce::Array<juce::File> moved;        // now in the Recycle Bin
    juce::int64 movedBytes = 0;
    juce::Array<juce::File> couldNotMove; // left exactly where they were
    int keptBecauseInUse = 0;             // old enough, but something still points at them
    /** The sentence the person sees, or "" when there is nothing worth saying. */
    std::string message() const;
};

/** Everything a tidy needs to know about the song that was just opened. */
struct GeneratedAudioCleanupRequest {
    const ProjectState& song;
    const UndoStack& history;
    std::vector<std::string> otherSongFiles;      // the Recent list
    std::vector<std::string> filesStillBeingMade; // output paths of jobs not yet finished
    juce::Time now = juce::Time::getCurrentTime();
};

/**
 * Tidies the opened song's `.generated` folder.
 * Inputs: the request above. Output: what happened.
 * Side effects: may move files to the Recycle Bin (through the test override, if one is set);
 * writes one STORAGE_GC line per moved or unmovable file, and one for a skip, to the app log.
 */
GeneratedAudioCleanupResult tidyGeneratedAudio(const GeneratedAudioCleanupRequest& request);

} // namespace MusiqueBox
