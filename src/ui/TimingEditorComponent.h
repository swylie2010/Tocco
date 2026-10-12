#pragma once
/* ---------------------------------------------------------------------------
   TimingEditorComponent.h -- F48 stage 2: the Timing editor a person can see.

   WHAT IT SHOWS. One take of one audio region, drawn against the song's bars
   and beats AS IT WILL SOUND with its timing edits: the waveform, thin marks
   where the recording's level jumps (detected transients -- never called
   beats), and a handle for every timing anchor. The region's two edges are
   anchors too, drawn as fixed.

   WHAT A PERSON DOES WITH IT.
   - Grab a transient mark and drop it on a beat: that moment of the recording
     is anchored there. One gesture, one undo step (AddTimingAnchorCommand).
   - Grab an anchor handle and move it (MoveTimingAnchorCommand, once, on
     release). While dragging, the waveform redraws where the audio WILL be;
     nothing is changed until the mouse is let go, and Escape puts it back.
   - Drag across the waveform (away from any mark) to select a PART, then press
     Slower or Faster ("-" / "+"): that part plays 5% slower or faster and what
     comes after it moves to make room, so the region grows or shrinks
     (SetTimingPartSpeedCommand -- Sowily's "slow that one part down").
   - The region's end handle can be dragged, and pinned: a pinned end keeps the
     region's length, squeezing what comes after an edit to fit instead.
   - QUANTIZE (stage 3). "Anchor clear transients" puts an anchor on every clear
     note where it sounds (no sound changes). Then pick a grid (or a kept groove),
     a strength and a swing, and press Preview: the anchors that would move are
     drawn as dashed markers where they would go, and the proposal starts playing.
     Listen: Original / Edited / Proposed switches what is heard at the same place
     in the song. Accept keeps it (one undo step); Discard throws it away; Restore
     earlier brings back the edits Reset or Accept set aside. Quantize works on
     the anchors inside the selected part, else the selected anchor, else all.
   - "Take groove from..." lists the other tracks; choosing one keeps its feel
     (MIDI notes directly; an audio track's transients are detected first) and
     selects that groove in place of the grid.
   - Drops snap to sixteenth notes; hold Alt to place freely.
   - Keyboard: Tab / Shift+Tab select anchors, "." / "," select transients,
     Enter anchors the selected transient where it sounds now, Left/Right nudge
     an anchor by 0.01 beat (Shift: a sixteenth), Delete removes it, P pins it.
   - Detect transients, at a sensitivity, on the JobQueue (TimingAnalysisJobs.h).
     Detection never edits anything, so detecting again cannot disturb anchors.

   HOW IT FITS. Every change goes through the stage-1 timing commands and the
   UndoStack, exactly the commands the agent's MCP tools run (CONVENTIONS
   section 2). Every sentence it shows about an anchor, a detection or a
   refusal comes from the one function that also answers the agent (Rule 21):
   timingAnchorReadout, transientSummary, validateTimingMap, the command's own
   error. Colours come from the active Finish (Finish.h).
   --------------------------------------------------------------------------- */

#include <juce_gui_basics/juce_gui_basics.h>
#include <engine/TimingAnalysisJobs.h>
#include <state/TimingCommands.h>
#include <state/UndoStack.h>
#include <functional>
#include <memory>
#include <string>

namespace MusiqueBox {

class AudioEngine;

class TimingEditorComponent : public juce::Component, private juce::Timer {
public:
    TimingEditorComponent(ProjectState& project, AudioEngine& engine, UndoStack& undoStack,
                          std::function<void()> onClose);
    ~TimingEditorComponent() override;

    /** Show this region's active take. Starts loading its waveform off the message thread. */
    void setRegion(const std::string& regionId);

    /** Re-read the take's anchors from the project (after an undo, or an agent's edit). */
    void refreshFromProject();

    /** Queue transient detection at the slider's sensitivity. False, with the reason on
        screen, when there is no recording to analyse. */
    bool detectTransients();

    /** Collect finished jobs into the editor. The timer calls this; a test calls it directly. */
    void collectFinishedJobs();

    void paint(juce::Graphics& g) override;
    void resized() override;
    void mouseDown(const juce::MouseEvent& e) override;
    void mouseDrag(const juce::MouseEvent& e) override;
    void mouseUp(const juce::MouseEvent& e) override;
    void mouseDoubleClick(const juce::MouseEvent& e) override;
    bool keyPressed(const juce::KeyPress& key) override;

