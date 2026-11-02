/**
 * MainComponentMixGestures.cpp -- F68 s2: what a fader or pan drag does.
 * =============================================================================
 * TWO KINDS OF DRAG, decided when the mouse goes down:
 *
 *  1. A RECORDING GESTURE -- the track is in Touch or Latch and the song is
 *     playing. The control's live value is handed to the engine as an override
 *     (so you hear your hand, not the lane), the motion is sampled against the
 *     playhead, and the pass is committed as ONE WriteAutomationGestureCommand:
 *     Touch when you let go, Latch when you press Stop (or the cycle jumps back).
 *     The track's static fader value is not touched, so a gesture is exactly one
 *     Undo -- before F68 it was two (the gesture, then a "Set Volume").
 *
 *  2. A PLAIN MOVE of the static value -- every other case. You hear it while you
 *     drag (the song is previewed, the static value restored, then ONE command on
 *     release). If an automation lane drives this control, the lane still wins
 *     on playback, and the status line says so instead of leaving a fader that
 *     seems to do nothing.
 *
 * The fader the screen shows during playback is the lane's value from the SAME
 * resolver the engine plays (showAutomatedStripValues).
 */
#include <ui/MainComponent.h>
#include <state/CommandVocabulary.h>

#include <state/AutomationResolver.h>
#include <engine/FreezeCompare.h>
#include <engine/PreviewSources.h>

