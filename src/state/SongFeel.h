/**
 * SongFeel.h -- R39: how a song WALKS (normal, half-time, double-time), which is not its tempo.
 *
 * WHY: Sowily heard a backing "too fast for this song. Even though they are the same tempo." Claude2: "On paper the
 * tempo was right, but it felt twice as fast." A half-time song puts one big backbeat in each bar (the snare on 3)
 * instead of two (on 2 and 4). The clock is the same; the walk is half as fast.
 *
 * Sowily, 2026-11-12: "I think it is safe to ask if it unable to determine ... If an instrument begins and the system
 * detects halftime, it seems reasonable to start that way. But maybe there can be some sort of after check, in case
 * it gets it wrong?"
 *
 * How the parts fit:
 *   - The PERSON's word is the only feel saved with the song (ProjectState::songFeel). It always wins.
 *   - Otherwise the feel is READ from the song's drum notes every time it is asked (`readFromDrums`): where the strong
 *     snare and clap hits land. It is never stored, so it can never go stale when the drums change.
 *   - The vocal alone never gives a feel: Claude2 was unsure it shows, and a wrong feel would mislead every part after.
 *   - Not known = say so and ask the person. Never a guess.
 *   - The feel never changes the tempo, the grid or any note.
 */
#pragma once

#include <string>
#include <vector>

namespace MusiqueBox {

struct ProjectState;

namespace song_feel {

inline constexpr const char* kNormal = "normal";
inline constexpr const char* kHalfTime = "half_time";
inline constexpr const char* kDoubleTime = "double_time";

/**
 * R39 stems folder: the mark (Region::serviceId) on every region "Import a Stems Folder" brings in. The MIDI of a stems
 * folder comes in MUTED, because the recording beside it already plays the part; the notes are there to be READ. So a
 * muted drum part with this mark still tells how the song walks, while a drum part the person muted does not.
 */
inline constexpr const char* kStemsFolderService = "stems_folder";

/** True for the three feel words; "" (not known) is not a feel. */
bool isFeel(const std::string& word);

/** Plain words for a feel, e.g. "half-time (one big backbeat each bar, on beat 3)". */
std::string feelWords(const std::string& feel);

/** One drum hit on the song's beats. */
struct DrumHit { double beat = 0; int pitch = 38; float velocity = 0.8f; };

/** What the drums say. `feel` "" = not known, and `why` says why in plain words. */
struct FeelReading { std::string feel, why; int barsRead = 0, barsAgreeing = 0; };

/**
 * Read the feel from drum hits. Input: the hits and the beats in a bar. Output: the reading. Pure.
 * Rule: in each bar with strong snare or clap hits on the beat, "2 and/or 4 but not 3" is a normal bar and "3 but not
 * 2 or 4" a half-time bar. Four or more such bars, three quarters of them agreeing, give the feel; else not known.
 */
FeelReading readFromDrums(const std::vector<DrumHit>& hits, int beatsPerBar);

/** The strong hits of every drum part in the song, on the song's beats, leaving out `skipRegionId` ("" = none). */
std::vector<DrumHit> drumHits(const ProjectState& project, const std::string& skipRegionId = "");

/** How ONE region walks, if it is a drum part. `isDrums` false = not a drum part. Pure. */
struct PartFeel { bool isDrums = false; FeelReading reading; };
PartFeel partFeel(const ProjectState& project, const std::string& regionId);

/** The feel Tocco goes by, and where it came from: "person", "drums" or "" (not known, `why` says why). */
struct SongFeel { std::string feel, from, why; };

/** The person's feel if they gave one, else the drums' reading (leaving out `skipRegionId`). Pure. */
SongFeel effectiveFeel(const ProjectState& project, const std::string& skipRegionId = "");

/** One line for an AI or the person, under about 200 characters, ending with what to do when it is not known. */
std::string feelLine(const ProjectState& project);

} // namespace song_feel
} // namespace MusiqueBox
