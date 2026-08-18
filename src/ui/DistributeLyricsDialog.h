#pragma once

/**
 * @file DistributeLyricsDialog.h
 * @brief GUI Wizard component for previewing and applying lyric distribution.
 * 
 * Provides an interactive text editor, live alignment preview, and Rule 21 honesty
 * status label before dispatching DistributeLyricsCommand.
 */

#include <juce_gui_basics/juce_gui_basics.h>
#include "state/LyricMapper.h"
#include "state/SyllableSplitter.h"
#include <functional>
#include <vector>

namespace tocco {

class DistributeLyricsDialog : public juce::Component, public juce::TableListBoxModel {
public:
    explicit DistributeLyricsDialog(const std::vector<NoteRef>& regionNotes);
    ~DistributeLyricsDialog() override = default;

    void resized() override;
    void paint(juce::Graphics& g) override;

    // TableListBoxModel implementation
    int getNumRows() override;
    void paintRowBackground(juce::Graphics& g, int rowNumber, int width, int height, bool rowIsSelected) override;
    void paintCell(juce::Graphics& g, int rowNumber, int columnId, int width, int height, bool rowIsSelected) override;

    std::function<void(const std::vector<std::string>& syllables)> onApply;
    std::function<void()> onCancel;

    const LyricMappingResult& getLastMappingResult() const { return mLastResult; }

private:
    void setupChildComponents();
    void updatePreview();

    std::vector<NoteRef> mNotes;
    LyricMappingResult mLastResult;

    juce::Label mHeaderLabel;
    juce::TextEditor mTextEditor;
    juce::Label mMessageLabel;
    juce::TableListBox mTable;
    juce::TextButton mApplyButton;
    juce::TextButton mCancelButton;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(DistributeLyricsDialog)
};


} // namespace tocco
