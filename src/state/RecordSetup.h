/**
 * RecordSetup -- one description of "what will happen if I press Record now",
 * for the Recording Setup window and the agent's `get_record_setup` (F57 s1).
 *
 * HOW IT FITS: the caller gathers the facts only it can see -- which audio
 * device is open, how many inputs are on, how loud each input is right now --
 * into RecordDeviceFacts. describeRecordSetup() combines them with the song
 * (armed tracks, their inputs, monitoring, count-in, meter) and returns plain
 * data. The window draws it; the agent serialises it. Neither computes any of
 * it itself, so the two can never disagree (Rule 21, CONVENTIONS §8).
 *
 * It also owns countInBeatsBefore(): the ONE answer to "how long is the
 * count-in", used by ToggleRecordingCommand to roll the transport back and by
 * this description to say so. Before F57 the command used the song's opening
 * meter while the click followed the meter at the playhead, so a count-in into
 * a 3/4 section of a 4/4 song lasted four beats under a three-beat click.
 *
 * Pure functions: no engine, no device, no files, no side effects.
 */
#pragma once
#include <state/RecordReadiness.h>
#include <state/StateModels.h>
#include <state/TempoMap.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace MusiqueBox {

/** What only the running app can know about the sound card. */
struct RecordDeviceFacts {
    bool deviceOpen{false};
    std::string inputDeviceName;    // e.g. "Microphone Array (Realtek(R) Audio)"
    std::string outputDeviceName;   // e.g. "Speakers (Realtek(R) Audio)"
    int inputCount{0};              // inputs currently turned on
    double sampleRate{0.0};
    int blockSize{0};
    std::vector<float> inputPeaks;  // recent level of each input, 0..1
};

/** One track Record could capture, as a musician would read it. */
struct RecordSetupTrack {
    std::string trackId;
    std::string trackName;
    bool isAudio{false};
    bool armed{false};
    bool monitored{false};          // audio only: input heard through the output
    std::string inputLabel;         // "input 1", "inputs 3 + 4 (stereo)", "MIDI (all devices, any channel)"
    int inputWidth{1};              // audio: 1 mono, 2 stereo pair
    int midiChannel{0};             // MIDI: 0 any, 1-16
    float level{-1.0f};             // audio only: 0..1; -1 = not measurable
    std::string activity;           // "signal", "quiet", "input missing", or "" (MIDI)
};

struct RecordSetup {
    RecordDeviceFacts device;
    std::vector<RecordSetupTrack> tracks;   // every track that can record, song order
    std::string refusal;                    // why Record would refuse, or ""
    std::string feedbackWarning;            // only when the route warrants it
    std::string startPlan;                  // count-in, click and where the take begins
};

/** Below this an input is "quiet": -50 dBFS, under a room's hum but over
    digital silence, so an unplugged input never reads as a singer. */
constexpr float kInputSignalFloor = 0.00316f;

/** Beats in one bar of the meter in force at `beat`. Before the song's first
    beat (a count-in from bar 1) that is the song's opening meter. */
inline double beatsPerBarAt(const ProjectState& project, double beat) {
    const auto ts = project.timeSignatureMap.valueAtBeat(
        beat, project.timeSignatureNumerator, project.timeSignatureDenominator);
    return beatsPerBarFor(ts.numerator, ts.denominator);
}

/** How many beats of count-in come before `rollStartBeat` (where the transport
    would otherwise start rolling). 0 when count-in is off.

    The count-in PLAYS the bars before the start -- the transport really rolls
    through them and the metronome clicks them in the meter written there. So
    each counted bar is as long as a bar of the meter just before where it
    ends, walking back one bar at a time. Shared by the Record command and the
    description so both say the same length. */
inline double countInBeatsBefore(const ProjectState& project, double rollStartBeat) {
    if (!project.countInEnabled || project.countInBars <= 0) return 0.0;
    double cursor = rollStartBeat;
    for (int bar = 0; bar < project.countInBars; ++bar) {
        cursor -= beatsPerBarAt(project, cursor - 1e-6);
    }
    return rollStartBeat - cursor;
}

