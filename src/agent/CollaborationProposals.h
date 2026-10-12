/**
 * CollaborationProposals holds invited musical edits as revision-bound,
 * isolated candidates. Submission and rejection do not touch the live song.
 * Acceptance is one command and one Undo; all calls run on the message thread.
 */
#pragma once
#include <juce_core/juce_core.h>
#include <state/Command.h>
#include <state/UndoStack.h>
#include <engine/JobQueue.h>
#include <map>
#include <cstddef>

namespace MusiqueBox {

struct CollaborationProposal {
    std::string id, projectId, author, serviceId, sourceRevision, selectionRevision;
    std::string concern, explanation, expectedEffect, status{"prepared"};
    double startBeat{0.0}, endBeat{0.0}, estimatedCost{0.0}, estimatedSeconds{0.0};
    bool expandedScope{false};
    std::string previewJobId, verificationJobId;
    std::string checkpointJobId, checkpointVersionId;
    std::string previewEvidenceJson;
    std::string intentionId, createdAt, decisionReason;
    std::string generatorJson;   // F55: pinned into the decision record on Keep
    juce::var operations;
    ProjectState candidate;
};

struct ProposalResult {
    juce::var data;
    std::string error;
    explicit operator bool() const { return error.empty(); }
};

/** One shared validator for isolated preparation and the final command. */
bool applyScopedProposalOperations(const juce::var& operations, ProjectState& candidate,
    double startBeat, double endBeat, bool allowExpandedScope, std::string& error);

/**
 * F54: the concrete changes in plain words -- which notes change and how, then how
 * many notes in the range stay fixed. The Review window and the MCP reply both call
 * this one function (Rule 21), so they cannot describe the same option differently.
 */
std::vector<std::string> describeProposalChanges(const CollaborationProposal& proposal, const ProjectState& live);

/** Applies the invited proposal atomically and restores the exact pre-accept song. */
class AcceptCollaborationProposalCommand : public Command {
public:
    explicit AcceptCollaborationProposalCommand(const CollaborationProposal& proposal);
    bool execute(ProjectState& project) override;
    bool undo(ProjectState& project) override;
    std::string getName() const override { return "Keep Collaboration Proposal"; }
    std::string getErrorMessage() const override { return mError; }
    bool affectsMidiNotes() const override { return true; }
private:
    CollaborationProposal mProposal;
    ProjectState mBefore;
    std::string mError;
};

/** The GUI and MCP share this bounded, message-thread-owned pending set. */
class CollaborationWorkspace {
public:
    static CollaborationWorkspace& instance();
    ProposalResult submit(ProjectState& live, const juce::var& data);
    ProposalResult preparePreview(const std::string& id, const ProjectState& live, JobQueue& queue);
    /** Query the shared audition refusal without starting rendering or dirtying state. */
    ProposalResult validatePreview(const std::string& id, const ProjectState& live) const;
    ProposalResult inspect(const std::string& id, const ProjectState& live) const;
    ProposalResult accept(const std::string& id, ProjectState& live, UndoStack& history);
    ProposalResult requestAcceptance(const std::string& id, ProjectState& live,
        UndoStack& history, JobQueue& queue, bool approved);
    ProposalResult reject(const std::string& id, ProjectState& live,
        JobQueue& queue = JobQueue::getSharedJobQueue(), const std::string& reason = "");
    ProposalResult defer(const std::string& id, ProjectState& live, const std::string& reason = "",
        JobQueue& queue = JobQueue::getSharedJobQueue());
    void restoreFor(const ProjectState& live);
    const CollaborationProposal* find(const std::string& id) const;
    std::vector<std::string> listIdsFor(const ProjectState& live) const;
    /** New/Open/shutdown release every in-memory candidate belonging to that song. */
    void clearForProject(const std::string& projectId, JobQueue& queue = JobQueue::getSharedJobQueue());
    /** Test/teardown form: cancel owned work, then release every candidate and history row. */
    void clear(JobQueue& queue = JobQueue::getSharedJobQueue());
    size_t pendingCountFor(const std::string& projectId) const;
    size_t terminalCount() const;
    void clearForTests() { mPending.clear(); mNextId = 1; }
private:
    void finishProposal(CollaborationProposal& proposal);
    void pruneTerminalHistory();
    std::map<std::string, CollaborationProposal> mPending;
    int mNextId{1};
};
} // namespace MusiqueBox
