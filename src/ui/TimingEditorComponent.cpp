#include <ui/TimingEditorComponent.h>
#include <state/ReverseRegionCommand.h>
#include <ui/Finish.h>
#include <ui/MetalLookAndFeel.h>
#include <engine/AudioEngine.h>
#include <algorithm>
#include <cmath>
#include <cstdio>

namespace MusiqueBox {

namespace {

constexpr int kTitleRowHeight = 34;
constexpr int kControlRowHeight = 36;
constexpr int kRulerHeight = 26;
constexpr int kHandleStripHeight = 22;   // the top of the waveform, where anchor handles sit
constexpr int kReadoutLineHeight = 22;
constexpr float kReadoutFontPx = 15.0f;  // never smaller: Sowily reads this at a glance
constexpr float kAnchorHitPx = 7.0f;
constexpr float kTransientHitPx = 6.0f;
constexpr float kDragStartPx = 3.0f;
constexpr double kFineNudgeBeats = 0.01;
constexpr double kGridBeats = 0.25;      // a sixteenth note in 4/4
constexpr double kPartSpeedStep = 0.05;  // one press of Slower / Faster: five percent

/** Text colour on the dark arrange background, for any finish (Gunmetal's light stop is dark). */
juce::Colour onArrangeText(const Finish& f) { return f.isDark ? f.ink : f.a; }

std::string fmt3(double v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.3f", v);
    return buf;
}

/** Give a preview map's unnamed anchors names a refusal sentence can use. */
void namePreviewAnchors(TimingMap& map) {
    for (size_t i = 0; i < map.anchors.size(); ++i) {
        if (!map.anchors[i].id.empty()) continue;
        map.anchors[i].id = i == 0 ? "region start" : (i + 1 == map.anchors.size() ? "region end" : "new anchor");
    }
}

/** A late reading belongs to the exact source and song that requested it.
    This is a main-thread check; a worker never reads mutable project state. */
bool analysisStillCurrent(const TransientJobInput& input, ProjectState& project, uint64_t revision) {
    if (input.context.projectId != project.projectId || input.context.sourceRevision != revision) return false;
    const auto current = resolveTimingEditorTarget(project, input.regionId, "");
    const auto [track, region] = findRegion(project, input.regionId);
    return current.ok && region && region->reversed == input.reversed
        && current.takeId == input.takeId && current.filePath == input.filePath
        && std::abs(current.frame.sourceStartSeconds - input.sourceStartSeconds) < 1e-6
        && std::abs(current.frame.sourceEndSeconds - input.sourceEndSeconds) < 1e-6;
}

} // namespace

TimingEditorComponent::TimingEditorComponent(ProjectState& project, AudioEngine& engine, UndoStack& undoStack,
                                             std::function<void()> onClose)
    : mProject(project), mEngine(engine), mUndoStack(undoStack), mOnClose(std::move(onClose)) {
    setWantsKeyboardFocus(true);
    for (auto* b : {&mDetectButton, &mPinButton, &mRemoveButton, &mResetButton, &mCloseButton, &mSlowerButton, &mFasterButton, &mReverseButton})
        addAndMakeVisible(*b);
    addAndMakeVisible(mSensitivityLabel);
    addAndMakeVisible(mPartLabel);
    mSlowerButton.onClick = [this] { changeSelectedPartSpeed(1.0 - kPartSpeedStep); };
    mFasterButton.onClick = [this] { changeSelectedPartSpeed(1.0 + kPartSpeedStep); };
    setUpQuantizeControls();
    addAndMakeVisible(mSensitivity);
    mSensitivity.setRange(0.0, 100.0, 1.0);
    mSensitivity.setValue(50.0, juce::dontSendNotification);
    mSensitivity.setTextValueSuffix(" %");
    mSensitivity.setTextBoxStyle(juce::Slider::TextBoxRight, false, 64, 24);
    mDetectButton.onClick = [this] { detectTransients(); };
    mPinButton.onClick = [this] { togglePinSelected(); };
    mRemoveButton.onClick = [this] { removeSelected(); };
    mResetButton.onClick = [this] { resetTiming(); };
    mCloseButton.onClick = [this] { if (mOnClose) mOnClose(); };
    mReverseButton.onClick = [this] {
        auto [track, region] = findRegion(mProject, mRegionId);
        if (region) setReversed(!region->reversed);
    };
    mReverseButton.setTooltip("Reverse this source window before timing and pitch fitting. Anchors then address positions in the reversed window.");
    addAndMakeVisible(mTimingWindow);
    mTimingWindow.addItem("Timing: sustained (120 ms)", 1);
    mTimingWindow.addItem("Timing: shorter (100 ms)", 2);
    mTimingWindow.setTooltip("Timing-map processing only. Both presets can smear percussion or warble dense sound; audition the result.");
    mTimingWindow.onChange = [this] {
        runTimingCommand(std::make_unique<SetTimingWindowCommand>(mRegionId, mTimingWindow.getSelectedId() == 2));
    };
    updateReadout();
    updateButtons();
    startTimerHz(15);
}

TimingEditorComponent::~TimingEditorComponent() {
    stopTimer();
    // A job still running keeps only its own mailbox alive; it never touches this editor.
    if (mDetecting) JobQueue::getSharedJobQueue().cancelJob(mTransientJobId);
}

// ---------------------------------------------------------------------------
// What is shown
// ---------------------------------------------------------------------------

void TimingEditorComponent::setRegion(const std::string& regionId) {
    if (regionId != mRegionId) {
        cancelDrag();
        mRegionId = regionId;
        mTransients = {};
        mSelectedAnchorId.clear();
        mSelectedTransient = -1;
        mPartStart = mPartEnd = 0.0;
        mMessage.clear();
    }
    refreshFromProject();
}

void TimingEditorComponent::refreshFromProject() {
    syncTarget();
    if (!isDragging()) {
        mMap = {};
        mProposal = {};
        mListen = TimingListen::Edited;
        mVersionLine.clear();
        if (const Take* take = mTarget.ok ? shownTake() : nullptr) {
            mMap = take->timingMap;
            mProposal = take->proposedTimingMap;
            mListen = take->timingListen;
            mVersionLine = timingVersionSentence(*take);
        }
        refreshGrooveChoices();
        if (findTimingAnchor(mMap, mSelectedAnchorId) < 0) mSelectedAnchorId.clear();
        // The view follows the region's length -- which a timing edit may have changed --
        // but only between gestures, so the waveform never rescales under a moving pointer.
        mViewLength = mTarget.ok ? mTarget.frame.lengthBeats : 0.0;
        mPartEnd = std::min(mPartEnd, mViewLength);
        if (mPartEnd <= mPartStart) mPartStart = mPartEnd = 0.0;
    }
    updateReadout();
    updateButtons();
    repaint();
}

void TimingEditorComponent::syncTarget() {
    mTarget = resolveTimingEditorTarget(mProject, mRegionId, "");
    const auto [track, region] = findRegion(mProject, mRegionId);
    const bool reversed = region && region->reversed;
    if (reversed != mShownReversed) {
        if (mDetecting) JobQueue::getSharedJobQueue().cancelJob(mTransientJobId);
        mTransientBox.reset(); mDetecting = false;
        mTransients = {}; mSelectedTransient = -1;
        mShownReversed = reversed;
    }
    if (!mTarget.ok) {
        if (mRegionId.empty()) mTarget.error = "Double-click an audio region, or select one and choose Timing Editor.";
        return;
    }
    if (mTarget.filePath == mWaveformFile) return;
    // A different recording (a new region, or the take was switched): load its waveform.
    mWaveformFile = mTarget.filePath;
    mPeaks = {};
    mWaveformBox = std::make_shared<WaveformMailbox>();
    mLoadingWaveform = !enqueueTimingWaveform(mWaveformFile, mWaveformBox).empty();
}

/** The map the waveform is drawn through: the take's map, or its two edges when it has none. */
TimingMap TimingEditorComponent::effectiveMap() const {
    if (mMap.isActive()) return mMap;
    TimingMap edges;
    edges.anchors = timingEdgeAnchors(mTarget.frame);
    return edges;
}

double TimingEditorComponent::viewLengthBeats() const {
    if (mViewLength > 0.0) return mViewLength;
    return mTarget.frame.lengthBeats > 0.0 ? mTarget.frame.lengthBeats : 1.0;
}

float TimingEditorComponent::xForOffset(double offsetBeats) const {
    return static_cast<float>(mWaveArea.getX() + (offsetBeats / viewLengthBeats()) * mWaveArea.getWidth());
}

double TimingEditorComponent::offsetForX(float x) const {
    if (mWaveArea.getWidth() <= 0) return 0.0;
    return (static_cast<double>(x) - mWaveArea.getX()) / mWaveArea.getWidth() * viewLengthBeats();
}

/** The frame a preview map would give the region: its length follows the map's end
    (the same function the command asks, so a preview and a commit cannot disagree). */
TimingRegionFrame TimingEditorComponent::frameFor(const TimingMap& map) const {
    auto [track, region] = findRegion(mProject, mRegionId);
    if (region == nullptr) return mTarget.frame;
    return timingFrameAfterEdit(mTarget.frame, mDrag.startMap, map, *region, mProject);
}

// ---------------------------------------------------------------------------
// Jobs
// ---------------------------------------------------------------------------

bool TimingEditorComponent::detectTransients() {
    syncTarget();
    if (!mTarget.ok) {
        mMessage = mTarget.error;
        updateReadout();
        repaint();
        return false;
    }
    if (mDetecting) JobQueue::getSharedJobQueue().cancelJob(mTransientJobId);
    TransientJobInput input{mTarget.regionId, mTarget.takeId, mTarget.filePath, mTarget.frame.sourceStartSeconds,
                            mTarget.frame.sourceEndSeconds, mSensitivity.getValue() / 100.0, {}};
    if (auto [track, region] = findRegion(mProject, mRegionId); region) input.reversed = region->reversed;
    input.context = ProjectJobContext{mProject.projectId, 0, mUndoStack.getVersion(), {mTarget.regionId}, {}};
    mTransientBox = std::make_shared<TransientMailbox>();
    mTransientJobId = enqueueTransientAnalysis(input, mTransientBox);
    mDetecting = !mTransientJobId.empty();
    mMessage = mDetecting ? std::string() : std::string("Transient detection could not be queued.");
    updateReadout();
    updateButtons();
    repaint();
    return mDetecting;
}

void TimingEditorComponent::collectFinishedJobs() {
    const bool transients = collectTransientJob();
    const bool waveform = collectWaveformJob();
    const bool groove = collectGrooveJob();
    if (transients || waveform || groove) { updateReadout(); updateButtons(); repaint(); }
}

bool TimingEditorComponent::collectTransientJob() {
    bool changed = false;
    if (mTransientBox != nullptr) {
        std::lock_guard<std::mutex> lock(mTransientBox->mutex);
        if (mTransientBox->finished) {
            // A result for a window the region no longer shows is stale: never drawn.
            const bool sameWindow = mTransientBox->input.regionId == mRegionId
                && analysisStillCurrent(mTransientBox->input, mProject, mUndoStack.getVersion());
            if (mTransientBox->ok && sameWindow) { mTransients = mTransientBox->analysis; mMessage.clear(); }
            else mMessage = mTransientBox->ok ? "The region changed while transients were being detected; detect again." : mTransientBox->error;
            mSelectedTransient = -1;
            mDetecting = false;
            changed = true;
        }
    }
    if (changed) mTransientBox.reset();
    Job snapshot;
    if (mDetecting && JobQueue::getSharedJobQueue().getJob(mTransientJobId, snapshot) && snapshot.status == JobStatus::Cancelled) {
        // Cancelled from the job tray before it ever ran: its work never wrote the mailbox.
        mMessage = "Transient detection was cancelled. The take is unchanged.";
        mDetecting = false;
        mTransientBox.reset();
        changed = true;
    }
    return changed;
}

bool TimingEditorComponent::collectWaveformJob() {
    if (mWaveformBox == nullptr) return false;
    {
        std::lock_guard<std::mutex> lock(mWaveformBox->mutex);
        if (!mWaveformBox->finished) return false;
        if (mWaveformBox->ok) mPeaks = std::move(mWaveformBox->peaks);
        else mMessage = mWaveformBox->error;
    }
    mLoadingWaveform = false;
    mWaveformBox.reset();
    return true;
}

void TimingEditorComponent::timerCallback() {
    collectFinishedJobs();
    const juce::String before = mStatusLine;
    updateReadout();
    if (mStatusLine != before) repaint(mReadoutArea);
}

// ---------------------------------------------------------------------------
// Mouse
// ---------------------------------------------------------------------------

int TimingEditorComponent::anchorAt(float x, float y) const {
    if (!mWaveArea.toFloat().contains(x, y)) return -1;
    int best = -1;
    float bestDistance = kAnchorHitPx;
    for (size_t i = 0; i < mMap.anchors.size(); ++i) {
        const float d = std::abs(xForOffset(mMap.anchors[i].targetOffsetBeats) - x);
        if (d <= bestDistance) { bestDistance = d; best = static_cast<int>(i); }
    }
    return best;
}

int TimingEditorComponent::transientAt(float x, float y) const {
    if (!mWaveArea.toFloat().contains(x, y) || y < mWaveArea.getY() + kHandleStripHeight) return -1;
    const TimingMap map = effectiveMap();
    int best = -1;
    float bestDistance = kTransientHitPx;
    for (size_t i = 0; i < mTransients.transients.size(); ++i) {
        const double src = mTransients.transients[i].sourceSeconds;
        // A transient that already has an anchor on it IS that anchor: grabbing it moves the anchor.
        bool anchored = false;
        for (const auto& a : mMap.anchors) anchored = anchored || std::abs(a.sourceSeconds - src) < kTimingMinSourceSpanSeconds;
        const double off = timingOffsetBeatsForSource(map, src);
        if (anchored || !std::isfinite(off)) continue;
        const float d = std::abs(xForOffset(off) - x);
        if (d <= bestDistance) { bestDistance = d; best = static_cast<int>(i); }
    }
    return best;
}

double TimingEditorComponent::snappedOffset(float x, bool free) const {
    double offset = juce::jlimit(0.0, viewLengthBeats(), offsetForX(x));
    if (free) return offset;
    // Snap in SONG beats, not region beats: a region that starts off the grid still lands on it.
    const double absolute = std::round((mTarget.frame.startBeat + offset) / kGridBeats) * kGridBeats;
    return juce::jlimit(0.0, viewLengthBeats(), absolute - mTarget.frame.startBeat);
}

void TimingEditorComponent::mouseDown(const juce::MouseEvent& e) {
    grabKeyboardFocus();
    if (!mTarget.ok) return;
    mMessage.clear();
    const int anchor = anchorAt(e.position.x, e.position.y);
    const int transient = anchor >= 0 && e.position.y < mWaveArea.getY() + kHandleStripHeight
                              ? -1 : transientAt(e.position.x, e.position.y);
    if (transient >= 0) {
        mSelectedTransient = transient;
        mSelectedAnchorId.clear();
        beginDrag(DragKind::Transient, transient);
    } else if (anchor >= 0) {
        mSelectedAnchorId = mMap.anchors[static_cast<size_t>(anchor)].id;
        mSelectedTransient = -1;
        // Every anchor but the region's start can be dragged -- the end too, since stage 3.
        if (anchor > 0) beginDrag(DragKind::Anchor, anchor);
    } else {
        mSelectedAnchorId.clear();
        mSelectedTransient = -1;
        if (mWaveArea.toFloat().contains(e.position)) beginDrag(DragKind::Part, -1);
    }
    updateReadout();
    updateButtons();
    repaint();
}

void TimingEditorComponent::beginDrag(DragKind kind, int index) {
    mDrag = DragState{};
    mDrag.kind = kind;
    mDrag.index = index;
    mDrag.startMap = mMap;
    if (kind == DragKind::Part) {
        mDrag.offsetBeats = mDrag.partAnchorOffset = 0.0;
        return; // placed by the first mouseDrag, which knows where the pointer is
    }
    mDrag.offsetBeats = kind == DragKind::Anchor ? mMap.anchors[static_cast<size_t>(index)].targetOffsetBeats
        : timingOffsetBeatsForSource(effectiveMap(), mTransients.transients[static_cast<size_t>(index)].sourceSeconds);
}

void TimingEditorComponent::mouseDrag(const juce::MouseEvent& e) {
    if (!isDragging()) return;
    if (!mDrag.moved && e.getDistanceFromDragStart() < kDragStartPx) return;
    if (mDrag.kind == DragKind::Part) {
        // Selecting a part changes nothing, so it is neither snapped nor checked.
        if (!mDrag.moved) mDrag.partAnchorOffset = juce::jlimit(0.0, viewLengthBeats(), offsetForX(e.getMouseDownPosition().toFloat().x));
        mDrag.moved = true;
        const double here = juce::jlimit(0.0, viewLengthBeats(), offsetForX(e.position.x));
        mPartStart = std::min(mDrag.partAnchorOffset, here);
        mPartEnd = std::max(mDrag.partAnchorOffset, here);
        updateReadout();
        updateButtons();
        repaint();
        return;
    }
    mDrag.moved = true;
    previewDragAt(snappedOffset(e.position.x, e.mods.isAltDown()));
}

/** The map a drag to this offset would make, by the same rules the commands follow. */
TimingMap TimingEditorComponent::previewMapFor(double offsetBeats) const {
    TimingMap preview = mDrag.startMap;
    if (mDrag.kind == DragKind::Anchor) {
        moveTimingAnchorOffset(preview, static_cast<size_t>(mDrag.index), offsetBeats);
    } else {
        if (!preview.isActive()) preview.anchors = timingEdgeAnchors(mTarget.frame);
        insertTimingAnchorAt(preview, {"", mTransients.transients[static_cast<size_t>(mDrag.index)].sourceSeconds, 0.0, false},
                             offsetBeats);
    }
    namePreviewAnchors(preview);
    return preview;
}

/** Show the drag as it would sound, without touching the project. An impossible
    position is drawn as a ghost with the rule's own sentence, and the waveform stays put. */
void TimingEditorComponent::previewDragAt(double offsetBeats) {
    mDrag.offsetBeats = offsetBeats;
    const TimingMap preview = previewMapFor(offsetBeats);
    const TimingCheck check = validateTimingMap(preview, frameFor(preview), mProject.tempoMap, mProject.bpm);
    mDrag.refusal = check.ok ? std::string() : check.reason;
    mMap = check.ok ? preview : mDrag.startMap;
    updateReadout();
    repaint();
}

void TimingEditorComponent::mouseUp(const juce::MouseEvent&) {
    if (isDragging()) finishDrag();
}

/** The one commit of a drag: nothing changed during it, one command now. */
void TimingEditorComponent::finishDrag() {
    const DragState drag = mDrag;
    mDrag = DragState{};
    mMap = drag.startMap;
    if (drag.kind == DragKind::Part && !drag.moved) mPartStart = mPartEnd = 0.0; // a plain click clears the part
    if (!drag.moved || drag.kind == DragKind::Part) { updateReadout(); updateButtons(); repaint(); return; }
    const double targetBeat = mTarget.frame.startBeat + drag.offsetBeats;
    if (drag.kind == DragKind::Anchor) {
        const std::string id = drag.startMap.anchors[static_cast<size_t>(drag.index)].id;
        runTimingCommand(std::make_unique<MoveTimingAnchorCommand>(mTarget.regionId, mTarget.takeId, id, targetBeat));
    } else {
        addAnchorAtSource(mTransients.transients[static_cast<size_t>(drag.index)].sourceSeconds, drag.offsetBeats);
    }
}

void TimingEditorComponent::cancelDrag() {
    if (!isDragging()) return;
    if (mDrag.kind == DragKind::Part) mPartStart = mPartEnd = 0.0;
    mMap = mDrag.startMap;
    mDrag = DragState{};
    mMessage = "Drag cancelled. Nothing was changed.";
    updateReadout();
    repaint();
}

void TimingEditorComponent::mouseDoubleClick(const juce::MouseEvent& e) {
    if (!mTarget.ok || !mWaveArea.toFloat().contains(e.position)) return;
    // Anchor this moment of the recording where it sounds now; then it can be dragged.
    const TimingMap map = effectiveMap();
    const double offset = juce::jlimit(0.0, viewLengthBeats(), offsetForX(e.position.x));
    addAnchorAtSource(TimingDetail::sourceSecondsForOffset(map, offset), offset);
}

// ---------------------------------------------------------------------------
// Edits -- every one is a stage-1 command through the UndoStack
// ---------------------------------------------------------------------------

bool TimingEditorComponent::runTimingCommand(std::unique_ptr<Command> cmd, std::string* createdId) {
    const bool ok = mUndoStack.executeCommand(std::move(cmd), mProject, createdId);
    // A refusal is shown in the command's own words, the words the agent would get.
    mMessage = ok ? std::string() : mUndoStack.getLastErrorMsg();
    refreshFromProject();
    return ok;
}

bool TimingEditorComponent::addAnchorAtSource(double sourceSeconds, double offsetBeats) {
    std::string created;
    const bool ok = runTimingCommand(std::make_unique<AddTimingAnchorCommand>(
        mTarget.regionId, mTarget.takeId, sourceSeconds, mTarget.frame.startBeat + offsetBeats), &created);
    if (ok) { mSelectedAnchorId = created; mSelectedTransient = -1; updateReadout(); updateButtons(); }
    return ok;
}

bool TimingEditorComponent::nudgeSelected(double beats) {
    const int i = findTimingAnchor(mMap, mSelectedAnchorId);
    if (i < 0) return false;
    const double target = mTarget.frame.startBeat + mMap.anchors[static_cast<size_t>(i)].targetOffsetBeats + beats;
    return runTimingCommand(std::make_unique<MoveTimingAnchorCommand>(mTarget.regionId, mTarget.takeId, mSelectedAnchorId, target));
}

bool TimingEditorComponent::removeSelected() {
    if (findTimingAnchor(mMap, mSelectedAnchorId) < 0) return false;
    return runTimingCommand(std::make_unique<RemoveTimingAnchorCommand>(mTarget.regionId, mTarget.takeId, mSelectedAnchorId));
}

bool TimingEditorComponent::togglePinSelected() {
    const int i = findTimingAnchor(mMap, mSelectedAnchorId);
    if (i < 0) return false;
    const bool pinned = mMap.anchors[static_cast<size_t>(i)].pinned;
    return runTimingCommand(std::make_unique<SetTimingAnchorPinnedCommand>(mTarget.regionId, mTarget.takeId, mSelectedAnchorId, !pinned));
}

bool TimingEditorComponent::changeSelectedPartSpeed(double speed) {
    if (!mTarget.ok || !hasSelectedPart()) {
        mMessage = "Select a part first: drag across the waveform over the part that is too fast or too slow.";
        updateReadout();
        repaint();
        return false;
    }
    const double start = mTarget.frame.startBeat;
    const double newEnd = mPartStart + (mPartEnd - mPartStart) / speed;
    const bool ok = runTimingCommand(std::make_unique<SetTimingPartSpeedCommand>(
        mTarget.regionId, mTarget.takeId, start + mPartStart, start + mPartEnd, speed));
    // The part keeps covering the same music, which now lasts longer (or shorter).
    if (ok) { mPartEnd = std::min(newEnd, viewLengthBeats()); updateReadout(); updateButtons(); repaint(); }
    return ok;
}

bool TimingEditorComponent::resetTiming() {
    return runTimingCommand(std::make_unique<ResetTimingCommand>(mTarget.regionId, mTarget.takeId));
}

// ---------------------------------------------------------------------------
// Keyboard
// ---------------------------------------------------------------------------

bool TimingEditorComponent::selectNextAnchor(int direction) {
    if (mMap.anchors.empty()) return false;
    const int count = static_cast<int>(mMap.anchors.size());
    const int current = findTimingAnchor(mMap, mSelectedAnchorId);
    const int next = current < 0 ? (direction > 0 ? 0 : count - 1) : (current + direction + count) % count;
    mSelectedAnchorId = mMap.anchors[static_cast<size_t>(next)].id;
    mSelectedTransient = -1;
    return true;
}

bool TimingEditorComponent::selectNextTransient(int direction) {
    const int count = static_cast<int>(mTransients.transients.size());
    if (count == 0) return false;
    mSelectedTransient = mSelectedTransient < 0 ? (direction > 0 ? 0 : count - 1)
                                                : (mSelectedTransient + direction + count) % count;
    mSelectedAnchorId.clear();
    return true;
}

bool TimingEditorComponent::handleEditKeys(const juce::KeyPress& key) {
    const int code = key.getKeyCode();
    const bool shift = key.getModifiers().isShiftDown();
    if (code == juce::KeyPress::tabKey) return selectNextAnchor(shift ? -1 : 1);
    if (key.getTextCharacter() == '.') return selectNextTransient(1);
    if (key.getTextCharacter() == ',') return selectNextTransient(-1);
    if (code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey) {
        const double step = shift ? kGridBeats : kFineNudgeBeats;
        return nudgeSelected(code == juce::KeyPress::leftKey ? -step : step);
    }
    if (code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey) return removeSelected();
    if (key.getTextCharacter() == 'p' || key.getTextCharacter() == 'P') return togglePinSelected();
    if (key.getTextCharacter() == '-') return changeSelectedPartSpeed(1.0 - kPartSpeedStep);
    if (key.getTextCharacter() == '+' || key.getTextCharacter() == '=') return changeSelectedPartSpeed(1.0 + kPartSpeedStep);
    if (code == juce::KeyPress::returnKey && mSelectedTransient >= 0) {
        const double src = mTransients.transients[static_cast<size_t>(mSelectedTransient)].sourceSeconds;
        return addAnchorAtSource(src, timingOffsetBeatsForSource(effectiveMap(), src));
    }
    return false;
}

bool TimingEditorComponent::keyPressed(const juce::KeyPress& key) {
    if (key.getKeyCode() == juce::KeyPress::escapeKey) {
        if (isDragging()) cancelDrag();
        else if (mOnClose) mOnClose();
        return true;
    }
    // Arrows, Tab and Delete are swallowed even when there is nothing to act on, so
    // they never fall through to the arrangement behind the editor and move a region.
    const int code = key.getKeyCode();
    const bool editorKey = code == juce::KeyPress::tabKey || code == juce::KeyPress::leftKey || code == juce::KeyPress::rightKey
                           || code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey;
    if (!mTarget.ok || isDragging()) return editorKey;
    const bool handled = handleEditKeys(key);
    updateReadout();
    updateButtons();
    repaint();
    return handled || editorKey;
}

// ---------------------------------------------------------------------------
// Words on screen
// ---------------------------------------------------------------------------

juce::String TimingEditorComponent::selectionReadout() const {
    if (isDragging() && !mDrag.refusal.empty()) return "Would be refused: " + juce::String(mDrag.refusal);
    const double start = mTarget.frame.startBeat;
    if (mDrag.kind == DragKind::Transient && mDrag.moved) {
        const double src = mTransients.transients[static_cast<size_t>(mDrag.index)].sourceSeconds;
        return "Recording " + juce::String(fmt3(src)) + " s -> project beat " + fmt3(start + mDrag.offsetBeats) + " ("
               + timingBarBeatText(mProject, start + mDrag.offsetBeats) + "). Release to anchor it here; Esc cancels.";
    }
    if (const int i = findTimingAnchor(mMap, mSelectedAnchorId); i >= 0)
        return juce::String(timingAnchorReadout(mProject, mMap, static_cast<size_t>(i), start));
    if (hasSelectedPart()) {
        return juce::String(timingPartReadout(mProject, effectiveMap(), mTarget.frame, mPartStart, mPartEnd))
               + " Slower / Faster: 5%, the rest moves to make room.";
    }
    if (mSelectedTransient >= 0 && mSelectedTransient < static_cast<int>(mTransients.transients.size())) {
        const auto& t = mTransients.transients[static_cast<size_t>(mSelectedTransient)];
        const double now = start + timingOffsetBeatsForSource(effectiveMap(), t.sourceSeconds);
        return juce::String(mShownReversed ? "Transient in reversed source at " : "Transient at recording ")
            + juce::String(fmt3(t.sourceSeconds)) + " s, " + (t.clear ? "clear" : "uncertain")
               + " (rises " + juce::String(t.riseDb, 1) + " dB), sounding at project beat " + fmt3(now) + " ("
               + timingBarBeatText(mProject, now) + "). Drag it onto a beat, or press Enter to anchor it where it is.";
    }
    return "Drag across the waveform to select a part and make it Slower or Faster, or drag a transient mark onto a "
           "beat (Alt: freely). Tab selects anchors, arrows nudge, Delete removes, P pins, Esc cancels or closes.";
}

juce::String TimingEditorComponent::timingStatusSentence() const {
    const auto [track, region] = findRegion(mProject, mRegionId);
    return juce::String(mEngine.getRegionPlaybackReadout(mRegionId, region && region->reversed).message);
}

void TimingEditorComponent::updateReadout() {
    mReadoutLine = mTarget.ok ? selectionReadout() : juce::String(mTarget.error);
    juce::String detection;
    if (!mMessage.empty()) detection = juce::String(mMessage);
    else if (mDetecting) detection = "Detecting transients...";
    else if (mTransients.verdict == TransientVerdict::NotRun) detection = "Transients have not been detected on this take. Press Detect transients.";
    else detection = juce::String(transientSummary(mTransients));
    mStatusLine = detection + "\n" + timingStatusSentence() + "\n" + juce::String(mVersionLine);
}

void TimingEditorComponent::updateButtons() {
    auto [reverseTrack, reverseRegion] = findRegion(mProject, mRegionId);
    mReverseButton.setEnabled(reverseRegion && reverseRegion->type == RegionType::Audio && !reverseTrack->editLocked);
    mReverseButton.setButtonText(reverseRegion && reverseRegion->reversed ? "Reverse: On" : "Reverse: Off");
    mTimingWindow.setEnabled(mReverseButton.isEnabled());
    mTimingWindow.setSelectedId(reverseRegion && reverseRegion->timingShortWindow ? 2 : 1, juce::dontSendNotification);
    const int i = findTimingAnchor(mMap, mSelectedAnchorId);
    const bool movable = i > 0 && i + 1 < static_cast<int>(mMap.anchors.size());
    const bool pinnable = i > 0; // interior anchors and the region's end; the start is always pinned
    mDetectButton.setEnabled(mTarget.ok);
    mDetectButton.setButtonText(mDetecting ? "Detecting..." : "Detect transients");
    mPinButton.setEnabled(pinnable);
    mPinButton.setButtonText(pinnable && mMap.anchors[static_cast<size_t>(i)].pinned ? "Unpin" : "Pin");
    mRemoveButton.setEnabled(movable);
    mResetButton.setEnabled(mTarget.ok && mMap.isActive());
    mSlowerButton.setEnabled(mTarget.ok && hasSelectedPart());
    mFasterButton.setEnabled(mTarget.ok && hasSelectedPart());
    const bool proposal = mProposal.isActive();
    const Take* take = mTarget.ok ? shownTake() : nullptr;
    mAnchorTransientsButton.setEnabled(mTarget.ok && !mTransients.transients.empty());
    mPreviewButton.setEnabled(mTarget.ok && mMap.anchors.size() > 2);
    mAcceptButton.setEnabled(proposal);
    mDiscardButton.setEnabled(proposal);
    mRestoreButton.setEnabled(take != nullptr && !take->timingAlternatives.empty());
    mListenOriginal.setEnabled(mMap.isActive() || proposal);
    mListenEdited.setEnabled(mMap.isActive() || proposal);
    mListenProposed.setEnabled(proposal);
    mGrooveButton.setEnabled(mTarget.ok && mGrooveBox == nullptr);
    mGrooveButton.setButtonText(mGrooveBox != nullptr ? "Reading groove..." : "Take groove from...");
    // The version playing is said in the button's own words, not by its toggled colour: the
    // toggled face measured 1.5:1 text contrast in Gunmetal (stage-3 notes §3), unreadable for Sowily.
    for (auto which : {TimingListen::Original, TimingListen::Edited, TimingListen::Proposed}) {
        const juce::String name = which == TimingListen::Original ? "Original" : (which == TimingListen::Proposed ? "Proposed" : "Edited");
        const bool playing = mListen == which && (mMap.isActive() || proposal);
        listenButton(which).setButtonText(playing ? "[ " + name + " ]" : name);
    }
}

// ---------------------------------------------------------------------------
// Layout and painting
// ---------------------------------------------------------------------------

void TimingEditorComponent::resized() {
    auto area = getLocalBounds();
    mTitleArea = area.removeFromTop(kTitleRowHeight);
    mCloseButton.setBounds(mTitleArea.removeFromRight(96).reduced(4));
    mReverseButton.setBounds(mTitleArea.removeFromRight(120).reduced(4));
    mTimingWindow.setBounds(mTitleArea.removeFromRight(225).reduced(4));
    layoutTopBar(area.removeFromTop(kControlRowHeight));
    layoutQuantizeRows(area);
    mReadoutArea = area.removeFromBottom(kReadoutLineHeight * 4 + 12);
    mRulerArea = area.removeFromTop(kRulerHeight).reduced(8, 0);
    mWaveArea = area.reduced(8, 4);
}

void TimingEditorComponent::layoutTopBar(juce::Rectangle<int> bar) {
    bar = bar.reduced(6, 3);
    mDetectButton.setBounds(bar.removeFromLeft(160));
    bar.removeFromLeft(8);
    mSensitivityLabel.setBounds(bar.removeFromLeft(86));
    mSensitivity.setBounds(bar.removeFromLeft(170));
    bar.removeFromLeft(12);
    mResetButton.setBounds(bar.removeFromRight(118));
    bar.removeFromRight(6);
    mRemoveButton.setBounds(bar.removeFromRight(130));
    bar.removeFromRight(6);
    mPinButton.setBounds(bar.removeFromRight(72));
}

void TimingEditorComponent::paint(juce::Graphics& g) {
    const Finish& f = MetalLookAndFeel::activeFinish(*this);
    MetalLookAndFeel::paintCachedPanel(g, *this, getLocalBounds().withBottom(mRulerArea.getY()), true, 0.0f);
    g.setColour(kArrangeBg);
    g.fillRect(getLocalBounds().withTop(mRulerArea.getY()));
    g.setColour(f.ink);
    g.setFont(juce::Font(17.0f, juce::Font::bold));
    const juce::String title = mTarget.ok ? "Timing - " + juce::String(mTarget.regionName) + "  (" + mTarget.takeLabel + ")"
                                          : juce::String("Timing");
    g.drawFittedText(title, mTitleArea.reduced(10, 0), juce::Justification::centredLeft, 1, 1.0f);
    mSensitivityLabel.setColour(juce::Label::textColourId, f.ink);
    for (auto* l : {&mPartLabel, &mQuantizeLabel, &mStrengthLabel, &mSwingLabel, &mListenLabel})
        l->setColour(juce::Label::textColourId, f.ink);
    paintRuler(g);
    paintPart(g);
    paintWaveform(g);
    paintTransients(g);
    paintAnchors(g);
    paintProposal(g);
    paintReadout(g);
}

void TimingEditorComponent::paintRuler(juce::Graphics& g) const {
    if (!mTarget.ok || mTarget.frame.lengthBeats <= 0.0) return;
    const Finish& f = MetalLookAndFeel::activeFinish(*this);
    g.setFont(juce::Font(14.0f));
    const double start = mTarget.frame.startBeat;
    for (double beat = std::ceil(start); beat <= start + viewLengthBeats() + 1e-9; beat += 1.0) {
        const float x = xForOffset(beat - start);
        const BarPosition pos = mProject.timeSignatureMap.barAtBeat(beat, mProject.timeSignatureNumerator, mProject.timeSignatureDenominator);
        const bool downbeat = std::abs(pos.beatInBar) < 1e-6;
        g.setColour(onArrangeText(f).withAlpha(downbeat ? 0.9f : 0.35f));
        g.drawVerticalLine(juce::roundToInt(x), static_cast<float>(mRulerArea.getBottom() - (downbeat ? 14 : 7)),
                           static_cast<float>(mWaveArea.getBottom()));
        if (downbeat) g.drawText(juce::String(pos.bar), juce::roundToInt(x) + 3, mRulerArea.getY(), 40, 16, juce::Justification::left);
    }
}

/** The selected part, as a band behind the waveform: the music Slower / Faster will change. */
void TimingEditorComponent::paintPart(juce::Graphics& g) const {
    if (!mTarget.ok || !hasSelectedPart()) return;
    const Finish& f = MetalLookAndFeel::activeFinish(*this);
    const float x0 = xForOffset(mPartStart), x1 = xForOffset(mPartEnd);
    const auto band = juce::Rectangle<float>(x0, static_cast<float>(mWaveArea.getY() + kHandleStripHeight),
                                             x1 - x0, static_cast<float>(mWaveArea.getHeight() - kHandleStripHeight));
    g.setColour(f.glow.withAlpha(0.18f));
    g.fillRect(band);
    g.setColour(f.glow.withAlpha(0.8f));
    g.drawRect(band, 1.5f);
}

void TimingEditorComponent::paintWaveform(juce::Graphics& g) const {
    const Finish& f = MetalLookAndFeel::activeFinish(*this);
    g.setColour(f.line);
    g.drawRect(mWaveArea);
    auto bodyText = [&](const juce::String& text) {
        g.setColour(onArrangeText(f));
        g.setFont(juce::Font(kReadoutFontPx));
        g.drawFittedText(text, mWaveArea.reduced(12), juce::Justification::centred, 3, 1.0f);
    };
    if (!mTarget.ok) return bodyText(mTarget.error);
    if (mPeaks.mins.empty()) return bodyText(mLoadingWaveform ? "Loading the waveform..." : "The waveform could not be loaded.");
    const TimingMap map = effectiveMap();
    const double binsPerSecond = mPeaks.sampleRate / mPeaks.samplesPerBin;
    const float mid = static_cast<float>(mWaveArea.getCentreY() + kHandleStripHeight / 2);
    const float half = (mWaveArea.getHeight() - kHandleStripHeight) * 0.46f;
    const auto [track, region] = findRegion(mProject, mRegionId);
    const bool reversed = region && region->reversed;
    const auto sourceTime = [&](float x) {
        const double seconds = TimingDetail::sourceSecondsForOffset(map, offsetForX(x));
        return reversed ? map.anchors.front().sourceSeconds + map.anchors.back().sourceSeconds - seconds : seconds;
    };
    g.setColour(f.glow.withAlpha(0.75f));
    for (int px = mWaveArea.getX() + 1; px < mWaveArea.getRight() - 1; ++px) {
        auto b0 = static_cast<int64_t>(sourceTime(static_cast<float>(px)) * binsPerSecond);
        auto b1 = static_cast<int64_t>(sourceTime(px + 1.0f) * binsPerSecond);
        if (b1 < b0) std::swap(b0,b1);
        float lo = 0.0f, hi = 0.0f;
        for (int64_t b = std::max<int64_t>(0, b0); b <= std::min<int64_t>(static_cast<int64_t>(mPeaks.mins.size()) - 1, std::max(b0, b1)); ++b) {
            lo = std::min(lo, mPeaks.mins[static_cast<size_t>(b)]);
            hi = std::max(hi, mPeaks.maxs[static_cast<size_t>(b)]);
        }
        g.drawVerticalLine(px, mid - hi * half, mid - lo * half + 1.0f);
    }
}

void TimingEditorComponent::paintTransients(juce::Graphics& g) const {
    if (!mTarget.ok) return;
    const Finish& f = MetalLookAndFeel::activeFinish(*this);
    const TimingMap map = effectiveMap();
    const float top = static_cast<float>(mWaveArea.getY() + kHandleStripHeight);
    for (size_t i = 0; i < mTransients.transients.size(); ++i) {
        const auto& t = mTransients.transients[i];
        const double off = timingOffsetBeatsForSource(map, t.sourceSeconds);
        if (!std::isfinite(off)) continue;
        const float x = xForOffset(off);
        const bool selected = static_cast<int>(i) == mSelectedTransient;
        g.setColour(onArrangeText(f).withAlpha(t.clear ? 0.95f : 0.5f));
        const float thickness = selected ? 3.0f : 1.5f;
        if (t.clear) g.drawLine(x, top, x, static_cast<float>(mWaveArea.getBottom()), thickness);
        else { const float dashes[] = {5.0f, 4.0f}; g.drawDashedLine({x, top, x, static_cast<float>(mWaveArea.getBottom())}, dashes, 2, thickness); }
        // A diamond on top, so a transient never reads as one more grid line: solid when clear, hollow when not.
        juce::Path diamond;
        const float r = selected ? 7.0f : 5.5f;
        diamond.addQuadrilateral(x, top + 2.0f, x + r, top + 2.0f + r, x, top + 2.0f + 2.0f * r, x - r, top + 2.0f + r);
        if (t.clear) g.fillPath(diamond); else g.strokePath(diamond, juce::PathStrokeType(1.5f));
    }
}

void TimingEditorComponent::paintAnchors(juce::Graphics& g) const {
    const Finish& f = MetalLookAndFeel::activeFinish(*this);
    const float top = static_cast<float>(mWaveArea.getY());
    for (size_t i = 0; i < mMap.anchors.size(); ++i) {
        const auto& a = mMap.anchors[i];
        const bool edge = i == 0 || i + 1 == mMap.anchors.size();
        const bool selected = a.id == mSelectedAnchorId && !a.id.empty();
        const float x = xForOffset(a.targetOffsetBeats);
        const juce::Colour c = edge ? onArrangeText(f).withAlpha(0.6f) : f.glow;
        g.setColour(c);
        g.drawLine(x, top, x, static_cast<float>(mWaveArea.getBottom()), selected ? 3.0f : 2.0f);
        juce::Path handle;
        handle.addTriangle(x - 8.0f, top + 1.0f, x + 8.0f, top + 1.0f, x, top + kHandleStripHeight - 3.0f);
        // Filled = pinned. The start is always pinned, so its handle stays hollow and says nothing.
        if (a.pinned && i > 0) g.fillPath(handle); else g.strokePath(handle, juce::PathStrokeType(selected ? 2.5f : 1.5f));
    }
    if (isDragging() && !mDrag.refusal.empty()) {
        const float x = xForOffset(mDrag.offsetBeats);
        g.setColour(kStatusWarn);
        const float dashes[] = {6.0f, 4.0f};
        g.drawDashedLine({x, top, x, static_cast<float>(mWaveArea.getBottom())}, dashes, 2, 2.0f);
    }
}

void TimingEditorComponent::paintReadout(juce::Graphics& g) const {
    const Finish& f = MetalLookAndFeel::activeFinish(*this);
    auto area = mReadoutArea.reduced(12, 6);
    g.setFont(juce::Font(kReadoutFontPx));
    const bool refusedDrag = isDragging() && !mDrag.refusal.empty();
    g.setColour(refusedDrag ? kStatusWarn : onArrangeText(f));
    g.drawFittedText(mReadoutLine, area.removeFromTop(kReadoutLineHeight), juce::Justification::centredLeft, 1, 1.0f);
    const auto lines = juce::StringArray::fromLines(mStatusLine);
    g.setColour(mMessage.empty() ? onArrangeText(f).withAlpha(0.85f) : kStatusWarn);
    g.drawFittedText(lines[0], area.removeFromTop(kReadoutLineHeight), juce::Justification::centredLeft, 1, 1.0f);
    const bool timingRefused = mEngine.getRegionTimingStatus(mRegionId) == StretchStatus::Failed && mMap.isActive();
    g.setColour(timingRefused ? kStatusWarn : onArrangeText(f).withAlpha(0.85f));
    g.drawFittedText(lines[1], area.removeFromTop(kReadoutLineHeight), juce::Justification::centredLeft, 1, 1.0f);
    // Which version is heard, in the words the agent's list_timing_anchors returns.
    g.setColour(mListen == TimingListen::Edited ? onArrangeText(f).withAlpha(0.85f) : f.glow);
    g.drawFittedText(lines[2], area.removeFromTop(kReadoutLineHeight), juce::Justification::centredLeft, 1, 1.0f);
}

// ---------------------------------------------------------------------------
// Stage 3: quantize, listen, keep -- every change is one command, the agent's too
// ---------------------------------------------------------------------------

namespace {
constexpr int kGrooveItemBase = 100;   // grid box ids at or above this are kept grooves
struct GridChoice { int id; const char* label; double beats; };
constexpr GridChoice kGridChoices[] = {
    {1, "1 beat (quarter notes)", 1.0}, {2, "1/2 beat (eighths)", 0.5}, {3, "1/4 beat (sixteenths)", 0.25},
    {4, "1/3 beat (triplets)", 1.0 / 3.0}, {5, "1/8 beat (32nds)", 0.125}};
} // namespace

void TimingEditorComponent::setUpQuantizeControls() {
    for (auto* b : {&mAnchorTransientsButton, &mPreviewButton, &mGrooveButton, &mListenOriginal, &mListenEdited,
                    &mListenProposed, &mAcceptButton, &mDiscardButton, &mRestoreButton}) addAndMakeVisible(*b);
    for (auto* l : {&mQuantizeLabel, &mStrengthLabel, &mSwingLabel, &mListenLabel}) addAndMakeVisible(*l);
    addAndMakeVisible(mGridBox);
    for (auto* s : {&mStrength, &mSwing}) {
        addAndMakeVisible(*s);
        s->setRange(0.0, 100.0, 1.0);
        s->setTextValueSuffix(" %");
        s->setTextBoxStyle(juce::Slider::TextBoxRight, false, 64, 24);
    }
    mStrength.setValue(100.0, juce::dontSendNotification);
    mSwing.setValue(0.0, juce::dontSendNotification);
    for (const auto& c : kGridChoices) mGridBox.addItem(c.label, c.id);
    mGridBox.setSelectedId(3, juce::dontSendNotification);
    mAnchorTransientsButton.onClick = [this] { anchorClearTransients(); };
    mPreviewButton.onClick = [this] { previewQuantize(); };
    mGrooveButton.onClick = [this] { showGrooveSourceMenu(); };
    mListenOriginal.onClick = [this] { setListen(TimingListen::Original); };
    mListenEdited.onClick = [this] { setListen(TimingListen::Edited); };
    mListenProposed.onClick = [this] { setListen(TimingListen::Proposed); };
    mAcceptButton.onClick = [this] { acceptProposal(); };
    mDiscardButton.onClick = [this] { discardProposal(); };
    mRestoreButton.onClick = [this] { restoreEarlier(); };
}

void TimingEditorComponent::layoutQuantizeRows(juce::Rectangle<int>& area) {
    auto row = area.removeFromTop(kControlRowHeight).reduced(6, 3);
    mPartLabel.setBounds(row.removeFromLeft(118));
    mSlowerButton.setBounds(row.removeFromLeft(96));
    row.removeFromLeft(6);
    mFasterButton.setBounds(row.removeFromLeft(96));
    row.removeFromLeft(18);
    mAnchorTransientsButton.setBounds(row.removeFromLeft(200));
    row.removeFromLeft(14);
    mGrooveButton.setBounds(row.removeFromLeft(170));
    // Every row fits the 800 px the stage-2 bounds test holds the editor to (788 after the margins).
    row = area.removeFromTop(kControlRowHeight).reduced(6, 3);
    mQuantizeLabel.setBounds(row.removeFromLeft(100));
    mGridBox.setBounds(row.removeFromLeft(170));
    mStrengthLabel.setBounds(row.removeFromLeft(72).withTrimmedLeft(8));
    mStrength.setBounds(row.removeFromLeft(130));
    mSwingLabel.setBounds(row.removeFromLeft(58).withTrimmedLeft(8));
    mSwing.setBounds(row.removeFromLeft(130));
    row.removeFromLeft(8);
    mPreviewButton.setBounds(row.removeFromLeft(90));
    row = area.removeFromTop(kControlRowHeight).reduced(6, 3);
    mListenLabel.setBounds(row.removeFromLeft(62));
    for (auto* b : {&mListenOriginal, &mListenEdited, &mListenProposed}) { b->setBounds(row.removeFromLeft(96)); row.removeFromLeft(4); }
    row.removeFromLeft(14);
    mAcceptButton.setBounds(row.removeFromLeft(84));
    row.removeFromLeft(6);
    mDiscardButton.setBounds(row.removeFromLeft(84));
    row.removeFromLeft(14);
    mRestoreButton.setBounds(row.removeFromLeft(136));
}

juce::Button& TimingEditorComponent::listenButton(TimingListen which) {
    return which == TimingListen::Original ? mListenOriginal : (which == TimingListen::Proposed ? mListenProposed : mListenEdited);
}

const Take* TimingEditorComponent::shownTake() const {
    auto [track, region] = findRegion(mProject, mRegionId);
    if (region == nullptr) return nullptr;
    for (const auto& t : region->takes) if (t.takeId == mTarget.takeId) return &t;
    return nullptr;
}

void TimingEditorComponent::refreshGrooveChoices() {
    const int selected = mGridBox.getSelectedId();
    mGridBox.clear(juce::dontSendNotification);
    for (const auto& c : kGridChoices) mGridBox.addItem(c.label, c.id);
    for (size_t i = 0; i < mProject.timingGrooves.size(); ++i)
        mGridBox.addItem("Groove: " + juce::String(mProject.timingGrooves[i].name), kGrooveItemBase + static_cast<int>(i));
    mGridBox.setSelectedId(mGridBox.indexOfItemId(selected) >= 0 ? selected : 3, juce::dontSendNotification);
}

bool TimingEditorComponent::anchorClearTransients() {
    std::vector<double> clear;
    for (const auto& t : mTransients.transients) if (t.clear) clear.push_back(t.sourceSeconds);
    if (clear.empty()) {
        mMessage = "No clear transients to anchor. Press Detect transients first (or raise the sensitivity).";
        updateReadout();
        repaint();
        return false;
    }
    return runTimingCommand(std::make_unique<AddTimingAnchorsInPlaceCommand>(mTarget.regionId, mTarget.takeId, clear));
}

std::vector<std::string> TimingEditorComponent::quantizeTargetIds() const {
    std::vector<std::string> ids;
    if (hasSelectedPart()) {
        for (size_t i = 1; i + 1 < mMap.anchors.size(); ++i) {
            const double off = mMap.anchors[i].targetOffsetBeats;
            if (off >= mPartStart && off <= mPartEnd) ids.push_back(mMap.anchors[i].id);
        }
        // A part with no anchors in it names one that cannot exist, so the command refuses by name
        // rather than quietly quantizing the whole take.
        if (ids.empty()) ids.push_back("(no anchor inside the selected part)");
        return ids;
    }
    const int i = findTimingAnchor(mMap, mSelectedAnchorId);
    if (i > 0 && i + 1 < static_cast<int>(mMap.anchors.size())) ids.push_back(mSelectedAnchorId);
    return ids;
}

bool TimingEditorComponent::previewQuantize() {
    const int id = mGridBox.getSelectedId();
    const double strength = mStrength.getValue() / 100.0;
    if (id >= kGrooveItemBase && id - kGrooveItemBase < static_cast<int>(mProject.timingGrooves.size())) {
        return runTimingCommand(std::make_unique<ProposeTimingGrooveCommand>(mTarget.regionId, mTarget.takeId, quantizeTargetIds(),
                                                                             mProject.timingGrooves[static_cast<size_t>(id - kGrooveItemBase)].id, strength));
    }
    double beats = 0.25;
    for (const auto& c : kGridChoices) if (c.id == id) beats = c.beats;
    return runTimingCommand(std::make_unique<ProposeTimingQuantizeCommand>(mTarget.regionId, mTarget.takeId, quantizeTargetIds(),
                                                                           TimingGrid{beats, mSwing.getValue() / 100.0}, strength));
}

bool TimingEditorComponent::setListen(TimingListen which) {
    return runTimingCommand(std::make_unique<SetTimingListenCommand>(mTarget.regionId, mTarget.takeId, which));
}

bool TimingEditorComponent::setReversed(bool reversed) {
    return runTimingCommand(std::make_unique<SetRegionReverseCommand>(mRegionId, reversed));
}

bool TimingEditorComponent::acceptProposal() {
    return runTimingCommand(std::make_unique<AcceptTimingProposalCommand>(mTarget.regionId, mTarget.takeId));
}

bool TimingEditorComponent::discardProposal() {
    return runTimingCommand(std::make_unique<DiscardTimingProposalCommand>(mTarget.regionId, mTarget.takeId));
}

bool TimingEditorComponent::restoreEarlier() {
    const Take* take = shownTake();
    const int newest = take ? static_cast<int>(take->timingAlternatives.size()) - 1 : -1;
    return runTimingCommand(std::make_unique<RestoreTimingAlternativeCommand>(mTarget.regionId, mTarget.takeId, newest));
}

void TimingEditorComponent::showGrooveSourceMenu() {
    juce::PopupMenu menu;
    std::vector<std::string> regionIds;
    for (const auto& track : mProject.tracks)
        for (const auto& region : track.regions) {
            if (region.id == mRegionId) continue;
            regionIds.push_back(region.id);
            menu.addItem(static_cast<int>(regionIds.size()), juce::String(track.name) + " - " + juce::String(region.name)
                                                                 + (region.type == RegionType::Midi ? " (MIDI)" : " (audio)"));
        }
    if (regionIds.empty()) { mMessage = "There is no other region in the song to take a groove from."; updateReadout(); repaint(); return; }
    juce::Component::SafePointer<TimingEditorComponent> safe(this);
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&mGrooveButton), [safe, regionIds](int chosen) {
        if (safe != nullptr && chosen > 0) safe->takeGrooveFrom(regionIds[static_cast<size_t>(chosen - 1)]);
    });
}

