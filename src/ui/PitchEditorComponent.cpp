#include <ui/PitchEditorComponent.h>
#include <state/CommandVocabulary.h>
#include <state/PitchTakeJobs.h>
#include <engine/JobQueue.h>
#include <engine/PitchRevision.h>
#include <engine/PitchInputLimits.h>
#include <juce_audio_formats/juce_audio_formats.h>

namespace MusiqueBox {

PitchEditorComponent::PitchEditorComponent(ProjectState& project, UndoStack& undoStack, std::function<void()> onCloseCallback)
    : mProject(project), mUndoStack(undoStack), mOnClose(onCloseCallback)
{
    addAndMakeVisible(mCloseButton);
    mCloseButton.onClick = [this] { if (mOnClose) mOnClose(); };

    addAndMakeVisible(mCorrectionStrengthSlider);
    mCorrectionStrengthSlider.setRange(0.0, 100.0, 1.0);
    mCorrectionStrengthSlider.setValue(80.0);
    mCorrectionStrengthSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 50, 20);
    mCorrectionStrengthSlider.addListener(this);

    addAndMakeVisible(mStrengthLabel);
    mStrengthLabel.setColour(juce::Label::textColourId, juce::Colours::white);

    mVibratoSlider.setVisible(false); // Expression is retained by note-wise shifts, not a flattening control.
    mVibratoSlider.setRange(0.0, 1.0, 0.05);
    mVibratoSlider.setValue(1.0);
    mVibratoSlider.setTextBoxStyle(juce::Slider::TextBoxRight, false, 50, 20);
    mVibratoSlider.addListener(this);

    mVibratoLabel.setVisible(false);
    mVibratoLabel.setColour(juce::Label::textColourId, juce::Colours::white);

    addAndMakeVisible(mQuantizeScaleButton);
    mQuantizeScaleButton.addListener(this);

    addAndMakeVisible(mOriginalButton);
    mOriginalButton.onClick = [this] { showOriginal(); };
    addAndMakeVisible(mCancelButton);
    mCancelButton.onClick = [this] {
        if (!mIsAnalyzing) { analyzePitchAsync(); return; }
        ++mAnalysisRevision; JobQueue::getSharedJobQueue().cancelJob(mAnalysisJob);
        mIsAnalyzing = false; mStatusText = "Analysis cancelled."; repaint();
    };
    addAndMakeVisible(mTranspose);
    for (int step = -2; step <= 2; ++step)
        mTranspose.addItem(step == 0 ? "Correct pitch" : juce::String(step) + " semitones", step + 3);
    mTranspose.setSelectedId(3);
    addAndMakeVisible(mCapability);
    mCapability.setText("Monophonic voice/instrument | strength 0 = bypass | formants not preserved", juce::dontSendNotification);
    addAndMakeVisible(mApplyButton);
    mApplyButton.addListener(this);
}

PitchEditorComponent::~PitchEditorComponent() {
    mLifetime.reset();
    JobQueue::getSharedJobQueue().cancelJob(mAnalysisJob);
    mCorrectionStrengthSlider.removeListener(this);
    mVibratoSlider.removeListener(this);
    mQuantizeScaleButton.removeListener(this);
    mApplyButton.removeListener(this);
}

void PitchEditorComponent::setRegion(const std::string& trackId, const std::string& regionId) {
    mTrackId = trackId;
    mRegionId = regionId;
    analyzePitchAsync();
}

