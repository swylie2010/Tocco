/**
 * SongFeelCommand.h -- R39: the person says how the song walks. One undoable step.
 *
 * Sowily, 2026-11-12: "I think it is safe to ask if it unable to determine." This is where the answer lands, from the
 * window's question or from an AI that asked the person. It changes only the song's feel: never the tempo, the grid
 * or a note. "not_known" clears the person's word, so the drums' reading is used again.
 */
#pragma once

#include "state/Command.h"
#include "state/SongFeel.h"
#include "state/StateModels.h"

namespace MusiqueBox {

class SetSongFeelCommand : public DescriptiveCommand {
public:
    /** `feel`: "normal", "half_time", "double_time", or "not_known" to clear the person's word. */
    explicit SetSongFeelCommand(std::string feel) : mFeel(std::move(feel)) {}

    bool execute(ProjectState& project) override {
        if (mFeel != "not_known" && !song_feel::isFeel(mFeel)) {   // refused, never guessed at
            mErrorMsg = "The feel must be normal, half_time, double_time or not_known (got '" + mFeel + "').";
            return false;
        }
        mOld = project.songFeel;
        project.songFeel = mFeel == "not_known" ? "" : mFeel;
        mResult = song_feel::feelLine(project) + " Tempo and notes are unchanged.";
        return true;
    }

    bool undo(ProjectState& project) override { project.songFeel = mOld; return true; }
    std::string getName() const override { return "Set Song Feel"; }
    std::string getResultMessage() const override { return mResult; }

private:
    std::string mFeel, mOld, mResult;
};

} // namespace MusiqueBox
