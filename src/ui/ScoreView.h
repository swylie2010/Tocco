/** ScoreView edits notation through commands and sends immutable PDF snapshots to
    the shared job service. All visible updates remain on the message thread. */
#pragma once

#include <juce_gui_basics/juce_gui_basics.h>
#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <vrv/toolkit.h>
#include <memory>
#include <string>
#include <map>

namespace MusiqueBox {

class ScoreView : public juce::Component, public juce::ComboBox::Listener, public juce::Slider::Listener, public juce::Button::Listener, private juce::Timer {
public:
    // R20 s4: there was a two-argument convenience constructor here that
    // delegated with `*new UndoStack()` -- a leaked stack nobody owned, which
    // every score edit was routed into. It is deleted so the mistake cannot
    // recur: a ScoreView cannot be built without a real UndoStack.
    ScoreView(ProjectState& project, UndoStack& undoStack, std::function<void()> onCloseCallback);
    ~ScoreView() override;

    void paint(juce::Graphics& g) override;
    void resized() override;
    void visibilityChanged() override;

    void refreshScore();
    void printScore();
    /** Enqueue an immutable score snapshot; output is an external file, not an Undo edit. */
    void exportScoreTo(const juce::File& destination);
    /** Portable editable notation, through the same serializer as the agent route. */
    void exportMusicXml();

    // Listener callbacks
    void comboBoxChanged(juce::ComboBox* comboBox) override;
    void sliderValueChanged(juce::Slider* slider) override;
    void sliderDragStarted(juce::Slider* slider) override {}
    void sliderDragEnded(juce::Slider* slider) override;
    void buttonClicked(juce::Button* button) override;

    // Mouse & Keyboard overrides for notation editing
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;
    bool keyPressed(const juce::KeyPress& key) override;

    // Public test & interaction helper
    juce::Rectangle<float> getNoteComponentBounds(const std::string& noteId) const;
    const std::string& getActiveSelectedNoteId() const { return mActiveSelectedNoteId; }
    void setSelectedNoteId(const std::string& noteId);

private:
    void updatePageLabel();
    void loadVerovio();
    void renderCurrentPage();
    void timerCallback() override;

    void collectNoteBoundsFromDrawable(juce::Drawable* drawable, std::map<std::string, juce::Rectangle<float>>& outMap) const;
    juce::AffineTransform getPageTransform() const;
    std::string findClickedNoteId(const juce::Point<float>& compPos) const;
    void triggerDeleteSelectedNote();
    void triggerAddNote();
    void triggerChangeDuration(double lengthBeats);
    void triggerAccidental(int semitoneOffset);

    ProjectState& mProject;
    UndoStack* mUndoStack{ nullptr };
    std::function<void()> mOnClose;

    std::unique_ptr<vrv::Toolkit> mToolkit;
    bool mVerovioLoaded = false;
    std::string mCurrentSvg;
    std::unique_ptr<juce::Drawable> mCurrentDrawable;

    int mCurrentPage = 1;
    int mTotalPages = 1;
    double mZoomScale = 40.0; // Verovio scale option (default ~40)
    std::string mSelectedTrackId = ""; // empty = all tracks

    // Selected note tracking
    std::string mActiveSelectedNoteId;
    bool mIsDraggingNote{ false };
    juce::Point<float> mDragStartPos;
    int mDragStartPitch{ 60 };
    double mDragStartBeat{ 0.0 };

    // UI elements
    juce::TextButton mCloseButton{ "Close" };
    juce::TextButton mPrintButton{ "Print" };
    juce::TextButton mMusicXmlButton{ "MusicXML" };
    juce::TextButton mCancelExport{ "Cancel PDF" };
    juce::Label mExportStatus;
    std::vector<std::string> mExportJobs;
    juce::TextButton mPrevPageButton{ "<" };
    juce::TextButton mNextPageButton{ ">" };
    juce::Label mPageLabel;
    juce::ComboBox mTrackSelector;
    juce::Slider mZoomSlider;
    juce::Label mZoomLabel;

    // Notation Editing Palette Toolbar
    juce::TextButton mAddNoteBtn{ "+ Note" };
    juce::TextButton mDeleteNoteBtn{ "Delete" };
    juce::TextButton mDurWholeBtn{ "1/1" };
    juce::TextButton mDurHalfBtn{ "1/2" };
    juce::TextButton mDurQuarterBtn{ "1/4" };
    juce::TextButton mDurEighthBtn{ "1/8" };
    juce::TextButton mDurSixteenthBtn{ "1/16" };
    juce::TextButton mSharpBtn{ juce::String::fromUTF8("♯") };
    juce::TextButton mFlatBtn{ juce::String::fromUTF8("♭") };
    juce::TextButton mNaturalBtn{ juce::String::fromUTF8("♮") };
    
    std::unique_ptr<juce::FileChooser> mFileChooser;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(ScoreView)
};

} // namespace MusiqueBox