void PitchEditorComponent::analyzePitchAsync() {
    const auto revision = ++mAnalysisRevision;
    JobQueue::getSharedJobQueue().cancelJob(mAnalysisJob);
    mProfile = {}; mIsAnalyzing = false; mSelectedNoteIndex = -1;
    auto [track, region] = findRegion(mProject, mRegionId);
    if (!region || region->fileReference.empty()) return;
    ++(*pitchRevision(mProject,mRegionId,region->activeTakeId));

    // R22 s1 rule 3: stored references are relative to the project folder, so
    // they become a file on disk through the one resolver and nowhere else.
    juce::File audioFile = resolveAssetPath(region->fileReference, mProject);
    if (!audioFile.existsAsFile()) return;
    for (const auto& take : region->takes) if (take.takeId == region->activeTakeId) {
        mSeenProfileJson = take.pitchProfileJson;
        const auto cached = juce::JSON::parse(juce::String(take.pitchProfileJson));
        if (static_cast<juce::int64>(cached.getProperty("analysis_source_modified_ms", -1)) == audioFile.getLastModificationTime().toMilliseconds()
            && static_cast<juce::int64>(cached.getProperty("analysis_source_size", -1)) == audioFile.getSize()) {
            mProfile = PitchProfile::fromVar(cached); mAnalyzedPath = audioFile.getFullPathName().toStdString();
            mAnalyzedModified = audioFile.getLastModificationTime().toMilliseconds(); mAnalyzedSize = audioFile.getSize();
            repaint(); return;
        }
    }

    // R20 s4: this method's name is true as of this change. It used to read the
    // whole file and run YIN inline, freezing the window for the length of the
    // analysis. It is now a job: progress is reported, it can be cancelled from
    // the job tray, and the result arrives back on the message thread.
    std::string filePath = audioFile.getFullPathName().toStdString();
    std::string regionId = mRegionId;
    std::string takeId = region->activeTakeId;
    std::string tuning = mProject.projectTuning;
    const auto session = currentSongSession();
    const auto modified = audioFile.getLastModificationTime().toMilliseconds();

    mIsAnalyzing = true;
    repaint();

    const std::weak_ptr<int> alive = mLifetime;
    auto* editor = this;

    mAnalysisJob = enqueuePitchAnalysis(mProject, regionId, takeId,
        [alive, editor, revision, regionId, takeId, session, modified, filePath](const Job& job) {
            juce::MessageManager::callAsync([alive, editor, revision, regionId, takeId, session, modified, filePath, job] {
                if (alive.expired() || editor->mAnalysisRevision != revision) return;
                auto [track, region] = findRegion(editor->mProject, regionId);
                if (!region || editor->mRegionId != regionId || region->activeTakeId != takeId
                    || currentSongSession() != session) {
                    editor->mIsAnalyzing = false; editor->mStatusText = "Pitch selection changed; analyze again.";
                    editor->repaint(); return;
                }
                const auto source = resolveAssetPath(region->fileReference, editor->mProject);
                if (source.getFullPathName().toStdString() != filePath || !source.existsAsFile()
                    || source.getLastModificationTime().toMilliseconds() != modified) {
                    editor->mIsAnalyzing = false; editor->mStatusText = "Pitch source changed; analyze again."; return;
                }
                editor->mIsAnalyzing = false;
                editor->mAnalyzedPath = filePath; editor->mAnalyzedModified = modified;
                editor->mAnalyzedSize = source.getSize();
                editor->mStatusText = job.error;
                if (job.status == JobStatus::Done && !job.resultRef.empty())
                    editor->mProfile = PitchProfile::fromJsonString(job.resultRef);
                editor->repaint();
            });
        }, mStatusText);
}

/** Select the original through the same take command used by the agent. */
void PitchEditorComponent::showOriginal() {
    auto [track, region] = findRegion(mProject, mRegionId);
    if (!region || region->takes.empty()) return;
    const auto original = originalTakeOf(*region, region->activeTakeId);
    mUndoStack.executeCommand(std::make_unique<SelectTakeCommand>(mRegionId, original), mProject);
    analyzePitchAsync();
}

void PitchEditorComponent::refreshFromProject() {
    auto [track, region] = findRegion(mProject, mRegionId);
    if (!region) return;
    for (const auto& take : region->takes) if (take.takeId == region->activeTakeId) {
        if (mIsAnalyzing || (mProfile.takeId == take.takeId && mSeenProfileJson == take.pitchProfileJson)) return;
        analyzePitchAsync(); // Cache admission and source identity have one owner.
        return;
    }
}

void PitchEditorComponent::sliderValueChanged(juce::Slider* /*slider*/) {
    repaint();
}

void PitchEditorComponent::buttonClicked(juce::Button* button) {
    if (button == &mQuantizeScaleButton) {
        quantizeToScale();
    } else if (button == &mApplyButton) {
        applyTuningAndCreateTake();
    }
}

void PitchEditorComponent::quantizeToScale() {
    mStatusText = quantizePitchProfileToKey(mProfile, mProject);
    repaint();
}