    // ---- Read-back for tests and the control harness ----
    const std::string& regionId() const { return mRegionId; }
    const TimingMap& shownMap() const { return mMap; }
    const TransientAnalysis& transients() const { return mTransients; }
    bool hasWaveform() const { return !mPeaks.mins.empty(); }
    bool isDetecting() const { return mDetecting; }
    bool isDragging() const { return mDrag.kind != DragKind::None; }
    std::string selectedAnchorId() const { return mSelectedAnchorId; }
    int selectedTransientIndex() const { return mSelectedTransient; }
    juce::String readoutText() const { return mReadoutLine; }
    juce::String statusText() const { return mStatusLine; }
    const std::string& transientJobId() const { return mTransientJobId; }
    juce::Rectangle<int> waveformBounds() const { return mWaveArea; }
    juce::Rectangle<int> rulerBounds() const { return mRulerArea; }
    juce::Rectangle<int> readoutBounds() const { return mReadoutArea; }
    juce::Button& detectButton() { return mDetectButton; }
    juce::Button& pinButton() { return mPinButton; }
    juce::Button& removeButton() { return mRemoveButton; }
    juce::Button& resetButton() { return mResetButton; }
    juce::Button& slowerButton() { return mSlowerButton; }
    juce::Button& fasterButton() { return mFasterButton; }
    /** The selected part, as beat offsets inside the region; start == end when none. */
    std::pair<double, double> selectedPart() const { return {mPartStart, mPartEnd}; }
    bool hasSelectedPart() const { return mPartEnd > mPartStart; }
    /** Slow down (speed < 1) or speed up the selected part; false with the reason on screen. */
    bool changeSelectedPartSpeed(double speed);

    // ---- Stage 3: quantize, listen, keep ----
    juce::Button& anchorTransientsButton() { return mAnchorTransientsButton; }
    juce::Button& previewButton() { return mPreviewButton; }
    juce::Button& acceptButton() { return mAcceptButton; }
    juce::Button& discardButton() { return mDiscardButton; }
    juce::Button& restoreButton() { return mRestoreButton; }
    juce::Button& listenButton(TimingListen which);
    juce::ComboBox& gridBox() { return mGridBox; }
    juce::Slider& strengthSlider() { return mStrength; }
    juce::Slider& swingSlider() { return mSwing; }
    /** Anchor every CLEAR detected transient where it sounds (one command). */
    bool anchorClearTransients();
    /** Propose a quantize from the controls' settings (one command); the proposal plays. */
    bool previewQuantize();
    bool setListen(TimingListen which);
    bool acceptProposal();
    bool discardProposal();
    bool restoreEarlier();
    /** Keep a groove from another region (MIDI directly; audio after detection) and select it. */
    bool takeGrooveFrom(const std::string& referenceRegionId);
    /** The anchors a quantize will act on: inside the selected part, else the selected one, else all (empty list). */
    std::vector<std::string> quantizeTargetIds() const;
    const TimingMap& shownProposal() const { return mProposal; }
    TimingListen shownListen() const { return mListen; }
    juce::Button& closeButton() { return mCloseButton; }
    juce::Button& reverseButton() { return mReverseButton; }
    bool setReversed(bool reversed);
    juce::ComboBox& timingWindowBox() { return mTimingWindow; }
    juce::Slider& sensitivitySlider() { return mSensitivity; }
    /** Screen x of a beat offset inside the region, and back -- the one mapping draw and hit-test share. */
    float xForOffset(double offsetBeats) const;
    double offsetForX(float x) const;

private:
    enum class DragKind { None, Anchor, Transient, Part };
    struct DragState {
        DragKind kind{DragKind::None};
        int index{-1};              // anchor index, or transient index
        TimingMap startMap;         // what Escape puts back
        double offsetBeats{0.0};    // where the pointer has put it (region offset)
        double partAnchorOffset{0.0}; // a part drag: where it started
        bool moved{false};
        std::string refusal;        // non-empty: this position would be refused, and why
    };

