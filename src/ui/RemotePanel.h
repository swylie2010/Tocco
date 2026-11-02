/*
==============================================================================
    RemotePanel.h -- F79 (Away from the Desk): desktop pairing, revocation,
    scratch capture destination preview/audition/import, and archive handoff
    reconciliation window (View > Remote & Companion...).

    HOW IT FITS:
      Shares RemoteService, ImportScratchCaptureCommand, and
      ReconcileArchiveHandoffCommand with the MCP agent surface (Rule 21).
      Starts with remote control disabled by default. Every user text input
      is validated with whole-string finite numeric parsing before execution.

    THREADING:
      Message thread only. Async FileChooser callbacks check `mAliveToken`
      and song identity on the message thread before touching panel state.
==============================================================================
*/
#pragma once

#include <juce_gui_extra/juce_gui_extra.h>
#include <remote/RemoteService.h>
#include <engine/AudioEngine.h>
#include <state/UndoStack.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace MusiqueBox {

class RemotePanel : public juce::Component, private juce::Timer {
public:
    using ExecuteFn = std::function<bool(std::unique_ptr<Command>, std::string*)>;

    RemotePanel(ProjectState& project,
                AudioEngine& engine,
                UndoStack& undoStack,
                ExecuteFn executeCommand,
                RemoteService& service = RemoteService::instance());
    ~RemotePanel() override;

    void resized() override;
    void paint(juce::Graphics& g) override;

private:
    friend struct RemotePanelTestAccess;

    void timerCallback() override;
    void refreshFromService();
    void toggleRemoteEnabled();
    void startOrRestartEndpoint();
    void generateInvitation();
    void confirmSelectedSession(bool accept);
    void revokeSelectedSession();
    void revokeAllSessions();
    void previewSelectedScratch();
    void auditionSelectedScratch();
    void stopScratchAudition();
    void importSelectedScratch();
    void reconcileSelectedArchive(const std::string& policy);
    void queueSimulatedAsyncUpdateForTest(uint64_t requestGen, const std::string& songId, const std::string& message);

    std::shared_ptr<int> mAliveToken{std::make_shared<int>(0)};
    uint64_t mGeneration{0};
    ProjectState& mProject;
    AudioEngine& mEngine;
    UndoStack& mUndoStack;
    ExecuteFn mExecute;
    RemoteService& mService;
    std::string mSeenSongId;
    uint64_t mSeenSongSession{0};

    std::vector<std::string> mPendingSessionIds;
    std::vector<std::string> mAllSessionIds;
    std::vector<std::string> mScratchIds;
    std::vector<std::string> mTrackTargetIds;
    std::vector<std::string> mArchiveHandoffIds;

    juce::ToggleButton mEnableToggle{"Enable Remote & Companion Control (starts disabled)"};
    juce::TextEditor mBindAddressBox;
    juce::TextEditor mPortBox;
    juce::TextButton mStartEndpointButton{"Start Endpoint"};
    juce::TextButton mGenerateInviteButton{"Generate Single-Use Invitation"};

    juce::ComboBox mPendingSessionsCombo;
    juce::TextButton mConfirmPairButton{"Confirm Pairing"};
    juce::TextButton mRejectPairButton{"Reject Pairing"};

    juce::ComboBox mActiveSessionsCombo;
    juce::TextButton mRevokeSessionButton{"Revoke Session"};
    juce::TextButton mRevokeAllButton{"Revoke All"};

    juce::ComboBox mScratchCapturesCombo;
    juce::ComboBox mDestinationTrackCombo;
    juce::TextEditor mStartBeatBox;
    juce::ToggleButton mAppendNotesToggle{"Append user notes to Song Notes"};
    juce::TextButton mPreviewScratchButton{"Preview Destination"};
    juce::TextButton mAuditionScratchButton{"Audition Scratch"};
    juce::TextButton mStopAuditionButton{"Stop Audition"};
    juce::TextButton mImportScratchButton{"Import Scratch Idea (1 Undo)"};

    juce::ComboBox mArchiveHandoffsCombo;
    juce::TextEditor mArchiveDestFolderBox;
    juce::TextButton mReconcileKeepBothButton{"Reconcile Archive (Keep Both)"};

    juce::TextEditor mDetailsBox;
    juce::Label mStatusLabel;
};

struct RemotePanelTestAccess {
    static void enable(RemotePanel& panel, bool en) {
        panel.mEnableToggle.setToggleState(en, juce::dontSendNotification);
        panel.toggleRemoteEnabled();
    }
    static void createInvitation(RemotePanel& panel) {
        panel.generateInvitation();
    }
    static juce::String invitationText(const RemotePanel& panel) {
        return panel.mDetailsBox.getText() + "\n" + panel.mStatusLabel.getText();
    }
    static void setStartBeatText(RemotePanel& panel, const juce::String& text) {
        panel.mStartBeatBox.setText(text, juce::dontSendNotification);
    }
    static void previewScratch(RemotePanel& panel) {
        panel.previewSelectedScratch();
    }
    static juce::String statusText(const RemotePanel& panel) {
        return panel.mStatusLabel.getText();
    }
    static uint64_t generation(const RemotePanel& panel) {
        return panel.mGeneration;
    }
    static void queueAsyncForTest(RemotePanel& panel, uint64_t gen, const std::string& songId, const std::string& msg) {
        panel.queueSimulatedAsyncUpdateForTest(gen, songId, msg);
    }
};

} // namespace MusiqueBox