std::string PitchEditorComponent::applyTuningAndCreateTake() {
    // R20 s4: this used to write a WAV into the temp directory and then mutate
    // region->takes, region->activeTakeId and region->fileReference directly --
    // outside undo entirely, and a second implementation of what TuneTakeCommand
    // already does properly (on the job queue, into the project's audio folder).
    // It now stores the edited profile and runs that command.
    auto [track, region] = findRegion(mProject, mRegionId);
    if (!region) return "";

    std::string takeId = region->takes.empty() ? region->id + "_take_1" : region->activeTakeId;
    const auto source = resolveAssetPath(region->fileReference, mProject);
    if (source.getFullPathName().toStdString() != mAnalyzedPath || source.getSize() != mAnalyzedSize
        || source.getLastModificationTime().toMilliseconds() != mAnalyzedModified) {
        mStatusText = "Pitch source changed; analyze again before applying."; return "";
    }
    if (mIsAnalyzing || mProfile.takeId != takeId || mProfile.regionId != mRegionId) {
        mStatusText = "Analyze the selected take before applying pitch."; return "";
    }
    auto profile = mProfile;
    if (mSelectedNoteIndex >= 0 && mSelectedNoteIndex < static_cast<int>(profile.noteEvents.size())) {
        const auto selected = profile.noteEvents[static_cast<size_t>(mSelectedNoteIndex)];
        profile.noteEvents = {selected};
    }
    float strength = static_cast<float>(mCorrectionStrengthSlider.getValue());
    auto command = std::make_unique<TuneTakeCommand>(mRegionId, takeId, strength, TuneFrom::ThisTake);
    command->setEditedProfile(profile); command->setTranspose(mTranspose.getSelectedId() - 3);
    if (!mUndoStack.executeCommand(std::move(command), mProject)) {
        mStatusText = mUndoStack.getLastErrorMsg(); return "";
    }
    mStatusText = "Rendering " + mUndoStack.getLastResultMessage() + "; original preserved.";
    return mRegionId;
}

bool PitchEditorComponent::commitProfileEdit() {
    // Persist the on-screen profile onto the take as one undoable step. False
    // means there was nothing to write it to.
    auto [track, region] = findRegion(mProject, mRegionId);
    if (!region || region->activeTakeId.empty()) return false;

    auto saved = mProfile.toVar();
    saved.getDynamicObject()->setProperty("analysis_source_modified_ms", static_cast<juce::int64>(mAnalyzedModified));
    saved.getDynamicObject()->setProperty("analysis_source_size", static_cast<juce::int64>(mAnalyzedSize));
    std::string json = juce::JSON::toString(saved, false).toStdString();
    for (const auto& t : region->takes) {
        // Nothing changed: do not push an undo step a person would then have to
        // press Ctrl+Z through for no reason.
        if (t.takeId == region->activeTakeId && t.pitchProfileJson == json) return true;
    }

    const bool committed = mUndoStack.executeCommand(
        std::make_unique<SetTakePitchProfileCommand>(mRegionId, region->activeTakeId, json), mProject);
    if (committed) for (const auto& take : region->takes)
        if (take.takeId == region->activeTakeId) mSeenProfileJson = take.pitchProfileJson;
    return committed;
}

int PitchEditorComponent::findClickedNoteIndex(const juce::Point<float>& pos) const {
    if (mProfile.noteEvents.empty()) return -1;
    auto area = getLocalBounds().reduced(10);
    area.removeFromTop(100);
    area.removeFromBottom(26);
    float width = static_cast<float>(area.getWidth());
    float height = static_cast<float>(area.getHeight());
    
    double totalDuration = mProfile.frames.empty() ? 4.0 : mProfile.frames.back().timeSec;
    if (totalDuration <= 0.0) totalDuration = 4.0;

    for (size_t i = 0; i < mProfile.noteEvents.size(); ++i) {
        const auto& evt = mProfile.noteEvents[i];
        float x1 = area.getX() + static_cast<float>((evt.startSec / totalDuration) * width);
        float x2 = area.getX() + static_cast<float>(((evt.startSec + evt.durationSec) / totalDuration) * width);
        float y = area.getY() + height * (1.0f - (evt.targetPitch - 48.0f) / 36.0f);
        juce::Rectangle<float> noteRect(x1, y - 10.0f, std::max(10.0f, x2 - x1), 20.0f);
        if (noteRect.contains(pos)) return static_cast<int>(i);
    }
    return -1;
}

void PitchEditorComponent::mouseDown(const juce::MouseEvent& event) {
    int idx = findClickedNoteIndex(event.position);
    setSelectedNoteIndex(idx);
    if (idx >= 0) {
        mIsDraggingNote = true;
        mDragStartPos = event.position;
        mDragStartPitch = mProfile.noteEvents[idx].targetPitch;
    }
}

void PitchEditorComponent::mouseDrag(const juce::MouseEvent& event) {
    if (!mIsDraggingNote || mSelectedNoteIndex < 0 || mSelectedNoteIndex >= static_cast<int>(mProfile.noteEvents.size())) return;
    float deltaY = event.position.y - mDragStartPos.y;
    int semitoneShift = static_cast<int>(std::round(-deltaY / 15.0f));
    int newPitch = juce::jlimit(21, 108, mDragStartPitch + semitoneShift);

    auto& evt = mProfile.noteEvents[mSelectedNoteIndex];
    evt.targetPitch = newPitch;
    evt.targetF0Hz = midiToFreq(newPitch);
    repaint();
}

