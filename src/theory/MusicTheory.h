/**
 * MusicTheory provides core helper functions for note name parsing,
 * scale intervals check, pitch snapping, and chord progression detection.
 */
#pragma once
#include <string>
#include <vector>
#include <algorithm>
#include <cmath>
#include <map>
#include <state/StateModels.h>

namespace MusiqueBox {

inline int noteNameToPitchClass(const std::string& name) {
    std::string s = name;
    if (s.empty()) return 0;
    
    auto uppercase = [](std::string str) {
        for (auto& c : str) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return str;
    };
    s = uppercase(s);
    
    if (s == "C") return 0;
    if (s == "C#" || s == "DB") return 1;
    if (s == "D") return 2;
    if (s == "D#" || s == "EB") return 3;
    if (s == "E") return 4;
    if (s == "F") return 5;
    if (s == "F#" || s == "GB") return 6;
    if (s == "G") return 7;
    if (s == "G#" || s == "AB") return 8;
    if (s == "A") return 9;
    if (s == "A#" || s == "BB") return 10;
    if (s == "B") return 11;
    return 0;
}

inline std::vector<int> getScaleIntervals(const std::string& scaleName) {
    std::string s = scaleName;
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    
    if (s == "major" || s == "ionian") return {0, 2, 4, 5, 7, 9, 11};
    if (s == "minor" || s == "natural_minor" || s == "aeolian") return {0, 2, 3, 5, 7, 8, 10};
    if (s == "harmonic_minor") return {0, 2, 3, 5, 7, 8, 11};
    if (s == "melodic_minor") return {0, 2, 3, 5, 7, 9, 11};
    if (s == "dorian") return {0, 2, 3, 5, 7, 9, 10};
    if (s == "phrygian") return {0, 1, 3, 5, 7, 8, 10};
    if (s == "lydian") return {0, 2, 4, 6, 7, 9, 11};
    if (s == "mixolydian") return {0, 2, 4, 5, 7, 9, 10};
    if (s == "locrian") return {0, 1, 3, 5, 6, 8, 10};
    if (s == "pentatonic_major") return {0, 2, 4, 7, 9};
    if (s == "pentatonic_minor") return {0, 3, 5, 7, 10};
    if (s == "chromatic") return {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    
    return {0, 2, 4, 5, 7, 9, 11};
}

inline bool isPitchInScale(int pitch, const std::string& keyRoot, const std::string& scaleName) {
    int rootPC = noteNameToPitchClass(keyRoot);
    std::vector<int> intervals = getScaleIntervals(scaleName);
    int pitchPC = (pitch - rootPC) % 12;
    if (pitchPC < 0) pitchPC += 12;
    return std::find(intervals.begin(), intervals.end(), pitchPC) != intervals.end();
}

inline int snapPitchToScale(int pitch, const std::string& keyRoot, const std::string& scaleName) {
    int rootPC = noteNameToPitchClass(keyRoot);
    std::vector<int> intervals = getScaleIntervals(scaleName);
    if (intervals.empty()) return pitch;
    
    int octave = (pitch - rootPC) / 12;
    if (pitch - rootPC < 0 && (pitch - rootPC) % 12 != 0) {
        octave -= 1;
    }
    
    int bestPitch = pitch;
    int minDiff = 1000;
    
    for (int oct : {octave - 1, octave, octave + 1}) {
        for (int iv : intervals) {
            int candidate = rootPC + oct * 12 + iv;
            int diff = std::abs(pitch - candidate);
            if (diff < minDiff) {
                minDiff = diff;
                bestPitch = candidate;
            }
        }
    }
    return std::clamp(bestPitch, 0, 127);
}

inline std::string pitchClassToNoteName(int pc) {
    static const std::string names[] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    return names[pc % 12];
}

inline std::vector<int> getUniquePitchClasses(const std::vector<int>& pitches) {
    std::vector<int> pcs;
    for (int p : pitches) {
        int pc = p % 12;
        if (pc < 0) pc += 12;
        if (std::find(pcs.begin(), pcs.end(), pc) == pcs.end()) {
            pcs.push_back(pc);
        }
    }
    return pcs;
}

inline std::string detectChord(const std::vector<int>& pitches) {
    std::vector<int> pcs = getUniquePitchClasses(pitches);
    if (pcs.size() < 3) return "";
    
    struct KnownChord {
        std::vector<int> intervals;
        std::string shortName;
    };
    
    static const KnownChord knownChords[] = {
        {{0, 4, 7}, ""},          // Major Triad
        {{0, 3, 7}, "m"},         // Minor Triad
        {{0, 3, 6}, "dim"},       // Diminished Triad
        {{0, 4, 8}, "aug"},       // Augmented Triad
        {{0, 4, 7, 10}, "7"},     // Dominant 7th
        {{0, 4, 7, 11}, "maj7"},   // Major 7th
        {{0, 3, 7, 10}, "m7"},    // Minor 7th
        {{0, 3, 6, 10}, "m7b5"},  // Half-diminished 7th
        {{0, 3, 6, 9}, "dim7"},   // Diminished 7th
        {{0, 5, 7}, "sus4"}       // Suspended 4th
    };
    
    for (int root : pcs) {
        std::vector<int> offsets;
        for (int p : pcs) {
            offsets.push_back((p - root + 12) % 12);
        }
        std::sort(offsets.begin(), offsets.end());
        
        for (const auto& kc : knownChords) {
            if (offsets == kc.intervals) {
                return pitchClassToNoteName(root) + kc.shortName;
            }
        }
    }
    return "";
}

inline std::string getRegionChordProgression(const Region& r) {
    if (r.type != RegionType::Midi || r.midiNotes.empty()) return "";
    
    std::map<int, std::vector<int>> beatGroups;
    for (const auto& note : r.midiNotes) {
        int groupKey = static_cast<int>(std::round(note.startBeat * 20.0));
        beatGroups[groupKey].push_back(note.pitch);
    }
    
    std::vector<std::string> chords;
    for (const auto& pair : beatGroups) {
        std::string chord = detectChord(pair.second);
        if (!chord.empty()) {
            if (chords.empty() || chords.back() != chord) {
                chords.push_back(chord);
            }
        }
    }
    
    if (chords.empty()) return "";
    
    std::string progression = chords[0];
    for (size_t i = 1; i < chords.size(); ++i) {
        if (i < 4) {
            progression += " - " + chords[i];
        } else {
            progression += " ...";
            break;
        }
    }
    return progression;
}

} // namespace MusiqueBox
