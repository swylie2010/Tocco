#pragma once

/**
 * @file SyllableSplitter.h
 * @brief Pure C++ rule-based English syllable splitter with explicit hyphen override.
 * 
 * Takes raw English sentences or hyphenated text and extracts individual syllables.
 * Explicit hyphens (e.g. "glo-ri-a") override rule-based heuristics.
 */

#include <string>
#include <vector>
#include <cctype>
#include <algorithm>

namespace tocco {
namespace SyllableSplitter {

/**
 * @brief Helper to check if a character is a vowel (case-insensitive).
 */
inline bool isVowel(char c) {
    char lower = std::tolower(static_cast<unsigned char>(c));
    return lower == 'a' || lower == 'e' || lower == 'i' || lower == 'o' || lower == 'u' || lower == 'y';
}

/**
 * @brief Split a single unhyphenated word into syllables using rule-based heuristics.
 * @param word Single word without hyphens or spaces.
 * @return Vector of syllable strings.
 */
inline std::vector<std::string> splitSingleWord(const std::string& word) {
    if (word.empty()) return {};
    if (word.length() <= 3) return { word };

    std::vector<std::string> syllables;
    std::string current;
    size_t len = word.length();

    for (size_t i = 0; i < len; ++i) {
        current += word[i];
        
        // Rule: Vowel-consonant-vowel split or suffix handling
        if (i > 0 && i < len - 1) {
            bool currVowel = isVowel(word[i]);
            bool nextVowel = isVowel(word[i + 1]);
            bool prevVowel = isVowel(word[i - 1]);

            // Double consonant split (e.g., "new-born", "let-ter")
            if (!currVowel && !nextVowel && std::tolower(word[i]) == std::tolower(word[i + 1]) && prevVowel) {
                syllables.push_back(current);
                current.clear();
            }
            // Vowel followed by consonant then vowel (V-C-V) split after vowel
            else if (currVowel && !nextVowel && i + 2 < len && isVowel(word[i + 2]) && std::tolower(word[i + 1]) != 'e') {
                syllables.push_back(current);
                current.clear();
            }
        }
    }

    if (!current.empty()) {
        if (!syllables.empty() && current.length() <= 2 && !isVowel(current[0])) {
            syllables.back() += current;
        } else {
            syllables.push_back(current);
        }
    }

    return syllables.empty() ? std::vector<std::string>{ word } : syllables;
}

/**
 * @brief Split input text (which may contain whitespace and explicit hyphens) into syllables.
 * @param input Raw text or hyphen-separated syllables.
 * @return Vector of syllable strings.
 */
inline std::vector<std::string> splitTextToSyllables(const std::string& input) {
    std::vector<std::string> result;
    if (input.empty()) return result;

    std::string currentWord;
    for (size_t i = 0; i <= input.length(); ++i) {
        char c = (i < input.length()) ? input[i] : ' ';
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') {
            if (!currentWord.empty()) {
                // If word contains explicit hyphens, split by hyphens
                if (currentWord.find('-') != std::string::npos) {
                    std::string token;
                    for (char ch : currentWord) {
                        if (ch == '-') {
                            if (!token.empty()) { result.push_back(token); token.clear(); }
                        } else {
                            token += ch;
                        }
                    }
                    if (!token.empty()) result.push_back(token);
                } else {
                    auto syllables = splitSingleWord(currentWord);
                    result.insert(result.end(), syllables.begin(), syllables.end());
                }
                currentWord.clear();
            }
        } else {
            currentWord += c;
        }
    }

    return result;
}

} // namespace SyllableSplitter
} // namespace tocco
