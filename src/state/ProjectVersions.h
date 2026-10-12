/*
==============================================================================
    ProjectVersions.h -- F49 stage 1: named versions of a song that outlive Undo.

    WHAT A VERSION IS. Undo keeps the last hundred edits and forgets the rest,
    and it dies with the session unless the song is saved. A named version is
    the song as it stood when Sowily said "keep this one" -- "Vocal I like" --
    kept on disk beside the song until he deletes it, however many edits later.

    WHERE IT LIVES. <song folder>/<song file name>.versions/
        versions.json           the next version number (a monotonic counter)
        v0001/version.json      label, note, time, song id, revision, media list
        v0001/project.json      the song, serialized by the ordinary serializer
        media/<sha256>/<name>   each distinct sound, kept ONCE, by its content

    WHY THE SOUNDS ARE COPIED. A version that only remembered "audio/vocal.wav"
    would play whatever is at that path the day it is restored -- a re-recorded
    take, a different file with the same name, or nothing. So every sound the
    version needs is copied into the store and named by the SHA-256 of its
    bytes. Two versions that share a take share one copy. A restore brings a
    sound back only when the file at the old path is not byte-for-byte the one
    the version kept; it never trusts a matching NAME.

    WHAT IS NOT COPIED. An instrument (.sfz) is an index naming dozens of
    samples beside it; copying the index alone is the F47 stage 3 defect. Its
    reference is recorded and marked "instrument reference, not copied".

    THREADING. Nothing here touches the message thread or the audio thread.
    `planVersion` is cheap and is called on the message thread; `writeVersion`,
    `prepareRestore`, `deleteVersion` and `renameVersion` do file work and are
    meant for the JobQueue's worker. One process-wide lock serialises every
    change to a store; a caller that would have to WAIT for it is refused with a
    sentence instead, so no thread ever blocks behind a long copy.

    Nothing here edits a ProjectState that belongs to anyone: results are new
    objects, committed by a Command on the message thread (VersionCommands.h).
==============================================================================
*/
#pragma once

#include <state/StateModels.h>
#include <juce_core/juce_core.h>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace MusiqueBox {

/** Longest label and note a version accepts. A label is a name, not a diary. */
constexpr size_t kVersionLabelMaxChars = 80;
constexpr size_t kVersionNoteMaxChars = 1000;

/** What happened to one referenced sound when the version was made. */
enum class VersionMediaStatus {
    Kept,                  // copied into the store, verified by hash
    UnavailableWhenSaved,  // the reference could not be resolved at the time
    InstrumentReference    // an .sfz index: recorded by name, not copied
};

std::string versionMediaStatusToString(VersionMediaStatus status);
VersionMediaStatus versionMediaStatusFromString(const std::string& text);

/** One stored reference and what the version holds for it. */
struct VersionMediaEntry {
    std::string reference;   // exactly as stored in the version's project.json
    std::string kind;        // "region", "take", "instrument", "frozen", "reference_track"
    VersionMediaStatus status{VersionMediaStatus::Kept};
    std::string sha256;      // empty unless Kept
    std::string fileName;    // original file name, used when the sound is brought back
    std::int64_t bytes{0};
};

/** Everything a version records except the song itself. */
struct ProjectVersion {
    std::string id;           // "v0001" -- from the store's counter, never reused
    int number{0};
    std::string label;
    std::string note;
    std::string createdAtIso; // local time, ISO 8601
    std::string origin;       // "named" or "safety_before_restore"
    std::string projectId;
    std::string revision;     // SHA-256 of project.json: the immutable snapshot revision
    std::vector<VersionMediaEntry> media;
    std::int64_t keptBytes{0};

    /** How many references the version could not keep (UnavailableWhenSaved). */
    int unavailableCount() const;
};

/** The work of making a version, captured on the message thread in a moment. */
struct VersionPlan {
    bool ok{false};
    std::string error;
    juce::File storeFolder;
    std::string projectJson;
    std::string projectId;
    std::string label;
    std::string note;
    std::string origin{"named"};
    struct Source { VersionMediaEntry entry; juce::File file; };
    std::vector<Source> sources;
};

struct VersionWriteResult {
    bool ok{false};
    bool cancelled{false};
    std::string error;
    ProjectVersion version;
};

struct VersionListResult {
    bool ok{false};
    std::string error;          // set when the store exists but could not be read
    std::vector<ProjectVersion> versions;  // oldest first
    std::vector<std::string> skipped;      // folders that were not readable versions, in words
    std::int64_t storeBytes{0};            // every kept sound, counted once
};

/** A song rebuilt from a version, ready for RestoreVersionCommand to commit. */
struct RestorePreparation {
    bool ok{false};
    bool cancelled{false};
    std::string error;
    ProjectVersion version;
    ProjectState restored;
    std::vector<std::string> broughtBack;   // references whose sound was copied back
    std::vector<std::string> unavailable;   // one sentence per sound that could not be restored
    // F49 s2: instruments and plugins the version's song uses that are not on this
    // computer. Not sounds the version could have kept, so said separately.
    std::vector<std::string> missingProcessing;
};

