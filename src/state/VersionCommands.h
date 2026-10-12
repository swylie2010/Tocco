/*
==============================================================================
    VersionCommands.h -- F49 stage 1: the commands behind File > Versions.

    ONE PATH FOR BOTH HANDS (CONVENTIONS §2). The menu and the agent run these
    exact classes; McpServer and MainComponent differ only in how they show the
    answer.

    WHICH OF THESE IS AN EDIT TO THE SONG, AND WHICH IS NOT.
      SaveNamedVersionCommand     starts a background save of the song as it is.
                                  The song does not change, so it is executed
                                  directly, never through the UndoStack: saving
                                  a version must not mark the song unsaved or
                                  put "Save Version" in the Undo list.
      RenameVersionCommand,
      DeleteVersionCommand        change the version folder, not the song. Also
                                  executed directly. Delete cannot be undone;
                                  the menu asks first, and the agent must pass
                                  confirm=true.
      RequestRestoreVersionCommand  starts the background half of a restore:
                                  saves a safety version of the song as it is
                                  now, then rebuilds the chosen version.
      RestoreVersionCommand       the ONE edit: replaces the song with the
                                  rebuilt version on the message thread. Runs
                                  through UndoStack::executeCommand, so it is a
                                  single Undo step.

    THREADING. execute() is called on the message thread and only plans and
    enqueues; the file work happens on the JobQueue worker (JobQueue.h's
    lifetime rule: the lambdas below capture values and shared_ptrs only).
    Delivery back to the song is the caller's job, because only the caller knows
    whether it is still alive.
==============================================================================
*/
#pragma once

#include <engine/AudioEngine.h>
#include <engine/JobQueue.h>
#include <state/Command.h>
#include <state/CommandVocabulary.h>
#include <state/UndoStack.h>
#include <state/ProjectPersistence.h>
#include <state/ProjectVersions.h>
#include <state/VersionReview.h>