    void timerCallback() override;
    bool collectTransientJob();
    bool collectWaveformJob();
    void layoutTopBar(juce::Rectangle<int> bar);
    void syncTarget();
    TimingMap effectiveMap() const;
    double snappedOffset(float x, bool free) const;
    int anchorAt(float x, float y) const;
    int transientAt(float x, float y) const;
    void beginDrag(DragKind kind, int index);
    void previewDragAt(double offsetBeats);
    TimingMap previewMapFor(double offsetBeats) const;
    TimingRegionFrame frameFor(const TimingMap& map) const;
    double viewLengthBeats() const;
    void paintPart(juce::Graphics& g) const;
    void paintProposal(juce::Graphics& g) const;
    void layoutQuantizeRows(juce::Rectangle<int>& area);
    void setUpQuantizeControls();
    void refreshGrooveChoices();
    bool collectGrooveJob();
    void showGrooveSourceMenu();
    const Take* shownTake() const;
    void finishDrag();
    void cancelDrag();
    bool runTimingCommand(std::unique_ptr<Command> cmd, std::string* createdId = nullptr);
    bool addAnchorAtSource(double sourceSeconds, double offsetBeats);
    bool nudgeSelected(double beats);
    bool removeSelected();
    bool togglePinSelected();
    bool resetTiming();
    bool selectNextAnchor(int direction);
    bool selectNextTransient(int direction);
    bool handleEditKeys(const juce::KeyPress& key);
    void updateReadout();
    juce::String selectionReadout() const;
    juce::String timingStatusSentence() const;
    void updateButtons();
    void paintRuler(juce::Graphics& g) const;
    void paintWaveform(juce::Graphics& g) const;
    void paintTransients(juce::Graphics& g) const;
    void paintAnchors(juce::Graphics& g) const;
    void paintReadout(juce::Graphics& g) const;

    ProjectState& mProject;
    AudioEngine& mEngine;
    UndoStack& mUndoStack;
    std::function<void()> mOnClose;

    std::string mRegionId;
    TimingEditorTarget mTarget;
    TimingMap mMap;                // the take's committed map, or the drag preview
    TransientAnalysis mTransients;
    WaveformPeaks mPeaks;
    std::shared_ptr<TransientMailbox> mTransientBox;
    std::shared_ptr<WaveformMailbox> mWaveformBox;
    std::string mTransientJobId;
    std::string mWaveformFile;     // the recording the peaks were loaded from
    bool mDetecting{false};
    bool mLoadingWaveform{false};
    bool mShownReversed{false}; // invalidates detected positions when source direction changes

    TimingMap mProposal;           // the take's proposal, drawn as dashed markers
    TimingListen mListen{TimingListen::Edited};
    std::string mVersionLine;      // timingVersionSentence, the same words the agent reads
    std::shared_ptr<TransientMailbox> mGrooveBox;  // an audio reference's transients, on their way
    std::string mGrooveRegionId;   // the reference being read
    std::string mSelectedAnchorId;
    int mSelectedTransient{-1};
    double mPartStart{0.0}, mPartEnd{0.0};   // the selected part, region beat offsets
    double mViewLength{0.0};       // beats the waveform's width shows; held still during a drag
    DragState mDrag;
    std::string mMessage;          // last refusal or problem, shown until the next action
    juce::String mReadoutLine;
    juce::String mStatusLine;

    juce::Rectangle<int> mTitleArea, mRulerArea, mWaveArea, mReadoutArea;
    juce::TextButton mDetectButton{"Detect transients"};
    juce::Label mSensitivityLabel{"sensitivity", "Sensitivity"};
    juce::Slider mSensitivity;
    juce::TextButton mPinButton{"Pin"};
    juce::TextButton mRemoveButton{"Remove anchor"};
    juce::TextButton mResetButton{"Reset timing"};
    juce::TextButton mSlowerButton{"Slower"};
    juce::TextButton mFasterButton{"Faster"};
    juce::Label mPartLabel{"part", "Selected part:"};
    juce::TextButton mAnchorTransientsButton{"Anchor clear transients"};
    juce::Label mQuantizeLabel{"quantize", "Quantize to:"};
    juce::ComboBox mGridBox;
    juce::Label mStrengthLabel{"strength", "Strength"};
    juce::Slider mStrength;
    juce::Label mSwingLabel{"swing", "Swing"};
    juce::Slider mSwing;
    juce::TextButton mPreviewButton{"Preview"};
    juce::TextButton mGrooveButton{"Take groove from..."};
    juce::Label mListenLabel{"listen", "Listen:"};
    juce::TextButton mListenOriginal{"Original"};
    juce::TextButton mListenEdited{"Edited"};
    juce::TextButton mListenProposed{"Proposed"};
    juce::TextButton mAcceptButton{"Accept"};
    juce::TextButton mDiscardButton{"Discard"};
    juce::TextButton mRestoreButton{"Restore earlier"};
    juce::TextButton mCloseButton{"Close"};
    juce::TextButton mReverseButton{"Reverse"};
    juce::ComboBox mTimingWindow;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(TimingEditorComponent)
};

} // namespace MusiqueBox
