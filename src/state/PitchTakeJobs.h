/** F62 shared invited analysis and pitch-render requests. Only acceptance mutates the song. */
#pragma once
#include <functional>
#include <string>
namespace MusiqueBox {
struct ProjectState; class UndoStack; struct Job; struct PitchProfile;
struct PitchTakeOptions {
    std::string regionId, takeId, material{"monophonic"}, tuning, profileJson, expectedSourceHash;
    double strength{80}, transpose{0}, startSeconds{0}, endSeconds{-1}, targetHz{0};
    int selectedNote{-1};
    bool fromOriginal{true}, quantizeToKey{false};
};
/** Queue bounded immutable work; failure fills error and changes no musical state. */
std::string enqueuePitchTake(ProjectState&, UndoStack&, const PitchTakeOptions&, std::string& error);
/** An analysis query never dirties the song. Its result includes source SHA and confidence. */
std::string enqueuePitchAnalysis(const ProjectState&, const std::string& region, const std::string& take,
    std::function<void(const Job&)> completion, std::string& error);
/** Hearing H4: how a take was sung (phrases, level, breaks, long notes, entries against the beat).
 *  Read-only job; its result is plain text. */
std::string enqueueDeliveryReading(const ProjectState&, const std::string& region, const std::string& take,
    std::function<void(const Job&)> completion, std::string& error, bool allBreaks = false);
/** Hearing H5b: the musical ideas Tocco can see in a take's notes (state/IdeaSpotting.h), by moment.
 *  Read-only job; its result is plain text. */
std::string enqueueIdeaSpotting(const ProjectState&, const std::string& region, const std::string& take,
    std::function<void(const Job&)> completion, std::string& error);
/** Hearing H5d: measured checks of a part (MIDI region) against a vocal (audio region) and the sheet's turns
 *  (state/FitChecks.h). Read-only job; its result is plain text. */
std::string enqueueFitCheck(const ProjectState&, const std::string& vocalRegion, const std::string& partRegion,
    std::function<void(const Job&)> completion, std::string& error);
/** R38 N41: measure a recording's tempo from its sound (engine/RecordingTempo.h). Read-only job; its
 *  result is a short JSON object: known, bpm, first_beat_sec, steady, other_bpm, per_minute, sentence. */
std::string enqueueTempoMeasurement(const ProjectState&, const std::string& region,
    std::function<void(const Job&)> completion, std::string& error);
/** R38: the song card (engine/SongCard.h): tempo, key, range, rests, levels, big moments of a recorded vocal
 *  in about 1.5 KB of text. Read-only job. */
std::string enqueueSongCard(const ProjectState&, const std::string& region,
    std::function<void(const Job&)> completion, std::string& error);
/** Apply the same target-key mapping in the editor and invited render service. */
std::string quantizePitchProfileToKey(PitchProfile&, const ProjectState&);
}
