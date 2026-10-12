/*
==============================================================================
    F54 fixtures: the two small playable passages the spec asks for.

    1. conventionalSong(): 8 bars of 12-TET. "Keys" holds one 4-note chord per
       bar, C - Am - F - G twice. "Pulse" holds 4 bars of eighth notes on C2,
       accented (velocity 1.0) on beats 1 and 3 of every bar.
    2. ed3Song(): one sine-voiced line of 8 sustained notes that the tuning
       operation maps to 13 equal divisions of 3:1 from 220 Hz.

    Expected values in the tests are written by hand from these definitions.
    They never call the production solvers or the production tuning helper.
==============================================================================
*/
#pragma once
#include <state/StateModels.h>
#include <shadow/ShadowState.h>
#include <cmath>
#include <string>
#include <vector>

namespace F54Fixtures {
using namespace MusiqueBox;

/** Hand-annotated chords: bass first. Pitch classes C=0 ... B=11. */
struct ChordSpec { const char* name; std::vector<int> pitches; std::vector<int> pitchClasses; int bassPitchClass; };

inline const std::vector<ChordSpec>& progression() {
    static const std::vector<ChordSpec> chords = {
        {"C",  {48, 55, 60, 64}, {0, 4, 7}, 0},
        {"Am", {45, 52, 57, 60}, {0, 4, 9}, 9},
        {"F",  {41, 48, 53, 57}, {0, 5, 9}, 5},
        {"G",  {43, 50, 55, 59}, {2, 7, 11}, 7}};
    return chords;
}

inline Track keysTrack() {
    Track keys; keys.id = "trk_keys"; keys.name = "Keys";
    Region region; region.id = "keys_8bars"; region.name = "C Am F G x2"; region.startBeat = 0; region.lengthBeats = 32;
    for (int bar = 0; bar < 8; ++bar) {
        const auto& chord = progression()[static_cast<size_t>(bar % 4)];
        for (size_t v = 0; v < chord.pitches.size(); ++v)
            region.midiNotes.push_back({"k" + std::to_string(bar) + "_" + std::to_string(v), chord.pitches[v], bar * 4.0, 4.0, 0.7f});
    }
    keys.regions.push_back(region);
    return keys;
}

/** Accents: hand-annotated as every even beat (beats 1 and 3 of each 4/4 bar). */
inline bool isAccentBeat(double beat) { return std::fmod(beat, 2.0) == 0.0; }

inline Track pulseTrack() {
    Track pulse; pulse.id = "trk_pulse"; pulse.name = "Pulse";
    Region region; region.id = "pulse_4bars"; region.name = "Eighths"; region.startBeat = 0; region.lengthBeats = 16;
    for (int step = 0; step < 32; ++step) {
        const double beat = step * 0.5;
        region.midiNotes.push_back({"p" + std::to_string(step), 36, beat, 0.45, isAccentBeat(beat) ? 1.0f : 0.6f});
    }
    pulse.regions.push_back(region);
    return pulse;
}

/** A song as Tocco holds it after any save/load or Undo (e.g. regions carry their "Take 1"),
    so a test's "before" matches what Undo restores. */
inline ProjectState asLoaded(const ProjectState& built) {
    ProjectState loaded; std::string error;
    deserializeProject(serializeProject(built, 0.0, false), loaded, &error);
    return loaded;
}

inline ProjectState conventionalSong() {
    ProjectState song; song.projectId = "f54_conventional"; song.bpm = 100;
    song.tracks = {keysTrack(), pulseTrack()};
    song.nextNoteId = 1000;
    return asLoaded(song);
}

inline void selectRegion(ProjectState& song, const std::string& trackId, const std::string& regionId) {
    song.selection.clear();
    song.selection.selectedTrackIds = {trackId};
    song.selection.selectedRegionIds = {regionId};
}

/** 13-ED3: steps chosen by hand; each sounds 2 beats at 120 bpm (1 s), held 0.9 s. */
inline const std::vector<int>& ed3Degrees() {
    static const std::vector<int> degrees = {0, 2, 4, 6, 9, 11, 13, 9};
    return degrees;
}
inline constexpr double kEd3ReferenceHz = 220.0;

inline ProjectState ed3Song() {
    ProjectState song; song.projectId = "f54_ed3"; song.bpm = 120;
    Track line; line.id = "trk_ed3"; line.name = "13-ED3 line";
    line.synthWaveShape = 0; line.synthAttack = 0.004f; line.synthRelease = 0.02f; line.synthSustain = 0.8f;
    Region region; region.id = "ed3_line"; region.name = "Steps 0 2 4 6 9 11 13 9"; region.startBeat = 0; region.lengthBeats = 16;
    for (int i = 0; i < 8; ++i) region.midiNotes.push_back({"e" + std::to_string(i), 57, i * 2.0, 1.8, 0.7f});
    line.regions.push_back(region);
    song.tracks.push_back(line);
    song.nextNoteId = 1000;
    song = asLoaded(song);
    selectRegion(song, "trk_ed3", "ed3_line");
    return song;
}

/** Independent expectation: f(k) = f(0) x 3^(k/13). Deliberately NOT the production helper. */
inline double expectedEd3Hz(int degree) { return kEd3ReferenceHz * std::pow(3.0, degree / 13.0); }

} // namespace F54Fixtures