/** Lower-case copy, for matching device names without caring how they are cased. */
inline std::string lowerCopy(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

inline bool nameHasAny(const std::string& lowered, std::initializer_list<const char*> words) {
    for (const char* w : words) if (lowered.find(w) != std::string::npos) return true;
    return false;
}

/** True when the device names say: a microphone built into the computer, and
    sound coming out of open speakers. That pair is the one that howls when
    the input is played back through the output. Headphones, a headset, an
    audio interface or names that say nothing -> false. It reads NAMES, so it
    can miss a risk; it never refuses a recording. */
inline bool routeRisksFeedback(const std::string& inputName, const std::string& outputName) {
    const std::string in = lowerCopy(inputName), out = lowerCopy(outputName);
    const bool builtInMic = nameHasAny(in, {"microphone array", "mic array", "internal mic",
                                            "built-in mic", "builtin mic", "integrated mic"});
    const bool openSpeakers = nameHasAny(out, {"speaker"})
                              && !nameHasAny(out, {"headphone", "headset", "earphone", "earbud"});
    return builtInMic && openSpeakers;
}

/** "input 1", "inputs 3 + 4 (stereo)", "default input", or "MIDI (...)". */
inline std::string recordSetupInputLabel(const Track& track) {
    if (track.type != TrackType::Audio) {
        const std::string device = track.inputDeviceId.empty() && track.inputChannel < 0 ? "all devices" : "one device";
        const std::string channel = track.midiChannel > 0 ? "channel " + std::to_string(track.midiChannel) : "any channel";
        return "MIDI (" + device + ", " + channel + ")";
    }
    const int first = track.inputChannel < 0 ? 0 : track.inputChannel;
    if (track.inputChannelCount == 2) {
        return "inputs " + std::to_string(first + 1) + " + " + std::to_string(first + 2) + " (stereo)";
    }
    return recordInputLabel(track);
}

/** Level and activity word for an audio track's input(s). Reads the louder
    channel of a stereo pair. "input missing" when the device lacks it. */
inline void measureTrackInput(const Track& track, const RecordDeviceFacts& device, RecordSetupTrack& row) {
    const int first = track.inputChannel < 0 ? 0 : track.inputChannel;
    const int last = first + (track.inputChannelCount == 2 ? 1 : 0);
    if (!device.deviceOpen || last >= device.inputCount) {
        row.activity = "input missing";
        return;
    }
    float level = 0.0f;
    for (int ch = first; ch <= last; ++ch) {
        if (ch < static_cast<int>(device.inputPeaks.size())) level = std::max(level, device.inputPeaks[static_cast<size_t>(ch)]);
    }
    row.level = level;
    row.activity = level >= kInputSignalFloor ? "signal" : "quiet";
}

/** One row per track that can record (audio, MIDI, drummer); buses are skipped. */
inline std::vector<RecordSetupTrack> recordSetupTracks(const ProjectState& project, const RecordDeviceFacts& device) {
    std::vector<RecordSetupTrack> rows;
    for (const auto& track : project.tracks) {
        if (track.type == TrackType::Bus) continue;
        RecordSetupTrack row;
        row.trackId = track.id;
        row.trackName = track.name.empty() ? track.id : track.name;
        row.isAudio = track.type == TrackType::Audio;
        row.armed = track.isArmed;
        row.monitored = row.isAudio && track.monitorInput;
        row.inputLabel = recordSetupInputLabel(track);
        row.inputWidth = track.inputChannelCount == 2 ? 2 : 1;
        row.midiChannel = track.midiChannel;
        if (row.isAudio) measureTrackInput(track, device, row);
        rows.push_back(row);
    }
    return rows;
}

/** The feedback sentence, or "" -- only for armed, monitored audio tracks on a
    route that can howl. Names the tracks and both devices so it is actionable. */
inline std::string recordFeedbackWarning(const std::vector<RecordSetupTrack>& rows, const RecordDeviceFacts& device) {
    if (!routeRisksFeedback(device.inputDeviceName, device.outputDeviceName)) return {};
    std::string names;
    for (const auto& r : rows) {
        if (!r.isAudio || !r.armed || !r.monitored) continue;
        names += (names.empty() ? "" : ", ") + r.trackName;
    }
    if (names.empty()) return {};
    return "Feedback risk: " + names + " is monitored through " + device.outputDeviceName
         + " while recording from " + device.inputDeviceName
         + ". Open speakers can feed back into the built-in microphone and howl. "
           "Use headphones, or turn monitoring off for " + names + ".";
}

/** "Bar 3, beat 1" for a beat, read through every meter change. */
inline std::string barBeatText(const ProjectState& project, double beat) {
    const auto pos = project.timeSignatureMap.barAtBeat(
        beat, project.timeSignatureNumerator, project.timeSignatureDenominator);
    const double beatNumber = pos.beatInBar + 1.0;
    const bool whole = std::abs(beatNumber - std::round(beatNumber)) < 1e-6;
    char buf[32];
    std::snprintf(buf, sizeof(buf), whole ? "%.0f" : "%.2f", beatNumber);
    return "bar " + std::to_string(pos.bar) + ", beat " + buf;
}

/** Where the take starts and what is heard first, in one sentence. `startBeat`
    is where recording would begin (playhead, or punch-in when punch is on). */
inline std::string recordStartPlan(const ProjectState& project, double startBeat) {
    const bool punch = project.punchEnabled && project.punchOutBeat > project.punchInBeat;
    const double recordAt = punch ? project.punchInBeat : startBeat;
    const double rollFrom = punch ? std::max(0.0, recordAt - std::max(0.0, project.preRollBeats)) : recordAt;
    std::string plan = "Recording starts at " + barBeatText(project, recordAt) + ".";
    const double countIn = countInBeatsBefore(project, rollFrom);
    if (countIn > 0.0) {
        const auto ts = project.timeSignatureMap.valueAtBeat(rollFrom - 1e-6, project.timeSignatureNumerator, project.timeSignatureDenominator);
        plan += " Count-in: " + std::to_string(project.countInBars) + (project.countInBars == 1 ? " bar" : " bars")
              + " of " + std::to_string(ts.numerator) + "/" + std::to_string(ts.denominator) + " first.";
    }
    if (punch && rollFrom < recordAt) plan += " Pre-roll plays from " + barBeatText(project, rollFrom) + " and is not recorded.";
    plan += project.metronomeEnabled ? " Metronome on." : " Metronome off.";
    return plan;
}

/** Everything above in one value. Inputs: song, device facts, playhead beat.
    Output: the description. Side effects: none. */
inline RecordSetup describeRecordSetup(const ProjectState& project, const RecordDeviceFacts& device, double playheadBeat) {
    RecordSetup setup;
    setup.device = device;
    setup.tracks = recordSetupTracks(project, device);
    setup.refusal = recordRefusalReason(project);
    setup.feedbackWarning = recordFeedbackWarning(setup.tracks, device);
    setup.startPlan = recordStartPlan(project, playheadBeat);
    return setup;
}

} // namespace MusiqueBox
