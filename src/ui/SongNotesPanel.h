/*
==============================================================================
    SongNotesPanel.h -- F72 stage 3: File > Song Notes...

    A plain text box for the musician's own notes about the song, and three
    buttons: Save (one Undo step, through SetSongNotesCommand -- the agent's
    set_song_notes runs the same command), Export as Text... (writes NOTES.txt
    where the person chooses), and Close. Nothing in this window writes words
    of its own into the notes.

    Text is 18 px: this window is for reading and writing, so it is never the
    small print.
==============================================================================
*/
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <functional>
#include <string>

namespace MusiqueBox {

class SongNotesPanel : public juce::Component {
public:
    /** onSave returns "" when kept, otherwise the refusal to show. onExport opens a folder chooser. */
    SongNotesPanel(const std::string& notes, std::function<std::string(const std::string&)> onSave,
                   std::function<void(const std::string&)> onExport)
        : mOnSave(std::move(onSave)), mOnExport(std::move(onExport)) {
        mEditor.setMultiLine(true, true);
        mEditor.setReturnKeyStartsNewLine(true);
        mEditor.setScrollbarsShown(true);
        mEditor.setFont(juce::Font(18.0f));
        mEditor.setText(juce::String::fromUTF8(notes.c_str()), false);
        mEditor.setTextToShowWhenEmpty("Anything you want to remember about this song: who played what, "
                                       "the lyric you are still changing, what to fix next.", juce::Colours::grey);
        mHint.setText("Saved inside the song file. Finish Song and Archive put a copy in NOTES.txt.",
                      juce::dontSendNotification);
        mHint.setFont(juce::Font(16.0f));
        mSave.onClick = [this] { save(); };
        mExport.onClick = [this] { if (mOnExport) mOnExport(mEditor.getText().toStdString()); };
        mClose.onClick = [this] { if (auto* dw = findParentComponentOfClass<juce::DialogWindow>()) dw->exitModalState(0); };
        for (auto* c : std::initializer_list<juce::Component*>{&mEditor, &mHint, &mSave, &mExport, &mClose}) addAndMakeVisible(c);
        setSize(640, 480);
    }

    void resized() override {
        auto area = getLocalBounds().reduced(14);
        auto buttons = area.removeFromBottom(40);
        mClose.setBounds(buttons.removeFromRight(110));
        buttons.removeFromRight(10);
        mExport.setBounds(buttons.removeFromRight(170));
        buttons.removeFromRight(10);
        mSave.setBounds(buttons.removeFromRight(110));
        area.removeFromBottom(8);
        mHint.setBounds(area.removeFromBottom(26));
        mEditor.setBounds(area);
    }

    /** What the box says now (tests read it). */
    std::string text() const { return mEditor.getText().toStdString(); }

private:
    void save() {
        const auto refusal = mOnSave ? mOnSave(mEditor.getText().toStdString()) : std::string("Nothing to save to.");
        mHint.setText(refusal.empty() ? "Saved with the song. Ctrl+Z puts the old notes back." : juce::String(refusal),
                      juce::dontSendNotification);
    }

    juce::TextEditor mEditor;
    juce::Label mHint;
    juce::TextButton mSave{"Save"}, mExport{"Export as Text..."}, mClose{"Close"};
    std::function<std::string(const std::string&)> mOnSave;
    std::function<void(const std::string&)> mOnExport;
};

} // namespace MusiqueBox
