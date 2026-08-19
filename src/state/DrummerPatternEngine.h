/**
 * DrummerPatternEngine.h
 * Procedural drum pattern generator for MusiqueBox Drummer Tracks.
 * 
 * Generates Kick, Snare, Hi-Hat, and Cymbal MIDI note sequences based on style,
 * intensity, and complexity vectors. Keeps all functions under 25 lines.
 */
#pragma once
#include <vector>
#include <string>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <state/StateModels.h>

#include <theory/EuclideanRhythm.h>

namespace MusiqueBox {

class DrummerPatternEngine {
public:
    static void addNote(std::vector<MidiNote>& notes, int pitch, double start, double len, float vel, int& nextNoteId) {
        MidiNote note;
        note.id = "n_" + std::to_string(nextNoteId++);
        note.pitch = pitch;
        note.startBeat = start;
        note.lengthBeats = len;
        note.velocity = vel;
        notes.push_back(note);
    }

    static void generateFill(std::vector<MidiNote>& notes, double start, int& nextNoteId) {
        addNote(notes, 36, start, 0.25, 0.9f, nextNoteId);
        addNote(notes, 38, start + 1.0, 0.25, 0.85f, nextNoteId);
        addNote(notes, 42, start, 0.2, 0.7f, nextNoteId);
        addNote(notes, 42, start + 1.0, 0.2, 0.7f, nextNoteId);
        for (double t = start + 2.0; t < start + 4.0; t += 0.25) {
            addNote(notes, 38, t, 0.15, 0.7f + 0.15f * (float)(t - start - 2.0), nextNoteId);
        }
    }

    static void generateRockBar(std::vector<MidiNote>& notes, double start, float intensity, float complexity, float velVar, int barIdx, int& nextNoteId) {
        for (int b = 0; b < 4; ++b) {
            double beat = start + b;
            if (b == 0 || b == 2) {
                addNote(notes, 36, beat, 0.25, 0.9f + velVar, nextNoteId);
            }
            if (b == 1 || b == 3) {
                addNote(notes, 38, beat, 0.25, 0.85f + velVar, nextNoteId);
            }
            addNote(notes, 42, beat, 0.2, 0.7f, nextNoteId);
            addNote(notes, 42, beat + 0.5, 0.2, 0.6f, nextNoteId);
            if (intensity > 0.6f && b == 2) {
                addNote(notes, 36, beat + 0.5, 0.25, 0.8f, nextNoteId);
            }
        }
        if (barIdx % 2 == 1 && complexity > 0.4f) {
            addNote(notes, 36, start + 1.5, 0.25, 0.75f, nextNoteId);
        }
        if (complexity > 0.6f && barIdx == 0) {
            addNote(notes, 49, start, 0.5, 0.95f, nextNoteId);
        }
    }

    static void generatePopBar(std::vector<MidiNote>& notes, double start, float intensity, float complexity, float velVar, int& nextNoteId) {
        for (int b = 0; b < 4; ++b) {
            double beat = start + b;
            addNote(notes, 36, beat, 0.25, 0.9f + velVar, nextNoteId);
            if (b == 1 || b == 3) {
                addNote(notes, 38, beat, 0.25, 0.85f + velVar, nextNoteId);
            }
            addNote(notes, 42, beat + 0.25, 0.2, 0.6f, nextNoteId);
            addNote(notes, 42, beat + 0.75, 0.2, 0.6f, nextNoteId);
            if (intensity > 0.5f) {
                addNote(notes, 42, beat + 0.5, 0.2, 0.7f, nextNoteId);
            }
        }
    }

    static void generateElectronicBar(std::vector<MidiNote>& notes, double start, float intensity, float complexity, float velVar, int& nextNoteId) {
        for (int b = 0; b < 4; ++b) {
            double beat = start + b;
            if (b == 0 || (intensity > 0.7f && b == 2)) {
                addNote(notes, 36, beat, 0.25, 0.95f + velVar, nextNoteId);
            }
            if (b == 1 || b == 3) {
                addNote(notes, 38, beat, 0.25, 0.85f + velVar, nextNoteId);
            }
            addNote(notes, 46, beat + 0.5, 0.25, 0.75f, nextNoteId);
            if (complexity > 0.5f) {
                addNote(notes, 42, beat + 0.25, 0.15, 0.5f, nextNoteId);
                addNote(notes, 42, beat + 0.75, 0.15, 0.5f, nextNoteId);
            }
        }
    }

