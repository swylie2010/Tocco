/**
 * DrummerPatternEngine.h
 * Procedural drum pattern generator for MusiqueBox Drummer Tracks.
 * 
 * Generates Kick, Snare, Hi-Hat, and Cymbal MIDI note sequences based on style,
 * intensity, complexity vectors, and data-driven DrummerCharacters.
 */
#pragma once
#include <vector>
#include <string>
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cmath>
#include <state/StateModels.h>
#include <state/DrummerCharacterRegistry.h>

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

    static double applySwingAndMicrotiming(double beat, float swingAmount, float pushPull) {
        double subBeat = std::fmod(beat, 1.0);
        double swungBeat = beat;
        if (std::abs(subBeat - 0.5) < 0.05) {
            double swingOffset = swingAmount * (2.0 / 3.0 - 0.5);
            swungBeat += swingOffset;
        }
        swungBeat += pushPull;
        return std::max(0.0, swungBeat);
    }

    static void generateFill(std::vector<MidiNote>& notes, double start, int& nextNoteId, float swingAmount = 0.0f, float pushPull = 0.0f) {
        addNote(notes, 36, applySwingAndMicrotiming(start, swingAmount, pushPull), 0.25, 0.9f, nextNoteId);
        addNote(notes, 38, applySwingAndMicrotiming(start + 1.0, swingAmount, pushPull), 0.25, 0.85f, nextNoteId);
        addNote(notes, 42, applySwingAndMicrotiming(start, swingAmount, pushPull), 0.2, 0.7f, nextNoteId);
        addNote(notes, 42, applySwingAndMicrotiming(start + 1.0, swingAmount, pushPull), 0.2, 0.7f, nextNoteId);
        for (double t = start + 2.0; t < start + 4.0; t += 0.25) {
            addNote(notes, 38, applySwingAndMicrotiming(t, swingAmount, pushPull), 0.15, 0.7f + 0.15f * (float)(t - start - 2.0), nextNoteId);
        }
    }

    static void generateRockBar(std::vector<MidiNote>& notes, double start, float intensity, float complexity, float velVar, int barIdx, int& nextNoteId, float swingAmount = 0.0f, float pushPull = 0.0f, float kickDen = 0.8f, float snareDen = 0.8f, float hatDen = 0.9f) {
        for (int b = 0; b < 4; ++b) {
            double beat = start + b;
            if (b == 0 || b == 2 || (kickDen > 0.7f && b == 3 && barIdx % 2 == 1)) {
                addNote(notes, 36, applySwingAndMicrotiming(beat, swingAmount, pushPull), 0.25, 0.9f + velVar, nextNoteId);
            }
            if (b == 1 || b == 3) {
                addNote(notes, 38, applySwingAndMicrotiming(beat, swingAmount, pushPull), 0.25, 0.85f + velVar, nextNoteId);
            }
            if (hatDen > 0.3f) {
                addNote(notes, 42, applySwingAndMicrotiming(beat, swingAmount, pushPull), 0.2, 0.7f, nextNoteId);
                addNote(notes, 42, applySwingAndMicrotiming(beat + 0.5, swingAmount, pushPull), 0.2, 0.6f, nextNoteId);
            }
            if (intensity > 0.6f && b == 2) {
                addNote(notes, 36, applySwingAndMicrotiming(beat + 0.5, swingAmount, pushPull), 0.25, 0.8f, nextNoteId);
            }
        }
        if (barIdx % 2 == 1 && complexity > 0.4f) {
            addNote(notes, 36, applySwingAndMicrotiming(start + 1.5, swingAmount, pushPull), 0.25, 0.75f, nextNoteId);
        }
        if (complexity > 0.6f && barIdx == 0) {
            addNote(notes, 49, applySwingAndMicrotiming(start, swingAmount, pushPull), 0.5, 0.95f, nextNoteId);
        }
    }

    static void generateMetalBar(std::vector<MidiNote>& notes, double start, float intensity, float complexity, float velVar, int barIdx, int& nextNoteId, float swingAmount = 0.0f, float pushPull = 0.02f) {
        for (int b = 0; b < 4; ++b) {
            double beat = start + b;
            // Double kick 16th notes for metal power
            addNote(notes, 36, applySwingAndMicrotiming(beat, swingAmount, pushPull), 0.2, 0.95f + velVar, nextNoteId);
            addNote(notes, 36, applySwingAndMicrotiming(beat + 0.25, swingAmount, pushPull), 0.2, 0.85f + velVar, nextNoteId);
            addNote(notes, 36, applySwingAndMicrotiming(beat + 0.5, swingAmount, pushPull), 0.2, 0.9f + velVar, nextNoteId);
            addNote(notes, 36, applySwingAndMicrotiming(beat + 0.75, swingAmount, pushPull), 0.2, 0.85f + velVar, nextNoteId);

            if (b == 1 || b == 3) {
                addNote(notes, 38, applySwingAndMicrotiming(beat, swingAmount, pushPull), 0.25, 0.95f + velVar, nextNoteId);
            }
            addNote(notes, 46, applySwingAndMicrotiming(beat, swingAmount, pushPull), 0.25, 0.8f, nextNoteId);
        }
    }

    static void generateIndieBar(std::vector<MidiNote>& notes, double start, float intensity, float complexity, float velVar, int barIdx, int& nextNoteId, float swingAmount = 0.1f, float pushPull = -0.02f) {
        for (int b = 0; b < 4; ++b) {
            double beat = start + b;
            if (b == 0 || b == 2) {
                addNote(notes, 36, applySwingAndMicrotiming(beat, swingAmount, pushPull), 0.25, 0.75f + velVar, nextNoteId);
            }
            if (b == 1 || b == 3) {
                addNote(notes, 38, applySwingAndMicrotiming(beat, swingAmount, pushPull), 0.25, 0.7f + velVar, nextNoteId);
                // Ghost snare
                addNote(notes, 38, applySwingAndMicrotiming(beat + 0.75, swingAmount, pushPull), 0.15, 0.4f, nextNoteId);
            }
            addNote(notes, 42, applySwingAndMicrotiming(beat, swingAmount, pushPull), 0.2, 0.55f, nextNoteId);
            if (b % 2 == 1) {
                addNote(notes, 42, applySwingAndMicrotiming(beat + 0.5, swingAmount, pushPull), 0.2, 0.45f, nextNoteId);
            }
        }
    }

    static void generateRnbBar(std::vector<MidiNote>& notes, double start, float intensity, float complexity, float velVar, int& nextNoteId, float swingAmount = 0.35f, float pushPull = -0.03f) {
        for (int b = 0; b < 4; ++b) {
            double beat = start + b;
            if (b == 0) {
                addNote(notes, 36, applySwingAndMicrotiming(beat, swingAmount, pushPull), 0.25, 0.85f + velVar, nextNoteId);
            }
            if (b == 2) {
                addNote(notes, 36, applySwingAndMicrotiming(beat + 0.5, swingAmount, pushPull), 0.25, 0.75f + velVar, nextNoteId);
            }
            if (b == 1 || b == 3) {
                addNote(notes, 38, applySwingAndMicrotiming(beat, swingAmount, pushPull), 0.25, 0.8f + velVar, nextNoteId);
            }
            // Dilla / Neo-soul 16th note hi-hats with heavy laid-back swing
            addNote(notes, 42, applySwingAndMicrotiming(beat, swingAmount, pushPull), 0.15, 0.65f, nextNoteId);
            addNote(notes, 42, applySwingAndMicrotiming(beat + 0.5, swingAmount, pushPull), 0.15, 0.5f, nextNoteId);
            addNote(notes, 38, applySwingAndMicrotiming(beat + 0.75, swingAmount, pushPull), 0.15, 0.35f, nextNoteId); // ghost snare
        }
    }

    static void generatePopBar(std::vector<MidiNote>& notes, double start, float intensity, float complexity, float velVar, int& nextNoteId, float swingAmount = 0.0f, float pushPull = 0.0f) {
        for (int b = 0; b < 4; ++b) {
            double beat = start + b;
            addNote(notes, 36, applySwingAndMicrotiming(beat, swingAmount, pushPull), 0.25, 0.9f + velVar, nextNoteId);
            if (b == 1 || b == 3) {
                addNote(notes, 38, applySwingAndMicrotiming(beat, swingAmount, pushPull), 0.25, 0.85f + velVar, nextNoteId);
            }
            addNote(notes, 42, applySwingAndMicrotiming(beat + 0.25, swingAmount, pushPull), 0.2, 0.6f, nextNoteId);
            addNote(notes, 42, applySwingAndMicrotiming(beat + 0.75, swingAmount, pushPull), 0.2, 0.6f, nextNoteId);
            if (intensity > 0.5f) {
                addNote(notes, 42, applySwingAndMicrotiming(beat + 0.5, swingAmount, pushPull), 0.2, 0.7f, nextNoteId);
            }
        }
    }

    static void generateElectronicBar(std::vector<MidiNote>& notes, double start, float intensity, float complexity, float velVar, int& nextNoteId, float swingAmount = 0.0f, float pushPull = 0.0f) {
        for (int b = 0; b < 4; ++b) {
            double beat = start + b;
            if (b == 0 || (intensity > 0.7f && b == 2)) {
                addNote(notes, 36, applySwingAndMicrotiming(beat, swingAmount, pushPull), 0.25, 0.95f + velVar, nextNoteId);
            }
            if (b == 1 || b == 3) {
                addNote(notes, 38, applySwingAndMicrotiming(beat, swingAmount, pushPull), 0.25, 0.85f + velVar, nextNoteId);
            }
            addNote(notes, 46, applySwingAndMicrotiming(beat + 0.5, swingAmount, pushPull), 0.25, 0.75f, nextNoteId);
            if (complexity > 0.5f) {
                addNote(notes, 42, applySwingAndMicrotiming(beat + 0.25, swingAmount, pushPull), 0.15, 0.5f, nextNoteId);
                addNote(notes, 42, applySwingAndMicrotiming(beat + 0.75, swingAmount, pushPull), 0.15, 0.5f, nextNoteId);
            }
        }
    }

    static void generateJazzBar(std::vector<MidiNote>& notes, double start, float intensity, float complexity, float velVar, int& nextNoteId, float swingAmount = 0.55f, float pushPull = 0.0f) {
        for (int b = 0; b < 4; ++b) {
            double beat = start + b;
            addNote(notes, 42, applySwingAndMicrotiming(beat, swingAmount, pushPull), 0.25, 0.75f + velVar, nextNoteId);
            addNote(notes, 42, applySwingAndMicrotiming(beat + 0.5, swingAmount, pushPull), 0.2, 0.6f + velVar, nextNoteId);
            if (b == 0 || b == 2) {
                addNote(notes, 36, applySwingAndMicrotiming(beat, swingAmount, pushPull), 0.2, 0.4f, nextNoteId);
            }
            if (b == 1 || b == 3) {
                addNote(notes, 38, applySwingAndMicrotiming(beat + 0.33, swingAmount, pushPull), 0.2, 0.5f, nextNoteId);
            }
        }
    }

    static void generateEuclideanBar(std::vector<MidiNote>& notes, double start, float intensity, float complexity, float velVar, int& nextNoteId, float swingAmount = 0.0f, float pushPull = 0.0f) {
        int kKick = intensity > 0.6f ? 5 : (intensity > 0.3f ? 3 : 2);
        auto kickPattern = generateEuclideanRhythm(kKick, 8, 0);
        auto hatPattern = generateEuclideanRhythm(5, 8, 0);
        auto snarePattern = generateEuclideanRhythm(2, 8, 2);

        for (int i = 0; i < 8; ++i) {
            double beat = start + i * 0.5;
            if (kickPattern[i]) {
                addNote(notes, 36, applySwingAndMicrotiming(beat, swingAmount, pushPull), 0.25, 0.9f + velVar, nextNoteId);
            }
            if (snarePattern[i]) {
                addNote(notes, 38, applySwingAndMicrotiming(beat, swingAmount, pushPull), 0.25, 0.85f + velVar, nextNoteId);
            }
            if (hatPattern[i]) {
                addNote(notes, 42, applySwingAndMicrotiming(beat, swingAmount, pushPull), 0.2, 0.7f, nextNoteId);
            }
        }
    }

    static void generateLatinBar(std::vector<MidiNote>& notes, double start, float intensity, float complexity,
                                 float velVar, int& nextNoteId, float swingAmount, float pushPull) {
        // Bossa/son-clave vocabulary: low/high conga, clave and shaker. This is
        // deliberately not the Euclidean generator wearing a Latin name.
        for (int step = 0; step < 8; ++step) {
            const double beat = start + step * 0.5;
            if (step == 0 || step == 3 || step == 6) addNote(notes, 75, applySwingAndMicrotiming(beat, swingAmount, pushPull), .2, .82f + velVar, nextNoteId);
            if (step == 2 || step == 5) addNote(notes, 64, applySwingAndMicrotiming(beat, swingAmount, pushPull), .25, .78f + velVar, nextNoteId);
            if (intensity > .45f) addNote(notes, 70, applySwingAndMicrotiming(beat + .25, swingAmount, pushPull), .12, .52f, nextNoteId);
            if (complexity > .55f && (step % 2 == 1)) addNote(notes, 63, applySwingAndMicrotiming(beat, swingAmount, pushPull), .18, .62f, nextNoteId);
        }
    }

    struct DrummerStyleInfo {
        std::string id;
        std::string displayName;
    };

    static std::vector<DrummerStyleInfo> getAvailableStyles() {
        auto chars = DrummerCharacterRegistry::getInstance().getAllCharacters();
        std::vector<DrummerStyleInfo> styles;
        for (const auto& c : chars) {
            styles.push_back({ c.id, c.displayName });
        }
        if (styles.empty()) {
            return {
                { "rock", "Rock" },
                { "pop", "Pop" },
                { "electronic", "Electronic" },
                { "jazz", "Jazz" },
                { "euclidean", "Euclidean" }
            };
        }
        return styles;
    }

    static void generateBar(std::vector<MidiNote>& notes, const std::string& style, int barIdx, bool isFill, float intensity, float complexity, int& nextNoteId, float swing = 0.0f, float pushPull = 0.0f, float kickDen = 0.5f, float snareDen = 0.5f, float hatDen = 0.5f) {
        double startBeat = barIdx * 4.0;
        if (isFill) {
            generateFill(notes, startBeat, nextNoteId, swing, pushPull);
        } else {
            float velVar = (barIdx % 2 == 0) ? 0.05f : -0.05f;
            if (style == "pop" || style == "leo_pop") {
                generatePopBar(notes, startBeat, intensity, complexity, velVar, nextNoteId, swing, pushPull);
            } else if (style == "electronic" || style == "edm" || style == "synthia_electronic") {
                generateElectronicBar(notes, startBeat, intensity, complexity, velVar, nextNoteId, swing, pushPull);
            } else if (style == "jazz" || style == "elvin_jazz") {
                generateJazzBar(notes, startBeat, intensity, complexity, velVar, nextNoteId, swing, pushPull);
            } else if (style == "mateo_latin" || style == "latin") {
                generateLatinBar(notes, startBeat, intensity, complexity, velVar, nextNoteId, swing, pushPull);
            } else if (style == "euclidean") {
                generateEuclideanBar(notes, startBeat, intensity, complexity, velVar, nextNoteId, swing, pushPull);
            } else if (style == "metal" || style == "marcus_metal") {
                generateMetalBar(notes, startBeat, intensity, complexity, velVar, barIdx, nextNoteId, swing, pushPull);
            } else if (style == "indie" || style == "chloe_indie") {
                generateIndieBar(notes, startBeat, intensity, complexity, velVar, barIdx, nextNoteId, swing, pushPull);
            } else if (style == "rnb" || style == "kai_rnb") {
                generateRnbBar(notes, startBeat, intensity, complexity, velVar, nextNoteId, swing, pushPull);
            } else {
                generateRockBar(notes, startBeat, intensity, complexity, velVar, barIdx, nextNoteId, swing, pushPull, kickDen, snareDen, hatDen);
            }
        }
    }

    static void applyFollowTrackAlignment(std::vector<MidiNote>& notes, const std::vector<MidiNote>& followNotes) {
        if (followNotes.empty()) return;
        std::vector<double> followOnsets;
        for (const auto& fn : followNotes) {
            followOnsets.push_back(fn.startBeat);
        }
        std::sort(followOnsets.begin(), followOnsets.end());

        for (auto& n : notes) {
            if (n.pitch == 36 || n.pitch == 38) {
                for (double onset : followOnsets) {
                    if (std::abs(n.startBeat - onset) <= 0.35) {
                        n.startBeat = onset;
                        n.velocity = std::min(1.0f, n.velocity + 0.15f);
                        break;
                    }
                }
            }
        }
    }

    static std::vector<MidiNote> generate(const std::string& style, float intensity, float complexity,
                                          double lengthBeats, int& nextNoteIdStart, bool forceFill = false,
                                          const std::vector<MidiNote>& followNotes = {}) {
        std::string normalized = style;
        std::transform(normalized.begin(), normalized.end(), normalized.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        const auto& registry = DrummerCharacterRegistry::getInstance();
        if (registry.hasCharacter(normalized)) {
            const auto character = registry.getCharacter(normalized);
            return generate(character, intensity, complexity, lengthBeats, nextNoteIdStart, forceFill, followNotes);
        }
        return generateConfigured(normalized, nullptr, intensity, complexity, lengthBeats,
                                  nextNoteIdStart, forceFill, followNotes);
    }

    /** Generate from caller-supplied data as well as the shipped registry.
        This is the same production path and makes every field meaningful for
        future user-authored characters without mutating the global registry. */
    static std::vector<MidiNote> generate(const DrummerCharacter& character, float intensity, float complexity,
                                          double lengthBeats, int& nextNoteIdStart, bool forceFill = false,
                                          const std::vector<MidiNote>& followNotes = {}) {
        return generateConfigured(character.id, &character, intensity, complexity, lengthBeats,
                                  nextNoteIdStart, forceFill, followNotes);
    }

private:
    static std::vector<MidiNote> generateConfigured(const std::string& style,
                                                     const DrummerCharacter* suppliedCharacter,
                                                     float intensity, float complexity, double lengthBeats,
                                                     int& nextNoteIdStart, bool forceFill,
                                                     const std::vector<MidiNote>& followNotes) {
        std::vector<MidiNote> notes;
        std::string s = style;
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
        
        float swing = 0.0f;
        float pushPull = 0.0f;
        float kickDen = 0.5f;
        float snareDen = 0.5f;
        float hatDen = 0.5f;
        DrummerCharacter character;
        bool hasCharacter = false;

        if (suppliedCharacter != nullptr) {
            character = *suppliedCharacter;
            hasCharacter = true;
            swing = character.swingAmount;
            pushPull = character.pushPull;
            kickDen = character.kickDensity;
            snareDen = character.snareDensity;
            hatDen = character.hihatDensity;
        }

        int totalBars = static_cast<int>(std::ceil(lengthBeats / 4.0));
        for (int barIdx = 0; barIdx < totalBars; ++barIdx) {
            bool isFill = forceFill || (barIdx > 0 && (barIdx + 1) % 4 == 0);
            generateBar(notes, s, barIdx, isFill, intensity, complexity, nextNoteIdStart, swing, pushPull, kickDen, snareDen, hatDen);
        }

        if (!followNotes.empty()) {
            applyFollowTrackAlignment(notes, followNotes);
        }

        if (hasCharacter) {
            // Every declared character control changes the notes deterministically.
            // Determinism matters: saving/reopening a song must not reroll its drummer.
            notes.erase(std::remove_if(notes.begin(), notes.end(), [&](const MidiNote& n) {
                const int slot = static_cast<int>(std::floor(n.startBeat * 2.0)) & 7;
                if (n.pitch == 36)
                    return slot >= static_cast<int>(std::round(character.kickDensity * 8.0f));
                if (n.pitch == 38)
                    return slot >= static_cast<int>(std::round(character.snareDensity * 8.0f));
                return false;
            }), notes.end());
            for (auto& n : notes) {
                // Stable FNV-1a gives a repeatable pseudo-random point across
                // the whole declared +/- velocity spread for each note id.
                uint32_t hash = 2166136261u;
                for (const unsigned char c : n.id) hash = (hash ^ c) * 16777619u;
                const float unit = static_cast<float>(hash % 2001u) / 1000.0f - 1.0f;
                n.velocity = std::clamp(n.velocity + unit * character.velocityVar, 0.05f, 1.0f);
                if (std::fmod(n.startBeat + 0.001, 4.0) < 0.01)
                    n.velocity = std::min(1.0f, n.velocity + character.accentBoost);
            }
            const int ghostPositions = static_cast<int>(std::floor(lengthBeats));
            const int ghostCount = static_cast<int>(std::round(character.ghostNoteProb * ghostPositions));
            for (int i = 0; i < ghostCount; ++i)
                addNote(notes, 38, applySwingAndMicrotiming(i + 0.75, swing, pushPull), .12, .22f, nextNoteIdStart);

            // Kick and snare keep their conventional pitches for follow-track
            // editing. Each kit selects a distinct accessory instrument map;
            // unlike the old label-only kit field this reaches the renderer.
            static const std::vector<std::string> kits = {
                "rock_heavy_kit", "jazz_brush_kit", "pop_tight_kit", "metal_power_kit",
                "vintage_warm_kit", "808_synth_kit", "bossa_percussion_kit", "dilla_lofi_kit"};
            const auto kitIt = std::find(kits.begin(), kits.end(), character.kit);
            const size_t kitIndex = kitIt == kits.end() ? 0u : static_cast<size_t>(std::distance(kits.begin(), kitIt));
            static constexpr int accessoryOffsets[8] = {0, -2, 1, 2, -1, 3, 4, 5};
            for (auto& n : notes)
                if (n.pitch != 36 && n.pitch != 38)
                    n.pitch = std::clamp(n.pitch + accessoryOffsets[kitIndex], 0, 127);
        }

        return notes;
    }
};

} // namespace MusiqueBox
