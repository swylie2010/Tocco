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
#include <juce_core/juce_core.h>
#include <state/StateModels.h>
#include <common/AppLogger.h>

namespace MusiqueBox {

struct TuningDefinition {
    std::string name;
    std::string key;
    std::vector<double> cents;
    std::string description;
};

struct ArrangementCorpusProfile {
    std::string genre;
    double tempoMean{0.0};
    std::map<std::string, int> drummerCharacterCounts;
};

/** Loads the exact data format emitted by tools/library_survey/aggregate.py,
    plus its optional drummer-character distribution. Missing evidence is an
    error: arrangement proposals may not silently fall back to a model's idea
    of a genre. */
inline bool loadArrangementCorpus(const juce::File& requestedFile,
                                  std::vector<ArrangementCorpusProfile>& out,
                                  std::string& error) {
    juce::File file = requestedFile;
    if (file.getFullPathName().isEmpty()) {
        auto exe = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
        file = exe.getChildFile("assets/theory/genres.json");
        if (!file.existsAsFile())
            file = juce::File::getCurrentWorkingDirectory().getChildFile("assets/theory/genres.json");
    }
    if (!file.existsAsFile()) {
        error = "The Library Survey corpus file is missing: " + file.getFullPathName().toStdString();
        return false;
    }
    auto parsed = juce::JSON::parse(file);
    auto* genres = parsed.isObject() ? parsed.getProperty("genres", {}).getDynamicObject() : nullptr;
    if (genres == nullptr) {
        error = "The Library Survey corpus has no readable genres object: " + file.getFileName().toStdString();
        return false;
    }
    for (const auto& property : genres->getProperties()) {
        auto* profileObject = property.value.getDynamicObject();
        auto* tempo = profileObject ? profileObject->getProperty("tempo").getDynamicObject() : nullptr;
        auto* drummers = profileObject ? profileObject->getProperty("drummer_characters").getDynamicObject() : nullptr;
        if (tempo == nullptr || drummers == nullptr) {
            error = "Corpus genre '" + property.name.toString().toStdString() +
                    "' lacks tempo or drummer-character measurements";
            return false;
        }
        ArrangementCorpusProfile profile;
        profile.genre = property.name.toString().toStdString();
        profile.tempoMean = static_cast<double>(tempo->getProperty("mean"));
        for (const auto& drummer : drummers->getProperties())
            profile.drummerCharacterCounts[drummer.name.toString().toStdString()] = static_cast<int>(drummer.value);
        out.push_back(profile);
    }
    if (out.empty()) error = "The Library Survey corpus contains no sufficiently sampled genres";
    return !out.empty();
}

inline const std::vector<TuningDefinition>& getAvailableTunings() {
    static std::vector<TuningDefinition> sTuningsCache;
    static bool sLoaded = false;
    if (!sLoaded) {
        sLoaded = true;
        juce::File exeDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
        juce::File file = exeDir.getChildFile("assets/theory/tunings.json");
        if (!file.existsAsFile()) {
            file = juce::File::getCurrentWorkingDirectory().getChildFile("assets/theory/tunings.json");
        }
        if (file.existsAsFile()) {
            auto parsed = juce::JSON::parse(file);
            if (parsed.isObject() && parsed.getDynamicObject()->hasProperty("tunings")) {
                if (auto* arr = parsed.getDynamicObject()->getProperty("tunings").getArray()) {
                    for (int i = 0; i < arr->size(); ++i) {
                        auto* obj = arr->getReference(i).getDynamicObject();
                        if (obj && obj->hasProperty("key") && obj->hasProperty("cents")) {
                            TuningDefinition t;
                            t.name = obj->getProperty("name").toString().toStdString();
                            t.key = obj->getProperty("key").toString().toStdString();
                            t.description = obj->getProperty("description").toString().toStdString();
                            if (auto* cArr = obj->getProperty("cents").getArray()) {
                                for (int j = 0; j < cArr->size(); ++j) {
                                    t.cents.push_back(static_cast<double>(cArr->getReference(j)));
                                }
                            }
                            sTuningsCache.push_back(t);
                        }
                    }
                }
            } else {
                writeGlobalAppLog("MusicTheory", "ERROR: Mandatory assets/theory/tunings.json unreadable or invalid format!");
            }
        } else {
            writeGlobalAppLog("MusicTheory", "ERROR: Mandatory assets/theory/tunings.json missing or unreadable!");
        }
    }
    return sTuningsCache;
}

inline TuningDefinition getTuningByKey(const std::string& key) {
    const auto& tunings = getAvailableTunings();
    for (const auto& t : tunings) {
        if (t.key == key) return t;
    }
    writeGlobalAppLog("MusicTheory", "WARNING: Tuning key '" + key + "' not found in tunings.json; falling back to Equal Temperament");
    TuningDefinition def;
    def.name = "Equal Temperament";
    def.key = "equal_temperament";
    for (int i = 0; i < 12; ++i) def.cents.push_back(i * 100.0);
    return def;
}

inline double getCentsOffsetForPitchAndTuning(int pitch, const std::string& tuningKey) {
    TuningDefinition t = getTuningByKey(tuningKey);
    if (t.cents.empty()) return 0.0;
    if (t.cents.size() == 24) {
        int pc = pitch % 12;
        if (pc < 0) pc += 12;
        int step = pc * 2;
        return t.cents[step] - (pc * 100.0);
    } else if (t.cents.size() == 12) {
        int pc = pitch % 12;
        if (pc < 0) pc += 12;
        return t.cents[pc] - (pc * 100.0);
    }
    return 0.0;
}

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

inline int frequencyToMidiNote(float frequencyHz) {
    if (frequencyHz <= 0.0f) return 0;
    return static_cast<int>(std::round(69.0 + 12.0 * std::log2(frequencyHz / 440.0)));
}

inline double midiToFreq(double midiNote) {
    return 440.0 * std::pow(2.0, (midiNote - 69.0) / 12.0);
}

inline double freqToMidi(double frequencyHz) {
    if (frequencyHz <= 0.0) return 0.0;
    return 69.0 + 12.0 * std::log2(frequencyHz / 440.0);
}

inline std::string midiNoteToName(int midiNote) {
    if (midiNote <= 0) return "Unpitched";
    static const char* noteNames[] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    int octave = (midiNote / 12) - 1;
    int noteIdx = midiNote % 12;
    if (noteIdx < 0) noteIdx += 12;
    return std::string(noteNames[noteIdx]) + std::to_string(octave);
}

inline std::string pitchClassToName(int pitchClass) {
    static const char* noteNames[] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    int noteIdx = (pitchClass % 12 + 12) % 12;
    return std::string(noteNames[noteIdx]);
}

struct ScaleDefinition {
    std::string key;
    std::string name;
    std::vector<int> intervals;
    std::vector<double> cents;
    std::string description;
};

inline const std::map<std::string, ScaleDefinition>& getLoadedScalesMap() {
    static std::map<std::string, ScaleDefinition> sScalesCache;
    static bool sCacheLoaded = false;
    if (!sCacheLoaded) {
        sCacheLoaded = true;
        juce::File exeDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
        juce::File scalesFile = exeDir.getChildFile("assets/theory/scales.json");
        if (!scalesFile.existsAsFile()) {
            scalesFile = juce::File::getCurrentWorkingDirectory().getChildFile("assets/theory/scales.json");
        }
        if (scalesFile.existsAsFile()) {
            auto parsed = juce::JSON::parse(scalesFile);
            if (parsed.isObject() && parsed.getDynamicObject()->hasProperty("scales")) {
                if (auto* arr = parsed.getDynamicObject()->getProperty("scales").getArray()) {
                    for (int i = 0; i < arr->size(); ++i) {
                        auto* scaleObj = arr->getReference(i).getDynamicObject();
                        if (scaleObj && scaleObj->hasProperty("key")) {
                            ScaleDefinition def;
                            def.key = scaleObj->getProperty("key").toString().toStdString();
                            def.name = scaleObj->hasProperty("name") ? scaleObj->getProperty("name").toString().toStdString() : def.key;
                            def.description = scaleObj->hasProperty("description") ? scaleObj->getProperty("description").toString().toStdString() : "";
                            
                            if (scaleObj->hasProperty("intervals")) {
                                if (auto* ivArr = scaleObj->getProperty("intervals").getArray()) {
                                    for (int j = 0; j < ivArr->size(); ++j) {
                                        def.intervals.push_back(static_cast<int>(ivArr->getReference(j)));
                                    }
                                }
                            }
                            if (scaleObj->hasProperty("cents")) {
                                if (auto* cArr = scaleObj->getProperty("cents").getArray()) {
                                    for (int j = 0; j < cArr->size(); ++j) {
                                        def.cents.push_back(static_cast<double>(cArr->getReference(j)));
                                    }
                                }
                            }
                            if (def.cents.empty() && !def.intervals.empty()) {
                                for (int iv : def.intervals) def.cents.push_back(iv * 100.0);
                            }
                            if (def.intervals.empty() && !def.cents.empty()) {
                                for (double c : def.cents) def.intervals.push_back(static_cast<int>(std::round(c / 100.0)));
                            }
                            sScalesCache[def.key] = def;
                        }
                    }
                }
            }
        } else {
            writeGlobalAppLog("MusicTheory", "ERROR: Mandatory assets/theory/scales.json missing or unreadable!");
        }
    }
    return sScalesCache;
}

inline std::vector<int> getScaleIntervals(const std::string& scaleName) {
    std::string s = scaleName;
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (s == "ionian") s = "major";
    if (s == "aeolian" || s == "minor") s = "natural_minor";

    const auto& map = getLoadedScalesMap();
    auto it = map.find(s);
    if (it != map.end()) {
        return it->second.intervals;
    }
    writeGlobalAppLog("MusicTheory", "ERROR: Scale key not found in scales.json: " + scaleName);
    return {};
}

inline std::vector<int> getScalePitches(const std::string& keyRoot, const std::string& scaleName) {
    int rootPC = noteNameToPitchClass(keyRoot);
    std::vector<int> intervals = getScaleIntervals(scaleName);
    std::vector<int> pitches;
    for (int iv : intervals) {
        pitches.push_back((rootPC + iv) % 12);
    }
    return pitches;
}

inline int getDiatonicHarmonyPitch(int leadPitch, const std::string& keyRoot, const std::string& scaleName, int degreeOffset) {
    std::vector<int> scalePitches = getScalePitches(keyRoot, scaleName);
    if (scalePitches.empty()) {
        return leadPitch + degreeOffset;
    }
    int pc = (leadPitch % 12 + 12) % 12;
    int octave = leadPitch / 12;
    if (leadPitch < 0 && (leadPitch % 12 != 0)) {
        octave -= 1;
    }
    
    int bestIdx = 0;
    int minDiff = 12;
    for (int i = 0; i < static_cast<int>(scalePitches.size()); ++i) {
        int diff = std::abs(scalePitches[i] - pc);
        if (diff < minDiff) {
            minDiff = diff;
            bestIdx = i;
        }
    }
    
    int numDegrees = static_cast<int>(scalePitches.size());
    int targetIdx = bestIdx + degreeOffset;
    int octShift = 0;
    while (targetIdx >= numDegrees) {
        targetIdx -= numDegrees;
        octShift += 1;
    }
    while (targetIdx < 0) {
        targetIdx += numDegrees;
        octShift -= 1;
    }
    
    int targetPC = scalePitches[targetIdx];
    return (octave + octShift) * 12 + targetPC;
}

inline std::vector<double> getScaleCents(const std::string& scaleName) {
    std::string s = scaleName;
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (s == "ionian") s = "major";
    if (s == "aeolian" || s == "minor") s = "natural_minor";

    const auto& map = getLoadedScalesMap();
    auto it = map.find(s);
    if (it != map.end()) {
        return it->second.cents;
    }
    writeGlobalAppLog("MusicTheory", "ERROR: Scale key not found in scales.json: " + scaleName);
    return {};
}

struct SnappedPitchResult {
    int pitch{60};
    double cents{0.0};
};

inline bool isPitchInScale(int pitch, double pitchOffsetCents, const std::string& keyRoot, const std::string& scaleName) {
    int rootPC = noteNameToPitchClass(keyRoot);
    std::vector<double> cents = getScaleCents(scaleName);
    if (cents.empty()) {
        std::vector<int> intervals = getScaleIntervals(scaleName);
        if (intervals.empty()) return true;
        for (int iv : intervals) cents.push_back(iv * 100.0);
    }
    if (cents.empty()) return true;

    double totalNoteCents = (pitch - rootPC) * 100.0 + pitchOffsetCents;
    double noteCentsInOctave = std::fmod(totalNoteCents, 1200.0);
    if (noteCentsInOctave < 0.0) noteCentsInOctave += 1200.0;

    for (double c : cents) {
        double diff = std::abs(noteCentsInOctave - c);
        if (diff > 600.0) diff = 1200.0 - diff;
        if (diff < 1.0) return true;
    }
    return false;
}

inline bool isPitchInScale(int pitch, const std::string& keyRoot, const std::string& scaleName) {
    return isPitchInScale(pitch, 0.0, keyRoot, scaleName);
}

inline SnappedPitchResult snapPitchToScale(int pitch, double pitchOffsetCents, const std::string& keyRoot, const std::string& scaleName) {
    int rootPC = noteNameToPitchClass(keyRoot);
    std::vector<double> scaleCents = getScaleCents(scaleName);
    if (scaleCents.empty()) {
        std::vector<int> intervals = getScaleIntervals(scaleName);
        if (intervals.empty()) return { pitch, pitchOffsetCents };
        for (int iv : intervals) scaleCents.push_back(iv * 100.0);
    }
    if (scaleCents.empty()) return { pitch, pitchOffsetCents };

    double inputTotalCents = pitch * 100.0 + pitchOffsetCents;
    double rootTotalCents = rootPC * 100.0;
    double relCents = inputTotalCents - rootTotalCents;
    int baseOctave = static_cast<int>(std::floor(relCents / 1200.0));

    double bestTargetTotalCents = inputTotalCents;
    double minDiff = 1e9;

    for (int oct : {baseOctave - 1, baseOctave, baseOctave + 1}) {
        for (double sc : scaleCents) {
            double targetTotalCents = rootTotalCents + oct * 1200.0 + sc;
            double diff = std::abs(inputTotalCents - targetTotalCents);
            if (diff < minDiff) {
                minDiff = diff;
                bestTargetTotalCents = targetTotalCents;
            }
        }
    }

    int snappedPitch = static_cast<int>(std::round(bestTargetTotalCents / 100.0));
    snappedPitch = std::clamp(snappedPitch, 0, 127);
    double snappedCents = bestTargetTotalCents - (snappedPitch * 100.0);

    return { snappedPitch, snappedCents };
}

inline int snapPitchToScale(int pitch, const std::string& keyRoot, const std::string& scaleName) {
    return snapPitchToScale(pitch, 0.0, keyRoot, scaleName).pitch;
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

struct LoadedChordDefinition {
    std::string key;
    std::string name;
    std::string suffix;
    std::vector<int> intervals;
};

inline const std::vector<LoadedChordDefinition>& getLoadedChords() {
    static std::vector<LoadedChordDefinition> sChordsCache;
    static bool sLoaded = false;
    if (!sLoaded) {
        sLoaded = true;
        juce::File exeDir = juce::File::getSpecialLocation(juce::File::currentExecutableFile).getParentDirectory();
        juce::File file = exeDir.getChildFile("assets/theory/chords.json");
        if (!file.existsAsFile()) {
            file = juce::File::getCurrentWorkingDirectory().getChildFile("assets/theory/chords.json");
        }
        if (file.existsAsFile()) {
            auto parsed = juce::JSON::parse(file);
            if (parsed.isObject() && parsed.getDynamicObject()->hasProperty("chords")) {
                if (auto* arr = parsed.getDynamicObject()->getProperty("chords").getArray()) {
                    for (int i = 0; i < arr->size(); ++i) {
                        auto* obj = arr->getReference(i).getDynamicObject();
                        if (obj && obj->hasProperty("key") && obj->hasProperty("intervals")) {
                            LoadedChordDefinition def;
                            def.key = obj->getProperty("key").toString().toStdString();
                            def.name = obj->hasProperty("name") ? obj->getProperty("name").toString().toStdString() : def.key;
                            def.suffix = obj->hasProperty("suffix") ? obj->getProperty("suffix").toString().toStdString() : "";
                            if (auto* ivArr = obj->getProperty("intervals").getArray()) {
                                for (int j = 0; j < ivArr->size(); ++j) {
                                    def.intervals.push_back(static_cast<int>(ivArr->getReference(j)));
                                }
                            }
                            sChordsCache.push_back(def);
                        }
                    }
                }
            }
        } else {
            writeGlobalAppLog("MusicTheory", "ERROR: Mandatory assets/theory/chords.json missing or unreadable!");
        }
    }
    return sChordsCache;
}

inline std::string detectChord(const std::vector<int>& pitches) {
    std::vector<int> pcs = getUniquePitchClasses(pitches);
    if (pcs.size() < 3) return "";
    
    const auto& knownChords = getLoadedChords();
    if (knownChords.empty()) {
        writeGlobalAppLog("MusicTheory", "ERROR: detectChord called with empty chord table!");
        return "";
    }
    
    for (int root : pcs) {
        std::vector<int> offsets;
        for (int p : pcs) {
            offsets.push_back((p - root + 12) % 12);
        }
        std::sort(offsets.begin(), offsets.end());
        
        for (const auto& kc : knownChords) {
            if (offsets == kc.intervals) {
                return pitchClassToNoteName(root) + kc.suffix;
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
