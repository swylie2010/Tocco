/*
==============================================================================
    SongNotes.h -- F72 stage 3: the musician's own notes about a song.

    WHAT THEY ARE. Plain text the person writes: who played what, the lyric
    still being changed, "bridge needs a new chord". They are saved inside the
    song file and handed out beside an export as NOTES.txt.

    WHAT TOCCO DOES WITH THEM. Nothing beyond keeping them. No AI reads them,
    no field is filled in for the person, no author is invented. An empty note
    is a perfectly good note.

    ONE ROUTE. The window's Song Notes box and the agent's set_song_notes both
    run SetSongNotesCommand through the Undo stack, so a change is one Undo
    either way, and both are refused with the same sentence (Rule 21).
==============================================================================
*/
#pragma once

#include <state/Command.h>
#include <state/StateModels.h>
#include <juce_core/juce_core.h>

#include <string>

namespace MusiqueBox {

/** "" when `text` can be kept as song notes; otherwise the refusal every surface shows. */
inline std::string songNotesRefusal(const std::string& text) {
    if (text.size() > kSongNotesMaxBytes)
        return "Song notes are limited to " + std::to_string(kSongNotesMaxBytes / 1024)
            + " KB of text; these are " + std::to_string(text.size() / 1024) + " KB.";
    // A song file is UTF-8 JSON; bytes that are not text would not survive a save.
    if (!juce::CharPointer_UTF8::isValidString(text.c_str(), static_cast<int>(text.size())))
        return "Song notes must be ordinary text (UTF-8).";
    if (text.find('\0') != std::string::npos) return "Song notes must be ordinary text (no zero bytes).";
    return {};
}

/** Replaces the song's notes. One Undo puts the old notes back (the stack's snapshot does it). */
class SetSongNotesCommand : public Command {
public:
    explicit SetSongNotesCommand(std::string text) : mText(std::move(text)) {}

    bool execute(ProjectState& project) override {
        mError = songNotesRefusal(mText);
        if (!mError.empty()) return false;
        if (project.songNotes == mText) { mError = "The song notes already say exactly that."; return false; }
        project.songNotes = mText;
        return true;
    }
    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Edit Song Notes"; }
    std::string getErrorMessage() const override { return mError; }
    std::string getResultMessage() const override {
        return mText.empty() ? "Song notes cleared." : "Song notes saved with the song (" + std::to_string(mText.size()) + " bytes).";
    }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }

private:
    std::string mText;
    std::string mError;
};

} // namespace MusiqueBox
