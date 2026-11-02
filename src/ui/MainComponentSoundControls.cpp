/**
 * MainComponentSoundControls.cpp
 * F67: MainComponent's side of the Sound Controls block -- turning what the hand did into
 * the same commands the agent tools run, and keeping the engine hearing a drag in progress.
 *
 * A drag never edits the song (PatchControlGesture previews on a copy); letting go runs one
 * command; Escape or a changed instrument cancels and the engine hears the real song again.
 * Kept in its own file so this responsibility can be read, and rebuilt, on its own.
 * Thread use: message thread.
 */
#include <ui/MainComponent.h>
#include <ui/Finish.h>

namespace MusiqueBox {

namespace {
double nowMs() { return juce::Time::getMillisecondCounterHiRes(); }
constexpr double kPreviewEveryMs = 30.0;   // ~30 engine syncs a second while dragging, no more
}

void MainComponent::setupSoundControls() {
    mSoundControlsButton.setVisible(false);
    addChildComponent(mSoundControlsButton);
    mSoundControlsButton.setTooltip("Play with this instrument's sound (tone, room, drive...) and turn on the arpeggiator.");
    mSoundControlsButton.onClick = [this] { openSoundControlsWindow(); };
    mSoundControls.onEscape = [this] { return cancelControlGesture(); };
    mSoundControls.onGrab = [this](const std::string& controlId) { grabControl(controlId); };
    mSoundControls.onMove = [this](const std::string&, float x, float y) { previewControlGesture(x, y); };
    mSoundControls.onLetGo = [this](const std::string&, float x, float y) { letGoOfControl(x, y); };
    mSoundControls.onSwitch = [this](const std::string& controlId, bool on) {
        executeCommandWithGUIFeedback(std::make_unique<SetPatchControlCommand>(&mEngine, mActiveTrackId, controlId, on ? 1.0f : 0.0f));
        showSoundControls(findTrack(mProject, mActiveTrackId));
    };
    mSoundControls.onArpeggiator = [this](const ArpeggiatorChange& change) {
        executeCommandWithGUIFeedback(std::make_unique<SetArpeggiatorCommand>(&mEngine, mActiveTrackId, change));
        showSoundControls(findTrack(mProject, mActiveTrackId));
    };
    mSoundControls.onCapture = [this] {
        const auto* track = findTrack(mProject, mActiveTrackId);
        const auto* region = track ? drummerTargetRegion(*track) : nullptr;
        if (region != nullptr) executeCommandWithGUIFeedback(std::make_unique<CaptureArpeggioCommand>(&mEngine, region->id));
        showSoundControls(findTrack(mProject, mActiveTrackId));
        repaint();
    };
}

/** The sidebar button says what is inside before it is opened: how many controls, arp on/off. */
static juce::String soundControlsButtonText(const Track& track) {
    const auto n = track.patchControls.controls.size();
    return juce::String("Sound controls") + (n ? " (" + juce::String(static_cast<int>(n)) + ")" : "")
         + (track.arpeggiator.enabled ? "  |  Arp ON" : "  |  Arpeggiator");
}

void MainComponent::showSoundControls(const Track* track) {
    const bool show = track != nullptr && track->type == TrackType::Midi;
    if (mSoundControlsButton.isVisible() != show) { mSoundControlsButton.setVisible(show); layoutWidgets(); }
    if (!show) { if (mSoundControlsWindow) mSoundControlsWindow->setVisible(false); return; }
    mSoundControlsButton.setButtonText(soundControlsButtonText(*track));
    mSoundControls.show(*track, drummerTargetRegion(*track));   // the selected (or only) region
    if (mSoundControlsWindow) {
        mSoundControlsWindow->setName("Sound controls: " + juce::String(track->name.empty() ? track->id : track->name));
        mSoundControlsWindow->setSize(320, mSoundControls.preferredHeight() + 30);
    }
}

void MainComponent::openSoundControlsWindow() {
    const auto* track = findTrack(mProject, mActiveTrackId);
    if (track == nullptr || track->type != TrackType::Midi) return;
    if (!mSoundControlsWindow) {
        // Not modal: you keep playing keys and pressing Play while it is open. The window shows
        // the block MainComponent owns, so the agent's changes appear in it too.
        mSoundControls.setSize(300, mSoundControls.preferredHeight());
        juce::DialogWindow::LaunchOptions options;
        options.content.setNonOwned(&mSoundControls);
        options.dialogTitle = "Sound controls";
        options.dialogBackgroundColour = kArrangeBg;
        options.escapeKeyTriggersCloseButton = false;   // Escape cancels a drag instead
        options.useNativeTitleBar = true;
        options.resizable = true;
        mSoundControlsWindow.reset(options.create());
    }
    showSoundControls(track);
    mSoundControls.setVisible(true);
    mSoundControlsWindow->setVisible(true);
    mSoundControlsWindow->toFront(true);
}

void MainComponent::grabControl(const std::string& controlId) {
    const auto* track = findTrack(mProject, mActiveTrackId);
    if (track == nullptr) return;
    // Recording motion = the song is playing and the track is set to write automation (Touch/Latch/Write).
    const bool recording = mEngine.isPlaying() && track->automationMode != TrackAutomationMode::Read;
    const auto why = mControlGesture.begin(mProject, track->id, controlId, recording, mEngine.getPlayheadBeats(), nowMs());
    if (!why.empty()) mStatusBar.setStatus(why, MetalStatusBar::Severity::Warn);
    else if (recording) mStatusBar.setStatus("Recording this control's movement", MetalStatusBar::Severity::Ok);
    mLastGesturePreviewMs = 0.0;
}

void MainComponent::previewControlGesture(std::optional<float> x, std::optional<float> y) {
    if (!mControlGesture.active()) return;
    const double now = nowMs();
    const auto* preview = mControlGesture.move(mProject, x, y, mEngine.getPlayheadBeats(), now);
    if (preview == nullptr) { cancelControlGesture(); return; }
    mSoundControls.showHeard(mControlGesture.controlId(), mControlGesture.heardX(), mControlGesture.heardY());
    if (now - mLastGesturePreviewMs < kPreviewEveryMs) return;   // the timer will catch up
    mLastGesturePreviewMs = now;
    syncEngineTracks(*preview, mEngine);   // the engine hears the drag; the song is unchanged
}

void MainComponent::letGoOfControl(float x, float y) {
    if (!mControlGesture.active()) return;
    previewControlGesture(x, y);
    std::string why;
    auto command = mControlGesture.end(mProject, &mEngine, mEngine.getPlayheadBeats(), why);
    if (command) executeCommandWithGUIFeedback(std::move(command));
    else { syncEngineTracks(mProject, mEngine); mStatusBar.setStatus(why, MetalStatusBar::Severity::Warn); }
    showSoundControls(findTrack(mProject, mActiveTrackId));
}

bool MainComponent::cancelControlGesture() {
    if (!mControlGesture.active() && mControlGesture.staleReason().empty()) return false;
    const std::string why = mControlGesture.staleReason();
    mControlGesture.cancel();
    syncEngineTracks(mProject, mEngine);   // back to what the song really says
    mStatusBar.setStatus(why.empty() ? "Control move cancelled; nothing was changed." : why, MetalStatusBar::Severity::Ok);
    showSoundControls(findTrack(mProject, mActiveTrackId));
    return true;
}

/** Called from the window timer: lets the glide finish after the hand stops moving. */
void MainComponent::tickControlGesture() {
    if (mControlGesture.active()) previewControlGesture(std::nullopt, std::nullopt);
}

} // namespace MusiqueBox
