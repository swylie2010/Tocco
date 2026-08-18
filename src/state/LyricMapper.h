#pragma once

#include <string>
#include <vector>
#include <algorithm>

namespace tocco {

struct NoteRef {
    std::string id;
    double startBeat{0.0};
    int pitch{60};
    std::string currentLyric;
    bool currentIsMelisma{false};
};

struct LyricAssignment {
    std::string noteId;
    std::string syllable;
    bool isMelisma{false};
    bool isWordBoundary{false};
};

struct LyricMappingResult {
    std::vector<LyricAssignment> assignments;
    int syllableCount{0};
    int noteCount{0};
    int melismaCount{0};
    bool exact{false};
    std::string message;
};

inline LyricMappingResult mapSyllablesToNotes(
    const std::vector<NoteRef>& notes,
    const std::vector<std::string>& syllables) 
{
    LyricMappingResult res;
    res.noteCount = static_cast<int>(notes.size());
    res.syllableCount = static_cast<int>(syllables.size());

    if (notes.empty()) {
        res.exact = false;
        res.message = "Cannot map lyrics: region contains no notes.";
        return res;
    }

    if (syllables.empty()) {
        res.exact = false;
        res.message = "Cannot map lyrics: syllable list is empty.";
        return res;
    }

    // Sort notes in onset order: startBeat asc, pitch asc, id asc
    std::vector<NoteRef> sortedNotes = notes;
    std::stable_sort(sortedNotes.begin(), sortedNotes.end(), [](const NoteRef& a, const NoteRef& b) {
        if (a.startBeat != b.startBeat) return a.startBeat < b.startBeat;
        if (a.pitch != b.pitch) return a.pitch < b.pitch;
        return a.id < b.id;
    });

    if (res.syllableCount == res.noteCount) {
        res.exact = true;
        res.melismaCount = 0;
        res.message = "Mapped " + std::to_string(res.syllableCount) + " syllables to " + std::to_string(res.noteCount) + " notes exactly.";
        for (size_t i = 0; i < sortedNotes.size(); ++i) {
            LyricAssignment assign;
            assign.noteId = sortedNotes[i].id;
            assign.syllable = syllables[i];
            assign.isMelisma = false;
            res.assignments.push_back(assign);
        }
    } else if (res.syllableCount < res.noteCount) {
        res.exact = true; // Fewer syllables is valid melisma distribution
        res.melismaCount = res.noteCount - res.syllableCount;
        res.message = "Mapped " + std::to_string(res.syllableCount) + " syllables across " + 
                      std::to_string(res.noteCount) + " notes (" + std::to_string(res.melismaCount) + " melisma notes).";
        
        for (size_t i = 0; i < sortedNotes.size(); ++i) {
            LyricAssignment assign;
            assign.noteId = sortedNotes[i].id;
            if (i < static_cast<size_t>(res.syllableCount)) {
                assign.syllable = syllables[i];
                assign.isMelisma = false;
            } else {
                // Surplus trailing notes are marked melisma and carry empty/continuation per golden JSON convention
                assign.syllable = "";
                assign.isMelisma = true;
            }
            res.assignments.push_back(assign);
        }
    } else {
        // More syllables than notes
        res.exact = false;
        int unmappedCount = res.syllableCount - res.noteCount;
        std::string unmappedList = "";
        for (size_t i = static_cast<size_t>(res.noteCount); i < syllables.size(); ++i) {
            if (i > static_cast<size_t>(res.noteCount)) unmappedList += ", ";
            unmappedList += "'" + syllables[i] + "'";
        }
        res.message = "Count mismatch: " + std::to_string(res.syllableCount) + " syllables provided for " + 
                      std::to_string(res.noteCount) + " notes. " + std::to_string(unmappedCount) + 
                      " syllable(s) could not fit: " + unmappedList + ".";
        
        for (size_t i = 0; i < sortedNotes.size(); ++i) {
            LyricAssignment assign;
            assign.noteId = sortedNotes[i].id;
            assign.syllable = syllables[i];
            assign.isMelisma = false;
            res.assignments.push_back(assign);
        }
    }

    return res;
}

inline std::vector<std::string> parseHyphenatedSyllables(const std::string& input) {
    std::vector<std::string> result;
    std::string current;
    for (char c : input) {
        if (c == '-' || c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            if (!current.empty()) {
                result.push_back(current);
                current.clear();
            }
        } else {
            current += c;
        }
    }
    if (!current.empty()) {
        result.push_back(current);
    }
    return result;
}

} // namespace tocco