bool TimingEditorComponent::takeGrooveFrom(const std::string& referenceRegionId) {
    auto [track, region] = findRegion(mProject, referenceRegionId);
    if (region == nullptr) { mMessage = "That region no longer exists."; updateReadout(); repaint(); return false; }
    double step = 0.25;
    for (const auto& c : kGridChoices) if (c.id == mGridBox.getSelectedId()) step = c.beats;
    if (region->type == RegionType::Midi) {
        std::string created;
        const bool ok = runTimingCommand(std::make_unique<CreateTimingGrooveCommand>(referenceRegionId, region->startBeat,
                                                                                     region->startBeat + region->lengthBeats, step), &created);
        if (ok) { refreshGrooveChoices(); mGridBox.setSelectedId(kGrooveItemBase + static_cast<int>(mProject.timingGrooves.size()) - 1, juce::dontSendNotification); }
        return ok;
    }
    // An audio reference has no notes: its transients are detected first, off the message thread.
    const TimingEditorTarget ref = resolveTimingEditorTarget(mProject, referenceRegionId, "");
    if (!ref.ok) { mMessage = ref.error; updateReadout(); repaint(); return false; }
    TransientJobInput input{ref.regionId, ref.takeId, ref.filePath, ref.frame.sourceStartSeconds, ref.frame.sourceEndSeconds, 0.5, {}};
    input.reversed = region->reversed;
    input.context = ProjectJobContext{mProject.projectId, 0, mUndoStack.getVersion(), {ref.regionId}, {}};
    mGrooveBox = std::make_shared<TransientMailbox>();
    mGrooveRegionId = referenceRegionId;
    if (enqueueTransientAnalysis(input, mGrooveBox).empty()) { mGrooveBox.reset(); mMessage = "Reading the groove could not be queued."; }
    else mMessage = "Reading the groove from " + region->name + "...";
    updateReadout(); updateButtons(); repaint();
    return mGrooveBox != nullptr;
}

