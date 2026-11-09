/**
 * RecordingWordsCommand.h -- put a recording's words into the song, as one undoable step (Hearing H2, part 2).
 *
 * WHY: hear_words only reads; it never changes the song (plan rule 3). Once the person has checked
 * the words, they belong in the song so every later reader (an AI, the sound check, export) sees
 * the words the person agreed to, not a machine's guess. Rule 2 says every result names its source,
 * so the words travel with a line saying where they came from.
 *
 * How the parts fit: both doors build the same command. The person's door is "Words..." on an audio
 * region's right-click menu (MainComponent); the AI's door is the MCP tool set_recording_words.
 * Each door composes the source line itself with `recordingWordsSource` (state/WordsReading.h), so a
 * caller can say which door and whether the words came from a reading, but can never write its own
 * claim about where they came from. Undo puts back the words and the source exactly as they were.
 */
#pragma once
#include <state/CommandVocabulary.h>

#include <string>

namespace MusiqueBox {

/** Longest words text a recording may hold: about twenty minutes of fast singing, many times over. */
constexpr size_t kMaxRecordingWordsChars = 20000;

/** "" when `words` may be stored; otherwise why not. Newlines and tabs are kept; other control characters refused. */
inline std::string recordingWordsProblem(const std::string& words) {
    if (words.size() > kMaxRecordingWordsChars)
        return "Those words are " + std::to_string(words.size()) + " characters; a recording holds at most "
               + std::to_string(kMaxRecordingWordsChars) + ".";
    for (unsigned char c : words)
        if (c < 0x20 && c != '\n' && c != '\t' && c != '\r')
            return "The words contain a control character (code " + std::to_string(static_cast<int>(c)) + "); send plain text.";
    return "";
}

class SetRecordingWordsCommand : public DescriptiveCommand {
public:
    /** `words` "" clears them (and their source). `source` is composed by the door, never by the caller. */
    SetRecordingWordsCommand(std::string regionId, std::string words, std::string source)
        : mRegionId(std::move(regionId)), mWords(std::move(words)), mSource(std::move(source)) {}
    std::string getName() const override { return "Set Recording Words"; }
    std::string getResultMessage() const override { return mResult; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }
    size_t approxMemoryBytes() const override { return mWords.size() + mBeforeWords.size() + mSource.size() + mBeforeSource.size(); }

    bool execute(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) { mErrorMsg = "There is no region " + mRegionId + "."; return false; }
        if (region->type != RegionType::Audio) {
            mErrorMsg = "Region " + mRegionId + " is not a recording. Words on notes go in with Distribute Lyrics or set_note_lyrics.";
            return false;
        }
        if (track->editLocked) { mErrorMsg = "Track \"" + track->name + "\" is locked, so its words cannot change."; return false; }
        if (const auto problem = recordingWordsProblem(mWords); !problem.empty()) { mErrorMsg = problem; return false; }
        std::string clean;   // Windows line ends become plain newlines, so the same words always compare equal
        for (char c : mWords) if (c != '\r') clean += c;
        mBeforeWords = region->lyrics; mBeforeSource = region->lyricsSource;
        region->lyrics = clean;
        region->lyricsSource = clean.empty() ? "" : mSource;
        mResult = clean.empty() ? "The words of region " + mRegionId + " were cleared. Ctrl+Z (or undo) puts them back."
                                : "Words set on region " + mRegionId + ". Source recorded: " + mSource + " Ctrl+Z (or undo) takes them out.";
        return true;
    }

    bool undo(ProjectState& project) override {
        auto [track, region] = findRegion(project, mRegionId);
        if (!region) return false;
        region->lyrics = mBeforeWords; region->lyricsSource = mBeforeSource;
        return true;
    }

private:
    std::string mRegionId, mWords, mSource, mBeforeWords, mBeforeSource, mResult;
};

} // namespace MusiqueBox
