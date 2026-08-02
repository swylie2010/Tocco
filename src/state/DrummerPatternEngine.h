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
#include <state/StateModels.h>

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

    static void generateRock(std::vector<MidiNote>& notes, float intensity, float complexity, double lengthBeats, int& nextNoteId) {
        for (double beat = 0.0; beat < lengthBeats; beat += 1.0) {
            int barBeat = static_cast<int>(beat) % 4;
            if (barBeat == 0 || barBeat == 2) {
                addNote(notes, 36, beat, 0.25, 0.9f, nextNoteId);
            }
            if (barBeat == 1 || barBeat == 3) {
                addNote(notes, 38, beat, 0.25, 0.85f, nextNoteId);
            }
            addNote(notes, 42, beat, 0.2, 0.7f, nextNoteId);
            addNote(notes, 42, beat + 0.5, 0.2, 0.6f, nextNoteId);
            if (intensity > 0.6f && barBeat == 2) {
                addNote(notes, 36, beat + 0.5, 0.25, 0.8f, nextNoteId);
            }
        }
        if (complexity > 0.6f && lengthBeats >= 4.0) {
            addNote(notes, 49, 0.0, 0.5, 0.95f, nextNoteId);
        }
    }

    static void generatePop(std::vector<MidiNote>& notes, float intensity, float complexity, double lengthBeats, int& nextNoteId) {
        for (double beat = 0.0; beat < lengthBeats; beat += 1.0) {
            int barBeat = static_cast<int>(beat) % 4;
            addNote(notes, 36, beat, 0.25, 0.9f, nextNoteId);
            if (barBeat == 1 || barBeat == 3) {
                addNote(notes, 38, beat, 0.25, 0.85f, nextNoteId);
            }
            addNote(notes, 42, beat + 0.25, 0.2, 0.6f, nextNoteId);
            addNote(notes, 42, beat + 0.75, 0.2, 0.6f, nextNoteId);
            if (intensity > 0.5f) {
                addNote(notes, 42, beat + 0.5, 0.2, 0.7f, nextNoteId);
            }
        }
    }

    static void generateElectronic(std::vector<MidiNote>& notes, float intensity, float complexity, double lengthBeats, int& nextNoteId) {
        for (double beat = 0.0; beat < lengthBeats; beat += 1.0) {
            int barBeat = static_cast<int>(beat) % 4;
            if (barBeat == 0 || (intensity > 0.7f && barBeat == 2 && (static_cast<int>(beat)/4)%2 == 0)) {
                addNote(notes, 36, beat, 0.25, 0.95f, nextNoteId);
            }
            if (barBeat == 1 || barBeat == 3) {
                addNote(notes, 38, beat, 0.25, 0.85f, nextNoteId);
            }
            addNote(notes, 46, beat + 0.5, 0.25, 0.75f, nextNoteId);
            if (complexity > 0.5f) {
                addNote(notes, 42, beat + 0.25, 0.15, 0.5f, nextNoteId);
                addNote(notes, 42, beat + 0.75, 0.15, 0.5f, nextNoteId);
            }
        }
    }

    static void generateJazz(std::vector<MidiNote>& notes, float intensity, float complexity, double lengthBeats, int& nextNoteId) {
        for (double beat = 0.0; beat < lengthBeats; beat += 1.0) {
            addNote(notes, 42, beat, 0.25, 0.75f, nextNoteId);
            addNote(notes, 42, beat + 0.67, 0.2, 0.6f, nextNoteId);
            int barBeat = static_cast<int>(beat) % 4;
            if (barBeat == 0 || barBeat == 2) {
                addNote(notes, 36, beat, 0.2, 0.4f, nextNoteId);
            }
            if (intensity > 0.5f && (barBeat == 1 || barBeat == 3)) {
                addNote(notes, 38, beat + 0.33, 0.2, 0.5f, nextNoteId);
            }
        }
    }

    static std::vector<MidiNote> generate(const std::string& style, float intensity, float complexity, double lengthBeats, int& nextNoteIdStart) {
        std::vector<MidiNote> notes;
        std::string s = style;
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
        
        if (s == "pop") {
            generatePop(notes, intensity, complexity, lengthBeats, nextNoteIdStart);
        } else if (s == "electronic" || s == "edm") {
            generateElectronic(notes, intensity, complexity, lengthBeats, nextNoteIdStart);
        } else if (s == "jazz") {
            generateJazz(notes, intensity, complexity, lengthBeats, nextNoteIdStart);
        } else {
            generateRock(notes, intensity, complexity, lengthBeats, nextNoteIdStart);
        }
        return notes;
    }
};

} // namespace MusiqueBox
