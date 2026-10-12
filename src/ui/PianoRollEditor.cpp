/**
 * PianoRollEditor implementation rendering the visual MIDI note canvas,
 * handling note coordinate grid projections and interactive mouse drag edits.
 */
#include <ui/PianoRollEditor.h>
#include <ui/MetalLookAndFeel.h>
#include <engine/AudioEngine.h>
#include <engine/NoteAudition.h>
#include <state/CommandVocabulary.h>
#include <theory/MusicTheory.h>

namespace MusiqueBox {

inline bool isMidiNoteBlackKey(int noteNumber) {
    int note = noteNumber % 12;
    return (note == 1 || note == 3 || note == 6 || note == 8 || note == 10);
}

inline Region* getActiveRegion(ProjectState& project, const std::string& trackId, const std::string& regionId) {
    auto* track = findTrack(project, trackId);
    if (!track) return nullptr;
    for (auto& r : track->regions) {
        if (r.id == regionId) return &r;
    }
    return nullptr;
}

class LyricTextEditor : public juce::TextEditor {
public:
    LyricTextEditor(std::function<void(bool)> onCommit, std::function<void()> onCancel)
        : mOnCommit(onCommit), mOnCancel(onCancel) {}
        
    bool keyPressed(const juce::KeyPress& key) override {
        if (key.getKeyCode() == juce::KeyPress::tabKey || key.getKeyCode() == juce::KeyPress::returnKey) {
            if (mOnCommit) mOnCommit(true);
            return true;
        }
        if (key.getKeyCode() == juce::KeyPress::escapeKey) {
            if (mOnCancel) mOnCancel();
            return true;
        }
        return juce::TextEditor::keyPressed(key);
    }
    
    void focusLost(FocusChangeType cause) override {
        juce::TextEditor::focusLost(cause);
        if (mOnCommit) mOnCommit(false);
    }
    
