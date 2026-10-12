/**
 * TakeRecovery -- finding and repairing audio takes that never finished
 * (F57 stage 3).
 *
 * WHY IT EXISTS: a WAV file says in its header how much sound it holds. Tocco
 * writes that header when a take STARTS (claiming nothing yet) and rewrites it
 * when Stop completes the take. If Tocco closes in between -- a crash, a power
 * cut, the process killed -- the samples are on disk but the header still says
 * "empty", so every program, Tocco included, reads silence. Before F57 nothing
 * looked for such a file and nothing offered it back.
 *
 * HOW IT FITS:
 *  - When recording starts, ToggleRecordingCommand writes a small MARKER beside
 *    each take file (`<take>.wav.recording.json`): which song, which track, where
 *    the take begins and how far latency moves it. AudioEngine::stopAudioRecording
 *    deletes the marker once the take is finished. A marker still there later
 *    therefore means exactly one thing: the take was still recording when Tocco
 *    closed.
 *  - When a song is open, findInterruptedTakes() lists those markers for it, with
 *    how much sound is really on disk. The window asks the person; the agent has
 *    the same list and the same actions.
 *  - Adding them writes a REPAIRED COPY (`<take>_recovered.wav`) whose header is
 *    rebuilt from the whole frames actually present. The original is never
 *    modified -- if the repair were wrong, the evidence is still there.
 *  - reconcileWavHeaderInPlace() is the other repair: a take whose disk refused a
 *    write mid-recording. There the disk may be FULL, so a copy may not fit; the
 *    file's own header is corrected in place (eight bytes, no new space needed).
 *
 * Pure file work: no engine, no song edits. Every function reports failure with
 * a sentence rather than throwing.
 */
#pragma once
#include <juce_core/juce_core.h>
#include <cstdint>
#include <string>
#include <vector>

namespace MusiqueBox {

/** What a WAV file's header says, and what is really on disk after it. */
struct WavLayout {
    bool ok{false};
    std::string problem;            // why ok is false, as a sentence
    int channels{0};
    double sampleRate{0.0};
    int bitsPerSample{0};
    int blockAlign{0};              // bytes per frame (all channels)
    int64_t dataOffset{0};          // where the first sample byte is
    int64_t headerDataBytes{0};     // what the header CLAIMS the sound is
    int64_t framesOnDisk{0};        // whole frames really present after dataOffset
    int64_t headerFrames() const { return blockAlign > 0 ? headerDataBytes / blockAlign : 0; }
};

/** Reads a WAV file's chunk layout without trusting its length fields. */
WavLayout scanWav(const juce::File& file);

/** Writes `dest` (must not exist) holding every whole frame of `source` that is
    on disk, with a header that says so. `source` is only read. Returns "" on
    success, else a sentence. */
std::string writeRepairedCopy(const juce::File& source, const juce::File& dest, int64_t* framesOut = nullptr);

/** Makes `file`'s header claim exactly the whole frames that are both claimed and
    on disk (the smaller of the two). Touches only the two size fields. Returns
    "" on success (including "already right"), else a sentence. */
std::string reconcileWavHeaderInPlace(const juce::File& file, int64_t* framesOut = nullptr);

/** Everything the recovery needs to put a take back where it was played. */
struct TakeMarker {
    std::string songFileName;       // e.g. "My Song.tocco" -- markers of other songs in the folder are not ours
    std::string trackId;
    std::string trackName;
    double firstPassStartBeat{0.0}; // where pass 1's first sample belongs (before latency)
    double laterPassStartBeat{0.0}; // where cycle passes 2+ begin (the cycle start, or the punch-in)
    double latencySeconds{0.0};     // device in + out + manual offset at the time
    std::string startedAt;          // ISO time, for the sentence only
};

/** `<take>.wav.recording.json` -- the marker for a take file. */
juce::File markerFileFor(const juce::File& takeFile);

/** Writes the marker. Returns "" or a sentence (recording is NOT refused for it:
    the caller notes the sentence; a missing marker only costs recovery). */
std::string writeTakeMarker(const juce::File& takeFile, const TakeMarker& marker);

/** Deletes the marker of a take that finished normally. Missing = fine. */
void removeTakeMarker(const juce::File& takeFile);

/** One take that was still recording when Tocco closed. */
struct InterruptedTake {
    juce::File markerFile;
    TakeMarker marker;
    struct Pass {
        juce::File file;
        int index{0};               // 0 = first pass
        int64_t frames{0};          // whole frames on disk
        double sampleRate{0.0};
        double seconds() const { return sampleRate > 0.0 ? static_cast<double>(frames) / sampleRate : 0.0; }
    };
    std::vector<Pass> passes;       // only passes with sound on disk
    std::string problem;            // set when nothing can be recovered, as a sentence
    double totalSeconds() const;
};

/** The interrupted takes in `recordedAudioDir` that belong to the song saved as
    `songFile`. Read-only. */
std::vector<InterruptedTake> findInterruptedTakes(const juce::File& recordedAudioDir, const juce::File& songFile);

/** What the person chose: renames the marker so the take is not offered again.
    The take files themselves are never deleted. */
enum class MarkerOutcome { Recovered, LeftOut };
std::string closeTakeMarker(const juce::File& markerFile, MarkerOutcome outcome);

/** "0:42" -- minutes and seconds, for sentences. */
std::string minutesSeconds(double seconds);

} // namespace MusiqueBox