    static void generateJazzBar(std::vector<MidiNote>& notes, double start, float intensity, float complexity, float velVar, int& nextNoteId) {
        for (int b = 0; b < 4; ++b) {
            double beat = start + b;
            addNote(notes, 42, beat, 0.25, 0.75f + velVar, nextNoteId);
            addNote(notes, 42, beat + 0.67, 0.2, 0.6f + velVar, nextNoteId);
            if (b == 0 || b == 2) {
                addNote(notes, 36, beat, 0.2, 0.4f, nextNoteId);
            }
            if (intensity > 0.5f && (b == 1 || b == 3)) {
                addNote(notes, 38, beat + 0.33, 0.2, 0.5f, nextNoteId);
            }
        }
    }

    static void generateEuclideanBar(std::vector<MidiNote>& notes, double start, float intensity, float complexity, float velVar, int& nextNoteId) {
        int kKick = intensity > 0.6f ? 5 : (intensity > 0.3f ? 3 : 2);
        auto kickPattern = generateEuclideanRhythm(kKick, 8, 0);
        auto hatPattern = generateEuclideanRhythm(5, 8, 0);
        auto snarePattern = generateEuclideanRhythm(2, 8, 2);

        for (int i = 0; i < 8; ++i) {
            double beat = start + i * 0.5;
            if (kickPattern[i]) {
                addNote(notes, 36, beat, 0.25, 0.9f + velVar, nextNoteId);
            }
            if (snarePattern[i]) {
                addNote(notes, 38, beat, 0.25, 0.85f + velVar, nextNoteId);
            }
            if (hatPattern[i]) {
                addNote(notes, 42, beat, 0.2, 0.7f, nextNoteId);
            }
        }
    }

    struct DrummerStyleInfo {
        std::string id;
        std::string displayName;
    };

    static std::vector<DrummerStyleInfo> getAvailableStyles() {
        return {
            { "rock", "Rock" },
            { "pop", "Pop" },
            { "electronic", "Electronic" },
            { "jazz", "Jazz" },
            { "euclidean", "Euclidean" }
        };
    }

    static void generateBar(std::vector<MidiNote>& notes, const std::string& style, int barIdx, bool isFill, float intensity, float complexity, int& nextNoteId) {
        double startBeat = barIdx * 4.0;
        if (isFill) {
            generateFill(notes, startBeat, nextNoteId);
        } else {
            float velVar = (barIdx % 2 == 0) ? 0.05f : -0.05f;
            if (style == "pop") {
                generatePopBar(notes, startBeat, intensity, complexity, velVar, nextNoteId);
            } else if (style == "electronic" || style == "edm") {
                generateElectronicBar(notes, startBeat, intensity, complexity, velVar, nextNoteId);
            } else if (style == "jazz") {
                generateJazzBar(notes, startBeat, intensity, complexity, velVar, nextNoteId);
            } else if (style == "euclidean") {
                generateEuclideanBar(notes, startBeat, intensity, complexity, velVar, nextNoteId);
            } else {
                generateRockBar(notes, startBeat, intensity, complexity, velVar, barIdx, nextNoteId);
            }
        }
    }

    static std::vector<MidiNote> generate(const std::string& style, float intensity, float complexity, double lengthBeats, int& nextNoteIdStart, bool forceFill = false) {
        std::vector<MidiNote> notes;
        std::string s = style;
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
        
        int totalBars = static_cast<int>(std::ceil(lengthBeats / 4.0));
        for (int barIdx = 0; barIdx < totalBars; ++barIdx) {
            bool isFill = forceFill || (barIdx > 0 && (barIdx + 1) % 4 == 0);
            generateBar(notes, s, barIdx, isFill, intensity, complexity, nextNoteIdStart);
        }
        return notes;
    }
};

} // namespace MusiqueBox
