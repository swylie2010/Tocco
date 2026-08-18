#include "ui/DistributeLyricsDialog.h"
#include "theory/MusicTheory.h"

namespace tocco {

static std::string formatPitchName(int pitch) {
    static const char* const kNames[] = { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    int octave = (pitch / 12) - 1;
    int noteIdx = pitch % 12;
    if (noteIdx < 0) noteIdx += 12;
    return std::string(kNames[noteIdx]) + std::to_string(octave);
}

DistributeLyricsDialog::DistributeLyricsDialog(const std::vector<NoteRef>& regionNotes)
    : mNotes(regionNotes), mTable("LyricPreviewTable", this), mApplyButton("Apply"), mCancelButton("Cancel")
{
    setupChildComponents();
    updatePreview();
    setSize(520, 480);
}

void DistributeLyricsDialog::setupChildComponents() {
    mHeaderLabel.setText("Distribute Lyrics to Region", juce::dontSendNotification);
    mHeaderLabel.setFont(juce::Font(16.0f, juce::Font::bold));
    addAndMakeVisible(mHeaderLabel);

    mTextEditor.setMultiLine(true);
    mTextEditor.setReturnKeyStartsNewLine(false);
    mTextEditor.setText("glo-ri-a in ex-cel-sis");
    mTextEditor.onTextChange = [this]() { updatePreview(); };
    addAndMakeVisible(mTextEditor);

    mMessageLabel.setFont(juce::Font(12.0f));
    addAndMakeVisible(mMessageLabel);

    mTable.getHeader().addColumn("Note #", 1, 55);
    mTable.getHeader().addColumn("Pitch", 2, 60);
    mTable.getHeader().addColumn("Start Beat", 3, 75);
    mTable.getHeader().addColumn("Assigned Syllable", 4, 150);
    mTable.getHeader().addColumn("Status / Melisma", 5, 140);
    mTable.setRowHeight(22);
    addAndMakeVisible(mTable);

    mApplyButton.onClick = [this]() {
        if (onApply) {
            auto syllables = SyllableSplitter::splitTextToSyllables(mTextEditor.getText().toStdString());
            onApply(syllables);
        }
    };
    addAndMakeVisible(mApplyButton);

    mCancelButton.onClick = [this]() {
        if (onCancel) onCancel();
    };
    addAndMakeVisible(mCancelButton);
}

int DistributeLyricsDialog::getNumRows() {
    return static_cast<int>(mNotes.size());
}

void DistributeLyricsDialog::paintRowBackground(juce::Graphics& g, int rowNumber, int width, int height, bool rowIsSelected) {
    if (rowNumber % 2 == 0) {
        g.fillAll(juce::Colour(0xff2a2a30));
    } else {
        g.fillAll(juce::Colour(0xff222226));
    }
}

void DistributeLyricsDialog::paintCell(juce::Graphics& g, int rowNumber, int columnId, int width, int height, bool rowIsSelected) {
    if (rowNumber < 0 || rowNumber >= static_cast<int>(mNotes.size())) return;

    const auto& note = mNotes[static_cast<size_t>(rowNumber)];
    std::string cellText;
    juce::Colour textColor = juce::Colour(0xffe2e8f0);

    const LyricAssignment* assign = nullptr;
    if (rowNumber < static_cast<int>(mLastResult.assignments.size())) {
        assign = &mLastResult.assignments[static_cast<size_t>(rowNumber)];
    }

    if (columnId == 1) { // Note #
        cellText = "#" + std::to_string(rowNumber + 1);
    } else if (columnId == 2) { // Pitch
        cellText = formatPitchName(note.pitch);
    } else if (columnId == 3) { // Start Beat
        char buf[32];
        snprintf(buf, sizeof(buf), "%.2f", note.startBeat);
        cellText = buf;
    } else if (columnId == 4) { // Assigned Syllable
        if (assign && !assign->isMelisma) {
            cellText = assign->syllable;
        } else if (assign && assign->isMelisma) {
            cellText = "-";
            textColor = juce::Colours::orange;
        } else {
            cellText = "(Unassigned)";
            textColor = juce::Colours::red;
        }
    } else if (columnId == 5) { // Status / Melisma
        if (assign && assign->isMelisma) {
            cellText = "Melisma (Held)";
            textColor = juce::Colours::orange;
        } else if (assign && !assign->syllable.empty()) {
            cellText = "Assigned";
            textColor = juce::Colours::lightgreen;
        } else {
            cellText = "No Syllable";
            textColor = juce::Colours::red;
        }
    }

    g.setColour(textColor);
    g.setFont(juce::Font(12.0f));
    g.drawText(cellText, 5, 0, width - 10, height, juce::Justification::centredLeft);
}

void DistributeLyricsDialog::updatePreview() {
    auto text = mTextEditor.getText().toStdString();
    auto syllables = SyllableSplitter::splitTextToSyllables(text);
    mLastResult = mapSyllablesToNotes(mNotes, syllables);

    mMessageLabel.setText(mLastResult.message, juce::dontSendNotification);
    if (!mLastResult.exact && mLastResult.syllableCount > mLastResult.noteCount) {
        mMessageLabel.setColour(juce::Label::textColourId, juce::Colours::orange);
    } else {
        mMessageLabel.setColour(juce::Label::textColourId, juce::Colours::lightgreen);
    }

    mTable.updateContent();
    mTable.repaint();
}

void DistributeLyricsDialog::resized() {
    auto area = getLocalBounds().reduced(15);
    mHeaderLabel.setBounds(area.removeFromTop(24));
    area.removeFromTop(8);

    mTextEditor.setBounds(area.removeFromTop(60));
    area.removeFromTop(8);

    mMessageLabel.setBounds(area.removeFromTop(36));
    area.removeFromTop(8);

    auto btnRow = area.removeFromBottom(30);
    mCancelButton.setBounds(btnRow.removeFromRight(100));
    btnRow.removeFromRight(10);
    mApplyButton.setBounds(btnRow.removeFromRight(100));

    area.removeFromBottom(8);
    mTable.setBounds(area);
}

void DistributeLyricsDialog::paint(juce::Graphics& g) {
    g.fillAll(juce::Colour(0xff222226));
    g.setColour(juce::Colour(0xff3a3a40));
    g.drawRect(getLocalBounds(), 1);
}

} // namespace tocco

