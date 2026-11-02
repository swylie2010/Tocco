#include <ui/CollaborationPanel.h>
#include <agent/FocusedMusicalContext.h>
#include <agent/CollaborationHistory.h>
#include <agent/CollaborationComparisons.h>
#include <ui/MetalLookAndFeel.h>

#include <cmath>

namespace MusiqueBox {

namespace {
/** A decoded WAV as one audition source: reads the file, and resamples it to the output's rate. */
class WavAuditionSource : public juce::AudioTransportSource {
public:
    ~WavAuditionSource() override { setSource(nullptr); }
    void open(juce::AudioFormatReader* reader) {
        const double sourceRate = reader->sampleRate;
        mReader = std::make_unique<juce::AudioFormatReaderSource>(reader, true);
        setSource(mReader.get(), 0, nullptr, sourceRate);
        setPosition(0.0);
    }
private:
    std::unique_ptr<juce::AudioFormatReaderSource> mReader;
};
/** Form a concern command from explicit controls; saved protection survives wording edits. */
juce::var concernData(ProjectState& project, UndoStack& history, const juce::String& wording,
    bool protect, const std::string& action, const std::string& intentionId, std::string& error) {
    juce::var emptyArgs(new juce::DynamicObject());
    auto context = makeFocusedMusicalContext(project, history, emptyArgs);
    if (!context && action == "create") { error = context.error; return {}; }
    juce::var data(new juce::DynamicObject());
    auto* d = data.getDynamicObject();
    const auto root = collaborationHistory(project);
    d->setProperty("intention_id", intentionId.empty() ? root.getProperty("active_intention", "") : juce::var(juce::String(intentionId)));
    d->setProperty("wording", wording); d->setProperty("author", "Human in Tocco");
    d->setProperty("start_beat", context.data.getProperty("range_start_beat", 0.0));
    d->setProperty("end_beat", context.data.getProperty("range_end_beat", 0.0));
    juce::Array<juce::var> ids;
    if (protect) for (const auto& id : project.selection.selectedNoteIds) ids.add(juce::String(id));
    if (protect && ids.isEmpty()) {
        const auto saved = collaborationHandoff(project).getProperty("intention", {}).getProperty("protected_ids", {});
        if (saved.isArray()) ids = *saved.getArray();
    }
    if (action == "create" && protect && ids.isEmpty()) { error = "Select the notes to preserve first."; return {}; }
    d->setProperty("protected_ids", ids);
    return data;
}
/** Explain the common audition gain already applied to both rendered files. */
std::string auditionStatus(bool candidate, double gain) {
    std::string said = candidate ? "Hearing Option." : "Hearing Original.";
    if (gain < 1.0)
        said += " One of them was louder than the loudest a speaker can play, so BOTH were prepared "
              + juce::String(-20.0 * std::log10(gain), 1).toStdString()
              + " dB quieter to avoid clipping. Their difference in level is unchanged.";
    return said;
}
/** One comparison request for this song; the var owns the object from the moment it is made. */
juce::var comparisonRequest(const ProjectState& project, const char* action) {
    juce::var args(new juce::DynamicObject());
    args.getDynamicObject()->setProperty("project_id", juce::String(project.projectId));
    args.getDynamicObject()->setProperty("action", action);
    return args;
}
} // namespace

bool CollaborationFilePlayer::play(const std::string& path, const std::string& label, std::string& error) {
    stop();
    if (!mOwner || mOwner->outputRate() <= 0) {
        error = "Open an audio output to hear this option."; return false;
    }
    std::unique_ptr<juce::AudioFormatReader> reader(mFormats.createReaderFor(juce::File(juce::String(path))));
    if (!reader || reader->lengthInSamples <= 0 || reader->numChannels != 2) {
        error = "The preview WAV is missing or cannot be decoded."; return false;
    }
    auto source = std::make_shared<WavAuditionSource>();
    source->open(reader.release());
    mToken = mOwner->claim(PreviewKind::Comparison, label, source, [this] { mToken = {}; }, &error);
    if (!mToken.valid()) return false;
    source->start();                       // after the claim, which prepared it for the output's rate
    return true;
}

void CollaborationFilePlayer::stop() {
    if (mOwner) mOwner->release(mToken);
    mToken = {};
}

CollaborationPanel::CollaborationPanel(ProjectState& project, UndoStack& history,
    JobQueue& queue, PreviewOwner* previews, std::function<void()> onKept)
    : mProject(project), mHistory(history), mQueue(queue), mPlayer(previews), mOnKept(std::move(onKept)) {
    juce::Component* controls[] = {&mOptions, &mRefresh, &mPrepare, &mOriginal,
         &mCandidate, &mStop, &mKeep, &mReject, &mExplanation, &mDiff, &mStatus,
         &mConcern, &mProtect, &mSaveConcern, &mArchiveConcern, &mHistoryPage, &mCopyHistory, &mDefer,
         &mScope, &mQuestion, &mAnswerWords, &mAnswerOriginal, &mAnswerOption, &mAnswerNeither,
         &mAnswerNoPreference, &mAnswerNotNow, &mClarify};
    for (juce::Component* c : controls)
        addAndMakeVisible(c);
    setupConcernControls(); setupReviewControls(); setupComparisonControls(); loadConcern();
    refresh();
    startTimer(250);
}

/** Wire concern/history controls to their shared command and query paths. */
void CollaborationPanel::setupConcernControls() {
    addChildComponent(mHistoryText); mHistoryText.setMultiLine(true); mHistoryText.setReadOnly(true);
    mHistoryText.setTitle("Decision history");
    mConcern.setTitle("Your musical concern");
    mConcern.setTextToShowWhenEmpty("What would you like to change in this passage?", juce::Colours::grey);
    mConcern.setInputRestrictions(512);
    mSaveConcern.onClick = [this] { writeConcern("create"); };
    mArchiveConcern.onClick = [this] { showConcernMenu(); };
    mHistoryPage.onClick = [this] { showHistory(); };
    mCopyHistory.onClick = [this] {
        juce::var args(new juce::DynamicObject());
        args.getDynamicObject()->setProperty("project_id", juce::String(mProject.projectId));
        args.getDynamicObject()->setProperty("export", true);
        std::string error; const auto exported = collaborationHistoryPage(mProject, args, error);
        if (!error.empty()) { showStatus(error); return; }
        juce::SystemClipboard::copyTextToClipboard(juce::JSON::toString(exported));
        showStatus("History copied as JSON. Paste into a file to keep an archive.");
    };
    mDefer.onClick = [this] { defer(); };
}
/** Keep the existing review labels and user actions together. */
void CollaborationPanel::setupReviewControls() {
    mOptions.setTitle("Pending musical options");
    mRefresh.setTitle("Refresh musical options");
    mPrepare.setTitle("Prepare selected option sound");
    mOriginal.setTitle("Hear original song");
    mCandidate.setTitle("Hear selected option");
    mStop.setTitle("Stop option preview");
    mKeep.setTitle("Keep selected option");
    mReject.setTitle("Reject selected option");
    mExplanation.setTitle("Option explanation");
    mDiff.setTitle("Option changes");
    mStatus.setTitle("Option status");
    mExplanation.setJustificationType(juce::Justification::topLeft);
    mDiff.setJustificationType(juce::Justification::topLeft);
    mStatus.setJustificationType(juce::Justification::topLeft);
    mOptions.onChange = [this] { selectOption(); };
    mRefresh.onClick = [this] { refresh(); };
    mPrepare.onClick = [this] { prepare(); };
    mOriginal.onClick = [this] { hear(false); };
    mCandidate.onClick = [this] { hear(true); };
    mStop.onClick = [this] { mPlayer.stop(); };
    mKeep.onClick = [this] { keep(); };
    mReject.onClick = [this] { reject(); };
}
/** F75: a question box, five answers and the person's own words. None of them keeps or rejects. */
void CollaborationPanel::setupComparisonControls() {
    mQuestion.setTitle("The question you are answering");
    // A concrete default question; the person can rewrite it, and the exact text is what gets saved.
    mQuestion.setText("Which would you use here today?", false);
    mQuestion.setInputRestrictions(512);
    mAnswerWords.setTitle("Your own words about this answer (optional)");
    mAnswerWords.setTextToShowWhenEmpty("Your words, if you want to say why (optional)", juce::Colours::grey);
    mAnswerWords.setInputRestrictions(1024);
    mScope.setTitle("What this option may change");
    mScope.setJustificationType(juce::Justification::topLeft);
    mAnswerOriginal.onClick = [this] { answer("original"); };
    mAnswerOption.onClick = [this] { answer("option"); };
    mAnswerNeither.onClick = [this] { answer("neither"); };
    mAnswerNoPreference.onClick = [this] { answer("no_preference"); };
    mAnswerNotNow.onClick = [this] { answer("not_now"); };
    mClarify.onClick = [this] { clarifyLastAnswer(); };
    mClarify.setTitle("Add a clarification to your last answer");
}
juce::TextButton& CollaborationPanel::answerButton(const std::string& choice) {
    if (choice == "original") return mAnswerOriginal;
    if (choice == "option") return mAnswerOption;
    if (choice == "neither") return mAnswerNeither;
    if (choice == "no_preference") return mAnswerNoPreference;
    return mAnswerNotNow;
}
/** Populate the visible concern from this song only. */
void CollaborationPanel::loadConcern() {
    auto handoff = collaborationHandoff(mProject);
    mDisplayedProjectId = mProject.projectId;
    mConcern.setText(handoff.getProperty("intention", {}).getProperty("wording", "").toString());
    const auto protectedIds = handoff.getProperty("intention", {}).getProperty("protected_ids", {});
    mProtect.setToggleState(protectedIds.isArray() && !protectedIds.getArray()->isEmpty(), juce::dontSendNotification);
}

void CollaborationPanel::paint(juce::Graphics& g) {
    const Finish& finish = MetalLookAndFeel::activeFinish(*this);
    MetalLookAndFeel::paintCachedPanel(g, *this, getLocalBounds(), finish, true, 0.0f);
    g.setColour(finish.ink);
    g.setFont(18.0f);
    g.drawText("One shared musical decision", 18, 8, getWidth() - 36, 28,
               juce::Justification::centredLeft);
}

void CollaborationPanel::resized() {
    auto area = getLocalBounds().reduced(18); area.removeFromTop(26);
    mConcern.setBounds(area.removeFromTop(30)); area.removeFromTop(4);
    auto concernActions = area.removeFromTop(26);
    mSaveConcern.setBounds(concernActions.removeFromLeft(140));
    mArchiveConcern.setBounds(concernActions.removeFromLeft(125)); mProtect.setBounds(concernActions);
    area.removeFromTop(4); auto options = area.removeFromTop(30);
    mRefresh.setBounds(options.removeFromRight(114)); mOptions.setBounds(options);
    area.removeFromTop(4); mExplanation.setBounds(area.removeFromTop(60));
    auto footer = area.removeFromBottom(152 + 102);
    mScope.setBounds(area.removeFromTop(std::min(66, area.getHeight() / 2)));
    mDiff.setBounds(area); mHistoryText.setBounds(area);
    auto h = footer.removeFromTop(26); mHistoryPage.setBounds(h.removeFromLeft(125)); mCopyHistory.setBounds(h.removeFromLeft(125));
    footer.removeFromTop(4); auto prepare = footer.removeFromTop(30); mPrepare.setBounds(prepare.removeFromLeft(145));
    auto hear = footer.removeFromTop(30); mOriginal.setBounds(hear.removeFromLeft(136));
    mCandidate.setBounds(hear.removeFromLeft(136)); mStop.setBounds(hear.removeFromLeft(80));
    auto resolve = footer.removeFromTop(30); mKeep.setBounds(resolve.removeFromLeft(100));
    mReject.setBounds(resolve.removeFromLeft(100)); mDefer.setBounds(resolve.removeFromLeft(100));
    footer.removeFromTop(6); mQuestion.setBounds(footer.removeFromTop(28)); footer.removeFromTop(4);
    auto answers = footer.removeFromTop(28); const int each = answers.getWidth() / 5;
    for (auto* b : {&mAnswerOriginal, &mAnswerOption, &mAnswerNeither, &mAnswerNoPreference, &mAnswerNotNow})
        b->setBounds(answers.removeFromLeft(each).reduced(2, 0));
    footer.removeFromTop(4); auto words = footer.removeFromTop(28);
    mClarify.setBounds(words.removeFromRight(140)); mAnswerWords.setBounds(words.withTrimmedRight(4));
    mStatus.setBounds(footer);

}

void CollaborationPanel::showStatus(const std::string& sentence) {
    mStatus.setText(juce::String(sentence), juce::dontSendNotification);
}

std::string CollaborationPanel::selectedId() const {
    const int index = mOptions.getSelectedId() - 1;
    return index >= 0 && index < static_cast<int>(mIds.size()) ? mIds[static_cast<size_t>(index)] : "";
}

std::string CollaborationPanel::describeDiff(const CollaborationProposal& proposal) const {
    // F54: the concrete notes, rhythm and pitch changes, then what stays fixed -- from the
    // one shared describer, so this window and the agent read the same sentences.
    std::string text;
    for (const auto& line : describeProposalChanges(proposal, mProject)) text += line + "\n";
    if (proposal.expandedScope) text += "Includes the selected track outside these beats.";
    return text;
}

void CollaborationPanel::refresh() {
    if (mDisplayedProjectId != mProject.projectId) {
        mDisplayedProjectId = mProject.projectId; mPendingKeepId.clear(); mHistoryOffset = 0;
        mComparisonId.clear(); mComparisonKey.clear();   // a question belongs to the song it was asked in
        const auto intention = collaborationHandoff(mProject).getProperty("intention", {});
        mConcern.setText(intention.getProperty("wording", "").toString());
        const auto ids = intention.getProperty("protected_ids", {});
        mProtect.setToggleState(ids.isArray() && !ids.getArray()->isEmpty(), juce::dontSendNotification);
    }
    CollaborationWorkspace::instance().restoreFor(mProject);
    const auto prior = selectedId();
    mIds = CollaborationWorkspace::instance().listIdsFor(mProject);
    mOptions.clear(juce::dontSendNotification);
    int selected = 0;
    for (size_t i = 0; i < mIds.size(); ++i) {
        const auto* p = CollaborationWorkspace::instance().find(mIds[i]);
        const auto label = p ? (p->author + ": " + p->expectedEffect) : mIds[i];
        mOptions.addItem(juce::String(label).substring(0, 120), static_cast<int>(i) + 1);
        if (mIds[i] == prior) selected = static_cast<int>(i) + 1;
    }
    if (!mIds.empty()) mOptions.setSelectedId(selected > 0 ? selected : 1);
    else { mExplanation.setText("No pending options for this song.", juce::dontSendNotification);
           mDiff.setText({}, juce::dontSendNotification); showStatus("Invite an option from your connected intelligence."); }
    selectOption();
}

void CollaborationPanel::selectOption() {
    mHistoryText.setVisible(false); mDiff.setVisible(true);
    mPlayer.stop(); mStartedOriginal = mStartedCandidate = false;
    mPreview = juce::var();
    const auto id = selectedId();
    const auto* p = CollaborationWorkspace::instance().find(id);
    if (p) {
        mExplanation.setText(juce::String(p->concern + "\n" + p->explanation
             + "\nExpected: " + p->expectedEffect), juce::dontSendNotification);
        mDiff.setText(juce::String(describeDiff(*p)), juce::dontSendNotification);
        showScope();
        showStatus(p->status == "prepared" && p->sourceRevision == focusedSongRevision(mProject)
            && p->selectionRevision == focusedSelectionRevision(mProject)
            ? "Prepare the sound, then hear both sides before keeping."
            : "This option is stale. Ask for a fresh proposal.");
        const auto allowed = CollaborationWorkspace::instance().validatePreview(id, mProject);
        if (!allowed) { showStatus(allowed.error); return; }
    }
    updatePreview();
}

void CollaborationPanel::prepare() {
    const auto id = selectedId();
    if (id.empty()) return;
    const auto result = CollaborationWorkspace::instance().preparePreview(id, mProject, mQueue);
    showStatus(result ? juce::String::fromUTF8("Preparing aligned original and option sound…").toStdString() : result.error);
}

void CollaborationPanel::updatePreview() {
    const auto* p = CollaborationWorkspace::instance().find(selectedId());
    Job job;
    if (!p || p->previewJobId.empty() || !mQueue.getJob(p->previewJobId, job)) return;
    const auto allowed = CollaborationWorkspace::instance().preparePreview(selectedId(), mProject, mQueue);
    if (!allowed) {
        mPlayer.stop(); mStartedOriginal = mStartedCandidate = false;
        showStatus(allowed.error); return;
    }
    if (job.status == JobStatus::Done) {
        const auto rendered = juce::JSON::parse(juce::String(job.resultRef));
        if (static_cast<bool>(rendered.getProperty("ok", false))
            && rendered.getProperty("source_revision", "").toString().toStdString() == p->sourceRevision) {
            mPreview = rendered;
            if (!mStartedOriginal && !mStartedCandidate)
                showStatus(static_cast<bool>(rendered.getProperty("uses_plugins", false))
                    ? "Sound ready. Plugin dependencies may be unknown and rerenders may differ. Hear these files; Keep needs a render from the last two minutes."
                    : "Sound ready. Hear Original and Option, then decide.");
        } else showStatus("Preview evidence is invalid. Prepare a fresh option.");
    } else if (job.status == JobStatus::Failed || job.status == JobStatus::Cancelled)
        showStatus("Sound preparation failed: " + job.error);
}

void CollaborationPanel::hear(bool candidate) {
    const auto allowed = CollaborationWorkspace::instance().validatePreview(selectedId(), mProject);
    if (!allowed) { mPlayer.stop(); showStatus(allowed.error); return; }
    updatePreview();
    if (!mPreview.isObject()) {
        showStatus("A fresh rendered option is required before listening."); return;
    }
    const auto key = candidate ? "candidate_preview_ref" : "original_preview_ref";
    std::string error;
    // The files already carry the one common gain (written that way, so what is played is what is on disk);
    // it is only TOLD here, never applied again.
    const double gain = static_cast<double>(mPreview.getProperty("common_audition_gain", 1.0));
    if (!mPlayer.play(mPreview.getProperty(key, "").toString().toStdString(),
                      candidate ? "Option" : "Original", error)) {
        showStatus(error); return;
    }
    if (candidate) mStartedCandidate = true; else mStartedOriginal = true;
    showStatus(auditionStatus(candidate, gain));
}

void CollaborationPanel::keep() {
    const auto id = selectedId();
    if (id.empty()) return;
    if (!mStartedOriginal || !mStartedCandidate) {
        showStatus("Hear Original and Option before keeping."); return;
    }
    mPlayer.stop();
    const auto result = CollaborationWorkspace::instance().requestAcceptance(
        id, mProject, mHistory, mQueue, true);
    if (!result) { showStatus(result.error); return; }
    if (result.data.getProperty("status", "").toString() == "accepted") {
        mPendingKeepId.clear(); if (mOnKept) mOnKept();
        showStatus("Kept. One Undo restores the original song."); refresh();
    } else { mPendingKeepId = id; showStatus(juce::String::fromUTF8("Saving the before-accept version…").toStdString()); }
}

void CollaborationPanel::finishPendingKeep() {
    if (mPendingKeepId.empty()) return;
    const auto result = CollaborationWorkspace::instance().requestAcceptance(
        mPendingKeepId, mProject, mHistory, mQueue, true);
    if (!result) { showStatus(result.error); mPendingKeepId.clear(); return; }
    if (result.data.getProperty("status", "").toString() == "accepted") {
        mPendingKeepId.clear(); if (mOnKept) mOnKept();
        refresh(); showStatus("Kept. One Undo restores the original song.");
    }
}

void CollaborationPanel::reject() {
    const auto id = selectedId();
    if (id.empty()) return;
    mPlayer.stop();
    if (mPendingKeepId == id) { showStatus("Wait for the before-accept checkpoint to finish."); return; }
    const auto before = mProject.collaborationHistoryJson;
    const auto result = CollaborationWorkspace::instance().reject(id, mProject, mQueue);
    showStatus(result ? "Rejected. The song is unchanged." : result.error);
    if (before != mProject.collaborationHistoryJson) { mHistory.setDirty(); mHistory.setHasUnsavedChanges(true); refresh(); }
}

void CollaborationPanel::showConcernMenu() {
    const auto rows = collaborationHistory(mProject).getProperty("intentions", {});
    juce::PopupMenu menu, clear; std::vector<std::string> ids;
    for (const auto& row : *rows.getArray()) {
        if (row.getProperty("status", "").toString() == "cleared") continue;
        ids.push_back(row.getProperty("id", "").toString().toStdString());
        const auto label = row.getProperty("wording", "").toString().substring(0, 80);
        menu.addItem(static_cast<int>(ids.size()), "Archive: " + label);
        clear.addItem(100 + static_cast<int>(ids.size()), label);
    }
    menu.addSubMenu("Clear wording and protection", clear, !ids.empty());
    if (ids.empty()) { showStatus("No saved concerns to archive."); return; }
    juce::Component::SafePointer<CollaborationPanel> self(this);
    const auto projectId = mProject.projectId;
    menu.showMenuAsync(juce::PopupMenu::Options().withTargetComponent(&mArchiveConcern), [self, ids, projectId](int result) {
        if (!self || !result) return;
        if (self->mProject.projectId != projectId) { self->showStatus("Song changed. Open its concern menu again."); return; }
        const int index = (result > 100 ? result - 100 : result) - 1;
        if (index >= 0 && index < static_cast<int>(ids.size())) self->writeConcern(result > 100 ? "clear" : "archive", ids[index]);
    });
}
void CollaborationPanel::writeConcern(const std::string& action, const std::string& intentionId) {
    if (mDisplayedProjectId != mProject.projectId) { refresh(); showStatus("Song changed. Review its concern before saving."); return; }
    std::string error;
    const auto data = concernData(mProject, mHistory, mConcern.getText(), mProtect.getToggleState(), action, intentionId, error);
    if (!error.empty()) { showStatus(error); return; }
    const auto root = collaborationHistory(mProject);
    if (!mHistory.executeDirect(std::make_unique<CollaborationHistoryCommand>(action, data), mProject)) {
        showStatus(mHistory.getLastErrorMsg()); return;
    }
    mHistory.setHasUnsavedChanges(true);
    if ((action == "clear" || action == "archive") && (intentionId.empty()
        || intentionId == root.getProperty("active_intention", "").toString().toStdString())) {
        mConcern.clear(); mProtect.setToggleState(false, juce::dontSendNotification);
    }
    showStatus(action == "clear" ? "Concern cleared. Save the song to keep this change."
        : action == "archive" ? "Concern archived; previous decisions remain in history."
        : "Concern remembered. Save the song to keep it for next time.");
}
void CollaborationPanel::showHistory() {
    juce::var args(new juce::DynamicObject());
    args.getDynamicObject()->setProperty("project_id", juce::String(mProject.projectId));
    args.getDynamicObject()->setProperty("offset", mHistoryOffset);
    if (mHistoryOffset > 0) args.getDynamicObject()->setProperty("history_revision", juce::String(mHistoryPageRevision));
    std::string error; auto page = collaborationHistoryPage(mProject, args, error);
    if (!error.empty()) { mHistoryOffset = 0; showStatus(error); return; }
    juce::String lines; auto rows = page.getProperty("records", {});
    for (const auto& row : *rows.getArray()) lines += row.getProperty("status", "").toString() + ": "
        + row.getProperty("concern", "").toString() + "  -  " + row.getProperty("expected_effect", "").toString() + "\n";
    mHistoryText.setText(lines.isEmpty() ? "No decisions recorded yet." : lines, false);
    mHistoryText.setVisible(true); mDiff.setVisible(false);
    mHistoryOffset = std::max(0, static_cast<int>(page.getProperty("next_offset", -1)));
    mHistoryPageRevision = page.getProperty("history_revision", "").toString().toStdString();
}
void CollaborationPanel::defer() {
    const auto before = mProject.collaborationHistoryJson;
    const auto result = CollaborationWorkspace::instance().defer(selectedId(), mProject, "", mQueue);
    if (before != mProject.collaborationHistoryJson) { mHistory.setDirty(); mHistory.setHasUnsavedChanges(true); }
    if (!result) { showStatus(result.error); return; }
    mPlayer.stop(); mPendingKeepId.clear(); mHistory.setDirty(); mHistory.setHasUnsavedChanges(true);
    refresh(); showStatus("Deferred. The concern and option remain in the saved conversation.");
}
void CollaborationPanel::showScope() {
    juce::String lines;
    for (const auto& line : describeOptionScope(mProject, mQueue, selectedId())) lines += juce::String(line) + "\n";
    mScope.setText(lines, juce::dontSendNotification);
}
/** Ask once per (question, option); the exact question text is what gets saved. */
bool CollaborationPanel::ensureComparison(std::string& error) {
    const auto id = selectedId();
    if (id.empty()) { error = "Choose an option first; an answer is about the options you heard."; return false; }
    const auto key = mQuestion.getText().toStdString() + "|" + id;
    if (key == mComparisonKey && !mComparisonId.empty()) return true;
    auto args = comparisonRequest(mProject, "ask"); auto* a = args.getDynamicObject();
    a->setProperty("source_revision", juce::String(focusedSongRevision(mProject)));
    a->setProperty("question", mQuestion.getText()); a->setProperty("asked_by", "Human in Tocco");
    const auto* p = CollaborationWorkspace::instance().find(id);
    a->setProperty("intention_id", juce::String(p ? p->intentionId : std::string()));
    a->setProperty("proposal_ids", juce::Array<juce::var>{juce::String(id)});
    juce::var started(new juce::DynamicObject());
    started.getDynamicObject()->setProperty("original", mStartedOriginal);
    started.getDynamicObject()->setProperty("candidates", mStartedCandidate ? juce::Array<juce::var>{juce::String(id)} : juce::Array<juce::var>{});
    a->setProperty("playback_started", started);
    const auto asked = recordComparison(mProject, mHistory, mQueue, args);
    if (!asked) { error = asked.error; return false; }
    mComparisonId = asked.data.getProperty("comparison_id", "").toString().toStdString(); mComparisonKey = key;
    return true;
}
void CollaborationPanel::answer(const std::string& choice) {
    std::string error;
    if (!ensureComparison(error)) { showStatus(error); return; }
    auto args = comparisonRequest(mProject, "respond"); auto* a = args.getDynamicObject();
    a->setProperty("comparison_id", juce::String(mComparisonId)); a->setProperty("choice", juce::String(choice));
    if (choice == "option") a->setProperty("proposal_id", juce::String(selectedId()));
    a->setProperty("words", mAnswerWords.getText()); a->setProperty("responder", "Human in Tocco");
    const auto result = recordComparison(mProject, mHistory, mQueue, args);
    if (!result) { showStatus(result.error); return; }
    mHistory.setDirty(); mHistory.setHasUnsavedChanges(true); mAnswerWords.clear();
    showStatus("Answer saved for this question only. Nothing was kept or rejected: Keep, Reject and Defer "
               "do that. Answer again any time if you change your mind. Save the song to keep it.");
}
void CollaborationPanel::clarifyLastAnswer() {
    if (mComparisonId.empty()) { showStatus("Answer the question first, then add a clarification to it."); return; }
    if (mAnswerWords.getText().trim().isEmpty()) { showStatus("Type your clarification in the words box first."); return; }
    auto args = comparisonRequest(mProject, "clarify"); auto* a = args.getDynamicObject();
    a->setProperty("comparison_id", juce::String(mComparisonId)); a->setProperty("words", mAnswerWords.getText());
    a->setProperty("author", "Human in Tocco"); a->setProperty("kind", "clarification"); a->setProperty("refers_to", "response");
    const auto result = recordComparison(mProject, mHistory, mQueue, args);
    if (!result) { showStatus(result.error); return; }
    mHistory.setDirty(); mHistory.setHasUnsavedChanges(true); mAnswerWords.clear();
    showStatus("Clarification added beside your answer; the answer itself is unchanged. Save the song to keep it.");
}
void CollaborationPanel::timerCallback() {
    if (mDisplayedProjectId != mProject.projectId) { refresh(); return; }
    updatePreview(); finishPendingKeep();
}
} // namespace MusiqueBox
