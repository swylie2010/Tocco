/*
==============================================================================
    VersionCompare.h -- F49 stage 2: what is different between two versions of
    a song, in words a person reads once.

    WHAT IT ANSWERS. "What did I change since 'Vocal I like'?" and "What will a
    restore change?" Each difference is ONE line about ONE thing: a track, a
    region, a note, a take, a section, a tempo change, an effect, an automation
    lane. Things are matched by their stable ids (CONVENTIONS: ids are never
    reused), so a note that moved is "changed", not "removed" plus "added".

    HOW, AND WHY THIS WAY. Both songs are written out by the ordinary serializer
    and walked side by side. Every property the serializer writes is compared,
    so a field added to the song next month is compared the day it is added,
    instead of waiting for someone to remember to list it here. What is NOT the
    music is skipped by name: selection, playhead, loop and punch brackets,
    click, count-in, id counters, screen geometry, row heights, record-arm.

    SOUNDS ARE COMPARED BY CONTENT, NOT BY NAME. Before walking, every sound
    reference on each side is replaced by an identity the CALLER supplies (the
    SHA-256 of its bytes, or "missing"). A version that kept "audio/take.wav" at
    440 Hz and a song whose "audio/take.wav" now holds a new take at 660 Hz are
    different recordings, and the line says so; a sound brought back under a
    new file name is the same recording, and no line is written.

    MIRRORED FIELDS ARE COUNTED ONCE. A region carries the sound and the notes
    of its ACTIVE take; the take carries them too. The region's copy is the one
    that plays, so the active take's copy is not compared again.

    THREADING. Pure: no files, no locks, no engine. The caller hashes sounds
    (on a worker) and passes the answers in.
==============================================================================
*/
#pragma once

#include <state/PathUtils.h>
#include <state/StateModels.h>
#include <juce_core/juce_core.h>

#include <functional>
#include <string>
#include <vector>

namespace MusiqueBox {

/** One thing that differs. */
struct SongChange {
    std::string area;                  // "track", "region", "note", "take", "section", "tempo_change", "master_effect", ...
    std::string change;                // "added", "removed" or "changed"
    std::string id;                    // the thing's stable id
    std::string where;                 // "Track 'Melody', region 'Verse'"; empty at the song's top level
    std::vector<std::string> details;  // "pitch: C5 -> G5", one per property that differs
    std::string sentence;              // the whole line, as every surface shows it (Rule 21)
};

struct SongComparison {
    std::string fromLabel;             // "'Vocal I like' (v0001)" or "the song as it is now"
    std::string toLabel;
    std::vector<SongChange> changes;
    std::vector<std::string> warnings; // sounds, instruments or plugins a version cannot supply

    /** "3 differences between A and B." or "No differences ...", plus the warning count. */
    std::string summary() const;
};

/**
 * Maps one stored sound reference to what it IS. Return "sound:<sha256>" for bytes
 * that exist, "missing:<reference>" for a sound that cannot be found, or the
 * reference itself for an instrument (an .sfz is compared by where it points).
 */
using SoundIdentity = std::function<std::string(const std::string& reference, AssetRefKind kind)>;

/** Every difference from `from` to `to`, in the song's order. */
SongComparison compareSongs(const ProjectState& from, const ProjectState& to,
                            const SoundIdentity& fromSounds, const SoundIdentity& toSounds);

/**
 * The comparison as a person reads it: the summary, then one line per difference,
 * then what cannot be supplied. At most `maxLines` differences are listed; the
 * rest are counted ("... and 12 more"), never silently dropped.
 */
std::string describeComparison(const SongComparison& comparison, size_t maxLines);

/** The comparison as JSON for the agent: summary, changes[] (area/change/id/where/details/sentence), warnings[]. */
juce::var songComparisonToVar(const SongComparison& comparison);

/** "C5" for MIDI 72: middle C (60) is C4, the convention the piano roll uses. */
std::string midiNoteName(int pitch);

} // namespace MusiqueBox