    void clearCallbacks() {
        mOnCommit = nullptr;
        mOnCancel = nullptr;
    }

private:
    std::function<void(bool)> mOnCommit;
    std::function<void()> mOnCancel;
};


PianoRollEditor::PianoRollEditor(ProjectState& project, AudioEngine& engine, UndoStack& undoStack, std::function<void()> onCloseCallback)
    : mProject(project), mEngine(engine), mUndoStack(undoStack), mOnClose(onCloseCallback), mCanvas(*this), mVelocityLane(*this) {
    mTimelineTransform.pixelsPerBeat = 80.0f;
    mTimelineTransform.timelineStartX = 0.0f;
    
    mBackButton.addListener(this);
    addAndMakeVisible(mBackButton);
    mViewport.setViewedComponent(&mCanvas);
    addAndMakeVisible(mViewport);
    mViewport.getVerticalScrollBar().addListener(this);
    mViewport.getHorizontalScrollBar().addListener(this);

    addAndMakeVisible(mVelocityLane);

    mLaneSelector.addItem("Velocity", 1);
    mLaneSelector.addItem("Sustain", 2);
    mLaneSelector.addItem("PitchBend", 3);
    mLaneSelector.addItem("Lyrics", 4);
    for (int cc = 0; cc < 128; ++cc)
        mLaneSelector.addItem("CC " + juce::String(cc), 100 + cc);
    mLaneSelector.setSelectedId(1, juce::dontSendNotification);
    mLaneSelector.onChange = [this]() {
        cancelLyricEditing();
        mVelocityLane.repaint();
    };
    addAndMakeVisible(mLaneSelector);

    initEditingDepthToolbar();
    addAndMakeVisible(mAuditionOnEdit); addAndMakeVisible(mQuantizeLengths);
    mAuditionOnEdit.setTooltip("Audition the edited note with this track's instrument. Stops when this editor closes.");
    mAuditionOnEdit.onClick = [this] { if (!mAuditionOnEdit.getToggleState()) stopNoteAudition(); };
    mQuantizeLengths.setTooltip("Also snap performed note ends. Off preserves note lengths.");
    mQuantizeButton.setTooltip("Quantize selected notes; with no selection, quantize all notes in this region.");

    setWantsKeyboardFocus(true);
}

void PianoRollEditor::initEditingDepthToolbar() {
    mQuantizeGridCombo.addItem("Snap: 1/4", 1);
    mQuantizeGridCombo.addItem("Snap: 1/8", 2);
    mQuantizeGridCombo.addItem("Snap: 1/16", 3);
    mQuantizeGridCombo.addItem("Snap: 1/8 Triplet", 4);
    mQuantizeGridCombo.setSelectedId(3, juce::dontSendNotification);
    addAndMakeVisible(mQuantizeGridCombo);
    mQuantizeGridCombo.getProperties().set("isSnap", true);

    const auto& tunings = getAvailableTunings();
    for (size_t i = 0; i < tunings.size(); ++i) {
        mTuningCombo.addItem(tunings[i].name, static_cast<int>(i + 1));
    }
    mTuningCombo.setSelectedId(1, juce::dontSendNotification);
    mTuningCombo.onChange = [this]() {
        int id = mTuningCombo.getSelectedId();
        const auto& avail = getAvailableTunings();
        if (id >= 1 && id <= static_cast<int>(avail.size())) {
            std::string selectedKey = avail[id - 1].key;
            if (mProject.projectTuning != selectedKey) {
                mUndoStack.executeCommand(std::make_unique<SetProjectTuningCommand>(selectedKey), mProject);
            }
        }
    };
    addAndMakeVisible(mTuningCombo);

    mCentsLabel.setFont(juce::Font(10.0f, juce::Font::bold));
    mCentsLabel.setJustificationType(juce::Justification::centredRight);
    addAndMakeVisible(mCentsLabel);

    mCentsInspectorSlider.setSliderStyle(juce::Slider::IncDecButtons);
    mCentsInspectorSlider.setRange(-1200.0, 1200.0, 1.0);
    mCentsInspectorSlider.setValue(0.0, juce::dontSendNotification);
    mCentsInspectorSlider.setTextBoxStyle(juce::Slider::TextBoxLeft, false, 48, 18);
    mCentsInspectorSlider.setTextValueSuffix(juce::String::fromUTF8(" ¢"));
    mCentsInspectorSlider.setTooltip(juce::String::fromUTF8("Selected Note Cents Offset (-1200¢ to +1200¢)"));
    mCentsInspectorSlider.onValueChange = [this]() {
        auto* reg = getActiveRegion(mProject, mTrackId, mRegionId);
        if (!reg) return;
        double newCents = mCentsInspectorSlider.getValue();
        for (const auto& noteId : mSelectedNoteIds) {
            auto noteIt = std::find_if(reg->midiNotes.begin(), reg->midiNotes.end(),
                                       [&](const MidiNote& n) { return n.id == noteId; });
            if (noteIt != reg->midiNotes.end() && std::abs(noteIt->pitchOffsetCents - newCents) > 0.01) {
                mUndoStack.executeCommand(std::make_unique<UpdateMidiNoteCommand>(
                    noteIt->id, noteIt->pitch, noteIt->startBeat, noteIt->lengthBeats, noteIt->velocity, newCents), mProject);
            }
        }
        mCanvas.repaint();
    };
    addAndMakeVisible(mCentsInspectorSlider);

    mQuantizeAmountSlider.setRange(0.0, 1.0, 0.05);
    mQuantizeAmountSlider.setValue(1.0, juce::dontSendNotification);
    mQuantizeAmountSlider.setSliderStyle(juce::Slider::LinearHorizontal);
    mQuantizeAmountSlider.setTextBoxStyle(juce::Slider::NoTextBox, false, 0, 0);
    mQuantizeAmountSlider.setTooltip("Quantize Strength (0% - 100%)");
    addAndMakeVisible(mQuantizeAmountSlider);

    for (auto* b : { &mQuantizeButton, &mTransposeOctaveDownButton, &mTransposeDownButton,
                     &mTransposeUpButton, &mTransposeOctaveUpButton }) {
        b->addListener(this);
        addAndMakeVisible(*b);
    }

    mDrawToolButton.addListener(this);
    mSelectToolButton.addListener(this);
    addAndMakeVisible(mDrawToolButton);
    addAndMakeVisible(mSelectToolButton);

    mScaleSnapButton.addListener(this);
    addAndMakeVisible(mScaleSnapButton);

    mDrawToolButton.getProperties().set("metalStyle", "activeTool");
    mSelectToolButton.getProperties().set("metalStyle", "");
    mScaleSnapButton.getProperties().set("metalStyle", "");
    mDrawToolActive = true;
    mScaleSnapActive = false;
}

PianoRollEditor::~PianoRollEditor() {
    stopNoteAudition();
    mViewport.getVerticalScrollBar().removeListener(this);
    mViewport.getHorizontalScrollBar().removeListener(this);
}

void PianoRollEditor::setRegion(const std::string& trackId, const std::string& regionId) {
    stopNoteAudition();
    mDrag = {}; mIsSelectingBox = false; mVelocityLane.cancelGesture();
    mTrackId = trackId;
    mRegionId = regionId;
    auto* reg = getActiveRegion(mProject, mTrackId, mRegionId);
    if (reg) {
        float h = 128.0f * mNoteHeight;
        float w = static_cast<float>(reg->lengthBeats) * mTimelineTransform.pixelsPerBeat;
        mCanvas.setSize(static_cast<int>(w), static_cast<int>(h));
        mViewport.setViewPosition(0, static_cast<int>(getNoteY(60) - mViewport.getHeight() / 2));
        mSelectedNoteIds.clear();
        updateCentsInspectorFromSelection();

        const auto& tunings = getAvailableTunings();
        for (size_t i = 0; i < tunings.size(); ++i) {
            if (tunings[i].key == mProject.projectTuning) {
                mTuningCombo.setSelectedId(static_cast<int>(i + 1), juce::dontSendNotification);
                break;
            }
        }
    }
}

void PianoRollEditor::updateCentsInspectorFromSelection() {
    auto* reg = getActiveRegion(mProject, mTrackId, mRegionId);
    if (!reg || mSelectedNoteIds.empty()) {
        mCentsInspectorSlider.setValue(0.0, juce::dontSendNotification);
        return;
    }
    auto noteIt = std::find_if(reg->midiNotes.begin(), reg->midiNotes.end(),
                               [&](const MidiNote& n) { return n.id == mSelectedNoteIds.back(); });
    if (noteIt != reg->midiNotes.end()) {
        mCentsInspectorSlider.setValue(noteIt->pitchOffsetCents, juce::dontSendNotification);
    }
}

void PianoRollEditor::paint(juce::Graphics& g) {
    g.fillAll(juce::Colour(0xff12131c));

    const Finish& f = MetalLookAndFeel::activeFinish(*this);
    
    // Draw the 40px metal title bar at the top (M4)
    MetalLookAndFeel::paintCachedPanel(g, *this, getLocalBounds().removeFromTop(40), f, false, 0.0f);
    
    // Draw 1px horizontal line separating the title bar from the grid area
    g.setColour(f.line);
    g.drawHorizontalLine(40, 0.0f, static_cast<float>(getWidth()));

    // Draw Track Color Chip and Title Text
    auto* track = findTrack(mProject, mTrackId);
    auto* reg = getActiveRegion(mProject, mTrackId, mRegionId);
    if (track != nullptr && reg != nullptr) {
        float cx = 135.0f;
        float cy = 15.0f;
        
        // Track color chip
        if (getWidth() >= 680) {
            g.setColour(juce::Colour::fromString("FF" + juce::String(track->colorHex)));
            g.fillRoundedRectangle(cx, cy, 10.0f, 10.0f, 3.0f);
        }
        
        // Title Text
        juce::String clipName = reg->name;
        juce::String trackName = track->name;
        juce::String title = "Piano Roll \u2014 " + trackName + ": " + clipName;
        
        g.setColour(f.ink);
        g.setFont(juce::Font(11.5f, juce::Font::bold));
        if (getWidth() >= 834) {
            g.drawText(title, static_cast<int>(cx + 16.0f), 0, 240, 40, juce::Justification::centredLeft, true);
        } else if (getWidth() >= 680) {
            g.drawText(trackName + ": " + clipName, static_cast<int>(cx + 16.0f), 0, 120, 40, juce::Justification::centredLeft, true);
        }
    }

    drawKeyboard(g);
    drawRuler(g);
}

void PianoRollEditor::resized() {
    auto area = getLocalBounds();
    auto topBar = area.removeFromTop(40);
    
    // Bounds checks on all components (back button, transposition buttons) preventing overflow/clashing
    int backBtnWidth = 120;
    if (topBar.getWidth() >= backBtnWidth) {
        mBackButton.setBounds(topBar.removeFromLeft(backBtnWidth).reduced(5));
        mBackButton.setVisible(true);
    } else {
        mBackButton.setBounds(topBar.reduced(5));
        mBackButton.setVisible(topBar.getWidth() > 30);
    }

    int transOctUp = 36;
    if (topBar.getWidth() >= transOctUp) {
        mTransposeOctaveUpButton.setBounds(topBar.removeFromRight(transOctUp).reduced(4));
        mTransposeOctaveUpButton.setVisible(true);
    } else {
        mTransposeOctaveUpButton.setVisible(false);
    }

    int transUp = 36;
    if (topBar.getWidth() >= transUp) {
        mTransposeUpButton.setBounds(topBar.removeFromRight(transUp).reduced(4));
        mTransposeUpButton.setVisible(true);
    } else {
        mTransposeUpButton.setVisible(false);
    }

    int transDown = 36;
    if (topBar.getWidth() >= transDown) {
        mTransposeDownButton.setBounds(topBar.removeFromRight(transDown).reduced(4));
        mTransposeDownButton.setVisible(true);
    } else {
        mTransposeDownButton.setVisible(false);
    }

    int transOctDown = 36;
    if (topBar.getWidth() >= transOctDown) {
        mTransposeOctaveDownButton.setBounds(topBar.removeFromRight(transOctDown).reduced(4));
        mTransposeOctaveDownButton.setVisible(true);
    } else {
        mTransposeOctaveDownButton.setVisible(false);
    }

    int scaleSnap = 90;
    if (topBar.getWidth() >= scaleSnap) {
        mScaleSnapButton.setBounds(topBar.removeFromRight(scaleSnap).reduced(5));
        mScaleSnapButton.setVisible(true);
    } else {
        mScaleSnapButton.setVisible(false);
    }

    int selectTool = 75;
    if (topBar.getWidth() >= selectTool) {
        mSelectToolButton.setBounds(topBar.removeFromRight(selectTool).reduced(5));
        mSelectToolButton.setVisible(true);
    } else {
        mSelectToolButton.setVisible(false);
    }

    int drawTool = 75;
    if (topBar.getWidth() >= drawTool) {
        mDrawToolButton.setBounds(topBar.removeFromRight(drawTool).reduced(5));
        mDrawToolButton.setVisible(true);
    } else {
        mDrawToolButton.setVisible(false);
    }

    int quantBtn = 75;
    if (topBar.getWidth() >= quantBtn) {
        mQuantizeButton.setBounds(topBar.removeFromRight(quantBtn).reduced(5));
        mQuantizeButton.setVisible(true);
    } else {
        mQuantizeButton.setVisible(false);
    }

    int quantGrid = 105;
    if (topBar.getWidth() >= quantGrid) {
        mQuantizeGridCombo.setBounds(topBar.removeFromRight(quantGrid).reduced(5));
        mQuantizeGridCombo.setVisible(true);
    } else {
        mQuantizeGridCombo.setVisible(false);
    }

    int quantSlider = 60;
    if (topBar.getWidth() >= quantSlider) {
        mQuantizeAmountSlider.setBounds(topBar.removeFromRight(quantSlider).reduced(2, 5));
        mQuantizeAmountSlider.setVisible(true);
    } else {
        mQuantizeAmountSlider.setVisible(false);
    }

    int tuningWidth = 130;
    if (topBar.getWidth() >= tuningWidth) {
        mTuningCombo.setBounds(topBar.removeFromRight(tuningWidth).reduced(4));
        mTuningCombo.setVisible(true);
    } else {
        mTuningCombo.setVisible(false);
    }

    int centsWidth = 70;
    int centsLabelWidth = 35;
    if (topBar.getWidth() >= centsWidth + centsLabelWidth) {
        mCentsInspectorSlider.setBounds(topBar.removeFromRight(centsWidth).reduced(2, 5));
        mCentsLabel.setBounds(topBar.removeFromRight(centsLabelWidth));
        mCentsInspectorSlider.setVisible(true);
        mCentsLabel.setVisible(true);
    } else {
        mCentsInspectorSlider.setVisible(false);
        mCentsLabel.setVisible(false);
    }

    auto velocityArea = area.removeFromBottom(80);
    auto editOptions = area.removeFromBottom(26);
    mAuditionOnEdit.setBounds(editOptions.removeFromLeft(110));
    mQuantizeLengths.setBounds(editOptions.removeFromLeft(100));
    auto selectorArea = velocityArea.removeFromLeft(static_cast<int>(mKeyboardWidth));
    mLaneSelector.setBounds(selectorArea.getX() + 4, selectorArea.getY() + (selectorArea.getHeight() - 24) / 2, selectorArea.getWidth() - 8, 24);
    mVelocityLane.setBounds(velocityArea);
    
    auto rulerArea = area.removeFromTop(static_cast<int>(mRulerHeight));
    mViewport.setBounds(area.withLeft(static_cast<int>(mKeyboardWidth)));
}

void PianoRollEditor::buttonClicked(juce::Button* button) {
    if (button == &mBackButton && mOnClose) {
        stopNoteAudition();
        mOnClose();
    } else if (button == &mQuantizeButton) {
        triggerQuantizeRegion();
    } else if (button == &mTransposeOctaveDownButton) {
        triggerTransposeRegion(-12);
    } else if (button == &mTransposeDownButton) {
        triggerTransposeRegion(-1);
    } else if (button == &mTransposeUpButton) {
        triggerTransposeRegion(1);
    } else if (button == &mTransposeOctaveUpButton) {
        triggerTransposeRegion(12);
    } else if (button == &mDrawToolButton) {
        mDrawToolActive = true;
        mDrawToolButton.getProperties().set("metalStyle", "activeTool");
        mSelectToolButton.getProperties().set("metalStyle", "");
        mDrawToolButton.sendLookAndFeelChange();
        mSelectToolButton.sendLookAndFeelChange();
    } else if (button == &mSelectToolButton) {
        mDrawToolActive = false;
        mDrawToolButton.getProperties().set("metalStyle", "");
        mSelectToolButton.getProperties().set("metalStyle", "activeTool");
        mDrawToolButton.sendLookAndFeelChange();
        mSelectToolButton.sendLookAndFeelChange();
    } else if (button == &mScaleSnapButton) {
        mScaleSnapActive = !mScaleSnapActive;
        mScaleSnapButton.getProperties().set("metalStyle", mScaleSnapActive ? "activeTool" : "");
        mScaleSnapButton.sendLookAndFeelChange();
    }
}

void PianoRollEditor::scrollBarMoved(juce::ScrollBar* /*scrollBarOrSlider*/, double /*newScrollPosition*/) {
    repaint();
    mVelocityLane.repaint();
}

bool PianoRollEditor::keyPressed(const juce::KeyPress& key) {
    if (handleNoteClipboard(key)) return true;
    int keyCode = key.getKeyCode();
    if (keyCode == juce::KeyPress::escapeKey) {
        stopNoteAudition();
        mDrag = {}; mIsSelectingBox = false; mVelocityLane.cancelGesture();
        if (mOnClose) {
            mOnClose();
            return true;
        }
    }
    if (keyCode == juce::KeyPress::deleteKey || keyCode == juce::KeyPress::backspaceKey) {
        if (!mSelectedNoteIds.empty()) {
            if (mUndoStack.executeCommand(std::make_unique<DeleteMidiNotesCommand>(mRegionId, mSelectedNoteIds), mProject))
                mSelectedNoteIds.clear();
            mCanvas.repaint();
            mVelocityLane.repaint();
            return true;
        }
        return true; // Swallow Delete/Backspace when note selection is empty
    }
    
    // Swallow arranger keys to prevent leakage to arranger component
    const int c = keyCode >= 'A' && keyCode <= 'Z' ? keyCode - 'A' + 'a' : keyCode;
    if (c == 's' || c == 'm') {
        return true;
    }
    if (keyCode == juce::KeyPress::leftKey || keyCode == juce::KeyPress::rightKey ||
        keyCode == juce::KeyPress::upKey || keyCode == juce::KeyPress::downKey) {
        const double grid = gridBeatsForComboId(mQuantizeGridCombo.getSelectedId());
        nudgeSelectedNotes(keyCode == juce::KeyPress::leftKey ? -grid : keyCode == juce::KeyPress::rightKey ? grid : 0,
            keyCode == juce::KeyPress::upKey ? 1 : keyCode == juce::KeyPress::downKey ? -1 : 0);
        return true;
    }
    
    return false;
}

void PianoRollEditor::drawGrid(juce::Graphics& g) {
    // Grid: bg #141619
    g.fillAll(juce::Colour(0xff141619));
    
    auto clip = g.getClipBounds();
    
    // Horizontal pitch lines (culled to visible area)
    int maxPitch = std::min(127, getPitchAtY(static_cast<float>(clip.getY()) - mNoteHeight));
    int minPitch = std::max(0, getPitchAtY(static_cast<float>(clip.getBottom()) + mNoteHeight));
    
    for (int pitch = minPitch; pitch <= maxPitch; ++pitch) {
        float y = getNoteY(pitch);
        bool isBlack = isMidiNoteBlackKey(pitch);
        bool inScale = isPitchInScale(pitch, mProject.keyRoot, mProject.keyScale);
        
        if (isBlack) {
            // Shaded black-note rows (black @ 35% alpha)
            g.setColour(juce::Colours::black.withAlpha(0.35f));
            g.fillRect(static_cast<float>(clip.getX()), y, static_cast<float>(clip.getWidth()), mNoteHeight);
        }
        
        if (!inScale) {
            // Out of key: shade it darker (dimmed)
            g.setColour(juce::Colour(0x60000000));
            g.fillRect(static_cast<float>(clip.getX()), y, static_cast<float>(clip.getWidth()), mNoteHeight);
        }
        
        // Row lines (white @ 4.5% alpha)
        g.setColour(juce::Colours::white.withAlpha(0.045f));
        g.drawHorizontalLine(static_cast<int>(y), static_cast<float>(clip.getX()), static_cast<float>(clip.getRight()));
    }
    
    // Vertical beat and bar lines (culled to visible area)
    auto* reg = getActiveRegion(mProject, mTrackId, mRegionId);
    int numBeats = reg ? static_cast<int>(reg->lengthBeats) : 16;
    
    double minBeat = getBeatAtX(static_cast<float>(clip.getX()) - 20.0f);
    double maxBeat = getBeatAtX(static_cast<float>(clip.getRight()) + 20.0f);
    int startB = std::max(0, static_cast<int>(std::floor(minBeat)));
    int endB = std::min(numBeats, static_cast<int>(std::ceil(maxBeat)));
    
    for (int b = startB; b <= endB; ++b) {
        float x = getBeatX(b);
        bool isBar = (b % 4 == 0);
        
        // Beat lines (white @ 4%), Bar lines (white @ 9%)
        g.setColour(juce::Colours::white.withAlpha(isBar ? 0.09f : 0.04f));
        g.drawVerticalLine(static_cast<int>(x), static_cast<float>(clip.getY()), static_cast<float>(clip.getBottom()));
    }
    
    // Playhead: 1px #8FB8FF + glow, synced with transport (only draw if visible in clip)
    float playheadX = getBeatX(mEngine.getPlayheadBeats());
    if (playheadX >= static_cast<float>(clip.getX()) && playheadX <= static_cast<float>(clip.getRight())) {
        // Draw 3px halo glow
        g.setColour(juce::Colour(0xff8fb8ff).withAlpha(0.3f));
        g.drawVerticalLine(static_cast<int>(playheadX), static_cast<float>(clip.getY()), static_cast<float>(clip.getBottom()));
        
        // Draw sharp playhead line
        g.setColour(juce::Colour(0xff8fb8ff));
        g.drawVerticalLine(static_cast<int>(playheadX), static_cast<float>(clip.getY()), static_cast<float>(clip.getBottom()));
    }

    // Draw box select rect if active
    if (mIsSelectingBox) {
        const Finish& f = MetalLookAndFeel::activeFinish(*this);
        g.setColour(f.glow.withAlpha(0.12f));
        g.fillRect(mBoxSelectRect);
        g.setColour(f.glow.withAlpha(0.5f));
        g.drawRect(mBoxSelectRect, 1.0f);
    }
}

void PianoRollEditor::drawNotes(juce::Graphics& g) {
    auto* reg = getActiveRegion(mProject, mTrackId, mRegionId);
    if (!reg) return;
    
    auto clip = g.getClipBounds().toFloat();
    
    juce::Colour trackColor = juce::Colour(0xffb388ff); // Default purple
    auto* track = findTrack(mProject, mTrackId);
    if (track != nullptr && !track->colorHex.empty()) {
        trackColor = juce::Colour::fromString("FF" + juce::String(track->colorHex));
    }
    
    for (const auto& note : mDrag.notes.empty() ? reg->midiNotes : mDrag.preview) {
        auto rect = getNoteRect(note);
        if (!rect.intersects(clip)) continue; // Cull notes outside the view clip!
        
        bool isSelected = std::find(mSelectedNoteIds.begin(), mSelectedNoteIds.end(), note.id) != mSelectedNoteIds.end();
        
        juce::Path p;
        p.addRoundedRectangle(rect.getX(), rect.getY(), rect.getWidth(), rect.getHeight(), 2.0f, 2.0f);
        
        if (isSelected) {
            // Selected note: light fill #E8D9FF → #C9A3FF, 2px white border, glow
            juce::Colour startCol = trackColor.interpolatedWith(juce::Colours::white, 0.6f);
            juce::Colour endCol = trackColor.interpolatedWith(juce::Colours::white, 0.3f);
            juce::ColourGradient cg(startCol, rect.getX(), rect.getY(), endCol, rect.getX(), rect.getBottom(), false);
            g.setGradientFill(cg);
            g.fillPath(p);

            g.setColour(juce::Colours::white);
            g.strokePath(p, juce::PathStrokeType(2.0f));

            // Soft glow halo
            g.setColour(juce::Colours::white.withAlpha(0.25f));
            g.drawRoundedRectangle(rect.expanded(1.5f), 2.0f, 1.5f);
        } else {
            // Inactive note: track-hue gradient (#B78BFF → #8F54E0, border #D9BFFF)
            juce::Colour startCol = trackColor.interpolatedWith(juce::Colours::white, 0.2f);
            juce::Colour endCol = trackColor.darker(0.1f);
            juce::Colour borderCol = trackColor.interpolatedWith(juce::Colours::white, 0.5f);

            juce::ColourGradient cg(startCol, rect.getX(), rect.getY(), endCol, rect.getX(), rect.getBottom(), false);
            g.setGradientFill(cg);
            g.fillPath(p);

            g.setColour(borderCol);
            g.strokePath(p, juce::PathStrokeType(1.0f));
        }

        // Cents offset visual tint & degree marker (Milestone F15)
        if (std::abs(note.pitchOffsetCents) > 0.001) {
            juce::Colour centsTint = (note.pitchOffsetCents > 0.0) 
                ? juce::Colour(0xfff59e0b).withAlpha(0.35f) // Amber warm shift for positive cents
                : juce::Colour(0xff06b6d4).withAlpha(0.35f); // Cyan cool shift for negative cents
            g.setColour(centsTint);
            g.fillPath(p);

            if (rect.getWidth() > 15.0f) {
                g.setColour(juce::Colours::white);
                g.setFont(juce::Font(10.0f, juce::Font::bold));
                const int cents = static_cast<int>(std::round(note.pitchOffsetCents));
                // "+12¢": the cent sign is not ASCII, so it must be decoded as UTF-8.
                const auto centsText = juce::String(cents >= 0 ? "+" : "") + juce::String(cents)
                    + juce::String::fromUTF8("¢");
                g.drawText(centsText, rect.toNearestInt(), juce::Justification::centred, true);
            }
        }

        // Selected note right-edge resize handle
        if (isSelected && rect.getWidth() > 8.0f) {
            g.setColour(juce::Colours::white.withAlpha(0.7f));
            g.drawVerticalLine(static_cast<int>(rect.getRight() - 3.0f), rect.getY() + 2.0f, rect.getBottom() - 2.0f);
            g.drawVerticalLine(static_cast<int>(rect.getRight() - 5.0f), rect.getY() + 2.0f, rect.getBottom() - 2.0f);
        }
    }
}

void PianoRollEditor::drawKeyboard(juce::Graphics& g) {
    int viewportY = mViewport.getViewPositionY();
    float keyboardTop = 40.0f + mRulerHeight;
    int viewportH = mViewport.getViewHeight();
    
    juce::Graphics::ScopedSaveState saveState(g);
    g.reduceClipRegion(0, static_cast<int>(keyboardTop), static_cast<int>(mKeyboardWidth), getHeight() - static_cast<int>(keyboardTop) - 80);

    // Cull keyboard rows to visible ones
    int maxPitch = std::min(127, getPitchAtY(static_cast<float>(viewportY) - mNoteHeight));
    int minPitch = std::max(0, getPitchAtY(static_cast<float>(viewportY + viewportH) + mNoteHeight));

    for (int pitch = minPitch; pitch <= maxPitch; ++pitch) {
        float y = getNoteY(pitch) - viewportY + keyboardTop;
        bool isBlack = isMidiNoteBlackKey(pitch);
        
        if (mEngine.isPitchActive(pitch)) {
            g.setColour(juce::Colour(0xff6fc6ff)); // glowing blue
        } else {
            bool inScale = isPitchInScale(pitch, mProject.keyRoot, mProject.keyScale);
            if (inScale) {
                // White rows #F2F4F7, Black rows #23262B
                g.setColour(isBlack ? juce::Colour(0xff23262b) : juce::Colour(0xfff2f4f7));
            } else {
                // Dim out-of-key keys
                g.setColour(isBlack ? juce::Colour(0xff121316) : juce::Colour(0xffcfd4dc));
            }
        }
        g.fillRect(0.0f, y, mKeyboardWidth - 1.0f, mNoteHeight - 1.0f);
        
        // Left gutter separators
        g.setColour(juce::Colour(0xff0d0f12));
        g.drawHorizontalLine(static_cast<int>(y + mNoteHeight - 1.0f), 0, static_cast<int>(mKeyboardWidth - 1.0f));
        g.drawVerticalLine(static_cast<int>(mKeyboardWidth - 1.0f), y, y + mNoteHeight);
        
        // C labels mono 8.5px
        if (pitch % 12 == 0) {
            int octave = (pitch / 12) - 1;
            juce::String label = "C" + juce::String(octave);
            
            g.setColour(juce::Colour(0xff4a525b));
            g.setFont(juce::Font("Consolas", 8.5f, juce::Font::bold));
            g.drawText(label, 2, static_cast<int>(y), static_cast<int>(mKeyboardWidth - 6.0f), static_cast<int>(mNoteHeight), juce::Justification::centredRight, true);
        }
    }
}

void PianoRollEditor::drawRuler(juce::Graphics& g) {
    float rulerTop = 40.0f;
    juce::Rectangle<int> rulerArea(static_cast<int>(mKeyboardWidth), static_cast<int>(rulerTop), getWidth() - static_cast<int>(mKeyboardWidth), static_cast<int>(mRulerHeight));
    
    // Ruler background
    g.setColour(juce::Colour(0xff17191c));
    g.fillRect(rulerArea);
    
    // Border
    g.setColour(juce::Colour(0xff0d0f12));
    g.drawHorizontalLine(static_cast<int>(rulerTop + mRulerHeight - 1), mKeyboardWidth, static_cast<float>(getWidth()));
    
    // Bar numbers mono 600 10px every bar
    g.setFont(juce::Font("Consolas", 10.0f, juce::Font::bold));
    
    int viewportX = mViewport.getViewPositionX();
    auto* reg = getActiveRegion(mProject, mTrackId, mRegionId);
    double lengthBeats = reg ? reg->lengthBeats : 16.0;
    
    for (double beat = 0.0; beat <= lengthBeats; beat += 1.0) {
        float x = getBeatX(beat) - viewportX + mKeyboardWidth;
        if (x >= mKeyboardWidth && x <= static_cast<float>(getWidth())) {
            bool isBar = (std::fmod(beat, 4.0) == 0.0);
            g.setColour(juce::Colour(0xff0d0f12).withAlpha(isBar ? 0.35f : 0.15f));
            g.drawVerticalLine(static_cast<int>(x), rulerTop + (isBar ? 4.0f : 16.0f), rulerTop + mRulerHeight);
            
            if (isBar) {
                int barNumber = static_cast<int>(beat / 4.0) + 1;
                g.setColour(juce::Colour(0xffe2e8f0));
                g.drawText(juce::String(barNumber), static_cast<int>(x + 4), static_cast<int>(rulerTop + 2), 40, 15, juce::Justification::left);
            }
        }
    }
}

float PianoRollEditor::getNoteY(int pitch) const {
    return (127.0f - pitch) * mNoteHeight;
}

int PianoRollEditor::getPitchAtY(float y) const {
    return 127 - static_cast<int>(y / mNoteHeight);
}

float PianoRollEditor::getBeatX(double beat) const {
    return static_cast<float>(beat) * mTimelineTransform.pixelsPerBeat;
}

double PianoRollEditor::getBeatAtX(float x) const {
    return static_cast<double>(x / mTimelineTransform.pixelsPerBeat);
}

juce::Rectangle<float> PianoRollEditor::getNoteRect(const MidiNote& note) const {
    float x = getBeatX(note.startBeat);
    float y = getNoteY(note.pitch);
    float w = getBeatX(note.lengthBeats);
    return { x, y + 1.0f, w, 12.0f }; // Note height 12px centered in 14px row
}

std::string PianoRollEditor::getClickedNoteId(const juce::MouseEvent& event) const {
    auto* reg = getActiveRegion(mProject, mTrackId, mRegionId);
    if (!reg) return "";
    auto pos = event.position;
    for (const auto& note : reg->midiNotes) {
        if (getNoteRect(note).contains(pos)) {
            return note.id;
        }
    }
    return "";
}

bool PianoRollEditor::isOverNoteRightEdge(const juce::MouseEvent& event, const MidiNote& note) const {
    auto rect = getNoteRect(note);
    float x = event.position.x;
    return x >= rect.getRight() - 8.0f && x <= rect.getRight();
}

void PianoRollEditor::mouseDown(const juce::MouseEvent& event) {
    if (event.eventComponent != &mCanvas) return;
    grabKeyboardFocus();
    
    if (event.mods.isPopupMenu()) {
        juce::PopupMenu menu;
        menu.addItem(1, "Distribute Lyrics...");
        menu.showMenuAsync(juce::PopupMenu::Options(), [this](int result) {
            if (result == 1 && mOnDistributeLyrics && !mRegionId.empty()) {
                mOnDistributeLyrics(mRegionId);
            }
        });
        return;
    }

    std::string noteId = getClickedNoteId(event);

    if (noteId.empty()) {
        mIsSelectingBox = true;
        mSelectionStart = event.position;
        mBoxSelectRect = juce::Rectangle<float>(event.position, event.position);
        
        if (!event.mods.isShiftDown()) {
            mSelectedNoteIds.clear();
        }
        mCanvas.repaint();
        mVelocityLane.repaint();
        return;
    }
    
    auto* reg = getActiveRegion(mProject, mTrackId, mRegionId);
    if (!reg) return;
    
    auto noteIt = std::find_if(reg->midiNotes.begin(), reg->midiNotes.end(),
                               [&](const MidiNote& n) { return n.id == noteId; });
    if (noteIt == reg->midiNotes.end()) return;
    
    bool isAlreadySelected = std::find(mSelectedNoteIds.begin(), mSelectedNoteIds.end(), noteId) != mSelectedNoteIds.end();
    if (!isAlreadySelected) {
        if (!event.mods.isShiftDown()) {
            mSelectedNoteIds.clear();
        }
        mSelectedNoteIds.push_back(noteId);
    }
    updateCentsInspectorFromSelection();
    
    mDrag.notes.clear();
    mDrag.preview = reg->midiNotes;
    auditionSelection();
    mDrag.isResizing = isOverNoteRightEdge(event, *noteIt);
    mDrag.dragStartBeat = getBeatAtX(event.position.x);
    mDrag.dragStartPitch = getPitchAtY(event.position.y);
    
    for (const auto& selId : mSelectedNoteIds) {
        auto nIt = std::find_if(reg->midiNotes.begin(), reg->midiNotes.end(),
                                [&](const MidiNote& n) { return n.id == selId; });
        if (nIt != reg->midiNotes.end()) {
            mDrag.notes.push_back({ nIt->id, nIt->startBeat, nIt->lengthBeats, nIt->pitch });
        }
    }
    
    mCanvas.repaint();
    mVelocityLane.repaint();
}

void PianoRollEditor::mouseDrag(const juce::MouseEvent& event) {
    if (mIsSelectingBox) {
        mBoxSelectRect = juce::Rectangle<float>::leftTopRightBottom(
            std::min(mSelectionStart.x, event.position.x),
            std::min(mSelectionStart.y, event.position.y),
            std::max(mSelectionStart.x, event.position.x),
            std::max(mSelectionStart.y, event.position.y)
        );
        
        auto* reg = getActiveRegion(mProject, mTrackId, mRegionId);
        if (reg) {
            std::vector<std::string> boxSelected;
            for (const auto& note : reg->midiNotes) {
                if (getNoteRect(note).intersects(mBoxSelectRect)) {
                    boxSelected.push_back(note.id);
                }
            }
            
            if (event.mods.isShiftDown()) {
                for (const auto& bsId : boxSelected) {
                    if (std::find(mSelectedNoteIds.begin(), mSelectedNoteIds.end(), bsId) == mSelectedNoteIds.end()) {
                        mSelectedNoteIds.push_back(bsId);
                    }
                }
            } else {
                mSelectedNoteIds = boxSelected;
            }
            updateCentsInspectorFromSelection();
        }
        mCanvas.repaint();
        mVelocityLane.repaint();
        return;
    }
    
    if (mDrag.notes.empty()) return;
    triggerUpdateNoteDrag(event);
    mCanvas.repaint();
    mVelocityLane.repaint();
}

void PianoRollEditor::mouseUp(const juce::MouseEvent& event) {
    if (event.eventComponent != &mCanvas) return;
    if (mIsSelectingBox) {
        if (mBoxSelectRect.getWidth() < 4.0f && mBoxSelectRect.getHeight() < 4.0f) {
            if (mDrawToolActive) {
                triggerAddNote(getBeatAtX(mSelectionStart.x), getPitchAtY(mSelectionStart.y));
            }
        }
        mIsSelectingBox = false;
        mCanvas.repaint();
        mVelocityLane.repaint();
        return;
    }
    
    if (mDrag.notes.empty()) return;
    auto* reg = getActiveRegion(mProject, mTrackId, mRegionId);
    if (!reg) return;
    
    std::vector<BatchUpdateMidiNotesCommand::NoteUpdate> updates;
    for (const auto& dn : mDrag.notes) {
        auto live = std::find_if(reg->midiNotes.begin(), reg->midiNotes.end(),
            [&](const MidiNote& note) { return note.id == dn.noteId; });
        if (live == reg->midiNotes.end() || live->startBeat != dn.originalStartBeat
            || live->lengthBeats != dn.originalLengthBeats || live->pitch != dn.originalPitch) {
            mDrag = {}; mCanvas.repaint(); return;
        }
        auto noteIt = std::find_if(mDrag.preview.begin(), mDrag.preview.end(),
                                   [&](const MidiNote& n) { return n.id == dn.noteId; });
        if (noteIt != mDrag.preview.end()) {
            double draggedStart = noteIt->startBeat;
            double draggedLen = noteIt->lengthBeats;
            int draggedPitch = noteIt->pitch;
            
            updates.push_back(BatchUpdateMidiNotesCommand::NoteUpdate {
                .noteId = dn.noteId,
                .newPitch = draggedPitch,
                .newStartBeat = draggedStart,
                .newLengthBeats = draggedLen,
                .newVelocity = live->velocity,
                .newPitchOffsetCents = live->pitchOffsetCents,
                .oldPitch = dn.originalPitch,
                .oldStartBeat = dn.originalStartBeat,
                .oldLengthBeats = dn.originalLengthBeats,
                .oldVelocity = noteIt->velocity,
                .oldPitchOffsetCents = noteIt->pitchOffsetCents
            });
        }
    }
    
    if (!updates.empty()) {
        mUndoStack.executeCommand(std::make_unique<BatchUpdateMidiNotesCommand>(updates), mProject);
    }
    mDrag.notes.clear();
    auditionSelection();
    mCanvas.repaint();
    mVelocityLane.repaint();
}

void PianoRollEditor::triggerAddNote(double beat, int pitch) {
    double snappedBeat = std::max(0.0, snapBeat(beat));
    int snappedPitch = pitch;
    if (mScaleSnapActive) {
        snappedPitch = snapPitchToScale(pitch, mProject.keyRoot, mProject.keyScale);
    }
    double centsOffset = getCentsOffsetForPitchAndTuning(snappedPitch, mProject.projectTuning);
    MidiNote note{"", snappedPitch, snappedBeat, 1.0, 0.8f, centsOffset};
    std::string created;
    if (mUndoStack.executeCommand(std::make_unique<AddMidiNoteCommand>(mRegionId, note), mProject, &created)) {
        mSelectedNoteIds = {created}; auditionSelection();
    }
    mCanvas.repaint();
    mVelocityLane.repaint();
    updateCentsInspectorFromSelection();
}

void PianoRollEditor::triggerUpdateNoteDrag(const juce::MouseEvent& event) {
    auto* reg = getActiveRegion(mProject, mTrackId, mRegionId);
    if (!reg) return;
    double deltaBeat = getBeatAtX(event.position.x) - mDrag.dragStartBeat;
    if (mDrag.isResizing) {
        for (const auto& dn : mDrag.notes) {
            auto noteIt = std::find_if(mDrag.preview.begin(), mDrag.preview.end(),
                                       [&](const MidiNote& n) { return n.id == dn.noteId; });
            if (noteIt != mDrag.preview.end()) {
                noteIt->lengthBeats = std::max(0.25, snapBeat(dn.originalLengthBeats + deltaBeat));
            }
        }
    } else {
        int deltaPitch = getPitchAtY(event.position.y) - mDrag.dragStartPitch;
        for (const auto& dn : mDrag.notes) {
            auto noteIt = std::find_if(mDrag.preview.begin(), mDrag.preview.end(),
                                       [&](const MidiNote& n) { return n.id == dn.noteId; });
            if (noteIt != mDrag.preview.end()) {
                int newPitch = std::clamp(dn.originalPitch + deltaPitch, 0, 127);
                if (mScaleSnapActive) {
                    newPitch = snapPitchToScale(newPitch, mProject.keyRoot, mProject.keyScale);
                }
                noteIt->pitch = newPitch;
                noteIt->startBeat = std::max(0.0, snapBeat(dn.originalStartBeat + deltaBeat));
            }
        }
    }
}

void PianoRollEditor::triggerDeleteNote(const std::string& noteId) {
    mUndoStack.executeCommand(std::make_unique<DeleteMidiNotesCommand>(mRegionId, std::vector<std::string>{noteId}), mProject);
    mSelectedNoteIds.erase(std::remove(mSelectedNoteIds.begin(), mSelectedNoteIds.end(), noteId), mSelectedNoteIds.end());
    mCanvas.repaint();
    mVelocityLane.repaint();
}

// Grid choices map to beat divisions of the quarter note; ids follow the
// order items were added to mQuantizeGridCombo in initEditingDepthToolbar.
double PianoRollEditor::gridBeatsForComboId(int id) const {
    switch (id) {
        case 1: return 1.0;
        case 2: return 0.5;
        case 4: return 1.0 / 3.0;
        case 3:
        default: return 0.25;
    }
}

void PianoRollEditor::triggerQuantizeRegion() {
    if (mRegionId.empty()) return;
    double grid = gridBeatsForComboId(mQuantizeGridCombo.getSelectedId());
    float strength = static_cast<float>(mQuantizeAmountSlider.getValue());
    mUndoStack.executeCommand(std::make_unique<QuantizeMidiRegionCommand>(
        mRegionId, grid, strength, 0.0f, mQuantizeLengths.getToggleState(), mSelectedNoteIds), mProject);
    mCanvas.repaint();
    mVelocityLane.repaint();
}

void PianoRollEditor::triggerTransposeRegion(int semitones) {
    if (mRegionId.empty()) return;
    mUndoStack.executeCommand(std::make_unique<TransposeMidiRegionCommand>(mRegionId, semitones, mSelectedNoteIds), mProject);
    auditionSelection();
    mCanvas.repaint();
    mVelocityLane.repaint();
}

// ==========================================
// VELOCITY LANE COMPONENT IMPLEMENTATION
// ==========================================

void PianoRollEditor::VelocityLane::paint(juce::Graphics& g) {
    g.fillAll(juce::Colour(0xff141619)); // bg #141619
    
    g.setColour(juce::Colours::white.withAlpha(0.045f));
    g.drawHorizontalLine(0, 0.0f, static_cast<float>(getWidth()));
    g.drawHorizontalLine(getHeight() / 2, 0.0f, static_cast<float>(getWidth()));
    g.drawHorizontalLine(getHeight() - 1, 0.0f, static_cast<float>(getWidth()));
    
    int viewportX = mParent.mViewport.getViewPositionX();
    auto* reg = getActiveRegion(mParent.mProject, mParent.mTrackId, mParent.mRegionId);
    if (!reg) return;
    
    // Draw note start ticks in background
    g.setColour(juce::Colours::white.withAlpha(0.04f));
    for (const auto& note : reg->midiNotes) {
        float x = mParent.getBeatX(note.startBeat) - viewportX;
        if (x >= 0.0f && x <= static_cast<float>(getWidth())) {
            g.drawVerticalLine(static_cast<int>(x), 0.0f, static_cast<float>(getHeight()));
        }
    }
    
    // Beat lines in velocity lane
    double lengthBeats = reg->lengthBeats;
    for (double beat = 0.0; beat <= lengthBeats; beat += 1.0) {
        float x = mParent.getBeatX(beat) - viewportX;
        if (x >= 0.0f && x <= static_cast<float>(getWidth())) {
            g.setColour(juce::Colours::white.withAlpha(static_cast<int>(beat) % 4 == 0 ? 0.09f : 0.04f));
            g.drawVerticalLine(static_cast<int>(x), 0.0f, static_cast<float>(getHeight()));
        }
    }
    
    // Retrieve track base color
    juce::Colour trackColor = juce::Colour(0xffb388ff); // Default purple
    auto* track = findTrack(mParent.mProject, mParent.mTrackId);
    if (track != nullptr && !track->colorHex.empty()) {
        trackColor = juce::Colour::fromString("FF" + juce::String(track->colorHex));
    }

    int laneId = mParent.mLaneSelector.getSelectedId();
    if (laneId == 1) {
        for (const auto& note : reg->midiNotes) {
            float x = mParent.getBeatX(note.startBeat) - viewportX;
            if (x >= 0.0f && x <= static_cast<float>(getWidth())) {
                float barH = (note.id == mActiveVelocityNoteId ? mPreviewVelocity : note.velocity)
                    * static_cast<float>(getHeight() - 10);
                float y = static_cast<float>(getHeight()) - barH;
                
                bool isSelected = std::find(mParent.mSelectedNoteIds.begin(), mParent.mSelectedNoteIds.end(), note.id) != mParent.mSelectedNoteIds.end();
                juce::Colour barCol = isSelected ? trackColor.interpolatedWith(juce::Colours::white, 0.4f) : trackColor;
                g.setColour(barCol);
                
                // Draw 8px bar per note using track's hue, selected bar highlighted
                g.fillRect(x - 4.0f, y, 8.0f, static_cast<float>(getHeight()) - y);
                
                // 1px border around the bar
                g.setColour(juce::Colours::black.withAlpha(0.3f));
                g.drawRect(x - 4.0f, y, 8.0f, static_cast<float>(getHeight()) - y, 1.0f);
            }
        }
    } else if (laneId == 4) {
        for (const auto& note : reg->midiNotes) {
            float x = mParent.getBeatX(note.startBeat) - viewportX;
            if (x >= -30.0f && x <= static_cast<float>(getWidth() + 30)) {
                juce::String text = note.lyric.empty() ? "+" : juce::String(note.lyric);
                juce::Rectangle<int> boxRect(static_cast<int>(x) - 25, getHeight() / 2 - 10, 50, 20);
                
                g.setColour(juce::Colour(0xff22252a));
                g.fillRoundedRectangle(boxRect.toFloat(), 4.0f);
                
                bool isSelected = std::find(mParent.mSelectedNoteIds.begin(), mParent.mSelectedNoteIds.end(), note.id) != mParent.mSelectedNoteIds.end();
                g.setColour(isSelected ? juce::Colours::white : trackColor.withAlpha(0.6f));
                g.drawRoundedRectangle(boxRect.toFloat(), 4.0f, 1.0f);
                
                g.setColour(note.lyric.empty() ? juce::Colours::white.withAlpha(0.3f) : juce::Colours::white);
                g.setFont(11.0f);
                g.drawFittedText(text, boxRect.reduced(2), juce::Justification::centred, 1);
            }
        }
    } else {
        int filterType = (laneId == 3) ? 1 : 0;
        int filterNum = (laneId >= 100) ? laneId - 100 : 64;
        
        std::vector<MidiControllerEvent> evts;
        for (const auto& e : reg->controllerEvents) {
            if (e.type == filterType && (filterType != 0 || e.num == filterNum)) {
                evts.push_back(e);
                if (e.id == mActiveControllerEventId) {
                    evts.back().beat = mPreviewControllerBeat; evts.back().value = mPreviewControllerValue;
                }
            }
        }
        std::sort(evts.begin(), evts.end(), [](const MidiControllerEvent& a, const MidiControllerEvent& b) {
            return a.beat < b.beat;
        });
        
        auto getYForVal = [this, filterType](float val) {
            if (filterType == 0) { // CC: 0 to 127
                return getHeight() - 5.0f - (val / 127.0f * (getHeight() - 10.0f));
            } else { // PitchBend: -1.0 to 1.0
                return getHeight() / 2.0f - (val * (getHeight() - 10.0f) / 2.0f);
            }
        };
        
        // Draw lines
        juce::Path path;
        bool first = true;
        for (const auto& e : evts) {
            float x = mParent.getBeatX(e.beat) - viewportX;
            float y = getYForVal(e.value);
            if (first) {
                path.startNewSubPath(x, y);
                first = false;
            } else {
                path.lineTo(x, y);
            }
        }
        g.setColour(trackColor.withAlpha(0.5f));
        g.strokePath(path, juce::PathStrokeType(2.0f));
        
        // Draw points
        for (const auto& e : evts) {
            float x = mParent.getBeatX(e.beat) - viewportX;
            float y = getYForVal(e.value);
            
            bool isActive = (e.id == mActiveControllerEventId);
            juce::Colour pCol = isActive ? trackColor.interpolatedWith(juce::Colours::white, 0.5f) : trackColor;
            g.setColour(pCol);
            
            g.fillEllipse(x - 4.0f, y - 4.0f, 8.0f, 8.0f);
            g.setColour(juce::Colours::black.withAlpha(0.4f));
            g.drawEllipse(x - 4.0f, y - 4.0f, 8.0f, 8.0f, 1.0f);
        }
    }
}

void PianoRollEditor::VelocityLane::mouseDown(const juce::MouseEvent& event) {
    mActiveVelocityNoteId = "";
    mActiveControllerEventId = "";
    int viewportX = mParent.mViewport.getViewPositionX();
    auto* reg = getActiveRegion(mParent.mProject, mParent.mTrackId, mParent.mRegionId);
    if (!reg) return;
    
    int laneId = mParent.mLaneSelector.getSelectedId();
    if (laneId == 1) {
        float clickX = static_cast<float>(event.x);
        float closestDist = 8.0f;
        
        for (const auto& note : reg->midiNotes) {
            float x = mParent.getBeatX(note.startBeat) - viewportX;
            float dist = std::abs(clickX - x);
            if (dist < closestDist) {
                mActiveVelocityNoteId = note.id;
                mPreviewVelocity = note.velocity;
                closestDist = dist;
            }
        }
    } else if (laneId == 4) {
        float clickX = static_cast<float>(event.x);
        float closestDist = 25.0f;
        std::string clickedNoteId;
        juce::Rectangle<int> clickedBox;
        
        for (const auto& note : reg->midiNotes) {
            float x = mParent.getBeatX(note.startBeat) - viewportX;
            float dist = std::abs(clickX - x);
            if (dist < closestDist) {
                clickedNoteId = note.id;
                clickedBox = juce::Rectangle<int>(static_cast<int>(x) - 25, getHeight() / 2 - 10, 50, 20);
                closestDist = dist;
            }
        }
        
        if (!clickedNoteId.empty()) {
            mParent.startLyricEditing(clickedNoteId, clickedBox);
        }
    } else {
        int filterType = (laneId == 3) ? 1 : 0;
        int filterNum = (laneId >= 100) ? laneId - 100 : 64;
        
        float clickX = static_cast<float>(event.x);
        float clickY = static_cast<float>(event.y);
        float closestDist = 8.0f;
        
        auto getYForVal = [this, filterType](float val) {
            if (filterType == 0) {
                return getHeight() - 5.0f - (val / 127.0f * (getHeight() - 10.0f));
            } else {
                return getHeight() / 2.0f - (val * (getHeight() - 10.0f) / 2.0f);
            }
        };
        
        std::string clickedEvtId = "";
        for (const auto& e : reg->controllerEvents) {
            if (e.type == filterType && (filterType != 0 || e.num == filterNum)) {
                float x = mParent.getBeatX(e.beat) - viewportX;
                float y = getYForVal(e.value);
                float dist = std::sqrt((clickX - x) * (clickX - x) + (clickY - y) * (clickY - y));
                if (dist < closestDist) {
                    clickedEvtId = e.id;
                    mPreviewControllerValue = e.value;
                    mPreviewControllerBeat = e.beat;
                    closestDist = dist;
                }
            }
        }
        
        if (!clickedEvtId.empty()) {
            if (event.mods.isRightButtonDown()) {
                mParent.mUndoStack.executeCommand(std::make_unique<DeleteMidiControllerEventsCommand>(mParent.mRegionId, std::vector<std::string>{clickedEvtId}), mParent.mProject);
                repaint();
            } else {
                mActiveControllerEventId = clickedEvtId;
            }
        } else if (!event.mods.isRightButtonDown()) {
            // Add a new point on click
            double snapB = mParent.snapBeat(mParent.getBeatAtX(clickX + viewportX));
            float val = 0.0f;
            if (filterType == 0) {
                val = std::clamp((1.0f - (clickY / static_cast<float>(getHeight()))) * 127.0f, 0.0f, 127.0f);
            } else {
                val = std::clamp((0.5f - (clickY / static_cast<float>(getHeight()))) * 2.0f, -1.0f, 1.0f);
            }
            
            MidiControllerEvent evt;
            evt.type = filterType;
            evt.num = filterNum;
            evt.beat = snapB;
            evt.value = val;
            
            std::string createdId;
            mParent.mUndoStack.executeCommand(std::make_unique<AddMidiControllerEventCommand>(mParent.mRegionId, evt), mParent.mProject, &createdId);
            mActiveControllerEventId = createdId;
            mPreviewControllerValue = val;
            mPreviewControllerBeat = snapB;
            repaint();
        }
    }
}

void PianoRollEditor::VelocityLane::mouseDrag(const juce::MouseEvent& event) {
    auto* reg = getActiveRegion(mParent.mProject, mParent.mTrackId, mParent.mRegionId);
    if (!reg) return;
    
    int laneId = mParent.mLaneSelector.getSelectedId();
    if (laneId == 4) return;
    if (laneId == 1) {
        if (mActiveVelocityNoteId.empty()) return;
        auto noteIt = std::find_if(reg->midiNotes.begin(), reg->midiNotes.end(),
                                   [&](const MidiNote& n) { return n.id == mActiveVelocityNoteId; });
        if (noteIt != reg->midiNotes.end()) {
            float y = static_cast<float>(event.y);
            float v = 1.0f - (y / static_cast<float>(getHeight()));
            mPreviewVelocity = std::clamp(v, 0.0f, 1.0f);
            repaint();
        }
    } else {
        if (mActiveControllerEventId.empty()) return;
        int filterType = (laneId == 3) ? 1 : 0;
        
        auto it = std::find_if(reg->controllerEvents.begin(), reg->controllerEvents.end(),
                               [&](const MidiControllerEvent& e) { return e.id == mActiveControllerEventId; });
        if (it != reg->controllerEvents.end()) {
            int viewportX = mParent.mViewport.getViewPositionX();
            float clickX = static_cast<float>(event.x);
            float clickY = static_cast<float>(event.y);
            
            double snapB = mParent.snapBeat(mParent.getBeatAtX(clickX + viewportX));
            snapB = std::clamp(snapB, 0.0, reg->lengthBeats);
            
            float val = 0.0f;
            if (filterType == 0) {
                val = std::clamp((1.0f - (clickY / static_cast<float>(getHeight()))) * 127.0f, 0.0f, 127.0f);
            } else {
                val = std::clamp((0.5f - (clickY / static_cast<float>(getHeight()))) * 2.0f, -1.0f, 1.0f);
            }
            
            mPreviewControllerBeat = snapB;
            mPreviewControllerValue = val;
            repaint();
        }
    }
}

void PianoRollEditor::VelocityLane::mouseUp(const juce::MouseEvent& event) {
    auto* reg = getActiveRegion(mParent.mProject, mParent.mTrackId, mParent.mRegionId);
    if (!reg) return;
    
    int laneId = mParent.mLaneSelector.getSelectedId();
    if (laneId == 4) return;
    if (laneId == 1) {
        if (mActiveVelocityNoteId.empty()) return;
        auto noteIt = std::find_if(reg->midiNotes.begin(), reg->midiNotes.end(),
                                   [&](const MidiNote& n) { return n.id == mActiveVelocityNoteId; });
        if (noteIt != reg->midiNotes.end()) {
            float draggedVelocity = mPreviewVelocity;

            
            mParent.mUndoStack.executeCommand(std::make_unique<UpdateMidiNoteCommand>(
                mActiveVelocityNoteId, noteIt->pitch, noteIt->startBeat, noteIt->lengthBeats, draggedVelocity, noteIt->pitchOffsetCents
            ), mParent.mProject);
        }
        mActiveVelocityNoteId = "";
    } else {
        if (mActiveControllerEventId.empty()) return;
        auto it = std::find_if(reg->controllerEvents.begin(), reg->controllerEvents.end(),
                               [&](const MidiControllerEvent& e) { return e.id == mActiveControllerEventId; });
        if (it != reg->controllerEvents.end()) {
            double draggedBeat = mPreviewControllerBeat;
            float draggedValue = mPreviewControllerValue;
            


            
            mParent.mUndoStack.executeCommand(std::make_unique<UpdateMidiControllerEventCommand>(
                mParent.mRegionId, mActiveControllerEventId, draggedBeat, it->type, it->num, draggedValue
            ), mParent.mProject);
        }
        mActiveControllerEventId = "";
    }
    repaint();
}

double PianoRollEditor::snapBeat(double beat) const {
    if (mSnapFunction) return mSnapFunction(beat);
    return std::round(beat * 4.0) / 4.0;
}

/** Read-only copy; Cut and Paste each make one shared undoable mutation. */
bool PianoRollEditor::handleNoteClipboard(const juce::KeyPress& key) {
    if (!key.getModifiers().isCtrlDown()) return false;
    const int raw = key.getKeyCode();
    const int code = raw >= 'a' && raw <= 'z' ? raw - 'a' + 'A' : raw;
    auto* region = getActiveRegion(mProject, mTrackId, mRegionId);
    if (!region) return false;
    if (code == 'C' || code == 'X') {
        std::vector<MidiNote> copied;
        for (const auto& note : region->midiNotes)
            if (std::find(mSelectedNoteIds.begin(), mSelectedNoteIds.end(), note.id) != mSelectedNoteIds.end()) copied.push_back(note);
        ClipboardManager::getInstance().copyNotes(copied);
        if (code == 'X' && !copied.empty()) {
            if (mUndoStack.executeCommand(std::make_unique<DeleteMidiNotesCommand>(mRegionId, mSelectedNoteIds), mProject))
                mSelectedNoteIds.clear();
            mCanvas.repaint(); mVelocityLane.repaint();
        }
    } else if (code == 'V') pasteSelectedNotes();
    else if (code == 'A') {
        mSelectedNoteIds.clear(); for (const auto& n : region->midiNotes) mSelectedNoteIds.push_back(n.id);
        mCanvas.repaint();
    } else if (code == 'Z') { mUndoStack.undo(mProject); mCanvas.repaint(); mVelocityLane.repaint(); }
    else if (code == 'Y') { mUndoStack.redo(mProject); mCanvas.repaint(); mVelocityLane.repaint(); }
    else return false;
    return true;
}

/** Paste at the region-local playhead, assigning new monotonic note IDs. */
void PianoRollEditor::pasteSelectedNotes() {
    auto copied = ClipboardManager::getInstance().getNoteClipboard();
    auto* region = getActiveRegion(mProject, mTrackId, mRegionId);
    if (copied.empty() || !region) return;
    const double first = std::min_element(copied.begin(), copied.end(),
        [](const auto& a, const auto& b) { return a.startBeat < b.startBeat; })->startBeat;
    const double target = std::max(0.0, mEngine.getPlayheadBeats() - region->startBeat);
    const size_t previousCount = region->midiNotes.size();
    for (auto& note : copied) { note.id.clear(); note.startBeat += target - first; }
    if (!mUndoStack.executeCommand(std::make_unique<BatchAddMidiNotesCommand>(mRegionId, copied), mProject)) return;
    region = getActiveRegion(mProject, mTrackId, mRegionId);
    mSelectedNoteIds.clear();
    for (size_t i = previousCount; i < region->midiNotes.size(); ++i) mSelectedNoteIds.push_back(region->midiNotes[i].id);
    mCanvas.repaint(); mVelocityLane.repaint(); auditionSelection();
}

/** One arrow press updates the selected notes together, preserving their lengths. */
void PianoRollEditor::nudgeSelectedNotes(double beats, int semitones) {
    auto* region = getActiveRegion(mProject, mTrackId, mRegionId);
    if (!region || mSelectedNoteIds.empty() || !noteSelectionRefusal(*region, mSelectedNoteIds).empty()) return;
    double earliest = region->lengthBeats;
    for (const auto& n : region->midiNotes) if (noteIsInEdit(mSelectedNoteIds, n.id)) earliest = std::min(earliest, n.startBeat);
    beats = std::max(beats, -earliest);
    std::vector<BatchUpdateMidiNotesCommand::NoteUpdate> updates;
    for (const auto& n : region->midiNotes) if (noteIsInEdit(mSelectedNoteIds, n.id))
        updates.push_back({n.id, std::clamp(n.pitch + semitones, 0, 127), n.startBeat + beats,
            n.lengthBeats, n.velocity, n.pitchOffsetCents});
    mUndoStack.executeCommand(std::make_unique<BatchUpdateMidiNotesCommand>(updates), mProject);
    mCanvas.repaint(); mVelocityLane.repaint(); auditionSelection();
}

/** Cancels only this editor's pending job and its own sounding preview. */
void PianoRollEditor::stopNoteAudition() {
    *mAuditionAlive = false;
    if (!mAuditionJob.empty()) JobQueue::getSharedJobQueue().cancelJob(mAuditionJob);
    mAuditionJob.clear();
    if (mEngine.previews().state().label == mAuditionLabel) mEngine.previews().stopAll();
}

/** Audition is explicit, off by default, and never records the played preview. */
void PianoRollEditor::auditionSelection() {
    if (!mAuditionOnEdit.getToggleState() || mSelectedNoteIds.empty()) return;
    const auto found = findNote(mProject, mSelectedNoteIds.front());
    auto* track = findTrack(mProject, mTrackId);
    if (!found.note || !track) return;
    stopNoteAudition(); mAuditionAlive = std::make_shared<bool>(true);
    mAuditionJob = auditionEditedNote(mProject, *track, *found.note, mEngine.previews(), mAuditionAlive, mAuditionLabel);
}

/** Hiding the editor is a close for audition ownership, even if it remains allocated. */
void PianoRollEditor::visibilityChanged() {
    if (!isVisible()) { stopNoteAudition(); mDrag = {}; mIsSelectingBox = false; mVelocityLane.cancelGesture(); }
}

void PianoRollEditor::updatePlayheadPosition() {
    double beats = mEngine.getPlayheadBeats();
    float newPlayheadX = getBeatX(beats);
    
    if (newPlayheadX != mLastPlayheadX) {
        if (mLastPlayheadX >= 0.0f) {
            mCanvas.repaint(static_cast<int>(mLastPlayheadX) - 5, 0, 10, mCanvas.getHeight());
        }
        if (newPlayheadX >= 0.0f) {
            mCanvas.repaint(static_cast<int>(newPlayheadX) - 5, 0, 10, mCanvas.getHeight());
        }
        mLastPlayheadX = newPlayheadX;
    }
}

void PianoRollEditor::startLyricEditing(const std::string& noteId, const juce::Rectangle<int>& bounds) {
    mActiveLyricEditor = std::make_unique<LyricTextEditor>(
        [this](bool nextNote) { commitLyricEditing(nextNote); },
        [this]() { cancelLyricEditing(); }
    );
    mEditingLyricNoteId = noteId;
    
    std::string currentLyric;
    auto* reg = getActiveRegion(mProject, mTrackId, mRegionId);
    if (reg) {
        for (const auto& note : reg->midiNotes) {
            if (note.id == noteId) {
                currentLyric = note.lyric;
                break;
            }
        }
    }
    
    mActiveLyricEditor->setText(currentLyric, false);
    mActiveLyricEditor->selectAll();
    
    mVelocityLane.addAndMakeVisible(mActiveLyricEditor.get());
    mActiveLyricEditor->setBounds(bounds);
    mActiveLyricEditor->grabKeyboardFocus();
}

void PianoRollEditor::commitLyricEditing(bool nextNote) {
    if (!mActiveLyricEditor || mEditingLyricNoteId.empty()) return;
    
    if (auto* customEditor = dynamic_cast<LyricTextEditor*>(mActiveLyricEditor.get())) {
        customEditor->clearCallbacks();
    }
    
    std::string newLyric = mActiveLyricEditor->getText().toStdString();
    
    std::string cleanLyric;
    for (char c : newLyric) {
        if (static_cast<unsigned char>(c) >= 32 || c == '\n' || c == '\r' || c == '\t') {
            cleanLyric += c;
        }
    }
    if (cleanLyric.length() > 64) {
        cleanLyric = cleanLyric.substr(0, 64);
    }
    
    bool isMelisma = (cleanLyric == "_");
    if (isMelisma) {
        cleanLyric = "";
    }
    
    bool changed = false;
    auto* reg = getActiveRegion(mProject, mTrackId, mRegionId);
    if (reg) {
        for (const auto& note : reg->midiNotes) {
            if (note.id == mEditingLyricNoteId) {
                if (note.lyric != cleanLyric || note.isMelisma != isMelisma) {
                    changed = true;
                }
                break;
            }
        }
    }
    
    std::string completedNoteId = mEditingLyricNoteId;
    
    // Clear editor to avoid re-entry
    mActiveLyricEditor.reset();
    mEditingLyricNoteId = "";
    
    if (changed) {
        mUndoStack.executeCommand(std::make_unique<SetNoteLyricCommand>(completedNoteId, cleanLyric, isMelisma), mProject);
        mVelocityLane.repaint();
    }
    
    if (nextNote && reg) {
        std::vector<MidiNote> sortedNotes = reg->midiNotes;
        std::sort(sortedNotes.begin(), sortedNotes.end(), [](const MidiNote& a, const MidiNote& b) {
            return a.startBeat < b.startBeat;
        });
        
        auto currentIt = std::find_if(sortedNotes.begin(), sortedNotes.end(),
                                      [&](const MidiNote& n) { return n.id == completedNoteId; });
                                      
        if (currentIt != sortedNotes.end() && (currentIt + 1) != sortedNotes.end()) {
            auto nextNoteObj = *(currentIt + 1);
            
            int viewportX = mViewport.getViewPositionX();
            float x = getBeatX(nextNoteObj.startBeat) - viewportX;
            juce::Rectangle<int> nextBox(static_cast<int>(x) - 25, mVelocityLane.getHeight() / 2 - 10, 50, 20);
            
            startLyricEditing(nextNoteObj.id, nextBox);
        }
    }
}

void PianoRollEditor::cancelLyricEditing() {
    if (mActiveLyricEditor) {
        if (auto* customEditor = dynamic_cast<LyricTextEditor*>(mActiveLyricEditor.get())) {
            customEditor->clearCallbacks();
        }
    }
    mActiveLyricEditor.reset();
    mEditingLyricNoteId = "";
    mVelocityLane.repaint();
}

} // namespace MusiqueBox