/**
 * F49 s2: how a version's kept sounds are made reachable. ONE routine does all three,
 * so restoring, listening and the check before a restore can never disagree about
 * which sound is damaged or which file merely shares a name (Rule 21).
 *   BringBackIntoSong  copy into the song's audio folder under a free name (a restore)
 *   AuditionCopy       copy into <store>/.audition/media for the renderer (listening;
 *                      the song's own folders are not written)
 *   CheckOnly          copy nothing; report what a restore would bring back or miss
 */
enum class SoundPlacement { BringBackIntoSong, AuditionCopy, CheckOnly };

/** The sentences every surface uses for a sound or processing a version cannot supply (Rule 21). */
std::string soundMissingWhenSavedSentence(const std::string& reference);
std::string keptSoundDamagedSentence(const std::string& reference);
std::string missingInstrumentSentence(const std::string& trackName, const std::string& sfzPath);
std::string missingPluginSentence(const std::string& where, const std::string& pluginName, const std::string& pluginPath);

/** Listening copies and rendered previews. Normally "<store>/.audition"; on a
    long Windows path deterministic system-temp scratch is used. Never a version. */
juce::File versionAuditionFolder(const juce::File& storeFolder);

/** "<song folder>/<song file name>.versions", or an empty File for an unsaved song. */
juce::File versionStoreFolder(const ProjectState& project);

/** The sentence every surface uses when a song has never been saved (Rule 21). */
std::string versionsNeedSavedSongSentence();

/** True for "v" followed by 4 to 6 digits. Everything else is refused before any path is formed. */
bool isValidVersionId(const std::string& id);

/**
 * Trims and checks a label or note. Returns "" when acceptable, otherwise the refusal.
 * @param value      edited in place: surrounding whitespace removed
 * @param required   a label is required, a note is not
 */
std::string validateVersionText(std::string& value, size_t maxChars, bool required, const char* what);

/**
 * The song as a version records it: the ordinary serializer, with selection,
 * playhead and play state left out, because where the cursor sat is not part
 * of the music a person approved.
 */
std::string versionSnapshotJson(const ProjectState& project);

/**
 * Message thread, cheap: validates, serializes and lists the sounds to keep.
 * Does not read any audio file.
 */
VersionPlan planVersion(const ProjectState& project, std::string label, std::string note,
                        const std::string& origin = "named");

/**
 * Worker thread: hashes and copies the plan's sounds, writes the version, and
 * makes it visible in one rename. A cancel or failure leaves the store as it was.
 */
VersionWriteResult writeVersion(const VersionPlan& plan,
                                const std::function<bool()>& isCancelled,
                                const std::function<void(float)>& onProgress);

/** Reads each version's small version.json. Never opens a sound or recurses into media/. */
VersionListResult listVersions(const juce::File& storeFolder);

/** Finds one version by id. Returns false with a sentence naming the id when absent. */
bool findVersion(const juce::File& storeFolder, const std::string& id,
                 ProjectVersion& out, std::string& error);

/** Changes a version's label (and note). Refused while the store is busy. */
bool renameVersion(const juce::File& storeFolder, const std::string& id,
                   std::string label, std::string note, std::string& error);

/**
 * Removes a version, then removes every kept sound no remaining version names.
 * The song's own audio folder is never touched: the store holds copies only.
 * @param outFreedBytes  bytes released from the store
 */
bool deleteVersion(const juce::File& storeFolder, const std::string& id,
                   std::int64_t& outFreedBytes, std::string& error);

/**
 * Worker thread: rebuilds the song a version recorded, on top of `current`.
 * Keeps the current song's file path, identity, loop, punch, click and count-in
 * settings; raises every id counter to the larger of the two so no id is ever
 * minted twice. A kept sound whose file at the old path differs (or is gone) is
 * copied back into the song's audio folder under a name that is free; a kept
 * sound that fails its hash in the store is named as unavailable and its
 * reference is left alone -- never pointed at a look-alike.
 */
RestorePreparation prepareRestore(const ProjectState& current, const std::string& versionId,
                                  const std::function<bool()>& isCancelled);

/**
 * Worker thread, F49 s2: the song a version recorded, rebuilt on top of `current`
 * exactly as prepareRestore does, with its sounds placed as `placement` says.
 * prepareRestore is this with BringBackIntoSong.
 */
RestorePreparation prepareVersionSong(const ProjectState& current, const std::string& versionId,
                                      SoundPlacement placement, const std::function<bool()>& isCancelled);

/**
 * F49 s2: copies a whole version store to `toStore` (for Archive). Skips staging,
 * deleting and .audition folders. Every kept sound is verified by hash after copying,
 * so an archive never carries a version whose sound silently changed on the way.
 * Refused, with a sentence, while a version is being saved or restored.
 * @param outVersionCount  versions copied
 */
bool copyVersionStore(const juce::File& fromStore, const juce::File& toStore, int& outVersionCount, std::string& error);

/** One sentence describing a version for a status bar or an agent. */
std::string describeVersion(const ProjectVersion& version);

/** The version as JSON, for the agent. */
juce::var versionToVar(const ProjectVersion& version);

} // namespace MusiqueBox
