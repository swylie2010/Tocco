/*
==============================================================================
    VersionReview.h -- F49 stage 2: comparing and listening to versions without
    touching the song.

    TWO QUESTIONS A PERSON ASKS BEFORE RESTORING.
      "What is different?"   compareVersionSides: every difference between two
                             sides, where a side is a version id or "current"
                             (the song as it is now), plus what a version side
                             cannot supply (damaged sounds, missing instruments,
                             missing plugins). The restore window asks exactly
                             this, from "current" to the version, so what it
                             shows is what the restore will do.
      "What does it sound like?"
                             renderVersionAudition: renders one side through the
                             same offline renderer an export uses, over one range
                             in beats, writes it to <store>/.audition/<side>.wav
                             and measures it. The live song and the audio engine
                             are never given the version: an audition is a
                             separate ProjectState rendered on a worker.

    ONE PATH (Rule 21). The menu and the agent both run these through
    CompareVersionsCommand and AuditionVersionCommand (VersionCommands.h); the
    sentences come from here and from ProjectVersions.h, nowhere else.

    THREADING. Both functions do file work and rendering: worker thread only.
    They take `current` BY VALUE snapshot (the caller copies it on the message
    thread) and never touch the live song.
==============================================================================
*/
#pragma once

#include <engine/AuditionFile.h>
#include <state/ProjectVersions.h>
#include <state/VersionCompare.h>

#include <juce_audio_basics/juce_audio_basics.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace MusiqueBox {

/** The side name that means "the song as it is now". */
inline constexpr const char* kCurrentSongSide = "current";

/** "" when `side` is "current" or a well-formed version id, otherwise the refusal. */
std::string validateVersionSide(const std::string& side);

/** "the song as it is now", or "'Vocal I like' (v0001)". */
std::string sideLabel(const std::string& side, const ProjectVersion& version);

struct VersionComparisonResult {
    bool ok{false};
    std::string error;
    SongComparison comparison;
};

/** Worker thread. Every difference from `fromSide` to `toSide`, with the version sides' warnings. */
VersionComparisonResult compareVersionSides(const ProjectState& current, const std::string& fromSide,
                                            const std::string& toSide, const std::function<bool()>& isCancelled);

/** Longest stretch an audition renders, so a long song cannot fill memory: two minutes. */
inline constexpr double kAuditionMaxSeconds = 120.0;

struct AuditionRequest {
    std::string side{kCurrentSongSide};
    double startBeat{0.0};
    double endBeat{0.0};        // <= startBeat: the cycle bracket if it is on, otherwise the whole song
    int sampleRate{44100};
    bool keepBuffer{false};     // the GUI plays the buffer; the agent only needs the file and the numbers
};

struct AuditionResult {
    // R30 s2 (A30-05): what the audition FILE holds, measured from the decoded file (hash, rate, frames, exact
    // peak). `peak`/`rms` below are the RAW render-stage figures, before any protective gain, kept as they were.
    AuditionFileMeasure fileInfo;
    // The gain the render was scaled by BEFORE the file was written (and before `buffer` is played, so what is
    // played is what is written): 1.0 unless the render exceeded full scale. It is a protective level change and
    // is always told in `sentence`; it is never used to level-match two auditions.
    double gain{1.0};
    bool ok{false};
    bool cancelled{false};
    std::string error;
    std::string side;
    std::string label;              // what is playing, in words
    std::string sentence;           // "Playing 'Vocal I like' (v0001), bar 1 to bar 9 (16.0 s)."
    std::string filePath;
    double startBeat{0.0};
    double endBeat{0.0};
    double seconds{0.0};
    float peak{0.0f};
    float rms{0.0f};
    int sampleRate{44100};
    std::vector<std::string> unavailable;  // sounds and processing this side could not supply
    std::shared_ptr<juce::AudioBuffer<float>> buffer;  // only when keepBuffer
};

/**
 * The range both sides of an audition use: the cycle bracket when it is on;
 * otherwise from the start to the end of whichever song is longer, so a version
 * and the song now are heard over the same beats. Capped at kAuditionMaxSeconds.
 */
void resolveAuditionRange(const ProjectState& current, const ProjectState& side, AuditionRequest& request);

/** Worker thread. Renders one side and writes <store>/.audition/<side>.wav. */
AuditionResult renderVersionAudition(const ProjectState& current, AuditionRequest request,
                                     const std::function<bool()>& isCancelled,
                                     const std::function<void(float)>& onProgress);

/** The audition as JSON for the agent (everything but the buffer). */
juce::var auditionResultToVar(const AuditionResult& result);

} // namespace MusiqueBox