#include <juce_core/juce_core.h>

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace MusiqueBox {

/** What a restore job produced, shared between the worker and the message thread. */
struct RestoreJobOutcome {
    VersionWriteResult safety;        // the song as it was just before the restore
    RestorePreparation preparation;   // the song the chosen version describes
    std::string expectedSongHash;     // the song's content hash when the restore was asked for
};

/** The words for a finished restore job's result_ref, readable by an agent. */
inline std::string restoreOutcomeJson(const RestoreJobOutcome& o)
{
    juce::DynamicObject::Ptr root = new juce::DynamicObject();
    root->setProperty("version_id", juce::String(o.preparation.version.id));
    root->setProperty("safety_version_id", juce::String(o.safety.version.id));
    juce::Array<juce::var> back, missing;
    for (const auto& r : o.preparation.broughtBack) back.add(juce::String(r));
    for (const auto& u : o.preparation.unavailable) missing.add(juce::String(u));
    root->setProperty("sounds_brought_back", back);
    root->setProperty("unavailable", missing);
    juce::Array<juce::var> processing;
    for (const auto& p : o.preparation.missingProcessing) processing.add(juce::String(p));
    root->setProperty("missing_instruments_and_plugins", processing);
    root->setProperty("note", "The restore is applied to the song only if the song has not changed since it was asked for.");
    return juce::JSON::toString(juce::var(root.get()), true).toStdString();
}

class SaveNamedVersionCommand : public DescriptiveCommand {
public:
    using Delivery = std::function<void(const Job&, std::shared_ptr<const VersionWriteResult>)>;

    /**
     * @param label     the name a person will recognise ("Vocal I like"); required, 80 characters at most
     * @param note      optional, 1000 characters at most
     * @param deliver   called when the job ends, on the message thread in the app (JobQueue.h);
     *                  may be empty. Must capture nothing it does not own.
     */
    SaveNamedVersionCommand(std::string label, std::string note, Delivery deliver = {},
                            JobQueue* queue = nullptr)
        : mLabel(std::move(label)), mNote(std::move(note)), mDeliver(std::move(deliver)), mQueue(queue) {}

    bool execute(ProjectState& project) override {
        auto plan = std::make_shared<VersionPlan>(planVersion(project, mLabel, mNote));
        if (!plan->ok) { mErrorMsg = plan->error; return false; }
        auto written = std::make_shared<VersionWriteResult>();
        mJobId = queue().enqueue("save_version", "Save version \"" + plan->label + "\"", estimateSeconds(*plan),
            [plan, written](std::function<bool()> cancelled, std::function<void(float)> progress,
                            std::string& error, std::string& resultRef) {
                *written = writeVersion(*plan, cancelled, progress);
                if (!written->ok) { error = written->error; return false; }
                resultRef = juce::JSON::toString(versionToVar(written->version), true).toStdString();
                return true;
            },
            [deliver = mDeliver, written](const Job& job) { if (deliver) deliver(job, written); });
        if (mJobId.empty()) { mErrorMsg = "The version could not be queued."; return false; }
        mResult = "Saving version \"" + plan->label + "\" in the background (" + mJobId + ").";
        return true;
    }

    bool undo(ProjectState&) override { return true; }  // nothing in the song changed
    std::string getName() const override { return "Save Named Version"; }
    std::string getResultMessage() const override { return mResult; }
    std::string getCreatedId() const override { return mJobId; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }

private:
    JobQueue& queue() const { return mQueue ? *mQueue : JobQueue::getSharedJobQueue(); }

    /** Seconds, roughly: copying about 100 MB a second, never less than one. */
    static int estimateSeconds(const VersionPlan& plan) {
        std::int64_t bytes = 0;
        for (const auto& s : plan.sources) bytes += s.entry.bytes;
        return static_cast<int>(1 + bytes / (100ll * 1024ll * 1024ll));
    }

    std::string mLabel, mNote;
    Delivery mDeliver;
    JobQueue* mQueue;
    std::string mJobId, mResult;
};

class RenameVersionCommand : public DescriptiveCommand {
public:
    RenameVersionCommand(std::string versionId, std::string label, std::string note)
        : mId(std::move(versionId)), mLabel(std::move(label)), mNote(std::move(note)) {}

    bool execute(ProjectState& project) override {
        const auto store = versionStoreFolder(project);
        if (store == juce::File()) { mErrorMsg = versionsNeedSavedSongSentence(); return false; }
        if (!renameVersion(store, mId, mLabel, mNote, mErrorMsg)) return false;
        mResult = "Version " + mId + " is now called \"" + juce::String::fromUTF8(mLabel.c_str()).trim().toStdString() + "\".";
        return true;
    }
    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Rename Version"; }
    std::string getResultMessage() const override { return mResult; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }

private:
    std::string mId, mLabel, mNote, mResult;
};

class DeleteVersionCommand : public DescriptiveCommand {
public:
    explicit DeleteVersionCommand(std::string versionId) : mId(std::move(versionId)) {}

    bool execute(ProjectState& project) override {
        const auto store = versionStoreFolder(project);
        if (store == juce::File()) { mErrorMsg = versionsNeedSavedSongSentence(); return false; }
        std::int64_t freed = 0;
        if (!deleteVersion(store, mId, freed, mErrorMsg)) return false;
        mResult = "Version " + mId + " deleted. " + juce::File::descriptionOfSizeInBytes(freed).toStdString()
                + " of kept sounds that no other version needed were removed; the song's own audio was not touched.";
        return true;
    }
    bool undo(ProjectState&) override { return true; }  // the menu confirms first; see the header
    std::string getName() const override { return "Delete Version"; }
    std::string getResultMessage() const override { return mResult; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }

private:
    std::string mId, mResult;
};

class RequestRestoreVersionCommand : public DescriptiveCommand {
public:
    using Delivery = std::function<void(const Job&, std::shared_ptr<const RestoreJobOutcome>)>;

    RequestRestoreVersionCommand(std::string versionId, Delivery deliver, JobQueue* queue = nullptr)
        : mId(std::move(versionId)), mDeliver(std::move(deliver)), mQueue(queue) {}

    bool execute(ProjectState& project) override {
        ProjectVersion target;
        const auto store = versionStoreFolder(project);
        if (store == juce::File()) { mErrorMsg = versionsNeedSavedSongSentence(); return false; }
        if (!findVersion(store, mId, target, mErrorMsg)) return false;
        auto safety = std::make_shared<VersionPlan>(planVersion(project, safetyLabel(target), "", "safety_before_restore"));
        if (!safety->ok) { mErrorMsg = "The song as it is now could not be kept first: " + safety->error; return false; }
        auto outcome = std::make_shared<RestoreJobOutcome>();
        outcome->expectedSongHash = projectContentHash(project);
        mJobId = enqueue(std::make_shared<const ProjectState>(project), safety, outcome);
        if (mJobId.empty()) { mErrorMsg = "The restore could not be queued."; return false; }
        mResult = "Restoring \"" + target.label + "\" (" + mId + "): first keeping the song as it is now as a "
                  "version, then preparing the old one (" + mJobId + ").";
        return true;
    }

    bool undo(ProjectState&) override { return true; }  // the song changes only in RestoreVersionCommand
    std::string getName() const override { return "Request Restore Version"; }
    std::string getResultMessage() const override { return mResult; }
    std::string getCreatedId() const override { return mJobId; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }

private:
    static std::string safetyLabel(const ProjectVersion& target) {
        auto label = juce::String::fromUTF8(("Before restoring \"" + target.label + "\"").c_str());
        return label.substring(0, static_cast<int>(kVersionLabelMaxChars)).toStdString();
    }

    std::string enqueue(std::shared_ptr<const ProjectState> song, std::shared_ptr<VersionPlan> safety,
                        std::shared_ptr<RestoreJobOutcome> outcome) {
        const std::string id = mId;
        JobQueue& q = mQueue ? *mQueue : JobQueue::getSharedJobQueue();
        return q.enqueue("restore_version", "Restore version " + id, 2,
            [song, safety, outcome, id](std::function<bool()> cancelled, std::function<void(float)> progress,
                                        std::string& error, std::string& resultRef) {
                outcome->safety = writeVersion(*safety, cancelled, [progress](float p) { if (progress) progress(0.5f * p); });
                if (!outcome->safety.ok) {
                    error = "Nothing was restored, because the song as it is now could not be kept first: " + outcome->safety.error;
                    return false;
                }
                outcome->preparation = prepareRestore(*song, id, cancelled);
                if (progress) progress(1.0f);
                resultRef = restoreOutcomeJson(*outcome);
                if (!outcome->preparation.ok) error = outcome->preparation.error;
                return outcome->preparation.ok;
            },
            [deliver = mDeliver, outcome](const Job& job) { if (deliver) deliver(job, outcome); });
    }

    std::string mId;
    Delivery mDeliver;
    JobQueue* mQueue;
    std::string mJobId, mResult;
};

/**
 * F49 s2: "what is different?" as a background job. Not an edit: the song is copied
 * when asked and never written, so it is executed directly, like saving a version.
 * The restore window runs this from "current" to the version it is about to restore,
 * so the list a person accepts is the list the restore will apply.
 */
class CompareVersionsCommand : public DescriptiveCommand {
public:
    using Delivery = std::function<void(const Job&, std::shared_ptr<const VersionComparisonResult>)>;

    /** @param fromSide, toSide  a version id (v0001) or "current" */
    CompareVersionsCommand(std::string fromSide, std::string toSide, Delivery deliver = {}, JobQueue* queue = nullptr)
        : mFrom(std::move(fromSide)), mTo(std::move(toSide)), mDeliver(std::move(deliver)), mQueue(queue) {}

    bool execute(ProjectState& project) override {
        if (versionStoreFolder(project) == juce::File()) { mErrorMsg = versionsNeedSavedSongSentence(); return false; }
        for (const auto& side : {mFrom, mTo})
            if (auto why = validateVersionSide(side); !why.empty()) { mErrorMsg = why; return false; }
        auto song = std::make_shared<const ProjectState>(project);
        auto outcome = std::make_shared<VersionComparisonResult>();
        mJobId = queue().enqueue("compare_versions", "Compare " + mFrom + " with " + mTo, 1,
            [song, outcome, from = mFrom, to = mTo](std::function<bool()> cancelled, std::function<void(float)>,
                                                   std::string& error, std::string& resultRef) {
                *outcome = compareVersionSides(*song, from, to, cancelled);
                if (!outcome->ok) { error = outcome->error; return false; }
                resultRef = juce::JSON::toString(songComparisonToVar(outcome->comparison), true).toStdString();
                return true;
            },
            [deliver = mDeliver, outcome](const Job& job) { if (deliver) deliver(job, outcome); });
        if (mJobId.empty()) { mErrorMsg = "The comparison could not be queued."; return false; }
        mResult = "Comparing " + mFrom + " with " + mTo + " in the background (" + mJobId + ").";
        return true;
    }

    bool undo(ProjectState&) override { return true; }  // nothing in the song changed
    std::string getName() const override { return "Compare Versions"; }
    std::string getResultMessage() const override { return mResult; }
    std::string getCreatedId() const override { return mJobId; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }

private:
    JobQueue& queue() const { return mQueue ? *mQueue : JobQueue::getSharedJobQueue(); }

    std::string mFrom, mTo;
    Delivery mDeliver;
    JobQueue* mQueue;
    std::string mJobId, mResult;
};

/**
 * F49 s2: "what does it sound like?" as a background job. Renders a version (or the
 * song now) through the offline renderer into <store>/.audition, from a COPY of the
 * song: the live song and the engine never hold the version. The GUI plays the
 * buffer it gets back; the agent gets the file and its measurements.
 */
class AuditionVersionCommand : public DescriptiveCommand {
public:
    using Delivery = std::function<void(const Job&, std::shared_ptr<const AuditionResult>)>;

    AuditionVersionCommand(AuditionRequest request, Delivery deliver = {}, JobQueue* queue = nullptr)
        : mRequest(std::move(request)), mDeliver(std::move(deliver)), mQueue(queue) {}

    bool execute(ProjectState& project) override {
        if (versionStoreFolder(project) == juce::File()) { mErrorMsg = versionsNeedSavedSongSentence(); return false; }
        if (auto why = validateVersionSide(mRequest.side); !why.empty()) { mErrorMsg = why; return false; }
        if (mRequest.sampleRate < 8000 || mRequest.sampleRate > 192000) { mErrorMsg = "The sample rate must be between 8000 and 192000."; return false; }
        auto song = std::make_shared<const ProjectState>(project);
        auto outcome = std::make_shared<AuditionResult>();
        mJobId = queue().enqueue("audition_version", "Listen to " + mRequest.side, 2,
            [song, outcome, request = mRequest](std::function<bool()> cancelled, std::function<void(float)> progress,
                                               std::string& error, std::string& resultRef) {
                *outcome = renderVersionAudition(*song, request, cancelled, progress);
                if (!outcome->ok) { error = outcome->error; return false; }
                resultRef = juce::JSON::toString(auditionResultToVar(*outcome), true).toStdString();
                return true;
            },
            [deliver = mDeliver, outcome](const Job& job) { if (deliver) deliver(job, outcome); });
        if (mJobId.empty()) { mErrorMsg = "The audition could not be queued."; return false; }
        mResult = "Rendering " + mRequest.side + " to listen to (" + mJobId + ").";
        return true;
    }

    bool undo(ProjectState&) override { return true; }
    std::string getName() const override { return "Audition Version"; }
    std::string getResultMessage() const override { return mResult; }
    std::string getCreatedId() const override { return mJobId; }
    bool affectsMidiNotes() const override { return false; }
    bool affectsTracks() const override { return false; }

private:
    JobQueue& queue() const { return mQueue ? *mQueue : JobQueue::getSharedJobQueue(); }

    AuditionRequest mRequest;
    Delivery mDeliver;
    JobQueue* mQueue;
    std::string mJobId, mResult;
};

class RestoreVersionCommand : public DescriptiveCommand {
public:
    explicit RestoreVersionCommand(std::shared_ptr<const RestoreJobOutcome> outcome) : mOutcome(std::move(outcome)) {}

    bool execute(ProjectState& project) override {
        if (!mOutcome || !mOutcome->preparation.ok) {
            mErrorMsg = mOutcome ? mOutcome->preparation.error : "There is no prepared version to restore.";
            return false;
        }
        const auto& prep = mOutcome->preparation;
        if (projectContentHash(project) != mOutcome->expectedSongHash) {
            // Replacing the song now would silently throw away whatever was done while
            // the version was being prepared. The safety version still holds the older state.
            mErrorMsg = "The song changed while version " + prep.version.id + " was being prepared, so it was not restored. "
                        "Nothing in the song was changed. Ask again to restore it over the song as it is now.";
            return false;
        }
        mOld = project;
        project = prep.restored;
        mResult = resultSentence();
        return true;
    }

    bool undo(ProjectState& project) override { project = mOld; return true; }
    bool replacesWholeSong() const override { return true; } // F59: a version swap, not a lockable edit
    std::string getName() const override { return "Restore Version"; }
    std::string getResultMessage() const override { return mResult; }

private:
    std::string resultSentence() const {
        const auto& prep = mOutcome->preparation;
        std::string text = "Restored \"" + prep.version.label + "\" (" + prep.version.id + "). The song as it was a moment ago "
                           "is kept as version " + mOutcome->safety.version.id + ", and Undo puts it straight back.";
        if (!prep.unavailable.empty())
            text += " " + std::to_string(prep.unavailable.size()) + " sound(s) could not be restored: " + prep.unavailable.front();
        if (!prep.missingProcessing.empty())
            text += " " + prep.missingProcessing.front();
        return text;
    }

    std::shared_ptr<const RestoreJobOutcome> mOutcome;
    ProjectState mOld;
    std::string mResult;
};

/** What became of a restore job once it reached the song. */
struct RestoreCommitRecord {
    bool applied{false};
    std::string sentence;
};

/**
 * The outcome of a restore job, by job id, for an agent that asked for it.
 * WHY: the job finishing means "prepared", not "applied" -- the song may have
 * changed meanwhile and the commit refused. get_job cannot know that; this can.
 */
bool findRestoreCommit(const std::string& jobId, RestoreCommitRecord& out);

/**
 * Message thread. Applies a finished restore job to the live song as ONE Undo step and
 * tells the engine, or records why it did not. The GUI and the agent both call this
 * (Rule 21), so the two cannot disagree about when a restore counts as done.
 */
RestoreCommitRecord commitPreparedRestore(UndoStack& stack, ProjectState& project, AudioEngine& engine,
                                          const Job& job, std::shared_ptr<const RestoreJobOutcome> outcome);

} // namespace MusiqueBox
