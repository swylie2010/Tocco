/**
 * MainComponentRig.cpp
 * F70: MainComponent's side of the Guitar/Bass Rig window -- the sidebar button that opens it,
 * and turning each press in it into the same command the agent's tool runs.
 *
 * The window shows the RigEditorPanel MainComponent owns, so an agent's change (apply_rig,
 * set_rig_stage...) appears in it the next time the sidebar refreshes, exactly as a click does.
 * Kept in its own file so this responsibility can be read, and rebuilt, on its own.
 * Thread use: message thread.
 */
#include <ui/MainComponent.h>
#include <ui/Finish.h>
#include <state/GuitarRigs.h>

namespace MusiqueBox {

namespace {
constexpr const char* kStarterRig = "guitar_clean_sparkle";   // what a new guitar/bass track wears first
}

void MainComponent::setupRigWindow() {
    mRigButton.setVisible(false);
    addChildComponent(mRigButton);
    mRigButton.setTooltip("Amp, cabinet and pedals for a guitar or bass plugged into this track.");
    mRigButton.onClick = [this] { openRigWindow(); };
    mRigPanel->onChooseRig = [this](const std::string& key) {
        executeCommandWithGUIFeedback(std::make_unique<ApplyRigCommand>(mEngine, mActiveTrackId, key));
        refreshRigLater();
    };
    mRigPanel->onRigOn = [this](bool on) {
        executeCommandWithGUIFeedback(std::make_unique<SetRigBypassCommand>(mEngine, mActiveTrackId, !on));
        refreshRigLater();
    };
    mRigPanel->onStageOn = [this](const std::string& effectId, bool on) {
        executeCommandWithGUIFeedback(std::make_unique<SetInsertEffectParameterCommand>(mEngine, mActiveTrackId, effectId, "bypassed", on ? 0.0f : 1.0f));
        refreshRigLater();
    };
    mRigPanel->onMoveStage = [this](const std::string& effectId, int toSlot) {
        executeCommandWithGUIFeedback(std::make_unique<MoveInsertEffectCommand>(mEngine, mActiveTrackId, effectId, toSlot));
        refreshRigLater();
    };
    mRigPanel->onEditStage = [this](const std::string& effectId) { openPluginEditor(mActiveTrackId, effectId); };
    mRigPanel->onSave = [this] { askRigName(); };
}

/** The sidebar button names the rig before it is opened. */
static juce::String rigButtonText(const Track& track) {
    if (track.rigName.empty()) return "Guitar/Bass rig: none (clean DI)";
    return "Guitar/Bass rig: " + juce::String(track.rigName) + (track.rigBypassed ? "  (off)" : "");
}

/** Everything the rig window shows, as text: when it has not changed, showing it again is skipped.
    WHY: the sidebar refreshes on every timer tick. Rebuilding the stage boxes each time would
    read the rig files from disk ten times a second and could swallow a click between a press
    and its release. */
static std::string rigSignature(const Track& track, const AudioEngine& engine) {
    std::string sig = track.id + "|" + track.rigName + "|" + (track.rigBypassed ? "off" : "on") + "|"
                    + std::to_string(engine.getInputLatency() + engine.getOutputLatency()) + "|";
    for (const auto& fx : track.inserts) {
        sig += fx.id + "/" + fx.ownerRig + "/" + fx.rigStage + "/" + (fx.isBypassed ? "b" : "a");
        for (const auto& [k, v] : fx.parameters) sig += k + "=" + std::to_string(v) + ",";
        sig += ";";
    }
    return sig;
}

/** After a press in the window: refresh once the click has finished (the press may have come
    from a button the refresh is about to replace). */
void MainComponent::refreshRigLater() {
    mLastRigSignature.clear();
    juce::Component::SafePointer<MainComponent> safeThis(this);
    juce::MessageManager::callAsync([safeThis] {
        if (safeThis != nullptr) safeThis->showRig(findTrack(safeThis->mProject, safeThis->mActiveTrackId));
    });
}

void MainComponent::showRig(const Track* track) {
    const bool show = track != nullptr && track->type == TrackType::Audio;
    if (mRigButton.isVisible() != show) { mRigButton.setVisible(show); layoutWidgets(); }
    if (!show) { if (mRigWindow) mRigWindow->setVisible(false); mLastRigSignature.clear(); return; }
    auto sig = rigSignature(*track, mEngine);
    if (sig == mLastRigSignature) return;
    mLastRigSignature = std::move(sig);
    mRigButton.setButtonText(rigButtonText(*track));
    mRigPanel->show(*track, rigCatalogue(mProject), rigMonitoringDelay(mEngine, track->id).sentence);
    if (mRigWindow) {
        mRigWindow->setName("Guitar/Bass rig: " + juce::String(track->name.empty() ? track->id : track->name));
        mRigWindow->setSize(mRigPanel->preferredWidth(), RigEditorPanel::kPreferredHeight + 30);
    }
}

void MainComponent::openRigWindow() {
    const auto* track = findTrack(mProject, mActiveTrackId);
    if (track == nullptr || track->type != TrackType::Audio) return;
    if (!mRigWindow) {
        // Not modal: a player keeps playing, arms and records while it is open.
        juce::DialogWindow::LaunchOptions options;
        options.content.setNonOwned(mRigPanel.get());
        options.dialogTitle = "Guitar/Bass rig";
        options.dialogBackgroundColour = kArrangeBg;
        options.escapeKeyTriggersCloseButton = true;
        options.useNativeTitleBar = true;
        options.resizable = true;
        mRigWindow.reset(options.create());
    }
    mLastRigSignature.clear();   // opening always shows the newest rig list
    showRig(track);
    mRigPanel->setVisible(true);
    mRigWindow->setVisible(true);
    mRigWindow->toFront(true);
}

/** Save as my rig: ask for a name (asynchronously -- a modal loop would stop the transport). */
void MainComponent::askRigName() {
    auto* box = new juce::AlertWindow("Save as my rig", "Name your rig. It will be in the Rig menu on every song.", juce::MessageBoxIconType::NoIcon);
    const auto* track = findTrack(mProject, mActiveTrackId);
    box->addTextEditor("name", track && !track->rigName.empty() ? juce::String(track->rigName) + " (mine)" : "My rig");
    box->addButton("Save", 1, juce::KeyPress(juce::KeyPress::returnKey));
    box->addButton("Replace mine of that name", 2);   // the one way to overwrite: said out loud
    box->addButton("Cancel", 0, juce::KeyPress(juce::KeyPress::escapeKey));
    juce::Component::SafePointer<MainComponent> safeThis(this);
    box->enterModalState(true, juce::ModalCallbackFunction::create([safeThis, box](int result) {
        if (safeThis != nullptr && result > 0) safeThis->saveRigFromWindow(box->getTextEditorContents("name").toStdString(), result == 2);
    }), true);
}

void MainComponent::saveRigFromWindow(const std::string& name, bool overwrite) {
    const auto* track = findTrack(mProject, mActiveTrackId);
    if (track == nullptr) return;
    const auto saved = saveTrackRig(*track, mProject, name, overwrite);
    if (!saved.ok) { mStatusBar.setStatus(saved.error, MetalStatusBar::Severity::Warn); return; }
    executeCommandWithGUIFeedback(std::make_unique<RenameRigCommand>(mEngine, track->id, name));
    mStatusBar.setStatus(saved.message, MetalStatusBar::Severity::Ok);
    refreshRigLater();   // the rig menu now lists the new rig
}

/** Track > Add Guitar or Bass Track: a monitored audio track wearing a clean rig, rig window open. */
void MainComponent::addGuitarBassTrack() {
    std::string created;
    if (!executeCommandWithGUIFeedback(std::make_unique<AddGuitarBassTrackCommand>(mEngine, "Guitar", kStarterRig), &created)) return;
    setActiveTrack(created);
    openRigWindow();
}

} // namespace MusiqueBox