bool TimingEditorComponent::collectGrooveJob() {
    if (mGrooveBox == nullptr) return false;
    std::vector<double> clear;
    {
        std::lock_guard<std::mutex> lock(mGrooveBox->mutex);
        if (!mGrooveBox->finished) return false;
        if (!mGrooveBox->ok) mMessage = mGrooveBox->error;
        else if (!analysisStillCurrent(mGrooveBox->input, mProject, mUndoStack.getVersion()))
            mMessage = "The song or source changed while the groove was being read; read it again.";
        else for (const auto& t : mGrooveBox->analysis.transients) if (t.clear) clear.push_back(t.sourceSeconds);
    }
    mGrooveBox.reset();
    auto [track, region] = findRegion(mProject, mGrooveRegionId);
    if (region == nullptr || clear.empty()) {
        if (mMessage.empty()) mMessage = "No clear onsets were found in that track, so no groove was kept.";
        return true;
    }
    double step = 0.25;
    for (const auto& c : kGridChoices) if (c.id == mGridBox.getSelectedId()) step = c.beats;
    if (runTimingCommand(std::make_unique<CreateTimingGrooveCommand>(mGrooveRegionId, region->startBeat,
                                                                     region->startBeat + region->lengthBeats, step, clear))) {
        refreshGrooveChoices();
        mGridBox.setSelectedId(kGrooveItemBase + static_cast<int>(mProject.timingGrooves.size()) - 1, juce::dontSendNotification);
        mMessage = "Groove kept: " + mProject.timingGrooves.back().name + ". It is chosen in Quantize to; press Preview.";
    }
    return true;
}

/** The proposal as dashed markers where its moved anchors would sound, with a short line
    from where each sounds now -- so a person sees what Preview will change before keeping it. */
void TimingEditorComponent::paintProposal(juce::Graphics& g) const {
    if (!mProposal.isActive() || mProposal.anchors.size() != mMap.anchors.size()) return;
    const Finish& f = MetalLookAndFeel::activeFinish(*this);
    const float top = static_cast<float>(mWaveArea.getY() + kHandleStripHeight);
    const float dashes[] = {4.0f, 4.0f};
    for (size_t i = 1; i < mProposal.anchors.size(); ++i) {
        const double from = mMap.anchors[i].targetOffsetBeats, to = mProposal.anchors[i].targetOffsetBeats;
        if (std::abs(from - to) < 1e-9) continue;
        const float x0 = xForOffset(from), x1 = xForOffset(to);
        g.setColour(f.glow);
        g.drawDashedLine({x1, top, x1, static_cast<float>(mWaveArea.getBottom())}, dashes, 2, 2.0f);
        g.drawArrow({x0, top + 10.0f, x1, top + 10.0f}, 1.5f, 7.0f, 7.0f);
    }
}

} // namespace MusiqueBox
