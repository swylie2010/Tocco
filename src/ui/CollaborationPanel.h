/**
 * CollaborationPanel is the visible F50 review surface. It lists prepared
 * options, renders and plays aligned Original/Option WAVs, then gives Sowily
 * explicit Keep or Reject controls. It owns audition playback, not song state.
 */
#pragma once
#include <agent/CollaborationProposals.h>
#include <common/ToccoAudioFormats.h>   // R37 N35: mp3 without its lead-in
#include <engine/PreviewOwner.h>
#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <juce_gui_basics/juce_gui_basics.h>

namespace MusiqueBox {

/**
 * Plays an independently decoded WAV at its declared source rate, through the app's ONE preview
 * output (R30 s2). It holds a receipt, not a device callback: another audition, Play, Stop or
 * Record ends it without this panel being asked.
 */
class CollaborationFilePlayer {
public:
    explicit CollaborationFilePlayer(PreviewOwner* owner) : mOwner(owner) { MusiqueBox::registerToccoFormats(mFormats); }
    ~CollaborationFilePlayer() { stop(); }
    bool play(const std::string& path, const std::string& label, std::string& error);
    void stop();
private:
    PreviewOwner* mOwner;
    juce::AudioFormatManager mFormats;
    PreviewToken mToken;
};

class CollaborationPanel : public juce::Component, private juce::Timer {
public:
    CollaborationPanel(ProjectState& project, UndoStack& history, JobQueue& queue,
                       PreviewOwner* previews, std::function<void()> onKept = {});
    ~CollaborationPanel() override { stopTimer(); mPlayer.stop(); }
    void paint(juce::Graphics& g) override;
    void resized() override;
    void refresh();
    juce::TextButton& prepareButton() { return mPrepare; }
    juce::TextButton& originalButton() { return mOriginal; }
    juce::TextButton& candidateButton() { return mCandidate; }
    juce::TextButton& keepButton() { return mKeep; }
    juce::TextButton& rejectButton() { return mReject; }
    juce::TextButton& stopButton() { return mStop; }
    juce::TextButton& refreshButton() { return mRefresh; }
    juce::ComboBox& optionsCombo() { return mOptions; }
    juce::String statusText() const { return mStatus.getText(); }
    juce::TextEditor& concernEditor() { return mConcern; }
    juce::TextButton& rememberButton() { return mSaveConcern; }
    juce::TextButton& archiveButton() { return mArchiveConcern; }
    juce::TextButton& historyButton() { return mHistoryPage; }
    juce::TextButton& exportHistoryButton() { return mCopyHistory; }
    juce::TextButton& deferButton() { return mDefer; }
    // F75: the question and the person's answer, kept apart from Keep/Reject/Defer.
    juce::TextEditor& questionEditor() { return mQuestion; }
    juce::TextEditor& answerWordsEditor() { return mAnswerWords; }
    juce::TextButton& answerButton(const std::string& choice);
    juce::TextButton& clarifyButton() { return mClarify; }
    juce::String scopeText() const { return mScope.getText(); }
    const std::string& lastComparisonId() const { return mComparisonId; }
private:
    void setupComparisonControls();
    void answer(const std::string& choice);
    void clarifyLastAnswer();
    bool ensureComparison(std::string& error);
    void showScope();
    void setupConcernControls();
    void setupReviewControls();
    void loadConcern();
    void writeConcern(const std::string& action, const std::string& intentionId = "");
    void showConcernMenu();
    void showHistory();
    void defer();
    void timerCallback() override;
    void selectOption();
    void prepare();
    void hear(bool candidate);
    void keep();
    void reject();
    void showStatus(const std::string& sentence);
    void updatePreview();
    void finishPendingKeep();
    std::string selectedId() const;
    std::string describeDiff(const CollaborationProposal& proposal) const;

    ProjectState& mProject;
    UndoStack& mHistory;
    JobQueue& mQueue;
    CollaborationFilePlayer mPlayer;
    juce::TextEditor mConcern, mHistoryText;
    juce::ToggleButton mProtect{"Preserve selected notes"};
    juce::TextButton mSaveConcern{"Remember concern"}, mArchiveConcern{"Archive concern"};
    juce::TextButton mHistoryPage{"History / next"}, mCopyHistory{"Copy history"}, mDefer{"Defer"};
    int mHistoryOffset{0};
    juce::ComboBox mOptions;
    juce::TextButton mRefresh{"Refresh options"}, mPrepare{"Prepare sound"};
    juce::TextButton mOriginal{"Hear Original"}, mCandidate{"Hear Option"};
    juce::TextButton mStop{"Stop"}, mKeep{"Keep"}, mReject{"Reject"};
    juce::Label mExplanation, mDiff, mStatus, mScope;
    juce::TextEditor mQuestion, mAnswerWords;
    juce::TextButton mAnswerOriginal{"Original"}, mAnswerOption{"This option"}, mAnswerNeither{"Neither"};
    juce::TextButton mAnswerNoPreference{"No preference"}, mAnswerNotNow{"Not now"}, mClarify{"Add clarification"};
    // One comparison per (question, option) asked in this pane; a new question or option asks again.
    std::string mComparisonId, mComparisonKey;
    std::vector<std::string> mIds;
    juce::var mPreview;
    std::string mPendingKeepId, mDisplayedProjectId, mHistoryPageRevision;
    // R30 s2: "started" means playback was REQUESTED and the output accepted it. It is not evidence
    // that anyone listened to the whole range, and nothing may describe it that way.
    bool mStartedOriginal{false}, mStartedCandidate{false};
    std::function<void()> mOnKept;
};
} // namespace MusiqueBox
