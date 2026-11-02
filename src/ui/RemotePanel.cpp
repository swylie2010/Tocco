/*
==============================================================================
    RemotePanel.cpp -- F79 (Away from the Desk): desktop pairing, session
    revocation, scratch destination preview/audition/import, and archive
    handoff reconciliation UI.
==============================================================================
*/
#include <ui/RemotePanel.h>
#include <agent/SongSwitch.h>

#include <sstream>

namespace MusiqueBox {

RemotePanel::RemotePanel(ProjectState& project,
                         AudioEngine& engine,
                         UndoStack& undoStack,
                         ExecuteFn executeCommand,
                         RemoteService& service)
    : mProject(project),
      mEngine(engine),
      mUndoStack(undoStack),
      mExecute(std::move(executeCommand)),
      mService(service),
      mSeenSongId(project.projectId),
      mSeenSongSession(currentSongSession()) {
    mService.bindContext(&mProject, &mEngine, &mUndoStack);

    for (auto* c : std::vector<juce::Component*>{
             &mEnableToggle, &mBindAddressBox, &mPortBox, &mStartEndpointButton,
             &mGenerateInviteButton, &mPendingSessionsCombo, &mConfirmPairButton,
             &mRejectPairButton, &mActiveSessionsCombo, &mRevokeSessionButton,
             &mRevokeAllButton, &mScratchCapturesCombo, &mDestinationTrackCombo,
             &mStartBeatBox, &mAppendNotesToggle, &mPreviewScratchButton,
             &mAuditionScratchButton, &mStopAuditionButton, &mImportScratchButton,
             &mArchiveHandoffsCombo, &mArchiveDestFolderBox, &mReconcileKeepBothButton,
             &mDetailsBox, &mStatusLabel}) {
        addAndMakeVisible(c);
    }

    mBindAddressBox.setText("127.0.0.1", juce::dontSendNotification);
    mBindAddressBox.setTitle("Endpoint bind address");
    mPortBox.setText("0", juce::dontSendNotification);
    mPortBox.setTitle("Endpoint port (0 = auto)");
    mStartBeatBox.setText("0", juce::dontSendNotification);
    mStartBeatBox.setTitle("Scratch import start beat");
    mAppendNotesToggle.setToggleState(true, juce::dontSendNotification);
    mArchiveDestFolderBox.setText(
        mService.storageDirectory().getChildFile("reconciled_archives").getFullPathName(),
        juce::dontSendNotification);
    mArchiveDestFolderBox.setTitle("Archive reconciliation destination folder");

    mDetailsBox.setMultiLine(true);
    mDetailsBox.setReadOnly(true);
    mDetailsBox.setTitle("Remote status, pairing invitations, and scratch/archive preview");

    mEnableToggle.setToggleState(mService.isEnabled(), juce::dontSendNotification);
    mEnableToggle.onClick = [this] { toggleRemoteEnabled(); };
    mStartEndpointButton.onClick = [this] { startOrRestartEndpoint(); };
    mGenerateInviteButton.onClick = [this] { generateInvitation(); };
    mConfirmPairButton.onClick = [this] { confirmSelectedSession(true); };
    mRejectPairButton.onClick = [this] { confirmSelectedSession(false); };
    mRevokeSessionButton.onClick = [this] { revokeSelectedSession(); };
    mRevokeAllButton.onClick = [this] { revokeAllSessions(); };

    mScratchCapturesCombo.onChange = [this] { previewSelectedScratch(); };
    mDestinationTrackCombo.onChange = [this] { previewSelectedScratch(); };
    mPreviewScratchButton.onClick = [this] { previewSelectedScratch(); };
    mAuditionScratchButton.onClick = [this] { auditionSelectedScratch(); };
    mStopAuditionButton.onClick = [this] { stopScratchAudition(); };
    mImportScratchButton.onClick = [this] { importSelectedScratch(); };
    mReconcileKeepBothButton.onClick = [this] { reconcileSelectedArchive("keep_both"); };

    refreshFromService();
    startTimerHz(5);
    setSize(860, 760);
}

RemotePanel::~RemotePanel() {
    mAliveToken.reset();
    stopTimer();
}

void RemotePanel::timerCallback() {
    if (mProject.projectId != mSeenSongId || currentSongSession() != mSeenSongSession) {
        ++mGeneration;
        mSeenSongId = mProject.projectId;
        mSeenSongSession = currentSongSession();
        mService.reconcileSongContext(mProject, mEngine);
        refreshFromService();
        mStatusLabel.setText("Song switched; remote performance state reconciled.", juce::dontSendNotification);
    }
}

void RemotePanel::toggleRemoteEnabled() {
    const bool wantEnabled = mEnableToggle.getToggleState();
    mService.setEnabled(wantEnabled, &mProject, &mEngine);
    mStatusLabel.setText(
        wantEnabled
            ? "Remote control enabled. Generate a single-use invitation to pair a phone or tablet."
            : "Remote control disabled; active sessions disconnected and held notes released.",
        juce::dontSendNotification);
    refreshFromService();
}

void RemotePanel::startOrRestartEndpoint() {
    if (!mService.isEnabled()) {
        mStatusLabel.setText("Refusal: Enable Remote Control before starting the network endpoint.",
                             juce::dontSendNotification);
        return;
    }
    int port = 0;
    std::string portErr;
    if (!parseStrictInt(mPortBox.getText().toStdString(), 0, 65535, "Endpoint port", port, portErr)) {
        mStatusLabel.setText("Refusal: " + juce::String(portErr), juce::dontSendNotification);
        return;
    }
    const std::string bindAddr = mBindAddressBox.getText().trim().toStdString();
    std::string startErr;
    if (!mService.startEndpoint(port, bindAddr.empty() ? "127.0.0.1" : bindAddr, &startErr)) {
        mStatusLabel.setText(juce::String(startErr), juce::dontSendNotification);
        return;
    }
    juce::String where;
    for (const auto& url : mService.endpointUrls())
        where << (where.isEmpty() ? "" : "  or  ") << juce::String(url);
    mStatusLabel.setText("Companion endpoint listening. On the phone or tablet, open: " + where,
                         juce::dontSendNotification);
    refreshFromService();
}

void RemotePanel::generateInvitation() {
    const juce::var res = mService.createInvitation("Phone/Tablet Companion");
    if (res["status"].toString() != "ok") {
        mStatusLabel.setText(res["reason"].toString(), juce::dontSendNotification);
        return;
    }
    mStatusLabel.setText("Invitation created: code " + res["pairing_code"].toString()
                         + " (ID " + res["invitation_id"].toString() + ", single-use, 5 min TTL).",
                         juce::dontSendNotification);
    refreshFromService();
}

void RemotePanel::confirmSelectedSession(bool accept) {
    const int idx = mPendingSessionsCombo.getSelectedItemIndex();
    if (idx < 0 || static_cast<size_t>(idx) >= mPendingSessionIds.size()) {
        mStatusLabel.setText("Refusal: Select a pending pairing request first.", juce::dontSendNotification);
        return;
    }
    const juce::var res = mService.confirmPairing(mPendingSessionIds[static_cast<size_t>(idx)], accept);
    mStatusLabel.setText(res["reason"].toString(), juce::dontSendNotification);
    refreshFromService();
}

void RemotePanel::revokeSelectedSession() {
    const int idx = mActiveSessionsCombo.getSelectedItemIndex();
    if (idx < 0 || static_cast<size_t>(idx) >= mAllSessionIds.size()) {
        mStatusLabel.setText("Refusal: Select a session to revoke first.", juce::dontSendNotification);
        return;
    }
    const juce::var res = mService.revokeSession(mAllSessionIds[static_cast<size_t>(idx)], &mProject, &mEngine);
    mStatusLabel.setText(res["reason"].toString(), juce::dontSendNotification);
    refreshFromService();
}

void RemotePanel::revokeAllSessions() {
    const juce::var res = mService.revokeAllSessions(&mProject, &mEngine);
    mStatusLabel.setText(res["reason"].toString(), juce::dontSendNotification);
    refreshFromService();
}

void RemotePanel::previewSelectedScratch() {
    double startBeat = 0.0;
    std::string beatErr;
    if (!parseStrictDouble(mStartBeatBox.getText().toStdString(), 0.0, 100000.0,
                           "Scratch start beat", startBeat, beatErr)) {
        mStatusLabel.setText("Refusal: " + juce::String(beatErr), juce::dontSendNotification);
        return;
    }
    const int capIdx = mScratchCapturesCombo.getSelectedItemIndex();
    if (capIdx < 0 || static_cast<size_t>(capIdx) >= mScratchIds.size()) {
        return;
    }
    const int trkIdx = mDestinationTrackCombo.getSelectedItemIndex();
    const std::string targetTrackId = (trkIdx >= 0 && static_cast<size_t>(trkIdx) < mTrackTargetIds.size())
        ? mTrackTargetIds[static_cast<size_t>(trkIdx)]
        : "new";

    const auto preview = mService.previewScratchDestination(
        mProject, mScratchIds[static_cast<size_t>(capIdx)], targetTrackId,
        startBeat, mAppendNotesToggle.getToggleState());
    if (!preview.valid) {
        mStatusLabel.setText(juce::String(preview.refusalReason), juce::dontSendNotification);
        return;
    }
    mStatusLabel.setText(juce::String(preview.summarySentence), juce::dontSendNotification);
}

void RemotePanel::auditionSelectedScratch() {
    const int capIdx = mScratchCapturesCombo.getSelectedItemIndex();
    if (capIdx < 0 || static_cast<size_t>(capIdx) >= mScratchIds.size()) {
        mStatusLabel.setText("Refusal: Select a staged scratch capture to audition.", juce::dontSendNotification);
        return;
    }
    std::string err;
    if (!mService.auditionScratchCapture(mScratchIds[static_cast<size_t>(capIdx)], mEngine.previews(), err)) {
        mStatusLabel.setText(juce::String(err), juce::dontSendNotification);
        return;
    }
    mStatusLabel.setText("Auditioning scratch idea via PreviewOwner (song remains untouched).",
                         juce::dontSendNotification);
}

void RemotePanel::stopScratchAudition() {
    mEngine.previews().stopAll();
    mStatusLabel.setText("Scratch audition stopped.", juce::dontSendNotification);
}

void RemotePanel::importSelectedScratch() {
    const int capIdx = mScratchCapturesCombo.getSelectedItemIndex();
    if (capIdx < 0 || static_cast<size_t>(capIdx) >= mScratchIds.size()) {
        mStatusLabel.setText("Refusal: Select a staged scratch capture to import.", juce::dontSendNotification);
        return;
    }
    double startBeat = 0.0;
    std::string beatErr;
    if (!parseStrictDouble(mStartBeatBox.getText().toStdString(), 0.0, 100000.0,
                           "Scratch start beat", startBeat, beatErr)) {
        mStatusLabel.setText("Refusal: " + juce::String(beatErr), juce::dontSendNotification);
        return;
    }
    const int trkIdx = mDestinationTrackCombo.getSelectedItemIndex();
    const std::string targetTrackId = (trkIdx >= 0 && static_cast<size_t>(trkIdx) < mTrackTargetIds.size())
        ? mTrackTargetIds[static_cast<size_t>(trkIdx)]
        : "new";

    std::string err;
    std::string createdId;
    if (!mService.importScratchCapture(
            mScratchIds[static_cast<size_t>(capIdx)], targetTrackId, startBeat,
            mAppendNotesToggle.getToggleState(), mProject, mEngine, mUndoStack,
            err, &createdId, mExecute)) {
        mStatusLabel.setText(juce::String(err), juce::dontSendNotification);
        return;
    }
    mStatusLabel.setText("Imported scratch capture as region '" + juce::String(createdId)
                         + "' (1 Undo step).", juce::dontSendNotification);
    refreshFromService();
}

void RemotePanel::reconcileSelectedArchive(const std::string& policy) {
    const int idx = mArchiveHandoffsCombo.getSelectedItemIndex();
    if (idx < 0 || static_cast<size_t>(idx) >= mArchiveHandoffIds.size()) {
        mStatusLabel.setText("Refusal: Select a staged archive handoff to reconcile.", juce::dontSendNotification);
        return;
    }
    const juce::File destFolder(mArchiveDestFolderBox.getText().trim());
    ArchiveHandoffItem reconciled;
    std::string err;
    if (!mService.reconcileArchiveHandoff(
            mArchiveHandoffIds[static_cast<size_t>(idx)], destFolder, policy,
            mProject, mUndoStack.getVersion(), mUndoStack, reconciled, err, mExecute)) {
        mStatusLabel.setText(juce::String(err), juce::dontSendNotification);
        return;
    }
    mStatusLabel.setText("Reconciled archive handoff into '"
                         + juce::String(reconciled.reconciledProjectFilePath) + "'.",
                         juce::dontSendNotification);
    refreshFromService();
}

void RemotePanel::queueSimulatedAsyncUpdateForTest(uint64_t requestGen,
                                                   const std::string& songId,
                                                   const std::string& message) {
    std::weak_ptr<int> weakAlive = mAliveToken;
    auto* self = this;
    juce::MessageManager::callAsync([weakAlive, self, requestGen, songId, message] {
        if (weakAlive.expired()) return;
        if (requestGen != self->mGeneration || songId != self->mProject.projectId) return;
        self->mStatusLabel.setText(juce::String(message), juce::dontSendNotification);
    });
}

void RemotePanel::refreshFromService() {
    mEnableToggle.setToggleState(mService.isEnabled(), juce::dontSendNotification);
    const juce::var snap = mService.getStatusSnapshot(mProject, mEngine, mUndoStack);

    mPendingSessionIds.clear();
    mAllSessionIds.clear();
    mPendingSessionsCombo.clear(juce::dontSendNotification);
    mActiveSessionsCombo.clear(juce::dontSendNotification);
    int pendItem = 1;
    int allItem = 1;
    if (auto* sessions = snap["sessions"].getArray()) {
        for (const auto& s : *sessions) {
            const std::string sid = s["session_id"].toString().toStdString();
            const std::string st = s["status"].toString().toStdString();
            const juce::String label = s["client_label"].toString() + " [" + s["status"].toString()
                                     + ", notes=" + s["held_notes_count"].toString() + "]";
            mAllSessionIds.push_back(sid);
            mActiveSessionsCombo.addItem(label, allItem++);
            if (st == "pending_confirmation") {
                mPendingSessionIds.push_back(sid);
                mPendingSessionsCombo.addItem(s["client_label"].toString() + " (" + juce::String(sid) + ")", pendItem++);
            }
        }
    }
    if (!mPendingSessionIds.empty())
        mPendingSessionsCombo.setSelectedItemIndex(0, juce::dontSendNotification);
    if (!mAllSessionIds.empty())
        mActiveSessionsCombo.setSelectedItemIndex(0, juce::dontSendNotification);

    mTrackTargetIds.clear();
    mDestinationTrackCombo.clear(juce::dontSendNotification);
    mTrackTargetIds.push_back("new");
    mDestinationTrackCombo.addItem("New Audio Track", 1);
    int trkItem = 2;
    for (const auto& t : mProject.tracks) {
        if (t.type == TrackType::Audio) {
            mTrackTargetIds.push_back(t.id);
            mDestinationTrackCombo.addItem(juce::String(t.name) + " [" + juce::String(t.id) + "]", trkItem++);
        }
    }
    mDestinationTrackCombo.setSelectedItemIndex(0, juce::dontSendNotification);

    mScratchIds.clear();
    mScratchCapturesCombo.clear(juce::dontSendNotification);
    const auto scratches = mService.listScratchCaptures();
    int scrItem = 1;
    for (const auto& sc : scratches) {
        mScratchIds.push_back(sc.captureId);
        juce::String itemText = juce::String::fromUTF8(sc.title.c_str())
                              + " (" + juce::String(sc.durationSeconds, 1) + "s, "
                              + juce::String::fromUTF8(sc.deviceLabel.c_str()) + ")";
        if (!sc.importedRegionId.empty())
            itemText += " [Imported]";
        mScratchCapturesCombo.addItem(itemText, scrItem++);
    }
    if (!mScratchIds.empty())
        mScratchCapturesCombo.setSelectedItemIndex(static_cast<int>(mScratchIds.size()) - 1, juce::dontSendNotification);

    mArchiveHandoffIds.clear();
    mArchiveHandoffsCombo.clear(juce::dontSendNotification);
    const auto archives = mService.listArchiveHandoffs();
    int arcItem = 1;
    for (const auto& arc : archives) {
        mArchiveHandoffIds.push_back(arc.handoffId);
        juce::String itemText = juce::String::fromUTF8(arc.projectTitle.c_str())
                              + " [" + juce::String(arc.sourceRevision) + ", conflict="
                              + juce::String(arc.conflictKind) + "]";
        mArchiveHandoffsCombo.addItem(itemText, arcItem++);
    }
    if (!mArchiveHandoffIds.empty())
        mArchiveHandoffsCombo.setSelectedItemIndex(static_cast<int>(mArchiveHandoffIds.size()) - 1, juce::dontSendNotification);

    mDetailsBox.setText(juce::JSON::toString(snap, true), juce::dontSendNotification);
}

void RemotePanel::resized() {
    auto area = getLocalBounds().reduced(12);
    auto row1 = area.removeFromTop(28);
    mEnableToggle.setBounds(row1.removeFromLeft(360));
    mBindAddressBox.setBounds(row1.removeFromLeft(130));
    mPortBox.setBounds(row1.removeFromLeft(70));
    mStartEndpointButton.setBounds(row1.removeFromLeft(130));
    mGenerateInviteButton.setBounds(row1);

    area.removeFromTop(6);
    auto row2 = area.removeFromTop(28);
    mPendingSessionsCombo.setBounds(row2.removeFromLeft(420));
    mConfirmPairButton.setBounds(row2.removeFromLeft(180));
    mRejectPairButton.setBounds(row2);

    area.removeFromTop(6);
    auto row3 = area.removeFromTop(28);
    mActiveSessionsCombo.setBounds(row3.removeFromLeft(420));
    mRevokeSessionButton.setBounds(row3.removeFromLeft(180));
    mRevokeAllButton.setBounds(row3);

    area.removeFromTop(10);
    auto row4 = area.removeFromTop(28);
    mScratchCapturesCombo.setBounds(row4.removeFromLeft(360));
    mDestinationTrackCombo.setBounds(row4.removeFromLeft(220));
    mStartBeatBox.setBounds(row4.removeFromLeft(80));
    mAppendNotesToggle.setBounds(row4);

    area.removeFromTop(6);
    auto row5 = area.removeFromTop(28);
    mPreviewScratchButton.setBounds(row5.removeFromLeft(180));
    mAuditionScratchButton.setBounds(row5.removeFromLeft(180));
    mStopAuditionButton.setBounds(row5.removeFromLeft(150));
    mImportScratchButton.setBounds(row5);

    area.removeFromTop(10);
    auto row6 = area.removeFromTop(28);
    mArchiveHandoffsCombo.setBounds(row6.removeFromLeft(340));
    mArchiveDestFolderBox.setBounds(row6.removeFromLeft(260));
    mReconcileKeepBothButton.setBounds(row6);

    area.removeFromTop(10);
    mStatusLabel.setBounds(area.removeFromBottom(36));
    mDetailsBox.setBounds(area);
}

void RemotePanel::paint(juce::Graphics& g) {
    g.fillAll(juce::Colour(0xff14161f));
}

} // namespace MusiqueBox
