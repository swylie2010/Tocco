/**
 * PianoRollEditor provides the MIDI note visual grid editing panel,
 * displaying a vertical scrollable piano keyboard and horizontal beat ruler
 * with note mutation mouse gestures.
 */
#pragma once
#include <juce_gui_basics/juce_gui_basics.h>
#include <state/StateModels.h>
#include <state/UndoStack.h>
#include <ui/TimelineTransform.h>

namespace MusiqueBox {

class AudioEngine;

class PianoRollEditor : public juce::Component,
                        public juce::Button::Listener,
                        public juce::ScrollBar::Listener {
public:
    PianoRollEditor(ProjectState& project, AudioEngine& engine, UndoStack& undoStack, std::function<void()> onCloseCallback);
    ~PianoRollEditor() override;

    void setRegion(const std::string& trackId, const std::string& regionId);
    void setSnapFunction(std::function<double(double)> snapFunction) { mSnapFunction = snapFunction; }
    void setOnDistributeLyrics(std::function<void(const std::string& regionId)> cb) { mOnDistributeLyrics = cb; }
    void updateCentsInspectorFromSelection();

    // --- Public Getters for Testing ---
    juce::ComboBox& getQuantizeGridCombo() { return mQuantizeGridCombo; }
    juce::ComboBox& getTuningCombo() { return mTuningCombo; }
    juce::Slider& getCentsInspectorSlider() { return mCentsInspectorSlider; }
    std::vector<std::string>& getSelectedNoteIds() { return mSelectedNoteIds; }
    juce::TextButton& getQuantizeButton() { return mQuantizeButton; }
    juce::TextButton& getTransposeUpButton() { return mTransposeUpButton; }
    juce::TextButton& getTransposeDownButton() { return mTransposeDownButton; }
    juce::TextButton& getTransposeOctaveUpButton() { return mTransposeOctaveUpButton; }
    juce::TextButton& getTransposeOctaveDownButton() { return mTransposeOctaveDownButton; }
    juce::TextButton& getDrawToolButton() { return mDrawToolButton; }
    juce::TextButton& getSelectToolButton() { return mSelectToolButton; }
    bool isDrawToolActive() const { return mDrawToolActive; }
    juce::Component& getNoteCanvas() { return mCanvas; }
    juce::Component& getControllerLane() { return mVelocityLane; }
    juce::ComboBox& getLaneSelector() { return mLaneSelector; }

    // --- Component overrides ---
    void paint(juce::Graphics& g) override;
    void resized() override;
    void buttonClicked(juce::Button* button) override;
    void scrollBarMoved (juce::ScrollBar* scrollBarOrSlider, double newScrollPosition) override;
    bool keyPressed(const juce::KeyPress& key) override;
    void visibilityChanged() override;

    void updatePlayheadPosition();

    // --- Mouse interaction ---
    void mouseDown(const juce::MouseEvent& event) override;
    void mouseDrag(const juce::MouseEvent& event) override;
    void mouseUp(const juce::MouseEvent& event) override;

private:
    struct DraggedNote {
        std::string noteId;
        double originalStartBeat{0.0};
        double originalLengthBeats{1.0};
        int originalPitch{60};
    };

    struct DragState {
        std::vector<DraggedNote> notes;
        std::vector<MidiNote> preview;
        bool isResizing{false};
        double dragStartBeat{0.0};
        int dragStartPitch{60};
    };

    // --- Setup helpers ---
    void initEditingDepthToolbar();

    // --- Drawing helpers ---
    void drawGrid(juce::Graphics& g);
    void drawKeyboard(juce::Graphics& g);
    void drawNotes(juce::Graphics& g);
    void drawRuler(juce::Graphics& g);

    // --- Coordination helpers ---
    float getNoteY(int pitch) const;
    int getPitchAtY(float y) const;
    float getBeatX(double beat) const;
    double getBeatAtX(float x) const;
    juce::Rectangle<float> getNoteRect(const MidiNote& note) const;
    std::string getClickedNoteId(const juce::MouseEvent& event) const;
    bool isOverNoteRightEdge(const juce::MouseEvent& event, const MidiNote& note) const;

    // --- Mutation triggers ---
    void triggerAddNote(double beat, int pitch);
    void triggerUpdateNoteDrag(const juce::MouseEvent& event);
    void triggerDeleteNote(const std::string& noteId);
    void triggerQuantizeRegion();
    void triggerTransposeRegion(int semitones);
    /** Local clipboard UI delegates the actual paste to the shared batch command. */
    bool handleNoteClipboard(const juce::KeyPress& key);
    void pasteSelectedNotes();
    void nudgeSelectedNotes(double beats, int semitones);
    void auditionSelection();
    void stopNoteAudition();
    double gridBeatsForComboId(int id) const;

    // --- Lyric Editing Helpers ---
    void startLyricEditing(const std::string& noteId, const juce::Rectangle<int>& bounds);
    void commitLyricEditing(bool nextNote);
    void cancelLyricEditing();

    // --- References & Selection ---
    ProjectState& mProject;
    AudioEngine& mEngine;
    UndoStack& mUndoStack;
    std::function<void()> mOnClose;
    std::function<void(const std::string& regionId)> mOnDistributeLyrics;


    std::string mTrackId;
    std::string mRegionId;

    // --- Layout bounds ---
    const float mKeyboardWidth = 60.0f;
    const float mRulerHeight = 30.0f;
    const float mNoteHeight = 20.0f;
    TimelineTransform mTimelineTransform;

    // --- Widgets ---
    juce::TextButton mBackButton{"Back to Timeline"};
    juce::Viewport mViewport;

    // --- Editing Depth Toolbar (Phase 5): whole-region quantize + transpose.
    // Both dispatch exactly one Command per click; there is no live-drag
    // preview because there is no drag gesture, just a discrete action.
    juce::ComboBox mQuantizeGridCombo;
    juce::ComboBox mTuningCombo;
    juce::Label mCentsLabel{"Cents:", "Cents:"};
    juce::Slider mCentsInspectorSlider;
    juce::Slider mQuantizeAmountSlider;
    juce::ComboBox mLaneSelector;
    juce::TextButton mQuantizeButton{"Quantize"};
    juce::TextButton mTransposeOctaveDownButton{"-12"};
    juce::TextButton mTransposeDownButton{"-1"};
    juce::TextButton mTransposeUpButton{"+1"};
    juce::TextButton mTransposeOctaveUpButton{"+12"};
    juce::TextButton mDrawToolButton{juce::String::fromUTF8("✏ Draw")};
    juce::TextButton mSelectToolButton{juce::String::fromUTF8("▭ Select")};
    juce::TextButton mScaleSnapButton{"Scale Snap"};
    juce::ToggleButton mQuantizeLengths{"Ends too"};
    juce::ToggleButton mAuditionOnEdit{"Hear edits"};
    std::shared_ptr<bool> mAuditionAlive = std::make_shared<bool>(true);
    std::string mAuditionJob;
    std::string mAuditionLabel = "Piano roll " + juce::Uuid().toString().toStdString();
    bool mDrawToolActive{true};
    bool mScaleSnapActive{false};
    
    // Internal canvas scroll component
    class GridCanvas : public juce::Component {
    public:
        GridCanvas(PianoRollEditor& parent) : mParent(parent) {}
        void paint(juce::Graphics& g) override { mParent.drawGrid(g); mParent.drawNotes(g); }
        void mouseDown(const juce::MouseEvent& event) override { mParent.mouseDown(event); }
        void mouseDrag(const juce::MouseEvent& event) override { mParent.mouseDrag(event); }
        void mouseUp(const juce::MouseEvent& event) override { mParent.mouseUp(event); }
    private:
        PianoRollEditor& mParent;
    } mCanvas;

    // Velocity lane component at the bottom
    class VelocityLane : public juce::Component {
    public:
        VelocityLane(PianoRollEditor& parent) : mParent(parent) {}
        void paint(juce::Graphics& g) override;
        void mouseDown(const juce::MouseEvent& event) override;
        void mouseDrag(const juce::MouseEvent& event) override;
        void mouseUp(const juce::MouseEvent& event) override;
        /** Discard an unfinished lane gesture when the editor closes or switches. */
        void cancelGesture() { mActiveVelocityNoteId.clear(); mActiveControllerEventId.clear(); }
    private:
        std::string mActiveVelocityNoteId;
        float mPreviewVelocity{0.8f};
        std::string mActiveControllerEventId;
        float mPreviewControllerValue{0.0f};
        double mPreviewControllerBeat{0.0};
        PianoRollEditor& mParent;
    } mVelocityLane;

    DragState mDrag;

    // Selection box state
    bool mIsSelectingBox{false};
    juce::Point<float> mSelectionStart;
    juce::Rectangle<float> mBoxSelectRect;
    std::vector<std::string> mSelectedNoteIds;
    std::function<double(double)> mSnapFunction;
    double snapBeat(double beat) const;
    float mLastPlayheadX{-1.0f};

    std::unique_ptr<juce::TextEditor> mActiveLyricEditor;
    std::string mEditingLyricNoteId;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(PianoRollEditor)
};

} // namespace MusiqueBox