namespace MusiqueBox {

namespace {

const AutomationLane* drivingLane(const Track& track, const std::string& parameterId) {
    for (const auto& lane : track.automationLanes)
        if (lane.parameterId == parameterId && !lane.points.empty()) return &lane;
    return nullptr;
}

void setStatic(Track& track, const std::string& parameterId, float value) {
    if (parameterId == "pan") track.pan = value; else track.volumeDb = value;
}

std::unique_ptr<Command> staticCommand(const std::string& id, const std::string& parameterId, float value) {
    if (parameterId == "pan") return std::make_unique<SetPanCommand>(id, value);
    return std::make_unique<SetVolumeCommand>(id, value);
}

} // namespace

void MainComponent::beginStripDrag(const std::string& id, const std::string& parameterId, float value) {
    mActiveHeaderConsoleDragTrackId = id;
    mActiveHeaderConsoleDragParam = parameterId;
    mActiveHeaderConsoleDragStartValue = value;
    mIsDraggingHeaderConsoleFader = true;
    const auto* track = findTrack(mProject, id);
    if (track == nullptr || !mEngine.isPlaying() || track->automationMode == TrackAutomationMode::Read) return;
    if (mActiveGesture.active) finishStripGesture();   // one pass at a time
    const double beat = mEngine.getPlayheadBeats();
    mActiveGesture = {};
    mActiveGesture.active = true;
    mActiveGesture.trackId = id;
    mActiveGesture.parameterId = parameterId;
    mActiveGesture.mode = track->automationMode;
    mActiveGesture.isGrabbed = true;
    mActiveGesture.rawPoints.push_back({"", beat, value});
    mActiveGesture.lastSampledBeat = beat;
    mActiveGesture.lastSampledValue = value;
    mEngine.setLiveFaderOverride(id, parameterId, value);
}

bool MainComponent::gestureOwns(const std::string& id, const std::string& parameterId) const {
    return mActiveGesture.active && mActiveGesture.trackId == id && mActiveGesture.parameterId == parameterId;
}

void MainComponent::sampleGesture(double beat, float value) {
    mActiveGesture.lastSampledValue = value;
    if (beat > mActiveGesture.lastSampledBeat + 1e-4) {
        mActiveGesture.rawPoints.push_back({"", beat, value});
        mActiveGesture.lastSampledBeat = beat;
    }
}

void MainComponent::moveStripControl(const std::string& id, const std::string& parameterId, float value) {
    if (gestureOwns(id, parameterId)) {
        sampleGesture(mEngine.getPlayheadBeats(), value);
        mEngine.setLiveFaderOverride(id, parameterId, value);
        return;
    }
    const bool dragging = mIsDraggingHeaderConsoleFader && mActiveHeaderConsoleDragTrackId == id
                       && mActiveHeaderConsoleDragParam == parameterId;
    if (!dragging) {   // a click, the wheel or the keyboard: one step, one command
        mUndoStack.executeCommand(staticCommand(id, parameterId, value), mProject);
        return;
    }
    if (auto* t = findTrack(mProject, id)) {   // preview the move; the command comes on release
        setStatic(*t, parameterId, value);
        syncEngineTracks(mProject, mEngine);
    }
}

void MainComponent::endStripDrag(const std::string& id, const std::string& parameterId, float value) {
    const bool recorded = gestureOwns(id, parameterId);
    if (recorded) {
        mActiveGesture.isGrabbed = false;
        sampleGesture(mEngine.getPlayheadBeats(), value);
        if (mActiveGesture.mode == TrackAutomationMode::Touch) finishStripGesture();
        else mActiveGesture.latchHolding = true;   // Latch keeps writing this value until Stop
    }
    if (!mIsDraggingHeaderConsoleFader || mActiveHeaderConsoleDragTrackId != id) return;
    mIsDraggingHeaderConsoleFader = false;
    auto* t = findTrack(mProject, id);
    if (t == nullptr) return;
    setStatic(*t, parameterId, mActiveHeaderConsoleDragStartValue);   // so Undo sees the true old value
    if (recorded) { syncEngineTracks(mProject, mEngine); return; }   // the gesture was the edit
    mUndoStack.executeCommand(staticCommand(id, parameterId, value), mProject);
    if (drivingLane(*t, parameterId) != nullptr) noteLaneOverridesStatic(*t, parameterId);
}

void MainComponent::noteLaneOverridesStatic(const Track& track, const std::string& parameterId) {
    const juce::String what = parameterId == "pan" ? "Pan" : "Volume";
    mStatusBar.setStatus(what + " on '" + juce::String(track.name) + "' follows its automation lane, so this setting "
                         "is not what plays. To record a new pass, set the strip to Touch or Latch and move it while "
                         "the song plays; or edit the lane in Automation mode.", MetalStatusBar::Severity::Warn);
}

void MainComponent::tickStripGesture(double beat) {
    if (!mActiveGesture.active) return;
    if (beat + 0.01 < mActiveGesture.lastSampledBeat) {   // the cycle jumped back: this pass is over
        finishStripGesture();
        return;
    }
    // Holding still is still a value: sample it, so the lane holds instead of ramping.
    if (mActiveGesture.isGrabbed || mActiveGesture.latchHolding) sampleGesture(beat, mActiveGesture.lastSampledValue);
}

void MainComponent::finishStripGesture() {
    if (!mActiveGesture.active) return;
    const auto gesture = mActiveGesture;
    mActiveGesture = {};
    mEngine.clearLiveFaderOverrides();
    if (gesture.rawPoints.size() >= 2)
        executeCommandWithGUIFeedback(std::make_unique<WriteAutomationGestureCommand>(
            gesture.trackId, gesture.parameterId, gesture.rawPoints));
    syncEngineTracks(mProject, mEngine);
}

void MainComponent::showAutomatedStripValues(double beat) {
    if (mMixerPanel == nullptr) return;
    for (const auto& track : mProject.tracks) {
        const bool held = mIsDraggingHeaderConsoleFader && mActiveHeaderConsoleDragTrackId == track.id;
        if (held || (mActiveGesture.active && mActiveGesture.trackId == track.id)) continue;
        if (const auto* lane = drivingLane(track, "volume"))
            mMixerPanel->console().setVolumeQuietly(track.id, automation::valueAt(lane->points, beat, track.volumeDb));
        if (const auto* lane = drivingLane(track, "pan"))
            mMixerPanel->console().setPanQuietly(track.id, automation::valueAt(lane->points, beat, track.pan));
    }
}

/**
 * F68 s3: "does the frozen track still sound the same?" -- from the header's right-click
 * menu on a frozen track. Renders 8 bars both ways on the job queue, then plays the chosen
 * one through PreviewOwner and puts the measured difference on the status line.
 */
void MainComponent::runFreezeComparison(const std::string& trackId, bool playLive) {
    const ProjectState song = mProject;
    const double start = std::floor(std::max(0.0, mEngine.getPlayheadBeats()));
    auto result = std::make_shared<FreezeComparison>();
    std::weak_ptr<int> alive = mAliveToken;
    MainComponent* component = this;
    const auto* track = findTrack(mProject, trackId);
    const std::string name = track ? track->name : trackId;
    getJobQueue().enqueue("freeze_compare", "Compare live and frozen", 5,
        [song, trackId, start, result](std::function<bool()>, std::function<void(float)>, std::string& error, std::string&) {
            *result = compareFreeze(song, trackId, start);
            if (!result->ok) error = result->error;
            return result->ok;
        },
        [alive, component, result, playLive, name](const Job&) {
            if (alive.expired()) return;
            component->mStatusBar.setStatus(juce::String(freezeComparisonSentence(*result, name)),
                result->ok ? MetalStatusBar::Severity::Ok : MetalStatusBar::Severity::Warn);
            if (!result->ok) return;
            std::string why;
            auto token = component->mEngine.previews().claim(PreviewKind::Comparison, playLive ? "Live" : "Frozen",
                std::make_shared<SharedBufferSource>(playLive ? result->live : result->frozen), {}, &why);
            if (!token.valid()) component->flashWarning(why);
        });
    mStatusBar.setStatus("Rendering 8 bars of '" + juce::String(name) + "' live and frozen...", MetalStatusBar::Severity::Ok);
}

} // namespace MusiqueBox