void PitchEditorComponent::mouseUp(const juce::MouseEvent& /*event*/) {
    if (mIsDraggingNote) {
        // R20 s4: the gesture is accumulated during the drag and committed once
        // here, so dragging a note two semitones is one Ctrl+Z, not thirty.
        commitProfileEdit();
    }
    mIsDraggingNote = false;
}

void PitchEditorComponent::paint(juce::Graphics& g) {
    g.fillAll(juce::Colour(0xff12131c));
    mCancelButton.setButtonText(mIsAnalyzing ? "Cancel analysis" : "Analyze");
    drawWaveformAndPitch(g);
    g.setColour(juce::Colours::white);
    double confidence = 0; size_t voiced = 0;
    for (const auto& frame : mProfile.frames) if (frame.f0Hz > 0) { confidence += frame.confidence; ++voiced; }
    const auto target = juce::String("Target: ") + mProject.projectTuning + " / " + mProject.keyRoot + " " + mProject.keyScale;
    g.drawText(target + "   Detection confidence: " + juce::String(voiced ? 100 * confidence / voiced : 0, 0) + "% (voiced frames)",
        10, 72, getWidth() - 20, 22, juce::Justification::centredLeft);
    g.drawText(juce::String(mStatusText), 10, getHeight()-24, getWidth()-20, 20, juce::Justification::centredLeft);
}

void PitchEditorComponent::drawWaveformAndPitch(juce::Graphics& g) {
    auto area = getLocalBounds().reduced(10);
    area.removeFromTop(100);
    area.removeFromBottom(26);
    g.setColour(juce::Colour(0xff1e202d));
    g.fillRect(area);
    g.setColour(juce::Colours::darkgrey);
    g.drawRect(area);

    if (mProfile.noteEvents.empty()) {
        g.setColour(juce::Colours::grey);
        g.drawText("No pitch data analyzed. Select an audio region to analyze.", area, juce::Justification::centred);
        return;
    }

    float width = static_cast<float>(area.getWidth());
    float height = static_cast<float>(area.getHeight());
    double totalDuration = mProfile.frames.empty() ? 4.0 : mProfile.frames.back().timeSec;
    if (totalDuration <= 0.0) totalDuration = 4.0;

    // Draw detected note blocks
    for (size_t i = 0; i < mProfile.noteEvents.size(); ++i) {
        const auto& evt = mProfile.noteEvents[i];
        float x1 = area.getX() + static_cast<float>((evt.startSec / totalDuration) * width);
        float x2 = area.getX() + static_cast<float>(((evt.startSec + evt.durationSec) / totalDuration) * width);
        float y = area.getY() + height * (1.0f - (evt.targetPitch - 48.0f) / 36.0f);
        juce::Rectangle<float> rect(x1, y - 10.0f, std::max(10.0f, x2 - x1), 20.0f);

        bool isSel = (static_cast<int>(i) == mSelectedNoteIndex);
        g.setColour(isSel ? juce::Colours::dodgerblue : juce::Colour(0xff3b5998));
        g.fillRect(rect);
        g.setColour(juce::Colours::white);
        g.drawRect(rect, isSel ? 2.0f : 1.0f);
        g.drawText(juce::String(evt.targetPitch), rect, juce::Justification::centred);
    }
}

void PitchEditorComponent::resized() {
    auto bounds = getLocalBounds();
    auto topBar = bounds.removeFromTop(38).reduced(4);

    auto second = bounds.removeFromTop(28).reduced(4);
    mOriginalButton.setBounds(second.removeFromLeft(75));
    mCancelButton.setBounds(second.removeFromLeft(115));
    mTranspose.setBounds(second.removeFromLeft(135));
    mCapability.setBounds(second);
    mCloseButton.setBounds(topBar.removeFromRight(80));
    topBar.removeFromRight(10);
    mApplyButton.setBounds(topBar.removeFromRight(100));
    topBar.removeFromRight(10);
    mQuantizeScaleButton.setBounds(topBar.removeFromRight(130));

    topBar.removeFromLeft(10);
    mStrengthLabel.setBounds(topBar.removeFromLeft(60));
    mCorrectionStrengthSlider.setBounds(topBar.removeFromLeft(100));
    
    topBar.removeFromLeft(10);
    mVibratoLabel.setBounds(topBar.removeFromLeft(50));
    mVibratoSlider.setBounds(topBar.removeFromLeft(100));
}

} // namespace MusiqueBox
